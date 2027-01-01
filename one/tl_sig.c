/*
 * tl_sig.c: lowered signatures of functions, methods, inits, accessors, thunks and function values.
 *
 * First a declaration gives a TlShape: its formal parameters with self at the end, and who owns them. Then every formal
 * value gets its conventions from its class and its pattern. A thunk for a witness or an override has the shape of one
 * declaration and the patterns of another.
 */
#include "tl_priv.h"
#include "tq.h"
#include "tt.h"

#include <string.h>

/* ---- Values and their conventions ---- */

/* Signatures are how other modules see the function, so types count as they do there. */
static TlClass class_for(TlBuild *b, const Ty *t, TlPattern p) {
    if (tl_is_opaque(b->cx, p)) return (TlClass){.known = true, .address_only = true};
    if (p.orig) return tl_class_outside(b->cx, p.orig, p.sig);
    return tl_class_outside(b->cx, t, p.sig ? p.sig : b->out.generics);
}

static IrConv param_conv(TlClass k, TlPass pass) {
    if (pass == TL_CHANGE) return IR_INDIRECT_INOUT;
    if (k.address_only) return pass == TL_TAKE ? IR_INDIRECT_IN : IR_INDIRECT_IN_GUARANTEED;
    if (k.trivial) return IR_IN_TRIVIAL;
    return pass == TL_TAKE ? IR_IN_OWNED : IR_IN_GUARANTEED;
}

static IrConv result_conv(TlClass k) {
    return k.address_only ? IR_INDIRECT_OUT : k.trivial ? IR_OUT_TRIVIAL : IR_OUT_OWNED;
}

static const Ty *lowered(TlBuild *b, const Ty *t, TlPattern p) {
    if (!p.orig && !p.opaque && !p.sig) p.sig = b->out.generics;
    const Ty *l = tl_lower(b->cx, t, p);
    if (!ty_known(l)) b->ok = false;
    return l;
}

/* The elements that stand for one pack, as a single type. */
static const Ty *pack_type(TlBuild *b, const TlPair *pair) {
    const Ty **elems = ONE_NEW_N(b->cx->arena, const Ty *, pair->count ? pair->count : 1u);
    for (uint32_t i = 0; i < pair->count; i++) elems[i] = lowered(b, pair->types[i], pair->pattern);
    return b->ok ? ty_pack(b->cx, elems, pair->count) : ty_unknown(b->cx);
}

/* Whether a value is passed in parts: it is a tuple, or was declared as one whose packs left a single element. */
static bool in_parts(OneCx *cx, const Ty *t, TlPattern p) {
    if (tl_is_opaque(cx, p)) return false;
    return ty_is(t, TY_TUPLE) || ty_is(p.orig, TY_TUPLE) || ty_is(p.orig, TY_PACK_EXPANSION);
}

static void add_param_pair(TlBuild *b, const TlPair *pair, TlSlot slot) {
    if (!pair->pack) {
        slot.type = pair->types[0];
        tl_add_param(b, slot, pair->pattern);
        return;
    }
    IrConv conv = slot.pass == TL_CHANGE ? IR_PACK_INOUT : slot.pass == TL_TAKE ? IR_PACK_OWNED : IR_PACK_GUARANTEED;
    *ONE_PUSH(b->cx->arena, &b->params) =
        (IrSlotTy){.ty = pack_type(b, pair), .conv = conv, .isolated = slot.isolated, .sending = slot.sending};
}

TlPlace tl_needs_place(OneCx *cx, const TlSlot *slot, TlClass k, const GenSig *sig) {
    if (!slot->lent || slot->pass != TL_BORROW || !k.known || k.address_only) return TL_PLACE_NONE;
    const Ty *t = ty_is(slot->type, TY_FUNC) ? NULL : slot->type;
    const TlInfo *info = t ? tl_info(cx, tl_lower(cx, t, (TlPattern){NULL, sig, false}), sig) : NULL;
    if (!info) return TL_PLACE_NONE;
    if (!info->is.known || (info->addressable && slot->of_value)) return TL_PLACE_UNKNOWN;
    return info->addressable ? TL_PLACE_NEEDED : TL_PLACE_NONE;
}

void tl_add_param(TlBuild *b, TlSlot slot, TlPattern p) {
    OneCx *cx = b->cx;
    const Ty *t = slot.type;
    if (!ty_known(t)) {
        b->ok = false;
        return;
    }
    t = slot.type = tl_without_self(cx, t);
    if (ty_is(t, TY_PACK_EXPANSION)) {
        const TlPair pair = {&t, 1, true, p};
        add_param_pair(b, &pair, slot);
        return;
    }
    if (slot.pass != TL_CHANGE && in_parts(cx, t, p)) {
        TlPair *pairs;
        uint32_t count;
        if (!tl_pair_elements(cx, t, p, &pairs, &count)) b->ok = false;
        for (uint32_t i = 0; b->ok && i < count; i++) add_param_pair(b, &pairs[i], slot);
        return;
    }
    TlClass k = class_for(b, t, p);
    if (!k.known) b->ok = false;
    const TlPlace place = tl_needs_place(cx, &slot, k, b->out.generics);
    if (place == TL_PLACE_UNKNOWN) b->ok = false;
    *ONE_PUSH(cx->arena, &b->params) = (IrSlotTy){
        .ty = lowered(b, t, p), .conv = place == TL_PLACE_NEEDED ? IR_INDIRECT_IN_GUARANTEED : param_conv(k, slot.pass), .isolated = slot.isolated, .sending = slot.sending,
    };
}

static void add_result(TlBuild *b, const Ty *t, TlPattern p, bool sending);

static void add_result_pair(TlBuild *b, const TlPair *pair, bool sending) {
    if (!pair->pack) {
        add_result(b, pair->types[0], pair->pattern, sending);
        return;
    }
    *ONE_PUSH(b->cx->arena, &b->results) =
        (IrSlotTy){.ty = pack_type(b, pair), .conv = IR_PACK_OUT, .sending = sending};
}

static void add_result(TlBuild *b, const Ty *t, TlPattern p, bool sending) {
    if (!ty_known(t)) {
        b->ok = false;
        return;
    }
    t = tl_without_self(b->cx, t);
    if (ty_is(t, TY_PACK_EXPANSION)) {
        const TlPair pair = {&t, 1, true, p};
        add_result_pair(b, &pair, sending);
        return;
    }
    if (in_parts(b->cx, t, p)) {
        TlPair *pairs;
        uint32_t count;
        if (!tl_pair_elements(b->cx, t, p, &pairs, &count)) b->ok = false;
        for (uint32_t i = 0; b->ok && i < count; i++) add_result_pair(b, &pairs[i], sending);
        return;
    }
    TlClass k = class_for(b, t, p);
    if (!k.known) b->ok = false;
    *ONE_PUSH(b->cx->arena, &b->results) = (IrSlotTy){.ty = lowered(b, t, p), .conv = result_conv(k), .sending = sending};
}

/* `throws` alone gives a box, unless the pattern is a function that throws a type parameter. An error of known type follows its class; where the pattern has a
 * type parameter there is memory for it, even if the parameter stands for Never. */
