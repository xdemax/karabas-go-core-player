/*
 * it_hw_compare: render a module twice, software fastmix vs the C model of the
 * TDM hardware mixer (bit-exact with mixer_tdm_bram.v, including ping-pong),
 * and write two WAV files plus a difference report.
 *
 * The hardware side is driven exactly like it_fpga.c's it_hw_tick(): one tracker
 * tick, then `frames` mixer frames; the state words are built from the same
 * fm_voice_t that the replayer produces. The software side runs a second copy
 * of the replayer through fm_mix() with the same tick schedule.
 *
 * build: gcc -O2 -I.. -I../.. it_hw_compare.c ../it_parser.c ../it_player.c ../../fastmix.c -lm
 * use:   ./it_hw_compare file.it out_prefix [seconds]
 */
#include "it_player.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <math.h>

/* ---- flat sample memory in 16-bit words (the RTL sees 16-bit only) ------- */
#define MEM_WORDS (1u << 24)
static int16_t *mem;
static uint32_t sample_base[256];

static int16_t smp_at(uint32_t n) { return (n < MEM_WORDS) ? mem[n] : 0; }

/* ---- the C model of mixer_tdm_bram (from tb_golden.cpp) ------------------ */
typedef struct {
  uint32_t base, pos;
  int32_t step;
  uint16_t gl, gr, len, ls, le;
  int loop, active, pp;
  uint16_t tl, tr;
  int16_t dl, dr;
  uint8_t rlen;
} G;

static void golden_frame(G *g, int n, int *ol, int *or_)
{
  int64_t acc_l = 0, acc_r = 0;
  int i;
  for (i = 0; i < n; i++) {
    G *v = &g[i];
    int idx, frac, lp, pp, nx, s;
    int gl8, gr8;
    int64_t p;
    if (!v->active) continue;
    idx = (int)(v->pos >> 16);
    frac = (int)(v->pos & 0xffff);
    lp = v->loop && (v->le > v->ls);
    pp = lp && v->pp;
    nx = idx + 1;
    if (pp) { if (nx >= (int)v->le) nx = idx; }
    else if (lp) { if (nx >= (int)v->le) nx = (int)v->ls; }
    else if (nx >= (int)v->len) nx = idx;
    s = smp_at(v->base + (uint32_t)idx) +
        (int)(((int64_t)(smp_at(v->base + (uint32_t)nx) - smp_at(v->base + (uint32_t)idx)) *
               (int64_t)(frac >> 1)) >> 15);
    gl8 = v->gl; gr8 = v->gr;
    if (v->rlen) {
      if (v->rlen == 1) { gl8 = v->tl; gr8 = v->tr; v->gl = v->tl; v->gr = v->tr; }
      else {
        int nl = (int)v->gl + v->dl, nr = (int)v->gr + v->dr;
        if (nl < 0) nl = 0; else if (nl > 0xffff) nl = 0xffff;
        if (nr < 0) nr = 0; else if (nr > 0xffff) nr = 0xffff;
        v->gl = (uint16_t)nl; v->gr = (uint16_t)nr;
        gl8 = v->gl; gr8 = v->gr;
      }
      v->rlen--;
    }
    acc_l += (int64_t)s * (int64_t)(gl8 >> 7);
    acc_r += (int64_t)s * (int64_t)(gr8 >> 7);
    p = (int64_t)v->pos + v->step;
    if (pp) {
      int64_t S = (int64_t)v->ls << 16, E = (int64_t)v->le << 16;
      int k = 0;
      while (k < 7) {
        if (v->step >= 0 && p >= E) { p = 2 * E - p - 1; v->step = -v->step; k++; }
        else if (v->step < 0 && p < S) { p = 2 * S - p - 1; v->step = -v->step; k++; }
        else break;
      }
    } else if (lp) {
      int64_t S = (int64_t)v->ls << 16, E = (int64_t)v->le << 16, L = E - S;
      int k = 0;
      for (; k < 7 && p >= E; k++) p -= L;
      for (; k < 7 && p < S && v->step < 0; k++) p += L;
    } else if (p >= ((int64_t)v->len << 16) || p < 0) {
      v->active = 0;
      p = (p < 0) ? 0 : ((int64_t)v->len << 16);
    }
    v->pos = (uint32_t)p;
  }
  {
    int64_t xl = acc_l >> 8, xr = acc_r >> 8;
    *ol = xl > 32767 ? 32767 : xl < -32768 ? -32768 : (int)xl;
    *or_ = xr > 32767 ? 32767 : xr < -32768 ? -32768 : (int)xr;
  }
}

