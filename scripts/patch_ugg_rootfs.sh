#!/usr/bin/env bash
# Apply ugg-specific rootfs fixes to a mounted 16 GiB HFS+ iOS 16.7.16 rootfs:
#   1. Creates /System/Volumes/VM (required for XNU macOS-config swapfile0 on 640 MiB RAM)
#   2. Seeds com.apple.migration.plist (LastSystemVersion=20H392) to skip the DataMigrator hang
#   3. Optional --wallpapers: converts stock .HEIC wallpapers -> lossless .png (requires heif-convert)
#   4. Optional --ipa FILE: installs an ARM64 UIKit .ipa into /Applications/ and clears LS .csstore
#   5. Optional --gpu-gles-dir DIR: installs CI-built libsantoni-eagl.dylib + libsantoni-ui-loader.dylib
#      into /usr/local/lib/santoni-gpu-ui/<sha256>/, creates the stable loader symlink for SpringBoard
#      CoreImage CPU injection, and wires DYLD_INSERT_LIBRARIES in com.apple.backboardd.plist
#   6. Optional --disable-gpu: restores com.apple.backboardd.plist from backup (clean CPU fallback)
#   7. Optional --metal-dir DIR: installs libugg.air.dylib, libugg.metal.dylib, libugg.metal-loader.dylib,
#      and ugg_metal_test into /usr/local/lib/ugg-metal/ and /usr/local/bin/
#   8. Optional --ipa-installer-dir DIR: installs ipainstall, com.ugg.apps.plist, and IPAInstaller.app
#   9. Optional --store-dir DIR: installs libugg.store.dylib, ugg_store_test, and /usr/local/etc/ugg-storefront
#  10. Optional --ipa-state FILE.zip: restores saved Data + AppGroup container zip alongside --ipa
#
# Usage:
#   sudo bash scripts/patch_ugg_rootfs.sh /mnt/iosroot [--wallpapers] [--ipa APP.ipa [--ipa-state STATE.zip]]
#                                         [--gpu-gles-dir DIR | --disable-gpu] [--metal-dir DIR]
#                                         [--ipa-installer-dir DIR] [--store-dir DIR]
set -euo pipefail

[[ $# -ge 1 ]] || { echo "Usage: $0 MOUNTED_ROOT [--wallpapers] [--ipa APP.ipa [--ipa-state STATE.zip]] [--gpu-gles-dir DIR | --disable-gpu] [--metal-dir DIR] [--ipa-installer-dir DIR] [--store-dir DIR]" >&2; exit 2; }
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
UGG_REPO="$(cd "$SCRIPT_DIR/.." && pwd)"
ROOT="$(realpath "$1")"; shift
DO_WALLPAPERS=0
IPA_PATH=""
IPA_STATE=""
GPU_GLES_DIR=""
METAL_DIR=""
IPA_INSTALLER_DIR=""
STORE_DIR=""
DISABLE_GPU=0

while [[ $# -gt 0 ]]; do
    case "$1" in
        --wallpapers)        DO_WALLPAPERS=1; shift ;;
        --ipa)               IPA_PATH="$(realpath "$2")"; shift 2 ;;
        --ipa-state)         IPA_STATE="$(realpath "$2")"; shift 2 ;;
        --gpu-gles-dir)      GPU_GLES_DIR="$(realpath "$2")"; shift 2 ;;
        --metal-dir)         METAL_DIR="$(realpath "$2")"; shift 2 ;;
        --ipa-installer-dir) IPA_INSTALLER_DIR="$(realpath "$2")"; shift 2 ;;
        --store-dir)         STORE_DIR="$(realpath "$2")"; shift 2 ;;
        --disable-gpu)       DISABLE_GPU=1; shift ;;
        *) echo "Unknown arg: $1" >&2; exit 2 ;;
    esac
done

[[ -d "$ROOT/System/Library/xpc" ]] || { echo "Error: $ROOT does not look like an iOS rootfs" >&2; exit 1; }
if [[ -n "$GPU_GLES_DIR" && "$DISABLE_GPU" -eq 1 ]]; then
    echo "Error: --gpu-gles-dir and --disable-gpu cannot be combined" >&2
    exit 2
fi

