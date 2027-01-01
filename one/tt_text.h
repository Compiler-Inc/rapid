/*
 * tt_text.h: the plain nodes under the text forms of the typed tree and of scripted answers:
 * `(word key=value child ...)`. Private to tt_text.c, tt_parse.c and tq_script.c.
 *
 * The first mistake is kept in TxReader.error; after it every function answers NULL, false or 0, so callers go on and
 * look at the end.
 */
#ifndef RAPIDC_ONE_TT_TEXT_H
#define RAPIDC_ONE_TT_TEXT_H

#include "tt_priv.h"

typedef enum TxNodeKind { TX_LIST = 0, TX_GROUP, TX_STRING, TX_REF, TX_WORD } TxNodeKind;

typedef struct TxNode TxNode;
struct TxNode {
    TxNodeKind kind;
    bool used;
    uint32_t line, col;
    StrView key;                /* of `key=value`, else empty */
    StrView text;               /* LIST: the word after `(`. NUL-terminated for STRING and REF */
    StrView overload;           /* REF: the type behind `#` */
    TxNode *first, *last, *next;
    TxNode *cursor;             /* next child that `positional` looks at */
    struct TxFunc *func;        /* `(func @"name"`: what was declared for it */
};

typedef struct TxFunc {
    TxNode *node;
    struct TxFunc *outer;
    const Dcl *decl;
    const Ty *type;
    const GenSig *sig;
    DclIso iso;
} TxFunc;

typedef struct TxReader {
    OneCx *cx;
    const char *p, *line_start;
    uint32_t line;
    const char *error;
    bool plain_escapes;         /* `\S` in a string is these two characters: pieces of source with a key path */
    TtFile *file;
    TtNames outside;            /* full name, and type if there is one, to Dcl */
    TtNames expr_kinds, stmt_kinds, conv_kinds, pat_kinds;
    /* Of the current item. */
    ONE_VEC(TxFunc *) funcs;
    TxFunc *open_func;
    TtNames locals, counts;
    TtMap holes, labels;
    TtNames *clause;            /* what the patterns of the clause in work declare */
    const TtBody *body;
    const GenSig *sig;
} TxReader;

void tx_fail_at(TxReader *r, uint32_t line, uint32_t col, const char *fmt, ...) __attribute__((format(printf, 4, 5)));
#define tx_fail(r, n, ...) tx_fail_at((r), (n)->line, (n)->col, __VA_ARGS__)
#define TX_SV(s) (int)(s).len, (s).ptr

/* ---- Reading ---- */

void tx_skip_space(TxReader *r);
uint32_t tx_column(const TxReader *r);
StrView tx_read_word(TxReader *r);
bool tx_has_room(TxReader *r, const TxNode *n);     /* false after a mistake, and one is that the stack is nearly full */
TxNode *tx_read_node(TxReader *r);         /* NULL after a mistake */
/* The rest of a top-level item that begins with `word`. It ends with its first { } that has no key, or, if `block` is
 * false, before a word at the start of a line. */
TxNode *tx_read_item(TxReader *r, StrView word, uint32_t line, uint32_t col, bool block);
void tx_start_item(TxReader *r);         /* forgets the names, holes and jumps of the item before */

/* ---- Looking into a node. Each marks what it takes; `finish` complains about the rest. ---- */

bool tx_has_key(const TxNode *n, const char *key);
TxNode *tx_take(const TxNode *n, const char *key);
TxNode *tx_take_kind(TxReader *r, const TxNode *n, const char *key, TxNodeKind kind);
bool tx_take_flag(const TxNode *n, const char *word);
TxNode *tx_positional(TxNode *n);          /* the next child without a key that is no flag */
TxNode *tx_need_positional(TxReader *r, TxNode *n, TxNodeKind kind, const char *what);
void tx_finish(TxReader *r, const TxNode *n);
uint32_t tx_to_number(TxReader *r, const TxNode *n, StrView text, uint32_t *used);
uint32_t tx_number(TxReader *r, const TxNode *n);
uint32_t tx_take_number(TxReader *r, const TxNode *n, const char *key);
/* Up to `max` numbers with `sep` between them; how many there were. */
uint32_t tx_numbers(TxReader *r, const TxNode *n, char sep, uint32_t *out, uint32_t max);
SrcLoc tx_take_loc(TxReader *r, const TxNode *n, const char *key);
uint32_t tx_child_count(const TxNode *n);
uint32_t tx_find_word(TxReader *r, const TxNode *n, const char *const *words, uint32_t count);

/* ---- Types and declarations ---- */

typedef enum TxAs { TX_AS_TY, TX_AS_SIG, TX_AS_SUBS, TX_AS_CONF } TxAs;
/* One of the texts of ty.h, whole. `sig` is that of the declaration which substitutions are for. */
const void *tx_read_text(TxReader *r, const TxNode *n, TxAs what, const GenSig *sig);
const Ty *tx_take_ty(TxReader *r, const TxNode *n, const char *key);
const Conf *tx_take_conf(TxReader *r, const TxNode *n, const char *key);
const Conf *const *tx_take_confs(TxReader *r, const TxNode *n, const char *key, uint32_t *count);
const Substs *tx_take_subs(TxReader *r, const TxNode *n, const Dcl *d);
/* Type arguments that belong to no declaration: as many parameters as there are types, without requirements. */
const Substs *tx_take_plain_subs(TxReader *r, const TxNode *n);
const Dcl *tx_read_dcl(TxReader *r, const TxNode *n);
const Dcl *tx_take_dcl(TxReader *r, const TxNode *n, const char *key);
DclIso tx_read_iso(TxReader *r, const TxNode *n);
DclIso tx_take_iso(TxReader *r, const TxNode *n, const char *key, DclIso usual);

/* ---- Declarations that the text makes ---- */

bool tx_is_local_name(StrView s);
void tx_enter_local(TxReader *r, const TxNode *n, StrView name, const Dcl *d);
StrView tx_base_name(TxReader *r, StrView s);
Dcl tx_read_like(TxReader *r, const TxNode *n, const TxNode *name, DclKind kind);
const Dcl *tx_add_variable(TxReader *r, const TxNode *name, const Dcl *like, const Ty *type, const TyRefKind *ref);
/* The parameters that a declaration has get their names in order, as the printer gives them. */
void tx_name_params(TxReader *r, const TxNode *n, const Dcl *const *params, uint32_t count);

#endif /* RAPIDC_ONE_TT_TEXT_H */
