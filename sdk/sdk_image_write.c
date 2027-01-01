/* sdk_image_write.c: the build model to one file. The layout is in sdk_image_format.h. */
#include "build_exports.h"
#include "sdk_image_ast.h"
#include "sdk_image_format.h"

#include <fcntl.h>
#include <stdlib.h>
#include <unistd.h>

static void *must(void *p) {
    if (!p) { fprintf(stderr, "sdk image: out of memory\n"); exit(2); }
    return p;
}

static void *zeroed(size_t n, size_t size) { return must(calloc(n ? n : 1, size)); }

/* ---- Strings, and other runs of bytes: each once ---- */

typedef struct Interned { uint32_t hash, offset; } Interned;

typedef struct Strings {
    SdkBytes bytes;
    Interned *slots;
    uint32_t count, cap;
    bool overflow;
} Strings;

static StrView string_at(const Strings *s, uint32_t offset) {
    return sdk_read_string((const char *)s->bytes.data, s->bytes.len, offset);
}

static void strings_grow(Strings *s) {
    uint32_t cap = s->cap ? s->cap * 2 : 1u << 16;
    Interned *slots = zeroed(cap, sizeof(*slots));
    for (uint32_t i = 0; i < s->cap; i++) {
        if (!s->slots[i].offset) continue;
        uint32_t j = s->slots[i].hash & (cap - 1);
        while (slots[j].offset) j = (j + 1) & (cap - 1);
        slots[j] = s->slots[i];
    }
    free(s->slots);
    s->slots = slots;
    s->cap = cap;
}

static uint32_t intern(void *ctx, StrView v) {
    Strings *s = ctx;
    if (v.len == 0) return 0;
    if ((uint64_t)(s->count + 1) * 2 > s->cap) strings_grow(s);
    uint32_t h = sdk_img_hash(0, v), i = h & (s->cap - 1);
    for (; s->slots[i].offset; i = (i + 1) & (s->cap - 1))
        if (s->slots[i].hash == h && sv_eq(string_at(s, s->slots[i].offset), v)) return s->slots[i].offset;
    if (s->bytes.len + v.len + 16 > UINT32_MAX) { s->overflow = true; return 0; }
    uint32_t offset = (uint32_t)s->bytes.len;
    sdk_bytes_varint(&s->bytes, v.len);
    sdk_bytes_put(&s->bytes, v.ptr, v.len);
    sdk_bytes_put(&s->bytes, "", 1);
    s->slots[i] = (Interned){ h, offset };
    s->count++;
    return offset;
}

static uint32_t intern_cstr(Strings *s, const char *v) { return v ? intern(s, sv_from_cstr(v)) : 0; }

/* ---- Lists by key ---- */

typedef struct Entry { uint32_t owner, key, value; } Entry;

typedef struct Index {
    Entry *entries;
    uint32_t count, cap;
} Index;

static void index_add(Index *x, uint32_t owner, uint32_t key, uint32_t value) {
    if (x->count == x->cap) {
        if (x->cap > UINT32_MAX / 2) { fprintf(stderr, "sdk image: index too large\n"); exit(2); }
        x->cap = x->cap ? x->cap * 2 : 1024;
        x->entries = must(realloc(x->entries, x->cap * sizeof(Entry)));
    }
    x->entries[x->count++] = (Entry){ owner, key, value };
}

typedef struct Writer {
    SdkBuild *b;
    Strings strings, generics;
    SdkBytes sec[SDK_SEC_COUNT];
    uint32_t *order;              /* all declarations by module, then as they were added */
    SdkEncoder enc;
    SdkImgDecl *decls;            /* same as the section, while it is being filled */
    SdkImgHeader header;
} Writer;

static uint32_t sec_count(const Writer *w, SdkImgSectionKind k) {
    return (uint32_t)(w->sec[k].len / sdk_img_elem_size[k]);
}

static void put_id(Writer *w, uint32_t id) { sdk_bytes_put(&w->sec[SDK_SEC_IDS], &id, sizeof(id)); }

static SdkImgList put_ids(Writer *w, const uint32_t *ids, uint32_t count) {
    SdkImgList l = { count ? sec_count(w, SDK_SEC_IDS) : 0, count };
    sdk_bytes_put(&w->sec[SDK_SEC_IDS], ids, (size_t)count * sizeof(*ids));
    return l;
}

/* Slots for `n` keys with a quarter or more of them free. */
static uint32_t table_size(uint32_t n) {
    uint32_t cap = 4;
    while ((uint64_t)cap * 3 < (uint64_t)n * 4) {
        if (cap > UINT32_MAX / 2) { fprintf(stderr, "sdk image: table too large\n"); exit(2); }
        cap *= 2;
    }
    return cap;
}

static uint32_t hash_entry(const Writer *w, SdkImgSectionKind k, const Entry *e) {
    return k == SDK_SEC_H_CONFORMS ? sdk_img_hash_ids(e->owner, e->key)
                                   : sdk_img_hash(e->owner, string_at(&w->strings, e->key));
}

