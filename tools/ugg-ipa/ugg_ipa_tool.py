#!/usr/bin/env python3
"""Offline/host IPA installer, ad-hoc Mach-O entitlement signer, inspector, and app data backup/restore
for ios-ugg, ported from xiongnemo/hakios-alioth (ipainstall.m + adhoc_sign.c, MIT).

Compatible with on-device `ipainstall -S / -s` state archive layout (`data/...` + `group/<GROUP-ID>/...`).

Usage:
  ugg_ipa_tool.py inspect  <app.ipa>
  ugg_ipa_tool.py presign  <in.ipa> <out.ipa> [--team UGGSIDELOD] [--entitlements extra.plist]
  ugg_ipa_tool.py install  <rootfs> <app.ipa> [--dest /Applications] [--state state.zip] [--no-sign]
  ugg_ipa_tool.py backup   <rootfs> <bundle-id> <out.zip>
  ugg_ipa_tool.py restore  <rootfs> <bundle-id> <state.zip>
  ugg_ipa_tool.py list     <rootfs>
"""

import argparse
import os
from pathlib import Path
import plistlib
import shutil
import stat
import subprocess
import sys
import tempfile
import uuid
import zipfile

HERE = Path(__file__).resolve().parent
CONTAINER_META = ".com.apple.mobile_container_manager.metadata.plist"
DATA_CONTAINERS = Path("private/var/mobile/Containers/Data/Application")
GROUP_CONTAINERS = Path("private/var/mobile/Containers/Shared/AppGroup")
BUNDLE_CONTAINERS = Path("private/var/containers/Bundle/Application")
MOBILE_UID = 501
MOBILE_GID = 501


def find_signer() -> Path:
    for cand in (
        os.environ.get("UGG_ADHOC_SIGN"),
        str(HERE / "build" / "ugg-adhoc-sign"),
        str(Path.home() / "ugg-ipa-build" / "ugg-adhoc-sign"),
        shutil.which("ugg-adhoc-sign"),
    ):
        if cand and Path(cand).is_file() and os.access(cand, os.X_OK):
            return Path(cand)
    sys.exit("ugg_ipa_tool: ugg-adhoc-sign not built yet; run: bash tools/ugg-ipa/mk-host.sh")


def made_entitlements(bundle_id: str, main_id: str, team: str = "UGGSIDELOD") -> bytes:
    """Default entitlements for unsigned/decrypted IPAs (matching hakios-alioth ipainstall.m)."""
    ents = {
        "application-identifier": f"{team}.{bundle_id}",
        "com.apple.developer.team-identifier": team,
        "com.apple.security.application-groups": [f"group.{main_id}"],
        "keychain-access-groups": [f"{team}.{main_id}"],
        "com.apple.developer.icloud-container-identifiers": [f"iCloud.{main_id}"],
        "com.apple.developer.icloud-services": ["CloudKit", "CloudDocuments"],
        "com.apple.developer.icloud-container-environment": "Production",
        "com.apple.developer.ubiquity-kvstore-identifier": f"{team}.{main_id}",
        "aps-environment": "production",
    }
    return plistlib.dumps(ents, fmt=plistlib.FMT_XML)


def unpack_ipa(ipa_path: Path, dest_dir: Path) -> Path:
    app_dir = None
    with zipfile.ZipFile(ipa_path, "r") as z:
        for info in z.infolist():
            parts = [p for p in info.filename.split("/") if p]
            if len(parts) < 2 or parts[0] != "Payload" or not parts[1].endswith(".app") or ".." in parts:
                continue
            if app_dir is None:
                app_dir = dest_dir / parts[1]
            out = dest_dir.joinpath(*parts[1:])
            if info.is_dir():
                out.mkdir(parents=True, exist_ok=True)
                continue
            out.parent.mkdir(parents=True, exist_ok=True)
            mode = (info.external_attr >> 16) if info.create_system == 3 else 0
            data = z.read(info)
            if stat.S_ISLNK(mode):
                if out.exists() or out.is_symlink():
                    out.unlink()
                os.symlink(data.decode("utf-8"), out)
                continue
            out.write_bytes(data)
            os.chmod(out, (mode & 0o777) or 0o644)
    if app_dir is None or not (app_dir / "Info.plist").is_file():
        sys.exit(f"ugg_ipa_tool: {ipa_path}: no Payload/*.app/Info.plist found")
    info = plistlib.loads((app_dir / "Info.plist").read_bytes())
    exe = info.get("CFBundleExecutable")
    if exe and (app_dir / exe).is_file():
        os.chmod(app_dir / exe, 0o755)
    return app_dir


