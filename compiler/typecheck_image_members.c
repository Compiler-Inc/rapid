#define _POSIX_C_SOURCE 200809L

#include "typecheck_image.h"

/* Members of a type by name: its own, those of its extensions, of its superclasses and of the
 * protocols it conforms to. */

/* Where members come from. `type` is that place as the type asked about sees it. */
typedef struct Owner {
    uint32_t tid;
    TcType *type;
    const AstWhereClause *where;   /* when the program makes the type conform only then */
} Owner;

typedef struct Found {
    TcImageMembers list;
    const TcMemberDef **items;
    uint32_t *owners;              /* of each item, in `places` */
    uint32_t cap;
    Owner *places;
    uint32_t place_count;
    uint32_t tid, imports, file, hash;
    uint64_t program;              /* how many members the program had given to the places */
    StrView name;
    struct Found *next;
} Found;

struct TcImageLookup {
    Found **buckets;
    uint32_t count, cap;
};

/* ---- Where to look ---- */

static bool is_protocol(const TcContext *ctx, uint32_t tid) { return ctx->typedefs[tid].kind == TC_NOM_PROTOCOL; }

static bool from_header(TcContext *ctx, uint32_t tid) {
    SdkDecl d;
    SdkDeclId id = tc_image_id(ctx, tid);
    return id != SDK_NONE && sdk_decl(ctx->opts.image, id, &d) && (d.flags & SDK_DECL_FROM_CLANG);
}

/* The header says that its class has designated initializers that Swift does not see. */
static bool hides_designated(TcContext *ctx, uint32_t tid) {
    SdkForeign f;
    const SdkDeclId id = tc_image_id(ctx, tid);
    return id != SDK_NONE && sdk_foreign(ctx->opts.image, id, &f) && (f.flags & SDK_FOREIGN_MISSING_INITS);
}

/* A class passes initializers on to a subclass that has no designated one of its own, and always
 * to one that a header declares. */
static bool inherits_inits(TcContext *ctx, uint32_t tid) {
    SdkDeclId id = tc_image_id(ctx, tid);
    if (id == SDK_NONE) return !ctx->typedefs[tid].has_designated_init || ctx->typedefs[tid].overrides_init;
    if (from_header(ctx, tid)) return true;
    SdkIds inits = sdk_members(ctx->opts.image, id, sv_from_cstr("init"));
    for (uint32_t i = 0; i < inits.count; ++i) {
        const AstDecl *d = sdk_ast(ctx->opts.image, inits.ids[i]);
        if (!d || !(d->mods & MOD_CONVENIENCE)) return false;
    }
    return true;
}


/* The class in `any C & P`, and the one that a protocol demands. The list is kept for every place that asks,
 * so the bounds around this one must not count. */
static TcType *class_part(TcContext *ctx, TcType *self) {
    TcAside aside;
    tc_step_aside(ctx, &aside);
    TcType *part = tc_image_class_bound(ctx, self);
    tc_step_back(ctx, &aside);
    return part;
}

