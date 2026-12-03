#include "pcb_store.h"
#include "pcb_private.h"
#include "pcb_gerber.h"
#include "pcb_placement.h"
#include "pcb_probe.h"
#include <errno.h>
#include <inttypes.h>
#include <limits.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

/* The little-endian payload contains scalars and length-prefixed strings,
 * never pointers or structure padding. Bump the magic when semantics change. */
#define CACHE_MAGIC "PCBC0003"
#define HASH_SEED UINT64_C(14695981039346656037)

static uint64_t hash_bytes(uint64_t h, const void *data, size_t n)
{
    const unsigned char *p = data;
    for (size_t i = 0; i < n; ++i) h = (h ^ p[i]) * UINT64_C(1099511628211);
    return h;
}

typedef struct {
    FILE *file;
    bool reading, ok;
    uint64_t left, hash;
    pcb_board_t *board;
} codec_t;

static void field(codec_t *c, void *bytes, size_t n)
{
    if (!c->ok) return;
    if (c->reading) {
        if (n > c->left || fread(bytes, 1, n, c->file) != n) { c->ok = false; return; }
        c->left -= n;
    } else if (fwrite(bytes, 1, n, c->file) != n) {
        c->ok = false;
        return;
    }
    c->hash = hash_bytes(c->hash, bytes, n);
}

static uint64_t integer(codec_t *c, uint64_t value, unsigned width)
{
    unsigned char bytes[8] = {0};
    if (!c->reading)
        for (unsigned i = 0; i < width; ++i) bytes[i] = (unsigned char)(value >> (8*i));
    field(c, bytes, width);
    if (c->reading) {
        value = 0;
        for (unsigned i = 0; i < width; ++i) value |= (uint64_t)bytes[i] << (8*i);
    }
    return value;
}

static void number(codec_t *c, double *v)
{
    _Static_assert(sizeof(double) == sizeof(uint64_t), "cache requires binary64 doubles");
    uint64_t bits = 0;
    if (!c->reading) memcpy(&bits, v, sizeof(bits));
    bits = integer(c, bits, 8);
    if (c->reading) {
        memcpy(v, &bits, sizeof(bits));
        if (!isfinite(*v)) c->ok = false;
    }
}

static void point(codec_t *c, pcb_point_t *p) { number(c, &p->x); number(c, &p->y); }

static void *array(codec_t *c, void *items, size_t *count, size_t item_size, size_t min_encoded)
{
    uint64_t n = integer(c, *count, 8);
    if (!c->reading) return items;
    *count = 0;
    if (!c->ok || !n) return NULL;
    if (n > c->left / min_encoded || n > SIZE_MAX / item_size) { c->ok = false; return NULL; }
    items = calloc((size_t)n, item_size);
    if (!items) { c->ok = false; return NULL; }
    *count = (size_t)n;
    return items;
}

static void points(codec_t *c, pcb_points_t *p)
{
    p->items = array(c, p->items, &p->count, sizeof(*p->items), 16);
    for (size_t i = 0; i < p->count && c->ok; ++i) point(c, p->items+i);
}

static void string(codec_t *c, const char **s)
{
    size_t n = c->reading ? 0 : strlen(*s);
    uint64_t len = integer(c, n, 4);
    if (c->reading) {
        if (!c->ok || len > c->left || len > 2u*1024u*1024u) { c->ok = false; return; }
        if (!len) { *s = ""; return; }
        char *buf = pcb_alloc_string(c->board, (size_t)len + 1);
        if (!buf) { c->ok = false; return; }
        field(c, buf, (size_t)len);
        buf[len] = 0;
        if (c->ok && memchr(buf, 0, (size_t)len)) c->ok = false;
        *s = buf;
    } else {
        field(c, (void *)*s, n);
    }
}

static void layer(codec_t *c, int *id)
{
    uint64_t n = integer(c, (uint32_t)*id, 4);
    if (c->reading) {
        if (!n || n > INT_MAX) c->ok = false;
        else *id = (int)n;
    }
}

