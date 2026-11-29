#!/usr/bin/env python3
"""IT test-module generator for the harness.

Byte-exact IMPM modules for every header variant, sample format, envelope,
pattern packing detail and effect that the reference (libopenmpt Load_it.cpp /
ITTools.cpp) distinguishes.

  python3 gen_it.py --outdir out --case arp
  python3 gen_it.py --outdir out --all
  python3 gen_it.py --list
"""
import argparse
import json
import math
import os
import struct

RATE = 48000
TICK = 960            # 48000 * 5 / (2 * 125)
SPEED = 6
ROW = TICK * SPEED

# IT pattern note byte 60 plays at the sample's C5Speed (measured against
# libopenmpt).
NOTE_C5 = 60


def note(semitones):
    return NOTE_C5 + semitones


def sine(n, amp=100, period=64):
    return [int(amp * math.sin(2 * math.pi * i / period)) for i in range(n)]


class Sample:
    def __init__(self, vals, name="smp", loop_start=0, loop_len=None, vol=64,
                 c5=8363, signed=True, bits=8, delta=False, sustain=None,
                 pan=None, gvl=64):
        self.vals = vals
        self.name = name
        self.loop_start = loop_start
        self.loop_len = len(vals) if loop_len is None else loop_len
        self.vol = vol
        self.c5 = c5
        self.signed = signed
        self.bits = bits
        self.delta = delta
        self.sustain = sustain        # (start, end) or None
        self.pan = pan                # 0..64 with the enable bit, or None
        self.gvl = gvl


class Instrument:
    def __init__(self, name="ins", keyboard=None, fadeout=0, nna=0, dct=0, dca=0,
                 volenv=None, panenv=None, pitchenv=None, gbv=128, dfp=32):
        self.name = name
        # keyboard[note 0..119] -> sample number (1-based), 0 = no sample
        self.keyboard = keyboard or {}
        self.fadeout = fadeout
        self.nna = nna
        self.dct = dct
        self.dca = dca
        self.envs = [volenv, panenv, pitchenv]
        self.gbv = gbv
        self.dfp = dfp


def envelope(nodes, flags=1, loop=None, sustain=None):
    """nodes: [(tick, value)], flags: 1 enabled, 2 loop, 4 sustain."""
    return dict(nodes=nodes, flags=flags, loop=loop, sustain=sustain)


