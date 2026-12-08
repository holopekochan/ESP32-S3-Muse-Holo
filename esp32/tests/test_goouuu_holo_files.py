# SPDX-License-Identifier: Apache-2.0
"""Filesystem preservation tests for the optional GOOUUU model preparation tool."""

import hashlib
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools" / "muse"))
try:
    import goouuu_holo_files as pack
except ModuleNotFoundError as err:
    if err.name != "littlefs":
        raise
    pack = None


@unittest.skipIf(pack is None, "install littlefs-python==0.19.1 to test image preparation")
class PrepareHoloFiles(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.src, self.model, self.out = [self.root / n for n in ("source", "model", "output")]
        self.model.write_bytes(b"synthetic model" * 1024)
        content = self.model.read_bytes()
        sizes = patch.multiple(pack, MODEL_SIZE=len(content), MODEL_SHA256=hashlib.sha256(content).hexdigest())
        sizes.start()
        self.addCleanup(sizes.stop)

    def test_preserves_populated_old_filesystem_and_is_idempotent(self):
        fs = pack.image_fs(b"\xff" * pack.PARTITION_SIZE, name_max=64, disk_version=0x20000)
        fs.format()
        fs.mount()
        fs.mkdir("/empty")
        fs.mkdir("/avatar")
        with fs.open("/avatar/portrait", "wb") as f:
            f.write(b"existing-synthetic-art")
        fs.setattr("/avatar/portrait", 116, b"timestamp!")
        before = pack.inventory(fs)
        fs.unmount()
        original = bytes(fs.context.buffer)
        self.src.write_bytes(original)
        files, dirs, erased, _, _ = pack.prepare(self.src, self.model, self.out)
        self.assertEqual((files, dirs, erased), (1, 2, False))
        self.assertEqual(original, self.src.read_bytes())
        verify = pack.image_fs(self.out.read_bytes())
        verify.mount()
        self.assertEqual(verify.fs_stat().disk_version, 0x20000)
        after = pack.inventory(verify)
        self.assertEqual(before, {key: after[key] for key in before})
        verify.unmount()
        second = self.root / "second"
        pack.prepare(self.out, self.model, second)
        self.assertEqual(second.read_bytes(), self.out.read_bytes())

    def test_only_formats_fully_erased_backup(self):
        self.src.write_bytes(b"\xff" * (pack.PARTITION_SIZE - 1) + b"\x00")
        with self.assertRaises(pack.LittleFSError):
            pack.prepare(self.src, self.model, self.out)
        self.assertFalse(self.out.exists())
        self.src.write_bytes(b"\xff" * pack.PARTITION_SIZE)
        self.assertTrue(pack.prepare(self.src, self.model, self.out)[2])
        with self.assertRaises(FileExistsError):
            pack.prepare(self.src, self.model, self.out)

    def test_out_of_space_leaves_original_and_output_untouched(self):
        fs = pack.image_fs(b"\xff" * pack.PARTITION_SIZE, name_max=64)
        fs.format()
        fs.mount()
        with fs.open("/existing", "wb") as f:
            # Leave space for filesystem metadata, but not a 2 MiB model.
            f.write(b"x" * (3 * 1024 * 1024))
        fs.unmount()
        original = bytes(fs.context.buffer)
        self.src.write_bytes(original)
        model = b"m" * (2 * 1024 * 1024)
        self.model.write_bytes(model)
        with patch.multiple(pack, MODEL_SIZE=len(model), MODEL_SHA256=hashlib.sha256(model).hexdigest()):
            with self.assertRaises((pack.LittleFSError, OSError)):
                pack.prepare(self.src, self.model, self.out)
        self.assertEqual(self.src.read_bytes(), original)
        self.assertFalse(self.out.exists())

    def test_refuses_mismatched_model_and_conflicting_target(self):
        data = self.model.read_bytes()
        self.src.write_bytes(b"\xff" * pack.PARTITION_SIZE)
        self.model.write_bytes(b"x" * len(data))
        with self.assertRaisesRegex(ValueError, "SHA-256"):
            pack.prepare(self.src, self.model, self.out)
        self.model.write_bytes(data)
        fs = pack.image_fs(self.src.read_bytes(), name_max=64)
        fs.format()
        fs.mount()
        fs.mkdir("/models")
        with fs.open(pack.MODEL_PATH, "wb") as f:
            f.write(b"existing other model")
        fs.unmount()
        self.src.write_bytes(fs.context.buffer)
        with self.assertRaisesRegex(ValueError, "different entry"):
            pack.prepare(self.src, self.model, self.out)
        self.assertFalse(self.out.exists())


if __name__ == "__main__":
    unittest.main()
