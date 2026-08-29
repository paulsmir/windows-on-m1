#include "apple_agx_gfx_handoff.h"
#include <assert.h>
#include <string.h>

typedef struct _FAKE { unsigned char m[J313_AGX_G2_HANDOFF_SIZE];
  unsigned long long now; unsigned int relax; } FAKE;
static unsigned char r8(void *c,unsigned int o,unsigned char *v){FAKE*f=c;if(o>=sizeof(f->m))return 0;*v=f->m[o];return 1;}
static unsigned char r32(void*c,unsigned int o,unsigned int*v){FAKE*f=c;unsigned int i;if(o>sizeof(f->m)-4)return 0;*v=0;for(i=0;i<4;i++)*v|=(unsigned int)f->m[o+i]<<(i*8);return 1;}
static unsigned char w8(void*c,unsigned int o,unsigned char v){FAKE*f=c;if(o>=sizeof(f->m))return 0;f->m[o]=v;return 1;}
static unsigned char w32(void*c,unsigned int o,unsigned int v){FAKE*f=c;unsigned int i;if(o>sizeof(f->m)-4)return 0;for(i=0;i<4;i++)f->m[o+i]=(unsigned char)(v>>(i*8));return 1;}
static void barrier(void*c){(void)c;} static void relax(void*c){FAKE*f=c;f->now++;f->relax++;}
static unsigned long long now(void*c){return ((FAKE*)c)->now;}
static APPLE_AGX_GFX_HANDOFF_STATE bind(FAKE*f){APPLE_AGX_GFX_HANDOFF_STATE s;APPLE_AGX_GFX_HANDOFF_REGION r={J313_AGX_G2_HANDOFF_BASE,(unsigned int)J313_AGX_G2_HANDOFF_SIZE};APPLE_AGX_GFX_HANDOFF_IO io={f,r8,r32,w8,w32,barrier,relax,now};memset(&s,0,sizeof(s));assert(AppleAgxGfxHandoffBindJ313(&s,&r,&io)==AppleAgxGfxHandoffResultOk);return s;}
int main(void){FAKE f;APPLE_AGX_GFX_HANDOFF_STATE s;memset(&f,0,sizeof(f));s=bind(&f);assert(AppleAgxGfxHandoffAcquire(&s,10)==AppleAgxGfxHandoffResultOk);assert(s.Locked);assert(AppleAgxGfxHandoffRelease(&s)==AppleAgxGfxHandoffResultOk);assert(!s.Locked);memset(&f,0,sizeof(f));f.m[APPLE_AGX_GFX_HANDOFF_LOCK_FW_OFFSET]=1;s=bind(&f);assert(AppleAgxGfxHandoffAcquire(&s,3)==AppleAgxGfxHandoffResultTimeout);assert(!f.m[APPLE_AGX_GFX_HANDOFF_LOCK_AP_OFFSET]);return 0;}
