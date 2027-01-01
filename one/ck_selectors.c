/* ck_selectors.c: the names that Objective-C knows members by. A class has one method for each of them. Which of two is the
 * wrong one is measured on the stock compiler: tests/wrong_programs/selectors.txt. */
#include "ck.h"
#include "dcl_in.h"
#include "rec_objc.h"

#include <stdlib.h>
#include <string.h>

typedef struct Method {
    const char *selector;
    const Dcl *d;                       /* the function, init or accessor */
    const Dcl *member;                  /* the same, or the variable of the accessor */
    bool on_type, stated, in_extension; /* stated: the name stands in the attribute */
    uint32_t at;                        /* place in the list, so that sorting always gives one order */
} Method;
typedef ONE_VEC(Method) Methods;

static uint32_t colons(const char *selector) {
    uint32_t n = 0;
    for (; *selector; selector++) n += *selector == ':';
    return n;
}

static const char *stated(OneCx *cx, const Dcl *d) {
    const char *name = objc_attribute(cx, d, "objc");
    return name && *name ? name : NULL;
}

/* ---- As many pieces as parameters ---- */

static bool check_pieces(OneCx *cx, const Dcl *d) {
    const char *name = stated(cx, d);
    const DclParam *params;
    uint32_t count;
    if (!name) return true;
    if (dcl_is_type(d) || d->kind == DCL_PROTOCOL || d->kind == DCL_VAR)
        return !colons(name) || ck_error(cx, ck_loc(cx, d), "objc_name_req_nullary", "'@objc' %s must have a simple name", d->kind == DCL_VAR ? "property" : "type");
    if ((d->kind != DCL_FUNC && d->kind != DCL_INIT) || !dcl_params(cx, d, &params, &count) || objc_takes_nothing(d, params, count)) return true;
    const uint32_t given = colons(name), wanted = count + ((d->flags & DCL_F_ASYNC) != 0 || (d->flags & DCL_F_THROWS) != 0);
    return given == wanted || ck_error(cx, ck_loc(cx, d), "objc_name_func_mismatch", "'@objc' %s name provides names for %u arguments, but %s has %u parameters",
                                       d->kind == DCL_INIT ? "initializer" : "method", given, d->kind == DCL_INIT ? "initializer" : "method", wanted);
}

/* ---- One method for each name ---- */

static void add_method(OneCx *cx, Methods *all, const Dcl *f, const Dcl *member) {
    const char *selector = f && objc_is_seen(f) ? objc_selector(cx, f) : NULL;
    if (!selector) return;
    *ONE_PUSH(cx->scratch, all) = (Method){selector, f, member, (member->flags & DCL_F_STATIC) != 0, stated(cx, f) || stated(cx, member),
                                           member->parent->kind == DCL_EXTENSION, all->count};
}

static void add_members(OneCx *cx, Methods *all, const Dcl *type_or_ext) {
    const DclBody *b = dcl_rec(type_or_ext)->body;
    for (uint32_t i = 0; i < b->members.count; i++) {
        const Dcl *d = b->members.items[i];
        if (!(d->flags & DCL_F_OBJC) || !ck_is_written_in(cx, d)) continue;
        if (d->kind == DCL_FUNC || d->kind == DCL_INIT) {
            add_method(cx, all, d, d);
        } else if (d->kind == DCL_VAR || d->kind == DCL_SUBSCRIPT) {
            add_method(cx, all, dcl_accessor(cx, d, DCL_GET), d);
            add_method(cx, all, dcl_accessor(cx, d, DCL_SET), d);
        }
    }
}

static Methods methods_of(OneCx *cx, const Dcl *type) {
    Methods all = {0};
    const DclBody *b = dcl_rec(type)->body;
    add_members(cx, &all, type);
    for (uint32_t i = 0; i < b->extensions.count; i++)
        if (dcl_module_of(b->extensions.items[i]) == dcl_this_module(cx)) add_members(cx, &all, b->extensions.items[i]);
    return all;
}

static int compare(const void *x, const void *y) {
    const Method *a = x, *b = y;
    const int c = strcmp(a->selector, b->selector);
    return c ? c : a->on_type != b->on_type ? a->on_type - b->on_type : (a->at > b->at) - (a->at < b->at);
}

static bool same_method(const Method *a, const Method *b) { return a->on_type == b->on_type && !strcmp(a->selector, b->selector); }

/* `a(withX:)` has one, `aWithX(_:)` none. */
static uint32_t labels(const Dcl *d) {
    uint32_t n = 0;
    if (d->kind != DCL_FUNC && d->kind != DCL_INIT) return 0;
    for (uint32_t i = 0; i < d->ast->as.func_decl.param_count; i++) n += dcl_label(d, &d->ast->as.func_decl.params[i]).len != 0;
    return n;
}

static bool is_accessor(const Method *m) { return m->d != m->member; }

static bool same_name(OneCx *cx, const Method *a, const Method *b) {
    return is_accessor(a) == is_accessor(b) && a->member->kind == b->member->kind && !strcmp(ck_name(cx, a->member), ck_name(cx, b->member));
}

static bool is_later(const Dcl *a, const Dcl *b) { return a->file != b->file ? a->file > b->file : a->loc.offset > b->loc.offset; }

