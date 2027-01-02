/*
 * lw_subscript.c: storage without memory that we may touch. Indexes are evaluated once, when the place is found. Then
 * getter, setter, coroutine or addressor is called, as the declaration and the way to it demand.
 */
#include "lw_foreign.h"
#include "lw_place.h"
#if __has_include("sdk_image.h")
#include "sdk_image.h"
#define LW_HAS_SDK_IMAGE 1
#endif

static bool unknown(LwFn *f, const char *what) {
    return lw_refuse(f, ONE_WHY_UNKNOWN, ONE_CAP_ACCESSORS, f->b.loc, "%s", what);
}
static bool bug(LwFn *f, const char *what) {
    return lw_refuse(f, ONE_WHY_BUG, ONE_CAP_ACCESSORS, f->b.loc, "%s", what);
}

/* ---- Types and lifetimes ---- */

/* From the abstraction `from` to that of `to`. Metatypes only change how they are held. */
bool place_adapt(LwFn *f, LwVal *v, const Ty *formal, TlPattern from, TlPattern to) {
    const Ty *target = lw_lowered(f, formal, to);
    if (!v->v || v->v->ty == target) return true;
    *v = lw_reabstract(f, *v, formal, from, to);
    return v->v && v->v->ty == target ? true : unknown(f, "a value has another abstraction than its place");
}

bool place_outlive_begin(LwFn *f, const Ty *formal, LwWant want, Outlive *o) {
    const Ty *lowered = lw_lowered(f, formal, want.pattern);
    TlClass c = lw_class(f, lowered);
    *o = (Outlive){.want = want, .inner = want, .formal = formal};
    if (!c.known) return unknown(f, "it is not known how a value is held");
    if (want.use != LW_INTO) {
        o->memory = c.address_only ? lw_temp(f, lowered) : NULL;
        o->inner.use = o->memory ? LW_INTO : LW_OWNED;
        o->inner.into = o->memory;
    }
    o->scope = lw_scope(f);
    return true;
}

LwVal place_outlive_end(LwFn *f, const Outlive *o, LwVal v) {
    const bool unwanted = o->want.use == LW_IGNORE && !o->memory && !(v.v && ty_is(v.v->ty, TY_TUPLE));
    IrValue *held = o->memory ? o->memory : unwanted ? NULL : lw_forward(f, v);
    lw_end_read(f, o->scope, o->formal);                     /* an unwanted value is the last one made, so it goes first */
    if (o->want.use == LW_INTO || unwanted) return lw_plain(NULL);
    const LwVal kept = lw_own(f, held);
    return o->want.use == LW_IGNORE ? lw_finish(f, kept, o->want) : kept;
}

/* ---- Accessors that Objective-C or C has ---- */

static bool through_objc(const TtRef *ref) { return ref->dispatch == TT_OBJC || ref->dispatch == TT_OBJC_SUPER; }
/* Or a function of C that a header names a property. */
static bool through_foreign(LwFn *f, const TtRef *ref) { return through_objc(ref) || (ref->decl && lw_is_c_function(f, ref->decl)); }

/* An object, or a class for a class property. A variable that holds the object is only read, also by a setter. */
static bool objc_receiver(LwFn *f, LwPlace *p, LwVal *out) {
    if (p->base) return place_read_value(f, p->base, lw_want(LW_BORROWED), out);
    *out = p->self;
    return true;
}

/* A getter that the object may lack: nil then, and the type of the whole is Optional. */
static bool read_optional(LwFn *f, const TtRef *ref, const LwPlace *p, LwVal self, const Ty *formal, LwWant want, LwVal *out) {
    if (p->arg_count) return lw_refuse(f, ONE_WHY_TODO, ONE_CAP_OBJC_CALLS, f->b.loc, "a subscript that may be missing");
    if (!self.v || ty_is(self.v->ty, TY_METATYPE)) {
        return lw_refuse(f, ONE_WHY_TODO, ONE_CAP_OBJC_CALLS, f->b.loc, "a class property that may be missing");
    }
    if (p->load && p->load->hop.needed) {
        return lw_refuse(f, ONE_WHY_TODO, ONE_CAP_OBJC_CALLS, f->b.loc, "a property of another actor that may be missing");
    }
    return lw_optional_member(f, ref, self, formal, want, out);
}

/* Getter and setter are methods, looked up by their selectors; their values are bridged as those of all methods. A setter
 * gets the new value first, then the index. `value` NULL: the getter. */
static bool call_foreign(LwFn *f, LwPlace *p, const LwVal *value, const Ty *result, LwWant want, LwVal *out) {
    TtRef ref = *p->ref;
    ref.decl = dcl_accessor(f->cx, p->ref->decl, value ? DCL_SET : DCL_GET);
    ref.direct_storage = false;
    if (!ref.decl) return unknown(f, "a property lacks an accessor that its use needs");
    LwVal self;
    if (!objc_receiver(f, p, &self)) return false;
    if (!value && dcl_may_lack(f->cx, p->ref->decl, self.v ? self.v->ty : NULL, f->sig))
        return read_optional(f, &ref, p, self, result, want, out);
    LwVal *args = ONE_NEW_N(f->cx->arena, LwVal, p->arg_count + 2);
    uint32_t count = 0;
    if (value) args[count++] = *value;
    for (uint32_t i = 0; i < p->arg_count; i++) args[count++] = lw_plain(p->args[i].v);
    if (self.v) args[count++] = self;
    const TtLoad *load = p->load;
    const LwForeignCall call = {.ref = &ref, .hop = load ? &load->hop : NULL, .can_throw = load && load->can_throw,
                                .result = result};
    return lw_apply_foreign(f, &call, args, count, want, out);
}

/* ---- One call of an accessor ---- */

