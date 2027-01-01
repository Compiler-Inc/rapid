/* modulemap.c: see modulemap.h. */
#include "modulemap.h"

#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>

typedef enum { T_START, T_END, T_ID, T_STR, T_PUNCT, T_BAD } Tok;

typedef struct Parser {
    MmMap *map;
    const char *file, *p, *end;
    int line;
    Tok tok;
    StrView text;
} Parser;

void mm_init(MmMap *m, Arena *arena) {
    memset(m, 0, sizeof(*m));
    m->arena = arena;
}

static bool bad(Parser *p, const char *what) {
    if (!p->map->error[0])
        snprintf(p->map->error, sizeof(p->map->error), "%s:%d: %s near '%.*s'", p->file, p->line, what,
                 (int)(p->text.len > 60 ? 60 : p->text.len), p->text.len ? p->text.ptr : "");
    p->tok = T_BAD;
    return false;
}

static bool block_comment(Parser *p) {
    for (p->p += 2; p->p + 1 < p->end; p->p++) {
        if (p->p[0] == '*' && p->p[1] == '/') { p->p += 2; return true; }
        if (*p->p == '\n') p->line++;
    }
    return bad(p, "open comment");
}

static bool space(Parser *p) {
    while (p->p < p->end) {
        const char *q = p->p;
        bool slash = q + 1 < p->end && q[0] == '/';
        if (*q == '\n') p->line++;
        if (*q == ' ' || *q == '\t' || *q == '\n' || *q == '\r') p->p++;
        else if (slash && q[1] == '/') while (p->p < p->end && *p->p != '\n') p->p++;
        else if (slash && q[1] == '*') { if (!block_comment(p)) return false; }
        else return true;
    }
    return true;
}

static bool id_char(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
}

static void advance(Parser *p) {
    if (p->tok == T_BAD || !space(p)) return;
    const char *s = p->p;
    if (s >= p->end) { p->tok = T_END; p->text = sv_empty(); return; }
    if (*s == '"') {
        const char *e = ++s;
        while (e < p->end && *e != '"' && *e != '\n') e++;
        if (e >= p->end || *e != '"') { bad(p, "open string"); return; }
        p->tok = T_STR;
        p->text = sv_make(s, (uint32_t)(e - s));
        p->p = e + 1;
        return;
    }
    const char *e = s;
    while (e < p->end && id_char(*e)) e++;
    p->tok = e > s ? T_ID : T_PUNCT;
    if (e == s) e++;
    p->text = sv_make(s, (uint32_t)(e - s));
    p->p = e;
}

static bool is(const Parser *p, const char *word) {
    return (p->tok == T_ID || p->tok == T_PUNCT) && sv_eq_cstr(p->text, word);
}

static bool take(Parser *p, const char *word) {
    if (!is(p, word)) return false;
    advance(p);
    return true;
}

static void push(Parser *p, MmList *l, StrView s) {
    if (l->count == l->cap) {
        uint32_t cap = l->cap ? l->cap * 2 : 4;
        StrView *items = ARENA_ALLOC_N(p->map->arena, StrView, cap);
        if (l->count) memcpy(items, l->items, l->count * sizeof(*items));
        l->items = items;
        l->cap = cap;
    }
    l->items[l->count++] = s;
}

static StrView join(Parser *p, StrView a, const char *mid, StrView b) {
    size_t m = strlen(mid), n = a.len + m + b.len;
    char *s = arena_alloc(p->map->arena, n + 1, 1);
    memcpy(s, a.ptr, a.len);
    memcpy(s + a.len, mid, m);
    memcpy(s + a.len + m, b.ptr, b.len);
    s[n] = 0;
    return sv_make(s, (uint32_t)n);
}

/* A.B.C, A.* or * */
static bool module_id(Parser *p, bool wildcard, StrView *out) {
    StrView id = sv_empty();
    for (;;) {
        bool star = wildcard && is(p, "*");
        if (!star && p->tok != T_ID && p->tok != T_STR) return bad(p, "expected a module name");
        id = id.len ? join(p, id, ".", p->text) : p->text;
        advance(p);
        if (star || !take(p, ".")) break;
    }
    *out = id;
    return true;
}

static void add(MmModule **first, MmModule **last, MmModule *m) {
    if (*last) (*last)->next = m; else *first = m;
    *last = m;
}

MmModule *mm_child(const MmModule *parent, StrView name) {
    for (MmModule *c = parent->children; c; c = c->next)
        if (sv_eq(c->name, name)) return c;
    return NULL;
}

