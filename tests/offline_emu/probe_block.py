"""Exercise the proposed registration point with unmodified GoWR x64 code.

This is a feasibility probe, not the EMU-01..09 acceptance suite. Game objects
and action-layer containers are fixtures; c82d80, cac160, b3ec30, 5e3290,
5e3050 and the security-cookie check execute from the user's PE without stubs.
"""
import argparse
from pathlib import Path
import struct
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))
from gowr_assets import PeImage
from unicorn import Uc, UC_ARCH_X86, UC_MODE_64, UC_HOOK_CODE
from unicorn.x86_const import (
    UC_X86_REG_RAX, UC_X86_REG_RCX, UC_X86_REG_RDX, UC_X86_REG_R8,
    UC_X86_REG_R9, UC_X86_REG_RSP,
)


class BlockProbe:
    INSTRUCTION_LIMIT = 100000
    HEAP = 0x20000000
    STACK = 0x30000000
    STOP = 0x40000000

    def __init__(self, pe):
        self.pe = pe
        self.emu = Uc(UC_ARCH_X86, UC_MODE_64)
        pe.map_into(self.emu)
        self.emu.mem_map(self.HEAP, 0x10000)
        self.emu.mem_map(self.STACK, 0x10000)
        self.emu.mem_map(self.STOP, 0x1000)
        self.calls = set()
        self.emu.hook_add(UC_HOOK_CODE, lambda _, address, size, data: self.calls.add(address))
        self.player = self.HEAP + 0x1000
        self.creature = self.HEAP + 0x2000
        self.action = self.HEAP + 0x3000
        self.owner = self.HEAP + 0x3100
        self.layers = self.HEAP + 0x4000
        self.layer = self.HEAP + 0x5000
        self.stack = self.HEAP + 0x6000
        self.hit_flags = self.HEAP + 0x7000
        self.part_mask = self.HEAP + 0x7010
        self.qword(self.player + 8, self.creature)
        self.dword(self.creature + 0x1E8, 1 << 25)
        self.word(self.creature + 0x1DC, 0x1234)
        self.word(self.creature + 0x1DE, 7)
        self.handle = (7 << 18) | (0x1234 << 1) | 1
        self.qword(self.owner + 0x28, self.action)
        self.qword(self.action + 0x10, 0x7FFFFFFFFFFFFFFF)
        self.qword(self.action + 0x18, 0x4A0000000)
        self.qword(self.action + 0x20, 0x7FFFFFFFFFFFFFFF)
        self.qword(self.hit_flags, 1)
        self.qword(self.part_mask, 0x100)  # _PART_BODY

    def qword(self, address, value):
        self.emu.mem_write(address, struct.pack("<Q", value))

    def dword(self, address, value):
        self.emu.mem_write(address, struct.pack("<I", value))

    def word(self, address, value):
        self.emu.mem_write(address, struct.pack("<H", value))

    def register(self, slot=0):
        table = self.pe.base + 0x6099640 + slot * 16
        self.qword(table, self.handle)
        self.qword(table + 8, self.owner)

    def call(self, rva, *args):
        stack = self.STACK + 0xF008
        self.qword(stack, self.STOP)
        self.emu.reg_write(UC_X86_REG_RSP, stack)
        for register, arg in zip((UC_X86_REG_RCX, UC_X86_REG_RDX, UC_X86_REG_R8, UC_X86_REG_R9), args):
            self.emu.reg_write(register, arg)
        for i, arg in enumerate(args[4:]):
            self.qword(stack + 0x28 + i * 8, arg)
        self.calls.clear()
        self.emu.emu_start(self.pe.base + rva, self.STOP, count=self.INSTRUCTION_LIMIT)
        assert self.emu.reg_read(UC_X86_REG_RSP) == stack + 8, "Function did not return"
        return self.emu.reg_read(UC_X86_REG_RAX)

    def block(self, side=0):
        return self.call(0xC82D80, 0, self.player, self.layer, 0, self.hit_flags, self.part_mask, side)

    def layer_chain(self, stacks=1, layers=1):
        self.qword(self.stack, self.layers)
        self.dword(self.stack + 0x50, stacks)
        self.qword(self.layers + 8, self.layer)
        self.dword(self.layers + 0x48, layers)
        self.dword(self.layer + 0x80, 0)
        return self.call(0xB3EC30, self.stack, 0, self.player, 1, 0x100, 0) & 0xFF


class Tests(unittest.TestCase):
    pe = None

    def setUp(self):
        self.probe = BlockProbe(self.pe)

    def test_no_registration_does_not_block(self):
        self.assertEqual(self.probe.block(), 0)

    def test_last_slot_is_slot_31(self):
        p = self.probe
        p.register(31)
        self.assertEqual(p.block(), p.action)
        for function in (0xCAC160, 0x5E3290, 0x5E3050):
            self.assertIn(p.pe.base + function, p.calls)

    def test_registration_is_bound_to_game_object(self):
        p = self.probe
        p.register()
        p.word(p.creature + 0x1DC, 0x5678)
        self.assertEqual(p.block(), 0)

    def test_excluded_flags_are_rejected(self):
        p = self.probe
        p.register()
        for flag in (0x20000000, 0x80000000, 0x400000000):
            with self.subTest(flag=hex(flag)):
                p.qword(p.hit_flags, flag | 1)
                self.assertEqual(p.block(), 0)

    def test_registered_action_is_found_through_active_layer(self):
        p = self.probe
        p.register()
        self.assertEqual(p.layer_chain(), 1)
        self.assertIn(p.pe.base + 0xC82D80, p.calls)

    def test_no_active_layer_never_consults_global_table(self):
        p = self.probe
        p.register()
        self.assertEqual(p.layer_chain(layers=0), 0)
        self.assertNotIn(p.pe.base + 0xCAC160, p.calls)

    def test_no_combat_stack_never_consults_global_table(self):
        p = self.probe
        p.register()
        self.assertEqual(p.layer_chain(stacks=0), 0)
        self.assertNotIn(p.pe.base + 0xCAC160, p.calls)

    def test_native_mask_accepts_body_and_default_parts(self):
        p = self.probe
        p.register()
        for part in (0x100, 1):
            with self.subTest(part=hex(part)):
                p.qword(p.part_mask, part)
                self.assertEqual(p.block(), p.action)

    def test_left_claw_mask_rejects_body_and_default_parts(self):
        p = self.probe
        p.register()
        p.qword(p.action + 0x20, 0x10000)
        for part in (0x100, 1):
            with self.subTest(part=hex(part)):
                p.qword(p.part_mask, part)
                self.assertEqual(p.block(), 0)
        p.qword(p.part_mask, 0x10000)  # _PART_LEFT_CLAW
        self.assertEqual(p.block(), p.action)

    def test_native_front_side_filter(self):
        p = self.probe
        p.register()
        front = 0x11CBBEB9CE82EB8
        p.qword(p.action + 0x28, front)
        self.assertEqual(p.block(front), p.action)
        self.assertEqual(p.block(front ^ 1), 0)
        # The native action predicate accepts a missing side; the branch
        # expression still needs its own direction guard.
        self.assertEqual(p.block(0), p.action)
        p.qword(p.action + 0x28, 0)
        self.assertEqual(p.block(front ^ 1), p.action)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--exe", required=True)
    args, unittest_args = parser.parse_known_args()
    Tests.pe = PeImage(args.exe)
    unittest.main(argv=[sys.argv[0]] + unittest_args)
