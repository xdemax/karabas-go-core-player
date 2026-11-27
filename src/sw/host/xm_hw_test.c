// The host test of the XM hardware-mixer driver state words (xm_fpga.c, IT_HW_MIX=1).
// No MMIO/SDRAM is touched: the static builders are called directly on a fake
// channel, so this checks the gain mapping and the 8-word layout, not the engine.
//   host/run_xm_hw_test.sh
#include <stdio.h>
#include <string.h>
#include <stdint.h>

// the static driver helpers must be visible
#include "../xm_fpga.c"

static int errors;
#define CHECK(c, ...) do { if (!(c)) { fprintf(stderr, "FAIL: " __VA_ARGS__); \
                                       fprintf(stderr, "\n"); errors++; } } while (0)

static void reset_fake(void) {
  memset(&X, 0, sizeof(X));
  memset(xm_hw_shadow, 0, sizeof(xm_hw_shadow));
  memset(xm_hw_have, 0, sizeof(xm_hw_have));
  memset(xm_hw_act, 0, sizeof(xm_hw_act));
  memset(xm_hw_seek, 0, sizeof(xm_hw_seek));
  memset(xm_hw_gl, 0, sizeof(xm_hw_gl));
  memset(xm_hw_gr, 0, sizeof(xm_hw_gr));
  X.chn = 2;
  X.vol = 64;
  xm_hw_frames = 960;
}

int main(void) {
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

  // a sample outside the SDRAM window is a fallback with reason 4
  reset_fake();
  X.mod = (const uint8_t *)(uintptr_t)0x1000;
  X.size = 64;
  X.nsmp = 1;
  X.smp[0].data = (const uint8_t *)(uintptr_t)0x1001;
  X.smp[0].len = 16;
  X.smp[0].ltype = 1;
  CHECK(xm_hw_compat_expand() == 0, "outside SDRAM accepted");
  CHECK(xm_hw_reason == 4, "reason %u", xm_hw_reason);

  printf("xm_hw_test: %d errors\n", errors);
  return errors ? 1 : 0;
}
