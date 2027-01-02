/*
 * lw.h: from typed tree to IR. The core (lw_core.c) offers scopes, cleanups, places and calls; each node kind has one
 * handler in a file of its own topic. Handlers talk to each other only through the functions declared here.
 */
#ifndef RAPIDC_ONE_LW_H
#define RAPIDC_ONE_LW_H

#include "rq.h"
#include "sym.h"
#include "tt.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct LwFn LwFn;

/* ---- Cleanups ----
 * What must happen when a scope is left: destroy, end a borrow, free the stack, run a defer. They run last in, first
 * out on every way out: falling out, return, break, throw, coroutine unwind. A value that is consumed first has its
 * cleanup turned off with lw_forward. */

typedef struct LwCleanup { uint32_t index; } LwCleanup;      /* index 0: none */
typedef void (*LwCleanupFn)(LwFn *f, void *data, bool on_error);
LwCleanup lw_push_cleanup(LwFn *f, LwCleanupFn run, void *data);
LwCleanup lw_push_destroy(LwFn *f, IrValue *owned);
LwCleanup lw_push_destroy_addr(LwFn *f, IrValue *addr);
LwCleanup lw_push_dealloc(LwFn *f, IrValue *stack);
LwCleanup lw_push_end_borrow(LwFn *f, IrValue *borrow);
LwCleanup lw_push_end_access(LwFn *f, IrValue *access);
void lw_cleanup_off(LwFn *f, LwCleanup c);
void lw_cleanup_on(LwFn *f, LwCleanup c);

typedef uint32_t LwScope;                                    /* depth of the cleanup stack */
LwScope lw_scope(LwFn *f);
void lw_end_scope(LwFn *f, LwScope s);                       /* emits, then forgets */
void lw_end_temporaries(LwFn *f, LwScope s);                 /* the same where no variable is: the objects first, then the memory */
void lw_keep_memory(LwFn *f, LwScope s);                     /* what is there since then in memory outlives the read around it */
void lw_end_read(LwFn *f, LwScope s, const Ty *formal);      /* lw_end_call, but what lw_keep_memory names stays */
bool lw_frees_stack(LwCleanupFn run);
/* The scope of a call or getter with a result of type `formal`. What a value that cannot escape was made from stays until the scope
 * around ends: that of the statement, and for `let s = a().span` that of the block. */
void lw_end_call(LwFn *f, LwScope s, const Ty *formal);
typedef struct LwLent {
    uint32_t all;                                            /* so many calls have left something for their result */
    uint32_t places;                                         /* so many of them memory that the result can point into */
    uint32_t ended;                                          /* so many of the things that were left have ended */
} LwLent;
LwLent lw_lent(LwFn *f);
/* A value of type `formal`, made since the count was `before`, goes further than the scope it was made in. Refuses if something was
 * left there for it. The language allows such a return, or an assignment to an older variable, only if the value borrows from what
 * lives longer. Of that a temporary value is a copy, so only the memory of a temporary is lost. */
bool lw_leaves_lender(LwFn *f, LwLent before, const Ty *formal);
/* The scope of the temporaries that a value of type `formal` was made with, begun when the count was `before`. What the value
 * borrows from goes to the scope around. */
void lw_end_making(LwFn *f, LwScope s, LwLent before, const Ty *formal);
bool lw_ends_access(LwCleanupFn run);
bool lw_ends_value(LwCleanupFn run);                         /* a cleanup of a value that is not in memory */
bool lw_ends_memory(LwCleanupFn run, const void *data);      /* destroys or frees memory that belongs to no value */
void lw_leave_to(LwFn *f, LwScope s, bool on_error);         /* emits only: before a jump out */
void lw_leave_range(LwFn *f, LwScope from, LwScope to, bool on_error); /* emits [from, to) only: without forgetting */

/* ---- Values ---- */

typedef struct LwVal {
    IrValue *v;                  /* object, or address if v->is_addr; NULL: Void, or already put into the target */
    LwCleanup cleanup;           /* set: we own it and must consume it once; not set: borrowed or trivial */
} LwVal;

