/*
 * ir_init_self.c: what is particular about `self` in the initialization pass: a class instance that goes away before it
 * is complete, init accessors, and the change to the actor once its self is complete.
 */
#include "ir_pass.h"

/* ---- A class self that goes away ----
 *
 *   complete              an ordinary release; deinit runs
 *   variable is empty     nothing: super.init or self.init took the object and has not given it back
 *   otherwise             destroy the fields that are set, then free the object without running deinit
 */

static uint8_t state_of(const InMem *mem, const InEvent *e, uint32_t node) { return e->before[mem->nodes.items[node].first]; }

static bool has_state(const InMem *mem, const InEvent *e, uint8_t what) {
    for (uint32_t k = 0; k < mem->elements; k++) if (e->before[k] == what) return true;
    return false;
}

bool in_self_is_static(const InMem *mem, const InEvent *e) {
    if (state_of(mem, e, mem->ref_node) == IN_UNSET) return true;
    if (!has_state(mem, e, IN_EITHER)) return true;
    return false;
}

static bool in_box(const InEvent *e) { return e->inst->op == IR_DESTROY_VALUE_OP && ty_is(e->value->ty, TY_BUILTIN); }

static const Ty *self_type(const InMem *mem) { return mem->nodes.items[0].ty; }


static void free_box(const InPut *p, const InMem *mem, const InEvent *e) {
    if (in_box(e)) in_put1(p, IR_DEALLOC_BOX_OP, e->value, &(IrAttrs){.ty = self_type(mem)});
}

static IrValue *take_self(const InPut *p, const InMem *mem, const InEvent *e) {
    if (mem->self_is_object) return e->value;
    IrValue *var = in_box(e) ? in_put1(p, IR_PROJECT_BOX_OP, e->value, &(IrAttrs){.ty = self_type(mem)}) : e->value;
    return in_put1(p, IR_LOAD_OP, var, &(IrAttrs){.flags = IR_F_TAKE});
}

static void destroy_whole(const InPut *p, const InMem *mem, const InEvent *e) {
    if (e->kind == IN_GIVEN_SELF) in_put1(p, IR_DESTROY_VALUE_OP, take_self(p, mem, e), NULL);
    else in_put1(p, e->inst->op, e->value, NULL);
}

static void destroy_fields(const InPut *p, const InMem *mem, const InEvent *e, IrValue *self) {
    const InNode *all = &mem->nodes.items[0];
    bool any = false;
    for (uint32_t k = all->first; k < all->first + all->count; k++) any |= (e->before[k] & IN_SET) && !mem->trivial[k];
    if (!any) return;
    IrValue *borrow = in_put1(p, IR_BEGIN_BORROW_OP, self, NULL);
    for (uint32_t i = 0; i < all->child_count; i++) {
        const InNode *n = &mem->nodes.items[all->child + i];
        bool set = false;
        for (uint32_t k = n->first; k < n->first + n->count; k++) set |= (e->before[k] & IN_SET) && !mem->trivial[k];
        if (!set) continue;
        IrValue *addr = in_put1(p, IR_REF_ELEMENT_ADDR_OP, borrow, &(IrAttrs){.decl = n->field});
        in_destroy(p, mem, all->child + i, addr, e->before + n->first);
    }
    in_put1(p, IR_END_BORROW_OP, borrow, NULL);
}

/* The metatype says which class starts: the runtime destroys the fields of its subclasses, which were set before they
 * called us. A delegating init has set nothing and is not in a subclass's way: the dynamic type. */
static void free_partial(const InPut *p, const InMem *mem, const InEvent *e) {
    IrValue *self = take_self(p, mem, e), *type;
    destroy_fields(p, mem, e, self);
    IrAttrs at = {.ty = ty_metatype(p->in->cx, self_type(mem))};
    if (mem->kind == IR_UNINIT_DELEGATING_SELF) {
        type = in_put1(p, IR_VALUE_METATYPE_OP, self, &at);
    } else {
        at.number = TY_META_THICK;
        type = in_put(p, IR_METATYPE_OP, NULL, 0, &at)->results[0];
    }
    in_put(p, IR_DEALLOC_PARTIAL_REF_OP, (IrValue *[]){self, type}, 2, NULL);
    free_box(p, mem, e);
}

