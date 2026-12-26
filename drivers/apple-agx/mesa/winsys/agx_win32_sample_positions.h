/* Programmable sample positions (D3D12 SetSamplePositions, one pattern per
 * pixel). PPP_MULTISAMPLECTL holds one byte per sample, (y << 4) | x, in 1/16
 * pixel from the pixel's left top corner (Honeykrisp hk_pack_ppp_multisamplectrl);
 * D3D12 counts from the pixel's centre, -8..7, y downwards as well. The word is
 * one value per render pass, also what the shaders read as sample position, so
 * a batch that has drawn with other positions must end first. */
#ifndef AGX_WIN32_SAMPLE_POSITIONS_H
#define AGX_WIN32_SAMPLE_POSITIONS_H

/* xy: x, y of each sample. 0: a count that tier 1 does not program, or a
 * position that does not exist. */
static inline int AgxWin32SamplePositionsPack(unsigned samples, const signed char *xy, unsigned *word) {
  unsigned packed = 0, i;
  if ((samples != 2u && samples != 4u) || !xy) return 0;
  for (i = 0; i < samples; ++i) {
    const int x = xy[2u * i] + 8, y = xy[2u * i + 1u] + 8;
    if (x < 0 || x > 15 || y < 0 || y > 15) return 0;
    packed |= (((unsigned)y << 4) | (unsigned)x) << (8u * i);
  }
  *word = packed;
  return 1;
}
/* The word of a batch: the application's only for its own sample count
 * (set_samples 0: no positions set), else Asahi's standard one. */
static inline unsigned AgxWin32SamplePositionsWord(unsigned batch_samples, unsigned set_samples, unsigned set_word,
                                                   unsigned standard_word) {
  return set_samples && set_samples == batch_samples ? set_word : standard_word;
}
enum { AGX_WIN32_SAMPLES_KEEP = 0, AGX_WIN32_SAMPLES_REWRITE = 1, AGX_WIN32_SAMPLES_SPLIT = 2 };
/* What the open batch needs before a draw with the word wanted: an untouched
 * batch takes it when it is initialized, a cleared one is rewritten, one with
 * draws is submitted and the draw loads its attachments in a new batch. */
static inline int AgxWin32SamplePositionsStep(int initialized, unsigned draws, unsigned batch_word, unsigned wanted) {
  if (!initialized || batch_word == wanted) return AGX_WIN32_SAMPLES_KEEP;
  return draws ? AGX_WIN32_SAMPLES_SPLIT : AGX_WIN32_SAMPLES_REWRITE;
}
#endif
