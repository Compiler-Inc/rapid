/*
 * conf_facts.c: derived members. conf_synth.h finds which conformances need them and writes them as syntax trees, for
 * all files at once; this answers what the trees do not say and puts the results into the types.
 */
#include "conf_synth.h"
#include "dcl_in.h"
#include "expand.h"
#include "expand_internal.h"
#include "ty_table.h"

#include <stdlib.h>
#include <string.h>

/* An extension that a macro made. It is entered with the members only, so it has no Dcl yet. */
typedef struct MadeExtension {
    const AstDecl *ast;
    uint32_t file;
} MadeExtension;

/* What is asked again after the members of all files are entered. */
typedef struct LaterPart {
    ConfPart part;
    uint32_t file;
} LaterPart;

struct DeriveLater { ONE_VEC(LaterPart) parts; };

typedef struct DeriveFacts {
    OneCx *cx;
    const DsFacts *passes;
    ONE_VEC(MadeExtension) made;    /* by address */
    ONE_VEC(uint32_t) supplied;     /* by Dcl.id of a protocol, see supplied_by */
    ONE_VEC(uint32_t) supplied_certain; /* subset guaranteed unconditionally, see supplied_by */
} DeriveFacts;

static int by_address(const void *a, const void *b) {
    uintptr_t x = (uintptr_t)((const MadeExtension *)a)->ast, y = (uintptr_t)((const MadeExtension *)b)->ast;
    return (x > y) - (x < y);
}

static void find_made_extensions(DeriveFacts *f) {
    const OneModule *m = f->cx->module;
    for (uint32_t i = 0; i < m->file_count; i++) {
        const SourceFile *sf = m->files[i].source;
        for (uint32_t k = 0; k < sf->decl_count; k++) {
            const AstDecl *d = sf->decls[k];
            if (d->kind != DECL_EXTENSION || dcl_of_ast(f->cx, d, 0)) continue;
            *ONE_PUSH(f->cx->arena, &f->made) = (MadeExtension){d, i};
        }
    }
    if (f->made.count > 1) qsort(f->made.items, f->made.count, sizeof(MadeExtension), by_address);
}

/* Names inside such an extension mean what they mean inside the type. That is looked up in its file: it may be private. */
static const Dcl *scope_of(const DeriveFacts *f, const AstDecl *where) {
    OneCx *cx = f->cx;
    const Dcl *d = where ? dcl_of_ast(cx, where, 0) : NULL;
    if (d || !where || f->made.count == 0) return d;
    const MadeExtension key = {.ast = where};
    const MadeExtension *made = bsearch(&key, f->made.items, f->made.count, sizeof(key), by_address);
    if (!made) return NULL;
    uint32_t file = cx->file;
    cx->file = made->file;
    const Ty *t = dcl_resolve(cx, where->as.type_decl.ext_type, dcl_this_module(cx));
    cx->file = file;
    return ty_decl(t);
}

static bool knows_place(void *ctx, const AstDecl *d) { return scope_of(ctx, d) != NULL; }

/* NULL: not known. */
static const Ty *type_at(const DeriveFacts *f, const ConfPlace *at, const AstType *type) {
    OneCx *cx = f->cx;
    const Dcl *scope = scope_of(f, at->where);
    if (at->where && !scope) return NULL;
    const uint32_t file = cx->file;
    if (!scope) cx->file = at->file;                       /* the module stands for the file: what that one imports is seen */
    const Ty *t = at->heritage && scope ? dcl_resolve_clause(cx, type, scope)
                                        : dcl_resolve(cx, type, scope ? scope : dcl_this_module(cx));
    cx->file = file;
    return t && ty_known(t) ? t : NULL;
}

static const Dcl *known_protocol(OneCx *cx, const char *name) {
    static const struct {
        const char *name;
        DclKnown which;
    } k_protocols[] = {
        {"Equatable", DCL_K_EQUATABLE}, {"Hashable", DCL_K_HASHABLE}, {"Comparable", DCL_K_COMPARABLE},
        {"CaseIterable", DCL_K_CASE_ITERABLE}, {"RawRepresentable", DCL_K_RAW_REPRESENTABLE},
        {"CodingKey", DCL_K_CODING_KEY}, {"Encodable", DCL_K_ENCODABLE}, {"Decodable", DCL_K_DECODABLE},
        {"ExpressibleByNilLiteral", DCL_K_BY_NIL},
    };
    for (size_t i = 0; i < sizeof(k_protocols) / sizeof(k_protocols[0]); i++) {
        if (strcmp(k_protocols[i].name, name) == 0) return dcl_known(cx, k_protocols[i].which);
    }
    return NULL;
}

static ConfAnswer answer(TyAnswer a) {
    return a == TY_YES ? CONF_YES : a == TY_NO ? CONF_NO : CONF_UNKNOWN;
}

static ConfAnswer fact_conforms(void *ctx, const ConfPlace *at, const AstType *type, const char *proto) {
    const DeriveFacts *f = ctx;
    const Dcl *p = known_protocol(f->cx, proto), *holds = scope_of(f, at->holds);
    const Ty *t = p ? type_at(f, at, type) : NULL;
    const GenSig *sig = NULL;
    const Conf *conf = NULL;
    if (!t || (at->holds && !holds) || (holds && !dcl_sig(f->cx, holds, &sig))) return CONF_UNKNOWN;
    return answer(ty_conforms(f->cx, t, p, sig, &conf));
}

/* The name of a member with its labels, as in "encode(to:)". Operators in module images carry "(_:_:)". */
static bool is_named(OneCx *cx, const Dcl *d, const char *name) {
    const char *full = dcl_full_name(cx, d);
    const size_t len = strlen(full), want = strlen(name);
    if (len > want && full[len - want - 1] == '.' && strcmp(full + len - want, name) == 0) return true;
    static const char k_binop[] = "(_:_:)";
    const size_t suf = sizeof(k_binop) - 1;
    return (strcmp(name, "==") == 0 || strcmp(name, "<") == 0) && len > want + suf &&
           full[len - want - suf - 1] == '.' && strncmp(full + len - want - suf, name, want) == 0 &&
           strcmp(full + len - suf, k_binop) == 0;
}

static ConfAnswer fact_same_type(void *ctx, const ConfPlace *at, const AstType *type, const ConfPlace *other_at,
                                 const AstType *other) {
    const Ty *a = type_at(ctx, at, type), *b = type_at(ctx, other_at, other);
    if (!a || !b || ty_is_dependent(a) || ty_is_dependent(b)) return CONF_UNKNOWN;
    return a == b ? CONF_YES : CONF_NO;
}

