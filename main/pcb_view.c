#include "pcb_view.h"

#include <ctype.h>
#include <float.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define PI 3.14159265358979323846
#define COLOR_EDGE 0xc5cdd0u
#define COLOR_SILK 0xa5b8b6u
#define COLOR_TRACK 0x49736eu
#define COLOR_PAD 0xd3aa79u
#define COLOR_REGION 0x365953u
#define COLOR_PAD_HOLE 0x91a7a0u

typedef struct { pcb_point_t a, b; } edge_t;
typedef struct { double left, top, right, bottom; } box_t;
typedef struct {
    size_t first, count;
    box_t box;
} path_t;

struct pcb_scene {
    const pcb_board_t *board;
    edge_t *edges;
    size_t count, capacity;
    path_t *pads, *graphics;
    box_t *footprints;
    box_t bounds;
    bool failed;
};

static box_t empty_box(void)
{
    return (box_t){ DBL_MAX, DBL_MAX, -DBL_MAX, -DBL_MAX };
}

static void include(box_t *box, pcb_point_t p)
{
    box->left = fmin(box->left, p.x);
    box->right = fmax(box->right, p.x);
    box->top = fmin(box->top, p.y);
    box->bottom = fmax(box->bottom, p.y);
}

static void merge(box_t *a, box_t b)
{
    if (b.left <= b.right) {
        include(a, (pcb_point_t){ b.left, b.top });
        include(a, (pcb_point_t){ b.right, b.bottom });
    }
}

static void add_edge(pcb_scene_t *s, pcb_point_t a, pcb_point_t b)
{
    if (!isfinite(a.x) || !isfinite(a.y) || !isfinite(b.x) || !isfinite(b.y)) return;
    if (s->failed) return;
    if (s->count == s->capacity) {
        size_t cap = s->capacity ? s->capacity * 2 : 256;
        edge_t *edges = cap > s->capacity && cap <= SIZE_MAX / sizeof(*edges)
                        ? realloc(s->edges, cap * sizeof(*edges)) : NULL;
        if (!edges) {
            s->failed = true;
            return;
        }
        s->edges = edges;
        s->capacity = cap;
    }
    s->edges[s->count++] = (edge_t){ a, b };
}

static void polyline(pcb_scene_t *s, const pcb_point_t *points, size_t count, bool close)
{
    for (size_t i = 1; i < count; ++i) add_edge(s, points[i - 1], points[i]);
    if (close && count > 1) add_edge(s, points[count - 1], points[0]);
}

static pcb_point_t rotate(pcb_point_t origin, double x, double y, double c, double t)
{
    return (pcb_point_t){ origin.x + x*c - y*t, origin.y + x*t + y*c };
}

static void ellipse(pcb_scene_t *s, pcb_point_t origin, double rx, double ry,
                    double angle, bool oblong)
{
    /* An oval pad is a capsule with two straight sides and semicircular caps. */
    double dx = oblong ? fmax(0., rx - ry) : 0.;
    double dy = oblong ? fmax(0., ry - rx) : 0.;
    double c = cos(angle), t = sin(angle);
    rx -= dx;
    ry -= dy;
    pcb_point_t first = {0}, prev = {0};
    for (int i = 0; i < 48; ++i) {
        double a = (i + 0.5) * 2 * PI / 48;
        pcb_point_t p = rotate(origin, rx*cos(a) + copysign(dx, cos(a)),
                                ry*sin(a) + copysign(dy, sin(a)), c, t);
        if (i) add_edge(s, prev, p);
        else first = p;
        prev = p;
    }
    add_edge(s, prev, first);
}

