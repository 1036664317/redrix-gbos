#!/usr/bin/env python3
"""Inspect vendor_boot v4 vendor_ramdisk_table entries and compression magic."""
import struct
import sys

path = sys.argv[1] if len(sys.argv) > 1 else "out/lapis_parts/vendor_boot_a.img"
data = open(path, "rb").read()
ver, page, kaddr, raddr, vram_sz = struct.unpack_from("<5I", data, 8)
hdr_sz, dtb_sz = struct.unpack_from("<2I", data, 2096)
tbl_sz, tbl_cnt, tbl_ent, bc_sz = struct.unpack_from("<4I", data, 2112)
align = lambda x: (x + page - 1) & ~(page - 1)
ramdisk_base = align(hdr_sz)
tbl_off = ramdisk_base + align(vram_sz) + align(dtb_sz)

print(f"vendor_boot v{ver}, page={page}, vram_sz={vram_sz}, table_entries={tbl_cnt} (entry_sz={tbl_ent})")
for i in range(tbl_cnt):
    off = tbl_off + i * tbl_ent
    r_sz, r_off, r_type = struct.unpack_from("<3I", data, off)
    r_name = data[off + 12 : off + 44].split(b"\x00", 1)[0].decode("utf-8", errors="replace")
    magic = data[ramdisk_base + r_off : ramdisk_base + r_off + 8]
    print(f"  [{i}] name={r_name!r:<20} type={r_type} off={r_off:<10} size={r_sz:<10} magic={magic!r}")

