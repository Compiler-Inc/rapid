/*
 * lw_optional.c: Optional: wrapping, mapping, `!`, `?` and the end of a chain. Also what goes with them: one value that
 * several blocks make.
 *
 * An Optional that can be an object is taken apart with switch_enum, one that lives in memory with switch_enum_addr. In
 * both forms the payload is taken out of the Optional, so in the block of `none` nothing is left to destroy.
 */
#include "lw_flow.h"

#include <string.h>

/* Proposed for lw.h (REVIEW_BUILDERS.md, P21); these lines go when they are there. */
typedef struct LwMerge LwMerge;
LwMerge *lw_merge(LwFn *f, const Ty *lowered, LwWant want);
LwWant lw_merge_want(const LwMerge *m, TlPattern pattern);
void lw_merge_give(LwFn *f, LwMerge *m, LwVal v);
LwVal lw_merge_end(LwFn *f, LwMerge *m);
const Dcl *lw_opt_case(LwFn *f, bool some);
bool lw_opt_some(LwFn *f, const Ty *lowered, LwVal payload, IrValue *into, LwVal *out);
bool lw_opt_none(LwFn *f, const Ty *lowered, IrValue *into, LwVal *out);
bool lw_opt_open(LwFn *f, LwVal v, IrBlock **none, IrValue **payload);
bool lw_unexpected_nil(LwFn *f, SrcLoc loc, bool is_implicit);
bool lw_file_id(LwFn *f, StrView *out);

/* Pointer-owner lifetime frame hooks (strong definitions in lw_pointer.c). */
typedef struct LwPtrKeep {
    struct LwPtrKeep *prev;
    LwFn *f;
    ONE_VEC(IrValue *) owners;
} LwPtrKeep;

void lw_ptr_keep_push(LwFn *f, LwPtrKeep *frame);
void lw_ptr_keep_pop(LwFn *f, LwPtrKeep *frame);
bool lw_ptr_keep_active(LwFn *f);
void lw_ptr_owner_keep(LwFn *f, IrValue *owner);

__attribute__((weak)) void lw_ptr_keep_push(LwFn *f, LwPtrKeep *frame) { (void)f; (void)frame; }
__attribute__((weak)) void lw_ptr_keep_pop(LwFn *f, LwPtrKeep *frame) { (void)f; (void)frame; }
__attribute__((weak)) bool lw_ptr_keep_active(LwFn *f) { (void)f; return false; }
__attribute__((weak)) void lw_ptr_owner_keep(LwFn *f, IrValue *owner) { (void)lw_own(f, owner); }

static bool unknown(LwFn *f, const char *what) {
    return lw_refuse(f, ONE_WHY_UNKNOWN, ONE_CAP_OPTIONALS, f->b.loc, "%s", what);
}
static bool misused_place(LwFn *f, const TtExpr *e) {
    return lw_refuse(f, ONE_WHY_BUG, ONE_CAP_OPTIONALS, e->loc, "a place is used as a value without a load");
}

/* ---- One value out of several blocks ----
 * An object goes to the parameter of the block where they meet, what has no known size to memory made before. */

struct LwMerge {
    LwJump end;
    IrValue *memory;             /* NULL: the value is an object */
    bool in_place, ignored;      /* memory is what the caller wanted; nobody wants the value */
};

LwMerge *lw_merge(LwFn *f, const Ty *lowered, LwWant want) {
    LwMerge *m = ONE_NEW(f->cx->arena, LwMerge);
    *m = (LwMerge){.ignored = want.use == LW_IGNORE || ty_is_void(lowered), .in_place = want.use == LW_INTO};
    if (m->ignored) {
        m->end = lw_jump_here(f);
        return m;
    }
    if (m->in_place) {
        m->memory = want.into;
        m->end = lw_jump_here(f);
        return m;
    }
    TlClass c = lw_class(f, lowered);
    if (!c.known) { unknown(f, "it is not known how a value is held that several blocks make"); return NULL; }
    if (c.address_only) m->memory = lw_temp(f, lowered);
    m->end = lw_jump_here(f);
    if (!m->memory) irb_param(&f->b, m->end.block, lowered, false, c.trivial ? IR_NONE : IR_OWNED);
    return m;
}

