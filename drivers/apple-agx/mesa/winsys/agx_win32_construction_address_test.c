#include "agx_win32_construction_address.h"
#include <assert.h>
int main(void){AGX_WIN32_CONSTRUCTION_SPACE s; APPLE_AGX_U64 a=0,b=0,r=0;assert(AgxWin32ConstructionInitialize(&s,0x1000000000ULL,7)==AgxWin32ConstructionSuccess);assert(AgxWin32ConstructionReserve(&s,1,11,1,&a)==AgxWin32ConstructionSuccess&&a==0x1000000000ULL);assert(AgxWin32ConstructionReserve(&s,2,12,0x4001,&b)==AgxWin32ConstructionSuccess&&b==0x1000004000ULL);assert(AgxWin32ConstructionResolve(&s,1,11,0,1,&r)==AgxWin32ConstructionSuccess&&r==a);assert(AgxWin32ConstructionResolve(&s,1,12,0,1,&r)==AgxWin32ConstructionStale);assert(AgxWin32ConstructionResolve(&s,2,12,0x4001,1,&r)==AgxWin32ConstructionRange);assert(AgxWin32ConstructionRelease(&s,1,11)==AgxWin32ConstructionSuccess);assert(AgxWin32ConstructionResolve(&s,1,11,0,1,&r)==AgxWin32ConstructionStale);
/* More live BOs than any fixed table had; each keeps its address, also while
 * others are released and the table grows. */
assert(AgxWin32ConstructionRelease(&s,2,12)==AgxWin32ConstructionSuccess && !s.Objects);
assert(AgxWin32ConstructionInitialize(&s,0x1000000000ULL,7)==AgxWin32ConstructionSuccess);
enum { MANY=100000 };
#define SLOT(i) (0x1000000000ULL+((i)-1ull)*0x4000ull)
for(unsigned i=1;i<=MANY;++i)
  assert(AgxWin32ConstructionReserve(&s,i,i+5ull,1,&a)==AgxWin32ConstructionSuccess && a==SLOT(i));
assert(AgxWin32ConstructionReserve(&s,7,12,1,&a)==AgxWin32ConstructionState && !a);
assert(AgxWin32ConstructionReserve(&s,7,13,1,&a)==AgxWin32ConstructionStale && !a);
for(unsigned i=1;i<=MANY;++i) if(i%3u) assert(AgxWin32ConstructionRelease(&s,i,i+5ull)==AgxWin32ConstructionSuccess);
for(unsigned i=1;i<=MANY;++i) {
  const AGX_WIN32_CONSTRUCTION_RESULT want=i%3u?AgxWin32ConstructionStale:AgxWin32ConstructionSuccess;
  assert(AgxWin32ConstructionResolve(&s,i,i+5ull,0,1,&r)==want && r==(i%3u?0:SLOT(i)));
}
for(unsigned i=3;i<=MANY;i+=3u) assert(AgxWin32ConstructionRelease(&s,i,i+5ull)==AgxWin32ConstructionSuccess);
assert(!s.Objects && !s.Count && s.Next==SLOT(MANY+1ull));
return 0;}
