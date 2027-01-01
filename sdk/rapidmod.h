#ifndef RAPIDMOD_H
#define RAPIDMOD_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Binary format RMOD1 (little-endian, deterministic, mmap-ready). */
#define RMOD_MAGIC "RMOD1"
#define RMOD_VERSION 1u
#define RMOD_EMPTY_SLOT 0xFFFFFFFFu

/* Extended binary format RMOD2 (100% backwards-compatible RMOD1 prefix + RMX2 extension). */
#define RMOD2_MAGIC "RMOD2"
#define RMOD2_VERSION 2u
#define RMOD2_EXT_MAGIC "RMX2"

typedef enum RModDeclKind {
    RMOD_DECL_NONE      = 0,
    RMOD_DECL_STRUCT    = 1,
    RMOD_DECL_ENUM      = 2,
    RMOD_DECL_FUNC      = 3,
    RMOD_DECL_CONST     = 4,
    RMOD_DECL_PROTOCOL  = 5,
    RMOD_DECL_CLASS     = 6,
    RMOD_DECL_EXTENSION = 7,
    RMOD_DECL_TYPEALIAS = 8,
} RModDeclKind;

/* Flags for RModConst.flags */
enum {
    RMOD_CONST_FLAG_TYPEALIAS = 1u << 0,
    RMOD_CONST_FLAG_STATIC    = 1u << 1,
};

/* Flags for RModParam.flags (bits 0..2 match legacy comment). */
enum {
    RMOD_PARAM_INOUT       = 1u << 0,
    RMOD_PARAM_ESCAPING    = 1u << 1,
    RMOD_PARAM_HAS_DEFAULT = 1u << 2,
    RMOD_PARAM_SENDABLE    = 1u << 3,
    RMOD_PARAM_MAIN_ACTOR  = 1u << 4,
    RMOD_PARAM_AUTOCLOSURE = 1u << 5,
    RMOD_PARAM_VARIADIC    = 1u << 6,
    RMOD_PARAM_ASYNC       = 1u << 7,
    RMOD_PARAM_THROWING    = 1u << 8,
};

enum {
    RMOD_FUNC_STATIC   = 1u << 0,
    RMOD_FUNC_THROWING = 1u << 1,
    RMOD_FUNC_ASYNC    = 1u << 2,
    RMOD_FUNC_MUTATING = 1u << 3,
};

enum {
    RMOD_ENUM_FLAG_HAS_RAW_TYPE = 1u << 0,
    RMOD_ENUM_FLAG_INDIRECT     = 1u << 1,
    RMOD_ENUM_FLAG_FROZEN       = 1u << 2,
};

/* Unified RMOD2 Swift semantic & ABI flags (bits 0..3 match RMOD_FUNC_*). */
enum {
    RMOD2_FLAG_STATIC              = 1u << 0,
    RMOD2_FLAG_THROWS              = 1u << 1,
    RMOD2_FLAG_ASYNC               = 1u << 2,
    RMOD2_FLAG_MUTATING            = 1u << 3,
    RMOD2_FLAG_RETHROWS            = 1u << 4,
    RMOD2_FLAG_MAIN_ACTOR          = 1u << 5,
    RMOD2_FLAG_OBSERVABLE          = 1u << 6,
    RMOD2_FLAG_SENDABLE            = 1u << 7,
    RMOD2_FLAG_NONISOLATED         = 1u << 8,
    RMOD2_FLAG_FINAL               = 1u << 9,
    RMOD2_FLAG_OPEN                = 1u << 10,
    RMOD2_FLAG_ACTOR               = 1u << 11,
    RMOD2_FLAG_OVERRIDE            = 1u << 12,
    RMOD2_FLAG_COMPUTED            = 1u << 13,
    RMOD2_FLAG_HAS_GETTER          = 1u << 14,
    RMOD2_FLAG_HAS_SETTER          = 1u << 15,
    RMOD2_FLAG_FROZEN              = 1u << 16,
    RMOD2_FLAG_IS_VIEW             = 1u << 17,
    RMOD2_FLAG_OBJC                = 1u << 18,
    RMOD2_FLAG_CONSUMING           = 1u << 19,
    RMOD2_FLAG_BORROWING           = 1u << 20,
    RMOD2_FLAG_NONCOPYABLE         = 1u << 21,
    RMOD2_FLAG_ANY_OBJECT          = 1u << 22,
    RMOD2_FLAG_CONDITIONAL         = 1u << 23,
    RMOD2_FLAG_INIT_FAILABLE       = 1u << 24,
    RMOD2_FLAG_INIT_CONV           = 1u << 25,
    RMOD2_FLAG_INIT_REQUIRED       = 1u << 26,
    RMOD2_FLAG_TYPED_THROWS        = 1u << 27,
    RMOD2_FLAG_DISCARDABLE         = 1u << 28,
    RMOD2_FLAG_OBSERVATION_TRACKED = 1u << 29,
    RMOD2_FLAG_OBSERVATION_IGNORED = 1u << 30,
};
#define RMOD2_FLAG_OPTIONAL UINT32_C(0x80000000)

