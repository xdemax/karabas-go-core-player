// The host test of the S3M hardware-mixer driver (s3m_fpga.c, IT_HW_MIX=1):
// the 8-word state layout, the gain mapping, the compatibility reasons and the
// unsigned-8-bit -> int16 expansion. The SDRAM window is mapped at SDRAM_BASE,
// so the real address checks and expansion run without the FPGA; the MMIO part
// is not exercised (the static builders are called directly).
//   host/run_s3m_hw_test.sh
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <sys/mman.h>

// the static driver helpers must be visible
#include "../s3m_fpga.c"

static int errors;
#define CHECK(c, ...) do { if (!(c)) { fprintf(stderr, "FAIL: " __VA_ARGS__); \
                                       fprintf(stderr, "\n"); errors++; } } while (0)

static uint8_t *sdram;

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
  memset(&s3m_mod, 0, sizeof(s3m_mod));
  memset(s3m_hw_shadow, 0, sizeof(s3m_hw_shadow));
  memset(s3m_hw_have, 0, sizeof(s3m_hw_have));
  memset(s3m_hw_act, 0, sizeof(s3m_hw_act));
  memset(s3m_hw_seek, 0, sizeof(s3m_hw_seek));
  memset(s3m_hw_gl, 0, sizeof(s3m_hw_gl));
  memset(s3m_hw_gr, 0, sizeof(s3m_hw_gr));
  s3m_mod.chn = 2;
  s3m_mod.gvol = 64;
  s3m_mod.nsmp = 1;
  s3m_volume = 64;
  s3m_hw_frames = 960;
  s3m_hw_frames_seen = 0;
  s3m_hw_reason = 0;
}

// one valid one-shot 16-byte sample in the mapped SDRAM: file 0x2000, data 0x1000
static void setup_module(void)
{
  reset_fake();
  memset(sdram, 0, 0x3000);
  s3m_file = sdram;
  s3m_file_size = 0x2000;
  s3m_sample_t *sm = &s3m_mod.smp[0];
  sm->data = sdram + 0x1000;
  sm->len = 16;
  sm->loop_start = 0;
  sm->loop_len = 0;
  sm->flags = 0;                     // no loop: one-shot
  sm->vol = 64;
  sm->hw_data = 0;
  sm->hw_shift = 0;
  for (int i = 0; i < 16; i++) ((uint8_t *) sm->data)[i] = (uint8_t) i;
}

static int compat(void) { return s3m_hw_compat_expand(); }

