// Core + line cache + SDRAM arbiter (M3b-0), through the clean top mixer_with_cache.
//   * golden frame sequence through the cache: a cold forward case (samples 0 and 1
//     are zero, so the two cold-miss samples of the first frame match the golden),
//     and a two-voice loop/reverse case with both lines preloaded through the
//     cache load port (no misses);
//   * a demand miss in the middle of a sample: the frame is still produced
//     (hold-last, no hang, no X); the fill lands asynchronously and the next
//     frame after it reads the filled line (fractional pos: both s0 and s1);
//   * miss_count counts demand line fills, one per fill, not s0/s1 requests.
// The SDRAM is a small C model: LAT clocks to the first word, then one 32-bit
// word per clock; a cache burst is always 8 words (32 B).
//   src/sim/mixer2/run_core_cache.sh
#include "Vmixer_with_cache.h"
#include "verilated.h"
#include <cstdio>
#include <cstdint>
#include <cmath>

static Vmixer_with_cache *d;
static int fails = 0;
static int seen_fill_timeout = 0;

static void check(const char *what, long got, long want) {
  printf("%s: got %ld want %ld %s\n", what, got, want, got == want ? "OK" : "FAIL");
  if (got != want) fails++;
}

// ---- sample table and SDRAM model ----------------------------------------
static const int SMP_MAX = 4096;
static const int LINE_WORDS = 8;
static const int LAT = 4;
static uint16_t smp[SMP_MAX];

static int16_t sample_val(uint32_t n) {
  if (n < 2) return 0;                 /* the first frame is a cold miss */
  return (int16_t)(int)(6000.0 * sin((double)n * 0.031) +
                        2000.0 * sin((double)n * 0.37));
}

static int16_t smp_at(uint32_t n) { return (int16_t)smp[n & (SMP_MAX - 1)]; }

/* word w holds samples 2w and 2w+1 (little endian) */
static uint32_t word_data(uint32_t w) {
  return (uint32_t)smp[(w * 2) & (SMP_MAX - 1)] |
         ((uint32_t)smp[(w * 2 + 1) & (SMP_MAX - 1)] << 16);
}
static uint32_t line_word(uint32_t line, int w) {
  return word_data(line * (uint32_t)LINE_WORDS + (uint32_t)w);
}

struct MemModel {
  int state = 0;                       // 0 idle, 1 latency, 2 streaming
  int lat = 0, beat = 0, len = 0;
  uint32_t addr = 0;
  int grant = 0, valid = 0;
  uint32_t rdata = 0;
  int batches = 0;
  int dead = 0;                        // never grant: a hung memory (sticky timeout test)
} mm;

static void mem_eval() {
  mm.grant = 0;
  mm.valid = 0;
  mm.rdata = 0;
  if (mm.state == 0) {
    if (d->mem_req && !mm.dead) mm.grant = 1;
  } else if (mm.state == 2) {
    mm.valid = 1;
    mm.rdata = word_data(mm.addr + (uint32_t)mm.beat);
  }
}

static void mem_seq() {
  if (mm.grant) {
    mm.state = 1;
    mm.lat = LAT;
    mm.beat = 0;
    mm.len = LINE_WORDS;               /* the cache asks for one line only */
    mm.addr = d->mem_addr;
    mm.batches++;
  } else if (mm.state == 1) {
    if (mm.lat == 0) mm.state = 2;
    else mm.lat--;
  } else if (mm.state == 2 && mm.valid) {
    if (mm.beat == mm.len - 1) mm.state = 0;
    else mm.beat++;
  }
}

static void mem_reset() {
  mm.state = 0;
  mm.lat = 0;
  mm.beat = 0;
  mm.len = 0;
  mm.grant = 0;
  mm.valid = 0;
}

static void tick() {
  mem_eval();
  d->mem_grant = mm.grant;
  d->mem_valid = mm.valid;
  d->mem_rdata = mm.rdata;
  d->clk = 1;
  d->eval();
  d->clk = 0;
  d->eval();
  mem_seq();
  if (d->fill_timeout) seen_fill_timeout = 1;
}