static void find_places(TcContext *ctx, Found *f) {
    const uint32_t *protocols;
    bool unknown, init = sv_eq_cstr(f->name, "init");
    uint32_t count = tc_image_protocols(ctx, f->tid, &protocols, &unknown), classes = 1;
    if (unknown) f->list.unknown = true;
    Owner chain[64];
    chain[0] = (Owner){.tid = f->tid};
    chain[0].type = is_protocol(ctx, f->tid) ? tc_image_self(ctx, f->tid)
                                             : tc_build_owner_self_type(ctx, &ctx->typedefs[f->tid], f->tid);
    while (!init || inherits_inits(ctx, chain[classes - 1u].tid)) {
        TcType *super = classes == 1u && is_protocol(ctx, f->tid) ? class_part(ctx, chain[0].type)
                      : tc_image_superclass(ctx, chain[classes - 1u].type, chain[classes - 1u].tid);
        if (!super) break;
        uint32_t tid = super->kind == TC_TY_ERROR ? TC_NO_INDEX : tc_get_type_def_for_type(ctx, super);
        if (tid == TC_NO_INDEX || classes == 64u) {
            f->list.unknown = true;
            break;
        }
        if (init && hides_designated(ctx, tid)) break;
        chain[classes++] = (Owner){.tid = tid, .type = super};
    }
    /* Public extension members on a same-module @usableFromInline/internal protocol
     * (e.g. `_ArrayProtocol.filter -> [Element]`) are visible on conforming types. */
    SdkDeclId owner_id = !is_protocol(ctx, f->tid) ? tc_image_id(ctx, f->tid) : SDK_NONE;
    SdkDecl owner_decl;
    SdkIds raw_protos = owner_id != SDK_NONE && sdk_decl(ctx->opts.image, owner_id, &owner_decl)
                      ? sdk_all_protocols(ctx->opts.image, owner_id) : (SdkIds){0};
    Owner extra[32];
    uint32_t extra_count = 0;
    for (uint32_t i = 0; i < raw_protos.count && extra_count < 32u; ++i) {
        SdkDecl pd;
        SdkConformance c;
        if (!sdk_decl(ctx->opts.image, raw_protos.ids[i], &pd) || pd.module != owner_decl.module ||
            (pd.flags & (SDK_DECL_UNAVAILABLE | SDK_DECL_SPI)) ||
            (!(pd.flags & SDK_DECL_USABLE_FROM_INLINE) && !(pd.mods & (MOD_PACKAGE | MOD_INTERNAL)))) continue;
        if (!sdk_find_conformance(ctx->opts.image, owner_id, raw_protos.ids[i], &c) || c.is_unavailable) continue;
        uint32_t ptid = tc_image_typedef(ctx, raw_protos.ids[i]);
        if (ptid == TC_NO_INDEX || ptid == f->tid) continue;
        bool seen = false;
        for (uint32_t j = 0; j < count && !seen; ++j) seen = protocols[j] == ptid;
        for (uint32_t j = 0; j < extra_count && !seen; ++j) seen = extra[j].tid == ptid;
        if (!seen) extra[extra_count++] = (Owner){ptid, chain[0].type, tc_image_stated_where(ctx, f->tid, ptid)};
    }
    f->places = ARENA_ALLOC_N(&ctx->arena, Owner, classes + count + extra_count);
    memcpy(f->places, chain, classes * sizeof(Owner));
    f->place_count = classes;
    for (uint32_t i = 0; i < count; ++i)
        if (protocols[i] != f->tid)
            f->places[f->place_count++] = (Owner){protocols[i], chain[0].type, tc_image_stated_where(ctx, f->tid, protocols[i])};
    for (uint32_t i = 0; i < extra_count; ++i)
        f->places[f->place_count++] = extra[i];
}

static uint64_t program_members(const TcContext *ctx, const Found *f) {
    uint64_t n = 0;
    for (uint32_t i = 0; i < f->place_count; ++i) n += ctx->typedefs[f->places[i].tid].member_count;
    return n;
}

/* ---- Collecting ---- */

static bool same_type_in(TcContext *ctx, TcType *a, const Owner *in_a, TcType *b, const Owner *in_b) {
    const TcType *types[2] = {in_a->type, in_b->type};
    const Owner *owners[2] = {in_a, in_b};
    TcType *result[2] = {a, b};
    for (unsigned k = 0; k < 2u; ++k) {
        TcSubst sub = {.self_type = (TcType *)(uintptr_t)types[k]};
        if (!result[k]) return a == b;
        if (ctx->typedefs[owners[k]->tid].kind != TC_NOM_PROTOCOL)
            tc_bind_type_args(ctx, &sub, sub.self_type, owners[k]->tid);
        result[k] = tc_subst(ctx, result[k], &sub, 0);
    }
    return tc_type_same(ctx, result[0], result[1]);
}

/* A header does not say that a method overrides one of a superclass. The selector does, whatever
 * the types are. */
static bool same_selector(TcContext *ctx, const TcMemberDef *a, const TcMemberDef *b) {
    SdkForeign x, y;
    return a->image_id && b->image_id && sdk_foreign(ctx->opts.image, a->image_id, &x) &&
           sdk_foreign(ctx->opts.image, b->image_id, &y) && x.selector && y.selector && *x.selector &&
           !strcmp(x.selector, y.selector);
}

/* The earlier one that overrides this one, or TC_NO_INDEX. */
static uint32_t overriding(TcContext *ctx, const Found *f, const TcMemberDef *m, uint32_t owner) {
    for (uint32_t i = 0; i < f->list.count; ++i) {
        const TcMemberDef *by = f->items[i];
        if (!by->ast_decl || f->owners[i] == owner || by->is_static != m->is_static || by->param_count != m->param_count ||
            (by->kind == TC_MEM_FUNC) != (m->kind == TC_MEM_FUNC)) continue;
        if (!is_protocol(ctx, f->places[owner].tid) && same_selector(ctx, by, m)) return i;
        /* Nor does it when it declares a property again. A required init is one without saying `override`,
         * and a convenience init overrides a superclass convenience init without saying `override`. */
        if (!(by->ast_decl->mods & (MOD_OVERRIDE | MOD_REQUIRED)) &&
            !(by->kind == TC_MEM_INIT && m->kind == TC_MEM_INIT && (by->ast_decl->mods & MOD_CONVENIENCE)) &&
            !from_header(ctx, f->places[f->owners[i]].tid)) continue;
        bool same = true;
        for (uint32_t k = 0; same && k < m->param_count; ++k)
            same = sv_eq(by->params[k].label, m->params[k].label) &&
                   same_type_in(ctx, by->params[k].type, &f->places[f->owners[i]], m->params[k].type, &f->places[owner]);
        if (same) return i;
    }
    return TC_NO_INDEX;
}

