"""PASS-END (receipt only): why each render batch was submitted, and the framebuffer key it was drawn with.

WHAT REAL BUG WILL THIS TEST CATCH?
Portal 2's slow frames submit 3 more render jobs than their passes and resolves explain (EXP3398); the perf table folds
the causes into "(other)". A receipt that names a stale cause would send the next change to the wrong place. So:
- the cause is the one of the flush that is running, also when it was asked for an idle batch before, and none
  outside of one (the real projected flush functions run here);
- the key words tell two formats, levels or layers of one texture apart, as util_framebuffer_state_equal does;
- without APPLE_AGX_D3D12_JOB_BARRIERS=1 and a trace file no line is built.
"""
from pathlib import Path
import subprocess
import tempfile
import unittest

from g3_vidmm_replay import body
from test_d3d10_shader_fields_init import ROOT, project

WINSYS = ROOT / 'drivers/apple-agx/mesa/winsys'

FLUSHES = r'''
#define APPLE_AGX_GPUVA_WINSYS 1
#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#define foreach_active(c,i) for(i=0;i<4;i++) if((c)->slots_active&(1u<<i))
#define foreach_submitted(c,i) for(i=0;i<4;i++) if((c)->slots_submitted&(1u<<i))
#define perf_debug_ctx(...) ((void)0)
#define AGX_WIN32_FOLD_CAUSE_HAZARD 0
#define AGX_WIN32_FOLD_CAUSE_RESOURCE 0
#define AGX_WIN32_FOLD_CAUSE_FLUSH_ALL 0
enum {AgxWaitFlush,AgxWaitSyncReaders};
static unsigned AgxWin32WaitBegin(unsigned s){return s;}
static void AgxWin32WaitEnd(unsigned t){(void)t;}
struct agx_context;
struct agx_batch {struct agx_context *ctx;unsigned index;};
struct agx_context {const char *windows_flush_cause;unsigned slots_active,slots_submitted;struct {struct agx_batch slots[4];} batches;};
struct agx_bo {unsigned handle;};
struct agx_resource {struct agx_bo *bo;};
static struct agx_batch *writer;
static char log_[256];
static bool agx_batch_is_active(struct agx_batch *b){return b->ctx->slots_active&(1u<<b->index);}
static bool agx_batch_is_submitted(struct agx_batch *b){return b->ctx->slots_submitted&(1u<<b->index);}
static bool agx_batch_uses_bo(struct agx_batch *b,struct agx_bo *bo){(void)bo;return b->index==1;}
static struct agx_batch *agx_writer_get(struct agx_context *c,unsigned h){(void)c;(void)h;return writer;}
static bool agx_win32_fold_defers(struct agx_context *c,struct agx_batch *b,struct agx_batch *e,unsigned w){(void)c;(void)b;(void)e;(void)w;return false;}
static void agx_win32_fold_cause(struct agx_batch *b,unsigned c){(void)b;(void)c;}
static void agx_flush_batch(struct agx_context *c,struct agx_batch *b){
 c->slots_active&=~(1u<<b->index);c->slots_submitted|=1u<<b->index;
 strcat(log_,c->windows_flush_cause?c->windows_flush_cause:"-");strcat(log_,";");}
static void agx_sync_batch(struct agx_context *c,struct agx_batch *b){if(agx_batch_is_active(b))agx_flush_batch(c,b);c->slots_submitted&=~(1u<<b->index);}
@@PRODUCTION@@
static struct agx_context c;
static void open_all(void){c.slots_active=15;c.slots_submitted=0;}
static void want(const char *t){if(strcmp(log_,t)||c.windows_flush_cause){fprintf(stderr,"got %s want %s\n",log_,t);assert(0);}log_[0]=0;}
int main(void){
 struct agx_bo bo={1};struct agx_resource r={&bo};
 for(unsigned i=0;i<4;i++){c.batches.slots[i].ctx=&c;c.batches.slots[i].index=i;}
 open_all();agx_flush_batch_for_reason(&c,&c.batches.slots[0],"query");want("query;");
 agx_flush_batch_for_reason(&c,&c.batches.slots[0],"idle");want(""); /* nothing was open: no cause is left */
 agx_flush_batch(&c,&c.batches.slots[2]);want("-;");
 agx_flush_batch_for_reason(&c,&c.batches.slots[3],NULL);want("-;");
 open_all();agx_flush_readers_except(&c,&r,NULL,"write",false);want("write;");
 writer=&c.batches.slots[2];agx_flush_writer_except(&c,&r,NULL,"read",false);want("read;");
 agx_flush_writer_except(&c,&r,writer,"own",true);want("");
 open_all();agx_sync_batch_for_reason(&c,&c.batches.slots[1],"slots");want("slots;");
 c.slots_active=5;agx_flush_all(&c,"all");want("all;all;");
 c.slots_active=2;c.slots_submitted=0;agx_sync_all(&c,"sync all");want("sync all;");
 return 0;}
'''

