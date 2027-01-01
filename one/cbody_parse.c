/*
 * cbody_parse.c: reads the text of an inline function: tokens, expressions, statements. Everything C does without saying
 * so is made explicit here, and constants are folded, since C allows them where a value has to be known.
 */
#include "cbody_int.h"
#include "c_fp.h"

#include <float.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* ---- Tokens ---- */

static bool name_char(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '$' ||
           (unsigned char)c >= 0x80;
}
static bool digit(char c) { return c >= '0' && c <= '9'; }

static uint32_t punct_length(const char *s, const char *end) {
    static const char three[] = "<<=>>=...", two[] = "->++--<<>><=>===!=&&||+=-=*=/=%=&=|=^=##";
    if (end - s >= 3) for (const char *t = three; *t; t += 3) if (memcmp(s, t, 3) == 0) return 3;
    if (end - s >= 2) for (const char *t = two; *t; t += 2) if (memcmp(s, t, 2) == 0) return 2;
    return 1;
}

static const char *number_end(const char *s, const char *end) {
    const char *start = s;
    bool hex = end - s > 1 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X');
    while (s < end && (name_char(*s) || *s == '.' ||
                       ((*s == '+' || *s == '-') && s > start && strchr(hex ? "pP" : "eE", s[-1])))) s++;
    return s;
}

/* Line markers and known pragmas only. A function has one contraction mode,
 * so only directives at the start of its body can change it. */
static bool body_line(StrView s, bool *apart, bool at_start) {
    static const char *const known[] = {
        "clang diagnostic", "GCC diagnostic", "clang assume_nonnull", "clang arc_cf_code_audited", "clang loop", "mark",
        "unused",
    };
    if (!sv_starts_with_cstr(s, "#pragma ")) return !sv_starts_with_cstr(s, "#pragma");
    s = sv_make(s.ptr + 8, s.len - 8);
    if (sv_starts_with_cstr(s, "clang fp ") || sv_starts_with_cstr(s, "STDC FP_CONTRACT ")) {
        const bool before = *apart;
        return c_fp_pragma(s, apart) && (at_start || *apart == before);
    }
    for (size_t i = 0; i < sizeof known / sizeof *known; i++) if (sv_starts_with_cstr(s, known[i])) return true;
    return false;
}

static const char *blanks(const char *s, const char *end, uint32_t *line, bool *bad_line, bool *apart, bool at_start) {
    bool line_start = true;
    for (; s < end; s++) {
        if (*s == '\n') { ++*line; line_start = true; }
        else if (*s == '#' && line_start) {
            const char *start = s;
            while (s + 1 < end && s[1] != '\n') s++;
            *bad_line |= !body_line(sv_make(start, (uint32_t)(s + 1 - start)), apart, at_start);
        }
        else if (*s != ' ' && *s != '\t' && *s != '\r' && *s != '\f' && *s != '\v') break;
    }
    return s;
}

/* Line markers are skipped; comments are gone already. */
static bool tokenize(CbParser *p, StrView text, const CbTok **out, bool *apart) {
    ONE_VEC(CbTok) toks = {0};
    const char *s = text.ptr, *end = text.ptr + text.len;
    uint32_t line = 1, body_start = 0;
    bool bad_line = false;
    for (;;) {
        s = blanks(s, end, &line, &bad_line, apart, body_start && body_start == toks.count);
        if (bad_line) return cb_no(p, ONE_WHY_UNSUPPORTED, "a pragma that may change the code");
        CbTok *t = ONE_PUSH(p->arena, &toks);
        t->line = line;
        if (s >= end) break;
        const char *start = s;
        if (digit(*s) || (*s == '.' && end - s > 1 && digit(s[1]))) {
            t->kind = CB_TOK_NUMBER;
            s = number_end(s, end);
        } else if (name_char(*s)) {
            t->kind = CB_TOK_NAME;
            while (s < end && name_char(*s)) s++;
        } else if (*s == '"' || *s == '\'') {
            t->kind = *s == '"' ? CB_TOK_STRING : CB_TOK_CHAR;
            char quote = *s++;
            while (s < end && *s != quote) s += *s == '\\' && end - s > 1 ? 2 : 1;
            if (s >= end) return cb_no(p, ONE_WHY_UNSUPPORTED, "a string without an end");
            s++;
        } else {
            t->kind = CB_TOK_PUNCT;
            s += punct_length(s, end);
            for (uint32_t i = 0; i < (uint32_t)(s - start); i++) t->punct |= (uint32_t)(unsigned char)start[i] << (8 * i);
        }
        if (!body_start && t->kind == CB_TOK_PUNCT && t->punct == '{') body_start = toks.count;
        t->text = sv_make(start, (uint32_t)(s - start));
    }
    *out = toks.items;
    return true;
}

bool cb_tokens(CbParser *p, StrView text, const CbTok **out) {
    bool apart = false;
    return tokenize(p, text, out, &apart);
}

void *cb_fail(CbParser *p, OneWhy why, const char *text) {
    if (!p->failed) one_refuse(p->cx, ONE_LOWER, why, ONE_CAP_INLINE_C, p->func->loc, "inline C function: %s", text);
    p->failed = true;
    return NULL;
}

bool cb_enter(CbParser *p) {
    return ++p->depth <= 1000 || cb_no(p, ONE_WHY_UNSUPPORTED, "code that is nested too deeply");
}

bool cb_accept(CbParser *p, uint32_t punct) {
    if (!cb_is(p, punct)) return false;
    cb_next(p);
    return true;
}

bool cb_expect(CbParser *p, uint32_t punct) {
    return cb_accept(p, punct) || cb_no(p, ONE_WHY_UNSUPPORTED, "code in a form that is not read");
}

bool cb_skip_parens(CbParser *p) {
    uint32_t depth = 0;
    do {
        if (cb_tok(p)->kind == CB_TOK_END) return cb_expect(p, ')');
        if (cb_is(p, '(')) depth++;
        if (cb_is(p, ')')) depth--;
        cb_next(p);
    } while (depth);
    return true;
}

/* ---- Nodes ---- */

static CbNode *node(CbParser *p, CbKind kind, const CbType *type, CbNode *const *kids, uint32_t count) {
    CbNode *n = ONE_NEW(p->arena, CbNode);
    n->kind = kind;
    n->type = type;
    n->line = cb_tok(p)->line;
    if (count) {
        CbNode **list = ONE_NEW_N(p->arena, CbNode *, count);
        memcpy(list, kids, count * sizeof *kids);
        n->kids = list;
        n->kid_count = count;
    }
    return n;
}
#define NODE(p, kind, type, ...) \
    node((p), (kind), (type), (CbNode *const[]){__VA_ARGS__}, sizeof((CbNode *const[]){__VA_ARGS__}) / sizeof(CbNode *))

static uint32_t new_local(CbParser *p, const CbType *type) {
    *ONE_PUSH(p->arena, &p->locals) = type;
    return p->locals.count - 1;
}

/* The number as a value of that type has it, extended to 64 bits. */
static uint64_t fit(const CbType *t, uint64_t v) {
    if (t->kind == CB_T_BOOL) return v != 0;
    if (t->size >= 8) return v;
    uint32_t unused = 64 - (uint32_t)t->size * 8;
    return t->is_signed ? (uint64_t)((int64_t)(v << unused) >> unused) : v << unused >> unused;
}

CbNode *cb_int_node(CbParser *p, const CbType *type, uint64_t value) {
    CbNode *n = node(p, CB_INT, type, NULL, 0);
    n->number = fit(type, value);
    return n;
}

static double number_of(const CbNode *n) {
    double d;
    memcpy(&d, &n->number, sizeof d);
    return d;
}

static uint16_t double_to_f16_bits(double d) {
    uint64_t u;
    memcpy(&u, &d, sizeof u);
    uint16_t sign = (uint16_t)((u >> 48) & 0x8000u);
    uint32_t exp = (uint32_t)((u >> 52) & 0x7ffu);
    uint64_t frac = u & ((UINT64_C(1) << 52) - 1u);
    if (exp == 0x7ffu)
        return (uint16_t)(sign | (frac ? 0x7e00u | (uint16_t)(frac >> 42) : 0x7c00u));
    if (exp == 0u) return sign;
    int e = (int)exp - 1023;
    if (e > 15) return (uint16_t)(sign | 0x7c00u);
    if (e >= -14) {
        uint32_t half_exp = (uint32_t)(e + 15);
        uint32_t mant = (uint32_t)(frac >> 42);
        uint64_t rem = frac & ((UINT64_C(1) << 42) - 1u);
        uint64_t half = UINT64_C(1) << 41;
        if (rem > half || (rem == half && (mant & 1u))) {
            if (++mant == 0x400u) {
                mant = 0u;
                if (++half_exp >= 31u) return (uint16_t)(sign | 0x7c00u);
            }
        }
        return (uint16_t)(sign | (half_exp << 10) | mant);
    }
    if (e >= -25) {
        uint32_t shift = (uint32_t)(28 - e);
        uint64_t sig = (UINT64_C(1) << 52) | frac;
        uint32_t mant = (uint32_t)(sig >> shift);
        uint64_t rem = sig & ((UINT64_C(1) << shift) - 1u);
        uint64_t half = UINT64_C(1) << (shift - 1u);
        if (rem > half || (rem == half && (mant & 1u))) mant++;
        return (uint16_t)(sign | mant);
    }
    return sign;
}

static double f16_bits_to_double(uint16_t h) {
    uint64_t sign = (uint64_t)(h >> 15) << 63;
    uint32_t exp = (h >> 10) & 0x1fu;
    uint32_t frac = h & 0x3ffu;
    uint64_t u;
    if (exp == 0u) {
        if (frac == 0u) {
            u = sign;
        } else {
            int e = -14;
            while ((frac & 0x400u) == 0u) { frac <<= 1; e--; }
            u = sign | ((uint64_t)(e + 1023) << 52) | ((uint64_t)(frac & 0x3ffu) << 42);
        }
    } else if (exp == 0x1fu) {
        u = sign | UINT64_C(0x7ff0000000000000) | ((uint64_t)frac << 42);
    } else {
        u = sign | ((uint64_t)(exp - 15u + 1023u) << 52) | ((uint64_t)frac << 42);
    }
    double d;
    memcpy(&d, &u, sizeof d);
    return d;
}

static CbNode *float_node(CbParser *p, const CbType *type, double value) {
    CbNode *n = node(p, CB_FLOAT, type, NULL, 0);
    if (type->size == 2) value = f16_bits_to_double(double_to_f16_bits(value));
    else if (type->size == 4) value = (float)value;
    memcpy(&n->number, &value, sizeof value);
    return n;
}

static bool is_constant(const CbNode *n) { return n->kind == CB_INT || n->kind == CB_FLOAT; }
static bool is_null(const CbNode *n) {
    return n->kind == CB_INT && n->number == 0 && (cb_is_int(n->type) || n->type->kind == CB_T_POINTER);
}
static bool is_true(const CbNode *n) { return n->kind == CB_INT ? n->number != 0 : number_of(n) != 0; }

static bool is_place(const CbNode *n) {
    switch (n->kind) {
    case CB_PARAM: case CB_LOCAL: case CB_GLOBAL: case CB_DEREF: case CB_INDEX: case CB_COMPOUND: case CB_STRING:
        return true;
    case CB_MEMBER: case CB_LANE: return is_place(n->kids[0]);
    case CB_SHUFFLE: return n->kid_count == 1 && is_place(n->kids[0]);
    default: return false;
    }
}

static CbNode *cast(CbParser *p, const CbType *to, CbNode *n);
static CbNode *address_of(CbParser *p, CbNode *a);
static CbNode *builtin_node(CbParser *p, const char *name, const CbType *type, CbNode *const *args, uint32_t count);

/* The type that a value counts with. A bit-field of up to 32 bits is an `int` if that holds its values, whatever type it
 * is declared with; so is an assignment to it. */
static const CbType *counts_as(const CbNode *n) {
    const CbNode *m = n;
    while ((m->kind == CB_ASSIGN && !m->index) || (m->kind == CB_BINARY && m->op == CB_OP_COMMA))
        m = m->kids[m->kind == CB_ASSIGN ? 0 : 1];
    if (m->kind != CB_MEMBER || m->type->kind != CB_T_INT) return n->type;
    uint32_t bits = m->kids[0]->type->fields[m->index].bits;
    if (!bits || bits > 32) return n->type;
    return cb_basic(bits == 32 && !m->type->is_signed ? CB_UINT32 : CB_INT32);
}

static CbNode *c11_atomic_load_node(CbParser *p, CbNode *addr, const CbType *plain, CbNode *order) {
    if (!addr || !plain || !order) return NULL;
    if (plain->kind == CB_T_OBJECT || (!cb_is_scalar(plain) && plain->kind != CB_T_RECORD))
        return CB_UNSUPPORTED(p, "an atomic operation on this type");
    if (plain->size != 1 && plain->size != 2 && plain->size != 4 && plain->size != 8 && plain->size != 16)
        return CB_UNSUPPORTED(p, "an atomic type of unusual size");
    CbNode *args[2] = {addr, order};
    CbNode *n = builtin_node(p, "c11_atomic_load", plain, args, 2);
    n->index = plain->kind == CB_T_RECORD ? new_local(p, plain) : UINT32_MAX;
    return n;
}

/* An array or a function used as a value is a pointer. A constant variable is its value, as for the stock compiler, which
 * rounds a sum with a product of two of them twice. */
static CbNode *value_of(CbParser *p, CbNode *n) {
    if (n->kind == CB_ASSIGN && n->kids[0]->kind == CB_SHUFFLE) return CB_UNSUPPORTED(p, "the value of an assignment to a part of a vector");
    if (n->kind == CB_LOCAL && n->kid_count) return n->kids[0];
    if (n->type->is_atomic) {
        const CbType *plain = cb_non_atomic(p, n->type);
        CbNode *addr = address_of(p, n);
        return c11_atomic_load_node(p, addr, plain, cb_int_node(p, cb_basic(CB_INT32), 5));
    }
    if (n->type->kind == CB_T_INT) return cast(p, counts_as(n), n);
    if (n->type->kind == CB_T_FUNC) return NODE(p, CB_ADDR, cb_pointer(p, n->type), n);
    if (n->type->kind != CB_T_ARRAY) return n;
    return NODE(p, CB_ADDR, cb_pointer(p, n->type->of), n);
}

/* ---- Conversions ---- */

static CbNode *fold_cast(CbParser *p, const CbType *to, const CbNode *n) {
    if (to->kind == CB_T_FLOAT) {
        if (n->kind == CB_FLOAT) return float_node(p, to, number_of(n));
        bool negative = n->type->is_signed;
        if (to->size == 4)                             /* one rounding, not two */
            return float_node(p, to, negative ? (double)(float)(int64_t)n->number : (double)(float)n->number);
        return float_node(p, to, negative ? (double)(int64_t)n->number : (double)n->number);
    }
    if (n->kind == CB_INT) return cb_int_node(p, to, n->number);
    double d = trunc(number_of(n));
    if (to->kind == CB_T_BOOL) return cb_int_node(p, to, number_of(n) != 0);
    double top = ldexp(1, (int)to->size * 8 - to->is_signed), bottom = to->is_signed ? -top : 0;
    if (!(d >= bottom && d < top)) return CB_UNSUPPORTED(p, "a constant that its type cannot hold");
    return cb_int_node(p, to, to->is_signed ? (uint64_t)(int64_t)d : (uint64_t)d);
}

/* The same bits as another type of that size. */
static CbNode *bits(CbParser *p, const CbType *to, CbNode *n) {
    while (n->kind == CB_BITS) n = n->kids[0];
    const CbType *const both[2] = {to, n->type};
    uint64_t size[2];
    for (int i = 0; i < 2; i++) {
        const bool vector = both[i]->kind == CB_T_VECTOR;
        if (!vector && !cb_is_number(both[i])) return CB_UNSUPPORTED(p, "a cast of bits between types that do not fit");
        size[i] = vector ? both[i]->count * both[i]->of->size : both[i]->size;
    }
    if (size[0] != size[1]) return CB_UNSUPPORTED(p, "a cast of bits between types that do not fit");
    if (cb_same_lanes(to, n->type)) return n;
    return cb_is_int(to) && cb_is_int(n->type) ? cast(p, to, n) : NODE(p, CB_BITS, to, n);
}

static CbNode *vector_cast(CbParser *p, const CbType *to, CbNode *n) {
    if (cb_same_lanes(to, n->type)) return n;
    if (to->kind != CB_T_VECTOR) return CB_UNSUPPORTED(p, "a vector used as a single value");
    if (n->type->kind == CB_T_VECTOR) return bits(p, to, n);
    if (to->of_machine || !cb_is_number(n->type)) return CB_UNSUPPORTED(p, "a single value used as a vector");
    return (n = cast(p, to->of, n)) ? NODE(p, CB_SPLAT, to, n) : NULL;
}

/* Any conversion that a cast may do. `n` is a value. */
static CbNode *cast(CbParser *p, const CbType *to, CbNode *n) {
    if (to->is_atomic) to = cb_non_atomic(p, to);
    const CbType *from = n->type;
    if (from == to) return n;
    if (to->kind == CB_T_VOID) return NODE(p, CB_CAST, to, n);
    if (to->kind == CB_T_VECTOR || from->kind == CB_T_VECTOR) return vector_cast(p, to, n);
    if (cb_is_number(to) && is_constant(n) && cb_is_number(from)) return fold_cast(p, to, n);
    bool ok = false;
    if (cb_is_number(to)) ok = cb_is_number(from) || (cb_is_address(from) && cb_is_int(to));
    if (cb_is_address(to)) ok = cb_is_int(from) || cb_is_address(from);
    if (to->kind == CB_T_RECORD) {
        if (!cb_complete(p, to) || !cb_complete(p, from)) return NULL;
        ok = from->kind == CB_T_RECORD && from->size == to->size && from->fields == to->fields;
    }
    if (!ok) return CB_UNSUPPORTED(p, "a conversion between types that do not fit");
    if (cb_is_address(to) && n->kind == CB_INT) return cb_int_node(p, to, n->number);
    if (cb_is_address(from) && n->kind == CB_INT) return cb_int_node(p, to, n->number);
    return NODE(p, CB_CAST, to, n);
}

/* What an assignment, an argument or a return does. Only what a C compiler accepts at least with a warning. */
static CbNode *convert(CbParser *p, const CbType *to, CbNode *n) {
    if (!n || !(n = value_of(p, n))) return NULL;
    const CbType *from = n->type;
    if ((cb_is_address(to) && cb_is_int(from) && !is_null(n)) ||
        (cb_is_address(from) && cb_is_int(to) && to->kind != CB_T_BOOL))
        return CB_UNSUPPORTED(p, "a number used as a pointer without a cast");
    /* Under ARC that would need a bridge cast, except for the types that carry one in their declaration. */
    if (to->kind == CB_T_OBJECT && from->kind == CB_T_POINTER && !is_null(n))
        return CB_UNSUPPORTED(p, "a pointer used as an object without a cast");
    return cast(p, to, n);
}

/* ---- Operators ---- */

static uint64_t fold_int(CbOp op, const CbType *t, uint64_t a, uint64_t b) {
    int64_t x = (int64_t)a, y = (int64_t)b;
    uint32_t mask = (uint32_t)t->size * 8 - 1;
    switch (op) {
    case CB_OP_ADD: return a + b;
    case CB_OP_SUB: return a - b;
    case CB_OP_MUL: return a * b;
    case CB_OP_DIV: return t->is_signed ? (y == -1 ? 0 - a : (uint64_t)(x / y)) : a / b;
    case CB_OP_REM: return t->is_signed ? (y == -1 ? 0 : (uint64_t)(x % y)) : a % b;
    case CB_OP_AND: return a & b;
    case CB_OP_OR: return a | b;
    case CB_OP_XOR: return a ^ b;
    case CB_OP_SHL: return a << (b & mask);
    case CB_OP_SHR: return t->is_signed ? (uint64_t)(x >> (b & mask)) : a >> (b & mask);
    case CB_OP_EQ: return a == b;
    case CB_OP_NE: return a != b;
    case CB_OP_LT: return t->is_signed ? x < y : a < b;
    case CB_OP_LE: return t->is_signed ? x <= y : a <= b;
    case CB_OP_GT: return t->is_signed ? x > y : a > b;
    default: return t->is_signed ? x >= y : a >= b;
    }
}

static bool is_comparison(CbOp op) { return op >= CB_OP_EQ && op <= CB_OP_GE; }

