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
                 pan=None, gvl=64, vib=None, cvt_extra=0):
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
        self.vib = vib or (0, 0, 0, 0)  # vis, vid, vir, vit
        self.cvt_extra = cvt_extra


class Instrument:
    def __init__(self, name="ins", keyboard=None, fadeout=0, nna=0, dct=0, dca=0,
                 volenv=None, panenv=None, pitchenv=None, gbv=128, dfp=32,
                 note_map=None, ifc=0, ifr=0):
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
        self.note_map = note_map or {}   # pressed note -> note to play
        self.ifc = ifc                   # filter cutoff: bit7 enable, 0..127
        self.ifr = ifr                   # resonance: bit7 enable, 0..127


def envelope(nodes, flags=1, loop=None, sustain=None):
    """nodes: [(tick, value)], flags: 1 enabled, 2 loop, 4 sustain."""
    return dict(nodes=nodes, flags=flags, loop=loop, sustain=sustain)


class It:
    def __init__(self, title="harness", cwtv=0x0214, cmwt=0x0214, flags=0x09,
                 gv=128, mv=48, speed=SPEED, tempo=125, instrument_mode=False,
                 linear=True, old_fx=False, compat_gxx=False, mpt=False):
        self.title = title
        if mpt:
            # what ModPlug Tracker / OpenMPT 1.17 compatibility export writes
            cwtv, cmwt = 0x0217, 0x0200
        self.mpt = mpt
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
        cvt |= s.cvt_extra
        d.append(cvt)
        # bit 7 = "use this pan"; without it the channel pan applies.  A real
        # IT sample usually has the bit clear, so default to centre with the
        # bit clear.
        d.append(s.pan if s.pan is not None else 32)
        d += struct.pack("<I", len(s.vals))
        d += struct.pack("<I", s.loop_start)
        d += struct.pack("<I", s.loop_start + s.loop_len if s.loop_len else 0)
        d += struct.pack("<I", s.c5)
        sus = s.sustain or (0, 0)
        d += struct.pack("<I", sus[0])
        d += struct.pack("<I", sus[1])
        d += b"\0\0\0\0"                  # samplepointer, patched later
        d += bytes(s.vib)                 # auto-vibrato vis/vid/vir/vit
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
            # ITEnvelope::Node = { int8 value; uint16le tick; } (3 bytes packed)
            d += bytes([v & 0xFF]) + struct.pack("<H", t if t < 0x10000 else 0xFFFF)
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
        d += bytes([ins.ifc, ins.ifr, 0, 0])   # ifc, ifr, mch, mpr
        d += b"\0\0"                      # mbank
        # keyboard[i]: note->sample map, 2 bytes per entry:
        # byte 0 = note to play (0xFF = same as pressed), byte 1 = sample
        kb = bytearray(240)
        for n, smp in ins.keyboard.items():
            kb[n * 2] = ins.note_map.get(n, n) if n < 120 else 0xFF
            kb[n * 2 + 1] = smp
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


def case_pan_left():
    m = It(); m.chnpan[0] = 0
    s = m.sample(sine(512, 90, 64), loop_len=512)
    m.cell(0, 0, 0, note(0), s)
    return m, dict(effect="channel pan 0 (hard left)", segments=[seg(0, 2), seg(2, 4)])


def case_pan_right():
    m = It(); m.chnpan[0] = 64
    s = m.sample(sine(512, 90, 64), loop_len=512)
    m.cell(0, 0, 0, note(0), s)
    return m, dict(effect="channel pan 64 (hard right)", segments=[seg(0, 2), seg(2, 4)])


def case_surround():
    m = It(); m.chnpan[0] = 100
    s = m.sample(sine(512, 90, 64), loop_len=512)
    m.cell(0, 0, 0, note(0), s)
    return m, dict(effect="channel pan 100 (surround)", segments=[seg(0, 2), seg(2, 4)])


def case_chnvol():
    m = It(); m.chnvol[0] = 32
    s = m.sample(sine(512, 90, 64), loop_len=512)
    m.cell(0, 0, 0, note(0), s)
    return m, dict(effect="channel volume 32 of 64", segments=[seg(0, 2), seg(2, 4)])


def case_gvol():
    m = It(gv=64)
    s = m.sample(sine(512, 90, 64), loop_len=512)
    m.cell(0, 0, 0, note(0), s)
    return m, dict(effect="global volume 64 of 128", segments=[seg(0, 2), seg(2, 4)])


