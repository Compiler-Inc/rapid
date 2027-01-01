#ifndef SDK_SWIFT_H
#define SDK_SWIFT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Binary format RSWK1 (little-endian, 8-byte aligned, mmap-ready). */
#define SDK_SWIFT_MAGIC "RSWK1"
#define SDK_SWIFT_VERSION 1u
#define SDK_SWIFT_EMPTY_SLOT 0xFFFFFFFFu

typedef enum SdkTypeKind {
    SDK_TYPE_STRUCT    = 1,
    SDK_TYPE_ENUM      = 2,
    SDK_TYPE_CLASS     = 3,
    SDK_TYPE_PROTOCOL  = 4,
    SDK_TYPE_TYPEALIAS = 5,
    SDK_TYPE_ACTOR     = 6,
} SdkTypeKind;

enum {
    SDK_TYPE_FLAG_FROZEN           = 1u << 0,
    SDK_TYPE_FLAG_GENERIC          = 1u << 1,
    SDK_TYPE_FLAG_MAIN_ACTOR       = 1u << 2,
    SDK_TYPE_FLAG_PROPERTY_WRAPPER = 1u << 3,
    SDK_TYPE_FLAG_OBJC             = 1u << 4,
    SDK_TYPE_FLAG_SENDABLE         = 1u << 5,
    SDK_TYPE_FLAG_NONCOPYABLE      = 1u << 6,
    SDK_TYPE_FLAG_HAS_ORIG_MOD     = 1u << 7,
    SDK_TYPE_FLAG_FINAL            = 1u << 8,
    SDK_TYPE_FLAG_OPEN             = 1u << 9,
};

typedef enum SdkMemberKind {
    SDK_MEMBER_INIT      = 1,
    SDK_MEMBER_FUNC      = 2,
    SDK_MEMBER_VAR       = 3,
    SDK_MEMBER_LET       = 4,
    SDK_MEMBER_SUBSCRIPT = 5,
    SDK_MEMBER_CASE      = 6,
    SDK_MEMBER_TYPEALIAS = 7,
    SDK_MEMBER_OPERATOR  = 8,
} SdkMemberKind;

enum {
    SDK_MEM_FLAG_STATIC         = 1u << 0,
    SDK_MEM_FLAG_MUTATING       = 1u << 1,
    SDK_MEM_FLAG_THROWING       = 1u << 2,
    SDK_MEM_FLAG_ASYNC          = 1u << 3,
    SDK_MEM_FLAG_INLINABLE      = 1u << 4,
    SDK_MEM_FLAG_MAIN_ACTOR     = 1u << 5,
    SDK_MEM_FLAG_DISFAVORED     = 1u << 6,
    SDK_MEM_FLAG_NONMUTATING_SET= 1u << 7,
    SDK_MEM_FLAG_HAS_SETTER     = 1u << 8,
    SDK_MEM_FLAG_OPTIONAL_INIT  = 1u << 9,
    SDK_MEM_FLAG_CLASS_MEMBER   = 1u << 10,
    SDK_MEM_FLAG_RETHROWS       = 1u << 11,
};

typedef enum SdkAbiKind {
    SDK_ABI_NOMINAL        = 1,
    SDK_ABI_DESCRIPTOR     = 2,
    SDK_ABI_ACCESSOR       = 3,
    SDK_ABI_INIT           = 4,
    SDK_ABI_FUNC           = 5,
    SDK_ABI_GETTER         = 6,
    SDK_ABI_SETTER         = 7,
    SDK_ABI_PROTO_DESC     = 8,
    SDK_ABI_PROTO_WITNESS  = 9,
    SDK_ABI_CONFORMANCE    = 10,
    SDK_ABI_METHOD_DESC    = 11,
    SDK_ABI_DISPATCH_THUNK = 12,
    SDK_ABI_OPAQUE_DESC    = 13,
    SDK_ABI_PROTO_BASE     = 14,
    SDK_ABI_ASSOC_TYPE     = 15,
} SdkAbiKind;

typedef struct SdkHeader {
    char     magic[5];
    uint8_t  pad[3];
    uint32_t version;
    uint32_t flags;
    uint32_t sdk_ver_off;
    uint32_t swift_ver_off;
    uint32_t target_off;
    uint32_t nmodules;
    uint32_t nreexports;
    uint32_t ntypes;
    uint32_t nmembers;
    uint32_t nfuncs;
    uint32_t nabi;
    uint32_t type_ht_cap;
    uint32_t member_ht_cap;
    uint32_t func_ht_cap;
    uint32_t abi_ht_cap;
    uint32_t modules_off;
    uint32_t reexports_off;
    uint32_t types_off;
    uint32_t members_off;
    uint32_t funcs_off;
    uint32_t abi_off;
    uint32_t type_ht_off;
    uint32_t member_ht_off;
    uint32_t func_ht_off;
    uint32_t abi_ht_off;
    uint32_t strtab_off;
    uint32_t strtab_size;
    uint32_t reserved;
} SdkHeader;

typedef struct SdkTableModule {
    uint32_t name_off;
    uint32_t reexport_start;
    uint32_t reexport_count;
    uint32_t type_start;
    uint32_t type_count;
    uint32_t func_start;
    uint32_t func_count;
    uint32_t flags;
} SdkTableModule;

typedef struct SdkType {
    uint32_t mod_idx;
    uint32_t orig_mod_off;       /* @_originallyDefinedIn module or 0 (= same as mod_idx) */
    uint32_t name_off;           /* short name ("Text", "Array") */
    uint32_t full_name_off;      /* qualified within module ("Text.Storage") */
    uint32_t kind;               /* SdkTypeKind */
    uint32_t flags;              /* SDK_TYPE_FLAG_* */
    uint32_t generic_params_off; /* "<Element>" or "" */
    uint32_t conformances_off;   /* comma-separated protocol names */
    uint32_t underlying_type_off;/* for typealias */
    uint32_t avail_ios_off;      /* e.g. "13.0" or "" */
    uint32_t member_start;
    uint32_t member_count;
} SdkType;

