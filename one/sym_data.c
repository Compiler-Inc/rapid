/*
 * sym_data.c: names of storage and of records.
 */
#include "sym_priv.h"

#include "sdk_image.h"

#include <string.h>

/* ---- Globals ---- */

/* The name that a header or `@_silgen_name` gives. */
static const char *given_name(OneCx *cx, const Dcl *var) {
    const struct SdkForeign *c = dcl_foreign(cx, var);
    if (c) return c->kind == SDK_FOREIGN_GLOBAL && c->c_name && c->c_name[0] ? c->c_name : NULL;
    StrView text = sym_attr_text(var, "@_silgen_name");
    return text.len ? one_printf(cx->module->arena, "%.*s", (int)text.len, text.ptr) : NULL;
}

static const char *variable_name(OneCx *cx, const Dcl *var, const char *what, const char *suffix, uint32_t tag) {
    if (!var || var->kind != DCL_VAR) return NULL;
    SymKey key = sym_key(var, NULL, 0, tag);
    const char *known = sym_known(cx, key);
    if (known) return known;
    SymM *m = sym_begin(cx);
    sym_put_variable(m, var, what, suffix, tag != SYM_N_ADDRESSOR);
    return sym_keep(cx, key, sym_end(m));
}

const char *sym_global(OneCx *cx, const Dcl *var) {
    if (!var || var->kind != DCL_VAR) return NULL;
    if (dcl_foreign(cx, var) || sym_has_attr(var, "@_silgen_name")) return given_name(cx, var);
    return variable_name(cx, var, "p", "", SYM_N_GLOBAL);
}

/* Its name does not say that the variable is static. */
const char *sym_global_addressor(OneCx *cx, const Dcl *var) {
    if (!var || dcl_foreign(cx, var)) return NULL;
    return variable_name(cx, var, "au", "", SYM_N_ADDRESSOR);
}

static bool binds(const AstPattern *p, StrView name) {
    if (!p) return false;
    switch (p->kind) {
    case PAT_IDENT: return sv_eq(p->as.ident.name, name);
    case PAT_VALUE_BINDING: return binds(p->as.binding.inner, name);
    case PAT_TUPLE:
        for (uint32_t i = 0; i < p->as.tuple.elem_count; i++)
            if (binds(p->as.tuple.elems[i].pat, name)) return true;
        return false;
    default: return false;
    }
}

/* Every variable that the pattern binds, in order. They share everything but the name with `var`. */
static void put_pattern_names(SymM *m, const AstPattern *p, const Dcl *var) {
    switch (p->kind) {
    case PAT_IDENT:
        sym_put_name_as(m, var, p->as.ident.name);
        sym_put(m, "_");
        return;
    case PAT_VALUE_BINDING: put_pattern_names(m, p->as.binding.inner, var); return;
    case PAT_TUPLE:
        for (uint32_t i = 0; i < p->as.tuple.elem_count; i++) put_pattern_names(m, p->as.tuple.elems[i].pat, var);
        return;
    case PAT_WILDCARD: return;
    default: m->bad = true; return;
    }
}

/* One function and one token initialize all variables of a pattern. */
static const char *once_name(OneCx *cx, const Dcl *var, const char *suffix, uint32_t tag) {
    if (!var || var->kind != DCL_VAR || dcl_foreign(cx, var)) return NULL;
    SymKey key = sym_key(var, NULL, 0, tag);
    const char *known = sym_known(cx, key);
    if (known) return known;
    SymM *m = sym_begin(cx);
    sym_put_context(m, var);
    const AstPattern *pattern = NULL;
    if (var->ast && (var->ast->kind == DECL_VAR || var->ast->kind == DECL_LET))
        for (uint32_t i = 0; i < var->ast->as.var_decl.binding_count && !pattern; i++)
            if (binds(var->ast->as.var_decl.bindings[i].pattern, var->name))
                pattern = var->ast->as.var_decl.bindings[i].pattern;
    if (pattern) {
        put_pattern_names(m, pattern, var);
    } else if (!var->ast) {
        sym_put_name(m, var);       /* made by the compiler: one variable */
        sym_put(m, "_");
    } else {
        m->bad = true;
    }
    sym_put(m, suffix);
    return sym_keep(cx, key, sym_end(m));
}

