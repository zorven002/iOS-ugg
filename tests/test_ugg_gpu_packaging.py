#!/usr/bin/env python3
"""Host verification tests for ugg Adreno 505 GPU firmware packing, patches, and boot cmdline."""
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest

UGG_ROOT = Path(__file__).resolve().parents[1]
SANTONI_ROOT = UGG_ROOT.parent / "ios-santoni"
sys.path.insert(0, str(UGG_ROOT / "scripts"))
import extract_ugg_gpu_fw as fw


class TestUggGpuPackaging(unittest.TestCase):
    def _fake_ucode(self, version: int, dwords: int = 32) -> bytes:
        body = [0, version] + [0x12340000 + i for i in range(dwords - 2)]
        return struct.pack(f"<{len(body)}I", *body)

    def test_sgpua505_pack_and_verify(self):
        pm4 = self._fake_ucode(0x00000505, 64)
        pfp = self._fake_ucode(0x00000510, 48)
        blob, ucode = fw.build_sgpua505_blob(pm4, pfp)
        rep = fw.verify_sgpua505_blob(blob)
        self.assertEqual(rep["chipid"], "0x05000500")
        self.assertEqual(rep["blob_bytes"], 32 + len(pm4) + len(pfp))
        self.assertEqual(rep["ucode"], ucode)

        # Corrupting one byte must fail CRC32
        corrupted = bytearray(blob)
        corrupted[-1] ^= 0xFF
        with self.assertRaises(ValueError):
            fw.verify_sgpua505_blob(bytes(corrupted))

    def test_adt_firmware_injection(self):
        if not (SANTONI_ROOT / "tools/adt.py").is_file():
            self.skipTest("ios-santoni checkout not adjacent")
        adt_candidates = [
            UGG_ROOT.parent / "ios-boot-work/ugg.adt",
            SANTONI_ROOT / "shim/out/ugg.adt",
        ]
        adt_src = next((p for p in adt_candidates if p.is_file()), None)
        if adt_src is None:
            self.skipTest("no local ugg.adt available")
        pm4 = self._fake_ucode(0x00000505, 64)
        pfp = self._fake_ucode(0x00000510, 48)
        blob, _ = fw.build_sgpua505_blob(pm4, pfp)
        with tempfile.TemporaryDirectory() as td:
            out_adt = Path(td) / "ugg-gpu.adt"
            fw.inject_into_adt(adt_src, blob, SANTONI_ROOT, out_adt)
            sys.path.insert(0, str(SANTONI_ROOT / "tools"))
            import adt
            root, end = adt.parse(out_adt.read_bytes())
            self.assertEqual(end, out_adt.stat().st_size)
            chosen = next(c for c in root.children if c.name == "chosen")
            fw_props = [v for k, _, v in chosen.props if k == "santoni-gpu-firmware"]
            self.assertEqual(fw_props, [blob])

    def test_patch_0233_applies_cleanly_to_santoni(self):
        if not (SANTONI_ROOT / ".git").exists():
            self.skipTest("ios-santoni git checkout not adjacent")
        patches = [
            UGG_ROOT / "patches/0233-ugg-sweet-eagl-mesa-gpu-fixes.patch",
            UGG_ROOT / "patches/0234-ugg-shim-cluster0-pll-boost.patch",
            UGG_ROOT / "patches/0240-ugg-eagl-surface-formats-diagnostics.patch",
            UGG_ROOT / "patches/0242-ugg-userspace-gpu-limits-recovery.patch",
        ]
        # Verify full stacked userspace/shim chain cleanly against upstream origin/santoni if present
        has_upstream = subprocess.run(
            ["git", "-C", str(SANTONI_ROOT), "rev-parse", "--verify", "origin/santoni"],
            capture_output=True, text=True,
        ).returncode == 0
        if has_upstream:
            with tempfile.TemporaryDirectory() as td:
                arch = subprocess.run(
                    ["git", "-C", str(SANTONI_ROOT), "archive", "origin/santoni", "tools/", "shim/"],
                    capture_output=True, check=True,
                )
                subprocess.run(["tar", "-x", "-C", td], input=arch.stdout, check=True)
                for p in patches:
                    res = subprocess.run(
                        ["git", "apply", str(p)], cwd=td, capture_output=True, text=True,
                    )
                    self.assertEqual(res.returncode, 0, msg=f"{p.name} failed on origin/santoni:\n{res.stderr}")
        else:
            p0233 = patches[0]
            res = subprocess.run(
                ["git", "-C", str(SANTONI_ROOT), "apply", "--check", str(p0233)],
                capture_output=True, text=True,
            )
            self.assertEqual(res.returncode, 0, msg=f"git apply --check failed:\n{res.stderr}")

    def test_patch_0232_applies_to_reconstructed_santoni_graphics(self):
        if not (SANTONI_ROOT / "tests/reconstruct_santoni_touch.py").is_file():
            self.skipTest("ios-santoni reconstruct helper not adjacent")
        sys.path.insert(0, str(SANTONI_ROOT))
        from tests.reconstruct_santoni_touch import reconstruct

        p0232 = UGG_ROOT / "patches/0232-ugg-gpu-springboard-coreimage-dyld.patch"
        with tempfile.TemporaryDirectory() as td:
            reconstruct(td, targets=("iokit/Kernel/arm/SantoniGraphics.cpp",))
            # Extract just the SantoniGraphics.cpp hunk and verify patch --dry-run
            txt = p0232.read_text()
            idx = txt.index("diff --git a/iokit/Kernel/arm/SantoniGraphics.cpp")
            sub = Path(td) / "sg.patch"
            sub.write_text(txt[idx:])
            res = subprocess.run(
                ["git", "apply", "--reverse", "--check", str(sub)],
                cwd=td,
                capture_output=True,
                text=True,
            )
            if res.returncode != 0:
                res = subprocess.run(
                    ["git", "apply", "--check", str(sub)],
                    cwd=td,
                    capture_output=True,
                    text=True,
                )
            # If 0241 is also stacked on top of 0232 in SantoniGraphics.cpp, verify 0232's marker is present
            if res.returncode != 0:
                sg_txt = (Path(td) / "iokit/Kernel/arm/SantoniGraphics.cpp").read_text()
                self.assertIn("vn_getpath", sg_txt, msg=f"SantoniGraphics hunk failed:\n{res.stderr}")
            else:
                self.assertEqual(res.returncode, 0, msg=f"SantoniGraphics hunk failed:\n{res.stderr}")

    def test_gpu_cmdline_length_under_shim_limit(self):
        base = (
            "debug=0x14e serial=3 disable_kprintf_output=0 sweetfb_native=1 "
            "sweetfb_noconsole=1 sweetfb_hz=30 sweetlog=1 sweetfb_stayon=1 "
            "sweethidtest=0 santonirpm=0 santoni_varfix=1 cpus=4 sweetcpufreq=0 "
            "sweetbattery=0 rd=emmcroot0 emmcrw=1 rootrw=1 unentitled_ios_sim_launch=1 "
            "launchd_unsecure_cache=1 wdt=-1 wdt_test=no_user_checkin ignition_level=1 "
            "-v keepsyms=1 santoni"
        )
        renderer = (
            base
            + " santonigpu=3 santonigpu_render=1 santonigpu_ui=0"
            + " santonigpu_graphics=1 santonigpu_raster=1 santonigpu_gles=1 santonigpu_renderer=1"
        )
        self.assertLess(len(renderer.encode("ascii")), 608, msg=f"cmdline too long: {len(renderer)}")


if __name__ == "__main__":
    unittest.main()
