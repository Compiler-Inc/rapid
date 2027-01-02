#define _POSIX_C_SOURCE 200809L

#include "typecheck_image.h"

static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6;
}

char *tc_arena_printf(Arena *a, const char *fmt, ...) {
    va_list ap, ap2;
    va_start(ap, fmt);
    va_copy(ap2, ap);
    int n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (n < 0) {
        va_end(ap2);
        return arena_copy_cstr(a, "");
    }
    char *buf = (char *)arena_alloc(a, (size_t)n + 1u, 1u);
    vsnprintf(buf, (size_t)n + 1u, fmt, ap2);
    va_end(ap2);
    return buf;
}

StrView tc_sv_trim(StrView s) {
    while (s.len > 0 && isspace((unsigned char)s.ptr[0])) {
        s.ptr++;
        s.len--;
    }
    while (s.len > 0 && isspace((unsigned char)s.ptr[s.len - 1])) {
        s.len--;
    }
    return s;
}

char *tc_sv_to_cstr(Arena *a, StrView s) {
    return arena_copy_bytes(a, s.ptr ? s.ptr : "", s.len);
}

void tc_grow(void **ptr, uint32_t *cap, size_t elem_size, uint32_t min_cap) {
    if (*cap >= min_cap) return;
    uint32_t ncap = (*cap == 0) ? 16u : *cap * 2u;
    while (ncap < min_cap) ncap *= 2u;
    void *nb = realloc(*ptr, (size_t)ncap * elem_size);
    if (!nb) abort();
    *ptr = nb;
    *cap = ncap;
}

bool tc_prim_is_int(TcPrimKind p) {
    return p >= TC_PRIM_INT && p <= TC_PRIM_UINT64;
}

bool tc_prim_is_float(TcPrimKind p) {
    return p == TC_PRIM_DOUBLE || p == TC_PRIM_FLOAT || p == TC_PRIM_CGFLOAT;
}

bool tc_prim_is_numeric(TcPrimKind p) {
    return tc_prim_is_int(p) || tc_prim_is_float(p);
}

bool tc_prim_is_comparable(TcPrimKind p) {
    return tc_prim_is_numeric(p) || p == TC_PRIM_STRING ||
           p == TC_PRIM_CHARACTER || p == TC_PRIM_SUBSTRING;
}

const char *tc_prim_name(TcPrimKind p) {
    switch (p) {
        case TC_PRIM_VOID:          return "Void";
        case TC_PRIM_NEVER:         return "Never";
        case TC_PRIM_BOOL:          return "Bool";
        case TC_PRIM_INT:           return "Int";
        case TC_PRIM_INT8:          return "Int8";
        case TC_PRIM_INT16:         return "Int16";
        case TC_PRIM_INT32:         return "Int32";
        case TC_PRIM_INT64:         return "Int64";
        case TC_PRIM_UINT:          return "UInt";
        case TC_PRIM_UINT8:         return "UInt8";
        case TC_PRIM_UINT16:        return "UInt16";
        case TC_PRIM_UINT32:        return "UInt32";
        case TC_PRIM_UINT64:        return "UInt64";
        case TC_PRIM_DOUBLE:        return "Double";
        case TC_PRIM_FLOAT:         return "Float";
        case TC_PRIM_CGFLOAT:       return "CGFloat";
        case TC_PRIM_STRING:        return "String";
        case TC_PRIM_CHARACTER:     return "Character";
        case TC_PRIM_SUBSTRING:     return "Substring";
        case TC_PRIM_STATIC_STRING: return "StaticString";
    }
    return "Void";
}

bool tc_lookup_prim_kind(StrView name, TcPrimKind *out) {
    if (sv_eq_cstr(name, "Void"))         { *out = TC_PRIM_VOID; return true; }
    if (sv_eq_cstr(name, "Never"))        { *out = TC_PRIM_NEVER; return true; }
    if (sv_eq_cstr(name, "Bool"))         { *out = TC_PRIM_BOOL; return true; }
    if (sv_eq_cstr(name, "Int"))          { *out = TC_PRIM_INT; return true; }
    if (sv_eq_cstr(name, "Int8"))         { *out = TC_PRIM_INT8; return true; }
    if (sv_eq_cstr(name, "Int16"))        { *out = TC_PRIM_INT16; return true; }
    if (sv_eq_cstr(name, "Int32"))        { *out = TC_PRIM_INT32; return true; }
    if (sv_eq_cstr(name, "Int64"))        { *out = TC_PRIM_INT64; return true; }
    if (sv_eq_cstr(name, "UInt"))         { *out = TC_PRIM_UINT; return true; }
    if (sv_eq_cstr(name, "UInt8"))        { *out = TC_PRIM_UINT8; return true; }
    if (sv_eq_cstr(name, "UInt16"))       { *out = TC_PRIM_UINT16; return true; }
    if (sv_eq_cstr(name, "UInt32"))       { *out = TC_PRIM_UINT32; return true; }
    if (sv_eq_cstr(name, "UInt64"))       { *out = TC_PRIM_UINT64; return true; }
    if (sv_eq_cstr(name, "Double"))       { *out = TC_PRIM_DOUBLE; return true; }
    if (sv_eq_cstr(name, "Float"))        { *out = TC_PRIM_FLOAT; return true; }
    if (sv_eq_cstr(name, "CGFloat"))      { *out = TC_PRIM_CGFLOAT; return true; }
    if (sv_eq_cstr(name, "String"))       { *out = TC_PRIM_STRING; return true; }
    if (sv_eq_cstr(name, "Character"))    { *out = TC_PRIM_CHARACTER; return true; }
    if (sv_eq_cstr(name, "Substring"))    { *out = TC_PRIM_SUBSTRING; return true; }
    if (sv_eq_cstr(name, "StaticString")) { *out = TC_PRIM_STATIC_STRING; return true; }
    return false;
}

/* A type that is not found yet is `_` for the reader. Its number depends on what was checked before, so on the order of files. */
static void hide_numbers(char *msg) {
    char *to = msg;
    for (const char *s = msg; *s;) {
        if (s[0] == '?' && s[1] == 'T' && isdigit((unsigned char)s[2])) {
            for (s += 2; isdigit((unsigned char)*s);) s++;
            *to++ = '_';
        } else *to++ = *s++;
    }
    *to = '\0';
}

void tc_diag_emit(TcContext *ctx, TcDiagSeverity sev, SrcLoc loc, const char *fmt, ...) {
    if (ctx->silent) {
        if (sev == TC_DIAG_ERROR) ctx->spec_had_error = true;
        return;
    }
    if (ctx->muted || tc_is_imported(ctx->cur_file)) return;
    va_list ap, ap2;
    va_start(ap, fmt);
    va_copy(ap2, ap);
    int n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    char *msg = (char *)arena_alloc(&ctx->arena, (size_t)(n > 0 ? n : 0) + 1u, 1u);
    if (n > 0) vsnprintf(msg, (size_t)n + 1u, fmt, ap2);
    else msg[0] = '\0';
    va_end(ap2);

    /* A type that is open or unknown proves nothing: the library may well give
     * it what is missing here. */
    if (sev == TC_DIAG_ERROR && (strstr(msg, "?open") || strstr(msg, "<error>"))) {
        (void)tc_mk_unknown(ctx);
        return;
    }
    hide_numbers(msg);

    if (sev == TC_DIAG_ERROR) {
        uint32_t max_e = ctx->opts.max_errors ? ctx->opts.max_errors : 64u;
        if (ctx->error_count >= max_e) return;
        ctx->error_count++;
    } else {
        ctx->warning_count++;
    }

    tc_grow((void **)&ctx->diags.items, &ctx->diags.cap, sizeof(TcDiag), ctx->diags.count + 1u);
    TcDiag *d = &ctx->diags.items[ctx->diags.count++];
    d->severity = sev;
    d->line = loc.line ? loc.line : 1u;
    d->col = loc.col ? loc.col : 1u;
    d->msg = msg;
    d->file = ctx->cur_file;

    if (ctx->opts.print_diags) {
        FILE *out = ctx->opts.diag_stream ? ctx->opts.diag_stream : stderr;
        fprintf(out, "%u:%u: %s: %s\n",
                d->line, d->col,
                sev == TC_DIAG_ERROR ? "error" : "warning",
                d->msg);
    }
}

TcType *tc_mk_error(TcContext *ctx) {
    return tc_intern(ctx, &(TcType){.kind = TC_TY_ERROR});
}

/* The error type also stands for a type the checker cannot determine.
 * It satisfies every constraint, so one gap never causes a second report.
 * Count the gaps so that silence is not mistaken for coverage. */
TcType *tc_mk_unknown(TcContext *ctx) {
    if (!ctx->silent) ++ctx->gap_count;
    else ctx->spec_cost += tc_conversion_cost(ctx, TC_CONV_UNKNOWN, 20);
    return tc_mk_error(ctx);
}

TcType *tc_mk_any(TcContext *ctx) {
    return tc_intern(ctx, &(TcType){.kind = TC_TY_ANY});
}

/* AnyObject is modelled as Any limited to class instances. Its members are
 * those of every Objective-C class, looked up when the program runs. */
TcType *tc_mk_any_object(TcContext *ctx) {
    return tc_with_exist(ctx, tc_mk_any(ctx), TC_EXIST_ANY_OBJECT);
}

TcType *tc_mk_prim(TcContext *ctx, TcPrimKind p) {
    return tc_intern(ctx, &(TcType){.kind = TC_TY_PRIM, .as.prim = p});
}

TcType *tc_mk_void(TcContext *ctx) { return tc_mk_prim(ctx, TC_PRIM_VOID); }

TcType *tc_mk_bool(TcContext *ctx) { return tc_mk_prim(ctx, TC_PRIM_BOOL); }

TcType *tc_mk_int(TcContext *ctx) { return tc_mk_prim(ctx, TC_PRIM_INT); }

TcType *tc_mk_double(TcContext *ctx) { return tc_mk_prim(ctx, TC_PRIM_DOUBLE); }

TcType *tc_mk_string(TcContext *ctx) { return tc_mk_prim(ctx, TC_PRIM_STRING); }

TcType *tc_mk_never(TcContext *ctx) { return tc_mk_prim(ctx, TC_PRIM_NEVER); }

TcType *tc_mk_opt(TcContext *ctx, TcType *inner) {
    return tc_intern(ctx, &(TcType){.kind = TC_TY_OPTIONAL, .as.inner = inner});
}

/* T! is an optional whose uses may be unwrapped without writing it. */
TcType *tc_mk_iuo(TcContext *ctx, TcType *inner) {
    return tc_intern(ctx, &(TcType){.kind = TC_TY_OPTIONAL, .as.inner = inner, .implicit_unwrap = true});
}

TcType *tc_init_result(TcContext *ctx, TcType *made, bool failable, bool forced) {
    return forced ? tc_mk_iuo(ctx, made) : failable ? tc_mk_opt(ctx, made) : made;
}

TcType *tc_mk_array(TcContext *ctx, TcType *elem) {
    return tc_intern(ctx, &(TcType){.kind = TC_TY_ARRAY, .as.inner = elem});
}

TcType *tc_mk_set(TcContext *ctx, TcType *elem) {
    return tc_intern(ctx, &(TcType){.kind = TC_TY_SET, .as.inner = elem});
}

TcType *tc_mk_dict(TcContext *ctx, TcType *key, TcType *val) {
    return tc_intern(ctx, &(TcType){.kind = TC_TY_DICT, .as.dict = {key, val}});
}

