#include "pcb_placement.h"
#include "pcb_private.h"
#include "pcb_zip.h"

#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

/* Read SpreadsheetML from the uncompressed worksheet one row at a time. All
 * spans borrow the ZIP member and all returned cell strings own their bytes. */
typedef struct { const char *p, *end; } span_t;
typedef struct { span_t attrs, contents; } element_t;

static const char *tag_end(const char *p, const char *end)
{
    char quote = 0;
    for (; p < end; ++p) {
        if (quote) {
            if (*p == quote) quote = 0;
        } else if (*p == '"' || *p == '\'') quote = *p;
        else if (*p == '>') return p;
    }
    return NULL;
}

/* Leaf names are compared without a namespace prefix. Children of the same
 * name are depth-counted, e.g. an empty <row/> does not swallow following rows. */
static bool next_element(span_t *xml, const char *name, element_t *elem)
{
    const size_t len = strlen(name);
    int depth = 0;
    while (xml->p < xml->end) {
        const char *lt = memchr(xml->p, '<', xml->end - xml->p);
        if (!lt || lt + 1 >= xml->end) break;
        const char *p = lt + 1;
        if (*p == '?' || *p == '!') {
            const char *terminator = *p == '?' ? "?>" : NULL;
            if (xml->end - p >= 3 && !memcmp(p, "!--", 3)) terminator = "-->";
            if (!terminator) break; /* DTDs and external entities aren't SpreadsheetML. */
            const char *close = strstr(p, terminator);
            if (!close || close >= xml->end) break;
            xml->p = close + strlen(terminator);
            continue;
        }
        bool closing = *p == '/';
        if (closing) ++p;
        const char *local = p;
        while (p < xml->end && !isspace((unsigned char)*p) && *p != '>' && *p != '/') {
            if (*p == ':') local = p + 1;
            ++p;
        }
        const char *gt = tag_end(p, xml->end);
        if (!gt) break;
        xml->p = gt + 1;
        if ((size_t)(p - local) != len || memcmp(local, name, len)) continue;
        if (closing) {
            if (depth && --depth == 0) {
                elem->contents.end = lt;
                return true;
            }
        } else {
            if (!depth) {
                elem->attrs = (span_t){p, gt};
                elem->contents = (span_t){gt + 1, gt + 1};
            }
            if (gt > p && gt[-1] == '/') {
                if (!depth) return true;
            } else ++depth;
        }
    }
    xml->p = xml->end;
    return false;
}

static span_t attribute(span_t attrs, const char *name)
{
    size_t len = strlen(name);
    const char *p = attrs.p;
    while (p < attrs.end) {
        while (p < attrs.end && isspace((unsigned char)*p)) ++p;
        const char *start = p;
        while (p < attrs.end && *p != '=' && !isspace((unsigned char)*p)) ++p;
        size_t n = (size_t)(p - start);
        while (p < attrs.end && isspace((unsigned char)*p)) ++p;
        if (p == attrs.end || *p++ != '=') break;
        while (p < attrs.end && isspace((unsigned char)*p)) ++p;
        if (p == attrs.end || (*p != '\'' && *p != '"')) break;
        char q = *p++;
        const char *end = memchr(p, q, attrs.end - p);
        if (!end) break;
        if (n == len && !memcmp(start, name, len)) return (span_t){p, end};
        p = end + 1;
    }
    return (span_t){0};
}

static bool equals(span_t s, const char *text)
{
    return s.p && s.end - s.p == (ptrdiff_t)strlen(text) && !memcmp(s.p, text, strlen(text));
}

static bool append_text(char **out, size_t *used, span_t s)
{
    size_t n = (size_t)(s.end - s.p);
    if (n > 65536 || *used > 65536 - n) return false;
    char *grown = realloc(*out, *used + n + 1);
    if (!grown) return false;
    *out = grown;
    char *to = grown + *used;
    for (const char *p = s.p; p < s.end; ++p) {
        if (*p != '&') { *to++ = *p; continue; }
        const char *semi = memchr(p, ';', s.end - p);
        if (!semi) return false;
        span_t entity = {p + 1, semi};
        unsigned long c;
        if (equals(entity, "amp")) c = '&';
        else if (equals(entity, "lt")) c = '<';
        else if (equals(entity, "gt")) c = '>';
        else if (equals(entity, "quot")) c = '"';
        else if (equals(entity, "apos")) c = '\'';
        else if (p + 2 < semi && p[1] == '#') {
            bool hex = p[2] == 'x';
            const char *digits = p + (hex ? 3 : 2);
            char *end;
            c = strtoul(digits, &end, hex ? 16 : 10);
            if (digits == end || end != semi || !c || c > 0x10ffff || (c >= 0xd800 && c <= 0xdfff))
                return false;
        } else return false;
        if (c < 0x80) *to++ = (char)c;
        else {
            unsigned shift = c < 0x800 ? 6 : c < 0x10000 ? 12 : 18;
            *to++ = (char)((shift == 6 ? 0xc0 : shift == 12 ? 0xe0 : 0xf0) | (c >> shift));
            do { shift -= 6; *to++ = (char)(0x80 | ((c >> shift) & 63)); } while (shift);
        }
        p = semi;
    }
    *to = 0;
    *used = (size_t)(to - grown);
    return true;
}

