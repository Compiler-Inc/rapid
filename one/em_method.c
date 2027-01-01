#include "em_internal.h"

/* A requirement is identified by its declaration. The conformance
 * descriptor occupies word zero. Every entry, including a base table
 * and an associated type accessor, contributes to the slot number. */
static bool witness_slot(OneCx *cx, const Dcl *proto, const Dcl *method, int64_t *offset) {
    const DclReq *items;
    uint32_t count;
    if (!dcl_requirements(cx, proto, &items, &count)) return false;
    for (uint32_t i = 0; i < count; ++i) {
        if (items[i].kind != DCL_REQ_FUNC || items[i].decl != method) continue;
        *offset = ((int64_t)i + 1) * 8;
        return true;
    }
    return false;
}

/* The calling convention stays the same when the layout belongs to
 * another module. Ask for its exported dispatch entry; an async one is
 * called through its record, as every async function. */
static bool dispatch_entry(EmFn *e, const IrInst *i, const Dcl *method, bool allocating) {
    SymLink link;
    TlFuncRef ref = {.decl = method, .entry = TL_ENTRY_DISPATCH};
    if (!sym_link(e->cx, ref, &link))
        return em_refuse(e, ONE_WHY_UNKNOWN, ONE_CAP_LIBRARY, i, "unavailable dispatch entry");
    const char *symbol = rq_dispatch_thunk(e->cx, method, allocating, i->loc);
    if (!symbol) return false;
    if (i->at.sig->async && !(symbol = sym_async_pointer(e->cx, symbol))) return false;
    em_symbol(e, 9, symbol, link.defined_here);
    em_put(e, 9, i->results[0]);
    return em_ok(e);
}

bool em_op_witness_method(EmFn *e, const IrInst *i) {
    const IrSig *sig = i->at.sig;
    const Conf *conf = i->at.conf_count == 1 && i->at.confs ? i->at.confs[0] : NULL;
    const Dcl *proto = conf ? conf->proto : NULL;
    if (!sig || sig->rep != IR_REP_WITNESS || !proto || proto->kind != DCL_PROTOCOL ||
        sig->witness_proto != proto || !i->at.decl || !i->at.ty || conf->type != i->at.ty)
        return em_refuse(e, ONE_WHY_BUG, ONE_CAP_PROTOCOLS, i, "inconsistent witness method");
    if (!one_use(e->cx, ONE_EMIT, ONE_CAP_PROTOCOLS, i->loc)) return false;
    if (proto->flags & (DCL_F_OBJC | DCL_F_MARKER))
        return em_refuse(e, ONE_WHY_UNSUPPORTED, ONE_CAP_PROTOCOLS, i, "no fixed native witness table");
    if (proto->flags & DCL_F_RESILIENT) return dispatch_entry(e, i, i->at.decl, i->at.decl->kind == DCL_INIT);
    int64_t offset;
    if (!witness_slot(e->cx, proto, i->at.decl, &offset))
        return em_refuse(e, ONE_WHY_UNKNOWN, ONE_CAP_PROTOCOLS, i, "unknown method requirement");
    AbiArg table = {.kind = ABI_ARG_WITNESS, .type = conf->type, .conf = conf};
    if (!em_generic_argument(e, 9, &table)) return false;
    em_load(e, 9, (EmMem){9, offset}, 8);
    em_put(e, 9, i->results[0]);
    return em_ok(e);
}

/* An override can introduce a new slot if its abstraction changes.
 * Otherwise use the descriptor of the original declaration. */
static const Dcl *introducer(OneCx *cx, const Dcl *method, bool allocating, const Dcl **owner) {
    ONE_VEC(const Dcl *) seen = {0};
    while (method) {
        const Dcl *cls = dcl_nominal(cx, method);
        if (!cls || (cls->kind != DCL_CLASS && cls->kind != DCL_ACTOR)) return NULL;
        *owner = cls;
        uint32_t flags = method->flags;
        if (method->kind == DCL_ACCESSOR && method->parent) flags |= method->parent->flags;
        if (flags & DCL_F_DYNAMIC) return NULL;
        if (!(flags & DCL_F_OVERRIDE)) return flags & DCL_F_FINAL ? NULL : method;
        const DclSlot *slots;
        uint32_t count;
        if (!dcl_vtable(cx, cls, &slots, &count)) return NULL;
        for (uint32_t j = 0; j < count; ++j) {
            const DclSlot *slot = slots + j;
            if (slot->func != method || slot->allocating != allocating) continue;
            if (slot->removed) return NULL;
            if (slot->new_slot) return method;
        }
        for (uint32_t j = 0; j < seen.count; ++j)
            if (seen.items[j] == method) return NULL;
        *ONE_PUSH(cx->scratch, &seen) = method;
        if (!dcl_overridden(cx, method, &method)) return NULL;
    }
    return NULL;
}

