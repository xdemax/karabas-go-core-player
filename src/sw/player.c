// The player core: the file list, the keys, the playback, the now-playing state. It knows no
// format and no skin: the formats are fmt_module_t (formats/*.c), the screen is a ui_skin_t
// (skin_*.c). The view model is player_view_t (ui_skin.h).
#include <string.h>
#include <stdlib.h>
#include "mmio.h"
#include "ui.h"
#include "ui_skin.h"
#include "fs.h"
#include "browser.h"
#include "playlist.h"
#include "it_fpga.h"
#include "sid_fpga.h"
#ifndef PLAYER_BUILD
#define PLAYER_BUILD "?"
#endif
#include "fmt.h"
#include "fpga.h"
#include "plog.h"
#include "player_info.h"
#include "src.h"
#include "audio.h"
#include "spi.h"

#define ROWS ui_list_rows()
#define HEAVY_CHANNELS 64       // up to 64 channels: two rows of 32 half-height bars

static browser_t br;
static char msg[64] = "ready";
static int playing = 0;

// ---------------------------------------------------------------- the audio interrupt
// The engine is serviced by the FPGA timer interrupt, never by the main loop: the screen
// (a whole panel repaint, the vertical-blank wait of the buffer swap, an SD write) must not be
// able to starve the sequencer - the notes would then come out in UI-frame bursts.
volatile int audio_irq_on;
volatile uint32_t audio_irq_count;
void audio_irq(void) {
  audio_irq_count++;
  if (!(R_IRQ_STAT & 1u)) return;
  R_IRQ_STAT = 1;                    // clear the pending flag (write 1)
  if (audio_irq_on) fmt_service();
  key_scan();                        // the keyboard is polled here, not by the GUI
}
static void audio_irq_start(void) { audio_irq_on = 1; }
static void audio_irq_stop(void) { audio_irq_on = 0; }
/* The timer interrupt runs for the whole life of the program: the keyboard is
   scanned there too, so the screen never has to poll anything. */
static void audio_irq_init(void) {
  R_IRQ_CTRL = (240u << 8) | 1u;     // 48 kHz / 240 = 200 Hz: 5 ms granularity
  R_IRQ_STAT = 1;
}
/* A format call that rewrites the engine state the interrupt is mixing from
   (an engine start/stop, a seek, a pause) runs with the interrupt masked
   (crt0.S: the CSR instructions are assembled there). */
void irq_lock(void);
void irq_unlock(void);
static int playing_sd1 = 0;
enum { PLAY_CTX_DIR = 0, PLAY_CTX_PLAYLIST = 1 };
static int play_ctx;

static int np_on;
static char np_fmt[8], np_title[48];
static char fmt_list[224];
static uint32_t np_start, np_us;
#ifndef SPEC_STYLE
#define SPEC_STYLE 0
#endif
static int spec_style = SPEC_STYLE;
static uint32_t nav_t;
static int view_ch;
static int spectrum_on = 1;
#ifndef LIST_FONT_DEFAULT
#define LIST_FONT_DEFAULT 0       /* the host build overrides this to render other sizes */
#endif
#define LIST_FONT_STEPS 8         /* f26 f27 f28 f29 f30 f32 f34 f36 */
static int font_step = LIST_FONT_DEFAULT;   /* Shift+= / Shift+- change the file list font */
static int volume_setting = 64;
static int osd_raw = -1;
static char mix_msg[40];
static int log_enabled;
static char dbg_all[64];

static uint32_t mix_t0, mix_w0;
static uint32_t audio_ps;          /* samples/s the CPU writes: 0 when the FPGA mixes */

static const int osd_vol[16] = { 0, 4, 8, 12, 16, 20, 24, 28, 32, 36, 40, 44, 48, 52, 56, 64 };

static player_view_t V;

