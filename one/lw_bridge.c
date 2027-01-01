/*
 * lw_bridge.c: a value as Swift holds it and as Objective-C does. String and NSString, Any and id, `any Error` and
 * NSError, Bool and BOOL, metatypes; functions go to lw_block.c. Optionals are converted inside.
 *
 * What to do follows from the two lowered types alone, so that thunks, which know no formal types, use the same rules.
 */
#include "lw_foreign.h"

/* ---- Small things ---- */

IrValue *lw_one(LwFn *f, IrOp op, IrValue *const *operands, uint32_t count, IrAttrs at) {
    const IrInst *i = irb_inst(&f->b, op, operands, count, &at, NULL, 0);
    return i->result_count ? i->results[0] : NULL;
}

LwVal lw_undef(LwFn *f, const Ty *lowered) {
    return lw_plain(lw_one(f, IR_UNDEF_OP, NULL, 0, (IrAttrs){.ty = lowered}));
}

const Ty *lw_known_generic(LwFn *f, DclKnown which, const Ty *const *args, uint32_t count) {
    const Dcl *d = dcl_known(f->cx, which);
    if (d) return ty_nominal(f->cx, d, args, count);
    fr_refuse(f, UNKNOWN, "a type that bridging needs is not there");
    return NULL;
}

const Ty *lw_known_type(LwFn *f, DclKnown which) { return lw_known_generic(f, which, NULL, 0); }

const Ty *lw_any_object(LwFn *f) { return ty_exist(f->cx, NULL, 0, NULL, true, NULL, 0); }

const Ty *lw_any_error(LwFn *f) {
    const Dcl *proto = dcl_known(f->cx, DCL_K_ERROR);
    if (proto) return ty_exist(f->cx, &proto, 1, NULL, false, NULL, 0);
    fr_refuse(f, UNKNOWN, "the protocol Error is not there");
    return NULL;
}

const Ty *lw_error_pointer(LwFn *f) {
    const Ty *error = lw_known_type(f, DCL_K_NSERROR);
    if (!error) return NULL;
    error = ty_optional(f->cx, error);
    const Ty *pointer = lw_known_generic(f, DCL_K_AUTORELEASING_POINTER, &error, 1);
    return pointer ? ty_optional(f->cx, pointer) : NULL;
}

static LwVal refused(LwFn *f, const char *what) {
    fr_refuse(f, UNKNOWN, "%s", what);
    return lw_plain(NULL);
}

/* ---- Structs around one builtin value ---- */

static const Ty *only_field(LwFn *f, const Ty *t) {
    DclList fields;
    const Dcl *d = ty_decl(t);
    if (d && d->kind == DCL_STRUCT && dcl_fields(f->cx, d, &fields) && fields.count == 1) {
        return lw_type(f, ty_of_member(f->cx, t, fields.items[0], f->sig));
    }
    fr_refuse(f, UNKNOWN, "a type that should hold a single number or address does not");
    return NULL;
}

const Ty *lw_core_type(LwFn *f, const Ty *t) {
    while (t && !ty_is(t, TY_BUILTIN)) t = only_field(f, t);
    return t;
}

IrValue *lw_wrap_core(LwFn *f, const Ty *t, IrValue *core) {
    if (t == core->ty) return core;
    const Ty *inner = only_field(f, t);
    IrValue *v = inner ? lw_wrap_core(f, inner, core) : NULL;
    return v ? irb_struct(&f->b, t, &v, 1) : NULL;
}

/* ---- Optional ---- */

static bool in_memory(LwFn *f, const Ty *lowered) {
    TlClass c = lw_class(f, lowered);
    if (!c.known) fr_refuse(f, UNKNOWN, "it is not known how a bridged value is held");
    return c.address_only;
}

static IrValue *payload_address(LwFn *f, IrOp op, IrValue *whole, const Dcl *some) {
    return lw_one(f, op, &whole, 1, (IrAttrs){.decl = some});
}

static void set_case(LwFn *f, IrValue *whole, const Dcl *which) {
    irb_inst(&f->b, IR_INJECT_ENUM_ADDR_OP, &whole, 1, &(IrAttrs){.decl = which}, NULL, 0);
}

