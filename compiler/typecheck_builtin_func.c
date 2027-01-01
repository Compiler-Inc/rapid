#define _POSIX_C_SOURCE 200809L

#include "typecheck_image.h"

#include <stdlib.h>

/* The types and functions of the module `Builtin`, which no declaration describes. Only bodies of
 * the library can name them.
 *
 * Every signature here is the text that the stock compiler prints for it. The parameters T, U, V
 * and W belong to the function. That they may be noncopyable is left out, since a body in the
 * library was already checked for it. A function that is not here is not known, and its use has
 * no answer. */

/* ---- Types ---- */

typedef struct Operand {
    StrView text;
    char kind;                     /* 'i' IntN, 'w' Word, 'f' FPIEEEN, 'p' RawPointer, 'l' IntLiteral */
    uint32_t bits;                 /* of 'i' and 'f' */
    uint32_t lanes;                /* of a vector, which has the kind of its elements; else 0 */
} Operand;

/* A number from 1 to `most`, written without a leading zero. */
static bool read_number(StrView s, uint32_t most, uint32_t *out) {
    uint32_t n = 0;
    if (!s.len || s.len > 5 || s.ptr[0] == '0') return false;
    for (uint32_t i = 0; i < s.len; ++i) {
        if (s.ptr[i] < '0' || s.ptr[i] > '9') return false;
        n = n * 10u + (uint32_t)(s.ptr[i] - '0');
    }
    *out = n;
    return n <= most;
}

static StrView after(StrView s, uint32_t n) { return sv_make(s.ptr + n, s.len - n); }

static bool read_operand(StrView s, Operand *out) {
    *out = (Operand){.text = s};
    if (sv_starts_with_cstr(s, "Vec")) {
        uint32_t x = 3;
        while (x < s.len && s.ptr[x] != 'x') ++x;
        if (x == s.len || !read_number(sv_make(s.ptr + 3, x - 3u), 1024, &out->lanes)) return false;
        s = after(s, x + 1u);
    } else if (sv_eq_cstr(s, "Word") || sv_eq_cstr(s, "IntLiteral")) {
        out->kind = s.ptr[0] == 'W' ? 'w' : 'l';
        return true;
    }
    if (sv_eq_cstr(s, "RawPointer")) {
        out->kind = 'p';
        return true;
    }
    if (sv_starts_with_cstr(s, "FPIEEE")) {
        out->kind = 'f';
        return read_number(after(s, 6), 128, &out->bits) &&
               (out->bits == 16 || out->bits == 32 || out->bits == 64 || out->bits == 80 || out->bits == 128);
    }
    out->kind = 'i';
    return sv_starts_with_cstr(s, "Int") && read_number(after(s, 3), 2048, &out->bits);
}

static TcType *make_type(TcContext *ctx, StrView name, TcType *const *args, uint32_t count) {
    return tc_mk_nominal(ctx, sv_from_cstr("Builtin"), name, args, count, TC_NO_INDEX);
}

TcType *tc_builtin_named(TcContext *ctx, StrView name) {
    static const char *const opaque[] = {
        "NativeObject", "BridgeObject", "UnsafeValueBuffer", "RawUnsafeContinuation", "Executor", "Job", "SILToken",
        "DefaultActorStorage", "NonDefaultDistributedActorStorage", "PackIndex", "ImplicitActor",
    };
    Operand o;
    bool known = read_operand(name, &o);
    for (size_t i = 0; i < sizeof(opaque) / sizeof(*opaque) && !known; ++i) known = sv_eq_cstr(name, opaque[i]);
    return known ? make_type(ctx, name, NULL, 0) : NULL;
}

TcType *tc_builtin_generic(TcContext *ctx, StrView name, TcType *const *args, uint32_t count) {
    bool known = (count == 1 && sv_eq_cstr(name, "Borrow")) || (count == 2 && sv_eq_cstr(name, "FixedArray"));
    return known ? make_type(ctx, name, args, count) : count ? NULL : tc_builtin_named(ctx, name);
}

bool tc_is_builtin_type(TcContext *ctx, TcType *type, StrView *name) {
    type = type ? tc_unwrap_alias(ctx, tc_resolve(ctx, type)) : NULL;
    if (!type || type->kind != TC_TY_NOMINAL || type->as.nominal.type_def_idx != TC_NO_INDEX ||
        !sv_eq_cstr(type->as.nominal.module, "Builtin")) return false;
    if (name) *name = type->as.nominal.name;
    return true;
}

/* ---- Signatures ---- */

/* Reads the text of one signature. $0, $1 and $2 are the types in the name of the function, $E is
 * the element of the vector $0, $B is Int1 or as many of them as $0 has lanes, and $S has the
 * elements of $0 and the lanes of $1. */
typedef struct Reader {
    TcContext *ctx;
    const char *at;
    const Operand *ops;
    TcGenParamInfo gens[4];
    uint32_t gen_count;
    bool unknown;                  /* a type of the library was not found */
} Reader;

enum { MAX_PARAMS = 7 };

static TcType *read_type(Reader *r);

static bool is_word(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
}

static bool eat(Reader *r, const char *text) {
    while (*r->at == ' ') ++r->at;
    size_t n = strlen(text);
    if (strncmp(r->at, text, n) || (is_word(text[n - 1u]) && is_word(r->at[n]))) return false;
    r->at += n;
    return true;
}

/* The table below is wrong when this fails, which the test would show. */
static void need(Reader *r, const char *text) {
    if (!eat(r, text)) r->unknown = true;
}

static TcType *library_type(Reader *r, const char *module, const char *name) {
    TcContext *ctx = r->ctx;
    StrView in = sv_from_cstr(module), of = sv_from_cstr(name);
    uint32_t tid = ctx->opts.image ? tc_image_typedef(ctx, sdk_find_nominal(ctx->opts.image, in, of))
                                   : tc_find_typedef_idx_in_mod(ctx, in, of);
    if (tid == TC_NO_INDEX) tid = tc_sdk_find_and_register_type(ctx, in, of);
    if (tid != TC_NO_INDEX) return tc_mk_nominal(ctx, ctx->typedefs[tid].module, ctx->typedefs[tid].name, NULL, 0, tid);
    r->unknown = true;
    return tc_mk_error(ctx);
}

