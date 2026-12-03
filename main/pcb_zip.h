#ifndef CABINET_PCB_ZIP_H
#define CABINET_PCB_ZIP_H

#include <stddef.h>

typedef struct pcb_zip pcb_zip_t;
pcb_zip_t *pcb_zip_open(const char *path, char *error, size_t size);
size_t pcb_zip_count(const pcb_zip_t *zip);
const char *pcb_zip_name(const pcb_zip_t *zip, size_t index);
/* Caller owns the returned length+1 bytes; the last byte is always NUL. */
unsigned char *pcb_zip_extract(pcb_zip_t *zip, size_t index, size_t *length, char *error, size_t size);
void pcb_zip_close(pcb_zip_t *zip);

#endif
