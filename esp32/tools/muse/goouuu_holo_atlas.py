#!/usr/bin/env python3
"""Pack the illustrated GOOUUU Holo expression sheet as native panel RGB565."""
import argparse
from array import array
from pathlib import Path
import sys
from PIL import Image

EDGE = 192
# Source sheet order: idle, listen, think, work, speak (open), speak (closed),
# happy, error, sleep. Reorder its mouth poses for the runtime face enum.
CELLS = (0, 1, 2, 3, 5, 4, 6, 7, 8)


def pack(sheet):
    rgba = sheet.convert("RGBA")
    if rgba.size != (EDGE * 3, EDGE * 3) or rgba.getchannel("A").getextrema() != (255, 255):
        raise ValueError("expected an opaque 576x576 illustrated expression sheet")
    rgb = rgba.convert("RGB")
    data = array("H")
    for i in CELLS:
        x, y = i % 3 * EDGE, i // 3 * EDGE
        frame = rgb.crop((x, y, x + EDGE, y + EDGE)).tobytes()
        data.extend((red >> 3) << 11 | (green >> 2) << 5 | blue >> 3
                    for red, green, blue in zip(frame[0::3], frame[1::3], frame[2::3]))
    if sys.byteorder != "little":
        data.byteswap()
    return data.tobytes()


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("sheet", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    with Image.open(args.sheet) as source:
        args.output.write_bytes(pack(source))
