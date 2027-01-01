/*
 * typecheck_raw.c: the raw values of an enum have to differ. They are compared by what they say, not by how they are
 * written: "\u{41}" is "A", 0x10 is 16, and 2.0 is 2. A case without a value counts on from the one before it, or
 * takes its name. The text of two values is compared byte by byte, so two spellings of one letter differ (measured).
 */
#include "typecheck_internal.h"

#include "number_literal.h"

typedef enum RawKind { RAW_WHOLE, RAW_REAL, RAW_TEXT } RawKind;

typedef struct RawValue {
    RawKind kind;
    bool negative;                 /* of a whole number other than 0 */
    NumberWide whole;
    double real;
    StrView text;
} RawValue;

/* False: another kind of expression, or a number that no type holds. Both are reported elsewhere. */
static bool read_value(Arena *arena, const AstExpr *e, RawValue *v) {
    bool negative = false;
    TextValue text;
    if (e->kind == EXPR_PREFIX && sv_eq_cstr(e->as.op_expr.op, "-")) {
        e = e->as.op_expr.rhs ? e->as.op_expr.rhs : e->as.op_expr.lhs;
        negative = true;
        if (!e || e->kind == EXPR_STRING) return false;
    }
    *v = (RawValue){0};
    switch (e->kind) {
        case EXPR_STRING:
            v->kind = RAW_TEXT;
            if (!text_value(arena, e->as.lit, &text)) return false;
            v->text = text.bytes;
            return true;
        case EXPR_INT:
            if (!number_whole(e->as.lit, &v->whole)) return false;
            v->negative = negative && v->whole;
            return true;
        case EXPR_FLOAT:
            if (!number_double(arena, e->as.lit, &v->real)) return false;
            if (v->real < 0x1p64 && v->real == (double)(uint64_t)v->real) {
                v->whole = (uint64_t)v->real;
                v->negative = negative && v->whole;
                return true;
            }
            v->kind = RAW_REAL;
            if (negative) v->real = -v->real;
            return true;
        default: return false;
    }
}

static bool same_value(const RawValue *a, const RawValue *b) {
    if (a->kind != b->kind) return false;
    if (a->kind == RAW_TEXT) return sv_eq(a->text, b->text);
    return a->kind == RAW_REAL ? a->real == b->real : a->whole == b->whole && a->negative == b->negative;
}

static uint64_t hash_value(const RawValue *v) {
    uint64_t h = 14695981039346656037u ^ (uint64_t)v->kind;
    if (v->kind == RAW_TEXT) {
        for (uint32_t i = 0; i < v->text.len; ++i) h = (h ^ (unsigned char)v->text.ptr[i]) * 1099511628211u;
        return h;
    }
    uint64_t bits = (uint64_t)v->whole ^ (uint64_t)(v->whole >> 64);
    if (v->kind == RAW_REAL) memcpy(&bits, &v->real, sizeof bits);
    h = (h ^ bits) * 0x9E3779B97F4A7C15u;
    return h ^ h >> 32;
}

/* The value that counts on from the one before. */
static void count_on(RawValue *v) {
    if (!v->negative) {
        v->whole++;
        return;
    }
    v->whole--;
    v->negative = v->whole != 0;
}

typedef struct Seen {
    RawValue *slots;               /* a table with twice the room; `used` says which are filled */
    bool *used;
    uint64_t mask;
} Seen;

/* False: it is there already. */
static bool add(Seen *seen, const RawValue *v) {
    uint64_t at = hash_value(v) & seen->mask;
    for (; seen->used[at]; at = (at + 1) & seen->mask)
        if (same_value(&seen->slots[at], v)) return false;
    seen->slots[at] = *v;
    seen->used[at] = true;
    return true;
}

/* A value that the next case can count on from. */
static bool is_whole(const AstExpr *e) {
    if (e->kind == EXPR_PREFIX) e = e->as.op_expr.rhs ? e->as.op_expr.rhs : e->as.op_expr.lhs;
    return e && e->kind == EXPR_INT;
}

/* A whole number that the raw type does not hold, written (-129 of an Int8) or counted (b behind a = 255 of a UInt8). */
static bool overflows(TcContext *ctx, const RawValue *v, TcType *raw, SrcLoc loc) {
    char digits[48], *p = digits + sizeof digits - 1;
    const bool wide = v->whole > UINT64_MAX;
    if (raw->kind != TC_TY_PRIM || !tc_prim_is_int(raw->as.prim) ||
        tc_int_lit_fits_prim((uint64_t)v->whole, v->negative, wide, raw->as.prim)) return false;
    *p = '\0';
    for (NumberWide n = v->whole; n || !*p; n /= 10) *--p = (char)('0' + (int)(n % 10));
    if (v->negative) *--p = '-';
    tc_diag_emit(ctx, TC_DIAG_ERROR, loc, "integer literal '%s' overflows when stored into '%s'", p, tc_ty_str(ctx, raw));
    return true;
}

