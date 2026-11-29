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

// the register window of the host build (mmio.h): the tests write MIX_FRAMES
static uint32_t hregs[64];
volatile uint32_t *host_reg(uint32_t off) { return &hregs[(off >> 2) & 63]; }

// the static driver helpers must be visible
#include "../s3m_fpga.c"

// the sequencer publishes notes to the UI; the test only needs the symbol
void info_note(int ch, int note, int ins, int vol)
{
  (void) ch; (void) note; (void) ins; (void) vol;
}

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
  s3m_mod.master_gain = 292;   /* the gain formula's base constant */
  for (int i = 0; i < 32; i++) { s3m_mod.vox[i].chan_vol = 64; s3m_mod.vox[i].cut_tick = -1; s3m_mod.vox[i].note_delay = -1; }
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

// ---- a tiny sequencer rig: one channel, a 64-row pattern, speed rows ----
static uint8_t pat_rows[64][5];      /* note, instrument, volume, effect, param */
static uint8_t pat_data[2 + 64 * 7];

static void rows_default(uint8_t fill_vol)
{
  for (int r = 0; r < 64; r++) {
    pat_rows[r][0] = 255;            /* no note */
    pat_rows[r][1] = 0;
    pat_rows[r][2] = fill_vol;       /* > 64: no volume column */
    pat_rows[r][3] = 0;
    pat_rows[r][4] = 0;
  }
}

static uint8_t seq_sample[8192];

static void seq_setup(int speed)
{
  reset_fake();
  s3m_mod.chn = 1;
  s3m_mod.nsmp = 1;
  s3m_mod.npat = 1;
  s3m_mod.orders[0] = 0;
  s3m_mod.orders[1] = 0xFF;
  s3m_mod.speed = speed;
  s3m_mod.tick = speed - 1;
  s3m_mod.order = 0;
  s3m_mod.row = 0;
  s3m_mod.break_row = 0;
  s3m_mod.pos_jump = -1;
  s3m_mod.pat_break = 0;
  s3m_mod.pat_delay = 0;
  s3m_mod.delay_hold = 0;
  s3m_mod.loop_row = -1;
  s3m_mod.loop_count = 0;
  s3m_mod.loop_jump = -1;
  s3m_mod.panning[0] = 0x30;
  memset(seq_sample, 128, sizeof(seq_sample));
  s3m_mod.smp[0].data = seq_sample;
  s3m_mod.smp[0].len = sizeof(seq_sample);
  s3m_mod.smp[0].vol = 64;
  s3m_mod.smp[0].c2spd = 8363;
  s3m_mod.smp[0].pan = -1;
  s3m_mod.vox[0].smp = 0;
  s3m_mod.vox[0].chan_vol = 64;
  s3m_mod.vox[0].cut_tick = -1;
  s3m_mod.vox[0].note_delay = -1;
  /* pack the pattern */
  int n = 0;
  for (int r = 0; r < 64; r++) {
    pat_data[2 + n++] = 0xE0;                       /* note+instr+vol+cmd */
    for (int k = 0; k < 5; k++) pat_data[2 + n++] = pat_rows[r][k];
    pat_data[2 + n++] = 0;                          /* end of row */
  }
  pat_data[0] = (uint8_t) (n & 0xFF);
  pat_data[1] = (uint8_t) (n >> 8);
  s3m_mod.pat[0].data = pat_data + 2;
  s3m_mod.pat[0].len = (uint32_t) n;
  s3m_mod.pat[0].pos = 0;
  s3m_mod.pat[0].end = 0;
  s3m_mod.active = 1;
  s3m_active = 1;
  s3m_ended = 0;
}

static void seq_run(int ticks) { while (ticks-- > 0) s3m_seq_tick(); }

