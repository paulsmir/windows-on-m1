/* SGX-READS contract (render_sgx_reads.h): a list is armed only when every offset is 4-aligned, inside the 64 MiB SGX
 * window and outside the gfx-asc mailbox page; any bad entry refuses the WHOLE list (nothing is read) with its reason and
 * index; absent = off; a snapshot reads exactly the armed offsets in order into a 16-entry ring. */
#include <assert.h>
#include <string.h>
#include "render_sgx_reads.h"
static ADMISSION_SGX_READS r;
static unsigned reads, last[64];
static unsigned fake(void *c, unsigned o) { (void)c; last[reads % 64] = o; ++reads; return o ^ 0xa5a5a5a5u; }
static unsigned conf(const unsigned *offs, unsigned n) {
  unsigned char b[300]; unsigned i;
  for (i = 0; i < n; ++i) { b[4*i] = offs[i]; b[4*i+1] = offs[i] >> 8; b[4*i+2] = offs[i] >> 16; b[4*i+3] = offs[i] >> 24; }
  return AdmissionSgxReadsConfigure(&r, n ? b : 0, n * 4u); }
int main(void) {
  static const unsigned good[3] = {0xd14000u, 0x2400044u, 0x17620u};
  unsigned i, many[65];
  assert(conf(0, 0) == ADMISSION_SGX_READS_OFF && r.Count == 0 && r.Bytes == sizeof r);
  assert(!AdmissionSgxReadsRecord(&r, fake, 0, 1, 1) && reads == 0);           /* off: nothing read */
  assert(conf(good, 3) == ADMISSION_SGX_READS_ON && r.Count == 3);
  assert(AdmissionSgxReadsRecord(&r, fake, 0, 100, 0));
  assert(reads == 3 && last[0] == 0xd14000u && last[1] == 0x2400044u && last[2] == 0x17620u);
  assert(r.Ring[0].Qpc == 100 && r.Ring[0].Kind == 0 && r.Ring[0].Values[1] == (0x2400044u ^ 0xa5a5a5a5u) && r.Ring[0].Values[3] == 0);
  for (i = 0; i < 20; ++i) assert(AdmissionSgxReadsRecord(&r, fake, 0, 200 + i, 1));
  assert(r.Entries == ADMISSION_SGX_READS_RING && r.Next == (1 + 20) % ADMISSION_SGX_READS_RING);
  { const unsigned b1[2] = {0xd14000u, 0x17622u}; assert(conf(b1, 2) == ADMISSION_SGX_READS_REFUSED_ALIGN && r.BadIndex == 1 && r.Count == 0); }
  { const unsigned b2[1] = {0x4000000u}; assert(conf(b2, 1) == ADMISSION_SGX_READS_REFUSED_RANGE); }
  { const unsigned b3[1] = {0x3fffffcu}; assert(conf(b3, 1) == ADMISSION_SGX_READS_ON); }
  { const unsigned b4[2] = {0x17620u, 0x2408830u}; assert(conf(b4, 2) == ADMISSION_SGX_READS_REFUSED_MAILBOX && r.BadIndex == 1); }
  { const unsigned b5[1] = {0x2407ffcu}; assert(conf(b5, 1) == ADMISSION_SGX_READS_ON); }
  { const unsigned b6[1] = {0x2409000u}; assert(conf(b6, 1) == ADMISSION_SGX_READS_ON); }
  for (i = 0; i < 65; ++i) many[i] = 4u * i;
  assert(conf(many, 65) == ADMISSION_SGX_READS_REFUSED_LENGTH);
  assert(conf(many, 64) == ADMISSION_SGX_READS_ON && r.Count == 64);
  assert(AdmissionSgxReadsConfigure(&r, (const unsigned char *)many, 6) == ADMISSION_SGX_READS_REFUSED_LENGTH);
  reads = 0; conf(good, 0); assert(!AdmissionSgxReadsRecord(&r, fake, 0, 1, 1) && reads == 0);
  return 0;
}
