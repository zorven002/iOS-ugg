#!/usr/bin/env bash
# Apply ugg-specific rootfs fixes to a mounted 16 GiB HFS+ iOS 16.7.16 rootfs:
#   1. Creates /System/Volumes/VM (required for XNU macOS-config swapfile0 on 640 MiB RAM)
#   2. Seeds com.apple.migration.plist (LastSystemVersion=20H392) to skip the DataMigrator hang
#   3. Optional --wallpapers: converts stock .HEIC wallpapers -> lossless .png (requires heif-convert)
#   4. Optional --ipa FILE: installs an ARM64 UIKit .ipa into /Applications/ and clears LS .csstore
#
# Usage:
#   sudo bash scripts/patch_ugg_rootfs.sh /mnt/iosroot [--wallpapers] [--ipa /path/to/app.ipa]
set -euo pipefail

[[ $# -ge 1 ]] || { echo "Usage: $0 MOUNTED_ROOT [--wallpapers] [--ipa APP.ipa]" >&2; exit 2; }
ROOT="$(realpath "$1")"; shift
DO_WALLPAPERS=0
IPA_PATH=""

while [[ $# -gt 0 ]]; do
    case "$1" in
        --wallpapers) DO_WALLPAPERS=1; shift ;;
        --ipa)        IPA_PATH="$(realpath "$2")"; shift 2 ;;
        *) echo "Unknown arg: $1" >&2; exit 2 ;;
    esac
done

[[ -d "$ROOT/System/Library/xpc" ]] || { echo "Error: $ROOT does not look like an iOS rootfs" >&2; exit 1; }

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
PYEOF

if [[ "$DO_WALLPAPERS" -eq 1 ]]; then
    command -v heif-convert >/dev/null || { echo "Error: heif-convert not found (install libheif-examples + libheif-plugin-libde265)" >&2; exit 1; }
    python3 - "$ROOT" << 'PYEOF'
import glob, os, shutil, subprocess, sys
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
print(f"Wallpapers: converted {ok}/{len(heics)} HEIC->PNG, updated {edited} main.caml files")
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
fi

echo "Done! Unmount cleanly and run: fsck.hfsplus -f -y <iosroot.img>"