static void add_error(TlBuild *b, const Ty *t, TlPattern p) {
    if (p.orig && tl_is_error_box(b->cx, p.orig)) t = p.orig;
    if (!t) {
        if (!p.orig) return;
        const Dcl *never = dcl_known(b->cx, DCL_K_NEVER);
        t = never ? ty_nominal(b->cx, never, NULL, 0) : ty_unknown(b->cx);
    }
    if (!ty_known(t)) {
        b->ok = false;
        return;
    }
    t = tl_without_self(b->cx, t);
    if (tl_is_error_box(b->cx, t) && (!p.orig || p.orig == t)) p = tl_exact();
    TlClass k = class_for(b, t, p);
    if (!k.known) b->ok = false;
    b->error = (IrSlotTy){.ty = lowered(b, t, p), .conv = result_conv(k)};
    b->out.error = &b->error;
}

/* The actor that the caller runs on. */
static void add_caller_iso(TlBuild *b) {
    b->out.caller_iso = true;
    *ONE_PUSH(b->cx->arena, &b->params) =
        (IrSlotTy){.ty = ty_builtin(b->cx, "ImplicitActor"), .conv = IR_IN_GUARANTEED, .isolated = true};
}

const IrSig *tl_finish(TlBuild *b) {
    if (!b->ok) return NULL;
    b->out.params = b->params.items;
    b->out.param_count = b->params.count;
    b->out.results = b->results.items;
    b->out.result_count = b->results.count;
    return ir_sig(b->cx, &b->out);
}

/* ---- Function values ---- */

static TlPass pass_of(TyOwn own, bool sending, TlPass usual) {
    switch (own) {
    case TY_OWN_INOUT: return TL_CHANGE;
    case TY_OWN_CONSUMING: return TL_TAKE;
    case TY_OWN_BORROWING: case TY_OWN_SHARED: return TL_BORROW;
    case TY_OWN_DEFAULT: break;
    }
    return sending ? TL_TAKE : usual;
}


static void add_value_params(TlBuild *b, const TyFunc *f, TlPattern p) {
    OneCx *cx = b->cx;
    uint32_t n = f->param_count;
    uint32_t pattern_count = ty_is(p.orig, TY_FUNC) ? p.orig->as.func.param_count : n;
    const Ty **types = ONE_NEW_N(cx->arena, const Ty *, n ? n : 1u);
    TlPattern *patterns = ONE_NEW_N(cx->arena, TlPattern, pattern_count ? pattern_count : 1u);
    for (uint32_t i = 0; i < n; i++) types[i] = f->params[i].variadic ? tl_array_of(cx, f->params[i].type) : f->params[i].type;
    for (uint32_t i = 0; i < pattern_count; i++) patterns[i] = tl_param(cx, p, i);
    TlPair *pairs;
    uint32_t count;
    const bool lends = tl_may_not_escape(cx, f->result, p.sig ? p.sig : b->out.generics);      /* its type does not say what from */
    if (!tl_pair(cx, types, n, patterns, pattern_count, &pairs, &count)) b->ok = false;
    for (uint32_t i = 0; b->ok && i < count; i++) {
        /* `((repeat each T)) -> Void` has the same type as `(repeat each T) -> Void`: with a tuple for the pack it is not
         * known which of them it is. */
        if (pairs[i].pack && pairs[i].count == 1 && ty_is(pairs[i].types[0], TY_TUPLE)) b->ok = false;
        /* All elements that one pack stands for are passed the same way. If there are none, only the pattern says how. */
        const TyParam *param = pairs[i].count ? &f->params[pairs[i].types - types] : &p.orig->as.func.params[i];
        TlSlot slot = {.isolated = param->isolated, .sending = param->sending};
        slot.pass = pass_of(param->own, param->sending, TL_BORROW);
        slot.lent = lends;
        slot.of_value = true;
        add_param_pair(b, &pairs[i], slot);
    }
}

static const IrSig *value_sig(OneCx *cx, const Ty *t, TlPattern p) {
    const TyFunc *f = &t->as.func;
    if (f->rep == TY_REP_C || f->rep == TY_REP_BLOCK) {
        return tl_foreign_value(cx, t, p.sig, f->rep == TY_REP_C ? IR_REP_C : IR_REP_BLOCK);
    }
    if (f->rep == TY_REP_THIN) {
        p.orig = NULL;
        p.opaque = false;
    }
    TlBuild b = {.cx = cx, .ok = true};
    b.out.rep = f->rep == TY_REP_THIN ? IR_REP_THIN : IR_REP_THICK;
    b.out.async = f->async;
    b.out.sendable = f->sendable;
    b.out.noescape = !f->escaping && b.out.rep == IR_REP_THICK;
    b.out.erased_iso = f->iso == TY_ISO_ERASED;
    if (f->iso == TY_ISO_CALLER && f->async) add_caller_iso(&b);
    add_value_params(&b, f, p);
    add_result(&b, f->result, tl_result(cx, p), f->sending_result);
    add_error(&b, f->thrown, tl_thrown(cx, p));
    return tl_finish(&b);
}

static const char opaque_mark;

const IrSig *tl_sig_of_value(OneCx *cx, const Ty *func_type, TlPattern pattern) {
    if (ty_is(func_type, TY_LFUNC)) return func_type->as.lfunc;
    if (!ty_known(func_type) || !ty_is(func_type, TY_FUNC)) return NULL;
    if (tl_is_opaque(cx, pattern)) pattern = tl_opaque();
    if (pattern.orig && !ty_is(pattern.orig, TY_FUNC)) return NULL;
    bool keep = tl_may_keep(func_type) && (!pattern.orig || tl_may_keep(pattern.orig));
    if (!keep) return value_sig(cx, func_type, pattern);
    TlKey key = {TL_KEY_VALUE, func_type, pattern.orig, pattern.sig, pattern.opaque ? &opaque_mark : NULL};
    bool known;
    const void **place = tl_remember(cx, key, &known);
    if (known) return *place;
    const IrSig *sig = value_sig(cx, func_type, pattern);
    *tl_remember(cx, key, &known) = sig;
    return sig;
}

/* ---- The formal side of a declaration ---- */

static bool is_type_context(const Dcl *d) {
    return d && (dcl_is_type(d) || d->kind == DCL_PROTOCOL || d->kind == DCL_EXTENSION);
}

typedef struct Member {
    const Dcl *d;                      /* function, init, deinit, case, storage or accessor */
    const Dcl *storage;                /* of an accessor */
    const Dcl *owner;                  /* type, protocol or extension; NULL: not a member */
    const Ty *self;                    /* NULL without owner */
    bool is_static, self_is_class;
} Member;

static bool look_at_member(OneCx *cx, const Dcl *d, TlShape *s, Member *m) {
    *m = (Member){.d = d};
    if (!dcl_sig(cx, d, &s->sig)) return false;
    m->storage = d->kind == DCL_ACCESSOR ? d->parent : NULL;
    const Dcl *entity = m->storage ? m->storage : d;
    m->is_static = ((d->flags | entity->flags) & DCL_F_STATIC) != 0;
    const Dcl *owner = dcl_is_type(d) ? d : entity->parent;
    s->rep = IR_REP_THIN;
    if (!is_type_context(owner)) return true;
    m->owner = owner;
    m->self = dcl_self_type(cx, owner);
    if (!ty_known(m->self)) return false;
    m->self = ty_reduce(cx, m->self, s->sig);
    m->self_is_class = ty_is_class(cx, m->self, s->sig);
    s->rep = IR_REP_METHOD;
    if (owner->kind == DCL_PROTOCOL) {
        s->rep = IR_REP_WITNESS;
        s->witness_proto = owner;
    }
    return true;
}