/* ---- helpers ------------------------------------------------------------- */
static int sample_index(const it_module_t *m, const it_sample_t *s)
{
  int i;
  for (i = 0; i < (int)m->smpnum; i++) if (&m->smp[i] == s) return i;
  return -1;
}

static int map_samples(it_module_t *m)
{
  uint32_t base = 16;
  int i;
  for (i = 0; i < (int)m->smpnum; i++) {
    it_sample_t *s = &m->smp[i];
    uint32_t k;
    base = (base + 15u) & ~15u;
    sample_base[i] = base;
    if (!s->pcm || !s->length) continue;
    if (s->channels != 1) return 0;
    if (s->bits == 8) {
      const int8_t *p = (const int8_t *)s->pcm;
      for (k = 0; k < s->length; k++) mem[base + k] = (int16_t)((int)p[k] << 8);
    } else {
      memcpy(&mem[base], s->pcm, (size_t)s->length * 2u);
    }
    base += s->length;
    if (base + 16u >= MEM_WORDS) return 0;
  }
  return 1;
}

/* it_hw_build() of it_fpga.c: the desired 8 state words of one voice */
static void build_words(const it_module_t *m, const it_player_t *p, int i, int frames,
                        uint16_t *gl_prev, uint16_t *gr_prev, uint32_t *w, int seek,
                        int was_active, int *active_out)
{
  const fm_voice_t *f = &p->fm[i];
  const it_voice_t *v = &p->vox[i];
  int active = (f->flags & FM_ACTIVE) && f->data;
  uint32_t len = f->length, ls = f->loop_start, le = f->loop_end;
  int loop, pp, vol, pan, ramp, rl = 0;
  int32_t tl, tr, cur_l, cur_r, dl = 0, dr = 0;
  uint32_t tl8, tr8;
  int si;

  if (len > 0xFFFFu) len = 0xFFFFu;
  if (le > len) le = len;
  loop = (f->flags & FM_LOOP) && le > ls;
  pp = loop && (f->flags & FM_PINGPONG);

  vol = f->volume; pan = f->pan;
  if (vol < 0) vol = 0; else if (vol > 256) vol = 256;
  if (pan < -128) pan = -128; else if (pan > 127) pan = 127;
  tl = ((vol * (127 - pan) * 257 + 32768) >> 16) << 8;
  tr = ((vol * (pan + 128) * 257 + 32768) >> 16) << 8;
  /* master volume 64/64 in this tool */
  tl8 = (uint32_t)(tl >> 1);
  tr8 = (uint32_t)(tr >> 1);

  cur_l = was_active ? (int32_t)gl_prev[i] : 0;
  cur_r = was_active ? (int32_t)gr_prev[i] : 0;
  ramp = f->ramp;
  if (ramp > 63) ramp = 63;
  if (frames && ramp > frames) ramp = frames;
  if (ramp < 1) ramp = 1;
  if (tl8 != (uint32_t)cur_l || tr8 != (uint32_t)cur_r) {
    dl = ((int32_t)tl8 - cur_l) / ramp;
    dr = ((int32_t)tr8 - cur_r) / ramp;
    rl = ramp;
  }

  si = v ? sample_index(m, v->smp_p) : -1;
  w[0] = seek ? (((f->pos & 0xFFFFu) << 16) | (f->frac & 0xFFFFu)) : 0;
  { int32_t st = (int32_t)f->step; if (pp && f->dir) st = -st; w[1] = (uint32_t)st; }
  w[2] = ((uint32_t)(cur_r & 0xFFFF) << 16) | (uint32_t)(cur_l & 0xFFFF);
  w[3] = (le << 16) | ls;
  w[4] = (len << 16) | (active ? 1u : 0u) | (loop ? 4u : 0u) | (pp ? 16u : 0u);
  w[5] = ((uint32_t)(rl & 0x3F) << 26) |
         ((uint32_t)(dr & 0x1FFF) << 13) | (uint32_t)(dl & 0x1FFF);
  w[6] = (tl8 << 16) | tr8;
  w[7] = (si >= 0) ? sample_base[si] : 0;

  gl_prev[i] = (uint16_t)tl8; gr_prev[i] = (uint16_t)tr8;
  if (active_out) *active_out = active ? 1 : 0;
}

