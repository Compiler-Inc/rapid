/*
 * mock.c: see mock.h.
 */
#include "mock.h"

#include <stdlib.h>

static SymMap g_made;

void mk_reset(void) { g_made = (SymMap){0}; }

const void *mk_find(OneCx *cx, const char *key) {
    (void)cx;
    return sym_map_get(&g_made, (SymKey){key, NULL, (uint32_t)strlen(key), 0, true});
}

void mk_store(OneCx *cx, const char *key, const void *value) {
    uint32_t n = (uint32_t)strlen(key);
    const char *copy = arena_copy_bytes(cx->module->arena, key, n + 1u);
    sym_map_put(cx->module->arena, &g_made, (SymKey){copy, NULL, n, 0, true}, value);
}

/* ---- Declarations ---- */

MkDcl *mk_dcl(OneCx *cx, DclKind kind, const char *name, const Dcl *parent) {
    static uint32_t next;
    MkDcl *m = ONE_NEW(cx->module->arena, MkDcl);
    m->d.kind = kind;
    m->d.name = sv_from_cstr(name ? arena_copy_bytes(cx->module->arena, name, strlen(name) + 1u) : "");
    m->d.parent = parent;
    m->d.id = next++;
    m->d.access = DCL_INTERNAL;
    m->opaque_count = 1;
    return m;
}

void mk_moved(OneCx *cx, MkDcl *d) {
    Arena *a = cx->module->arena;
    AstDecl *ast = ARENA_ALLOC(a, AstDecl);
    ast->attrs.items = ARENA_ALLOC(a, AstAttr);
    ast->attrs.count = 1;
    ast->attrs.items[0].name = sv_from_cstr("@_originallyDefinedIn");
    ast->attrs.items[0].raw_args =
        sv_from_cstr(one_printf(a, "module: \"%s\", iOS 13.0", mk(dcl_module_of(&d->d))->abi_name));
    d->d.ast = ast;
}

MkDcl *mk_module(OneCx *cx, const char *name) {
    const char *key = one_printf(cx->scratch, "module %s", name);
    MkDcl *m = mk(mk_find(cx, key));
    if (m) return m;
    m = mk_dcl(cx, DCL_MODULE, name, NULL);
    m->abi_name = m->d.name.ptr;
    mk_store(cx, key, m);
    return m;
}

const Dcl *mk_assoc(OneCx *cx, const Dcl *proto, StrView name) {
    MkDcl *p = mk(proto);
    for (uint32_t i = 0; i < p->assoc.count; i++)
        if (sv_eq(p->assoc.items[i], name)) return p->assoc_dcls.items[i];
    Arena *arena = cx->module->arena;
    MkDcl *a = mk_dcl(cx, DCL_ASSOC, one_printf(cx->scratch, "%.*s", (int)name.len, name.ptr), proto);
    *ONE_PUSH(arena, &p->assoc) = a->d.name;
    *ONE_PUSH(arena, &p->assoc_dcls) = &a->d;
    return &a->d;
}

const Dcl *dcl_this_module(OneCx *cx) { return &mk_module(cx, "M")->d; }
const char *dcl_module_abi_name(OneCx *cx, const Dcl *module) { (void)cx; return mk(module)->abi_name; }

const Dcl *dcl_module_of(const Dcl *d) {
    while (d->parent) d = d->parent;
    return d;
}

const Dcl *dcl_nominal(OneCx *cx, const Dcl *d) {
    (void)cx;
    if (d->kind == DCL_ACCESSOR || d->kind == DCL_PARAM) d = d->parent;
    if (d && !dcl_is_type(d) && d->kind != DCL_PROTOCOL && d->kind != DCL_EXTENSION) d = d->parent;
    if (d && d->kind == DCL_EXTENSION) return mk(d)->nominal;
    return d && (dcl_is_type(d) || d->kind == DCL_PROTOCOL) ? d : NULL;
}

