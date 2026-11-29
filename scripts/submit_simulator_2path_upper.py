#!/usr/bin/env python3
"""Submit independent top-1 and ideal top-2 Jcache arrays."""

import argparse
from datetime import datetime, timezone
import json
from pathlib import Path
import subprocess

from offline_common import atomic_json, sha256_file


def main(args):
    root = args.root.resolve()
    source_scope = args.scope.resolve()
    scope = json.loads(source_scope.read_text())
    output = (root / args.output).resolve()
    output.mkdir(parents=True, exist_ok=True)
    scope["created_utc"] = datetime.now(timezone.utc).isoformat()
    scope["source_scope"] = str(source_scope)
    scope["source_scope_sha256"] = sha256_file(source_scope)
    (output / "scope.json").write_text(json.dumps(scope, indent=2, ensure_ascii=False) + "\n")
    binary = args.binary.resolve()
    policies = ("baseline", "jcache_top1", "jcache_2path") if args.include_baseline else ("jcache_top1", "jcache_2path")
    jobs = {}
    commands = {}
    for policy in policies:
        policy_output = output / policy
        policy_output.mkdir(parents=True, exist_ok=True)
        command = [
            "sbatch", "--parsable", "--partition=cpu-scavenger", "--cpus-per-task=1",
            "--mem=8G", "--time=08:00:00", "--requeue",
            f"--array=0-{scope['point_count'] - 1}", f"--chdir={root}",
            f"--output={policy_output}/slurm_%A_%a.log",
            str(root / "slurm/simulator_2path_upper.sbatch"), str(root), str(output),
            policy, str(binary), str(output / "scope.json"), args.frontend_profile, "1" if args.ideal_backend else "0",
            str(args.fetch_blocks),
        ]
        result = subprocess.run(command, check=True, capture_output=True, text=True)
        jobs[policy] = result.stdout.strip().split(";")[0]
        commands[policy] = command
    atomic_json(output / "JOB.json", {
        "job_ids": jobs,
        "commands": commands,
        "scope": str(output / "scope.json"),
        "scope_sha256": sha256_file(output / "scope.json"),
        "binary": str(binary),
        "binary_sha256": sha256_file(binary),
        "point_count": scope["point_count"],
        "frontend_profile": args.frontend_profile,
        "ideal_backend": args.ideal_backend,
        "fetch_blocks": args.fetch_blocks,
        "cpus_per_task": 1,
        "partition": "cpu-scavenger",
        "created_utc": datetime.now(timezone.utc).isoformat(),
    })
    print("Submitted", jobs, "points", scope["point_count"], flush=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", type=Path, default=Path(__file__).resolve().parents[1])
    parser.add_argument("--scope", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--binary", type=Path, required=True)
    parser.add_argument("--frontend-profile", choices=("baseline", "downstream_relaxed"), default="baseline")
    parser.add_argument("--ideal-backend", action="store_true", help="Use the diagnostic immediate-memory backend upper bound")
    parser.add_argument("--fetch-blocks", type=int, choices=(1, 2, 4, 8, 16), default=2)
    parser.add_argument("--include-baseline", action="store_true", help="Also submit the no-Jcache baseline policy")
    main(parser.parse_args())