static bool refines(TcContext *ctx, uint32_t tid, uint32_t other) {
    const uint32_t *protocols;
    bool unknown;
    uint32_t count = tc_image_protocols(ctx, tid, &protocols, &unknown);
    for (uint32_t i = 0; i < count; ++i)
        if (protocols[i] == other) return true;
    return false;
}

/* Two protocols, neither of which refines the other, override one requirement, and only one of them
 * adds a setter: a read means the other one, a change means the one with the setter. */
static void pair(TcContext *ctx, Found *f, uint32_t k, const TcMemberDef *m, uint32_t owner) {
    const TcMemberDef *by = f->items[k];
    uint32_t first = f->places[f->owners[k]].tid, second = f->places[owner].tid;
    if (by->is_mutable == m->is_mutable || by->settable_twin || !m->ast_decl || !(m->ast_decl->mods & MOD_OVERRIDE) ||
        !is_protocol(ctx, first) || !is_protocol(ctx, second) || refines(ctx, first, second)) return;
    TcMemberDef *read = ARENA_ALLOC(&ctx->arena, TcMemberDef);
    *read = by->is_mutable ? *m : *by;
    read->settable_twin = by->is_mutable ? by : m;
    if (by->is_mutable) f->owners[k] = owner;
    f->items[k] = read;
}

static void add(TcContext *ctx, Found *f, const TcMemberDef *m, uint32_t owner) {
    uint32_t by = owner ? overriding(ctx, f, m, owner) : TC_NO_INDEX;
    if (by != TC_NO_INDEX) {
        pair(ctx, f, by, m, owner);
        return;
    }
    if (f->list.count == f->cap) {
        uint32_t cap = f->cap ? f->cap * 2u : 4u;
        const TcMemberDef **items = ARENA_ALLOC_N(&ctx->arena, const TcMemberDef *, cap);
        uint32_t *owners = ARENA_ALLOC_N(&ctx->arena, uint32_t, cap);
        if (f->cap) memcpy(items, f->items, f->cap * sizeof(*items));
        if (f->cap) memcpy(owners, f->owners, f->cap * sizeof(*owners));
        f->items = items;
        f->owners = owners;
        f->cap = cap;
    }
    f->owners[f->list.count] = owner;
    f->items[f->list.count++] = m;
    f->list.items = f->items;
}

static const TcMemberDef *with_condition(TcContext *ctx, const TcMemberDef *m, const AstWhereClause *where) {
    if (!where) return m;
    TcMemberDef *copy = ARENA_ALLOC(&ctx->arena, TcMemberDef);
    *copy = *m;
    copy->conformance_where = where;
    return copy;
}

/* A header can name a function `Point.init(x:y:)`, which then stands in an extension. Beside the init that every C struct
 * gets, with the same labels, it is not seen, whatever its types are. */
static bool gives_way_to_fields(TcContext *ctx, const SdkIds *inits, uint32_t at) {
    const TcMemberDef *m = tc_image_member(ctx, inits->ids[at]);
    for (uint32_t i = 0; m && i < inits->count; ++i) {
        SdkDecl d;
        if (i == at || !sdk_decl(ctx->opts.image, inits->ids[i], &d) || !(d.flags & SDK_DECL_FROM_CLANG) ||
            (d.flags & SDK_DECL_EXTENSION_MEMBER)) continue;
        const TcMemberDef *other = tc_image_member(ctx, inits->ids[i]);
        bool same = other && other->param_count == m->param_count;
        for (uint32_t k = 0; same && k < m->param_count; ++k)
            same = sv_eq(other->params[k].label, m->params[k].label);
        if (same) return true;
    }
    return false;
}

static bool subclass_defines_designated_init(const TcContext *ctx, const Found *f, uint32_t owner) {
    for (uint32_t c = 0; c < owner; ++c) {
        const uint32_t ctid = f->places[c].tid;
        if (is_protocol(ctx, ctid)) continue;
        if (ctx->typedefs[ctid].has_designated_init && tc_image_id(ctx, ctid) == SDK_NONE) return true;
    }
    return false;
}

/* An overlay can restate a header's method or subscript on the same type.
 * Keep genuine overloads, including ones distinguished by result type. */
