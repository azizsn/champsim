#include "memory_profile.h"

#include <algorithm>
#include <charconv>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <limits>
#include <sstream>
#include <stdexcept>

namespace
{
std::optional<std::uint64_t> parse_number(std::string_view input)
{
  const bool hex = input.substr(0, 2) == "0x" || input.substr(0, 2) == "0X";
  if (hex) {
    input.remove_prefix(2);
  }
  std::uint64_t value{};
  const auto end = input.data() + input.size();
  const auto result = std::from_chars(input.data(), end, value, hex ? 16 : 10);
  if (result.ec != std::errc{} || result.ptr != end) {
    return std::nullopt;
  }
  return value;
}
} // namespace

void memory_profile::initialize_replacement()
{
  const auto* path = std::getenv("CHAMPSIM_MEMORY_PROFILE_REGIONS");
  if (path == nullptr) {
    return;
  }

  std::ifstream file{path};
  if (!file) {
    throw std::runtime_error("Unable to open memory profile region file: " + std::string{path});
  }
  std::size_t line_number = 0;
  for (std::string line; std::getline(file, line);) {
    ++line_number;
    line = line.substr(0, line.find('#'));
    std::istringstream row{line};
    std::string cpu_text, label, begin_text, end_text, extra;
    if (!(row >> cpu_text)) {
      continue;
    }
    const auto fail = [&] { return std::runtime_error(std::string{path} + ':' + std::to_string(line_number) + ": invalid memory profile region"); };
    if (!(row >> label >> begin_text >> end_text) || (row >> extra) || label == "unmapped"
        || label.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_.-") != std::string::npos) {
      throw fail();
    }
    const auto begin = parse_number(begin_text);
    const auto end = parse_number(end_text);
    if (!begin || !end || *begin >= *end) {
      throw fail();
    }

    std::optional<std::uint32_t> cpu;
    if (cpu_text != "*") {
      const auto value = parse_number(cpu_text);
      if (!value || *value > std::numeric_limits<std::uint32_t>::max()) {
        throw fail();
      }
      cpu = static_cast<std::uint32_t>(*value);
    }
    ranges[cpu].push_back({*begin, *end, label});
    region_profiles.try_emplace(std::move(label));
  }
  if (file.bad() || ranges.empty()) {
    throw std::runtime_error("Unable to read memory profile regions from: " + std::string{path});
  }

  for (auto& [cpu, regions] : ranges) {
    std::sort(regions.begin(), regions.end(), [](const region& lhs, const region& rhs) { return lhs.begin < rhs.begin; });
    const auto overlap = std::adjacent_find(regions.begin(), regions.end(), [](const region& lhs, const region& rhs) { return lhs.end > rhs.begin; });
    if (overlap != regions.end()) {
      const auto selector = cpu ? std::to_string(*cpu) : "*";
      throw std::runtime_error(std::string{path} + ": overlapping memory profile ranges for CPU selector " + selector);
    }
  }
}

const memory_profile::region* memory_profile::find_region(std::uint32_t cpu, counter address) const
{
  const auto lookup = [&](std::optional<std::uint32_t> selector) -> const region* {
    const auto table = ranges.find(selector);
    if (table == ranges.end()) {
      return nullptr;
    }
    const auto& regions = table->second;
    const auto upper = std::upper_bound(regions.begin(), regions.end(), address, [](counter value, const region& entry) { return value < entry.begin; });
    if (upper == regions.begin()) {
      return nullptr;
    }
    const auto candidate = std::prev(upper);
    return address < candidate->end ? &*candidate : nullptr;
  };

  const auto* match = lookup(cpu);
  return match != nullptr ? match : lookup(std::nullopt);
}