static void test_effects(void)
{
  // Cxx: a row above 0x63 means row 0, not 100
  rows_default(0xFF);
  pat_rows[0][3] = 0x03; pat_rows[0][4] = 0x64;
  seq_setup(1);
  seq_run(1);
  CHECK(s3m_mod.row == 0, "Cxx 0x64 must break to row 0, got %d", (int) s3m_mod.row);
  CHECK(s3m_mod.order == 1, "Cxx order %d", (int) s3m_mod.order);
  pat_rows[0][4] = 0x23;
  seq_setup(1);
  seq_run(1);
  CHECK(s3m_mod.row == 23, "Cxx 0x23 must break to row 23, got %d", (int) s3m_mod.row);

  // Txx tempo (0x14) and Vxx global volume (0x16), both by number
  rows_default(0xFF);
  pat_rows[0][3] = 0x14; pat_rows[0][4] = 0x60;
  seq_setup(1);
  seq_run(1);
  CHECK(s3m_mod.bpm == 96, "T 0x60 -> bpm %d", s3m_mod.bpm);
  CHECK(s3m_mod.samples_per_tick == 1250, "T must reschedule the tick: %u",
        (unsigned) s3m_mod.samples_per_tick);
  pat_rows[0][3] = 0x16; pat_rows[0][4] = 0x20;
  seq_setup(1);
  seq_run(1);
  CHECK(s3m_mod.gvol == 32, "V 0x20 -> gvol %d", s3m_mod.gvol);
  pat_rows[0][4] = 0xFF;                            /* must clamp to 64 */
  seq_setup(1);
  seq_run(1);
  CHECK(s3m_mod.gvol == 64, "V must clamp: %d", s3m_mod.gvol);

  // Mxx channel volume, Nxy channel volume slide
  rows_default(0xFF);
  pat_rows[0][0] = 0x40; pat_rows[0][1] = 1;
  pat_rows[0][3] = 0x0D; pat_rows[0][4] = 0x20;
  seq_setup(1);
  seq_run(1);
  CHECK(s3m_mod.vox[0].chan_vol == 32, "M 0x20 -> chan_vol %d", s3m_mod.vox[0].chan_vol);
  CHECK(s3m_mod.vox[0].vol_out == 32, "M must halve the mixed volume: %d", s3m_mod.vox[0].vol_out);

  // S8x / Xxx / SAx panning on the note
  rows_default(0xFF);
  pat_rows[0][0] = 0x40; pat_rows[0][1] = 1; pat_rows[0][3] = 0x13; pat_rows[0][4] = 0x8A;
  seq_setup(1);
  seq_run(1);
  CHECK(s3m_mod.vox[0].pan == 0xAA, "S8A -> pan %d", s3m_mod.vox[0].pan);
  pat_rows[0][3] = 0x18; pat_rows[0][4] = 0x40;
  seq_setup(1);
  seq_run(1);
  CHECK(s3m_mod.vox[0].pan == 128, "X40 -> centre, got %d", s3m_mod.vox[0].pan);
  pat_rows[0][4] = 0x80;
  seq_setup(1);
  seq_run(1);
  CHECK(s3m_mod.vox[0].pan == 255, "X80 -> right, got %d", s3m_mod.vox[0].pan);
  /* S91 is surround (centre + flag); SAx is a high sample offset, not
     surround (libopenmpt Snd_fx.cpp:5389-5398, 5438-5441). */
  pat_rows[0][3] = 0x13; pat_rows[0][4] = 0x91;
  seq_setup(1);
  seq_run(1);
  CHECK(s3m_mod.vox[0].pan == 128 && s3m_mod.vox[0].surround,
        "S91 surround -> centre + flag");
  pat_rows[0][3] = 0x13; pat_rows[0][4] = 0x90;
  seq_setup(1);
  seq_run(1);
  CHECK(!s3m_mod.vox[0].surround, "S90 surround off");
  pat_rows[0][3] = 0x13; pat_rows[0][4] = 0xA3;
  seq_setup(1);
  seq_run(1);
  CHECK(s3m_mod.vox[0].hi_offset == 3 && !s3m_mod.vox[0].surround,
        "SAx sets the high offset, not surround (%d/%d)",
        s3m_mod.vox[0].hi_offset, s3m_mod.vox[0].surround);

  // a note takes the channel panning (the old code forced 128 here)
  rows_default(0xFF);
  pat_rows[0][0] = 0x40; pat_rows[0][1] = 1;
  seq_setup(1);
  s3m_mod.panning[0] = 0xC0;
  seq_run(1);
  CHECK(s3m_mod.vox[0].pan == 0xC0, "a note must use the channel pan, got %d",
        s3m_mod.vox[0].pan);
  // ... a sample panning overrides it
  s3m_mod.smp[0].pan = 0x11;
  s3m_mod.vox[0].active = 0;
  s3m_mod.vox[0].eff = 0;
  s3m_note_on(&s3m_mod, 0, 0x40, 1, 0);
  CHECK(s3m_mod.vox[0].pan == 0x11, "the sample pan must win, got %d", s3m_mod.vox[0].pan);

  // Oxx sample offset applies to the note of the same cell
  rows_default(0xFF);
  pat_rows[0][0] = 0x40; pat_rows[0][1] = 1; pat_rows[0][3] = 0x0F; pat_rows[0][4] = 0x02;
  seq_setup(1);
  seq_run(1);
  CHECK(s3m_mod.vox[0].pos == ((uint64_t) (2u * 256u << 16) << 16), "O02 -> pos %08x",
        (unsigned) s3m_mod.vox[0].pos);

  // SDx note delay: the note starts on tick x of the row
  rows_default(0xFF);
  pat_rows[0][0] = 0x40; pat_rows[0][1] = 1; pat_rows[0][3] = 0x13; pat_rows[0][4] = 0xD2;
  seq_setup(4);
  s3m_seq_tick();                                   /* tick 0: no note yet */
  CHECK(!s3m_mod.vox[0].active, "SD2 must hold the note at tick 0");
  s3m_seq_tick();                                   /* tick 1 */
  CHECK(!s3m_mod.vox[0].active, "SD2 must hold the note at tick 1");
  s3m_seq_tick();                                   /* tick 2: note on */
  CHECK(s3m_mod.vox[0].active, "SD2 must start the note at tick 2");

  // SEx pattern delay: the row is played twice but decoded once
  rows_default(0xFF);
  pat_rows[0][0] = 0x40; pat_rows[0][1] = 1; pat_rows[0][3] = 0x13; pat_rows[0][4] = 0xE1;
  seq_setup(2);
  s3m_seq_tick();                                   /* row 0, tick 0 */
  CHECK(s3m_mod.row == 0 && s3m_mod.delay_hold == 1, "SE1 must hold the row");
  s3m_seq_tick();                                   /* tick 1 */
  s3m_seq_tick();                                   /* the repeated tick 0 */
  CHECK(s3m_mod.row == 1, "SE1 must advance after the repeat, row %d", (int) s3m_mod.row);

  // SCx note cut silences the note on its tick
  rows_default(0xFF);
  pat_rows[0][0] = 0x40; pat_rows[0][1] = 1; pat_rows[0][3] = 0x13; pat_rows[0][4] = 0xC2;
  seq_setup(4);
  s3m_seq_tick();                                   /* tick 0 */
  CHECK(s3m_mod.vox[0].vol_out > 0, "SC2 must not cut before its tick");
  s3m_seq_tick();                                   /* tick 1 */
  CHECK(s3m_mod.vox[0].vol_out > 0, "SC2 must not cut at tick 1");
  s3m_seq_tick();                                   /* tick 2 */
  CHECK(s3m_mod.vox[0].vol_out == 0, "SC2 must cut at tick 2");

  // SDx with x >= speed never plays: it must not stay armed into a later row
  rows_default(0xFF);
  pat_rows[0][0] = 0x40; pat_rows[0][1] = 1; pat_rows[0][3] = 0x13; pat_rows[0][4] = 0xD6;
  pat_rows[1][3] = 0x01; pat_rows[1][4] = 0x08;     /* A08: 8 ticks in the next row */
  seq_setup(4);
  seq_run(4);                                       /* row 0: ticks 0..3, no note */
  CHECK(!s3m_mod.vox[0].active, "SD6 must not play in a 4-tick row");
  seq_run(7);                                       /* row 1: ticks 0..6 under speed 8 */
  CHECK(!s3m_mod.vox[0].active, "a stale SDx must not fire in the next row");

  // Kxy keeps the vibrato parameters of the last Hxy (its parameter is the slide)
  rows_default(0xFF);
  seq_setup(6);
  {
    s3m_voice_t *v = &s3m_mod.vox[0];
    v->active = 1; v->vol = 64; v->vol_out = 64; v->smp = 0;
    v->vib_speed = 7; v->vib_depth = 3;
    v->eff = 0x0B; v->par = 0x35;                   /* K35: +3 volume, 5 not a depth */
    s3m_mod.tick = 0;
    s3m_tick_effects(&s3m_mod);
    CHECK(v->vib_speed == 7 && v->vib_depth == 3,
          "Kxy must not overwrite the vibrato: %d/%d", v->vib_speed, v->vib_depth);
    s3m_mod.tick = 1;
    s3m_tick_effects(&s3m_mod);
    CHECK(v->vol == 64, "K35 must not slide without a D part");
    v->eff = 0x08; v->par = 0x24;                   /* H24 sets it */
    s3m_mod.tick = 0;
    s3m_tick_effects(&s3m_mod);
    /* reference units: speed = par >> 4, depth = (par & 15) * 4 */
    CHECK(v->vib_speed == 2 && v->vib_depth == 16, "Hxy sets the vibrato: %d/%d",
          v->vib_speed, v->vib_depth);
    v->eff = 0x0B; v->par = 0x35;
    s3m_mod.tick = 0;
    s3m_tick_effects(&s3m_mod);
    CHECK(v->vib_speed == 2 && v->vib_depth == 16,
          "Kxy after Hxy must keep 2/16, got %d/%d", v->vib_speed, v->vib_depth);
  }

  // per-tick effects driven directly: D, I tremor, R tremolo, Q retrig
  rows_default(0xFF);
  seq_setup(6);
  {
    s3m_voice_t *v = &s3m_mod.vox[0];
    v->active = 1; v->vol = 32; v->vol_out = 32; v->smp = 0;
    v->eff = 0x04; v->par = 0x02; v->vol_slide = 0x02;   /* D02: -2 per tick */
    s3m_mod.tick = 0; s3m_mod.old_slides = 0;
    s3m_tick_effects(&s3m_mod);
    CHECK(v->vol == 32, "D02 must not slide on tick 0 for a new ST3: %d", v->vol);
    s3m_mod.tick = 1;
    s3m_tick_effects(&s3m_mod);
    CHECK(v->vol == 30, "D02 tick 1 -> %d", v->vol);
    // old ST3 (3.00 / flags&64) slides on tick 0 too
    v->vol = 32; s3m_mod.tick = 0; s3m_mod.old_slides = 1;
    s3m_tick_effects(&s3m_mod);
    CHECK(v->vol == 30, "D02 tick 0 on an old ST3 -> %d", v->vol);
    s3m_mod.old_slides = 0;

    // Ixy tremor: on x+1, off y+1
    v->eff = 0x09; v->par = 0x12; v->vol = 64; v->trem_pos = 0;
    s3m_mod.tick = 1; s3m_tick_effects(&s3m_mod);
    CHECK(v->vol_out == 64, "tremor on tick 1 (on=2) %d", v->vol_out);
    s3m_mod.tick = 2; s3m_tick_effects(&s3m_mod);
    CHECK(v->vol_out == 64, "tremor on tick 2 (on=2) %d", v->vol_out);
    s3m_mod.tick = 3; s3m_tick_effects(&s3m_mod);
    CHECK(v->vol_out == 0, "tremor off tick 3 %d", v->vol_out);

    // Rxy tremolo: the mixed volume leaves the base value
    v->eff = 0x12; v->par = 0x4F; v->vol = 32; v->trm_pos = 0; v->trm_dep = 15; v->trm_spd = 16;
    s3m_mod.tick = 0; s3m_tick_effects(&s3m_mod);
    CHECK(v->vol_out == 32, "tremolo starts at the base volume %d", v->vol_out);
    s3m_mod.tick = 1; s3m_tick_effects(&s3m_mod);
    s3m_mod.tick = 2; s3m_tick_effects(&s3m_mod);
    CHECK(v->vol_out != 32, "tremolo must move the volume, got %d", v->vol_out);

    // Qxy retrigger: the sample restarts and the volume slides
    v->eff = 0x11; v->par = 0x72; v->retrig_speed = 2; v->retrig_slide = 7;
    v->vol = 64; v->vol_out = 64; v->pos = (uint64_t) (0x00050000u) << 16;
    v->retrig_pos = 1;                 /* tick 0 of the row already ran */
    s3m_mod.tick = 1; s3m_tick_effects(&s3m_mod);
    CHECK(v->pos == ((uint64_t) 0x00050000u << 16), "Q must not retrigger before tick y");
    s3m_mod.tick = 2; s3m_tick_effects(&s3m_mod);
    CHECK(v->pos == 0, "Q02 must restart the sample at tick 2");
    CHECK(v->vol == 32, "Q72 must halve the volume, %d", v->vol);
  }
}

