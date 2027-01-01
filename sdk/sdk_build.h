/*
 * sdk_build.h: the SDK image while it is being built. Shared by the files that load, resolve
 * and write it; readers use sdk_image.h only.
 *
 * Phases run in this order, each in its own file:
 *   sdk_load_modules    build_modules.c   modules.tsv
 *   sdk_load_swift      build_swift.c     one Swift interface and its decls.tsv
 *   sdk_load_clang      build_clang.c     one synthesized interface, clang.tsv and facts.tsv
 *   sdk_bind_generics   build_generics.c  type parameters and requirements
 *   sdk_resolve         build_resolve.c   names, extended types, conformances, scopes
 *   sdk_bind_symbols    build_symbols.c   symbols of declarations and conformances
 *   sdk_image_write     sdk_image_write.c
 */
#ifndef SDK_BUILD_H
#define SDK_BUILD_H

#include "sdk_image.h"
#include "../compiler/arena.h"
#include <stdio.h>

typedef struct SdkBuildModule {
    SdkModule info;              /* `exports` and `decls` are filled in from the lists below */
    const char *interface_flags;
    const char *links;           /* all it links: "framework:UIKit,library:swiftUIKit"; its own first */
    const char *forced_link;     /* "swiftUIKit": the one of these that is always loaded; NULL: none */
    const char *overlay_a, *overlay_b;  /* an overlay for this pair of imports, or NULL */
    uint32_t *exports;
    uint32_t export_count, export_cap;
    uint32_t *imports;           /* everything the interface imports, for resolving names */
    uint32_t import_count, import_cap;
    uint32_t *swift_imports;     /* what the text of its Swift interface imports, for SdkModule.imports */
    uint32_t swift_import_count, swift_import_cap;
    uint32_t *decls;             /* top level */
    uint32_t decl_count, decl_cap;
    StrView text, clang_text;    /* sources; the trees point into them */
    uint32_t rows, joined;       /* rows of decls.tsv that name a declaration of the text; found in it */
    uint32_t implicit;           /* members no text states, made from decls.tsv */
} SdkBuildModule;

/* Arrays in the build's arena. */
typedef struct SdkBuildSignature {
    SdkParam *params;
    uint32_t param_count;
    SdkParam result;
} SdkBuildSignature;

typedef struct SdkBuildGenerics {
    SdkGenericParam *params;
    uint32_t param_count;
    SdkRequirement *requirements;
    uint32_t requirement_count;
} SdkBuildGenerics;

typedef struct SdkBuildDecl {
    AstDecl *ast;                /* shared by the names of one `var a, b` or `case a, b` */
    uint32_t element;            /* which binding or case of it */
    AstDeclKind kind;
    const char *name, *full_name;
    const char *name_6, *full_name_6; /* in Swift 6 mode, with SDK_DECL_MODE_NAME; NULL: not known */
    SdkModuleId module;
    SdkDeclId parent, nominal;
    uint32_t flags;
    uint64_t mods;
    uint32_t introduced, deprecated, back_deployed_before;
    uint32_t src_start, src_end; /* offsets in the module's text or clang_text */
    const char *usr;             /* NULL: not joined */
    const char *mangled;         /* "$s..." without suffix; NULL: not known */
    const char *interface_type;  /* mangled, as the stock compiler gave it; NULL: not known */
    const char *extended_usr;    /* extensions */
    const char *conformances;    /* types and extensions: "explicit:s:SQ implied:s:s8SendableP+unchecked"; NULL: not known */
    SdkForeign *foreign;         /* NULL: a Swift declaration */
    const char **symbols;        /* SDK_SYM_KIND_COUNT entries, or NULL */
    SdkDeclId superclass;
    uint32_t *members;
    uint32_t member_count, member_cap;
    const char *generics_text;   /* as in decls.tsv; build_generics.c makes `generics` of it. NULL: none */
    const char *implicit_params; /* of an implicit function, as in decls.tsv; build_generics.c completes the tree */
    SdkBuildSignature *signature; /* NULL: none. Set by build_resolve.c */
    SdkBuildGenerics *generics;   /* NULL: none, or SDK_DECL_GENERICS_UNKNOWN. Set by build_swift.c, build_clang.c;
                                    the declarations in it by build_resolve.c */
    SdkIds attribute_types;       /* build_resolve.c */
    SdkDeclId alias_target;       /* build_resolve.c */
    bool has_body;               /* some function body or accessor body is kept */
    bool from_clang_text;
} SdkBuildDecl;

