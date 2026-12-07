#!/usr/bin/env python3
"""Export SPEC26 paths and small metadata without copying trace contents."""

import argparse
import collections
import csv
from datetime import datetime, timezone
import hashlib
import json
from pathlib import Path
import shutil


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def export(dataset, output):
    dataset = dataset.resolve()
    output.mkdir(parents=True, exist_ok=True)
    manifest = dataset / "manifest.json"
    points = json.loads(manifest.read_text())["points"]
    rows, missing = [], []
    sizes = collections.Counter()
    command_mass = collections.defaultdict(float)
    benchmark_counts = collections.Counter()
    for point in points:
        point_id = point["id"]
        relative = Path(point["binary_trace"]).parent
        directory = dataset / relative
        metadata = output / "points" / point_id
        metadata.mkdir(parents=True, exist_ok=True)
        parameters = json.loads((directory / "simulation_parameters.json").read_text())
        row = {
            "point_id": point_id,
            "benchmark": point["benchmark"],
            "command_id": point_id.split("/")[0],
            "weight_within_command": point["weight"],
            "original_weight": parameters["original_weight"],
            "warmup_instructions": parameters["warmup_instructions"],
            "simulation_instructions": parameters["simulation_instructions"],
            "lookahead_instructions": parameters["lookahead_instructions"],
            "trace_sha256_from_manifest": point["validation"]["trace_sha256"],
            "pt_sha256_from_manifest": point["validation"]["pt_sha256"],
            "records_from_manifest": point["validation"]["records"],
        }
        for key in ("binary_trace", "pt_trace", "region_disassembly"):
            path = dataset / point[key]
            row[key] = str(path)
            row[key + "_relative"] = point[key]
            row[key + "_bytes"] = path.stat().st_size if path.is_file() else 0
            if not path.is_file():
                missing.append(str(path))
            sizes[key] += row[key + "_bytes"]
        for name in ("simulation_parameters.json", "registers.tsv"):
            path = directory / name
            shutil.copy2(path, metadata / name)
            key = "simulation_parameters" if name.endswith("json") else "register_map"
            row[key] = str(path)
            row[key + "_relative"] = str(relative / name)
            row[key + "_sha256"] = digest(path)
        rows.append(row)
        command_mass[row["command_id"]] += point["weight"]
        benchmark_counts[point["benchmark"]] += 1
    if missing:
        raise FileNotFoundError("Missing dataset files: " + ", ".join(missing[:10]))
    for name in ("manifest.json", "trace_paths.tsv", "README.txt", "VERIFIED.json"):
        shutil.copy2(dataset / name, output / name)
    with (output / "points.tsv").open("w", newline="") as stream:
        writer = csv.DictWriter(stream, fieldnames=list(rows[0]), delimiter="\t", lineterminator="\n")
        writer.writeheader()
        writer.writerows(rows)
    with (output / "command_mass.tsv").open("w", newline="") as stream:
        writer = csv.writer(stream, delimiter="\t", lineterminator="\n")
        writer.writerow(("command_id", "retained_mass", "omitted_mass"))
        for command, mass in sorted(command_mass.items()):
            writer.writerow((command, mass, max(0.0, 1.0 - mass)))
    locations = {
        "generated_utc": datetime.now(timezone.utc).isoformat(),
        "dataset_root": str(dataset),
        "spec_root": "/scratch/workloads/frontend_trace/spec_cpu2026/spec",
        "dataset_spec_root": str(dataset / "spec"),
        "manifest_sha256": digest(manifest),
        "points": len(points),
        "commands": len(command_mass),
        "benchmarks": dict(sorted(benchmark_counts.items())),
        "total_bytes": dict(sizes),
        "trace_hash_source": "Existing manifest validation receipts; bulk traces were not rehashed during export.",
        "contents": "Paths, weights, original manifest, register maps, simulation parameters and original verification receipt.",
        "external_contents": "Trace payloads, per-point disassembly, SPEC programs, source, input data, ELF images and bulk profiles remain at dataset_root.",
    }
    (output / "locations.json").write_text(json.dumps(locations, indent=2) + "\n")
    return locations


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--dataset", type=Path, default=Path("/scratch/workloads/frontend_trace/spec_cpu2026/dataset_422"))
    parser.add_argument("--output", type=Path, default=Path("data/spec26"))
    args = parser.parse_args()
    print(json.dumps(export(args.dataset, args.output), indent=2))