static SdkImgSlot *find_slot(SdkImgSlot *t, uint32_t cap, uint32_t hash, const Entry *e) {
    uint32_t i = hash & (cap - 1);
    while (t[i].key && !(t[i].owner == e->owner && t[i].key == e->key)) i = (i + 1) & (cap - 1);
    return &t[i];
}

/* Counts the entries of each key in a table that may be too large, sized for all entries. */
static uint32_t count_keys(Writer *w, SdkImgSectionKind k, const Index *x, SdkImgSlot *t, uint32_t cap,
                           uint32_t *slot_of) {
    uint32_t keys = 0;
    for (uint32_t i = 0; i < x->count; i++) {
        uint32_t h = hash_entry(w, k, &x->entries[i]);
        SdkImgSlot *s = find_slot(t, cap, h, &x->entries[i]);
        if (!s->key) { *s = (SdkImgSlot){ h, x->entries[i].owner, x->entries[i].key, 0, 0 }; keys++; }
        s->count++;
        slot_of[i] = (uint32_t)(s - t);
    }
    return keys;
}

static void put_table(Writer *w, SdkImgSectionKind k, const SdkImgSlot *t, uint32_t cap, uint32_t keys) {
    uint32_t final = table_size(keys);
    SdkImgSlot *out = zeroed(final, sizeof(*out));
    for (uint32_t i = 0; i < cap; i++) {
        if (!t[i].key) continue;
        uint32_t j = t[i].hash & (final - 1);
        while (out[j].key) j = (j + 1) & (final - 1);
        out[j] = t[i];
    }
    sdk_bytes_put(&w->sec[k], out, final * sizeof(*out));
    free(out);
}

/* A list for each key, in the order in which entries were added. */
static void put_lists(Writer *w, SdkImgSectionKind k, Index *x) {
    uint32_t cap = table_size(x->count);
    SdkImgSlot *t = zeroed(cap, sizeof(*t));
    uint32_t *slot_of = zeroed(x->count, sizeof(*slot_of));
    uint32_t keys = count_keys(w, k, x, t, cap, slot_of), next = sec_count(w, SDK_SEC_IDS);
    uint32_t base = next;
    for (uint32_t i = 0; i < x->count; i++) {
        SdkImgSlot *s = &t[slot_of[i]];
        if (!s->first) { s->first = next + 1; next += s->count; s->count = 0; }
    }
    uint32_t *ids = zeroed(next - base, sizeof(*ids));
    for (uint32_t i = 0; i < x->count; i++) {
        SdkImgSlot *s = &t[slot_of[i]];
        ids[s->first - 1 - base + s->count++] = x->entries[i].value;
    }
    for (uint32_t i = 0; i < cap; i++) if (t[i].key) t[i].first--;
    put_ids(w, ids, next - base);
    put_table(w, k, t, cap, keys);
    free(ids);
    free(slot_of);
    free(t);
    free(x->entries);
}

/* One id for each key. The first entry stays; `clash` is told about every other one. */
static void put_singles(Writer *w, SdkImgSectionKind k, Index *x, void (*clash)(Writer *, const Entry *)) {
    uint32_t cap = table_size(x->count), keys = 0;
    SdkImgSlot *t = zeroed(cap, sizeof(*t));
    for (uint32_t i = 0; i < x->count; i++) {
        const Entry *e = &x->entries[i];
        uint32_t h = hash_entry(w, k, e);
        SdkImgSlot *s = find_slot(t, cap, h, e);
        if (s->key) { if (clash) clash(w, e); continue; }
        *s = (SdkImgSlot){ h, e->owner, e->key, e->value, 1 };
        keys++;
    }
    put_table(w, k, t, cap, keys);
    free(t);
    free(x->entries);
}

/* ---- Checks of the model ---- */

static bool check_ids(SdkBuild *b, const char *what, uint32_t of, const uint32_t *ids, uint32_t n, uint32_t limit) {
    for (uint32_t i = 0; i < n; i++)
        if (ids[i] == 0 || ids[i] >= limit)
            return sdk_build_fail(b, "%s %u refers to %u, which does not exist", what, of, ids[i]);
    return true;
}

static bool check_param(const SdkBuild *b, const SdkParam *p) {
    return p->nominal < b->decl_count && p->builder < b->decl_count;
}

static bool check_signature(const SdkBuild *b, const SdkBuildSignature *s) {
    if (!s) return true;
    for (uint32_t i = 0; i < s->param_count; i++)
        if (!check_param(b, &s->params[i])) return false;
    return check_param(b, &s->result);
}

static bool check_generics(const SdkBuild *b, const SdkBuildGenerics *g) {
    for (uint32_t i = 0; g && i < g->requirement_count; i++)
        if (g->requirements[i].decl >= b->decl_count) return false;
    return true;
}