/* A name in a tree and what it refers to. */
typedef struct SdkTypeRef {
    const AstType *type;         /* NULL: empty slot */
    SdkDeclId decl;
} SdkTypeRef;

/* From a name to a number: see sdk_map_put. */
typedef struct SdkMap { struct SdkMapSlot *slots; uint32_t count, cap; } SdkMap;

typedef struct SdkBuild {
    Arena arena;
    const char *dir;             /* the work directory */
    const char *target;
    const char *sdk_build;       /* ProductBuildVersion of the SDK, from the first line of modules.tsv */
    FILE *report;                /* one TSV row for each thing that is not known */
    SdkBuildModule *modules;     /* [0] unused: ids are indexes */
    uint32_t module_count, module_cap;   /* counts include [0] */
    SdkBuildDecl *decls;         /* [0] unused */
    uint32_t decl_count, decl_cap;
    SdkConformance *conformances;
    uint32_t conformance_count, conformance_cap;
    SdkTypeRef *type_refs;       /* open addressing, power of two */
    uint32_t type_ref_count, type_ref_cap;
    struct SdkBuildExport *exports; /* build_exports.h */
    uint32_t export_count, export_cap;
    struct SdkSwiftSources *swift;  /* build_swift.c: operators and imports of every interface */
    SdkMap hidden_methods;       /* usrs of methods that a header writes and Swift does not see. build_clang.c */
    SdkMap designating;          /* usrs of the header classes that mark an init as designated */
    SdkMap header_types;         /* usrs of the types of headers, to their declarations. build_clang.c */
    bool allow_missing;          /* a module without its table of facts is kept, and reported */
    char error[512];             /* set by the phase that returned false */
} SdkBuild;

/* sdk_build.c: helpers. All grow; all abort the build with a message when memory runs out. */
bool sdk_build_init(SdkBuild *b, const char *dir, const char *target, FILE *report);
void sdk_build_free(SdkBuild *b);
SdkModuleId sdk_build_add_module(SdkBuild *b, const char *name);
SdkModuleId sdk_build_find_module(const SdkBuild *b, StrView name);   /* constant time */
SdkDeclId sdk_build_add_decl(SdkBuild *b);           /* zeroed; may move b->decls */
void sdk_build_push(uint32_t **items, uint32_t *count, uint32_t *cap, uint32_t value);
void sdk_build_add_member(SdkBuild *b, SdkDeclId parent, SdkDeclId member);
void sdk_build_add_conformance(SdkBuild *b, const SdkConformance *c);
void sdk_build_set_type(SdkBuild *b, const AstType *type, SdkDeclId decl);
SdkDeclId sdk_build_type(const SdkBuild *b, const AstType *type);
void sdk_build_report(SdkBuild *b, SdkModuleId module, const char *what, const char *name, const char *why);
bool sdk_build_fail(SdkBuild *b, const char *fmt, ...) __attribute__((format(printf, 2, 3))); /* false */

/* String to number, open addressing. Keys are not copied. */
void sdk_map_put(SdkMap *m, StrView key, uint32_t value);             /* replaces */
bool sdk_map_get(const SdkMap *m, StrView key, uint32_t *value);
void sdk_map_free(SdkMap *m);

/* A mapped text file, read row by row. Fields are unescaped into `arena` only when needed. */
typedef struct SdkTsv { const char *text; size_t size, pos; uint32_t line; const char *path; } SdkTsv;
bool sdk_tsv_open(SdkTsv *t, const char *path);      /* checks nothing but that it is readable */
int sdk_tsv_row(SdkTsv *t, Arena *arena, StrView *fields, int max); /* fields, 0 at end, -1: too many */
void sdk_tsv_close(SdkTsv *t);
void sdk_tsv_write(FILE *f, const char *field, bool last);           /* escapes; NULL is empty */

