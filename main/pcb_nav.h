#ifndef CABINET_PCB_NAV_H
#define CABINET_PCB_NAV_H

#include "pcb.h"
#include <stdbool.h>

typedef struct pcb_nav pcb_nav_t;
typedef enum { PCB_NAV_START, PCB_NAV_DONE, PCB_NAV_SKIP, PCB_NAV_UNDO } pcb_nav_action_t;

/* base is a per-board-version path without an extension. Two alternating files
 * (.P0, .P1) hold complete checksummed snapshots. Pass NULL for a RAM session.
 * A successful open can return a warning in error if a snapshot was damaged.
 * Keep the board alive for the navigation session. Use one writer per base
 * and serialize access (e.g. the UI task). */
pcb_nav_t *pcb_nav_open(const pcb_board_t *board, uint64_t fingerprint, const char *base,
                        char *error, size_t error_size);
void pcb_nav_free(pcb_nav_t *nav);

/* The current index and the argument of is_done refer to board->pads, in the
 * original parser order. PCB_NONE means overview, empty board, or finished. */
size_t pcb_nav_current(const pcb_nav_t *nav);
size_t pcb_nav_total(const pcb_nav_t *nav);
/* Translate a position in soldering order to a board pad index. */
size_t pcb_nav_pad_at(const pcb_nav_t *nav, size_t position);
size_t pcb_nav_completed(const pcb_nav_t *nav);
bool pcb_nav_is_done(const pcb_nav_t *nav, size_t pad);
bool pcb_nav_started(const pcb_nav_t *nav);
bool pcb_nav_can_undo(const pcb_nav_t *nav);

/* Each successful change is saved before returning. Failure preserves the
 * preceding in-memory state and leaves its last valid disk snapshot intact. */
bool pcb_nav_apply(pcb_nav_t *nav, pcb_nav_action_t action, char *error, size_t error_size);

/* PCB_NONE clears the entire board and returns to overview. A component index
 * clears only that component's pads and selects its first pin. A successful
 * reset starts a new Undo history. Failed saves preserve the previous state. */
bool pcb_nav_reset(pcb_nav_t *nav, size_t component, char *error, size_t error_size);

#endif