typedef enum LwUse {
    LW_ANY = 0,                  /* whatever is easiest; loadable types come as objects */
    LW_OWNED,                    /* must be owned (+1) or trivial */
    LW_BORROWED,                 /* valid until the enclosing scope ends */
    LW_INTO,                     /* initialize the memory `into`; the LwVal is then empty */
    LW_IGNORE                    /* evaluate for its effects */
} LwUse;

typedef struct LwWant {
    LwUse use;
    IrValue *into;               /* INTO: uninitialized memory of the lowered type */
    TlPattern pattern;           /* how function values inside must be abstracted */
    bool is_read;                /* IGNORE, `_ = x`: the memory of x is read all the same, so x has to be set */
} LwWant;
static inline LwWant lw_want(LwUse use) { LwWant w = {use, NULL, {NULL, NULL, false}, false}; return w; }
static inline LwWant lw_into(IrValue *addr) { LwWant w = {LW_INTO, addr, {NULL, NULL, false}, false}; return w; }
/* Says that `addr` is read although nobody wants the value: `want` tells. No code comes from it. */
static inline void lw_mark_read(IrB *b, LwWant want, IrValue *addr) {
    if (want.is_read && addr && addr->is_addr) irb_inst(b, IR_FIX_LIFETIME_OP, &addr, 1, NULL, NULL, 0);
}

IrValue *lw_forward(LwFn *f, LwVal v);                       /* give it away: cleanup off; copies if borrowed */
IrValue *lw_borrowed(LwFn *f, LwVal v);                      /* object or address to look at */
LwVal lw_own(LwFn *f, IrValue *owned);                       /* with a destroy cleanup if not trivial */
LwVal lw_plain(IrValue *v);                                  /* borrowed or trivial */
LwVal lw_copy(LwFn *f, LwVal v);
void lw_put(LwFn *f, LwVal v, IrValue *into);                /* initialize memory with it */
LwVal lw_finish(LwFn *f, LwVal v, LwWant want);              /* turn a result into what was wanted */
IrValue *lw_temp(LwFn *f, const Ty *lowered);                /* memory until the scope ends; not initialized */
TlPattern lw_pattern_here(LwFn *f, TlPattern pattern);       /* the pattern for a place in the body of `f` */
const Ty *lw_lowered(LwFn *f, const Ty *formal, TlPattern pattern);         /* tl_lower, under the signature of `f` */
/* The same reference or metatype under another type, with a cast; owned if `v` is. */
LwVal lw_recast(LwFn *f, LwVal v, IrOp op, const Ty *to);
/* The same value with the lowered type `to`: functions in it get a thunk where the conventions differ. */
LwVal lw_to_lowered(LwFn *f, LwVal v, const Ty *to);
/* Move an exclusive inout value to a temporary of type `to` and restore it on both normal and error exits. */
IrValue *lw_inout_temporary(LwFn *f, IrValue *original, const Ty *to);
/* The same where only dynamic Self or an upcast stands between. False: `v` does not fit and is unchanged. */
bool lw_as_self(LwFn *f, LwVal *v, const Ty *to);

/* A value and the slots of a signature, from slot *at on. A tuple takes a slot for each element, at any depth, `()` none;
 * where the declaration has a T one slot holds the whole tuple. */
uint32_t lw_slot_count(const Ty *lowered, const IrSlotTy *slots, uint32_t count, uint32_t at);
bool lw_spread(LwFn *f, LwVal v, const Ty *lowered, const IrSlotTy *slots, uint32_t count, uint32_t *at, LwVal *out);
bool lw_gather(LwFn *f, const LwVal *parts, const Ty *lowered, const IrSlotTy *slots, uint32_t count, uint32_t *at,
               LwVal *out);

/* ---- Places ----
 * A storage expression is first turned into a place: base and arguments are evaluated once. Then it is read, written
 * or opened for modification, which calls getter, setter or coroutine as the declaration demands. */