/* Phases. False: b->error says why. */
bool sdk_load_modules(SdkBuild *b);
bool sdk_load_swift(SdkBuild *b, SdkModuleId module);
bool sdk_load_clang(SdkBuild *b, SdkModuleId module);
/* build_swift.c: declarations for a parsed source, without `import`s and with every `#if` decided.
 * `text` is what it was parsed from. New ids are consecutive, in source order. */
bool sdk_build_add_source(SdkBuild *b, SdkModuleId module, StrView text, const SourceFile *source, bool from_clang);
bool sdk_bind_generics(SdkBuild *b);   /* build_generics.c, after all modules are loaded */
bool sdk_resolve(SdkBuild *b);
bool sdk_inherit_inits(SdkBuild *b);   /* build_inherit.c: what header classes get from their superclass */
bool sdk_bind_symbols(SdkBuild *b);
bool sdk_image_write(SdkBuild *b, const char *path);

/* sdk_image_ast.c: trees to bytes and back. */
typedef struct SdkBytes { uint8_t *data; size_t len, cap; } SdkBytes;

/* The only place where stock tools run. It is used to make an image, never while a program is
 * compiled. Another reader of headers can replace sdk_extract_clang and sdk_extract_facts as
 * long as it writes the same files, and can be tested against theirs.
 */
/* Extraction: one module, files as in SDK_IMAGE.md. False: a message is in err. */
typedef struct SdkExtract {
    const char *sdk;             /* path of the SDK */
    const char *target;          /* the triple, with version */
    const char *toolchain_bin;   /* where swift-frontend is */
    const char *cache;           /* module cache of the stock tools */
    const char *out;             /* the work directory */
} SdkExtract;
bool sdk_extract_module_list(const SdkExtract *x, char *err, size_t cap);     /* extract_symbols.c */
bool sdk_extract_symbols(const SdkExtract *x, const char *module, char *err, size_t cap);
bool sdk_extract_opaque(const SdkExtract *x, const char *module, char *err, size_t cap);  /* after swift */
bool sdk_extract_swift(const SdkExtract *x, const char *module, char *err, size_t cap);
bool sdk_extract_clang(const SdkExtract *x, const char *module, char *err, size_t cap);
bool sdk_extract_facts(const SdkExtract *x, const char *module, char *err, size_t cap); /* extract_facts.c */

/* extract_platform.c: modules beside the SDK. */
const char *sdk_platform_folder(Arena *a, const SdkExtract *x, int which);
bool sdk_platform_has(const SdkExtract *x, const char *module);
FILE *sdk_run_about(const SdkExtract *x, const char *module, char *const argv[], int *pid);
const char *sdk_platform_stub(Arena *a, const SdkExtract *x, const char *name, bool framework);
const char *sdk_platform_stub_at(Arena *a, const SdkExtract *x, StrView install);

/* sdk_json.c: a pull reader over a stream, for output that is too large to hold. */
typedef enum { SDK_JSON_END = 0, SDK_JSON_OBJ, SDK_JSON_OBJ_END, SDK_JSON_ARR, SDK_JSON_ARR_END,
               SDK_JSON_KEY, SDK_JSON_STR, SDK_JSON_NUM, SDK_JSON_TRUE, SDK_JSON_FALSE,
               SDK_JSON_NULL, SDK_JSON_ERROR } SdkJsonToken;
typedef struct SdkJson SdkJson;
SdkJson *sdk_json_open(FILE *f);
SdkJsonToken sdk_json_next(SdkJson *j);
StrView sdk_json_text(const SdkJson *j);             /* of the last KEY, STR or NUM; valid until next */
bool sdk_json_skip(SdkJson *j);                      /* the value that starts with the next token */
void sdk_json_close(SdkJson *j);

/* Runs argv, output to a pipe the caller reads and then passes to sdk_run_end. */
FILE *sdk_run(char *const argv[], int *pid);
bool sdk_run_end(FILE *f, int pid);                  /* true: exit status 0 */

#endif /* SDK_BUILD_H */
