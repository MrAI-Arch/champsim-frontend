#!/usr/bin/env python3
"""Generate private SPEC CPU2026 reference runs without reusing old profiles.

The source installation stays read-only. Benchmark inputs may be linked across
filesystems; executables and all run output are private to the requested root.
"""

import argparse
from datetime import datetime, timezone
import hashlib
import json
import os
from pathlib import Path
import shlex
import shutil
import subprocess


HISTORICAL_BENCHMARKS = {
    '709.cactus_r', '710.omnetpp_r', '714.cpython_r', '723.llvm_r',
    '727.cppcheck_r', '735.gem5_r', '748.flightdm_r', '753.ns3_r',
}
TOOL_BENCHMARKS = {'998.specrand_s', '999.specrand_r'}


def sha256(path):
    h = hashlib.sha256()
    with Path(path).open('rb') as stream:
        for block in iter(lambda: stream.read(1 << 20), b''):
            h.update(block)
    return h.hexdigest()


def link_readonly_tree(source_benchmark, output_benchmark):
    output_benchmark.mkdir(parents=True, exist_ok=True)
    for name in ('src', 'data', 'Docs', 'Spec'):
        target = source_benchmark / name
        if target.exists():
            (output_benchmark / name).symlink_to(target)
    version = source_benchmark / 'version.txt'
    if version.exists():
        (output_benchmark / 'version.txt').symlink_to(version)
    exe_out = output_benchmark / 'exe'
    exe_out.mkdir(exist_ok=True)
    for executable in (source_benchmark / 'exe').iterdir():
        destination = exe_out / executable.name
        # Separate executable bytes avoid accidental source writes even on a rebuild.
        shutil.copy2(executable, destination)


def parse_command_file(path):
    cwd = path.parent
    tasks = []
    for line in path.read_text(errors='replace').splitlines():
        if not line.strip() or line.startswith(('-E ', '-U ', '-r', '-N ', '-C ', '#')):
            continue
        fields = shlex.split(line)
        if not fields:
            continue
        stdout, stderr, stdin = None, None, None
        start = 0
        while start < len(fields) and fields[start] in ('-i', '-o', '-e'):
            if start + 1 >= len(fields):
                raise ValueError('Incomplete specinvoke prefix in ' + str(path))
            if fields[start] == '-i': stdin = fields[start + 1]
            if fields[start] == '-o': stdout = fields[start + 1]
            if fields[start] == '-e': stderr = fields[start + 1]
            start += 2
        command, stdin = [], None
        # Preserve the input selected by specinvoke even if no shell '<' is emitted.
        for position in range(0, start, 2):
            if fields[position] == '-i': stdin = fields[position + 1]
        tokens = fields[start:]
        position = 0
        while position < len(tokens):
            token = tokens[position]
            if token in ('>', '>>', '2>', '2>>'):
                position += 2
            elif token == '<':
                if position + 1 >= len(tokens):
                    raise ValueError('Missing redirected stdin in ' + str(path))
                stdin = tokens[position + 1]
                position += 2
            elif token in ('|', '&&', ';'):
                raise ValueError('Unsupported shell operator in ' + str(path))
            else:
                command.append(token)
                position += 1
        if not command:
            continue
        executable = (cwd / command[0]).resolve() if not os.path.isabs(command[0]) else Path(command[0])
        if not executable.is_file():
            raise FileNotFoundError(f'Executable from {path}: {command[0]} -> {executable}')
        command[0] = str(executable)
        tasks.append({
            'template': str(cwd), 'speccmds': str(path), 'argv': command,
            'stdout': stdout, 'stderr': stderr,
            'stdin': stdin,
        })
    return tasks