/* Generic parameter flags. */
enum {
    RMOD2_GPARAM_VARIADIC            = 1u << 0, /* parameter pack: each T */
    RMOD2_GPARAM_SUPPRESSED_COPYABLE = 1u << 1, /* ~Copyable */
    RMOD2_GPARAM_SUPPRESSED_ESCAPING = 1u << 2, /* ~Escapable */
};

/* Witness table flags. */
enum {
    RMOD2_WT_CONDITIONAL = 1u << 0,
    RMOD2_WT_EXTENSION   = 1u << 1,
    RMOD2_WT_SYNTHESIZED = 1u << 2,
};

typedef enum RModTagKind {
    RMOD_TAG_NO_PAYLOAD   = 0, /* raw/simple enum: tag only */
    RMOD_TAG_SINGLE_PYLD  = 1, /* single payload case (+ extra inhabitants) */
    RMOD_TAG_MULTI_PYLD   = 2, /* multiple payload cases (extra inhabitants / spare / tag byte) */
} RModTagKind;

typedef enum RMod2OwnerKind {
    RMOD2_OWNER_NONE       = 0,
    RMOD2_OWNER_STRUCT     = 1,
    RMOD2_OWNER_ENUM       = 2,
    RMOD2_OWNER_FUNC       = 3,
    RMOD2_OWNER_PROTOCOL   = 4,
    RMOD2_OWNER_PROTO_REQ  = 5,
    RMOD2_OWNER_CLASS      = 6,
    RMOD2_OWNER_VTABLE     = 7,
    RMOD2_OWNER_EXTENSION  = 8,
    RMOD2_OWNER_MEMBER     = 9,
} RMod2OwnerKind;

typedef enum RMod2MemberKind {
    RMOD2_MEMBER_FUNC       = 0,
    RMOD2_MEMBER_INIT       = 1,
    RMOD2_MEMBER_VAR        = 2,
    RMOD2_MEMBER_LET        = 3,
    RMOD2_MEMBER_SUBSCRIPT  = 4,
    RMOD2_MEMBER_TYPEALIAS  = 5,
    RMOD2_MEMBER_ASSOC_TYPE = 6,
    RMOD2_MEMBER_DEINIT     = 7,
} RMod2MemberKind;

typedef enum RMod2WrapperKind {
    RMOD2_WRAP_NONE                = 0,
    RMOD2_WRAP_STATE               = 1,  /* @State */
    RMOD2_WRAP_BINDING             = 2,  /* @Binding */
    RMOD2_WRAP_ENVIRONMENT         = 3,  /* @Environment */
    RMOD2_WRAP_ENVIRONMENT_OBJECT  = 4,  /* @EnvironmentObject */
    RMOD2_WRAP_STATE_OBJECT        = 5,  /* @StateObject */
    RMOD2_WRAP_OBSERVED_OBJECT     = 6,  /* @ObservedObject */
    RMOD2_WRAP_FOCUS_STATE         = 7,  /* @FocusState */
    RMOD2_WRAP_APP_STORAGE         = 8,  /* @AppStorage */
    RMOD2_WRAP_SCENE_STORAGE       = 9,  /* @SceneStorage */
    RMOD2_WRAP_BINDABLE            = 10, /* @Bindable */
    RMOD2_WRAP_NAMESPACE           = 11, /* @Namespace */
    RMOD2_WRAP_GESTURE_STATE       = 12, /* @GestureState */
    RMOD2_WRAP_OBSERVATION_TRACKED = 13, /* @ObservationTracked */
    RMOD2_WRAP_OBSERVATION_IGNORED = 14, /* @ObservationIgnored */
    RMOD2_WRAP_PUBLISHED           = 15, /* @Published */
    RMOD2_WRAP_CUSTOM              = 16,
} RMod2WrapperKind;

/* ---------- On-disk mmap-ready RMOD1 records (unchanged) ---------- */

typedef struct RModHeader {
    char     magic[5];
    uint8_t  pad[3];
    uint32_t version;
    uint32_t flags;
    uint64_t content_hash;       /* FNV-1a 64-bit over canonical ABI interface */
    uint32_t mod_name_off;
    uint32_t platform_off;
    uint32_t minos_off;
    uint32_t nimports;
    uint32_t nstructs;
    uint32_t nfields;
    uint32_t nenums;
    uint32_t nenum_cases;
    uint32_t nfuncs;
    uint32_t nparams;
    uint32_t nconsts;
    uint32_t decl_ht_cap;        /* power of 2 */
    uint32_t imports_off;        /* uint32_t[nimports] strtab offsets */
    uint32_t structs_off;
    uint32_t fields_off;
    uint32_t enums_off;
    uint32_t enum_cases_off;
    uint32_t funcs_off;
    uint32_t params_off;
    uint32_t consts_off;
    uint32_t decl_ht_off;
    uint32_t strtab_off;
    uint32_t strtab_size;
    uint32_t reserved;           /* RMOD1: 0; RMOD2: file offset of RMod2ExtHeader */
} RModHeader;

