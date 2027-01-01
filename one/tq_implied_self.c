/* tq_implied_self.c: members used without `self.` in closures that keep an object. Stock asks for `self.` there, or for
 * `[self]`. The rules were measured in the language modes 5 and 6: closures.txt of tests/wrong_programs. */
#include "ck.h"
#include "tq_checker.h"

/* What the closures around a use do with `self`, from the inside out. */
typedef struct Around {
    bool keeps;                 /* one inside of the place where `self` is bound again needs `self.` */
    bool any;                   /* there is a closure inside of that place */
    bool all_keep;              /* one anywhere needs `self.` */
    bool weak_keeps;            /* one that needs it has `[weak self]` */
    bool unknown;
} Around;

static const AstCaptureItem *self_capture(const AstExpr *closure) {
    for (uint32_t i = 0; i < closure->as.closure.capture_count; i++)
        if (sv_eq_cstr(closure->as.closure.captures[i].name.name, "self")) return &closure->as.closure.captures[i];
    return NULL;
}

/* A closure that can outlive the call, for a place that does not say `@_implicitSelfCapture`. All closures can that are not
 * called where they stand and are no argument, those in `q ? {} : {}` and `{} as T` too (measured). */
static TyAnswer keeps_self(TqFile *f, TqNode *n) {
    const TqNode *at = n;
    while (at->parent && tq_strip(at->parent->expr) == n->expr) at = at->parent;
    const TqNode *up = at->parent;
    if (up && up->expr->kind == EXPR_CALL && tq_strip(up->expr->as.call.callee) == n->expr) return TY_NO;
    if (at->role != TQ_ROLE_ARG) return TY_YES;
    const TqClosure *closure = tq_closure(f, n);
    DclParam p;
    if (!closure || !tq_closure_place(f, n, &p)) return TY_CANNOT_TELL;
    return closure->type->as.func.escaping && !p.implied_self ? TY_YES : TY_NO;
}

/* An argument that the call makes a closure of. */
static bool is_kept_autoclosure(TqFile *f, TqNode *n) {
    DclParam p;
    return n->role == TQ_ROLE_ARG && n->parent->expr->kind == EXPR_CALL && tq_closure_place(f, n, &p) && p.autoclosure &&
           ty_is(p.type, TY_FUNC) && p.type->as.func.escaping;
}

/* A function in a body that is no member of a type has the `self` of the code around it. */
static const TqPlace *out_of_function(TqFile *f, const TqPlace *place) {
    const Dcl *owner = place->closure ? NULL : tq_place_owner(f, place);
    return owner && dcl_is_local(owner) && !dcl_nominal(f->cx, owner) ? place->outer : NULL;
}

static Around look_around(TqFile *f, const TqNode *use, const TqVar *self) {
    Around a = {0};
    bool inside = true;                                 /* of the place of `self` */
    const TqPlace *place = use->place;
    for (TqNode *n = (TqNode *)(uintptr_t)use; place;) {
        bool closure = false, keeps = false;
        if (n && n->parent) {
            keeps = closure = is_kept_autoclosure(f, n);
            n = n->parent;
        } else if (!place->closure) {
            place = out_of_function(f, place);
            n = NULL;
            continue;
        } else {
            const AstExpr *e = place->closure;
            const AstCaptureItem *capture = self_capture(e);
            inside = inside && !(self && (self->closure == e || self->place->closure == e));
            n = tq_node(f, e);
            place = n ? n->place : NULL;
            const TyAnswer answer = n ? keeps_self(f, n) : TY_CANNOT_TELL;
            closure = true;
            keeps = answer == TY_YES;
            a.unknown |= answer == TY_CANNOT_TELL;
            a.weak_keeps |= keeps && capture && capture->mods & MOD_WEAK;
        }
        a.any |= closure && inside;
        a.keeps |= keeps && inside;
        a.all_keep |= keeps;
    }
    return a;
}