typedef struct LwPlace LwPlace;
LwPlace *lw_place(LwFn *f, const TtExpr *e);                 /* NULL after a refusal */
bool lw_place_read(LwFn *f, LwPlace *p, LwWant want, LwVal *out);
/* Consumes. In an init, a property of self with an init accessor gets assign_or_init; the pass decides. */
/* lw_exist.c. What is inside of the box `v` of type `exist`, with the type `opened`. `is_mutable`: v is its memory. */
uint32_t lw_new_opened(LwFn *f);                                  /* id for ty_opened, one that no tree uses */
bool lw_open_box(LwFn *f, LwVal v, const Ty *exist, const Ty *opened, bool is_mutable, LwVal *out);
bool lw_place_write(LwFn *f, LwPlace *p, LwVal value);
/* An address to read and write until the scope ends; writes back at its end if there is no memory. */
IrValue *lw_place_open(LwFn *f, LwPlace *p, IrAccess access);
IrValue *lw_place_open_at(LwFn *f, LwPlace *p, IrAccess access, SrcLoc at);    /* `at`: where an error about the access is said */
LwPlace *lw_place_of_addr(LwFn *f, IrValue *addr, const Ty *formal);

/* ---- Variables ---- */

typedef struct LwVar {
    const Dcl *decl;
    IrValue *value;              /* `let` held as an object */
    IrValue *addr;               /* memory; for a boxed one the projection */
    IrValue *box;                /* captured by an escaping closure */
    IrGlobal *global;
    TlPattern pattern;           /* how its memory holds functions: as its type says, but for an inout of a closure */
    bool uninit;                 /* the initialization pass decides about its cleanup */
} LwVar;
LwPlace *lw_place_of_var(LwFn *f, const LwVar *var, const Ty *formal);           /* of one that has memory */
LwVar *lw_var(LwFn *f, const Dcl *decl);                     /* NULL: not in scope, a bug of the tree */
LwVar *lw_declare(LwFn *f, const Dcl *decl, const Ty *formal, bool boxed);  /* memory and cleanup */
void lw_bind(LwFn *f, const Dcl *decl, LwVal value);         /* `let` with its value */
void lw_bind_hole(LwFn *f, uint32_t hole, LwVal value);
bool lw_hole(LwFn *f, uint32_t hole, LwVal *out);
void lw_bind_split(LwFn *f, uint32_t hole, LwVal *parts);    /* for a tuple that was taken apart: its elements, each owned */
bool lw_take_part(LwFn *f, const TtExpr *tuple, uint32_t index, LwVal *out);   /* false: `tuple` is no such placeholder */
bool lw_pattern(LwFn *f, const TtPat *pat, LwVal value);     /* a pattern that always matches */
IrValue *lw_self_metatype(LwFn *f);
IrValue *lw_self_source(LwFn *f);                            /* what it is taken from, or NULL */

/* ---- Jumps ---- */

typedef struct LwJump {          /* a block to jump to, and the scope to clean up to */
    IrBlock *block;
    LwScope scope;
    bool used;
} LwJump;
LwJump lw_jump_here(LwFn *f);                                /* a new block for the current scope */
void lw_go(LwFn *f, LwJump *to, IrValue *const *args, uint32_t count);
LwJump *lw_target(LwFn *f, const TtStmt *stmt, bool is_continue);
void lw_push_target(LwFn *f, const TtStmt *stmt, LwJump *on_break, LwJump *on_continue);
void lw_pop_target(LwFn *f);
/* Where errors go now: the nearest do, try?, try! or the function's own exit. */
LwJump *lw_error_target(LwFn *f);
void lw_push_error_target(LwFn *f, LwJump *to, const Ty *error_type);
/* The same, for an error that goes to memory made before; `into` NULL: it is passed on. */
void lw_push_error_memory(LwFn *f, LwJump *to, const Ty *error_type, IrValue *into);
/* The same, for errors that nobody looks at, as in `try?` and `catch _`: the block takes none. */
typedef struct LwUnseenError { IrValue *v; IrInst *end; IrBlock *from; } LwUnseenError;
typedef struct LwUnseen {
    bool of_do;                  /* a `do`, no `try?` */
    const Ty *type;              /* of the first error; `mixed`: another one has another type */
    bool mixed;
    ONE_VEC(LwUnseenError) errors;
} LwUnseen;
void lw_push_unseen_error(LwFn *f, LwJump *to, const Ty *error_type, LwUnseen *unseen);
/* When all of them are made: puts their ends where they belong. Gives the one that the catch clause has to end, or NULL. */
IrValue *lw_end_unseen(LwFn *f, LwUnseen *unseen);
void lw_pop_error_target(LwFn *f);
const Ty *lw_error_type(LwFn *f);                            /* what that target takes */
void lw_throw(LwFn *f, LwVal error, const Ty *error_type);       /* converts and goes, with an error thrown before */
void lw_throw_new(LwFn *f, LwVal error, const Ty *error_type);   /* one that begins here */
/* Where a nil in an optional chain goes. */
LwJump *lw_nil_target(LwFn *f);
void lw_push_nil_target(LwFn *f, LwJump *to);
void lw_pop_nil_target(LwFn *f);

