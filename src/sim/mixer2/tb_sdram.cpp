// Mixer + line cache + arbiter + the REAL player_sdram controller + an SDRAM model
// (tb_sdram_top.v). The point is the timing: the samples come out of the memory
// through real 8-word CTI 010 bursts with CAS latency, tRCD/tRP and refresh, and
// the accept/grant handshake of the controller, not through the optimistic C model
// of tb_core_cache.
//   * cold forward start: lines are filled on demand and by the prefetch, the walk
//     crosses many lines and every frame must still match the golden model;
//   * a straddle at pos = 15.5 across two preloaded lines (no SDRAM traffic);
//   * the row/open-bank check of the model must stay at 0 (the bursts are legal);
//   * no fill/audio watchdog may fire and no demand fill may time out.
//   src/sim/mixer2/run_sdram.sh
#include "Vtb_sdram_top.h"
#include "verilated.h"
#include <cstdio>
#include <cstdint>
#include <cmath>

static Vtb_sdram_top *d;
static int fails = 0;
static int seen_fill_timeout = 0;

static void check(const char *what, long got, long want) {
  printf("%s: got %ld want %ld %s\n", what, got, want, got == want ? "OK" : "FAIL");
  if (got != want) fails++;
}

// ---- sample table (the model holds the same values) ----------------------
static const int SMP_MAX = 4096;
static const int LINE_WORDS = 8;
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

// ---- the clock -----------------------------------------------------------
static void tick() {
  d->clk = 1;
  d->eval();
  d->clk = 0;
  d->eval();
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

/* the CPU side of the arbiter, as menu_soc's bridge drives it: req until grant,
   then one word per rvalid (a write acks once) */
static int cpu_access(uint32_t addr, int we, const uint32_t *wdata, uint32_t *out,
                      int *rejected) {
  *rejected = 0;
  d->cpu_req = 1; d->cpu_we = we; d->cpu_burst = 0;
  d->cpu_addr = addr; d->cpu_sel = d->cpu_sel;
  if (wdata) d->cpu_wdata = *wdata;
  int c = 0;
  while (!d->cpu_grant && !d->cpu_reject && c < 4000) { tick(); c++; }
  d->cpu_req = 0;
  if (d->cpu_reject) { *rejected = 1; return -1; }
  if (!d->cpu_grant) return -1;
  c = 0;
  while (!d->cpu_rvalid && c < 4000) { tick(); c++; }
  if (!d->cpu_rvalid) return -1;
  if (out) *out = d->cpu_rdata;
  return 0;
}

// ---- golden model (same as tb_golden.cpp / tb_core_cache.cpp) ------------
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
  d->ld_valid = 0; d->clr_stats = 0; d->init_we = 0;
  seen_fill_timeout = 0;
  tick(); tick();
  d->reset = 0;
  /* the controller's init: no burst can be accepted before ready */
  for (int i = 0; i < 400 && !d->sd_ready; i++) tick();
  check("sdram ready", d->sd_ready, 1);
  wr(4, 1);                       /* ctrl_en is 0 after reset: enable the output */
  clear_voices();
}

/* warmup: frames mixed while the first lines are still being filled (hold-last is
   the contract, so they are not compared, but both models step the same pos) */
