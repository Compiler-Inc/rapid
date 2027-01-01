#ifndef RAPIDC_CLANG_IMPORT_H
#define RAPIDC_CLANG_IMPORT_H

#include "arena.h"
#include "../sdk/rapidmod.h"
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Swift type strings retain their unqualified spelling. Nullability describes
 * the outermost pointer and is independent of optional protocol requirements. */
typedef enum ClangNullability {
    CLANG_NULLABILITY_UNSPECIFIED,
    CLANG_NULLABLE,
    CLANG_NONNULL
} ClangNullability;

typedef enum ClangTypeKind {
    CLANG_TYPE_BUILTIN, CLANG_TYPE_TYPEDEF, CLANG_TYPE_STRUCT, CLANG_TYPE_UNION,
    CLANG_TYPE_ENUM, CLANG_TYPE_CLASS, CLANG_TYPE_PROTOCOL
} ClangTypeKind;

/* Canonical spelling and arm64 layout, including builtins and ordinary aliases.
 * A declaration's name stays in its source spelling. A nonempty swift_name on
 * a declaration carries the requested rename, including any argument labels. */
typedef struct ClangType {
    StrView name;
    StrView c_target;
    StrView swift_name;
    uint32_t size, align;
    bool is_func_ptr;
    ClangTypeKind kind;
} ClangType;

typedef struct ClangField {
    StrView name;
    StrView c_type;
    StrView swift_type;
    uint32_t byte_offset;
    uint32_t size;
    uint32_t align;
    bool is_bitfield;
    uint32_t bit_width;
    bool is_array;
    uint32_t array_count;    /* product of fixed dimensions, zero for flexible arrays */
    uint32_t bit_offset;     /* relative to byte_offset */
    ClangNullability nullability;
} ClangField;

typedef struct ClangStruct {
    StrView name;
    ClangField *fields;
    uint32_t field_count;
    uint32_t size;
    uint32_t align;
    uint32_t stride;
    bool is_union;
    bool is_defined;
    StrView swift_name;
    bool is_refined_for_swift;
} ClangStruct;

typedef struct ClangEnumCase {
    StrView name;
    int64_t value;
    bool is_unsigned;
    uint64_t uvalue;
    StrView raw_value_str;
    StrView swift_name;
} ClangEnumCase;

typedef struct ClangEnum {
    StrView name;
    StrView c_underlying_type;
    StrView swift_underlying_type;
    uint32_t size;
    uint32_t align;
    ClangEnumCase *cases;
    uint32_t case_count;
    bool is_options;
    bool is_defined;
    StrView swift_name;
    bool is_typed_enum;
    bool is_extensible;
    bool is_refined_for_swift;
} ClangEnum;

typedef struct ClangParam {
    StrView name;
    StrView c_type;
    StrView swift_type;
    ClangNullability nullability;
} ClangParam;

typedef struct ClangFunc {
    StrView name;
    StrView c_return_type;
    StrView swift_return_type;
    StrView mangled_sym;
    ClangParam *params;
    uint32_t param_count;
    bool is_variadic;
    bool is_inline;
    bool is_static;
    StrView swift_name;
    ClangNullability return_nullability;
    bool is_extern;
    bool is_refined_for_swift;
} ClangFunc;

typedef struct ClangConst {
    StrView name;
    StrView c_type;
    StrView swift_type;
    StrView value;
    bool is_string;
    bool is_float;
    StrView swift_name;
    bool is_extern;
    ClangNullability nullability;
    bool is_refined_for_swift;
} ClangConst;

typedef struct ClangTypedef {
    StrView name;
    StrView c_target;
    StrView swift_target;
    uint32_t size;
    uint32_t align;
    bool is_func_ptr;
    StrView swift_name;
    bool is_typed_enum;
    bool is_extensible;
    uint32_t array_count;
    ClangNullability nullability;
    bool has_explicit_nullability;
    bool is_refined_for_swift;
    StrView objc_bridge;  /* referenced object class for a bridged pointer */
} ClangTypedef;

typedef struct ClangObjCMethod {
    StrView selector;
    StrView c_return_type;
    StrView swift_return_type;
    ClangParam *params;
    uint32_t param_count;
    bool is_class_method;
    bool is_optional;
    StrView swift_name;
    ClangNullability return_nullability;
    bool is_variadic;
    bool is_refined_for_swift;
} ClangObjCMethod;

