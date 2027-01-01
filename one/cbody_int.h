/*
 * cbody_int.h: what the cbody_*.c files share. Private to them.
 *
 * The reader works on one text at a time: the function, or the declaration of a name it met, which it asks the importer
 * for (dcl_c_text) and reads right there. So only what a body really uses is ever parsed.
 */
#ifndef RAPIDC_ONE_CBODY_INT_H
#define RAPIDC_ONE_CBODY_INT_H

#include "cbody.h"

/* ---- Tokens ---- */

typedef enum CbTokKind { CB_TOK_END = 0, CB_TOK_NAME, CB_TOK_NUMBER, CB_TOK_CHAR, CB_TOK_STRING, CB_TOK_PUNCT } CbTokKind;
/* Punctuation: the characters of the token, first one in the low byte: CB_P2('-', '>'). */
#define CB_P1(a) ((uint32_t)(a))
#define CB_P2(a, b) ((uint32_t)(a) | (uint32_t)(b) << 8)
#define CB_P3(a, b, c) (CB_P2(a, b) | (uint32_t)(c) << 16)

typedef struct CbTok {
    CbTokKind kind;
    uint32_t punct;
    StrView text;
    uint32_t line;
} CbTok;

/* ---- Names ---- */

typedef enum CbWord {
    CB_W_NONE = 0,
    /* types */
    CB_W_VOID, CB_W_CHAR, CB_W_SHORT, CB_W_INT, CB_W_LONG, CB_W_FLOAT, CB_W_DOUBLE, CB_W_SIGNED, CB_W_UNSIGNED,
    CB_W_INT128, CB_W_UINT128,
    CB_W_BOOL, CB_W_STRUCT, CB_W_UNION, CB_W_ENUM, CB_W_TYPEOF, CB_W_AUTO_TYPE,
    /* stand among the specifiers of a type */
    CB_W_CONST, CB_W_ATOMIC, CB_W_IGNORED, CB_W_TYPEDEF, CB_W_STATIC, CB_W_EXTERN, CB_W_ATTRIBUTE, CB_W_ALIGNAS,
    CB_W_BRIDGE, CB_W_BRIDGE_RETAINED, CB_W_BRIDGE_TRANSFER,
    CB_W_BAD_TYPE,                       /* known, and no type of ours; `why` says what it is */
    /* expressions */
    CB_W_SIZEOF, CB_W_ALIGNOF, CB_W_OFFSETOF, CB_W_CONSTANT_P, CB_W_OBJECT_SIZE, CB_W_EXTENSION, CB_W_YES, CB_W_NO,
    CB_W_BIT_CAST, CB_W_ASTYPE, CB_W_SHUFFLE, CB_W_CONVERT_VECTOR, CB_W_TYPES_COMPAT, CB_W_CHOOSE_EXPR, CB_W_ASSUME,
    /* statements */
    CB_W_IF, CB_W_ELSE, CB_W_WHILE, CB_W_FOR, CB_W_DO, CB_W_SWITCH, CB_W_CASE, CB_W_DEFAULT, CB_W_BREAK, CB_W_CONTINUE,
    CB_W_RETURN, CB_W_STATIC_ASSERT,
    CB_W_ASM,
    CB_W_BAD                             /* a construct that is refused; `why` */
} CbWord;

typedef enum CbBindKind {
    CB_BIND_NONE = 0, CB_BIND_WORD, CB_BIND_TYPE, CB_BIND_PARAM, CB_BIND_LOCAL, CB_BIND_GLOBAL, CB_BIND_VALUE,
    CB_BIND_TAG, CB_BIND_PENDING,        /* its declaration is being read */
    CB_BIND_OVERLOADS
} CbBindKind;

typedef struct CbOverload { StrView name; const CbType *type; } CbOverload;       /* `name`: its own (dcl_c_overloads) */

typedef struct CbBind {
    CbBindKind kind;
    CbWord word;
    const char *why;
    const CbType *type;
    uint32_t index;
    bool is_const, overloaded;
    CbNode *value;                       /* VALUE: an enumerator, or a constant with a known value */
    const CbOverload *overloads;         /* OVERLOADS: `index` of them; those whose types are not read are left out */
} CbBind;

typedef struct CbSlot { StrView name; uint32_t space, bind; } CbSlot;   /* bind: 1 + index, 0: out of scope */
typedef struct CbUndo { StrView name; uint32_t space, bind; } CbUndo;
typedef struct CbMap {
    CbSlot *slots;
    uint32_t cap, used;                  /* cap: a power of two */
} CbMap;

typedef struct CbParser {
    OneCx *cx;
    Arena *arena;
    const Dcl *func;
    const CbTok *toks;                   /* of the text being read; the last one is END */
    uint32_t at;
    uint32_t pack;                       /* of that text */
    bool file_text;                      /* names of the body are not seen */
    CbMap file, local;
    ONE_VEC(CbBind) binds;
    ONE_VEC(CbUndo) undo;
    ONE_VEC(const CbType *) locals;
    const CbType *result;
    uint32_t loops, breakable, switches;
    uint32_t cases;                      /* of the switch being read, so far */
    uint32_t depth;                      /* of nested constructs; what is too deep for the stack is refused */
    bool has_loop;
    uint32_t lanes;                      /* of a vector, from an attribute; whoever reads the type takes it */
    bool of_machine;
    bool failed;
} CbParser;

/* Always return NULL. The text says what the construct is, without names from the program. */
void *cb_fail(CbParser *p, OneWhy why, const char *text);
#define CB_UNSUPPORTED(p, text) cb_fail((p), ONE_WHY_UNSUPPORTED, (text))
#define CB_UNKNOWN(p, text) cb_fail((p), ONE_WHY_UNKNOWN, (text))
static inline bool cb_no(CbParser *p, OneWhy why, const char *text) { return cb_fail(p, why, text) != NULL; }

