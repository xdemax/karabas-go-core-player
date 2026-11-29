// Play an XM driver trace (src/sw/host/xm_hw_trace.c) through the real
// mixer_with_cache (MMIO + TDM core + line cache + arbiter + SDRAM).
//
//   verilator --cc --exe --build -O2 -Wno-fatal \
//     ../../../modules/rtl/mem/kg_sdpram.v \
//     ../../rtl/sound/hw_mixer2/mixer_tdm_bram.v mixer_mmio.v mixer_line_cache.v \
//     mixer_sdram_arbiter.v mixer_with_cache.v tb_xm_trace.cpp \
//     -o tb_xm_trace --top-module mixer_with_cache
//   ./obj_dir/tb_xm_trace song.xmt out.wav
//
// The trace holds one entry per tracker tick: the frames of the tick and the
// 8 state words of all 32 slots, exactly as the driver committed them. The
// samples are the driver's expanded 16-bit arena (word 7 = base, word 4 = len).
#include "Vmixer_with_cache.h"
#include "verilated.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cstdint>
#include <vector>

static Vmixer_with_cache *d;
static int fails;

/* engine timing: clocks spent per output frame (the budget is 75 MHz / 48 kHz) */
static unsigned long long frame_clocks, frame_clocks_min = ~0ull, frame_clocks_max;
static unsigned long long frames_measured, frames_over_budget;
#define FRAME_BUDGET 1562u


// ---- trace ---------------------------------------------------------------
struct Tick {
  uint32_t frames;
  uint32_t seek;             /* bit v: the driver resent every word of voice v */
  uint32_t w[256];
};
static std::vector<Tick> ticks;
static std::vector<uint16_t> words;

static int16_t smp_at(uint32_t n) { return (int16_t) words[n]; }

static bool load_trace(const char *path) {
  FILE *f = fopen(path, "rb");
  if (!f) { perror(path); return false; }
  char magic[4];
  uint32_t hdr[3];
  if (fread(magic, 1, 4, f) != 4 || memcmp(magic, "XMT1", 4) ||
      fread(hdr, 4, 3, f) != 3 || hdr[0] != 1) {
    fprintf(stderr, "%s: bad header\n", path);
    return false;
  }
  uint32_t maxw = hdr[1], n = hdr[2];
  ticks.resize(n);
  for (uint32_t i = 0; i < n; i++) {
    uint32_t h2[2];
    if (fread(h2, 4, 2, f) != 2 || fread(ticks[i].w, 4, 256, f) != 256) {
      fprintf(stderr, "%s: short trace\n", path);
      return false;
    }
    ticks[i].frames = h2[0];
    ticks[i].seek = h2[1];
  }
  words.resize(maxw);
  if (maxw && fread(words.data(), 2, maxw, f) != maxw) {
    fprintf(stderr, "%s: short sample arena\n", path);
    return false;
  }
  fclose(f);
  printf("trace: %u ticks, %u sample words\n", n, maxw);
  return true;
}

// ---- SDRAM model (same as tb_core_cache.cpp) -----------------------------
static const int LINE_WORDS = 8;
static const int LAT = 4;

struct Mem {
  int state;
  int lat, beat, len;
  uint32_t addr;
  int grant, valid, we;
  uint32_t rdata;
} mm;

/* one 32-bit SDRAM word holds two 16-bit samples (little endian) */
static uint32_t word_data(uint32_t w) {
  uint32_t a = (2u * w < words.size()) ? words[2u * w] : 0u;
  uint32_t b = (2u * w + 1 < words.size()) ? words[2u * w + 1] : 0u;
  return a | (b << 16);
}

static void mem_eval() {
  mm.grant = 0;
  mm.valid = 0;
  mm.rdata = 0;
  if (mm.state == 0) {
    if (d->mem_req) mm.grant = 1;
  } else if (mm.state == 2) {
    mm.valid = 1;
    mm.rdata = mm.we ? 0 : word_data(mm.addr + (uint32_t) mm.beat);
  }
}

