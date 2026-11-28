#!/usr/bin/env python3
"""Generate small one-channel S3M files that exercise one effect at a time.

The sample is a single 64-frame sine (or square) loop; at note 0x40 and
c2spd 8363 it plays ~130.7 Hz, which is easy to track with autocorrelation.

Usage:
  gen_s3m.py --list
  gen_s3m.py --outdir DIR --all
  gen_s3m.py --outdir DIR --case H84
  gen_s3m.py OUT.s3m --case H84 [--json OUT.json]
Also importable: CASES, build_case().
"""
import argparse
import json
import math
import os
import struct

BASE = 0x40        # C-4 in the player's note numbering
UP = 0x44          # E-4, the tone-portamento destination
SPEED = 6
BPM = 125
C2SPD = 8363
LOOP = 64
SAMPLE_RATE = 48000


def sample_bytes(kind="sine", length=LOOP, amp=100):
    if kind == "stereo":
        base = sample_bytes("sine", length, amp)
        return base + base          # S3M stereo: L block then R block
    out = bytearray()
    for i in range(length):
        if kind == "square":
            v = amp if (i % length) < length // 2 else -amp
        else:
            v = int(round(amp * math.sin(2.0 * math.pi * i / length)))
        out.append((v + 128) & 0xFF)     # ffi=2: unsigned 8-bit PCM
    return bytes(out)


def note_cell(note, ins=1, vol=None, eff=None, par=0, ch=0):
    """One pattern cell. note may be None (effect/volume only)."""
    what = ch & 0x1F
    body = bytearray()
    if note is not None:
        what |= 0x20
        body += bytes((note & 0xFF, ins & 0xFF))
    if vol is not None:
        what |= 0x40
        body.append(vol & 0xFF)
    if eff is not None:
        what |= 0x80
        # effect letters above S3M's Z are kept as raw numbers by callers
        ev = eff if isinstance(eff, int) else (ord(eff.upper()) - ord('A') + 1)
        body += bytes((ev & 0xFF, par & 0xFF))
    return bytes((what,)) + bytes(body)


def row_bytes(cells, chn=1):
    data = bytearray()
    for c in cells:
        data += c
    data.append(0)
    return bytes(data)


def build_case(name, rows, patterns=None, orders=None, sample="sine", spec=None):
    """rows: list of (note, eff, par) for pattern 0. patterns: extra patterns.

    Every pattern is padded to 64 rows (ST3 has fixed 64-row patterns).
    The song is terminated by an empty order after the last pattern.
    """
    if patterns is None:
        patterns = []
    pats = [rows] + patterns
    pat_blocks = []
    for pr in pats:
        data = bytearray()
        for i in range(64):
            if i < len(pr):
                cell = pr[i]
                note, eff, par = cell[0], cell[1], cell[2]
                vol = cell[3] if len(cell) > 3 else None
                data += row_bytes([note_cell(note, vol=vol, eff=eff, par=par)])
            else:
                data.append(0)
        pat_blocks.append(bytes(data))
    if orders is None:
        orders = list(range(len(pats)))
    orders = list(orders) + [0xFF]
    return make_s3m(name, pat_blocks, orders, sample, spec)


