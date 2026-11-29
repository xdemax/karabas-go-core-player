#!/usr/bin/env python3
"""MOD test-module generator for the harness.

Writes byte-exact .mod files (and the segment description compare.py uses) for
every signature, header variant, tempo model and effect that the reference
(libopenmpt Load_mod.cpp / MODTools.cpp) distinguishes.

  python3 gen_mod.py --outdir out --case arp
  python3 gen_mod.py --outdir out --all
  python3 gen_mod.py --list
"""
import argparse
import json
import math
import os
import struct

RATE = 48000
TICK = 960            # 48000 * 5 / (2 * 125): the reference's tick at tempo 125
SPEED = 6
ROW = TICK * SPEED

# ------------------------------------------------------------------ notes

PT_PERIODS = [
    856, 808, 762, 720, 678, 640, 604, 570, 538, 508, 480, 453,
    428, 404, 381, 360, 339, 320, 302, 285, 269, 254, 240, 226,
    214, 202, 190, 180, 170, 160, 151, 143, 135, 127, 120, 113,
]
# index 0 = C-1 (period 856); the generator uses index 12 = C-2 as the base
NOTE_BASE = 12


def note(semitones):
    """period for "C-4 + semitones" (index 24 in ProTrackerPeriodTable)."""
    return PT_PERIODS[NOTE_BASE + semitones]


# ------------------------------------------------------------------ file