static inline const CbTok *cb_tok(const CbParser *p) { return &p->toks[p->at]; }
static inline const CbTok *cb_peek(const CbParser *p) {
    return &p->toks[p->toks[p->at].kind == CB_TOK_END ? p->at : p->at + 1];
}
static inline void cb_next(CbParser *p) { if (cb_tok(p)->kind != CB_TOK_END) p->at++; }
static inline bool cb_is(const CbParser *p, uint32_t punct) {
    return cb_tok(p)->kind == CB_TOK_PUNCT && cb_tok(p)->punct == punct;
}
bool cb_accept(CbParser *p, uint32_t punct);
bool cb_expect(CbParser *p, uint32_t punct);        /* false after a refusal */
bool cb_enter(CbParser *p);                         /* one level deeper; false after a refusal */
static inline void cb_leave(CbParser *p) { p->depth--; }
bool cb_skip_parens(CbParser *p);                   /* at `(`: behind the matching `)` */

/* cbody_parse.c */
bool cb_tokens(CbParser *p, StrView text, const CbTok **out);
CbNode *cb_constant(CbParser *p);                   /* a constant expression: INT or FLOAT; else refuses */
CbNode *cb_expr_until(CbParser *p, uint32_t close); /* an expression and that token behind it */
CbNode *cb_int_node(CbParser *p, const CbType *type, uint64_t value);
/* An initial value as the constant it is, or NULL without a refusal: it is none, or no number. */
CbNode *cb_try_constant(CbParser *p, const CbType *type);

/* ---- Types: cbody_type.c ---- */

typedef enum CbBasic {
    CB_VOID = 0, CB_BOOL, CB_CHAR, CB_UCHAR, CB_SHORT, CB_USHORT, CB_INT32, CB_UINT32, CB_LONG, CB_ULONG, CB_LLONG,
    CB_ULLONG, CB_INT128, CB_UINT128, CB_FLOAT32, CB_FLOAT64, CB_LDOUBLE, CB_ID, CB_CLASS, CB_VOID_PTR, CB_BASIC_COUNT
} CbBasic;
const CbType *cb_basic(CbBasic b);                  /* CB_CLASS: what a pointer to an object points to */

const CbType *cb_pointer(CbParser *p, const CbType *to);
const CbType *cb_make_atomic(CbParser *p, const CbType *t);
const CbType *cb_non_atomic(CbParser *p, const CbType *t);
const CbType *cb_array(CbParser *p, const CbType *of, uint64_t count, bool incomplete);   /* NULL after a refusal */
/* NULL after a refusal. */
const CbType *cb_vector(CbParser *p, const CbType *of, uint32_t count, bool of_machine);
/* The same number of the same numbers. */
bool cb_same_lanes(const CbType *a, const CbType *b);
bool cb_same_type(const CbType *a, const CbType *b);
static inline bool cb_is_int(const CbType *t) { return t->kind == CB_T_INT || t->kind == CB_T_BOOL; }
static inline bool cb_is_number(const CbType *t) { return cb_is_int(t) || t->kind == CB_T_FLOAT; }
static inline bool cb_is_address(const CbType *t) { return t->kind == CB_T_POINTER || t->kind == CB_T_OBJECT; }
static inline bool cb_is_scalar(const CbType *t) { return cb_is_number(t) || cb_is_address(t); }
const CbType *cb_promote(const CbType *t);          /* what a small integer becomes in an expression */
const CbType *cb_common(const CbType *a, const CbType *b);    /* of two numbers */
/* Looks up the fields of a struct that was only named so far. False after a refusal. */
bool cb_complete(CbParser *p, const CbType *t);
bool cb_holds_object(const CbType *t);
/* The way to a field, through unnamed members. Returns the number of steps, 0: no such field. */
uint32_t cb_field_path(CbParser *p, const CbType *t, StrView name, uint32_t **steps);

/* ---- Names and declarations: cbody_type.c ---- */

const CbBind *cb_find(CbParser *p, StrView name, bool tag);     /* asks the importer; NULL: no such name, or a refusal */
const CbBind *cb_overloads(CbParser *p, StrView name);          /* NULL: no overloaded function has that name */
CbBind *cb_bind(CbParser *p, StrView name, bool tag, CbBindKind kind, const CbType *type);
static inline uint32_t cb_scope(const CbParser *p) { return p->undo.count; }
void cb_end_scope(CbParser *p, uint32_t scope);

typedef struct CbSpec {
    const CbType *type;
    bool is_typedef, is_static, is_extern, is_const, is_atomic, is_auto, overloaded;
    CbBridge bridge;
    bool bridged;
    uint32_t align;                      /* from an attribute; 0: none */
    bool packed;
} CbSpec;
typedef struct CbDeclarator {
    StrView name;                        /* empty: none */
    const CbType *type;
    const StrView *param_names;          /* of the outermost function type */
    uint32_t align;
    bool packed, is_const, overloaded;
} CbDeclarator;
bool cb_starts_type(CbParser *p);                   /* whether the token starts a declaration or type name */
bool cb_specifiers(CbParser *p, CbSpec *out);
bool cb_declarator(CbParser *p, const CbSpec *spec, CbDeclarator *out);
bool cb_attributes(CbParser *p, uint32_t *align, bool *packed, bool *overloaded);
const CbType *cb_type_name(CbParser *p, CbSpec *spec);        /* `const char *` as in a cast */
void cb_parser_init(CbParser *p, OneCx *cx, const Dcl *func);

#endif /* RAPIDC_ONE_CBODY_INT_H */