LwVal fr_some(LwFn *f, const Ty *optional, LwVal payload) {
    const Dcl *some = lw_optional_case(f, true);
    if (!some || !payload.v) return lw_plain(NULL);
    if (!in_memory(f, optional)) {
        IrValue *inside = lw_forward(f, payload);
        return lw_own(f, irb_enum(&f->b, optional, some, inside));
    }
    IrValue *memory = lw_temp(f, optional);
    lw_put(f, payload, payload_address(f, IR_INIT_ENUM_DATA_ADDR_OP, memory, some));
    set_case(f, memory, some);
    return lw_own(f, memory);
}

LwVal fr_none(LwFn *f, const Ty *optional) {
    const Dcl *none = lw_optional_case(f, false);
    if (!none) return lw_plain(NULL);
    if (!in_memory(f, optional)) return lw_plain(irb_enum(&f->b, optional, none, NULL));
    IrValue *memory = lw_temp(f, optional);
    set_case(f, memory, none);
    return lw_own(f, memory);
}

/* In memory the payload is taken out of a copy; `none` leaves nothing there to destroy. */
static bool open_address(LwFn *f, LwVal v, const Ty *payload, const IrCase *cases, IrBlock *const *blocks, LwOpened *out) {
    IrValue *whole = v.v;
    if (v.cleanup.index) lw_cleanup_off(f, v.cleanup);
    else {
        whole = lw_temp(f, v.v->ty);
        irb_copy_addr(&f->b, v.v, whole, IR_F_INIT);
    }
    const IrAttrs at = {.cases = cases, .case_count = 2,
                        .succs = (IrSucc[]){{.block = blocks[0], .first = 1}, {.block = blocks[1], .first = 1}},
                        .succ_count = 2};
    irb_inst(&f->b, IR_SWITCH_ENUM_ADDR_OP, &whole, 1, &at, NULL, 0);
    irb_at(&f->b, out->some);
    IrValue *inside = payload_address(f, IR_TAKE_ENUM_DATA_ADDR_OP, whole, cases[0].decl);
    if (inside->ty != payload) return fr_refuse(f, BUG, "the payload of an Optional has another type");
    out->payload = inside;
    return true;
}

bool lw_open_optional(LwFn *f, LwVal v, LwOpened *out) {
    const Dcl *some = lw_optional_case(f, true), *none = lw_optional_case(f, false);
    if (!some || !none || !v.v) return false;
    const Ty *payload = ty_wrapped(f->cx, v.v->ty);
    if (!payload) return fr_refuse(f, BUG, "what is opened is no Optional");
    const IrCase cases[2] = {{.decl = some}, {.decl = none}};
    IrBlock *const blocks[2] = {irb_block(&f->b), irb_block(&f->b)};
    *out = (LwOpened){.some = blocks[0], .none = blocks[1]};
    if (v.v->is_addr && in_memory(f, v.v->ty)) return open_address(f, v, payload, cases, blocks, out);
    IrValue *whole = lw_forward(f, v);
    bool owned = whole->own == IR_OWNED && !lw_class(f, payload).trivial;
    IrValue *inside = irb_param(&f->b, out->some, payload, false, owned ? IR_OWNED : IR_NONE);
    irb_switch_enum(&f->b, whole, cases, blocks, 2);
    irb_at(&f->b, out->some);
    out->payload = inside;
    return true;
}

/* ---- Two ways into one value ---- */

typedef struct Join {
    const Ty *ty;
    IrValue *memory;             /* NULL: the value is a parameter of `block` */
    IrBlock *block;
} Join;

static Join join_begin(LwFn *f, const Ty *ty) {
    Join j = {.ty = ty};
    if (in_memory(f, ty)) j.memory = lw_temp(f, ty);
    return j;
}

/* Ends the branch, whose scope began at `scope`. */
static void join_give(LwFn *f, Join *j, LwVal v, LwScope scope) {
    if (!j->block) j->block = irb_block(&f->b);
    IrValue *given = NULL;
    if (j->memory) lw_put(f, v, j->memory);
    else given = lw_forward(f, v);
    lw_end_scope(f, scope);
    irb_br(&f->b, j->block, &given, given ? 1 : 0);
}