typedef struct ClangObjCProperty {
    StrView name;
    StrView c_type;
    StrView swift_type;
    StrView getter_name;
    StrView setter_name;
    bool is_readonly;
    bool is_class_prop;
    bool is_nullable;
    bool is_copy;
    bool is_weak;
    bool is_optional;
    StrView swift_name;
    ClangNullability nullability;
    bool is_refined_for_swift;
} ClangObjCProperty;

typedef struct ClangObjCInterface {
    StrView name;
    StrView superclass;
    StrView category;       /* empty if not a category */
    StrView *protocols;
    uint32_t protocol_count;
    ClangObjCProperty *properties;
    uint32_t property_count;
    ClangObjCMethod *methods;
    uint32_t method_count;
    ClangField *ivars;
    uint32_t ivar_count;
    bool is_protocol;
    bool is_defined;
    StrView swift_name;
    StrView *categories;    /* merged category names, empty for extensions */
    uint32_t category_count;
    bool is_refined_for_swift;
} ClangObjCInterface;

typedef struct ClangImportStats {
    uint32_t headers_parsed;
    uint32_t bytes_lexed;
    uint32_t macros_defined;
    uint32_t directives_processed;
    uint32_t skipped_errors;
    double elapsed_ms;
} ClangImportStats;

typedef struct ClangImportConfig {
    const char *module_name;
    const char *const *include_dirs;
    uint32_t include_dir_count;
    const char *const *framework_dirs;
    uint32_t framework_dir_count;
    const char *const *defines;      /* "NAME" or "NAME=VALUE" */
    uint32_t define_count;
    const char *platform;            /* "macos", "ios", "ios-simulator", "watchos", "tvos" */
    const char *minos;               /* e.g. "17.0" */
    bool enable_objc;                /* default true */
    bool export_defines;             /* export integer/float/string #define constants */
    bool export_static_inline;       /* export static inline funcs (default false) */
    uint32_t max_include_depth;      /* default 64 */
    /* The path, from malloc, of what an #include names, in the place of the folders above; NULL: search those. */
    char *(*find)(const void *find_ctx, const char *name, bool angled);
    /* The path, from malloc, for #include_next / __has_include_next after `after_dir`; NULL: search the folders above. */
    char *(*find_next)(const void *find_ctx, const char *name, const char *after_dir, bool angled);
    const void *find_ctx;
    struct ClangFileCache *file_cache;
    /* Optional file overlay. The backing path is borrowed. Keep the virtual
     * name for relative lookup unless the overlay requests the other name. */
    const char *(*external)(const void *find_ctx, const char *path, bool *use_external);
} ClangImportConfig;

/* Optional arena-owned cache of realpath, stat, and stripped header texts shared across calls on one module. */
struct ClangFileCache *clang_file_cache_new(Arena *arena);

typedef struct ClangModule {
    Arena *arena;
    StrView name;
    StrView *imports;
    uint32_t import_count;
    StrView *link_libs;
    uint32_t link_lib_count;
    StrView *link_frameworks;
    uint32_t link_framework_count;

    ClangStruct *structs;
    uint32_t struct_count;
    ClangEnum *enums;
    uint32_t enum_count;
    ClangFunc *funcs;
    uint32_t func_count;
    ClangConst *consts;
    uint32_t const_count;
    ClangTypedef *typedefs;
    uint32_t typedef_count;
    ClangObjCInterface *interfaces;
    uint32_t interface_count;

    ClangImportStats stats;
    char error_msg[256];
    ClangType *types;
    uint32_t type_count;
    struct ClangImportIndex *index;
    StrView *exports;
    uint32_t export_count;
    bool export_all;
    bool is_framework;
} ClangModule;

/* Initialize config for arm64. */
void clang_import_config_init(ClangImportConfig *cfg);

/* Import a single C/ObjC header file (follows #include / #import). */
ClangModule *clang_import_header(Arena *arena, const char *header_path,
                                 const ClangImportConfig *cfg);

/* Import C/ObjC header source directly from memory. */
ClangModule *clang_import_buffer(Arena *arena, const char *virtual_name,
                                 const char *src, uint32_t len,
                                 const ClangImportConfig *cfg);

