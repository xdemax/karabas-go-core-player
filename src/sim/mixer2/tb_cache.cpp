// Line cache + SDRAM arbiter (M3a).
//   hit/miss, hold-last, the 8-word (32 B) prefetch burst at the line boundary
//   (forward and backward), the sample/loop prefetch guard, the false-hit and
//   eviction rules of the fill engine, the load-port stall, the miss counter,
//   CPU single read/write, burst-write rejection, the arbitration (audio
//   priority, no CPU starvation) and both watchdogs.
// The SDRAM is a C model: LAT clocks from the request to the first word, then one
// word per clock; CTI 010 is 8 words (32 B), a single access is one word.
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
static const int LINE_WORDS = 8;
struct MemModel {
  int state = 0;                 // 0 idle, 1 latency, 2 streaming
  int lat = 0, beat = 0, len = 0;
  uint32_t addr = 0;
  int we = 0;
  int grant = 0, valid = 0;
  uint32_t rdata = 0;
  int batches = 0;               // transactions started
  uint32_t last_start = 0;
  int last_len = 0;
  int last_we = 0;
  uint32_t last_wdata = 0;
  int last_sel = 0;
  int last_cti = 0;
  int stall_grant = 0;           // no grant: test A_ISSUE / F_REQ watchdog
  int stall_valid = 0;           // grant but no data: A_DATA / F_DATA watchdog
  uint32_t starts[128];
  int nstarts = 0;
};
static MemModel mm;

/* sample n has the value n & 0xFFFF; word w holds samples 2w and 2w+1 */
static uint32_t word_data(uint32_t w) {
  return ((w * 2) & 0xFFFF) | (((w * 2 + 1) & 0xFFFF) << 16);
}
static uint32_t line_word(uint32_t line, int w) {
  return word_data(line * (uint32_t)LINE_WORDS + (uint32_t)w);
}

static void mem_eval() {
  mm.grant = 0;
  mm.valid = 0;
  mm.rdata = 0;
  if (mm.state == 0) {
    if (d->mem_req && !mm.stall_grant) mm.grant = 1;
  } else if (mm.state == 2 && !mm.stall_valid) {
    mm.valid = 1;
    if (!mm.we) mm.rdata = word_data(mm.addr + (uint32_t)mm.beat);
  }
}

static void mem_seq() {
  if (mm.grant) {
    mm.state = 1;
    mm.lat = LAT;
    mm.beat = 0;
    mm.len = d->mem_burst ? LINE_WORDS : 1;
    mm.addr = d->mem_addr;
    mm.we = d->mem_we;
    mm.last_we = d->mem_we;
    mm.last_sel = d->mem_sel;
    mm.last_cti = d->mem_cti;
    mm.last_wdata = d->mem_wdata;
    mm.batches++;
    mm.last_start = mm.addr;
    mm.last_len = mm.len;
    if (mm.nstarts < 128) mm.starts[mm.nstarts++] = mm.addr;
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

static void mem_reset() {
  mm.state = 0;
  mm.lat = 0;
  mm.beat = 0;
  mm.len = 0;
  mm.grant = 0;
  mm.valid = 0;
}

// ---- continuous audio requester (starvation test) ------------------------
static int aud_mode = 0;         // keep the audio master asking for bursts
static int aud_phase = 0;        // 0 request, 1 wait for the words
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
    if (++aud_beats == LINE_WORDS) aud_phase = 0;
  }
}

// ---- watchdog pulse collectors ------------------------------------------
static int seen_fill_timeout = 0, seen_cpu_timeout = 0, seen_aud_timeout = 0;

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
  if (d->fill_timeout) seen_fill_timeout = 1;
  if (d->cpu_timeout) seen_cpu_timeout = 1;
  if (d->aud_timeout) seen_aud_timeout = 1;
}

static void idle(int n) {
  for (int i = 0; i < n; i++) tick();
}

// ---- per-request sample bounds (prefetch guard) --------------------------
static uint32_t g_len = 0, g_ls = 0, g_le = 0;

