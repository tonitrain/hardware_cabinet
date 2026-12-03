#include "pcb_json.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define RECORD_LIMIT (2u * 1024u * 1024u)
#define NESTING_LIMIT 32

typedef struct {
    FILE *file;
    const unsigned char *memory;
    size_t length;
    int current;
    size_t offset;
    char *error;
    size_t error_size;
    pcb_json_record_fn shape;
    pcb_json_record_fn layer;
    void *ctx;
    bool saw_head;
    bool saw_type;
    bool saw_shapes;
    bool saw_layers;
} reader_t;

typedef struct {
    char *data;
    size_t length;
    size_t capacity;
    bool is_record;
    bool truncated;
} string_t;

static bool fail(reader_t *r, const char *message)
{
    if (r->error && r->error_size) {
        snprintf(r->error, r->error_size, "JSON byte %zu: %s", r->offset,
                 r->file && ferror(r->file) ? "file read error" : message);
    }
    return false;
}

static void advance(reader_t *r)
{
    if (r->file) r->current = fgetc(r->file);
    else r->current = r->offset < r->length ? r->memory[r->offset] : EOF;
    ++r->offset;
}

static void whitespace(reader_t *r)
{
    while (r->current == ' ' || r->current == '\t' || r->current == '\r' || r->current == '\n') {
        advance(r);
    }
}

static bool consume(reader_t *r, int expected, const char *message)
{
    if (r->current != expected) return fail(r, message);
    advance(r);
    return true;
}

static bool hex4(reader_t *r, uint32_t *value)
{
    *value = 0;
    for (int i = 0; i < 4; ++i) {
        int c = r->current;
        unsigned digit;
        if (c >= '0' && c <= '9') digit = (unsigned)(c - '0');
        else if (c >= 'A' && c <= 'F') digit = (unsigned)(c - 'A') + 10;
        else if (c >= 'a' && c <= 'f') digit = (unsigned)(c - 'a') + 10;
        else return fail(r, "invalid Unicode escape");
        *value = (*value << 4) | digit;
        advance(r);
    }
    return true;
}

static bool escaped_codepoint(reader_t *r, uint32_t *value)
{
    advance(r); /* backslash */
    int c = r->current;
    if (c == EOF) return fail(r, "truncated escape");
    advance(r);
    switch (c) {
    case '"': case '/': case '\\': *value = (uint32_t)c; return true;
    case 'b': *value = '\b'; return true;
    case 'f': *value = '\f'; return true;
    case 'n': *value = '\n'; return true;
    case 'r': *value = '\r'; return true;
    case 't': *value = '\t'; return true;
    case 'u': break;
    default: return fail(r, "invalid escape");
    }
    if (!hex4(r, value)) return false;
    if (*value < 0xd800 || *value > 0xdfff) return true;
    if (*value >= 0xdc00) return fail(r, "unexpected low surrogate");
    uint32_t low;
    if (!consume(r, '\\', "missing low surrogate") ||
        !consume(r, 'u', "missing low surrogate") || !hex4(r, &low)) return false;
    if (low < 0xdc00 || low > 0xdfff) return fail(r, "invalid low surrogate");
    *value = 0x10000 + ((*value - 0xd800) << 10) + (low - 0xdc00);
    return true;
}

static bool utf8_codepoint(reader_t *r, uint32_t *value)
{
    int c = r->current;
    if (c < 0x20) return fail(r, "truncated string or unescaped control character");
    advance(r);
    if (c < 0x80) {
        *value = (uint32_t)c;
        return true;
    }

    int count;
    uint32_t min;
    if (c >= 0xc2 && c <= 0xdf) {
        count = 1; min = 0x80; *value = (uint32_t)c & 31;
    } else if (c >= 0xe0 && c <= 0xef) {
        count = 2; min = 0x800; *value = (uint32_t)c & 15;
    } else if (c >= 0xf0 && c <= 0xf4) {
        count = 3; min = 0x10000; *value = (uint32_t)c & 7;
    } else {
        return fail(r, "invalid UTF-8 lead byte");
    }
    while (count--) {
        c = r->current;
        if (c < 0x80 || c > 0xbf) return fail(r, "invalid UTF-8 continuation");
        *value = (*value << 6) | ((unsigned)c & 63);
        advance(r);
    }
    if (*value < min || *value > 0x10ffff || (*value >= 0xd800 && *value <= 0xdfff)) {
        return fail(r, "invalid UTF-8 code point");
    }
    return true;
}

