/* build_inherit.c: the inits that importing gives a class of a header from its superclass and its protocols.
 *
 * `UILabel(frame:)` is a declaration of UILabel, with a symbol of its own, although the text is in the header of UIView.
 * The stock tools do not show it. A class has its own inits, then those that its superclass has, then those of the
 * protocols that it states, each selector once. A class that writes a selector which Swift does not see (it is
 * unavailable) has no such init, and neither have its subclasses. */
#include "sdk_build.h"

#include <stdlib.h>

typedef struct List { uint32_t *items; uint32_t count, cap; } List;

typedef struct Inherit {
    SdkBuild *b;
    uint32_t count;              /* declarations before the first copy */
    List *inits;                 /* per class or protocol: its inits in order, then the copies */
    uint32_t *first, *next;      /* conformances of a type */
    uint8_t *state;              /* 1 being made, 2 done */
    SdkMap selectors;            /* "(im)initWithFrame:" to a number */
    uint32_t *seen, seen_cap;    /* per selector: the class that has it */
    uint32_t *reach, *queue;     /* per module: `reach_now` when reach_from sees it */
    uint32_t reach_now;
    SdkModuleId reach_from;
    uint32_t copies, hidden, equal, unknown;
} Inherit;

static void *need(void *p) {
    if (!p) { fprintf(stderr, "sdk build: out of memory\n"); exit(2); }
    return p;
}

/* "(im)initWithFrame:" of "c:objc(cs)UIView(im)initWithFrame:"; empty when it is no method. */
static StrView method_part(const char *usr) {
    const char *at = NULL;
    for (const char *p = usr; p && (p = strchr(p, '(')); p++)
        if (!strncmp(p, "(im)", 4) || !strncmp(p, "(cm)", 4)) at = p;
    return at && !strncmp(usr, "c:", 2) ? sv_from_cstr(at) : sv_empty();
}

/* The class has the selector now. True: it had it before. */
static bool take(Inherit *x, SdkDeclId class, StrView method) {
    uint32_t i;
    if (!sdk_map_get(&x->selectors, method, &i)) sdk_map_put(&x->selectors, method, i = x->selectors.count);
    if (i >= x->seen_cap) {
        const uint32_t cap = i * 2 + 1024;
        x->seen = need(realloc(x->seen, cap * sizeof(*x->seen)));
        memset(x->seen + x->seen_cap, 0, (cap - x->seen_cap) * sizeof(*x->seen));
        x->seen_cap = cap;
    }
    const bool had = x->seen[i] == class;
    x->seen[i] = class;
    return had;
}

static bool has_taken(const Inherit *x, SdkDeclId class, StrView method) {
    uint32_t i;
    return sdk_map_get(&x->selectors, method, &i) && i < x->seen_cap && x->seen[i] == class;
}

/* ---- What sees what ---- */

static void visit(Inherit *x, SdkModuleId m, uint32_t *count) {
    if (x->reach[m] == x->reach_now) return;
    x->reach[m] = x->reach_now;
    x->queue[(*count)++] = m;
}

/* Does a program that imports `from` get `to` too? */
static bool reaches(Inherit *x, SdkModuleId from, SdkModuleId to) {
    if (from != x->reach_from) {
        uint32_t count = 0;
        x->reach_from = from;
        x->reach_now++;
        visit(x, from, &count);
        for (uint32_t i = 0; i < count; i++) {
            const SdkBuildModule *m = &x->b->modules[x->queue[i]];
            for (uint32_t k = 0; k < m->export_count; k++) visit(x, m->exports[k], &count);
            for (uint32_t k = 0; k < m->import_count; k++) visit(x, m->imports[k], &count);
        }
    }
    return x->reach[to] == x->reach_now;
}

/* ---- The arguments of a generic superclass ---- */

typedef struct Args {
    SdkBuild *b;
    const AstGenericClause *params;   /* of the superclass */
    AstType *const *types;            /* NULL: the class does not say them */
    bool missing;                     /* one was needed */
} Args;

static AstType *put_args(Args *a, AstType *t);

