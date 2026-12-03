#ifndef CABINET_PCB_TRACE_H
#define CABINET_PCB_TRACE_H

#include "pcb.h"

/* One byte per board object. The via mask is NULL on via-free boards.
 * Only the continuous copper reachable from the
 * selected pad is marked. uncertain counts omitted same-net objects whose
 * geometry or plating could not be resolved (plus partially reached pours).
 * A pour graphic is marked only when every filled island was reached. */
typedef struct {
    uint8_t *pads, *vias, *graphics;
    size_t uncertain;
} pcb_trace_t;

/* Returns NULL on allocation failure or invalid pad. An unassigned pad just
 * marks itself. The result belongs to the caller, independently of the board. */
pcb_trace_t *pcb_trace_build(const pcb_board_t *board, size_t pad_index);
void pcb_trace_free(pcb_trace_t *trace);

#endif