static bool check_decl(SdkBuild *b, uint32_t id) {
    const SdkBuildDecl *d = &b->decls[id];
    if (!d->ast) return sdk_build_fail(b, "declaration %u (%s) has no tree", id, d->name ? d->name : "");
    if (!check_ids(b, "the module of declaration", id, &d->module, 1, b->module_count)) return false;
    if (d->parent >= b->decl_count || d->nominal >= b->decl_count || d->superclass >= b->decl_count ||
        d->alias_target >= b->decl_count || !check_signature(b, d->signature) || !check_generics(b, d->generics))
        return sdk_build_fail(b, "declaration %u (%s) refers to a declaration that does not exist", id,
                              d->name ? d->name : "");
    return check_ids(b, "declaration", id, d->members, d->member_count, b->decl_count) &&
           check_ids(b, "an attribute of declaration", id, d->attribute_types.ids, d->attribute_types.count,
                     b->decl_count);
}

static bool check_model(SdkBuild *b) {
    if (!b->sdk_build || !*b->sdk_build)
        return sdk_build_fail(b, "the build number of the SDK is not known: an image must hold it");
    for (uint32_t i = 1; i < b->module_count; i++) {
        const SdkBuildModule *m = &b->modules[i];
        if (!check_ids(b, "module", i, m->exports, m->export_count, b->module_count)) return false;
        if (!check_ids(b, "module", i, m->swift_imports, m->swift_import_count, b->module_count)) return false;
        if (!check_ids(b, "module", i, m->decls, m->decl_count, b->decl_count)) return false;
    }
    for (uint32_t i = 1; i < b->decl_count; i++)
        if (!check_decl(b, i)) return false;
    for (uint32_t i = 0; i < b->conformance_count; i++) {
        const SdkConformance *c = &b->conformances[i];
        const uint32_t ids[] = { c->nominal, c->protocol, c->decl };
        if (!check_ids(b, "conformance", i, ids, 3, b->decl_count)) return false;
    }
    return true;
}

/* ---- Modules ---- */

/* The module and everything it re-exports, breadth first. `seen` holds the last visitor. */
static SdkImgList put_reach(Writer *w, uint32_t module, uint32_t *seen, uint32_t *queue) {
    uint32_t n = 0;
    queue[n++] = module;
    seen[module] = module;
    for (uint32_t i = 0; i < n; i++) {
        const SdkBuildModule *m = &w->b->modules[queue[i]];
        for (uint32_t j = 0; j < m->export_count; j++) {
            if (seen[m->exports[j]] == module) continue;
            seen[m->exports[j]] = module;
            queue[n++] = m->exports[j];
        }
    }
    return put_ids(w, queue, n);
}

/* The next piece of `s` up to `sep`, which is dropped. */
static StrView piece(StrView *s, char sep) {
    const char *at = s->len ? memchr(s->ptr, sep, s->len) : NULL;
    const StrView p = sv_make(s->ptr, at ? (uint32_t)(at - s->ptr) : s->len);
    *s = at ? sv_make(at + 1, s->len - p.len - 1) : sv_empty();
    return p;
}

/* "framework:X", "library:x", "library:x:part", "framework:X:as:M" */
static bool put_link(Writer *w, const SdkBuildModule *m, StrView link) {
    const StrView whole = link, kind = piece(&link, ':'), name = piece(&link, ':'), more = piece(&link, ':');
    const bool is_framework = sv_eq_cstr(kind, "framework"), is_part = sv_eq_cstr(more, "part") && !link.len;
    const bool is_as = sv_eq_cstr(more, "as") && link.len;
    uint32_t flags = (is_framework ? SDK_LINK_FRAMEWORK : 0u) | (is_part ? SDK_LINK_PART : 0u);
    if (!name.len || (!is_framework && !sv_eq_cstr(kind, "library")) || (more.len && !is_part && !is_as))
        return sdk_build_fail(w->b, "module %s: unknown link '%.*s'", m->info.name, (int)whole.len, whole.ptr);
    if (!is_framework && m->forced_link && sv_eq_cstr(name, m->forced_link)) flags |= SDK_LINK_FORCED;
    put_id(w, intern(&w->strings, name));
    put_id(w, flags);
    put_id(w, is_as ? sdk_build_find_module(w->b, link) : SDK_NONE);
    return true;
}

static bool put_links(Writer *w, const SdkBuildModule *m, SdkImgList *out) {
    StrView links = sv_from_cstr(m->links ? m->links : "");
    *out = (SdkImgList){ links.len ? sec_count(w, SDK_SEC_IDS) : 0, 0 };
    for (; links.len; out->count += 3)
        if (!put_link(w, m, piece(&links, ','))) return false;
    return true;
}

static void put_overlay(
Writer *w, uint32_t module) {
    const SdkBuildModule *m = &w->b->modules[module];
    if (!m->overlay_a || !m->overlay_b) return;
    SdkImgOverlay o = { module, sdk_build_find_module(w->b, sv_from_cstr(m->overlay_a)),
                        sdk_build_find_module(w->b, sv_from_cstr(m->overlay_b)) };
    if (o.a && o.b) sdk_bytes_put(&w->sec[SDK_SEC_OVERLAYS], &o, sizeof(o));
    else sdk_build_report(w->b, module, "overlay", o.a ? m->overlay_b : m->overlay_a, "not a module of the SDK");
}