/* Endpoint-to-center conversion from the SVG elliptical arc implementation notes. */
static void svg_arc(pcb_scene_t *s, pcb_point_t a, pcb_point_t b, double rx, double ry,
                    double angle, bool large, bool sweep)
{
    rx = fabs(rx); ry = fabs(ry);
    if (rx == 0 || ry == 0 || (a.x == b.x && a.y == b.y)) {
        add_edge(s, a, b);
        return;
    }
    double c = cos(angle * PI / 180), t = sin(angle * PI / 180);
    double dx = (a.x - b.x) / 2, dy = (a.y - b.y) / 2;
    double x = (c*dx + t*dy) / rx, y = (c*dy - t*dx) / ry;
    double r = hypot(x, y);
    if (!isfinite(r) || r == 0) return;
    if (r > 1) { rx *= r; ry *= r; x /= r; y /= r; r = 1; }
    double k = (large == sweep ? -1. : 1.) * sqrt(fmax(0., 1.-r*r)) / r;
    double cx = k*y, cy = -k*x;
    pcb_point_t center = rotate((pcb_point_t){ (a.x+b.x)/2, (a.y+b.y)/2 }, cx*rx, cy*ry, c,t);
    double start = atan2(y-cy, x-cx), end = atan2(-y-cy, -x-cx);
    double span = end-start;
    if (sweep && span < 0) span += 2*PI;
    if (!sweep && span > 0) span -= 2*PI;
    if (!isfinite(span)) return;
    int n = (int)ceil(fabs(span)*16);
    pcb_point_t last = a;
    for (int i = 1; i < n; ++i) {
        double p = start + span * i / n;
        pcb_point_t next = rotate(center, rx*cos(p), ry*sin(p), c,t);
        add_edge(s, last, next);
        last = next;
    }
    add_edge(s, last, b);
}

static const char *space(const char *p, const char *end)
{
    while (p < end && (isspace((unsigned char)*p) || *p == ',')) ++p;
    return p;
}

/* EasyEDA area records use SVG M/L/H/V/A/Z and older plain point
 * lists. Reject a contour as a whole if its command stream is incomplete. */
static bool area_path(pcb_scene_t *s, const char *p, const char *end)
{
    pcb_point_t at = {0}, start = {0};
    char command = 'M';
    bool open = false;
    while ((p = space(p,end)) < end) {
        if (isalpha((unsigned char)*p)) command = *p++;
        char verb = (char)toupper((unsigned char)command);
        if (verb == 'Z') {
            if (!open) return false;
            add_edge(s, at, start);
            at = start;
            open = false;
            command = 'M';
            continue;
        }
        int n;
        switch (verb) {
        case 'M': case 'L': n = 2; break;
        case 'H': case 'V': n = 1; break;
        case 'A': n = 7; break;
        default: return false;
        }
        double v[7];
        for (int i = 0; i < n; ++i) {
            p = space(p,end);
            char *next;
            if (p == end) return false;
            v[i] = strtod(p, &next);
            if (p == next || next > end || !isfinite(v[i])) return false;
            p = next;
        }
        if (islower((unsigned char)command)) {
            if (verb == 'H') v[0] += at.x;
            else if (verb == 'V') v[0] += at.y;
            else { v[n-2] += at.x; v[n-1] += at.y; }
        }
        if (verb == 'M') {
            if (open) add_edge(s, at, start);
            start = at = (pcb_point_t){ v[0],v[1] };
            open = true; command = command == 'M' ? 'L' : 'l';
        } else {
            if (!open) return false;
            pcb_point_t point = at;
            if (verb == 'H') point.x = v[0];
            else if (verb == 'V') point.y = v[0];
            else point = (pcb_point_t){ v[n-2], v[n-1] };
            if (verb == 'A') svg_arc(s, at, point, v[0], v[1], v[2], v[3]!=0, v[4]!=0);
            else add_edge(s, at, point);
            at = point;
        }
    }
    if (open) add_edge(s, at, start);
    return true;
}

static bool area(pcb_scene_t *s, const char *begin, const char *end)
{
    size_t first = s->count;
    if (!area_path(s, begin, end)) {
        s->count = first;
        return false;
    }
    return true;
}