/* A short fixed buffer classifies keys and header prefixes. */
static bool append(reader_t *r, string_t *s, const unsigned char *bytes, size_t count)
{
    if (!s || s->truncated) return true;
    size_t needed = s->length + count + 1;
    if (needed > s->capacity) {
        if (!s->is_record) {
            s->truncated = true;
            return true;
        }
        if (needed > RECORD_LIMIT + 1) return fail(r, "record exceeds 2 MiB limit");
        size_t capacity = s->capacity ? s->capacity * 2 : 256;
        if (capacity > RECORD_LIMIT + 1) capacity = RECORD_LIMIT + 1;
        char *data = realloc(s->data, capacity);
        if (!data) return fail(r, "out of memory reading record");
        s->data = data;
        s->capacity = capacity;
    }
    if (count) memcpy(s->data + s->length, bytes, count);
    s->length += count;
    s->data[s->length] = '\0';
    return true;
}

static bool append_codepoint(reader_t *r, string_t *s, uint32_t value)
{
    if (!s) return true;
    if (s->is_record && !value) return fail(r, "NUL in record string");
    unsigned char bytes[4];
    size_t count = 1;
    if (value < 0x80) bytes[0] = (unsigned char)value;
    else {
        unsigned char prefix;
        if (value < 0x800) { count = 2; prefix = 0xc0; }
        else if (value < 0x10000) { count = 3; prefix = 0xe0; }
        else { count = 4; prefix = 0xf0; }
        for (size_t i = count - 1; i > 0; --i) {
            bytes[i] = 0x80 | (value & 63);
            value >>= 6;
        }
        bytes[0] = prefix | (unsigned char)value;
    }
    return append(r, s, bytes, count);
}

static bool string_codepoint(reader_t *r, uint32_t *cp)
{
    return r->current == '\\' ? escaped_codepoint(r, cp) : utf8_codepoint(r, cp);
}

static bool read_string_tail(reader_t *r, string_t *s)
{
    while (r->current != '"') {
        uint32_t cp;
        if (!string_codepoint(r, &cp) || !append_codepoint(r, s, cp)) return false;
    }
    advance(r);
    return true;
}

static bool start_string(reader_t *r, string_t *s)
{
    if (!consume(r, '"', "expected string")) return false;
    if (!s) return true;
    s->length = 0;
    s->truncated = false;
    return append(r, s, NULL, 0);
}

static bool read_string(reader_t *r, string_t *s)
{
    return start_string(r, s) && read_string_tail(r, s);
}

/* A top-level via never reaches the geometry decoder. Keep just enough
 * decoded bytes to identify its type, including escaped JSON characters. */
static bool read_shape_string(reader_t *r, string_t *record, bool *skip)
{
    if (!start_string(r, record)) return false;
    const char prefix[] = "VIA~";
    for (size_t i = 0; i < sizeof(prefix) - 1 && r->current != '"'; ++i) {
        uint32_t cp;
        if (!string_codepoint(r, &cp) || !append_codepoint(r, record, cp)) return false;
        if (cp != (unsigned char)prefix[i]) return read_string_tail(r, record);
    }
    *skip = record->length >= 3;
    return read_string_tail(r, *skip ? NULL : record);
}

static bool equals(const string_t *s, const char *literal)
{
    size_t n = strlen(literal);
    return !s->truncated && s->length == n && memcmp(s->data, literal, n) == 0;
}

static bool digit(int c)
{
    return c >= '0' && c <= '9';
}

static bool read_number(reader_t *r)
{
    if (r->current == '-') advance(r);
    if (r->current == '0') advance(r);
    else {
        if (!digit(r->current)) return fail(r, "expected number");
        do { advance(r); } while (digit(r->current));
    }
    if (r->current == '.') {
        advance(r);
        if (!digit(r->current)) return fail(r, "missing fractional digits");
        do { advance(r); } while (digit(r->current));
    }
    if (r->current == 'e' || r->current == 'E') {
        advance(r);
        if (r->current == '+' || r->current == '-') advance(r);
        if (!digit(r->current)) return fail(r, "missing exponent");
        do { advance(r); } while (digit(r->current));
    }
    return true;
}