static TcType *generic_param(Reader *r, char letter) {
    static const char names[] = "TUVW";
    uint32_t i = (uint32_t)(letter - 'T');
    for (; r->gen_count <= i; ++r->gen_count)
        r->gens[r->gen_count] = (TcGenParamInfo){.name = sv_make(&names[r->gen_count], 1), .id = r->ctx->next_gen_id++};
    return tc_mk_gen(r->ctx, r->gens[i].name, r->gens[i].id);
}

static TcType *operand_type(Reader *r, char which) {
    const Operand *o = r->ops;
    StrView element = o[0].text;
    if (which == '0' || which == '1' || which == '2') return make_type(r->ctx, o[which - '0'].text, NULL, 0);
    if (o[0].lanes)
        while (element.ptr[-1] != 'x') element = after(element, 1);
    if (which == 'E') return make_type(r->ctx, element, NULL, 0);
    uint32_t lanes = which == 'S' ? o[1].lanes : o[0].lanes;
    if (which == 'B') element = sv_from_cstr("Int1");
    if (!lanes) return make_type(r->ctx, element, NULL, 0);
    char *text = tc_arena_printf(&r->ctx->arena, "Vec%ux%.*s", lanes, (int)element.len, element.ptr);
    return make_type(r->ctx, sv_from_cstr(text), NULL, 0);
}

static uint32_t read_params(Reader *r, TcFuncParamInfo *out) {
    uint32_t n = 0;
    if (eat(r, ")")) return 0;
    do {
        TcFuncParamInfo *p = &out[n++];
        *p = (TcFuncParamInfo){0};
        while (*r->at == ' ') ++r->at;
        uint32_t len = 0;
        while (is_word(r->at[len])) ++len;
        if (len && r->at[len] == ':') {
            p->label = sv_make(r->at, len);
            r->at += len + 1u;
        }
        if (eat(r, "sending")) p->facts.sending = true;
        if (eat(r, "@escaping")) p->facts.escaping = true;
        (void)eat(r, "@convention(c)"); /* any function without a context can be passed */
        if (eat(r, "inout")) {
            p->is_inout = true;
            p->facts.own = TC_OWN_INOUT;
        } else if (eat(r, "__owned") || eat(r, "consuming")) {
            p->facts.own = TC_OWN_CONSUMING;
        } else if (eat(r, "__shared")) {
            p->facts.own = TC_OWN_BORROWING;
        }
        p->type = read_type(r);
        if (p->type->kind == TC_TY_FUNC) {
            p->type->as.func.is_escaping = p->facts.escaping;
            p->facts.noescape = !p->facts.escaping;
        }
        p->has_default = eat(r, "= nil");
    } while (n < MAX_PARAMS && eat(r, ","));
    need(r, ")");
    return n;
}

/* What follows the parameters. */
static TcType *read_function(Reader *r, const TcFuncParamInfo *params, uint32_t count) {
    TcFuncParam ps[MAX_PARAMS];
    for (uint32_t i = 0; i < count; ++i)
        ps[i] = (TcFuncParam){.label = params[i].label, .type = params[i].type, .has_default = params[i].has_default,
                              .is_inout = params[i].is_inout, .facts = params[i].facts};
    bool is_async = eat(r, "async"), throws = eat(r, "throws");
    TcType *error = NULL;
    if (throws && eat(r, "(")) {
        error = read_type(r);
        need(r, ")");
    }
    need(r, "->");
    bool sending = eat(r, "sending");
    TcType *fn = tc_mk_func(r->ctx, ps, count, read_type(r), throws, is_async);
    fn->as.func.sending_result = sending;
    fn->as.func.is_written = true;             /* stock prints @Sendable and the isolation where there is one */
    if (error) tc_set_thrown(r->ctx, fn, error);
    fn->as.func.is_written = true;             /* the text says all of it */
    return fn;
}

/* `(A, B) -> C`, a tuple, or a type in parentheses. */
static TcType *read_parens(Reader *r) {
    TcFuncParamInfo ps[MAX_PARAMS];
    uint32_t n = read_params(r, ps);
    while (*r->at == ' ') ++r->at;
    if (!strncmp(r->at, "->", 2) || !strncmp(r->at, "async", 5) || !strncmp(r->at, "throws", 6))
        return read_function(r, ps, n);
    if (n == 1) return ps[0].type;
    TcTupleElem elems[MAX_PARAMS];
    for (uint32_t i = 0; i < n; ++i) elems[i] = (TcTupleElem){ps[i].label, ps[i].type};
    return tc_mk_tuple(r->ctx, elems, n);
}

static TcType *read_name(Reader *r) {
    TcContext *ctx = r->ctx;
    if (eat(r, "Builtin.")) {
        StrView name = sv_make(r->at, 0);
        while (is_word(r->at[name.len])) ++name.len;
        r->at += name.len;
        if (!eat(r, "<")) return make_type(ctx, name, NULL, 0);
        TcType *arg = read_type(r);
        need(r, ">");
        return make_type(ctx, name, &arg, 1);
    }
    if (eat(r, "$")) return operand_type(r, *r->at++);
    if (eat(r, "Int")) return tc_mk_int(ctx);
    if (eat(r, "UInt8")) return tc_mk_prim(ctx, TC_PRIM_UINT8);
    if (eat(r, "String")) return tc_mk_string(ctx);
    if (eat(r, "Never")) return tc_mk_never(ctx);
    if (eat(r, "UnsafeRawPointer")) return library_type(r, "Swift", "UnsafeRawPointer");
    if (eat(r, "any Error")) return tc_error_existential(ctx);
    if (eat(r, "any Actor")) return library_type(r, "_Concurrency", "Actor");
    if (eat(r, "any TaskExecutor")) return library_type(r, "_Concurrency", "TaskExecutor");
    /* Any type at all, also one that cannot be copied. */
    if (eat(r, "any (~Copyable & ~Escapable)"))
        return tc_with_exist(ctx, tc_mk_any(ctx), TC_EXIST_SUPPRESSED | TC_EXIST_NOT_COPYABLE | TC_EXIST_NOT_ESCAPABLE);
    if (*r->at >= 'T' && *r->at <= 'W' && !is_word(r->at[1])) return generic_param(r, *r->at++);
    r->unknown = true;
    return tc_mk_error(ctx);
}