typedef struct Call {
    LwFn *f;
    LwPlace *p;
    TtRef ref;                   /* the accessor, reached like the storage */
    const TtBody *local;         /* it is that of a local variable; else NULL */
    const IrSig *sig;            /* with the types of this use */
    const IrSlotTy *slots;       /* its parameters without the caller's isolation */
    uint32_t count, at;
    LwVal *values;
    LwCallee callee;
} Call;

static bool begin_call(LwFn *f, LwPlace *p, DclAcc which, Call *c) {
    *c = (Call){.f = f, .p = p, .ref = *p->ref};
    c->ref.decl = dcl_accessor(f->cx, p->ref->decl, which);
    c->ref.direct_storage = false;
    if (!c->ref.decl) return unknown(f, "a property lacks an accessor that its use needs");
    if (through_objc(&c->ref)) return bug(f, "an accessor of Objective-C is called like one of Swift");
    if (dcl_is_in_code(c->ref.decl) && !(c->local = lw_local_func(f, c->ref.decl))) return false;
    const bool captures = c->local && c->local->capture_count;
    const IrSig *declared = captures ? tl_sig_of_body(f->cx, c->local) : tl_sig_of(f->cx, (TlFuncRef){.decl = c->ref.decl});
    if (declared && c->ref.subs) declared = ir_sig_subst(f->cx, declared, c->ref.subs, f->sig);
    if (!declared) {
        return unknown(f, one_printf(f->cx->arena, "the signature of an accessor is not known, %s",
                                     tl_sig_gap(f->cx, (TlFuncRef){.decl = c->ref.decl})));
    }
    const uint32_t first = declared->caller_iso ? 1u : 0u;
    if (c->local && declared->generics && !c->ref.subs) {
        c->ref.subs = ty_substs_identity(f->cx, declared->generics);      /* it shares the parameters of the code around it */
        declared = ir_sig_subst(f->cx, declared, c->ref.subs, f->sig);
        if (!declared) return unknown(f, "the signature of a local accessor is not known");
    }
    c->sig = declared;
    c->slots = declared->params + first;
    c->count = declared->param_count - first;
    c->values = ONE_NEW_N(f->cx->arena, LwVal, c->count + 1);
    return true;
}

/* ---- Indexes ---- */

/* The indexes for the parameter pack that is argument `index`, as the getter takes them. */
static bool pack_index(LwFn *f, LwPlace *p, const TtCall *call, uint32_t index, LwVal *out) {
    Call c;
    uint32_t before = 0;
    if (!begin_call(f, p, DCL_GET, &c)) return false;
    for (uint32_t i = 0; i < index; i++) before += call->args[i].kind == TT_ARG_PACK;
    for (uint32_t i = 0; i < c.count; i++) {
        if (ty_is(c.slots[i].ty, TY_PACK) && !before--) return lw_pack_arg(f, &call->args[index], &c.slots[i], out);
    }
    return bug(f, "the getter of a subscript has no parameter pack");
}

bool place_indexes(LwFn *f, const TtCall *call, LwPlace *into) {
    const uint32_t n = call->arg_count;
    LwVal *values = ONE_NEW_N(f->cx->arena, LwVal, n + 1);
    const Ty **types = ONE_NEW_N(f->cx->arena, const Ty *, n + 1);
    /* What Objective-C gets is not abstracted, also where a header has type parameters. */
    const bool is_abstract = into->ref->subs && into->ref->dispatch != TT_OBJC && into->ref->dispatch != TT_OBJC_SUPER;
    const TlPattern pattern = is_abstract ? tl_of_decl(f->cx, into->ref->decl) : tl_exact();
    const LwScope before = lw_scope(f);
    for (uint32_t k = 0; k < n; k++) {
        const uint32_t i = call->order ? call->order[k] : k;
        if (i >= n) return bug(f, "the order of the indexes names one that does not exist");
        const TtArg *arg = &call->args[i];
        if (arg->kind == TT_ARG_PACK) {
            types[i] = NULL;
            if (!pack_index(f, into, call, i, &values[i])) return false;
            continue;
        }
        if (!arg->expr || arg->expr->kind == TT_E_INOUT) return bug(f, "an index is missing or inout");
        LwWant want = lw_want(LW_OWNED);
        want.pattern = tl_param(f->cx, pattern, i);
        types[i] = arg->expr->ty;
        if (!lw_expr(f, arg->expr, want, &values[i])) return false;
    }
    into->args = values;
    into->arg_types = types;
    into->arg_count = n;
    into->pattern = tl_result(f->cx, pattern);
    lw_keep_memory(f, before);
    return true;
}

/* ---- The values of a call ---- */

static bool add_value(Call *c, LwVal v, const Ty *formal, TlPattern from, TlPattern to) {
    LwFn *f = c->f;
    if (!place_adapt(f, &v, formal, from, to)) return false;
    const Ty *lowered = lw_lowered(f, formal, to);
    /* `()` has no value and takes no slot, unless a generic declaration has one for it. */
    if (!v.v && c->at < c->count && c->slots[c->at].ty == lowered) { c->values[c->at++] = v; return true; }
    return lw_spread(f, v, lowered, c->slots, c->count, &c->at, c->values);
}

/* A setter takes the indexes for good. If the place is used again it gets copies. */
static bool add_indexes(Call *c, bool gives_away) {
    const LwPlace *p = c->p;
    const TlPattern pattern = p->ref->subs ? tl_of_decl(c->f->cx, p->ref->decl) : tl_exact();
    for (uint32_t i = 0; i < p->arg_count; i++) {
        LwVal v = lw_plain(p->args[i].v);
        if (!p->arg_types[i]) {
            if (gives_away || c->at == c->count || c->slots[c->at].ty != v.v->ty)
                return lw_refuse(c->f, ONE_WHY_TODO, ONE_CAP_PACKS, c->f->b.loc, "a subscript with a parameter pack that is set");
            c->values[c->at++] = v;
            continue;
        }
        if (gives_away) v = p->is_pinned ? lw_copy(c->f, v) : p->args[i];
        const TlPattern param = tl_param(c->f->cx, pattern, i);
        if (!add_value(c, v, p->arg_types[i], param, param)) return false;
    }
    return true;
}

