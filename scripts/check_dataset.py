#!/usr/bin/env python3
"""Locate frozen SPEC26 points and check paths and small metadata hashes."""

import argparse
import csv
import hashlib
import json
import os
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--catalog", type=Path, default=ROOT / "data/spec26")
    parser.add_argument("--dataset", type=Path,
                        default=Path(os.environ.get("SPEC26_DATASET", "/scratch/workloads/frontend_trace/spec_cpu2026/dataset_422")))
    parser.add_argument("--point", help="Print the resolved paths and parameters for one exact point ID")
    args = parser.parse_args()
    locations = json.loads((args.catalog / "locations.json").read_text())
    manifest = args.dataset / "manifest.json"
    if hashlib.sha256(manifest.read_bytes()).hexdigest() != locations["manifest_sha256"]:
        raise ValueError("Dataset manifest differs from the frozen catalog")
    with (args.catalog / "points.tsv").open() as stream:
        rows = list(csv.DictReader(stream, delimiter="\t"))
    if args.point:
        rows = [row for row in rows if row["point_id"] == args.point]
        if not rows:
            parser.error("Point ID does not exist in the frozen catalog: " + args.point)
    errors = []
    resolved = []
    for row in rows:
        paths = {key: args.dataset / row[key + "_relative"] for key in
                 ("binary_trace", "pt_trace", "region_disassembly", "register_map", "simulation_parameters")}
        for key, path in paths.items():
            if not path.is_file():
                errors.append("missing " + str(path))
            elif key in ("register_map", "simulation_parameters"):
                if hashlib.sha256(path.read_bytes()).hexdigest() != row[key + "_sha256"]:
                    errors.append("metadata changed: " + str(path))
            elif path.stat().st_size != int(row[key + "_bytes"]):
                errors.append("size changed: " + str(path))
        if args.point:
            resolved.append({"point_id": row["point_id"],
                             "weight_within_command": float(row["weight_within_command"]),
                             **{key: str(path) for key, path in paths.items()},
                             "parameters": json.loads(paths["simulation_parameters"].read_text()),
                             "trace_sha256_from_manifest": row["trace_sha256_from_manifest"]})
    print(json.dumps({"dataset": str(args.dataset), "points_checked": len(rows),
                      "bulk_trace_hashes_recomputed": False, "errors": errors,
                      **({"point": resolved[0]} if args.point else {})}, indent=2))
    if errors:
        raise SystemExit(1)


if __name__ == "__main__":
    main()
