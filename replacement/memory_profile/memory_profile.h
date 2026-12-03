#ifndef REPLACEMENT_MEMORY_PROFILE_H
#define REPLACEMENT_MEMORY_PROFILE_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <unordered_map>
#include <utility>

#include <ext/pb_ds/assoc_container.hpp>
#include <ext/pb_ds/tree_policy.hpp>

#include "../lru/lru.h"

class memory_profile : public lru
{
  using counter = std::uint64_t;
  using histogram = std::array<counter, 65>;
  using recency_tree = __gnu_pbds::tree<counter, __gnu_pbds::null_type, std::less<counter>, __gnu_pbds::rb_tree_tag,
                                      __gnu_pbds::tree_order_statistics_node_update>;

  struct block_history {
    counter last_access;
    counter references;
  };

  static constexpr int stride_limit = 64;
  using stride = std::pair<bool, counter>; // backward, magnitude in blocks

  struct core_history {
    std::optional<counter> last_block;
    std::optional<stride> last_stride;
    std::array<counter, 2 * stride_limit + 3> strides{};
    counter consecutive_nonzero_stride_pairs = 0;
    counter matching_nonzero_stride_pairs = 0;
  };

  counter accesses = 0;
  counter hits = 0;
  histogram distances{};
  histogram intervals{};
  std::unordered_map<counter, block_history> blocks;
  recency_tree recency;
  std::map<std::uint32_t, core_history> cores;
  std::array<std::array<counter, 2>, access_type_names.size()> traffic{};

  static std::size_t log2_bin(counter value);
  static void record_stride(core_history& core, counter block);

public:
  explicit memory_profile(CACHE* cache) : lru(cache) {}

  void replacement_access(std::uint32_t cpu, champsim::address physical_address, access_type type, bool hit);
  void replacement_final_stats() const;
};

#endif