static bool attributes(Parser *p, MmModule *m) {
    while (take(p, "[")) {
        if (p->tok != T_ID) return bad(p, "expected an attribute");
        if (m && is(p, "system")) m->is_system = true;
        advance(p);
        if (!take(p, "]")) return bad(p, "expected ]");
    }
    return true;
}

static bool string(Parser *p, StrView *out) {
    if (p->tok != T_STR) return bad(p, "expected a string");
    *out = p->text;
    advance(p);
    return true;
}

static bool skip_braces(Parser *p) {
    if (!take(p, "{")) return true;
    while (p->tok != T_END && p->tok != T_BAD && !is(p, "}")) advance(p);
    return take(p, "}") || bad(p, "expected }");
}

static bool file_name(Parser *p, MmModule *m, const char *words) {
    StrView name;
    if (!string(p, &name) || !skip_braces(p)) return false;
    push(p, &m->headers, join(p, sv_from_cstr(words), " ", name));
    return true;
}

static bool header_word(Parser *p, MmModule *m, const char *words) {
    return take(p, "header") ? file_name(p, m, words) : bad(p, "expected header");
}

static bool header_decl(Parser *p, MmModule *m) {
    if (take(p, "umbrella"))
        return p->tok == T_STR ? file_name(p, m, "umbrella") : header_word(p, m, "umbrella header");
    if (take(p, "exclude")) return header_word(p, m, "exclude header");
    if (take(p, "textual")) return header_word(p, m, "textual header");
    if (take(p, "private"))
        return take(p, "textual") ? header_word(p, m, "private textual header")
                                  : header_word(p, m, "private header");
    return is(p, "header") ? header_word(p, m, "header") : bad(p, "unknown declaration");
}

static bool requires_decl(Parser *p, MmModule *m) {
    do {
        bool no = take(p, "!");
        if (p->tok != T_ID) return bad(p, "expected a feature");
        push(p, &m->requires, no ? join(p, sv_empty(), "!", p->text) : p->text);
        advance(p);
    } while (take(p, ","));
    return true;
}

static bool link_decl(Parser *p, MmModule *m) {
    StrView s;
    bool fw = take(p, "framework");
    if (!string(p, &s)) return false;
    push(p, &m->links, fw ? join(p, sv_from_cstr("framework"), " ", s) : s);
    return true;
}

static bool keyword(const Parser *p) {
    static const char *const words[] = { "config_macros", "conflict", "exclude", "explicit", "export", "export_as",
        "extern", "framework", "header", "link", "module", "private", "requires", "textual", "umbrella", "use" };
    for (size_t i = 0; i < sizeof(words) / sizeof(words[0]); i++) if (is(p, words[i])) return true;
    return false;
}

/* The list may be empty; then the next word starts another declaration. */
static bool config_macros(Parser *p) {
    if (!attributes(p, NULL)) return false;
    if (p->tok != T_ID || keyword(p)) return true;
    do {
        if (p->tok != T_ID) return bad(p, "expected a macro name");
        advance(p);
    } while (take(p, ","));
    return true;
}

static bool small_decl(Parser *p, MmModule *m) {
    StrView s;
    if (take(p, "requires")) return requires_decl(p, m);
    if (take(p, "export")) {
        if (!module_id(p, true, &s)) return false;
        push(p, &m->exports, s);
        return true;
    }
    if (take(p, "export_as")) return module_id(p, false, &m->export_as);
    if (take(p, "use")) return module_id(p, false, &s);
    if (take(p, "link")) return link_decl(p, m);
    if (take(p, "config_macros")) return config_macros(p);
    if (take(p, "conflict"))
        return module_id(p, false, &s) && (take(p, ",") || bad(p, "expected ,")) && string(p, &s);
    return header_decl(p, m);
}

static bool module_decl(Parser *p, MmModule *parent);

static bool body(Parser *p, MmModule *m) {
    if (!take(p, "{")) return bad(p, "expected {");
    while (!is(p, "}")) {
        if (p->tok == T_END || p->tok == T_BAD) return bad(p, "expected }");
        bool sub = is(p, "module") || is(p, "explicit") || is(p, "framework") || is(p, "extern");
        if (sub ? !module_decl(p, m) : !small_decl(p, m)) return false;
    }
    advance(p);
    return true;
}

static const char *beside(Parser *p, StrView name) {
    const char *slash = strrchr(p->file, '/');
    if (name.len && name.ptr[0] == '/') slash = NULL;
    StrView dir = slash ? sv_make(p->file, (uint32_t)(slash - p->file) + 1) : sv_empty();
    return join(p, dir, "", name).ptr;
}