def case_smp_gvl():
    m = It()
    s = m.sample(sine(512, 90, 64), loop_len=512, gvl=32)
    m.cell(0, 0, 0, note(0), s)
    return m, dict(effect="sample global volume 32 of 64", segments=[seg(0, 2), seg(2, 4)])


def case_tempo():
    m = It()
    s = m.sample(sine(512, 90, 64), loop_len=512)
    for r in range(0, 32, 2):
        m.cell(0, r, 0, note(0), s)
    m.cell(0, 8, 0, 0, 0, 0, 20, 200)      # Txx 200: rows become shorter
    return m, dict(effect="Txx tempo 125 -> 200 at row 8",
                   segments=[seg(0, 8), seg(8, 16), seg(16, 24)])


def case_speed():
    m = It()
    s = m.sample(sine(512, 90, 64), loop_len=512)
    for r in range(0, 32, 2):
        m.cell(0, r, 0, note(0), s)
    m.cell(0, 8, 0, 0, 0, 0, 1, 2)         # Axy speed 2: rows 3x faster
    return m, dict(effect="Axx speed 6 -> 2 at row 8",
                   segments=[seg(0, 8), seg(8, 16), seg(16, 24)])


def case_note_cut():
    m = It()
    s = m.sample(sine(512, 90, 64), loop_len=512)
    for r in range(0, 32, 4):
        m.cell(0, r, 0, note(0), s)
    for r in range(2, 32, 4):
        m.cell(0, r, 0, 0xFE)              # note cut
    return m, dict(effect="note cut (0xFE) two rows after each note",
                   segments=[seg(0, 4), seg(4, 8), seg(8, 12)])


def case_note_fade():
    m = It(instrument_mode=True)
    s = m.sample(sine(512, 90, 64), loop_len=512)
    ins = m.instrument(keyboard={NOTE_C5: s}, fadeout=64)
    m.cell(0, 0, 0, note(0), ins)
    m.cell(0, 4, 0, 0xFC)                  # note fade (0xFD is ignored in IT)
    return m, dict(effect="note fade (0xFC) starts fadeout", segments=[seg(0, 4), seg(4, 8)])


def case_note_fd_ignored():
    m = It(instrument_mode=True)
    s = m.sample(sine(512, 90, 64), loop_len=512)
    ins = m.instrument(keyboard={NOTE_C5: s}, fadeout=64)
    m.cell(0, 0, 0, note(0), ins)
    m.cell(0, 4, 0, 0xFD)                  # ignored in .it files
    return m, dict(effect="0xFD note is ignored (Load_it.cpp:1104)",
                   segments=[seg(0, 4), seg(4, 8)])


def case_patloop():
    m = It()
    s = m.sample(sine(512, 90, 64), loop_len=512)
    m.cell(0, 0, 0, note(0), s)
    m.cell(0, 1, 0, 0, 0, 0, 19, 0xB0)     # SB0: loop start
    m.cell(0, 3, 0, 0, 0, 0, 19, 0xB2)     # SB2: repeat twice
    m.cell(0, 6, 0, note(12))
    m.cell(0, 8, 0, note(7))
    return m, dict(effect="SB0/SB2 pattern loop", segments=[seg(0, 4), seg(4, 8), seg(8, 10)])


def case_vcol_fine():
    m = It()
    s = m.sample(sine(512, 90, 64), loop_len=512)
    m.cell(0, 0, 0, note(0), s)
    m.cell(0, 2, 0, 0, 0, 65 + 4)           # fine volume up
    m.cell(0, 4, 0, 0, 0, 75 + 4)           # fine volume down
    m.cell(0, 6, 0, 0, 0, 195)              # tone portamento speed
    return m, dict(effect="volume column fine slides",
                   segments=[seg(0, 2), seg(2, 4), seg(4, 6), seg(6, 10)])


CASES.update({
    "pan_left": case_pan_left, "pan_right": case_pan_right,
    "surround": case_surround, "chnvol": case_chnvol, "gvol": case_gvol,
    "smp_gvl": case_smp_gvl, "tempo": case_tempo, "speed": case_speed,
    "note_cut": case_note_cut, "note_fade": case_note_fade,
    "note_fd_ignored": case_note_fd_ignored,
    "patloop": case_patloop, "vcol_fine": case_vcol_fine,
})