const char *sym_global_once(OneCx *cx, const Dcl *var) { return once_name(cx, var, "WZ", SYM_N_ONCE); }
const char *sym_global_token(OneCx *cx, const Dcl *var) { return once_name(cx, var, "Wz", SYM_N_TOKEN); }

const char *sym_field_offset(OneCx *cx, const Dcl *field) {
    if (!field || (field->flags & DCL_F_STATIC) || dcl_foreign(cx, field)) return NULL;
    return variable_name(cx, field, "p", "Wvd", SYM_N_FIELD);
}

/* ---- Records ---- */

/* A generic type has a pattern instead, and a class from a header an Objective-C class. */
static const char *metadata_name(OneCx *cx, const Dcl *type, bool generic, uint32_t tag, const char *suffix) {
    const GenSig *sig;
    if (!type || !dcl_is_type(type) || !dcl_sig(cx, type, &sig) || (sig != NULL) != generic) return NULL;
    if (type->kind == DCL_CLASS && dcl_foreign(cx, type) && dcl_foreign(cx, type)->kind == SDK_FOREIGN_OBJC_CLASS) return NULL;
    SymKey key = sym_key(type, NULL, 0, tag);
    const char *known = sym_known(cx, key);
    if (known) return known;
    SymM *m = sym_begin(cx);
    sym_put_nominal(m, type);
    sym_put(m, suffix);
    return sym_keep(cx, key, sym_end(m));
}

const char *sym_metadata(OneCx *cx, const Dcl *type) { return metadata_name(cx, type, false, SYM_N_METADATA, "N"); }

const char *sym_metadata_accessor(OneCx *cx, const Dcl *type) {
    if (!type || !dcl_is_type(type)) return NULL;
    if (type->kind == DCL_CLASS && dcl_foreign(cx, type) && dcl_foreign(cx, type)->kind == SDK_FOREIGN_OBJC_CLASS) return NULL;
    SymKey key = sym_key(type, NULL, 0, SYM_N_METADATA_ACCESSOR);
    const char *known = sym_known(cx, key);
    if (known) return known;
    SymM *m = sym_begin(cx);
    sym_put_nominal(m, type);
    sym_put(m, "Ma");
    return sym_keep(cx, key, sym_end(m));
}

bool sym_may_change_above(OneCx *cx, const Dcl *type) {
    const Ty *up;
    for (const Dcl *d = type; d && d->kind == DCL_CLASS && !dcl_foreign(cx, d); d = up ? ty_decl(up) : NULL) {
        if (dcl_has_resilient_metadata(cx, d) && dcl_module_of(d) != dcl_module_of(type)) return true;
        if (!dcl_superclass(cx, d, &up)) return false;
    }
    return false;
}

bool sym_is_linked_late(OneCx *cx, const Dcl *cls, bool *yes) {
    const Ty *up;
    const GenSig *sig;
    *yes = sym_may_change_above(cx, cls);
    for (const Dcl *d = cls; !*yes && !dcl_foreign(cx, d);) {
        if (!dcl_superclass(cx, d, &up)) return false;
        if (!up) return true;
        if (!(d = ty_decl(up)) || !dcl_sig(cx, d, &sig)) return false;
        *yes = sig && !dcl_foreign(cx, d);
    }
    return true;
}

bool sym_has_pattern(OneCx *cx, const Dcl *type) {
    const GenSig *sig;
    return !dcl_sig(cx, type, &sig) || sig || sym_may_change_above(cx, type);
}

const char *sym_metadata_pattern(OneCx *cx, const Dcl *type) {
    const GenSig *sig;
    if (!type || !dcl_sig(cx, type, &sig) || !sym_has_pattern(cx, type)) return NULL;
    return metadata_name(cx, type, sig != NULL, SYM_N_PATTERN, "MP");
}

const char *sym_class_stub(OneCx *cx, const Dcl *cls) { return metadata_name(cx, cls, false, SYM_N_CLASS_STUB, "Ms"); }