int main(void)
{
  s3m_mod.gvol = 64;
  s3m_volume = 64;

  // Q7.8 gain: the software formula scaled into the RTL MAC.
  {
    int gv = s3m_mod.gvol;
    s3m_mod.gvol = 0;
    CHECK(s3m_hw_gain(64, 128) == 0, "gvol 0 must be silent, got %d", s3m_hw_gain(64, 128));
    s3m_mod.gvol = gv;
  }

  // vol=64, gvol=64, volume=64, centre lane=128 -> 4672; hard left -> 9344.
  CHECK(s3m_hw_gain(64, 128) == 4672, "centre gain %d", s3m_hw_gain(64, 128));
  CHECK(s3m_hw_gain(64, 256) == 9344, "left gain %d", s3m_hw_gain(64, 256));
  CHECK(s3m_hw_gain(64, 0) == 0, "right gain %d", s3m_hw_gain(64, 0));
  CHECK(s3m_hw_gain(0, 128) == 0, "zero volume");
  CHECK(s3m_hw_gain(32, 128) == 2336, "half volume %d", s3m_hw_gain(32, 128));
  s3m_volume = 128;
  CHECK(s3m_hw_gain(64, 128) == 9344, "double master %d", s3m_hw_gain(64, 128));
  s3m_volume = 64;

  reset_fake();
  {
    s3m_voice_t *v = &s3m_mod.vox[0];
    s3m_sample_t *sm = &s3m_mod.smp[0];
    sm->hw_data = (const int16_t *)(uintptr_t)(SDRAM_BASE + 0x100);
    sm->len = 100;
    sm->loop_start = 10;
    sm->loop_len = 50;
    sm->flags = 1;
    v->smp = 0;
    v->active = 1;
    v->pos = 0x12345678u;
    v->step = 0x1234u;
    v->vol = 64;
    v->pan = 128;
    s3m_hw_act[0] = 1;
    s3m_hw_seek[0] = 1;
    s3m_hw_gl[0] = 4672;
    s3m_hw_gr[0] = 4672;

    uint32_t w[8];
    s3m_hw_build(0, w);
    CHECK(w[0] == 0x12345678u, "W0 %08x", w[0]);
    /* a seek starts the voice from silence (a 63-frame ramp); the rest of the
       word layout is checked on a steady voice */
    s3m_hw_seek[0] = 0;
    s3m_hw_shadow[0][0] = 0x12345678u;   /* the running position lives in the FPGA */
    s3m_hw_build(0, w);
    CHECK(w[0] == 0x12345678u, "W0 steady %08x", w[0]);
    CHECK(w[1] == 0x1234u, "W1 %08x", w[1]);
    CHECK(w[2] == ((4672u << 16) | 4672u), "W2 %08x", w[2]);
    CHECK(w[3] == ((60u << 16) | 10u), "W3 %08x", w[3]);
    CHECK(w[4] == ((100u << 16) | 1u | 4u), "W4 %08x", w[4]);
    CHECK(w[5] == 0, "W5 no ramp %08x", w[5]);
    CHECK(w[6] == ((4672u << 16) | 4672u), "W6 %08x", w[6]);
    CHECK(w[7] == 0x80u, "W7 base %08x", w[7]);

    // no seek: W0 is the shadow (the FPGA owns the running position)
    s3m_hw_seek[0] = 0;
    s3m_hw_shadow[0][0] = 0xDEADBEEFu;
    s3m_hw_build(0, w);
    CHECK(w[0] == 0xDEADBEEFu, "W0 shadow %08x", w[0]);

    // a volume change: a 63-frame ramp, W2 still the old gain
    v->vol = 32;
    s3m_hw_build(0, w);
    CHECK(((w[6] >> 16) & 0xFFFFu) == 2336u, "W6 target %08x", w[6]);
    CHECK((w[6] & 0xFFFFu) == 2336u, "W6 target r %08x", w[6]);
    CHECK(((w[5] >> 26) & 0x3Fu) == 63u, "W5 ramp %08x", w[5]);
    CHECK((w[2] >> 16) == 4672u && (w[2] & 0xFFFFu) == 4672u, "W2 old %08x", w[2]);

    // a decimated sample: step and pos scale by 2^k, len/loop are decimated
    reset_fake();
    s3m_mod.chn = 1;
    sm = &s3m_mod.smp[0];
    sm->hw_shift = 2;
    sm->hw_data = (const int16_t *)(uintptr_t)(SDRAM_BASE + 0x1000);
    sm->len = 200000; sm->loop_start = 80000; sm->loop_len = 40000; sm->flags = 1;
    v = &s3m_mod.vox[0];
    v->smp = 0;
    v->active = 1;
    v->pos = 0x40000u; v->step = 0x10000u;
    v->vol = 64; v->pan = 128;
    s3m_hw_seek[0] = 1;
    s3m_hw_build(0, w);
    CHECK(w[0] == 0x10000u, "decimated W0 %08x", w[0]);
    CHECK(w[1] == 0x4000u, "decimated W1 %08x", w[1]);
    CHECK((w[3] >> 16) == 30000u, "decimated loop end %08x", w[3]);
    CHECK((w[3] & 0xFFFFu) == 20000u, "decimated loop start %08x", w[3]);
    CHECK((w[4] >> 16) == 50000u, "decimated len %08x", w[4]);
    CHECK((w[4] & 1u) == 1u, "decimated active %08x", w[4]);
  }

  // compatibility reasons
  reset_fake();
  s3m_file = (uint8_t *)(uintptr_t)0x1000;
  s3m_file_size = 64;
  s3m_mod.smp[0].data = (const uint8_t *)(uintptr_t)0x1001;
  s3m_mod.smp[0].len = 16;
  CHECK(compat() == 0, "outside SDRAM accepted");
  CHECK(s3m_hw_reason == 4, "reason %u", s3m_hw_reason);

  if (!map_sdram()) {
    fprintf(stderr, "s3m_hw_test: the SDRAM window is not mappable\n");
    return 1;              /* the compat cases are the point of the test */
  } else {
    // unsigned 8-bit -> int16: (u8 - 128) << 8, exactly what the soft mixer reads
    setup_module();
    CHECK(compat() == 1, "one-shot rejected r%u", s3m_hw_reason);
    CHECK(s3m_mod.smp[0].hw_data != 0, "hw_data not set");
    {
      int ok = 1;
      for (int i = 0; i < 16; i++) {
        int16_t want = (int16_t)(((int)((uint8_t *) s3m_mod.smp[0].data)[i] - 128) << 8);
        if (s3m_mod.smp[0].hw_data[i] != want) ok = 0;
      }
      CHECK(ok, "u8 -> int16 expansion");
    }
    CHECK(s3m_mod.smp[0].hw_shift == 0, "shift 0 expected");

    setup_module(); s3m_mod.smp[0].flags = 2;       // stereo
    CHECK(compat() == 0 && s3m_hw_reason == 2, "r2 stereo=%u", s3m_hw_reason);

    setup_module(); s3m_mod.smp[0].flags = 4;       // 16-bit
    CHECK(compat() == 0 && s3m_hw_reason == 1, "r1 16-bit=%u", s3m_hw_reason);

    // a sample over 65535 frames is decimated by a power of two, not rejected
    setup_module();
    s3m_mod.smp[0].len = 70000;
    ((uint8_t *) s3m_mod.smp[0].data)[0] = 228;     // +100
    ((uint8_t *) s3m_mod.smp[0].data)[1] = 148;     // +20
    ((uint8_t *) s3m_mod.smp[0].data)[2] = 28;      // -100
    ((uint8_t *) s3m_mod.smp[0].data)[3] = 108;     // -20
    CHECK(compat() == 1, "a 70000-frame sample must be decimated, r%u", s3m_hw_reason);
    CHECK(s3m_mod.smp[0].hw_shift == 1, "70000 -> shift 1, got %u", s3m_mod.smp[0].hw_shift);
    CHECK(s3m_mod.smp[0].hw_data[0] == (60 << 8), "box average 1 %d", s3m_mod.smp[0].hw_data[0]);
    CHECK(s3m_mod.smp[0].hw_data[1] == (-60 << 8), "box average 2 %d", s3m_mod.smp[0].hw_data[1]);

    setup_module(); s3m_mod.smp[0].len = 300000;
    CHECK(compat() == 1, "a 300000-frame sample must be decimated, r%u", s3m_hw_reason);
    CHECK(s3m_mod.smp[0].hw_shift == 3, "300000 -> shift 3, got %u", s3m_mod.smp[0].hw_shift);

    // a loop shorter than the decimation factor would collapse: fall back
    setup_module();
    s3m_mod.smp[0].len = 70000;
    s3m_mod.smp[0].flags = 1;
    s3m_mod.smp[0].loop_start = 0;
    s3m_mod.smp[0].loop_len = 2;
    CHECK(compat() == 0 && s3m_hw_reason == 3, "a collapsing loop must fall back, r%u", s3m_hw_reason);

    // the sample pointer outside the SDRAM window
    setup_module();
    s3m_mod.smp[0].data = (const uint8_t *)(uintptr_t)(SDRAM_BASE + SDRAM_FILE_MAX + 0x100);
    CHECK(compat() == 0 && s3m_hw_reason == 4, "r4 window=%u", s3m_hw_reason);

    // an odd source byte address is copied to the aligned arena
    setup_module();
    s3m_mod.smp[0].data = sdram + 0x1001;
    CHECK(compat() == 1, "an odd source byte address is copied, r%u", s3m_hw_reason);

    // no room for the expanded arena
    setup_module();
    s3m_file_size = SDRAM_FILE_MAX - 8;
    CHECK(compat() == 0 && s3m_hw_reason == 6, "r6 arena=%u", s3m_hw_reason);

    // expanded end exactly at the top of the 24-bit address space
    setup_module();
    s3m_file_size = SDRAM_FILE_MAX - 16;
    s3m_mod.smp[0].len = 8;
    CHECK(compat() == 0 && s3m_hw_reason == 5, "r5 boundary=%u", s3m_hw_reason);

    // more channels than the driver supports
    setup_module();
    s3m_mod.chn = 33;
    CHECK(compat() == 0 && s3m_hw_reason == 7, "r7 channels=%u", s3m_hw_reason);
    s3m_mod.chn = 2;

    // Short-buffer RMS: one constant unsigned 8-bit sample, no ramp, no loop.
    // Compare the software mixer with the RTL MAC/>>8 model from W2.
    {
      static uint8_t sample[64];
      memset(sample, 100, sizeof(sample));          // s8 = -28
      reset_fake();
      s3m_mod.chn = 1;
      s3m_mod.smp[0].data = sample;
      s3m_mod.smp[0].len = 64;
      s3m_mod.smp[0].flags = 0;
      s3m_mod.smp[0].hw_data = 0;
      s3m_mod.smp[0].hw_shift = 0;
      s3m_voice_t *v = &s3m_mod.vox[0];
      v->smp = 0;
      v->active = 1;
      v->pos = 0;
      v->step = 0x10000u;
      v->vol = 64;
      v->pan = 128;
      v->vol_cur = 64 << 8;
      v->end_ramp = 0;

      uint64_t sw2 = 0;
      for (int i = 0; i < 64; i++) {
        int32_t l, r;
        s3m_mix_frame(&l, &r);
        l = (l * s3m_volume) >> 6;
        r = (r * s3m_volume) >> 6;
        sw2 += (uint64_t)(l * l) + (uint64_t)(r * r);
      }

      uint32_t w[8];
      reset_fake();
      s3m_mod.chn = 1;
      v = &s3m_mod.vox[0];
      v->smp = 0;
      v->active = 1;
      v->vol = 64;
      v->pan = 128;
      s3m_mod.smp[0].hw_data = (const int16_t *)(uintptr_t)(SDRAM_BASE + 0x100);
      s3m_mod.smp[0].len = 64;
      s3m_hw_act[0] = 1;
      s3m_hw_seek[0] = 0;         /* a steady voice: no ramp, the gain is checked */
      s3m_hw_gl[0] = 4672;
      s3m_hw_gr[0] = 4672;
      s3m_hw_frames = 64;
      s3m_hw_build(0, w);
      CHECK(w[5] == 0, "RMS W5 ramp %08x", w[5]);
      {
        int32_t gl = (int32_t)(w[2] & 0xFFFFu), gr = (int32_t)(w[2] >> 16);
        int32_t s16 = (100 - 128) << 8;
        int32_t hl = (s16 * (gl >> 7)) >> 8;
        int32_t hr = (s16 * (gr >> 7)) >> 8;
        uint64_t hw2 = (uint64_t)(hl * hl + hr * hr) * 64u;
        CHECK(sw2 != 0, "silent software mix");
        CHECK(hw2 * 100u >= sw2 * 95u && hw2 * 100u <= sw2 * 105u,
              "RMS hw=%llu sw=%llu", (unsigned long long) hw2, (unsigned long long) sw2);
      }
    }
  }

  printf("s3m_hw_test: %d errors\n", errors);
  return errors ? 1 : 0;
}
