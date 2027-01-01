/*
 * caps_scan.c: which capabilities a file needs. Goes once over the declarations and the typed tree of the file and
 * notes what it meets: the capability of each node (tt_nodes.def), and those that no node shows, because they follow
 * from a type, from a declaration, or from the way in which a declaration is reached.
 *
 * It asks for facts only. A fact that is not known is refused: the file might need something that is closed. Each type
 * and each declaration is looked at once per file.
 */
#include "expand.h"
#include "tt.h"

#include <string.h>

typedef ONE_VEC(uint32_t) Bits;

typedef struct Scan {
    OneCx *cx;
    SrcLoc loc;                        /* where the walk is */
    Bits types, decls, members;        /* by id: looked at already. members: conformances of this type are done */
    const Dcl *concurrency;            /* the module of the actor protocol, NULL if it is not imported */
} Scan;

static void look_at_type(Scan *s, const Ty *t);
static void look_at_decl(Scan *s, const Dcl *d);
static void look_at_expr(Scan *s, const TtExpr *e);
static void look_at_stmt(Scan *s, const TtStmt *stmt);
static void look_at_body(Scan *s, const TtBody *body);

/* ---- Noting ---- */

static void note(Scan *s, OneCap cap) {
    if (!s->cx->cap_used[cap]) (void)one_use(s->cx, ONE_TREE, cap, s->loc);
}

static void note_if(Scan *s, bool uses, OneCap cap) {
    if (uses) note(s, cap);
}

static void not_known(Scan *s, OneCap cap, const char *what, const Dcl *d) {
    const char *why = d ? dcl_why(s->cx, d) : NULL;
    one_refuse(s->cx, ONE_TREE, ONE_WHY_UNKNOWN, cap, s->loc, "the %s of a declaration is not known%s%s", what,
               why && *why ? ": " : "", why ? why : "");
}

/* True the first time. */
static bool enter(Scan *s, Bits *bits, uint32_t id) {
    while (bits->count <= id / 32) *ONE_PUSH(s->cx->arena, bits) = 0;
    uint32_t bit = 1u << (id % 32);
    if (bits->items[id / 32] & bit) return false;
    bits->items[id / 32] |= bit;
    return true;
}

/* ---- Types ---- */

/* Types of the language whose use is a capability of its own, not one of their kind. NEVER: of none. */
static const struct { DclKnown type; OneCap cap; } known_types[] = {
    {DCL_K_NEVER, ONE_CAP_BASE},
    {DCL_K_OPTIONAL, ONE_CAP_OPTIONALS},
    {DCL_K_ARRAY, ONE_CAP_COLLECTIONS}, {DCL_K_DICTIONARY, ONE_CAP_COLLECTIONS}, {DCL_K_SET, ONE_CAP_COLLECTIONS},
    {DCL_K_STRING, ONE_CAP_STRINGS}, {DCL_K_SUBSTRING, ONE_CAP_STRINGS}, {DCL_K_CHARACTER, ONE_CAP_STRINGS},
    {DCL_K_STATIC_STRING, ONE_CAP_STRINGS}, {DCL_K_DEFAULT_INTERPOLATION, ONE_CAP_INTERPOLATION},
    {DCL_K_ANY_KEY_PATH, ONE_CAP_KEYPATHS}, {DCL_K_PARTIAL_KEY_PATH, ONE_CAP_KEYPATHS},
    {DCL_K_KEY_PATH, ONE_CAP_KEYPATHS}, {DCL_K_WRITABLE_KEY_PATH, ONE_CAP_KEYPATHS},
    {DCL_K_REFERENCE_WRITABLE_KEY_PATH, ONE_CAP_KEYPATHS},
    {DCL_K_REGEX, ONE_CAP_REGEX}, {DCL_K_UNSAFE_CONTINUATION, ONE_CAP_STRUCTURED},
    {DCL_K_MAIN_ACTOR, ONE_CAP_ISOLATION}, {DCL_K_ACTOR, ONE_CAP_ACTORS}, {DCL_K_GLOBAL_ACTOR, ONE_CAP_ISOLATION},
    {DCL_K_UNOWNED_EXECUTOR, ONE_CAP_ACTORS},
};

static bool known_type_cap(Scan *s, const Dcl *type, OneCap *cap) {
    for (size_t i = 0; i < sizeof(known_types) / sizeof(*known_types); i++) {
        if (!dcl_is_known(s->cx, type, known_types[i].type)) continue;
        *cap = known_types[i].cap;
        return true;
    }
    return false;
}

/* What the concurrency library offers beyond the actors themselves: tasks, groups, streams, continuations. */
static bool is_task_library(Scan *s, const Dcl *d) {
    return s->concurrency && dcl_module_of(d) == s->concurrency;
}

static void note_availability(Scan *s, const Dcl *d) {
    note_if(s, (d->flags & DCL_F_UNAVAILABLE) || dcl_introduced(s->cx, d) > s->cx->options->min_os, ONE_CAP_AVAILABILITY);
}

/* Once for each type or protocol that occurs, from whatever module. */
static void note_nominal(Scan *s, const Dcl *d) {
    OneCap cap;
    note_availability(s, d);
    if (known_type_cap(s, d, &cap)) {
        note(s, cap);
        return;
    }
    bool foreign = dcl_foreign(s->cx, d) != NULL;
    note_if(s, is_task_library(s, d), ONE_CAP_STRUCTURED);
    note_if(s, (d->flags & (DCL_F_NONCOPYABLE | DCL_F_RAW_LAYOUT)) != 0, ONE_CAP_OWNERSHIP);
    note_if(s, (d->flags & DCL_F_RESILIENT) != 0, ONE_CAP_LIBRARY);
    note_if(s, foreign, d->kind == DCL_CLASS || d->kind == DCL_PROTOCOL ? ONE_CAP_OBJC_CALLS : ONE_CAP_C_INTEROP);
    note_if(s, d->kind == DCL_ENUM && !foreign, ONE_CAP_ENUMS);
    note_if(s, d->kind == DCL_CLASS && !foreign, ONE_CAP_CLASSES);
    note_if(s, d->kind == DCL_ACTOR, ONE_CAP_ACTORS);
}