def make_s3m(title, pat_blocks, orders, sample_kind="sine", spec=None):
    spec = spec or {}
    smp_len = int(spec.get("len", LOOP))
    loop_start = int(spec.get("loop_start", 0))
    loop_end = int(spec.get("loop_end", smp_len))
    c5 = int(spec.get("c5", C2SPD))
    mv = int(spec.get("mv", 0))
    cwtv = int(spec.get("cwtv", 0x1320))
    npat = len(pat_blocks)
    insnum = 1
    ordnum = len(orders)
    pcm = sample_bytes(sample_kind, smp_len)
    stereo = sample_kind == "stereo"

    hdr = bytearray(0x60)
    t = title.encode("ascii", "replace")[:27]
    hdr[0:len(t)] = t
    hdr[0x1C] = 0x1A
    hdr[0x1D] = 0x10
    struct.pack_into("<HHH", hdr, 0x20, ordnum, insnum, npat)
    struct.pack_into("<H", hdr, 0x26, 0)          # flags
    struct.pack_into("<H", hdr, 0x28, cwtv)       # cwtv (ST3.20 by default)
    struct.pack_into("<H", hdr, 0x2A, 2)          # ffi: unsigned 8-bit (newVersion)
    hdr[0x2C:0x30] = b"SCRM"
    hdr[0x30] = 64                                # global volume
    hdr[0x31] = SPEED
    hdr[0x32] = BPM
    hdr[0x33] = mv                                # master mix volume (0 = mono preamp)
    hdr[0x34] = 0
    hdr[0x35] = 0                                 # no default pan table

    body = bytearray()
    body += bytes(orders)
    ins_ptr_pos = len(body)
    body += b"\x00\x00"                           # instrument parapointer
    pat_ptr_pos = len(body)
    body += b"\x00\x00" * npat

    # instrument header
    while len(body) % 16:
        body.append(0)
    ins_off = len(body)
    assert ins_off % 16 == 0
    ih = bytearray(80)
    ih[0] = 1
    ih[1:13] = b"SAMPLE.RAW\x00\x00"
    struct.pack_into("<I", ih, 16, smp_len)
    struct.pack_into("<I", ih, 20, loop_start)
    struct.pack_into("<I", ih, 24, loop_end)
    ih[28] = 64
    ih[31] = 1 | (2 if stereo else 0)             # looped, maybe stereo
    struct.pack_into("<I", ih, 32, c5)
    ih[48:76] = b"SINE LOOP\x00".ljust(28, b"\x00")
    body += ih

    # pattern data, paragraph aligned
    pat_offs = []
    for pb in pat_blocks:
        while len(body) % 16:
            body.append(0)
        pat_offs.append((0x60 + len(body)) // 16)
        body += struct.pack("<H", len(pb)) + pb

    while len(body) % 16:
        body.append(0)
    smp_off = len(body)
    body += pcm
    if len(body) % 16:
        body += b"\x00" * (16 - len(body) % 16)

    struct.pack_into("<H", body, ins_ptr_pos, (0x60 + ins_off) // 16)
    for i, po in enumerate(pat_offs):
        struct.pack_into("<H", body, pat_ptr_pos + 2 * i, po)
    memseg = (0x60 + smp_off) // 16
    ihoff = ins_off
    body[ihoff + 13] = (memseg >> 16) & 0xFF
    struct.pack_into("<H", body, ihoff + 14, memseg & 0xFFFF)

    return bytes(hdr) + bytes(body)


# ---------------------------------------------------------------------------
# Case scripts. Every row is (note, effect-letter-or-None, param).
# A trailing C00 ends the song right after the measured rows.
# ---------------------------------------------------------------------------
N = BASE
E = UP
C00 = (None, "C", 0x00)

CASES = {}


def add(name, rows, patterns=None, orders=None, sample="sine", note="", tags=None,
        spec=None):
    CASES[name] = dict(rows=rows, patterns=patterns, orders=orders,
                       sample=sample, note=note, tags=tags or [], spec=spec)


def eff_rows(letter, par, repeats=3, start=None):
    """note, then `repeats` effect-only rows, then C00."""
    rows = [(start if start is not None else N, None, 0)]
    rows += [(None, letter, par)] * repeats
    rows.append(C00)
    return rows


# control (also the gain reference)
add("control", [(N, None, 0), (N, None, 0), (N, None, 0), (N, None, 0), C00],
    note="steady C-4, no effect")
add("STEREO", [(N, None, 0), (N, None, 0), (N, None, 0), (N, None, 0), C00],
    sample="stereo", note="stereo sample: L/R split, averaged to mono")

# kST3EffectMemory: the memory is shared between the S3M effects
add("D04E00", [(N, None, 0), (None, "D", 0x04), (None, "E", 0x00),
               (None, "E", 0x00), C00], note="D04 then E00 (shared memory)")
add("A03D00", [(N, None, 0), (None, "A", 0x03), (None, "D", 0x00),
               (None, "D", 0x00), C00], note="A03 then D00 (shared memory)")

# A: speed.  Row 1 switches speed, the following rows use it.
add("A03", [(N, None, 0), (None, "A", 0x03), (N, None, 0), (N, None, 0), C00],
    note="A03 speed 3")
add("A08", [(N, None, 0), (None, "A", 0x08), (N, None, 0), (N, None, 0), C00],
    note="A08 speed 8")

# B: position jump.  Order list 0 -> 1 (end marker would cut the song), so
# pattern 1 provides the landed note.
add("B01", [(N, None, 0), (None, "B", 0x01)],
    patterns=[[(N, None, 0), (N, None, 0), C00]], orders=[0, 1],
    note="B01 jump to order 1")

# C: pattern break (BCD row)
add("C01", [(N, None, 0), (N, "C", 0x01)],
    patterns=[[(None, None, 0), (N, None, 0), C00]], orders=[0, 1],
    note="C01 break to order 1 row 1")
add("C10", [(N, None, 0), (N, "C", 0x10)],
    patterns=[[(None, None, 0)] + [(None, None, 0)] * 9 + [(N, None, 0), C00]],
    orders=[0, 1], note="C10 break to row 10")

# D/E/F/G/H/I/J/K/L
add("D04", eff_rows("D", 0x04), note="D04 volume slide down")
add("D40", eff_rows("D", 0x40), note="D40 volume slide up")
add("E23", eff_rows("E", 0x23), note="E23 fine porta down")
add("F04", eff_rows("F", 0x04), note="F04 porta up")
add("G04", [(N, None, 0), (E, "G", 0x04), (E, "G", 0x04), (E, "G", 0x04), C00],
    note="G04 tone portamento C->E")
add("H84", eff_rows("H", 0x84), note="H84 vibrato speed 8 depth 4")
add("H48", eff_rows("H", 0x48), note="H48 vibrato speed 4 depth 8")
add("I42", eff_rows("I", 0x42), note="I42 tremor on2/off2")
add("J37", eff_rows("J", 0x37), note="J37 arpeggio +3/+7")
add("K02", [(N, None, 0), (None, "H", 0x84), (None, "K", 0x02),
            (None, "K", 0x02), C00], note="K02 vibrato + vol slide up")
add("L02", [(N, None, 0), (E, "G", 0x04), (E, "L", 0x02), (E, "L", 0x02), C00],
    note="L02 porta + vol slide up")

# M/N/O/P/Q/R
add("M20", [(N, None, 0), (None, "M", 0x20), (None, "M", 0x40), (None, "M", 0x64), C00],
    note="Mxx channel volume")
add("N04", [(N, None, 0), (None, "N", 0x04), (None, "N", 0x04),
            (None, "N", 0x40), C00], note="Nxy channel volume slide")
add("O02", [(N, None, 0), (None, "O", 0x02), (N, None, 0), (N, None, 0), C00],
    note="O02 sample offset")
add("P08", [(N, None, 0), (None, "P", 0x08), (None, "P", 0x08),
            (None, "P", 0x80), C00], note="Pxy pan slide")
add("Q42", eff_rows("Q", 0x42), note="Q42 retrigger every 2 ticks")
add("R84", eff_rows("R", 0x84), note="R84 tremolo speed 8 depth 4")

# S sub-effects
add("S10", [(N, None, 0), (None, "S", 0x10), (N, None, 0), (N, None, 0), C00],
    note="S10 glissando off")
add("S11", [(N, None, 0), (None, "S", 0x11), (E, "G", 0x04), (E, "G", 0x04),
            (E, "G", 0x04), C00], note="S11 glissando on + G04")
for ft in (1, 4, 8, 12, 15):
    add("S2%X" % ft, [(N, None, 0), (N, "S", 0x20 | ft), (N, "S", 0x20 | ft),
                      (N, "S", 0x20 | ft), C00], note="S2%X finetune" % ft)
add("S30", [(N, None, 0), (None, "S", 0x30), (None, "H", 0x84),
            (None, "H", 0x84), C00], note="S30 sine vibrato wave")
add("S31", [(N, None, 0), (None, "S", 0x31), (None, "H", 0x84),
            (None, "H", 0x84), C00], note="S31 ramp-down vibrato wave")
add("S32", [(N, None, 0), (None, "S", 0x32), (None, "H", 0x84),
            (None, "H", 0x84), C00], note="S32 square vibrato wave")
add("S36", [(N, None, 0), (None, "S", 0x36), (None, "H", 0x84),
            (N, "H", 0x84), (N, "H", 0x84), C00],
    note="S36 square, bit 2 ignored (ST3 mask)")
add("S40", [(N, None, 0), (None, "S", 0x40), (None, "R", 0x84),
            (None, "R", 0x84), C00], note="S40 sine tremolo wave")
add("S41", [(N, None, 0), (None, "S", 0x41), (None, "R", 0x84),
            (None, "R", 0x84), C00], note="S41 ramp-down tremolo wave")
add("S42", [(N, None, 0), (None, "S", 0x42), (None, "R", 0x84),
            (None, "R", 0x84), C00], note="S42 square tremolo wave")
add("S6F", [(N, None, 0), (None, "R", 0x8F), (None, "S", 0x6F),
            (None, "S", 0x6F), C00], note="S6x fine tremolo depth F (IT semantics)")
add("S83", [(N, None, 0), (None, "S", 0x83), (N, None, 0), (N, None, 0), C00],
    note="S83 pan 3")
add("S91", [(N, None, 0), (None, "S", 0x91), (N, None, 0), (N, None, 0), C00],
    note="S91 surround")
add("SA1", [(N, None, 0), (None, "S", 0xA1), (N, None, 0), (N, None, 0), C00],
    note="SA1 surround")
add("SC3", [(N, None, 0), (None, "S", 0xC3), (N, None, 0), (N, None, 0), C00],
    note="SC3 note cut at tick 3")
add("SC0", [(N, None, 0), (None, "S", 0xC0), (N, None, 0), (N, None, 0), C00],
    note="SC0 must not cut (ST3)")
# ---- cases for the behaviours found while matching libopenmpt ----------
# period table and octave arithmetic over the whole range
add("OCTAVES", [(0x20, None, 0), (0x30, None, 0), (0x40, None, 0),
                (0x50, None, 0), (0x60, None, 0), (0x70, None, 0), C00],
    note="C-2..C-7: ST3 period table across octaves")
# a loop with a non-zero start and a long note: the wrap must keep the fraction
add("LOOPMID", [(0x40, None, 0)] + [(None, None, 0)] * 30,
    note="2048-frame sample, loop 1024..2048, long note",
    spec=dict(len=2048, loop_start=1024, loop_end=2048))
# vibrato memory: H00 repeats the last parameters
add("H00MEM", [(0x40, None, 0), (None, "H", 0x48), (None, "H", 0x00),
               (None, "H", 0x00), (None, "H", 0x00), C00],
    note="H48 then H00: vibrato memory")
# surround on/off
add("SURR", [(0x40, None, 0), (None, "S", 0x91), (None, "H", 0x44),
             (0x44, None, 0), (None, "S", 0x90), (None, "H", 0x44), C00],
    note="S91 surround on, S90 off")
# the output period is clamped to 64: Fxx pushes way past it
# (No synthetic period-limit case: libopenmpt's decision to cut a note whose
#  period passes the minimum depends on tracker detection (kST3LimitPeriod),
#  which a hand-made module cannot reproduce faithfully.  Real modules keep the
#  period within range; the clamp itself is covered by s3m_hw_test.)
add("SD2V", [(N, None, None, 40), (None, "S", 0xD2), (N, None, None, 20), C00],
    note="SD2 note delay with a volume column (the column must win)")
add("M20N04", [(N, None, 0), (None, "M", 0x20), (None, "M", 0x00),
               (None, "M", 0x00), C00], note="Mxx channel volume, memory on 00")
add("SB2", [(N, None, 0), (None, "S", 0xB0), (N + 2, None, 0), (N + 4, None, 0),
            (None, "S", 0xB2), (N + 5, None, 0), C00],
    note="SB2 pattern loop: rows 1..4 three times")
add("SE1", [(N, None, 0), (None, "S", 0xE1), (N, None, 0), (N, None, 0), C00],
    note="SE1 pattern delay 1 row")

# U/V/X and the non-ST3 W/Y
add("U84", eff_rows("U", 0x84), note="U84 fine vibrato speed 8 depth 4")
add("U48", eff_rows("U", 0x48), note="U48 fine vibrato speed 4 depth 8")
add("V32", [(N, None, 0), (None, "V", 0x20), (None, "V", 0x40), (None, "V", 0x64), C00],
    note="Vxx global volume")
add("X20", [(N, None, 0), (None, "X", 0x20), (N, None, 0), (N, None, 0), C00],
    note="X20 pan left")
add("X60", [(N, None, 0), (None, "X", 0x60), (N, None, 0), (N, None, 0), C00],
    note="X60 pan right")
add("W12", [(N, None, 0), (None, "W", 0x12), (N, None, 0), (N, None, 0), C00],
    note="W12 is not an ST3 command, must be silent")
add("Y34", [(N, None, 0), (None, "Y", 0x34), (N, None, 0), (N, None, 0), C00],
    note="Y34 is not an ST3 command, must be silent")


def simulate_segments(case):
    """Row start/duration at 125 BPM, honouring Axx speed changes.
    Timing-changing cases (B/C/SE) get no per-row segments."""
    rows = list(case["rows"])
    # drop the trailing C00 that only ends the song
    if rows and rows[-1] == C00:
        rows = rows[:-1]
    if any(r[1] in ("B", "C") or (r[1] == "S" and r[2] and (r[2] >> 4) in (0xB, 0xE))
           for r in rows):
        return []
    segs = []
    pos = 0
    speed = SPEED
    for i, r in enumerate(rows):
        eff, par = r[1], r[2]
        dur = int(round(speed * 120000.0 / BPM))
        segs.append({"row": i, "start": pos, "end": pos + dur})
        pos += dur
        if eff == "A" and par:
            speed = par
    return segs


def write_case(outdir, name, sample_override=None):
    c = CASES[name]
    data = build_case(name, c["rows"], c["patterns"], c["orders"],
                      sample_override or c["sample"], c.get("spec"))
    os.makedirs(outdir, exist_ok=True)
    spath = os.path.join(outdir, name + ".s3m")
    with open(spath, "wb") as f:
        f.write(data)
    info = dict(name=name, effect=c["note"], rows=c["rows"], spec=c.get("spec"),
                segments=simulate_segments(c), sample_rate=SAMPLE_RATE,
                bpm=BPM)
    jpath = os.path.join(outdir, name + ".json")
    with open(jpath, "w") as f:
        json.dump(info, f, indent=1)
    return spath, jpath


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("out", nargs="?", help="output .s3m path")
    ap.add_argument("--case", default="control")
    ap.add_argument("--outdir")
    ap.add_argument("--json")
    ap.add_argument("--all", action="store_true")
    ap.add_argument("--list", action="store_true")
    ap.add_argument("--sample", choices=("sine", "square"))
    a = ap.parse_args()
    if a.list:
        for n in CASES:
            print("%-6s %s" % (n, CASES[n]["note"]))
        return
    if a.all:
        if not a.outdir:
            ap.error("--all needs --outdir")
        for n in CASES:
            write_case(a.outdir, n, a.sample)
        return
    if a.outdir:
        spath, jpath = write_case(a.outdir, a.case, a.sample)
        print(spath)
        return
    if not a.out:
        ap.error("give OUT.s3m or --outdir/--all")
    c = CASES[a.case]
    data = build_case(a.case, c["rows"], c["patterns"], c["orders"],
                      a.sample or c["sample"])
    with open(a.out, "wb") as f:
        f.write(data)
    if a.json:
        with open(a.json, "w") as f:
            json.dump(dict(name=a.case, effect=c["note"], rows=c["rows"],
                           segments=simulate_segments(c),
                           sample_rate=SAMPLE_RATE, bpm=BPM), f, indent=1)


if __name__ == "__main__":
    main()