static void add_slot(OneCx *cx, TlShape *s, const Ty *t, TlPass pass) {
    *ONE_PUSH(cx->arena, &s->params) = (TlSlot){.type = t, .pass = pass};
}

static bool add_declared(OneCx *cx, TlShape *s, const Dcl *d, TlPass usual) {
    const DclParam *params;
    uint32_t count;
    if (!dcl_params(cx, d, &params, &count)) return false;
    for (uint32_t i = 0; i < count; i++) {
        const DclParam *p = &params[i];
        *ONE_PUSH(cx->arena, &s->params) = (TlSlot){
            .type = p->variadic ? tl_array_of(cx, p->type) : p->type,
            .pass = pass_of(p->own, p->sending, usual), .consuming = p->own == TY_OWN_CONSUMING,
            .sending = p->sending, .isolated = p->isolated,
        };
    }
    return true;
}

/* Self is the last parameter: the instance, or for static members and inits the metatype. */
static bool add_self(OneCx *cx, TlShape *s, const Member *m, TlPass pass) {
    if (!m->owner) return true;
    DclIso iso = dcl_isolation(cx, m->d);
    if (iso.kind == DCL_ISO_UNKNOWN) return false;
    add_slot(cx, s, m->self, pass);
    s->params.items[s->params.count - 1u].isolated = iso.kind == DCL_ISO_SELF;
    return true;
}

static bool add_self_metatype(OneCx *cx, TlShape *s, const Member *m) {
    if (m->owner) add_slot(cx, s, ty_metatype(cx, m->self), TL_BORROW);
    return true;
}

static bool take_effects(OneCx *cx, TlShape *s, const Dcl *d) {
    s->async = (d->flags & DCL_F_ASYNC) != 0;
    DclIso iso = dcl_isolation(cx, d);
    s->caller_iso = s->async && iso.kind == DCL_ISO_CALLER;
    return iso.kind != DCL_ISO_UNKNOWN;
}

static bool shape_func(OneCx *cx, const Member *m, TlShape *s) {
    const Ty *t = dcl_type(cx, m->d);
    if (!ty_known(t) || !ty_is(t, TY_FUNC) || !take_effects(cx, s, m->d)) return false;
    s->result = t->as.func.result;
    s->thrown = t->as.func.thrown;
    s->sending_result = t->as.func.sending_result;
    if (!add_declared(cx, s, m->d, TL_BORROW)) return false;
    if (m->is_static) return add_self_metatype(cx, s, m);
    uint32_t flags = m->d->flags;
    return add_self(cx, s, m, flags & DCL_F_MUTATING ? TL_CHANGE : flags & DCL_F_CONSUMING ? TL_TAKE : TL_BORROW);
}

/* `instance`: the init gets an allocated object of a class and gives it back. */
static bool shape_init(OneCx *cx, const Member *m, TlShape *s, bool instance) {
    const Ty *t = dcl_type(cx, m->d);
    if (!m->owner || !ty_known(t) || !ty_is(t, TY_FUNC) || !take_effects(cx, s, m->d)) return false;
    if (instance && (!m->self_is_class || !ty_is(m->self, TY_NOMINAL))) return false;
    s->thrown = t->as.func.thrown;
    s->result = m->d->flags & (DCL_F_FAILABLE | DCL_F_IUO) ? ty_optional(cx, m->self) : m->self;
    if (!add_declared(cx, s, m->d, TL_TAKE)) return false;
    if (!instance) return add_self_metatype(cx, s, m);
    if (!add_self(cx, s, m, TL_TAKE)) return false;
    /* Only an async init runs on the actor that it makes. */
    if (!s->async) s->params.items[s->params.count - 1u].isolated = false;
    return true;
}

static bool shape_deinit(OneCx *cx, const Member *m, TlEntry entry, TlShape *s) {
    if (!m->owner) return false;
    add_slot(cx, s, m->self, entry == TL_ENTRY_DESTROY ? TL_BORROW : TL_TAKE);
    if (entry == TL_ENTRY_DESTROY) s->result = ty_builtin(cx, "NativeObject");
    if (entry == TL_ENTRY_ISOLATED_DEALLOC) s->rep = IR_REP_THIN;
    return true;
}

static bool shape_case(OneCx *cx, const Member *m, TlShape *s) {
    if (!m->owner || !add_declared(cx, s, m->d, TL_TAKE)) return false;
    s->result = m->self;
    return add_self_metatype(cx, s, m);
}

/* ---- Accessors ---- */

/* The value, and for a subscript its indices. */
static const Ty *value_of_storage(OneCx *cx, const Dcl *storage) {
    const Ty *t = dcl_type(cx, storage);
    return storage->kind == DCL_SUBSCRIPT && ty_is(t, TY_FUNC) ? t->as.func.result : t;
}

/* Every property that an init accessor sets is memory of the caller, those it reads are there already. */
static bool shape_init_accessor(OneCx *cx, const Member *m, const DclStorage *st, const Ty *value, TlShape *s) {
    add_slot(cx, s, value, TL_TAKE);
    for (uint32_t i = 0; i < st->accesses.count; i++) add_slot(cx, s, dcl_type(cx, st->accesses.items[i]), TL_CHANGE);
    for (uint32_t i = 0; i < st->initializes.count; i++) {
        *ONE_PUSH(cx->arena, &s->outs) = dcl_type(cx, st->initializes.items[i]);
    }
    s->rep = IR_REP_THIN;
    return add_self_metatype(cx, s, m);
}

/* An accessor can throw and suspend only if it reads. */
static bool take_getter_effects(OneCx *cx, const Member *m, TlShape *s) {
    if (!take_effects(cx, s, m->d)) return false;
    if (!(m->d->flags & DCL_F_THROWS)) return true;
    const Ty *t = dcl_type(cx, m->d);
    if (!ty_known(t) || !ty_is(t, TY_FUNC)) return false;
    s->thrown = t->as.func.thrown;
    return true;
}

