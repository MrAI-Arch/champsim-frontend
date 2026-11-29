#!/usr/bin/env python3
"""Measure native SPEC frontend bottlenecks on a fixed CPU model with perf TMA."""

import argparse
import ctypes
from datetime import datetime, timezone
import fcntl
import json
import math
import os
from pathlib import Path
import re
import socket
import subprocess
import time

from spec26_profile_worker import atomic_json, prepare_work, sha256, ENV

METRIC_MAP = {
    'tma_frontend_bound': 'frontend_bound', 'tma_fetch_latency': 'frontend_latency',
    'tma_fetch_bandwidth': 'frontend_bandwidth', 'tma_backend_bound': 'backend_bound',
    'tma_bad_speculation': 'bad_speculation',
}
METRICS = ','.join(METRIC_MAP)


def parse_perf(path):
    records, metrics, events = [], {}, {}
    for line in Path(path).read_text().splitlines():
        if not line.startswith('{'):
            continue
        row = json.loads(line)
        records.append(row)
        unit = row.get('metric-unit', '')
        for perf_name, name in METRIC_MAP.items():
            if unit.endswith(' ' + perf_name):
                value = float(row['metric-value']) / 100
                if not math.isfinite(value) or not -.01 <= value <= 1.01:
                    raise ValueError('Invalid perf metric ' + perf_name)
                metrics[name] = value
        if 'counter-value' in row:
            raw = row['counter-value']
            if raw.startswith('<') or float(row.get('pcnt-running', 0)) < 90:
                raise ValueError('Unsupported or heavily multiplexed PMU events: ' + str(row))
            events.setdefault(row['event'], float(raw))
    if len(metrics) != len(METRIC_MAP) or not events.get('slots', 0):
        raise ValueError('Missing topdown metrics or slot count')
    if not events.get('topdown-retiring', 0):
        raise ValueError('Missing retiring slots')
    # Retiring comes from the same metric-group snapshot, avoiding a second pass.
    metrics['retiring'] = events['topdown-retiring'] / events['slots']
    metrics['topdown_sum'] = sum(metrics[name] for name in
                                 ['frontend_bound', 'backend_bound', 'bad_speculation', 'retiring'])
    metrics['frontend_components_sum'] = metrics['frontend_latency'] + metrics['frontend_bandwidth']
    return metrics, events, records


