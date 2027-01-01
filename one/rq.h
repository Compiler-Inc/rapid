/*
 * rq.h: the queue of things a file turns out to need while it is compiled.
 *
 * Whoever uses something that this object must contain asks for it here and goes on. A request is made once per key.
 * The pipeline runs the queue until it is empty; a request may make others. Requests that make IR run before
 * emission starts on them; requests that write records run when no function body is open. Each request runs once: the
 * queue goes forward only, and items never move, so a maker may keep its item while it asks for more.
 *
 * A stage never defines something "just in case" and never assumes that another file will have it: rq_* decides that
 * from sym_link.
 */
#ifndef RAPIDC_ONE_RQ_H
#define RAPIDC_ONE_RQ_H

#include "sym.h"

struct AbiBox;               /* one_abi.h */

#ifdef __cplusplus
extern "C" {
#endif

/* One kind has one maker, one owner and one file; that is written in rq_table.c and nowhere else. A body that the
 * compiler adds to a type of this file (derived ==, memberwise init, accessors) is no request: dcl_* creates its
 * declaration and lw_file lowers it like a written one. */
typedef enum RqKind {
    /* these make IR */
    RQ_LIBRARY_BODY = 0,     /* a library function without a symbol: compile its interface body */
    RQ_REABSTRACTION,        /* thunk between two signatures */
    RQ_VTABLE_THUNK,
    RQ_WITNESS_THUNK,
    RQ_ASYNC_DISPATCH,       /* a dispatch entry that suspends needs its own async context */
    RQ_CURRY_THUNK,
    RQ_OBJC_THUNK,           /* Swift function callable from Objective-C, completion handlers included */
    RQ_BLOCK_INVOKE,         /* body of a block made from a Swift function */
    RQ_BLOCK_TO_FUNC,        /* Swift function that calls a block */
    RQ_KEYPATH_ACCESSOR,     /* getter, setter, equals or hash of a key path part */
    RQ_BACK_DEPLOY,          /* thunk that picks the library's symbol or the copied body */
    RQ_DEFAULT_ARG,
    RQ_INLINE_C,             /* `static inline` function of a header, compiled from its C body */
    /* these write code or records directly */
    RQ_DISPATCH_THUNK,       /* a jump through the method descriptor; has no frame, so it is no IR */
    RQ_PARTIAL_APPLY,        /* forwarder of a partial_apply */
    RQ_BOX,                  /* metadata of a heap box, or of a closure context (key.context), with its destroy function */
    RQ_BLOCK_DESCRIPTOR,     /* with copy and dispose helpers */
    RQ_METADATA,             /* everything about a nominal type of this file */
    RQ_METADATA_ACCESS,      /* cached accessor for a type that is made at run time */
    RQ_WITNESS_TABLE,
    RQ_WITNESS_TABLE_ACCESS, /* cached accessor for a conditional conformance */
    RQ_PROTOCOL,
    RQ_OPAQUE_DESCRIPTOR,
    RQ_KEYPATH_PATTERN,
    RQ_OBJC_CLASS_REF, RQ_OBJC_SELECTOR, RQ_OBJC_PROTOCOL,
    RQ_KIND_COUNT
} RqKind;

/* Unused members are zero; equal keys are one request. Compared member by member, never as bytes: texts by content, key
 * paths by ir_keypath_same, contexts by their plan, all else is interned. */
typedef struct RqKey {
    RqKind kind;
    const Dcl *decl, *decl2;
    const Ty *type;
    const IrSig *from, *to;
    const GenSig *sig;
    const Substs *subs;
    const Conf *conf;
    const DclConf *stated;
    const IrKeyPath *keypath;       /* its functions are not part of the key */
    const struct AbiBox *context;   /* from abi_context: the one recipe for making, calling and destroying a closure */
    const char *text;
    const struct TtConstant *constant;      /* of a library body: the copy of it for one call */
    uint32_t number;                /* entry, parameter, index of an opaque result, accessor kind: see the function */
    uint32_t part;                  /* of the key path; for a library body TlFuncRef.index */
    bool allocating;
} RqKey;

typedef enum RqState { RQ_WAITING = 0, RQ_RUNNING, RQ_DONE, RQ_FAILED } RqState;

typedef struct RqItem {
    RqKey key;
    const char *symbol;      /* what others refer to */
    SymLink link;
    SrcLoc loc;              /* who asked first */
    uint32_t file;
    RqState state;           /* RUNNING: its maker is at work; asking again gives the symbol all the same */
} RqItem;

typedef struct Rq Rq;
Rq *rq_new(OneCx *cx);
/* ---- Asking ----
 * One function per kind, so that all who want the same thing fill in the same members of the key. Each gives the symbol
 * to refer to, NULL after a refusal. */
const char *rq_library_body(OneCx *cx, TlFuncRef f, SrcLoc loc);                         /* decl, number: entry */
/* Thunk that takes a function value of signature `from` as its context and behaves as `to`. If `to` has erased_iso it gets
 * the actor in front of the function. `actor`: the global actor that it goes to first, or NULL. */
const char *rq_reabstraction(OneCx *cx, const IrSig *from, const IrSig *to, const GenSig *sig, const Ty *actor, SrcLoc loc);
const char *rq_vtable_thunk(OneCx *cx, const Dcl *func, const Dcl *base, SrcLoc loc);
/* NULL conformance requests the protocol's private default implementation thunk. */
const char *rq_witness_thunk(OneCx *cx, const DclConf *conf, const Dcl *requirement, SrcLoc loc);
const char *rq_curry_thunk(OneCx *cx, const Dcl *func, SrcLoc loc);
const char *rq_objc_thunk(OneCx *cx, TlFuncRef f, SrcLoc loc);
const char *rq_block_invoke(OneCx *cx, const IrSig *closure, const IrSig *block, const GenSig *sig, SrcLoc loc);
const char *rq_block_to_func(OneCx *cx, const IrSig *block, const IrSig *func, const GenSig *sig, SrcLoc loc);
typedef enum RqKeyPathFunc { RQ_KP_GET = 0, RQ_KP_SET, RQ_KP_EQUALS, RQ_KP_HASH } RqKeyPathFunc;
const char *rq_keypath_accessor(OneCx *cx, const IrKeyPath *path, uint32_t part, RqKeyPathFunc which, SrcLoc loc);
const char *rq_back_deploy(OneCx *cx, const Dcl *func, SrcLoc loc);
const char *rq_default_arg(OneCx *cx, const Dcl *func, uint32_t param, SrcLoc loc);
const char *rq_inline_c(OneCx *cx, const Dcl *func, SrcLoc loc);
const char *rq_dispatch_thunk(OneCx *cx, const Dcl *func, bool allocating, SrcLoc loc);
/* `callee`: its symbol, NULL if the function is a captured value (context->plan.dynamic_callee). */
const char *rq_partial_apply(OneCx *cx, const char *callee, const struct AbiBox *context, SrcLoc loc);
const char *rq_box(OneCx *cx, const Ty *lowered, const GenSig *sig, SrcLoc loc);
const char *rq_context(OneCx *cx, const struct AbiBox *context, SrcLoc loc);             /* kind RQ_BOX */
const char *rq_block_descriptor(OneCx *cx, const Ty *block_storage, const IrSig *block, const GenSig *sig, SrcLoc loc);
const char *rq_metadata(OneCx *cx, const Dcl *type, SrcLoc loc);
const char *rq_metadata_access(OneCx *cx, const Ty *type, SrcLoc loc);
const char *rq_witness_table(OneCx *cx, const DclConf *conf, SrcLoc loc);
const char *rq_witness_table_access(OneCx *cx, const Conf *conf, SrcLoc loc);
const char *rq_protocol(OneCx *cx, const Dcl *proto, SrcLoc loc);
const char *rq_opaque_descriptor(OneCx *cx, const Dcl *func, uint32_t index, SrcLoc loc);
const char *rq_keypath_pattern(OneCx *cx, const IrKeyPath *path, SrcLoc loc);
const char *rq_objc_class_ref(OneCx *cx, const Dcl *cls, SrcLoc loc);
const char *rq_objc_selector(OneCx *cx, StrView selector, SrcLoc loc);
const char *rq_objc_protocol(OneCx *cx, const Dcl *proto, SrcLoc loc);
/* What they are made of; also for the `need` lines of textual IR. What a key points to lives as long as the file; its text
 * is copied. */
const char *rq_need(OneCx *cx, const RqKey *key, SrcLoc loc);

/* Makers register themselves in one table (rq_table.c), one line per kind. */
typedef bool (*RqMakeIr)(IrModule *m, RqItem *item);
struct EmModule;
typedef bool (*RqWrite)(struct EmModule *em, RqItem *item);
typedef struct RqMaker { RqMakeIr make_ir; RqWrite write; OneCap cap; } RqMaker;
extern const RqMaker rq_makers[RQ_KIND_COUNT];

/* Runs waiting requests of the kinds that make IR, and those they ask for, until none waits; new functions are appended to
 * `m`. The caller brings them through ir_verify_func, ir_init_pass and ir_verify_func like all others before it emits
 * them. False if one was refused. */
bool rq_run_ir(IrModule *m);
/* Runs the others. False if one was refused. *more: requests that make IR came up meanwhile. */
bool rq_run_write(struct EmModule *em, bool *more);
uint32_t rq_count(const Rq *q);
const RqItem *rq_item(const Rq *q, uint32_t i);              /* in the order of asking; the pointer stays valid */

#ifdef __cplusplus
}
#endif

#endif /* RAPIDC_ONE_RQ_H */
