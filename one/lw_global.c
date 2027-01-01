/*
 * lw_global.c: globals and static properties outside of top-level code.
 *
 *   addressor (vau)    gives the address; whoever uses the variable calls it. It runs the next one, once
 *   once function (WZ) makes the value; one for all names of a pattern
 *   token (Wz)         tells the runtime whether it has run
 *
 * A value that is known now is written into the object, and then only the addressor remains.
 */
#include "lw_foreign.h"
#include "lw_whole.h"
#include "sym_priv.h"

#include "number_literal.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

static bool refuse_global(OneCx *cx, SrcLoc loc, OneWhy why, const char *text) {
    return one_refuse(cx, ONE_LOWER, why, ONE_CAP_GLOBALS, loc, "%s", text);
}

/* ---- The storage ---- */

IrGlobal *wf_storage(IrModule *m, const Dcl *var) {
    OneCx *cx = m->cx;
    const Ty *ty = dcl_type(cx, var);
    DclStorage st;
    SymLink link;
    const char *symbol = sym_global(cx, var);
    if (!symbol || !ty_known(ty) || !dcl_storage(cx, var, &st) || !sym_link_data(cx, var, NULL, &link)) {
        refuse_global(cx, var->loc, ONE_WHY_UNKNOWN, "the symbol, type or linkage of a global is not known");
        return NULL;
    }
    ty = tl_lower(cx, ty, tl_exact());
    if (st.is_ref && !ty_is(ty, TY_REF)) ty = ty_ref(cx, st.ref, ty);
    if (!tl_class(cx, ty, NULL).known) {
        refuse_global(cx, var->loc, ONE_WHY_UNKNOWN, "it is not known how a global is held");
        return NULL;
    }
    /* Only the addressor and accessors of resilient storage form part of the public ABI. */
    if (cx->options->evolution && link.linkage == IR_PUBLIC && !sym_has_attr(var, "@_silgen_name"))
        link.linkage = IR_PRIVATE;
    IrGlobal *g = ir_global(m, symbol, link.linkage, ty, var);
    if (!g) return NULL;
    g->linkage = link.linkage;
    g->is_declaration = false;
    g->is_let = (var->flags & DCL_F_LET) != 0;
    g->is_used = sym_has_attr(var, "@used");
    if (!sym_has_attr(var, "@section")) return g;
    g->section = sym_attr_text(var, "@section");
    if (!g->section.len) {
        refuse_global(cx, var->loc, ONE_WHY_SOURCE, "the name of a section is missing");
        return NULL;
    }
    return g;
}

/* ---- Values known now ---- */

/* A value in the making. Addresses of functions are left to the linker: their places are noted. */
typedef struct Laid {
    IrModule *m;                 /* NULL: only asks whether the value is known, and lowers no function */
    const uint8_t *start;
    bool has_functions;
    ONE_VEC(IrGlobalRef) refs;
} Laid;
typedef struct Bytes { uint8_t *at; uint32_t count; Laid *laid; } Bytes;

static bool names_function(const TtExpr *e) {
    if (e->kind == TT_E_CONVERT) return e->as.convert.how == TT_C_FUNC && names_function(e->as.convert.expr);
    return e->kind == TT_E_CLOSURE ? !e->as.closure->capture_count : e->kind == TT_E_FUNC && !e->as.ref.base;
}

/* A Swift function has a second word, for its captures: it stays zero. */
static bool function_value(const TtExpr *e, Bytes to) {
    if (!names_function(e) || (to.count != 8 && to.count != 16)) return false;
    to.laid->has_functions = true;
    if (!to.laid->m) return true;
    IrFunc *func = lw_constant_function(to.laid->m, e);
    if (func) *ONE_PUSH(to.laid->m->cx->arena, &to.laid->refs) = (IrGlobalRef){(uint32_t)(to.at - to.laid->start), func};
    return func != NULL;
}

static bool put_number(Bytes to, uint64_t value) {
    if (to.count != 1 && to.count != 2 && to.count != 4 && to.count != 8) return false;
    for (uint32_t i = 0; i < to.count; i++) to.at[i] = (uint8_t)(value >> (8u * i));
    return true;
}

