/*
 * pattern.h — one pattern-match compiler for switch, if case, guard case, while case, for case and catch.
 *
 * Steps, each in its own file:
 *   pattern_norm.c   syntax tree + types -> PmPat (all sugar removed, every name bound to a place)
 *   pattern_check.c  "switch must be exhaustive", missing cases, cases that can never run
 *   pattern_tree.c   clauses -> PmNode decision tree
 *   pattern_walk.c   decision tree -> calls of an emitter interface (one walk for every code generator)
 *   pattern.c        memory, places, printing
 *
 * The module knows nothing about a type checker or code generator: types are opaque handles that the
 * caller describes through PmTypes, and code is produced through PmEmitter.
 *
 * Order of evaluation, which every step must keep (it is visible when an operator or getter prints):
 *   clauses from top to bottom, patterns of a clause from left to right, sub-patterns from left to right,
 *   then the where clause of that pattern. A test without effects (enum case, Optional, Bool, tuple shape)
 *   may be done earlier or shared. PM_PAT_EXPR, PM_PAT_IS and where clauses may have effects: each runs at most
 *   once per match attempt, never earlier than in source order, and never when an earlier part failed.
 * Nothing here has a fixed limit; memory comes from the arena of the job.
 */
#ifndef RAPIDC_PATTERN_H
#define RAPIDC_PATTERN_H

#include "arena.h"
#include "ast.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* ---- Types, described by the caller ---- */
typedef const void *PmType; /* NULL: unknown */
/* An expression of the caller, handed through. pattern_norm.c puts AstExpr in, and pattern_check.c and the printer read
   them; the tree builder and the walk only ask whether there is one. */
typedef const void *PmExpr;

typedef enum PmShape {
    PM_SHAPE_OTHER = 0, /* only `_`, names, expressions and casts can match it */
    PM_SHAPE_BOOL,
    PM_SHAPE_OPTIONAL, /* two cases: none (0), some (1) with one payload value */
    PM_SHAPE_TUPLE,    /* also Void: no elements */
    PM_SHAPE_ENUM,
} PmShape;

typedef struct PmElem {
    StrView label; /* empty if none */
    PmType type;
} PmElem;

typedef struct PmCase {
    StrView name;
    const PmElem *payload; /* associated values in order; NULL if none */
    uint32_t payload_count;
    bool indirect;
    bool unavailable; /* need not be covered */
} PmCase;

typedef struct PmTypeInfo {
    PmShape shape;
    const PmElem *elems; /* TUPLE */
    uint32_t elem_count;
    PmType wrapped; /* OPTIONAL */
    const PmCase *cases; /* ENUM */
    uint32_t case_count;
    bool open; /* ENUM from a library that may add cases: needs @unknown default */
    bool any_raw; /* ENUM declared with @objc or in C, also a frozen one: memory may hold a value of no case */
} PmTypeInfo;

typedef struct PmTypes {
    void *user;
    /* Describes `type`. False: the caller does not know it; the job then fails with a reason. */
    bool (*info)(void *user, PmType type, PmTypeInfo *out);
    /* The type written in `is T` / `as T`. NULL: unknown. */
    PmType (*written)(void *user, const AstType *type);
    /* Same type after aliases are resolved. */
    bool (*same)(void *user, PmType a, PmType b);
    /* Text for messages, for example "Int?". */
    const char *(*name)(void *user, PmType type);
    /* The type of all associated values of a case with several of them, as one tuple, for `case .a(let all)`.
       Optional: without it, or if it returns NULL, such a pattern is refused. */
    PmType (*payload_tuple)(void *user, PmType enum_type, uint32_t case_index);
    /* True if a cast from `from` to `to` always works, like a class to its superclass. NULL: not known; pm_check
       then refuses a switch whose completeness depends on it. */
    bool (*always_casts)(void *user, PmType from, PmType to);
} PmTypes;

/* ---- Places: where a value is found, seen from the subject ---- */
typedef enum PmPlaceKind {
    PM_PLACE_SUBJECT = 0,
    PM_PLACE_ELEM,    /* element `index` of a tuple */
    PM_PLACE_PAYLOAD, /* associated value `index` of enum case `case_index`; Optional some: case 1, index 0 */
    PM_PLACE_CAST,    /* result of the successful cast test `test_id` */
} PmPlaceKind;

/* `index` of a PM_PLACE_PAYLOAD that is all associated values of the case as one tuple (PmTypes.payload_tuple).
   Only a PmBind uses such a place; no pattern looks at it. */
#define PM_ALL_PAYLOAD UINT32_MAX

