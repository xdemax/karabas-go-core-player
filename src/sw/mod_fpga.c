// ProTracker MOD player on the VexRiscv: parse the module in the SRAM, mix 48 kHz stereo into the
// audio FIFO of menu_soc. The engine of the FPGA (no ESP32). Nearest sample, hard L/R panning (as
// ProTracker: 0/3 left, 1/2 right), the common effects of the 4/6/8 channel modules.
#include <string.h>
#include "fpga.h"
#include "audio.h"
#include "mixer.h"
#include "player_info.h"
#include "analysis.h"
#include "fastmix.h"
#include "mmio.h"

#define MOD_MAX_CH 8
#define MIX_CHUNK 256

static const uint16_t periods[36] = {
  856, 808, 762, 720, 678, 640, 604, 570, 538, 508, 480, 453,
  428, 404, 381, 360, 339, 320, 302, 285, 269, 254, 240, 226,
  214, 202, 190, 180, 170, 160, 151, 143, 135, 127, 120, 113
};

// one half of the ProTracker vibrato sine, 0..255; the sign comes from bit 5 of vib_pos
static const uint8_t vib_tab[32] = {
  0, 24, 49, 74, 97, 120, 141, 161, 180, 197, 212, 224, 235, 244, 250, 253,
  255, 253, 250, 244, 235, 224, 212, 197, 180, 161, 141, 120, 97, 74, 49, 24
};

typedef struct {
  const int8_t *data;
  uint32_t len, loop_start, loop_len;
  uint8_t vol;
  int8_t finetune;
} mod_sample_t;

typedef struct {
  const int8_t *data;
  uint32_t len, loop_start, loop_len;
  uint32_t pos, step;
  uint16_t period, target;
  uint8_t note;              // 0..35
  uint8_t vol;               // 0..64
  uint8_t vol_out;           // 0..64: vol after tremolo (the mixer uses this)
  uint8_t pan;               // 0 left .. 255 right
  uint8_t active;
  uint8_t inst;              // 1..31
  uint8_t eff, par;
  uint8_t vib_pos, vib_speed, vib_depth, vib_type;    // E4x
  uint8_t trem_pos, trem_speed, trem_depth, trem_type; // 7xy, E7x
  uint8_t arp_x, arp_y;
  uint8_t port_speed, porta_up, porta_dn;
  uint8_t gliss;             // E3x: snap portamento to semitones
  uint8_t retrig;            // E9x: retrigger interval
  uint8_t dly_on;            // EDx: the note is waiting for its tick
  uint16_t dly_period;
  uint8_t dly_inst;
  uint8_t fine_up, fine_dn;  // EAx/EBx memory
  int8_t finetune;
} mod_chan_t;

typedef struct {
  const uint8_t *mod;
  uint32_t size;
  char title[21];
  int chn;
  int song_len, restart;
  uint8_t orders[128];
  const uint8_t *pat;
  int num_pat;
  mod_sample_t smp[31];
  mod_chan_t ch[MOD_MAX_CH];
  int order, row, tick, speed, tempo;
  int tick_left, samples_per_tick;
  int pos_jump, pat_break, break_row;
  int loop_row, loop_count, loop_jump;
  int pat_delay;              // EEx: extra passes over the current row
  int replaying;              // the row is being replayed by EEx
  int n_inst;                 // 15 for N.T., else 31
  int loops;                  // wraps at the end of the order list (restart order)
  int active, ended;
  char err[48];
} mod_t;

static mod_t M;

static int32_t s_last_l, s_last_r, s_peak_l, s_peak_r;
static uint8_t s_vu[FMT_CHANNELS];
static int s_vol = 64;
static int s_paused;

static uint16_t be16(const uint8_t *p) { return (uint16_t) ((p[0] << 8) | p[1]); }

static void set_error(const char *s) {
  int i = 0;
  for (; s[i] && i < (int) sizeof(M.err) - 1; i++) M.err[i] = s[i];
  M.err[i] = 0;
}

// 2^(finetune / 96) in 16.16, finetune -8..7 (one step = 1/8 semitone)
static const uint32_t ft_mul[16] = {
  61858, 62306, 62757, 63212, 63670, 64132, 64596, 65065,
  65536, 66011, 66489, 66971, 67456, 67945, 68438, 68933
};