typedef struct RModField {
    uint32_t name_off;
    uint32_t type_off;
    uint32_t byte_offset;
    uint32_t size;
    uint32_t align;
    uint32_t is_let;             /* 1 if let, 0 if var */
} RModField;

typedef struct RModStruct {
    uint32_t name_off;
    uint32_t size;
    uint32_t align;
    uint32_t stride;
    uint32_t extra_inhabitants;
    uint32_t flags;
    uint32_t vwt_sym_off;        /* e.g. "_$s5Model5CountVWV" */
    uint32_t nominal_sym_off;    /* e.g. "_$s5Model5CountVMn" */
    uint32_t metadata_sym_off;   /* e.g. "_$s5Model5CountVN" */
    uint32_t conformances_off;   /* comma-separated protocol names */
    uint32_t field_start;
    uint32_t field_count;
} RModStruct;

typedef struct RModEnumCase {
    uint32_t name_off;
    uint32_t payload_type_off;   /* "" for no-payload case */
    uint32_t raw_value_off;      /* "" if not raw-valued */
    uint32_t tag;                /* discriminant / case index */
    uint32_t has_payload;        /* 1 if associated value, 0 otherwise */
    uint32_t payload_size;
} RModEnumCase;

typedef struct RModEnum {
    uint32_t name_off;
    uint32_t raw_type_off;       /* "" if no raw type */
    uint32_t size;
    uint32_t align;
    uint32_t stride;
    uint32_t extra_inhabitants;
    uint32_t tag_kind;           /* RModTagKind */
    uint32_t tag_byte_offset;
    uint32_t tag_size;           /* bytes used for discriminant */
    uint32_t num_payload_cases;
    uint32_t num_empty_cases;
    uint32_t flags;              /* RMOD_ENUM_FLAG_* */
    uint32_t vwt_sym_off;
    uint32_t nominal_sym_off;
    uint32_t metadata_sym_off;
    uint32_t conformances_off;
    uint32_t case_start;
    uint32_t case_count;
} RModEnum;

typedef struct RModParam {
    uint32_t label_off;          /* external label ("_" if unlabeled) */
    uint32_t name_off;           /* internal parameter name */
    uint32_t type_off;
    uint32_t flags;              /* 1 = inout, 2 = escaping, 4 = has_default */
} RModParam;

typedef struct RModFunc {
    uint32_t name_off;
    uint32_t return_type_off;
    uint32_t mangled_sym_off;
    uint32_t flags;              /* RMOD_FUNC_* */
    uint32_t param_start;
    uint32_t param_count;
} RModFunc;

typedef struct RModConst {
    uint32_t name_off;
    uint32_t type_off;
    uint32_t value_off;          /* canonical textual representation */
    uint32_t mangled_sym_off;
    uint32_t flags;
} RModConst;

typedef struct RModDeclRef {
    uint32_t name_off;           /* strtab offset; RMOD_EMPTY_SLOT when empty */
    uint32_t kind;               /* RModDeclKind */
    uint32_t index;              /* index in structs[]/enums[]/funcs[]/consts[]/protocols[]/classes[] */
    uint32_t hash_hi;            /* upper 32 bits of 64-bit FNV-1a */
} RModDeclRef;

/* ---------- On-disk mmap-ready RMOD2 extension records (RMX2) ---------- */

typedef struct RMod2ExtHeader {
    char     magic[4];           /* "RMX2" */
    uint32_t version;            /* RMOD2_VERSION (2) */
    uint32_t flags;
    uint32_t reserved0;
    uint64_t v2_content_hash;    /* FNV-1a 64-bit over full RMOD1 + RMOD2 ABI */
    uint32_t ngeneric_params;
    uint32_t nstruct_meta;
    uint32_t nenum_meta;
    uint32_t nfunc_meta;
    uint32_t nprotocols;
    uint32_t nproto_reqs;
    uint32_t nwitness_tables;
    uint32_t nclasses;
    uint32_t nclass_fields;
    uint32_t nvtable_entries;
    uint32_t nextensions;
    uint32_t nmembers;
    uint32_t next_params;
    uint32_t nview_props;
    uint32_t generic_params_off;
    uint32_t struct_meta_off;
    uint32_t enum_meta_off;
    uint32_t func_meta_off;
    uint32_t protocols_off;
    uint32_t proto_reqs_off;
    uint32_t witness_tables_off;
    uint32_t classes_off;
    uint32_t class_fields_off;
    uint32_t vtable_entries_off;
    uint32_t extensions_off;
    uint32_t members_off;
    uint32_t ext_params_off;
    uint32_t view_props_off;
    uint32_t reserved1;
    uint32_t reserved2;
} RMod2ExtHeader;