static void view_fill(int audio) {
  fmt_info_t fi;
  fmt_audio_t fa;
  if (audio) {
    fmt_info(&fi);
    spectrum_on = fi.channels <= HEAVY_CHANNELS;
    fmt_set_analysis(spectrum_on);
    fmt_audio(&fa);
    /* One level source for every format: the tap on the DAC FIFO write
       (see menu_soc.v, 0x110). The format's own estimate is only a fallback
       for bitstreams without the tap. */
    {
      int32_t l = 0, r = 0;
      info_output_level(&l, &r);
      fa.level_l = l;
      fa.level_r = r;
      if (l > fa.peak_l) fa.peak_l = l;
      if (r > fa.peak_r) fa.peak_r = r;
    }
  }

  V.path = br.path;
  V.ent = br.ent;
  V.nent = br.nent;
  V.sel = br.sel;
  V.top = br.top;
  V.playing = playing;
  V.now = np_on;
  V.status = msg;
  V.mix = mix_msg;
  V.format = np_fmt;
  V.title = np_title;
  fmt_grouped_list(fmt_list, sizeof(fmt_list));
  V.formats = fmt_list;
  V.spectrum_style = spec_style;
  V.warning = fmt_warning();
  V.skin = skin_name();
  V.elapsed = np_on ? (uint32_t) ((R_US - np_start) / 1000000u) : 0;
  V.cur = info_pos_cur();
  V.total_pos = info_pos_total();
  V.has_pos = info_has_pos();
  V.total = 0;   /* the total time is not shown: it is a guess for most formats */

  V.engine = fmt_engine_name();
  V.version = fmt_engine_version();
  V.build = PLAYER_BUILD;
  {
    const char *d = it_fpga_debug();
    if (!d || !d[0]) d = fpga_xm_debug();
    if (!d || !d[0]) d = s3m_fpga_debug();
    if (d && d[0]) {
      char *q = dbg_all;
      while (*d && q < dbg_all + (int) sizeof(dbg_all) - 1) *q++ = *d++;
      *q = 0;
      V.debug = dbg_all;
    } else V.debug = "";
  }
  V.logging = log_enabled;
  V.font_step = font_step;
  V.aud_rate = (uint32_t) audio_rate();
  V.size = (br.sel >= 0 && br.sel < br.nent) ? br.ent[br.sel].size : 0;
  V.loading = np_on ? info_loading() : 0;
  V.error = msg;

  if (!audio) {
    V.frame++;
    V.fb = (int) (R_FB & 1);
    V.idle = NULL;
    return;
  }

  view_ch = fi.channels;
  if (view_ch > 4 && spec_style == 3) spec_style = 0;
  V.spectrum_style = spec_style;
  V.channels = fi.channels;
  V.samples = fi.samples;
  V.order = fi.order;
  V.pattern = fi.pattern;
  V.row = fi.row;
  V.song_len = fi.song_len;
  V.speed = fi.speed;
  V.bpm = fi.bpm;

  V.level_l = fa.level_l; V.level_r = fa.level_r;
  V.peak_l = fa.peak_l; V.peak_r = fa.peak_r;
  V.spectrum = spectrum_on;
  memcpy(V.bands, fa.bands, sizeof(V.bands));
  memcpy(V.vu, info_channels(), sizeof(V.vu));
  V.volume = playing ? fa.volume : volume_setting;
  V.paused = fa.paused;

  V.frame++;
  V.fb = (int) (R_FB & 1);
  V.idle = NULL;
}

static void draw_view(void) {
  view_fill(1);
  skin_current()->draw(&V);
}

static void update_view(void) {
  view_fill(1);
  skin_current()->update(&V);
}

// While a list key repeats, only the list changes: no audio analysis, no player panel.
static void update_list_view(void) {
  V.font_step = font_step;          /* the list is redrawn without update_view() */
  view_fill(0);
  if (skin_current()->list) skin_current()->list(&V);
  else skin_current()->update(&V);
}

static void status(const char *s) {
  int i = 0;
  for (; s[i] && i < (int) sizeof(msg) - 1; i++) msg[i] = s[i];
  msg[i] = 0;
}

static int keep(const char *name, int dir) {
  return dir || fmt_supported(name) || playlist_supported(name);
}

static void list(void) {
  int n = browser_reload(&br, keep, playing ? fmt_service : NULL);
  { char b[32], *q = str_cpy(b, "SD2: "); q = u2s(q, (uint32_t) (n < 0 ? 0 : n), 0);
    q = str_cpy(q, " entries"); status(b); }
  if (n < 0) {
    status(n == -3 ? "SD2: too many files (RAM)" : "SD2: no card or no FAT");
    return;
  }
  if (br.sel >= br.top + ROWS) br.top = br.sel - ROWS + 1;
}

static void np_copy(const fmt_module_t *m, const char *name) {
  int i = 0;
  for (; m->id[i] && i < (int) sizeof(np_fmt) - 1; i++) np_fmt[i] = m->id[i];
  np_fmt[i] = 0;
  const char *t = fmt_title();
  if (!t || !t[0]) t = name;
  for (i = 0; t && t[i] && i < (int) sizeof(np_title) - 1; i++) np_title[i] = t[i];
  np_title[i] = 0;
}

