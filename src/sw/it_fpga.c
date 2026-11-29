// Full IT parser/replayer, using fastmix. MikMod remains available as the old path in fmt_it.
#include <string.h>
#ifdef HOST
#include <stdio.h>
#endif
#include <stdio.h>
#include "it_fpga.h"
#include "it/it_parser.h"
#include "it/it_player.h"
#include "mmio.h"
#include "audio.h"
#include "mixer.h"
#include "player_info.h"
#include "src.h"
#include "resample.h"

#define IT_META_BYTES (64u * 1024u)
#define IT_OUT_CHUNK  64
#define IT_OUT_MAX    512
#define IT_RING_SIZE  1024
#define IT_RING_LOW   512

static uint8_t it_meta[IT_META_BYTES];
static it_module_t it_mod;
static it_player_t it_pl;
static uint8_t *it_file;
static uint32_t it_file_size, it_file_used;
static int it_active, it_ended, it_paused;
static int it_volume = 64;
static char it_err[48];
static int16_t it_out[IT_OUT_CHUNK * 2];
static uint32_t it_mixrate;
static uint32_t it_elapsed_rem;
static it_player_cfg_t it_cfg;
static uint16_t it_note_gen[FMT_CHANNELS];
static rs_t rs;
static int16_t it_rb[IT_RING_SIZE * 2];  /* ring buffer of 48 kHz output frames */
static int it_rb_wr;                      /* write position in ring buffer */
static int it_rb_n;                       /* number of frames in ring buffer */

/* Minimal unsigned formatter: avoids pulling the whole printf machinery into the
 * firmware (it is linked on every page and was hurting the I-cache). */
static char *dbg_u(char *q, uint32_t v)
{
  char t[10];
  int n = 0;
  if (!v) { *q++ = '0'; return q; }
  while (v) { t[n++] = (char) ('0' + (v % 10u)); v /= 10u; }
  while (n) *q++ = t[--n];
  return q;
}

static char it_dbg[64];
static uint32_t it_dbg_us, it_dbg_cycles, it_dbg_pcycles, it_dbg_ocycles, it_dbg_cps;
static int it_dbg_voices, it_dbg_alloc;

/* ------------------------------------------------------------------ hardware mixer (IT_HW_MIX)
 *
 * Build flag (sw/Makefile: `make HW_MIX=1`; the bitstream needs HW_MIXER=1 too):
 * the FPGA mixes the 16-bit IT voices and the CPU only runs the sequencer.
 * Every tracker tick the driver
 *   - advances the software positions by the frames the tick plays (the FPGA
 *     advances its own position per 48 kHz frame, so both stay in step),
 *   - runs it_player_tick() (envelopes, effects, NNA, gain targets),
 *   - builds the 8 state words of every voice and commits only the words that
 *     changed (MMIO 0xE0/0xE4/0xEC), one commit per engine-idle window,
 *   - tells the mixer how many frames the tick lasts (word 5 ramp_len is 6 bits,
 *     so a 960-frame volume ramp becomes a 63-frame one).
 *
 * Mapping: the replayer hard-limits itself to MAX_VOICES=20 (it_player.c), so
 * all voices fit in the mixer's 32 slots; voice i uses slot i. There is no
 * software mixing next to the FPGA (one writer in the shared FIFO).
 *
 * A module falls back to fastmix as a whole (no mixed mode) unless every sample
 * it uses is HW-compatible: 16-bit, PCM inside the SDRAM window, even byte
 * address, length/loop <= 65535 (the RTL state words are 16-bit) and no
 * ping-pong loop (the RTL only walks forward). 8-bit modules, ping-pong
 * modules and long samples therefore keep the old path, and so does every
 * build with HW_MIX=0 (A/B).
 *
 * IRQ: the service is polled (the firmware has no ISR); 0xB4 is programmed to
 * the 48 kHz tick divided by 960 (the 50 Hz tracker hint) and its pending bit is
 * read and cleared on every service call. The exact tick schedule comes from
 * R_US and the replayer's tick length (BPM changes), the IRQ only bounds the
 * polling latency. Other formats never touch 0xB4/0xB8.
 */
#ifndef IT_HW_MIX
#define IT_HW_MIX 0
#endif

#if IT_HW_MIX
#define IT_HW_VOICES 32
#define IT_HW_RAMP   63          /* ramp_len of word 5 is 6 bits              */
#define IT_HW_POLL   1024        /* commit-pending poll bound (one per word)  */

static int      it_hw;                      /* this song runs on the mixer     */
static uint8_t  it_hw_reason;               /* why use_hw is 0 (diagnostics)   */
static int      it_hw_ready;                /* mixer programmed and enabled    */
static uint32_t it_hw_shadow[IT_HW_VOICES][8];
static uint8_t  it_hw_have[IT_HW_VOICES];   /* bit k: word k is really there   */
static uint8_t  it_hw_act[IT_HW_VOICES];    /* last committed active bit       */
static uint8_t  it_hw_seek[IT_HW_VOICES];   /* position was set by a note/effect */
static uint8_t  it_hw_dir[IT_HW_VOICES];    /* ping-pong direction sent to the RTL */
static uint8_t  it_hw_pp[IT_HW_VOICES];     /* ping-pong flag sent to the RTL     */
static uint16_t it_hw_gen[IT_HW_VOICES];    /* voice_start generation (retrigger) */
static uint16_t it_hw_gl[IT_HW_VOICES], it_hw_gr[IT_HW_VOICES];  /* Q7.8     */
static uint32_t it_hw_next_us, it_hw_last_us, it_hw_elapsed_us;
static uint64_t it_hw_frac_us;
static uint32_t it_hw_frac16;               /* Q16 remainder of a tick length  */
static uint32_t it_hw_frames;               /* frames of the tick being played */
static int      it_hw_tick_open;
static uint16_t it_hw_commits;              /* words committed in the last tick */

