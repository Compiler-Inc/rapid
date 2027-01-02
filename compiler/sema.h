/*
 * sema.h — Unified 3-pass AST semantic analysis & lowering pipeline for rapidc_v6.
 *
 * Pass 1: Parse all input Swift files via parser.c and collect cross-file
 *         declarations (struct, enum, func, static let/var, typealias, extension)
 *         alongside imported RMOD1 .rapidmod interfaces and RSWK1 SDK table.
 * Pass 2: Resolve types, signatures, conformances, Swift 6.4.4 layouts, and
 *         optionally emit a deterministic RMOD1 .rapidmod interface.
 * Pass 3: Lower each file directly to arm64 Mach-O .o via codegen_abi,
 *         codegen_enum, codegen_fn, codegen_type, codegen_expr, swiftui_gen,
 *         or swiftui_lower.h. Files using constructs not yet lowered emit a
 *         clean fallback reason without touching <out.o>.
 */
#ifndef RAPIDC_SEMA_H
#define RAPIDC_SEMA_H

#include "arena.h"
#include "../one/mx_options.h"
#include "../one/path_map.h"
#include "ast.h"
#include "instrument_options.h"
#include "parser.h"
#include "../sdk/rapidmod.h"
#include "../sdk/sdk_swift.h"
#include "../sdk/sdk_swift_v2.h"
#include "../sdk/target.h"
#include "clang_import.h"
#include "macro_expand.h"
#include "typecheck.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum SemaTarget {
    /* Zero-initialized options keep the default simulator target. */
    SEMA_TARGET_IOS_SIM = 0,
    SEMA_TARGET_MACOS   = SDK_MACOS,
    SEMA_TARGET_IOS     = SDK_IOS,
    SEMA_TARGET_TVOS    = SDK_TVOS,
    SEMA_TARGET_TVOS_SIM = SDK_TVOS_SIM,
} SemaTarget;

/* The one general path. OFF: not used. AUTO: used if it is open, see sema_one_opens. ONLY: used, open or not. In both a
 * file that it refuses is not written by anything else. SHADOW: tried, only reported. */
typedef enum SemaOneMode { SEMA_ONE_OFF = 0, SEMA_ONE_AUTO, SEMA_ONE_ONLY, SEMA_ONE_SHADOW } SemaOneMode;
typedef struct SemaOneOptions {
    SemaOneMode  mode;
    const char *const *open_caps;      /* capabilities to open for tests, or "all" */
    size_t       open_cap_count;
    const char  *report;               /* where reasons and times are appended, or NULL */
    const char  *sdk_root, *sdk_image;
    const char  *entry_name;           /* of the C function that starts the program; NULL: main */
    const char *const *module_images;  /* of imported modules of the same build */
    size_t       module_image_count;
    const char *const *implicit_imports; /* -import-module names added to every source file */
    size_t       implicit_import_count;
    bool         import_underlying_module; /* -import-underlying-module */
    const char *const *module_aliases; /* -module-alias Alias=Real entries */
    size_t       module_alias_count;
    struct OneModuleOutput *module_image_out; /* caller keeps the bytes until every file is checked */
    const char *const *features;       /* upcoming and experimental features that are on, see OneOptions */
    size_t       feature_count;
    const OnePlugin *plugins;          /* programs and libraries that expand macros, in the order of the options */
    size_t       plugin_count;
    bool         plugins_unconfined;   /* -disable-sandbox */
    const char *const *c_args;         /* what follows each -Xcc */
    size_t       c_arg_count;
    OnePaths     paths;                /* prefix maps and the folder of the compilation */
    int          optimize;             /* 0 -Onone, 1 -O, 2 -Osize: OneLevel of one/one.h */
    bool         whole_module, split_objects, lazy_bodies;
    bool         evolution, debug_lines, debug_variables, library, default_main_actor, app_extension;
    bool         warnings_as_errors, suppress_warnings, verify_each;
    InstrumentOptions instrument;
} SemaOneOptions;

