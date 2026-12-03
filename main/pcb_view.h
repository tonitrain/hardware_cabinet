#ifndef CABINET_PCB_VIEW_H
#define CABINET_PCB_VIEW_H

#include "pcb.h"
#include <stdbool.h>

/* Geometry is prepared once on board load; the board must outlive the scene. */
typedef struct pcb_scene pcb_scene_t;
pcb_scene_t *pcb_scene_create(const pcb_board_t *board);
void pcb_scene_free(pcb_scene_t *scene);

typedef struct {
    int width, height;             /* drawable pixels */
    pcb_point_t center;            /* board units */
    double scale;                 /* pixels per board unit */
    int layer;                    /* visible copper layer */
    bool bottom;                  /* mirror X; display bottom silkscreen */
} pcb_view_t;

void pcb_view_fit(pcb_view_t *view, const pcb_scene_t *scene, int width, int height);
/* Center and fit the footprint owning this pad. A free pad uses its own outline. */
void pcb_view_focus(pcb_view_t *view, const pcb_scene_t *scene, size_t pad);
void pcb_view_pan(pcb_view_t *view, double dx_pixels, double dy_pixels);
void pcb_view_zoom(pcb_view_t *view, double factor);

typedef struct {
    void *ctx;
    void (*line)(void *ctx, int x1, int y1, int x2, int y2, int width, uint32_t rgb);
    void (*text)(void *ctx, int x, int y, const char *value, uint32_t rgb);
} pcb_painter_t;

#define PCB_COLOR_BOARD  0x111e25u
#define PCB_COLOR_NET    0x30e3efu
#define PCB_COLOR_TARGET 0xffda48u

/* current is a board pad index or PCB_NONE. With show_net, NULL masks mean
 * whole-net mode. Local tracing uses board-indexed masks. The renderer ignores
 * the via mask because vias are hidden on every layer. */
void pcb_view_draw(const pcb_scene_t *scene, const pcb_view_t *view,
                   size_t current, bool show_net,
                   const uint8_t *pads, const uint8_t *vias, const uint8_t *graphics,
                   const pcb_painter_t *painter);
#endif
