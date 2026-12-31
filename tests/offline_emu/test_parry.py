"""Acceptance checks using production C++ plans and unmodified native PE code.

Fixtures supply runtime objects, inventories, active layers and TLS. No hook
replaces native instructions, VM operators, branch selection or hit results.
"""
import argparse
from collections import Counter
from pathlib import Path
import struct
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))
from gowr_assets import PeImage, HeroDcb
from native_fixture import NativeFixture

FRONT = 0x11CBBEB9CE82EB8
REAR = FRONT ^ 1
TIER01 = 0x02000000
YELLOW = 0x40000000
NO_PARRY = 0x400000000
PARRIES = {1008, 1009, 1042, 2431, 2433, 2456}
ROUTES = {0x5D8: (2431, 2433), 0x5DD: (1008, 1042), 0x5DB: (2456, 2456),
          0x5DC: (1008, 1008), 0x5D9: (None, None)}
GUARD_LOOPS = {0x5D8: 2424, 0x5DD: 1002, 0x5DB: 2450, 0x5DC: 2463, 0x5D9: 2438}


class Tests(unittest.TestCase):
    pe = None
    dcb = None

    def fixture(self, mode=0, omni=True):
        return NativeFixture(self.pe, self.dcb, mode, omni)

    def test_auto_melee_and_projectile_keep_five_native_shield_routes(self):
        p = self.fixture()
        for shield, expected in ROUTES.items():
            for rond in (1, 2):
                p.equip(shield, rond)
                for difficulty in range(4):
                    p.difficulty(difficulty)
                    for flags, target in zip((1, 5), expected):
                        with self.subTest(shield=hex(shield), rond=rond, difficulty=difficulty, flags=flags):
                            p.qword(p.event + 0x30, flags)
                            self.assertEqual(p.select(), target)
                            self.assertIn(self.pe.base + 0xB36A70, p.calls)
                            self.assertIn(self.pe.base + 0xB373D0, p.calls)

    def test_full_hit_resolution_and_red_ring_override(self):
        p = self.fixture()
        self.assertTrue(p.hit(flags=TIER01, part_mask=0x100))
        for function in (0xD19B00, 0xB3ED00, 0xB3EC30, 0xC82D80, 0xCAC160, 0x5E3290, 0x5E3050):
            self.assertIn(self.pe.base + function, p.calls)
        for flags, part_mask in ((TIER01, 0x100), (YELLOW, 1), (TIER01 | 5, 0x100), (YELLOW | 5, 1)):
            with self.subTest(flags=hex(flags), part=hex(part_mask)):
                p.qword(p.event + 0x30, flags)
                self.assertTrue(p.hit(flags=flags, part_mask=part_mask))
                self.assertEqual(p.select(), 2433 if flags & 4 else 2431)
                self.assertFalse(p.hit(flags=flags, part_mask=part_mask, red=True))

    def test_native_hit_saves_full_projectile_action_with_zero_tail(self):
        p = self.fixture()
        self.assertTrue(p.hit(flags=TIER01 | 5))
        action = p.projectile_block_action()
        owner = p.read_pointer(self.pe.base + 0x6099648)
        self.assertEqual(p.read_pointer(owner + 0x28), action)
        self.assertGreaterEqual(owner, action + 0x48)
        self.assertEqual(p.emu.mem_read(action, 1), b"\x21")
        self.assertEqual(p.read_pointer(action + 0x20), 0x7FFFFFFFFFFFFFFF)
        p.qword(action + 0x20, 0x10000)  # reproduce the old PartMask failure
        self.assertFalse(p.hit(flags=TIER01 | 5))

    def test_exclusions_reject_native_hit_and_native_branch(self):
        p = self.fixture()
        for excluded in (NO_PARRY, 0x80000000, 0x20000000):
            with self.subTest(excluded=hex(excluded)):
                p.qword(p.event + 0x30, excluded | 1)
                self.assertFalse(p.hit(flags=excluded | 1))
                self.assertNotIn(p.select(), PARRIES)
        p.qword(p.event + 0x30, 1)
        p.dword(p.event + 0x40, 0x8000)  # CAN_DEFEND alone
        self.assertTrue(p.hit(part_mask=0x100))
        self.assertNotIn(p.select(), PARRIES)
        p.dword(p.event + 0x40, 0x18000)
        self.assertFalse(p.hit(part_mask=1 << 63))
        self.assertEqual(p.select(), 2431)

    def test_direction_changes_hit_and_branch_together(self):
        for omni in (False, True):
            p = self.fixture(omni=omni)
            for side in (FRONT, REAR):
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
        header = self.dcb.ROOT + 0x200
        self.assertEqual(p.read_list(p.DCB + header), tuple(p.DCB + b for b in self.dcb.pointers(header)))
        self.assertEqual(p.emu.mem_read(self.pe.base + 0x6099640, 32 * 16), bytes(32 * 16))

    def test_sustained_guard_matrix_in_both_modes(self):
        for mode in (0, 1):
            p = self.fixture(mode)
            p.qword(p.event + 0x60, REAR)
            for shield, move in GUARD_LOOPS.items():
                if shield == 0x5D9:
                    continue  # Native absorption is checked separately.
                p.held_block_actions(move)
                for rond in (1, 2):
                    p.equip(shield, rond)
                    for difficulty in range(4):
                        p.difficulty(difficulty)
                        for elapsed in (0.0, 0.5, 18.0, 24.0):
                            p.current_move(move, elapsed)
                            for flags, part_mask, target in ((TIER01, 0x100, ROUTES[shield][0]),
                                                             (YELLOW | 5, 1, ROUTES[shield][1])):
                                with self.subTest(mode=mode, move=move, rond=rond, difficulty=difficulty,
                                                  elapsed=elapsed, flags=hex(flags)):
                                    p.qword(p.event + 0x30, flags)
                                    self.assertTrue(p.hit(flags=flags, part_mask=part_mask, side=REAR))
                                    self.assertEqual(p.select(), target)
                                    self.assertFalse(p.hit(flags=flags, part_mask=part_mask, side=REAR, red=True))

    def test_guardian_and_spartan_raises_keep_both_parry_routes(self):
        p = self.fixture(mode=1)
        p.equip(0x5DD)
        p.held_block_actions(998)
        children = self.dcb.pointers(self.dcb.moves[1001] + 0x30)
        for move in (999, 1000):
            self.assertIn(self.dcb.moves[move], [self.dcb.pointer(child) for child in children])
            p.current_move(move, 18.0)
            for flags, target in zip((TIER01, TIER01 | 5), ROUTES[0x5DD]):
                with self.subTest(move=move, flags=hex(flags)):
                    p.qword(p.event + 0x30, flags)
                    self.assertTrue(p.hit(flags=flags))
                    self.assertEqual(p.select(), target)

    def test_no_parry_hit_still_selects_native_guard_reaction(self):
        p = self.fixture(mode=1)
        p.equip(0x5DD)
        p.current_move(1002, 18.0)
        p.held_block_actions(1002)
        p.qword(p.event + 0x30, TIER01 | NO_PARRY)
        self.assertTrue(p.hit(flags=TIER01 | NO_PARRY))
        reaction = p.select()
        self.assertIsNotNone(reaction)
        self.assertNotIn(reaction, PARRIES)
        p.rollback()
        self.assertEqual(p.select(), reaction)

    def test_stonewall_keeps_native_absorption_and_guard_break(self):
        for mode in (0, 1):
            p = self.fixture(mode)
            p.current_move(GUARD_LOOPS[0x5D9], 18.0)
            p.held_block_actions(GUARD_LOOPS[0x5D9])
            for rond in (1, 2):
                p.equip(0x5D9, rond)
                for difficulty in range(4):
                    p.difficulty(difficulty)
                    for flags, target in ((TIER01, 2439), (YELLOW, 2443)):
                        with self.subTest(mode=mode, rond=rond, difficulty=difficulty, flags=hex(flags)):
                            p.qword(p.event + 0x30, flags)
                            self.assertTrue(p.hit(flags=flags))
                            self.assertEqual(p.select(), target)

    def test_manual_native_projectile_and_omni_predicates(self):
        for omni in (False, True):
            p = self.fixture(mode=1, omni=omni)
            p.current_move(2449, 18.0)
            p.equip(0x5DD)
            p.qword(p.event + 0x30, 5)
            self.assertEqual(p.select(), 1042)
            p.qword(p.event + 0x60, REAR)
            self.assertEqual(p.select() in PARRIES, omni)
            p.qword(p.event + 0x30, NO_PARRY | 5)
            self.assertNotIn(p.select(), PARRIES)

    def test_all_nine_omni_guard_actions_and_cached_action_retirement(self):
        p = self.fixture(mode=1)
        p.qword(p.event + 0x60, REAR)
        child, = self.dcb.pointers(self.dcb.moves[1011] + 0x30)
        self.assertEqual(self.dcb.pointer(child), self.dcb.moves[1010])
        for shield, active, action_move in ((0x5DD, 998, 998), (0x5DD, 1002, 1002), (0x5DD, 1011, 1010),
                                            (0x5D8, 2421, 2421), (0x5D8, 2424, 2424), (0x5DB, 2448, 2448),
                                            (0x5DB, 2450, 2450), (0x5DC, 2460, 2460), (0x5DC, 2463, 2463)):
            with self.subTest(shield=hex(shield), action_move=action_move):
                p.current_move(active, 18.0)
                p.equip(shield)
                p.held_block_actions(action_move)
                for flags, part_mask in ((TIER01, 0x100), (YELLOW, 1)):
                    p.qword(p.event + 0x30, flags)
                    self.assertTrue(p.hit(flags=flags, part_mask=part_mask, side=REAR))
                    self.assertEqual(p.select(), ROUTES[shield][0])
        action = p.projectile_block_action()
        self.assertEqual(p.read_pointer(action + 0x10), 0x7FFFFFFFFFFFFFFF)
        p.rollback()  # active layer still retains every action pointer
        self.assertEqual(p.read_pointer(action + 0x10), 0)
        self.assertFalse(p.hit(flags=TIER01, side=REAR))
        self.assertTrue(p.hit(flags=TIER01))

    def test_manual_direction_filters_and_native_front_block(self):
        for omni in (False, True):
            p = self.fixture(mode=1, omni=omni)
            p.current_move(2424, 18.0)
            p.held_block_actions(2424)
            p.qword(p.event + 0x30, TIER01)
            self.assertTrue(p.hit(flags=TIER01))
            self.assertEqual(p.select(), 2431)
            p.qword(p.event + 0x60, REAR)
            self.assertEqual(p.hit(flags=TIER01, side=REAR), omni)
            self.assertEqual(p.select() in PARRIES, omni)

    def test_all_native_sources_share_canonical_guard_and_global_groups(self):
        p = self.fixture()
        sources = (999, 1000, 1011, 2422, 2423, 2449, 2457, 2461, 2462, 2464, 2502,
                   2526, 2527, 2528, 2537, 2541, 2542, 2543)
        targets = {self.dcb.moves[i] for i in PARRIES}
        branches = {branch for move in sources for branch in self.dcb.pointers(self.dcb.moves[move])
                    if self.dcb.pointer(branch) in targets and self.dcb.data[branch + 0x42:branch + 0x44] == b"\x42\0"}
        self.assertEqual(len(branches), 194)
        for branch in branches:
            self.assertTrue(p.ARENA <= p.read_pointer(p.DCB + branch + 8) < p.arena_end)
            self.assertEqual(p.emu.mem_read(p.DCB + branch + 0x18, 4), struct.pack("<I", 0x3C000000))

        for branch in p.read_list(p.DCB + self.dcb.moves[1002]):
            if p.emu.mem_read(branch + 0x1C, 1) == b"\x0e":
                header = p.read_pointer(branch + 0x20)
                original = self.dcb.pointers(header - p.DCB)
                if len(original) == 31:
                    guard = p.read_list(header)
                    break
        else:
            self.fail("Guard reaction list absent from move 1002")
        self.assertEqual(len(guard), len(original))
        self.assertEqual(guard[:9] + guard[10:], tuple(p.DCB + b for b in original[:9] + original[10:]))
        globals_ = p.read_list(p.DCB + self.dcb.ROOT + 0x200)
        guard_original, *copies = p.read_list(p.read_pointer(guard[9] + 0x20))
        global_original, *global_copies = p.read_list(p.read_pointer(globals_[626] + 0x20))
        self.assertEqual(guard_original, p.DCB + original[9])
        self.assertEqual(global_original, p.DCB + self.dcb.pointers(self.dcb.ROOT + 0x200)[626])
        self.assertEqual(copies, global_copies)
        counts = Counter(self.dcb.moves.index(p.read_pointer(b) - p.DCB) for b in copies)
        self.assertEqual(counts, {1008: 12, 1042: 6, 2431: 3, 2433: 3, 2456: 6})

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