typedef struct RMod2GenericParam {
    uint32_t owner_kind;         /* RMod2OwnerKind */
    uint32_t owner_index;
    uint32_t param_index;
    uint32_t name_off;           /* e.g. "T", "U" */
    uint32_t constraints_off;    /* comma-separated, e.g. "Swift.Equatable,Swift.Sendable" */
    uint32_t flags;              /* RMOD2_GPARAM_* */
} RMod2GenericParam;

typedef struct RMod2StructMeta {
    uint32_t swift_flags;        /* RMOD2_FLAG_* */
    uint32_t generic_start;
    uint32_t generic_count;
    uint32_t where_clause_off;
    uint32_t member_start;       /* inline methods/computed props/static lets in members[] */
    uint32_t member_count;
    uint32_t view_prop_start;    /* SwiftUI View stored-property layouts in view_props[] */
    uint32_t view_prop_count;
    uint32_t reserved;
} RMod2StructMeta;

typedef struct RMod2EnumMeta {
    uint32_t swift_flags;        /* RMOD2_FLAG_* */
    uint32_t generic_start;
    uint32_t generic_count;
    uint32_t where_clause_off;
    uint32_t member_start;
    uint32_t member_count;
    uint32_t reserved;
} RMod2EnumMeta;

typedef struct RMod2FuncMeta {
    uint32_t swift_flags;        /* RMOD2_FLAG_* */
    uint32_t generic_start;
    uint32_t generic_count;
    uint32_t where_clause_off;
    uint32_t throws_type_off;    /* typed throws error type, or "" */
    uint32_t reserved;
} RMod2FuncMeta;

typedef struct RMod2Protocol {
    uint32_t name_off;
    uint32_t inherited_off;      /* comma-separated inherited protocols */
    uint32_t associated_types_off; /* comma-separated associatedtype names */
    uint32_t descriptor_sym_off; /* protocol descriptor symbol (e.g. _$s...Mp) */
    uint32_t where_clause_off;
    uint32_t flags;              /* RMOD2_FLAG_* */
    uint32_t generic_start;
    uint32_t generic_count;
    uint32_t req_start;          /* proto_reqs[] */
    uint32_t req_count;
    uint32_t wt_start;           /* witness_tables[] */
    uint32_t wt_count;
} RMod2Protocol;

typedef struct RMod2ProtoReq {
    uint32_t kind;               /* RMod2MemberKind */
    uint32_t name_off;
    uint32_t signature_off;      /* canonical requirement signature */
    uint32_t return_type_off;
    uint32_t req_sym_off;        /* requirement / dispatch thunk symbol */
    uint32_t flags;              /* RMOD2_FLAG_* */
    uint32_t generic_start;
    uint32_t generic_count;
    uint32_t where_clause_off;
    uint32_t param_start;        /* ext_params[] */
    uint32_t param_count;
} RMod2ProtoReq;

typedef struct RMod2WitnessTable {
    uint32_t conforming_type_off;
    uint32_t protocol_name_off;
    uint32_t symbol_off;         /* witness table / conformance descriptor symbol */
    uint32_t where_clause_off;
    uint32_t flags;              /* RMOD2_WT_* */
} RMod2WitnessTable;

typedef struct RMod2Class {
    uint32_t name_off;
    uint32_t superclass_off;     /* "" if root class */
    uint32_t conformances_off;   /* comma-separated */
    uint32_t nominal_sym_off;
    uint32_t metadata_sym_off;
    uint32_t class_size;
    uint32_t class_align;
    uint32_t flags;              /* RMOD2_FLAG_* */
    uint32_t generic_start;
    uint32_t generic_count;
    uint32_t where_clause_off;
    uint32_t field_start;        /* class_fields[] */
    uint32_t field_count;
    uint32_t vtable_start;       /* vtable_entries[] */
    uint32_t vtable_count;
    uint32_t reserved;
} RMod2Class;

typedef struct RMod2VTableEntry {
    uint32_t slot_index;         /* 0-based vtable slot index */
    uint32_t kind;               /* RMod2MemberKind */
    uint32_t name_off;
    uint32_t signature_off;
    uint32_t return_type_off;
    uint32_t mangled_sym_off;
    uint32_t flags;              /* RMOD2_FLAG_* */
    uint32_t generic_start;
    uint32_t generic_count;
    uint32_t param_start;        /* ext_params[] */
    uint32_t param_count;
    uint32_t reserved;
} RMod2VTableEntry;

typedef struct RMod2Extension {
    uint32_t extended_type_off;
    uint32_t conformances_off;   /* comma-separated added conformances */
    uint32_t where_clause_off;
    uint32_t flags;              /* RMOD2_FLAG_* */
    uint32_t generic_start;
    uint32_t generic_count;
    uint32_t member_start;       /* members[] */
    uint32_t member_count;
} RMod2Extension;

