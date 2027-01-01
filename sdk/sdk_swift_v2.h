#ifndef SDK_SWIFT_V2_H
#define SDK_SWIFT_V2_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Binary format RSWK2 (little-endian, 8-byte aligned sections, mmap-ready). */
#define SDK_V2_MAGIC      "RSWK2"
#define SDK_V2_VERSION    2u
#define SDK_V2_EMPTY_SLOT 0xFFFFFFFFu

/* Type kinds (compatible with RSWK1). */
typedef enum SdkV2TypeKind {
    SDK_V2_TYPE_STRUCT    = 1,
    SDK_V2_TYPE_ENUM      = 2,
    SDK_V2_TYPE_CLASS     = 3,
    SDK_V2_TYPE_PROTOCOL  = 4,
    SDK_V2_TYPE_TYPEALIAS = 5,
    SDK_V2_TYPE_ACTOR     = 6,
} SdkV2TypeKind;

/* Type flags (compatible with RSWK1, extended for RSWK2). */
enum {
    SDK_V2_TYPE_FLAG_FROZEN           = 1u << 0,
    SDK_V2_TYPE_FLAG_GENERIC          = 1u << 1,
    SDK_V2_TYPE_FLAG_MAIN_ACTOR       = 1u << 2,
    SDK_V2_TYPE_FLAG_PROPERTY_WRAPPER = 1u << 3,
    SDK_V2_TYPE_FLAG_OBJC             = 1u << 4,
    SDK_V2_TYPE_FLAG_SENDABLE         = 1u << 5,
    SDK_V2_TYPE_FLAG_NONCOPYABLE      = 1u << 6,
    SDK_V2_TYPE_FLAG_HAS_ORIG_MOD     = 1u << 7,
    SDK_V2_TYPE_FLAG_FINAL            = 1u << 8,
    SDK_V2_TYPE_FLAG_OPEN             = 1u << 9,
    SDK_V2_TYPE_FLAG_FROM_C_HEADER    = 1u << 10,
    SDK_V2_TYPE_FLAG_TBD_VERIFIED     = 1u << 11,
};

/* Member kinds (compatible with RSWK1). */
typedef enum SdkV2MemberKind {
    SDK_V2_MEMBER_INIT      = 1,
    SDK_V2_MEMBER_FUNC      = 2,
    SDK_V2_MEMBER_VAR       = 3,
    SDK_V2_MEMBER_LET       = 4,
    SDK_V2_MEMBER_SUBSCRIPT = 5,
    SDK_V2_MEMBER_CASE      = 6,
    SDK_V2_MEMBER_TYPEALIAS = 7,
    SDK_V2_MEMBER_OPERATOR  = 8,
} SdkV2MemberKind;

/* Member flags (compatible with RSWK1). */
enum {
    SDK_V2_MEM_FLAG_STATIC          = 1u << 0,
    SDK_V2_MEM_FLAG_MUTATING        = 1u << 1,
    SDK_V2_MEM_FLAG_THROWING        = 1u << 2,
    SDK_V2_MEM_FLAG_ASYNC           = 1u << 3,
    SDK_V2_MEM_FLAG_INLINABLE       = 1u << 4,
    SDK_V2_MEM_FLAG_MAIN_ACTOR      = 1u << 5,
    SDK_V2_MEM_FLAG_DISFAVORED      = 1u << 6,
    SDK_V2_MEM_FLAG_NONMUTATING_SET = 1u << 7,
    SDK_V2_MEM_FLAG_HAS_SETTER      = 1u << 8,
    SDK_V2_MEM_FLAG_OPTIONAL_INIT   = 1u << 9,
    SDK_V2_MEM_FLAG_CLASS_MEMBER    = 1u << 10,
    SDK_V2_MEM_FLAG_RETHROWS        = 1u << 11,
};

/* ObjC class flags. */
enum {
    SDK_V2_OBJC_FLAG_PROTOCOL     = 1u << 0,
    SDK_V2_OBJC_FLAG_TBD_VERIFIED = 1u << 1,
};