static LwVal join_end(LwFn *f, const Join *j) {
    IrValue *v = j->memory;
    if (!v) v = irb_param(&f->b, j->block, j->ty, false, lw_class(f, j->ty).trivial ? IR_NONE : IR_OWNED);
    irb_at(&f->b, j->block);
    return lw_own(f, v);
}

typedef LwVal (*Change)(LwFn *f, LwVal v, const Ty *to);

/* T? to U? */
static LwVal change_inside(LwFn *f, LwVal v, const Ty *to, Change change) {
    const Ty *inner = ty_wrapped(f->cx, to);
    Join join = join_begin(f, to);
    LwOpened o;
    if (!lw_open_optional(f, v, &o)) return lw_plain(NULL);
    LwScope scope = lw_scope(f);
    LwVal changed = change(f, lw_own(f, o.payload), inner);
    if (lw_failed(changed, inner)) return lw_plain(NULL);
    changed = fr_some(f, to, changed);
    if (!changed.v) return changed;
    join_give(f, &join, changed, scope);
    irb_at(&f->b, o.none);
    scope = lw_scope(f);
    changed = fr_none(f, to);
    if (!changed.v) return changed;
    join_give(f, &join, changed, scope);
    return join_end(f, &join);
}

/* ---- Library functions ---- */

static LwVal call_known(LwFn *f, DclKnown which, const Substs *subs, LwVal arg) {
    LwVal out;
    return lw_call_decl(f, dcl_known(f->cx, which), subs, &arg, 1, lw_want(LW_OWNED), &out) ? out : lw_plain(NULL);
}

/* The conformance of a Swift type to _ObjectiveCBridgeable; NULL if it has none. */
static const Conf *bridging(LwFn *f, const Ty *t) {
    const Dcl *proto = dcl_known(f->cx, DCL_K_OBJC_BRIDGEABLE);
    const Conf *conf = NULL;
    return proto && ty_conforms(f->cx, t, proto, f->sig, &conf) == TY_YES ? conf : NULL;
}

/* The function that `conf` gives for a requirement is called directly where it is known, as stock does. */
bool lw_call_witness(LwFn *f, const Conf *conf, DclKnown which, LwVal arg, LwVal *out) {
    const Dcl *requirement = dcl_known(f->cx, which);
    const GenSig *sig;
    if (!requirement || !dcl_sig(f->cx, requirement, &sig) || !sig) {
        return fr_refuse(f, UNKNOWN, "a requirement of bridging is not known");
    }
    DclWitness w;
    if (conf->kind == CONF_CONCRETE && dcl_witness(f->cx, conf->stated, requirement, &w) && w.decl && !w.is_default) {
        const Substs *subs = w.subs && conf->subs ? ty_substs_compose(f->cx, w.subs, conf->subs, f->sig) : w.subs;
        return lw_call_decl(f, w.decl, subs, &arg, 1, lw_want(LW_OWNED), out);
    }
    const Substs *subs = ty_substs_with(f->cx, sig, &conf->type, &conf);
    return lw_call_decl(f, requirement, subs, &arg, 1, lw_want(LW_OWNED), out);
}

/* ---- Errors ---- */

static bool is_error_box(LwFn *f, const Ty *t) {
    if (!ty_is(t, TY_EXIST) || t->as.exist.superclass || t->as.exist.any_object) return false;
    const Dcl *error = dcl_known(f->cx, DCL_K_ERROR);
    bool found = false;
    for (uint32_t i = 0; i < t->as.exist.proto_count; i++) {
        const Dcl *p = t->as.exist.protos[i];
        if (p == error) found = true;
        else if (!(p->flags & DCL_F_MARKER)) return false;
    }
    return found && error;
}

static bool is_error(LwFn *f, const Ty *t) { return is_error_box(f, t); }

static bool is_object(LwFn *f, const Ty *t);
static LwVal cast_object(LwFn *f, LwVal v, const Ty *to);

LwVal lw_error_to_nserror(LwFn *f, LwVal error) {
    if (!irb_reachable(&f->b)) {
        const Ty *t = lw_known_type(f, DCL_K_NSERROR);
        return t ? lw_undef(f, t) : lw_plain(NULL);
    }
    return call_known(f, DCL_K_ERROR_TO_NSERROR, NULL, error);
}