typedef struct SemaOptions {
    const char  *module_name;
    const char  *package_name;
    SemaTarget   target;
    uint32_t     minos_ver;
    uint32_t     sdk_ver;
    /* 4, 4.2, 5, or 6. 0: not told, and then 6, the only mode that the older path knows: it refuses every file before
     * mode 6. Where the new path decides, the driver does not leave it at 0 but says 5, as the stock compiler does. */
    uint32_t     language_mode;
    uint32_t     language_mode_minor;  /* 2 for 4.2, 0 otherwise */
    bool         enable_testing;
    bool         dump_diag;
    const char  *sdk_table_path;
    const char **import_rapidmods;
    size_t       import_count;
    const char  *emit_rapidmod_path;
    /* Wave-7A unified flags */
    const char  *target_os;            /* optional override for os() */
    const char  *target_arch;          /* optional override ("arm64") */
    const char  *target_env;           /* optional override ("simulator" / "") */
    const char **defines;              /* -D <FLAG> conditional compilation defines */
    size_t       define_count;
    const char  *bridging_header;      /* -import-objc-header <h> */
    const char **clang_modulemaps;     /* --clang-modulemap <m> */
    size_t       clang_modulemap_count;
    const char **include_dirs;         /* -I <dir> for clang_import */
    size_t       include_dir_count;
    const char **framework_dirs;       /* -F <dir> for clang_import */
    size_t       framework_dir_count;
    bool         strict_tc;            /* run full typecheck.c pass on all files */
    bool         disable_swiftui_dsl;  /* opt out of swiftui_dsl.h primary path */
    bool         script_mode;          /* true when -parse-as-library is omitted in single-file mode */
    /* Wave-27A: Optional probe callback for #if canImport(Foo) */
    bool       (*can_import_cb)(const char *mod, void *ctx);
    void        *can_import_ctx;
    SemaOneOptions one;
} SemaOptions;

typedef enum SemaDiagSeverity {
    SEMA_DIAG_NOTE = 0,
    SEMA_DIAG_WARNING = 1,
    SEMA_DIAG_ERROR = 2,
} SemaDiagSeverity;

typedef struct SemaDiagnostic {
    SemaDiagSeverity severity;
    const char      *file;
    uint32_t         line;
    uint32_t         col;
    const char      *message;
} SemaDiagnostic;

typedef enum SemaTypeKind {
    SEMA_TY_UNKNOWN = 0,
    SEMA_TY_VOID,
    SEMA_TY_INT,
    SEMA_TY_DOUBLE,
    SEMA_TY_CGFLOAT,
    SEMA_TY_BOOL,
    SEMA_TY_STRING,
    SEMA_TY_OPTIONAL,
    SEMA_TY_ARRAY,
    SEMA_TY_CGSIZE,
    SEMA_TY_CGPOINT,
    SEMA_TY_CGRECT,
    SEMA_TY_DATE,
    SEMA_TY_UUID,
    SEMA_TY_STRUCT,
    SEMA_TY_ENUM,
    SEMA_TY_CLASS,
    SEMA_TY_STATE,
    SEMA_TY_OPAQUE_VIEW,
    SEMA_TY_OPAQUE_SCENE,
    SEMA_TY_CLOSURE,
    SEMA_TY_TUPLE,
    SEMA_TY_ANY,
    SEMA_TY_PROTO_EXIST,
    SEMA_TY_DICT,
    SEMA_TY_SET,
    SEMA_TY_RESULT,
} SemaTypeKind;

typedef struct SemaType SemaType;
struct SemaType {
    SemaTypeKind    kind;
    const char     *name;       /* nominal or display name */
    const char     *module;     /* declaring module (or "Swift"/"CoreGraphics"/"SwiftUI") */
    const SemaType *inner;      /* for Optional<T>, Array<T>, Set<T>, State<T>, and Dictionary key */
    const SemaType *val_ty;     /* for Dictionary<K, V> value type */
    const SemaType *fn_ret;     /* for SEMA_TY_CLOSURE */
    const SemaType *fn_params;  /* for SEMA_TY_CLOSURE */
    size_t          fn_param_count;
    bool            fn_is_escaping;
    /* Wave-22A attributed closure flags (zero-init preserves prior behavior) */
    bool            fn_is_sendable;
    bool            fn_is_main_actor;
    bool            fn_is_async;
    bool            fn_is_throws;
    const SemaType *tuple_elems;  /* for SEMA_TY_TUPLE */
    const char    **tuple_labels; /* optional per-element labels (NULL if unlabeled) */
    size_t          tuple_count;
    int             decl_idx;   /* index into SemaContext.decls[] when local/imported, else -1 */
    uint32_t        size;
    uint32_t        stride;
    uint32_t        align;
    uint32_t        xi_count;
    bool            is_nontrivial;
    bool            is_resilient;
    bool            is_sdk_type;
    bool            is_objc_class;
    bool            resolved;
};

typedef enum SemaDeclKind {
    SEMA_DECL_STRUCT = 1,
    SEMA_DECL_ENUM   = 2,
    SEMA_DECL_CLASS  = 3,
} SemaDeclKind;