TcType *tc_mk_meta(TcContext *ctx, TcType *inner) {
    return tc_intern(ctx, &(TcType){.kind = TC_TY_METATYPE, .as.inner = inner});
}

bool tc_is_existential(TcContext *ctx, TcType *ty) {
    ty = tc_unwrap_alias(ctx, tc_resolve(ctx, ty));
    if (ty->opaque) return false;
    if (ty->kind == TC_TY_METATYPE) return !(ty->exist & TC_EXIST_ITSELF) && tc_is_existential(ctx, ty->as.inner);
    return ty->kind == TC_TY_ANY || (ty->kind == TC_TY_NOMINAL && ty->as.nominal.type_def_idx < ctx->typedef_count &&
                                     ctx->typedefs[ty->as.nominal.type_def_idx].kind == TC_NOM_PROTOCOL);
}

TcType *tc_mk_meta_of(TcContext *ctx, TcType *inner) {
    return tc_with_exist(ctx, tc_mk_meta(ctx, inner), tc_is_existential(ctx, inner) ? TC_EXIST_ITSELF : 0u);
}

TcType *tc_mk_gen(TcContext *ctx, StrView name, uint32_t id) {
    return tc_intern(ctx, &(TcType){.kind = TC_TY_GEN_PARAM, .as.gen_param = {name, id}});
}

TcType *tc_mk_tuple(TcContext *ctx, const TcTupleElem *elems, uint32_t count) {
    if (count == 0) return tc_mk_void(ctx);
    TcType *t = ARENA_ALLOC(&ctx->arena, TcType);
    t->kind = TC_TY_TUPLE;
    t->as.tuple.count = count;
    t->as.tuple.elems = ARENA_ALLOC_N(&ctx->arena, TcTupleElem, count);
    memcpy(t->as.tuple.elems, elems, sizeof(TcTupleElem) * count);
    tc_note_shape(ctx, t);
    return t;
}

TcType *tc_mk_func(TcContext *ctx, const TcFuncParam *params, uint32_t count,
                   TcType *ret, bool is_throws, bool is_async) {
    TcType *t = ARENA_ALLOC(&ctx->arena, TcType);
    t->kind = TC_TY_FUNC;
    t->as.func.param_count = count;
    if (count > 0) {
        t->as.func.params = ARENA_ALLOC_N(&ctx->arena, TcFuncParam, count);
        memcpy(t->as.func.params, params, sizeof(TcFuncParam) * count);
    }
    t->as.func.ret = ret ? ret : tc_mk_void(ctx);
    t->as.func.is_throws = is_throws;
    t->as.func.is_async = is_async;
    return t;
}

TcType *tc_mk_nominal(TcContext *ctx, StrView mod, StrView name,
                      TcType *const *type_args, uint32_t type_arg_count,
                      uint32_t def_idx) {
    /* The library has a second name for this type, and only one of the two is the name of the type. */
    if (def_idx < ctx->typedef_count && ctx->typedefs[def_idx].is_builtin && sv_eq_cstr(name, "UnicodeScalar"))
        name = sv_from_cstr("Unicode.Scalar");
    return tc_intern(ctx, &(TcType){.kind = TC_TY_NOMINAL, .as.nominal = {
        .module = mod, .name = name, .type_args = (TcType **)(uintptr_t)type_args,
        .type_arg_count = type_arg_count, .type_def_idx = def_idx}});
}

TcType *tc_mk_tvar(TcContext *ctx, TcLitKind lit_kind, bool from_literal) {
    uint32_t id = ctx->tvar_count++;
    tc_grow((void **)&ctx->tvars, &ctx->tvar_cap, sizeof(TcTypeVar), ctx->tvar_count);
    TcType *type = id < ctx->tvar_made ? ctx->tvars[id].type : NULL;
    if (!type) {
        type = ARENA_ALLOC(&ctx->arena, TcType);
        type->kind = TC_TY_VAR;
        type->as.var.id = id;
        ctx->tvar_made = id + 1u;
    }
    if (!ctx->silent) ctx->tvar_kept = ctx->tvar_count;
    ctx->tvars[id] = (TcTypeVar){.type = type, .lit_kind = lit_kind, .from_literal = from_literal};
    return type;
}

/* A trial leaves nothing behind that mentions its variables, so the next one can use them again.
 * Work that a trial started and that counts for good, like the type of a property, keeps its own. */
void tc_drop_tvars(TcContext *ctx, uint32_t first) {
    if (first < ctx->tvar_kept) first = ctx->tvar_kept;
    if (first < ctx->tvar_count) ctx->tvar_count = first;
}

void tc_fmt_append(char *buf, size_t cap, size_t *pos, const char *s) {
    size_t len = strlen(s);
    if (*pos < cap) {
        size_t avail = cap - *pos - 1u;
        size_t copy = len < avail ? len : avail;
        memcpy(buf + *pos, s, copy);
        buf[*pos + copy] = '\0';
    }
    *pos += len;
}

static void fmt_append_sv(char *buf, size_t cap, size_t *pos, StrView sv) {
    if (*pos < cap && sv.len > 0) {
        size_t avail = cap - *pos - 1u;
        size_t copy = sv.len < avail ? sv.len : avail;
        memcpy(buf + *pos, sv.ptr, copy);
        buf[*pos + copy] = '\0';
    }
    *pos += sv.len;
}

static void fmt_type_rec(const TcContext *ctx, const TcType *ty, char *buf, size_t cap,
                         size_t *pos, uint32_t depth) {
    if (!ty || depth > 16) {
        tc_fmt_append(buf, cap, pos, "<error>");
        return;
    }
    const TcType *r = tc_resolve(ctx, (TcType *)ty);
    if (r->opaque && r->opaque->base) { /* (some P).A */
        bool deeper = r->opaque->base->opaque && r->opaque->base->opaque->base;
        if (!deeper) tc_fmt_append(buf, cap, pos, "(");
        fmt_type_rec(ctx, r->opaque->base, buf, cap, pos, depth + 1u);
        tc_fmt_append(buf, cap, pos, deeper ? "." : ").");
        fmt_append_sv(buf, cap, pos, r->opaque->member);
        return;
    }
    if (r->opaque) tc_fmt_append(buf, cap, pos, "some ");
    switch (r->kind) {
        case TC_TY_ERROR:
            tc_fmt_append(buf, cap, pos, "<error>");
            break;
        case TC_TY_ANY:
            tc_fmt_append(buf, cap, pos, r->exist & TC_EXIST_ANY_OBJECT ? "AnyObject" : "Any");
            break;
        case TC_TY_PRIM:
            tc_fmt_append(buf, cap, pos, tc_prim_name(r->as.prim));
            break;
        case TC_TY_VAR: {
            char tmp[32];
            if (r->as.var.id < ctx->tvar_count) {
                TcLitKind lk = ctx->tvars[r->as.var.id].lit_kind;
                if (lk == TC_LIT_INT) { tc_fmt_append(buf, cap, pos, "Int"); break; }
                if (lk == TC_LIT_FLOAT) { tc_fmt_append(buf, cap, pos, "Double"); break; }
                if (lk == TC_LIT_STRING) { tc_fmt_append(buf, cap, pos, "String"); break; }
                if (lk == TC_LIT_NIL) { tc_fmt_append(buf, cap, pos, "nil"); break; }
                if (lk == TC_LIT_EMPTY_ARRAY) { tc_fmt_append(buf, cap, pos, "[_]"); break; }
                if (lk == TC_LIT_EMPTY_DICT) { tc_fmt_append(buf, cap, pos, "[_ : _]"); break; }
            }
            snprintf(tmp, sizeof(tmp), ctx->tvars[r->as.var.id].open ? "?open%u" : "?T%u", r->as.var.id);
            tc_fmt_append(buf, cap, pos, tmp);
            break;
        }
        case TC_TY_GEN_PARAM:
            fmt_append_sv(buf, cap, pos, r->as.gen_param.name);
            break;
        case TC_TY_OPTIONAL: {
            const TcType *in = tc_resolve(ctx, r->as.inner);
            bool paren = in->kind == TC_TY_FUNC ||
                         (in->kind == TC_TY_NOMINAL && in->as.nominal.sendable_keypath);
            if (paren) tc_fmt_append(buf, cap, pos, "(");
            fmt_type_rec(ctx, in, buf, cap, pos, depth + 1u);
            if (paren) tc_fmt_append(buf, cap, pos, ")");
            tc_fmt_append(buf, cap, pos, "?");
            break;
        }
        case TC_TY_ARRAY:
            tc_fmt_append(buf, cap, pos, "[");
            fmt_type_rec(ctx, r->as.inner, buf, cap, pos, depth + 1u);
            tc_fmt_append(buf, cap, pos, "]");
            break;
        case TC_TY_SET:
            tc_fmt_append(buf, cap, pos, "Set<");
            fmt_type_rec(ctx, r->as.inner, buf, cap, pos, depth + 1u);
            tc_fmt_append(buf, cap, pos, ">");
            break;
        case TC_TY_DICT:
            tc_fmt_append(buf, cap, pos, "[");
            fmt_type_rec(ctx, r->as.dict.key, buf, cap, pos, depth + 1u);
            tc_fmt_append(buf, cap, pos, ": ");
            fmt_type_rec(ctx, r->as.dict.val, buf, cap, pos, depth + 1u);
            tc_fmt_append(buf, cap, pos, "]");
            break;
        case TC_TY_METATYPE:
            fmt_type_rec(ctx, r->as.inner, buf, cap, pos, depth + 1u);
            tc_fmt_append(buf, cap, pos, ".Type");
            break;
        case TC_TY_TUPLE:
            if (tc_is_repeat(r)) {
                tc_fmt_append(buf, cap, pos, "repeat ");
                fmt_type_rec(ctx, r->as.tuple.elems[0].type, buf, cap, pos, depth + 1u);
                break;
            }
            tc_fmt_append(buf, cap, pos, tc_is_pack(r) ? "Pack(" : "(");
            for (uint32_t i = 0; i < r->as.tuple.count; i++) {
                if (i > 0) tc_fmt_append(buf, cap, pos, ", ");
                if (r->as.tuple.elems[i].label.len > 0 &&
                    !sv_eq_cstr(r->as.tuple.elems[i].label, "_")) {
                    fmt_append_sv(buf, cap, pos, r->as.tuple.elems[i].label);
                    tc_fmt_append(buf, cap, pos, ": ");
                }
                fmt_type_rec(ctx, r->as.tuple.elems[i].type, buf, cap, pos, depth + 1u);
            }
            tc_fmt_append(buf, cap, pos, ")");
            break;
        case TC_TY_FUNC:
            tc_fmt_append(buf, cap, pos, "(");
            for (uint32_t i = 0; i < r->as.func.param_count; i++) {
                if (i > 0) tc_fmt_append(buf, cap, pos, ", ");
                if (r->as.func.params[i].is_inout) tc_fmt_append(buf, cap, pos, "inout ");
                fmt_type_rec(ctx, r->as.func.params[i].type, buf, cap, pos, depth + 1u);
                if (r->as.func.params[i].is_variadic) tc_fmt_append(buf, cap, pos, "...");
            }
            tc_fmt_append(buf, cap, pos, ") ");
            if (r->as.func.is_async) tc_fmt_append(buf, cap, pos, "async ");
            if (r->as.func.is_throws && r->as.func.thrown) {
                const TcType *thrown = tc_resolve(ctx, r->as.func.thrown);
                if (thrown->kind != TC_TY_PRIM || thrown->as.prim != TC_PRIM_NEVER) {
                    tc_fmt_append(buf, cap, pos, "throws(");
                    fmt_type_rec(ctx, thrown, buf, cap, pos, depth + 1u);
                    tc_fmt_append(buf, cap, pos, ") ");
                }
            } else if (r->as.func.is_throws) {
                tc_fmt_append(buf, cap, pos, "throws ");
            }
            tc_fmt_append(buf, cap, pos, "-> ");
            fmt_type_rec(ctx, r->as.func.ret, buf, cap, pos, depth + 1u);
            break;
        case TC_TY_NOMINAL: {
            if (r->as.nominal.sendable_keypath) tc_fmt_append(buf, cap, pos, "any ");
            /* Owner<Int>.Nested: the arguments belong to the owner. */
            StrView inner_name = sv_empty(), shown = r->as.nominal.name;
            if (r->as.nominal.type_arg_count > 0 && r->as.nominal.type_def_idx < ctx->typedef_count) {
                uint32_t outer = ctx->typedefs[r->as.nominal.type_def_idx].outer_name_len;
                if (outer && outer < shown.len) {
                    inner_name = sv_make(shown.ptr + outer, shown.len - outer);
                    shown.len = outer;
                }
            }
            fmt_append_sv(buf, cap, pos, shown);
            uint32_t shown_args = r->as.nominal.type_arg_count;
            /* Owner<Int>.Nested<String>: the rest are the type's own. */
            if (inner_name.len && ctx->typedefs[r->as.nominal.type_def_idx].outer_gens)
                shown_args = ctx->typedefs[r->as.nominal.type_def_idx].outer_gens;
            for (uint32_t i = 0; i < r->as.nominal.type_arg_count; i++) {
                if (i == shown_args) {
                    tc_fmt_append(buf, cap, pos, ">");
                    fmt_append_sv(buf, cap, pos, inner_name);
                    inner_name = sv_empty();
                }
                tc_fmt_append(buf, cap, pos, i == 0 || i == shown_args ? "<" : ", ");
                fmt_type_rec(ctx, r->as.nominal.type_args[i], buf, cap, pos, depth + 1u);
            }
            if (r->as.nominal.type_arg_count > 0) tc_fmt_append(buf, cap, pos, ">");
            fmt_append_sv(buf, cap, pos, inner_name);
            if (r->as.nominal.sendable_keypath) tc_fmt_append(buf, cap, pos, " & Sendable");
            break;
        }
    }
}