python3 - "$ROOT" << 'PYEOF'
import os, plistlib, sys
root = sys.argv[1]

# 1. Swap directories: macOS-config XNU hardcodes /System/Volumes/VM/swapfile
for rel in ("System/Volumes", "System/Volumes/VM", "private/var/vm"):
    d = os.path.join(root, rel)
    os.makedirs(d, exist_ok=True)
    os.chown(d, 0, 0)
    os.chmod(d, 0o755)
print("Ensured /System/Volumes/VM and /private/var/vm (0:0 0755)")

# 2. Seed com.apple.migration.plist so first-boot DataMigrator doesn't hang at 95-99%
pref_dir = os.path.join(root, "private/var/mobile/Library/Preferences")
os.makedirs(pref_dir, exist_ok=True)
os.chown(pref_dir, 501, 501)
mig = os.path.join(pref_dir, "com.apple.migration.plist")
data = plistlib.load(open(mig, "rb")) if os.path.exists(mig) else {}
data["LastSystemVersion"] = "20H392"
data["DMUserDataDisposition"] = {"SyntheticDidUpgrade": False, "buildVersion": "20H392"}
with open(mig, "wb") as f:
    plistlib.dump(data, f, fmt=plistlib.FMT_BINARY)
os.chown(mig, 501, 501)
os.chmod(mig, 0o600)
sentinel = os.path.join(root, "private/var/datamigrator/migrate")
if os.path.exists(sentinel):
    os.remove(sentinel)
print("Seeded com.apple.migration.plist (LastSystemVersion=20H392)")

# 2b. Seed com.apple.purplebuddy.plist to auto-skip Apple Setup (Setup.app)
for pb_dir, uid in (
    (os.path.join(root, "private/var/mobile/Library/Preferences"), 501),
    (os.path.join(root, "private/var/root/Library/Preferences"), 0),
):
    os.makedirs(pb_dir, exist_ok=True)
    os.chown(pb_dir, uid, uid)
    pb = os.path.join(pb_dir, "com.apple.purplebuddy.plist")
    pdata = plistlib.load(open(pb, "rb")) if os.path.exists(pb) else {}
    pdata["SetupDone"] = True
    pdata["SetupFinishedAllSteps"] = True
    pdata["SetupVersion"] = 19
    pdata["SetupLastExit"] = "20H392"
    pdata["UserChoseLanguage"] = True
    with open(pb, "wb") as f:
        plistlib.dump(pdata, f, fmt=plistlib.FMT_BINARY)
    os.chown(pb, uid, uid)
    os.chmod(pb, 0o600)
print("Seeded com.apple.purplebuddy.plist (SetupDone=True)")

# 2c. Ensure MobileGestalt cache directory is writable so MobileGestaltHelper can regenerate it cleanly
mg_dir = os.path.join(
    root,
    "private/var/containers/Shared/SystemGroup/systemgroup.com.apple.mobilegestaltcache/Library/Caches",
)
os.makedirs(mg_dir, exist_ok=True)
os.chmod(mg_dir, 0o777)
print("Ensured mobilegestaltcache/Library/Caches writable (0777):", os.listdir(mg_dir))

# 2d. Disable verified crash-looping / high-overhead non-applicable daemons idempotently
DISABLED_DAEMONS = (
    "com.apple.lskdd.plist",
    "com.apple.fairplayd.H2.plist",
    "com.apple.fairplaydeviceidentityd.plist",
    "com.apple.wifip2pd.plist",
    "com.apple.voicemail.vmd.plist",
    "com.apple.sirittsd.plist",
    "com.apple.siriactionsd.plist",
    "com.apple.siriinferenced.plist",
    "com.apple.siriknowledged.plist",
    "com.apple.DumpBasebandCrash.plist",
    "com.apple.OTACrashCopier.plist",
    "com.apple.ProxiedCrashCopier.ProxyingDevice.plist",
    "com.apple.analyticsd.plist",
    "com.apple.osanalytics.osanalyticshelper.plist",
    "com.apple.rtcreportingd.plist",
    "com.apple.signpost.signpost_reporter.plist",
    "com.apple.crash_mover.plist",
    "com.apple.crashreportcopymobile.plist",
    "com.apple.hangreporter.plist",
    "com.apple.mediaanalysisd.plist",
    "com.apple.mediaanalysisd.service.plist",
    "com.apple.photoanalysisd.plist",
    "com.apple.triald.plist",
    "com.apple.wifianalyticsd.plist",
)
ld_dir = os.path.join(root, "System/Library/LaunchDaemons")
xpc_cache_path = os.path.join(root, "System/Library/xpc/launchd.plist")
xpc_cache = None
if os.path.isfile(xpc_cache_path):
    xpc_bak = xpc_cache_path + ".ugg-cpu.orig"
    if not os.path.exists(xpc_bak):
        import shutil
        shutil.copy2(xpc_cache_path, xpc_bak)
    xpc_cache = plistlib.load(open(xpc_cache_path, "rb"))