static bool restated_in_swift(TcContext *ctx, SdkIds ids, const SdkDecl *d, const TcMemberDef *m) {
    if (!(d->flags & SDK_DECL_FROM_CLANG) || (m->kind != TC_MEM_FUNC && m->kind != TC_MEM_SUBSCRIPT) ||
        m->gen_param_count || m->not_known || !m->ret_type) return false;
    for (uint32_t i = 0; i < ids.count; ++i) {
        SdkDecl other;
        if (!sdk_decl(ctx->opts.image, ids.ids[i], &other) || other.module != d->module || other.kind != d->kind ||
            (other.flags & SDK_DECL_FROM_CLANG) || !tc_image_sees_member(ctx, d->nominal, ids.ids[i])) continue;
        const TcMemberDef *own = tc_image_member(ctx, ids.ids[i]);
        if (!own || own->gen_param_count || (own->extension_where && own->extension_where->req_count) ||
            own->not_known || !own->ret_type || own->is_static != m->is_static ||
            own->is_async != m->is_async || own->is_throws != m->is_throws || (m->is_mutable && !own->is_mutable) ||
            own->param_count != m->param_count || !tc_type_same(ctx, own->ret_type, m->ret_type)) continue;
        bool same = true;
        for (uint32_t k = 0; same && k < m->param_count; ++k)
            same = own->params[k].is_inout == m->params[k].is_inout && own->params[k].is_variadic == m->params[k].is_variadic &&
                   sv_eq(own->params[k].label, m->params[k].label) &&
                   tc_type_same(ctx, own->params[k].type, m->params[k].type);
        if (same) return true;
    }
    return false;
}

static void add_from_image(TcContext *ctx, Found *f, uint32_t owner, bool requirements) {
    SdkDeclId id = tc_image_id(ctx, f->places[owner].tid);
    SdkIds ids = id != SDK_NONE ? sdk_members(ctx->opts.image, id, f->name) : (SdkIds){0};
    const bool only_conv_or_req = owner > 0 && sv_eq_cstr(f->name, "init") && !is_protocol(ctx, f->places[owner].tid) &&
                                  subclass_defines_designated_init(ctx, f, owner);
    for (uint32_t i = 0; i < ids.count; ++i) {
        SdkDecl d;
        if (!tc_image_sees_member(ctx, id, ids.ids[i]) || !sdk_decl(ctx->opts.image, ids.ids[i], &d)) continue;
        if (!requirements && !(d.flags & SDK_DECL_EXTENSION_MEMBER)) continue;
        if (d.kind == DECL_INIT && (d.flags & SDK_DECL_FROM_CLANG) && (d.flags & SDK_DECL_EXTENSION_MEMBER) &&
            gives_way_to_fields(ctx, &ids, i)) continue;
        const TcMemberDef *m = tc_image_member(ctx, ids.ids[i]);
        if (m && ids.count > 1 && restated_in_swift(ctx, ids, &d, m)) continue;
        if (m && only_conv_or_req && m->kind == TC_MEM_INIT && m->ast_decl &&
            !(m->ast_decl->mods & (MOD_CONVENIENCE | MOD_REQUIRED))) continue;
        if (m) add(ctx, f, with_condition(ctx, m, f->places[owner].where), owner);
    }
}

/* The entry of a library type can also hold members from a table that the image replaces. In a type of the program a
 * member without a tree is one that the language adds, such as the initializer that takes the fields. */
static void add_from_program(TcContext *ctx, Found *f, uint32_t owner, bool requirements) {
    uint32_t tid = f->places[owner].tid;
    const TcType *type = f->places[owner].type;
    /* Void is a tuple: no library declares it, and Void() is a rule of the language. */
    const bool is_void = type->kind == TC_TY_PRIM && type->as.prim == TC_PRIM_VOID;
    const bool library = !is_void && !tc_is_program_type(&ctx->typedefs[tid]);
    const bool only_conv_or_req = owner > 0 && sv_eq_cstr(f->name, "init") && !is_protocol(ctx, tid) &&
                                  subclass_defines_designated_init(ctx, f, owner);
    /* Nothing describes a library type that the image lacks. */
    if (library && tc_image_id(ctx, tid) == SDK_NONE && !ctx->typedefs[tid].part_count) f->list.unknown = true;
    for (uint32_t i = tc_next_member_named(&ctx->typedefs[tid], f->name, 0); i != TC_NO_INDEX;
         i = tc_next_member_named(&ctx->typedefs[tid], f->name, i + 1u)) {
        const TcMemberDef *m = &ctx->typedefs[tid].members[i];
        if (library && !m->ast_decl && m->origin != TC_ORIGIN_MODULE) continue;
        if (!requirements && !m->is_protocol_default) continue;
        if (only_conv_or_req && m->kind == TC_MEM_INIT && m->ast_decl &&
            !(m->ast_decl->mods & (MOD_CONVENIENCE | MOD_REQUIRED))) continue;
        TcMemberDef *kept = ARENA_ALLOC(&ctx->arena, TcMemberDef); /* the table can move */
        *kept = *m;
        if (f->places[owner].where) kept->conformance_where = f->places[owner].where;
        add(ctx, f, kept, owner);
    }
}

