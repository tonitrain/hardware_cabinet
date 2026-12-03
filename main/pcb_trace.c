#include "pcb_trace.h"

#include <ctype.h>
#include <float.h>
#include <math.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#define TAU 6.28318530717958647693
#define TOL 1e-8

typedef pcb_point_t point;
typedef struct {
    double left, top, right, bottom;
} box_t;
typedef struct {
    point *p;
    size_t n, capacity;
    box_t bounds;
} ring_t;
typedef struct {
    int layer;
    uint8_t *mark;
    size_t graphic; /* PCB_NONE for pads/vias */
    bool reached, filled;
    ring_t *rings;
    size_t count, capacity;
    double radius; /* stroke radius for open chains */
    box_t bounds;
} node_t;

typedef struct {
    node_t *nodes;
    size_t count, capacity;
    bool failed;
} graph_t;

static box_t empty_box(void) { return (box_t){DBL_MAX, DBL_MAX, -DBL_MAX, -DBL_MAX}; }

static void extend(box_t *b, point p)
{
    b->left = fmin(b->left, p.x);
    b->right = fmax(b->right, p.x);
    b->top = fmin(b->top, p.y);
    b->bottom = fmax(b->bottom, p.y);
}

static bool overlaps(box_t a, box_t b, double margin)
{
    return a.left <= b.right + margin && b.left <= a.right + margin && a.top <= b.bottom + margin &&
           b.top <= a.bottom + margin;
}

static bool encloses(box_t a, box_t b)
{
    return a.left <= b.left && a.right >= b.right && a.top <= b.top && a.bottom >= b.bottom;
}

/* OOM aborts the trace, including geometry whose construction was in progress. */
static void *grow(graph_t *g, void *ptr, size_t *cap, size_t size)
{
    size_t n = *cap ? *cap * 2 : 4;
    void *result = n > *cap && n <= SIZE_MAX / size ? realloc(ptr, n * size) : NULL;
    if (!result) {
        g->failed = true;
        return ptr;
    }
    *cap = n;
    return result;
}

static void push_point(graph_t *g, ring_t *r, point p)
{
    if (r->n == r->capacity) r->p = grow(g, r->p, &r->capacity, sizeof(*r->p));
    if (g->failed) return;
    if (!r->n) r->bounds = empty_box();
    r->p[r->n++] = p;
    extend(&r->bounds, p);
}

static void put_ring(graph_t *g, node_t *n, ring_t *r)
{
    if (n->count == n->capacity) n->rings = grow(g, n->rings, &n->capacity, sizeof(*r));
    if (g->failed) return;
    n->rings[n->count++] = *r;
    *r = (ring_t){0};
}

static void drop_node(node_t *n)
{
    for (size_t i = 0; i < n->count; ++i) free(n->rings[i].p);
    free(n->rings);
    *n = (node_t){0};
}

static void add_node(graph_t *g, node_t *n)
{
    if (g->count == g->capacity) g->nodes = grow(g, g->nodes, &g->capacity, sizeof(*g->nodes));
    if (!g->failed && n->count) {
        n->bounds = n->rings[0].bounds; /* first ring encloses holes */
        n->bounds.left -= n->radius;
        n->bounds.right += n->radius;
        n->bounds.top -= n->radius;
        n->bounds.bottom += n->radius;
        g->nodes[g->count++] = *n;
        *n = (node_t){0};
    }
}

static double sqdist(point a, point b)
{
    double dx = a.x - b.x, dy = a.y - b.y;
    return dx * dx + dy * dy;
}

