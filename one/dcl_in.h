/*
 * dcl_in.h: what the files dcl_*.c share. Nobody else includes this, with one exception: whoever brings in declarations
 * from an image or a header (dcl_image.c, dcl_headers.c, dcl_module_image.c) fills in a DclImageOps.
 *
 * Two kinds of modules:
 *   from source  the module being compiled, and in tests the library prelude. Answered here, from the syntax tree.
 *   from image   every query goes to the DclImageOps of the image. Dcl.image is its number, counted from 1.
 */
#ifndef RAPIDC_ONE_DCL_IN_H
#define RAPIDC_ONE_DCL_IN_H

#include "dcl.h"

#include <stdint.h>

/* ---- Lists and names ---- */

typedef ONE_VEC(const Dcl *) DclVec;

typedef struct DclNameEntry { const Dcl *d; uint32_t next; } DclNameEntry;      /* `next`: index + 1, 0 ends */
typedef struct DclNameSlot { StrView name; uint32_t hash, first, last; } DclNameSlot;
typedef struct DclNames {
    DclNameSlot *slots;
    uint32_t cap, used;
    ONE_VEC(DclNameEntry) entries;
} DclNames;
/* Takes a declaration at the top of a source file out of it: what a macro made that is not meant. */
void dcl_forget(OneCx *cx, const AstDecl *decl);
void dcl_names_add(Arena *arena, DclNames *names, StrView name, const Dcl *d);
/* for (uint32_t i = dcl_names_first(n, name); i; i = n->entries.items[i - 1].next) ... in order of entry */
uint32_t dcl_names_first(const DclNames *names, StrView name);
uint32_t dcl_names_hashed(const DclNames *names, StrView name, uint32_t hash);

/* ---- One question about one declaration ----
 * An answer "not known" that came about because a question further out is still open is not kept: it may be answered
 * once that one is closed. */

typedef struct DclAsk { uint32_t depth; uint8_t state; } DclAsk;
typedef enum DclAsked { DCL_ASK_NEW = 0, DCL_ASK_BUSY, DCL_ASK_DONE } DclAsked;

/* ---- Records behind the handles ---- */

typedef struct DclFile DclFile;
typedef struct DclMod DclMod;

/* A type, a protocol or an extension. */
typedef struct DclBody {
    DclVec members;
    DclNames names;
    bool init_accessors;            /* a property here has one, see dcl_link_init_accessors */
    bool members_in;                /* the second step has run */
    bool broken;                    /* what the second step returned, for whoever asks for it again */
    bool completed;                 /* what nobody wrote is there too */
    const char *open;               /* members are missing, for this reason; NULL: complete */
    bool leaves_base_inits;         /* class: only a derived init makes it, so those of its superclass are not overridden */
    DclVec extensions;              /* of a type: those from source, in order of files */
    DclNames in_extensions;         /* of a type: name -> its extension with members of that name, some more than once */
    DclVec stated;                  /* of a type: the protocols that it and its extensions state */
    uint32_t stated_by;             /* `stated` holds for so many extensions, plus 1; 0: not worked out */
    enum { DCL_NOT_ASKED = 0, DCL_NOT_SHOWN, DCL_IS_SHOWN } objc_members;   /* @objcMembers here or above */
    const Dcl *nominal;             /* of an extension; NULL: not found */
    DclAsk heritage;
    bool heritage_known;
    DclVec protocols;               /* as stated in the inheritance clause, compositions taken apart */
    const Ty *superclass;           /* class: the stated one, NULL: none. In terms of the signature of the class */
    const AstType *late_superclass; /* its arguments wait for the end of settling: until then only the class is known */
    const Dcl *late_scope;          /* where they are looked up */
    const Dcl *zero_init;           /* C struct synthesized init() when absent from image */
    bool any_object, not_copyable, not_escapable;
} DclBody;

typedef struct DclGenericName { StrView name; const AstGenericParam *ast; const AstType *opaque; } DclGenericName;

typedef struct DclFacts {
    DclAsk sig, type, params, storage, iso;
    const GenSig *sig_answer;
    bool sig_known;
    const Ty *type_answer;
    const DclParam *param_items;
    uint32_t param_count;
    bool params_known;
    DclStorage storage_answer;
    bool storage_known;
    DclIso iso_answer;
    const Dcl *self_param;
    const Dcl *accessors[DCL_ACC_COUNT];
    AstAccessor *short_getter;      /* of a subscript whose body has no `get` around it */
    struct DclLocals *locals;       /* declarations in the body, see dcl_locals */
    /* Members nobody wrote. */
    const Dcl *base_init;           /* an init that a class inherits: the one of the superclass */
    DclVec fields;                  /* a memberwise init: the properties it sets, one for each parameter */
    bool memberwise;
    const Dcl *set_through;         /* of a stored property: the one whose init accessor sets it */
    bool set_by_value;              /* ... and has an initial value: that takes the place of its own */
    bool set_twice;                 /* more than one does */
    DclAsk demands;                 /* of a protocol, see dcl_proto_reqs */
    bool demands_known;
    const GenReq *demand_items;
    uint32_t demand_count;
    bool given;                     /* from outside: dcl_add_implicit, dcl_add_fact */
} DclFacts;

