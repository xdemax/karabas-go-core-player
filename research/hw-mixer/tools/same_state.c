/* same_state: one replayer state -> both fastmix and the RTL-equivalent TDM
 * model, sample by sample. Isolates the mixer math from the driver.
 */
#include "it_player.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <stdint.h>

#define MEM_WORDS (1u<<24)
static int16_t *mem; static uint32_t sbase[256];
static int16_t smp_at(uint32_t n){ return n<MEM_WORDS?mem[n]:0; }

typedef struct { uint32_t base,pos; int32_t step; uint16_t gl,gr,len,ls,le; int loop,active,pp; uint16_t tl,tr; int16_t dl,dr; uint8_t rlen; } G;

static void gframe(G *v,int *ol,int *or_){
  int64_t al=0,ar=0;
  if(v->active){
    int idx=(int)(v->pos>>16), frac=(int)(v->pos&0xffff);
    int lp=v->loop&&(v->le>v->ls), pp=lp&&v->pp;
    int nx=idx+1;
    if(pp){ if(nx>=(int)v->le) nx=idx; }
    else if(lp){ if(nx>=(int)v->le) nx=(int)v->ls; }
    else if(nx>=(int)v->len) nx=idx;
    int s=smp_at(v->base+(uint32_t)idx)+ (int)(((int64_t)(smp_at(v->base+(uint32_t)nx)-smp_at(v->base+(uint32_t)idx))*(frac>>1))>>15);
    int gl=v->gl,gr=v->gr;
    if(v->rlen){
      if(v->rlen==1){ gl=v->tl; gr=v->tr; v->gl=v->tl; v->gr=v->tr; }
      else { int nl=(int)v->gl+v->dl,nr=(int)v->gr+v->dr;
        if(nl<0)nl=0; else if(nl>0xffff)nl=0xffff;
        if(nr<0)nr=0; else if(nr>0xffff)nr=0xffff;
        v->gl=(uint16_t)nl; v->gr=(uint16_t)nr; gl=v->gl; gr=v->gr; }
      v->rlen--;
    }
    al += (int64_t)s*(gl>>7); ar += (int64_t)s*(gr>>7);
    int64_t p=(int64_t)v->pos+v->step;
    if(pp){ int64_t S=(int64_t)v->ls<<16,E=(int64_t)v->le<<16; int k=0;
      while(k<7){ if(v->step>=0&&p>=E){p=2*E-p-1;v->step=-v->step;k++;} else if(v->step<0&&p<S){p=2*S-p-1;v->step=-v->step;k++;} else break; }
    } else if(lp){ int64_t S=(int64_t)v->ls<<16,E=(int64_t)v->le<<16,L=E-S; int k=0; for(;k<7&&p>=E;k++)p-=L; for(;k<7&&p<S&&v->step<0;k++)p+=L; }
    else if(p>=((int64_t)v->len<<16)||p<0){ v->active=0; p=(p<0)?0:((int64_t)v->len<<16); }
    v->pos=(uint32_t)p;
  }
  int64_t xl=al>>8,xr=ar>>8;
  *ol=xl>32767?32767:xl<-32768?-32768:(int)xl;
  *or_=xr>32767?32767:xr<-32768?-32768:(int)xr;
}

static int sindex(const it_module_t*m,const it_sample_t*s){ for(int i=0;i<(int)m->smpnum;i++) if(&m->smp[i]==s) return i; return -1; }