static uint32_t step_for(uint16_t period, int finetune) {
  if (!period) return 0;
  // PAL Amiga C-2: 3546895 / 428 = 8287 Hz (NTSC would be 8363)
  uint64_t n = (uint64_t) 8287 * 428 * 65536;
  uint32_t base = (uint32_t) (n / ((uint64_t) period * 48000));
  if (finetune < -8) finetune = -8;
  if (finetune > 7) finetune = 7;
  return (uint32_t) (((uint64_t) base * ft_mul[finetune + 8]) >> 16);
}

static int note_of(uint16_t period) {
  int best = 0;
  for (int i = 0; i < 36; i++) {
    if (periods[i] == period) return i;
    if (periods[i] > period) best = i;
  }
  return best;
}

static void set_sample(mod_chan_t *c, int inst) {
  if (inst < 1 || inst > M.n_inst) return;
  mod_sample_t *s = &M.smp[inst - 1];
  c->data = s->data;
  c->len = s->len;
  c->loop_start = s->loop_start;
  c->loop_len = s->loop_len;
  c->vol = s->vol;
  c->inst = (uint8_t) inst;
  c->finetune = s->finetune;
}

/* Start a note (new pitch, sample restarted from its beginning). */
static void note_start(mod_chan_t *ch, int c, uint16_t period) {
  ch->period = period;
  ch->target = 0;
  ch->note = (uint8_t) note_of(period);
  ch->pos = 0;
  ch->active = ch->data && ch->len ? 1 : 0;
  ch->vib_pos = 0;
  ch->trem_pos = 0;
  if (ch->active) info_note(c, ch->note + 36, ch->inst, ch->vol);
}

/* Nearest semitone from the ProTracker period table (for E3x glissando). */
static uint16_t snap_period(int per) {
  int best = periods[0], bd = 0x7FFF;
  for (int i = 0; i < 36; i++) {
    int d = periods[i] - per;
    if (d < 0) d = -d;
    if (d < bd) { bd = d; best = periods[i]; }
  }
  return (uint16_t) best;
}

/* Vibrato/tremolo waveform value at phase pos (0..63), like ProTracker:
 * 0 sine, 1 ramp down, 2 square, 3 random (OCP leaves the pitch alone). */
static int wave_value(uint8_t type, uint8_t pos) {
  switch (type & 3) {
    case 1: return 255 - (int) (pos & 63) * 8;
    case 2: return (pos & 32) ? -255 : 255;
    case 3: return 0;
    default: return (pos & 32) ? -(int) vib_tab[pos & 31] : (int) vib_tab[pos & 31];
  }
}

/* Scaled waveform offset. The sign is applied after the shift so a negative
 * amplitude does not round away from zero by one unit. */
static int wave_delta(uint8_t type, uint8_t pos, int depth, int shift) {
  int v = wave_value(type, pos);
  if (v < 0) { v = -v; return -((v * depth) >> shift); }
  return (v * depth) >> shift;
}

