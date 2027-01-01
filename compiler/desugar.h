#ifndef RAPIDC_DESUGAR_H
#define RAPIDC_DESUGAR_H

/* Desugaring: AST to AST, before code generation. Each pass rewrites one language feature into simpler Swift that
 * means the same, so that later stages see ordinary declarations, calls and closures only.
 *
 * Rules for every pass
 * - The result is a tree that could have been written as source (see ds_print_file), except for names with a `$`.
 * - A pass never guesses. If it cannot rewrite a use exactly, or needs a fact that DsFacts does not have, it calls
 *   ds_refuse and leaves that use as it is; the file then goes to the stock compiler.
 * - Evaluation order, the number of evaluations, lifetimes, access levels, isolation and source locations are kept.
 * - No fixed limits: tables grow. No names of particular libraries: what a builder, a wrapper or a macro does comes
 *   from its declaration, through DsFacts.
 * - Passes are idempotent, and safe on trees that contain nothing to rewrite. */

#include "arena.h"
#include "ast.h"
#include "avail_words.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* ---- Facts about declarations, from this file, other files and imported modules ---- */

enum {
    DS_RB_BLOCK = 1u << 0,          /* buildBlock */
    DS_RB_PARTIAL = 1u << 1,        /* buildPartialBlock(first:) and (accumulated:next:) */
    DS_RB_EXPRESSION = 1u << 2,
    DS_RB_OPTIONAL = 1u << 3,       /* buildOptional, or the older buildIf: see optional_name */
    DS_RB_EITHER = 1u << 4,         /* buildEither(first:) and (second:) */
    DS_RB_ARRAY = 1u << 5,
    DS_RB_FINAL = 1u << 6,
    DS_RB_LIMITED = 1u << 7,        /* buildLimitedAvailability */
};

typedef struct DsBuilder {
    AstType *type;                  /* how generated code spells the builder */
    AstExpr *(*spell)(void *data, SrcLoc loc); /* if not NULL, makes the expression for it, a new one each time */
    void *spell_data;
    uint32_t has;                   /* DS_RB_* */
    const char *optional_name;      /* "buildOptional" or "buildIf" */
    uint32_t block_arity_max;       /* most arguments a buildBlock takes; UINT32_MAX if variadic or a pack */
    bool block_arity_zero;          /* buildBlock() exists */
    const AstDecl *decl;            /* NULL if it is known by its facts only */
} DsBuilder;

typedef struct DsWrapperActor {
    const AstAttr *attr;
    bool older;                     /* the isolation is @preconcurrency */
} DsWrapperActor;

typedef struct DsWrapper {
    AstType *type;                  /* without generic arguments that the use leaves out */
    bool is_class;                  /* reference type: setters of wrappedValue do not mutate the storage */
    bool has_setter;                /* wrappedValue can be set */
    bool getter_mutating, setter_nonmutating;
    bool has_projected, projected_has_setter, projected_getter_mutating, projected_setter_nonmutating;
    bool has_init_wrapped;          /* some init has `wrappedValue:` as its first parameter */
    bool has_init_wrapped_only;     /* some init can be called with `wrappedValue:` alone */
    bool takes_wrapped;             /* one in an extension, which only a value that is written down goes to */
    bool init_wrapped_autoclosure;
    bool init_wrapped_escapes;      /* that autoclosure is @escaping */
    bool init_wrapped_mixed;        /* it depends on the type of the value whether that is an autoclosure, or an escaping one */
    bool has_init_empty;            /* init() */
    bool has_init_projected;        /* init(projectedValue:) */
    bool init_projected_mixed;      /* it depends on the type of the value whether it has one */
    bool has_enclosing_self;        /* static subscript(_enclosingInstance:wrapped:storage:) */
    bool has_enclosing_self_projected;
    uint32_t generic_param_count;
    AstType *wrapped_type;          /* declared type of wrappedValue, may name the generic parameters */
    AstType *projected_type;
    const AstDecl *decl;            /* NULL if it is known by its facts only */
    /* Read only if `decl` is NULL. */
    const StrView *param_names;     /* of the generic parameters, generic_param_count of them */
    DsWrapperActor type_actor;      /* the global actor of the whole type, or ... */
    DsWrapperActor wrapped_actor, projected_actor; /* ... of `wrappedValue` and of `projectedValue` */
} DsWrapper;