static CbNode *fold_float(CbParser *p, CbOp op, const CbType *t, double a, double b) {
    float x = (float)a, y = (float)b;
    bool f = t->size == 4;
    const CbType *yes_no = cb_basic(CB_INT32);
    switch (op) {
    case CB_OP_ADD: return float_node(p, t, f ? (double)(x + y) : a + b);
    case CB_OP_SUB: return float_node(p, t, f ? (double)(x - y) : a - b);
    case CB_OP_MUL: return float_node(p, t, f ? (double)(x * y) : a * b);
    case CB_OP_DIV: return float_node(p, t, f ? (double)(x / y) : a / b);
    case CB_OP_EQ: return cb_int_node(p, yes_no, a == b);
    case CB_OP_NE: return cb_int_node(p, yes_no, a != b);
    case CB_OP_LT: return cb_int_node(p, yes_no, a < b);
    case CB_OP_LE: return cb_int_node(p, yes_no, a <= b);
    case CB_OP_GT: return cb_int_node(p, yes_no, a > b);
    default: return cb_int_node(p, yes_no, a >= b);
    }
}

static CbNode *op_node(CbParser *p, CbOp op, const CbType *type, CbNode *a, CbNode *b) {
    CbNode *n = NODE(p, CB_BINARY, type, a, b);
    n->op = op;
    return n;
}

/* What can be scaled when a number is added to a pointer. */
static bool has_stride(CbParser *p, const CbType *pointer) {
    return cb_complete(p, pointer->of);
}

static CbNode *as_offset(CbParser *p, CbNode *n) {
    return cast(p, cb_basic(n->type->is_signed ? CB_LONG : CB_ULONG), cast(p, cb_promote(n->type), n));
}

static CbNode *pointer_sum(CbParser *p, CbOp op, CbNode *a, CbNode *b) {
    if (op == CB_OP_ADD && cb_is_int(a->type)) { CbNode *t = a; a = b; b = t; }
    if (a->type->kind != CB_T_POINTER || !has_stride(p, a->type))
        return CB_UNSUPPORTED(p, "arithmetic on something that is no number");
    if (cb_is_int(b->type)) return op_node(p, op, a->type, a, as_offset(p, b));
    if (op != CB_OP_SUB || b->type->kind != CB_T_POINTER || !has_stride(p, b->type) || !a->type->of->size ||
        a->type->of->size != b->type->of->size) return CB_UNSUPPORTED(p, "arithmetic on two pointers");
    return op_node(p, op, cb_basic(CB_LONG), a, b);
}

static CbNode *compare_pointers(CbParser *p, CbOp op, CbNode *a, CbNode *b) {
    if (!(cb_is_address(a->type) || is_null(a)) || !(cb_is_address(b->type) || is_null(b)))
        return CB_UNSUPPORTED(p, "a pointer compared with a number");
    const CbType *t = cb_basic(CB_VOID_PTR);
    if (!(a = cast(p, t, a)) || !(b = cast(p, t, b))) return NULL;
    return op_node(p, op, cb_basic(CB_INT32), a, b);
}

static bool only_ints(CbOp op) { return op >= CB_OP_REM && op <= CB_OP_SHR; }

/* An operator with a vector: a single number is that number in every lane. Small numbers stay small. */
static CbNode *vector_binary(CbParser *p, CbOp op, CbNode *a, CbNode *b) {
    const bool single = b->type->kind != CB_T_VECTOR;
    const CbType *t = a->type->kind == CB_T_VECTOR && (single || !a->type->of_machine) ? a->type : b->type;
    if (op == CB_OP_LAND || op == CB_OP_LOR) return CB_UNSUPPORTED(p, "a condition that is a vector");
    if (a->type->kind == b->type->kind && !cb_same_lanes(a->type, b->type)) return CB_UNSUPPORTED(p, "an operator on two kinds of vectors");
    if (only_ints(op) && t->of->kind == CB_T_FLOAT) return CB_UNSUPPORTED(p, "this operator on a floating point number");
    if (!(a = cast(p, t, a)) || !(b = cast(p, t, b))) return NULL;
    if (!is_comparison(op)) return op_node(p, op, t, a, b);
    const uint64_t size = t->of->size;
    const CbType *yes_no = cb_basic(size == 1 ? CB_CHAR : size == 2 ? CB_SHORT : size == 4 ? CB_INT32 : CB_LONG);
    return (yes_no = cb_vector(p, yes_no, (uint32_t)t->count, false)) ? op_node(p, op, yes_no, a, b) : NULL;
}

static CbNode *binary(CbParser *p, CbOp op, CbNode *a, CbNode *b) {
    if (!a || !b || !(a = value_of(p, a)) || !(b = value_of(p, b))) return NULL;
    const CbType *yes_no = cb_basic(CB_INT32);
    if (op == CB_OP_COMMA) return op_node(p, op, b->type, a, b);
    if (a->type->kind == CB_T_VECTOR || b->type->kind == CB_T_VECTOR) return vector_binary(p, op, a, b);
    if (!cb_is_scalar(a->type) || !cb_is_scalar(b->type)) return CB_UNSUPPORTED(p, "an operator on a struct");
    if (op == CB_OP_LAND || op == CB_OP_LOR) {
        bool stops = op == CB_OP_LOR;
        if (is_constant(a) && is_true(a) == stops) return cb_int_node(p, yes_no, stops);
        if (is_constant(a) && is_constant(b)) return cb_int_node(p, yes_no, is_true(b));
        return op_node(p, op, yes_no, a, b);
    }
    if (cb_is_address(a->type) || cb_is_address(b->type)) {
        if (is_comparison(op)) return compare_pointers(p, op, a, b);
        if (op == CB_OP_ADD || op == CB_OP_SUB) return pointer_sum(p, op, a, b);
        return CB_UNSUPPORTED(p, "this operator on a pointer");
    }
    bool shift = op == CB_OP_SHL || op == CB_OP_SHR;
    const CbType *t = shift ? cb_promote(a->type) : cb_common(a->type, b->type);
    if (only_ints(op) && !(cb_is_int(a->type) && cb_is_int(b->type)))
        return CB_UNSUPPORTED(p, "this operator on a floating point number");
    a = cast(p, t, a);
    b = cast(p, t, b);                                 /* a shift count too: the machine takes it in that width */
    if (!a || !b) return NULL;
    if (is_constant(a) && is_constant(b)) {
        if (t->kind == CB_T_FLOAT) return fold_float(p, op, t, number_of(a), number_of(b));
        bool divides = op == CB_OP_DIV || op == CB_OP_REM;
        if (!(divides && b->number == 0)) return cb_int_node(p, is_comparison(op) ? yes_no : t, fold_int(op, t, a->number, b->number));
    }
    return op_node(p, op, is_comparison(op) ? yes_no : t, a, b);
}

static CbNode *unary(CbParser *p, CbOp op, CbNode *a) {
    if (!a || !(a = value_of(p, a))) return NULL;
    if (a->type->kind == CB_T_VECTOR && op != CB_OP_LNOT && !(op == CB_OP_NOT && a->type->of->kind == CB_T_FLOAT)) {
        CbNode *n = NODE(p, CB_UNARY, a->type, a);
        n->op = op;
        return n;
    }
    if (!cb_is_scalar(a->type) || (op != CB_OP_LNOT && !cb_is_number(a->type)) ||
        (op == CB_OP_NOT && !cb_is_int(a->type))) return CB_UNSUPPORTED(p, "this operator on such a value");
    if (op == CB_OP_LNOT && is_constant(a)) return cb_int_node(p, cb_basic(CB_INT32), !is_true(a));
    if (op != CB_OP_LNOT) a = cast(p, cb_promote(a->type), a);
    if (a->kind == CB_FLOAT) return float_node(p, a->type, -number_of(a));
    if (a->kind == CB_INT && op != CB_OP_LNOT)
        return cb_int_node(p, a->type, op == CB_OP_NEG ? 0 - a->number : ~a->number);
    CbNode *n = NODE(p, CB_UNARY, op == CB_OP_LNOT ? cb_basic(CB_INT32) : a->type, a);
    n->op = op;
    return n;
}

static CbNode *address_of(CbParser *p, CbNode *a) {
    if (!a) return NULL;
    if (a->kind == CB_MEMBER && a->kids[0]->type->fields[a->index].bits)
        return CB_UNSUPPORTED(p, "the address of a bit-field");
    if (a->type->kind != CB_T_FUNC && !is_place(a)) return CB_UNSUPPORTED(p, "the address of a value");
    if (a->kind == CB_LANE || a->kind == CB_SHUFFLE) return CB_UNSUPPORTED(p, "the address of a part of a vector");
    if (a->kind == CB_DEREF) return cast(p, cb_pointer(p, a->type), a->kids[0]);
    return NODE(p, CB_ADDR, cb_pointer(p, a->type), a);
}

static CbNode *deref(CbParser *p, CbNode *a) {
    if (!a || !(a = value_of(p, a))) return NULL;
    if (a->type->kind != CB_T_POINTER) return CB_UNSUPPORTED(p, "a value that is used as a pointer");
    if (a->type->of->kind == CB_T_FUNC && a->kind == CB_ADDR) return a->kids[0];
    if (a->type->of->kind == CB_T_VOID) return CB_UNSUPPORTED(p, "a value of an unknown type behind a pointer");
    if (!cb_complete(p, a->type->of)) return NULL;
    if (a->kind == CB_ADDR && a->kids[0]->type->kind != CB_T_ARRAY) return a->kids[0];
    return NODE(p, CB_DEREF, a->type->of, a);
}

/* `lanes`: a byte for each. Of a kid that is such a choice itself the numbers are taken directly. */
static CbNode *shuffle(CbParser *p, const CbType *type, CbNode *const *kids, uint32_t kid_count, unsigned char *lanes, uint32_t count) {
    CbNode *a = kids[0];
    if (a->kind == CB_SHUFFLE && kid_count == 1) {
        for (uint32_t i = 0; i < count; i++) if (lanes[i] != 0xff) lanes[i] = (unsigned char)a->text.ptr[lanes[i]];
        kids = a->kids;
        kid_count = a->kid_count;
    }
    CbNode *n = node(p, CB_SHUFFLE, type, kids, kid_count);
    n->text = sv_make(arena_copy_bytes(p->arena, (const char *)lanes, count), count);
    return n;
}

static CbNode *lane(CbParser *p, CbNode *a, uint32_t at) {
    if (a->kind == CB_SHUFFLE) {
        const uint32_t from = (unsigned char)a->text.ptr[at], half = (uint32_t)a->kids[0]->type->count;
        if (from == 0xff) return CB_UNSUPPORTED(p, "a part of a vector that has no value");
        at = from % half;
        a = a->kids[from / half];
    }
    CbNode *n = NODE(p, CB_LANE, a->type->of, a);
    n->index = at;
    return n;
}

/* `v.x`, `v.zxy`, `v.lo`. *count: 0, and no refusal, if the name says nothing of the kind. */
static uint32_t lanes_named(const CbType *t, StrView name, unsigned char *lanes) {
    static const char *const sets[] = {"xyzw", "rgba", "0123456789abcdef", "0123456789ABCDEF"};
    static const struct { const char *name; uint32_t start, step; } halves[] = {{"lo", 0, 1}, {"hi", 1, 1}, {"even", 0, 2}, {"odd", 1, 2}};
    const uint32_t all = (uint32_t)t->count;
    for (uint32_t h = 0; h < 4; h++) {
        if (!sv_eq_cstr(name, halves[h].name)) continue;
        if (all % 2) return 0;
        const uint32_t first = halves[h].step == 1 ? halves[h].start * all / 2 : halves[h].start;
        for (uint32_t i = 0; i < all / 2; i++) lanes[i] = (unsigned char)(first + i * halves[h].step);
        return all / 2;
    }
    const bool numbers = name.len > 1 && (name.ptr[0] | 32) == 's';
    if (numbers) name = sv_make(name.ptr + 1, name.len - 1);
    if (name.len > 16) return 0;
    for (uint32_t set = numbers ? 2 : 0; set < (numbers ? 4u : 2u); set++) {
        uint32_t i = 0;
        for (; i < name.len; i++) {
            const char *at = strchr(sets[set], name.ptr[i]);
            if (!at || (uint32_t)(at - sets[set]) >= all) break;
            lanes[i] = (unsigned char)(at - sets[set]);
        }
        if (i == name.len) return i;
    }
    return 0;
}

static CbNode *swizzle(CbParser *p, CbNode *a, StrView name) {
    unsigned char lanes[64];
    const uint32_t count = lanes_named(a->type, name, lanes);
    if (!count) return CB_UNSUPPORTED(p, "a part of a vector in a form that is not read");
    if (count == 1) return lane(p, a, lanes[0]);
    const CbType *t = cb_vector(p, a->type->of, count, false);
    return t ? shuffle(p, t, &a, 1, lanes, count) : NULL;
}

static CbNode *indexed_vector(CbParser *p, CbNode *a, CbNode *i) {
    if (!cb_is_int(i->type)) return CB_UNSUPPORTED(p, "an index into no array");
    if (i->kind == CB_INT) return i->number < a->type->count ? lane(p, a, (uint32_t)i->number) : CB_UNSUPPORTED(p, "an index beyond a vector");
    return NODE(p, CB_INDEX, a->type->of, NODE(p, CB_ADDR, cb_pointer(p, a->type->of), a), as_offset(p, i));
}

static CbNode *indexed(CbParser *p, CbNode *a, CbNode *i) {
    if (!a || !i || !(a = value_of(p, a)) || !(i = value_of(p, i))) return NULL;
    if (a->type->kind == CB_T_VECTOR) return indexed_vector(p, a, i);
    if (cb_is_int(a->type)) { CbNode *t = a; a = i; i = t; }
    if (a->type->kind != CB_T_POINTER || !cb_is_int(i->type)) return CB_UNSUPPORTED(p, "an index into no array");
    if (a->type->of->kind == CB_T_VOID || a->type->of->kind == CB_T_FUNC || !has_stride(p, a->type))
        return CB_UNSUPPORTED(p, "an index into values of an unknown type");
    return NODE(p, CB_INDEX, a->type->of, a, as_offset(p, i));
}

static CbNode *member(CbParser *p, CbNode *a, StrView name) {
    if (!a || !cb_complete(p, a->type)) return NULL;
    if (a->type->kind == CB_T_VECTOR) return swizzle(p, a, name);
    if (a->type->kind != CB_T_RECORD) return CB_UNSUPPORTED(p, "a property of an object");
    uint32_t *steps, count = cb_field_path(p, a->type, name, &steps);
    if (!count) return CB_UNKNOWN(p, "a field that its struct does not have");
    for (uint32_t i = 0; i < count; i++) {
        a = NODE(p, CB_MEMBER, a->type->fields[steps[i]].type, a);
        a->index = steps[i];
    }
    return a;
}

/* Whether reading it twice is the same as reading it once. */
static bool is_steady(const CbNode *n) {
    switch (n->kind) {
    case CB_PARAM: case CB_LOCAL: case CB_GLOBAL: case CB_INT: return true;
    case CB_MEMBER: case CB_INDEX: case CB_DEREF: case CB_ADDR: case CB_CAST: case CB_LANE: case CB_SHUFFLE: case CB_BINARY: case CB_UNARY:
        for (uint32_t i = 0; i < n->kid_count; i++) if (!is_steady(n->kids[i])) return false;
        return true;
    default: return false;
    }
}

/* `a = b`, or with an operator `a op= b`. */
static CbNode *assign(CbParser *p, CbOp op, CbNode *a, CbNode *b, bool old_value) {
    if (!a || !b) return NULL;
    if (!is_place(a) || a->type->kind == CB_T_ARRAY || a->type->kind == CB_T_FUNC)
        return CB_UNSUPPORTED(p, "an assignment to something that is no variable");
    const CbType *plain = a->type->is_atomic ? cb_non_atomic(p, a->type) : a->type;
    if (a->type->is_atomic) {
        if (plain->kind == CB_T_OBJECT || (!cb_is_scalar(plain) && plain->kind != CB_T_RECORD))
            return CB_UNSUPPORTED(p, "an atomic operation on this type");
        if (plain->size != 1 && plain->size != 2 && plain->size != 4 && plain->size != 8 && plain->size != 16)
            return CB_UNSUPPORTED(p, "an atomic type of unusual size");
        if (op != CB_OP_NONE) {
            const bool ptr_ok = plain->kind == CB_T_POINTER && (op == CB_OP_ADD || op == CB_OP_SUB);
            const bool bool_ok = plain->kind == CB_T_BOOL && (op == CB_OP_AND || op == CB_OP_OR || op == CB_OP_XOR);
            const bool int_ok = plain->kind == CB_T_INT && (op == CB_OP_ADD || op == CB_OP_SUB || op == CB_OP_AND ||
                                                            op == CB_OP_OR || op == CB_OP_XOR);
            if (!ptr_ok && !bool_ok && !int_ok)
                return CB_UNSUPPORTED(p, "this compound assignment on an atomic type");
        }
    }
    const CbType *calc = NULL;
    if (op != CB_OP_NONE && plain->kind == CB_T_VECTOR) {
        if (!is_steady(a)) return CB_UNSUPPORTED(p, "an operator that changes a vector in a place that is computed");
        if (!(b = binary(p, op, a, b))) return NULL;
        op = CB_OP_NONE;
    }
    if (op == CB_OP_NONE) {
        b = convert(p, plain, b);
    } else {
        if (!(b = value_of(p, b))) return NULL;
        if (plain->kind == CB_T_POINTER) {
            if ((op != CB_OP_ADD && op != CB_OP_SUB) || !cb_is_int(b->type) || !has_stride(p, plain))
                return CB_UNSUPPORTED(p, "this operator on a pointer");
            calc = plain;
            b = as_offset(p, b);
        } else {
            if (!cb_is_number(plain) || !cb_is_number(b->type)) return CB_UNSUPPORTED(p, "an operator on a struct");
            bool shift = op == CB_OP_SHL || op == CB_OP_SHR;
            calc = a->type->is_atomic ? plain : shift ? cb_promote(counts_as(a)) : cb_common(counts_as(a), b->type);
            if (calc->kind == CB_T_FLOAT && op > CB_OP_DIV) return CB_UNSUPPORTED(p, "this operator on a floating point number");
            b = cast(p, calc, b);
        }
    }
    if (!b) return NULL;
    CbNode *n = NODE(p, CB_ASSIGN, plain, a, b);
    n->op = op;
    n->calc = calc;
    n->index = old_value;
    return n;
}

static CbNode *conditional(CbParser *p, CbNode *c, CbNode *a, CbNode *b) {
    if (!c || !a || !b || !(c = value_of(p, c)) || !(a = value_of(p, a)) || !(b = value_of(p, b))) return NULL;
    if (!cb_is_scalar(c->type)) return CB_UNSUPPORTED(p, "a condition that is no number");
    const CbType *t = a->type;
    if (cb_is_number(a->type) && cb_is_number(b->type)) t = cb_common(a->type, b->type);
    else if (a->type->kind == CB_T_VOID || b->type->kind == CB_T_VOID) t = cb_basic(CB_VOID);
    else if (b->type->kind == CB_T_VECTOR) t = b->type;
    else if (is_null(a) || (b->type->kind == CB_T_POINTER && b->type->of->kind == CB_T_VOID && !is_null(b))) t = b->type;
    if (!(a = cast(p, t, a)) || !(b = cast(p, t, b))) return NULL;
    if (is_constant(c)) return is_true(c) ? a : b;
    return NODE(p, CB_COND, t, c, a, b);
}

/* ---- Literals ---- */

static bool parse_hex_f16(const char *s, const char *end, uint16_t *out) {
    uint64_t sig = 0;
    int64_t bit_exp = 0;
    bool seen_dot = false, has_digits = false, sticky = false;
    while (s < end && (*s | 32) != 'p') {
        char c = *s++;
        if (c == '.') {
            if (seen_dot) return false;
            seen_dot = true;
            continue;
        }
        uint32_t d;
        if (c >= '0' && c <= '9') d = (uint32_t)(c - '0');
        else if ((c | 32) >= 'a' && (c | 32) <= 'f') d = (uint32_t)((c | 32) - 'a' + 10);
        else return false;
        has_digits = true;
        if (sig == 0) {
            if (d == 0) {
                if (seen_dot) bit_exp -= 4;
            } else {
                sig = d;
                if (seen_dot) bit_exp -= 4;
            }
        } else if (sig < (UINT64_C(1) << 56)) {
            sig = (sig << 4) | d;
            if (seen_dot) bit_exp -= 4;
        } else {
            if (d != 0) sticky = true;
            if (!seen_dot) bit_exp += 4;
        }
    }
    if (!has_digits) return false;
    int64_t pexp = 0;
    if (s < end) {
        s++;
        bool neg = false;
        if (s < end && (*s == '+' || *s == '-')) neg = *s++ == '-';
        if (s >= end || !digit(*s)) return false;
        while (s < end) {
            if (!digit(*s)) return false;
            if (pexp < 10000000) pexp = pexp * 10 + (*s - '0');
            s++;
        }
        if (neg) pexp = -pexp;
    }
    if (sig == 0) {
        *out = 0u;
        return true;
    }
    int msb = 63 - __builtin_clzll(sig);
    int64_t total_exp = bit_exp + pexp;
    int64_t lead_e = (int64_t)msb + total_exp;
    if (lead_e > 15) { *out = 0x7c00u; return true; }
    if (lead_e < -25) { *out = 0x0000u; return true; }
    int shift = lead_e >= -14 ? msb - 10 : (int)(-24 - total_exp);
    uint32_t mant;
    bool round_up = false;
    if (shift <= 0) {
        mant = (uint32_t)(sig << (-shift));
    } else {
        mant = (uint32_t)(sig >> shift);
        uint64_t rem = sig & ((UINT64_C(1) << shift) - 1u);
        uint64_t half = UINT64_C(1) << (shift - 1);
        round_up = (rem > half) || (rem == half && (sticky || (mant & 1u)));
    }
    if (lead_e >= -14) {
        uint32_t half_exp = (uint32_t)(lead_e + 15);
        mant &= 0x3ffu;
        if (round_up && ++mant == 0x400u) {
            mant = 0u;
            if (++half_exp >= 31u) { *out = 0x7c00u; return true; }
        }
        *out = (uint16_t)((half_exp << 10) | mant);
    } else {
        if (round_up) mant++;
        *out = (uint16_t)mant;
    }
    return true;
}