static TcType *read_type(Reader *r) {
    TcType *type = eat(r, "(") ? read_parens(r) : read_name(r);
    for (;;) {
        if (eat(r, "?")) type = tc_mk_opt(r->ctx, type);
        else if (eat(r, ".Type")) type = tc_mk_meta(r->ctx, type);
        else return type;
    }
}

static TcSymbol *make_symbol(TcContext *ctx, StrView name, const char *signature, const Operand *ops) {
    Reader r = {.ctx = ctx, .at = signature, .ops = ops};
    TcFuncParamInfo read[MAX_PARAMS];
    need(&r, "(");
    uint32_t n = read_params(&r, read);
    TcFuncParamInfo *params = n ? tc_alloc_params(ctx, n) : NULL;
    if (n) memcpy(params, read, sizeof(*params) * n);
    TcType *fn = read_function(&r, params, n);
    TcGenParamInfo *gens = r.gen_count ? ARENA_ALLOC_N(&ctx->arena, TcGenParamInfo, r.gen_count) : NULL;
    if (gens) memcpy(gens, r.gens, sizeof(*gens) * r.gen_count);
    tc_place_gens(ctx, NULL, 0, gens, r.gen_count);
    TcType *ret = fn->as.func.ret;
    TcSymbol *sym = ARENA_ALLOC(&ctx->arena, TcSymbol);
    *sym = (TcSymbol){.name = arena_copy_sv(&ctx->arena, name), .kind = TC_SYM_FUNC, .type = fn, .params = params,
                      .param_count = n, .ret_type = ret, .gen_params = gens, .gen_param_count = r.gen_count,
                      .is_throws = fn->as.func.is_throws, .is_async = fn->as.func.is_async,
                      .is_never_return = ret->kind == TC_TY_PRIM && ret->as.prim == TC_PRIM_NEVER,
                      .origin = TC_ORIGIN_BUILTIN, .not_known = r.unknown || *r.at};
    return sym;
}

/* ---- Functions that take their operand types from the name ---- */

/* Which operand types a function has. A vector has the element types that are asked for. */
typedef enum Rule {
    R_ANY,                         /* everything that is a number or a pointer */
    R_INT,                         /* integers and vectors of them */
    R_INT_SCALAR,
    R_FP,                          /* floating point and vectors of it */
    R_COMPARED,                    /* R_INT or a pointer */
    R_LITERAL,
    R_FROM_LITERAL,                /* IntLiteral to floating point */
    R_NARROW,                      /* integer to a smaller one */
    R_NARROW_OR_SAME,
    R_WIDEN,
    R_WIDEN_OR_SAME,
    R_CHECKED,                     /* R_NARROW_OR_SAME without vectors */
    R_CHECKED_OR_LITERAL,
    R_FP_TO_INT,
    R_INT_TO_FP,
    R_FP_NARROW,
    R_FP_WIDEN,
    R_SELECT,
    R_EXTRACT,
    R_INSERT,
    R_SHUFFLE,
    R_COPY,
} Rule;

typedef struct Family {
    const char *stem;
    uint32_t count;                /* operand types in the name */
    Rule rule;
    const char *signature;
} Family;

#define ONE "($0) -> $0"
#define TWO "($0, $0) -> $0"
#define THREE "($0, $0, $0) -> $0"
#define COMPARE "($0, $0) -> $B"
#define CONVERT "($0) -> $1"
#define WITH_OVERFLOW "($0, $0, Builtin.Int1) -> ($0, Builtin.Int1)"
#define CHECKED "($0) -> ($1, Builtin.Int1)"