static void parse_row(void) {
  int pat_idx = M.orders[M.order];
  if (pat_idx >= M.num_pat) pat_idx = 0;
  for (int c = 0; c < M.chn; c++) {
    mod_chan_t *ch = &M.ch[c];
    const uint8_t *p = M.pat + ((pat_idx * 64 + M.row) * M.chn + c) * 4;
    uint8_t b0 = p[0], b1 = p[1], b2 = p[2], b3 = p[3];
    int inst = (b0 & 0xF0) | (b2 >> 4);
    uint16_t period = (uint16_t) (((b0 & 0x0F) << 8) | b1);
    int eff = b2 & 0x0F;
    int ex = b3 >> 4, ey = b3 & 0x0F;

    ch->eff = (uint8_t) eff;
    ch->par = b3;
    ch->dly_on = 0;

    /* EDx has to be known before the note starts: the whole event waits. */
    if (eff == 0xE && ex == 0xD && ey) {
      /* EDx note delay: the sample/note wait for tick x (OCP PlayNote defers
       * the whole event, instrument included). */
      ch->dly_on = 1;
      ch->dly_inst = (uint8_t) inst;
      ch->dly_period = period;
    } else {
      if (inst) set_sample(ch, inst);
      if (period) {
        if (eff == 0x3 || eff == 0x5) {
          ch->target = period;
        } else {
          note_start(ch, c, period);
        }
      }
    }

    /* E1x/E2x fine slides run after the note event (xmplay.c applies the
     * PlayNote first, then the extended command). */
    if (eff == 0xE && ex == 0x1) {
      int per = (int) ch->period - ey;
      if (per < 113) per = 113;
      ch->period = (uint16_t) per;
    } else if (eff == 0xE && ex == 0x2) {
      int per = (int) ch->period + ey;
      if (per > 1712) per = 1712;
      ch->period = (uint16_t) per;
    }

    /* The rest of Exx comes after the note/sample too: set_sample() reloads the
     * volume and the finetune, which used to swallow EAx/EBx/ECx/E5x on
     * "note + instrument + Exx" rows (xmplay runs PlayNote first). */
    if (eff == 0xE) {
      switch (ex) {
        case 0x3: ch->gliss = ey ? 1 : 0; break;         /* E3x glissando */
        case 0x4: ch->vib_type = (uint8_t) (ey & 3); break;   /* E4x vibrato waveform */
        case 0x5: ch->finetune = (int8_t) (ey < 8 ? ey : ey - 16); break;  /* E5x finetune */
        case 0x7: ch->trem_type = (uint8_t) (ey & 3); break;  /* E7x tremolo waveform */
        case 0x8: ch->pan = (uint8_t) (ey * 17); break;  /* E8x panning */
        case 0x9: ch->retrig = (uint8_t) ey; break;      /* E9x retrigger */
        case 0xA:                                        /* EAx fine volume slide up */
          if (ey) ch->fine_up = (uint8_t) ey;
          { int v = ch->vol + ch->fine_up; if (v > 64) v = 64; ch->vol = (uint8_t) v; }
          break;
        case 0xB:                                        /* EBx fine volume slide down */
          if (ey) ch->fine_dn = (uint8_t) ey;
          { int v = ch->vol - ch->fine_dn; if (v < 0) v = 0; ch->vol = (uint8_t) v; }
          break;
        case 0xC:                                        /* ECx note cut */
          if (!ey) ch->vol = 0;                          /* EC0 cuts on the row */
          break;
        case 0xE:                                        /* EEx pattern delay */
          /* x extra passes: the row is played once and then x more times
           * (xmplay.c decrements patdelay on the same tick 0 it is set). */
          if (!M.pat_delay && !M.replaying) M.pat_delay = ey;
          break;
        default: break;                                  /* EFx funk: OCP ignores it */
      }
    }

    switch (eff) {
      case 0x0: ch->arp_x = (uint8_t) ex; ch->arp_y = (uint8_t) ey; break;
      case 0x1: if (b3) ch->porta_up = b3; break;
      case 0x2: if (b3) ch->porta_dn = b3; break;
      case 0x3:
        if (period) ch->target = period;
        if (b3) ch->port_speed = b3;
        break;
      case 0x4:
        if (ex) ch->vib_speed = (uint8_t) ex;
        if (ey) ch->vib_depth = (uint8_t) ey;
        break;
      case 0x5: if (period) ch->target = period; break;
      case 0x6: break;                         // vibrato + volume slide (the vibrato state is 4xy)
      case 0x7:
        if (ex) ch->trem_speed = (uint8_t) ex;
        if (ey) ch->trem_depth = (uint8_t) ey;
        break;
      case 0x9: ch->pos = (uint32_t) b3 << 8 << 16; break;
      case 0xA: break;
      case 0xB: M.pos_jump = b3; break;
      case 0xC: ch->vol = b3 > 64 ? 64 : b3; break;
      case 0xD:
        M.pat_break = 1;
        M.break_row = ((b3 >> 4) * 10) + (b3 & 0x0F);
        break;
      case 0xE:
        if ((b3 & 0xF0) == 0x60) {
          if ((b3 & 0x0F) == 0) { M.loop_row = M.row; M.loop_count = -1; }
          else M.loop_jump = b3 & 0x0F;
        }
        break;
      case 0xF:
        if (b3) {
          if (b3 < 32) M.speed = b3;
          else M.tempo = b3;
          int spt = 120000 / (M.tempo ? M.tempo : 125);
          if (spt < 1) spt = 1;
          if (spt > 4000) spt = 4000;
          M.samples_per_tick = spt;
        }
        break;
      default: break;
    }
  }
}