/* A raw value is written as a literal, which the raw type has to take. */
static void check_literal(TcContext *ctx, const AstExpr *value, TcType *raw) {
    int32_t cost = 0;
    TcType *own = tc_check_expr(ctx, value, raw, false);
    if (tc_assignable(ctx, own, raw, &cost)) return;
    RawValue v;
    const AstExpr *digits = value->kind == EXPR_PREFIX ? value->as.op_expr.rhs : value;
    if (is_whole(value) && read_value(&ctx->arena, value, &v) && overflows(ctx, &v, raw, digits->loc)) return;
    tc_diag_emit(ctx, TC_DIAG_ERROR, value->loc, "cannot convert value of type '%s' to raw type '%s'",
                 tc_ty_str(ctx, tc_literal_default(ctx, own)), tc_ty_str(ctx, raw));
}

static StrView case_name(StrView name) {
    const bool escaped = name.len > 2 && name.ptr[0] == '`';
    return escaped ? sv_make(name.ptr + 1, name.len - 2) : name;
}

typedef struct RawCases {
    TcType *raw;
    bool counts, named;            /* what a case without a value takes */
    Seen seen;
    RawValue last;
    bool first, known, whole;      /* `whole`: the last value was no number with a point */
} RawCases;

/* False: nothing more is said about this enum. */
static bool check_case(TcContext *ctx, RawCases *all, const AstEnumCaseElem *el) {
    if (el->raw_value) {
        if (ctx->opts.image) check_literal(ctx, el->raw_value, all->raw);
        all->known = read_value(&ctx->arena, el->raw_value, &all->last);
        all->whole = !all->known || is_whole(el->raw_value);
    } else if (!all->counts && !all->named) {
        tc_diag_emit(ctx, TC_DIAG_ERROR, el->name.loc, "enum cases require explicit raw values when the raw type is not "
                                                       "expressible by integer or string literal");
        return false;
    } else if (!all->counts) {
        all->last = (RawValue){.kind = RAW_TEXT, .text = case_name(el->name.name)};
        all->known = true;
    } else if (all->known && !all->first) {
        if (all->whole) {
            count_on(&all->last);
            if (ctx->opts.image) (void)overflows(ctx, &all->last, all->raw, el->name.loc);
        } else {
            tc_diag_emit(ctx, TC_DIAG_ERROR, el->name.loc,
                         "enum case must declare a raw value when the preceding raw value is not an integer");
            all->known = false;
        }
    }
    all->first = false;
    if (all->known && !add(&all->seen, &all->last))
        tc_diag_emit(ctx, TC_DIAG_ERROR, el->raw_value ? el->raw_value->loc : el->name.loc,
                     "raw value for enum case is not unique");
    return true;
}

void tc_check_raw_values(TcContext *ctx, const TcTypeDef *td) {
    if (td->kind != TC_NOM_ENUM || !td->raw_type || !td->ast_decl || td->ast_decl->kind != DECL_ENUM) return;
    const AstDecl *d = td->ast_decl;
    TcType *raw = tc_unwrap_alias(ctx, tc_resolve(ctx, td->raw_type));
    uint64_t cases = 0, room = 8;
    for (uint32_t i = 0; i < d->as.type_decl.member_count; ++i) {
        const AstDecl *c = d->as.type_decl.members[i];
        if (c && c->kind == DECL_ENUM_CASE) cases += c->as.enum_case.elem_count;
    }
    while (room < cases * 2) room *= 2;
    RawCases all = {
        .raw = raw, .first = true, .known = true, .whole = true,
        /* A type that takes whole numbers counts, every other one is named. */
        .counts = tc_check_type_conforms(ctx, raw, sv_from_cstr("ExpressibleByIntegerLiteral"), 0),
        .named = !ctx->opts.image || tc_check_type_conforms(ctx, raw, sv_from_cstr("ExpressibleByStringLiteral"), 0),
        .seen = {ARENA_ALLOC_N(&ctx->arena, RawValue, room), ARENA_ALLOC_N(&ctx->arena, bool, room), room - 1}};
    for (uint32_t i = 0; i < d->as.type_decl.member_count; ++i) {
        const AstDecl *c = d->as.type_decl.members[i];
        if (!c || c->kind != DECL_ENUM_CASE) continue;
        for (uint32_t e = 0; e < c->as.enum_case.elem_count; ++e)
            if (!check_case(ctx, &all, &c->as.enum_case.elems[e])) return;
    }
}