/* ---- Calls ---- */

typedef struct LwCallee {
    IrValue *func;
    const IrSig *sig;            /* as declared */
    const Substs *subs;
    TlPattern pattern;           /* of the function's type */
    bool by_base;                /* found in the entry of a method that it overrides, whose result may be wider */
    const SrcLoc *places;        /* of the arguments, by slot; NULL: they stand where the call does */
} LwCallee;
bool lw_callee(LwFn *f, const TtRef *ref, IrValue *self, LwCallee *out);   /* picks the dispatch */
/* All of the callee but the function itself. `ref` may change to the declaration that has the entry. */
bool lw_describe(LwFn *f, TtRef *ref, LwCallee *out);
const TtBody *lw_local_func(LwFn *f, const Dcl *decl);       /* NULL: not a local function that this code may call */
/* What `local` captures, as its last arguments. */
bool lw_pass_captures(LwFn *f, const TtBody *local, const IrSlotTy *slots, uint32_t count, uint32_t *at, LwVal *values);
bool lw_fit_self(LwFn *f, LwVal *self, const Ty *formal, const IrSlotTy *slot);
/* What a variable holds, for a parameter of type `ty`: in some inits self has its dynamic type there, and the captures of
 * closures have the plain one. False: the types differ in more than that. */
bool lw_held_as(LwFn *f, IrValue *held, const Ty *ty, LwVal *out);
bool lw_pack_arg(LwFn *f, const TtArg *arg, const IrSlotTy *slot, LwVal *out);
/* Whether the system that runs us has at least this version: a Builtin.Int1. NULL after a refusal. */
IrValue *lw_os_at_least(LwFn *f, uint32_t version);
IrFunc *lw_func(LwFn *f, TlFuncRef ref);                     /* declares it; asks rq for bodies we must provide */
/* Applies with values that already have the lowered parameter types: one for each parameter of the signature, but without
 * the caller's isolation (IrSig.caller_iso), which it adds itself. Handles error edge, hop and foreign errors. */
bool lw_apply(LwFn *f, const LwCallee *callee, LwVal *args, uint32_t count, const TtHop *hop, bool can_throw,
              const Ty *formal_result, LwWant want, LwVal *out);
/* Methods and accessors can return the receiver's dynamic Self through a superclass result slot. */
bool lw_apply_member(LwFn *f, const TtRef *ref, const LwCallee *callee, LwVal *args, uint32_t count,
                     const TtHop *hop, bool can_throw, const Ty *formal, LwWant want, LwVal *out);