static uint32_t osd_sw_last;
static char cur_path[FS_PATH_MAX + FS_NAME_MAX + 2];   /* the file that is playing */

static void np_begin(const fmt_module_t *m, const char *name) {
  np_on = 1; np_start = R_US; np_us = 0; info_begin();
  np_copy(m, name);
}

/* No info_begin() here: this runs after the engine has started and already
 * published the track length (the IT duration probe). Resetting it here made
 * every IT track show 0:01 and a full progress bar. */
static void np_set(const fmt_module_t *m, const char *name) {
  np_on = 1; np_start = R_US; np_us = 0;
  np_copy(m, name);
}

static void playing_status(const fmt_module_t *m, int sd1, const char *name) {
  char b[32], *q = b;
  q = str_cpy(b, sd1 ? "playing SD1 " : "playing ");
  str_cpy(q, m->id);
  status(b);
  np_set(m, name);
}

static void progress(uint32_t done, uint32_t total) {
  info_load(done, total);
  if (np_on) {
    view_fill(1);
    skin_current()->progress(&V);
  }
}

static int play_selected(void) {
  const fs_entry_t *e = browser_selected(&br);
  if (!e) return 0;
  if (e->dir || playlist_supported(e->name)) {
    int n = browser_enter(&br, keep, playing ? fmt_service : NULL);
    if (n < 0) {
      status(n == -3 ? "SD2: too many files (RAM)" : "SD2: can't open the directory/playlist");
      draw_view();
      return 0;
    }
    if (n == BROWSER_ENTER_PLAYLIST) {
      if (br.nent == 0) { status("empty playlist"); draw_view(); return 0; }
      play_ctx = PLAY_CTX_PLAYLIST;
      return play_selected();          // the playlist starts with its first track
    }
    if (n == BROWSER_ENTER_DIR) update_list_view();
    return 1;
  }

  char full[FS_PATH_MAX + FS_NAME_MAX + 2];
  if (browser_selected_path(&br, full, sizeof(full)) != 0) { status("SD2: path too long"); draw_view(); return 0; }
  const fmt_module_t *m = fmt_by_ext(e->name);
  if (!m) { status("no player for this format"); draw_view(); return 0; }
  FIL f;
  if (fs_open(full, &f) != 0) { status("can't open the file"); draw_view(); return 0; }
  uint32_t file_size = e->size ? e->size : (uint32_t) f_size(&f);
  play_ctx = br.playlist ? PLAY_CTX_PLAYLIST : PLAY_CTX_DIR;
  audio_irq_stop();
  fmt_stop();
  playing = 0;
  status("sending...");
  np_begin(m, e->name);
  draw_view();
  play_src_t src = { &f, NULL };
  playing_sd1 = 0;
  int rc = m->play(&src, file_size, progress);
  f_close(&f);
  if (rc == 0) {
    char lp[FS_PATH_MAX];
    { char *q = str_cpy(cur_path, full); (void) q; }
    playing = 1; info_loaded(); audio_reset_stats();
    audio_irq_start();
    fmt_pause(0);                    /* a new track always starts playing */
    fmt_set_volume(volume_setting);
    mix_t0 = R_US; mix_w0 = audio_written(); mix_msg[0] = 0;
    playing_status(m, 0, e->name);
  } else {
    np_on = 0;
    status(m->error ? m->error() : fmt_error());
  }
  update_view();
  return rc == 0;
}

// A short press must not be missed while the skip loop is busy starting engines.
static int esc_down(void) {
  uint32_t k0 = R_KBD0, k1 = R_KBD1;
  uint8_t keys[6] = { (uint8_t) (k0 >> 8), (uint8_t) (k0 >> 16), (uint8_t) (k0 >> 24),
                      (uint8_t) k1, (uint8_t) (k1 >> 8), (uint8_t) (k1 >> 16) };
  for (int i = 0; i < 6; i++) if (keys[i] == K_ESC) return 1;
  return 0;
}

