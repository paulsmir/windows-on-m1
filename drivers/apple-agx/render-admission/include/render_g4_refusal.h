#ifndef RENDER_G4_REFUSAL_H
#define RENDER_G4_REFUSAL_H

/* Two receipts of jobs the submit parser refused outside of
 * DxgkDdiSubmitCommandVirtual (that one has Wom1G4SubmitFailure). Counters
 * only: nothing reads them back to decide anything.
 *   Wom1G4PreflightRefusal: a UMD's check before SubmitCommandCb. The parser
 *     refused the envelope; the job was never submitted.
 *   Wom1G4BeginRefusal: the worker's BeginJob, which proves an accepted job
 *     again when it starts. Refusals 3 to 7 end that job alone (its owner's
 *     device is lost, or a GDI job's drawing); any other stops the scheduler until a reset.
 * Each is written at the refusals 1, 2, 4, 8, ... and with every other export
 * of the same worker, so Total is a lower bound while the driver runs: once
 * the worker has run, the real number is below twice Total. An orderly stop
 * writes the exact one.
 * No value, or an unchanged one, does not prove that nothing was refused. Not
 * counted, because the parser did not run or did not refuse:
 *   preflight: a command buffer whose memory is not there yet (the UMD touches
 *     it and asks again; its second such answer is a lost device); a wrong
 *     context, device or process; a private scene or lease that is gone; wrong
 *     private data size; the render's size, attachment count or output;
 *   begin: a refused depth-two successor, which starts again alone.
 * Both are absent in a guest that never had one. A value stays in the registry
 * across boots, and WrittenMs changes with every write: compare the bytes with
 * a copy taken before the run. */
#define ADMISSION_G4_REFUSAL_VERSION 1u

typedef struct _ADMISSION_G4_REFUSAL {
  unsigned int Version, Bytes;
  unsigned int Total;       /* refusals since the driver started, see above */
  unsigned int WrittenMs;   /* interrupt time of this registry write */
  /* The first refusal since the driver started. */
  unsigned int Refusal;     /* begin: AdmissionGpuvaG3BeginJobAs's 1..11 */
  unsigned int Fence;       /* begin: the job's fence; preflight: 0 */
  unsigned int Pid;
  unsigned int Envelope;    /* AGX4 header version, 0 = no native envelope */
  unsigned int ParseResult; /* APPLE_AGX_G4_PARSE_RESULT, 0 = the parser agreed */
  /* APPLE_AGX_G4_FAILURE. Subsite 3: Ordinal is the rule number of
   * apple_agx_g4_render_rules.h. */
  unsigned int Subsite, Kind, Ordinal;
  unsigned long long Va;
  unsigned int AccessBytes, Write;
} ADMISSION_G4_REFUSAL;
typedef char ADMISSION_G4_REFUSAL_SIZE[
    sizeof(ADMISSION_G4_REFUSAL) == 64u ? 1 : -1];

#endif