typedef struct DclRec {
    Dcl d;                          /* first: a const Dcl * is a DclRec * */
    DclAccess formal;               /* as written or by default, without what contains it */
    bool local;                     /* declared inside a body, top-level code or an initial value */
    bool settled;                   /* access and flags are final, see dcl_settle */
    bool settling;                  /* what it inherits is being settled, see settle_superclass */
    bool objc_known;                /* infer_objc has seen it */
    DclFile *in;                    /* NULL for modules and image declarations */
    DclMod *mod;
    const char *why;
    const struct TtBody *around;    /* of a local one, see dcl_body_around */
    const struct TtBody *built;     /* of a local function, see dcl_local_body */
    DclBody *body;
    DclFacts *facts;
} DclRec;

static inline DclRec *dcl_rec(const Dcl *d) { return (DclRec *)(uintptr_t)d; }
static inline bool dcl_from_image(const Dcl *d);

typedef struct DclImport {
    DclMod *mod;                    /* NULL: not available */
    StrView module, member;         /* `import struct M.S`: member "S" */
    bool exported, testable, preconcurrency, implementation_only;
    bool submodule;                 /* `import M.S` */
    bool weak;                      /* @_weakLinked: everything of the module may be missing */
    DclAccess access;               /* access level of the import (InternalImportsByDefault) */
    const AstAttrList *spi;         /* its attributes, if @_spi is one of them */
} DclImport;

/* `import A` and `import B` in one file bring a third module, which the SDK declares beside A for this pair: A, `of`, is
 * also a name for what it has. `member`: that of the import of A; what the file takes of B does not matter. */
typedef struct DclOverlay {
    const DclMod *mod, *of;
    StrView member;
} DclOverlay;

struct DclFile {
    SourceFile *source;
    DclMod *mod;
    uint32_t index;                 /* in OneModule.files; UINT32_MAX for a library */
    DclVec top;
    ONE_VEC(DclImport) imports;
    bool has_exported, has_implementation_only;
    ONE_VEC(DclOverlay) overlays;   /* of the first `overlays_for` imports: see dcl_find_overlays */
    uint32_t overlays_for;
    const char *discriminator;
    struct DclLocals *locals;       /* of its top-level code */
    AstDecl **no_code_in;           /* this list, with that many, has no top-level code */
    uint32_t no_code_count;
    const void *plain_decls;        /* the list of declarations that was seen to hold no code, */
    uint32_t plain_count;           /* and its length: expansion may still replace it */
    const char *open;               /* top-level declarations are missing, for this reason */
    bool members_in;
    enum { DCL_WAITS_ASK, DCL_WAITS_NOT, DCL_WAITS } waits;      /* dcl_script_waits */
};

struct DclMod {
    const Dcl *dcl;
    StrView name;
    DclNames names;                 /* top level, all files */
    ONE_VEC(DclFile *) files;       /* from source */
    uint32_t files_to_fill;         /* of them, those whose members are not in yet */
    const struct DclImageOps *ops;  /* from image */
    void *ops_ctx;
    const char *abi_name;           /* a library from source whose symbols use another name; NULL: `name` */
    uint32_t image;                 /* 0: the module being compiled */
    bool evolution;                 /* types without @frozen may change their layout */
    const OneOptions *options;      /* with `built_here`: what decides the meaning of its source */
    uint32_t built_in;              /* the language mode of an image; 0: not known */
    bool keeps_boxes;               /* dcl_keeps_boxes, of an image */
    bool built_here;                /* an image of a module of this build: what nobody wrote has to be added, as in source */
    bool has_implementation_type;   /* a source declaration marked @_implementationOnly */
    bool weakly_imported;           /* a file of the module being compiled says @_weakLinked */
    bool same_package;              /* its `package` declarations can be seen */
    bool testable;                  /* with `built_here`: built with -enable-testing */
    const char *package_name;       /* with `built_here`; NULL: none */
    bool default_main_actor;        /* with `built_here` */
    uint32_t language_mode;         /* with `built_here`: that of the module; 6 with IsolatedDefaultValues too; 0: not known */
    const struct DclImageOps *over; /* from source, but these answers come first: a C header (foreign, reach, isolation) */
    void *over_ctx;
    const char *(*left_out)(void *over_ctx, StrView name);   /* why a name it has cannot be found; NULL: it has none */
    const struct ModuleImage *symbols;   /* with `built_here` from a module image: which symbols the module defines for others */
    struct DclMod *bridging;        /* the declarations of the bridging header, which every file of the module sees */
};

