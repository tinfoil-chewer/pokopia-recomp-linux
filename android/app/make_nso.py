#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Wrap the assembled, non-game IPC fixture in an NSO0 with MOD0/dynamic symbols and LZ4 segments."""
import hashlib
from pathlib import Path
import struct
import sys

from elftools.elf.elffile import ELFFile
import lz4.block


def main():
    source, output = map(Path, sys.argv[1:])
    with source.open("rb") as stream:
        elf = ELFFile(stream)
        symbols = {symbol.name: symbol for symbol in elf.get_section_by_name(".symtab").iter_symbols()}
        text = bytearray(elf.get_section_by_name(".text").data())
        data = elf.get_section_by_name(".data")
        data_addr, data_bytes = data["sh_addr"], data.data()
    if symbols["_start"]["st_value"] != 0 or data_addr != 0x20000:
        raise ValueError("unexpected synthetic fixture layout")
    ro_addr = 0x10000
    ro = bytearray(0x400)
    bss_start = symbols["synthetic_bss_start"]["st_value"]
    bss_end = symbols["synthetic_bss_end"]["st_value"]
    struct.pack_into("<I", text, 4, ro_addr)
    struct.pack_into("<4siiiiii", ro, 0, b"MOD0", 0x40, bss_start - ro_addr,
                     bss_end - ro_addr, -ro_addr, 0, 0)
    names = bytearray(b"\0")
    exports = ("_start", "test_main", "bridge_slot", "lifecycle_spin", "error_context_proof")
    for index, name in enumerate(exports, 1):
        symbol = symbols[name]
        typ = 1 if name == "bridge_slot" else 2
        struct.pack_into("<IBBHQQ", ro, 0x100 + index * 24, len(names), 0x10 | typ, 0,
                         3 if typ == 1 else 1, symbol["st_value"], symbol["st_size"])
        names.extend(name.encode("ascii") + b"\0")
    ro[0x200:0x200 + len(names)] = names
    chains = tuple(range(2, len(exports) + 1)) + (0,)
    struct.pack_into(f"<{4 + len(chains)}I", ro, 0x300, 1, len(exports) + 1, 1, 0, *chains)
    for index, (tag, value) in enumerate(((6, ro_addr + 0x100), (11, 24), (5, ro_addr + 0x200),
                                         (10, len(names)), (4, ro_addr + 0x300), (0, 0))):
        struct.pack_into("<qQ", ro, 0x40 + index * 16, tag, value)
    segments = ((0, bytes(text)), (ro_addr, bytes(ro)), (data_addr, data_bytes))
    header = bytearray(0x100)
    header[:4] = b"NSO0"
    struct.pack_into("<I", header, 12, 0x3f)
    struct.pack_into("<I", header, 0x3c, bss_end - (data_addr + len(data_bytes)))
    header[0x40:0x60] = hashlib.sha256(b"".join(raw for _, raw in segments)).digest()
    payload = bytearray()
    for index, (address, raw) in enumerate(segments):
        compressed = lz4.block.compress(raw, store_size=False)
        struct.pack_into("<III", header, 0x10 + index * 16, 0x100 + len(payload), address, len(raw))
        struct.pack_into("<I", header, 0x60 + index * 4, len(compressed))
        header[0xa0 + index * 32:0xc0 + index * 32] = hashlib.sha256(raw).digest()
        payload.extend(compressed)
    output.write_bytes(header + payload)


if __name__ == "__main__":
    main()
