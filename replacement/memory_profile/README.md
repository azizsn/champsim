# ChampSim memory access profiling

The `memory_profile` policy uses the stock LRU replacement hooks and records the detailed-phase request stream at the configured cache. Use the LLC overlay with an existing configuration that uses LRU at the LLC.

```sh
./config.sh champsim_config.json replacement/memory_profile/llc.json
make -j
bin/champsim --warmup-instructions 1000000 --simulation-instructions 10000000 TRACE > run.log
{ echo 'source,cache,metric,scope,bucket,count'; awk '/^memprofile,/' run.log; } > profile.csv
```

Use the executable named by your base configuration. You can also set
`"replacement": "memory_profile"` in another cache's configuration, such as
`L1D` for a view closer to the core. The supplied overlay targets `azizsn/ChampSim` on `master` at commit
`5f0be14`. GCC or another compiler using libstdc++ with GNU policy-based
data structure headers is required.

## What is measured

The cache reports one observation for each hit or accepted miss, including a
miss that merges with an in-flight request. Queue coalescing before tag lookup
can combine requests. Cache callbacks produce records in handler order,
which may differ from the order in the instruction trace. An LLC stream
includes traffic from both instruction and data caches. Cache hits at higher
levels are invisible at the LLC.

The profiling stream uses physical block addresses with the configured cache's
offset bits removed. It includes LOAD, RFO, and WRITE at caches that handle
WRITE as demand stores using ChampSim's `match_offset_bits` setting. The
request-type totals include every accepted request type. All counters start
with the detailed phase and accumulate until simulation ends. A first touch
is the first profiled reference in that phase, including to a warmed line.
On multicore runs, the shared LLC profile covers the detailed phase through
the final core's completion.

| Metric | Scope | Bucket and count |
| --- | --- | --- |
| `demand` | Cache | Total profiled accesses, hits, misses, first touches, and reuses. First touches equal the distinct-block footprint. |
| `request_hits`, `request_misses` | Cache | Hits or accepted misses by ChampSim request type. |
| `reuses_per_block` | Cache | Number of blocks referenced exactly one plus the bucket value times. Bucket 0 counts single-reference blocks. |
| `reuse_distance` | Cache | Number of reuses with the given intervening distinct-block count. |
| `reuse_interval` | Cache | Number of reuses with the given intervening reference count, including repeated blocks. |
| `stride` | Requesting core | Signed difference between consecutive profiled block numbers. Exact buckets from −64 to +64 and two tails. |
| `stride_regularity` | Requesting core | Counts of adjacent nonzero stride pairs and how many of those pairs have equal signed stride. Divide matches by pairs when the denominator is positive. |

Distance and interval use inclusive bins 0, 1, 2–3, 4–7, and so on. Missing
histogram buckets have zero count. Distance is calculated exactly before
binning. For example, in A B B C A, the last A has reuse distance 2 and interval
3. Reuse distance at a shared cache includes intervening references from every
requesting core.

Each distinct profiled block uses one hash entry and one recency-tree node.
Recording a reuse takes O(log U) time for U distinct blocks. Host memory grows
with the distinct-block footprint, which can be large on long runs. Measure
one cache level at a time when comparing large traces.