static void look_at_protocol(Scan *s, const Dcl *proto) {
    if ((proto->flags & DCL_F_MARKER) || !enter(s, &s->decls, proto->id)) return;
    note_nominal(s, proto);
    note(s, ONE_CAP_PROTOCOLS);
    note_if(s, (proto->flags & DCL_F_OBJC) != 0, ONE_CAP_OBJC_CALLS);
}

static void look_at_sig(Scan *s, const GenSig *sig) {
    if (!sig) return;
    for (uint32_t i = 0; i < sig->param_count; i++) {
        note_if(s, sig->params[i].is_pack, ONE_CAP_PACKS);
        note_if(s, sig->params[i].not_copyable || sig->params[i].not_escapable, ONE_CAP_OWNERSHIP);
    }
    for (uint32_t i = 0; i < sig->req_count; i++) {
        const GenReq *r = &sig->reqs[i];
        if (r->proto) look_at_protocol(s, r->proto);
        look_at_type(s, r->type);
        note_if(s, r->kind == GEN_SAME_SHAPE, ONE_CAP_PACKS);
        note_if(s, r->kind == GEN_INVERSE, ONE_CAP_OWNERSHIP);
        note_if(s, r->kind == GEN_SUPERCLASS || r->kind == GEN_ANY_OBJECT, ONE_CAP_CLASSES);
    }
}

static void look_at_subs(Scan *s, const Substs *subs) {
    if (!subs || !subs->sig) return;
    for (uint32_t i = 0; i < subs->sig->param_count; i++) look_at_type(s, subs->types[i]);
}

/* The kinds of a function type that a declaration has as well: parameters, result and effects. */
static void look_at_signature(Scan *s, const TyFunc *f) {
    for (uint32_t i = 0; i < f->param_count; i++) {
        const TyParam *p = &f->params[i];
        look_at_type(s, p->type);
        note_if(s, p->own == TY_OWN_INOUT, ONE_CAP_ACCESSORS);
        note_if(s, p->own != TY_OWN_DEFAULT && p->own != TY_OWN_INOUT, ONE_CAP_OWNERSHIP);
        note_if(s, p->variadic, ONE_CAP_COLLECTIONS);
        note_if(s, p->autoclosure, ONE_CAP_CLOSURES);
    }
    look_at_type(s, f->result);
    if (f->thrown) {
        note(s, ONE_CAP_ERRORS);
        const Ty *thrown = f->thrown;
        bool any = thrown->kind == TY_EXIST && thrown->as.exist.proto_count == 1 &&
                   dcl_is_known(s->cx, thrown->as.exist.protos[0], DCL_K_ERROR);
        note_if(s, !any, ONE_CAP_TYPED_THROWS);
        look_at_type(s, thrown);
    }
    note_if(s, f->async, ONE_CAP_ASYNC);
    note_if(s, f->iso != TY_ISO_NONE, ONE_CAP_ISOLATION);
}

static void look_at_existential(Scan *s, const Ty *t) {
    uint32_t count = 0;
    bool only_error = true;
    for (uint32_t i = 0; i < t->as.exist.proto_count; i++) {
        const Dcl *proto = t->as.exist.protos[i];
        if (proto->flags & DCL_F_MARKER) continue;
        count++;
        if (dcl_is_known(s->cx, proto, DCL_K_ERROR)) continue;
        only_error = false;
        look_at_protocol(s, proto);
    }
    if (count && only_error && !t->as.exist.superclass) {
        note(s, ONE_CAP_ERRORS);
        return;
    }
    note(s, ONE_CAP_EXISTENTIALS);
    note_if(s, t->as.exist.any_object, ONE_CAP_CLASSES);
    look_at_type(s, t->as.exist.superclass);
    for (uint32_t i = 0; i < t->as.exist.req_count; i++) look_at_type(s, t->as.exist.reqs[i].type);
}

/* A type can be met as a declaration first, so its arguments are looked at whether or not it is new. */
static void look_at_nominal(Scan *s, const Ty *t) {
    const Dcl *d = t->as.nominal.decl;
    OneCap cap;
    if (enter(s, &s->decls, d->id)) note_nominal(s, d);
    if (t->as.nominal.arg_count && !known_type_cap(s, d, &cap)) note(s, ONE_CAP_GENERIC_TYPES);
    for (uint32_t i = 0; i < t->as.nominal.arg_count; i++) look_at_type(s, t->as.nominal.args[i]);
}

