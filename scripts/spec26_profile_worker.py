#!/usr/bin/env python3
"""Profile one generated SPEC command and run SimPoint clustering."""

import argparse
from datetime import datetime, timezone
import fcntl
import hashlib
import itertools
import json
import os
from pathlib import Path
import shutil
import subprocess
import time
import tempfile
import traceback

PIN = Path('/fact_data/workloads/vp/spec26/recovery_runtime/sde-external-10.8.0-2026-03-15-lin/pinkit/pin')
TRACE_TOOL = Path('/scratch/workloads/frontend_trace/spec_cpu2026/tools/obj-intel64/frontend.so')
SIMPOINT = Path('/scratch/workloads/frontend_trace/spec_cpu2026/tools/simpoint/bin/simpoint')
INTERVAL = 100_000_000
ENV = dict(PATH='/usr/bin:/bin', LANG='C', LC_ALL='C', TZ='UTC',
           OMP_NUM_THREADS='1', OMP_THREAD_LIMIT='1', OMP_DYNAMIC='FALSE',
           OPENBLAS_NUM_THREADS='1', MKL_NUM_THREADS='1', NUMEXPR_NUM_THREADS='1',
           PYTHONHASHSEED='0')


def sha256(path):
    h = hashlib.sha256()
    with Path(path).open('rb') as stream:
        for block in iter(lambda: stream.read(1 << 20), b''):
            h.update(block)
    return h.hexdigest()


def atomic_json(path, value):
    path = Path(path)
    path.parent.mkdir(parents=True, exist_ok=True)
    descriptor, temporary = tempfile.mkstemp(prefix='.' + path.name, dir=path.parent)
    with os.fdopen(descriptor, 'w') as stream:
        json.dump(value, stream, indent=2)
        stream.write('\n')
    os.replace(temporary, path)


def overlay_tree(source, destination):
    """Make private writable input bytes; applications may overwrite their inputs."""
    source, destination = Path(source), Path(destination)
    if destination.exists():
        raise FileExistsError('A fresh work directory is required: ' + str(destination))
    shutil.copytree(source, destination, symlinks=False)


def prepare_work(task, destination):
    # Compiler invocations read source/IR inputs and write their explicit '-o'
    # output in the private cwd. Share only the large input subdirectories for
    # these two audited compiler drivers; all other applications get private bytes.
    if task['benchmark'] in ('821.gcc_s', '823.llvm_s'):
        destination.mkdir(parents=True, exist_ok=False)
        for item in Path(task['template']).iterdir():
            target = destination / item.name
            if item.is_dir():
                target.symlink_to(item.resolve())
            elif item.name in ('speccmds.cmd', 'compare.cmd'):
                continue
            else:
                target.symlink_to(item.resolve())
        args = task['argv']
        if '-o' not in args:
            raise ValueError('Compiler command must specify a private output')
        output = Path(args[args.index('-o') + 1])
        if output.is_absolute() or len(output.parts) != 1:
            raise ValueError('Compiler output must be a private cwd filename')
        # A repeated staged template must never contain an output link.
        (destination / output).unlink(missing_ok=True)
    else:
        overlay_tree(task['template'], destination)


def counts(path):
    result = {}
    for line in Path(path).read_text().splitlines():
        fields = line.split('\t')
        if len(fields) == 2:
            result[fields[0]] = int(fields[1])
    return result


def run_profile(task, output, work, limit=0, tool=TRACE_TOOL, allow_helpers=False):
    command = ['setarch', 'x86_64', '-R', str(PIN), '-t', str(tool),
               '-out', str(output), '-interval', str(INTERVAL), '-mode', 'profile']
    if limit:
        command += ['-limit', str(limit)]
    argv = task['argv'].copy()
    # Use executable bytes from the same private input copy as the data files.
    candidate = work / Path(argv[0]).name
    if candidate.is_file():
        argv[0] = str(candidate)
    command += ['--'] + argv
    runtime_home = output / 'runtime-home'
    runtime_home.mkdir(exist_ok=True)
    env = dict(ENV, HOME=str(runtime_home))
    provenance = {
        'task': task, 'command': command, 'workdir': str(work),
        'started_utc': datetime.now(timezone.utc).isoformat(),
        'pin_sha256': sha256(PIN), 'tool_sha256': sha256(tool),
        'executable_sha256': sha256(task['argv'][0]),
        'env': env, 'job_id': os.environ.get('SLURM_JOB_ID'),
        'array_job_id': os.environ.get('SLURM_ARRAY_JOB_ID'),
        'array_index': os.environ.get('SLURM_ARRAY_TASK_ID'),
        'restart_count': os.environ.get('SLURM_RESTART_COUNT', '0'),
        'scope': 'bounded_prefix_smoke' if limit else 'complete_reference_command',
    }
    atomic_json(output / 'invocation.json', provenance)
    stdin = (work / task['stdin']).open('rb') if task.get('stdin') else subprocess.DEVNULL
    try:
        with (output / 'run.log').open('w') as log:
            result = subprocess.run(command, cwd=work, env=env, stdin=stdin, stdout=log, stderr=subprocess.STDOUT)
    finally:
        if hasattr(stdin, 'close'):
            stdin.close()
    if result.returncode:
        atomic_json(output / 'FAILED.json', dict(provenance, exit_code=result.returncode))
        raise RuntimeError(f'profile command failed: {task["id"]}')
    measured = counts(output / 'counts.tsv')
    if (measured.get('main_found') != 1 or measured.get('started') != 1 or
            (measured.get('threads') != 1 and not allow_helpers) or measured.get('exit') != 0):
        raise RuntimeError(f'invalid profile counters for {task["id"]}: {measured}')
    measured['thread_model'] = 'serialized software threads on one Slurm CPU' if allow_helpers else 'one architectural thread'
    measured['bounded_prefix'] = bool(limit)
    return measured