static LwVal box_error_val(LwFn *f, LwVal v, const Ty *concrete, const Ty *any_error, const Conf *err_conf) {
    const IrAttrs at = {.ty = any_error, .ty2 = concrete, .confs = &err_conf, .conf_count = 1};
    IrValue *box = lw_one(f, IR_ALLOC_ERROR_BOX_OP, NULL, 0, at);
    IrValue *place = lw_one(f, IR_PROJECT_ERROR_BOX_OP, &box, 1, (IrAttrs){.ty = concrete});
    if (v.v->is_addr) irb_copy_addr(&f->b, v.v, place, IR_F_INIT);
    else lw_put(f, lw_copy(f, v), place);
    return lw_own(f, box);
}

static bool error_may_hold_nserror(const Ty *t) {
    switch (t->kind) {
    case TY_PARAM: case TY_ASSOC: case TY_OPENED: case TY_OPAQUE: case TY_PACK_ELEMENT: return true;
    default: return false;
    }
}

/* A concrete or generic Error value as NSError, matching _BridgedStoredNSError, embedded NSError, or boxed Error. */
static LwVal error_value_to_nserror(LwFn *f, LwVal v, const Conf *err_conf) {
    const Ty *from = v.v->ty, *nserror = lw_known_type(f, DCL_K_NSERROR), *any_error = lw_any_error(f);
    if (!nserror || !any_error) return lw_plain(NULL);
    const Dcl *stored = dcl_known(f->cx, DCL_K_BRIDGED_NSERROR);
    const Conf *stores = NULL;
    if (stored && ty_conforms(f->cx, from, stored, f->sig, &stores) == TY_YES) {
        LwVal object = lw_plain(NULL);
        if (!lw_call_witness(f, stores, DCL_K_STORED_NSERROR, v, &object) || !object.v) return lw_plain(NULL);
        return object.v->ty == nserror ? object : cast_object(f, object, nserror);
    }
    if (!error_may_hold_nserror(from)) {
        LwVal boxed = box_error_val(f, v, from, any_error, err_conf);
        return boxed.v ? lw_error_to_nserror(f, boxed) : lw_plain(NULL);
    }
    const Dcl *ask = dcl_known(f->cx, DCL_K_EMBEDDED_NSERROR);
    const GenSig *sig = NULL;
    if (!ask || !dcl_sig(f->cx, ask, &sig) || !sig || sig->param_count != 1)
        return refused(f, "it is not known how to ask an error for its NSError");
    LwVal seen = lw_plain(v.v), held = lw_plain(NULL);
    if (!lw_call_decl(f, ask, ty_substs_with(f->cx, sig, &from, &err_conf), &seen, 1, lw_want(LW_OWNED), &held))
        return lw_plain(NULL);
    Join join = join_begin(f, nserror);
    LwOpened o;
    if (!lw_open_optional(f, held, &o)) return lw_plain(NULL);
    LwScope scope = lw_scope(f);
    LwVal embedded = cast_object(f, lw_own(f, o.payload), nserror);
    if (lw_failed(embedded, nserror)) return lw_plain(NULL);
    join_give(f, &join, embedded, scope);
    irb_at(&f->b, o.none);
    scope = lw_scope(f);
    LwVal boxed = box_error_val(f, v, from, any_error, err_conf);
    LwVal converted = boxed.v ? lw_error_to_nserror(f, boxed) : lw_plain(NULL);
    if (lw_failed(converted, nserror)) return lw_plain(NULL);
    join_give(f, &join, converted, scope);
    return join_end(f, &join);
}

