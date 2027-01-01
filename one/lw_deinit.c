/*
 * lw_deinit.c: how an object of a class goes away.
 *
 *   fD  the last release of an object calls it: runs fd, then gives the memory back
 *   fd  the written body, then the fields; with a superclass its fd first, then the fields of this class. Subclasses call
 *       it. It gets the object borrowed and returns it as one that is owned but has no value any more. The next object of
 *       a list goes last, in a loop: the stack must not grow with the length of the list
 *   fZ  only of an isolated deinit: does what fD does otherwise, on the actor, where fD sends the object
 *
 * An object of a class that descends from one of Objective-C belongs to its runtime. There is no fd: fD runs the written
 * body and sends `dealloc` to super. When the last `dealloc` is through, the runtime calls fETo of every class for its fields
 * (rec_value.c).
 */
#include "lw_isolation.h"
#include "lw_whole.h"
#include "one_abi.h"

bool lw_deinit_value(IrModule *m, const TtBody *body, const Dcl *type);   /* lw_ownership.c */

static bool refuse_deinit(OneCx *cx, const Dcl *cls, OneWhy why, OneCap cap, const char *text) {
    return one_refuse(cx, ONE_LOWER, why, cap, cls->loc, "%s", text);
}

/* The borrowed object as the owned one that fd returns. */
static IrValue *as_owned(LwFn *f, IrValue *borrowed) {
    return irb_inst(&f->b, IR_UNCHECKED_OWNERSHIP_OP, &borrowed, 1, &(IrAttrs){.number = IR_OWNED}, NULL, 0)->results[0];
}

/* ---- Fields ---- */

static bool destroy_fields(LwFn *f, const Dcl *cls, IrValue *self, bool remote) {
    DclList fields;
    if (!dcl_fields(f->cx, cls, &fields)) {
        return refuse_deinit(f->cx, cls, ONE_WHY_UNKNOWN, ONE_CAP_CLASSES, "the stored properties of a class are not known");
    }
    if (remote && fields.count > 2) fields.count = 2;
    const Dcl *link = remote ? NULL : ir_list_link(f->cx, &fields, self->ty, f->sig);
    for (uint32_t i = 0; i < fields.count; i++) {
        const Dcl *d = fields.items[i];
        if (d == link) continue;
        const Ty *formal = ty_of_member(f->cx, self->ty, d, f->sig);
        const Ty *held = ty_known(formal) ? tl_lower(f->cx, formal, tl_of_decl(f->cx, d)) : NULL;
        DclStorage st;
        if (!held || !dcl_storage(f->cx, d, &st)) {
            return refuse_deinit(f->cx, d, ONE_WHY_UNKNOWN, ONE_CAP_CLASSES, "the type of a property is not known");
        }
        if (st.is_ref && !ty_is(held, TY_REF)) held = ty_ref(f->cx, st.ref, held);
        const TlClass is = lw_class(f, held);
        if (!is.known) return refuse_deinit(f->cx, d, ONE_WHY_UNKNOWN, ONE_CAP_CLASSES, "it is not known how a property is held");
        if (is.trivial) continue;
        IrValue *access = irb_begin_access(&f->b, irb_field(&f->b, self, d), IR_ACCESS_DEINIT, false);
        irb_destroy_addr(&f->b, access);
        irb_end_access(&f->b, access);
    }
    if (!link || irb_destroy_list(&f->b, link, self)) return true;
    return refuse_deinit(f->cx, link, ONE_WHY_UNKNOWN, ONE_CAP_CLASSES, "the cases of Optional are not known");
}

static void destroy_actor(LwFn *f, IrValue *self) {
    irb_builtin(&f->b, "destroyDefaultActor", NULL, ty_void(f->cx), &self, 1);
}

/* ---- fd ---- */

static const Dcl *deinit_of(OneCx *cx, const Dcl *cls) {
    DclList found;                                              /* a function can have the same name */
    if (!dcl_lookup(cx, cls, sv_from_cstr("deinit"), &found)) return NULL;
    for (uint32_t i = 0; i < found.count; i++) if (found.items[i]->kind == DCL_DEINIT && found.items[i]->parent == cls) return found.items[i];
    return NULL;
}