static void region(pcb_scene_t *s, const pcb_graphic_t *g)
{
    size_t first = s->count;
    if (g->kind == PCB_COPPERAREA) {
        const char *p = g->data.region.fill_contours;
        while ((p = strchr(p, '"')) != NULL) {
            const char *end = strchr(++p, '"');
            if (!end || !area(s, p, end)) {
                s->count = first;
                break;
            }
            p = end + 1;
        }
    }
    if (s->count == first) {
        const char *p = g->data.region.outline;
        area(s, p, p + strlen(p));
    }
}

static void pad_edges(pcb_scene_t *s, const pcb_pad_t *p)
{
    double rx = fabs(p->width)/2, ry = fabs(p->height)/2;
    double angle = -p->rotation * PI/180;
    if (p->outline.count >= 3) {
        polyline(s, p->outline.items, p->outline.count, true);
    } else if (strcmp(p->shape, "RECT") == 0) {
        pcb_point_t points[4];
        for (int i = 0; i < 4; ++i)
            points[i] = rotate(p->center, i==0 || i==3 ? -rx : rx, i<2 ? -ry : ry,
                               cos(angle), sin(angle));
        polyline(s, points, 4, true);
    } else {
        ellipse(s, p->center, rx, ry, angle, strcmp(p->shape, "OVAL") == 0);
    }
}

static void graphic_edges(pcb_scene_t *s, const pcb_graphic_t *g)
{
    switch (g->kind) {
    case PCB_TRACK:
        polyline(s, g->data.track.points.items, g->data.track.points.count, false);
        break;
    case PCB_ARC:
        svg_arc(s, g->data.arc.start, g->data.arc.end, g->data.arc.radii.x,
                g->data.arc.radii.y, g->data.arc.axis_rotation,
                g->data.arc.large_arc != 0, g->data.arc.sweep != 0);
        break;
    case PCB_RECT: {
        pcb_point_t a = g->data.rect.origin;
        double x = a.x + g->data.rect.width, y = a.y + g->data.rect.height;
        const pcb_point_t points[] = { a, {x, a.y}, {x, y}, {a.x, y} };
        polyline(s, points, 4, true);
        break;
    }
    case PCB_CIRCLE:
        ellipse(s, g->data.circle.center, g->data.circle.radius, g->data.circle.radius, 0, false);
        break;
    case PCB_HOLE:
        ellipse(s, g->data.hole.center, g->data.hole.radius, g->data.hole.radius, 0, false);
        break;
    case PCB_SOLIDREGION: case PCB_COPPERAREA:
        region(s, g);
        break;
    case PCB_TEXT:
        break;
    }
}

static path_t finish(const pcb_scene_t *s, size_t first)
{
    path_t path = { .first = first, .count = s->count-first, .box = empty_box() };
    for (size_t i = first; i < s->count; ++i) {
        include(&path.box, s->edges[i].a);
        include(&path.box, s->edges[i].b);
    }
    return path;
}

static double graphic_stroke(const pcb_graphic_t *g)
{
    switch (g->kind) {
    case PCB_TRACK: return g->data.track.width;
    case PCB_ARC: return g->data.arc.width;
    case PCB_CIRCLE: return g->data.circle.width;
    case PCB_RECT: return g->data.rect.stroke;
    default: return 0;
    }
}