def native_task(args, task):
    target = args.output / task['id']
    target.mkdir(parents=True, exist_ok=True)
    receipt_path = target / 'NATIVE_DONE.json'
    if receipt_path.exists():
        receipt = json.loads(receipt_path.read_text())
        if sha256(receipt['perf_json']) == receipt['perf_sha256']:
            print('Already complete native:', task['id'], flush=True)
            return 0
        raise ValueError('Modified perf output: ' + task['id'])
    cpuinfo = subprocess.run(['lscpu', '-J'], check=True, capture_output=True, text=True)
    cpu = {row['field'].rstrip(':'): row['data'] for row in json.loads(cpuinfo.stdout)['lscpu']}
    if cpu.get('Vendor ID') != 'GenuineIntel' or cpu.get('CPU family') != '6' or cpu.get('Model') != '207':
        raise ValueError('Screening requires Sapphire Rapids model207: ' + str(cpu.get('Model name')))
    # A unique Linux core-scheduling cookie prevents unrelated sibling-SMT work
    # from co-running with this process tree, without requesting a second CPU.
    libc = ctypes.CDLL(None, use_errno=True)
    if libc.prctl(62, 1, 0, 0, 0) != 0:
        raise OSError(ctypes.get_errno(), 'PR_SCHED_CORE_CREATE failed')
    allowed = sorted(os.sched_getaffinity(0))
    os.sched_setaffinity(0, {allowed[0]})
    attempt_name = '{}-{}-{}'.format(os.environ.get('SLURM_JOB_ID', 'local'),
                                    os.environ.get('SLURM_RESTART_COUNT', '0'), time.time_ns())
    attempt = target / 'attempts' / attempt_name
    attempt.mkdir(parents=True)
    work = args.work / task['id'] / attempt_name
    work.parent.mkdir(parents=True, exist_ok=True)
    print('Native copy:', task['id'], flush=True)
    prepare_work(task, work)
    command_args = task['argv'].copy()
    candidate = work / Path(command_args[0]).name
    if candidate.is_file():
        command_args[0] = str(candidate)
    env = dict(ENV, HOME=str(attempt / 'runtime-home'))
    Path(env['HOME']).mkdir()
    perf_file = attempt / 'perf.jsonl'
    command = ['perf', 'stat', '-j', '--all-user', '-M', METRICS,
               '--output', str(perf_file)]
    if args.timeout_ms:
        command += ['--timeout', str(args.timeout_ms)]
    command += ['--'] + command_args
    started = time.monotonic()
    provenance = {'task_id': task['id'], 'benchmark': task['benchmark'],
                  'started_utc': datetime.now(timezone.utc).isoformat(), 'host': socket.gethostname(),
                  'cpu': cpu, 'affinity': sorted(os.sched_getaffinity(0)),
                  'core_scheduling': 'unique inherited cookie', 'command': command,
                  'job_id': os.environ.get('SLURM_JOB_ID'), 'env': env,
                  'measurement_scope': 'bounded_native_smoke' if args.timeout_ms else 'whole_reference_command',
                  'exe_sha256': sha256(command_args[0]), 'manifest_sha256': sha256(args.manifest)}
    atomic_json(target / 'RUNNING.json', provenance)
    atomic_json(attempt / 'invocation.json', provenance)
    stdin = (work / task['stdin']).open('rb') if task.get('stdin') else subprocess.DEVNULL
    try:
        print('Native measurement:', task['id'], flush=True)
        with (attempt / 'stdout.log').open('w') as stdout, (attempt / 'stderr.log').open('w') as stderr:
            result = subprocess.run(command, cwd=work, env=env, stdin=stdin, stdout=stdout, stderr=stderr)
    finally:
        if hasattr(stdin, 'close'):
            stdin.close()
    if result.returncode and not (args.timeout_ms and result.returncode == 124):
        raise RuntimeError('Native benchmark/perf exit=' + str(result.returncode))
    metrics, events, records = parse_perf(perf_file)
    provenance.update(finished_utc=datetime.now(timezone.utc).isoformat(),
                      elapsed_seconds=time.monotonic() - started, exit_code=result.returncode,
                      metrics=metrics, events=events, perf_json=str(perf_file),
                      perf_sha256=sha256(perf_file),
                      classification='frontend_bound_candidate' if metrics['frontend_bound'] >= .2 else 'below_frontend_threshold',
                      selection_threshold=.2,
                      classification_note='Native Sapphire Rapids user-space PMU screening, not a16-wide simulated core; branch bad speculation reported separately.')
    atomic_json(receipt_path, provenance)
    (target / 'RUNNING.json').unlink(missing_ok=True)
    (target / 'FAILED.json').unlink(missing_ok=True)
    print('Native complete:', task['id'], 'FE={:.1%}'.format(metrics['frontend_bound']), flush=True)
    return 0


def main(args):
    args.manifest = args.manifest.resolve()
    args.output = args.output.resolve()
    args.work = args.work.resolve()
    tasks = json.loads(args.manifest.read_text())['tasks']
    start = args.index if args.batch is None else args.batch * args.batch_size
    end = start + 1 if args.batch is None else min(len(tasks), start + args.batch_size)
    failures = []
    for index in range(start, end):
        task = tasks[index]
        target = args.output / task['id']
        target.mkdir(parents=True, exist_ok=True)
        with (target / '.lock').open('a') as lock:
            fcntl.flock(lock, fcntl.LOCK_EX)
            try:
                native_task(args, task)
            except Exception as error:
                atomic_json(target / 'FAILED.json', {'task_id': task['id'], 'error': str(error),
                            'time_utc': datetime.now(timezone.utc).isoformat(), 'job_id': os.environ.get('SLURM_JOB_ID')})
                print('Native failed:', task['id'], str(error), flush=True)
                failures.append(index)
    return bool(failures)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--manifest', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--work', type=Path, required=True)
    parser.add_argument('--index', type=int, default=0)
    parser.add_argument('--batch', type=int)
    parser.add_argument('--batch-size', type=int, default=20)
    parser.add_argument('--timeout-ms', type=int, default=0, help='Bounded smoke only; never full-program classification')
    raise SystemExit(main(parser.parse_args()))