typedef struct RMod2Member {
    uint32_t kind;               /* RMod2MemberKind */
    uint32_t name_off;
    uint32_t type_or_ret_off;    /* property/let/typealias type, or return type */
    uint32_t signature_off;
    uint32_t mangled_sym_off;
    uint32_t setter_sym_off;
    uint32_t value_off;          /* constant value text for static let / let */
    uint32_t flags;              /* RMOD2_FLAG_* */
    uint32_t generic_start;
    uint32_t generic_count;
    uint32_t where_clause_off;
    uint32_t param_start;        /* ext_params[] */
    uint32_t param_count;
} RMod2Member;

typedef struct RMod2ViewProp {
    uint32_t name_off;
    uint32_t type_off;
    uint32_t wrapper_name_off;   /* e.g. "State", "Environment", "" */
    uint32_t byte_offset;
    uint32_t size;
    uint32_t align;
    uint32_t wrapper_kind;       /* RMod2WrapperKind */
    uint32_t is_let;             /* 1 if let, 0 if var */
} RMod2ViewProp;

_Static_assert(sizeof(RModHeader) == 120, "RModHeader size mismatch");
_Static_assert(sizeof(RModField) == 24, "RModField size mismatch");
_Static_assert(sizeof(RModStruct) == 48, "RModStruct size mismatch");
_Static_assert(sizeof(RModEnumCase) == 24, "RModEnumCase size mismatch");
_Static_assert(sizeof(RModEnum) == 72, "RModEnum size mismatch");
_Static_assert(sizeof(RModParam) == 16, "RModParam size mismatch");
_Static_assert(sizeof(RModFunc) == 24, "RModFunc size mismatch");
_Static_assert(sizeof(RModConst) == 20, "RModConst size mismatch");
_Static_assert(sizeof(RModDeclRef) == 16, "RModDeclRef size mismatch");

_Static_assert(sizeof(RMod2ExtHeader) == 144, "RMod2ExtHeader size mismatch");
_Static_assert(sizeof(RMod2GenericParam) == 24, "RMod2GenericParam size mismatch");
_Static_assert(sizeof(RMod2StructMeta) == 36, "RMod2StructMeta size mismatch");
_Static_assert(sizeof(RMod2EnumMeta) == 28, "RMod2EnumMeta size mismatch");
_Static_assert(sizeof(RMod2FuncMeta) == 24, "RMod2FuncMeta size mismatch");
_Static_assert(sizeof(RMod2Protocol) == 48, "RMod2Protocol size mismatch");
_Static_assert(sizeof(RMod2ProtoReq) == 44, "RMod2ProtoReq size mismatch");
_Static_assert(sizeof(RMod2WitnessTable) == 20, "RMod2WitnessTable size mismatch");
_Static_assert(sizeof(RMod2Class) == 64, "RMod2Class size mismatch");
_Static_assert(sizeof(RMod2VTableEntry) == 48, "RMod2VTableEntry size mismatch");
_Static_assert(sizeof(RMod2Extension) == 32, "RMod2Extension size mismatch");
_Static_assert(sizeof(RMod2Member) == 52, "RMod2Member size mismatch");
_Static_assert(sizeof(RMod2ViewProp) == 32, "RMod2ViewProp size mismatch");

/* ---------- Writer input specs (RMOD1, unchanged) ---------- */

typedef struct RModFieldSpec {
    const char *name;
    const char *type;
    uint32_t    byte_offset;
    uint32_t    size;
    uint32_t    align;
    bool        is_let;
} RModFieldSpec;

typedef struct RModStructSpec {
    const char          *name;
    uint32_t             size;
    uint32_t             align;
    uint32_t             stride;
    uint32_t             extra_inhabitants;
    uint32_t             flags;
    const char          *vwt_sym;
    const char          *nominal_sym;
    const char          *metadata_sym;
    const char          *conformances;
    const RModFieldSpec *fields;
    size_t               field_count;
} RModStructSpec;

typedef struct RModEnumCaseSpec {
    const char *name;
    const char *payload_type;
    const char *raw_value;
    uint32_t    tag;
    bool        has_payload;
    uint32_t    payload_size;
} RModEnumCaseSpec;

typedef struct RModEnumSpec {
    const char             *name;
    const char             *raw_type;
    uint32_t                size;
    uint32_t                align;
    uint32_t                stride;
    uint32_t                extra_inhabitants;
    uint32_t                tag_kind;
    uint32_t                tag_byte_offset;
    uint32_t                tag_size;
    uint32_t                num_payload_cases;
    uint32_t                num_empty_cases;
    uint32_t                flags;
    const char             *vwt_sym;
    const char             *nominal_sym;
    const char             *metadata_sym;
    const char             *conformances;
    const RModEnumCaseSpec *cases;
    size_t                  case_count;
} RModEnumSpec;

typedef struct RModParamSpec {
    const char *label;
    const char *name;
    const char *type;
    uint32_t    flags;
} RModParamSpec;