static bool put_modules(Writer *w) {
    SdkBuild *b = w->b;
    uint32_t *seen = zeroed(b->module_count, sizeof(*seen)), *queue = zeroed(b->module_count, sizeof(*queue));
    Index names = {0};
    bool ok = true;
    for (uint32_t i = 0; i < b->module_count; i++) {
        const SdkBuildModule *m = &b->modules[i];
        SdkImgModule r = {0};
        if (i) {
            r.name = intern_cstr(&w->strings, m->info.name);
            r.abi_name = intern_cstr(&w->strings, m->info.abi_name);
            r.link_name = intern_cstr(&w->strings, m->info.link_name);
            r.install_name = intern_cstr(&w->strings, m->info.install_name);
            r.is_framework = m->info.is_framework;
            r.flags = m->info.flags;
            r.exports = put_ids(w, m->exports, m->export_count);
            r.decls = put_ids(w, m->decls, m->decl_count);
            r.reach = put_reach(w, i, seen, queue);
            r.imports = put_ids(w, m->swift_imports, m->swift_import_count);
            ok = put_links(w, m, &r.links) && ok;
            put_overlay(w, i);
            if (sdk_build_find_module(b, sv_from_cstr(m->info.name)) != i)
                ok = sdk_build_fail(b, "module %s is there twice", m->info.name);
            if (r.name) index_add(&names, 0, r.name, i);
        }
        sdk_bytes_put(&w->sec[SDK_SEC_MODULES], &r, sizeof(r));
    }
    put_singles(w, SDK_SEC_H_MODULE, &names, NULL);
    free(seen);
    free(queue);
    return ok;
}

/* ---- Declarations ---- */

static void make_order(Writer *w) {
    const SdkBuild *b = w->b;
    uint32_t *next = zeroed(b->module_count + 1, sizeof(*next));
    w->order = zeroed(b->decl_count, sizeof(*w->order));
    for (uint32_t i = 1; i < b->decl_count; i++) next[b->decls[i].module + 1]++;
    for (uint32_t i = 1; i <= b->module_count; i++) next[i] += next[i - 1];
    for (uint32_t i = 1; i < b->decl_count; i++) w->order[next[b->decls[i].module]++] = i;
    free(next);
}

/* Moves what the encoder made for one declaration to the section, length first. */
static uint32_t put_tree(Writer *w, SdkImgSectionKind k, SdkBytes *from) {
    uint64_t at = w->sec[k].len + 1;
    sdk_bytes_varint(&w->sec[k], from->len);
    sdk_bytes_put(&w->sec[k], from->data, from->len);
    from->len = 0;
    if (w->sec[k].len >= UINT32_MAX) return 0;
    return (uint32_t)at;
}

static bool put_trees(Writer *w, const SdkBuildDecl *d, SdkImgDecl *r) {
    bool has_body;
    const char *why = NULL;
    if (!sdk_ast_encode(&w->enc, d->ast, d->element, &has_body, &why))
        return sdk_build_fail(w->b, "%s.%s: %s", w->b->modules[d->module].info.name,
                              d->full_name ? d->full_name : "", why ? why : "not encoded");
    r->tree = put_tree(w, SDK_SEC_TREES, &w->enc.tree);
    r->body = has_body ? put_tree(w, SDK_SEC_BODIES, &w->enc.body) : 0;
    if (!r->tree || (has_body && !r->body)) return sdk_build_fail(w->b, "the trees need more than 4 GB");
    return true;
}

static uint32_t put_foreign(Writer *w, const SdkForeign *f) {
    if (!f) return 0;
    Strings *s = &w->strings;
    SdkImgForeign r = {
        .int_value = f->int_value, .float_value = f->float_value, .kind = (uint32_t)f->kind, .flags = f->flags,
        .c_name = intern_cstr(s, f->c_name), .selector = intern_cstr(s, f->selector),
        .setter = intern_cstr(s, f->setter), .encoding = intern_cstr(s, f->encoding),
        .setter_encoding = intern_cstr(s, f->setter_encoding), .c_type = intern_cstr(s, f->c_type),
        .str_value = intern_cstr(s, f->str_value), .size = f->size, .align = f->align, .offset = f->offset,
        .bits = f->bits, .value_kind = f->value_kind, .error_param = f->error_param,
        .handler_param = f->handler_param, .c_body = intern_cstr(s, f->c_body), .c_params = intern_cstr(s, f->c_params),
    };
    sdk_bytes_put(&w->sec[SDK_SEC_FOREIGN], &r, sizeof(r));
    return sec_count(w, SDK_SEC_FOREIGN);
}

static SdkImgList put_symbols(Writer *w, const char **symbols) {
    SdkImgList l = { sec_count(w, SDK_SEC_SYMBOLS), 0 };
    for (uint32_t k = 0; symbols && k < SDK_SYM_KIND_COUNT; k++) {
        if (!symbols[k] || !*symbols[k]) continue;
        SdkImgSymbol s = { k, intern_cstr(&w->strings, symbols[k]) };
        sdk_bytes_put(&w->sec[SDK_SEC_SYMBOLS], &s, sizeof(s));
        l.count++;
    }
    return l;
}

