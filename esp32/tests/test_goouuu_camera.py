# SPDX-License-Identifier: Apache-2.0
"""Exercise the GOOUUU capture lifecycle, bounded buffers and fallback on the host."""
import os
from pathlib import Path
import shlex
import shutil
import subprocess
import tempfile
import unittest

TESTS = Path(__file__).resolve().parent
BOARDS = TESTS.parent / "components" / "muse" / "boards"
CAMERA = TESTS.parent / "components" / "camera"


class GoouuuCameraTest(unittest.TestCase):
    def test_capture_lifecycle(self):
        cc = shlex.split(os.environ.get("CC", "cc"))
        if not cc or not shutil.which(cc[0]):
            self.skipTest("C compiler unavailable")
        with tempfile.TemporaryDirectory() as temp:
            work = Path(temp)
            for header in ("esp_err.h", "esp_codec_dev.h", "sdkconfig.h", "esp_camera.h",
                           "esp_heap_caps.h", "esp_log.h", "mbedtls/base64.h"):
                dest = work / header
                dest.parent.mkdir(parents=True, exist_ok=True)
                dest.write_text('#include "goouuu_camera_fakes.h"\n')
            exe = work / "test"
            subprocess.run([*cc, "-std=c11", "-Wall", "-Wextra", "-Werror",
                            "-I", str(work), "-I", str(TESTS), "-I", str(BOARDS), "-I", str(CAMERA),
                            str(BOARDS / "goouuu_camera.c"), str(CAMERA / "camera.c"),
                            str(TESTS / "goouuu_camera_harness.c"), "-o", str(exe)], check=True)
            subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    unittest.main()
