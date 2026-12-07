#!/usr/bin/env python3
"""Freeze the validated SPEC26 scope and submit offline C++ analysis to Slurm."""

import argparse
from datetime import datetime, timezone
import fcntl
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess

from offline_common import ROOT, atomic_json, completed_summary, load_scope, sha256_file


def prepare(args):
    run = args.run.resolve()
    if (run / 'config.json').exists():
        raise ValueError('Run already frozen; use --resume: ' + str(run))
    if args.width < 1 or args.max_taken < 1 or args.delta < 0 or args.P < 1:
        raise ValueError('Invalid analyzer parameters')
    if not 1 <= args.concurrency <= 64:
        raise ValueError('Use Slurm concurrency between 1 and 64')
    experiment = getattr(args, 'experiment', 'round1')
    binary_name = 'path_profile' if experiment == 'top2' else 'tc_offline'
    binary = ROOT / 'build' / binary_name
    if not binary.is_file():
        raise FileNotFoundError('Build the analyzer first: make build')
    scope = load_scope(args.dataset)
    scope['available_point_count'] = len(scope['points'])
    scope['scope_note'] = ('Frozen runtime-matched workload shortlist; frontend-bound status '
                           'has not been established for every point. No extra candidate versions.')
    if args.benchmark:
        scope['points'] = [p for p in scope['points'] if p['benchmark'] in args.benchmark]
    if args.limit is not None:
        scope['points'] = scope['points'][:args.limit]
    if not scope['points']:
        raise ValueError('No matching points')
    run.mkdir(parents=True, exist_ok=True)
    (run / 'bin').mkdir(exist_ok=True)
    (run / 'logs').mkdir(exist_ok=True)
    shutil.copy2(binary, run / 'bin' / binary_name)
    sources = ['tools/tc_offline.cpp', 'tools/path_profile.cpp', 'tools/trace_common.h', 'Makefile', 'AGENTS.md',
               'scripts/offline_common.py', 'scripts/run_offline_point.py',
               'scripts/submit_offline.py', 'scripts/summarize.py', 'scripts/summarize_paths.py',
               'slurm/offline.sbatch', 'slurm/summarize.sbatch']
    if (ROOT / '.venv/bin/python').is_file():
        python_executable = str(ROOT / '.venv/bin/python')
    else:
        python_executable = shutil.which('python3')
    source_hashes = {}
    for relative in sources:
        source = ROOT / relative
        destination = run / 'code' / relative
        destination.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(source, destination)
        source_hashes[relative] = sha256_file(destination)
    atomic_json(run / 'scope.json', scope)
    analyzer_args = ['--width', str(args.width), '--max-taken', str(args.max_taken), '--P', str(args.P)]
    if experiment == 'round1':
        analyzer_args += ['--delta', str(args.delta)]
    elif args.width > 64:
        raise ValueError('Top-2 profiling supports width up to 64')
    config = {
        'schema_version': 1, 'created_utc': datetime.now(timezone.utc).isoformat(),
        'experiment': 'top2_path_coverage' if experiment == 'top2' else 'round1_perfect_prediction_supply',
        'width': args.width, 'max_taken': args.max_taken, 'delta': args.delta, 'P': args.P,
        'analyzer_args': analyzer_args, 'binary_name': binary_name,
        'binary_sha256': sha256_file(run / 'bin' / binary_name),
        'python_executable': python_executable,
        'scope_sha256': sha256_file(run / 'scope.json'), 'source_sha256': source_hashes,
        'slurm': {'partition': 'cpu-scavenger', 'cpus_per_task': 1,
                  'memory': '8G', 'time_limit': '06:00:00', 'concurrency': args.concurrency},
        'limitations': ['Perfect prediction and no cache misses: supply bounds, not timing IPC.',
                        'Trace capacity is ranked hot-benefit coverage, not a finite LRU simulation.',
                        'Stability is sampled before each delivery unit; actual direction checks are oracle.',
                        'P filters capacity statistics; ideal delivery has no training/cache misses.',
                        '64B footprint uses instruction-start addresses; straddling bytes are not counted.',
                        'Delta curves reuse current segmentation; selected delta requires a fresh run.',
                        'TAGE-SC, misprediction recovery, and 2-path are outside this round.'],
    }
    if experiment == 'top2':
        config['anchor_rule'] = 'Every nonoverlapping ordinary fetch-block start; fixed across policies.'
        config['path_rule'] = ('Up to W instructions and max_taken taken branches, including terminal branch; '
                               'stop at indirect/call-indirect/return/unknown/ROI end; cross unstable conditionals.')
        config['budget_rule'] = ('Each whole path up to W instructions. Top-2 shared-prefix union up to 2W. '
                                 'Equal-storage comparison: W unique slots, shared prefix once, remaining '
                                 'slots divided evenly with odd slot to primary, unused share redistributed.')
        config['ranking_rule'] = ('Oracle: measured-window occurrence frequency, deterministic tie break. '
                                  'Online: past completely consumed windows only, minimum P occurrences; '
                                  'unbounded per-PC candidate dictionary and cumulative counts.')
        config['limitations'] = [
            'Coverage and correct instructions per common anchor are not instructions per cycle or IPC.',
            'Oracle path ranking uses the complete measurement interval and is an in-sample bound.',
            'Online dictionaries/counts are unbounded; no LRU, set conflicts, capacity eviction or phase aging.',
            'Online full-window training is delayed until all sampled instructions have been consumed.',
            'Correct prefix uses actual execution only for scoring; serving that prefix needs branch resolution.',
            'No two-context execution, shared-bandwidth arbitration, recovery delay or wrong-path cache traffic yet.',
            'Ordinary fetch-block anchors overlap in their sampled W-instruction windows; no independent-cycle sum.',
            'Storage counts instruction slots and shared prefix only, not bytes, metadata, or reconvergent suffix dedup.',
            'Equal-storage top-2 uses fixed balanced truncation; it is a design comparison, not an optimal allocator.',
            'The final stored branch exit is excluded from path identity; this is instruction-content coverage.',
        ]
    config['config_sha256'] = hashlib.sha256(json.dumps(config, sort_keys=True).encode()).hexdigest()
    atomic_json(run / 'config.json', config)
    print('Frozen', len(scope['points']), 'points in', run, flush=True)
    return run, scope, config


