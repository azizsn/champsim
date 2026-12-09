#include "memory_profile.h"

#include <algorithm>
#include <iomanip>
#include <iostream>
#include <limits>
#include <numeric>

std::size_t memory_profile::log2_bin(counter value)
{
  // Bin 0 holds zero. For every positive value, the bin is its bit width.
  return value == 0 ? 0 : static_cast<std::size_t>(std::numeric_limits<unsigned long long>::digits - __builtin_clzll(value));
}

void memory_profile::core_history::record(counter block)
{
  if (last_block) {
    const auto previous = *last_block;
    const bool backward = block < previous;
    const auto magnitude = backward ? previous - block : block - previous;
    const stride delta{backward, magnitude};

    int bucket = backward ? 0 : 2 * stride_limit + 2;
    if (magnitude <= stride_limit) {
      const auto distance = static_cast<int>(magnitude);
      bucket = stride_limit + 1 + (backward ? -distance : distance);
    }
    ++strides.at(static_cast<std::size_t>(bucket));

    if (magnitude != 0 && last_stride && last_stride->second != 0) {
      ++consecutive_nonzero_stride_pairs;
      matching_nonzero_stride_pairs += *last_stride == delta;
    }
    last_stride = delta;
  }
  last_block = block;
}

void memory_profile::stream_profile::record(std::uint32_t cpu, counter physical_block, counter stride_block, bool hit)
{
  const auto now = accesses++;
  hits += hit;
  auto [it, first_reference] = blocks.try_emplace(physical_block, block_history{now, 1});
  if (!first_reference) {
    auto& history = it->second;
    const auto previous = history.last_access;
    // A distinct block intervened iff its most recent access is after the previous reference.
    const auto distinct = recency.size() - 1 - recency.order_of_key(previous);
    ++distances.at(log2_bin(distinct));
    ++intervals.at(log2_bin(now - previous - 1));
    recency.erase(previous);
    history.last_access = now;
    ++history.references;
  }
  recency.insert(now);
  cores[cpu].record(stride_block);
}

void memory_profile::replacement_access(std::uint32_t cpu, champsim::address physical_address, champsim::address virtual_address, access_type type, bool hit)
{
  ++traffic.at(static_cast<std::size_t>(type)).at(static_cast<std::size_t>(hit));

  // Upstream uses match_offset_bits to distinguish demand-store WRITE traffic from writebacks.
  const bool demand_store = type == access_type::WRITE && intern_->match_offset_bits;
  if (type != access_type::LOAD && type != access_type::RFO && !demand_store) {
    return;
  }

  const auto block = physical_address.slice_upper(intern_->OFFSET_BITS).to<counter>();
  aggregate.record(cpu, block, block, hit);
  if (ranges.empty()) {
    return;
  }

  const auto address = virtual_address.to<counter>();
  const auto* object = address == 0 ? nullptr : find_region(cpu, address);
  if (object != nullptr) {
    const auto virtual_block = virtual_address.slice_upper(intern_->OFFSET_BITS).to<counter>();
    region_profiles.at(object->label).record(cpu, block, virtual_block, hit);
  } else {
    ++unmapped_accesses;
    unmapped_hits += hit;
  }
}

void memory_profile::emit(std::string_view metric, std::string_view scope, std::string_view bucket, counter count) const
{
  std::cout << "memprofile," << std::quoted(intern_->NAME, '"', '"') << ',' << metric << ',' << scope << ',' << bucket << ',' << count << '\n';
}

void memory_profile::emit_stream(const stream_profile& stats, std::string_view scope) const
{
  emit("demand", scope, "accesses", stats.accesses);
  emit("demand", scope, "hits", stats.hits);
  emit("demand", scope, "misses", stats.accesses - stats.hits);
  emit("demand", scope, "first_touches", stats.blocks.size());
  emit("demand", scope, "reuses", stats.accesses - stats.blocks.size());

  std::map<counter, counter> frequency;
  for (const auto& entry : stats.blocks) {
    ++frequency[entry.second.references - 1];
  }
  for (const auto& [reuses, count] : frequency) {
    emit("reuses_per_block", scope, std::to_string(reuses), count);
  }

  // Descend the existing frequency histogram, so ties need no separate block sort.
  const auto top_blocks = stats.blocks.size() / 100 + (stats.blocks.size() % 100 != 0);
  auto remaining = top_blocks;
  counter top_accesses = 0;
  for (auto it = frequency.rbegin(); it != frequency.rend() && remaining != 0; ++it) {
    const auto selected = std::min<counter>(remaining, it->second);
    top_accesses += selected * (it->first + 1);
    remaining -= selected;
  }
  emit("hotness", scope, "top_1pct_blocks", top_blocks);
  emit("hotness", scope, "top_1pct_accesses", top_accesses);

  auto emit_log2 = [&](std::string_view metric, const histogram& bins) {
    for (std::size_t i = 0; i < bins.size(); ++i) {
      if (bins.at(i) == 0) {
        continue;
      }
      const counter low = i == 0 ? 0 : counter{1} << (i - 1);
      const counter high = i == bins.size() - 1 ? std::numeric_limits<counter>::max() : (low == 0 ? 0 : 2 * low - 1);
      emit(metric, scope, std::to_string(low) + ".." + std::to_string(high), bins.at(i));
    }
  };
  emit_log2("reuse_distance", stats.distances);
  emit_log2("reuse_interval", stats.intervals);

  for (const auto& [cpu, core] : stats.cores) {
    const auto cpu_scope = (scope == "all" ? std::string{} : std::string{scope} + '/') + "cpu" + std::to_string(cpu);
    emit("stride", cpu_scope, "<" + std::to_string(-stride_limit), core.strides.front());
    for (int delta = -stride_limit; delta <= stride_limit; ++delta) {
      const auto count = core.strides.at(static_cast<std::size_t>(delta + stride_limit + 1));
      if (count != 0) {
        emit("stride", cpu_scope, std::to_string(delta), count);
      }
    }
    emit("stride", cpu_scope, ">" + std::to_string(stride_limit), core.strides.back());
    emit("stride_regularity", cpu_scope, "consecutive_nonzero_pairs", core.consecutive_nonzero_stride_pairs);
    emit("stride_regularity", cpu_scope, "matching_nonzero_pairs", core.matching_nonzero_stride_pairs);
    emit("stride_summary", cpu_scope, "transitions", std::accumulate(core.strides.begin(), core.strides.end(), counter{0}));
    emit("stride_summary", cpu_scope, "same_line", core.strides.at(stride_limit + 1));
    emit("stride_summary", cpu_scope, "adjacent_line", core.strides.at(stride_limit) + core.strides.at(stride_limit + 2));
  }
}

void memory_profile::replacement_final_stats() const
{
  emit_stream(aggregate, "all");
  for (std::size_t i = 0; i < traffic.size(); ++i) {
    emit("request_hits", "all", access_type_names.at(i), traffic.at(i).at(1));
    emit("request_misses", "all", access_type_names.at(i), traffic.at(i).at(0));
  }

  if (!ranges.empty()) {
    emit("demand", "region.unmapped", "accesses", unmapped_accesses);
    emit("demand", "region.unmapped", "hits", unmapped_hits);
    emit("demand", "region.unmapped", "misses", unmapped_accesses - unmapped_hits);
  }
  for (const auto& [label, stats] : region_profiles) {
    emit_stream(stats, "region." + label);
  }
}
