#define _POSIX_C_SOURCE 200809L
#include "pcb_nav.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define NO_CURSOR UINT32_MAX

typedef struct {
    uint32_t cursor, undo_cursor;
    uint8_t started, undo;  /* undo = previous action + 1, or 0 */
} position_t;

struct pcb_nav {
    const pcb_board_t *board;
    uint32_t *order;        /* queue position -> original pad index */
    uint8_t *done;          /* indexed by original pad index */
    size_t count, completed;
    position_t pos;
    uint64_t fingerprint, generation;
    char *slot_path;
    size_t suffix;
    unsigned current_slot;
};

static void message(char *error, size_t size, const char *text)
{
    if (error && size) snprintf(error, size, "%s", text);
}

typedef struct {
    const pcb_component_t *component;
    const pcb_pad_t *pad;
    uint32_t index;
} sort_key_t;

static bool digit(char c) { return c >= '0' && c <= '9'; }

/* Compare numeric runs without converting arbitrary-length pin names to int. */
static int natural(const char *a, const char *b)
{
    while (*a && *b) {
        if (!digit(*a) || !digit(*b)) {
            if (*a != *b) return (unsigned char)*a - (unsigned char)*b;
            ++a;
            ++b;
            continue;
        }
        const char *end_a = a, *end_b = b;
        while (digit(*end_a)) ++end_a;
        while (digit(*end_b)) ++end_b;
        while (a < end_a && *a == '0') ++a;
        while (b < end_b && *b == '0') ++b;
        size_t len_a = (size_t)(end_a - a), len_b = (size_t)(end_b - b);
        if (len_a != len_b) return len_a < len_b ? -1 : 1;
        int cmp = memcmp(a, b, len_a);
        if (cmp) return cmp;
        a = end_a;
        b = end_b;
    }
    return (unsigned char)*a - (unsigned char)*b;
}

static int compare_pad(const void *left, const void *right)
{
    const sort_key_t *a = left, *b = right;
    if (a->component != b->component) {
        if (!a->component) return 1;
        if (!b->component) return -1;
        int ref = natural(a->component->reference, b->component->reference);
        if (ref) return ref;
        int id = natural(a->component->id, b->component->id);
        if (id) return id;
        return a->pad->component < b->pad->component ? -1 : 1;
    }
    int pin = natural(a->pad->pin, b->pad->pin);
    if (pin) return pin;
    int id = natural(a->pad->id, b->pad->id);
    if (id) return id;
    return (a->index > b->index) - (a->index < b->index);
}

static bool make_queue(pcb_nav_t *nav, const pcb_board_t *board)
{
    size_t n = board->pad_count;
    if (!n) return true;
    if (n >= NO_CURSOR || n > SIZE_MAX / sizeof(sort_key_t)) return false;
    sort_key_t *keys = malloc(n * sizeof(*keys));
    nav->order = malloc(n * sizeof(*nav->order));
    nav->done = calloc(n, 1);
    if (!keys || !nav->order || !nav->done) {
        free(keys);
        return false;
    }
    for (size_t i = 0; i < n; ++i) {
        const pcb_pad_t *pad = &board->pads[i];
        const pcb_component_t *comp = pad->component == PCB_NONE ? NULL : &board->components[pad->component];
        keys[i] = (sort_key_t){comp, pad, (uint32_t)i};
    }
    qsort(keys, n, sizeof(*keys), compare_pad);
    for (size_t i = 0; i < n; ++i) nav->order[i] = keys[i].index;
    free(keys);
    return true;
}

/* On-disk format is byte-defined and checked independently of host ABI. */
enum { HEADER_SIZE = 34 };

static void put_le(uint8_t *out, uint64_t value, size_t n)
{
    for (size_t i = 0; i < n; ++i) {
        out[i] = (uint8_t)value;
        value >>= 8;
    }
}

