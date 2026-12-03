#include "pcb.h"
#include "pcb_json.h"
#include "pcb_private.h"

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <math.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

/* Store small strings together. They must outlive the current JSON record
 * and remain at stable addresses while the object arrays grow. */
typedef struct string_block {
    struct string_block *next;
    size_t used, capacity;
    char data[];
} string_block_t;

typedef struct {
    pcb_board_t board; /* First member, so pcb_free() can recover the owner. */
    string_block_t *strings;
} storage_t;

typedef struct {
    storage_t *store;
    size_t layers_cap, components_cap, pads_cap, vias_cap, graphics_cap, nets_cap;
    size_t *net_slots, slot_count;
    char *error;
    size_t error_size;
    const char *problem;
} decoder_t;

static void *append_item(decoder_t *d, void *array, size_t *count, size_t *cap, size_t bytes)
{
    if (*count == *cap) {
        size_t next = *cap ? *cap * 2 : 8;
        void *grown = NULL;
        if (next > *cap && next <= SIZE_MAX / bytes)
            grown = realloc(array, next * bytes);
        if (!grown) {
            d->problem = "out of memory";
            return array;
        }
        array = grown;
        *cap = next;
    }
    memset((char *)array + *count * bytes, 0, bytes);
    ++*count;
    return array;
}

pcb_board_t *pcb_alloc_board(void)
{
    storage_t *s = calloc(1, sizeof(*s));
    return s ? &s->board : NULL;
}

char *pcb_alloc_string(pcb_board_t *board, size_t len)
{
    storage_t *store = (storage_t *)board;
    string_block_t *block = store->strings;
    if (!block || len > block->capacity - block->used) {
        size_t cap = len < 4096 ? 4096 : len;
        if (cap > SIZE_MAX - sizeof(string_block_t)) return NULL;
        string_block_t *added = malloc(sizeof(*added) + cap);
        if (!added) return NULL;
        *added = (string_block_t){ .next = block, .capacity = cap };
        store->strings = added;
        block = added;
    }
    char *result = block->data + block->used;
    block->used += len;
    return result;
}

static const char *save(decoder_t *d, const char *value)
{
    if (!*value || d->problem) return "";
    size_t len = strlen(value) + 1;
    char *result = pcb_alloc_string(&d->store->board, len);
    if (!result) {
        d->problem = "out of memory";
        return "";
    }
    memcpy(result, value, len);
    return result;
}

/* A slot stores net index + 1. Index 0 is a valid net (including one named
 * "0"), while an empty source field always maps to PCB_NONE. */
static size_t net_slot(const pcb_board_t *b, const size_t *slots, size_t count, const char *name)
{
    uint32_t hash = UINT32_C(2166136261);
    for (const unsigned char *s = (const unsigned char *)name; *s; ++s)
        hash = (hash ^ *s) * UINT32_C(16777619);
    size_t i = hash & (count - 1);
    while (slots[i] && strcmp(b->nets[slots[i] - 1], name) != 0)
        i = (i + 1) & (count - 1);
    return i;
}

static size_t net_index(decoder_t *d, const char *name)
{
    if (!*name || d->problem) return PCB_NONE;
    pcb_board_t *b = &d->store->board;
    if (b->net_count >= d->slot_count / 2) {
        size_t count = d->slot_count ? 2 * d->slot_count : 32;
        size_t *slots = count > d->slot_count ? calloc(count, sizeof(*slots)) : NULL;
        if (!slots) {
            d->problem = "out of memory";
            return PCB_NONE;
        }
        for (size_t i = 0; i < b->net_count; ++i)
            slots[net_slot(b, slots, count, b->nets[i])] = i + 1;
        free(d->net_slots);
        d->net_slots = slots;
        d->slot_count = count;
    }
    size_t slot = net_slot(b, d->net_slots, d->slot_count, name);
    if (!d->net_slots[slot]) {
        b->nets = append_item(d, b->nets, &b->net_count, &d->nets_cap, sizeof(*b->nets));
        if (d->problem) return PCB_NONE;
        b->nets[b->net_count - 1] = save(d, name);
        d->net_slots[slot] = b->net_count;
    }
    return d->net_slots[slot] - 1;
}

/* Keep empty fields (including trailing optional fields). Unknown extensions
 * after the last field we use are intentionally ignored. */
enum { FIELD_COUNT = 20 };
typedef struct { char *v[FIELD_COUNT]; } fields_t;

static fields_t split_fields(char *s)
{
    fields_t f = {0};
    for (size_t i = 0; i < FIELD_COUNT; ++i) {
        if (!s) {
            f.v[i] = "";
            continue;
        }
        f.v[i] = s;
        s = strchr(s, '~');
        if (s) *s++ = '\0';
    }
    return f;
}