static void apply_tick(void) {
  for (int c = 0; c < M.chn; c++) {
    mod_chan_t *ch = &M.ch[c];
    int per = ch->period;
    int vout = -1;

    if (ch->eff == 0xE) {
      int ex = ch->par >> 4, ey = ch->par & 0x0F;
      if (ex == 0x9 && ey) {                       /* E9x retrigger */
        if ((M.tick % ey) == 0) {
          ch->pos = 0;
          ch->active = ch->data && ch->len ? 1 : 0;
        }
      } else if (ex == 0xD && ch->dly_on && M.tick == ey) {
        if (ch->dly_inst) set_sample(ch, ch->dly_inst);
        if (ch->dly_period) { note_start(ch, c, ch->dly_period); per = ch->period; }
        ch->dly_on = 0;
      } else if (ex == 0xC && ey && M.tick == ey) {
        ch->vol = 0;                               /* ECx note cut */
      }
    }

    switch (ch->eff) {
      case 0x0:
        if (M.tick % 3 == 1) {
          int n = ch->note + ch->arp_x; if (n > 35) n = 35;
          per = periods[n];
        } else if (M.tick % 3 == 2) {
          int n = ch->note + ch->arp_y; if (n > 35) n = 35;
          per = periods[n];
        }
        break;
      case 0x1:
        if (M.tick > 0 && ch->porta_up) {
          per -= ch->porta_up;
          if (per < 113) per = 113;
          ch->period = (uint16_t) per;
        }
        break;
      case 0x2:
        if (M.tick > 0 && ch->porta_dn) {
          per += ch->porta_dn;
          if (per > 1712) per = 1712;
          ch->period = (uint16_t) per;
        }
        break;
      case 0x3:
        if (M.tick > 0 && ch->target && ch->port_speed) {
          if (per < ch->target) { per += ch->port_speed; if (per > ch->target) per = ch->target; }
          else if (per > ch->target) { per -= ch->port_speed; if (per < ch->target) per = ch->target; }
          ch->period = (uint16_t) per;
        }
        break;
      case 0x4:
      case 0x6:
        if (M.tick > 0 && ch->vib_depth) {
          ch->vib_pos = (uint8_t) ((ch->vib_pos + ch->vib_speed) & 63);
          int d = wave_delta(ch->vib_type, ch->vib_pos, ch->vib_depth, 7);
          per += d;
          if (per < 113) per = 113;
          if (per > 1712) per = 1712;
        }
        if (ch->eff == 0x4) break;
        /* 6xy: fall through to the volume slide */
        if (M.tick > 0) {
          int v = ch->vol + (ch->par >> 4) - (ch->par & 0x0F);
          if (v < 0) v = 0; else if (v > 64) v = 64;
          ch->vol = (uint8_t) v;
        }
        break;
      case 0x7:                                    /* tremolo */
        if (ch->trem_depth) {
          int d = wave_delta(ch->trem_type, ch->trem_pos, ch->trem_depth, 6);
          vout = (int) ch->vol + d;
          if (vout < 0) vout = 0; else if (vout > 64) vout = 64;
        }
        if (M.tick > 0) ch->trem_pos = (uint8_t) ((ch->trem_pos + (ch->trem_speed ? ch->trem_speed : 1)) & 63);
        break;
      case 0x5:
        if (M.tick > 0 && ch->target && ch->port_speed) {
          if (per < ch->target) { per += ch->port_speed; if (per > ch->target) per = ch->target; }
          else if (per > ch->target) { per -= ch->port_speed; if (per < ch->target) per = ch->target; }
          ch->period = (uint16_t) per;
        }
        if (M.tick > 0) {
          int v = ch->vol + (ch->par >> 4) - (ch->par & 0x0F);
          if (v < 0) v = 0; else if (v > 64) v = 64;
          ch->vol = (uint8_t) v;
        }
        break;
      case 0xA:
        if (M.tick > 0) {
          int v = ch->vol + (ch->par >> 4) - (ch->par & 0x0F);
          if (v < 0) v = 0; else if (v > 64) v = 64;
          ch->vol = (uint8_t) v;
        }
        break;
      default: break;
    }
    /* E3x glissando: the slide itself stays smooth, the played pitch snaps to
     * the nearest semitone (xmplay.c chGlissando). */
    if (ch->gliss && (ch->eff == 0x3 || ch->eff == 0x5)) per = snap_period(per);
    if (vout < 0) vout = ch->vol;
    if (vout > 64) vout = 64;
    ch->vol_out = (uint8_t) vout;
    ch->step = step_for((uint16_t) per, ch->finetune);
  }
}