/* ObjC property flags. */
enum {
    SDK_V2_OBJC_PROP_READONLY  = 1u << 0,
    SDK_V2_OBJC_PROP_CLASS     = 1u << 1,
    SDK_V2_OBJC_PROP_COPY      = 1u << 2,
    SDK_V2_OBJC_PROP_STRONG    = 1u << 3,
    SDK_V2_OBJC_PROP_WEAK      = 1u << 4,
    SDK_V2_OBJC_PROP_ASSIGN    = 1u << 5,
    SDK_V2_OBJC_PROP_NONATOMIC = 1u << 6,
    SDK_V2_OBJC_PROP_NULLABLE  = 1u << 7,
};

/* ObjC selector flags. */
enum {
    SDK_V2_OBJC_SEL_CLASS    = 1u << 0,
    SDK_V2_OBJC_SEL_OPTIONAL = 1u << 1,
    SDK_V2_OBJC_SEL_GETTER   = 1u << 2,
    SDK_V2_OBJC_SEL_SETTER   = 1u << 3,
    SDK_V2_OBJC_SEL_CATEGORY = 1u << 4,
};

/* ABI kinds (compatible with RSWK1). */
typedef enum SdkV2AbiKind {
    SDK_V2_ABI_NOMINAL        = 1,
    SDK_V2_ABI_DESCRIPTOR     = 2,
    SDK_V2_ABI_ACCESSOR       = 3,
    SDK_V2_ABI_INIT           = 4,
    SDK_V2_ABI_FUNC           = 5,
    SDK_V2_ABI_GETTER         = 6,
    SDK_V2_ABI_SETTER         = 7,
    SDK_V2_ABI_PROTO_DESC     = 8,
    SDK_V2_ABI_PROTO_WITNESS  = 9,
    SDK_V2_ABI_CONFORMANCE    = 10,
    SDK_V2_ABI_METHOD_DESC    = 11,
    SDK_V2_ABI_DISPATCH_THUNK = 12,
    SDK_V2_ABI_OPAQUE_DESC    = 13,
    SDK_V2_ABI_PROTO_BASE     = 14,
    SDK_V2_ABI_ASSOC_TYPE     = 15,
    SDK_V2_ABI_OBJC_CLASS     = 16,
} SdkV2AbiKind;

typedef struct SdkV2Header {
    char     magic[5];
    uint8_t  pad[3];
    uint32_t version;
    uint32_t flags;
    uint32_t sdk_ver_off;
    uint32_t swift_ver_off;
    uint32_t target_off;

    /* Table element counts */
    uint32_t nmodules;
    uint32_t nreexports;
    uint32_t ntypes;
    uint32_t nmembers;
    uint32_t nfuncs;
    uint32_t nobjc_classes;
    uint32_t nobjc_props;
    uint32_t nobjc_sels;
    uint32_t nabi;
    uint32_t reserved0;

    /* Open-addressing hash table capacities (all powers of 2) */
    uint32_t mod_ht_cap;
    uint32_t type_ht_cap;
    uint32_t member_ht_cap;
    uint32_t func_ht_cap;
    uint32_t objc_class_ht_cap;
    uint32_t objc_prop_ht_cap;
    uint32_t objc_sel_ht_cap;
    uint32_t objc_csel_ht_cap;
    uint32_t abi_ht_cap;

    /* 8-byte aligned section offsets */
    uint32_t modules_off;
    uint32_t reexports_off;
    uint32_t types_off;
    uint32_t members_off;
    uint32_t funcs_off;
    uint32_t objc_classes_off;
    uint32_t objc_props_off;
    uint32_t objc_sels_off;
    uint32_t objc_sel_by_name_off;
    uint32_t abi_off;

    uint32_t mod_ht_off;
    uint32_t type_ht_off;
    uint32_t member_ht_off;
    uint32_t func_ht_off;
    uint32_t objc_class_ht_off;
    uint32_t objc_prop_ht_off;
    uint32_t objc_sel_ht_off;
    uint32_t objc_csel_ht_off;
    uint32_t abi_ht_off;

    uint32_t strtab_off;
    uint32_t strtab_size;
    uint32_t reserved1;
} SdkV2Header;