static ConfAnswer fact_satisfies(void *ctx, const AstDecl *type_ast, const AstDecl *where_ast, const ConfPlace *at,
                                 const AstType *constraint) {
    const DeriveFacts *f = ctx;
    OneCx *cx = f->cx;
    const Dcl *t_dcl = dcl_of_ast(cx, type_ast, 0), *w_dcl = scope_of(f, where_ast);
    const Ty *c_ty = type_at(f, at, constraint);
    const GenSig *w_sig = NULL;
    if (!t_dcl || !w_dcl || !c_ty || !dcl_sig(cx, w_dcl, &w_sig)) return CONF_UNKNOWN;
    const Ty *self_ty = dcl_type(cx, t_dcl);
    if (!self_ty || !ty_known(self_ty)) return CONF_UNKNOWN;
    if (c_ty->kind == TY_EXIST) {
        if (c_ty->as.exist.superclass && t_dcl->kind != DCL_CLASS) return CONF_NO;
        if (c_ty->as.exist.any_object && t_dcl->kind != DCL_CLASS && t_dcl->kind != DCL_ACTOR) return CONF_NO;
        ConfAnswer res = c_ty->as.exist.superclass ? CONF_UNKNOWN : CONF_YES;
        for (uint32_t i = 0; i < c_ty->as.exist.proto_count; i++) {
            const Conf *conf = NULL;
            const TyAnswer a = ty_conforms(cx, self_ty, c_ty->as.exist.protos[i], w_sig, &conf);
            if (a == TY_NO) return CONF_NO;
            if (a == TY_CANNOT_TELL) res = CONF_UNKNOWN;
        }
        return c_ty->as.exist.req_count > 0 && res == CONF_YES ? CONF_UNKNOWN : res;
    }
    if (ty_is_class(cx, c_ty, w_sig)) return t_dcl->kind != DCL_CLASS ? CONF_NO : CONF_UNKNOWN;
    return CONF_UNKNOWN;
}

static ConfAnswer fact_is_bool(void *ctx, const ConfPlace *at, const AstType *type) {
    const DeriveFacts *f = ctx;
    const Ty *t = type_at(f, at, type);
    const Dcl *b = dcl_known(f->cx, DCL_K_BOOL);
    if (!t || !b || ty_is_dependent(t)) return CONF_UNKNOWN;
    return ty_decl(t) == b ? CONF_YES : CONF_NO;
}

static StrView base_name(const char *name) {
    const char *end = strchr(name, '(');
    return sv_make(name, end ? (uint32_t)(end - name) : (uint32_t)strlen(name));
}

static bool proto_in_vec(const DclVec *v, const Dcl *p) {
    for (uint32_t i = 0; i < v->count; i++) if (v->items[i] == p) return true;
    return false;
}

static bool is_unconditional_ext_member(OneCx *cx, const Dcl *d, const Dcl *proto, const DclVec *closure) {
    if (!d || !d->parent || d->parent->kind != DCL_EXTENSION || d->access < DCL_PUBLIC ||
        (d->flags & DCL_F_UNAVAILABLE)) return false;
    const GenSig *esig = NULL;
    if (!dcl_sig(cx, d->parent, &esig) || !esig || esig->depth_count != 1 || esig->param_count != 1) return false;
    for (uint32_t i = 0; i < esig->req_count; i++) {
        const GenReq *req = &esig->reqs[i];
        const bool is_self = req->subject && req->subject->kind == TY_PARAM &&
                             req->subject->as.param.depth == 0 && req->subject->as.param.index == 0;
        if (!is_self) return false;
        if (req->kind == GEN_ANY_OBJECT) continue;
        if (req->kind == GEN_CONFORMS && req->proto && (req->proto == proto || proto_in_vec(closure, req->proto))) continue;
        return false;
    }
    return true;
}

/* The requirements that extensions of this one protocol meet, see ConfName.supplies. */
static uint32_t supplied_by(DeriveFacts *f, const Dcl *proto, uint32_t *certain_out) {
    const uint32_t asked = 1u << 31;
    OneCx *cx = f->cx;
    while (f->supplied.count <= proto->id) *ONE_PUSH(cx->arena, &f->supplied) = 0;
    while (f->supplied_certain.count <= proto->id) *ONE_PUSH(cx->arena, &f->supplied_certain) = 0;
    if (f->supplied.items[proto->id]) {
        if (certain_out) *certain_out = f->supplied_certain.items[proto->id];
        return f->supplied.items[proto->id] & ~asked;
    }
    bool of_the_eight = false;
    for (uint32_t i = 0; i < CONF_PROTOCOL_COUNT; i++) of_the_eight |= known_protocol(cx, conf_protocol_names[i]) == proto;
    DclVec start = {0}, closure = {0};
    *ONE_PUSH(cx->scratch, &start) = proto;
    const bool closed = dcl_protocol_closure(cx, &start, &closure);
    uint32_t bits = 0, certain = 0;
    const DclReq *reqs = NULL;
    uint32_t req_count = 0;
    const bool have_reqs = dcl_requirements(cx, proto, &reqs, &req_count);
    for (uint32_t r = 0; r < CONF_REQUIREMENT_COUNT; r++) {
        DclList found;
        if (!dcl_lookup(cx, proto, base_name(conf_requirement_names[r]), &found)) bits |= 1u << r;
        for (uint32_t i = 0; i < found.count; i++) {
            const Dcl *d = found.items[i];
            if (of_the_eight && dcl_rec(d)->mod == dcl_rec(proto)->mod) continue;
            bool is_req = false;
            if (d->parent == proto) {
                if (!dcl_from_image(d) || of_the_eight || !have_reqs) continue;
                for (uint32_t q = 0; q < req_count; q++) {
                    if (reqs[q].decl == d) { is_req = true; break; }
                }
                if (is_req) continue;
            }
            if (!is_named(cx, d, conf_requirement_names[r])) continue;
            bits |= 1u << r;
            bool uncond = false;
            if (closed && !of_the_eight) {
                if (d->parent != proto) {
                    uncond = is_unconditional_ext_member(cx, d, proto, &closure);
                } else if (d->access >= DCL_PUBLIC && !(d->flags & DCL_F_UNAVAILABLE)) {
                    const GenSig *dsig = NULL;
                    const Ty *dt = dcl_type(cx, d);
                    const bool is_op = r == 0 || r == 1;
                    if (dcl_sig(cx, d, &dsig) && dsig && dsig->depth_count == 1 && dsig->param_count == 1 &&
                        (!is_op || (ty_is(dt, TY_FUNC) && dt->as.func.param_count == 2 &&
                                    dt->as.func.params[0].type == ty_param(cx, 0, 0, false) &&
                                    dt->as.func.params[1].type == ty_param(cx, 0, 0, false) &&
                                    ty_decl(dt->as.func.result) == dcl_known(cx, DCL_K_BOOL)))) {
                        uncond = true;
                    }
                }
            }
            if (uncond) certain |= 1u << r;
        }
    }
    f->supplied.items[proto->id] = bits | asked;
    f->supplied_certain.items[proto->id] = certain;
    if (certain_out) *certain_out = certain;
    return bits;
}

/* The requirements that members of a class meet, its own and those that it inherits. */
static uint32_t met_by_class(OneCx *cx, const Dcl *cls) {
    uint32_t bits = 0;
    for (uint32_t r = 0; r < CONF_REQUIREMENT_COUNT; r++) {
        DclList found;
        if (!dcl_lookup(cx, cls, base_name(conf_requirement_names[r]), &found)) bits |= 1u << r;
        for (uint32_t i = 0; i < found.count; i++) bits |= is_named(cx, found.items[i], conf_requirement_names[r]) ? 1u << r : 0;
    }
    return bits;
}