static void next_row(void) {
  if (M.loop_jump) {
    int x = M.loop_jump;
    M.loop_jump = 0;
    if (M.loop_count < 0) M.loop_count = x;
    if (M.loop_count > 0) {
      M.loop_count--;
      M.row = M.loop_row;
      parse_row();
      apply_tick();
      return;
    }
  }

  M.row++;
  if (M.row >= 64 || M.pat_break) {
    int o = M.pos_jump >= 0 ? M.pos_jump : M.order + 1;
    int r = (M.pat_break && M.break_row > 0) ? M.break_row : 0;
    M.pos_jump = -1;
    M.pat_break = 0;
    M.break_row = 0;
    /* End of the order list (and any Bxx past it) loops on the restart order,
     * exactly like xmlmod.c:378 (`if (jumptoord>=nord) jumptoord=loopord`). */
    if (o < 0 || o >= M.song_len) { o = M.restart; r = 0; M.loops++; }
    M.order = o;
    M.row = r;
    M.loop_row = 0;
    M.loop_count = -1;
    M.loop_jump = 0;
    M.pat_delay = 0;
  }
  parse_row();
  apply_tick();
}

static void next_tick(void) {
  if (M.tick + 1 >= M.speed) {
    M.tick = 0;
    if (M.pat_delay) {                    /* EEx: replay the row, do not advance */
      M.pat_delay--;
      M.replaying = 1;
      parse_row();
      M.replaying = 0;
      apply_tick();
    } else {
      next_row();
    }
  } else {
    M.tick++;
    apply_tick();
  }
  M.tick_left = M.samples_per_tick;
}

static int16_t fmout[MIX_CHUNK * 2];

/* Real song length: run the tick engine once without mixing, then put the state back.
 * The progress bar used to be "order*64+row / orders*64", which jumps on Bxx/Dxx. */
static uint32_t mod_total_ms, mod_elapsed_ms, mod_elapsed_rem;

static uint32_t mod_probe_duration(void)
{
  mod_t save;
  uint8_t seen[16];
  uint64_t frames = 0;
  int guard = 0, last = -1;

  memcpy(&save, &M, sizeof(M));
  memset(seen, 0, sizeof(seen));
  while (M.active && !M.loops && guard++ < 1000000) {
    if (M.order != last) {
      int o = M.order;
      if (o >= 0 && o < 128) {
        uint8_t bit = (uint8_t) (1u << (o & 7));
        if (seen[o >> 3] & bit) break;          /* back to a played order: loop */
        seen[o >> 3] |= bit;
      }
      last = M.order;
    }
    next_tick();
    frames += (uint64_t) M.samples_per_tick;
  }
  memcpy(&M, &save, sizeof(M));
  return (uint32_t) (frames * 1000ull / 48000ull);
}
static fm_voice_t fv[MOD_MAX_CH];