static const Family families[] = {
    {"add", 1, R_INT, TWO}, {"sub", 1, R_INT, TWO}, {"mul", 1, R_INT, TWO}, {"sdiv", 1, R_INT, TWO},
    {"udiv", 1, R_INT, TWO}, {"sdiv_exact", 1, R_INT, TWO}, {"udiv_exact", 1, R_INT, TWO}, {"and", 1, R_INT, TWO},
    {"or", 1, R_INT, TWO}, {"xor", 1, R_INT, TWO}, {"shl", 1, R_INT, TWO}, {"ashr", 1, R_INT, TWO},
    {"lshr", 1, R_INT, TWO}, {"srem", 1, R_INT, TWO}, {"urem", 1, R_INT_SCALAR, TWO},
    {"fadd", 1, R_FP, TWO}, {"fsub", 1, R_FP, TWO}, {"fmul", 1, R_FP, TWO}, {"fdiv", 1, R_FP, TWO},
    {"frem", 1, R_FP, TWO}, {"fneg", 1, R_FP, ONE},
    {"cmp_eq", 1, R_COMPARED, COMPARE}, {"cmp_ne", 1, R_COMPARED, COMPARE}, {"cmp_ule", 1, R_COMPARED, COMPARE},
    {"cmp_ult", 1, R_COMPARED, COMPARE}, {"cmp_uge", 1, R_COMPARED, COMPARE}, {"cmp_ugt", 1, R_COMPARED, COMPARE},
    {"cmp_sle", 1, R_INT, COMPARE}, {"cmp_slt", 1, R_INT, COMPARE}, {"cmp_sge", 1, R_INT, COMPARE},
    {"cmp_sgt", 1, R_INT, COMPARE},
    {"fcmp_oeq", 1, R_FP, COMPARE}, {"fcmp_ogt", 1, R_FP, COMPARE}, {"fcmp_oge", 1, R_FP, COMPARE},
    {"fcmp_olt", 1, R_FP, COMPARE}, {"fcmp_ole", 1, R_FP, COMPARE}, {"fcmp_one", 1, R_FP, COMPARE},
    {"fcmp_ord", 1, R_FP, COMPARE}, {"fcmp_uno", 1, R_FP, COMPARE}, {"fcmp_ueq", 1, R_FP, COMPARE},
    {"fcmp_ugt", 1, R_FP, COMPARE}, {"fcmp_uge", 1, R_FP, COMPARE}, {"fcmp_ult", 1, R_FP, COMPARE},
    {"fcmp_ule", 1, R_FP, COMPARE}, {"fcmp_une", 1, R_FP, COMPARE},
    {"sadd_with_overflow", 1, R_INT_SCALAR, WITH_OVERFLOW}, {"uadd_with_overflow", 1, R_INT_SCALAR, WITH_OVERFLOW},
    {"ssub_with_overflow", 1, R_INT_SCALAR, WITH_OVERFLOW}, {"usub_with_overflow", 1, R_INT_SCALAR, WITH_OVERFLOW},
    {"smul_with_overflow", 1, R_INT_SCALAR, WITH_OVERFLOW}, {"umul_with_overflow", 1, R_INT_SCALAR, WITH_OVERFLOW},
    {"assume", 1, R_INT_SCALAR, ONE}, {"assumeNonNegative", 1, R_INT_SCALAR, ONE},
    {"stringObjectOr", 1, R_INT_SCALAR, TWO},
    {"ptrtoint", 1, R_INT_SCALAR, "(Builtin.RawPointer) -> $0"},
    {"inttoptr", 1, R_INT_SCALAR, "($0) -> Builtin.RawPointer"},
    {"gep", 1, R_INT_SCALAR, "(Builtin.RawPointer, $0, T.Type) -> Builtin.RawPointer"},
    {"gepRaw", 1, R_INT_SCALAR, "(Builtin.RawPointer, $0) -> Builtin.RawPointer"},
    {"bitWidth", 1, R_LITERAL, "($0) -> Builtin.Word"}, {"isNegative", 1, R_LITERAL, "($0) -> Builtin.Int1"},
    {"wordAtIndex", 1, R_LITERAL, "($0, Builtin.Word) -> Builtin.Word"},
    {"trunc", 2, R_NARROW, CONVERT}, {"truncOrBitCast", 2, R_NARROW_OR_SAME, CONVERT},
    {"sext", 2, R_WIDEN, CONVERT}, {"sextOrBitCast", 2, R_WIDEN_OR_SAME, CONVERT},
    {"zext", 2, R_WIDEN, CONVERT}, {"zextOrBitCast", 2, R_WIDEN_OR_SAME, CONVERT},
    {"bitcast", 2, R_ANY, CONVERT},
    {"s_to_s_checked_trunc", 2, R_CHECKED_OR_LITERAL, CHECKED},
    {"s_to_u_checked_trunc", 2, R_CHECKED_OR_LITERAL, CHECKED},
    {"u_to_s_checked_trunc", 2, R_CHECKED, CHECKED}, {"u_to_u_checked_trunc", 2, R_CHECKED, CHECKED},
    {"fptosi", 2, R_FP_TO_INT, CONVERT}, {"fptoui", 2, R_FP_TO_INT, CONVERT},
    {"sitofp", 2, R_INT_TO_FP, CONVERT}, {"uitofp", 2, R_INT_TO_FP, CONVERT},
    {"fptrunc", 2, R_FP_NARROW, CONVERT}, {"fpext", 2, R_FP_WIDEN, CONVERT},
    {"itofp_with_overflow", 2, R_FROM_LITERAL, CONVERT},
    {"select", 2, R_SELECT, "($0, $1, $1) -> $1"},
    {"extractelement", 2, R_EXTRACT, "($0, $1) -> $E"},
    {"insertelement", 3, R_INSERT, "($0, $1, $2) -> $0"},
    {"shufflevector", 2, R_SHUFFLE, "($0, $0, $1) -> $S"},
    /* Intrinsics of the code generator. The stock compiler gives them a type for any operand. */
    {"int_ctlz", 1, R_ANY, "($0, Builtin.Int1) -> $0"}, {"int_cttz", 1, R_ANY, "($0, Builtin.Int1) -> $0"},
    {"int_abs", 1, R_ANY, "($0, Builtin.Int1) -> $0"}, {"int_is_constant", 1, R_ANY, "($0) -> Builtin.Int1"},
    {"int_ctpop", 1, R_ANY, ONE}, {"int_bswap", 1, R_ANY, ONE}, {"int_bitreverse", 1, R_ANY, ONE},
    {"int_expect", 1, R_ANY, TWO}, {"int_round", 1, R_ANY, ONE}, {"int_roundeven", 1, R_ANY, ONE},
    {"int_rint", 1, R_ANY, ONE}, {"int_nearbyint", 1, R_ANY, ONE}, {"int_trunc", 1, R_ANY, ONE},
    {"int_floor", 1, R_ANY, ONE}, {"int_ceil", 1, R_ANY, ONE}, {"int_fabs", 1, R_ANY, ONE},
    {"int_sqrt", 1, R_ANY, ONE}, {"int_sin", 1, R_ANY, ONE}, {"int_cos", 1, R_ANY, ONE}, {"int_exp", 1, R_ANY, ONE},
    {"int_exp2", 1, R_ANY, ONE}, {"int_log", 1, R_ANY, ONE}, {"int_log2", 1, R_ANY, ONE}, {"int_log10", 1, R_ANY, ONE},
    {"int_copysign", 1, R_ANY, TWO}, {"int_pow", 1, R_ANY, TWO}, {"int_minnum", 1, R_ANY, TWO},
    {"int_maxnum", 1, R_ANY, TWO}, {"int_fma", 1, R_ANY, THREE}, {"int_fmuladd", 1, R_ANY, THREE},
    {"int_memcpy", 3, R_COPY, "($0, $1, $2, Builtin.Int1) -> ()"},
    {"int_memmove", 3, R_COPY, "($0, $1, $2, Builtin.Int1) -> ()"},
};