int tc_format_type(const TcContext *ctx, const TcType *ty, char *buf, size_t cap) {
    if (!buf || cap == 0) return 0;
    buf[0] = '\0';
    size_t pos = 0;
    fmt_type_rec(ctx, ty, buf, cap, &pos, 0);
    return (int)pos;
}

char *tc_ty_str(TcContext *ctx, const TcType *ty) {
    char buf[256];
    tc_format_type(ctx, ty, buf, sizeof(buf));
    return arena_copy_cstr(&ctx->arena, buf);
}

uint32_t tc_trail_mark(const TcContext *ctx) {
    return ctx->trail_count;
}

void tc_trail_rollback(TcContext *ctx, uint32_t mark) {
    while (ctx->trail_count > mark) {
        ctx->trail_count--;
        TcTrailEntry e = ctx->trail[ctx->trail_count];
        ctx->tvars[e.var_id] = e.previous;
    }
}

void tc_trail_push(TcContext *ctx, uint32_t var_id) {
    TcTypeVar *tv = &ctx->tvars[var_id];
    tc_grow((void **)&ctx->trail, &ctx->trail_cap, sizeof(TcTrailEntry), ctx->trail_count + 1u);
    TcTrailEntry *e = &ctx->trail[ctx->trail_count++];
    e->var_id = var_id;
    e->previous = *tv;
    tv->bound_in_trial = ctx->silent;
}

TcType *(tc_resolve)(const TcContext *ctx, TcType *ty) {
    if (!ty) return NULL;
    uint32_t guard = 0;
    while (ty->kind == TC_TY_VAR && guard < 128u) {
        uint32_t id = ty->as.var.id;
        if (id >= ctx->tvar_count || !ctx->tvars[id].bound) break;
        ty = ctx->tvars[id].bound;
        guard++;
    }
    return ty;
}

bool tc_occurs(const TcContext *ctx, uint32_t var_id, TcType *ty, uint32_t depth) {
    if (!ty || depth > 32u) return false;
    ty = tc_resolve(ctx, ty);
    if (ty->opaque && ty->opaque->base && tc_occurs(ctx, var_id, (TcType *)(uintptr_t)ty->opaque->base, depth + 1u)) return true;
    for (uint32_t i = 0; ty->opaque && i < ty->opaque->arg_count; ++i)
        if (tc_occurs(ctx, var_id, ty->opaque->args[i], depth + 1u)) return true;
    switch (ty->kind) {
        case TC_TY_VAR:
            return ty->as.var.id == var_id;
        case TC_TY_OPTIONAL:
        case TC_TY_ARRAY:
        case TC_TY_SET:
        case TC_TY_METATYPE:
            return tc_occurs(ctx, var_id, ty->as.inner, depth + 1u);
        case TC_TY_DICT:
            return tc_occurs(ctx, var_id, ty->as.dict.key, depth + 1u) ||
                   tc_occurs(ctx, var_id, ty->as.dict.val, depth + 1u);
        case TC_TY_TUPLE:
            for (uint32_t i = 0; i < ty->as.tuple.count; i++) {
                if (tc_occurs(ctx, var_id, ty->as.tuple.elems[i].type, depth + 1u)) return true;
            }
            return false;
        case TC_TY_FUNC:
            for (uint32_t i = 0; i < ty->as.func.param_count; i++) {
                if (tc_occurs(ctx, var_id, ty->as.func.params[i].type, depth + 1u)) return true;
            }
            return tc_occurs(ctx, var_id, ty->as.func.ret, depth + 1u);
        case TC_TY_NOMINAL:
            for (uint32_t i = 0; i < ty->as.nominal.type_arg_count; i++) {
                if (tc_occurs(ctx, var_id, ty->as.nominal.type_args[i], depth + 1u)) return true;
            }
            return false;
        default:
            return false;
    }
}

TcType *(tc_unwrap_alias)(TcContext *ctx, TcType *ty) {
    uint32_t guard = 0;
    while (ty && ty->kind == TC_TY_NOMINAL && ty->as.nominal.type_def_idx != TC_NO_INDEX && guard < 16u) {
        TcTypeDef *td = &ctx->typedefs[ty->as.nominal.type_def_idx];
        if (td->kind != TC_NOM_TYPEALIAS || (!td->alias_target && !tc_alias_target(ctx, (uint32_t)(td - ctx->typedefs)))) break;
        td = &ctx->typedefs[ty->as.nominal.type_def_idx];
        ty = tc_resolve(ctx, td->alias_target);
        guard++;
    }
    return ty;
}

/* The value of a T! where an optional cannot be used. */
TcType *tc_force_implicit(TcContext *ctx, TcType *ty) {
    ty = tc_unwrap_alias(ctx, tc_resolve(ctx, ty));
    return ty && ty->kind == TC_TY_OPTIONAL && ty->implicit_unwrap
         ? tc_unwrap_alias(ctx, tc_resolve(ctx, ty->as.inner)) : ty;
}

/* The unwrapping belongs to the declaration written with T!. A new name
 * bound to its value is an ordinary optional. */
TcType *tc_plain_optional(TcContext *ctx, TcType *ty) {
    TcType *t = tc_resolve(ctx, ty);
    return t && t->kind == TC_TY_OPTIONAL && t->implicit_unwrap ? tc_mk_opt(ctx, t->as.inner) : ty;
}

TcType *tc_subst_lookup(const TcSubst *s, uint32_t gen_id) {
    for (uint32_t i = 0; i < s->count; i++) {
        if (s->pairs[i].gen_id == gen_id) {
            if (s->requested) *s->requested |= UINT64_C(1) << i;
            return s->pairs[i].replacement;
        }
    }
    return NULL;
}

void tc_subst_add(TcSubst *s, uint32_t gen_id, TcType *repl) {
    if (s->count < 64u) {
        s->pairs[s->count].gen_id = gen_id;
        s->pairs[s->count].replacement = repl;
        s->count++;
    }
}

/* T.Element follows T: once T stands for a known type, so does its member. */
static TcType *subst_projection(TcContext *ctx, uint32_t id, const TcSubst *s, uint32_t depth) {
    const TcProjection *p = id < ctx->gen_slot_cap ? ctx->gen_slots[id].projection : NULL;
    if (!p || depth > 24u) return NULL;
    TcType *old = (TcType *)(uintptr_t)p->base, *base = tc_subst(ctx, old, s, depth + 1u);
    if (base == old && !tc_subst_lookup(s, p->base_id)) return NULL;
    base = tc_unwrap_alias(ctx, tc_resolve(ctx, base));
    return base->kind == TC_TY_VAR ? NULL : tc_project_type(ctx, base, p->member);
}

/* `Output` in an extension of the library's Publisher is that of the receiver. */
static TcType *subst_primary(TcContext *ctx, TcType *self, StrView name) {
    self = tc_unwrap_alias(ctx, tc_resolve(ctx, self));
    if (self->kind == TC_TY_METATYPE) self = tc_unwrap_alias(ctx, tc_resolve(ctx, self->as.inner));
    if (self->kind == TC_TY_VAR || self->kind == TC_TY_ERROR) return NULL;
    uint32_t tid = tc_get_type_def_for_type(ctx, self);
    if (tid < ctx->typedef_count && ctx->typedefs[tid].kind == TC_NOM_PROTOCOL) return NULL;
    return tc_project_type(ctx, self, name);
}