/* Goes on in the returned state of the builder if the flag is set, and to `no` if not. */
static void go_on_if(In *in, const InMem *mem, uint32_t element, IrBlock *no) {
    IrBlock *yes = irb_block(&in->b);
    in_test_flag(in, mem, element, yes, no);
    irb_at(&in->b, yes);
}

static void destroy_self_by_flags(const InPut *p, const InMem *mem, const InEvent *e) {
    In *in = p->in;
    IrB *b = &in->b;
    uint32_t ref = mem->nodes.items[mem->ref_node].first;
    IrBlock *end = irb_block(b), *partial = NULL;
    if (e->before[ref] == IN_EITHER) {
        IrBlock *empty = irb_block(b);
        go_on_if(in, mem, ref, empty);
        IrBlock *here = b->block;
        irb_at(b, empty);
        free_box(p, mem, e);
        irb_br(b, end, NULL, 0);
        irb_at(b, here);
    }
    if (!has_state(mem, e, IN_UNSET)) {
        for (uint32_t k = 0; k < mem->elements; k++) {
            if (k == ref || e->before[k] != IN_EITHER) continue;
            if (!partial) partial = irb_block(b);
            go_on_if(in, mem, k, partial);
        }
        destroy_whole(p, mem, e);
        irb_br(b, end, NULL, 0);
        if (partial) irb_at(b, partial);
    }
    if (irb_reachable(b)) {
        free_partial(p, mem, e);
        irb_br(b, end, NULL, 0);
    }
    irb_at(b, end);
}

void in_destroy_self(const InPut *p, const InMem *mem, const InEvent *e) {
    if (!p->before) destroy_self_by_flags(p, mem, e);
    else if (state_of(mem, e, mem->ref_node) == IN_UNSET) free_box(p, mem, e);
    else if (has_state(mem, e, IN_UNSET)) free_partial(p, mem, e);
    else destroy_whole(p, mem, e);
}

/* ---- Property with an init accessor ---- */

typedef struct Passed { IrValue *arg, *temp, *owned, *left; } Passed;

/* Brings the value into the form the parameter wants. What must be cleaned up after the call is in *out. */
static bool pass_value(const InPut *p, const IrSlotTy *slot, IrValue *v, Passed *out) {
    In *in = p->in;
    bool trivial = in_trivial(in, slot->ty);
    *out = (Passed){.arg = v};
    if (v->ty != slot->ty) return false;
    switch (slot->conv) {
    case IR_IN_OWNED: case IR_IN_TRIVIAL: case IR_IN_GUARANTEED:
        if (v->is_addr) out->arg = in_put1(p, IR_LOAD_OP, v, &(IrAttrs){.flags = trivial ? IR_F_TRIVIAL : IR_F_TAKE});
        if (slot->conv == IR_IN_GUARANTEED && out->arg->own == IR_OWNED) out->owned = out->arg;
        return true;
    case IR_INDIRECT_IN: case IR_INDIRECT_IN_GUARANTEED:
        if (!v->is_addr) {
            out->arg = out->temp = in_put(p, IR_ALLOC_STACK_OP, NULL, 0, &(IrAttrs){.ty = v->ty})->results[0];
            in_put(p, IR_STORE_OP, (IrValue *[]){v, out->temp}, 2, &(IrAttrs){.flags = trivial ? IR_F_TRIVIAL : IR_F_INIT});
        }
        if (slot->conv == IR_INDIRECT_IN_GUARANTEED && !trivial) out->left = out->arg;
        return true;
    default: return false;
    }
}

static void clean_up(const InPut *p, const Passed *v) {
    if (v->owned) in_put1(p, IR_DESTROY_VALUE_OP, v->owned, NULL);
    if (v->left) in_put1(p, IR_DESTROY_ADDR_OP, v->left, NULL);
    if (v->temp) in_put1(p, IR_DEALLOC_STACK_OP, v->temp, NULL);
}

/* The signature of `f` as this call sees it; NULL: it needs something that an accessor does not. */
static const IrSig *accessor_sig(In *in, const IrInst *i, const IrFunc *f) {
    const IrSig *sig = f->sig;
    if (sig->error || sig->async || sig->coro != IR_CORO_NONE || !sig->param_count) return NULL;
    if (!sig->generics) return sig;
    return i->at.subs && i->at.subs->sig == sig->generics ? ir_sig_subst(in->cx, sig, i->at.subs, in->f->generics) : NULL;
}