/* the driver's diff-commit + the RTL state: only changed words are applied */
static void apply_words(G *g, uint32_t *sh, uint8_t *have, const uint32_t *w, int seek)
{
  if (!have[0] || (seek && w[0] != sh[0])) { g->pos = w[0]; sh[0] = w[0]; have[0] = 1; }
  if (!have[1] || w[1] != sh[1]) { g->step = (int32_t)w[1]; sh[1] = w[1]; have[1] = 1; }
  if (!have[2] || w[2] != sh[2]) {
    g->gl = (uint16_t)(w[2] & 0xFFFFu); g->gr = (uint16_t)(w[2] >> 16);
    sh[2] = w[2]; have[2] = 1;
  }
  if (!have[3] || w[3] != sh[3]) {
    g->ls = (uint16_t)(w[3] & 0xFFFFu); g->le = (uint16_t)(w[3] >> 16);
    sh[3] = w[3]; have[3] = 1;
  }
  if (!have[4] || w[4] != sh[4]) {
    g->len = (uint16_t)(w[4] >> 16);
    g->active = (w[4] & 1u) != 0;
    g->loop = (w[4] & 4u) != 0;
    g->pp = (w[4] & 16u) != 0;
    sh[4] = w[4]; have[4] = 1;
  }
  if (!have[5] || w[5] != sh[5]) {
    int16_t dl = (int16_t)(w[5] & 0x1FFFu);
    int16_t dr = (int16_t)((w[5] >> 13) & 0x1FFFu);
    dl = (int16_t)(dl << 3) >> 3; dr = (int16_t)(dr << 3) >> 3;
    g->rlen = (uint8_t)((w[5] >> 26) & 0x3Fu);
    g->dl = dl; g->dr = dr;
    sh[5] = w[5]; have[5] = 1;
  }
  if (!have[6] || w[6] != sh[6]) {
    g->tl = (uint16_t)(w[6] & 0xFFFFu); g->tr = (uint16_t)(w[6] >> 16);
    sh[6] = w[6]; have[6] = 1;
  }
  if (!have[7] || w[7] != sh[7]) { g->base = w[7]; sh[7] = w[7]; have[7] = 1; }
}