static uint64_t get_le(const uint8_t *in, size_t n)
{
    uint64_t value = 0;
    while (n) value = (value << 8) | in[--n];
    return value;
}

static uint32_t crc_update(uint32_t crc, const uint8_t *data, size_t n)
{
    for (size_t i = 0; i < n; ++i) {
        crc ^= data[i];
        for (int bit = 0; bit < 8; ++bit)
            crc = (crc >> 1) ^ ((crc & 1) ? UINT32_C(0xedb88320) : 0);
    }
    return crc;
}

static char *path_for(pcb_nav_t *nav, unsigned slot)
{
    nav->slot_path[nav->suffix] = (char)('0' + slot);
    return nav->slot_path;
}

static bool save(pcb_nav_t *nav, char *error, size_t size)
{
    if (!nav->slot_path) return true;
    if (nav->generation == UINT64_MAX) {
        message(error, size, "Progress sequence exhausted");
        return false;
    }
    unsigned slot = nav->current_slot ^ 1u;
    char *path = path_for(nav, slot);
    FILE *f = fopen(path, "wb");
    if (!f) {
        if (error && size) snprintf(error, size, "Cannot open progress: %s", strerror(errno));
        return false;
    }
    uint8_t header[HEADER_SIZE] = {'H','C','N','1'}, checksum[4];
    put_le(header + 4, nav->fingerprint, 8);
    put_le(header + 12, nav->generation + 1, 8);
    put_le(header + 20, nav->count, 4);
    put_le(header + 24, nav->pos.cursor, 4);
    put_le(header + 28, nav->pos.undo_cursor, 4);
    header[32] = nav->pos.started;
    header[33] = nav->pos.undo;
    uint32_t crc = crc_update(UINT32_MAX, header, sizeof(header));
    put_le(checksum, ~crc_update(crc, nav->done, nav->count), 4);
    bool ok = fwrite(header, 1, sizeof(header), f) == sizeof(header)
           && (!nav->count || fwrite(nav->done, 1, nav->count, f) == nav->count)
           && fwrite(checksum, 1, sizeof(checksum), f) == sizeof(checksum)
           && fflush(f) == 0 && fsync(fileno(f)) == 0;
    if (fclose(f) != 0) ok = false;
    if (!ok) {
        message(error, size, "Could not write PCB progress to storage");
        remove(path);
        return false;
    }
    ++nav->generation;
    nav->current_slot = slot;
    return true;
}

static bool valid_position(const pcb_nav_t *nav, position_t p, const uint8_t *done, size_t count)
{
    if (p.started > 1 || p.undo > PCB_NAV_SKIP + 1) return false;
    if (!p.started && (count || p.undo)) return false;
    bool active = p.started && count < nav->count;
    if (active) {
        if (p.cursor >= nav->count || done[nav->order[p.cursor]]) return false;
    } else if (p.cursor != NO_CURSOR) return false;
    if (!p.undo || p.undo == PCB_NAV_START + 1)
        return p.undo_cursor == NO_CURSOR && (!p.undo || count == 0);
    return p.undo_cursor < nav->count &&
           done[nav->order[p.undo_cursor]] == (p.undo == PCB_NAV_DONE + 1);
}

typedef enum { SLOT_OK, SLOT_DAMAGED, SLOT_IO_ERROR } slot_result_t;