static bool f16_midpoint_of(double d, uint32_t *odd_out, int *exp2_out) {
    uint64_t u;
    memcpy(&u, &d, sizeof u);
    uint32_t exp = (uint32_t)((u >> 52) & 0x7ffu);
    uint64_t frac = u & ((UINT64_C(1) << 52) - 1u);
    if (exp == 0u || exp == 0x7ffu) return false;
    int e = (int)exp - 1023;
    if (e > 15 || e < -25) return false;
    if (e >= -14) {
        if ((frac & ((UINT64_C(1) << 42) - 1u)) != (UINT64_C(1) << 41)) return false;
        *odd_out = (uint32_t)(((UINT64_C(1) << 52) | frac) >> 41);
        *exp2_out = e - 11;
        return true;
    }
    uint32_t shift = (uint32_t)(28 - e);
    uint64_t sig = (UINT64_C(1) << 52) | frac;
    if ((sig & ((UINT64_C(1) << shift) - 1u)) != (UINT64_C(1) << (shift - 1u))) return false;
    *odd_out = (uint32_t)(sig >> (shift - 1u));
    *exp2_out = -25;
    return true;
}

/* Compares non-negative decimal literal [s, end) against exact odd * 2^exp2 (exp2 in [-25, 4]). */
static int cmp_dec_midpoint(const char *s, const char *end, uint32_t odd, int exp2) {
    uint64_t hi = 0, lo = odd;
    int target_exp = 0;
    if (exp2 >= 0) {
        lo <<= exp2;
    } else {
        target_exp = exp2;
        uint64_t p5 = 1;
        for (int i = 0; i < -exp2; i++) p5 *= 5;
        uint64_t p_lo = p5 & 0xffffffffu, p_hi = p5 >> 32;
        uint64_t r0 = odd * p_lo, r1 = odd * p_hi + (r0 >> 32);
        lo = (r1 << 32) | (r0 & 0xffffffffu);
        hi = r1 >> 32;
    }
    char tbuf[32];
    int tlen = 0;
    while (hi || lo) {
        uint64_t q_hi = hi / 10u, rem = hi % 10u;
        uint64_t mid = (rem << 32) | (lo >> 32);
        uint64_t q_mid = mid / 10u;
        rem = mid % 10u;
        uint64_t low = (rem << 32) | (lo & 0xffffffffu);
        uint64_t q_low = low / 10u;
        rem = low % 10u;
        hi = q_hi;
        lo = (q_mid << 32) | q_low;
        tbuf[tlen++] = (char)('0' + rem);
    }
    for (int i = 0; i < tlen / 2; i++) {
        char tmp = tbuf[i];
        tbuf[i] = tbuf[tlen - 1 - i];
        tbuf[tlen - 1 - i] = tmp;
    }
    int t_first_exp = target_exp + tlen - 1;
    while (tlen > 1 && tbuf[tlen - 1] == '0') tlen--;

    const char *p = s;
    bool seen_dot = false;
    int64_t int_digits = 0, lead_frac_zeros = 0;
    const char *first_nz = NULL;
    while (p < end && (*p | 32) != 'e') {
        if (*p == '.') seen_dot = true;
        else if (!first_nz) {
            if (*p == '0') { if (seen_dot) lead_frac_zeros++; }
            else { first_nz = p; if (!seen_dot) int_digits = 1; }
        } else if (!seen_dot) int_digits++;
        p++;
    }
    int64_t exp10 = 0;
    if (p < end && (*p | 32) == 'e') {
        p++;
        bool neg = false;
        if (p < end && (*p == '+' || *p == '-')) neg = *p++ == '-';
        while (p < end && digit(*p)) {
            if (exp10 < 10000000) exp10 = exp10 * 10 + (*p - '0');
            p++;
        }
        if (neg) exp10 = -exp10;
    }
    if (!first_nz) return -1;
    int64_t d_first_exp = (int_digits ? int_digits - 1 : -1 - lead_frac_zeros) + exp10;
    if (d_first_exp > t_first_exp) return 1;
    if (d_first_exp < t_first_exp) return -1;
    int ti = 0;
    for (p = first_nz; p < end && (*p | 32) != 'e'; p++) {
        if (*p == '.') continue;
        if (ti < tlen) {
            if (*p != tbuf[ti]) return *p > tbuf[ti] ? 1 : -1;
            ti++;
        } else if (*p != '0') return 1;
    }
    return ti < tlen ? -1 : 0;
}

static bool parse_dec_f16(const char *text, const char *end, uint16_t *out) {
    char *stop;
    double d = strtod(text, &stop);
    if (stop != end) return false;
    uint16_t h = double_to_f16_bits(d);
    uint32_t odd;
    int exp2;
    if (f16_midpoint_of(d, &odd, &exp2)) {
        int cmp = cmp_dec_midpoint(text, end, odd, exp2);
        if (cmp != 0) {
            uint16_t h_down = exp2 == -25
                                  ? (uint16_t)(odd >> 1)
                                  : (uint16_t)(((uint32_t)(exp2 + 26) << 10) | ((odd >> 1) & 0x3ffu));
            h = cmp > 0 ? (uint16_t)(h_down + 1u) : h_down;
        }
    }
    *out = h;
    return true;
}

static CbNode *number_literal(CbParser *p, StrView s) {
    bool hex = s.len > 1 && s.ptr[0] == '0' && (s.ptr[1] | 32) == 'x', real = false;
    bool binary_digits = s.len > 1 && s.ptr[0] == '0' && (s.ptr[1] | 32) == 'b';
    for (uint32_t i = 0; i < s.len; i++)
        if (s.ptr[i] == '.' || (hex ? (s.ptr[i] | 32) == 'p' : !binary_digits && (s.ptr[i] | 32) == 'e')) real = true;
    char *text = arena_copy_bytes(p->arena, s.ptr, s.len), *end;
    if (real) {
        bool has_p = hex && (memchr(s.ptr, 'p', s.len) || memchr(s.ptr, 'P', s.len));
        bool f16 = s.len >= 3 && (s.ptr[s.len - 3] | 32) == 'f' && s.ptr[s.len - 2] == '1' && s.ptr[s.len - 1] == '6' &&
                   (!hex || has_p);
        if (f16) {
            uint16_t h = 0;
            bool ok = hex ? parse_hex_f16(text + 2, text + s.len - 3, &h)
                          : parse_dec_f16(text, text + s.len - 3, &h);
            if (!ok) return CB_UNSUPPORTED(p, "a number of unusual form");
            CbNode *n = node(p, CB_FLOAT, cb_find(p, sv_from_cstr("_Float16"), false)->type, NULL, 0);
            double d = f16_bits_to_double(h);
            memcpy(&n->number, &d, sizeof d);
            return n;
        }
        char last = (char)(s.ptr[s.len - 1] | 32);
        bool single = last == 'f' && !(hex && !has_p);
        bool long_d = last == 'l';
        double d = single ? (double)strtof(text, &end) : strtod(text, &end);
        if (*end && !((*end | 32) == 'f' || (*end | 32) == 'l')) return CB_UNSUPPORTED(p, "a number of unusual form");
        if (*end && end[1]) return CB_UNSUPPORTED(p, "a number of unusual form");
        return float_node(p, cb_basic(single ? CB_FLOAT32 : long_d ? CB_LDOUBLE : CB_FLOAT64), d);
    }
    int base = hex ? 16 : binary_digits ? 2 : s.ptr[0] == '0' ? 8 : 10;
    uint64_t v = strtoull(binary_digits ? text + 2 : text, &end, base);
    uint32_t longs = 0;
    bool is_unsigned = false;
    for (; *end; end++) {
        if ((*end | 32) == 'u' && !is_unsigned) is_unsigned = true;
        else if ((*end | 32) == 'l' && longs < 2) longs++;
        else return CB_UNSUPPORTED(p, "a number of unusual form");
    }
    static const CbBasic order[] = {CB_INT32, CB_UINT32, CB_LONG, CB_ULONG, CB_LLONG, CB_ULLONG};
    for (uint32_t i = longs * 2; i < 6; i++) {
        const CbType *t = cb_basic(order[i]);
        if (t->is_signed ? is_unsigned || v > (t->size == 4 ? (uint64_t)INT32_MAX : (uint64_t)INT64_MAX)
                         : (!is_unsigned && base == 10) || (t->size == 4 && v > UINT32_MAX)) continue;
        return cb_int_node(p, t, v);
    }
    return CB_UNSUPPORTED(p, "a number that no type can hold");
}

/* One character of a literal, behind which *s then is. */
static uint32_t character(const char **s, const char *end) {
    char c = *(*s)++;
    if (c != '\\' || *s >= end) return (unsigned char)c;
    c = *(*s)++;
    uint32_t v = 0;
    switch (c) {
    case 'n': return '\n';
    case 't': return '\t';
    case 'r': return '\r';
    case 'a': return 7;
    case 'b': return 8;
    case 'f': return 12;
    case 'v': return 11;
    case 'e': case 'E': return 27;
    case 'x':
        for (; *s < end && ((**s >= '0' && **s <= '9') || ((**s | 32) >= 'a' && (**s | 32) <= 'f')); ++*s)
            v = v * 16 + (uint32_t)(**s <= '9' ? **s - '0' : (**s | 32) - 'a' + 10);
        return v & 0xff;
    default:
        if (c < '0' || c > '7') return (unsigned char)c;
        v = (uint32_t)(c - '0');
        for (int i = 0; i < 2 && *s < end && **s >= '0' && **s <= '7'; i++) v = v * 8 + (uint32_t)(*(*s)++ - '0');
        return v & 0xff;
    }
}

/* `\u00e9`, `\N{...}`, `\x{41}` */
static bool has_odd_escape(const char *s, const char *end) {
    for (; end - s > 1; s++) {
        if (*s != '\\') continue;
        s++;
        if (*s == 'u' || *s == 'U' || *s == 'N' || *s == 'o' || (*s == 'x' && end - s > 1 && s[1] == '{')) return true;
    }
    return false;
}

static CbNode *char_literal(CbParser *p, StrView text) {
    const char *s = text.ptr + 1, *end = text.ptr + text.len - 1;
    uint32_t v = 0, count = 0;
    if (has_odd_escape(s, end)) return CB_UNSUPPORTED(p, "a character of unusual form");
    for (; s < end; count++) v = v << 8 | character(&s, end);
    if (!count || count > 4) return CB_UNSUPPORTED(p, "a character of unusual form");
    return cb_int_node(p, cb_basic(CB_INT32), count == 1 ? (uint64_t)(int64_t)(int8_t)v : v);      /* 'abcd' is a number */
}

static CbNode *string_literal(CbParser *p) {
    ONE_VEC(char) bytes = {0};
    for (; cb_tok(p)->kind == CB_TOK_STRING; cb_next(p)) {
        const char *s = cb_tok(p)->text.ptr + 1, *end = s + cb_tok(p)->text.len - 2;
        if (has_odd_escape(s, end)) return CB_UNSUPPORTED(p, "a string of unusual form");
        while (s < end) *ONE_PUSH(p->arena, &bytes) = (char)character(&s, end);
    }
    const CbType *t = cb_array(p, cb_basic(CB_CHAR), (uint64_t)bytes.count + 1, false);
    if (!t) return NULL;
    CbNode *n = node(p, CB_STRING, t, NULL, 0);
    n->text = sv_make(bytes.items ? bytes.items : "", bytes.count);
    return n;
}

/* ---- Initial values ---- */

static CbNode *assignment(CbParser *p);
static CbNode *expression(CbParser *p);
static CbNode *cast_expression(CbParser *p);
static CbNode *block(CbParser *p);

typedef struct Init {                    /* what an object in braces is made of, while it is read */
    const CbType *type;
    CbNode **kids;
    uint32_t cap, count;                 /* count: of the last one that is set, plus one */
    int field;                           /* union: the one that is set */
} Init;

static uint32_t parts_of(const CbType *t) {
    if (t->kind == CB_T_ARRAY || t->kind == CB_T_VECTOR) return t->incomplete ? UINT32_MAX : t->count > UINT32_MAX - 1 ? UINT32_MAX - 1 : (uint32_t)t->count;
    return t->is_union ? (t->field_count ? 1 : 0) : t->field_count;
}
static const CbType *part_type(const Init *in, uint32_t i) {
    return in->type->kind != CB_T_RECORD ? in->type->of : in->type->fields[in->type->is_union ? (uint32_t)in->field : i].type;
}
static bool is_aggregate(const CbType *t) { return t->kind == CB_T_ARRAY || t->kind == CB_T_RECORD; }

/* The room for so many parts: known from their number alone, so that a finished value can be continued in its place. */
static uint32_t room_for(uint32_t count) {
    uint32_t cap = 8;
    while (cap < count) cap *= 2;
    return cap;
}

static bool set_part(CbParser *p, Init *in, uint32_t i, CbNode *n) {
    if (!n) return false;
    if (i >= UINT32_C(1) << 20) return cb_no(p, ONE_WHY_UNSUPPORTED, "an initial value with a million parts");
    if (i >= in->cap) {
        uint32_t cap = room_for(i + 1);
        CbNode **kids = ONE_NEW_N(p->arena, CbNode *, cap);
        if (in->count) memcpy(kids, in->kids, in->count * sizeof *kids);
        in->kids = kids;
        in->cap = cap;
    }
    for (uint32_t gap = in->count; gap < i; gap++) in->kids[gap] = node(p, CB_ZERO, part_type(in, gap), NULL, 0);
    in->kids[i] = n;
    if (i >= in->count) in->count = i + 1;
    return true;
}

static CbNode *finish(CbParser *p, Init *in) {
    const CbType *t = in->type;
    if (t->kind == CB_T_ARRAY && t->incomplete && !(t = cb_array(p, t->of, in->count, false))) return NULL;
    CbNode *n = node(p, CB_COMPOUND, t, NULL, 0);
    n->kids = in->kids;
    n->kid_count = in->count;
    n->op = in->field;
    n->index = UINT32_MAX;
    return n;
}

static CbNode *braces(CbParser *p, const CbType *type);

/* The value of a part: in braces, a whole value, or its own parts without braces. `first`: an expression that was read
 * already and starts the value. */
static CbNode *part_value(CbParser *p, const CbType *t, CbNode *first) {
    if (!cb_complete(p, t)) return NULL;
    if (!first && cb_is(p, '{')) return braces(p, t);
    if (!first && t->kind == CB_T_ARRAY && t->of->size == 1 && cb_tok(p)->kind == CB_TOK_STRING)
        return CB_UNSUPPORTED(p, "an array that starts as a string");
    if (!first && !(first = assignment(p))) return NULL;
    if (t->kind == CB_T_VECTOR && first->type->kind != CB_T_VECTOR) return CB_UNSUPPORTED(p, "a vector that starts as numbers without braces");
    if (!is_aggregate(t) || first->type->kind == CB_T_RECORD) {
        if (!is_aggregate(t) || (t->kind == CB_T_RECORD && first->type->fields == t->fields)) return convert(p, t, first);
    }
    Init in = {.type = t};
    uint32_t parts = parts_of(t);
    if (!cb_enter(p)) return NULL;
    for (uint32_t i = 0; i < parts; i++) {
        if (!set_part(p, &in, i, part_value(p, part_type(&in, i), first))) return NULL;
        first = NULL;
        /* The comma behind the last part belongs to what is around this one. */
        if (i + 1 == parts || !cb_is(p, ',')) break;
        const CbTok *next = cb_peek(p);
        if (next->kind == CB_TOK_PUNCT && (next->punct == '}' || next->punct == '.' || next->punct == '[')) break;
        cb_next(p);
    }
    cb_leave(p);
    return first ? CB_UNSUPPORTED(p, "a value for a struct without fields") : finish(p, &in);
}

/* `.a.b[2] =`: sets a part of a part. *next: the part of `in` that follows. */
static bool designated(CbParser *p, Init *in, uint32_t *next) {
    uint32_t at;
    if (cb_accept(p, '.')) {
        if (in->type->kind != CB_T_RECORD || cb_tok(p)->kind != CB_TOK_NAME)
            return cb_no(p, ONE_WHY_UNSUPPORTED, "an initial value in a form that is not read");
        uint32_t *steps, count = cb_field_path(p, in->type, cb_tok(p)->text, &steps);
        if (!count) return cb_no(p, ONE_WHY_UNKNOWN, "a field that its struct does not have");
        at = steps[0];
        if (count == 1) cb_next(p);
        else p->at--;                                  /* the same name again, inside the unnamed member */
    } else {
        cb_next(p);
        const CbNode *n = cb_constant(p);
        if (!n || !cb_expect(p, ']')) return false;
        if (in->type->kind != CB_T_ARRAY || n->kind != CB_INT || n->number >= parts_of(in->type))
            return cb_no(p, ONE_WHY_UNSUPPORTED, "an initial value in a form that is not read");
        at = (uint32_t)n->number;
    }
    uint32_t slot = in->type->is_union ? 0 : at;
    if (in->type->is_union) {
        if (in->count && in->field != (int)at) in->kids[0] = NULL;
        in->field = (int)at;
    }
    *next = in->type->is_union ? 1 : at + 1;
    const CbType *t = part_type(in, at);
    CbNode *old = slot < in->count ? in->kids[slot] : NULL;
    if (cb_accept(p, '=')) return set_part(p, in, slot, part_value(p, t, NULL));
    if (!is_aggregate(t) || !cb_complete(p, t) || (old && old->kind != CB_COMPOUND) || !cb_enter(p))
        return cb_no(p, ONE_WHY_UNSUPPORTED, "an initial value in a form that is not read");
    Init inner = {.type = t};
    if (old && old->kid_count) {
        inner = (Init){.type = t, .kids = (CbNode **)(uintptr_t)old->kids, .count = old->kid_count, .field = old->op};
        inner.cap = room_for(old->kid_count);
    }
    uint32_t ignored;
    bool ok = designated(p, &inner, &ignored) && set_part(p, in, slot, finish(p, &inner));
    cb_leave(p);
    /* What follows without a name continues inside the part, not behind it. */
    const CbTok *after = cb_peek(p);
    if (ok && cb_is(p, ',') && !(after->kind == CB_TOK_PUNCT &&
                                 (after->punct == '.' || after->punct == '[' || after->punct == '}')))
        return cb_no(p, ONE_WHY_UNSUPPORTED, "an initial value in a form that is not read");
    return ok;
}

static CbNode *braces(CbParser *p, const CbType *type) {
    if (!cb_complete(p, type) || !cb_expect(p, '{') || !cb_enter(p)) return NULL;
    CbNode *result = NULL;
    if (!is_aggregate(type) && type->kind != CB_T_VECTOR) {
        result = cb_is(p, '}') ? node(p, CB_ZERO, type, NULL, 0) : part_value(p, type, NULL);
        cb_accept(p, ',');
        cb_leave(p);
        return result && cb_expect(p, '}') ? result : NULL;
    }
    Init in = {.type = type};
    uint32_t next = 0, parts = parts_of(type);
    while (!cb_is(p, '}')) {
        if (cb_is(p, '.') || cb_is(p, '[')) {
            if (!designated(p, &in, &next)) return NULL;
        } else {
            if (next >= parts) return CB_UNSUPPORTED(p, "more initial values than parts");
            if (type->is_union) in.field = 0;
            if (!set_part(p, &in, next, part_value(p, part_type(&in, next), NULL))) return NULL;
            next++;
        }
        if (!cb_accept(p, ',')) break;
    }
    cb_leave(p);
    return cb_expect(p, '}') ? finish(p, &in) : NULL;
}

/* ---- Functions that the C compiler knows ---- */