static void look_at_type(Scan *s, const Ty *t) {
    if (!t || !enter(s, &s->types, t->id)) return;
    switch (t->kind) {
    case TY_NOMINAL:
        look_at_nominal(s, t);
        break;
    case TY_TUPLE:
        note_if(s, t->as.tuple.count > 0, ONE_CAP_TUPLES);
        for (uint32_t i = 0; i < t->as.tuple.count; i++) look_at_type(s, t->as.tuple.elems[i].type);
        break;
    case TY_FUNC:
        note(s, ONE_CAP_CLOSURES);
        note_if(s, t->as.func.rep == TY_REP_C, ONE_CAP_C_INTEROP);
        note_if(s, t->as.func.rep == TY_REP_BLOCK, ONE_CAP_OBJC_CALLS);
        look_at_signature(s, &t->as.func);
        break;
    case TY_EXIST:
        look_at_existential(s, t);
        break;
    case TY_EXIST_META:
        note(s, ONE_CAP_EXISTENTIALS);
        look_at_type(s, t->as.inner);
        break;
    case TY_METATYPE:
    case TY_ERROR_BOX:
        look_at_type(s, t->as.inner);
        break;
    case TY_SELF:
        note(s, ONE_CAP_CLASSES);
        look_at_type(s, t->as.inner);
        break;
    case TY_PARAM:
        note_if(s, t->as.param.is_pack, ONE_CAP_PACKS);
        break;
    case TY_ASSOC:
        look_at_type(s, t->as.assoc.base);
        break;
    case TY_OPAQUE:
        note(s, ONE_CAP_OPAQUE);
        look_at_subs(s, t->as.opaque.subs);
        break;
    case TY_OPENED:
        look_at_type(s, t->as.opened.exist);
        break;
    case TY_PACK:
        note(s, ONE_CAP_PACKS);
        for (uint32_t i = 0; i < t->as.pack.count; i++) look_at_type(s, t->as.pack.elems[i]);
        break;
    case TY_PACK_EXPANSION:
        note(s, ONE_CAP_PACKS);
        look_at_type(s, t->as.inner);
        break;
    case TY_PACK_ELEMENT:
        note(s, ONE_CAP_PACKS);
        break;
    case TY_REF:
        note(s, ONE_CAP_CLASSES);
        look_at_type(s, t->as.ref.type);
        break;
    case TY_INTEGER:
        note(s, ONE_CAP_GENERIC_TYPES);
        break;
    case TY_BUILTIN:
        note(s, ONE_CAP_CLIENT_BODIES);
        break;
    case TY_BLOCK_STORAGE:             /* these are of the IR only, and tt_verify refuses an unknown one */
    case TY_LFUNC:
    case TY_UNKNOWN:
    case TY_KIND_COUNT:
        break;
    }
}

/* ---- Declarations: those of this file, and those that it uses ---- */

static void note_isolation(Scan *s, DclIso iso) {
    switch (iso.kind) {
    case DCL_ISO_NONE: break;
    case DCL_ISO_SELF: note(s, ONE_CAP_ACTORS); break;
    case DCL_ISO_CALLER:
    case DCL_ISO_GLOBAL_ACTOR:
    case DCL_ISO_PARAM:
    case DCL_ISO_ERASED: note(s, ONE_CAP_ISOLATION); break;
    case DCL_ISO_UNKNOWN: not_known(s, ONE_CAP_ISOLATION, "isolation", NULL); break;
    }
    look_at_type(s, iso.actor);
}

/* `own`: parameters that the declaration adds to those around it. An extension and its members are generic over the
 * parameters of the type; those of a protocol over Self. */
static void note_generics(Scan *s, const Dcl *d) {
    const GenSig *sig = NULL, *around = NULL;
    const Dcl *parent = d->parent && d->parent->kind != DCL_MODULE ? d->parent : NULL;
    if (!dcl_sig(s->cx, d, &sig) || (parent && !dcl_sig(s->cx, parent, &around))) {
        not_known(s, ONE_CAP_GENERIC_TYPES, "generic signature", d);
        return;
    }
    if (!sig) return;
    bool own = !around || sig->param_count > around->param_count;
    const Dcl *type = dcl_nominal(s->cx, d);
    bool in_protocol = type && type->kind == DCL_PROTOCOL;
    bool is_function = d->kind == DCL_FUNC || d->kind == DCL_INIT || d->kind == DCL_SUBSCRIPT;
    OneCap cap;
    if (in_protocol) note(s, ONE_CAP_PROTOCOLS);
    else if (type && known_type_cap(s, type, &cap)) note(s, cap);
    else if (type) note(s, ONE_CAP_GENERIC_TYPES);
    if ((is_function && (own || !type)) || (in_protocol && d->kind == DCL_EXTENSION)) note(s, ONE_CAP_GENERIC_FUNCS);
    look_at_sig(s, sig);
}

/* What a result builder's body is made of: the language fixes these names. */
static bool is_build_function(const Dcl *d) {
    return d->kind == DCL_FUNC && (d->flags & DCL_F_STATIC) &&
           (sv_eq_cstr(d->name, "buildBlock") || sv_eq_cstr(d->name, "buildPartialBlock") ||
            sv_eq_cstr(d->name, "buildExpression"));
}

static void note_params(Scan *s, const Dcl *d) {
    const DclParam *params = NULL;
    uint32_t count = 0;
    if (!dcl_params(s->cx, d, &params, &count)) {
        not_known(s, ONE_CAP_BASE, "parameter list", d);
        return;
    }
    for (uint32_t i = 0; i < count; i++) {
        note_if(s, params[i].builder != NULL, ONE_CAP_BUILDERS);
        note_if(s, params[i].isolated, ONE_CAP_ISOLATION);
        note_if(s, d->kind == DCL_SUBSCRIPT && sv_eq_cstr(params[i].label, "dynamicMember"), ONE_CAP_DYNAMIC);
        note_if(s, d->kind == DCL_INIT && sv_eq_cstr(params[i].label, "literalCapacity"), ONE_CAP_INTERPOLATION);
    }
    note_if(s, sv_eq_cstr(d->name, "dynamicallyCall"), ONE_CAP_DYNAMIC);
    note_if(s, is_build_function(d), ONE_CAP_BUILDERS);
}

