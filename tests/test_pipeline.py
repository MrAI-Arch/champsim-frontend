import importlib.util
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'scripts'))
from offline_common import atomic_json, sha256_file
from run_offline_point import run_point
from summarize import aggregate, summarize
from summarize_paths import aggregate_paths, COUNTERS, SCALARS

SPEC = importlib.util.spec_from_file_location('gen_trace_pipeline', ROOT / 'scripts/gen_test_trace.py')
GEN = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(GEN)


class PipelineTests(unittest.TestCase):
    def test_path_coverage_weights_anchor_density(self):
        commands = [{'id': 'a', 'benchmark': 'bench', 'command_instructions': 1000},
                    {'id': 'b', 'benchmark': 'bench', 'command_instructions': 1000}]
        completed = []
        for command, anchors, hits in [('a', 10, 10), ('b', 90, 0)]:
            point = {'id': command + '/r', 'benchmark': 'bench', 'command_id': command,
                     'weight_within_command': .5}
            summary = {'instructions': 100, 'anchors': anchors,
                       **{name: 0 for name in SCALARS},
                       'windows_with_unstable_fraction': 0, 'windows_multiple_unstable_fraction': 0}
            for policy in ['online', 'oracle']:
                summary.update({policy + '_' + counter: 0 for counter in COUNTERS})
                summary[policy + '_top1_full_hits'] = hits
                summary[policy + '_top2_full_hits'] = hits
                summary[policy + '_two_paths_available_fraction'] = 0
                summary[policy + '_cold_fraction'] = 0
            completed.append((point, summary))
        row = aggregate_paths({'commands': commands}, completed)[0]
        self.assertEqual(row['online_top1_full_coverage'], .1)
        self.assertEqual(row['retained_mass_fraction'], .5)

    def test_supply_uses_cycles_not_arithmetic_mean(self):
        commands = [
            {'id': 'a', 'benchmark': 'bench', 'command_instructions': 1000},
            {'id': 'b', 'benchmark': 'bench', 'command_instructions': 3000},
        ]
        completed = []
        for command, supply in [('a', 2), ('b', 10)]:
            point = {'id': command + '/r', 'benchmark': 'bench', 'command_id': command,
                     'weight_within_command': 0.5}
            summary = dict(instructions=100, cycles_1taken=100 / supply,
                           cycles_2taken=100 / supply, cycles_tc_ideal=100 / supply,
                           tc_instr_frac=1, hot_total_benefit=0, eligible_candidates=0,
                           **{'reason_' + name: 0 for name in
                              ['unstable_cond', 'indirect', 'return', 'other_branch', 'taken_cap', 'width', 'eof']},
                           **{'coverage_at_' + str(capacity): 0 for capacity in [512, 1024, 2048, 4096]})
            completed.append((point, summary))
        row = aggregate({'commands': commands}, {'width': 16}, completed)[0]
        self.assertEqual(row['supply_tc_ideal'], 5)
        self.assertEqual(row['retained_mass_fraction'], 0.5)
        self.assertEqual(row['omitted_mass_fraction'], 0.5)

    def test_worker_completion_is_repeatable_and_detects_modified_input(self):
        with tempfile.TemporaryDirectory() as temporary:
            run = Path(temporary)
            (run / 'bin').mkdir()
            shutil.copy2(ROOT / 'build/tc_offline', run / 'bin/tc_offline')
            trace = run / 'tiny.trace'
            trace.write_bytes(b''.join([GEN.rec(0x1000, 'jmp')] * 100))
            mapping = run / 'registers.tsv'
            mapping.write_text('32\trax\n')
            parameters = run / 'simulation_parameters.json'
            parameters.write_text('{}')
            point = {'id': 'bench.cmd00/region00', 'command_id': 'bench.cmd00', 'benchmark': 'bench',
                     'weight_within_command': 0.5, 'trace': str(trace), 'trace_bytes': trace.stat().st_size,
                     'trace_mtime_ns': trace.stat().st_mtime_ns, 'trace_sha256': sha256_file(trace),
                     'register_map': str(mapping), 'register_map_sha256': sha256_file(mapping),
                     'simulation_parameters': str(parameters),
                     'simulation_parameters_sha256': sha256_file(parameters), 'warmup': 7, 'measurement': 80}
            config = {'binary_sha256': sha256_file(run / 'bin/tc_offline'), 'config_sha256': 'test',
                      'analyzer_args': [], 'width': 16, 'limitations': []}
            atomic_json(run / 'config.json', config)
            atomic_json(run / 'scope.json', {'points': [point], 'commands': [
                {'id': 'bench.cmd00', 'benchmark': 'bench', 'command_instructions': 1000}]})
            run_point(run, 0)
            receipt = run / 'points/bench.cmd00/region00/COMPLETE.json'
            first = receipt.read_bytes()
            run_point(run, 0)
            self.assertEqual(first, receipt.read_bytes())
            self.assertEqual(summarize(run)['complete'], 1)
            receipt.unlink()
            trace.write_bytes(trace.read_bytes() + GEN.rec(0x2000, 'alu'))
            with self.assertRaisesRegex(ValueError, 'Trace changed'):
                run_point(run, 0)

    def test_top2_worker_and_summary_end_to_end(self):
        with tempfile.TemporaryDirectory() as temporary:
            run = Path(temporary)
            (run / 'bin').mkdir()
            shutil.copy2(ROOT / 'build/path_profile', run / 'bin/path_profile')
            trace = run / 'input.trace'
            trace.write_bytes(b''.join([GEN.rec(0x1000, 'jmp')] * 100))
            mapping = run / 'registers.tsv'
            mapping.write_text('32\trax\n')
            parameters = run / 'simulation_parameters.json'
            parameters.write_text('{}')
            point = {'id': 'bench.cmd00/r', 'command_id': 'bench.cmd00', 'benchmark': 'bench',
                     'weight_within_command': 1., 'trace': str(trace), 'trace_bytes': trace.stat().st_size,
                     'trace_mtime_ns': trace.stat().st_mtime_ns, 'trace_sha256': sha256_file(trace),
                     'register_map': str(mapping), 'register_map_sha256': sha256_file(mapping),
                     'simulation_parameters': str(parameters), 'simulation_parameters_sha256': sha256_file(parameters),
                     'warmup': 10, 'measurement': 80}
            config = {'experiment': 'top2_path_coverage', 'binary_name': 'path_profile',
                      'binary_sha256': sha256_file(run / 'bin/path_profile'), 'config_sha256': 'test',
                      'analyzer_args': [], 'width': 16, 'limitations': []}
            atomic_json(run / 'config.json', config)
            atomic_json(run / 'scope.json', {'points': [point], 'commands': [
                {'id': 'bench.cmd00', 'benchmark': 'bench', 'command_instructions': 1000}]})
            run_point(run, 0)
            status = summarize(run)
            self.assertEqual(status['complete'], 1)
            row = status['benchmark_results'][0]
            self.assertEqual(row['online_top1_full_coverage'], 1)
            self.assertEqual(row['online_top2_full_coverage'], 1)
            self.assertTrue((run / 'report.md').is_file())


if __name__ == '__main__':
    unittest.main()