/* Memory that only this function and what it calls can reach: a parameter, or a variable that no closure shares. */
static bool is_ours(const IrValue *addr) {
    while (addr->def && (addr->def->op == IR_BEGIN_ACCESS_OP || addr->def->op == IR_STRUCT_ELEMENT_ADDR_OP ||
                         addr->def->op == IR_TUPLE_ELEMENT_ADDR_OP || addr->def->op == IR_CHECK_NONCOPYABLE_OP ||
                         addr->def->op == IR_MARK_UNINIT_OP)) addr = addr->def->operands[0];
    return !addr->def || addr->def->op == IR_ALLOC_STACK_OP;
}

/* The result borrows from self, and self lies in an object or a global variable, which may change as soon as the access ends.
 * So the result gets a self that nobody else knows. `scope` is from before the access. */
static bool copy_of_shared(Call *c, const IrSlotTy *slot, IrValue *addr, LwScope scope, LwVal *out) {
    LwFn *f = c->f;
    const TlClass is = lw_class(f, addr->ty);
    if (is.address_only || !is.copyable) {
        return lw_refuse(f, ONE_WHY_TODO, ONE_CAP_ACCESSORS, f->b.loc, "a value borrows from memory that others can change, and there is no copy");
    }
    IrValue *own = irb_load(&f->b, addr, is.trivial ? 0 : IR_F_COPY);
    lw_end_scope(f, scope);
    *out = lw_own(f, own);
    if (!ir_conv_is_addr(slot->conv)) return true;
    IrValue *memory = place_operand(f, *out, slot);
    *out = lw_plain(memory);
    return memory != NULL;
}

static bool self_from_place(Call *c, const IrSlotTy *slot, LwVal *out) {
    LwFn *f = c->f;
    LwPlace *base = c->p->base;
    IrValue *addr = NULL;
    const LwScope scope = lw_scope(f);
    if (slot->conv == IR_INDIRECT_INOUT) {
        addr = lw_place_open(f, base, IR_ACCESS_MODIFY);
        *out = lw_plain(addr);
        return addr != NULL;
    }
    if (!place_in_memory(base) || ty_is(base->formal, TY_REF)) return place_read_value(f, base, lw_want(LW_BORROWED), out);
    addr = lw_place_open(f, base, IR_ACCESS_READ);
    if (!addr) return false;
    if (tl_may_not_escape(f->cx, c->p->formal, f->sig) && !is_ours(addr)) return copy_of_shared(c, slot, addr, scope, out);
    *out = lw_plain(addr);
    if (ir_conv_is_addr(slot->conv)) return true;
    if (lw_class(f, addr->ty).trivial) { *out = lw_plain(irb_load(&f->b, addr, IR_F_COPY)); return true; }
    IrValue *borrow = irb_load_borrow(&f->b, addr);
    lw_push_end_borrow(f, borrow);
    *out = lw_plain(borrow);
    return true;
}

/* The tree gives the exact type of self. Only the representation of a metatype can differ, and its name be Self. */
static bool fit_self(Call *c, const IrSlotTy *slot, LwVal *self) {
    IrValue *v = self->v;
    if (!v || v->ty == slot->ty) return v != NULL;
    if (ty_is(v->ty, TY_METATYPE) && ty_is(slot->ty, TY_METATYPE) && c->ref.base) {
        return lw_fit_self(c->f, self, c->ref.base->ty, slot);
    }
    if (!v->is_addr && ty_is_class(c->f->cx, v->ty, c->f->sig) && ty_is_class(c->f->cx, slot->ty, c->f->sig)) {
        /* The place keeps its object through the access, including any writeback. */
        *self = lw_recast(c->f, lw_plain(v), IR_UPCAST_OP, slot->ty);
        return true;
    }
    return bug(c->f, "self has another type than the accessor wants");
}

static bool add_self(Call *c) {
    LwFn *f = c->f;
    LwPlace *p = c->p;
    LwVal self = p->self;
    const bool has_self = p->base || self.v;
    if (c->local && !lw_pass_captures(f, c->local, c->slots, c->count, &c->at, c->values)) return false;
    if (c->at == c->count) return !has_self || bug(f, "an accessor that takes no self is called on something");
    if (c->at + 1 != c->count) return bug(f, "an accessor is called with the wrong number of values");
    const IrSlotTy *slot = &c->slots[c->at];
    if (!has_self) {
        if (!ty_is(slot->ty, TY_METATYPE)) return bug(f, "an accessor is called without its self");
        self = lw_plain(irb_metatype(&f->b, slot->ty));
    } else if (p->base ? !self_from_place(c, slot, &self) : !fit_self(c, slot, &self)) return false;
    c->values[c->at++] = self;
    return true;
}

/* Everything is there: now the function is looked up. */
static bool find_function(Call *c) {
    const bool has_self = c->p->base || c->p->self.v;
    return lw_callee(c->f, &c->ref, has_self ? c->values[c->count - 1].v : NULL, &c->callee);
}

static bool apply(Call *c, const Ty *formal, LwWant want, LwVal *out) {
    const TtLoad *load = c->p->load;
    return find_function(c) && lw_apply_member(c->f, &c->ref, &c->callee, c->values, c->count,
                                               load ? &load->hop : NULL, load && load->can_throw, formal, want, out);
}

/* ---- Coroutines ---- */

static void run_end_apply(LwFn *f, void *data, bool on_error) {
    IrValue *token = data;
    irb_inst(&f->b, on_error ? IR_ABORT_APPLY_OP : IR_END_APPLY_OP, &token, 1, &(IrAttrs){0}, NULL, 0);
}