// ---- the loader: ffi=1 signed samples, 16-bit samples, panning table ----
static uint8_t fbuf[0x400];

static void ins_header(uint32_t off, uint32_t data_off, uint32_t bytes,
                       uint8_t flags, uint8_t panb)
{
  memset(fbuf + off, 0, 64);
  fbuf[off + 0] = 1;                                  /* PCM */
  fbuf[off + 13] = (uint8_t) (data_off >> 16 >> 12);  /* memseg high: data_off/16 */
  fbuf[off + 13] = (uint8_t) ((data_off >> 4) >> 16);
  fbuf[off + 14] = (uint8_t) ((data_off >> 4) & 0xFF);
  fbuf[off + 15] = (uint8_t) ((data_off >> 4) >> 8);
  fbuf[off + 16] = (uint8_t) bytes;
  fbuf[off + 17] = (uint8_t) (bytes >> 8);
  fbuf[off + 20] = 0;                                 /* loop start */
  fbuf[off + 24] = (uint8_t) bytes;                   /* loop end */
  fbuf[off + 25] = (uint8_t) (bytes >> 8);
  fbuf[off + 28] = 64;                                /* volume */
  fbuf[off + 29] = panb;
  fbuf[off + 31] = flags;
  fbuf[off + 32] = 0xAB; fbuf[off + 33] = 0x20;       /* c2spd 8363 */
}