typedef struct SemaField {
    const char *name;
    SemaType    type;
    AstType    *type_ast;
    AstExpr    *init_ast;
    uint32_t    offset;
    bool        is_var;
    bool        is_static;
    bool        is_state;       /* @State property wrapper */
    bool        is_private_set;
    bool        is_computed;
    AstDecl    *decl_ast;
    AstAccessor *getter_ast;
    bool         has_observer;
    AstAccessor *will_set_ast;
    AstAccessor *did_set_ast;
    /* Wave-28A: access-control & actor init-label metadata */
    bool         is_private;
    size_t       only_in_file;  /* 1 + the file that sees it, 0 if others do too */
    bool         is_internal_set;
    const char  *init_label;
} SemaField;

typedef struct SemaEnumCase {
    const char *name;
    bool        has_payload;
    SemaType    payload_type;
    const char *payload_label; /* of a payload of one value, NULL if it has none; a tuple has its labels in the type */
    AstType    *payload_ast;
    AstExpr    *raw_value_ast;
    const char *raw_value_str;
    bool        has_raw_int;
    int64_t     raw_int_val;
    uint32_t    tag;
} SemaEnumCase;

typedef struct SemaParam {
    const char *label;          /* external label ("_" if unlabeled) */
    const char *name;           /* internal parameter name */
    SemaType    type;
    AstType    *type_ast;
    AstExpr    *default_ast;
    bool        is_inout;
    bool        is_variadic;
} SemaParam;

typedef struct SemaFuncSig {
    const char *name;
    const char *module;
    const char *owner;          /* NULL for free func */
    char        owner_kind_ch;  /* 'V', 'O', or 0 */
    SemaParam  *params;
    size_t      param_count;
    SemaType    ret_type;
    AstType    *ret_ast;
    AstDecl    *decl_ast;
    size_t      file_idx;
    bool        is_method;
    bool        is_mutating;
    bool        is_override;
    bool        is_final;
    bool        is_static;
    bool        is_init;
    bool        is_getter;
    bool        is_public;
    bool        is_package;
    bool        is_imported;
    bool        is_throwing;
    bool        is_async;
    bool        is_main_actor;
    bool        is_nonisolated;
    bool        is_from_clang;
    bool        is_generic;
    bool        is_from_extension;
    bool        emitted;
    const char **generic_params;
    size_t      generic_param_count;
    const char *result_builder_name;
    const char *mangled_sym;
    bool        mangle_exact;    /* mangled_sym is known to be the stock spelling */
    const char *vp_mv_sym;
    const char *ext_owner_mod;   /* Wave-23A: module of extended external type */
    char        ext_owner_kind_ch; /* Wave-23A: V, O, or C for external ext */
    bool        is_file_only;    /* private or fileprivate, or a member of such a type or extension */
    bool        shares_symbols;  /* another file declares the same (private_names.c) */
    uint32_t    default_arg_emitted_mask; /* Wave-28A: bitmask of params with emitted fA generator */
} SemaFuncSig;

typedef struct SemaStaticConst {
    const char *name;
    const char *module;
    const char *owner;          /* NULL for top-level */
    const char *ext_owner_mod;  /* non-NULL for external-type extension static constants */
    char        owner_kind_ch;  /* 'V', 'O', or 0 */
    SemaType    type;
    AstType    *type_ast;
    AstExpr    *init_ast;
    bool        is_var;
    bool        is_public;
    bool        is_imported;
    bool        is_ext_member;
    bool        emitted;
    bool        has_int_val;
    int64_t     int_val;
    bool        has_double_val;
    double      double_val;
    bool        has_bool_val;
    bool        bool_val;
    bool        has_cg_vals;
    uint8_t     cg_nvals;
    double      cg_vals[4];
    bool        has_nil_val;
    const char *str_val;
    size_t      file_idx;
    const char *val_sym;        /* vpZ */
    const char *addr_sym;       /* vau */
    const char *getter_sym;     /* vgZ */
    const char *mv_sym;         /* vpZMV */
    bool        is_file_only;
    bool        shares_symbols;
} SemaStaticConst;

typedef struct SemaTypealias {
    const char *name;
    const char *owner;          /* NULL for top-level */
    AstType    *aliased_ast;
    size_t      file_idx;
    bool        is_file_only;
} SemaTypealias;