// ---- MMIO helpers --------------------------------------------------------
static void wr(int a, unsigned v) {
  d->sel = 1; d->we = 1; d->addr = a; d->wdat = v;
  tick();
  d->sel = 0; d->we = 0;
}
static unsigned rd(int a) {
  d->sel = 1; d->we = 0; d->addr = a;
  d->eval();
  unsigned v = d->rdat;
  d->sel = 0;
  d->eval();
  return v;
}
/* write one state word (0=pos, 1=step, 2=gain, 3=loop, 4=len/flags, 5=ramp, 6=target) */
static void setw(int w, unsigned v) {
  wr(0, w); wr(1, v); wr(3, 1);
  for (int i = 0; i < 8 && (rd(3) & 1); i++) tick();
}

/* the voice state lives in BRAM, so reset does not clear it: deactivate all 32
   voices before a case, otherwise the voices of the previous case keep mixing */
static void clear_voices() {
  for (int v = 0; v < 32; v++) setw(v * 8 + 4, 0);
}

// ---- cache load port -----------------------------------------------------
static void ld_line(int voice, int slot, uint32_t tag) {
  uint32_t line = tag * 2 + (uint32_t)slot;
  for (int w = 0; w < LINE_WORDS; w++) {
    while (!d->ld_ready) tick();
    d->ld_we = 1;
    d->ld_voice = voice;
    d->ld_slot = slot;
    d->ld_word = w;
    d->ld_wdata = line_word(line, w);
    tick();
    d->ld_we = 0;
  }
  while (!d->ld_ready) tick();
  d->ld_tag_we = 1;
  d->ld_voice = voice;
  d->ld_slot = slot;
  d->ld_tag = tag;
  d->ld_valid = 1;
  tick();
  d->ld_tag_we = 0;
}

// ---- frames --------------------------------------------------------------
/* one tick pulse starts a frame; out_ready is held low for `stall` clocks */
static int frame(int *l, int *r, int stall) {
  d->tick = 1; tick(); d->tick = 0;
  for (int i = 0; i < 4000 && !d->out_valid; i++) tick();
  if (!d->out_valid) return -1;
  *l = (int)(short)d->out_l;
  *r = (int)(short)d->out_r;
  for (int i = 0; i < stall; i++) tick();
  d->out_ready = 1; tick(); d->out_ready = 0;
  return 0;
}

static void wait_idle() {
  for (int i = 0; i < 4000 && d->busy; i++) tick();
}

// ---- golden model (same as tb_golden.cpp) --------------------------------
struct G {
  uint32_t pos;
  int32_t step;
  uint16_t gl, gr;
  uint16_t len, ls, le;
  int loop, active;
  uint16_t tl, tr;
  int16_t dl, dr;
  uint8_t rlen;
};

static void golden_frame(G *g, int n, int *ol, int *or_) {
  int64_t acc_l = 0, acc_r = 0;
  for (int i = 0; i < n; i++) {
    if (!g[i].active) continue;
    G &v = g[i];
    int idx = (int)(v.pos >> 16);
    int frac = (int)(v.pos & 0xffff);
    int lp = v.loop && (v.le > v.ls);
    int nx = idx + 1;
    if (lp) { if (nx >= v.le) nx = v.ls; }
    else if (nx >= v.len) nx = idx;
    int s = smp_at(idx) +
            (int)(((int64_t)(smp_at(nx) - smp_at(idx)) * (frac >> 1)) >> 15);

    int gl8 = v.gl, gr8 = v.gr;
    if (v.rlen) {
      if (v.rlen == 1) { gl8 = v.tl; gr8 = v.tr; v.gl = v.tl; v.gr = v.tr; }
      else {
        int nl = (int)v.gl + v.dl, nr = (int)v.gr + v.dr;
        if (nl < 0) nl = 0; else if (nl > 0xffff) nl = 0xffff;
        if (nr < 0) nr = 0; else if (nr > 0xffff) nr = 0xffff;
        v.gl = (uint16_t)nl; v.gr = (uint16_t)nr;
        gl8 = v.gl; gr8 = v.gr;
      }
      v.rlen--;
    }
    acc_l += (int64_t)s * (int64_t)(gl8 >> 7);
    acc_r += (int64_t)s * (int64_t)(gr8 >> 7);

    int64_t p = (int64_t)v.pos + v.step;
    if (lp) {
      int64_t S = (int64_t)v.ls << 16, E = (int64_t)v.le << 16, L = E - S;
      int k = 0;
      for (; k < 7 && p >= E; k++) p -= L;
      for (; k < 7 && p < S && v.step < 0; k++) p += L;
    } else if (p >= ((int64_t)v.len << 16) || p < 0) {
      v.active = 0;
      p = (p < 0) ? 0 : ((int64_t)v.len << 16);
    }
    v.pos = (uint32_t)p;
  }
  int64_t xl = acc_l >> 8, xr = acc_r >> 8;
  *ol = xl > 32767 ? 32767 : xl < -32768 ? -32768 : (int)xl;
  *or_ = xr > 32767 ? 32767 : xr < -32768 ? -32768 : (int)xr;
}

