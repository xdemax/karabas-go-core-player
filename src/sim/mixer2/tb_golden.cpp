// Bit-exact check of the TDM mixer against a C model (16-bit samples, 2-4 voices,
// stereo, loop wrap with |step| = 1..4x the loop length, random out_ready stalls,
// per-frame gain ramps with snap to the target, full-scale gain and step=0).
//   src/sim/mixer2/run.sh
//
// State words (see mixer_tdm_bram.v): 0 pos, 1 step, 2 gains, 3 loop, 4 len/flags,
// 5 ramp {len, delta_r, delta_l}, 6 targets {target_l, target_r}. The host stores
// gain >> 1 (Q7.8); the MAC uses gain[15:7], so the golden model must use the same
// stored value.
#include "Vmixer_tdm_bram.h"
#include "verilated.h"
#include <cstdio>
#include <cstdlib>
#include <cstdint>
#include <cmath>

static Vmixer_tdm_bram *d;
static int16_t smp[1024];
static void tick(){ d->clk=1; d->eval(); d->clk=0; d->eval(); }
static void cfg(int a, uint32_t v){ d->cfg_we=1; d->cfg_addr=a; d->cfg_data=v; tick(); d->cfg_we=0; }
static void wait_idle(void){
  for(int i=0;i<4000;i++){ tick(); if(!d->busy && !d->out_valid) return; }
}

/* one mixer frame: pulse tick, wait for out_valid, optionally hold out_ready low */
static int frame(int *l, int *r, int stall){
  d->tick=1; tick(); d->tick=0;
  for(int i=0;i<4000 && !d->out_valid;i++) tick();
  if(!d->out_valid) return -1;
  *l=(int)(short)d->out_l; *r=(int)(short)d->out_r;
  for(int i=0;i<stall;i++) tick();          /* out_ready stays 0: the frame is held */
  d->out_ready=1; tick(); d->out_ready=0;
  return 0;
}

struct G {
  uint32_t pos;
  int32_t step;
  uint16_t gl, gr;                 /* stored Q7.8, gain >> 1 */
  uint16_t len, ls, le;
  int loop, active, pp;
  uint16_t tl, tr;                 /* ramp target, stored Q7.8 */
  int16_t dl, dr;                  /* per-frame delta, stored Q7.8 */
  uint8_t rlen;                    /* frames left in the ramp */
};

static int16_t smp_at(int idx){ return smp[idx & 1023]; }

/* the C model of the RTL: read the sample at pos, then advance pos. The ramp is
   applied as in fastmix.c: gain += delta before the MAC, and the gain snaps to the
   target for the next frame once the last ramp frame has been mixed. */
static void golden_frame(G *g, int n, int *ol, int *or_){
  int64_t acc_l=0, acc_r=0;
  for(int i=0;i<n;i++){
    if(!g[i].active) continue;
    G &v=g[i];
    int idx  = (int)(v.pos >> 16);
    int frac = (int)(v.pos & 0xffff);
    int lp   = v.loop && (v.le > v.ls);
    int pp   = lp && v.pp;
    int nx   = idx + 1;
    /* ping-pong at the last forward frame: fastmix slow_frame takes s1 = s0,
       a plain forward loop reads loop_start */
    if(pp){ if(nx >= v.le) nx = idx; }
    else if(lp){ if(nx >= v.le) nx = v.ls; }
    else if(nx >= v.len) nx = idx;
    int s = smp_at(idx) + (int)(((int64_t)(smp_at(nx) - smp_at(idx)) * (frac >> 1)) >> 15);

    int gl8 = v.gl, gr8 = v.gr;
    if(v.rlen){
      if(v.rlen == 1){ gl8 = v.tl; gr8 = v.tr; v.gl = v.tl; v.gr = v.tr; }
      else {
        int nl = (int)v.gl + v.dl, nr = (int)v.gr + v.dr;
        if(nl < 0) nl = 0; else if(nl > 0xffff) nl = 0xffff;
        if(nr < 0) nr = 0; else if(nr > 0xffff) nr = 0xffff;
        v.gl = (uint16_t)nl; v.gr = (uint16_t)nr;
        gl8 = v.gl; gr8 = v.gr;
      }
      v.rlen--;
    }
    acc_l += (int64_t)s * (int64_t)(gl8 >> 7);       /* gain[15:7] */
    acc_r += (int64_t)s * (int64_t)(gr8 >> 7);

    int64_t p = (int64_t)v.pos + v.step;
    if(pp){
      /* reflect at both bounds, up to 7 times, flipping the direction (step
         sign) exactly like the RTL; 2*bound - pos - 1 in 64-bit */
      int64_t S=(int64_t)v.ls<<16, E=(int64_t)v.le<<16;
      int k=0;
      while(k<7){
        if(v.step >= 0 && p>=E){ p = 2*E - p - 1; v.step = -v.step; k++; }
        else if(v.step < 0 && p<S){ p = 2*S - p - 1; v.step = -v.step; k++; }
        else break;
      }
    } else if(lp){
      int64_t S=(int64_t)v.ls<<16, E=(int64_t)v.le<<16, L=E-S;
      int k=0;
      for(; k<7 && p>=E; k++) p -= L;               /* the RTL allows 7 folds */
      for(; k<7 && p<S && v.step<0; k++) p += L;
    } else if(p >= ((int64_t)v.len<<16) || p < 0){
      v.active = 0;                                 /* this frame still contributes */
      p = (p < 0) ? 0 : ((int64_t)v.len<<16);
    }
    v.pos = (uint32_t)p;
  }
  int64_t xl = acc_l >> 8, xr = acc_r >> 8;
  *ol  = xl >  32767 ?  32767 : xl < -32768 ? -32768 : (int)xl;
  *or_ = xr >  32767 ?  32767 : xr < -32768 ? -32768 : (int)xr;
}