/* fd of the superclass takes the object and gives back what is left of it. */
static bool destroy_super(LwFn *f, const Dcl *cls, const Ty *super, IrValue *self, IrValue **rest) {
    const Dcl *deinit = ty_decl(super) ? deinit_of(f->cx, ty_decl(super)) : NULL;
    if (!deinit) return refuse_deinit(f->cx, cls, ONE_WHY_UNKNOWN, ONE_CAP_CLASSES, "the deinit of the superclass is not known");
    LwVal up = lw_plain(irb_cast(&f->b, IR_UPCAST_OP, self, lw_type(f, super))), left;
    const Ty *native = ty_builtin(f->cx, "NativeObject");
    if (!wf_call(f, (TlFuncRef){.decl = deinit, .entry = TL_ENTRY_DESTROY}, ty_nominal_substs(f->cx, super, f->sig), &up, 1,
                 native, lw_want(LW_OWNED), &left)) {
        return false;
    }
    *rest = lw_forward(f, left);
    return true;
}

static bool destroy_object(LwFn *f, const Dcl *cls, IrValue *self) {
    const Ty *super = ty_superclass(f->cx, self->ty, f->sig);
    IrValue *rest = NULL;
    if (super) {
        if (!ty_known(super) || !destroy_super(f, cls, super, self, &rest)) return false;
        IrValue *borrow = irb_borrow(&f->b, rest);
        if (!destroy_fields(f, cls, irb_cast(&f->b, IR_UNCHECKED_REF_CAST_OP, borrow, self->ty), false)) return false;
        irb_end_borrow(&f->b, borrow);
    } else {
        if (!destroy_fields(f, cls, self, false)) return false;
        if (cls->flags & DCL_F_DEFAULT_ACTOR) destroy_actor(f, self);
        rest = as_owned(f, irb_cast(&f->b, IR_UNCHECKED_REF_CAST_OP, self, ty_builtin(f->cx, "NativeObject")));
    }
    return rest && lw_return(f, lw_own(f, rest));
}

typedef struct Deinit {
    IrModule *m;
    const TtBody *body;          /* NULL: nobody wrote one */
    const Dcl *decl, *cls;
    const GenSig *sig;
    DclIso iso;                  /* NONE: it runs where the last owner lets go of the object */
    bool is_objc;                /* made and freed by the runtime of Objective-C */
} Deinit;

static LwFn *open_deinit(const Deinit *d, TlEntry entry) {
    const SrcLoc loc = d->body ? d->body->loc : d->cls->loc;
    return wf_open(d->m, (TlFuncRef){.decl = d->decl, .entry = entry}, d->sig, loc, d->body ? d->body->end : loc);
}

/* Nobody wrote a body that would name it, but a debugger shows it. */
static void bind_self(LwFn *f) {
    const Dcl *self = f->func->decl ? dcl_self_param(f->cx, f->func->decl) : NULL;
    if (self) lw_bind(f, self, lw_param(f, 0));
}

/* Remote references never registered a local identity. Neither the user deinit
 * nor any destroy of a local property can run on that path. */
static bool destroy_remote(LwFn *f, const Dcl *cls, IrValue *self) {
    OneCx *cx = f->cx;
    const Dcl *boolean = dcl_known(cx, DCL_K_BOOL);
    DclList fields;
    if (!boolean || !dcl_fields(cx, boolean, &fields) || fields.count != 1)
        return refuse_deinit(cx, cls, ONE_WHY_UNKNOWN, ONE_CAP_ACTORS, "the representation of Bool is not known");
    const Ty *any = ty_exist(cx, NULL, 0, NULL, true, NULL, 0);
    const IrSlotTy arg = {.ty = lw_type(f, any), .conv = IR_IN_GUARANTEED};
    const IrSlotTy out = {.ty = ty_nominal(cx, boolean, NULL, 0), .conv = IR_OUT_TRIVIAL};
    const IrSig sig = {.rep = IR_REP_THIN, .params = &arg, .param_count = 1, .results = &out, .result_count = 1};
    IrFunc *fn = ir_func(f->m, "swift_distributed_actor_is_remote", IR_EXTERNAL, ir_sig(cx, &sig), NULL);
    if (!fn) return false;
    IrValue *object = irb_cast(&f->b, IR_UNCHECKED_REF_CAST_OP, self, arg.ty);
    IrValue *flag = irb_apply(&f->b, irb_func_ref(&f->b, fn), NULL, &object, 1, 0);
    IrBlock *remote = irb_block(&f->b), *local = irb_block(&f->b);
    irb_cond_br(&f->b, irb_field(&f->b, flag, fields.items[0]), remote, local);
    irb_at(&f->b, remote);
    if (!destroy_fields(f, cls, self, true)) return false;
    if (cls->flags & DCL_F_DEFAULT_ACTOR) destroy_actor(f, self);
    IrValue *rest = as_owned(f, irb_cast(&f->b, IR_UNCHECKED_REF_CAST_OP, self, ty_builtin(cx, "NativeObject")));
    if (!rest || !lw_return(f, lw_own(f, rest))) return false;
    irb_at(&f->b, local);
    return true;
}

