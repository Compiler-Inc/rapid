/*
 * cbody.h: `static inline` functions of C headers (cbody_*.c). They have no symbol in any library, so an object that
 * calls one must contain it, as a hidden function. The importer hands over the text of the body; a small parser makes
 * the tree below; cbody_lower.c turns that into IR like any other function, called with C conventions.
 *
 * Whatever the parser does not know refuses the function that calls it (INLINE_C), with the construct as the reason:
 * blocks, assembler, goto, messages to Objective-C objects.
 *
 * Types are those of C, not the Swift types they are imported as. Those say too little: `size_t` is Swift.Int and yet
 * divides and compares without a sign, an array is a tuple, a union has no fields at one offset. The Swift types matter
 * at two places only, where the function is entered and left and where it calls another one; lowering reads them from the
 * signatures and passes every value through memory there.
 */
#ifndef RAPIDC_ONE_CBODY_H
#define RAPIDC_ONE_CBODY_H

#include "dcl.h"
#include "ir.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- C types. Not interned; a struct, union or enum is one record in a body. ---- */

typedef enum CbTypeKind {
    CB_T_VOID = 0,
    CB_T_BOOL,
    CB_T_INT,                            /* also enums, as their underlying type */
    CB_T_FLOAT,
    CB_T_POINTER,
    CB_T_OBJECT,                         /* a pointer to an Objective-C object, `id`, `Class`; counted under ARC */
    CB_T_ARRAY,
    CB_T_RECORD,
    CB_T_FUNC,
    CB_T_VECTOR                          /* `count` numbers `of`; three take the room of four */
} CbTypeKind;

typedef struct CbType CbType;
typedef struct CbField {
    StrView name;                        /* empty: an unnamed struct or union, whose fields are reached through it */
    const CbType *type;
    uint64_t offset;                     /* in bytes; of a bit-field: of the unit that is loaded */
    uint32_t bits, shift;                /* bits 0: no bit-field */
} CbField;
struct CbType {
    CbTypeKind kind;
    bool is_signed;                      /* INT */
    bool is_atomic;                      /* _Atomic(T) or _Atomic T */
    bool is_union, incomplete;           /* RECORD, ARRAY */
    bool variadic, no_prototype;         /* FUNC */
    bool of_machine;                     /* VECTOR: a type of the processor, which no single number becomes */
    uint8_t rank;                        /* INT: `long` and `long long` have one size and two ranks */
    uint32_t align;
    uint64_t size;
    const CbType *of;                    /* POINTER: to what; ARRAY, VECTOR: element; FUNC: result */
    uint64_t count;                      /* ARRAY, VECTOR */
    const CbField *fields; uint32_t field_count;
    const CbType *const *params; uint32_t param_count;
};

/* ---- The tree ----
 * Every conversion is a CAST, every array used as a pointer an ADDR, constants are folded. A node that names memory
 * (PARAM, LOCAL, GLOBAL, MEMBER of one, DEREF, INDEX, COMPOUND) stands for its value unless its parent wants the place:
 * kid 0 of ADDR, ASSIGN and MEMBER. */

typedef enum CbKind {
    CB_NONE = 0,
    /* expressions; `kids` are the operands */
    CB_INT, CB_FLOAT, CB_STRING,
    CB_PARAM, CB_LOCAL,                  /* `index` */
    CB_GLOBAL,                           /* `text`: its C name; a function or a variable. `decl`: as imported */
    CB_CALL,                             /* kid 0 is the function: CB_GLOBAL, or a pointer value. `index`: see CbBody */
    CB_MEMBER,                           /* kid 0: a place or value of a record; `index`: field */
    CB_DEREF, CB_INDEX, CB_ADDR,
    CB_UNARY, CB_BINARY,                 /* `op`: CbOp */
    CB_ASSIGN,                           /* place, value. `op` not NONE: `a op= b`, computed in the type `calc`, to
                                          * which kid 1 is converted already. `index` 1: gives the old value (`a++`) */
    CB_COND, CB_CAST, CB_SIZEOF,         /* SIZEOF is folded and never in a finished tree */
    CB_COMPOUND,                         /* `(T){ ... }` and initializers: one kid per field or element, in order; those
                                          * missing at the end are zero. Union: one kid, for field `op`. `index` as CALL */
    CB_ZERO,                             /* a field without a value */
    /* statements */
    CB_BLOCK, CB_DECL, CB_EXPR, CB_IF, CB_RETURN, CB_WHILE, CB_FOR, CB_DO, CB_BREAK, CB_CONTINUE,
    /* more expressions and statements */
    CB_BUILTIN,                          /* `text`: a function that the C compiler knows, "__builtin_clz" */
    CB_STMT_EXPR,                        /* `({ ... })`: kid 0 a BLOCK, whose last EXPR is the value */
    CB_SWITCH,                           /* value, body */
    CB_CASE,                             /* `number`; `op` 1: default. A label in front of the next statement */
    /* vectors. UNARY, BINARY, COMPOUND and BUILTIN of that type work lane by lane; a comparison gives 0 or -1 */
    CB_LANE,                             /* kid 0: a place or value; `index`: which number of it */
    CB_SHUFFLE,                          /* one or two kids of one type; `text`: a byte per lane, its place in kid 0 and
                                          * behind that in kid 1; 0xff: any value. A place if there is one kid that is */
    CB_SPLAT,                            /* a number, in every lane */
    CB_BITS,                             /* the same bits as another type; vector or number */
    CB_CONVERT                           /* element-wise conversion of a vector to another vector of the same count */
} CbKind;

