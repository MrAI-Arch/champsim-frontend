#!/usr/bin/env python3
"""Freeze and submit all selected SPEC26 points for direction-oracle trace-cache comparison."""

import argparse
from datetime import datetime, timezone
import hashlib
import json
from pathlib import Path
import subprocess

from offline_common import sha256_file

DEFAULT_BENCHMARKS = ["710.omnetpp_r", "723.llvm_r", "727.cppcheck_r"]


def submit_array(root, output, policy, scope, binary):
    policy_output = output / policy
    policy_output.mkdir(parents=True, exist_ok=True)
    (policy_output / "scope.json").write_text(json.dumps(scope, indent=2, ensure_ascii=False) + "\n")
    array = f"0-{scope['point_count'] - 1}"
    command = ["sbatch", "--parsable", "--partition=cpu-scavenger", "--cpus-per-task=1",
               "--mem=8G", "--time=08:00:00", "--requeue", "--array=" + array,
               "--chdir=" + str(root), "--output=" + str(policy_output / "slurm_%A_%a.log"),
               str(root / "slurm/simulator_roi.sbatch"), str(root), str(output), policy]
    result = subprocess.run(command, check=True, capture_output=True, text=True)
    job_id = result.stdout.strip().split(";")[0]
    if not job_id.isdigit():
        raise RuntimeError("Unexpected sbatch output: " + result.stdout)
    return job_id, command


def main(args):
    root = args.root.resolve()
    manifest = args.manifest.resolve()
    document = json.loads(manifest.read_text())
    if args.scope:
        frozen = json.loads(args.scope.read_text())
        if frozen.get("manifest_sha256") != sha256_file(manifest):
            raise ValueError("Frozen scope manifest does not match the requested manifest")
        by_id = {p["id"]: p for p in document["points"]}
        selected = [by_id[point_id] for point_id in frozen["point_ids"]]
    else:
        selected = [p for p in document["points"] if p["benchmark"] in args.benchmark]
        if args.limit is not None:
            selected = selected[:args.limit]
    if not selected:
        raise ValueError("No points selected")

    output = (root / args.output).resolve()
    output.mkdir(parents=True, exist_ok=True)
    scope = {
        "schema_version": 1,
        "created_utc": datetime.now(timezone.utc).isoformat(),
        "manifest": str(manifest),
        "manifest_sha256": sha256_file(manifest),
        "benchmarks": args.benchmark,
        "point_ids": [p["id"] for p in selected],
        "point_count": len(selected),
        "counts": {b: sum(p["benchmark"] == b for p in selected) for b in args.benchmark},
    }
    scope["scope_sha256"] = hashlib.sha256(json.dumps(scope, sort_keys=True).encode()).hexdigest()
    (output / "scope.json").write_text(json.dumps(scope, indent=2, ensure_ascii=False) + "\n")

    binary = root / "simulator/bin/frontend_w16"
    job_ids = {}
    commands = {}
    policies = ("perfect_direction_no_tc", "perfect_direction_tc")
    for policy in policies:
        job_ids[policy], commands[policy] = submit_array(root, output, policy, scope, binary)
    (output / "JOB.json").write_text(json.dumps({
        "job_ids": job_ids, "commands": commands, "benchmarks": args.benchmark,
        "counts": scope["counts"], "point_count": len(selected),
        "cpus_per_task": 1, "partition": "cpu-scavenger",
        "binary": str(binary.resolve()), "binary_sha256": sha256_file(binary),
        "scope_sha256": scope["scope_sha256"],
    }, indent=2) + "\n")
    print("Submitted", job_ids, "points", len(selected), scope["counts"], flush=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", type=Path, default=Path(__file__).resolve().parents[1])
    parser.add_argument("--manifest", type=Path, default=Path("/scratch/workloads/frontend_trace/spec_cpu2026/dataset_422/manifest.json"))
    parser.add_argument("--output", type=Path, default=Path("results/simulator/roi3_all"))
    parser.add_argument("--benchmark", action="append", default=None)
    parser.add_argument("--limit", type=int)
    parser.add_argument("--scope", type=Path, help="Use an existing frozen scope instead of selecting points")
    args = parser.parse_args()
    args.benchmark = args.benchmark or DEFAULT_BENCHMARKS
    if args.limit is not None and args.limit < 1:
        parser.error("--limit must be positive")
    main(args)
