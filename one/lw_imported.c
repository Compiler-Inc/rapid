/*
 * lw_imported.c: members that no header and no interface has a body for. Swift sees an option set, an enum or a typedef of
 * C as a type with a raw value, so the compiler that imports it makes `init(rawValue:)`, `init(_:)` and `rawValue`. A
 * struct of C gets an init with all its fields and one that makes every byte zero. Each
 * file that calls one contains it as a shared hidden function. What they do is measured in what the stock compiler writes.
 */
#include "cbody.h"
#include "lw_foreign.h"
#include "lw_whole.h"
#include "sdk_image.h"

#include <string.h>

static bool unknown(LwFn *f, const char *what) {
    return lw_refuse(f, ONE_WHY_UNKNOWN, ONE_CAP_C_INTEROP, f->b.loc, "a member that importing adds: %s", what);
}

/* The one property of the struct: the raw value, or the object behind a text. */
static const Dcl *only_field(LwFn *f, const Dcl *type) {
    DclList fields;
    if (dcl_fields(f->cx, type, &fields) && fields.count == 1) return fields.items[0];
    unknown(f, "what the type stores");
    return NULL;
}

/* A closed enum has no value but its cases. Its raw value is compared with one after the other. */
static IrValue *is_one_of(LwFn *f, const Dcl *type, IrValue *raw) {
    DclList cases;
    const Ty *core = lw_core_type(f, raw->ty), *int1 = ty_builtin(f->cx, "Int1");
    if (!core || !dcl_cases(f->cx, type, &cases)) { unknown(f, "the cases of an enum"); return NULL; }
    while (raw->ty != core) {
        const Dcl *field = only_field(f, ty_decl(raw->ty));
        if (!field) return NULL;
        raw = irb_field(&f->b, raw, field);
    }
    const char *width = one_printf(f->cx->arena, "%.*s", (int)core->as.builtin.len, core->as.builtin.ptr);
    IrValue *found = irb_int(&f->b, int1, 0);
    for (uint32_t i = 0; i < cases.count; i++) {
        const struct SdkForeign *c = dcl_foreign(f->cx, cases.items[i]);
        if (!c || c->value_kind != 1) { unknown(f, "the number of a case"); return NULL; }
        IrValue *pair[2] = {irb_int(&f->b, core, c->int_value), raw};
        IrValue *either[2] = {found, irb_builtin(&f->b, one_printf(f->cx->arena, "cmp_eq_%s", width), NULL, int1, pair, 2)};
        found = irb_builtin(&f->b, "or_Int1", NULL, int1, either, 2);
    }
    return found;
}

/* `init?(rawValue:)` of an enum. An open one takes any number, as C does. */
static bool enum_from_raw(LwFn *f, const Dcl *type, const Ty *self, IrValue *raw) {
    const Dcl *some = wf_optional_case(f, true), *none = wf_optional_case(f, false);
    const struct SdkForeign *c = dcl_foreign(f->cx, type);
    const Ty *result = lw_type(f, ty_optional(f->cx, self));
    if (!some || !none || !c) return unknown(f, "Optional");
    if (c->flags & SDK_FOREIGN_FROZEN_ENUM) {
        IrValue *known = is_one_of(f, type, raw);
        if (!known) return false;
        IrBlock *yes = irb_block(&f->b), *no = irb_block(&f->b);
        irb_cond_br(&f->b, known, yes, no);
        irb_at(&f->b, no);
        if (!lw_return(f, lw_plain(irb_enum(&f->b, result, none, NULL)))) return false;
        irb_at(&f->b, yes);
    }
    IrValue *value = irb_cast(&f->b, IR_UNCHECKED_BITCAST_OP, raw, lw_type(f, self));
    return lw_return(f, lw_plain(irb_enum(&f->b, result, some, value)));
}

static bool make_init(LwFn *f, const Dcl *init, const Dcl *type, const Ty *self) {
    const IrSig *sig = f->func->sig;
    if (sig->param_count != 2 || !ty_is(lw_param(f, 1).v->ty, TY_METATYPE)) return unknown(f, "the parameters of an init");
    LwVal raw = lw_param(f, 0);
    if (type->kind == DCL_ENUM) return enum_from_raw(f, type, self, raw.v);
    if (init->flags & DCL_F_FAILABLE) return unknown(f, "an init that can fail");
    const Dcl *field = only_field(f, type);
    if (!field) return false;
    const Ty *whole = lw_type(f, self), *part = lw_type(f, dcl_type(f->cx, field));
    raw = lw_to_objc(f, raw, part);
    if (lw_failed(raw, part)) return false;
    IrValue *owned = lw_forward(f, raw);
    return lw_return(f, lw_own(f, irb_struct(&f->b, whole, &owned, 1)));
}