/* Both come from headers, and the selectors say that they are two methods: a view has convert(_:from:) for a view, and
 * the protocol of its coordinates demands another for any space. */
static bool other_selector(TcContext *ctx, const TcMemberDef *a, const TcMemberDef *b) {
    SdkForeign x, y;
    return a->image_id && b->image_id && sdk_foreign(ctx->opts.image, a->image_id, &x) &&
           sdk_foreign(ctx->opts.image, b->image_id, &y) && x.kind == SDK_FOREIGN_OBJC_METHOD &&
           y.kind == SDK_FOREIGN_OBJC_METHOD && strcmp(x.selector, y.selector);
}

/* Whether a list already has something with the name and labels of a requirement. */
static bool is_met(const Found *f, const TcMemberDef *m, TcContext *by_selector) {
    for (uint32_t i = 0; i < f->list.count; ++i) {
        const TcMemberDef *by = f->items[i];
        if (by->is_static != m->is_static || by->param_count != m->param_count ||
            (by->kind == TC_MEM_FUNC) != (m->kind == TC_MEM_FUNC)) continue;
        uint32_t k = 0;
        while (k < m->param_count && sv_eq(by->params[k].label, m->params[k].label)) ++k;
        if (k == m->param_count && !(by_selector && other_selector(by_selector, by, m))) return true;
    }
    return false;
}

/* A class from a header has what is optional in its protocols, and so have its subclasses in a program. */
static bool header_class_conforms(TcContext *ctx, const Found *f, uint32_t protocol) {
    for (uint32_t k = 0; k < f->place_count && !is_protocol(ctx, f->places[k].tid); ++k) {
        if (!from_header(ctx, f->places[k].tid)) continue;
        if (!k) return true;
        const uint32_t *protocols;
        bool unknown;
        uint32_t count = tc_image_protocols(ctx, f->places[k].tid, &protocols, &unknown);
        for (uint32_t i = 0; i < count; ++i) if (protocols[i] == protocol) return true;
        return false; /* what a class conforms to includes all of its superclasses */
    }
    return false;
}

/* What a protocol demands and nothing in sight provides: the compiler makes it, such as hashValue
 * or encode(to:), or a header leaves it out of the class because the protocol has it. */
static void add_unwritten(TcContext *ctx, Found *f, uint32_t owner) {
    bool optional = header_class_conforms(ctx, f, f->places[owner].tid);
    SdkDeclId id = tc_image_id(ctx, f->places[owner].tid);
    SdkIds ids = id != SDK_NONE ? sdk_members(ctx->opts.image, id, f->name) : (SdkIds){0};
    for (uint32_t i = 0; i < ids.count; ++i) {
        SdkDecl d;
        if (!tc_image_sees_member(ctx, id, ids.ids[i]) || !sdk_decl(ctx->opts.image, ids.ids[i], &d) ||
            (d.flags & SDK_DECL_EXTENSION_MEMBER)) continue;
        if ((d.mods & MOD_OPTIONAL) && !optional) continue;
        const TcMemberDef *m = tc_image_member(ctx, ids.ids[i]);
        if (m && !is_met(f, m, ctx)) add(ctx, f, with_condition(ctx, m, f->places[owner].where), owner);
    }
}

/* The class object is an instance of the root class too: respond(to:) of an instance is also a class method
 * of every class of that root. A header states it for the instance only. */
static void add_of_class_object(TcContext *ctx, Found *f, uint32_t classes) {
    const Owner root = f->places[classes - 1u];
    if (!from_header(ctx, root.tid)) return;
    const uint32_t *protocols;
    bool unknown;
    uint32_t count = tc_image_protocols(ctx, root.tid, &protocols, &unknown);
    for (uint32_t i = 0, n = f->list.count; i < n; ++i) {
        const TcMemberDef *m = f->items[i];
        uint32_t from = f->places[f->owners[i]].tid, k = 0;
        while (k < count && protocols[k] != from) ++k;
        SdkDecl d;
        if (m->is_static || m->kind != TC_MEM_FUNC || (from != root.tid && k == count) || m->image_id == SDK_NONE ||
            !sdk_decl(ctx->opts.image, m->image_id, &d) || !(d.flags & SDK_DECL_FROM_CLANG)) continue;
        TcMemberDef *of_class = ARENA_ALLOC(&ctx->arena, TcMemberDef);
        *of_class = *m;
        of_class->is_static = true;
        if (!is_met(f, of_class, NULL)) add(ctx, f, of_class, f->owners[i]);
    }
}

