# ChampSim memory and graph profiling

The `memory_profile` replacement policy uses stock LRU and records requests
during the detailed simulation phase. The `llc.json` overlay enables it at the
LLC. The `graph.json` overlay enables it at L1D and the LLC. These overlays
are intended for configurations that already use LRU at the profiled levels.
GCC or another compiler using libstdc++ with GNU policy-based data structure
headers is required.

```sh
./config.sh champsim_config.json replacement/memory_profile/graph.json
make -j
bin/champsim --warmup-instructions 1000000 --simulation-instructions 10000000 \
    --json stats.json TRACE > run.log
python3 replacement/memory_profile/graph_report.py --stats stats.json --profile run.log \
    --kernel PageRank --graph GRAPH --roi-label iteration-3 \
    --edges-examined MEASURED_EDGE_COUNT > graph-report.json
```

Use the executable named by your base configuration. Set the edge count to the
number of edge examinations recorded by the application for the simulated
instruction window. Repeated visits count as repeated examinations. Omit
`--edges-examined` to leave work-normalized fields unset. Use a separate
trace window and report for each application phase you want to compare, such
as a BFS level or a PageRank iteration. The phase label annotates the report.
Use `--work-stats` in place of `--edges-examined` to include application
counters and attributes such as `edges_examined`, `frontier_vertices`,
`traversal_direction`, or `iteration` in a JSON object for that window.

The raw profiler rows are also available as CSV.

```sh
{ echo 'source,cache,metric,scope,bucket,count'; awk '/^memprofile,/' run.log; } > profile.csv
```

## Attribute requests to graph data structures

Record the virtual address ranges of graph arrays when generating the trace.
For each allocation record its original base address and exclusive end
address. Set `CHAMPSIM_MEMORY_PROFILE_REGIONS` to the path of a whitespace-
delimited file in the following format. Addresses may be decimal or hexadecimal.

```text
# CPU selector  label          start              end
*               csr_offsets    0x00000000500000   0x00000000510000
*               csr_neighbors  0x00000000510000   0x00000000600000
0               vertex_rank    0x00000000900000   0x00000000940000
```

Use `*` for a fallback that applies to every core and a CPU number for an
override. Ranges for the same selector must be disjoint and live at their
recorded addresses throughout the simulated window. Multiple ranges can share
a label. Labels can use letters, digits, periods, underscores, and hyphens.
Demand requests outside the ranges are counted under `region.unmapped`.
Attribution uses the virtual address carried on the accepted request. A
coalesced request retains the surviving address and CPU. Reuse is calculated
using physical blocks, while per-region strides use virtual block numbers so
that physical page placement does not obscure array traversal. Distinct-block
footprints of regions sharing a cache line can overlap.

## Interpret the output

The cache records one observation per hit or accepted miss, including a
miss that merges with an in-flight request. Queue coalescing can combine
requests before tag lookup. The order is cache handler order. LLC requests
include instruction and data traffic that reach the cache. The demand stream
contains LOAD, RFO, and WRITE at caches that handle WRITE as a demand store.
Raw request counters include every request type.

| Profiler metric | Meaning |
| --- | --- |
| `demand` | Access, hit, miss, first-touch, and reuse counts. First touches are distinct physical blocks seen during measurement, including blocks warmed earlier. |
| `request_hits`, `request_misses` | Accepted hit and miss counts by ChampSim request type for the cache. |
| `reuses_per_block` | Number of blocks with each reuse count. The zero bucket contains single-reference blocks. |
| `hotness` | Number of blocks in the hottest 1% rounded up and their total references, ranked by frequency. |
| `reuse_distance`, `reuse_interval` | Distinct blocks and total references, respectively, between uses of the same block. Region results use only references attributed to that region. |
| `stride`, `stride_summary`, `stride_regularity` | Signed block deltas, same-line and adjacent-line transitions, and equal consecutive nonzero stride pairs. These are per core, with physical block deltas in aggregate output. |

Reuse distances and intervals are computed exactly and reported in inclusive
bins 0, 1, 2–3, 4–7, and so on. The distance CDF includes repeated references
only. Its points give the cumulative fraction at each bin's upper edge.
The report includes single-reference and hot-block access fractions, as well
as spatial fractions with explicit denominators. Undefined ratios are JSON
`null`.

The graph report uses the simulator's full detailed phase (`sim` counters in
ChampSim JSON), aligned with the cache observation window. On multicore runs
this extends through the last core's completion. It reports instructions, cycles,
and IPC per core, demand and request-type miss rates and MPKI, and average cache
miss latency and merges using ChampSim's existing definitions. It reports
single-core cycles per edge for a single core and aggregate core-cycles per
edge across all cores.

DRAM bandwidth uses completed read/write transfers and elapsed modeled time
in the detailed phase. Each completion counts one modeled burst at bus width
times burst length. Row-buffer hit rates use the row-buffer counters for bus
launches. Total DRAM traffic covers the whole run window, including writebacks,
prefetches, and page-table traffic. The bandwidth units are decimal GB/s.

Each distinct physical block uses one hash entry and one recency-tree node
per profiled stream. Enabling region attribution adds state for labeled
blocks at each profiled level. Use the LLC-only overlay to reduce host memory
when profiling large traces.
