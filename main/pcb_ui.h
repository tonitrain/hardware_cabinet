#ifndef CABINET_PCB_UI_H
#define CABINET_PCB_UI_H
#include "lvgl.h"
#include <stdbool.h>

/* root is a directory of PCB files. default_file is relative to root.
 * state_dir is a writable directory. back may be NULL. All calls use LVGL's
 * task/lock, including loading and switching boards. */
bool pcb_ui_create(lv_obj_t *screen, const char *root, const char *default_file,
                   const char *state_dir, void (*back)(void));
void pcb_ui_open_default(void);
void pcb_ui_files(void);
#endif
