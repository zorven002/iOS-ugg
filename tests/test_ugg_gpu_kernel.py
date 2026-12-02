"""Kernel raster/IR3/PM4/descriptor tests for UGG 0239-ugg-gpu-quartzcore-raster.patch."""
from pathlib import Path
import shlex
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
    ("ubsan", ["-O2", "-fsanitize=undefined", "-fno-sanitize-recover=all"]),
)


class UggGpuKernelTests(unittest.TestCase):
    @unittest.skipUnless(SANTONI_ROOT.is_dir(), "ios-santoni sibling checkout required")
    def test_0239_quartzcore_raster_contracts(self):
        with tempfile.TemporaryDirectory(prefix="ugg-0239-") as tmp:
            src = Path(tmp) / "src"
            reconstruct(src, targets=FILES)
            dev = src / "bsd/dev"
            cc = shlex.split("clang")
            for label, flags in VARIANTS:
                binary = Path(tmp) / f"test_0239_{label}"
                build = subprocess.run(
                    [
                        *cc, "-std=c11", *flags, "-Wall", "-Wextra", "-Werror",
                        "-DARM64_BOARD_CONFIG_SANTONI",
                        f"-I{dev}",
                        str(UGG_ROOT / "tests/test_ugg_gpu_kernel.c"),
                        *[str(dev / m) for m in MODULES],
                        "-o", str(binary),
                    ],
                    capture_output=True, text=True, timeout=45,
                )
                self.assertEqual(build.returncode, 0, build.stderr)
                run = subprocess.run([str(binary)], capture_output=True, text=True, timeout=20)
                self.assertEqual(run.returncode, 0, run.stdout + run.stderr)


if __name__ == "__main__":
    unittest.main()