/* What an image has to answer. Same meaning as the function of dcl.h with that name; every one may be NULL, which is
 * "not known". The records are made with dcl_make_imported, once for each image_id. A declaration that has a syntax tree
 * (Dcl.ast) may leave heritage, type, params, storage, accessor, isolation, semantics, attr_role, raw_layout and primary to
 * the rules for source: with NULL they are answered from the tree. */
typedef struct DclImageOps {
    /* All top-level declarations of that name, the ones of re-exported modules included. False, here and below: one of
     * them cannot be read; then nobody may choose among the others. */
    bool (*top)(OneCx *cx, void *ctx, const Dcl *module, StrView name, DclVec *out);
    /* Members with that base name of `type`, a type of any module, and of its extensions in this image. */
    bool (*members_named)(OneCx *cx, void *ctx, const Dcl *type, StrView name, DclVec *out);
    bool (*members)(OneCx *cx, void *ctx, const Dcl *type_or_ext, DclList *out);
    /* What a name in the tree of a declaration of this image means. *out NULL: it is looked up as in source, which finds
     * generic parameters and `T.Element`, but nothing at the top level. False: that declaration cannot be read. */
    bool (*named)(OneCx *cx, void *ctx, const AstType *type, const Dcl **out);
    /* The declaration whose mangled name that is, `$s1M1fQryF`. NULL: not in this image. */
    const Dcl *(*by_mangled)(OneCx *cx, void *ctx, StrView mangled);
    /* Instead of looking at the default values and attributes of written parameters: sets def, expr and builder. */
    bool (*params_done)(OneCx *cx, void *ctx, const Dcl *d, DclParam *items, uint32_t count);
    /* What the clause behind its name states: of a type, an extension, an associated type. */
    bool (*heritage)(OneCx *cx, void *ctx, const Dcl *type, DclVec *protocols, const Ty **superclass);
    bool (*sig)(OneCx *cx, void *ctx, const Dcl *d, const GenSig **out);
    const Ty *(*type)(OneCx *cx, void *ctx, const Dcl *d);
    bool (*params)(OneCx *cx, void *ctx, const Dcl *d, const DclParam **out, uint32_t *count);
    bool (*storage)(OneCx *cx, void *ctx, const Dcl *d, DclStorage *out);
    /* What an attribute written on `d` names, by the last part of its name. NULL: not known. */
    const Dcl *(*attr_named)(OneCx *cx, void *ctx, const Dcl *d, StrView name);
    /* Corrections to a storage that was read from the tree: whether it is stored and can be set, and whether an accessor
     * that nobody wrote can be called. */
    void (*correct)(OneCx *cx, void *ctx, const Dcl *d, const AstAccessor *accs, uint32_t count, DclStorage *out);
    bool (*has_accessor)(OneCx *cx, void *ctx, const Dcl *d, DclAcc which);
    const Dcl *(*accessor)(OneCx *cx, void *ctx, const Dcl *d, DclAcc which);
    DclIso (*isolation)(OneCx *cx, void *ctx, const Dcl *d);
    DclReach (*reach)(OneCx *cx, void *ctx, const Dcl *d);
    const struct SdkForeign *(*foreign)(OneCx *cx, void *ctx, const Dcl *d);
    uint32_t (*introduced)(OneCx *cx, void *ctx, const Dcl *d);
    uint32_t (*back_deployed)(OneCx *cx, void *ctx, const Dcl *d);          /* as dcl_back_deployed; `d` is no accessor */
    bool (*semantics)(OneCx *cx, void *ctx, const Dcl *d, const StrView **out, uint32_t *count);
    /* The parameter with that name that `d` itself declares; may not ask for the signature of `d`, which is made with it. */
    bool (*generic_index)(OneCx *cx, void *ctx, const Dcl *d, StrView name, uint32_t *depth, uint32_t *index, bool *is_pack);
    StrView (*generic_name)(OneCx *cx, void *ctx, const Dcl *d, uint32_t depth, uint32_t index);
    const char *(*abi_name)(OneCx *cx, void *ctx, const Dcl *module);
    /* What an attribute that names this type is, for types with @propertyWrapper, @resultBuilder, @globalActor. */
    DclAttr (*attr_role)(OneCx *cx, void *ctx, const Dcl *type);
    bool (*raw_layout)(OneCx *cx, void *ctx, const Dcl *type, DclRawLayout *out);
    bool (*proto_reqs)(OneCx *cx, void *ctx, const Dcl *proto, const GenReq **out, uint32_t *count);
    /* Names of the primary associated types: `protocol P<A, B>`. */
    bool (*primary)(OneCx *cx, void *ctx, const Dcl *proto, const StrView **names, uint32_t *count);
} DclImageOps;