/* Let the engine finish the frame it is in. Clearing MIX_CTRL while the core
   sits in S_OUT removes out_ready and the core would wait there forever: the
   next song could neither commit state nor run the wipe scan. */
static int it_hw_wait_idle(void)
{
  /* the FIFO holds 8192 frames (~170 ms at 48 kHz): if S_OUT waits for room,
     the engine can stay busy longer than a few milliseconds */
  for (int i = 0; i < 2000000; i++)
    if (!(MIX_STATUS & 1u)) return 1;
  return 0;
}

static void it_hw_wait_clear(void)
{
  /* the RTL scan clears word 4 of every voice; bit 7 of the status says it runs */
  for (int i = 0; i < 4096; i++)
    if (!(MIX_STATUS & 0x80u)) return;
}

static void it_hw_commit_word(int voice, int word, uint32_t val)
{
  int guard = IT_HW_POLL;
  MIX_IDX = (uint32_t)(voice * 8 + word);
  MIX_DATA = val;
  MIX_COMMIT = 1;
  while ((MIX_COMMIT & 1u) && --guard) { }
  if (guard) {
    it_hw_shadow[voice][word] = val;
    it_hw_have[voice] |= (uint8_t)(1u << word);
    it_hw_commits++;
  } else {
    it_hw_have[voice] = 0;           /* the mixer did not take it: resend */
  }
}

/* the sample address of a voice in SDRAM, in 16-bit samples (word 7, 24 bits) */
static uint32_t it_hw_base(const fm_voice_t *f)
{
  uintptr_t a = (uintptr_t)f->data;
  if (!a || a < SDRAM_BASE || a >= SDRAM_BASE + SDRAM_FILE_MAX) return 0;
  return (uint32_t)((a - SDRAM_BASE) >> 1) & 0xFFFFFFu;
}

/* ping-pong is a loop mode; direction is the sign of step in the RTL */
static int it_hw_pp_of(const fm_voice_t *f)
{
  uint32_t len = f->length, ls = f->loop_start, le = f->loop_end;
  if (len > 0xFFFFu) len = 0xFFFFu;
  if (le > len) le = len;
  return (f->flags & FM_LOOP) && le > ls && (f->flags & FM_PINGPONG);
}

/* desired 8 state words of one voice, exactly in the mixer's format */
static void it_hw_build(int i, uint32_t *w)
{
  fm_voice_t *f = &it_pl.fm[i];
  int active = (f->flags & FM_ACTIVE) && f->data;
  uint32_t len = f->length, ls = f->loop_start, le = f->loop_end;
  int loop, pp, vol, pan, ramp, rl = 0;
  int32_t tl, tr, cur_l, cur_r, dl = 0, dr = 0;
  uint32_t tl8, tr8;

  if (len > 0xFFFFu) len = 0xFFFFu;
  if (le > len) le = len;
  loop = (f->flags & FM_LOOP) && le > ls;
  /* ping-pong is a loop mode: the RTL reflects at both loop bounds */
  pp = loop && (f->flags & FM_PINGPONG);
  /* fastmix gain formula, then the mixer's Q7.8 storage (gain >> 1) */
  vol = f->volume; pan = f->pan;
  if (vol < 0) vol = 0; else if (vol > 256) vol = 256;
  if (pan < -128) pan = -128; else if (pan > 127) pan = 127;
  tl = ((vol * (127 - pan) * 257 + 32768) >> 16) << 8;
  tr = ((vol * (pan + 128) * 257 + 32768) >> 16) << 8;
  /* the software path scales the mixed frame by it_volume/64 after mixing; the
     HW path has no post-mix volume, so the master volume goes into the gains
     (the next tick re-commits them, a ramp makes it click-free) */
  tl = tl * it_volume / 64;
  tr = tr * it_volume / 64;
  tl8 = (uint32_t)(tl >> 1);
  tr8 = (uint32_t)(tr >> 1);

  /* the current gain is the previous target: a 63-frame ramp always completes
     inside a tick, so the mixer has already snapped to word 6 */
  cur_l = it_hw_act[i] ? (int32_t)it_hw_gl[i] : 0;
  cur_r = it_hw_act[i] ? (int32_t)it_hw_gr[i] : 0;

  ramp = f->ramp;
  if (ramp > IT_HW_RAMP) ramp = IT_HW_RAMP;
  if (it_hw_frames && ramp > (int)it_hw_frames) ramp = (int)it_hw_frames;
  if (ramp < 1) ramp = 1;
  if (tl8 != (uint32_t)cur_l || tr8 != (uint32_t)cur_r) {
    dl = ((int32_t)tl8 - cur_l) / ramp;
    dr = ((int32_t)tr8 - cur_r) / ramp;
    rl = ramp;
  }
  it_hw_gl[i] = (uint16_t)tl8;
  it_hw_gr[i] = (uint16_t)tr8;

  /* the FPGA owns the running position (it writes it back every frame): send
     word 0 only when the sequencer really moved it (a note or a position
     effect). Sending the nominally advanced position every tick made the FPGA
     jump by however many frames the commit was late, i.e. a click per tick. */
  w[0] = it_hw_seek[i] ? (((f->pos & 0xFFFFu) << 16) | (f->frac & 0xFFFFu))
                       : it_hw_shadow[i][0];
  /* the RTL keeps the direction in the sign of step; fastmix has f->dir */
  {
    int32_t st = (int32_t)f->step;
    if (pp && f->dir) st = -st;
    w[1] = (uint32_t)st;
  }
  w[2] = ((uint32_t)(cur_r & 0xFFFF) << 16) | (uint32_t)(cur_l & 0xFFFF);
  w[3] = (le << 16) | ls;
  w[4] = (len << 16) | (active ? 1u : 0u) | (loop ? 4u : 0u) | (pp ? 16u : 0u);
  w[5] = ((uint32_t)(rl & 0x3F) << 26) |
         ((uint32_t)(dr & 0x1FFF) << 13) | (uint32_t)(dl & 0x1FFF);
  w[6] = (tl8 << 16) | tr8;
  w[7] = it_hw_base(f);
}