/* A call of library functions that the language needs; arguments are formal values. */
bool lw_call_decl(LwFn *f, const Dcl *decl, const Substs *subs, LwVal *args, uint32_t count, LwWant want, LwVal *out);
/* A value abstracted for `from` as one abstracted for `to`; a thunk if the conventions differ. */
LwVal lw_reabstract(LwFn *f, LwVal v, const Ty *formal, TlPattern from, TlPattern to);
LwVal lw_narrowed(LwFn *f, LwVal v, const Ty *to);          /* a result `by_base`, as the override gives it */
/* Swift value to the type that C or Objective-C expects, and back. */
LwVal lw_to_foreign(LwFn *f, LwVal v, const Ty *formal, const Ty *foreign);
LwVal lw_from_foreign(LwFn *f, LwVal v, const Ty *foreign, const Ty *formal);
void lw_hop(LwFn *f, DclIso to, IrValue *actor);
void lw_hop_back(LwFn *f);                                   /* to the isolation of this function */
LwVal lw_closure(LwFn *f, const TtBody *closure, TlPattern pattern);

/* ---- The function being made ---- */

struct LwFn {
    OneCx *cx;
    IrModule *m;
    IrB b;                       /* the builder: irb_*(&f->b, ...) */
    IrFunc *func;
    const TtBody *body;
    const GenSig *sig;
    TlPattern given;             /* the original function type of a closure or a protocol requirement */
    IrValue *self_type;          /* the captured type of self, in a closure that uses nothing else of it */
    IrValue *entry_executor;     /* the initial actor after parameter binding, including pack loops */
    bool heap_closure;           /* branch join keeps a nonescaping closure on the heap until after the join */
    struct LwState *state;       /* private to lw_core.c */
};
/* The function that the code belongs to, from inside a closure too. NULL: none, or not known yet. */
static inline const TtBody *lw_function_around(const LwFn *f) {
    const TtBody *b = f->body;
    while (b && b->outer) b = b->outer;
    return b;
}
/* Notes that a copy of a library function calls the next one, `called`, or takes the address, NULL. False: once more. */
static inline bool lw_use_constant(const LwFn *f, const TtConstant *c, const Dcl *called) {
    (void)f;
    uint32_t i = 0;
    while (i < c->count && c->chain[i] != called) i++;
    return c->uses[i]++ == 0;
}
/* The type as code of this function holds it: under its signature a T that is a class is an object. */
static inline const Ty *lw_type(LwFn *f, const Ty *formal) {
    TlPattern p = {NULL, f->sig, false};
    return tl_lower(f->cx, formal, p);
}
static inline TlClass lw_class(LwFn *f, const Ty *lowered) { return tl_class(f->cx, lowered, f->sig); }
/* The value of a formal metatype, in the representation that `lowered` has. A thin one is made thick this way too. */
IrValue *lw_metatype(LwFn *f, const Ty *formal, const Ty *lowered);
#define lw_refuse(f, why, cap, loc, ...) one_refuse((f)->cx, ONE_LOWER, (why), (cap), (loc), __VA_ARGS__)

/* Dispatch to the handlers; notes the capability first. After false the function counts as refused; callers return
 * at once, and nothing needs cleaning up. */
bool lw_expr(LwFn *f, const TtExpr *e, LwWant want, LwVal *out);
bool lw_stmt(LwFn *f, const TtStmt *s);
/* With a scope of its own, which ends at `end` if it has a line. */
bool lw_block(LwFn *f, TtStmt *const *items, uint32_t count, SrcLoc end);
/* lw_reach.c: whether the end of a function that has to return something can be reached; refused if so. */
bool lw_end_is_open(LwFn *f);
bool lw_cond(LwFn *f, const TtCond *conds, uint32_t count, LwJump *otherwise);   /* goes on if all hold */

/* The handlers. Each is a weak stub in lw_stubs.c that refuses; a worker writes the strong one in his own file. */
#define TT_EXPR(ID, name, cap) bool lw_expr_##name(LwFn *f, const TtExpr *e, LwWant want, LwVal *out);
#define TT_STMT(ID, name, cap) bool lw_stmt_##name(LwFn *f, const TtStmt *s);
#define TT_CONV(ID, name)      bool lw_conv_##name(LwFn *f, const TtExpr *e, LwWant want, LwVal *out);
#include "tt_nodes.def"

/* Functions of the Builtin module, by their rows in builtins.def. lw_expr_builtin (lw_library.c) evaluates nothing
 * itself: LOWER rows go to their handler; EMIT rows become `builtin` with operands as the row says. */
