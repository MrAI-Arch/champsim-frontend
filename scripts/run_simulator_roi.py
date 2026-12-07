#!/usr/bin/env python3
"""Run one frozen SPEC26 SimPoint with perfect direction, with and without Jcache."""

import argparse
from datetime import datetime, timezone
import hashlib
import json
import os
from pathlib import Path
import socket
import subprocess
import time

from offline_common import atomic_json, sha256_file
from prepare_simulator_code import prepare, validate_register_map


def run_policy(binary, trace, code, output, policy, warmup, measurement):
    result = output / "stats.json"
    log = output / "run.log"
    progress_file = output / "progress.log"
    command = [str(binary), "--decoupled", "--code-map", str(code), "--no-repeat",
               "--progress-file", str(progress_file), "--progress-interval", "10000000",
               "--fetch-blocks", "2", "--ftq-size", "64", "--prediction-latency", "1", "--btb-latency", "1",
               "--l0-btb-entries", "4096", "--l1-btb-entries", "65536",
               "--indirect-entries", "65536", "--indirect-ways", "16", "--indirect-targets", "8", "--ras-size", "64",
               "--warmup-instructions", str(warmup),
               "--simulation-instructions", str(measurement), "--json", str(result)]
    if policy == "perfect_direction_tc":
        command.append("--jcache-unbounded")
    command.append(str(trace))
    started = time.monotonic()
    atomic_json(output / "invocation.json", {
        "command": command, "policy": policy, "host": socket.gethostname(),
        "job_id": os.environ.get("SLURM_JOB_ID"),
        "started_utc": datetime.now(timezone.utc).isoformat(),
        "warmup_instructions": warmup, "simulation_instructions": measurement,
    })
    with log.open("w") as stream:
        subprocess.run(command, stdout=stream, stderr=subprocess.STDOUT, check=True)
    document = json.loads(result.read_text())
    if len(document) != 1:
        raise ValueError("Expected one simulation phase in " + str(result))
    core = document[0]["roi"]["cores"][0]
    if not measurement <= core["instructions"] <= measurement + 24:
        raise ValueError(f"wrong ROI instruction count for {policy}: {core['instructions']}")
    fe = core["frontend"]
    if sum(fe["rename_histogram"]) != fe["cycles"]:
        raise ValueError("frontend cycle accounting mismatch")
    if sum(i * count for i, count in enumerate(fe["rename_histogram"])) != fe["renamed_instructions"]:
        raise ValueError("frontend rename accounting mismatch")
    if fe["cycles"] != core["cycles"]:
        raise ValueError("core/frontend cycle accounting mismatch")
    core["ipc"] = core["instructions"] / core["cycles"]
    core["elapsed_seconds"] = time.monotonic() - started
    return core


