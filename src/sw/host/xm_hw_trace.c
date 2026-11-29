// Host trace of the XM hardware-mixer driver (xm_fpga.c with IT_HW_MIX=1):
// per tracker tick it records the eight state words of all 32 slots plus the
// expanded sample arena, so src/sim/mixer2/tb_xm_trace.cpp can play the same
// words through the real Verilator model of the TDM mixer.
//
//   cc -O2 -DHOST -DIT_HW_MIX=1 -I<src/sw> -I<src/sw/fatfs> -o xm_hw_trace xm_hw_trace.c
//   ./xm_hw_trace song.xm out.xmt [ticks]
//
// No MMIO and no audio FIFO: the fake register file always reports "accepted"
// and the virtual R_US only has to make the 1 ms setup wait terminate.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <sys/mman.h>

#include "fpga.h"
#include "audio.h"
#include "mixer.h"
#include "mmio.h"

static uint32_t regs[64];
static uint32_t vus;

uint32_t host_cycles(void) { return vus; }
volatile uint32_t *host_reg(uint32_t off) { return &regs[(off >> 2) & 63]; }

/* the busy-wait in xm_hw_setup() needs R_US to move; one microsecond per read
   is enough and keeps the virtual clock monotonic */
uint32_t xm_trace_us(void) { return vus++; }

/* the CPU-free host build has no live cycle counter either: the driver spins
   on R_CYCLES while eng_clr reaches the core, one tick per read is enough */
static uint32_t vcyc;
uint32_t xm_trace_cyc(void) { return vcyc++; }

void info_note(int ch, int note, int ins, int vol)
{ (void) ch; (void) note; (void) ins; (void) vol; }

/* the analyzer and the per-channel VU that the audio path references */
int16_t an_buf[512];
uint16_t an_wr;
void info_channel(int ch, int level) { (void) ch; (void) level; }
void info_channel_reset(void) { }

/* the hardware path never resamples or draws the analyzer, but they must link */
#include "resample.h"
void rs_init(rs_t *rs, uint32_t rate) { (void) rs; (void) rate; }
int  rs_frame(rs_t *rs, int16_t l, int16_t r, int16_t out[2][2])
{ (void) rs; (void) l; (void) r; (void) out; return 0; }
void analysis_bands(uint8_t *out, int n) { (void) out; (void) n; }

int      audio_free(void) { return 4096; }
void     audio_write(int16_t l, int16_t r) { (void) l; (void) r; }
void     mixer_write(int16_t l, int16_t r) { (void) l; (void) r; }
void     mixer_write_noana(int16_t l, int16_t r) { (void) l; (void) r; }
void     mixer_write_it(int16_t l, int16_t r) { (void) l; (void) r; }
void     mixer_reset(void) { }
int      audio_rate(void) { return 48000; }
int      audio_set_rate(int hz) { (void) hz; return 48000; }
int      audio_rate_test(void) { return 48000; }
uint32_t audio_written(void) { return 0; }
uint16_t audio_drop(void) { return 0; }
uint16_t audio_under(void) { return 0; }

int src_read(play_src_t *s, uint32_t off, void *buf, uint32_t n, UINT *got)
{
  FILE *f = (FILE *) (void *) s->f;
  if (!f) { if (got) *got = 0; return -1; }
  if (fseek(f, (long) off, SEEK_SET) != 0) { if (got) *got = 0; return -1; }
  size_t r = fread(buf, 1, n, f);
  if (got) *got = (UINT) r;
  return r ? 0 : -1;
}

#undef R_US
#define R_US xm_trace_us()
#undef R_CYCLES
#define R_CYCLES xm_trace_cyc()

#include "xm_fpga.c"

#define TRACE_MAX 8192

typedef struct { uint32_t frames, seek; uint32_t w[256]; } tstate_t;
static tstate_t *ticks;
static int nticks;

static void snapshot(void)
{
  if (nticks >= TRACE_MAX) return;
  tstate_t *t = &ticks[nticks++];
  t->frames = xm_hw_frames;
  t->seek = 0;
  for (int v = 0; v < 32; v++) if (xm_hw_seek[v]) t->seek |= (uint32_t) 1u << v;
  for (int v = 0; v < 32; v++)
    for (int k = 0; k < 8; k++)
      t->w[v * 8 + k] = xm_hw_shadow[v][k];
}