static void note_type_of(Scan *s, const Dcl *d) {
    const Ty *type = dcl_type(s->cx, d);
    if (!ty_known(type)) not_known(s, ONE_CAP_BASE, "type", d);
    else if (type->kind == TY_FUNC && d->kind != DCL_VAR && d->kind != DCL_PARAM) look_at_signature(s, &type->as.func);
    else look_at_type(s, type);
}

static bool is_member_global(const Dcl *d) {
    return d->kind == DCL_VAR && ((d->flags & DCL_F_STATIC) || (d->parent && d->parent->kind == DCL_MODULE));
}

static void note_storage(Scan *s, const Dcl *d) {
    DclStorage storage;
    if (!dcl_storage(s->cx, d, &storage)) {
        not_known(s, ONE_CAP_ACCESSORS, "storage", d);
        return;
    }
    bool computed = d->kind == DCL_SUBSCRIPT || !storage.stored || storage.observed || storage.initializes.count;
    note_if(s, computed || (d->flags & DCL_F_LAZY), ONE_CAP_ACCESSORS);
    note_if(s, storage.is_ref, ONE_CAP_CLASSES);
    note_if(s, is_member_global(d), ONE_CAP_GLOBALS);
}

/* The same for a declaration of this file and for one that it only uses. */
static void note_value(Scan *s, const Dcl *d) {
    uint32_t flags = d->flags;
    note_availability(s, d);
    if (d->kind != DCL_ACCESSOR) note_type_of(s, d);
    note_isolation(s, dcl_isolation(s->cx, d));
    note_if(s, (flags & DCL_F_MUTATING) != 0, ONE_CAP_ACCESSORS);
    note_if(s, (flags & (DCL_F_CONSUMING | DCL_F_BORROWING)) != 0, ONE_CAP_OWNERSHIP);
    note_if(s, (flags & DCL_F_ASYNC) != 0, ONE_CAP_ASYNC);
    note_if(s, (flags & DCL_F_THROWS) != 0, ONE_CAP_ERRORS);
    note_if(s, (flags & DCL_F_DYNAMIC) != 0, ONE_CAP_OBJC_CALLS);
    note_if(s, d->kind == DCL_CASE, ONE_CAP_ENUMS);
    note_if(s, d->kind == DCL_ACCESSOR, ONE_CAP_ACCESSORS);
    if (d->kind == DCL_PARAM) return;
    if (d->kind != DCL_ACCESSOR && d->kind != DCL_CASE) note_generics(s, d);
    if (d->kind == DCL_VAR || d->kind == DCL_SUBSCRIPT) note_storage(s, d);
    if (d->kind == DCL_FUNC || d->kind == DCL_INIT || d->kind == DCL_SUBSCRIPT) note_params(s, d);
    note_if(s, dcl_opaque_count(s->cx, d) > 0, ONE_CAP_OPAQUE);
}

/* ---- Declarations of this file ---- */

/* Conformances are listed by type, and an extension in another file states its own: only those of this file count. */
static void note_conformances(Scan *s, const Dcl *type) {
    const DclConf *const *confs = NULL;
    uint32_t count = 0;
    if (!type || type->kind == DCL_PROTOCOL || !enter(s, &s->members, type->id)) return;
    if (!dcl_conformances(s->cx, type, &confs, &count)) {
        not_known(s, ONE_CAP_PROTOCOLS, "list of conformances", type);
        return;
    }
    for (uint32_t i = 0; i < count; i++) {
        const DclConf *c = confs[i];
        if (c->where->file != s->cx->file || (c->proto->flags & DCL_F_MARKER)) continue;
        bool codable = dcl_is_known(s->cx, c->proto, DCL_K_ENCODABLE) || dcl_is_known(s->cx, c->proto, DCL_K_DECODABLE);
        s->loc = c->where->loc;
        look_at_protocol(s, c->proto);
        note(s, ONE_CAP_PROTOCOLS);
        note_if(s, c->derived, codable ? ONE_CAP_CODABLE : ONE_CAP_DERIVED);
        note_if(s, c->conditional, ONE_CAP_GENERIC_TYPES);
        note_if(s, c->unavailable, ONE_CAP_AVAILABILITY);
        note_if(s, (c->proto->flags & DCL_F_OBJC) != 0, ONE_CAP_OBJC_CLASSES);
        note_isolation(s, c->iso);
    }
}

static bool has_foreign_ancestor(Scan *s, const Dcl *cls) {
    const GenSig *sig = NULL;
    const Ty *t = dcl_sig(s->cx, cls, &sig) ? dcl_self_type(s->cx, cls) : NULL;
    for (; t && t->kind == TY_NOMINAL; t = ty_superclass(s->cx, t, sig))
        if (dcl_foreign(s->cx, t->as.nominal.decl)) return true;
    if (t) not_known(s, ONE_CAP_OBJC_CLASSES, "superclass", cls);
    return false;
}

static void look_at_members(Scan *s, const Dcl *d) {
    DclList members = {0};
    if (!dcl_members(s->cx, d, &members)) {
        not_known(s, ONE_CAP_BASE, "list of members", d);
        return;
    }
    for (uint32_t i = 0; i < members.count; i++) look_at_decl(s, members.items[i]);
}