typedef struct {
    const AbiSpot *source;
    int64_t offset;
    const RtDecl *owner;
    const RtClassMembers *layout;
    bool instance;
} DispatchSlot;

static bool resolve_class_vtable_slot(EmModule *em, const Dcl *cls, const Dcl *d,
                                      bool allocating, bool instance,
                                      const RtDecl **owner_out,
                                      const RtClassMembers **layout_out,
                                      uint32_t *offset_out) {
    OneCx *cx = em->cx;
    if (!em->rt || !cls || !d) return false;
    const RtDecl *decl = sym_rt_decl(cx, cls);
    const char *desc = sym_method_descriptor(cx, d, allocating);
    if (!decl || decl->kind != RT_DECL_CLASS || !desc || !*desc || !decl->methods ||
        (instance && !rt_counted_by_swift(decl) && decl->origin != RT_ORIGIN_FILE && decl->origin != RT_ORIGIN_MODULE))
        return false;
    /* Match the canonical descriptor of the introducing declaration.
     * Overloads can share a base name, and overrides can reuse a slot. */
    size_t index = decl->nmethods;
    for (size_t i = 0; i < decl->nmethods; ++i) {
        const RtMethod *method = &decl->methods[i];
        const char *symbol = method->descriptor;
        if (!symbol || symbol[0] != '_' || strcmp(symbol + 1, desc)) continue;
        if (index != decl->nmethods || method->deleted || method->dynamic || method->async ||
            (method->instance && method->kind != RT_M_INIT) != instance) return false;
        index = i;
    }
    const RtDecl *owner = NULL;
    uint32_t offset = 0;
    if (index == decl->nmethods || !rt_vtable_entry(em->rt, decl, index, &owner, &offset)) return false;
    const RtClassMembers *layout = rt_class_members(em->rt, owner);
    if (!layout || offset < layout->vtable || offset >= layout->end ||
        layout->end - offset < 8 || (offset & 7) ||
        (!layout->fixed && (!layout->base || layout->base[0] != '_' || !layout->base[1])))
        return false;
    *owner_out = owner;
    *layout_out = layout;
    *offset_out = offset;
    return true;
}

static bool class_slot(EmModule *em, const RqItem *item, const AbiCall *call, DispatchSlot *slot) {
    OneCx *cx = em->cx;
    const IrSig *sig = call->sig;
    uint32_t self = ir_sig_self(sig);
    if (self == UINT32_MAX || ir_conv_is_addr(sig->params[self].conv) || !em->rt) return false;
    const Ty *t = sig->params[self].ty;
    slot->instance = !ty_is(t, TY_METATYPE);
    if (!slot->instance && t->meta != TY_META_THICK) return false;
    for (uint32_t i = 0; i < call->arg_count; ++i) {
        const AbiArg *a = &call->args[i];
        if (a->kind == ABI_ARG_VALUE && a->index == self && a->count == 1) slot->source = a->spots;
    }
    if (!slot->source || slot->source->where != ABI_X || slot->source->reg != 20) return false;

    const Dcl *cls = NULL;
    const Dcl *d = introducer(cx, item->key.decl, item->key.allocating, &cls);
    if (!d) return false;
    uint32_t offset = 0;
    if (!resolve_class_vtable_slot(em, cls, d, item->key.allocating, slot->instance,
                                   &slot->owner, &slot->layout, &offset))
        return false;
    slot->offset = offset;
    return true;
}

static bool dispatch_slot(EmModule *em, const RqItem *item, const AbiCall *call, DispatchSlot *slot) {
    const IrSig *sig = call->sig;
    if (sig->rep == IR_REP_METHOD) return class_slot(em, item, call, slot);
    if (sig->rep != IR_REP_WITNESS || !sig->witness_proto ||
        !witness_slot(em->cx, sig->witness_proto, item->key.decl, &slot->offset)) return false;
    for (uint32_t j = 0; j < call->arg_count; ++j) {
        const AbiArg *a = &call->args[j];
        if (a->kind == ABI_ARG_SELF_WITNESS && a->count == 1) slot->source = a->spots;
    }
    return slot->source && (slot->source->where == ABI_X || slot->source->where == ABI_STACK);
}