static bool make_raw_value(LwFn *f, const Dcl *var, const Dcl *type) {
    const Ty *raw = lw_type(f, dcl_type(f->cx, var));
    if (f->func->sig->param_count != 1) return unknown(f, "the parameters of a getter");
    IrValue *self = lw_param(f, 0).v;
    if (type->kind == DCL_ENUM) return lw_return(f, lw_plain(irb_cast(&f->b, IR_UNCHECKED_BITCAST_OP, self, raw)));
    const Dcl *field = only_field(f, type);
    if (!field) return false;
    LwVal v = lw_from_objc(f, lw_copy(f, lw_plain(irb_field(&f->b, self, field))), raw);
    return !lw_failed(v, raw) && lw_return(f, v);
}

/* `init()`: every byte is zero. */
static bool make_zero(LwFn *f, const Ty *self) {
    IrValue *zero = irb_builtin(&f->b, "zeroInitializer", NULL, lw_type(f, self), NULL, 0);
    return lw_return(f, lw_own(f, zero));
}

/* A parameter names its field even when the image lists them out of order.
 * A fixed array is one tuple field but its elements take separate slots. */
static bool make_of_fields(LwFn *f, const Dcl *type, const Ty *self, const DclParam *params, uint32_t count) {
    DclList fields;
    const IrSig *sig = f->func->sig;
    const uint32_t end = ir_sig_self(sig);
    if (end == UINT32_MAX || !ty_is(sig->params[end].ty, TY_METATYPE) ||
        !dcl_fields(f->cx, type, &fields) || fields.count != count)
        return unknown(f, "an init that does not have all fields of a struct");
    LwVal *given = ONE_NEW_N(f->cx->arena, LwVal, end);
    uint32_t slot = sig->caller_iso ? 1u : 0u;
    for (uint32_t i = slot; i < end; i++) given[i] = lw_param(f, i);
    IrValue **parts = ONE_NEW_N(f->cx->scratch, IrValue *, count);
    for (uint32_t i = 0; i < count; i++) {
        uint32_t at = 0;
        while (at < count && !sv_eq(params[i].label, fields.items[at]->name)) at++;
        if (at == count || parts[at]) return unknown(f, "which field a parameter of an init sets");
        const Ty *part = lw_type(f, dcl_type(f->cx, fields.items[at]));
        LwVal v;
        if (!ty_known(part) || !lw_gather(f, given, part, sig->params, end, &slot, &v)) return false;
        if (lw_failed(v, part)) return unknown(f, "the type of a field in an init");
        parts[at] = lw_forward(f, v);
    }
    if (slot != end) return unknown(f, "extra arguments of a field init");
    return lw_return(f, lw_own(f, irb_struct(&f->b, lw_type(f, self), parts, count)));
}

/* The domain getter reads the C global named by the error enum attribute. */
static bool make_error_domain(LwFn *f, const Dcl *var, const Dcl *type) {
    const struct SdkForeign *around = dcl_foreign(f->cx, type);
    const char *domain_name = around && around->str_value && around->str_value[0] ? around->str_value : NULL;
    const Dcl *scope = type;
    if (!domain_name) {
        DclList types;
        for (uint32_t i = 0; dcl_member_types(f->cx, type, &types) && i < types.count; i++) {
            const struct SdkForeign *codes = types.items[i]->kind == DCL_ENUM ? dcl_foreign(f->cx, types.items[i]) : NULL;
            if (codes && codes->kind == SDK_FOREIGN_ERROR_ENUM && codes->str_value && codes->str_value[0]) {
                domain_name = codes->str_value;
                scope = types.items[i];
                break;
            }
        }
    }
    const struct SdkForeign *vf = dcl_foreign(f->cx, var);
    const Dcl *named = vf && vf->kind == SDK_FOREIGN_GLOBAL ? var
                     : domain_name ? dcl_library_c_decl(f->cx, scope, sv_from_cstr(domain_name)) : NULL;
    LwVal v;
    if (named && named->kind == DCL_VAR && dcl_type(f->cx, named) == dcl_type(f->cx, var)) {
        return lw_c_global_read(f, named, lw_want(LW_OWNED), &v) && lw_return(f, v);
    }
    return unknown(f, "the variable that holds the domain of an error is not known");
}

/* Is this one of them? Only what an interface has a body for is inlinable. */
bool lw_is_imported_member(OneCx *cx, const Dcl *decl) {
    const Dcl *member = decl->kind == DCL_ACCESSOR ? decl->parent : decl;
    const Dcl *type = dcl_nominal(cx, member);
    if (!type || (type->kind != DCL_STRUCT && type->kind != DCL_ENUM) || (member->flags & DCL_F_INLINABLE))
        return false;
    const struct SdkForeign *tf = dcl_foreign(cx, type), *mf = dcl_foreign(cx, member);
    if (member->flags & DCL_F_STATIC) {
        return tf && tf->kind == SDK_FOREIGN_ERROR_ENUM && type->kind == DCL_STRUCT &&
               decl->kind == DCL_ACCESSOR && decl->acc == DCL_GET && sv_eq_cstr(member->name, "errorDomain") &&
               (!mf || !mf->kind || mf->kind == SDK_FOREIGN_GLOBAL);
    }
    return tf && (!mf || !mf->kind);
}

