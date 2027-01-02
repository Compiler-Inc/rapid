/*
 * module_image.h: what one module of a build tells the modules that import it, in one mapped file.
 *
 * The SDK image answers questions about thousands of declarations of which a program uses a few. A module of the same
 * build is small, and its importers need nearly the same of it as its own files do: every stored property and class
 * member, whatever its access, since layouts and vtables are not hidden behind library evolution. So the image holds its
 * files as they stand after expansion (`#if` decided, wrappers and derived members written out), as the trees of
 * sdk_image_ast.h, and dcl_source.c answers from them as it does for the module itself. What only the module can know
 * is kept beside the trees: inferred types, the types behind `some`, and what tells private declarations apart.
 *
 * Bodies are left out, except those that importers compile. A function whose body was left out has `has_body` and a NULL
 * `body`. Places in the source are left out too. So an edit inside of a body gives the same bytes, and the file is then
 * not written again: importers need not be compiled again.
 */
#ifndef RAPIDC_ONE_MODULE_IMAGE_H
#define RAPIDC_ONE_MODULE_IMAGE_H

#include "dcl.h"
#include "module_output.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- The two ends ---- */

/* The image of the module being compiled. After dcl_infer_all, in one process. An answer that is not known is written as
 * such. False: *why; nothing was written. */
bool module_image_write(OneCx *cx, const char *path, const char **why);
/* The driver needs the same declarations, but must check every file before publishing them. */
bool module_image_prepare(OneCx *cx, OneModuleOutput *out);

/* Enters the modules of OneOptions.module_images that the files import, directly or through another one of them. Called
 * by dcl_open_images once the SDK is there. An image that is missing or damaged is refused. */
bool dcl_add_module_images(OneCx *cx);

/* The modules of the build that are entered, those of C headers too, for the checker: it reads the same trees. */
typedef struct ModuleSource {
    StrView name;
    const char *package_name;          /* NULL: none */
    const SourceFile *const *files;
    uint32_t file_count;
    bool default_main_actor;
    bool everywhere;                   /* the bridging header: every file sees it */
    bool from_c;                       /* built from C/Objective-C headers */
    uint32_t language_mode;            /* 0: not known */
    const Dcl *module;
} ModuleSource;
const ModuleSource *dcl_module_sources(OneCx *cx, uint32_t *count);
/* What `module`, one of them, is itself, and the others as it sees them. The one that is compiled is not among them. */
const ModuleSource *dcl_module_sources_of(OneCx *cx, const Dcl *module, ModuleSource *itself, uint32_t *count);

/* Whether a module of the build that is entered defines that symbol for others. NO is said only when all of them know all
 * of their symbols. YES: since when in `*since`, as sym_since says it for this module. Read only, so that every worker may
 * ask. */
typedef enum ModuleDefines { MODULE_DEFINES_UNKNOWN = 0, MODULE_DEFINES_NO, MODULE_DEFINES_YES } ModuleDefines;
ModuleDefines dcl_module_defines(OneCx *cx, const char *symbol, uint32_t *since);

/* ---- The file ---- */

typedef struct ModuleImage ModuleImage;

/* The symbols that the objects of the module define for other modules, without the underscore in front. `all`: nothing that
 * is missing here is there. The file keeps a hash of 64 bits for each of them, in order, and since when it is there: a client
 * may be run with an older library that lacks what is newer than the oldest system, so it has to import that weakly. */
typedef struct ModuleSymbols {
    const char *const *names;
    uint32_t count;
    bool all;
    const uint32_t *since;             /* one for each name, as sym_since says it; NULL: all are always there */
} ModuleSymbols;

typedef struct ModuleImageInfo {
    const char *name, *abi_name;
    const char *package_name;          /* NULL: none */
    const char *target;
    const char *features;              /* the names of OneOptions.features, separated by commas */
    uint32_t language_mode;            /* of its initial values: 6 with IsolatedDefaultValues too */
    bool evolution, default_main_actor, testable;
    bool mode_6;                       /* the whole module is built in language mode 6 */
    bool underlying;                   /* also exports a Clang module with the same name */
} ModuleImageInfo;