static void look_at_type_decl(Scan *s, const Dcl *d) {
    const Dcl *type = d->kind == DCL_EXTENSION ? dcl_nominal(s->cx, d) : d;
    if (!type) {
        not_known(s, ONE_CAP_BASE, "extended type", d);
        return;
    }
    if (d->kind == DCL_PROTOCOL) look_at_protocol(s, d);
    else look_at_type(s, dcl_self_type(s->cx, d));
    note_generics(s, d);
    if (d->kind == DCL_PROTOCOL) look_at_sig(s, dcl_req_sig(s->cx, d));
    if (d->kind != DCL_EXTENSION) note_isolation(s, dcl_isolation(s->cx, d));
    note_if(s, d->kind == DCL_CLASS && has_foreign_ancestor(s, d), ONE_CAP_OBJC_CLASSES);
    note_if(s, (d->flags & DCL_F_OBJC) != 0, ONE_CAP_OBJC_CLASSES);
    note_if(s, (d->flags & DCL_F_MAIN) != 0, ONE_CAP_GLOBALS);
    look_at_members(s, d);
    note_conformances(s, type);
}

static void look_at_decl(Scan *s, const Dcl *d) {
    s->loc = d->loc;
    note_if(s, (d->flags & (DCL_F_INLINABLE | DCL_F_TRANSPARENT | DCL_F_FROZEN)) != 0, ONE_CAP_LIBRARY);
    if (dcl_is_type(d) || d->kind == DCL_PROTOCOL || d->kind == DCL_EXTENSION) {
        look_at_type_decl(s, d);
        return;
    }
    note_if(s, d->kind == DCL_MACRO, ONE_CAP_MACROS);
    note_if(s, (d->flags & DCL_F_OBJC) != 0, ONE_CAP_OBJC_CLASSES);
    if (d->kind == DCL_DEINIT) {
        note_isolation(s, dcl_isolation(s->cx, d));
        return;
    }
    bool is_value = d->kind == DCL_FUNC || d->kind == DCL_INIT || d->kind == DCL_VAR || d->kind == DCL_SUBSCRIPT ||
                    d->kind == DCL_CASE || d->kind == DCL_ACCESSOR;
    if (is_value && enter(s, &s->decls, d->id)) note_value(s, d);
}

/* ---- Uses ---- */

static void note_reach(Scan *s, const Dcl *d) {
    switch (dcl_reach(s->cx, d)) {
    case DCL_HERE:
    case DCL_SIBLING:
    case DCL_EXTERNAL: break;
    case DCL_CLIENT: note(s, ONE_CAP_CLIENT_BODIES); break;
    case DCL_BACK_DEPLOY: note(s, ONE_CAP_AVAILABILITY); break;
    case DCL_OBJC: note(s, ONE_CAP_OBJC_CALLS); break;
    case DCL_C: note(s, ONE_CAP_C_INTEROP); break;
    case DCL_INLINE_C: note(s, ONE_CAP_INLINE_C); break;
    case DCL_NOWHERE:
    case DCL_REACH_UNKNOWN:
        one_refuse(s->cx, ONE_TREE, ONE_WHY_UNKNOWN, ONE_CAP_BASE, s->loc, "the place of a declaration is not known: %.*s",
                   (int)d->name.len, d->name.ptr);
        break;
    }
}

static void look_at_use(Scan *s, const Dcl *d) {
    if (!d || !enter(s, &s->decls, d->id)) return;
    if (dcl_is_type(d) || d->kind == DCL_PROTOCOL) {
        note_nominal(s, d);
        return;
    }
    const Dcl *type = dcl_nominal(s->cx, d);
    OneCap cap;
    if (d->kind != DCL_PARAM && !dcl_is_local(d)) note_reach(s, d);
    if (is_task_library(s, d) && !(type && known_type_cap(s, type, &cap))) note(s, ONE_CAP_STRUCTURED);
    note_value(s, d);
}

static void look_at_ref(Scan *s, const TtRef *ref) {
    static const uint8_t caps[] = {
        [TT_DIRECT] = ONE_CAP_BASE,         [TT_CLASS] = ONE_CAP_CLASSES,
        [TT_SUPER] = ONE_CAP_CLASSES,       [TT_WITNESS] = ONE_CAP_PROTOCOLS,
        [TT_OBJC] = ONE_CAP_OBJC_CALLS,     [TT_OBJC_SUPER] = ONE_CAP_OBJC_CALLS,
        [TT_VALUE] = ONE_CAP_CLOSURES,
    };
    _Static_assert(sizeof(caps) == TT_VALUE + 1, "every way to reach a function has a capability");
    note(s, (OneCap)caps[ref->dispatch]);
    look_at_use(s, ref->decl);
    look_at_subs(s, ref->subs);
    if (ref->base) look_at_expr(s, ref->base);
}

/* A property that is not touched directly: another file's class, a library. */
static void look_at_property(Scan *s, const TtRef *ref) {
    look_at_ref(s, ref);
    note_if(s, !ref->direct_storage, ONE_CAP_ACCESSORS);
}

static void look_at_effects(Scan *s, bool can_throw, bool is_async, const TtHop *hop) {
    note_if(s, can_throw, ONE_CAP_ERRORS);
    note_if(s, is_async, ONE_CAP_ASYNC);
    if (!hop->needed) return;
    note(s, ONE_CAP_ISOLATION);
    note_isolation(s, hop->to);
    if (hop->actor) look_at_expr(s, hop->actor);
}

static void look_at_args(Scan *s, const TtArg *args, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) {
        note_if(s, args[i].kind == TT_ARG_PACK, ONE_CAP_PACKS);
        note_if(s, args[i].kind == TT_ARG_VARIADIC, ONE_CAP_COLLECTIONS);
        if (args[i].expr) look_at_expr(s, args[i].expr);
        for (uint32_t j = 0; j < args[i].item_count; j++) look_at_expr(s, args[i].items[j]);
    }
}

