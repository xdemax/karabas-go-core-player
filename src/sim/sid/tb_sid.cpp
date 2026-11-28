// Unit test of the MiSTer 8580 SID RTL (src/rtl/sound/sid_mister8580).
//
// The chip is clocked at 75 MHz with the 1 MHz enable, exactly like menu_soc:
// one "SID cycle" is 75 clocks with ce_1m on the first one.  Everything is
// measured on the exposed pins (audio_l / data_out), the way the SoC sees it:
//
//   * voice 1 saw, freq 0x1000     -> period in SID cycles vs 2^24 / freq
//   * ADSR through the ENV3 read    -> table 8580 times, sustain level
//   * pulse duty at several PW      -> 1 - pw/4096
//   * filter LP/BP/HP at low/mid/high cutoff, resonance -> dB against the
//     unfiltered voice
//   * ring/sync and combined waveforms -> the output must move, not stick
//   * OSC3/ENV3 readback             -> the real phase bits / envelope, not junk
//
//   src/sim/sid/run_sid.sh
#include "Vsid_top.h"
#include "verilated.h"
#include <cstdio>
#include <cstdint>
#include <cmath>
#include <cstring>

static Vsid_top *d;
static long long ce_cnt = 0;
static int fails = 0;

static void tick() {
  d->clk = 1; d->eval();
  d->clk = 0; d->eval();
}

/* one SID cycle: 1 MHz enable + the 74 clocks that let the 9-state filter
 * pipeline finish before the next enable */
static void run_ce(int n) {
  while (n-- > 0) {
    d->ce_1m = 1; tick();
    d->ce_1m = 0;
    for (int k = 1; k < 75; k++) tick();
    ce_cnt++;
  }
}

static void wr(int a, int v) {
  d->cs = 3; d->we = 1; d->addr = a & 31; d->data_in = v & 0xff;
  tick();
  d->we = 0; tick();
  d->cs = 0;
}

static int rd(int a) {
  d->cs = 3; d->we = 0; d->addr = a & 31;
  tick();
  int v = d->data_out;
  d->cs = 0; tick();
  return v;
}

/* audio_l is 18-bit signed */
static int audio(void) {
  return ((int) d->audio_l << 14) >> 14;
}

static void reset_all() {
  d->reset = 1; d->cs = 0; d->we = 0; d->addr = 0; d->data_in = 0;
  d->ce_1m = 0;
  d->pot_x_l = d->pot_y_l = 0xff;
  d->pot_x_r = d->pot_y_r = 0xff;
  d->ext_in_l = d->ext_in_r = 0;
  d->fc_offset_l = d->fc_offset_r = 0;
  d->filter_en = 0; d->mode = 0; d->cfg = 0;
  d->ld_clk = 0; d->ld_addr = 0; d->ld_data = 0; d->ld_wr = 0;
  for (int i = 0; i < 8; i++) tick();
  d->reset = 0; tick();
  ce_cnt = 0;
}

static void check(const char *what, int ok) {
  printf("  %-46s %s\n", what, ok ? "OK" : "FAIL");
  if (!ok) fails++;
}

/* ------------------------------------------------------------------ helpers */

struct stats_t { int mn, mx; double mean; int transitions; unsigned hash; };

static stats_t stats(int n) {
  stats_t s; s.mn = 1 << 30; s.mx = -(1 << 30); s.mean = 0; s.transitions = 0;
  s.hash = 2166136261u;
  int prev = audio();
  for (int i = 0; i < n; i++) {
    run_ce(1);
    int a = audio();
    if (a < s.mn) s.mn = a;
    if (a > s.mx) s.mx = a;
    s.mean += a;
    if (a != prev) s.transitions++;
    s.hash = (s.hash ^ (unsigned) (a + 0x40000)) * 16777619u;
    prev = a;
  }
  s.mean /= n;
  return s;
}

/* rising zero crossings: average period in SID cycles (1 us each) */
static double period_cycles(int periods) {
  int prev = audio();
  int64_t last = -1;
  double sum = 0;
  int got = 0;
  int guard = 0;
  while (got < periods && guard++ < 20000000) {
    run_ce(1);
    int a = audio();
    if (prev <= 0 && a > 0) {
      if (last >= 0) { sum += (double) (ce_cnt - last); got++; }
      last = ce_cnt;
    }
    prev = a;
  }
  return got ? sum / got : 0;
}