def cluster(output, measured):
    full_intervals = measured['full_intervals']
    if full_intervals <= 0:
        # Independent compiler calls can be shorter than100M. Preserve their
        # entire original instruction mass as an explicit short-command point.
        length = measured['instructions']
        if length <= 0 or measured['tail'] != length:
            raise RuntimeError('Invalid short-command instruction count')
        region = {'id': 'short.i000000', 'interval': 0, 'cluster': 0,
                  'weight_within_full_intervals': 1., 'weight_within_command': 1.,
                  'start': 0, 'roi_start': 0, 'warmup': 0,
                  'measurement': length, 'end': length}
        shutil.copyfile(output / 'bbv.txt', output / 'bbv.full.txt')
        (output / 'simpoints.txt').write_text('0 0\n')
        (output / 'weights.txt').write_text('1 0\n')
        (output / 'regions.txt').write_text(f'short.i000000 0 {length}\n')
        atomic_json(output / 'regions.json', {'interval': length, 'maxK': 1,
                    'command_instructions': length, 'clustered_instructions': length,
                    'tail_instructions': 0, 'coverage': 1., 'regions': [region],
                    'selection_method': 'entire short command; no clustering below100M'})
        return [region]
    if measured['instructions'] != full_intervals * INTERVAL + measured['tail']:
        raise RuntimeError('Profile counter arithmetic mismatch')
    count = 0
    with (output / 'bbv.txt').open() as source, (output / 'bbv.full.txt').open('w') as destination:
        for line in itertools.islice(source, full_intervals):
            fields = line.strip().removeprefix('T').replace(':', ' ').split()
            if len(fields) % 2 or sum(int(fields[i]) for i in range(1, len(fields), 2)) != INTERVAL:
                raise RuntimeError('BBV interval does not sum to 100M instructions')
            destination.write(line)
            count += 1
    if count != full_intervals:
        raise RuntimeError('Not enough full BBV intervals')
    simpoints = output / 'simpoints.txt'
    weights = output / 'weights.txt'
    if full_intervals == 1:
        simpoints.write_text('0 0\n')
        weights.write_text('1 0\n')
    else:
        command = [str(SIMPOINT), '-loadFVFile', str(output / 'bbv.full.txt'),
                   '-maxK', str(min(20, full_intervals)),
                   '-saveSimpoints', str(simpoints), '-saveSimpointWeights', str(weights),
                   '-saveLabels', str(output / 'labels.txt'), '-seedkm', '12345', '-seedproj', '54321']
        with (output / 'simpoint.log').open('w') as log:
            result = subprocess.run(command, cwd=output, stdout=log, stderr=subprocess.STDOUT)
        if result.returncode:
            raise RuntimeError('SimPoint failed: ' + str(output))
    weight_by_cluster = {int(fields[1]): float(fields[0])
                         for fields in (line.split() for line in weights.read_text().splitlines())}
    if abs(sum(weight_by_cluster.values()) - 1) > 0.0001:
        raise RuntimeError('SimPoint weights do not sum to one')
    regions = []
    for line in simpoints.read_text().splitlines():
        interval, cluster_id = map(int, line.split())
        if not 0 <= interval < full_intervals:
            raise RuntimeError('SimPoint is outside full BBV interval range')
        roi = interval * INTERVAL
        start = max(0, roi - INTERVAL)
        regions.append({
            'id': f'cluster{cluster_id:02d}.i{interval:06d}', 'interval': interval,
            'cluster': cluster_id, 'weight_within_full_intervals': weight_by_cluster[cluster_id],
            'weight_within_command': weight_by_cluster[cluster_id] * full_intervals * INTERVAL / measured['instructions'],
            'start': start, 'roi_start': roi, 'warmup': roi - start,
            'measurement': INTERVAL, 'end': roi + INTERVAL,
        })
    regions.sort(key=lambda item: item['start'])
    atomic_json(output / 'regions.json', {
        'interval': INTERVAL, 'maxK': 20, 'command_instructions': measured['instructions'],
        'clustered_instructions': full_intervals * INTERVAL,
        'tail_instructions': measured['tail'], 'coverage': full_intervals * INTERVAL / measured['instructions'],
        'regions': regions,
    })
    (output / 'regions.txt').write_text(''.join(
        f"{item['id']} {item['start']} {item['end']}\n" for item in regions))
    return regions


