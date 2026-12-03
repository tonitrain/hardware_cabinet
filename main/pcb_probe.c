#include "pcb_probe.h"
#include "pcb_json.h"
#include "pcb_private.h"
#include "pcb_zip.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

typedef struct {
    pcb_json_span_t cells[64];
    size_t count;
} row_t;

static bool add_cell(pcb_json_span_t cell, void *ctx)
{
    row_t *row = ctx;
    if (row->count == sizeof(row->cells) / sizeof(row->cells[0])) return false;
    row->cells[row->count++] = cell;
    return true;
}

enum { PIN_NAME, PIN_X, PIN_Y, SIDE, PIN_TYPE, NET, COLUMN_COUNT };

typedef struct {
    pcb_board_t *board;
    size_t columns[COLUMN_COUNT], width;
    double scale;
    size_t matched, mechanical_records, unmatched;
    const char *problem;
    /* 0 = unseen, 1 = alias without a placement, 2 = verified placement */
    unsigned char *quality;
} probe_t;

static bool number(pcb_json_span_t cell, double *out)
{
    if (!cell.size || cell.size >= 64) return false;
    char data[64], *end;
    memcpy(data, cell.data, cell.size);
    data[cell.size] = 0;
    *out = strtod(data, &end);
    return end == data + cell.size && isfinite(*out);
}

static const char *copy_text(pcb_board_t *board, const char *text)
{
    size_t length = strlen(text) + 1;
    char *copy = pcb_alloc_string(board, length);
    if (copy) memcpy(copy, text, length);
    return copy;
}

static bool net_index(pcb_board_t *board, const char *name, size_t *index)
{
    *index = PCB_NONE;
    if (!*name) return true;
    for (size_t i = 0; i < board->net_count; ++i) {
        if (!strcmp(board->nets[i], name)) { *index = i; return true; }
    }
    const char *saved = copy_text(board, name);
    if (!saved || board->net_count >= SIZE_MAX / sizeof(*board->nets) - 1) return false;
    const char **nets = realloc(board->nets, (board->net_count + 1) * sizeof(*nets));
    if (!nets) return false;
    board->nets = nets;
    *index = board->net_count++;
    nets[*index] = saved;
    return true;
}

static bool annotate(pcb_json_span_t item, void *context)
{
    probe_t *p = context;
    pcb_board_t *b = p->board;
    row_t row = {0};
    char id[256], net[256], side[16], type[24];
    double x, y;
    if (!pcb_json_each(item, add_cell, &row) || row.count != p->width ||
        !pcb_json_text(row.cells[p->columns[PIN_NAME]], id, sizeof(id)) ||
        !pcb_json_text(row.cells[p->columns[NET]], net, sizeof(net)) ||
        !pcb_json_text(row.cells[p->columns[SIDE]], side, sizeof(side)) ||
        !pcb_json_text(row.cells[p->columns[PIN_TYPE]], type, sizeof(type)) ||
        !number(row.cells[p->columns[PIN_X]], &x) || !number(row.cells[p->columns[PIN_Y]], &y))
        return false;
    int layer = !strcmp(type, "DIP") ? PCB_MULTILAYER :
                !strcmp(side, "T") ? PCB_TOP : !strcmp(side, "B") ? PCB_BOTTOM : 0;
    x *= p->scale;
    y *= -p->scale;
    const double tolerance = 0.005 / PCB_UNIT_MM;
    size_t hit = PCB_NONE;
    for (size_t i = 0; i < b->pad_count; ++i) {
        pcb_pad_t *pad = &b->pads[i];
        if (pad->layer != layer || fabs(pad->center.x - x) > tolerance ||
            fabs(pad->center.y - y) > tolerance) continue;
        if (hit != PCB_NONE) { hit = PCB_NONE; break; }
        hit = i;
    }
    if (hit == PCB_NONE) {
        for (size_t i = 0; layer == PCB_MULTILAYER && i < b->graphic_count; ++i) {
            const pcb_graphic_t *g = &b->graphics[i];
            if (g->kind == PCB_HOLE && fabs(g->data.hole.center.x-x) <= tolerance &&
                fabs(g->data.hole.center.y-y) <= tolerance) {
                ++p->mechanical_records;
                return true;
            }
        }
        ++p->unmatched;
        return true;
    }

    /* Only an exact workbook designator prefix identifies a placed part.
     * A standalone PADn test alias can report the same copper location. */
    size_t owner = PCB_NONE, prefix = 0;
    for (size_t i = 0; i < b->component_count; ++i) {
        const char *ref = b->components[i].reference;
        size_t n = strlen(ref);
        if (n > prefix && !strncmp(id, ref, n) && id[n] == '_' && id[n+1]) {
            owner = i;
            prefix = n;
        }
    }
    pcb_pad_t *pad = &b->pads[hit];
    size_t net_id;
    if (!net_index(b, net, &net_id)) { p->problem = "Out of memory indexing probe nets"; return false; }
    if (p->quality[hit] && pad->net != net_id) {
        p->problem = "Conflicting flying-probe nets at the same pad"; return false;
    }
    if (!p->quality[hit]) ++p->matched;
    pad->net = net_id;
    if (owner != PCB_NONE) {
        const char *pin = id + prefix + 1;
        if (p->quality[hit] == 2 && (owner != pad->component || strcmp(pin, pad->pin))) {
            p->problem = "Conflicting placed pins at the same pad"; return false;
        }
        if (p->quality[hit] != 2) {
            const char *saved = copy_text(b, pin);
            if (!saved) { p->problem = "Out of memory storing pin names"; return false; }
            pad->pin = saved;
            pad->component = owner;
        }
        p->quality[hit] = 2;
    } else if (!p->quality[hit]) {
        p->quality[hit] = 1;
    }
    return true;
}

