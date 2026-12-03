#ifndef CABINET_PCB_STORE_H
#define CABINET_PCB_STORE_H
#include "pcb.h"
#include <stdbool.h>

typedef struct {
    pcb_board_t *board;
    uint64_t version;
    char *base;       /* FAT-compatible snapshot base for this source version */
    bool gerber;
    bool cache_hit;
    char warning[160];
} pcb_file_t;

/* state_dir is an existing directory. Derived data goes under PCBDATA/. */
bool pcb_file_load(pcb_file_t *result, const char *source, const char *state_dir,
                   char *error, size_t error_size);
void pcb_file_close(pcb_file_t *result);
#endif