def runsetup(args):
    source = args.source.resolve()
    output = args.output.resolve()
    output.mkdir(parents=True, exist_ok=True)
    output_benchspec = output / 'benchspec'
    output_benchspec.mkdir(exist_ok=True)
    for relative in ('Makefile.defaults', 'flags-mandatory.xml', 'version.txt'):
        source_file = source / 'benchspec' / relative
        if source_file.exists() and not (output_benchspec / relative).exists():
            (output_benchspec / relative).symlink_to(source_file)
    config = output / 'gcc-debug-no-sysinfo.cfg'
    original = (source / 'config/gcc-debug-x86.cfg').read_text()
    settings, separator, stored_hashes = original.partition('__HASH__')
    config.write_text('verify_binaries = no\n' + settings +
                      '\n\ndefault:\n   sysinfo_program =\n   copies = 1\n   threads = 1\n' +
                      ('\n__HASH__' + stored_hashes if separator else ''))
    all_benchmarks = sorted(
        path.name for path in (source / 'benchspec/CPU').iterdir()
        if path.is_dir() and path.name not in TOOL_BENCHMARKS)
    selected = all_benchmarks
    if args.benchmark:
        unknown = set(args.benchmark) - set(all_benchmarks)
        if unknown:
            raise ValueError('Unknown workload benchmark(s): ' + ', '.join(sorted(unknown)))
        selected = [name for name in all_benchmarks if name in args.benchmark]
    tasks = []
    records = []
    # The harness exports its environment to speccmds.cmd: never inherit API/session secrets.
    env = {key: os.environ[key] for key in ('HOME', 'USER', 'LOGNAME', 'TMPDIR') if key in os.environ}
    env.update(SPEC=str(source), PATH=str(source / 'bin') + ':/usr/bin:/bin',
               LANG='C', LC_ALL='C', OMP_NUM_THREADS='1', OMP_THREAD_LIMIT='1',
               OPENBLAS_NUM_THREADS='1', MKL_NUM_THREADS='1', NUMEXPR_NUM_THREADS='1',
               TZ='UTC')
    for benchmark in selected:
        source_benchmark = source / 'benchspec/CPU' / benchmark
        output_benchmark = output_benchspec / 'CPU' / benchmark
        if output_benchmark.is_symlink():
            raise ValueError('Benchmark output must be a separate writable directory')
        if not output_benchmark.exists():
            link_readonly_tree(source_benchmark, output_benchmark)
        command = [str(source / 'bin/runcpu'), '--action=runsetup', '--nobuild',
                   '--noreportable', '--size=ref', '--threads=1', '--copies=1',
                   '--define=build_ncpus=1', '--config=' + str(config),
                   '--output_root=' + str(output), benchmark]
        log = output / 'logs' / (benchmark + '.log')
        log.parent.mkdir(exist_ok=True)
        existing = sorted((output_benchmark / 'run').glob('*/speccmds.cmd'))
        result_code = 0
        if not args.parse_existing or not existing:
            with log.open('w') as stream:
                result = subprocess.run(command, env=env, stdout=stream, stderr=subprocess.STDOUT)
                result_code = result.returncode
        run_dirs = sorted((output_benchmark / 'run').glob('*/speccmds.cmd'))
        if result_code or not run_dirs:
            records.append({'benchmark': benchmark, 'status': 'failed',
                            'returncode': result_code, 'log': str(log),
                            'run_dirs': [str(path) for path in run_dirs]})
            continue
        benchmark_tasks = []
        for command_file in run_dirs:
            benchmark_tasks.extend(parse_command_file(command_file))
        for index, task in enumerate(benchmark_tasks):
            task.update(id=f'{benchmark}.cmd{index:02d}', benchmark=benchmark,
                        command_index=index)
            tasks.append(task)
        records.append({'benchmark': benchmark, 'status': 'ready',
                        'returncode': result_code, 'log': str(log),
                        'run_dirs': [str(path) for path in run_dirs],
                        'task_count': len(benchmark_tasks)})
    manifest = {
        'schema_version': 1,
        'generated_utc': datetime.now(timezone.utc).isoformat(),
        'source': str(source), 'source_version': (source / 'version.txt').read_text().strip(),
        'output_root': str(output), 'config': str(config),
        'excluded_existing_benchmarks': [],
        'excluded_tool_benchmarks': sorted(TOOL_BENCHMARKS),
        'historical_benchmarks_requiring_fresh_profiles': sorted(HISTORICAL_BENCHMARKS),
        'reuse_historical_profiles': False,
        'benchmarks_requested': selected, 'records': records, 'tasks': tasks,
        'resource_policy': {'partition': 'cpu-scavenger', 'cpus_per_task': 1,
                            'memory': '8G', 'profile_interval': 100_000_000},
    }
    manifest['source_manifest_sha256'] = sha256(source / 'MANIFEST')
    manifest['source_inventory_note'] = ('52 workload benchmarks; specrand tools excluded. '
                                          'All workloads require fresh BBV, SimPoint and native measurements.')
    destination = args.manifest.resolve()
    destination.parent.mkdir(parents=True, exist_ok=True)
    temporary = destination.with_suffix('.tmp')
    temporary.write_text(json.dumps(manifest, indent=2) + '\n')
    os.replace(temporary, destination)
    print(json.dumps({'benchmarks': len(selected), 'tasks': len(tasks),
                      'failed_benchmarks': [r['benchmark'] for r in records if r['status'] != 'ready'],
                      'manifest': str(destination)}, indent=2))
    if any(record['status'] != 'ready' for record in records):
        return 2
    return 0


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source', type=Path,
                        default=Path('/fact_data/workloads/vp/spec26/spec26_install/CPU2026'))
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--manifest', type=Path, required=True)
    parser.add_argument('--benchmark', action='append')
    parser.add_argument('--parse-existing', action='store_true', help='Reuse generated command files, without rerunning runsetup')
    raise SystemExit(runsetup(parser.parse_args()))