static bool put_list(Args *a, AstType ***list, uint32_t count) {
    AstType **to = NULL;
    for (uint32_t i = 0; i < count; i++) {
        AstType *t = put_args(a, (*list)[i]);
        if (t == (*list)[i]) continue;
        if (!to) {
            to = ARENA_ALLOC_N(&a->b->arena, AstType *, count);
            memcpy(to, *list, count * sizeof(*to));
        }
        to[i] = t;
    }
    if (to) *list = to;
    return to != NULL;
}

static bool put_one(Args *a, AstType **slot) {
    AstType *was = *slot;
    if (was) *slot = put_args(a, was);
    return *slot != was;
}

static bool put_tuple(Args *a, AstType *t) {
    const uint32_t n = t->as.tuple.elem_count;
    AstTupleTypeElem *to = NULL;
    for (uint32_t i = 0; i < n; i++) {
        AstType *e = put_args(a, t->as.tuple.elems[i].type);
        if (e == t->as.tuple.elems[i].type) continue;
        if (!to) {
            to = ARENA_ALLOC_N(&a->b->arena, AstTupleTypeElem, n);
            memcpy(to, t->as.tuple.elems, n * sizeof(*to));
        }
        to[i].type = e;
    }
    if (to) t->as.tuple.elems = to;
    return to != NULL;
}

static bool put_inside(Args *a, AstType *t) {
    switch (t->kind) {
        case TYPE_NAMED: {
            const bool base = put_one(a, &t->as.named.base);
            return put_list(a, &t->as.named.generic_args, t->as.named.generic_arg_count) || base;
        }
        case TYPE_OPTIONAL: case TYPE_IUO: case TYPE_ARRAY: case TYPE_OPAQUE: case TYPE_EXISTENTIAL:
        case TYPE_SUPPRESSED: case TYPE_PACK_EXPANSION: case TYPE_PACK_ELEMENT: return put_one(a, &t->as.unary.inner);
        case TYPE_DICT: { const bool key = put_one(a, &t->as.dict.key); return put_one(a, &t->as.dict.value) || key; }
        case TYPE_INLINE_ARRAY: return put_one(a, &t->as.inline_array.elem_type);
        case TYPE_TUPLE: return put_tuple(a, t);
        case TYPE_FUNC: {
            const bool params = put_list(a, &t->as.func.params, t->as.func.param_count);
            const bool thrown = put_one(a, &t->as.func.throws_type);
            return put_one(a, &t->as.func.ret_type) || params || thrown;
        }
        case TYPE_COMPOSITION: return put_list(a, &t->as.comp.types, t->as.comp.type_count);
        case TYPE_ATTRIBUTED: return put_one(a, &t->as.attributed.inner);
        case TYPE_METATYPE: return put_one(a, &t->as.metatype.base);
        case TYPE_ERROR: case TYPE_SELF: case TYPE_ANY: return false;
    }
    return false;
}

static int param_named(const AstGenericClause *params, const AstType *t) {
    if (t->kind != TYPE_NAMED || t->as.named.base || t->as.named.generic_arg_count) return -1;
    for (uint32_t i = 0; i < params->param_count; i++)
        if (sv_eq(params->params[i].name.name, t->as.named.name.name)) return (int)i;
    return -1;
}

/* The same tree when nothing in it changes. */
static AstType *put_args(Args *a, AstType *t) {
    const int i = param_named(a->params, t);
    if (i >= 0) {
        a->missing |= !a->types;
        return a->types ? a->types[i] : t;
    }
    AstType copy = *t;
    if (!put_inside(a, &copy)) return t;
    AstType *to = ARENA_ALLOC(&a->b->arena, AstType);
    *to = copy;
    sdk_build_set_type(a->b, to, sdk_build_type(a->b, t));
    return to;
}

/* What the signature says of an argument. Arguments of these classes are classes, protocols or parameters. */
static bool describe(const SdkBuild *b, const AstType *t, const AstGenericClause *own, SdkParam *p) {
    p->flags &= (uint16_t)~SDK_PARAM_GENERIC;
    if (param_named(own, t) >= 0) { p->flags |= SDK_PARAM_GENERIC; return true; }
    if (t->kind == TYPE_EXISTENTIAL) { p->flags |= SDK_PARAM_EXISTENTIAL; t = t->as.unary.inner; }
    p->nominal = t->kind == TYPE_NAMED ? sdk_build_type(b, t) : SDK_NONE;
    return p->nominal && b->decls[p->nominal].kind != DECL_TYPEALIAS;
}