static bool is_int(const Operand *o) { return o->kind == 'i' || o->kind == 'w'; }
/* A Word has 32 or 64 bits, and a conversion has to be right for both. */
static uint32_t least_bits(const Operand *o) { return o->kind == 'w' ? 32u : o->bits; }
static uint32_t most_bits(const Operand *o) { return o->kind == 'w' ? 64u : o->bits; }

static bool is_index(const Operand *o) { return o->kind == 'i' && o->bits == 32; }

static bool rule_holds(Rule rule, const Operand *o) {
    const Operand *a = &o[0], *b = &o[1];
    bool ints = is_int(a) && is_int(b) && a->lanes == b->lanes;
    switch (rule) {
        case R_ANY: return true;
        case R_INT: return is_int(a);
        case R_INT_SCALAR: return is_int(a) && !a->lanes;
        case R_FP: return a->kind == 'f';
        case R_COMPARED: return is_int(a) || (a->kind == 'p' && !a->lanes);
        case R_LITERAL: return a->kind == 'l';
        case R_FROM_LITERAL: return a->kind == 'l' && b->kind == 'f' && !b->lanes;
        case R_NARROW: return ints && least_bits(a) > most_bits(b);
        case R_CHECKED_OR_LITERAL:
            if (a->kind == 'l') return is_int(b) && !b->lanes;
            return ints && !a->lanes && least_bits(a) >= most_bits(b);
        case R_CHECKED: return ints && !a->lanes && least_bits(a) >= most_bits(b);
        case R_NARROW_OR_SAME: return ints && least_bits(a) >= most_bits(b);
        case R_WIDEN: return ints && most_bits(a) < least_bits(b);
        case R_WIDEN_OR_SAME: return ints && most_bits(a) <= least_bits(b);
        case R_FP_TO_INT: return a->kind == 'f' && is_int(b) && a->lanes == b->lanes;
        case R_INT_TO_FP: return is_int(a) && b->kind == 'f' && a->lanes == b->lanes;
        case R_FP_NARROW: return a->kind == 'f' && b->kind == 'f' && a->lanes == b->lanes && a->bits > b->bits;
        case R_FP_WIDEN: return a->kind == 'f' && b->kind == 'f' && a->lanes == b->lanes && a->bits < b->bits;
        case R_SELECT: return a->lanes ? a->lanes == b->lanes : a->kind == 'i' && a->bits == 1;
        case R_EXTRACT: return a->lanes && is_index(b) && !b->lanes;
        case R_INSERT:
            return a->lanes && a->kind == b->kind && a->bits == b->bits && !b->lanes && is_index(&o[2]) && !o[2].lanes;
        case R_SHUFFLE: return a->lanes && b->lanes && is_index(b);
        case R_COPY:
            return a->kind == 'p' && b->kind == 'p' && is_int(&o[2]) && !a->lanes && !b->lanes && !o[2].lanes;
    }
    return false;
}

/* Takes the last word off "stem_word". */
static bool cut_word(StrView *name, StrView *word) {
    for (uint32_t i = name->len; i > 1; --i) {
        if (name->ptr[i - 1u] != '_') continue;
        *word = after(*name, i);
        name->len = i - 1u;
        return true;
    }
    return false;
}

/* ---- Atomic operations ---- */

static bool cut_flag(StrView *name, const char *flag) {
    StrView rest = *name, word;
    if (!cut_word(&rest, &word) || !sv_eq_cstr(word, flag)) return false;
    *name = rest;
    return true;
}

static bool one_of(StrView word, const char *const *list) {
    while (*list && !sv_eq_cstr(word, *list)) ++list;
    return *list != NULL;
}

/* `name` is without the operand type. After the orders come weak, volatile and singlethread. */
static const char *atomic_signature(StrView name, const Operand *o) {
    static const char *const loads[] = {"unordered", "monotonic", "acquire", "seqcst", NULL};
    static const char *const stores[] = {"unordered", "monotonic", "release", "seqcst", NULL};
    static const char *const changes[] = {"unordered", "monotonic", "acquire", "release", "acqrel", "seqcst", NULL};
    static const char *const kinds[] = {"xchg", "add", "sub", "and", "nand", "or", "xor", "max", 
                                        "min", "umax", "umin", NULL};
    /* The order after a failed exchange has to be possible for a load and not stronger. */
    static const char *const pairs[] = {
        "monotonic_monotonic", "acquire_monotonic", "acquire_acquire", "release_monotonic", "acqrel_monotonic",
        "acqrel_acquire", "seqcst_monotonic", "seqcst_acquire", "seqcst_seqcst", NULL,
    };
    if (o->lanes || o->kind == 'l') return NULL;
    (void)cut_flag(&name, "singlethread");
    (void)cut_flag(&name, "volatile");
    if (sv_starts_with_cstr(name, "atomicload_"))
        return one_of(after(name, 11), loads) ? "(Builtin.RawPointer) -> $0" : NULL;
    if (sv_starts_with_cstr(name, "atomicstore_"))
        return one_of(after(name, 12), stores) ? "(Builtin.RawPointer, $0) -> ()" : NULL;
    if (sv_starts_with_cstr(name, "cmpxchg_")) {
        (void)cut_flag(&name, "weak");
        return one_of(after(name, 8), pairs) ? "(Builtin.RawPointer, $0, $0) -> ($0, Builtin.Int1)" : NULL;
    }
    StrView order;
    if (!sv_starts_with_cstr(name, "atomicrmw_") || o->kind == 'f' || !cut_word(&name, &order) || name.len < 10)
        return NULL;
    return one_of(order, changes) && one_of(after(name, 10), kinds) ? "(Builtin.RawPointer, $0) -> $0" : NULL;
}

/* ---- All others ---- */

typedef struct Function {
    const char *name, *signature;
} Function;