static double cross(point a, point b, point c)
{
    return (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
}

static double segment_distance(point p, point a, point b)
{
    double dx = b.x - a.x, dy = b.y - a.y;
    double t = dx || dy ? ((p.x - a.x) * dx + (p.y - a.y) * dy) / (dx * dx + dy * dy) : 0;
    t = fmax(0, fmin(1, t));
    return sqdist(p, (point){a.x + t * dx, a.y + t * dy});
}

static bool segments_touch(point a, point b, point c, point d, double radius)
{
    if (fmin(a.x, b.x) > fmax(c.x, d.x) + radius || fmin(c.x, d.x) > fmax(a.x, b.x) + radius ||
        fmin(a.y, b.y) > fmax(c.y, d.y) + radius || fmin(c.y, d.y) > fmax(a.y, b.y) + radius)
        return false;
    double s = cross(a, b, c), t = cross(a, b, d), u = cross(c, d, a), v = cross(c, d, b);
    if (((s < 0 && t > 0) || (s > 0 && t < 0)) && ((u < 0 && v > 0) || (u > 0 && v < 0))) return true;
    double r2 = radius * radius;
    return segment_distance(a, c, d) <= r2 || segment_distance(b, c, d) <= r2 ||
           segment_distance(c, a, b) <= r2 || segment_distance(d, a, b) <= r2;
}

static bool inside_ring(const ring_t *r, point p)
{
    bool inside = false;
    if (!r->n || !encloses(r->bounds, (box_t){p.x, p.y, p.x, p.y})) return false;
    for (size_t i = 0, j = r->n - 1; i < r->n; j = i++) {
        point a = r->p[i], b = r->p[j];
        if ((a.y > p.y) != (b.y > p.y) && p.x < (b.x - a.x) * (p.y - a.y) / (b.y - a.y) + a.x)
            inside = !inside;
    }
    return inside;
}

static bool in_copper(const node_t *n, point p)
{
    if (!n->filled || !inside_ring(&n->rings[0], p)) return false;
    for (size_t i = 1; i < n->count; ++i)
        if (inside_ring(&n->rings[i], p)) return false;
    return true;
}

static bool ring_contact(const ring_t *a, bool close_a, const ring_t *b, bool close_b, double radius)
{
    if (!overlaps(a->bounds, b->bounds, radius)) return false;
    size_t na = close_a || a->n == 1 ? a->n : a->n - 1;
    size_t nb = close_b || b->n == 1 ? b->n : b->n - 1;
    for (size_t i = 0; i < na; ++i) {
        point end_a = a->p[(i + 1) % a->n];
        for (size_t j = 0; j < nb; ++j)
            if (segments_touch(a->p[i], end_a, b->p[j], b->p[(j + 1) % b->n], radius)) return true;
    }
    return false;
}

static bool contact(const node_t *a, const node_t *b)
{
    if (a->layer != b->layer && a->layer != PCB_MULTILAYER && b->layer != PCB_MULTILAYER) return false;
    if (!overlaps(a->bounds, b->bounds, TOL)) return false;
    if (in_copper(a, b->rings[0].p[0]) || in_copper(b, a->rings[0].p[0])) return true;
    for (size_t i = 0; i < a->count; ++i)
        for (size_t j = 0; j < b->count; ++j)
            if (ring_contact(&a->rings[i], a->filled, &b->rings[j], b->filled, a->radius + b->radius + TOL))
                return true;
    return false;
}

static bool copper(int layer)
{
    return layer == PCB_TOP || layer == PCB_BOTTOM || (layer >= 21 && layer <= 52);
}

static point placed(point center, double angle, double x, double y)
{
    return (point){center.x + x * cos(angle) - y * sin(angle), center.y + x * sin(angle) + y * cos(angle)};
}

/* Inner contours use circumscribed polygons so approximating a drill never
 * creates copper inside a hole. Outer ellipses use inscribed polygons. */
static void ellipse(graph_t *g, ring_t *r, point c, double a, double b, double angle, bool hole)
{
    unsigned steps = 48;
    double scale = hole ? 1.0 / cos(TAU / (2 * steps)) : 1.0;
    for (unsigned i = 0; i < steps && !g->failed; ++i) {
        double t = TAU * i / steps;
        push_point(g, r, placed(c, angle, scale * a * cos(t), scale * b * sin(t)));
    }
}

static void capsule(graph_t *g, ring_t *r, point a, point b, double radius, bool hole)
{
    const unsigned half = 24;
    double angle = atan2(b.y - a.y, b.x - a.x);
    if (hole) radius /= cos(TAU / (4 * half));
    for (unsigned side = 0; side < 2; ++side)
        for (unsigned i = 0; i <= half && !g->failed; ++i) {
            double t = angle + TAU * ((double)i / (2 * half) - 0.25 + 0.5 * side);
            point p = side ? a : b;
            push_point(g, r, (point){p.x + radius * cos(t), p.y + radius * sin(t)});
        }
}

static void copy_points(graph_t *g, ring_t *r, pcb_points_t p)
{
    for (size_t i = 0; i < p.count && !g->failed; ++i) push_point(g, r, p.items[i]);
}

static bool pad_body(graph_t *g, node_t *n, const pcb_pad_t *p)
{
    if ((!copper(p->layer) && p->layer != PCB_MULTILAYER) ||
        (p->layer == PCB_MULTILAYER && (p->plated != 'Y' || !(p->hole_radius > 0))))
        return false;
    double a = p->width * 0.5, b = p->height * 0.5, rot = -p->rotation * TAU / 360;
    if (a <= 0 || b <= 0 || p->hole_radius < 0 || !p->shape) return false;
    ring_t r = {0};
    if (!strcmp(p->shape, "POLYGON") || (!strcmp(p->shape, "RECT") && p->outline.count >= 3)) {
        if (p->outline.count < 3) return false;
        copy_points(g, &r, p->outline);
    } else if (!strcmp(p->shape, "RECT")) {
        push_point(g, &r, placed(p->center, rot, -a, -b));
        push_point(g, &r, placed(p->center, rot, a, -b));
        push_point(g, &r, placed(p->center, rot, a, b));
        push_point(g, &r, placed(p->center, rot, -a, b));
    } else if (!strcmp(p->shape, "ELLIPSE")) {
        ellipse(g, &r, p->center, a, b, rot, false);
    } else if (!strcmp(p->shape, "OVAL")) {
        point e1, e2;
        if (p->outline.count == 2) {
            e1 = p->outline.items[0];
            e2 = p->outline.items[1];
        } else {
            double dx = fmax(0, a - b), dy = fmax(0, b - a);
            e1 = placed(p->center, rot, -dx, -dy);
            e2 = placed(p->center, rot, dx, dy);
        }
        capsule(g, &r, e1, e2, fmin(a, b), false);
    } else
        return false;
    n->filled = true;
    put_ring(g, n, &r);
    if (p->hole_radius > 0 && !g->failed) {
        if (p->slot.count == 2)
            capsule(g, &r, p->slot.items[0], p->slot.items[1], p->hole_radius, true);
        else if (p->slot_length > 2 * p->hole_radius || p->slot.count)
            return false;
        else
            ellipse(g, &r, p->center, p->hole_radius, p->hole_radius, 0, true);
        put_ring(g, n, &r);
    }
    free(r.p);
    return !g->failed;
}

static bool via_body(graph_t *g, node_t *n, const pcb_via_t *v)
{
    double outer = v->diameter * 0.5;
    if (!(v->hole_radius > 0 && outer > v->hole_radius)) return false;
    ring_t r = {0};
    n->filled = true;
    ellipse(g, &r, v->center, outer, outer, 0, false);
    put_ring(g, n, &r);
    ellipse(g, &r, v->center, v->hole_radius, v->hole_radius, 0, true);
    put_ring(g, n, &r);
    free(r.p);
    return !g->failed;
}

static const char *spaces(const char *s)
{
    while (isspace((unsigned char)*s)) ++s;
    return s;
}

static bool coordinate(const char **s, double *x)
{
    const char *p = spaces(*s);
    if (*p == ',') p = spaces(p + 1);
    char *end;
    *x = strtod(p, &end);
    if (end == p || !isfinite(*x)) return false;
    *s = end;
    return true;
}

/* A fill is a nested array of SVG path strings. Standard exports also place
 * several closed subpaths in one string. Keep every contour independently. */
static bool contours(graph_t *g, const char **cursor, char terminator, node_t *rings)
{
    const char *s = spaces(*cursor);
    bool numeric = *s != 'M';
    do {
        if (!numeric && *s++ != 'M') return false;
        ring_t r = {0};
        while (!g->failed) {
            point p;
            s = spaces(s);
            if (*s == 'L' && !numeric) ++s;
            if (!coordinate(&s, &p.x) || !coordinate(&s, &p.y)) break;
            push_point(g, &r, p);
            s = spaces(s);
            if (*s == 'Z' || *s == 'z' || *s == terminator) break;
        }
        if (r.n < 3 || (!numeric && *s != 'Z' && *s != 'z')) {
            free(r.p);
            return false;
        }
        put_ring(g, rings, &r);
        free(r.p);
        if (g->failed) return false;
        if (!numeric) ++s;
        s = spaces(s);
    } while (!numeric && *s == 'M');
    *cursor = s;
    return *s == terminator;
}

static bool fill_json(graph_t *g, const char *s, node_t *rings)
{
    s = spaces(s);
    if (*s++ != '[') return false;
    s = spaces(s);
    if (*s == ']') return false;
    for (;;) {
        if (*s++ != '[') return false;
        s = spaces(s);
        if (*s != ']')
            for (;;) {
                if (*s++ != '"' || !contours(g, &s, '"', rings)) return false;
                s = spaces(s + 1);
                if (*s != ',') break;
                s = spaces(s + 1);
            }
        if (*s++ != ']') return false;
        s = spaces(s);
        if (*s != ',') break;
        s = spaces(s + 1);
    }
    return *s == ']' && !*spaces(s + 1) && rings->count;
}

/* For a set of nonintersecting rings the direct parent is the smallest
 * enclosing contour. Even depths are separate islands, odd depths are voids.
 * Crossing rings are ambiguous. Drop the pour rather than treating a void
 * or a disconnected island as a conductive bridge. */
static bool add_region(graph_t *g, const node_t *base, const pcb_graphic_t *shape)
{
    node_t rings = {0};
    bool ok;
    if (shape->kind == PCB_COPPERAREA)
        ok = fill_json(g, shape->data.region.fill_contours, &rings);
    else {
        const char *s = shape->data.region.outline;
        ok = !strcmp(shape->data.region.type, "solid") && contours(g, &s, '\0', &rings);
    }
    size_t n = rings.count;
    size_t *parent = NULL;
    if (ok) {
        parent = malloc(n * sizeof(*parent));
        if (!parent) {
            g->failed = true;
            ok = false;
        }
    }
    for (size_t i = 0; ok && i < n; ++i) {
        parent[i] = PCB_NONE;
        for (size_t j = 0; j < n; ++j) {
            if (i == j) continue;
            const ring_t *a = &rings.rings[i], *b = &rings.rings[j];
            if (j < i && ring_contact(a, true, b, true, TOL)) {
                ok = false;
                break;
            }
            if (!encloses(b->bounds, a->bounds) || !inside_ring(b, a->p[0])) continue;
            if (parent[i] == PCB_NONE || encloses(rings.rings[parent[i]].bounds, b->bounds)) parent[i] = j;
        }
    }
    /* Transfer holes first only when their island is processed. Parent links
     * stay valid after ownership of the coordinates moves to graph nodes. */
    for (size_t i = 0; ok && !g->failed && i < n; ++i) {
        size_t depth = 0;
        for (size_t k = parent[i]; k != PCB_NONE && depth <= n; k = parent[k]) ++depth;
        if (depth > n) {
            ok = false;
            break;
        }
        if (depth % 2) continue;
        node_t island = *base;
        island.filled = true;
        put_ring(g, &island, &rings.rings[i]);
        for (size_t j = 0; j < n && !g->failed; ++j)
            if (parent[j] == i) put_ring(g, &island, &rings.rings[j]);
        add_node(g, &island);
        drop_node(&island);
    }
    free(parent);
    drop_node(&rings);
    return ok && !g->failed;
}

/* Flatten an SVG endpoint arc. Shrinking the stroke by the maximum chord
 * error keeps the approximated contact inside the original copper stroke. */
static bool arc_chain(graph_t *g, node_t *n, const pcb_graphic_t *s, ring_t *r)
{
    double rx = s->data.arc.radii.x, ry = s->data.arc.radii.y;
    point a = s->data.arc.start, b = s->data.arc.end;
    n->radius = s->data.arc.width * 0.5;
    if (!(n->radius > 0) || sqdist(a, b) == 0) return false;
    if (rx == 0 || ry == 0) {
        push_point(g, r, a);
        push_point(g, r, b);
        return true;
    }
    double axis = s->data.arc.axis_rotation * TAU / 360, cs = cos(axis), sn = sin(axis);
    double dx = (a.x - b.x) / 2, dy = (a.y - b.y) / 2;
    double x = cs * dx + sn * dy, y = -sn * dx + cs * dy;
    double scale = hypot(x / rx, y / ry);
    if (scale > 1) {
        rx *= scale;
        ry *= scale;
    }
    double ux = x / rx, uy = y / ry, l = ux * ux + uy * uy;
    if (!(l > 0)) return false;
    double factor = sqrt(fmax(0, (1 - l) / l));
    if (s->data.arc.large_arc == s->data.arc.sweep) factor = -factor;
    double cx = factor * rx * uy, cy = -factor * ry * ux;
    point center = placed((point){(a.x + b.x) / 2, (a.y + b.y) / 2}, axis, cx, cy);
    double start = atan2((y - cy) / ry, (x - cx) / rx);
    double delta = atan2((-y - cy) / ry, (-x - cx) / rx) - start;
    if (s->data.arc.sweep && delta < 0) delta += TAU;
    if (!s->data.arc.sweep && delta > 0) delta -= TAU;
    double maxr = fmax(rx, ry), step = 2 * acos(1 - fmin(0.01, n->radius * 0.02 / maxr));
    double count = ceil(fabs(delta) / step);
    if (!(count >= 1 && count <= 8192)) return false;
    unsigned k = (unsigned)count;
    n->radius -= maxr * (1 - cos(delta / (2 * k)));
    if (n->radius <= 0) return false;
    push_point(g, r, a);
    for (unsigned i = 1; i < k && !g->failed; ++i) {
        double t = start + delta * i / k;
        push_point(g, r, placed(center, axis, rx * cos(t), ry * sin(t)));
    }
    push_point(g, r, b);
    return true;
}

static bool graphic_body(graph_t *g, node_t *n, const pcb_graphic_t *s)
{
    ring_t r = {0};
    bool ok = true;
    switch (s->kind) {
    case PCB_TRACK:
        n->radius = s->data.track.width / 2;
        if (s->data.track.points.count < 2 || !(n->radius > 0)) return false;
        copy_points(g, &r, s->data.track.points);
        break;
    case PCB_ARC:
        ok = arc_chain(g, n, s, &r);
        break;
    case PCB_CIRCLE: {
        double inner = s->data.circle.radius - s->data.circle.width / 2;
        double outer = s->data.circle.radius + s->data.circle.width / 2;
        if (!(outer > 0 && s->data.circle.width > 0)) return false;
        n->filled = true;
        ellipse(g, &r, s->data.circle.center, outer, outer, 0, false);
        put_ring(g, n, &r);
        if (inner > 0) ellipse(g, &r, s->data.circle.center, inner, inner, 0, true);
        break;
    }
    case PCB_RECT: {
        point p = s->data.rect.origin;
        double w = s->data.rect.width, h = s->data.rect.height;
        if (!(w > 0 && h > 0)) return false;
        push_point(g, &r, p);
        push_point(g, &r, (point){p.x + w, p.y});
        push_point(g, &r, (point){p.x + w, p.y + h});
        push_point(g, &r, (point){p.x, p.y + h});
        if (!strcmp(s->data.rect.fill, "none")) {
            n->radius = s->data.rect.stroke / 2;
            if (!(n->radius > 0)) ok = false;
            push_point(g, &r, p);
        } else
            n->filled = true;
        break;
    }
    case PCB_SOLIDREGION:
    case PCB_COPPERAREA:
        return add_region(g, n, s);
    default:
        return false;
    }
    if (ok && r.n) put_ring(g, n, &r);
    free(r.p);
    if (ok) add_node(g, n);
    return ok && !g->failed;
}

static bool walk(graph_t *g)
{
    if (!g->count) return true;
    size_t *queue = malloc(g->count * sizeof(*queue));
    if (!queue) return false;
    size_t head = 0, tail = 0;
    for (size_t i = 0; i < g->count; ++i)
        if (g->nodes[i].reached) queue[tail++] = i;
    while (head < tail) {
        const node_t *a = &g->nodes[queue[head++]];
        for (size_t j = 0; j < g->count; ++j) {
            node_t *b = &g->nodes[j];
            if (b->reached || !contact(a, b)) continue;
            b->reached = true;
            queue[tail++] = j;
        }
    }
    free(queue);
    return true;
}

pcb_trace_t *pcb_trace_build(const pcb_board_t *b, size_t pad_index)
{
    if (!b || pad_index >= b->pad_count) return NULL;
    pcb_trace_t *t = calloc(1, sizeof(*t));
    if (!t) return NULL;
    t->pads = calloc(b->pad_count, 1);
    if (b->via_count) t->vias = calloc(b->via_count, 1);
    t->graphics = calloc(b->graphic_count ? b->graphic_count : 1, 1);
    if (!t->pads || (b->via_count && !t->vias) || !t->graphics) {
        pcb_trace_free(t);
        return NULL;
    }
    size_t net = b->pads[pad_index].net;
    t->pads[pad_index] = 1;
    if (net == PCB_NONE) return t;
    graph_t g = {0};
    for (size_t i = 0; i < b->pad_count && !g.failed; ++i) {
        const pcb_pad_t *p = &b->pads[i];
        if (p->net != net) continue;
        node_t n = {.mark = &t->pads[i], .graphic = PCB_NONE, .layer = p->layer, .reached = i == pad_index};
        if (pad_body(&g, &n, p))
            add_node(&g, &n);
        else
            ++t->uncertain;
        drop_node(&n);
    }
    for (size_t i = 0; i < b->via_count && !g.failed; ++i) {
        if (b->vias[i].net != net) continue;
        node_t n = {.mark = &t->vias[i], .graphic = PCB_NONE, .layer = PCB_MULTILAYER};
        if (via_body(&g, &n, &b->vias[i]))
            add_node(&g, &n);
        else
            ++t->uncertain;
        drop_node(&n);
    }
    for (size_t i = 0; i < b->graphic_count && !g.failed; ++i) {
        const pcb_graphic_t *s = &b->graphics[i];
        if (s->net != net || !copper(s->layer)) continue;
        node_t n = {.mark = &t->graphics[i], .graphic = i, .layer = s->layer};
        if (!graphic_body(&g, &n, s)) ++t->uncertain;
        drop_node(&n);
    }
    if (!g.failed && !walk(&g)) g.failed = true;
    /* Several distinct islands can contribute to a single graphic. Only a
     * whole-graphic mask is available to the viewer, so suppress partials. */
    for (size_t i = 0; i < g.count; ++i) {
        const node_t *n = &g.nodes[i];
        if (n->reached) *n->mark = 1;
    }
    for (size_t i = 0; i < g.count; ++i) {
        node_t *n = &g.nodes[i];
        if (n->graphic != PCB_NONE && !n->reached && *n->mark) {
            ++t->uncertain;
            *n->mark = 0;
        }
        drop_node(n);
    }
    free(g.nodes);
    if (g.failed) {
        pcb_trace_free(t);
        return NULL;
    }
    return t;
}

void pcb_trace_free(pcb_trace_t *t)
{
    if (!t) return;
    free(t->pads);
    free(t->vias);
    free(t->graphics);
    free(t);
}
