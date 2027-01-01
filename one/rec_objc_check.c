/*
 * rec_objc_check.c: members that Objective-C sees although their declaration has no mark. The declaration tables should
 * have set it. A record without such a member would be wrong without anybody noticing, so the class is refused.
 */
#include "rec_objc.h"
#include "dcl_lists.h"

static bool refuse(OneCx *cx, const Dcl *m, const char *why) {
    return rec_objc_refuse(cx, ONE_WHY_UNKNOWN, m->loc, "%s, but is not marked as visible to Objective-C", why);
}

/* ---- @objcMembers ---- */

/* Said by the class or by a superclass. */
static bool shows_all_members(OneCx *cx, const Dcl *cls, bool *yes) {
    for (*yes = false; cls;) {
        const Ty *up;
        const SdkForeign *header = dcl_foreign(cx, cls);
        if (header && (header->flags & SDK_FOREIGN_OBJC_MEMBERS)) { *yes = true; return true; }
        if (objc_attribute(cx, cls, "objcMembers")) { *yes = true; return true; }
        if (!dcl_superclass(cx, cls, &up)) return false;
        if (up && !ty_decl(up)) return false;
        cls = up ? ty_decl(up) : NULL;
    }
    return true;
}

/* Certainly no type of Objective-C. When in doubt, false. */
static bool is_swift_only(OneCx *cx, const Ty *t);

static bool is_known_any(OneCx *cx, const Dcl *d, const DclKnown *list, size_t count) {
    for (size_t i = 0; i < count; i++) {
        if (dcl_is_known(cx, d, list[i])) return true;
    }
    return false;
}

static bool is_number(OneCx *cx, const Dcl *d) {
    static const DclKnown numbers[] = {
        DCL_K_INT, DCL_K_UINT, DCL_K_INT8, DCL_K_UINT8, DCL_K_INT16, DCL_K_UINT16,
        DCL_K_INT32, DCL_K_UINT32, DCL_K_INT64, DCL_K_UINT64, DCL_K_FLOAT, DCL_K_DOUBLE, DCL_K_CGFLOAT,
    };
    return is_known_any(cx, d, numbers, sizeof numbers / sizeof *numbers);
}

static bool is_typed_pointer(OneCx *cx, const Dcl *d) {
    static const DclKnown ptrs[] = {
        DCL_K_UNSAFE_POINTER, DCL_K_UNSAFE_MUTABLE_POINTER, DCL_K_AUTORELEASING_POINTER,
    };
    return is_known_any(cx, d, ptrs, sizeof ptrs / sizeof *ptrs);
}

static bool is_raw_pointer(OneCx *cx, const Dcl *d) {
    static const DclKnown ptrs[] = {
        DCL_K_OPAQUE_POINTER, DCL_K_UNSAFE_RAW_POINTER, DCL_K_UNSAFE_MUTABLE_RAW_POINTER,
    };
    return is_known_any(cx, d, ptrs, sizeof ptrs / sizeof *ptrs);
}

static bool is_plain_objc_value(OneCx *cx, const Dcl *d) {
    static const DclKnown plain[] = {
        DCL_K_BOOL, DCL_K_SELECTOR, DCL_K_OBJC_BOOL, DCL_K_OPAQUE_POINTER,
        DCL_K_UNSAFE_RAW_POINTER, DCL_K_UNSAFE_MUTABLE_RAW_POINTER, DCL_K_ANY_HASHABLE, DCL_K_STRING,
    };
    return is_number(cx, d) || is_known_any(cx, d, plain, sizeof plain / sizeof *plain);
}

static bool is_collection(OneCx *cx, const Dcl *d) {
    static const DclKnown cols[] = {DCL_K_ARRAY, DCL_K_DICTIONARY, DCL_K_SET};
    return is_known_any(cx, d, cols, sizeof cols / sizeof *cols);
}