def submit(run, scope, config, resume):
    with (run / '.submit.lock').open('a') as lock:
        fcntl.flock(lock, fcntl.LOCK_EX)
        path = run / 'jobs.json'
        ledger = json.loads(path.read_text()) if path.exists() else {'submissions': []}
        active = subprocess.run(['squeue', '-u', str(os.getuid()), '-r', '-h', '-o', '%i'],
                                check=True, capture_output=True, text=True).stdout.splitlines()
        prior_ids = {record['array_job_id'] for record in ledger['submissions'] if record.get('array_job_id')}
        if any(job.split('_', 1)[0].split('.', 1)[0] in prior_ids for job in active):
            print('An existing array is active; no duplicate submission.', flush=True)
            return
        if any(record.get('status') == 'submitting' and not record.get('array_job_id')
               for record in ledger['submissions']):
            raise ValueError('An earlier submission has unknown status; reconcile squeue before retrying')
        indices = [i for i, point in enumerate(scope['points'])
                   if completed_summary(run, point, config) is None]
        if not indices:
            print('All points already complete.', flush=True)
            return
        if ledger['submissions'] and not resume:
            raise ValueError('Prior submission exists; use --resume after inspecting failures')
        expression = ','.join(map(str, indices)) + '%' + str(config['slurm']['concurrency'])
        policy_path = run / 'resource_policy.json'
        policy = json.loads(policy_path.read_text()) if policy_path.exists() else {}
        cpus = int(policy.get('cpus_per_task', config['slurm']['cpus_per_task']))
        if cpus < 1:
            raise ValueError('cpus_per_task must be positive')
        command = ['sbatch', '--parsable', '--partition=cpu-scavenger', '--cpus-per-task=' + str(cpus),
                   '--mem=8G', '--time=06:00:00', '--requeue', '--array=' + expression,
                   '--chdir=' + str(run), '--output=' + str(run / 'logs/%A_%a.log'),
                   str(run / 'code/slurm/offline.sbatch'), str(run), config['python_executable']]
        submission = {'time_utc': datetime.now(timezone.utc).isoformat(), 'indices': indices,
                      'command': command, 'cpus_per_task': cpus, 'status': 'submitting'}
        ledger['submissions'].append(submission)
        atomic_json(path, ledger)
        try:
            result = subprocess.run(command, check=True, capture_output=True, text=True)
            job_id = result.stdout.strip().split(';')[0]
            if not job_id.isdigit():
                raise ValueError('Unexpected sbatch output: ' + result.stdout)
            submission.update(array_job_id=job_id, status='submitted')
            atomic_json(path, ledger)
            print('Submitted array:', job_id, 'tasks:', len(indices), flush=True)
            summary_command = ['sbatch', '--parsable', '--dependency=afterany:' + job_id,
                               '--output=' + str(run / 'logs/summary_%j.log'),
                               str(run / 'code/slurm/summarize.sbatch'), str(run), config['python_executable']]
            summary_result = subprocess.run(summary_command, check=True, capture_output=True, text=True)
            submission['summary_job_id'] = summary_result.stdout.strip().split(';')[0]
            atomic_json(path, ledger)
            print('Submitted summary:', submission['summary_job_id'], flush=True)
        except Exception as error:
            submission['error'] = str(error)
            atomic_json(path, ledger)
            raise


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--dataset', type=Path, default=Path('/scratch/workloads/frontend_trace/spec_cpu2026/dataset_422'))
    parser.add_argument('--run', type=Path, required=True)
    parser.add_argument('--experiment', choices=['round1', 'top2'], default='round1')
    parser.add_argument('--width', type=int, default=16)
    parser.add_argument('--max-taken', type=int, default=5)
    parser.add_argument('--delta', type=int, default=0)
    parser.add_argument('--P', type=int, default=2)
    parser.add_argument('--concurrency', type=int, default=16)
    parser.add_argument('--benchmark', action='append')
    parser.add_argument('--limit', type=int)
    parser.add_argument('--prepare-only', action='store_true', help='Freeze inputs without submitting jobs')
    parser.add_argument('--resume', action='store_true', help='Submit unfinished points from an existing frozen run')
    args = parser.parse_args()
    if args.limit is not None and args.limit < 1:
        parser.error('--limit must be positive')
    if args.resume:
        run = args.run.resolve()
        scope = json.loads((run / 'scope.json').read_text())
        config = json.loads((run / 'config.json').read_text())
        if sha256_file(run / 'scope.json') != config['scope_sha256']:
            raise ValueError('Frozen scope was modified')
    else:
        run, scope, config = prepare(args)
    if not args.prepare_only:
        submit(run, scope, config, args.resume)


if __name__ == '__main__':
    main()
