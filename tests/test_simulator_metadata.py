import importlib.util
from pathlib import Path
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'scripts'))
from prepare_simulator_code import branch_type, prepare, validate_register_map


class StaticMetadataTests(unittest.TestCase):
    def test_per_point_general_register_ids_do_not_change_reserved_branch_ids(self):
        with tempfile.TemporaryDirectory() as temporary:
            path = Path(temporary) / 'registers.tsv'
            path.write_text('32 rax\n33 zmm0\n6 rsp\n25 rflags\n26 rip\n')
            self.assertEqual(len(validate_register_map(path)), 64)
            path.write_text('32 rax\n33 rip\n')
            with self.assertRaisesRegex(ValueError, 'reserved'):
                validate_register_map(path)
    def test_static_branch_classes(self):
        examples = {'jmp 0x400100': 0, 'jmp rax': 1,
                    'jmp qword ptr [rip+0x123]': 1, 'jz 0x400100': 2,
                    'loop 0x400100': 2, 'call 0x400100': 3,
                    'notrack call r12': 4, 'ret': 5, 'mov rax, rbx': 7}
        for disassembly, expected in examples.items():
            self.assertEqual(branch_type(disassembly), expected, disassembly)

    def test_instruction_size_comes_from_bytes_and_preserves_pc(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            source = root / 'disasm.tsv'
            source.write_text('runtime_pc\tsize_hex\tbytes\tdisassembly\timage\telf_vaddr\n'
                              '400000\ta\t48b80102030405060708\tmovabs rax, 0x0807060504030201\tx\t400000\n'
                              '40000a\t2\t75f4\tjnz 0x400000\tx\t40000a\n')
            output = root / 'code.tsv'
            receipt = prepare(source, output)
            self.assertEqual(output.read_text(), 'pc\tsize\tbranch_type\trepeat\n400000\t10\t7\t0\n40000a\t2\t2\t0\n')
            self.assertFalse(receipt['dynamic_outcomes_read'])


if __name__ == '__main__':
    unittest.main()