static const char *conformance_name(OneCx *cx, const DclConf *conf, const char *suffix, uint32_t tag) {
    if (!conf) return NULL;
    SymKey key = sym_key(conf, NULL, 0, tag);
    const char *known = sym_known(cx, key);
    if (known) return known;
    SymM *m = sym_begin(cx);
    sym_put_conformance(m, conf, false);
    sym_put(m, suffix);
    return sym_keep(cx, key, sym_end(m));
}

const char *sym_conformance(OneCx *cx, const DclConf *conf) {
    return conformance_name(cx, conf, "Mc", SYM_N_CONFORMANCE);
}

/* The conformances that one question has come to. Each is looked at once, also where many protocols lead to it: a TY_YES ends
 * the question, and what cannot be told was handed on when it was met. So the second time nothing is new. */
typedef struct Reached { ONE_VEC(const DclConf *) confs; } Reached;

static bool is_new(OneCx *cx, Reached *seen, const DclConf *conf) {
    for (uint32_t i = 0; i < seen->confs.count; i++) if (seen->confs.items[i] == conf) return false;
    *ONE_PUSH(cx->scratch, &seen->confs) = conf;
    return true;
}

static TyAnswer has_pattern(SymM *m, const DclConf *conf, Reached *seen);

static TyAnswer conf_varies(SymM *m, const Conf *c, Reached *seen) {
    while (c && c->kind == CONF_INHERITED) c = c->base;
    if (!c) return TY_CANNOT_TELL;
    switch (c->kind) {
    case CONF_CONCRETE: return c->stated ? has_pattern(m, c->stated, seen) : TY_CANNOT_TELL;
    case CONF_ABSTRACT: return TY_YES;
    case CONF_SELF:
    case CONF_MARKER: return TY_NO;
    default: return TY_CANNOT_TELL;
    }
}

/* A protocol of another module may get more requirements, so that only the runtime can lay out a table for it: except
 * where the module of the protocol states the conformance itself, for a type that is not generic. */
static bool is_resilient(OneCx *cx, const DclConf *conf) {
    if (!(conf->proto->flags & DCL_F_RESILIENT)) return false;
    const Dcl *module = dcl_module_of(conf->where);
    return module != dcl_module_of(conf->proto) || (module != dcl_this_module(cx) && conf->sig);
}

bool sym_conditions(OneCx *cx, const DclConf *conf, const SymCondition **out, uint32_t *count) {
    const GenSig *sig = conf->sig, *own;
    *out = NULL;
    *count = 0;
    if (!sig) return true;
    if (!dcl_sig(cx, conf->type, &own)) return false;
    ONE_VEC(SymCondition) all = {0};
    SymM *m = sym_begin(cx);
    uint32_t place = 0;
    for (uint32_t i = 0; i < sig->req_count; i++) {
        const GenReq *r = &sig->reqs[i];
        if (r->kind != GEN_CONFORMS) continue;
        const uint32_t at = place++;
        if (r->proto->flags & (DCL_F_MARKER | DCL_F_OBJC) || dcl_foreign(cx, r->proto) || sym_req_holds(m, r, own)) continue;
        *ONE_PUSH(cx->arena, &all) = (SymCondition){r, at};
    }
    const bool sure = !m->bad;
    sym_end(m);
    *out = all.items;
    *count = all.count;
    return sure;
}