/* commit only the changed words; a new voice is written inactive-last, a dying
   voice is muted first, so no frame mixes two half-updated voices */
static void it_hw_commit_voice(int i, const uint32_t *w)
{
  int now = (w[4] & 1u) != 0;
  int have4 = (it_hw_have[i] >> 4) & 1;
  int need4 = !have4 || it_hw_shadow[i][4] != w[4];
  int k;

  if (!now) {
    if (need4) it_hw_commit_word(i, 4, w[4]);
    return;
  }
  for (k = 0; k < 8; k++) {
    if (k == 4) continue;
    if (!(it_hw_have[i] & (1u << k)) || it_hw_shadow[i][k] != w[k])
      it_hw_commit_word(i, k, w[k]);
  }
  if (need4) it_hw_commit_word(i, 4, w[4]);
}

static void it_hw_commit(void)
{
  uint32_t w[8];
  int total = 0, pass;
  for (pass = 0; pass < 2; pass++) {
    it_hw_commits = 0;
    for (int i = 0; i < IT_HW_VOICES; i++) {
      it_hw_build(i, w);
      it_hw_commit_voice(i, w);
      it_hw_act[i] = (uint8_t)(w[4] & 1u);
    }
    total += it_hw_commits;
    /* the mixer's commit slot can lose a word when a new commit arrives while
       the previous one is pending. A lost word leaves a voice half-programmed
       (silent), and its shadow says it is there, so it is never resent. Clear
       the sticky bit and re-commit every word once. */
    if (!(MIX_STATUS & 8u)) break;
    MIX_ENGINE = 1;
    for (int i = 0; i < IT_HW_VOICES; i++) it_hw_have[i] = 0;
  }
  it_hw_commits = (uint16_t)(total > 0xFFFF ? 0xFFFF : total);
}

/* one tracker tick: close the previous one, run the sequencer, commit, schedule */
static void it_hw_tick(void)
{
  int i, frames;
  uint32_t q;
  uint32_t ppos[IT_HW_VOICES], pfrac[IT_HW_VOICES];

  if (it_hw_tick_open) {
    for (i = 0; i < it_pl.nv_hi; i++)
      if (it_pl.fm[i].flags & FM_ACTIVE)
        fm_voice_advance(&it_pl.fm[i], (int)it_hw_frames);
  }
  /* remember where the nominal advance left every voice: a difference after
     the tick means the sequencer seeked (a new note or a position effect) */
  for (i = 0; i < IT_HW_VOICES; i++) {
    ppos[i] = it_pl.fm[i].pos;
    pfrac[i] = it_pl.fm[i].frac;
  }
  it_player_tick(&it_pl);
  for (i = 0; i < IT_HW_VOICES; i++) {
    int act = (it_pl.fm[i].flags & FM_ACTIVE) != 0;
    int pp = it_hw_pp_of(&it_pl.fm[i]);
    int dir = it_pl.fm[i].dir ? 1 : 0;
    it_hw_seek[i] = (it_pl.fm[i].pos != ppos[i]) ||
                    (it_pl.fm[i].frac != pfrac[i]) ||
                    (act && !it_hw_act[i]);      /* a note started: pos counts */
    /* a retrigger at the same pos (offset 0 on a voice already at 0) is still
       a new note: the generation counter catches it */
    if (it_pl.vox[i].gen != it_hw_gen[i]) {
      it_hw_gen[i] = it_pl.vox[i].gen;
      it_hw_seek[i] = 1;
    }
    /* the direction is the sign of step: a change must be committed even if the
       step value itself is unchanged (the RTL may hold the reflected -step) */
    if (pp != it_hw_pp[i] || dir != it_hw_dir[i]) {
      it_hw_have[i] &= (uint8_t)~(1u << 1);
      it_hw_dir[i] = (uint8_t)dir;
      it_hw_pp[i] = (uint8_t)pp;
    }
    /* a seek re-commits all words: after a ping-pong reflection the RTL holds
       a negated step, and a new note must start forward even if the step value
       itself did not change */
    if (it_hw_seek[i]) it_hw_have[i] = 0;
  }

  /* the reference's tick length is an integer number of frames (classic tempo
     mode truncates: 48000*5/(tempo*2)), so no fraction accumulates here */
  frames = (int)it_pl.tick_len;
  if (frames < 1) frames = 1;
  it_hw_frames = (uint32_t)frames;
  it_hw_tick_open = 1;

  it_hw_commit();

  /* the FPGA consumed the ramp inside this tick (63 frames << 960): the
     replayer must see "ramp done", or a DYING voice would never be freed;
     cur_l/cur_r become the Q16 target, as fastmix would leave them */
  for (i = 0; i < IT_HW_VOICES; i++) {
    it_pl.fm[i].ramp = 0;
    it_pl.fm[i].cur_l = (int32_t)it_hw_gl[i] << 1;
    it_pl.fm[i].cur_r = (int32_t)it_hw_gr[i] << 1;
  }

  it_hw_frac_us += (uint64_t)frames * 1000000u;
  it_hw_next_us += (uint32_t)(it_hw_frac_us / 48000u);
  it_hw_frac_us %= 48000u;
}

