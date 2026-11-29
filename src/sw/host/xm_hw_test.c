// The host test of the XM hardware-mixer driver (xm_fpga.c, IT_HW_MIX=1):
// the 8-word state layout, the gain mapping, the compatibility reasons and the
// int8->int16 expansion.  The SDRAM window is mapped at SDRAM_BASE, so the real
// address checks and expansion run without the FPGA; the MMIO part is not
// exercised (the static builders are called directly).
//   host/run_xm_hw_test.sh
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <sys/mman.h>

// the static driver helpers must be visible
#include "../xm_fpga.c"

static int errors;
#define CHECK(c, ...) do { if (!(c)) { fprintf(stderr, "FAIL: " __VA_ARGS__); \
                                       fprintf(stderr, "\n"); errors++; } } while (0)

// the register window of the host build (mmio.h): the tests write MIX_FRAMES
static uint32_t hregs[64];
volatile uint32_t *host_reg(uint32_t off) { return &hregs[(off >> 2) & 63]; }

static uint8_t *sdram;

static void w16(uint8_t *p, uint16_t v) { p[0] = (uint8_t) v; p[1] = (uint8_t) (v >> 8); }

static int map_sdram(void)
{
  void *p;
#ifdef MAP_FIXED_NOREPLACE
  p = mmap((void *)(uintptr_t)SDRAM_BASE, SDRAM_FILE_MAX,
           PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
  if (p == MAP_FAILED)
#endif
    p = mmap((void *)(uintptr_t)SDRAM_BASE, SDRAM_FILE_MAX,
             PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
  if (p == MAP_FAILED) return 0;
  sdram = (uint8_t *) p;
  return 1;
}

static void reset_fake(void)
{
  memset(&X, 0, sizeof(X));
  memset(xm_hw_shadow, 0, sizeof(xm_hw_shadow));
  memset(xm_hw_have, 0, sizeof(xm_hw_have));
  memset(xm_hw_act, 0, sizeof(xm_hw_act));
  memset(xm_hw_seek, 0, sizeof(xm_hw_seek));
  memset(xm_hw_gl, 0, sizeof(xm_hw_gl));
  memset(xm_hw_gr, 0, sizeof(xm_hw_gr));
  X.chn = 2;
  X.vol = 64;
  X.rate = 48000;
  xm_hw_frames = 960;
  xm_hw_frames_seen = 0;
  xm_hw_reason = 0;
}

// one valid 1-sample module in the mapped SDRAM: file 0x2000, sample at 0x1000
static void setup_module(void)
{
  reset_fake();
  memset(sdram, 0, 0x3000);
  X.mod = sdram;
  X.size = 0x2000;
  w16(sdram + 68, 2);                 // channels in the XM header
  X.nsmp = 1;
  xsmp_t *s = &X.smp[0];
  s->data = sdram + 0x1000;
  s->len = 16;
  s->loop = 0;
  s->llen = 0;
  s->ltype = 1;                       // forward loop
  for (int i = 0; i < 16; i++) ((uint8_t *) s->data)[i] = (uint8_t) (i * 37 + 11);
}

static int compat(void) { return xm_hw_compat_expand(); }

int main(void)
{
  // A CPU stall must not leave the position model behind the mixer.  The
  // engine keeps playing and reports every frame in MIX_FRAMES (0xFC); if the
  // model consumes only one tick of them, the difference stays forever and the
  // seek of the next note makes the mixer jump back - the audio repeats.
  {
    reset_fake();
    memset(hregs, 0, sizeof(hregs));
    xm_hw_frames = 960;
    xm_hw_frames_seen = 0;
    xm_hw_late = 0;
    MIX_FRAMES = 30000;                      /* half a second of a UI stall */
    CHECK(xm_hw_played() == 30000, "stall delta not consumed");
    CHECK(xm_hw_frames_seen == 30000, "frames_seen %u after a stall", xm_hw_frames_seen);
    CHECK(xm_hw_late == 1, "late counter %u", xm_hw_late);
    MIX_FRAMES = 30960;                      /* the next nominal tick */
    CHECK(xm_hw_played() == 960, "nominal delta wrong");
    CHECK(xm_hw_frames_seen == 30960, "frames_seen %u after the next tick", xm_hw_frames_seen);
  }
  // Q7.8 gain: lgain * og / 64, then the RTL >>1 storage
  CHECK(xm_hw_gain(64 * 127, 64) == 4064, "center gain %d", xm_hw_gain(64 * 127, 64));
  CHECK(xm_hw_gain(64 * 255, 64) == 8160, "left gain %d", xm_hw_gain(64 * 255, 64));
  CHECK(xm_hw_gain(0, 64) == 0, "right gain %d", xm_hw_gain(0, 64));
  CHECK(xm_hw_gain(0, 96) == 0, "zero volume");
  CHECK(xm_hw_gain(64 * 127, 96) == 6096, "1.5x master %d", xm_hw_gain(64 * 127, 96));

  reset_fake();
  xchan_t *ch = &X.ch[0];
  ch->active = 1;
  ch->hw_data = (const int16_t *)(uintptr_t)(SDRAM_BASE + 0x100);
  ch->len = 100;
  ch->loop = 10;
  ch->llen = 50;
  ch->end = 60;
  ch->pos = 0x12345678u;
  ch->step = 0x1234u;
  ch->mix_vol = 64;
  ch->pan = 128;
  ch->lgain = 64 * 127;             // chan_update_vol: mix_vol * (255 - pan)
  ch->rgain = 64 * 128;             // mix_vol * pan
  xm_hw_act[0] = 1;
  xm_hw_seek[0] = 1;
  xm_hw_gl[0] = 4064;               // pan 128: left 127/255, right 128/255
  xm_hw_gr[0] = 4096;

  uint32_t w[8];
  xm_hw_build(0, w);
  CHECK(w[0] == 0x12345678u, "W0 %08x", w[0]);
  CHECK(w[1] == 0x1234u, "W1 %08x", w[1]);
  CHECK(w[2] == ((4096u << 16) | 4064u), "W2 %08x", w[2]);
  CHECK(w[3] == ((60u << 16) | 10u), "W3 %08x", w[3]);
  CHECK(w[4] == ((100u << 16) | 1u | 4u), "W4 %08x", w[4]);
  CHECK(w[5] == 0, "W5 no ramp %08x", w[5]);
  CHECK(w[6] == ((4064u << 16) | 4096u), "W6 %08x", w[6]);
  CHECK(w[7] == 0x80u, "W7 base %08x", w[7]);

  // no seek: W0 is the shadow (the FPGA owns the running position)
  xm_hw_seek[0] = 0;
  xm_hw_shadow[0][0] = 0xDEADBEEFu;
  xm_hw_build(0, w);
  CHECK(w[0] == 0xDEADBEEFu, "W0 shadow %08x", w[0]);

  // hard left: target changes, a 63-frame ramp, W2 still the old gain
  ch->pan = 0;
  ch->lgain = 64 * 255;
  ch->rgain = 0;
  xm_hw_build(0, w);
  CHECK(((w[6] >> 16) & 0xFFFFu) == 8160u, "W6 left %08x", w[6]);
  CHECK((w[6] & 0xFFFFu) == 0u, "W6 right %08x", w[6]);
  CHECK(((w[5] >> 26) & 0x3Fu) == 63u, "W5 ramp %08x", w[5]);
  CHECK((w[2] >> 16) == 4096u && (w[2] & 0xFFFFu) == 4064u, "W2 old %08x", w[2]);

  // a decimated sample: step and pos scale by 2^k, len/loop are in the arena units
  reset_fake();
  X.chn = 1; X.nsmp = 1;
  X.smp[0].hw_shift = 2;
  {
    xchan_t *c2 = &X.ch[0];
    c2->smp = 0;
    c2->active = 1;
    c2->hw_data = (const int16_t *)(uintptr_t)(SDRAM_BASE + 0x1000);
    c2->len = 200000; c2->loop = 80000; c2->llen = 40000; c2->end = 120000;
    c2->step = 0x10000; c2->pos = 0x40000;
    c2->mix_vol = 64; c2->lgain = 64 * 127; c2->rgain = 64 * 128;
  }
  xm_hw_seek[0] = 1;
  xm_hw_build(0, w);
  CHECK(w[0] == 0x10000u, "decimated W0 %08x", w[0]);
  CHECK(w[1] == 0x4000u, "decimated W1 %08x", w[1]);
  CHECK((w[3] >> 16) == (120000u >> 2), "decimated loop end %08x", w[3]);
  CHECK((w[3] & 0xFFFFu) == (80000u >> 2), "decimated loop start %08x", w[3]);
  CHECK((w[4] >> 16) == (200000u >> 2), "decimated len %08x", w[4]);
  CHECK((w[4] & 1u) == 1u, "decimated active %08x", w[4]);

  // a sample outside the SDRAM window is a fallback with reason 4
  reset_fake();
  X.mod = (const uint8_t *)(uintptr_t)0x1000;
  X.size = 64;
  X.nsmp = 1;
  X.smp[0].data = (const uint8_t *)(uintptr_t)0x1001;
  X.smp[0].len = 16;
  X.smp[0].ltype = 1;
  CHECK(compat() == 0, "outside SDRAM accepted");
  CHECK(xm_hw_reason == 4, "reason %u", xm_hw_reason);

  if (!map_sdram()) {
    fprintf(stderr, "xm_hw_test: SDRAM window not mappable, compat cases skipped\n");
  } else {
    // valid module, loop type 1, no loop at all (loop fields must be ignored)
    setup_module();
    X.smp[0].llen = 0;
    X.smp[0].loop = 0xFFFF;
    CHECK(compat() == 1, "one-shot rejected r%u", xm_hw_reason);
    CHECK(X.smp[0].hw_data != NULL, "hw_data not set");
    {
      int ok = 1;
      for (int i = 0; i < 16; i++) {
        int16_t want = (int16_t)((int)(int8_t)((uint8_t *) X.smp[0].data)[i] << 8);
        if (X.smp[0].hw_data[i] != want) ok = 0;
      }
      CHECK(ok, "int8 -> int16 expansion");
    }

    setup_module(); X.smp[0].ltype = 2;
    CHECK(compat() == 1, "ltype 2 must run as a forward loop, r%u", xm_hw_reason);

    /* a ping-pong loop is mirrored into a plain forward loop: the arena holds
       [loop, loop+llen) then [loop+llen-1 ... loop], i.e. 2*llen frames.  The
       source is 16 frames of i*37+11, the loop is 4..12 (llen 8). */
    setup_module();
    X.smp[0].ltype = 2;
    X.smp[0].loop = 4;
    X.smp[0].llen = 8;
    CHECK(compat() == 1, "a ping-pong loop must be mirrored, r%u", xm_hw_reason);
    CHECK(X.smp[0].hw_bidi == 1, "hw_bidi %u", X.smp[0].hw_bidi);
    CHECK(X.smp[0].hw_loop == 4, "hw_loop %u", X.smp[0].hw_loop);
    CHECK(X.smp[0].hw_llen == 16, "hw_llen %u", X.smp[0].hw_llen);
    CHECK(X.smp[0].hw_total == 20, "hw_total %u", X.smp[0].hw_total);
    {
      /* prefix 0..3, then the forward pass 4..11, then the reversed 11..4 */
      int ok = 1, t;
      for (t = 0; t < 12; t++) {
        int want = (int)(int8_t)((uint8_t *) X.smp[0].data)[t] << 8;
        if (X.smp[0].hw_data[t] != want) ok = 0;
      }
      for (t = 0; t < 8; t++) {
        int want = (int)(int8_t)((uint8_t *) X.smp[0].data)[11 - t] << 8;
        if (X.smp[0].hw_data[12 + t] != want) ok = 0;
      }
      CHECK(ok, "mirrored ping-pong copy");
    }
    /* the voice plays the whole mirrored window as a forward loop */
    {
      xchan_t *cb = &X.ch[0];
      cb->smp = 0;
      cb->active = 1;
      cb->hw_data = X.smp[0].hw_data;
      cb->len = 16; cb->loop = 4; cb->llen = 8; cb->end = 12;
      cb->step = 0x4000u; cb->pos = 0x40000u;
      cb->mix_vol = 64; cb->lgain = 64 * 127; cb->rgain = 64 * 128;
      xm_hw_seek[0] = 1;
      xm_hw_build(0, w);
      CHECK(w[0] == 0x40000u, "bidi W0 %08x", w[0]);
      CHECK(w[1] == 0x4000u, "bidi W1 step %08x", w[1]);
      CHECK((w[3] & 0xFFFFu) == 4u, "bidi W3 loop start %08x", w[3]);
      CHECK((w[3] >> 16) == 20u, "bidi W3 loop end %08x", w[3]);
      CHECK((w[4] >> 16) == 20u, "bidi W4 len %08x", w[4]);
      CHECK((w[4] & 1u) == 1u && (w[4] & 4u) == 4u, "bidi W4 flags %08x", w[4]);
    }
    /* the software position follows the mirror: a full loop of 2*llen frames
       wraps back to the loop start (checked through xm_hw_advance) */
    {
      xchan_t *ca = &X.ch[0];
      ca->pos = (uint64_t) (4 + 16 - 1) << 16;   /* last mirror frame */
      ca->step = 0x10000u;
      xm_hw_advance(1);
      CHECK((ca->pos >> 16) == 4u, "bidi advance wrap %llu",
            (unsigned long long) (ca->pos >> 16));
    }
    /* the driver's position model must be the RTL's, frame for frame
       (mixer_tdm_bram.v: pos += step, then a forward wrap by whole loop
       lengths while pos >= loop_end, all in decimated 16.16 frames) */
    {
      static const uint32_t steps[2] = { 0x1234u, 0x8001u };   /* even/odd */
      int si;
      for (si = 0; si < 2; si++) {
        xchan_t *cm;
        uint64_t rtl = 0, step;
        int bad = 0, f;
        setup_module();
        X.smp[0].ltype = 2;
        X.smp[0].loop = 4;
        X.smp[0].llen = 8;
        CHECK(compat() == 1, "pos model setup r%u", xm_hw_reason);
        X.smp[0].hw_shift = (uint8_t) si;           /* k = 0 and k = 1 */
        cm = &X.ch[0];
        cm->smp = 0;
        cm->active = 1;
        cm->hw_data = X.smp[0].hw_data;
        cm->len = 16; cm->loop = 4; cm->llen = 8; cm->end = 12;
        cm->step = steps[si];
        cm->pos = 0;
        /* the RTL's word 1: xm_hw_build rounds the decimated step */
        step = (steps[si] + (si ? (1u << (si - 1)) : 0u)) >> si;
        for (f = 0; f < 20000; f++) {
          rtl += step;
          /* the model is already in decimated 16.16 frames */
          while (rtl >= (uint64_t) X.smp[0].hw_total << 16)
            rtl -= (uint64_t) X.smp[0].hw_llen << 16;
          xm_hw_advance(1);
          if ((cm->pos >> si) != rtl) bad++;
        }
        CHECK(bad == 0, "k=%d: pos != RTL in %d of 20000 frames", si, bad);
      }
    }

    /* a ping-pong loop whose mirror needs more than the 16-bit length: the
       plan decimates one step more (200000 frames, llen 70000 -> total 140000
       at k=0, 70000 at k=1) */
    setup_module();
    X.size = 0x60000;
    X.smp[0].len = 200000;
    X.smp[0].ltype = 2;
    X.smp[0].loop = 0;
    X.smp[0].llen = 70000;
    CHECK(compat() == 1, "a long ping-pong loop must decimate, r%u", xm_hw_reason);
    /* k=1 would need 2*35000 frames, k=2 gives 2*17500 = 35000 */
    CHECK(X.smp[0].hw_shift == 2, "bidi 200000 -> shift 2, got %u", X.smp[0].hw_shift);
    CHECK(X.smp[0].hw_llen == 35000, "bidi mirror frames %u", X.smp[0].hw_llen);
    CHECK(X.smp[0].hw_total == 35000, "bidi total frames %u", X.smp[0].hw_total);
    /* and the voice step halves with it */
    {
      xchan_t *cd = &X.ch[0];
      cd->smp = 0;
      cd->active = 1;
      cd->hw_data = X.smp[0].hw_data;
      cd->len = 200000; cd->loop = 0; cd->llen = 70000; cd->end = 70000;
      cd->step = 0x10000u; cd->pos = 0;
      cd->mix_vol = 64; cd->lgain = 64 * 127; cd->rgain = 64 * 128;
      xm_hw_seek[0] = 1;
      xm_hw_build(0, w);
      CHECK(w[1] == 0x4000u, "bidi decimated step %08x", w[1]);
      CHECK((w[3] >> 16) == 35000u, "bidi decimated loop end %08x", w[3]);
      CHECK((w[4] >> 16) == 35000u, "bidi decimated len %08x", w[4]);
    }

    setup_module(); X.smp[0].stereo = 1;
    CHECK(compat() == 0 && xm_hw_reason == 2, "r2 stereo=%u", xm_hw_reason);

    // a sample over 65535 frames is decimated by a power of two, not rejected
    setup_module(); X.size = 0x20000; X.smp[0].len = 70000;
    ((uint8_t *) X.smp[0].data)[0] = (uint8_t) 100;
    ((uint8_t *) X.smp[0].data)[1] = (uint8_t) 20;
    ((uint8_t *) X.smp[0].data)[2] = (uint8_t) -100;
    ((uint8_t *) X.smp[0].data)[3] = (uint8_t) -20;
    CHECK(compat() == 1, "a 70000-frame sample must be decimated, r%u", xm_hw_reason);
    CHECK(X.smp[0].hw_shift == 1, "70000 -> shift 1, got %u", X.smp[0].hw_shift);
    CHECK(X.smp[0].hw_data[0] == (60 << 8), "box average 1 %d", X.smp[0].hw_data[0]);
    CHECK(X.smp[0].hw_data[1] == (-60 << 8), "box average 2 %d", X.smp[0].hw_data[1]);

    setup_module(); X.size = 0x60000; X.smp[0].len = 300000;
    CHECK(compat() == 1, "a 300000-frame sample must be decimated, r%u", xm_hw_reason);
    CHECK(X.smp[0].hw_shift == 3, "300000 -> shift 3, got %u", X.smp[0].hw_shift);

    setup_module(); X.smp[0].len = 200000;
    CHECK(compat() == 1, "a 200000-frame sample must be decimated, r%u", xm_hw_reason);
    CHECK(X.smp[0].hw_shift == 2, "200000 -> shift 2, got %u", X.smp[0].hw_shift);

    // a loop shorter than the decimation factor would collapse: fall back
    setup_module(); X.smp[0].len = 70000; X.smp[0].llen = 2;
    CHECK(compat() == 0 && xm_hw_reason == 3, "a collapsing loop must fall back, r%u", xm_hw_reason);

    // real per-sample pointer: file at SDRAM_BASE, sample outside the window
    setup_module();
    X.smp[0].data = (const uint8_t *)(uintptr_t)(SDRAM_BASE + SDRAM_FILE_MAX + 0x100);
    CHECK(compat() == 0 && xm_hw_reason == 4, "r4 window=%u", xm_hw_reason);

    setup_module(); X.smp[0].data = sdram + 0x1001;
    CHECK(compat() == 1, "an odd source byte address is copied to the aligned arena, r%u", xm_hw_reason);

    // no room for the expanded arena
    setup_module();
    X.size = SDRAM_FILE_MAX - 8;
    CHECK(compat() == 0 && xm_hw_reason == 6, "r6 arena=%u", xm_hw_reason);

    // expanded end exactly at the top of the 24-bit address space
    setup_module();
    X.size = SDRAM_FILE_MAX - 16;
    X.smp[0].len = 8;
    CHECK(compat() == 0 && xm_hw_reason == 5, "r5 boundary=%u", xm_hw_reason);

    // more channels in the header than the driver supports
    setup_module();
    w16(sdram + 68, 33);
    CHECK(compat() == 0 && xm_hw_reason == 7, "r7 channels=%u", xm_hw_reason);
  }

  // A silent voice (volume 0) must keep its sample position: the FPGA and the
  // reference both keep it running, so a voice that comes back from a volume
  // slide is in phase instead of restarting where it went silent (an32's lead:
  // a note at volume 0 and then EAx - the whole channel was 28 ms late).
  {
    static uint8_t sample[64];
    memset(sample, 100, sizeof(sample));
    reset_fake();
    X.chn = 1;
    X.interp = 0;
    ch = &X.ch[0];
    ch->data = sample;
    ch->len = 64;
    ch->end = 64;
    ch->pos = 0;
    ch->step = 0x10000u;
    ch->active = 1;
    ch->mix_vol = 64;
    ch->pan = 128;
    ch->lgain = ch->rgain = 0;          /* audible nothing */
    ch->cgl = ch->cgr = 0;
    ch->tgain_l = ch->tgain_r = 0;
    ch->rleft = 0;
    mix(16);
    CHECK(ch->pos == (uint64_t) ch->step * 16u, "a silent voice did not advance: %llu",
          (unsigned long long) ch->pos);
    CHECK(mixbuf[0] == 0 && mixbuf[1] == 0, "a silent voice leaked into the mix");
  }

  // Short-buffer RMS: one constant 8-bit sample, no ramp, no interpolation.
  // Compare the software mix() output with the RTL MAC/>>8 model from W2.
  {
    static uint8_t sample[64];
    memset(sample, 100, sizeof(sample));
    reset_fake();
    X.chn = 1;
    X.interp = 0;
    ch = &X.ch[0];
    ch->data = sample;
    ch->len = 64;
    ch->end = 64;
    ch->pos = 0;
    ch->step = 0x10000u;
    ch->active = 1;
    ch->mix_vol = 64;
    ch->pan = 128;
    ch->lgain = 64 * 127;
    ch->rgain = 64 * 128;
    /* the software mixer ramps to the target; measure the settled gain */
    ch->cgl = ch->lgain << 16;
    ch->cgr = ch->rgain << 16;
    ch->tgain_l = ch->lgain << 16;
    ch->tgain_r = ch->rgain << 16;
    ch->rleft = 0;
    mix(64);

    uint64_t sw2 = 0;
    for (int i = 0; i < 64; i++) {
      int32_t l = (mixbuf[2 * i] * 64) >> 6;
      int32_t r = (mixbuf[2 * i + 1] * 64) >> 6;
      sw2 += (uint64_t)(l * l) + (uint64_t)(r * r);
    }

    ch->pos = 0;
    ch->hw_data = (const int16_t *)(uintptr_t)(SDRAM_BASE + 0x100);
    xm_hw_act[0] = 1;
    xm_hw_seek[0] = 1;
    xm_hw_gl[0] = 4064;
    xm_hw_gr[0] = 4096;
    xm_hw_frames = 64;
    xm_hw_build(0, w);
    CHECK(w[5] == 0, "RMS W5 ramp %08x", w[5]);
    {
      int32_t gl = (int32_t)(w[2] & 0xFFFFu), gr = (int32_t)(w[2] >> 16);
      int32_t s16 = 100 << 8;
      int32_t hl = (s16 * (gl >> 7)) >> 8;
      int32_t hr = (s16 * (gr >> 7)) >> 8;
      uint64_t hw2 = (uint64_t)(hl * hl + hr * hr) * 64u;
      CHECK(sw2 != 0, "silent software mix");
      CHECK(hw2 * 100u >= sw2 * 95u && hw2 * 100u <= sw2 * 105u,
            "RMS hw=%llu sw=%llu", (unsigned long long) hw2, (unsigned long long) sw2);
    }
  }

  printf("xm_hw_test: %d errors\n", errors);
  return errors ? 1 : 0;
}