def is_macho(signer: Path, path: Path) -> bool:
    if not path.is_file() or path.is_symlink() or path.stat().st_size < 4096:
        return False
    return subprocess.run([str(signer), "is-macho", str(path)]).returncode == 0


def read_entitlements(signer: Path, path: Path) -> bytes | None:
    r = subprocess.run([str(signer), "entitlements", str(path)], capture_output=True)
    if r.returncode == 0 and r.stdout:
        return r.stdout
    return None


def sign_bundle(
    signer: Path,
    app_dir: Path,
    team: str = "UGGSIDELOD",
    extra_ents: Path | None = None,
) -> tuple[int, int, str]:
    info = plistlib.loads((app_dir / "Info.plist").read_bytes())
    main_id = info.get("CFBundleIdentifier")
    if not main_id:
        sys.exit(f"ugg_ipa_tool: {app_dir}/Info.plist has no CFBundleIdentifier")

    bundles = [app_dir]
    plugins_dir = app_dir / "PlugIns"
    if plugins_dir.is_dir():
        for entry in sorted(plugins_dir.iterdir()):
            if entry.suffix == ".appex" and entry.is_dir():
                bundles.append(entry)

    signed_paths: set[Path] = set()
    signed_count = 0
    failed_count = 0
    how = "none"

    override_xml = extra_ents.read_bytes() if extra_ents else None

    with tempfile.TemporaryDirectory(prefix="ugg-ents-") as tmpdir:
        for idx, bundle in enumerate(bundles):
            plist_path = bundle / "Info.plist"
            if not plist_path.is_file():
                continue
            binfo = plistlib.loads(plist_path.read_bytes())
            bid = binfo.get("CFBundleIdentifier")
            exe = binfo.get("CFBundleExecutable")
            if not bid or not exe:
                continue
            exe_path = bundle / exe
            if not is_macho(signer, exe_path):
                continue

            if override_xml is not None and idx == 0:
                ent_xml = override_xml
                how = "custom"
            else:
                own = read_entitlements(signer, exe_path)
                if own is not None:
                    ent_xml = own
                    if idx == 0:
                        how = "preserved"
                else:
                    ent_xml = made_entitlements(bid, main_id, team=team)
                    if idx == 0:
                        how = "generated"

            ent_file = Path(tmpdir) / f"ents_{idx}.plist"
            ent_file.write_bytes(ent_xml)
            r = subprocess.run([str(signer), "sign", str(exe_path), bid, str(ent_file)],
                               capture_output=True, text=True)
            if r.returncode == 0:
                signed_count += 1
            else:
                failed_count += 1
                print(f"  WARN: {exe_path.name}: {r.stderr.strip()}", file=sys.stderr)
            signed_paths.add(exe_path.resolve())

    for root, _, files in os.walk(app_dir):
        for fname in sorted(files):
            fpath = Path(root) / fname
            if fpath.is_symlink() or fpath.resolve() in signed_paths:
                continue
            if not is_macho(signer, fpath):
                continue
            ident = fpath.stem or fpath.name
            r = subprocess.run([str(signer), "sign", str(fpath), ident], capture_output=True, text=True)
            if r.returncode == 0:
                signed_count += 1
            else:
                failed_count += 1
                print(f"  WARN: {fpath.relative_to(app_dir)}: {r.stderr.strip()}", file=sys.stderr)

    (app_dir / ".hakios-adhoc").write_text("ugg-adhoc-sign\n")
    return signed_count, failed_count, how


def cmd_inspect(args: argparse.Namespace) -> None:
    signer = find_signer()
    with tempfile.TemporaryDirectory(prefix="ugg-inspect-") as tmp:
        app_dir = unpack_ipa(Path(args.ipa), Path(tmp))
        info = plistlib.loads((app_dir / "Info.plist").read_bytes())
        bid = info.get("CFBundleIdentifier", "?")
        name = info.get("CFBundleDisplayName") or info.get("CFBundleName") or app_dir.name
        ver = info.get("CFBundleShortVersionString", "?")
        exe = info.get("CFBundleExecutable", "")
        print(f"App: {name} ({bid}) v{ver}")
        print(f"MinOS (Info.plist): {info.get('MinimumOSVersion', '?')}")
        exe_path = app_dir / exe
        if exe_path.is_file():
            r = subprocess.run([str(signer), "inspect", str(exe_path)], capture_output=True, text=True)
            print(r.stdout.strip())
            ents = read_entitlements(signer, exe_path)
            if ents:
                try:
                    d = plistlib.loads(ents)
                    print(f"Existing entitlements ({len(d)} keys): {', '.join(sorted(d.keys()))}")
                except Exception:
                    print(f"Existing entitlements: {len(ents)} bytes (raw)")
            else:
                print("Existing entitlements: NONE (will generate AppGroup + Keychain + iCloud + APS)")