typedef struct SdkV2Module {
    uint32_t name_off;
    uint32_t reexport_start;
    uint32_t reexport_count;
    uint32_t type_start;
    uint32_t type_count;
    uint32_t func_start;
    uint32_t func_count;
    uint32_t objc_class_start;
    uint32_t objc_class_count;
    uint32_t flags;
} SdkV2Module;

typedef struct SdkV2Type {
    uint32_t mod_idx;
    uint32_t orig_mod_off;        /* @_originallyDefinedIn module or 0 (= mod_idx) */
    uint32_t parent_type_idx;     /* enclosing type index or SDK_V2_EMPTY_SLOT */
    uint32_t name_off;            /* short name ("State", "Storage") */
    uint32_t full_name_off;       /* module-qualified name ("Text.Storage") */
    uint32_t kind;                /* SdkV2TypeKind */
    uint32_t flags;               /* SDK_V2_TYPE_FLAG_* */
    uint32_t generic_params_off;  /* "<Value>" or "" */
    uint32_t conformances_off;    /* comma-separated protocol/superclass names */
    uint32_t underlying_type_off; /* for typealias */
    uint32_t avail_ios_off;       /* e.g. "13.0" or "" */
    uint32_t member_start;
    uint32_t member_count;
    uint32_t objc_class_idx;      /* linked SdkV2ObjcClass index or SDK_V2_EMPTY_SLOT */
} SdkV2Type;

typedef struct SdkV2Member {
    uint32_t type_idx;
    uint32_t mod_idx;             /* declaring module (may differ for extensions) */
    uint32_t name_off;            /* base name ("init", "wrappedValue", "append") */
    uint32_t kind;                /* SdkV2MemberKind */
    uint32_t flags;               /* SDK_V2_MEM_FLAG_* */
    uint32_t sig_off;             /* compact signature summary */
    uint32_t param_labels_off;    /* colon-separated labels, e.g. "action:label:" */
    uint32_t param_types_off;     /* semicolon-separated param types */
    uint32_t return_type_off;     /* return or property type string */
    uint32_t generic_params_off;  /* "<S>" or "" */
    uint32_t avail_ios_off;       /* e.g. "13.0" or "" */
} SdkV2Member;

typedef struct SdkV2Func {
    uint32_t mod_idx;
    uint32_t name_off;
    uint32_t flags;               /* SDK_V2_MEM_FLAG_* */
    uint32_t sig_off;             /* compact signature summary */
    uint32_t param_labels_off;
    uint32_t param_types_off;
    uint32_t return_type_off;
    uint32_t generic_params_off;
    uint32_t avail_ios_off;
    uint32_t mangled_sym_off;
    uint32_t verified;
} SdkV2Func;

typedef struct SdkV2ObjcClass {
    uint32_t mod_idx;
    uint32_t name_off;
    uint32_t super_name_off;      /* "" if root class or protocol */
    uint32_t super_idx;           /* index in objc_classes[] or SDK_V2_EMPTY_SLOT */
    uint32_t protocols_off;       /* comma-separated protocol names */
    uint32_t flags;               /* SDK_V2_OBJC_FLAG_* */
    uint32_t prop_start;
    uint32_t prop_count;
    uint32_t sel_start;
    uint32_t sel_count;
} SdkV2ObjcClass;

typedef struct SdkV2ObjcProp {
    uint32_t class_idx;
    uint32_t name_off;
    uint32_t type_off;
    uint32_t getter_off;
    uint32_t setter_off;          /* "" if readonly */
    uint32_t flags;               /* SDK_V2_OBJC_PROP_* */
} SdkV2ObjcProp;

typedef struct SdkV2ObjcSel {
    uint32_t class_idx;
    uint32_t name_off;            /* ObjC selector, e.g. "viewDidLoad" or "initWithFrame:" */
    uint32_t ret_type_off;
    uint32_t sig_off;             /* full method signature summary */
    uint32_t flags;               /* SDK_V2_OBJC_SEL_* */
} SdkV2ObjcSel;

typedef struct SdkV2AbiEntry {
    uint32_t key_off;
    uint32_t sym_off;
    uint32_t dylib_off;
    uint32_t kind;                /* SdkV2AbiKind */
    uint32_t verified;            /* 1 if confirmed in SDK .tbd / symmap */
} SdkV2AbiEntry;

