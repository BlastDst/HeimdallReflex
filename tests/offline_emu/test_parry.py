"""Acceptance checks using production C++ plans and unmodified native PE code.

Fixtures supply runtime objects, inventories, active layers and TLS. No hook
replaces native instructions, VM operators, branch selection or hit results.
"""
import argparse
from pathlib import Path
import struct
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))
from gowr_assets import PeImage, HeroDcb
from native_fixture import NativeFixture

FRONT = 0x11CBBEB9CE82EB8
PARRIES = {1008, 1009, 1042, 2431, 2433, 2456}


class Tests(unittest.TestCase):
    pe = None
    dcb = None

    def fixture(self, mode=0, omni=True):
        return NativeFixture(self.pe, self.dcb, mode, omni)

    def test_auto_melee_and_projectile_keep_five_native_shield_routes(self):
        p = self.fixture()
        routes = {0x5D8: (2431, 2433), 0x5DD: (1008, 1042),
                  0x5DB: (2456, 2456), 0x5DC: (1008, 1008), 0x5D9: (None, None)}
        for shield, expected in routes.items():
            p.equip(shield)
            for flags, target in zip((1, 5), expected):
                with self.subTest(shield=hex(shield), flags=flags):
                    p.qword(p.event + 0x30, flags)
                    self.assertEqual(p.select(), target)
                    self.assertIn(self.pe.base + 0xB36A70, p.calls)
                    self.assertIn(self.pe.base + 0xB373D0, p.calls)

    def test_full_hit_resolution_and_red_ring_override(self):
        p = self.fixture()
        self.assertTrue(p.hit())
        for function in (0xD19B00, 0xB3ED00, 0xB3EC30, 0xC82D80, 0xCAC160, 0x5E3290, 0x5E3050):
            self.assertIn(self.pe.base + function, p.calls)
        self.assertFalse(p.hit(red=True))

    def test_exclusions_reject_native_hit_and_native_branch(self):
        p = self.fixture()
        for excluded in (0x400000000, 0x80000000, 0x20000000):
            with self.subTest(excluded=hex(excluded)):
                p.qword(p.event + 0x30, excluded | 1)
                self.assertFalse(p.hit(flags=excluded | 1))
                self.assertNotIn(p.select(), PARRIES)
        p.qword(p.event + 0x30, 1)
        p.dword(p.event + 0x40, 2)
        self.assertFalse(p.hit(tags=2))
        self.assertNotIn(p.select(), PARRIES)

    def test_direction_changes_hit_and_branch_together(self):
        for omni in (False, True):
            p = self.fixture(omni=omni)
            for side in (FRONT, FRONT ^ 1):
                with self.subTest(omni=omni, side=hex(side)):
                    p.qword(p.event + 0x60, side)
                    expected = omni or side == FRONT
                    self.assertEqual(p.hit(side=side), expected)
                    self.assertEqual(p.select() in PARRIES, expected)

    def test_native_menu_and_cutscene_guards_remain_active(self):
        p = self.fixture()
        for context in (1, 2, 3):
            with self.subTest(context=context):
                p.dword(p.HEAP + 0x250A0, context)
                self.assertNotIn(p.select(), PARRIES)
        p.dword(p.HEAP + 0x250A0, 0)
        self.assertEqual(p.select(), 2431)

    def test_manual_has_no_idle_global_block_or_forced_parry(self):
        p = self.fixture(mode=1)
        self.assertFalse(p.hit())
        self.assertNotIn(p.select(), PARRIES)
        self.assertEqual(p.emu.mem_read(self.pe.base + 0x6099640, 32 * 16), bytes(32 * 16))

    def test_manual_guard_windows_include_eighteen_seconds(self):
        p = self.fixture(mode=1)
        # These are valid native shield/move combinations. 2422/2423 are
        # Dauntless loops; other shields use the shared guard loops.
        for shield, move, target in ((0x5D8, 2422, 2431), (0x5D8, 2423, 2431),
                                     (0x5DD, 2449, 1008), (0x5DB, 2449, 2456),
                                     (0x5DC, 2461, 1008)):
            p.equip(shield)
            for elapsed in (0.0, 0.2, 18.0, 24.0):
                with self.subTest(shield=hex(shield), move=move, elapsed=elapsed):
                    p.current_move(move, elapsed)
                    self.assertEqual(p.select(), target)
        p.current_move(2422, 18.0)
        p.equip(0x5D8)
        p.held_block_actions()
        # Native held-block actions accept the physical hit category.
        p.qword(p.event + 0x30, 0x2000000)
        self.assertTrue(p.hit(flags=0x2000000))
        self.assertEqual(p.select(), 2431)
        self.assertFalse(p.hit(flags=0x2000000, red=True))

    def test_manual_native_projectile_and_omni_predicates(self):
        for omni in (False, True):
            p = self.fixture(mode=1, omni=omni)
            p.current_move(2449, 18.0)
            p.equip(0x5DD)
            p.qword(p.event + 0x30, 5)
            self.assertEqual(p.select(), 1042)
            p.qword(p.event + 0x60, FRONT ^ 1)
            self.assertEqual(p.select() in PARRIES, omni)
            p.qword(p.event + 0x30, 0x400000005)
            self.assertNotIn(p.select(), PARRIES)

    def test_manual_omni_hit_keeps_vanilla_blocks_and_disables_cached_action(self):
        for omni in (False, True):
            p = self.fixture(mode=1, omni=omni)
            p.current_move(2422, 18.0)
            p.held_block_actions()
            self.assertTrue(p.hit(flags=0x2000000, tags=2))  # original front block
            self.assertEqual(p.hit(flags=0x2000000, side=FRONT ^ 1), omni)
            self.assertFalse(p.hit(flags=0x2000000, tags=2, side=FRONT ^ 1))
            self.assertFalse(p.hit(flags=0x2000000, side=FRONT ^ 1, red=True))
            p.rollback()  # active layer still retains every action pointer
            self.assertFalse(p.hit(flags=0x2000000, side=FRONT ^ 1))
            self.assertTrue(p.hit(flags=0x2000000, tags=2))

    def test_handle_binding_and_removal_restore_full_hit_behavior(self):
        p = self.fixture()
        self.assertTrue(p.hit())
        p.word(p.player + 0x1DC, 0x5678)
        self.assertFalse(p.hit())
        p.word(p.player + 0x1DC, 0x1234)
        self.assertTrue(p.hit())
        p.rollback()
        self.assertFalse(p.hit())
        self.assertNotIn(p.select(), PARRIES)

    def test_both_modes_restore_dcb_table_and_native_time_window(self):
        relocated = bytes(self.dcb.relocate(NativeFixture.DCB))
        for mode in (0, 1):
            for omni in (False, True):
                with self.subTest(mode=mode, omni=omni):
                    p = self.fixture(mode, omni)
                    p.current_move(2422, 18.0)
                    self.assertEqual(p.select(), 2431)
                    p.rollback()
                    self.assertEqual(bytes(p.emu.mem_read(p.DCB, len(relocated))), relocated)
                    self.assertEqual(p.emu.mem_read(self.pe.base + 0x6099640, 512), bytes(512))
                    self.assertNotIn(p.select(), PARRIES)
                    # No code bytes are patched, including menu/cutscene guards.
                    for _, rva, _, raw, size in self.pe.sections:
                        if rva == 0x1000:
                            self.assertEqual(bytes(p.emu.mem_read(self.pe.base + rva, size)),
                                             self.pe.data[raw:raw + size])


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--exe", required=True)
    parser.add_argument("--dcb", required=True)
    args, remaining = parser.parse_known_args()
    Tests.pe, Tests.dcb = PeImage(args.exe), HeroDcb(args.dcb)
    unittest.main(argv=[sys.argv[0]] + remaining)