bool dcl_is_local(const Dcl *d) { return mk(d)->local; }
bool dcl_is_in_code(const Dcl *d) { return mk(d)->local; }
uint32_t dcl_local_index(OneCx *cx, const Dcl *d) { (void)cx; return mk(d)->local_index; }
bool dcl_body_around(OneCx *cx, const Dcl *d, const struct TtBody **body) { (void)cx; *body = mk(d)->around; return true; }
const char *dcl_discriminator(OneCx *cx, const Dcl *d) { (void)cx; return mk(d)->discriminator; }
DclReach dcl_reach(OneCx *cx, const Dcl *d) { (void)cx; return d->flags & DCL_F_DYNAMIC ? DCL_OBJC : mk(d)->reach; }
DclReach dcl_home(OneCx *cx, const Dcl *d) { (void)cx; return mk(d)->reach; }
uint32_t dcl_introduced(OneCx *cx, const Dcl *d) { (void)cx; return mk(d)->introduced; }
bool dcl_is_weakly_imported(OneCx *cx, const Dcl *d) { (void)cx, (void)d; return false; }
uint32_t dcl_opaque_count(OneCx *cx, const Dcl *d) { (void)cx; return mk(d)->opaque_count; }

const struct SdkForeign *dcl_foreign(OneCx *cx, const Dcl *d) {
    (void)cx;
    return mk(d)->foreign ? &mk(d)->c : NULL;
}

const Dcl *dcl_known(OneCx *cx, DclKnown which) {
    static const struct { const char *module, *name; } kNames[DCL_K_COUNT] = {
#define X(id, module, name) {module, name},
        DCL_KNOWN_TYPES(X)
#undef X
    };
    if (!kNames[which].module) return NULL;
    const Dcl *d = mk_find(cx, one_printf(cx->scratch, "known %s.%s", kNames[which].module, kNames[which].name));
    return d;
}

bool dcl_sig(OneCx *cx, const Dcl *d, const GenSig **out) {
    (void)cx;
    if (d->kind == DCL_ACCESSOR || d->kind == DCL_PARAM) d = d->parent;
    *out = mk(d)->sig;
    return true;
}

const Ty *dcl_type(OneCx *cx, const Dcl *d) {
    const Ty *t = mk(d)->type;
    return t ? t : ty_unknown(cx);
}

bool dcl_params(OneCx *cx, const Dcl *d, const DclParam **out, uint32_t *count) {
    (void)cx;
    *out = mk(d)->params;
    *count = mk(d)->param_count;
    return true;
}

bool dcl_requirements(OneCx *cx, const Dcl *proto, const DclReq **out, uint32_t *count) {
    (void)cx;
    *out = mk(proto)->reqs.items;
    *count = mk(proto)->reqs.count;
    return true;
}

const Ty *dcl_self_type(OneCx *cx, const Dcl *d) {
    if (d->kind == DCL_PROTOCOL) return ty_param(cx, 0, 0, false);
    const GenSig *sig = mk(d)->sig;
    if (!sig) return ty_nominal(cx, d, NULL, 0);
    const Ty **args = ONE_NEW_N(cx->scratch, const Ty *, sig->param_count + 1u);
    uint32_t n = 0;
    for (uint32_t depth = 0; depth < sig->depth_count; depth++)
        for (uint32_t i = 0; i < sig->depth_counts[depth]; i++, n++) {
            args[n] = ty_param(cx, depth, i, sig->params[n].is_pack);
            if (sig->params[n].is_pack) {
                const Ty *all = ty_pack_expansion(cx, args[n]);
                args[n] = ty_pack(cx, &all, 1);
            }
        }
    return ty_nominal(cx, d, args, n);
}

/* ---- Types ---- */

static const Ty *made(OneCx *cx, const char *key, Ty t) {
    const Ty *old = mk_find(cx, key);
    if (old) return old;
    static uint32_t next;
    Ty *n = ONE_NEW(cx->module->arena, Ty);
    *n = t;
    n->id = next++;
    mk_store(cx, key, n);
    return n;
}

static const Ty *const *copy_types(OneCx *cx, const Ty *const *types, uint32_t n, uint32_t *flags) {
    const Ty **out = ONE_NEW_N(cx->module->arena, const Ty *, n + 1u);
    for (uint32_t i = 0; i < n; i++) *flags |= (out[i] = types[i])->flags;
    return out;
}

const Ty *ty_unknown(OneCx *cx) { return made(cx, "unknown", (Ty){.kind = TY_UNKNOWN, .flags = TY_HAS_UNKNOWN}); }