/* Single-entry open-addressing hash slot. */
typedef struct SdkV2HtSlot1 {
    uint32_t index;               /* SDK_V2_EMPTY_SLOT when empty */
    uint32_t hash_hi;             /* upper 32 bits of 64-bit FNV-1a */
} SdkV2HtSlot1;

/* Contiguous-range open-addressing hash slot. */
typedef struct SdkV2HtSlotN {
    uint32_t start;               /* SDK_V2_EMPTY_SLOT when empty */
    uint32_t count;
    uint32_t hash_hi;
} SdkV2HtSlotN;

/* Layout section magic & version (stored at hdr->reserved1 when present). */
#define SDK_V2_LAYOUT_MAGIC   "RLYT"
#define SDK_V2_LAYOUT_VERSION 1u

/* Layout flags (SdkV2Layout.flags). */
enum {
    SDK_V2_LAYOUT_FLAG_POD         = 1u << 0, /* _isPOD(T.self) == true */
    SDK_V2_LAYOUT_FLAG_RESILIENT   = 1u << 1, /* non-@frozen resilient library type */
    SDK_V2_LAYOUT_FLAG_REFERENCE   = 1u << 2, /* class / reference type (size == 8) */
    SDK_V2_LAYOUT_FLAG_EXTRA_INHAB = 1u << 3, /* MemoryLayout<T?>.size == MemoryLayout<T>.size */
};

typedef struct SdkV2LayoutSectionHeader {
    char     magic[4];            /* "RLYT" */
    uint32_t version;             /* 1 */
    uint32_t nlayouts;            /* number of SdkV2Layout entries */
    uint32_t layout_ht_cap;       /* pow2 capacity for (mod_idx, name) -> layout_idx */
    uint32_t type_ht_cap;         /* pow2 capacity for (type_idx) -> layout_idx */
    uint32_t layouts_off;         /* relative to file base, 8-byte aligned */
    uint32_t layout_ht_off;       /* relative to file base, 8-byte aligned */
    uint32_t type_ht_off;         /* relative to file base, 8-byte aligned */
} SdkV2LayoutSectionHeader;

typedef struct SdkV2Layout {
    uint32_t mod_idx;
    uint32_t type_idx;            /* matching SdkV2Type index or SDK_V2_EMPTY_SLOT */
    uint32_t name_off;            /* type name string offset in strtab */
    uint32_t size;                /* MemoryLayout<T>.size */
    uint32_t align;               /* MemoryLayout<T>.alignment */
    uint32_t stride;              /* MemoryLayout<T>.stride */
    uint32_t is_pod;              /* 1 if _isPOD(T.self) else 0 */
    uint32_t is_resilient;        /* 1 if resilient (non-@frozen) else 0 */
    uint32_t flags;               /* SDK_V2_LAYOUT_FLAG_* */
    uint32_t reserved;            /* 0 */
} SdkV2Layout;

_Static_assert(sizeof(SdkV2Header) == 192, "SdkV2Header size mismatch");
_Static_assert(sizeof(SdkV2Module) == 40, "SdkV2Module size mismatch");
_Static_assert(sizeof(SdkV2Type) == 56, "SdkV2Type size mismatch");
_Static_assert(sizeof(SdkV2Member) == 44, "SdkV2Member size mismatch");
_Static_assert(sizeof(SdkV2Func) == 44, "SdkV2Func size mismatch");
_Static_assert(sizeof(SdkV2ObjcClass) == 40, "SdkV2ObjcClass size mismatch");
_Static_assert(sizeof(SdkV2ObjcProp) == 24, "SdkV2ObjcProp size mismatch");
_Static_assert(sizeof(SdkV2ObjcSel) == 20, "SdkV2ObjcSel size mismatch");
_Static_assert(sizeof(SdkV2AbiEntry) == 20, "SdkV2AbiEntry size mismatch");
_Static_assert(sizeof(SdkV2HtSlot1) == 8, "SdkV2HtSlot1 size mismatch");
_Static_assert(sizeof(SdkV2HtSlotN) == 12, "SdkV2HtSlotN size mismatch");
_Static_assert(sizeof(SdkV2LayoutSectionHeader) == 32, "SdkV2LayoutSectionHeader size mismatch");
_Static_assert(sizeof(SdkV2Layout) == 40, "SdkV2Layout size mismatch");