/* What a block has to make before it calls lw_merge_give. */
LwWant lw_merge_want(const LwMerge *m, TlPattern pattern) {
    LwWant want = m->ignored ? lw_want(LW_IGNORE) : m->memory ? lw_into(m->memory) : lw_want(LW_OWNED);
    want.pattern = pattern;
    return want;
}

/* `v` empty: it is in the memory already. Ends the block. */
static void merge_give_extra(LwFn *f, LwMerge *m, LwVal v, IrValue *const *extra, uint32_t extra_count) {
    if (!irb_reachable(&f->b)) return;
    if (m->ignored) { lw_go(f, &m->end, NULL, 0); return; }
    IrValue **args = extra_count ? ONE_NEW_N(f->cx->arena, IrValue *, extra_count + 1) : NULL;
    IrValue *one = NULL;
    uint32_t n = 0;
    if (m->memory) {
        if (v.v && v.v != m->memory && v.v->ty != m->memory->ty) {
            if (!lw_as_self(f, &v, m->memory->ty) && (v.v->ty->flags | m->memory->ty->flags) & TY_HAS_LOWERED)
                v = lw_to_lowered(f, v, m->memory->ty);
        }
        lw_put(f, v, m->memory);
    } else {
        const Ty *want_ty = m->end.block->params.items[0]->ty;
        if (v.v && v.v->ty != want_ty) {
            if (!lw_as_self(f, &v, want_ty) && (v.v->ty->flags | want_ty->flags) & TY_HAS_LOWERED)
                v = lw_to_lowered(f, v, want_ty);
        }
        one = lw_forward(f, v);
        if (args) args[n++] = one;
    }
    if (args) {
        for (uint32_t i = 0; i < extra_count; i++) args[n++] = extra[i];
        lw_go(f, &m->end, args, n);
    } else {
        lw_go(f, &m->end, one ? &one : NULL, one ? 1 : 0);
    }
}

void lw_merge_give(LwFn *f, LwMerge *m, LwVal v) {
    merge_give_extra(f, m, v, NULL, 0);
}

LwVal lw_merge_end(LwFn *f, LwMerge *m) {
    irb_at(&f->b, m->end.used ? m->end.block : NULL);
    if (!m->end.used || m->ignored || m->in_place) return lw_plain(NULL);
    return lw_own(f, m->memory ? m->memory : m->end.block->params.items[0]);
}

/* ---- Making an Optional ---- */

const Dcl *lw_opt_case(LwFn *f, bool some) {
    const Dcl *optional = dcl_known(f->cx, DCL_K_OPTIONAL);
    DclList cases = {0};
    if (optional && dcl_cases(f->cx, optional, &cases)) {
        for (uint32_t i = 0; i < cases.count; i++) {
            const DclParam *params;
            uint32_t count;
            if (dcl_params(f->cx, cases.items[i], &params, &count) && (count != 0) == some) return cases.items[i];
        }
    }
    unknown(f, "the cases of Optional are not known");
    return NULL;
}

static bool in_memory(LwFn *f, const Ty *lowered, bool *out) {
    TlClass c = lw_class(f, lowered);
    *out = c.address_only;
    return c.known || unknown(f, "it is not known how an Optional is held");
}

static IrValue *payload_addr(LwFn *f, IrOp op, IrValue *whole, const Dcl *some) {
    const IrAttrs at = {.decl = some};
    return irb_inst(&f->b, op, &whole, 1, &at, NULL, 0)->results[0];
}

static void inject(LwFn *f, IrValue *whole, const Dcl *the_case) {
    const IrAttrs at = {.decl = the_case};
    irb_inst(&f->b, IR_INJECT_ENUM_ADDR_OP, &whole, 1, &at, NULL, 0);
}

/* The payload as the operand of `enum`; `()` is a value there. */
static IrValue *as_operand(LwFn *f, LwVal v) {
    IrValue *given = lw_forward(f, v);
    return given ? given : irb_tuple(&f->b, ty_void(f->cx), NULL, 0);
}