typedef struct RModFuncSpec {
    const char          *name;
    const char          *return_type;
    const char          *mangled_sym;
    uint32_t             flags;
    const RModParamSpec *params;
    size_t               param_count;
} RModFuncSpec;

typedef struct RModConstSpec {
    const char *name;
    const char *type;
    const char *value;
    const char *mangled_sym;
    uint32_t    flags;
} RModConstSpec;

typedef struct RModSpec {
    const char           *module_name;
    const char           *platform;
    const char           *minos;
    const char *const    *imports;
    size_t                import_count;
    const RModStructSpec *structs;
    size_t                struct_count;
    const RModEnumSpec   *enums;
    size_t                enum_count;
    const RModFuncSpec   *funcs;
    size_t                func_count;
    const RModConstSpec  *consts;
    size_t                const_count;
} RModSpec;

/* ---------- Writer input specs (RMOD2 extension) ---------- */

typedef struct RMod2GenericParamSpec {
    const char *name;
    const char *constraints;
    uint32_t    flags;
} RMod2GenericParamSpec;

typedef struct RMod2ViewPropSpec {
    const char *name;
    const char *type;
    const char *wrapper_name;
    uint32_t    byte_offset;
    uint32_t    size;
    uint32_t    align;
    uint32_t    wrapper_kind;
    bool        is_let;
} RMod2ViewPropSpec;

typedef struct RMod2MemberSpec {
    uint32_t                     kind;
    const char                  *name;
    const char                  *type_or_ret;
    const char                  *signature;
    const char                  *mangled_sym;
    const char                  *setter_sym;
    const char                  *value;
    uint32_t                     flags;
    const RMod2GenericParamSpec *generics;
    size_t                       generic_count;
    const char                  *where_clause;
    const RModParamSpec         *params;
    size_t                       param_count;
} RMod2MemberSpec;

typedef struct RMod2StructMetaSpec {
    uint32_t                     swift_flags;
    const RMod2GenericParamSpec *generics;
    size_t                       generic_count;
    const char                  *where_clause;
    const RMod2MemberSpec       *members;
    size_t                       member_count;
    const RMod2ViewPropSpec     *view_props;
    size_t                       view_prop_count;
} RMod2StructMetaSpec;

typedef struct RMod2EnumMetaSpec {
    uint32_t                     swift_flags;
    const RMod2GenericParamSpec *generics;
    size_t                       generic_count;
    const char                  *where_clause;
    const RMod2MemberSpec       *members;
    size_t                       member_count;
} RMod2EnumMetaSpec;

typedef struct RMod2FuncMetaSpec {
    uint32_t                     swift_flags;
    const RMod2GenericParamSpec *generics;
    size_t                       generic_count;
    const char                  *where_clause;
    const char                  *throws_type;
} RMod2FuncMetaSpec;

typedef struct RMod2ProtoReqSpec {
    uint32_t                     kind;
    const char                  *name;
    const char                  *signature;
    const char                  *return_type;
    const char                  *req_sym;
    uint32_t                     flags;
    const RMod2GenericParamSpec *generics;
    size_t                       generic_count;
    const char                  *where_clause;
    const RModParamSpec         *params;
    size_t                       param_count;
} RMod2ProtoReqSpec;

typedef struct RMod2WitnessTableSpec {
    const char *conforming_type;
    const char *protocol_name;
    const char *symbol;
    const char *where_clause;
    uint32_t    flags;
} RMod2WitnessTableSpec;

typedef struct RMod2ProtocolSpec {
    const char                   *name;
    const char                   *inherited;
    const char                   *associated_types;
    const char                   *descriptor_sym;
    const char                   *where_clause;
    uint32_t                      flags;
    const RMod2GenericParamSpec  *generics;
    size_t                        generic_count;
    const RMod2ProtoReqSpec      *reqs;
    size_t                        req_count;
    const RMod2WitnessTableSpec  *witness_tables;
    size_t                        witness_table_count;
} RMod2ProtocolSpec;

typedef struct RMod2VTableEntrySpec {
    uint32_t                     slot_index;
    uint32_t                     kind;
    const char                  *name;
    const char                  *signature;
    const char                  *return_type;
    const char                  *mangled_sym;
    uint32_t                     flags;
    const RMod2GenericParamSpec *generics;
    size_t                       generic_count;
    const RModParamSpec         *params;
    size_t                       param_count;
} RMod2VTableEntrySpec;

typedef struct RMod2ClassSpec {
    const char                   *name;
    const char                   *superclass;
    const char                   *conformances;
    const char                   *nominal_sym;
    const char                   *metadata_sym;
    uint32_t                      class_size;
    uint32_t                      class_align;
    uint32_t                      flags;
    const RMod2GenericParamSpec  *generics;
    size_t                        generic_count;
    const char                   *where_clause;
    const RModFieldSpec          *fields;
    size_t                        field_count;
    const RMod2VTableEntrySpec   *vtable;
    size_t                        vtable_count;
} RMod2ClassSpec;