def cmd_presign(args: argparse.Namespace) -> None:
    signer = find_signer()
    with tempfile.TemporaryDirectory(prefix="ugg-presign-") as tmp:
        payload = Path(tmp) / "Payload"
        payload.mkdir()
        app_dir = unpack_ipa(Path(args.ipa), payload)
        extra = Path(args.entitlements) if args.entitlements else None
        signed, failed, how = sign_bundle(signer, app_dir, team=args.team, extra_ents=extra)
        out_path = Path(args.out)
        out_path.parent.mkdir(parents=True, exist_ok=True)
        with zipfile.ZipFile(out_path, "w", compression=zipfile.ZIP_DEFLATED) as z:
            for root, dirs, files in os.walk(payload):
                for d in sorted(dirs):
                    dp = Path(root) / d
                    if dp.is_symlink():
                        zi = zipfile.ZipInfo(str(dp.relative_to(tmp)))
                        zi.create_system = 3
                        zi.external_attr = (stat.S_IFLNK | 0o777) << 16
                        z.writestr(zi, os.readlink(dp))
                for f in sorted(files):
                    fp = Path(root) / f
                    arc = str(fp.relative_to(tmp))
                    if fp.is_symlink():
                        zi = zipfile.ZipInfo(arc)
                        zi.create_system = 3
                        zi.external_attr = (stat.S_IFLNK | 0o777) << 16
                        z.writestr(zi, os.readlink(fp))
                    else:
                        st = fp.stat()
                        zi = zipfile.ZipInfo(arc)
                        zi.create_system = 3
                        zi.external_attr = (stat.S_IFREG | (st.st_mode & 0o777)) << 16
                        z.writestr(zi, fp.read_bytes())
        print(f"presign: {args.ipa} -> {out_path} (signed {signed} Mach-Os, {failed} failed, entitlements={how})")


def find_container_by_id(base_dir: Path, identifier: str) -> Path | None:
    if not base_dir.is_dir():
        return None
    for entry in base_dir.iterdir():
        meta = entry / CONTAINER_META
        if meta.is_file():
            try:
                d = plistlib.loads(meta.read_bytes())
                if d.get("MCMMetadataIdentifier") == identifier:
                    return entry
            except Exception:
                continue
    return None


def app_groups_for_bundle(rootfs: Path, bundle_id: str) -> list[str]:
    signer = None
    try:
        signer = find_signer()
    except SystemExit:
        pass
    groups = [f"group.{bundle_id}"]
    search_roots = [rootfs / "Applications", rootfs / BUNDLE_CONTAINERS]
    for sroot in search_roots:
        if not sroot.is_dir():
            continue
        for plist_path in sroot.rglob("Info.plist"):
            if plist_path.parent.suffix != ".app":
                continue
            try:
                info = plistlib.loads(plist_path.read_bytes())
            except Exception:
                continue
            if info.get("CFBundleIdentifier") != bundle_id:
                continue
            exe = info.get("CFBundleExecutable")
            if signer and exe and (plist_path.parent / exe).is_file():
                ents = read_entitlements(signer, plist_path.parent / exe)
                if ents:
                    try:
                        ed = plistlib.loads(ents)
                        for g in ed.get("com.apple.security.application-groups", []):
                            if isinstance(g, str) and g not in groups:
                                groups.append(g)
                    except Exception:
                        pass
            break
    return groups