typedef enum ModuleAnswerKind {
    MODULE_ANSWER_TYPE = 1,            /* of a binding without annotation */
    MODULE_ANSWER_OPAQUE,              /* behind the `some` result number `index` */
    MODULE_ANSWER_ISOLATION            /* `index`: DclIsoKind | number of the parameter << 8; `text`: the global actor */
} ModuleAnswerKind;

typedef struct ModuleAnswer {
    ModuleAnswerKind kind;
    uint32_t decl;                     /* number in the file: module_image_decls */
    uint32_t sub, index;
    const char *text;                  /* as ty_print writes it; NULL: not known */
} ModuleAnswer;

typedef struct ModuleImageFile {
    const SourceFile *source;
    const char *discriminator;         /* NULL: nothing in it is private */
    const char *open;                  /* reason why its declarations are not complete; NULL: they are */
    const ModuleAnswer *answers;       /* by `decl` */
    uint32_t answer_count;
} ModuleImageFile;

/* `why` lives in `arena`. */
bool module_image_encode(Arena *arena, OneModuleOutput *out, const ModuleImageInfo *info, const ModuleImageFile *files,
                         uint32_t file_count, const ModuleSymbols *symbols);
bool module_image_save(Arena *arena, const char *path, const ModuleImageInfo *info, const ModuleImageFile *files,
                       uint32_t file_count, const ModuleSymbols *symbols, const char **why);
ModuleImage *module_image_open(Arena *arena, const char *path, const char **why);
/* Only a survey may read a survey image. Normal builds and format tests use module_image_open. */
ModuleImage *module_image_open_for(Arena *arena, const char *path, const OneOptions *options, const char **why);
static inline bool module_image_survey(const OneOptions *options) {
    return options && options->module_image_out && options->module_image_out->survey;
}
void module_image_close(ModuleImage *image);     /* the trees go with it */
const ModuleImageInfo *module_image_info(const ModuleImage *image);
uint32_t module_image_file_count(const ModuleImage *image);
bool module_image_defines(const ModuleImage *image, const char *symbol, uint32_t *since);
bool module_image_knows_symbols(const ModuleImage *image);      /* ModuleSymbols.all */
/* The trees are made anew in every call. False: the image is damaged. */
bool module_image_file(ModuleImage *image, Arena *arena, uint32_t index, ModuleImageFile *out);
/* The operators and precedence groups it declares, as source text for parse_operator_table: needed before the files that
 * import the module are parsed. */
StrView module_image_operators(const ModuleImage *image);

/* A copy that shares everything but what it leaves out, and in `*originals`, if not NULL, the declaration behind each
 * number. `cx` finds members that are entered but not in the tree; NULL: there are none. */
typedef ONE_VEC(const AstDecl *) ModuleDecls;
SourceFile *module_image_strip(OneCx *cx, Arena *arena, const SourceFile *source, ModuleDecls *originals);
/* The declarations of a file by number: each one in front of its members. */
void module_image_decls(Arena *arena, const SourceFile *source, ModuleDecls *out);

/* The Swift text that a C header became (dcl_headers.c). False: it is no such module. `*missing`: how many declarations
 * it has that are not imported, `*first` the first reason. */
struct DclMod;
/* Enters a C module of a module map of the options if there is one with that name; it may be there already. */
bool dcl_add_map_module(OneCx *cx, StrView name);
/* Preprocesses and reads the headers of independent map modules in parallel before dcl_add_map_module consumes them. */
void dcl_prefetch_map_modules(OneCx *cx, const StrView *names, uint32_t count);
/* Whether a header of this build declares the class that the runtime knows by that name. Objects of C define it. */
bool dcl_header_has_class(OneCx *cx, StrView name);
bool dcl_header_text(const struct DclMod *mod, StrView *text, uint32_t *missing, const char **first);
/* What is missing in it, `i` from 0 on. False: no more. */
bool dcl_header_left_out(const struct DclMod *mod, uint32_t i, StrView *name, const char **why);

#ifdef __cplusplus
}
#endif

#endif /* RAPIDC_ONE_MODULE_IMAGE_H */