static const AstType *without_marks(const AstType *t) {
    while (t && (t->kind == TYPE_OPTIONAL || t->kind == TYPE_IUO || t->kind == TYPE_ATTRIBUTED))
        t = t->kind == TYPE_ATTRIBUTED ? t->as.attributed.inner : t->as.unary.inner;
    return t;
}

/* The type `Base<A>` in `class C : Base<A>`. */
static const AstType *stated_superclass(const SdkBuild *b, const SdkBuildDecl *class) {
    for (uint32_t i = 0; i < class->ast->as.type_decl.inherit_count; i++) {
        const AstType *t = class->ast->as.type_decl.inherits[i];
        if (t->kind == TYPE_NAMED && sdk_build_type(b, t) == class->superclass) return t;
    }
    return NULL;
}

/* Gives the copy the parameter types of `class`. False: they are not known. */
static bool set_types(Inherit *x, SdkDeclId class, AstDecl *ast, SdkBuildSignature *s) {
    const SdkBuildDecl *c = &x->b->decls[class], *up = &x->b->decls[c->superclass];
    const AstGenericClause *params = &up->ast->as.type_decl.generics;
    const AstType *stated = stated_superclass(x->b, c);
    const bool all = stated && stated->as.named.generic_arg_count == params->param_count;
    Args a = { x->b, params, all ? stated->as.named.generic_args : NULL, false };
    const uint32_t n = ast->as.func_decl.param_count;
    AstParam *list = ARENA_ALLOC_N(&x->b->arena, AstParam, n);
    SdkParam *described = ARENA_ALLOC_N(&x->b->arena, SdkParam, n);
    if (s->param_count != n) return false;
    for (uint32_t i = 0; i < n; i++) {
        list[i] = ast->as.func_decl.params[i];
        described[i] = s->params[i];
        const AstType *whole = without_marks(list[i].type);
        list[i].type = put_args(&a, list[i].type);
        if (a.missing) return false;
        if (whole && param_named(params, whole) >= 0 &&
            !describe(x->b, without_marks(list[i].type), &c->ast->as.type_decl.generics, &described[i])) return false;
    }
    ast->as.func_decl.params = list;
    s->params = described;
    return true;
}

/* ---- One copy ---- */

typedef struct Origin { SdkDeclId init; bool from_protocol, convenience; SdkModuleId module; } Origin;

/* `+ (NSNumber *)numberWithInt:` is an init of NSNumber only; one that returns `instancetype` is one of each subclass. */
static bool is_inherited(const SdkBuildDecl *d) {
    return !(d->foreign->flags & SDK_FOREIGN_FACTORY) || !strcmp(d->foreign->c_type, "id");
}

/* Two selectors can give the same init in Swift; the class has the one it had first. */
static bool has_equal(const Inherit *x, SdkDeclId class, SdkDeclId init) {
    const SdkBuildDecl *d = &x->b->decls[init];
    const List *l = &x->inits[class];
    for (uint32_t i = 0; i < l->count; i++) {
        const SdkBuildDecl *e = &x->b->decls[l->items[i]];
        const SdkBuildSignature *s = d->signature, *t = e->signature;
        if (strcmp(d->full_name, e->full_name) != 0 || ((d->mods ^ e->mods) & MOD_ASYNC)) continue;
        if (s->param_count != t->param_count) continue;
        uint32_t k = 0;
        while (k < s->param_count && s->params[k].nominal == t->params[k].nominal && s->params[k].flags == t->params[k].flags &&
               s->params[k].optionals == t->params[k].optionals) k++;
        if (k == s->param_count) return true;
    }
    return false;
}

/* A required init, one of a protocol, stays designated in each subclass. */
static void set_kind(SdkBuildDecl *d, const Origin *o) {
    if (o->from_protocol) d->mods |= MOD_REQUIRED;
    if (d->mods & MOD_REQUIRED) d->mods &= ~(uint64_t)MOD_CONVENIENCE;
    else if (o->convenience) d->mods |= MOD_CONVENIENCE;
    if (o->from_protocol) d->mods &= ~(uint64_t)MOD_OPTIONAL;
    uint32_t flags = d->foreign->flags & ~(uint32_t)(SDK_FOREIGN_DESIGNATED | (o->from_protocol ? SDK_FOREIGN_OPTIONAL_REQ : 0));
    if (!(d->mods & MOD_CONVENIENCE) && !(flags & SDK_FOREIGN_FACTORY)) flags |= SDK_FOREIGN_DESIGNATED;
    d->foreign->flags = flags;
}