static bool fact_name(void *ctx, const ConfPlace *at, const AstType *type, ConfName *out) {
    DeriveFacts *f = ctx;
    OneCx *cx = f->cx;
    const Ty *t = type_at(f, at, type);
    if (!t) return false;
    *out = (ConfName){.is_protocol = CONF_NO};
    if (t->kind != TY_EXIST) {
        for (uint32_t i = 0; i < CONF_PROTOCOL_COUNT; i++) {
            const ConfAnswer a = fact_conforms(ctx, at, type, conf_protocol_names[i]);
            if (a == CONF_YES) out->implies |= 1u << i;
            if (a == CONF_UNKNOWN) out->unknown |= 1u << i;
        }
        const Dcl *d = ty_decl(t);
        if (d && d->kind == DCL_CLASS) out->supplies = met_by_class(cx, d);
        return true;
    }
    if (t->as.exist.superclass) return false;
    out->is_protocol = CONF_YES;
    DclVec start = {0}, all = {0};
    for (uint32_t i = 0; i < t->as.exist.proto_count; i++) *ONE_PUSH(cx->scratch, &start) = t->as.exist.protos[i];
    const bool known = dcl_protocol_closure(cx, &start, &all);
    for (uint32_t i = 0; i < CONF_PROTOCOL_COUNT; i++) {
        const Dcl *p = known_protocol(cx, conf_protocol_names[i]);
        for (uint32_t k = 0; p && k < start.count; k++) out->says |= start.items[k] == p ? 1u << i : 0;
        for (uint32_t k = 0; p && k < all.count; k++) out->implies |= all.items[k] == p ? 1u << i : 0;
        if (!p || !known) out->unknown |= 1u << i;
    }
    out->unknown &= ~out->implies;
    for (uint32_t k = 0; k < all.count; k++) {
        uint32_t cert = 0;
        out->supplies |= supplied_by(f, all.items[k], &cert);
        out->supplies_certain |= cert;
    }
    if (!known) out->supplies = (1u << CONF_REQUIREMENT_COUNT) - 1;
    return true;
}

/* The first name after a class. A protocol is written like a superclass there. */
static ConfAnswer fact_is_class(void *ctx, const ConfPlace *at, const AstType *type) {
    const Ty *t = type_at(ctx, at, type);
    if (!t) return CONF_UNKNOWN;
    if (t->kind == TY_EXIST) return t->as.exist.superclass ? CONF_UNKNOWN : CONF_NO;
    const Dcl *d = ty_decl(t);
    if (!d) return CONF_UNKNOWN;
    return d->kind == DCL_CLASS || d->kind == DCL_ACTOR ? CONF_YES : CONF_NO;
}

static ConfAnswer fact_init_throws(void *ctx, const ConfPlace *at, const AstType *type) {
    const DeriveFacts *f = ctx;
    const Ty *t = type_at(f, at, type);
    const Dcl *d = t ? ty_decl(t) : NULL, *found = NULL;
    DclList inits;
    if (!d || !dcl_lookup(f->cx, d, sv_from_cstr("init"), &inits)) return CONF_UNKNOWN;
    for (uint32_t i = 0; i < inits.count; i++) {
        if (!is_named(f->cx, inits.items[i], "init()")) continue;
        if (found) return CONF_UNKNOWN;
        found = inits.items[i];
    }
    if (!found || (found->flags & (DCL_F_ASYNC | DCL_F_FAILABLE | DCL_F_UNAVAILABLE))) return CONF_UNKNOWN;
    return found->flags & DCL_F_THROWS ? CONF_YES : CONF_NO;
}

/* `extension RawRepresentable where RawValue == Int, Self: Encodable { func encode(to:) }`: one for each such type. */
static ConfAnswer fact_codes_raw_value(void *ctx, const ConfPlace *at, const AstType *raw, const char *requirement) {
    const DeriveFacts *f = ctx;
    OneCx *cx = f->cx;
    const Ty *t = type_at(f, at, raw);
    const Dcl *proto = dcl_known(cx, DCL_K_RAW_REPRESENTABLE);
    const Dcl *raw_value = NULL;
    DclList found = {0};
    if (proto && !dcl_lookup(cx, proto, sv_from_cstr("RawValue"), &found)) return CONF_UNKNOWN;
    for (uint32_t i = 0; i < found.count; i++) {
        if (found.items[i]->kind == DCL_ASSOC && found.items[i]->parent == proto) raw_value = found.items[i];
    }
    if (!t || !raw_value || !dcl_lookup(cx, proto, base_name(requirement), &found)) return CONF_UNKNOWN;
    ConfAnswer all = CONF_NO;
    for (uint32_t i = 0; i < found.count; i++) {
        const Dcl *d = found.items[i];
        const GenSig *sig = NULL;
        const Ty *is = NULL;
        if (d->parent == proto || !is_named(cx, d, requirement)) continue;
        if (!dcl_sig(cx, d, &sig) || !sig) return CONF_UNKNOWN;
        for (uint32_t k = 0; k < sig->req_count; k++) {
            const GenReq *r = &sig->reqs[k];
            if (r->kind != GEN_SAME_TYPE || r->subject->kind != TY_ASSOC || ty_is_dependent(r->type)) continue;
            if (r->subject->as.assoc.assoc == raw_value) is = r->type;
        }
        if (is == t) return CONF_YES;
        if (!is) all = CONF_UNKNOWN;                                         /* for raw values of more than one type */
    }
    return all;
}

static ConfAnswer fact_is_optional(void *ctx, const ConfPlace *at, const AstType *type, const AstType **wrapped) {
    const DeriveFacts *f = ctx;
    const Dcl *in = scope_of(f, at->holds);
    const Ty *t = type_at(f, at, type);
    const GenSig *sig = NULL;
    if (at->holds && !in) return CONF_UNKNOWN;
    if (!t) {
        /* A generic argument may refer to a local type with no declaration here
         * yet. Only a known outer nominal can rule out an optional. A name
         * that depends on the missing arguments must stay unresolved. */
        if (!type || type->kind != TYPE_NAMED || !type->as.named.generic_arg_count || at->heritage) return CONF_UNKNOWN;
        const Dcl *scope = scope_of(f, at->where);
        const DclFile *file = dcl_file_of(f->cx, at->file);
        if (!file || (at->where && !scope)) return CONF_UNKNOWN;
        const Dcl *d = dcl_nominal_named(f->cx, type, scope, file);
        const Dcl *optional = dcl_known(f->cx, DCL_K_OPTIONAL);
        if (!d || !dcl_is_type(d) || !optional) return CONF_UNKNOWN;
        return d == optional ? CONF_UNKNOWN : CONF_NO;
    }
    if (in && !dcl_sig(f->cx, in, &sig)) return CONF_UNKNOWN;
    if (in) t = ty_reduce(f->cx, t, sig);
    else if (ty_is_dependent(t)) return CONF_UNKNOWN;
    if (!ty_known(t)) return CONF_UNKNOWN;
    const Ty *inner = ty_wrapped(f->cx, t);
    /* Without an enclosing declaration the type is already concrete. */
    if (inner) *wrapped = one_ast_type(f->cx, inner, in, type->loc);
    return inner ? CONF_YES : CONF_NO;
}