disabled_db_dir = os.path.join(root, "private/var/db/com.apple.xpc.launchd")
os.makedirs(disabled_db_dir, exist_ok=True)
os.chown(disabled_db_dir, 0, 0)
disabled_db_path = os.path.join(disabled_db_dir, "disabled.plist")
disabled_db = plistlib.load(open(disabled_db_path, "rb")) if os.path.isfile(disabled_db_path) else {}

trimmed = 0
xpc_daemons = xpc_cache.get("LaunchDaemons") if isinstance(xpc_cache, dict) else None
for name in DISABLED_DAEMONS:
    p = os.path.join(ld_dir, name)
    label = None
    if os.path.isfile(p):
        bak = p + ".ugg-cpu.orig"
        if not os.path.exists(bak):
            import shutil
            shutil.copy2(p, bak)
        st = os.stat(p)
        d = plistlib.load(open(p, "rb"))
        label = d.get("Label")
        if d.get("Disabled") is not True:
            d["Disabled"] = True
            with open(p, "wb") as f:
                plistlib.dump(d, f, fmt=plistlib.FMT_BINARY)
            os.chown(p, st.st_uid, st.st_gid)
            os.chmod(p, st.st_mode & 0o7777)
            trimmed += 1
    ios_key = f"/System/Library/LaunchDaemons/{name}"
    if isinstance(xpc_daemons, dict) and isinstance(xpc_daemons.get(ios_key), dict):
        if xpc_daemons[ios_key].get("Disabled") is not True:
            xpc_daemons[ios_key]["Disabled"] = True
            trimmed += 1
    if not label:
        label = name[:-6] if name.endswith(".plist") else name
    if disabled_db.get(label) is not True:
        disabled_db[label] = True
        trimmed += 1

if isinstance(xpc_cache, dict) and trimmed:
    with open(xpc_cache_path, "wb") as f:
        plistlib.dump(xpc_cache, f, fmt=plistlib.FMT_BINARY)
    os.chown(xpc_cache_path, 0, 0)
    os.chmod(xpc_cache_path, 0o644)

with open(disabled_db_path, "wb") as f:
    plistlib.dump(disabled_db, f, fmt=plistlib.FMT_BINARY)
os.chown(disabled_db_path, 0, 0)
os.chmod(disabled_db_path, 0o644)
print(f"Disabled {len(DISABLED_DAEMONS)} unused/crash-looping LaunchDaemons ({trimmed} updates)")
PYEOF

if [[ "$DO_WALLPAPERS" -eq 1 ]]; then
    command -v heif-convert >/dev/null || { echo "Error: heif-convert not found (install libheif-examples + libheif-plugin-libde265)" >&2; exit 1; }
    python3 - "$ROOT" << 'PYEOF'
import glob, os, plistlib, shutil, subprocess, sys
root = sys.argv[1]
wdir = os.path.join(root, "Library/Wallpaper/Collections")
heics = [os.path.join(r, fn) for r, _, fs in os.walk(wdir) for fn in fs if fn.lower().endswith(".heic")]
ok = 0
for heic in sorted(heics):
    png = os.path.splitext(heic)[0] + ".png"
    if not os.path.exists(png):
        tmp = "/tmp/_ugg_wp.png"
        for f in glob.glob("/tmp/_ugg_wp*.png"): os.remove(f)
        subprocess.run(["heif-convert", heic, tmp], capture_output=True)
        chosen = tmp if os.path.exists(tmp) else (sorted(glob.glob("/tmp/_ugg_wp*.png")) or [None])[0]
        if chosen:
            shutil.copy2(chosen, png)
            os.chown(png, 0, 0)
            os.chmod(png, 0o644)
            ok += 1
        for f in glob.glob("/tmp/_ugg_wp*.png"): os.remove(f)
    else:
        ok += 1