/* probe: does this bitstream have the mixer window? (HW_MIXER=0 ignores 0xF0) */
static int it_hw_probe(void)
{
  int ok;
  it_hw_wait_clear();
  MIX_CTRL = 1;
  ok = (MIX_CTRL & 1u) != 0;
  MIX_CTRL = 0;
  it_hw_wait_clear();
  return ok;
}

/* mute, wipe the voice table from the driver side, enable, arm the tick IRQ */
static void it_hw_setup(void)
{
  int v;
  /* MIX_CTRL bit 1: reset the core, cache and arbiter before a new song. A
     mute alone does not reset an FSM stuck in S_OUT (no out_ready), and the
     next song could neither commit state nor run the wipe scan. */
  MIX_CTRL = 2;
  {
    uint32_t t0 = R_US;
    while ((uint32_t) (R_US - t0) < 1000u) { }   /* the reset pulse is 16 clocks */
  }
  MIX_CTRL = 0;
  it_hw_wait_clear();
  MIX_ENGINE = 1;                        /* clear frames/dropped/sticky bits   */
  for (v = 0; v < IT_HW_VOICES; v++) {
    it_hw_have[v] = 0;
    it_hw_act[v] = 0;
    it_hw_seek[v] = 0;
    it_hw_dir[v] = it_hw_pp[v] = 0;
    it_hw_gen[v] = 0;
    it_hw_gl[v] = it_hw_gr[v] = 0;
    for (int k = 0; k < 8; k++) it_hw_shadow[v][k] = 0;
    /* no word 4 commit here: MIX_CTRL 0 armed the RTL scan, which already
       wipes every active bit; 32 extra commits only made the slot collide */
  }
  it_hw_ready = 1;
  MIX_CTRL = 1;
  R_IRQ_STAT = 1;                        /* drop a stale pending flag          */
  R_IRQ_CTRL = (960u << 8) | 1u;         /* 48 kHz / 960 = the 50 Hz hint      */
}

static void it_hw_stop(void)
{
  if (!it_hw_ready) return;
  it_hw_ready = 0;
  MIX_CTRL = 0;                          /* mute; the next setup resets the core */
  R_IRQ_CTRL = 0;
  R_IRQ_STAT = 1;
}

/* 8-bit samples are expanded to signed 16-bit in the load arena: (int8 << 8)
   is exactly what fastmix computes when it scales an 8-bit sample by a Q16
   gain, so the sound is the same and the RTL stays 16-bit only. */
static size_t it_exp8_need(const it_module_t *m)
{
  size_t extra = 0;
  int i;
  for (i = 0; i < m->smpnum; i++) {
    const it_sample_t *s = &m->smp[i];
    if (!s->pcm || s->bits != 8 || !s->length) continue;
    extra += ((size_t)s->length * 2u + 7u) & ~(size_t)7u;
    if (s->channels == 2 && s->pcm_r)
      extra += ((size_t)s->length * 2u + 7u) & ~(size_t)7u;
  }
  return extra;
}

static int16_t *it_exp8_alloc(it_arena_t *a, uint32_t len, const void *src)
{
  uintptr_t cur = (uintptr_t)a->base + a->used;
  uintptr_t al = (cur + 7u) & ~(uintptr_t)7u;
  int16_t *dst = (int16_t *)al;
  const int8_t *p = (const int8_t *)src;
  uint32_t i;
  if ((size_t)(al - (uintptr_t)a->base) + (size_t)len * 2u > a->size) return NULL;
  for (i = 0; i < len; i++) dst[i] = (int16_t)((int)p[i] << 8);
  a->used = (size_t)(al - (uintptr_t)a->base) + (size_t)len * 2u;
  return dst;
}

static int it_hw_expand8(it_module_t *m, it_arena_t *pcm)
{
  size_t need = it_exp8_need(m);
  int i;
  if (!need) return 1;
  if (pcm->used + need > pcm->size) return 0;
  for (i = 0; i < m->smpnum; i++) {
    it_sample_t *s = &m->smp[i];
    int16_t *l, *r;
    if (!s->pcm || s->bits != 8 || !s->length) continue;
    l = it_exp8_alloc(pcm, s->length, s->pcm);
    if (!l) return 0;
    r = NULL;
    if (s->channels == 2 && s->pcm_r) {
      r = it_exp8_alloc(pcm, s->length, s->pcm_r);
      if (!r) return 0;
    }
    s->pcm = l;
    s->pcm_r = r;
    s->bits = 16;
  }
  return 1;
}

/* is the whole module playable by the FPGA mixer? (all-or-nothing fallback)
   the reason code is shown in the debug line: 1 bits, 2 channels, 3 length,
   4 address, 5 boundary */
static int it_hw_compatible(const it_module_t *m)
{
  int i;
  it_hw_reason = 0;
  for (i = 0; i < m->smpnum; i++) {
    const it_sample_t *s = &m->smp[i];
    uintptr_t a;
    if (!s->pcm || !s->length) continue;
    if (s->bits != 16) { it_hw_reason = 1; return 0; }
    if (s->channels != 1) { it_hw_reason = 2; return 0; }
    if (s->length > 0xFFFFu) { it_hw_reason = 3; return 0; }
    a = (uintptr_t)s->pcm;
    if ((a & 1u) || a < SDRAM_BASE) { it_hw_reason = 4; return 0; }
    /* base + length must stay inside the 24-bit sample address space (the top
       boundary is reserved: base+len would wrap to 0, i.e. "no limit") */
    if (a + (uintptr_t)s->length * 2u >= SDRAM_BASE + SDRAM_FILE_MAX) { it_hw_reason = 5; return 0; }
  }
  return 1;
}

