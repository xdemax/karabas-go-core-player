#!/bin/sh
# Render every XM effect case with our replayer and with libopenmpt 0.8.10
# (the libopenmpt C API via host/ref_render), then compare segment by segment.
#
#   sh src/sw/host/xm_effects/run_effects.sh [case ...]
#
# With no arguments all cases from gen_xm.py are rendered.
set -e
cd "$(dirname "$0")/../.."          # src/sw
HOST=host/xm_effects
OUT=$HOST/out
GEN=$HOST/gen_xm.py
CMP=$HOST/compare.py
SECS=${XM_SECS:-8}
mkdir -p "$OUT"

cc -O2 -DHOST -I. -Ifatfs -o host/render_xm host/render_xm.c \
   xm_fpga.c fastmix.c resample.c analysis.c mixer.c player_info.c

if [ $# -gt 0 ]; then
  for c in "$@"; do python3 "$GEN" --outdir "$OUT" --case "$c" >/dev/null; done
else
  rm -f "$OUT"/*.xm "$OUT"/*.json
  python3 "$GEN" --outdir "$OUT" --all >/dev/null
fi

# The reference comes from the libopenmpt C API (host/ref_render).  The
# harness only needs the library: either the system one, or any build pointed
# to by LIBOPENMPT_PREFIX (an install prefix or a build directory).
REF=host/ref_render
if [ -n "$LIBOPENMPT_PREFIX" ]; then
  cc -O2 ${LIBOPENMPT_CFLAGS:+-I"$LIBOPENMPT_PREFIX"} -o "$REF" host/ref_render.c \
     -L"$LIBOPENMPT_PREFIX" -lopenmpt -Wl,-rpath,"$LIBOPENMPT_PREFIX" >/dev/null 2>&1
else
  cc -O2 -o "$REF" host/ref_render.c -lopenmpt >/dev/null 2>&1
fi
echo "reference: $("$REF" --version 2>/dev/null)"

render_pair() {
  name=$1
  rep=$(python3 -c 'import json,sys
try: print(-1 if json.load(open(sys.argv[1])).get("repeat") else 0)
except Exception: print(0)' "$OUT/$name.json")
  ./host/render_xm "$OUT/$name.xm" "$OUT/$name.our.wav" "$SECS" >/dev/null 2>&1
  REF_REPEAT=$rep ./$REF "$OUT/$name.xm" "$OUT/$name.xm.wav" "$SECS" >/dev/null 2>&1
}

render_pair control 2>/dev/null || true

: > "$OUT/results.csv"
for xm in "$OUT"/*.xm; do
  name=$(basename "$xm" .xm)
  if [ $# -gt 0 ] && ! printf '%s\n' "$@" | grep -qx "$name"; then
    continue
  fi
  render_pair "$name"
  python3 "$CMP" --ours "$OUT/$name.our.wav" --ref "$OUT/$name.xm.wav" \
      --json "$OUT/$name.json" --label "$name" \
      --csv "$OUT/results.csv" || true
done

echo
echo "==== case -> verdict (worst segment) ===="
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
    r = rows.setdefault(name, dict(db=0.0, cents=0.0, fail=0, n=0, effect=name))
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
print("%-7s %-46s %7s %7s %8s  %s" %
      ("case", "effect", "worstdB", "worstC", "verdict", "failing"))
for name in sorted(rows):
    r = rows[name]
    print("%-7s %-46s %7.2f %7.1f %8s  %d/%d" %
          (name, r['effect'][:46], r['db'], r['cents'],
           'FAIL' if r['fail'] else 'PASS', r['fail'], r['n']))
PY