/* The dispatch entry cannot shift the stack or disturb a result
 * address. Read the table from its ABI spot and tail-call the method
 * with the entire argument list and the caller's link register intact. */
bool em_write_dispatch_thunk(EmModule *em, RqItem *item) {
    OneCx *cx = em->cx;
    const Dcl *d = item->key.decl;
    if (!d || !item->symbol || item->key.kind != RQ_DISPATCH_THUNK || em->body_open ||
        !item->link.defined_here || item->link.weak_import || item->link.linkage > IR_PRIVATE)
        return one_refuse(cx, ONE_EMIT, ONE_WHY_BUG, ONE_CAP_LIBRARY, item->loc, "invalid dispatch request");
    if (!one_use(cx, ONE_EMIT, ONE_CAP_LIBRARY, item->loc)) return false;
    TlEntry entry = d->kind != DCL_INIT ? TL_ENTRY_SELF : item->key.allocating ? TL_ENTRY_ALLOC : TL_ENTRY_INIT;
    const IrSig *sig = tl_sig_of(cx, (TlFuncRef){.decl = d, .entry = entry});
    const AbiCall *call = sig ? abi_call(cx, sig) : NULL;
    DispatchSlot slot = {0};
    /* A yielding accessor forwards the caller's buffer unchanged. Async calls need a new context. */
    if (!call || sig->async || !dispatch_slot(em, item, call, &slot))
        return one_refuse(cx, ONE_EMIT, ONE_WHY_UNKNOWN, ONE_CAP_LIBRARY, item->loc,
                          "unknown dispatch table or convention");
    if (!one_use(cx, ONE_EMIT, slot.layout ? ONE_CAP_CLASSES : ONE_CAP_PROTOCOLS, item->loc)) return false;
    IrFunc f = {.symbol = item->symbol, .sig = sig, .loc = item->loc};
    EmFnState state = {.mark = one_mark(cx)};
    EmFn e = {.em = em, .f = &f, .cx = cx, .state = &state, .abi = call};
    const char *name = one_printf(cx->scratch, "_%s", item->symbol);
    int text = em->cg->secs.text;
    uint32_t start;
    if (!em_define_symbol(em, item->loc, name, item->link.linkage, text, 2, &start)) return false;
    const AbiSpot *table = slot.source;
    uint8_t reg = table->reg;
    if (table->where == ABI_STACK) {
        em_load(&e, 9, (EmMem){31, table->offset}, 8);
        reg = 9;
    }
    if (slot.instance) {
        /* As at an ordinary call site, the first word may also hold flags
         * when the instance inherits from a foreign class. */
        em_object_class(&e, 9, reg, slot.owner);
        reg = 9;
    }
    if (slot.layout) {
        if (!em_class_word(&e, 9, reg, slot.owner, slot.layout, (uint32_t)slot.offset)) return false;
    } else em_load(&e, 9, (EmMem){reg, slot.offset}, 8);
    em_word(&e, 0xd61f0120u); /* br x9 */
    return em_ok(&e) && em_range(em, (EmRange){.kind = EM_RANGE_CODE, .symbol = name,
            .section = text, .start = start, .end = em_pc(&e)});
}

/* Return the unprefixed nominal type descriptor (Mn) or resilient method
 * lookup function (Mu) symbol for a Swift class or actor. Only the nominal
 * identity is required; a full RtDecl (fields, vtable, superclass) is not. */
static const char *class_lookup_symbol(EmFn *e, const Dcl *owner, bool resilient) {
    const RtDecl *decl = e->em->rt ? sym_rt_decl(e->cx, owner) : NULL;
    if (decl) {
        if (decl->origin == RT_ORIGIN_OBJC || decl->origin == RT_ORIGIN_C) return NULL;
        const char *prev_err = e->em->rt->error;
        const char *sym = rt_symbol(e->em->rt, decl, resilient ? RT_SYM_METHOD_LOOKUP : RT_SYM_DESCRIPTOR);
        if (sym && sym[0] == '_') return sym + 1;
        e->em->rt->error = prev_err;
    }
    if (dcl_foreign(e->cx, owner)) return NULL;
    const char *suffix = resilient ? "Mu" : "Mn";
    const char *meta = sym_metadata(e->cx, owner);
    if (meta) {
        size_t len = strlen(meta);
        if (len > 1 && meta[len - 1] == 'N')
            return one_printf(e->cx->scratch, "%.*s%s", (int)(len - 1), meta, suffix);
    }
    meta = sym_metadata_pattern(e->cx, owner);
    if (meta) {
        size_t len = strlen(meta);
        if (len > 2 && meta[len - 2] == 'M' && meta[len - 1] == 'P')
            return one_printf(e->cx->scratch, "%.*s%s", (int)(len - 2), meta, suffix);
    }
    return NULL;
}