typedef struct BuiltinRow { const char *name; CbBasic result, param; uint32_t count; } BuiltinRow;
static const BuiltinRow builtins[] = {   /* sorted by name; __builtin_ is left out */
    {"abs", CB_INT32, CB_INT32, 1},
    {"arm_cls", CB_UINT32, CB_UINT32, 1}, {"arm_cls64", CB_UINT32, CB_ULLONG, 1},
    {"arm_clz", CB_UINT32, CB_UINT32, 1}, {"arm_clz64", CB_UINT32, CB_ULLONG, 1},
    {"arm_jcvt", CB_INT32, CB_FLOAT64, 1}, {"arm_nop", CB_VOID, CB_VOID, 0},
    {"arm_rbit", CB_UINT32, CB_UINT32, 1}, {"arm_rbit64", CB_ULLONG, CB_ULLONG, 1},
    {"arm_rint32x", CB_FLOAT64, CB_FLOAT64, 1}, {"arm_rint32xf", CB_FLOAT32, CB_FLOAT32, 1},
    {"arm_rint32z", CB_FLOAT64, CB_FLOAT64, 1}, {"arm_rint32zf", CB_FLOAT32, CB_FLOAT32, 1},
    {"arm_rint64x", CB_FLOAT64, CB_FLOAT64, 1}, {"arm_rint64xf", CB_FLOAT32, CB_FLOAT32, 1},
    {"arm_rint64z", CB_FLOAT64, CB_FLOAT64, 1}, {"arm_rint64zf", CB_FLOAT32, CB_FLOAT32, 1},
    {"arm_trap", CB_VOID, CB_UINT32, 1},
    {"bitreverse16", CB_USHORT, CB_USHORT, 1}, {"bitreverse32", CB_UINT32, CB_UINT32, 1},
    {"bitreverse64", CB_ULLONG, CB_ULLONG, 1}, {"bitreverse8", CB_UCHAR, CB_UCHAR, 1},
    {"bswap16", CB_USHORT, CB_USHORT, 1}, {"bswap32", CB_UINT32, CB_UINT32, 1}, {"bswap64", CB_ULLONG, CB_ULLONG, 1},
    {"canonicalize", CB_FLOAT64, CB_FLOAT64, 1}, {"canonicalizef", CB_FLOAT32, CB_FLOAT32, 1},
    {"canonicalizel", CB_LDOUBLE, CB_LDOUBLE, 1},
    {"ceil", CB_FLOAT64, CB_FLOAT64, 1}, {"ceilf", CB_FLOAT32, CB_FLOAT32, 1}, {"ceill", CB_LDOUBLE, CB_LDOUBLE, 1},
    {"clrsb", CB_INT32, CB_INT32, 1}, {"clrsbl", CB_INT32, CB_LONG, 1}, {"clrsbll", CB_INT32, CB_LLONG, 1},
    {"clz", CB_INT32, CB_UINT32, 1}, {"clzl", CB_INT32, CB_ULONG, 1}, {"clzll", CB_INT32, CB_ULLONG, 1},
    {"clzs", CB_INT32, CB_USHORT, 1},
    {"copysign", CB_FLOAT64, CB_FLOAT64, 2}, {"copysignf", CB_FLOAT32, CB_FLOAT32, 2}, {"copysignl", CB_LDOUBLE, CB_LDOUBLE, 2},
    {"cos", CB_FLOAT64, CB_FLOAT64, 1}, {"cosf", CB_FLOAT32, CB_FLOAT32, 1}, {"cosl", CB_LDOUBLE, CB_LDOUBLE, 1},
    {"ctz", CB_INT32, CB_UINT32, 1}, {"ctzl", CB_INT32, CB_ULONG, 1}, {"ctzll", CB_INT32, CB_ULLONG, 1},
    {"ctzs", CB_INT32, CB_USHORT, 1}, {"debugtrap", CB_VOID, CB_VOID, 0},
    {"exp", CB_FLOAT64, CB_FLOAT64, 1}, {"exp2", CB_FLOAT64, CB_FLOAT64, 1}, {"exp2f", CB_FLOAT32, CB_FLOAT32, 1},
    {"exp2l", CB_LDOUBLE, CB_LDOUBLE, 1}, {"expect", CB_LONG, CB_LONG, 2},
    {"expf", CB_FLOAT32, CB_FLOAT32, 1}, {"expl", CB_LDOUBLE, CB_LDOUBLE, 1},
    {"fabs", CB_FLOAT64, CB_FLOAT64, 1}, {"fabsf", CB_FLOAT32, CB_FLOAT32, 1}, {"fabsl", CB_LDOUBLE, CB_LDOUBLE, 1},
    {"fdim", CB_FLOAT64, CB_FLOAT64, 2}, {"fdimf", CB_FLOAT32, CB_FLOAT32, 2}, {"fdiml", CB_LDOUBLE, CB_LDOUBLE, 2},
    {"ffs", CB_INT32, CB_INT32, 1}, {"ffsl", CB_INT32, CB_LONG, 1}, {"ffsll", CB_INT32, CB_LLONG, 1},
    {"floor", CB_FLOAT64, CB_FLOAT64, 1}, {"floorf", CB_FLOAT32, CB_FLOAT32, 1}, {"floorl", CB_LDOUBLE, CB_LDOUBLE, 1},
    {"flt_rounds", CB_INT32, CB_VOID, 0},
    {"fma", CB_FLOAT64, CB_FLOAT64, 3}, {"fmaf", CB_FLOAT32, CB_FLOAT32, 3}, {"fmal", CB_LDOUBLE, CB_LDOUBLE, 3},
    {"fmax", CB_FLOAT64, CB_FLOAT64, 2}, {"fmaxf", CB_FLOAT32, CB_FLOAT32, 2},
    {"fmaximum_num", CB_FLOAT64, CB_FLOAT64, 2}, {"fmaximum_numf", CB_FLOAT32, CB_FLOAT32, 2},
    {"fmaximum_numl", CB_LDOUBLE, CB_LDOUBLE, 2}, {"fmaxl", CB_LDOUBLE, CB_LDOUBLE, 2},
    {"fmin", CB_FLOAT64, CB_FLOAT64, 2}, {"fminf", CB_FLOAT32, CB_FLOAT32, 2},
    {"fminimum_num", CB_FLOAT64, CB_FLOAT64, 2}, {"fminimum_numf", CB_FLOAT32, CB_FLOAT32, 2},
    {"fminimum_numl", CB_LDOUBLE, CB_LDOUBLE, 2}, {"fminl", CB_LDOUBLE, CB_LDOUBLE, 2},
    {"fmod", CB_FLOAT64, CB_FLOAT64, 2}, {"fmodf", CB_FLOAT32, CB_FLOAT32, 2}, {"fmodl", CB_LDOUBLE, CB_LDOUBLE, 2},
    {"imaxabs", CB_LONG, CB_LONG, 1}, {"is_constant_evaluated", CB_BOOL, CB_VOID, 0},
    {"labs", CB_LONG, CB_LONG, 1}, {"llabs", CB_LLONG, CB_LLONG, 1},
    {"llrint", CB_LLONG, CB_FLOAT64, 1}, {"llrintf", CB_LLONG, CB_FLOAT32, 1}, {"llrintl", CB_LLONG, CB_LDOUBLE, 1},
    {"llround", CB_LLONG, CB_FLOAT64, 1}, {"llroundf", CB_LLONG, CB_FLOAT32, 1}, {"llroundl", CB_LLONG, CB_LDOUBLE, 1},
    {"log", CB_FLOAT64, CB_FLOAT64, 1}, {"log10", CB_FLOAT64, CB_FLOAT64, 1}, {"log10f", CB_FLOAT32, CB_FLOAT32, 1},
    {"log10l", CB_LDOUBLE, CB_LDOUBLE, 1}, {"log2", CB_FLOAT64, CB_FLOAT64, 1}, {"log2f", CB_FLOAT32, CB_FLOAT32, 1},
    {"log2l", CB_LDOUBLE, CB_LDOUBLE, 1}, {"logf", CB_FLOAT32, CB_FLOAT32, 1}, {"logl", CB_LDOUBLE, CB_LDOUBLE, 1},
    {"lrint", CB_LONG, CB_FLOAT64, 1}, {"lrintf", CB_LONG, CB_FLOAT32, 1}, {"lrintl", CB_LONG, CB_LDOUBLE, 1},
    {"lround", CB_LONG, CB_FLOAT64, 1}, {"lroundf", CB_LONG, CB_FLOAT32, 1}, {"lroundl", CB_LONG, CB_LDOUBLE, 1},
    {"nearbyint", CB_FLOAT64, CB_FLOAT64, 1}, {"nearbyintf", CB_FLOAT32, CB_FLOAT32, 1}, {"nearbyintl", CB_LDOUBLE, CB_LDOUBLE, 1},
    {"parity", CB_INT32, CB_UINT32, 1}, {"parityl", CB_INT32, CB_ULONG, 1}, {"parityll", CB_INT32, CB_ULLONG, 1},
    {"popcount", CB_INT32, CB_UINT32, 1}, {"popcountl", CB_INT32, CB_ULONG, 1}, {"popcountll", CB_INT32, CB_ULLONG, 1},
    {"rint", CB_FLOAT64, CB_FLOAT64, 1}, {"rintf", CB_FLOAT32, CB_FLOAT32, 1}, {"rintl", CB_LDOUBLE, CB_LDOUBLE, 1},
    {"rotateleft16", CB_USHORT, CB_USHORT, 2}, {"rotateleft32", CB_UINT32, CB_UINT32, 2},
    {"rotateleft64", CB_ULLONG, CB_ULLONG, 2}, {"rotateleft8", CB_UCHAR, CB_UCHAR, 2},
    {"rotateright16", CB_USHORT, CB_USHORT, 2}, {"rotateright32", CB_UINT32, CB_UINT32, 2},
    {"rotateright64", CB_ULLONG, CB_ULLONG, 2}, {"rotateright8", CB_UCHAR, CB_UCHAR, 2},
    {"round", CB_FLOAT64, CB_FLOAT64, 1}, {"roundeven", CB_FLOAT64, CB_FLOAT64, 1},
    {"roundevenf", CB_FLOAT32, CB_FLOAT32, 1}, {"roundevenl", CB_LDOUBLE, CB_LDOUBLE, 1},
    {"roundf", CB_FLOAT32, CB_FLOAT32, 1}, {"roundl", CB_LDOUBLE, CB_LDOUBLE, 1},
    {"signbitf", CB_INT32, CB_FLOAT32, 1}, {"signbitl", CB_INT32, CB_LDOUBLE, 1},
    {"sin", CB_FLOAT64, CB_FLOAT64, 1}, {"sinf", CB_FLOAT32, CB_FLOAT32, 1}, {"sinl", CB_LDOUBLE, CB_LDOUBLE, 1},
    {"sqrt", CB_FLOAT64, CB_FLOAT64, 1}, {"sqrtf", CB_FLOAT32, CB_FLOAT32, 1}, {"sqrtl", CB_LDOUBLE, CB_LDOUBLE, 1},
    {"trap", CB_VOID, CB_VOID, 0}, {"trunc", CB_FLOAT64, CB_FLOAT64, 1}, {"truncf", CB_FLOAT32, CB_FLOAT32, 1},
    {"truncl", CB_LDOUBLE, CB_LDOUBLE, 1}, {"unpredictable", CB_LONG, CB_LONG, 1}, {"unreachable", CB_VOID, CB_VOID, 0},
};

static int by_name(const void *key, const void *row) { return strcmp(key, ((const BuiltinRow *)row)->name); }

static const CbNode *behind_casts(const CbNode *n) {
    while (n->kind == CB_CAST) n = n->kids[0];
    return n;
}

/* The bytes from there to the end of a variable; UINT64_MAX: cannot be told. */
static uint64_t bytes_behind(const CbNode *n) {
    n = behind_casts(n);
    uint64_t skipped = 0;
    for (; n->kind == CB_BINARY; n = behind_casts(n->kids[0])) {
        uint64_t size = n->type->kind == CB_T_POINTER ? n->type->of->size : 0;
        if (n->op != CB_OP_ADD || n->kids[1]->kind != CB_INT || !size || n->kids[1]->number > UINT32_MAX / size) return UINT64_MAX;
        skipped += n->kids[1]->number * size;
        if (skipped > UINT32_MAX) return UINT64_MAX;
    }
    if (n->kind != CB_ADDR || (n->kids[0]->kind != CB_LOCAL && n->kids[0]->kind != CB_PARAM)) return UINT64_MAX;
    uint64_t all = n->kids[0]->type->size;
    return skipped <= all ? all - skipped : UINT64_MAX;
}

static CbNode *builtin_node(CbParser *p, const char *name, const CbType *type, CbNode *const *args, uint32_t count) {
    CbNode *n = node(p, CB_BUILTIN, type, args, count);
    n->text = sv_from_cstr(name);
    return n;
}

/* Checked memory/string call: drops the object size when statically unknown (UINT64_MAX). */
static CbNode *checked_builtin(CbParser *p, const char *name, const CbType *result, CbNode **args, uint32_t count) {
    if (args[count - 1]->kind == CB_INT && args[count - 1]->number == UINT64_MAX) count--;
    return builtin_node(p, name, result, args, count);
}

static CbNode *overflow_builtin(CbParser *p, const char *key, CbNode **args, uint32_t count, bool *matched) {
    static const struct { const char *name, *op; CbBasic type; } typed[] = {
        {"sadd_overflow", "add_overflow", CB_INT32}, {"saddl_overflow", "add_overflow", CB_LONG},
        {"saddll_overflow", "add_overflow", CB_LLONG}, {"uadd_overflow", "add_overflow", CB_UINT32},
        {"uaddl_overflow", "add_overflow", CB_ULONG}, {"uaddll_overflow", "add_overflow", CB_ULLONG},
        {"ssub_overflow", "sub_overflow", CB_INT32}, {"ssubl_overflow", "sub_overflow", CB_LONG},
        {"ssubll_overflow", "sub_overflow", CB_LLONG}, {"usub_overflow", "sub_overflow", CB_UINT32},
        {"usubl_overflow", "sub_overflow", CB_ULONG}, {"usubll_overflow", "sub_overflow", CB_ULLONG},
        {"smul_overflow", "mul_overflow", CB_INT32}, {"smull_overflow", "mul_overflow", CB_LONG},
        {"smulll_overflow", "mul_overflow", CB_LLONG}, {"umul_overflow", "mul_overflow", CB_UINT32},
        {"umull_overflow", "mul_overflow", CB_ULONG}, {"umulll_overflow", "mul_overflow", CB_ULLONG},
    };
    static const struct { const char *name, *op; CbBasic type; } carries[] = {
        {"addcb", "addc", CB_UCHAR}, {"addcs", "addc", CB_USHORT}, {"addc", "addc", CB_UINT32},
        {"addcl", "addc", CB_ULONG}, {"addcll", "addc", CB_ULLONG},
        {"subcb", "subc", CB_UCHAR}, {"subcs", "subc", CB_USHORT}, {"subc", "subc", CB_UINT32},
        {"subcl", "subc", CB_ULONG}, {"subcll", "subc", CB_ULLONG},
    };
    const bool pred = strcmp(key, "add_overflow_p") == 0 || strcmp(key, "sub_overflow_p") == 0 || strcmp(key, "mul_overflow_p") == 0;
    const bool gen = strcmp(key, "add_overflow") == 0 || strcmp(key, "sub_overflow") == 0 || strcmp(key, "mul_overflow") == 0;
    if (pred || gen) {
        *matched = true;
        if (count != 3) return CB_UNSUPPORTED(p, "a call with the wrong number of arguments");
        if (!cb_is_int(args[0]->type) || !cb_is_int(args[1]->type))
            return CB_UNSUPPORTED(p, "an overflow check on something that is no integer");
        if (pred) {
            if (!cb_is_int(args[2]->type)) return CB_UNSUPPORTED(p, "an overflow check on something that is no integer");
            const char *op = key[0] == 'a' ? "add_overflow_p" : key[0] == 's' ? "sub_overflow_p" : "mul_overflow_p";
            CbNode *n = builtin_node(p, op, cb_basic(CB_BOOL), args, 2);
            n->calc = args[2]->type;
            return n;
        }
        if (args[2]->type->kind != CB_T_POINTER || !cb_is_int(args[2]->type->of))
            return CB_UNSUPPORTED(p, "an overflow check into something that is no integer pointer");
        return builtin_node(p, key, cb_basic(CB_BOOL), args, 3);
    }
    for (size_t i = 0; i < sizeof typed / sizeof *typed; i++) {
        if (strcmp(key, typed[i].name) != 0) continue;
        *matched = true;
        if (count != 3) return CB_UNSUPPORTED(p, "a call with the wrong number of arguments");
        const CbType *t = cb_basic(typed[i].type);
        if (!(args[0] = convert(p, t, args[0])) || !(args[1] = convert(p, t, args[1]))) return NULL;
        if (args[2]->type->kind != CB_T_POINTER || !cb_is_int(args[2]->type->of) ||
            args[2]->type->of->size != t->size || args[2]->type->of->is_signed != t->is_signed)
            return CB_UNSUPPORTED(p, "an overflow check into a pointer of another type");
        return builtin_node(p, typed[i].op, cb_basic(CB_BOOL), args, 3);
    }
    for (size_t i = 0; i < sizeof carries / sizeof *carries; i++) {
        if (strcmp(key, carries[i].name) != 0) continue;
        *matched = true;
        if (count != 4) return CB_UNSUPPORTED(p, "a call with the wrong number of arguments");
        const CbType *t = cb_basic(carries[i].type);
        for (uint32_t k = 0; k < 3; k++) if (!(args[k] = convert(p, t, args[k]))) return NULL;
        if (args[3]->type->kind != CB_T_POINTER || !cb_is_int(args[3]->type->of) || args[3]->type->of->size != t->size)
            return CB_UNSUPPORTED(p, "a carry output that is no pointer to that type");
        return builtin_node(p, carries[i].op, t, args, 4);
    }
    return NULL;
}

static CbNode *nan_builtin(CbParser *p, const char *key, CbNode **args, uint32_t count, bool *matched) {
    const bool signaling = strcmp(key, "nans") == 0 || strcmp(key, "nansf") == 0 || strcmp(key, "nansl") == 0;
    const bool quiet = strcmp(key, "nan") == 0 || strcmp(key, "nanf") == 0 || strcmp(key, "nanl") == 0;
    if (!signaling && !quiet) return NULL;
    *matched = true;
    if (count != 1) return CB_UNSUPPORTED(p, "a call with the wrong number of arguments");
    const CbNode *s = behind_casts(args[0]);
    if (s->kind == CB_ADDR) s = s->kids[0];
    if (s->kind != CB_STRING) return CB_UNSUPPORTED(p, "a NaN payload that is not a string literal");
    const char last = key[strlen(key) - 1];
    const CbType *t = cb_basic(last == 'f' ? CB_FLOAT32 : last == 'l' ? CB_LDOUBLE : CB_FLOAT64);
    const char *tag = arena_copy_bytes(p->arena, s->text.ptr, s->text.len);
    if (quiet) return float_node(p, t, last == 'f' ? (double)nanf(tag) : nan(tag));
    uint64_t pay = *tag ? strtoull(tag, NULL, 0) : 0;
    if (last == 'f') {
        uint32_t frac = (uint32_t)(pay & 0x003fffffu);
        if (!frac) frac = 0x00200000u;
        return bits(p, t, cb_int_node(p, cb_basic(CB_UINT32), 0x7f800000u | frac));
    }
    uint64_t frac = pay & UINT64_C(0x0007ffffffffffff);
    if (!frac) frac = UINT64_C(0x0004000000000000);
    return bits(p, t, cb_int_node(p, cb_basic(CB_ULLONG), UINT64_C(0x7ff0000000000000) | frac));
}

