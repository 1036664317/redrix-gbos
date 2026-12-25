#!/usr/bin/env python3
"""
Pure-userspace GPT partition table inspector and extractor (no loop, no mount, no root).
Designed for unprivileged LXC to inspect and extract partitions from Googlebook OS
raw recovery images (e.g. android-desktop_signed_recovery_image.bin).

Usage:
  List partitions:
    python3 scripts/extract_gpt_partitions.py --image recovery.bin --list
  Extract specific partitions:
    python3 scripts/extract_gpt_partitions.py --image recovery.bin --out-dir out/lapis_parts \
      --extract boot_a init_boot_a vendor_boot_a vbmeta_a super
"""

import argparse
import os
import struct
import sys
import uuid


def read_gpt(path: str, sector_size: int = 512):
    with open(path, "rb") as f:
        f.seek(sector_size)
        hdr = f.read(92)
        if hdr[:8] != b"EFI PART":
            raise ValueError(f"{path} does not have a valid GPT header at LBA 1")

        (
            _sig,
            _rev,
            _hdr_size,
            _hdr_crc,
            _res,
            _cur_lba,
            _bak_lba,
            _first_lba,
            _last_lba,
            _disk_guid,
            part_entry_lba,
            num_entries,
            entry_size,
            _part_crc,
        ) = struct.unpack("<8sIIIIQQQQ16sQIII", hdr)

        f.seek(part_entry_lba * sector_size)
        raw_entries = f.read(num_entries * entry_size)

    parts = []
    for i in range(num_entries):
        ent = raw_entries[i * entry_size : (i + 1) * entry_size]
        type_guid_bytes, part_guid_bytes, first_lba, last_lba, attrs = struct.unpack_from("<16s16sQQQ", ent, 0)
        if type_guid_bytes == b"\x00" * 16:
            continue
        name = ent[56:128].decode("utf-16le", errors="ignore").rstrip("\x00")
        size_bytes = (last_lba - first_lba + 1) * sector_size
        parts.append(
            {
                "index": i + 1,
                "name": name,
                "first_lba": first_lba,
                "last_lba": last_lba,
                "size_bytes": size_bytes,
                "type_guid": str(uuid.UUID(bytes_le=type_guid_bytes)),
                "part_guid": str(uuid.UUID(bytes_le=part_guid_bytes)),
            }
        )
    return parts


def extract_partition(image_path: str, part: dict, out_path: str, sector_size: int = 512):
    offset = part["first_lba"] * sector_size
    remaining = part["size_bytes"]
    chunk_size = 8 * 1024 * 1024

    print(f"[EXTRACT] {part['name']} ({remaining / (1024 * 1024):.1f} MiB) -> {out_path}")
    with open(image_path, "rb") as src, open(out_path, "wb") as dst:
        src.seek(offset)
        while remaining > 0:
            buf = src.read(min(chunk_size, remaining))
            if not buf:
                break
            dst.write(buf)
            remaining -= len(buf)


def main():
    parser = argparse.ArgumentParser(description="Userspace GPT partition inspector/extractor (no loop/mount)")
    parser.add_argument("--image", required=True, help="Path to raw disk/recovery image (.bin/.img)")
    parser.add_argument("--list", action="store_true", help="List all GPT partitions")
    parser.add_argument("--extract", nargs="+", help="Partition names to extract")
    parser.add_argument("--out-dir", default="out/extracted_parts", help="Output directory for extracted partitions")
    args = parser.parse_args()

    parts = read_gpt(args.image)

    if args.list or not args.extract:
        print(f"{'Idx':>3}  {'StartLBA':>12}  {'Size(MiB)':>10}  {'Name':<24}  {'TypeGUID'}")
        print("-" * 92)
        for p in parts:
            print(
                f"{p['index']:>3}  {p['first_lba']:>12}  {p['size_bytes'] / (1024 * 1024):>10.2f}  "
                f"{p['name']:<24}  {p['type_guid']}"
            )
        if not args.extract:
            return

    os.makedirs(args.out_dir, exist_ok=True)
    by_name = {p["name"]: p for p in parts}
    for name in args.extract:
        if name not in by_name:
            print(f"[WARN] Partition not found: {name}", file=sys.stderr)
            continue
        out_path = os.path.join(args.out_dir, f"{name}.img")
        extract_partition(args.image, by_name[name], out_path)

    print("[DONE] Extraction complete.")


if __name__ == "__main__":
    main()