static bool class_method(EmFn *e, const IrInst *i, bool super) {
    const IrSig *sig = i->at.sig;
    if (!sig || sig->rep != IR_REP_METHOD || !i->at.decl || i->operand_count != 1 ||
        i->operands[0]->is_addr || i->result_count != 1)
        return em_refuse(e, ONE_WHY_BUG, ONE_CAP_CLASSES, i, "invalid class method lookup");
    if (!one_use(e->cx, ONE_EMIT, ONE_CAP_CLASSES, i->loc)) return false;
    bool allocating = (i->at.flags & IR_F_ALLOCATING) != 0;
    const Dcl *owner = NULL;
    const Dcl *d = introducer(e->cx, i->at.decl, allocating, &owner);
    if (!d) return em_refuse(e, ONE_WHY_UNKNOWN, ONE_CAP_CLASSES, i, "unknown class method slot");
    const bool resilient = (owner->flags & DCL_F_RESILIENT) ||
                           (dcl_module_of(owner) != dcl_this_module(e->cx) && dcl_has_resilient_metadata(e->cx, owner));
    if (!super && resilient) return dispatch_entry(e, i, d, allocating);

    const IrValue *self = i->operands[0];
    bool meta = ty_is(self->ty, TY_METATYPE);
    if (meta && self->ty->meta != TY_META_THICK)
        return em_refuse(e, ONE_WHY_UNKNOWN, ONE_CAP_CLASSES, i, "expected class metadata");
    const Ty *lexical = meta ? self->ty->as.inner : self->ty;
    if (ty_is(lexical, TY_SELF)) lexical = lexical->as.inner;
    /* Fast path: load directly from the fixed vtable slot when known. */
    if (!resilient) {
        const RtDecl *vtable_owner = NULL;
        const RtClassMembers *vtable_layout = NULL;
        uint32_t vtable_offset = 0;
        if (resolve_class_vtable_slot(e->em, owner, d, allocating, !meta,
                                      &vtable_owner, &vtable_layout, &vtable_offset)) {
            if (super) {
                const Ty *base = ty_superclass(e->cx, lexical, e->f->generics);
                if (ty_known(base) && em_metadata(e, 9, base) &&
                    em_class_word(e, 9, 9, vtable_owner, vtable_layout, vtable_offset)) {
                    em_put(e, 9, i->results[0]);
                    return em_ok(e);
                }
            } else {
                const RtDecl *owner_rt = sym_rt_decl(e->cx, owner);
                em_get(e, 9, self);
                if (!meta) em_object_class(e, 9, 9, owner_rt);
                if (em_class_word(e, 9, 9, vtable_owner, vtable_layout, vtable_offset)) {
                    em_put(e, 9, i->results[0]);
                    return em_ok(e);
                }
            }
        }
    }
    if (super) {
        /* Only the lookup starts at the lexical superclass. The later
         * apply still passes the dynamic receiver in x20. */
        const Ty *base = ty_superclass(e->cx, lexical, e->f->generics);
        if (!ty_known(base) || !em_metadata(e, 0, base)) return false;
    } else {
        em_get(e, 0, self);
        if (!meta) em_runtime(e, "swift_getObjectType");
    }
    const char *descriptor = sym_method_descriptor(e->cx, d, allocating);
    const char *lookup = class_lookup_symbol(e, owner, resilient);
    SymLink link;
    if (!lookup || !descriptor || !sym_link_data(e->cx, owner, NULL, &link))
        return em_refuse(e, ONE_WHY_UNKNOWN, ONE_CAP_CLASSES, i, "unavailable class descriptor");
    /* The method descriptor (Tq) is an alt-entry inside owner's class descriptor (Mn). */
    em_symbol(e, 1, descriptor, link.defined_here);
    if (resilient) em_runtime(e, lookup);
    else {
        /* Use the runtime's descriptor lookup when no fixed offset
         * is available. It takes the owner of the introducing entry. */
        em_symbol(e, 2, lookup, link.defined_here);
        em_runtime(e, "swift_lookUpClassMethod");
    }
    em_put(e, 0, i->results[0]);
    return em_ok(e);
}

bool em_op_class_method(EmFn *e, const IrInst *i) { return class_method(e, i, false); }
bool em_op_super_method(EmFn *e, const IrInst *i) { return class_method(e, i, true); }
