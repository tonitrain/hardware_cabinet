#ifndef CABINET_PCB_H
#define CABINET_PCB_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

/* EasyEDA Standard board coordinates: X right, Y down, one unit = 10 mil.
 * Positions include placement and rotation, even for bottom-side footprints.
 * All strings, arrays and indices belong to the board until pcb_free(). */
#define PCB_UNIT_MM 0.254
#define PCB_NONE SIZE_MAX
#define PCB_TOP 1
#define PCB_BOTTOM 2
#define PCB_OUTLINE 10
#define PCB_MULTILAYER 11

typedef struct { double x, y; } pcb_point_t;
typedef struct { pcb_point_t *items; size_t count; } pcb_points_t;
typedef struct { int id; const char *name; } pcb_layer_t;

typedef struct {
    const char *id, *reference, *package;
    pcb_point_t origin;
    double rotation;
    int layer;
} pcb_component_t;

typedef struct {
    const char *id, *pin, *shape;
    size_t component, net;  /* PCB_NONE for a free pad or unassigned net */
    int layer;
    pcb_point_t center;
    double width, height, rotation, hole_radius, slot_length;
    pcb_points_t outline, slot;
    char plated;  /* 'Y', 'N', or 0 if unspecified */
} pcb_pad_t;

typedef struct {
    const char *id;
    size_t component, net;
    pcb_point_t center;
    double diameter, hole_radius;  /* Standard VIA is a through via */
} pcb_via_t;

typedef enum {
    PCB_TRACK, PCB_ARC, PCB_CIRCLE, PCB_RECT, PCB_HOLE, PCB_TEXT,
    PCB_SOLIDREGION, PCB_COPPERAREA
} pcb_graphic_kind_t;

typedef struct {
    pcb_graphic_kind_t kind;
    const char *id;
    size_t component, net;
    int layer;
    union {
        struct { double width; pcb_points_t points; } track;
        struct {
            double width;
            pcb_point_t start, end, radii;
            double axis_rotation;
            int large_arc, sweep;
            const char *path;
        } arc;
        struct { pcb_point_t center; double radius, width; } circle;
        struct { pcb_point_t origin; double width, height, stroke; const char *fill; } rect;
        struct { pcb_point_t center; double radius; } hole;
        struct {
            pcb_point_t origin;
            double height, stroke, rotation;
            const char *type, *value, *path, *mirror, *display;
        } text;
        /* Source path (or legacy point list). Fill contours, including voids,
         * stay in their source JSON array. An empty fill cannot prove contact. */
        struct { const char *outline, *type, *fill_contours; } region;
    } data;
} pcb_graphic_t;

typedef struct {
    pcb_layer_t *layers;
    size_t layer_count;
    pcb_component_t *components;
    size_t component_count;
    pcb_pad_t *pads;
    size_t pad_count;
    pcb_via_t *vias;
    size_t via_count;
    pcb_graphic_t *graphics;
    size_t graphic_count;
    const char **nets;
    size_t net_count;
    size_t skipped_shapes; /* Unrecognized record types, including LIB children */
} pcb_board_t;

/* Parse one standalone EasyEDA Standard PCB source from the current stream
 * position. Returns NULL with a diagnostic on failure. Caller owns the stream. */
pcb_board_t *pcb_read(FILE *file, char *error, size_t error_size);
pcb_board_t *pcb_open(const char *path, char *error, size_t error_size);
void pcb_free(pcb_board_t *board);

#endif