static void set_place(SdkBuildDecl *d, const SdkBuildDecl *class, SdkDeclId id) {
    const uint32_t shared = SDK_DECL_UNAVAILABLE | SDK_DECL_DEPRECATED | SDK_DECL_GENERICS_UNKNOWN;
    d->flags &= ~(uint32_t)(SDK_DECL_PROTOCOL_MEMBER | SDK_DECL_EXTENSION_MEMBER | SDK_DECL_CONSTRAINED |
                            SDK_DECL_HAS_DEFAULT_IMPL | SDK_DECL_GENERICS_UNKNOWN);
    d->flags |= (class->flags & shared) | SDK_DECL_IMPLICIT;
    if (!(d->mods & MOD_NONISOLATED)) d->flags |= class->flags & SDK_DECL_MAIN_ACTOR;
    if (class->introduced > d->introduced) d->introduced = class->introduced;
    if (!d->deprecated) d->deprecated = class->deprecated;
    d->parent = d->nominal = id;
    d->generics = class->generics;
    d->members = NULL;
    d->member_count = d->member_cap = 0;
}

static bool add_copy(Inherit *x, SdkDeclId class, const Origin *o) {
    SdkBuild *b = x->b;
    SdkBuildDecl d = b->decls[o->init];
    const SdkModuleId from = d.module;
    AstDecl *ast = ARENA_ALLOC(&b->arena, AstDecl);
    *ast = *d.ast;
    SdkForeign *foreign = ARENA_ALLOC(&b->arena, SdkForeign);
    *foreign = *d.foreign;
    SdkBuildSignature *s = ARENA_ALLOC(&b->arena, SdkBuildSignature);
    *s = *d.signature;
    s->result.nominal = class;
    if (!o->from_protocol && b->decls[b->decls[class].superclass].ast->as.type_decl.generics.param_count &&
        !set_types(x, class, ast, s)) return false;
    d.ast = ast;
    d.foreign = foreign;
    d.signature = s;
    set_kind(&d, o);
    ast->mods = d.mods;
    set_place(&d, &b->decls[class], class);
    d.module = reaches(x, b->decls[class].module, o->module) ? b->decls[class].module : o->module;
    if (d.module != from) d.src_start = d.src_end = 0;   /* no text of that module */
    const SdkDeclId id = sdk_build_add_decl(b);
    b->decls[id] = d;
    sdk_build_add_member(b, class, id);
    sdk_build_push(&x->inits[class].items, &x->inits[class].count, &x->inits[class].cap, id);
    x->copies++;
    return true;
}

/* ---- One class ---- */

static bool is_hidden(const Inherit *x, SdkDeclId class, StrView method) {
    const char *usr = x->b->decls[class].usr;
    const size_t n = strlen(usr);
    char *key = need(malloc(n + method.len + 1));
    memcpy(key, usr, n);
    memcpy(key + n, method.ptr, method.len);
    const bool hidden = sdk_map_get(&x->b->hidden_methods, sv_make(key, (uint32_t)(n + method.len)), NULL);
    free(key);
    return hidden;
}

/* A selector can give two inits, with a completion handler and `async`: both are copied. */
static void copy_all(Inherit *x, SdkDeclId class, SdkDeclId source, Origin o) {
    const List *from = &x->inits[source];
    for (uint32_t i = 0; i < from->count; i++) {
        const SdkBuildDecl *d = &x->b->decls[from->items[i]];
        const StrView method = method_part(d->usr);
        if (has_taken(x, class, method) || !is_inherited(d)) continue;
        if (is_hidden(x, class, method)) { x->hidden++; continue; }
        if (has_equal(x, class, from->items[i])) { x->equal++; continue; }
        o.init = from->items[i];
        if (!o.from_protocol) o.module = d->module;
        if (add_copy(x, class, &o)) continue;
        x->unknown++;
        const SdkBuildDecl *c = &x->b->decls[class];
        sdk_build_report(x->b, c->module, "inherited init", c->name, "the arguments of its superclass");
    }
    for (uint32_t i = 0; i < from->count; i++) take(x, class, method_part(x->b->decls[from->items[i]].usr));
}