static bool is_swift_string(const TcContext *ctx, uint32_t tid) {
    const TcTypeDef *td = &ctx->typedefs[tid];
    return td->kind == TC_NOM_STRUCT && sv_eq_cstr(td->module, "Swift") && sv_eq_cstr(td->name, "String");
}

static bool has_instance_member(const Found *f) {
    for (uint32_t i = 0; i < f->list.count; ++i)
        if (!f->items[i]->is_static && f->items[i]->kind != TC_MEM_INIT) return true;
    return false;
}

/* A later use of the result can select a bridged overload. Prefer a direct member when both fit. */
static void add_bridged(TcContext *ctx, Found *f, const TcMemberDef *m, uint32_t owner, bool direct) {
    if (!m || (direct && m->kind != TC_MEM_FUNC)) return;
    TcMemberDef *copy = ARENA_ALLOC(&ctx->arena, TcMemberDef);
    *copy = *m;
    copy->is_disfavored |= direct;
    add(ctx, f, copy, owner);
}

/* Swift bridges String to NSString for instance members declared in extensions/categories
 * outside Foundation (e.g. UIKit's NSStringDrawing.size(withAttributes:)) and in program
 * extensions on NSString. Foundation's own NSString members are not implicitly exposed. */
static void add_from_nsstring(TcContext *ctx, Found *f) {
    const bool direct = has_instance_member(f);
    SdkDeclId ns_id = sdk_find_nominal(ctx->opts.image, sv_from_cstr("Foundation"), sv_from_cstr("NSString"));
    SdkDecl ns_decl;
    if (ns_id == SDK_NONE || !sdk_decl(ctx->opts.image, ns_id, &ns_decl)) return;
    uint32_t ns_tid = tc_image_typedef(ctx, ns_id);
    if (ns_tid == TC_NO_INDEX) return;
    const TcTypeDef *ns_td = &ctx->typedefs[ns_tid];
    uint32_t owner = f->place_count;
    Owner *places = ARENA_ALLOC_N(&ctx->arena, Owner, f->place_count + 1u);
    memcpy(places, f->places, f->place_count * sizeof(*places));
    places[owner] = (Owner){.tid = ns_tid, .type = tc_build_owner_self_type(ctx, ns_td, ns_tid)};
    f->places = places;
    f->place_count = owner + 1u;

    SdkIds ids = sdk_members(ctx->opts.image, ns_id, f->name);
    for (uint32_t i = 0; i < ids.count; ++i) {
        SdkDecl d;
        if (!tc_image_sees_member(ctx, ns_id, ids.ids[i]) || !sdk_decl(ctx->opts.image, ids.ids[i], &d)) continue;
        if (!(d.flags & SDK_DECL_EXTENSION_MEMBER) || (d.flags & SDK_DECL_STATIC) || d.kind == DECL_INIT) continue;
        if (d.module == ns_decl.module) continue;
        add_bridged(ctx, f, tc_image_member(ctx, ids.ids[i]), owner, direct);
    }
    for (uint32_t i = tc_next_member_named(&ctx->typedefs[ns_tid], f->name, 0); i != TC_NO_INDEX;
         i = tc_next_member_named(&ctx->typedefs[ns_tid], f->name, i + 1u)) {
        const TcMemberDef *m = &ctx->typedefs[ns_tid].members[i];
        if (m->is_static || m->kind == TC_MEM_INIT) continue;
        if (!m->ast_decl && m->origin != TC_ORIGIN_MODULE) continue;
        add_bridged(ctx, f, m, owner, direct);
    }
}

static bool has_zero_init(const Found *f) {
    for (uint32_t i = 0; i < f->list.count; ++i)
        if (!f->items[i]->is_static && f->items[i]->kind == TC_MEM_INIT && f->items[i]->param_count == 0) return true;
    return false;
}

static bool c_field_allows_zero_init(SdkImage *sdk, SdkDeclId field_id, const SdkForeign *mf) {
    if (!mf->c_type || (mf->flags & SDK_FOREIGN_BITFIELD)) return false;
    if (!strchr(mf->c_type, '*') && !strchr(mf->c_type, '^')) return true;
    if (strstr(mf->c_type, "_Nonnull") || strstr(mf->c_type, "__nonnull")) return false;
    const AstDecl *ast = sdk_ast(sdk, field_id);
    if (!ast || ast->kind != DECL_VAR || !ast->as.var_decl.binding_count) return false;
    const AstType *ty = ast->as.var_decl.bindings[0].type;
    if (!ty) return false;
    if (ty->kind == TYPE_OPTIONAL || ty->kind == TYPE_IUO) return true;
    return ty->kind == TYPE_NAMED && sv_eq_cstr(ty->as.named.name.name, "Optional");
}