static CbNode *fp_builtin(CbParser *p, const char *key, CbNode **args, uint32_t count, bool *matched) {
    CbNode *n = nan_builtin(p, key, args, count, matched);
    if (*matched) return n;
    const char *norm = key;
    if (strcmp(key, "finite") == 0 || strcmp(key, "finitef") == 0 || strcmp(key, "finitel") == 0 ||
        strcmp(key, "isfinitef") == 0 || strcmp(key, "isfinitel") == 0) norm = "isfinite";
    else if (strcmp(key, "isnanf") == 0 || strcmp(key, "isnanl") == 0) norm = "isnan";
    else if (strcmp(key, "isinff") == 0 || strcmp(key, "isinfl") == 0) norm = "isinf";
    if (strcmp(norm, "isnan") == 0 || strcmp(norm, "isinf") == 0 || strcmp(norm, "isinf_sign") == 0 ||
        strcmp(norm, "isfinite") == 0 || strcmp(norm, "isnormal") == 0 || strcmp(norm, "signbit") == 0 ||
        strcmp(norm, "issignaling") == 0 || strcmp(norm, "iszero") == 0 || strcmp(norm, "issubnormal") == 0) {
        *matched = true;
        if (count != 1) return CB_UNSUPPORTED(p, "a call with the wrong number of arguments");
        if (args[0]->type->kind != CB_T_FLOAT) return CB_UNSUPPORTED(p, "a floating point check on another type");
        return builtin_node(p, norm, cb_basic(CB_INT32), args, 1);
    }
    if (strcmp(key, "isfpclass") == 0) {
        *matched = true;
        if (count != 2) return CB_UNSUPPORTED(p, "a call with the wrong number of arguments");
        if (args[0]->type->kind != CB_T_FLOAT) return CB_UNSUPPORTED(p, "a floating point check on another type");
        if (!(args[1] = convert(p, cb_basic(CB_INT32), args[1]))) return NULL;
        return builtin_node(p, "isfpclass", cb_basic(CB_INT32), args, 2);
    }
    if (strcmp(key, "powi") == 0 || strcmp(key, "powif") == 0 || strcmp(key, "powil") == 0) {
        *matched = true;
        if (count != 2) return CB_UNSUPPORTED(p, "a call with the wrong number of arguments");
        const CbType *ft = cb_basic(key[4] == 'f' ? CB_FLOAT32 : key[4] == 'l' ? CB_LDOUBLE : CB_FLOAT64);
        if (!(args[0] = convert(p, ft, args[0])) || !(args[1] = convert(p, cb_basic(CB_INT32), args[1]))) return NULL;
        return builtin_node(p, "powi", ft, args, 2);
    }
    if (strcmp(key, "fpclassify") == 0) {
        *matched = true;
        if (count != 6) return CB_UNSUPPORTED(p, "a call with the wrong number of arguments");
        for (uint32_t i = 0; i < 5; i++) if (!(args[i] = convert(p, cb_basic(CB_INT32), args[i]))) return NULL;
        if (args[5]->type->kind != CB_T_FLOAT) return CB_UNSUPPORTED(p, "a floating point check on another type");
        return builtin_node(p, "fpclassify", cb_basic(CB_INT32), args, 6);
    }
    if (strcmp(key, "isgreater") == 0 || strcmp(key, "isgreaterequal") == 0 || strcmp(key, "isless") == 0 ||
        strcmp(key, "islessequal") == 0 || strcmp(key, "islessgreater") == 0 || strcmp(key, "isunordered") == 0) {
        *matched = true;
        if (count != 2) return CB_UNSUPPORTED(p, "a call with the wrong number of arguments");
        if (!cb_is_number(args[0]->type) || !cb_is_number(args[1]->type))
            return CB_UNSUPPORTED(p, "a floating point comparison on another type");
        const CbType *t = cb_common(args[0]->type, args[1]->type);
        if (t->kind != CB_T_FLOAT) t = cb_basic(CB_FLOAT64);
        if (!(args[0] = convert(p, t, args[0])) || !(args[1] = convert(p, t, args[1]))) return NULL;
        return builtin_node(p, key, cb_basic(CB_INT32), args, 2);
    }
    return NULL;
}

static CbNode *memory_string_builtin(CbParser *p, const char *key, CbNode **args, uint32_t count, bool *matched) {
    const CbType *vp = cb_basic(CB_VOID_PTR), *cp = cb_pointer(p, cb_basic(CB_CHAR));
    const CbType *sz = cb_basic(CB_ULONG), *i32 = cb_basic(CB_INT32);
    static const struct { const char *name, *op; uint32_t args; bool checked; char sig; } rows[] = {
        {"memcpy", "memcpy", 3, false, 'M'}, {"__memcpy_chk", "memcpy", 4, true, 'M'},
        {"memmove", "memmove", 3, false, 'M'}, {"__memmove_chk", "memmove", 4, true, 'M'},
        {"mempcpy", "mempcpy", 3, false, 'M'}, {"__mempcpy_chk", "mempcpy", 4, true, 'M'},
        {"memset", "memset", 3, false, 'S'}, {"__memset_chk", "memset", 4, true, 'S'},
        {"bzero", "bzero", 2, false, 'Z'},
        {"memcmp", "memcmp", 3, false, 'C'}, {"bcmp", "memcmp", 3, false, 'C'},
        {"memchr", "memchr", 3, false, 'S'},
        {"memccpy", "memccpy", 4, false, 'E'}, {"__memccpy_chk", "memccpy", 5, true, 'E'},
        {"strlen", "strlen", 1, false, 'L'}, {"strnlen", "strnlen", 2, false, 'N'},
        {"strcmp", "strcmp", 2, false, 'K'}, {"strncmp", "strncmp", 3, false, 'C'},
        {"strcasecmp", "strcasecmp", 2, false, 'K'}, {"strncasecmp", "strncasecmp", 3, false, 'C'},
        {"strcpy", "strcpy", 2, false, 'P'}, {"__strcpy_chk", "strcpy", 3, true, 'P'},
        {"stpcpy", "stpcpy", 2, false, 'P'}, {"__stpcpy_chk", "stpcpy", 3, true, 'P'},
        {"strncpy", "strncpy", 3, false, 'Q'}, {"__strncpy_chk", "strncpy", 4, true, 'Q'},
        {"stpncpy", "stpncpy", 3, false, 'Q'}, {"__stpncpy_chk", "stpncpy", 4, true, 'Q'},
        {"strcat", "strcat", 2, false, 'P'}, {"__strcat_chk", "strcat", 3, true, 'P'},
        {"strncat", "strncat", 3, false, 'Q'}, {"__strncat_chk", "strncat", 4, true, 'Q'},
        {"strlcpy", "strlcpy", 3, false, 'R'}, {"__strlcpy_chk", "strlcpy", 4, true, 'R'},
        {"strlcat", "strlcat", 3, false, 'R'}, {"__strlcat_chk", "strlcat", 4, true, 'R'},
        {"strchr", "strchr", 2, false, 'F'}, {"strrchr", "strrchr", 2, false, 'F'},
        {"index", "strchr", 2, false, 'F'}, {"rindex", "strrchr", 2, false, 'F'},
        {"strstr", "strstr", 2, false, 'P'}, {"strpbrk", "strpbrk", 2, false, 'P'},
        {"strspn", "strspn", 2, false, 'X'}, {"strcspn", "strcspn", 2, false, 'X'},
    };
    for (size_t r = 0; r < sizeof rows / sizeof *rows; r++) {
        if (strcmp(key, rows[r].name) != 0) continue;
        *matched = true;
        if (count != rows[r].args) return CB_UNSUPPORTED(p, "a call with the wrong number of arguments");
        const CbType *types[5] = {vp, vp, sz, sz, sz}, *res = vp;
        switch (rows[r].sig) {
        case 'M': break;
        case 'E': types[2] = i32; break;
        case 'S': types[1] = i32; break;
        case 'Z': types[1] = sz; res = cb_basic(CB_VOID); break;
        case 'C': res = i32; break;
        case 'L': res = sz; break;
        case 'N': types[1] = sz; res = sz; break;
        case 'K': res = i32; break;
        case 'P': res = cp; break;
        case 'Q': res = cp; break;
        case 'R': res = sz; break;
        case 'F': types[1] = i32; res = cp; break;
        case 'X': res = sz; break;
        }
        for (uint32_t i = 0; i < count; i++) if (!(args[i] = convert(p, types[i], args[i]))) return NULL;
        return rows[r].checked ? checked_builtin(p, rows[r].op, res, args, count) : builtin_node(p, rows[r].op, res, args, count);
    }
    return NULL;
}

static CbNode *elementwise_builtin(CbParser *p, const char *key, CbNode **args, uint32_t count, bool *matched) {
    if (strncmp(key, "elementwise_", 12) == 0) {
        *matched = true;
        const char *op = key + 12;
        static const struct { const char *name; uint32_t args; bool ints, floats; } rows[] = {
            {"abs", 1, true, true}, {"ceil", 1, false, true}, {"floor", 1, false, true}, {"trunc", 1, false, true},
            {"round", 1, false, true}, {"roundeven", 1, false, true}, {"rint", 1, false, true}, {"nearbyint", 1, false, true},
            {"sqrt", 1, false, true}, {"sin", 1, false, true}, {"cos", 1, false, true}, {"tan", 1, false, true},
            {"acos", 1, false, true}, {"asin", 1, false, true}, {"atan", 1, false, true},
            {"sinh", 1, false, true}, {"cosh", 1, false, true}, {"tanh", 1, false, true},
            {"exp", 1, false, true}, {"exp2", 1, false, true}, {"exp10", 1, false, true},
            {"log", 1, false, true}, {"log2", 1, false, true}, {"log10", 1, false, true},
            {"canonicalize", 1, false, true},
            {"popcount", 1, true, false}, {"bitreverse", 1, true, false}, {"bswap", 1, true, false},
            {"min", 2, true, true}, {"max", 2, true, true}, {"minimum", 2, false, true}, {"maximum", 2, false, true},
            {"copysign", 2, false, true}, {"fmod", 2, false, true}, {"atan2", 2, false, true}, {"pow", 2, false, true},
            {"add_sat", 2, true, false}, {"sub_sat", 2, true, false}, {"fma", 3, false, true},
        };
        if (strcmp(op, "clzg") == 0 || strcmp(op, "ctzg") == 0) {
            if (count != 1 && count != 2) return CB_UNSUPPORTED(p, "a call with the wrong number of arguments");
            const CbType *t = args[0]->type, *elem = t->kind == CB_T_VECTOR ? t->of : t;
            if (elem->kind != CB_T_INT || elem->is_signed) return CB_UNSUPPORTED(p, "a bit count on a type that is not unsigned");
            if (count == 2 && !(args[1] = convert(p, t, args[1]))) return NULL;
            return builtin_node(p, key, t, args, count);
        }
        for (size_t i = 0; i < sizeof rows / sizeof *rows; i++) {
            if (strcmp(op, rows[i].name) != 0) continue;
            if (count != rows[i].args) return CB_UNSUPPORTED(p, "a call with the wrong number of arguments");
            const CbType *t = args[0]->type, *elem = t->kind == CB_T_VECTOR ? t->of : t;
            const bool is_fp = elem->kind == CB_T_FLOAT, is_i = elem->kind == CB_T_INT;
            if (!(is_fp ? rows[i].floats : is_i && rows[i].ints))
                return CB_UNSUPPORTED(p, "an elementwise operation on a type that does not fit");
            if (strcmp(op, "bswap") == 0 && elem->size < 2)
                return CB_UNSUPPORTED(p, "a byte swap on a single byte");
            for (uint32_t k = 1; k < count; k++) {
                if (t->kind == CB_T_VECTOR ? !cb_same_lanes(t, args[k]->type) : !cb_same_type(t, args[k]->type))
                    return CB_UNSUPPORTED(p, "an elementwise operation on arguments of different types");
            }
            return builtin_node(p, key, t, args, count);
        }
        return CB_UNSUPPORTED(p, "a function of the C compiler that is not translated");
    }
    if (strncmp(key, "reduce_", 7) == 0) {
        *matched = true;
        const char *op = key + 7;
        const bool fp_only = strcmp(op, "minimum") == 0 || strcmp(op, "maximum") == 0;
        const bool fp_ok = fp_only || strcmp(op, "min") == 0 || strcmp(op, "max") == 0;
        const bool int_ok = (!fp_only && fp_ok) || strcmp(op, "add") == 0 || strcmp(op, "mul") == 0 ||
                            strcmp(op, "and") == 0 || strcmp(op, "or") == 0 || strcmp(op, "xor") == 0;
        if (!fp_ok && !int_ok) return CB_UNSUPPORTED(p, "a function of the C compiler that is not translated");
        if (count != 1) return CB_UNSUPPORTED(p, "a call with the wrong number of arguments");
        const CbType *t = args[0]->type;
        if (t->kind != CB_T_VECTOR || (t->of->kind == CB_T_FLOAT ? !fp_ok : !(t->of->kind == CB_T_INT && int_ok)))
            return CB_UNSUPPORTED(p, "a reduction on a type that does not fit");
        return builtin_node(p, key, t->of, args, 1);
    }
    return NULL;
}

/* Direct C99/C11/GNU libm builtins (no <math.h> required).
 * sig: '1' (F)->F, '2' (F,F)->F, 'e' (F,int*)->F, 'i' (F,int)->F, 'l' (F,long)->F,
 *      'g' (F)->int, 'm' (F,F*)->F, 'q' (F,F,int*)->F, 't' (F,ldbl)->F, 's' (F,F*,F*)->void. */
static CbNode *libm_builtin(CbParser *p, const char *key, CbNode **args, uint32_t count, bool *matched) {
    static const struct { const char *stem; char sig; } rows[] = {
        {"acos", '1'}, {"acosh", '1'}, {"asin", '1'}, {"asinh", '1'}, {"atan", '1'}, {"atan2", '2'}, {"atanh", '1'},
        {"cbrt", '1'}, {"cosh", '1'}, {"erf", '1'}, {"erfc", '1'}, {"exp10", '1'}, {"expm1", '1'}, {"frexp", 'e'},
        {"hypot", '2'}, {"ilogb", 'g'}, {"ldexp", 'i'}, {"lgamma", '1'}, {"log1p", '1'}, {"logb", '1'}, {"modf", 'm'},
        {"nextafter", '2'}, {"nexttoward", 't'}, {"pow", '2'}, {"remainder", '2'}, {"remquo", 'q'}, {"scalbln", 'l'},
        {"scalbn", 'i'}, {"sincos", 's'}, {"sinh", '1'}, {"tan", '1'}, {"tanh", '1'}, {"tgamma", '1'},
    };
    const size_t len = strlen(key);
    for (size_t i = 0; i < sizeof rows / sizeof *rows; i++) {
        const size_t sl = strlen(rows[i].stem);
        if (strncmp(key, rows[i].stem, sl) != 0) continue;
        if (len != sl && !(len == sl + 1 && (key[sl] == 'f' || key[sl] == 'l'))) continue;
        *matched = true;
        const CbType *ft = cb_basic(len == sl ? CB_FLOAT64 : key[sl] == 'f' ? CB_FLOAT32 : CB_LDOUBLE);
        const CbType *ip = cb_pointer(p, cb_basic(CB_INT32)), *fp = cb_pointer(p, ft);
        const CbType *pt[3] = {ft, ft, ip}, *rt = ft;
        uint32_t want = 1;
        switch (rows[i].sig) {
        case '1': want = 1; break;
        case '2': want = 2; break;
        case 'e': want = 2; pt[1] = ip; break;
        case 'i': want = 2; pt[1] = cb_basic(CB_INT32); break;
        case 'l': want = 2; pt[1] = cb_basic(CB_LONG); break;
        case 'g': want = 1; rt = cb_basic(CB_INT32); break;
        case 'm': want = 2; pt[1] = fp; break;
        case 'q': want = 3; break;
        case 't': want = 2; pt[1] = cb_basic(CB_LDOUBLE); break;
        case 's': want = 3; pt[1] = fp; pt[2] = fp; rt = cb_basic(CB_VOID); break;
        }
        if (count != want) return CB_UNSUPPORTED(p, "a call with the wrong number of arguments");
        for (uint32_t k = 0; k < count; k++) if (!(args[k] = convert(p, pt[k], args[k]))) return NULL;
        return builtin_node(p, key, rt, args, count);
    }
    return NULL;
}

/* What the functions of <arm_neon.h> are made of: `vsqrtq_v`, with a number for the type of the lanes, or `vaddvq_s32`. */
typedef struct NeonRow { const char *name; uint32_t count; bool ints, floats; } NeonRow;
static const NeonRow neon[] = {
    {"vabs", 1, true, true}, {"vmax", 2, true, false}, {"vmin", 2, true, false}, {"vmaxnm", 2, false, true}, {"vminnm", 2, false, true},
    {"vrecpe", 1, false, true}, {"vrecps", 2, false, true}, {"vrsqrte", 1, false, true}, {"vrsqrts", 2, false, true},
    {"vsqrt", 1, false, true}, {"vrnd", 1, false, true}, {"vrndm", 1, false, true}, {"vrndp", 1, false, true}, {"vfma", 3, false, true},
};

/* The number that stands for a type of vectors: what is in it, bit 4 without a sign, bit 5 sixteen bytes. */
static const CbType *neon_type(CbParser *p, uint64_t code) {
    static const signed char lanes[16][2] = {
        {CB_CHAR, CB_UCHAR}, {CB_SHORT, CB_USHORT}, {CB_INT32, CB_UINT32}, {CB_LONG, CB_ULONG}, {-1, -1}, {-1, -1}, {-1, -1}, {-1, -1},
        {-1, -1}, {CB_FLOAT32, -1}, {CB_FLOAT64, -1}, {-1, -1}, {-1, -1}, {-1, -1}, {-1, -1}, {-1, -1},
    };
    const int of = code < 64 ? lanes[code & 15][code >> 4 & 1] : -1;
    if (of < 0) return CB_UNSUPPORTED(p, "a vector of unusual numbers");
    const CbType *t = cb_basic((CbBasic)of);
    return cb_vector(p, t, (uint32_t)((code & 32 ? 16 : 8) / t->size), true);
}

static CbNode *neon_function(CbParser *p, StrView name, CbNode **args, uint32_t count) {
    const char *const unknown = "a function of the processor that is not translated";
    if (count == 1 && args[0]->type->kind == CB_T_VECTOR && cb_is_int(args[0]->type->of) && (sv_starts_with_cstr(name, "vaddv_") || sv_starts_with_cstr(name, "vaddvq_")))
        return builtin_node(p, "vaddv", args[0]->type->of, args, 1);
    if (name.len < 3 || memcmp(name.ptr + name.len - 2, "_v", 2) != 0 || count < 2 || args[count - 1]->kind != CB_INT) return CB_UNSUPPORTED(p, unknown);
    const CbType *t = neon_type(p, args[count - 1]->number);
    name.len -= 2;
    if (t && t->size == 16 && name.ptr[name.len - 1] == 'q') name.len--;
    for (size_t i = 0; t && i < sizeof neon / sizeof *neon; i++) {
        const NeonRow *row = &neon[i];
        if (!sv_eq_cstr(name, row->name) || row->count != count - 1 || !(t->of->kind == CB_T_FLOAT ? row->floats : row->ints)) continue;
        for (uint32_t k = 0; k + 1 < count; k++) if (!(args[k] = bits(p, t, args[k]))) return NULL;
        return builtin_node(p, row->name, t, args, count - 1);
    }
    return t ? CB_UNSUPPORTED(p, unknown) : NULL;
}