static bool pin_rows(pcb_json_span_t object, const char *const names[], size_t count,
                     size_t columns[], size_t *width, pcb_json_span_t *rows)
{
    const char *const keys[] = {"fields", "rows"};
    pcb_json_span_t table[2] = {0};
    row_t fields = {0};
    if (!pcb_json_members(object, keys, table, 2) || !pcb_json_each(table[0], add_cell, &fields))
        return false;
    *width = fields.count;
    for (size_t i = 0; i < count; ++i) {
        columns[i] = PCB_NONE;
        for (size_t j = 0; j < fields.count; ++j) {
            char field[64];
            if (!pcb_json_text(fields.cells[j], field, sizeof(field))) return false;
            if (!strcmp(field, names[i])) {
                if (columns[i] != PCB_NONE) return false;
                columns[i] = j;
            }
        }
        if (columns[i] == PCB_NONE) return false;
    }
    *rows = table[1];
    return true;
}

static bool pin_table(const char *data, size_t length, double *scale, pcb_json_span_t *pins)
{
    const char *const keys[] = {"lengthUnit", "pins"};
    pcb_json_span_t top[2] = {0};
    char units[16];
    if (!pcb_json_members((pcb_json_span_t){data, length}, keys, top, 2) ||
        !pcb_json_text(top[0], units, sizeof(units))) return false;
    if (!strcasecmp(units, "mil")) *scale = 0.0254 / PCB_UNIT_MM;
    else if (!strcasecmp(units, "mm")) *scale = 1.0 / PCB_UNIT_MM;
    else return false;
    *pins = top[1];
    return true;
}

static size_t probe_entry(pcb_zip_t *zip)
{
    for (size_t i = 0; i < pcb_zip_count(zip); ++i) {
        const char *path = pcb_zip_name(zip, i), *base = strrchr(path, '/');
        if (!strcasecmp(base ? base+1 : path, "FlyingProbeTesting.json")) return i;
    }
    return PCB_NONE;
}

enum { HOLE_TYPE, HOLE_X, HOLE_Y, HOLE_SIZE, HOLE_LENGTH, HOLE_COLUMNS };
typedef struct {
    size_t columns[HOLE_COLUMNS], width, count, capacity;
    double scale;
    pcb_drill_t *holes;
} probe_holes_t;

