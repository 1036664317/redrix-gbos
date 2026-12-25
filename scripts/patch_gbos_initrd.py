#!/usr/bin/env python3
"""
Patch Googlebook OS (lapis) vendor_boot_a + init_boot_a into a redrix-ready gbos_initrd.img:
  1. Keeps early x86 microcode cpio prefix from vendor_ramdisk[0]
  2. Unpacks platform LZ4 ramdisk from vendor_ramdisk[0]
  3. Patches first_stage_ramdisk/fstab.android-desktop:
       - Strips avb=* verification flags (not passed by stock depthcharge kexec)
       - Strips hardware-bound fileencryption/keydirectory/fsverity on /data
  4. Repacks platform ramdisk with cpio + lz4 -l (legacy format)
  5. Skips recovery ramdisk (type=2), keeps dlkm (type=3) + init_boot_a, with 4-byte alignment

Usage:
  python3 scripts/patch_gbos_initrd.py \
    --vendor-boot out/lapis_parts/vendor_boot_a.img \
    --init-boot out/lapis_parts/init_boot_a.img \
    --out out/gbos_boot/gbos_initrd.img
"""

import argparse
import os
import re
import shutil
import struct
import subprocess
import tempfile


def align_up(val: int, align: int) -> int:
    return (val + align - 1) & ~(align - 1)


def pad4(data: bytes) -> bytes:
    rem = len(data) % 4
    return data if rem == 0 else data + b"\x00" * (4 - rem)


def extract_init_boot_ramdisk(path: str) -> bytes:
    data = open(path, "rb").read()
    assert data[:8] == b"ANDROID!", f"{path} is not ANDROID! image"
    kernel_sz, ramdisk_sz, _osv, hdr_sz = struct.unpack_from("<4I", data, 8)
    off = align_up(hdr_sz, 4096) + align_up(kernel_sz, 4096)
    return data[off : off + ramdisk_sz]


def patch_fstab_text(text: str) -> str:
    out_lines = []
    for line in text.splitlines():
        if not line.strip() or line.strip().startswith("#"):
            out_lines.append(line)
            continue

        # Strip avb=... flags
        line = re.sub(r",avb(=[^,\s]+)?", "", line)
        line = re.sub(r"\bavb(=[^,\s]+)?,?", "", line)

        # Simplify /data flags to avoid hardware-bound keystore/encryption bootloops
        if "/dev/block/by-name/userdata" in line and "/data" in line:
            line = (
                "/dev/block/by-name/userdata /data ext4 "
                "rw,nodev,noatime,nosuid "
                "wait,check,quota,formattable,latemount,reservedsize=128M"
            )

        out_lines.append(line)
    return "\n".join(out_lines) + "\n"


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--vendor-boot", required=True)
    ap.add_argument("--init-boot", required=True)
    ap.add_argument("--out", required=True)
    args = ap.parse_args()

    vdata = open(args.vendor_boot, "rb").read()
    assert vdata[:8] == b"VNDRBOOT", "Not a VNDRBOOT image"
    ver, page, _kaddr, _raddr, vram_sz = struct.unpack_from("<5I", vdata, 8)
    hdr_sz, dtb_sz = struct.unpack_from("<2I", vdata, 2096)
    tbl_sz, tbl_cnt, tbl_ent, _bc_sz = struct.unpack_from("<4I", vdata, 2112)

    base = align_up(hdr_sz, page)
    vram = vdata[base : base + vram_sz]
    tbl_off = base + align_up(vram_sz, page) + align_up(dtb_sz, page)

    plat_raw = None
    dlkm_raw = None
    for i in range(tbl_cnt):
        off = tbl_off + i * tbl_ent
        r_sz, r_off, r_type = struct.unpack_from("<3I", vdata, off)
        r_name = vdata[off + 12 : off + 44].split(b"\x00", 1)[0].decode("utf-8", errors="replace")
        if r_type == 1:
            plat_raw = vram[r_off : r_off + r_sz]
        elif r_type == 3 or r_name == "dlkm":
            dlkm_raw = vram[r_off : r_off + r_sz]
        else:
            print(f"[INFO] Skipping ramdisk [{i}] name={r_name!r} type={r_type} size={r_sz}")

    assert plat_raw is not None, "Platform ramdisk (type=1) not found"

    lz4_idx = plat_raw.find(b"\x02\x21\x4c\x18")
    assert lz4_idx >= 0, "LZ4 legacy magic not found inside platform ramdisk"
    microcode_prefix = plat_raw[:lz4_idx]
    plat_lz4 = plat_raw[lz4_idx:]
    print(f"[INFO] Early microcode prefix: {len(microcode_prefix)} bytes")
    print(f"[INFO] Platform LZ4 chunk    : {len(plat_lz4)} bytes")

    tmpdir = tempfile.mkdtemp(prefix="gbos_patch_")
    try:
        lz4_in = os.path.join(tmpdir, "plat.lz4")
        root_dir = os.path.join(tmpdir, "root")
        os.makedirs(root_dir)
        open(lz4_in, "wb").write(plat_lz4)

        p1 = subprocess.Popen(["lz4", "-dc", lz4_in], stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
        p2 = subprocess.Popen(
            ["cpio", "-idmu", "--no-absolute-filenames"],
            stdin=p1.stdout,
            cwd=root_dir,
            stderr=subprocess.DEVNULL,
        )
        p1.stdout.close()
        p2.wait()
        p1.wait()

        fstab_path = os.path.join(root_dir, "first_stage_ramdisk", "fstab.android-desktop")
        assert os.path.isfile(fstab_path), f"Missing {fstab_path}"
        orig = open(fstab_path, "r", encoding="utf-8").read()
        patched = patch_fstab_text(orig)
        open(fstab_path, "w", encoding="utf-8", newline="\n").write(patched)

        print("=== PATCHED fstab.android-desktop ===")
        print(patched.strip())
        print("=====================================")

        # Repack platform ramdisk as cpio newc + lz4 legacy (-l)
        cpio_proc = subprocess.Popen(
            ["sh", "-c", "find . -print0 | cpio --null -ov --format=newc 2>/dev/null | lz4 -l -9 -c"],
            cwd=root_dir,
            stdout=subprocess.PIPE,
        )
        patched_plat_lz4, _ = cpio_proc.communicate()
        assert cpio_proc.returncode == 0 and patched_plat_lz4[:4] == b"\x02\x21\x4c\x18", "LZ4 repack failed"
        print(f"[INFO] Repacked platform LZ4 : {len(patched_plat_lz4)} bytes")
    finally:
        shutil.rmtree(tmpdir, ignore_errors=True)

    init_boot_lz4 = extract_init_boot_ramdisk(args.init_boot)
    print(f"[INFO] init_boot LZ4         : {len(init_boot_lz4)} bytes")

    os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
    with open(args.out, "wb") as f:
        f.write(pad4(microcode_prefix))
        f.write(pad4(patched_plat_lz4))
        if dlkm_raw:
            print(f"[INFO] dlkm LZ4              : {len(dlkm_raw)} bytes")
            f.write(pad4(dlkm_raw))
        f.write(init_boot_lz4)

    print(f"[OK] Patched initrd written  : {args.out} ({os.path.getsize(args.out)} bytes)")


if __name__ == "__main__":
    main()