/* A use of a macro: `#Module::name` or `@name`. */
typedef struct DsMacroUse {
    StrView module, name;           /* without `#` and `@`; `module` may be empty */
    const AstExpr *pound;           /* the use of a freestanding macro, or NULL */
    const AstAttr *attr;            /* that of an attached one, or NULL */
} DsMacroUse;
typedef struct DsMacroImpls {
    const char *const *types;       /* "Module.TypeName" of `#externalMacro`, each once */
    uint32_t count;
    const char *why;                /* why it is not known */
} DsMacroImpls;
typedef enum DsMacroAnswer {
    DS_MACRO_NONE = 0,              /* the name refers to no macro */
    DS_MACRO_UNKNOWN,               /* it does, or may, but by what it is implemented is not known */
    DS_MACRO_KNOWN,
} DsMacroAnswer;

/* Every callback may be NULL, and may return NULL for "not known here". A name that could be a wrapper, builder or
 * macro and is not known must be refused by the pass, not ignored. */
typedef struct DsFacts {
    void *ctx;
    /* `attr` as written on a declaration or parameter, for example `Logged` or `Outer.Logged<Int>`. */
    const DsBuilder *(*builder)(void *ctx, const AstAttr *attr);
    const DsWrapper *(*wrapper)(void *ctx, const AstAttr *attr);
    /* True if the attribute is known to be a builder, also one for which `builder` has no answer. May be NULL. */
    bool (*is_builder)(void *ctx, const AstAttr *attr);
    /* True if the attribute is known to be neither a builder, a wrapper nor a macro (built in, or a global actor). */
    bool (*plain_attr)(void *ctx, const AstAttr *attr);
    /* True if the attribute is known to be a global actor. NULL: nothing is known to be one. */
    bool (*global_actor)(void *ctx, const AstAttr *attr);
    /* The builder that applies without being written at the use: to a closure argument because of the parameter it is
     * passed to, and to a member because of the protocol requirement it satisfies. *known is false if the answer
     * needs types that are missing. */
    const DsBuilder *(*closure_builder)(void *ctx, const AstExpr *closure, bool *known);
    const DsBuilder *(*member_builder)(void *ctx, const AstDecl *type_or_ext, const AstDecl *member, bool *known);
    /* The type of an expression or of a binding without annotation, as an AST type, or NULL. */
    AstType *(*expr_type)(void *ctx, const AstExpr *e);
    /* What evaluating `e` may do, closures in it not called: 0, or DS_EFFECT_* together. -1 if it is not known. */
    int (*effects)(void *ctx, const AstExpr *e);
    /* The type of the storage `_x` of a wrapped property whose declaration does not say it: `W<Int>` for
     * `@W(\.size) var x`. */
    AstType *(*storage_type)(void *ctx, const AstDecl *var);
    /* What `t`, in the inheritance clause of `type`, names: DECL_CLASS, DECL_PROTOCOL, or DECL_ERROR if not known. */
    AstDeclKind (*type_kind)(void *ctx, const AstDecl *type, const AstType *t);
    /* Optional: does `t`, in the inheritance clause of `type`, name nothing that these files declare? */
    bool (*names_outside)(void *ctx, const AstDecl *type, const AstType *t);
    /* Is the type Encodable or Decodable, also through another protocol? */
    bool (*is_codable)(void *ctx, const AstDecl *type, bool *known);
    /* Which macro a use refers to, after lookup through imports. Several implementations may need types to choose.
     * Without this callback no imported macro can be expanded. */
    DsMacroAnswer (*macro_impl)(void *ctx, const DsMacroUse *use, DsMacroImpls *out);
    /* Later stages find the type of a made property without annotation: from its first value, or from its getter. */
    bool infers_types;
    /* `var x: Set = [1]`, where the value says a part of the type: makes it `var x = [1] as Set`, so that the property which
     * is made of it needs no type. Leaves any other binding as it is. `owner`: the type or extension around it, or NULL. */
    void (*type_into_value)(void *ctx, const AstDecl *owner, AstPatternBinding *b);
    /* Optional: whether the type of `b`, a property of `owner`, leaves arguments to its value: `Set`, `State<_>!`. */
    bool (*leaves_out)(void *ctx, const AstDecl *owner, const AstPatternBinding *b);
    /* Optional: true when a wrapper initialized with `= nil` takes `Swift._OptionalNilComparisonType` for `wrappedValue:`. */
    bool (*nil_cmp_wrapped)(void *ctx, const AstAttr *attr, const AstCallArg *args, uint32_t arg_count);
} DsFacts;
enum { DS_EFFECT_THROWS = 1, DS_EFFECT_ASYNC = 2 };

