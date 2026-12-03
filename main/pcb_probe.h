#ifndef CABINET_PCB_PROBE_H
#define CABINET_PCB_PROBE_H
#include <stdbool.h>
#include "pcb.h"
#include "pcb_zip.h"

typedef struct { pcb_point_t center; double diameter; } pcb_drill_t;

/* The optional pin table identifies component and mounting holes explicitly. */
bool pcb_probe_holes(pcb_zip_t *zip, pcb_drill_t **holes, size_t *count);

/* Annotate Gerber pad flashes from EasyEDA's optional flying-probe table. */
bool pcb_probe_load(pcb_board_t *board, const char *zip_path, char *error, size_t size);
#endif