static void invalid(decoder_t *d, const char *reason)
{
    if (!d->problem) d->problem = reason;
}

static const char *required(decoder_t *d, const char *s, const char *reason)
{
    if (!*s) invalid(d, reason);
    return save(d, s);
}

static bool parse_number(const char *s, char **end, double *value)
{
    errno = 0;
    *value = strtod(s, end);
    return *end != s && errno != ERANGE && isfinite(*value);
}

static double number(decoder_t *d, const char *s)
{
    char *end;
    double value;
    if (!parse_number(s, &end, &value) || *end) {
        invalid(d, "invalid numeric field");
        return 0;
    }
    return value;
}

static double optional_number(decoder_t *d, const char *s)
{
    return *s ? number(d, s) : 0;
}

static pcb_point_t xy(decoder_t *d, char **v)
{
    return (pcb_point_t){ number(d, v[0]), number(d, v[1]) };
}

static int layer_id(decoder_t *d, const char *s)
{
    char *end;
    errno = 0;
    long id = strtol(s, &end, 10);
    if (end == s || *end || errno || id <= 0 || id > INT_MAX) {
        invalid(d, "invalid layer ID");
        return 0;
    }
    return (int)id;
}

static const char *skip_spaces(const char *s)
{
    while (isspace((unsigned char)*s)) ++s;
    return s;
}

/* SVG endpoint notation used by Standard ARC: M x y A rx ry angle large sweep x y. */
static bool path_numbers(const char **cursor, double *values, size_t count)
{
    const char *s = *cursor;
    for (size_t i = 0; i < count; ++i) {
        s = skip_spaces(s);
        if (i && *s == ',') s = skip_spaces(s + 1);
        char *end;
        if (!parse_number(s, &end, &values[i])) return false;
        s = end;
    }
    *cursor = skip_spaces(s);
    return true;
}

static void arc_path(decoder_t *d, const char *s, pcb_graphic_t *g)
{
    double start[2], arc[7];
    s = skip_spaces(s);
    if (*s++ != 'M' || !path_numbers(&s, start, 2) || *s++ != 'A' ||
        !path_numbers(&s, arc, 7) || *s || arc[0] < 0 || arc[1] < 0 ||
        (arc[3] != 0 && arc[3] != 1) || (arc[4] != 0 && arc[4] != 1)) {
        invalid(d, "invalid ARC path (expected M/A endpoints)");
        return;
    }
    g->data.arc.start = (pcb_point_t){ start[0], start[1] };
    g->data.arc.radii = (pcb_point_t){ arc[0], arc[1] };
    g->data.arc.axis_rotation = arc[2];
    g->data.arc.large_arc = (int)arc[3];
    g->data.arc.sweep = (int)arc[4];
    g->data.arc.end = (pcb_point_t){ arc[5], arc[6] };
}

static void point_list(decoder_t *d, const char *s, size_t minimum, pcb_points_t *out)
{
    size_t cap = 0;
    while (*s && !d->problem) {
        pcb_point_t p;
        char *end;
        while (isspace((unsigned char)*s)) ++s;
        if (!*s) break;
        if (!parse_number(s, &end, &p.x) || (!isspace((unsigned char)*end) && *end != ',')) {
            invalid(d, "invalid point list");
            break;
        }
        s = end;
        while (isspace((unsigned char)*s)) ++s;
        if (*s == ',') ++s;
        if (!parse_number(s, &end, &p.y) || (*end && !isspace((unsigned char)*end) && *end != ',')) {
            invalid(d, "invalid point list");
            break;
        }
        out->items = append_item(d, out->items, &out->count, &cap, sizeof(p));
        if (d->problem) break;
        out->items[out->count - 1] = p;
        s = *end == ',' ? end + 1 : end;
    }
    if (out->count < minimum) invalid(d, "too few points");
}

static void read_pad(decoder_t *d, char **v, size_t owner)
{
    pcb_board_t *b = &d->store->board;
    b->pads = append_item(d, b->pads, &b->pad_count, &d->pads_cap, sizeof(*b->pads));
    if (d->problem) return;
    pcb_pad_t *p = &b->pads[b->pad_count - 1];
    p->component = owner;
    p->id = required(d, v[12], "missing pad ID");
    p->shape = required(d, v[1], "missing pad shape");
    p->center = xy(d, v + 2);
    p->width = number(d, v[4]);
    p->height = number(d, v[5]);
    p->layer = layer_id(d, v[6]);
    p->net = net_index(d, v[7]);
    p->pin = save(d, v[8]);
    p->hole_radius = optional_number(d, v[9]);
    point_list(d, v[10], strcmp(p->shape, "POLYGON") == 0 ? 3 : 0, &p->outline);
    p->rotation = optional_number(d, v[11]);
    p->slot_length = optional_number(d, v[13]);
    point_list(d, v[14], 0, &p->slot);
    p->plated = v[15][0];
}

