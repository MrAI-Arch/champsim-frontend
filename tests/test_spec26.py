import argparse
import json
from pathlib import Path
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'scripts'))
from spec26_expand_setup import parse_command_file
from spec26_profile_worker import cluster, overlay_tree


class Spec26Tests(unittest.TestCase):
    def test_specinvoke_parser_supports_stdin_and_unredirected_compiler(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            executable = root / 'example'
            executable.write_text('ELF placeholder')
            command = root / 'speccmds.cmd'
            command.write_text('-E TOKEN ignored\n-r\n-N C\n-C ' + str(root) + '\n'
                               '-i input.txt -o out -e err ./example x < input.txt > out 2>> err\n'
                               './example source.c -O3 -o result.s\n')
            tasks = parse_command_file(command)
            self.assertEqual(len(tasks), 2)
            self.assertEqual(tasks[0]['stdin'], 'input.txt')
            self.assertEqual(tasks[0]['argv'], [str(executable), 'x'])
            self.assertEqual(tasks[1]['argv'][-2:], ['-o', 'result.s'])
            self.assertIsNone(tasks[1]['stdin'])

    def test_private_inputs_never_write_to_template(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            source = root / 'template'
            source.mkdir()
            (source / 'data.txt').write_text('original')
            destination = root / 'work'
            overlay_tree(source, destination)
            (destination / 'data.txt').write_text('changed')
            self.assertEqual((source / 'data.txt').read_text(), 'original')
            with self.assertRaises(FileExistsError):
                overlay_tree(source, destination)

    def test_cluster_excludes_tail_and_preserves_original_mass(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            (root / 'bbv.txt').write_text('T:1:100000000\nT:1:123\n')
            regions = cluster(root, {'full_intervals': 1, 'tail': 123, 'instructions': 100000123})
            self.assertEqual((root / 'bbv.full.txt').read_text(), 'T:1:100000000\n')
            self.assertEqual(regions[0]['interval'], 0)
            self.assertAlmostEqual(regions[0]['weight_within_command'], 100000000 / 100000123)

    def test_bad_bbv_counter_rejected(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            (root / 'bbv.txt').write_text('T:1:99999999\n')
            with self.assertRaisesRegex(RuntimeError, 'BBV interval'):
                cluster(root, {'full_intervals': 1, 'tail': 0, 'instructions': 100000000})


if __name__ == '__main__':
    unittest.main()
