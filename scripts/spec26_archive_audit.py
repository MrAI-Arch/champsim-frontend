#!/usr/bin/env python3
"""Restore only archived SimPoint metadata and command provenance for reuse audit."""

import argparse
import hashlib
import io
import json
from pathlib import Path
import subprocess
import tarfile


def digest(path):
    checksum = hashlib.sha256()
    with path.open('rb') as source:
        for block in iter(lambda: source.read(4 << 20), b''):
            checksum.update(block)
    return checksum.hexdigest()


def main(args):
    args.output.mkdir(parents=True, exist_ok=True)
    expected = {}
    for line in (args.archive_root / 'archive_checksums.sha256').read_text().splitlines():
        checksum, name = line.split(maxsplit=1)
        expected[name] = checksum
    receipts = []
    for unit in args.units:
        name = f'archives/unit_{unit:04d}.tar.zst'
        archive = args.archive_root / name
        actual = digest(archive)
        if actual != expected[name]:
            raise ValueError('Archive checksum mismatch: ' + name)
        process = subprocess.Popen(['zstd', '-T1', '-dc', '--long=31', str(archive)], stdout=subprocess.PIPE)
        extracted = []
        with tarfile.open(fileobj=process.stdout, mode='r|') as stream:
            for member in stream:
                relative = Path(member.name)
                if relative.is_absolute() or '..' in relative.parts or not member.isfile():
                    continue
                if not (member.name.startswith(('simpoint/', 'speccmds_mirror/', 'state/')) or member.name == 'README.md'):
                    continue
                if member.size > 100_000_000:
                    continue
                if member.name.endswith(('.bb', '.labels', '.input.bb')):
                    continue
                destination = args.output / relative
                destination.parent.mkdir(parents=True, exist_ok=True)
                data = stream.extractfile(member)
                with destination.open('wb') as out:
                    for chunk in iter(lambda: data.read(1 << 20), b''):
                        out.write(chunk)
                extracted.append({'path': member.name, 'bytes': member.size, 'sha256': digest(destination)})
        process.stdout.close()
        if process.wait():
            raise RuntimeError('Decompression failed: ' + str(archive))
        receipts.append({'archive': str(archive), 'archive_sha256': actual, 'files': extracted})
        (args.output / 'RESTORE_AUDIT.json').write_text(json.dumps(receipts, indent=2) + '\n')
        print('Audited', name, 'metadata files', len(extracted), flush=True)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--archive-root', type=Path, default=Path('/fact_data/workloads/vp/spec26/intermediates/compressed_zstd22_20260918'))
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--units', nargs='+', type=int, default=[18, 20, 47])
    main(parser.parse_args())
