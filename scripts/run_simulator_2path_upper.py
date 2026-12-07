#!/usr/bin/env python3
"""Run one frozen SimPoint for top-1 Jcache or ideal top-2 Jcache."""

import argparse
from datetime import datetime, timezone
import json
import os
from pathlib import Path
import socket
import subprocess
import time

from offline_common import atomic_json, sha256_file
from prepare_simulator_code import prepare, validate_register_map


def run_policy(binary, trace, disassembly, output, policy, warmup, measurement,
               frontend_profile="baseline", ideal_backend=False, fetch_blocks=2):
    output.mkdir(parents=True, exist_ok=True)
    code = output / "code.tsv"
    prepare(disassembly, code)
    result = output / "stats.json"
    log = output / "run.log"
    progress_file = output / "progress.log"
    if frontend_profile not in ("baseline", "downstream_relaxed"):
        raise ValueError(f"unknown frontend profile: {frontend_profile}")
    command = [
        str(binary), "--decoupled", "--code-map", str(code), "--no-repeat",
        "--progress-file", str(progress_file), "--progress-interval", "10000000",
        "--fetch-blocks", str(fetch_blocks), "--ftq-size", "64", "--prediction-latency", "1",
        "--btb-latency", "1", "--l0-btb-entries", "4096", "--l1-btb-entries", "65536",
        "--indirect-entries", "65536", "--indirect-ways", "16", "--indirect-targets", "8",
        "--ras-size", "64", "--warmup-instructions", str(warmup),
        "--simulation-instructions", str(measurement), "--json", str(result),
    ]
    if ideal_backend:
        command.append("--ideal-backend")
    if policy in ("jcache_top1", "jcache_2path"):
        command.append("--jcache-unbounded")
    if policy == "jcache_2path":
        command.append("--two-path")
    elif policy not in ("baseline", "jcache_top1"):
        raise ValueError("policy must be baseline, jcache_top1, or jcache_2path")
    command.append(str(trace))
    started = time.monotonic()
    atomic_json(output / "invocation.json", {
        "command": command,
        "policy": policy,
        "host": socket.gethostname(),
        "job_id": os.environ.get("SLURM_JOB_ID"),
        "started_utc": datetime.now(timezone.utc).isoformat(),
        "warmup_instructions": warmup,
        "simulation_instructions": measurement,
        "frontend_profile": frontend_profile,
        "ideal_backend": ideal_backend,
        "fetch_blocks": fetch_blocks,
    })
    with log.open("w") as stream:
        subprocess.run(command, stdout=stream, stderr=subprocess.STDOUT, check=True)
    document = json.loads(result.read_text())
    if len(document) != 1:
        raise ValueError("Expected one simulation phase in " + str(result))
    core = document[0]["roi"]["cores"][0]
    # The immediate-memory backend can retire a wider final batch than the
    # ordinary simulator, so allow a bounded tail overshoot while still
    # rejecting an ROI that ended on the wrong instruction count.
    max_overshoot = 256 if ideal_backend else 24
    if not measurement <= core["instructions"] <= measurement + max_overshoot:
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
    core["policy"] = policy
    return core, code


def main(args):
    manifest = args.manifest.resolve()
    dataset = manifest.parent
    document = json.loads(manifest.read_text())
    scope = json.loads(args.scope.read_text())
    if scope["manifest_sha256"] != sha256_file(manifest):
        raise ValueError("Manifest changed since scope freeze")
    point_ids = scope["point_ids"]
    if args.index < 0 or args.index >= len(point_ids):
        raise IndexError(f"point index {args.index} outside 0..{len(point_ids) - 1}")
    by_id = {point["id"]: point for point in document["points"]}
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

    if args.policy not in ("baseline", "jcache_top1", "jcache_2path"):
        raise ValueError("policy must be baseline, jcache_top1, or jcache_2path")
    output = args.output.resolve() / point_id.replace("/", "__") / args.policy
    output.mkdir(parents=True, exist_ok=True)
    binary = args.binary.resolve()
    result, code = run_policy(binary, trace, disassembly, output, args.policy, warmup, measurement,
                              args.frontend_profile, args.ideal_backend, args.fetch_blocks)
    trace_sha = sha256_file(trace)
    binary_sha = sha256_file(binary)
    code_sha = sha256_file(code)
    atomic_json(output / "provenance.json", {
        "point_id": point_id,
        "benchmark": point["benchmark"],
        "policy": args.policy,
        "frontend_profile": args.frontend_profile,
        "fetch_blocks": args.fetch_blocks,
        "manifest": str(manifest),
        "manifest_sha256": sha256_file(manifest),
        "scope": str(args.scope.resolve()),
        "scope_sha256": scope.get("scope_sha256"),
        "trace": str(trace),
        "trace_sha256": trace_sha,
        "trace_sha256_from_manifest": point["validation"]["trace_sha256"],
        "disassembly": str(disassembly),
        "code_map": str(code),
        "code_map_sha256": code_sha,
        "register_map": str(register_map),
        "register_map_sha256": register_sha,
        "binary": str(binary),
        "binary_sha256": binary_sha,
        "warmup_instructions": warmup,
        "simulation_instructions": measurement,
        "job_id": os.environ.get("SLURM_JOB_ID"),
        "created_utc": datetime.now(timezone.utc).isoformat(),
    })
    atomic_json(output / "RESULT.json", {
        "point_id": point_id,
        "benchmark": point["benchmark"],
        "policy": args.policy,
        "binary_sha256": binary_sha,
        "trace_sha256": trace_sha,
        "warmup_instructions": warmup,
        "simulation_instructions": measurement,
        "frontend_profile": args.frontend_profile,
        "result": result,
    })
    atomic_json(output / "COMPLETE.json", {
        "point_id": point_id,
        "benchmark": point["benchmark"],
        "policy": args.policy,
        "result": str(output / "RESULT.json"),
        "binary_sha256": binary_sha,
        "trace_sha256": trace_sha,
        "finished_utc": datetime.now(timezone.utc).isoformat(),
    })
    print(point_id, args.policy, "IPC", f"{result['ipc']:.6f}", flush=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--manifest", type=Path, default=Path("/scratch/workloads/frontend_trace/spec_cpu2026/dataset_422/manifest.json"))
    parser.add_argument("--scope", type=Path, required=True)
    parser.add_argument("--binary", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--policy", choices=("baseline", "jcache_top1", "jcache_2path"), required=True)
    parser.add_argument("--index", type=int, required=True)
    parser.add_argument("--frontend-profile", choices=("baseline", "downstream_relaxed"), default="baseline")
    parser.add_argument("--ideal-backend", action="store_true", help="Use the diagnostic immediate-memory backend upper bound")
    parser.add_argument("--fetch-blocks", type=int, choices=(1, 2, 4, 8, 16), default=2,
                        help="Number of frontend blocks that can be predicted/supplied per cycle")
    main(parser.parse_args())
