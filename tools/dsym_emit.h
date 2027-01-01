#ifndef RAPIDC_DSYM_EMIT_H
#define RAPIDC_DSYM_EMIT_H

#include "../compiler/debug_info.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Borrowed little-endian, thin arm64 Mach-O file. */
typedef struct DsBytes {
    const uint8_t *data;
    size_t size;
} DsBytes;

typedef enum DsStatus {
    DS_OK, DS_INVALID_ARGUMENT, DS_BAD_IMAGE, DS_NO_UUID,
    DS_BAD_OBJECT, DS_BAD_MAP, DS_BAD_DWARF, DS_UNSUPPORTED,
    DS_OVERFLOW, DS_NO_MEMORY, DS_IO
} DsStatus;

/* Half-open range in object and linked virtual addresses. The length must
 * be nonzero and each range must fit inside one section in each file.
 * Supply an entry for every address referenced by a debug relocation. */
typedef struct DsMapping {
    uint64_t object_address, linked_address, size;
} DsMapping;

/* DWARF32 version 5 object. Mappings can be in any order and must not
 * overlap within an object. With map_count == 0, match unique definition
 * names against the image symbol table. Use explicit mappings for locals
 * with the same name in different objects. */
typedef struct DsObject {
    const char *name;       /* optional label, no files opened */
    DsBytes object;
    const DsMapping *map;
    size_t map_count;
} DsObject;

/* An executable or dylib with an LC_UUID and exactly one input sequence.
 * Either supply DebugUnits using absolute addresses as in debug_info_link,
 * or supply immutable object files. Input order determines CU order. */
typedef struct DsOptions {
    DsBytes image;
    const DebugUnit *units;
    size_t unit_count;
    const DsObject *objects;
    size_t object_count;
} DsOptions;

const char *dsym_status_string(DsStatus status);

/* Build just the companion Mach-O bytes, owned by the caller (free).
 * On failure the output pointer and size are cleared. */
DsStatus dsym_build(const DsOptions *options, uint8_t **out, size_t *size);

/* Publish a new bundle with a single filename under Contents/Resources/DWARF.
 * An existing destination is never replaced. */
DsStatus dsym_write(const DsOptions *options, const char *bundle_path, const char *name);

/* Follow the N_OSO debug map in a trusted build product. Relative paths
 * resolve from the current directory. A NULL destination appends ".dSYM"
 * to image_path. Compile dsym_emit.c with RAPIDC_DSYM_MAIN for the CLI. */
DsStatus dsym_emit(const char *image_path, const char *bundle_path);

#ifdef __cplusplus
}
#endif
#endif