static bool extern_decl(Parser *p) {
    StrView id, file;
    if (!take(p, "module")) return bad(p, "expected module");
    if (!module_id(p, false, &id) || !attributes(p, NULL) || !string(p, &file)) return false;
    return mm_read(p->map, beside(p, file)) || bad(p, "extern module");
}

static bool module_decl(Parser *p, MmModule *parent) {
    if (take(p, "extern")) return extern_decl(p);
    MmModule *m = ARENA_ALLOC(p->map->arena, MmModule);
    m->file = p->file;
    m->is_explicit = take(p, "explicit");
    m->framework = take(p, "framework");
    if (!take(p, "module")) return bad(p, "expected module");
    StrView id;
    if (!module_id(p, parent != NULL, &id) || !attributes(p, m)) return false;
    m->path = parent ? join(p, parent->path, ".", id) : id;
    m->name = id;
    if (parent) {
        add(&parent->children, &parent->last_child, m);
    } else if (memchr(id.ptr, '.', id.len)) {
        m->next = p->map->pending;
        p->map->pending = m;
    } else {
        add(&p->map->modules, &p->map->last, m);
    }
    return body(p, m);
}

bool mm_parse(MmMap *m, const char *path, StrView text) {
    Parser p = { .map = m, .file = path, .p = text.ptr, .end = text.ptr + text.len, .line = 1 };
    advance(&p);
    while (p.tok != T_END)
        if (p.tok == T_BAD || !module_decl(&p, NULL)) return bad(&p, "bad module map");
    return true;
}

bool mm_read(MmMap *m, const char *path) {
    char *real = realpath(path, NULL);
    if (!real) { snprintf(m->error, sizeof(m->error), "%s: not found", path); return false; }
    const char *key = arena_copy_cstr(m->arena, real);
    free(real);
    for (struct MmFile *f = m->files; f; f = f->next)
        if (strcmp(f->path, key) == 0) return true;
    struct MmFile *f = ARENA_ALLOC(m->arena, struct MmFile);
    f->path = key;
    f->next = m->files;
    m->files = f;
    FILE *in = fopen(key, "rb");
    struct stat st;
    if (!in || fstat(fileno(in), &st) != 0) {
        snprintf(m->error, sizeof(m->error), "%s: cannot be read", key);
        if (in) fclose(in);
        return false;
    }
    size_t n = (size_t)st.st_size;
    char *text = arena_alloc(m->arena, n + 1, 1);
    size_t got = fread(text, 1, n, in);
    fclose(in);
    if (got != n) { snprintf(m->error, sizeof(m->error), "%s: short read", key); return false; }
    return mm_parse(m, key, sv_make(text, (uint32_t)n));
}

static MmModule *root(const MmMap *m, StrView name) {
    for (MmModule *c = m->modules; c; c = c->next)
        if (sv_eq(c->name, name)) return c;
    return NULL;
}

static MmModule *parent_of(const MmMap *m, StrView path, StrView *rest) {
    MmModule *at = NULL;
    for (;;) {
        const char *dot = memchr(path.ptr, '.', path.len);
        if (!dot) { *rest = path; return at; }
        StrView head = sv_make(path.ptr, (uint32_t)(dot - path.ptr));
        at = at ? mm_child(at, head) : root(m, head);
        if (!at) return NULL;
        path = sv_make(dot + 1, path.len - head.len - 1);
    }
}

/* Places what it can; returns the rest. */
static MmModule *place(MmMap *m, MmModule *list, bool *moved) {
    MmModule *left = NULL, *last = NULL;
    while (list) {
        MmModule *x = list;
        list = x->next;
        x->next = NULL;
        StrView name;
        MmModule *at = parent_of(m, x->path, &name);
        if (!at) { add(&left, &last, x); continue; }
        x->name = name;
        add(&at->children, &at->last_child, x);
        *moved = true;
    }
    return left;
}

bool mm_finish(MmMap *m) {
    MmModule *list = NULL;       /* back into reading order */
    while (m->pending) {
        MmModule *x = m->pending;
        m->pending = x->next;
        x->next = list;
        list = x;
    }
    for (bool moved = true; list && moved;) {
        moved = false;
        list = place(m, list, &moved);
    }
    if (!list) return true;
    snprintf(m->error, sizeof(m->error), "%s: module %.*s has no parent", list->file,
             (int)list->path.len, list->path.ptr);
    return false;
}