/* Consumes the payload. `into` NULL: *out is the Optional; else it is written there and *out is empty. */
bool lw_opt_some(LwFn *f, const Ty *lowered, LwVal payload, IrValue *into, LwVal *out) {
    const Dcl *some = lw_opt_case(f, true);
    bool held;
    if (!some || !in_memory(f, lowered, &held)) return false;
    if (!held) {
        *out = lw_own(f, irb_enum(&f->b, lowered, some, as_operand(f, payload)));
        if (into) { lw_put(f, *out, into); *out = lw_plain(NULL); }
        return true;
    }
    IrValue *memory = into ? into : lw_temp(f, lowered);
    lw_put(f, payload, payload_addr(f, IR_INIT_ENUM_DATA_ADDR_OP, memory, some));
    inject(f, memory, some);
    *out = into ? lw_plain(NULL) : lw_own(f, memory);
    return true;
}

bool lw_opt_none(LwFn *f, const Ty *lowered, IrValue *into, LwVal *out) {
    const Dcl *none = lw_opt_case(f, false);
    bool held;
    if (!none || !in_memory(f, lowered, &held)) return false;
    if (!held) {
        *out = lw_plain(irb_enum(&f->b, lowered, none, NULL));
        if (into) { lw_put(f, *out, into); *out = lw_plain(NULL); }
        return true;
    }
    IrValue *memory = into ? into : lw_temp(f, lowered);
    inject(f, memory, none);
    *out = into ? lw_plain(NULL) : lw_own(f, memory);
    return true;
}

/* The value of `e` in an Optional; made in place if that lives in memory. */
static bool wrap(LwFn *f, const Ty *lowered, const TtExpr *e, LwWant want, LwVal *out) {
    LwWant inner = lw_want(want.use == LW_IGNORE ? LW_IGNORE : LW_OWNED);
    inner.pattern = tl_wrapped(f->cx, lw_pattern_here(f, want.pattern));
    if (want.use == LW_IGNORE) return e->kind == TT_E_TUPLE ? lw_expr(f, e, inner, out) : lw_ignore_whole(f, e, out);
    IrValue *into = want.use == LW_INTO ? want.into : NULL;
    bool held;
    if (!in_memory(f, lowered, &held)) return false;
    if (!held) return lw_expr(f, e, inner, out) && lw_opt_some(f, lowered, *out, into, out);
    const Dcl *some = lw_opt_case(f, true);
    if (!some) return false;
    IrValue *memory = into ? into : lw_temp(f, lowered);
    inner.use = LW_INTO;
    inner.into = payload_addr(f, IR_INIT_ENUM_DATA_ADDR_OP, memory, some);
    if (!lw_expr(f, e, inner, out)) return false;
    inject(f, memory, some);
    *out = into ? lw_plain(NULL) : lw_own(f, memory);
    return true;
}

bool lw_conv_wrap(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    return wrap(f, lw_lowered(f, e->ty, want.pattern), e->as.convert.expr, want, out);
}

/* ---- Taking one apart ---- */

/* Consumes `v`. Goes on in the block of `some` with the payload, which belongs to the caller and has no cleanup yet;
 * *payload NULL for `()?`. The caller fills the block *none first, while what is open is the same for both. */
/* `borrow`: leave a borrowed Optional in place and yield a borrowed payload.
 * When `always_borrow` is set, even copyable Optionals are borrowed (caller keeps `v` alive in enclosing scope). */
