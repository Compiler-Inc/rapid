/*
 * tt_priv.h: what the files of the typed tree (tt_node.c, tt_print.c, tt_parse.c, tt_verify.c) share. Nobody else
 * includes it.
 */
#ifndef RAPIDC_ONE_TT_PRIV_H
#define RAPIDC_ONE_TT_PRIV_H

#include "tt.h"

/* Which member of TtExpr.as and TtStmt.as a kind uses. */
typedef enum TtShape {
    TT_SH_NONE = 0, TT_SH_LIT, TT_SH_LIST, TT_SH_REF, TT_SH_CALL, TT_SH_ELEM, TT_SH_LOAD, TT_SH_UNARY, TT_SH_BINARY,
    TT_SH_TERNARY, TT_SH_STMT, TT_SH_CLOSURE, TT_SH_KEYPATH, TT_SH_CAST, TT_SH_CONVERT, TT_SH_OPEN, TT_SH_BUILTIN,
    TT_SH_HOLE, TT_SH_AVAILABLE, TT_SH_DEFAULT_ARG,
    TT_SH_S_EXPR, TT_SH_S_LET, TT_SH_S_FUNC, TT_SH_S_DECL, TT_SH_S_TARGET, TT_SH_S_FALL, TT_SH_S_BLOCK, TT_SH_S_IF,
    TT_SH_S_LOOP, TT_SH_S_FOR, TT_SH_S_SWITCH, TT_SH_S_DO
} TtShape;
TtShape tt_expr_shape(TtExprKind k);
TtShape tt_stmt_shape(TtStmtKind k);

/* The words of the text form; NULL for a number that is no kind. */
const char *tt_expr_name(TtExprKind k);
const char *tt_stmt_name(TtStmtKind k);
const char *tt_conv_name(TtConvKind k);
const char *tt_pat_name(TtPatKind k);
OneCap tt_expr_cap(TtExprKind k);
OneCap tt_stmt_cap(TtStmtKind k);

/* ---- Depth ---- */

/* False when a quarter of the stack of this thread is left. Reader, printer and verifier follow the tree by recursion, and
 * text can be nested without end. */
bool tt_stack_left(void);

/* ---- Hashed tables: by pointer, and by text ---- */

typedef struct TtMap {
    Arena *arena;
    struct TtMapSlot { const void *key; void *value; } *slots;
    uint32_t count, cap;
} TtMap;
void *tt_map_get(const TtMap *m, const void *key);      /* NULL if absent */
void **tt_map_at(TtMap *m, const void *key);            /* entered with NULL if absent; valid until the next call */

typedef struct TtNames {
    Arena *arena;
    struct TtNameSlot { StrView key; void *value; } *slots;
    uint32_t count, cap;
} TtNames;
void *tt_names_get(const TtNames *m, StrView key);
void **tt_names_at(TtNames *m, StrView key);            /* the text of `key` has to live as long as the table */

/* ---- Walking ----
 * Calls back for every node below, a node before its children, in the order of the text form. A callback that returns
 * false keeps the walk out of that node. NULL callbacks count as true; NULL nodes are passed over, and so is what the
 * stack has no room for: the verifier refuses such a tree. */
typedef struct TtVisit {
    void *ctx;
    bool (*expr)(void *ctx, const TtExpr *e);
    bool (*stmt)(void *ctx, const TtStmt *s);
    bool (*pat)(void *ctx, const TtPat *p);
    bool (*body)(void *ctx, const TtBody *b);
    void (*start)(void *ctx, const TtBody *b);      /* behind its capture list, which belongs to the code around it */
    void (*leave)(void *ctx, const TtBody *b);      /* behind all that is in it */
} TtVisit;
void tt_walk_expr(const TtVisit *v, const TtExpr *e);
void tt_walk_stmt(const TtVisit *v, const TtStmt *s);
void tt_walk_pat(const TtVisit *v, const TtPat *p);
void tt_walk_body(const TtVisit *v, const TtBody *b);

/* ---- The text form (tt.h) ---- */

extern const char *const tt_accessor_words[DCL_ACC_COUNT];
extern const char *const tt_dispatch_words[TT_VALUE + 1];
extern const char *const tt_capture_words[TT_CAP_METATYPE + 1];
extern const char *const tt_kp_words[TT_KP_TUPLE + 1];
extern const char *const tt_own_words[TY_OWN_SHARED + 1];
extern const char *const tt_ref_words[TY_REF_UNMANAGED + 1];
#define TT_DCL_FLAG_WORDS 31
extern const char *const tt_dcl_flag_words[TT_DCL_FLAG_WORDS];    /* by bit; NULL: not written */
/* The next free local name for `d`, entered in `counts`. */
const char *tt_local_name(OneCx *cx, TtNames *counts, const Dcl *d);
/* What dcl_full_name says, back to the declaration (tt_parse.c). `type_text` NULL: the only one of that name. NULL: none, or
 * more than one. Nothing inside a body is found. */
const Dcl *tt_find_dcl(OneCx *cx, StrView full_name, const char *type_text);
/* `() -> result`: the type of an initial value, and of the main file. */
const Ty *tt_getter_type(OneCx *cx, const Ty *result);

/* What a body has if its text does not say otherwise. */
typedef struct TtBodyFacts {
    const Ty *type;
    const GenSig *sig;
    DclIso iso;
    const Dcl *const *params;
    uint32_t param_count;
    bool has_self;
} TtBodyFacts;
/* False: the declaration does not know. The fields that it does know are set all the same. */
bool tt_body_facts(OneCx *cx, const Dcl *decl, const TtBody *outer, TtBodyFacts *out);

static inline bool tt_iso_same(DclIso a, DclIso b) {
    return a.kind == b.kind && (a.kind != DCL_ISO_GLOBAL_ACTOR || a.actor == b.actor)
        && (a.kind != DCL_ISO_PARAM || a.param == b.param);
}

#endif /* RAPIDC_ONE_TT_PRIV_H */