typedef struct DclAstKey { const AstDecl *ast; uint32_t sub; const Dcl *d; } DclAstKey;

/* `rival` of `in` has the name that `type` was found by, further out; `loc`: where the name stands. */
typedef struct DclRival { const Ty *type; const Dcl *rival, *in; SrcLoc loc; } DclRival;
typedef struct DclAliasUse { const Dcl *alias, *scope; const Ty *base; SrcLoc loc; } DclAliasUse;

/* An answer of dcl_can_import. */
typedef struct DclCanImport {
    StrView path;
    const char *version;
    bool underlying, known, yes;
} DclCanImport;

struct DclTable {
    Arena *arena;
    ONE_VEC(DclRec *) all;                  /* by Dcl.id */
    DclAstKey *by_ast;                      /* open addressing */
    uint32_t by_ast_cap, by_ast_used;
    ONE_VEC(DclMod *) mods;                 /* mods[0]: the module being compiled */
    ONE_VEC(DclMod *) member_sources;       /* the modules with a members_named callback, in module order */
    DclNames mod_names;                     /* module name -> DCL_MODULE */
    DclMod *swift;
    DclVec loose_extensions;                /* whose type is not looked up yet */
    DclVec new_actors;                      /* from source: some file may still have an extension that chooses the executor */
    DclVec incomplete;                      /* types whose unwritten members are still to be added */
    uint32_t filling;                       /* bodies that are being entered */
    DclVec lost_extensions;                 /* whose type was not found; tried again when more names come in */
    DclVec unsettled;                       /* types whose access and flags wait for the names of all files */
    bool settling;
    const DclMod *hidden_module;            /* while loading the Clang part by the Swift part's name */
    uint32_t depth, cycle_to;               /* open questions, see DclAsk */
    uint32_t import_gen;                    /* bumped whenever any file adds an import or bridging is set */
    bool complete;                          /* the members of all files are entered, see dcl_infer_all */
    ONE_VEC(DclAsk *) too_early;            /* what was not known before that: it is asked again */
    const Dcl *known[DCL_K_COUNT];
    bool known_missing[DCL_K_COUNT];
    ONE_VEC(const Ty *) assoc_open;         /* (type, associated type) pairs that are being looked up */
    ONE_VEC(DclRival) rivals;               /* see dcl_names_hold */
    ONE_VEC(DclAliasUse) alias_uses;        /* constrained aliases used in declaration types */
    struct HeaderMaps *header_maps;         /* dcl_headers.c */
    ONE_VEC(DclCanImport) imports;          /* dcl_import.c; only while the files are opened */
};

/* While members are expanded and derived much is asked too early. An answer stays, "not known" must not: from here on it is
 * worked out again when it is needed. `complete`: the members of all files are entered, and nothing gets better any more. */
void dcl_ask_again(OneCx *cx, bool complete);
void dl_ask_again(OneCx *cx, bool complete);            /* the part of dcl_lists.c */

