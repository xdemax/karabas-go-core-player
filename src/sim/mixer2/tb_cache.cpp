// Line cache + SDRAM arbiter (M3a).
//   hit/miss, hold-last, the prefetch burst at the line boundary (forward and
//   backward), the miss counter, and the arbitration: audio priority, the CPU is
//   not starved, both bursts return the right words.
// The SDRAM is a C model: LAT clocks from the request to the first word, then one
// word per clock, 16 words per burst (one word for a CPU single write).
//   src/sim/mixer2/run_cache.sh
#include "Vtb_cache_top.h"
#include "verilated.h"
#include <cstdio>
#include <cstdint>

static Vtb_cache_top *d;
static int fails = 0;

static void check(const char *what, long got, long want) {
  printf("%s: got %ld want %ld %s\n", what, got, want, got == want ? "OK" : "FAIL");
  if (got != want) fails++;
}

// ---- SDRAM model ---------------------------------------------------------
static const int LAT = 6;
struct MemModel {
  int state = 0;                 // 0 idle, 1 latency, 2 streaming
  int lat = 0, beat = 0, len = 0;
  uint32_t addr = 0;
  int grant = 0, valid = 0;
  uint32_t rdata = 0;
  int bursts = 0;                // transactions started
  uint32_t last_start = 0;
  int last_len = 0;
  int last_we = 0;
};
static MemModel mm;

/* sample n has the value n & 0xFFFF; word w holds samples 2w and 2w+1 */
static uint32_t word_data(uint32_t w) {
  return ((w * 2) & 0xFFFF) | (((w * 2 + 1) & 0xFFFF) << 16);
}
static uint32_t line_data(uint32_t tag, int slot, int w) {
  uint32_t line = (tag << 1) | (uint32_t)slot;
  return word_data(line * 16 + w);
}

static void mem_eval() {
  mm.grant = 0;
  mm.valid = 0;
  mm.rdata = 0;
  if (mm.state == 0) {
    if (d->mem_req) mm.grant = 1;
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
    mm.len = d->mem_burst ? 16 : 1;
    mm.addr = d->mem_addr;
    mm.last_we = d->mem_we;
    mm.bursts++;
    mm.last_start = mm.addr;
    mm.last_len = mm.len;
  } else if (mm.state == 1) {
    if (mm.lat == 0)
      mm.state = 2;
    else
      mm.lat--;
  } else if (mm.state == 2 && mm.valid) {
    if (mm.beat == mm.len - 1)
      mm.state = 0;
    else
      mm.beat++;
  }
}

// ---- continuous audio requester (starvation test) ------------------------
static int aud_mode = 0;         // keep the audio master asking for bursts
static int aud_phase = 0;        // 0 request, 1 wait for the 16 words
static int aud_beats = 0;
static int aud_seen = 0;
static uint32_t aud_first = 0;

static void aud_pre() {
  if (!aud_mode) return;
  if (aud_phase == 0) {
    d->ext_req = 1;
    if (d->aud_grant) {
      d->ext_req = 0;
      aud_phase = 1;
      aud_beats = 0;
    }
  } else if (d->aud_rvalid) {
    if (aud_seen == 0) aud_first = d->aud_rdata;
    aud_seen++;
    if (++aud_beats == 16) aud_phase = 0;
  }
}

static void tick() {
  aud_pre();
  mem_eval();
  d->mem_grant = mm.grant;
  d->mem_valid = mm.valid;
  d->mem_rdata = mm.rdata;
  d->clk = 1;
  d->eval();
  d->clk = 0;
  d->eval();
  mem_seq();
}

static void idle(int n) {
  for (int i = 0; i < n; i++) tick();
}

/* one cache read; the sample and the hit flag are valid right after the tick */
static void read_sample(int voice, uint32_t addr, int bwd, uint16_t *s, int *hit) {
  d->req = 1;
  d->voice = voice;
  d->addr = addr;
  d->bwd = bwd;
  tick();
  d->req = 0;
  *s = d->data;
  *hit = d->valid;
}

/* load one cache line through the second port (no SDRAM traffic) */
static void ld_line(int voice, int slot, uint32_t tag) {
  for (int w = 0; w < 16; w++) {
    d->ld_we = 1;
    d->ld_voice = voice;
    d->ld_slot = slot;
    d->ld_word = w;
    d->ld_wdata = line_data(tag, slot, w);
    tick();
  }
  d->ld_we = 0;
  d->ld_tag_we = 1;
  d->ld_voice = voice;
  d->ld_slot = slot;
  d->ld_tag = tag;
  d->ld_valid = 1;
  tick();
  d->ld_tag_we = 0;
}

/* CPU burst read, returns 0 when all words arrived */
static int cpu_txn(uint32_t addr, uint32_t *out, int *waited) {
  d->cpu_req = 1;
  d->cpu_we = 0;
  d->cpu_burst = 1;
  d->cpu_addr = addr;
  int c = 0;
  while (!d->cpu_grant && c < 2000) {
    tick();
    c++;
  }
  if (!d->cpu_grant) {
    d->cpu_req = 0;
    return -1;
  }
  if (waited) *waited = c;
  d->cpu_req = 0;
  int got = 0;
  c = 0;
  while (got < 16 && c < 2000) {
    if (d->cpu_rvalid) out[got++] = d->cpu_rdata;
    tick();
    c++;
  }
  return got == 16 ? 0 : -1;
}