bool lw_imported_member(IrModule *m, const Dcl *decl, TlEntry entry) {
    const bool is_get = decl->kind == DCL_ACCESSOR && decl->acc == DCL_GET;
    const DclParam *params = NULL;
    uint32_t count = 0;
    const bool known = decl->kind != DCL_INIT || dcl_params(m->cx, decl, &params, &count);
    const Dcl *type = dcl_nominal(m->cx, decl->kind == DCL_ACCESSOR ? decl->parent : decl);
    const struct SdkForeign *c = type ? dcl_foreign(m->cx, type) : NULL;
    const bool error_struct = c && c->kind == SDK_FOREIGN_ERROR_ENUM && type->kind == DCL_STRUCT;
    const bool getter = is_get && (sv_eq_cstr(decl->parent->name, "rawValue") ||
                                   (error_struct && sv_eq_cstr(decl->parent->name, "_nsError")));
    const bool domain_getter = error_struct && is_get && (decl->parent->flags & DCL_F_STATIC) &&
                               sv_eq_cstr(decl->parent->name, "errorDomain");
    const bool init_raw = decl->kind == DCL_INIT && known && count == 1 && sv_eq_cstr(params[0].name, "rawValue");
    const bool init_ns_error = error_struct && decl->kind == DCL_INIT && known && count == 1 &&
                               (sv_eq_cstr(params[0].label, "_nsError") || sv_eq_cstr(params[0].name, "_nsError"));
    LwFn *f = wf_open(m, (TlFuncRef){.decl = decl, .entry = entry}, NULL, one_no_loc(), one_no_loc());
    if (!f) return false;
    bool ok = false;
    if (!known) ok = unknown(f, "the parameters of an init");
    else if (domain_getter) ok = make_error_domain(f, decl->parent, type);
    else if (getter) ok = make_raw_value(f, decl->parent, type);
    else if (c && decl->kind == DCL_INIT && (c->kind == SDK_FOREIGN_STRUCT || (c->kind == SDK_FOREIGN_UNION && !count)))
        ok = count ? make_of_fields(f, type, dcl_self_type(m->cx, type), params, count) : make_zero(f, dcl_self_type(m->cx, type));
    else if (c && decl->kind == DCL_INIT && c->kind == SDK_FOREIGN_UNION && count == 1) {
        const IrSig *sig = f->func->sig;
        const uint32_t end = ir_sig_self(sig);
        const StrView name = params[0].label.len ? params[0].label : params[0].name;
        DclList found = {0};
        const Dcl *field = NULL;
        uint32_t hits = 0;
        if (end == UINT32_MAX || !ty_is(sig->params[end].ty, TY_METATYPE) || !dcl_lookup(m->cx, type, name, &found)) {
            ok = unknown(f, "an init of a union without its field");
        } else {
            for (uint32_t i = 0; i < found.count; i++) {
                if (found.items[i]->kind == DCL_VAR && !(found.items[i]->flags & DCL_F_STATIC)) {
                    field = found.items[i];
                    hits++;
                }
            }
            const struct SdkForeign *fi = hits == 1 ? dcl_foreign(m->cx, field) : NULL;
            const Ty *whole = lw_type(f, dcl_self_type(m->cx, type));
            const Ty *part = hits == 1 ? lw_type(f, dcl_type(m->cx, field)) : NULL;
            uint32_t slot = sig->caller_iso ? 1u : 0u;
            LwVal *given = ONE_NEW_N(m->cx->arena, LwVal, end);
            for (uint32_t i = slot; i < end; i++) given[i] = lw_param(f, i);
            LwVal v;
            if (!fi || fi->kind != SDK_FOREIGN_FIELD || (fi->flags & SDK_FOREIGN_BITFIELD) || fi->offset != 0 ||
                !ty_known(part) || !lw_class(f, whole).trivial || !lw_class(f, part).trivial) {
                ok = unknown(f, "a field of a union that cannot be initialized directly");
            } else if (lw_gather(f, given, part, sig->params, end, &slot, &v)) {
                if (slot != end || lw_failed(v, part)) {
                    ok = unknown(f, "the argument of a union field init");
                } else {
                    IrValue *mem = lw_temp(f, whole);
                    IrValue *zero = irb_builtin(&f->b, "zeroInitializer", NULL, whole, NULL, 0);
                    irb_store(&f->b, zero, mem, IR_F_INIT);
                    IrValue *place = irb_cast(&f->b, IR_UNCHECKED_ADDR_CAST_OP, mem, part);
                    irb_store(&f->b, lw_forward(f, v), place, IR_F_ASSIGN);
                    ok = lw_return(f, lw_own(f, irb_load(&f->b, mem, IR_F_TAKE)));
                }
            }
        }
    }
    else if (init_raw || init_ns_error) ok = make_init(f, decl, type, dcl_self_type(m->cx, type));
    else ok = unknown(f, "neither the raw value nor an init with one");
    return lw_end(f) && ok;
}