typedef struct { char **items; size_t count, capacity; } strings_t;

static void free_strings(strings_t *s)
{
    for (size_t i = 0; i < s->count; ++i) free(s->items[i]);
    free(s->items);
}

static bool read_text_runs(span_t xml, char **value)
{
    size_t used = 0;
    element_t run;
    while (next_element(&xml, "t", &run))
        if (!append_text(value, &used, run.contents)) return false;
    return true;
}

static bool read_strings(span_t xml, strings_t *table)
{
    element_t entry;
    while (next_element(&xml, "si", &entry)) {
        if (table->count == table->capacity) {
            size_t cap = table->capacity ? table->capacity * 2 : 32;
            if (cap > 131072) return false;
            char **next = realloc(table->items, cap * sizeof(*next));
            if (!next) return false;
            table->items = next; table->capacity = cap;
        }
        char **slot = &table->items[table->count++];
        *slot = NULL;
        if (!read_text_runs(entry.contents, slot)) return false;
    }
    return true;
}

static bool cell_value(element_t cell, const strings_t *table, char **storage, const char **value)
{
    span_t type = attribute(cell.attrs, "t");
    element_t v;
    if (equals(type, "inlineStr")) {
        if (!read_text_runs(cell.contents, storage)) return false;
    } else if (next_element(&cell.contents, "v", &v)) {
        if (equals(type, "s")) {
            if (v.contents.p == v.contents.end || !isdigit((unsigned char)*v.contents.p)) return false;
            char *end;
            unsigned long index = strtoul(v.contents.p, &end, 10);
            if (end != v.contents.end || index >= table->count) return false;
            *value = table->items[index] ? table->items[index] : "";
            return true;
        }
        size_t used = 0;
        if (!append_text(storage, &used, v.contents)) return false;
    }
    *value = *storage ? *storage : "";
    return true;
}

enum { REF, PACKAGE, X, Y, SIDE, ROTATION, FIELD_COUNT };
typedef struct { int column[FIELD_COUNT]; double scale[2]; } header_t;

static void identify_header(header_t *h, int col, const char *value)
{
    char key[80]; size_t n = 0;
    for (const unsigned char *p = (const unsigned char *)value; *p; ++p) {
        if (*p < 128 && !isalnum(*p)) continue;
        if (n + 1 >= sizeof(key)) return;
        key[n++] = (char)tolower(*p);
    }
    key[n] = 0;
    double scale = 1;
    if (n > 2 && !strcmp(key + n - 2, "mm")) key[n-2] = 0;
    else if (n > 3 && !strcmp(key + n - 3, "mil")) { key[n-3] = 0; scale = 0.0254; }
    else if (n > 4 && !strcmp(key + n - 4, "inch")) { key[n-4] = 0; scale = 25.4; }

    if (!strcmp(key, "designator") || !strcmp(key, "refdes") || !strcmp(key, "reference") ||
        !strcmp(key, "位号")) h->column[REF] = col;
    else if (!strcmp(key, "footprint") || !strcmp(key, "package") || !strcmp(key, "封装")) h->column[PACKAGE] = col;
    else if (!strcmp(key, "midx") || !strcmp(key, "centerx") || !strcmp(key, "x") ||
             !strcmp(key, "中心x")) { h->column[X] = col; h->scale[0] = scale; }
    else if (!strcmp(key, "midy") || !strcmp(key, "centery") || !strcmp(key, "y") ||
             !strcmp(key, "中心y")) { h->column[Y] = col; h->scale[1] = scale; }
    else if (!strcmp(key, "layer") || !strcmp(key, "side") || !strcmp(key, "layername") ||
             !strcmp(key, "层") || !strcmp(key, "板面")) h->column[SIDE] = col;
    else if (!strcmp(key, "rotation") || !strcmp(key, "rotationdeg") || !strcmp(key, "angle") ||
             !strcmp(key, "旋转") || !strcmp(key, "角度")) h->column[ROTATION] = col;
}