static CbNode *known_function(CbParser *p, StrView name, CbNode **args, uint32_t count) {
    char *key = arena_copy_bytes(p->arena, name.ptr + 10, name.len - 10);      /* behind __builtin_ */
    if (strncmp(key, "neon_", 5) == 0) return neon_function(p, sv_from_cstr(key + 5), args, count);
    bool matched = false;
    CbNode *n = memory_string_builtin(p, key, args, count, &matched);
    if (matched) return n;
    n = overflow_builtin(p, key, args, count, &matched);
    if (matched) return n;
    n = fp_builtin(p, key, args, count, &matched);
    if (matched) return n;
    n = elementwise_builtin(p, key, args, count, &matched);
    if (matched) return n;
    if (strncmp(key, "arm_crc32", 9) == 0) {
        static const struct { const char *name; CbBasic arg; } crcs[] = {
            {"arm_crc32b", CB_UCHAR}, {"arm_crc32h", CB_USHORT}, {"arm_crc32w", CB_UINT32}, {"arm_crc32d", CB_ULLONG},
            {"arm_crc32cb", CB_UCHAR}, {"arm_crc32ch", CB_USHORT}, {"arm_crc32cw", CB_UINT32}, {"arm_crc32cd", CB_ULLONG},
        };
        for (size_t i = 0; i < sizeof crcs / sizeof *crcs; i++) {
            if (strcmp(key, crcs[i].name) != 0) continue;
            if (count != 2) return CB_UNSUPPORTED(p, "a call with the wrong number of arguments");
            if (!(args[0] = convert(p, cb_basic(CB_UINT32), args[0])) || !(args[1] = convert(p, cb_basic(crcs[i].arg), args[1])))
                return NULL;
            return builtin_node(p, crcs[i].name, cb_basic(CB_UINT32), args, 2);
        }
    }
    if (strncmp(key, "stdc_", 5) == 0) {
        const char *op = key + 5;
        const bool rot = strcmp(op, "rotate_left") == 0 || strcmp(op, "rotate_right") == 0;
        const bool same_ret = rot || strcmp(op, "bit_floor") == 0 || strcmp(op, "bit_ceil") == 0;
        const bool bool_ret = strcmp(op, "has_single_bit") == 0;
        const bool uint_ret = strcmp(op, "leading_zeros") == 0 || strcmp(op, "leading_ones") == 0 ||
                              strcmp(op, "trailing_zeros") == 0 || strcmp(op, "trailing_ones") == 0 ||
                              strcmp(op, "first_leading_zero") == 0 || strcmp(op, "first_leading_one") == 0 ||
                              strcmp(op, "first_trailing_zero") == 0 || strcmp(op, "first_trailing_one") == 0 ||
                              strcmp(op, "count_zeros") == 0 || strcmp(op, "count_ones") == 0 ||
                              strcmp(op, "bit_width") == 0;
        if (same_ret || bool_ret || uint_ret) {
            if (count != (rot ? 2u : 1u)) return CB_UNSUPPORTED(p, "a call with the wrong number of arguments");
            if (args[0]->type->kind != CB_T_INT || args[0]->type->is_signed)
                return CB_UNSUPPORTED(p, "a bit operation on a type that is not unsigned");
            if (rot && !(args[1] = convert(p, cb_basic(CB_UINT32), args[1]))) return NULL;
            const CbType *rt = same_ret ? args[0]->type : bool_ret ? cb_basic(CB_BOOL) : cb_basic(CB_UINT32);
            return builtin_node(p, key, rt, args, count);
        }
    }
    if (strcmp(key, "allow_runtime_check") == 0) {
        if (count != 1) return CB_UNSUPPORTED(p, "a call with the wrong number of arguments");
        return cb_int_node(p, cb_basic(CB_BOOL), 1);
    }
    if (strcmp(key, "clzg") == 0 || strcmp(key, "ctzg") == 0) {
        if (count != 1 && count != 2) return CB_UNSUPPORTED(p, "a call with the wrong number of arguments");
        if (args[0]->type->kind != CB_T_INT || args[0]->type->is_signed)
            return CB_UNSUPPORTED(p, "a bit count on a type that is not unsigned");
        if (count == 2 && !(args[1] = convert(p, cb_basic(CB_INT32), args[1]))) return NULL;
        return builtin_node(p, key, cb_basic(CB_INT32), args, count);
    }
    if (strcmp(key, "popcountg") == 0) {
        if (count != 1) return CB_UNSUPPORTED(p, "a call with the wrong number of arguments");
        if (args[0]->type->kind != CB_T_INT || args[0]->type->is_signed)
            return CB_UNSUPPORTED(p, "a bit count on a type that is not unsigned");
        return builtin_node(p, key, cb_basic(CB_INT32), args, 1);
    }
    if (strcmp(key, "expect_with_probability") == 0) {
        if (count != 3) return CB_UNSUPPORTED(p, "a call with the wrong number of arguments");
        if (!(args[0] = convert(p, cb_basic(CB_LONG), args[0])) || !(args[1] = convert(p, cb_basic(CB_LONG), args[1])) ||
            !(args[2] = convert(p, cb_basic(CB_FLOAT64), args[2]))) return NULL;
        if (!is_constant(args[1]) || !is_constant(args[2])) return CB_UNSUPPORTED(p, "an expected value that is computed");
        return args[0];
    }
    if (strcmp(key, "assume_aligned") == 0) {
        if (count != 2 && count != 3) return CB_UNSUPPORTED(p, "a call with the wrong number of arguments");
        if (!(args[0] = convert(p, cb_basic(CB_VOID_PTR), args[0])) || !(args[1] = convert(p, cb_basic(CB_ULONG), args[1]))) return NULL;
        if (count == 3 && !(args[2] = convert(p, cb_basic(CB_ULONG), args[2]))) return NULL;
        if (count == 3 && !is_constant(args[2])) return op_node(p, CB_OP_COMMA, cb_basic(CB_VOID_PTR), args[2], args[0]);
        return args[0];
    }
    if (strcmp(key, "prefetch") == 0) {
        if (count < 1 || count > 3) return CB_UNSUPPORTED(p, "a call with the wrong number of arguments");
        if (!(args[0] = convert(p, cb_basic(CB_VOID_PTR), args[0]))) return NULL;
        return NODE(p, CB_CAST, cb_basic(CB_VOID), args[0]);
    }
    if (strcmp(key, "verbose_trap") == 0) {
        if (count != 2) return CB_UNSUPPORTED(p, "a call with the wrong number of arguments");
        return builtin_node(p, "trap", cb_basic(CB_VOID), NULL, 0);
    }
    if (strcmp(key, "launder") == 0) {
        if (count != 1 || args[0]->type->kind != CB_T_POINTER) return CB_UNSUPPORTED(p, "a call with the wrong number of arguments");
        return args[0];
    }
    if (strcmp(key, "is_aligned") == 0 || strcmp(key, "align_up") == 0 || strcmp(key, "align_down") == 0) {
        if (count != 2) return CB_UNSUPPORTED(p, "a call with the wrong number of arguments");
        const CbType *t = args[0]->type;
        if (!cb_is_int(t) && t->kind != CB_T_POINTER) return CB_UNSUPPORTED(p, "an alignment check on another type");
        if (!(args[1] = convert(p, cb_basic(CB_ULONG), args[1]))) return NULL;
        return builtin_node(p, key, strcmp(key, "is_aligned") == 0 ? cb_basic(CB_BOOL) : t, args, 2);
    }
    if (strcmp(key, "huge_val") == 0 || strcmp(key, "inf") == 0) return float_node(p, cb_basic(CB_FLOAT64), (double)INFINITY);
    if (strcmp(key, "huge_valf") == 0 || strcmp(key, "inff") == 0) return float_node(p, cb_basic(CB_FLOAT32), (double)INFINITY);
    if (strcmp(key, "huge_vall") == 0 || strcmp(key, "infl") == 0) return float_node(p, cb_basic(CB_LDOUBLE), (double)INFINITY);
    n = libm_builtin(p, key, args, count, &matched);
    if (matched) return n;
    const BuiltinRow *row = bsearch(key, builtins, sizeof builtins / sizeof *builtins, sizeof *builtins, by_name);
    if (!row) return CB_UNSUPPORTED(p, "a function of the C compiler that is not translated");
    if (row->count != count) return CB_UNSUPPORTED(p, "a call with the wrong number of arguments");
    for (uint32_t i = 0; i < count; i++) if (!(args[i] = convert(p, cb_basic(row->param), args[i]))) return NULL;
    if (strcmp(key, "expect") == 0)
        return is_constant(args[1]) ? args[0] : CB_UNSUPPORTED(p, "an expected value that is computed");
    if (strcmp(key, "unpredictable") == 0) return args[0];
    if (strcmp(key, "is_constant_evaluated") == 0) return cb_int_node(p, cb_basic(CB_BOOL), 0);
    if (strcmp(key, "arm_nop") == 0) return NODE(p, CB_CAST, cb_basic(CB_VOID), cb_int_node(p, cb_basic(CB_INT32), 0));
    if (strcmp(key, "debugtrap") == 0 || strcmp(key, "arm_trap") == 0)
        return builtin_node(p, "trap", cb_basic(CB_VOID), NULL, 0);
    return builtin_node(p, row->name, cb_basic(row->result), args, count);
}

/* ---- Expressions ---- */

typedef ONE_VEC(CbNode *) Args;

static bool arguments(CbParser *p, Args *out) {        /* behind `(` */
    while (!cb_is(p, ')')) {
        CbNode *n = assignment(p);
        if (!n || !(n = value_of(p, n))) return false;
        *ONE_PUSH(p->arena, out) = n;
        if (!cb_accept(p, ',')) break;
    }
    return cb_expect(p, ')');
}

/* `list`: the function, a value of the type `t` or a pointer to one, and the arguments. */
static CbNode *call_with(CbParser *p, const CbType *t, const Args *list) {
    const Args args = *list;
    if (t->no_prototype && args.count > 1) return CB_UNSUPPORTED(p, "a call of a function without a parameter list");
    if (t->variadic) {
        if (args.count - 1 < t->param_count)
            return CB_UNSUPPORTED(p, "a call with the wrong number of arguments");
        for (uint32_t i = 1; i <= t->param_count; i++)
            if (!(args.items[i] = convert(p, t->params[i - 1], args.items[i]))) return NULL;
        for (uint32_t i = t->param_count + 1; i < args.count; i++) {
            CbNode *a = args.items[i];
            const CbType *at = a->type;
            if (at->kind == CB_T_BOOL || (at->kind == CB_T_INT && at->size < 4))
                a = convert(p, cb_promote(at), a);
            else if (at->kind == CB_T_FLOAT && at->size == 4)
                a = convert(p, cb_basic(CB_FLOAT64), a);
            if (!a) return NULL;
            args.items[i] = a;
        }
    } else {
        if (!t->no_prototype && args.count - 1 != t->param_count)
            return CB_UNSUPPORTED(p, "a call with the wrong number of arguments");
        for (uint32_t i = 1; i < args.count; i++)
            if (!(args.items[i] = convert(p, t->params[i - 1], args.items[i]))) return NULL;
    }
    if (t->of->kind == CB_T_RECORD && !cb_complete(p, t->of)) return NULL;
    CbNode *n = node(p, CB_CALL, t->of, args.items, args.count);
    const bool has_place = t->of->kind == CB_T_RECORD || t->of->kind == CB_T_VECTOR || t->of->kind == CB_T_OBJECT;
    n->index = has_place ? new_local(p, t->of) : UINT32_MAX;
    return n;
}

static CbNode *call(CbParser *p, CbNode *f) {
    if (f->kind == CB_ADDR && f->kids[0]->type->kind == CB_T_FUNC) f = f->kids[0];         /* `(&f)(x)` */
    const CbType *t = f->type->kind == CB_T_POINTER ? f->type->of : f->type;
    if (t->kind != CB_T_FUNC) return CB_UNSUPPORTED(p, "a call of a block, or of something that is no function");
    Args args = {0};
    *ONE_PUSH(p->arena, &args) = f;
    return arguments(p, &args) ? call_with(p, t, &args) : NULL;
}

typedef enum CbConv {
    CB_CONV_EXACT = 0,
    CB_CONV_PROMOTE,                     /* integer promotion -> int; float -> double / arm64 long double */
    CB_CONV_CONVERT,                     /* number -> number, T* <-> void*, null -> address, same-lanes vector */
    CB_CONV_BOOL,                        /* address -> _Bool (worse than T* -> void*) */
    CB_CONV_SPLAT,                       /* scalar number -> non-machine vector */
    CB_CONV_BAD
} CbConv;

static CbConv overload_rank(const CbNode *arg, const CbType *param) {
    const CbType *from = arg->type;
    if (cb_same_type(from, param)) return CB_CONV_EXACT;
    if (cb_is_int(from) && from->size < 4 && param->kind == CB_T_INT && param->is_signed && param->size == 4)
        return CB_CONV_PROMOTE;
    if (from->kind == CB_T_FLOAT && from->size == 4 && param->kind == CB_T_FLOAT && param->size == 8)
        return CB_CONV_PROMOTE;
    if (cb_is_number(from) && cb_is_number(param)) return CB_CONV_CONVERT;
    if (is_null(arg) && cb_is_address(param)) return CB_CONV_CONVERT;
    if (from->kind == CB_T_POINTER && param->kind == CB_T_POINTER &&
        (from->of->kind == CB_T_VOID || param->of->kind == CB_T_VOID))
        return CB_CONV_CONVERT;
    if (from->kind == CB_T_VECTOR && param->kind == CB_T_VECTOR && cb_same_lanes(from, param))
        return CB_CONV_CONVERT;
    if (cb_is_address(from) && param->kind == CB_T_BOOL) return CB_CONV_BOOL;
    if (param->kind == CB_T_VECTOR && !param->of_machine && cb_is_number(from)) return CB_CONV_SPLAT;
    return CB_CONV_BAD;
}

static bool better_overload(CbNode *const *args, const CbType *a, const CbType *b) {
    bool strictly = false;
    for (uint32_t k = 0; k < a->param_count; k++) {
        const CbConv ra = overload_rank(args[k], a->params[k]);
        const CbConv rb = overload_rank(args[k], b->params[k]);
        if (ra > rb) return false;
        if (ra < rb) strictly = true;
    }
    return strictly;
}

/* A call of one of several functions with a name, behind `(`: C overload resolution by implicit conversion rank. */
static CbNode *overloaded_call(CbParser *p, const CbBind *set) {
    const CbOverload *const list = set->overloads;
    const uint32_t count = set->index;
    Args args = {0};
    CbNode *f = node(p, CB_GLOBAL, NULL, NULL, 0);
    *ONE_PUSH(p->arena, &args) = f;
    if (!arguments(p, &args)) return NULL;
    ONE_VEC(const CbOverload *) viable = {0};
    for (uint32_t i = 0; i < count; i++) {
        const CbType *t = list[i].type;
        bool ok = !t->variadic && !t->no_prototype && t->param_count + 1 == args.count;
        for (uint32_t k = 0; ok && k < t->param_count; k++)
            ok = overload_rank(args.items[k + 1], t->params[k]) < CB_CONV_BAD;
        if (ok) *ONE_PUSH(p->arena, &viable) = &list[i];
    }
    if (!viable.count) return CB_UNSUPPORTED(p, "a call of an overloaded C function with arguments of other types");
    const CbOverload *best = viable.items[0];
    for (uint32_t i = 1; i < viable.count; i++)
        if (better_overload(args.items + 1, viable.items[i]->type, best->type)) best = viable.items[i];
    for (uint32_t i = 0; i < viable.count; i++)
        if (viable.items[i] != best && !better_overload(args.items + 1, best->type, viable.items[i]->type))
            return CB_UNSUPPORTED(p, "a call that fits two C functions of one name");
    f->type = best->type;
    f->text = best->name;
    f->op = 1;
    return call_with(p, best->type, &args);
}

static CbNode *c11_atomic_builtin(CbParser *p, StrView name, CbNode **args, uint32_t count) {
    StrView op = sv_make(name.ptr + 13, name.len - 13);   /* behind __c11_atomic_ */
    if (sv_eq_cstr(op, "thread_fence") || sv_eq_cstr(op, "signal_fence")) {
        if (count != 1) return CB_UNSUPPORTED(p, "a call with the wrong number of arguments");
        if (!(args[0] = convert(p, cb_basic(CB_INT32), args[0]))) return NULL;
        return builtin_node(p, sv_eq_cstr(op, "thread_fence") ? "c11_atomic_thread_fence" : "c11_atomic_signal_fence",
                            cb_basic(CB_VOID), args, 1);
    }
    if (sv_eq_cstr(op, "is_lock_free")) {
        if (count != 1) return CB_UNSUPPORTED(p, "a call with the wrong number of arguments");
        if (!(args[0] = convert(p, cb_basic(CB_ULONG), args[0]))) return NULL;
        if (is_constant(args[0])) {
            const uint64_t sz = args[0]->number;
            return cb_int_node(p, cb_basic(CB_BOOL), sz == 1 || sz == 2 || sz == 4 || sz == 8 || sz == 16);
        }
        return builtin_node(p, "c11_atomic_is_lock_free", cb_basic(CB_BOOL), args, 1);
    }
    if (count < 1 || args[0]->type->kind != CB_T_POINTER)
        return CB_UNSUPPORTED(p, "an atomic call without a pointer");
    const CbType *plain = cb_non_atomic(p, args[0]->type->of);
    if (!cb_complete(p, plain)) return NULL;
    if (plain->kind == CB_T_OBJECT || (!cb_is_scalar(plain) && plain->kind != CB_T_RECORD))
        return CB_UNSUPPORTED(p, "an atomic operation on this type");
    if (plain->size != 1 && plain->size != 2 && plain->size != 4 && plain->size != 8 && plain->size != 16)
        return CB_UNSUPPORTED(p, "an atomic type of unusual size");
    if (sv_eq_cstr(op, "init")) {
        if (count != 2) return CB_UNSUPPORTED(p, "a call with the wrong number of arguments");
        if (!(args[1] = convert(p, plain, args[1]))) return NULL;
        return builtin_node(p, "c11_atomic_init", cb_basic(CB_VOID), args, 2);
    }
    if (sv_eq_cstr(op, "load")) {
        if (count != 2) return CB_UNSUPPORTED(p, "a call with the wrong number of arguments");
        if (!(args[1] = convert(p, cb_basic(CB_INT32), args[1]))) return NULL;
        return c11_atomic_load_node(p, args[0], plain, args[1]);
    }
    if (sv_eq_cstr(op, "store")) {
        if (count != 3) return CB_UNSUPPORTED(p, "a call with the wrong number of arguments");
        if (!(args[1] = convert(p, plain, args[1])) || !(args[2] = convert(p, cb_basic(CB_INT32), args[2]))) return NULL;
        return builtin_node(p, "c11_atomic_store", cb_basic(CB_VOID), args, 3);
    }
    if (sv_eq_cstr(op, "exchange")) {
        if (count != 3) return CB_UNSUPPORTED(p, "a call with the wrong number of arguments");
        if (!(args[1] = convert(p, plain, args[1])) || !(args[2] = convert(p, cb_basic(CB_INT32), args[2]))) return NULL;
        CbNode *n = builtin_node(p, "c11_atomic_exchange", plain, args, 3);
        n->index = plain->kind == CB_T_RECORD ? new_local(p, plain) : UINT32_MAX;
        return n;
    }
    if (sv_eq_cstr(op, "compare_exchange_strong") || sv_eq_cstr(op, "compare_exchange_weak")) {
        if (count != 5) return CB_UNSUPPORTED(p, "a call with the wrong number of arguments");
        if (args[1]->type->kind != CB_T_POINTER) return CB_UNSUPPORTED(p, "an atomic compare-exchange without an expected pointer");
        if (!(args[2] = convert(p, plain, args[2])) || !(args[3] = convert(p, cb_basic(CB_INT32), args[3])) ||
            !(args[4] = convert(p, cb_basic(CB_INT32), args[4]))) return NULL;
        const char *tag = sv_eq_cstr(op, "compare_exchange_strong") ? "c11_atomic_compare_exchange_strong"
                                                                    : "c11_atomic_compare_exchange_weak";
        return builtin_node(p, tag, cb_basic(CB_BOOL), args, 5);
    }
    static const struct { const char *op, *tag; bool ptr_ok; } rmws[] = {
        {"fetch_add", "c11_atomic_fetch_add", true},
        {"fetch_sub", "c11_atomic_fetch_sub", true},
        {"fetch_and", "c11_atomic_fetch_and", false},
        {"fetch_or", "c11_atomic_fetch_or", false},
        {"fetch_xor", "c11_atomic_fetch_xor", false},
        {"fetch_nand", "c11_atomic_fetch_nand", false},
    };
    for (size_t i = 0; i < sizeof rmws / sizeof *rmws; i++) {
        if (!sv_eq_cstr(op, rmws[i].op)) continue;
        if (count != 3) return CB_UNSUPPORTED(p, "a call with the wrong number of arguments");
        const bool is_ptr = rmws[i].ptr_ok && plain->kind == CB_T_POINTER;
        if (!is_ptr && !cb_is_int(plain)) return CB_UNSUPPORTED(p, "an atomic arithmetic operation on this type");
        if (is_ptr && !has_stride(p, plain)) return CB_UNSUPPORTED(p, "an atomic arithmetic operation on an incomplete pointer");
        if (!(args[1] = convert(p, is_ptr ? cb_basic(CB_LONG) : plain, args[1])) ||
            !(args[2] = convert(p, cb_basic(CB_INT32), args[2]))) return NULL;
        return builtin_node(p, rmws[i].tag, plain, args, 3);
    }
    return CB_UNSUPPORTED(p, "a C11 atomic builtin that is not translated");
}

static CbNode *gcc_atomic_builtin(CbParser *p, StrView name, CbNode **args, uint32_t count) {
    StrView op = sv_make(name.ptr + 9, name.len - 9);   /* behind __atomic_ */
    if (sv_eq_cstr(op, "compare_exchange_n")) {
        if (count != 6) return CB_UNSUPPORTED(p, "a call with the wrong number of arguments");
        CbNode *weak_arg = convert(p, cb_basic(CB_BOOL), args[3]);
        if (!weak_arg) return NULL;
        const bool is_weak = is_constant(weak_arg) && weak_arg->number != 0;
        CbNode *fwd[5] = {args[0], args[1], args[2], args[4], args[5]};
        const char *c11 = is_weak ? "__c11_atomic_compare_exchange_weak" : "__c11_atomic_compare_exchange_strong";
        return c11_atomic_builtin(p, sv_from_cstr(c11), fwd, 5);
    }
    const char *mapped = NULL;
    if (sv_eq_cstr(op, "load_n")) mapped = "__c11_atomic_load";
    else if (sv_eq_cstr(op, "store_n")) mapped = "__c11_atomic_store";
    else if (sv_eq_cstr(op, "exchange_n")) mapped = "__c11_atomic_exchange";
    else if (sv_eq_cstr(op, "fetch_add")) mapped = "__c11_atomic_fetch_add";
    else if (sv_eq_cstr(op, "fetch_sub")) mapped = "__c11_atomic_fetch_sub";
    else if (sv_eq_cstr(op, "fetch_and")) mapped = "__c11_atomic_fetch_and";
    else if (sv_eq_cstr(op, "fetch_or")) mapped = "__c11_atomic_fetch_or";
    else if (sv_eq_cstr(op, "fetch_xor")) mapped = "__c11_atomic_fetch_xor";
    else if (sv_eq_cstr(op, "thread_fence")) mapped = "__c11_atomic_thread_fence";
    else if (sv_eq_cstr(op, "signal_fence")) mapped = "__c11_atomic_signal_fence";
    if (!mapped) return CB_UNKNOWN(p, "a name that no header declares");
    return c11_atomic_builtin(p, sv_from_cstr(mapped), args, count);
}

static bool header_decl_tls(CbParser *p, StrView name, bool *is_tls, bool *is_extern, bool *has_asm);