static bool lw_opt_open_impl(LwFn *f, LwVal v, bool borrow, bool always_borrow,
                             IrBlock **none, IrValue **payload, bool *owned_out) {
    const Dcl *some = lw_opt_case(f, true), *nil = lw_opt_case(f, false);
    if (!some || !nil) return false;
    const Ty *held = v.v ? ty_wrapped(f->cx, v.v->ty) : NULL;
    if (!held) return lw_refuse(f, ONE_WHY_BUG, ONE_CAP_OPTIONALS, f->b.loc, "what is unwrapped is no Optional");
    bool by_address;
    if (!in_memory(f, v.v->ty, &by_address)) return false;
    const IrCase cases[2] = {{.decl = some}, {.decl = nil}};
    const bool reachable = irb_reachable(&f->b);
    IrBlock *blocks[2] = {irb_block(&f->b), irb_block(&f->b)};
    *none = reachable ? blocks[1] : NULL;
    const bool lent = always_borrow || (borrow && !v.cleanup.index && !lw_can_copy(f, v.v->ty));
    *owned_out = !lent;
    if (by_address) {
        if (!lent && !v.cleanup.index) v = lw_copy(f, v);
        if (!lent) lw_cleanup_off(f, v.cleanup);
        irb_switch_enum(&f->b, v.v, cases, blocks, 2);
        irb_at(&f->b, reachable ? blocks[0] : NULL);
        *payload = payload_addr(f, lent ? IR_ENUM_DATA_ADDR_OP : IR_TAKE_ENUM_DATA_ADDR_OP, v.v, some);
    } else if (lent) {
        IrOwn own = lw_class(f, held).trivial ? IR_NONE : v.v->own != IR_NONE ? IR_GUARANTEED : IR_NONE;
        *payload = irb_param(&f->b, blocks[0], held, false, own);
        irb_switch_enum(&f->b, v.v, cases, blocks, 2);
        irb_at(&f->b, reachable ? blocks[0] : NULL);
    } else {
        IrValue *whole = lw_forward(f, v);
        bool owned = whole->own != IR_NONE && !lw_class(f, held).trivial;
        *payload = irb_param(&f->b, blocks[0], held, false, owned ? IR_OWNED : IR_NONE);
        irb_switch_enum(&f->b, whole, cases, blocks, 2);
        irb_at(&f->b, reachable ? blocks[0] : NULL);
    }
    if (ty_is_void(held)) {
        *payload = NULL;
        *owned_out = false;
    }
    return true;
}

bool lw_opt_open(LwFn *f, LwVal v, IrBlock **none, IrValue **payload) {
    bool owned = false;
    return lw_opt_open_impl(f, v, false, false, none, payload, &owned);
}

static bool lw_opt_open_val(LwFn *f, LwVal v, bool borrow, IrBlock **none, IrValue **payload, bool *owned_out) {
    return lw_opt_open_impl(f, v, borrow, false, none, payload, owned_out);
}

/* How the Optional around a value must be abstracted so that the value itself follows `p`. */
static TlPattern around(LwFn *f, TlPattern p) {
    p = lw_pattern_here(f, p);
    if (!p.opaque && p.orig) p.orig = ty_optional(f->cx, p.orig);
    return p;
}

/* ---- `!` ---- */

/* "Module/file.swift", as traps and executor checks report it. */
bool lw_file_id(LwFn *f, StrView *out) {
    const OneCx *cx = f->cx;
    if (cx->file >= cx->module->file_count) return unknown(f, "a trap needs the name of the file");
    const char *path = cx->module->files[cx->file].path, *slash = strrchr(path, '/');
    *out = sv_from_cstr(one_printf(cx->arena, "%s/%s", cx->options->module_name, slash ? slash + 1 : path));
    return true;
}

static bool is_ascii(StrView s) {
    for (uint32_t i = 0; i < s.len; i++) if ((unsigned char)s.ptr[i] > 127) return false;
    return true;
}

/* The call that says where nil was found. It does not return; the block ends. */
bool lw_unexpected_nil(LwFn *f, SrcLoc loc, bool is_implicit) {
    StrView file;
    if (!lw_file_id(f, &file)) return false;
    const Ty *word = ty_builtin(f->cx, "Word"), *flag = ty_builtin(f->cx, "Int1");
    LwVal args[] = {
        lw_plain(irb_string(&f->b, file, IR_STR_UTF8)),
        lw_plain(irb_int(&f->b, word, (int64_t)file.len)),
        lw_plain(irb_int(&f->b, flag, is_ascii(file) ? -1 : 0)),
        lw_plain(irb_int(&f->b, word, loc.line)),
        lw_plain(irb_int(&f->b, flag, is_implicit ? -1 : 0)),
    };
    LwVal ignored;
    if (!lw_call_decl(f, dcl_known(f->cx, DCL_K_UNEXPECTED_NIL), NULL, args, 5, lw_want(LW_IGNORE), &ignored)) return false;
    if (irb_reachable(&f->b)) irb_unreachable(&f->b);
    return true;
}