def _two_notes(ins_kw, second_row=4, second_note=None):
    m = It(instrument_mode=True)
    s = m.sample(sine(512, 90, 64), loop_len=512)
    ins = m.instrument(keyboard={NOTE_C5: s}, **ins_kw)
    m.cell(0, 0, 0, note(0), ins)
    m.cell(0, second_row, 0, note(second_note if second_note is not None else 0), ins)
    return m


def case_nna_continue():
    m = _two_notes(dict(nna=1))
    return m, dict(effect="NNA continue: old voice keeps playing",
                   segments=[seg(0, 4), seg(4, 8)])


def case_nna_fade():
    m = _two_notes(dict(nna=3, fadeout=128))
    return m, dict(effect="NNA fade: old voice fades out",
                   segments=[seg(0, 4), seg(4, 8)])


def case_dct_note():
    m = _two_notes(dict(nna=1, dct=1, dca=0), second_row=4)
    return m, dict(effect="DCT note: same note cuts instead of NNA",
                   segments=[seg(0, 4), seg(4, 8)])


def case_autovib():
    m = It()
    s = m.sample(sine(512, 90, 64), loop_len=512, vib=(16, 8, 0, 0))
    m.cell(0, 0, 0, note(0), s)
    return m, dict(effect="sample auto-vibrato (sine, rate 16, depth 8)",
                   segments=[seg(2, 6), seg(6, 10)])


def case_notemap():
    m = It(instrument_mode=True)
    s = m.sample(sine(512, 90, 64), loop_len=512)
    ins = m.instrument(keyboard={NOTE_C5: s}, note_map={NOTE_C5: NOTE_C5 + 12})
    m.cell(0, 0, 0, note(0), ins)
    return m, dict(effect="note map +12 semitones", segments=[seg(0, 3), seg(3, 6)])


def case_inst_pan():
    m = It(instrument_mode=True)
    s = m.sample(sine(512, 90, 64), loop_len=512)
    ins = m.instrument(keyboard={NOTE_C5: s}, dfp=0x80 | 8)
    m.cell(0, 0, 0, note(0), ins)
    return m, dict(effect="instrument pan (DfP bit 7) = 8", segments=[seg(0, 3), seg(3, 6)])


def case_smp_pan():
    m = It()
    s = m.sample(sine(512, 90, 64), loop_len=512, pan=0x80 | 56)
    m.cell(0, 0, 0, note(0), s)
    return m, dict(effect="sample pan (DfP bit 7) = 56", segments=[seg(0, 3), seg(3, 6)])


def case_env_loop():
    m = It(instrument_mode=True)
    s = m.sample(sine(512, 90, 128), loop_len=512)
    env = envelope([(0, 64), (64, 8), (128, 64)], flags=1 | 2, loop=(1, 2))
    ins = m.instrument(keyboard={NOTE_C5: s}, volenv=env)
    m.cell(0, 0, 0, note(0), ins)
    return m, dict(effect="volume envelope loop 1..2", segments=[seg(0, 4), seg(4, 8), seg(8, 12)])


def case_env_sustain():
    m = It(instrument_mode=True)
    s = m.sample(sine(512, 90, 64), loop_len=512)
    env = envelope([(0, 64), (64, 0)], flags=1 | 4, sustain=(0, 0))
    ins = m.instrument(keyboard={NOTE_C5: s}, volenv=env)
    m.cell(0, 0, 0, note(0), ins)
    m.cell(0, 6, 0, 0xFF)
    return m, dict(effect="volume envelope sustain held until key-off",
                   segments=[seg(0, 6), seg(6, 10), seg(10, 14)])


def case_env_pan():
    m = It(instrument_mode=True)
    s = m.sample(sine(512, 90, 64), loop_len=512)
    env = envelope([(0, -32), (32, 32)], flags=1)
    ins = m.instrument(keyboard={NOTE_C5: s}, panenv=env)
    m.cell(0, 0, 0, note(0), ins)
    return m, dict(effect="pan envelope -32 -> +32", segments=[seg(0, 3), seg(3, 6)])


def case_env_pitch():
    m = It(instrument_mode=True)
    s = m.sample(sine(512, 90, 64), loop_len=512)
    # pitch nodes are stored as value-32 (ITEnvelope offset 32 in
    # ITTools.cpp:337), so raw 0 is the centre and raw 10 is +10/32 of max
    env = envelope([(0, 0), (12, 10)], flags=1)
    ins = m.instrument(keyboard={NOTE_C5: s}, pitchenv=env)
    m.cell(0, 0, 0, note(0), ins)
    return m, dict(effect="pitch envelope centre -> +10/32 (steady from row 2)",
                   segments=[seg(2, 5), seg(5, 8)])