static bool shape_accessor(OneCx *cx, const Member *m, TlShape *s) {
    DclStorage st;
    const Ty *value = value_of_storage(cx, m->storage);
    if (!ty_known(value) || !dcl_storage(cx, m->storage, &st)) return false;
    DclAcc acc = m->d->acc;
    if (acc == DCL_INIT_ACC) return shape_init_accessor(cx, m, &st, value, s);

    bool writes = acc == DCL_SET || acc == DCL_MODIFY || acc == DCL_MUTATE || acc == DCL_WILL_SET || acc == DCL_DID_SET ||
                  acc == DCL_MUT_ADDRESS;
    bool shares = m->self_is_class || st.set_nonmutating;
    TlPass self = writes ? (shares ? TL_BORROW : TL_CHANGE) : st.get_mutating ? TL_CHANGE : TL_BORROW;
    /* An explicit nonmutating _modify borrows self; a synthesized one reads through the getter first. */
    if (acc == DCL_MODIFY && st.get_mutating && (!st.set_nonmutating || (m->d->flags & DCL_F_IMPLICIT))) self = TL_CHANGE;
    if (m->d->flags & DCL_F_CONSUMING) self = TL_TAKE;

    switch (acc) {
    case DCL_GET:
        s->result = value;
        if (!take_getter_effects(cx, m, s)) return false;
        break;
    case DCL_SET: add_slot(cx, s, value, TL_TAKE); break;
    case DCL_WILL_SET: add_slot(cx, s, value, TL_BORROW); break;
    case DCL_DID_SET: {
        /* The old value is there only if the body names it: then the accessor has a parameter. */
        const DclParam *params;
        uint32_t count;
        if (!dcl_params(cx, m->d, &params, &count)) return false;
        if (count) add_slot(cx, s, value, TL_BORROW);
        break;
    }
    case DCL_MODIFY:
    case DCL_READ:
        s->yields = true;
        s->yield = (TlSlot){.type = value, .pass = acc == DCL_MODIFY ? TL_CHANGE : TL_BORROW};
        break;
    case DCL_BORROW:
        s->result = value;
        s->borrow_result = true;
        break;
    case DCL_MUTATE:
        s->result = value;
        s->mutate_result = true;
        break;
    case DCL_ADDRESS: case DCL_MUT_ADDRESS: {
        const Ty *t = dcl_type(cx, m->d);
        if (!ty_is(t, TY_FUNC)) return false;
        s->result = t->as.func.result;
        break;
    }
    case DCL_INIT_ACC:
    case DCL_ACC_COUNT: return false;
    }
    if (m->storage->kind == DCL_SUBSCRIPT) {
        if (!add_declared(cx, s, m->storage, acc == DCL_SET ? TL_TAKE : TL_BORROW)) return false;
    }
    return m->is_static ? add_self_metatype(cx, s, m) : add_self(cx, s, m, self);
}

/* ---- Small functions around a declaration ---- */

static const Ty *escaping(OneCx *cx, const Ty *t) {
    if (!ty_is(t, TY_FUNC) || t->as.func.escaping) return t;
    TyFunc f = t->as.func;
    f.escaping = true;
    return ty_func(cx, &f);
}

static bool shape_default_arg(OneCx *cx, const Dcl *d, uint32_t index, TlShape *s) {
    const DclParam *params;
    uint32_t count;
    if (!dcl_params(cx, d, &params, &count) || index >= count) return false;
    s->rep = IR_REP_THIN;
    s->witness_proto = NULL;
    s->result = escaping(cx, tq_default_type(cx, d, index));
    return ty_known(s->result);
}

/* `var (a, b) = f()` has one function for both, whose type no single declaration knows; and the function of a wrapped
 * property gives the wrapper or what is wrapped, depending on how the source says it. */
static bool has_own_initial_value(const Dcl *var) {
    if ((var->flags & DCL_F_IMPLICIT) && !(var->flags & DCL_F_LAZY) && sv_starts_with_cstr(var->name, "_")) return false;
    const AstDecl *ast = var->ast;
    if (!ast || (ast->kind != DECL_VAR && ast->kind != DECL_LET)) return true;
    for (uint32_t i = 0; i < ast->as.var_decl.binding_count; i++) {
        const AstPattern *p = ast->as.var_decl.bindings[i].pattern;
        while (p && p->kind == PAT_VALUE_BINDING) p = p->as.binding.inner;
        if (p && p->kind == PAT_TUPLE) return false;
    }
    return true;
}

static bool shape_stored_init(OneCx *cx, const Dcl *d, TlShape *s) {
    if (d->kind != DCL_VAR || !has_own_initial_value(d)) return false;
    s->rep = IR_REP_THIN;
    s->result = dcl_type(cx, d);
    return true;
}

static bool shape_pointer_func(OneCx *cx, TlEntry entry, TlShape *s) {
    const Ty *raw = ty_builtin(cx, "RawPointer");
    s->rep = entry == TL_ENTRY_GLOBAL_INIT ? IR_REP_C : IR_REP_THIN;
    s->sig = NULL;
    if (entry == TL_ENTRY_GLOBAL_INIT) add_slot(cx, s, raw, TL_BORROW);
    else s->result = raw;
    return true;
}

/* A method used as a value: self, then a function of the parameters. An init that is used so has its type written out at
 * the place and is just a function that calls it. */
static bool shape_curry(OneCx *cx, const Member *m, TlShape *s) {
    const Ty *t = dcl_type(cx, m->d);
    if (!ty_known(t) || !ty_is(t, TY_FUNC)) return false;
    s->rep = IR_REP_THIN;
    if (m->d->kind == DCL_INIT) {
        s->result = m->d->flags & (DCL_F_FAILABLE | DCL_F_IUO) ? ty_optional(cx, m->self) : m->self;
        s->thrown = t->as.func.thrown;
        return add_declared(cx, s, m->d, TL_BORROW);
    }
    s->result = escaping(cx, t);
    if (m->is_static || m->d->kind == DCL_CASE) return add_self_metatype(cx, s, m);
    add_slot(cx, s, m->self, TL_BORROW);
    return true;
}

/* ---- What the result borrows from ---- */

bool tl_may_not_escape(OneCx *cx, const Ty *t, const GenSig *sig) {
    const Dcl *escapable = dcl_known(cx, DCL_K_ESCAPABLE);
    if (!t || !escapable) return t != NULL;
    if (ty_is(t, TY_TUPLE)) {
        for (uint32_t i = 0; i < t->as.tuple.count; i++) if (tl_may_not_escape(cx, t->as.tuple.elems[i].type, sig)) return true;
        return false;
    }
    if (ty_is(t, TY_PACK_EXPANSION)) return tl_may_not_escape(cx, t->as.inner, sig);
    if (ty_is(t, TY_NOMINAL) && !(t->as.nominal.decl->flags & DCL_F_NONESCAPABLE)) return false;
    if (!ty_is(t, TY_NOMINAL) && !ty_is(t, TY_PARAM) && !ty_is(t, TY_ASSOC)) return false;
    const Conf *conf;
    return ty_conforms(cx, t, escapable, sig, &conf) != TY_YES;
}

static StrView next_word(StrView *text) {
    uint32_t from = 0, to;
    while (from < text->len && strchr(" \t\n()`", text->ptr[from])) from++;
    for (to = from; to < text->len && !strchr(" \t\n()`,:&", text->ptr[to]); to++) {}
    if (to == from && to < text->len) to++;
    const StrView word = sv_make(text->ptr + from, to - from);
    *text = sv_make(text->ptr + to, text->len - to);
    return word;
}

/* `count` parameters, declared as `declared`, stand at `first`. */
static void lend_named(TlShape *s, StrView name, const DclParam *declared, uint32_t first, uint32_t count) {
    if (sv_eq_cstr(name, "self") && s->params.count) s->params.items[s->params.count - 1u].lent = true;
    for (uint32_t i = 0; i < count; i++) if (sv_eq(declared[i].name, name)) s->params.items[first + i].lent = true;
}

/* `@_lifetime(borrow a, copy b)`, `@_lifetime(out: borrow a)`. */
static bool read_lifetimes(const AstAttrList *attrs, TlShape *s, const DclParam *declared, uint32_t first, uint32_t count) {
    bool stated = false;
    for (uint32_t i = 0; attrs && i < attrs->count; i++) {
        const AstAttr *a = &attrs->items[i];
        if (!sv_eq_cstr(a->name, "@_lifetime") && !sv_eq_cstr(a->name, "@lifetime")) continue;
        StrView text = a->raw_args;
        stated = true;
        while (text.len) if (sv_eq_cstr(next_word(&text), "borrow")) lend_named(s, next_word(&text), declared, first, count);
    }
    return stated;
}

