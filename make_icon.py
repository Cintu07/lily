"""Generate lily.ico: a pink rounded tile with a white five petal blossom.

Sizes 16, 24, 32, 48 and 64 are drawn with 4x4 supersampling and stored as 32 bit BMP
frames. The blossom uses the same petal shape as the app: five lobes with a notch in each tip.
Run it with `python make_icon.py`. It needs nothing beyond the standard library.
"""
import math
import struct

SIZES = [16, 24, 32, 48, 64]
SS = 4  # samples per axis


def blossom_cov(dx, dy, R, rot):
    rr = math.hypot(dx, dy)
    if rr > R * 1.05:
        return 0.0
    ph = 2.5 * (math.atan2(dy, dx) - rot)
    k = round(ph / math.pi)
    ad = (ph - k * math.pi) / 2.5
    rho = R * (0.55 + 0.45 * math.sqrt(abs(math.cos(ph)))) - R * 0.15 * math.exp(-ad * ad / 0.02)
    return 1.0 if rr <= rho else 0.0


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
    base = (236 + (210 - 236) * t, 100 + (70 - 100) * t, 148 + (120 - 148) * t)  # top to bottom of the pink
    cx = cy = S / 2.0
    R = S * 0.37
    dx, dy = x - cx, y - cy
    rr = math.hypot(dx, dy)
    col = base
    if blossom_cov(dx, dy, R, -math.pi / 2):
        k = min(1.0, rr / R)
        # pale at the rim, a little pink toward the heart
        inner, outer = (255, 226, 238), (255, 255, 255)
        col = tuple(inner[i] + (outer[i] - inner[i]) * (k ** 0.8) for i in range(3))
    # stamens and the heart
    if rr <= max(0.9, S * 0.045):
        col = (196, 62, 110)
    else:
        for n in range(5):
            a = -math.pi / 2 + n * 1.25664 + 0.628
            sx, sy = cx + math.cos(a) * R * 0.34, cy + math.sin(a) * R * 0.34
            if math.hypot(x - sx, y - sy) <= max(0.5, S * 0.03):
                col = (214, 90, 134)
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