/* time in SID cycles until the ENV3 readback changes condition */
static long idle_cycles;

/* voice 1 as a plain source: saw/pulse at freq, fast attack, full sustain */
static void voice1(int control, int freq, int ad, int sr) {
  wr(0x00, freq & 0xff); wr(0x01, freq >> 8);
  wr(0x05, ad); wr(0x06, sr);
  wr(0x02, 0); wr(0x03, 0);
  wr(0x04, control);
}

static void voice1_pw(int control, int freq, int pw, int ad, int sr) {
  voice1(control, freq, ad, sr);
  wr(0x02, pw & 0xff); wr(0x03, (pw >> 8) & 0x0f);
}

static void vol_filter(int routing, int mode_vol) {
  wr(0x17, routing);
  wr(0x18, mode_vol);
}

/* Fc is 11 bits over 0x15 (low 3) and 0x16 (high 8) */
static void cutoff(int fc) {
  wr(0x15, fc & 7);
  wr(0x16, (fc >> 3) & 0xff);
}

/* --------------------------------------------------------------- 1. frequency */

static void test_frequency() {
  printf("\n[1] voice 1 saw, freq=0x1000, 1 MHz SID clock\n");
  reset_all();
  voice1(0x21, 0x1000, 0x00, 0xf0);      /* gate + saw, fastest attack, sustain 15 */
  vol_filter(0x00, 0x0f);                 /* filter off, volume 15 */
  run_ce(20000);

  double p = period_cycles(64);
  double f = p > 0 ? 1e6 / p : 0;
  double want = 1000000.0 * 0x1000 / 16777216.0;
  printf("  period = %.2f SID cycles (want 4096.00), Fout = %.2f Hz (want %.2f Hz)\n",
         p, f, want);
  check("period 4096 cycles", fabs(p - 4096.0) < 2.0);
  check("frequency matches F*1e6/2^24", fabs(f - want) < 0.5);

  /* and half the frequency: the accumulator must be linear */
  wr(0x01, 0x08);                          /* 0x0800 */
  run_ce(2000);
  p = period_cycles(16);
  printf("  freq=0x0800: period = %.2f SID cycles (want 8192.00)\n", p);
  check("period doubles when freq halves", fabs(p - 8192.0) < 4.0);
}

/* ------------------------------------------------------------------- 2. ADSR */

/* gate voice 3, poll ENV3 every SID cycle until it reaches the level */
static long env_until(int target, int above, int limit) {
  for (int i = 1; i < limit; i++) {
    run_ce(1);
    int e = rd(0x1c);
    if (above ? (e >= target) : (e <= target)) return i;
  }
  return -1;
}