IrValue *place_operand(LwFn *f, LwVal v, const IrSlotTy *slot) {
    if (!v.v) return irb_tuple(&f->b, slot->ty, NULL, 0);
    if (v.v->ty != slot->ty) { bug(f, "a value has another type than a coroutine wants"); return NULL; }
    if (slot->conv == IR_IN_OWNED) return lw_forward(f, v);
    if (!ir_conv_is_addr(slot->conv)) return lw_borrowed(f, v);
    if (v.v->is_addr) return v.v;
    if (slot->conv == IR_INDIRECT_IN_GUARANTEED && v.v->own == IR_GUARANTEED &&
        (!v.cleanup.index || (v.v->def && v.v->def->op == IR_LOAD_BORROW_OP))) {
        IrValue *memory = lw_temp(f, slot->ty);
        IrValue *ops[2] = {v.v, memory};
        IrValue *lent = irb_inst(&f->b, IR_STORE_BORROW_OP, ops, 2, NULL, NULL, 0)->results[0];
        lw_push_end_borrow(f, lent);
        return lent;
    }
    IrValue *memory = lw_temp(f, slot->ty);
    lw_put(f, v, memory);
    lw_push_destroy_addr(f, memory);
    return memory;
}

/* What it lends stays valid until the scope ends; there the coroutine goes on. On a way out it takes its own way out. */
static IrValue *const *begin_coroutine(LwFn *f, LwPlace *p, DclAcc which, Call *c) {
    if (!begin_call(f, p, which, c) || !add_indexes(c, false) || !add_self(c) || !find_function(c)) return NULL;
    if (c->sig->coro == IR_CORO_NONE) { bug(f, "an accessor that lends is no coroutine"); return NULL; }
    if (c->count != c->sig->param_count) { bug(f, "a coroutine wants the isolation of its caller"); return NULL; }
    IrValue **ops = ONE_NEW_N(f->cx->arena, IrValue *, c->count + 1);
    ops[0] = c->callee.func;
    for (uint32_t i = 0; i < c->count; i++) {
        ops[i + 1] = place_operand(f, c->values[i], &c->slots[i]);
        if (!ops[i + 1]) return NULL;
    }
    const IrAttrs at = {.subs = c->callee.subs};
    const IrInst *i = irb_inst(&f->b, IR_BEGIN_APPLY_OP, ops, c->count + 1, &at, NULL, 0);
    lw_push_cleanup(f, run_end_apply, i->results[c->sig->yield_count]);
    return i->results;
}

static bool read_lent(LwFn *f, LwPlace *p, const Ty *formal, LwWant want, LwVal *out) {
    Call c;
    IrValue *const *lent = begin_coroutine(f, p, DCL_READ, &c);
    if (!lent) return false;
    const uint32_t n = c.sig->yield_count;
    LwVal *parts = ONE_NEW_N(f->cx->arena, LwVal, n + 1);
    for (uint32_t i = 0; i < n; i++) parts[i] = lw_plain(lent[i]);
    uint32_t at = 0;
    if (!lw_gather(f, parts, lw_lowered(f, formal, p->pattern), c.sig->yields, n, &at, out) || at != n) {
        return unknown(f, "what a coroutine lends does not fit the type of the property");
    }
    if (out->v && out->v->ty != lw_lowered(f, formal, want.pattern)) *out = lw_copy(f, *out);
    if (!place_adapt(f, out, formal, p->pattern, want.pattern)) return false;
    *out = lw_finish(f, *out, want);
    return true;
}

static IrValue *modify_lent(LwFn *f, LwPlace *p) {
    Call c;
    IrValue *const *lent = begin_coroutine(f, p, DCL_MODIFY, &c);
    if (!lent) return NULL;
    if (c.sig->yield_count != 1 || !lent[0]->is_addr) { bug(f, "a coroutine lends no place"); return NULL; }
    return lent[0];
}

/* ---- Addressors: they give a pointer to the memory, which nobody guards ---- */

static IrValue *pointed_to(LwFn *f, LwPlace *p, DclAcc which) {
    Call c;
    LwVal pointer;
    if (!begin_call(f, p, which, &c) || !add_indexes(&c, false) || !add_self(&c)) return NULL;
    const Ty *type = c.sig->result_count == 1 ? c.sig->results[0].ty : NULL;
    DclList fields;
    if (!type || !ty_decl(type) || !dcl_fields(f->cx, ty_decl(type), &fields) || fields.count != 1) {
        unknown(f, "the result of an addressor is no pointer that is known");
        return NULL;
    }
    if (!apply(&c, type, lw_want(LW_OWNED), &pointer)) return NULL;
    IrValue *raw = irb_field(&f->b, pointer.v, fields.items[0]);
    const Ty *held = lw_lowered(f, place_value_type(p->formal), p->pattern);
    return irb_inst(&f->b, IR_POINTER_TO_ADDRESS_OP, &raw, 1, &(IrAttrs){.ty = held}, NULL, 0)->results[0];
}

static LwPlace *place_at(LwFn *f, const LwPlace *p, IrValue *addr) {
    LwPlace *memory = addr ? lw_place_of_addr(f, addr, place_value_type(p->formal)) : NULL;
    if (memory) memory->pattern = p->pattern;
    return memory;
}

/* ---- Which accessor ---- */

/* From outside a resilient type, or through a table or `super`, only its entry points may be used, never what stands
 * behind them. */
static bool only_entry_points(LwFn *f, const LwPlace *p) {
    const Dcl *d = p->ref->decl;
    if (p->by_entry || p->ref->dispatch != TT_DIRECT) return true;
    if (d->file != UINT32_MAX) return false;
    const Dcl *type = dcl_nominal(f->cx, d);
    return !type || (d->flags & DCL_F_STATIC) || (type->flags & DCL_F_RESILIENT);
}

static DclAcc first_of(uint32_t set, const DclAcc *order, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) if (set & PLACE_ACC(order[i])) return order[i];
    return DCL_ACC_COUNT;
}