static void index_field(codec_t *c, size_t *index, size_t limit)
{
    uint64_t n = integer(c, *index == PCB_NONE ? UINT64_MAX : *index, 8);
    if (c->reading) {
        if (n != UINT64_MAX && n >= limit) c->ok = false;
        *index = n == UINT64_MAX ? PCB_NONE : (size_t)n;
    }
}

static void owner_net(codec_t *c, size_t *owner, size_t *net)
{
    index_field(c, owner, c->board->component_count);
    index_field(c, net, c->board->net_count);
}

static void graphic(codec_t *c, pcb_graphic_t *g)
{
    unsigned k = (unsigned)integer(c, g->kind, 1);
    if (k > PCB_COPPERAREA) { c->ok = false; return; }
    g->kind = (pcb_graphic_kind_t)k;
    string(c, &g->id); owner_net(c, &g->component, &g->net); layer(c, &g->layer);
    switch (g->kind) {
    case PCB_TRACK:
        number(c, &g->data.track.width); points(c, &g->data.track.points);
        break;
    case PCB_ARC:
        number(c, &g->data.arc.width); point(c, &g->data.arc.start); point(c, &g->data.arc.end);
        point(c, &g->data.arc.radii); number(c, &g->data.arc.axis_rotation);
        g->data.arc.large_arc = (int)integer(c, g->data.arc.large_arc, 1);
        g->data.arc.sweep = (int)integer(c, g->data.arc.sweep, 1);
        string(c, &g->data.arc.path);
        break;
    case PCB_CIRCLE:
        point(c, &g->data.circle.center); number(c, &g->data.circle.radius); number(c, &g->data.circle.width);
        break;
    case PCB_RECT:
        point(c, &g->data.rect.origin); number(c, &g->data.rect.width); number(c, &g->data.rect.height);
        number(c, &g->data.rect.stroke); string(c, &g->data.rect.fill);
        break;
    case PCB_HOLE:
        point(c, &g->data.hole.center); number(c, &g->data.hole.radius);
        break;
    case PCB_TEXT:
        point(c, &g->data.text.origin); number(c, &g->data.text.height); number(c, &g->data.text.stroke);
        number(c, &g->data.text.rotation); string(c, &g->data.text.type); string(c, &g->data.text.value);
        string(c, &g->data.text.path); string(c, &g->data.text.mirror); string(c, &g->data.text.display);
        break;
    case PCB_SOLIDREGION: case PCB_COPPERAREA:
        string(c, &g->data.region.outline); string(c, &g->data.region.type); string(c, &g->data.region.fill_contours);
        break;
    }
}

static void board_payload(codec_t *c)
{
    pcb_board_t *b = c->board;
    b->layers = array(c, b->layers, &b->layer_count, sizeof(*b->layers), 8);
    for (size_t i = 0; i < b->layer_count && c->ok; ++i) {
        layer(c, &b->layers[i].id); string(c, &b->layers[i].name);
    }
    b->nets = array(c, b->nets, &b->net_count, sizeof(*b->nets), 4);
    for (size_t i = 0; i < b->net_count && c->ok; ++i) string(c, &b->nets[i]);
    b->components = array(c, b->components, &b->component_count, sizeof(*b->components), 40);
    for (size_t i = 0; i < b->component_count && c->ok; ++i) {
        pcb_component_t *p = b->components+i;
        string(c, &p->id); string(c, &p->reference); string(c, &p->package);
        point(c, &p->origin); number(c, &p->rotation); layer(c, &p->layer);
    }
    b->pads = array(c, b->pads, &b->pad_count, sizeof(*b->pads), 105);
    for (size_t i = 0; i < b->pad_count && c->ok; ++i) {
        pcb_pad_t *p = b->pads+i;
        string(c, &p->id); string(c, &p->pin); string(c, &p->shape);
        owner_net(c, &p->component, &p->net); layer(c, &p->layer); point(c, &p->center);
        number(c, &p->width); number(c, &p->height); number(c, &p->rotation);
        number(c, &p->hole_radius); number(c, &p->slot_length);
        points(c, &p->outline); points(c, &p->slot); p->plated = (char)integer(c, p->plated, 1);
    }
    b->graphics = array(c, b->graphics, &b->graphic_count, sizeof(*b->graphics), 25);
    for (size_t i = 0; i < b->graphic_count && c->ok; ++i) graphic(c, b->graphics+i);
    uint64_t n = integer(c, b->skipped_shapes, 8);
    if (n > SIZE_MAX) c->ok = false;
    else b->skipped_shapes = (size_t)n;
}