typedef enum CbOp {
    CB_OP_NONE = 0,
    CB_OP_ADD, CB_OP_SUB, CB_OP_MUL, CB_OP_DIV, CB_OP_REM, CB_OP_AND, CB_OP_OR, CB_OP_XOR, CB_OP_SHL, CB_OP_SHR,
    CB_OP_EQ, CB_OP_NE, CB_OP_LT, CB_OP_LE, CB_OP_GT, CB_OP_GE,
    CB_OP_LAND, CB_OP_LOR, CB_OP_COMMA,
    CB_OP_NEG, CB_OP_NOT, CB_OP_LNOT      /* - ~ ! */
} CbOp;
/* A pointer plus or minus a number is ADD or SUB with the pointer as kid 0 and a 64-bit number, not yet multiplied, as
 * kid 1; the difference of two pointers is SUB with a signed 64-bit type. */

typedef enum CbBridge { CB_BRIDGE_NONE = 0, CB_BRIDGE_RETAINED, CB_BRIDGE_TRANSFER } CbBridge;   /* `op` of a CAST */

typedef struct CbNode CbNode;
struct CbNode {
    CbKind kind;
    int op;
    const CbType *type;
    const CbType *calc;                  /* ASSIGN */
    const Dcl *decl;
    uint32_t index;
    uint64_t number;                     /* INT: sign- or zero-extended to 64 bits; bits of a double for FLOAT */
    StrView text;                        /* STRING: the bytes, without the closing zero */
    CbNode *const *kids; uint32_t kid_count;
    uint32_t line;
};
/* DECL: `index` is the local, kid 0 its initial value or missing. IF: condition, then, else or missing. FOR: init,
 * condition, step, body; one that is missing is a BLOCK without kids. WHILE: condition, body. DO: body, condition.
 * `op` 1 of these and of a BLOCK: a CASE of a switch around it stands inside. */

static inline bool cb_nests(const CbNode *n) {
    return n->kind == CB_BLOCK || n->kind == CB_IF || n->kind == CB_WHILE || n->kind == CB_FOR || n->kind == CB_DO;
}

typedef struct CbBody {
    const Dcl *func;
    const CbType *type;                  /* FUNC */
    /* Variables first come, first served, and memory for each CALL and COMPOUND that gives a record or an object. */
    const CbType *const *locals; uint32_t local_count;
    CbNode *root;                        /* a BLOCK */
    bool has_loop;
    bool apart;                          /* products and sums are rounded one by one */
} CbBody;

/* The body of a declaration whose reach is DCL_INLINE_C. NULL after a refusal. */
const CbBody *cb_parse(OneCx *cx, const Dcl *func);
const CbBody *cb_parse_named(OneCx *cx, const Dcl *near, StrView name);
/* `f` has the signature of tl_sig_of for the foreign function. */
bool cb_lower(IrModule *m, IrFunc *f, const CbBody *body);

/* ---- What the importers provide (dcl_image.c, dcl_headers.c) ----
 * Names are C names, near the module of the declaration `near`. Text is what the preprocessor leaves, run with the flags
 * of the stock compiler's importer: ARC on, `__swift__` defined. It is one whole declaration, up to its `;` or closing
 * brace; line markers inside are allowed. An image has to keep the text of every inline function and of each name that
 * occurs in a text it keeps. */

typedef enum CbSpace { CB_ORDINARY = 0, CB_TAG } CbSpace;    /* CB_TAG: the name behind struct, union or enum */
typedef enum CbFloat { CB_FP_FUSED = 0, CB_FP_APART, CB_FP_OTHER } CbFloat;   /* what pragmas say about `a * b + c` */
typedef struct CbText {
    StrView text;                        /* a definition if there is one. A class: `@class X;` */
    uint32_t pack;                       /* the `#pragma pack` that is in force there; 0: none */
    CbFloat fp;                          /* and the state of floating point */
} CbText;
/* An empty name: `near` itself, a function. False: there is no such name. */
bool dcl_c_text(OneCx *cx, const Dcl *near, StrView name, CbSpace space, CbText *out);
/* The function or variable as imported, also one that Swift code may not use. NULL: it was not imported. */
const Dcl *dcl_c_decl(OneCx *cx, const Dcl *near, StrView name);
/* The functions that share the name because their parameters differ (`overloadable`): for each a name of its own, which
 * dcl_c_text and dcl_c_decl know. Returns their number; 0: there is no such name, or it is a common one. */
uint32_t dcl_c_overloads(OneCx *cx, const Dcl *near, StrView name, const StrView **names);
/* The same for a library of the image (dcl_c_library.c). */
bool dcl_library_c_text(OneCx *cx, const Dcl *near, StrView name, CbSpace space, CbText *out);
const Dcl *dcl_library_c_decl(OneCx *cx, const Dcl *near, StrView name);
/* Behind the type encoding at `p`. NULL: it is not understood. */
const char *dcl_skip_encoding(const char *p);
uint32_t dcl_library_c_overloads(OneCx *cx, StrView name, const StrView **names);

#ifdef __cplusplus
}
#endif

#endif /* RAPIDC_ONE_CBODY_H */