static IrValue *call_direct_addr(LwFn *f, LwPlace *p, DclAcc which, Call *c) {
    if (!begin_call(f, p, which, c) || !add_indexes(c, false) || !add_self(c) || !find_function(c)) return NULL;
    if (c->sig->result_count != 1 || !ir_conv_is_direct_addr(c->sig->results[0].conv)) {
        bug(f, "an accessor that returns an address does not return one");
        return NULL;
    }
    IrValue **ops = ONE_NEW_N(f->cx->arena, IrValue *, c->count + 1);
    ops[0] = c->callee.func;
    for (uint32_t i = 0; i < c->count; i++) {
        ops[i + 1] = place_operand(f, c->values[i], &c->slots[i]);
        if (!ops[i + 1]) return NULL;
    }
    const IrAttrs at = {.subs = c->callee.subs};
    return irb_inst(&f->b, IR_APPLY_OP, ops, c->count + 1, &at, NULL, 0)->results[0];
}

static DclAcc reader(LwFn *f, const LwPlace *p) {
    static const DclAcc own[] = {DCL_GET, DCL_BORROW, DCL_ADDRESS, DCL_READ},
                        entry[] = {DCL_GET, DCL_BORROW, DCL_READ};
    const DclAcc written = only_entry_points(f, p) ? DCL_ACC_COUNT : first_of(p->storage.written, own, 4);
    return written != DCL_ACC_COUNT ? written : first_of(p->storage.entry_points, entry, 3);
}

static DclAcc writer(LwFn *f, const LwPlace *p) {
    static const DclAcc own[] = {DCL_SET, DCL_MUTATE, DCL_MODIFY, DCL_MUT_ADDRESS},
                        entry[] = {DCL_SET, DCL_MUTATE, DCL_MODIFY};
    const DclAcc written = only_entry_points(f, p) ? DCL_ACC_COUNT : first_of(p->storage.written, own, 4);
    return written != DCL_ACC_COUNT ? written : first_of(p->storage.entry_points, entry, 3);
}

/* didSet that does not look at the old value, and no willSet: the change can be made in the memory itself. */
bool place_observed_in_place(LwFn *f, const Dcl *storage, const DclStorage *st, bool *out) {
    const DclParam *params;
    uint32_t count = 0;
    *out = false;
    if (!(st->written & PLACE_ACC(DCL_DID_SET)) || (st->written & PLACE_ACC(DCL_WILL_SET))) return true;
    const Dcl *did_set = dcl_accessor(f->cx, storage, DCL_DID_SET);
    if (!did_set || !dcl_params(f->cx, did_set, &params, &count)) return unknown(f, "it is not known whether didSet uses the old value");
    *out = count == 0;
    return true;
}

/* DCL_ACC_COUNT: no accessor lends the place; a getter and a setter with memory of our own between them do. */
static bool changer(LwFn *f, const LwPlace *p, DclAcc *out) {
    static const DclAcc own[] = {DCL_MUTATE, DCL_MODIFY, DCL_MUT_ADDRESS}, entry[] = {DCL_MUTATE, DCL_MODIFY};
    bool in_place;
    *out = DCL_ACC_COUNT;
    if (through_foreign(f, p->ref)) return true;
    if (only_entry_points(f, p)) { *out = first_of(p->storage.entry_points, entry, 2); return true; }
    *out = first_of(p->storage.written, own, 3);
    if (*out != DCL_ACC_COUNT) return true;
    if (!place_observed_in_place(f, p->ref->decl, &p->storage, &in_place)) return false;
    if (in_place && dcl_accessor(f->cx, p->ref->decl, DCL_MODIFY)) *out = DCL_MODIFY;     /* a private one has none */
    return true;
}

/* ---- Reading, writing and lending through accessors ---- */

/* A non-bitfield C union member (or a promoted anonymous union member inside a C struct) shares storage;
 * Swift reinterprets the bytes at the field's byte offset directly instead of calling an accessor symbol. */
static bool is_c_union_field(LwFn *f, const TtRef *ref, uint32_t *offset_out) {
#ifdef LW_HAS_SDK_IMAGE
    const Dcl *d = ref ? ref->decl : NULL;
    if (!d || d->kind != DCL_VAR || !d->parent || d->parent->kind == DCL_MODULE || (d->flags & DCL_F_STATIC)) return false;
    const struct SdkForeign *field = dcl_foreign(f->cx, d);
    const struct SdkForeign *parent = dcl_foreign(f->cx, d->parent);
    if (!field || !parent || field->kind != SDK_FOREIGN_FIELD || (field->flags & SDK_FOREIGN_BITFIELD)) return false;
    if (parent->kind == SDK_FOREIGN_UNION && field->offset == 0) {
        if (offset_out) *offset_out = 0;
        return true;
    }
    if (parent->kind == SDK_FOREIGN_STRUCT) {
        if (offset_out) *offset_out = field->offset;
        return true;
    }
    return false;
#else
    (void)f;
    (void)ref;
    (void)offset_out;
    return false;
#endif
}

static IrValue *union_field_addr(LwFn *f, IrValue *base_addr, uint32_t offset, const Ty *target) {
    if (!offset) return irb_cast(&f->b, IR_UNCHECKED_ADDR_CAST_OP, base_addr, target);
    IrValue *raw = irb_inst(&f->b, IR_ADDRESS_TO_POINTER_OP, &base_addr, 1, NULL, NULL, 0)->results[0];
    IrValue *at_args[2] = {raw, irb_int(&f->b, ty_builtin(f->cx, "Word"), (int64_t)offset)};
    IrValue *at = irb_inst(&f->b, IR_INDEX_RAW_POINTER_OP, at_args, 2, NULL, NULL, 0)->results[0];
    return irb_inst(&f->b, IR_POINTER_TO_ADDRESS_OP, &at, 1, &(IrAttrs){.ty = target}, NULL, 0)->results[0];
}