static void put_param(Writer *w, const SdkParam *p) {
    SdkImgParam r = { .label = intern_cstr(&w->strings, p->label), .nominal = p->nominal, .builder = p->builder,
                      .default_symbol = intern_cstr(&w->strings, p->default_symbol), .flags = p->flags,
                      .optionals = p->optionals, .function_params = p->function_params };
    sdk_bytes_put(&w->sec[SDK_SEC_PARAMS], &r, sizeof(r));
}

static void put_signature(Writer *w, const SdkBuildSignature *s, SdkImgDecl *r) {
    if (!s) return;
    r->signature = sec_count(w, SDK_SEC_PARAMS) + 1;
    r->param_count = s->param_count;
    put_param(w, &s->result);
    for (uint32_t i = 0; i < s->param_count; i++) put_param(w, &s->params[i]);
}

/* Members of one extension mostly have the same signature, which is then stored once. */
static bool put_generics(Writer *w, const SdkBuildDecl *d, SdkImgDecl *r) {
    const char *why = NULL;
    if (!d->generics || (d->flags & SDK_DECL_GENERICS_UNKNOWN)) return true;
    if (!sdk_generics_encode(&w->enc, d->generics, &why))
        return sdk_build_fail(w->b, "generic signature of %s: %s", d->full_name ? d->full_name : "",
                              why ? why : "not encoded");
    SdkBytes *t = &w->enc.tree;
    r->generics = intern(&w->generics, sv_make((const char *)t->data, (uint32_t)t->len));
    t->len = 0;
    return true;
}

static bool put_decl(Writer *w, uint32_t id) {
    const SdkBuildDecl *d = &w->b->decls[id];
    SdkImgDecl *r = &w->decls[id];
    r->kind = (uint32_t)d->kind;
    r->mods = d->mods;
    r->name = intern_cstr(&w->strings, d->name);
    r->full_name = intern_cstr(&w->strings, d->full_name);
    r->module = d->module;
    r->parent = d->parent;
    r->nominal = d->nominal;
    r->flags = d->flags;
    r->introduced = d->introduced;
    r->deprecated = d->deprecated;
    r->back_deployed_before = d->back_deployed_before;
    r->mangled = intern_cstr(&w->strings, d->mangled);
    r->foreign = put_foreign(w, d->foreign);
    r->symbols = put_symbols(w, d->symbols);
    put_signature(w, d->signature, r);
    return put_generics(w, d, r) && put_trees(w, d, r);
}

/* ---- What belongs to a type ---- */

typedef struct Csr { uint32_t *first, *values; } Csr;   /* values[first[i]..first[i + 1]] */

static void put_conformances(Writer *w, Csr *by_nominal) {
    const SdkBuild *b = w->b;
    uint32_t n = b->conformance_count;
    uint32_t *first = by_nominal->first = zeroed((size_t)b->decl_count + 2, sizeof(*first));
    uint32_t *sorted = by_nominal->values = zeroed(n, sizeof(*sorted));
    for (uint32_t i = 0; i < n; i++) first[b->conformances[i].nominal + 2]++;
    for (uint32_t i = 2; i < b->decl_count + 2; i++) first[i] += first[i - 1];
    for (uint32_t i = 0; i < n; i++) sorted[first[b->conformances[i].nominal + 1]++] = i;
    for (uint32_t i = 0; i < n; i++) {
        const SdkConformance *c = &b->conformances[sorted[i]];
        SdkImgConformance r = { c->nominal, c->protocol, c->decl, intern_cstr(&w->strings, c->witness_table),
            intern_cstr(&w->strings, c->descriptor),
            (c->is_conditional ? SDK_IMG_CONDITIONAL : 0u) | (c->is_implied ? SDK_IMG_IMPLIED : 0u) |
                (c->is_unavailable ? SDK_IMG_UNAVAILABLE : 0u) };
        sdk_bytes_put(&w->sec[SDK_SEC_CONFORMANCES], &r, sizeof(r));
    }
}

/* An available conformance goes before an unavailable one to the same protocol. */
static void index_conformances(Writer *w, const Csr *by_nominal) {
    const SdkBuild *b = w->b;
    Index x = {0};
    for (int unavailable = 0; unavailable < 2; unavailable++)
        for (uint32_t i = 0; i < b->conformance_count; i++) {
            const SdkConformance *c = &b->conformances[by_nominal->values[i]];
            if (c->is_unavailable == (unavailable == 1)) index_add(&x, c->nominal, c->protocol, i);
        }
    put_singles(w, SDK_SEC_H_CONFORMS, &x, NULL);
}

/* Turns (key, value) pairs, in order, into one list for each declaration. */
static Csr group_by_decl(const SdkBuild *b, Index *x) {
    Csr r = { zeroed((size_t)b->decl_count + 2, sizeof(uint32_t)), zeroed(x->count, sizeof(uint32_t)) };
    for (uint32_t i = 0; i < x->count; i++) r.first[x->entries[i].key + 2]++;
    for (uint32_t i = 2; i < b->decl_count + 2; i++) r.first[i] += r.first[i - 1];
    for (uint32_t i = 0; i < x->count; i++) r.values[r.first[x->entries[i].key + 1]++] = x->entries[i].value;
    free(x->entries);
    return r;
}

