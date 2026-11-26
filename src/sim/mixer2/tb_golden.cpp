// Bit-exact check of the TDM mixer against a C model of fastmix (16-bit samples).
//   src/sim/mixer2/run.sh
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
static int frame(int *r){
  d->tick=1; tick(); d->tick=0;
  for(int i=0;i<4000;i++){ tick(); if(d->out_valid){ *r=(int)(short)d->out_r; d->out_ready=1; tick(); d->out_ready=0; return 0; } }
  return -1;
}
struct G { uint32_t pos; int32_t step; uint16_t gl, gr, len, ls, le; int loop, active; };
static int golden(G *g, int *out){
  int idx = g->pos >> 16;
  int frac = g->pos & 0xffff;
  if (!g->active) { *out = 0; return 0; }
  if (idx >= g->len && !g->loop) { g->active = 0; *out = 0; return 0; }
  int s0 = smp[idx & 1023];
  int nx = idx + 1;
  if (g->loop && g->le > g->ls) { if (nx >= g->le) nx = g->ls; }
  else if (nx >= g->len) nx = idx;
  int s1 = smp[nx & 1023];
  int s = s0 + (((s1 - s0) * (frac >> 1)) >> 15);
  int32_t acc = (int32_t)(s * (int)(g->gl >> 8));
  int32_t x = acc >> 8;
  if (x > 32767) x = 32767; else if (x < -32768) x = -32768;
  *out = x;

  int64_t p = (int64_t) g->pos + g->step;
  if (g->loop && g->le > g->ls) {
    int64_t E = (int64_t) g->le << 16, S = (int64_t) g->ls << 16, L = E - S;
    for (int k = 0; k < 8 && p >= E; k++) p -= L;
    for (int k = 0; k < 8 && p < S; k++) p += L;
    if (p < 0) p = 0;
  } else if (p >= ((int64_t) g->len << 16)) {
    p = (int64_t) g->len << 16;
  } else if (p < 0) p = 0;
  g->pos = (uint32_t) p;
  return 0;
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
  int fails=0, frames=0;
  for(int t=0;t<40;t++){
    G g; g.len=32+rand()%48; g.loop=rand()&1; g.ls=4+rand()%(g.len-8); g.le=g.ls+4+rand()%(g.len-g.ls-4);
    if(g.le>g.len) g.le=g.len;
    uint32_t llen = (uint32_t)(g.le-g.ls)<<16;
    if(g.loop){
      g.pos = ((uint32_t) g.ls << 16) + (((uint32_t) (rand() % (g.le - g.ls))) << 16) + (rand() & 0xffff);
      if (g.pos >= (((uint32_t) g.le) << 16)) g.pos = (uint32_t) g.ls << 16;
      if(rand()&1) g.step=(int32_t)(0x8000+rand()%(llen-0x8000));
      else g.step=-(int32_t)(0x8000+rand()%(llen-0x8000));
    } else {
      g.pos=0;
      g.step=(int32_t)(0x8000+rand()%0x28000);
    }
    g.gl=g.gr=(uint16_t)(0x4000+rand()%0x7000);
    g.active=1;
    cfg(0,g.pos); cfg(1,(uint32_t)g.step); cfg(2,(uint32_t)g.gl|((uint32_t)g.gr<<16));
    cfg(3,(uint32_t)(g.ls|(g.le<<12)));
    cfg(4,((uint32_t)g.len<<16)|(uint32_t)(1 | (g.loop?4:0)));
    for(int f=0;f<64;f++){

      int r, gr; if(frame(&r)) { printf("no frame\n"); return 1; }
      golden(&g,&gr); frames++;
      if(r!=gr){ printf("t=%d f=%d rtl=%d gold=%d (pos=%08x step=%08x len=%d loop=%d %d..%d)\n",t,f,r,gr,g.pos,(uint32_t)g.step,g.len,g.loop,g.ls,g.le); if(++fails>5) return 1; }
      if(!g.active && f>2) break;
    }
  }
  printf("frames=%d fails=%d\n",frames,fails);
  d->final();
  return fails?1:0;
}