#ifdef LW_HAS_SDK_IMAGE
static const SdkForeign *bit_field(LwFn *f, const LwPlace *p) {
    const Dcl *d = p->ref ? p->ref->decl : NULL;
    if (!d || d->kind != DCL_VAR || !d->parent || (d->flags & DCL_F_STATIC)) return NULL;
    const SdkForeign *field = dcl_foreign(f->cx, d);
    return field && field->kind == SDK_FOREIGN_FIELD && (field->flags & SDK_FOREIGN_BITFIELD) ? field : NULL;
}

static IrValue *bit_op(LwFn *f, const char *op, IrValue *a, IrValue *b) {
    const StrView width = a->ty->as.builtin;
    const char *name = one_printf(f->cx->arena, "%s_%.*s", op, (int)width.len, width.ptr);
    return irb_builtin(&f->b, name, NULL, a->ty, (IrValue *[]){a, b}, 2);
}

static IrValue *bit_shift(LwFn *f, const char *op, IrValue *value, uint32_t count) {
    return count ? bit_op(f, op, value, irb_int(&f->b, value->ty, count)) : value;
}

/* C bit-fields have no address of their own. Use the enclosing integer
 * storage unit on little-endian targets, preserving the adjacent fields.
 * A modify access uses the ordinary getter/temporary/setter writeback. */
static bool access_bits(LwFn *f, LwPlace *p, const SdkForeign *field, const Ty *formal,
                        LwVal *write, LwWant want, LwVal *out) {
    const SdkForeign *parent = dcl_foreign(f->cx, p->ref->decl->parent);
    const Ty *type = lw_lowered(f, formal, write ? p->pattern : want.pattern);
    const Dcl *d = ty_decl(type);
    if (!d) return unknown(f, "the value type of a C bit-field");
    const bool sign = dcl_is_known(f->cx, d, DCL_K_INT) || dcl_is_known(f->cx, d, DCL_K_INT8) ||
                      dcl_is_known(f->cx, d, DCL_K_INT16) || dcl_is_known(f->cx, d, DCL_K_INT32) ||
                      dcl_is_known(f->cx, d, DCL_K_INT64);
    if (!sign && !dcl_is_known(f->cx, d, DCL_K_UINT) && !dcl_is_known(f->cx, d, DCL_K_UINT8) &&
        !dcl_is_known(f->cx, d, DCL_K_UINT16) && !dcl_is_known(f->cx, d, DCL_K_UINT32) &&
        !dcl_is_known(f->cx, d, DCL_K_UINT64)) return unknown(f, "a non-integer C bit-field");
    const Ty *core = lw_core_type(f, type);
    const uint32_t width = field->size * 8u;
    if (!parent || (parent->kind != SDK_FOREIGN_STRUCT && parent->kind != SDK_FOREIGN_UNION) ||
        !core || !field->size || field->size > 8 || !field->bits || field->bits > width ||
        core != ty_builtin(f->cx, one_printf(f->cx->arena, "Int%u", width)))
        return unknown(f, "the integer storage of a C bit-field");
    const uint32_t shift = field->offset % width, offset = field->offset / width * field->size;
    if (shift + field->bits > width || parent->align < field->size || offset + field->size > parent->size)
        return unknown(f, "a C bit-field outside its aligned storage unit");

    IrValue *base = p->base ? lw_place_open(f, p->base, write ? IR_ACCESS_MODIFY : IR_ACCESS_READ) : p->self.v;
    if (!base) return false;
    if (!base->is_addr) {
        if (write || !lw_class(f, base->ty).trivial) return unknown(f, "a C bit-field without addressable storage");
        IrValue *temp = lw_temp(f, base->ty);
        irb_store(&f->b, base, temp, IR_F_INIT);
        base = temp;
    }
    IrValue *addr = union_field_addr(f, base, offset, core);
    IrValue *word = irb_load(&f->b, addr, IR_F_COPY);
    if (!write) {
        const uint32_t extra = width - field->bits;
        IrValue *high = bit_shift(f, "shl", word, extra - shift);
        IrValue *value = bit_shift(f, sign ? "ashr" : "lshr", high, extra);
        IrValue *wrapped = lw_wrap_core(f, type, value);
        if (!wrapped) return false;
        *out = lw_finish(f, lw_plain(wrapped), want);
        return true;
    }
    /* Integer literals are signed at the width of the storage unit. */
    const uint64_t mask = (shift + field->bits == width ? UINT64_MAX : UINT64_MAX >> (64u - field->bits)) << shift;
    IrValue *raw = irb_cast(&f->b, IR_UNCHECKED_BITCAST_OP, lw_forward(f, *write), core);
    IrValue *part = bit_op(f, "and", bit_shift(f, "shl", raw, shift), irb_int(&f->b, core, (int64_t)mask));
    IrValue *kept = bit_op(f, "and", word, irb_int(&f->b, core, (int64_t)~mask));
    irb_store(&f->b, bit_op(f, "or", kept, part), addr, IR_F_ASSIGN);
    return true;
}
#endif

