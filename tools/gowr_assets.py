"""Read-only readers for the user-supplied GoWR-6685700 PE and hero DCB."""
from pathlib import Path
import struct


class PeImage:
    def __init__(self, path):
        self.data = Path(path).read_bytes()
        assert self.data[:2] == b"MZ", "Expected a PE file"
        pe = struct.unpack_from("<I", self.data, 0x3C)[0]
        assert self.data[pe:pe + 4] == b"PE\0\0", "Invalid PE signature"
        machine, count, self.timestamp = struct.unpack_from("<HHI", self.data, pe + 4)
        assert machine == 0x8664, "Expected x64"
        optional = pe + 24
        assert struct.unpack_from("<H", self.data, optional)[0] == 0x20B
        self.base = struct.unpack_from("<Q", self.data, optional + 24)[0]
        self.size, self.headers = struct.unpack_from("<II", self.data, optional + 56)
        table = optional + struct.unpack_from("<H", self.data, pe + 20)[0]
        self.sections = []
        for i in range(count):
            entry = table + i * 40
            name = self.data[entry:entry + 8].rstrip(b"\0").decode("ascii")
            virtual_size, rva, raw_size, raw = struct.unpack_from("<IIII", self.data, entry + 8)
            self.sections.append((name, rva, virtual_size, raw, raw_size))

    def raw(self, rva, size):
        for _, start, _, raw, raw_size in self.sections:
            if start <= rva and rva + size <= start + raw_size:
                return self.data[raw + rva - start:raw + rva - start + size]
        raise ValueError(f"No on-disk bytes at RVA {rva:#x} + {size:#x}")

    def map_into(self, emulator):
        emulator.mem_map(self.base, (self.size + 0xFFF) & ~0xFFF)
        emulator.mem_write(self.base, self.data[:self.headers])
        for _, rva, _, raw, raw_size in self.sections:
            if raw_size:
                emulator.mem_write(self.base + rva, self.data[raw:raw + raw_size])


class HeroDcb:
    RELOCATION_ORIGIN = 0x4C0
    ROOT = 0x570

    def __init__(self, path):
        from lz4.frame import decompress
        self.data = decompress(Path(path).read_bytes())

    def u32(self, offset):
        return struct.unpack_from("<I", self.data, offset)[0]

    def u64(self, offset):
        return struct.unpack_from("<Q", self.data, offset)[0]

    def pointer(self, offset):
        relative = struct.unpack_from("<q", self.data, offset)[0]
        return offset + relative if relative else 0

    def pointers(self, offset):
        start = self.pointer(offset)
        return [self.pointer(start + i * 8) for i in range(self.u32(offset + 8))]

    @property
    def moves(self):
        return self.pointers(self.ROOT + 0x1F0)

    def relocate(self, base):
        result = bytearray(self.data)
        count = self.u32(0xB304F4)
        for offset in struct.unpack_from(f"<{count}I", self.data, 0xB304F8):
            offset += self.RELOCATION_ORIGIN
            target = self.pointer(offset)
            struct.pack_into("<Q", result, offset, base + target if target else 0)
        return result