static void it_hw_service(void)
{
  uint32_t now = R_US;
  int guard = 0;

  if (R_IRQ_STAT & 1u) R_IRQ_STAT = 1;   /* the 0xB4 tick hint, polled       */
  it_hw_elapsed_us += now - it_hw_last_us;
  it_hw_last_us = now;
  while ((int32_t)(now - it_hw_next_us) >= 0 && guard++ < 8) {
    it_hw_tick();
    if (it_pl.finished) break;
  }

  /* The level/peak come from the analysis block rendered in it_fpga_audio()
     (it_hw_analysis). The old "loudest out_vol << 7" estimate pinned the meter
     at full scale whenever any voice played, so it never rose or fell. */
  info_track_ms(it_hw_elapsed_us / 1000u, info_total_ms());
}

static void it_hw_pause(int on)
{
  if (!it_hw || !it_hw_ready) return;
  if (on) {
    MIX_CTRL = 1;
    it_hw_wait_idle();
    MIX_CTRL = 0;
  } else {
    int v, k;
    it_hw_wait_clear();
    for (v = 0; v < IT_HW_VOICES; v++) {
      it_hw_have[v] = 0;
      it_hw_act[v] = 0;
      it_hw_seek[v] = 1;                 /* resume where the mixer stopped */
      it_hw_dir[v] = it_pl.fm[v].dir ? 1 : 0;
      it_hw_pp[v] = (uint8_t)it_hw_pp_of(&it_pl.fm[v]);
      it_hw_gl[v] = it_hw_gr[v] = 0;
      for (k = 0; k < 8; k++) it_hw_shadow[v][k] = 0;
    }
    it_hw_tick_open = 0;
    it_hw_frac16 = 0;
    it_hw_frac_us = 0;
    it_hw_next_us = R_US;
    it_hw_last_us = R_US;
    MIX_CTRL = 1;
    it_hw_commit();                     /* full state again (have[] is 0)    */
  }
}
#endif /* IT_HW_MIX */


static void it_error(const char *s) {
  int i = 0;
  for (; s && s[i] && i < (int) sizeof(it_err) - 1; i++) it_err[i] = s[i];
  it_err[i] = 0;
}

static void it_release(void) {
#if IT_HW_MIX
  it_hw_stop();                    /* mute the FPGA mixer and arm its scan */
  it_hw = 0;
  it_hw_ready = 0;
#endif
  it_active = it_ended = it_paused = 0;
  it_file = 0;
  it_file_size = it_file_used = 0;
  info_audio_reset();
  memset(it_note_gen, 0, sizeof(it_note_gen));
  memset(&rs, 0, sizeof(rs));
  it_rb_wr = 0;
  it_rb_n = 0;
  it_dbg[0] = 0;
  it_dbg_us = it_dbg_cycles = it_dbg_pcycles = it_dbg_ocycles = it_dbg_cps = 0;
  it_dbg_voices = it_dbg_alloc = 0;
}

/* Walk the song once without mixing: run ticks until the end or until an order repeats
 * (a real loop). This gives the true length in ms instead of "orders / total orders",
 * which made the progress bar jump when the song uses order jumps. */
static int it_len_loop;   /* the probe stopped on a repeated order: the song loops */

static uint32_t it_probe_duration(it_player_t *p, uint32_t rate)
{
  uint8_t seen[32];
  uint64_t frames = 0;
  int guard = 0, last = -1;

  if (!rate) rate = 48000;
  memset(seen, 0, sizeof(seen));
  /* Runs on the player state itself; the caller re-initialises it afterwards.
   * A separate copy cost 13 KB of bss and shifted the hot data in the D-cache. */
  while (!p->finished && guard++ < 60000) {
    int o = p->ord;
    if (o != last) {                       /* an order spans many ticks */
      if (o >= 0 && o < 256) {
        uint8_t bit = (uint8_t) (1u << (o & 7));
        if (seen[o >> 3] & bit) { it_len_loop = 1; break; }  /* a repeated order: the song loops */
        seen[o >> 3] |= bit;
      }
      last = o;
    }
    it_player_tick(p);
    frames += it_player_tick_frames(p);
  }
  return (uint32_t) (frames * 1000ull / rate);
}