def zip_tree(z: zipfile.ZipFile, src_dir: Path, arc_prefix: str) -> tuple[int, int]:
    files_added = 0
    bytes_added = 0
    for root, dirs, files in os.walk(src_dir):
        rpath = Path(root)
        rel_dir = rpath.relative_to(src_dir)
        # Skip transient caches & container metadata
        if str(rel_dir).startswith("Library/Caches/ugg-metal-mesa"):
            continue
        for f in sorted(files):
            if f == CONTAINER_META and rpath == src_dir:
                continue
            fp = rpath / f
            arc = f"{arc_prefix}/{fp.relative_to(src_dir).as_posix()}"
            if fp.is_symlink():
                zi = zipfile.ZipInfo(arc)
                zi.create_system = 3
                zi.external_attr = (stat.S_IFLNK | 0o777) << 16
                z.writestr(zi, os.readlink(fp))
                files_added += 1
            elif fp.is_file():
                data = fp.read_bytes()
                st = fp.stat()
                zi = zipfile.ZipInfo(arc)
                zi.create_system = 3
                zi.external_attr = (stat.S_IFREG | (st.st_mode & 0o777)) << 16
                z.writestr(zi, data)
                files_added += 1
                bytes_added += len(data)
    return files_added, bytes_added


def cmd_backup(args: argparse.Namespace) -> None:
    rootfs = Path(args.rootfs)
    bid = args.bundle_id
    out_zip = Path(args.out)

    data_dir = find_container_by_id(rootfs / DATA_CONTAINERS, bid)
    if data_dir is None:
        sys.exit(f"ugg_ipa_tool: no data container found for {bid} under {rootfs / DATA_CONTAINERS}")

    groups = app_groups_for_bundle(rootfs, bid)
    out_zip.parent.mkdir(parents=True, exist_ok=True)
    total_files = 0
    total_bytes = 0
    found_groups: list[str] = []
    with zipfile.ZipFile(out_zip, "w", compression=zipfile.ZIP_DEFLATED) as z:
        n, b = zip_tree(z, data_dir, "data")
        total_files += n
        total_bytes += b
        for gid in groups:
            gdir = find_container_by_id(rootfs / GROUP_CONTAINERS, gid)
            if gdir is not None:
                n, b = zip_tree(z, gdir, f"group/{gid}")
                total_files += n
                total_bytes += b
                found_groups.append(gid)
    print(f"backup: {bid} -> {out_zip} ({total_files} files, {total_bytes / (1024*1024):.2f} MiB, groups={found_groups})")


def ensure_container(base_dir: Path, identifier: str, content_class: int) -> Path:
    existing = find_container_by_id(base_dir, identifier)
    if existing is not None:
        return existing
    cdir = base_dir / str(uuid.uuid4()).upper()
    cdir.mkdir(parents=True, exist_ok=True)
    meta = {
        "MCMMetadataContentClass": content_class,
        "MCMMetadataIdentifier": identifier,
        "MCMMetadataInfo": {},
        "MCMMetadataSchemaVersion": 2,
        "MCMMetadataUUID": cdir.name,
        "MCMMetadataUserManagedAssetsDirName": "",
    }
    (cdir / CONTAINER_META).write_bytes(plistlib.dumps(meta, fmt=plistlib.FMT_BINARY))
    for sub in ("Documents", "Library/Caches", "Library/Preferences", "tmp"):
        (cdir / sub).mkdir(parents=True, exist_ok=True)
    return cdir


def chown_mobile(path: Path) -> None:
    if os.geteuid() != 0:
        return
    for root, dirs, files in os.walk(path):
        os.lchown(root, MOBILE_UID, MOBILE_GID)
        for d in dirs:
            os.lchown(os.path.join(root, d), MOBILE_UID, MOBILE_GID)
        for f in files:
            os.lchown(os.path.join(root, f), MOBILE_UID, MOBILE_GID)


def restore_state(rootfs: Path, bid: str, state_zip: Path) -> None:
    data_dir = ensure_container(rootfs / DATA_CONTAINERS, bid, content_class=2)
    touched = [data_dir]
    files_restored = 0
    with zipfile.ZipFile(state_zip, "r") as z:
        for info in z.infolist():
            parts = [p for p in info.filename.split("/") if p]
            if not parts or ".." in parts:
                continue
            if parts[0] == "data":
                rel = parts[1:]
                target_root = data_dir
            elif parts[0] == "group" and len(parts) >= 3:
                gid = parts[1]
                rel = parts[2:]
                target_root = ensure_container(rootfs / GROUP_CONTAINERS, gid, content_class=7)
                if target_root not in touched:
                    touched.append(target_root)
            else:
                continue
            if not rel:
                continue
            out = target_root.joinpath(*rel)
            if info.is_dir():
                out.mkdir(parents=True, exist_ok=True)
                continue
            out.parent.mkdir(parents=True, exist_ok=True)
            mode = (info.external_attr >> 16) if info.create_system == 3 else 0
            data = z.read(info)
            if stat.S_ISLNK(mode):
                if out.exists() or out.is_symlink():
                    out.unlink()
                os.symlink(data.decode("utf-8"), out)
            else:
                out.write_bytes(data)
                os.chmod(out, (mode & 0o777) or 0o644)
            files_restored += 1
    for d in touched:
        (d / "tmp").mkdir(exist_ok=True)
        chown_mobile(d)
    print(f"restore: {bid} <- {state_zip} ({files_restored} files across {len(touched)} container(s))")


