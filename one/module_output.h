/* The declarations captured before file workers run. Only their caller can decide to publish them. */
#ifndef RAPIDC_ONE_MODULE_OUTPUT_H
#define RAPIDC_ONE_MODULE_OUTPUT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct OneModuleOutput {
    uint8_t *data;             /* owned by the caller, released with free */
    size_t size;
    const char *why;           /* on failure, valid until the module closes */
    bool survey;               /* every object is discarded and no normal build may read this image */
} OneModuleOutput;

#endif