typedef struct PmPlace PmPlace;
struct PmPlace {
    PmPlaceKind kind;
    const PmPlace *base; /* NULL for the subject */
    PmType type;
    uint32_t case_index;
    uint32_t index;
    uint32_t test_id;
    uint32_t id; /* unique in the job; equal places are the same pointer */
};

/* ---- Normalized patterns ---- */
typedef enum PmPatKind {
    PM_PAT_ANY = 0, /* `_`, and names (see binds) */
    PM_PAT_TUPLE,   /* subs: one per element */
    PM_PAT_CASE,    /* enum case; subs: one per associated value (PM_PAT_ANY if the source has no payload) */
    PM_PAT_BOOL,    /* true or false */
    PM_PAT_EXPR,    /* expression matched with ~= ; also literals, ranges, nil of a non-Optional type */
    PM_PAT_IS,      /* cast to cast_type; subs[0]: pattern of the cast value (PM_PAT_ANY for `is`) */
} PmPatKind;

typedef struct PmBind {
    AstIdent name;
    bool is_var;
    bool is_inout;
    const PmPlace *place;
    PmType type;
    const void *var; /* the variable of a caller that makes its own clauses; else NULL */
} PmBind;

typedef struct PmPat PmPat;
struct PmPat {
    PmPatKind kind;
    const AstPattern *ast;
    const PmPlace *place; /* the value this pattern looks at */
    PmType type;
    PmPat **subs;
    uint32_t sub_count;
    uint32_t case_index; /* CASE (Optional: none 0, some 1), BOOL: 0 or 1 */
    PmExpr expr;         /* EXPR */
    PmType cast_type;    /* IS */
    uint32_t test_id;    /* EXPR, IS: unique in the job */
};

typedef struct PmClause { /* one pattern with its where clause; `case a, b:` gives two with the same body */
    PmPat *pat;
    PmExpr where;         /* NULL if none */
    PmBind *binds;        /* in source order */
    uint32_t bind_count;
    uint32_t body;    /* index of the body (switch case, catch clause) */
    uint32_t pattern; /* index within `case a, b:` */
    SrcLoc loc;       /* the word `case`, `default` or `catch`, after @unknown; the pattern's own is pat->ast->loc */
    bool is_default; /* default: or a catch without a pattern; pat is PM_PAT_ANY */
    bool is_unknown; /* @unknown default */
} PmClause;

typedef enum PmForm {
    PM_FORM_SWITCH = 0,
    PM_FORM_CONDITION, /* if / guard / while case, one body; no match goes to the else side */
    PM_FORM_FOR_CASE,  /* no match goes to the next element */
    PM_FORM_CATCH,     /* no match rethrows */
} PmForm;

/* ---- Decision tree ---- */
typedef enum PmNodeKind {
    PM_NODE_FAIL = 0, /* no clause matches; cannot be reached in an exhaustive switch */
    PM_NODE_BODY,     /* bind clause->binds, run clause->body */
    PM_NODE_CASES,    /* jump on the case of an enum, Optional or Bool at `place` */
    PM_NODE_EXPR,     /* `test->expr ~= place`: yes or no */
    PM_NODE_IS,       /* cast place to test->cast_type: yes (the cast value is then a place) or no */
    PM_NODE_WHERE,    /* bind clause->binds, evaluate clause->where: yes or no */
} PmNodeKind;

typedef struct PmNode PmNode;
struct PmNode {
    PmNodeKind kind;
    uint32_t id;   /* unique, below job->node_count */
    uint32_t uses; /* edges into this node: shared nodes are emitted once and jumped to */
    const PmPlace *place;
    const PmPat *test;
    const PmClause *clause;
    /* CASES: one per case of the type, in order; NULL: case cannot happen. An open enum has one more, the last
       (edge_count == case_count + 1): where a value goes whose case was not known at compile time. */
    PmNode **edges;
    uint32_t edge_count;
    PmNode *yes, *no;
};

/* ---- One job ---- */
typedef struct PmDiag {
    SrcLoc loc;
    bool is_error;
    bool is_note; /* belongs to the error or warning before it; is_error is false */
    bool is_late; /* a warning that the stock compiler gives only if the whole file has no errors */
    const char *message; /* the stock compiler's wording */
} PmDiag;