int main(int argc, char **argv) {
  VerilatedContext ctx;
  ctx.commandArgs(argc, argv);
  d = new Vtb_cache_top(&ctx);

  d->reset = 1;
  d->clk = 0;
  d->req = 0;
  d->voice = 0;
  d->addr = 0;
  d->bwd = 0;
  d->ld_we = 0;
  d->ld_voice = 0;
  d->ld_slot = 0;
  d->ld_word = 0;
  d->ld_wdata = 0;
  d->ld_tag_we = 0;
  d->ld_tag = 0;
  d->ld_valid = 0;
  d->clr_stats = 0;
  d->cpu_req = 0;
  d->cpu_we = 0;
  d->cpu_burst = 0;
  d->cpu_addr = 0;
  d->cpu_wdata = 0;
  d->aud_ext = 0;
  d->ext_req = 0;
  d->ext_addr = 0;
  d->mem_grant = 0;
  d->mem_valid = 0;
  d->mem_rdata = 0;
  tick();
  tick();
  d->reset = 0;
  tick();

  uint16_t s;
  int h;

  /* ---- 1: preloaded line hits, no misses ------------------------------- */
  ld_line(0, 0, 0);
  int bad = 0;
  for (int n = 0; n < 32; n++) {
    read_sample(0, n, 0, &s, &h);
    if (!h || s != (uint16_t)n) bad++;
  }
  check("hit: 32 preloaded samples", bad, 0);
  check("hit: no misses", d->miss_count, 0);
  idle(40);                      /* the reads near the line end prefetched line 1 */

  /* ---- 2: prefetch of the next line ------------------------------------ */
  d->clr_stats = 1;
  tick();
  d->clr_stats = 0;
  ld_line(2, 0, 0);              /* voice 2, line 0 (samples 0..31) */
  idle(4);
  int b0 = mm.bursts;
  read_sample(2, 20, 0, &s, &h); /* 12 samples before the boundary */
  check("prefetch: boundary read hits", h, 1);
  check("prefetch: boundary data", s, 20);
  idle(10);
  check("prefetch: one burst issued", mm.bursts - b0, 1);
  check("prefetch: burst start (line 1)", (long)mm.last_start, 16);
  check("prefetch: burst len", mm.last_len, 16);
  idle(40);
  int b1 = mm.bursts;
  read_sample(2, 32, 0, &s, &h);
  check("prefetch: next line hits", h, 1);
  check("prefetch: next line data", s, 32);
  check("prefetch: no extra burst", mm.bursts - b1, 0);
  check("prefetch: no misses", d->miss_count, 0);

  /* ---- 3: backward prefetch of the previous line ----------------------- */
  int b2 = mm.bursts;
  ld_line(3, 1, 0);              /* voice 3, line 1 (samples 32..63) */
  idle(4);
  read_sample(3, 40, 1, &s, &h); /* ofs 8, walking backwards */
  check("backward: read hits", h, 1);
  check("backward: data", s, 40);
  idle(10);
  check("backward: one burst issued", mm.bursts - b2, 1);
  check("backward: burst start (line 0)", (long)mm.last_start, 0);
  idle(40);
  read_sample(3, 20, 1, &s, &h);
  check("backward: prefetched line hits", h, 1);
  check("backward: data", s, 20);
  check("backward: no misses", d->miss_count, 0);

  /* ---- 4: cold miss, demand burst, hold-last --------------------------- */
  int b3 = mm.bursts;
  read_sample(1, 100, 0, &s, &h);
  check("miss: valid 0", h, 0);
  check("miss: hold-last starts at 0", s, 0);
  check("miss: counted", d->miss_count, 1);
  idle(10);
  check("miss: demand burst issued", mm.bursts - b3, 1);
  check("miss: burst start (line 3)", (long)mm.last_start, 48);
  idle(40);
  read_sample(1, 100, 0, &s, &h);
  check("miss: filled line hits", h, 1);
  check("miss: filled data", s, 100);
  check("miss: count stays 1", d->miss_count, 1);

  read_sample(1, 101, 0, &s, &h);
  check("hold: preceding sample hits", h, 1);
  check("hold: preceding sample", s, 101);
  read_sample(1, 2000, 0, &s, &h);
  check("hold: miss returns the last sample", s, 101);
  check("hold: miss valid 0", h, 0);
  check("hold: two misses", d->miss_count, 2);
  idle(60);                      /* let the line-62 fill finish */

  d->clr_stats = 1;
  tick();
  d->clr_stats = 0;
  check("miss: counter clears", d->miss_count, 0);

  /* ---- 5: arbitration -------------------------------------------------- */
  d->aud_ext = 1;
  d->ext_addr = 0;
  d->ext_req = 1;
  d->cpu_req = 1;
  d->cpu_we = 0;
  d->cpu_burst = 1;
  d->cpu_addr = 0x100;
  tick();
  check("arb: audio wins when both wait", d->aud_grant, 1);
  check("arb: cpu waits", d->cpu_grant, 0);

  d->cpu_req = 0;
  aud_mode = 1;                  /* the audio master keeps asking from now on */
  idle(40);
  check("arb: audio burst returns words", aud_seen >= 16, 1);
  check("arb: audio data", (long)aud_first, (long)word_data(0));

  int ok = 1, worst = 0;
  for (int r = 0; r < 3; r++) {
    uint32_t buf[16];
    int waited = 0;
    uint32_t base = 0x200 + (uint32_t)r * 16;
    if (cpu_txn(base, buf, &waited)) ok = 0;
    if (waited > worst) worst = waited;
    for (int k = 0; k < 16; k++)
      if (buf[k] != word_data(base + (uint32_t)k)) ok = 0;
  }
  check("arb: cpu bursts complete with the right data", ok, 1);
  check("arb: cpu wait bounded", worst <= 54, 1);
  printf("arb: worst cpu wait %d clocks (limit %d + burst + latency)\n", worst, 32);

  d->final();
  if (fails)
    printf("FAIL: %d checks failed\n", fails);
  else
    printf("PASS: all checks\n");
  return fails ? 1 : 0;
}
