"""Generate lily.ico (32x32, 32bpp BMP-in-ICO): dark rounded tile, red dot."""
import struct

S = 32
# BGRA pixels, bottom-up rows as BMP requires. Tile: dark #1B1B22 rounded rect
# over transparent background; red recording dot in the middle.
def px(x, y):  # y from top
    cx, cy, r = 16, 16, 6
    # rounded-rect mask for the tile (radius 7, inset 1)
    def in_round(x, y):
        m, rad = 1, 7
        if not (m <= x < S - m and m <= y < S - m):
            return False
        dx = max(m + rad - x, x - (S - 1 - m - rad), 0)
        dy = max(m + rad - y, y - (S - 1 - m - rad), 0)
        return dx * dx + dy * dy <= rad * rad
    if (x - cx) ** 2 + (y - cy) ** 2 <= r * r:
        return (0x3D, 0x45, 0xFF, 0xFF)  # B,G,R,A -> red dot
    if in_round(x, y):
        return (0x22, 0x1B, 0x1B, 0xFF)
    return (0, 0, 0, 0)

xor = bytearray()
for row in range(S - 1, -1, -1):  # bottom-up
    for col in range(S):
        xor += bytes(px(col, row))
and_mask = b"\x00" * (S * S // 8)  # all opaque (alpha channel carries shape)
bih = struct.pack("<IiiHHIIiiII", 40, S, S * 2, 1, 32, 0, len(xor) + len(and_mask), 0, 0, 0, 0)
img = bih + bytes(xor) + and_mask
ico = struct.pack("<HHH", 0, 1, 1) + struct.pack(
    "<BBBBHHII", S, S, 0, 0, 1, 32, len(img), 22) + img
with open("lily.ico", "wb") as f:
    f.write(ico)
print("wrote lily.ico", len(ico), "bytes")