static int run_case(const char *name, G *v, int nv, int nframes, int preload,
                    int warmup) {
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
  for (int f = -warmup; f < nframes; f++) {
    int stall = rand() & 3;
    if (frame(&ol, &orr, stall)) {
      printf("%s: no frame at f=%d\n", name, f);
      fails++;
      return 1;
    }
    int gl, gr;
    golden_frame(v, nv, &gl, &gr);
    if (f >= 0 && (ol != gl || orr != gr)) {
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
  d = new Vtb_sdram_top(&ctx);

  d->reset = 1; d->tick = 0; d->sel = 0; d->we = 0; d->addr = 0; d->wdat = 0;
  d->out_ready = 0; d->ld_we = 0; d->ld_tag_we = 0; d->ld_valid = 0;
  d->ld_voice = 0; d->ld_slot = 0; d->ld_word = 0; d->ld_wdata = 0; d->ld_tag = 0;
  d->clr_stats = 0; d->init_we = 0; d->init_addr = 0; d->init_data = 0;
  d->cpu_req = 0; d->cpu_we = 0; d->cpu_burst = 0; d->cpu_addr = 0;
  d->cpu_wdata = 0; d->cpu_sel = 0xF;
  d->clk = 0;

  for (int i = 0; i < SMP_MAX; i++) smp[i] = (uint16_t)sample_val((uint32_t)i);
  /* the model's memory: sample n at halfword address n */
  for (int i = 0; i < SMP_MAX; i++) {
    d->init_we = 1; d->init_addr = (uint16_t)i; d->init_data = smp[i];
    tick();
  }
  d->init_we = 0;
  srand(4321);

  /* ---- 1: cold forward start through real bursts across many lines ----- */
  {
    G v[1];
    v[0] = mk(0, 1 << 16, 0x4000, 0x2000, 4096, 0, 0, 0);
    int rd0 = d->rd_count;
    run_case("forward_real_sdram", v, 1, 220, 0, 2);
    check("forward_real_sdram: halfwords read from the memory",
          d->rd_count - rd0 > 0, 1);
    check("forward_real_sdram: legal bursts (row/bank)", d->row_errors, 0);
    check("forward_real_sdram: no missed line", d->miss_count < 64, 1);
  }

  /* ---- 2: straddle s0/s1 of two preloaded lines, pos = 15.5 ------------ */
  {
    G v[1];
    v[0] = mk((15u << 16) + 0x8000, 1 << 16, 0x4000, 0x2000, 32, 0, 0, 0);
    int rd0 = d->rd_count;
    run_case("straddle_real", v, 1, 8, 1, 0);
    check("straddle_real: preloaded lines, no memory traffic", d->rd_count - rd0, 0);
    check("straddle_real: no misses", d->miss_count, 0);
  }

  /* ---- 3: a loop with the lines filled by the controller --------------- */
  {
    G v[2];
    v[0] = mk(16u << 16, 1 << 16, 0x6000, 0x4000, 32, 8, 24, 1);
    v[1] = mk(20u << 16, -(1 << 16), 0x3000, 0x5000, 32, 8, 24, 1);
    int rd0 = d->rd_count;
    run_case("loop_real_sdram", v, 2, 80, 0, 8);
    check("loop_real_sdram: some halfwords came from the memory",
          d->rd_count - rd0 > 0, 1);
    check("loop_real_sdram: legal bursts (row/bank)", d->row_errors, 0);
  }

  /* ---- 4: CPU single reads/writes through the same arbiter and controller,
     with the byte select (item 3): a full word, then a byte-only write ---- */
  {
    reset_dut();
    const uint32_t waddr = 0x2000;        /* a word far from the sample table */
    uint32_t v = 0xDEADBEEF, back = 0;
    int rej = 0;
    check("cpu: full-word write", cpu_access(waddr, 1, &v, NULL, &rej), 0);
    check("cpu: full-word write not rejected", rej, 0);
    check("cpu: write reached the memory", d->wr_count > 0, 1);
    check("cpu: read back", cpu_access(waddr, 0, NULL, &back, &rej), 0);
    check("cpu: read back data", (long)back, (long)0xDEADBEEF);
    /* write byte 1 only: the other three bytes must survive */
    d->cpu_sel = 0x2;      /* byte 1 */
    v = 0x11223344;
    check("cpu: byte write", cpu_access(waddr, 1, &v, NULL, &rej), 0);
    d->cpu_sel = 0xF;
    check("cpu: read after byte write", cpu_access(waddr, 0, NULL, &back, &rej), 0);
    check("cpu: byte select kept the neighbours", (long)back, (long)0xDEAD33EF);
    check("cpu: legal bursts (row/bank)", d->row_errors, 0);
  }

  d->final();
  if (fails)
    printf("FAIL: %d checks failed\n", fails);
  else
    printf("PASS: all checks\n");
  return fails ? 1 : 0;
}