class It:
    def __init__(self, title="harness", cwtv=0x0214, cmwt=0x0214, flags=0x09,
                 gv=128, mv=48, speed=SPEED, tempo=125, instrument_mode=False,
                 linear=True, old_fx=False, compat_gxx=False):
        self.title = title
        self.cwtv = cwtv
        self.cmwt = cmwt
        self.gv = gv
        self.mv = mv
        self.speed = speed
        self.tempo = tempo
        self.instrument_mode = instrument_mode
        self.flags = (0x04 if instrument_mode else 0) | (0x08 if linear else 0) | \
                     (0x10 if old_fx else 0) | (0x20 if compat_gxx else 0)
        self.flags |= (flags & 0x03)
        self.orders = [0]
        self.samples = []             # Sample
        self.instruments = []         # Instrument
        self.patterns = {}            # {pat: {row: {ch: cell}}}
        self.chnpan = [32] * 64
        self.chnvol = [64] * 64

    def sample(self, *a, **kw):
        self.samples.append(Sample(*a, **kw))
        return len(self.samples)

    def instrument(self, *a, **kw):
        self.instruments.append(Instrument(*a, **kw))
        return len(self.instruments)

    def cell(self, pat, row, ch, note=0, ins=0, vol=0, cmd=0, param=0):
        self.patterns.setdefault(pat, {}).setdefault(row, {})[ch] = (note, ins, vol, cmd, param)

    # ---------------------------------------------------------------- writing

    def sample_header(self, s):
        d = bytearray()
        d += b"IMPS"
        d += b"\0" * 13
        d.append(s.gvl)
        flags = 0x01                      # data present
        if s.bits == 16:
            flags |= 0x02
        if s.loop_len:
            flags |= 0x10
        if s.sustain:
            flags |= 0x20
        d.append(flags)
        d.append(s.vol)
        d += s.name.encode("ascii")[:25].ljust(26, b"\0")
        cvt = 0x01 if s.signed else 0
        if s.delta:
            cvt |= 0x04
        d.append(cvt)
        d.append(s.pan if s.pan is not None else (0 | 0x80))
        d += struct.pack("<I", len(s.vals))
        d += struct.pack("<I", s.loop_start)
        d += struct.pack("<I", s.loop_start + s.loop_len if s.loop_len else 0)
        d += struct.pack("<I", s.c5)
        sus = s.sustain or (0, 0)
        d += struct.pack("<I", sus[0])
        d += struct.pack("<I", sus[1])
        d += b"\0\0\0\0"                  # samplepointer, patched later
        d += bytes([0, 0, 0, 0])          # auto-vibrato vis/vid/vir/vit
        assert len(d) == 80, len(d)
        return d

    def env_bytes(self, e):
        d = bytearray()
        if not e:
            return bytes(82)
        nodes = e["nodes"]
        d.append(e["flags"])
        d.append(len(nodes))
        loop = e.get("loop") or (0, 0)
        sus = e.get("sustain") or (0, 0)
        d.append(loop[0]); d.append(loop[1])
        d.append(sus[0]); d.append(sus[1])
        for i in range(25):
            t, v = nodes[i] if i < len(nodes) else (0, 0)
            d += struct.pack("<Bh", t if t < 0x8000 else 0x7FFF, v)
        d.append(0)
        assert len(d) == 82, len(d)
        return bytes(d)

    def instrument_header(self, ins):
        d = bytearray()
        d += b"IMPI"
        d += b"\0" * 13
        d += bytes([ins.nna, ins.dct, ins.dca])
        d += struct.pack("<H", ins.fadeout)
        d += bytes([0, 32])               # pps, ppc
        d.append(ins.gbv)
        d.append(ins.dfp)
        d += bytes([0, 0])                # rv, rp
        d += struct.pack("<H", 0x0214)    # trkvers
        d.append(1)                       # nos
        d.append(0)
        d += ins.name.encode("ascii")[:25].ljust(26, b"\0")
        d += bytes([0, 0, 0, 0])          # ifc, ifr, mch, mpr
        d += b"\0\0"                      # mbank
        kb = bytearray(240)
        for n, smp in ins.keyboard.items():
            kb[n * 2] = smp
        d += kb
        for e in ins.envs:
            d += self.env_bytes(e)
        d += b"\0" * 4
        assert len(d) == 554, len(d)
        return d + b"\0" * 120            # ITInstrumentEx: keyboard high bytes

    def pattern_bytes(self, pat):
        rows = self.patterns.get(pat, {})
        nrows = 64
        body = bytearray()
        last = {}
        for r in range(nrows):
            cells = rows.get(r, {})
            for ch in sorted(cells):
                note_, ins, vol, cmd, param = cells[ch]
                if not (note_ or ins or vol or cmd or param):
                    continue
                mask = 0
                data = bytearray()
                if note_:
                    mask |= 1
                    data.append(note_)
                if ins:
                    mask |= 2
                    data.append(ins)
                if vol:
                    mask |= 4
                    data.append(vol)
                if cmd:
                    mask |= 8
                    data += bytes([cmd, param])
                body.append(0x80 | (ch + 1))
                body.append(mask)
                body += data
            body.append(0)                # end of row
        return struct.pack("<HH", len(body), nrows) + b"\0\0\0\0" + bytes(body)

    def build(self):
        npat = max(self.orders) + 1 if self.orders else 1
        if self.patterns:
            npat = max(npat, max(self.patterns) + 1)
        npats = npat
        hdr = bytearray()
        hdr += b"IMPM"
        hdr += self.title.encode("ascii")[:25].ljust(26, b"\0")
        hdr += bytes([4, 16])             # highlight minor/major
        hdr += struct.pack("<HHHH", len(self.orders), len(self.instruments),
                           len(self.samples), npats)
        hdr += struct.pack("<HH", self.cwtv, self.cmwt)
        hdr += struct.pack("<HH", self.flags, 0)   # flags, special
        hdr += bytes([self.gv, self.mv, self.speed, self.tempo, 128, 0])
        hdr += struct.pack("<HI", 0, 0)            # msglength, msgoffset
        hdr += b"\0\0\0\0"                          # reserved
        hdr += bytes(self.chnpan[:64])
        hdr += bytes(self.chnvol[:64])
        assert len(hdr) == 192, len(hdr)

        out = bytearray(hdr)
        out += bytes(self.orders)
        # parapointers are patched after the layout is known
        ptr_off = len(out)
        out += b"\0" * (4 * (len(self.instruments) + len(self.samples) + npats))
        ins_pos = []
        for ins in self.instruments:
            ins_pos.append(len(out))
            out += self.instrument_header(ins)
        smp_pos = []
        for s in self.samples:
            smp_pos.append(len(out))
            out += self.sample_header(s)
        pat_pos = []
        for p in range(npats):
            pat_pos.append(len(out) if p in self.patterns else 0)
            out += self.pattern_bytes(p)
        # sample data
        data_pos = []
        for s in self.samples:
            data_pos.append(len(out))
            # patch the samplepointer into the header copy
            h = smp_pos[len(data_pos) - 1]
            struct.pack_into("<I", out, h + 0x48, len(out))
            vals = list(s.vals)
            if s.delta:
                prev, enc = 0, []
                for v in vals:
                    enc.append((v - prev) & 0xFF)
                    prev = v
                vals = enc
            if s.bits == 16:
                out += b"".join(struct.pack("<h", v) for v in vals)
            else:
                out += bytes((v & 0xFF) for v in vals)
        # parapointers
        q = ptr_off
        for pos in ins_pos + smp_pos + pat_pos:
            struct.pack_into("<I", out, q, pos)
            q += 4
        return bytes(out)


