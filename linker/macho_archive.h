#ifndef RAPIDC_MACHO_ARCHIVE_H
#define RAPIDC_MACHO_ARCHIVE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct MaBytes {
    const uint8_t *data;
    size_t size;
} MaBytes;

typedef enum MaStatus {
    MA_OK, MA_INVALID_ARGUMENT, MA_NO_MEMORY, MA_OVERFLOW, MA_BAD_ARCHIVE,
    MA_BAD_INDEX, MA_BAD_OBJECT, MA_BAD_FAT, MA_BAD_PLIST, MA_NO_MATCH,
    MA_DUPLICATE, MA_UNSUPPORTED
} MaStatus;

const char *ma_status_string(MaStatus status);

enum {
    MA_CPU_ARM64 = 0x0100000c, MA_CPU_X86_64 = 0x01000007,
    MA_ARM64_ALL = 0, MA_ARM64E = 2, MA_X86_64_ALL = 3
};

typedef struct MaArch {
    uint32_t cpu_type, cpu_subtype;
} MaArch;

typedef struct MaSlice {
    MaArch arch;
    MaBytes bytes;
    uint32_t align_log2;
    uint64_t offset;
} MaSlice;

/* Fat views borrow the input. Exact subtype matches win. Capability bits
 * are ignored when matching. A generic fallback is explicitly opt-in. */
MaStatus ma_arch_from_name(const char *name, MaArch *out);
MaStatus ma_fat_count(MaBytes file, size_t *count, bool *is64);
MaStatus ma_fat_slice(MaBytes file, size_t index, MaSlice *out);
MaStatus ma_fat_select(MaBytes file, MaArch arch, bool fallback, MaSlice *out);
MaStatus ma_fat_build(const MaSlice *slices, size_t count, bool use64,
                      uint8_t **out, size_t *size);

typedef struct MaArchive MaArchive;

typedef struct MaMember {
    const char *name;
    MaBytes bytes;
    size_t header_offset;
} MaMember;

typedef enum MaIndexKind {
    MA_INDEX_NONE, MA_INDEX_UNSORTED, MA_INDEX_SORTED,
    MA_INDEX_UNSORTED64, MA_INDEX_SORTED64
} MaIndexKind;

/* The archive owns metadata and borrows file bytes. Views are valid until
 * ma_archive_free. Index members are excluded from member enumeration.
 * Without an on-disk index, opening scans the member symbol tables. */
MaStatus ma_archive_open(MaBytes file, MaArchive **out);
/* As above, but retain sorted indexes for binary search instead of eagerly
 * rehashing every symbol. Unsorted or missing indexes still use a hash. */
MaStatus ma_archive_open_lazy(MaBytes file, MaArchive **out);
MaStatus ma_archive_open_arch(MaBytes file, MaArch arch, bool fallback, MaArchive **out);
void ma_archive_free(MaArchive *archive);
MaIndexKind ma_archive_index_kind(const MaArchive *archive);
size_t ma_archive_count(const MaArchive *archive);
size_t ma_archive_symbol_count(const MaArchive *archive);
const MaMember *ma_archive_member(const MaArchive *archive, size_t index);
const MaMember *ma_archive_lookup(const MaArchive *archive, const char *symbol);
const char *ma_archive_symbol(const MaArchive *archive, size_t index, size_t *member_index);

/* All builders return malloc-owned bytes. Use free on success. Header
 * offsets supplied by the caller are ignored. Reindexing scans the objects
 * afresh and replaces the table of contents in each thin archive, including
 * every slice of a universal static library. New archive member sizes include
 * up to seven trailing newline bytes to maintain eight-byte alignment.
 * Duplicate definitions use the unsorted variant of the requested width. */
MaStatus ma_archive_build(const MaMember *members, size_t count, MaIndexKind kind,
                          uint8_t **out, size_t *size);
MaStatus ma_archive_reindex(MaBytes file, MaIndexKind kind, uint8_t **out, size_t *size);

typedef struct MaLibrary {
    char *identifier, *library_path, *headers_path, *binary_path;
} MaLibrary;

/* Match SupportedPlatform, SupportedPlatformVariant and SupportedArchitectures
 * exactly. NULL or empty variant requests the base platform. */
MaStatus ma_xcframework_find(MaBytes plist, const char *platform, const char *variant,
                             const char *architecture, MaLibrary *out);
void ma_library_free(MaLibrary *library);

#ifdef __cplusplus
}
#endif
#endif