static int commit_lost_seen;
static unsigned rd(int a);
static void status_poll() {
  unsigned st = rd(2);
  if (st & 8u) commit_lost_seen = 1;
}

static void mem_seq() {
  if (mm.grant) {
    mm.state = 1;
    mm.lat = LAT;
    mm.beat = 0;
    mm.we = d->mem_we;
    mm.len = d->mem_burst ? LINE_WORDS : 1;
    mm.addr = d->mem_addr;
  } else if (mm.state == 1) {
    if (mm.lat == 0) mm.state = 2;
    else mm.lat--;
  } else if (mm.state == 2 && mm.valid) {
    if (mm.beat == mm.len - 1) mm.state = 0;
    else mm.beat++;
  }
}

static void mem_reset() {
  memset(&mm, 0, sizeof mm);
}

static void tick() {
  frame_clocks++;
  mem_eval();
  d->mem_grant = mm.grant;
  d->mem_valid = mm.valid;
  d->mem_rdata = mm.rdata;
  d->clk = 1; d->eval();
  d->clk = 0; d->eval();
  mem_seq();
}

// ---- MMIO ---------------------------------------------------------------
static void wr(int a, unsigned v) {
  d->sel = 1; d->we = 1; d->addr = a; d->wdat = v;
  tick();
  d->sel = 0; d->we = 0;
}

static unsigned rd(int a) {
  d->sel = 1; d->we = 0; d->addr = a;
  d->eval();
  unsigned v = d->rdat;
  d->sel = 0; d->eval();
  return v;
}

static void setw(int w, uint32_t v) {
  wr(0, (unsigned) w); wr(1, v); wr(3, 1);
  for (int i = 0; i < 16 && (rd(3) & 1); i++) tick();
}

static void wait_idle() {
  for (int i = 0; i < 8000 && d->busy; i++) tick();
}

// ---- cache load port ----------------------------------------------------
static void ld_line_real(int voice, uint32_t addr_word) {
  uint32_t slot = (addr_word >> 4) & 1u;
  uint32_t tag = addr_word >> 5;
  uint32_t line = tag * 2 + slot;
  for (int w = 0; w < LINE_WORDS; w++) {
    while (!d->ld_ready) tick();
    d->ld_we = 1;
    d->ld_voice = voice;
    d->ld_slot = (unsigned char) slot;
    d->ld_word = w;
    d->ld_wdata = word_data(line * LINE_WORDS + (uint32_t) w);
    tick();
    d->ld_we = 0;
  }
  while (!d->ld_ready) tick();
  d->ld_tag_we = 1;
  d->ld_voice = voice;
  d->ld_slot = (unsigned char) slot;
  d->ld_tag = tag;
  d->ld_valid = 1;
  tick();
  d->ld_tag_we = 0;
}

// ---- frames -------------------------------------------------------------
static int frame(int *l, int *r) {
  unsigned long long c0 = frame_clocks;
  d->tick = 1; tick(); d->tick = 0;
  for (int i = 0; i < 8000 && !d->out_valid; i++) { tick(); }
  {
    unsigned long long c = frame_clocks - c0;
    frames_measured++;
    if (c < frame_clocks_min) frame_clocks_min = c;
    if (c > frame_clocks_max) frame_clocks_max = c;
    if (c > FRAME_BUDGET) frames_over_budget++;
  }
  if (!d->out_valid) return -1;
  *l = (int) (short) d->out_l;
  *r = (int) (short) d->out_r;
  d->out_ready = 1; tick(); d->out_ready = 0;
  return 0;
}

static void dut_init() {
  d->reset = 1; d->tick = 0; d->sel = 0; d->we = 0; d->addr = 0;
  d->wdat = 0; d->out_ready = 0; d->ld_we = 0; d->ld_tag_we = 0;
  d->ld_valid = 0; d->clr_stats = 0;
  d->cpu_req = 0; d->cpu_we = 0; d->cpu_burst = 0; d->cpu_addr = 0;
  d->cpu_wdata = 0; d->cpu_sel = 0xF;
  d->mem_grant = 0; d->mem_valid = 0; d->mem_rdata = 0;
  mem_reset();
  tick(); tick();
  d->reset = 0;
  tick();
  for (int i = 0; i < 2000 && (rd(2) & 0x80); i++) tick();
  wr(4, 1);
  for (int v = 0; v < 32; v++) setw(v * 8 + 4, 0);
  wait_idle();
}