static bool note_lent(OneCx *cx, const Member *m, TlShape *s) {
    const Dcl *entity = m->storage ? m->storage : m->d;
    const AstAttrList *own = m->storage ? (m->d->acc_ast ? &m->d->acc_ast->attrs : NULL) : (m->d->ast ? &m->d->ast->attrs : NULL);
    const DclParam *declared = NULL;
    uint32_t count = 0;
    if (entity->kind != DCL_VAR && entity->kind != DCL_DEINIT && !dcl_params(cx, entity, &declared, &count)) return false;
    const uint32_t behind = count + (m->owner ? 1u : 0u);
    if (s->params.count < behind) return true;
    const uint32_t first = s->params.count - behind;
    if (read_lifetimes(own, s, declared, first, count)) return true;
    if (m->storage && m->storage->ast && read_lifetimes(&m->storage->ast->attrs, s, declared, first, count)) return true;
    if (!tl_may_not_escape(cx, s->result, s->sig) && !(s->yields && tl_may_not_escape(cx, s->yield.type, s->sig))) return true;
    for (uint32_t i = 0; i < s->params.count; i++) s->params.items[i].lent = true;       /* nobody says which */
    return true;
}

bool tl_shape(OneCx *cx, const Dcl *d, TlEntry entry, uint32_t index, TlShape *s) {
    Member m;
    *s = (TlShape){0};
    if (entry == TL_ENTRY_ASYNC_MAIN) {
        s->rep = IR_REP_THIN;
        s->async = true;
        return true;
    }
    if (!look_at_member(cx, d, s, &m)) return false;
    switch (entry) {
    case TL_ENTRY_DEALLOC:
    case TL_ENTRY_DESTROY:
    case TL_ENTRY_ISOLATED_DEALLOC: return shape_deinit(cx, &m, entry, s);
    case TL_ENTRY_DEFAULT_ARG: return shape_default_arg(cx, d, index, s);
    case TL_ENTRY_STORED_INIT: return shape_stored_init(cx, d, s);
    case TL_ENTRY_GLOBAL_INIT: return shape_pointer_func(cx, entry, s);
    case TL_ENTRY_ADDRESSOR: if (d->kind != DCL_ACCESSOR) return shape_pointer_func(cx, entry, s); break;
    case TL_ENTRY_CURRY: return shape_curry(cx, &m, s);
    default: break;
    }
    switch (d->kind) {
    case DCL_FUNC: return shape_func(cx, &m, s) && note_lent(cx, &m, s);
    case DCL_INIT: return shape_init(cx, &m, s, entry == TL_ENTRY_INIT) && note_lent(cx, &m, s);
    case DCL_DEINIT: return shape_deinit(cx, &m, TL_ENTRY_DEALLOC, s);
    case DCL_CASE: return shape_case(cx, &m, s);
    case DCL_ACCESSOR: return shape_accessor(cx, &m, s) && note_lent(cx, &m, s);
    default: return false;
    }
}

/* ---- From a shape to a signature ---- */

const GenSig *tl_open_sig(OneCx *cx, const GenSig *sig) {
    if (!sig) return NULL;
    uint32_t p = 0;
    for (uint32_t depth = 0; depth < sig->depth_count; depth++) {
        for (uint32_t i = 0; i < sig->depth_counts[depth]; i++, p++) {
            const Ty *t = ty_reduce(cx, ty_param(cx, depth, i, sig->params[p].is_pack), sig);
            if (t->flags & (TY_HAS_PARAM | TY_HAS_ASSOC)) return sig;
        }
    }
    return NULL;
}

static TlPattern pattern_at(const TlShape *like, const Ty *orig) {
    TlPattern p = tl_exact();
    if (!like) return p;
    p.orig = orig;
    p.sig = like->sig;
    return p;
}

/* `like`: the declaration that callers know, whose abstraction the function has. NULL: its own. */
static const IrSig *sig_of_shape(OneCx *cx, const TlShape *s, const TlShape *like) {
    TlBuild b = {.cx = cx, .ok = true};
    if (like && (like->params.count != s->params.count || !like->result != !s->result || like->yields != s->yields)) return NULL;
    b.out.rep = s->rep;
    b.out.async = s->async;
    b.out.generics = tl_open_sig(cx, s->sig);
    b.out.witness_proto = s->rep == IR_REP_WITNESS ? s->witness_proto : NULL;
    if (s->caller_iso) add_caller_iso(&b);
    bool borrow_by_addr = false;
    if (s->result && s->borrow_result) {
        TlPattern rp = pattern_at(like, like ? tl_without_self(cx, like->result) : NULL);
        TlClass rk = class_for(&b, s->result, rp);
        if (!rk.known) b.ok = false;
        borrow_by_addr = rk.address_only;
        if (!borrow_by_addr) {
            const Ty *rty = lowered(&b, s->result, rp);
            const TlInfo *ri = ty_known(rty) ? tl_info(cx, rty, b.out.generics) : NULL;
            if (ri && ri->is.known && (ri->addressable || (ri->fixed && ri->size > 32u)))
                borrow_by_addr = true;
        }
    }
    for (uint32_t i = 0; i < s->params.count; i++) {
        TlSlot slot = s->params.items[i];
        if (like) slot.pass = like->params.items[i].pass;
        if (borrow_by_addr && i + 1u == s->params.count && slot.pass == TL_BORROW &&
            (s->rep == IR_REP_METHOD || s->rep == IR_REP_WITNESS)) {
            TlPattern sp = pattern_at(like, like ? tl_without_self(cx, like->params.items[i].type) : NULL);
            const Ty *sty = lowered(&b, slot.type, sp);
            TlClass sk = class_for(&b, slot.type, sp);
            if (!sk.known) b.ok = false;
            if (!ty_is_class(cx, sty, b.out.generics) && !ty_is(sty, TY_METATYPE) && !ty_is(sty, TY_EXIST_META)) {
                *ONE_PUSH(cx->arena, &b.params) = (IrSlotTy){
                    .ty = sty, .conv = IR_INDIRECT_IN_GUARANTEED, .isolated = slot.isolated, .sending = slot.sending,
                };
                continue;
            }
        }
        tl_add_param(&b, slot, pattern_at(like, like ? tl_without_self(cx, like->params.items[i].type) : NULL));
    }
    for (uint32_t i = 0; i < s->outs.count; i++) {
        *ONE_PUSH(cx->arena, &b.results) = (IrSlotTy){.ty = lowered(&b, s->outs.items[i], tl_exact()), .conv = IR_INDIRECT_OUT};
    }
    if (s->result && s->borrow_result) {
        TlPattern p = pattern_at(like, like ? tl_without_self(cx, like->result) : NULL);
        *ONE_PUSH(cx->arena, &b.results) = (IrSlotTy){
            .ty = lowered(&b, s->result, p),
            .conv = borrow_by_addr ? IR_OUT_GUARANTEED_ADDRESS : IR_OUT_GUARANTEED,
            .sending = s->sending_result,
        };
    } else if (s->result && s->mutate_result) {
        TlPattern p = pattern_at(like, like ? tl_without_self(cx, like->result) : NULL);
        *ONE_PUSH(cx->arena, &b.results) = (IrSlotTy){
            .ty = lowered(&b, s->result, p),
            .conv = IR_OUT_INOUT,
            .sending = s->sending_result,
        };
    } else if (s->result) {
        add_result(&b, s->result, pattern_at(like, like ? tl_without_self(cx, like->result) : NULL), s->sending_result);
    }
    if (s->thrown || (like && like->thrown)) add_error(&b, s->thrown, pattern_at(like, like ? like->thrown : NULL));
    if (s->yields) {
        TlBuild y = {.cx = cx, .ok = true, .out.generics = b.out.generics};
        /* A yielded tuple is not taken apart when it is a place. */
        tl_add_param(&y, s->yield, pattern_at(like, like ? like->yield.type : NULL));
        b.ok &= y.ok;
        b.out.coro = IR_CORO_YIELD_ONCE;
        b.out.yields = y.params.items;
        b.out.yield_count = y.params.count;
    }
    return tl_finish(&b);
}