static void test_adsr() {
  printf("\n[2] ADSR (voice 3, read back through ENV3 at 0x1c)\n");

  /* attack A=9: 976 cycles/step * 256 = 249856 us = 250 ms */
  reset_all();
  voice1(0x00, 0, 0, 0);                   /* mute voice 1 */
  wr(0x0e, 0x00); wr(0x0f, 0x10);          /* voice 3 freq */
  wr(0x12, 0x00);                          /* voice 3 off */
  wr(0x13, 0x90);                          /* attack 9, decay 0 */
  wr(0x14, 0xf0);                          /* sustain 15, release 0 */
  wr(0x18, 0x0f);
  run_ce(10);
  wr(0x12, 0x01);                          /* gate on */
  long t_att = env_until(255, 1, 600000);
  printf("  attack A=9 : %ld us (250 ms nominal, table attack 250 ms)\n", t_att);
  check("attack 250 ms +-5%", t_att > 0 && fabs((double) t_att / 250000.0 - 1.0) < 0.05);

  /* sustain level: S=8 -> 0x88 */
  int e_sus = rd(0x1c);
  printf("  sustain S=15: ENV3 = 0x%02x (want 0xff)\n", e_sus);
  check("sustain reads 0xff", e_sus == 0xff);

  /* decay D=9 from 255 to S=0: the exponential counter makes it ~3x the
   * attack time of the same nibble (8580 table: 750 ms) */
  reset_all();
  wr(0x13, 0x09);                          /* attack 0, decay 9 */
  wr(0x14, 0x00);                          /* sustain 0, release 0 */
  wr(0x18, 0x0f);
  run_ce(10);
  wr(0x12, 0x01);
  long t1 = env_until(255, 1, 60000);      /* peak */
  long t2 = 0;
  {
    long start = 0;
    for (int i = 0; i < 900000; i++) {
      run_ce(1);
      int e = rd(0x1c);
      if (e != 255 && !start) start = i;
      if (start && e == 0) { t2 = i; break; }
    }
  }
  printf("  decay D=9  : 255 -> 0 in %ld us (8580 table ~750 ms)\n", t2 - t1);
  check("decay ~750 ms +-10%", t2 > 0 && fabs((double) (t2 - t1) / 750000.0 - 1.0) < 0.10);

  /* sustain hold: S=8 -> 0x88 */
  reset_all();
  wr(0x13, 0x09); wr(0x14, 0x89);          /* decay 9, sustain 8 */
  wr(0x18, 0x0f);
  run_ce(10);
  wr(0x12, 0x01);
  env_until(255, 1, 60000);
  run_ce(2000000);                         /* let the decay settle */
  e_sus = rd(0x1c);
  printf("  sustain S=8 : ENV3 = 0x%02x (want 0x88)\n", e_sus);
  check("sustain 8 reads 0x88", e_sus >= 0x86 && e_sus <= 0x89);

  /* release R=9 from 255: same ~750 ms class as decay */
  reset_all();
  wr(0x13, 0x00); wr(0x14, 0xf9);          /* fast attack, sustain 15, release 9 */
  wr(0x18, 0x0f);
  run_ce(10);
  wr(0x12, 0x01);
  env_until(255, 1, 60000);
  wr(0x12, 0x00);                          /* gate off */
  long t3 = env_until(0, 0, 900000);
  printf("  release R=9: 255 -> 0 in %ld us (8580 table ~750 ms)\n", t3);
  check("release ~750 ms +-10%", t3 > 0 && fabs((double) t3 / 750000.0 - 1.0) < 0.10);

  /* the fastest release: R=0 is ~6 ms (the 3x row of the table) */
  reset_all();
  wr(0x13, 0x00); wr(0x14, 0xf0);
  wr(0x18, 0x0f);
  run_ce(10);
  wr(0x12, 0x01);
  env_until(255, 1, 60000);
  wr(0x12, 0x00);
  long t4 = env_until(0, 0, 100000);
  printf("  release R=0: 255 -> 0 in %ld us (8580 table ~6 ms)\n", t4);
  check("release R=0 between 2 and 20 ms", t4 > 2000 && t4 < 20000);
}

/* -------------------------------------------------------------------- 3. pulse */

static void test_pulse() {
  printf("\n[3] pulse duty cycle (freq=0x1000)\n");
  static const int pws[] = { 0x000, 0x400, 0x800, 0xc00, 0xff0 };
  for (unsigned k = 0; k < sizeof(pws) / sizeof(pws[0]); k++) {
    reset_all();
    voice1(0x41, 0x1000, 0x00, 0xf0);      /* gate + pulse */
    wr(0x02, pws[k] & 0xff);
    wr(0x03, (pws[k] >> 8) & 0x0f);
    vol_filter(0x00, 0x0f);
    run_ce(20000);
    int hi = 0, n = 0;
    for (int i = 0; i < 4096 * 8; i++) {
      run_ce(1);
      if (audio() > 0) hi++;
      n++;
    }
    double duty = 100.0 * hi / n;
    double want = 100.0 * (4096.0 - pws[k]) / 4096.0;
    printf("  PW=0x%03x: duty = %5.2f %% (want %5.2f %%), n=%d\n", pws[k], duty, want, n);
    char buf[64];
    snprintf(buf, sizeof buf, "PW 0x%03x duty +-1%%", pws[k]);
    check(buf, fabs(duty - want) < 1.0);
  }
}

/* ------------------------------------------------------------------- 4. filter */

/* RMS of the steady state, in the same units for every setting.  Peak-to-peak
 * is useless for HP/BP: the square edges produce full-scale spikes even when
 * the tone itself is cut. */
static double rms(int settle, int n) {
  run_ce(settle);
  double s = 0;
  for (int i = 0; i < n; i++) {
    run_ce(1);
    double a = audio();
    s += a * a;
  }
  return sqrt(s / n);
}

static void filter_on(int fc, int routing, int mode_vol, int res) {
  wr(0x17, (res << 4) | routing);
  wr(0x18, mode_vol);
  cutoff(fc);
}