static G mk(uint32_t pos, int32_t step, int gl_eff, int gr_eff,
            uint16_t len, uint16_t ls, uint16_t le, int loop){
  G g;
  if(len > 1000) len = 1000;                        /* keep idx+1 inside the sample RAM */
  if(le > len) le = len;
  g.pos=pos; g.step=step;
  g.gl=(uint16_t)(gl_eff>>1); g.gr=(uint16_t)(gr_eff>>1);   /* Q7.8 storage */
  g.len=len; g.ls=ls; g.le=le; g.loop=loop; g.active=1; g.pp=0;
  g.tl=g.gl; g.tr=g.gr; g.dl=0; g.dr=0; g.rlen=0;
  return g;
}

/* start a gain ramp: delta = (target - gain) / len, integer like fastmix */
static void ramp(G &g, int tl_eff, int tr_eff, int len){
  g.tl=(uint16_t)(tl_eff>>1); g.tr=(uint16_t)(tr_eff>>1);
  int dl = (int)g.tl-(int)g.gl, dr = (int)g.tr-(int)g.gr;
  int ad = (dl<0?-dl:dl) > (dr<0?-dr:dr) ? (dl<0?-dl:dl) : (dr<0?-dr:dr);
  if (len < 1) len = 1;
  /* the W5 delta is 13-bit signed; a longer ramp keeps it in range */
  while (len < 63 && ad / len > 4095) len++;
  g.rlen=(uint8_t)len;
  g.dl=(int16_t)(dl/len);
  g.dr=(int16_t)(dr/len);
}

static void program(int voice, const G &g){
  cfg(voice*8+0, g.pos);
  cfg(voice*8+1, (uint32_t)g.step);
  cfg(voice*8+2, (uint32_t)g.gl | ((uint32_t)g.gr<<16));
  cfg(voice*8+3, (uint32_t)g.ls | ((uint32_t)g.le<<16));
  cfg(voice*8+4, ((uint32_t)g.len<<16) | (uint32_t)((g.active?1u:0u) | (g.loop?4u:0u) | (g.pp?16u:0u)));
  cfg(voice*8+5, ((uint32_t)(g.rlen&0x3f)<<26) |
                 ((uint32_t)((uint16_t)g.dr&0x1fff)<<13) |
                 (uint32_t)((uint16_t)g.dl&0x1fff));
  cfg(voice*8+6, ((uint32_t)g.tl<<16) | (uint32_t)g.tr);   /* W6 = {target_l, target_r} */
}