class Mod:
    def __init__(self, title="harness", magic="M.K.", channels=4, slots=31,
                 norders=1, restart=0, tempo=125, speed=SPEED, flt8=False,
                 delta=False, extra_after_magic=0):
        self.title = title
        self.magic = magic
        self.channels = channels
        self.slots = slots
        self.norders = norders
        self.restart = restart
        self.tempo = tempo
        self.speed = speed
        self.orders = list(range(norders))
        self.samples = []          # list of dicts: name, vals, loop_start, loop_len(words), vol, ft
        self.patterns = {}         # pattern index -> {row: {channel: (period, instr, eff, param)}}
        self.flt8 = flt8           # two physical 4-channel patterns per order item
        self.delta = delta         # Inconexia: delta-coded sample data
        self.extra_after_magic = extra_after_magic

    def sample(self, vals, name="smp", loop_start=0, loop_len=None, vol=64, finetune=0):
        if loop_len is None:
            loop_len = len(vals) // 2
        self.samples.append(dict(name=name, vals=vals, loop_start=loop_start,
                                 loop_len=loop_len, vol=vol, finetune=finetune))
        return len(self.samples)          # 1-based instrument number

    def cell(self, pat, row, ch, period=0, instr=0, eff=0, param=0):
        self.patterns.setdefault(pat, {}).setdefault(row, {})[ch] = (period, instr, eff, param)

    def build(self):
        d = bytearray()
        d += self.title.encode("ascii")[:20].ljust(20, b"\0")
        # sample headers: 30 bytes each
        for i in range(self.slots):
            if i < len(self.samples):
                s = self.samples[i]
                vals = s["vals"]
                length_words = len(vals) // 2
                d += s["name"].encode("ascii")[:22].ljust(22, b"\0")
                d += struct.pack(">HBB", length_words, s["finetune"] & 0x0F, s["vol"])
                d += struct.pack(">HH", s["loop_start"] // 2, s["loop_len"] // 2)
            else:
                d += b"\0" * 30
        d += bytes([self.norders, self.restart])
        orders = list(self.orders)
        if self.flt8:
            orders = [o * 2 for o in orders]      # the loader halves them again
        d += bytes(orders + [0] * (128 - len(orders)))
        d += self.magic.encode("ascii")[:4].ljust(4, b"\0")
        d += b"\0" * self.extra_after_magic
        # patterns: every referenced pattern, 64 rows * channels * 4 bytes
        npats = max(self.orders) + 1 if self.orders else 1
        npats = max(npats, max(self.patterns) + 1 if self.patterns else 1)

        def put_cell(cells, row, ch):
            period, instr, eff, param = cells.get(row, {}).get(ch, (0, 0, 0, 0))
            hi = (period >> 8) & 0x0F
            if instr > 31:
                hi |= 0x10
            return bytes([hi, period & 0xFF, ((instr & 0x0F) << 4) | (eff & 0x0F), param & 0xFF])

        if self.flt8:
            # FLT8: each order item is a pair of 4-channel patterns
            for pat in range(npats):
                cells = self.patterns.get(pat, {})
                for half in range(2):
                    for row in range(64):
                        for ch in range(4):
                            d += put_cell(cells, row, half * 4 + ch)
        else:
            for pat in range(npats):
                cells = self.patterns.get(pat, {})
                for row in range(64):
                    for ch in range(self.channels):
                        d += put_cell(cells, row, ch)
        # sample data: signed 8-bit (delta coded for Inconexia)
        for s in self.samples:
            vals = list(s["vals"])
            if self.delta:
                out, prev = [], 0
                for v in vals:
                    out.append((v - prev) & 0xFF)
                    prev = v
                vals = out
            d += bytes((v & 0xFF) for v in vals)
        return bytes(d)


def sine(n, amp=100, period=64):
    return [int(amp * math.sin(2 * math.pi * i / period)) for i in range(n)]


def square(n, amp=100, period=64):
    return [amp if (i // (period // 2)) % 2 == 0 else -amp for i in range(n)]


def ramp(n, amp=100):
    return [int(-amp + 2 * amp * i / n) for i in range(n)]


# ---------------------------------------------------------------- cases


def base_mod(**kw):
    m = Mod(**kw)
    ins = m.sample(sine(256, 90, 32), loop_len=256)
    m.cell(0, 0, 0, note(0), ins)
    return m, ins


def seg(row0, row1, label=None):
    return dict(row=label or ("r%d" % row0), start=int(row0 * ROW), end=int(row1 * ROW))


def case_base():
    m, _ = base_mod()
    return m, dict(effect="note C-4, no effect", segments=[seg(0, 1), seg(1, 3), seg(3, 6)])


def case_loop():
    m = Mod()
    ins = m.sample(sine(256, 90, 32), loop_start=64, loop_len=128)
    m.cell(0, 0, 0, note(0), ins)
    return m, dict(effect="forward loop 64+128", segments=[seg(0, 2), seg(2, 5)])


def case_nst31():                      # N.T. with 31 slots: NoiseTracker, vblank timing
    # 15-slot (15-instrument) modules are not supported by the reference
    # (Load_mod.cpp always reads 31 headers); such files must fail to load.
    m = Mod(magic="N.T.")
    ins = m.sample(sine(256, 90, 32), loop_len=256)
    m.cell(0, 0, 0, note(0), ins)
    m.cell(0, 1, 0, 0, 0, 0x0F, 0x0C)   # vblank: F0C is the speed
    return m, dict(effect="N.T. 31-slot header, vblank timing", segments=[seg(0, 2), seg(2, 4)])


def case_sig_xchn():                   # 8CHN
    m = Mod(magic="8CHN", channels=8)
    ins = m.sample(sine(256, 90, 32), loop_len=256)
    m.cell(0, 0, 0, note(0), ins)
    m.cell(0, 0, 7, note(12), ins)
    return m, dict(effect="8CHN (8 channels)", segments=[seg(0, 2), seg(2, 4)])


def case_sig_xxch():                   # 12CH
    m = Mod(magic="12CH", channels=12)
    ins = m.sample(sine(256, 90, 32), loop_len=256)
    m.cell(0, 0, 0, note(0), ins)
    return m, dict(effect="12CH (12 channels)", segments=[seg(0, 2)])


def case_sig_tdz():                    # TDZ4
    m = Mod(magic="TDZ4", channels=4)
    ins = m.sample(sine(256, 90, 32), loop_len=256)
    m.cell(0, 0, 0, note(0), ins)
    return m, dict(effect="TDZ4 (TakeTracker)", segments=[seg(0, 2)])


def case_sig_flt4():                   # FLT4: Startrekker, vblank timing
    m = Mod(magic="FLT4")
    ins = m.sample(sine(256, 90, 32), loop_len=256)
    m.cell(0, 0, 0, note(0), ins)
    m.cell(0, 1, 0, 0, 0, 0x0F, 0x04)   # F04 under vblank timing = speed 4
    return m, dict(effect="FLT4 vblank timing (Fxx sets the speed)", segments=[seg(0, 2), seg(2, 4)])


def case_mkk_vblank():                 # M&K!: NoiseTracker, vblank timing
    m = Mod(magic="M&K!")
    ins = m.sample(sine(256, 90, 32), loop_len=256)
    m.cell(0, 0, 0, note(0), ins)
    m.cell(0, 1, 0, 0, 0, 0x0F, 0x0C)
    return m, dict(effect="M&K! vblank timing (F0C = speed 12, not tempo)", segments=[seg(0, 2), seg(2, 5)])


def case_tempo_cia():                  # M.K. with Fxx >= 0x20 = tempo
    m = Mod()
    ins = m.sample(sine(256, 90, 32), loop_len=256)
    m.cell(0, 0, 0, note(0), ins)
    m.cell(0, 1, 0, 0, 0, 0x0F, 0x7D)   # tempo 125 -> same as default
    m.cell(0, 2, 0, 0, 0, 0x0F, 0x64)   # tempo 100
    return m, dict(effect="M.K. CIA timing: F64 sets tempo 100", segments=[seg(0, 2), seg(2, 5)])


def case_effects():
    """One row per effect family, each 4 rows apart."""
    m = Mod()
    ins = m.sample(sine(512, 90, 64), loop_len=512)
    m.cell(0, 0, 0, note(0), ins)
    m.cell(0, 2, 0, 0, 0, 0x04, 0x83)   # vibrato speed 8 depth 3
    m.cell(0, 6, 0, note(12))
    m.cell(0, 6, 0, note(12), 0, 0x03, 0x08)   # tone porta
    m.cell(0, 10, 0, 0, 0, 0x0A, 0x02)         # volume slide down
    m.cell(0, 14, 0, 0, 0, 0x00, 0x37)         # arpeggio
    m.cell(0, 18, 0, 0, 0, 0x09, 0x02)         # sample offset
    m.cell(0, 22, 0, 0, 0, 0x01, 0x04)         # porta up
    return m, dict(effect="MOD effects: 4xx 3xx Axy 0xy 9xx 1xx",
                   segments=[seg(0, 2, "vib"), seg(6, 8, "porta"), seg(10, 12, "volslide"),
                             seg(14, 16, "arp"), seg(18, 20, "offset"), seg(22, 24, "portaup")])


def case_extended():
    m = Mod()
    ins = m.sample(sine(512, 90, 64), loop_len=512)
    m.cell(0, 0, 0, note(0), ins)
    m.cell(0, 2, 0, 0, 0, 0x0E, 0x91)   # E9x retrigger
    m.cell(0, 6, 0, 0, 0, 0x0E, 0xA2)   # EAx fine vol up
    m.cell(0, 10, 0, 0, 0, 0x0E, 0xB2)  # EBx fine vol down
    m.cell(0, 14, 0, 0, 0, 0x0E, 0xC3)  # ECx note cut
    m.cell(0, 18, 0, 0, 0, 0x0E, 0x42)  # E4x vibrato waveform
    m.cell(0, 22, 0, 0, 0, 0x0E, 0x82)  # E8x panning
    # ECx cuts the note, so those segments are mostly silence: the pitch
    # estimate there is noise, the level and the cut position are the check.
    return m, dict(effect="Exy: E9x EAx EBx ECx E4x E8x", no_pitch=True,
                   segments=[seg(2, 4, "e9"), seg(6, 8, "ea"), seg(10, 12, "eb"),
                             seg(14, 16, "ec"), seg(18, 20, "e4"), seg(22, 24, "e8")])


def case_panning():
    m = Mod()
    ins = m.sample(sine(512, 90, 64), loop_len=512)
    m.cell(0, 0, 0, note(0), ins)
    m.cell(0, 0, 1, note(0), ins)
    m.cell(0, 1, 0, 0, 0, 0x08, 0x00)   # 8xx panning left
    m.cell(0, 3, 0, 0, 0, 0x08, 0xFF)   # 8xx panning right
    return m, dict(effect="MOD panning: LRRL default, 8xx", segments=[seg(0, 1), seg(1, 3), seg(3, 5)])


def case_sample_len2():
    m = Mod()
    ins = m.sample([10, -10], loop_len=0)          # 2 frames -> no sample
    m.cell(0, 0, 0, note(0), ins)
    ins2 = m.sample(sine(256, 90, 32), loop_len=256)
    m.cell(0, 3, 0, note(0), ins2)
    return m, dict(effect="sample length 2 is dropped", segments=[seg(0, 2), seg(3, 5)])


def case_flt8():                       # Startrekker 8 channels: paired 4-channel patterns
    m = Mod(magic="FLT8", channels=8, flt8=True)
    ins = m.sample(sine(256, 90, 32), loop_len=256)
    m.cell(0, 0, 0, note(0), ins)      # channel 0 (even pattern)
    m.cell(0, 0, 5, note(12), ins)     # channel 5 (odd pattern)
    m.cell(0, 2, 7, note(7), ins)
    return m, dict(effect="FLT8: 8 channels from paired patterns", segments=[seg(0, 2), seg(2, 4)])


def case_delta():                      # Inconexia: delta-coded samples
    m = Mod(magic="M\0\0\0", delta=True)
    ins = m.sample(sine(256, 90, 32), loop_len=256)
    m.cell(0, 0, 0, note(0), ins)
    return m, dict(effect="Inconexia delta samples (M\\0\\0\\0)", segments=[seg(0, 2), seg(2, 4)])


def case_fa08():                       # Digital Tracker: pattern data 4 bytes later
    m = Mod(magic="FA08", channels=8, extra_after_magic=4)
    ins = m.sample(sine(256, 90, 32), loop_len=256)
    m.cell(0, 0, 0, note(0), ins)
    return m, dict(effect="FA08 Digital Tracker (pattern data at 1088)", segments=[seg(0, 2)])


def case_speed1():                     # one tick per row: the slides run on tick 0
    m = Mod()
    ins = m.sample(sine(512, 90, 64), loop_len=512)
    m.cell(0, 0, 0, note(0), ins)
    m.cell(0, 1, 0, 0, 0, 0x0F, 0x01)  # speed 1
    for r in range(2, 10):
        m.cell(0, r, 0, 0, 0, 0x0A, 0x02)   # volume slide down 2
    return m, dict(effect="speed 1: volume slides and porta on the only tick",
                   segments=[seg(0, 2), seg(2, 6), seg(6, 10)])


def case_one_shot_loop():
    m = Mod()
    ins = m.sample(sine(256, 90, 32), loop_start=0, loop_len=256)   # loop from 0
    m.cell(0, 0, 0, note(0), ins)
    return m, dict(effect="ProTracker one-shot loop (loop from 0)", segments=[seg(0, 2), seg(2, 4)])


CASES = {
    "base": case_base,
    "loop": case_loop,
    "nst31": case_nst31,
    "sig_xchn": case_sig_xchn,
    "sig_xxch": case_sig_xxch,
    "sig_tdz": case_sig_tdz,
    "sig_flt4": case_sig_flt4,
    "mkk_vblank": case_mkk_vblank,
    "tempo_cia": case_tempo_cia,
    "effects": case_effects,
    "extended": case_extended,
    "panning": case_panning,
    "sample_len2": case_sample_len2,
    "one_shot_loop": case_one_shot_loop,
    "speed1": case_speed1,
    "flt8": case_flt8,
    "delta": case_delta,
    "fa08": case_fa08,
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
            mod, meta = CASES[name]()
            print("%-14s %s" % (name, meta["effect"]))
        return
    names = sorted(CASES) if args.all else [args.case]
    os.makedirs(args.outdir, exist_ok=True)
    for name in names:
        mod, meta = CASES[name]()
        data = mod.build()
        open(os.path.join(args.outdir, name + ".mod"), "wb").write(data)
        meta = dict(meta, name=name)
        meta.setdefault("no_pitch", False)
        meta.setdefault("repeat", False)
        json.dump(meta, open(os.path.join(args.outdir, name + ".json"), "w"), indent=1)


if __name__ == "__main__":
    main()