static G mk(uint32_t pos, int32_t step, int gl_eff, int gr_eff,
            uint16_t len, uint16_t ls, uint16_t le, int loop) {
  G g;
  g.pos = pos; g.step = step;
  g.gl = (uint16_t)(gl_eff >> 1); g.gr = (uint16_t)(gr_eff >> 1);
  g.len = len; g.ls = ls; g.le = le; g.loop = loop; g.active = 1;
  g.tl = g.gl; g.tr = g.gr; g.dl = 0; g.dr = 0; g.rlen = 0;
  return g;
}

static void program(int voice, const G &g) {
  setw(voice * 8 + 0, g.pos);
  setw(voice * 8 + 1, (uint32_t)g.step);
  setw(voice * 8 + 2, (uint32_t)g.gl | ((uint32_t)g.gr << 16));
  setw(voice * 8 + 3, (uint32_t)g.ls | ((uint32_t)g.le << 16));
  setw(voice * 8 + 4, ((uint32_t)g.len << 16) |
                      (uint32_t)((g.active ? 1u : 0u) | (g.loop ? 4u : 0u)));
  setw(voice * 8 + 5, ((uint32_t)(g.rlen & 0x3f) << 26) |
                      ((uint32_t)((uint16_t)g.dr & 0x1fff) << 13) |
                      (uint32_t)((uint16_t)g.dl & 0x1fff));
  setw(voice * 8 + 6, ((uint32_t)g.tl << 16) | (uint32_t)g.tr);
}

static void reset_dut() {
  d->reset = 1; d->tick = 0; d->sel = 0; d->we = 0; d->addr = 0;
  d->wdat = 0; d->out_ready = 0; d->ld_we = 0; d->ld_tag_we = 0;
  d->ld_valid = 0; d->clr_stats = 0;
  d->mem_grant = 0; d->mem_valid = 0; d->mem_rdata = 0;
  mem_reset();
  seen_fill_timeout = 0;
  tick(); tick();
  d->reset = 0;
  tick();
  /* ctrl_en is 0 after reset: the host enables the output first */
  wr(4, 1);
  clear_voices();
}

static int run_case(const char *name, G *v, int nv, int nframes, int preload) {
  reset_dut();
  for (int i = 0; i < nv; i++) {
    program(i, v[i]);
    if (preload) {
      ld_line(i, 0, 0);           /* samples 0..15 */
      ld_line(i, 1, 0);           /* samples 16..31 */
    }
  }
  wait_idle();

  int f_fails = 0, ol, orr;
  for (int f = 0; f < nframes; f++) {
    int stall = rand() & 3;
    if (frame(&ol, &orr, stall)) {
      printf("%s: no frame at f=%d\n", name, f);
      fails++;
      return 1;
    }
    int gl, gr;
    golden_frame(v, nv, &gl, &gr);
    if (ol != gl || orr != gr) {
      printf("%s f=%d rtl=%d/%d gold=%d/%d\n", name, f, ol, orr, gl, gr);
      if (++f_fails > 5) break;
    }
  }
  printf("%s: %d frame mismatches\n", name, f_fails);
  fails += f_fails;
  check("  no fill timeout", seen_fill_timeout, 0);
  return f_fails;
}

