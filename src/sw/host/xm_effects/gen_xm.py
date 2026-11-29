#!/usr/bin/env python3
"""Generate small XM files that exercise one FT2 behaviour at a time.

The sample is a short looped waveform, so a note has an easy-to-track pitch.
Cases are compared against libopenmpt 0.8.10 through its C API (host/ref_render).

Usage:
  gen_xm.py --list
  gen_xm.py --outdir DIR --all
  gen_xm.py --outdir DIR --case E1
  gen_xm.py OUT.xm --case E1 [--json OUT.json]
Also importable: CASES, build_case().
"""
import argparse
import json
import math
import os
import struct

SPEED = 6
BPM = 125
RATE = 48000
LOOP = 64
C4 = 49            # FT2 C-4: 8363 Hz for finetune 0
KEYOFF = 97
TICK = RATE * 2.5 / BPM          # 960 samples
ROW = TICK * SPEED               # 5760


def sine(n=LOOP, amp=100, period=None):
    p = period or n
    return [int(round(amp * math.sin(2.0 * math.pi * i / p))) for i in range(n)]


def ramp(n=LOOP, amp=100):
    return [int(round(amp * (2.0 * i / (n - 1) - 1.0))) for i in range(n)]


def square(n=LOOP, amp=100):
    return [amp if i < n // 2 else -amp for i in range(n)]


def delta8(vals):
    out = bytearray()
    old = 0
    for v in vals:
        v = max(-128, min(127, int(v)))
        out.append((v - old) & 0xFF)
        old = v
    return bytes(out)


def delta16(vals):
    out = bytearray()
    old = 0
    for v in vals:
        v = max(-32768, min(32767, int(v)))
        d = (v - old) & 0xFFFF
        out += struct.pack("<H", d)
        old = v
    return bytes(out)


class Sample:
    def __init__(self, vals=None, loop=True, pingpong=False, bits=8,
                 vol=64, pan=128, finetune=0, relnote=0, stereo=None,
                 loop_start=None, loop_len=None, adpcm=None, reserved=0):
        self.vals = vals if vals is not None else sine()
        self.loop = loop
        self.pingpong = pingpong
        self.bits = bits
        self.vol = vol
        self.pan = pan
        self.finetune = finetune
        self.relnote = relnote
        self.stereo = stereo          # (left vals, right vals) for a split sample
        self.loop_start = loop_start
        self.loop_len = loop_len
        self.adpcm = adpcm            # (delta table, nibbles) for reserved 0xAD
        self.reserved = reserved

    def header_and_data(self):
        if self.adpcm:
            # 4-bit ModPlug ADPCM: 16-byte signed delta table + nibble pairs,
            # low nibble first; the header length is the decoded frame count.
            table, nibbles = self.adpcm
            packed = bytearray()
            for i in range(0, len(nibbles), 2):
                lo = nibbles[i] & 0x0F
                hi = (nibbles[i + 1] & 0x0F) if i + 1 < len(nibbles) else 0
                packed.append(lo | (hi << 4))
            data = bytes([t & 0xFF for t in table]) + bytes(packed)
            hdr = bytearray(40)
            struct.pack_into("<III", hdr, 0, len(nibbles),
                             self.loop_start or 0, self.loop_len or len(nibbles))
            hdr[12] = self.vol & 0x7F
            hdr[13] = self.finetune & 0xFF
            hdr[14] = 0x01 if self.loop else 0
            hdr[15] = self.pan & 0xFF
            hdr[16] = self.relnote & 0xFF
            hdr[17] = 0xAD
            hdr[18:40] = b" " * 22
            return bytes(hdr) + data, len(nibbles)
        if self.stereo:
            l, r = self.stereo
            n = len(l)
            flags = 0x20 | (0x10 if self.bits == 16 else 0)
            data = (delta16(l) + delta16(r)) if self.bits == 16 else (delta8(l) + delta8(r))
            length = len(data)
            loop_start, loop_len = 0, length
            if not self.loop:
                flags &= ~0x20
        else:
            data = delta16(self.vals) if self.bits == 16 else delta8(self.vals)
            length = len(data)
            flags = 0x10 if self.bits == 16 else 0
            loop_start, loop_len = 0, length
        if self.loop:
            flags |= 0x02 if self.pingpong else 0x01
            if self.loop_start is not None:
                loop_start = self.loop_start
            if self.loop_len is not None:
                loop_len = self.loop_len
        else:
            loop_start = loop_len = 0
        hdr = bytearray(40)
        struct.pack_into("<III", hdr, 0, length, loop_start, loop_len)
        hdr[12] = self.vol & 0x7F
        hdr[13] = self.finetune & 0xFF
        hdr[14] = flags
        hdr[15] = self.pan & 0xFF
        hdr[16] = self.relnote & 0xFF
        hdr[17] = self.reserved & 0xFF
        hdr[18:40] = b" " * 22          # FT2 pads sample names with spaces
        return bytes(hdr) + data, length


def envelope(points, sustain=None, loop=None, enabled=True):
    """points: [(x, y)] in ticks. y is 0..64 for both volume and pan."""
    return dict(points=points, sustain=sustain, loop=loop, enabled=enabled)


class Instrument:
    def __init__(self, samples, keymap=None, vol_env=None, pan_env=None,
                 fade=0, autovib=(0, 0, 0, 0)):
        self.samples = samples
        self.keymap = keymap            # 96 entries, sample index or 0
        self.vol_env = vol_env
        self.pan_env = pan_env
        self.fade = fade
        self.autovib = autovib          # type, sweep, depth, rate

    def build(self):
        return b"".join(self.build_parts())

    def build_parts(self):
        """(header bytes, sample data) so the XM 1.02/1.03 layout can put the
        sample data after the patterns."""
        ns = len(self.samples)
        body = bytearray(263)
        body[4:26] = b" " * 22          # FT2 pads instrument names with spaces
        struct.pack_into("<I", body, 0, 263 if ns else 33)
        if ns:
            body[26] = 0
            struct.pack_into("<H", body, 27, ns)
            struct.pack_into("<I", body, 29, 40)
            km = self.keymap or [0] * 96
            for i in range(96):
                body[33 + i] = km[i] & 0xFF

            def write_env(off, env):
                if not env:
                    return 0
                pts = env["points"][:12]
                for i, (x, y) in enumerate(pts):
                    struct.pack_into("<HH", body, off + i * 4, x, y)
                return len(pts)

            nv = write_env(129, self.vol_env)
            np = write_env(177, self.pan_env)
            body[225] = nv
            body[226] = np
            if self.vol_env:
                body[227] = (self.vol_env["sustain"] if self.vol_env["sustain"] is not None else 0)
                body[228] = (self.vol_env["loop"][0] if self.vol_env["loop"] else 0)
                body[229] = (self.vol_env["loop"][1] if self.vol_env["loop"] else 0)
                body[233] = (1 if self.vol_env["enabled"] else 0)
                body[233] |= 2 if self.vol_env["sustain"] is not None else 0
                body[233] |= 4 if self.vol_env["loop"] else 0
            if self.pan_env:
                body[230] = (self.pan_env["sustain"] if self.pan_env["sustain"] is not None else 0)
                body[231] = (self.pan_env["loop"][0] if self.pan_env["loop"] else 0)
                body[232] = (self.pan_env["loop"][1] if self.pan_env["loop"] else 0)
                body[234] = (1 if self.pan_env["enabled"] else 0)
                body[234] |= 2 if self.pan_env["sustain"] is not None else 0
                body[234] |= 4 if self.pan_env["loop"] else 0
            body[235] = self.autovib[0] & 3
            body[236] = self.autovib[1] & 0xFF
            body[237] = self.autovib[2] & 0xFF
            body[238] = self.autovib[3] & 0xFF
            struct.pack_into("<H", body, 239, self.fade & 0xFFFF)
        if not ns:
            return (bytes(body[:33]), b"")   # an empty instrument is 33 bytes
        hdrs = b""
        data = b""
        for s in self.samples:
            h, _ = s.header_and_data()
            hdrs += h[:40]
            data += h[40:]
        return (bytes(body) + hdrs, data)


def pattern(rows, nch=1, nrows=64):
    data = bytearray()
    for r in range(nrows):
        row = rows[r] if r < len(rows) else None
        if row is None:
            cells = []
        elif isinstance(row, tuple):
            cells = [row]
        else:
            cells = row
        for c in range(nch):
            cell = cells[c] if c < len(cells) else None
            note, ins, vol, eff, par = cell if cell else (None, None, None, None, 0)
            body = bytearray()
            mask = 0
            if note is not None:
                mask |= 1
                body.append(note & 0xFF)
            if ins is not None:
                mask |= 2
                body.append(ins & 0xFF)
            if vol is not None:
                mask |= 4
                body.append(vol & 0xFF)
            if eff is not None:
                mask |= 8
                body.append(eff & 0xFF)
            if par is not None and eff is not None:
                mask |= 16
                body.append(par & 0xFF)
            if mask == 0:
                data.append(0x80)          # compressed cell with no fields
            else:
                data.append(0x80 | mask)
                data += body
    return bytes(data)


def make_xm(title, patterns, orders, instruments, channels=1, linear=True,
            restart=0, speed=SPEED, bpm=BPM, song_len=None, nrows=64,
            version=0x0104):
    hdr = bytearray(336)
    sig = b"Extended Module: "
    hdr[0:17] = sig
    t = title.encode("ascii", "replace")[:20]
    hdr[17:37] = (t + b" " * 20)[:20]   # FT2 pads the song name with spaces
    hdr[37] = 0x1A
    hdr[38:58] = b"FastTracker v2.00   "
    struct.pack_into("<H", hdr, 58, version)
    struct.pack_into("<I", hdr, 60, 276)
    struct.pack_into("<H", hdr, 64, song_len if song_len is not None else len(orders))
    struct.pack_into("<H", hdr, 66, restart)
    struct.pack_into("<H", hdr, 68, channels)
    struct.pack_into("<H", hdr, 70, len(patterns))
    struct.pack_into("<H", hdr, 72, len(instruments))
    struct.pack_into("<H", hdr, 74, 1 if linear else 0)
    struct.pack_into("<H", hdr, 76, speed)
    struct.pack_into("<H", hdr, 78, bpm)
    for i, o in enumerate(orders[:256]):
        hdr[80 + i] = o
    pats = bytearray()
    for p in patterns:
        ph = bytearray(9)
        struct.pack_into("<I", ph, 0, 9)
        ph[4] = 0
        if version == 0x0102:
            ph[5] = (nrows - 1) & 0xFF
            struct.pack_into("<H", ph, 6, len(p))
        else:
            struct.pack_into("<H", ph, 5, nrows)
            struct.pack_into("<H", ph, 7, len(p))
        pats += ph + p
    out = bytearray(hdr)
    if version < 0x0104:
        # XM 1.02/1.03: instruments, patterns, then all sample data
        ins_hdr = bytearray()
        ins_data = bytearray()
        for ins in instruments:
            h, d = ins.build_parts()
            ins_hdr += h
            ins_data += d
        out += ins_hdr + pats + ins_data
    else:
        out += pats
        for ins in instruments:
            out += ins.build()
    return bytes(out)


def note(n, ins=None, vol=None, eff=None, par=0):
    return (n, ins, vol, eff, par if eff is not None else None)


def rows(*cells):
    """cells: list of (row, cell) or default rows from a dict {row: cell}."""
    out = []
    for item in cells:
        r, cell = item
        while len(out) <= r:
            out.append(None)
        out[r] = cell
    return out


def single_instrument(**kw):
    return Instrument([Sample()], **kw)


def one_channel_case(pattern_rows, instruments=None, orders=(0,), linear=True,
                     restart=0, segments=None, effect="", speed=SPEED, bpm=BPM,
                     song_len=None, nrows=64, no_pitch=False, repeat=False,
                     rms_tol=None):
    pats = [pattern(pattern_rows, nrows=nrows)]
    if instruments is None:
        instruments = [single_instrument()]
    xm = make_xm("case", pats, list(orders), instruments, linear=linear,
                 restart=restart, speed=speed, bpm=bpm, song_len=song_len,
                 nrows=nrows)
    segs = segments or [dict(row="all", start=0, end=int(8 * RATE))]
    return xm, dict(name="case", effect=effect, segments=segs,
                    no_pitch=no_pitch, repeat=repeat, rms_tol=rms_tol)


def seg(row0, row1, label=None):
    return dict(row=label or ("r%d" % row0), start=int(row0 * ROW),
                end=int(row1 * ROW))


# ---------------------------------------------------------------- cases

def case_base():
    return one_channel_case(rows((0, note(C4, 1))), effect="note C-4, no effect")


def case_amiga():
    return one_channel_case(rows((0, note(C4 + 3, 1))), linear=False,
                            effect="Amiga (non-linear) periods, E-4")


def case_finetune():
    s = Sample(finetune=64, relnote=0)
    ins = Instrument([s])
    return one_channel_case(rows((0, note(C4, 1))), [ins],
                            effect="finetune +64 (high nibble 4)")


def case_finetune_neg():
    ins = Instrument([Sample(finetune=-37)])
    return one_channel_case(rows((0, note(C4, 1))), [ins],
                            effect="finetune -37 (precision truncation)")


def case_finetune3():
    ins = Instrument([Sample(finetune=-3)])
    return one_channel_case(rows((0, note(C4, 1))), [ins],
                            effect="finetune -3: FT2 drops the low three bits")


def case_finetune_mix():
    ins = Instrument([Sample(finetune=-37, relnote=5)])
    return one_channel_case(rows((0, note(C4, 1))), [ins],
                            effect="finetune -37 and relative note +5")


def case_relnote():
    s = Sample(relnote=-12)
    ins = Instrument([s])
    return one_channel_case(rows((0, note(C4, 1))), [ins],
                            effect="relative note -12")


def case_keymap():
    a = Sample(sine(), vol=64)
    b = Sample(sine(period=32), vol=64)
    km = [0] * 96
    for i in range(48, 96):
        km[i] = 1
    ins = Instrument([a, b], keymap=km)
    return one_channel_case(rows((0, note(37, 1)), (2, note(61, 1))), [ins],
                            effect="two samples keyed by note (C-3 / C-5)")


def case_volume_only():
    # second note has no instrument number: keeps the old volume/panning
    ins = Instrument([Sample(vol=64)], vol_env=None)
    return one_channel_case(rows((0, note(C4, 1)), (1, note(C4, None, 0x30)),
                                 (2, note(C4, None))), [ins],
                            effect="note without instrument keeps vol/pan")


def case_pan0():
    ins = Instrument([Sample(pan=0)])
    return one_channel_case(rows((0, note(C4, 1))), [ins],
                            effect="sample pan 0 = hard left")


def case_pan128():
    ins = Instrument([Sample(pan=128)])
    return one_channel_case(rows((0, note(C4, 1))), [ins],
                            effect="sample pan 128 = centre (FT2 law)")


def case_pan255():
    ins = Instrument([Sample(pan=255)])
    return one_channel_case(rows((0, note(C4, 1))), [ins],
                            effect="sample pan 255 = hard right")


def case_pingpong():
    ins = Instrument([Sample(ramp(), pingpong=True)])
    return one_channel_case(rows((0, note(C4, 1))), [ins],
                            effect="ping-pong loop")


def case_pingpong_odd():
    # an odd loop length: the turnaround frames repeat, so the period is
    # exactly 2*llen frames (this is what the hardware mirror must reproduce)
    vals = sine(128)
    ins = Instrument([Sample(vals, pingpong=True, loop_start=16, loop_len=31)])
    return one_channel_case(rows((0, note(C4, 1))), [ins],
                            effect="ping-pong loop, odd length 31")


def case_pingpong_long():
    # a long loop: the software reflection must wrap the position exactly
    vals = sine(140000)
    ins = Instrument([Sample(vals, pingpong=True, loop_start=1000,
                             loop_len=130000, loop=True)])
    return one_channel_case(rows((0, note(C4, 1)), (2, note(C4 + 7, 1))), [ins],
                            effect="ping-pong loop, long loop (130000 frames)")


def case_pingpong_intro():
    # a loud one-shot intro followed by a quiet ping-pong loop: the intro must
    # play once, in full, before the loop starts (it used to be skipped after
    # the first block when loop_start > 0)
    vals = [90] * 2000 + [10] * 500 + [20] * 500
    ins = Instrument([Sample(vals, pingpong=True, loop_start=2000, loop_len=1000)])
    return one_channel_case(rows((0, note(C4, 1))), [ins],
                            effect="ping-pong loop after a one-shot intro",
                            segments=[dict(row="intro", start=0, end=int(0.3 * RATE)),
                                      dict(row="loop", start=int(0.7 * RATE), end=int(2.5 * RATE))])


def case_loop_offset():
    vals = sine(128)
    ins = Instrument([Sample(vals, loop_start=32, loop_len=64)])
    return one_channel_case(rows((0, note(C4, 1))), [ins],
                            effect="forward loop with loop start 32 / length 64")


def case_pingpong_offset():
    vals = sine(128)
    ins = Instrument([Sample(vals, pingpong=True, loop_start=32, loop_len=64)])
    return one_channel_case(rows((0, note(C4, 1))), [ins],
                            effect="ping-pong loop with loop start 32 / length 64")


def case_stereo():
    l = sine()
    r = sine(period=32)
    ins = Instrument([Sample(stereo=(l, r))])
    return one_channel_case(rows((0, note(C4, 1))), [ins],
                            effect="stereo split sample (L and R differ)")


def case_venv_sustain():
    env = envelope([(0, 64), (4, 32), (8, 64)], sustain=1)
    ins = Instrument([Sample()], vol_env=env)
    return one_channel_case(rows((0, note(C4, 1))), [ins],
                            effect="volume envelope, sustain point 1",
                            segments=[seg(0, 2), seg(2, 6), seg(6, 12)])


def case_venv_release():
    env = envelope([(0, 64), (16, 0)], sustain=1)
    ins = Instrument([Sample()], vol_env=env, fade=512)
    return one_channel_case(rows((0, note(C4, 1)), (3, note(KEYOFF))), [ins],
                            effect="key-off releases a sustained envelope + fade",
                            segments=[seg(0, 3), seg(3, 8), seg(8, 14)])


def case_keyoff_noenv():
    ins = Instrument([Sample()], fade=4096)
    return one_channel_case(rows((0, note(C4, 1)), (2, note(KEYOFF))), [ins],
                            effect="key-off without volume envelope = note cut",
                            segments=[seg(0, 2), seg(2, 8)])


def case_keyoff_instr():
    return one_channel_case(rows((0, note(C4, 1, 0x30)),
                                 (1, note(KEYOFF, 1)),
                                 (3, note(None, None, 0x20))),
                            effect="key-off + instrument is not a note cut",
                            segments=[seg(0, 1), seg(1, 3), seg(3, 5)])


def case_keyoff_volcol():
    return one_channel_case(rows((0, note(C4, 1, 0x20)),
                                 (1, note(KEYOFF, None, 0x10)),
                                 (3, note(None, None, 0x30))),
                            effect="key-off + volume column is not a note cut",
                            segments=[seg(0, 1), seg(1, 3), seg(3, 5)])


def case_venv_decay():
    env = envelope([(0, 64), (60, 0)])
    ins = Instrument([Sample()], vol_env=env)
    return one_channel_case(rows((0, note(C4, 1))), [ins],
                            effect="volume envelope decay over 60 ticks",
                            segments=[seg(r, r + 1) for r in range(0, 11)])


def case_panenv():
    env = envelope([(0, 32), (8, 0), (16, 64)], sustain=1)
    ins = Instrument([Sample(pan=128)], pan_env=env)
    return one_channel_case(rows((0, note(C4, 1))), [ins],
                            effect="panning envelope 32 -> 0 -> 64",
                            segments=[seg(0, 3), seg(3, 6), seg(6, 10)])


def case_panenv_loop():
    env = envelope([(0, 32), (11, 8), (32, 56), (49, 32)], loop=(0, 3))
    ins = Instrument([Sample(pan=174)], pan_env=env)
    return one_channel_case(rows((0, note(C4, 1))), [ins],
                            effect="looping pan envelope from a right-panned sample",
                            segments=[seg(r, r + 4) for r in range(0, 60, 4)])


def case_env_escape():
    env = envelope([(0, 64), (8, 40), (16, 0)], sustain=2, loop=(1, 2))
    ins = Instrument([Sample()], vol_env=env)
    return one_channel_case(rows((0, note(C4, 1)), (3, note(KEYOFF))), [ins],
                            effect="loop end == sustain point, key-off stops the loop",
                            segments=[seg(0, 3), seg(4, 6), seg(8, 12)])


def case_pan_sustain():
    env = envelope([(0, 32), (8, 0), (16, 64)], sustain=1, loop=(0, 2))
    ins = Instrument([Sample(pan=128)], pan_env=env)
    return one_channel_case(rows((0, note(C4, 1))), [ins],
                            effect="pan envelope freezes at its sustain point",
                            segments=[seg(1, 3), seg(4, 6), seg(8, 12)])


def case_autovib():
    ins = Instrument([Sample()], autovib=(0, 0, 40, 8))
    return one_channel_case(rows((0, note(C4, 1))), [ins],
                            effect="instrument auto-vibrato sine depth 40 rate 8",
                            segments=[seg(0, 4)])


def case_autovib_sweep():
    ins = Instrument([Sample()], autovib=(0, 43, 15, 25))
    return one_channel_case(rows((0, note(C4, 1))), [ins],
                            effect="auto-vibrato sine sweep 43 depth 15 rate 25",
                            segments=[seg(0, 10), seg(10, 20), seg(20, 40)])


def case_autovib_square():
    ins = Instrument([Sample()], autovib=(1, 0, 14, 63))
    return one_channel_case(rows((0, note(C4, 1))), [ins],
                            effect="auto-vibrato square depth 14 rate 63",
                            segments=[seg(0, 10), seg(10, 20)])


def case_autovib_ramp():
    ins = Instrument([Sample()], autovib=(2, 6, 12, 40))
    return one_channel_case(rows((0, note(C4, 1))), [ins],
                            effect="auto-vibrato ramp-up sweep 6 depth 12 rate 40",
                            segments=[seg(0, 10), seg(10, 20)])


def case_G():
    return one_channel_case(rows((0, note(C4, 1)), (1, note(None, None, None, 0x10, 16)),
                                 (2, note(None, None, None, 0x10, 64))),
                            effect="Gxx set global volume",
                            segments=[seg(0, 1), seg(1, 2), seg(2, 4)])


def case_H():
    return one_channel_case(rows((0, note(C4, 1)), (1, note(None, None, None, 0x11, 0x30)),
                                 (2, note(None, None, None, 0x11, 0x03)),
                                 (3, note(None, None, None, 0x11, 0x00))),
                            effect="Hxx global volume slide + memory",
                            segments=[seg(0, 1), seg(1, 2), seg(2, 4)])


def case_L():
    return one_channel_case(rows((0, note(C4, 1)), (1, note(None, None, None, 0x13, 0x20)),
                                 (2, note(None, None, None, 0x13, 0x02)),
                                 (3, note(None, None, None, 0x13, 0x00))),
                            effect="Lxx panning slide + memory",
                            segments=[seg(0, 1), seg(1, 2), seg(2, 4)])


def case_K():
    env = envelope([(0, 64), (32, 0)], sustain=0)
    ins = Instrument([Sample()], vol_env=env, fade=256)
    return one_channel_case(rows((0, note(C4, 1)), (2, note(None, None, None, 0x14, 3))),
                            [ins], effect="Kxx key-off at tick 3",
                            segments=[seg(0, 2), seg(2, 4), seg(4, 8)])


def case_R():
    return one_channel_case(rows((0, note(C4, 1)), (1, note(None, None, None, 0x1B, 0x32)),
                                 (2, note(None, None, None, 0x1B, 0x00))),
                            effect="Rxx retrigger (3 ticks, volume -2) + memory",
                            segments=[seg(0, 1), seg(1, 3)], no_pitch=True)


def case_T():
    return one_channel_case(rows((0, note(C4, 1)), (1, note(None, None, None, 0x1D, 0x32))),
                            effect="Txx tremor (on 3 / off 2)",
                            segments=[seg(0, 4)], no_pitch=True)


def case_tremolo():
    return one_channel_case(rows((0, note(C4, 1)), (1, note(None, None, None, 0x07, 0x83))),
                            effect="0x07 tremolo speed 8 depth 3",
                            segments=[seg(0, 4)])


def case_trem_deep():
    return one_channel_case(rows((0, note(C4, 1)), (1, note(None, None, None, 0x07, 0x8F))),
                            effect="0x07 tremolo speed 8 depth 15, per-row envelope",
                            segments=[seg(r, r + 1) for r in range(0, 6)])


def case_trem_ramp():
    cells = [(0, note(C4, 1)), (1, note(None, None, None, 0x0E, 0x71)),
             (2, note(None, None, None, 0x07, 0x8F))]
    for r in range(3, 6):
        cells.append((r, note(None, None, None, 0x07, 0x8F)))
    return one_channel_case(rows(*cells),
                            effect="E7x waveform 1 (ramp) + tremolo depth 15",
                            segments=[seg(r, r + 1) for r in range(2, 6)])


def case_E1():
    return one_channel_case(rows((0, note(C4, 1)), (1, note(None, None, None, 0x0E, 0x14)),
                                 (2, note(None, None, None, 0x0E, 0x24))),
                            effect="E1x/E2x fine portamento",
                            segments=[seg(0, 1), seg(1, 2), seg(2, 4)])


def case_E9():
    decay = [int(100 - 90.0 * (i % 1024) / 1023) for i in range(1024)]
    ins = Instrument([Sample(decay, loop=True)])
    return one_channel_case(rows((0, note(C4, 1)), (2, note(None, None, None, 0x0E, 0x93))),
                            [ins], effect="E9x retrigger every 3 ticks (loop with a decay)",
                            segments=[seg(0, 3), seg(3, 6)], no_pitch=True)


def case_EAEB():
    return one_channel_case(rows((0, note(C4, 1, 0x40)),
                                 (2, note(None, None, None, 0x0E, 0xAF)),
                                 (4, note(None, None, None, 0x0E, 0xBF))),
                            effect="EAx/EBx fine volume slide",
                            segments=[seg(0, 2), seg(2, 4), seg(4, 6)])


def case_ECED():
    return one_channel_case(rows((0, note(C4, 1)),
                                 (2, note(None, None, None, 0x0E, 0xC3)),
                                 (4, note(C4, 1, None, 0x0E, 0xD2))),
                            effect="ECx note cut / EDx note delay",
                            segments=[seg(0, 2), seg(2, 4), seg(4, 6)], no_pitch=True)


def case_EE():
    return one_channel_case(rows((0, note(C4, 1, None, 0x0E, 0xE2)),
                                 (1, note(C4 + 7, 1)), (2, note(C4 + 12, 1))),
                            effect="EEx pattern delay (2 extra rows)",
                            segments=[seg(0, 1), seg(1, 2), seg(2, 4), seg(4, 6)])
 

def case_E5():
    return one_channel_case(rows((0, note(C4, 1, None, 0x0E, 0x5C)),
                                 (2, note(C4, 1, None, 0x0E, 0x50)),
                                 (4, note(C4, 1, None, 0x0E, 0x58))),
                            effect="E5x set finetune (E5C, E50, E58)",
                            segments=[seg(0, 2), seg(2, 4), seg(4, 6)])


def case_vib_rand():
    cells = [(0, note(C4, 1)), (1, note(None, None, None, 0x0E, 0x43))]
    for r in range(2, 8):
        cells.append((r, note(None, None, None, 0x04, 0x84)))
    return one_channel_case(rows(*cells),
                            effect="E4x waveform 3 (random) + vibrato",
                            segments=[seg(2, 4), seg(4, 6), seg(6, 8)])


def case_vib_long():
    """A long vibrato run (depth 1 = 4 period units like an32's 0491) over a
    looped sample, with a new note in the middle: the new note restarts the
    waveform (Snd_fx.cpp:2212), and the LFO phase of the rows after it must not
    depend on the rows before."""
    cells = [(0, note(C4, 1)), (1, note(None, None, None, 0x04, 0x91))]
    for r in range(2, 32):
        cells.append((r, note(None, None, None, 0x04, 0x00)))
    cells.append((8, note(None, None, None, 0x04, 0x02)))       # depth 2
    cells.append((12, note(None, None, None, 0x04, 0x03)))      # depth 3
    cells.append((16, note(C4, None, None, 0x04, 0x00)))        # a new note
    cells.append((20, note(None, None, None, 0x06, 0x01)))      # vibrato + volslide
    cells.append((24, note(None, None, None, 0x06, 0x00)))
    return one_channel_case(rows(*cells), speed=2,
                            effect="vibrato depth 1 speed 9 over 32 rows, speed 2, a new note at r16",
                            segments=[seg(0, 2), seg(2, 8), seg(8, 16), seg(16, 24), seg(24, 32)])


def case_s16():
    ins = Instrument([Sample(bits=16)])
    return one_channel_case(rows((0, note(C4, 1))), [ins],
                            effect="16-bit sample (native int16 path)")


def case_s16_pp():
    ins = Instrument([Sample(bits=16, pingpong=True)])
    return one_channel_case(rows((0, note(C4, 1))), [ins],
                            effect="16-bit ping-pong sample")


def case_E6():
    return one_channel_case(rows((0, note(C4, 1, None, 0x0E, 0x60)),
                                 (1, note(C4 + 4, 1)),
                                 (2, note(None, None, None, 0x0E, 0x61)),
                                 (3, note(C4 + 7, 1)),
                                 (4, note(None, None, None, 0x0E, 0x62))),
                            effect="E6x pattern loop over rows 1-2",
                            segments=[seg(0, 2), seg(2, 6), seg(6, 9)])


def case_porta_mem():
    return one_channel_case(rows((0, note(C4, 1)),
                                 (1, note(None, None, None, 0x01, 0x08)),
                                 (2, note(None, None, None, 0x01, 0x00)),
                                 (3, note(None, None, None, 0x02, 0x10)),
                                 (4, note(None, None, None, 0x02, 0x00)),
                                 (5, note(None, None, None, 0x01, 0x00))),
                            effect="1xx/2xx separate effect memory",
                            segments=[seg(1, 2), seg(2, 3), seg(3, 4), seg(4, 5), seg(5, 6)])


def case_volcol_pan():
    return one_channel_case(rows((0, note(C4, 1, 0x40)),
                                 (1, note(None, None, 0xD4)),
                                 (2, note(None, None, 0xE4))),
                            effect="volume column pan slide (Dx/Ex)",
                            segments=[seg(0, 1), seg(1, 2), seg(2, 4)])


def case_arp_slide():
    return one_channel_case(rows((0, note(C4, 1)),
                                 (1, note(None, None, None, 0x01, 0x20)),
                                 (2, note(None, None, None, 0x01, 0x20)),
                                 (3, note(None, None, None, 0x00, 0x47))),
                            effect="arpeggio after a portamento (from the slid period)",
                            segments=[seg(0, 3), seg(3, 4), seg(4, 6)])


def case_porta_target():
    return one_channel_case(rows((0, note(C4, 1)),
                                 (1, note(C4 + 4, None, None, 0x03, 0x30)),
                                 (2, note(C4 + 4, None, None, 0x03, 0x30)),
                                 (3, note(C4 + 7, None)),
                                 (4, note(None, None, None, 0x03, 0x30))),
                            effect="portamento target survives a plain note",
                            segments=[seg(1, 2), seg(2, 3), seg(3, 4), seg(4, 6)])


def case_porta_reached():
    return one_channel_case(rows((0, note(C4, 1)),
                                 (1, note(C4 + 1, None, None, 0x03, 0xFF)),
                                 (2, note(C4 + 1, None, None, 0x03, 0xFF)),
                                 (3, note(None, None, None, 0x03, 0xFF)),
                                 (4, note(None, None, None, 0x03, 0xFF))),
                            effect="portamento reaches the target from below",
                            segments=[seg(1, 2), seg(3, 4), seg(4, 5)])


def case_retrig_mem():
    return one_channel_case(rows((0, note(C4, 1)),
                                 (1, note(None, None, None, 0x1B, 0x32)),
                                 (2, note(None, None, None, 0x1B, 0x00))),
                            effect="Rxy nibble memory (R32 then R00)",
                            segments=[seg(1, 2), seg(2, 4)], no_pitch=True)


def case_volcol_d0():
    return one_channel_case(rows((0, note(C4, 1, 0x40)),
                                 (1, note(None, None, 0xD0))),
                            effect="volume column D0 (pan slide left, zero) sets pan 0",
                            segments=[seg(0, 1), seg(1, 3)])


def case_volcol_setpan():
    return one_channel_case(rows((0, note(C4, 1, 0xC0)),
                                 (2, note(C4, 1, 0xC8)),
                                 (4, note(C4, 1, 0xCF))),
                            effect="volume column pan 0xCx (0, 8, 15 -> 0/128/240)",
                            segments=[seg(0, 2), seg(2, 4), seg(4, 6)])


def case_orders_empty():
    r0 = rows((0, note(C4, 1, 0x40)))
    xm = make_xm("case", [pattern(r0)], [], [single_instrument()],
                 song_len=0)
    return xm, dict(name="case", effect="empty order list plays pattern 0",
                    segments=[dict(row="all", start=0, end=int(3 * RATE))])


def case_keymap_bad():
    a = Sample()
    b = Sample()
    km = [0] * 96
    for i in range(60, 96):
        km[i] = 2                      # >= numSamples: no sample -> silence
    ins = Instrument([a, b], keymap=km)
    return one_channel_case(rows((0, note(49, 1)), (2, note(73, 1))), [ins],
                            effect="invalid key map slot falls back to the first sample",
                            segments=[seg(0, 2), seg(2, 4)])


def case_transpose_limit():
    ins = Instrument([Sample(relnote=100)])
    return one_channel_case(rows((0, note(96, 1))), [ins],
                            effect="note+relative note outside the FT2 range is ignored",
                            segments=[dict(row="all", start=0, end=int(2 * RATE))])


def case_pattern_loop_ch():
    """E6x is per channel: channel 0 loops 3 times, channel 1 five times, so
    rows 0-2 run five times (a global loop counter would stop after three)."""
    r = rows((0, [note(C4, 1, 0x40, 0x0E, 0x60), note(C4 - 5, 1, 0x30, 0x0E, 0x60)]),
             (1, [note(C4 + 4, 1, 0x40), None]),
             (2, [note(C4 + 7, 1, 0x40, 0x0E, 0x62), note(C4 - 5, None, 0x30, 0x0E, 0x65)]),
             (4, [note(C4 + 12, 1, 0x40), None]))
    pats = [pattern(r, nch=2, nrows=8)]
    xm = make_xm("case", pats, [0], [single_instrument()], channels=2, nrows=8)
    P = int(3 * ROW)                     # one pass over rows 0-2
    return xm, dict(name="case", effect="per-channel pattern loop counts",
                    segments=[dict(row="p1", start=0, end=P),
                              dict(row="p3", start=2 * P, end=3 * P),
                              dict(row="p4", start=3 * P, end=4 * P),
                              dict(row="p5", start=4 * P, end=5 * P),
                              dict(row="end", start=9 * P, end=11 * P)])


def case_loop_e60_restart():
    """kFT2LoopE60Restart: the next pattern starts on the row of the last E60."""
    r0 = rows((0, note(C4, 1, 0x40)),
              (2, note(C4, None, None, 0x0E, 0x60)))
    r1 = rows((0, note(C4, 1, 0x40)),
              (1, note(C4 + 2, 1, 0x40)),
              (2, note(C4 + 4, 1, 0x40)),
              (3, note(C4 + 5, 1, 0x40)))
    pats = [pattern(r0, nrows=4), pattern(r1, nrows=4)]
    xm = make_xm("case", pats, [0, 1], [single_instrument()], nrows=4)
    return xm, dict(name="case", effect="next pattern starts on the last E60 row",
                    segments=[dict(row="p0", start=0, end=int(4 * ROW)),
                              dict(row="p1a", start=int(4 * ROW), end=int(6 * ROW)),
                              dict(row="p1b", start=int(6 * ROW), end=int(8 * ROW))])


def case_sample_end_ofs():
    vals = [0] * 4 + [9000] * 28
    ins = Instrument([Sample(vals, loop=False, bits=16)])
    return one_channel_case(rows((0, note(25, 1))), [ins],
                            effect="end-of-sample DC offset decays instead of cutting",
                            segments=[dict(row="end", start=650, end=1350)])


def case_xm_ver103():
    r0 = rows((0, note(C4, 1)),
              (1, note(C4 + 4, 1)),
              (2, note(C4 + 7, 1)))
    xm = make_xm("case", [pattern(r0)], [0], [single_instrument()],
                 version=0x0103)
    return xm, dict(name="case", effect="XM 1.03: patterns stored after the instruments",
                    segments=[seg(0, 1), seg(1, 2), seg(2, 3)])


def case_xm_ver102():
    r0 = rows((0, note(C4, 1, 0x40)),
              (100, note(C4 + 7, 1, 0x40)))
    xm = make_xm("case", [pattern(r0, nrows=200)], [0], [single_instrument()],
                 version=0x0102, nrows=200)
    return xm, dict(name="case", effect="XM 1.02: row count is a byte, +1",
                    segments=[seg(0, 2), seg(100, 102)])


def _tracker_case(name, ins, effect, name_bytes=None, segments=None):
    xm, info = one_channel_case(rows((0, note(C4 + 12, 1)), (2, note(C4 + 16, 1))),
                                [ins], effect=effect, segments=segments)
    if name_bytes:
        b = bytearray(xm)
        b[38:58] = (name_bytes.encode()[:20] + b" " * 20)[:20]
        xm = bytes(b)
    return xm, info


def case_mix_clone():
    # reserved > 22 in a sample header makes libopenmpt call the file a clone:
    # the mix levels drop to Compatible (linear panning) but the quirks stay on
    return _tracker_case("clone", Instrument([Sample(reserved=0x21)]),
                         "XM clone detection: Compatible mix levels (linear pan)")


def case_mix_clone_pan():
    return _tracker_case("clone_pan", Instrument([Sample(reserved=0x21, pan=64)]),
                         "Compatible mix levels: linear panning at pan 64")


def case_mix_original():
    # ModPlug's tracker string: Original mix levels (2/3) and no FT2 quirks
    return _tracker_case("orig", Instrument([Sample()]),
                         "ModPlug tracker string: Original mix levels",
                         name_bytes="FastTracker v 2.00  ")


def case_mix_unknown():
    return _tracker_case("unk", Instrument([Sample()]),
                         "unknown tracker: Compatible mix levels",
                         name_bytes="SomeOther Tracker   ")


def case_mix_original_keyoff():
    # Original mix levels also clear every FT2 playBehaviour, so a key-off next
    # to a volume column is a plain note cut here (kFT2KeyOff is off)
    r = rows((0, note(C4, 1, 0x40)),
             (1, note(KEYOFF, None, 0x20)),
             (3, note(None, None, 0x30)))
    xm, info = one_channel_case(r, effect="Original: key-off + volume column cuts")
    b = bytearray(xm)
    b[38:58] = b"FastTracker v 2.00  "
    return bytes(b), info


def case_adpcm():
    # +64 once, hold, -64 once, hold: a square wave with a 32-frame period
    table = [64, 0, 0, 0, 0, 0, 0, 0, -64, 0, 0, 0, 0, 0, 0, 0]
    nibbles = [0] + [2] * 15 + [8] + [2] * 15 + [0] + [2] * 15 + [8] + [2] * 15
    ins = Instrument([Sample(adpcm=(table, nibbles))])
    return one_channel_case(rows((0, note(C4, 1))), [ins],
                            effect="ModPlug 4-bit ADPCM sample (reserved 0xAD)",
                            segments=[seg(0, 1), seg(1, 3), seg(4, 6)])


def case_order_restart():
    r0 = rows((0, note(C4, 1, 0x40)))
    r1 = rows((0, note(C4 + 12, 1, 0x40)))
    pats = [pattern(r0), pattern(r1)]
    ins = [single_instrument()]
    xm = make_xm("case", pats, [0, 1], ins, restart=0, nrows=8)
    return xm, dict(name="case", effect="order list end -> restart 0",
                    segments=[seg(0, 8), seg(8, 16), seg(16, 24)], repeat=True)


def case_invalid_order():
    r0 = rows((0, note(C4, 1, 0x40)))
    r1 = rows((0, note(C4 + 12, 1, 0x40)))
    pats = [pattern(r0), pattern(r1)]
    ins = [single_instrument()]
    xm = make_xm("case", pats, [0, 9], ins, nrows=8)
    return xm, dict(name="case", effect="order pointing past the patterns",
                    segments=[seg(0, 8), seg(8, 16)], repeat=True)


def case_short_instrument():
    """A 28-byte instrument header: below the fixed part, so numSamples is not
    stored.  FT2/libopenmpt then fall back to their non-FT2 mix levels, hence
    the loose RMS tolerance: the point is that instrument 3 still loads."""
    pat = pattern(rows((0, note(C4, 3)), (1, note(C4 + 7, 3))))
    good = single_instrument()
    xm = bytearray(make_xm("case", [pat], [0], [good, good, good]))
    empty = bytearray(28)
    struct.pack_into("<I", empty, 0, 28)
    start = 336 + 9 + len(pat) + len(good.build())
    xm = bytes(xm[:start]) + bytes(empty) + bytes(xm[start:])
    return xm, dict(name="case", effect="28-byte instrument header, instrument 3 must load",
                    segments=[seg(0, 1), seg(1, 2)], rms_tol=8.0)


def case_broken_instrument():
    pat = pattern(rows((0, note(C4, 1)), (1, note(C4 + 7, 1))))
    good = single_instrument()
    xm = bytearray(make_xm("case", [pat], [0], [good, good]))
    # between instrument 1 and 2 put a header of 8 bytes: too short to be valid.
    # Instrument 3 must still load, so the parser may not break out of the loop.
    empty = bytearray(33)
    struct.pack_into("<I", empty, 0, 33)
    start = 336 + 9 + len(pat) + len(good.build())
    xm = bytes(xm[:start]) + bytes(empty) + bytes(xm[start:])
    rr = rows((0, note(C4, 3)), (1, note(C4 + 7, 3)))
    xm2 = bytearray(make_xm("case", [pattern(rr)], [0], [good, good, good]))
    start = 336 + 9 + len(pattern(rr)) + len(good.build())
    empty = bytearray(33)
    struct.pack_into("<I", empty, 0, 33)
    xm2 = bytes(xm2[:start]) + bytes(empty) + bytes(xm2[start:])
    return bytes(xm2), dict(name="case", effect="empty (33-byte) instrument, instrument 3 must load",
                            segments=[seg(0, 1), seg(1, 2)])


CASES = {
    "base": case_base,
    "amiga": case_amiga,
    "finetune": case_finetune,
    "finetune_neg": case_finetune_neg,
    "finetune3": case_finetune3,
    "finetune_mix": case_finetune_mix,
    "relnote": case_relnote,
    "keymap": case_keymap,
    "volume_only": case_volume_only,
    "pan0": case_pan0,
    "pan128": case_pan128,
    "pan255": case_pan255,
    "pingpong": case_pingpong,
    "stereo": case_stereo,
    "loop_offset": case_loop_offset,
    "pingpong_offset": case_pingpong_offset,
    "pingpong_odd": case_pingpong_odd,
    "pingpong_long": case_pingpong_long,
    "pingpong_intro": case_pingpong_intro,
    "venv_sustain": case_venv_sustain,
    "venv_decay": case_venv_decay,
    "venv_release": case_venv_release,
    "keyoff_noenv": case_keyoff_noenv,
    "keyoff_instr": case_keyoff_instr,
    "keyoff_volcol": case_keyoff_volcol,
    "panenv": case_panenv,
    "panenv_loop": case_panenv_loop,
    "autovib": case_autovib,
    "env_escape": case_env_escape,
    "pan_sustain": case_pan_sustain,
    "autovib_sweep": case_autovib_sweep,
    "autovib_square": case_autovib_square,
    "autovib_ramp": case_autovib_ramp,
    "G": case_G,
    "H": case_H,
    "L": case_L,
    "K": case_K,
    "R": case_R,
    "T": case_T,
    "tremolo": case_tremolo,
    "trem_deep": case_trem_deep,
    "trem_ramp": case_trem_ramp,
    "E1": case_E1,
    "E9": case_E9,
    "EAEB": case_EAEB,
    "ECED": case_ECED,
    "EE": case_EE,
    "E5": case_E5,
    "vib_rand": case_vib_rand,
    "vib_long": case_vib_long,
    "s16": case_s16,
    "s16_pp": case_s16_pp,
    "E6": case_E6,
    "porta_mem": case_porta_mem,
    "volcol_pan": case_volcol_pan,
    "volcol_setpan": case_volcol_setpan,
    "arp_slide": case_arp_slide,
    "porta_target": case_porta_target,
    "porta_reached": case_porta_reached,
    "retrig_mem": case_retrig_mem,
    "volcol_d0": case_volcol_d0,
    "order_restart": case_order_restart,
    "adpcm": case_adpcm,
    "mix_clone": case_mix_clone,
    "mix_clone_pan": case_mix_clone_pan,
    "mix_original": case_mix_original,
    "mix_unknown": case_mix_unknown,
    "mix_orig_keyoff": case_mix_original_keyoff,
    "xm_ver103": case_xm_ver103,
    "xm_ver102": case_xm_ver102,
    "sample_end_ofs": case_sample_end_ofs,
    "pattern_loop_ch": case_pattern_loop_ch,
    "loop_e60_restart": case_loop_e60_restart,
    "orders_empty": case_orders_empty,
    "keymap_bad": case_keymap_bad,
    "transpose_limit": case_transpose_limit,
    "invalid_order": case_invalid_order,
    "broken_instrument": case_broken_instrument,
    "short_instrument": case_short_instrument,
}


def build_case(name):
    xm, info = CASES[name]()
    info["name"] = name
    return xm, info


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("out", nargs="?")
    ap.add_argument("--outdir")
    ap.add_argument("--case")
    ap.add_argument("--all", action="store_true")
    ap.add_argument("--json")
    ap.add_argument("--list", action="store_true")
    a = ap.parse_args()
    if a.list:
        for k in CASES:
            print(k, ":", build_case(k)[1]["effect"])
        return
    names = list(CASES) if a.all else ([a.case] if a.case else [])
    if a.out and a.case:
        xm, info = build_case(a.case)
        open(a.out, "wb").write(xm)
        if a.json:
            json.dump(info, open(a.json, "w"), indent=1)
        return
    if not a.outdir or not names:
        ap.error("need --outdir and --all/--case, or OUT with --case")
    os.makedirs(a.outdir, exist_ok=True)
    for n in names:
        xm, info = build_case(n)
        open(os.path.join(a.outdir, n + ".xm"), "wb").write(xm)
        json.dump(info, open(os.path.join(a.outdir, n + ".json"), "w"), indent=1)


if __name__ == "__main__":
    main()
