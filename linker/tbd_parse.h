#ifndef RAPIDC_TBD_PARSE_H
#define RAPIDC_TBD_PARSE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct TbdIndex TbdIndex;

typedef enum TbdStatus {
    TBD_OK, TBD_INVALID_ARGUMENT, TBD_INVALID_FORMAT, TBD_UNSUPPORTED_VERSION,
    TBD_NO_TARGET, TBD_NO_MEMORY, TBD_OVERFLOW, TBD_IO_ERROR
} TbdStatus;

#define TBD_VERSION(major, minor, patch) \
    (((uint32_t)(major) << 16) | ((uint32_t)(minor) << 8) | (uint32_t)(patch))

enum {
    TBD_FLAT_NAMESPACE = 1u, TBD_NOT_APP_EXTENSION_SAFE = 2u,
    TBD_INSTALLAPI = 4u, TBD_NOT_FOR_SHARED_CACHE = 8u,
    TBD_SIMULATOR_SUPPORT = 16u
};

enum {
    TBD_WEAK_DEF = 1u, TBD_WEAK_REF = 2u, TBD_THREAD_LOCAL = 4u,
    TBD_OBJC_CLASS = 8u, TBD_OBJC_METACLASS = 16u, TBD_OBJC_IVAR = 32u,
    TBD_OBJC_EH_TYPE = 64u, TBD_REEXPORTED = 128u, TBD_UNDEFINED = 256u,
    TBD_DATA = 512u, TBD_TEXT = 1024u, TBD_HIDDEN = 2048u, TBD_PREVIOUS = 4096u
};

typedef struct TbdDocument {
    const char *install_name, *target, *parent_umbrella;
    uint32_t format_version, current_version, compatibility_version, flags;
    uint32_t first_symbol, symbol_count, reexport_count, swift_abi_version;
} TbdDocument;

typedef struct TbdSymbol {
    const char *name, *install_name;
    uint32_t document, flags;
} TbdSymbol;

typedef enum TbdDirectiveKind {
    TBD_LD_OTHER, TBD_LD_PREVIOUS, TBD_LD_HIDE, TBD_LD_ADD, TBD_LD_WEAK, TBD_LD_INSTALL_NAME
} TbdDirectiveKind;

typedef struct TbdDirective {
    const char *raw, *name, *install_name;
    uint32_t document, platform, start_version, end_version, compatibility_version;
    TbdDirectiveKind kind;
} TbdDirective;

/* One target per index. A deployment version of zero records directives
 * without applying them. Use TBD_VERSION for packed versions. */
TbdIndex *tbd_create(const char *target, uint32_t deployment_version);
void tbd_set_skip_index(TbdIndex *index, bool skip);
void tbd_free(TbdIndex *index);
const char *tbd_status_string(TbdStatus status);

/* Append all matching documents atomically. Inputs may be released immediately.
 * On a syntax error the optional offset receives a byte position. */
TbdStatus tbd_parse(TbdIndex *index, const void *data, size_t size, size_t *error_offset);
TbdStatus tbd_parse_file(TbdIndex *index, const char *path, size_t *error_offset);

/* Borrowed strings remain valid until the next append or tbd_free.
 * Lookups accept NULL output to test membership. Hidden and undefined symbols
 * remain enumerable but are excluded from export lookup. */
size_t tbd_document_count(const TbdIndex *index);
size_t tbd_symbol_count(const TbdIndex *index);
size_t tbd_directive_count(const TbdIndex *index);
bool tbd_document_at(const TbdIndex *index, size_t i, TbdDocument *out);
bool tbd_symbol_at(const TbdIndex *index, size_t i, TbdSymbol *out);
bool tbd_directive_at(const TbdIndex *index, size_t i, TbdDirective *out);
const char *tbd_reexport_at(const TbdIndex *index, size_t document, size_t i);
bool tbd_lookup_sym(const TbdIndex *index, const char *name, TbdSymbol *out);
bool tbd_lookup_undefined(const TbdIndex *index, const char *name, TbdSymbol *out);

/* Portable little-endian cache. The caller owns the encoded buffer (free)
 * or decoded index (tbd_free). No references to the input are retained. */
TbdStatus tbd_index_encode(const TbdIndex *index, uint8_t **data, size_t *size);
TbdStatus tbd_index_decode(const void *data, size_t size, TbdIndex **out);

#ifdef __cplusplus
}
#endif
#endif
