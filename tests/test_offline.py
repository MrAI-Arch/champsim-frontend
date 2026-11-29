import csv
import gzip
import importlib.util
import lzma
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
ANALYZER = ROOT / 'build/tc_offline'
SPEC = importlib.util.spec_from_file_location('gen_trace', ROOT / 'scripts/gen_test_trace.py')
GEN = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(GEN)


class OfflineTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.directory = Path(self.temp.name)
        self.addCleanup(self.temp.cleanup)

    def run_trace(self, records, *args, suffix='.trace', mapping=None, success=True):
        data = b''.join(records)
        if suffix.endswith('.gz'):
            data = gzip.compress(data)
        elif suffix.endswith('.xz'):
            data = lzma.compress(data)
        trace = self.directory / ("input 'quoted' $(literal)" + suffix)
        trace.write_bytes(data)
        output = self.directory / 'output/nested'
        command = [str(ANALYZER), '--trace', str(trace), '--out', str(output)]
        if mapping:
            path = self.directory / 'registers.tsv'
            path.write_text(mapping)
            command += ['--register-map', str(path)]
        result = subprocess.run(command + list(args), capture_output=True, text=True)
        if not success:
            self.assertNotEqual(result.returncode, 0, result.stdout)
            return result
        self.assertEqual(result.returncode, 0, result.stderr)
        with (output / 'summary_kv.csv').open() as stream:
            return {row['key']: float(row['value']) for row in csv.DictReader(stream)}

    def test_fixed_length_taken_loop(self):
        records = [GEN.rec(0x1000, 'alu'), GEN.rec(0x1004, 'alu'),
                   GEN.rec(0x1008, 'alu'), GEN.rec(0x100c, 'jmp')] * 400
        summary = self.run_trace(records, '--max-instr', '1600')
        self.assertEqual(summary['cycles_1taken'], 400)
        self.assertEqual(summary['cycles_2taken'], 200)
        self.assertEqual(summary['cycles_tc_ideal'], 100)
        self.assertEqual(summary['tc_vs_2taken'], 2)
        self.assertEqual(summary['supply_tc_ideal'], 16)
        self.assertEqual(summary['entries_for_90pct'], 1)

    def test_warmup_and_measurement_are_exact(self):
        records = [GEN.rec(0x1000 + 4 * (n % 8), 'alu') for n in range(100)]
        summary = self.run_trace(records, '--warmup', '7', '--max-instr', '19')
        self.assertEqual(summary['instructions'], 19)
        self.assertEqual(summary['warmup_instructions'], 7)

    def test_fetch_boundary_limits_baseline(self):
        records = [GEN.rec(ip, 'alu') for ip in [0x103c, 0x1040, 0x1044, 0x1048]]
        summary = self.run_trace(records)
        self.assertEqual(summary['cycles_1taken'], 2)
        self.assertEqual(summary['cycles_2taken'], 1)
        self.assertEqual(summary['cycles_tc_ideal'], 2)

    def test_width_split_restarts_baseline_window(self):
        records = [GEN.rec(0x1000 + 4 * i, 'alu') for i in range(11)]
        records += [GEN.rec(0x102c, 'jmp')]
        records += [GEN.rec(0x2000 + i, 'alu') for i in range(100)]
        summary = self.run_trace(records)
        self.assertEqual(summary['cycles_2taken'], 7)

    def test_condition_is_stable_only_after_training(self):
        records = [GEN.rec(0x1000, 'cond', True), GEN.rec(0x2000, 'jmp')] * 40
        cold = self.run_trace(records, '--max-instr', '4')
        self.assertEqual(cold['cond_stable_frac'], 0)
        trained = self.run_trace(records, '--warmup', '40', '--max-instr', '32')
        self.assertEqual(trained['cond_stable_frac'], 1)
        self.assertGreater(trained['supply_tc_ideal'], trained['supply_2taken'])

    def test_compressed_readers_and_literal_filenames(self):
        records = GEN.gen_loop(100, 1)
        reference = self.run_trace(records)
        for suffix in ['.gz', '.xz']:
            with self.subTest(suffix=suffix):
                self.assertEqual(self.run_trace(records, suffix=suffix), reference)

    def test_truncated_record_rejected(self):
        result = self.run_trace([GEN.rec(0x1000, 'alu'), b'bad'], success=False)
        self.assertIn('Truncated', result.stderr)

    def test_short_measurement_rejected(self):
        result = self.run_trace([GEN.rec(0x1000, 'alu')], '--max-instr', '2', success=False)
        self.assertIn('shorter than requested measurement', result.stderr)

    def test_bad_compressed_checksum_rejected(self):
        path = self.directory / 'broken.gz'
        data = bytearray(gzip.compress(GEN.rec(0x1000, 'alu') * 4))
        data[-8] ^= 1
        path.write_bytes(data)
        result = subprocess.run([str(ANALYZER), '--trace', str(path), '--out',
                                 str(self.directory / 'bad')], capture_output=True, text=True)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn('decompressor failed', result.stderr)

    def test_branch_classes_and_register_mapping(self):
        mapping = '6\trsp\n25\trflags\n26\trip\n32\trax\n'
        records = [GEN.rec(0x1000 + n * 4, kind, True)
                   for n, kind in enumerate(['cond', 'jmp', 'call', 'ret', 'ind'])]
        summary = self.run_trace(records, mapping=mapping)
        for kind in ['conditional', 'direct_jump', 'direct_call', 'return', 'indirect']:
            self.assertEqual(summary['branches_' + kind], 1)
        remapped = []
        for data in records:
            record = bytearray(data)
            for i in range(10, 16):
                record[i] = {6: 16, 25: 17, 26: 18}.get(record[i], record[i])
            remapped.append(bytes(record))
        self.assertEqual(self.run_trace(remapped, mapping='16\trsp\n17\trflags\n18\trip\n'), summary)

    def test_supplied_loop_matches_hand_calculation(self):
        # D alternates taken/not-taken: A..D=12 instructions, E..D=14.
        records = []
        for iteration in range(204):
            records += [GEN.rec(0x1000, 'alu'), GEN.rec(0x1004, 'alu'), GEN.rec(0x1008, 'cond', True)]
            records += [GEN.rec(0x2000 + 4 * i, 'alu') for i in range(3)] + [GEN.rec(0x200c, 'jmp')]
            records += [GEN.rec(0x3000, 'alu'), GEN.rec(0x3004, 'alu'), GEN.rec(0x3008, 'cond', False)]
            records += [GEN.rec(0x300c, 'alu'), GEN.rec(0x3010, 'cond', iteration % 2 == 0)]
            if iteration % 2:
                records += [GEN.rec(0x3014, 'alu'), GEN.rec(0x3018, 'jmp')]
        summary = self.run_trace(records, '--warmup', '272', '--max-instr', '2340', '--bias-entries', '0')
        self.assertAlmostEqual(summary['supply_1taken'], 13 / 3, places=5)
        self.assertEqual(summary['supply_tc_ideal'], 13)
        self.assertEqual(summary['reason_unstable_cond'], 1)

    def test_invalid_counter_configuration_rejected(self):
        result = self.run_trace([GEN.rec(0x1000, 'alu')], '--ctr-bits', '9', success=False)
        self.assertIn('Invalid', result.stderr)


if __name__ == '__main__':
    unittest.main()