static void porta_setup(uint32_t pos, int playing)
{
  seq_setup(1);
  s3m_mod.nsmp = 2;
  s3m_mod.smp[0].data = seq_sample;
  s3m_mod.smp[0].len = 100;
  s3m_mod.smp[0].vol = 64;
  s3m_mod.smp[0].c2spd = 8363;
  s3m_mod.smp[0].flags = 0;
  s3m_mod.smp[0].loop_len = 0;
  s3m_mod.smp[0].pan = -1;
  s3m_mod.smp[1].data = seq_sample + 4096;
  s3m_mod.smp[1].len = 200;
  s3m_mod.smp[1].vol = 32;
  s3m_mod.smp[1].c2spd = 16726;
  s3m_mod.smp[1].flags = 0;
  s3m_mod.smp[1].loop_len = 0;
  s3m_mod.smp[1].pan = -1;
  s3m_voice_t *v = &s3m_mod.vox[0];
  v->smp = playing ? 0 : -1;
  v->active = playing;
  v->pos = (uint64_t) (pos << 16) << 16;
  v->vol = 64;
  v->c2spd = 8363;
  v->finetune = 8;
  v->per = v->per_base = v->per_target = s3m_period_for(0x40, 8363);
  s3m_apply_period(v);
  v->inc_zero = 0;
  v->mute_len = 0;
  v->len_zero = 0;
  v->cut = 0;
  s3m_mod.master_gain = 292;
}

