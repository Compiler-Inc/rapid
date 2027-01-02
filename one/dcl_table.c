/* dcl_table.c: the records themselves, modules, and what can be said about a declaration from its place alone. */
#include "dcl_in.h"


#include <stdarg.h>
#include <stdio.h>
#include <string.h>

/* ---- Names ---- */

static void names_grow(Arena *arena, DclNames *n) {
    uint32_t cap = n->cap ? n->cap * 2 : 8;
    DclNameSlot *slots = ONE_NEW_N(arena, DclNameSlot, cap);
    for (uint32_t i = 0; i < n->cap; i++) {
        if (!n->slots[i].first) continue;
        uint32_t at = n->slots[i].hash & (cap - 1);
        while (slots[at].first) at = (at + 1) & (cap - 1);
        slots[at] = n->slots[i];
    }
    n->slots = slots;
    n->cap = cap;
}

void dcl_names_add(Arena *arena, DclNames *n, StrView name, const Dcl *d) {
    if (n->used * 4 >= n->cap * 3) names_grow(arena, n);
    uint32_t hash = sv_hash(name), at = hash & (n->cap - 1);
    while (n->slots[at].first && !(n->slots[at].hash == hash && sv_eq(n->slots[at].name, name))) {
        at = (at + 1) & (n->cap - 1);
    }
    *ONE_PUSH(arena, &n->entries) = (DclNameEntry){d, 0};
    uint32_t number = n->entries.count;
    DclNameSlot *slot = &n->slots[at];
    if (slot->first) {
        n->entries.items[slot->last - 1].next = number;
    } else {
        *slot = (DclNameSlot){name, hash, number, number};
        n->used++;
    }
    slot->last = number;
}

uint32_t dcl_names_first(const DclNames *n, StrView name) {
    return n->cap ? dcl_names_hashed(n, name, sv_hash(name)) : 0;
}

uint32_t dcl_names_hashed(const DclNames *n, StrView name, uint32_t hash) {
    if (!n->cap) return 0;
    for (uint32_t at = hash & (n->cap - 1); n->slots[at].first; at = (at + 1) & (n->cap - 1)) {
        if (n->slots[at].hash == hash && sv_eq(n->slots[at].name, name)) return n->slots[at].first;
    }
    return 0;
}

/* ---- Records ---- */

DclTable *dcl_table(OneCx *cx) {
    return cx->module->dcls;
}

DclTable *dcl_table_new(Arena *arena) {
    DclTable *t = ONE_NEW(arena, DclTable);
    t->arena = arena;
    t->cycle_to = UINT32_MAX;
    return t;
}

DclRec *dcl_new(OneCx *cx, DclKind kind, StrView name, const Dcl *parent) {
    DclTable *t = dcl_table(cx);
    DclRec *r = ONE_NEW(t->arena, DclRec);
    r->d.kind = kind;
    r->d.name = name;
    r->d.parent = parent;
    r->d.file = UINT32_MAX;
    r->d.access = r->formal = DCL_INTERNAL;
    r->d.id = t->all.count;
    if (parent) {
        const DclRec *p = dcl_rec(parent);
        r->in = p->in;
        r->mod = p->mod;
        r->d.file = parent->file;
        r->d.image = parent->image;
    }
    *ONE_PUSH(t->arena, &t->all) = r;
    return r;
}

DclFacts *dcl_facts_of(OneCx *cx, const Dcl *d) {
    DclRec *r = dcl_rec(d);
    if (!r->facts) r->facts = ONE_NEW(dcl_table(cx)->arena, DclFacts);
    return r->facts;
}

DclBody *dcl_body_of(OneCx *cx, const Dcl *d) {
    DclRec *r = dcl_rec(d);
    if (!r->body) r->body = ONE_NEW(dcl_table(cx)->arena, DclBody);
    return r->body;
}

DclAsked dcl_ask(DclTable *t, DclAsk *a) {
    if (a->state == DCL_ASK_DONE) return DCL_ASK_DONE;
    if (a->state == DCL_ASK_BUSY) {
        if (a->depth < t->cycle_to) t->cycle_to = a->depth;
        return DCL_ASK_BUSY;
    }
    a->state = DCL_ASK_BUSY;
    a->depth = ++t->depth;
    return DCL_ASK_NEW;
}

void dcl_told(DclTable *t, DclAsk *a, bool known) {
    a->state = !known && t->cycle_to < a->depth ? DCL_ASK_NEW : DCL_ASK_DONE;
    if (t->cycle_to >= a->depth) t->cycle_to = UINT32_MAX;
    t->depth--;
    if (!known && !t->complete && a->state == DCL_ASK_DONE) *ONE_PUSH(t->arena, &t->too_early) = a;
}