static bool read_union_field(LwFn *f, LwPlace *p, uint32_t offset, const Ty *formal, LwWant want, LwVal *out) {
    const Ty *target = lw_lowered(f, formal, want.pattern);
    if (!ty_known(target) || !lw_class(f, target).trivial) {
        return unknown(f, "a non-trivial field of a C union");
    }
    if (p->base && place_in_memory(p->base)) {
        IrValue *base_addr = lw_place_open(f, p->base, IR_ACCESS_READ);
        if (!base_addr) return false;
        IrValue *field_addr = union_field_addr(f, base_addr, offset, target);
        LwPlace *memory = lw_place_of_addr(f, field_addr, formal);
        if (memory) memory->pattern = want.pattern;
        return memory && place_read_value(f, memory, want, out);
    }
    LwVal base = p->self;
    if (p->base && !place_read_value(f, p->base, lw_want(LW_BORROWED), &base)) return false;
    if (!base.v) return bug(f, "a field of a C union is read without a value");
    if (base.v->is_addr) {
        IrValue *field_addr = union_field_addr(f, base.v, offset, target);
        LwPlace *memory = lw_place_of_addr(f, field_addr, formal);
        if (memory) memory->pattern = want.pattern;
        return memory && place_read_value(f, memory, want, out);
    }
    if (!lw_class(f, base.v->ty).trivial) return unknown(f, "a non-trivial C union");
    if (!offset) {
        *out = lw_finish(f, lw_plain(irb_cast(&f->b, IR_UNCHECKED_BITCAST_OP, base.v, target)), want);
        return true;
    }
    IrValue *tmp = lw_temp(f, base.v->ty);
    irb_store(&f->b, base.v, tmp, IR_F_INIT);
    IrValue *field_addr = union_field_addr(f, tmp, offset, target);
    LwPlace *memory = lw_place_of_addr(f, field_addr, formal);
    if (memory) memory->pattern = want.pattern;
    return memory && place_read_value(f, memory, want, out);
}

static bool write_union_field(LwFn *f, LwPlace *p, uint32_t offset, const Ty *formal, LwVal value) {
    const Ty *target = lw_lowered(f, formal, p->pattern);
    if (!ty_known(target) || !lw_class(f, target).trivial) {
        return unknown(f, "a non-trivial field of a C union");
    }
    if (!p->base) return bug(f, "a field of a C union is set without a base");
    IrValue *base_addr = lw_place_open(f, p->base, IR_ACCESS_MODIFY);
    if (!base_addr) return false;
    IrValue *field_addr = union_field_addr(f, base_addr, offset, target);
    LwPlace *memory = lw_place_of_addr(f, field_addr, formal);
    if (memory) memory->pattern = p->pattern;
    return memory && lw_place_write(f, memory, value);
}

/* Observers do not care about reads; for other modules they are a secret of this one. */
static bool reads_storage(LwFn *f, const LwPlace *p) {
    const Dcl *d = p->ref->decl;
    return p->storage.stored && p->storage.observed && d->file != UINT32_MAX && !(d->flags & DCL_F_OVERRIDE) &&
           !only_entry_points(f, p);
}

static bool get(LwFn *f, LwPlace *p, const Ty *formal, LwWant want, LwVal *out) {
    Call c;
    uint32_t union_off = 0;
    if (p->memory) return place_read_value(f, p->memory, want, out);
#ifdef LW_HAS_SDK_IMAGE
    const SdkForeign *field = bit_field(f, p);
    if (field) return access_bits(f, p, field, formal, NULL, want, out);
#endif
    if (is_c_union_field(f, p->ref, &union_off)) return read_union_field(f, p, union_off, formal, want, out);
    if (through_foreign(f, p->ref)) return call_foreign(f, p, NULL, formal, want, out);
    if (reads_storage(f, p)) {
        LwPlace *memory = place_of_storage(f, p->ref->decl, p->formal, p->base, p->self);
        return memory && place_read_value(f, memory, want, out);
    }
    switch (reader(f, p)) {
    case DCL_READ: return read_lent(f, p, formal, want, out);
    case DCL_BORROW: {
        if (!begin_call(f, p, DCL_BORROW, &c)) return false;
        if (c.sig->result_count == 1 && ir_conv_is_direct_addr(c.sig->results[0].conv)) {
            LwPlace *memory = place_at(f, p, call_direct_addr(f, p, DCL_BORROW, &c));
            return memory && place_read_value(f, memory, want, out);
        }
        return add_indexes(&c, false) && add_self(&c) && apply(&c, formal, want, out);
    }
    case DCL_ADDRESS: {
        LwPlace *memory = place_at(f, p, pointed_to(f, p, DCL_ADDRESS));
        return memory && place_read_value(f, memory, want, out);
    }
    case DCL_GET: break;
    default: return unknown(f, "it is not known how a property is read");
    }
    return begin_call(f, p, DCL_GET, &c) && add_indexes(&c, false) && add_self(&c) && apply(&c, formal, want, out);
}

bool place_get(LwFn *f, LwPlace *p, LwWant want, LwVal *out) {
    const Ty *formal = place_value_type(p->formal);
    /* End the yielding access in the caller's scope. Materializing a noncopyable
     * result in a temporary would require taking it from the coroutine. */
    if ((want.use == LW_BORROWED || want.use == LW_ANY) && !p->memory && !is_c_union_field(f, p->ref, NULL) &&
        !through_foreign(f, p->ref) && !reads_storage(f, p)) {
        const DclAcc which = reader(f, p);
        if (which == DCL_ADDRESS || which == DCL_BORROW || which == DCL_READ) {
            const TlClass c = lw_class(f, lw_lowered(f, formal, want.pattern));
            if (c.known && !c.copyable) return get(f, p, formal, want, out);
        }
    }
    Outlive o;
    if (!place_outlive_begin(f, formal, want, &o) || !get(f, p, formal, o.inner, out)) return false;
    *out = place_outlive_end(f, &o, *out);
    return true;
}

