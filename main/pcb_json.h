#ifndef PCB_JSON_H
#define PCB_JSON_H

#include <stddef.h>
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
 * record is mutable and valid only during the callback. index starts at 1.
 * shape is required. Pass NULL for layer to ignore the layer records.
 * Return nonzero from a callback to abort, optionally setting error via ctx.
 * On any nonzero return from pcb_json_read, discard all prior callback results.
 * The caller owns file and may supply NULL/0 for the diagnostic buffer.
 */
int pcb_json_read(FILE *file, pcb_json_record_fn shape, pcb_json_record_fn layer,
                  void *ctx, char *error, size_t error_size);

#endif