static void look_at_call(Scan *s, const TtCall *call) {
    look_at_ref(s, &call->callee);
    if (call->value) look_at_expr(s, call->value);
    if (call->func_type && call->func_type->kind == TY_FUNC) look_at_signature(s, &call->func_type->as.func);
    look_at_args(s, call->args, call->arg_count);
    look_at_effects(s, call->can_throw, call->is_async, &call->hop);
}

static void look_at_key_path(Scan *s, const TtKeyPath *path) {
    look_at_type(s, path->root);
    look_at_type(s, path->value);
    for (uint32_t i = 0; i < path->part_count; i++) {
        const TtKeyPathPart *part = &path->parts[i];
        look_at_type(s, part->type);
        if (part->kind == TT_KP_STORED || part->kind == TT_KP_COMPUTED) look_at_ref(s, &part->ref);
        note_if(s, part->kind == TT_KP_COMPUTED, ONE_CAP_ACCESSORS);
        note_if(s, part->kind == TT_KP_CHAIN || part->kind == TT_KP_FORCE || part->kind == TT_KP_WRAP, ONE_CAP_OPTIONALS);
        note_if(s, part->kind == TT_KP_TUPLE, ONE_CAP_TUPLES);
        look_at_args(s, part->args, part->arg_count);
    }
}

static const uint8_t conversion_caps[TT_C_COUNT] = {
    [TT_C_WRAP] = ONE_CAP_OPTIONALS,            [TT_C_MAP_OPTIONAL] = ONE_CAP_OPTIONALS,
    [TT_C_IUO] = ONE_CAP_OPTIONALS,             [TT_C_TUPLE] = ONE_CAP_TUPLES,
    [TT_C_UPCAST] = ONE_CAP_CLASSES,            [TT_C_UPCAST_META] = ONE_CAP_CLASSES,
    [TT_C_LVALUE_REF] = ONE_CAP_CLASSES,        [TT_C_ERASE] = ONE_CAP_EXISTENTIALS,
    [TT_C_ERASE_META] = ONE_CAP_EXISTENTIALS,   [TT_C_EXIST_TO_EXIST] = ONE_CAP_EXISTENTIALS,
    [TT_C_FUNC] = ONE_CAP_CLOSURES,             [TT_C_COLLECTION] = ONE_CAP_COLLECTIONS,
    [TT_C_HASHABLE] = ONE_CAP_COLLECTIONS,      [TT_C_BRIDGE_TO_OBJC] = ONE_CAP_OBJC_CALLS,
    [TT_C_BRIDGE_FROM_OBJC] = ONE_CAP_OBJC_CALLS, [TT_C_META_TO_OBJECT] = ONE_CAP_OBJC_CALLS,
    [TT_C_CF] = ONE_CAP_C_INTEROP,              [TT_C_INOUT_TO_PTR] = ONE_CAP_C_INTEROP,
    [TT_C_ARRAY_TO_PTR] = ONE_CAP_C_INTEROP,    [TT_C_STRING_TO_PTR] = ONE_CAP_C_INTEROP,
    [TT_C_PTR_TO_PTR] = ONE_CAP_C_INTEROP,      [TT_C_DOUBLE_CGFLOAT] = ONE_CAP_BASE,
    [TT_C_TO_OPAQUE] = ONE_CAP_OPAQUE,          [TT_C_FROM_OPAQUE] = ONE_CAP_OPAQUE,
    [TT_C_ERROR] = ONE_CAP_ERRORS,
};
_Static_assert(TT_C_COUNT == 26, "a new conversion needs its capability in this table");

static bool is_error_type(Scan *s, const Ty *t) {
    if (!t || t->kind != TY_EXIST) return false;
    bool found = false;
    for (uint32_t i = 0; i < t->as.exist.proto_count; i++) {
        if (dcl_is_known(s->cx, t->as.exist.protos[i], DCL_K_ERROR)) found = true;
        else if (!(t->as.exist.protos[i]->flags & DCL_F_MARKER)) return false;
    }
    return found;
}

static void look_at_conversion(Scan *s, const TtExpr *e) {
    bool to_error = e->as.convert.how == TT_C_ERASE && is_error_type(s, e->ty);
    note(s, to_error ? ONE_CAP_ERRORS : (OneCap)conversion_caps[e->as.convert.how]);
    look_at_expr(s, e->as.convert.expr);
    if (e->as.convert.inner) look_at_expr(s, e->as.convert.inner);
    if (e->as.convert.inner2) look_at_expr(s, e->as.convert.inner2);
    for (uint32_t i = 0; i < e->as.convert.elem_count; i++) look_at_expr(s, e->as.convert.elems[i]);
    for (uint32_t i = 0; i < e->as.convert.conf_count; i++) {
        const Conf *conf = e->as.convert.confs[i];
        if (conf && conf->stated) note_isolation(s, conf->stated->iso);
    }
}

/* ---- Expressions ---- */

static const uint8_t expr_caps[] = {
#define TT_EXPR(ID, name, cap) [TT_E_##ID] = ONE_CAP_##cap,
#include "tt_nodes.def"
};
static const uint8_t stmt_caps[] = {
#define TT_STMT(ID, name, cap) [TT_S_##ID] = ONE_CAP_##cap,
#include "tt_nodes.def"
};

static void look_at_list(Scan *s, TtExpr *const *items, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) look_at_expr(s, items[i]);
}

