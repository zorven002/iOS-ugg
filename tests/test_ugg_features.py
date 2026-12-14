#!/usr/bin/env python3
"""Host verification tests for ugg RAM, eMMC 50 MHz, ChipIdea USB ECM, and WCNSS patches."""
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import unittest

UGG_ROOT = Path(__file__).resolve().parents[1]
SANTONI_ROOT = UGG_ROOT.parent / "ios-santoni"


class TestUggFeaturePatches(unittest.TestCase):
    def _reconstruct(self, td: str, targets: tuple[str, ...], through: int | None = None) -> None:
        if not (SANTONI_ROOT / "tests/reconstruct_santoni_touch.py").is_file():
            self.skipTest("ios-santoni reconstruct helper not adjacent")
        sys.path.insert(0, str(SANTONI_ROOT))
        from tests.reconstruct_santoni_touch import reconstruct
        reconstruct(td, targets=targets, through=through)

    def test_0235_gpu_dma_ceiling_applies_cleanly(self):
        p = UGG_ROOT / "patches/0235-ugg-ram-gpu-dma-ceiling.patch"
        with tempfile.TemporaryDirectory() as td:
            self._reconstruct(td, ("bsd/dev/santoni_gpu_core.h", "bsd/dev/santoni_gpu.c"), through=235)
            hdr_path = Path(td) / "bsd/dev/santoni_gpu_core.h"
            if "#define SGPU_DMA_END 0x100000000ull" in hdr_path.read_text():
                res = subprocess.run(["git", "apply", "--reverse", "--check", str(p)], cwd=td, capture_output=True, text=True)
                self.assertEqual(res.returncode, 0, msg=res.stderr)
            else:
                res = subprocess.run(["git", "apply", "--check", str(p)], cwd=td, capture_output=True, text=True)
                self.assertEqual(res.returncode, 0, msg=res.stderr)
                subprocess.run(["git", "apply", str(p)], cwd=td, check=True)
            hdr = hdr_path.read_text()
            self.assertIn("#define SGPU_DMA_END 0x100000000ull", hdr)

    def test_0253_0254_0255_patches_synced_and_reverse_clean(self):
        for name in (
            "0253-ugg-m1-zero-hitch-aks-log-cleanup.patch",
            "0254-ugg-m2-dual-bank-ram.patch",
            "0255-ugg-m3-zerocopy-display-eagl.patch",
        ):
            p = UGG_ROOT / "patches" / name
            self.assertTrue(p.is_file(), msg=f"missing {name}")
            if SANTONI_ROOT.is_dir():
                sp = SANTONI_ROOT / "xnu/patches" / name
                if sp.is_file():
                    self.assertEqual(p.read_bytes(), sp.read_bytes(), msg=f"out of sync: {name}")

    def test_0236_emmc_50mhz_applies_cleanly(self):
        p = UGG_ROOT / "patches/0236-ugg-emmc-50mhz-hs.patch"
        with tempfile.TemporaryDirectory() as td:
            self._reconstruct(td, ("bsd/dev/santoni_sdhci.c",))
            src_path = Path(td) / "bsd/dev/santoni_sdhci.c"
            if "SANTONI_GCC_RATE_50M" in src_path.read_text():
                res = subprocess.run(["git", "apply", "--reverse", "--check", str(p)], cwd=td, capture_output=True, text=True)
                self.assertEqual(res.returncode, 0, msg=res.stderr)
            else:
                res = subprocess.run(["git", "apply", "--check", str(p)], cwd=td, capture_output=True, text=True)
                self.assertEqual(res.returncode, 0, msg=res.stderr)
                subprocess.run(["git", "apply", str(p)], cwd=td, check=True)
            src = src_path.read_text()
            self.assertIn('SANTONI_GCC_RATE_50M', src)
            self.assertIn('0x011fu', src)
            self.assertIn('falling back to 25 MHz', src)

    def test_0237_and_0238_apply_sequentially_to_files_and_iokitbsdinit(self):
        p237 = UGG_ROOT / "patches/0237-ugg-chipidea-usb-ecm.patch"
        p238 = UGG_ROOT / "patches/0238-ugg-wcnss-probe.patch"
        with tempfile.TemporaryDirectory() as td:
            t = Path(td)
            (t / "bsd/conf").mkdir(parents=True)
            (t / "iokit/bsddev").mkdir(parents=True)
            # Minimal post-0226 bsd/conf/files and post-0180 IOKitBSDInit.cpp stubs matching exact context
            (t / "bsd/conf/files").write_text(
                "\n".join(["# filler"] * 116)
                + "\n"
                + "bsd/dev/santoni_gpu_core.c\t\tstandard\n"
                + "bsd/dev/santoni_gpu_graphics.c\t\tstandard\n"
                + "bsd/dev/santoni_gpu_pm4.c\t\t\tstandard\n"
                + "bsd/dev/santoni_gpu_vm.c\t\t\tstandard\n"
                + "bsd/dev/santoni_gpu_ir3.c\t\t\tstandard\n"
                + "bsd/dev/santoni_gpu_descriptors.c\t\tstandard\n"
                + "bsd/dev/santoni_gpu_raster.c\t\tstandard\n"
                + "bsd/dev/santoni_gpu_raster_batch.c\t\tstandard\n"
                + "bsd/dev/sweet_rpmh.c\t\t\tstandard\n"
                + "bsd/dev/sweet_spmi.c\t\t\tstandard\n"
                + "bsd/dev/sweet_usb.c\t\t\tstandard\n"
            )
            (t / "iokit/bsddev/IOKitBSDInit.cpp").write_text(
                "\n".join(["// filler"] * 105)
                + "\n"
                + "thread_call_t corefile_open_call = NULL;\n"
                + "#endif\n\n"
                + "#if defined(ARM64_BOARD_CONFIG_SANTONI)\n"
                + 'extern "C" void santoni_gpu_start(void);\n'
                + "#endif\n\n"
                + "kern_return_t\n"
                + "IOKitBSDInit( void )\n"
                + "{\n"
                + '\tIOService::publishResource("IOBSD");\n'
                + "#if defined(ARM64_BOARD_CONFIG_SANTONI)\n"
                + "\tsantoni_gpu_start();\n"
                + "#endif\n\n"
                + "#if IOPOLLED_COREFILE\n"
            )
            for patch in (p237, p238):
                res = subprocess.run(["git", "apply", str(patch)], cwd=td, capture_output=True, text=True)
                self.assertEqual(res.returncode, 0, msg=f"{patch.name} failed:\n{res.stderr}")
            self.assertTrue((t / "bsd/dev/ugg_usb.c").is_file())
            self.assertTrue((t / "bsd/dev/ugg_wcnss.c").is_file())

            # Validate CDC-ECM config descriptor total length == 80 bytes
            usb_src = (t / "bsd/dev/ugg_usb.c").read_text()
            m = re.search(r"uu_cfg_desc\[(\d+)\]\s*=\s*\{([^}]+)\}", usb_src, re.S)
            self.assertIsNotNone(m)
            vals = [int(x.strip(), 0) for x in m.group(2).replace("\n", " ").split(",") if x.strip()]
            self.assertEqual(len(vals), 80)
            self.assertEqual(vals[2] | (vals[3] << 8), 80)

    def test_ram_expanded_boot_images_valid(self):
        for name, expected_mb in (("ugg-ios-boot-8core-1gb.img", 1024), ("ugg-ios-boot-8core-1664mb.img", 1664)):
            p = UGG_ROOT.parent / name
            if not p.is_file():
                continue
            hdr = p.read_bytes()[:8]
            self.assertEqual(hdr, b"ANDROID!", msg=f"{name} missing ANDROID! magic")


if __name__ == "__main__":
    unittest.main()
