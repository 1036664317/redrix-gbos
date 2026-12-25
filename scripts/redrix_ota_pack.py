#!/usr/bin/env python3
"""
redrix_ota_pack.py — Pack & push lossless .gota updates for HP Elite Dragonfly (redrix)
Googlebook OS (Android 17).

Examples:
  # Pack one or more super partitions (.img or .img.gz), boot files, or trampoline.kpart:
  python3 scripts/redrix_ota_pack.py \
      --build-id 20261225-v1 \
      --desc "Update system_ext_a + vendor_dlkm_a" \
      --part system_ext_a=out/system_ext_patch_rot2.img.gz \
      --part vendor_dlkm_a=out/vendor_dlkm_patch_cam7.img.gz \
      --out out/redrix_ota_20261225.gota

  # Pack trampoline.kpart or boot files (gbos_kernel / gbos_initrd.img / gbos_cmdline.txt):
  python3 scripts/redrix_ota_pack.py \
      --build-id 20261225-boot \
      --desc "Update trampoline and kernel" \
      --kpart out/trampoline.kpart \
      --boot-file gbos_kernel=out/gbos_boot/gbos_kernel \
      --out out/redrix_ota_boot.gota

  # Push an existing .gota directly to Chromebook over LAN (and optionally reboot):
  python3 scripts/redrix_ota_pack.py --push 172.25.40.105:18080 --reboot out/redrix_ota_20261225.gota
"""

import argparse
import gzip
import hashlib
import http.client
import json
import os
import shutil
import subprocess
import sys
import tempfile
import time

HEADER_SIZE = 4096
STATUS_OFFSET = 9663672320  # 9 GiB - 4 KiB
STAGING_MAX = 3221225472    # 3 GiB
LP_HDR_SIZE = 1048576       # 1 MiB

# Hardcoded redrix super LP geometry (matches trampoline/init & redrix_otad.cpp)
SUPER_PARTS = {
    "system_a":      (1048576,    1137463296),
    "product_a":     (6016729088, 1974697984),
    "system_ext_a":  (7992246272, 169496576),
    "system_dlkm_a": (8162115584, 9248768),
    "vendor_dlkm_a": (8171552768, 106217472),
    "vendor_a":      (8278507520, 947933184),
}

ALLOWED_BOOT_FILES = {"gbos_kernel", "gbos_initrd.img", "gbos_cmdline.txt"}
KPART_MAX = 67108864  # 64 MiB


def align4k(n: int) -> int:
    return (n + 4095) & ~4095


def is_gzip_file(path: str) -> bool:
    with open(path, "rb") as f:
        return f.read(2) == b"\x1f\x8b"


def sha256_and_size_raw(path: str, is_gz: bool):
    h = hashlib.sha256()
    total = 0
    opener = gzip.open if is_gz else open
    with opener(path, "rb") as f:
        while True:
            chunk = f.read(1024 * 1024)
            if not chunk:
                break
            h.update(chunk)
            total += len(chunk)
    return h.hexdigest(), total


def prepare_blob(src_path: str, compress: bool, tmpdir: str, tag: str):
    """Return (blob_path, data_size, raw_size, raw_sha256, comp_name)."""
    src_is_gz = is_gzip_file(src_path)
    if src_is_gz:
        raw_sha, raw_size = sha256_and_size_raw(src_path, True)
        if compress:
            return src_path, os.path.getsize(src_path), raw_size, raw_sha, "gzip"
        # Decompress to raw if requested
        out_p = os.path.join(tmpdir, f"{tag}.raw")
        with gzip.open(src_path, "rb") as fin, open(out_p, "wb") as fout:
            shutil.copyfileobj(fin, fout, 1024 * 1024)
        return out_p, raw_size, raw_size, raw_sha, "raw"
    else:
        raw_sha, raw_size = sha256_and_size_raw(src_path, False)
        if not compress:
            return src_path, raw_size, raw_size, raw_sha, "raw"
        out_p = os.path.join(tmpdir, f"{tag}.gz")
        with open(src_path, "rb") as fin, gzip.open(out_p, "wb", compresslevel=6) as fout:
            shutil.copyfileobj(fin, fout, 1024 * 1024)
        return out_p, os.path.getsize(out_p), raw_size, raw_sha, "gzip"


