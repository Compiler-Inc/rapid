/*
 * one.h: context, growing lists and refusals of the one general path (see DESIGN.md).
 *
 * Every function of the path takes a OneCx. There is no global state. Nothing here has a fixed limit.
 *
 * Two lifetimes, and no third:
 *   module   OneModule.arena. Everything that can be reached from a Ty, GenSig, Substs, Conf, IrSig, Dcl or DclConf,
 *            every cached symbol, TlClass, TlInfo and AbiCall. A worker compiles several files one after the other and
 *            finds in these tables what an earlier file put there, so none of it may point into cx->arena.
 *   file     OneCx.arena. Typed trees, IR, requests, homes, the object. Gone when the object is written or refused.
 * The tables grow in each worker for itself; what a file yields must not depend on which files came before it. So ids
 * are for side tables only: never for an order that can be seen in the object.
 *
 * Refusing: a stage that meets something it cannot translate exactly calls one_refuse and returns false or NULL. It
 * never substitutes a guess. One refusal is enough to leave the file to the stock compiler, but stages carry on with the
 * next function, so that the report lists every reason.
 */
#ifndef RAPIDC_ONE_H
#define RAPIDC_ONE_H

#include "arena.h"
#include "ast.h"
#include "mx_options.h"
#include "path_map.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- Growing lists in an arena ----
 *     ONE_VEC(IrBlock *) blocks;  or as a struct member
 *     *ONE_PUSH(cx->arena, &blocks) = b;
 * The list may move when it grows: keep indexes, not pointers to items. Items are zeroed. */
#define ONE_VEC(T) struct { T *items; uint32_t count, cap; }
#define ONE_PUSH(arena, v) \
    ((v)->items = one_grow((arena), (v)->items, (v)->count, &(v)->cap, sizeof(*(v)->items)), \
     &(v)->items[(v)->count++])
/* Room for one more item. Running out of memory ends the process with a message; it never returns NULL. */
void *one_grow(Arena *arena, void *items, uint32_t count, uint32_t *cap, size_t item_size);
/* Zeroed memory; never NULL. */
void *one_alloc(Arena *arena, size_t size);
#define ONE_NEW(arena, T) ((T *)one_alloc((arena), sizeof(T)))
#define ONE_NEW_N(arena, T, n) ((T *)one_alloc((arena), sizeof(T) * (size_t)(n)))
char *one_printf(Arena *arena, const char *fmt, ...) __attribute__((format(printf, 2, 3)));

