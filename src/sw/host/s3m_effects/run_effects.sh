#!/bin/sh
# Render every S3M effect case with our replayer and with libopenmpt 0.8.10
# (openmpt123), then compare them segment by segment.
#
#   sh src/sw/host/s3m_effects/run_effects.sh [case ...]
#
# With no arguments all cases from gen_s3m.py are rendered.
set -e
cd "$(dirname "$0")/../.."          # src/sw
HOST=host/s3m_effects
OUT=$HOST/out
GEN=$HOST/gen_s3m.py
CMP=$HOST/compare.py
mkdir -p "$OUT"

cc -O2 -DHOST -I. -Ifatfs -o host/render_s3m host/render_s3m.c \
   s3m_fpga.c fastmix.c resample.c analysis.c mixer.c player_info.c

if [ $# -gt 0 ]; then
  for c in "$@"; do python3 "$GEN" --outdir "$OUT" --case "$c" >/dev/null; done
else
  rm -f "$OUT"/*.s3m "$OUT"/*.json
  python3 "$GEN" --outdir "$OUT" --all >/dev/null
fi

render_pair() {
  name=$1
  ./host/render_s3m "$OUT/$name.s3m" "$OUT/$name.our.wav" 8 >/dev/null 2>&1
  rm -f "$OUT/$name.s3m.wav"
  ( cd "$OUT" && openmpt123 --render --no-float --dither 0 -q \
      --samplerate 48000 "$name.s3m" >/dev/null 2>&1 )
}

if [ ! -f "$OUT/control.our.wav" ] || [ ! -f "$OUT/control.s3m.wav" ]; then
  render_pair control
fi
GAIN=$(python3 "$CMP" --gain-only --ours "$OUT/control.our.wav" \
                        --ref "$OUT/control.s3m.wav")
echo "control gain offset: ${GAIN} dB (our mixer vs libopenmpt headroom)"

: > "$OUT/results.csv"
for s3m in "$OUT"/*.s3m; do
  name=$(basename "$s3m" .s3m)
  [ "$name" = control ] && continue
  if [ $# -gt 0 ] && ! printf '%s\n' "$@" | grep -qx "$name"; then
    continue
  fi
  render_pair "$name"
  python3 "$CMP" --ours "$OUT/$name.our.wav" --ref "$OUT/$name.s3m.wav" \
      --json "$OUT/$name.json" --label "$name" --gain-db "$GAIN" \
      --csv "$OUT/results.csv" || true
done

echo
echo "==== effect -> verdict (worst segment) ===="
python3 - "$OUT/results.csv" "$OUT" <<'PY'
import json
import os
import sys
rows = {}
for line in open(sys.argv[1]):
    p = line.strip().split(',')
    if len(p) < 9:
        continue
    name, seg = p[0], p[1]
    om, rm, ddb, op, rp, cents = map(float, p[2:8])
    verdict = p[8]
    r = rows.setdefault(name, dict(db=0.0, cents=0.0, fail=0, n=0,
                                   effect=name))
    r['n'] += 1
    r['db'] = max(r['db'], abs(ddb))
    if op > 0 and rp > 0:
        r['cents'] = max(r['cents'], abs(cents))
    if verdict.startswith('FAIL'):
        r['fail'] += 1
for name, r in rows.items():
    jp = os.path.join(sys.argv[2], name + '.json')
    if os.path.exists(jp):
        try:
            r['effect'] = json.load(open(jp)).get('effect', name)
        except Exception:
            pass
print("%-7s %-36s %7s %7s %8s  %s" %
      ("case", "effect", "worstdB", "worstC", "verdict", "failing"))
for name in sorted(rows):
    r = rows[name]
    print("%-7s %-36s %7.2f %7.1f %8s  %d/%d" %
          (name, r['effect'][:36], r['db'], r['cents'],
           'FAIL' if r['fail'] else 'PASS', r['fail'], r['n']))
PY