static Csr find_extensions(const Writer *w) {
    Index x = {0};
    for (uint32_t i = 0; i + 1 < w->b->decl_count; i++) {
        const SdkBuildDecl *d = &w->b->decls[w->order[i]];
        if (d->kind == DECL_EXTENSION && d->nominal && !(d->flags & SDK_DECL_SPI))
            index_add(&x, 0, d->nominal, w->order[i]);
    }
    return group_by_decl(w->b, &x);
}

/* Protocols that inherit a protocol are not types that conform to it. */
static Csr find_conforming(const Writer *w, const Csr *by_nominal) {
    const SdkBuild *b = w->b;
    Index x = {0};
    uint32_t *last = zeroed(b->decl_count, sizeof(*last));
    for (uint32_t i = 0; i + 1 < b->decl_count; i++) {
        uint32_t id = w->order[i];
        if (b->decls[id].kind == DECL_PROTOCOL) continue;
        for (uint32_t j = by_nominal->first[id]; j < by_nominal->first[id + 1]; j++) {
            uint32_t protocol = b->conformances[by_nominal->values[j]].protocol;
            if (last[protocol] == id) continue;
            last[protocol] = id;
            index_add(&x, 0, protocol, id);
        }
    }
    free(last);
    return group_by_decl(b, &x);
}

typedef struct Closure { uint32_t *seen, *queue; } Closure;   /* seen[x]: for whom x was last visited */

/* The protocols of `id` and those that they inherit, nearest first. An unavailable conformance
 * is none. */
static SdkImgList put_all_protocols(Writer *w, const Csr *conf, Closure *c, uint32_t id) {
    uint32_t n = 0, next = 0;
    c->seen[id] = id;
    for (uint32_t at = id;; at = c->queue[next++]) {
        for (uint32_t j = conf->first[at]; j < conf->first[at + 1]; j++) {
            const SdkConformance *k = &w->b->conformances[conf->values[j]];
            if (k->is_unavailable || c->seen[k->protocol] == id) continue;
            c->seen[k->protocol] = id;
            c->queue[n++] = k->protocol;
        }
        if (next == n) break;
    }
    return put_ids(w, c->queue, n);
}

static SdkImgList put_superclasses(Writer *w, Closure *c, uint32_t id) {
    uint32_t n = 0;
    c->seen[id] = id;
    for (uint32_t s = w->b->decls[id].superclass; s && c->seen[s] != id; s = w->b->decls[s].superclass) {
        c->seen[s] = id;
        c->queue[n++] = s;
    }
    return put_ids(w, c->queue, n);
}

static SdkImgList put_group(Writer *w, const Csr *g, uint32_t id) {
    return put_ids(w, g->values + g->first[id], g->first[id + 1] - g->first[id]);
}

static void put_types(Writer *w) {
    Csr conf, ext, conforming;
    put_conformances(w, &conf);
    index_conformances(w, &conf);
    ext = find_extensions(w);
    conforming = find_conforming(w, &conf);
    Closure c = { zeroed(w->b->decl_count, sizeof(uint32_t)), zeroed(w->b->decl_count, sizeof(uint32_t)) };
    for (uint32_t id = 1; id < w->b->decl_count; id++) {
        const SdkBuildDecl *d = &w->b->decls[id];
        SdkImgType t = { .superclass = d->superclass, .alias_target = d->alias_target };
        t.members = put_ids(w, d->members, d->member_count);
        t.extensions = put_group(w, &ext, id);
        t.conforming = put_group(w, &conforming, id);
        t.conformances = (SdkImgList){ conf.first[id], conf.first[id + 1] - conf.first[id] };
        t.attribute_types = put_ids(w, d->attribute_types.ids, d->attribute_types.count);
        if (t.conformances.count) t.all_protocols = put_all_protocols(w, &conf, &c, id);
        if (d->superclass) t.superclasses = put_superclasses(w, &c, id);
        if (!t.members.count && !t.extensions.count && !t.conforming.count && !t.conformances.count &&
            !t.superclass && !t.alias_target && !t.attribute_types.count) continue;
        sdk_bytes_put(&w->sec[SDK_SEC_TYPES], &t, sizeof(t));
        w->decls[id].type = sec_count(w, SDK_SEC_TYPES);
    }
    free(c.seen); free(c.queue);
    free(conf.first); free(conf.values);
    free(ext.first); free(ext.values);
    free(conforming.first); free(conforming.values);
}

/* ---- Indexes ---- */

static void clash(Writer *w, const Entry *e) {
    const SdkBuildDecl *d = &w->b->decls[e->value];
    sdk_build_report(w->b, d->module, "index", string_at(&w->strings, e->key).ptr,
                     "another declaration has this name too; a lookup finds the first");
}

/* Protocols, members and fields have names of their own kind in C. */
static bool has_c_name(SdkForeignKind k) {
    return k != SDK_FOREIGN_OBJC_PROTOCOL && k != SDK_FOREIGN_OBJC_METHOD && k != SDK_FOREIGN_OBJC_PROPERTY &&
           k != SDK_FOREIGN_FIELD;
}