TcType *tc_subst(TcContext *ctx, TcType *ty, const TcSubst *s, uint32_t depth) {
    if (!ty || !s || (s->count == 0 && !s->self_type) || depth > 24u) return ty;
    if (ty->kind == TC_TY_VAR) ty = tc_resolve(ctx, ty);
    if (ty->closed) return ty;
    const TcOpaque *opaque = ty->opaque ? tc_subst_opaque(ctx, ty->opaque, s, depth) : NULL;
    if (opaque != ty->opaque) {
        TcType changed = *ty;
        changed.opaque = opaque;
        ty = tc_intern(ctx, &changed);
    }
    switch (ty->kind) {
        case TC_TY_GEN_PARAM: {
            TcType *r = tc_subst_lookup(s, ty->as.gen_param.id);
            const TcGenSlot *slot = ty->as.gen_param.id < ctx->gen_slot_cap ? &ctx->gen_slots[ty->as.gen_param.id] : NULL;
            StrView primary = slot ? slot->primary : sv_empty(); /* the slots can move */
            if (!r && s->self_type && !s->keeps_members && slot && slot->associated)
                r = tc_project_type(ctx, s->self_type, slot->associated->decl->as.alias_decl.name.name);
            if (!r && s->self_type && !s->keeps_members && primary.len) r = subst_primary(ctx, s->self_type, primary);
            if (!r) r = subst_projection(ctx, ty->as.gen_param.id, s, depth);
            return r ? r : ty;
        }
        case TC_TY_OPTIONAL: {
            TcType *inner = tc_subst(ctx, ty->as.inner, s, depth + 1u);
            if (inner == ty->as.inner) return ty;
            return ty->implicit_unwrap ? tc_mk_iuo(ctx, inner) : tc_mk_opt(ctx, inner);
        }
        case TC_TY_ARRAY: {
            TcType *inner = tc_subst(ctx, ty->as.inner, s, depth + 1u);
            return inner == ty->as.inner ? ty : tc_mk_array(ctx, inner);
        }
        case TC_TY_SET: {
            TcType *inner = tc_subst(ctx, ty->as.inner, s, depth + 1u);
            return inner == ty->as.inner ? ty : tc_mk_set(ctx, inner);
        }
        case TC_TY_METATYPE: {
            TcType *inner = tc_subst(ctx, ty->as.inner, s, depth + 1u);
            if (inner == ty->as.inner) return ty;
            /* `T.Type` with a protocol type for T is the type of that alone. */
            return (ty->exist & TC_EXIST_ITSELF || !tc_is_existential(ctx, inner) ? tc_mk_meta_of : tc_mk_meta)(
                ctx, inner);
        }
        case TC_TY_DICT: {
            TcType *k = tc_subst(ctx, ty->as.dict.key, s, depth + 1u);
            TcType *v = tc_subst(ctx, ty->as.dict.val, s, depth + 1u);
            return (k == ty->as.dict.key && v == ty->as.dict.val) ? ty : tc_mk_dict(ctx, k, v);
        }
        case TC_TY_TUPLE: {
            if (ty->exist || tc_has_repeat(ty)) return tc_subst_tuple_packs(ctx, ty, s, depth);
            uint32_t n = ty->as.tuple.count;
            TcScratchMark sm = {0};
            bool on_scratch = n > 8u;
            if (on_scratch) sm = tc_scratch_mark(ctx);
            TcTupleElem few[8], *es = on_scratch ? TC_SCRATCH_N(ctx, TcTupleElem, n) : few;
            bool same = true;
            for (uint32_t i = 0; i < n; i++) {
                es[i] = ty->as.tuple.elems[i];
                es[i].type = tc_subst(ctx, es[i].type, s, depth + 1u);
                same &= es[i].type == ty->as.tuple.elems[i].type;
            }
            TcType *res = same ? ty : tc_mk_tuple(ctx, es, n);
            if (on_scratch) tc_scratch_release(ctx, sm);
            return res;
        }
        case TC_TY_FUNC: {
            uint32_t n = ty->as.func.param_count;
            TcScratchMark sm = {0};
            bool on_scratch = n > 8u;
            if (on_scratch) sm = tc_scratch_mark(ctx);
            TcFuncParam few[8], *ps = on_scratch ? TC_SCRATCH_N(ctx, TcFuncParam, n) : few;
            TcType *ret = tc_subst(ctx, ty->as.func.ret, s, depth + 1u);
            TcType *thrown = tc_subst(ctx, ty->as.func.thrown, s, depth + 1u);
            bool same = ret == ty->as.func.ret && thrown == ty->as.func.thrown;
            if (tc_has_repeat(ty)) {
                ps = tc_subst_func_packs(ctx, ty, s, depth, &n);
                same = false;
            } else for (uint32_t i = 0; i < n; i++) {
                ps[i] = ty->as.func.params[i];
                ps[i].type = tc_subst(ctx, ty->as.func.params[i].type, s, depth + 1u);
                same &= ps[i].type == ty->as.func.params[i].type;
            }
            if (same) {
                if (on_scratch) tc_scratch_release(ctx, sm);
                return ty;
            }
            TcType *nft = tc_mk_func(ctx, ps, n, ret,
                                     ty->as.func.is_throws, ty->as.func.is_async);
            if (on_scratch) tc_scratch_release(ctx, sm);
            nft->as.func.is_escaping = ty->as.func.is_escaping;
            nft->as.func.is_sendable = ty->as.func.is_sendable;
            nft->as.func.is_main_actor = ty->as.func.is_main_actor;
            nft->as.func.is_caller_isolated = ty->as.func.is_caller_isolated;
            nft->as.func.sending_result = ty->as.func.sending_result;
            nft->as.func.is_isolated_any = ty->as.func.is_isolated_any;
            nft->as.func.global_actor = ty->as.func.global_actor;
            nft->as.func.is_written = ty->as.func.is_written;
            nft->as.func.convention = ty->as.func.convention;
            if (thrown) tc_set_thrown(ctx, nft, thrown);
            return nft;
        }
        case TC_TY_NOMINAL: {
            if (s->self_type && ty->as.nominal.name.len == 4u &&
                sv_eq_cstr(ty->as.nominal.name, "Self")) {
                return s->self_type;
            }
            /* Compositions carry their generic arguments on the individual bounds. */
            const uint32_t tid = ty->as.nominal.type_def_idx;
            if (tid < ctx->typedef_count && ctx->typedefs[tid].part_count) {
                const uint32_t n = ctx->typedefs[tid].part_count;
                TcType *const *parts = ctx->typedefs[tid].parts;
                TcType *local[8], **bounds = n <= 8u ? local : TC_SCRATCH_N(ctx, TcType *, n);
                bool same = true;
                for (uint32_t i = 0; i < n; ++i) {
                    bounds[i] = tc_subst(ctx, parts[i], s, depth + 1u);
                    same &= bounds[i] == parts[i];
                }
                return same ? ty : tc_compose_types(ctx, bounds, n, ty->exist);
            }
            const uint32_t n = ty->as.nominal.type_arg_count;
            if (n == 0) return ty;
            TcType *few[8], **args = n <= 8u ? few : TC_SCRATCH_N(ctx, TcType *, n);
            bool same = true;
            for (uint32_t i = 0; i < n; i++) {
                TcType *orig = ty->as.nominal.type_args[i];
                args[i] = tc_subst(ctx, orig, s, depth + 1u);
                same &= args[i] == orig;
            }
            if (same) return ty;
            if (n > 8u) {
                TcType **kept = ARENA_ALLOC_N(&ctx->arena, TcType *, n);
                memcpy(kept, args, n * sizeof(*kept));
                args = kept;
            }
            TcType changed = *ty;
            changed.as.nominal.type_args = args;
            return tc_intern(ctx, &changed);
        }
        default:
            return ty;
    }
}

static uint64_t ptr_hash(const void *p) {
    uint64_t x = (uint64_t)(uintptr_t)p;
    x ^= x >> 33;
    x *= 0xff51afd7ed558ccdULL;
    x ^= x >> 33;
    x *= 0xc4ceb9fe1a85ec53ULL;
    x ^= x >> 33;
    return x;
}

static TcExprMapSlot *expr_record(const TcContext *ctx, uint32_t i) {
    return &ctx->expr_blocks[i / TC_EXPR_BLOCK][i % TC_EXPR_BLOCK];
}

static void expr_index_grow(TcContext *ctx) {
    uint32_t cap = ctx->expr_index_cap ? ctx->expr_index_cap * 2u : 1024u;
    TcExprIndex *index = calloc(cap, sizeof(*index));
    if (!index) abort();
    for (uint32_t i = 0; i < ctx->expr_map_count; ++i) {
        uint64_t h = ptr_hash(expr_record(ctx, i)->key);
        uint32_t at = (uint32_t)h & (cap - 1u);
        while (index[at].record) at = (at + 1u) & (cap - 1u);
        index[at] = (TcExprIndex){i + 1u, (uint32_t)(h >> 32)};
    }
    free(ctx->expr_index);
    ctx->expr_index = index;
    ctx->expr_index_cap = cap;
}

/* The place of an expression in the index, or the free place where it belongs. */
static TcExprIndex *expr_place(const TcContext *ctx, const AstExpr *expr, uint64_t h) {
    uint32_t mask = ctx->expr_index_cap - 1u, at = (uint32_t)h & mask;
    for (; ctx->expr_index[at].record; at = (at + 1u) & mask)
        if (ctx->expr_index[at].tag == (uint32_t)(h >> 32) && expr_record(ctx, ctx->expr_index[at].record - 1u)->key == expr)
            break;
    return &ctx->expr_index[at];
}

TcExprMapSlot *tc_ensure_expr_slot(TcContext *ctx, const AstExpr *expr) {
    if ((ctx->expr_map_count + 1u) * 2u >= ctx->expr_index_cap) expr_index_grow(ctx);
    uint64_t h = ptr_hash(expr);
    TcExprIndex *place = expr_place(ctx, expr, h);
    if (place->record) return expr_record(ctx, place->record - 1u);
    uint32_t i = ctx->expr_map_count++;
    if (i % TC_EXPR_BLOCK == 0) {
        TcExprMapSlot **blocks = realloc(ctx->expr_blocks, (i / TC_EXPR_BLOCK + 1u) * sizeof(*blocks));
        if (!blocks) abort();
        ctx->expr_blocks = blocks;
        blocks[i / TC_EXPR_BLOCK] = calloc(TC_EXPR_BLOCK, sizeof(**blocks));
        if (!blocks[i / TC_EXPR_BLOCK]) abort();
    }
    *place = (TcExprIndex){i + 1u, (uint32_t)(h >> 32)};
    TcExprMapSlot *record = expr_record(ctx, i);
    record->key = expr;
    return record;
}

void tc_set_expr_type(TcContext *ctx, const AstExpr *expr, TcType *ty) {
    if (!expr || !ty || ctx->silent) return;
    TcExprMapSlot *slot = tc_ensure_expr_slot(ctx, expr);
    slot->val = ty;
    /* Cache the contextual root on every link, including the call around
     * a member. The receiver might have an unrelated intermediate type. */
    const AstExpr *child = NULL;
    switch (expr->kind) {
        case EXPR_MEMBER: child = expr->as.member.base; break;
        case EXPR_CALL: case EXPR_SUBSCRIPT: child = expr->as.call.callee; break;
        case EXPR_FORCE_UNWRAP: case EXPR_OPTIONAL_CHAIN: child = expr->as.unary.inner; break;
        case EXPR_TUPLE:
            if (expr->as.tuple.elem_count == 1 && expr->as.tuple.elems[0].label.len == 0 &&
                expr->as.tuple.elems[0].value->kind != EXPR_REPEAT)
                child = expr->as.tuple.elems[0].value;
            break;
        default: break;
    }
    if (child) slot->implicit_base = tc_implicit_member_base(ctx, child);
}

void tc_record_init_state(TcContext *ctx, const AstExpr *expr, TcInitState state) {
    if (expr && !ctx->silent) tc_ensure_expr_slot(ctx, expr)->init_state = state;
}

TcExprMapSlot *tc_expr_slot(const TcContext *ctx, const AstExpr *expr) {
    if (!ctx || !expr || !ctx->expr_index_cap) return NULL;
    const TcExprIndex *place = expr_place(ctx, expr, ptr_hash(expr));
    return place->record ? expr_record(ctx, place->record - 1u) : NULL;
}

static TcPatternSlot *pattern_slot(TcPatternSlot *map, uint32_t cap, const AstPattern *pat) {
    uint32_t idx = (uint32_t)ptr_hash(pat) & (cap - 1u);
    while (map[idx].key && map[idx].key != pat) idx = (idx + 1u) & (cap - 1u);
    return &map[idx];
}

void tc_record_pattern_type(TcContext *ctx, const AstPattern *pat, TcType *type) {
    if (!pat || !type || ctx->silent) return;
    if ((ctx->pattern_count + 1u) * 2u >= ctx->pattern_cap) {
        uint32_t cap = ctx->pattern_cap ? ctx->pattern_cap * 2u : 64u;
        TcPatternSlot *map = calloc(cap, sizeof(*map));
        if (!map) abort();
        for (uint32_t i = 0; i < ctx->pattern_cap; ++i) {
            TcPatternSlot prior = ctx->patterns[i];
            if (prior.key) *pattern_slot(map, cap, prior.key) = prior;
        }
        free(ctx->patterns);
        ctx->patterns = map;
        ctx->pattern_cap = cap;
    }
    TcPatternSlot *slot = pattern_slot(ctx->patterns, ctx->pattern_cap, pat);
    if (!slot->key) ++ctx->pattern_count;
    slot->key = pat;
    slot->type = type;
}