static void mix(int n) {
  // The inner loop is the shared fastmix kernel; the MOD replayer still owns periods,
  // effects, sample selection and envelope state.
  if (n > MIX_CHUNK) n = MIX_CHUNK;
  fm_set_max_mixed(FM_MAX_VOICES);
  for (int c = 0; c < M.chn; c++) {
    mod_chan_t *ch = &M.ch[c];
    fm_voice_t *v = &fv[c];
    fm_voice_init(v);
    if (!ch->active || !ch->step) continue;
    v->data = ch->data;
    v->length = ch->len;
    v->loop_start = ch->loop_start;
    v->loop_end = (ch->loop_len > 2) ? (ch->loop_start + ch->loop_len) : 0;
    v->pos = ch->pos >> 16;
    v->frac = ch->pos & 0xFFFF;
    v->step = ch->step;
    v->volume = ch->vol_out;
    v->pan = (int32_t) ch->pan - 128;
    v->flags = FM_ACTIVE | FM_8BIT | ((ch->loop_len > 2) ? FM_LOOP : 0);
  }
  fm_mix(fmout, n, fv, M.chn);
  /* Per-channel meters: the MOD engine never filled them, so the CHANNELS panel was dead. */
  for (int c = 0; c < M.chn && c < FMT_CHANNELS; c++) {
    int lvl = 0;
    if (fv[c].flags & FM_ACTIVE) {
      const int8_t *d = (const int8_t *) fv[c].data;
      uint32_t idx = fv[c].pos;
      if (idx >= fv[c].length) idx = fv[c].loop_start < fv[c].length ? fv[c].loop_start : 0;
      int a = d ? d[idx] : 0;
      if (a < 0) a = -a;
      lvl = (a * (int) fv[c].volume) >> 5;   /* volume 0..64 */
      if (lvl > 255) lvl = 255;
    }
    s_vu[c] = (uint8_t) lvl;
  }
  for (int c = 0; c < M.chn; c++) {
    mod_chan_t *ch = &M.ch[c];
    if (fv[c].flags & FM_ACTIVE) {
      ch->pos = (fv[c].pos << 16) | (fv[c].frac & 0xFFFF);
      ch->active = 1;
    } else if (ch->active) {
      ch->active = 0;
    }
  }
  int shift = M.chn > 4 ? 1 : 0;
  for (int i = 0; i < n; i++) {
    int32_t l = fmout[2 * i] >> shift;
    int32_t r = fmout[2 * i + 1] >> shift;
    // Calibrated against libopenmpt on dintro.mod: unity gain was 1.6x too quiet
    // (RMS 2002 vs 3226), so apply 8/5. Peak stays below full scale.
    l = (l * s_vol * 8) / (64 * 5);
    r = (r * s_vol * 8) / (64 * 5);
    if (l > 32767) l = 32767; else if (l < -32768) l = -32768;
    if (r > 32767) r = 32767; else if (r < -32768) r = -32768;
    int32_t al = l < 0 ? -l : l, ar = r < 0 ? -r : r;
    if (al > s_peak_l) s_peak_l = al;
    if (ar > s_peak_r) s_peak_r = ar;
    s_last_l = l; s_last_r = r;
    mixer_write((int16_t) l, (int16_t) r);
  }
}

/* A module that reaches the end of its order list jumps to the header restart
 * order and would play forever. The probe measured one pass, so stop after it
 * (with a margin), like it_len_loop in it_fpga.c: the bar, the reported length
 * and the playback then agree and the player can go to the next file. */
static void mod_check_end(void) {
  if (M.active && mod_total_ms && mod_elapsed_ms > mod_total_ms + 1500u) {
    M.active = 0;
    M.ended = 1;
  }
}

void fpga_mod_service(void) {
  if (!M.active || s_paused) return;
  mod_check_end();
  if (!M.active) return;
  int free = audio_free();
  while (free > 0 && M.active) {
    int n = free > MIX_CHUNK ? MIX_CHUNK : free;
    if (n > M.tick_left) n = M.tick_left;
    if (n <= 0) break;
    mix(n);
    free -= n;
    M.tick_left -= n;
    {
      uint32_t rem = mod_elapsed_rem + (uint32_t) n * 1000u;
      mod_elapsed_ms += rem / 48000u;
      mod_elapsed_rem = rem % 48000u;
    }
    if (M.tick_left <= 0) next_tick();
  }
  mod_check_end();
}