static pcb_board_t *read_cache(const char *path, uint64_t version)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    long length = fseek(f, 0, SEEK_END) == 0 ? ftell(f) : -1;
    rewind(f);
    char magic[8];
    codec_t c = { .file=f, .reading=true, .ok=length >= 24, .left=length >= 24 ? (uint64_t)length : 0,
                  .hash=HASH_SEED };
    field(&c, magic, sizeof(magic));
    if (c.ok && !memcmp(magic, CACHE_MAGIC, 8) && integer(&c, 0, 8) == version) {
        c.board = pcb_alloc_board();
        if (c.board) {
            board_payload(&c);
            uint64_t checksum = c.hash;
            uint64_t stored = integer(&c, 0, 8);
            if (!c.ok || c.left || checksum != stored) { pcb_free(c.board); c.board = NULL; }
        }
    }
    fclose(f);
    return c.board;
}

/* The cache is disposable. Publish a complete temporary file only. */
static bool write_cache(pcb_board_t *board, const char *path, const char *tmp, uint64_t version)
{
    FILE *f = fopen(tmp, "wb");
    if (!f) return false;
    codec_t c = { .file=f, .board=board, .ok=true, .hash=HASH_SEED };
    char magic[] = CACHE_MAGIC;
    field(&c, magic, 8); integer(&c, version, 8);
    board_payload(&c); integer(&c, c.hash, 8);
    bool ok = c.ok && fflush(f) == 0;
    if (fclose(f) != 0) ok = false;
    if (ok) {
        /* FatFs cannot replace a destination that already exists. */
        if (remove(path) != 0 && errno != ENOENT) ok = false;
        if (ok) ok = rename(tmp, path) == 0;
    }
    if (!ok) remove(tmp);
    return ok;
}

static bool fingerprint_file(FILE *file, uint64_t *hash)
{
    unsigned char block[1024];
    size_t n;
    *hash = HASH_SEED;
    while ((n = fread(block, 1, sizeof(block), file)) > 0)
        *hash = hash_bytes(*hash, block, n);
    return !ferror(file);
}

static bool zip_path(const char *path)
{
    const char *ext = strrchr(path, '.');
    return ext && !strcasecmp(ext, ".zip");
}

/* EasyEDA exports Gerber_<board>_YYYY-MM-DD.zip and
 * PickAndPlace_<board>_YYYY_MM_DD.xlsx beside each other. Preserve board
 * names verbatim, including hyphens, and never pair unrelated revisions. */
static char *placement_path(const char *path)
{
    const char *base = strrchr(path, '/');
    base = base ? base + 1 : path;
    if (strncasecmp(base, "Gerber_", 7)) return NULL;
    size_t n = strlen(path), dirlen = (size_t)(base-path);
    if (n < dirlen + 12) return NULL;
    char *mate = malloc(n + 16);
    if (!mate) return NULL;
    snprintf(mate, n+16, "%.*sPickAndPlace_%.*s.xlsx", (int)dirlen, path,
             (int)(strlen(base)-11), base+7);
    size_t len = strlen(mate);
    if (len >= 16) {
        char *date = mate + len - 15;
        bool dated = date[-1] == '_';
        for (size_t i = 0; dated && i < 10; ++i) {
            if (i == 4 || i == 7) dated = date[i] == '-';
            else dated = date[i] >= '0' && date[i] <= '9';
        }
        if (dated) date[4] = date[7] = '_';
    }
    return mate;
}