static void test_filter() {
  printf("\n[4] filter: 1 kHz pulse (PW 50%%), voice 1 routed, volume 15, res 0\n");
  reset_all();
  voice1_pw(0x41, 16777, 0x800, 0x00, 0xf0);   /* ~1 kHz, 50% duty */
  vol_filter(0x00, 0x0f);
  double ref = rms(100000, 20000);
  printf("  unfiltered RMS = %.0f\n", ref);
  check("unfiltered reference is not silent", ref > 1000);

  static const int fcs[] = { 0x000, 0x020, 0x0a0, 0x400, 0x7ff };
  static const char *names[] = { "LP", "BP", "HP" };
  static const int modebit[] = { 0x10, 0x20, 0x40 };
  double db[3][5];
  for (int m = 0; m < 3; m++) {
    printf("  %s:", names[m]);
    for (int k = 0; k < 5; k++) {
      reset_all();
      voice1_pw(0x41, 16777, 0x800, 0x00, 0xf0);
      filter_on(fcs[k], 0x01, modebit[m] | 0x0f, 0);
      double a = rms(120000, 20000);
      db[m][k] = 20.0 * log10((a + 1.0) / ref);
      printf("  Fc=0x%03x %6.1f dB", fcs[k], db[m][k]);
    }
    printf("\n");
  }
  /* the 1 kHz cutoff is around Fc=0x0a0: LP/BP pass it, HP cuts it */
  check("LP passes 1 kHz at max cutoff", db[0][4] > -3.0);
  check("LP cuts 1 kHz at low cutoff", db[0][1] < -12.0);
  check("LP at Fc=0 is silent", db[0][0] < -60.0);
  check("BP peaks around the cutoff", db[1][2] > db[1][0] + 10.0);
  check("HP passes 1 kHz at a low cutoff", db[2][1] > -3.0);

  /* HP must cut the low end: a 100 Hz tone at a high cutoff is attenuated,
   * while LP keeps it */
  reset_all();
  voice1_pw(0x41, 1677, 0x800, 0x00, 0xf0);
  vol_filter(0x00, 0x0f);
  double ref_low = rms(100000, 40000);
  reset_all();
  voice1_pw(0x41, 1677, 0x800, 0x00, 0xf0);
  filter_on(0x7ff, 0x01, 0x40 | 0x0f, 0);
  double hp_low = rms(150000, 40000);
  reset_all();
  voice1_pw(0x41, 1677, 0x800, 0x00, 0xf0);
  filter_on(0x7ff, 0x01, 0x10 | 0x0f, 0);
  double lp_low = rms(150000, 40000);
  printf("  at 100 Hz, Fc=0x7ff: HP %+.1f dB, LP %+.1f dB\n",
         20.0 * log10((hp_low + 1.0) / ref_low), 20.0 * log10((lp_low + 1.0) / ref_low));
  check("HP cuts 100 Hz at a high cutoff", 20.0 * log10((hp_low + 1.0) / ref_low) < -15.0);
  check("LP keeps 100 Hz", 20.0 * log10((lp_low + 1.0) / ref_low) > -3.0);

  /* resonance: find the cutoff nearest the 1 kHz tone, then compare Q=0 and
   * Q=15 there (the 1/Q table goes 1448 -> 395, ~11 dB of Q) */
  static const int sweep[] = { 0x080, 0x0c0, 0x100, 0x140, 0x180, 0x1c0, 0x200 };
  int best_fc = sweep[0];
  double best = -1;
  for (unsigned k = 0; k < sizeof(sweep) / sizeof(sweep[0]); k++) {
    reset_all();
    voice1_pw(0x41, 16777, 0x800, 0x00, 0xf0);
    filter_on(sweep[k], 0x01, 0x10 | 0x0f, 15);
    double a = rms(150000, 20000);
    if (a > best) { best = a; best_fc = sweep[k]; }
  }
  reset_all();
  voice1_pw(0x41, 16777, 0x800, 0x00, 0xf0);
  filter_on(best_fc, 0x01, 0x10 | 0x0f, 0);
  double lo = rms(150000, 20000);
  reset_all();
  voice1_pw(0x41, 16777, 0x800, 0x00, 0xf0);
  filter_on(best_fc, 0x01, 0x10 | 0x0f, 15);
  double hi = rms(150000, 20000);
  printf("  resonance at Fc=0x%03x: res0 %.0f, res15 %.0f -> %+.1f dB\n",
         best_fc, lo, hi, 20.0 * log10((hi + 1.0) / (lo + 1.0)));
  check("resonance boosts the cutoff region by >6 dB", hi > lo * 2.0);

  /* routing: a voice that is not routed must not reach the filter */
  reset_all();
  voice1_pw(0x41, 16777, 0x800, 0x00, 0xf0);
  filter_on(0x0a0, 0x00, 0x10 | 0x0f, 15);
  double unrouted = rms(50000, 20000);
  printf("  voice 1 not routed (routing=0): RMS = %.0f (direct path)\n", unrouted);
  check("unrouted voice keeps its direct level", unrouted > ref * 0.9);
}

