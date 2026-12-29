"""PASS-JOIN: draws through the sRGB and the linear view of one colour buffer share a render pass.

WHAT REAL BUG WILL THIS TEST CATCH?
Portal 2 draws through both views of its 2560x1600 target by turns; each turn was a pass that loads and stores the whole
target (EXP3436). Joined wrongly, a draw blends or writes with the encoding of the other view, addresses another target's
bytes of the tile (an sRGB target is aligned to four bytes there, a UNORM one to one, so the order of several targets can
change with the view), a clear colour is encoded for the wrong view, or a draw samples a target whose earlier pixels
are still in the tile.

The projected agx_get_batch, agx_get_batch_for_framebuffer, agx_set_framebuffer_state, agx_clear, the epilogue key
expression of agx_update_fs, Mesa's tile layout and the production header run on a one-pixel model of the tile. Every
random sequence must leave the bytes immediate mode leaves, with the switch on and off; with it off no pass holds two views.
"""
from pathlib import Path
import os
import re
import subprocess
import tempfile
import unittest

from g3_vidmm_replay import body
from test_d3d10_shader_fields_init import ROOT, local_tree, project

WINSYS = ROOT / 'drivers/apple-agx/mesa/winsys'

MODEL = r'''
#define APPLE_AGX_GPUVA_WINSYS 1
#include <assert.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#define MAX2(a,b) ((a)>(b)?(a):(b))
#define ARRAY_SIZE(a) (sizeof(a)/sizeof((a)[0]))
#define SWAP(a,b) do{__typeof__(a) t_=(a);(a)=(b);(b)=t_;}while(0)
#define ALIGN_POT(v,a) (((v)+(a)-1)&~((a)-1))
#define align(v,a) ALIGN_POT(v,a)
#define util_is_aligned(v,a) (!((v)&((a)-1)))
#define unlikely(x) (x)
#define static_assert _Static_assert
#define PIPE_MAX_COLOR_BUFS 8
#define AGX_MAX_RENDER_TARGETS 8
#define AGX_MAX_BATCHES 8u
#define MAX_BYTES_PER_TILE (32768-1)
#define PIPE_CLEAR_DEPTH 1u
#define PIPE_CLEAR_STENCIL 2u
#define PIPE_CLEAR_COLOR0 4u
#define PIPE_CLEAR_COLOR (0xffu<<2)
#define ASAHI_CLEAR 0
#define AgxWaitBatchSlot 1u
enum pipe_format {PIPE_FORMAT_NONE,B8U,B8S,R8U,R8S,C8U,C8S,F16,F32,P_U8,P_S8,P_F16,P_R32,FORMATS};
/* B8: BGRA8, C8: RGBA8, R8: one channel, F16: RGBA16F, F32: RGBA32 */
static const struct {unsigned size,comps;bool srgb;enum pipe_format linear,renderable;} F[FORMATS]={
 [PIPE_FORMAT_NONE]={1,0,0,0,0},[B8U]={4,4,0,B8U,P_U8},[B8S]={4,4,1,B8U,P_S8},[R8U]={1,1,0,R8U,P_U8},[R8S]={1,1,1,R8U,P_S8},
 [C8U]={4,4,0,C8U,P_U8},[C8S]={4,4,1,C8U,P_S8},[F16]={8,4,0,F16,P_F16},[F32]={16,4,0,F32,P_R32},
 [P_U8]={1,1,0,P_U8,P_U8},[P_S8]={4,4,1,P_U8,P_S8},[P_F16]={2,1,0,P_F16,P_F16},[P_R32]={4,1,0,P_R32,P_R32}};
static struct {enum pipe_format renderable;} ail_pixel_format[FORMATS];
static unsigned util_format_get_blocksize(enum pipe_format f){return F[f].size;}
static unsigned util_format_get_nr_components(enum pipe_format f){return F[f].comps;}
static enum pipe_format util_format_linear(enum pipe_format f){return F[f].linear;}
struct agx_tilebuffer_layout {enum pipe_format logical_format[8];bool spilled[8];uint8_t _offset_B[8];uint8_t sample_size_B,nr_samples;bool layered;uint16_t tile_size;};
static void agx_tilebuffer_pack_usc(struct agx_tilebuffer_layout *t){(void)t;}
@@TILE@@
struct agx_bo {unsigned handle;};
struct agx_resource;
struct pipe_resource {struct pipe_screen *screen;};
struct agx_resource {struct pipe_resource base;struct agx_bo *bo;struct agx_resource *separate_stencil;enum pipe_format format;
 bool valid;unsigned char mem[4][16];struct agx_batch *writer;};
#define agx_resource(p) ((struct agx_resource *)(p))
struct pipe_surface {enum pipe_format format;unsigned nr_samples,first_layer,last_layer,level;struct pipe_resource *texture;};
struct pipe_framebuffer_state {uint32_t width,height;uint16_t layers;uint8_t samples,nr_cbufs,viewmask;bool pls_enabled,downscale_cbufs;
 struct pipe_surface cbufs[8],zsbuf;struct pipe_resource *resolve;};
@@FRAMEBUFFER@@
static void util_copy_framebuffer_state(struct pipe_framebuffer_state *d,const struct pipe_framebuffer_state *s){*d=*s;}
static unsigned util_framebuffer_get_num_samples(const struct pipe_framebuffer_state *f){
 for(unsigned i=0;i<f->nr_cbufs;++i)if(f->cbufs[i].texture)return MAX2(1,f->cbufs[i].nr_samples);
 return f->zsbuf.texture?MAX2(1,f->zsbuf.nr_samples):MAX2(1,f->samples);}
static unsigned util_framebuffer_get_num_layers(const struct pipe_framebuffer_state *f){(void)f;return 1;}
union pipe_color_union {float f[4];};
struct pipe_screen {int x;};
struct pipe_context {struct pipe_screen *screen;};
struct pipe_scissor_state;
struct agx_bo_ref {void *bo;void *current;};
struct agx_batch {struct agx_context *ctx;struct pipe_framebuffer_state key;unsigned seqnum,index;bool initialized,compute;
 struct agx_bo_ref vdm;unsigned draw,load,clear,resolve,draws;double clear_depth;unsigned clear_stencil;uint64_t uploaded_clear_color[8];int pool;
 struct agx_tilebuffer_layout tilebuffer_layout;unsigned windows_joins,windows_join_view;bool windows_stencil_clear;unsigned char tile[4][64];
 struct {bool test;unsigned ref;unsigned char z;} ops[64];unsigned op;};
struct agx_sampler_view {struct agx_resource *rsrc;};
struct pipe_image_view {struct pipe_resource *resource;};
struct agx_stage {struct agx_sampler_view *textures[4];unsigned texture_count;struct pipe_image_view images[4];uint32_t image_mask;};
struct agx_context {struct pipe_context base;bool any_faults,windows_sample_used;struct agx_batch *batch;struct pipe_framebuffer_state framebuffer;
 struct agx_stage stage[2];void *blitter;struct {struct agx_batch slots[AGX_MAX_BATCHES];unsigned active[1],submitted[1],seqnum;} batches;};
typedef struct {int ReclaimBeforeBatch;} AGX_WIN32_ASAHI_BACKEND;
struct agx_device {void *windows_private;};
static struct agx_device device;
static struct agx_device *agx_device(struct pipe_screen *s){(void)s;return &device;}
static struct agx_context *agx_context(struct pipe_context *p){return (struct agx_context *)p;}
#define BITSET_TEST(s,i) (((s)[0]>>(i))&1u)
#define BITSET_FOREACH_SET(i,s,n) for((i)=0;(i)<(n);++(i)) if(BITSET_TEST(s,i))
#define foreach_active(c,i) BITSET_FOREACH_SET(i,(c)->batches.active,AGX_MAX_BATCHES)
static void AgxWin32AsahiMarkContextFault(struct agx_context *c,unsigned s){(void)s;c->any_faults=true;assert(0);}
static unsigned AgxWin32WaitBegin(unsigned s){return s;}
static void AgxWin32WaitEnd(unsigned s){(void)s;}
static void agx_dirty_all(struct agx_context *c){(void)c;}
static bool agx_batch_is_compute(struct agx_batch *b){return b->compute;}
static bool agx_batch_is_active(struct agx_batch *b){return BITSET_TEST(b->ctx->batches.active,b->index);}
static bool agx_batch_is_submitted(struct agx_batch *b){(void)b;return false;}
static void agx_batch_init(struct agx_context *c,const struct pipe_framebuffer_state *k,struct agx_batch *b){
 unsigned i=(unsigned)(b-c->batches.slots);memset(b,0,sizeof(*b));b->ctx=c;b->index=i;b->key=*k;b->seqnum=++c->batches.seqnum;b->vdm.bo=b;b->vdm.current=b;c->batches.active[0]|=1u<<i;}
static int agx_cleanup_batches(struct agx_context *c){(void)c;return -1;}
#define AGX_WIN32_FOLD_CAUSE_EVICT 0
static void agx_win32_fold_cause(struct agx_batch *b,unsigned c){(void)b;(void)c;}
static unsigned submits,switches,cut_clear,cut_read;
static double enc(double v){v=v<0?0:v>1?1:v;return v<=0.0031308?v*12.92:1.055*pow(v,1/2.4)-0.055;}
static double dec(double v){return v<=0.04045?v/12.92:pow((v+0.055)/1.055,2.4);}
static void put(unsigned char *p,enum pipe_format f,unsigned mask,const double v[4]){
 for(unsigned c=0;c<F[f].comps;++c)if(mask&(1u<<c)){
  if(f==F16||f==F32){memset(p+c*F[f].size/4,0,F[f].size/4);p[c*F[f].size/4]=(unsigned char)lrint(fmin(fmax(v[c],0),1)*255);}
  else p[c]=(unsigned char)lrint((F[f].srgb&&c<3?enc(v[c]):fmin(fmax(v[c],0),1))*255);}}
static void get(const unsigned char *p,enum pipe_format f,double v[4]){v[0]=v[1]=v[2]=0;v[3]=1;
 for(unsigned c=0;c<F[f].comps;++c){double x=p[f==F16||f==F32?c*F[f].size/4:c]/255.0;v[c]=F[f].srgb&&c<3?dec(x):x;}}
/* the depth and stencil plane of a pass: loaded or cleared ahead of all its draws, stored after them (agx_pack_zls_control) */
static unsigned stencil_only,stencil_inside;
static void zs_finish(struct agx_batch *b){
 struct agx_resource *z=agx_resource(b->key.zsbuf.texture),*s=z?z->separate_stencil:NULL;if(!s)return;
 const unsigned load=b->load&~b->clear;
 unsigned char zv=load&PIPE_CLEAR_DEPTH?z->mem[0][0]:(unsigned char)lrint(b->clear_depth*255),sv=load&PIPE_CLEAR_STENCIL?s->mem[0][0]:(unsigned char)b->clear_stencil;
 for(unsigned i=0;i<b->op;++i){if(b->ops[i].test){if(sv!=b->ops[i].ref)continue;++sv;}zv=b->ops[i].z;}
 if(b->resolve&PIPE_CLEAR_DEPTH)z->mem[0][0]=zv;
 if(b->resolve&PIPE_CLEAR_STENCIL)s->mem[0][0]=sv;
 stencil_only+=b->clear==PIPE_CLEAR_STENCIL&&!b->op;stencil_inside+=(b->clear&PIPE_CLEAR_STENCIL)&&b->op;
 if(z->writer==b)z->writer=NULL;}
static void agx_flush_batch(struct agx_context *c,struct agx_batch *b){
 if(!agx_batch_is_active(b))return;
 c->batches.active[0]&=~(1u<<b->index);if(c->batch==b)c->batch=NULL;
 if(!b->initialized)return;
 ++submits;switches+=b->windows_joins;zs_finish(b);
 for(unsigned i=0;i<b->key.nr_cbufs;++i){struct agx_resource *r=agx_resource(b->key.cbufs[i].texture);if(!r)continue;
  for(unsigned s=0;s<b->tilebuffer_layout.nr_samples;++s)memcpy(r->mem[s],b->tile[s]+b->tilebuffer_layout._offset_B[i],F[b->key.cbufs[i].format].size);
  if(r->writer==b)r->writer=NULL;}
}
static void agx_flush_batch_for_reason(struct agx_context *c,struct agx_batch *b,const char *why){
 cut_clear+=!strcmp(why,"Joined views: clear");cut_read+=!strcmp(why,"Joined views: read");agx_flush_batch(c,b);}
static void agx_sync_batch_for_reason(struct agx_context *c,struct agx_batch *b,const char *w){agx_flush_batch_for_reason(c,b,w);}
static void agx_batch_init_state(struct agx_batch *b){
 if(b->initialized)return;
 enum pipe_format f[8]={0};for(unsigned i=0;i<b->key.nr_cbufs;++i)f[i]=b->key.cbufs[i].format;
 b->tilebuffer_layout=agx_build_tilebuffer_layout(f,b->key.nr_cbufs,(uint8_t)util_framebuffer_get_num_samples(&b->key),false);b->initialized=true;
 for(unsigned i=0;i<b->key.nr_cbufs;++i){struct agx_resource *r=agx_resource(b->key.cbufs[i].texture);if(!r)continue;
  if(r->writer&&r->writer!=b)agx_flush_batch(b->ctx,r->writer);
  if(r->valid)b->load|=PIPE_CLEAR_COLOR0<<i;
  r->valid=true;r->writer=b;assert(!b->tilebuffer_layout.spilled[i]);
  for(unsigned s=0;s<b->tilebuffer_layout.nr_samples;++s)memcpy(b->tile[s]+b->tilebuffer_layout._offset_B[i],r->mem[s],F[f[i]].size);}
 struct agx_resource *zs=agx_resource(b->key.zsbuf.texture);
 if(zs&&zs->separate_stencil){if(zs->writer&&zs->writer!=b)agx_flush_batch(b->ctx,zs->writer);zs->writer=b;}
}
struct agx_batch *agx_get_batch(struct agx_context *ctx);
#include "agx_win32_pass_join.h"
@@GET_FOR@@
@@GET@@
static void agx_legalize_compression(struct agx_context *c,struct agx_resource *r,enum pipe_format f){(void)c;(void)r;(void)f;}
@@SET@@
/* the draw of agx_draw_vbo: join check, batch, epilogue with the formats agx_update_fs takes */
static struct agx_sampler_view view_;
static double sampled[4];
static void draw(struct agx_context *ctx,unsigned rts,unsigned mask,unsigned samples,int mode,const double color[4],struct agx_resource *texture){
 memset(ctx->stage,0,sizeof(ctx->stage));
 if(texture){view_.rsrc=texture;ctx->stage[1].textures[2]=&view_;ctx->stage[1].texture_count=3;}
 agx_win32_join_draw(ctx);
 struct agx_batch *batch=agx_get_batch(ctx);assert(batch);
 agx_batch_init_state(batch);
 double source[4];memcpy(source,color,sizeof(source));
 if(texture){if(texture->writer&&texture->writer!=batch)agx_flush_batch(ctx,texture->writer);get(texture->mem[0],texture->format,sampled);for(int c=0;c<4;++c)source[c]=sampled[c];}
 enum pipe_format rt[8];
 for(unsigned i=0;i<8;++i)rt[i]=@@EPILOG@@;
 struct agx_tilebuffer_layout tib=agx_build_tilebuffer_layout(rt,8,batch->tilebuffer_layout.nr_samples,true);
 for(unsigned i=0;i<batch->key.nr_cbufs;++i)if((rts&(1u<<i))&&batch->key.cbufs[i].texture){
  for(unsigned s=0;s<tib.nr_samples;++s)if(samples&(1u<<s)){
   unsigned char *p=batch->tile[s]+tib._offset_B[i];double old[4],out[4];get(p,rt[i],old);
   for(int c=0;c<4;++c)out[c]=mode==0?source[c]:mode==1?source[c]*source[3]+old[c]*(1-source[3]):old[c]*source[c];
   put(p,rt[i],mask,out);}
  batch->draw|=PIPE_CLEAR_COLOR0<<i;}
 ++batch->draws;
}
static union pipe_color_union util_clamp_color(enum pipe_format f,const union pipe_color_union *c){(void)f;return *c;}
static union pipe_color_union uploads[64];static unsigned uploaded;
static uint64_t agx_pool_upload_aligned(int *p,const void *d,size_t n,unsigned a){(void)p;(void)a;++uploaded;memcpy(&uploads[uploaded%64],d,n);return uploaded%64+1;}
static void agx_blitter_save(struct agx_context *c,void *b,int o){(void)c;(void)b;(void)o;}
static struct agx_context *the;
static void util_blitter_clear(void *b,unsigned w,unsigned h,unsigned l,unsigned buffers,const union pipe_color_union *c,double z,unsigned s,bool m){
 (void)b;(void)w;(void)h;(void)l;(void)z;(void)s;(void)m;double v[4]={c->f[0],c->f[1],c->f[2],c->f[3]};draw(the,buffers>>2,15,15,0,v,NULL);
 if(the->batch)the->batch->draw|=buffers;}
static bool agx_render_condition_check(struct agx_context *c){(void)c;return true;}
static void agx_win32_sample_positions(struct agx_context *c){(void)c;}
static bool AgxWin32AsahiBatchEnter(struct agx_batch *b){return b!=NULL;}
static bool AgxWin32AsahiBatchLeave(struct agx_batch *b){return b!=NULL;}
@@CLEAR_BODY@@
@@CLEAR@@
static void clear(struct agx_context *ctx,unsigned rts,const double v[4]){
 union pipe_color_union c;for(int i=0;i<4;++i)c.f[i]=(float)v[i];
 unsigned before=uploaded;agx_clear(&ctx->base,rts<<2,~0u,0xff,NULL,&c,0,0);
 if(uploaded==before)return;
 struct agx_batch *b=agx_get_batch(ctx); /* the background program: the pass's own view and layout */
 for(unsigned i=0;i<b->key.nr_cbufs;++i)if(rts>>i&1){
  bool now=false;for(unsigned k=before+1;k<=uploaded;++k)now|=b->uploaded_clear_color[i]==k%64+1;if(!now)continue; /* cleared by a quad */
  const float *f=uploads[b->uploaded_clear_color[i]-1].f;double w[4]={f[0],f[1],f[2],f[3]};
  for(unsigned s=0;s<b->tilebuffer_layout.nr_samples;++s)put(b->tile[s]+b->tilebuffer_layout._offset_B[i],b->key.cbufs[i].format,15,w);}
}
static struct agx_bo bos[8];
static struct agx_resource T[6]; /* 0,1: BGRA8, 2: RGBA8, 3: RGBA16F, 4: R8, 5: depth */
static const enum pipe_format base[6]={B8U,B8U,C8U,F16,R8U,B8U},other[6]={B8S,B8S,C8S,F16,R8S,B8U};
static struct agx_context ctx;
static void start(void){memset(&ctx,0,sizeof(ctx));the=&ctx;memset(T,0,sizeof(T));submits=switches=cut_clear=cut_read=0;uploaded=0;
 for(unsigned i=0;i<6;++i){bos[i].handle=i+1;T[i].bo=&bos[i];T[i].format=base[i];}
 for(unsigned i=0;i<AGX_MAX_BATCHES;++i)ctx.batches.slots[i].index=i;}
static void end(void){unsigned i;foreach_active(&ctx,i)agx_flush_batch(&ctx,&ctx.batches.slots[i]);}
static struct pipe_framebuffer_state fb(unsigned n,const unsigned *t,unsigned srgb,bool depth,unsigned samples){
 struct pipe_framebuffer_state f;memset(&f,0,sizeof(f));f.width=f.height=1;f.layers=1;f.nr_cbufs=(uint8_t)n;
 for(unsigned i=0;i<n;++i)f.cbufs[i]=(struct pipe_surface){.format=(srgb>>i&1)?other[t[i]]:base[t[i]],.nr_samples=samples,.texture=&T[t[i]].base};
 if(depth)f.zsbuf=(struct pipe_surface){.format=B8U,.nr_samples=samples,.texture=&T[5].base};
 return f;}
static void bind(struct pipe_framebuffer_state f){agx_set_framebuffer_state(&ctx.base,&f);}
static uint64_t seed;static unsigned rnd(unsigned n){seed=seed*6364136223846793005ull+1442695040888963407ull;return (unsigned)(seed>>33)%n;}
static const double A[4]={.5,.25,.75,.5},B[4]={.2,.9,.4,.25};
/* the passes of one short sequence */
static unsigned passes(struct pipe_framebuffer_state a,struct pipe_framebuffer_state b){
 start();bind(a);draw(&ctx,1,15,15,1,A,NULL);bind(b);draw(&ctx,1,15,15,1,B,NULL);bind(a);draw(&ctx,1,15,15,1,A,NULL);end();return submits;}
static void named(bool on){
 const unsigned t0[1]={0},t1[1]={1},t2[1]={2},r8[1]={4},two[2]={0,1},wide[2]={3,0};
 const unsigned one=on?1:3;
 assert(passes(fb(1,t0,0,1,1),fb(1,t0,1,1,1))==one&&switches==(on?2:0));
 assert(passes(fb(1,t0,1,0,4),fb(1,t0,0,0,4))==one);
 assert(passes(fb(1,t0,0,1,1),fb(1,t0,0,1,1))==1&&!switches);           /* one view: one pass, nothing counted */
 assert(passes(fb(1,t0,0,1,1),fb(1,t0,1,0,1))==3);                      /* the depth buffer differs too */
 assert(passes(fb(1,t0,0,0,1),fb(1,t0,1,0,4))==3);                      /* samples */
 {struct pipe_framebuffer_state l=fb(1,t0,1,0,1);l.cbufs[0].level=1;assert(passes(fb(1,t0,0,0,1),l)==3);}
 {struct pipe_framebuffer_state l=fb(1,t0,1,0,1);l.cbufs[0].first_layer=l.cbufs[0].last_layer=1;assert(passes(fb(1,t0,0,0,1),l)==3);}
 {struct pipe_framebuffer_state l=fb(1,t0,1,0,1);l.width=2;assert(passes(fb(1,t0,0,0,1),l)==3);}
 {struct pipe_framebuffer_state l=fb(1,t0,0,0,1);l.cbufs[0].format=C8S;assert(passes(fb(1,t0,0,0,1),l)==3);} /* other channel order */
 {struct pipe_framebuffer_state l=fb(1,t0,0,0,1);l.cbufs[0].format=C8U;assert(passes(fb(1,t0,0,0,1),l)==3);}
 assert(passes(fb(1,r8,0,0,1),fb(1,r8,1,0,1))==3);                      /* 1 and 4 tile bytes */
 (void)t1;(void)t2;
 assert(passes(fb(2,two,0,0,1),fb(2,two,3,0,1))==one);                  /* both change: same places */
 assert(passes(fb(2,two,0,0,1),fb(2,two,1,0,1))==one);                  /* the first sorts to the front anyway */
 assert(passes(fb(2,two,0,0,1),fb(2,two,2,0,1))==3);                    /* the second would move ahead of the first */
 assert(passes(fb(2,wide,0,0,1),fb(2,wide,2,0,1))==3);                  /* ... and ahead of a wider one */
 /* an exact key is taken before a joinable one */
 start();bind(fb(1,t0,0,0,1));draw(&ctx,1,15,15,0,A,NULL);struct agx_batch *u=ctx.batch;
 bind(fb(1,t0,1,0,1));struct agx_batch *s=&ctx.batches.slots[3];agx_batch_init(&ctx,&ctx.framebuffer,s);s->initialized=true;
 assert(agx_get_batch(&ctx)==s&&u!=s);
 /* the question alone opens no pass */
 start();bind(fb(1,t0,0,0,1));agx_win32_join_draw(&ctx);agx_win32_join_clear(&ctx,PIPE_CLEAR_COLOR0);assert(!ctx.batch&&!ctx.batches.active[0]);
 /* a pass nothing was recorded in has no layout yet; a spilled target is written by the shader with its descriptor's format */
 start();bind(fb(1,t0,0,0,1));draw(&ctx,1,15,15,0,A,NULL);u=ctx.batch;u->initialized=false;bind(fb(1,t0,1,0,1));assert(agx_get_batch(&ctx)!=u); /* the slot keeps the layout of its last pass */
 start();bind(fb(1,t0,0,0,1));draw(&ctx,1,15,15,0,A,NULL);u=ctx.batch;u->tilebuffer_layout.spilled[0]=true;bind(fb(1,t0,1,0,1));assert(agx_get_batch(&ctx)!=u);
 /* a clear and a read of a target end the pass, also in the view that opened it; other textures do not */
 for(unsigned back=0;back<2;++back){
  start();bind(fb(1,t0,0,1,1));draw(&ctx,1,15,15,0,A,NULL);bind(fb(1,t0,1,1,1));draw(&ctx,1,15,15,1,B,NULL);if(back)bind(fb(1,t0,0,1,1));
  clear(&ctx,1,B);draw(&ctx,1,15,15,1,A,NULL);end();assert(submits==(on?2:back+2)&&cut_clear==on);
  start();bind(fb(1,t0,0,1,1));draw(&ctx,1,15,15,0,A,NULL);bind(fb(1,t0,1,1,1));draw(&ctx,1,15,15,1,B,NULL);if(back)bind(fb(1,t0,0,1,1));
  draw(&ctx,1,15,15,0,A,&T[1]);assert(!cut_read);draw(&ctx,1,15,15,0,A,back?&T[0]:&T[5]);end();assert(cut_read==on);}
 /* the same by image, and through the stencil plane of the depth target */
 start();T[5].separate_stencil=&T[4];bind(fb(1,t0,0,1,1));draw(&ctx,1,15,15,0,A,NULL);bind(fb(1,t0,1,1,1));memset(ctx.stage,0,sizeof(ctx.stage));
 struct agx_batch *b=agx_get_batch(&ctx);ctx.stage[0].images[1].resource=&T[1].base;ctx.stage[0].image_mask=2;agx_win32_join_draw(&ctx);assert(!cut_read);
 ctx.stage[0].images[3].resource=&T[0].base;ctx.stage[0].image_mask=10;agx_win32_join_draw(&ctx);assert(cut_read==on);
 assert(!on||agx_win32_join_target(b,&T[4].base));
}
@@FAST@@
@@JOINS@@
@@NOTE@@
/* a stencil clear ahead of a draw, as draw_absorb_clears runs it */
static void sclear(unsigned v){
 static const union pipe_color_union none;
 if(AgxWin32AsahiStencilClearJoins()&&AgxWin32AsahiClearIsFast(&ctx.base,PIPE_CLEAR_STENCIL)){
  agx_clear(&ctx.base,PIPE_CLEAR_STENCIL,~0u,0xff,NULL,&none,0,v);AgxWin32AsahiStencilClearNote(&ctx.base);return;}
 struct pipe_framebuffer_state drawn=ctx.framebuffer,own=fb(0,NULL,0,true,1);
 bind(own);agx_clear(&ctx.base,PIPE_CLEAR_STENCIL,15,0xff,NULL,&none,0,v);bind(drawn);}
/* depth write behind an optional stencil test that counts up; a read-only draw samples a plane */
static void zdraw(bool test,unsigned want,unsigned char z,struct agx_resource *read,bool heap){
 memset(ctx.stage,0,sizeof(ctx.stage));
 if(read&&!heap){view_.rsrc=read;ctx.stage[1].textures[0]=&view_;ctx.stage[1].texture_count=1;}
 agx_win32_join_draw(&ctx);
 if(read&&heap){struct agx_batch *j=agx_win32_join_batch(&ctx);if(j&&agx_win32_join_target(j,&read->base))agx_flush_batch_for_reason(&ctx,j,"Joined views: read");}
 struct agx_batch *b=agx_get_batch(&ctx);agx_batch_init_state(b);
 if(read){if(T[5].writer&&T[5].writer!=b)agx_flush_batch(&ctx,T[5].writer);sampled[0]=read->mem[0][0];b->load|=PIPE_CLEAR_DEPTH;}
 else{b->load|=PIPE_CLEAR_DEPTH;b->draw|=PIPE_CLEAR_DEPTH;b->resolve|=PIPE_CLEAR_DEPTH;
  if(test){b->load|=PIPE_CLEAR_STENCIL;b->draw|=PIPE_CLEAR_STENCIL;b->resolve|=PIPE_CLEAR_STENCIL;}
  assert(b->op<64);b->ops[b->op].test=test;b->ops[b->op].ref=want;b->ops[b->op++].z=z;}
 b->draw|=PIPE_CLEAR_COLOR0;++b->draws;}
static int stencil(bool join,bool on){
 const unsigned t0[1]={0};
 assert(agx_win32_stencil_join_enabled()==on&&!!AgxWin32AsahiStencilClearJoins()==on);
 /* Portal 2: draws without stencil, a stencil clear, the draws that use it */
 #define BEGIN(srgb) start();stencil_only=stencil_inside=0;T[5].separate_stencil=&T[4];bind(fb(1,t0,srgb,1,1))
 BEGIN(0);zdraw(0,0,9,NULL,0);sclear(7);zdraw(1,7,11,NULL,0);end();
 assert(T[4].mem[0][0]==8&&T[5].mem[0][0]==11&&submits==(on?1:3)&&stencil_only==!on);
 /* through both views: the encoding does not matter to the stencil clear */
 BEGIN(0);zdraw(0,0,9,NULL,0);bind(fb(1,t0,1,1,1));zdraw(0,0,10,NULL,0);sclear(7);zdraw(1,7,11,NULL,0);end();
 assert(submits==(on&&join?1:on?2:join?3:4)&&T[4].mem[0][0]==8);
 /* a draw of the pass used stencil: the clear must not reach back over it */
 BEGIN(0);sclear(3);zdraw(1,3,9,NULL,0);sclear(7);zdraw(1,7,11,NULL,0);end();assert(T[4].mem[0][0]==8&&T[5].mem[0][0]==11);
 /* the clear must be in memory for a draw that samples either plane, by slot and by table */
 for(unsigned heap=0;heap<2;++heap)for(unsigned plane=4;plane<6;++plane){
  BEGIN(0);zdraw(0,0,9,NULL,0);sclear(7);zdraw(0,0,0,&T[plane],heap);assert(sampled[0]==(plane==4?7:9));
  sclear(5);zdraw(0,0,0,&T[plane],heap);assert(sampled[0]==(plane==4?5:9));end();}
 /* depth only, no colour target (switched off the clear's own framebuffer is this one, and the draw reads old memory) */
 start();T[5].separate_stencil=&T[4];bind(fb(0,NULL,0,1,1));zdraw(0,0,9,NULL,0);sclear(7);zdraw(0,0,0,&T[4],0);assert(!on||sampled[0]==7);end();
 /* the pass goes on for a fast clear of the stencil alone: not with a colour, whose encoding is the first view's, nor for a slow one */
 for(unsigned slow=0;slow<2;++slow){
  BEGIN(0);zdraw(slow,0,9,NULL,0);bind(fb(1,t0,1,1,1));zdraw(0,0,10,NULL,0);
  if(!slow)ctx.batch->draw=ctx.batch->load=0; /* also when the colour could still be a load-time clear */
  agx_win32_join_clear(&ctx,slow?PIPE_CLEAR_STENCIL:PIPE_CLEAR_STENCIL|PIPE_CLEAR_COLOR0);assert(cut_clear==join);}
 /* the question opens no pass for a framebuffer that has none */
 BEGIN(0);sclear(7);zdraw(1,7,9,NULL,0);bind(fb(0,NULL,0,1,1));agx_win32_join_draw(&ctx);assert(!ctx.batch);
 unsigned total=0,inside=0,alone=0,read=0;
 for(unsigned run=0;run<20000;++run){
  BEGIN(0);seed=run*7919u+3;unsigned char z=0,s=0;bool dirty=false;
  for(unsigned op=0;op<20;++op)switch(rnd(6)){
   case 0:bind(fb(1,t0,rnd(2),1,1));break;
   case 1:s=(unsigned char)rnd(4);sclear(s);dirty=false;break;
   case 2:if(!dirty){struct agx_resource *p=&T[4+rnd(2)];zdraw(0,0,0,p,rnd(2));++read;assert(sampled[0]==(p==&T[4]?s:z));break;}/* fall through */
   default:{bool test=rnd(2);unsigned want=rnd(4);unsigned char v=(unsigned char)(1+rnd(200));zdraw(test,want,v,NULL,0);
    if(!test||s==want){z=v;s=(unsigned char)(s+test);}dirty=true;}}
  end();assert(T[4].mem[0][0]==s&&T[5].mem[0][0]==z);total+=submits;inside+=stencil_inside;alone+=stencil_only;}
 assert(read>1000&&(on?inside>1000:alone>1000&&!inside));
 printf("%u passes, %u hold a stencil clear, %u are one\n",total,inside,alone);
 return 0;}
/* the same sequence in immediate mode */
static unsigned char ref[6][4][16];
int main(int argc,char **argv){
 assert(argc>=2);const bool on=argv[1][0]=='1';
 for(unsigned i=0;i<FORMATS;++i)ail_pixel_format[i].renderable=F[i].renderable;
 if(argc==3)return stencil(on,argv[2][0]=='1');
 assert(agx_win32_join_enabled()==on);
 assert(agx_win32_join_parse_off("0")&&!agx_win32_join_parse_off("")&&!agx_win32_join_parse_off("00")&&!agx_win32_join_parse_off("1")&&!agx_win32_join_parse_off(NULL));
 named(on);
 unsigned total=0,joined=0,reads=0,clears=0;
 for(unsigned run=0;run<20000;++run){
  start();seed=run*7919u+1;memset(ref,0,sizeof(ref));
  const unsigned samples=rnd(3)?1:4,n=1+rnd(3);unsigned t[3];
  for(unsigned i=0;i<n;++i){bool again;do{t[i]=rnd(5);again=false;for(unsigned j=0;j<i;++j)again|=t[j]==t[i];}while(again);}
  unsigned srgb=0;bool depth=rnd(2);struct pipe_framebuffer_state f=fb(n,t,0,depth,samples);bind(f);struct pipe_framebuffer_state drawn=f;
  for(unsigned op=0;op<24;++op){
   double v[4];for(int c=0;c<4;++c)v[c]=rnd(256)/255.0;
   switch(rnd(8)){
   case 0:case 1:case 2:srgb=rnd(1u<<n);if(rnd(9)==0)depth=!depth;f=fb(n,t,srgb,depth,samples);bind(f);break;
   case 3:if(rnd(2)==0){unsigned rts=1+rnd((1u<<n)-1);clear(&ctx,rts,v);
     for(unsigned i=0;i<n;++i)if(rts>>i&1)for(unsigned s=0;s<samples;++s){double w[4];for(int c=0;c<4;++c)w[c]=(float)v[c];put(ref[t[i]][s],f.cbufs[i].format,15,w);}
     drawn=f;break;}/* fall through */
   default:{unsigned rts=1+rnd((1u<<n)-1),mask=rnd(3)?15:1+rnd(15),cover=rnd(3)?15:1+rnd(15);int mode=(int)rnd(3);struct agx_resource *tex=NULL;
     /* a target may be read by the first draw after a change of the view: the change ended the pass */
     bool fresh=false;for(unsigned i=0;i<n;++i)fresh|=f.cbufs[i].format!=drawn.cbufs[i].format;
     if(fresh&&rnd(3)==0)tex=&T[t[rnd(n)]];
     double src[4];memcpy(src,v,sizeof(src));if(tex)get(ref[tex-T][0],tex->format,src);
     draw(&ctx,rts,mask,cover,mode,v,tex);
     for(unsigned i=0;i<n;++i)if(rts>>i&1)for(unsigned s=0;s<samples;++s)if(cover>>s&1){double o[4],w[4];enum pipe_format g=f.cbufs[i].format;get(ref[t[i]][s],g,o);
      for(int c=0;c<4;++c)w[c]=mode==0?src[c]:mode==1?src[c]*src[3]+o[c]*(1-src[3]):o[c]*src[c];put(ref[t[i]][s],g,mask,w);}
     drawn=f;}}
  }
  end();total+=submits;joined+=switches;reads+=cut_read;clears+=cut_clear;assert(on||!switches);
  for(unsigned i=0;i<5;++i)for(unsigned s=0;s<samples;++s)if(memcmp(ref[i][s],T[i].mem[s],F[base[i]].size)){
   fprintf(stderr,"run %u target %u sample %u: %02x%02x%02x%02x want %02x%02x%02x%02x\n",run,i,s,T[i].mem[s][0],T[i].mem[s][1],T[i].mem[s][2],T[i].mem[s][3],ref[i][s][0],ref[i][s][1],ref[i][s][2],ref[i][s][3]);return 1;}
 }
 assert(on?joined>1000&&reads>100&&clears>100:!joined&&!reads&&!clears);
 printf("%u passes, %u changes of view inside a pass, ended by a read %u, by a clear %u\n",total,joined,reads,clears);
 return 0;}
'''


