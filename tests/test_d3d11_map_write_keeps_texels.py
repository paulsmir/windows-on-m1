"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?

D3D11_MAP_WRITE of a staging texture keeps the texels that the program does not
write. Mesa maps a tiled texture through a copy that starts from zero and is
tiled back whole, so without PIPE_MAP_READ those texels became zero. Depth
staging textures are tiled since 2a8491fe3; textures with mipmaps always were.
The frontend's own choice of the map flags runs here with the projected
agx_transfer_map and agx_transfer_unmap.
"""
from pathlib import Path
import subprocess
import tempfile
import unittest

from test_d3d10_shader_fields_init import ROOT, function_body, project
from test_umd_buffer_map_failure import HARNESS

SCRIPT = ROOT / 'drivers/apple-agx/mesa/scripts/build-native-asahi-state.py'

CASES = r'''
#define agx_transfer(t) ((struct agx_transfer *)(t))
static void agx_flush_readers(struct agx_context *p,struct agx_resource *r,const char *s) { (void)p;(void)r;(void)s; }
static void agx_blit_from_staging(struct pipe_context *p,struct agx_transfer *t) { (void)p;(void)t;assert(0); }
#define agx_win32_tile_cached(...) false
#define ail_detile(m,d,l,level,stride,x,y,w,h) tile(m,d,stride,x,y,w,h,0)
#define ail_tile(m,s,l,level,stride,x,y,w,h) tile(m,s,stride,x,y,w,h,1)
/* 16x16 texels of a byte in Morton order */
static unsigned place(unsigned x,unsigned y) { unsigned at=0;for(unsigned b=0;b<4;++b) at|=(x>>b&1)<<2*b|(y>>b&1)<<(2*b+1);return at; }
static void tile(void *tiled,void *rows,unsigned stride,int x,int y,int w,int h,int write) {
  for(int j=0;j<h;++j) for(int i=0;i<w;++i) {
    unsigned char *t=(unsigned char *)tiled+place(x+i,y+j),*r=(unsigned char *)rows+j*stride+i;
    if(write) *t=*r; else *r=*t; } }
static void agx_transfer_unmap(struct pipe_context *pctx,struct pipe_transfer *transfer)
@@UNMAP@@
static void *agx_map(struct pipe_context *pctx,struct pipe_resource *resource,unsigned level,unsigned usage,const struct pipe_box *box,struct pipe_transfer **out_transfer)
@@MAP@@
enum { D3D10_DDI_MAP_READ=1,D3D10_DDI_MAP_WRITE,D3D10_DDI_MAP_READWRITE,D3D10_DDI_MAP_WRITE_DISCARD,D3D10_DDI_MAP_WRITE_NOOVERWRITE };
enum { PIPE_MAP_DISCARD_RANGE=64,PIPE_MAP_UNSYNCHRONIZED=128 };
typedef struct { bool buffer; unsigned NumSubResources; } Resource;
static unsigned map_usage(const Resource *resource,unsigned DDIMap) {
@@USAGE@@
  return usage; }
int main(void) {
  unsigned char bytes[256],before[256];
  struct agx_resource r={0};r.base.target=2;r.bo=bytes;r.layout.levels=1;twiddled=true;
  struct agx_context ctx={0};struct pipe_box box={0,0,0,16,16,1};struct pipe_transfer *t=NULL;
  const Resource texture={false,1},buffer={true,1};
  for(unsigned type=D3D10_DDI_MAP_WRITE;type<=D3D10_DDI_MAP_READWRITE;++type) {
    for(unsigned i=0;i<256;++i) bytes[i]=before[i]=(unsigned char)(i*7+3);
    unsigned char *map=agx_map(&ctx.base,&r.base,0,map_usage(&texture,type),&box,&t);
    assert(map && t);
    for(unsigned x=2;x<9;++x) map[5*t->stride+x]=(unsigned char)(200+x); /* a part of one row */
    agx_transfer_unmap(&ctx.base,t);
    for(unsigned y=0;y<16;++y) for(unsigned x=0;x<16;++x)
      assert(bytes[place(x,y)]==(y==5 && x>=2 && x<9 ? 200+x : before[place(x,y)]));
  }
  /* a discard map promises nothing and must not pay for a read; buffers are mapped in place */
  assert(!(map_usage(&texture,D3D10_DDI_MAP_WRITE_DISCARD)&PIPE_MAP_READ));
  assert(map_usage(&buffer,D3D10_DDI_MAP_WRITE)==PIPE_MAP_WRITE);
  assert(map_usage(&texture,D3D10_DDI_MAP_READ)==PIPE_MAP_READ);
  return 0;
}
'''


class MapWriteKeepsTexels(unittest.TestCase):
    def test_a_partly_written_tiled_staging_texture(self):
        script = SCRIPT.read_text()
        start = script.index('   unsigned usage = DDIMap == D3D10_DDI_MAP_READ ?')
        usage = script[start:script.index(';\n', start) + 2]
        with tempfile.TemporaryDirectory(prefix='map-write-') as tmp:
            out = project(Path(tmp) / 'out')
            if out is None:
                self.skipTest('pinned projection inputs unavailable')
            pipe = (out / 'src/gallium/drivers/asahi/agx_pipe.c').read_text()
            shim = HARNESS[:HARNESS.index('static void *agx_transfer_map(')]
            src, exe = Path(tmp) / 't.c', Path(tmp) / 't'
            src.write_text(shim + CASES.replace('@@UNMAP@@', function_body(pipe, 'agx_transfer_unmap'))
                           .replace('@@MAP@@', function_body(pipe, 'agx_transfer_map'))
                           .replace('@@USAGE@@', usage))
            built = subprocess.run(['clang', '-std=c11', '-include', str(Path(__file__).with_name('d3d12_wait_disabled_fixture.h')),
                                    '-fsanitize=address,undefined', str(src), '-o', str(exe)], capture_output=True, text=True)
            self.assertEqual(built.returncode, 0, built.stderr)
            ran = subprocess.run([str(exe)], capture_output=True, text=True)
            self.assertEqual(ran.returncode, 0, ran.stdout + ran.stderr)


if __name__ == '__main__':
    unittest.main()