/* What `pound` names. */
DsMacroUse ds_macro_use(const AstExpr *pound);
/* Whether this pass, or the stage before it, expands the macro that a type of a plugin library ("Module.Type") implements. */
bool ds_expands_itself(const char *type);

/* ---- Context ---- */

typedef struct DsRefusal {
    SrcLoc loc;
    const char *pass;
    const char *why;
} DsRefusal;

typedef struct DsCtx {
    Arena *arena;
    const DsFacts *facts;           /* never NULL */
    DsRefusal *refusals;
    uint32_t refusal_count, refusal_cap;
    uint32_t next_id;               /* for ds_fresh */
    uint32_t rewrites;              /* how many uses were rewritten */
    int swift_major;                /* language mode: 5 or 6 */
    AvailTarget target;             /* what is built for; platform 0: not known, what depends on it is refused */
    StrView source;                 /* the text the file was parsed from, for macros that report it; may be empty */
    bool no_image_handle;           /* later stages have no `__dso_handle`: what would need it is refused */
} DsCtx;

void ds_init(DsCtx *c, Arena *arena, const DsFacts *facts);
/* `why` in plain words, copied. Always returns false. */
bool ds_refuse(DsCtx *c, const char *pass, SrcLoc loc, const char *why);
/* A new name that no source can contain or clash with: "$__<stem><n>". ds_print_file spells `$` names as valid Swift. */
StrView ds_fresh(DsCtx *c, const char *stem);

/* Facts that come from the declarations in `files` alone (all files of the module, or just one). */
const DsFacts *ds_facts_from_files(Arena *arena, SourceFile *const *files, uint32_t file_count);

/* ---- Node builders. All nodes get `loc`; strings are not copied. ---- */

AstIdent ds_id(StrView name, SrcLoc loc);
AstExpr *ds_expr(DsCtx *c, AstExprKind kind, SrcLoc loc);
AstExpr *ds_ident(DsCtx *c, StrView name, SrcLoc loc);
AstExpr *ds_self(DsCtx *c, SrcLoc loc);
AstExpr *ds_member(DsCtx *c, AstExpr *base, const char *member, SrcLoc loc);
AstExpr *ds_member_sv(DsCtx *c, AstExpr *base, StrView member, SrcLoc loc);
AstExpr *ds_type_expr(DsCtx *c, AstType *type, SrcLoc loc);
AstExpr *ds_int(DsCtx *c, uint64_t value, SrcLoc loc);
AstExpr *ds_nil(DsCtx *c, SrcLoc loc);
/* `labels` may be NULL, and so may each label. */
AstExpr *ds_call(DsCtx *c, AstExpr *callee, const char *const *labels, AstExpr *const *args, uint32_t count, SrcLoc loc);
AstExpr *ds_call1(DsCtx *c, AstExpr *callee, const char *label, AstExpr *arg, SrcLoc loc);
AstExpr *ds_assign(DsCtx *c, AstExpr *lhs, AstExpr *rhs, SrcLoc loc);
AstExpr *ds_closure(DsCtx *c, AstStmt **body, uint32_t count, SrcLoc loc);
AstType *ds_type_from_expr(DsCtx *c, const AstExpr *e); /* a type name, including collection syntax, or NULL */
AstType *ds_named_type(DsCtx *c, StrView name, AstType **args, uint32_t arg_count, SrcLoc loc);
AstType *ds_unary_type(DsCtx *c, AstTypeKind kind, AstType *inner, SrcLoc loc);
AstPattern *ds_name_pattern(DsCtx *c, StrView name, SrcLoc loc);
AstDecl *ds_var(DsCtx *c, bool is_var, StrView name, AstType *type, AstExpr *init, SrcLoc loc);
AstStmt *ds_stmt(DsCtx *c, AstStmtKind kind, SrcLoc loc);
AstStmt *ds_expr_stmt(DsCtx *c, AstExpr *e);
AstStmt *ds_decl_stmt(DsCtx *c, AstDecl *d);
AstStmt *ds_return(DsCtx *c, AstExpr *e, SrcLoc loc);
/* @storageRestrictions(initializes: storage) init(param) { body } */
AstAccessor ds_init_accessor(DsCtx *c, StrView storage, StrView param, AstStmt **body, uint32_t count, SrcLoc loc);

/* A growing list of pointers in the arena: DsVec v = {0}; ds_push(c, &v, p); then (AstStmt **)v.items, v.count. */
typedef struct DsVec {
    void **items;
    uint32_t count, cap;
} DsVec;
void ds_push(DsCtx *c, DsVec *v, void *item);

