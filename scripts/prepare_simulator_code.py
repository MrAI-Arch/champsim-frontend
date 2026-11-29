#!/usr/bin/env python3
"""Convert SPEC disassembly to static metadata; never read branch outcomes."""

import argparse
import hashlib
import json
from pathlib import Path


def validate_register_map(path):
    """General register IDs may vary; upstream branch decoding reserves 6/25/26."""
    special = {'rsp': 6, 'esp': 6, 'sp': 6,
               'rflags': 25, 'eflags': 25, 'flags': 25, 'gflags': 25,
               'rip': 26, 'eip': 26, 'ip': 26}
    for line in path.read_text().splitlines():
        if not line.strip() or line.startswith('#'):
            continue
        fields = line.split()
        if len(fields) != 2 or not fields[0].isdigit() or not 0 < int(fields[0]) <= 255:
            raise ValueError('Malformed register map: ' + str(path))
        if fields[1].lower() in special and int(fields[0]) != special[fields[1].lower()]:
            raise ValueError('Upstream requires reserved SP/FLAGS/IP IDs 6/25/26: ' + str(path))
    return hashlib.sha256(path.read_bytes()).hexdigest()


def branch_type(disassembly):
    words = disassembly.strip().lower().split()
    if not words:
        raise ValueError('Empty instruction disassembly')
    while words[0] in ('bnd', 'notrack', 'rep', 'repz', 'repnz', 'repe', 'repne', 'data16', 'addr32'):
        words.pop(0)
    op = words[0]
    operands = ' '.join(words[1:])
    indirect = '[' in operands or 'ptr' in operands or (operands and not operands.startswith(('0x', '-0x')))
    if op in ('jmp', 'jmpq'):
        return 1 if indirect else 0
    if op.startswith('call'):
        return 4 if indirect else 3
    if op.startswith(('ret', 'iret')):
        return 5
    if op.startswith('j') or op.startswith('loop'):
        return 2
    return 7


def prepare(source, output):
    rows = {}
    with source.open() as stream:
        for line in stream:
            if line.startswith('runtime_pc\t') or not line.strip():
                continue
            fields = line.rstrip('\n').split('\t')
            pc = int(fields[0], 16)
            # code.tsv uses decimal sizes; the delivered disasm.tsv explicitly uses hex.
            size = len(bytes.fromhex(fields[2]))
            if not 1 <= size <= 15:
                raise ValueError('Invalid x86 instruction size at ' + fields[0])
            op = fields[3].strip().lower().split()[0]
            repeat = int(op in ('rep', 'repz', 'repnz', 'repe', 'repne') and any(
                mnemonic in fields[3].lower() for mnemonic in ('stos', 'movs', 'cmps', 'scas', 'lods', 'ins ', 'outs ')))
            value = (size, branch_type(fields[3]), repeat)
            if pc in rows and rows[pc] != value:
                raise ValueError('Conflicting static instruction bytes at ' + fields[0])
            rows[pc] = value
    output.parent.mkdir(parents=True, exist_ok=True)
    temporary = output.with_name('.' + output.name + '.tmp')
    with temporary.open('w') as stream:
        stream.write('pc\tsize\tbranch_type\trepeat\n')
        for pc, (size, branch, repeat) in sorted(rows.items()):
            stream.write(f'{pc:x}\t{size}\t{branch}\t{repeat}\n')
    temporary.replace(output)
    receipt = {'source': str(source.resolve()), 'output': str(output.resolve()),
               'instructions': len(rows), 'dynamic_outcomes_read': False,
               'source_sha256': hashlib.sha256(source.read_bytes()).hexdigest(),
               'output_sha256': hashlib.sha256(output.read_bytes()).hexdigest()}
    output.with_suffix(output.suffix + '.json').write_text(json.dumps(receipt, indent=2) + '\n')
    return receipt


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('source', type=Path)
    parser.add_argument('output', type=Path)
    args = parser.parse_args()
    print(json.dumps(prepare(args.source, args.output), indent=2))