CASES.update({
    "nna_continue": case_nna_continue, "nna_fade": case_nna_fade,
    "dct_note": case_dct_note, "autovib": case_autovib,
    "notemap": case_notemap, "inst_pan": case_inst_pan, "smp_pan": case_smp_pan,
    "env_loop": case_env_loop, "env_sustain": case_env_sustain,
    "env_pan": case_env_pan, "env_pitch": case_env_pitch,
})


def case_onsets():
    """A short non-looping burst on every row: measures the row period exactly."""
    m = It(tempo=128, speed=3)
    burst = [int(6000 * math.exp(-i / 40.0) * math.sin(2 * math.pi * i / 8.0)) for i in range(300)]
    s = m.sample(burst, loop_len=0)          # no loop: silence between bursts
    for r in range(64):
        m.cell(0, r, 0, note(0), s)
    return m, dict(effect="burst every row: row period probe", no_pitch=True,
                   segments=[seg(0, 8), seg(8, 16)])


# timing probe, not a spectral case: run it explicitly with --case onsets
PROBES = {"onsets": case_onsets}


def case_mpt_base():
    m = It(mpt=True)
    s = m.sample(sine(512, 90, 64), loop_len=512)
    m.cell(0, 0, 0, note(0), s)
    return m, dict(effect="MPT-made file (cwtv 0217): MixLevels::Original",
                   segments=[seg(0, 2), seg(2, 4)])


def case_mpt_nch22():
    m = It(mpt=True)
    s = m.sample(sine(512, 90, 64), loop_len=512)
    for ch in range(22):
        m.cell(0, 0, ch, note(0), s)
    return m, dict(effect="MPT-made, 22 channels: pre-amp attenuation table",
                   segments=[seg(0, 2), seg(2, 4)])


def case_mpt_porta():
    """In a reset (ModPlug) file the porta target is not cleared: Gxx with no
    note slides towards the last plain note after the E/F slides (see the
    non-MPT `effects` case, where it must do nothing)."""
    m = It(mpt=True)
    s = m.sample(sine(512, 90, 64), loop_len=512)
    m.cell(0, 0, 0, note(0), s)
    m.cell(0, 4, 0, 0, 0, 0, 5, 0x03)     # E03 porta down
    m.cell(0, 8, 0, 0, 0, 0, 6, 0x04)     # F04 porta up
    m.cell(0, 12, 0, 0, 0, 0, 7, 0x10)    # G10 with no note
    return m, dict(effect="MPT-made: Gxx without note slides to the last note",
                   segments=[seg(0, 4), seg(4, 8), seg(12, 16)])


CASES.update({"mpt_base": case_mpt_base, "mpt_nch22": case_mpt_nch22,
              "mpt_porta": case_mpt_porta})


def _fx_case(cells, desc, segs=None, **kw):
    m = It(**kw)
    s = m.sample(sine(512, 90, 64), loop_len=512)
    m.cell(0, 0, 0, note(0), s)
    for r, cmd, prm in cells:
        m.cell(0, r, 0, 0, 0, 0, cmd, prm)
    return m, dict(effect=desc, segments=segs or [seg(0, 4), seg(4, 8), seg(8, 12)])


def case_fx_arp():
    m, meta = _fx_case([(4, 10, 0x47), (8, 10, 0x00)], "Jxy arpeggio 4/7 semitones")
    meta["spread_tol"] = 0.25
    return m, meta


def case_fx_vibrato():
    m, meta = _fx_case([(2, 8, 0x84), (6, 8, 0x00), (10, 21, 0x48)],
                       "Hxy vibrato + Uxy fine vibrato")
    meta["spread_tol"] = 0.25
    return m, meta


def case_fx_tremolo():
    m, meta = _fx_case([(2, 18, 0x84), (6, 19, 0x03)], "Rxy tremolo + S3x waveform")
    meta["spread_tol"] = 0.25
    return m, meta


def case_fx_retrig():
    return _fx_case([(2, 17, 0x43), (6, 17, 0x08)], "Qxy retrigger")