static slot_result_t restore(pcb_nav_t *nav, unsigned slot, uint8_t *bits)
{
    FILE *f = fopen(path_for(nav, slot), "rb");
    if (!f) return errno == ENOENT ? SLOT_OK : SLOT_IO_ERROR;
    uint8_t header[HEADER_SIZE], checksum[4];
    slot_result_t result = SLOT_DAMAGED;
    if (fread(header, 1, sizeof(header), f) != sizeof(header) || memcmp(header, "HCN1", 4))
        goto close_file;
    if (get_le(header + 4, 8) != nav->fingerprint) {
        result = SLOT_OK; /* Different source revision. */
        goto close_file;
    }
    if (get_le(header + 20, 4) != nav->count ||
        (nav->count && fread(bits, 1, nav->count, f) != nav->count) ||
        fread(checksum, 1, 4, f) != 4 || fgetc(f) != EOF || ferror(f))
        goto close_file;
    uint32_t crc = crc_update(UINT32_MAX, header, sizeof(header));
    if (get_le(checksum, 4) != ~crc_update(crc, bits, nav->count)) goto close_file;
    position_t p = {(uint32_t)get_le(header + 24, 4), (uint32_t)get_le(header + 28, 4),
                    header[32], header[33]};
    size_t count = 0;
    for (size_t i = 0; i < nav->count; ++i) {
        if (bits[i] > 1) goto close_file;
        count += bits[i];
    }
    uint64_t seq = get_le(header + 12, 8);
    if (!seq || !valid_position(nav, p, bits, count)) goto close_file;
    if (seq > nav->generation) {
        if (nav->count) memcpy(nav->done, bits, nav->count);
        nav->pos = p;
        nav->generation = seq;
        nav->completed = count;
        nav->current_slot = slot;
    }
    result = SLOT_OK;
close_file:
    if (ferror(f)) result = SLOT_IO_ERROR;
    if (fclose(f) != 0) result = SLOT_IO_ERROR;
    return result;
}

pcb_nav_t *pcb_nav_open(const pcb_board_t *board, uint64_t fingerprint, const char *base,
                        char *error, size_t error_size)
{
    message(error, error_size, "");
    if (!board) {
        message(error, error_size, "Missing PCB");
        return NULL;
    }
    pcb_nav_t *nav = calloc(1, sizeof(*nav));
    if (!nav || !make_queue(nav, board)) goto no_memory;
    nav->board = board;
    nav->count = board->pad_count;
    nav->fingerprint = fingerprint;
    nav->current_slot = 1;
    nav->pos = (position_t){NO_CURSOR, NO_CURSOR, 0, 0};
    if (!base) return nav;
    size_t len = strlen(base);
    if (len > SIZE_MAX - 4) goto no_memory;
    nav->slot_path = malloc(len + 4);
    if (!nav->slot_path) goto no_memory;
    memcpy(nav->slot_path, base, len);
    memcpy(nav->slot_path + len, ".P0", 4);
    nav->suffix = len + 2;

    uint8_t *bits = nav->count ? malloc(nav->count) : NULL;
    if (nav->count && !bits) goto no_memory;
    slot_result_t a = restore(nav, 0, bits);
    slot_result_t b = restore(nav, 1, bits);
    free(bits);
    if (a == SLOT_IO_ERROR || b == SLOT_IO_ERROR) {
        message(error, error_size, "Cannot read PCB progress from storage");
        pcb_nav_free(nav);
        return NULL;
    }
    if (a == SLOT_DAMAGED || b == SLOT_DAMAGED)
        message(error, error_size, nav->generation ? "Recovered previous valid PCB progress"
                                                   : "Invalid PCB progress; starting from overview");
    return nav;
no_memory:
    message(error, error_size, "Not enough memory for PCB navigation");
    pcb_nav_free(nav);
    return NULL;
}

void pcb_nav_free(pcb_nav_t *nav)
{
    if (!nav) return;
    free(nav->order);
    free(nav->done);
    free(nav->slot_path);
    free(nav);
}

size_t pcb_nav_current(const pcb_nav_t *nav)
{
    return nav->pos.cursor == NO_CURSOR ? PCB_NONE : nav->order[nav->pos.cursor];
}