# ---------------------------------------------------------------- cases


def base_it(**kw):
    m = It(**kw)
    s = m.sample(sine(256, 90, 32), loop_len=256)
    m.cell(0, 0, 0, note(0), s)
    return m


def seg(row0, row1, label=None):
    return dict(row=label or ("r%d" % row0), start=int(row0 * ROW), end=int(row1 * ROW))


def case_base():
    return base_it(), dict(effect="sample mode, C-5, no effect",
                           segments=[seg(0, 1), seg(1, 3), seg(3, 6)])


def case_instr_mode():
    m = It(instrument_mode=True)
    s = m.sample(sine(256, 90, 32), loop_len=256)
    ins = m.instrument(keyboard={NOTE_C5: s})
    m.cell(0, 0, 0, note(0), ins)
    return m, dict(effect="instrument mode, keymap C-5", segments=[seg(0, 2), seg(2, 4)])


def case_amiga():
    m = base_it(linear=False)
    return m, dict(effect="Amiga (non-linear) slides", segments=[seg(0, 2), seg(2, 4)])


def case_s16():
    m = It()
    s = m.sample([int(v * 100) for v in sine(256, 90, 32)], loop_len=256, bits=16)
    m.cell(0, 0, 0, note(0), s)
    return m, dict(effect="16-bit sample", segments=[seg(0, 2), seg(2, 4)])


def case_delta():
    m = It()
    s = m.sample(sine(256, 90, 32), loop_len=256, delta=True)
    m.cell(0, 0, 0, note(0), s)
    return m, dict(effect="delta sample data", segments=[seg(0, 2), seg(2, 4)])


def case_sustain():
    m = It()
    s = m.sample(sine(512, 90, 64), loop_len=512, sustain=(0, 128))
    m.cell(0, 0, 0, note(0), s)
    m.cell(0, 4, 0, 0xFF)          # key off: releases the sustain loop
    return m, dict(effect="sustain loop, key-off releases it", segments=[seg(0, 4), seg(4, 8)])