KEY = r'''
#include <assert.h>
#include <stdint.h>
#include <string.h>
struct agx_bo {unsigned handle;};
struct pipe_resource {struct agx_bo *bo;};
#define agx_resource(p) (p)
struct pipe_surface {unsigned format:16;unsigned nr_samples:16;unsigned first_layer:16;unsigned last_layer:16;unsigned level;struct pipe_resource *texture;};
struct pipe_framebuffer_state {uint32_t width,height;uint16_t layers;uint8_t samples,nr_cbufs;struct pipe_surface cbufs[8],zsbuf;};
struct agx_context {const char *windows_flush_cause;};
struct agx_batch {struct agx_context *ctx;struct pipe_framebuffer_state key;unsigned clear,load,draws,windows_joins;};
#include "agx_win32_pass_end.h"
int main(void){
 uint32_t v[AGX_WIN32_PASS_END_VALUES+1],w[AGX_WIN32_PASS_END_VALUES];char text[25]={0};
 _Static_assert(AGX_WIN32_PASS_END_VALUES<=32,"AdmissionUmdDiagnostic drops longer lines");
 struct agx_bo a={11},z={12};struct pipe_resource ra={&a},rz={&z};struct agx_context c={"a cause that is longer than its words"};
 struct agx_batch b={.ctx=&c,.clear=5,.load=6,.draws=70,.windows_joins=9};
 b.key.width=1280;b.key.height=800;b.key.samples=4;b.key.nr_cbufs=8;
 for(unsigned i=0;i<8;i++)b.key.cbufs[i]=(struct pipe_surface){.format=91,.texture=i==1?0:&ra};
 b.key.zsbuf=(struct pipe_surface){.format=150,.texture=&rz};
 memset(v,0xee,sizeof(v));assert(agx_win32_pass_end_values(&b,v)==AGX_WIN32_PASS_END_VALUES&&v[AGX_WIN32_PASS_END_VALUES]==0xeeeeeeee);
 assert(v[0]==70&&v[1]==(1280|800<<16)&&v[2]==5&&v[3]==6&&v[4]==(4|8<<24));
 memcpy(text,&v[5],24);assert(!strcmp(text,"a cause that is longer t"));
 assert(v[11]==12&&v[12]==150&&v[13]==11&&v[14]==91&&!v[15]&&!v[16]&&v[AGX_WIN32_PASS_END_VALUES-1]==9);
 b.key.cbufs[0].format=87;agx_win32_pass_end_values(&b,w);assert(w[14]!=v[14]&&w[13]==v[13]);
 b.key.cbufs[0].format=91;b.key.cbufs[0].level=1;agx_win32_pass_end_values(&b,w);assert(w[14]!=v[14]);
 b.key.cbufs[0].level=0;b.key.cbufs[0].first_layer=b.key.cbufs[0].last_layer=3;agx_win32_pass_end_values(&b,w);assert(w[14]!=v[14]);
 c.windows_flush_cause=0;b.key.nr_cbufs=0;b.key.zsbuf.texture=0;
 assert(agx_win32_pass_end_values(&b,w)==14&&!w[5]&&!w[10]&&!w[11]&&!w[12]&&w[13]==9);
 return 0;}
'''


class PassEnd(unittest.TestCase):
    def run_c(self, source):
        with tempfile.TemporaryDirectory(prefix='pass-end-') as td:
            p = Path(td)
            (p / 'test.c').write_text(source)
            build = subprocess.run(['clang', '-std=c11', '-Wall', '-Werror', '-Wno-unused-function', '-fsanitize=address,undefined',
                                    '-I', str(WINSYS), str(p / 'test.c'), '-o', str(p / 'test')], capture_output=True, text=True)
            self.assertEqual(build.returncode, 0, build.stderr)
            run = subprocess.run([str(p / 'test')], capture_output=True, text=True, timeout=20)
            self.assertEqual(run.returncode, 0, run.stderr)

    def test_the_cause_is_the_running_flush(self):
        with tempfile.TemporaryDirectory(prefix='pass-end-') as td:
            out = project(Path(td) / 'native')
            if out is None:
                raise unittest.SkipTest('reference Mesa tree not available')
            batch = (out / 'src/gallium/drivers/asahi/agx_batch.c').read_text()
            state = (out / 'src/gallium/drivers/asahi/agx_state.h').read_text()
        self.assertIn('   const char *windows_flush_cause;\n', state)
        names = ('agx_flush_batch_for_reason', 'agx_sync_batch_for_reason', 'agx_flush_readers_except',
                 'agx_flush_writer_except', 'agx_flush_all', 'agx_sync_all')
        self.run_c(FLUSHES.replace('@@PRODUCTION@@', '\n'.join(body(batch, n) for n in names)))

    def test_key_words(self):
        self.run_c(KEY)

    def test_off_by_default(self):
        owner = (WINSYS / 'agx_d3d12_windows.cpp').read_text()
        self.assertIn('AgxWin32PassEndHook = owner_job_receipt_enabled() ? owner_pass_end : NULL;', owner)
        submit = (WINSYS / 'agx_win32_gpuva_batch.c').read_text()
        self.assertEqual(submit.count('agx_win32_pass_end_values('), 1)
        self.assertIn('  if(AgxWin32PassEndHook) {\n    uint32_t values[AGX_WIN32_PASS_END_VALUES];\n', submit)


if __name__ == '__main__':
    unittest.main()