int main(int argc,char**argv){
  FILE*f=fopen(argv[1],"rb"); if(!f){perror("open");return 2;}
  fseek(f,0,SEEK_END); long sz=ftell(f); fseek(f,0,SEEK_SET);
  uint8_t*b=malloc(sz); fread(b,1,sz,f); fclose(f);
  static uint8_t meta_mem[16<<20];
  it_arena_t meta,pcm; it_module_t m; it_diag_t dg;
  it_arena_init(&meta,meta_mem,sizeof meta_mem);
  it_arena_init(&pcm,malloc(64<<20),64<<20);
  if(it_load(b,sz,&meta,&pcm,IT_LOAD_NOZEROCOPY,&dg,&m)){ printf("load %s\n",it_err_str(dg.err)); return 1; }
  mem=calloc(MEM_WORDS,2);
  uint32_t base=16;
  for(int i=0;i<(int)m.smpnum;i++){ it_sample_t*s=&m.smp[i]; base=(base+15)&~15u; sbase[i]=base;
    if(!s->pcm||!s->length) continue;
    if(s->bits==8){ const int8_t*p=s->pcm; for(uint32_t k=0;k<s->length;k++) mem[base+k]=(int16_t)((int)p[k]<<8); }
    else memcpy(&mem[base],s->pcm,(size_t)s->length*2);
    base+=s->length; }
  static it_player_t p; it_player_cfg_t c; it_player_cfg_default(&c); c.mixrate=48000; c.flags=0; c.out_gain=112;
  it_player_init(&p,&m,&c); fm_set_max_mixed(32);
  double sec=argc>2?atof(argv[2]):10.0; uint32_t want=(uint32_t)(sec*48000);
  int16_t *sb=malloc((size_t)want*4+4096),*hb=malloc((size_t)want*4+4096);
  uint32_t total=0,frac16=0,frames=1; int open=0;
  while(total+1024<want && !p.finished){
    if(open) for(int i=0;i<p.nv_hi;i++) if(p.fm[i].flags&FM_ACTIVE) fm_voice_advance(&p.fm[i],(int)frames);
    it_player_tick(&p);
    frac16+=p.tick_len_q16; frames=frac16>>16; frac16&=0xFFFF; if(frames<1)frames=1;
    G g[64]; memset(g,0,sizeof g);
    for(int i=0;i<64;i++){
      fm_voice_t*fv=&p.fm[i]; const it_voice_t*vv=&p.vox[i];
      int active=(fv->flags&FM_ACTIVE)&&fv->data;
      uint32_t len=fv->length,ls=fv->loop_start,le=fv->loop_end;
      if(len>0xffff)len=0xffff; if(le>len)le=len;
      int loop=(fv->flags&FM_LOOP)&&le>ls, pp=loop&&(fv->flags&FM_PINGPONG);
      int vol=fv->volume,pan=fv->pan; if(vol<0)vol=0; else if(vol>256)vol=256;
      if(pan<-128)pan=-128; else if(pan>127)pan=127;
      int32_t tl=((vol*(127-pan)*257+32768)>>16)<<8, tr=((vol*(pan+128)*257+32768)>>16)<<8;
      uint16_t tl8=tl>>1, tr8=tr>>1;
      int ramp=fv->ramp; if(ramp>63)ramp=63; if(frames&&ramp>(int)frames)ramp=frames; if(ramp<1)ramp=1;
      int32_t cl=fv->cur_l,cr=fv->cur_r;
      int dl=0,dr=0,rl=0;
      if(tl8!=(uint32_t)(cl>>1)||tr8!=(uint32_t)(cr>>1)){ dl=((int32_t)tl8-(cl>>1))/ramp; dr=((int32_t)tr8-(cr>>1))/ramp; rl=ramp; }
      int si=vv? sindex(&m,vv->smp_p):-1;
      g[i].base=si>=0?sbase[si]:0; g[i].pos=((fv->pos&0xffff)<<16)|(fv->frac&0xffff);
      g[i].step=fv->dir?-(int32_t)fv->step:(int32_t)fv->step;
      g[i].gl=cl>>1; g[i].gr=cr>>1; g[i].len=len; g[i].ls=ls; g[i].le=le; g[i].loop=loop; g[i].pp=pp;
      g[i].tl=tl8; g[i].tr=tr8; g[i].dl=dl; g[i].dr=dr; g[i].rlen=rl; g[i].active=active;
    }
    for(uint32_t i=0;i<frames;i++){ int l=0,r=0; for(int v=0;v<64;v++){ int a,b; gframe(&g[v],&a,&b); l+=a; r+=b; }
      if(l>32767)l=32767; else if(l<-32768)l=-32768; if(r>32767)r=32767; else if(r<-32768)r=-32768;
      hb[(size_t)(total+i)*2]=(int16_t)l; hb[(size_t)(total+i)*2+1]=(int16_t)r; }
    { int n=(int)frames,off=0; int16_t tmp[2048];
      for(int i=0;i<p.nv_hi;i++) if(p.fm[i].ramp>63) p.fm[i].ramp=63;
      while(n>0){ int k=n>1024?1024:n; fm_mix(tmp,k,p.fm,p.nv_hi); memcpy(&sb[(size_t)(total+off)*2],tmp,(size_t)k*4); off+=k;n-=k; } }
    total+=frames; open=1;
  }
  double xy=0,xx=0,yy=0,s2=0,h2=0,d2=0;
  for(uint32_t i=0;i<total;i++){ double sl=sb[(size_t)i*2],sr=sb[(size_t)i*2+1],hl=hb[(size_t)i*2],hr=hb[(size_t)i*2+1];
    xy+=sl*hl+sr*hr; xx+=sl*sl+sr*sr; yy+=hl*hl+hr*hr; s2+=sl*sl+sr*sr; h2+=hl*hl+hr*hr; d2+=(hl-sl)*(hl-sl)+(hr-sr)*(hr-sr); }
  printf("frames=%u corr=%.6f rms_sw=%.1f rms_hw=%.1f diff=%.1f\n",total,xy/sqrt(xx*yy),sqrt(s2/(2*total)),sqrt(h2/(2*total)),sqrt(d2/(2*total)));
  return 0;
}