static CbNode *named(CbParser *p) {
    StrView name = cb_tok(p)->text;
    if (sv_starts_with_cstr(name, "__c11_atomic_") && cb_peek(p)->kind == CB_TOK_PUNCT && cb_peek(p)->punct == '(') {
        cb_next(p);
        cb_next(p);
        Args args = {0};
        return arguments(p, &args) ? c11_atomic_builtin(p, name, args.items, args.count) : NULL;
    }
    if (sv_starts_with_cstr(name, "__atomic_") && cb_peek(p)->kind == CB_TOK_PUNCT && cb_peek(p)->punct == '(') {
        cb_next(p);
        cb_next(p);
        Args args = {0};
        return arguments(p, &args) ? gcc_atomic_builtin(p, name, args.items, args.count) : NULL;
    }
    if (sv_starts_with_cstr(name, "__builtin_") && cb_peek(p)->kind == CB_TOK_PUNCT && cb_peek(p)->punct == '(') {
        cb_next(p);
        cb_next(p);
        Args args = {0};
        return arguments(p, &args) ? known_function(p, name, args.items, args.count) : NULL;
    }
    const CbBind *b = cb_find(p, name, false);
    if (!b && !p->failed) b = cb_overloads(p, name);
    if (!b) return p->failed ? NULL : CB_UNKNOWN(p, "a name that no header declares");
    if (b->kind == CB_BIND_OVERLOADS) {
        const CbBind set = *b;                         /* the list may move */
        cb_next(p);
        return cb_accept(p, '(') ? overloaded_call(p, &set) : CB_UNSUPPORTED(p, "an overloaded C function as a value");
    }
    if (b->overloaded) return CB_UNSUPPORTED(p, "an overloaded C function");
    CbNode *n;
    switch (b->kind) {
    case CB_BIND_PARAM: n = node(p, CB_PARAM, b->type, NULL, 0); n->index = b->index; break;
    case CB_BIND_LOCAL:
        n = node(p, CB_LOCAL, b->type, &b->value, b->value ? 1 : 0);
        n->index = b->index;
        break;
    case CB_BIND_VALUE:
        n = ONE_NEW(p->arena, CbNode);
        *n = *b->value;
        break;
    case CB_BIND_GLOBAL:
        if (b->why) return CB_UNSUPPORTED(p, b->why);
        n = node(p, CB_GLOBAL, b->type, NULL, 0);
        n->text = name;
        n->op = b->is_const ? 1 : 0;
        if (b->type->kind != CB_T_FUNC) {
            bool is_tls = false, is_extern = false, has_asm = false;
            if (header_decl_tls(p, name, &is_tls, &is_extern, &has_asm)) {
                if (!is_extern || has_asm || b->type->kind == CB_T_OBJECT)
                    return CB_UNSUPPORTED(p, "a thread-local variable");
                n->op |= 2;
            }
        }
        break;
    default: return CB_UNSUPPORTED(p, "a type where a value stands");
    }
    cb_next(p);
    return n;
}

static CbNode *size_of(CbParser *p, bool align) {      /* behind the word */
    const CbType *t;
    if (cb_is(p, '(')) {
        uint32_t at = p->at;
        cb_next(p);
        if (cb_starts_type(p)) {
            CbSpec spec;
            t = cb_type_name(p, &spec);
            if (!t || !cb_expect(p, ')')) return NULL;
            if (cb_is(p, '{')) return CB_UNSUPPORTED(p, "the size of a value in braces");
            if (!cb_complete(p, t)) return NULL;
            if (t->kind == CB_T_ARRAY && t->incomplete) return CB_UNSUPPORTED(p, "the size of an array without one");
            return cb_int_node(p, cb_basic(CB_ULONG), align ? t->align : t->size);
        }
        p->at = at;
    }
    if (p->failed) return NULL;
    const CbNode *n = cast_expression(p);
    if (!n || !cb_complete(p, n->type)) return NULL;
    if (n->kind == CB_MEMBER && n->kids[0]->type->fields[n->index].bits) return CB_UNSUPPORTED(p, "the size of a bit-field");
    if (align) return CB_UNSUPPORTED(p, "the alignment of a value");
    return cb_int_node(p, cb_basic(CB_ULONG), n->type->size);
}

static CbNode *offset_of(CbParser *p) {                /* behind the word */
    CbSpec spec;
    if (!cb_expect(p, '(')) return NULL;
    const CbType *t = cb_type_name(p, &spec);
    if (!t || !cb_expect(p, ',')) return NULL;
    uint64_t offset = 0;
    bool first = true;
    while (first || cb_is(p, '.') || cb_is(p, '[')) {
        if (!first && cb_accept(p, '[')) {
            const CbNode *n = cb_constant(p);
            if (!n || !cb_expect(p, ']')) return NULL;
            if (t->kind != CB_T_ARRAY) return CB_UNSUPPORTED(p, "an index into no array");
            t = t->of;
            offset += n->number * t->size;
            continue;
        }
        if (!first) cb_next(p);
        first = false;
        if (!cb_complete(p, t)) return NULL;
        uint32_t *steps, count = t->kind == CB_T_RECORD ? cb_field_path(p, t, cb_tok(p)->text, &steps) : 0;
        if (!count) return CB_UNKNOWN(p, "a field that its struct does not have");
        for (uint32_t i = 0; i < count; i++) { offset += t->fields[steps[i]].offset; t = t->fields[steps[i]].type; }
        cb_next(p);
    }
    return cb_expect(p, ')') ? cb_int_node(p, cb_basic(CB_ULONG), offset) : NULL;
}

/* `(a, b, 0, 5, -1)`: numbers of two vectors, of the second one behind those of the first. */
static CbNode *shuffled(CbParser *p) {
    Args args = {0};
    if (!cb_expect(p, '(') || !arguments(p, &args)) return NULL;
    CbNode *const *a = args.items;
    if (args.count < 3 || args.count > 66 || a[0]->type->kind != CB_T_VECTOR || !cb_same_lanes(a[0]->type, a[1]->type))
        return CB_UNSUPPORTED(p, "a choice from vectors in a form that is not read");
    unsigned char lanes[64];
    const uint32_t count = args.count - 2;
    for (uint32_t i = 0; i < count; i++) {
        const CbNode *n = a[i + 2];
        const bool any = n->kind == CB_INT && n->number == UINT64_MAX;
        if (n->kind != CB_INT || (!any && n->number >= a[0]->type->count * 2)) return CB_UNSUPPORTED(p, "a choice from vectors in a form that is not read");
        lanes[i] = any ? 0xff : (unsigned char)n->number;
    }
    const CbType *t = cb_vector(p, a[0]->type->of, count, false);
    return t ? shuffle(p, t, a, 2, lanes, count) : NULL;
}

/* Skips one unevaluated argument up to `,` or `)` at depth 0. */
static bool skip_arg(CbParser *p) {
    uint32_t depth = 0;
    while (cb_tok(p)->kind != CB_TOK_END) {
        if (!depth && (cb_is(p, ',') || cb_is(p, ')'))) return true;
        if (cb_is(p, '(') || cb_is(p, '[') || cb_is(p, '{')) depth++;
        else if (cb_is(p, ')') || cb_is(p, ']') || cb_is(p, '}')) depth--;
        cb_next(p);
    }
    return cb_expect(p, ')');
}

/* Words that begin an expression. */
static CbNode *word_expression(CbParser *p, const CbBind *b) {
    CbNode *n;
    switch (b->word) {
    case CB_W_SIZEOF: cb_next(p); return size_of(p, false);
    case CB_W_ALIGNOF: cb_next(p); return size_of(p, true);
    case CB_W_OFFSETOF: cb_next(p); return offset_of(p);
    case CB_W_EXTENSION: cb_next(p); return cast_expression(p);
    case CB_W_YES: case CB_W_NO: {
        bool yes = b->word == CB_W_YES;
        cb_next(p);
        return cb_int_node(p, cb_basic(CB_BOOL), yes);
    }
    case CB_W_CONSTANT_P:
        cb_next(p);
        if (!cb_expect(p, '(') || !(n = expression(p)) || !cb_expect(p, ')')) return NULL;
        return cb_int_node(p, cb_basic(CB_INT32), is_constant(n) || n->kind == CB_STRING);
    case CB_W_OBJECT_SIZE: {
        cb_next(p);
        if (!cb_expect(p, '(') || !(n = assignment(p)) || !(n = value_of(p, n)) || !cb_expect(p, ',')) return NULL;
        const CbNode *mode = cb_constant(p);
        if (!mode || !cb_expect(p, ')')) return NULL;
        uint64_t size = bytes_behind(n);
        return cb_int_node(p, cb_basic(CB_ULONG), size == UINT64_MAX && mode->number > 1 ? 0 : size);
    }
    case CB_W_BIT_CAST: {
        CbSpec spec;
        cb_next(p);
        if (!cb_expect(p, '(')) return NULL;
        const CbType *t = cb_type_name(p, &spec);
        if (!t || !cb_expect(p, ',') || !(n = assignment(p)) || !(n = value_of(p, n)) || !cb_expect(p, ')')) return NULL;
        return bits(p, t, n);
    }
    case CB_W_ASTYPE: {
        CbSpec spec;
        cb_next(p);
        if (!cb_expect(p, '(') || !(n = assignment(p)) || !(n = value_of(p, n)) || !cb_expect(p, ',')) return NULL;
        const CbType *t = cb_type_name(p, &spec);
        if (!t || !cb_expect(p, ')')) return NULL;
        return bits(p, t, n);
    }
    case CB_W_TYPES_COMPAT: {
        CbSpec s1, s2;
        cb_next(p);
        if (!cb_expect(p, '(')) return NULL;
        const CbType *t1 = cb_type_name(p, &s1);
        if (!t1 || !cb_expect(p, ',')) return NULL;
        const CbType *t2 = cb_type_name(p, &s2);
        if (!t2 || !cb_expect(p, ')')) return NULL;
        return cb_int_node(p, cb_basic(CB_INT32), cb_same_type(t1, t2));
    }
    case CB_W_CHOOSE_EXPR: {
        cb_next(p);
        if (!cb_expect(p, '(')) return NULL;
        const CbNode *cond = cb_constant(p);
        if (!cond || !cb_expect(p, ',')) return NULL;
        if (cond->kind != CB_INT) return CB_UNSUPPORTED(p, "a choice whose condition is no integer");
        if (cond->number) {
            n = assignment(p);
            if (!n || !cb_expect(p, ',') || !skip_arg(p) || !cb_expect(p, ')')) return NULL;
            return n;
        }
        if (!skip_arg(p) || !cb_expect(p, ',')) return NULL;
        n = assignment(p);
        return n && cb_expect(p, ')') ? n : NULL;
    }
    case CB_W_ASSUME:
        cb_next(p);
        if (!cb_expect(p, '(') || !skip_arg(p) || !cb_expect(p, ')')) return NULL;
        return NODE(p, CB_CAST, cb_basic(CB_VOID), cb_int_node(p, cb_basic(CB_INT32), 0));
    case CB_W_SHUFFLE: cb_next(p); return shuffled(p);
    case CB_W_CONVERT_VECTOR: {
        CbSpec spec;
        cb_next(p);
        if (!cb_expect(p, '(') || !(n = assignment(p)) || !(n = value_of(p, n)) || !cb_expect(p, ',')) return NULL;
        const CbType *t = cb_type_name(p, &spec);
        if (!t || !cb_expect(p, ')')) return NULL;
        if (n->type->kind != CB_T_VECTOR || t->kind != CB_T_VECTOR || n->type->count != t->count)
            return CB_UNSUPPORTED(p, "a vector conversion between types that do not fit");
        return cb_same_lanes(t, n->type) ? n : NODE(p, CB_CONVERT, t, n);
    }
    case CB_W_ASM: return CB_UNSUPPORTED(p, "assembler");
    case CB_W_BAD: return CB_UNSUPPORTED(p, b->why);
    default: return CB_UNSUPPORTED(p, "code in a form that is not read");
    }
}

static CbNode *statement_expression(CbParser *p) {     /* at `{`, behind `(` */
    CbNode *b = block(p);
    if (!b || !cb_expect(p, ')')) return NULL;
    const CbType *t = cb_basic(CB_VOID);
    if (b->kid_count && b->kids[b->kid_count - 1]->kind == CB_EXPR) {
        CbNode *last = b->kids[b->kid_count - 1], *v = value_of(p, last->kids[0]);
        if (!v) return NULL;
        if (v->type->kind == CB_T_RECORD || v->type->kind == CB_T_VECTOR || v->type->kind == CB_T_OBJECT)
            return CB_UNSUPPORTED(p, "a block of statements whose value is a struct or an object");
        *last = *NODE(p, CB_EXPR, v->type, v);
        t = v->type;
    }
    return NODE(p, CB_STMT_EXPR, t, b);
}

static CbNode *primary(CbParser *p) {
    const CbTok *t = cb_tok(p);
    CbNode *n;
    switch (t->kind) {
    case CB_TOK_NUMBER: cb_next(p); return number_literal(p, t->text);
    case CB_TOK_CHAR: cb_next(p); return char_literal(p, t->text);
    case CB_TOK_STRING: return string_literal(p);
    case CB_TOK_NAME: {
        const CbBind *b = cb_find(p, t->text, false);
        if (!b && p->failed) return NULL;
        return b && b->kind == CB_BIND_WORD ? word_expression(p, b) : named(p);
    }
    default: break;
    }
    if (cb_is(p, '[')) return CB_UNSUPPORTED(p, "a message to an Objective-C object");
    if (cb_is(p, '@')) return CB_UNSUPPORTED(p, "an Objective-C literal or statement");
    if (cb_is(p, '^')) return CB_UNSUPPORTED(p, "a block");
    if (!cb_expect(p, '(')) return NULL;
    if (cb_is(p, '{')) return statement_expression(p);
    n = expression(p);
    return n && cb_expect(p, ')') ? n : NULL;
}

static CbNode *step(CbParser *p, CbNode *a, bool up, bool old_value) {
    return assign(p, up ? CB_OP_ADD : CB_OP_SUB, a, cb_int_node(p, cb_basic(CB_INT32), 1), old_value);
}

static CbNode *postfix(CbParser *p, CbNode *n) {
    while (n && cb_tok(p)->kind == CB_TOK_PUNCT) {
        if (cb_accept(p, '[')) {
            CbNode *i = expression(p);
            n = i && cb_expect(p, ']') ? indexed(p, n, i) : NULL;
        } else if (cb_accept(p, '(')) {
            n = call(p, n);
        } else if (cb_is(p, '.') || cb_is(p, CB_P2('-', '>'))) {
            bool arrow = !cb_is(p, '.');
            cb_next(p);
            StrView name = cb_tok(p)->text;
            if (cb_tok(p)->kind != CB_TOK_NAME) return CB_UNSUPPORTED(p, "code in a form that is not read");
            cb_next(p);
            n = member(p, arrow ? deref(p, n) : n, name);
        } else if (cb_accept(p, CB_P2('+', '+'))) {
            n = step(p, n, true, true);
        } else if (cb_accept(p, CB_P2('-', '-'))) {
            n = step(p, n, false, true);
        } else {
            break;
        }
    }
    return n;
}

static CbNode *type_cast(CbParser *p) {                /* behind `(`, at a type */
    CbSpec spec;
    const CbType *t = cb_type_name(p, &spec);
    if (!t || !cb_expect(p, ')')) return NULL;
    if (cb_is(p, '{')) {
        CbNode *n = braces(p, t);
        if (!n) return NULL;
        if (n->kind != CB_COMPOUND) return n;          /* `(int){0}` */
        n->index = new_local(p, n->type);
        return postfix(p, n);
    }
    CbNode *n = cast_expression(p);
    if (!n || !(n = value_of(p, n))) return NULL;
    if (!spec.bridged) {
        if ((t->kind == CB_T_OBJECT) != (n->type->kind == CB_T_OBJECT) && cb_is_scalar(t) && !is_null(n))
            return CB_UNSUPPORTED(p, "a cast between a pointer and an object without a bridge");
        return cast(p, t, n);
    }
    const CbType *from = n->type;
    n = NODE(p, CB_CAST, t, n);
    n->op = spec.bridge;
    if (!cb_is_address(t) || !cb_is_address(from)) return CB_UNSUPPORTED(p, "a bridge cast of something that is no pointer");
    if (spec.bridge == CB_BRIDGE_TRANSFER) n->index = new_local(p, cb_basic(CB_ID));
    return n;
}

static CbNode *cast_expression(CbParser *p) {
    if (!cb_enter(p)) return NULL;
    CbNode *n;
    if (cb_accept(p, '(')) {
        if (cb_starts_type(p)) {
            n = type_cast(p);
            cb_leave(p);
            return n;
        }
        if (p->failed) return NULL;
        p->at--;
    }
    if (cb_accept(p, '+')) {
        n = cast_expression(p);
        if (n && (n = value_of(p, n))) n = cast(p, cb_promote(n->type), n);
    } else if (cb_accept(p, '-')) n = unary(p, CB_OP_NEG, cast_expression(p));
    else if (cb_accept(p, '~')) n = unary(p, CB_OP_NOT, cast_expression(p));
    else if (cb_accept(p, '!')) n = unary(p, CB_OP_LNOT, cast_expression(p));
    else if (cb_accept(p, '*')) n = deref(p, cast_expression(p));
    else if (cb_accept(p, '&')) n = address_of(p, cast_expression(p));
    else if (cb_accept(p, CB_P2('+', '+'))) n = step(p, cast_expression(p), true, false);
    else if (cb_accept(p, CB_P2('-', '-'))) n = step(p, cast_expression(p), false, false);
    else n = postfix(p, primary(p));
    cb_leave(p);
    return n;
}

/* Precedence of a binary operator, 0: none; its CbOp in *op. */
static int precedence(const CbParser *p, CbOp *op) {
    if (cb_tok(p)->kind != CB_TOK_PUNCT) return 0;
    switch (cb_tok(p)->punct) {
    case '*': *op = CB_OP_MUL; return 10;
    case '/': *op = CB_OP_DIV; return 10;
    case '%': *op = CB_OP_REM; return 10;
    case '+': *op = CB_OP_ADD; return 9;
    case '-': *op = CB_OP_SUB; return 9;
    case CB_P2('<', '<'): *op = CB_OP_SHL; return 8;
    case CB_P2('>', '>'): *op = CB_OP_SHR; return 8;
    case '<': *op = CB_OP_LT; return 7;
    case '>': *op = CB_OP_GT; return 7;
    case CB_P2('<', '='): *op = CB_OP_LE; return 7;
    case CB_P2('>', '='): *op = CB_OP_GE; return 7;
    case CB_P2('=', '='): *op = CB_OP_EQ; return 6;
    case CB_P2('!', '='): *op = CB_OP_NE; return 6;
    case '&': *op = CB_OP_AND; return 5;
    case '^': *op = CB_OP_XOR; return 4;
    case '|': *op = CB_OP_OR; return 3;
    case CB_P2('&', '&'): *op = CB_OP_LAND; return 2;
    case CB_P2('|', '|'): *op = CB_OP_LOR; return 1;
    default: return 0;
    }
}

static CbNode *operators(CbParser *p, int least) {
    CbNode *a = cast_expression(p);
    CbOp op = CB_OP_NONE;
    for (int level; a && (level = precedence(p, &op)) >= least && level;) {
        CbOp now = op;
        cb_next(p);
        a = binary(p, now, a, operators(p, level + 1));
    }
    return a;
}

static CbOp assignment_operator(const CbParser *p) {
    if (cb_tok(p)->kind != CB_TOK_PUNCT) return CB_OP_NONE;
    switch (cb_tok(p)->punct) {
    case CB_P2('+', '='): return CB_OP_ADD;
    case CB_P2('-', '='): return CB_OP_SUB;
    case CB_P2('*', '='): return CB_OP_MUL;
    case CB_P2('/', '='): return CB_OP_DIV;
    case CB_P2('%', '='): return CB_OP_REM;
    case CB_P2('&', '='): return CB_OP_AND;
    case CB_P2('|', '='): return CB_OP_OR;
    case CB_P2('^', '='): return CB_OP_XOR;
    case CB_P3('<', '<', '='): return CB_OP_SHL;
    case CB_P3('>', '>', '='): return CB_OP_SHR;
    default: return CB_OP_NONE;
    }
}

static CbNode *assignment(CbParser *p) {
    if (!cb_enter(p)) return NULL;
    CbNode *a = operators(p, 1);
    if (a && cb_accept(p, '?')) {
        if (cb_is(p, ':')) return CB_UNSUPPORTED(p, "a condition without its middle part");
        CbNode *yes = expression(p);
        if (!yes || !cb_expect(p, ':')) return NULL;
        a = conditional(p, a, yes, assignment(p));     /* C would stop in front of an assignment; no program has one */
    } else if (a) {
        CbOp op = assignment_operator(p);
        if (op || cb_is(p, '=')) {
            cb_next(p);
            a = assign(p, op, a, assignment(p), false);
        }
    }
    cb_leave(p);
    return a;
}