pcb_scene_t *pcb_scene_create(const pcb_board_t *board)
{
    if (!board) return NULL;
    pcb_scene_t *s = calloc(1, sizeof(*s));
    if (!s) return NULL;
    s->board = board;
    s->pads = calloc(board->pad_count, sizeof(*s->pads));
    s->graphics = calloc(board->graphic_count, sizeof(*s->graphics));
    s->footprints = calloc(board->component_count, sizeof(*s->footprints));
    if ((!s->pads && board->pad_count) || (!s->graphics && board->graphic_count) ||
        (!s->footprints && board->component_count)) goto failed;
    for (size_t i = 0; i < board->component_count; ++i) s->footprints[i] = empty_box();
    box_t all = empty_box(), outline = empty_box();
    for (size_t i = 0; i < board->graphic_count; ++i) {
        const pcb_graphic_t *g = &board->graphics[i];
        size_t first = s->count;
        graphic_edges(s, g);
        if (s->failed) goto failed;
        s->graphics[i] = finish(s, first);
        if (g->kind == PCB_TEXT) include(&s->graphics[i].box, g->data.text.origin);
        if (g->component < board->component_count && g->kind != PCB_TEXT && s->graphics[i].count) {
            box_t body = s->graphics[i].box;
            double half = graphic_stroke(g) / 2;
            body.left -= half;
            body.top -= half;
            body.right += half;
            body.bottom += half;
            merge(&s->footprints[g->component], body);
        }
        merge(&all, s->graphics[i].box);
        if (g->layer == PCB_OUTLINE) merge(&outline, s->graphics[i].box);
    }
    for (size_t i = 0; i < board->pad_count; ++i) {
        size_t first = s->count;
        pad_edges(s, &board->pads[i]);
        if (s->failed) goto failed;
        s->pads[i] = finish(s, first);
        merge(&all, s->pads[i].box);
        if (board->pads[i].component < board->component_count)
            merge(&s->footprints[board->pads[i].component], s->pads[i].box);
    }
    s->bounds = outline.right > outline.left && outline.bottom > outline.top ? outline : all;
    if (s->bounds.left > s->bounds.right) s->bounds = (box_t){ -1,-1,1,1 };
    return s;
failed:
    pcb_scene_free(s);
    return NULL;
}

void pcb_scene_free(pcb_scene_t *s)
{
    if (!s) return;
    free(s->footprints); free(s->pads); free(s->graphics); free(s->edges); free(s);
}

void pcb_view_fit(pcb_view_t *v, const pcb_scene_t *s, int width, int height)
{
    box_t b = s->bounds;
    *v = (pcb_view_t){ .width=width, .height=height, .layer=PCB_TOP,
                       .center={ b.left/2+b.right/2, b.top/2+b.bottom/2 } };
    v->scale = fmax(1e-9, 0.9*fmin(width/fmax(1.,b.right-b.left), height/fmax(1.,b.bottom-b.top)));
}

static box_t target_bounds(const pcb_scene_t *s, size_t pad)
{
    const pcb_pad_t *p = &s->board->pads[pad];
    return p->component < s->board->component_count ? s->footprints[p->component] : s->pads[pad].box;
}

void pcb_view_focus(pcb_view_t *v, const pcb_scene_t *s, size_t pad)
{
    if (pad >= s->board->pad_count) return;
    const pcb_pad_t *p = &s->board->pads[pad];
    int side = p->component < s->board->component_count ? s->board->components[p->component].layer : p->layer;
    if (side == PCB_TOP || side == PCB_BOTTOM) v->bottom = side == PCB_BOTTOM;
    v->layer = p->layer == PCB_MULTILAYER ? (v->bottom ? PCB_BOTTOM : PCB_TOP) : p->layer;
    box_t box = target_bounds(s, pad);
    v->center = (pcb_point_t){(box.left + box.right) / 2, (box.top + box.bottom) / 2};
    /* Keep some adjacent board area visible and limit magnification for tiny footprints. */
    v->scale = fmin(v->width / fmax(24., (box.right - box.left) * 1.6),
                    v->height / fmax(24., (box.bottom - box.top) * 1.6));
}

void pcb_view_pan(pcb_view_t *v, double dx, double dy)
{
    if (v->scale > 0 && isfinite(dx) && isfinite(dy)) {
        v->center.x += (v->bottom ? dx : -dx)/v->scale;
        v->center.y -= dy/v->scale;
    }
}

void pcb_view_zoom(pcb_view_t *v, double factor)
{
    if (factor > 0 && isfinite(factor))
        v->scale = fmax(1e-9,fmin(1024., v->scale*factor));
}

typedef struct {
    const pcb_scene_t *scene;
    const pcb_view_t *v;
    const pcb_painter_t *paint;
    box_t window;
} drawing_t;

typedef struct { float x, y; } screen_point_t;