typedef struct SemaDecl {
    SemaDeclKind    kind;
    const char     *name;
    const char     *parent_name;    /* non-NULL for nested types, e.g. "Outer" */
    const char     *qualified_name; /* e.g. "Outer.Inner" or "Inner" */
    const char     *super_name;     /* non-NULL for class inheritance */
    const char     *module;
    size_t          file_idx;
    AstDecl        *ast;
    bool            is_imported;
    bool            is_file_only;
    bool            shares_symbols;
    bool            is_public;
    bool            is_package;
    bool            is_final;
    bool            is_main;
    bool            is_indirect;
    bool            is_generic;
    bool            is_actor;
    bool            is_protocol;
    bool            is_objc_subclass;
    bool            is_from_clang;
    bool            has_observable;
    bool            has_result_builder;
    bool            is_main_actor;
    bool            has_property_wrapper;
    bool            has_property_observer;
    const char     *generic_param_name;
    const char    **generic_params;
    size_t          generic_param_count;
    bool            has_deinit;
    bool            has_resilient_fields;
    bool            is_noninline;
    bool            has_raw_type;
    SemaType        raw_type;
    /* Conformances */
    bool            conf_equatable;
    bool            conf_hashable;
    bool            conf_sendable;
    bool            conf_case_iterable;
    bool            conf_identifiable;
    bool            conf_custom_str_conv;
    bool            conf_raw_rep;
    bool            conf_codable;
    bool            conf_encodable;
    bool            conf_decodable;
    bool            conf_error;
    bool            conf_view;
    bool            conf_app;
    bool            conf_comparable;
    const char     *conformances_csv;
    /* Layout */
    uint32_t        size;
    uint32_t        stride;
    uint32_t        align;
    uint32_t        xi_count;
    uint32_t        tag_kind;
    uint32_t        tag_byte_offset;
    uint32_t        tag_size;
    uint32_t        num_payload_cases;
    uint32_t        num_empty_cases;
    bool            is_nontrivial;
    bool            layout_ok;
    bool            emitted;
    /* Emitted conformance tracking (reset per file emit) */
    bool            emitted_eq;
    bool            emitted_hash;
    bool            emitted_codable;
    bool            emitted_raw_rep;
    bool            emitted_alloc_init;
    const char     *emitted_protos[16];
    size_t          emitted_proto_count;
    /* Members */
    SemaField      *fields;
    size_t          field_count;
    size_t          field_cap;
    SemaEnumCase   *cases;
    size_t          case_count;
    size_t          case_cap;
    /* Mangled metadata symbols */
    const char     *vwt_sym;
    const char     *mn_sym;
    const char     *n_sym;
    const char     *ma_sym;
    const char     *proto_mc_sym;
    const char     *raw_val_sym;
    const char     *raw_init_sym;
    bool            is_generic_class_w25c;
    bool            is_generic_enum_w25c;
    bool            is_generic_struct_w25c;
    bool            has_cond_eq_w25c;
} SemaDecl;

typedef struct SemaExtension {
    const char *target_name;
    AstDecl    *ast;
    size_t      file_idx;
    bool        attached;
    bool        ext_consts_handled;
    bool        ext_methods_handled; /* Wave-23A: external-type ext methods/getters */
} SemaExtension;

typedef struct SemaFile {
    const char  *path;
    char        *src;
    uint32_t     src_len;
    SourceFile  *ast;
    ParseResult  parse_res;
    bool         parsed;
    bool         macro_expanded;
    MacroExpandStats macro_stats;
    int          rb_transformed_funcs;
    bool         tc_checked;
    bool         tc_ok;
    TcContext   *tc_ctx;
    bool         sema_ok;
    bool         has_type_error;
    bool         lowered;
    const char  *lower_backend;
    char         fallback_reason[256];
    const char **imports;
    size_t       import_count;
    bool         has_unsupported_decl;
    const char  *unsupported_reason;
} SemaFile;

