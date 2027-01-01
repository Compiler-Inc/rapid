/*
 * smod_file.h: a .swiftmodule file of the stock compiler's format, opened for reading.
 *
 * The file is a graph: declarations, types, signatures and conformances have numbers, records name each other by them,
 * and an index says where each one lies. An entity is the run of records from its place to that of the next one: the
 * attributes, the declaration itself, its patterns, parameters and members. Nothing is read before it is asked for.
 *
 * Every number from the file is checked before it is used. A file that contradicts itself gives NULL and a reason.
 */
#ifndef RAPIDC_ONE_SMOD_FILE_H
#define RAPIDC_ONE_SMOD_FILE_H

#include "smod_bits.h"

#ifdef __cplusplus
extern "C" {
#endif

#define SMOD_MAJOR 0u
#define SMOD_MINOR 1003u
extern const uint8_t smod_magic[4];

/* The block of our own that holds the module image (module_image.h). Others skip it. */
enum { SMOD_BLOCK_IMAGE = 200 };
enum {
    SMOD_BLOCK_MODULE = 8, SMOD_BLOCK_CONTROL, SMOD_BLOCK_INPUT, SMOD_BLOCK_DECLS, SMOD_BLOCK_IDENTIFIERS, SMOD_BLOCK_INDEX,
    SMOD_BLOCK_SIL, SMOD_BLOCK_SIL_INDEX, SMOD_BLOCK_OPTIONS, SMOD_BLOCK_MEMBER_TABLES
};

enum {
#define SMOD(code, name, fields) SMOD_##name = code,
#include "smod_format.def"
#undef SMOD
    SMOD_ATTR_FIRST = 180, SMOD_CODE_COUNT = 512
};
/* "name:kind ..", NULL for a kind that the table does not have; attributes without a row have one flag. */
const char *smod_fields(uint32_t code);

/* The kinds of things with numbers, and the code of the index record that says where they lie. */
typedef enum SmodKind {
    SMOD_K_TYPE = 1, SMOD_K_DECL = 2, SMOD_K_CONTEXT = 12, SMOD_K_SIG = 15, SMOD_K_ENV = 16, SMOD_K_CONF = 17,
    SMOD_K_ABSTRACT = 18, SMOD_K_PACK = 19, SMOD_K_LAYOUT = 20, SMOD_K_SUBS = 26, SMOD_K_CLANG = 27, SMOD_K_LIMIT = 28
} SmodKind;
/* Other records of the index block. */
enum {
    SMOD_I_IDENTIFIERS = 3, SMOD_I_TOP_LEVEL = 4, SMOD_I_OPERATORS = 5, SMOD_I_EXTENSIONS = 6, SMOD_I_DYNAMIC_MEMBERS = 7,
    SMOD_I_OPERATOR_METHODS = 8, SMOD_I_OBJC_METHODS = 9, SMOD_I_DERIVATIVES = 10, SMOD_I_ENTRY_POINT = 11,
    SMOD_I_LOCAL_TYPES = 13, SMOD_I_OPAQUE_TYPES = 14, SMOD_I_PRECEDENCE = 21, SMOD_I_NESTED_TYPES = 22,
    SMOD_I_MEMBER_NAMES = 23, SMOD_I_FINGERPRINTS = 24, SMOD_I_ORDERED = 25, SMOD_I_PRESPECIALIZED = 28, SMOD_I_LIMIT = 32
};

/* Identifiers below this number are no text of the file. */
enum { SMOD_ID_EMPTY = 0, SMOD_ID_FIRST = 6 };

typedef struct SmodEntity {
    const BitsRecord *records;
    uint32_t count;
} SmodEntity;

typedef struct SmodImport {
    uint32_t kind;                     /* see smod_write.c */
    bool scoped, has_spis;
    StrView path;                      /* the parts of a scoped one are separated by NUL */
} SmodImport;
typedef struct SmodLink { uint32_t kind; bool force; StrView name; } SmodLink;

typedef struct SmodFile {
    Arena *arena;
    BitsReader bits;
    const char *why;
    StrView name, compiler, target, sdk, sdk_version, revision, channel, package, abi_name;
    uint32_t major, minor;
    bool testable, resilient, has_sil;
    StrView image;                     /* the block of our own */
    ONE_VEC(SmodImport) imports;
    ONE_VEC(SmodLink) links;
    StrView identifiers;
    struct SmodTable { const uint64_t *at; uint32_t count; SmodEntity *read; } tables[SMOD_K_LIMIT];
    struct { const uint64_t *items; uint32_t count; StrView blob; } index[SMOD_I_LIMIT];
    uint64_t *starts;                  /* of all entities, sorted */
    uint32_t start_count;
    uint64_t decls_end;
    BitsLevel decls;                   /* the block of declarations, for bits_seek */
} SmodFile;

/* `data` stays with the caller for as long as the file is used. */
bool smod_open(SmodFile *f, Arena *arena, const void *data, size_t size);
/* Number 0 means none: NULL, and `f->why` stays as it is. */
const SmodEntity *smod_entity(SmodFile *f, SmodKind kind, uint64_t number);
/* Empty for 0. False: there is none with this number. */
bool smod_identifier(SmodFile *f, uint64_t number, StrView *out);
/* The first record of that kind, NULL if there is none. */
const BitsRecord *smod_find(const SmodEntity *e, uint32_t code);
/* The record that says what the entity is, behind its attributes and discriminators. */
const BitsRecord *smod_main(const SmodEntity *e);

#ifdef __cplusplus
}
#endif

#endif /* RAPIDC_ONE_SMOD_FILE_H */