/* one cache read; the sample and the hit flag are valid two clocks later */
static void read_sample(int voice, uint32_t addr, int bwd, uint16_t *s, int *hit) {
  d->req = 1;
  d->voice = voice;
  d->addr = addr;
  d->bwd = bwd;
  d->smp_len = g_len;
  d->loop_s = g_ls;
  d->loop_e = g_le;
  tick();
  d->req = 0;
  tick();
  *s = d->data;
  *hit = d->valid;
}

/* load one 32-byte line through the second port; waits out an active fill */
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

/* CPU burst read, returns 0 when all words arrived */
static int cpu_burst_read(uint32_t addr, uint32_t *out, int *waited) {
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
  while (got < LINE_WORDS && c < 2000) {
    if (d->cpu_rvalid) out[got++] = d->cpu_rdata;
    tick();
    c++;
  }
  return got == LINE_WORDS ? 0 : -1;
}

/* CPU access; *rejected is set on a burst-write reject */
static int cpu_single(uint32_t addr, int we, int burst, uint32_t wdata,
                      uint32_t *out, int *rejected) {
  *rejected = 0;
  d->cpu_req = 1;
  d->cpu_we = we;
  d->cpu_burst = burst;
  d->cpu_addr = addr;
  d->cpu_wdata = wdata;
  int c = 0;
  while (!d->cpu_grant && !d->cpu_reject && c < 2000) {
    tick();
    c++;
  }
  if (d->cpu_reject) {
    *rejected = 1;
    d->cpu_req = 0;
    return -1;
  }
  if (!d->cpu_grant) {
    d->cpu_req = 0;
    return -1;
  }
  d->cpu_req = 0;
  c = 0;
  while (!d->cpu_rvalid && c < 2000) {
    tick();
    c++;
  }
  if (out) *out = d->cpu_rdata;
  return d->cpu_rvalid ? 0 : -1;
}

static void clear_timeouts() {
  seen_fill_timeout = seen_cpu_timeout = seen_aud_timeout = 0;
}