static bool destroying(const Deinit *d) {
    LwFn *f = open_deinit(d, TL_ENTRY_DESTROY);
    if (!f) return false;
    if (!f->b.block || (d->body && !lw_bind_params(f, d->body))) return lw_end(f);
    if (!d->body) bind_self(f);
    if (d->cls->kind == DCL_ACTOR && d->cls->ast && d->cls->ast->as.type_decl.distributed_storage &&
        !destroy_remote(f, d->cls, lw_param(f, 0).v)) return lw_end(f);
    if (d->iso.kind != DCL_ISO_NONE) {
        const LwScope scope = lw_scope(f);
        if (!lw_check_executor(f, d->iso, lw_param(f, 0).v, f->func->loc)) return lw_end(f);
        if (!d->body) lw_end_scope(f, scope);
    }
    if (d->body && !wf_run_deinit(f, d->body)) return lw_end(f);
    f->b.loc = f->func->end;
    destroy_object(f, d->cls, lw_param(f, 0).v);
    return lw_end(f);
}

/* ---- fD, or fZ ---- */

static bool deallocating(const Deinit *d, TlEntry entry) {
    LwFn *f = open_deinit(d, entry);
    if (!f) return false;
    if (!f->b.block) return lw_end(f);
    bind_self(f);
    const LwVal self = lw_param(f, 0);
    const Substs *subs = d->sig ? ty_substs_identity(f->cx, d->sig) : NULL;
    const LwScope scope = lw_scope(f);
    LwVal borrow = lw_plain(irb_borrow(&f->b, self.v)), left;
    lw_push_end_borrow(f, borrow.v);
    if (!wf_call(f, (TlFuncRef){.decl = d->decl, .entry = TL_ENTRY_DESTROY}, subs, &borrow, 1, ty_builtin(f->cx, "NativeObject"),
                 lw_want(LW_OWNED), &left)) {
        return lw_end(f);
    }
    IrValue *rest = lw_forward(f, left);
    lw_end_scope(f, scope);
    IrValue *gone = lw_forward(f, self);                     /* what fd returned is the same object */
    irb_inst(&f->b, IR_END_LIFETIME_OP, &gone, 1, NULL, NULL, 0);
    IrValue *object = irb_cast(&f->b, IR_UNCHECKED_REF_CAST_OP, rest, self.v->ty);
    irb_inst(&f->b, IR_DEALLOC_REF_OP, &object, 1, NULL, NULL, 0);
    lw_return(f, lw_plain(NULL));
    return lw_end(f);
}

/* ---- fD, or fZ, where the runtime of Objective-C frees the object ---- */