static bool collect_hole(pcb_json_span_t item, void *context)
{
    probe_holes_t *p = context;
    row_t row = {0};
    char type[16];
    if (!pcb_json_each(item, add_cell, &row) || row.count != p->width ||
        !pcb_json_text(row.cells[p->columns[HOLE_TYPE]], type, sizeof(type))) return false;
    if (!strcmp(type, "SMD")) return true;
    double x, y, diameter, length;
    if (strcmp(type, "DIP") || !number(row.cells[p->columns[HOLE_X]], &x) ||
        !number(row.cells[p->columns[HOLE_Y]], &y) ||
        !number(row.cells[p->columns[HOLE_SIZE]], &diameter) ||
        !number(row.cells[p->columns[HOLE_LENGTH]], &length) || diameter <= 0 || diameter != length)
        return false;
    pcb_drill_t hole = {.center = {x * p->scale, -y * p->scale}, .diameter = diameter * p->scale};
    for (size_t i = 0; i < p->count; ++i) {
        if (p->holes[i].center.x == hole.center.x && p->holes[i].center.y == hole.center.y)
            return p->holes[i].diameter == hole.diameter;
    }
    if (p->count == p->capacity) {
        size_t cap = p->capacity ? p->capacity * 2 : 16;
        if (cap < p->capacity || cap > SIZE_MAX / sizeof(*p->holes)) return false;
        pcb_drill_t *holes = realloc(p->holes, cap * sizeof(*holes));
        if (!holes) return false;
        p->holes = holes;
        p->capacity = cap;
    }
    p->holes[p->count++] = hole;
    return true;
}

bool pcb_probe_holes(pcb_zip_t *zip, pcb_drill_t **holes, size_t *count)
{
    size_t i = probe_entry(zip), length;
    if (i == PCB_NONE) return false;
    char *data = (char *)pcb_zip_extract(zip, i, &length, NULL, 0);
    if (!data) return false;
    const char *const names[] = {"PIN_TYPE", "PIN_X", "PIN_Y", "HOLE_SIZE", "HOLE_LEN"};
    pcb_json_span_t pins, rows;
    probe_holes_t p = {0};
    bool ok = pin_table(data, length, &p.scale, &pins) &&
              pin_rows(pins, names, HOLE_COLUMNS, p.columns, &p.width, &rows) &&
              pcb_json_each(rows, collect_hole, &p);
    free(data);
    if (!ok) { free(p.holes); return false; }
    *holes = p.holes;
    *count = p.count;
    return true;
}

static bool read_table(probe_t *p, const char *data, size_t length)
{
    const char *const names[] = {"PIN_NAME","PIN_X","PIN_Y","LAYER","PIN_TYPE","NET_NAME"};
    pcb_json_span_t pins, rows;
    return pin_table(data, length, &p->scale, &pins) &&
           pin_rows(pins, names, COLUMN_COUNT, p->columns, &p->width, &rows) &&
           pcb_json_each(rows, annotate, p);
}

bool pcb_probe_load(pcb_board_t *board, const char *zip_path, char *error, size_t size)
{
    pcb_zip_t *zip = pcb_zip_open(zip_path, error, size);
    if (!zip) return false;
    bool ok = true;
    size_t i = probe_entry(zip);
    if (i != PCB_NONE) {
        size_t length;
        void *data = pcb_zip_extract(zip, i, &length, error, size);
        if (!data) { pcb_zip_close(zip); return false; }
        probe_t probe = {.board=board, .problem="Invalid flying-probe pin table"};
        probe.quality = calloc(board->pad_count ? board->pad_count : 1, 1);
        if (!probe.quality) probe.problem = "Out of memory matching probe pins";
        ok = probe.quality && read_table(&probe, data, length);
        if (!ok) snprintf(error, size, "%s", probe.problem);
        if (ok) printf("Flying probe: %zu solder pads matched, %zu mounting-hole records, %zu unmatched records\n",
                       probe.matched, probe.mechanical_records, probe.unmatched);
        free(probe.quality);
        free(data);
    }
    pcb_zip_close(zip);
    return ok;
}