/* let any aborted/finished transaction leave the arbiter and the fill port */
static void wait_idle(int max) {
  for (int k = 0; k < max && (d->busy || d->mem_req); k++) tick();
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
  d->smp_len = 0;
  d->loop_s = 0;
  d->loop_e = 0;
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
  d->cpu_sel = 0xF;
  d->aud_ext = 0;
  d->cut_cache = 0;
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

  /* ---- 1: preloaded line hits, no misses, no prefetch past smp_len ------- */
  ld_line(0, 0, 0);              /* voice 0, line 0: samples 0..15 */
  g_len = 16;                    /* the next line is outside the sample */
  int bad = 0;
  int b0 = mm.batches;
  for (int n = 0; n < 16; n++) {
    read_sample(0, (uint32_t)n, 0, &s, &h);
    if (!h || s != (uint16_t)n) bad++;
  }
  check("hit: 16 preloaded samples", bad, 0);
  check("hit: no misses", d->miss_count, 0);
  check("len guard: no prefetch past smp_len", mm.batches - b0, 0);
  g_len = 0;

  /* ---- 2: prefetch of the next 32-byte line ----------------------------- */
  d->clr_stats = 1;
  tick();
  d->clr_stats = 0;
  ld_line(2, 0, 0);              /* voice 2, line 0 (samples 0..15) */
  idle(2);
  b0 = mm.batches;
  read_sample(2, 8, 0, &s, &h);  /* 8 samples before the boundary */
  check("prefetch: boundary read hits", h, 1);
  check("prefetch: boundary data", s, 8);
  idle(20);
  check("prefetch: one burst issued", mm.batches - b0, 1);
  check("prefetch: burst start (line 1, word 8)", (long)mm.last_start, 8);
  check("prefetch: burst len 8 words", mm.last_len, LINE_WORDS);
  check("prefetch: audio burst is cti 010", mm.last_cti, 2);
  int b1 = mm.batches;
  read_sample(2, 16, 0, &s, &h);
  check("prefetch: next line hits", h, 1);
  check("prefetch: next line data", s, 16);
  read_sample(2, 20, 0, &s, &h); /* outside the prefetch window */
  check("prefetch: no extra burst", mm.batches - b1, 0);
  check("prefetch: no misses", d->miss_count, 0);

  /* ---- 3: backward prefetch of the previous line ----------------------- */
  int b2 = mm.batches;
  ld_line(3, 1, 0);              /* voice 3, line 1 (samples 16..31) */
  idle(2);
  read_sample(3, 20, 1, &s, &h); /* ofs 4, walking backwards */
  check("backward: read hits", h, 1);
  check("backward: data", s, 20);
  idle(20);
  check("backward: one burst issued", mm.batches - b2, 1);
  check("backward: burst start (line 0, word 0)", (long)mm.last_start, 0);
  read_sample(3, 4, 1, &s, &h);
  check("backward: prefetched line hits", h, 1);
  check("backward: data", s, 4);
  check("backward: no misses", d->miss_count, 0);

  /* ---- 4: backward prefetch guard at addr < 16 ------------------------- */
  ld_line(4, 0, 0);
  idle(2);
  int b3 = mm.batches;
  read_sample(4, 3, 1, &s, &h);  /* line 0: there is no line -1 */
  check("bwd guard: read hits", h, 1);
  check("bwd guard: data", s, 3);
  idle(20);
  check("bwd guard: no wrapping burst", mm.batches - b3, 0);

  /* ---- 4b: loop bounds guard the prefetch both ways -------------------- */
  ld_line(11, 1, 0);             /* voice 11, line 1 (samples 16..31) */
  idle(2);
  int b3b = mm.batches;
  g_ls = 16;
  g_le = 32;
  read_sample(11, 24, 0, &s, &h); /* forward line 2 starts at loop_e */
  check("loop guard: forward read hits", h, 1);
  check("loop guard: forward data", s, 24);
  read_sample(11, 20, 1, &s, &h); /* backward line 0 starts before loop_s */
  check("loop guard: backward read hits", h, 1);
  check("loop guard: backward data", s, 20);
  idle(20);
  check("loop guard: no burst outside the loop", mm.batches - b3b, 0);
  g_ls = 0;
  g_le = 0;

  /* ---- 5: cold miss, demand burst, hold-last --------------------------- */
  int b4 = mm.batches;
  read_sample(1, 100, 0, &s, &h); /* line 6: samples 96..111, word 48 */
  check("miss: valid 0", h, 0);
  check("miss: hold-last starts at 0", s, 0);
  check("miss: counted", d->miss_count, 1);
  idle(20);
  check("miss: demand burst issued", mm.batches - b4, 1);
  check("miss: burst start (line 6, word 48)", (long)mm.last_start, 48);
  read_sample(1, 100, 0, &s, &h);
  check("miss: filled line hits", h, 1);
  check("miss: filled data", s, 100);

  read_sample(1, 101, 0, &s, &h);
  check("hold: preceding sample hits", h, 1);
  check("hold: preceding sample", s, 101);
  read_sample(1, 2000, 0, &s, &h);
  check("hold: miss returns the last sample", s, 101);
  check("hold: miss valid 0", h, 0);
  check("hold: two misses", d->miss_count, 2);
  idle(40);

  d->clr_stats = 1;
  tick();
  d->clr_stats = 0;
  check("miss: counter clears", d->miss_count, 0);

  /* ---- 6: fill kills valid (no false hit), miss during fill ------------ */
  ld_line(5, 0, 0);              /* line 0, tag 0, slot 0 */
  read_sample(5, 0, 0, &s, &h);
  check("fill: old line hits", h, 1);
  b0 = mm.batches;
  read_sample(5, 32, 0, &s, &h); /* line 2, tag 1, slot 0 -> evicts line 0 */
  check("fill: new line misses", h, 0);
  b1 = mm.batches;
  read_sample(5, 0, 0, &s, &h);  /* old tag of the slot being filled */
  check("fill: old tag is no false hit", h, 0);
  read_sample(5, 32, 0, &s, &h); /* the line being filled is still a miss */
  check("fill: miss while the line is filled", h, 0);
  /* the old-line miss above queued a refill; both bursts must have run */
  idle(40);
  check("fill: two bursts (line 2 then line 0)", mm.batches - b0, 2);
  check("fill: demand burst of line 2 first", (long)mm.starts[mm.nstarts - 2], 16);
  check("fill: queued line 0 next", (long)mm.starts[mm.nstarts - 1], 0);
  read_sample(5, 0, 0, &s, &h);
  check("fill: refilled old line hits", h, 1);
  check("fill: refilled old data", s, 0);

  /* ---- 7: a demand miss displaces a pending prefetch ------------------- */
  ld_line(7, 0, 0);              /* voice 7, line 0 */
  idle(2);
  b0 = mm.batches;
  read_sample(6, 100, 0, &s, &h); /* fill A: line 6, word 48, in flight */
  check("evict: demand A misses", h, 0);
  read_sample(7, 8, 0, &s, &h);  /* hit -> prefetch B of line 1 (word 8) */
  check("evict: prefetch source hits", h, 1);
  read_sample(8, 0, 0, &s, &h);  /* demand C replaces the pending prefetch */
  check("evict: demand C misses", h, 0);
  idle(40);
  check("evict: two bursts, not three", mm.batches - b0, 2);
  check("evict: A (word 48) ran", (long)mm.starts[mm.nstarts - 2], 48);
  check("evict: C (word 0) ran", (long)mm.starts[mm.nstarts - 1], 0);
  bool saw_b = false;
  for (int k = mm.nstarts - 2; k < mm.nstarts; k++)
    if (mm.starts[k] == 8) saw_b = true;
  check("evict: pending prefetch B was dropped", saw_b, 0);
  read_sample(8, 0, 0, &s, &h);
  check("evict: C filled", h, 1);

  /* ---- 8: load port stalls during a fill, the write is not lost -------- */
  b0 = mm.batches;
  read_sample(9, 300, 0, &s, &h); /* line 18, word 144: a long fill */
  check("ld stall: fill started with a miss", h, 0);
  check("ld stall: ld_ready low during fill", d->ld_ready, 0);
  ld_line(9, 0, 5);              /* waits for the fill, then loads line 10 */
  idle(2);
  read_sample(9, 160, 0, &s, &h); /* line 10, tag 5, slot 0 */
  check("ld stall: waited line hits", h, 1);
  check("ld stall: waited data", s, 160);

  /* ---- 9: CPU single read / write and burst-write reject --------------- */
  idle(40);
  uint32_t val = 0;
  int rej = 0;
  check("cpu: single read completes", cpu_single(0x120, 0, 0, 0, &val, &rej), 0);
  check("cpu: single read not rejected", rej, 0);
  check("cpu: single read data", (long)val, (long)word_data(0x120));

  int wb = mm.batches;
  check("cpu: single write completes",
        cpu_single(0x130, 1, 0, 0xDEADBEEF, &val, &rej), 0);
  check("cpu: single write not rejected", rej, 0);
  check("cpu: single write reached memory", mm.batches - wb, 1);
  check("cpu: write flag", mm.last_we, 1);
  check("cpu: write address", (long)mm.last_start, 0x130);
  check("cpu: write data", (long)mm.last_wdata, (long)0xDEADBEEFu);
  check("cpu: write burst len 1", mm.last_len, 1);
  check("cpu: write byte select", mm.last_sel, 0xF);
  check("cpu: single write cti 000", mm.last_cti, 0);

  wb = mm.batches;
  check("cpu: burst write rejected",
        cpu_single(0x140, 1, 1, 0x12345678, &val, &rej), -1);
  check("cpu: reject flag", rej, 1);
  check("cpu: rejected write starts no burst", mm.batches - wb, 0);
  idle(2);

  /* ---- 10: arbitration ------------------------------------------------- */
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
  check("arb: audio burst returns words", aud_seen >= LINE_WORDS, 1);
  check("arb: audio data", (long)aud_first, (long)word_data(0));

  int ok = 1, worst = 0;
  for (int r = 0; r < 3; r++) {
    uint32_t buf[LINE_WORDS];
    int waited = 0;
    uint32_t base = 0x200 + (uint32_t)r * LINE_WORDS;
    if (cpu_burst_read(base, buf, &waited)) ok = 0;
    if (waited > worst) worst = waited;
    for (int k = 0; k < LINE_WORDS; k++)
      if (buf[k] != word_data(base + (uint32_t)k)) ok = 0;
  }
  check("arb: cpu bursts complete with the right data", ok, 1);
  check("arb: cpu wait bounded", worst <= 54, 1);
  printf("arb: worst cpu wait %d clocks (limit %d + burst + latency)\n", worst, 32);

  aud_mode = 0;
  d->aud_ext = 0;
  d->ext_req = 0;
  idle(40);

  /* ---- 11: watchdogs --------------------------------------------------- */
  /* F_REQ: the arbiter never shows its grant to the cache */
  clear_timeouts();
  d->cut_cache = 1;
  read_sample(10, 700, 0, &s, &h);
  check("wd fill req: request misses", h, 0);
  for (int k = 0; k < 300 && !seen_fill_timeout; k++) tick();
  check("wd fill req: cache aborted the fill", seen_fill_timeout, 1);
  d->cut_cache = 0;
  mem_reset();
  wait_idle(400);
  idle(2);

  /* F_DATA: the burst is granted but no word arrives */
  clear_timeouts();
  mm.stall_valid = 1;
  read_sample(10, 700, 0, &s, &h);
  check("wd fill data: request misses", h, 0);
  for (int k = 0; k < 300 && !seen_fill_timeout; k++) tick();
  check("wd fill data: cache aborted the fill", seen_fill_timeout, 1);
  for (int k = 0; k < 300 && !seen_aud_timeout; k++) tick();
  check("wd fill data: arbiter audio timeout", seen_aud_timeout, 1);
  mm.stall_valid = 0;
  mem_reset();
  wait_idle(400);
  idle(2);

  /* A_ISSUE: a CPU transaction never gets a grant */
  clear_timeouts();
  mm.stall_grant = 1;
  d->cpu_req = 1;
  d->cpu_we = 0;
  d->cpu_burst = 0;
  d->cpu_addr = 0x400;
  for (int k = 0; k < 300 && !seen_cpu_timeout; k++) tick();
  check("wd arb issue: cpu transaction aborted", seen_cpu_timeout, 1);
  d->cpu_req = 0;
  mm.stall_grant = 0;
  mem_reset();
  wait_idle(400);
  idle(2);

  /* A_DATA: granted, but no beat arrives */
  clear_timeouts();
  mm.stall_valid = 1;
  d->cpu_req = 1;
  d->cpu_we = 0;
  d->cpu_burst = 0;
  d->cpu_addr = 0x400;
  for (int k = 0; k < 300 && !seen_cpu_timeout; k++) tick();
  check("wd arb data: cpu transaction aborted", seen_cpu_timeout, 1);
  d->cpu_req = 0;
  mm.stall_valid = 0;
  mem_reset();
  wait_idle(400);
  idle(2);

  /* recovery: a normal demand fill still works after the aborts */
  b0 = mm.batches;
  read_sample(10, 700, 0, &s, &h);
  check("wd: recovery request misses", h, 0);
  idle(30);
  check("wd: recovery burst issued", mm.batches - b0, 1);
  read_sample(10, 700, 0, &s, &h);
  check("wd: recovery line hits", h, 1);
  check("wd: recovery data", s, 700);

  d->final();
  if (fails)
    printf("FAIL: %d checks failed\n", fails);
  else
    printf("PASS: all checks\n");
  return fails ? 1 : 0;
}
