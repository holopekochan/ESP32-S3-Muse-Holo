#!/usr/bin/env python3
"""Build the verified English MN5Q8 pack from ESP-SR 2.5.2's mn5q8_en directory."""
import argparse
import hashlib
from pathlib import Path
import struct

FILES = (
    ("mn5q8_index", "2fd0ee1e8ecaa1c1fe88db489694780bd4a4e9107b79fbe07d442629e1a91ccc"),
    ("mn5q8_data", "30906822498eb2e7942606d3328f4556e484182d4aecf7fef4718e421a898083"),
    ("_MODEL_INFO_", "3dba1db48583bfc9294a8c5d4822ae1c0d3b956383dc2fa3b4a1b8749b0cf3a5"),
)
SHA256 = "73a64a347539846704f6eaecf56b0a90d89b77f26a92bcdb59c501c15faf8ca0"


def pack(source):
    header = bytearray(struct.pack("<I32sI", 1, b"mn5q8_en", len(FILES)))
    data = bytearray()
    offset = len(header) + 40 * len(FILES)
    for name, sha in FILES:
        raw = (source / name).read_bytes()
        if hashlib.sha256(raw).hexdigest() != sha:
            raise ValueError(f"unexpected ESP-SR model file: {name}")
        header.extend(struct.pack("<32sII", name.encode("ascii"), offset + len(data), len(raw)))
        data.extend(raw)
    header.extend(data)
    if hashlib.sha256(header).hexdigest() != SHA256:
        raise ValueError("unexpected weight pack layout")
    return header


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    payload = pack(args.source)
    with args.output.open("xb") as stream:
        stream.write(payload)