static bool force(LwFn *f, const TtExpr *operand, SrcLoc loc, bool is_implicit, LwWant want, LwVal *out) {
    const bool wants_owned = want.use == LW_OWNED || want.use == LW_INTO;
    LwWant whole = lw_want(LW_ANY);
    whole.pattern = around(f, want.pattern);
    if (wants_owned && !lw_can_copy(f, lw_lowered(f, operand->ty, whole.pattern))) whole.use = LW_OWNED;
    IrBlock *none;
    IrValue *payload;
    bool owned = false;
    if (!lw_expr(f, operand, whole, out) || !lw_opt_open_val(f, *out, !wants_owned, &none, &payload, &owned)) return false;
    IrBlock *some = f->b.block;
    irb_at(&f->b, none);
    if (!lw_unexpected_nil(f, loc, is_implicit)) return false;
    irb_at(&f->b, some);
    *out = owned ? lw_own(f, payload) : lw_plain(payload);
    return true;
}

bool lw_expr_force(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    return e->lvalue ? misused_place(f, e) : force(f, e->as.unary, e->loc, false, want, out);
}

bool lw_conv_iuo(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    return e->lvalue ? misused_place(f, e) : force(f, e->as.convert.expr, e->loc, true, want, out);
}

/* ---- Chains ---- */

bool lw_expr_opt_bind(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    if (e->lvalue) return misused_place(f, e);
    const bool wants_owned = want.use == LW_OWNED || want.use == LW_INTO;
    LwWant whole = lw_want(LW_ANY);
    whole.pattern = around(f, want.pattern);
    if (wants_owned && !lw_can_copy(f, lw_lowered(f, e->as.unary->ty, whole.pattern))) whole.use = LW_OWNED;
    IrBlock *none;
    IrValue *payload;
    bool owned = false;
    LwJump *nil = lw_nil_target(f);
    if (!nil || !lw_expr(f, e->as.unary, whole, out) || !lw_opt_open_val(f, *out, !wants_owned, &none, &payload, &owned)) return false;
    IrBlock *some = f->b.block;
    irb_at(&f->b, none);
    lw_go(f, nil, NULL, 0);
    irb_at(&f->b, some);
    *out = owned ? lw_own(f, payload) : lw_plain(payload);
    return true;
}

static bool has_ptr_conv(const TtExpr *e) {
    if (!e) return false;
    switch (e->kind) {
    case TT_E_CONVERT:
        if (e->as.convert.how == TT_C_STRING_TO_PTR ||
            e->as.convert.how == TT_C_ARRAY_TO_PTR ||
            e->as.convert.how == TT_C_INOUT_TO_PTR) return true;
        if (has_ptr_conv(e->as.convert.expr) ||
            has_ptr_conv(e->as.convert.inner) ||
            has_ptr_conv(e->as.convert.inner2)) return true;
        for (uint32_t i = 0; i < e->as.convert.elem_count; i++) {
            if (has_ptr_conv(e->as.convert.elems[i])) return true;
        }
        return false;
    case TT_E_OPEN:
        return has_ptr_conv(e->as.open.value) || has_ptr_conv(e->as.open.body);
    default:
        return false;
    }
}

/* Add one Optional<Owner> merge parameter per captured owner and prepare the args for the active branch. */
static bool add_owner_params(LwFn *f, LwMerge *m, const LwPtrKeep *frame, const Ty **opt_tys,
                             IrValue **some_args, uint32_t *out_start) {
    const uint32_t count = frame->owners.count;
    *out_start = m->memory ? 0u : 1u;
    for (uint32_t i = 0; i < count; i++) {
        IrValue *ow = frame->owners.items[i];
        const Ty *opt_ty = ty_wrapped(f->cx, ow->ty) ? ow->ty : ty_optional(f->cx, ow->ty);
        if (lw_class(f, opt_ty).address_only) {
            return lw_refuse(f, ONE_WHY_TODO, ONE_CAP_C_INTEROP, f->b.loc,
                             "an address-only pointer owner cannot outlive an Optional conversion");
        }
        opt_tys[i] = opt_ty;
        const bool trivial = lw_class(f, opt_ty).trivial;
        irb_param(&f->b, m->end.block, opt_ty, false, trivial ? IR_NONE : IR_OWNED);
        if (opt_ty == ow->ty) {
            some_args[i] = ow;
        } else {
            LwVal wrapped = lw_plain(NULL);
            if (!lw_opt_some(f, opt_ty, lw_plain(ow), NULL, &wrapped)) return false;
            some_args[i] = lw_forward(f, wrapped);
        }
    }
    return true;
}

