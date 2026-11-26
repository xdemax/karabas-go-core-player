// The plain text skin: a monospaced file list on the left and a few status lines on the
// right. No background pictures, no spectrum bars and no per-pixel effects, so drawing
// costs almost nothing compared with the graphic skin.
#include <string.h>
#include "mmio.h"
#include "ui_skin.h"
#include "ui.h"
#include "gfx.h"
#include "fonts.h"

#define TX        24
#define LIST_W    380
#define LIST_Y    66
#define LIST_BOT  516
#define PANEL_X   (LIST_W + 40)
#define PANEL_W   (FB_W - PANEL_X - 24)

#define Y_LABEL   52
#define Y_TITLE   80
#define Y_FORMAT  112
#define Y_ENGINE  138
#define Y_AUDIO   164
#define Y_TIME    190
#define Y_STATUS  216
#define Y_VOLUME  242
#define Y_WARN    268
#define Y_MIX     294
#define Y_SEP     314
#define Y_INFO    324
#define Y_SPD     350

static uint8_t c_bg, c_text, c_dim, c_sel, c_accent, c_warn, c_green;
static ramp_t r_text, r_dim, r_sel, r_acc, r_warn, r_green;

static void colors(void) {
  c_bg     = gfx_color(0x000000);
  c_text   = gfx_color(0xc8d0dc);
  c_dim    = gfx_color(0x6b7480);
  c_sel    = gfx_color(0x17304d);
  c_accent = gfx_color(0x59b0ff);
  c_warn   = gfx_color(0xf2d64b);
  c_green  = gfx_color(0x39d98a);
  r_text  = gfx_ramp_over(0xc8d0dc, 0x000000);
  r_dim   = gfx_ramp_over(0x6b7480, 0x000000);
  r_sel   = gfx_ramp_over(0xe8eef8, 0x17304d);
  r_acc   = gfx_ramp_over(0x59b0ff, 0x000000);
  r_warn  = gfx_ramp_over(0xf2d64b, 0x000000);
  r_green = gfx_ramp_over(0x39d98a, 0x000000);
}

static char *sc(char *p, const char *s) {
  while (*s) *p++ = *s++;
  *p = 0;
  return p;
}

static char *num(char *p, uint32_t n) {
  char t[12]; int i = 0;
  do { t[i++] = (char) ('0' + n % 10); n /= 10; } while (n);
  while (i) *p++ = t[--i];
  *p = 0;
  return p;
}

static char *time_s(char *p, uint32_t s) {
  uint32_t m = s / 60;
  s %= 60;
  p = num(p, m);
  *p++ = ':';
  *p++ = (char) ('0' + s / 10);
  *p++ = (char) ('0' + s % 10);
  *p = 0;
  return p;
}

static char *size_s(char *p, uint32_t n) {
  if (n >= 1024u * 1024u) { p = num(p, n / (1024u * 1024u)); *p++ = 'M'; }
  else if (n >= 1024u) { p = num(p, n / 1024u); *p++ = 'K'; }
  else { p = num(p, n); *p++ = 'B'; }
  *p = 0;
  return p;
}

static char c_title[64], c_time[24], c_stat[48], c_vol[16], c_warns[64], c_mix[48], c_info[96], c_spd[48];
static int cache_ok;

static void copy_fit(char *d, const char *s, int max) {
  int i = 0;
  for (; s && s[i] && i < max - 1; i++) d[i] = s[i];
  d[i] = 0;
}

static void text_clip(const font_t *f, int x, int y, int w, const char *s, ramp_t r) {
  gfx_clip(x, y, w, f->line + 2);
  gfx_text(f, x, y, s ? s : "", r);
  gfx_clip_off();
}

static int line_h(void) { return f26.line + 4; }
static int text_rows(void) { return (LIST_BOT - LIST_Y) / line_h(); }

/* One dynamic value: the first update after a full redraw only remembers it, later ones
 * clear and repaint the line when the text really changed. */
static void upd_value(const font_t *f, int x, int y, int w, const char *s, ramp_t r, char *slot, int cap) {
  if (!cache_ok) { copy_fit(slot, s, cap); return; }
  if (strcmp(slot, s) == 0) return;
  copy_fit(slot, s, cap);
  gfx_fill(x, y - 2, w, f->line + 4, c_bg);
  text_clip(f, x, y, w, s, r);
}

static void upd_line(const font_t *f, int x, int y, int w, const char *s, ramp_t r, char *slot, int cap) {
  if (!cache_ok) { copy_fit(slot, s, cap); return; }
  if (strcmp(slot, s) == 0) return;
  copy_fit(slot, s, cap);
  gfx_fill(x, y - 2, w, f->line + 4, c_bg);
  gfx_text(f, x, y, s, r);
}