void fpga_mod_info(fmt_info_t *o) {
  o->channels = M.chn;
  int n = 0;
  for (int i = 0; i < M.n_inst; i++) if (M.smp[i].len) n++;
  o->samples = n;
  o->order = M.order;
  o->pattern = (M.order >= 0 && M.order < 128) ? M.orders[M.order] : 0;
  o->row = M.row;
  o->song_len = M.song_len;
  o->speed = M.speed;
  o->bpm = M.tempo;
  o->size = M.size;
}

void fpga_mod_audio(fmt_audio_t *o) {
  info_channel_reset();
  for (int i = 0; i < FMT_CHANNELS; i++) info_channel(i, s_vu[i]);
  o->level_l = s_last_l;
  o->level_r = s_last_r;
  o->peak_l = s_peak_l;
  o->peak_r = s_peak_r;
  analysis_bands(o->bands, FMT_BANDS);
  for (int i = 0; i < FMT_CHANNELS; i++) o->vu[i] = s_vu[i];
  o->volume = s_vol;
  o->paused = s_paused;
  s_peak_l = s_peak_r = 0;
  for (int i = 0; i < FMT_CHANNELS; i++) s_vu[i] = 0;
}

int fpga_mod_get_volume(void) { return s_vol; }

int fpga_mod_set_volume(int v) {
  if (v < 0) v = 0;
  if (v > 64) v = 64;
  s_vol = v;
  return s_vol;
}

int fpga_mod_pause(int on) {
  if (on < 0) s_paused = !s_paused;
  else s_paused = on ? 1 : 0;
  return s_paused;
}

static int parse_mod(uint32_t size) {
  if (size < 604) { set_error("MOD: too short"); return -1; }
  const uint8_t *p = M.mod;
  memcpy(M.title, p, 20);
  M.title[20] = 0;
  for (int i = 19; i >= 0 && M.title[i] == ' '; i--) M.title[i] = 0;

  /* 15-instrument modules (N.T.) keep 15 sample headers: the orders, the
   * signature and the patterns all move 480 bytes earlier. xmlmod.c:242 reads
   * only ninst headers and then computes every offset from the file position. */
  int slots = 31;
  const uint8_t *sig = p + 1080;
  int nchan = 0;
  /* the 31-instrument header is 1084 bytes: a shorter file has no marker there */
  if (size >= 1084) {
    if (!memcmp(sig, "M.K.", 4) || !memcmp(sig, "M!K!", 4) || !memcmp(sig, "4CHN", 4) ||
        !memcmp(sig, "N.T.", 4) || !memcmp(sig, "FLT4", 4)) nchan = 4;
    else if (!memcmp(sig, "6CHN", 4)) nchan = 6;
    else if (!memcmp(sig, "8CHN", 4) || !memcmp(sig, "OCTA", 4) || !memcmp(sig, "CD81", 4)) nchan = 8;
  }
  if (!nchan && !memcmp(p + 600, "N.T.", 4)) { slots = 15; nchan = 4; sig = p + 600; }
  if (!nchan) { set_error("MOD: unknown signature"); return -1; }
  int chn = nchan;
  M.chn = chn;
  M.n_inst = (!memcmp(sig, "N.T.", 4)) ? 15 : slots;

  uint32_t hdr = 20u + (uint32_t) slots * 30u;      /* sample headers end here */
  M.song_len = p[hdr];
  M.restart = p[hdr + 1];
  if (M.song_len < 1 || M.song_len > 128) M.song_len = 1;
  if (M.restart < 0 || M.restart >= M.song_len) M.restart = 0;
  for (int i = 0; i < 128; i++) M.orders[i] = p[hdr + 2 + i];

  M.num_pat = 1;
  for (int i = 0; i < M.song_len; i++) if (M.orders[i] + 1 > M.num_pat) M.num_pat = M.orders[i] + 1;
  M.pat = p + hdr + 134;                            /* after orders + signature */
  uint32_t data_off = hdr + 134 + (uint32_t) M.num_pat * 64 * chn * 4;
  if (data_off > size) { set_error("MOD: bad patterns"); return -1; }

  memset(M.smp, 0, sizeof(M.smp));
  uint32_t off = data_off;
  for (int i = 0; i < M.n_inst; i++) {
    const uint8_t *s = p + 20 + i * 30;
    uint32_t len = (uint32_t) be16(s + 22) * 2;          // the MOD header is in words
    uint32_t loop_start = (uint32_t) be16(s + 26) * 2;
    uint32_t loop_len = (uint32_t) be16(s + 28) * 2;
    uint8_t vol = s[25] > 64 ? 64 : s[25];
    int8_t ft = (int8_t) (s[24] & 0x0F);
    if (ft >= 8) ft -= 16;
    /* A file may be truncated mid-sample (TUNE.MOD is 26 bytes short): keep the
     * bytes that exist instead of refusing the whole module. */
    if (off >= size) len = 0;
    else if (len > size - off) len = size - off;
    M.smp[i].finetune = ft;
    M.smp[i].len = len;
    M.smp[i].loop_start = loop_start;
    if (loop_len > 2 && loop_start < len) {
      if (loop_start + loop_len > len) loop_len = len - loop_start;   // PT truncates the loop
    } else loop_len = 0;
    M.smp[i].loop_len = loop_len;
    M.smp[i].vol = vol;
    M.smp[i].data = len ? (const int8_t *) (p + off) : 0;
    off += len;
  }
  M.size = size;

  memset(M.ch, 0, sizeof(M.ch));
  for (int c = 0; c < chn; c++) M.ch[c].pan = ((c & 3) == 0 || (c & 3) == 3) ? 0 : 255;
  M.order = 0;
  M.row = 0;
  M.tick = 0;
  M.speed = 6;
  M.tempo = 125;
  M.samples_per_tick = 120000 / M.tempo;
  M.tick_left = M.samples_per_tick;
  M.pos_jump = -1;
  M.pat_break = 0;
  M.break_row = 0;
  M.loop_row = 0;
  M.loop_count = -1;
  M.loop_jump = 0;
  M.pat_delay = 0;
  M.loops = 0;
  M.err[0] = 0;
  parse_row();
  apply_tick();
  M.active = 1;
  mod_total_ms = mod_probe_duration();
  mod_elapsed_ms = 0;
  mod_elapsed_rem = 0;
  M.ended = 0;
  return 0;
}

