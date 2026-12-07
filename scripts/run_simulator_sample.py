#!/usr/bin/env python3
"""Run baseline K=1/K=2 and Jcache on one original SPEC26 point prefix."""

import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import time

from prepare_simulator_code import prepare, validate_register_map
from spec26_profile_worker import atomic_json


def digest(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def main(args):
    manifest = json.loads(args.manifest.read_text())
    point = manifest['points'][args.index]
    target = args.output.resolve() / point['id'].replace('/', '__')
    target.mkdir(parents=True, exist_ok=True)
    binary = args.binary.resolve()
    source_root = args.manifest.resolve().parent
    trace = source_root / point['binary_trace']
    source = source_root / point['region_disassembly']
    code = target / 'code.tsv'
    register_map = trace.parent / 'registers.tsv'
    register_map_sha = validate_register_map(register_map)
    prepare(source, code)
    binary_sha = digest(binary)
    results = {}
    for name, extra in [('baseline_k1', []), ('baseline_k2', ['--fetch-blocks', '2']), ('jcache', ['--jcache'])]:
        receipt_path = target / (name + '.done.json')
        if receipt_path.exists():
            previous = json.loads(receipt_path.read_text())
            if previous['binary_sha256'] == binary_sha:
                results[name] = previous
                continue
        attempt = target / (name + '.' + os.environ.get('SLURM_JOB_ID', 'local') + '.' + str(time.time_ns()))
        attempt.mkdir()
        result_json = attempt / 'stats.json'
        command = [str(binary), '--decoupled', '--code-map', str(code), '--no-repeat', '--hide-heartbeat',
                   '--warmup-instructions', str(args.warmup), '--simulation-instructions', str(args.measurement),
                   '--json', str(result_json), *extra, str(trace)]
        atomic_json(attempt / 'invocation.json', {'command': command, 'binary_sha256': binary_sha,
                    'scope': 'bounded prefix functionality; not original SimPoint ROI', 'source_point': point['id'],
                    'code_sha256': digest(code), 'job_id': os.environ.get('SLURM_JOB_ID')})
        started = time.monotonic()
        with (attempt / 'run.log').open('w') as log:
            subprocess.run(command, stdout=log, stderr=subprocess.STDOUT, check=True)
        stats = json.loads(result_json.read_text())[-1]['roi']['cores'][0]
        if not args.measurement <= stats['instructions'] <= args.measurement + 24:
            raise RuntimeError('Measurement ended early: ' + str(stats['instructions']))
        fe = stats['frontend']
        if sum(fe['rename_histogram']) != fe['cycles'] or fe['cycles'] != stats['cycles']:
            raise RuntimeError('Cycle accounting mismatch')
        if sum(i * count for i, count in enumerate(fe['rename_histogram'])) != fe['renamed_instructions']:
            raise RuntimeError('Rename accounting mismatch')
        receipt = {'point_id': point['id'], 'benchmark': point['benchmark'], 'policy': name,
                   'register_map': str(register_map), 'register_map_sha256': register_map_sha,
                   'binary_sha256': binary_sha, 'result_json': str(result_json), 'stats': stats,
                   'ipc': stats['instructions'] / stats['cycles'],
                   'rename_supply': fe['renamed_instructions'] / fe['cycles'],
                   'elapsed_seconds': time.monotonic() - started,
                   'warmup': args.warmup, 'measurement': args.measurement,
                   'scope': 'bounded prefix functionality; not original SimPoint ROI'}
        atomic_json(receipt_path, receipt)
        results[name] = receipt
        print(point['benchmark'], name, 'IPC', receipt['ipc'], flush=True)
    atomic_json(target / 'SAMPLE_DONE.json', {'point': point['id'], 'binary_sha256': binary_sha, 'results': results})


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--manifest', type=Path, default=Path('/scratch/workloads/frontend_trace/spec_cpu2026/dataset_422/manifest.json'))
    parser.add_argument('--binary', type=Path, default=Path('simulator/bin/frontend_w16'))
    parser.add_argument('--output', type=Path, default=Path('results/simulator/real_samples'))
    parser.add_argument('--index', type=int, required=True)
    parser.add_argument('--warmup', type=int, default=100000)
    parser.add_argument('--measurement', type=int, default=1000000)
    main(parser.parse_args())