typedef struct SdkSwiftV2 {
    const uint8_t        *base;
    size_t                size;
    int                   fd;
    const SdkV2Header    *hdr;
    const SdkV2Module    *modules;
    const uint32_t       *reexports;
    const SdkV2Type      *types;
    const SdkV2Member    *members;
    const SdkV2Func      *funcs;
    const SdkV2ObjcClass *objc_classes;
    const SdkV2ObjcProp  *objc_props;
    const SdkV2ObjcSel   *objc_sels;
    const uint32_t       *objc_sel_by_name;
    const SdkV2AbiEntry  *abi;
    const SdkV2HtSlot1   *mod_ht;
    const SdkV2HtSlot1   *type_ht;
    const SdkV2HtSlotN   *member_ht;
    const SdkV2HtSlotN   *func_ht;
    const SdkV2HtSlot1   *objc_class_ht;
    const SdkV2HtSlot1   *objc_prop_ht;
    const SdkV2HtSlotN   *objc_sel_ht;
    const SdkV2HtSlot1   *objc_csel_ht;
    const SdkV2HtSlot1   *abi_ht;
    const char           *strtab;
    uint32_t              strtab_size;
    /* Optional empirical layout section (hdr->reserved1 != 0). */
    const SdkV2LayoutSectionHeader *layout_hdr;
    const SdkV2Layout              *layouts;
    const SdkV2HtSlot1             *layout_ht;
    const SdkV2HtSlot1             *layout_type_ht;
} SdkSwiftV2;

/* Zero-copy mmap open/close. */
SdkSwiftV2 *sdk_v2_open(const char *path);
void        sdk_v2_close(SdkSwiftV2 *sdk);

/* Safe string table lookup (returns "" for out-of-bounds offset). */
const char *sdk_v2_str(const SdkSwiftV2 *sdk, uint32_t off);

/* Metadata helpers. */
const SdkV2Module *sdk_v2_find_module(const SdkSwiftV2 *sdk, const char *mod, uint32_t *out_idx);
const char        *sdk_v2_type_module(const SdkSwiftV2 *sdk, const SdkV2Type *t);
const char        *sdk_v2_type_orig_module(const SdkSwiftV2 *sdk, const SdkV2Type *t);
const SdkV2Type   *sdk_v2_type_parent(const SdkSwiftV2 *sdk, const SdkV2Type *t);

/* O(1) Swift type, member, and free function lookups (follow @_exported re-exports). */
const SdkV2Type   *sdk_v2_find_type(const SdkSwiftV2 *sdk, const char *mod, const char *name);
const SdkV2Member *sdk_v2_find_member(const SdkSwiftV2 *sdk, const char *mod,
                                      const char *type_name, const char *member_name);
const SdkV2Member *sdk_v2_find_members(const SdkSwiftV2 *sdk, const char *mod,
                                       const char *type_name, const char *member_name,
                                       size_t *out_count);
const SdkV2Member *sdk_v2_find_member_in_type(const SdkSwiftV2 *sdk, uint32_t type_idx,
                                              const char *member_name, size_t *out_count);
const SdkV2Member *sdk_v2_type_members(const SdkSwiftV2 *sdk, const SdkV2Type *t, size_t *out_count);

const SdkV2Func   *sdk_v2_find_func(const SdkSwiftV2 *sdk, const char *mod, const char *name);
const SdkV2Func   *sdk_v2_find_funcs(const SdkSwiftV2 *sdk, const char *mod,
                                     const char *name, size_t *out_count);

/* O(1) ObjC class, property, and selector lookups. */
const SdkV2ObjcClass *sdk_v2_find_objc_class(const SdkSwiftV2 *sdk, const char *name);
const SdkV2ObjcClass *sdk_v2_objc_superclass(const SdkSwiftV2 *sdk, const SdkV2ObjcClass *cls);
bool                  sdk_v2_is_objc_subclass(const SdkSwiftV2 *sdk, const char *sub_name,
                                              const char *super_name);