int main(int argc, char **argv) {
  VerilatedContext ctx;
  ctx.commandArgs(argc, argv);
  d = new Vmixer_with_cache(&ctx);

  for (int i = 0; i < SMP_MAX; i++) smp[i] = (uint16_t)sample_val((uint32_t)i);
  srand(1234);

  /* ---- 1: cold forward start through SDRAM fills ------------------------ */
  {
    G v[1];
    v[0] = mk(0, 1 << 16, 0x4000, 0x2000, 32, 0, 0, 0);
    int b0 = mm.batches;
    run_case("forward_cold", v, 1, 40, 0);
    check("forward_cold: demand fill issued", mm.batches - b0 >= 1, 1);
    /* one miss per line: the two cold samples of frame 0 share line 0 */
    check("forward_cold: one demand fill", d->miss_count, 1);
  }

  /* ---- 2: two voices, loop + reverse, lines preloaded ------------------- */
  {
    G v[2];
    v[0] = mk(16u << 16, 1 << 16, 0x6000, 0x4000, 32, 8, 24, 1);
    v[1] = mk(20u << 16, -(1 << 16), 0x3000, 0x5000, 32, 8, 24, 1);
    int b0 = mm.batches;
    run_case("loop_reverse", v, 2, 50, 1);
    check("loop_reverse: preloaded, no burst", mm.batches - b0, 0);
    check("loop_reverse: no misses", d->miss_count, 0);
  }

  /* ---- 3: a mid-sample demand miss must not break the frame ------------- */
  {
    G v[1];
    /* start between two samples (frac = 0x8000): the filled frame must use both
       the sample at pos and its successor, so a lost/duplicated s0 or s1 shows */
    v[0] = mk((20u << 16) + 0x8000, 1 << 16, 0x4000, 0x2000, 32, 0, 0, 0);
    reset_dut();                    /* also deactivates the voices of cases 1-2 */
    program(0, v[0]);
    wait_idle();

    int l0 = 0, r0 = 0, l1 = 0, r1 = 0;
    if (frame(&l0, &r0, 0)) {
      printf("hold: no frame during the miss\n");
      fails++;
    } else {
      /* cold line 1: both samples miss, the cache holds the initial 0 */
      check("hold: frame produced on the miss", 1, 1);
      check("hold: held sample l", l0, 0);
      check("hold: held sample r", r0, 0);
    }
    /* contract (a): a miss yields hold-last and the fill lands asynchronously;
       the *next* frame after the fill reads the line. Wait for the fill so the
       check does not depend on the fill latency vs. the frame length. */
    check("hold: one demand fill", d->miss_count, 1);
    for (int i = 0; i < 128; i++) tick();

    if (frame(&l1, &r1, 2)) {
      printf("hold: no frame after the fill\n");
      fails++;
    } else {
      /* pos advanced to 21.5; the line holds samples 16..31, both reads hit and
         the interpolator uses s0 = 21 and s1 = 22 */
      G g2 = mk((21u << 16) + 0x8000, 1 << 16, 0x4000, 0x2000, 32, 0, 0, 0);
      int gl, gr;
      golden_frame(&g2, 1, &gl, &gr);
      check("hold: filled frame l", l1, gl);
      check("hold: filled frame r", r1, gr);
    }
    check("hold: hit frame adds no fill", d->miss_count, 1);
    check("hold: two frames accepted", (long)d->frames, 2);
    check("hold: no fill timeout", seen_fill_timeout, 0);
  }

  /* ---- 4: the s0/s1 straddle of two lines (pos = 15.5) ------------------
     s0 = 15 lives in slot 0 (tag 0), s1 = 16 in slot 1 (tag 0): the two
     requests go to two different tags/slots, the tag compare and the line RAM
     must serve both from the same pair of lines and the interpolator must use
     both samples. Both lines are preloaded, so a lost or swapped slot shows as
     a mismatch with the golden model, and the walk stays inside the two lines
     (15.5 -> 22.5), so no fill may be issued. */
  {
    G v[1];
    v[0] = mk((15u << 16) + 0x8000, 1 << 16, 0x4000, 0x2000, 32, 0, 0, 0);
    int b0 = mm.batches;
    run_case("straddle_lines", v, 1, 8, 1);
    check("straddle_lines: two preloaded lines, no burst", mm.batches - b0, 0);
    check("straddle_lines: no misses", d->miss_count, 0);
    check("straddle_lines: 8 frames accepted", (long)d->frames, 8);
  }

  /* ---- 5: a straddle with only the first line present -------------------
     The s0 read hits slot 0 and queues the prefetch of slot 1; the s1 read of
     the same frame lands before the fill returns, so the cache must hold the
     last hit sample (15) and the frame must still be produced. After the fill
     the next straddle (16.5) reads both samples of the new line. */
  {
    G v[1];
    v[0] = mk((15u << 16) + 0x8000, 1 << 16, 0x4000, 0x2000, 32, 0, 0, 0);
    reset_dut();
    program(0, v[0]);
    ld_line(0, 0, 0);               /* samples 0..15 only: s1 = 16 is a miss */
    wait_idle();

    int b0 = mm.batches;
    int l0 = 0, r0 = 0;
    if (frame(&l0, &r0, 0)) {
      printf("straddle_miss: no frame during the miss\n");
      fails++;
    } else {
      /* both samples are the held 15, so there is no slope: frame = 15 * gain */
      int hv = (int)(int16_t)smp_at(15);
      check("straddle_miss: held frame l", l0, (hv * (int)(0x4000 >> 8)) >> 8);
      check("straddle_miss: held frame r", r0, (hv * (int)(0x2000 >> 8)) >> 8);
    }
    check("straddle_miss: one fill for the second line", mm.batches - b0, 1);
    check("straddle_miss: no fill timeout", seen_fill_timeout, 0);
    for (int i = 0; i < 128; i++) tick();   /* let the fill land */

    int l1 = 0, r1 = 0;
    if (frame(&l1, &r1, 2)) {
      printf("straddle_miss: no frame after the fill\n");
      fails++;
    } else {
      G g2 = mk((16u << 16) + 0x8000, 1 << 16, 0x4000, 0x2000, 32, 0, 0, 0);
      int gl, gr;
      golden_frame(&g2, 1, &gl, &gr);
      check("straddle_miss: filled frame l", l1, gl);
      check("straddle_miss: filled frame r", r1, gr);
    }
    check("straddle_miss: two frames accepted", (long)d->frames, 2);
  }

  /* ---- 6: a one-shot voice ignores stale loop bounds in the prefetch ----
     flags[2]=0, but loop_start/loop_end still hold 8/24 of an earlier loop. Without
     zeroing loop_s/loop_e before the cache, the prefetch guard would stop at 24 and
     the line 32..47 would only come from a demand miss (a hold-last frame, a
     mismatch against the golden model). */
  {
    G v[1];
    /* 1.5 samples a frame: frac alternates 0 / 0x8000, so a missed s1 shows */
    v[0] = mk(16u << 16, 3 << 15, 0x4000, 0x2000, 64, 8, 24, 0);
    int b0 = mm.batches;
    run_case("oneshot_stale_loop", v, 1, 20, 1);
    check("oneshot_stale_loop: prefetch past the stale loop end",
          (mm.batches - b0) >= 1, 1);
    check("oneshot_stale_loop: no misses", d->miss_count, 0);
  }

  /* ---- 7: the fill and audio watchdogs are sticky until clr_stats ------- */
  {
    G v[1];
    v[0] = mk(0, 1 << 16, 0x4000, 0x2000, 64, 0, 0, 0);
    reset_dut();
    program(0, v[0]);
    wait_idle();
    mm.dead = 1;                     /* the memory stops granting anything */
    int l0 = 0, r0 = 0;
    frame(&l0, &r0, 0);              /* the frame is produced on hold-last */
    for (int i = 0; i < 1200; i++) tick();   /* > FILL_TIMEOUT (1024) */
    check("sticky: fill_timeout latched", d->fill_timeout, 1);
    check("sticky: audio watchdog not yet", d->aud_timeout, 0);
    for (int i = 0; i < 1200; i++) tick();   /* > WATCHDOG_CLOCKS (2048) */
    check("sticky: aud_timeout latched", d->aud_timeout, 1);
    check("sticky: fill_timeout still latched", d->fill_timeout, 1);
    d->clr_stats = 1; tick(); d->clr_stats = 0; tick();
    check("sticky: clr_stats clears fill_timeout", d->fill_timeout, 0);
    check("sticky: clr_stats clears aud_timeout", d->aud_timeout, 0);
    check("sticky: cleared status stays clear", d->fill_timeout + d->aud_timeout, 0);
    mm.dead = 0;
    mem_reset();
    d->reset = 1; tick(); tick(); d->reset = 0; tick();
    wr(4, 1);
    clear_voices();
  }

  d->final();
  if (fails)
    printf("FAIL: %d checks failed\n", fails);
  else
    printf("PASS: all checks\n");
  return fails ? 1 : 0;
}