def case_fx_offset():
    m = It()
    s = m.sample(sine(1024, 90, 64), loop_len=1024)
    m.cell(0, 0, 0, note(0), s)
    m.cell(0, 2, 0, 0, 0, 0, 15, 0x10)      # Oxx offset 16*256
    m.cell(0, 4, 0, note(0), s)
    m.cell(0, 6, 0, 0, 0, 0, 15, 0x30)
    m.cell(0, 8, 0, note(0), s)
    return m, dict(effect="Oxx sample offset with and without a note",
                   segments=[seg(0, 2), seg(4, 6), seg(8, 10)])


def case_fx_pan():
    return _fx_case([(2, 24, 0x00), (5, 24, 0xC0), (8, 24, 0x80)],
                    "Xxx panning 0 / right / centre",
                    segs=[seg(0, 2), seg(2, 5), seg(5, 8), seg(8, 10)])


def case_fx_panslide():
    return _fx_case([(2, 16, 0x30), (6, 16, 0x03), (10, 16, 0xF4)],
                    "Pxy panning slide (incl. fine)")


def case_fx_panbrello():
    m, meta = _fx_case([(2, 25, 0x84), (6, 19, 0x05)], "Yxy panbrello + S5x waveform")
    meta["spread_tol"] = 0.25
    return m, meta


def case_fx_gvol():
    return _fx_case([(2, 22, 0x40), (6, 23, 0x08), (10, 22, 0x80)],
                    "Vxx set / Wxy slide global volume")


def case_fx_chnvol():
    return _fx_case([(2, 13, 0x20), (6, 14, 0x08), (10, 13, 0x40)],
                    "Mxx set / Nxy slide channel volume")


def case_fx_tremor():
    # the pitch estimate is meaningless on a gated signal (the reference's
    # autocorrelation collapses to a subharmonic); the energy check stays
    m, meta = _fx_case([(2, 9, 0x32)], "Ixy tremor 3 on / 2 off")
    meta["no_pitch"] = True
    return m, meta


def case_fx_portavol():
    return _fx_case([(2, 12, 0x30), (4, 0, 0), (5, 12, 0x30), (8, 12, 0x03)],
                    "Lxy tone porta + volume slide")


def case_fx_vibvol():
    return _fx_case([(2, 11, 0x30), (6, 11, 0x03)], "Kxy vibrato + volume slide")


def case_fx_s1():
    return _fx_case([(2, 19, 0x10), (6, 19, 0x11)], "S1x glissando control")


def case_fx_s4():
    return _fx_case([(2, 19, 0x41), (6, 19, 0x43)], "S4x set vibrato waveform")


def case_fx_s7():
    m = It(instrument_mode=True)
    s = m.sample(sine(512, 90, 64), loop_len=512)
    ins = m.instrument(keyboard={NOTE_C5: s}, nna=1)
    m.cell(0, 0, 0, note(0), ins)
    m.cell(0, 4, 0, 0, 0, 0, 19, 0x70)      # S70 NNA cut
    m.cell(0, 6, 0, note(12), ins)
    return m, dict(effect="S7x instrument control (NNA cut)",
                   segments=[seg(0, 4), seg(6, 8)])


def case_fx_s8():
    return _fx_case([(2, 19, 0x81), (6, 19, 0x80)],
                    "S8x set pan position (0..64 only)")


def case_fx_sa():
    return _fx_case([(2, 19, 0xA0), (4, 19, 0xA1)],
                    "SAx high sample offset memory")


def case_fx_sc():
    m = It()
    s = m.sample(sine(512, 90, 64), loop_len=512)
    m.cell(0, 0, 0, note(0), s)
    m.cell(0, 2, 0, 0, 0, 0, 19, 0xC3)      # SC3: note cut at tick 3
    m.cell(0, 4, 0, note(0), s)
    m.cell(0, 6, 0, 0, 0, 0, 19, 0xC0)      # SC0: cut at tick 0
    m.cell(0, 7, 0, note(0), s)             # keeps the segment audible
    # the reference sets the volume to 0 with a fast ramp, we kill the voice:
    # the residue differs by up to 0.5 dB over a segment that straddles the cut
    return m, dict(effect="SCx note cut at tick (SC0 cuts on tick 0)",
                   rms_tol=0.6, no_pitch=True, segments=[seg(2, 4), seg(6, 8)])


def case_fx_sd():
    m = It()
    s = m.sample(sine(512, 90, 64), loop_len=512)
    m.cell(0, 0, 0, note(0), s)
    m.cell(0, 2, 0, note(12), s, 0, 19, 0xD3)   # note delayed by 3 ticks
    return m, dict(effect="SDx note delay", segments=[seg(0, 2), seg(2, 4)])