edited = 0
for r, _, fs in os.walk(wdir):
    for fn in fs:
        if fn == "main.caml":
            p = os.path.join(r, fn)
            txt = open(p, "r", encoding="utf-8", errors="replace").read()
            if '.HEIC"' in txt or '.heic"' in txt:
                st = os.stat(p)
                open(p, "w", encoding="utf-8").write(txt.replace('.HEIC"', '.png"').replace('.heic"', '.png"'))
                os.chown(p, st.st_uid, st.st_gid)
                os.chmod(p, st.st_mode & 0o7777)
                edited += 1

# Native 720x1280 @2x (360w-640h@2x~iphone) does not match 375w-812h@3x~iphone,
# causing WKDefaultWallpaperManager to reject 7400 (iOS 16) and fall back to 400 (Solid Black).
# Mark the 375w-812h@3x~iphone variant of each wallpaper as logicalScreenClass='any'
# so WallpaperKit loads exactly one matching bundle per wallpaper on 720p native displays.
sc_fixed = 0
for p in sorted(glob.glob(os.path.join(wdir, "**/Wallpaper.plist"), recursive=True)):
    if "-375w-812h@3x~iphone.wallpaper/" not in p:
        continue
    st = os.stat(p)
    d = plistlib.load(open(p, "rb"))
    if d.get("logicalScreenClass") != "any":
        d["logicalScreenClass"] = "any"
        with open(p, "wb") as f:
            plistlib.dump(d, f, fmt=plistlib.FMT_BINARY)
        os.chown(p, st.st_uid, st.st_gid)
        os.chmod(p, st.st_mode & 0o7777)
        sc_fixed += 1

# Clear stale PosterBoard / PaperBoard caches (e.g. baked Solid Black 400 snapshots)
cleared = []
for rel in (
    "private/var/mobile/Library/Application Support/PRBPosterExtensionDataStore",
    "private/var/mobile/Library/Preferences/com.apple.PosterBoard.plist",
    "private/var/mobile/Library/Caches/MappedImageCache/Wallpaper",
    "private/var/mobile/Library/Caches/com.apple.springboard/WallpaperColorBoxesCache",
    "private/var/mobile/Library/DuetExpertCenter/PosterConfigurationCache",
    "private/var/mobile/Library/DuetExpertCenter/PosterDescriptorCache",
):
    p = os.path.join(root, rel)
    if os.path.isdir(p):
        shutil.rmtree(p)
        cleared.append(rel)
    elif os.path.exists(p):
        os.remove(p)
        cleared.append(rel)
for p in glob.glob(os.path.join(root, "private/var/containers/Data/System/*/Library/Caches/com.apple.PaperBoardUI")):
    shutil.rmtree(p)
    cleared.append(os.path.relpath(p, root))
sb_plist = os.path.join(root, "private/var/mobile/Library/Preferences/com.apple.springboard.plist")
if os.path.exists(sb_plist):
    st = os.stat(sb_plist)
    sb = plistlib.load(open(sb_plist, "rb"))
    changed = False
    for k in ("SBLockScreenWallpapers", "SBHomeScreenWallpapers"):
        if k in sb:
            del sb[k]
            changed = True
    if changed:
        with open(sb_plist, "wb") as f:
            plistlib.dump(sb, f, fmt=plistlib.FMT_BINARY)
        os.chown(sb_plist, st.st_uid, st.st_gid)
        os.chmod(sb_plist, st.st_mode & 0o7777)

print(f"Wallpapers: {ok}/{len(heics)} HEIC->PNG, {edited} main.caml, {sc_fixed} logicalScreenClass->any, cleared {len(cleared)} stale caches")
PYEOF
fi

if [[ -n "$IPA_PATH" ]]; then
    python3 - "$ROOT" "$IPA_PATH" << 'PYEOF'
