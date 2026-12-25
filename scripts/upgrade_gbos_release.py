#!/usr/bin/env python3
"""
upgrade_gbos_release.py — One-command Scenario-3 Googlebook OS lossless OTA packager
& GitHub Release publisher for HP Elite Dragonfly Chromebook (redrix).

Takes a newly built redrix_churro_gbos.img (from an updated Googlebook OS recovery.bin
+ project-churro + redrix patches), slices all active partitions in pure userspace
(ZERO losetup/mount), diffs against an optional --old-img to skip unchanged partitions,
auto-handles cross-major-version super LP metadata changes (super_lp_hdr + off=:max=),
packs <= 3.0 GiB .gota bundles (auto-splitting > 1.8 GiB into .001/.002 for GitHub's
2 GiB asset limit), and optionally publishes directly to GitHub Releases + updates baseline!

Example:
  python3 scripts/upgrade_gbos_release.py \
      --new-img out/redrix_churro_gbos.img \
      --old-img out/redrix_churro_gbos.prev.img \
      --build-id v20270115-gbos-17200000 \
      --desc "Googlebook OS Jan 2027 update" \
      --include-boot \
      --out-dir out/gbos_ota_release \
      --publish --update-baseline
"""

import argparse
import gzip
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time

SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
ROOT_DIR = os.path.dirname(SCRIPT_DIR)
LPINFO_PY = os.path.join(ROOT_DIR, "project-churro", "lib", "lpinfo.py")
PACK_PY = os.path.join(SCRIPT_DIR, "redrix_ota_pack.py")

STATUS_OFFSET = 9663672320   # 9 GiB - 4 KiB
STAGING_MAX = 3221225472     # 3 GiB
LP_HDR_SIZE = 1048576        # 1 MiB
SPLIT_MB = 1800              # <= 1.8 GiB per GitHub Release asset

ACTIVE_PARTS = [
    "system_a",
    "product_a",
    "system_ext_a",
    "system_dlkm_a",
    "vendor_dlkm_a",
    "vendor_a",
]


def find_gpt_part_sectors(img_path: str, part_name: str):
    out = subprocess.check_output(["sgdisk", "-p", img_path], text=True)
    for line in out.splitlines():
        m = re.match(r"^\s*(\d+)\s+(\d+)\s+(\d+)\s+\S+\s+\S+\s+\S+\s+(.+?)\s*$", line)
        if m and m.group(4).strip() == part_name:
            return int(m.group(2)), int(m.group(3))
    sys.exit(f"[ERROR] GPT partition '{part_name}' not found in {img_path}")


def read_super_lp(img_path: str, super_start_byte: int):
    with tempfile.NamedTemporaryFile(delete=False) as tf:
        tmp = tf.name
        with open(img_path, "rb") as f:
            f.seek(super_start_byte)
            hdr = f.read(LP_HDR_SIZE)
        tf.write(hdr)
    try:
        out = subprocess.check_output([sys.executable, LPINFO_PY, tmp], text=True)
    finally:
        os.remove(tmp)

    parts = {}
    for line in out.splitlines():
        toks = line.strip().split()
        if len(toks) == 3:
            name, off_s, sz_s = toks
            off, sz = int(off_s), int(sz_s)
            if off >= 0 and sz > 0:
                parts[name] = (off, sz)
    return parts, hdr


def sha256_slice(path: str, offset: int, length: int) -> str:
    h = hashlib.sha256()
    rem = length
    with open(path, "rb") as f:
        f.seek(offset)
        while rem > 0:
            chunk = f.read(min(4 * 1024 * 1024, rem))
            if not chunk:
                break
            h.update(chunk)
            rem -= len(chunk)
    return h.hexdigest()


def extract_raw_slice(img_path: str, offset: int, length: int, out_raw: str):
    rem = length
    with open(img_path, "rb") as fin, open(out_raw, "wb") as fout:
        fin.seek(offset)
        while rem > 0:
            chunk = fin.read(min(4 * 1024 * 1024, rem))
            if not chunk:
                break
            fout.write(chunk)
            rem -= len(chunk)
    return os.path.getsize(out_raw)