static bool make_none_owner_args(LwFn *f, const Ty *const *opt_tys, uint32_t count, IrValue **none_args) {
    for (uint32_t i = 0; i < count; i++) {
        LwVal none_val = lw_plain(NULL);
        if (!lw_opt_none(f, opt_tys[i], NULL, &none_val)) return false;
        none_args[i] = lw_forward(f, none_val);
    }
    return true;
}

static void keep_merged_owners(LwFn *f, LwMerge *m, uint32_t start, uint32_t count) {
    if (!m->end.used) return;
    for (uint32_t i = 0; i < count; i++) {
        lw_ptr_owner_keep(f, m->end.block->params.items[start + i]);
    }
}

bool lw_expr_opt_scope(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    const TlPattern pattern = lw_pattern_here(f, want.pattern);
    const Ty *lowered = lw_lowered(f, e->ty, pattern);
    LwMerge *m = lw_merge(f, lowered, want);
    if (!m) return false;
    LwJump nil = lw_jump_here(f);
    LwScope scope = lw_scope(f);
    const bool keep_ptrs = has_ptr_conv(e->as.unary);
    LwPtrKeep keep = {0};
    if (keep_ptrs) lw_ptr_keep_push(f, &keep);
    lw_push_nil_target(f, &nil);
    bool ok = lw_expr(f, e->as.unary, lw_merge_want(m, pattern), out);
    lw_pop_nil_target(f);
    if (keep_ptrs) lw_ptr_keep_pop(f, &keep);
    if (!ok) return false;
    const uint32_t n_owners = (keep_ptrs && !m->ignored && irb_reachable(&f->b)) ? keep.owners.count : 0;
    const Ty **opt_tys = n_owners ? ONE_NEW_N(f->cx->arena, const Ty *, n_owners) : NULL;
    IrValue **some_args = n_owners ? ONE_NEW_N(f->cx->arena, IrValue *, n_owners) : NULL;
    uint32_t start = 0;
    if (n_owners && !add_owner_params(f, m, &keep, opt_tys, some_args, &start)) return false;
    merge_give_extra(f, m, *out, some_args, n_owners);
    lw_end_scope(f, scope);
    if (nil.used) {
        irb_at(&f->b, nil.block);
        *out = lw_plain(NULL);
        if (!m->ignored && e->nil_in_payload) {
            const Ty *payload = ty_wrapped(f->cx, lowered);
            LwVal none;
            if (!payload || !lw_opt_none(f, payload, NULL, &none) || !lw_opt_some(f, lowered, none, m->memory, out))
                return false;
        } else if (!m->ignored && !lw_opt_none(f, lowered, m->memory, out)) return false;
        IrValue **none_args = n_owners ? ONE_NEW_N(f->cx->arena, IrValue *, n_owners) : NULL;
        if (n_owners && !make_none_owner_args(f, opt_tys, n_owners, none_args)) return false;
        merge_give_extra(f, m, *out, none_args, n_owners);
    }
    *out = lw_merge_end(f, m);
    if (n_owners) keep_merged_owners(f, m, start, n_owners);
    return true;
}