def case_volume_column():
    m = It()
    s = m.sample(sine(512, 90, 64), loop_len=512)
    m.cell(0, 0, 0, note(0), s)
    m.cell(0, 2, 0, 0, 0, 32)      # set volume 32
    m.cell(0, 4, 0, 0, 0, 128 + 32)  # set panning 32
    m.cell(0, 6, 0, 0, 0, 65 + 4)  # fine volume up 4
    return m, dict(effect="volume column: vol, pan, fine vol up",
                   segments=[seg(0, 2), seg(2, 4), seg(4, 6), seg(6, 8)])


def case_env_vol():
    m = It(instrument_mode=True)
    s = m.sample(sine(512, 90, 64), loop_len=512)
    env = envelope([(0, 64), (32, 0)], flags=1)
    ins = m.instrument(keyboard={NOTE_C5: s}, volenv=env)
    m.cell(0, 0, 0, note(0), ins)
    return m, dict(effect="volume envelope 64 -> 0 over 32 ticks",
                   segments=[seg(0, 5), seg(5, 10)])


def case_note_off():
    m = It(instrument_mode=True)
    s = m.sample(sine(512, 90, 64), loop_len=512)
    ins = m.instrument(keyboard={NOTE_C5: s}, fadeout=128)
    m.cell(0, 0, 0, note(0), ins)
    m.cell(0, 4, 0, 0xFF)          # note off -> fadeout
    return m, dict(effect="note off -> fadeout", segments=[seg(0, 4), seg(4, 8)])


def case_effects():
    m = It()
    s = m.sample(sine(512, 90, 64), loop_len=512)
    m.cell(0, 0, 0, note(0), s)
    # IT command bytes are 1..26 (A..Z), not ASCII
    m.cell(0, 2, 0, 0, 0, 0, 1, 0x08)    # Axy set speed
    m.cell(0, 6, 0, 0, 0, 0, 4, 0x02)    # Dxy volume slide
    m.cell(0, 10, 0, 0, 0, 0, 5, 0x03)   # Exy porta down
    m.cell(0, 14, 0, 0, 0, 0, 6, 0x04)   # Fxy porta up
    m.cell(0, 18, 0, 0, 0, 0, 7, 0x10)   # Gxx tone porta
    m.cell(0, 22, 0, note(12), 0, 0, 7, 0x08)
    return m, dict(effect="IT effects Axy Dxy Exy Fxy Gxx",
                   segments=[seg(2, 4, "speed"), seg(6, 8, "volslide"), seg(10, 12, "portadn"),
                             seg(14, 16, "portaup"), seg(22, 26, "tonep")])


def case_pat_mask():
    m = It()
    s = m.sample(sine(512, 90, 64), loop_len=512)
    m.cell(0, 0, 0, note(0), s)
    m.cell(0, 1, 0, 0, s)          # instrument only
    m.cell(0, 2, 0, 0, 0, 0, 4, 0x00)  # command memory (Dxy with 0)
    return m, dict(effect="packed rows: instrument-only and command memory",
                   segments=[seg(0, 2), seg(2, 4)])


CASES = {
    "base": case_base,
    "instr_mode": case_instr_mode,
    "amiga": case_amiga,
    "s16": case_s16,
    "delta": case_delta,
    "sustain": case_sustain,
    "volume_column": case_volume_column,
    "env_vol": case_env_vol,
    "note_off": case_note_off,
    "effects": case_effects,
    "pat_mask": case_pat_mask,
}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--outdir", default="out")
    ap.add_argument("--case")
    ap.add_argument("--all", action="store_true")
    ap.add_argument("--list", action="store_true")
    args = ap.parse_args()
    if args.list:
        for name in sorted(CASES):
            _, meta = CASES[name]()
            print("%-14s %s" % (name, meta["effect"]))
        return
    names = sorted(CASES) if args.all else [args.case]
    os.makedirs(args.outdir, exist_ok=True)
    for name in names:
        m, meta = CASES[name]()
        open(os.path.join(args.outdir, name + ".it"), "wb").write(m.build())
        meta = dict(meta, name=name)
        meta.setdefault("no_pitch", False)
        meta.setdefault("repeat", False)
        json.dump(meta, open(os.path.join(args.outdir, name + ".json"), "w"), indent=1)


if __name__ == "__main__":
    main()
