import csv
import gzip
import importlib.util
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
SPEC = importlib.util.spec_from_file_location('gen_path_trace', ROOT / 'scripts/gen_test_trace.py')
GEN = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(GEN)
ANALYZER = ROOT / 'build/path_profile'


class PathProfileTests(unittest.TestCase):
    def profile(self, records, *options):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        directory = Path(temporary.name)
        trace = directory / 'input.trace'
        trace.write_bytes(b''.join(records))
        result = subprocess.run([str(ANALYZER), '--trace', str(trace), '--out', str(directory),
                                 *options], capture_output=True, text=True)
        self.assertEqual(result.returncode, 0, result.stderr)
        with (directory / 'summary_kv.csv').open() as stream:
            summary = {row['key']: float(row['value']) for row in csv.DictReader(stream)}
        with (directory / 'anchor_summary.csv').open() as stream:
            anchors = {int(row['start_pc'], 16): row for row in csv.DictReader(stream)}
        return summary, anchors

    @staticmethod
    def two_paths(iterations):
        records = []
        for n in range(iterations):
            taken = n % 2 == 0
            records += [GEN.rec(0x1000, 'alu'), GEN.rec(0x1004, 'cond', taken)]
            side = 0x2000 if taken else 0x1008
            records += [GEN.rec(side, 'alu'), GEN.rec(side + 4, 'alu'), GEN.rec(side + 8, 'jmp')]
        return records

    def test_second_path_covers_alternating_branch_and_stores_shared_prefix(self):
        summary, anchors = self.profile(self.two_paths(100), '--width', '4', '--P', '1')
        start = anchors[0x1000]
        self.assertEqual(int(start['distinct_paths']), 2)
        self.assertAlmostEqual(float(start['top1_coverage']), .5)
        self.assertEqual(float(start['top2_coverage']), 1)
        self.assertEqual(int(start['shared_prefix']), 2)
        self.assertEqual(int(start['unique_slots']), 6)
        self.assertLess(float(start['top2_budget_prefix_mean']), float(start['top2_prefix_mean']))
        self.assertGreater(summary['online_top2_full_coverage'], summary['online_top1_full_coverage'])

    def test_two_conditionals_create_four_paths_not_two_directions(self):
        records = []
        for n in range(80):
            a, b = n % 4 // 2, n % 2
            records += [GEN.rec(0x1000, 'cond', bool(a))]
            second = 0x2000 if a else 0x1004
            records += [GEN.rec(second, 'cond', bool(b))]
            end = (0x3000 if a else 0x4000) + (0x100 if b else 0)
            records += [GEN.rec(end, 'alu'), GEN.rec(end + 4, 'jmp')]
        _, anchors = self.profile(records, '--width', '4')
        start = anchors[0x1000]
        self.assertEqual(int(start['distinct_paths']), 4)
        self.assertAlmostEqual(float(start['top1_coverage']), .25)
        self.assertAlmostEqual(float(start['top2_coverage']), .5)

    def test_online_does_not_learn_from_its_current_window(self):
        summary, _ = self.profile([GEN.rec(0x1000, 'alu'), GEN.rec(0x1004, 'alu')], '--P', '1')
        self.assertEqual(summary['anchors'], 1)
        self.assertEqual(summary['online_top1_full_coverage'], 0)
        self.assertEqual(summary['online_top1_correct_prefix_mean'], 0)
        self.assertEqual(summary['oracle_top1_full_coverage'], 1)

    def test_warmup_trains_and_measurement_count_is_exact(self):
        records = [GEN.rec(0x1000, 'alu'), GEN.rec(0x1004, 'alu'), GEN.rec(0x1008, 'jmp')] * 100
        summary, _ = self.profile(records, '--width', '3', '--warmup', '30', '--max-instr', '60')
        self.assertEqual(summary['instructions'], 60)
        self.assertEqual(summary['online_top1_full_coverage'], 1)
        self.assertEqual(summary['online_top2_full_coverage'], 1)

    def test_path_includes_terminal_indirect_but_does_not_cross_it(self):
        records = [GEN.rec(0x1000, 'alu'), GEN.rec(0x1004, 'ind'), GEN.rec(0x2000, 'alu')]
        _, anchors = self.profile(records)
        self.assertEqual(int(anchors[0x1000]['top1_length']), 2)

    def test_exiting_direction_does_not_split_same_stored_instructions(self):
        summary, anchors = self.profile(self.two_paths(100), '--width', '2')
        self.assertEqual(int(anchors[0x1000]['distinct_paths']), 1)
        self.assertEqual(float(anchors[0x1000]['top1_coverage']), 1)

    def test_training_is_delayed_until_window_consumed(self):
        records = [GEN.rec(0x1000, 'jmp')] * 3
        summary, _ = self.profile(records, '--width', '3', '--P', '1')
        self.assertEqual(summary['online_top1_full_coverage'], 0)
        self.assertEqual(summary['online_cold_fraction'], 1)

    def test_terminal_branch_direction_and_shared_prefix_do_not_duplicate_branch(self):
        _, anchors = self.profile(self.two_paths(100), '--width', '4')
        start = anchors[0x1000]
        self.assertEqual(float(start['top1_prefix_mean']), 3)
        self.assertEqual(float(start['top2_prefix_mean']), 4)
        self.assertEqual(float(start['top2_budget_prefix_mean']), 3)

    def test_warmup_may_end_inside_ordinary_fetch_block(self):
        records = [GEN.rec(0x1000 + i * 4, 'alu') for i in range(100)]
        summary, _ = self.profile(records, '--warmup', '7', '--max-instr', '19')
        self.assertEqual(summary['instructions'], 19)
        self.assertEqual(summary['warmup_instructions'], 7)
        self.assertEqual(summary['first_block_sum'], 19)

    def test_compressed_reader_and_truncated_record_failure(self):
        with tempfile.TemporaryDirectory() as temporary:
            directory = Path(temporary)
            trace = directory / 'test.gz'
            trace.write_bytes(gzip.compress(b''.join(self.two_paths(50))))
            result = subprocess.run([str(ANALYZER), '--trace', str(trace), '--out', str(directory)],
                                    capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stderr)
            bad = directory / 'truncated.trace'
            bad.write_bytes(GEN.rec(0x1000, 'alu') + b'bad')
            result = subprocess.run([str(ANALYZER), '--trace', str(bad), '--out', str(directory)],
                                    capture_output=True, text=True)
            self.assertNotEqual(result.returncode, 0)
            self.assertIn('Truncated', result.stderr)


if __name__ == '__main__':
    unittest.main()