static bool read_literal(reader_t *r, const char *literal)
{
    for (; *literal; ++literal) {
        if (!consume(r, *literal, "invalid literal")) return false;
    }
    return true;
}

static bool read_key(reader_t *r, string_t *key)
{
    whitespace(r);
    if (!read_string(r, key)) return false;
    whitespace(r);
    if (!consume(r, ':', "expected colon after object key")) return false;
    whitespace(r);
    return true;
}

/* Iterative traversal keeps unknown metadata off the MCU call stack. */
static bool skip_value(reader_t *r)
{
    char closing[NESTING_LIMIT];
    size_t depth = 0;
    for (;;) {
        int c = r->current;
        if (c == '{' || c == '[') {
            if (depth == NESTING_LIMIT) return fail(r, "metadata nesting limit exceeded");
            char close = c == '{' ? '}' : ']';
            advance(r);
            whitespace(r);
            if (r->current != close) {
                closing[depth++] = close;
                if (close == '}' && !read_key(r, NULL)) return false;
                continue;
            }
            advance(r);
        } else if (c == '"') {
            if (!read_string(r, NULL)) return false;
        } else if (c == 't' || c == 'f' || c == 'n') {
            const char *literal = c == 't' ? "true" : (c == 'f' ? "false" : "null");
            if (!read_literal(r, literal)) return false;
        } else if (!read_number(r)) return false;

        while (depth) {
            whitespace(r);
            char close = closing[depth - 1];
            if (r->current != close) {
                if (!consume(r, ',', "expected comma or end of container")) return false;
                whitespace(r);
                if (close == '}' && !read_key(r, NULL)) return false;
                break;
            }
            advance(r);
            --depth;
        }
        if (!depth) return true;
    }
}

static bool read_records(reader_t *r, pcb_json_record_fn decode, bool shapes)
{
    if (!consume(r, '[', "expected record array")) return false;
    whitespace(r);
    if (r->current == ']') {
        advance(r);
        return true;
    }
    string_t record = { .is_record = true };
    bool ok = false;
    for (size_t index = 1; ; ++index) {
        bool skip = false;
        bool read = shapes ? read_shape_string(r, &record, &skip) : read_string(r, &record);
        if (!read) break;
        if (!skip && decode && decode(record.data, index, r->ctx)) {
            if (r->error && r->error_size && !r->error[0]) {
                snprintf(r->error, r->error_size, "%s %zu rejected by decoder", shapes ? "shape" : "layer", index);
            }
            break;
        }
        whitespace(r);
        if (r->current == ']') {
            advance(r);
            ok = true;
            break;
        }
        if (!consume(r, ',', "expected comma between records")) break;
        whitespace(r);
    }
    free(record.data);
    return ok;
}

static bool read_type(reader_t *r)
{
    if (r->current == '3') {
        advance(r);
        return true; /* the object parser also checks the token boundary */
    }
    if (r->current == '"') {
        char text[2];
        string_t type = { .data = text, .capacity = sizeof(text) };
        if (!read_string(r, &type)) return false;
        if (equals(&type, "3")) return true;
    }
    return fail(r, "expected EasyEDA Standard PCB head.docType 3");
}

static bool read_legacy_head(reader_t *r)
{
    char prefix[3];
    string_t head = { .data = prefix, .capacity = sizeof(prefix) };
    if (!read_string(r, &head)) return false;
    if (head.length != 2 || memcmp(prefix, "3~", 2))
        return fail(r, "expected EasyEDA Standard PCB head beginning with 3~");
    return true;
}

static bool read_object(reader_t *r, bool head)
{
    if (!consume(r, '{', "expected EasyEDA Standard JSON object")) return false;
    whitespace(r);
    if (r->current != '}') {
        for (;;) {
            char text[16];
            string_t key = { .data = text, .capacity = sizeof(text) };
            if (!read_key(r, &key)) return false;
            if (!head && equals(&key, "head")) {
                if (r->saw_head) return fail(r, "duplicate head");
                r->saw_head = true;
                if (r->current == '"') {
                    if (!read_legacy_head(r)) return false;
                } else {
                    if (!read_object(r, true)) return false;
                    if (!r->saw_type) return fail(r, "missing PCB head.docType");
                }
            } else if (head && equals(&key, "docType")) {
                if (r->saw_type) return fail(r, "duplicate head.docType");
                r->saw_type = true;
                if (!read_type(r)) return false;
            } else if (!head && equals(&key, "shape")) {
                if (r->saw_shapes) return fail(r, "duplicate shape array");
                r->saw_shapes = true;
                if (!read_records(r, r->shape, true)) return false;
            } else if (!head && equals(&key, "layers")) {
                if (r->saw_layers) return fail(r, "duplicate layers array");
                r->saw_layers = true;
                if (!read_records(r, r->layer, false)) return false;
            } else if (!skip_value(r)) return false;

            whitespace(r);
            if (r->current == '}') break;
            if (!consume(r, ',', "expected comma between object members")) return false;
        }
    }
    advance(r);
    return true;
}

