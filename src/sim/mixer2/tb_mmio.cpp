#include "Vmixer_mmio.h"
#include "verilated.h"
#include <cstdio>
static Vmixer_mmio *d;
static void tick(){ d->clk=1; d->eval(); d->clk=0; d->eval(); }
static void wr(int a,unsigned v){ d->sel=1; d->we=1; d->addr=a; d->wdat=v; tick(); d->sel=0; d->we=0; }
static unsigned rd(int a){ d->sel=1; d->we=0; d->addr=a; d->eval(); unsigned v=d->rdat; d->sel=0; d->eval(); return v; }
int main(int argc,char**argv){
  VerilatedContext ctx; ctx.commandArgs(argc,argv);
  d=new Vmixer_mmio(&ctx);
  d->reset=1; d->tick=0; d->sel=0; d->we=0; d->smp_we=0; d->out_ready=1; tick(); tick(); d->reset=0; tick();
  for(int i=0;i<32;i++){ d->smp_we=1; d->smp_addr=i; d->smp_data=i*10; tick(); }
  d->smp_we=0;
  wr(0,0); wr(1,0); wr(3,1);
  wr(0,1); wr(1,0x10000); wr(3,1);
  wr(0,2); wr(1,0x8000|(0x8000<<16)); wr(3,1);
  wr(0,3); wr(1,0); wr(3,1);
  wr(0,4); wr(1,(16u<<16)|1u); wr(3,1);
  d->tick=1; tick(); d->tick=0;
  /* while the engine is busy, commit pos=8, then overwrite the shadow with pos=12.
     The pending commit must apply the captured pos=8, not 12. */
  wr(0,0); wr(1,8); wr(3,1);
  wr(0,0); wr(1,12);
  for(int i=0;i<2000;i++){ tick(); if(d->out_valid){ printf("frame %u l=%d r=%d\n",(unsigned)d->frames,(int)(short)d->out_l,(int)(short)d->out_r); d->out_ready=1; tick(); d->out_ready=0; break; } }
  d->tick=1; tick(); d->tick=0;
  for(int i=0;i<2000;i++){ tick(); if(d->out_valid){ int l=(int)(short)d->out_l; printf("next l=%d (expect 40)\n",l); d->out_ready=1; tick(); d->out_ready=0; break; } }
  printf("status=%08x frames=%u\n", rd(2), rd(7));
  d->final(); return 0;
}