// The next file of the SD2 list (the current directory) that actually plays. Files that the
// registry does not know and files whose engine refuses to start are skipped, one after another;
// Esc interrupts the search and the end of the list stops it. It does not wrap.
static int next_track(void) {
  if (playing_sd1) return 0;
  for (int i = br.sel + 1; i < br.nent; i++) {
    if (br.ent[i].dir || !fmt_supported(br.ent[i].name)) continue;
    if (esc_down()) return -1;   /* the user cancelled the search */
    br.sel = i;
    if (br.sel < br.top) br.top = br.sel;
    if (br.sel >= br.top + ROWS) br.top = br.sel - ROWS + 1;
    if (play_selected()) return 1;
  }
  return 0;
}

// F12: a soft reset of the core program: stop the engine, reset the list state and jump to the
// reset vector. crt0 clears .bss, main -> player_run re-initializes the SPI/SD/GFX/audio/formats.
static void core_reset(void) __attribute__((noreturn));
static void core_reset(void) {
  audio_irq_stop();
  fmt_stop();
  browser_free(&br);
  browser_init(&br);
  msg[0] = 0;
  playing = 0;
  play_ctx = PLAY_CTX_DIR;
  np_on = 0;
  void (*reset_vector)(void) = (void *) 0;
  reset_vector();
  for (;;) ;
}

static void key(key_ev_t *e) {
  int nav = 0;
  {
    skin_event_t se;
    se.type = SKIN_EV_KEY;
    se.key = e->key;
    se.x = se.y = se.buttons = se.wheel = 0;
    if (skin_current()->event) skin_current()->event(&se);
  }
  switch (e->key) {
    case K_UP: if (br.sel > 0) br.sel--; nav = 1; break;
    case K_DOWN: if (br.sel + 1 < br.nent) br.sel++; nav = 1; break;
    case K_LEFT:
      if (playing && e->shift) {
        irq_lock(); int r = fmt_seek(-5); irq_unlock();
        if (r == 0) { status("seek -5 s"); update_view(); return; }
      }
      /* fall through: not playing or seek unsupported */
    case K_PGUP: br.sel -= ROWS; if (br.sel < 0) br.sel = 0; nav = 1; break;
    case K_RIGHT:
      if (playing && e->shift) {
        irq_lock(); int r = fmt_seek(+5); irq_unlock();
        if (r == 0) { status("seek +5 s"); update_view(); return; }
      }
      /* fall through: not playing or seek unsupported */
    case K_PGDN: br.sel += ROWS; if (br.sel >= br.nent) br.sel = br.nent ? br.nent - 1 : 0; nav = 1; break;
    case K_HOME: br.sel = 0; nav = 1; break;
    case K_END: br.sel = br.nent ? br.nent - 1 : 0; nav = 1; break;
    case K_A: {
      {
        int modes = (view_ch > 4) ? 3 : 4;
        spec_style = (spec_style + 1) % modes;
        static const char *nm[4] = { "analyzer: LED", "analyzer: solid", "analyzer: mirror",
                                     "analyzer: tracker notes" };
        status(nm[spec_style]);
      }
      draw_view();
      return;
    }
    case K_TAB: skin_next(); status(skin_name()); draw_view(); return;
    case K_SPACE: {
      irq_lock(); int p = fmt_pause(-1); irq_unlock();
      status(p ? "paused" : "playing");
      update_view();
      return;
    }
    case K_MINUS: case K_EQUAL: {
      if (e->shift) {                       /* Shift+= / Shift+- : file list font */
        if (e->key == K_EQUAL) { if (font_step < LIST_FONT_STEPS - 1) font_step++; }
        else { if (font_step > 0) font_step--; }
        update_list_view();
        return;
      }
      int v = volume_setting + (e->key == K_EQUAL ? 4 : -4);
      if (v < 0) v = 0;
      if (v > 64) v = 64;
      volume_setting = v;
      fmt_set_volume(v);
      char b[20], *q = str_cpy(b, "volume ");
      u2s(q, (uint32_t) v, 0);
      status(b);
      update_view();
      return;
    }
    case K_F12: core_reset();
    case K_ENTER: case K_KPENTER:
      /* There is no dedicated "next track" key: pressing Enter again on the
         entry that is already playing advances to the next playable file.  On
         any other entry Enter plays that entry. */
      if (playing && cur_path[0]) {
        char sel[FS_PATH_MAX + FS_NAME_MAX + 2];
        if (browser_selected_path(&br, sel, sizeof(sel)) == 0 && str_eq(sel, cur_path)) {
          int r = next_track();
          if (r < 0) status("stopped");
          else if (!r) status("end of list");
          draw_view();
          return;
        }
      }
      if (!play_selected()) {
        int r = next_track();
        if (r < 0) status("stopped");
        else if (!r) status("no playable file");
        draw_view();
      }
      return;
    case K_ESC:
      if (playing) { audio_irq_stop(); fmt_stop(); playing = 0; playing_sd1 = 0; np_on = 0; info_reset(); status("stopped"); draw_view(); }
      return;
    case K_BKSP: {
      int n = browser_up(&br, keep, playing ? fmt_service : NULL);
      if (n < 0) status(n == -3 ? "SD2: too many files (RAM)" : "SD2: can't open the directory");
      else if (n > 0) update_list_view();
      return;
    }
    default: return;
  }
  if (br.sel < br.top) br.top = br.sel;
  if (br.sel >= br.top + ROWS) br.top = br.sel - ROWS + 1;
  if (nav) { nav_t = R_US; update_list_view(); } else draw_view();
}

