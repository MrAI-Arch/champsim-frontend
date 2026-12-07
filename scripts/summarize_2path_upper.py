#!/usr/bin/env python3
"""Aggregate the independent ideal 2-path simulator arrays."""

import argparse
import csv
import json
from collections import defaultdict
from pathlib import Path


def read_results(root, policy):
    result = []
    for path in sorted(root.glob(f"*/{policy}/RESULT.json")):
        document = json.loads(path.read_text())
        result.append(document)
    return result


def weighted(rows, key, default=0.0):
    numerator = denominator = 0.0
    for row in rows:
        weight = float(row["weight"])
        value = float(row["result"].get(key, default))
        numerator += weight * value
        denominator += weight
    return numerator / denominator if denominator else 0.0


def weighted_ratio(rows, numerator, denominator):
    n = d = 0.0
    for row in rows:
        weight = float(row["weight"])
        result = row["result"]
        n += weight * float(result.get(numerator, 0.0))
        d += weight * float(result.get(denominator, 0.0))
    return n / d if d else 0.0


def main(args):
    root = args.root.resolve()
    scope = json.loads((root / "scope.json").read_text())
    manifest = json.loads(args.manifest.read_text())
    by_id = {point["id"]: point for point in manifest["points"]}
    weights = {point_id: float(by_id[point_id]["weight"]) for point_id in scope["point_ids"]}
    tables = {}
    for policy in ("jcache_top1", "jcache_2path"):
        tables[policy] = []
        for item in read_results(root, policy):
            item["weight"] = weights[item["point_id"]]
            tables[policy].append(item)

    summaries = []
    for benchmark in scope["benchmarks"]:
        base = [item for item in tables["jcache_top1"] if item["benchmark"] == benchmark]
        two = [item for item in tables["jcache_2path"] if item["benchmark"] == benchmark]
        if not base or not two:
            continue
        base_by_id = {item["point_id"]: item for item in base}
        two_by_id = {item["point_id"]: item for item in two}
        paired = [
            {"weight": item["weight"], "result": {
                "base_cycles": base_by_id[item["point_id"]]["result"]["cycles"],
                "two_cycles": two_by_id[item["point_id"]]["result"]["cycles"],
                "base_ipc": base_by_id[item["point_id"]]["result"]["ipc"],
                "two_ipc": two_by_id[item["point_id"]]["result"]["ipc"],
                "base_supply": base_by_id[item["point_id"]]["result"]["frontend"]["fetched_instructions"],
                "two_supply": two_by_id[item["point_id"]]["result"]["frontend"]["fetched_instructions"],
                "base_frontend_bound": base_by_id[item["point_id"]]["result"]["frontend"]["frontend_bound_cycles"],
                "two_frontend_bound": two_by_id[item["point_id"]]["result"]["frontend"]["frontend_bound_cycles"],
                "base_recovery": base_by_id[item["point_id"]]["result"]["frontend"]["frontend_recovery_stall_cycles"],
                "two_recovery": two_by_id[item["point_id"]]["result"]["frontend"]["frontend_recovery_stall_cycles"],
                "two_path_hits": two_by_id[item["point_id"]]["result"]["frontend"].get("two_path_hits", 0),
                "two_path_primary_hits": two_by_id[item["point_id"]]["result"]["frontend"].get("two_path_primary_hits", 0),
                "two_path_alternate_hits": two_by_id[item["point_id"]]["result"]["frontend"].get("two_path_alternate_hits", 0),
                "two_path_misses": two_by_id[item["point_id"]]["result"]["frontend"].get("two_path_misses", 0),
                "two_path_lookups": two_by_id[item["point_id"]]["result"]["frontend"].get("two_path_lookups", 0),
                "two_path_candidates": two_by_id[item["point_id"]]["result"]["frontend"].get("two_path_candidates", 0),
                "base_jcache_hits": base_by_id[item["point_id"]]["result"]["frontend"]["jcache_hits"],
                "base_jcache_lookups": base_by_id[item["point_id"]]["result"]["frontend"].get("jcache_lookups", 0),
                "two_jcache_hits": two_by_id[item["point_id"]]["result"]["frontend"]["jcache_hits"],
                "two_jcache_lookups": two_by_id[item["point_id"]]["result"]["frontend"].get("jcache_lookups", 0),
                "base_jcache_mismatches": base_by_id[item["point_id"]]["result"]["frontend"].get("jcache_path_mismatches", 0),
                "two_jcache_mismatches": two_by_id[item["point_id"]]["result"]["frontend"].get("jcache_path_mismatches", 0),
            }}
            for item in base
            if item["point_id"] in two_by_id
        ]
        summaries.append({
            "benchmark": benchmark,
            "points": len(paired),
            "base_cycles": weighted(paired, "base_cycles"),
            "two_cycles": weighted(paired, "two_cycles"),
            "cycle_reduction": 1.0 - weighted(paired, "two_cycles") / weighted(paired, "base_cycles"),
            "base_ipc": weighted(paired, "base_ipc"),
            "two_ipc": weighted(paired, "two_ipc"),
            "ipc_gain": weighted(paired, "two_ipc") / weighted(paired, "base_ipc") - 1.0,
            "base_supply_per_cycle": weighted_ratio(paired, "base_supply", "base_cycles"),
            "two_supply_per_cycle": weighted_ratio(paired, "two_supply", "two_cycles"),
            "base_frontend_bound_fraction": weighted_ratio(paired, "base_frontend_bound", "base_cycles"),
            "two_frontend_bound_fraction": weighted_ratio(paired, "two_frontend_bound", "two_cycles"),
            "base_recovery_fraction": weighted_ratio(paired, "base_recovery", "base_cycles"),
            "two_recovery_fraction": weighted_ratio(paired, "two_recovery", "two_cycles"),
            "two_path_hit_rate": weighted_ratio(paired, "two_path_hits", "two_path_lookups"),
            "two_path_primary_fraction": weighted_ratio(paired, "two_path_primary_hits", "two_path_hits"),
            "two_path_alternate_fraction": weighted_ratio(paired, "two_path_alternate_hits", "two_path_hits"),
            "two_path_miss_rate": weighted_ratio(paired, "two_path_misses", "two_path_lookups"),
            "two_path_candidates_per_lookup": weighted_ratio(paired, "two_path_candidates", "two_path_lookups"),
            "base_jcache_hit_rate": weighted_ratio(paired, "base_jcache_hits", "base_jcache_lookups"),
            "two_jcache_hit_rate": weighted_ratio(paired, "two_jcache_hits", "two_jcache_lookups"),
            "base_jcache_mismatches": weighted(paired, "base_jcache_mismatches"),
            "two_jcache_mismatches": weighted(paired, "two_jcache_mismatches"),
        })

    output = root / "summary.json"
    output.write_text(json.dumps({"scope": scope, "benchmarks": summaries}, indent=2, ensure_ascii=False) + "\n")
    with (root / "benchmark_summary.csv").open("w", newline="") as stream:
        if summaries:
            writer = csv.DictWriter(stream, fieldnames=list(summaries[0]))
            writer.writeheader()
            writer.writerows(summaries)
    # Preserve the provenance and completion counts in a compact receipt.
    receipt = {
        "scope_sha256": scope.get("scope_sha256"),
        "point_count": scope["point_count"],
        "policies": {},
        "errors": [],
    }
    for policy in ("jcache_top1", "jcache_2path"):
        complete = sorted(root.glob(f"*/{policy}/COMPLETE.json"))
        results = sorted(root.glob(f"*/{policy}/RESULT.json"))
        hashes = sorted({json.loads(path.read_text()).get("binary_sha256") for path in complete})
        receipt["policies"][policy] = {
            "complete": len(complete),
            "results": len(results),
            "binary_sha256": hashes,
        }
        if len(complete) != scope["point_count"] or len(results) != scope["point_count"]:
            receipt["errors"].append(f"{policy}: expected {scope['point_count']} complete/results")
    (root / "FINAL_VERIFIED.json").write_text(json.dumps(receipt, indent=2, ensure_ascii=False) + "\n")
    print(json.dumps(summaries, indent=2, ensure_ascii=False))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("root", type=Path)
    parser.add_argument("--manifest", type=Path, default=Path("/scratch/workloads/frontend_trace/spec_cpu2026/dataset_422/manifest.json"))
    main(parser.parse_args())
