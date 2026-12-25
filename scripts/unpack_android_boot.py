#!/usr/bin/env python3
"""
Unpack Android Boot Image (v3/v4): boot.img, init_boot.img, vendor_boot.img
Extracts Googlebook OS kernel (gbos_kernel), bootconfig (gbos_bootconfig.txt),
and merges ramdisks (gbos_initrd.img) for kexec loading from the redrix trampoline.
"""

import argparse
import os
import struct
import sys


def align_up(val: int, page_size: int) -> int:
    return (val + page_size - 1) & ~(page_size - 1)


def parse_boot_img(path: str):
    with open(path, "rb") as f:
        data = f.read()

    if data[:8] != b"ANDROID!":
        raise ValueError(f"{path} is not a valid ANDROID! boot image")

    kernel_size, ramdisk_size, os_version, header_size = struct.unpack_from("<4I", data, 8)
    header_version = struct.unpack_from("<I", data, 40)[0]
    cmdline = data[44 : 44 + 1536].split(b"\x00", 1)[0].decode("utf-8", errors="replace")

    if header_version not in (3, 4):
        raise ValueError(f"{path} header_version={header_version} (only v3/v4 supported)")

    page_size = 4096
    kernel_off = align_up(header_size, page_size)
    ramdisk_off = kernel_off + align_up(kernel_size, page_size)

    return {
        "version": header_version,
        "kernel": data[kernel_off : kernel_off + kernel_size],
        "ramdisk": data[ramdisk_off : ramdisk_off + ramdisk_size],
        "cmdline": cmdline,
    }


def parse_vendor_boot_img(path: str):
    with open(path, "rb") as f:
        data = f.read()

    if data[:8] != b"VNDRBOOT":
        raise ValueError(f"{path} is not a valid VNDRBOOT image")

    header_version, page_size, kernel_addr, ramdisk_addr, vendor_ramdisk_size = struct.unpack_from(
        "<5I", data, 8
    )
    cmdline = data[28 : 28 + 2048].split(b"\x00", 1)[0].decode("utf-8", errors="replace")
    # 2076: tags_addr (4B), 2080: name[16] (16B), 2096: header_size (4B), 2100: dtb_size (4B), 2104: dtb_addr (8B)
    header_size, dtb_size = struct.unpack_from("<2I", data, 2096)

    if header_version not in (3, 4):
        raise ValueError(f"{path} header_version={header_version} (only v3/v4 supported)")

    ramdisk_off = align_up(header_size, page_size)
    vendor_ramdisk = data[ramdisk_off : ramdisk_off + vendor_ramdisk_size]

    ramdisk_chunks = []
    bootconfig = ""
    if header_version >= 4:
        tbl_size, tbl_cnt, tbl_ent_sz, bc_size = struct.unpack_from("<4I", data, 2112)
        tbl_off = ramdisk_off + align_up(vendor_ramdisk_size, page_size) + align_up(dtb_size, page_size)
        if tbl_cnt > 0:
            for i in range(tbl_cnt):
                ent_off = tbl_off + i * tbl_ent_sz
                r_sz, r_off, r_type = struct.unpack_from("<3I", data, ent_off)
                r_name = data[ent_off + 12 : ent_off + 44].split(b"\x00", 1)[0].decode("utf-8", errors="replace")
                # Skip recovery ramdisk (type=2) for normal boot; keep platform (1), dlkm (3), etc.
                if r_type == 2 or r_name == "recovery":
                    print(f"[vendor_boot] skipping recovery ramdisk [{i}] name={r_name!r} size={r_sz}")
                    continue
                chunk = vendor_ramdisk[r_off : r_off + r_sz]
                print(
                    f"[vendor_boot] keeping ramdisk [{i}] name={r_name!r} type={r_type} "
                    f"size={r_sz} magic={chunk[:8]!r}"
                )
                ramdisk_chunks.append(chunk)
        else:
            ramdisk_chunks.append(vendor_ramdisk)

        bc_off = tbl_off + align_up(tbl_size, page_size)
        if bc_size > 0:
            bootconfig = data[bc_off : bc_off + bc_size].decode("utf-8", errors="replace")
    else:
        ramdisk_chunks.append(vendor_ramdisk)

    return {
        "version": header_version,
        "page_size": page_size,
        "header_size": header_size,
        "ramdisk_chunks": ramdisk_chunks,
        "cmdline": cmdline,
        "bootconfig": bootconfig,
    }