static int run_case(const char *name, G *v, int nv, int nframes){
  wait_idle();
  for(int i=0;i<4;i++){
    if(i<nv) program(i, v[i]);
    else { G off=mk(0,0,0,0,16,0,0,0); off.active=0; program(i, off); }
  }
  int fails=0, ol, orr;
  for(int f=0; f<nframes; f++){
    int stall = rand()&3;                           /* backpressure now and then */
    if(frame(&ol,&orr,stall)){ printf("%s: no frame at f=%d\n", name, f); return 1; }
    int gl, gr;
    golden_frame(v, nv, &gl, &gr);
    if(ol!=gl || orr!=gr){
      printf("%s f=%d rtl=%d/%d gold=%d/%d\n", name, f, ol, orr, gl, gr);
      if(++fails>5) return fails;
    }
  }
  return fails;
}

int main(int argc,char**argv){
  VerilatedContext ctx; ctx.commandArgs(argc,argv);
  d=new Vmixer_tdm_bram(&ctx);
  d->reset=1; d->tick=0; d->cfg_we=0; d->smp_we=0; d->out_ready=0;
  tick(); tick(); d->reset=0; tick();
  for(int i=0;i<1024;i++){ smp[i]=(int16_t)(int)(6000.0*sin(i*0.031)+2000.0*sin(i*0.37)); }
  for(int i=0;i<1024;i++){ d->smp_we=1; d->smp_addr=i; d->smp_data=(uint16_t)smp[i]; tick(); }
  d->smp_we=0;
  srand(1234);
  int fails=0;

  {   /* two voices, forward, no loop, different gains and positions */
    G v[2];
    v[0]=mk(0u<<16, 2<<16, 0x4000, 0x2000, 64, 0, 0, 0);
    v[1]=mk((10u<<16)+0x8000, (3<<16)/2, 0x3000, 0x5000, 48, 0, 0, 0);
    fails += run_case("forward2", v, 2, 60);
  }
  {   /* three voices: |step| = 2x and 3x the loop length, plus a plain voice */
    G v[3];
    v[0]=mk((8u<<16)+0x4000,  2*(8<<16), 0x6000, 0x6000, 32, 8, 16, 1);
    v[1]=mk((4u<<16)+0x1000,  3*(36<<16), 0x2800, 0x3800, 48, 4, 40, 1);
    v[2]=mk(0, 1<<16, 0x2000, 0x2000, 40, 0, 0, 0);
    fails += run_case("loopmul3", v, 3, 80);
  }
  {   /* four voices: reverse |step| = 3x, forward 4x, clipping gains */
    G v[4];
    v[0]=mk((16u<<16), -3*(8<<16), 0x8000, 0x4000, 32, 8, 16, 1);
    v[1]=mk((4u<<16),   4*(16<<16), 0xFFFF, 0xFFFF, 24, 4, 20, 1);
    v[2]=mk((30u<<16)+0x2000, -(1<<16), 0x3000, 0x7000, 32, 0, 0, 0);
    v[3]=mk(0, 1<<16, 0x4000, 0x10000, 40, 0, 0, 0);   /* 0x10000 = full scale */
    fails += run_case("four", v, 4, 80);
  }
  {   /* gain ramps with snap: uneven deltas, fade to silence, full scale, step=0 */
    G v[3];
    v[0]=mk(0, 3<<16, 0x2000, 0x6000, 80, 0, 0, 0);
    ramp(v[0], 0x6000, 0xA000, 12);      /* delta does not divide the distance */
    v[1]=mk((5u<<16)+0x4000, (1<<16)/2, 0x8000, 0x8000, 60, 0, 0, 0);
    ramp(v[1], 0x8000, 0x0000, 20);      /* right channel fades to zero */
    v[2]=mk(2u<<16, 0, 0x4000, 0x4000, 40, 0, 0, 0);
    ramp(v[2], 0x10000, 0x10000, 9);     /* full-scale target, step=0 */
    fails += run_case("ramp_snap", v, 3, 80);
  }
  {   /* one-frame ramp: the frame must land exactly on the target even if delta is 0 */
    G v[1];
    v[0]=mk(0, 1<<16, 0x4000, 0x4000, 16, 0, 0, 0);
    v[0].tl=0x8000; v[0].tr=0x8000; v[0].rlen=1; v[0].dl=0; v[0].dr=0;
    fails += run_case("ramp_one_frame", v, 1, 6);
    v[0]=mk(0, 1<<16, 0x4000, 0x4000, 16, 0, 0, 0);
    ramp(v[0], 0, 0, 4);                       /* fade to zero, last frame lands on 0 */
    fails += run_case("ramp_fade_zero", v, 1, 8);
  }

  {   /* ramp across loop wrap and reverse, snap with zero and negative deltas */
    G v[2];
    v[0]=mk((10u<<16)+0x2000, -2*(4<<16), 0x3000, 0x1000, 24, 4, 20, 1);
    ramp(v[0], 0x7000, 0x5000, 7);
    v[1]=mk(0, 1<<16, 0xFFFF, 0x10000, 32, 0, 0, 0);
    ramp(v[1], 0x10000, 0x2000, 15);
    fails += run_case("ramp_loop", v, 2, 60);
  }
  {   /* random mix: 2-4 voices, loops with step 1..4x loop length, random ramps */
    for(int c=0;c<6;c++){
      G v[4];
      int nv = 2 + (rand()%3);
      for(int i=0;i<nv;i++){
        int len = 48 + rand()%40;
        int ls  = 2 + rand()%(len-8);
        int le  = ls + 4 + rand()%(len-ls-2);
        int loop= rand()&1;
        uint32_t pos; int32_t step;
        if(loop){
          int L = le-ls, mult = 1 + rand()%4;
          pos  = ((uint32_t)ls<<16) + ((uint32_t)(rand()%L)<<16) + (uint32_t)(rand()&0xffff);
          step = (int32_t)((int64_t)mult * ((int64_t)L<<16));
          if(rand()&1) step = -step;
          if(step==0) step = 1<<16;
        } else {
          pos  = (uint32_t)(rand()%((len-4)<<16));
          step = (int32_t)((1+rand()%3)<<16);
          if(rand()&1) step = -step;
        }
        uint16_t gl = (uint16_t)(0x1000 + rand()%0xE000);
        uint16_t gr = (uint16_t)(0x1000 + rand()%0xE000);
        v[i]=mk(pos, step, gl, gr, (uint16_t)len, (uint16_t)ls, (uint16_t)le, loop);
        if(rand()&1) ramp(v[i], rand()%0x10001, rand()%0x10001, 9+rand()%24);
      }
      char name[32]; snprintf(name,sizeof(name),"rand%d",c);
      fails += run_case(name, v, nv, 70);
    }
  }
  unsigned legacy_frames = (unsigned)d->frames;
  printf("fails=%d frames=%u\n", fails, legacy_frames);

  /* ---- M3c: ping-pong loops (word4 bit 4) ------------------------------- */
  int ppfails = 0;
  {   /* forward, fractional step, reflections at both ends; plus a ramp so
         the extra step write shares the frame with the gain/ramp writes */
    G v[2];
    v[0]=mk((10u<<16)+0x3000, (3<<16)/2, 0x5000, 0x3000, 64, 8, 24, 1);
    v[0].pp=1;
    ramp(v[0], 0x8000, 0x1000, 10);
    v[1]=mk(0, 1<<16, 0x2000, 0x2000, 40, 0, 0, 0);
    ppfails += run_case("pp_fwd_frac", v, 2, 120);
  }
  {   /* reverse, fractional step: reflection at loop_start first */
    G v[2];
    v[0]=mk((20u<<16)+0x1000, -(1<<16) - (1<<14), 0x4000, 0x6000, 48, 8, 24, 1);
    v[0].pp=1;
    v[1]=mk((4u<<16)+0x8000, (1<<16)/2, 0x3000, 0x3000, 32, 4, 20, 1);
    v[1].pp=1;
    ppfails += run_case("pp_rev_frac", v, 2, 120);
  }
  {   /* |step| > loop length: several reflections inside one frame */
    G v[2];
    v[0]=mk((10u<<16), 3*(16<<16) + (1<<15), 0x6000, 0x2000, 64, 8, 24, 1);
    v[0].pp=1;
    v[1]=mk((14u<<16)+0x4000, -(2*(16<<16) + (1<<15)), 0x2000, 0x6000, 64, 8, 24, 1);
    v[1].pp=1;
    ppfails += run_case("pp_multireflect", v, 2, 80);
  }
  printf("pp_fails=%d pp_frames=%u total_frames=%u\n",
         ppfails, (unsigned)d->frames - legacy_frames, (unsigned)d->frames);

  fails += ppfails;
  d->final();
  return fails?1:0;
}