static bool class_is_objc(OneCx *cx, const Dcl *cls) {
    const GenSig *sig;
    if (dcl_sig(cx, cls, &sig) && sig && sig->param_count > 0) return false;
    if ((cls->flags & DCL_F_OBJC) || dcl_foreign(cx, cls)) return true;
    if (cls->kind == DCL_ACTOR) return false;
    bool has_root = true;
    return !objc_has_objc_root(cx, cls, &has_root) || has_root;
}

static bool is_unbridged_value(OneCx *cx, const Ty *t) {
    const Dcl *bridgeable = dcl_known(cx, DCL_K_OBJC_BRIDGEABLE);
    const Conf *conf;
    return bridgeable && ty_conforms(cx, t, bridgeable, NULL, &conf) == TY_NO;
}

static bool is_untyped_error(OneCx *cx, const Ty *t) {
    const Dcl *error = dcl_known(cx, DCL_K_ERROR);
    return !error || !ty_known(t) ||
           (t->kind == TY_EXIST && t->as.exist.proto_count == 1 && !t->as.exist.superclass &&
            !t->as.exist.req_count && t->as.exist.protos[0] == error);
}

static bool can_be_objc_object(OneCx *cx, const Ty *t, bool allow_number) {
    if (!ty_known(t)) return true;
    switch (t->kind) {
        case TY_SELF: return true;
        case TY_METATYPE:
        case TY_EXIST_META:
        case TY_EXIST:
            return !is_swift_only(cx, t);
        case TY_NOMINAL: {
            const Dcl *d = t->as.nominal.decl;
            if (!d) return true;
            if (d->kind == DCL_CLASS || d->kind == DCL_ACTOR) return class_is_objc(cx, d);
            if (is_collection(cx, d)) return !is_swift_only(cx, t);
            if (dcl_is_known(cx, d, DCL_K_STRING) || dcl_is_known(cx, d, DCL_K_ANY_HASHABLE)) return true;
            if (is_number(cx, d) || dcl_is_known(cx, d, DCL_K_BOOL)) return allow_number;
            if (dcl_is_known(cx, d, DCL_K_OPTIONAL)) return false;
            if (d->kind == DCL_STRUCT || d->kind == DCL_ENUM) {
                if (dcl_foreign(cx, d)) return allow_number && !is_unbridged_value(cx, t);
                if (d->flags & DCL_F_OBJC) return false;
                return !is_unbridged_value(cx, t);
            }
            return true;
        }
        default:
            return false;
    }
}

static bool is_swift_only_exist(OneCx *cx, const Ty *t, bool allow_error) {
    if (t->as.exist.req_count > 0) return true;
    if (t->as.exist.superclass && is_swift_only(cx, t->as.exist.superclass)) return true;
    uint32_t errors = 0, others = 0;
    for (uint32_t i = 0; i < t->as.exist.proto_count; i++) {
        const Dcl *p = t->as.exist.protos[i];
        if (p->flags & DCL_F_MARKER) continue;
        if (allow_error && dcl_is_known(cx, p, DCL_K_ERROR)) { errors++; continue; }
        if (!objc_is_objc_protocol(cx, p)) return true;
        others++;
    }
    return errors > 0 && (others > 0 || t->as.exist.superclass != NULL);
}