typedef struct RMod2ExtensionSpec {
    const char                  *extended_type;
    const char                  *conformances;
    const char                  *where_clause;
    uint32_t                     flags;
    const RMod2GenericParamSpec *generics;
    size_t                       generic_count;
    const RMod2MemberSpec       *members;
    size_t                       member_count;
} RMod2ExtensionSpec;

typedef struct RMod2Spec {
    RModSpec                      base;
    const RMod2StructMetaSpec    *struct_meta;    /* NULL or [base.struct_count] */
    const RMod2EnumMetaSpec      *enum_meta;      /* NULL or [base.enum_count] */
    const RMod2FuncMetaSpec      *func_meta;      /* NULL or [base.func_count] */
    const RMod2ProtocolSpec      *protocols;
    size_t                        protocol_count;
    const RMod2ClassSpec         *classes;
    size_t                        class_count;
    const RMod2ExtensionSpec     *extensions;
    size_t                        extension_count;
    const RMod2WitnessTableSpec  *extra_witness_tables;
    size_t                        extra_witness_table_count;
} RMod2Spec;

/* ---------- mmap'd reader handle ---------- */

/* Opaque in-memory O(1) lookup indices built on rmod_open and freed on rmod_close. */
struct RModIndex;

typedef struct RMod {
    const uint8_t            *base;
    size_t                    size;
    int                       fd;
    const RModHeader         *hdr;
    const uint32_t           *imports;
    const RModStruct         *structs;
    const RModField          *fields;
    const RModEnum           *enums;
    const RModEnumCase       *enum_cases;
    const RModFunc           *funcs;
    const RModParam          *params;
    const RModConst          *consts;
    const RModDeclRef        *decl_ht;
    const char               *strtab;
    uint32_t                  strtab_size;

    /* RMOD2 extension pointers (populated only when has_v2 == true). */
    bool                      has_v2;
    const RMod2ExtHeader     *v2_hdr;
    const RMod2GenericParam  *generic_params;
    const RMod2StructMeta    *struct_meta;
    const RMod2EnumMeta      *enum_meta;
    const RMod2FuncMeta      *func_meta;
    const RMod2Protocol      *protocols;
    const RMod2ProtoReq      *proto_reqs;
    const RMod2WitnessTable  *witness_tables;
    const RMod2Class         *classes;
    const RModField          *class_fields;
    const RMod2VTableEntry   *vtable_entries;
    const RMod2Extension     *extensions;
    const RMod2Member        *members;
    const RModParam          *ext_params;
    const RMod2ViewProp      *view_props;
    struct RModIndex         *idx;
    uint8_t                  *contents;  /* owned by rmod_contents in rapidmod.c */
} RMod;

/* Compute deterministic 64-bit ABI content hash (for early cutoff). */
uint64_t rmod_compute_hash(const RModSpec *spec);
uint64_t rmod2_compute_hash(const RMod2Spec *spec);

/* Write deterministic RMOD1 / RMOD2 binary file. Returns 0 on success, -1 on error. */
int rmod_write(const char *path, const RModSpec *mod);
int rmod2_write(const char *path, const RMod2Spec *mod);

/* Upgrade a private compiler-produced RMOD1 file in place. Existing RMOD2
 * files are left unchanged. Returns 0 on success, -1 on error. */
int rmod2_upgrade(const char *path);

/* Open/close mmap'd RMOD1 or RMOD2 file. */
RMod *rmod_open(const char *path);
void  rmod_close(RMod *m);

/* Returns true if the opened module carries a valid RMOD2 (RMX2) extension. */
bool rmod_has_v2(const RMod *m);

/* Safe string lookup inside strtab. */
const char *rmod_str(const RMod *m, uint32_t off);

/* O(1) declaration lookup by name. Returns NULL if absent. */
const RModDeclRef *rmod_find_decl(const RMod *m, const char *name);

/* RMOD2 typed accessors & lookups (return NULL safely on RMOD1 modules). */
const RMod2StructMeta   *rmod_struct_meta(const RMod *m, uint32_t struct_idx);
const RMod2EnumMeta     *rmod_enum_meta(const RMod *m, uint32_t enum_idx);
const RMod2FuncMeta     *rmod_func_meta(const RMod *m, uint32_t func_idx);
const RMod2Protocol     *rmod_find_protocol(const RMod *m, const char *name);
const RMod2Class        *rmod_find_class(const RMod *m, const char *name);
const RMod2Extension    *rmod_find_extensions(const RMod *m, const char *type_name, uint32_t *out_count);
const RMod2WitnessTable *rmod_find_witness_table(const RMod *m, const char *type_name, const char *proto_name);

/* Wave-21D O(1) typed lookups, nested/alias/static-let helpers & layout resolver */
const RModStruct        *rmod_find_struct(const RMod *m, const char *name);
const RModEnum          *rmod_find_enum(const RMod *m, const char *name);
const RModFunc          *rmod_find_func(const RMod *m, const char *name);
const RModConst         *rmod_find_const(const RMod *m, const char *name);
const char              *rmod_find_typealias(const RMod *m, const char *name);
const RMod2Member       *rmod_find_member(const RMod *m, const char *type_name,
                                          const char *member_name, bool want_static);
