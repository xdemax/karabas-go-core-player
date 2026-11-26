// MMIO/commit window of the TDM mixer: one voice, six state words, a commit that
// arrives while the engine is busy must be applied (with the captured idx/shadow)
// before the next frame, and that frame must use the new position.
//   src/sim/mixer2/run_mmio.sh
#include "Vmixer_mmio.h"
#include "verilated.h"
#include <cstdio>

static Vmixer_mmio *d;
static int fails = 0;
static void tick(){ d->clk=1; d->eval(); d->clk=0; d->eval(); }
static void wr(int a,unsigned v){ d->sel=1; d->we=1; d->addr=a; d->wdat=v; tick(); d->sel=0; d->we=0; }
static unsigned rd(int a){ d->sel=1; d->we=0; d->addr=a; d->eval(); unsigned v=d->rdat; d->sel=0; d->eval(); return v; }
static void check(const char *what,int got,int want){
  printf("%s: got %d want %d %s\n", what, got, want, got==want?"OK":"FAIL");
  if (got != want) fails++;
}

/* write one state word (0=pos, 1=step, 2=gain, 3=loop, 4=len/flags, 5=ramp) */
static void setw(int w,unsigned v){
  wr(0,w); wr(1,v); wr(3,1);
  for(int i=0;i<8 && (rd(3)&1);i++) tick();   /* wait for the commit slot */
}

/* wait for the frame the engine is already producing */
static int wait_frame(int *l,int *r){
  for(int i=0;i<4000;i++){
    if(d->out_valid){
      *l=(int)(short)d->out_l; *r=(int)(short)d->out_r;
      d->out_ready=1; tick(); d->out_ready=0;
      return 0;
    }
    tick();
  }
  return -1;
}

/* start a frame (one tick pulse) and wait for it */
static int frame(int *l,int *r){
  d->tick=1; tick(); d->tick=0;
  return wait_frame(l,r);
}

int main(int argc,char**argv){
  VerilatedContext ctx; ctx.commandArgs(argc,argv);
  d=new Vmixer_mmio(&ctx);
  d->reset=1; d->tick=0; d->sel=0; d->we=0; d->smp_we=0; d->out_ready=0; tick(); tick(); d->reset=0; tick();
  for(int i=0;i<32;i++){ d->smp_we=1; d->smp_addr=i; d->smp_data=(uint16_t)(i*10); tick(); }
  d->smp_we=0;

  /* voice 0: pos 0, step 1.0, gain 0x8000 (host stores gain>>1 = 0x4000),
     no loop, len 16, active */
  setw(0, 0);
  setw(1, 0x10000);
  setw(2, 0x4000u | (0x4000u << 16));
  setw(3, 0);
  setw(4, (16u << 16) | 1u);
  setw(5, 0);

  /* frame 1 starts from pos 0: sample[0]=0 */
  d->tick=1; tick(); d->tick=0;
  /* while the engine is busy, commit pos=8.0, then overwrite the shadow with 12.0.
     The pending commit must apply the captured pos=8.0, not 12.0. */
  wr(0,0); wr(1,8u<<16); wr(3,1);
  wr(0,0); wr(1,12u<<16);

  int l,r;
  if(wait_frame(&l,&r)){ printf("no first frame\n"); return 1; }   /* frame already running */
  check("first frame l",l,0);

  /* second frame reads the committed state: sample[8]=80, gain 0x8000 -> 40 */
  if(frame(&l,&r)){ printf("no second frame\n"); return 1; }
  check("second frame l",l,40);
  check("second frame r",r,40);

  /* the pending slot must be empty again, and both frames accepted */
  check("pending",(int)(rd(3)&1),0);
  check("frames",(int)rd(7),2);

  d->final();
  return fails?1:0;
}
