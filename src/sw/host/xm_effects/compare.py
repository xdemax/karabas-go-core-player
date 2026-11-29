#!/usr/bin/env python3
"""Compare two 48 kHz stereo WAV renders segment by segment.

Metrics per segment: RMS ratio (dB), pitch (zero crossings + autocorrelation),
L/R balance and silence/clip flags.  A fixed gain offset (measured on a control
render) can be supplied so that differences reflect the effect, not the
mixer's headroom.
"""
import argparse
import json
import math
import struct
import sys
import wave


def read_wav(path):
    """Return (left, right) float lists, 48 kHz stereo expected."""
    with open(path, "rb") as f:
        data = f.read()
    if data[:4] != b"RIFF" or data[8:12] != b"WAVE":
        raise ValueError("%s: not a WAV" % path)
    pos = 12
    fmt = None
    pcm = None
    while pos + 8 <= len(data):
        cid = data[pos:pos + 4]
        sz = struct.unpack_from("<I", data, pos + 4)[0]
        body = data[pos + 8:pos + 8 + sz]
        if cid == b"fmt ":
            fmt = body
        elif cid == b"data":
            pcm = body
        pos += 8 + sz + (sz & 1)
    if fmt is None or pcm is None:
        raise ValueError("%s: no fmt/data chunk" % path)
    tag, ch, sr = struct.unpack_from("<HHI", fmt, 0)
    bits = struct.unpack_from("<H", fmt, 14)[0]
    if sr != 48000:
        raise ValueError("%s: samplerate %d, expected 48000" % (path, sr))
    if ch < 1:
        raise ValueError("%s: no channels" % path)
    if tag == 3 and bits == 32:
        vals = struct.unpack("<%df" % (len(pcm) // 4), pcm[:len(pcm) // 4 * 4])
        scale = 32768.0
    elif tag == 1 and bits == 16:
        vals = struct.unpack("<%dh" % (len(pcm) // 2), pcm[:len(pcm) // 2 * 2])
        scale = 1.0
    else:
        raise ValueError("%s: unsupported fmt tag=%d bits=%d" % (path, tag, bits))
    left = [vals[i] * scale for i in range(0, len(vals) - ch + 1, ch)]
    if ch > 1:
        right = [vals[i] * scale for i in range(1, len(vals) - ch + 2, ch)]
    else:
        right = left
    return left, right


def rms(x):
    if not x:
        return 0.0
    return math.sqrt(sum(v * v for v in x) / len(x))


def db(x):
    return 20.0 * math.log10(x / 32768.0) if x > 0 else -120.0


def zc_freq(x, sr):
    """Frequency from interpolated zero crossings."""
    if len(x) < 64:
        return 0.0
    n = 0
    first = last = None
    prev = x[0]
    for i in range(1, len(x)):
        cur = x[i]
        if (prev < 0 <= cur) or (prev >= 0 > cur):
            t = i - 1 + (abs(prev) / (abs(prev) + abs(cur)) if prev != cur else 0)
            if first is None:
                first = t
            last = t
            n += 1
        prev = cur
    if n < 2 or last is None or last <= first:
        return 0.0
    return (n - 1) * sr / (2.0 * (last - first))


def autocorr_freq(x, sr, f0):
    """Refine a zero-crossing estimate by autocorrelation around f0."""
    if f0 <= 0:
        return 0.0
    n = min(len(x), 8192)
    if n < 512:
        return f0
    s = (len(x) - n) // 2
    seg = x[s:s + n]
    m = sum(seg) / n
    seg = [v - m for v in seg]
    # decimate by 4 with a crude box filter (12 kHz is plenty for <=1.2 kHz)
    dec = []
    for i in range(0, n - 3, 4):
        dec.append((seg[i] + seg[i + 1] + seg[i + 2] + seg[i + 3]) * 0.25)
    dsr = sr / 4.0
    lag0 = int(round(dsr / f0))
    lo = max(2, int(lag0 * 0.8))
    hi = min(len(dec) - 8, int(lag0 * 1.25) + 2)
    if hi <= lo:
        return f0
    best = -1e30
    bestlag = lag0
    for lag in range(lo, hi + 1):
        c = 0.0
        for i in range(0, len(dec) - lag, 2):
            c += dec[i] * dec[i + lag]
        if c > best:
            best = c
            bestlag = lag
    # parabolic interpolation around the peak
    def corr(lag):
        c = 0.0
        for i in range(0, len(dec) - lag, 2):
            c += dec[i] * dec[i + lag]
        return c
    if 0 < bestlag < len(dec) - 8:
        a, b, c = corr(bestlag - 1), best, corr(bestlag + 1)
        den = a - 2 * b + c
        frac = 0.5 * (a - c) / den if den else 0.0
        if abs(frac) < 1:
            bestlag += frac
    return dsr / bestlag if bestlag else 0.0


def pitch_stats(x, sr):
    """Autocorrelation pitch over the segment (robust to gated/muted gaps),
    plus the zero-crossing contour for the report."""
    if not x:
        return 0.0, 0.0, 0.0
    # zero-crossing contour (only windows with real energy)
    win = int(sr * 0.06)
    hop = max(1, win // 2)
    vals = []
    overall = rms(x)
    if overall <= 0:
        return 0.0, 0.0, 0.0
    nwin = 0
    skipped = 0
    for s in range(0, max(1, len(x) - win + 1), hop):
        nwin += 1
        seg = x[s:s + win]
        if rms(seg) < overall * 0.4:
            skipped += 1
            continue
        f = zc_freq(seg, sr)
        if 35.0 < f < 2000.0:
            vals.append(f)
    vals.sort()
    pmin = vals[0] if vals else 0.0
    pmax = vals[-1] if vals else 0.0

    # main pitch: normalized autocorrelation on a box-decimated signal
    n = min(len(x), 8192)
    s = (len(x) - n) // 2
    seg = x[s:s + n]
    m = sum(seg) / n
    seg = [v - m for v in seg]
    dec = []
    for i in range(0, n - 3, 4):
        dec.append((seg[i] + seg[i + 1] + seg[i + 2] + seg[i + 3]) / 4.0)
    dsr = sr / 4.0
    if len(dec) < 64:
        med = vals[len(vals) // 2] if vals else 0.0
        return med, pmin, pmax
    lo = max(2, int(dsr / 1000.0))
    hi = min(len(dec) - 8, int(dsr / 60.0) + 1)
    e = [v * v for v in dec]
    # prefix sums for normalized correlation
    pre = [0.0]
    for v in e:
        pre.append(pre[-1] + v)
    scores = {}
    for lag in range(lo, hi + 1):
        c = 0.0
        for i in range(0, len(dec) - lag):
            c += dec[i] * dec[i + lag]
        a = pre[len(dec) - lag]
        b = pre[len(dec)] - pre[lag]
        den = math.sqrt(a * b) if a > 0 and b > 0 else 0.0
        scores[lag] = c / den if den else 0.0
    if not scores:
        med = vals[len(vals) // 2] if vals else 0.0
        return med, pmin, pmax
    maxv = max(scores.values())
    if maxv < 0.30:
        med = vals[len(vals) // 2] if vals else 0.0
        return med, pmin, pmax
    bestlag = max(scores, key=scores.get)
    # octave correction: a retriggered/gated tone can put the strongest peak
    # at twice the true period
    for _ in range(2):
        h = int(round(bestlag / 2.0))
        if h >= lo and scores.get(h, -1.0) > maxv * 0.85:
            bestlag = h
            maxv = scores[h]
    if (bestlag - 1) in scores and (bestlag + 1) in scores:
        a, b, c = scores[bestlag - 1], scores[bestlag], scores[bestlag + 1]
        den = a - 2 * b + c
        if den:
            frac = 0.5 * (a - c) / den
            if abs(frac) < 1:
                bestlag += frac
    f = dsr / bestlag if bestlag else 0.0
    if nwin and skipped * 4 > nwin and vals:
        # gated (tremor, note cut): the autocorrelation is biased by the gaps
        f = vals[len(vals) // 2]
    elif pmin > 0 and (f <= 0 or f > pmin * 1.8):
        # a gated tremor/tremolo can correlate strongest at a harmonic; the
        # lowest zero-crossing window is the note itself
        f = pmin
    return f, pmin, pmax


def balance(l, r):
    al, ar = rms(l), rms(r)
    if al <= 1e-9 and ar <= 1e-9:
        return 0.0
    if al <= 1e-9:
        return -60.0
    if ar <= 1e-9:
        return 60.0
    v = 20.0 * math.log10(al / ar)
    return max(-60.0, min(60.0, v))


def align_lag(ours, ref):
    """Our renderer starts row 0 one tick (960 samples) late.  Find the
    offset from the first onset, falling back to envelope correlation.
    The mono sum is used so that hard-panned material still aligns."""
    def mono(x):
        # absolute sum: robust for hard-panned material and for surround
        # channels, whose L+R is zero
        return [abs(l) + abs(r) for l, r in zip(x[0], x[1])]
    om, rm = mono(ours), mono(ref)
    def onset(x):
        for i, v in enumerate(x):
            if abs(v) > 300.0:
                return i
        return -1
    oo, ro = onset(om), onset(rm)
    if oo >= 0 and ro >= 0 and abs(oo - ro) < 4800:
        return oo - ro
    # envelope correlation, +/- 80 ms
    def env(x):
        step = 64
        return [sum(abs(v) for v in x[i:i + step])
                for i in range(0, min(len(x), 48000), step)]
    eo, er = env(om), env(rm)
    best, bl = -1.0, 0
    for lag in range(-60, 61):
        s = 0.0
        for i in range(60, len(eo) - 60):
            j = i + lag
            if 0 <= j < len(er):
                s += eo[i] * er[j]
        if s > best:
            best, bl = s, lag
    return bl * 64


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--ours", required=True)
    ap.add_argument("--ref", required=True)
    ap.add_argument("--json")
    ap.add_argument("--label", default="")
    ap.add_argument("--gain-db", type=float, default=0.0)
    ap.add_argument("--rms-tol", type=float, default=2.0)
    ap.add_argument("--cents-tol", type=float, default=17.0)
    ap.add_argument("--bal-tol", type=float, default=8.0)
    ap.add_argument("--cents-tol-override", type=float, default=None)
    ap.add_argument("--csv")
    ap.add_argument("--gain-only", action="store_true")
    a = ap.parse_args()

    ol, orr = read_wav(a.ours)
    rl, rr = read_wav(a.ref)
    lag = align_lag((ol, orr), (rl, rr))
    # shift ours so ours[lag + i] corresponds to ref[i]
    def shifted(x):
        if lag >= 0:
            return x[lag:]
        return [0.0] * (-lag) + x
    ol, orr = shifted(ol), shifted(orr)
    n = min(len(ol), len(rl))
    if n < 1024:
        print("%s: render too short (%d)" % (a.label or a.ours, n))
        return 0
    ol, orr, rl, rr = ol[:n], orr[:n], rl[:n], rr[:n]

    rms_tol = a.rms_tol
    if a.gain_only:
        g = db(rms(ol)) - db(rms(rl))
        print("%.3f" % g)
        return 0

    segs = []
    info = None
    if a.json:
        with open(a.json) as f:
            info = json.load(f)
        segs = info.get("segments") or []
    if not segs:
        segs = [{"row": "all", "start": 0, "end": n}]
    cents_tol = a.cents_tol
    bal_tol = a.bal_tol
    if info is not None:
        if info.get("rms_tol") is not None:
            rms_tol = float(info["rms_tol"])
        if info.get("cents_tol") is not None:
            cents_tol = float(info["cents_tol"])
        if info.get("bal_tol") is not None:
            bal_tol = float(info["bal_tol"])

    out = []
    out.append("  %-10s %8s %8s %7s %8s %8s %7s %8s %7s  %s" %
               ("segment", "ourRMS", "refRMS", "dRMS", "ourHz", "refHz",
                "cents", "balDif", "spread", "verdict"))
    nfail = 0
    worst_db = 0.0
    worst_cents = 0.0
    for s in segs:
        a0 = max(0, int(s["start"]))
        a1 = min(n, int(s["end"]))
        # keep away from segment edges: row boundaries can differ by a tick
        margin = int((a1 - a0) * 0.10)
        a0 += margin
        a1 -= margin
        if a1 - a0 < 512:
            continue
        so_l, so_r = ol[a0:a1], orr[a0:a1]
        sr_l, sr_r = rl[a0:a1], rr[a0:a1]
        om, rm = rms(so_l + so_r), rms(sr_l + sr_r)
        odb, rdb = db(om), db(rm)
        ddb = odb - rdb - a.gain_db
        if om < 32.8 and rm < 32.8:
            ddb = 0.0          # both silent: no meaningful level difference
        op, omin, omax = pitch_stats(so_l, 48000)
        rp, rmin, rmax = pitch_stats(sr_l, 48000)
        cents = 1200.0 * math.log2(op / rp) if op > 0 and rp > 0 else 0.0
        ob = balance(so_l, so_r)
        rb = balance(sr_l, sr_r)
        bd = ob - rb if abs(ob) < 59.9 and abs(rb) < 59.9 else 0.0
        # pitch contour spread: catches a wrong vibrato/tremolo depth or rate,
        # which the median pitch cannot see.  Enforced only when the case asks
        # for it (spread_tol in the json), so the other harnesses are unaffected.
        ospread = (omax - omin) / op if op > 0 else 0.0
        rspread = (rmax - rmin) / rp if rp > 0 else 0.0
        osil = om < 32.8
        rsil = rm < 32.8
        oclip = max(max(map(abs, so_l)), max(map(abs, so_r))) >= 32700
        rclip = max(max(map(abs, sr_l)), max(map(abs, sr_r))) >= 32700
        if osil and rsil:
            verdict = "PASS(silent)"
        elif osil != rsil:
            verdict = "FAIL(level)"
        else:
            bad = []
            if abs(ddb) > rms_tol:
                bad.append("rms")
            gated = (omax > omin * 1.8) and omin > 0
            if (not (info and info.get("no_pitch"))) and op > 0 and rp > 0 and abs(cents) > (35.0 if gated else cents_tol):
                bad.append("pitch")
            if abs(bd) > bal_tol:
                bad.append("bal")
            if info is not None and info.get("spread_tol") is not None and not osil and not rsil:
                tol = float(info["spread_tol"])
                if ospread > tol or rspread > tol:
                    if abs(ospread - rspread) > tol:
                        bad.append("spread")
            if oclip != rclip:
                bad.append("clip")
            verdict = "FAIL(" + ",".join(bad) + ")" if bad else "PASS"
        if verdict.startswith("FAIL"):
            nfail += 1
        if not osil and not rsil:
            worst_db = max(worst_db, abs(ddb))
            worst_cents = max(worst_cents, abs(cents))
        name = str(s.get("row", "?"))
        out.append("  %-10s %8.1f %8.1f %+7.1f %8.1f %8.1f %+7.1f %+8.1f %7.3f  %s" %
                   (name, odb, rdb, ddb, op, rp, cents, bd, ospread, verdict))
        if a.csv:
            with open(a.csv, "a") as f:
                f.write("%s,%s,%.2f,%.2f,%.2f,%.1f,%.1f,%.1f,%s\n" %
                        (a.label or info.get("name", ""), name, om, rm,
                         ddb, op, rp, cents, verdict))
        if info is not None and info.get("rows") and s.get("row") != "all":
            try:
                row = info["rows"][int(s["row"])]
                out.append("             note=%s eff=%s par=%s" % tuple(row))
            except (ValueError, IndexError):
                pass

    label = a.label or (info.get("name") if info else a.ours)
    if info is not None and info.get("effect"):
        out.insert(0, "%s: %s  (lag %+d samples)" % (label, info["effect"], lag))
    else:
        out.insert(0, "%s  (lag %+d samples)" % (label, lag))
    print("\n".join(out))
    print("  SUMMARY %s: %s  worst|dRMS|=%.2f dB worst|cents|=%.1f" %
          (label, "FAIL" if nfail else "PASS", worst_db, worst_cents))
    return 0


if __name__ == "__main__":
    sys.exit(main())