int it_fpga_start(const play_src_t *src, uint32_t size, play_progress_t progress) {
  it_release();
  if (!src || !size) { it_error("empty IT"); return -1; }
  if (size > SDRAM_FILE_MAX) { it_error("IT over 32 MB"); return -1; }

  uint8_t *buf;
  if (src->f) {
    uint32_t t0 = R_US;
    while (!(R_SDRAM & 1)) {
      if ((uint32_t)(R_US - t0) > 200000u) { it_error("SDRAM not ready"); return -1; }
    }
    buf = (uint8_t *) SDRAM_BASE;
    uint32_t off = 0;
    while (off < size) {
      uint32_t n = size - off;
      if (n > 4096) n = 4096;
      UINT got = 0;
      if (src_read((play_src_t *) src, off, buf + off, n, &got) != 0 || got == 0) {
        it_error("read error"); return -1;
      }
      off += got;
      if (progress && ((off >> 15) != ((off - got) >> 15) || off == size)) progress(off, size);
    }
  } else {
    buf = (uint8_t *) src->mem;
  }
  it_file = buf;
  it_file_size = size;
  it_file_used = buf == (uint8_t *) SDRAM_BASE ? ((size + 15u) & ~15u) : 0;

  uint8_t *pcm_base = (uint8_t *) SDRAM_BASE + it_file_used;
  uint32_t pcm_size = SDRAM_FILE_MAX - it_file_used;
  it_arena_t meta, pcm;
  it_arena_init(&meta, it_meta, sizeof(it_meta));
  it_arena_init(&pcm, pcm_base, pcm_size);

  it_diag_t diag;
  int rc = it_load(buf, size, &meta, &pcm, IT_LOAD_NOZEROCOPY, &diag, &it_mod);
  if (rc != IT_OK) { it_error(it_err_str(rc)); return -1; }
  info_mem((uint32_t) (uintptr_t) buf, size,
           (uint32_t) (uintptr_t) pcm_base, (uint32_t) pcm.used);

  #define IT_CH_LIMIT 64

  it_player_cfg_t cfg;
  it_player_cfg_default(&cfg);
#if IT_HW_MIX
  it_hw_expand8(&it_mod, &pcm);         /* no-op unless an 8-bit sample exists */
  int use_hw = it_hw_compatible(&it_mod);
  if (use_hw && !it_hw_probe()) { it_hw_reason = 6; use_hw = 0; }
#else
  int use_hw = 0;
#endif
  /* the FPGA mixer is a 48 kHz engine; the software path keeps the old rule
     (24 kHz + nearest above 16 channels, to halve its CPU load).  The host
     harness always renders at 48 kHz so that it can be compared with
     libopenmpt sample for sample. */
#ifdef HOST
  uint32_t rate = 48000;
#else
  uint32_t rate = (use_hw || it_mod.used_channels <= 16) ? 48000 : 24000;
#endif
  it_mixrate = rate;
  cfg.mixrate = rate;
  cfg.flags = (rate < 48000) ? IT_CFG_NEAREST : 0;
  /* The reference pre-amps by min(mv, 128) (Load_it.cpp:545: m_nSamplePreAmp),
     and our Q8 trim is linear in it: out_gain = 2 * mv, 256 = 1.0 at mv = 128.
     Measured on the harness: the level matches the reference within 0.3 % for
     mv = 32..128. */
  {
    int mv = it_mod.mv;
    if (mv > 128) mv = 128;
    if (mv < 0) mv = 0;
    if (it_mod.beh.preamp_original) {
      /* MixLevels::Original (Load_it.cpp:1003), the mode used for files made by
         ModPlug/OpenMPT themselves.  The reference then applies the global
         pre-amp, which is attenuated with the channel count:
           nMasterVol = ((128*mv)/64) << 7 / PreAmpTable[clamp(nch,1,31)/2]
           realvol    = nRealVolume * nMasterVol / 128 / 16   (MIXING_ATTENUATION)
         against Compatible's mv/512, i.e. 64/PreAmpTable[..] of the Compatible
         gain.  Measured on En-trance.it (22 channels): 64/172 = 0.372, which is
         exactly the 8.6 dB the reference was quieter by. */
      static const uint8_t preamp_tab[16] = {
        0x60, 0x60, 0x60, 0x70, 0x80, 0x88, 0x90, 0x98,
        0xA0, 0xA4, 0xA8, 0xAC, 0xB0, 0xB4, 0xB8, 0xBC
      };
      int nch = it_mod.used_channels;
      if (nch < 1) nch = 1;
      if (nch > 31) nch = 31;
      cfg.out_gain = 128 * mv / preamp_tab[nch / 2];
    } else {
      cfg.out_gain = 2 * mv;
    }
  }
#ifdef HOST
  fprintf(stderr, "GAIN preamp_orig=%d nch=%u mv=%u out_gain=%d\n",
          it_mod.beh.preamp_original, (unsigned)it_mod.used_channels,
          (unsigned)it_mod.mv, cfg.out_gain);
#endif
  it_cfg = cfg;
  it_player_init(&it_pl, &it_mod, &it_cfg);
  it_len_loop = 0;
  info_track_ms(0, it_probe_duration(&it_pl, it_mixrate));
  it_player_init(&it_pl, &it_mod, &it_cfg);   /* undo the probe */
  it_elapsed_rem = 0;
#if IT_HW_MIX
  it_hw = use_hw;
  if (it_hw) {
    /* mute -> wipe -> enable -> first tick (row 0) and the first full commit */
    it_hw_setup();
    it_hw_elapsed_us = 0;
    it_hw_last_us = R_US;
    it_hw_next_us = R_US;
    it_hw_frac_us = 0;
    it_hw_frac16 = 0;
    it_hw_tick_open = 0;
    it_hw_frames = 1;
    it_hw_tick();
  }
  if (!it_hw)
#endif
  {
    fm_reset();
    fm_set_max_mixed(32);
    rs_init(&rs, it_mixrate);
  }

  it_active = 1;
  it_ended = 0;
  it_paused = 0;
  it_error("");
  return 0;
}

