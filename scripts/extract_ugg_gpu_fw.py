#!/usr/bin/env python3
"""Extract, validate, and pack Adreno 505 PM4/PFP microcode into an SGPUA505 ADT blob.

Supports pulling a530_pm4.fw and a530_pfp.fw from a connected Android/Recovery
device via ADB, or reading them from a local directory, and optionally injecting
the verified SGPUA505 property into an Apple Device Tree (.adt).
"""
import argparse
import hashlib
import json
from pathlib import Path
import struct
import subprocess
import sys
import zlib

CHIP_ID_A505 = 0x05000500
FW_MAGIC = b"SGPUA505"
FW_VERSION = 1
FW_MAX_BYTES = 32768
ADT_PROP_NAME = "santoni-gpu-firmware"
REQUIRED_FILES = ("a530_pm4.fw", "a530_pfp.fw")
ANDROID_SEARCH_DIRS = (
    "/vendor/firmware",
    "/firmware/image",
    "/system/vendor/firmware",
    "/system/etc/firmware",
    "/vendor/firmware_mnt/image",
)


def sha256_hex(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def parse_ucode(data: bytes, name: str) -> dict:
    if len(data) < 16 or len(data) > FW_MAX_BYTES or (len(data) % 4) != 0:
        raise ValueError(f"{name}: invalid size {len(data)} (must be 16..{FW_MAX_BYTES}, 4-byte aligned)")
    header, version = struct.unpack_from("<II", data, 0)
    if header != 0:
        raise ValueError(f"{name}: unexpected header word 0x{header:08x} (expected 0)")
    if (version & 0xF) == 0xA:
        ext = struct.unpack_from("<I", data, 12)[0]
        version = (version & ~0xFFF) | ((ext & 0xFFF000) >> 12)
    if version in (0, 0xFFFFFFFF):
        raise ValueError(f"{name}: invalid microcode version 0x{version:08x}")
    payload = data[4:]
    return {
        "file": name,
        "bytes": len(data),
        "version": version,
        "version_hex": f"0x{version:08x}",
        "file_sha256": sha256_hex(data),
        "payload_sha256": sha256_hex(payload),
        "payload_dwords": len(payload) // 4,
    }


def build_sgpua505_blob(pm4: bytes, pfp: bytes) -> tuple[bytes, list[dict]]:
    pm4_info = parse_ucode(pm4, "a530_pm4.fw")
    pfp_info = parse_ucode(pfp, "a530_pfp.fw")
    header = struct.pack(
        "<8s6I",
        FW_MAGIC,
        FW_VERSION,
        CHIP_ID_A505,
        len(pm4),
        len(pfp),
        zlib.crc32(pm4) & 0xFFFFFFFF,
        zlib.crc32(pfp) & 0xFFFFFFFF,
    )
    return header + pm4 + pfp, [pm4_info, pfp_info]


def verify_sgpua505_blob(blob: bytes) -> dict:
    if len(blob) < 32:
        raise ValueError("SGPUA505 blob too short")
    magic, ver, chipid, pm4_len, pfp_len, pm4_crc, pfp_crc = struct.unpack_from("<8s6I", blob, 0)
    if magic != FW_MAGIC or ver != FW_VERSION or chipid != CHIP_ID_A505:
        raise ValueError(f"Invalid SGPUA505 header: magic={magic!r} ver={ver} chipid=0x{chipid:08x}")
    if len(blob) != 32 + pm4_len + pfp_len:
        raise ValueError(f"Blob length mismatch: got {len(blob)}, expected {32 + pm4_len + pfp_len}")
    pm4 = blob[32 : 32 + pm4_len]
    pfp = blob[32 + pm4_len :]
    if (zlib.crc32(pm4) & 0xFFFFFFFF) != pm4_crc:
        raise ValueError("PM4 CRC32 mismatch")
    if (zlib.crc32(pfp) & 0xFFFFFFFF) != pfp_crc:
        raise ValueError("PFP CRC32 mismatch")
    return {
        "chipid": f"0x{chipid:08x}",
        "blob_bytes": len(blob),
        "blob_sha256": sha256_hex(blob),
        "ucode": [parse_ucode(pm4, "a530_pm4.fw"), parse_ucode(pfp, "a530_pfp.fw")],
    }


def pull_from_adb(out_dir: Path, adb_bin: str = "adb") -> None:
    out_dir.mkdir(parents=True, exist_ok=True)
    for name in REQUIRED_FILES:
        dst = out_dir / name
        pulled = False
        for remote_dir in ANDROID_SEARCH_DIRS:
            remote = f"{remote_dir}/{name}"
            res = subprocess.run([adb_bin, "pull", remote, str(dst)], capture_output=True, text=True)
            if res.returncode == 0 and dst.is_file() and dst.stat().st_size > 0:
                print(f"Pulled {remote} -> {dst} ({dst.stat().st_size} bytes)")
                pulled = True
                break
        if not pulled:
            raise RuntimeError(
                f"Could not pull {name} from device (tried {', '.join(ANDROID_SEARCH_DIRS)}). "
                "Mount /vendor or /firmware in recovery first, or supply --fw-dir with local files."
            )


def inject_into_adt(adt_path: Path, blob: bytes, repo_path: Path, out_adt: Path) -> None:
    sys.path.insert(0, str(repo_path / "tools"))
    import adt  # type: ignore

    tree_bytes = adt_path.read_bytes()
    root, end = adt.parse(tree_bytes)
    if end != len(tree_bytes):
        raise ValueError(f"{adt_path}: trailing bytes after ADT root ({end} != {len(tree_bytes)})")
    chosen_nodes = [n for n in root.children if n.name == "chosen"]
    if len(chosen_nodes) != 1:
        raise ValueError(f"{adt_path}: expected 1 /chosen node, found {len(chosen_nodes)}")
    chosen = chosen_nodes[0]
    chosen.props = [p for p in chosen.props if p[0] != ADT_PROP_NAME]
    chosen.props.append((ADT_PROP_NAME, 0, blob))
    if len(chosen.props) > 256:
        raise ValueError("ADT /chosen exceeds 256-property shim limit")
    out_bytes = adt.serialize(root)
    out_adt.write_bytes(out_bytes)
    # Round-trip check
    check_root, check_end = adt.parse(out_bytes)
    check_chosen = next(n for n in check_root.children if n.name == "chosen")
    if check_end != len(out_bytes) or check_chosen.prop(ADT_PROP_NAME) != blob:
        raise ValueError("ADT round-trip verification failed")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    src = parser.add_mutually_exclusive_group(required=True)
    src.add_argument("--from-adb", action="store_true", help="Pull a530_pm4.fw and a530_pfp.fw via adb")
    src.add_argument("--fw-dir", type=Path, help="Local directory containing a530_pm4.fw and a530_pfp.fw")
    src.add_argument("--verify-blob", type=Path, help="Verify an existing SGPUA505 .bin blob")
    parser.add_argument("--adb", default="adb", help="Path to adb executable")
    parser.add_argument("--out-dir", type=Path, help="Output directory for pulled firmware + sgpua505.bin")
    parser.add_argument("--out-blob", type=Path, help="Output path for packed SGPUA505 blob")
    parser.add_argument("--inject-adt", type=Path, help="Inject blob into this ADT file")
    parser.add_argument("--out-adt", type=Path, help="Output ADT path (defaults to overwriting --inject-adt)")
    parser.add_argument("--repo", type=Path, help="Path to ios-santoni repo (required with --inject-adt)")
    args = parser.parse_args()

    if args.verify_blob:
        blob = args.verify_blob.read_bytes()
        report = verify_sgpua505_blob(blob)
    else:
        fw_dir = args.fw_dir
        if args.from_adb:
            if not args.out_dir:
                parser.error("--out-dir is required with --from-adb")
            pull_from_adb(args.out_dir, args.adb)
            fw_dir = args.out_dir
        assert fw_dir is not None
        pm4 = (fw_dir / "a530_pm4.fw").read_bytes()
        pfp = (fw_dir / "a530_pfp.fw").read_bytes()
        blob, ucode_info = build_sgpua505_blob(pm4, pfp)
        report = verify_sgpua505_blob(blob)
        assert report["ucode"] == ucode_info
        out_blob = args.out_blob or (args.out_dir / "sgpua505.bin" if args.out_dir else None)
        if out_blob:
            out_blob.parent.mkdir(parents=True, exist_ok=True)
            out_blob.write_bytes(blob)
            report["out_blob"] = str(out_blob)

    if args.inject_adt:
        if not args.repo:
            parser.error("--repo is required with --inject-adt")
        out_adt = args.out_adt or args.inject_adt
        inject_into_adt(args.inject_adt, blob, args.repo, out_adt)
        report["injected_adt"] = str(out_adt)

    print(json.dumps(report, indent=2))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