static bool is_swift_only(OneCx *cx, const Ty *t) {
    if (!ty_known(t) || ty_is_void(t)) return false;
    switch (t->kind) {
        case TY_PARAM:
        case TY_OPAQUE:
        case TY_PACK:
        case TY_PACK_EXPANSION:
        case TY_OPENED:
        case TY_TUPLE:
            return true;
        case TY_SELF:
            return false;
        case TY_METATYPE:
        case TY_EXIST_META: {
            const Ty *inner = t->as.inner;
            if (!ty_known(inner) || inner->kind == TY_SELF) return false;
            if (inner->kind == TY_EXIST) {
                if (!inner->as.exist.any_object && !inner->as.exist.superclass && !inner->as.exist.proto_count) return true;
                return is_swift_only_exist(cx, inner, false);
            }
            if (inner->kind == TY_NOMINAL) {
                const Dcl *d = inner->as.nominal.decl;
                return !d || d->kind != DCL_CLASS || !class_is_objc(cx, d);
            }
            return true;
        }
        case TY_EXIST:
            return is_swift_only_exist(cx, t, true);
        case TY_FUNC: {
            const TyFunc *f = &t->as.func;
            if (f->async || f->thrown) return true;
            if (!ty_is_void(f->result) && is_swift_only(cx, f->result)) return true;
            for (uint32_t i = 0; i < f->param_count; i++) {
                if (f->params[i].variadic || f->params[i].own == TY_OWN_INOUT ||
                    ty_is_void(f->params[i].type) || is_swift_only(cx, f->params[i].type)) return true;
            }
            return false;
        }
        case TY_NOMINAL: {
            const Dcl *d = t->as.nominal.decl;
            if (!d) return false;
            if (dcl_is_known(cx, d, DCL_K_OPTIONAL) && t->as.nominal.arg_count == 1) {
                const Ty *inner = t->as.nominal.args[0];
                if (!ty_known(inner)) return false;
                if (inner->kind == TY_FUNC) return is_swift_only(cx, inner);
                const Dcl *id = inner->kind == TY_NOMINAL ? inner->as.nominal.decl : NULL;
                if (id && (is_typed_pointer(cx, id) || is_raw_pointer(cx, id))) return is_swift_only(cx, inner);
                return !can_be_objc_object(cx, inner, false);
            }
            if (is_collection(cx, d)) {
                for (uint32_t i = 0; i < t->as.nominal.arg_count; i++) {
                    if (!can_be_objc_object(cx, t->as.nominal.args[i], true)) return true;
                }
                return false;
            }
            if (is_typed_pointer(cx, d) && t->as.nominal.arg_count == 1) {
                const Ty *pointee = t->as.nominal.args[0];
                if (!ty_known(pointee)) return false;
                if (is_swift_only(cx, pointee)) return true;
                const Dcl *pd = pointee->kind == TY_NOMINAL ? pointee->as.nominal.decl : NULL;
                if (pd && (pd->kind == DCL_STRUCT || pd->kind == DCL_ENUM) &&
                    !dcl_foreign(cx, pd) && !(pd->flags & DCL_F_OBJC) &&
                    !is_number(cx, pd) && !dcl_is_known(cx, pd, DCL_K_BOOL) &&
                    !dcl_is_known(cx, pd, DCL_K_SELECTOR) && !dcl_is_known(cx, pd, DCL_K_OBJC_BOOL) &&
                    !is_typed_pointer(cx, pd) && !is_raw_pointer(cx, pd)) return true;
                return false;
            }
            if (is_plain_objc_value(cx, d)) return false;
            if (d->kind == DCL_CLASS || d->kind == DCL_ACTOR) return !class_is_objc(cx, d);
            if (d->kind == DCL_STRUCT || d->kind == DCL_ENUM) {
                if ((d->flags & DCL_F_OBJC) || dcl_foreign(cx, d)) return false;
                return is_unbridged_value(cx, t);
            }
            return false;
        }
        default:
            return false;
    }
}

static bool params_cannot_be_shown(OneCx *cx, const TyFunc *f) {
    for (uint32_t i = 0; i < f->param_count; i++) {
        if (f->params[i].variadic || f->params[i].own == TY_OWN_INOUT ||
            ty_is_void(f->params[i].type) || is_swift_only(cx, f->params[i].type)) return true;
    }
    return false;
}