/* Some C structs imported via module overlays carry their stored fields and Swift extension inits in the image
 * without the Clang-synthesized zero-argument init(). Synthesize init() when every stored field is a scalar/non-pointer
 * C field or a nullable/unannotated pointer field (avoiding nonnull pointer fields that Swift refuses to zero-initialize). */
static void add_c_struct_zero_init(TcContext *ctx, Found *f) {
    if (!sv_eq_cstr(f->name, "init") || f->place_count == 0 || has_zero_init(f)) return;
    uint32_t tid = f->places[0].tid;
    if (ctx->typedefs[tid].kind != TC_NOM_STRUCT) return;
    SdkDeclId id = tc_image_id(ctx, tid);
    SdkDecl sd;
    SdkForeign fx;
    if (id == SDK_NONE || !sdk_decl(ctx->opts.image, id, &sd) || !(sd.flags & SDK_DECL_FROM_CLANG)) return;
    if (!sdk_foreign(ctx->opts.image, id, &fx) || fx.kind != SDK_FOREIGN_STRUCT) return;
    bool has_field = false;
    for (uint32_t i = 0; i < sd.members.count; ++i) {
        SdkDecl md;
        if (!sdk_decl(ctx->opts.image, sd.members.ids[i], &md) || md.kind != DECL_VAR || (md.flags & SDK_DECL_STATIC)) continue;
        SdkForeign mf;
        if (!sdk_foreign(ctx->opts.image, sd.members.ids[i], &mf) || mf.kind != SDK_FOREIGN_FIELD) return;
        if (!c_field_allows_zero_init(ctx->opts.image, sd.members.ids[i], &mf)) return;
        has_field = true;
    }
    if (!has_field) return;
    TcMemberDef *m = ARENA_ALLOC(&ctx->arena, TcMemberDef);
    memset(m, 0, sizeof(*m));
    m->kind = TC_MEM_INIT;
    m->name = sv_from_cstr("init");
    m->ret_type = f->places[0].type;
    m->origin = TC_ORIGIN_BUILTIN;
    m->is_from_sdk = true;
    add(ctx, f, m, 0);
}

static void add_c_struct_memberwise_init(TcContext *ctx, Found *f) {
    if (!sv_eq_cstr(f->name, "init") || f->place_count == 0) return;
    uint32_t tid = f->places[0].tid;
    if (ctx->typedefs[tid].kind != TC_NOM_STRUCT) return;
    SdkDeclId id = tc_image_id(ctx, tid);
    SdkDecl sd;
    SdkForeign fx;
    if (id == SDK_NONE || !sdk_decl(ctx->opts.image, id, &sd) || !(sd.flags & SDK_DECL_FROM_CLANG)) return;
    if (!sdk_foreign(ctx->opts.image, id, &fx) || fx.kind != SDK_FOREIGN_STRUCT) return;
    uint32_t field_cap = sd.members.count, field_count = 0;
    if (!field_cap) return;
    TcFuncParamInfo *params = ARENA_ALLOC_N(&ctx->arena, TcFuncParamInfo, field_cap);
    uint32_t *offsets = ARENA_ALLOC_N(&ctx->arena, uint32_t, field_cap);
    for (uint32_t i = 0; i < sd.members.count; ++i) {
        SdkDecl md;
        if (!sdk_decl(ctx->opts.image, sd.members.ids[i], &md) || md.kind != DECL_VAR || (md.flags & SDK_DECL_STATIC)) continue;
        SdkForeign mf;
        if (!sdk_foreign(ctx->opts.image, sd.members.ids[i], &mf) || mf.kind != SDK_FOREIGN_FIELD) return;
        const TcMemberDef *fm = tc_image_member(ctx, sd.members.ids[i]);
        if (!fm || !fm->type || tc_resolve(ctx, fm->type)->kind == TC_TY_ERROR) return;
        if (field_count && offsets[field_count - 1] == mf.offset && (mf.flags & SDK_FOREIGN_BITFIELD)) return;
        uint32_t pos = field_count;
        while (pos > 0 && offsets[pos - 1] > mf.offset) {
            params[pos] = params[pos - 1];
            offsets[pos] = offsets[pos - 1];
            pos--;
        }
        offsets[pos] = mf.offset;
        memset(&params[pos], 0, sizeof(params[pos]));
        params[pos].label = sv_from_cstr(md.name);
        params[pos].type = fm->type;
        field_count++;
    }
    if (!field_count) return;
    for (uint32_t i = 0; i < f->list.count; ++i) {
        const TcMemberDef *em = f->items[i];
        if (!em->is_static && em->kind == TC_MEM_INIT && em->param_count == field_count) {
            bool same = true;
            for (uint32_t p = 0; p < field_count && same; ++p)
                same = sv_eq(em->params[p].label, params[p].label);
            if (same) return;
        }
    }
    TcMemberDef *m = ARENA_ALLOC(&ctx->arena, TcMemberDef);
    memset(m, 0, sizeof(*m));
    m->kind = TC_MEM_INIT;
    m->name = sv_from_cstr("init");
    m->params = params;
    m->param_count = field_count;
    m->ret_type = f->places[0].type;
    m->origin = TC_ORIGIN_BUILTIN;
    m->is_from_sdk = true;
    add(ctx, f, m, 0);
}