const Ty *ty_builtin(OneCx *cx, const char *name) {
    const char *key = one_printf(cx->module->arena, "builtin %s", name);
    return made(cx, key, (Ty){.kind = TY_BUILTIN, .as.builtin = sv_from_cstr(key + 8)});
}

const Ty *ty_nominal(OneCx *cx, const Dcl *decl, const Ty *const *args, uint32_t n) {
    OneText key = {.arena = cx->scratch};
    one_text(&key, "nominal %p", (const void *)decl);
    for (uint32_t i = 0; i < n; i++) one_text(&key, " %p", (const void *)args[i]);
    const Ty *old = mk_find(cx, key.items);
    if (old) return old;
    Ty t = {.kind = TY_NOMINAL, .as.nominal = {decl, NULL, n}};
    t.as.nominal.args = copy_types(cx, args, n, &t.flags);
    return made(cx, key.items, t);
}

const Ty *ty_tuple(OneCx *cx, const TyElem *elems, uint32_t n) {
    if (n == 1 && !elems[0].label.len && elems[0].type->kind != TY_PACK_EXPANSION) return elems[0].type;
    OneText key = {.arena = cx->scratch};
    one_text(&key, "tuple");
    for (uint32_t i = 0; i < n; i++)
        one_text(&key, " %.*s:%p", (int)elems[i].label.len, elems[i].label.ptr, (const void *)elems[i].type);
    const Ty *old = mk_find(cx, key.items);
    if (old) return old;
    Ty t = {.kind = TY_TUPLE, .as.tuple = {NULL, n}};
    TyElem *copy = ONE_NEW_N(cx->module->arena, TyElem, n + 1u);
    for (uint32_t i = 0; i < n; i++) t.flags |= (copy[i] = elems[i]).type->flags;
    t.as.tuple.elems = copy;
    return made(cx, key.items, t);
}

const Ty *ty_void(OneCx *cx) { return ty_tuple(cx, NULL, 0); }

/* A name does not say which associated types are primary. */
bool dcl_primary(OneCx *cx, const Dcl *proto, DclList *out) {
    (void)cx;
    (void)proto;
    (void)out;
    return false;
}

/* The tree of a name has the associated type of the protocol that the name says. */
const Ty *ty_exist_subject(OneCx *cx, const Ty *exist, const GenReq *req) {
    (void)cx;
    (void)exist;
    return req->subject;
}

const Ty *ty_func(OneCx *cx, const TyFunc *f) {
    OneText key = {.arena = cx->scratch};
    one_text(&key, "func %p %p %p %d %d %d%d%d%d", (const void *)f->result, (const void *)f->thrown,
             (const void *)f->global_actor, (int)f->iso, (int)f->rep, f->async, f->sendable, f->escaping,
             f->sending_result);
    for (uint32_t i = 0; i < f->param_count; i++) {
        const TyParam *p = &f->params[i];
        one_text(&key, " %p %d%d%d%d%d", (const void *)p->type, (int)p->own, p->variadic, p->autoclosure, p->isolated,
                 p->sending);
    }
    const Ty *old = mk_find(cx, key.items);
    if (old) return old;
    Ty t = {.kind = TY_FUNC, .flags = f->result->flags, .as.func = *f};
    TyParam *copy = ONE_NEW_N(cx->module->arena, TyParam, f->param_count + 1u);
    for (uint32_t i = 0; i < f->param_count; i++) t.flags |= (copy[i] = f->params[i]).type->flags;
    t.as.func.params = copy;
    return made(cx, key.items, t);
}

static const Ty *wrap(OneCx *cx, TyKind kind, const char *word, const Ty *inner) {
    return made(cx, one_printf(cx->scratch, "%s %p", word, (const void *)inner),
                (Ty){.kind = kind, .flags = inner->flags, .as.inner = inner});
}

const Ty *ty_metatype(OneCx *cx, const Ty *inner) {
    return wrap(cx, inner->kind == TY_EXIST ? TY_EXIST_META : TY_METATYPE, "meta", inner);
}
const Ty *ty_metatype_exact(OneCx *cx, const Ty *inner) { return wrap(cx, TY_METATYPE, "exact", inner); }
const Ty *ty_dynamic_self(OneCx *cx, const Ty *cls) { return wrap(cx, TY_SELF, "self", cls); }