import glob, os, plistlib, shutil, struct, sys, zipfile
root, ipa = sys.argv[1], sys.argv[2]
with zipfile.ZipFile(ipa) as z:
    apps = sorted(set(n.split("/")[1] for n in z.namelist() if n.startswith("Payload/") and ".app/" in n))
    if not apps:
        sys.exit("Error: no Payload/*.app found inside IPA")
    app_name = apps[0]
    prefix = f"Payload/{app_name}/"
    dst_app = os.path.join(root, "Applications", app_name)
    if os.path.exists(dst_app):
        shutil.rmtree(dst_app)
    for info in z.infolist():
        if not info.filename.startswith(prefix):
            continue
        rel = info.filename[len(prefix):]
        if not rel:
            continue
        target = os.path.join(dst_app, rel)
        if info.is_dir():
            os.makedirs(target, exist_ok=True)
        else:
            os.makedirs(os.path.dirname(target), exist_ok=True)
            with z.open(info) as s, open(target, "wb") as d:
                shutil.copyfileobj(s, d)

# Set ownership and executable bit on all Mach-O binaries
for r, _, fs in os.walk(dst_app):
    os.chown(r, 0, 0)
    os.chmod(r, 0o755)
    for fn in fs:
        p = os.path.join(r, fn)
        os.chown(p, 0, 0)
        is_macho = False
        try:
            with open(p, "rb") as f:
                hdr = f.read(4)
            if len(hdr) == 4 and struct.unpack("<I", hdr)[0] in (0xfeedfacf, 0xcafebabe, 0xbebafeca):
                is_macho = True
        except OSError:
            pass
        os.chmod(p, 0o755 if is_macho else 0o644)

# Clear LaunchServices .csstore cache so lsd discovers the new app without wiping installd containers
for f in glob.glob(os.path.join(root, "private/var/**/*.csstore"), recursive=True):
    os.remove(f)
    print("Cleared LS cache:", os.path.relpath(f, root))
print(f"Installed /Applications/{app_name} from {os.path.basename(ipa)}")
PYEOF
    # If ugg-adhoc-sign is built, re-sign the installed bundle with entitlements (AppGroup/Keychain/iCloud)
    if [[ -f "$UGG_REPO/tools/ugg-ipa/ugg_ipa_tool.py" ]]; then
        SIGN_EXTRA=()
        [[ -n "$IPA_STATE" ]] && SIGN_EXTRA=(--state "$IPA_STATE")
        if python3 "$UGG_REPO/tools/ugg-ipa/ugg_ipa_tool.py" install "$ROOT" "$IPA_PATH" "${SIGN_EXTRA[@]}" 2>/dev/null; then
            echo "Ad-hoc signed IPA with entitlements via tools/ugg-ipa/ugg_ipa_tool.py"
        else
            echo "Note: ugg-adhoc-sign not built yet; IPA installed unsigned (run bash tools/ugg-ipa/mk-host.sh for entitlement signing)"
        fi
    fi
fi

if [[ -n "$GPU_GLES_DIR" ]]; then
    python3 - "$ROOT" "$GPU_GLES_DIR" << 'PYEOF'
import hashlib, os, plistlib, shutil, sys
root, gdir = sys.argv[1], sys.argv[2]
eagl_src = os.path.join(gdir, "libsantoni-eagl.dylib")
loader_src = os.path.join(gdir, "libsantoni-ui-loader.dylib")
for p in (eagl_src, loader_src):
    if not os.path.isfile(p):
        sys.exit(f"Error: missing {p} (download santoni-graphics-gles-* artifact from GitHub Actions)")

def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()

eagl_sha = sha256(eagl_src)
loader_sha = sha256(loader_src)

# Verify the loader embeds the exact content-addressed EAGL path
expected_ref = f"/usr/local/lib/santoni-gpu-ui/{eagl_sha}/libsantoni-eagl.dylib".encode("ascii")
if expected_ref not in open(loader_src, "rb").read():
    sys.exit("Error: libsantoni-ui-loader.dylib does not reference the matching libsantoni-eagl.dylib SHA-256")

base = os.path.join(root, "usr/local/lib/santoni-gpu-ui")
for d in (
    os.path.join(root, "usr/local"),
    os.path.join(root, "usr/local/lib"),
    base,
    os.path.join(base, eagl_sha),
    os.path.join(base, loader_sha),
):
    os.makedirs(d, exist_ok=True)
    os.chown(d, 0, 0)
    os.chmod(d, 0o755)