static void test_porta(void)
{
  s3m_voice_t *v = &s3m_mod.vox[0];

  // 1. a live porta with a different sample: early path (:1610); per is not
  //    touched, the volume column wins, the target uses the new c2spd.
  rows_default(0xFF);
  pat_rows[0][0] = 0x40; pat_rows[0][1] = 2; pat_rows[0][2] = 32;
  pat_rows[0][3] = 0x07; pat_rows[0][4] = 0x80;
  porta_setup(20, 1);
  uint32_t per0 = v->per;
  seq_run(1);
  CHECK(v->smp == 0, "early must keep the sample, got %d", v->smp);
  CHECK(v->c2spd == 16726, "early c2spd %u", (unsigned) v->c2spd);
  CHECK(v->vol == 32, "volume column wins, got %d", v->vol);
  CHECK(v->vol_ramp == 0 && v->vol_ramp_start == 0 &&
        v->vol_ramp_tgt == (32 << 8),
        "volume column must start a 17-frame ramp (%d/%d/%d)",
        v->vol_ramp, v->vol_ramp_start, v->vol_ramp_tgt);
  CHECK(v->per == per0, "early must not change per");
  CHECK(v->per_target == s3m_period_for(0x40, 16726), "early target %u",
        (unsigned) v->per_target);
  CHECK(v->mute_len == 0 && !v->len_zero, "early must not mute");

  // 2. SCx made the increment zero: full path; the position is kept and a
  //    position past the new sample's end mutes the voice.
  porta_setup(20, 1);
  v->inc_zero = 1;
  per0 = v->per;
  seq_run(1);
  CHECK(v->smp == 1, "cut porta must swap the sample, got %d", v->smp);
  CHECK(v->c2spd == 16726, "cut porta c2spd %u", (unsigned) v->c2spd);
  CHECK(v->per == per0, "cut porta must not change per");
  CHECK(v->mute_len == 0, "pos 20 < len 200 must not mute");
  CHECK(!v->len_zero, "full path restores the length");
  porta_setup(300, 1);
  v->inc_zero = 1;
  seq_run(1);
  CHECK(v->smp == 1 && v->mute_len == 1 && v->len_zero,
        "pos 300 > len 200 must mute (smp %d mute %d lenz %d)",
        v->smp, v->mute_len, v->len_zero);

  // 3. the voice has no sample (a note without data): sampleChanged is false,
  //    so the porta takes the full path and starts sample B.
  porta_setup(20, 0);
  seq_run(1);
  CHECK(v->smp == 1, "smp=-1 must take the full path, got %d", v->smp);
  CHECK(v->c2spd == 16726, "full path c2spd %u", (unsigned) v->c2spd);

  // 4. a lone instrument with G and no note: the same full path.
  rows_default(0xFF);
  pat_rows[0][0] = 255; pat_rows[0][1] = 2;
  pat_rows[0][3] = 0x07; pat_rows[0][4] = 0x80;
  porta_setup(20, 1);
  per0 = v->per;
  seq_run(1);
  CHECK(v->smp == 1, "lone instrument G must swap, got %d", v->smp);
  CHECK(v->per == per0, "lone instrument G must not change per");

  // 5. a lone instrument B, then a note without an instrument: the note uses B.
  rows_default(0xFF);
  pat_rows[0][0] = 255; pat_rows[0][1] = 2;
  pat_rows[1][0] = 0x40; pat_rows[1][1] = 0;
  porta_setup(20, 1);
  seq_run(2);
  CHECK(v->smp == 1, "note after a lone instrument uses B, got %d", v->smp);
  CHECK(v->c2spd == 16726, "note after a lone instrument c2spd %u",
        (unsigned) v->c2spd);

  // 6. same sample under porta: only the volume is reloaded (path :1736).
  rows_default(0xFF);
  pat_rows[0][0] = 0x40; pat_rows[0][1] = 1; pat_rows[0][2] = 0xFF;
  pat_rows[0][3] = 0x07; pat_rows[0][4] = 0x80;
  porta_setup(20, 1);
  v->vol = 20;
  per0 = v->per;
  uint64_t pos0 = v->pos;
  seq_run(1);
  CHECK(v->smp == 0, "same-sample porta keeps the sample");
  CHECK(v->vol == s3m_mod.smp[0].vol, "same-sample porta reloads volume %d", v->vol);
  CHECK(v->vol_ramp == 0 && v->vol_ramp_tgt == (v->vol << 8),
        "instrument reload must start a 17-frame ramp (%d/%d)",
        v->vol_ramp, v->vol_ramp_tgt);
  CHECK(v->per == per0 && v->pos == pos0, "same-sample porta keeps per/pos");

  // 7. a plain note starts the 17-frame attack.
  rows_default(0xFF);
  pat_rows[0][0] = 0x40; pat_rows[0][1] = 1; pat_rows[0][2] = 0xFF;
  porta_setup(0, 0);
  seq_run(1);
  CHECK(v->vol_cur == 0 && v->vol_ramp == 0 && v->vol_ramp_start == 0,
        "a note start must begin a 17-frame attack (%d/%d)",
        v->vol_cur, v->vol_ramp);

  // 7. natural end of a one-shot sets len_zero; a looped sample does not.
  porta_setup(99, 1);
  v->pos = (uint64_t) (99u << 16) << 16;
  for (int i = 0; i < 400; i++) { int32_t l, r; s3m_mix_frame(&l, &r); }
  CHECK(v->len_zero, "one-shot end must set len_zero");
  porta_setup(99, 1);
  s3m_mod.smp[0].flags = 1;
  s3m_mod.smp[0].loop_start = 0;
  s3m_mod.smp[0].loop_len = 100;
  v->pos = (uint64_t) (99u << 16) << 16;
  for (int i = 0; i < 400; i++) { int32_t l, r; s3m_mix_frame(&l, &r); }
  CHECK(!v->len_zero, "a looped sample must not set len_zero");

  // 8. after the natural end, a lone instrument G on the same sample resets
  //    len_zero (the length comes back) and keeps the position.
  rows_default(0xFF);
  pat_rows[0][0] = 255; pat_rows[0][1] = 1;
  pat_rows[0][3] = 0x07; pat_rows[0][4] = 0x80;
  porta_setup(99, 1);
  v->pos = (uint64_t) (120u << 16) << 16;                 /* past len(A)=100, inside len(B)=200 */
  v->len_zero = 1;
  v->active = 0;
  per0 = v->per;
  seq_run(1);
  CHECK(!v->len_zero, "full path must restore the length");
  CHECK(v->smp == 0 && v->per == per0, "same-sample full path keeps smp/per");
  CHECK(v->pos == ((uint64_t) (120u << 16) << 16), "full path must keep the position");
}