/* Whether the entries depend on the arguments of the type. Then the symbol is that of a pattern for tables. */
static TyAnswer has_pattern(SymM *m, const DclConf *conf, Reached *seen) {
    OneCx *cx = m->cx;
    if (!is_new(cx, seen, conf)) return TY_NO;
    if (is_resilient(cx, conf)) return TY_YES;
    const GenSig *type_sig;
    if (!conf->sig) return TY_NO;
    if (!dcl_sig(cx, conf->type, &type_sig)) return TY_CANNOT_TELL;
    for (uint32_t i = 0; i < conf->sig->req_count; i++) {
        const GenReq *r = &conf->sig->reqs[i];
        if (r->kind == GEN_CONFORMS && !(r->proto->flags & (DCL_F_MARKER | DCL_F_OBJC)) && !sym_req_holds(m, r, type_sig))
            return TY_YES;
    }
    const DclReq *reqs;
    uint32_t count;
    if (!dcl_requirements(cx, conf->proto, &reqs, &count)) return TY_CANNOT_TELL;
    const Conf *self = NULL;
    TyAnswer answer = TY_NO;
    for (uint32_t i = 0; i < count && answer != TY_YES; i++) {
        if (reqs[i].kind == DCL_REQ_FUNC) continue;
        if (!self && ty_conforms(cx, dcl_self_type(cx, conf->type), conf->proto, conf->sig, &self) != TY_YES)
            return TY_CANNOT_TELL;
        TyAnswer one;
        if (reqs[i].kind == DCL_REQ_ASSOC_TYPE) {
            const Ty *t = ty_witness_type(cx, self, reqs[i].decl, conf->sig);
            one = !ty_known(t) ? TY_CANNOT_TELL : ty_is_dependent(t) ? TY_YES : TY_NO;
        } else if (reqs[i].proto->flags & (DCL_F_MARKER | DCL_F_OBJC)) {
            continue;
        } else {
            one = conf_varies(m, ty_witness_conf(cx, self, reqs[i].subject, reqs[i].proto, conf->sig), seen);
        }
        if (one != TY_NO) answer = one;
    }
    return answer;
}

/* NULL also where there is no symbol: the table of a resilient conformance is only a part of its record, and a pattern is
 * not exported. */
const char *sym_witness_table(OneCx *cx, const DclConf *conf) {
    if (!conf || is_resilient(cx, conf) || (conf->where == conf->type && dcl_foreign(cx, conf->type))) return NULL;
    /* A concrete associated type can itself need a table completed at run time.
     * The enclosing generic conformance then has a pattern even if none of its
     * own arguments appear in the witness. A nongeneric type still has one table. */
    const TyAnswer whole = conf->sig ? sym_table_is_whole(cx, conf) : TY_YES;
    if (whole == TY_CANNOT_TELL || (whole == TY_NO && dcl_module_of(conf->where) != dcl_this_module(cx))) return NULL;
    return conformance_name(cx, conf, whole == TY_NO ? "Wp" : "WP", SYM_N_WITNESS_TABLE);
}

/* Whether the runtime has to complete the table. That goes further than has_pattern: a table for Int has one in it for the
 * indices of its words, Range<Int>, which is conditional. A conformance that leads back to itself is no reason. */
static TyAnswer is_completed(OneCx *cx, const DclConf *conf, Reached *seen) {
    if (!is_new(cx, seen, conf)) return TY_NO;
    const GenSig *type_sig;
    const DclReq *reqs;
    const Conf *self;
    uint32_t count;
    if (is_resilient(cx, conf)) return TY_YES;
    if (!dcl_sig(cx, conf->type, &type_sig)) return TY_CANNOT_TELL;
    TyAnswer answer = TY_NO;
    if (conf->sig) {
        SymM *m = sym_begin(cx);
        for (uint32_t i = 0; i < conf->sig->req_count && answer == TY_NO; i++) {
            const GenReq *r = &conf->sig->reqs[i];
            if (r->kind == GEN_CONFORMS && !(r->proto->flags & (DCL_F_MARKER | DCL_F_OBJC)) && !sym_req_holds(m, r, type_sig))
                answer = m->bad ? TY_CANNOT_TELL : TY_YES;
        }
        sym_end(m);
        if (answer == TY_YES) return TY_YES;
    }
    if (!dcl_requirements(cx, conf->proto, &reqs, &count) ||
        ty_conforms(cx, dcl_self_type(cx, conf->type), conf->proto, conf->sig, &self) != TY_YES) return TY_CANNOT_TELL;
    for (uint32_t i = 0; i < count; i++) {
        /* A concrete subclass can inherit a table whose associated type
         * still depends on the superclass's generic parameters. */
        if (reqs[i].kind == DCL_REQ_ASSOC_TYPE && conf->sig) {
            const Ty *t = ty_witness_type(cx, self, reqs[i].decl, conf->sig);
            if (!ty_known(t)) answer = TY_CANNOT_TELL;
            else if (ty_is_dependent(t)) return TY_YES;
        }
        if ((reqs[i].kind != DCL_REQ_BASE && reqs[i].kind != DCL_REQ_ASSOC_CONF) ||
            (reqs[i].proto->flags & (DCL_F_MARKER | DCL_F_OBJC))) continue;
        const Conf *c = ty_witness_conf(cx, self, reqs[i].subject, reqs[i].proto, conf->sig);
        while (c && c->kind == CONF_INHERITED) c = c->base;
        TyAnswer one = !c ? TY_CANNOT_TELL : c->kind == CONF_ABSTRACT ? TY_YES : c->kind == CONF_SELF ? TY_NO :
                       c->kind == CONF_CONCRETE && c->stated ? is_completed(cx, c->stated, seen) : TY_CANNOT_TELL;
        if (one == TY_YES) return TY_YES;
        if (one != TY_NO) answer = one;
    }
    return answer;
}