typedef struct SdkMember {
    uint32_t type_idx;
    uint32_t mod_idx;            /* declaring module (may differ for extensions) */
    uint32_t name_off;           /* member base name ("init", "wrappedValue", "append") */
    uint32_t kind;               /* SdkMemberKind */
    uint32_t flags;              /* SDK_MEM_FLAG_* */
    uint32_t param_labels_off;   /* colon-separated labels, e.g. "action:label:" */
    uint32_t param_types_off;    /* semicolon-separated normalized param types */
    uint32_t return_type_off;    /* return or property type string */
    uint32_t generic_params_off; /* "<S>" or "" */
    uint32_t avail_ios_off;      /* e.g. "13.0" or "" */
} SdkMember;

typedef struct SdkFunc {
    uint32_t mod_idx;
    uint32_t name_off;
    uint32_t flags;              /* SDK_MEM_FLAG_* */
    uint32_t param_labels_off;
    uint32_t param_types_off;
    uint32_t return_type_off;
    uint32_t generic_params_off;
    uint32_t avail_ios_off;
    uint32_t mangled_sym_off;
} SdkFunc;

typedef struct SdkAbiEntry {
    uint32_t key_off;            /* e.g. "SwiftUI.Button.init(action:label:)" */
    uint32_t sym_off;            /* exact mangled symbol name */
    uint32_t dylib_off;          /* install name from SDK symmap */
    uint32_t kind;               /* SdkAbiKind */
    uint32_t verified;           /* 1 if confirmed in SDK symmap */
} SdkAbiEntry;

/* Single-entry hash slot (types, abi facts). */
typedef struct SdkHtSlot1 {
    uint32_t index;              /* SDK_SWIFT_EMPTY_SLOT when empty */
    uint32_t hash_hi;            /* upper 32 bits of 64-bit FNV-1a */
} SdkHtSlot1;

/* Contiguous-range hash slot (overloaded members, overloaded free funcs). */
typedef struct SdkHtSlotN {
    uint32_t start;              /* SDK_SWIFT_EMPTY_SLOT when empty */
    uint32_t count;
    uint32_t hash_hi;
} SdkHtSlotN;

_Static_assert(sizeof(SdkHeader) == 120, "SdkHeader size mismatch");
_Static_assert(sizeof(SdkTableModule) == 32, "SdkTableModule size mismatch");
_Static_assert(sizeof(SdkType) == 48, "SdkType size mismatch");
_Static_assert(sizeof(SdkMember) == 40, "SdkMember size mismatch");
_Static_assert(sizeof(SdkFunc) == 36, "SdkFunc size mismatch");
_Static_assert(sizeof(SdkAbiEntry) == 20, "SdkAbiEntry size mismatch");
_Static_assert(sizeof(SdkHtSlot1) == 8, "SdkHtSlot1 size mismatch");
_Static_assert(sizeof(SdkHtSlotN) == 12, "SdkHtSlotN size mismatch");

typedef struct SdkSwift {
    const uint8_t     *base;
    size_t             size;
    int                fd;
    const SdkHeader   *hdr;
    const SdkTableModule   *modules;
    const uint32_t    *reexports;
    const SdkType     *types;
    const SdkMember   *members;
    const SdkFunc     *funcs;
    const SdkAbiEntry *abi;
    const SdkHtSlot1  *type_ht;
    const SdkHtSlotN  *member_ht;
    const SdkHtSlotN  *func_ht;
    const SdkHtSlot1  *abi_ht;
    const char        *strtab;
    uint32_t           strtab_size;
} SdkSwift;

/* Open/close mmap'd SDK interface table (zero-copy, O(1) open). */
SdkSwift *sdk_open(const char *path);
void      sdk_close(SdkSwift *sdk);

/* Safe string lookup inside strtab. Returns "" for out-of-bounds offsets. */
const char *sdk_str(const SdkSwift *sdk, uint32_t off);

/* Module lookup and metadata helpers. */
const SdkTableModule *sdk_swift_find_module(const SdkSwift *sdk, const char *mod, uint32_t *out_idx);
const char      *sdk_type_orig_module(const SdkSwift *sdk, const SdkType *t);

/* O(1) primary lookups (follow @_exported import re-exports automatically). */
const SdkType   *sdk_find_type(const SdkSwift *sdk, const char *mod, const char *name);
const SdkMember *sdk_find_member(const SdkSwift *sdk, const char *mod,
                                 const char *type_name, const char *member_name);
const SdkFunc   *sdk_find_func(const SdkSwift *sdk, const char *mod, const char *name);

/* Full overload slice lookups (contiguous in members[] / funcs[]). */
const SdkMember *sdk_find_members(const SdkSwift *sdk, const char *mod,
                                  const char *type_name, const char *member_name,
                                  size_t *out_count);
const SdkMember *sdk_find_member_in_type(const SdkSwift *sdk, uint32_t type_idx,
                                         const char *member_name, size_t *out_count);
const SdkFunc   *sdk_find_funcs(const SdkSwift *sdk, const char *mod,
                                const char *name, size_t *out_count);
const SdkMember *sdk_type_members(const SdkSwift *sdk, const SdkType *t, size_t *out_count);

/* Exact verified Swift 6.4.4 ABI symbol lookup. */
const SdkAbiEntry *sdk_find_abi(const SdkSwift *sdk, const char *key);

#ifdef __cplusplus
}
#endif

#endif /* SDK_SWIFT_H */