int main(int argc, char **argv)
{
  const char *path, *prefix;
  double seconds = 20.0;
  FILE *fp;
  long sz;
  uint8_t *buf;
  it_arena_t meta, pcm;
  static it_module_t m;
  it_diag_t dg;
  static it_player_t hw, sw;
  it_player_cfg_t cfg;
  uint32_t frac16 = 0, frames = 1, total = 0, want;
  int tick_open = 0;
  uint16_t gl_prev[FM_MAX_VOICES], gr_prev[FM_MAX_VOICES];
  static G ghw[FM_MAX_VOICES];
  static uint32_t sh[FM_MAX_VOICES][8];
  static uint8_t have[FM_MAX_VOICES][8];
  uint32_t ppos[FM_MAX_VOICES], pfrac[FM_MAX_VOICES];
  int16_t *sw_buf, *hw_buf;
  char fn[512];
  FILE *fw, *fh;
  double sum2s = 0, sum2h = 0, sumd = 0, sumsh = 0;
  int peak_s = 0, peak_h = 0, clip_h = 0;
  uint64_t corr_n = 0;
  double corr_xy = 0, corr_xx = 0, corr_yy = 0;

  if (argc < 3) { fprintf(stderr, "usage: %s file.it out_prefix [seconds]\n", argv[0]); return 2; }
  path = argv[1]; prefix = argv[2];
  if (argc > 3) seconds = atof(argv[3]);

  fp = fopen(path, "rb"); if (!fp) { perror(path); return 2; }
  fseek(fp, 0, SEEK_END); sz = ftell(fp); fseek(fp, 0, SEEK_SET);
  buf = (uint8_t *)malloc((size_t)sz);
  if (!buf || fread(buf, 1, (size_t)sz, fp) != (size_t)sz) return 2;
  fclose(fp);

  mem = (int16_t *)calloc(MEM_WORDS, sizeof(int16_t));
  if (!mem) { fprintf(stderr, "no memory\n"); return 2; }
  it_arena_init(&meta, malloc(16u << 20), 16u << 20);
  it_arena_init(&pcm, malloc(64u << 20), 64u << 20);
  if (it_load(buf, (size_t)sz, &meta, &pcm, IT_LOAD_NOZEROCOPY, &dg, &m)) {
    fprintf(stderr, "load: %s\n", it_err_str(dg.err)); return 1;
  }
  if (!map_samples(&m)) { fprintf(stderr, "sample map failed\n"); return 1; }

  it_player_cfg_default(&cfg);
  cfg.mixrate = 48000;
  cfg.flags = 0;
  cfg.out_gain = 112;
  it_player_init(&hw, &m, &cfg);
  it_player_init(&sw, &m, &cfg);
  fm_set_max_mixed(32);

  want = (uint32_t)(seconds * 48000.0);
  sw_buf = (int16_t *)malloc((size_t)want * 2 * sizeof(int16_t) + 4096);
  hw_buf = (int16_t *)malloc((size_t)want * 2 * sizeof(int16_t) + 4096);
  if (!sw_buf || !hw_buf) return 2;
  memset(gl_prev, 0, sizeof gl_prev); memset(gr_prev, 0, sizeof gr_prev);
  memset(ghw, 0, sizeof ghw); memset(sh, 0, sizeof sh); memset(have, 0, sizeof have);

  while (total + 1024 < want && !hw.finished) {
    int i;
    if (tick_open) {
      for (i = 0; i < hw.nv_hi; i++) if (hw.fm[i].flags & FM_ACTIVE) fm_voice_advance(&hw.fm[i], (int)frames);
    }
    for (i = 0; i < FM_MAX_VOICES; i++) { ppos[i] = hw.fm[i].pos; pfrac[i] = hw.fm[i].frac; }
    it_player_tick(&hw);
    it_player_tick(&sw);
#ifdef DEBUG_COMPARE
    {
      static int reported = 0;
      if (!reported) {
        for (int vi = 0; vi < 32; vi++) {
          const fm_voice_t *a = &hw.fm[vi], *b = &sw.fm[vi];
          if (a->flags != b->flags || a->volume != b->volume || a->pan != b->pan ||
              a->step != b->step || a->length != b->length ||
              a->loop_start != b->loop_start || a->loop_end != b->loop_end) {
            fprintf(stderr, "state differs tick=%u voice=%d: hw flags=%x vol=%d pan=%d step=%u len=%u loop=%u..%u | sw flags=%x vol=%d pan=%d step=%u len=%u loop=%u..%u\n",
                    total, vi, a->flags, a->volume, a->pan, a->step, a->length, a->loop_start, a->loop_end,
                    b->flags, b->volume, b->pan, b->step, b->length, b->loop_start, b->loop_end);
            reported = 1; break;
          }
        }
      }
    }
#endif

    frac16 += hw.tick_len_q16;
    frames = frac16 >> 16; frac16 &= 0xFFFFu;
    if (frames < 1) frames = 1;

    for (i = 0; i < 32; i++) {
      uint32_t w[8];
      int active = (hw.fm[i].flags & FM_ACTIVE) && hw.fm[i].data;
      static uint16_t gen_prev[64];
      int seek = (hw.fm[i].pos != ppos[i]) || (hw.fm[i].frac != pfrac[i]) ||
                 (active && !ghw[i].active);
      if (hw.vox[i].gen != gen_prev[i]) { gen_prev[i] = hw.vox[i].gen; seek = 1; }
      if (seek) memset(have[i], 0, 8);   /* a seek re-commits all words (step sign too) */
#ifdef DEBUG_COMPARE
      if (total == 0 && (hw.fm[i].flags & FM_ACTIVE)) {
        int si = hw.vox[i].smp_p ? sample_index(&m, hw.vox[i].smp_p) : -1;
        fprintf(stderr, "voice %d: active smp=%d base=%u data=%p len=%u loop=%u..%u pp=%d\n",
                i, si, si >= 0 ? sample_base[si] : 0, hw.fm[i].data,
                hw.fm[i].length, hw.fm[i].loop_start, hw.fm[i].loop_end,
                (hw.fm[i].flags & FM_PINGPONG) != 0);
      }
#endif
      build_words(&m, &hw, i, (int)frames, gl_prev, gr_prev, w, seek, ghw[i].active, NULL);
      apply_words(&ghw[i], sh[i], have[i], w, seek);
      if (i < hw.nv_hi) { hw.fm[i].ramp = 0; hw.fm[i].cur_l = (int32_t)gl_prev[i] << 1; hw.fm[i].cur_r = (int32_t)gr_prev[i] << 1; }
    }
#ifdef DEBUG_COMPARE
    { static int solo_done = 0;
    if (!solo_done && total > 7000) { solo_done = 1;
      for (int vi = 0; vi < 12; vi++) {
        G gg[32]; fm_voice_t fv[64];
        int hl, hr;
        int16_t so[2];
        memcpy(gg, ghw, sizeof gg);
        for (int k = 0; k < 32; k++) if (k != vi) gg[k].active = 0;
        golden_frame(gg, 32, &hl, &hr);
        memcpy(fv, sw.fm, sizeof fv);
        for (int k = 0; k < 64; k++) if (k != vi) fv[k].volume = 0;
        fm_mix(so, 1, fv, sw.nv_hi);
        if (ghw[vi].active || sw.fm[vi].flags & FM_ACTIVE)
          fprintf(stderr, "tick0 voice %d: hw %d,%d sw %d,%d\n", vi, hl, hr, so[0], so[1]);
      }
    } }
#endif
    for (i = 0; i < (int)frames; i++) {
      int l, r;
      golden_frame(ghw, 32, &l, &r);
      hw_buf[(size_t)(total + i) * 2 + 0] = (int16_t)l;
      hw_buf[(size_t)(total + i) * 2 + 1] = (int16_t)r;
      if (l > 32767 || l < -32768) clip_h++;
    }
    {
      int n = (int)frames;
      int16_t tmp[2048];
      /* match the HW ramp length (6-bit ramp_len) for an algorithm comparison */
      for (int vi = 0; vi < sw.nv_hi; vi++) if (sw.fm[vi].ramp > 63) sw.fm[vi].ramp = 63;
      /* SW on the same expanded 16-bit data as the RTL */
      for (int vi = 0; vi < sw.nv_hi; vi++) {
        const it_voice_t *vv = &sw.vox[vi];
        int si = vv ? sample_index(&m, vv->smp_p) : -1;
        if (si >= 0 && (sw.fm[vi].flags & FM_8BIT)) {
          sw.fm[vi].data = &mem[sample_base[si]];
          sw.fm[vi].flags &= (uint8_t)~FM_8BIT;
        }
      }
      int off = 0;
#ifdef NORAMP
      for (int vi = 0; vi < sw.nv_hi; vi++) sw.fm[vi].ramp = 0;
#endif
      while (n > 0) {
        int k = n > 1024 ? 1024 : n;
        fm_mix(tmp, k, sw.fm, sw.nv_hi);
        memcpy(&sw_buf[(size_t)(total + off) * 2], tmp, (size_t)k * 2 * sizeof(int16_t));
        off += k; n -= k;
      }
    }
    total += frames;
    tick_open = 1;
  }

  /* metrics */
  for (uint32_t i = 0; i < total; i++) {
    double sl = sw_buf[(size_t)i * 2], sr = sw_buf[(size_t)i * 2 + 1];
    double hl = hw_buf[(size_t)i * 2], hr = hw_buf[(size_t)i * 2 + 1];
    double d = (hl - sl) + (hr - sr);
    sum2s += sl * sl + sr * sr;
    sum2h += hl * hl + hr * hr;
    sumd += d * d;
    sumsh += (hl + hr) * (hl + hr);
    if (fabs(sl) > peak_s) peak_s = (int)fabs(sl);
    if (fabs(hl) > peak_h) peak_h = (int)fabs(hl);
    corr_xy += sl * hl + sr * hr;
    corr_xx += sl * sl + sr * sr;
    corr_yy += hl * hl + hr * hr;
    corr_n++;
  }

  snprintf(fn, sizeof fn, "%s_sw.wav", prefix);
  fw = fopen(fn, "wb");
  snprintf(fn, sizeof fn, "%s_hw.wav", prefix);
  fh = fopen(fn, "wb");
  if (!fw || !fh) { perror("wav"); return 2; }
  {
    uint32_t data = total * 4u, riff = 36u + data, rate = 48000, bytes = rate * 4u;
    uint32_t sixteen = 16;
    uint16_t fmt = 1, ch = 2, align = 4, bits = 16;
    uint8_t hdr[44];
    memcpy(hdr, "RIFF", 4); memcpy(hdr + 4, &riff, 4); memcpy(hdr + 8, "WAVEfmt ", 8);
    memcpy(hdr + 16, &sixteen, 4); memcpy(hdr + 20, &fmt, 2); memcpy(hdr + 22, &ch, 2);
    memcpy(hdr + 24, &rate, 4); memcpy(hdr + 28, &bytes, 4); memcpy(hdr + 32, &align, 2);
    memcpy(hdr + 34, &bits, 2); memcpy(hdr + 36, "data", 4); memcpy(hdr + 40, &data, 4);
    fwrite(hdr, 1, 44, fw); fwrite(hdr, 1, 44, fh);
  }
  fwrite(sw_buf, 2, (size_t)total * 2, fw);
  fwrite(hw_buf, 2, (size_t)total * 2, fh);
  fclose(fw); fclose(fh);

  printf("frames=%u (%.2f s)\n", total, total / 48000.0);
  printf("rms_sw=%.1f rms_hw=%.1f peak_sw=%d peak_hw=%d clip_hw=%d\n",
         sqrt(sum2s / (2.0 * total)), sqrt(sum2h / (2.0 * total)), peak_s, peak_h, clip_h);
  printf("diff_rms=%.1f corr=%.5f\n", sqrt(sumd / (2.0 * total)),
         corr_xy / sqrt((corr_xx > 0 ? corr_xx : 1) * (corr_yy > 0 ? corr_yy : 1)));
  {
    int best_lag = 0; double best = -2.0;
    uint32_t n = total < 240000 ? total : 240000;   /* first 5 s */
    for (int lag = -2048; lag <= 2048; lag++) {
      double xy = 0, xx = 0, yy = 0;
      for (uint32_t i = 64; i + 64 < n; i++) {
        int j = (int)i + lag;
        if (j < 0 || j >= (int)n) continue;
        double a = sw_buf[(size_t)i * 2] + sw_buf[(size_t)i * 2 + 1];
        double b = hw_buf[(size_t)j * 2] + hw_buf[(size_t)j * 2 + 1];
        xy += a * b; xx += a * a; yy += b * b;
      }
      {
        double c = xy / sqrt((xx > 0 ? xx : 1) * (yy > 0 ? yy : 1));
        if (c > best) { best = c; best_lag = lag; }
      }
    }
    printf("best_lag=%d corr_lag=%.5f\n", best_lag, best);
  }
  printf("wrote %s_sw.wav %s_hw.wav\n", prefix, prefix);
  return 0;
}