const Ty *ty_metatype_as(OneCx *cx, const Ty *metatype, TyMetaRep rep) {
    Ty t = *metatype;
    t.meta = rep;
    t.flags |= TY_HAS_LOWERED;
    return made(cx, one_printf(cx->scratch, "meta as %p %d", (const void *)metatype, (int)rep), t);
}

const Ty *ty_pack_expansion(OneCx *cx, const Ty *pattern) {
    const Ty *t = wrap(cx, TY_PACK_EXPANSION, "expansion", pattern);
    ((Ty *)(uintptr_t)t)->flags |= TY_HAS_PACK;
    return t;
}

const Ty *ty_pack(OneCx *cx, const Ty *const *elems, uint32_t n) {
    OneText key = {.arena = cx->scratch};
    one_text(&key, "pack");
    for (uint32_t i = 0; i < n; i++) one_text(&key, " %p", (const void *)elems[i]);
    Ty t = {.kind = TY_PACK, .flags = TY_HAS_PACK, .as.pack = {NULL, n}};
    t.as.pack.elems = copy_types(cx, elems, n, &t.flags);
    return made(cx, key.items, t);
}

const Ty *ty_exist(OneCx *cx, const Dcl *const *protos, uint32_t n, const Ty *superclass, bool any_object,
                   const GenReq *reqs, uint32_t req_count) {
    OneText key = {.arena = cx->scratch};
    one_text(&key, "exist %p %d", (const void *)superclass, any_object);
    for (uint32_t i = 0; i < n; i++) one_text(&key, " %p", (const void *)protos[i]);
    for (uint32_t i = 0; i < req_count; i++)
        one_text(&key, " | %d %p %p %p", (int)reqs[i].kind, (const void *)reqs[i].subject, (const void *)reqs[i].proto,
                 (const void *)reqs[i].type);
    const Dcl **copy = ONE_NEW_N(cx->module->arena, const Dcl *, n + 1u);
    GenReq *req_copy = ONE_NEW_N(cx->module->arena, GenReq, req_count + 1u);
    for (uint32_t i = 0; i < n; i++) copy[i] = protos[i];
    for (uint32_t i = 0; i < req_count; i++) req_copy[i] = reqs[i];
    return made(cx, key.items, (Ty){.kind = TY_EXIST, .flags = TY_HAS_EXIST,
                                    .as.exist = {copy, n, superclass, req_copy, req_count, any_object, 0}});
}

const Ty *ty_param(OneCx *cx, uint32_t depth, uint32_t index, bool is_pack) {
    return made(cx, one_printf(cx->scratch, "param %u %u %d", depth, index, is_pack),
                (Ty){.kind = TY_PARAM, .flags = TY_HAS_PARAM | (is_pack ? (uint32_t)TY_HAS_PACK : 0u),
                     .as.param = {depth, index, is_pack}});
}

const Ty *ty_assoc(OneCx *cx, const Ty *base, const Dcl *assoc, const GenSig *in) {
    (void)in;
    return made(cx, one_printf(cx->scratch, "assoc %p %p", (const void *)base, (const void *)assoc),
                (Ty){.kind = TY_ASSOC, .flags = base->flags | TY_HAS_ASSOC, .as.assoc = {base, assoc}});
}

const Ty *ty_opaque(OneCx *cx, const Dcl *owner, uint32_t index, const Substs *subs) {
    OneText key = {.arena = cx->scratch};
    one_text(&key, "opaque %p %u", (const void *)owner, index);
    for (uint32_t i = 0; subs && i < subs->sig->param_count; i++) one_text(&key, " %p", (const void *)subs->types[i]);
    return made(cx, key.items, (Ty){.kind = TY_OPAQUE, .flags = TY_HAS_OPAQUE, .as.opaque = {owner, index, subs}});
}

const Ty *ty_ref(OneCx *cx, TyRefKind kind, const Ty *type) {
    return made(cx, one_printf(cx->scratch, "ref %d %p", (int)kind, (const void *)type),
                (Ty){.kind = TY_REF, .flags = type->flags, .as.ref = {kind, type}});
}