/* 0: no fixed-width integer of the library. Negative: signed. */
static int integer_bits(OneCx *cx, const Dcl *d) {
    static const struct { DclKnown which; int bits; } all[] = {
        {DCL_K_INT, -64}, {DCL_K_UINT, 64}, {DCL_K_INT8, -8}, {DCL_K_UINT8, 8}, {DCL_K_INT16, -16}, {DCL_K_UINT16, 16},
        {DCL_K_INT32, -32}, {DCL_K_UINT32, 32}, {DCL_K_INT64, -64}, {DCL_K_UINT64, 64}};
    for (uint32_t i = 0; i < sizeof all / sizeof *all; i++) if (dcl_is_known(cx, d, all[i].which)) return all[i].bits;
    return 0;
}

static bool integer_value(const TtExpr *e, int bits, Bytes to) {
    NumberWide wide;
    const uint32_t width = (uint32_t)abs(bits);
    if (!number_whole(e->as.lit.text, &wide) || wide > UINT64_MAX || to.count * 8u != width) return false;
    const uint64_t value = (uint64_t)wide, all = width == 64 ? UINT64_MAX : (UINT64_C(1) << width) - 1;
    const uint64_t most = bits > 0 ? e->as.lit.negative ? 0 : all : e->as.lit.negative ? all / 2 + 1 : all / 2;
    return value <= most && put_number(to, e->as.lit.negative ? 0 - value : value);
}

/* A fraction goes through a Double, as it does on every arm64 system, so that a Float is rounded a second time. A whole
 * number becomes a Float at once, and there is no negative zero among whole numbers. */
static bool float_value(OneCx *cx, const TtExpr *e, const Dcl *type, Bytes to) {
    const StrView text = e->as.lit.text;
    double value;
    float narrow;
    if (!number_double(cx->arena, text, &value) || !number_float(cx->arena, text, &narrow)) return false;
    if (e->kind == TT_E_FLOAT) narrow = (float)value;
    if (e->as.lit.negative && (e->kind == TT_E_FLOAT || value != 0)) {
        value = -value;
        narrow = -narrow;
    }
    if (dcl_is_known(cx, type, DCL_K_DOUBLE) && to.count == sizeof value && isfinite(value)) {
        memcpy(to.at, &value, sizeof value);
        return true;
    }
    if (!dcl_is_known(cx, type, DCL_K_FLOAT) || to.count != sizeof narrow || !isfinite(narrow)) return false;
    memcpy(to.at, &narrow, sizeof narrow);
    return true;
}

static bool constant(OneCx *cx, const TtExpr *e, Bytes to);

/* Size of a value of a type; false: only the runtime knows it. */
static bool value_size(OneCx *cx, const Ty *type, uint32_t *out) {
    const Dcl *d = ty_decl(type);
    const int bits = d ? integer_bits(cx, d) : 0;
    *out = bits ? (uint32_t)abs(bits) / 8 : !d ? 0 : dcl_is_known(cx, d, DCL_K_BOOL) ? 1
         : dcl_is_known(cx, d, DCL_K_FLOAT) ? 4 : dcl_is_known(cx, d, DCL_K_DOUBLE) ? 8 : 0;
    if (*out) return true;
    const TlInfo *info = tl_info(cx, tl_lower(cx, type, tl_exact()), NULL);
    if (!info || !info->is.known || !info->fixed) return false;
    *out = info->size;
    return true;
}

static bool all_constant(OneCx *cx, const Ty *lowered, TtExpr *const *parts, uint32_t count, Bytes to) {
    for (uint32_t i = 0; i < count; i++) {
        uint32_t at, size;
        if (!tl_field_offset(cx, lowered, NULL, i, NULL, &at) || !value_size(cx, parts[i]->ty, &size)) return false;
        if (at > to.count || size > to.count - at || !constant(cx, parts[i], (Bytes){to.at + at, size, to.laid})) return false;
    }
    return true;
}

