/* dx-visible: from evidence to a verdict. Pure C, host-tested. */
#ifndef DXV_VERDICT_H
#define DXV_VERDICT_H
#include "dxv_cases.h"
#include "dxv_pattern.h"

#define DXV_SAMPLES 6
#define DXV_MIN_VALID 3   /* good pictures a method must have seen */

typedef enum { DXV_PASS, DXV_INVISIBLE, DXV_REFUSED, DXV_CRASH, DXV_NOT_PROVABLE, DXV_NOT_RUN, DXV_WRONG, DXV_VERDICTS } dxv_verdict_code;

/* How Windows says it showed the frames (bit mask, one per phase). */
#define DXV_MODE_COMPOSED 1u
#define DXV_MODE_OVERLAY 2u  /* own plane or independent flip: a capture may differ from the panel */
#define DXV_MODE_UNKNOWN 4u

typedef enum { DXV_CHILD_OK, DXV_CHILD_REFUSED, DXV_CHILD_CRASHED, DXV_CHILD_HUNG } dxv_child_state;

typedef struct {
    int used;             /* the method was switched on */
    int alive;            /* it saw the runner's own, just painted token in this case */
    dxv_decoded sample[DXV_SAMPLES];
} dxv_method;

typedef struct {
    const dxv_case *c;
    dxv_child_state child;
    int software_adapter;
    int compared;         /* DXV_RENDER: 1 as the reference, 2 not, 0 no comparison */
    int other_mode;       /* full screen, but the display mode was not the one asked for */
    int covered;          /* a foreign window was in front of the test window */
    uint32_t presents;    /* successful presents when the last picture was taken */
    uint32_t mode_before, mode_during;
    dxv_method gdi, dup;
} dxv_evidence;

typedef struct { dxv_verdict_code code; const char *reason; } dxv_verdict;

dxv_verdict dxv_judge(const dxv_evidence *e);
const char *dxv_verdict_name(dxv_verdict_code code);
/* 0 all PASS; 1 a failure or a case that did not run; 3 no failure, but something is not provable */
int dxv_exit_code(const unsigned counts[DXV_VERDICTS]);
#endif
