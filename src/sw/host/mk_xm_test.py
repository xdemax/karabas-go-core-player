#!/usr/bin/env python3
# Generator of a deterministic XM for the hardware-mixer tests:
#   - 16 channels (or XMCH=n), short forward-loop samples, notes on the first
#     row, a chord change every 16 rows (a retrigger) and optional panning /
#     volume-slide effects (XMNOFX=1 to disable).
#   XMCH=16 python3 src/sw/host/mk_xm_test.py /tmp/xmtest.xm
import struct, math, sys

CH = int(__import__("os").environ.get("XMCH","16"))
ROWS = 64
SPEED = 6
BPM = 125


def pack_cell(note=0, ins=0, vol=0, eff=0, par=0):
    if note == 0 and ins == 0 and vol == 0 and eff == 0 and par == 0:
        return b"\x80"
    mask = 0x80
    out = []
    if note: mask |= 1; out.append(note & 0xFF)
    if ins:  mask |= 2; out.append(ins & 0xFF)
    if vol:  mask |= 4; out.append(vol & 0xFF)
    if eff:  mask |= 8; out.append(eff & 0xFF)
    if par:  mask |= 16; out.append(par & 0xFF)
    return bytes([mask] + out)


def sample_data(kind, n=4000):
    s = []
    for i in range(n):
        t = i / n
        if kind == 0:
            v = math.sin(2 * math.pi * 8 * t) * (1 - t)          # decaying sine
        elif kind == 1:
            v = 1.0 if (i % 100) < 50 else -1.0                   # square
        elif kind == 2:
            v = 2 * abs(2 * (i / 100.0 % 1) - 1) - 1              # triangle
        else:
            v = (i % 64) / 32.0 - 1                               # saw
        s.append(max(-1.0, min(1.0, v)))
    return [int(x * 100) for x in s]                              # +-100 of 127


def delta(vals):
    out = bytearray()
    prev = 0
    for v in vals:
        d = max(-128, min(127, v - prev))
        out.append(d & 0xFF)
        prev += d
    return bytes(out)


def main(path):
    nsm = 4
    samples = [sample_data(k) for k in range(nsm)]
    order = list(range(4))

    # ---- header ----
    h = bytearray()
    h += b"Extended Module: "
    h += b"xm-hw test".ljust(20, b"\0")
    h += b"\x1a"
    h += b"musicplayer2".ljust(20, b"\0")
    h += struct.pack("<HI", 0x0104, 276)
    h += struct.pack("<HHHHHHH", len(order), 0, CH, 1, nsm, 1, SPEED)
    h += struct.pack("<H", BPM)
    h += bytes(order + [0] * (256 - len(order)))

    # ---- one pattern ----
    cells = bytearray()
    for r in range(ROWS):
        for c in range(CH):
            note = 0; ins = 0; vol = 0; eff = 0; par = 0
            if note == 0 and int(__import__("os").environ.get("XMSIMPLE","0")):
                if r == 0 and c == 0:
                    note = 49; ins = 1; vol = 0x40
            elif r % 16 == 0 and (not __import__("os").environ.get("XMONCE") or r == 0):
                # a chord spread over 32 channels: C, E, G, B cycling, 4 octaves
                deg = [0, 4, 7, 11][c % 4]
                octv = 1 + (c // 4) % 3
                note = 13 + octv * 12 + deg
                ins = 1 + (c % nsm)
                vol = 0x30 + (c % 5) * 4
                eff = 0 if __import__("os").environ.get("XMNOFX") else (0x08 if c % 7 == 0 else 0)
                par = 0 if __import__("os").environ.get("XMNOFX") else (0x10 + (c * 7) % 0xE0)
            elif r % 16 == 8 and c % 3 == 0:
                vol = 0x20
                eff = 0x0A if c % 2 == 0 else 0            # volume slide
                par = 0x02 if c % 2 == 0 else 0
            cells += pack_cell(note, ins, vol, eff, par)
    pat = struct.pack("<IBHH", 9, 0, ROWS, len(cells)) + cells

    # ---- instruments + samples ----
    body = bytearray()
    for i in range(nsm):
        ih = bytearray()
        ih += struct.pack("<I", 243)
        ih += f"ins{i+1}".encode().ljust(22, b"\0")
        ih += struct.pack("<BH", 0, 1)
        ih += struct.pack("<I", 40)
        ih += bytes([0] * 96)                              # keymap, 0
        ih += bytes(48)                                    # vol envelope
        ih += bytes(48)                                    # pan envelope
        ih += bytes(14)                                    # nvol..vibrate
        ih += struct.pack("<HH", 0, 0)                     # fadeout, reserved
        assert len(ih) == 243, len(ih)
        s = samples[i]
        sh = bytearray()
        sh += struct.pack("<III", len(s), 2000, 2000)      # forward loop
        sh += struct.pack("<BbBBb", 64, 0, 1, 128, 0)
        sh += bytes([0])
        sh += f"smp{i+1}".encode().ljust(22, b"\0")
        assert len(sh) == 40, len(sh)
        body += ih + sh + delta(s)
    body += bytes(2000)                                    # safetynet tail

    open(path, "wb").write(bytes(h) + pat + body)
    print(f"wrote {path}: {len(h)+len(pat)+len(body)} bytes, {CH} ch, {ROWS} rows")


if __name__ == "__main__":
    main(sys.argv[1] if len(sys.argv) > 1 else "xm_hw_test.xm")