eagl_dst = os.path.join(base, eagl_sha, "libsantoni-eagl.dylib")
loader_dst = os.path.join(base, loader_sha, "libsantoni-ui-loader.dylib")
shutil.copy2(eagl_src, eagl_dst)
shutil.copy2(loader_src, loader_dst)
for dst in (eagl_dst, loader_dst):
    os.chown(dst, 0, 0)
    os.chmod(dst, 0o755)

# Stable symlink used by 0232 kern_exec.c to inject CoreImage CPU hook into SpringBoard
stable_link = os.path.join(base, "libsantoni-ui-loader.dylib")
if os.path.lexists(stable_link):
    os.unlink(stable_link)
os.symlink(f"{loader_sha}/libsantoni-ui-loader.dylib", stable_link)

loader_ios_path = f"/usr/local/lib/santoni-gpu-ui/{loader_sha}/libsantoni-ui-loader.dylib"

# Update backboardd launchd plist(s) cleanly (keep .orig backup for --disable-gpu)
plist_candidates = [
    os.path.join(root, "System/Library/LaunchDaemons/com.apple.backboardd.plist"),
    os.path.join(root, "System/Library/xpc/launchd.plist"),
]
updated = 0
for p in plist_candidates:
    if not os.path.isfile(p):
        continue
    bak = p + ".ugg-cpu.orig"
    if not os.path.exists(bak):
        shutil.copy2(p, bak)
    data = plistlib.load(open(p, "rb"))
    changed = False
    if p.endswith("com.apple.backboardd.plist"):
        env = dict(data.get("EnvironmentVariables") or {})
        env["DYLD_INSERT_LIBRARIES"] = loader_ios_path
        data["EnvironmentVariables"] = env
        changed = True
    elif p.endswith("launchd.plist"):
        daemons = data.get("LaunchDaemons")
        if isinstance(daemons, dict):
            bb = daemons.get("/System/Library/LaunchDaemons/com.apple.backboardd.plist")
            if isinstance(bb, dict):
                env = dict(bb.get("EnvironmentVariables") or {})
                env["DYLD_INSERT_LIBRARIES"] = loader_ios_path
                bb["EnvironmentVariables"] = env
                changed = True
    if changed:
        with open(p, "wb") as f:
            plistlib.dump(data, f, fmt=plistlib.FMT_BINARY)
        os.chown(p, 0, 0)
        os.chmod(p, 0o644)
        updated += 1
        print(f"Wired DYLD_INSERT_LIBRARIES -> {loader_ios_path} in {os.path.relpath(p, root)}")

print(f"Installed GPU GLES/EAGL stack: EAGL={eagl_sha[:12]} Loader={loader_sha[:12]} (updated {updated} plist(s))")
PYEOF
fi

if [[ "$DISABLE_GPU" -eq 1 ]]; then
    python3 - "$ROOT" << 'PYEOF'
import os, shutil, sys
root = sys.argv[1]
for rel in (
    "System/Library/LaunchDaemons/com.apple.backboardd.plist",
    "System/Library/xpc/launchd.plist",
):
    p = os.path.join(root, rel)
    bak = p + ".ugg-cpu.orig"
    if os.path.isfile(bak):
        shutil.copy2(bak, p)
        os.chown(p, 0, 0)
        os.chmod(p, 0o644)
        print(f"Restored {rel} from {os.path.basename(bak)}")
PYEOF
fi

if [[ -n "$METAL_DIR" ]]; then
    install -d -o 0 -g 0 -m 0755 "$ROOT/usr/local/lib/ugg-metal" "$ROOT/usr/local/bin" "$ROOT/usr/local/etc"
    for f in libugg.air.dylib libugg.metal.dylib libugg.metal-loader.dylib; do
        if [[ -f "$METAL_DIR/$f" ]]; then
            install -o 0 -g 0 -m 0755 "$METAL_DIR/$f" "$ROOT/usr/local/lib/ugg-metal/$f"
            echo "Installed /usr/local/lib/ugg-metal/$f"
        fi
    done
    if [[ -f "$METAL_DIR/ugg_metal_test" ]]; then
        install -o 0 -g 0 -m 0755 "$METAL_DIR/ugg_metal_test" "$ROOT/usr/local/bin/ugg_metal_test"
        echo "Installed /usr/local/bin/ugg_metal_test"
    fi
    if [[ ! -f "$ROOT/usr/local/etc/ugg-metal-apps" ]]; then
        printf '# Bundle IDs allowed to use UggMetalDevice (* = all installed apps; -ID excludes)\n*\n' > "$ROOT/usr/local/etc/ugg-metal-apps"
        chown 0:0 "$ROOT/usr/local/etc/ugg-metal-apps"
        chmod 0644 "$ROOT/usr/local/etc/ugg-metal-apps"
    fi