def cmd_restore(args: argparse.Namespace) -> None:
    restore_state(Path(args.rootfs), args.bundle_id, Path(args.state))


def cmd_install(args: argparse.Namespace) -> None:
    rootfs = Path(args.rootfs)
    dest_rel = args.dest.lstrip("/")
    dest_dir = rootfs / dest_rel
    dest_dir.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="ugg-install-") as tmp:
        app_dir = unpack_ipa(Path(args.ipa), Path(tmp))
        info = plistlib.loads((app_dir / "Info.plist").read_bytes())
        bid = info.get("CFBundleIdentifier", "?")
        if not args.no_sign:
            signer = find_signer()
            extra = Path(args.entitlements) if args.entitlements else None
            signed, failed, how = sign_bundle(signer, app_dir, team=args.team, extra_ents=extra)
            print(f"install: signed {signed} Mach-Os ({failed} failed, entitlements={how})")
        final_app = dest_dir / app_dir.name
        if final_app.exists():
            shutil.rmtree(final_app)
        shutil.copytree(app_dir, final_app, symlinks=True)
        print(f"install: {bid} -> {final_app}")
        if args.state:
            restore_state(rootfs, bid, Path(args.state))


def cmd_list(args: argparse.Namespace) -> None:
    rootfs = Path(args.rootfs)
    base = rootfs / DATA_CONTAINERS
    if not base.is_dir():
        print("No data containers directory found.")
        return
    rows = []
    for entry in sorted(base.iterdir()):
        meta = entry / CONTAINER_META
        if meta.is_file():
            try:
                d = plistlib.loads(meta.read_bytes())
                rows.append((d.get("MCMMetadataIdentifier", "?"), entry.name))
            except Exception:
                continue
    for bid, uid in sorted(rows):
        print(f"{bid}\t{uid}")


def main() -> None:
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = p.add_subparsers(dest="cmd", required=True)

    pi = sub.add_parser("inspect", help="Inspect an IPA's arm64 Mach-O, signature, minOS & entitlements")
    pi.add_argument("ipa")
    pi.set_defaults(func=cmd_inspect)

    pp = sub.add_parser("presign", help="Ad-hoc sign an IPA with entitlements and repack")
    pp.add_argument("ipa")
    pp.add_argument("out")
    pp.add_argument("--team", default="UGGSIDELOD")
    pp.add_argument("--entitlements", default=None)
    pp.set_defaults(func=cmd_presign)

    pin = sub.add_parser("install", help="Unpack, ad-hoc sign with entitlements, and install into mounted rootfs")
    pin.add_argument("rootfs")
    pin.add_argument("ipa")
    pin.add_argument("--dest", default="/Applications")
    pin.add_argument("--team", default="UGGSIDELOD")
    pin.add_argument("--entitlements", default=None)
    pin.add_argument("--state", default=None, help="Optional state.zip to restore after install")
    pin.add_argument("--no-sign", action="store_true")
    pin.set_defaults(func=cmd_install)

    pb = sub.add_parser("backup", help="Backup an app's Data + AppGroup containers from mounted rootfs to zip")
    pb.add_argument("rootfs")
    pb.add_argument("bundle_id")
    pb.add_argument("out")
    pb.set_defaults(func=cmd_backup)

    pr = sub.add_parser("restore", help="Restore an app's Data + AppGroup containers from zip into mounted rootfs")
    pr.add_argument("rootfs")
    pr.add_argument("bundle_id")
    pr.add_argument("state")
    pr.set_defaults(func=cmd_restore)

    pl = sub.add_parser("list", help="List app data containers on mounted rootfs")
    pl.add_argument("rootfs")
    pl.set_defaults(func=cmd_list)

    args = p.parse_args()
    args.func(args)


if __name__ == "__main__":
    main()