/* Of two methods with one name. */
static bool is_wrong_one(OneCx *cx, const Method *m, const Method *other) {
    const Dcl *a = m->member, *b = other->member;
    if ((a->kind == DCL_INIT) != (b->kind == DCL_INIT)) return a->kind == DCL_INIT;
    if (is_accessor(m) != is_accessor(other)) {
        const Method *accessor = is_accessor(m) ? m : other;
        if (accessor->d->acc == DCL_GET) return accessor == other;
    }
    if (!m->stated && !other->stated && labels(a) != labels(b)) return labels(a) > labels(b);
    if (a->file != b->file) {
        if (m->stated != other->stated) return m->stated;
        const int c = strcmp(ck_name(cx, a), ck_name(cx, b));
        if (c) return c > 0;
    } else if (m->in_extension != other->in_extension) {
        return m->in_extension;
    }
    return is_later(a, b);
}

static void check_twice(OneCx *cx, const Methods *all) {
    for (uint32_t i = 0, end; i < all->count; i = end) {
        for (end = i + 1; end < all->count && same_method(&all->items[i], &all->items[end]); end++) {}
        for (uint32_t k = i; k < end; k++) {
            const Method *m = &all->items[k], *other = NULL;
            for (uint32_t n = i; n < end && !other; n++)
                if (all->items[n].member != m->member && is_wrong_one(cx, m, &all->items[n])) other = &all->items[n];
            if (!other || m->member->file != cx->file) continue;
            const bool same = same_name(cx, m, other);
            (void)ck_error(cx, ck_loc(cx, m->member), same ? "objc_redecl_same" : "objc_redecl", "'%s' with Objective-C selector '%s' conflicts with %s with the same Objective-C selector",
                           ck_name(cx, m->member), m->selector, same ? "previous declaration" : ck_name(cx, other->member));
        }
    }
}

/* ---- Against the superclasses ---- */

static const Method *find_method(const Methods *all, const Method *m) {
    for (uint32_t low = 0, high = all->count; low < high;) {
        const uint32_t middle = low + (high - low) / 2;
        const int c = strcmp(all->items[middle].selector, m->selector);
        if (!c && all->items[middle].on_type == m->on_type) return &all->items[middle];
        if (c < 0 || (!c && all->items[middle].on_type < m->on_type)) low = middle + 1;
        else high = middle;
    }
    return NULL;
}

static void add_foreign_members(OneCx *cx, Methods *all, const Dcl *cls) {
    DclList members;
    if (!dcl_members(cx, cls, &members)) return;
    for (uint32_t i = 0; i < members.count; i++) {
        const Dcl *d = members.items[i];
        if (d->parent != cls || !(d->flags & DCL_F_OBJC)) continue;
        if (d->kind == DCL_FUNC || d->kind == DCL_INIT) {
            const char *selector = objc_selector(cx, d);
            if (selector) *ONE_PUSH(cx->scratch, all) = (Method){selector, d, d, (d->flags & DCL_F_STATIC) != 0, false, false, all->count};
        } else if (d->kind == DCL_VAR || d->kind == DCL_SUBSCRIPT) {
            const Dcl *get = dcl_accessor(cx, d, DCL_GET), *set = dcl_accessor(cx, d, DCL_SET);
            const char *gs = get ? objc_selector(cx, get) : NULL;
            const char *ss = set ? objc_selector(cx, set) : NULL;
            if (gs) *ONE_PUSH(cx->scratch, all) = (Method){gs, get, d, (d->flags & DCL_F_STATIC) != 0, false, false, all->count};
            if (ss) *ONE_PUSH(cx->scratch, all) = (Method){ss, set, d, (d->flags & DCL_F_STATIC) != 0, false, false, all->count};
        }
    }
}

static bool sorted_methods(OneCx *cx, const Dcl *type, Methods *out) {
    if (dcl_module_of(type) != dcl_this_module(cx)) {
        *out = (Methods){0};
        add_foreign_members(cx, out, type);
    } else {
        *out = methods_of(cx, type);
    }
    if (out->count > 1) qsort(out->items, out->count, sizeof *out->items, compare);
    return out->count != 0;
}

static void check_above(OneCx *cx, const Dcl *type, const Methods *all) {
    const DclVec *protocols;
    const Ty *superclass;
    ONE_VEC(const Dcl *) seen = {0};
    for (const Dcl *c = type; dcl_heritage(cx, c, &protocols, &superclass) && superclass;) {
        c = ty_decl(superclass);
        if (!c || c->kind != DCL_CLASS) return;
        for (uint32_t i = 0; i < seen.count; i++)
            if (seen.items[i] == c) return;
        *ONE_PUSH(cx->scratch, &seen) = c;
        Methods above;
        if (!sorted_methods(cx, c, &above)) continue;
        for (uint32_t i = 0; i < all->count; i++) {
            const Method *m = &all->items[i], *base = m->member->flags & (DCL_F_OVERRIDE | DCL_F_REQUIRED) || m->member->file != cx->file ? NULL : find_method(&above, m);
            /* An init that takes the place of a convenience init needs no word. */
            if (!base || (m->member->kind == DCL_INIT && same_name(cx, m, base))) continue;
            (void)ck_error(cx, ck_loc(cx, m->member), "objc_override_other", "'%s' with Objective-C selector '%s' conflicts with '%s' from superclass '%.*s' with the same Objective-C selector",
                           ck_name(cx, m->member), m->selector, ck_name(cx, base->member), (int)c->name.len, c->name.ptr);
        }
    }
}

/* ---- One type, and a member of it ---- */

void ck_check_selector(OneCx *cx, const Dcl *d) { (void)check_pieces(cx, d); }

void ck_check_selectors(OneCx *cx, const Dcl *type) {
    Methods all;
    if (type->kind != DCL_CLASS && (type->kind != DCL_PROTOCOL || cx->options->language_mode < 6)) return;
    if (!sorted_methods(cx, type, &all)) return;
    check_twice(cx, &all);
    if (type->kind == DCL_CLASS) check_above(cx, type, &all);
}