static int col_index(span_t ref, int fallback)
{
    if (!ref.p) return fallback;
    int column = 0;
    for (const char *p = ref.p; p < ref.end && *p >= 'A' && *p <= 'Z'; ++p) {
        column = column * 26 + (*p - 'A' + 1);
        if (column > 16384) return -1;
    }
    return column - 1;
}

static bool parse_number(const char *text, bool position, double factor, double *result)
{
    char *end;
    errno = 0;
    double value = strtod(text, &end);
    if (end == text || errno || !isfinite(value)) return false;
    while (isspace((unsigned char)*end)) ++end;
    size_t len = strlen(end);
    while (len && isspace((unsigned char)end[len-1])) --len;
    if (len) {
        if (position && len == 2 && !strncasecmp(end, "mm", len)) factor = 1;
        else if (position && len == 3 && !strncasecmp(end, "mil", len)) factor = 0.0254;
        else if (position && ((len == 2 && !strncasecmp(end, "in", len)) ||
                             (len == 4 && !strncasecmp(end, "inch", len)))) factor = 25.4;
        else if (!position && ((len == 3 && !strncasecmp(end, "deg", len)) ||
                              (len == 2 && !memcmp(end, "°", len)))) factor = 1;
        else return false;
    }
    *result = value * factor;
    return isfinite(*result) && fabs(*result) <= 1000000.;
}

static int parse_side(const char *s)
{
    if (!strcasecmp(s, "Top") || !strcasecmp(s, "TopLayer") || !strcasecmp(s, "Top Layer") ||
        !strcasecmp(s, "T") || !strcmp(s, "顶层")) return PCB_TOP;
    if (!strcasecmp(s, "Bottom") || !strcasecmp(s, "BottomLayer") || !strcasecmp(s, "Bottom Layer") ||
        !strcasecmp(s, "B") || !strcmp(s, "底层")) return PCB_BOTTOM;
    return 0;
}

typedef struct { pcb_component_t *items; size_t count, capacity; } placements_t;

static const char *save(pcb_board_t *board, const char *s)
{
    if (!*s) return "";
    size_t n = strlen(s) + 1;
    char *result = pcb_alloc_string(board, n);
    return result ? memcpy(result, s, n) : NULL;
}

static bool add_placement(pcb_board_t *board, placements_t *rows, const header_t *header,
                          const char **value, char *error, size_t size)
{
    if (!*value[REF]) return true;
    pcb_component_t c = {0};
    c.layer = parse_side(value[SIDE]);
    double x, y;
    if (!c.layer || !parse_number(value[X], true, header->scale[0], &x) ||
        !parse_number(value[Y], true, header->scale[1], &y) ||
        (*value[ROTATION] && !parse_number(value[ROTATION], false, 1, &c.rotation))) {
        snprintf(error, size, "Invalid placement coordinates, side, or rotation for %.48s", value[REF]);
        return false;
    }
    c.origin = (pcb_point_t){ x / PCB_UNIT_MM, -y / PCB_UNIT_MM };
    if (rows->count == rows->capacity) {
        size_t cap = rows->capacity ? rows->capacity * 2 : 32;
        if (cap > 32768) { snprintf(error, size, "Too many placements"); return false; }
        pcb_component_t *items = realloc(rows->items, cap * sizeof(*items));
        if (!items) return false;
        rows->items = items; rows->capacity = cap;
    }
    c.reference = c.id = save(board, value[REF]);
    c.package = save(board, value[PACKAGE]);
    if (!c.reference || !c.package) return false;
    rows->items[rows->count++] = c;
    return true;
}

static bool read_sheet(pcb_board_t *board, span_t xml, const strings_t *table,
                       placements_t *placements, char *error, size_t size)
{
    bool found_header = false;
    header_t header = {0};
    element_t row;
    while (next_element(&xml, "row", &row)) {
        const char *value[FIELD_COUNT] = {"", "", "", "", "", ""};
        char *owned[FIELD_COUNT] = {0};
        if (!found_header) {
            for (size_t f = 0; f < FIELD_COUNT; ++f) header.column[f] = -1;
            header.scale[0] = header.scale[1] = 1;
        }
        int column = -1;
        bool ok = true;
        element_t cell;
        while (ok && next_element(&row.contents, "c", &cell)) {
            column = col_index(attribute(cell.attrs, "r"), column + 1);
            if (column < 0) { ok = false; break; }
            if (!found_header) {
                char *tmp = NULL;
                const char *v;
                ok = cell_value(cell, table, &tmp, &v);
                if (ok) identify_header(&header, column, v);
                free(tmp);
            } else {
                for (size_t f = 0; f < FIELD_COUNT; ++f) {
                    if (header.column[f] != column) continue;
                    free(owned[f]); owned[f] = NULL;
                    ok = cell_value(cell, table, &owned[f], &value[f]);
                    break;
                }
            }
        }
        if (ok && found_header) ok = add_placement(board, placements, &header, value, error, size);
        else if (ok) found_header = header.column[REF] >= 0 && header.column[X] >= 0 &&
                                    header.column[Y] >= 0 && header.column[SIDE] >= 0;
        for (size_t f = 0; f < FIELD_COUNT; ++f) free(owned[f]);
        if (!ok) return false;
    }
    return true;
}