const Ty *ty_integer(OneCx *cx, int64_t value) {
    return made(cx, one_printf(cx->scratch, "integer %lld", (long long)value),
                (Ty){.kind = TY_INTEGER, .as.integer = value});
}

const Ty *ty_lfunc(OneCx *cx, const struct IrSig *sig) {
    return made(cx, one_printf(cx->scratch, "lowered %p", (const void *)sig),
                (Ty){.kind = TY_LFUNC, .flags = TY_HAS_LOWERED, .as.lfunc = sig});
}

/* ---- Signatures and conformances ---- */

static void *copy_of(Arena *a, const void *from, size_t size) {
    void *to = one_alloc(a, size);
    memcpy(to, from, size);
    return to;
}

const GenSig *mk_sig(OneCx *cx, const uint32_t *counts, uint32_t depths, const GenParam *params, const GenReq *reqs,
                     uint32_t req_count) {
    OneText key = {.arena = cx->scratch};
    uint32_t n = 0, confs = 0;
    one_text(&key, "sig");
    for (uint32_t i = 0; i < depths; i++) one_text(&key, " %u", counts[i]), n += counts[i];
    if (!n) return NULL;
    for (uint32_t i = 0; i < n; i++)
        one_text(&key, " %d%d%d%d", params[i].is_pack, params[i].is_value, params[i].not_copyable,
                 params[i].not_escapable);
    for (uint32_t i = 0; i < req_count; i++) {
        one_text(&key, " | %d %p %p %p", (int)reqs[i].kind, (const void *)reqs[i].subject, (const void *)reqs[i].proto,
                 (const void *)reqs[i].type);
        confs += reqs[i].kind == GEN_CONFORMS;
    }
    const GenSig *old = mk_find(cx, key.items);
    if (old) return old;
    Arena *a = cx->module->arena;
    GenSig *s = ONE_NEW(a, GenSig);
    s->depth_counts = copy_of(a, counts, sizeof(*counts) * depths);
    s->depth_count = depths;
    s->params = copy_of(a, params, sizeof(*params) * n);
    s->param_count = n;
    s->reqs = req_count ? copy_of(a, reqs, sizeof(*reqs) * req_count) : NULL;
    s->req_count = req_count;
    s->conf_count = confs;
    mk_store(cx, key.items, s);
    return s;
}

/* The tree has what the symbol shows: nothing here is redundant or out of order. */
const GenSig *ty_sig(OneCx *cx, const uint32_t *counts, uint32_t depths, const GenParam *params, const GenReq *reqs,
                     uint32_t req_count) {
    return mk_sig(cx, counts, depths, params, reqs, req_count);
}

static bool inherits_from(const Dcl *p, const Dcl *from, uint32_t depth) {
    if (p == from) return true;
    for (uint32_t i = 0; depth < 32u && i < mk(p)->reqs.count; i++)
        if (mk(p)->reqs.items[i].kind == DCL_REQ_BASE && inherits_from(mk(p)->reqs.items[i].proto, from, depth + 1u))
            return true;
    return false;
}

TyAnswer ty_conforms(OneCx *cx, const Ty *t, const Dcl *proto, const GenSig *sig, const Conf **out) {
    static const Conf stated = {.kind = CONF_CONCRETE};
    (void)cx;
    *out = t->kind == TY_NOMINAL ? &stated : NULL;
    if (*out) return TY_YES;
    for (uint32_t i = 0; sig && i < sig->req_count; i++)
        if (sig->reqs[i].kind == GEN_CONFORMS && sig->reqs[i].subject == t && inherits_from(sig->reqs[i].proto, proto, 0))
            return TY_YES;
    return TY_NO;
}

/* Only `T == X` for a parameter T, at the top and among the arguments of a type. */
static bool is_earlier(const Ty *a, const Ty *b) {
    if (a->kind != TY_PARAM) return false;
    if (b->kind != TY_PARAM) return b->kind == TY_ASSOC;
    return a->as.param.depth != b->as.param.depth ? a->as.param.depth < b->as.param.depth
                                                  : a->as.param.index < b->as.param.index;
}

