#ifndef CABINET_PCB_GERBER_H
#define CABINET_PCB_GERBER_H
#include "pcb.h"
#include <stdbool.h>

pcb_board_t *pcb_gerber_read(const char *path, char *error, size_t size);
/* Run after placement and pin association, before caching the board. */
bool pcb_gerber_match_outlines(pcb_board_t *board);
#endif
