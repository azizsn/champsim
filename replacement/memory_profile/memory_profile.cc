#include "memory_profile.h"

#include <iomanip>
#include <iostream>
#include <limits>
#include <string>
#include <string_view>

std::size_t memory_profile::log2_bin(counter value)
{
  // Bin 0 holds zero. For every positive value, the bin is its bit width.
  return value == 0 ? 0 : static_cast<std::size_t>(std::numeric_limits<unsigned long long>::digits - __builtin_clzll(value));
}

void memory_profile::record_stride(core_history& core, counter block)
{
  if (core.last_block) {
    const auto previous = *core.last_block;
    const bool backward = block < previous;
    const auto magnitude = backward ? previous - block : block - previous;
    const stride delta{backward, magnitude};

    int bucket = backward ? 0 : 2 * stride_limit + 2;
    if (magnitude <= stride_limit) {
      const auto distance = static_cast<int>(magnitude);
      bucket = stride_limit + 1 + (backward ? -distance : distance);
    }
    ++core.strides.at(static_cast<std::size_t>(bucket));

    if (magnitude != 0 && core.last_stride && core.last_stride->second != 0) {
      ++core.consecutive_nonzero_stride_pairs;
      core.matching_nonzero_stride_pairs += *core.last_stride == delta;
    }
    core.last_stride = delta;
  }
  core.last_block = block;
}

void memory_profile::replacement_access(std::uint32_t cpu, champsim::address physical_address, access_type type, bool hit)
{
  ++traffic.at(static_cast<std::size_t>(type)).at(static_cast<std::size_t>(hit));

  // Upstream uses match_offset_bits to distinguish demand-store WRITE traffic from writebacks.
  const bool demand_store = type == access_type::WRITE && intern_->match_offset_bits;
  if (type != access_type::LOAD && type != access_type::RFO && !demand_store) {
    return;
  }

  const auto block = physical_address.slice_upper(intern_->OFFSET_BITS).to<counter>();
  const auto now = accesses++;
  hits += hit;
  auto [it, first_reference] = blocks.try_emplace(block, block_history{now, 1});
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
  record_stride(cores[cpu], block);
}

void memory_profile::replacement_final_stats() const
{
  auto emit = [&](std::string_view metric, std::string_view scope, std::string_view bucket, counter count) {
    std::cout << "memprofile," << std::quoted(intern_->NAME, '"', '"') << ',' << metric << ',' << scope << ',' << bucket << ',' << count << '\n';
  };

  emit("demand", "all", "accesses", accesses);
  emit("demand", "all", "hits", hits);
  emit("demand", "all", "misses", accesses - hits);
  emit("demand", "all", "first_touches", blocks.size());
  emit("demand", "all", "reuses", accesses - blocks.size());

  for (std::size_t i = 0; i < traffic.size(); ++i) {
    emit("request_hits", "all", access_type_names.at(i), traffic.at(i).at(1));
    emit("request_misses", "all", access_type_names.at(i), traffic.at(i).at(0));
  }

  std::map<counter, counter> frequency;
  for (const auto& entry : blocks) {
    ++frequency[entry.second.references - 1];
  }
  for (const auto& [reuses, count] : frequency) {
    emit("reuses_per_block", "all", std::to_string(reuses), count);
  }

  auto emit_log2 = [&](std::string_view metric, const histogram& bins) {
    for (std::size_t i = 0; i < bins.size(); ++i) {
      if (bins.at(i) == 0) {
        continue;
      }
      const counter low = i == 0 ? 0 : counter{1} << (i - 1);
      const counter high = i == bins.size() - 1 ? std::numeric_limits<counter>::max() : (low == 0 ? 0 : 2 * low - 1);
      emit(metric, "all", std::to_string(low) + ".." + std::to_string(high), bins.at(i));
    }
  };
  emit_log2("reuse_distance", distances);
  emit_log2("reuse_interval", intervals);

  for (const auto& [cpu, core] : cores) {
    const auto scope = "cpu" + std::to_string(cpu);
    emit("stride", scope, "<" + std::to_string(-stride_limit), core.strides.front());
    for (int delta = -stride_limit; delta <= stride_limit; ++delta) {
      const auto count = core.strides.at(static_cast<std::size_t>(delta + stride_limit + 1));
      if (count != 0) {
        emit("stride", scope, std::to_string(delta), count);
      }
    }
    emit("stride", scope, ">" + std::to_string(stride_limit), core.strides.back());
    emit("stride_regularity", scope, "consecutive_nonzero_pairs", core.consecutive_nonzero_stride_pairs);
    emit("stride_regularity", scope, "matching_nonzero_pairs", core.matching_nonzero_stride_pairs);
  }
}
