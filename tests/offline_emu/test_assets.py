"""Read-only schema checks against the user's actual PE/DCB; no game execution."""
import argparse
from pathlib import Path
import struct
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))
from gowr_assets import PeImage, HeroDcb


class Tests(unittest.TestCase):
    pe = None
    dcb = None

    def test_pe_identity(self):
        self.assertEqual(len(self.pe.data), 46685144)
        self.assertEqual((self.pe.base, self.pe.size, self.pe.timestamp),
                         (0x140000000, 0x69D6000, 0x6859AD47))
        self.assertEqual(self.pe.raw(0xC7C4C4, 7), bytes.fromhex("48 8b 15 65 5f f1 04"))

    def test_dcb_roots_and_known_moves(self):
        dcb = self.dcb
        self.assertEqual(len(dcb.data), 13273196)
        self.assertEqual(dcb.ROOT - dcb.RELOCATION_ORIGIN, 0xB0)
        self.assertEqual(len(dcb.moves), 3954)
        self.assertEqual(len(dcb.pointers(dcb.ROOT + 0x200)), 1153)
        self.assertEqual(dcb.u64(dcb.moves[2431] + 0x68), 0xD7B0A80336359550)
        self.assertEqual(dcb.u64(dcb.moves[1008] + 0x68), 0xAA263D8C05D360D)

    def test_relocation_preserves_relative_targets(self):
        dcb = self.dcb
        base = 0x50000000
        relocated = dcb.relocate(base)
        for relative in struct.unpack_from(f"<{dcb.u32(0xB304F4)}I", dcb.data, 0xB304F8):
            offset = relative + dcb.RELOCATION_ORIGIN
            target = dcb.pointer(offset)
            self.assertEqual(struct.unpack_from("<Q", relocated, offset)[0],
                             base + target if target else 0)
        self.assertEqual(struct.unpack_from("<Q", relocated, dcb.ROOT + 0x1F0)[0],
                         base + dcb.pointer(0x760))

    def test_onslaught_native_melee_route(self):
        dcb = self.dcb
        targets = set()
        by_address = {address: index for index, address in enumerate(dcb.moves)}
        for index in (2422, 2423, 2449, 2461):
            for branch in dcb.pointers(dcb.moves[index]):
                if struct.unpack_from("<H", dcb.data, branch + 0x42)[0] != 0x42:
                    continue
                expression = dcb.pointer(branch + 8)
                if not expression:
                    continue
                constants = struct.unpack_from(f"<{dcb.u32(expression)}Q", dcb.data, expression + 8)
                if 0x5DC in constants:
                    targets.add(by_address[dcb.pointer(branch)])
        self.assertIn(1008, targets)
        self.assertNotIn(2456, targets)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--exe", required=True)
    parser.add_argument("--dcb", required=True)
    args, remaining = parser.parse_known_args()
    Tests.pe = PeImage(args.exe)
    Tests.dcb = HeroDcb(args.dcb)
    unittest.main(argv=[sys.argv[0]] + remaining)