static void read_via(decoder_t *d, char **v, size_t owner)
{
    pcb_board_t *b = &d->store->board;
    b->vias = append_item(d, b->vias, &b->via_count, &d->vias_cap, sizeof(*b->vias));
    if (d->problem) return;
    pcb_via_t *via = &b->vias[b->via_count - 1];
    via->id = required(d, v[6], "missing via ID");
    via->component = owner;
    via->center = xy(d, v + 1);
    via->diameter = number(d, v[3]);
    via->net = net_index(d, v[4]);
    via->hole_radius = number(d, v[5]);
}

static void read_graphic(decoder_t *d, char **v, size_t owner, pcb_graphic_kind_t kind)
{
    pcb_board_t *b = &d->store->board;
    b->graphics = append_item(d, b->graphics, &b->graphic_count, &d->graphics_cap, sizeof(*b->graphics));
    if (d->problem) return;
    pcb_graphic_t *g = &b->graphics[b->graphic_count - 1];
    g->component = owner;
    g->kind = kind;
    const char *net = "", *id = "";
    switch (kind) {
    case PCB_TRACK:
        g->layer = layer_id(d, v[2]);
        net = v[3];
        id = v[5];
        g->data.track.width = number(d, v[1]);
        point_list(d, v[4], 2, &g->data.track.points);
        break;
    case PCB_ARC:
        g->layer = layer_id(d, v[2]);
        net = v[3];
        id = v[6];
        g->data.arc.width = number(d, v[1]);
        g->data.arc.path = required(d, v[4], "missing arc path");
        arc_path(d, v[4], g);
        break;
    case PCB_CIRCLE:
        g->layer = layer_id(d, v[5]);
        net = v[8];
        id = v[6];
        g->data.circle.center = xy(d, v + 1);
        g->data.circle.radius = number(d, v[3]);
        g->data.circle.width = number(d, v[4]);
        break;
    case PCB_RECT:
        g->layer = layer_id(d, v[5]);
        net = v[11];
        id = v[6];
        g->data.rect.origin = xy(d, v + 1);
        g->data.rect.width = number(d, v[3]);
        g->data.rect.height = number(d, v[4]);
        g->data.rect.stroke = optional_number(d, v[8]);
        g->data.rect.fill = save(d, v[9]);
        break;
    case PCB_HOLE:
        g->layer = PCB_MULTILAYER;
        id = v[4];
        g->data.hole.center = xy(d, v + 1);
        g->data.hole.radius = number(d, v[3]);
        break;
    case PCB_TEXT:
        g->layer = layer_id(d, v[7]);
        net = v[8];
        id = v[13];
        g->data.text.type = save(d, v[1]);
        g->data.text.origin = xy(d, v + 2);
        g->data.text.stroke = number(d, v[4]);
        g->data.text.rotation = optional_number(d, v[5]);
        g->data.text.mirror = save(d, v[6]);
        g->data.text.height = number(d, v[9]);
        g->data.text.value = save(d, v[10]);
        g->data.text.path = save(d, v[11]);
        g->data.text.display = save(d, v[12]);
        if (owner != PCB_NONE && strcmp(v[1], "P") == 0)
            b->components[owner].reference = g->data.text.value;
        break;
    case PCB_SOLIDREGION:
        g->layer = layer_id(d, v[1]);
        net = v[2];
        id = v[5];
        g->data.region.outline = required(d, v[3], "missing region outline");
        g->data.region.type = save(d, v[4]);
        g->data.region.fill_contours = "";
        break;
    case PCB_COPPERAREA:
        g->layer = layer_id(d, v[2]);
        net = v[3];
        id = v[7];
        g->data.region.outline = required(d, v[4], "missing copper outline");
        g->data.region.type = save(d, v[6]);
        g->data.region.fill_contours = save(d, v[10]);
        break;
    }
    g->id = required(d, id, "missing graphic ID");
    g->net = net_index(d, net);
}

static void read_primitive(decoder_t *d, char **v, size_t owner)
{
    static const struct { const char *name; pcb_graphic_kind_t kind; } graphics[] = {
        { "TRACK", PCB_TRACK }, { "ARC", PCB_ARC }, { "CIRCLE", PCB_CIRCLE },
        { "RECT", PCB_RECT }, { "HOLE", PCB_HOLE }, { "TEXT", PCB_TEXT },
        { "SOLIDREGION", PCB_SOLIDREGION }, { "COPPERAREA", PCB_COPPERAREA }
    };
    if (!strcmp(v[0], "PAD")) read_pad(d, v, owner);
    else if (!strcmp(v[0], "VIA")) read_via(d, v, owner);
    else {
        for (size_t i = 0; i < sizeof(graphics) / sizeof(graphics[0]); ++i) {
            if (!strcmp(v[0], graphics[i].name)) {
                read_graphic(d, v, owner, graphics[i].kind);
                return;
            }
        }
        if (!*v[0]) invalid(d, "empty shape");
        else ++d->store->board.skipped_shapes;
    }
}

