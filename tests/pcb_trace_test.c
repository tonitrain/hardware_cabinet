#include "pcb_trace.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static pcb_pad_t pad(double x, double y, int layer)
{
    return (pcb_pad_t){.shape = "RECT", .center = {x, y}, .width = 1, .height = 1, .layer = layer};
}

static pcb_graphic_t track(pcb_point_t *points, int layer)
{
    pcb_graphic_t g = {.kind = PCB_TRACK, .layer = layer};
    g.data.track.width = 0.4;
    g.data.track.points = (pcb_points_t){points, 2};
    return g;
}

static void junctions_and_layers(void)
{
    pcb_pad_t p[] = {pad(0, 0, 1), pad(10, 10, 2), pad(11, 10, 1), pad(5, 5, 1), pad(50, 0, 1)};
    p[3].net = 1;
    pcb_point_t paths[][2] = {
        {{0, 0}, {10, 0}}, {{5, -4}, {5, 4}}, {{10, 0}, {10, 10}}, {{5, -4}, {10, 4}}, {{50, 0}, {50, 2}}};
    pcb_graphic_t g[] = {track(paths[0], 1), track(paths[1], 1), track(paths[2], 2), track(paths[3], 21),
                         track(paths[4], 1)};
    pcb_via_t via = {.center = {10, 0}, .diameter = 2, .hole_radius = .4};
    pcb_board_t b = {
        .pads = p, .pad_count = 5, .vias = &via, .via_count = 1, .graphics = g, .graphic_count = 5};
    pcb_trace_t *t = pcb_trace_build(&b, 0);
    assert(t && !t->uncertain);
    assert(t->pads[0] && t->pads[1] && !t->pads[2] && !t->pads[3] && !t->pads[4]);
    assert(t->graphics[0] && t->graphics[1] && t->graphics[2] && !t->graphics[3] && !t->graphics[4]);
    assert(t->vias[0]);
    pcb_trace_free(t);
    b.via_count = 0;
    p[2] = pad(10, 0, PCB_MULTILAYER);
    p[2].width = p[2].height = 3;
    p[2].plated = 'Y';
    p[2].hole_radius = .4;
    t = pcb_trace_build(&b, 0);
    assert(t && t->pads[1] && t->pads[2]);
    pcb_trace_free(t);
    p[2].plated = 'N';
    t = pcb_trace_build(&b, 0);
    assert(t && !t->pads[1] && !t->graphics[2] && t->uncertain);
    pcb_trace_free(t);
    p[0].net = PCB_NONE;
    t = pcb_trace_build(&b, 0);
    assert(t && t->pads[0] && !t->graphics[0]);
    pcb_trace_free(t);
}

static void islands_and_voids(void)
{
    pcb_pad_t p[] = {pad(1, 1, 1), pad(5, 5, 1), pad(31, 31, 1), pad(9, 9, 1), pad(1, 1, 2)};
    pcb_graphic_t g[2] = {{.kind = PCB_COPPERAREA, .layer = 1}, {.kind = PCB_COPPERAREA, .layer = 1}};
    g[0].data.region.fill_contours = "[[\"M0 0 L10 0 10 10 0 10 Z M4 4 L6 4 6 6 4 6 Z\","
                                     "\"M30 30 L40 30 40 40 30 40Z\"]]";
    g[1].data.region.fill_contours = "[]";
    g[1].data.region.outline = "M0 0 L100 0 100 100 0 100Z";
    pcb_board_t b = {.pads = p, .pad_count = 5, .graphics = g, .graphic_count = 2};
    pcb_trace_t *t = pcb_trace_build(&b, 0);
    assert(t && t->pads[3] && !t->pads[1] && !t->pads[2] && !t->pads[4]);
    assert(!t->graphics[0] && !t->graphics[1] && t->uncertain == 2);
    pcb_trace_free(t);
    g[0].data.region.fill_contours = "[[\"M0 0 L10 0 10 10 0 10Z\",\"M4 4 L6 4 6 6 4 6Z\"]]";
    t = pcb_trace_build(&b, 0);
    assert(t && t->graphics[0] && !t->pads[1] && t->pads[3] && t->uncertain == 1);
    pcb_trace_free(t);
}

static void arc_contact(void)
{
    pcb_pad_t p[] = {pad(0, 0, 1), pad(10, 10, 1), pad(5, 5, 1)};
    pcb_graphic_t a = {.kind = PCB_ARC, .layer = 1};
    a.data.arc.start = (pcb_point_t){0, 0};
    a.data.arc.end = (pcb_point_t){10, 10};
    a.data.arc.radii = (pcb_point_t){10, 10};
    a.data.arc.width = 0.6;
    a.data.arc.sweep = 1;
    pcb_board_t b = {.pads = p, .pad_count = 3, .graphics = &a, .graphic_count = 1};
    pcb_trace_t *t = pcb_trace_build(&b, 0);
    assert(t && t->graphics[0] && t->pads[1] && !t->pads[2]);
    pcb_trace_free(t);
}

static void fixture(void)
{
    char error[128];
    pcb_board_t *b = pcb_open("tests/fixtures/navigation.json", error, sizeof(error));
    assert(b);
    pcb_trace_t *t = pcb_trace_build(b, 1);
    assert(t && b->via_count == 0 && !t->vias);
    assert(t->pads[1] && !t->pads[0] && !t->pads[2]);
    for (size_t i = 0; i < b->graphic_count; ++i) {
        const char *id = b->graphics[i].id;
        if (!strcmp(id, "gge40")) assert(t->graphics[i]);
        if (!strcmp(id, "gge42") || !strcmp(id, "gge50") || !strcmp(id, "gge43")) assert(!t->graphics[i]);
    }
    pcb_trace_free(t);
    pcb_free(b);
}

int main(void)
{
    junctions_and_layers();
    islands_and_voids();
    arc_contact();
    fixture();
    puts("PCB trace tests passed.");
}