/* The runtime may free the object here, so nothing gives it back afterwards. */
static bool dealloc_super(LwFn *f, const Deinit *d, IrValue *self) {
    const Ty *super = ty_superclass(f->cx, self->ty, f->sig);
    if (!super || !ty_known(super)) {
        return refuse_deinit(f->cx, d->cls, ONE_WHY_UNKNOWN, ONE_CAP_OBJC_CLASSES, "the superclass of a class is not known");
    }
    super = lw_type(f, super);
    const Dcl *above = deinit_of(f->cx, ty_decl(super));      /* a header does not say that there is one */
    const IrSlotTy taken = {.ty = super, .conv = IR_IN_GUARANTEED};
    const IrSig sig = {.rep = IR_REP_OBJC_METHOD, .params = &taken, .param_count = 1};
    const IrAttrs at = {.decl = above ? above : d->decl, .sig = ir_sig(f->cx, &sig), .text = sv_from_cstr("dealloc")};
    IrValue *func = irb_inst(&f->b, IR_OBJC_SUPER_METHOD_OP, &self, 1, &at, NULL, 0)->results[0];
    IrValue *up = irb_cast(&f->b, IR_UPCAST_OP, self, super);
    irb_apply(&f->b, func, NULL, &up, 1, 0);
    irb_inst(&f->b, IR_END_LIFETIME_OP, &up, 1, NULL, NULL, 0);
    return lw_return(f, lw_plain(NULL));
}

static bool deallocating_objc(const Deinit *d, TlEntry entry) {
    LwFn *f = open_deinit(d, entry);
    if (!f) return false;
    if (!f->b.block || (d->body && (!lw_bind_params(f, d->body) || !wf_run_deinit(f, d->body)))) return lw_end(f);
    IrValue *self = lw_forward(f, lw_param(f, 0));
    f->b.loc = f->func->end;
    if (irb_reachable(&f->b)) dealloc_super(f, d, self);
    return lw_end(f);
}

/* ---- fD of an isolated deinit ---- */

/* The runtime calls `run` with just the object, on the executor, now or later. A generic fZ can recover its type
 * arguments and witness tables from the object's class. Check that it needs no other argument before erasing its type. */
static bool hand_over(LwFn *f, IrValue *object, IrFunc *run, IrValue *executor) {
    if (run->sig->generics) {
        const AbiCall *entry = abi_entry(f->cx, run);
        if (!entry || entry->arg_count != 1) {
            return lw_refuse(f, ONE_WHY_UNKNOWN, ONE_CAP_ISOLATION, f->b.loc,
                             "the object does not supply all generic arguments of an isolated deinit");
        }
    }
    const Ty *any = ty_exist(f->cx, NULL, 0, NULL, true, NULL, 0), *word = ty_builtin(f->cx, "Word");
    const IrSlotTy taken = {.ty = lw_type(f, any), .conv = IR_IN_OWNED};
    const IrSig taker = {.rep = IR_REP_THIN, .params = &taken, .param_count = 1};
    IrValue *func = irb_func_ref(&f->b, run);
    func = irb_inst(&f->b, IR_CONVERT_FUNCTION_OP, &func, 1, &(IrAttrs){.sig = ir_sig(f->cx, &taker)}, NULL, 0)->results[0];
    object = irb_inst(&f->b, IR_INIT_EXISTENTIAL_REF_OP, &object, 1, &(IrAttrs){.ty = any}, NULL, 0)->results[0];
    IrValue *const args[4] = {object, func, executor, irb_int(&f->b, word, 0)};
    const IrSlotTy params[4] = {taken, {.ty = func->ty, .conv = IR_IN_TRIVIAL}, {.ty = executor->ty, .conv = IR_IN_TRIVIAL},
                                {.ty = word, .conv = IR_IN_TRIVIAL}};
    const IrSig sig = {.rep = IR_REP_THIN, .params = params, .param_count = 4};
    IrFunc *runtime = ir_func(f->m, "swift_task_deinitOnExecutor", IR_EXTERNAL, ir_sig(f->cx, &sig), NULL);
    if (!runtime) return false;
    irb_apply(&f->b, irb_func_ref(&f->b, runtime), NULL, args, 4, 0);
    return true;
}