def mesa_body(source, name):
    """A definition with its return type on the line before the name, also `static inline`."""
    found = re.search(r'^(?:[a-z_0-9 ]+\*?\n|static inline [a-z_0-9 ]+ )' + name + r'\(', source, re.M)
    end = source.index('\n}\n', found.start()) + 3
    return source[found.start():end]


class PassJoin(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory(prefix='pass-join-')
        cls.addClassCleanup(cls.tmp.cleanup)
        out = project(Path(cls.tmp.name) / 'native')
        if out is None:
            raise unittest.SkipTest('reference Mesa tree not available')
        asahi = out / 'src/gallium/drivers/asahi'
        cls.batch, cls.state, cls.pipe, cls.header = (
            (asahi / n).read_text() for n in ('agx_batch.c', 'agx_state.c', 'agx_pipe.c', 'agx_state.h'))
        mesa = local_tree('reference', 'mesa', 'src')
        tile = (mesa / 'asahi/lib/agx_tilebuffer.c').read_text()
        head = (mesa / 'asahi/lib/agx_tilebuffer.h').read_text()
        inline = (mesa / 'gallium/auxiliary/util/u_inlines.h').read_text()
        frame = (mesa / 'gallium/auxiliary/util/u_framebuffer.c').read_text()
        limits = '\n'.join(re.findall(r'^#define (?:MAX_BYTES_PER_SAMPLE|MIN_TILE_SIZE_PX) .*$', tile, re.M))
        scene = (WINSYS / 'agx_win32_asahi_scene.c').read_text()
        parts = {
            'TILE': '\n'.join([limits, mesa_body(tile, 'agx_select_tile_size'), mesa_body(tile, 'format_align_B'),
                               mesa_body(tile, 'agx_build_tilebuffer_layout'), mesa_body(head, 'agx_tilebuffer_spills')]),
            'FRAMEBUFFER': mesa_body(inline, 'pipe_surface_equal') + mesa_body(frame, 'util_framebuffer_state_equal'),
            'GET_FOR': body(cls.batch, 'agx_get_batch_for_framebuffer'), 'GET': body(cls.batch, 'agx_get_batch'),
            'SET': body(cls.state, 'agx_set_framebuffer_state'),
            'CLEAR_BODY': body(cls.pipe, 'agx_clear_windows_body'), 'CLEAR': body(cls.pipe, 'agx_clear'),
            'FAST': body(scene, 'AgxWin32AsahiClearIsFast'), 'JOINS': body(scene, 'AgxWin32AsahiStencilClearJoins'),
            'NOTE': body(scene, 'AgxWin32AsahiStencilClearNote'),
            'EPILOG': re.search(r'link_key\.epilog\.fs\.rt_formats\[i\] = ([^;]+);', body(cls.state, 'agx_update_fs'))[1]}
        source = MODEL
        for name, text in parts.items():
            source = source.replace('@@' + name + '@@', text)
        assert '@@' not in source
        p = Path(cls.tmp.name)
        (p / 'test.c').write_text(source)
        build = subprocess.run(['clang', '-std=gnu11', '-O1', '-Wall', '-Werror', '-Wno-unused-function', '-fsanitize=address,undefined',
                                '-I', str(WINSYS), str(p / 'test.c'), '-lm', '-o', str(p / 'test')], capture_output=True, text=True)
        assert build.returncode == 0, build.stderr
        cls.binary = p / 'test'

    def run_model(self, on, value):
        env = {k: v for k, v in os.environ.items() if k != 'APPLE_AGX_PASS_JOIN'}
        if value is not None:
            env['APPLE_AGX_PASS_JOIN'] = value
        run = subprocess.run([str(self.binary), '1' if on else '0'], capture_output=True, text=True, timeout=120, env=env)
        self.assertEqual(run.returncode, 0, run.stderr + run.stdout)
        return int(run.stdout.split()[0])

    def test_joined_passes_leave_the_bytes_of_immediate_mode(self):
        on = self.run_model(True, None)
        self.assertLess(on, self.run_model(False, '0'))

    def test_a_stencil_clear_inside_a_pass_leaves_the_planes_of_immediate_mode(self):
        passes = {}
        for join in ('1', '0'):
            for on in ('1', '0'):
                env = dict(os.environ, APPLE_AGX_PASS_JOIN=join, APPLE_AGX_STENCIL_CLEAR_JOIN=on)
                run = subprocess.run([str(self.binary), join, on], capture_output=True, text=True, timeout=120, env=env)
                self.assertEqual(run.returncode, 0, run.stderr + run.stdout)
                passes[join + on] = int(run.stdout.split()[0])
        self.assertLess(passes['11'], passes['01'])
        self.assertLess(passes['01'], passes['00'])
        self.assertLess(passes['11'], passes['10'])

    def test_every_format_a_draw_uses_is_the_bound_one(self):
        fs = body(self.state, 'agx_update_fs')
        self.assertNotIn('batch->key.cbufs[i].format', fs)
        self.assertEqual(fs.count('ctx->framebuffer.cbufs[i].format'), 2)  # epilogue and framebuffer fetch

    def test_the_check_precedes_what_could_join_the_batch(self):
        draw = self.state[self.state.rindex('\nagx_draw_vbo('):]
        draw = draw[:draw.index('\n}\n')]
        order = [draw.index(t) for t in ('ctx->windows_draw_bindings = NULL;\n#ifdef APPLE_AGX_GPUVA_WINSYS\n   agx_win32_join_draw(ctx);\n#endif',
                                         'agx_legalize_feedback_loops(ctx);', 'bindings(ctx->windows_draw_bindings_data)',
                                         'struct agx_batch *batch = agx_get_batch(ctx);')]
        self.assertEqual(order, sorted(order))
        init = body(self.batch, 'agx_batch_init')
        self.assertIn('batch->windows_joins = batch->windows_join_view = 0;', init)
        self.assertIn('batch->windows_stencil_clear = false;', init)
        self.assertLess(self.header.index('struct agx_batch *agx_get_batch('), self.header.index('#include "agx_win32_pass_join.h"'))

    def test_the_fast_clear_question_ends_a_joined_pass_first(self):
        scene = (WINSYS / 'agx_win32_asahi_scene.c').read_text()
        fast = body(scene, 'AgxWin32AsahiClearIsFast')
        self.assertLess(fast.index('agx_win32_join_clear(ctx, buffers);'), fast.index('agx_get_batch(ctx)'))


OWNER = r'''
#include <cassert>
#include <cstdint>
#include <vector>
#define AGX_D3D12_HEAP_STAGES 6
#define AGX_D3D12_HEAP_CS 5
struct pipe_resource {int id;};struct pipe_context {int x;};
struct AGX_D3D12_BUFFER {void *Resource;};
struct AGX_D3D12_HEAP_BINDING {const AGX_D3D12_BUFFER *Textures,*Writes;unsigned TextureCount,WriteCount;unsigned long long WholeSerial;};
struct AGX_D3D12_OWNER {pipe_context *Context;AGX_D3D12_HEAP_BINDING PendingHeaps[AGX_D3D12_HEAP_STAGES];
 struct {unsigned long long Batch,Serial;bool Writes;} JoinHeap[AGX_D3D12_HEAP_CS];};
static unsigned long long joined;static unsigned asked,ended;static int target;
extern "C" unsigned long long AgxWin32AsahiJoinedBatch(pipe_context *){return joined;}
extern "C" int AgxWin32AsahiJoinedTarget(pipe_context *,pipe_resource *r){++asked;return r&&r->id==target;}
extern "C" void AgxWin32AsahiEndJoined(pipe_context *){assert(joined);++ended;joined=0;}
@@JOIN@@
int main(){
 pipe_context p={0};AGX_D3D12_OWNER o={};o.Context=&p;pipe_resource r[4]={{1},{2},{3},{4}};AGX_D3D12_BUFFER b[4]={{&r[0]},{&r[1]},{&r[2]},{nullptr}};
 o.PendingHeaps[1]={b,nullptr,4,0,0};target=9;
 join_heaps(&o);assert(!asked&&!ended);                 /* no joined pass: nothing is looked through */
 joined=7;join_heaps(&o);assert(asked==4&&!ended);
 join_heaps(&o);assert(asked==8);                       /* a table's own list may change under the same address */
 target=2;join_heaps(&o);assert(ended==1);
 o.PendingHeaps[1]={b,nullptr,4,0,55};target=9;joined=8;asked=0;join_heaps(&o);join_heaps(&o);assert(asked==4);  /* a whole heap: once per pass */
 joined=9;join_heaps(&o);assert(asked==8);
 o.PendingHeaps[1]={b,b,4,4,55};join_heaps(&o);assert(asked==16);join_heaps(&o);assert(asked==16);  /* its writes are a second list */
 o.PendingHeaps[1]={b,b,4,4,56};target=1;join_heaps(&o);assert(ended==2);
 o.PendingHeaps[1]={nullptr,b,0,4,0};joined=10;join_heaps(&o);assert(ended==3);
 o.PendingHeaps[1]={};o.PendingHeaps[AGX_D3D12_HEAP_CS]={b,nullptr,4,0,0};joined=11;join_heaps(&o);assert(ended==3); /* compute has a pass of its own */
 return 0;}
'''


class OwnerTables(unittest.TestCase):
    def test_a_table_that_reaches_a_target_ends_the_pass(self):
        owner = (WINSYS / 'agx_d3d12_windows.cpp').read_text()
        heaps = body(owner, 'bind_heaps')
        self.assertLess(heaps.index('if (!compute) join_heaps(owner);'), heaps.index('bind_heap_samplers(owner, compute)'))
        with tempfile.TemporaryDirectory(prefix='pass-join-') as td:
            p = Path(td)
            (p / 't.cpp').write_text(OWNER.replace('@@JOIN@@', body(owner, 'join_heaps')))
            build = subprocess.run(['clang++', '-std=c++17', '-Wall', '-Werror', '-fsanitize=address,undefined', str(p / 't.cpp'),
                                    '-o', str(p / 't')], capture_output=True, text=True)
            self.assertEqual(build.returncode, 0, build.stderr)
            run = subprocess.run([str(p / 't')], capture_output=True, text=True, timeout=20)
            self.assertEqual(run.returncode, 0, run.stderr)


if __name__ == '__main__':
    unittest.main()
