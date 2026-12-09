#!/usr/bin/env python3
"""Summarize a ChampSim graph ROI and its memory_profile counters."""

import argparse
import csv
import json
from pathlib import Path


REQUEST_TYPES = ("LOAD", "RFO", "PREFETCH", "WRITE", "TRANSLATION")


def ratio(numerator, denominator):
    return numerator / denominator if denominator else None


def read_profiles(path):
    caches = {}
    with path.open(newline="") as profile:
        for row in csv.reader(line for line in profile if line.startswith("memprofile,")):
            _, cache, metric, scope, bucket, count = row
            values = caches.setdefault(cache, {}).setdefault(scope, {}).setdefault(metric, {})
            if bucket in values:
                raise ValueError(f"Duplicate profiler row for {cache}/{scope}/{metric}/{bucket}; supply one run")
            values[bucket] = int(count)
    if not caches:
        raise ValueError("No memprofile rows found")
    return caches


def cache_report(name, counters, instructions):
    request_types = {
        kind: {field: sum(counters[kind][field]) for field in ("hit", "miss", "miss_merge")} for kind in REQUEST_TYPES
    }
    for totals in request_types.values():
        totals["miss_rate"] = ratio(totals["miss"], totals["hit"] + totals["miss"])
        totals["mpki"] = ratio(1000 * totals["miss"], instructions)
    is_tlb = name in ("ITLB", "DTLB", "STLB") or name.endswith(("_ITLB", "_DTLB", "_STLB"))
    demand_types = ["LOAD", "RFO"]
    if is_tlb:
        demand_types.append("TRANSLATION")
    if counters["write is demand"]:
        demand_types.append("WRITE")
    hits = sum(request_types[kind]["hit"] for kind in demand_types)
    misses = sum(request_types[kind]["miss"] for kind in demand_types)
    return {
        "demand_hits": hits,
        "demand_misses": misses,
        "demand_miss_rate": ratio(misses, hits + misses),
        "demand_mpki": ratio(1000 * misses, instructions),
        "demand_miss_merges": sum(request_types[kind]["miss_merge"] for kind in demand_types),
        "average_miss_latency_cycles": counters["miss latency"],
        "requests_by_type": request_types,
    }


def cdf(histogram):
    bins = [(int(bucket.split("..")[1]), count) for bucket, count in histogram.items()]
    total = sum(count for _, count in bins)
    cumulative = 0
    points = []
    for upper, count in sorted(bins):
        cumulative += count
        points.append({"upper_blocks": upper, "cdf": cumulative / total})
    return points


def profile_report(scopes):
    streams = {}
    for scope, metrics in scopes.items():
        if "demand" not in metrics:
            continue
        demand = metrics["demand"]
        entry = {"demand": demand, "demand_miss_rate": ratio(demand["misses"], demand["accesses"])}
        if "first_touches" in demand:
            frequency = metrics.get("reuses_per_block", {})
            hotness = metrics["hotness"]
            entry.update(
                {
                    "single_reference_block_fraction": ratio(frequency.get("0", 0), demand["first_touches"]),
                    "reuse_frequency": frequency,
                    "reuse_distance_cdf": cdf(metrics.get("reuse_distance", {})),
                    "reuse_interval_histogram": metrics.get("reuse_interval", {}),
                    **hotness,
                    "top_1pct_access_fraction": ratio(hotness["top_1pct_accesses"], demand["accesses"]),
                    "stride_by_core": {},
                }
            )
        streams[scope] = entry

    for scope, metrics in scopes.items():
        if "stride_summary" not in metrics:
            continue
        region, _, cpu = scope.rpartition("/")
        counts = metrics["stride_summary"]
        pairs = metrics["stride_regularity"]
        streams[region or "all"]["stride_by_core"][cpu] = {
            **counts,
            **pairs,
            "same_line_fraction": ratio(counts["same_line"], counts["transitions"]),
            "adjacent_line_fraction": ratio(counts["adjacent_line"], counts["transitions"]),
            "repeated_nonzero_stride_fraction": ratio(pairs["matching_nonzero_pairs"], pairs["consecutive_nonzero_pairs"]),
            "signed_stride_histogram": metrics["stride"],
        }
    return streams