/* The payload first, then the bits that tell the case. `which` NULL: the case with a payload, or the one without. */
static bool case_value(OneCx *cx, const Ty *type, const Dcl *which, TtExpr *const *payload, uint32_t count, Bytes to) {
    const TlEnum *shape = tl_enum(cx, tl_lower(cx, type, tl_exact()), NULL);
    const TlCase *c = NULL;
    if (!shape || shape->payload_size > to.count) return false;
    for (uint32_t i = 0; i < shape->case_count && !c; i++) {
        if (which ? shape->cases[i].decl == which : (shape->cases[i].payload != NULL) == (count != 0)) c = &shape->cases[i];
    }
    if (!c || (c->payload != NULL) != (count != 0)) return false;
    if (count == 1) {
        uint32_t size;                                          /* another type: the box of an indirect case */
        if (tl_lower(cx, payload[0]->ty, tl_exact()) != c->payload || !value_size(cx, payload[0]->ty, &size)) return false;
        if (size > shape->payload_size || !constant(cx, payload[0], (Bytes){to.at, size, to.laid})) return false;
    } else if (count) {
        if (!ty_is(c->payload, TY_TUPLE) || c->payload->as.tuple.count != count) return false;
        if (!all_constant(cx, c->payload, payload, count, (Bytes){to.at, shape->payload_size, to.laid})) return false;
    }
    for (uint32_t b = 0; b < c->bit_count; b++) {
        const TlBits *bits = &c->bits[b];
        for (uint32_t k = 0; k < bits->size && bits->offset + k < to.count; k++) {
            uint8_t *byte = &to.at[bits->offset + k];
            const uint8_t mask = (uint8_t)(bits->mask >> (8u * k));
            *byte = (uint8_t)((*byte & ~mask) | (uint8_t)(bits->value >> (8u * k)));
        }
    }
    return true;
}

static bool written_case(OneCx *cx, const TtExpr *e, Bytes to) {
    const uint32_t count = e->as.call.arg_count;
    TtExpr **payload = ONE_NEW_N(cx->arena, TtExpr *, count + 1);
    for (uint32_t i = 0; i < count; i++) {
        if (e->as.call.args[i].kind != TT_ARG_VALUE) return false;
        payload[i] = e->as.call.args[i].expr;
    }
    return case_value(cx, e->ty, e->as.call.callee.decl, payload, count, to);
}

/* False: not known now, which is no failure. `to` has the size of the value and is zero at first. */
static bool constant(OneCx *cx, const TtExpr *e, Bytes to) {
    const Dcl *type = ty_decl(e->ty);
    if (ty_is(e->ty, TY_FUNC)) return function_value(e, to);
    switch (e->kind) {
    case TT_E_INT: {
        const int bits = type ? integer_bits(cx, type) : 0;
        return bits ? integer_value(e, bits, to) : type && float_value(cx, e, type, to);
    }
    case TT_E_FLOAT: return type && float_value(cx, e, type, to);
    case TT_E_BOOL: return type && dcl_is_known(cx, type, DCL_K_BOOL) && put_number(to, sv_eq_cstr(e->as.lit.text, "true"));
    case TT_E_NIL: return ty_wrapped(cx, e->ty) && case_value(cx, e->ty, NULL, NULL, 0, to);
    case TT_E_CONVERT:
        return e->as.convert.how == TT_C_WRAP && ty_wrapped(cx, e->ty) && case_value(cx, e->ty, NULL, &e->as.convert.expr, 1, to);
    case TT_E_CASE: return written_case(cx, e, to);
    case TT_E_TUPLE:
        return !e->as.list.count || all_constant(cx, tl_lower(cx, e->ty, tl_exact()), e->as.list.items, e->as.list.count, to);
    default: return false;
    }
}

/* Whether nothing in the value has to run; asked first, as the layout of its type can be unknown for all others. */
static bool looks_constant(const TtExpr *e) {
    switch (e->kind) {
    case TT_E_INT: case TT_E_FLOAT: case TT_E_BOOL: case TT_E_NIL: return true;
    case TT_E_CONVERT: return e->as.convert.how == TT_C_WRAP && looks_constant(e->as.convert.expr);
    case TT_E_CASE:
        for (uint32_t i = 0; i < e->as.call.arg_count; i++) {
            if (e->as.call.args[i].kind != TT_ARG_VALUE || !looks_constant(e->as.call.args[i].expr)) return false;
        }
        return true;
    case TT_E_TUPLE:
        for (uint32_t i = 0; i < e->as.list.count; i++) if (!looks_constant(e->as.list.items[i])) return false;
        return true;
    default: return false;
    }
}

/* What the language lets a value be that has a section of its own; measured. */
static bool may_have_section(const TtExpr *e) {
    if (e->kind == TT_E_TUPLE) {
        for (uint32_t i = 0; i < e->as.list.count; i++) if (!may_have_section(e->as.list.items[i])) return false;
        return true;
    }
    if (ty_is(e->ty, TY_FUNC)) return names_function(e);
    return e->kind == TT_E_INT || e->kind == TT_E_FLOAT || e->kind == TT_E_BOOL;
}