/* In the order of strcmp. */
static const Function functions[] = {
    {"COWBufferForReading", "(T) -> T"},
    {"addTaskLocalValue", "(Builtin.RawPointer, consuming T) -> Builtin.RawPointer"},
    {"addressOfBorrow", "(T) -> Builtin.RawPointer"},
    {"addressOfRawLayout", "(__shared T) -> Builtin.RawPointer"},
    {"addressof", "(inout T) -> Builtin.RawPointer"},
    {"alignof", "(T.Type) -> Builtin.Word"},
    {"allocRaw", "(Builtin.Word, Builtin.Word) -> Builtin.RawPointer"},
    {"allocVector", "(T.Type, Builtin.Word) -> Builtin.RawPointer"},
    {"allocWithTailElems_1", "(T.Type, Builtin.Word, U.Type) -> T"},
    {"allocWithTailElems_2", "(T.Type, Builtin.Word, U.Type, Builtin.Word, V.Type) -> T"},
    {"allocWithTailElems_3", "(T.Type, Builtin.Word, U.Type, Builtin.Word, V.Type, Builtin.Word, W.Type) -> T"},
    {"assert_configuration", "() -> Builtin.Int32"},
    {"assign", "(__owned T, Builtin.RawPointer) -> ()"},
    {"assignCopyArrayBackToFront", "(T.Type, Builtin.RawPointer, Builtin.RawPointer, Builtin.Word) -> ()"},
    {"assignCopyArrayFrontToBack", "(T.Type, Builtin.RawPointer, Builtin.RawPointer, Builtin.Word) -> ()"},
    {"assignTakeArray", "(T.Type, Builtin.RawPointer, Builtin.RawPointer, Builtin.Word) -> ()"},
    {"assumeAlignment", "(Builtin.RawPointer, Builtin.Word) -> Builtin.RawPointer"},
    {"autoDiffAllocateSubcontextWithType", "(Builtin.NativeObject, T.Type) -> Builtin.RawPointer"},
    {"autoDiffCreateLinearMapContextWithType", "(T.Type) -> Builtin.NativeObject"},
    {"autoDiffProjectTopLevelSubcontext", "(Builtin.NativeObject) -> Builtin.RawPointer"},
    {"autorelease", "(T) -> ()"},
    {"beginCOWMutation", "(inout T) -> Builtin.Int1"},
    {"beginCOWMutation_native", "(inout T) -> Builtin.Int1"},
    {"bindMemory", "(Builtin.RawPointer, Builtin.Word, T.Type) -> Builtin.Word"},
    {"borrowAt", "(Builtin.RawPointer) -> T"},
    {"bridgeFromRawPointer", "(Builtin.RawPointer) -> T"},
    {"bridgeToRawPointer", "(T) -> Builtin.RawPointer"},
    {"buildComplexEqualitySerialExecutorRef", "(T) -> Builtin.Executor"},
    {"buildDefaultActorExecutorRef", "(T) -> Builtin.Executor"},
    {"buildMainActorExecutorRef", "() -> Builtin.Executor"},
    {"buildOrdinarySerialExecutorRef", "(T) -> Builtin.Executor"},
    {"buildOrdinaryTaskExecutorRef", "(T) -> Builtin.Executor"},
    {"canBeClass", "(T.Type) -> Builtin.Int8"},
    {"cancelAsyncTask", "(Builtin.NativeObject) -> ()"},
    {"castBitPatternFromBridgeObject", "(Builtin.BridgeObject) -> Builtin.Word"},
    {"castFromNativeObject", "(__owned Builtin.NativeObject) -> T"},
    {"castReference", "(__owned T) -> U"},
    {"castReferenceFromBridgeObject", "(__owned Builtin.BridgeObject) -> T"},
    {"castToBridgeObject", "(__owned T, Builtin.Word) -> Builtin.BridgeObject"},
    {"castToNativeObject", "(__owned T) -> Builtin.NativeObject"},
    {"classifyBridgeObject", "(Builtin.BridgeObject)"
     " -> (isObjCObject: Builtin.Int1, isObjCTaggedPointer: Builtin.Int1)"},
    {"condfail", "(Builtin.Int1) -> ()"},
    {"condfail_message", "(Builtin.Int1, Builtin.RawPointer) -> ()"},
    {"conditionallyUnreachable", "() -> Never"},
    {"convertStrongToUnownedUnsafe", "(T, inout U) -> ()"},
    {"convertTaskToJob", "(__owned Builtin.NativeObject) -> Builtin.Job"},
    {"convertUnownedUnsafeToGuaranteed", "(T, inout U) -> V"},
    {"copyArray", "(T.Type, Builtin.RawPointer, Builtin.RawPointer, Builtin.Word) -> ()"},
    {"createAsyncDiscardingTaskInGroup", "(Int, Builtin.RawPointer, @escaping () async throws -> ())"
     " -> (Builtin.NativeObject, Builtin.RawPointer)"},
    {"createAsyncTask", "(Int, @escaping () async throws -> T) -> (Builtin.NativeObject, Builtin.RawPointer)"},
    {"createAsyncTaskInGroup", "(Int, Builtin.RawPointer, @escaping () async throws -> T)"
     " -> (Builtin.NativeObject, Builtin.RawPointer)"},
    {"createDiscardingTask", "(flags: Int, initialSerialExecutor: Builtin.Executor? = nil, "
     "taskGroup: Builtin.RawPointer? = nil, initialTaskExecutor: Builtin.Executor? = nil, "
     "initialTaskExecutorConsuming: consuming (any TaskExecutor)? = nil, "
     "taskName: Builtin.RawPointer? = nil, operation: sending @escaping () async throws -> ()) "
     "-> (Builtin.NativeObject, Builtin.RawPointer)"},
    {"createTask", "(flags: Int, initialSerialExecutor: Builtin.Executor? = nil, "
     "taskGroup: Builtin.RawPointer? = nil, initialTaskExecutor: Builtin.Executor? = nil, "
     "initialTaskExecutorConsuming: consuming (any TaskExecutor)? = nil, "
     "taskName: Builtin.RawPointer? = nil, operation: sending @escaping () async throws -> T) "
     "-> (Builtin.NativeObject, Builtin.RawPointer)"},
    {"createTaskGroup", "(T.Type) -> Builtin.RawPointer"},
    {"createTaskGroupWithFlags", "(Int, T.Type) -> Builtin.RawPointer"},
    {"deallocRaw", "(Builtin.RawPointer, Builtin.Word, Builtin.Word) -> ()"},
    {"dereferenceBorrow", "(__shared Builtin.Borrow<T>) -> T"},
    {"destroy", "(T.Type, Builtin.RawPointer) -> ()"},
    {"destroyArray", "(T.Type, Builtin.RawPointer, Builtin.Word) -> ()"},
    {"destroyDefaultActor", "(Builtin.NativeObject) -> ()"},
    {"destroyTaskGroup", "(Builtin.RawPointer) -> ()"},
    {"distributedActorAsAnyActor", "(T) -> any Actor"},
    {"emplace", "(__shared (Builtin.RawPointer) throws(U) -> ()) throws(U) -> T"},
    {"endAsyncLetLifetime", "(Builtin.RawPointer) -> ()"},
    {"endCOWMutation", "(inout T) -> ()"},
    {"errorInMain", "(any Error) -> ()"},
    {"extractFunctionIsolation", "(T) -> (any Actor)?"},
    {"fence_acqrel", "() -> ()"},
    {"fence_acqrel_singlethread", "() -> ()"},
    {"fence_acquire", "() -> ()"},
    {"fence_acquire_singlethread", "() -> ()"},
    {"fence_release", "() -> ()"},
    {"fence_release_singlethread", "() -> ()"},
    {"fence_seqcst", "() -> ()"},
    {"fence_seqcst_singlethread", "() -> ()"},
    {"fixLifetime", "(T) -> ()"},
    {"flowSensitiveDistributedSelfIsolation", "(T) -> (any Actor)?"},
    {"flowSensitiveSelfIsolation", "(T) -> (any Actor)?"},
    {"getCurrentAsyncTask", "() -> Builtin.NativeObject"},
    {"getEnumTag", "(T) -> Builtin.Int32"},
    {"getObjCTypeEncoding", "(T.Type) -> Builtin.RawPointer"},
    {"globalStringTablePointer", "(String) -> Builtin.RawPointer"},
    {"hopToActor", "(T) -> ()"},
    {"initialize", "(__owned T, Builtin.RawPointer) -> ()"},
    {"initializeDefaultActor", "(Builtin.NativeObject) -> ()"},
    {"initializeDistributedRemoteActor", "(T.Type) -> Builtin.RawPointer"},
    {"initializeNonDefaultDistributedActor", "(Builtin.NativeObject) -> ()"},
    {"injectEnumTag", "(inout T, Builtin.Int32) -> ()"},
    {"int_prefetch_RawPointer", "(Builtin.RawPointer, Builtin.Int32, Builtin.Int32, Builtin.Int32) -> ()"},
    {"int_prefetch_RawPointer_Int32_Int32_Int32", "(Builtin.RawPointer, Builtin.Int32, Builtin.Int32, Builtin.Int32) -> ()"},
    {"int_trap", "() -> Never"},
    {"isConcrete", "(T.Type) -> Builtin.Int1"},
    {"isOptional", "(T.Type) -> Builtin.Int1"},
    {"isUnique", "(inout T) -> Builtin.Int1"},
    {"isUnique_native", "(inout T) -> Builtin.Int1"},
    {"is_same_metatype", "(any (~Copyable & ~Escapable).Type, any (~Copyable & ~Escapable).Type)"
     " -> Builtin.Int1"},
    {"isbitwisetakable", "(T.Type) -> Builtin.Int1"},
    {"ispod", "(T.Type) -> Builtin.Int1"},
    {"load", "(Builtin.RawPointer) -> T"},
    {"loadInvariant", "(Builtin.RawPointer) -> T"},
    {"loadRaw", "(Builtin.RawPointer) -> T"},
    {"makeBorrow", "(__shared T) -> Builtin.Borrow<T>"},
    {"markDependence", "(T, U) -> T"},
    {"onFastPath", "() -> ()"},
    {"once", "(Builtin.RawPointer, @convention(c) (Builtin.RawPointer) -> ()) -> Builtin.SILToken"},
    {"onceWithContext", "(Builtin.RawPointer, @convention(c) (Builtin.RawPointer)"
     " -> (), Builtin.RawPointer) -> ()"},
    {"projectTailElems", "(T, U.Type) -> Builtin.RawPointer"},
    {"rebindMemory", "(Builtin.RawPointer, Builtin.Word) -> Builtin.Word"},
    {"reinterpretCast", "(__owned T) -> U"},
    {"release", "(T) -> ()"},
    {"removeTaskLocalValue", "(Builtin.RawPointer) -> ()"},
    {"resumeNonThrowingContinuationReturning", "(Builtin.RawUnsafeContinuation, __owned T) -> ()"},
    {"resumeThrowingContinuationReturning", "(Builtin.RawUnsafeContinuation, __owned T) -> ()"},
    {"resumeThrowingContinuationThrowing", "(Builtin.RawUnsafeContinuation, __owned any Error) -> ()"},
    {"retain", "(T) -> ()"},
    {"sizeof", "(T.Type) -> Builtin.Word"},
    {"stackAlloc", "(Builtin.Word, Builtin.Word, Builtin.Word) -> Builtin.RawPointer"},
    {"stackDealloc", "(Builtin.RawPointer) -> ()"},
    {"startAsyncLetWithLocalBuffer", "(Builtin.RawPointer?, Builtin.RawPointer?, () async throws -> T)"
     " -> Builtin.RawPointer"},
    {"staticReport", "(Builtin.Int1, Builtin.Int1, Builtin.RawPointer) -> ()"},
    {"storeRaw", "(__owned T, Builtin.RawPointer) -> ()"},
    {"strideof", "(T.Type) -> Builtin.Word"},
    {"take", "(Builtin.RawPointer) -> T"},
    {"takeArrayBackToFront", "(T.Type, Builtin.RawPointer, Builtin.RawPointer, Builtin.Word) -> ()"},
    {"takeArrayFrontToBack", "(T.Type, Builtin.RawPointer, Builtin.RawPointer, Builtin.Word) -> ()"},
    {"targetOSVersionAtLeast", "(Builtin.Int32, Builtin.Int32, Builtin.Int32) -> Builtin.Int32"},
    {"targetOSVersionOrVariantOSVersionAtLeast",
     "(Builtin.Int32, Builtin.Int32, Builtin.Int32, Builtin.Int32, Builtin.Int32, Builtin.Int32)"
     " -> Builtin.Int32"},
    {"targetVariantOSVersionAtLeast", "(Builtin.Int32, Builtin.Int32, Builtin.Int32) -> Builtin.Int32"},
    {"taskAddCancellationHandler", "(handler: () -> ()) -> UnsafeRawPointer"},
    {"taskAddPriorityEscalationHandler", "(handler: (UInt8, UInt8) -> ()) -> UnsafeRawPointer"},
    {"taskCancellationShieldPop", "() -> ()"},
    {"taskCancellationShieldPush", "() -> Builtin.Int1"},
    {"taskRemoveCancellationHandler", "(record: UnsafeRawPointer) -> ()"},
    {"taskRemovePriorityEscalationHandler", "(record: UnsafeRawPointer) -> ()"},
    {"taskRunInline", "(() async -> T) -> T"},
    {"tsanInoutAccess", "(T) -> ()"},
    {"typePtrAuthDiscriminator", "(T.Type) -> Builtin.Int64"},
    {"unexpectedError", "(any Error) -> Never"},
    {"unprotectedAddressOf", "(inout T) -> Builtin.RawPointer"},
    {"unprotectedAddressOfBorrow", "(T) -> Builtin.RawPointer"},
    {"unprotectedStackAlloc", "(Builtin.Word, Builtin.Word, Builtin.Word) -> Builtin.RawPointer"},
    {"unreachable", "() -> Never"},
    {"unsafeCastToNativeObject", "(__owned T) -> Builtin.NativeObject"},
    {"valueToBridgeObject", "(T) -> Builtin.BridgeObject"},
    {"willThrow", "(any Error) -> ()"},
    {"withUnsafeContinuation", "((Builtin.RawUnsafeContinuation) -> ()) async -> sending T"},
    {"withUnsafeThrowingContinuation", "((Builtin.RawUnsafeContinuation) -> ()) async throws -> sending T"},
    {"zeroInitializer", "() -> T"},
};