/* ---- Witness thunks ---- */

typedef ONE_VEC(GenReq) ReqVec;

/* Requirements of the conformance, seen from a signature whose first parameter is Self. */
static void add_shifted(OneCx *cx, ReqVec *reqs, const GenSig *sig, uint32_t by) {
    for (uint32_t i = 0; sig && i < sig->req_count; i++) {
        GenReq r = sig->reqs[i];
        r.subject = tl_shift_params(cx, r.subject, by);
        if (r.type) r.type = tl_shift_params(cx, r.type, by);
        *ONE_PUSH(cx->arena, reqs) = r;
    }
}

/* The parameters that a witness is generic over: those of the conformance; before them Self, if a subclass may use the
 * same witness; behind them those of the requirement. */
typedef struct WitnessSig {
    const GenSig *sig;
    const Ty *self;                    /* what Self is there */
    const Substs *subs;                /* for the requirement's signature */
    uint32_t own_depth;                /* first depth for the requirement's own parameters */
} WitnessSig;

static bool is_open_class(const Dcl *type) { return type->kind == DCL_CLASS && !(type->flags & DCL_F_FINAL); }

/* Requirements on Self alone already hold. A method parameter may occur only on the
 * right of a requirement, as in `Self.Input == Box<T>`. Preserve those too. */
static bool add_own_reqs(OneCx *cx, ReqVec *reqs, const GenSig *req_sig, const Ty *self, const GenSig *in,
                         uint32_t own_depth) {
    for (uint32_t i = 0; i < req_sig->req_count; i++) {
        GenReq r = req_sig->reqs[i];
        const Ty *root = r.subject;
        while (ty_is(root, TY_ASSOC)) root = root->as.assoc.base;
        if (!ty_is(root, TY_PARAM)) return false;
        if (!root->as.param.depth && !ty_has_param_from(r.type, 1)) continue;
        r.subject = tl_subst_witness(cx, r.subject, self, in, own_depth);
        if (r.type) r.type = tl_subst_witness(cx, r.type, self, in, own_depth);
        if (!ty_known(r.subject) || (r.type && !ty_known(r.type))) return false;
        *ONE_PUSH(cx->arena, reqs) = r;
    }
    return true;
}

static bool witness_sig(OneCx *cx, const DclConf *conf, bool any_subclass, const GenSig *req_sig, WitnessSig *out) {
    Arena *arena = cx->arena;
    const Ty *type = dcl_self_type(cx, conf->where);
    if (!ty_known(type)) return false;
    type = ty_reduce(cx, type, conf->sig);
    uint32_t own_depths = req_sig->depth_count - 1u, own_params = req_sig->param_count - 1u;
    /* Keep the conformance signature when the requirement introduces generic parameters of its own so parameter depths match the witness substitution map. */
    const GenSig *outer = own_depths ? conf->sig : tl_open_sig(cx, conf->sig);
    uint32_t first = any_subclass ? 1u : 0u;
    uint32_t outer_depths = first + (outer ? outer->depth_count : 0);
    uint32_t outer_params = first + (outer ? outer->param_count : 0);

    uint32_t *counts = ONE_NEW_N(arena, uint32_t, outer_depths + own_depths + 1u);
    GenParam *params = ONE_NEW_N(arena, GenParam, outer_params + own_params + 1u);
    ReqVec reqs = {0};
    if (any_subclass) counts[0] = 1;
    for (uint32_t i = 0; outer && i < outer->depth_count; i++) counts[first + i] = outer->depth_counts[i];
    for (uint32_t i = 0; outer && i < outer->param_count; i++) params[first + i] = outer->params[i];
    for (uint32_t i = 0; i < own_depths; i++) counts[outer_depths + i] = req_sig->depth_counts[1u + i];
    for (uint32_t i = 0; i < own_params; i++) params[outer_params + i] = req_sig->params[1u + i];
    out->self = type;
    out->own_depth = outer_depths;
    if (any_subclass) {
        out->self = ty_param(cx, 0, 0, false);
        *ONE_PUSH(arena, &reqs) =
            (GenReq){.kind = GEN_SUPERCLASS, .subject = out->self, .type = tl_shift_params(cx, type, 1)};
    }
    add_shifted(cx, &reqs, outer, first);
    if (!add_own_reqs(cx, &reqs, req_sig, out->self, any_subclass ? NULL : outer, outer_depths)) return false;
    out->sig = NULL;
    if (outer_params + own_params) {
        out->sig = ty_sig(cx, counts, outer_depths + own_depths, params, reqs.items, reqs.count);
        if (!out->sig) return false;
    }
    const Ty **types = ONE_NEW_N(arena, const Ty *, req_sig->param_count);
    uint32_t p = 0;
    for (uint32_t depth = 0; depth < req_sig->depth_count; depth++) {
        for (uint32_t i = 0; i < req_sig->depth_counts[depth]; i++, p++) {
            types[p] = depth ? ty_param(cx, outer_depths + depth - 1u, i, req_sig->params[p].is_pack) : out->self;
        }
    }
    out->subs = ty_substs(cx, req_sig, types, out->sig);
    return out->subs != NULL;
}

static bool subst_shape(OneCx *cx, TlShape *s, const WitnessSig *w) {
    for (uint32_t i = 0; i < s->params.count; i++) {
        s->params.items[i].type = ty_subst(cx, s->params.items[i].type, w->subs, w->sig);
    }
    if (s->result) s->result = ty_subst(cx, s->result, w->subs, w->sig);
    if (s->thrown) s->thrown = ty_subst(cx, s->thrown, w->subs, w->sig);
    if (s->yields) s->yield.type = ty_subst(cx, s->yield.type, w->subs, w->sig);
    s->sig = w->sig;
    return true;
}

/* A setter and a coroutine must bind Self just like the getter for the same storage. */
static const Ty *witness_value(OneCx *cx, const Dcl *d) {
    if (d->kind == DCL_ACCESSOR) return value_of_storage(cx, d->parent);
    if (d->kind != DCL_FUNC) return NULL;
    const Ty *fn = dcl_type(cx, d);
    return ty_is(fn, TY_FUNC) ? fn->as.func.result : NULL;
}

/* A default implementation may use Self where the requirement uses an associated
 * type fixed by the conforming class. Inherited conformances keep that type.
 * Use the class only if substituting a subclass breaks the match. */