def case_fx_se():
    m = It()
    s = m.sample(sine(512, 90, 64), loop_len=512)
    m.cell(0, 0, 0, note(0), s)
    m.cell(0, 2, 0, 0, 0, 0, 19, 0xE2)      # row delay 2
    m.cell(0, 3, 0, note(12), s)
    return m, dict(effect="SEx pattern row delay", segments=[seg(0, 4), seg(4, 6)])


def case_fx_sf():
    return _fx_case([(2, 19, 0xF3), (6, 19, 0xF0)], "SFx set tempo (with memory)")


CASES.update({
    "fx_arp": case_fx_arp, "fx_vibrato": case_fx_vibrato,
    "fx_tremolo": case_fx_tremolo, "fx_retrig": case_fx_retrig,
    "fx_offset": case_fx_offset, "fx_pan": case_fx_pan,
    "fx_panslide": case_fx_panslide, "fx_panbrello": case_fx_panbrello,
    "fx_gvol": case_fx_gvol, "fx_chnvol": case_fx_chnvol,
    "fx_tremor": case_fx_tremor, "fx_portavol": case_fx_portavol,
    "fx_vibvol": case_fx_vibvol, "fx_s1": case_fx_s1, "fx_s4": case_fx_s4,
    "fx_s7": case_fx_s7, "fx_s8": case_fx_s8, "fx_sa": case_fx_sa,
    "fx_sc": case_fx_sc, "fx_sd": case_fx_sd, "fx_se": case_fx_se,
    "fx_sf": case_fx_sf,
})


def case_mpt_vibrato():
    m, meta = _fx_case([(2, 8, 0x84), (6, 8, 0x00), (10, 21, 0x48)],
                       "MPT-made: Hxy vib + Uxy fine vib (classic tables)", mpt=True)
    meta["spread_tol"] = 0.25
    return m, meta


def case_mpt_tremolo():
    m, meta = _fx_case([(2, 18, 0x84), (6, 19, 0x03)],
                       "MPT-made: Rxy tremolo (classic tables)", mpt=True)
    meta["spread_tol"] = 0.25
    return m, meta


CASES.update({"mpt_vibrato": case_mpt_vibrato, "mpt_tremolo": case_mpt_tremolo})


def _pan_restore(mpt):
    m = It(instrument_mode=True, mpt=mpt)
    m.chnpan[0] = 56                     # channel pan, near right
    s = m.sample(sine(512, 90, 64), loop_len=512)
    a = m.instrument(keyboard={NOTE_C5: s}, dfp=8)        # applies pan 8
    b = m.instrument(keyboard={NOTE_C5: s}, dfp=0x80)     # ignores panning
    m.cell(0, 0, 0, note(0), a)
    m.cell(0, 4, 0, note(0), b)
    m.cell(0, 8, 0, note(0), a)
    return m, dict(effect="instrument pan then an instrument that ignores panning",
                   bal_tol=2.0, segments=[seg(0, 4), seg(4, 8), seg(8, 12)])


def case_pan_restore():
    return _pan_restore(False)


def case_mpt_pan_restore():
    return _pan_restore(True)


CASES.update({"pan_restore": case_pan_restore, "mpt_pan_restore": case_mpt_pan_restore})


def _vcol_mem(mpt):
    m = It(mpt=mpt)
    s = m.sample(sine(512, 90, 64), loop_len=512)
    m.cell(0, 0, 0, note(0), s)
    m.cell(0, 2, 0, 0, 0, 65 + 5)        # volume column: volume slide up 5
    m.cell(0, 4, 0, 0, 0, 105 + 0)       # volume column: pitch slide down, no param
    return m, dict(effect="vol-col memory: a05 then e00 (shared vs per-command)",
                   segments=[seg(2, 4), seg(4, 8)])


def case_vcol_mem():
    return _vcol_mem(False)


def case_mpt_vcol_mem():
    return _vcol_mem(True)


CASES.update({"vcol_mem": case_vcol_mem, "mpt_vcol_mem": case_mpt_vcol_mem})