int it_fpga_seek(int32_t delta_s) {
  if (!it_active) return -1;
  uint32_t total = info_total_ms();
  int64_t target = (int64_t)info_elapsed_ms() + (int64_t)delta_s * 1000;
  if (target < 0) target = 0;
  if (total && target > (int64_t)total) target = total;
  uint32_t rate = it_mixrate ? it_mixrate : 48000u;
  uint64_t tframes = (uint64_t)target * rate / 1000u;

  /* Re-run the sequencer and the voice positions to the target tick. Positions
     must advance exactly as the mixer would, or the seek lands on a stale pos. */
  it_player_init(&it_pl, &it_mod, &it_cfg);
  uint32_t frames = 1;
  uint64_t played = 0;
  int open = 0;
  while (played < tframes && !it_pl.finished) {
    if (open) {
      for (int i = 0; i < it_pl.nv_hi; i++)
        if (it_pl.fm[i].flags & FM_ACTIVE) fm_voice_advance(&it_pl.fm[i], (int)frames);
    }
    it_player_tick(&it_pl);
    frames = it_pl.tick_len;
    if (frames < 1) frames = 1;
    played += frames;
    open = 1;
  }
  uint32_t elapsed = (uint32_t)((uint64_t)played * 1000u / rate);
#if IT_HW_MIX
  if (it_hw) {
    it_hw_setup();
    it_hw_frames = frames;
    it_hw_tick_open = 1;
    for (int i = 0; i < IT_HW_VOICES; i++) it_hw_seek[i] = 1;
    it_hw_commit();
    it_hw_elapsed_us = elapsed * 1000u;
    it_hw_last_us = R_US;
    it_hw_next_us = R_US;
    it_hw_frac_us = 0;
    it_hw_frac16 = 0;
    if (it_paused) it_hw_pause(1);
  } else
#endif
  {
    it_rb_n = 0;
    it_rb_wr = 0;
    it_elapsed_rem = 0;
    rs_init(&rs, rate);
  }
  info_track_ms(elapsed, total);
  it_ended = 0;
  it_active = 1;
  return 0;
}

void it_fpga_service(void) {
  if (!it_active || it_paused) return;

#ifdef IT_PROFILE
  uint32_t c0 = R_CYCLES;
  uint32_t c1 = c0;
#endif

#if IT_HW_MIX
  if (it_hw) {
    /* the FPGA mixes: only the sequencer tick, position bookkeeping and the
       MMIO commit run here; the common FIFO is written by the mixer itself */
    it_hw_service();
  } else
#endif
  {
    int free = audio_free();
    if (free <= 2) return;

    /* Determine how much input to render */
    int n = free > IT_OUT_CHUNK ? IT_OUT_CHUNK : free;
    if (it_mixrate && it_mixrate < 48000) {
      int lim = (int)(((int64_t)free * it_mixrate) / 48000) - 2;
      if (n > lim) n = lim;
    }
    if (n <= 0) return;

    it_player_render(&it_pl, it_out, n);
#ifdef IT_PROFILE
    c1 = R_CYCLES;
#endif
    int v = it_volume;
    int frames_fed_to_rs = 0;

    for (int i = 0; i < n; i++) {
      int32_t t = (int32_t)it_out[2 * i] * v;
      int32_t l = (t + ((t >> 31) & 63)) >> 6;
      t = (int32_t)it_out[2 * i + 1] * v;
      int32_t r = (t + ((t >> 31) & 63)) >> 6;

      int16_t out_tmp[2][2];
      int nout = rs_frame(&rs, (int16_t)l, (int16_t)r, out_tmp);
      frames_fed_to_rs++;

      if (nout >= 1) {
        int32_t ol = out_tmp[0][0];
        int32_t or = out_tmp[0][1];
        /* Store first output frame in ring buffer */
        if (it_rb_n < IT_RING_SIZE) {
          int idx = (it_rb_wr * 2) % (IT_RING_SIZE * 2);
          it_rb[idx] = (int16_t)ol;
          it_rb[idx + 1] = (int16_t)or;
          it_rb_wr = (it_rb_wr + 1) % IT_RING_SIZE;
          it_rb_n++;
        }
      }

      if (nout >= 2) {
        int32_t ol = out_tmp[1][0];
        int32_t or = out_tmp[1][1];
        /* Store second output frame in ring buffer */
        if (it_rb_n < IT_RING_SIZE) {
          int idx = (it_rb_wr * 2) % (IT_RING_SIZE * 2);
          it_rb[idx] = (int16_t)ol;
          it_rb[idx + 1] = (int16_t)or;
          it_rb_wr = (it_rb_wr + 1) % IT_RING_SIZE;
          it_rb_n++;
        }
      }
    }

    /* Drain ring buffer to FIFO */
    while (it_rb_n > 0 && audio_free() > 0) {
      int rb_rd = (it_rb_wr - it_rb_n + IT_RING_SIZE) % IT_RING_SIZE;
      int rb_idx = (rb_rd * 2) % (IT_RING_SIZE * 2);
      mixer_write_it(it_rb[rb_idx], it_rb[rb_idx + 1]);
      it_rb_n--;
    }

    /* Update elapsed time based on frames fed to resampler (at mixrate) */
    {
      uint32_t rem = it_elapsed_rem + (uint32_t) ((uint64_t) frames_fed_to_rs * 1000u);
      info_track_ms(info_elapsed_ms() + rem / (it_mixrate ? it_mixrate : 48000u), info_total_ms());
      it_elapsed_rem = rem % (it_mixrate ? it_mixrate : 48000u);
    }
  }

#ifdef IT_PROFILE
  {
    uint32_t c2 = R_CYCLES;
    it_dbg_pcycles += c1 - c0;
    it_dbg_cycles += c2 - c0;
    if ((uint32_t) (R_US - it_dbg_us) >= 1000000u) {
      uint32_t dt = (uint32_t) (R_US - it_dbg_us);
      it_dbg_us = R_US;
      it_dbg_cps = it_dbg_cycles;
      if (!dt) dt = 1;
      uint32_t pct = (uint32_t) ((uint64_t) it_dbg_cps * 100u / ((uint64_t) dt * 75u));
      uint32_t mpct = it_dbg_cps
          ? (uint32_t) ((uint64_t) it_dbg_pcycles * 100u / it_dbg_cps) : 0;
      it_dbg_voices = it_player_active_voices(&it_pl);
      it_dbg_alloc = it_pl.nv_hi;
      {
        char *q = it_dbg;
#if IT_HW_MIX
        *q++ = it_hw ? 'H' : 'S';
        *q++ = ' ';
#endif
        q = dbg_u(q, (uint32_t) it_dbg_voices);
        *q++ = '/';
        q = dbg_u(q, (uint32_t) it_dbg_alloc);
        *q++ = 'v'; *q++ = ' ';
        q = dbg_u(q, pct);
        *q++ = '%'; *q++ = ' ';
        *q++ = 'm';
        q = dbg_u(q, mpct);
#if IT_HW_MIX
        if (it_hw) {
          uint32_t st = MIX_STATUS;
          *q++ = ' '; *q++ = 'h'; q = dbg_u(q, it_hw_commits);
          *q++ = ' '; *q++ = 'd'; q = dbg_u(q, (st >> 8) & 0xFFFFu);
          if (st & 0x78u) { *q++ = ' '; *q++ = 't'; q = dbg_u(q, (st >> 3) & 0xFu); }
        } else if (it_hw_reason) {
          *q++ = ' '; *q++ = 'r'; q = dbg_u(q, it_hw_reason);
        }
#endif
        *q = 0;
      }
      it_dbg_cycles = 0;
      it_dbg_pcycles = 0;
    }
  }
#endif
  /* The probe-based "over the estimated length" guard was removed: the length
     probe is an estimate, and when it under-reports a track (some modules give
     ~0.5 s) the player killed it after total+1.5 s and jumped to the next file.
     A song now ends only when the replayer says so. */
  if (it_pl.finished) {
    it_active = 0;
    it_ended = 1;
  }
  /* A module that jumps back to an order it already played loops forever. The
     probe measured one pass, so stop after it (with a small margin): the bar
     and the playback then agree. Songs that really finish are left alone. */
  if (!it_ended && it_len_loop && info_total_ms() &&
      info_elapsed_ms() > info_total_ms() + 1500u) {
    it_active = 0;
    it_ended = 1;
  }
#if IT_HW_MIX
  /* the song is over: mute the FPGA mixer (and let its scan wipe the table) */
  if (!it_active && it_hw) it_hw_stop();
#endif
  for (int i = 0; i < it_pl.nv_hi; i++) {
    const it_voice_t *x = &it_pl.vox[i];
    if (x->host >= FMT_CHANNELS) continue;
    if (x->state == IT_VS_FREE) continue;
    if (x->gen != it_note_gen[x->host]) {
      it_note_gen[x->host] = x->gen;
      info_note(x->host, x->note, x->inst, x->out_vol);
    }
  }
  info_channel_reset();
  for (int i = 0; i < it_pl.nv_hi; i++) {
    const it_voice_t *x = &it_pl.vox[i];
    if (x->state == IT_VS_FREE || x->state == IT_VS_DYING || x->out_vol <= 0) continue;
    info_channel(x->host, x->out_vol);
  }
}