/* Finds an unspecialized generic library type named by a simple `Type` expression. */
static const Dcl *library_generic_decl(OneCx *cx, const Dcl *in, const AstType *name) {
    if (!name || name->kind != TYPE_NAMED || name->as.named.base || name->as.named.generic_arg_count) return NULL;
    StrView id = name->as.named.name.name;
    /* Ensure no enclosing type shadows this name. */
    for (const Dcl *cur = in; cur && cur->kind != DCL_MODULE; cur = cur->parent) {
        DclList local;
        if (!dcl_lookup(cx, cur, id, &local)) return NULL;
        for (uint32_t i = 0; i < local.count; i++) {
            if (dcl_is_type(local.items[i])) return NULL;
        }
    }
    DclList top;
    if (!dcl_top_named(cx, in->file, id, &top)) return NULL;
    const Dcl *found = NULL;
    for (uint32_t i = 0; i < top.count; i++) {
        const Dcl *d = top.items[i];
        if (!dcl_is_type(d)) continue;
        if (found && found != d) return NULL;
        found = d;
    }
    return found && (found->image || dcl_built_here(found) || dcl_module_of(found) == dcl_this_module(cx)) && found->kind != DCL_PROTOCOL ? found : NULL;
}

/* A type of a library that the expression names (unspecialized, or specialized when `allow_specialized`). */
static const Ty *library_type_ex(OneCx *cx, const Dcl *in, const AstExpr *e, bool allow_specialized) {
    const AstType *name = ds_type_from_expr(&(DsCtx){.arena = cx->arena}, e);
    const Ty *t = name ? dcl_resolve(cx, name, in) : NULL;
    const Dcl *d = t && ty_known(t) && !ty_is_dependent(t) ? ty_decl(t) : NULL;
    if (!d || !(d->image || dcl_built_here(d) || dcl_module_of(d) == dcl_this_module(cx)) || !dcl_is_type(d) || d->kind == DCL_PROTOCOL) return NULL;
    return allow_specialized || !t->as.nominal.arg_count ? t : NULL;
}

/* Do the labels leave out only parameters with a default? Records matched arg index (or UINT32_MAX if defaulted). */
static bool match_call_args(OneCx *cx, const Dcl *init, const AstExpr *call, uint32_t **out_map, const DclParam **out_params,
                            uint32_t *out_count) {
    const DclParam *params = NULL;
    uint32_t count = 0, at = 0;
    if (!dcl_params(cx, init, &params, &count)) return false;
    uint32_t *map = out_map ? ONE_NEW_N(cx->scratch, uint32_t, count ? count : 1) : NULL;
    for (uint32_t i = 0; i < count; i++) {
        if (at < call->as.call.arg_count && sv_eq(call->as.call.args[at].label, params[i].label)) {
            if (map) map[i] = at;
            at++;
        } else if (params[i].variadic || params[i].def != DCL_DEF_NONE) {
            if (map) map[i] = UINT32_MAX;
        } else {
            return false;
        }
    }
    if (at != call->as.call.arg_count) return false;
    if (out_map) *out_map = map;
    if (out_params) *out_params = params;
    if (out_count) *out_count = count;
    return true;
}

static const Ty *known_nom(OneCx *cx, DclKnown k) {
    const Dcl *d = dcl_known(cx, k);
    return d ? ty_nominal(cx, d, NULL, 0) : NULL;
}

static const Ty *initial_type(OneCx *cx, const Dcl *in, const AstExpr *e);

static const Ty *simple_expr_type(OneCx *cx, const Dcl *in, const AstExpr *e, bool *is_lit) {
    if (is_lit) *is_lit = false;
    if (!e) return NULL;
    if (e->kind == EXPR_PREFIX && sv_eq_cstr(e->as.op_expr.op, "-") && e->as.op_expr.rhs) {
        const AstExpr *r = e->as.op_expr.rhs;
        if (r->kind == EXPR_INT || r->kind == EXPR_FLOAT) e = r;
    }
    switch (e->kind) {
    case EXPR_BOOL: if (is_lit) *is_lit = true; return known_nom(cx, DCL_K_BOOL);
    case EXPR_INT: if (is_lit) *is_lit = true; return known_nom(cx, DCL_K_INT);
    case EXPR_FLOAT: if (is_lit) *is_lit = true; return known_nom(cx, DCL_K_DOUBLE);
    case EXPR_STRING: case EXPR_STRING_INTERP: if (is_lit) *is_lit = true; return known_nom(cx, DCL_K_STRING);
    default: return initial_type(cx, in, e);
    }
}

static bool is_int_lit_binary(const AstExpr *e) {
    static const char *const ops[] = {"<<", ">>", "+", "-", "*", "/", "%", "&", "|", "^", NULL};
    if (!e || e->kind != EXPR_BINARY || !e->as.op_expr.lhs || !e->as.op_expr.rhs) return false;
    if (e->as.op_expr.lhs->kind != EXPR_INT || e->as.op_expr.rhs->kind != EXPR_INT) return false;
    for (const char *const *o = ops; *o; o++)
        if (sv_eq_cstr(e->as.op_expr.op, *o)) return true;
    return false;
}

/* Infers concrete type arguments for an unspecialized call to a generic library type `T(...)`. */
static bool lit_fits(OneCx *cx, const AstExpr *e, const Ty *to) {
    if (e->kind == EXPR_PREFIX && sv_eq_cstr(e->as.op_expr.op, "-") && e->as.op_expr.rhs) e = e->as.op_expr.rhs;
    DclKnown proto = DCL_K_COUNT;
    switch (e->kind) {
    case EXPR_BOOL: proto = DCL_K_BY_BOOL; break;
    case EXPR_INT: proto = DCL_K_BY_INTEGER; break;
    case EXPR_FLOAT: proto = DCL_K_BY_FLOAT; break;
    case EXPR_STRING: proto = DCL_K_BY_STRING; break;
    case EXPR_STRING_INTERP: proto = DCL_K_BY_INTERPOLATION; break;
    case EXPR_BINARY:
        if (!is_int_lit_binary(e)) return false;
        proto = DCL_K_BY_INTEGER;
        break;
    default: return false;
    }
    const Dcl *p = dcl_known(cx, proto);
    const Conf *conf = NULL;
    return p && ty_conforms(cx, to, p, NULL, &conf) == TY_YES;
}

/* Infers concrete type arguments for an unspecialized call to a generic library type `T(...)`. */
typedef struct AstInitCand {
    const AstDecl *ast;
    const Dcl *scope;
} AstInitCand;

typedef ONE_VEC(AstInitCand) AstInitCandVec;

static bool ast_init_unavailable(OneCx *cx, const AstDecl *d) {
    AvailTarget target = {.platform = cx->options->platform, .min_os = cx->options->min_os,
                          .language_mode = cx->options->language_mode};
    Avail av = {0};
    return avail_of_attributes(&d->attrs, &target, &av) && avail_is_gone(&av, &target);
}