static void draw_header(const player_view_t *v) {
  gfx_text(&f20, TX, 14, "MUSIC PLAYER  /  TEXT", r_acc);
  gfx_text_right(&f20, FB_W - TX, 20, v->build ? v->build : "", r_dim);
}

static void draw_list(const player_view_t *v) {
  gfx_fill(TX, 38, LIST_W, 1, c_dim);
  text_clip(&f20, TX, 44, LIST_W, v->path ? v->path : "/", r_dim);

  int lh = line_h();
  int rows = text_rows();
  for (int i = 0; i < rows; i++) {
    int k = v->top + i;
    if (k < 0 || k >= v->nent) break;
    int y = LIST_Y + i * lh;
    if (k == v->sel) gfx_fill(TX - 6, y - 2, LIST_W + 12, lh, c_sel);
    const char *nm = v->ent[k].name ? v->ent[k].name : "";
    text_clip(&f26, TX, y, LIST_W - 80, nm, k == v->sel ? r_sel : (v->ent[k].dir ? r_acc : r_text));
    if (!v->ent[k].dir) {
      char s[16];
      size_s(s, v->ent[k].size);
      gfx_text_right(&f20, TX + LIST_W, y + f26.line / 2, s, r_dim);
    } else {
      gfx_text_right(&f20, TX + LIST_W, y + f26.line / 2, "DIR", r_dim);
    }
  }
}

static void panel_line(int y, const char *label, const char *val, ramp_t rv) {
  char b[96], *p = b;
  while (label && *label) *p++ = *label++;
  *p = 0;
  gfx_text(&f20, PANEL_X, y, b, r_dim);
  int lw = gfx_text_width(&f20, b);
  text_clip(&f20, PANEL_X + lw + 10, y, PANEL_W - lw - 10, val, rv);
}

static void draw_panel(const player_view_t *v) {
  gfx_fill(PANEL_X - 10, 38, 1, 470, c_dim);

  text_clip(&f20, PANEL_X, Y_LABEL, PANEL_W, "NOW PLAYING", r_dim);
  text_clip(&f26, PANEL_X, Y_TITLE, PANEL_W, v->title ? v->title : "-", r_acc);

  panel_line(Y_FORMAT, "format", v->format ? v->format : "", r_text);
  panel_line(Y_ENGINE, "engine", v->engine ? v->engine : "", r_text);
  panel_line(Y_AUDIO, "audio", "48000 Hz stereo", r_text);

  if (v->now) {
    char b[96], *q = time_s(b, v->elapsed);
    if (v->total) { *q++ = ' '; *q++ = '/'; *q++ = ' '; time_s(q, v->total); }
    panel_line(Y_TIME, "time", b, r_text);
  }
  panel_line(Y_STATUS, "status", v->status ? v->status : "", r_green);
  panel_line(Y_VOLUME, "volume", "", r_text);
  { char vb[8]; num(vb, (uint32_t) (v->volume < 0 ? 0 : v->volume));
    gfx_text(&f20, PANEL_X + gfx_text_width(&f20, "volume") + 10, Y_VOLUME, vb, r_text); }
  if (v->paused) gfx_text(&f20, PANEL_X + 140, Y_VOLUME, "PAUSED", r_warn);

  if (v->warning && v->warning[0]) text_clip(&f20, PANEL_X, Y_WARN, PANEL_W, v->warning, r_warn);
  if (v->mix && v->mix[0]) text_clip(&f20, PANEL_X, Y_MIX, PANEL_W, v->mix, r_dim);

  gfx_fill(PANEL_X, Y_SEP, PANEL_W, 1, c_dim);

  {
    char ib[128], *p = ib;
    p = sc(p, "CH "); p = num(p, (uint32_t) v->channels);
    p = sc(p, "  SMP "); p = num(p, (uint32_t) v->samples);
    if (v->order || v->pattern || v->row) {
      p = sc(p, "  ORD "); p = num(p, (uint32_t) v->order);
      p = sc(p, "  PAT "); p = num(p, (uint32_t) v->pattern);
      p = sc(p, "  ROW "); p = num(p, (uint32_t) v->row);
    }
    text_clip(&f20, PANEL_X, Y_INFO, PANEL_W, ib, r_dim);
  }
  {
    char ib[64], *p = ib;
    p = sc(p, "SPD "); p = num(p, (uint32_t) v->speed);
    p = sc(p, "  BPM "); p = num(p, (uint32_t) v->bpm);
    text_clip(&f20, PANEL_X, Y_SPD, PANEL_W, ib, r_dim);
  }
}

