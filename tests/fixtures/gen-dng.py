#!/usr/bin/env python3
"""Regenerate the synthetic Bayer DNG. No embedded JPEG or external assets."""

from pathlib import Path
from struct import pack

width, height = 96, 64
pixels = b"".join(pack("<H", 100 + x * 10 + y * 3)
                  for y in range(height) for x in range(width))
# TIFF types BYTE, ASCII, SHORT, LONG, SRATIONAL.
tags = {
    256: (4, [width]), 257: (4, [height]), 258: (3, [16]), 259: (3, [1]),
    262: (3, [32803]), 271: (2, b"ggaze\0"), 272: (2, b"Test CFA\0"),
    273: (4, [0]), 274: (3, [6]), 277: (3, [1]), 278: (4, [height]),
    279: (4, [len(pixels)]), 33421: (3, [2, 2]), 33422: (1, [0, 1, 1, 2]),
    50706: (1, [1, 4, 0, 0]), 50707: (1, [1, 1, 0, 0]),
    50708: (2, b"ggaze Test CFA\0"), 50717: (4, [16383]),
    50721: (10, [1, 1, 0, 1, 0, 1, 0, 1, 1, 1, 0, 1, 0, 1, 0, 1, 1, 1]),
    50778: (3, [21]),
}


def encode():
    header = b"II*\0" + pack("<IH", 8, len(tags))
    offset = len(header) + 12 * len(tags) + 4
    extra = b""
    for tag, (kind, values) in sorted(tags.items()):
        count = len(values) // (2 if kind == 10 else 1)
        data = values if kind == 2 else pack(
            "<" + {1: "B", 3: "H", 4: "I", 10: "i"}[kind] * len(values), *values)
        if len(data) > 4:
            data, extra = pack("<I", offset + len(extra)), extra + data
            extra += b"\0" * (len(extra) % 2)
        header += pack("<HHI4s", tag, kind, count, data)
    return header + bytes(4) + extra


tags[273] = (4, [len(encode())])
Path(__file__).with_name("bayer.dng").write_bytes(encode() + pixels)
