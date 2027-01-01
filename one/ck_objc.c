/* ck_objc.c: members marked @objc whose types Objective-C cannot name, and the word @main. */
#include "ck.h"
#include "dcl_in.h"

#define NAME(d) (int)(d)->name.len, (d)->name.ptr

/* No class above it comes from Objective-C, and none says @objc. */
static bool is_swift_class(OneCx *cx, const Dcl *d) {
    for (const Dcl *c = d; c;) {
        const DclVec *protocols;
        const Ty *superclass;
        if (c->flags & DCL_F_OBJC || dcl_module_of(c) != dcl_this_module(cx) || !dcl_heritage(cx, c, &protocols, &superclass)) return false;
        if (!superclass) return true;
        c = ty_decl(superclass);
    }
    return false;
}

/* A number of C has no value that says nil. */
static bool is_number(OneCx *cx, const Ty *t) {
    static const DclKnown numbers[] = {DCL_K_INT, DCL_K_UINT, DCL_K_UINT8, DCL_K_INT32, DCL_K_INT64, DCL_K_BOOL, DCL_K_FLOAT, DCL_K_DOUBLE};
    for (uint32_t i = 0; i < sizeof numbers / sizeof *numbers; i++)
        if (dcl_is_known(cx, ty_decl(t), numbers[i])) return true;
    return false;
}

/* TY_NO only if it is sure. */
static TyAnswer has_counterpart(OneCx *cx, const Ty *t) {
    if (!ty_known(t)) return TY_CANNOT_TELL;
    const Ty *inner = ty_wrapped(cx, t);
    if (inner) return ty_wrapped(cx, inner) || is_number(cx, inner) ? TY_NO : has_counterpart(cx, inner);
    if (t->kind == TY_TUPLE) return t->as.tuple.count ? TY_NO : TY_CANNOT_TELL;
    if (t->kind == TY_FUNC) {
        const TyFunc *f = &t->as.func;
        if (f->async || f->thrown) return TY_NO;
        for (uint32_t i = 0; i < f->param_count; i++)
            if (has_counterpart(cx, f->params[i].type) == TY_NO) return TY_NO;
        return has_counterpart(cx, f->result);
    }
    if (t->kind != TY_NOMINAL) return TY_CANNOT_TELL;
    const Dcl *d = t->as.nominal.decl;
    const bool is_collection = dcl_is_known(cx, d, DCL_K_ARRAY) || dcl_is_known(cx, d, DCL_K_DICTIONARY) ||
                               dcl_is_known(cx, d, DCL_K_SET);
    for (uint32_t i = 0; is_collection && i < t->as.nominal.arg_count; i++)
        if (has_counterpart(cx, t->as.nominal.args[i]) == TY_NO) return TY_NO;
    if (d->kind == DCL_CLASS) return is_swift_class(cx, d) ? TY_NO : TY_CANNOT_TELL;
    if ((d->kind != DCL_STRUCT && d->kind != DCL_ENUM) || dcl_module_of(d) != dcl_this_module(cx) || d->flags & DCL_F_OBJC) return TY_CANNOT_TELL;
    const Dcl *bridged = dcl_known(cx, DCL_K_OBJC_BRIDGEABLE);
    const Conf *conf;
    return bridged && ty_conforms(cx, t, bridged, NULL, &conf) == TY_NO ? TY_NO : TY_CANNOT_TELL;
}

void ck_check_objc(OneCx *cx, const Dcl *d) {
    const char *kind = d->kind == DCL_FUNC ? d->flags & DCL_F_STATIC ? "static method" : "instance method" : d->kind == DCL_INIT ? "initializer" : "property";
    if ((d->kind != DCL_FUNC && d->kind != DCL_INIT && d->kind != DCL_VAR) || !dcl_has_attr(d->ast->attrs, "@objc")) return;
    if (d->kind == DCL_VAR) {
        if (has_counterpart(cx, dcl_type(cx, d)) == TY_NO)
            (void)ck_error(cx, ck_loc(cx, d), "objc_invalid_on_var", "property cannot be marked '@objc' because its type cannot be represented in Objective-C");
        return;
    }
    const DclParam *params;
    uint32_t count;
    if (!dcl_params(cx, d, &params, &count)) return;
    for (uint32_t i = 0; i < count; i++) {
        if (params[i].variadic || has_counterpart(cx, params[i].type) != TY_NO) continue;
        if (count == 1)
            (void)ck_error(cx, ck_loc(cx, d), "objc_invalid_on_func_single_param_type",
                           "%s cannot be marked '@objc' because the type of the parameter cannot be represented in Objective-C", kind);
        else
            (void)ck_error(cx, ck_loc(cx, d), "objc_invalid_on_func_param_type",
                           "%s cannot be marked '@objc' because the type of the parameter %u cannot be represented in Objective-C", kind, i + 1u);
        return;
    }
    const Ty *type = d->kind == DCL_FUNC ? dcl_type(cx, d) : NULL;
    if (!ty_is(type, TY_FUNC)) return;
    /* The handler of an async function takes each part of a tuple as a parameter of its own. */
    const Ty *result = type->as.func.result;
    bool no_counterpart = false;
    if (d->flags & DCL_F_ASYNC && ty_is(result, TY_TUPLE))
        for (uint32_t i = 0; i < result->as.tuple.count; i++) no_counterpart |= has_counterpart(cx, result->as.tuple.elems[i].type) == TY_NO;
    else no_counterpart = has_counterpart(cx, result) == TY_NO;
    if (no_counterpart)
        (void)ck_error(cx, ck_loc(cx, d), "objc_invalid_on_func_result_type", "%s cannot be marked '@objc' because its result type cannot be represented in Objective-C",
                       kind);
}

static bool is_main(const Dcl *d) { return d->ast && (dcl_is_type(d) || d->kind == DCL_EXTENSION) && dcl_has_attr(d->ast->attrs, "@main"); }

void ck_check_main(OneCx *cx, const Dcl *type) {
    if (!is_main(type)) return;
    uint32_t count = 0;
    for (uint32_t i = 0; i < cx->module->file_count; i++) {
        const DclFile *f = dcl_file_of(cx, i);
        for (uint32_t k = 0; f && k < f->top.count; k++) count += is_main(f->top.items[k]);
    }
    if (count > 1) (void)ck_error(cx, ck_loc(cx, type), "attr_ApplicationMain_multiple", "'main' attribute can only apply to one type in a module");
}