static void look_at_expr(Scan *s, const TtExpr *e) {
    if (e->loc.line) s->loc = e->loc;
    note(s, (OneCap)expr_caps[e->kind]);
    look_at_type(s, e->ty);
    switch (e->kind) {
    case TT_E_INT: case TT_E_FLOAT: case TT_E_BOOL: case TT_E_STRING: case TT_E_NIL: case TT_E_REGEX:
        if (e->as.lit.init.decl) look_at_ref(s, &e->as.lit.init);
        break;
    case TT_E_ARRAY: case TT_E_DICT: case TT_E_TUPLE:
        look_at_list(s, e->as.list.items, e->as.list.count);
        if (e->as.list.init.decl) look_at_ref(s, &e->as.list.init);
        break;
    case TT_E_VAR: {
        const Dcl *d = e->as.ref.decl;
        if (d && is_member_global(d) && !dcl_is_local(d)) look_at_property(s, &e->as.ref);
        else look_at_ref(s, &e->as.ref);
        break;
    }
    case TT_E_MEMBER:
        look_at_property(s, &e->as.ref);
        break;
    case TT_E_FUNC: case TT_E_SELECTOR:
        look_at_ref(s, &e->as.ref);
        break;
    case TT_E_CALL: case TT_E_CASE: case TT_E_SUBSCRIPT:
        look_at_call(s, &e->as.call);
        break;
    case TT_E_ELEM:
        look_at_expr(s, e->as.elem.base);
        break;
    case TT_E_CLOSURE:
        look_at_body(s, e->as.closure);
        break;
    case TT_E_KEYPATH:
        look_at_key_path(s, e->as.keypath);
        break;
    case TT_E_ASSIGN: case TT_E_APPLY_KEYPATH:
        look_at_expr(s, e->as.binary.lhs);
        look_at_expr(s, e->as.binary.rhs);
        break;
    case TT_E_LOAD:
        look_at_expr(s, e->as.load.place);
        look_at_effects(s, e->as.load.can_throw, e->as.load.is_async, &e->as.load.hop);
        break;
    case TT_E_DISCARD: case TT_E_INOUT: case TT_E_OPT_SCOPE: case TT_E_OPT_BIND: case TT_E_FORCE: case TT_E_TRY: case TT_E_TRY_OPT:
    case TT_E_TRY_FORCE: case TT_E_AWAIT: case TT_E_TYPE_OF: case TT_E_CONSUME: case TT_E_COPY: case TT_E_PACK_EXPAND:
    case TT_E_PACK_EACH: case TT_E_NEVER: case TT_E_TYPE_VALUE:
        if (e->as.unary) look_at_expr(s, e->as.unary);
        break;
    case TT_E_TERNARY:
        look_at_expr(s, e->as.ternary.cond);
        look_at_expr(s, e->as.ternary.yes);
        look_at_expr(s, e->as.ternary.no);
        break;
    case TT_E_STMT:
        look_at_stmt(s, e->as.stmt);
        break;
    case TT_E_IS: case TT_E_AS_OPT: case TT_E_AS_FORCE:
        look_at_expr(s, e->as.cast.expr);
        look_at_type(s, e->as.cast.to);
        note_if(s, e->as.cast.bridges, ONE_CAP_OBJC_CALLS);
        break;
    case TT_E_CONVERT:
        look_at_conversion(s, e);
        break;
    case TT_E_OPEN: case TT_E_LET: case TT_E_MAKE_ESCAPABLE:
        look_at_expr(s, e->as.open.value);
        look_at_expr(s, e->as.open.body);
        break;
    case TT_E_DEFAULT_ARG:
        look_at_use(s, e->as.default_arg.func);
        look_at_subs(s, e->as.default_arg.subs);
        break;
    case TT_E_BUILTIN:
        look_at_subs(s, e->as.builtin.subs);
        look_at_list(s, e->as.builtin.args, e->as.builtin.arg_count);
        break;
    case TT_E_TYPE: case TT_E_PLACEHOLDER: case TT_E_AVAILABLE: case TT_E_CURRENT_ISO: case TT_E_IMAGE_HANDLE:
    case TT_E_NONE: case TT_E_COUNT:
        break;
    }
}

/* ---- Patterns, statements, bodies ---- */

static void look_at_pattern(Scan *s, const TtPat *p) {
    look_at_type(s, p->ty);
    look_at_type(s, p->cast);
    note_if(s, p->kind == TT_P_CASE, ONE_CAP_ENUMS);
    note_if(s, p->kind == TT_P_SOME, ONE_CAP_OPTIONALS);
    note_if(s, p->kind == TT_P_IS, ONE_CAP_CASTS);
    note_if(s, p->kind == TT_P_CASE || p->kind == TT_P_IS || p->kind == TT_P_EXPR, ONE_CAP_PATTERNS);
    if (p->decl) look_at_use(s, p->decl);
    if (p->match) look_at_expr(s, p->match);
    for (uint32_t i = 0; i < p->sub_count; i++) look_at_pattern(s, p->subs[i]);
}

static void look_at_stmts(Scan *s, TtStmt *const *items, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) look_at_stmt(s, items[i]);
}

static void look_at_conds(Scan *s, const TtCond *conds, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) {
        look_at_expr(s, conds[i].expr);
        if (conds[i].pat) look_at_pattern(s, conds[i].pat);
    }
}

static void look_at_clauses(Scan *s, const TtClause *clauses, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) {
        const TtClause *c = &clauses[i];
        note(s, ONE_CAP_PATTERNS);
        for (uint32_t j = 0; j < c->pat_count; j++) {
            look_at_pattern(s, c->pats[j]);
            if (c->wheres && c->wheres[j]) look_at_expr(s, c->wheres[j]);
        }
        look_at_stmts(s, c->body, c->body_count);
    }
}