/* The tree has only the text of an attribute. These parse it; the nodes are new and have the places of the source.
 * The type that the name of an attribute refers to, `Outer.Logged<Int>`, or NULL if it is no such name. */
AstType *ds_attr_type(DsCtx *c, const AstAttr *attr);
/* The arguments as those of a call. True with none if the attribute has no parens (see `has_args`). False if the text
 * is no argument list, or needs the precedence of an operator that is declared elsewhere. */
bool ds_parse_attr_args(DsCtx *c, const AstAttr *attr, AstCallArg **out, uint32_t *count);
/* What a string literal without interpolation stands for, from its source text. False if it is malformed. */
bool ds_string_value(DsCtx *c, StrView literal_text, StrView *value);

/* ---- Copies and walks ---- */

/* Deep copies: no node is shared with the original. */
AstExpr *ds_clone_expr(DsCtx *c, const AstExpr *e);
AstStmt *ds_clone_stmt(DsCtx *c, const AstStmt *s);
AstDecl *ds_clone_decl(DsCtx *c, const AstDecl *d);
AstType *ds_clone_type(DsCtx *c, const AstType *t);
AstPattern *ds_clone_pattern(DsCtx *c, const AstPattern *p);

/* A walk over every child, in source order. `*slot` may be replaced by the callback. Return DS_SKIP to leave the
 * children alone, DS_STOP to end the walk. `leave` (may be NULL) runs after the children, on what is then in the slot.
 * `scope` is the innermost enclosing node that is a function, accessor, closure or type (`accessor` set for accessors). */
typedef enum DsWalk { DS_GO = 0, DS_SKIP, DS_STOP } DsWalk;
typedef struct DsScope {
    const struct DsScope *parent;
    AstDecl *decl;
    AstAccessor *accessor;
    AstExpr *closure;
} DsScope;
typedef struct DsVisitor {
    void *ctx;
    DsWalk (*decl)(void *ctx, AstDecl **slot, const DsScope *scope);
    DsWalk (*stmt)(void *ctx, AstStmt **slot, const DsScope *scope);
    DsWalk (*expr)(void *ctx, AstExpr **slot, const DsScope *scope);
    DsWalk (*type)(void *ctx, AstType **slot, const DsScope *scope);
    DsWalk (*pattern)(void *ctx, AstPattern **slot, const DsScope *scope);
    void (*leave_decl)(void *ctx, AstDecl **slot, const DsScope *scope);
    void (*leave_stmt)(void *ctx, AstStmt **slot, const DsScope *scope);
    void (*leave_expr)(void *ctx, AstExpr **slot, const DsScope *scope);
} DsVisitor;
/* False if the walk was stopped. */
bool ds_walk_file(const DsVisitor *v, SourceFile *sf);
bool ds_walk_decl(const DsVisitor *v, AstDecl **slot, const DsScope *scope);
bool ds_walk_stmt(const DsVisitor *v, AstStmt **slot, const DsScope *scope);
bool ds_walk_expr(const DsVisitor *v, AstExpr **slot, const DsScope *scope);

/* ---- Source printer: the whole AST, for tests and dumps ---- */

typedef struct DsPrintOptions {
    bool keep_dollar;               /* print `$x` as it is; otherwise as a name that source may declare */
} DsPrintOptions;
/* Valid Swift that means the same as the tree, NUL-terminated in the arena. NULL if some node cannot be printed
 * exactly; *why then says which. Nothing is ever left out silently. */
char *ds_print_file(Arena *arena, const SourceFile *sf, const DsPrintOptions *o, const char **why);
char *ds_print_decl(Arena *arena, const AstDecl *d, const DsPrintOptions *o, const char **why);
char *ds_print_expr(Arena *arena, const AstExpr *e, const DsPrintOptions *o, const char **why);
char *ds_print_type(Arena *arena, const AstType *t, const DsPrintOptions *o, const char **why);

/* ---- Passes, one per file. Each returns false if it refused something. ----
 *
 * The order that keeps the meaning: macros, which see the code as it was written; builders, which decide what `if` and
 * `for` in a body mean; wrappers, whose observers belong to the property that is left; observers and lazy; strings. */