const RMod2Member       *rmod_find_static_let(const RMod *m, const char *type_name,
                                              const char *member_name);
bool rmod_parse_func_type_str(const char *type_str,
                              bool *out_escaping, bool *out_sendable,
                              bool *out_main_actor, bool *out_async,
                              bool *out_throws, bool *out_optional);
bool rmod_resolve_type_layout(const RMod *m, const char *type_name,
                              uint32_t *out_size, uint32_t *out_align,
                              uint32_t *out_stride, uint32_t *out_xi,
                              bool *out_nontrivial);
bool rmod_type_is_nontrivial(const RMod *m, const char *type_name);

/* Wave-23F O(1) protocol requirement, generic parameter & extension lookup helpers. */
const RMod2GenericParam *rmod_decl_generics(const RMod *m, RMod2OwnerKind owner_kind,
                                            uint32_t owner_idx, uint32_t *out_count);
const RMod2GenericParam *rmod_type_generics(const RMod *m, const char *type_name,
                                            uint32_t *out_count);
const RMod2GenericParam *rmod_func_generics(const RMod *m, const char *func_name,
                                            uint32_t *out_count);
const RMod2GenericParam *rmod_ext_generics(const RMod *m, const RMod2Extension *ext,
                                           uint32_t *out_count);
const RMod2GenericParam *rmod_member_generics(const RMod *m, const RMod2Member *mb,
                                              uint32_t *out_count);
const RMod2GenericParam *rmod_proto_req_generics(const RMod *m, const RMod2ProtoReq *req,
                                                 uint32_t *out_count);
const RMod2GenericParam *rmod_find_generic_param(const RMod *m, RMod2OwnerKind owner_kind,
                                                 uint32_t owner_idx, const char *param_name);
bool                     rmod_generic_param_conforms(const RMod *m, const RMod2GenericParam *gp,
                                                     const char *constraint);
const char              *rmod_decl_where_clause(const RMod *m, RMod2OwnerKind owner_kind,
                                                uint32_t owner_idx);

const RMod2ProtoReq     *rmod_proto_reqs(const RMod *m, const RMod2Protocol *proto,
                                         uint32_t *out_count);
const RMod2ProtoReq     *rmod_find_proto_req(const RMod *m, const char *proto_name,
                                             const char *req_name);
const RMod2ProtoReq     *rmod_find_proto_req_kind(const RMod *m, const char *proto_name,
                                                  const char *req_name, uint32_t kind,
                                                  bool want_static);
uint32_t                 rmod_find_proto_reqs(const RMod *m, const char *proto_name,
                                              const char *req_name,
                                              const RMod2ProtoReq **out, uint32_t max_out);
const RMod2WitnessTable *rmod_proto_witness_tables(const RMod *m, const RMod2Protocol *proto,
                                                   uint32_t *out_count);
bool                     rmod_protocol_inherits(const RMod *m, const char *proto_name,
                                                const char *base_proto);
bool                     rmod_protocol_has_assoc_type(const RMod *m, const char *proto_name,
                                                      const char *assoc_name);
const RMod2VTableEntry  *rmod_find_vtable_entry(const RMod *m, const char *class_name,
                                                const char *name, bool want_static);

const RMod2Member       *rmod_ext_members(const RMod *m, const RMod2Extension *ext,
                                          uint32_t *out_count);
const RMod2Member       *rmod_find_ext_member(const RMod *m, const char *type_name,
                                              const char *member_name, bool want_static);
const RMod2Member       *rmod_find_ext_method(const RMod *m, const char *type_name,
                                              const char *method_name, bool want_static);
const RMod2Member       *rmod_find_ext_getter(const RMod *m, const char *type_name,
                                              const char *prop_name, bool want_static);
uint32_t                 rmod_find_ext_members_all(const RMod *m, const char *type_name,
                                                   const char *member_name,
                                                   const RMod2Member **out, uint32_t max_out);
const RModParam         *rmod_member_params(const RMod *m, const RMod2Member *mb,
                                            uint32_t *out_count);
const RModParam         *rmod_proto_req_params(const RMod *m, const RMod2ProtoReq *req,
                                               uint32_t *out_count);
const RModParam         *rmod_vtable_params(const RMod *m, const RMod2VTableEntry *vt,
                                            uint32_t *out_count);
bool                     rmod_ext_adds_conformance(const RMod *m, const char *type_name,
                                                   const char *proto_name);
bool                     rmod_type_conforms(const RMod *m, const char *type_name,
                                            const char *proto_name);

/* Human-readable dump for inspection / debugging (--dump CLI). */
void rmod_dump(const RMod *m, FILE *out);

#ifdef __cplusplus
}
#endif

#endif /* RAPIDMOD_H */