/* In an init it depends on the path whether the init accessor runs or the setter: the initialization pass decides. */
static bool assign_or_init(LwFn *f, LwPlace *p, LwVal value) {
    if (!one_use(f->cx, ONE_LOWER, ONE_CAP_WRAPPERS, p->loc)) return false;
    const Dcl *init = dcl_accessor(f->cx, p->ref->decl, DCL_INIT_ACC), *set = dcl_accessor(f->cx, p->ref->decl, DCL_SET);
    if (!init) return unknown(f, "an init accessor is not known");
    if (!place_adapt(f, &value, p->formal, tl_exact(), p->pattern)) return false;
    IrAttrs at = {.decl = p->ref->decl, .subs = p->ref->subs, .func = lw_func(f, (TlFuncRef){.decl = init})};
    if (set) at.func2 = lw_func(f, (TlFuncRef){.decl = set});
    if (!at.func || (set && !at.func2)) return false;
    IrValue *self = p->base ? lw_place_open(f, p->base, IR_ACCESS_MODIFY) : p->self.v;
    if (!self) return false;
    IrValue *v = lw_forward(f, value);
    IrValue *const both[2] = {v ? v : irb_tuple(&f->b, ty_void(f->cx), NULL, 0), self};
    irb_inst(&f->b, IR_ASSIGN_OR_INIT_OP, both, 2, &at, NULL, 0);
    return true;
}

static bool set(LwFn *f, LwPlace *p, LwVal value) {
    const Ty *formal = place_value_type(p->formal);
    LwPlace *memory;
    LwVal nothing;
    Call c;
    uint32_t union_off = 0;
    if (p->memory) return place_set_observed(f, p, value);
    if (p->may_init) return assign_or_init(f, p, value);
#ifdef LW_HAS_SDK_IMAGE
    const SdkForeign *field = bit_field(f, p);
    if (field) return access_bits(f, p, field, formal, &value, lw_want(LW_IGNORE), NULL);
#endif
    if (is_c_union_field(f, p->ref, &union_off)) return write_union_field(f, p, union_off, formal, value);
    if (through_foreign(f, p->ref)) return call_foreign(f, p, &value, ty_void(f->cx), lw_want(LW_IGNORE), &nothing);
    switch (writer(f, p)) {
    case DCL_MUTATE: case DCL_MODIFY: case DCL_MUT_ADDRESS:
        if (!place_adapt(f, &value, formal, tl_exact(), p->pattern)) return false;
        {
            DclAcc w = writer(f, p);
            IrValue *addr = w == DCL_MUTATE ? call_direct_addr(f, p, DCL_MUTATE, &c)
                          : w == DCL_MODIFY ? modify_lent(f, p)
                          : pointed_to(f, p, DCL_MUT_ADDRESS);
            memory = place_at(f, p, addr);
        }
        return memory && lw_place_write(f, memory, value);
    case DCL_SET: break;
    default: return unknown(f, "it is not known how a property is set");
    }
    return begin_call(f, p, DCL_SET, &c) && add_value(&c, value, formal, tl_exact(), p->pattern) &&
           add_indexes(&c, true) && add_self(&c) && apply(&c, ty_void(f->cx), lw_want(LW_IGNORE), &nothing);
}

bool place_set(LwFn *f, LwPlace *p, LwVal value) {
    LwScope scope = lw_scope(f);
    if (!set(f, p, value)) return false;
    lw_end_scope(f, scope);
    return true;
}

/* NULL without a refusal: nobody lends it. */
IrValue *place_modify(LwFn *f, LwPlace *p) {
    DclAcc how;
    if (p->memory) return NULL;
    uint32_t union_off = 0;
#ifdef LW_HAS_SDK_IMAGE
    if (bit_field(f, p)) return NULL;
#endif
    if (is_c_union_field(f, p->ref, &union_off)) {
        const Ty *target = lw_lowered(f, place_value_type(p->formal), p->pattern);
        if (!p->base || !place_in_memory(p->base) || !ty_known(target) || !lw_class(f, target).trivial) return NULL;
        IrValue *base_addr = lw_place_open(f, p->base, IR_ACCESS_MODIFY);
        return base_addr ? union_field_addr(f, base_addr, union_off, target) : NULL;
    }
    if (!changer(f, p, &how) || how == DCL_ACC_COUNT) return NULL;
    const Ty *formal = place_value_type(p->formal);
    if (lw_lowered(f, formal, p->pattern) != lw_type(f, formal)) {
        const uint32_t both = PLACE_ACC(DCL_GET) | PLACE_ACC(DCL_SET);
        if ((p->storage.entry_points & both) != both) unknown(f, "a function in a generic property is changed in place");
        return NULL;
    }
    if (how == DCL_MUTATE) {
        Call c;
        return call_direct_addr(f, p, DCL_MUTATE, &c);
    }
    return how == DCL_MODIFY ? modify_lent(f, p) : pointed_to(f, p, DCL_MUT_ADDRESS);
}

IrValue *place_return_addr(LwFn *f, LwPlace *p, bool mutate) {
    if (!p) return NULL;
    for (LwPlace *cur = p; cur; cur = cur->base) cur->is_bare = true;
    if (place_in_memory(p)) return place_address(f, p, mutate ? IR_ACCESS_MODIFY : IR_ACCESS_READ);
    if (p->kind == PLACE_ACCESSOR) {
        if (reads_storage(f, p)) {
            LwPlace *memory = place_of_storage(f, p->ref->decl, p->formal, p->base, p->self);
            return memory ? place_return_addr(f, memory, mutate) : NULL;
        }
        Call c;
        DclAcc which = mutate ? writer(f, p) : reader(f, p);
        if (which == DCL_MUTATE || which == DCL_BORROW) return call_direct_addr(f, p, which, &c);
        if (which == DCL_ADDRESS || which == DCL_MUT_ADDRESS) return pointed_to(f, p, which);
    }
    return NULL;
}

bool place_call_observer(LwFn *f, LwPlace *p, DclAcc which, LwVal value) {
    const Ty *formal = place_value_type(p->formal);
    LwScope scope = lw_scope(f);
    LwVal nothing;
    Call c;
    if (!begin_call(f, p, which, &c)) return false;
    if (value.v && !add_value(&c, lw_plain(value.v), formal, tl_exact(), p->pattern)) return false;
    if (!add_self(&c) || !apply(&c, ty_void(f->cx), lw_want(LW_IGNORE), &nothing)) return false;
    lw_end_scope(f, scope);
    return true;
}