static void wav_header(FILE *f, uint32_t frames) {
  uint8_t h[44];
  memset(h, 0, sizeof h);
  uint32_t data = frames * 4;
  auto w32 = [&](int o, uint32_t v) { h[o]=v; h[o+1]=v>>8; h[o+2]=v>>16; h[o+3]=v>>24; };
  auto w16 = [&](int o, uint16_t v) { h[o]=v; h[o+1]=v>>8; };
  memcpy(h, "RIFF", 4); w32(4, 36 + data); memcpy(h + 8, "WAVE", 4);
  memcpy(h + 12, "fmt ", 4); w32(16, 16); w16(20, 1); w16(22, 2);
  w32(24, 48000); w32(28, 48000 * 4); w16(32, 4); w16(34, 16);
  memcpy(h + 36, "data", 4); w32(40, data);
  fwrite(h, 1, 44, f);
}

int main(int argc, char **argv) {
  if (argc < 3) {
    fprintf(stderr, "usage: %s song.xmt out.wav\n", argv[0]);
    return 2;
  }
  if (!load_trace(argv[1])) return 1;
  FILE *o = fopen(argv[2], "wb");
  if (!o) { perror(argv[2]); return 1; }
  uint64_t total = 0;
  for (auto &t : ticks) total += t.frames;
  wav_header(o, (uint32_t) total);

  VerilatedContext ctx;
  ctx.commandArgs(argc, argv);
  d = new Vmixer_with_cache(&ctx);
  dut_init();

  uint32_t prev[256];
  memset(prev, 0, sizeof prev);
  int active_prev[32] = {0};
  uint64_t played = 0;
  int16_t buf[2];
  uint32_t exp_pos[32] = {0};
  uint8_t exp_valid[32] = {0};
  uint64_t vdrift_sum[32] = {0}, vdrift_n[32] = {0};
  uint32_t vdrift_max[32] = {0}, vinfo[32][5] = {{0}};
  uint64_t drift_sum = 0, drift_n = 0;
  uint32_t drift_max = 0;
  int dumpv = getenv("TB_DRIFT_DUMP") ? atoi(getenv("TB_DRIFT_DUMP")) : -1, dumps = 0;

  for (size_t ti = 0; ti < ticks.size(); ti++) {
    const Tick &t = ticks[ti];
    // deactivate first, then program, then activate last (same order as the driver)
    for (int v = 0; v < 32; v++) {
      uint32_t *w = (uint32_t *) &t.w[v * 8];
      int act = (int) (w[4] & 1u);
      if (!act && active_prev[v]) { setw(v * 8 + 4, 0); active_prev[v] = 0; }
    }
    for (int v = 0; v < 32; v++) {
      uint32_t *w = (uint32_t *) &t.w[v * 8];
      int act = (int) (w[4] & 1u);
      if (!act) continue;
      if (!active_prev[v]) {
        ld_line_real(v, w[7]);
        ld_line_real(v, w[7] + 16u);
      }
      int seek = (t.seek >> v) & 1u;
      for (int k = 0; k < 8; k++) {
        if (k == 4) continue;
        if (seek || !active_prev[v] || prev[v * 8 + k] != w[k]) setw(v * 8 + k, w[k]);
      }
      if (!active_prev[v] || prev[v * 8 + 4] != w[4]) setw(v * 8 + 4, w[4]);
      active_prev[v] = 1;
    }
    memcpy(prev, t.w, sizeof prev);
    wait_idle();
    status_poll();

    for (uint32_t f = 0; f < t.frames; f++) {
      int l, r;
      if (frame(&l, &r)) {
        fprintf(stderr, "tick %zu frame %u: no output\n", ti, f);
        fails++;
        break;
      }
      buf[0] = (int16_t) l; buf[1] = (int16_t) r;
      fwrite(buf, 2, 2, o);
      played++;
    }

    /* optional: the RTL's live position against the driver's expectation
       (previous W0 + frames * step, wrapped in the loop) — TB_DRIFT=1 */
    if (getenv("TB_DRIFT")) {
      for (int v = 0; v < 32; v++) {
        const uint32_t *w = (const uint32_t *) &t.w[v * 8];
        if (!(w[4] & 1u)) { exp_pos[v] = 0; exp_valid[v] = 0; continue; }
        uint32_t step = w[1];
        uint32_t ls = w[3] & 0xFFFFu, le = w[3] >> 16;
        uint32_t len = w[4] >> 16;
        /* the driver's model: a seek reloads W0, otherwise the voice advances
           by frames * step (wrapped in the loop) */
        uint32_t expect;
        if (!exp_valid[v] || ((t.seek >> v) & 1u)) expect = w[0];
        else expect = exp_pos[v];
        expect += step * t.frames;
        if (w[4] & 4u) {
          uint32_t span = (le - ls) << 16;
          uint32_t rel = expect - (ls << 16);
          if (span) rel %= span;
          expect = (ls << 16) + rel;
        } else if (expect >= (len << 16)) {
          expect = len << 16;
        }
        exp_pos[v] = expect;
        exp_valid[v] = 1;
        wr(0, (unsigned) (v * 8));
        uint32_t live = rd(6);
        if (dumpv == v && dumps < 40) {
          fprintf(stderr, "  t%zu v%d seek%d w0 %08x exp %08x live %08x step %u frames %u\n",
                  ti, v, (int) ((t.seek >> v) & 1u), w[0], expect, live, step, t.frames);
          dumps++;
        }
        int32_t d = (int32_t) (live - expect);
        if (d < 0) d = -d;
        drift_sum += (uint64_t) d;
        drift_n++;
        if ((uint32_t) d > drift_max) drift_max = (uint32_t) d;
        vdrift_sum[v] += (uint64_t) d;
        vdrift_n[v]++;
        if ((uint32_t) d > vdrift_max[v]) vdrift_max[v] = (uint32_t) d;
        vinfo[v][0] = ls; vinfo[v][1] = le; vinfo[v][2] = len; vinfo[v][3] = step;
        vinfo[v][4] = w[2];          /* the gain word, to tell voices apart */
      }
    }
  }
  fclose(o);
  printf("played %llu frames, %d fails\n", (unsigned long long) played, fails);
  printf("misses %u, fill_timeout %d, aud_timeout %d, cpu_timeout %d, dropped %u\n",
         (unsigned) d->miss_count, (int) d->fill_timeout, (int) d->aud_timeout,
         (int) d->cpu_timeout, (unsigned) d->dropped);
  printf("commit_lost %d\n", commit_lost_seen);
  if (drift_n) {
    printf("live pos drift: samples %llu, avg %.2f frames, max %.2f frames\n",
           (unsigned long long) drift_n,
           (double) drift_sum / 65536.0 / (double) drift_n,
           (double) drift_max / 65536.0);
    for (int v = 0; v < 32; v++) {
      if (!vdrift_n[v]) continue;
      if (vdrift_max[v] < 0x8000u) continue;      /* under half a frame */
      printf("  v%-2d n%-4llu avg %8.2f max %8.2f frames | ls %u le %u len %u step %u\n",
             v, (unsigned long long) vdrift_n[v],
             (double) vdrift_sum[v] / 65536.0 / (double) vdrift_n[v],
             (double) vdrift_max[v] / 65536.0,
             vinfo[v][0], vinfo[v][1], vinfo[v][2], vinfo[v][3]);
    }
  }
  if (frames_measured) {
    printf("frame clocks: min %llu avg %llu max %llu (budget %u), over budget %llu/%llu (%.3f%%)\n",
           frame_clocks_min, frame_clocks / frames_measured, frame_clocks_max,
           FRAME_BUDGET, frames_over_budget, frames_measured,
           100.0 * (double) frames_over_budget / (double) frames_measured);
  }
  delete d;
  return fails ? 1 : 0;
}
