#!/usr/bin/env python3
"""Run one frozen point; publish completion only after exact-count validation."""

import argparse
from datetime import datetime, timezone
import fcntl
import json
import os
from pathlib import Path
import shutil
import socket
import subprocess
import time

from offline_common import atomic_json, completed_summary, point_directory, read_summary, sha256_file


def run_point(run, index):
    run = Path(run).resolve()
    config = json.loads((run / 'config.json').read_text())
    scope = json.loads((run / 'scope.json').read_text())
    point = scope['points'][index]
    target = point_directory(run, point)
    target.mkdir(parents=True, exist_ok=True)
    with (target / '.lock').open('a') as lock:
        fcntl.flock(lock, fcntl.LOCK_EX)
        if completed_summary(run, point, config) is not None:
            print('Already complete:', point['id'], flush=True)
            return
        trace_stat = Path(point['trace']).stat()
        if trace_stat.st_size != point['trace_bytes'] or trace_stat.st_mtime_ns != point['trace_mtime_ns']:
            raise ValueError('Trace changed since scope freeze: ' + point['id'])
        for path_key, hash_key in [('register_map', 'register_map_sha256'),
                                   ('simulation_parameters', 'simulation_parameters_sha256')]:
            if sha256_file(point[path_key]) != point[hash_key]:
                raise ValueError('Metadata changed since scope freeze: ' + point[path_key])
        binary = run / 'bin' / config.get('binary_name', 'tc_offline')
        if sha256_file(binary) != config['binary_sha256']:
            raise ValueError('Frozen analyzer binary changed')
        attempts = target / 'attempts'
        attempts.mkdir(exist_ok=True)
        attempt_id = '{}-{}-{}'.format(os.environ.get('SLURM_JOB_ID', 'local'),
                                      os.environ.get('SLURM_RESTART_COUNT', '0'), time.time_ns())
        attempt = attempts / attempt_id
        attempt.mkdir()
        command = [str(binary), '--trace', point['trace'], '--register-map', point['register_map'],
                   '--out', str(attempt), '--warmup', str(point['warmup']),
                   '--max-instr', str(point['measurement'])] + config['analyzer_args']
        started = time.monotonic()
        provenance = {
            'point_id': point['id'], 'index': index, 'host': socket.gethostname(),
            'started_utc': datetime.now(timezone.utc).isoformat(),
            'job_id': os.environ.get('SLURM_JOB_ID'),
            'array_job_id': os.environ.get('SLURM_ARRAY_JOB_ID'),
            'array_index': os.environ.get('SLURM_ARRAY_TASK_ID'),
            'restart_count': os.environ.get('SLURM_RESTART_COUNT', '0'),
            'config_sha256': config['config_sha256'], 'command': command,
            'source_trace_sha256_from_validation': point['trace_sha256'],
            'input_integrity_note': 'Source receipt hash; this run checks size/mtime and stream decoding.',
        }
        atomic_json(attempt / 'provenance.json', provenance)
        atomic_json(target / 'RUNNING.json', provenance)
        print('Starting', point['id'], 'warmup', point['warmup'], 'measurement', point['measurement'], flush=True)
        with (attempt / 'analyzer.log').open('w') as log:
            result = subprocess.run(command, stdout=log, stderr=subprocess.STDOUT)
        provenance.update(elapsed_seconds=time.monotonic() - started, exit_code=result.returncode,
                          finished_utc=datetime.now(timezone.utc).isoformat())
        if result.returncode:
            atomic_json(attempt / 'FAILED.json', provenance)
            atomic_json(target / 'FAILED.json', provenance)
            print((attempt / 'analyzer.log').read_text()[-3000:], flush=True)
            raise RuntimeError('Analyzer failed: ' + point['id'])
        summary = read_summary(attempt / 'summary_kv.csv')
        if int(summary['instructions']) != point['measurement']:
            raise ValueError('Wrong measured instruction count: ' + point['id'])
        supply_metrics = ['supply_1taken', 'supply_2taken']
        if config.get('experiment') != 'top2_path_coverage':
            supply_metrics.append('supply_tc_ideal')
        for metric in supply_metrics:
            if not 0 < summary[metric] <= config['width']:
                raise ValueError('Invalid supply: ' + metric)
        if config.get('experiment') == 'top2_path_coverage':
            for policy in ['online', 'oracle']:
                if not 0 <= summary[policy + '_top1_full_coverage'] <= summary[policy + '_top2_full_coverage'] <= 1:
                    raise ValueError('Invalid top-1/top-2 coverage')
                if not 0 <= summary[policy + '_top1_correct_prefix_mean'] <= summary[policy + '_top2_correct_prefix_mean'] <= config['width']:
                    raise ValueError('Invalid top-1/top-2 prefix length')
                if summary[policy + '_top2_budget_correct_prefix_mean'] > summary[policy + '_top2_correct_prefix_mean']:
                    raise ValueError('Equal-budget prefix exceeds full top-2 prefix')
        for artifact in attempt.iterdir():
            if artifact.is_file():
                temporary = target / ('.' + artifact.name + '.tmp')
                shutil.copyfile(artifact, temporary)
                os.replace(temporary, target / artifact.name)
        provenance['summary_sha256'] = sha256_file(target / 'summary_kv.csv')
        atomic_json(target / 'COMPLETE.json', provenance)
        for stale in ['RUNNING.json', 'FAILED.json']:
            (target / stale).unlink(missing_ok=True)
        if config.get('experiment') == 'top2_path_coverage':
            result_text = 'online coverage={:.3f}/{:.3f}, prefix={:.3f}/{:.3f}'.format(
                summary['online_top1_full_coverage'], summary['online_top2_full_coverage'],
                summary['online_top1_correct_prefix_mean'], summary['online_top2_correct_prefix_mean'])
        else:
            result_text = 'supply={:.3f}/{:.3f}/{:.3f}'.format(
                summary['supply_1taken'], summary['supply_2taken'], summary['supply_tc_ideal'])
        print('Complete', point['id'], 'elapsed={:.2f}s'.format(provenance['elapsed_seconds']), result_text, flush=True)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--run', required=True, type=Path)
    parser.add_argument('--index', required=True, type=int)
    args = parser.parse_args()
    run_point(args.run, args.index)