static void test_loader(void)
{
  static uint8_t pcm[256];

  // ffi=1: signed 8-bit samples are folded to the unsigned domain at load
  memset(fbuf, 0, sizeof(fbuf));
  fbuf[0x200] = 0x00; fbuf[0x201] = 0x80; fbuf[0x202] = 0x7F;
  ins_header(0x100, 0x200, 3, 0, 0);
  memset(&s3m_mod, 0, sizeof(s3m_mod));
  s3m_mod.nsmp = 1; s3m_mod.ins_off[0] = 0x10;
  CHECK(s3m_load_samples(fbuf, sizeof(fbuf), &s3m_mod, pcm, sizeof(pcm), 1) == 0,
        "ffi=1 load");
  CHECK(s3m_mod.smp[0].len == 3, "ffi=1 length %u", (unsigned) s3m_mod.smp[0].len);
  CHECK(s3m_mod.smp[0].data[0] == 0x80 && s3m_mod.smp[0].data[1] == 0x00 &&
        s3m_mod.smp[0].data[2] == 0xFF, "ffi=1 signed -> unsigned");

  // ffi=2: an unsigned module is copied unchanged
  memset(pcm, 0, sizeof(pcm));
  memset(&s3m_mod, 0, sizeof(s3m_mod));
  s3m_mod.nsmp = 1; s3m_mod.ins_off[0] = 0x10;
  CHECK(s3m_load_samples(fbuf, sizeof(fbuf), &s3m_mod, pcm, sizeof(pcm), 2) == 0,
        "ffi=2 load");
  CHECK(s3m_mod.smp[0].data[0] == 0x00, "ffi=2 keeps the bytes");

  // a 16-bit sample: the header counts bytes, the loader copies len*2 and
  // stores frames; ffi=2 means unsigned words, folded to signed
  memset(fbuf + 0x200, 0, 64);
  fbuf[0x200] = 0x01; fbuf[0x201] = 0x00;    /* 0x0001 */
  fbuf[0x202] = 0x00; fbuf[0x203] = 0x80;    /* 0x8000 */
  fbuf[0x204] = 0xFF; fbuf[0x205] = 0x7F;    /* 0x7FFF */
  ins_header(0x100, 0x200, 8, 4, 0);
  memset(pcm, 0, sizeof(pcm));
  memset(&s3m_mod, 0, sizeof(s3m_mod));
  s3m_mod.nsmp = 1; s3m_mod.ins_off[0] = 0x10;
  CHECK(s3m_load_samples(fbuf, sizeof(fbuf), &s3m_mod, pcm, sizeof(pcm), 2) == 0,
        "16-bit load");
  CHECK(s3m_mod.smp[0].is16 && s3m_mod.smp[0].len == 4, "16-bit frames %u",
        (unsigned) s3m_mod.smp[0].len);
  {
    const int16_t *w = (const int16_t *) (const void *) s3m_mod.smp[0].data;
    CHECK(w[0] == (int16_t) 0x8001 && w[1] == (int16_t) 0x0000 && w[2] == (int16_t) 0xFFFF,
          "16-bit unsigned -> signed: %04x %04x %04x",
          (unsigned) (uint16_t) w[0], (unsigned) (uint16_t) w[1], (unsigned) (uint16_t) w[2]);
  }
  // ffi=1: 16-bit already signed
  memset(pcm, 0, sizeof(pcm));
  memset(&s3m_mod, 0, sizeof(s3m_mod));
  s3m_mod.nsmp = 1; s3m_mod.ins_off[0] = 0x10;
  CHECK(s3m_load_samples(fbuf, sizeof(fbuf), &s3m_mod, pcm, sizeof(pcm), 1) == 0,
        "16-bit ffi=1 load");
  {
    const int16_t *w = (const int16_t *) (const void *) s3m_mod.smp[0].data;
    CHECK(w[0] == 0x0001 && w[1] == (int16_t) 0x8000, "16-bit ffi=1 untouched");
  }

  // a sample panning byte (bit 0x80 set) enables the sample's own pan
  ins_header(0x100, 0x200, 8, 0, 0x8A);
  memset(pcm, 0, sizeof(pcm));
  memset(&s3m_mod, 0, sizeof(s3m_mod));
  s3m_mod.nsmp = 1; s3m_mod.ins_off[0] = 0x10;
  CHECK(s3m_load_samples(fbuf, sizeof(fbuf), &s3m_mod, pcm, sizeof(pcm), 2) == 0, "pan load");
  CHECK(s3m_mod.smp[0].pan == 0xAA, "sample pan 0x8A -> %d", s3m_mod.smp[0].pan);
  ins_header(0x100, 0x200, 8, 0, 0x00);
  memset(&s3m_mod, 0, sizeof(s3m_mod));
  s3m_mod.nsmp = 1; s3m_mod.ins_off[0] = 0x10;
  s3m_load_samples(fbuf, sizeof(fbuf), &s3m_mod, pcm, sizeof(pcm), 2);
  CHECK(s3m_mod.smp[0].pan == -1, "no sample pan -> the channel panning");

  // the channel pan table: only with dp==0xFC, else the ST3.0x split
  {
    uint8_t h[0x60];
    memset(h, 0, sizeof(h));
    h[0x33] = 0xB0;                                  /* master volume + stereo */
    h[0x40] = 0x00; h[0x41] = 0x08;                  /* channels 0/1 */
    h[0x42] = 0x02; h[0x43] = 0xFF;
    memset(&s3m_mod, 0, sizeof(s3m_mod));
    s3m_init_panning(h, sizeof(h), &s3m_mod);
    CHECK(s3m_mod.panning[0] == 51 && s3m_mod.panning[1] == 204,
          "ST3 split: %d/%d", s3m_mod.panning[0], s3m_mod.panning[1]);
    CHECK(s3m_mod.panning[2] == 51, "bit 3 clear = left");
    CHECK(s3m_mod.panning[3] == 0x80, "a disabled channel is centred");
    h[0x35] = 0xFC;                                  /* the ST3.2 table */
    h[0x40] = 0x2A; h[0x41] = 0x20 | 0x0F; h[0x42] = 0x01;
    memset(&s3m_mod, 0, sizeof(s3m_mod));
    s3m_init_panning(h, sizeof(h), &s3m_mod);
    CHECK(s3m_mod.panning[0] == 0xAA, "dp=FC pan 0xA -> %d", s3m_mod.panning[0]);
    CHECK(s3m_mod.panning[1] == 0xFF, "dp=FC pan 0xF -> %d", s3m_mod.panning[1]);
    CHECK(s3m_mod.panning[2] == 0x80, "dp=FC without 0x20 is centred");
    h[0x33] = 0x40; h[0x35] = 0x00;                  /* a mono ST3 module */
    memset(&s3m_mod, 0, sizeof(s3m_mod));
    s3m_init_panning(h, sizeof(h), &s3m_mod);
    CHECK(s3m_mod.panning[0] == 0x80, "mono -> centre, got %d", s3m_mod.panning[0]);
  }
}