static bool cannot_be_shown(OneCx *cx, const Dcl *body, const Dcl *cls, const Dcl *m) {
    const GenSig *own, *outer;
    if (dl_is_operator(m)) return true;
    if (body->kind == DCL_EXTENSION) {
        if (body->ast && body->ast->kind == DECL_EXTENSION && body->ast->as.type_decl.where_clause.req_count > 0) return true;
        if (dcl_sig(cx, cls, &outer) && outer && outer->param_count > 0) return true;
    }
    if (dcl_sig(cx, m, &own) && dcl_sig(cx, m->parent, &outer) && own != outer) return true;      /* generic */
    const Ty *type = dcl_type(cx, m);
    if (!ty_known(type)) return false;
    if (m->kind == DCL_VAR) return (m->flags & (DCL_F_ASYNC | DCL_F_THROWS)) || is_swift_only(cx, type);
    if (!ty_is(type, TY_FUNC)) return false;
    const TyFunc *f = &type->as.func;
    if (m->kind == DCL_SUBSCRIPT) {
        if ((m->flags & (DCL_F_ASYNC | DCL_F_THROWS)) || f->async || f->thrown || f->param_count != 1) return true;
        return params_cannot_be_shown(cx, f) || is_swift_only(cx, f->result);
    }
    if (m->kind == DCL_INIT) {
        if (f->async) return true;
        if (f->thrown && !is_untyped_error(cx, f->thrown)) return true;
        const DclParam *params;
        uint32_t count;
        if (dcl_params(cx, m, &params, &count) && objc_takes_nothing(m, params, count)) return false;
        return params_cannot_be_shown(cx, f);
    }
    if (params_cannot_be_shown(cx, f)) return true;
    if (f->thrown && !is_untyped_error(cx, f->thrown)) return true;
    if (f->async) {
        if (f->result->kind == TY_SELF) return true;
        if (f->result->kind == TY_TUPLE) {
            for (uint32_t i = 0; i < f->result->as.tuple.count; i++) {
                const Ty *el = f->result->as.tuple.elems[i].type;
                if (el->kind == TY_SELF || ty_is_void(el) || is_swift_only(cx, el)) return true;
            }
            return false;
        }
        return !ty_is_void(f->result) && is_swift_only(cx, f->result);
    }
    if (!ty_is_void(f->result)) {
        const Dcl *rd = f->result->kind == TY_NOMINAL ? f->result->as.nominal.decl : NULL;
        if (f->thrown) {
            if (f->result->kind != TY_FUNC && !can_be_objc_object(cx, f->result, false)) return true;
            if (is_swift_only(cx, f->result)) return true;
        } else if ((!rd || !dcl_is_known(cx, rd, DCL_K_NEVER)) && is_swift_only(cx, f->result)) {
            return true;
        }
    }
    return false;
}

/* ---- One member ---- */

bool objc_check_unmarked(OneCx *cx, const Dcl *body, const Dcl *m, const ObjcWanted *wanted) {
    if (m->kind != DCL_FUNC && m->kind != DCL_INIT && m->kind != DCL_VAR && m->kind != DCL_SUBSCRIPT) return true;
    const Dcl *cls = dcl_is_type(body) ? body : dcl_nominal(cx, body), *from;
    bool all;
    if (!cls || (cls->kind != DCL_CLASS && cls->kind != DCL_ACTOR) || objc_attribute(cx, m, "nonobjc")) return true;
    if (!objc_source_of_name(cx, m, wanted, &from)) return refuse(cx, m, "a member may repeat one of Objective-C");
    if (from && (objc_is_seen(from) || dcl_foreign(cx, from))) return refuse(cx, m, "a member repeats one of Objective-C");
    if (!shows_all_members(cx, cls, &all)) return refuse(cx, m, "a member may belong to a class with @objcMembers");
    if (!all || m->access <= DCL_FILEPRIVATE || (body->ast && objc_attribute(cx, body, "nonobjc"))) return true;
    return cannot_be_shown(cx, body, cls, m) || refuse(cx, m, "a member belongs to a class with @objcMembers");
}