/* `guard let self`, `if let self = self` of a `[weak self]` in the same closure. */
static bool unwraps_weak(const TqVar *v) {
    const AstExpr *from = v->unwraps ? tq_strip(v->unwraps) : NULL;
    const AstCaptureItem *capture = v->place->closure ? self_capture(v->place->closure) : NULL;
    return capture && capture->mods & MOD_WEAK && (!from || from->kind == EXPR_SELF);
}

typedef enum Fault { NO_FAULT = 0, NEEDS_SELF, NEEDS_UNWRAPPED } Fault;

static Fault fault_of(TqFile *f, const TqNode *n, const TqVar *self) {
    const Around a = look_around(f, n, self);
    const bool old = f->cx->options->language_mode < 6;
    if (a.unknown) return NO_FAULT;                     /* then the file is refused */
    if (!self) return a.keeps ? NEEDS_SELF : NO_FAULT;
    if (self->kind == TQ_VAR_CAPTURE) {
        const bool weak = self->capture->mods & MOD_WEAK;
        const Ty *type = weak ? NULL : tq_var_type(f, (TqVar *)(uintptr_t)self);
        if (old) return a.weak_keeps || (weak && a.keeps) ? NEEDS_SELF : NO_FAULT;
        if (weak || (type && ty_wrapped(f->cx, type))) return NEEDS_UNWRAPPED;
        return a.keeps ? NEEDS_SELF : NO_FAULT;
    }
    if (!unwraps_weak(self)) return (old ? a.all_keep : a.any || a.all_keep) ? NEEDS_SELF : NO_FAULT;
    return a.keeps || (old && a.any && a.weak_keeps) ? NEEDS_SELF : NO_FAULT;
}

/* Stock names the member where nothing stands between it and `self`: no conversion to a superclass, no hop to an actor. */
static bool is_named(TqFile *f, const TqNode *n, bool method, const Ty *self) {
    const Dcl *d = n->ref ? n->ref->decl : NULL;
    const Dcl *home = d ? dcl_nominal(f->cx, d) : NULL;
    if (home && home->kind == DCL_CLASS && ty_decl(self) != home) return false;
    if (!method) return true;
    if (d && dcl_isolation(f->cx, d).kind == DCL_ISO_GLOBAL_ACTOR) return false;
    return n->parent && n->parent->expr->kind == EXPR_CALL && tq_strip(n->parent->expr->as.call.callee) == n->expr;
}

void tq_check_implied_self(TqFile *f, const TqNode *n) {
    if (n->expr->kind != EXPR_IDENT || n->var) return;
    const TcDeclRef *ref = tc_expr_decl(f->mod->tc, n->expr);
    if (!ref || !ref->implicit_self || (ref->kind != TC_REF_PROPERTY && ref->kind != TC_REF_METHOD)) return;
    if (!n->ref && !n->self_var) return;                /* the name may mean something else */
    if (n->ref && (n->ref->base != TQ_BASE_SELF || (n->ref->decl && n->ref->decl->flags & DCL_F_STATIC))) return;
    const Ty *self = tq_place_self(f, n->place);
    if (!self || !ty_is_class(f->cx, self, tq_place_sig(f, n->place))) return;
    const StrView name = n->expr->as.ident.name;
    switch (fault_of(f, n, n->self_var)) {
        case NO_FAULT: return;
        case NEEDS_UNWRAPPED:
            (void)ck_error(f->cx, n->expr->loc, "optional_self_not_unwrapped",
                           "explicit use of 'self' is required when 'self' is optional, to make control flow explicit");
            return;
        case NEEDS_SELF: break;
    }
    const bool method = ref->kind == TC_REF_METHOD;
    if (!is_named(f, n, method, self))
        (void)ck_error(f->cx, n->expr->loc, "implicit_use_of_self_in_closure",
                       "implicit use of 'self' in closure; use 'self.' to make capture semantics explicit");
    else
        (void)ck_error(f->cx, n->expr->loc, method ? "method_call_in_closure_without_explicit_self" : "property_use_in_closure_without_explicit_self",
                       "%s '%.*s' in closure requires explicit use of 'self' to make capture semantics explicit",
                       method ? "call to method" : "reference to property", (int)name.len, name.ptr);
}