static void call(const InPut *p, const IrInst *i, IrFunc *f, IrValue *const *args, uint32_t count) {
    IrValue **all = ONE_NEW_N(p->in->arena, IrValue *, count + 1);
    all[0] = in_put(p, IR_FUNCTION_REF_OP, NULL, 0, &(IrAttrs){.func = f})->results[0];
    for (uint32_t n = 0; n < count; n++) all[n + 1] = args[n];
    in_put(p, IR_APPLY_OP, all, count + 1, &(IrAttrs){.subs = f->sig->generics ? i->at.subs : NULL});
}

/* Matches `ty` against `sig->params[at..end]`: directly when types match (e.g. generic `T`),
 * otherwise recursively flattening `TY_TUPLE` (0 slots for `()`). Returns UINT32_MAX on mismatch. */
static uint32_t match_value_slots(const IrSig *sig, const Ty *ty, uint32_t at, uint32_t end) {
    if (at < end && sig->params[at].ty == ty && sig->params[at].conv != IR_INDIRECT_INOUT) return at + 1;
    if (!ty_is(ty, TY_TUPLE)) return UINT32_MAX;
    for (uint32_t k = 0; k < ty->as.tuple.count; k++) {
        at = match_value_slots(sig, ty->as.tuple.elems[k].type, at, end);
        if (at == UINT32_MAX) return UINT32_MAX;
    }
    return at;
}

/* Splits `v` to match `sig->params[*at..end]` and prepares each argument. */
static bool pass_flattened(const InPut *p, const IrSig *sig, IrValue *v, uint32_t *at, uint32_t end,
                           IrValue **args, Passed *passed, uint32_t *passed_count, uint32_t *arg_count) {
    if (*at < end && sig->params[*at].ty == v->ty && sig->params[*at].conv != IR_INDIRECT_INOUT) {
        Passed *slot = &passed[(*passed_count)++];
        if (!pass_value(p, &sig->params[*at], v, slot)) return false;
        args[(*arg_count)++] = slot->arg;
        (*at)++;
        return true;
    }
    if (!ty_is(v->ty, TY_TUPLE)) return false;
    const uint32_t n = v->ty->as.tuple.count;
    if (!n) return true;
    if (v->is_addr) {
        for (uint32_t k = 0; k < n; k++) {
            IrValue *elem = in_put1(p, IR_TUPLE_ELEMENT_ADDR_OP, v, &(IrAttrs){.index = k});
            if (!pass_flattened(p, sig, elem, at, end, args, passed, passed_count, arg_count)) return false;
        }
        return true;
    }
    if (!in_trivial(p->in, v->ty) && v->own == IR_OWNED) {
        const IrInst *split = in_put(p, IR_DESTRUCTURE_TUPLE_OP, &v, 1, NULL);
        for (uint32_t k = 0; k < n; k++) {
            if (!pass_flattened(p, sig, split->results[k], at, end, args, passed, passed_count, arg_count)) return false;
        }
        return true;
    }
    for (uint32_t k = 0; k < n; k++) {
        IrValue *elem = in_put1(p, IR_TUPLE_EXTRACT_OP, v, &(IrAttrs){.index = k});
        if (!pass_flattened(p, sig, elem, at, end, args, passed, passed_count, arg_count)) return false;
    }
    return true;
}

bool in_call_setter(In *in, IrInst *i) {
    InPut p = {in, i};
    IrFunc *f = i->at.func2;
    const IrSig *sig = f ? accessor_sig(in, i, f) : NULL;
    if (!sig || !sig->param_count || sig->result_count)
        return IN_REFUSE(in, i, ONE_WHY_UNKNOWN, "the setter of a property with an init accessor");
    const uint32_t value_end = sig->param_count - 1;
    if (ir_conv_is_addr(sig->params[value_end].conv) != i->operands[1]->is_addr ||
        match_value_slots(sig, i->operands[0]->ty, 0, value_end) != value_end)
        return IN_REFUSE(in, i, ONE_WHY_UNKNOWN, "the setter of a property with an init accessor");
    IrValue **args = ONE_NEW_N(in->arena, IrValue *, sig->param_count + 1);
    Passed *passed = ONE_NEW_N(in->arena, Passed, value_end + 1);
    uint32_t at = 0, passed_count = 0, arg_count = 0;
    if (!pass_flattened(&p, sig, i->operands[0], &at, value_end, args, passed, &passed_count, &arg_count) || at != value_end)
        return IN_REFUSE(in, i, ONE_WHY_UNKNOWN, "how a setter takes its value");
    args[arg_count++] = i->operands[1];
    call(&p, i, f, args, arg_count);
    for (uint32_t k = 0; k < passed_count; k++) clean_up(&p, &passed[k]);
    in_kill(in, i);
    return true;
}