def extract_and_gzip_slice(img_path: str, offset: int, length: int, out_gz: str):
    rem = length
    with open(img_path, "rb") as fin, gzip.open(out_gz, "wb", compresslevel=6) as fout:
        fin.seek(offset)
        while rem > 0:
            chunk = fin.read(min(4 * 1024 * 1024, rem))
            if not chunk:
                break
            fout.write(chunk)
            rem -= len(chunk)
    return os.path.getsize(out_gz)


def extract_gbos_boot_files(img_path: str, boot_start_byte: int, boot_size: int, work_dir: str):
    """Extract gbos_kernel and gbos_initrd.img from FAT32 GBOS_BOOT (p5) using mtools (no mount!)."""
    boot_img = os.path.join(work_dir, "gbos_boot.fat")
    with open(img_path, "rb") as fin, open(boot_img, "wb") as fout:
        fin.seek(boot_start_byte)
        rem = boot_size
        while rem > 0:
            c = fin.read(min(4 * 1024 * 1024, rem))
            if not c:
                break
            fout.write(c)
            rem -= len(c)

    extracted = {}
    for fname in ("gbos_kernel", "gbos_initrd.img"):
        dst = os.path.join(work_dir, fname)
        rc = subprocess.run(["mcopy", "-i", boot_img, f"::/{fname}", dst],
                            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        if rc.returncode == 0 and os.path.isfile(dst):
            extracted[fname] = dst
    os.remove(boot_img)
    return extracted


def main():
    ap = argparse.ArgumentParser(description="Scenario-3 one-command Googlebook OS OTA packager for redrix")
    ap.add_argument("--new-img", required=True, help="Path to newly built redrix_churro_gbos.img")
    ap.add_argument("--old-img", help="Optional previous redrix_churro_gbos.img to skip unchanged partitions")
    ap.add_argument("--build-id", default=time.strftime("v%Y%m%d.%H%M-gbos"), help="Release tag / Build ID")
    ap.add_argument("--desc", default="Googlebook OS full lossless upgrade", help="Release description")
    ap.add_argument("--parts", help="Comma-separated subset of super partitions (default: all active _a)")
    ap.add_argument("--include-boot", action="store_true", help="Include gbos_kernel & gbos_initrd.img from GBOS_BOOT (p5)")
    ap.add_argument("--include-kpart", help="Optional trampoline.kpart path to include")
    ap.add_argument("--force-lp-hdr", action="store_true", help="Always include 1 MiB super LP metadata header")
    ap.add_argument("--delta", action="store_true", help="Use HDiffPatch binary delta (super_hpatch) when --old-img is provided")
    ap.add_argument("--out-dir", required=True, help="Output directory for .gota packages & manifest.json")
    ap.add_argument("--publish", action="store_true", help="Automatically create GitHub Release via gh CLI")
    ap.add_argument("--update-baseline", action="store_true", help="Upload new vendor_a & system_ext_a to 'baseline' Release")
    args = ap.parse_args()

    os.makedirs(args.out_dir, exist_ok=True)
    new_super_s, _ = find_gpt_part_sectors(args.new_img, "super")
    new_super_off = new_super_s * 512
    new_lp, new_lp_hdr = read_super_lp(args.new_img, new_super_off)

    old_lp, old_lp_hdr, old_super_off = {}, None, 0
    if args.old_img:
        old_super_s, _ = find_gpt_part_sectors(args.old_img, "super")
        old_super_off = old_super_s * 512
        old_lp, old_lp_hdr = read_super_lp(args.old_img, old_super_off)

    lp_changed = args.force_lp_hdr or (old_lp_hdr is not None and new_lp_hdr != old_lp_hdr)
    want_parts = [p.strip() for p in args.parts.split(",")] if args.parts else ACTIVE_PARTS

    # Verify EVERY target partition fits strictly below 9 GiB - 4 KiB (never overlaps staging!)
    for p in want_parts:
        if p not in new_lp:
            sys.exit(f"[ERROR] Partition '{p}' not found in new image super LP table!")
        off, sz = new_lp[p]
        if off < LP_HDR_SIZE or off + sz > STATUS_OFFSET:
            sys.exit(
                f"[ERROR] Partition '{p}' ({off}..{off+sz}) exceeds 9 GiB safe OTA boundary ({STATUS_OFFSET})! "
                "Shrink system_b / adjust LP layout before OTA packing."
            )

    with tempfile.TemporaryDirectory(prefix="gbos_upgrade_") as work:
        changed_parts = []  # (name, gz_or_new_path, est_size, off, sz, old_raw_path_or_None)
        for p in want_parts:
            off, sz = new_lp[p]
            old_raw_p = None
            if args.old_img and p in old_lp and not lp_changed:
                o_off, o_sz = old_lp[p]
                if o_sz == sz and sha256_slice(args.old_img, old_super_off + o_off, o_sz) == sha256_slice(args.new_img, new_super_off + off, sz):
                    print(f"[SKIP] {p} unchanged vs --old-img")
                    continue
                if args.delta and o_off == off:
                    old_raw_p = os.path.join(work, f"{p}.old.img")
                    extract_raw_slice(args.old_img, old_super_off + o_off, o_sz, old_raw_p)
            gz_path = os.path.join(work, f"{p}.img.gz")
            print(f"[SLICE] Extracting & compressing {p} ({sz / 1048576:.1f} MiB raw @ super+{off})...")
            gz_sz = extract_and_gzip_slice(args.new_img, new_super_off + off, sz, gz_path)
            print(f"        -> {gz_sz / 1048576:.1f} MiB gzip")
            changed_parts.append((p, gz_path, gz_sz, off, sz, old_raw_p))
            if p in ("vendor_a", "system_ext_a"):
                shutil.copy2(gz_path, os.path.join(args.out_dir, f"{p}.img.gz"))

        lp_hdr_path = None
        if lp_changed:
            lp_hdr_path = os.path.join(work, "lp_metadata.bin")
            with open(lp_hdr_path, "wb") as f:
                f.write(new_lp_hdr)
            print("[INFO] LP metadata layout changed — will embed super_lp_hdr (1 MiB) + explicit off=:max= bounds!")

        boot_files = {}
        if args.include_boot:
            bs, be = find_gpt_part_sectors(args.new_img, "GBOS_BOOT")
            boot_files = extract_gbos_boot_files(args.new_img, bs * 512, (be - bs + 1) * 512, work)
            print(f"[INFO] Extracted GBOS_BOOT files: {list(boot_files.keys())}")

        # Bin-pack entries into <= 2.85 GiB staging-safe .gota packages
        max_bundle = int(2.85 * 1024 * 1024 * 1024)
        bundles = []
        cur = {"parts": [], "boot": {}, "kpart": None, "lp_hdr": None, "est": 0}

        # Keep lp_hdr + system/vendor together when possible; split product_a if total exceeds 2.85 GiB
        total_est = sum(x[2] for x in changed_parts) + sum(os.path.getsize(v) for v in boot_files.values())
        if args.include_kpart:
            total_est += os.path.getsize(args.include_kpart)

        if total_est <= max_bundle:
            cur["parts"] = changed_parts
            cur["boot"] = boot_files
            cur["kpart"] = args.include_kpart
            cur["lp_hdr"] = lp_hdr_path
            bundles.append(cur)
        else:
            # Two-bundle split: Bundle 1 = product_a (largest standalone), Bundle 2 = system + vendor + boot + lp_hdr
            b1 = {"parts": [], "boot": {}, "kpart": None, "lp_hdr": None}
            b2 = {"parts": [], "boot": boot_files, "kpart": args.include_kpart, "lp_hdr": lp_hdr_path}
            for item in changed_parts:
                if item[0] == "product_a":
                    b1["parts"].append(item)
                else:
                    b2["parts"].append(item)
            if b1["parts"]:
                bundles.append(b1)
            if b2["parts"] or b2["boot"] or b2["kpart"] or b2["lp_hdr"]:
                bundles.append(b2)

        generated_assets = []
        for idx, b in enumerate(bundles, 1):
            suffix = f"-part{idx}of{len(bundles)}" if len(bundles) > 1 else ""
            out_gota = os.path.join(args.out_dir, f"redrix-gbos-{args.build_id}{suffix}.gota")
            cmd = [
                sys.executable, PACK_PY,
                "--build-id", f"{args.build_id}{suffix}",
                "--desc", f"{args.desc}{suffix}",
                "--split-mb", str(SPLIT_MB),
                "--out", out_gota,
            ]
            for name, gz_p, _, off, sz, old_raw_p in b["parts"]:
                if old_raw_p:
                    cmd += ["--delta-part", f"{name}={old_raw_p}:{gz_p}"]
                elif lp_changed:
                    cmd += ["--part-at", f"{name}={gz_p}:{off}:{sz}"]
                else:
                    cmd += ["--part", f"{name}={gz_p}"]
            if b["lp_hdr"]:
                cmd += ["--lp-hdr", b["lp_hdr"]]
            for bn, bp in b["boot"].items():
                cmd += ["--boot-file", f"{bn}={bp}"]
            if b["kpart"]:
                cmd += ["--kpart", b["kpart"]]

            subprocess.check_call(cmd)
            # If split into .001/.002, upload the split parts (and remove raw >1.8GiB .gota from release list)
            split_files = sorted(
                os.path.join(args.out_dir, fn)
                for fn in os.listdir(args.out_dir)
                if fn.startswith(os.path.basename(out_gota) + ".") and re.search(r"\.\d{3}$", fn)
            )
            if split_files:
                generated_assets.extend(split_files)
            else:
                generated_assets.append(out_gota)

        # Write manifest.json
        manifest = {
            "device": "redrix",
            "build_id": args.build_id,
            "description": args.desc,
            "lp_metadata_updated": lp_changed,
            "built_at_utc": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime()),
            "assets": [
                {"name": os.path.basename(p), "size": os.path.getsize(p)}
                for p in generated_assets
            ],
        }
        manifest_path = os.path.join(args.out_dir, "manifest.json")
        with open(manifest_path, "w", encoding="utf-8") as f:
            json.dump(manifest, f, indent=2, ensure_ascii=False)
        generated_assets.append(manifest_path)

        print("\n=== [DONE] Googlebook OS OTA release artifacts ready ===")
        for p in generated_assets:
            print(f"  {p} ({os.path.getsize(p) / 1048576:.2f} MiB)")

        if args.publish:
            print(f"\n[PUBLISH] Creating GitHub Release '{args.build_id}'...")
            notes = (
                f"## Googlebook OS (redrix) 无损系统升级 `{args.build_id}`\n\n"
                f"- 说明：{args.desc}\n"
                f"- LP 分区表更新：{'是（跨大版本自动同步）' if lp_changed else '否（兼容当前分区表）'}\n"
                f"- 打开 Chromebook **「Googlebook 更新」** App → 检查更新 → 一键在线升级（全程保留 userdata）。\n"
            )
            subprocess.check_call(
                ["gh", "release", "create", args.build_id, *generated_assets,
                 "--title", f"Googlebook OS {args.build_id}", "--notes", notes]
            )

        if args.update_baseline:
            base_files = [
                os.path.join(args.out_dir, f)
                for f in ("vendor_a.img.gz", "system_ext_a.img.gz")
                if os.path.isfile(os.path.join(args.out_dir, f))
            ]
            if base_files:
                print(f"[BASELINE] Updating GitHub Release 'baseline' with {base_files}...")
                rc = subprocess.run(["gh", "release", "view", "baseline"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
                if rc.returncode == 0:
                    subprocess.check_call(["gh", "release", "upload", "baseline", *base_files, "--clobber"])
                else:
                    subprocess.check_call(["gh", "release", "create", "baseline", *base_files,
                                           "--title", "Redrix OTA Baseline Partitions",
                                           "--notes", "Base vendor_a and system_ext_a for CI incremental OTA"])


if __name__ == "__main__":
    main()