typedef struct SemaContext {
    Arena            arena;
    SemaOptions      opts;
    SdkSwift        *sdk;
    SdkSwiftV2      *sdk_v2;
    bool             sdk_is_v2;
    ClangModule    **clang_mods;
    size_t           clang_mod_count;
    RMod           **clang_rmods;
    size_t           clang_rmod_count;
    RMod           **imports;
    size_t           import_count;
    SemaFile        *files;
    size_t           file_count;
    /* Module decl tables */
    SemaDecl        *decls;
    size_t           decl_count;
    size_t           decl_cap;
    SemaFuncSig     *funcs;
    size_t           func_count;
    size_t           func_cap;
    SemaStaticConst *consts;
    size_t           const_count;
    size_t           const_cap;
    SemaTypealias   *aliases;
    size_t           alias_count;
    size_t           alias_cap;
    SemaExtension   *extensions;
    size_t           ext_count;
    size_t           ext_cap;
    const char     **mod_imports;
    size_t           mod_import_count;
    size_t           mod_import_cap;
    /* Diagnostics */
    SemaDiagnostic  *diags;
    size_t           diag_count;
    size_t           diag_cap;
    bool             has_errors;
    /* Stats */
    size_t           parsed_count;
    size_t           sema_ok_count;
    size_t           lowered_count;
    size_t           sdk_types_resolved;
    size_t           macro_if_expanded;
    size_t           macro_observable_expanded;
    size_t           macro_previews_stripped;
    size_t           rb_desugared_funcs;
    size_t           tc_checked_count;
    size_t           tc_error_count;
    TcContext       *module_tc;        /* see sema_module_types */
    size_t           clang_decls_imported;
    bool             resolved;
    /* The one general path: its module, and whether the object being written is its own */
    struct SemaOne  *one;
    bool             one_writing;
    size_t           one_diagnostic_file;
    /* Wave-25A: Per-context recursion & arena byte budgets */
    uint32_t         ty_depth;
    uint32_t         alias_depth;
    bool             budget_exceeded;
    char             budget_reason[128];
    /* Per-file CSR index arrays (built at end of sema_resolve, freed in sema_free) */
    size_t          *file_decl_off;
    size_t          *file_decl_idx;
    size_t          *file_func_off;
    size_t          *file_func_idx;
    size_t          *file_const_off;
    size_t          *file_const_idx;
    size_t          *file_ext_off;
    size_t          *file_ext_idx;
    size_t           csr_file_count;
    /* Names that only one file sees (private_names.c) */
    size_t           asking_file;      /* 1 + the file whose names are looked up, 0 for all */
    bool             in_file_only;     /* while declarations are collected: the one around them is private */
    bool             lowering_file;
    const char      *unseen_type;      /* a private type of another file that lowering met */
    struct SemaFileOnlyName *file_only_names;
    size_t           file_only_count;
    size_t           file_only_cap;
    struct SemaFileOnlyValue *file_only_values;
    size_t           file_only_value_count;
    size_t           file_only_value_cap;
    AstExpr         *file_only_none;
    size_t           csr_decl_count;
    size_t           csr_func_count;
    size_t           csr_const_count;
    size_t           csr_ext_count;
    /* Open-addressing hash maps for O(1) decl lookup */
    int             *decl_top_hash;
    size_t           decl_top_hash_cap;
    int             *decl_qual_hash;
    size_t           decl_qual_hash_cap;
    size_t           decl_hash_count;
} SemaContext;

/* Lifecycle */
void     sema_init(SemaContext *ctx, const SemaOptions *opts);
void     sema_free(SemaContext *ctx);
uint32_t sema_encode_version(const char *ver_str);

/* Diagnostics */
void     sema_add_diag(SemaContext *ctx, SemaDiagSeverity sev, const char *file,
                       uint32_t line, uint32_t col, const char *fmt, ...);
void     sema_print_diags(const SemaContext *ctx, FILE *out);

/* 3-pass pipeline */
bool sema_load_inputs(SemaContext *ctx, const char *const *paths, size_t count);
bool sema_resolve(SemaContext *ctx);
/* The types and declarations of all expressions of the module, whichever file they are in.
 * Computed on first use; valid until sema_free. Call it after the files are parsed. */
const TcContext *sema_module_types(SemaContext *ctx);
bool sema_emit_file(SemaContext *ctx, size_t file_idx, const char *out_obj_path,
                    char *reason_out, size_t reason_cap);
bool sema_write_rapidmod(const SemaContext *ctx, const char *out_path);

/* The hook of the one general path (one/pipe_options.c). sema_emit_file calls sema_one_emit first. Call sema_one_open
 * before starting worker processes, so that they share what it reads; otherwise the first emit does it. */
typedef enum SemaOneResult { SEMA_ONE_GO_ON = 0, SEMA_ONE_WRITTEN, SEMA_ONE_REFUSED } SemaOneResult;
void          sema_one_open(SemaContext *ctx);
void          sema_one_prepare_partitions(SemaContext *ctx);
/* Without a path, or with /dev/null, the file goes through every stage and check, and no object is written. */
SemaOneResult sema_one_emit(SemaContext *ctx, size_t file_idx, const char *out_obj_path,
                            char *reason_out, size_t reason_cap);