const SdkV2ObjcProp  *sdk_v2_find_objc_prop(const SdkSwiftV2 *sdk, const char *class_name,
                                            const char *prop_name, bool walk_super);
const SdkV2ObjcSel   *sdk_v2_find_objc_class_selector(const SdkSwiftV2 *sdk, const char *class_name,
                                                      const char *selector, bool walk_super);
const uint32_t       *sdk_v2_find_objc_selectors(const SdkSwiftV2 *sdk, const char *selector,
                                                 size_t *out_count);
const SdkV2ObjcProp  *sdk_v2_objc_class_props(const SdkSwiftV2 *sdk, const SdkV2ObjcClass *cls,
                                              size_t *out_count);
const SdkV2ObjcSel   *sdk_v2_objc_class_sels(const SdkSwiftV2 *sdk, const SdkV2ObjcClass *cls,
                                             size_t *out_count);

/* O(1) ABI symbol lookup. */
const SdkV2AbiEntry *sdk_v2_find_abi(const SdkSwiftV2 *sdk, const char *key);

/* O(1) empirical Swift MemoryLayout table lookups (return false if unavailable). */
bool               sdk_v2_type_layout(const SdkSwiftV2 *s, uint32_t type_idx, SdkV2Layout *out);
bool               sdk_v2_find_layout(const SdkSwiftV2 *s, const char *mod, const char *name,
                                      SdkV2Layout *out);
bool               sdk_v2_lookup_objc_layout(const SdkSwiftV2 *sdk, const char *name,
                                             SdkV2Layout *out);
uint32_t           sdk_v2_layout_count(const SdkSwiftV2 *s);
const SdkV2Layout *sdk_v2_layout_at(const SdkSwiftV2 *s, uint32_t idx);

/* Verified built-in arm64 Swift 6.4.4 (iOS 27.3 / macOS 27.3) SDK type table.
 * Provides exact empirical MemoryLayout<T> (size/align/stride + Optional layout),
 * POD/resilient/extra-inhabitant flags, verified metadata/accessor symbols, and
 * verified Swift 6 protocol conformances even when no RSWK2 file is loaded or when
 * an entry is missing from the mmap'd binary. */
typedef struct SdkV2BuiltinType {
    const char *module;       /* canonical module name, e.g. "SwiftUI" */
    const char *name;         /* short or generic type name, e.g. "Range<Int>" */
    uint32_t    kind;         /* SdkV2TypeKind */
    uint32_t    size;         /* MemoryLayout<T>.size */
    uint32_t    align;        /* MemoryLayout<T>.alignment */
    uint32_t    stride;       /* MemoryLayout<T>.stride */
    uint32_t    opt_size;     /* MemoryLayout<T?>.size */
    uint32_t    opt_align;    /* MemoryLayout<T?>.alignment */
    uint32_t    opt_stride;   /* MemoryLayout<T?>.stride */
    uint32_t    is_pod;       /* 1 if _isPOD(T.self) else 0 */
    uint32_t    is_resilient; /* 1 if non-@frozen resilient library type */
    uint32_t    flags;        /* SDK_V2_LAYOUT_FLAG_* */
    const char *metadata_sym; /* verified $s...N metadata or $s...Ma accessor symbol */
    const char *conformances; /* verified Swift 6 comma-separated protocol names */
} SdkV2BuiltinType;

size_t                  sdk_v2_builtin_type_count(void);
const SdkV2BuiltinType *sdk_v2_builtin_type_at(size_t idx);
const SdkV2BuiltinType *sdk_v2_find_builtin_type(const char *mod, const char *name);
bool                    sdk_v2_builtin_layout(const char *mod, const char *name, SdkV2Layout *out);
bool                    sdk_v2_builtin_conforms(const char *mod, const char *name, const char *proto);
const char             *sdk_v2_builtin_metadata_sym(const char *mod, const char *name);

#ifdef __cplusplus
}
#endif

#endif /* SDK_SWIFT_V2_H */