def main():
    parser = argparse.ArgumentParser(description="Unpack Googlebook OS Android boot/init_boot/vendor_boot")
    parser.add_argument("--boot", required=True, help="Path to boot_a.img")
    parser.add_argument("--init-boot", help="Path to init_boot_a.img")
    parser.add_argument("--vendor-boot", help="Path to vendor_boot_a.img")
    parser.add_argument("--out-dir", required=True, help="Output directory")
    args = parser.parse_args()

    os.makedirs(args.out_dir, exist_ok=True)

    boot = parse_boot_img(args.boot)
    print(f"[boot] v{boot['version']} | kernel={len(boot['kernel'])} bytes | ramdisk={len(boot['ramdisk'])} bytes")

    if not boot["kernel"]:
        print("[ERROR] Kernel size is 0 in boot image", file=sys.stderr)
        sys.exit(1)

    kernel_path = os.path.join(args.out_dir, "gbos_kernel")
    with open(kernel_path, "wb") as f:
        f.write(boot["kernel"])

    ramdisks = []
    cmdlines = []
    bootconfig_text = ""

    if args.vendor_boot:
        vboot = parse_vendor_boot_img(args.vendor_boot)
        print(
            f"[vendor_boot] v{vboot['version']} | page={vboot['page_size']} | hdr={vboot['header_size']} | "
            f"kept_chunks={len(vboot['ramdisk_chunks'])}"
        )
        if vboot["cmdline"]:
            cmdlines.append(vboot["cmdline"])
        for chunk in vboot["ramdisk_chunks"]:
            if chunk:
                ramdisks.append(chunk)
        if vboot["bootconfig"]:
            bootconfig_text = vboot["bootconfig"]
            bc_path = os.path.join(args.out_dir, "gbos_bootconfig.txt")
            with open(bc_path, "w", encoding="utf-8", newline="\n") as f:
                f.write(bootconfig_text)
            print(f"[vendor_boot] bootconfig ({len(bootconfig_text)} bytes) -> {bc_path}")
            print("--- BOOTCONFIG START ---")
            print(bootconfig_text.strip())
            print("--- BOOTCONFIG END ---")

    if args.init_boot:
        iboot = parse_boot_img(args.init_boot)
        print(
            f"[init_boot] v{iboot['version']} | ramdisk={len(iboot['ramdisk'])} bytes | "
            f"magic={iboot['ramdisk'][:8]!r}"
        )
        if iboot["ramdisk"]:
            ramdisks.append(iboot["ramdisk"])
    elif boot["ramdisk"]:
        ramdisks.append(boot["ramdisk"])

    if boot["cmdline"]:
        cmdlines.append(boot["cmdline"])

    initrd_path = os.path.join(args.out_dir, "gbos_initrd.img")
    with open(initrd_path, "wb") as f:
        for idx, chunk in enumerate(ramdisks):
            f.write(chunk)
            # Linux initramfs unpacker requires 4-byte alignment between concatenated cpio archives
            if idx < len(ramdisks) - 1:
                pad = (4 - (len(chunk) % 4)) % 4
                if pad:
                    f.write(b"\x00" * pad)

    cmdline_path = os.path.join(args.out_dir, "gbos_cmdline.txt")
    merged_cmdline = " ".join(c.strip() for c in cmdlines if c.strip())
    if "androidboot.slot_suffix=" not in merged_cmdline:
        merged_cmdline += " androidboot.slot_suffix=_a"
    if "console=" not in merged_cmdline:
        merged_cmdline += " console=tty0"

    with open(cmdline_path, "w", encoding="utf-8", newline="\n") as f:
        f.write(merged_cmdline.strip() + "\n")

    print("")
    print(f"[OK] Kernel       : {kernel_path} ({os.path.getsize(kernel_path)} bytes)")
    print(f"[OK] Merged initrd: {initrd_path} ({os.path.getsize(initrd_path)} bytes)")
    print(f"[OK] Cmdline file : {cmdline_path}")


if __name__ == "__main__":
    main()
