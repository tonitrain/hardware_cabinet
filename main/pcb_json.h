#ifndef PCB_JSON_H
#define PCB_JSON_H

#include <stddef.h>
#include <stdbool.h>
#include <stdio.h>

typedef int (*pcb_json_record_fn)(char *record, size_t index, void *ctx);

/*
 * Read a standalone EasyEDA Standard PCB source object. Requires a modern
 * head.docType of integer 3 or string "3", or a legacy head beginning with
 * "3~". shape is a required string array and layers is an optional one.
 * Unknown fields are validated and skipped. An optional UTF-8 BOM is accepted.
 * Memory for the current decoded record is bounded at 2 MiB plus its NUL.
 * Unknown subtrees may contain up to 32 nested objects or arrays.
 *
 * Standalone VIA entries are skipped while reading the shape array.
 * record is mutable and valid only during the callback. index starts at 1 and
 * refers to the original array position, including skipped entries.
 * shape is required. Pass NULL for layer to ignore the layer records.
 * Return nonzero from a callback to abort, optionally setting error via ctx.
 * On any nonzero return from pcb_json_read, discard all prior callback results.
 * The caller owns file and may supply NULL/0 for the diagnostic buffer.
 */
int pcb_json_read(FILE *file, pcb_json_record_fn shape, pcb_json_record_fn layer,
                  void *ctx, char *error, size_t error_size);

typedef struct { const char *data; size_t size; } pcb_json_span_t;

/* Select members by name into zero-initialized spans, or iterate array items.
 * Spans borrow the input buffer. A missing member retains a zero span. */
bool pcb_json_members(pcb_json_span_t object, const char *const names[], pcb_json_span_t values[], size_t count);
bool pcb_json_each(pcb_json_span_t array, bool (*visit)(pcb_json_span_t, void *), void *ctx);
bool pcb_json_text(pcb_json_span_t value, char *out, size_t size);

#endif