static void draw_footer(void) {
  gfx_fill(TX, FB_H - 34, FB_W - 2 * TX, 1, c_dim);
  gfx_text(&f20, TX, FB_H - 26, "Up/Dn  Enter  Bksp  Esc  Space  A  Tab", r_dim);
}

static void redraw_all(const player_view_t *v) {
  scr_begin();
  colors();
  gfx_fill(0, 0, FB_W, FB_H, c_bg);
  draw_header(v);
  draw_list(v);
  draw_panel(v);
  draw_footer();
  scr_end();
  cache_ok = 0;
}

static void draw_full(const player_view_t *v) { redraw_all(v); }

static void update(const player_view_t *v) {
  gfx_target(v->fb);
  char b[96], *q;

  upd_value(&f26, PANEL_X, Y_TITLE, PANEL_W, v->title ? v->title : "-", r_acc, c_title, sizeof c_title);

  q = time_s(b, v->elapsed);
  if (v->total) { *q++ = ' '; *q++ = '/'; *q++ = ' '; time_s(q, v->total); }
  upd_value(&f20, PANEL_X + gfx_text_width(&f20, "time") + 10, Y_TIME,
            PANEL_W - 60, b, r_text, c_time, sizeof c_time);

  upd_value(&f20, PANEL_X + gfx_text_width(&f20, "status") + 10, Y_STATUS,
            PANEL_W - 90, v->status ? v->status : "", r_green, c_stat, sizeof c_stat);

  {
    char vb[8];
    num(vb, (uint32_t) (v->volume < 0 ? 0 : v->volume));
    upd_line(&f20, PANEL_X + gfx_text_width(&f20, "volume") + 10, Y_VOLUME, 120, vb, r_text, c_vol, sizeof c_vol);
    static int last_paused = -1;
    if (cache_ok && last_paused != v->paused) {
      gfx_fill(PANEL_X + 140, Y_VOLUME - 2, 120, f20.line + 4, c_bg);
      if (v->paused) gfx_text(&f20, PANEL_X + 140, Y_VOLUME, "PAUSED", r_warn);
    }
    last_paused = v->paused;
  }

  upd_value(&f20, PANEL_X, Y_WARN, PANEL_W, (v->warning && v->warning[0]) ? v->warning : "",
            r_warn, c_warns, sizeof c_warns);
  upd_value(&f20, PANEL_X, Y_MIX, PANEL_W, (v->mix && v->mix[0]) ? v->mix : "",
            r_dim, c_mix, sizeof c_mix);

  {
    char ib[128], *p = ib;
    p = sc(p, "CH "); p = num(p, (uint32_t) v->channels);
    p = sc(p, "  SMP "); p = num(p, (uint32_t) v->samples);
    if (v->order || v->pattern || v->row) {
      p = sc(p, "  ORD "); p = num(p, (uint32_t) v->order);
      p = sc(p, "  PAT "); p = num(p, (uint32_t) v->pattern);
      p = sc(p, "  ROW "); p = num(p, (uint32_t) v->row);
    }
    upd_line(&f20, PANEL_X, Y_INFO, PANEL_W, ib, r_dim, c_info, sizeof c_info);
  }
  {
    char ib[64], *p = ib;
    p = sc(p, "SPD "); p = num(p, (uint32_t) v->speed);
    p = sc(p, "  BPM "); p = num(p, (uint32_t) v->bpm);
    upd_line(&f20, PANEL_X, Y_SPD, PANEL_W, ib, r_dim, c_spd, sizeof c_spd);
  }
  cache_ok = 1;
}

static void update_list(const player_view_t *v) { redraw_all(v); }

static void progress(const player_view_t *v) {
  if (!v->now || v->playing) return;
  char b[32], *p = b;
  p = sc(p, "loading ");
  if (v->total_pos) p = num(p, v->has_pos ? (uint32_t) ((uint64_t) 100 * v->cur / v->total_pos) : 0);
  else *p++ = '0';
  *p++ = '%';
  *p = 0;
  gfx_target(v->fb);
  gfx_fill(PANEL_X, 236, PANEL_W, 22, c_bg);
  gfx_text(&f20, PANEL_X, 240, b, r_warn);
}

static int init(void) { return 0; }

const ui_skin_t skin_text = { "text", init, draw_full, update, progress, update_list, text_rows, NULL, NULL };
