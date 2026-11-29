"""Metadata-only helpers shared by Slurm submission, workers, and reports."""

import csv
import hashlib
import json
import os
from pathlib import Path
import tempfile

ROOT = Path(__file__).resolve().parents[1]


def atomic_json(path, value):
    path = Path(path)
    path.parent.mkdir(parents=True, exist_ok=True)
    descriptor, name = tempfile.mkstemp(prefix='.' + path.name + '.', dir=path.parent)
    try:
        with os.fdopen(descriptor, 'w') as stream:
            json.dump(value, stream, indent=2, ensure_ascii=False)
            stream.write('\n')
        os.replace(name, path)
    finally:
        if os.path.exists(name):
            os.unlink(name)


def sha256_file(path):
    checksum = hashlib.sha256()
    with Path(path).open('rb') as stream:
        for block in iter(lambda: stream.read(1 << 20), b''):
            checksum.update(block)
    return checksum.hexdigest()


def read_summary(path):
    with Path(path).open() as stream:
        return {row['key']: float(row['value']) for row in csv.DictReader(stream)}


def load_scope(dataset):
    """Use the fixed 422-point manifest, never glob overlapping candidate versions."""
    dataset = Path(dataset).resolve()
    manifest = dataset / 'manifest.json'
    document = json.loads(manifest.read_text())
    points, commands, seen = [], {}, set()
    for original in document['points']:
        point_id = original['id']
        if point_id in seen:
            raise ValueError('Duplicate point: ' + point_id)
        seen.add(point_id)
        command_id, region_id = point_id.split('/')
        if any(part in ('', '.', '..') for part in (command_id, region_id)):
            raise ValueError('Invalid point ID: ' + point_id)
        identity = original['profile_runtime_identity']
        if identity['mismatched_images']:
            raise ValueError('Runtime mismatch: ' + point_id)
        trace = dataset / original['binary_trace']
        directory = trace.parent
        parameters_path = directory / 'simulation_parameters.json'
        parameters = json.loads(parameters_path.read_text())
        warmup = int(parameters['warmup_instructions'])
        measure = int(parameters['simulation_instructions'])
        if original['validation']['record_bytes'] != 64 or measure <= 0:
            raise ValueError('Invalid trace format/count: ' + point_id)
        if warmup + measure > int(original['validation']['records']):
            raise ValueError('Trace too short: ' + point_id)
        if original['validation']['unmapped_pc'] != 0:
            raise ValueError('Unmapped instruction addresses: ' + point_id)
        if not trace.is_file() or not (directory / 'registers.tsv').is_file():
            raise FileNotFoundError('Missing trace/register mapping: ' + point_id)
        profile_regions = dataset / original['profile'] / 'regions.json'
        profile = json.loads(profile_regions.read_text())
        commands[command_id] = {
            'id': command_id,
            'benchmark': original['benchmark'],
            'command_instructions': int(profile['command_instructions']),
            'clustered_coverage': float(profile['coverage']),
        }
        stat = trace.stat()
        points.append({
            'id': point_id, 'command_id': command_id,
            'benchmark': original['benchmark'],
            'weight_within_command': float(original['weight']),
            'trace': str(trace), 'trace_sha256': original['validation']['trace_sha256'],
            'trace_bytes': stat.st_size, 'trace_mtime_ns': stat.st_mtime_ns,
            'register_map': str(directory / 'registers.tsv'),
            'register_map_sha256': sha256_file(directory / 'registers.tsv'),
            'simulation_parameters': str(parameters_path),
            'simulation_parameters_sha256': sha256_file(parameters_path),
            'warmup': warmup, 'measurement': measure,
            'source_version': original['source_version'],
        })
    return {
        'schema_version': 1, 'dataset': str(dataset), 'manifest': str(manifest),
        'manifest_sha256': sha256_file(manifest),
        'commands': sorted(commands.values(), key=lambda row: row['id']),
        'points': sorted(points, key=lambda row: row['id']),
    }


def point_directory(run, point):
    return Path(run) / 'points' / point['id']


def completed_summary(run, point, config=None):
    directory = point_directory(run, point)
    receipt = directory / 'COMPLETE.json'
    if not receipt.is_file():
        return None
    try:
        completion = json.loads(receipt.read_text())
        if completion['point_id'] != point['id']:
            return None
        if config is not None and completion['config_sha256'] != config['config_sha256']:
            return None
        summary = read_summary(directory / 'summary_kv.csv')
        if int(summary['instructions']) != point['measurement']:
            return None
        if sha256_file(directory / 'summary_kv.csv') != completion['summary_sha256']:
            return None
        return summary
    except (OSError, ValueError, KeyError):
        return None