static void collect_ast_inits_in(OneCx *cx, const Dcl *scope, bool same_mod, AstInitCandVec *out) {
    const DclBody *body = dcl_rec(scope)->body;
    if (scope->image || !scope->ast || (body && body->members_in)) return;
    if (scope->ast->kind != DECL_STRUCT && scope->ast->kind != DECL_CLASS && scope->ast->kind != DECL_ACTOR &&
        scope->ast->kind != DECL_ENUM && scope->ast->kind != DECL_EXTENSION) return;
    const bool same_pkg = dcl_rec(scope)->mod && dcl_rec(scope)->mod->same_package;
    for (uint32_t i = 0; i < scope->ast->as.type_decl.member_count; i++) {
        const AstDecl *m = scope->ast->as.type_decl.members[i];
        if (!m || m->kind != DECL_INIT || ast_init_unavailable(cx, m)) continue;
        if (!same_mod && !(m->mods & (MOD_PUBLIC | MOD_OPEN)) && !(same_pkg && (m->mods & MOD_PACKAGE))) continue;
        *ONE_PUSH(cx->scratch, out) = (AstInitCand){m, scope};
    }
}

static void collect_ast_inits(OneCx *cx, const Dcl *type, AstInitCandVec *out) {
    const bool same_mod = dcl_module_of(type) == dcl_this_module(cx);
    collect_ast_inits_in(cx, type, same_mod, out);
    const DclBody *body = dcl_rec(type)->body;
    if (!body) return;
    for (uint32_t i = 0; i < body->extensions.count; i++) {
        collect_ast_inits_in(cx, body->extensions.items[i], same_mod, out);
    }
}

static bool match_ast_init_args(OneCx *cx, const AstDecl *init, const AstExpr *call, uint32_t **out_map,
                                const AstParam **out_params, uint32_t *out_count) {
    const AstParam *params = init->as.func_decl.params;
    const uint32_t count = init->as.func_decl.param_count;
    uint32_t at = 0;
    uint32_t *map = out_map ? ONE_NEW_N(cx->scratch, uint32_t, count ? count : 1) : NULL;
    for (uint32_t i = 0; i < count; i++) {
        StrView label = sv_eq_cstr(params[i].label, "_") ? sv_empty() : params[i].label;
        if (at < call->as.call.arg_count && sv_eq(call->as.call.args[at].label, label)) {
            if (map) map[i] = at;
            at++;
        } else if (params[i].is_variadic || params[i].default_val) {
            if (map) map[i] = UINT32_MAX;
        } else {
            return false;
        }
    }
    if (at != call->as.call.arg_count) return false;
    if (out_map) *out_map = map;
    if (out_params) *out_params = params;
    if (out_count) *out_count = count;
    return true;
}

/* Initializers can introduce parameters of their own. Match a concrete argument
 * against the reduced parameter type, including parameters inside a nominal
 * type. Repeated occurrences must agree. */
static bool bind_init_argument(const GenSig *sig, const Ty **bound, const Ty *pattern, const Ty *arg) {
    if (pattern == arg) return true;
    if (pattern->kind == TY_PARAM) {
        const uint32_t i = ty_param_index(sig, pattern->as.param.depth, pattern->as.param.index);
        if (i == UINT32_MAX || (bound[i] != pattern && bound[i] != arg)) return false;
        bound[i] = arg;
        return true;
    }
    if (pattern->kind != TY_NOMINAL || arg->kind != TY_NOMINAL ||
        pattern->as.nominal.decl != arg->as.nominal.decl ||
        pattern->as.nominal.arg_count != arg->as.nominal.arg_count) return false;
    for (uint32_t i = 0; i < pattern->as.nominal.arg_count; i++)
        if (!bind_init_argument(sig, bound, pattern->as.nominal.args[i], arg->as.nominal.args[i])) return false;
    return true;
}

static const Ty *infer_one_init(OneCx *cx, const Dcl *in, const Dcl *type, uint32_t np, const GenSig *isig,
                                const uint32_t *map, uint32_t pcount, const Ty *const *ptys, const AstExpr *call,
                                bool failable, bool *abort_failable, bool *any_promoted_out) {
    const Ty **bound = ONE_NEW_N(cx->scratch, const Ty *, isig->param_count);
    for (uint32_t depth = 0, k = 0; depth < isig->depth_count; depth++) {
        for (uint32_t i = 0; i < isig->depth_counts[depth]; i++, k++) {
            if (isig->params[k].is_pack || isig->params[k].is_value) return NULL;
            bound[k] = ty_param(cx, depth, i, false);
        }
    }
    bool any_promoted = false;
    for (uint32_t p = 0; p < pcount; p++) {
        if (map[p] == UINT32_MAX) continue;
        bool is_lit = false;
        const AstExpr *aexpr = call->as.call.args[map[p]].value;
        const Ty *arg_ty = simple_expr_type(cx, in, aexpr, &is_lit);
        const Ty *pty = ty_reduce(cx, ptys[p], isig);
        if (!pty) return NULL;
        if (ty_is_dependent(pty)) {
            if (arg_ty && !bind_init_argument(isig, bound, pty, arg_ty)) return NULL;
        } else if (arg_ty && arg_ty != pty) {
            const Ty *inner = ty_wrapped(cx, pty);
            if (inner == arg_ty) any_promoted = true;
            else if (is_lit) {
                if (lit_fits(cx, aexpr, inner ? inner : pty)) any_promoted = true;
                else return NULL;
            }
        }
    }
    /* A same-type requirement can now determine an outer argument, for
     * example Value == [Element]. Check the full initializer signature
     * before keeping just the outer arguments for the constructed type. */
    for (uint32_t k = 0; k < isig->param_count; k++) {
        if (ty_is_dependent(bound[k]))
            bound[k] = ty_subst_types_in(cx, ty_reduce(cx, bound[k], isig), isig, bound, NULL);
        if (!ty_known(bound[k]) || ty_is_dependent(bound[k])) return NULL;
    }
    const Substs *subs = ty_substs(cx, isig, bound, NULL);
    if (!subs) return NULL;
    for (uint32_t r = 0; r < isig->req_count; r++) {
        const GenReq *req = &isig->reqs[r];
        const Ty *subj = ty_subst(cx, req->subject, subs, NULL);
        if (!subj || !ty_known(subj) || ty_is_dependent(subj)) return NULL;
        if (req->kind == GEN_CONFORMS) {
            const Conf *conf = NULL;
            if (ty_conforms(cx, subj, req->proto, NULL, &conf) != TY_YES) return NULL;
        } else if (req->kind == GEN_SAME_TYPE) {
            const Ty *rhs = ty_subst(cx, req->type, subs, NULL);
            if (!rhs || subj != rhs) return NULL;
        }
    }
    if (failable) {
        *abort_failable = true;
        return NULL;
    }
    const Ty *one = ty_nominal(cx, type, bound, np);
    if (!one || !ty_known(one) || ty_is_dependent(one)) return NULL;
    *any_promoted_out = any_promoted;
    return one;
}

