/*
 * codegen_abi.h — Swift 6.4.4 ABI layout, mangling, metadata, and Mach-O helpers.
 *
 * Self-contained layer over macho_emit.h + swift_mangle.h targeting arm64
 * macOS (platform 1), iOS device (platform 2), and iOS Simulator (platform 7).
 */
#ifndef CODEGEN_ABI_H
#define CODEGEN_ABI_H

#include "macho_emit.h"
#include "swift_mangle.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define CG_MAX_FIELDS 64
#define CG_MAX_CASES  64
#define CG_MAX_TYPES  64
#define CG_MAX_PARAMS 16
#define CG_SYM_CAP    256

/* Mach-O platform values matching <mach-o/loader.h> */
typedef enum {
    CG_PLAT_MACOS   = 1, /* PLATFORM_MACOS */
    CG_PLAT_IOS     = 2, /* PLATFORM_IOS */
    CG_PLAT_IOS_SIM = 7, /* PLATFORM_IOSSIMULATOR */
} CgPlatform;

/* Core Swift type kinds supported by the direct arm64 codegen engine. */
typedef enum {
    CG_TY_VOID = 0,
    CG_TY_INT,      /* 8B / 8A, xi=0, trivial */
    CG_TY_DOUBLE,   /* 8B / 8A, xi=0, trivial */
    CG_TY_CGFLOAT,  /* 8B / 8A, xi=0, trivial (same runtime layout as Double) */
    CG_TY_BOOL,     /* 1B / 1A, xi=254, trivial */
    CG_TY_STRING,   /* 16B / 8A, xi=0x7FFFFFFF, ARC nontrivial (bridgeObject at +8) */
    CG_TY_STRUCT,   /* index into CgModule.structs[] */
    CG_TY_ENUM,     /* index into CgModule.enums[] */
} CgTypeKind;

typedef struct {
    CgTypeKind kind;
    const char *name; /* Swift type name for STRUCT / ENUM (e.g. "Point", "Status") */
    int type_idx;     /* index into CgModule structs/enums, or -1 */
    uint32_t size;
    uint32_t stride;
    uint32_t align;
    uint32_t xi_count;
    bool is_nontrivial;
} CgType;

typedef struct {
    const char *name;
    CgType type;
    uint32_t offset;
    bool is_var;
} CgField;

typedef struct {
    const char *name;
    CgField fields[CG_MAX_FIELDS];
    int nfields;
    uint32_t size;
    uint32_t stride;
    uint32_t align;
    uint32_t xi_count;
    uint32_t xi_offset;
    int xi_kind; /* 0=none, 1=bool(254 at xi_offset), 2=string(0x7FFFFFFF at xi_offset+8) */
    bool is_nontrivial;
    bool is_equatable;
    bool is_hashable;
    bool is_sendable;
    bool is_public;
} CgStructDesc;

typedef enum {
    CG_ENUM_NO_PAYLOAD = 0,
    CG_ENUM_SINGLE_PAYLOAD,
    CG_ENUM_MULTI_PAYLOAD,
} CgEnumKind;

typedef struct {
    const char *name;
    bool has_payload;
    CgType payload_ty;
    int decl_index;    /* 0..ncases-1 source declaration order (for Hashable) */
    uint32_t rt_tag;   /* Swift runtime tag: payload cases 0..P-1, empty P..P+E-1 */
    const char *payload_label; /* NULL if there is none */
} CgEnumCase;

typedef struct {
    const char *name;
    CgEnumCase cases[CG_MAX_CASES];
    int ncases;
    CgEnumKind kind;
    int num_payload;
    int num_empty;
    uint32_t payload_size;
    uint32_t payload_align;
    uint32_t size;
    uint32_t stride;
    uint32_t align;
    uint32_t tag_offset;
    uint32_t tag_bytes;
    uint32_t xi_count;
    uint32_t xi_offset;
    /* 0=none, 1=single-payload with payload xi (Bool/String), 2=tag-byte spare/free space */
    int xi_strategy;
    bool is_nontrivial;
    bool is_equatable;
    bool is_hashable;
    bool is_sendable;
    bool is_public;
} CgEnumDesc;

