"""Unmodified PE code plus relocated DCB and the production C++ patch plan.

Only runtime object data and the native intrinsic table are fixtures. No code
hooks replace a function or force a predicate result.
"""
from pathlib import Path
import struct
import subprocess

from probe_block import BlockProbe
from unicorn.x86_const import UC_X86_REG_GS_BASE


class NativeFixture(BlockProbe):
    INSTRUCTION_LIMIT = 1000000
    DCB = 0x50000000
    ARENA = 0x60000000
    TLS = 0x70000000
    SCRATCH = 0x71000000

    def __init__(self, pe, dcb, mode=0, omni=True):
        super().__init__(pe)
        self.dcb = dcb
        self.emu.mem_map(self.HEAP + 0x10000, 0xF0000)
        self.emu.mem_map(self.DCB, (len(dcb.data) + 0xFFF) & ~0xFFF)
        self.emu.mem_write(self.DCB, bytes(dcb.relocate(self.DCB)))
        self.emu.mem_map(self.ARENA, 0x10000)
        self.emu.mem_map(self.TLS, 0x10000)
        self.emu.mem_map(self.SCRATCH, 0x100000)
        self.emu.reg_write(UC_X86_REG_GS_BASE, self.TLS)
        self.qword(self.TLS + 0x58, self.TLS + 0x1000)
        self.qword(self.TLS + 0x1000, self.TLS + 0x2000)
        self.qword(self.TLS + 0x2010, self.TLS + 0x3000)
        self.qword(self.TLS + 0x3000, self.TLS + 0x4000)
        self.qword(self.TLS + 0x4000, self.SCRATCH)
        self.dword(self.TLS + 0x4008, 0x100000)
        self.dword(pe.base + 0x65DEB90, 0)
        for index, function in {0x61: 0x9266B0, 0x72: 0x926BD0, 0x73: 0x926BF0,
                                0x80: 0x927120, 0x14: 0x924790}.items():
            self.qword(pe.base + 0x5B244D0 + index * 8, pe.base + function)
        self.word(pe.base + 0x24C4264, 0xFFFF)
        self.word(pe.base + 0x24C4260, 0)
        self.event = self.HEAP + 0x10000
        self.qword(self.event, self.creature)
        self.word(self.event + 0x10, 0x42)
        self.qword(self.event + 0x30, 1)
        self.dword(self.event + 0x40, 0x10000)
        self.qword(self.event + 0x60, 0x11CBBEB9CE82EB8)
        self.qword(self.creature + 8, self.player)
        self.dword(self.player + 0x1E8, 1 << 25)
        self.word(self.player + 0x1DC, 0x1234)
        self.word(self.player + 0x1DE, 7)
        self.qword(self.creature + 0x6500, self.HEAP + 0x12000)
        # Original goPlayer vtable (RTTI goPlayer, primary vtable). Dispatches
        # through the PE's real methods, including native nullable accessors.
        self.qword(self.HEAP + 0x12000, pe.base + 0x1DD0BD8)
        self.qword(self.creature + 0x2978, self.HEAP + 0x14000)
        self.emu.mem_write(self.event + 0x5C, b"\1")
        self.dword(self.event + 0x44, 0x407)
        combat = self.HEAP + 0x1A000
        self.qword(pe.base + 0x25744C0, combat)
        self.qword(combat, pe.base + 0x25744C0)
        self.qword(combat + 0x18, self.creature)
        self.holder = self.HEAP + 0x20000
        self.root = self.HEAP + 0x23000
        self.qword(self.creature + 0x6510, self.holder)
        self.qword(self.holder, self.root)
        self.qword(self.holder + 0x60, self.HEAP + 0x21000)
        self.qword(self.root + 0x10C8, self.DCB + dcb.ROOT)
        self.qword(self.event + 0x38, self.HEAP + 0x22000)
        self.qword(pe.base + 0x5B45238, self.HEAP + 0x24000)
        self.qword(self.HEAP + 0x24008, self.HEAP + 0x25000)
        self.qword(pe.base + 0x5FD1A20, self.HEAP + 0x28000)
        self.dword(self.holder + 0x50, 1)
        self.qword(self.holder + 0x58, self.creature)
        self.qword(self.holder + 0x80, self.holder + 0x80)  # side-cache owner, +68 is null
        self.qword(self.root + 8, self.layer)
        self.dword(self.root + 0x48, 1)
        self.qword(self.root + 0x10F0, self.root + 0x10F0)  # empty intrusive list
        self.equip(0x5D8)
        self.apply_plan(mode, omni)
        self.current_move(0)

    def equip(self, shield, weapon_flags=2):
        inventory = self.HEAP + 0x14000
        for index, (item_id, flags) in enumerate(((shield, 2), (0x30A, weapon_flags))):
            item = self.HEAP + 0x18000 + index * 0x100
            self.qword(inventory + index * 0x60 + 0x50, item)
            self.dword(item + 0x24, item_id)
            self.dword(item + 0x2C, flags == 2)
            self.dword(item + 0x30, 1)  # native non-virtual inventory path

    def current_move(self, index, elapsed=0.0, duration=24.0):
        self.qword(self.layer + 0x128, self.DCB + self.dcb.moves[index])
        phase = elapsed / duration
        self.emu.mem_write(self.layer + 0x8C, struct.pack("<ff", phase, phase))
        self.emu.mem_write(self.layer + 0x98, struct.pack("<f", duration))

    def rollback(self):
        for address, before, after in reversed(self.edits):
            assert self.emu.mem_read(address, len(after)) == after
            self.emu.mem_write(address, before)

    def held_block_actions(self, start_move=2421):
        # The guard loop inherits its live tActionBlock objects from the raise
        # move. Model those runtime pointers using the original DCB actions.
        def blocks(action):
            kind = self.emu.mem_read(action, 1)[0]
            if kind == 1:
                children, count = struct.unpack("<QI", self.emu.mem_read(action + 8, 12))
                pointers = struct.unpack(f"<{count}Q", self.emu.mem_read(children, count * 8))
                return [b for child in pointers for b in blocks(child)]
            return [action] if kind == 0x21 else []
        header = self.DCB + self.dcb.moves[start_move] + 0x20
        children, count = struct.unpack("<QI", self.emu.mem_read(header, 12))
        pointers = struct.unpack(f"<{count}Q", self.emu.mem_read(children, count * 8))
        actions = [b for a in pointers for b in blocks(a)]
        assert 0 < len(actions) <= 16
        for index, action in enumerate(actions):
            self.qword(self.layer + index * 8, action)
        self.dword(self.layer + 0x80, len(actions))

    def apply_plan(self, mode, omni):
        directory = Path(__file__).resolve().parents[2] / "build" / "tests"
        fixture_path = directory / "hero-relocated.bin"
        fixture_path.write_bytes(self.dcb.relocate(self.DCB))
        plan_path = directory / "patch-plan.bin"
        subprocess.run([str(directory / "patch_engine_tests.exe"), str(fixture_path), str(plan_path),
                        str(mode), str(int(omni))], check=True, capture_output=True, text=True)
        data = plan_path.read_bytes()
        length, = struct.unpack_from("<I", data)
        self.emu.mem_write(self.ARENA, data[4:4 + length])
        offset = 4 + length
        count, = struct.unpack_from("<I", data, offset)
        offset += 4
        self.edits = []
        for _ in range(count):
            address, size = struct.unpack_from("<QI", data, offset)
            offset += 12
            before, after = data[offset:offset + size], data[offset + size:offset + 2 * size]
            offset += 2 * size
            assert self.emu.mem_read(address, size) == before
            self.emu.mem_write(address, after)
            self.edits.append((address, before, after))
        assert offset == len(data)

    def predicate(self, branch):
        expression, = struct.unpack("<Q", self.emu.mem_read(branch + 8, 8))
        return self.call(0xBFE100, self.creature, branch, self.event, expression) & 0xFF

    def global_copies(self):
        header = self.DCB + self.dcb.ROOT + 0x200
        globals_, = struct.unpack("<Q", self.emu.mem_read(header, 8))
        group, = struct.unpack("<Q", self.emu.mem_read(globals_ + 626 * 8, 8))
        children_header, = struct.unpack("<Q", self.emu.mem_read(group + 0x20, 8))
        children, count = struct.unpack("<QI", self.emu.mem_read(children_header, 12))
        return struct.unpack(f"<{count}Q", self.emu.mem_read(children, count * 8))[1:]

    def select(self):
        branch = self.call(0xB38690, self.creature, self.event, 2, 0)
        if not branch:
            return None
        target, = struct.unpack("<Q", self.emu.mem_read(branch, 8))
        return self.dcb.moves.index(target - self.DCB)

    def hit(self, flags=1, tags=0x10000, side=0x11CBBEB9CE82EB8, red=False):
        hit = self.HEAP + 0x30000
        result = self.HEAP + 0x32000
        params = self.HEAP + 0x34000
        self.emu.mem_write(hit, bytes(0x200))
        self.emu.mem_write(result, bytes(0x40))
        self.qword(hit + 0xC8, self.creature)
        self.qword(hit + 0x80, flags)
        self.qword(hit + 0x110, tags)
        self.dword(hit + 0x78, 4 if red else 0)
        self.qword(hit + 0x118, params)
        self.qword(hit + 0x100, self.HEAP + 0x35000)
        self.emu.mem_write(hit + 0x108, b"\x0f\xff\xff\xff")
        self.qword(self.HEAP + 0x35008, self.HEAP + 0x36000)
        self.qword(self.HEAP + 0x36030, side)
        self.call(0xD19B00, hit, result)
        return bool(self.emu.mem_read(result + 0x1C, 1)[0])
