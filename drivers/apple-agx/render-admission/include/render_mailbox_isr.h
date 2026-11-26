#ifndef RENDER_MAILBOX_ISR_H
#define RENDER_MAILBOX_ISR_H
/* ASC mailbox recv-not-empty line (investigation/analysis/KMD-IRQ-COMPLETION.md,
 * "Default-on plan").  The ASC mailbox variant has no interrupt enable or
 * acknowledge register: the level line is dismissed only by popping the
 * outbox FIFO until its EMPTY bit is set.  This is the pure decision of what
 * one ISR step does with the FIFO; the handler repeats it until NOT_OURS.
 * Host-compiled by tests/test_render_irq_quiesce.py: no kernel types. */

typedef enum _ADMISSION_MAILBOX_ISR_ACTION {
  /* the line is not listed, nothing is mapped, or the FIFO is empty:
   * nothing to pop, the adapter is not interrupting on this line */
  AdmissionMailboxIsrNotOurs = 0,
  /* armed, ring has room: pop the message into the ring */
  AdmissionMailboxIsrMove,
  /* armed, ring full: pop and drop the message (RingDrops) and set the
   * sticky overflow, which the worker treats as a transport fault */
  AdmissionMailboxIsrDiscardFault,
  /* not armed (no consumer): pop and drop the message (Discarded) */
  AdmissionMailboxIsrDiscard
} ADMISSION_MAILBOX_ISR_ACTION;

/* One ISR pass pops at most this many messages, then returns TRUE. */
#define ADMISSION_MAILBOX_ISR_POP_CAP 256u

static __inline ADMISSION_MAILBOX_ISR_ACTION AdmissionMailboxIsrAction(
    int LineListed, int BaseMapped, int Armed, int FifoEmpty,
    unsigned int RingDepth, unsigned int RingSlots) {
  if (!LineListed || !BaseMapped || FifoEmpty)
    return AdmissionMailboxIsrNotOurs;
  if (!Armed)
    return AdmissionMailboxIsrDiscard;
  return RingDepth < RingSlots ? AdmissionMailboxIsrMove
                               : AdmissionMailboxIsrDiscardFault;
}


/* L1b (GMCPU 2026-11-26: every standing Mu lacked line 887 and the default-on
 * Wom1IrqCompletion stayed silently inert, the worker spinning half a P core):
 * the KMD writes REG_DWORD Wom1IrqCompletionState at start so an inert
 * feature reports itself.  Low byte: 1 armed (line listed, switch on), 2 inert
 * (no line listed), 3 disabled (Wom1IrqCompletion = 0 with the line listed),
 * 4 disabled and no line.  Bit 8: line listed; bit 9: switch on. */
#define ADMISSION_IRQ_COMPLETION_ARMED 1u
#define ADMISSION_IRQ_COMPLETION_INERT 2u
#define ADMISSION_IRQ_COMPLETION_DISABLED 3u
#define ADMISSION_IRQ_COMPLETION_DISABLED_INERT 4u
static __inline unsigned int AdmissionIrqCompletionState(int LineListed, int SwitchOn) {
  const unsigned int state =
      LineListed ? (SwitchOn ? ADMISSION_IRQ_COMPLETION_ARMED : ADMISSION_IRQ_COMPLETION_DISABLED)
                 : (SwitchOn ? ADMISSION_IRQ_COMPLETION_INERT : ADMISSION_IRQ_COMPLETION_DISABLED_INERT);
  return state | (LineListed ? 0x100u : 0u) | (SwitchOn ? 0x200u : 0u);
}

#endif