typedef struct {
    int text;
    int data;
    int bss;
    int text_const;
    int constg_swiftt;
    int data_const;
    int typeref;
    int reflstr;
    int fieldmd;
    int builtin;
    int mpenum;
    int proto;
    int types;
    int objc_imageinfo;
    int cstring;
} CgSections;

typedef struct {
    const char *module_name;
    MeBuilder me;
    CgSections secs;
    CgStructDesc structs[CG_MAX_TYPES];
    int nstructs;
    CgEnumDesc enums[CG_MAX_TYPES];
    int nenums;
    bool header_emitted;
    int cstr_counter;
} CgModule;

/* Type constructors */
CgType cg_ty_void(void);
CgType cg_ty_int(void);
CgType cg_ty_double(void);
CgType cg_ty_cgfloat(void);
CgType cg_ty_bool(void);
CgType cg_ty_string(void);
CgType cg_ty_struct(const CgModule *mod, int struct_idx);
CgType cg_ty_enum(const CgModule *mod, int enum_idx);

/* ABI classification helpers */
bool cg_ty_is_float(CgType t);
bool cg_ty_is_int_like(CgType t);
bool cg_ty_is_aggregate(CgType t);
/* Swift arm64 indirect return (sret in x8) for aggregates > 32 bytes or > 4 scalar slots */
bool cg_ty_uses_sret(const CgModule *mod, CgType t);
/* Swift arm64 indirect parameter (pointer in xN) */
bool cg_ty_uses_indirect_param(const CgModule *mod, CgType t);
/* Number of scalar GP/FP registers needed to pass `t` directly (if not indirect). */
int cg_ty_direct_regs(const CgModule *mod, CgType t, int *out_gp, int *out_fp);

/* Layout computation */
void cg_struct_compute_layout(const CgModule *mod, CgStructDesc *s);
void cg_enum_compute_layout(const CgModule *mod, CgEnumDesc *e);
uint32_t cg_log2_u32(uint32_t x);

/* ---- Exact Swift 6.4.4 arm64 ABI layout & call-classification engine ---- */

typedef enum {
    CG_ABI_VOID = 0,
    CG_ABI_BOOL,           /* 1B / 1A, xi=254, spare=0xFE (7 bits) */
    CG_ABI_INT8,           /* 1B / 1A, xi=0 */
    CG_ABI_UINT8,          /* 1B / 1A, xi=0 */
    CG_ABI_INT16,          /* 2B / 2A, xi=0 */
    CG_ABI_UINT16,         /* 2B / 2A, xi=0 */
    CG_ABI_INT32,          /* 4B / 4A, xi=0 */
    CG_ABI_UINT32,         /* 4B / 4A, xi=0 */
    CG_ABI_UNICODE_SCALAR, /* 4B / 4A, xi=0 */
    CG_ABI_FLOAT,          /* 4B / 4A, xi=0, FP */
    CG_ABI_INT,            /* 8B / 8A, xi=0 */
    CG_ABI_INT64,          /* 8B / 8A, xi=0 */
    CG_ABI_UINT,           /* 8B / 8A, xi=0 */
    CG_ABI_UINT64,         /* 8B / 8A, xi=0 */
    CG_ABI_DOUBLE,         /* 8B / 8A, xi=0, FP */
    CG_ABI_CGFLOAT,        /* 8B / 8A, xi=0, FP */
    CG_ABI_POINTER,        /* 8B / 8A, xi=1 (NULL only), no multi-payload spare bits */
    CG_ABI_CLASS,          /* 8B / 8A, xi=0x7FFFFFFF, ARC, Darwin arm64 spare bits */
    CG_ABI_ANYOBJECT,      /* 8B / 8A, xi=0x7FFFFFFF, ARC, ObjC-tagged: 0 spare bits */
    CG_ABI_ARRAY,          /* 8B / 8A, xi=0x7FFFFFFF, ARC */
    CG_ABI_DICT,           /* 8B / 8A, xi=0x7FFFFFFF, ARC */
    CG_ABI_SET,            /* 8B / 8A, xi=0x7FFFFFFF, ARC */
    CG_ABI_STRING,         /* 16B / 8A, xi=0x7FFFFFFF at +8, ARC, 0 spare bits */
    CG_ABI_STATIC_STRING,  /* 17B / 8A / stride 24, xi=0 */
    CG_ABI_CLOSURE,        /* 16B / 8A, xi=0x7FFFFFFF at +0, ARC */
    CG_ABI_ANY,            /* 32B / 8A, xi=0x7FFFFFFF at +24, ARC */
    CG_ABI_PROTO_EXIST,    /* 40B / 8A, xi=0x7FFFFFFF at +24, ARC */
    CG_ABI_CLASS_EXIST,    /* 16B / 8A, xi=0x7FFFFFFF at +0, ARC (class-constrained 1-proto existential) */
    CG_ABI_STRUCT,         /* precomputed CgAbiLayout */
    CG_ABI_ENUM,           /* precomputed CgAbiLayout */
} CgAbiKind;