/* An init that the class writes itself is required when the one of `source` with its selector is. */
static void set_required(Inherit *x, uint32_t own, SdkDeclId class, SdkDeclId source, bool is_protocol) {
    const List *from = &x->inits[source];
    for (uint32_t i = 0; i < from->count; i++) {
        const SdkBuildDecl *d = &x->b->decls[from->items[i]];
        const StrView method = method_part(d->usr);
        if ((!is_protocol && !(d->mods & MOD_REQUIRED)) || !has_taken(x, class, method)) continue;
        for (uint32_t k = 0; k < own; k++) {
            SdkBuildDecl *mine = &x->b->decls[x->inits[class].items[k]];
            if (!sv_eq(method_part(mine->usr), method)) continue;
            mine->mods |= MOD_REQUIRED;
            mine->ast->mods |= MOD_REQUIRED;
        }
    }
}

static bool is_header_class(const SdkBuildDecl *d) {
    return d->kind == DECL_CLASS && d->foreign && d->foreign->kind == SDK_FOREIGN_OBJC_CLASS && d->usr && d->ast;
}

/* The superclass comes first: its list has all that it gets itself. */
static void make(Inherit *x, SdkDeclId class) {
    if (x->state[class] || !is_header_class(&x->b->decls[class])) return;
    x->state[class] = 1;
    const SdkDeclId up = x->b->decls[class].superclass;
    if (up) make(x, up);
    const uint32_t own = x->inits[class].count;
    for (uint32_t i = 0; i < own; i++) take(x, class, method_part(x->b->decls[x->inits[class].items[i]].usr));
    const bool marked = sdk_map_get(&x->b->designating, sv_from_cstr(x->b->decls[class].usr), NULL);
    if (up && x->state[up] == 2) {
        set_required(x, own, class, up, false);
        copy_all(x, class, up, (Origin){ .convenience = marked });
    }
    for (uint32_t i = x->first[class]; i; i = x->next[i]) {
        const SdkConformance *c = &x->b->conformances[i - 1];
        const SdkBuildDecl *by = &x->b->decls[c->decl];
        if (!(by->flags & SDK_DECL_FROM_CLANG) || c->is_unavailable) continue;    /* not stated by a header */
        set_required(x, own, class, c->protocol, true);
        copy_all(x, class, c->protocol, (Origin){ .from_protocol = true, .module = by->module });
    }
    x->state[class] = 2;
}

static void open_lists(Inherit *x) {
    const SdkBuild *b = x->b;
    x->inits = need(calloc(b->decl_count, sizeof(*x->inits)));
    x->state = need(calloc(b->decl_count, 1));
    x->first = need(calloc(b->decl_count, sizeof(*x->first)));
    x->next = need(calloc((size_t)b->conformance_count + 1, sizeof(*x->next)));
    x->reach = need(calloc(b->module_count, sizeof(*x->reach)));
    x->queue = need(calloc(b->module_count, sizeof(*x->queue)));
    for (uint32_t i = b->conformance_count; i > 0; i--) {
        const SdkDeclId n = b->conformances[i - 1].nominal;
        x->next[i] = x->first[n];
        x->first[n] = i;
    }
    for (uint32_t i = 1; i < b->decl_count; i++) {
        const SdkBuildDecl *d = &b->decls[i];
        if (d->kind != DECL_INIT || !d->foreign || !d->nominal || !d->signature || !method_part(d->usr).len) continue;
        List *l = &x->inits[d->nominal];
        sdk_build_push(&l->items, &l->count, &l->cap, i);
    }
}

bool sdk_inherit_inits(SdkBuild *b) {
    Inherit x = { .b = b, .count = b->decl_count };
    open_lists(&x);
    for (uint32_t i = 1; i < x.count; i++) make(&x, i);
    printf("inherited inits: %u; not copied: %u that the class hides, %u equal to another, %u with unknown types\n",
           x.copies, x.hidden, x.equal, x.unknown);
    for (uint32_t i = 0; i < x.count; i++) free(x.inits[i].items);
    free(x.inits);
    free(x.state);
    free(x.first);
    free(x.next);
    free(x.reach);
    free(x.queue);
    free(x.seen);
    sdk_map_free(&x.selectors);
    return true;
}
