#ifndef CABINET_PCB_PRIVATE_H
#define CABINET_PCB_PRIVATE_H
#include "pcb.h"
pcb_board_t *pcb_alloc_board(void);
char *pcb_alloc_string(pcb_board_t *board, size_t length); /* includes terminator */
#endif