TyAnswer sym_table_is_whole(OneCx *cx, const DclConf *conf) {
    static const char *const kTexts[] = {[TY_YES] = "whole", [TY_NO] = "completed", [TY_CANNOT_TELL] = "not known"};
    const SymKey key = sym_key(conf, NULL, 0, SYM_N_TABLE_FORM);
    const char *known = sym_known(cx, key);
    if (!known) {
        SymM *m = sym_begin(cx);
        TyAnswer completed = has_pattern(m, conf, &(Reached){0});        /* one table for each type */
        if (m->bad) completed = TY_CANNOT_TELL;
        sym_end(m);
        if (completed == TY_NO) completed = is_completed(cx, conf, &(Reached){0});
        known = sym_keep(cx, key, kTexts[completed == TY_YES ? TY_NO : completed == TY_NO ? TY_YES : TY_CANNOT_TELL]);
    }
    return !known ? TY_CANNOT_TELL : *known == 'w' ? TY_YES : *known == 'c' ? TY_NO : TY_CANNOT_TELL;
}

const char *sym_metadata_access(OneCx *cx, const Ty *type) {
    if (!type || type->flags & (TY_HAS_LOWERED | TY_HAS_OPENED | TY_HAS_PACK_ELEMENT)) return NULL;
    SymM *m = sym_begin(cx);
    sym_put_type(m, type, NULL);
    sym_put(m, "Ma");
    return sym_end(m);
}

/* The type may be an instance of a generic one; the conformance is the one that the source states. */
const char *sym_witness_table_access(OneCx *cx, const Conf *conf) {
    if (!conf || conf->kind != CONF_CONCRETE || !conf->stated || ty_is_dependent(conf->type)) return NULL;
    SymM *m = sym_begin(cx);
    sym_put_type(m, conf->type, NULL);
    sym_put_conformance(m, conf->stated, false);
    sym_put(m, "Wl");
    return sym_end(m);
}

/* Objective-C has records of its own for the protocols it sees, and marker protocols have none. */
const char *sym_protocol(OneCx *cx, const Dcl *proto) {
    if (!proto || proto->kind != DCL_PROTOCOL || proto->flags & (DCL_F_OBJC | DCL_F_MARKER) || dcl_foreign(cx, proto))
        return NULL;
    SymM *m = sym_begin(cx);
    sym_put_protocol(m, proto);
    sym_put(m, "Mp");
    return sym_end(m);
}

/* The names of an associated type below Self, each with its protocol. */
void sym_put_requirement_path(SymM *m, const Ty *t) {
    if (t->kind != TY_ASSOC) {
        if (t->kind != TY_PARAM) m->bad = true;
        return;
    }
    const Ty *base = t->as.assoc.base;
    sym_put_requirement_path(m, base);
    const Dcl *proto = dcl_nominal(m->cx, t->as.assoc.assoc);
    sym_put_source_ident(m, t->as.assoc.assoc->name);
    if (proto) sym_put_nominal(m, proto);
    else m->bad = true;
    if (base->kind != TY_ASSOC) sym_put(m, "_");
}