#define ONE_BUILTIN(ID, name, operands, results, who, flags) \
    bool lw_builtin_##ID(LwFn *f, const TtExpr *e, LwWant want, LwVal *out);
#include "builtins.def"
#undef ONE_BUILTIN
bool lw_builtin_emplace_as(LwFn *f, const TtExpr *e, const Ty *slot_ty, LwVal *out);
bool lw_builtin_borrow_addr(LwFn *f, const TtExpr *e, IrValue **out);

/* ---- Whole functions: also weak stubs ---- */
bool lw_file(IrModule *m, const TtFile *file);                              /* lw_file.c */
bool lw_records_of_file(OneCx *cx, const TtFile *file);                     /* lw_records.c */
bool lw_records_of_types(OneCx *cx, const TtFile *file);                    /* those of its local types only */
bool lw_body(IrModule *m, const TtBody *body, TlFuncRef ref);               /* any function, accessor or closure */
bool lw_init(IrModule *m, const TtBody *body, const Dcl *init);             /* all forms of an init */
bool lw_implicit_init(IrModule *m, const Dcl *init);                        /* memberwise, default, inherited */
bool lw_deinit(IrModule *m, const TtBody *body, const Dcl *cls);            /* deallocating and destroying forms */
bool lw_accessors(IrModule *m, const Dcl *storage);                         /* those the compiler has to add */
bool lw_global(IrModule *m, const TtGlobal *global);
bool lw_main(IrModule *m, const TtBody *top_level, const Dcl *main_type);
bool lw_default_arg(IrModule *m, const Dcl *func, uint32_t param);

/* ---- Makers of requested functions: also weak stubs. The table in rq_table.c names each once. ---- */
bool lw_library_modify(IrModule *m, const Dcl *accessor);                   /* of storage with get and set in an interface */
bool lw_make_library_body(IrModule *m, RqItem *item);                       /* lw_library.c */
/* lw_imported.c: init(rawValue:) and rawValue of a C type. No header has a body for them. */
bool lw_is_imported_member(OneCx *cx, const Dcl *decl);
bool lw_imported_member(IrModule *m, const Dcl *decl, TlEntry entry);
bool lw_make_reabstraction(IrModule *m, RqItem *item);                      /* lw_reabstract.c */
bool lw_make_vtable_thunk(IrModule *m, RqItem *item);                       /* lw_thunk_vtable.c */
bool lw_make_witness_thunk(IrModule *m, RqItem *item);                      /* lw_thunk_witness.c */
bool lw_make_async_dispatch(IrModule *m, RqItem *item);                     /* lw_thunk_witness.c */
bool lw_make_curry_thunk(IrModule *m, RqItem *item);                        /* lw_thunk_curry.c */
bool lw_make_objc_thunk(IrModule *m, RqItem *item);                         /* lw_objc_thunk.c */
bool lw_make_cdecl_thunk(IrModule *m, const Dcl *d);                        /* lw_objc_thunk.c */
bool lw_make_block_invoke(IrModule *m, RqItem *item);                       /* lw_block.c */
bool lw_make_block_to_func(IrModule *m, RqItem *item);                      /* lw_block.c */
bool lw_make_keypath_accessor(IrModule *m, RqItem *item);                   /* lw_keypath.c */
bool lw_make_back_deploy(IrModule *m, RqItem *item);                        /* lw_backdeploy.c */
bool lw_make_default_arg(IrModule *m, RqItem *item);                        /* lw_file.c, calls lw_default_arg */
bool lw_make_inline_c(IrModule *m, RqItem *item);                           /* cbody_lower.c */

/* Begin and end a function that is not made from a tree: thunks and accessors. */
LwFn *lw_begin(IrModule *m, IrFunc *func, SrcLoc loc);       /* one LwVal per parameter: lw_param */
LwVal lw_param(LwFn *f, uint32_t index);
bool lw_return(LwFn *f, LwVal value);
bool lw_end(LwFn *f);                                        /* false: refused; the function is marked */

#ifdef __cplusplus
}
#endif

#endif /* RAPIDC_ONE_LW_H */