static bool merge_placements(pcb_board_t *board, const placements_t *rows, char *error, size_t size)
{
    size_t capacity = board->component_count + rows->count;
    size_t graphic_count = board->graphic_count + rows->count;
    if (capacity < rows->count || capacity > SIZE_MAX / sizeof(pcb_component_t) ||
        graphic_count < rows->count || graphic_count > SIZE_MAX / sizeof(pcb_graphic_t)) return false;
    pcb_component_t *components = malloc(capacity * sizeof(*components));
    bool *updated = calloc(capacity, sizeof(*updated));
    pcb_graphic_t *labels = calloc(rows->count, sizeof(*labels));
    bool ok = false;
    if (!components || !updated || !labels) goto done;
    size_t count = board->component_count;
    if (count) memcpy(components, board->components, count * sizeof(*components));
    for (size_t i = 0; i < rows->count; ++i) {
        pcb_component_t c = rows->items[i];
        size_t index = 0;
        while (index < count && strcmp(components[index].reference, c.reference)) ++index;
        if (index < count && updated[index]) {
            snprintf(error, size, "Duplicate pick-and-place designator %.48s", c.reference);
            goto done;
        }
        if (index == count) ++count;
        else {
            c.id = components[index].id;
            if (!*c.package) c.package = components[index].package;
        }
        components[index] = c;
        updated[index] = true;
        labels[i] = (pcb_graphic_t){.kind=PCB_TEXT, .id=c.reference, .component=index,
            .net=PCB_NONE, .layer=c.layer == PCB_TOP ? 3 : 4,
            .data.text={.origin=c.origin, .height=1 / PCB_UNIT_MM, .type="P", .value=c.reference,
                        .path="", .mirror="", .display=""}};
    }
    pcb_graphic_t *graphics = realloc(board->graphics, graphic_count * sizeof(*graphics));
    if (!graphics) goto done;
    board->graphics = graphics;
    memcpy(graphics + board->graphic_count, labels, rows->count * sizeof(*labels));
    board->graphic_count = graphic_count;
    free(board->components);
    board->components = components;
    components = NULL;
    board->component_count = count;
    ok = true;
done:
    free(components); free(updated); free(labels);
    return ok;
}

bool pcb_placement_load(pcb_board_t *board, const char *xlsx_path, char *error, size_t size)
{
    char local_error[1];
    if (!error || !size) { error = local_error; size = sizeof(local_error); }
    error[0] = 0;
    pcb_zip_t *zip = pcb_zip_open(xlsx_path, error, size);
    if (!zip) return false;
    bool ok = false;
    strings_t table = {0};
    placements_t placements = {0};
    for (size_t i = 0; i < pcb_zip_count(zip); ++i) {
        if (strcmp(pcb_zip_name(zip, i), "xl/sharedStrings.xml")) continue;
        size_t length;
        unsigned char *data = (unsigned char *)pcb_zip_extract(zip, i, &length, error, size);
        if (!data) goto done;
        span_t xml = {(const char *)data, (const char *)data + length};
        bool valid = read_strings(xml, &table);
        free(data);
        if (!valid) goto done;
        break;
    }
    for (size_t i = 0; i < pcb_zip_count(zip); ++i) {
        const char *name = pcb_zip_name(zip, i);
        const char *prefix = "xl/worksheets/";
        size_t prefix_len = strlen(prefix), len = strlen(name);
        if (strncmp(name, prefix, prefix_len) || len < prefix_len + 5 ||
            strchr(name + prefix_len, '/') || strcmp(name + len - 4, ".xml")) continue;
        size_t length;
        unsigned char *data = (unsigned char *)pcb_zip_extract(zip, i, &length, error, size);
        if (!data) goto done;
        span_t xml = {(const char *)data, (const char *)data + length};
        bool valid = read_sheet(board, xml, &table, &placements, error, size);
        free(data);
        if (!valid) goto done;
    }
    if (!placements.count) {
        snprintf(error, size, "No placement rows with designator, X, Y and side in workbook");
        goto done;
    }
    ok = merge_placements(board, &placements, error, size);
done:
    if (!ok && !error[0]) snprintf(error, size, "Invalid or oversized placement worksheet");
    free(placements.items);
    free_strings(&table);
    pcb_zip_close(zip);
    return ok;
}