static IrValue *field_addr(const InPut *p, IrValue *self, const Dcl *field) {
    return in_put1(p, self->is_addr ? IR_STRUCT_ELEMENT_ADDR_OP : IR_REF_ELEMENT_ADDR_OP, self, &(IrAttrs){.decl = field});
}

/* Memory for one of the properties that the accessor sets, emptied if it is set already. */
static IrValue *empty_field(const InPut *p, const InMem *mem, const InEvent *e, IrValue *self, const Dcl *field) {
    IrValue *addr = field_addr(p, self, field);
    if (p->before && in_sets_again_by_flags(mem, e)) return addr;       /* in_empty_fields was here */
    uint32_t node = id_map_get(&mem->fields, field);
    if (node != ID_MAP_NONE) in_destroy(p, mem, node, addr, e->before + mem->nodes.items[node].first);
    return addr;
}

void in_empty_fields(const InPut *p, const InMem *mem, const InEvent *e) {
    for (uint32_t i = 0; i < e->storage->initializes.count; i++) (void)empty_field(p, mem, e, e->inst->operands[1], e->storage->initializes.items[i]);
}

/* An init accessor is a static function in the signature: flattened value, properties it reads, and the metatype of self if it is told. */
static bool accessor_shape(const IrSig *sig, const Ty *value_ty, uint32_t sets, uint32_t reads, bool *metatype, uint32_t *value_end) {
    if (!sig || ir_sig_indirect_results(sig) != sets || sig->result_count != sets || sig->param_count < reads) return false;
    const IrSlotTy *last = sig->param_count ? &sig->params[sig->param_count - 1] : NULL;
    const bool could_meta = last && sig->param_count > reads &&
                            last->ty->kind == TY_METATYPE && last->ty->meta != TY_META_NONE && !ir_conv_is_addr(last->conv);
    if (could_meta) {
        const uint32_t end = sig->param_count - reads - 1;
        if (match_value_slots(sig, value_ty, 0, end) == end) {
            *metatype = true;
            *value_end = end;
            return true;
        }
    }
    const uint32_t end = sig->param_count - reads;
    if (match_value_slots(sig, value_ty, 0, end) == end) {
        *metatype = false;
        *value_end = end;
        return true;
    }
    return false;
}

bool in_accessor(In *in, const InMem *mem, const InEvent *e) {
    IrInst *i = e->inst;
    InPut p = {in, i};
    const DclList sets = e->storage->initializes, reads = e->storage->accesses;
    const IrSig *sig = accessor_sig(in, i, i->at.func);
    bool metatype;
    uint32_t value_end;
    if (!accessor_shape(sig, i->operands[0]->ty, sets.count, reads.count, &metatype, &value_end))
        return IN_REFUSE(in, i, ONE_WHY_UNKNOWN, "how an init accessor is called");
    IrValue **args = ONE_NEW_N(in->arena, IrValue *, sets.count + sig->param_count + 1), *self = i->operands[1];
    Passed *passed = ONE_NEW_N(in->arena, Passed, value_end + 1);
    uint32_t at = 0, passed_count = 0, count = 0;
    for (uint32_t n = 0; n < sets.count; n++) args[count++] = empty_field(&p, mem, e, self, sets.items[n]);
    if (!pass_flattened(&p, sig, i->operands[0], &at, value_end, args, passed, &passed_count, &count) || at != value_end)
        return IN_REFUSE(in, i, ONE_WHY_UNKNOWN, "how an init accessor takes its value");
    for (uint32_t n = 0; n < reads.count; n++) args[count++] = field_addr(&p, self, reads.items[n]);
    if (metatype) {
        const Ty *t = sig->params[sig->param_count - 1].ty;
        args[count++] = in_put(&p, IR_METATYPE_OP, NULL, 0, &(IrAttrs){.ty = ty_metatype_as(in->cx, t, TY_META_NONE), .number = t->meta})->results[0];
    }
    call(&p, i, i->at.func, args, count);
    for (uint32_t k = 0; k < passed_count; k++) clean_up(&p, &passed[k]);
    in_kill(in, i);
    return true;
}