/* An NSError is an error as it stands. Without one the library gives an error that says so. */
LwVal lw_nserror_to_error(LwFn *f, LwVal error) {
    const Ty *any_error = lw_any_error(f);
    if (!any_error || !error.v) return lw_plain(NULL);
    if (!irb_reachable(&f->b)) return lw_undef(f, any_error);
    if (ty_wrapped(f->cx, error.v->ty)) return call_known(f, DCL_K_NSERROR_TO_ERROR, NULL, error);
    const Conf *conf = NULL;
    if (ty_conforms(f->cx, error.v->ty, dcl_known(f->cx, DCL_K_ERROR), f->sig, &conf) != TY_YES) {
        return refused(f, "an object that should be an error does not conform to it");
    }
    IrValue *object = lw_forward(f, error);
    return lw_own(f, lw_one(f, IR_INIT_EXISTENTIAL_REF_OP, &object, 1,
                            (IrAttrs){.ty = any_error, .confs = &conf, .conf_count = 1}));
}

/* ---- Types that both sides look at ---- */

static bool is_known(LwFn *f, const Ty *t, DclKnown which) {
    return ty_is(t, TY_NOMINAL) && dcl_is_known(f->cx, t->as.nominal.decl, which);
}

/* Any, also with marker protocols. */
static bool is_any(const Ty *t) {
    if (!ty_is(t, TY_EXIST) || t->as.exist.superclass || t->as.exist.any_object || t->as.exist.inverses) return false;
    for (uint32_t i = 0; i < t->as.exist.proto_count; i++) {
        if (!(t->as.exist.protos[i]->flags & DCL_F_MARKER)) return false;
    }
    return true;
}

static bool is_any_object(const Ty *t) {
    return ty_is(t, TY_EXIST) && t->as.exist.any_object && !t->as.exist.superclass && !t->as.exist.proto_count;
}

static bool is_object(LwFn *f, const Ty *t) {
    if (ty_is(t, TY_EXIST)) return t->as.exist.any_object || t->as.exist.superclass;
    return ty_is(t, TY_SELF) || ty_is_class(f->cx, t, f->sig);
}

static LwVal cast_object(LwFn *f, LwVal v, const Ty *to) {
    IrValue *x = lw_forward(f, v);
    return lw_own(f, irb_cast(&f->b, IR_UNCHECKED_REF_CAST_OP, x, to));
}

static LwVal metatype_as(LwFn *f, LwVal v, const Ty *to) {
    if (v.v->ty->as.inner != to->as.inner && !is_object(f, to->as.inner)) return refused(f, "a metatype of another type");
    if (v.v->ty->meta == TY_META_THIN) return lw_plain(irb_metatype(&f->b, to));
    IrOp op = to->meta == TY_META_OBJC ? IR_THICK_TO_OBJC_META_OP : IR_OBJC_TO_THICK_META_OP;
    if (v.v->ty->meta == to->meta) op = IR_UNCHECKED_BITCAST_OP;
    return lw_plain(irb_cast(&f->b, op, v.v, to));
}

static bool are_metatypes(const Ty *a, const Ty *b) {
    return a->kind == b->kind && (ty_is(a, TY_METATYPE) || ty_is(a, TY_EXIST_META));
}

/* ---- To Objective-C ---- */

/* What an existential holds is boxed or converted by the library. The value stays where it is: in the memory of the
 * existential, or in the box that an error is. */
static LwVal any_to_object(LwFn *f, LwVal v) {
    IrValue *inside = v.v;
    const Ty *type = v.v->ty;
    if (ty_is(type, TY_LFUNC) || (type->flags & TY_HAS_LOWERED))
        return refused(f, "a function or metatype becomes an object");
    if (ty_is(type, TY_EXIST)) {
        type = ty_opened(f->cx, lw_new_opened(f), type);
        const IrOp open = inside->is_addr ? IR_OPEN_EXISTENTIAL_ADDR_OP : IR_OPEN_ERROR_BOX_OP;
        if (!inside->is_addr) inside = lw_borrowed(f, v);
        inside = lw_one(f, open, &inside, 1, (IrAttrs){.ty = type});
    }
    return call_known(f, DCL_K_ANYTHING_TO_OBJC, ty_substs_plain(f->cx, &type, 1), lw_plain(inside));
}