static bool write_now(IrModule *m, IrGlobal *g, const TtExpr *value) {
    uint32_t size;
    if (!(g->section.len ? may_have_section(value) : looks_constant(value)) || ty_is(g->ty, TY_REF) || !value_size(m->cx, value->ty, &size)) return false;
    Laid laid = {0};
    Bytes to = {ONE_NEW_N(m->cx->arena, uint8_t, size + 1), size, &laid};
    laid.start = to.at;
    if (!constant(m->cx, value, to)) return false;
    if (laid.has_functions) {                                /* a function is lowered once, so not for a value that fails later */
        laid.m = m;
        if (!constant(m->cx, value, to)) return false;
    }
    g->is_static = true;
    g->bytes = to.at;
    g->byte_count = to.count;
    g->refs = laid.refs.items;
    g->ref_count = laid.refs.count;
    return true;
}

/* ---- The value at run time ---- */

typedef struct Target { const Dcl *var; IrValue *addr; } Target;

static IrValue *target_of(const Target *all, uint32_t count, const Dcl *var) {
    for (uint32_t i = 0; i < count; i++) if (all[i].var == var) return all[i].addr;
    return NULL;
}

/* Each name of the pattern takes its part of the value. */
static bool store_parts(LwFn *f, const TtPat *pat, LwVal value, const Target *all, uint32_t count) {
    if (pat->kind == TT_P_ANY) return true;
    if (pat->kind == TT_P_VAR) {
        IrValue *addr = target_of(all, count, pat->decl);
        if (!addr) return refuse_global(f->cx, pat->loc, ONE_WHY_BUG, "a pattern names a variable that the declaration does not have");
        wf_store_first(f, value, addr);
        return true;
    }
    const Ty *whole = lw_type(f, pat->ty);
    if (pat->kind != TT_P_TUPLE || !ty_is(whole, TY_TUPLE) || whole->as.tuple.count != pat->sub_count) {
        return refuse_global(f->cx, pat->loc, ONE_WHY_UNSUPPORTED, "a global is declared with a pattern that need not match");
    }
    IrSlotTy *slots = ONE_NEW_N(f->cx->arena, IrSlotTy, pat->sub_count + 1);
    LwVal *parts = ONE_NEW_N(f->cx->arena, LwVal, pat->sub_count + 1);
    uint32_t at = 0;
    for (uint32_t i = 0; i < pat->sub_count; i++) slots[i].ty = whole->as.tuple.elems[i].type;
    if (!lw_spread(f, value, whole, slots, pat->sub_count, &at, parts)) return false;
    for (uint32_t i = 0; i < pat->sub_count; i++) if (!store_parts(f, pat->subs[i], parts[i], all, count)) return false;
    return true;
}

bool wf_set_globals(LwFn *f, const TtPat *pat, const Dcl *const *vars, IrValue *const *addrs, uint32_t count, const TtExpr *value) {
    const LwScope scope = lw_scope(f);
    LwVal v;
    Target *all = ONE_NEW_N(f->cx->arena, Target, count + 1);
    for (uint32_t i = 0; i < count; i++) all[i] = (Target){vars[i], addrs[i]};
    if (pat->kind == TT_P_VAR && count == 1 && !ty_is(addrs[0]->ty, TY_REF)) {
        if (!lw_expr(f, value, lw_into(addrs[0]), &v)) return false;
    } else if (!lw_expr(f, value, lw_want(LW_OWNED), &v) || !store_parts(f, pat, v, all, count)) {
        return false;
    }
    lw_end_scope(f, scope);
    return true;
}

/* `value` NULL: the value is in the storage already. */
static bool once_function(IrModule *m, const TtGlobal *g, IrGlobal *const *storage, const TtExpr *value) {
    OneCx *cx = m->cx;
    const Dcl *first = g->vars[0];
    LwFn *f = wf_open(m, (TlFuncRef){.decl = first, .entry = TL_ENTRY_GLOBAL_INIT}, NULL, g->init->loc, g->init->end);
    if (!f) return false;
    TtBody *body = ONE_NEW(cx->arena, TtBody);
    const Dcl **param = ONE_NEW(cx->arena, const Dcl *);
    param[0] = wf_param(cx, first, "context", ty_builtin(cx, "RawPointer"));
    *body = *g->init;
    body->params = param;
    body->param_count = 1;
    if (!f->b.block || !lw_bind_params(f, body)) return lw_end(f);
    if (!value) {
        lw_return(f, lw_plain(NULL));
        return lw_end(f);
    }
    IrValue **addrs = ONE_NEW_N(cx->arena, IrValue *, g->var_count);
    for (uint32_t i = 0; i < g->var_count; i++) {
        irb_inst(&f->b, IR_ALLOC_GLOBAL_OP, NULL, 0, &(IrAttrs){.global = storage[i]}, NULL, 0);
        addrs[i] = irb_global_addr(&f->b, storage[i], false);
    }
    if (wf_set_globals(f, g->pat, g->vars, addrs, g->var_count, value)) lw_return(f, lw_plain(NULL));
    for (uint32_t i = 0; i < g->var_count; i++) storage[i]->init_once = f->func;
    return lw_end(f);
}