// ---- the soft mixer with a signed 16-bit sample ----
static void test_mix16(void)
{
  static int16_t s16[64];
  for (int i = 0; i < 64; i++) s16[i] = 0x4000;
  reset_fake();
  s3m_mod.chn = 1;
  s3m_mod.smp[0].data = (const uint8_t *) s16;
  s3m_mod.smp[0].len = 64;
  s3m_mod.smp[0].is16 = 1;
  s3m_mod.smp[0].flags = 0;
  s3m_mod.smp[0].vol = 64;
  s3m_voice_t *v = &s3m_mod.vox[0];
  v->smp = 0;
  v->active = 1;
  v->pos = (uint64_t) (0) << 16;
  v->step = (uint64_t) (0x10000u) << 16;
  v->vol = 64;
  v->vol_out = 64;
  v->pan = 128;
  v->vol_cur = 64 << 8;
  v->vol_ramp = -1;                   /* a steady voice, no attack ramp */
  v->end_ramp = 0;
  int32_t l, r;
  s3m_mix_frame(&l, &r);
  // 0x4000 * 64 >> 8 = 4096, centre pan -> 2048, *292 >> 8 = 2336
  CHECK(l == 2336 && r == 2336, "16-bit centre mix %d/%d", (int) l, (int) r);
  v->pan = 0;                                        /* hard left */
  s3m_mix_frame(&l, &r);
  CHECK(l == 4672 && r == 0, "16-bit hard left %d/%d", (int) l, (int) r);
  v->pan = 255;                                      /* hard right */
  s3m_mix_frame(&l, &r);
  CHECK(l < 32 && r > 4640, "16-bit hard right %d/%d", (int) l, (int) r);
}