/* ---- The init of an actor ---- */

bool in_wants_hop(In *in, const InMem *mem) {
    const Dcl *init = in->f->decl;
    if (!mem->is_class || !init || init->kind != DCL_INIT || !in->f->sig->async) return false;
    const Dcl *type = dcl_nominal(in->cx, init);
    return type && type->kind == DCL_ACTOR && dcl_isolation(in->cx, init).kind == DCL_ISO_SELF;
}

void in_hop(const InPut *p, const InMem *mem) {
    IrValue *self = mem->mark->results[0];
    IrValue *actor = mem->self_is_object ? self : in_put1(p, IR_LOAD_BORROW_OP, self, NULL);
    in_put1(p, IR_HOP_TO_EXECUTOR_OP, actor, NULL);
    if (!mem->self_is_object) in_put1(p, IR_END_BORROW_OP, actor, NULL);
}

bool in_asks_isolation(const IrInst *i) {
    return i->op == IR_BUILTIN_OP && (sv_eq_cstr(i->at.text, "flowSensitiveSelfIsolation") ||
                                     sv_eq_cstr(i->at.text, "flowSensitiveSelfIsolationAddr"));
}

static const Dcl *optional_case(In *in, const char *name) {
    const Dcl *optional = dcl_known(in->cx, DCL_K_OPTIONAL);
    DclList cases;
    for (uint32_t i = 0; optional && dcl_cases(in->cx, optional, &cases) && i < cases.count; i++) {
        if (sv_eq_cstr(cases.items[i]->name, name)) return cases.items[i];
    }
    return NULL;
}

/* A hop needs an optional actor, an isolation value an Optional<any Actor>. Both are owned.
 * Where only some paths have completed self, the result is nil as well. */
bool in_isolation(In *in, const InMem *mem, const InEvent *e) {
    IrInst *i = e->inst;
    const InPut p = {in, i};
    const Ty *optional = i->results[0]->ty, *payload = ty_wrapped(in->cx, optional);
    IrValue *self = i->operands[0], *held = NULL;
    bool on_self = true;
    for (uint32_t k = 0; k < mem->elements; k++) on_self &= e->before[k] == IN_SET;
    const Dcl *the_case = optional_case(in, on_self ? "some" : "none");
    if (!the_case || !payload) return IN_REFUSE(in, i, ONE_WHY_UNKNOWN, "the cases of Optional are not known");
    if (on_self) {
        const Conf *conf = NULL;
        if (payload != self->ty) {
            const Dcl *actor = dcl_known(in->cx, DCL_K_ACTOR);
            if (!actor || !ty_is(payload, TY_EXIST) || payload->as.exist.proto_count != 1 || payload->as.exist.protos[0] != actor ||
                ty_conforms(in->cx, self->ty, actor, in->f->generics, &conf) != TY_YES || !conf)
                return IN_REFUSE(in, i, ONE_WHY_UNKNOWN, "how an init of an actor holds its self");
        }
        held = self->is_addr ? in_put1(&p, IR_LOAD_OP, self, &(IrAttrs){.flags = IR_F_COPY})
                             : in_put1(&p, IR_COPY_VALUE_OP, self, NULL);
        if (conf) held = in_put1(&p, IR_INIT_EXISTENTIAL_REF_OP, held, &(IrAttrs){.ty = payload, .confs = &conf, .conf_count = 1});
    }
    *ONE_PUSH(in->arena, &in->asked) = i->results[0];
    *ONE_PUSH(in->arena, &in->answers) =
        in_put(&p, IR_ENUM_OP, &held, on_self ? 1 : 0, &(IrAttrs){.ty = optional, .decl = the_case})->results[0];
    in_kill(in, i);
    return true;
}