TcPatternSlot *tc_pattern_slot(const TcContext *ctx, const AstPattern *pat) {
    if (!ctx || !pat || !ctx->pattern_cap) return NULL;
    TcPatternSlot *slot = pattern_slot(ctx->patterns, ctx->pattern_cap, pat);
    return slot->key ? slot : NULL;
}

TcType *tc_pattern_type(const TcContext *ctx, const AstPattern *pattern) {
    if (!ctx || !pattern || !ctx->pattern_cap) return NULL;
    return pattern_slot(ctx->patterns, ctx->pattern_cap, pattern)->type;
}

TcType *tc_binding_type(const TcContext *ctx, const AstDecl *decl, uint32_t index) {
    if (!ctx || !decl || (decl->kind != DECL_LET && decl->kind != DECL_VAR) ||
        index >= decl->as.var_decl.binding_count) return NULL;
    return tc_pattern_type(ctx, decl->as.var_decl.bindings[index].pattern);
}

TcType *tc_for_in_element_type(const TcContext *ctx, const AstStmt *stmt) {
    if (!ctx || !stmt || stmt->kind != STMT_FOR_IN) return NULL;
    return tc_pattern_type(ctx, stmt->as.for_in.pattern);
}

TcInitState tc_init_state(const TcContext *ctx, const AstExpr *use) {
    const TcExprMapSlot *slot = tc_expr_slot(ctx, use);
    return slot ? slot->init_state : TC_INIT_UNKNOWN;
}

TcType *tc_implicit_member_base(const TcContext *ctx, const AstExpr *expr) {
    const TcExprMapSlot *slot = tc_expr_slot(ctx, expr);
    return slot ? slot->implicit_base : NULL;
}

void tc_record_implicit_base(TcContext *ctx, const AstExpr *expr, TcType *base) {
    if (!ctx->silent && expr && base) tc_ensure_expr_slot(ctx, expr)->implicit_base = base;
}

TcType *tc_call_parameter_type(const TcContext *ctx, const AstExpr *expr, uint32_t parameter) {
    const TcCallResolution *call = tc_resolved_call(ctx, expr);
    if (!call || !call->parameter_types || parameter >= call->parameter_count) return NULL;
    return call->parameter_types[parameter];
}

TcType *tc_call_argument_type(const TcContext *ctx, const AstExpr *expr, uint32_t argument) {
    const TcCallResolution *call = tc_resolved_call(ctx, expr);
    if (!call || !call->argument_to_parameter || argument >= call->argument_count) return NULL;
    uint32_t parameter = call->argument_to_parameter[argument];
    TcType *type = parameter < call->parameter_count && call->parameter_types ? call->parameter_types[parameter] : NULL;
    if (!type || !call->argument_in_pack || !tc_is_pack(type)) return type;
    return call->argument_in_pack[argument] < type->as.tuple.count ? type->as.tuple.elems[call->argument_in_pack[argument]].type
                                                                   : NULL;
}

TcType *tc_expr_type(const TcContext *ctx, const AstExpr *expr) {
    const TcExprMapSlot *slot = tc_expr_slot(ctx, expr);
    return slot ? tc_resolve(ctx, slot->val) : NULL;
}

const TcCallResolution *tc_resolved_call(const TcContext *ctx, const AstExpr *expr) {
    const TcExprMapSlot *slot = tc_expr_slot(ctx, expr);
    return slot ? slot->call : NULL;
}

const AstDecl *tc_resolved_overload(const TcContext *ctx, const AstExpr *expr) {
    const TcCallResolution *call = tc_resolved_call(ctx, expr);
    return call ? call->declaration : NULL;
}

TcType *tc_inferred_closure(const TcContext *ctx, const AstExpr *expr) {
    if (!expr || expr->kind != EXPR_CLOSURE) return NULL;
    const TcExprMapSlot *slot = tc_expr_slot(ctx, expr);
    return slot && slot->val && slot->val->kind == TC_TY_FUNC ? slot->val : NULL;
}

const TcGenericBinding *tc_generic_substitutions(const TcContext *ctx, const AstExpr *expr,
                                                uint32_t *count) {
    const TcCallResolution *call = tc_resolved_call(ctx, expr);
    if (count) *count = call ? call->substitution_count : 0;
    return call ? call->substitutions : NULL;
}

/* Suppressing an implicit requirement does not constrain a pointee. */
static bool unconstrained_pointee(const AstType *bound) {
    if (!bound || bound->kind == TYPE_SUPPRESSED || bound->kind == TYPE_ANY) return true;
    if (bound->kind != TYPE_COMPOSITION) return false;
    for (uint32_t i = 0; i < bound->as.comp.type_count; ++i)
        if (!unconstrained_pointee(bound->as.comp.types[i])) return false;
    return true;
}

/* Materialize the top-level bindings once, after all deferred literals have
 * received defaults. Lookups never instantiate a candidate or rerun inference. */
static void finish_solutions(TcContext *ctx) {
    /* A pointer initializer can finish before the enclosing call chooses
     * its conversion to raw storage. Give all other constraints priority. */
    for (uint32_t i = 0; i < ctx->tvar_count; ++i) {
        const TcTypeVar *v = &ctx->tvars[i];
        if (!v->bound && v->pointer_to_raw && v->lit_kind == TC_LIT_NONE && unconstrained_pointee(v->constraint))
            tc_unify(ctx, v->type, tc_mk_void(ctx), NULL);
    }
    for (uint32_t i = 0; i < ctx->pattern_cap; ++i) {
        TcPatternSlot *slot = &ctx->patterns[i];
        if (slot->key) slot->type = tc_resolve(ctx, slot->type);
    }
    for (uint32_t i = 0; i < ctx->expr_map_count; ++i) {
        TcExprMapSlot *slot = expr_record(ctx, i);
        slot->val = tc_resolve(ctx, slot->val);
        slot->implicit_base = tc_resolve(ctx, slot->implicit_base);
        if (slot->effects && slot->effects->error_type) {
            TcCallEffects *fx = (TcCallEffects *)slot->effects;
            fx->error_type = tc_resolve(ctx, fx->error_type);
        }
        if (!slot->val) continue;
        TcCallResolution *call = slot->call;
        if (call) {
            call->result_type = slot->val;
            TcType **params = (TcType **)call->parameter_types;
            for (uint32_t j = 0; j < call->parameter_count; ++j)
                params[j] = tc_resolve(ctx, params[j]);
            TcGenericBinding *bindings = (TcGenericBinding *)call->substitutions;
            for (uint32_t j = 0; j < call->substitution_count; ++j)
                bindings[j].type = tc_resolve(ctx, bindings[j].type);
        }
        if (slot->key->kind == EXPR_CLOSURE && slot->val->kind == TC_TY_FUNC) {
            TcType *fn = slot->val;
            for (uint32_t j = 0; j < fn->as.func.param_count; ++j)
                fn->as.func.params[j].type = tc_resolve(ctx, fn->as.func.params[j].type);
            fn->as.func.ret = tc_resolve(ctx, fn->as.func.ret);
        }
    }
}

void tc_push_scope(TcContext *ctx) {
    TcScope *s = ARENA_ALLOC(&ctx->arena, TcScope);
    s->parent = ctx->cur_scope;
    ctx->cur_scope = s;
}

void tc_pop_scope(TcContext *ctx) {
    if (ctx->cur_scope && ctx->cur_scope != &ctx->global_scope) {
        ctx->cur_scope = ctx->cur_scope->parent;
    }
}

TcSymbol *tc_scope_add_var(TcContext *ctx, StrView name, TcType *ty, bool is_mutable) {
    Arena *pool = (ctx->silent && ctx->cur_scope != &ctx->global_scope) ? &ctx->scratch : &ctx->arena;
    TcSymbol *sym = ARENA_ALLOC(pool, TcSymbol);
    sym->name = arena_copy_sv(pool, name);
    sym->kind = TC_SYM_VAR;
    sym->type = ty;
    sym->is_mutable = is_mutable;
    sym->next = ctx->cur_scope->syms;
    ctx->cur_scope->syms = sym;
    sym->is_wrapped = ctx->wrapped_binding;
    sym->is_local = ctx->cur_scope != &ctx->global_scope;
    sym->home = ctx->init_flow.owner;
    sym->file = ctx->cur_file;
    return sym;
}

TcSymbol *tc_scope_add_func(TcContext *ctx, TcScope *scope, StrView name,
                            TcFuncParamInfo *params, uint32_t param_count,
                            TcType *ret_type, TcGenParamInfo *gen_params,
                            uint32_t gen_param_count, bool is_throws,
                            bool is_async, bool is_disfavored, bool is_from_sdk,
                            bool is_never_return) {
    TcSymbol *sym = ARENA_ALLOC(&ctx->arena, TcSymbol);
    sym->name = arena_copy_sv(&ctx->arena, name);
    sym->kind = TC_SYM_FUNC;
    sym->params = params;
    sym->param_count = param_count;
    sym->ret_type = ret_type;
    sym->gen_params = gen_params;
    sym->gen_param_count = gen_param_count;
    sym->is_throws = is_throws;
    sym->is_async = is_async;
    sym->is_disfavored = is_disfavored;
    sym->is_from_sdk = is_from_sdk;
    sym->is_never_return = is_never_return;
    sym->file = ctx->cur_file;
    sym->home = ctx->init_flow.owner;

    /* Also store a TcType function type for first-class value references */
    TcFuncParam *fps = param_count > 0
        ? ARENA_ALLOC_N(&ctx->arena, TcFuncParam, param_count) : NULL;
    for (uint32_t i = 0; i < param_count; i++) {
        fps[i].label = params[i].label;
        fps[i].type = params[i].type;
        fps[i].has_default = params[i].has_default;
        fps[i].is_inout = params[i].is_inout;
        fps[i].is_variadic = params[i].is_variadic;
        fps[i].facts = params[i].facts;
    }
    sym->type = tc_mk_func(ctx, fps, param_count, ret_type, is_throws, is_async);

    sym->next = scope->syms;
    scope->syms = sym;
    return sym;
}

/* A declaration outside of types and bodies that this file can name. */
static bool is_seen(const TcContext *ctx, const TcSymbol *sym) {
    return !tc_hidden_symbol(ctx, sym) && !tc_is_not_imported(ctx, sym);
}

/* `out_is_global`: it stands outside of the type, so a member of that name comes first. */
TcSymbol *tc_lookup_var_with_scope(TcContext *ctx, StrView name, bool *out_is_global) {
    bool outside = false, inside_memo = ctx->memo_scope != NULL;
    if (out_is_global) *out_is_global = false;
    for (TcScope *sc = ctx->cur_scope; sc; sc = sc->parent) {
        if (sc == ctx->memo_scope) inside_memo = false;
        outside |= sc == ctx->type_scope || !sc->parent;
        for (TcSymbol *sym = tc_first_symbol_named(ctx, sc, name); sym; sym = tc_next_symbol_named(ctx, sc, sym)) {
            if (sym->kind == TC_SYM_VAR && (sc->parent || is_seen(ctx, sym))) {
                if (out_is_global) *out_is_global = outside;
                if (!inside_memo) tc_note_read(ctx, sym, sc->parent != NULL);
                return sym;
            }
        }
    }
    TcSymbol *library = tc_image_variable(ctx, name);
    if (library && out_is_global) *out_is_global = true;
    return library;
}

