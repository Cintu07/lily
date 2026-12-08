"""Generate lily.ico: an indigo rounded tile with five white bars shaped like a spoken phrase.

Sizes 16, 24, 32, 48 and 64 are drawn with 4x4 supersampling and stored as 32 bit BMP
frames. The mark is the same one the app draws in its sidebar.
Run it with `python make_icon.py`. It needs nothing beyond the standard library.
"""
import math
import struct

SIZES = [16, 24, 32, 48, 64]
SS = 4  # samples per axis


BAR_H = [0.125, 0.225, 0.325, 0.225, 0.125]


def bar_cov(x, y, S):
    cx = S / 2.0
    cy = S / 2.0
    hw = S * 0.048
    for i, h in enumerate(BAR_H):
        bx = cx + (i - 2) * S * 0.15
        hh = S * h
        d = math.hypot(x - bx, max(abs(y - cy) - (hh - hw), 0.0)) - hw
        if d <= 0:
            return 1.0
    return 0.0


def tile_cov(x, y, S):
    m, rad = 0.5, S * 0.30
    cx = cy = S / 2.0
    hx = hy = S / 2.0 - m
    qx = abs(x - cx) - (hx - rad)
    qy = abs(y - cy) - (hy - rad)
    sd = math.hypot(max(qx, 0), max(qy, 0)) + min(max(qx, qy), 0) - rad
    return 1.0 if sd <= 0 else 0.0


def sample(x, y, S):
    """Straight RGBA of one subpixel, premultiplied by the caller."""
    if not tile_cov(x, y, S):
        return (0.0, 0.0, 0.0, 0.0)
    t = y / S
    col = (112 + (76 - 112) * t, 114 + (68 - 114) * t, 246 + (222 - 246) * t)  # top to bottom of the indigo
    if bar_cov(x, y, S):
        col = (255, 255, 255)
    return (col[0], col[1], col[2], 1.0)


def frame(S):
    xor = bytearray()
    for row in range(S - 1, -1, -1):  # BMP rows run bottom up
        for col in range(S):
            r = g = b = a = 0.0
            for j in range(SS):
                for i in range(SS):
                    pr, pg, pb, pa = sample(col + (i + 0.5) / SS, row + (j + 0.5) / SS, S)
                    r += pr * pa; g += pg * pa; b += pb * pa; a += pa
            n = SS * SS
            if a == 0:
                xor += bytes((0, 0, 0, 0))
            else:
                xor += bytes((int(b / a + 0.5), int(g / a + 0.5), int(r / a + 0.5), int(255 * a / n + 0.5)))
    and_mask = b"\x00" * (((S + 31) // 32) * 4 * S)
    bih = struct.pack("<IiiHHIIiiII", 40, S, S * 2, 1, 32, 0, len(xor) + len(and_mask), 0, 0, 0, 0)
    return bih + bytes(xor) + and_mask


frames = [frame(s) for s in SIZES]
header = struct.pack("<HHH", 0, 1, len(frames))
offset = 6 + 16 * len(frames)
entries = b""
for s, img in zip(SIZES, frames):
    entries += struct.pack("<BBBBHHII", s, s, 0, 0, 1, 32, len(img), offset)
    offset += len(img)
with open("lily.ico", "wb") as f:
    f.write(header + entries + b"".join(frames))
print("wrote lily.ico", offset, "bytes,", len(frames), "sizes")