static bool needs_conforming_class(OneCx *cx, TlFuncRef f, const DclWitness *witness, const WitnessSig *open) {
    if (!witness->decl || witness->decl->kind != f.decl->kind) return false;
    const Ty *required = witness_value(cx, f.decl);
    if (!ty_known(required) || !(required->flags & TY_HAS_ASSOC)) return false;
    const Ty *value = witness_value(cx, witness->decl);
    if (!ty_known(value)) return false;
    const Ty *expected = ty_subst(cx, required, open->subs, open->sig);
    const Ty *dynamic = tl_subst_witness(cx, value, open->self, open->sig, open->own_depth);
    if (!ty_known(expected) || !ty_known(dynamic) || expected == dynamic) return false;
    const Ty *base = ty_superclass(cx, open->self, open->sig);
    return ty_known(base) && expected == tl_subst_witness(cx, value, base, open->sig, open->own_depth);
}

static const IrSig *sig_of_witness(OneCx *cx, TlFuncRef f) {
    TlShape like, s;
    DclWitness witness;
    if (!f.conf || !dcl_witness(cx, f.conf, f.decl, &witness)) return NULL;
    if (!tl_shape(cx, f.decl, TL_ENTRY_SELF, 0, &like) || !tl_shape(cx, f.decl, TL_ENTRY_SELF, 0, &s) || !like.sig) return NULL;
    WitnessSig w;
    const bool open = witness.is_default && is_open_class(f.conf->type);
    if (!witness_sig(cx, f.conf, open, like.sig, &w)) return NULL;
    if (open && needs_conforming_class(cx, f, &witness, &w) && !witness_sig(cx, f.conf, false, like.sig, &w)) return NULL;
    subst_shape(cx, &s, &w);
    return sig_of_shape(cx, &s, &like);
}

/* For the signature of `base`: the arguments that the superclass has seen from `d`, and the parameters of `d` itself. */
static const Substs *override_substs(OneCx *cx, const Dcl *d, const GenSig *sig, const Dcl *base, const GenSig *base_sig) {
    const Dcl *cls = dcl_nominal(cx, d), *super = dcl_nominal(cx, base);
    const GenSig *cls_sig;
    if (!cls || !super || !dcl_sig(cx, cls, &cls_sig)) return NULL;
    const Ty *t = dcl_self_type(cx, cls);
    while (t && ty_known(t) && ty_decl(t) != super) t = ty_superclass(cx, t, cls_sig);
    if (!t || !ty_known(t)) return NULL;
    uint32_t depths = cls_sig ? cls_sig->depth_count : 0, args = t->as.nominal.arg_count, outside = 0;
    const Ty **types = ONE_NEW_N(cx->arena, const Ty *, base_sig->param_count + 1u);
    uint32_t p = 0;
    for (uint32_t depth = 0; depth < base_sig->depth_count; depth++) {
        if (p < args) outside = depth + 1u;
        for (uint32_t i = 0; i < base_sig->depth_counts[depth]; i++, p++) {
            types[p] = p < args ? t->as.nominal.args[p]
                                : ty_param(cx, depths + depth - outside, i, base_sig->params[p].is_pack);
        }
    }
    return ty_substs(cx, base_sig, types, sig);
}

/* Nil may come from what callers know, even if this init never gives one. */
static const Ty *optional_as(OneCx *cx, const Ty *base, const Ty *derived) {
    return base && derived && ty_wrapped(cx, base) && !ty_wrapped(cx, derived) ? ty_optional(cx, derived) : derived;
}

typedef struct Override {
    TlShape own, like;                 /* of the method itself, and of the one that callers know */
    TlShape seen;                      /* that one as the derived class sees it */
} Override;

/* The superclass supplies the calling conventions. If the entire override fits its slot, callers of the derived method
 * can pass its own types there, including a nil reference. Otherwise the thunk must convert from the superclass types. */
static bool look_at_override(OneCx *cx, TlFuncRef f, Override *o) {
    if (!f.base || !tl_shape(cx, f.decl, TL_ENTRY_SELF, 0, &o->own) || !tl_shape(cx, f.base, TL_ENTRY_SELF, 0, &o->like)) return false;
    const TlShape *s = &o->own, *like = &o->like;
    TlShape *seen = &o->seen;
    uint32_t count = s->params.count;
    if (count != like->params.count || !count) return false;
    bool fits;
    if (!dcl_override_fits(cx, f.decl, f.base, &fits)) return false;
    if (fits) {
        *seen = *s;
        return true;
    }
    WitnessSig w = {.sig = s->sig};
    if (like->sig && !(w.subs = override_substs(cx, f.decl, s->sig, f.base, like->sig))) return false;
    *seen = *like;
    seen->sig = s->sig;
    seen->rep = s->rep;
    seen->params.items = NULL;
    seen->params.count = seen->params.cap = 0;
    for (uint32_t i = 0; i < count; i++) *ONE_PUSH(cx->arena, &seen->params) = like->params.items[i];
    if (w.subs) subst_shape(cx, seen, &w);
    seen->params.items[count - 1u] = s->params.items[count - 1u];
    /* An init, and a method that returns Self, make an object of the derived class. */
    bool own = f.decl->kind == DCL_INIT || (like->result && (like->result->flags & TY_HAS_SELF));
    if (own) seen->result = optional_as(cx, seen->result, s->result);
    return true;
}

static const IrSig *sig_of_override(OneCx *cx, TlFuncRef f) {
    Override o;
    return look_at_override(cx, f, &o) ? sig_of_shape(cx, &o.seen, &o.like) : NULL;
}

static bool count_slots(OneCx *cx, const TlShape *s, const TlShape *like, uint32_t i, uint32_t *count) {
    TlBuild b = {.cx = cx, .ok = true, .out.generics = tl_open_sig(cx, s->sig)};
    tl_add_param(&b, s->params.items[i], pattern_at(like, like ? tl_without_self(cx, like->params.items[i].type) : NULL));
    *count = b.params.count;
    return b.ok;
}

bool tl_override_slots(OneCx *cx, TlFuncRef f, const TlSlotPair **out, uint32_t *count) {
    Override o;
    if (!look_at_override(cx, f, &o)) return false;
    *count = o.own.params.count - 1u;
    TlSlotPair *pairs = ONE_NEW_N(cx->arena, TlSlotPair, *count + 1u);
    for (uint32_t i = 0; i < *count; i++) {
        if (!count_slots(cx, &o.seen, &o.like, i, &pairs[i].given) || !count_slots(cx, &o.own, NULL, i, &pairs[i].taken)) return false;
    }
    *out = pairs;
    return true;
}

/* ---- The questions of tl.h ---- */

static bool is_foreign(OneCx *cx, TlFuncRef f) {
    if (f.foreign || f.entry == TL_ENTRY_OBJC) return true;
    return f.entry == TL_ENTRY_SELF && f.decl && dcl_reach(cx, f.decl) == DCL_C;
}

static const IrSig *work_out(OneCx *cx, TlFuncRef f) {
    if (is_foreign(cx, f)) return tl_foreign_func(cx, f);
    if (f.entry == TL_ENTRY_WITNESS) return sig_of_witness(cx, f);
    if (f.entry == TL_ENTRY_VTABLE_THUNK) return sig_of_override(cx, f);
    TlShape s;
    return tl_shape(cx, f.decl, f.entry, f.index, &s) ? sig_of_shape(cx, &s, NULL) : NULL;
}