uint32_t tc_scope_functions(TcContext *ctx, const TcScope *from, const TcScope *to, StrView name, TcSymbol **out,
                            uint32_t max, bool *variable) {
    *variable = false;
    for (const TcScope *sc = from; sc && sc->parent && sc != to; sc = sc->parent) {
        uint32_t n = 0;
        for (TcSymbol *sym = tc_first_symbol_named(ctx, sc, name); sym; sym = tc_next_symbol_named(ctx, sc, sym)) {
            if (sym->kind == TC_SYM_VAR) *variable = true;
            if (sym->kind == TC_SYM_FUNC && n < max) out[n++] = sym;
        }
        if (n || *variable) return *variable ? 0 : n;
    }
    return 0;
}

TcSymbol *tc_lookup_var_only(TcContext *ctx, StrView name) {
    return tc_lookup_var_with_scope(ctx, name, NULL);
}

static uint32_t lookup_funcs(TcContext *ctx, StrView name, TcSymbol **out, uint32_t max_out, bool shadow_scoped) {
    uint32_t n = 0;
    for (TcScope *sc = ctx->cur_scope; sc; sc = sc->parent) {
        const uint32_t start = n;
        for (TcSymbol *sym = tc_first_symbol_named(ctx, sc, name); sym; sym = tc_next_symbol_named(ctx, sc, sym)) {
            /* With an image the library is what it declares, and nothing described by hand. */
            if (sym->kind == TC_SYM_FUNC && !(ctx->opts.image && !sym->ast_decl && !sym->is_from_rmod) &&
                (sc->parent || is_seen(ctx, sym))) {
                if (n < max_out) out[n++] = sym;
            }
        }
        /* A local function hides all outer ones of its name, whatever they take. */
        if (n && sc->parent) return n;
        /* A scoped `import func M.name` shadows whole-module imports of `name` in unqualified lookup. */
        if (!sc->parent && shadow_scoped && n > start) {
            bool has_scoped = false;
            for (uint32_t i = start; i < n; ++i) has_scoped |= tc_is_scoped_imported(ctx, out[i]);
            if (has_scoped) {
                uint32_t kept = start;
                for (uint32_t i = start; i < n; ++i)
                    if (tc_is_own_symbol(out[i]) || tc_is_scoped_imported(ctx, out[i])) out[kept++] = out[i];
                n = kept;
            }
        }
    }
    if (ctx->opts.image && n < max_out) {
        uint32_t found = tc_image_functions(ctx, name, out + n, max_out - n);
        if (found > max_out - n) {
            /* The ones left out could be meant. */
            TcSymbol *more = ARENA_ALLOC(&ctx->arena, TcSymbol);
            *more = (TcSymbol){.name = name, .kind = TC_SYM_FUNC, .not_known = true, .origin = TC_ORIGIN_IMAGE};
            out[max_out - 1u] = more;
            return max_out;
        }
        n += found;
    }
    return n;
}

uint32_t tc_lookup_funcs(TcContext *ctx, StrView name, TcSymbol **out, uint32_t max_out) {
    return lookup_funcs(ctx, name, out, max_out, true);
}

uint32_t tc_lookup_funcs_qualified(TcContext *ctx, StrView name, TcSymbol **out, uint32_t max_out) {
    return lookup_funcs(ctx, name, out, max_out, false);
}

StrView tc_last_name(StrView path) {
    for (uint32_t i = path.len; i > 0; --i)
        if (path.ptr[i - 1] == '.') return sv_make(path.ptr + i, path.len - i);
    return path;
}

/* The names that types inherit are looked up again for every member, and each candidate is a
 * large record somewhere else in memory. */
#define TC_FOUND_TYPES 4096u

struct TcFoundType {
    uint64_t hash;
    uint32_t epoch, tid;
};

static uint32_t *name_bucket(const TcContext *ctx, StrView path) {
    StrView name = tc_last_name(path);
    uint32_t hash = 2166136261u;
    for (uint32_t i = 0; i < name.len; ++i) hash = (hash ^ (unsigned char)name.ptr[i]) * 16777619u;
    return &ctx->type_buckets[(hash ^ (hash >> 15)) & (ctx->type_bucket_count - 1u)];
}

/* The first type whose last name component can be that of `path`, plus 1; the others follow in
 * `next_named`, newest first. */
uint32_t tc_first_in_bucket(const TcContext *ctx, StrView path) {
    return ctx->type_bucket_count ? *name_bucket(ctx, path) : 0;
}

static void link_type_name(TcContext *ctx, uint32_t idx) {
    uint32_t *bucket = name_bucket(ctx, ctx->typedefs[idx].name);
    ctx->typedefs[idx].next_named = *bucket;
    *bucket = idx + 1u;
}

static void grow_type_buckets(TcContext *ctx) {
    free(ctx->type_buckets);
    ctx->type_bucket_count = ctx->type_bucket_count ? ctx->type_bucket_count * 2u : 2048u;
    ctx->type_buckets = calloc(ctx->type_bucket_count, sizeof(*ctx->type_buckets));
    if (!ctx->type_buckets) abort();
    for (uint32_t i = 0; i < ctx->typedef_count; ++i) link_type_name(ctx, i);
}

/* The first type with this full name that can be named from anywhere. */
uint32_t tc_find_exact_type(const TcContext *ctx, StrView name, bool source) {
    uint32_t best = TC_NO_INDEX;
    for (uint32_t i = tc_first_in_bucket(ctx, name); i; i = ctx->typedefs[i - 1u].next_named) {
        const TcTypeDef *td = &ctx->typedefs[i - 1u];
        if (i - 1u < best && !td->is_local && !td->bare_name && (td->ast_decl != NULL) == source && sv_eq(td->name, name) &&
            !tc_hidden_type(ctx, td))
            best = i - 1u;
    }
    return best;
}

/* A bare name can also stand for a nested or local type when the place it
 * was written is no longer known. */
uint32_t tc_find_typedef_idx(const TcContext *ctx, StrView name) {
    uint64_t hash = name.len;
    for (uint32_t i = 0; i < name.len; ++i) hash = (hash ^ (unsigned char)name.ptr[i]) * 1099511628211u;
    hash = (hash ^ (hash >> 32)) * 0x9E3779B97F4A7C15u;
    struct TcFoundType *memo = ctx->found_types ? &ctx->found_types[hash >> 52] : NULL;
    if (memo && memo->hash == hash && memo->epoch == ctx->type_epoch) return memo->tid;
    uint32_t best = TC_NO_INDEX, inner = TC_NO_INDEX, hidden = TC_NO_INDEX;
    for (uint32_t i = tc_first_in_bucket(ctx, name); i; i = ctx->typedefs[i - 1u].next_named) {
        const TcTypeDef *td = &ctx->typedefs[i - 1u];
        if (!td->is_local && !td->bare_name && sv_eq(td->name, name)) {
            uint32_t *found = tc_hidden_type(ctx, td) ? &hidden : &best;
            /* The answer is another one in the next file. */
            if (td->needs_testable || (td->ast_decl && ((td->ast_decl->mods & (MOD_PRIVATE | MOD_FILEPRIVATE)) || tc_is_spi(ctx, td->ast_decl)))) memo = NULL;
            if (i - 1u < *found) *found = i - 1u;
        } else if ((td->parent || td->is_local || td->bare_name) && i - 1u < inner && sv_eq(tc_last_name(td->name), name)) {
            inner = i - 1u;
        }
    }
    if (best == TC_NO_INDEX) best = hidden != TC_NO_INDEX ? hidden : inner;
    if (memo) *memo = (struct TcFoundType){hash, ctx->type_epoch, best};
    return best;
}

uint32_t tc_find_typedef_idx_in_mod(const TcContext *ctx, StrView mod, StrView name) {
    if (mod.len > 0) {
        uint32_t best = TC_NO_INDEX;
        for (uint32_t i = tc_first_in_bucket(ctx, name); i; i = ctx->typedefs[i - 1u].next_named) {
            const TcTypeDef *td = &ctx->typedefs[i - 1u];
            if (i - 1u < best && sv_eq(td->module, mod) &&
                (sv_eq(td->name, name) || (tc_is_imported(td->file) && td->ast_decl && !td->parent && !td->is_local &&
                                           sv_eq(tc_last_name(td->name), name)))) best = i - 1u;
        }
        if (best != TC_NO_INDEX) return best;
        /* A builtin has no declaration. Its namesake in a library cannot supply its conformances. */
        if (sv_eq_cstr(mod, "Builtin")) return TC_NO_INDEX;
    }
    uint32_t fallback = tc_find_typedef_idx(ctx, name);
    /* A late import of A must never bind A.Node to an existing B.Node. */
    if (mod.len && fallback != TC_NO_INDEX && ctx->typedefs[fallback].is_from_rmod)
        return TC_NO_INDEX;
    return fallback;
}

uint32_t tc_add_typedef(TcContext *ctx, StrView mod, StrView name, TcNomKind kind) {
    uint32_t idx = ctx->typedef_count;
    if (idx >= ctx->type_bucket_count) grow_type_buckets(ctx);
    tc_grow((void **)&ctx->typedefs, &ctx->typedef_cap, sizeof(TcTypeDef), idx + 1u);
    TcTypeDef *td = &ctx->typedefs[ctx->typedef_count++];
    memset(td, 0, sizeof(*td));
    td->module = arena_copy_sv(&ctx->arena, mod);
    td->name = arena_copy_sv(&ctx->arena, name);
    td->kind = kind;
    td->file = ctx->cur_file;
    ctx->type_epoch++;
    td->sdk_type_idx = TC_NO_INDEX;
    td->sdk_v2_type_idx = TC_NO_INDEX;
    td->sdk_v2_objc_idx = TC_NO_INDEX;
    link_type_name(ctx, idx);
    return idx;
}

TcMemberDef *tc_typedef_add_member(TcContext *ctx, TcTypeDef *td, TcMemberDef def) {
    tc_grow((void **)&td->members, &td->member_cap, sizeof(TcMemberDef), td->member_count + 1u);
    def.name = arena_copy_sv(&ctx->arena, def.name);
    def.owner_type_idx = (uint32_t)(td - ctx->typedefs);
    def.file = ctx->cur_file;
    def.needs_testable = tc_member_needs_testable(ctx, td, &def);
    td->members[td->member_count] = def;
    return &td->members[td->member_count++];
}

bool tc_lookup_active_gen(const TcContext *ctx, StrView name, uint32_t *out_id) {
    for (int32_t i = (int32_t)ctx->active_gen_count - 1; i >= 0; i--) {
        if (sv_eq(ctx->active_gens[i].name, name)) {
            *out_id = ctx->active_gens[i].id;
            return true;
        }
    }
    return false;
}

uint32_t tc_push_gen_params(TcContext *ctx, const TcGenParamInfo *gps, uint32_t count) {
    uint32_t saved = ctx->active_gen_count;
    if (count) tc_place_gens(ctx, ctx->active_gens, saved, gps, count);
    for (uint32_t i = 0; i < count && ctx->active_gen_count < 64u; i++) {
        ctx->active_gens[ctx->active_gen_count++] = gps[i];
    }
    return saved;
}

void tc_pop_gen_params(TcContext *ctx, uint32_t saved) {
    ctx->active_gen_count = saved;
}