fi

if [[ -n "$IPA_INSTALLER_DIR" ]]; then
    install -d -o 0 -g 0 -m 0755 "$ROOT/usr/local/bin" "$ROOT/usr/local/share/ugg-apps" "$ROOT/Library/LaunchDaemons"
    install -d -o 501 -g 501 -m 0755 "$ROOT/private/var/mobile/Library/UggInstall/queue" "$ROOT/private/var/mobile/Library/UggInstall/results"
    if [[ -f "$IPA_INSTALLER_DIR/ipainstall" ]]; then
        install -o 0 -g 0 -m 0755 "$IPA_INSTALLER_DIR/ipainstall" "$ROOT/usr/local/bin/ipainstall"
        echo "Installed /usr/local/bin/ipainstall"
    fi
    if [[ -f "$IPA_INSTALLER_DIR/com.ugg.apps.plist" ]]; then
        install -o 0 -g 0 -m 0644 "$IPA_INSTALLER_DIR/com.ugg.apps.plist" "$ROOT/Library/LaunchDaemons/com.ugg.apps.plist"
        echo "Installed /Library/LaunchDaemons/com.ugg.apps.plist"
    fi
    if [[ -d "$IPA_INSTALLER_DIR/IPAInstaller.app" ]]; then
        rm -rf "$ROOT/usr/local/share/ugg-apps/IPAInstaller.app" "$ROOT/Applications/IPAInstaller.app"
        cp -a "$IPA_INSTALLER_DIR/IPAInstaller.app" "$ROOT/usr/local/share/ugg-apps/IPAInstaller.app"
        cp -a "$IPA_INSTALLER_DIR/IPAInstaller.app" "$ROOT/Applications/IPAInstaller.app"
        chown -R 0:0 "$ROOT/usr/local/share/ugg-apps/IPAInstaller.app" "$ROOT/Applications/IPAInstaller.app"
        rm -f "$ROOT"/private/var/mobile/Library/Caches/com.apple.LaunchServices*.csstore 2>/dev/null || true
        echo "Installed /usr/local/share/ugg-apps/IPAInstaller.app and /Applications/IPAInstaller.app"
    fi
fi

if [[ -n "$STORE_DIR" ]]; then
    install -d -o 0 -g 0 -m 0755 "$ROOT/usr/local/lib/ugg-store" "$ROOT/usr/local/bin" "$ROOT/usr/local/etc"
    if [[ -f "$STORE_DIR/libugg.store.dylib" ]]; then
        install -o 0 -g 0 -m 0755 "$STORE_DIR/libugg.store.dylib" "$ROOT/usr/local/lib/ugg-store/libugg.store.dylib"
        echo "Installed /usr/local/lib/ugg-store/libugg.store.dylib"
    fi
    if [[ -f "$STORE_DIR/ugg_store_test" ]]; then
        install -o 0 -g 0 -m 0755 "$STORE_DIR/ugg_store_test" "$ROOT/usr/local/bin/ugg_store_test"
        echo "Installed /usr/local/bin/ugg_store_test"
    fi
    if [[ ! -f "$ROOT/usr/local/etc/ugg-storefront" ]]; then
        printf '# Apple Storefront ID for AppStore/appstored (default US 143441-1,29)\n143441-1,29\n' > "$ROOT/usr/local/etc/ugg-storefront"
        chown 0:0 "$ROOT/usr/local/etc/ugg-storefront"
        chmod 0644 "$ROOT/usr/local/etc/ugg-storefront"
    fi
fi

echo "Done! Unmount cleanly and run: fsck.hfsplus -f -y <iosroot.img>"