const IrSig *tl_sig_of(OneCx *cx, TlFuncRef f) {
    if (!f.decl && f.entry != TL_ENTRY_ASYNC_MAIN) return NULL;
    uint64_t which = (uint64_t)f.index << 8 | (uint64_t)f.entry << 1 | (uint64_t)f.foreign;
    TlKey key = {TL_KEY_FUNC, f.decl, f.conf, f.base, (const void *)(uintptr_t)which};
    bool known;
    const void **place = tl_remember(cx, key, &known);
    if (known) return *place;
    const IrSig *sig = work_out(cx, f);
    *tl_remember(cx, key, &known) = sig;
    return sig;
}

/* ---- Closures ---- */

/* A box is one object, whatever is in it. A captured tuple stays whole. */
static bool capture_slot(OneCx *cx, TtCaptureKind kind, const Ty *type, const GenSig *sig, IrSlotTy *out) {
    const IrSlotTy box = {.ty = ty_builtin(cx, "NativeObject"), .conv = IR_IN_GUARANTEED};
    if (!ty_known(type)) return false;
    if (ty_is(type, TY_PACK_EXPANSION)) type = ty_tuple(cx, &(TyElem){.type = type}, 1);
    TlPattern exact = {NULL, sig, false};
    switch (kind) {
    case TT_CAP_BOX:
    case TT_CAP_WEAK:
        *out = box;
        return true;
    case TT_CAP_UNOWNED: {
        const Ty *ref = ty_ref(cx, TY_REF_UNOWNED, type);
        TlClass k = tl_class(cx, ref, sig);
        *out = k.address_only ? box : (IrSlotTy){.ty = ref, .conv = IR_IN_GUARANTEED};
        return k.known;
    }
    case TT_CAP_UNMANAGED:
        *out = (IrSlotTy){.ty = ty_ref(cx, TY_REF_UNMANAGED, type), .conv = IR_IN_TRIVIAL};
        return true;
    case TT_CAP_METATYPE:
        if (!ty_is(type, TY_METATYPE)) type = ty_metatype(cx, type);
        *out = (IrSlotTy){.ty = tl_lower(cx, type, exact), .conv = IR_IN_TRIVIAL};
        return ty_known(out->ty);
    case TT_CAP_VALUE:
    case TT_CAP_ADDRESS: {
        TlClass k = tl_class_outside(cx, type, sig);
        *out = (IrSlotTy){.ty = tl_lower(cx, type, exact), .conv = param_conv(k, TL_BORROW)};
        if (kind == TT_CAP_ADDRESS) out->conv = IR_INDIRECT_ALIASABLE;
        return k.known && ty_known(out->ty);
    }
    }
    return false;
}

/* The memory of a weak or unowned variable, shared as it is. */
static bool as_stored(OneCx *cx, const TtCapture *c, IrSlotTy *slot) {
    DclStorage st;
    if (!c->inner || c->inner->kind != DCL_VAR) return true;
    if (!dcl_storage(cx, c->inner, &st)) return false;
    if (st.is_ref && !ty_is(slot->ty, TY_REF)) slot->ty = ty_ref(cx, st.ref, slot->ty);
    return true;
}

bool tl_capture(OneCx *cx, uint32_t tt_capture_kind, const Ty *type, IrSlotTy *out) {
    return capture_slot(cx, (TtCaptureKind)tt_capture_kind, type, NULL, out);
}

/* The actor of an @isolated(any) closure is no parameter here, as it is in stock: the body never reads it. It lies in the
 * context, where partial_apply puts it (ir.h, IR_F_ISOLATED_ANY). */
const IrSig *tl_sig_of_body(OneCx *cx, const TtBody *body) {
    if (!ty_known(body->type) || !ty_is(body->type, TY_FUNC)) return NULL;
    if (body->decl && !body->capture_count) return tl_sig_of(cx, (TlFuncRef){.decl = body->decl});
    const TyFunc *f = &body->type->as.func;
    TlBuild b = {.cx = cx, .ok = true};
    b.out.rep = IR_REP_THIN;
    b.out.async = f->async;
    b.out.sendable = f->sendable && !body->decl;
    b.out.generics = tl_open_sig(cx, body->sig);
    TlPattern exact = tl_exact();
    if (f->async && body->iso.kind == DCL_ISO_CALLER) add_caller_iso(&b);
    add_value_params(&b, f, exact);
    add_result(&b, f->result, exact, f->sending_result);
    add_error(&b, f->thrown, exact);
    for (uint32_t i = 0; i < body->capture_count; i++) {
        const TtCapture *c = &body->captures[i];
        IrSlotTy slot;
        if (!capture_slot(cx, c->kind, c->type, body->sig, &slot)) return NULL;
        if (c->kind == TT_CAP_ADDRESS && !as_stored(cx, c, &slot)) return NULL;
        slot.isolated = i == tt_actor_capture(body) && (c->kind == TT_CAP_VALUE || ty_is(slot.ty, TY_REF));
        *ONE_PUSH(cx->arena, &b.params) = slot;
    }
    return tl_finish(&b);
}

const IrSig *tl_sig_applied(OneCx *cx, const IrSig *sig, uint32_t captures) {
    if (captures > sig->param_count) return NULL;
    IrSig out = *sig;
    out.rep = IR_REP_THICK;
    out.generics = NULL;
    out.witness_proto = NULL;
    out.noescape = false;
    out.param_count -= captures;
    return ir_sig(cx, &out);
}

/* ---- Conversions without a thunk ---- */

static bool is_one_reference(OneCx *cx, const Ty *t) {
    const Ty *wrapped = ty_wrapped(cx, t);
    return tl_class(cx, wrapped ? wrapped : t, NULL).single_ref;
}

static bool is_class_metatype(const Ty *t) {
    return ty_is(t, TY_METATYPE) && t->meta == TY_META_THICK && ty_is(t->as.inner, TY_NOMINAL);
}

/* References of all kinds and one Optional around them are one word with nil as zero. */
static bool same_slot(OneCx *cx, const IrSlotTy *a, const IrSlotTy *b) {
    if (a->conv != b->conv) return false;
    if (a->ty == b->ty) return true;
    if (is_class_metatype(a->ty) && is_class_metatype(b->ty)) return true;
    return is_one_reference(cx, a->ty) && is_one_reference(cx, b->ty);
}

static bool same_slots(OneCx *cx, const IrSlotTy *a, uint32_t na, const IrSlotTy *b, uint32_t nb) {
    if (na != nb) return false;
    for (uint32_t i = 0; i < na; i++) if (!same_slot(cx, &a[i], &b[i])) return false;
    return true;
}

/* A function that does not throw leaves the error register of its caller alone, so it can stand for one that does. An
 * async function gives its error to the caller as an argument, so there both must agree. */
static bool same_error(OneCx *cx, const IrSig *a, const IrSig *b) {
    if (a->error && b->error) return same_slot(cx, a->error, b->error);
    if (!a->error && !b->error) return true;
    return !a->error && !b->async && !ir_sig_error_addr(b);
}

bool tl_same_abi(OneCx *cx, const IrSig *a, const IrSig *b) {
    if (a == b) return true;
    if (a->rep != b->rep || a->async != b->async || a->coro != b->coro || a->generics != b->generics) return false;
    if (a->caller_iso != b->caller_iso || a->erased_iso != b->erased_iso || a->foreign != b->foreign) return false;
    return same_slots(cx, a->params, a->param_count, b->params, b->param_count) &&
           same_slots(cx, a->results, a->result_count, b->results, b->result_count) &&
           same_slots(cx, a->yields, a->yield_count, b->yields, b->yield_count) && same_error(cx, a, b);
}
