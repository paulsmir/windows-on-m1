/* SPDX-License-Identifier: MIT */
/*
 * E4: monitors on display pipes of their own (docs/drivers/tb-extdisplay/
 * E4_DISPLAY.md).  A layer in front of the panel's display code: it takes the
 * callbacks it needs from the initialization table and calls the saved ones
 * for the panel.  Windows part; the rules are in display_ext_route.h and
 * display_ext_pipe.h.
 */
#ifndef DISPLAY_EXT_H
#define DISPLAY_EXT_H

#include "render_admission.h"
#include "dcp_table.h"

/* What the resource list of the adapter says about the pipes of the table. */
typedef struct DEX_RESOURCES {
  ULONG Hidden; /* rows removed from what the panel code sees */
  struct {
    ULONG Blocks; /* bit per DCP_BLOCK_KIND found with exactly its size */
    ULONG Lines;
    BOOLEAN Wrong; /* a row that does not match the table */
  } Pipe[DCP_TABLE_MAX_PIPES];
} DEX_RESOURCES;

/*
 * Copies the list without the rows of the pipes.  FALSE: nothing to remove, or
 * a list this code does not understand; then the original must be used.
 */
BOOLEAN DexFilterResources(_In_ const DCP_TABLE *Table,
                           _In_ const CM_RESOURCE_LIST *List,
                           _Out_writes_bytes_(Bytes) PCM_RESOURCE_LIST Copy,
                           _In_ ULONG Bytes, _Out_ DEX_RESOURCES *Found);
/* All blocks and lines are there, and nothing else claims to be the pipe's. */
BOOLEAN DexPipeComplete(_In_ const DCP_TABLE *Table,
                        _In_ const DEX_RESOURCES *Found, _In_ ULONG Index);

#endif