static CbNode *expression(CbParser *p) {
    CbNode *a = assignment(p);
    while (a && cb_accept(p, ',')) a = binary(p, CB_OP_COMMA, a, assignment(p));
    return a;
}

CbNode *cb_expr_until(CbParser *p, uint32_t close) {
    CbNode *n = expression(p);
    return n && cb_expect(p, close) ? n : NULL;
}

CbNode *cb_constant(CbParser *p) {
    CbNode *n = assignment(p);
    if (!n) return NULL;
    return is_constant(n) ? n : CB_UNSUPPORTED(p, "a constant that is not known here");
}

CbNode *cb_try_constant(CbParser *p, const CbType *type) {
    if (cb_is(p, '{')) return NULL;
    CbNode *n = assignment(p);
    if (!n || !is_constant(n)) return NULL;
    return cast(p, type, n);
}

/* ---- Statements ---- */

static CbNode *statement(CbParser *p);

static CbNode *condition(CbParser *p, CbNode *n) {
    if (!n || !(n = value_of(p, n))) return NULL;
    return cb_is_scalar(n->type) ? n : CB_UNSUPPORTED(p, "a condition that is no number");
}
static CbNode *paren_condition(CbParser *p) {
    return cb_expect(p, '(') ? condition(p, cb_expr_until(p, ')')) : NULL;
}
static CbNode *nothing(CbParser *p) { return node(p, CB_BLOCK, NULL, NULL, 0); }

/* One variable, at the token behind its declarator. NULL without a refusal: it needs no code. */
static CbNode *variable(CbParser *p, const CbSpec *spec, const CbDeclarator *d) {
    const CbType *t = d->type;
    CbNode *value = NULL;
    if (spec->is_static || spec->is_extern) {
        if (!spec->is_static || !d->is_const || !cb_is_number(t) || !cb_accept(p, '='))
            return CB_UNSUPPORTED(p, "a static variable");
        if (!(value = cb_try_constant(p, t))) return CB_UNSUPPORTED(p, "a static variable");
        cb_bind(p, d->name, false, CB_BIND_VALUE, t)->value = value;
        return NULL;
    }
    if (!cb_complete(p, t)) return NULL;
    uint32_t local = new_local(p, t);
    if (!spec->is_auto) cb_bind(p, d->name, false, CB_BIND_LOCAL, t)->index = local;      /* visible in its own value */
    if (cb_accept(p, '=')) {
        if (cb_is(p, '{') && !spec->is_auto) value = braces(p, t);
        else if (t->kind == CB_T_ARRAY) return CB_UNSUPPORTED(p, "an array that starts as a string");
        else if ((value = assignment(p))) value = spec->is_auto ? value_of(p, value) : convert(p, t, value);
        if (!value) return NULL;
        t = value->kind == CB_COMPOUND || spec->is_auto ? value->type : t;
    } else if (spec->is_auto) return CB_UNSUPPORTED(p, "a declaration without a type");
    if (t->kind == CB_T_VOID || t->kind == CB_T_FUNC || (t->kind == CB_T_ARRAY && t->incomplete))
        return CB_UNSUPPORTED(p, "a variable without a size");
    p->locals.items[local] = t;
    if (d->align > t->align) return CB_UNSUPPORTED(p, "a variable with an alignment of its own");
    if (value && d->is_const && !t->is_atomic && is_constant(value)) {
        CbBind *b = cb_bind(p, d->name, false, CB_BIND_LOCAL, t);
        b->index = local;
        b->value = value;
    } else if (t != d->type) {
        cb_bind(p, d->name, false, CB_BIND_LOCAL, t)->index = local;
    }
    CbNode *n = value ? NODE(p, CB_DECL, t, value) : node(p, CB_DECL, t, NULL, 0);
    n->index = local;
    return n;
}

typedef ONE_VEC(CbNode *) Nodes;

static bool declaration(CbParser *p, Nodes *out) {
    for (uint32_t i = p->at; p->toks[i].kind != CB_TOK_END; i++) {
        const CbTok *t = &p->toks[i];
        if (t->kind == CB_TOK_PUNCT &&
            (t->punct == ';' || t->punct == '=' || t->punct == '{' || t->punct == '(' || t->punct == ')'))
            break;
        if (t->kind == CB_TOK_NAME && (sv_eq_cstr(t->text, "_Thread_local") || sv_eq_cstr(t->text, "__thread")))
            return cb_no(p, ONE_WHY_UNSUPPORTED, "a thread-local variable");
    }
    CbSpec spec;
    if (!cb_specifiers(p, &spec)) return false;
    if (cb_accept(p, ';')) return true;
    do {
        CbDeclarator d;
        if (!cb_declarator(p, &spec, &d)) return false;
        if (!d.name.len) return cb_no(p, ONE_WHY_UNSUPPORTED, "a declaration in a form that is not read");
        if (spec.is_typedef) {
            if (d.align) return cb_no(p, ONE_WHY_UNSUPPORTED, "a type with an alignment of its own");
            cb_bind(p, d.name, false, CB_BIND_TYPE, d.type);
            continue;
        }
        if (d.type->kind == CB_T_FUNC) {
            if (spec.is_static || cb_is(p, '{'))
                return cb_no(p, ONE_WHY_UNSUPPORTED, "a function that is declared inside another one");
            CbBind *b = cb_bind(p, d.name, false, CB_BIND_GLOBAL, d.type);
            b->is_const = d.is_const;
            b->overloaded = d.overloaded;
            continue;
        }
        CbNode *n = variable(p, &spec, &d);
        if (p->failed) return false;
        if (n) *ONE_PUSH(p->arena, out) = n;
    } while (cb_accept(p, ','));
    return cb_expect(p, ';');
}

static const CbBind *word_here(CbParser *p) {
    const CbBind *b = cb_tok(p)->kind == CB_TOK_NAME ? cb_find(p, cb_tok(p)->text, false) : NULL;
    return b && b->kind == CB_BIND_WORD ? b : NULL;
}

static CbNode *body_of_loop(CbParser *p) {
    p->loops++;
    p->breakable++;
    p->has_loop = true;
    CbNode *n = statement(p);
    p->loops--;
    p->breakable--;
    return n;
}

static CbNode *for_statement(CbParser *p) {
    uint32_t scope = cb_scope(p);
    CbNode *init = nothing(p), *test = nothing(p), *step_ = nothing(p);
    if (!cb_expect(p, '(')) return NULL;
    if (!cb_accept(p, ';')) {
        if (cb_starts_type(p)) {
            Nodes list = {0};
            if (!declaration(p, &list)) return NULL;
            init = node(p, CB_BLOCK, NULL, list.items, list.count);
        } else if (p->failed || !(init = cb_expr_until(p, ';'))) return NULL;
        else init = NODE(p, CB_EXPR, init->type, init);
    }
    if (!cb_accept(p, ';') && !(test = condition(p, cb_expr_until(p, ';')))) return NULL;
    if (!cb_accept(p, ')')) {
        if (!(step_ = cb_expr_until(p, ')'))) return NULL;
        step_ = NODE(p, CB_EXPR, step_->type, step_);
    }
    CbNode *body = body_of_loop(p);
    cb_end_scope(p, scope);
    return body ? NODE(p, CB_FOR, NULL, init, test, step_, body) : NULL;
}

static CbNode *do_statement(CbParser *p) {
    CbNode *body = body_of_loop(p);
    const CbBind *w = body ? word_here(p) : NULL;
    if (!w || w->word != CB_W_WHILE) return p->failed ? NULL : CB_UNSUPPORTED(p, "code in a form that is not read");
    cb_next(p);
    CbNode *test = paren_condition(p);
    return test && cb_expect(p, ';') ? NODE(p, CB_DO, NULL, body, test) : NULL;
}

static CbNode *if_statement(CbParser *p) {
    CbNode *test = paren_condition(p), *yes = test ? statement(p) : NULL;
    if (!yes) return NULL;
    const CbBind *w = word_here(p);
    if (!w || w->word != CB_W_ELSE) return p->failed ? NULL : NODE(p, CB_IF, NULL, test, yes);
    cb_next(p);
    CbNode *no = statement(p);
    return no ? NODE(p, CB_IF, NULL, test, yes, no) : NULL;
}

static CbNode *switch_statement(CbParser *p) {
    if (!cb_expect(p, '(')) return NULL;
    CbNode *value = condition(p, cb_expr_until(p, ')'));
    if (!value) return NULL;
    if (!cb_is_int(value->type)) return CB_UNSUPPORTED(p, "a switch over something that is no integer");
    value = cast(p, cb_promote(value->type), value);
    const uint32_t outside = p->cases;
    p->breakable++;
    p->switches++;
    CbNode *body = statement(p);
    p->breakable--;
    p->switches--;
    p->cases = outside;
    return body ? NODE(p, CB_SWITCH, NULL, value, body) : NULL;
}

static CbNode *case_label(CbParser *p, bool is_default) {
    CbNode *n = node(p, CB_CASE, NULL, NULL, 0);
    if (!p->switches) return CB_UNSUPPORTED(p, "a case outside of a switch");
    n->op = is_default;
    p->cases++;
    if (!is_default) {
        const CbNode *v = cb_constant(p);
        if (!v) return NULL;
        if (v->kind != CB_INT) return CB_UNSUPPORTED(p, "a case that is no integer");
        if (cb_is(p, CB_P3('.', '.', '.'))) return CB_UNSUPPORTED(p, "a case with a range");
        n->number = v->number;
    }
    return cb_expect(p, ':') ? n : NULL;
}

static CbNode *return_statement(CbParser *p) {
    CbNode *n;
    bool is_void = p->result->kind == CB_T_VOID;
    if (cb_accept(p, ';')) return is_void ? node(p, CB_RETURN, NULL, NULL, 0) : CB_UNSUPPORTED(p, "a return without a value");
    if (!(n = expression(p))) return NULL;
    if (is_void && n->type->kind != CB_T_VOID) return CB_UNSUPPORTED(p, "a value returned from a function without a result");
    if (!is_void) n = convert(p, p->result, n);
    return n && cb_expect(p, ';') ? NODE(p, CB_RETURN, NULL, n) : NULL;
}

/* Accept only the single instruction, with no operands, labels or clobbers. */
static CbNode *asm_statement(CbParser *p) {
    cb_next(p);
    const StrView word = cb_tok(p)->text;
    if (sv_eq_cstr(word, "volatile") || sv_eq_cstr(word, "__volatile") || sv_eq_cstr(word, "__volatile__"))
        cb_next(p);
    if (!cb_accept(p, '(') || !sv_eq_cstr(cb_tok(p)->text, "\"yield\"")) return CB_UNSUPPORTED(p, "assembler");
    cb_next(p);
    if (!cb_accept(p, ')') || !cb_accept(p, ';')) return CB_UNSUPPORTED(p, "assembler");
    CbNode *hint = builtin_node(p, "yield_hint", cb_basic(CB_VOID), NULL, 0);
    return NODE(p, CB_EXPR, hint->type, hint);
}

static CbNode *word_statement(CbParser *p, const CbBind *b) {
    CbWord w = b->word;
    switch (w) {
    case CB_W_IF: cb_next(p); return if_statement(p);
    case CB_W_FOR: cb_next(p); return for_statement(p);
    case CB_W_DO: cb_next(p); return do_statement(p);
    case CB_W_SWITCH: cb_next(p); return switch_statement(p);
    case CB_W_RETURN: cb_next(p); return return_statement(p);
    case CB_W_WHILE: {
        cb_next(p);
        CbNode *test = paren_condition(p), *body = test ? body_of_loop(p) : NULL;
        return body ? NODE(p, CB_WHILE, NULL, test, body) : NULL;
    }
    case CB_W_CASE: case CB_W_DEFAULT: cb_next(p); return case_label(p, w == CB_W_DEFAULT);
    case CB_W_BREAK: case CB_W_CONTINUE:
        cb_next(p);
        if (!(w == CB_W_BREAK ? p->breakable : p->loops)) return CB_UNSUPPORTED(p, "a break outside of a loop");
        return cb_expect(p, ';') ? node(p, w == CB_W_BREAK ? CB_BREAK : CB_CONTINUE, NULL, NULL, 0) : NULL;
    case CB_W_STATIC_ASSERT:
        cb_next(p);
        return cb_skip_parens(p) && cb_expect(p, ';') ? nothing(p) : NULL;
    case CB_W_ASM: return asm_statement(p);
    case CB_W_BAD: return CB_UNSUPPORTED(p, b->why);
    default: return CB_UNSUPPORTED(p, "code in a form that is not read");      /* an `else` without its `if` */
    }
}

/* `__attribute__((fallthrough));` */
static bool only_attributes(CbParser *p) {
    const CbBind *b = word_here(p);
    if (!b || b->word != CB_W_ATTRIBUTE) return false;
    uint32_t at = p->at, align = 0;
    bool packed = false, overloaded = false;
    if (cb_attributes(p, &align, &packed, &overloaded) && cb_accept(p, ';')) return true;
    p->at = at;
    return false;
}

static CbNode *unmarked_statement(CbParser *p) {
    if (only_attributes(p)) return nothing(p);
    if (cb_is(p, '{')) return block(p);
    if (cb_accept(p, ';')) return nothing(p);
    const CbBind *b = word_here(p);
    if (b && (b->word >= CB_W_IF)) return word_statement(p, b);
    if (p->failed) return NULL;
    CbNode *n = cb_expr_until(p, ';');
    return n ? NODE(p, CB_EXPR, n->type, n) : NULL;
}

static CbNode *simple_statement(CbParser *p) {
    const uint32_t before = p->cases;
    CbNode *n = unmarked_statement(p);
    if (n && cb_nests(n)) n->op = p->cases != before;
    return n;
}

/* A label belongs to the statement behind it: both together are a BLOCK. */
static CbNode *statement(CbParser *p) {
    if (!cb_enter(p)) return NULL;
    CbNode *n = simple_statement(p);
    if (n && n->kind == CB_CASE) {
        CbNode *next = statement(p);
        n = next ? NODE(p, CB_BLOCK, NULL, n, next) : NULL;
        if (n) n->op = 1;
    }
    cb_leave(p);
    return n;
}

static CbNode *block(CbParser *p) {
    uint32_t scope = cb_scope(p);
    Nodes list = {0};
    if (!cb_expect(p, '{') || !cb_enter(p)) return NULL;
    while (!cb_accept(p, '}')) {
        if (cb_tok(p)->kind == CB_TOK_END) { cb_expect(p, '}'); return NULL; }
        if (only_attributes(p)) continue;
        if (cb_starts_type(p)) {
            if (!declaration(p, &list)) return NULL;
            continue;
        }
        if (p->failed) return NULL;
        CbNode *n = simple_statement(p);
        if (!n) return NULL;
        *ONE_PUSH(p->arena, &list) = n;
    }
    cb_end_scope(p, scope);
    cb_leave(p);
    return node(p, CB_BLOCK, NULL, list.items, list.count);
}

/* ---- The function ---- */

static bool head(CbParser *p, CbDeclarator *d) {
    CbSpec spec;
    if (!cb_specifiers(p, &spec) || !cb_declarator(p, &spec, d)) return false;
    if (d->type->kind != CB_T_FUNC || !cb_is(p, '{')) return cb_no(p, ONE_WHY_UNKNOWN, "no body in the header");
    if (d->type->variadic) return cb_no(p, ONE_WHY_UNSUPPORTED, "a variable number of arguments");
    if (d->overloaded) return cb_no(p, ONE_WHY_UNSUPPORTED, "an overloaded C function");
    if (!cb_complete(p, d->type->of)) return false;
    if (d->type->of->kind == CB_T_RECORD && cb_holds_object(d->type->of))
        return cb_no(p, ONE_WHY_UNSUPPORTED, "a struct that holds objects");
    for (uint32_t i = 0; i < d->type->param_count; i++)
        if (!cb_complete(p, d->type->params[i])) return false;
    return true;
}

/* Checks whether a header variable declaration carries `_Thread_local` / `__thread`,
 * `extern`, or an `asm` symbol rename in its top-level declaration specifiers. */
static bool header_decl_tls(CbParser *p, StrView name, bool *is_tls, bool *is_extern, bool *has_asm) {
    *is_tls = false;
    *is_extern = false;
    *has_asm = false;
    CbText text;
    if (!dcl_c_text(p->cx, p->func, name, CB_ORDINARY, &text) || !text.text.ptr) return false;
    const char *s = text.text.ptr, *end = s + text.text.len;
    uint32_t depth = 0;
    bool line_start = true, in_init = false;
    while (s < end) {
        char c = *s;
        if (c == '\n') { line_start = true; s++; continue; }
        if (c == ' ' || c == '\t' || c == '\r' || c == '\f' || c == '\v') { s++; continue; }
        if (c == '#' && line_start) {
            while (s < end && *s != '\n') s++;
            continue;
        }
        line_start = false;
        if (c == '"' || c == '\'') {
            char q = *s++;
            while (s < end && *s != q) s += (*s == '\\' && end - s > 1) ? 2 : 1;
            if (s < end) s++;
            continue;
        }
        if (c == '(' || c == '[' || c == '{') { depth++; s++; continue; }
        if (c == ')' || c == ']' || c == '}') { if (depth) depth--; s++; continue; }
        if (!depth && c == ';') break;
        if (!depth && c == '=') { in_init = true; s++; continue; }
        if (!depth && c == ',') { in_init = false; s++; continue; }
        if (name_char(c)) {
            const char *start = s;
            while (s < end && name_char(*s)) s++;
            if (!depth && !in_init) {
                StrView w = sv_make(start, (uint32_t)(s - start));
                if (sv_eq_cstr(w, "_Thread_local") || sv_eq_cstr(w, "__thread")) *is_tls = true;
                else if (sv_eq_cstr(w, "extern")) *is_extern = true;
                else if (sv_eq_cstr(w, "asm") || sv_eq_cstr(w, "__asm") || sv_eq_cstr(w, "__asm__")) *has_asm = true;
            }
            continue;
        }
        s++;
    }
    return *is_tls;
}

static void allow_tls_word(CbParser *p, const char *word) {
    if (!p->file.cap) return;
    StrView name = sv_from_cstr(word);
    uint32_t i = sv_hash(name) & (p->file.cap - 1);
    while (p->file.slots[i].name.ptr && !(p->file.slots[i].space == 0 && sv_eq(p->file.slots[i].name, name)))
        i = (i + 1) & (p->file.cap - 1);
    if (!p->file.slots[i].bind) return;
    CbBind *b = &p->binds.items[p->file.slots[i].bind - 1];
    if (b->kind == CB_BIND_WORD && b->word == CB_W_BAD_TYPE) {
        b->word = CB_W_IGNORED;
        b->why = NULL;
    }
}

static const CbBody *parse_text(OneCx *cx, const Dcl *func, StrView name) {
    CbParser parser, *p = &parser;
    cb_parser_init(p, cx, func);
    allow_tls_word(p, "_Thread_local");
    allow_tls_word(p, "__thread");
    CbText text;
    const uint32_t mark = one_mark(cx);
    if (!dcl_c_text(cx, func, name, CB_ORDINARY, &text))
        return one_clean_since(cx, mark) ? CB_UNKNOWN(p, "its text is not known") : NULL;
    if (text.fp == CB_FP_OTHER) return CB_UNSUPPORTED(p, "a pragma that may change the code");
    bool apart = text.fp == CB_FP_APART;
    p->pack = text.pack;
    CbDeclarator d;
    if (!tokenize(p, text.text, &p->toks, &apart) || !head(p, &d)) return NULL;
    p->file_text = false;
    p->result = d.type->of;
    if (d.name.len) {
        const CbType *str = cb_array(p, cb_basic(CB_CHAR), (uint64_t)d.name.len + 1, false);
        if (!str) return NULL;
        CbNode *fn = node(p, CB_STRING, str, NULL, 0);
        fn->text = d.name;
        cb_bind(p, sv_from_cstr("__func__"), false, CB_BIND_VALUE, str)->value = fn;
        cb_bind(p, sv_from_cstr("__FUNCTION__"), false, CB_BIND_VALUE, str)->value = fn;
    }
    for (uint32_t i = 0; i < d.type->param_count; i++)
        if (d.param_names[i].len) cb_bind(p, d.param_names[i], false, CB_BIND_PARAM, d.type->params[i])->index = i;
    CbNode *root = block(p);
    if (!root) return NULL;
    CbBody *body = ONE_NEW(p->arena, CbBody);
    body->func = func;
    body->type = d.type;
    body->locals = p->locals.items;
    body->local_count = p->locals.count;
    body->root = root;
    body->has_loop = p->has_loop;
    body->apart = apart;
    return body;
}

const CbBody *cb_parse(OneCx *cx, const Dcl *func) {
    return parse_text(cx, func, sv_empty());
}

const CbBody *cb_parse_named(OneCx *cx, const Dcl *near, StrView name) {
    return parse_text(cx, near, name);
}
