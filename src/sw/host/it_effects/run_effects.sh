#!/bin/sh
# Render every IT case with our replayer and with libopenmpt 0.8.10 through the
# C API (host/ref_render), then compare segment by segment.
#
#   sh src/sw/host/it_effects/run_effects.sh [case ...]
#
set -e
cd "$(dirname "$0")/../.."          # src/sw
HOST=host/it_effects
OUT=$HOST/out
GEN=$HOST/gen_it.py
CMP=host/xm_effects/compare.py      # the same segment metrics as the XM harness
SECS=${IT_SECS:-8}
mkdir -p "$OUT"

cc -O2 -DHOST -I. -Ifatfs -o host/render_it host/render_it_full.c \
   it_fpga.c it/it_parser.c it/it_player.c fastmix.c analysis.c player_info.c resample.c

if [ $# -gt 0 ]; then
  for c in "$@"; do python3 "$GEN" --outdir "$OUT" --case "$c" >/dev/null; done
else
  rm -f "$OUT"/*.it "$OUT"/*.json
  python3 "$GEN" --outdir "$OUT" --all >/dev/null
fi

REF=host/ref_render
[ -x "$REF" ] || cc -O2 -o "$REF" host/ref_render.c -lopenmpt >/dev/null 2>&1
echo "reference: $("$REF" --version 2>/dev/null)"

: > "$OUT/results.csv"
for mod in "$OUT"/*.it; do
  name=$(basename "$mod" .it)
  if [ $# -gt 0 ] && ! printf '%s\n' "$@" | grep -qx "$name"; then continue; fi
  ./host/render_it "$mod" "$OUT/$name.our.wav" "$SECS" >/dev/null 2>&1 || true
  REF_REPEAT=0 ./$REF "$mod" "$OUT/$name.ref.wav" "$SECS" >/dev/null 2>&1 || true
  python3 "$CMP" --ours "$OUT/$name.our.wav" --ref "$OUT/$name.ref.wav" \
      --json "$OUT/$name.json" --label "$name" --csv "$OUT/results.csv" || true
done

echo
echo "==== case -> verdict (worst segment) ===="
python3 - "$OUT/results.csv" "$OUT" <<'PY'
import json, os, sys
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
        try: r['effect'] = json.load(open(jp)).get('effect', name)
        except Exception: pass
print("%-14s %-52s %8s %8s %8s  %s" %
      ("case", "effect", "worstdB", "worstC", "verdict", "failing"))
for name in sorted(rows):
    r = rows[name]
    print("%-14s %-52s %8.2f %8.1f %8s  %d/%d" %
          (name, r['effect'][:52], r['db'], r['cents'],
           'FAIL' if r['fail'] else 'PASS', r['fail'], r['n']))
PY
