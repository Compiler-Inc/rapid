/* sdk_image_format.h: the bytes of an SDK image. Private to sdk_image_write.c and sdk_image.c.
 *
 * Little endian. A header, a table of sections, then the sections, each on an 8 byte border.
 * Ids are indexes into MODULES and DECLS; record 0 of both is empty. A string is an offset into
 * STRINGS, where its length stands as a varint, then its bytes, then a zero. Offsets 0 and 1 are
 * empty: in a tree 0 is a string without a pointer, elsewhere both are "". */
#ifndef SDK_IMAGE_FORMAT_H
#define SDK_IMAGE_FORMAT_H

#include "sdk_image.h"
#include <string.h>

#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ != __ORDER_LITTLE_ENDIAN__
#error "an SDK image is read in place on little endian machines only"
#endif

#define SDK_IMG_MAGIC 0x31474d494b4453ffull  /* ff "SDKIMG1" */
#define SDK_IMG_VERSION 6u                   /* raise it with every change of a record or of the tree encoding */

typedef enum SdkImgSectionKind {
    SDK_SEC_STRINGS = 0,
    SDK_SEC_MODULES,
    SDK_SEC_DECLS,
    SDK_SEC_TYPES,
    SDK_SEC_IDS,          /* every list of ids */
    SDK_SEC_TREES,
    SDK_SEC_BODIES,
    SDK_SEC_FOREIGN,
    SDK_SEC_SYMBOLS,
    SDK_SEC_CONFORMANCES,
    SDK_SEC_OVERLAYS,
    SDK_SEC_PARAMS,       /* of a signature: its result, then its parameters */
    SDK_SEC_GENERICS,     /* parameters and requirements, each combination once; laid out like STRINGS */
    SDK_SEC_MODE_NAMES,   /* names in Swift 6 mode, by declaration, where they differ */
    /* Exported symbols, sorted. In EXPORTS each stands as varints: how many bytes it shares with the one before (not for
     * the first of a block), how many follow, its place; then those bytes. */
    SDK_SEC_EXPORTS,
    SDK_SEC_EXPORT_BLOCKS, /* where in EXPORTS each block starts */
    SDK_SEC_EXPORT_SLOTS,  /* sdk_img_export_slot by the hash of the name, 0: free */
    SDK_SEC_PLACES,
    /* Hash tables of SdkImgSlot. A list, unless a single id is named. */
    SDK_SEC_H_TOP,        /* name */
    SDK_SEC_H_MODULE_TOP, /* module, name */
    SDK_SEC_H_MEMBER,     /* nominal, name */
    SDK_SEC_H_ANY_MEMBER, /* name */
    SDK_SEC_H_OPERATOR,   /* name of an operator function */
    SDK_SEC_H_SELECTOR,   /* selector */
    SDK_SEC_H_C_NAME,     /* C name of a function, global, constant or type */
    SDK_SEC_H_MODULE,     /* name: a module */
    SDK_SEC_H_MANGLED,    /* mangled entity: a declaration */
    SDK_SEC_H_OBJC_CLASS, /* runtime name: a declaration */
    SDK_SEC_H_CONFORMS,   /* nominal, protocol (in `key`): an index in CONFORMANCES */
    SDK_SEC_COUNT
} SdkImgSectionKind;

typedef struct SdkImgSection {
    uint64_t offset, size;
    uint32_t elem_size;
    uint32_t kind;
} SdkImgSection;

typedef struct SdkImgHeader {
    uint64_t magic;
    uint32_t version, section_count;
    uint64_t file_size;
    uint64_t checksum;            /* of the header with this field 0, and the section table */
    uint32_t target, sdk_build;   /* strings */
    uint32_t operators_first, operators_count;
    SdkImgSection sections[SDK_SEC_COUNT];
} SdkImgHeader;

typedef struct SdkImgList { uint32_t first, count; } SdkImgList;   /* in IDS */

typedef struct SdkImgModule {
    uint32_t name, abi_name, link_name, install_name;
    uint32_t is_framework, flags;
    SdkImgList exports, decls;
    SdkImgList reach;             /* itself and all it re-exports, nearest first */
    SdkImgList imports;           /* of its Swift interface */
    SdkImgList links;             /* three entries for each: name, SdkLinkFlag, module */
} SdkImgModule;

typedef struct SdkImgModeName { uint32_t decl, name, full_name; } SdkImgModeName;

typedef struct SdkImgDecl {
    uint64_t mods;
    uint32_t kind, name, full_name, module, parent, nominal, flags;
    uint32_t introduced, deprecated, mangled;
    uint32_t tree;                /* offset in TREES + 1 */
    uint32_t body;                /* offset in BODIES + 1, 0: none */
    uint32_t foreign;             /* index in FOREIGN + 1, 0: none */
    uint32_t type;                /* index in TYPES + 1, 0: has none of what is there */
    uint32_t signature;           /* index in PARAMS + 1, 0: none */
    uint32_t param_count;
    uint32_t generics;            /* offset in GENERICS, 0: none */
    uint32_t back_deployed_before;
    SdkImgList symbols;           /* in SYMBOLS */
} SdkImgDecl;

typedef struct SdkImgType {
    SdkImgList members, extensions, conforming;
    SdkImgList conformances;      /* in CONFORMANCES */
    SdkImgList all_protocols, superclasses, attribute_types;
    uint32_t superclass, alias_target;
} SdkImgType;

typedef struct SdkImgForeign {
    int64_t int_value;
    double float_value;
    uint32_t kind, flags;
    uint32_t c_name, selector, setter, encoding, setter_encoding, c_type, str_value, c_body, c_params;
    uint32_t size, align, offset, bits, value_kind, error_param, handler_param;
} SdkImgForeign;