/* dcl_table.c */
DclTable *dcl_table(OneCx *cx);
DclRec *dcl_new(OneCx *cx, DclKind kind, StrView name, const Dcl *parent);
DclFacts *dcl_facts_of(OneCx *cx, const Dcl *d);
DclBody *dcl_body_of(OneCx *cx, const Dcl *d);
void dcl_put_ast(OneCx *cx, const AstDecl *ast, uint32_t sub, const Dcl *d);
DclAsked dcl_ask(DclTable *t, DclAsk *a);
void dcl_told(DclTable *t, DclAsk *a, bool known);
/* Keeps the reason and returns false. */
bool dcl_unknown(OneCx *cx, const Dcl *d, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
DclMod *dcl_mod_named(OneCx *cx, StrView name, bool create);
bool dcl_load_underlying(OneCx *cx, DclMod *mod);
/* A module that is answered by `ops`; its number becomes Dcl.image of its declarations. */
DclMod *dcl_add_image(OneCx *cx, const char *module_name, const DclImageOps *ops, void *ctx);
/* A declaration of an image. The caller fills in what `like` cannot say afterwards through dcl_rec. */
DclRec *dcl_make_imported(OneCx *cx, DclMod *mod, uint32_t image_id, const Dcl *like);
/* A library module written as source: the prelude of the tests. Several files may add to one module. */
bool dcl_add_library(OneCx *cx, const char *module_name, SourceFile *source);
static inline bool dcl_from_image(const Dcl *d) { return dcl_rec(d)->mod && dcl_rec(d)->mod->ops; }
#define DCL_OPS(d) (dcl_rec(d)->mod->ops)
#define DCL_OPS_CTX(d) (dcl_rec(d)->mod->ops_ctx)

/* dcl_source.c */
void dcl_settle(OneCx *cx);              /* binds extensions and completes flags; runs before every lookup */
/* Access and flags of one record of an image that has a tree. The record of what is around it comes first. */
void dcl_settle_imported(OneCx *cx, DclRec *r);
DclAccess dcl_formal_access(const Dcl *d);
uint32_t dcl_name_count(const AstDecl *decl);                              /* names that one AstDecl declares */
const AstIdent *dcl_name_at(const AstDecl *decl, uint32_t sub, uint32_t *binding, const AstPattern **pattern);
bool dcl_has_attr(AstAttrList attrs, const char *name);                    /* name with the `@` */
const AstAttr *dcl_get_attr(AstAttrList attrs, const char *name);
static inline bool dcl_is_word_char(char c) {
    return c == '_' || c == '$' || (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c & 0x80);
}
AstAttrList dcl_attrs(const Dcl *d);
uint64_t dcl_mods(const Dcl *d);
/* The declarations inside the body of a function, accessor or initial value, in the order of the source. */
typedef struct DclLocal {
    const AstDecl *decl;
    uint32_t sub;
    StrView name;
    uint32_t number;                     /* among those of that name in the same function or closure */
    uint32_t closure;                    /* 0: directly in the body; else the number of the closure, from 1 */
    uint32_t block;                      /* index into blocks */
    uint32_t next;                       /* same name, index + 1 */
} DclLocal;
typedef struct DclBlock { uint32_t parent, first, last; } DclBlock;        /* offsets in the source */
typedef struct DclLocals {
    ONE_VEC(DclLocal) items;
    ONE_VEC(DclBlock) blocks;
    DclNameSlot *slots;                  /* name -> items */
    uint32_t cap, used;
    bool placed;                         /* every node has a place in the source */
} DclLocals;
/* `file`: whose top-level code is meant, if `owner` is a module. */
const DclLocals *dcl_locals(OneCx *cx, const Dcl *owner, DclFile *file);
/* The declaration `ast` in there; NULL: none. */
const DclLocal *dcl_local_of(const DclLocals *l, StrView name, const AstDecl *ast, uint32_t sub);
DclFile *dcl_file_of(OneCx *cx, uint32_t index);                            /* of this module; NULL: none */
/* Whether the body uses `name` where nothing that it declares itself has that name. */
bool dcl_body_mentions(OneCx *cx, AstStmt *const *body, uint32_t count, const char *name);
/* Whether the statements of a main file are async code. */
bool dcl_main_waits(const SourceFile *source);

/* dcl_evolve.c. The first is for a type or a declaration outside of types: other modules know it, by their source or through
 * a body that they compile. Both, and dcl_promises_layout, work as soon as its access is known. */
bool dcl_is_exported(const Dcl *d);
/* What `d` itself says about the first system that has it; 0: nothing. For a declaration with a syntax tree. */
uint32_t dcl_stated_version(OneCx *cx, const Dcl *d);
/* `d` is @_spi, and `from` does not import one of its groups. */
bool dcl_is_foreign_spi(const Dcl *d, const DclFile *from);
const DclImport *dcl_implementation_import(const Dcl *d, const DclFile *from);

/* dcl_scope.c */
typedef struct DclSigBuild DclSigBuild;
typedef struct DclTypeCx {
    OneCx *cx;
    const Dcl *scope;                    /* names are looked up from here outwards */
    const Dcl *asked;                    /* gets the reason */
    DclSigBuild *build;                  /* the signature of `scope` is being worked out */
    const GenSig *in;                    /* else it is this one */
    const Dcl *opaque_owner;             /* `some P` is result number opaque_next of it */
    uint32_t opaque_next;
    bool opaque_params;                  /* `some P` is an unnamed generic parameter of `scope` */
    bool heritage;                       /* the clause after the name of a type: its own members are not in scope */
    bool written;                        /* a type in a body, not one of a declaration */
    TyAnswer *as_written;                /* equalities in `in` are not applied; becomes NO behind an alias where one is */
    bool *left_out;                      /* a value follows, which can say what the type leaves out: `Set`, `[_]`. Set if it does */
    const Ty **repeat_pack;              /* the first explicit each in the innermost expansion */
    uint8_t alias_depth;                 /* guards recursive expansion of aliases inside a protocol signature */
} DclTypeCx;
const Ty *dcl_type_in(DclTypeCx *t, const AstType *type);
/* As dcl_resolve, for names written in the inheritance clause itself. */
const Ty *dcl_resolve_clause(OneCx *cx, const AstType *type, const Dcl *scope);
/* All arguments of the specialization, including those on the enclosing types. NULL if not known. */
const Ty *const *dcl_specialization_args(DclTypeCx *t, const Dcl *d, const AstType *named);
/* The value of a type that is written as a number, NULL: it is not. *known false: a number too large to tell. */
const Ty *dcl_number_in(DclTypeCx *t, const AstType *type, bool *known);
/* Is the type of `d` the same without the equalities that hold there? NO for `func f(_: T.E)` where T.E == Int. */
TyAnswer dcl_as_written(OneCx *cx, const Dcl *d);
const Ty *dcl_own_argument(OneCx *cx, const GenSig *sig, uint32_t number);
/* A parameter's type: function types do not escape unless they say so. */
const Ty *dcl_param_type_in(DclTypeCx *t, const AstType *type, TyParam *out);
const Ty *dcl_escaping(OneCx *cx, const Ty *type);
const AstType *dcl_plain_type(const AstType *type);                        /* without attributes and specifiers */
bool dcl_is_class_word(const AstType *type);    /* the word of `protocol P: class`, not a type named `class` in backticks */
/* Of a type, an extension or an associated type. */
bool dcl_heritage(OneCx *cx, const Dcl *type, const DclVec **protocols, const Ty **superclass);
/* Module-level declarations that code of `file` sees; types only if `types`. False: one of them cannot be read. */
bool dcl_lookup_top(OneCx *cx, const DclFile *file, StrView name, bool types, DclVec *out);
/* Top-level operator functions of that name across this module, its imports and the standard library. */
bool dcl_lookup_top_operators(OneCx *cx, const DclFile *file, StrView name, DclVec *out);
/* The operator declarations with that name that `file` sees, those of the library included; `groups`: precedence groups. */
bool dcl_operators(OneCx *cx, const DclFile *file, StrView name, bool groups, DclVec *out);
/* Fills file->overlays. Every module that the file imports has to be known by then. */
void dcl_find_overlays(OneCx *cx, DclFile *file);
bool dcl_visible(const Dcl *d, const DclFile *from);
bool dl_can_see(OneCx *cx, const Dcl *d, const Dcl *from);
/* The type, protocol or alias that `type` names, without looking at generic arguments. */
const Dcl *dcl_nominal_named(OneCx *cx, const AstType *type, const Dcl *scope, const DclFile *file);
/* The declaration that `type` names in the clause of `scope`, aliases followed. */
const Dcl *dcl_inherited(OneCx *cx, const AstType *type, const Dcl *scope);
/* The protocol that `type` names in the clause of `scope`, or NULL. */
const Dcl *dcl_protocol_of(OneCx *cx, const AstType *type, const Dcl *scope);
/* The declaration that the name written there means, an alias itself. `heritage`: `type` stands in the inheritance clause of
 * `scope`. NULL: a generic parameter, or not known. */
const Dcl *dcl_type_written(OneCx *cx, const AstType *type, const Dcl *scope, const DclFile *file, bool heritage);
/* What became of a written name, a TYPE_NAMED without arguments looked at, for a program that is wrong. NOWHERE: every place
 * where it could be declared is known, and it is in none. NO_MEMBER: *about has no type of that name. NOT_IN_MODULE: *about, a
 * module, has none. HIDDEN: *about cannot be
 * seen there. AMBIGUOUS: this module declares several. FOUND: *about, NULL for a generic parameter. */
typedef enum DclNameFault {
    DCL_NAME_FOUND = 0, DCL_NAME_UNSURE, DCL_NAME_NOWHERE, DCL_NAME_NO_MEMBER, DCL_NAME_NOT_IN_MODULE, DCL_NAME_HIDDEN, DCL_NAME_AMBIGUOUS
} DclNameFault;
DclNameFault dcl_name_fault(OneCx *cx, const AstType *type, const Dcl *scope, const DclFile *file, bool heritage, const Dcl **about);
/* A source declaration named Builtin hides the compiler module. The latter needs an import in this very file. */
typedef enum DclBuiltin { DCL_NOT_BUILTIN, DCL_BUILTIN_MISSING, DCL_BUILTIN_IMPORTED, DCL_BUILTIN_LIBRARY } DclBuiltin;
DclBuiltin dcl_builtin_base(OneCx *cx, const AstType *base, const Dcl *scope, const DclFile *file, bool heritage);
/* Nothing of that name is declared where code in `scope` sees it, local names aside; and all these places are known. */
bool dcl_nowhere(OneCx *cx, StrView name, const Dcl *scope, const DclFile *file);
/* The extended type is given with arguments: `Box<Int>`, `[Int]`, or an alias of such a type. */
bool dcl_has_args(OneCx *cx, const AstType *type, const Dcl *ext);
/* All protocols that `start` leads to, itself included, each once. False: some are not known. */
bool dcl_protocol_closure(OneCx *cx, const DclVec *start, DclVec *out);
/* The protocols that a type and its extensions state; those that are not known are left out. */
const DclVec *dcl_stated_protocols(OneCx *cx, const Dcl *type);
/* Adds `subject: constraint` to t->build. False: not known (yet). */
bool dcl_constrain(DclTypeCx *t, const Ty *subject, const AstType *constraint);
const Dcl *dcl_assoc_named(OneCx *cx, const Dcl *proto, StrView name, bool *known);
/* dcl_source.c: the system version that `@available` of `d` itself asks for, not what is around it; 0: none. */
bool dcl_says_unavailable(const OneCx *cx, const Dcl *d);        /* itself, not what is around it */
uint32_t dcl_version_in(const OneCx *cx, StrView args);          /* of `macOS 13, *` for our system */
uint32_t dcl_written_system(const OneCx *cx, const Dcl *d);
/* That is newer than the oldest one that the module runs on. */
bool dcl_needs_newer(const OneCx *cx, const Dcl *d);
const char *dcl_system_name(const OneCx *cx);                    /* in a message: "macOS" */
/* `proto` or one of its ancestors? */
bool dcl_refines(OneCx *cx, const Dcl *proto, const Dcl *base, bool *known);
/* Adds every protocol that the image says `type` conforms to, also what importing gives to a type of a header and no clause
 * states (_CFObject). Nothing for a type that is not from the image of the SDK. */
bool dcl_image_protocols(OneCx *cx, const Dcl *type, DclVec *out);
/* A category declared by the framework headers for the current language mode. */
bool dcl_header_category_method(OneCx *cx, const char *module, const char *class, const char *selector, bool is_static);
/* dcl_image_conformance for what libraries written as source state (the prelude): *where is the type or extension, NULL
 * if none does. dcl_image.c asks this for modules without an image. */
bool dcl_library_conformance(OneCx *cx, const Dcl *type, const Dcl *proto, const Dcl **where, bool *implied);
bool dcl_library_protocols(OneCx *cx, const Dcl *type, DclVec *out);
const Ty *dcl_named_attr_type(OneCx *cx, const AstAttr *attr, const Dcl *scope);
const Ty *dcl_global_actor(OneCx *cx, AstAttrList attrs, const Dcl *scope, bool *known);  /* NULL: none written */

/* dcl_facts.c */
struct DclSigBuild {
    const Dcl *owner;
    ONE_VEC(uint32_t) depths;
    ONE_VEC(GenParam) params;
    ONE_VEC(GenReq) reqs;
    ONE_VEC(DclGenericName) own;         /* those of the innermost depth, if the owner has any */
    uint32_t own_first;                  /* index in params */
    bool has_own;
};
bool dcl_own_generics(const Dcl *d, AstGenericClause *clause, AstWhereClause *where);
/* (depth, index) of the parameter `name` that `d` itself declares. */
bool dcl_generic_index(OneCx *cx, const Dcl *d, StrView name, uint32_t *depth, uint32_t *index, bool *is_pack);
uint32_t dcl_sig_param(const GenSig *sig, uint32_t depth, uint32_t index);  /* flat number, UINT32_MAX: none */
uint32_t dcl_count_some(OneCx *cx, const AstType *type);                   /* `some` anywhere in it */
/* `t` with the parameters of `sig` replaced; NULL if it needs a conformance to be told. */
const Ty *dcl_put_args(OneCx *cx, const Ty *t, const GenSig *sig, const Ty *const *args);
/* The same, and `T.Element` is what the conformance of the argument states, without asking whether its conditions hold:
 * for a signature that is being worked out and will ask for them. NULL: not known. */
const Ty *dcl_put_stated(OneCx *cx, const Ty *t, const GenSig *sig, const Ty *const *args);
/* An alias with the signature `sig` is named with `args` while t->build is worked out: the signature takes over what the
 * alias asks for, which the type behind it does not show. False: not known. */
bool dcl_infer_alias(DclTypeCx *t, const GenSig *sig, const Ty *const *args, uint32_t count);

/* dcl_params.c */
/* dcl_lists.c: what was kept about the conformances of `type` is worked out again. */
void dcl_lists_outdated(OneCx *cx, const Dcl *type);
bool dcl_param_list(const Dcl *d, const AstParam **params, uint32_t *count);  /* as written */
StrView dcl_label(const Dcl *d, const AstParam *p);                          /* "" for `_` */
const AstType *dcl_result_ast(const Dcl *d);

/* dcl_storage.c */
bool dcl_acc_of_word(StrView word, DclAcc *out);
const char *dcl_usual_value(DclAcc acc);        /* the name of the value that it gets, if none is written; NULL: gets none */
bool dcl_storage_ast(const Dcl *d, const AstAccessor **accs, uint32_t *count, const AstExpr **init, bool *block);

/* No wrapper or macro among its attributes. */
bool dcl_storage_plain(OneCx *cx, const Dcl *var);
bool dcl_is_reference(const Dcl *type);                                    /* class, actor, class-bound protocol */

/* dcl_source.c: members that nobody wrote. */
/* Same kind, name, labels, static or not, prefix or postfix. */
bool dcl_same_shape(OneCx *cx, const Dcl *a, const Dcl *b);
/* The member of a superclass that `d` overrides. *known false: it cannot be told. */
const Dcl *dcl_override_base(OneCx *cx, const Dcl *d, bool *known);
const Dcl *dcl_class_around(const Dcl *d);                 /* it stands in the class or in an extension of it; or NULL */

/* An implicit init of a class that leaves out this designated init of its superclass: _unimplementedInitializer. */
bool dcl_init_traps(const Dcl *d);
/* Subclasses neither inherit this init nor answer for it: nobody can call it, or it traps already. */
bool dcl_init_ends_here(OneCx *cx, const Dcl *d);

/* A member that a conformance derived, in the tree of its type before dcl_add_members: DCL_F_IMPLICIT, and nobody wrote
 * it, so that the type still gets its default and memberwise init. Is to stand in dcl.h. */
void dcl_mark_derived(OneCx *cx, const AstDecl *member);

bool dcl_expand_distributed(OneCx *cx, AstDecl *decl);

bool dcl_derive_invocations(OneCx *cx);

/* Does the requirement have a witness when its last generic parameter has these additional bounds? */
const Dcl *dcl_bounded_witness(OneCx *cx, const DclConf *conf, const Dcl *req, const Ty *bounds);
/* The version from which the library has the symbol; 0: not known, or not back-deployed. Is to stand in dcl.h. */
uint32_t dcl_back_deployed(OneCx *cx, const Dcl *func);

/* dcl_conformance.c: lookup without triggering isolation inference (avoids DclAsk/DlCell cycles). */
bool dcl_find_conformance_raw(OneCx *cx, const Dcl *type, const Dcl *proto, const DclConf **out);

/* dcl_isolation.c. Images say it with DCL_F_ISOLATED_DEINIT of their own deinit. */
bool dcl_deinit_is_isolated(OneCx *cx, const Dcl *cls);
DclIso dcl_override_base_iso(OneCx *cx, const Dcl *d, const Dcl *base);

/* dcl_objc.c: sets OVERRIDE of a required init, OBJC and DYNAMIC of a member, once. */
void dcl_infer_objc(OneCx *cx, const Dcl *d);
void dcl_add_unwritten(OneCx *cx, const Dcl *type);
bool dcl_starts_out_set(const Dcl *var, bool *by_nil);   /* has an initial value, written or the nil of `T?` */
bool dcl_is_lazy_storage(const Dcl *field);              /* the Optional that expansion made for a lazy property */
StrView dcl_member_label(const Dcl *field);              /* of its parameter in the memberwise init: the name of the property */
void dcl_link_init_accessors(OneCx *cx, const Dcl *type);   /* notes which stored properties are set through one */

/* Synthesized Failure witnesses for AsyncSequence / AsyncIteratorProtocol use
 * protocol-prefixed names and do not shadow enclosing types named Failure. */
static inline const char *dcl_prefixed_assoc_name(OneCx *cx, const Dcl *assoc) {
    if (!assoc || assoc->kind != DCL_ASSOC || !assoc->parent || assoc->parent->kind != DCL_PROTOCOL ||
        !sv_eq_cstr(assoc->name, "Failure")) return NULL;
    if (sv_eq_cstr(assoc->parent->name, "AsyncSequence") && dcl_is_known(cx, assoc->parent, DCL_K_ASYNC_SEQUENCE))
        return "__AsyncSequence_Failure";
    if (sv_eq_cstr(assoc->parent->name, "AsyncIteratorProtocol") && dcl_is_known(cx, assoc->parent, DCL_K_ASYNC_ITERATOR))
        return "__AsyncIteratorProtocol_Failure";
    return NULL;
}

#endif /* RAPIDC_ONE_DCL_IN_H */