/* ------------------------------------------------- 5. ring, sync, combined waves */

static void test_ring_sync_combined() {
  printf("\n[5] ring/sync and combined waveforms\n");

  /* sync: voice 1 saw synced to a slower voice 3.  Voice 3 at 0x0800 has an
   * 8192-cycle period, so voice 1 must be reset every 8192 cycles. */
  reset_all();
  wr(0x0e, 0x00); wr(0x0f, 0x08);
  wr(0x12, 0x11);                          /* voice 3 saw, gate on */
  wr(0x13, 0x00); wr(0x14, 0xf0);
  voice1(0x21, 0x1000, 0x00, 0xf0);
  vol_filter(0x00, 0x0f);
  run_ce(20000);
  double p_nosync = period_cycles(8);
  wr(0x04, 0x23);                          /* saw + sync, gate */
  run_ce(20000);
  double p_sync = period_cycles(8);
  printf("  sync off: %.1f cycles, sync on: %.1f cycles (want 8192)\n", p_nosync, p_sync);
  check("sync resets voice 1 at the voice 3 rate", fabs(p_sync - 8192.0) < 40.0);

  /* ring: the ring-modulated voice changes shape, and its pattern repeats at
   * the modulating voice's period (8192) instead of 4096 */
  reset_all();
  wr(0x0e, 0x00); wr(0x0f, 0x08);
  wr(0x12, 0x11); wr(0x13, 0x00); wr(0x14, 0xf0);
  voice1(0x21, 0x1000, 0x00, 0xf0);
  vol_filter(0x00, 0x0f);
  run_ce(20000);
  stats_t s0 = stats(4096);
  wr(0x04, 0x25);                          /* saw + ring, gate */
  run_ce(20000);
  stats_t s1 = stats(4096);
  printf("  ring off: hash=%08x pp=%d, ring on: hash=%08x pp=%d\n",
         s0.hash, s0.mx - s0.mn, s1.hash, s1.mx - s1.mn);
  check("ring changes the waveform", s1.hash != s0.hash && s0.mx > s0.mn);

  /* combined waveforms: pulse+saw, pulse+tri, saw+tri, all three, plus noise.
   * None of them may stick at one value.  noise+pulse (0x91) is not modelled by
   * this MiSTer port (it selects 0), so only noise alone is checked. */
  static const int ctrls[] = { 0x31, 0x51, 0x61, 0x71, 0x81 };
  static const char *cn[] = { "saw+tri", "pulse+tri", "pulse+saw",
                              "pulse+saw+tri", "noise" };
  for (unsigned k = 0; k < sizeof(ctrls) / sizeof(ctrls[0]); k++) {
    reset_all();
    voice1_pw(ctrls[k] | 0x01, 0x1000, 0x800, 0x00, 0xf0);
    vol_filter(0x00, 0x0f);
    run_ce(20000);
    stats_t s = stats(20000);
    printf("  %-14s pp=%6d mean=%8.0f changes=%d\n",
           cn[k], s.mx - s.mn, s.mean, s.transitions);
    char buf[64];
    snprintf(buf, sizeof buf, "%s moves and does not stick", cn[k]);
    check(buf, (s.mx - s.mn) > 500 && s.transitions > 30);
  }
}

/* --------------------------------------------------- 6. OSC3 / ENV3 readback */

