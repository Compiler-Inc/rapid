/* build_names.c: which type a name in the SDK refers to. See build_resolve.h. */
#include "build_resolve.h"

#include <stdlib.h>

#define TOP    0x80000000u          /* owner is a module */
#define MOVED  0xC0000000u          /* owner is the name of a former module */

static void *need(void *p) {
    if (!p) { fprintf(stderr, "sdk build: out of memory\n"); exit(2); }
    return p;
}

/* ---- Numbers ---- */

static uint32_t num_slot(const uint64_t *keys, uint32_t cap, uint64_t key) {
    uint64_t h = key * 0x9E3779B97F4A7C15ull;
    uint32_t i = (uint32_t)(h >> 32) & (cap - 1);
    while (keys[i] && keys[i] != key) i = (i + 1) & (cap - 1);
    return i;
}

static void num_grow(NumMap *m) {
    uint32_t cap = m->cap ? m->cap * 2 : 1024;
    if (!cap) need(NULL);
    uint64_t *keys = need(calloc(cap, sizeof(*keys)));
    uint32_t *values = need(calloc(cap, sizeof(*values)));
    for (uint32_t i = 0; i < m->cap; i++) {
        if (!m->keys[i]) continue;
        uint32_t s = num_slot(keys, cap, m->keys[i]);
        keys[s] = m->keys[i];
        values[s] = m->values[i];
    }
    free(m->keys);
    free(m->values);
    m->keys = keys;
    m->values = values;
    m->cap = cap;
}

void num_put(NumMap *m, uint64_t key, uint32_t value) {
    if ((uint64_t)(m->count + 1) * 2 > m->cap) num_grow(m);
    uint32_t s = num_slot(m->keys, m->cap, key);
    if (!m->keys[s]) m->count++;
    m->keys[s] = key;
    m->values[s] = value;
}

bool num_get(const NumMap *m, uint64_t key, uint32_t *value) {
    if (!m->cap) return false;
    uint32_t s = num_slot(m->keys, m->cap, key);
    if (!m->keys[s]) return false;
    *value = m->values[s];
    return true;
}

void num_free(NumMap *m) {
    free(m->keys);
    free(m->values);
    memset(m, 0, sizeof(*m));
}

/* ---- Names ---- */

uint32_t names_intern(Resolver *r, StrView s) {
    uint32_t id = 0;
    if (sdk_map_get(&r->names, s, &id)) return id;
    sdk_map_put(&r->names, s, ++r->name_count);
    return r->name_count;
}

/* 0 when nothing has this name. */
static uint32_t name_id(const Resolver *r, StrView s) {
    uint32_t id = 0;
    sdk_map_get(&r->names, s, &id);
    return id;
}

static uint64_t key2(uint32_t owner, uint32_t name) { return (uint64_t)owner << 32 | name; }

bool decl_is_nominal(AstDeclKind k) {
    return k == DECL_STRUCT || k == DECL_CLASS || k == DECL_ACTOR || k == DECL_ENUM || k == DECL_PROTOCOL;
}

bool decl_is_type(AstDeclKind k) {
    return decl_is_nominal(k) || k == DECL_TYPEALIAS || k == DECL_ASSOCIATEDTYPE;
}

/* ---- Modules ---- */

static bool bit(const uint32_t *row, uint32_t i) { return row[i / 32] >> (i % 32) & 1; }
static void set_bit(uint32_t *row, uint32_t i) { row[i / 32] |= 1u << (i % 32); }

bool module_exports(const Resolver *r, SdkModuleId m, SdkModuleId what) {
    return bit(r->exported + (size_t)m * r->words, what);
}

static SdkModuleId find_module(const Resolver *r, StrView name) {
    uint32_t id = SDK_NONE;
    if (sdk_map_get(&r->module_names, name, &id)) return id;
    sdk_map_get(&r->module_abi_names, name, &id);
    return id;
}