void          sema_one_close(SemaContext *ctx);
/* Whether the module is opened at all with these options. */
bool          sema_one_opens(const SemaOneOptions *o);
/* Whether the one general path has the only word on every file: what it refuses nobody else writes. */
static inline bool sema_one_decides(const SemaOneOptions *o) {
    return o->mode == SEMA_ONE_ONLY || (o->mode == SEMA_ONE_AUTO && sema_one_opens(o));
}
/* Why the older path compiles nothing with these options, or NULL if they do not concern it. */
const char   *sema_older_path_unfit(const SemaOptions *o);

/* Lookups */
const SemaDecl        *sema_find_decl(const SemaContext *ctx, const char *name);
size_t sema_ask_for_all_names(const SemaContext *ctx);
void sema_ask_again(const SemaContext *ctx, size_t asking);
const SemaDecl        *sema_find_decl_qualified(const SemaContext *ctx, const char *name, const char *owner);
const SemaFuncSig     *sema_find_func(const SemaContext *ctx, const char *name, const char *owner);
const SemaStaticConst *sema_find_const(const SemaContext *ctx, const char *owner, const char *name);
const SdkV2Type       *sema_sdk_find_type(const SemaContext *ctx, const char *mod, const char *name);
const SdkV2ObjcClass  *sema_sdk_find_objc_class(const SemaContext *ctx, const char *name);
bool                   sema_sdk_has_module(const SemaContext *ctx, const char *mod);
const ClangModule     *sema_find_clang_module(const SemaContext *ctx, const char *name);

/* Wave-24A: Unified standalone-engine query helpers */
const SdkV2BuiltinType  *sema_sdk_find_builtin_type(const SemaContext *ctx, const char *mod, const char *name);
bool                     sema_sdk_builtin_layout(const char *mod, const char *name, SdkV2Layout *out);
const TcCallResolution  *sema_tc_resolved_call(const SemaContext *ctx, size_t file_idx, const AstExpr *expr);
const AstDecl           *sema_tc_resolved_overload(const SemaContext *ctx, size_t file_idx, const AstExpr *expr);
const TcGenericBinding  *sema_tc_generic_substitutions(const SemaContext *ctx, size_t file_idx,
                                                       const AstExpr *expr, uint32_t *count);
TcType                  *sema_tc_inferred_closure(const SemaContext *ctx, size_t file_idx, const AstExpr *expr);
const RMod2Member       *sema_rmod_find_ext_method(const SemaContext *ctx, const char *type_name,
                                                   const char *method_name, bool want_static);
const RMod2Member       *sema_rmod_find_ext_getter(const SemaContext *ctx, const char *type_name,
                                                   const char *prop_name, bool want_static);
const RMod2ProtoReq     *sema_rmod_find_proto_req(const SemaContext *ctx, const char *proto_name,
                                                  const char *req_name);
const RMod2GenericParam *sema_rmod_type_generics(const SemaContext *ctx, const char *type_name,
                                                 uint32_t *out_count);
bool                     sema_rmod_type_conforms(const SemaContext *ctx, const char *type_name,
                                                 const char *proto_name);
bool                     sema_emit_stdlib_helper(void *me_builder, int text_sec,
                                                 const char *symbol, int se_op);

/* Swift 6.4.4 mangling helpers */
bool sema_mangle_nominal(const char *mod_name, const char *name, char kind_ch,
                         const char *suffix, char *out, size_t cap);
bool sema_mangle_decl_nominal(const SemaContext *ctx, const SemaDecl *d,
                              const char *suffix, char *out, size_t cap);
bool sema_mangle_func(const char *mod_name, const SemaFuncSig *sig,
                      char *out, size_t cap);
bool sema_mangle_static_const(const char *mod_name, const char *owner_name,
                              char owner_kind_ch, const char *const_name,
                              const SemaType *ty, const char *suffix,
                              char *out, size_t cap);
bool sema_mangle_ext_static_const(const char *mod_name, const char *ext_mod,
                                  const char *ext_name, char ext_kind_ch,
                                  const char *const_name, const SemaType *ty,
                                  const char *suffix, char *out, size_t cap);
bool sema_mangle_proto_conformance(const char *mod_name, const char *type_name,
                                   char type_kind_ch, const char *proto_mod,
                                   const char *proto_name, char *out, size_t cap);

#ifdef __cplusplus
}
#endif

#endif /* RAPIDC_SEMA_H */
