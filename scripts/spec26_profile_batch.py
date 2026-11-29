#!/usr/bin/env python3
"""Process every compiler invocation in fixed-size batches without dropping calls."""

import argparse
import json
from pathlib import Path
import subprocess
import sys


def main(args):
    manifest = json.loads(args.manifest.read_text())
    start = args.batch * args.batch_size
    end = min(len(manifest['tasks']), start + args.batch_size)
    if start >= end:
        raise ValueError('Batch outside manifest')
    failures = []
    for index in range(start, end):
        command = [sys.executable, str(Path(__file__).with_name('spec26_profile_worker.py')),
                   '--manifest', str(args.manifest), '--index', str(index),
                   '--output', str(args.output), '--work', str(args.work),
                   '--tool', str(args.tool), '--allow-helper-threads']
        print('Compiler call', index, manifest['tasks'][index]['id'], flush=True)
        result = subprocess.run(command)
        if result.returncode:
            failures.append(index)
    print('Batch', args.batch, 'calls', end - start, 'failed indices', failures, flush=True)
    return bool(failures)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--manifest', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--work', type=Path, required=True)
    parser.add_argument('--batch', type=int, required=True)
    parser.add_argument('--batch-size', type=int, default=20)
    parser.add_argument('--tool', type=Path, required=True)
    raise SystemExit(main(parser.parse_args()))