static void look_at_stmt(Scan *s, const TtStmt *stmt) {
    if (stmt->loc.line) s->loc = stmt->loc;
    note(s, (OneCap)stmt_caps[stmt->kind]);
    switch (stmt->kind) {
    case TT_S_EXPR: case TT_S_RETURN: case TT_S_THROW: case TT_S_YIELD_VALUE: case TT_S_YIELD: case TT_S_DISCARD:
        if (stmt->as.expr) look_at_expr(s, stmt->as.expr);
        break;
    case TT_S_LET_VAR: case TT_S_ASYNC_LET:
        look_at_pattern(s, stmt->as.let_var.pat);
        if (stmt->as.let_var.init) look_at_expr(s, stmt->as.let_var.init);
        break;
    case TT_S_FUNC:
        look_at_body(s, stmt->as.func);
        break;
    case TT_S_TYPE:
        look_at_decl(s, stmt->as.decl);
        break;
    case TT_S_DEFER: case TT_S_BLOCK:
        look_at_stmts(s, stmt->as.block.items, stmt->as.block.count);
        break;
    case TT_S_IF: case TT_S_GUARD:
        look_at_conds(s, stmt->as.if_.conds, stmt->as.if_.cond_count);
        look_at_stmts(s, stmt->as.if_.then_items, stmt->as.if_.then_count);
        look_at_stmts(s, stmt->as.if_.else_items, stmt->as.if_.else_count);
        break;
    case TT_S_WHILE: case TT_S_REPEAT:
        look_at_conds(s, stmt->as.loop.conds, stmt->as.loop.cond_count);
        look_at_stmts(s, stmt->as.loop.items, stmt->as.loop.count);
        break;
    case TT_S_FOR_IN:
        note_if(s, stmt->as.for_in.is_async, ONE_CAP_STRUCTURED);
        look_at_pattern(s, stmt->as.for_in.pat);
        look_at_expr(s, stmt->as.for_in.make_iterator);
        if (stmt->as.for_in.next) look_at_expr(s, stmt->as.for_in.next);
        if (stmt->as.for_in.where) look_at_expr(s, stmt->as.for_in.where);
        look_at_stmts(s, stmt->as.for_in.items, stmt->as.for_in.count);
        break;
    case TT_S_SWITCH:
        look_at_expr(s, stmt->as.switch_.subject);
        look_at_clauses(s, stmt->as.switch_.clauses, stmt->as.switch_.clause_count);
        break;
    case TT_S_DO:
        look_at_stmts(s, stmt->as.do_.items, stmt->as.do_.count);
        look_at_clauses(s, stmt->as.do_.catches, stmt->as.do_.catch_count);
        look_at_type(s, stmt->as.do_.thrown);
        break;
    case TT_S_BREAK: case TT_S_CONTINUE: case TT_S_FALLTHROUGH:
    case TT_S_NONE: case TT_S_COUNT:
        break;
    }
}

static void look_at_body(Scan *s, const TtBody *body) {
    if (body->refused) return;         /* parts of it may be missing, and it has its reason already */
    if (body->loc.line) s->loc = body->loc;
    if (body->decl) look_at_use(s, body->decl);
    if (body->type && body->type->kind == TY_FUNC) look_at_signature(s, &body->type->as.func);
    look_at_sig(s, body->sig);
    note_isolation(s, body->iso);
    for (uint32_t i = 0; i < body->param_count; i++) look_at_use(s, body->params[i]);
    for (uint32_t i = 0; i < body->capture_count; i++) {
        const TtCapture *c = &body->captures[i];
        look_at_type(s, c->type);
        note_if(s, c->kind == TT_CAP_WEAK || c->kind == TT_CAP_UNOWNED || c->kind == TT_CAP_UNMANAGED, ONE_CAP_CLASSES);
        if (c->init) look_at_expr(s, c->init);
    }
    look_at_stmts(s, body->stmts, body->stmt_count);
}

/* ---- The file ---- */

static void look_at_declarations(Scan *s, const TtFile *file) {
    DclList top = {0};
    if (dcl_top_level(s->cx, s->cx->file, &top))
        for (uint32_t i = 0; i < top.count; i++) look_at_decl(s, top.items[i]);
    else not_known(s, ONE_CAP_BASE, "place in the file", NULL);
    for (uint32_t i = 0; i < file->types.count; i++) {
        s->loc = file->types.items[i]->loc;
        look_at_type(s, dcl_self_type(s->cx, file->types.items[i]));
    }
}

bool one_scan_caps(OneCx *cx, const TtFile *file) {
    uint32_t mark = one_mark(cx);
    const Dcl *actor = dcl_known(cx, DCL_K_ACTOR);
    Scan s = {.cx = cx, .concurrency = actor ? dcl_module_of(actor) : NULL};
    note(&s, ONE_CAP_BASE);
    note_if(&s, cx->options->evolution, ONE_CAP_LIBRARY);
    look_at_declarations(&s, file);
    for (uint32_t i = 0; i < file->bodies.count; i++) look_at_body(&s, file->bodies.items[i]);
    for (uint32_t i = 0; i < file->globals.count; i++) {
        const TtGlobal *g = &file->globals.items[i];
        note(&s, ONE_CAP_GLOBALS);
        for (uint32_t j = 0; j < g->var_count; j++) look_at_use(&s, g->vars[j]);
        if (g->pat) look_at_pattern(&s, g->pat);
        if (g->init) look_at_body(&s, g->init);
    }
    if (file->main) {
        note(&s, ONE_CAP_GLOBALS);
        look_at_body(&s, file->main);
    }
    return one_clean_since(cx, mark);
}