int pcb_json_read(FILE *file, pcb_json_record_fn shape, pcb_json_record_fn layer,
                  void *ctx, char *error, size_t error_size)
{
    if (error && error_size) error[0] = '\0';
    if (!file || !shape) {
        if (error && error_size) snprintf(error, error_size, "invalid parser arguments");
        return -1;
    }
    reader_t reader = {
        .file = file, .current = fgetc(file), .error = error, .error_size = error_size,
        .shape = shape, .layer = layer, .ctx = ctx
    };
    reader_t *r = &reader;
    if (r->current == 0xef) {
        advance(r);
        if (!consume(r, 0xbb, "invalid UTF-8 BOM") || !consume(r, 0xbf, "invalid UTF-8 BOM")) return -1;
    }
    whitespace(r);
    if (!read_object(r, false)) return -1;
    whitespace(r);
    if (r->current != EOF || ferror(file)) {
        fail(r, "trailing data after PCB document");
        return -1;
    }
    if (!r->saw_head || !r->saw_shapes) {
        fail(r, "expected EasyEDA Standard PCB with head and shape fields");
        return -1;
    }
    return 0;
}

/* Views point into a decompressed metadata file. A caller can visit table
 * columns before the rows even when their object keys occur in reverse order. */
static reader_t from_view(pcb_json_span_t span)
{
    reader_t reader = {.memory = (const unsigned char *)span.data, .length = span.size};
    advance(&reader);
    whitespace(&reader);
    return reader;
}

static bool value_span(reader_t *r, pcb_json_span_t *value)
{
    size_t first = r->offset - 1;
    if (!skip_value(r)) return false;
    *value = (pcb_json_span_t){(const char *)r->memory + first, r->offset - 1 - first};
    whitespace(r);
    return true;
}

bool pcb_json_members(pcb_json_span_t object, const char *const names[], pcb_json_span_t values[], size_t count)
{
    reader_t r = from_view(object);
    if (!consume(&r, '{', "expected object")) return false;
    whitespace(&r);
    while (r.current != '}') {
        char key_data[96];
        string_t key = {.data = key_data, .capacity = sizeof(key_data)};
        pcb_json_span_t value;
        if (!read_key(&r, &key) || !value_span(&r, &value)) return false;
        for (size_t i = 0; i < count; ++i) {
            if (!equals(&key, names[i])) continue;
            if (values[i].data) return false;
            values[i] = value;
        }
        if (r.current == '}') break;
        if (!consume(&r, ',', "expected comma")) return false;
        whitespace(&r);
        if (r.current == '}') return false;
    }
    advance(&r);
    whitespace(&r);
    return r.current == EOF;
}

bool pcb_json_each(pcb_json_span_t array, bool (*visit)(pcb_json_span_t, void *), void *ctx)
{
    reader_t r = from_view(array);
    if (!consume(&r, '[', "expected array")) return false;
    whitespace(&r);
    while (r.current != ']') {
        pcb_json_span_t item;
        if (!value_span(&r, &item) || !visit(item, ctx)) return false;
        if (r.current == ']') break;
        if (!consume(&r, ',', "expected comma")) return false;
        whitespace(&r);
        if (r.current == ']') return false;
    }
    advance(&r);
    whitespace(&r);
    return r.current == EOF;
}

bool pcb_json_text(pcb_json_span_t value, char *out, size_t size)
{
    reader_t r = from_view(value);
    string_t text = {.data = out, .capacity = size};
    return size && read_string(&r, &text) && !text.truncated && r.current == EOF &&
           !memchr(out, 0, text.length);
}