/* Darwin arm64 Swift 6.4.4 ValueWitnessFlags bit constants */
#define CG_ABI_VWT_ALIGN_MASK          0x000000FFu
#define CG_ABI_VWT_NON_POD             0x00010000u
#define CG_ABI_VWT_NON_INLINE          0x00020000u
#define CG_ABI_VWT_NON_BITWISE_TAKABLE 0x00100000u
#define CG_ABI_VWT_HAS_ENUM_WITNESSES  0x00200000u
#define CG_ABI_VWT_INCOMPLETE          0x00400000u
#define CG_ABI_VWT_NON_TRIVIAL_BORROW  0x02000000u

typedef enum {
    CG_ABI_FIXED = 0,
    CG_ABI_RESILIENT = 1,
    CG_ABI_DYNAMIC = 2,
} CgAbiResilience;

typedef struct {
    uint32_t size;
    uint32_t stride;
    uint32_t align;
    uint32_t xi_count;
    uint32_t xi_offset;
    uint32_t xi_byte_size;
    uint32_t tag_offset;
    uint32_t tag_bytes;
    uint32_t payload_size;
    uint32_t payload_align;
    uint32_t spare_bits_count;
    uint64_t spare_mask_lo; /* bits 0..63 for types with size <= 8 */
    bool is_nontrivial;
    bool is_enum;
    bool is_single_payload_enum;
    bool is_multi_payload_enum;
    bool is_empty;
    bool is_hfa;
    uint8_t hfa_elem_kind; /* 0=none, 1=float(4B), 2=double(8B) */
    uint8_t hfa_count;     /* 1..4 */
    uint8_t gp_regs;
    uint8_t fp_regs;
    /* Wave-24D metadata/resilience extensions (zero-default = fixed layout) */
    bool is_resilient;
    bool has_vwt_bit25;    /* Swift 6.4.4 String/copy-policy VWT flag 0x02000000 */
    bool is_non_bitwise_takable;
    CgAbiResilience resilience;
} CgAbiLayout;

typedef struct {
    CgAbiKind kind;
    CgAbiLayout layout;
    uint32_t offset; /* populated by cg_abi_layout_struct */
} CgAbiType;

typedef struct {
    bool has_payload;
    CgAbiType payload;
} CgAbiEnumCase;

CgAbiType cg_abi_type_prim(CgAbiKind kind);
CgAbiType cg_abi_type_struct_val(const CgAbiLayout *layout);
CgAbiType cg_abi_type_enum_val(const CgAbiLayout *layout);
CgAbiType cg_abi_type_resilient(void);
CgAbiLayout cg_abi_layout_of(const CgAbiType *t);
uint32_t cg_abi_vwt_flags(const CgAbiLayout *l);