void tc_add_import(TcContext *ctx, StrView mod) {
    for (uint32_t i = 0; i < ctx->import_count; i++) {
        if (sv_eq(ctx->imports[i], mod)) return;
    }
    tc_grow((void **)&ctx->imports, &ctx->import_cap, sizeof(StrView), ctx->import_count + 1u);
    ctx->type_epoch++;
    ctx->imports[ctx->import_count++] = arena_copy_sv(&ctx->arena, mod);
}

TcContext *tc_create(const TcOptions *opts) {
    TcContext *ctx = (TcContext *)calloc(1, sizeof(TcContext));
    if (!ctx) return NULL;
    ctx->indexes = calloc(1, sizeof(*ctx->indexes));
    if (!ctx->indexes) {
        free(ctx);
        return NULL;
    }
    arena_init(&ctx->arena, 65536u);
    arena_init(&ctx->scratch, 262144u);
    ctx->found_types = calloc(TC_FOUND_TYPES, sizeof(*ctx->found_types));
    if (opts) {
        ctx->opts = *opts;
    } else {
        ctx->opts.check_missing_return = true;
    }
    ctx->cur_scope = &ctx->global_scope;
    ctx->cur_owner_idx = TC_NO_INDEX;
    ctx->closure_env = 1;

    tc_init_builtin_stdlib(ctx);

    if (opts && opts->mods) {
        for (uint32_t i = 0; i < opts->mod_count; i++) {
            tc_add_rmod(ctx, opts->mods[i]);
        }
    }
    return ctx;
}

void tc_destroy(TcContext *ctx) {
    if (!ctx) return;
    for (uint32_t i = 0; i < ctx->typedef_count; i++) {
        free(ctx->typedefs[i].members);
        tc_free_member_names(&ctx->typedefs[i]);
    }
    tc_free_indexes(ctx);
    tc_image_free(ctx);
    tc_image_facts_free(ctx);
    tc_image_members_free(ctx);
    free(ctx->typedefs);
    free(ctx->type_buckets);
    free(ctx->found_types);
    free(ctx->tvars);
    free(ctx->gen_slots);
    free(ctx->trail);
    free(ctx->deferred_lits);
    free(ctx->imports);
    free(ctx->sdk_names);
    free(ctx->modules);
    free(ctx->sdk_type_filter);
    free(ctx->sig_type_names);
    free(ctx->rmods);
    free(ctx->rmod_shells_done);
    free(ctx->rmod_loaded);
    free(ctx->pending_rmod_funcs);
    free(ctx->pending_rmod_consts);
    free(ctx->deferred_hashable);
    free(ctx->left_rules);
    for (uint32_t i = 0; i * TC_EXPR_BLOCK < ctx->expr_map_count; ++i) free(ctx->expr_blocks[i]);
    free(ctx->expr_blocks);
    free(ctx->expr_index);
    free(ctx->diags.items);
    free(ctx->patterns);
    arena_free(&ctx->arena);
    arena_free(&ctx->scratch);
    free(ctx);
}

bool tc_add_rmod(TcContext *ctx, const RMod *mod) {
    if (!ctx || !mod || !mod->hdr) return false;
    StrView mod_name = sv_from_cstr(rmod_str(mod, mod->hdr->mod_name_off));
    for (uint32_t i = 0; i < ctx->rmod_count; i++) {
        if (ctx->rmods[i] == mod) return true;
        if (ctx->rmods[i] && ctx->rmods[i]->hdr && mod_name.len > 0) {
            StrView existing = sv_from_cstr(rmod_str(ctx->rmods[i], ctx->rmods[i]->hdr->mod_name_off));
            if (sv_eq(existing, mod_name)) return true;
        }
    }
    uint32_t new_cap = ctx->rmod_cap;
    uint32_t need = ctx->rmod_count + 1u;
    if (need > new_cap) {
        new_cap = new_cap ? new_cap * 2u : 8u;
        while (new_cap < need) new_cap *= 2u;
        ctx->rmods = (const RMod **)realloc(ctx->rmods, sizeof(const RMod *) * new_cap);
        ctx->rmod_shells_done = (bool *)realloc(ctx->rmod_shells_done, sizeof(bool) * new_cap);
        ctx->rmod_loaded = (bool *)realloc(ctx->rmod_loaded, sizeof(bool) * new_cap);
        ctx->rmod_cap = new_cap;
    }
    uint32_t idx = ctx->rmod_count++;
    ctx->rmods[idx] = mod;
    ctx->rmod_shells_done[idx] = false;
    ctx->rmod_loaded[idx] = false;
    tc_sync_rmods_into_ctx(ctx);
    return true;
}

/* The accessors of a variable that was entered with all names of the module. */
static void check_global_accessors(TcContext *ctx, const AstDecl *d) {
    for (uint32_t b = 0; b < d->as.var_decl.binding_count; ++b) {
        const AstPatternBinding *pb = &d->as.var_decl.bindings[b];
        if (!pb->pattern || pb->pattern->kind != PAT_IDENT) continue;
        TcSymbol *sym = tc_first_symbol_named(ctx, &ctx->global_scope, pb->pattern->as.ident.name);
        while (sym && (sym->kind != TC_SYM_VAR || sym->ast_decl != d))
            sym = tc_next_symbol_named(ctx, &ctx->global_scope, sym);
        for (uint32_t a = 0; sym && a < pb->accessor_count; ++a)
            tc_check_accessor_body(ctx, d, &pb->accessors[a], sv_empty(), sym->type);
    }
}