/* The session log is opt-in at boot: hold L while the core starts. */
static void detect_log_key(void) {
#ifdef HOST
  log_enabled = 0;              /* the host build has no clock to wait on */
  return;
#endif
  uint32_t t0 = R_US;
  int seen = 0;
  while ((uint32_t) (R_US - t0) < 700000u) {
    uint32_t k0 = R_KBD0, k1 = R_KBD1;
    uint8_t keys[6] = { (uint8_t) (k0 >> 8), (uint8_t) (k0 >> 16), (uint8_t) (k0 >> 24),
                        (uint8_t) k1, (uint8_t) (k1 >> 8), (uint8_t) (k1 >> 16) };
    for (int i = 0; i < 6; i++) if (keys[i] == K_L) seen = 1;
    if (seen) break;
  }
  log_enabled = seen;
}

void player_run(void) {
  spi_div(2);
  spi_cs(0xF);
  gfx_init();
  if (skin_current()->init) skin_current()->init();
  browser_init(&br);
  fs_mount();
  detect_log_key();
  list();
  draw_view();
  spi_div(2);
  fmt_init();
  audio_irq_init();
  {
    /* The OSD items of core.json are sent by the firmware as SYS SETVAL: one
       byte per "S" item in R_SW (S0 volume, S1 spec, S2 chan). */
    uint32_t sw = R_SW;
    int v = (int) (sw & 0xFFu), sp = (int) ((sw >> 8) & 0xFFu);
    if (v < 16) volume_setting = osd_vol[v];
    if (sp <= 3) spec_style = sp;
    osd_sw_last = sw;
  }
  int raw = (int) (R_SW & 0xFF);
  if (raw < 16) { osd_raw = raw; volume_setting = osd_vol[raw]; }
  const char *ver = fmt_engine_version();
  if (ver && ver[0] && strcmp(ver, "0.0.0")) {
    char b[64], *q = str_cpy(b, fmt_engine_name());
    *q++ = ' ';
    q = str_cpy(q, ver);
    int ar = audio_rate_test();
    q = str_cpy(q, "  AUD ");
    if (ar > 0) u2s(q, (uint32_t) ar, 0); else str_cpy(q, "?");
    status(b);
  } else status("FPGA: not ready");
  draw_view();
#ifdef HOST
  // a demo of the now-playing panel for the host screenshot (never in the firmware)
  np_on = 1;
  str_cpy(np_fmt, "mod");
  str_cpy(np_title, "BrillSmurf");
  np_start = R_US - 84000000u;
  info_track_s(40, 100, 0);
  draw_view();
  update_view();          // the live 200 ms refresh must keep the list
  return;
#endif
  uint32_t list_t = 0;
  for (;;) {
    // F12 is a recovery key. Check the raw keyboard report too, so a short press is not lost
    // while an audio engine is busy filling the FIFO.
    {
      uint32_t k0 = R_KBD0, k1 = R_KBD1;
      uint8_t keys[6] = { (uint8_t) (k0 >> 8), (uint8_t) (k0 >> 16), (uint8_t) (k0 >> 24),
                          (uint8_t) k1, (uint8_t) (k1 >> 8), (uint8_t) (k1 >> 16) };
      for (int i = 0; i < 6; i++) if (keys[i] == K_F12) core_reset();
    }
    {
      /* Diagnostic fallback: if the timer interrupt is not being taken (this
         VexRiscv build may ignore MEIP), keep the old behaviour instead of a
         dead player, and count it for the footer. */
      static uint32_t seen, t0;
      if (audio_irq_count != seen) { seen = audio_irq_count; t0 = R_US; }
      else if ((uint32_t) (R_US - t0) > 200000u) { fmt_service(); key_scan(); }
    }
    {
      uint32_t sw = R_SW;
      if (sw != osd_sw_last) {
        int v = (int) (sw & 0xFFu), sp = (int) ((sw >> 8) & 0xFFu);
        osd_sw_last = sw;
        if (v < 16) volume_setting = osd_vol[v];
        if (sp <= 3) spec_style = sp;
        {
          static const char hx[] = "0123456789ABCDEF";
          char b[24], *q = b;
          q = str_cpy(b, "osd sw ");
          *q++ = hx[(v >> 4) & 15]; *q++ = hx[v & 15]; *q++ = ' ';
          *q++ = hx[(sp >> 4) & 15]; *q++ = hx[sp & 15];
          *q = 0;
          status(b);
        }
        update_view();
      }
    }
    if (playing && fmt_volume() != volume_setting) fmt_set_volume(volume_setting);
    raw = (int) (R_SW & 0xFF);
    if (raw != osd_raw && raw < 16) {
      osd_raw = raw;
      volume_setting = osd_vol[raw];
      if (playing) fmt_set_volume(volume_setting);
    }
    if ((uint32_t) (R_US - mix_t0) >= 1000000u) {
      uint32_t dt = (uint32_t) (R_US - mix_t0);
      mix_t0 = R_US;
      uint32_t wr = audio_written() - mix_w0;
      mix_w0 = audio_written();
      /* samples per second over the REAL window: the check fires at >=1 s, and after an
       * underrun the FIFO is refilled in one burst, which otherwise showed 51k */
      if (!dt) dt = 1;
      wr = (uint32_t) ((uint64_t) wr * 1000000u / dt);
      audio_ps = wr;
      if (log_enabled && plog_is_open()) {
        plog_num((uint32_t) ((R_US - np_start) / 1000000u));
        plog_str("s ");
        { const char *d = it_fpga_debug(); if (!d || !d[0]) d = fpga_xm_debug(); if (!d || !d[0]) d = s3m_fpga_debug(); if (d && d[0]) { plog_str(d); plog_str(" "); } }
        plog_str("mix="); plog_num(wr);
        plog_str(" u=");   plog_num(audio_under());
        plog_str(" pos="); plog_num(info_pos_cur());
        plog_str("\r\n");
        plog_flush();
      }
      char b[56], *q = str_cpy(b, "MIX ");
      q = u2s(q, wr, 0);
      q = str_cpy(q, " U");
      q = u2s(q, audio_under(), 0);
      q = str_cpy(q, " I");
      q = u2s(q, audio_irq_count, 0);
      str_ncpy(mix_msg, b, sizeof(mix_msg));
    }
    // While a list key is held the player panel refreshes slowly (5 Hz); after the key is
    // released it goes back to 30 Hz, or 20 Hz for a dense 24+ channel module. The spectrum
    // analyzer is the expensive part of the UI and the mixer must keep the audio FIFO fed.
    /* One rate for every format and channel count: the synthesis/UI costs the
       same and the FPGA keeps the FIFO fed (the old 10 Hz fallback for >=20
       channels existed only for the software mixer). */
    uint32_t panel_us = 33000u;
    if (np_on && (uint32_t) (R_US - np_us) >= panel_us &&
        ((uint32_t) (R_US - nav_t) >= 150000u || (uint32_t) (R_US - np_us) >= 200000u)) {
      np_us = R_US;
      uint32_t c, t;
      int r = fmt_position(&c, &t);
      if (r) info_track_s(c, t, r == 2);
      update_view();
    } else if (!np_on && br.nent && (uint32_t) (R_US - list_t) >= 50000u) {
      // Keep the long selected name moving while the player is idle.
      list_t = R_US;
      update_list_view();
    }
    if (playing && !fmt_active()) {
      int ended = fmt_finished();
      int stop_after_playlist = play_ctx == PLAY_CTX_PLAYLIST && !br.playlist;
      playing = 0;
      int nx = (ended && !stop_after_playlist) ? next_track() : 0;
      if (nx > 0) {
        // play_selected() started the next file and drew the new state
      } else {
        playing_sd1 = 0;
        np_on = 0;
        status(nx < 0 ? "stopped" :
               ended ? (play_ctx == PLAY_CTX_PLAYLIST ? "end of playlist" : "end of list") : "stopped");
        draw_view();
      }
    }
    key_ev_t e;
    if (key_next(&e)) key(&e);
  }
}