static const Ty *infer_generic_init(OneCx *cx, const Dcl *in, const Dcl *type, const GenSig *type_sig, const AstExpr *call) {
    DclList named;
    if (!type_sig || type_sig->depth_count != 1 || !type_sig->param_count ||
        !dcl_lookup(cx, type, sv_from_cstr("init"), &named)) return NULL;
    const uint32_t np = type_sig->param_count;
    const Ty *exact = NULL, *promoted = NULL;
    bool promoted_ambig = false;
    for (uint32_t i = 0; i < named.count; i++) {
        const Dcl *d = named.items[i];
        const GenSig *isig = NULL;
        const DclParam *params = NULL;
        uint32_t pcount = 0, *map = NULL;
        if (d->kind != DCL_INIT || (d->flags & DCL_F_UNAVAILABLE)) continue;
        if (dcl_module_of(d) != dcl_this_module(cx) && d->access < DCL_PUBLIC) continue;
        if (!match_call_args(cx, d, call, &map, &params, &pcount)) continue;
        if (!dcl_sig(cx, d, &isig) || !isig || !isig->depth_count || isig->depth_counts[0] != np) continue;
        const Ty **ptys = ONE_NEW_N(cx->scratch, const Ty *, pcount ? pcount : 1);
        for (uint32_t p = 0; p < pcount; p++) ptys[p] = params[p].type;
        bool abort_failable = false, any_promoted = false;
        const Ty *one = infer_one_init(cx, in, type, np, isig, map, pcount, ptys, call,
                                       (d->flags & DCL_F_FAILABLE) != 0, &abort_failable, &any_promoted);
        if (abort_failable) return NULL;
        if (!one) continue;
        if (!any_promoted) {
            if (exact && exact != one) return NULL;
            exact = one;
        } else {
            if (promoted && promoted != one) promoted_ambig = true;
            else promoted = one;
        }
    }
    if (!type->image) {
        AstInitCandVec cands = {0};
        collect_ast_inits(cx, type, &cands);
        for (uint32_t i = 0; i < cands.count; i++) {
            const AstDecl *ast = cands.items[i].ast;
            const Dcl *scope = cands.items[i].scope;
            const GenSig *isig = NULL;
            const AstParam *params = NULL;
            uint32_t pcount = 0, *map = NULL;
            if (ast->as.func_decl.generics.param_count > 0) continue;
            if (!match_ast_init_args(cx, ast, call, &map, &params, &pcount)) continue;
            if (!dcl_sig(cx, scope, &isig) || !isig || isig->depth_count != 1 || isig->param_count != np) continue;
            const Ty **ptys = ONE_NEW_N(cx->scratch, const Ty *, pcount ? pcount : 1);
            const uint32_t saved_file = cx->file;
            cx->file = scope->file;
            bool ok = true;
            for (uint32_t p = 0; p < pcount; p++) {
                ptys[p] = dcl_resolve(cx, params[p].type, scope);
                if (!ptys[p] || !ty_known(ptys[p])) {
                    ok = false;
                    break;
                }
            }
            cx->file = saved_file;
            if (!ok) continue;
            bool abort_failable = false, any_promoted = false;
            const Ty *one = infer_one_init(cx, in, type, np, isig, map, pcount, ptys, call,
                                           ast->as.func_decl.failable.len != 0, &abort_failable, &any_promoted);
            if (abort_failable) return NULL;
            if (!one) continue;
            if (!any_promoted) {
                if (exact && exact != one) return NULL;
                exact = one;
            } else {
                if (promoted && promoted != one) promoted_ambig = true;
                else promoted = one;
            }
        }
    }
    return exact ? exact : promoted_ambig ? NULL : promoted;
}

/* True when a literal call argument definitely cannot satisfy a concrete parameter type. */
static bool lit_arg_ruled_out(OneCx *cx, const Dcl *in, const AstExpr *call, const uint32_t *map, uint32_t pcount,
                              const Ty *const *ptys) {
    for (uint32_t p = 0; p < pcount; p++) {
        if (map[p] == UINT32_MAX || !ptys[p] || !ty_known(ptys[p]) || ty_is_dependent(ptys[p])) continue;
        bool is_lit = false;
        const AstExpr *aexpr = call->as.call.args[map[p]].value;
        (void)simple_expr_type(cx, in, aexpr, &is_lit);
        if (!is_lit && !is_int_lit_binary(aexpr)) continue;
        const Ty *inner = ty_wrapped(cx, ptys[p]);
        if (!lit_fits(cx, aexpr, inner ? inner : ptys[p])) return true;
    }
    return false;
}

/* `T.a` and `T(..)` of a library type. NULL: not certain. */
static const Ty *initial_type(OneCx *cx, const Dcl *in, const AstExpr *e) {
    const bool makes = e->kind == EXPR_CALL && !e->as.call.trailer_count;
    if (!makes && e->kind != EXPR_MEMBER) return NULL;
    const Ty *t = library_type_ex(cx, in, makes ? e->as.call.callee : e->as.member.base, makes), *found = NULL;
    if (!t) {
        if (!makes) return NULL;
        const AstExpr *callee = e->as.call.callee;
        const AstType *name = ds_type_from_expr(&(DsCtx){.arena = cx->arena}, callee);
        const Dcl *gd = library_generic_decl(cx, in, name);
        const GenSig *type_sig = NULL;
        if (!gd || !dcl_sig(cx, gd, &type_sig) || !type_sig || !type_sig->param_count) return NULL;
        return infer_generic_init(cx, in, gd, type_sig, e);
    }
    const GenSig *type_sig = NULL;
    if (makes && !t->as.nominal.arg_count && dcl_sig(cx, ty_decl(t), &type_sig) && type_sig && type_sig->param_count) {
        return infer_generic_init(cx, in, ty_decl(t), type_sig, e);
    }
    DclList named;
    if (!dcl_lookup(cx, ty_decl(t), makes ? sv_from_cstr("init") : e->as.member.member.name, &named)) return NULL;
    for (uint32_t i = 0; i < named.count; i++) {
        const Dcl *d = named.items[i];
        const Ty *one = t;
        if (makes) {
            uint32_t *map = NULL, pcount = 0;
            const DclParam *params = NULL;
            if (d->kind != DCL_INIT || (d->flags & DCL_F_UNAVAILABLE) || !match_call_args(cx, d, e, &map, &params, &pcount)) continue;
            if (d->flags & DCL_F_FAILABLE) {
                const Ty **ptys = ONE_NEW_N(cx->scratch, const Ty *, pcount ? pcount : 1);
                for (uint32_t p = 0; p < pcount; p++) ptys[p] = params[p].type;
                if (lit_arg_ruled_out(cx, in, e, map, pcount, ptys)) continue;
                return NULL;
            }
        } else if (d->kind == DCL_CASE) {
            /* Only a payload-free case is already a value of the enum. */
            const Ty *ctor = dcl_type(cx, d);
            if (!ty_is(ctor, TY_FUNC) || ctor->as.func.param_count) return NULL;
            one = ctor->as.func.result;
        } else {
            if (!(d->flags & DCL_F_STATIC)) continue;
            one = d->kind == DCL_VAR ? dcl_type(cx, d) : NULL;
        }
        if (!one || !ty_known(one) || ty_is_dependent(one) || (found && found != one)) return NULL;
        found = one;
    }
    if (makes && !ty_decl(t)->image) {
        AstInitCandVec cands = {0};
        collect_ast_inits(cx, ty_decl(t), &cands);
        for (uint32_t i = 0; i < cands.count; i++) {
            const AstDecl *ast = cands.items[i].ast;
            const Dcl *scope = cands.items[i].scope;
            uint32_t *map = NULL, pcount = 0;
            const AstParam *params = NULL;
            if (!match_ast_init_args(cx, ast, e, &map, &params, &pcount)) continue;
            if (ast->as.func_decl.failable.len != 0) {
                const Ty **ptys = ONE_NEW_N(cx->scratch, const Ty *, pcount ? pcount : 1);
                const uint32_t saved_file = cx->file;
                cx->file = scope->file;
                for (uint32_t p = 0; p < pcount; p++) ptys[p] = dcl_resolve(cx, params[p].type, scope);
                cx->file = saved_file;
                if (lit_arg_ruled_out(cx, in, e, map, pcount, ptys)) continue;
                return NULL;
            }
            if (!ty_known(t) || ty_is_dependent(t) || (found && found != t)) return NULL;
            found = t;
        }
    }
    return found;
}