/* A growing text, NUL-terminated after every call. */
typedef struct OneText {
    Arena *arena;
    char *items;
    uint32_t count, cap;
} OneText;
void one_text(OneText *t, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
void one_text_sv(OneText *t, StrView s);

/* ---- Options: all that can change the code of a file ---- */

/* -Onone, -O, -Osize. compiler/sema.h carries it as a number. */
typedef enum OneLevel { ONE_LEVEL_NONE = 0, ONE_LEVEL_SPEED, ONE_LEVEL_SIZE } OneLevel;

typedef struct OneOptions {
    const char *module_name;
    const char *package_name;          /* NULL if none */
    const char *target;                /* "arm64-apple-ios26.0-simulator" */
    uint32_t platform;                 /* Mach-O platform number */
    uint32_t min_os, sdk_version;      /* major << 16 | minor << 8 | patch */
    const char *sdk_path, *sdk_image_path;
    const char *sdk_table_path;        /* the checker's own older table, until it reads dcl.h; NULL: the checker knows
                                        * the module and its built-in library only */
    const char *const *module_images;  /* of imported modules that are not in the SDK */
    uint32_t module_image_count;
    const char *const *implicit_imports; /* -import-module names added to every source file */
    uint32_t implicit_import_count;
    const char *const *module_aliases; /* -module-alias Alias=Real entries */
    uint32_t module_alias_count;
    struct OneModuleOutput *module_image_out; /* optional declaration snapshot, never published by pipe_open */
    const char *const *defines;
    uint32_t define_count;
    const char *bridging_header;       /* NULL if none */
    bool import_underlying_module;     /* -import-underlying-module: load Clang module with module_name */
    const char *const *c_args;         /* what follows each -Xcc, see c_options.h; the paths in it are below too */
    uint32_t c_arg_count;
    const char *const *module_maps, *const *include_dirs, *const *framework_dirs;
    uint32_t module_map_count, include_dir_count, framework_dir_count;
    uint32_t language_mode;            /* 4, 5, or 6 */
    uint32_t language_mode_minor;      /* 2 for 4.2, 0 otherwise */
    bool default_main_actor;           /* -default-isolation MainActor */
    const char *const *features;       /* names of enabled upcoming and experimental features; also StrictConcurrency for
                                        * -strict-concurrency=complete, StrictMemorySafety for -strict-memory-safety. An
                                        * experimental one given as an upcoming one does nothing and is not listed */
    uint32_t feature_count;
    OneLevel optimize;                 /* as a condition: -O or -Osize */
    bool whole_module, split_objects, lazy_bodies;
    bool testable;                     /* -enable-testing */
    bool evolution;                    /* -enable-library-evolution */
    bool app_extension;                /* -application-extension: the names of platforms for extensions count too */
    bool parse_as_library;
    const char *entry_name;            /* of the C function that starts the program; NULL: main */
    bool debug_lines;                  /* -g or -gline-tables-only */
    bool debug_variables;              /* -g: variables and types too */
    bool warnings_as_errors;           /* -warnings-as-errors */
    bool suppress_warnings;            /* -suppress-warnings */
    OnePaths paths;                    /* how paths are written into records */
    const char *const *unknown_flags;  /* flags that may change code and that nobody understands: every file refused */
    uint32_t unknown_flag_count;
    const char *const *open_caps;      /* --one-open */
    uint32_t open_cap_count;
    const OnePlugin *plugins;          /* in the order of the command line */
    uint32_t plugin_count;
    bool plugins_unconfined;           /* -disable-sandbox */
    bool shadow;                       /* report every reason of every stage; the object is not used */
    bool verify_each;                  /* verify after every pass, not only at the two fixed points */
} OneOptions;

static inline const char *one_entry_name(const OneOptions *o) { return o->entry_name ? o->entry_name : "main"; }

/* Whether a flag turned it on, also as a part of StrictConcurrency. Language mode 6 is no flag. */
bool one_feature(const OneOptions *o, const char *feature);
/* Whether a feature that language mode 6 has is on. */
static inline bool one_has_6(const OneOptions *o, const char *feature) {
    return o->language_mode >= 6 || one_feature(o, feature);
}

/* ---- Refusals ---- */

typedef enum OneStage {
    ONE_PARSE = 0, ONE_DESUGAR, ONE_DECLS, ONE_CHECK, ONE_TREE, ONE_LOWER, ONE_VERIFY, ONE_EMIT, ONE_DATA, ONE_OBJECT,
    ONE_STAGE_COUNT
} OneStage;

typedef enum OneWhy {
    ONE_WHY_TODO = 0,     /* the handler is still a stub */
    ONE_WHY_CLOSED,       /* the capability has no proof yet, see one_caps.def */
    ONE_WHY_UNKNOWN,      /* a fact is missing: a type, a declaration, a layout, a symbol */
    ONE_WHY_UNSUPPORTED,  /* understood, and not translated on purpose */
    ONE_WHY_SOURCE,       /* the program is wrong; the stock compiler words the message */
    ONE_WHY_BUG,          /* a verifier or the object check found a mistake of ours */
    ONE_WHY_COUNT
} OneWhy;

typedef enum OneCap {
#define ONE_CAP(id, name, state) ONE_CAP_##id,
#include "one_caps.def"
#undef ONE_CAP
    ONE_CAP_COUNT
} OneCap;

typedef struct OneRefusal {
    OneStage stage;
    uint32_t file;        /* input active at the point of refusal */
    OneWhy why;
    OneCap cap;           /* the capability the construct belongs to; the report counts by it */
    SrcLoc loc;           /* line 0: no place */
    const char *place;    /* "file.c:123" of the caller in our own source */
    const char *text;     /* plain words, no names from the program */
    const char *symbol;   /* the function being compiled, or NULL; for local dumps only, never in reports */
} OneRefusal;
typedef ONE_VEC(OneRefusal) OneRefusals;

typedef struct OneCx OneCx;

/* ---- The module: made once by pipe_open, before the driver starts its workers ---- */

/* Places that only a system from `version` on reaches: `if #available` and what follows `guard #available`. */
typedef struct OneReached { uint32_t from, to, version; } OneReached;

typedef struct OneFile {
    const char *path;
    SourceFile *source;                /* our own tree, after the declaration part of the expansion (expand.h) */
    StrView text;                      /* what it was parsed from; places in the tree count from its start. Empty: not at hand */
    OneRefusals refusals;              /* met while the module was opened; they count when the file is compiled */
    OneRefusals mistakes;              /* errors in the source that ck_marks found then; they do not keep other files from being compiled */
    ONE_VEC(OneReached) reached;       /* as the file was written: places survive the expansion */
    uint8_t cap_used[ONE_CAP_COUNT];   /* the same for capabilities: expansion removes what used them */
} OneFile;

#define ONE_MODULE_HAS_PROMISED 1
typedef struct OneModule {
    Arena *arena;                      /* the module lifetime */
    const OneOptions *options;
    OneFile *files;
    uint32_t file_count;
    /* The tables. ty_table_new and dcl_table_new are called by whoever makes the module; each of the others is made by
     * its owner when he first needs it, and is NULL until then. */
    struct TyTable *types;             /* ty.h: types, signatures, substitutions, conformances */
    struct IrSigTable *sigs;           /* ir.h: lowered signatures */
    struct DclTable *dcls;             /* dcl.h: declarations, conformances, answers about them */
    struct DclImages *images;          /* dcl.h: the SDK, other modules, C headers */
    struct DclLists *lists;            /* dcl.h: ordered lists, overrides, conformances, witnesses */
    struct TlTable *lowered;           /* tl.h: TlClass, TlInfo, signatures of functions */
    struct AbiTable *abi;              /* one_abi.h: AbiCall, AbiBox. A plan that mentions an opened type or a pack
                                        * element belongs to one function: it lives in cx->arena and is not kept here */
    struct SymTable *symbols;          /* sym.h, sym_rt.h */
    struct TqModule *checker;          /* tq.h: the checker's context and what it was asked before the workers start */
    struct MxModule *macros;           /* mx.h: the plugins of macros and the texts that they made */
    const struct OperatorTable *operators;   /* parser.h: those that the texts of the module declare; NULL: none were read */
    struct TqSibling *siblings;        /* the same for other modules of the build, in each worker those it needed */
    const struct GateIndex *promised;  /* gate.h: made last in pipe_open, only read by the workers */
    struct DeriveLater *derive_later;  /* conf_facts.c: conformances of parts, not known while members were derived */
    struct ModuleImage **opened_images; /* pipe.c: opened once for operators, reused by dcl_add_module_images */
    uint32_t opened_image_count;
    struct TtConstCache *const_cache;  /* tt_constant.c: memoized reachability across files in the module */
    OneCx *opening;                    /* the context of everything that runs in pipe_open; NULL afterwards */
} OneModule;

void tt_const_cache_init(OneModule *m);
void tt_const_cache_free(OneModule *m);

/* Whether statements may stand outside of functions in this file, and its globals are set in their order: main.swift, or
 * the only file of the module, unless -parse-as-library was given. */
bool one_is_script_file(const OneModule *module, uint32_t file);

/* OneCx.file while the module is opened and no single file is being worked on. A refusal then counts for every file. */
#define ONE_NO_FILE UINT32_MAX

/* A shared lowering context retains a distinct lexical environment for each input. */
typedef struct OneFileScope {
    struct TqFile *checks;
    struct SendableMemo *sendable;
    struct DclNamedList *named;
    struct DclLookupCache *lookup_cache;
    struct TqMap *sibling_trees;
} OneFileScope;

void one_select_file(OneCx *cx, uint32_t file);

/* One is made for each object that is compiled. pipe_open uses one more: its `arena` is that of the module, and `file`
 * is set to the file being entered or expanded, so that a refusal reaches the right one. */
struct OneCx {
    Arena *arena;                      /* until the object is written */
    Arena *scratch;                    /* reset after every function */
    const OneOptions *options;
    OneModule *module;
    struct Rq *requests;               /* rq.h; NULL in pipe_open */
    OneFileScope *file_scopes;         /* indexed by source file during whole-module lowering */
    bool whole_object;                 /* all definitions are in this object */
    uint32_t file;                     /* index in the module, or ONE_NO_FILE */
    SourceFile *source;                /* module->files[file].source */
    OneRefusals refusals;
    bool has_race;                     /* race.h: the program is wrong, so no other backend may take the file */
    const char *symbol;                /* set by the drivers of lowering and emission */
    uint8_t cap_open[ONE_CAP_COUNT];
    uint8_t cap_used[ONE_CAP_COUNT];
    uint32_t hole_count;               /* tt_new_hole */
    struct TqFile *checks;             /* tq.h: the checker's answers for this file; NULL at first */
    struct TqLibrary *libraries;       /* the same for bodies of library functions, by module; see tq_close */
    struct SendableMemo *sendable;     /* dcl_sendable.c: what is known of the parts of a type; NULL at first */
    struct DclNamedList *named;        /* dcl_scope.c: written types noted in this context's arena; NULL at first */
    struct DclLookupCache *lookup_cache; /* dcl_scope.c: per-context memo for dcl_lookup after pipe_open */
    struct TqMap *sibling_trees;       /* the same for default values in other modules of the build: AstDecl -> TqFile */
    const char *infer_why;             /* why the last tq_infer_binding had no answer */
    struct OneFacts *facts;            /* expand_internal.h: only in pipe_open, once the macros are expanded */
    ONE_VEC(const struct Dcl *) without_constant;      /* tt_needs_constant said no */
    uint32_t constant_count;           /* TtConstant.number */
    uint64_t micros[ONE_STAGE_COUNT];
};

/* Always return false, so that `return one_refuse(...)` works. The text is formatted into cx->arena. */
bool one_refuse_at(OneCx *cx, const char *place, OneStage stage, OneWhy why, OneCap cap, SrcLoc loc,
                   const char *fmt, ...) __attribute__((format(printf, 7, 8)));
#define ONE_STR2(x) #x
#define ONE_STR(x) ONE_STR2(x)
#define ONE_HERE __FILE__ ":" ONE_STR(__LINE__)
#define one_refuse(cx, stage, why, cap, loc, ...) \
    one_refuse_at((cx), ONE_HERE, (stage), (why), (cap), (loc), __VA_ARGS__)
/* The body of a handler that nobody has written. */
bool one_todo(OneCx *cx, OneStage stage, OneCap cap, SrcLoc loc, const char *handler);

/* Every handler of a construct calls this first. Notes the use; false after a refusal if the capability is closed. */
bool one_use(OneCx *cx, OneStage stage, OneCap cap, SrcLoc loc);

/* Number of refusals now; compare later to learn whether something in between refused. */
static inline uint32_t one_mark(const OneCx *cx) { return cx->refusals.count; }
static inline bool one_clean_since(const OneCx *cx, uint32_t mark) { return cx->refusals.count == mark; }

const char *one_stage_name(OneStage s);
const char *one_why_name(OneWhy w);
const char *one_cap_name(OneCap c);
static inline SrcLoc one_no_loc(void) { SrcLoc l = {0, 0, 0, 0}; return l; }

/* Reads declarations without bodies: `decls { }` of the text forms, the prelude of the tests. The parser reads them like
 * a module interface, so `var x: T { get }` may stand anywhere; accessors have blanks between them, no `;`. The tree and
 * a copy of the text live as long as the module. NULL with *why "line:col: reason", counted from the start of `text`;
 * also for a statement. */
SourceFile *one_parse_decls(OneCx *cx, StrView text, const char **why);

/* A context for tests: a module with one empty file, options with defaults, own arenas, everything open. */
OneCx *one_test_cx(const char *module_name);
void one_test_cx_free(OneCx *cx);

#ifdef __cplusplus
}
#endif

#endif /* RAPIDC_ONE_H */