void cg_abi_layout_struct(CgAbiType *fields, int nfields, CgAbiLayout *out);
void cg_abi_layout_tuple(CgAbiType *elems, int nelems, CgAbiLayout *out);
void cg_abi_layout_enum(const CgAbiEnumCase *cases, int ncases, CgAbiLayout *out);
void cg_abi_layout_optional(const CgAbiType *wrapped, CgAbiLayout *out);
void cg_abi_layout_existential(int num_protocols, bool is_class_constrained,
                               bool is_error, CgAbiLayout *out);

typedef enum {
    CG_OWN_DEFAULT = 0,
    CG_OWN_BORROWING,
    CG_OWN_CONSUMING,
    CG_OWN_SENDING,
    CG_OWN_INOUT,
    CG_OWN_SHARED,
    CG_OWN_OWNED,
} CgAbiOwnership;

typedef enum {
    CG_ERR_NONE = 0,
    CG_ERR_UNTYPED,        /* throws / throws(any Error): x21 swifterror */
    CG_ERR_TYPED_DIRECT,   /* throws(MyError): x21 swifterror, concrete error */
    CG_ERR_TYPED_INDIRECT, /* throws(E): x21 swifterror + indirect error-out buffer */
} CgAbiErrorKind;

typedef enum {
    CG_LOC_NONE = 0,
    CG_LOC_DIRECT_GP,    /* x0..x7 (params) or x0..x3 (ret) */
    CG_LOC_DIRECT_FP,    /* v0..v7 (params) or v0..v3 (ret), incl. HFA */
    CG_LOC_DIRECT_MIXED, /* aggregate spanning both GP and FP registers */
    CG_LOC_INDIRECT_SRET,/* x8 indirect return buffer */
    CG_LOC_INDIRECT_PTR, /* pointer passed in next GP register */
    CG_LOC_STACK,        /* stack slot (8-byte aligned) */
    CG_LOC_SELF_X20,     /* swiftself in x20 */
    CG_LOC_ERROR_X21,    /* swifterror in x21 */
    CG_LOC_ASYNC_X22,    /* swiftasync context pointer in x22 */
} CgAbiLocKind;

typedef struct {
    CgAbiLocKind loc;
    uint8_t reg_idx;       /* starting GP reg (or FP reg if DIRECT_FP) */
    uint8_t gp_count;
    uint8_t fp_count;
    uint8_t fp_reg_idx;    /* starting FP reg for DIRECT_FP / DIRECT_MIXED */
    uint8_t hfa_elem_kind; /* 0=none, 1=float, 2=double */
    uint8_t hfa_count;     /* 1..4 if HFA */
    bool is_indirect;
    bool is_inout;
    uint32_t stack_offset;
    uint32_t size;
    uint32_t align;
    /* Wave-28F Swift 6 ownership / error extensions */
    CgAbiOwnership ownership;
    bool is_sending;
    bool is_indirect_error;
} CgAbiArgLoc;

typedef struct {
    CgAbiType type;
    bool is_inout;
    bool is_self;
    bool is_mutating_self;
} CgAbiParamDesc;

typedef struct {
    CgAbiArgLoc ret;
    CgAbiArgLoc params[CG_MAX_PARAMS];
    int nparams;
    bool has_sret;
    bool has_self_x20;
    bool has_swifterror;
    bool is_async;
    uint8_t gp_used;
    uint8_t fp_used;
    uint32_t stack_bytes;
    /* Wave-24D explicit reserved-register descriptors */
    CgAbiArgLoc error_loc;
    CgAbiArgLoc async_loc;
    bool has_async_x22;
    uint8_t self_reg;   /* 20 when has_self_x20, else 0xFF */
    uint8_t error_reg;  /* 21 when has_swifterror, else 0xFF */
    uint8_t async_reg;  /* 22 when has_async_x22, else 0xFF */
    bool is_resilient_sig;
    /* Wave-28F Swift 6 typed-throws / opaque / ownership metadata */
    CgAbiErrorKind error_kind;
    bool is_typed_throws;
    bool is_error_indirect;
    CgAbiArgLoc indirect_error_loc;
    bool is_sending_ret;
    bool has_opaque_ret;
    uint8_t num_generic_meta;
    uint8_t num_witness_tables;
} CgAbiCallClass;