static uint32_t file_of_text(const OneModule *m, StrView s) {
    if (!s.ptr) return ONE_NO_FILE;
    for (uint32_t i = 0; i < m->file_count; i++) {
        const StrView t = m->files[i].text;
        if (s.ptr >= t.ptr && s.ptr < t.ptr + t.len) return i;
    }
    return ONE_NO_FILE;
}

static AstType *fact_binding_type(void *ctx, const AstDecl *in, const AstPatternBinding *b) {
    const DeriveFacts *f = ctx;
    if (!b->init) return NULL;
    AstType *t = f->passes->expr_type(f->passes->ctx, b->init);
    if (t) return t;
    const Dcl *type = scope_of(f, in);
    const Dcl *scope = type ? type : dcl_this_module(f->cx);
    const uint32_t saved_file = f->cx->file;
    if (!type) {
        uint32_t file = file_of_text(f->cx->module, in ? in->text : sv_empty());
        if (file != ONE_NO_FILE) f->cx->file = file;
    }
    const Ty *known = initial_type(f->cx, scope, b->init);
    AstType *out = known ? one_ast_type(f->cx, known, scope, b->init->loc) : NULL;
    f->cx->file = saved_file;
    return out;
}

static bool fact_check_later(void *ctx, const ConfPart *part) {
    OneCx *cx = ((const DeriveFacts *)ctx)->cx;
    OneModule *m = cx->module;
    const Dcl *type = dcl_of_ast(cx, part->type, 0);
    if (!type || !dcl_of_ast(cx, part->where, 0) || (!part->written && !part->name.len)) return false;
    if (!m->derive_later) m->derive_later = ONE_NEW(m->arena, struct DeriveLater);
    *ONE_PUSH(m->arena, &m->derive_later->parts) = (LaterPart){*part, type->file};
    return true;
}

static OneCap cap_of(const char *proto) {
    bool coding = strcmp(proto, "Encodable") == 0 || strcmp(proto, "Decodable") == 0 || strcmp(proto, "CodingKey") == 0;
    return coding ? ONE_CAP_CODABLE : ONE_CAP_DERIVED;
}

static void append_to(OneCx *cx, AstDecl *where, AstDecl *const *members, uint32_t count) {
    if (count == 0) return;
    uint32_t have = where->as.type_decl.member_count;
    AstDecl **all = ONE_NEW_N(cx->arena, AstDecl *, have + count);
    if (have > 0) memcpy(all, where->as.type_decl.members, sizeof(*all) * have);
    memcpy(all + have, members, sizeof(*all) * count);
    where->as.type_decl.members = all;
    where->as.type_decl.member_count = have + count;
}

static void append_members(OneCx *cx, const ConfDerived *d) {
    for (uint32_t i = 0; i < d->member_count; i++) dcl_mark_derived(cx, d->members[i]);
    AstDecl **here = ONE_NEW_N(cx->arena, AstDecl *, d->member_count);
    uint32_t count = 0;
    for (uint32_t i = 0; i < d->member_count; i++) {
        if (d->homes[i]) append_to(cx, d->homes[i], &d->members[i], 1);
        else here[count++] = d->members[i];
    }
    append_to(cx, d->where, here, count);
}

static void refuse_in(OneCx *cx, uint32_t file, const DsCtx *c, const ConfRefused *r) {
    const uint32_t first = cx->refusals.count;
    DsCtx part = *c;
    part.refusals = c->refusals + r->first;
    part.refusal_count = r->count;
    one_take_refusals(cx, &part, ONE_CAP_DERIVED);
    for (uint32_t k = first; k < cx->refusals.count; k++) {
        if (file != r->file) cx->refusals.items[k].loc = one_no_loc();
        if (file != cx->file) *ONE_PUSH(cx->module->arena, &cx->module->files[file].refusals) = cx->refusals.items[k];
    }
    if (file != cx->file) cx->refusals.count = first;
}

/* The files that a refused type and its extensions are in do not have the members that they must emit. All others see
 * only the requirements of the protocol: a call of `==` or `encode(to:)` goes to the same member through these, and a
 * member that meets no requirement, like `CodingKeys`, is not found. */
static void refuse_type(OneCx *cx, const DsCtx *c, const ConfRefused *r) {
    ONE_VEC(uint32_t) files = {0};
    const Dcl *d = dcl_of_ast(cx, r->type, 0);
    DclList extensions = {0};
    *ONE_PUSH(cx->scratch, &files) = r->file;
    if (d && !dcl_extensions(cx, d, &extensions)) {                          /* perhaps in any file */
        for (uint32_t i = 0; i < cx->module->file_count; i++) {
            if (i != r->file) *ONE_PUSH(cx->scratch, &files) = i;
        }
    }
    for (uint32_t i = 0; i < extensions.count; i++) {
        bool seen = false;
        for (uint32_t k = 0; k < files.count; k++) seen |= files.items[k] == extensions.items[i]->file;
        if (!seen) *ONE_PUSH(cx->scratch, &files) = extensions.items[i]->file;
    }
    for (uint32_t i = 0; i < files.count; i++) refuse_in(cx, files.items[i], c, r);
}