int fpga_mod_start(const play_src_t *src, uint32_t size, play_progress_t progress) {
  M.active = 0;
  s_paused = 0;
  s_last_l = s_last_r = s_peak_l = s_peak_r = 0;
  for (int i = 0; i < FMT_CHANNELS; i++) s_vu[i] = 0;
  if (!src || !size) { set_error("MOD: empty"); return -1; }
  if (src->f) {
    if (size > SDRAM_FILE_MAX) { set_error("MOD: over 32 MB"); return -1; }
    uint32_t t0 = R_US;
    while (!(R_SDRAM & 1)) {
      if ((uint32_t) (R_US - t0) > 200000u) { set_error("MOD: SDRAM not ready"); return -1; }
    }
    uint8_t *dst = (uint8_t *) SDRAM_BASE;
    uint32_t off = 0;
    while (off < size) {
      uint32_t n = size - off;
      if (n > 4096) n = 4096;
      UINT got = 0;
      if (src_read((play_src_t *) src, off, dst + off, n, &got) != 0 || got == 0) {
        set_error("MOD: read error");
        return -1;
      }
      off += got;
      if (progress && ((off >> 15) != ((off - got) >> 15) || off == size)) progress(off, size);
    }
    M.mod = dst;
  } else {
    M.mod = src->mem;
  }
  return parse_mod(size);
}

void fpga_mod_stop(void) { M.active = 0; M.ended = 0; s_paused = 0; }
int fpga_mod_active(void) { return M.active; }
int fpga_mod_finished(void) { return M.ended; }
const char *fpga_mod_error(void) { return M.err; }
const char *fpga_mod_title(void) { return M.title; }
int fpga_mod_position(uint32_t *cur, uint32_t *total) {
  if (!M.active) return 0;
  /* the song restarts at the header restart order; the bar stops at the measured
   * length instead of running past 100% (the service ends it there) */
  uint32_t el = mod_elapsed_ms;
  *cur = (el > mod_total_ms ? mod_total_ms : el) / 1000u;
  *total = mod_total_ms / 1000u;
  if (!*total) *total = 1;
  return 1;
}