int it_fpga_active(void) { return it_active; }
int it_fpga_finished(void) { return it_ended; }
void it_fpga_stop(void) { it_release(); }
const char *it_fpga_error(void) { return it_err; }

const char *it_fpga_title(void) {
  static char t[27];
  int i = 0;
  for (; i < 26 && it_mod.title[i]; i++) t[i] = it_mod.title[i];
  t[i] = 0;
  return t[0] ? t : "IT";
}

int it_fpga_position(uint32_t *cur, uint32_t *total) {
  if (!it_active) return 0;
  /* Both in seconds: the bar and the remaining time are then monotonic even when the
   * song jumps between orders. */
  uint32_t c = info_pos_cur(), t = info_pos_total();
  if (!t) t = 1;
  if (c > t) c = t;
  *cur = c;
  *total = t;
  return 2;                                  /* both are seconds */
}

void it_fpga_info(fmt_info_t *o) {
  if (!it_active) return;
  o->channels = it_mod.used_channels;
  o->samples = it_mod.smpnum;
  o->order = it_pl.ord;
  o->pattern = it_pl.pat;
  o->row = it_pl.row;
  o->song_len = it_mod.song_len;
  o->speed = it_pl.speed;
  o->bpm = it_pl.tempo;
  o->size = it_file_size;
}

void it_fpga_audio(fmt_audio_t *o) {
  info_audio_get(o);
  o->volume = it_volume;
  o->paused = it_paused;
}

int it_fpga_get_volume(void) { return it_volume; }
int it_fpga_set_volume(int v) {
  if (v < 0) v = 0;
  if (v > 64) v = 64;
  it_volume = v;
  return v;
}
int it_fpga_pause(int on) {
  if (on < 0) it_paused = !it_paused; else it_paused = on ? 1 : 0;
  if (it_paused) {
#if IT_HW_MIX
    if (it_hw) it_hw_pause(1);          /* the FPGA keeps playing otherwise */
#endif
    memset(&rs, 0, sizeof(rs));
    rs_init(&rs, it_mixrate);
  } else {
#if IT_HW_MIX
    /* re-arm the mixer: the pause muted it (and its scan wiped the voices) */
    if (it_hw) it_hw_pause(0);
#endif
  }
  return it_paused;
}
const char *it_fpga_debug(void) {
#ifdef IT_PROFILE
  return it_active ? it_dbg : "";
#else
  return "";
#endif
}