static bool sending(const Deinit *d) {
    LwFn *f = open_deinit(d, TL_ENTRY_DEALLOC);
    if (!f) return false;
    if (!f->b.block) return lw_end(f);
    const LwVal self = lw_param(f, 0);
    IrFunc *run = lw_func(f, (TlFuncRef){.decl = d->decl, .entry = TL_ENTRY_ISOLATED_DEALLOC});
    const LwScope scope = lw_scope(f);
    IrValue *borrow = irb_borrow(&f->b, self.v);
    lw_push_end_borrow(f, borrow);
    IrValue *actor = run ? lw_actor_of(f, d->iso, borrow) : NULL;
    if (!actor) return lw_end(f);
    IrValue *executor = irb_inst(&f->b, IR_EXTRACT_EXECUTOR_OP, &actor, 1, NULL, NULL, 0)->results[0];
    lw_end_scope(f, scope);
    if (hand_over(f, lw_forward(f, self), run, executor)) lw_return(f, lw_plain(NULL));
    return lw_end(f);
}

__attribute__((weak)) IrValue *lw_actor_of(LwFn *f, DclIso iso, IrValue *self) {
    if (iso.kind == DCL_ISO_SELF) return self;
    lw_refuse(f, ONE_WHY_TODO, ONE_CAP_ISOLATION, f->b.loc, "a deinit that runs on a global actor");
    return NULL;
}

/* ---- Which ones ---- */

/* The deinit is isolated if it says so, or if that of a superclass is. */
static bool settle_isolation(OneCx *cx, Deinit *d) {
    d->iso = (DclIso){.kind = DCL_ISO_NONE};
    for (const Dcl *c = d->cls; c;) {
        const Dcl *deinit = deinit_of(cx, c);
        const Ty *super;
        if (dcl_foreign(cx, c)) {
            d->is_objc = true;
            if (d->cls->kind != DCL_ACTOR) return true;
            return refuse_deinit(cx, d->cls, ONE_WHY_TODO, ONE_CAP_OBJC_CLASSES, "the deinit of an actor that descends from NSObject");
        }
        if (deinit && deinit->flags & DCL_F_ISOLATED_DEINIT && d->iso.kind == DCL_ISO_NONE) {
            d->iso = dcl_isolation(cx, deinit);
            if (d->iso.kind == DCL_ISO_UNKNOWN) {
                return refuse_deinit(cx, d->cls, ONE_WHY_UNKNOWN, ONE_CAP_ISOLATION,
                                     "the actor of an isolated deinit is not known");
            }
        }
        if (!dcl_superclass(cx, c, &super)) {
            return refuse_deinit(cx, d->cls, ONE_WHY_UNKNOWN, ONE_CAP_CLASSES,
                                 "the superclass of a class is not known");
        }
        c = super ? ty_decl(super) : NULL;
    }
    return true;
}

/* `body` NULL: nobody wrote one. */
bool lw_deinit(IrModule *m, const TtBody *body, const Dcl *cls) {
    OneCx *cx = m->cx;
    Deinit d = {.m = m, .body = body, .decl = body ? body->decl : deinit_of(cx, cls), .cls = cls};
    if (body && body->refused) return false;                 /* the tree builder has said why */
    if (!d.decl || !dcl_sig(cx, d.decl, &d.sig)) {
        return refuse_deinit(cx, cls, ONE_WHY_UNKNOWN, ONE_CAP_CLASSES, "the deinit of a class is not known");
    }
    if (cls->kind != DCL_CLASS && cls->kind != DCL_ACTOR) {
        return body ? lw_deinit_value(m, body, cls)
                    : refuse_deinit(cx, cls, ONE_WHY_BUG, ONE_CAP_OWNERSHIP, "a struct or enum without a deinit is asked for one");
    }
    if (!one_use(cx, ONE_LOWER, cls->kind == DCL_ACTOR ? ONE_CAP_ACTORS : ONE_CAP_CLASSES, cls->loc)) return false;
    if (!settle_isolation(cx, &d)) return false;
    if (d.is_objc) {
        if (d.iso.kind == DCL_ISO_NONE) return deallocating_objc(&d, TL_ENTRY_DEALLOC);
        const bool freed = deallocating_objc(&d, TL_ENTRY_ISOLATED_DEALLOC);
        return sending(&d) && freed;
    }
    const bool destroyed = destroying(&d);
    if (d.iso.kind == DCL_ISO_NONE) return deallocating(&d, TL_ENTRY_DEALLOC) && destroyed;
    const bool deallocated = deallocating(&d, TL_ENTRY_ISOLATED_DEALLOC);
    return sending(&d) && deallocated && destroyed;
}
