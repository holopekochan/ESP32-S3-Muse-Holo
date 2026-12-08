# SPDX-License-Identifier: Apache-2.0
"""Host contract checks for the GOOUUU MultiNet wake adapter."""
import os
from pathlib import Path
import shlex
import subprocess
import tempfile
import unittest

TESTS = Path(__file__).resolve().parent
WAKE = TESTS.parent / "components/muse_wakeword"


class HoloRunner(unittest.TestCase):
    def test_file_backed_archive_reads_verified_slices(self):
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp)
            for name in ("esp_heap_caps.h", "esp_log.h", "esp_vfs.h", "freertos/FreeRTOS.h",
                         "freertos/semphr.h", "psa/crypto.h"):
                path = out / name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text('#include "hey_holo_archive_fakes.h"\n')
            binary = out / "check"
            cc = shlex.split(os.environ.get("CC", "cc"))
            subprocess.run([*cc, "-std=c11", "-Wall", "-Wextra", "-Werror", "-I", str(out),
                            "-I", str(TESTS), "-I", str(WAKE), str(TESTS / "hey_holo_archive_harness.c"),
                            "-o", str(binary)], check=True)
            subprocess.run([str(binary), str(out / "input.bin"), str(out / "renamed.bin")], check=True)

    def test_model_lifecycle_audio_reframing_and_cooldown(self):
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp)
            for name in ("esp_heap_caps.h", "esp_littlefs.h", "esp_partition.h", "esp_log.h", "esp_mn_models.h",
                         "esp_mn_speech_commands.h", "esp_timer.h", "model_path.h", "psa/crypto.h", "esp_ns.h",
                         "freertos/FreeRTOS.h", "freertos/task.h"):
                path = out / name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text('#include "hey_holo_multinet_fakes.h"\n')
            cc = shlex.split(os.environ.get("CC", "cc"))
            binary = out / "check"
            subprocess.run([*cc, "-std=c11", "-Wall", "-Wextra", "-Werror", "-I", str(out), "-I", str(TESTS),
                            "-I", str(WAKE), "-I", str(WAKE / "include"), str(TESTS / "hey_holo_multinet_harness.c"),
                            str(WAKE / "muse_wakeword_core.c"),
                            "-o", str(binary), "-lm"], check=True)
            subprocess.run([str(binary)], check=True)


if __name__ == "__main__":
    unittest.main()
