#ifdef __APPLE__
#define _DARWIN_C_SOURCE
#endif
#define _POSIX_C_SOURCE 200809L
#include "pcb_store.h"
#include <assert.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void load(pcb_file_t *f, const char *path, const char *dir, bool hit)
{
    char error[200];
    assert(pcb_file_load(f, path, dir, error, sizeof(error)));
    assert(f->cache_hit == hit && !*f->warning);
    const pcb_board_t *b = f->board;
    assert(b->pad_count == 5 && b->via_count == 0 && !b->vias && b->net_count == 2);
    assert(!strcmp(b->components[b->pads[2].component].reference, "D1"));
    assert(!strcmp(b->nets[b->pads[2].net], "LED_A") && b->pads[2].outline.count == 4);
    assert(b->pads[3].plated == 'Y' && b->pads[3].slot.items[1].x == 124);
    assert(b->pads[4].component == PCB_NONE && b->pads[4].net == PCB_NONE);
    assert(b->skipped_shapes == 1);
    for (size_t i=0; i<b->graphic_count; ++i) {
        const pcb_graphic_t *g = b->graphics+i;
        if (!strcmp(g->id, "gge44")) assert(g->data.arc.radii.x == 4 && g->data.arc.sweep);
        if (!strcmp(g->id, "gge50")) assert(strstr(g->data.region.fill_contours, "M112 76"));
    }
}

static char *cache_path(const pcb_file_t *f)
{
    char *path = malloc(strlen(f->base)+5);
    assert(path);
    sprintf(path, "%s.BIN", f->base);
    return path;
}

static void remove_cache(char *path)
{
    assert(unlink(path) == 0);
    *strrchr(path, '/') = 0;
    assert(rmdir(path) == 0);
    free(path);
}

int main(void)
{
    char dir[] = "/tmp/pcb-store-XXXXXX";
    assert(mkdtemp(dir));
    char source[100], state[100];
    snprintf(source, sizeof(source), "%s/board.json", dir);
    snprintf(state, sizeof(state), "%s/PCBDATA", dir);
    FILE *input = fopen("tests/fixtures/navigation.json", "rb"), *out = fopen(source, "wb");
    assert(input && out);
    int ch;
    while ((ch = getc(input)) != EOF) assert(putc(ch, out) != EOF);
    assert(fclose(input) == 0 && fclose(out) == 0);

    pcb_file_t f;
    load(&f, source, dir, false);
    char *first = cache_path(&f);
    uint64_t version = f.version;
    pcb_file_close(&f);
    /* An old header must trigger import even when this source still has the
     * same version (and therefore the same progress snapshot paths). */
    out = fopen(first, "r+b");
    char magic[8];
    assert(out && fread(magic, 1, sizeof(magic), out) == sizeof(magic));
    assert(memcmp(magic, "PCBC0003", sizeof(magic)) == 0);
    rewind(out);
    assert(fwrite("PCBC0002", 1, 8, out) == 8 && fclose(out) == 0);
    load(&f, source, dir, false);
    assert(f.version == version);
    pcb_file_close(&f);
    load(&f, source, dir, true);
    pcb_file_close(&f);
    out = fopen(first, "r+b");
    assert(out && !fseek(out, -1, SEEK_END));
    int byte = getc(out);
    assert(byte != EOF && !fseek(out, -1, SEEK_CUR) && putc(byte ^ 1, out) != EOF && !fclose(out));
    load(&f, source, dir, false);
    pcb_file_close(&f);
    load(&f, source, dir, true);
    pcb_file_close(&f);

    out = fopen(source, "ab");
    assert(out && putc(' ', out) != EOF && fclose(out) == 0);
    load(&f, source, dir, false);
    assert(version != f.version);
    char *second = cache_path(&f);
    pcb_file_close(&f);
    remove_cache(first); remove_cache(second);
    assert(!unlink(source) && !rmdir(state) && !rmdir(dir));
    puts("PCB cache tests passed.");
}