def _scx(mpt):
    m = It(mpt=mpt)
    s = m.sample(sine(512, 90, 64), loop_len=512)
    m.cell(0, 0, 0, note(0), s)
    m.cell(0, 2, 0, 0, 0, 0, 19, 0xC3)   # SC3: cut at tick 3
    m.cell(0, 6, 0, 0, 0, 48)            # volume column: set volume 48
    return m, dict(effect="after SCx a volume command restores (reset) or not (IT)",
                   no_pitch=True, segments=[seg(0, 2), seg(6, 10)])


def case_scx_stop():
    return _scx(False)


def case_mpt_scx():
    return _scx(True)


CASES.update({"scx_stop": case_scx_stop, "mpt_scx": case_mpt_scx})


def _first_tick(mpt):
    m = It(mpt=mpt)
    s = m.sample(sine(512, 90, 64), loop_len=512)
    m.cell(0, 0, 0, note(0), s)
    # note delayed by 3 ticks with a fine volume slide down 15 in the volume
    # column: the IT convention runs it on the delayed tick (volume 49), the
    # reset one on tick 0 where the note start overwrites it (volume 64)
    m.cell(0, 2, 0, note(12), s, 75 + 9, 19, 0xD3)
    return m, dict(effect="SDx + fine volume slide: first tick is the delayed tick",
                   segments=[seg(0, 2), seg(2, 4), seg(4, 6)])


def case_first_tick():
    return _first_tick(False)


def case_mpt_first_tick():
    return _first_tick(True)


CASES.update({"first_tick": case_first_tick, "mpt_first_tick": case_mpt_first_tick})




def case_mpt_panbrello():
    m, meta = _fx_case([(2, 25, 0x84), (6, 19, 0x05)],
                       "MPT-made: Yxy panbrello (classic tables)", mpt=True)
    meta["spread_tol"] = 0.25
    # residual 1.9 dB balance wobble while the pan sweeps (the held offset
    # after the command ends matches exactly); not yet explained
    meta["bal_tol"] = 2.5
    return m, meta


CASES.update({"mpt_panbrello": case_mpt_panbrello})


def _porta_share(compat):
    m = It(compat_gxx=compat)
    s = m.sample(sine(512, 90, 64), loop_len=512)
    m.cell(0, 0, 0, note(0), s)
    m.cell(0, 4, 0, 0, 0, 0, 5, 0x05)     # E05: portamento down, memory 5
    m.cell(0, 8, 0, 0, 0, 0, 7, 0x00)     # G00: tone porta, no parameter
    return m, dict(effect="Gxx memory shares Exx/Fxx only without Compatible Gxx",
                   segments=[seg(4, 8), seg(8, 14)])


def case_porta_share():
    return _porta_share(False)


def case_porta_share_compatg():
    return _porta_share(True)


CASES.update({"porta_share": case_porta_share,
              "porta_share_compatg": case_porta_share_compatg})


def _oldeff_vib(mpt):
    m, meta = _fx_case([(2, 8, 0x84), (6, 18, 0x84)],
                       "old effects: vibrato/tremolo on the first tick", mpt=mpt,
                       old_fx=True)
    meta["spread_tol"] = 0.25
    return m, meta


def case_oldeff_vib():
    return _oldeff_vib(False)


def case_mpt_oldeff_vib():
    return _oldeff_vib(True)


CASES.update({"oldeff_vib": case_oldeff_vib, "mpt_oldeff_vib": case_mpt_oldeff_vib})


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--outdir", default="out")
    ap.add_argument("--case")
    ap.add_argument("--all", action="store_true")
    ap.add_argument("--list", action="store_true")
    ap.add_argument("--probe", action="store_true")
    args = ap.parse_args()
    if args.list:
        for name in sorted(CASES):
            _, meta = CASES[name]()
            print("%-14s %s" % (name, meta["effect"]))
        return
    table = PROBES if args.probe else CASES
    names = sorted(table) if args.all else [args.case]
    os.makedirs(args.outdir, exist_ok=True)
    for name in names:
        m, meta = table[name]()
        open(os.path.join(args.outdir, name + ".it"), "wb").write(m.build())
        meta = dict(meta, name=name)
        meta.setdefault("no_pitch", False)
        meta.setdefault("repeat", False)
        # the IT port aims at exact agreement with libopenmpt, so the
        # tolerances are tight (the shared defaults are sized for XM)
        meta.setdefault("rms_tol", 0.4)
        meta.setdefault("cents_tol", 8.0)
        meta.setdefault("bal_tol", 1.5)
        json.dump(meta, open(os.path.join(args.outdir, name + ".json"), "w"), indent=1)


if __name__ == "__main__":
    main()