typedef struct SdkImgSymbol { uint32_t kind, name; } SdkImgSymbol;

typedef enum { SDK_IMG_CONDITIONAL = 1, SDK_IMG_IMPLIED = 2, SDK_IMG_UNAVAILABLE = 4 } SdkImgConfFlag;
typedef struct SdkImgConformance {
    uint32_t nominal, protocol, decl, witness_table, descriptor, flags;
} SdkImgConformance;

typedef struct SdkImgParam {
    uint32_t label, nominal, builder, default_symbol;
    uint16_t flags;
    uint8_t optionals, function_params;
} SdkImgParam;

typedef struct SdkImgOverlay { uint32_t module, a, b; } SdkImgOverlay;

/* Where an exported symbol is: the modules that link a library with it, and since when. */
typedef struct SdkImgPlace {
    SdkImgList modules;
    uint32_t introduced, is_known;
} SdkImgPlace;

/* Half of the hash of a name, and its block, counted from 1. */
#define SDK_IMG_EXPORT_BLOCKS 0xffffu
static inline uint32_t sdk_img_export_slot(uint32_t hash, uint32_t block) { return (hash & 0xffff0000u) | (block + 1u); }

/* Open addressing, a power of two of slots, at least a quarter of them free. */
typedef struct SdkImgSlot {
    uint32_t hash;
    uint32_t owner;               /* module or nominal, 0 when the table has none */
    uint32_t key;                 /* string, or protocol id; 0: a free slot */
    uint32_t first, count;        /* in IDS; or the single id, and 1 */
} SdkImgSlot;

static const uint32_t sdk_img_elem_size[SDK_SEC_COUNT] = {
    [SDK_SEC_STRINGS] = 1, [SDK_SEC_MODULES] = sizeof(SdkImgModule),
    [SDK_SEC_DECLS] = sizeof(SdkImgDecl), [SDK_SEC_TYPES] = sizeof(SdkImgType),
    [SDK_SEC_IDS] = 4, [SDK_SEC_TREES] = 1, [SDK_SEC_BODIES] = 1,
    [SDK_SEC_FOREIGN] = sizeof(SdkImgForeign), [SDK_SEC_SYMBOLS] = sizeof(SdkImgSymbol),
    [SDK_SEC_CONFORMANCES] = sizeof(SdkImgConformance), [SDK_SEC_OVERLAYS] = sizeof(SdkImgOverlay),
    [SDK_SEC_PARAMS] = sizeof(SdkImgParam), [SDK_SEC_GENERICS] = 1,
    [SDK_SEC_MODE_NAMES] = sizeof(SdkImgModeName),
    [SDK_SEC_EXPORTS] = 1, [SDK_SEC_EXPORT_BLOCKS] = 4, [SDK_SEC_EXPORT_SLOTS] = 4,
    [SDK_SEC_PLACES] = sizeof(SdkImgPlace),
    [SDK_SEC_H_OPERATOR] = sizeof(SdkImgSlot), [SDK_SEC_H_C_NAME] = sizeof(SdkImgSlot),
    [SDK_SEC_H_TOP] = sizeof(SdkImgSlot), [SDK_SEC_H_MODULE_TOP] = sizeof(SdkImgSlot),
    [SDK_SEC_H_MEMBER] = sizeof(SdkImgSlot), [SDK_SEC_H_ANY_MEMBER] = sizeof(SdkImgSlot),
    [SDK_SEC_H_SELECTOR] = sizeof(SdkImgSlot), [SDK_SEC_H_MODULE] = sizeof(SdkImgSlot),
    [SDK_SEC_H_MANGLED] = sizeof(SdkImgSlot), [SDK_SEC_H_OBJC_CLASS] = sizeof(SdkImgSlot),
    [SDK_SEC_H_CONFORMS] = sizeof(SdkImgSlot),
};

/* Eight bytes at a time: names are short, and the writer hashes tens of millions of them. */
static inline uint64_t sdk_img_hash64(const void *data, size_t len) {
    const unsigned char *p = data;
    uint64_t h = 0x9e3779b97f4a7c15ull ^ len;
    while (len >= 8) {
        uint64_t w;
        memcpy(&w, p, 8);
        h = (h ^ w) * 0xff51afd7ed558ccdull;
        h ^= h >> 32;
        p += 8;
        len -= 8;
    }
    uint64_t w = 0;
    if (len & 4u) { uint32_t v; memcpy(&v, p, 4); w = v; p += 4; }
    if (len & 2u) { uint16_t v; memcpy(&v, p, 2); w |= (uint64_t)v << ((len & 4u) * 8u); p += 2; }
    if (len & 1u) { w |= (uint64_t)*p << ((len & 6u) * 8u); }
    h = (h ^ w) * 0xc4ceb9fe1a85ec53ull;
    return h ^ (h >> 29);
}

static inline uint32_t sdk_img_hash(uint32_t owner, StrView key) {
    uint64_t h = sdk_img_hash64(key.ptr, key.len) + owner * 0x9e3779b97f4a7c15ull;
    h *= 0xff51afd7ed558ccdull;
    return (uint32_t)(h >> 32);
}

static inline uint32_t sdk_img_hash_ids(uint32_t owner, uint32_t key) {
    uint64_t h = (((uint64_t)owner << 32) | key) * 0xff51afd7ed558ccdull;
    h = (h ^ (h >> 33)) * 0xc4ceb9fe1a85ec53ull;
    return (uint32_t)(h >> 32);
}

static inline uint64_t sdk_img_checksum(const SdkImgHeader *h) {
    SdkImgHeader copy = *h;
    copy.checksum = 0;
    return sdk_img_hash64(&copy, sizeof(copy));
}

#endif /* SDK_IMAGE_FORMAT_H */