bool tc_check_files(TcContext *ctx, const SourceFile *const *files, size_t count, TcResult *out_result) {
    if (!ctx) return false;
    if (count > 0 && !files) return false;
    double t0 = now_ms();

    /* Ensure all transitive RMOD1 symbols, methods, extensions, and cross-module type links are resolved */
    tc_sync_rmods_into_ctx(ctx);

    ctx->own_files = files;
    ctx->own_file_count = count;
    tc_read_modules(ctx, files, count);
    tc_note_newer(ctx, files, count);

    /* Pass 1: Hoist imports, types, extensions, members, top-level funcs,
       and (for multi-file modules) typed/literal global bindings across ALL files. */
    uint32_t open_properties = count ? tc_hoist_files(ctx, files, count, 0) : 0;

    /* Pass 2a: Check top-level bindings and statements across all files */
    size_t most = 0;
    for (size_t fi = 0; fi < count; ++fi) if (files[fi]) most += files[fi]->decl_count;
    typedef struct Entered { const AstDecl *decl; uint32_t file; } Entered;
    Entered *entered = ARENA_ALLOC_N(&ctx->arena, Entered, most + 1u);
    size_t entered_count = 0;
    for (size_t fi = 0; fi < count; fi++) {
        const SourceFile *sf = files[fi];
        if (!sf) continue;
        ctx->cur_file = (uint32_t)fi;
        for (uint32_t i = 0; i < sf->decl_count; i++) {
            const AstDecl *d = sf->decls[i];
            if (!d) continue;
            if (d->kind == DECL_LET || d->kind == DECL_VAR) {
                /* Avoid duplicating symbols already hoisted in Pass 1f */
                bool any_hoisted = false;
                for (uint32_t b = 0; b < d->as.var_decl.binding_count; b++) {
                    const AstPatternBinding *pb = &d->as.var_decl.bindings[b];
                    if (!pb->pattern || pb->pattern->kind != PAT_IDENT) continue;
                    for (TcSymbol *sym = tc_first_symbol_named(ctx, &ctx->global_scope, pb->pattern->as.ident.name); sym;
                         sym = tc_next_symbol_named(ctx, &ctx->global_scope, sym)) {
                        if (sym->kind == TC_SYM_VAR && sym->ast_decl == d) {
                            any_hoisted = true;
                            tc_record_pattern_type(ctx, pb->pattern, sym->type);
                            tc_check_reference_ownership(ctx, d->mods, pb->type, sym->type, d->loc);
                            if (pb->init) {
                                /* An inferred global already has a type for other uses. Feeding it
                                 * back as a written context can select a different overload. */
                                TcType *hint = pb->type || pb->storage_of ? sym->type : NULL;
                                TcType *it = tc_check_binding_value(ctx, pb, hint);
                                int32_t c = 0;
                                if (!tc_assignable(ctx, it, sym->type, &c)) {
                                    tc_diag_emit(ctx, TC_DIAG_ERROR, pb->init->loc,
                                                 "cannot convert value of type '%s' to specified type '%s'",
                                                 tc_ty_str(ctx, it), tc_ty_str(ctx, sym->type));
                                }
                            }
                            break;
                        }
                    }
                }
                if (any_hoisted) {
                    entered[entered_count].decl = d;
                    entered[entered_count++].file = (uint32_t)fi;
                    continue;
                }
                tc_check_var_decl(ctx, d, true);
            } else if (d->kind == DECL_STMT) {
                tc_check_stmt(ctx, d->as.stmt_decl.stmt);
            }
        }
    }

    /* The rest can depend on top-level bindings, whose types are known now. */
    if (open_properties) (void)tc_infer_properties(ctx);
    for (size_t i = 0; i < entered_count; ++i) {
        ctx->cur_file = entered[i].file;
        check_global_accessors(ctx, entered[i].decl);
    }
    for (size_t fi = 0; fi < count; ++fi) {
        ctx->cur_file = (uint32_t)fi;
        for (uint32_t i = 0; files[fi] && i < files[fi]->decl_count; ++i) {
            const AstDecl *d = files[fi]->decls[i];
            if (!d || d->kind != DECL_POUND_EXPR || d->as.pound_decl.expr->kind != EXPR_POUND_EXPR) continue;
            if (d->as.pound_decl.expr->as.pound.choice_count) tc_check_macro_decl(ctx, d->as.pound_decl.expr);
        }
    }

    /* Non-chosen macro alternatives are discarded by mx_choose along with their diagnostics. */
    size_t skip_cap = 0, skip_count = 0;
    for (size_t fi = 0; fi < count; ++fi) {
        for (uint32_t i = 0; files[fi] && i < files[fi]->decl_count; ++i) {
            const AstDecl *d = files[fi]->decls[i];
            if (!d || d->kind != DECL_POUND_EXPR || d->as.pound_decl.expr->kind != EXPR_POUND_EXPR) continue;
            const AstExpr *use = d->as.pound_decl.expr;
            if (!use->as.pound.macro || use->as.pound.choice_count <= 1u) continue;
            for (uint32_t c = 0; c < use->as.pound.choice_count; ++c) {
                if (use->as.pound.choices[c].macro != use->as.pound.macro)
                    skip_cap += use->as.pound.choices[c].decl_count;
            }
        }
    }
    uint32_t skip_ht_cap = 16u;
    while (skip_ht_cap < skip_cap * 2u) skip_ht_cap *= 2u;
    const AstDecl **skip_ht = skip_cap ? ARENA_ALLOC_N(&ctx->arena, const AstDecl *, skip_ht_cap) : NULL;
    for (size_t fi = 0; skip_ht && fi < count; ++fi) {
        for (uint32_t i = 0; files[fi] && i < files[fi]->decl_count; ++i) {
            const AstDecl *d = files[fi]->decls[i];
            if (!d || d->kind != DECL_POUND_EXPR || d->as.pound_decl.expr->kind != EXPR_POUND_EXPR) continue;
            const AstExpr *use = d->as.pound_decl.expr;
            if (!use->as.pound.macro || use->as.pound.choice_count <= 1u) continue;
            for (uint32_t c = 0; c < use->as.pound.choice_count; ++c) {
                const AstMacroChoice *ch = &use->as.pound.choices[c];
                if (ch->macro == use->as.pound.macro) continue;
                for (uint32_t k = 0; k < ch->decl_count; ++k) {
                    const AstDecl *cd = ch->decls[k];
                    if (!cd) continue;
                    uint32_t slot = (uint32_t)(((uintptr_t)cd >> 4) * 2654435761u) & (skip_ht_cap - 1u);
                    while (skip_ht[slot] && skip_ht[slot] != cd) slot = (slot + 1u) & (skip_ht_cap - 1u);
                    if (!skip_ht[slot]) { skip_ht[slot] = cd; skip_count++; }
                }
            }
        }
    }
    const uint32_t skip_mask = skip_ht_cap - 1u;
    (void)skip_count;

    /* Pass 2b: Check top-level function bodies across all files (matched to hoisted TcSymbol) */
    if (!ctx->opts.lazy_bodies) {
        for (size_t fi = 0; fi < count; fi++) {
            const SourceFile *sf = files[fi];
            if (!sf) continue;
            ctx->cur_file = (uint32_t)fi;
            for (uint32_t i = 0; i < sf->decl_count; i++) {
                const AstDecl *d = sf->decls[i];
                if (!d || d->kind != DECL_FUNC) continue;
                if (skip_ht) {
                    uint32_t slot = (uint32_t)(((uintptr_t)d >> 4) * 2654435761u) & skip_mask;
                    bool skip = false;
                    for (; skip_ht[slot]; slot = (slot + 1u) & skip_mask)
                        if (skip_ht[slot] == d) { skip = true; break; }
                    if (skip) continue;
                }
                TcSymbol *fs[TC_MAX_OVERLOAD_CANDS];
                uint32_t nf = tc_lookup_funcs(ctx, d->as.func_decl.name.name, fs, TC_MAX_OVERLOAD_CANDS);
                TcSymbol *match = NULL;
                for (uint32_t k = 0; k < nf; k++) {
                    if (fs[k]->ast_decl == d) { match = fs[k]; break; }
                }
                if (match) {
                    tc_check_func_body(ctx, d, match->ret_type, match->params, match->param_count,
                                       match->gen_params, match->gen_param_count, NULL, TC_NO_INDEX, false, false);
                }
            }
        }
    }

    /* Pass 1g: Infer/check stored property initializers before bodies (realloc-safe via index).
     * When lazy_bodies is set, commit every initializer that dcl_infer_all/tq_infer_binding can
     * query before fork() — unannotated, partial-type, lazy, and source extensions on SDK types —
     * through the exact same tc_check_member_init helper used by Pass 2c. */
    for (uint32_t i = 0; i < ctx->typedef_count; i++) {
        if ((!ctx->opts.lazy_bodies && (ctx->typedefs[i].is_builtin || ctx->typedefs[i].is_from_sdk)) || tc_in_local_type(ctx, i)) continue;
        if (ctx->opts.lazy_bodies && !ctx->typedefs[i].has_source_members && (ctx->typedefs[i].is_builtin || ctx->typedefs[i].is_from_sdk)) continue;
        TcType *self_ty = tc_build_owner_self_type(ctx, &ctx->typedefs[i], i);
        uint32_t sg = tc_push_gen_params(ctx, ctx->typedefs[i].gen_params, ctx->typedefs[i].gen_param_count);
        uint32_t mcount = ctx->typedefs[i].member_count;
        for (uint32_t m = 0; m < mcount; m++) {
            TcMemberDef md = ctx->typedefs[i].members[m];
            if (md.is_from_sdk || md.is_from_rmod || tc_is_imported(md.file) || !md.ast_decl || md.wrapping) continue;
            if (md.kind != TC_MEM_VAR && md.kind != TC_MEM_LET) continue;
            const AstDecl *ad = md.ast_decl;
            if (ad->kind != DECL_VAR && ad->kind != DECL_LET) continue;
            const bool lazy_prop = ctx->opts.lazy_bodies && md.kind == TC_MEM_VAR && md.is_computed &&
                                   ad->as.var_decl.binding_count > 0 && ad->as.var_decl.bindings[0].typed_by_getter;
            if (!ctx->opts.lazy_bodies) {
                if (md.is_computed || !md.has_init_expr) continue;
                if (md.type && tc_resolve(ctx, md.type)->kind != TC_TY_VAR) continue;
            } else {
                if (!md.has_init_expr && !lazy_prop) continue;
                bool needs_commit = !md.type || tc_type_has_variable(ctx, md.type, 0);
                for (uint32_t b = 0; !needs_commit && b < ad->as.var_decl.binding_count; b++) {
                    const AstPatternBinding *pb = &ad->as.var_decl.bindings[b];
                    if (pb->init && !pb->type) needs_commit = true;
                    if (lazy_prop && !pb->type && ast_lazy_value(pb)) needs_commit = true;
                }
                if (!needs_commit) continue;
            }
            tc_check_member_init(ctx, i, m, self_ty, lazy_prop);
        }
        tc_pop_gen_params(ctx, sg);
    }

    /* Pass 2c: Check nominal type and extension member bodies */
    if (ctx->opts.lazy_bodies) {
        ctx->skip_ht = skip_ht;
        ctx->skip_mask = skip_mask;
        ctx->file_bodies_checked = count ? ARENA_ALLOC_N(&ctx->arena, bool, count) : NULL;
        ctx->flow_iso_map = tc_isolation_map(ctx, files, count);
        ctx->flow_iso_tds = ctx->typedef_count;
    } else {
        for (uint32_t i = 0; i < ctx->typedef_count; i++) {
            if (tc_in_local_type(ctx, i)) continue;
            if (skip_ht && ctx->typedefs[i].ast_decl) {
                const AstDecl *td = ctx->typedefs[i].ast_decl;
                uint32_t slot = (uint32_t)(((uintptr_t)td >> 4) * 2654435761u) & skip_mask;
                bool skip = false;
                for (; skip_ht[slot]; slot = (slot + 1u) & skip_mask)
                    if (skip_ht[slot] == td) { skip = true; break; }
                if (skip) continue;
            }
            tc_check_member_bodies(ctx, i);
        }
    }

    /* Pass 2d: Check recursive value types & synthesized conformances */
    tc_check_recursive_value_types(ctx);
    tc_check_synthesized_conformances(ctx);
    tc_check_declaration_rules(ctx);

    /* Pass 3: Default unresolved literal type variables (or diagnose unbound nil / []) */
    tc_finish_literals(ctx, 0);
    tc_check_left_rules(ctx, true);
    finish_solutions(ctx);
    if (!ctx->opts.lazy_bodies) tc_check_flow(ctx, files, count);

    double elapsed = now_ms() - t0;
    if (out_result) {
        out_result->ok = (ctx->error_count == 0);
        out_result->error_count = ctx->error_count;
        out_result->warning_count = ctx->warning_count;
        out_result->tvar_count = ctx->tvar_count;
        out_result->constraint_count = ctx->constraint_count;
        out_result->resolved_expr_count = ctx->expr_map_count;
        out_result->overload_resolutions = ctx->overload_resolutions;
        out_result->dot_resolutions = ctx->dot_resolutions;
        out_result->elapsed_ms = elapsed;
    }
    if (!ctx->module_count && !ctx->opts.lazy_bodies) {
        ctx->own_files = NULL;
        ctx->own_file_count = 0;
    }
    return ctx->error_count == 0;
}

void tc_check_file_bodies(TcContext *ctx, uint32_t file_idx) {
    if (!ctx || !ctx->opts.lazy_bodies || !ctx->own_files || file_idx >= ctx->own_file_count) return;
    if (!ctx->file_bodies_checked || ctx->file_bodies_checked[file_idx]) return;
    ctx->file_bodies_checked[file_idx] = true;
    const SourceFile *sf = ctx->own_files[file_idx];
    if (!sf) return;
    uint32_t lit_from = ctx->deferred_count;
    ctx->cur_file = file_idx;
    for (uint32_t i = 0; i < sf->decl_count; i++) {
        const AstDecl *d = sf->decls[i];
        if (!d || d->kind != DECL_FUNC) continue;
        if (ctx->skip_ht) {
            uint32_t slot = (uint32_t)(((uintptr_t)d >> 4) * 2654435761u) & ctx->skip_mask;
            bool skip = false;
            for (; ctx->skip_ht[slot]; slot = (slot + 1u) & ctx->skip_mask)
                if (ctx->skip_ht[slot] == d) { skip = true; break; }
            if (skip) continue;
        }
        TcSymbol *fs[TC_MAX_OVERLOAD_CANDS];
        uint32_t nf = tc_lookup_funcs(ctx, d->as.func_decl.name.name, fs, TC_MAX_OVERLOAD_CANDS);
        TcSymbol *match = NULL;
        for (uint32_t k = 0; k < nf; k++) {
            if (fs[k]->ast_decl == d) { match = fs[k]; break; }
        }
        if (match) {
            tc_check_func_body(ctx, d, match->ret_type, match->params, match->param_count,
                               match->gen_params, match->gen_param_count, NULL, TC_NO_INDEX, false, false);
        }
    }
    uint32_t td_count = ctx->typedef_count;
    for (uint32_t i = 0; i < td_count; i++) {
        if (tc_in_local_type(ctx, i)) continue;
        if (ctx->skip_ht && ctx->typedefs[i].ast_decl) {
            const AstDecl *td = ctx->typedefs[i].ast_decl;
            uint32_t slot = (uint32_t)(((uintptr_t)td >> 4) * 2654435761u) & ctx->skip_mask;
            bool skip = false;
            for (; ctx->skip_ht[slot]; slot = (slot + 1u) & ctx->skip_mask)
                if (ctx->skip_ht[slot] == td) { skip = true; break; }
            if (skip) continue;
        }
        tc_check_member_bodies_for_file(ctx, i, file_idx);
    }
    tc_finish_literals(ctx, lit_from);
    tc_check_left_rules(ctx, true);
    finish_solutions(ctx);
    tc_check_flow_file(ctx, file_idx);
}

bool tc_check_file(TcContext *ctx, const SourceFile *sf, TcResult *out_result) {
    if (!ctx || !sf) return false;
    return tc_check_files(ctx, &sf, 1, out_result);
}

TcType *tc_lookup_global_type(const TcContext *ctx, const char *name) {
    if (!ctx || !name) return NULL;
    StrView sv = sv_from_cstr(name);
    for (TcSymbol *sym = ctx->global_scope.syms; sym; sym = sym->next) {
        if (sv_eq(sym->name, sv)) return tc_resolve(ctx, sym->type);
    }
    return NULL;
}

uint32_t tc_gap_count(const TcContext *ctx) {
    return ctx ? ctx->gap_count : 0;
}

uint32_t tc_diag_count(const TcContext *ctx) {
    return ctx ? ctx->diags.count : 0;
}

const TcDiag *tc_diag_at(const TcContext *ctx, uint32_t idx) {
    if (!ctx || idx >= ctx->diags.count) return NULL;
    return &ctx->diags.items[idx];
}

void tc_print_diags(const TcContext *ctx, FILE *out) {
    if (!ctx || !out) return;
    for (uint32_t i = 0; i < ctx->diags.count; i++) {
        const TcDiag *d = &ctx->diags.items[i];
        fprintf(out, "%u:%u: %s: %s\n",
                d->line, d->col,
                d->severity == TC_DIAG_ERROR ? "error" : "warning",
                d->msg);
    }
}