static void test_readback() {
  printf("\n[6] readback of OSC3 (0x1b) and ENV3 (0x1c)\n");
  reset_all();
  /* pots read 0xff like menu_soc wires them */
  int px = rd(0x19), py = rd(0x1a);
  printf("  POTX/POTY = 0x%02x/0x%02x\n", px, py);
  check("pots read 0xff", px == 0xff && py == 0xff);

  wr(0x0e, 0x00); wr(0x0f, 0x10);          /* voice 3 freq 0x1000 */
  wr(0x13, 0x00); wr(0x14, 0xf0);
  wr(0x12, 0x21);                          /* saw, gate */
  wr(0x18, 0x0f);
  run_ce(2000);

  /* saw at 0x1000: OSC3 = phase[23:16], it steps by 1 every 16 cycles and
   * wraps every 4096 cycles */
  int v[40];
  for (int i = 0; i < 40; i++) { run_ce(16); v[i] = rd(0x1b); }
  int steps = 0, wraps = 0;
  for (int i = 1; i < 40; i++) {
    int diff = (v[i] - v[i - 1]) & 0xff;
    if (diff == 1) steps++;
    if (v[i - 1] > 0xc0 && v[i] < 0x40) wraps++;
  }
  printf("  OSC3 sequence:");
  for (int i = 0; i < 12; i++) printf(" %02x", v[i]);
  printf(" ...  steps +1: %d/39\n", steps);
  check("OSC3 follows the phase (steps of 1 per 16 cycles)", steps >= 35);

  /* a full period: OSC3 must return to the same value after 4096 cycles */
  int a1 = rd(0x1b);
  run_ce(4096);
  int a2 = rd(0x1b);
  printf("  OSC3 after 4096 cycles: 0x%02x -> 0x%02x\n", a1, a2);
  check("OSC3 has the 4096-cycle period", abs((a1 - a2) & 0xff) <= 1);

  /* ENV3 must follow the envelope: 0 at rest, full after the attack, 0 after
   * release.  A constant 0xff/0x00 would fail the middle check. */
  reset_all();
  wr(0x0e, 0x00); wr(0x0f, 0x10);
  wr(0x13, 0x00); wr(0x14, 0xf0);
  wr(0x18, 0x0f);
  run_ce(100);
  int e_off = rd(0x1c);
  wr(0x12, 0x01);
  int mid = -1, full = -1, tmax = -1;
  for (int i = 0; i < 5000; i++) {
    run_ce(1);
    int e = rd(0x1c);
    if (e > 40 && e < 200 && mid < 0) mid = e;
    if (e >= 255) { full = e; tmax = i; break; }
  }
  printf("  ENV3: off=0x%02x, mid-attack=0x%02x, full=0x%02x after %d us\n",
         e_off, mid, full, tmax);
  check("ENV3 is 0 with the gate off", e_off == 0);
  check("ENV3 ramps through intermediate values", mid > 40 && mid < 200);
  check("ENV3 reaches 0xff", full == 0xff);
  check("ENV3 attack from 0 to 255 in ~2 ms", tmax > 1000 && tmax < 3000);

  wr(0x12, 0x00);
  int e_rel = -1;
  for (int i = 0; i < 20000; i++) {
    run_ce(1);
    if (rd(0x1c) == 0) { e_rel = i; break; }
  }
  printf("  ENV3 release (R=0) 255 -> 0 in %d us\n", e_rel);
  check("ENV3 follows the release too", e_rel > 2000 && e_rel < 20000);

  /* with the test bit the oscillator is held at 0 and the gate is off: OSC3
   * must be 0, not a random byte */
  reset_all();
  wr(0x0e, 0x00); wr(0x0f, 0x10);
  wr(0x12, 0x08);
  run_ce(20);
  int z = rd(0x1b);
  printf("  OSC3 with test bit, gate off = 0x%02x\n", z);
  check("OSC3 is deterministic (0 with test bit)", z == 0);
}

/* ----------------------------------------------------------------------- main */

int main(int argc, char **argv) {
  VerilatedContext ctx;
  ctx.commandArgs(argc, argv);
  d = new Vsid_top(&ctx);

  printf("SID 8580 RTL test (75 MHz clk, 1 MHz ce)\n");
  test_frequency();
  test_adsr();
  test_pulse();
  test_filter();
  test_ring_sync_combined();
  test_readback();

  printf("\n%s (%d failure%s)\n", fails ? "FAIL" : "ALL CHECKS PASSED",
         fails, fails == 1 ? "" : "s");
  delete d;
  return fails ? 1 : 0;
}