/* "struct S" and its typedef are both found as "S". */
static uint32_t c_name_key(Writer *w, const char *name) {
    static const char *const tags[] = { "struct ", "union ", "enum " };
    for (int i = 0; name && i < 3; i++)
        if (!strncmp(name, tags[i], strlen(tags[i]))) return intern_cstr(&w->strings, name + strlen(tags[i]));
    return intern_cstr(&w->strings, name);
}

static void index_foreign(Writer *w, uint32_t id, Index *selectors, Index *classes, Index *c_names) {
    const SdkForeign *f = w->b->decls[id].foreign;
    if (!f) return;
    uint32_t get = f->kind == SDK_FOREIGN_CF_CLASS ? 0 : intern_cstr(&w->strings, f->selector), set = intern_cstr(&w->strings, f->setter);
    if (get) index_add(selectors, 0, get, id);
    if (set && set != get) index_add(selectors, 0, set, id);
    uint32_t name = f->kind == SDK_FOREIGN_OBJC_CLASS ? intern_cstr(&w->strings, f->c_name) : 0;
    if (name) index_add(classes, 0, name, id);
    uint32_t c_name = has_c_name(f->kind) ? c_name_key(w, f->c_name) : 0;
    if (c_name) index_add(c_names, 0, c_name, id);
}

/* Other than ASCII characters may start an operator or an identifier: the declared operators
 * tell which. */
static bool is_operator_name(const Writer *w, uint32_t name, const uint8_t *declared) {
    char c = string_at(&w->strings, name).ptr[0];
    return (unsigned char)c >= 0x80 ? declared[name] : c && strchr("/=-+!*%<>&|^~?.", c) != NULL;
}

static uint8_t *declared_operators(const Writer *w) {
    uint8_t *declared = zeroed(w->strings.bytes.len, 1);
    for (uint32_t i = 1; i < w->b->decl_count; i++)
        if (w->decls[i].kind == DECL_OPERATOR) declared[w->decls[i].name] = 1;
    return declared;
}

/* In the order of ids, for a binary search. */
static bool put_mode_names(Writer *w) {
    for (uint32_t i = 1; i < w->b->decl_count; i++) {
        const SdkBuildDecl *d = &w->b->decls[i];
        if (!d->name_6 && !d->full_name_6) continue;
        if (!d->name_6 || !d->full_name_6 || !(d->flags & SDK_DECL_MODE_NAME))
            return sdk_build_fail(w->b, "%s: half of a name for Swift 6 mode", d->full_name ? d->full_name : "");
        SdkImgModeName m = { i, intern_cstr(&w->strings, d->name_6), intern_cstr(&w->strings, d->full_name_6) };
        sdk_bytes_put(&w->sec[SDK_SEC_MODE_NAMES], &m, sizeof(m));
    }
    return true;
}

static void put_indexes(Writer *w) {
    Index top = {0}, module_top = {0}, member = {0}, any = {0}, selectors = {0}, classes = {0}, mangled = {0};
    Index operators = {0}, functions = {0}, c_names = {0};
    uint8_t *declared = declared_operators(w);
    for (uint32_t i = 0; i + 1 < w->b->decl_count; i++) {
        uint32_t id = w->order[i];
        const SdkImgDecl *r = &w->decls[id];
        if (r->mangled) index_add(&mangled, 0, r->mangled, id);
        if (r->flags & SDK_DECL_SPI) continue;
        if (r->kind == DECL_OPERATOR || r->kind == DECL_PRECEDENCEGROUP) index_add(&operators, 0, 1, id);
        index_foreign(w, id, &selectors, &classes, &c_names);
        if (!r->name || r->kind == DECL_EXTENSION || r->kind == DECL_IMPORT) continue;
        if (r->kind == DECL_FUNC && is_operator_name(w, r->name, declared)) index_add(&functions, 0, r->name, id);
        const uint32_t names[] = { r->name, intern_cstr(&w->strings, w->b->decls[id].name_6) };
        for (uint32_t n = 0; n < 2 && names[n] && (n == 0 || names[1] != names[0]); n++) {
            if (r->parent) {
                index_add(&any, 0, names[n], id);
                if (r->nominal) index_add(&member, r->nominal, names[n], id);
            } else {
                index_add(&top, 0, names[n], id);
                index_add(&module_top, r->module, names[n], id);
            }
        }
    }
    free(declared);
    put_lists(w, SDK_SEC_H_OPERATOR, &functions);
    put_lists(w, SDK_SEC_H_TOP, &top);
    put_lists(w, SDK_SEC_H_MODULE_TOP, &module_top);
    put_lists(w, SDK_SEC_H_MEMBER, &member);
    put_lists(w, SDK_SEC_H_ANY_MEMBER, &any);
    put_lists(w, SDK_SEC_H_SELECTOR, &selectors);
    put_lists(w, SDK_SEC_H_C_NAME, &c_names);
    put_singles(w, SDK_SEC_H_MANGLED, &mangled, clash);
    put_singles(w, SDK_SEC_H_OBJC_CLASS, &classes, clash);
    w->header.operators_first = sec_count(w, SDK_SEC_IDS);
    w->header.operators_count = operators.count;
    for (uint32_t i = 0; i < operators.count; i++) put_id(w, operators.entries[i].value);
    free(operators.entries);
}