def find_hdiff_tool(name: str) -> str:
    root = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
    cand = os.path.join(root, "tools", "bin", name)
    if os.path.isfile(cand) and os.access(cand, os.X_OK):
        return cand
    found = shutil.which(name)
    if found:
        return found
    sys.exit(f"[ERROR] {name} not found (expected {cand} or in PATH)")


def ensure_raw_file(path: str, tmpdir: str, tag: str) -> str:
    if not is_gzip_file(path):
        return path
    out_p = os.path.join(tmpdir, f"{tag}.raw")
    with gzip.open(path, "rb") as fin, open(out_p, "wb") as fout:
        shutil.copyfileobj(fin, fout, 1024 * 1024)
    return out_p


def prepare_hpatch_blob(old_path: str, new_path: str, tmpdir: str, tag: str):
    """Build & verify HDiffPatch delta from old_path -> new_path.
    Returns (patch_path, patch_size, new_size, new_sha256, old_size, old_sha256)."""
    hdiffz = find_hdiff_tool("hdiffz")
    old_raw = ensure_raw_file(old_path, tmpdir, f"{tag}_old")
    new_raw = ensure_raw_file(new_path, tmpdir, f"{tag}_new")
    old_sha, old_size = sha256_and_size_raw(old_raw, False)
    new_sha, new_size = sha256_and_size_raw(new_raw, False)
    patch_p = os.path.join(tmpdir, f"{tag}.hdiff")
    threads = max(1, min(8, os.cpu_count() or 4))
    cmd = [hdiffz, "-f", "-s-4k", "-c-zstd-17-24", f"-p-{threads}", old_raw, new_raw, patch_p]
    r = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    if r.returncode != 0:
        # Fallback to default zstd level if -c-zstd-17-24 isn't supported
        cmd = [hdiffz, "-f", "-s-4k", "-c-zstd", f"-p-{threads}", old_raw, new_raw, patch_p]
        r = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        if r.returncode != 0:
            sys.exit(f"[ERROR] hdiffz failed for {tag}:\n{r.stdout}")
    # Verify patch integrity directly against old_raw -> new_raw
    v = subprocess.run([hdiffz, "-t", old_raw, new_raw, patch_p], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    if v.returncode != 0:
        sys.exit(f"[ERROR] hdiffz -t self-verify failed for {tag}:\n{v.stdout}")
    patch_sz = os.path.getsize(patch_p)
    saved = (1.0 - patch_sz / max(1, new_size)) * 100.0
    print(f"       Delta {tag}: {new_size/1048576:.2f} MiB -> {patch_sz/1048576:.2f} MiB ({saved:.1f}% smaller, verified OK)")
    return patch_p, patch_sz, new_size, new_sha, old_size, old_sha


def pack_ota(args):
    specs = []  # (type, name, src_path, compress, extra)
    for item in args.part or []:
        if "=" not in item:
            sys.exit(f"[ERROR] --part must be NAME=PATH, got: {item}")
        name, path = item.split("=", 1)
        if name not in SUPER_PARTS:
            sys.exit(f"[ERROR] Unknown super partition '{name}'. Allowed: {', '.join(SUPER_PARTS)}")
        if not os.path.isfile(path):
            sys.exit(f"[ERROR] File not found: {path}")
        specs.append(("super_part", name, path, not args.no_compress, ""))

    for item in args.part_at or []:
        # Format: NAME=PATH:OFFSET_BYTES:MAX_BYTES (for cross-major-version shifted LP layout)
        if "=" not in item:
            sys.exit(f"[ERROR] --part-at must be NAME=PATH:OFFSET:MAX, got: {item}")
        name, rhs = item.split("=", 1)
        if name not in SUPER_PARTS:
            sys.exit(f"[ERROR] Unknown super partition '{name}'. Allowed: {', '.join(SUPER_PARTS)}")
        try:
            path, off_s, max_s = rhs.rsplit(":", 2)
            off_b, max_b = int(off_s), int(max_s)
        except ValueError:
            sys.exit(f"[ERROR] --part-at must be NAME=PATH:OFFSET:MAX, got: {item}")
        if off_b < LP_HDR_SIZE or (off_b % 4096) != 0 or max_b <= 0 or off_b + max_b > STATUS_OFFSET:
            sys.exit(f"[ERROR] Unsafe super bounds for {name}: off={off_b} max={max_b} (must be within [1MiB, 9GiB-4KiB))")
        if not os.path.isfile(path):
            sys.exit(f"[ERROR] File not found: {path}")
        specs.append(("super_part", name, path, not args.no_compress, f"off={off_b}:max={max_b}"))

    for item in args.delta_part or []:
        # Format: NAME=OLD_PATH:NEW_PATH (HDiffPatch binary delta)
        if "=" not in item:
            sys.exit(f"[ERROR] --delta-part must be NAME=OLD_PATH:NEW_PATH, got: {item}")
        name, rhs = item.split("=", 1)
        if name not in SUPER_PARTS:
            sys.exit(f"[ERROR] Unknown super partition '{name}'. Allowed: {', '.join(SUPER_PARTS)}")
        if ":" not in rhs:
            sys.exit(f"[ERROR] --delta-part must be NAME=OLD_PATH:NEW_PATH, got: {item}")
        old_p, new_p = rhs.split(":", 1)
        if not os.path.isfile(old_p) or not os.path.isfile(new_p):
            sys.exit(f"[ERROR] File not found for --delta-part {name}: old={old_p} new={new_p}")
        specs.append(("super_hpatch", name, (old_p, new_p), False, ""))

    for item in args.delta_part_at or []:
        # Format: NAME=OLD_PATH:NEW_PATH:OFFSET:MAX
        if "=" not in item:
            sys.exit(f"[ERROR] --delta-part-at must be NAME=OLD:NEW:OFFSET:MAX, got: {item}")
        name, rhs = item.split("=", 1)
        if name not in SUPER_PARTS:
            sys.exit(f"[ERROR] Unknown super partition '{name}'. Allowed: {', '.join(SUPER_PARTS)}")
        try:
            old_p, new_p, off_s, max_s = rhs.rsplit(":", 3)
            off_b, max_b = int(off_s), int(max_s)
        except ValueError:
            sys.exit(f"[ERROR] --delta-part-at must be NAME=OLD:NEW:OFFSET:MAX, got: {item}")
        if off_b < LP_HDR_SIZE or (off_b % 4096) != 0 or max_b <= 0 or off_b + max_b > STATUS_OFFSET:
            sys.exit(f"[ERROR] Unsafe super bounds for {name}: off={off_b} max={max_b}")
        if not os.path.isfile(old_p) or not os.path.isfile(new_p):
            sys.exit(f"[ERROR] File not found for --delta-part-at {name}")
        specs.append(("super_hpatch", name, (old_p, new_p), False, f"off={off_b}:max={max_b}"))

    if args.lp_hdr:
        if not os.path.isfile(args.lp_hdr):
            sys.exit(f"[ERROR] lp_hdr file not found: {args.lp_hdr}")
        if os.path.getsize(args.lp_hdr) != LP_HDR_SIZE:
            sys.exit(f"[ERROR] lp_hdr must be exact {LP_HDR_SIZE} bytes, got {os.path.getsize(args.lp_hdr)}")
        with open(args.lp_hdr, "rb") as f:
            hdr16 = f.read(16384)
        if hdr16[4096:4100] != b"gDla" or hdr16[12288:12292] != b"0PLA":
            sys.exit("[ERROR] lp_hdr failed Android LP magic check (expected gDla @4096 and 0PLA @12288)!")
        specs.append(("super_lp_hdr", "lp_metadata", args.lp_hdr, not args.no_compress, ""))

    for item in args.boot_file or []:
        if "=" not in item:
            sys.exit(f"[ERROR] --boot-file must be NAME=PATH, got: {item}")
        name, path = item.split("=", 1)
        if name not in ALLOWED_BOOT_FILES:
            sys.exit(f"[ERROR] Disallowed boot_file '{name}'. Allowed: {', '.join(ALLOWED_BOOT_FILES)}")
        if not os.path.isfile(path):
            sys.exit(f"[ERROR] File not found: {path}")
        extra = "preserve_uuid" if (name == "gbos_cmdline.txt" and not args.no_preserve_uuid) else ""
        # Keep small text files raw; compress kernel/initrd if requested
        comp = (not args.no_compress) and (name != "gbos_cmdline.txt")
        specs.append(("boot_file", name, path, comp, extra))

    if args.kpart:
        if not os.path.isfile(args.kpart):
            sys.exit(f"[ERROR] kpart not found: {args.kpart}")
        with open(args.kpart, "rb") as f:
            if f.read(8) != b"CHROMEOS":
                sys.exit(f"[ERROR] {args.kpart} does not start with CHROMEOS magic!")
        specs.append(("kpart", "trampoline.kpart", args.kpart, not args.no_compress, ""))

    if not specs:
        sys.exit("[ERROR] Nothing to pack! Provide --part, --boot-file, or --kpart.")

    build_id = args.build_id or time.strftime("%Y%m%d-%H%M%S")
    desc = (args.desc or "Googlebook OS incremental OTA").replace("\n", " ").replace("\r", " ")

    with tempfile.TemporaryDirectory(prefix="redrix_ota_") as tmpdir:
        entries = []
        cur_off = HEADER_SIZE
        for idx, (etype, ename, epath, comp, extra) in enumerate(specs):
            if etype == "super_hpatch":
                old_p, new_p = epath
                print(f"[PACK] Generating HDiffPatch delta super_hpatch:{ename} ({old_p} -> {new_p})...")
                blob_p, dsz, rsz, rsha, old_sz, old_sha = prepare_hpatch_blob(old_p, new_p, tmpdir, f"e{idx}_{ename}")
                comp_name = "raw"
                if extra.startswith("off=") and ":max=" in extra:
                    max_sz = int(extra.split(":max=", 1)[1])
                    extra = f"{extra}:src_sha={old_sha}:src_size={old_sz}"
                else:
                    _, max_sz = SUPER_PARTS[ename]
                    extra = f"src_sha={old_sha}:src_size={old_sz}"
                if rsz > max_sz or old_sz > max_sz:
                    sys.exit(f"[ERROR] {ename} size (old={old_sz}, new={rsz}) exceeds super extent limit {max_sz}!")
            else:
                print(f"[PACK] Preparing {etype}:{ename} from {epath}...")
                blob_p, dsz, rsz, rsha, comp_name = prepare_blob(epath, comp, tmpdir, f"e{idx}_{ename}")
            if etype == "super_part":
                if extra.startswith("off=") and ":max=" in extra:
                    max_sz = int(extra.split(":max=", 1)[1])
                else:
                    _, max_sz = SUPER_PARTS[ename]
                if rsz > max_sz:
                    sys.exit(f"[ERROR] {ename} raw size {rsz} exceeds super extent limit {max_sz}!")
            elif etype == "super_lp_hdr":
                if rsz != LP_HDR_SIZE:
                    sys.exit(f"[ERROR] super_lp_hdr size {rsz} != {LP_HDR_SIZE}!")
            elif etype == "kpart":
                if rsz > KPART_MAX:
                    sys.exit(f"[ERROR] kpart size {rsz} exceeds limit {KPART_MAX}!")
            entries.append({
                "type": etype,
                "name": ename,
                "blob_path": blob_p,
                "data_offset": cur_off,
                "data_size": dsz,
                "raw_size": rsz,
                "raw_sha256": rsha,
                "comp": comp_name,
                "extra": extra,
            })
            cur_off = align4k(cur_off + dsz)

        total_payload = cur_off - HEADER_SIZE
        if total_payload + HEADER_SIZE > STAGING_MAX:
            sys.exit(f"[ERROR] Total OTA size {total_payload + HEADER_SIZE} exceeds 3 GiB staging limit!")

        out_path = args.out
        os.makedirs(os.path.dirname(os.path.abspath(out_path)), exist_ok=True)

        # Write placeholder header + aligned payload blobs, hashing payload on the fly
        payload_sha = hashlib.sha256()
        with open(out_path, "wb") as fout:
            fout.write(b"\x00" * HEADER_SIZE)
            pos = HEADER_SIZE
            for e in entries:
                assert pos == e["data_offset"], f"offset drift {pos} != {e['data_offset']}"
                with open(e["blob_path"], "rb") as fin:
                    while True:
                        chunk = fin.read(1024 * 1024)
                        if not chunk:
                            break
                        fout.write(chunk)
                        payload_sha.update(chunk)
                        pos += len(chunk)
                pad = align4k(pos) - pos
                if pad:
                    z = b"\x00" * pad
                    fout.write(z)
                    payload_sha.update(z)
                    pos += pad

            assert pos - HEADER_SIZE == total_payload
            lines = [
                "MAGIC=REDRIX_OTA_V1",
                f"BUILD_ID={build_id}",
                f"DESCRIPTION={desc}",
                "TARGET_DEVICE=redrix",
                f"TOTAL_PAYLOAD_BYTES={total_payload}",
                f"PAYLOAD_SHA256={payload_sha.hexdigest()}",
                f"ENTRY_COUNT={len(entries)}",
            ]
            for i, e in enumerate(entries):
                lines.append(
                    f"ENTRY_{i}={e['type']}|{e['name']}|{e['data_offset']}|{e['data_size']}|"
                    f"{e['raw_size']}|{e['raw_sha256']}|{e['comp']}|{e['extra']}"
                )
            hdr_bytes = ("\n".join(lines) + "\n").encode("ascii")
            if len(hdr_bytes) > HEADER_SIZE - 1:
                sys.exit("[ERROR] Manifest header exceeds 4096 bytes!")
            hdr_block = hdr_bytes + b"\x00" * (HEADER_SIZE - len(hdr_bytes))
            fout.seek(0)
            fout.write(hdr_block)

    print(f"\n[OK] Generated OTA package: {out_path}")
    print(f"     Build ID : {build_id}")
    print(f"     Size     : {(total_payload + HEADER_SIZE) / 1048576:.2f} MiB ({len(entries)} entries)")
    print(f"     SHA-256  : {payload_sha.hexdigest()}")

    if args.split_mb and args.split_mb > 0:
        chunk_bytes = args.split_mb * 1024 * 1024
        fsize = os.path.getsize(out_path)
        if fsize > chunk_bytes:
            print(f"[SPLIT] {fsize / 1048576:.2f} MiB > {args.split_mb} MiB; splitting for GitHub Releases...")
            idx = 1
            with open(out_path, "rb") as fin:
                while True:
                    part_path = f"{out_path}.{idx:03d}"
                    written = 0
                    with open(part_path, "wb") as fout:
                        while written < chunk_bytes:
                            buf = fin.read(min(1024 * 1024, chunk_bytes - written))
                            if not buf:
                                break
                            fout.write(buf)
                            written += len(buf)
                    if written == 0:
                        os.remove(part_path)
                        break
                    print(f"        -> {part_path} ({written / 1048576:.2f} MiB)")
                    idx += 1
    return out_path


def push_ota(hostport: str, gota_path: str, reboot: bool):
    if not os.path.isfile(gota_path):
        sys.exit(f"[ERROR] OTA file not found: {gota_path}")
    if ":" in hostport:
        host, port_s = hostport.rsplit(":", 1)
        port = int(port_s)
    else:
        host, port = hostport, 18080

    fsize = os.path.getsize(gota_path)
    path = "/api/stage?reboot=1" if reboot else "/api/stage"
    print(f"[PUSH] Streaming {gota_path} ({fsize / 1048576:.2f} MiB) -> http://{host}:{port}{path} ...")

    conn = http.client.HTTPConnection(host, port, timeout=600)
    conn.putrequest("POST", path)
    conn.putheader("Content-Type", "application/octet-stream")
    conn.putheader("Content-Length", str(fsize))
    conn.endheaders()

    sent = 0
    t0 = time.time()
    with open(gota_path, "rb") as f:
        while True:
            chunk = f.read(1024 * 1024)
            if not chunk:
                break
            conn.send(chunk)
            sent += len(chunk)
            pct = sent * 100.0 / fsize
            rate = (sent / 1048576.0) / max(0.01, time.time() - t0)
            print(f"\r       Sent {sent/1048576:.1f}/{fsize/1048576:.1f} MiB ({pct:.1f}%, {rate:.1f} MiB/s)...", end="", flush=True)
    print("\n[PUSH] Waiting for Chromebook SSD readback SHA-256 verification...")
    resp = conn.getresponse()
    body = resp.read().decode("utf-8", errors="replace")
    conn.close()
    print(f"[RESP] HTTP {resp.status}: {body}")
    if resp.status != 200:
        sys.exit(1)
    data = json.loads(body)
    if not data.get("ok"):
        sys.exit(f"[ERROR] Device rejected OTA: {data}")
    if reboot:
        print("[OK] OTA verified & staged! Chromebook is rebooting to install automatically.")
    else:
        print("[OK] OTA verified & staged! Trigger reboot via Web UI or --reboot to install.")


def main():
    ap = argparse.ArgumentParser(description="Pack and push Googlebook OS lossless .gota updates for redrix")
    ap.add_argument("--build-id", help="Build identifier (default: timestamp)")
    ap.add_argument("--desc", help="Human-readable update description")
    ap.add_argument("--part", action="append", help="Super partition NAME=PATH (.img or .img.gz)")
    ap.add_argument("--part-at", action="append", help="Cross-version super partition NAME=PATH:OFFSET:MAX")
    ap.add_argument("--delta-part", action="append", help="HDiffPatch binary delta super partition NAME=OLD_PATH:NEW_PATH")
    ap.add_argument("--delta-part-at", action="append", help="Cross-version HDiffPatch delta NAME=OLD_PATH:NEW_PATH:OFFSET:MAX")
    ap.add_argument("--lp-hdr", help="1 MiB Android super LP metadata header for cross-major-version upgrades")
    ap.add_argument("--boot-file", action="append", help="GBOS_BOOT file NAME=PATH (gbos_kernel|gbos_initrd.img|gbos_cmdline.txt)")
    ap.add_argument("--kpart", help="Signed trampoline.kpart image path")
    ap.add_argument("--split-mb", type=int, default=0, help="Split output .gota into .001/.002 chunks of N MiB (e.g. 1800 for GitHub 2 GiB limit)")
    ap.add_argument("--no-compress", action="store_true", help="Store payloads uncompressed")
    ap.add_argument("--no-preserve-uuid", action="store_true", help="Do not preserve existing ESP PARTUUID in gbos_cmdline.txt")
    ap.add_argument("--out", help="Output .gota file path")
    ap.add_argument("--push", metavar="HOST[:PORT]", help="Push .gota to redrix_otad (default port 18080)")
    ap.add_argument("--reboot", action="store_true", help="Automatically reboot Chromebook after staging")
    ap.add_argument("gota_file", nargs="?", help="Existing .gota file when using --push only")
    args = ap.parse_args()

    gota_path = args.gota_file
    if args.part or args.part_at or args.delta_part or args.delta_part_at or args.lp_hdr or args.boot_file or args.kpart:
        if not args.out:
            sys.exit("[ERROR] --out is required when packing an OTA")
        gota_path = pack_ota(args)

    if args.push:
        if not gota_path:
            sys.exit("[ERROR] Provide a .gota file (or --out) with --push")
        push_ota(args.push, gota_path, args.reboot)
    elif not gota_path:
        ap.print_help()
        sys.exit(1)


if __name__ == "__main__":
    main()