def main(args):
    dataset = args.manifest.resolve().parent
    manifest = json.loads(args.manifest.read_text())
    if args.scope:
        scope = json.loads(args.scope.read_text())
        if scope["manifest_sha256"] != sha256_file(args.manifest):
            raise ValueError("Manifest changed since scope freeze")
        point_ids = scope["point_ids"]
    else:
        benchmark = args.benchmark or ["710.omnetpp_r", "723.llvm_r", "727.cppcheck_r"]
        point_ids = [point["id"] for point in manifest["points"] if point["benchmark"] in benchmark]
    by_id = {point["id"]: point for point in manifest["points"]}
    if args.index < 0 or args.index >= len(point_ids):
        raise IndexError(f"point index {args.index} outside 0..{len(point_ids) - 1}")
    point_id = point_ids[args.index]
    point = by_id[point_id]
    point_dir = dataset / point["binary_trace"].rsplit("/", 1)[0]
    trace = dataset / point["binary_trace"]
    disassembly = dataset / point["region_disassembly"]
    params = json.loads((point_dir / "simulation_parameters.json").read_text())
    warmup = int(params["warmup_instructions"])
    measurement = int(params["simulation_instructions"])
    register_map = point_dir / "registers.tsv"
    register_sha = validate_register_map(register_map)

    output = args.output.resolve() / point_id.replace("/", "__")
    output.mkdir(parents=True, exist_ok=True)
    code = output / "code.tsv"
    prepare(disassembly, code)
    binary = args.binary.resolve()
    manifest_sha = sha256_file(args.manifest)
    trace_sha = sha256_file(trace)
    code_sha = sha256_file(code)
    binary_sha = sha256_file(binary)
    atomic_json(output / "provenance.json", {
        "point_id": point_id, "benchmark": point["benchmark"], "target": output.name,
        "manifest": str(args.manifest), "manifest_sha256": manifest_sha,
        "trace": str(trace), "trace_sha256": trace_sha,
        "trace_sha256_from_manifest": point["validation"]["trace_sha256"],
        "disassembly": str(disassembly), "code_map": str(code), "code_map_sha256": code_sha,
        "register_map": str(register_map), "register_map_sha256": register_sha,
        "binary": str(binary), "binary_sha256": binary_sha,
        "warmup_instructions": warmup, "simulation_instructions": measurement,
        "job_id": os.environ.get("SLURM_JOB_ID"),
        "created_utc": datetime.now(timezone.utc).isoformat(),
    })
    if args.policy == "both":
        policies = ("perfect_direction_no_tc", "perfect_direction_tc")
    else:
        policies = (args.policy,)

    results = {}
    for policy in policies:
        policy_dir = output / policy
        policy_dir.mkdir(exist_ok=True)
        results[policy] = run_policy(binary, trace, code, policy_dir, policy, warmup, measurement)
        print(point_id, policy, "IPC", f"{results[policy]['ipc']:.6f}", flush=True)

    if args.policy != "both":
        atomic_json(output / "RESULT.json", {
            "target": output.name, "point_id": point_id, "benchmark": point["benchmark"],
            "policy": args.policy, "binary_sha256": binary_sha, "trace_sha256": trace_sha,
            "warmup_instructions": warmup, "simulation_instructions": measurement,
            "result": results[args.policy],
        })
        atomic_json(output / "COMPLETE.json", {
            "target": output.name, "point_id": point_id, "benchmark": point["benchmark"],
            "policy": args.policy, "result": str(output / args.policy / "stats.json"),
            "binary_sha256": binary_sha, "trace_sha256": trace_sha,
            "finished_utc": datetime.now(timezone.utc).isoformat(),
        })
        return

    base, tc = results["perfect_direction_no_tc"], results["perfect_direction_tc"]
    summary = {
        "target": output.name, "point_id": point_id, "benchmark": point["benchmark"],
        "binary_sha256": binary_sha, "trace_sha256": trace_sha, "code_map_sha256": code_sha,
        "warmup_instructions": warmup, "simulation_instructions": measurement,
        "perfect_direction_no_tc": base, "perfect_direction_tc": tc,
        "delta": {
            "ipc_gain": tc["ipc"] / base["ipc"] - 1.0,
            "cycle_reduction": 1.0 - tc["cycles"] / base["cycles"],
            "rename_supply_gain": (tc["frontend"]["renamed_instructions"] / tc["cycles"])
                                  / (base["frontend"]["renamed_instructions"] / base["cycles"]) - 1.0,
            "jcache_hit_rate": (tc["frontend"]["jcache_hits"] / tc["frontend"]["jcache_lookups"]
                                if tc["frontend"]["jcache_lookups"] else 0.0),
            "jcache_supplied_instructions": tc["frontend"]["jcache_instructions"],
            "basic_block_avg_length_no_tc": base["frontend"].get("basic_block_avg_length", 0.0),
            "basic_block_avg_length_tc": tc["frontend"].get("basic_block_avg_length", 0.0),
            "avg_supplied_instructions_per_cycle_no_tc": base["frontend"].get("avg_supplied_instructions_per_cycle", 0.0),
            "avg_supplied_instructions_per_cycle_tc": tc["frontend"].get("avg_supplied_instructions_per_cycle", 0.0),
        },
    }
    atomic_json(output / "RESULT.json", summary)
    atomic_json(output / "COMPLETE.json", {
        "target": output.name, "point_id": point_id, "result": str(output / "RESULT.json"),
        "binary_sha256": binary_sha, "trace_sha256": trace_sha,
        "finished_utc": datetime.now(timezone.utc).isoformat(),
    })


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--manifest", type=Path, default=Path("/scratch/workloads/frontend_trace/spec_cpu2026/dataset_422/manifest.json"))
    parser.add_argument("--binary", type=Path, default=Path("simulator/bin/frontend_w16"))
    parser.add_argument("--output", type=Path, default=Path("results/simulator/roi3_all"))
    parser.add_argument("--index", type=int, required=True,
                        help="Index in the frozen point scope")
    parser.add_argument("--scope", type=Path,
                        help="Frozen scope JSON produced by submit_simulator_roi.py")
    parser.add_argument("--policy", choices=("both", "perfect_direction_no_tc", "perfect_direction_tc"), default="both",
                        help="Run one policy independently, or both policies in one task")
    parser.add_argument("--benchmark", action="append",
                        help="Benchmark filter when --scope is omitted")
    main(parser.parse_args())
