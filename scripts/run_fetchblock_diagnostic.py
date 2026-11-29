#!/usr/bin/env python3
"""Run one bounded fetch-block sensitivity point for the frontend upper bound."""

import argparse
import json
from datetime import datetime, timezone
from pathlib import Path
import socket
import subprocess


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--root", type=Path, required=True)
    parser.add_argument("--binary", type=Path, required=True)
    parser.add_argument("--trace", type=Path, required=True)
    parser.add_argument("--code-map", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--policy", choices=("baseline", "jcache_top1", "jcache_2path"), required=True)
    parser.add_argument("--fetch-blocks", type=int, choices=(2, 4, 8, 16), required=True)
    parser.add_argument("--warmup", type=int, default=100_000_000)
    parser.add_argument("--simulation", type=int, default=2_000_000)
    args = parser.parse_args()

    args.output.mkdir(parents=True, exist_ok=True)
    command = [
        str(args.binary), "--decoupled", "--code-map", str(args.code_map), "--no-repeat",
        "--fetch-blocks", str(args.fetch_blocks), "--ftq-size", "64",
        "--prediction-latency", "1", "--btb-latency", "1",
        "--l0-btb-entries", "4096", "--l1-btb-entries", "65536",
        "--indirect-entries", "65536", "--indirect-ways", "16", "--indirect-targets", "8",
        "--ras-size", "64", "--ideal-backend",
        "--warmup-instructions", str(args.warmup),
        "--simulation-instructions", str(args.simulation),
        "--progress-file", str(args.output / "progress.log"),
        "--progress-interval", "10000000", "--json", str(args.output / "stats.json"),
    ]
    if args.policy in ("jcache_top1", "jcache_2path"):
        command.append("--jcache-unbounded")
    if args.policy == "jcache_2path":
        command.append("--two-path")
    command.append(str(args.trace))

    (args.output / "invocation.json").write_text(json.dumps({
        "command": command,
        "policy": args.policy,
        "fetch_blocks": args.fetch_blocks,
        "warmup_instructions": args.warmup,
        "simulation_instructions": args.simulation,
        "host": socket.gethostname(),
        "job_id": __import__("os").environ.get("SLURM_JOB_ID"),
        "created_utc": datetime.now(timezone.utc).isoformat(),
    }, indent=2) + "\n")
    with (args.output / "run.log").open("w") as stream:
        subprocess.run(command, stdout=stream, stderr=subprocess.STDOUT, check=True)

    document = json.loads((args.output / "stats.json").read_text())
    result = document[0]["roi"]["cores"][0]
    frontend = result["frontend"]
    summary = {
        "policy": args.policy,
        "fetch_blocks": args.fetch_blocks,
        "instructions": result["instructions"],
        "cycles": result["cycles"],
        "ipc": result["instructions"] / result["cycles"],
        "basic_block_avg_length": frontend["basic_block_avg_length"],
        "avg_supplied_instructions_per_cycle": frontend["avg_supplied_instructions_per_cycle"],
        "frontend_bound_cycles": frontend["frontend_bound_cycles"],
        "frontend_block_limit_stall_cycles": frontend["frontend_block_limit_stall_cycles"],
        "frontend_supply_limited_cycles": frontend["frontend_supply_limited_cycles"],
        "frontend_supply_zero_cycles": frontend["frontend_supply_zero_cycles"],
        "frontend_queue_backpressure_cycles": frontend["frontend_queue_backpressure_cycles"],
        "backend_bound_cycles": frontend["backend_bound_cycles"],
        "bad_speculation_cycles": frontend["bad_speculation_cycles"],
        "jcache_hits": frontend["jcache_hits"],
        "jcache_instructions": frontend["jcache_instructions"],
        "two_path_alternate_hits": frontend["two_path_alternate_hits"],
        "target_misses": frontend["target_misses"],
        "btb_misses": frontend["btb_misses"],
    }
    (args.output / "SUMMARY.json").write_text(json.dumps(summary, indent=2) + "\n")
    print(json.dumps(summary, sort_keys=True), flush=True)


if __name__ == "__main__":
    main()