static size_t read_component(decoder_t *d, char **v)
{
    pcb_board_t *b = &d->store->board;
    b->components = append_item(d, b->components, &b->component_count, &d->components_cap,
                                sizeof(*b->components));
    if (d->problem) return PCB_NONE;
    size_t index = b->component_count - 1;
    pcb_component_t *c = &b->components[index];
    c->id = required(d, v[6], "missing footprint ID");
    c->origin = xy(d, v + 1);
    c->rotation = optional_number(d, v[4]);
    c->layer = *v[7] ? layer_id(d, v[7]) : PCB_TOP;
    c->reference = c->package = "";
    char *key = v[3], *delim;
    while ((delim = strchr(key, '`')) != NULL) {
        *delim = '\0';
        char *value = delim + 1;
        delim = strchr(value, '`');
        if (delim) *delim = '\0';
        if (!strcmp(key, "package")) c->package = save(d, value);
        if (!delim) break;
        key = delim + 1;
    }
    return index;
}

static char *next_child(char *s)
{
    char *mark = strstr(s, "#@$");
    if (!mark) return NULL;
    *mark = '\0';
    return mark + 3;
}

static int read_shape(char *record, size_t index, void *ctx)
{
    decoder_t *d = ctx;
    char *child = NULL;
    if (!strncmp(record, "LIB~", 4)) child = next_child(record);
    fields_t f = split_fields(record);
    if (!strcmp(f.v[0], "LIB")) {
        size_t owner = read_component(d, f.v);
        while (child && !d->problem) {
            char *next = next_child(child);
            f = split_fields(child);
            read_primitive(d, f.v, owner);
            child = next;
        }
    } else {
        read_primitive(d, f.v, PCB_NONE);
    }
    if (d->problem && d->error && d->error_size)
        snprintf(d->error, d->error_size, "shape %zu (%s): %s", index, f.v[0], d->problem);
    return d->problem != NULL;
}

static int read_layer(char *record, size_t index, void *ctx)
{
    decoder_t *d = ctx;
    pcb_board_t *b = &d->store->board;
    fields_t f = split_fields(record);
    /* These are editor overlay entries in the layer palette. */
    if (!strcmp(f.v[0], "Hole") || !strcmp(f.v[0], "DRCError")) return 0;
    int id = layer_id(d, f.v[0]);
    if (!d->problem) {
        b->layers = append_item(d, b->layers, &b->layer_count, &d->layers_cap, sizeof(*b->layers));
        if (!d->problem) {
            pcb_layer_t *l = &b->layers[b->layer_count - 1];
            l->id = id;
            l->name = save(d, f.v[1]);
        }
    }
    if (d->problem && d->error && d->error_size)
        snprintf(d->error, d->error_size, "layer %zu: %s", index, d->problem);
    return d->problem != NULL;
}

void pcb_free(pcb_board_t *b)
{
    if (!b) return;
    storage_t *store = (storage_t *)b;
    for (size_t i = 0; i < b->pad_count; ++i) {
        free(b->pads[i].outline.items);
        free(b->pads[i].slot.items);
    }
    for (size_t i = 0; i < b->graphic_count; ++i)
        if (b->graphics[i].kind == PCB_TRACK) free(b->graphics[i].data.track.points.items);
    while (store->strings) {
        string_block_t *next = store->strings->next;
        free(store->strings);
        store->strings = next;
    }
    free(b->layers);
    free(b->components);
    free(b->pads);
    free(b->vias);
    free(b->graphics);
    free(b->nets);
    free(store);
}

pcb_board_t *pcb_read(FILE *file, char *error, size_t error_size)
{
    storage_t *store = calloc(1, sizeof(*store));
    if (!store) {
        if (error && error_size) snprintf(error, error_size, "out of memory");
        return NULL;
    }
    decoder_t d = { .store = store, .error = error, .error_size = error_size };
    int result = pcb_json_read(file, read_shape, read_layer, &d, error, error_size);
    free(d.net_slots);
    if (result) {
        pcb_free(&store->board);
        return NULL;
    }
    return &store->board;
}

pcb_board_t *pcb_open(const char *path, char *error, size_t error_size)
{
    FILE *file = fopen(path, "rb");
    if (!file) {
        if (error && error_size) snprintf(error, error_size, "%s: %s", path, strerror(errno));
        return NULL;
    }
    pcb_board_t *b = pcb_read(file, error, error_size);
    fclose(file);
    return b;
}