int main(void)
{
  // A CPU stall must not leave the position model behind the mixer (see the
  // XM driver's test): the next note would seek the mixer backwards.
  {
    reset_fake();
    s3m_hw_frames = 960;
    s3m_hw_frames_seen = 0;
    MIX_FRAMES = 30000;
    CHECK(s3m_hw_played() == 30000, "stall delta not consumed");
    CHECK(s3m_hw_frames_seen == 30000, "frames_seen %u after a stall", s3m_hw_frames_seen);
    MIX_FRAMES = 30960;
    CHECK(s3m_hw_played() == 960, "nominal delta wrong");
  }
  s3m_mod.gvol = 64;
  s3m_mod.master_gain = 292;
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
    v->pos = (uint64_t) (0x12345678u) << 16;
    v->step = (uint64_t) (0x1234u) << 16;
    v->vol = 64;
    v->vol_out = 64;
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
    v->vol_out = 32;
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
    v->pos = (uint64_t) (0x40000u) << 16; v->step = (uint64_t) (0x10000u) << 16;
    v->vol = 64; v->vol_out = 64; v->pan = 128;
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

    // a signed 16-bit sample already is the int16 stream the RTL plays: no copy
    setup_module();
    s3m_mod.smp[0].flags = 4;
    s3m_mod.smp[0].is16 = 1;
    s3m_mod.smp[0].len = 16;
    CHECK(compat() == 1, "16-bit must play on the mixer, r%u", s3m_hw_reason);
    CHECK(s3m_mod.smp[0].hw_data == (const int16_t *) s3m_mod.smp[0].data,
          "16-bit hw_data is the sample itself");
    CHECK(s3m_mod.smp[0].hw_shift == 0, "16-bit shift 0, got %u", s3m_mod.smp[0].hw_shift);

    // ... but it cannot be decimated in place: over 65535 frames falls back
    setup_module();
    s3m_mod.smp[0].flags = 4;
    s3m_mod.smp[0].is16 = 1;
    s3m_mod.smp[0].len = 70000;
    CHECK(compat() == 0 && s3m_hw_reason == 1, "r1 long 16-bit=%u", s3m_hw_reason);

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
      v->pos = (uint64_t) (0) << 16;
      v->step = (uint64_t) (0x10000u) << 16;
      v->vol = 64;
      v->vol_out = 64;
      v->pan = 128;
      v->vol_cur = 64 << 8;
      v->vol_ramp = -1;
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
      v->vol_out = 64;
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

    // ---- the sequencer: effect numbers, panning, delays, cuts ----
    test_effects();
    test_porta();
    test_loader();
    test_mix16();
  }

  printf("s3m_hw_test: %d errors\n", errors);
  return errors ? 1 : 0;
}