int main(int argc, char **argv)
{
  if (argc < 3) {
    fprintf(stderr, "usage: %s song.xm out.xmt [seconds]\n", argv[0]);
    return 2;
  }
  int secs = argc > 3 ? atoi(argv[3]) : 5;
  if (secs < 1) secs = 1;

  void *sd = mmap((void *) 0x10000000u, 32u << 20, PROT_READ | PROT_WRITE,
                  MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
  if (sd == MAP_FAILED) { perror("mmap sdram"); return 1; }
  regs[0xbc >> 2] = 1;                       /* R_SDRAM ready */

  FILE *f = fopen(argv[1], "rb");
  if (!f) { perror(argv[1]); return 1; }
  fseek(f, 0, SEEK_END);
  long n = ftell(f);
  fseek(f, 0, SEEK_SET);
  if (n <= 0) { fprintf(stderr, "empty\n"); return 1; }

  play_src_t src;
  memset(&src, 0, sizeof src);
  src.f = (FIL *) (void *) f;

  if (fpga_xm_start(&src, (uint32_t) n, NULL) != 0) {
    fprintf(stderr, "xm: %s\n", fpga_xm_error());
    return 1;
  }
  if (getenv("XM_HW_DIAG"))
    fprintf(stderr, "XM_HW_DIAG %s\n", xm_fpga_hw_diag());
  if (!xm_hw) {
    /* r2 stereo or a ping-pong loop that cannot be mirrored (too short, or a
       mirror that does not fit the 16-bit length even after decimation),
       r3 a loop that would collapse under decimation, r4 address,
       r5 boundary, r6 no arena, r7 channels > 32, r8 no mixer window */
    fprintf(stderr, "fallback to software, reason r%d\n", xm_hw_reason);
    return 3;
  }
  ticks = calloc(TRACE_MAX, sizeof(tstate_t));
  if (!ticks) return 1;

  snapshot();                                 /* row 0, committed by start */
  /* the driver advances its software positions by the engine frame counter
     (MIX_FRAMES, 0xFC); with no engine here, count the scheduled ticks */
  MIX_FRAMES = xm_hw_frames;
  uint64_t total = xm_hw_frames;
  while (X.active && nticks < TRACE_MAX && total < (uint64_t) secs * 48000ull) {
    xm_hw_tick();
    MIX_FRAMES += xm_hw_frames;
    total += xm_hw_frames;
    snapshot();
  }
  fprintf(stderr, "ticks %d, %llu frames, channels %d, reason %d\n",
          nticks, (unsigned long long) total, X.chn, xm_hw_reason);

  /* seek accounting: how often a tick resends W0, how far it moves a voice
     backwards (the audible "hold back") and how often the value is unchanged */
  {
    uint64_t seeks = 0, back = 0, back_frames = 0, fwd = 0, same = 0;
    uint64_t act_ticks = 0, commits = 0;
    uint32_t max_per_tick = 0, max_back = 0, max_commits = 0;
    uint32_t vseeks[32] = {0}, vact[32] = {0};
    uint32_t lastw0[32] = {0};
    uint8_t lastact[32] = {0};
    for (int t = 0; t < nticks; t++) {
      uint32_t per = 0;
      uint32_t c = 0;
      for (int v = 0; v < 32; v++) {
        const uint32_t *w = &ticks[t].w[v * 8];
        int act = (int) (w[4] & 1u);
        c += (uint32_t) 1u;                    /* placeholder, replaced below */
        if (act) { act_ticks++; vact[v]++; }
        if ((ticks[t].seek >> v) & 1u) {
          per++; seeks++; vseeks[v]++;
          if (lastact[v] && act) {
            int32_t d = (int32_t) (w[0] - lastw0[v]);
            if (d == 0) same++;
            else if (d < 0) {
              uint32_t b = (uint32_t) (-(int64_t) d);
              back++; back_frames += (b + 0x8000u) >> 16;
              if (b > max_back) max_back = b;
              if (getenv("XM_TRACE_BACK") && back <= 40) {
                xchan_t *cc = (v < X.chn) ? &X.ch[v] : 0;
                fprintf(stderr, "  back t%d v%d %u->%u frames (%u), note %d eff %02x%02x\n",
                        t, v, (unsigned) (lastw0[v] >> 16), (unsigned) (w[0] >> 16),
                        (unsigned) ((b + 0x8000u) >> 16),
                        cc ? cc->note : -1, cc ? cc->eff : 0, cc ? cc->par : 0);
              }
            } else fwd++;
          }
        }
        lastw0[v] = w[0];
        lastact[v] = (uint8_t) act;
      }
      if (per > max_per_tick) max_per_tick = per;
      (void) c;
    }
    commits = 0;
    for (int t = 0; t < nticks; t++) { (void) t; }
    if (getenv("XM_TRACE_VSEEKS"))
      for (int v = 0; v < 32; v++)
        if (vseeks[v])
          fprintf(stderr, "  v%-2d seeks %u in %u active ticks\n", v, vseeks[v], vact[v]);
    fprintf(stderr,
            "seeks %llu (%.3f per active voice per tick, max %u/tick)\n"
            "w0 same %llu, forward %llu, backward %llu (%.1f frames total, max %u frames = %.1f ms)\n"
            "active voice-ticks %llu\n",
            (unsigned long long) seeks,
            act_ticks ? (double) seeks / (double) act_ticks : 0.0, max_per_tick,
            (unsigned long long) same, (unsigned long long) fwd,
            (unsigned long long) back, (double) back_frames,
            (max_back + 0x8000u) >> 16, (double) (((max_back + 0x8000u) >> 16) * 1000.0 / 48000.0),
            (unsigned long long) act_ticks);
  }

  uint32_t maxw = (uint32_t) ((n + 1) / 2);
  for (int t = 0; t < nticks; t++)
    for (int v = 0; v < 32; v++) {
      const uint32_t *w = &ticks[t].w[v * 8];
      uint32_t len = w[4] >> 16;
      if (!len || !w[7]) continue;
      if (w[7] + len > maxw) maxw = w[7] + len;
    }
  fprintf(stderr, "sample arena: %u words (%.1f MB)\n", maxw, maxw * 2.0 / 1048576.0);

  FILE *o = fopen(argv[2], "wb");
  if (!o) { perror(argv[2]); return 1; }
  fwrite("XMT1", 1, 4, o);
  uint32_t hdr[3] = { 1u, maxw, (uint32_t) nticks };
  fwrite(hdr, 4, 3, o);
  for (int t = 0; t < nticks; t++) {
    uint32_t h2[2] = { ticks[t].frames, ticks[t].seek };
    fwrite(h2, 4, 2, o);
    fwrite(ticks[t].w, 4, 256, o);
  }
  fwrite((const void *) 0x10000000u, 2, maxw, o);
  fclose(o);
  fclose(f);
  fprintf(stderr, "wrote %s\n", argv[2]);
  return 0;
}