static int compare_name(const void *key, const void *entry) {
    const StrView *name = key;
    const char *other = ((const Function *)entry)->name;
    int order = strncmp(name->ptr, other, name->len);
    return order ? order : -(int)(other[name->len] != '\0');
}

static const char *find_signature(StrView name, Operand ops[3]) {
    const Function *f = name.len ? bsearch(&name, functions, sizeof(functions) / sizeof(*functions),
                                           sizeof(*functions), compare_name) : NULL;
    if (f) return f->signature;
    StrView stem = name, word;
    for (uint32_t count = 1; count <= 3; ++count) {
        ops[2] = ops[1];
        ops[1] = ops[0];
        if (!cut_word(&stem, &word) || !read_operand(word, &ops[0])) return NULL;
        for (size_t i = 0; i < sizeof(families) / sizeof(*families); ++i)
            if (families[i].count == count && sv_eq_cstr(stem, families[i].stem))
                return rule_holds(families[i].rule, ops) ? families[i].signature : NULL;
        const char *atomic = count == 1 ? atomic_signature(stem, &ops[0]) : NULL;
        if (atomic) return atomic;
    }
    return NULL;
}

bool tc_builtin_expr_visible(TcContext *ctx, const AstExpr *base) {
    if (!base || base->kind != EXPR_IDENT || !sv_eq_cstr(base->as.ident.name, "Builtin")) return false;
    if (ctx->opts.inside) return true;
    if (!ctx->own_files || ctx->cur_file >= ctx->own_file_count) return false;
    const SourceFile *sf = ctx->own_files[ctx->cur_file];
    if (!sf) return false;
    bool imported = false;
    for (uint32_t i = 0; i < sf->decl_count; ++i) {
        const AstDecl *d = sf->decls[i];
        if (!d || d->kind != DECL_IMPORT) continue;
        if (sv_eq_cstr(d->as.import_decl.path, "Builtin") && !d->as.import_decl.import_kind.len) {
            imported = true;
            break;
        }
    }
    if (!imported) return false;
    if (base->as.ident.is_module) return true;
    StrView name = base->as.ident.name;
    uint32_t generic;
    TcNameRef found;
    return !tc_lookup_var_only(ctx, name) && !tc_lookup_active_gen(ctx, name, &generic) &&
           !tc_lookup_type(ctx, name, &found);
}

TcSymbol *tc_builtin_symbol(TcContext *ctx, StrView name) {
    /* Equal types share one object in a context, so a type that nothing else can name is the place
     * where the symbol of a function is kept. It has no arguments; the pointer to them has the
     * symbol. */
    static TcType *empty;
    Operand ops[3] = {{0}};
    TcType *place = tc_intern(ctx, &(TcType){.kind = TC_TY_NOMINAL, .as.nominal = {
        .module = sv_from_cstr("Builtin()"), .name = name, .type_args = &empty, .type_def_idx = TC_NO_INDEX}});
    if (place->as.nominal.type_args != &empty) return (TcSymbol *)(void *)place->as.nominal.type_args;
    const char *signature = find_signature(name, ops);
    if (!signature) return NULL;
    TcSymbol *sym = make_symbol(ctx, name, signature, ops);
    place->as.nominal.type_args = (TcType **)(void *)sym;
    return sym;
}