/* A struct or enum: to its own class if it names one, else into a box that Objective-C can hold. */
static LwVal value_to_object(LwFn *f, LwVal v, const Ty *to) {
    const Conf *conf = bridging(f, v.v->ty);
    LwVal object = lw_plain(NULL);
    if (!conf) {
        if (is_any_object(to)) return any_to_object(f, v);
        const Dcl *error = dcl_known(f->cx, DCL_K_ERROR);
        const Conf *err_conf = NULL;
        if (error && ty_conforms(f->cx, v.v->ty, error, f->sig, &err_conf) == TY_YES) {
            LwVal nserror = error_value_to_nserror(f, v, err_conf);
            if (!nserror.v || nserror.v->ty == to) return nserror;
            return is_object(f, to) ? cast_object(f, nserror, to) : refused(f, "an error bridges to another class");
        }
        return refused(f, "a value has no Objective-C type");
    }
    if (!lw_call_witness(f, conf, DCL_K_BRIDGE_TO_OBJC, v, &object) || !object.v || object.v->ty == to) return object;
    if (is_any_object(to)) {
        IrValue *x = lw_forward(f, object);
        return lw_own(f, lw_one(f, IR_INIT_EXISTENTIAL_REF_OP, &x, 1, (IrAttrs){.ty = to}));
    }
    return is_object(f, to) ? cast_object(f, object, to) : refused(f, "a value bridges to another class");
}

LwVal lw_to_objc(LwFn *f, LwVal v, const Ty *to) {
    OneCx *cx = f->cx;
    if (!v.v || !ty_known(to)) return refused(f, "the Objective-C type of a value is not known");
    const Ty *from = v.v->ty;
    if (from == to) return v;
    if (!irb_reachable(&f->b)) return lw_undef(f, to);
    if (ty_wrapped(cx, to)) {
        if (ty_wrapped(cx, from)) return change_inside(f, v, to, lw_to_objc);
        LwVal inside = lw_to_objc(f, v, ty_wrapped(cx, to));
        return inside.v ? fr_some(f, to, inside) : inside;
    }
    if (is_known(f, from, DCL_K_BOOL) && is_known(f, to, DCL_K_OBJC_BOOL))
        return call_known(f, DCL_K_BOOL_TO_OBJC, NULL, v);
    if (ty_is(from, TY_LFUNC) && ty_is(to, TY_LFUNC)) return lw_function_as(f, v, to);
    if (are_metatypes(from, to)) return metatype_as(f, v, to);
    if (is_error(f, from) && is_known(f, to, DCL_K_NSERROR)) return lw_error_to_nserror(f, v);
    if (is_known(f, to, DCL_K_NSERROR) && !is_object(f, from)) {
        const Dcl *error = dcl_known(f->cx, DCL_K_ERROR);
        const Conf *err_conf = NULL;
        if (error && ty_conforms(cx, from, error, f->sig, &err_conf) == TY_YES)
            return error_value_to_nserror(f, v, err_conf);
    }
    if (is_any(from) && is_any_object(to)) return any_to_object(f, v);
    if (is_object(f, from) && is_object(f, to)) return cast_object(f, v, to);
    if (is_object(f, to)) return value_to_object(f, v, to);
    return refused(f, "a value cannot be given to Objective-C in this type");
}

/* ---- From Objective-C ---- */

static LwVal object_to_any(LwFn *f, LwVal v) {
    const Ty *maybe = ty_optional(f->cx, lw_any_object(f));
    if (v.v->ty != maybe) v = cast_object(f, v, maybe);
    return call_known(f, DCL_K_ANYOBJECT_TO_ANY, NULL, v);
}

/* The library function takes an Optional: nil becomes the empty value. */
static LwVal object_to_value(LwFn *f, LwVal v, const Ty *to) {
    const Conf *conf = bridging(f, to);
    if (!conf) return refused(f, "an object has no Swift value");
    if (!ty_wrapped(f->cx, v.v->ty)) v = fr_some(f, ty_optional(f->cx, v.v->ty), v);
    LwVal out = lw_plain(NULL);
    return v.v && lw_call_witness(f, conf, DCL_K_BRIDGE_ANY_WAY, v, &out) ? out : lw_plain(NULL);
}

