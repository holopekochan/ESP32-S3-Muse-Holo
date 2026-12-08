# SPDX-License-Identifier: Apache-2.0
"""Render all built-in GOOUUU Holo faces and verify clipped LVGL strips."""
import ctypes
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
MUSE = ROOT / "components/muse"
BOARDS = MUSE / "boards"


class Pose(ctypes.Structure):
    _fields_ = [("mode", ctypes.c_int)] + [(name, ctypes.c_float) for name in
                                            ("t", "mode_t", "level", "happy", "working")]


class HoloTest(unittest.TestCase):
    def test_faces_and_scaling(self):
        cc = shutil.which("cc")
        if not cc:
            self.skipTest("C compiler unavailable")
        atlas = (BOARDS / "goouuu_holo.atlas").read_bytes()
        self.assertEqual(len(atlas), 9 * 192 * 192 * 2)
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp)
            assembly = out / "atlas.S"
            assembly.write_text('.section .rodata\n.byte 0\n.global _binary_goouuu_holo_atlas_start\n'
                                '_binary_goouuu_holo_atlas_start:\n'
                                f'.incbin "{BOARDS / "goouuu_holo.atlas"}"\n'
                                '.section .note.GNU-stack,"",@progbits\n')
            so = out / "avatar.so"
            subprocess.run([cc, "-std=c11", "-Wall", "-Wextra", "-Werror", "-shared", "-fPIC",
                            "-I", str(MUSE), str(BOARDS / "goouuu_holo.c"), str(assembly),
                            "-o", str(so)], check=True)
            lib = ctypes.CDLL(str(so))
            lib.goouuu_holo_take_dirty.restype = ctypes.c_bool
            lib.muse_pixel_set_background(0)
            def frame(mode, seconds=1.25, level=0, happy=0, working=0):
                lib.muse_pixel_render(ctypes.byref(Pose(mode, seconds, seconds, level, happy, working)))

            def draw(size, x0=0, y0=0, x1=None, y1=None):
                lib.muse_pixel_set_size(size)
                x1 = size - 1 if x1 is None else x1
                y1 = size - 1 if y1 is None else y1
                width = x1 - x0 + 1
                stride = width + 3
                buf = (ctypes.c_uint16 * (stride * (y1-y0+1)))()
                lib.muse_pixel_scale(buf, stride, x0, x1, y0, y1)
                for y in range(y1-y0+1):
                    self.assertEqual(list(buf[y*stride+width:(y+1)*stride]), [0]*3)
                return b"".join(bytes(buf)[2*y*stride:2*(y*stride+width)] for y in range(y1-y0+1))

            cases = [(0, {}, 0), (1, {}, 0), (2, {}, 1), (3, {}, 2),
                     (3, {"working": 1, "seconds": 0.625}, 3), (4, {}, 4),
                     (4, {"level": 1}, 5), (1, {"happy": 1, "seconds": 0.25}, 6),
                     (5, {}, 7), (6, {"seconds": 0}, 8), (1, {"seconds": 3.5}, 8)]
            frames = [atlas[i*73728:(i+1)*73728] for i in range(9)]
            self.assertEqual(len(set(frames)), 9)
            for mode, args, index in cases:
                frame(mode, **args)
                self.assertEqual(draw(192), frames[index], index)

            frame(1)
            self.assertTrue(lib.goouuu_holo_take_dirty())
            frame(1)
            self.assertFalse(lib.goouuu_holo_take_dirty())
            reference = frames[0]
            for size in (64, 191, 192, 240):
                observed = draw(size, 7, 9, size-4, size-2)
                expected = bytearray()
                for y in range(9, size-1):
                    for x in range(7, size-3):
                        off = 2*((y*192//size)*192 + x*192//size)
                        expected.extend(reference[off:off+2])
                self.assertEqual(observed, expected)
            frame(0, seconds=0)
            self.assertEqual(draw(192, 0, 0, 63, 5), bytes(64*6*2))
            self.assertEqual(draw(192, 3, 6, 17, 6), frames[0][6:36])


if __name__ == "__main__":
    unittest.main()