static screen_point_t pixel(const pcb_view_t *v, pcb_point_t p)
{
    /* Subtract in source precision before using P4's single-precision FPU. */
    float scale = (float)v->scale;
    float x = (float)(p.x - v->center.x) * scale;
    float y = (float)(p.y - v->center.y) * scale;
    return (screen_point_t){ (v->width - 1) * 0.5f + (v->bottom ? -x : x),
                             (v->height - 1) * 0.5f + y };
}

static bool visible(const drawing_t *d, box_t b, double extra)
{
    return b.right + extra >= d->window.left && b.left - extra <= d->window.right &&
           b.bottom + extra >= d->window.top && b.top - extra <= d->window.bottom;
}

static bool clip_axis(float a, float b, float max, float *lo, float *hi)
{
    if (a == b) return a >= 0 && a <= max;
    float t1 = -a / (b - a), t2 = (max - a) / (b - a);
    *lo = fmaxf(*lo, fminf(t1, t2));
    *hi = fminf(*hi, fmaxf(t1, t2));
    return *hi >= *lo;
}

static void screen_line(const drawing_t *d, screen_point_t a, screen_point_t b, int width, uint32_t rgb)
{
    if (!isfinite(a.x) || !isfinite(a.y) || !isfinite(b.x) || !isfinite(b.y)) return;
    float right = (float)(d->v->width - 1), bottom = (float)(d->v->height - 1);
    if (a.x < 0 || a.x > right || b.x < 0 || b.x > right ||
        a.y < 0 || a.y > bottom || b.y < 0 || b.y > bottom) {
        float lo = 0, hi = 1;
        if (!clip_axis(a.x, b.x, right, &lo, &hi) ||
            !clip_axis(a.y, b.y, bottom, &lo, &hi)) return;
        float dx = b.x - a.x, dy = b.y - a.y;
        b = (screen_point_t){fmaxf(0, fminf(right, a.x + hi * dx)),
                             fmaxf(0, fminf(bottom, a.y + hi * dy))};
        a = (screen_point_t){fmaxf(0, fminf(right, a.x + lo * dx)),
                             fmaxf(0, fminf(bottom, a.y + lo * dy))};
    }
    d->paint->line(d->paint->ctx, (int)lroundf(a.x), (int)lroundf(a.y),
                   (int)lroundf(b.x), (int)lroundf(b.y), width, rgb);
}

static void path_lines(const drawing_t *d, path_t path, double thickness, uint32_t color)
{
    if (!visible(d, path.box, thickness/2)) return;
    int width = (int)lround(fmax(1., fmin(64., thickness * d->v->scale)));
    const edge_t *edges = d->scene->edges;
    for (size_t i = path.first; i < path.first+path.count; ++i)
        screen_line(d, pixel(d->v,edges[i].a),pixel(d->v,edges[i].b),width,color);
}

static void label(const drawing_t *d, pcb_point_t at, const char *value)
{
    if (!d->paint->text || !value || !*value) return;
    screen_point_t p = pixel(d->v, at);
    if (p.x < 0 || p.y < 0 || p.x > d->v->width-1 || p.y > d->v->height-1) return;
    d->paint->text(d->paint->ctx,(int)lroundf(p.x),(int)lroundf(p.y),value,COLOR_SILK);
}

static bool graphic_layer(const pcb_view_t *v, int layer)
{
    return layer == v->layer || layer == PCB_OUTLINE || layer == PCB_MULTILAYER ||
           layer == (v->bottom ? 4 : 3);
}

static bool highlighted(size_t target_net, size_t net, const uint8_t *mask, size_t i)
{
    return target_net != PCB_NONE && net == target_net && (!mask || mask[i]);
}