/* An object where the header promises that there is one. */
static LwVal must_be_there(LwFn *f, LwVal v) {
    LwOpened o;
    if (!lw_open_optional(f, v, &o)) return lw_plain(NULL);
    IrBlock *some = f->b.block;
    irb_at(&f->b, o.none);
    irb_cond_fail(&f->b, irb_int(&f->b, ty_builtin(f->cx, "Int1"), -1), "Objective-C gave nil where a value was promised");
    irb_unreachable(&f->b);
    irb_at(&f->b, some);
    return lw_own(f, o.payload);
}

LwVal lw_from_objc(LwFn *f, LwVal v, const Ty *to) {
    OneCx *cx = f->cx;
    if (!v.v || !ty_known(to)) return refused(f, "the Swift type of a value is not known");
    const Ty *from = v.v->ty;
    if (from == to) return v;
    if (!irb_reachable(&f->b)) return lw_undef(f, to);
    if (ty_wrapped(cx, to)) {
        if (ty_wrapped(cx, from)) return change_inside(f, v, to, lw_from_objc);
        LwVal inside = lw_from_objc(f, v, ty_wrapped(cx, to));
        return inside.v ? fr_some(f, to, inside) : inside;
    }
    const Ty *object = ty_wrapped(cx, from) ? ty_wrapped(cx, from) : from;
    if (is_any(to) && is_object(f, object)) return object_to_any(f, v);
    if (is_error(f, to) && is_known(f, object, DCL_K_NSERROR)) return lw_nserror_to_error(f, v);
    if (is_object(f, object) && !is_object(f, to)) return object_to_value(f, v, to);
    if (object != from) {
        v = must_be_there(f, v);
        return v.v ? lw_from_objc(f, v, to) : v;
    }
    if (is_known(f, from, DCL_K_OBJC_BOOL) && is_known(f, to, DCL_K_BOOL))
        return call_known(f, DCL_K_OBJC_TO_BOOL, NULL, v);
    if (ty_is(from, TY_LFUNC) && ty_is(to, TY_LFUNC)) return lw_function_as(f, v, to);
    if (are_metatypes(from, to)) return metatype_as(f, v, to);
    if (is_object(f, from) && is_object(f, to)) return cast_object(f, v, to);
    return refused(f, "a value of Objective-C has no such Swift type");
}

/* ---- What lw.h promises ---- */

LwVal lw_to_foreign(LwFn *f, LwVal v, const Ty *formal, const Ty *foreign) {
    (void)formal;                                            /* the value has its lowered type */
    return lw_to_objc(f, v, foreign);
}

LwVal lw_from_foreign(LwFn *f, LwVal v, const Ty *foreign, const Ty *formal) {
    if (v.v && v.v->ty != foreign) return refused(f, "a value of C has another type than stated");
    return lw_from_objc(f, v, lw_type(f, formal));
}

static bool bridge(LwFn *f, const TtExpr *e, Change change, LwVal *out) {
    LwVal v;
    if (!lw_expr(f, e->as.convert.expr, lw_want(LW_ANY), &v)) return false;
    const Ty *to = lw_type(f, e->ty);
    *out = change(f, v, to);
    return !lw_failed(*out, to);
}

bool lw_conv_bridge_to_objc(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    (void)want;
    /* A closure cast to AnyObject is boxed with its Swift function metadata. The generic
     * bridge needs the formal type to adapt its calling convention. */
    const TtExpr *value = e->as.convert.expr;
    const Ty *formal = value->ty;
    if (ty_is(formal, TY_FUNC) && formal->as.func.rep == TY_REP_THICK && formal->as.func.escaping &&
        is_any_object(e->ty)) {
        LwVal fn;
        if (!lw_expr(f, value, lw_want(LW_ANY), &fn)) return false;
        *out = call_known(f, DCL_K_ANYTHING_TO_OBJC, ty_substs_plain(f->cx, &formal, 1), fn);
        return !lw_failed(*out, lw_type(f, e->ty));
    }
    return bridge(f, e, lw_to_objc, out);
}

bool lw_conv_bridge_from_objc(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    (void)want;
    return bridge(f, e, lw_from_objc, out);
}

bool lw_conv_cf(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    (void)want;
    LwVal v;
    if (!lw_expr(f, e->as.convert.expr, lw_want(LW_ANY), &v)) return false;
    *out = cast_object(f, v, lw_type(f, e->ty));
    return true;
}
