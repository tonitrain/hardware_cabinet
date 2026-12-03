#include "pcb_zip.h"

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef ESP_PLATFORM
#include "miniz.h"
#else
#include <zlib.h>
#endif

enum { MEMBER_LIMIT = 12 * 1024 * 1024, DIRECTORY_LIMIT = 1024 * 1024 };

typedef struct {
    char *name;
    uint32_t offset, size, compressed, crc;
    uint16_t method, flags;
} member_t;

struct pcb_zip {
    FILE *file;
    unsigned char *directory;
    member_t *entries;
    size_t count;
    long dir_offset;
};

static uint16_t u16(const unsigned char *p)
{
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint32_t u32(const unsigned char *p)
{
    return (uint32_t)u16(p) | ((uint32_t)u16(p + 2) << 16);
}

void pcb_zip_close(pcb_zip_t *zip)
{
    if (!zip) return;
    if (zip->file) fclose(zip->file);
    free(zip->entries); free(zip->directory); free(zip);
}

size_t pcb_zip_count(const pcb_zip_t *zip) { return zip ? zip->count : 0; }
const char *pcb_zip_name(const pcb_zip_t *zip, size_t index)
{
    return zip && index < zip->count ? zip->entries[index].name : NULL;
}

static bool read_at(FILE *f, long offset, void *bytes, size_t count)
{
    return fseek(f, offset, SEEK_SET) == 0 && fread(bytes, 1, count, f) == count;
}

static bool parse_directory(pcb_zip_t *zip, size_t size)
{
    unsigned char *p = zip->directory;
    size_t pos = 0;
    for (size_t i = 0; i < zip->count; ++i) {
        if (size - pos < 46 || u32(p + pos) != 0x02014b50) return false;
        unsigned char *h = p + pos;
        size_t name = u16(h+28), extra = u16(h+30), comment = u16(h+32);
        size_t total = 46 + name + extra + comment;
        if (name == 0 || total > size - pos || u16(h+34) != 0 ||
            memchr(h+46, 0, name)) return false;
        member_t *m = &zip->entries[i];
        m->flags = u16(h+8); m->method = u16(h+10); m->crc = u32(h+16);
        m->compressed = u32(h+20); m->size = u32(h+24); m->offset = u32(h+42);
        /* Borrow consumed header space so no byte from the next entry is overwritten. */
        m->name = (char *)h;
        memmove(m->name, h+46, name);
        m->name[name] = 0;
        pos += total;
    }
    return pos == size;
}

static const char *open_directory(pcb_zip_t *zip)
{
    if (fseek(zip->file, 0, SEEK_END)) return "Could not seek in ZIP";
    long end = ftell(zip->file);
    if (end < 22) return "ZIP end record missing";
    size_t tail_len = end < 65557L ? (size_t)end : 65557u;
    unsigned char *tail = malloc(tail_len);
    if (!tail) return "Out of memory reading ZIP";
    if (!read_at(zip->file, end - (long)tail_len, tail, tail_len)) {
        free(tail); return "Could not read ZIP directory";
    }
    size_t pos = tail_len - 22;
    while (u32(tail + pos) != 0x06054b50 || pos + 22 + u16(tail + pos + 20) != tail_len) {
        if (!pos) { free(tail); return "ZIP end record missing"; }
        --pos;
    }
    const unsigned char *h = tail + pos;
    size_t count = u16(h+10);
    uint32_t length = u32(h+12), offset = u32(h+16);
    bool supported = !u16(h+4) && !u16(h+6) && u16(h+8) == count && count <= 4096 &&
                     length <= DIRECTORY_LIMIT && (uint64_t)offset + length <=
                     (uint64_t)end - tail_len + pos;
    free(tail);
    if (!supported) return "Unsupported or oversized ZIP directory";
    zip->dir_offset = (long)offset;
    zip->count = count;
    zip->directory = malloc(length ? length : 1);
    zip->entries = calloc(count ? count : 1, sizeof(member_t));
    if (!zip->directory || !zip->entries) return "Out of memory reading ZIP";
    if (!read_at(zip->file, offset, zip->directory, length) || !parse_directory(zip, length))
        return "Invalid ZIP central directory";
    return NULL;
}

pcb_zip_t *pcb_zip_open(const char *path, char *error, size_t size)
{
    pcb_zip_t *zip = calloc(1, sizeof(*zip));
    const char *problem = "Out of memory opening ZIP";
    if (zip) {
        zip->file = fopen(path, "rb");
        problem = zip->file ? open_directory(zip) : strerror(errno);
    }
    if (problem) {
        if (error && size) snprintf(error, size, "%s: %s", path, problem);
        pcb_zip_close(zip); return NULL;
    }
    return zip;
}

static bool decompress(const unsigned char *input, size_t compressed, unsigned char *output, size_t size)
{
#ifdef ESP_PLATFORM
    /* ROM's tinfl_decompress_mem_to_mem keeps its state on the stack; the GUI
     * and IDF main tasks have small stacks. Keep the decoder on the heap. */
    tinfl_decompressor *inflater = malloc(sizeof(*inflater));
    if (!inflater) return false;
    tinfl_init(inflater);
    size_t in = compressed, out = size + 1;
    tinfl_status status = tinfl_decompress(inflater, input, &in, output, output, &out,
                                          TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF);
    free(inflater);
    return status == TINFL_STATUS_DONE && in == compressed && out == size;
#else
    z_stream stream = {0};
    stream.next_in = (Bytef *)input; stream.avail_in = (uInt)compressed;
    stream.next_out = output; stream.avail_out = (uInt)(size + 1);
    if (inflateInit2(&stream, -MAX_WBITS) != Z_OK) return false;
    int status = inflate(&stream, Z_FINISH);
    bool ok = status == Z_STREAM_END && stream.total_out == size && stream.total_in == compressed;
    inflateEnd(&stream);
    return ok;
#endif
}

unsigned char *pcb_zip_extract(pcb_zip_t *zip, size_t index, size_t *length, char *error, size_t size)
{
    if (length) *length = 0;
    unsigned char *data = NULL, *compressed = NULL;
    const char *problem = "Invalid ZIP member";
    if (!zip || index >= zip->count) goto fail;
    const member_t *m = &zip->entries[index];
    if ((m->flags & (1u | 32u | 64u)) || (m->method != 0 && m->method != 8)) {
        problem = "Unsupported ZIP encryption or compression"; goto fail;
    }
    if (m->size > MEMBER_LIMIT || m->compressed > MEMBER_LIMIT) {
        problem = "ZIP member exceeds 12 MiB limit"; goto fail;
    }
    unsigned char h[30];
    if ((uint64_t)m->offset + sizeof(h) > (uint64_t)zip->dir_offset ||
        !read_at(zip->file, m->offset, h, sizeof(h)) || u32(h) != 0x04034b50 ||
        u16(h+6) != m->flags || u16(h+8) != m->method) goto fail;
    uint64_t payload = (uint64_t)m->offset + sizeof(h) + u16(h+26) + u16(h+28);
    if (payload + m->compressed > (uint64_t)zip->dir_offset) goto fail;
    data = malloc((size_t)m->size + 1);
    if (!data) { problem = "Out of memory extracting ZIP member"; goto fail; }
    if (!m->method) {
        if (m->size != m->compressed || !read_at(zip->file, (long)payload, data, m->size)) goto fail;
    } else {
        compressed = malloc(m->compressed ? m->compressed : 1);
        if (!compressed) { problem = "Out of memory extracting ZIP member"; goto fail; }
        if (!read_at(zip->file, (long)payload, compressed, m->compressed) ||
            !decompress(compressed, m->compressed, data, m->size)) {
            problem = "ZIP inflate failed"; goto fail;
        }
    }
#ifdef ESP_PLATFORM
    uint32_t crc = mz_crc32(0, data, m->size);
#else
    uint32_t crc = crc32(0, data, m->size);
#endif
    if (crc != m->crc) { problem = "ZIP member CRC mismatch"; goto fail; }
    free(compressed); data[m->size] = 0;
    if (length) *length = m->size;
    return data;
fail:
    if (error && size) snprintf(error, size, "%s (%s)", problem,
                                zip && index < zip->count ? zip->entries[index].name : "?");
    free(data); free(compressed);
    return NULL;
}