static bool map_optional_with_ptr(LwFn *f, const TtExpr *e, const Ty *lowered, TlPattern pattern,
                                  LwWant want, LwVal *out) {
    /* Evaluate the source Optional in the enclosing scope so its payload stays alive across the call. */
    LwVal v;
    if (!lw_expr(f, e->as.convert.expr, lw_want(LW_BORROWED), &v)) return false;
    const bool outer_ctx = !lw_ptr_keep_active(f);
    const bool held_mem = v.v && v.v->is_addr;
    const bool already_borrowed = v.v && !held_mem && v.v->own == IR_GUARANTEED;
    const bool borrow_src = (outer_ctx || already_borrowed) && v.v;
    if (outer_ctx && !held_mem && v.v && v.v->own == IR_OWNED && !lw_class(f, v.v->ty).trivial) {
        IrValue *borrowed = irb_borrow(&f->b, v.v);
        lw_push_end_borrow(f, borrowed);
        v = lw_plain(borrowed);
    }
    LwMerge *m = lw_merge(f, lowered, want);
    if (!m) return false;
    IrBlock *none;
    IrValue *payload;
    bool payload_owned = false;
    if (!lw_opt_open_impl(f, v, borrow_src, borrow_src, &none, &payload, &payload_owned)) return false;

    /* Lower `some` first so any pointer-backing owners created inside it are promoted to merge params. */
    LwScope scope = lw_scope(f);
    LwPtrKeep keep;
    lw_ptr_keep_push(f, &keep);
    lw_bind_hole(f, e->as.convert.hole, lw_plain(payload));
    LwVal res = lw_plain(NULL);
    bool ok = wrap(f, lowered, e->as.convert.inner, lw_merge_want(m, pattern), &res);
    if (ok && payload_owned && payload && irb_reachable(&f->b)) {
        lw_ptr_owner_keep(f, payload);
    }
    lw_ptr_keep_pop(f, &keep);
    if (!ok) return false;
    const uint32_t n_owners = irb_reachable(&f->b) ? keep.owners.count : 0;
    const Ty **opt_tys = n_owners ? ONE_NEW_N(f->cx->arena, const Ty *, n_owners) : NULL;
    IrValue **some_args = n_owners ? ONE_NEW_N(f->cx->arena, IrValue *, n_owners) : NULL;
    uint32_t start = 0;
    if (n_owners && !add_owner_params(f, m, &keep, opt_tys, some_args, &start)) return false;
    merge_give_extra(f, m, res, some_args, n_owners);
    lw_end_scope(f, scope);

    if (none) {
        irb_at(&f->b, none);
        LwVal none_res = lw_plain(NULL);
        if (!lw_opt_none(f, lowered, m->memory, &none_res)) return false;
        IrValue **none_args = n_owners ? ONE_NEW_N(f->cx->arena, IrValue *, n_owners) : NULL;
        if (n_owners && !make_none_owner_args(f, opt_tys, n_owners, none_args)) return false;
        merge_give_extra(f, m, none_res, none_args, n_owners);
    }
    *out = lw_merge_end(f, m);
    if (n_owners) keep_merged_owners(f, m, start, n_owners);
    return true;
}

bool lw_conv_map_optional(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    if (want.use == LW_IGNORE) return lw_expr(f, e->as.convert.expr, want, out);
    const TlPattern pattern = lw_pattern_here(f, want.pattern);
    const Ty *lowered = lw_lowered(f, e->ty, pattern);
    if (has_ptr_conv(e->as.convert.inner)) {
        return map_optional_with_ptr(f, e, lowered, pattern, want, out);
    }
    LwMerge *m = lw_merge(f, lowered, want);
    if (!m) return false;
    LwScope scope = lw_scope(f);
    IrBlock *none;
    IrValue *payload;
    LwVal v;
    if (!lw_expr(f, e->as.convert.expr, lw_want(LW_ANY), &v) || !lw_opt_open(f, v, &none, &payload)) return false;
    IrBlock *some = f->b.block;
    irb_at(&f->b, none);
    if (!lw_opt_none(f, lowered, m->memory, &v)) return false;
    lw_merge_give(f, m, v);
    irb_at(&f->b, some);
    lw_bind_hole(f, e->as.convert.hole, lw_own(f, payload));
    if (!wrap(f, lowered, e->as.convert.inner, lw_merge_want(m, pattern), &v)) return false;
    lw_merge_give(f, m, v);
    lw_end_scope(f, scope);
    *out = lw_merge_end(f, m);
    return true;
}
