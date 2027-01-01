#ifndef RAPIDC_MACHO_TOOLS_H
#define RAPIDC_MACHO_TOOLS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct MtBytes {
    const uint8_t *data;
    size_t size;
} MtBytes;

typedef enum MtStatus {
    MT_OK, MT_INVALID_ARGUMENT, MT_NO_MEMORY, MT_OVERFLOW, MT_BAD_MACHO,
    MT_UNSUPPORTED, MT_NO_HEADER_SPACE, MT_NOT_FOUND, MT_DUPLICATE,
    MT_BAD_SYMBOLS, MT_BAD_SIGNATURE
} MtStatus;

typedef enum MtEditKind {
    MT_ID, MT_CHANGE, MT_ADD_RPATH, MT_DELETE_RPATH, MT_RPATH
} MtEditKind;

typedef struct MtEdit {
    MtEditKind kind;
    const char *from; /* old path for change, delete and rename */
    const char *to;   /* new path for ID, change, add and rename */
} MtEdit;

/* All modes preserve loader-required indirect symbols. LOCAL includes
 * DEBUG. EXPORTED_ONLY also drops private and unused undefined records.
 * Legacy module tables and relocation-based bindings are unsupported. */
enum {
    MT_STRIP_DEBUG = 1, MT_STRIP_LOCAL = 2, MT_STRIP_EXPORTED_ONLY = 4
};

typedef struct MtOptions {
    const MtEdit *edits; /* applied in order, matching the current path */
    size_t edit_count;
    unsigned strip;
    bool update_uuid;
    bool update_build; /* in multi-platform images, select by platform */
    uint32_t platform, minimum_os, sdk;  /* packed 16.8.8 versions */
    const char *sign_identifier; /* optional ad hoc identifier override */
} MtOptions;

typedef struct MtReport {
    size_t symbols_before, symbols_after, commands_before, commands_after;
    uint8_t uuid[16];
    bool signed_output;
} MtReport;

const char *mt_status_string(MtStatus status);
/* Thin little-endian arm64 executable, dylib or bundle. Edits are atomic
 * and keep section addresses and contents in place. Existing ad hoc
 * signatures are verified and refreshed. Unsigned inputs remain unsigned
 * unless sign_identifier is provided. On failure *out and *size are
 * cleared. On success free(*out). Report is optional. Link with codesign.c. */
MtStatus mt_rewrite(MtBytes file, const MtOptions *options,
                    uint8_t **out, size_t *size, MtReport *report);
/* Version 8 UUID from the first 16 bytes of SHA-256 over file-backed,
 * non-debug sections concatenated in load command order. */
MtStatus mt_uuid(MtBytes file, uint8_t uuid[16]);

/* Link-time reachability. Edges are references from one input atom to
 * another. Set roots for entry points, exports and all retained atoms. */
typedef struct MtEdge {
    size_t from, to;
} MtEdge;
MtStatus mt_dead_strip(const bool *roots, size_t count, const MtEdge *edges,
                       size_t edge_count, bool *live);

/* Before relocations, compact live atoms in input order with zero padding.
 * align_log2 is the alignment exponent. Offsets for discarded atoms are
 * SIZE_MAX. The caller applies relocations using the returned offsets. */
typedef struct MtAtom {
    MtBytes bytes;
    uint32_t align_log2;
    bool root;
} MtAtom;
MtStatus mt_compact_atoms(const MtAtom *atoms, size_t count, const MtEdge *edges,
                          size_t edge_count, size_t *offsets, uint8_t **out, size_t *size);

typedef struct MtSection {
    const char *segment, *section;
    uint64_t address, size;
} MtSection;

typedef struct MtSymbol {
    const char *name;
    uint64_t address, size;
    size_t object;
    bool dead;
} MtSymbol;

typedef struct MtLinkMap {
    const char *path, *architecture;
    const char *const *objects; /* object zero is the linker */
    size_t object_count;
    const MtSection *sections;
    size_t section_count;
    const MtSymbol *symbols;
    size_t symbol_count;
} MtLinkMap;

/* Emit from exact linker records or reconstruct observable section and
 * symbol ranges from a linked image. Text lengths exclude the trailing NUL.
 * Caller frees successful binary and text outputs with free(). */
MtStatus mt_link_map(const MtLinkMap *map, char **out, size_t *size);
MtStatus mt_image_map(MtBytes file, const char *path, char **out, size_t *size);

#ifdef __cplusplus
}
#endif
#endif