def dram_report(channels, elapsed_ps, edges):
    totals = {
        field: sum(channel[field] for channel in channels) for field in ("read bytes", "write bytes", "read transfers", "write transfers")
    }
    for direction, queue in (("read", "RQ"), ("write", "WQ")):
        hits = sum(channel[f"{queue} ROW_BUFFER_HIT"] for channel in channels)
        misses = sum(channel[f"{queue} ROW_BUFFER_MISS"] for channel in channels)
        totals[f"{direction}_row_buffer_hit_rate"] = ratio(hits, hits + misses)
        totals[f"{direction}_bytes_per_edge"] = ratio(totals[f"{direction} bytes"], edges)
        totals[f"{direction}_bandwidth_gb_s"] = ratio(1000 * totals[f"{direction} bytes"], elapsed_ps)
    total_bytes = totals["read bytes"] + totals["write bytes"]
    totals["bytes_per_edge"] = ratio(total_bytes, edges)
    totals["bandwidth_gb_s"] = ratio(1000 * total_bytes, elapsed_ps)
    return totals


def build_report(phase, profiles, kernel, graph, roi_label, work):
    # The simulator's full detailed phase matches the cache profiler's observation window.
    edges = work.get("edges_examined")
    sim = phase["sim"]
    cores = [{"cpu": cpu, **{key: core[key] for key in ("instructions", "cycles")}} for cpu, core in enumerate(sim["cores"])]
    instructions = sum(core["instructions"] for core in cores)
    for core in cores:
        core["ipc"] = ratio(core["instructions"], core["cycles"])
    elapsed_ps = phase["elapsed picoseconds"]
    caches = {name: cache_report(name, counters, instructions) for name, counters in sim.items() if name not in ("cores", "DRAM")}
    for name, scopes in profiles.items():
        stats = caches[name]
        streams = profile_report(scopes)
        cache_totals = scopes["all"]
        for kind in REQUEST_TYPES:
            expected = stats["requests_by_type"][kind]
            if cache_totals["request_hits"][kind] != expected["hit"] or cache_totals["request_misses"][kind] != expected["miss"]:
                raise ValueError(f"{name} request counters disagree between the profile and simulator JSON")
        stats["locality"] = streams
    return {
        "kernel": kernel,
        "graph": graph,
        "roi": roi_label,
        "traces": phase["traces"],
        "edges_examined": edges,
        "work": work,
        "elapsed_picoseconds": elapsed_ps,
        "instructions": instructions,
        "cores": cores,
        "instructions_per_edge": ratio(instructions, edges),
        "cycles_per_edge": ratio(cores[0]["cycles"], edges) if len(cores) == 1 else None,
        "aggregate_core_cycles_per_edge": ratio(sum(core["cycles"] for core in cores), edges),
        "edges_per_simulated_second": ratio(edges * 10**12, elapsed_ps) if edges is not None else None,
        "caches": caches,
        "dram": dram_report(sim["DRAM"], elapsed_ps, edges),
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--stats", type=Path, required=True, help="ChampSim --json output")
    parser.add_argument("--profile", type=Path, required=True, help="Simulation log or extracted memprofile CSV")
    parser.add_argument("--kernel", required=True)
    parser.add_argument("--graph", required=True)
    parser.add_argument("--roi-label", default="detailed", help="Application phase label, for example bfs-level-5")
    work_source = parser.add_mutually_exclusive_group()
    work_source.add_argument("--edges-examined", type=int, help="Measured edge examinations in the same detailed phase")
    work_source.add_argument("--work-stats", type=Path, help="Application counter JSON for the same detailed phase")
    args = parser.parse_args()
    try:
        work = {}
        if args.work_stats is not None:
            with args.work_stats.open() as counts:
                work = json.load(counts)
            if not isinstance(work, dict):
                raise ValueError("Application counters must be a JSON object")
        elif args.edges_examined is not None:
            work["edges_examined"] = args.edges_examined
        if "edges_examined" in work and (type(work["edges_examined"]) is not int or work["edges_examined"] < 0):
            raise ValueError("edges_examined must be a nonnegative integer")
        with args.stats.open() as stats:
            phases = json.load(stats)
        if len(phases) != 1:
            raise ValueError("Expected exactly one ChampSim detailed phase in the JSON")
        report = build_report(phases[0], read_profiles(args.profile), args.kernel, args.graph, args.roi_label, work)
    except (OSError, KeyError, ValueError, TypeError) as error:
        parser.error(str(error))
    print(json.dumps(report, indent=2, allow_nan=False))


if __name__ == "__main__":
    main()
