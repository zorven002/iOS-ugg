"""Kernel multi-client (0256) and A505 compute admission (0257) tests for ugg Metal."""
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

UGG_ROOT = Path(__file__).resolve().parents[1]
SANTONI_ROOT = UGG_ROOT.parent / "ios-santoni"
sys.path.insert(0, str(SANTONI_ROOT))
from tests.reconstruct_santoni_touch import reconstruct

FILES = tuple(
    "bsd/dev/" + name
    for name in (
        "santoni_gpu_core.h",
        "santoni_gpu_uapi.h",
        "santoni_gpu_graphics.h",
        "santoni_gpu_graphics.c",
        "santoni_gpu_graphics_uapi.h",
        "santoni_gpu_pm4.h",
        "santoni_gpu_pm4.c",
        "santoni_gpu_ir3.h",
        "santoni_gpu_ir3.c",
        "santoni_gpu_ir3_rules.h",
        "santoni_gpu_descriptors.h",
        "santoni_gpu_descriptors.c",
        "santoni_gpu_descriptor_fields.h",
        "santoni_gpu_raster.h",
        "santoni_gpu_raster.c",
        "santoni_gpu_raster_rules.h",
        "santoni_gpu_raster_fields.h",
        "santoni_gpu_raster_batch.h",
        "santoni_gpu_raster_batch.c",
    )
) + (
    "iokit/Kernel/arm/SantoniGraphics.cpp",
)

MODULES = (
    "santoni_gpu_graphics.c",
    "santoni_gpu_pm4.c",
    "santoni_gpu_ir3.c",
    "santoni_gpu_descriptors.c",
    "santoni_gpu_raster.c",
    "santoni_gpu_raster_batch.c",
)

VARIANTS = (
    ("O0", ["-O0"]),
    ("O2", ["-O2"]),
    ("asan_ubsan", ["-O2", "-g", "-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-fno-omit-frame-pointer"]),
)


def _apply_patch_filtered(patch_path: Path, dst: Path, skip_prefix: str = "bsd/kern/") -> None:
    """Apply unified diff hunks for reconstructed files (skipping unrelated kernel files)."""
    raw = patch_path.read_text(encoding="utf-8")
    keep = []
    skip = False
    for line in raw.splitlines(keepends=True):
        if line.startswith("--- a/"):
            rel = line[len("--- a/"):].strip()
            skip = rel.startswith(skip_prefix)
        if not skip:
            keep.append(line)
    filtered = "".join(keep)
    res = subprocess.run(
        ["patch", "-p1", "--no-backup-if-mismatch", "-d", str(dst)],
        input=filtered, text=True, capture_output=True, timeout=30,
    )
    if res.returncode != 0:
        raise AssertionError(f"patch {patch_path.name} failed:\n{res.stdout}\n{res.stderr}")


class UggMetalKernelTests(unittest.TestCase):
    @unittest.skipUnless(SANTONI_ROOT.is_dir(), "ios-santoni sibling checkout required")
    def test_0256_0257_metal_kernel_contracts(self):
        p0256 = UGG_ROOT / "patches/0256-ugg-gpu-multiclient-app-dyld.patch"
        p0257 = UGG_ROOT / "patches/0257-ugg-gpu-a505-compute-admission.patch"
        self.assertTrue(p0256.is_file() and p0257.is_file())
        with tempfile.TemporaryDirectory(prefix="ugg-metal-ktest-") as tmp:
            src = Path(tmp) / "src"
            reconstruct(src, targets=FILES, through=255)
            _apply_patch_filtered(p0256, src)
            _apply_patch_filtered(p0257, src)
            dev = src / "bsd/dev"
            cc = shutil.which("clang") or "clang"
            for label, flags in VARIANTS:
                binary = Path(tmp) / f"test_ugg_metal_kernel_{label}"
                build = subprocess.run(
                    [
                        cc, "-std=c11", *flags, "-Wall", "-Wextra", "-Werror",
                        "-DARM64_BOARD_CONFIG_SANTONI",
                        f"-I{dev}",
                        str(UGG_ROOT / "tests/test_ugg_metal_kernel.c"),
                        *[str(dev / m) for m in MODULES],
                        "-o", str(binary),
                    ],
                    capture_output=True, text=True, timeout=60,
                )
                self.assertEqual(build.returncode, 0, f"[{label}] compile failed:\n{build.stderr}")
                run = subprocess.run([str(binary)], capture_output=True, text=True, timeout=30)
                self.assertEqual(run.returncode, 0, f"[{label}] run failed:\n{run.stdout}\n{run.stderr}")
                print(f"[{label}] {run.stdout.strip()}")


if __name__ == "__main__":
    unittest.main(verbosity=2)