/* ---- The addressor ---- */

static bool addressor(IrModule *m, const Dcl *var, IrGlobal *storage, IrGlobal *token, IrFunc *once) {
    LwFn *f = wf_open(m, (TlFuncRef){.decl = var, .entry = TL_ENTRY_ADDRESSOR}, NULL, var->loc, var->loc);
    if (!f) return false;
    storage->addressor = f->func;
    if (!f->b.block) return lw_end(f);
    if (once) {
        IrValue *flag = irb_global_addr(&f->b, token, false);
        IrValue *const args[2] = {irb_inst(&f->b, IR_ADDRESS_TO_POINTER_OP, &flag, 1, NULL, NULL, 0)->results[0],
                                  irb_func_ref(&f->b, once)};
        irb_builtin(&f->b, "once", NULL, ty_void(m->cx), args, 2);
    }
    IrValue *addr = irb_global_addr(&f->b, storage, false);
    lw_return(f, lw_plain(irb_inst(&f->b, IR_ADDRESS_TO_POINTER_OP, &addr, 1, NULL, NULL, 0)->results[0]));
    return lw_end(f);
}

static bool is_instance_member(const Dcl *var) {
    return var->parent && dcl_is_type(var->parent) && !(var->flags & DCL_F_STATIC);
}

bool lw_global(IrModule *m, const TtGlobal *g) {
    OneCx *cx = m->cx;
    if (!g->var_count || !g->init) return refuse_global(cx, g->pat ? g->pat->loc : one_no_loc(), ONE_WHY_BUG, "a global without a name or a value");
    const Dcl *first = g->vars[0];
    if (g->init->refused) return false;                      /* the tree builder has said why */
    if (is_instance_member(first)) return lw_body(m, g->init, (TlFuncRef){.decl = first, .entry = TL_ENTRY_STORED_INIT});
    if (!one_use(cx, ONE_LOWER, ONE_CAP_GLOBALS, first->loc)) return false;
    if (!g->init->decl) g->init->decl = first;               /* closures in the value are named after it */
    const TtStmt *s = g->init->stmt_count == 1 ? g->init->stmts[0] : NULL;
    if (!s || s->kind != TT_S_RETURN || !s->as.expr) return refuse_global(cx, first->loc, ONE_WHY_BUG, "the value of a global is no single expression");

    IrGlobal **storage = ONE_NEW_N(cx->arena, IrGlobal *, g->var_count);
    for (uint32_t i = 0; i < g->var_count; i++) if (!(storage[i] = wf_storage(m, g->vars[i]))) return false;
    const bool in_section = storage[0]->section.len != 0;
    if (in_section && !may_have_section(s->as.expr)) {
        return refuse_global(cx, s->as.expr->loc, s->as.expr->kind == TT_E_ARRAY ? ONE_WHY_UNSUPPORTED : ONE_WHY_SOURCE,
                             "not supported in a literal expression");
    }
    if (g->var_count == 1 && g->pat->kind == TT_P_VAR && write_now(m, storage[0], s->as.expr)) {
        /* measured: a static member keeps its run-once function, empty and used by nobody */
        if (first->parent->kind != DCL_MODULE && !once_function(m, g, storage, NULL)) return false;
        return addressor(m, first, storage[0], NULL, NULL);
    }
    if (in_section) return refuse_global(cx, first->loc, ONE_WHY_UNSUPPORTED, "a value for a section that is not known now");
    const char *name = sym_global_token(cx, first);
    IrGlobal *token = name ? ir_global(m, name, IR_PRIVATE, ty_builtin(cx, "Word"), NULL) : NULL;
    if (!token) return refuse_global(cx, first->loc, ONE_WHY_UNKNOWN, "the token of a global is not known");
    bool ok = once_function(m, g, storage, s->as.expr);
    for (uint32_t i = 0; i < g->var_count; i++) {
        storage[i]->token = token->symbol;
        if (!storage[i]->init_once) return false;
        ok = addressor(m, g->vars[i], storage[i], token, storage[0]->init_once) && ok;
    }
    return ok;
}