/* What the preprocessor leaves of a header and all it includes, with every macro replaced. Lines that start with `#`
 * are `# 1 "file"`, `#pragma pack(...)`, `#pragma clang assume_nonnull begin` or `end`, and `#pragma clang
 * arc_cf_code_audited begin` or `end`. */
typedef struct ClangMacro { const char *name, *body, *file; } ClangMacro;   /* takes no arguments; body as written */
typedef struct ClangInclude { const char *file, *parent; } ClangInclude;
typedef struct ClangText {
    StrView text;
    const ClangMacro *macros;    /* those in force at the end, in the order of their definition */
    uint32_t macro_count;
    const ClangInclude *includes; /* each included header and the file that directly included it (plain mode) */
    uint32_t include_count;
    const char *trouble;         /* the first thing that was left out or not understood; NULL: none */
} ClangText;
/* `map_module` NULL: `path` is a header; else a module map, and this is the name of a module in it. */
bool clang_import_text(Arena *arena, const char *path, const char *map_module, const ClangImportConfig *cfg,
                       ClangText *out);

/* The headers that a module map gives to its modules, not the textual ones. `folder`: all in it. `path` is resolved,
 * `module` the outermost module. Returns how many; `*trouble`: the map cannot be read. */
typedef struct ClangMapHeader { const char *path, *module; bool folder; } ClangMapHeader;
uint32_t clang_map_headers(Arena *arena, const char *map_path, const ClangImportConfig *cfg, const ClangMapHeader **out,
                           const char **trouble);

/* Pass a qualified module name for a submodule, or NULL for the first module.
 * Explicit children are imported separately unless named by an export.
 * Inspect error_msg for map errors and stats.skipped_errors for skipped input. */
ClangModule *clang_import_modulemap(Arena *arena, const char *modulemap_path,
                                    const char *module_name,
                                    const ClangImportConfig *cfg);

/* Resolve a framework or system module in an SDK, including qualified
 * submodules. Default Swift header mode is 5.10. The caller can supply
 * __swift__ in defines to select a different version. Explicit search paths
 * and target settings in cfg are retained. */
ClangModule *clang_import_sdk(Arena *arena, const char *sdk_root, const char *module_name,
                              const ClangImportConfig *cfg);

/* Export parsed declarations to deterministic mmap-loadable RMOD1 .rapidmod file.
 * Returns 0 on success, -1 on error. */
int clang_import_write_rapidmod(const ClangModule *mod, const char *out_path,
                                const char *platform, const char *minos);

/* Imported modules and indexes share the caller's arena. Lookups by C name or
 * explicit Swift name are expected O(1). A missing name returns NULL. */
const ClangType *clang_mod_find_type(const ClangModule *mod, const char *name);
const ClangEnumCase *clang_mod_find_enum_case(const ClangModule *mod, const char *name);
const ClangObjCInterface *clang_mod_find_class(const ClangModule *mod, const char *name);
const ClangObjCInterface *clang_mod_find_protocol(const ClangModule *mod, const char *name);
const ClangObjCInterface *clang_mod_superclass(const ClangModule *mod, const ClangObjCInterface *iface);
/* Member queries search merged categories and walk the superclass chain with
 * cycle protection. They cost up to the member count along that chain. */
const ClangObjCProperty *clang_mod_find_property(const ClangModule *mod,
                                                const ClangObjCInterface *iface, const char *name);
const ClangObjCMethod *clang_mod_find_method(const ClangModule *mod, const ClangObjCInterface *iface,
                                            const char *selector, bool is_class_method);
const ClangStruct *clang_mod_find_struct(const ClangModule *mod, const char *name);
const ClangEnum *clang_mod_find_enum(const ClangModule *mod, const char *name);
const ClangFunc *clang_mod_find_func(const ClangModule *mod, const char *name);
const ClangConst *clang_mod_find_const(const ClangModule *mod, const char *name);
const ClangTypedef *clang_mod_find_typedef(const ClangModule *mod, const char *name);
const ClangObjCInterface *clang_mod_find_interface(const ClangModule *mod, const char *name);

#ifdef __cplusplus
}
#endif

#endif /* RAPIDC_CLANG_IMPORT_H */