static bool import_fingerprint(FILE *source, const char *mate, bool gerber,
                               uint64_t *hash, bool *has_mate)
{
    uint64_t main_hash;
    if (fseek(source, 0, SEEK_SET) || !fingerprint_file(source, &main_hash) ||
        fseek(source, 0, SEEK_SET)) return false;
    *hash = main_hash;
    *has_mate = false;
    if (!gerber) return true;
    /* Version both manufacturing imports and their progress independently
     * of the archive alone. Pad identity can depend on the companion. */
    *hash = hash_bytes(main_hash, "Gerber importer 1", 17);
    if (!mate) return true;
    FILE *f = fopen(mate, "rb");
    if (!f) return errno == ENOENT;
    uint64_t companion_hash;
    bool ok = fingerprint_file(f, &companion_hash);
    fclose(f);
    if (!ok) return false;
    for (unsigned i = 0; i < 8; ++i) {
        unsigned char byte = (unsigned char)(companion_hash >> (8*i));
        *hash = hash_bytes(*hash, &byte, 1);
    }
    *has_mate = true;
    return true;
}

void pcb_file_close(pcb_file_t *result)
{
    pcb_free(result->board); free(result->base);
    *result = (pcb_file_t){0};
}

bool pcb_file_load(pcb_file_t *r, const char *path, const char *dir, char *error, size_t size)
{
    *r = (pcb_file_t){0};
    FILE *f = fopen(path, "rb");
    if (!f) { snprintf(error, size, "%s: %s", path, strerror(errno)); return false; }
    uint64_t fingerprint = 0;
    bool gerber = zip_path(path), has_mate;
    r->gerber = gerber;
    char *mate = gerber ? placement_path(path) : NULL;
    bool valid_source = import_fingerprint(f, mate, gerber, &fingerprint, &has_mate);
    r->version = fingerprint;
    if (!valid_source) {
        snprintf(error, size, "Cannot read %s or its placement workbook", path); free(mate); fclose(f); return false;
    }
    /* Split the 64-bit fingerprint into two 8.3-compatible components. */
    size_t cap = strlen(dir) + 48;
    char *folder = malloc(cap), *base = malloc(cap), *cache = malloc(cap), *tmp = malloc(cap);
    if (!folder || !base || !cache || !tmp) {
        free(mate); free(folder); free(base); free(cache); free(tmp); fclose(f);
        snprintf(error, size, "Out of memory opening board"); return false;
    }
    snprintf(folder, cap, "%s/PCBDATA", dir);
    bool writable = mkdir(folder, 0777) == 0 || errno == EEXIST;
    snprintf(folder, cap, "%s/PCBDATA/%08" PRIX32, dir, (uint32_t)(r->version >> 32));
    writable = writable && (mkdir(folder, 0777) == 0 || errno == EEXIST);
    snprintf(base, cap, "%s/%08" PRIX32, folder, (uint32_t)r->version);
    snprintf(cache, cap, "%s.BIN", base);
    snprintf(tmp, cap, "%s.TMP", base);
    r->base = base;
    r->board = read_cache(cache, r->version);
    r->cache_hit = r->board != NULL;
    if (!r->board) {
        if (gerber) {
            r->board = pcb_gerber_read(path, error, size);
            if (r->board && ((has_mate && !pcb_placement_load(r->board, mate, error, size)) ||
                             !pcb_probe_load(r->board, path, error, size))) {
                pcb_free(r->board);
                r->board = NULL;
            }
            if (r->board && !pcb_gerber_match_outlines(r->board)) {
                snprintf(error, size, "Out of memory matching component outlines");
                pcb_free(r->board);
                r->board = NULL;
            }
        } else {
            r->board = pcb_read(f, error, size);
        }
        /* Detect a source edited during import before publishing a cache or
         * associating solder progress with a different revision. */
        if (r->board && (!import_fingerprint(f, mate, gerber, &fingerprint, &has_mate) ||
                         fingerprint != r->version)) {
            pcb_free(r->board);
            r->board = NULL;
            snprintf(error, size, "PCB changed during import. Reopen the file.");
        }
        if (r->board && (!writable || !write_cache(r->board, cache, tmp, r->version)))
            snprintf(r->warning, sizeof(r->warning), "Cache unavailable. Check storage before saving progress.");
    }
    free(mate); free(tmp); free(cache); free(folder); fclose(f);
    if (!r->board) { pcb_file_close(r); return false; }
    return true;
}
