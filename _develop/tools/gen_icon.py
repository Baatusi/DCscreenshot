import math
import os
import struct
import zlib

def make_png(width, height, rgba_bytes):
    def chunk(tag, data):
        return struct.pack('>I', len(data)) + tag + data + struct.pack('>I', zlib.crc32(tag + data) & 0xffffffff)
    raw = bytearray()
    stride = width * 4
    for y in range(height):
        raw.append(0)
        raw.extend(rgba_bytes[y * stride:(y + 1) * stride])
    ihdr = struct.pack('>IIBBBBB', width, height, 8, 6, 0, 0, 0)
    return (
        b'\x89PNG\r\n\x1a\n'
        + chunk(b'IHDR', ihdr)
        + chunk(b'IDAT', zlib.compress(bytes(raw), 9))
        + chunk(b'IEND', b'')
    )

def sd_rounded_box(px, py, bx, by, r):
    qx = abs(px) - bx + r
    qy = abs(py) - by + r
    return math.hypot(max(qx, 0.0), max(qy, 0.0)) + min(max(qx, qy), 0.0) - r

def clamp01(v):
    return 0.0 if v < 0.0 else (1.0 if v > 1.0 else v)

def smoothstep(edge0, edge1, x):
    t = clamp01((x - edge0) / (edge1 - edge0))
    return t * t * (3.0 - 2.0 * t)

def render_icon(size):
    buf = bytearray(size * size * 4)
    ss = 4 if size <= 48 else 2
    inv_ss = 1.0 / (ss * ss)
    aa = 1.6 / size

    for y in range(size):
        for x in range(size):
            ar = ag = ab = aa_acc = 0.0
            for sy in range(ss):
                for sx in range(ss):
                    u = (x + (sx + 0.5) / ss) / size * 2.0 - 1.0
                    v = (y + (sy + 0.5) / ss) / size * 2.0 - 1.0

                    # Outer rounded squircle background (emerald-teal gradient)
                    d_bg = sd_rounded_box(u, v, 0.88, 0.88, 0.36)
                    bg_a = 1.0 - smoothstep(-aa, aa, d_bg)
                    if bg_a <= 0.001:
                        continue

                    # Rich modern emerald gradient (#0EC66A -> #059652)
                    g = clamp01((u * 0.35 + v * 0.65 + 1.0) * 0.5)
                    r = (16 + (5 - 16) * g) / 255.0
                    gr = (206 + (152 - 206) * g) / 255.0
                    b = (112 + (88 - 112) * g) / 255.0

                    # Subtle top inner highlight
                    hl = clamp01(1.0 - (v + 0.88) * 1.4) * 0.14
                    r = min(1.0, r + hl)
                    gr = min(1.0, gr + hl)
                    b = min(1.0, b + hl)

                    # Crisp white crop viewfinder corners
                    # Outer square 0.50, stroke thickness ~0.12, gap in middle ~0.18
                    t = 0.115 if size >= 32 else 0.145
                    outer_r = 0.54
                    inner_r = outer_r - t
                    d_frame_out = sd_rounded_box(u, v, outer_r, outer_r, 0.10)
                    d_frame_in = sd_rounded_box(u, v, inner_r, inner_r, 0.04)
                    d_ring = max(d_frame_out, -d_frame_in)

                    # Cut center openings on each side so it forms 4 sharp L-shaped crop brackets
                    gap = 0.17
                    in_gap = (abs(u) < gap) or (abs(v) < gap)
                    fg_a = 0.0
                    if not in_gap:
                        fg_a = 1.0 - smoothstep(-aa, aa, d_ring)

                    # Center precision crosshair dot
                    d_dot = math.hypot(u, v) - (0.11 if size >= 32 else 0.13)
                    dot_a = 1.0 - smoothstep(-aa, aa, d_dot)
                    fg_a = max(fg_a, dot_a)

                    # Composite white foreground onto green background
                    fr = r * (1.0 - fg_a) + 1.0 * fg_a
                    fg = gr * (1.0 - fg_a) + 1.0 * fg_a
                    fb = b * (1.0 - fg_a) + 1.0 * fg_a

                    ar += fr * bg_a
                    ag += fg * bg_a
                    ab += fb * bg_a
                    aa_acc += bg_a

            a_out = aa_acc * inv_ss
            idx = (y * size + x) * 4
            if a_out > 0.001:
                buf[idx + 0] = int(clamp01((ar * inv_ss) / a_out) * 255 + 0.5)
                buf[idx + 1] = int(clamp01((ag * inv_ss) / a_out) * 255 + 0.5)
                buf[idx + 2] = int(clamp01((ab * inv_ss) / a_out) * 255 + 0.5)
                buf[idx + 3] = int(clamp01(a_out) * 255 + 0.5)
    return make_png(size, size, bytes(buf))

def build_ico(out_path):
    sizes = [16, 20, 24, 32, 48, 64, 256]
    pngs = [render_icon(s) for s in sizes]
    header = struct.pack('<HHH', 0, 1, len(sizes))
    offset = 6 + 16 * len(sizes)
    entries = bytearray()
    for s, data in zip(sizes, pngs):
        w_byte = 0 if s >= 256 else s
        h_byte = 0 if s >= 256 else s
        entries.extend(struct.pack('<BBBBHHII', w_byte, h_byte, 0, 0, 1, 32, len(data), offset))
        offset += len(data)
    os.makedirs(os.path.dirname(out_path), exist_ok=True)
    with open(out_path, 'wb') as f:
        f.write(header)
        f.write(entries)
        for data in pngs:
            f.write(data)
    print(f'Generated {out_path} ({offset} bytes, {len(sizes)} sizes)')

if __name__ == '__main__':
    base = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    build_ico(os.path.join(base, 'resources', 'app.ico'))
