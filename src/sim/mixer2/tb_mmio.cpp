// MMIO/commit window of the TDM mixer: eight state words, a commit that arrives while
// the engine is busy must be applied (with the captured idx/shadow) before the next
// frame, and that frame must use the new position. Also: different L/R gain, live pos
// (0xF8), done of the selected voice and the sticky commit_lost bit (0xE8), the stats
// clear (0xF4) and a commit asserted in the very cycle a pending word is applied.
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

/* write one state word (0=pos, 1=step, 2=gain, 3=loop, 4=len/flags, 5=ramp, 6=target) */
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
  /* ctrl_en is 0 after reset (item 6: a muted mixer until the host enables it) */
  wr(4,1); tick();
  for(int i=0;i<32;i++){ d->smp_we=1; d->smp_addr=i; d->smp_data=(uint16_t)(i*10); tick(); }
  d->smp_we=0;

  /* voice 0: pos 0, step 1.0, gain 0x8000/0x4000 (host stores gain>>1: 0x4000/0x2000),
     no loop, len 16, active, no ramp */
  setw(0, 0);
  setw(1, 0x10000);
  setw(2, 0x4000u | (0x2000u << 16));
  setw(3, 0);
  setw(4, (16u << 16) | 1u);
  setw(5, 0);
  setw(6, 0x4000u | (0x2000u << 16));

  /* frame 1 starts from pos 0: sample[0]=0 */
  d->tick=1; tick(); d->tick=0;
  /* while the engine is busy, commit pos=8.0, then overwrite the shadow with 12.0.
     The pending commit must apply the captured pos=8.0, not 12.0. */
  wr(0,0); wr(1,8u<<16); wr(3,1);
  wr(0,0); wr(1,12u<<16);

  int l,r;
  if(wait_frame(&l,&r)){ printf("no first frame\n"); return 1; }   /* frame already running */
  check("first frame l",l,0);

  /* second frame reads the committed state: sample[8]=80, gains 0x8000/0x4000 -> 40/20 */
  if(frame(&l,&r)){ printf("no second frame\n"); return 1; }
  check("second frame l",l,40);
  check("second frame r",r,20);

  /* the pending slot must be empty again, and both frames accepted */
  check("pending",(int)(rd(3)&1),0);
  check("frames",(int)rd(7),2);

  /* live pos of the selected voice: the second frame advanced 8.0 to 9.0.
     port A follows the live address while idle, so allow the registered read to
     settle (address, RAM data, live_pos latch). */
  tick(); tick(); tick();
  check("live pos",(int)rd(6),(int)(9u<<16));

  /* two commits inside one busy frame: the second finds the slot full and is
     applied, the first is lost and commit_lost (0xE8 bit3) is sticky */
  d->tick=1; tick(); d->tick=0;                /* frame 3 starts at pos 9.0 */
  wr(0,0); wr(1,4u<<16); wr(3,1);              /* pending */
  wr(0,0); wr(1,6u<<16); wr(3,1);              /* overwrites it */
  if(wait_frame(&l,&r)){ printf("no third frame\n"); return 1; }
  check("third frame l",l,45);                 /* sample[9]=90 */
  check("third frame r",r,22);
  tick(); tick();                              /* let the applied pos settle */
  check("commit_lost",(int)((rd(2)>>3)&1),1);

  /* frame 4 must use the last commit (pos=6.0), not the lost one */
  if(frame(&l,&r)){ printf("no fourth frame\n"); return 1; }
  check("fourth frame l",l,30);                /* sample[6]=60 */
  check("fourth frame r",r,15);

  /* done of the selected voice: pos=15.0 with step 1.0 ends at len 16 */
  setw(0, 15u<<16);
  if(frame(&l,&r)){ printf("no fifth frame\n"); return 1; }
  check("last frame l",l,75);                  /* sample[15]=150 */
  check("last frame r",r,37);
  tick(); tick();
  check("done",(int)((rd(2)>>2)&1),1);

  /* 0xF4 clears frames/dropped and the sticky commit_lost */
  wr(5,1); tick();
  check("frames after clear",(int)rd(7),0);
  check("commit_lost after clear",(int)((rd(2)>>3)&1),0);
  check("dropped after clear",(int)((rd(2)>>8)&0xffff),0);

  /* a commit held through the apply cycle: the first clock fills the slot, the
     second applies it and must capture the commit asserted in that same cycle */
  wr(0,0); wr(1,3u<<16);
  d->sel=1; d->we=1; d->addr=3; d->wdat=1;
  tick();                                      /* pending <- 1 */
  tick();                                      /* apply + re-capture */
  check("commit in apply cycle kept",(int)(rd(3)&1),1);
  d->sel=0; d->we=0;
  tick(); tick();                              /* apply the re-captured word */
  check("commit in apply cycle applied",(int)(rd(3)&1),0);

  d->final();
  return fails?1:0;
}
