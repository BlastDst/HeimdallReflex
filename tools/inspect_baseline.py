"""Print the actual offline baseline; never opens or starts a game process."""
import argparse
import struct
from gowr_assets import PeImage, HeroDcb


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--exe", required=True)
    parser.add_argument("--dcb", required=True)
    parser.add_argument("--disassemble", type=lambda x: int(x, 0), nargs=2)
    args = parser.parse_args()
    pe = PeImage(args.exe)
    dcb = HeroDcb(args.dcb)
    print(f"PE: base={pe.base:#x} image={pe.size:#x} timestamp={pe.timestamp:#x}")
    print(f"DCB: bytes={len(dcb.data)} moves={len(dcb.moves)} global={len(dcb.pointers(dcb.ROOT + 0x200))}")
    for rva in (0xC7C4C4, 0xD19B00, 0xD17F40, 0xC82D80, 0xB38690, 0xBFE100, 0xCAC160, 0xB3EC30):
        print(f"anchor {rva:#x}: {pe.raw(rva, 16).hex(' ')}")
    for i in (1008, 1042, 2422, 2423, 2431, 2433, 2449, 2456, 2461):
        move = dcb.moves[i]
        print(f"move {i}: {move:#x} name={dcb.u64(move + 0x68):#x}")
    if args.disassemble:
        from iced_x86 import Decoder, Formatter, FormatterSyntax
        begin, end = args.disassemble
        formatter = Formatter(FormatterSyntax.NASM)
        for instruction in Decoder(64, pe.raw(begin, end - begin), ip=pe.base + begin):
            print(f"{instruction.ip - pe.base:08x} {formatter.format(instruction)}")


if __name__ == "__main__":
    main()