const Ty *ty_reduce(OneCx *cx, const Ty *t, const GenSig *sig) {
    for (uint32_t i = 0; sig && i < sig->req_count; i++) {
        const GenReq *r = &sig->reqs[i];
        if (r->kind != GEN_SAME_TYPE) continue;
        /* of two dependent types the earlier one stands for both */
        const Ty *keep = r->type, *drop = r->subject;
        if (is_earlier(drop, keep)) keep = r->subject, drop = r->type;
        if (drop == t) return keep;
    }
    if (!sig || t->kind != TY_NOMINAL || !t->as.nominal.arg_count) return t;
    const Ty **args = ONE_NEW_N(cx->scratch, const Ty *, t->as.nominal.arg_count);
    for (uint32_t i = 0; i < t->as.nominal.arg_count; i++) args[i] = ty_reduce(cx, t->as.nominal.args[i], sig);
    return ty_nominal(cx, t->as.nominal.decl, args, t->as.nominal.arg_count);
}

const Substs *ty_nominal_substs(OneCx *cx, const Ty *t, const GenSig *in) {
    (void)in;
    const Substs *s = mk_find(cx, one_printf(cx->scratch, "substs %p", (const void *)t));
    if (s) return s;
    Substs *plain = ONE_NEW(cx->module->arena, Substs);
    plain->sig = mk(t->as.nominal.decl)->sig;
    plain->types = t->as.nominal.args;
    plain->confs = ONE_NEW_N(cx->module->arena, const Conf *, plain->sig->conf_count + 1u);
    return plain;
}

/* What a type gives for an associated type is in no symbol. */
const Ty *ty_witness_type(OneCx *cx, const Conf *c, const Dcl *assoc, const GenSig *in) {
    (void)c, (void)assoc, (void)in;
    return ty_unknown(cx);
}

const Conf *ty_witness_conf(OneCx *cx, const Conf *c, const Ty *subject, const Dcl *proto, const GenSig *in) {
    (void)cx, (void)c, (void)subject, (void)proto, (void)in;
    return NULL;
}

bool dcl_storage(OneCx *cx, const Dcl *d, DclStorage *out) {
    (void)cx, (void)d, (void)out;
    return false;
}

/* ---- What only the records ask for: no symbol shows it ---- */

const GenSig *dcl_req_sig(OneCx *cx, const Dcl *proto) {
    const MkDcl *p = mk(proto);
    GenReq *reqs = ONE_NEW_N(cx->scratch, GenReq, p->reqs.count + 1u);
    uint32_t n = 0;
    const uint32_t one = 1;
    const GenParam param = {0};
    for (uint32_t i = 0; i < p->reqs.count; i++) {
        const DclReq *r = &p->reqs.items[i];
        if (r->kind == DCL_REQ_BASE || r->kind == DCL_REQ_ASSOC_CONF)
            reqs[n++] = (GenReq){GEN_CONFORMS, r->subject ? r->subject : ty_param(cx, 0, 0, false), r->proto, NULL};
    }
    return mk_sig(cx, &one, 1, &param, reqs, n);
}

bool dcl_members(OneCx *cx, const Dcl *d, DclList *out) {
    (void)cx;
    *out = (DclList){mk(d)->assoc_dcls.items, mk(d)->assoc_dcls.count};
    return true;
}

bool dcl_overridden(OneCx *cx, const Dcl *d, const Dcl **out) {
    (void)cx, (void)d;
    *out = NULL;
    return true;
}

bool dcl_superclass(OneCx *cx, const Dcl *cls, const Ty **out) {
    (void)cx, (void)cls;
    *out = NULL;
    return true;
}

static bool nothing(DclList *out) {
    *out = (DclList){0};
    return true;
}
bool dcl_fields(OneCx *cx, const Dcl *type, DclList *out) { (void)cx, (void)type; return nothing(out); }
bool dcl_cases(OneCx *cx, const Dcl *type, DclList *out) { (void)cx, (void)type; return nothing(out); }

bool dcl_vtable(OneCx *cx, const Dcl *cls, const DclSlot **out, uint32_t *count) {
    (void)cx, (void)cls;
    *out = NULL;
    *count = 0;
    return true;
}