size_t pcb_nav_total(const pcb_nav_t *nav) { return nav->count; }
size_t pcb_nav_pad_at(const pcb_nav_t *nav, size_t position)
{
    return position < nav->count ? nav->order[position] : PCB_NONE;
}
size_t pcb_nav_completed(const pcb_nav_t *nav) { return nav->completed; }
bool pcb_nav_started(const pcb_nav_t *nav) { return nav->pos.started != 0; }
bool pcb_nav_can_undo(const pcb_nav_t *nav) { return nav->pos.undo != 0; }
bool pcb_nav_is_done(const pcb_nav_t *nav, size_t pad)
{
    return pad < nav->count && nav->done[pad] != 0;
}

static uint32_t next_pending(const pcb_nav_t *nav)
{
    if (nav->completed == nav->count) return NO_CURSOR;
    size_t cursor = nav->pos.cursor;
    do {
        if (++cursor == nav->count) cursor = 0;
    } while (nav->done[nav->order[cursor]]);
    return (uint32_t)cursor;
}

bool pcb_nav_reset(pcb_nav_t *nav, size_t component, char *error, size_t size)
{
    message(error, size, "");
    size_t first = 0, end = nav->count;
    position_t pos = {NO_CURSOR, NO_CURSOR, 0, 0};
    if (component != PCB_NONE) {
        /* The navigation queue keeps all pins of a component together. */
        const pcb_pad_t *pads = nav->board->pads;
        while (first < nav->count && pads[nav->order[first]].component != component) ++first;
        if (first == nav->count) {
            message(error, size, "Component has no solderable pads");
            return false;
        }
        end = first + 1;
        while (end < nav->count && pads[nav->order[end]].component == component) ++end;
        pos.cursor = (uint32_t)first;
        pos.started = 1;
    }

    /* Stage all changed bits so a failed snapshot preserves both progress and Undo. */
    pcb_nav_t next = *nav;
    next.pos = pos;
    next.done = nav->count ? malloc(nav->count) : NULL;
    if (nav->count && !next.done) {
        message(error, size, "Not enough memory to reset PCB progress");
        return false;
    }
    if (nav->count) memcpy(next.done, nav->done, nav->count);
    for (size_t i = first; i < end; ++i) {
        size_t pad = nav->order[i];
        next.completed -= next.done[pad];
        next.done[pad] = 0;
    }
    if (!save(&next, error, size)) {
        free(next.done);
        return false;
    }
    free(nav->done);
    *nav = next;
    return true;
}

bool pcb_nav_apply(pcb_nav_t *nav, pcb_nav_action_t action, char *error, size_t size)
{
    message(error, size, "");
    position_t before = nav->pos;
    size_t previous_count = nav->completed;
    size_t changed = PCB_NONE;
    switch (action) {
    case PCB_NAV_START:
        if (!nav->count || before.started) goto unavailable;
        nav->pos.started = 1;
        nav->pos.cursor = 0;
        break;
    case PCB_NAV_DONE:
    case PCB_NAV_SKIP:
        if (before.cursor == NO_CURSOR) goto unavailable;
        if (action == PCB_NAV_DONE) {
            changed = nav->order[before.cursor];
            nav->done[changed] = 1;
            ++nav->completed;
        }
        nav->pos.cursor = next_pending(nav);
        break;
    case PCB_NAV_UNDO:
        if (!before.undo) goto unavailable;
        if (before.undo == PCB_NAV_DONE + 1) {
            changed = nav->order[before.undo_cursor];
            nav->done[changed] = 0;
            --nav->completed;
        }
        nav->pos.started = before.undo != PCB_NAV_START + 1;
        nav->pos.cursor = before.undo_cursor;
        break;
    default:
        goto unavailable;
    }
    nav->pos.undo_cursor = action == PCB_NAV_UNDO ? NO_CURSOR : before.cursor;
    nav->pos.undo = action == PCB_NAV_UNDO ? 0 : (uint8_t)(action + 1);
    if (save(nav, error, size)) return true;
    if (changed != PCB_NONE) nav->done[changed] ^= 1;
    nav->completed = previous_count;
    nav->pos = before;
    return false;
unavailable:
    message(error, size, "Navigation action unavailable");
    return false;
}
