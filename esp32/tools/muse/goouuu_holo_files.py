#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Prepare a GOOUUU Hey Holo files partition image from a local backup.

Install littlefs-python==0.19.1 in a virtual environment, then run:
  python goouuu_holo_files.py files-before.lfs hey_holo_mn5.bin files-with-holo.lfs

The backup must be an exact 4 MiB read of the Muse 'files' partition. The
source is read only. This tool prepares a new local image; it has no serial
or flashing operations. The content of other files is never printed.
"""

import argparse
import hashlib
import os
from pathlib import Path
import tempfile

from littlefs import LittleFS, UserContext
from littlefs.errors import LittleFSError

PARTITION_SIZE = 4 * 1024 * 1024
BLOCK_SIZE = 4096
MODEL_PATH = "/models/hey_holo_mn5.bin"  # Firmware mounts this partition at /files.
MODEL_SIZE = 2177224
MODEL_SHA256 = "73a64a347539846704f6eaecf56b0a90d89b77f26a92bcdb59c501c15faf8ca0"


def image_fs(image, *, name_max=255, disk_version=0):
    # mount=False prevents littlefs-python from formatting after a failed mount.
    return LittleFS(context=UserContext(buffer=bytearray(image)), mount=False,
                    block_size=BLOCK_SIZE, block_count=PARTITION_SIZE // BLOCK_SIZE,
                    read_size=128, prog_size=128, cache_size=512, lookahead_size=128,
                    block_cycles=512, name_max=name_max, disk_version=disk_version,
                    filename_encoding="latin-1")  # lossless round-trip of every filename byte


def attributes(fs, path):
    values = {}
    for kind in range(256):
        try:
            values[kind] = fs.getattr(path, kind)
        except LittleFSError as err:
            if err.code != LittleFSError.Error.LFS_ERR_NOATTR:
                raise
    return values


def inventory(fs):
    # Hash in place; entries can contain personal data. Keep empty directories
    # and custom attributes (including ESP file timestamps) in the comparison.
    entries = {}
    for root, _, files in fs.walk("/"):
        entries[root] = ("dir", None, attributes(fs, root))
        for name in files:
            path = root.rstrip("/") + "/" + name
            with fs.open(path, "rb") as src:
                digest = hashlib.file_digest(src, "sha256").hexdigest()
            entries[path] = ("file", digest, attributes(fs, path))
    return entries


def prepare(backup_path, model_path, output_path):
    if os.path.lexists(output_path):
        raise FileExistsError("Choose a new output path; the existing path is preserved.")
    if backup_path.stat().st_size != PARTITION_SIZE:
        raise ValueError("Expected the exact 4 MiB files partition backup.")
    if model_path.stat().st_size != MODEL_SIZE:
        raise ValueError("Model length does not match the pinned English MultiNet5 pack.")
    model = model_path.read_bytes()
    if hashlib.sha256(model).hexdigest() != MODEL_SHA256:
        raise ValueError("Model SHA-256 does not match the pinned English MultiNet5 pack.")

    original = backup_path.read_bytes()
    if len(original) != PARTITION_SIZE:
        raise ValueError("Incomplete partition read; create a stable backup first.")
    erased = original == b"\xff" * PARTITION_SIZE
    if erased:
        # The whole image was read and verified erased. Match the ESP port's
        # configured filename limit on a new volume and write LittleFS v2.
        fs = image_fs(original, name_max=64)
        fs.format()
    else:
        # Probe only a memory copy. Preserve the existing on-disk revision so
        # an older board sees the same filesystem after a model is added.
        probe = image_fs(original)
        probe.mount()
        geometry = probe.fs_stat()
        probe.unmount()
        fs = image_fs(original, name_max=geometry.name_max, disk_version=geometry.disk_version)
    fs.mount()
    before = inventory(fs)
    if MODEL_PATH in before:
        if before[MODEL_PATH][:2] != ("file", MODEL_SHA256):
            raise ValueError("A different entry already exists at the model path; backup preserved.")
        # Idempotence, including existing timestamps and metadata.
        fs.unmount()
        clone = original
    else:
        if "/models" not in before:
            fs.mkdir("/models")
        with fs.open(MODEL_PATH, "xb") as dst:
            dst.write(model)
        fs.unmount()
        clone = fs.context.buffer

    # Create a private staged copy on the output filesystem. Link it into
    # place only after remounting the actual bytes on disk and verifying them.
    with tempfile.NamedTemporaryFile(dir=output_path.parent, prefix=".holo-files-") as tmp:
        tmp.write(clone)
        tmp.flush()
        os.fsync(tmp.fileno())
        check = image_fs(Path(tmp.name).read_bytes())
        check.mount()
        after = inventory(check)
        check.unmount()
        if any(after.get(path) != entry for path, entry in before.items()):
            raise ValueError("Verification failed: pre-existing content or attributes changed.")
        if after.keys() != before.keys() | {"/models", MODEL_PATH}:
            raise ValueError("Verification failed: unexpected filesystem entries.")
        if after[MODEL_PATH][:2] != ("file", MODEL_SHA256):
            raise ValueError("Verification failed: model readback mismatch.")
        backup_sha = hashlib.sha256(original).hexdigest()
        if hashlib.sha256(backup_path.read_bytes()).hexdigest() != backup_sha:
            raise ValueError("Backup changed during preparation; create a stable backup first.")
        os.link(tmp.name, output_path)  # atomic, fails on any existing path
    return (sum(entry[0] == "file" for entry in before.values()),
            sum(entry[0] == "dir" for entry in before.values()) - 1,
            erased, backup_sha, hashlib.sha256(clone).hexdigest())


def main():
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("backup", type=Path)
    parser.add_argument("model", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    try:
        files, dirs, erased, original_sha, output_sha = prepare(args.backup, args.model, args.output)
    except (ValueError, OSError, LittleFSError) as err:
        parser.exit(1, f"Preparation failed: {err}\n")
    print(f"Verified {files} previous files and {dirs} directories; erased input: {erased}.")
    print(f"Backup SHA-256: {original_sha}\nImage SHA-256: {output_sha}")
    print(f"Verified /files{MODEL_PATH}: {MODEL_SIZE} bytes, SHA-256 {MODEL_SHA256}")


if __name__ == "__main__":
    main()
