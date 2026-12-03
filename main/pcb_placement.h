#ifndef CABINET_PCB_PLACEMENT_H
#define CABINET_PCB_PLACEMENT_H

#include <stdbool.h>
#include "pcb.h"

/* Add component placements and reference labels from an EasyEDA pick-and-place
 * workbook. Existing Gerber pad associations are preserved by designator. */
bool pcb_placement_load(pcb_board_t *board, const char *xlsx_path, char *error, size_t error_size);

#endif