static bool put_exports(Writer *w) {
    SdkExportSections x = {0};
    const bool ok = sdk_make_exports(w->b, sec_count(w, SDK_SEC_IDS), &x);
    sdk_bytes_put(&w->sec[SDK_SEC_IDS], x.ids.data, x.ids.len);
    free(x.ids.data);
    w->sec[SDK_SEC_EXPORTS] = x.names;
    w->sec[SDK_SEC_EXPORT_BLOCKS] = x.blocks;
    w->sec[SDK_SEC_EXPORT_SLOTS] = x.slots;
    w->sec[SDK_SEC_PLACES] = x.places;
    return ok;
}

/* ---- The file ---- */

static bool write_all(int fd, const void *data, size_t len) {
    const char *p = data;
    while (len) {
        size_t part = len < ((size_t)1 << 30) ? len : (size_t)1 << 30;
        ssize_t n = write(fd, p, part);
        if (n <= 0) return false;
        p += n;
        len -= (size_t)n;
    }
    return true;
}

static void fill_header(Writer *w) {
    SdkImgHeader *h = &w->header;
    h->magic = SDK_IMG_MAGIC;
    h->version = SDK_IMG_VERSION;
    h->section_count = SDK_SEC_COUNT;
    uint64_t at = sizeof(*h);
    for (uint32_t k = 0; k < SDK_SEC_COUNT; k++) {
        h->sections[k] = (SdkImgSection){ at, w->sec[k].len, sdk_img_elem_size[k], k };
        at += (w->sec[k].len + 7) & ~(uint64_t)7;
    }
    h->file_size = at;
    h->checksum = sdk_img_checksum(h);
}

static bool write_sections(const Writer *w, int fd) {
    static const char zeros[8];
    if (!write_all(fd, &w->header, sizeof(w->header))) return false;
    for (uint32_t k = 0; k < SDK_SEC_COUNT; k++)
        if (!write_all(fd, w->sec[k].data, w->sec[k].len) ||
            !write_all(fd, zeros, (size_t)(-w->sec[k].len & 7))) return false;
    return true;
}

/* Under another name first: a reader never sees half a file. */
static bool write_file(Writer *w, const char *path) {
    size_t n = strlen(path) + 32;
    char *tmp = must(malloc(n));
    snprintf(tmp, n, "%s.tmp%ld", path, (long)getpid());
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    bool ok = fd >= 0 && write_sections(w, fd);
    if (fd >= 0 && close(fd) != 0) ok = false;
    if (ok && rename(tmp, path) != 0) ok = false;
    if (!ok) unlink(tmp);
    free(tmp);
    return ok || sdk_build_fail(w->b, "%s cannot be written", path);
}

static bool fill(Writer *w) {
    SdkBuild *b = w->b;
    sdk_bytes_put(&w->strings.bytes, "\0\0", 3);         /* offsets 0 and 1 are "" */
    sdk_bytes_put(&w->generics.bytes, "\0\0", 3);
    w->header.target = intern_cstr(&w->strings, b->target);
    w->header.sdk_build = intern_cstr(&w->strings, b->sdk_build);
    if (!put_modules(w)) return false;
    make_order(w);
    w->decls = zeroed(b->decl_count, sizeof(*w->decls));
    for (uint32_t i = 0; i + 1 < b->decl_count; i++)
        if (!put_decl(w, w->order[i])) return false;
    put_types(w);
    if (!put_mode_names(w)) return false;
    put_indexes(w);
    if (!put_exports(w)) return false;
    sdk_bytes_put(&w->sec[SDK_SEC_DECLS], w->decls, (size_t)b->decl_count * sizeof(*w->decls));
    if (w->strings.overflow || w->generics.overflow)
        return sdk_build_fail(b, "the strings or the generic signatures need more than 4 GB");
    w->sec[SDK_SEC_STRINGS] = w->strings.bytes;
    w->strings.bytes = (SdkBytes){0};
    w->sec[SDK_SEC_GENERICS] = w->generics.bytes;
    w->generics.bytes = (SdkBytes){0};
    return true;
}

bool sdk_image_write(SdkBuild *b, const char *path) {
    if (!check_model(b)) return false;
    Writer *w = zeroed(1, sizeof(*w));
    w->b = b;
    w->enc = (SdkEncoder){ .build = b, .type_decl = sdk_build_type, .intern = intern, .ctx = &w->strings };
    bool ok = fill(w);
    if (ok) {
        fill_header(w);
        ok = write_file(w, path);
    }
    for (uint32_t k = 0; k < SDK_SEC_COUNT; k++) free(w->sec[k].data);
    sdk_encoder_free(&w->enc);
    free(w->strings.bytes.data);
    free(w->strings.slots);
    free(w->generics.bytes.data);
    free(w->generics.slots);
    free(w->order);
    free(w->decls);
    free(w);
    return ok;
}