typedef struct PmJob {
    Arena *arena;
    const PmTypes *types;
    PmForm form;
    PmType subject_type;
    SrcLoc loc;      /* start of the statement: messages about the whole switch point here */
    bool swift6;     /* Swift 6 language mode: a missing @unknown default is an error, not a warning */
    bool exhaustive; /* set by pm_check: some clause always matches. A catch that is not exhaustive rethrows */
    const PmPlace *subject;
    PmClause *clauses;
    size_t clause_count, clause_cap;
    PmDiag *diags;
    size_t diag_count, diag_cap;
    PmNode *root;
    size_t node_count;
    bool forgets; /* set by pm_build_tree: the tree was cut short, so it may have a PM_NODE_FAIL that is never reached */
    uint32_t next_place, next_test;
    PmPlace **places;
    size_t place_count, place_cap;
    uint32_t *place_index; /* hash table of pm_place_*: position in places + 1, 0 if free */
    size_t place_index_cap;
    const char *error; /* first reason why this job is refused; NULL if fine */
} PmJob;

/* pattern.c */
void pm_job_init(PmJob *job, Arena *arena, const PmTypes *types, PmForm form, PmType subject_type);
/* Keeps the first reason. Returns false. */
bool pm_refuse(PmJob *job, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
void pm_diag(PmJob *job, SrcLoc loc, bool is_error, const char *fmt, ...) __attribute__((format(printf, 4, 5)));
const PmPlace *pm_place_elem(PmJob *job, const PmPlace *base, uint32_t index, PmType type);
const PmPlace *pm_place_payload(PmJob *job, const PmPlace *base, uint32_t case_index, uint32_t index, PmType type);
const PmPlace *pm_place_cast(PmJob *job, const PmPlace *base, uint32_t test_id, PmType type);
PmClause *pm_add_clause(PmJob *job); /* zeroed; the array may move */
/* Readable text for tests. */
const char *pm_dump_pattern(Arena *arena, const PmTypes *types, const PmPat *pat);
const char *pm_dump_tree(Arena *arena, const PmJob *job);

/* pattern_norm.c: fills job->clauses. False: refused or an error in the source (see job->error / diags). */
bool pm_add_pattern(PmJob *job, const AstPattern *pat, const AstExpr *where, uint32_t body, uint32_t pattern);
bool pm_add_switch(PmJob *job, const AstStmt *switch_stmt);
bool pm_add_condition(PmJob *job, const AstCondition *cond);
bool pm_add_for_in(PmJob *job, const AstStmt *for_in);
bool pm_add_catches(PmJob *job, const AstStmt *do_stmt);

/* pattern_check.c: exhaustiveness and unreachable cases, reported like the stock compiler. */
bool pm_check(PmJob *job);

/* pattern_tree.c: sets job->root. */
bool pm_build_tree(PmJob *job);

/* ---- Walk ----
 * The emitter makes labels and jumps; the walk decides the order, emits every node once and never leaves a
 * label undefined. Any callback may return false to refuse. The emitter loads a place when it needs it; a
 * place below a case or cast is valid only after the edge that proved that case or cast.
 * Labels: a node may be placed right after code that continues into it, without a jump. A test, a switch, a
 * body and fail never continue into what follows them; bind and unbind do.
 * bind runs once per matched clause: before its where clause, or before the body if it has none. bind and
 * unbind are not called for a clause without names. body is called once per PM_NODE_BODY: `case a, b:` calls it
 * for each pattern, with the same clause->body. Bodies come in source order. */
typedef uint32_t PmLabel;
typedef struct PmEmitter {
    void *user;
    PmLabel (*new_label)(void *user);
    bool (*place_label)(void *user, PmLabel label);
    bool (*jump)(void *user, PmLabel to);
    /* targets[i] for case i of the type at `place`; targets of impossible cases equal PM_NO_LABEL.
       An open enum has one more target, the last, for cases not known at compile time (see PmNode.edges). */
    bool (*switch_cases)(void *user, const PmPlace *place, const PmLabel *targets, uint32_t count);
    bool (*test_expr)(void *user, const PmPat *test, PmLabel yes, PmLabel no);
    bool (*test_cast)(void *user, const PmPat *test, const PmPlace *result, PmLabel yes, PmLabel no);
    bool (*bind)(void *user, const PmClause *clause); /* before where and before the body */
    bool (*test_where)(void *user, const PmClause *clause, PmLabel yes, PmLabel no);
    bool (*unbind)(void *user, const PmClause *clause); /* the where clause said no */
    bool (*body)(void *user, const PmClause *clause);   /* ends by itself: jumps out */
    bool (*fail)(void *user); /* no clause matched */
} PmEmitter;
#define PM_NO_LABEL UINT32_MAX

/* pattern_walk.c */
bool pm_walk(PmJob *job, const PmEmitter *emitter);

#endif