static void collect(TcContext *ctx, Found *f) {
    f->list = (TcImageMembers){0};
    f->cap = 0;
    find_places(ctx, f);
    bool generic = is_protocol(ctx, f->tid);
    for (uint32_t i = 0; i < f->place_count; ++i) {
        bool requirements = generic || !is_protocol(ctx, f->places[i].tid);
        add_from_image(ctx, f, i, requirements);
        add_from_program(ctx, f, i, requirements);
    }
    for (uint32_t i = 0; !generic && i < f->place_count; ++i)
        if (is_protocol(ctx, f->places[i].tid)) add_unwritten(ctx, f, i);
    uint32_t classes = 0;
    while (classes < f->place_count && ctx->typedefs[f->places[classes].tid].kind == TC_NOM_CLASS) ++classes;
    if (classes) add_of_class_object(ctx, f, classes);
    if (is_swift_string(ctx, f->tid) && !sv_eq_cstr(f->name, "init"))
        add_from_nsstring(ctx, f);
    add_c_struct_zero_init(ctx, f);
    add_c_struct_memberwise_init(ctx, f);
    f->program = program_members(ctx, f);
}

/* ---- Keeping ---- */

static struct TcImageLookup *lookup_with_room(TcContext *ctx) {
    struct TcImageLookup *all = ctx->image_lookup;
    if (!all) all = ctx->image_lookup = calloc(1, sizeof(*all));
    if (!all) abort();
    if (all->count < all->cap) return all;
    uint32_t old = all->cap;
    Found **before = all->buckets;
    all->cap = old ? old * 2u : 256u;
    all->buckets = calloc(all->cap, sizeof(*all->buckets));
    if (!all->buckets) abort();
    for (uint32_t i = 0; i < old; ++i)
        for (Found *f = before[i], *next; f; f = next) {
            next = f->next;
            uint32_t at = f->hash & (all->cap - 1u);
            f->next = all->buckets[at];
            all->buckets[at] = f;
        }
    free(before);
    return all;
}

void tc_image_members_free(TcContext *ctx) {
    if (!ctx->image_lookup) return;
    free(ctx->image_lookup->buckets);
    free(ctx->image_lookup);
    ctx->image_lookup = NULL;
}

const TcImageMembers *tc_image_members(TcContext *ctx, uint32_t tid, StrView name) {
    static const TcImageMembers none = {.unknown = true};
    if (!ctx->opts.image || tid >= ctx->typedef_count) return &none;
    const uint32_t file = ctx->opts.members_need_import && ctx->cur_file < ctx->own_file_count ? ctx->cur_file : UINT32_MAX;
    const uint32_t imports = tc_import_key(ctx);
    const uint32_t hash = sv_hash(name) ^ (tid * 2654435761u) ^ (imports * 2246822519u) ^ (file * 3266489917u);
    struct TcImageLookup *all = ctx->image_lookup;
    Found *f = all ? all->buckets[hash & (all->cap - 1u)] : NULL;
    while (f && (f->hash != hash || f->tid != tid || f->imports != imports || f->file != file || !sv_eq(f->name, name)))
        f = f->next;
    if (f && f->program == program_members(ctx, f)) return &f->list;
    /* A list that was handed out stays as it is. */
    Found *made = ARENA_ALLOC(&ctx->arena, Found);
    made->tid = tid;
    made->imports = imports;
    made->file = file;
    made->hash = hash;
    made->name = arena_copy_sv(&ctx->arena, name);
    collect(ctx, made);
    all = lookup_with_room(ctx);
    uint32_t at = hash & (all->cap - 1u);
    made->next = all->buckets[at];
    all->buckets[at] = made;
    ++all->count;
    return &made->list;
}