bool ds_result_builders(DsCtx *c, SourceFile *sf);    /* desugar_builder.c */
bool ds_property_wrappers(DsCtx *c, SourceFile *sf);  /* desugar_wrapper.c */
bool ds_macros(DsCtx *c, SourceFile *sf);             /* desugar_macro.c */
/* The macro `e` is all of a default argument: puts what it stands for into its `expansion`. False: it is not expanded. */
bool ds_default_macro(DsCtx *c, AstExpr *e);
bool ds_observers_and_lazy(DsCtx *c, SourceFile *sf); /* desugar_accessor.c */
/* Only `lazy`, with its observers. Other observed properties stay as they are. For a caller that has derived the members
 * of the types already: nothing is refused because of coding keys. */
bool ds_lazy(DsCtx *c, SourceFile *sf);
bool ds_interpolation(DsCtx *c, SourceFile *sf);      /* desugar_interp.c */

/* One transformation of a body, for a caller that has found out by itself which builder applies. The statements passed in
 * are not changed, so that it can be repeated for each overload that is tried; the results share expressions with them. */
bool ds_apply_builder(DsCtx *c, const DsBuilder *b, AstStmt ***body, uint32_t *count, SrcLoc loc);

/* ---- Names that a body uses but does not declare (desugar_accessor.c) ---- */

typedef enum DsUseKind { DS_USE_NAME, DS_USE_SELF_MEMBER, DS_USE_SELF, DS_USE_SUPER } DsUseKind;
enum {                              /* what is between the body and the use */
    DS_IN_CLOSURE = 1, DS_IN_FUNC = 2, DS_IN_DEFER = 4, DS_IN_TYPE = 8, DS_IN_MACRO = 16,
    DS_CALLED = 32,                 /* the name is what a call calls */
    DS_UNSURE = 64,                 /* a declaration in a `#if`, or one that the tree lacks, may hide the name */
    DS_OTHER_SELF = 128,            /* `self` may be another object there: `[self = x]`, `guard let self = x` */
};
typedef struct DsUse {
    DsUseKind kind;
    StrView name;                   /* of a DS_USE_SELF_MEMBER: `x` in `self.x` */
    SrcLoc loc;
    uint32_t where;
    AstExpr **slot;                 /* may be replaced; NULL for the next two */
    AstCondition *shorthand;        /* `if let x` */
    AstCaptureItem *capture;        /* `[x]` */
} DsUse;
typedef void (*DsUseFn)(void *ctx, const DsUse *use);
/* In source order. `known` are names declared around the body that are to count as declared in it. */
void ds_free_names(DsCtx *c, AstStmt **body, uint32_t count, const StrView *known, uint32_t known_count, DsUseFn use,
                   void *ctx);
void ds_free_names_expr(DsCtx *c, AstExpr **slot, DsUseFn use, void *ctx);
/* False if the parser has dropped a part of the pattern: `(let a, 1) as T` is kept as `is T`. */
bool ds_pattern_is_whole(const AstPattern *p);
/* The names of all `async let` in the file, as StrView, and whether code uses one of them, by this list alone. Such a
 * variable cannot be captured by a closure or a local function. */
void ds_async_let_names(DsCtx *c, SourceFile *sf, DsVec *names);
bool ds_uses_name_of(DsCtx *c, const DsVec *names, AstStmt **body, uint32_t count);
/* The storage that ds_observers_and_lazy gives the property `x` is named by one of these and `x`. Whatever shows stored
 * properties (reflection, memberwise initializers, derived conformances) must treat it as `x`, like the reference
 * compiler, except that reflection shows the storage of a lazy property under its own name. */
#define DS_OBSERVED_STORAGE "$__observed_storage_$_"
#define DS_LAZY_STORAGE "$__lazy_storage_$_"

/* ---- More of desugar_interp.c ---- */

/* As ds_interpolation. With `refuse_unknown`, a string whose type is not known is refused instead of left alone. */
bool ds_interpolation_checked(DsCtx *c, SourceFile *sf, bool refuse_unknown);
/* For the type checker: the EXPR_STRING_INTERP `e` as a value of `type`, the type of the literal itself (`String` for
 * `let s: String? = ".."`). The result is an EXPR_DO; the last statement of its block gives the value. `try`, `await` and
 * `$0` around or in the string mean the same in the block as in the string. `e` is not changed and shares no node with
 * the result, so that this can be repeated for each type that is tried. NULL if it is refused. */
AstExpr *ds_interpolate(DsCtx *c, const AstExpr *e, const AstType *type);
/* The same with the callees given: `start` makes the value that collects the pieces, `result` the string. The parts of `e`
 * are not copied: they stand in the result too, so it is checked instead of them. */
AstExpr *ds_interpolate_with(DsCtx *c, const AstExpr *e, AstExpr *start, AstExpr *result);

#endif /* RAPIDC_DESUGAR_H */