static bool is_word(char c) {
    return c == '_' || (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

static StrView next_word(const char **p, const char *end) {
    while (*p < end && (**p == ' ' || **p == '\t')) (*p)++;
    const char *s = *p;
    while (*p < end && is_word(**p)) (*p)++;
    return sv_make(s, (uint32_t)(*p - s));
}

static bool has_id(const uint32_t *ids, uint32_t count, uint32_t id) {
    for (uint32_t i = 0; i < count; i++) if (ids[i] == id) return true;
    return false;
}

static void add_import(Resolver *r, SdkModuleId m, StrView name, bool exported) {
    SdkModuleId target = find_module(r, name);
    if (target == m || sv_eq_cstr(name, "Builtin")) return;
    if (!target) {
        sdk_build_report(r->b, m, "import", arena_copy_sv(&r->b->arena, name).ptr, "no such module");
        return;
    }
    SdkBuildModule *bm = &r->b->modules[m];
    if (!has_id(bm->imports, bm->import_count, target))
        sdk_build_push(&bm->imports, &bm->import_count, &bm->import_cap, target);
    if (exported && !has_id(bm->exports, bm->export_count, target))
        sdk_build_push(&bm->exports, &bm->export_count, &bm->export_cap, target);
}

/* One line in front of the declarations. False: it is not an import, a comment or empty. */
static bool read_import(Resolver *r, SdkModuleId m, const char *p, const char *end) {
    bool exported = false;
    while (p < end && (*p == ' ' || *p == '\t' || *p == '\r')) p++;
    if (p == end || (*p == '/' && p + 1 < end && p[1] == '/')) return true;
    for (;;) {
        while (p < end && (*p == ' ' || *p == '\t')) p++;
        if (p < end && *p == '@') {
            p++;
            if (sv_eq_cstr(next_word(&p, end), "_exported")) exported = true;
            if (p < end && *p == '(') {
                const char *close = memchr(p, ')', (size_t)(end - p));
                p = close ? close + 1 : end;
            }
            continue;
        }
        StrView w = next_word(&p, end);
        if (sv_eq_cstr(w, "import")) break;
        if (!sv_eq_cstr(w, "public") && !sv_eq_cstr(w, "package") && !sv_eq_cstr(w, "internal")) return false;
    }
    StrView name = next_word(&p, end);
    StrView second = p < end && *p == ' ' ? next_word(&p, end) : sv_empty();
    if (second.len) name = second;                      /* `import struct A.B` */
    add_import(r, m, name, exported);
    return true;
}

static void read_imports(Resolver *r, SdkModuleId m, StrView text) {
    const char *p = text.ptr, *end = text.ptr + text.len;
    while (p && p < end) {
        const char *eol = memchr(p, '\n', (size_t)(end - p));
        if (!eol) eol = end;
        if (!read_import(r, m, p, eol)) return;
        p = eol + 1;
    }
}

static void mark_exports(Resolver *r, SdkModuleId from, uint32_t *row, uint32_t *stack) {
    uint32_t n = 0;
    if (!bit(row, from)) { set_bit(row, from); stack[n++] = from; }
    while (n) {
        const SdkBuildModule *m = &r->b->modules[stack[--n]];
        for (uint32_t i = 0; i < m->export_count; i++) {
            uint32_t e = m->exports[i];
            if (!bit(row, e)) { set_bit(row, e); stack[n++] = e; }
        }
    }
}

static void open_modules(Resolver *r) {
    SdkBuild *b = r->b;
    for (uint32_t m = 1; m < b->module_count; m++) {
        sdk_map_put(&r->module_names, sv_from_cstr(b->modules[m].info.name), m);
        if (!sdk_map_get(&r->module_abi_names, sv_from_cstr(b->modules[m].info.abi_name), NULL))
            sdk_map_put(&r->module_abi_names, sv_from_cstr(b->modules[m].info.abi_name), m);
    }
    for (uint32_t m = 1; m < b->module_count; m++) {
        read_imports(r, m, b->modules[m].text);
        read_imports(r, m, b->modules[m].clang_text);
    }
    r->swift = find_module(r, sv_from_cstr("Swift"));
    r->words = b->module_count / 32 + 1;
    r->exported = need(calloc((size_t)b->module_count * r->words, sizeof(uint32_t)));
    r->visible = need(calloc((size_t)b->module_count * r->words, sizeof(uint32_t)));
    uint32_t *stack = need(malloc((size_t)b->module_count * sizeof(*stack)));
    static const char *const implicit[] = { "Swift", "_Concurrency", "_StringProcessing" };
    for (uint32_t m = 1; m < b->module_count; m++) {
        mark_exports(r, m, r->exported + (size_t)m * r->words, stack);
        uint32_t *row = r->visible + (size_t)m * r->words;
        mark_exports(r, m, row, stack);
        for (uint32_t i = 0; i < b->modules[m].import_count; i++)
            mark_exports(r, b->modules[m].imports[i], row, stack);
        for (size_t i = 0; i < sizeof(implicit) / sizeof(implicit[0]); i++) {
            SdkModuleId s = find_module(r, sv_from_cstr(implicit[i]));
            if (s) mark_exports(r, s, row, stack);
        }
    }
    free(stack);
}

/* ---- Tables of types ---- */

/* Chains are in the order of ids. */
static void chain_insert(NumMap *m, uint32_t *next, uint64_t key, SdkDeclId id) {
    uint32_t at = 0;
    if (!num_get(m, key, &at) || at > id) {
        next[id] = at;
        num_put(m, key, id);
        return;
    }
    while (next[at] && next[at] < id) at = next[at];
    if (at == id || next[at] == id) return;
    next[id] = next[at];
    next[at] = id;
}

/* `module: "Name", iOS 18.0`; a second name may follow a semicolon. */
static void add_moved(Resolver *r, SdkDeclId id, StrView args) {
    const char *q = memchr(args.ptr, '"', args.len), *end = args.ptr + args.len;
    if (!q) return;
    const char *s = q + 1;
    while (s < end && is_word(*s)) s++;
    uint32_t module = names_intern(r, sv_make(q + 1, (uint32_t)(s - q - 1)));
    uint32_t old = 0;
    uint64_t key = key2(MOVED | module, r->decl_name[id]);
    if (!num_get(&r->moved, key, &old)) num_put(&r->moved, key, id);
}

static void add_top(Resolver *r, SdkDeclId id) {
    const SdkBuildDecl *d = &r->b->decls[id];
    chain_insert(&r->types, r->next_type, key2(TOP | d->module, r->decl_name[id]), id);
    chain_insert(&r->top, r->next_top, key2(1, r->decl_name[id]), id);
    if (!d->ast) return;
    for (uint32_t i = 0; i < d->ast->attrs.count; i++)
        if (sv_eq_cstr(attr_name(&d->ast->attrs.items[i]), "_originallyDefinedIn"))
            add_moved(r, id, d->ast->attrs.items[i].raw_args);
}

static void set_nominal(Resolver *r, SdkDeclId member, SdkDeclId nominal) {
    r->b->decls[member].nominal = nominal;
    if (r->decl_name[member])
        chain_insert(&r->types, r->next_type, key2(nominal, r->decl_name[member]), member);
}

static void open_types(Resolver *r) {
    SdkBuild *b = r->b;
    for (uint32_t i = 1; i < b->decl_count; i++) {
        SdkBuildDecl *d = &b->decls[i];
        if (decl_is_type(d->kind)) {
            r->decl_name[i] = names_intern(r, sv_from_cstr(d->name));
            if (d->usr) sdk_map_put(&r->usrs, sv_from_cstr(d->usr), i);
            if (!d->parent) add_top(r, i);
        }
        if (d->parent && b->decls[d->parent].kind != DECL_EXTENSION) set_nominal(r, i, d->parent);
    }
}

static void add_once(SdkMap *m, const char *key, uint32_t value) {
    uint32_t old = 0;
    if (!sdk_map_get(m, sv_from_cstr(key), &old)) sdk_map_put(m, sv_from_cstr(key), value);
}

static void open_c_names(Resolver *r) {
    for (uint32_t i = 1; i < r->b->decl_count; i++) {
        const SdkBuildDecl *d = &r->b->decls[i];
        if (d->kind == DECL_MACRO) add_once(&r->macros, d->name, i);
        if (d->foreign && d->foreign->c_name && *d->foreign->c_name && decl_is_type(d->kind))
            add_once(d->kind == DECL_PROTOCOL ? &r->c_protocols : &r->c_names, d->foreign->c_name, i);
    }
}

void names_open(Resolver *r, SdkBuild *b) {
    memset(r, 0, sizeof(*r));
    r->b = b;
    size_t n = b->decl_count;
    r->decl_name = need(calloc(n, sizeof(uint32_t)));
    r->next_type = need(calloc(n, sizeof(uint32_t)));
    r->next_top = need(calloc(n, sizeof(uint32_t)));
    r->first_ext = need(calloc(n, sizeof(uint32_t)));
    r->last_ext = need(calloc(n, sizeof(uint32_t)));
    r->next_ext = need(calloc(n, sizeof(uint32_t)));
    r->super_state = need(calloc(n, 1));
    r->supers = need(calloc(n, sizeof(IdList)));
    r->alias_state = need(calloc(n, 1));
    r->alias_refs = need(calloc(n, sizeof(Ref)));
    r->stamp = need(calloc(n, sizeof(uint32_t)));
    open_modules(r);
    open_types(r);
    open_c_names(r);
    r->array = module_type(r, "Swift", "Array");
    r->dictionary = module_type(r, "Swift", "Dictionary");
    r->optional = module_type(r, "Swift", "Optional");
    r->inline_array = module_type(r, "Swift", "InlineArray");
}

static void forget_supers(Resolver *r) {
    for (uint32_t i = 0; i < r->b->decl_count; i++) free(r->supers[i].items);
    memset(r->supers, 0, r->b->decl_count * sizeof(IdList));
    memset(r->super_state, 0, r->b->decl_count);
    memset(r->alias_state, 0, r->b->decl_count);
    num_free(&r->member_cache);
}

void names_close(Resolver *r) {
    forget_supers(r);
    free(r->decl_name); free(r->next_type); free(r->next_top);
    free(r->first_ext); free(r->last_ext); free(r->next_ext);
    free(r->super_state); free(r->supers); free(r->alias_state); free(r->alias_refs);
    for (uint32_t i = 0; r->closure && i < r->b->decl_count; i++) free(r->closure[i].items);
    free(r->closure);
    num_free(&r->inherits);
    free(r->stamp); free(r->exported); free(r->visible);
    num_free(&r->types); num_free(&r->top); num_free(&r->moved);
    sdk_map_free(&r->names); sdk_map_free(&r->usrs);
    sdk_map_free(&r->macros); sdk_map_free(&r->c_names); sdk_map_free(&r->c_protocols);
    sdk_map_free(&r->module_names); sdk_map_free(&r->module_abi_names);
}

/* ---- Lookup in a module ---- */

static Ref ref_decl(SdkDeclId id) { return (Ref){ REF_DECL, id, NULL }; }
static Ref ref_kind(RefKind k) { return (Ref){ k, 0, NULL }; }
static Ref ref_error(const char *why) { return (Ref){ REF_ERROR, 0, why }; }

/* The first usable one; of several, one written in `prefer`; the Swift part of a module hides its header. */
static SdkDeclId pick(const Resolver *r, SdkDeclId first, SdkModuleId prefer) {
    SdkDeclId best = first;
    int best_rank = -1;
    for (SdkDeclId i = first; i; i = r->next_type[i]) {
        const SdkBuildDecl *d = &r->b->decls[i];
        int rank = (prefer && d->module == prefer ? 4 : 0) + (d->flags & SDK_DECL_UNAVAILABLE ? 0 : 2) + !d->from_clang_text;
        if (rank > best_rank) { best = i; best_rank = rank; }
    }
    return best;
}

static SdkDeclId own_type(const Resolver *r, uint32_t owner, uint32_t name, SdkModuleId prefer) {
    uint32_t first = 0;
    return name && num_get(&r->types, key2(owner, name), &first) ? pick(r, first, prefer) : SDK_NONE;
}

/* Does the declaration of module `a` hide that of module `b`? */
static bool hides(const Resolver *r, SdkModuleId a, SdkModuleId b) {
    if (b == r->swift) return a != b;
    return module_exports(r, a, b) && !module_exports(r, b, a);
}

/* Two headers can declare the same C type. */
static bool same_entity(Resolver *r, SdkDeclId a, SdkDeclId b) {
    const SdkForeign *x = r->b->decls[a].foreign, *y = r->b->decls[b].foreign;
    if (x && y && x->c_name && y->c_name && *x->c_name && !strcmp(x->c_name, y->c_name)) return true;
    return ref_nominal(r, ref_decl(a)) == ref_nominal(r, ref_decl(b));
}

/* Top-level types of the modules in `row`. */
static SdkDeclId visible_type(Resolver *r, const uint32_t *row, uint32_t name, bool *ambiguous) {
    uint32_t i = 0;
    SdkDeclId best = SDK_NONE;
    if (!name || !num_get(&r->top, key2(1, name), &i)) return SDK_NONE;
    for (; i; i = r->next_top[i]) {
        const SdkBuildDecl *d = &r->b->decls[i];
        if (!bit(row, d->module) || (d->flags & SDK_DECL_UNAVAILABLE && best)) continue;
        if (!best || r->b->decls[best].flags & SDK_DECL_UNAVAILABLE || hides(r, d->module, r->b->decls[best].module) ||
            (d->module == r->b->decls[best].module && !d->from_clang_text && r->b->decls[best].from_clang_text)) {
            best = i;
            *ambiguous = false;
        } else if (d->module != r->b->decls[best].module && !hides(r, r->b->decls[best].module, d->module)) {
            *ambiguous = !same_entity(r, i, best);
        }
    }
    return best;
}

/* A cross-import overlay declares types that clients name through the module it extends. */
static SdkDeclId overlay_type(Resolver *r, SdkModuleId module, uint32_t name) {
    uint32_t i = 0;
    if (!name || !num_get(&r->top, key2(1, name), &i)) return SDK_NONE;
    const char *m = r->b->modules[module].info.name;
    for (; i; i = r->next_top[i]) {
        const SdkBuildModule *o = &r->b->modules[r->b->decls[i].module];
        if ((o->overlay_a && !strcmp(o->overlay_a, m)) || (o->overlay_b && !strcmp(o->overlay_b, m))) return i;
    }
    return SDK_NONE;
}

/* `Swift.Task`: these belong to the standard library for whoever names them. */
static SdkDeclId standard_type(Resolver *r, uint32_t name) {
    static const char *const parts[] = { "_Concurrency", "_StringProcessing" };
    SdkDeclId id = SDK_NONE;
    for (int i = 0; i < 2 && !id; i++) {
        SdkModuleId m = find_module(r, sv_from_cstr(parts[i]));
        if (m) id = own_type(r, TOP | m, name, m);
    }
    return id;
}

/* C has one space of names. Trees of headers use C names for classes that a header only declares forward,
 * and no module for types of headers that they include. */
static SdkDeclId c_type(Resolver *r, StrView text) {
    uint32_t id = SDK_NONE, name = name_id(r, text), i = 0;
    if (sdk_map_get(&r->c_names, text, &id) || sdk_map_get(&r->c_protocols, text, &id)) return id;
    if (!name || !num_get(&r->top, key2(1, name), &i)) return SDK_NONE;
    for (; i; i = r->next_top[i]) {
        if (!r->b->decls[i].from_clang_text) continue;
        if (id && !same_entity(r, id, i)) return SDK_NONE;
        if (!id) id = i;
    }
    return id;
}

static Ref qualified(Resolver *r, SdkModuleId module, StrView text) {
    uint32_t name = name_id(r, text), id = own_type(r, TOP | module, name, module);
    bool ambiguous = false;
    if (!id) id = visible_type(r, r->exported + (size_t)module * r->words, name, &ambiguous);
    if (id) return ambiguous ? ref_error("several modules it re-exports have this type") : ref_decl(id);
    uint32_t former = name_id(r, sv_from_cstr(r->b->modules[module].info.name));
    if (name && former && num_get(&r->moved, key2(MOVED | former, name), &id)) return ref_decl(id);
    id = overlay_type(r, module, name);
    if (!id && module == r->swift) id = standard_type(r, name);
    if (!id && r->b->modules[module].info.flags & SDK_MOD_CLANG) id = c_type(r, text);
    return id ? ref_decl(id) : ref_error("the module has no such type");
}

SdkDeclId module_type(Resolver *r, const char *module, const char *name) {
    SdkModuleId m = find_module(r, sv_from_cstr(module));
    if (!m) return SDK_NONE;
    Ref ref = qualified(r, m, sv_from_cstr(name));
    return ref.kind == REF_DECL ? ref.id : SDK_NONE;
}

static Ref module_ref(Resolver *r, StrView name) {
    if (sv_eq_cstr(name, "Builtin")) return ref_kind(REF_BUILTIN);
    SdkModuleId m = find_module(r, name);
    return m ? (Ref){ REF_MODULE, m, NULL } : ref_error("no such module");
}

/* ---- Lookup in a type ---- */

static SdkDeclId inherited_type(Resolver *r, SdkDeclId nominal, uint32_t name) {
    IdList todo = { 0 };
    SdkDeclId found = SDK_NONE, associated = SDK_NONE;
    uint32_t now = ++r->stamp_now;
    sdk_build_push(&todo.items, &todo.count, &todo.cap, nominal);
    r->stamp[nominal] = now;
    for (uint32_t i = 0; i < todo.count && !found; i++) {
        SdkDeclId id = own_type(r, todo.items[i], name, SDK_NONE);
        if (id && r->b->decls[id].kind != DECL_ASSOCIATEDTYPE) found = id;
        else if (id && !associated) associated = id;
        const IdList *up = decl_supers(r, todo.items[i]);
        for (uint32_t k = 0; k < up->count; k++) {
            if (r->stamp[up->items[k]] == now) continue;
            r->stamp[up->items[k]] = now;
            sdk_build_push(&todo.items, &todo.count, &todo.cap, up->items[k]);
        }
    }
    free(todo.items);
    if (r->b->decls[nominal].kind == DECL_PROTOCOL && associated) return associated;
    return found ? found : associated;
}

static SdkDeclId member_type(Resolver *r, SdkDeclId nominal, uint32_t name, SdkModuleId prefer) {
    if (!name) return SDK_NONE;
    SdkDeclId id = own_type(r, nominal, name, prefer);
    if (id || r->binding) return id;
    if (num_get(&r->member_cache, key2(nominal, name), &id)) return id;
    uint32_t busy = r->busy;
    id = inherited_type(r, nominal, name);
    if (id || !busy) num_put(&r->member_cache, key2(nominal, name), id);
    return id;
}

/* ---- Lookup from a place ---- */

static bool has_param(const AstGenericClause *g, StrView name) {
    for (uint32_t i = 0; g && i < g->param_count; i++)
        if (sv_eq(g->params[i].name.name, name)) return true;
    return false;
}

static const AstGenericClause *decl_generics(const SdkBuildDecl *d) {
    if (!d->ast) return NULL;
    if (d->kind == DECL_PROTOCOL) return NULL;          /* primary associated types, not parameters */
    if (decl_is_nominal(d->kind)) return &d->ast->as.type_decl.generics;
    if (d->kind == DECL_TYPEALIAS) return &d->ast->as.alias_decl.generics;
    return NULL;
}

/* Parameters of a type and of the types around it. */
static bool nominal_has_param(const Resolver *r, SdkDeclId n, StrView name) {
    for (; n; n = r->b->decls[n].nominal)
        if (has_param(decl_generics(&r->b->decls[n]), name)) return true;
    return false;
}

static SdkDeclId type_around(const Resolver *r, SdkDeclId parent) {
    const SdkBuildDecl *p = &r->b->decls[parent];
    return parent && p->kind == DECL_EXTENSION ? p->nominal : parent;
}

/* `extension P where Self: Q` sees the members of Q too. */
static SdkDeclId self_bound_type(Resolver *r, SdkDeclId parent, uint32_t name) {
    const SdkBuildDecl *d = &r->b->decls[parent];
    if (d->kind != DECL_EXTENSION || !d->ast || r->binding) return SDK_NONE;
    const AstWhereClause *w = &d->ast->as.type_decl.where_clause;
    SdkDeclId found = SDK_NONE;
    ConstraintList list = { 0 };
    Ctx c = { d->module, d->parent, NULL };
    for (uint32_t i = 0; i < w->req_count; i++)
        if (w->reqs[i].lhs->kind == TYPE_SELF) expand_constraint(r, &c, w->reqs[i].rhs, false, 0, &list);
    for (uint32_t i = 0; i < list.count && !found; i++)
        if (!list.items[i].suppressed) found = member_type(r, list.items[i].decl, name, SDK_NONE);
    free(list.items);
    return found;
}

static Ref self_member(Resolver *r, const Ctx *c, StrView text) {
    SdkDeclId n = type_around(r, c->parent);
    if (!n) return ref_error("Self outside of a type");
    uint32_t name = name_id(r, text);
    SdkDeclId id = member_type(r, n, name, SDK_NONE);
    if (!id) id = self_bound_type(r, c->parent, name);
    if (!id) return ref_error("Self has no such member type");
    return r->b->decls[id].kind == DECL_ASSOCIATEDTYPE ? ref_kind(REF_DEPENDENT) : ref_decl(id);
}

static bool stmts_declare(const Scope *s, StrView name) {
    for (uint32_t i = 0; i < s->stmt_count; i++) {
        if (s->stmts[i]->kind != STMT_DECL) continue;
        const AstDecl *d = s->stmts[i]->as.decl;
        if (decl_is_nominal(d->kind) && sv_eq(d->as.type_decl.name.name, name)) return true;
        if (d->kind == DECL_TYPEALIAS && sv_eq(d->as.alias_decl.name.name, name)) return true;
    }
    return false;
}

static bool local_declares(const AstDecl *t, StrView name) {
    if (!t) return false;
    for (uint32_t i = 0; i < t->as.type_decl.member_count; i++) {
        const AstDecl *d = t->as.type_decl.members[i];
        if (decl_is_nominal(d->kind) && sv_eq(d->as.type_decl.name.name, name)) return true;
        if (decl_is_type(d->kind) && !decl_is_nominal(d->kind) && sv_eq(d->as.alias_decl.name.name, name)) return true;
    }
    return false;
}

static bool in_header(const Resolver *r, SdkModuleId m, StrView name) {
    const SdkBuildModule *bm = &r->b->modules[m];
    uintptr_t p = (uintptr_t)name.ptr, a = (uintptr_t)bm->text.ptr;
    return bm->info.flags & SDK_MOD_CLANG && (!bm->text.len || p < a || p >= a + bm->text.len);
}

static Ref lookup(Resolver *r, const Ctx *c, StrView text) {
    for (const Scope *s = c->scope; s; s = s->up) {
        if (has_param(s->generics, text)) return ref_kind(REF_PARAM);
        if (stmts_declare(s, text) || local_declares(s->local, text)) return ref_kind(REF_LOCAL);
    }
    uint32_t name = name_id(r, text);
    for (SdkDeclId p = c->parent; p; p = r->b->decls[p].parent) {
        SdkDeclId n = type_around(r, p);
        if (!n) continue;
        if (nominal_has_param(r, n, text)) return ref_kind(REF_PARAM);
        SdkDeclId id = member_type(r, n, name, SDK_NONE);
        if (!id) id = self_bound_type(r, p, name);
        if (id) return ref_decl(id);
    }
    SdkDeclId id = own_type(r, TOP | c->module, name, c->module);
    if (id) return ref_decl(id);
    bool ambiguous = false;
    id = visible_type(r, r->visible + (size_t)c->module * r->words, name, &ambiguous);
    if (id) return ambiguous ? ref_error("several imported modules have this type") : ref_decl(id);
    if (in_header(r, c->module, text)) id = c_type(r, text);
    if (id) return ref_decl(id);
    return ref_error("no type with this name is visible");
}

/* ---- Trees ---- */

static bool in_text(const Resolver *r, SdkModuleId m, const char *p, StrView *text) {
    const SdkBuildModule *bm = &r->b->modules[m];
    uintptr_t a = (uintptr_t)p, t = (uintptr_t)bm->text.ptr, k = (uintptr_t)bm->clang_text.ptr;
    *text = bm->text;
    if (bm->text.len && a >= t && a < t + bm->text.len) return true;
    *text = bm->clang_text;
    return bm->clang_text.len && a >= k && a < k + bm->clang_text.len;
}

/* `Name::` : the tree is the same as for `Name.`, the text is not. */
static bool is_selector(const Resolver *r, SdkModuleId m, StrView name) {
    StrView text;
    if (!in_text(r, m, name.ptr, &text)) return false;
    const char *p = name.ptr + name.len, *end = text.ptr + text.len;
    if (p < end && *p == '`') p++;
    while (p < end && (*p == ' ' || *p == '\n')) p++;
    return p + 1 < end && p[0] == ':' && p[1] == ':';
}

/* The module of `Base.Module::Name`, or SDK_NONE. */
static SdkModuleId selector_before(const Resolver *r, SdkModuleId m, StrView name) {
    StrView text;
    if (!in_text(r, m, name.ptr, &text)) return SDK_NONE;
    const char *p = name.ptr;
    if (p > text.ptr && p[-1] == '`') p--;
    if (p - text.ptr < 3 || p[-1] != ':' || p[-2] != ':') return SDK_NONE;
    const char *e = p - 2, *s = e;
    while (s > text.ptr && is_word(s[-1])) s--;
    return find_module(r, sv_make(s, (uint32_t)(e - s)));
}

SdkDeclId ref_nominal(Resolver *r, Ref ref) {
    for (int i = 0; ref.kind == REF_DECL && i < 64; i++) {
        if (r->b->decls[ref.id].kind != DECL_TYPEALIAS)
            return decl_is_nominal(r->b->decls[ref.id].kind) ? ref.id : SDK_NONE;
        ref = alias_target(r, ref.id);
    }
    return SDK_NONE;
}

static Ref member_of(Resolver *r, const Ref *base, StrView text, SdkModuleId prefer) {
    switch (base->kind) {
        case REF_MODULE: return qualified(r, base->id, text);
        case REF_PARAM: case REF_DEPENDENT: case REF_BUILTIN: case REF_LOCAL:
            return ref_kind(base->kind == REF_PARAM ? REF_DEPENDENT : base->kind);
        case REF_STRUCTURAL: return ref_error("this kind of type has no members");
        case REF_ERROR: return *base;
        case REF_DECL: break;
    }
    if (r->b->decls[base->id].kind == DECL_ASSOCIATEDTYPE) return ref_kind(REF_DEPENDENT);
    if (r->b->decls[base->id].kind == DECL_TYPEALIAS) {
        Ref target = alias_target(r, base->id);
        return member_of(r, &target, text, prefer);
    }
    SdkDeclId id = member_type(r, base->id, name_id(r, text), prefer);
    if (!id) return ref_error("the type has no such member type");
    return r->b->decls[id].kind == DECL_ASSOCIATEDTYPE ? ref_kind(REF_DEPENDENT) : ref_decl(id);
}

static bool is_number(StrView s) {
    return s.len && ((s.ptr[0] >= '0' && s.ptr[0] <= '9') || (s.ptr[0] == '-' && s.len > 1));
}

static Ref self_type(const Resolver *r, const Ctx *c) {
    SdkDeclId n = type_around(r, c->parent);
    return n && r->b->decls[n].kind != DECL_PROTOCOL ? ref_decl(n) : ref_kind(REF_DEPENDENT);
}

static Ref resolve_named(Resolver *r, const Ctx *c, const AstType *t, bool store) {
    StrView name = t->as.named.name.name;
    const AstType *base = t->as.named.base;
    if (!base) {
        if (is_number(name) || sv_eq_cstr(name, "_")) return ref_kind(REF_PARAM);
        if (sv_eq_cstr(name, "__")) return ref_kind(REF_DEPENDENT);      /* `@_opaqueReturnTypeOf("...", 0) __` */
        if (sv_eq_cstr(name, "Self") && type_around(r, c->parent)) return self_type(r, c);
        if (sv_eq_cstr(name, "class")) return ref_kind(REF_BUILTIN);
        return lookup(r, c, name);
    }
    if (base->kind == TYPE_SELF) return self_member(r, c, name);
    bool plain = base->kind == TYPE_NAMED && !base->as.named.base && !base->as.named.generic_arg_count;
    if (plain && sv_starts_with_cstr(base->as.named.name.name, "__C")) {   /* the stock name of a header type */
        const SdkDeclId id = c_type(r, name);
        return id ? ref_decl(id) : ref_error("no type of a header has this name");
    }
    if (plain && is_selector(r, c->module, base->as.named.name.name)) {
        Ref m = module_ref(r, base->as.named.name.name);
        return member_of(r, &m, name, SDK_NONE);
    }
    Ref b = resolve_type(r, c, base, false);
    Ref found = member_of(r, &b, name, selector_before(r, c->module, name));
    if (found.kind == REF_ERROR && plain) {             /* a type may have the name of a module */
        Ref m = module_ref(r, base->as.named.name.name);
        Ref other = member_of(r, &m, name, SDK_NONE);
        if (other.kind != REF_ERROR || b.kind == REF_ERROR) return other;
    }
    if (store && found.kind != REF_ERROR) resolve_type(r, c, base, true);
    return found;
}

static Ref known(SdkDeclId id) { return id ? ref_decl(id) : ref_error("the module Swift is not loaded"); }

/* What a tree names as a whole. `store`: also remember it for the named nodes on the way. */
Ref resolve_type(Resolver *r, const Ctx *c, const AstType *t, bool store) {
    switch (t->kind) {
        case TYPE_NAMED: {
            Ref ref = resolve_named(r, c, t, store);
            if (store && ref.kind == REF_DECL) sdk_build_set_type(r->b, t, ref.id);
            return ref;
        }
        case TYPE_SELF: return self_type(r, c);
        case TYPE_OPTIONAL: case TYPE_IUO: return known(r->optional);
        case TYPE_ARRAY: return known(r->array);
        case TYPE_DICT: return known(r->dictionary);
        case TYPE_INLINE_ARRAY: return known(r->inline_array);
        case TYPE_ATTRIBUTED: return resolve_type(r, c, t->as.attributed.inner, store);
        case TYPE_OPAQUE: case TYPE_EXISTENTIAL: return resolve_type(r, c, t->as.unary.inner, store);
        case TYPE_PACK_EXPANSION: case TYPE_PACK_ELEMENT: return ref_kind(REF_DEPENDENT);
        case TYPE_TUPLE: case TYPE_FUNC: case TYPE_COMPOSITION: case TYPE_METATYPE:
        case TYPE_SUPPRESSED: case TYPE_ANY: return ref_kind(REF_STRUCTURAL);
        case TYPE_ERROR: break;
    }
    return ref_error("the type did not parse");
}

Ctx decl_ctx(const Resolver *r, SdkDeclId id) {
    return (Ctx){ r->b->decls[id].module, r->b->decls[id].parent, NULL };
}

Ref alias_target(Resolver *r, SdkDeclId alias) {
    if (r->alias_state[alias] == 2) return r->alias_refs[alias];
    const SdkBuildDecl *d = &r->b->decls[alias];
    if (r->alias_state[alias] == 1) return ref_error("the typealias refers to itself");
    if (!d->ast || !d->ast->as.alias_decl.aliased_type) return ref_error("the typealias has no type");
    r->alias_state[alias] = 1;
    Scope s = { NULL, &d->ast->as.alias_decl.generics, NULL, 0, NULL };
    Ctx c = decl_ctx(r, alias);
    c.scope = &s;
    Ref ref = resolve_type(r, &c, d->ast->as.alias_decl.aliased_type, false);
    bool keep = !r->busy && !r->binding;
    r->alias_state[alias] = ref.kind != REF_ERROR || keep ? 2 : 0;
    r->alias_refs[alias] = ref;
    return ref;
}

/* ---- What a type is made of ---- */

void constraint_push(ConstraintList *l, SdkDeclId decl, bool suppressed) {
    if (l->count == l->cap) {
        l->cap = l->cap ? l->cap * 2 : 8;
        l->items = need(realloc(l->items, l->cap * sizeof(*l->items)));
    }
    l->items[l->count++] = (Constraint){ decl, suppressed };
}

/* The nominal types of a constraint or inheritance entry, through typealiases and `&`. */
void expand_constraint(Resolver *r, const Ctx *c, const AstType *t, bool suppressed, int depth, ConstraintList *out) {
    if (depth > 64) return;
    switch (t->kind) {
        case TYPE_SUPPRESSED:
            expand_constraint(r, c, t->as.unary.inner, true, depth + 1, out);
            return;
        case TYPE_OPAQUE: case TYPE_EXISTENTIAL:
            expand_constraint(r, c, t->as.unary.inner, suppressed, depth + 1, out);
            return;
        case TYPE_ATTRIBUTED:
            expand_constraint(r, c, t->as.attributed.inner, suppressed, depth + 1, out);
            return;
        case TYPE_COMPOSITION:
            for (uint32_t i = 0; i < t->as.comp.type_count; i++)
                expand_constraint(r, c, t->as.comp.types[i], suppressed, depth + 1, out);
            return;
        default: break;
    }
    Ref ref = resolve_type(r, c, t, false);
    if (ref.kind != REF_DECL) return;
    const SdkBuildDecl *d = &r->b->decls[ref.id];
    if (d->kind != DECL_TYPEALIAS) {
        if (decl_is_nominal(d->kind)) constraint_push(out, ref.id, suppressed);
        return;
    }
    if (!d->ast || !d->ast->as.alias_decl.aliased_type) return;
    Scope s = { NULL, &d->ast->as.alias_decl.generics, NULL, 0, NULL };
    Ctx ac = decl_ctx(r, ref.id);
    ac.scope = &s;
    expand_constraint(r, &ac, d->ast->as.alias_decl.aliased_type, suppressed, depth + 1, out);
}

void inherit_ctx(Resolver *r, SdkDeclId by, Scope *scope, Ctx *out) {
    const SdkBuildDecl *d = &r->b->decls[by];
    *scope = (Scope){ NULL, decl_generics(d), NULL, 0, NULL };
    *out = decl_ctx(r, by);
    out->scope = scope;
    if (d->kind == DECL_EXTENSION) out->parent = by;
}

static void add_supers(Resolver *r, SdkDeclId by, ConstraintList *list) {
    const SdkBuildDecl *d = &r->b->decls[by];
    if (!d->ast) return;
    Scope s;
    Ctx c;
    inherit_ctx(r, by, &s, &c);
    for (uint32_t i = 0; i < d->ast->as.type_decl.inherit_count; i++)
        expand_constraint(r, &c, d->ast->as.type_decl.inherits[i], false, 0, list);
    if (d->kind != DECL_PROTOCOL) return;
    const AstWhereClause *w = &d->ast->as.type_decl.where_clause;
    for (uint32_t i = 0; i < w->req_count; i++)
        if (w->reqs[i].kind == REQ_CONFORM && w->reqs[i].lhs->kind == TYPE_SELF)
            expand_constraint(r, &c, w->reqs[i].rhs, false, 0, list);
}

/* Classes and protocols that the type and its extensions state, each once. */
const IdList *decl_supers(Resolver *r, SdkDeclId n) {
    static const IdList none = { NULL, 0, 0 };
    if (r->super_state[n] == 2) return &r->supers[n];
    if (r->super_state[n] == 1 || r->binding || !decl_is_nominal(r->b->decls[n].kind)) return &none;
    r->super_state[n] = 1;
    r->busy++;
    ConstraintList list = { 0 };
    add_supers(r, n, &list);
    for (SdkDeclId e = r->first_ext[n]; e; e = r->next_ext[e]) add_supers(r, e, &list);
    IdList *out = &r->supers[n];
    for (uint32_t i = 0; i < list.count; i++) {
        AstDeclKind k = r->b->decls[list.items[i].decl].kind;
        bool wanted = k == DECL_PROTOCOL || k == DECL_CLASS || k == DECL_ACTOR;
        if (wanted && !list.items[i].suppressed && !has_id(out->items, out->count, list.items[i].decl))
            sdk_build_push(&out->items, &out->count, &out->cap, list.items[i].decl);
    }
    free(list.items);
    r->busy--;
    r->super_state[n] = 2;
    return out;
}

/* ---- Extended types ---- */

static void bind_extension(Resolver *r, SdkDeclId ext, SdkDeclId nominal) {
    SdkBuildDecl *e = &r->b->decls[ext];
    e->nominal = nominal;
    for (uint32_t i = 0; i < e->member_count; i++) set_nominal(r, e->members[i], nominal);
}

static bool try_extension(Resolver *r, SdkDeclId ext) {
    const SdkBuildDecl *e = &r->b->decls[ext];
    if (!e->ast || !e->ast->as.type_decl.ext_type) return false;
    Ctx c = { e->module, SDK_NONE, NULL };
    SdkDeclId n = ref_nominal(r, resolve_type(r, &c, e->ast->as.type_decl.ext_type, false));
    if (n) bind_extension(r, ext, n);
    return n != SDK_NONE;
}

/* A type in one extension can be extended by another: repeat while that finds more. */
static void bind_pending(Resolver *r, IdList *pending) {
    for (bool more = true; more && pending->count;) {
        uint32_t left = 0;
        for (uint32_t i = 0; i < pending->count; i++)
            if (!try_extension(r, pending->items[i])) pending->items[left++] = pending->items[i];
        more = left < pending->count;
        pending->count = left;
    }
}

static void list_extensions(Resolver *r) {
    for (uint32_t i = 1; i < r->b->decl_count; i++) {
        SdkDeclId n = r->b->decls[i].nominal;
        if (r->b->decls[i].kind != DECL_EXTENSION || !n || r->next_ext[i] || r->last_ext[n] == i) continue;
        if (r->last_ext[n]) r->next_ext[r->last_ext[n]] = i;
        else r->first_ext[n] = i;
        r->last_ext[n] = i;
    }
}

static void relist_extensions(Resolver *r) {
    size_t size = r->b->decl_count * sizeof(uint32_t);
    memset(r->first_ext, 0, size);
    memset(r->last_ext, 0, size);
    memset(r->next_ext, 0, size);
    list_extensions(r);
}

static void bind_by_usr(Resolver *r, SdkDeclId ext) {
    const SdkBuildDecl *e = &r->b->decls[ext];
    uint32_t n = SDK_NONE;
    if (e->extended_usr && sdk_map_get(&r->usrs, sv_from_cstr(e->extended_usr), &n)) {
        bind_extension(r, ext, n);
        return;
    }
    Ctx c = { e->module, SDK_NONE, NULL };
    const AstType *t = e->ast ? e->ast->as.type_decl.ext_type : NULL;
    Ref ref = t ? resolve_type(r, &c, t, false) : ref_error("no extended type");
    const char *name = e->extended_usr;
    if (!name && t && t->kind == TYPE_NAMED) name = arena_copy_sv(&r->b->arena, t->as.named.name.name).ptr;
    sdk_build_report(r->b, e->module, "extension", name, ref.why ? ref.why : "extends something without a declaration");
}

void names_bind_extensions(Resolver *r) {
    IdList pending = { 0 };
    for (uint32_t i = 1; i < r->b->decl_count; i++)
        if (r->b->decls[i].kind == DECL_EXTENSION) sdk_build_push(&pending.items, &pending.count, &pending.cap, i);
    r->binding = true;
    bind_pending(r, &pending);
    r->binding = false;
    forget_supers(r);
    relist_extensions(r);
    if (pending.count) {                                /* now also through superclasses and protocols */
        bind_pending(r, &pending);
        for (uint32_t i = 0; i < pending.count; i++) bind_by_usr(r, pending.items[i]);
        forget_supers(r);
        relist_extensions(r);
    }
    free(pending.items);
}