bool one_derive_members(OneCx *cx, OneFacts *f, void (*noted)(void *ctx, const AstDecl *where, OneCap cap), void *ctx) {
    const OneModule *m = cx->module;
    SourceFile **files = ONE_NEW_N(cx->arena, SourceFile *, m->file_count);
    for (uint32_t i = 0; i < m->file_count; i++) files[i] = m->files[i].source;
    DeriveFacts mine = {.cx = cx, .passes = one_facts(f)};
    dcl_ask_again(cx, false);                       /* macros and wrappers are expanded now */
    find_made_extensions(&mine);
    const ConfOutside outside = {
        .ctx = &mine, .knows_place = knows_place, .conforms = fact_conforms, .name = fact_name, .is_class = fact_is_class,
        .init_throws = fact_init_throws, .codes_raw_value = fact_codes_raw_value,
        .is_optional = fact_is_optional, .binding_type = fact_binding_type, .same_type = fact_same_type,
        .satisfies = fact_satisfies, .is_bool = fact_is_bool,
        .check_later = fact_check_later,
    };
    const ConfFacts *facts = conf_facts_from_files(cx->arena, files, m->file_count, &outside);
    DsCtx c;
    ds_init(&c, cx->arena, one_facts(f));
    c.swift_major = (int)cx->options->language_mode;
    c.target = (AvailTarget){.platform = cx->options->platform, .min_os = cx->options->min_os,
                             .language_mode = cx->options->language_mode,
                             .language_mode_minor = cx->options->language_mode_minor};
    ConfDerivedList derived = {0};
    conf_synthesize(&c, facts, files, m->file_count, &derived);
    for (uint32_t i = 0; i < derived.count; i++) {
        const ConfDerived *d = &derived.items[i];
        if (d->member_count == 0) continue;
        append_members(cx, d);
        noted(ctx, d->where, cap_of(d->proto));
    }
    for (uint32_t i = 0; i < derived.refused_count; i++) refuse_type(cx, &c, &derived.refused[i]);
    /* External types conformed to Hashable in an extension with `hash(into:)` still need derived `hashValue`. */
    for (uint32_t fi = 0; fi < m->file_count; fi++) {
        const SourceFile *sf = m->files[fi].source;
        if (!sf) continue;
        const uint32_t saved_file = cx->file;
        cx->file = fi;
        for (uint32_t di = 0; di < sf->decl_count; di++) {
            AstDecl *ext = sf->decls[di];
            if (!ext || ext->kind != DECL_EXTENSION) continue;
            bool says_hashable = false;
            for (uint32_t hi = 0; hi < ext->as.type_decl.inherit_count; hi++) {
                const AstType *ih = ext->as.type_decl.inherits[hi];
                if (!ih || ih->kind != TYPE_NAMED || ih->as.named.generic_arg_count) continue;
                if (sv_eq_cstr(ih->as.named.name.name, "Hashable") &&
                    (!ih->as.named.base ||
                     (ih->as.named.base->kind == TYPE_NAMED && !ih->as.named.base->as.named.base &&
                      sv_eq_cstr(ih->as.named.base->as.named.name.name, "Swift")))) {
                    says_hashable = true;
                    break;
                }
            }
            if (!says_hashable) continue;
            const Dcl *ext_dcl = dcl_of_ast(cx, ext, 0);
            const Dcl *target = ext_dcl ? dcl_nominal(cx, ext_dcl) : NULL;
            if (!target || dcl_module_of(target) == dcl_this_module(cx)) continue;
            const AstDecl *hash_into = NULL;
            for (uint32_t mi = 0; mi < ext->as.type_decl.member_count; mi++) {
                const AstDecl *mem = ext->as.type_decl.members[mi];
                if (mem && mem->kind == DECL_FUNC && sv_eq_cstr(mem->as.func_decl.name.name, "hash") &&
                    mem->as.func_decl.param_count == 1 &&
                    sv_eq_cstr(mem->as.func_decl.params[0].label, "into"))
                    hash_into = mem;
            }
            if (!hash_into) continue;
            DclList existing;
            if (dcl_lookup(cx, target, sv_from_cstr("hashValue"), &existing)) {
                bool has_hv = false;
                for (uint32_t k = 0; k < existing.count; k++)
                    if (existing.items[k]->kind == DCL_VAR && !(existing.items[k]->flags & DCL_F_STATIC)) has_hv = true;
                if (has_hv) continue;
            }
            SrcLoc loc = ext->loc;
            AstExpr *swift_id = ds_ident(&c, sv_from_cstr("Swift"), loc);
            AstExpr *fn = ds_member(&c, swift_id, "_hashValue", loc);
            const char *lbl = "for";
            AstExpr *arg = ds_self(&c, loc);
            AstExpr *call = ds_call(&c, fn, &lbl, &arg, 1, loc);
            AstStmt *ret = ds_return(&c, call, loc);
            AstType *int_ty = ds_named_type(&c, sv_from_cstr("Int"), NULL, 0, loc);
            int_ty->as.named.base = ds_named_type(&c, sv_from_cstr("Swift"), NULL, 0, loc);
            AstDecl *prop = ds_var(&c, true, sv_from_cstr("hashValue"), int_ty, NULL, loc);
            AstPatternBinding *b = &prop->as.var_decl.bindings[0];
            b->has_accessor_block = true;
            b->accessor_count = 1;
            b->accessors = ARENA_ALLOC(c.arena, AstAccessor);
            b->accessors[0].kind = sv_from_cstr("get");
            b->accessors[0].has_body = true;
            b->accessors[0].body = ARENA_ALLOC(c.arena, AstStmt *);
            b->accessors[0].body[0] = ret;
            b->accessors[0].body_count = 1;
            if (target->access >= DCL_PUBLIC && (hash_into->mods & (MOD_PUBLIC | MOD_OPEN)))
                prop->mods = MOD_PUBLIC;
            append_to(cx, ext, &prop, 1);
            dcl_mark_derived(cx, prop);
            noted(ctx, ext, ONE_CAP_DERIVED);
        }
        cx->file = saved_file;
    }
    return derived.refused_count == 0;
}

/* NULL: not known. */
static const Ty *type_of_part(OneCx *cx, const Dcl *type, const ConfPart *part) {
    const Ty *t = NULL;
    if (part->written) {
        t = dcl_resolve(cx, part->written, type);
    } else {
        DclList named;
        if (!dcl_lookup(cx, type, part->name, &named)) return NULL;
        for (uint32_t i = 0; i < named.count; i++) {
            const Dcl *d = named.items[i];
            if (d->kind == DCL_VAR && d->ast == part->property && !(d->flags & DCL_F_STATIC)) t = dcl_type(cx, d);
        }
    }
    return t && ty_known(t) ? t : NULL;
}

/* NULL: the part conforms. */
static const char *misses(OneCx *cx, const Dcl *type, const ConfPart *part) {
    const Ty *t = type_of_part(cx, type, part);
    if (!t) return part->written ? "a part of the type is not known" : "the type of a property without annotation is not known";
    const Dcl *proto = known_protocol(cx, part->proto);
    const GenSig *sig = NULL;
    const Conf *conf = NULL;
    const bool known = proto && dcl_sig(cx, dcl_of_ast(cx, part->where, 0), &sig);
    const TyAnswer a = known ? ty_conforms(cx, t, proto, sig, &conf) : TY_CANNOT_TELL;
    if (a == TY_YES) return NULL;
    return one_printf(cx->arena, a == TY_NO ? "a part of the type is not %s" : "whether a part of the type is %s is not known",
                      part->proto);
}

bool one_check_derived(OneCx *cx) {
    const struct DeriveLater *later = cx->module->derive_later;
    const AstDecl *refused = NULL;                                       /* the parts of one type stand together */
    const uint32_t file = cx->file;
    for (uint32_t i = 0; later && i < later->parts.count; i++) {
        const LaterPart *p = &later->parts.items[i];
        if (p->part.type == refused) continue;
        cx->file = p->file;
        const char *why = misses(cx, dcl_of_ast(cx, p->part.type, 0), &p->part);
        cx->file = file;
        if (!why) continue;
        refused = p->part.type;
        DsCtx c;
        ds_init(&c, cx->arena, NULL);
        ds_refuse(&c, "conformances", p->part.loc, why);
        refuse_type(cx, &c, &(ConfRefused){.type = refused, .file = p->file, .count = 1});
    }
    return true;
}