bool cg_abi_classify_call(const CgAbiType *ret_ty,
                          const CgAbiParamDesc *params, int nparams,
                          bool is_throwing, bool is_async,
                          CgAbiCallClass *out);

bool cg_abi_classify_call_v6(const CgAbiType *ret_ty,
                             bool is_sending_ret, bool is_opaque_ret,
                             const CgAbiParamDesc *params,
                             const CgAbiOwnership *param_ownerships,
                             int nparams,
                             CgAbiErrorKind err_kind, const CgAbiType *error_ty,
                             bool is_async,
                             CgAbiCallClass *out);

/* Module lifecycle */
void cg_mod_init(CgModule *mod, const char *module_name);
void cg_mod_free(CgModule *mod);
void cg_mod_ensure_header(CgModule *mod);
int cg_mod_add_struct(CgModule *mod, const CgStructDesc *desc);
int cg_mod_add_enum(CgModule *mod, const CgEnumDesc *desc);
int cg_mod_find_struct(const CgModule *mod, const char *name);
int cg_mod_find_enum(const CgModule *mod, const char *name);
bool cg_mod_write_obj(CgModule *mod, const char *path, CgPlatform plat);

/* Swift 6.4.4 mangling helpers */
bool cg_mangle_module_prefix(char *buf, size_t cap, const char *mod);
bool cg_mangle_type_nominal(char *buf, size_t cap, const char *mod, const char *name, char kind_ch, const char *suffix);
bool cg_mangle_type_code(char *buf, size_t cap, size_t *pos, SmWordTable *wt, CgType t, const char *mod);
bool cg_mangle_symbolic_type(char *buf, size_t cap, CgType t);
const char *cg_stdlib_metadata_sym(CgType t);
const char *cg_stdlib_hashable_wp_sym(CgType t);

/* Mach-O / arm64 ABI emission helpers */
size_t cg_emit_got_load_x(MeBuilder *m, int si, int rt, const char *sym_name);
void cg_emit_got_slot(CgModule *mod, const char *target_sym, char *out_slot_sym, size_t cap);
void cg_emit_noop_void(CgModule *mod);
void cg_emit_memcpy_helper(CgModule *mod, uint32_t size, uint32_t align, char *out_sym, size_t cap);
void cg_emit_symbolic_type(CgModule *mod, CgType t, const char *mod_name, char *out_sym, size_t cap);
/* The type of an enum case with one value. With a label it is a tuple of one element, as in `SS4name_t`. */
void cg_emit_symbolic_payload(CgModule *mod, CgType t, const char *label, const char *mod_name, char *out_sym, size_t cap);
void cg_emit_symbolic_nominal_ref(CgModule *mod, const char *type_name, char kind_ch, const char *mn_sym, char *out_sym, size_t cap);
void cg_emit_cstring(CgModule *mod, const char *s, size_t len, char *out_sym, size_t cap);
void cg_emit_load_string_lit(CgModule *mod, const char *s, size_t len); /* result in x0, x1 */
void cg_emit_reflstr(CgModule *mod, const char *s, char *out_sym, size_t cap);
/* Emit arm64 bl/adrp/ldr helpers with proper section alignment & flags */
void cg_emit_align_text(CgModule *mod);
void cg_emit_checked_add(MeBuilder *m, int si, int rd, int rn, int rm);
void cg_emit_checked_sub(MeBuilder *m, int si, int rd, int rn, int rm);
void cg_emit_checked_mul(MeBuilder *m, int si, int rd, int rn, int rm);
void cg_emit_checked_sdiv(MeBuilder *m, int si, int rd, int rn, int rm);
void cg_emit_checked_srem(MeBuilder *m, int si, int rd, int rn, int rm);
void cg_emit_checked_neg(MeBuilder *m, int si, int rd, int rn);

#ifdef __cplusplus
}
#endif

#endif /* CODEGEN_ABI_H */