def run_task(args):
    manifest = json.loads(args.manifest.read_text())
    task = manifest['tasks'][args.index]
    output = args.output / task['id']
    output.mkdir(parents=True, exist_ok=True)
    complete = output / 'PROFILE_SIMPOINT_DONE.json'
    if complete.exists():
        receipt = json.loads(complete.read_text())
        profile = Path(receipt['profile_directory'])
        if all(sha256(profile / name) == digest for name, digest in receipt['artifact_sha256'].items()):
            print('Already complete:', task['id'])
            return 0
        raise RuntimeError('Completed artifacts changed: ' + task['id'])
    previous = output / 'PROFILE_DONE.json'
    started = time.monotonic()
    if previous.exists():
        receipt = json.loads(previous.read_text())
        profile = Path(receipt['profile_directory'])
        measured = receipt['counts']
        print('Resume clustering:', task['id'], flush=True)
    else:
        attempt = '{}-{}-{}'.format(os.environ.get('SLURM_JOB_ID', 'local'),
                                   os.environ.get('SLURM_RESTART_COUNT', '0'), time.time_ns())
        work = args.work / task['id'] / attempt
        work.parent.mkdir(parents=True, exist_ok=True)
        profile = output / 'attempts' / attempt
        profile.mkdir(parents=True)
        atomic_json(output / 'RUNNING.json', {'task_id': task['id'], 'attempt': attempt,
                    'job_id': os.environ.get('SLURM_JOB_ID'), 'started_utc': datetime.now(timezone.utc).isoformat()})
        print('Copy inputs:', task['id'], flush=True)
        prepare_work(task, work)
        print('Start BBV:', task['id'], 'limit=', args.limit, flush=True)
        measured = run_profile(task, profile, work, args.limit, getattr(args, 'tool', TRACE_TOOL),
                               getattr(args, 'allow_helper_threads', False))
        atomic_json(output / 'PROFILE_DONE.json', {'task_id': task['id'],
                    'profile_directory': str(profile), 'counts': measured})
    print('Start SimPoint:', task['id'], measured['full_intervals'], 'intervals', flush=True)
    regions = cluster(profile, measured)
    receipt = {
        'task_id': task['id'], 'benchmark': task['benchmark'],
        'completed_utc': datetime.now(timezone.utc).isoformat(),
        'profile_counts': measured, 'region_count': len(regions),
        'regions': regions, 'manifest_sha256': sha256(args.manifest),
        'profile_directory': str(profile), 'elapsed_seconds_this_attempt': time.monotonic() - started,
        'scope': 'bounded_prefix_smoke' if args.limit else 'complete_reference_command',
        'artifact_sha256': {name: sha256(profile / name) for name in
                           ['bbv.full.txt', 'counts.tsv', 'regions.json', 'simpoints.txt', 'weights.txt']},
    }
    atomic_json(complete, receipt)
    (output / 'RUNNING.json').unlink(missing_ok=True)
    (output / 'FAILED.json').unlink(missing_ok=True)
    print('Complete', task['id'], 'regions=', len(regions), flush=True)
    return 0


def main(args):
    args.output = args.output.resolve()
    args.work = args.work.resolve()
    args.manifest = args.manifest.resolve()
    task = json.loads(args.manifest.read_text())['tasks'][args.index]
    output = args.output / task['id']
    output.mkdir(parents=True, exist_ok=True)
    with (output / '.lock').open('a') as lock:
        fcntl.flock(lock, fcntl.LOCK_EX)
        try:
            return run_task(args)
        except Exception as error:
            atomic_json(output / 'FAILED.json', {'task_id': task['id'], 'job_id': os.environ.get('SLURM_JOB_ID'),
                        'error': str(error), 'traceback': traceback.format_exc(),
                        'time_utc': datetime.now(timezone.utc).isoformat()})
            raise


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('--manifest', type=Path, required=True)
    parser.add_argument('--index', type=int, required=True)
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--work', type=Path, required=True)
    parser.add_argument('--limit', type=int, default=0, help='Bounded prefix smoke only; never a whole-program profile')
    parser.add_argument('--tool', type=Path, default=TRACE_TOOL)
    parser.add_argument('--allow-helper-threads', action='store_true', help='Profile-only serialized software threads; not a single-thread instruction trace')
    raise SystemExit(main(parser.parse_args()))