bool dcl_unknown(OneCx *cx, const Dcl *d, const char *fmt, ...) {
    if (!d) return false;
    char small[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(small, sizeof small, fmt, ap);        /* a reason for a report: may be cut */
    va_end(ap);
    dcl_rec(d)->why = arena_copy_cstr(dcl_table(cx)->arena, small);
    return false;
}

const char *dcl_why(OneCx *cx, const Dcl *d) {
    (void)cx;
    return d && dcl_rec(d)->why ? dcl_rec(d)->why : "";
}

/* ---- From syntax tree to record ---- */

static uint32_t hash_ast(const AstDecl *ast, uint32_t sub) {
    uint64_t v = ((uint64_t)(uintptr_t)ast >> 3) * UINT64_C(0x9E3779B97F4A7C15) + sub * UINT64_C(0xC2B2AE3D27D4EB4F);
    return (uint32_t)(v >> 32);
}

static DclAstKey *find_ast(const DclTable *t, const AstDecl *ast, uint32_t sub) {
    uint32_t at = hash_ast(ast, sub) & (t->by_ast_cap - 1);
    while (t->by_ast[at].d && (t->by_ast[at].ast != ast || t->by_ast[at].sub != sub)) at = (at + 1) & (t->by_ast_cap - 1);
    return &t->by_ast[at];
}

void dcl_put_ast(OneCx *cx, const AstDecl *ast, uint32_t sub, const Dcl *d) {
    DclTable *t = dcl_table(cx);
    if (t->by_ast_used * 4 >= t->by_ast_cap * 3) {
        DclAstKey *old = t->by_ast;
        uint32_t old_cap = t->by_ast_cap;
        t->by_ast_cap = old_cap ? old_cap * 2 : 256;
        t->by_ast = ONE_NEW_N(t->arena, DclAstKey, t->by_ast_cap);
        for (uint32_t i = 0; i < old_cap; i++) {
            if (old[i].d) *find_ast(t, old[i].ast, old[i].sub) = old[i];
        }
    }
    DclAstKey *key = find_ast(t, ast, sub);
    if (!key->d) t->by_ast_used++;
    *key = (DclAstKey){ast, sub, d};
}

const Dcl *dcl_of_ast(OneCx *cx, const AstDecl *ast, uint32_t sub) {
    const DclTable *t = dcl_table(cx);
    return t->by_ast_cap ? find_ast(t, ast, sub)->d : NULL;
}

/* No declaration has so many names: the entry only says that it was derived. */
void dcl_mark_derived(OneCx *cx, const AstDecl *member) {
    if (!dcl_of_ast(cx, member, UINT32_MAX)) dcl_put_ast(cx, member, UINT32_MAX, dcl_this_module(cx));
}

/* ---- Modules ---- */

static DclMod *new_mod(OneCx *cx, StrView name) {
    DclTable *t = dcl_table(cx);
    DclMod *m = ONE_NEW(t->arena, DclMod);
    m->name = arena_copy_sv(t->arena, name);
    m->image = t->mods.count;
    DclRec *r = dcl_new(cx, DCL_MODULE, m->name, NULL);
    r->mod = m;
    r->d.image = m->image;
    r->d.access = r->formal = DCL_PUBLIC;
    m->dcl = &r->d;
    *ONE_PUSH(t->arena, &t->mods) = m;
    dcl_names_add(t->arena, &t->mod_names, m->name, m->dcl);
    if (sv_eq_cstr(m->name, "Swift")) t->swift = m;
    return m;
}

/* The module being compiled is always the first. */
static void need_this_module(OneCx *cx) {
    if (dcl_table(cx)->mods.count) return;
    DclMod *m = new_mod(cx, sv_from_cstr(cx->options->module_name));
    m->evolution = cx->options->evolution;
}

DclMod *dcl_mod_named(OneCx *cx, StrView name, bool create) {
    need_this_module(cx);
    const DclTable *t = dcl_table(cx);
    for (uint32_t i = dcl_names_first(&t->mod_names, name); i; i = t->mod_names.entries.items[i - 1].next) {
        DclMod *m = dcl_rec(t->mod_names.entries.items[i - 1].d)->mod;
        if (m == t->hidden_module) continue;
        return m;
    }
    if (!create) return NULL;
    DclMod *m = new_mod(cx, name);
    m->evolution = true;
    return m;
}

const Dcl *dcl_this_module(OneCx *cx) {
    need_this_module(cx);
    return dcl_table(cx)->mods.items[0]->dcl;
}

const Dcl *dcl_module(OneCx *cx, StrView name) {
    const DclMod *m = dcl_mod_named(cx, name, false);
    return m ? m->dcl : NULL;
}

DclMod *dcl_add_image(OneCx *cx, const char *module_name, const DclImageOps *ops, void *ctx) {
    DclMod *m = dcl_mod_named(cx, sv_from_cstr(module_name), true);
    const bool had_members = m->ops && m->ops->members_named;
    m->ops = ops;
    m->ops_ctx = ctx;
    /* One callback can serve a whole image. A module can already have a place
     * in the table before its image is loaded, so keep that original order. */
    const bool has_members = ops && ops->members_named;
    if (had_members != has_members) {
        DclTable *t = dcl_table(cx);
        if (has_members) {
            DclMod **at = ONE_PUSH(t->arena, &t->member_sources);
            while (at != t->member_sources.items && at[-1]->image > m->image) {
                *at = at[-1];
                --at;
            }
            *at = m;
        } else {
            DclMod **sources = t->member_sources.items;
            uint32_t kept = 0;
            for (uint32_t i = 0; i < t->member_sources.count; ++i)
                if (sources[i] != m) sources[kept++] = sources[i];
            t->member_sources.count = kept;
        }
    }
    return m;
}

DclRec *dcl_make_imported(OneCx *cx, DclMod *mod, uint32_t image_id, const Dcl *like) {
    DclRec *r = dcl_new(cx, like->kind, like->name, like->parent);
    const uint32_t id = r->d.id;
    r->d = *like;
    r->d.id = id;
    r->d.file = UINT32_MAX;
    r->d.image = mod->image;
    r->d.image_id = image_id;
    r->formal = like->access;
    r->mod = mod;
    r->in = NULL;
    return r;
}

bool dcl_add_library(OneCx *cx, const char *module_name, SourceFile *source) {
    DclMod *m = dcl_mod_named(cx, sv_from_cstr(module_name), true);
    if (m->image == 0 || m->ops) return false;
    return dcl_add_source(cx, source, UINT32_MAX - m->image);
}

/* The end of the line at `at`; *next is where the one after it starts. */
static size_t line_end(const char *text, size_t length, size_t at, size_t *next) {
    const char *nl = memchr(text + at, '\n', length - at);
    size_t end = nl ? (size_t)(nl - text) : length;
    *next = nl ? end + 1 : length;
    return end;
}

/* `name` is that of the line, "_Concurrency, in symbols Swift". */
static bool add_prelude_part(OneCx *cx, char *name, StrView text, const char **why) {
    static const char other[] = ", in symbols ";
    const char *reason = NULL, *abi_name = NULL;
    char *comma = strstr(name, other);
    if (comma) {
        abi_name = comma + sizeof other - 1;
        *comma = '\0';
    }
    SourceFile *source = one_parse_decls(cx, text, &reason);
    if (!source) {
        *why = one_printf(cx->arena, "prelude, module %s, line of its part %s", name, reason);
        return false;
    }
    if (dcl_add_library(cx, name, source)) {
        if (abi_name) dcl_rec(dcl_module(cx, sv_from_cstr(name)))->mod->abi_name = abi_name;
        return true;
    }
    *why = one_printf(cx->arena, "prelude, module %s: it cannot be entered", name);
    return false;
}

bool dcl_add_prelude(OneCx *cx, const char *text, size_t length, const char **why) {
    static const char mark[] = "// module: ";
    char *name = NULL;
    size_t start = 0;
    *why = NULL;
    for (size_t at = 0, next; at < length; at = next) {
        size_t end = line_end(text, length, at, &next);
        if (end - at <= sizeof mark - 1 || memcmp(text + at, mark, sizeof mark - 1) != 0) continue;
        if (name && !add_prelude_part(cx, name, sv_make(text + start, (uint32_t)(at - start)), why)) return false;
        size_t from = at + sizeof mark - 1;
        name = arena_copy_bytes(dcl_table(cx)->arena, text + from, end - from);
        start = next;
    }
    if (!name) {
        *why = "prelude: no line that starts a module";
        return false;
    }
    return add_prelude_part(cx, name, sv_make(text + start, (uint32_t)(length - start)), why);
}

/* ---- Place ---- */

const Dcl *dcl_module_of(const Dcl *d) {
    while (d->parent) d = d->parent;
    return d;
}

const OneOptions *dcl_options_of(const OneCx *cx, const Dcl *d) {
    const DclMod *m = dcl_rec(dcl_module_of(d))->mod;
    return m->image ? m->options : cx->options;
}

uint32_t dcl_built_in(OneCx *cx, const Dcl *d) {
    if (dcl_foreign(cx, d)) return 5;
    const DclMod *m = dcl_rec(dcl_module_of(d))->mod;
    if (!m->image) return cx->options->language_mode;
    return m->over ? 5 : m->built_in;
}

bool dcl_keeps_boxes(OneCx *cx, const Dcl *d) {
    (void)cx;
    return dcl_rec(dcl_module_of(d))->mod->keeps_boxes;
}

const char *dcl_module_abi_name(OneCx *cx, const Dcl *module) {
    const DclMod *m = dcl_rec(module)->mod;
    if (m->ops) return m->ops->abi_name ? m->ops->abi_name(cx, m->ops_ctx, module) : NULL;
    if (m->abi_name) return m->abi_name;
    return arena_copy_bytes(dcl_table(cx)->arena, m->name.ptr, m->name.len);
}

bool dcl_is_local(const Dcl *d) {
    for (; d && d->parent; d = d->parent) {
        if (dcl_rec(d)->local || d->kind == DCL_PARAM) return true;
    }
    return false;
}

bool dcl_is_in_code(const Dcl *d) {
    if (d->kind == DCL_ACCESSOR && d->parent) d = d->parent;
    return dcl_rec(d)->local || d->kind == DCL_PARAM;
}

const Dcl *dcl_context(const Dcl *d) {
    return d->parent;
}

const Dcl *dcl_nominal(OneCx *cx, const Dcl *d) {
    dcl_settle(cx);
    if (d->kind == DCL_ACCESSOR || d->kind == DCL_PARAM) d = d->parent;
    if (d && d->kind == DCL_ACCESSOR) d = d->parent;
    if (!d || dcl_rec(d)->local) return NULL;
    const Dcl *p = d->kind == DCL_EXTENSION ? d : d->parent;
    if (!p) return NULL;
    if (p->kind == DCL_EXTENSION) {
        const DclBody *b = dcl_rec(p)->body;
        return b ? b->nominal : NULL;
    }
    return dcl_is_type(p) || p->kind == DCL_PROTOCOL ? p : NULL;
}

/* "M.Box.set(_:at:)", the accessor behind it: "M.Box.n.get". Members of an extension stand under the type, in
 * parentheses if that is one of another module: "M.(Swift.Int).twice()". */
static void put_full_name(OneCx *cx, OneText *out, const Dcl *d) {
    static const char *const acc[DCL_ACC_COUNT] = {"get", "set", "modify", "read", "willSet", "didSet", "init",
                                                   "address", "mutableAddress", "borrow", "mutate"};
    if (d->kind == DCL_EXTENSION) {
        const DclBody *b = dcl_rec(d)->body;
        const Dcl *type = b ? b->nominal : NULL;
        if (type && dcl_module_of(type) == dcl_module_of(d)) {
            put_full_name(cx, out, type);
            return;
        }
        one_text_sv(out, dcl_module_of(d)->name);
        one_text(out, ".(");
        if (type) put_full_name(cx, out, type);
        else one_text(out, "?");
        one_text(out, ")");
        return;
    }
    if (d->parent) {
        put_full_name(cx, out, d->parent);
        one_text(out, ".");
    }
    if (d->kind == DCL_ACCESSOR) one_text(out, "%s", acc[d->acc]);
    else one_text_sv(out, d->name);
    if (d->kind != DCL_FUNC && d->kind != DCL_INIT && d->kind != DCL_SUBSCRIPT && d->kind != DCL_CASE) return;
    const DclParam *params;
    uint32_t count;
    if (!dcl_params(cx, d, &params, &count)) {
        const AstParam *written;
        if (!dcl_param_list(d, &written, &count)) return;
        one_text(out, "(");
        for (uint32_t i = 0; i < count; i++) {
            const StrView label = dcl_label(d, &written[i]);
            one_text_sv(out, label.len ? label : sv_from_cstr("_"));
            one_text(out, ":");
        }
        one_text(out, ")");
        return;
    }
    if (d->kind == DCL_CASE && !count) return;
    one_text(out, "(");
    for (uint32_t i = 0; i < count; i++) {
        one_text_sv(out, params[i].label.len ? params[i].label : sv_from_cstr("_"));
        one_text(out, ":");
    }
    one_text(out, ")");
}

const char *dcl_full_name(OneCx *cx, const Dcl *d) {
    OneText out = {.arena = cx->arena};
    dcl_settle(cx);
    put_full_name(cx, &out, d);
    return out.items ? out.items : "";
}