const char *sym_requirement(OneCx *cx, const Dcl *proto, const DclReq *req) {
    if (!proto || proto->kind != DCL_PROTOCOL || !req) return NULL;
    if (req->kind == DCL_REQ_FUNC) return sym_method_descriptor(cx, req->decl, true);
    SymM *m = sym_begin(cx);
    switch (req->kind) {
    case DCL_REQ_ASSOC_TYPE:
        sym_put_source_ident(m, req->decl->name);
        sym_put_nominal(m, proto);
        sym_put(m, "Tl");
        break;
    case DCL_REQ_ASSOC_CONF:
        sym_put_nominal(m, proto);
        sym_put_requirement_path(m, req->subject);
        sym_put_protocol(m, req->proto);
        sym_put(m, "Tn");
        break;
    case DCL_REQ_BASE:
        sym_put_nominal(m, proto);
        sym_put_protocol(m, req->proto);
        sym_put(m, "Tb");
        break;
    case DCL_REQ_FUNC: break;
    }
    return sym_end(m);
}

const char *sym_enum_case(OneCx *cx, const Dcl *the_case) {
    if (!the_case || the_case->kind != DCL_CASE) return NULL;
    const Dcl *owner = dcl_nominal(cx, the_case);
    if (owner && ((owner->flags & DCL_F_OBJC) || dcl_foreign(cx, owner))) return NULL;
    SymM *m = sym_begin(cx);
    sym_put_entity(m, the_case, TL_ENTRY_CASE);
    sym_put(m, "WC");
    return sym_end(m);
}

/* One descriptor has all `some` types of a declaration. */
const char *sym_opaque_descriptor(OneCx *cx, const Dcl *owner, uint32_t index) {
    if (!owner || index >= dcl_opaque_count(cx, owner)) return NULL;
    SymM *m = sym_begin(cx);
    sym_put_entity(m, sym_storage_of(owner), TL_ENTRY_SELF);
    sym_put(m, "QOMQ");
    return sym_end(m);
}

/* ---- Objective-C classes ---- */

/* The name that a header or an attribute gives a class or protocol for the Objective-C runtime; NULL if there is none.
 * False: not known. */
bool sym_given_name(OneCx *cx, const Dcl *cls, const char **out) {
    const struct SdkForeign *c = dcl_foreign(cx, cls);
    *out = NULL;
    if (c) {
        if (c->kind == SDK_FOREIGN_OBJC_CLASS || c->kind == SDK_FOREIGN_OBJC_PROTOCOL) *out = c->c_name;
        return *out && **out;
    }
    static const char *const kAttrs[] = {"@objc", "@_objcRuntimeName"};
    for (size_t i = 0; i < sizeof(kAttrs) / sizeof(*kAttrs); i++)
        for (uint32_t k = 0; cls->ast && k < cls->ast->attrs.count; k++) {
            const AstAttr *a = &cls->ast->attrs.items[k];
            if (!sv_eq_cstr(a->name, kAttrs[i]) || !a->raw_args.len) continue;
            *out = sym_plain_arg(cx, a->raw_args);
            return *out != NULL;
        }
    return true;
}

/* The name that the runtime knows the class by. */
static const char *runtime_name(OneCx *cx, const Dcl *cls) {
    const char *given;
    if (!sym_given_name(cx, cls, &given)) return NULL;
    if (given) return given;
    return sym_old_class(cx, cls, false);
}

const char *sym_objc_class(OneCx *cx, const Dcl *cls) {
    if (!cls || (cls->kind != DCL_CLASS && cls->kind != DCL_ACTOR)) return NULL;
    SymKey key = sym_key(cls, NULL, 0, SYM_N_OBJC_CLASS);
    const char *known = sym_known(cx, key);
    if (known) return known;
    const char *name = runtime_name(cx, cls);
    return name ? sym_keep(cx, key, one_printf(cx->module->arena, "OBJC_CLASS_$_%s", name)) : NULL;
}