static void draw_graphics(const drawing_t *d, size_t net, const uint8_t *mask, bool regions)
{
    const pcb_board_t *b = d->scene->board;
    for (size_t i = 0; i < b->graphic_count; ++i) {
        const pcb_graphic_t *g = &b->graphics[i];
        if (!graphic_layer(d->v, g->layer)) continue;
        bool is_region = g->kind == PCB_COPPERAREA || g->kind == PCB_SOLIDREGION;
        if (is_region != regions) continue;
        uint32_t color = COLOR_TRACK;
        if (g->layer == PCB_OUTLINE || g->kind == PCB_HOLE) color = COLOR_EDGE;
        else if (g->layer == 3 || g->layer == 4) color = COLOR_SILK;
        else if (is_region) color = COLOR_REGION;
        if (highlighted(net, g->net, mask, i)) color = PCB_COLOR_NET;
        if (g->kind == PCB_TEXT) {
            if (strcmp(g->data.text.type, "P") == 0 || strcmp(g->data.text.display, "none") != 0)
                label(d, g->data.text.origin, g->data.text.value);
            continue;
        }
        path_lines(d, d->scene->graphics[i], graphic_stroke(g), color);
    }
}

static void ring(const drawing_t *d, screen_point_t center, float radius, int width, uint32_t color)
{
    if (radius < 0.8f) {
        screen_line(d,center,center,width,color);
        return;
    }
    screen_point_t last = { center.x + radius, center.y };
    for (int i = 1; i <= 32; ++i) {
        float a = i * (2.f * (float)PI / 32.f);
        screen_point_t next = { center.x + radius * cosf(a), center.y + radius * sinf(a) };
        screen_line(d,last,next,width,color);
        last = next;
    }
}

void pcb_view_draw(const pcb_scene_t *s, const pcb_view_t *v, size_t current, bool show_net,
                   const uint8_t *pads, const uint8_t *vias, const uint8_t *graphics,
                   const pcb_painter_t *painter)
{
    (void)vias; /* Vias carry connectivity across layers and have no visible geometry. */
    if (!s || !v || !painter || !painter->line || v->width <= 0 || v->height <= 0 ||
        !isfinite(v->scale) || v->scale <= 0) return;
    drawing_t d = { .scene=s, .v=v, .paint=painter,
        .window={ v->center.x-v->width/(2*v->scale), v->center.y-v->height/(2*v->scale),
                  v->center.x+v->width/(2*v->scale), v->center.y+v->height/(2*v->scale) } };
    const pcb_board_t *b = s->board;
    bool selected = current < b->pad_count;
    size_t net = selected && show_net ? b->pads[current].net : PCB_NONE;
    draw_graphics(&d,net,graphics,true);
    draw_graphics(&d,net,graphics,false);
    for (size_t i = 0; i < b->pad_count; ++i) {
        const pcb_pad_t *p = &b->pads[i];
        if ((p->layer != v->layer && p->layer != PCB_MULTILAYER) || !visible(&d,s->pads[i].box,0)) continue;
        uint32_t color = highlighted(net,p->net,pads,i) ? PCB_COLOR_NET : COLOR_PAD;
        path_lines(&d,s->pads[i],1.5/v->scale,color);
        if (p->slot.count >= 2) {
            int width = (int)lround(fmax(1., fmin(64., 2 * p->hole_radius * v->scale)));
            screen_line(&d,pixel(v,p->slot.items[0]),pixel(v,p->slot.items[1]),width,COLOR_PAD_HOLE);
        } else if (p->hole_radius*v->scale > 1) {
            ring(&d, pixel(v, p->center), (float)p->hole_radius * (float)v->scale, 1, COLOR_PAD_HOLE);
        }
    }
    if (selected) {
        box_t box = target_bounds(s, current);
        screen_point_t a = pixel(v, (pcb_point_t){box.left, box.top});
        screen_point_t btm = pixel(v, (pcb_point_t){box.right, box.bottom});
        const float gap = 4.f; /* Screen pixels of clearance from copper and silkscreen. */
        float left = fminf(a.x, btm.x) - gap, right = fmaxf(a.x, btm.x) + gap;
        float top = a.y - gap, bottom = btm.y + gap;
        screen_point_t corners[] = {{left, top}, {right, top}, {right, bottom}, {left, bottom}};
        for (size_t i = 0; i < 4; ++i)
            screen_line(&d, corners[i], corners[(i + 1) % 4], 2, PCB_COLOR_TARGET);
    }
}
