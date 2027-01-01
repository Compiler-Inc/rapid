/*
 * tt_compare.c: the first difference between two typed trees in the text form of tt.h.
 *
 *   tt_compare [--first] [--loc] [--ignore KEY] ... A.tt B.tt
 *
 * Bodies and globals are paired by name, not by place. For every pair that differs it prints the outermost, leftmost
 * difference, with the way to it from the body; --first stops after one pair. What does not count:
 *   - `decls`, `opaque` and `types`, which describe the declarations, the order of attributes and white space;
 *   - loc=, unless --loc is given, and every attribute named by --ignore;
 *   - how holes, opened types, jump targets and local names that occur twice are numbered. Two trees that number them in
 *     another way are equal, and two that connect them in another way are not.
 * A body that one side has refused cannot be compared. It is counted, never called equal.
 * Exit status: 0 equal, 1 different or not comparable, 2 a file cannot be read.
 */
#include "one.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void die(const char *file, uint32_t line, const char *what) {
    fflush(stdout);
    if (line) fprintf(stderr, "tt_compare: %s:%u: %s\n", file, line, what);
    else fprintf(stderr, "tt_compare: %s: %s\n", what, file);
    exit(2);
}

/* ---- Names to values ---- */

typedef struct Slot { StrView key; void *value; } Slot;
typedef struct Map { Arena *arena; Slot *slots; uint32_t cap, count; } Map;

static Slot *slot_of(Slot *slots, uint32_t cap, StrView key) {
    uint32_t h = 2166136261u;
    for (uint32_t i = 0; i < key.len; i++) h = (h ^ (unsigned char)key.ptr[i]) * 16777619u;
    for (h &= cap - 1; slots[h].key.ptr && !sv_eq(slots[h].key, key);) h = (h + 1) & (cap - 1);
    return &slots[h];
}

/* The place for the value of `key`, NULL in it if the key is new. Valid until the next call. */
static void **map_at(Map *m, StrView key) {
    if (m->count * 2 >= m->cap) {
        uint32_t cap = m->cap ? m->cap * 2 : 64;
        Slot *slots = ONE_NEW_N(m->arena, Slot, cap);
        for (uint32_t i = 0; i < m->cap; i++)
            if (m->slots[i].key.ptr) *slot_of(slots, cap, m->slots[i].key) = m->slots[i];
        m->slots = slots;
        m->cap = cap;
    }
    Slot *s = slot_of(m->slots, m->cap, key);
    if (!s->key.ptr) {
        s->key = key;
        m->count++;
    }
    return &s->value;
}

/* ---- Reading ---- */

typedef enum NodeKind { WORD, STRING, REF, LIST, GROUP } NodeKind;

typedef struct Node Node;
struct Node {
    NodeKind kind;
    StrView key;            /* of `key=value`, or empty */
    StrView text;           /* WORD, STRING, REF; the head of a LIST. As written, with its escapes */
    StrView overload;       /* REF: what stands in #".." */
    uint32_t line, col;
    Node **kids;
    uint32_t kid_count;
    uint32_t place;         /* among its siblings */
};
typedef ONE_VEC(Node *) NodeVec;

typedef struct Reader { Arena *arena; const char *file, *p, *line_start; uint32_t line; } Reader;

static void bad(const Reader *r, const char *what) { die(r->file, r->line, what); }

static void newline(Reader *r) {
    r->line++;
    r->line_start = r->p + 1;
}

static void skip_space(Reader *r) {
    for (;; r->p++) {
        if (r->p[0] == '/' && r->p[1] == '/') r->p += strcspn(r->p, "\n");
        if (*r->p == '\n') newline(r);
        else if (*r->p != ' ' && *r->p != '\t' && *r->p != '\r') return;
    }
}

static bool is_word_char(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || (c && strchr("_:.,?", c));
}

static StrView read_word(Reader *r) {
    const char *from = r->p;
    while (is_word_char(*r->p)) r->p++;
    return sv_make(from, (uint32_t)(r->p - from));
}

/* After the opening quote; to behind the closing one. */
static StrView read_string(Reader *r) {
    const char *from = r->p;
    for (; *r->p != '"'; r->p++) {
        if (!*r->p) bad(r, "a string does not end");
        if (*r->p == '\n') newline(r);
        if (*r->p == '\\' && r->p[1]) r->p++;
    }
    return sv_make(from, (uint32_t)(r->p++ - from));
}

static Node *read_node(Reader *r);

static void read_kids(Reader *r, Node *n, char close) {
    NodeVec kids = {0};
    for (skip_space(r); *r->p != close; skip_space(r)) {
        if (!*r->p) bad(r, close == ')' ? "the file ends inside ( )" : "the file ends inside { }");
        Node *k = read_node(r);
        k->place = kids.count;
        *ONE_PUSH(r->arena, &kids) = k;
    }
    r->p++;
    n->kids = kids.items;
    n->kid_count = kids.count;
}

static Node *read_node(Reader *r) {
    Node *n = ONE_NEW(r->arena, Node);
    n->line = r->line;
    n->col = (uint32_t)(r->p - r->line_start) + 1;
    StrView word = read_word(r);
    if (word.len && *r->p == '=') {
        n->key = word;
        r->p++;
        skip_space(r);
        word = read_word(r);
    }
    n->text = word;
    if (word.len) return n;
    switch (*r->p ? *r->p++ : 0) {
    case '(':
        n->kind = LIST;
        skip_space(r);
        n->text = read_word(r);
        if (!n->text.len) bad(r, "a word has to follow (");
        read_kids(r, n, ')');
        break;
    case '{':
        n->kind = GROUP;
        read_kids(r, n, '}');
        break;
    case '"':
        n->kind = STRING;
        n->text = read_string(r);
        break;
    case '@':
        n->kind = REF;
        if (*r->p++ != '"') bad(r, "a name in quotes has to follow @");
        n->text = read_string(r);
        if (r->p[0] != '#' || r->p[1] != '"') break;
        r->p += 2;
        n->overload = read_string(r);
        break;
    default: bad(r, "this is no node");
    }
    return n;
}

/* ---- Source in `decls { }`: only its end matters ---- */

static void skip_source(Reader *r, char close);

/* A `/` begins a pattern only where a value can stand and no space follows it, as in the language itself. */
static bool starts_regex(const Reader *r, const char *from) {
    const char *before = r->p;
    if (strchr(" \t\n/*=", r->p[1])) return false;
    while (before > from && strchr(" \t\n", before[-1])) before--;
    if (before > from && !strchr("=(,:[{;!&|?", before[-1])) return false;
    for (const char *p = r->p + 1; *p && *p != '\n'; p++) {
        if (*p == '\\' && p[1]) p++;
        else if (*p == '/') return true;
    }
    return false;
}

static void skip_regex(Reader *r) {
    for (r->p++; *r->p != '/'; r->p++)
        if (*r->p == '\\') r->p++;
    r->p++;
}

/* `#/ .. /#`, which may go over several lines. */
static void skip_long_regex(Reader *r, size_t hashes) {
    for (r->p += hashes + 1; *r->p; r->p++) {
        if (*r->p == '/' && strspn(r->p + 1, "#") >= hashes) { r->p += hashes + 1; return; }
        if (*r->p == '\n') newline(r);
        if (*r->p == '\\' && r->p[1] && r->p[1] != '\n') r->p++;
    }
    bad(r, "a pattern in the declarations does not end");
}

/* At the opening quote or the # in front of it. A # that starts no string is passed over. */
static void skip_literal(Reader *r) {
    size_t hashes = strspn(r->p, "#");
    if (hashes && r->p[hashes] == '/') { skip_long_regex(r, hashes); return; }
    if (r->p[hashes] != '"') { r->p += hashes; return; }
    r->p += hashes;
    size_t quotes = strncmp(r->p, "\"\"\"", 3) == 0 ? 3 : 1;
    for (r->p += quotes; *r->p; ) {
        if (strncmp(r->p, "\"\"\"", quotes) == 0 && strspn(r->p + quotes, "#") >= hashes) { r->p += quotes + hashes; return; }
        if (*r->p == '\n') newline(r);
        if (*r->p++ != '\\' || strspn(r->p, "#") < hashes) continue;
        r->p += hashes;
        if (*r->p == '(') r->p++, skip_source(r, ')');
        else if (*r->p && *r->p != '\n') r->p++;
    }
    bad(r, "a string in the declarations does not end");
}

static void skip_comment(Reader *r) {
    uint32_t depth = 0;
    do {
        if (!*r->p) bad(r, "a comment does not end");
        if (r->p[0] == '/' && r->p[1] == '*') depth++, r->p += 2;
        else if (r->p[0] == '*' && r->p[1] == '/') depth--, r->p += 2;
        else {
            if (*r->p == '\n') newline(r);
            r->p++;
        }
    } while (depth);
}

/* From behind an opening bracket to behind the one that closes it. */
static void skip_source(Reader *r, char close) {
    const char open = close == ')' ? '(' : '{', *from = r->p;
    for (uint32_t depth = 1; depth;) {
        char c = *r->p;
        if (!c) bad(r, "the declarations do not end");
        if (c == '"' || c == '#') { skip_literal(r); continue; }
        if (c == '/' && r->p[1] == '/') { r->p += strcspn(r->p, "\n"); continue; }
        if (c == '/' && r->p[1] == '*') { skip_comment(r); continue; }
        if (c == '/' && starts_regex(r, from)) { skip_regex(r); continue; }
        if (c == '\n') newline(r);
        depth += c == open;
        depth -= c == close;
        r->p++;
    }
}

/* ---- Files ---- */

typedef struct Item { StrView name; Node *node; bool refused, taken; } Item;

typedef struct File {
    Arena *arena;
    const char *path;
    ONE_VEC(Item *) items;
    Map by_name, repeats;       /* the latter: how many items have one name, if several do */
} File;

static const char *read_file(Arena *arena, const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) die(path, 0, "cannot read");
    OneText out = {arena, NULL, 0, 0};
    one_text(&out, "%s", "");
    char block[65536];
    for (size_t n; (n = fread(block, 1, sizeof block, f)) > 0;) one_text_sv(&out, sv_make(block, (uint32_t)n));
    if (ferror(f)) die(path, 0, "cannot read");
    fclose(f);
    if (strlen(out.items) != out.count) die(path, 0, "a zero byte is in");
    return out.items;
}

static const Node *kid_with_key(const Node *n, const char *key) {
    for (uint32_t i = 0; i < n->kid_count; i++)
        if (sv_eq_cstr(n->kids[i]->key, key)) return n->kids[i];
    return NULL;
}

static const Node *first_ref(const Node *n) {
    if (!n || n->kind == REF) return n;
    for (uint32_t i = 0; i < n->kid_count; i++) {
        const Node *found = first_ref(n->kids[i]);
        if (found) return found;
    }
    return NULL;
}

/* `body @"M.f()"#"() -> ()"`, `global @"M.x"`, `main`. A global without a variable gets the name it can have: its place. */
static StrView item_name(const File *f, const Node *n) {
    const Node *ref = NULL;
    if (sv_eq_cstr(n->text, "global")) {
        ref = first_ref(kid_with_key(n, "pat"));
        if (!ref) return sv_from_cstr(one_printf(f->arena, "global number %u", f->items.count));
    } else {
        for (uint32_t i = 0; i < n->kid_count && !ref; i++)
            if (n->kids[i]->kind == REF && !n->kids[i]->key.len) ref = n->kids[i];
    }
    if (!ref) return n->text;
    OneText o = {f->arena, NULL, 0, 0};
    one_text(&o, "%.*s @\"%.*s\"", (int)n->text.len, n->text.ptr, (int)ref->text.len, ref->text.ptr);
    if (ref->overload.ptr) one_text(&o, "#\"%.*s\"", (int)ref->overload.len, ref->overload.ptr);
    return sv_make(o.items, o.count);
}

/* An item is a word, attributes and a group, without brackets around them. */
static Node *read_item(Reader *r, StrView word) {
    Node *n = ONE_NEW(r->arena, Node);
    n->kind = LIST;
    n->text = word;
    n->line = r->line;
    n->col = (uint32_t)(word.ptr - r->line_start) + 1;
    NodeVec kids = {0};
    for (bool end = false; !end;) {
        skip_space(r);
        if (!*r->p) bad(r, "the file ends before the { } of an item");
        Node *k = read_node(r);
        k->place = kids.count;
        *ONE_PUSH(r->arena, &kids) = k;
        end = k->kind == GROUP && !k->key.len;
    }
    n->kids = kids.items;
    n->kid_count = kids.count;
    return n;
}

static void read_items(File *f) {
    const char *text = read_file(f->arena, f->path);
    Reader r = {f->arena, f->path, text, text, 1};
    f->by_name.arena = f->repeats.arena = f->arena;
    for (skip_space(&r); *r.p; skip_space(&r)) {
        StrView word = read_word(&r);
        if (!word.len) bad(&r, "an item has to begin with a word");
        if (sv_eq_cstr(word, "decls")) {
            skip_space(&r);
            if (*r.p++ != '{') bad(&r, "{ has to follow decls");
            skip_source(&r, '}');
            continue;
        }
        Item *x = ONE_NEW(f->arena, Item);
        x->node = read_item(&r, word);
        if (sv_eq_cstr(word, "opaque") || sv_eq_cstr(word, "types")) continue;
        const StrView name = x->name = item_name(f, x->node);
        x->refused = kid_with_key(x->node, "refused") != NULL;
        void **at = map_at(&f->by_name, x->name);
        if (*at) {
            void **times = map_at(&f->repeats, name);
            uintptr_t k = *times ? (uintptr_t)*times + 1 : 2;
            *times = (void *)k;
            x->name = sv_from_cstr(one_printf(f->arena, "%.*s number %u", (int)name.len, name.ptr, (unsigned)k));
            at = map_at(&f->by_name, x->name);
        }
        *at = x;
        *ONE_PUSH(f->arena, &f->items) = x;
    }
}

/* ---- Comparing ---- */

typedef struct Step { const Node *node; const struct Step *up; } Step;

typedef struct Diff {
    Arena *arena;
    const char *const *ignored;
    uint32_t ignored_count;
    const char *what;               /* NULL: no difference yet */
    const Node *a, *b;              /* what differs; NULL where it is missing */
    const Step *at;                 /* the node around it, in A */
    const Node *beside;             /* the same in B */
    Map to_b, to_a;                 /* of one item: which hole, name or target of the other side is the same thing */
} Diff;

/* What a kid is to its parent: `key=`, a bare word such as `lvalue`, or one of the kids that count by their order. */
static StrView role(const Node *k) { return k->key.len ? k->key : k->kind == WORD ? k->text : sv_empty(); }

static bool counts(const Diff *d, const Node *k) {
    for (uint32_t i = 0; i < d->ignored_count; i++)
        if (sv_eq_cstr(role(k), d->ignored[i])) return false;
    return true;
}

static int by_role(const void *x, const void *y) {
    const Node *a = *(const Node *const *)x, *b = *(const Node *const *)y;
    StrView ra = role(a), rb = role(b);
    int order = memcmp(ra.len ? ra.ptr : "", rb.len ? rb.ptr : "", ra.len < rb.len ? ra.len : rb.len);
    if (order) return order;
    if (ra.len != rb.len) return ra.len < rb.len ? -1 : 1;
    return a->place < b->place ? -1 : a->place > b->place;
}

static NodeVec sorted_kids(const Diff *d, const Node *n) {
    NodeVec v = {0};
    for (uint32_t i = 0; i < n->kid_count; i++)
        if (counts(d, n->kids[i])) *ONE_PUSH(d->arena, &v) = n->kids[i];
    if (v.count > 1) qsort(v.items, v.count, sizeof *v.items, by_role);
    return v;
}

static void differ(Diff *d, const char *what, const Node *a, const Node *b, const Step *at, const Node *beside) {
    if (d->what) return;
    d->what = what;
    d->a = a;
    d->b = b;
    d->at = at;
    d->beside = beside;
}

/* ---- The same thing under another number ----
 * Numbers have no meaning of their own. The first time that two of them meet they become a pair, and from then on each has
 * to meet the other one again. */

static bool same_thing(Diff *d, const char *family, StrView a, StrView b) {
    StrView ka = sv_from_cstr(one_printf(d->arena, "%s %.*s", family, (int)a.len, a.ptr));
    StrView kb = sv_from_cstr(one_printf(d->arena, "%s %.*s", family, (int)b.len, b.ptr));
    void **to_b = map_at(&d->to_b, ka), **to_a = map_at(&d->to_a, kb);
    if (!*to_b && !*to_a) {
        *to_b = (void *)(uintptr_t)kb.ptr;
        *to_a = (void *)(uintptr_t)ka.ptr;
        return true;
    }
    return *to_b && *to_a && strcmp(*to_b, kb.ptr) == 0 && strcmp(*to_a, ka.ptr) == 0;
}

/* What the number of `key=` counts, NULL if the number means itself. */
static const char *family_of(const Node *around, StrView key) {
    if (sv_eq_cstr(key, "hole") || sv_eq_cstr(key, "hole2")) return "hole";
    if (sv_eq_cstr(key, "opened")) return "opened";
    bool jumps = around && (sv_eq_cstr(around->text, "break") || sv_eq_cstr(around->text, "continue"));
    return sv_eq_cstr(key, "id") || (jumps && sv_eq_cstr(key, "to")) ? "target" : NULL;
}

/* How much of a local name `x~2` is written in the source; 0 for one of the module or a library, which has a dot. */
static uint32_t source_part(StrView name) {
    bool quoted = name.len && name.ptr[0] == '`';
    uint32_t n = 0;
    if (quoted)
        for (n = 1; n < name.len && name.ptr[n] != '`';) n++;
    while (n < name.len && name.ptr[n] != '~' && name.ptr[n] != '.') n++;
    return n < name.len && name.ptr[n] == '.' ? 0 : n;
}

static bool same_name(Diff *d, StrView a, StrView b) {
    uint32_t n = source_part(a);
    if (!n || !source_part(b)) return sv_eq(a, b);
    return sv_eq(sv_make(a.ptr, n), sv_make(b.ptr, source_part(b))) && same_thing(d, "name", a, b);
}

static uint32_t digits(StrView s, uint32_t at) {
    uint32_t n = at;
    while (n < s.len && s.ptr[n] >= '0' && s.ptr[n] <= '9') n++;
    return n - at;
}

/* Types: equal, apart from the numbers in `@opened(3, any M.P)`. */
static bool same_type(Diff *d, StrView a, StrView b) {
    static const char mark[] = "@opened(";
    enum { MARK = sizeof mark - 1 };
    uint32_t i = 0, k = 0;
    while (i < a.len && k < b.len) {
        if (a.ptr[i++] != b.ptr[k++]) return false;
        if (i < MARK || memcmp(a.ptr + i - MARK, mark, MARK) != 0) continue;
        uint32_t na = digits(a, i), nb = digits(b, k);
        if (!same_thing(d, "opened", sv_make(a.ptr + i, na), sv_make(b.ptr + k, nb))) return false;
        i += na;
        k += nb;
    }
    return i == a.len && k == b.len;
}

static bool same_text(Diff *d, const Node *a, const Node *b, const Node *around) {
    if (a->kind == WORD && family_of(around, a->key)) return same_thing(d, family_of(around, a->key), a->text, b->text);
    if (a->kind == REF && !a->overload.ptr && !b->overload.ptr) return same_name(d, a->text, b->text);
    if (a->kind == STRING && !sv_eq_cstr(a->key, "text")) return same_type(d, a->text, b->text);
    return sv_eq(a->text, b->text);
}

static const char *own_difference(Diff *d, const Node *a, const Node *b, const Node *around) {
    if (a->kind != b->kind) return "another kind of value";
    if (same_text(d, a, b, around) && sv_eq(a->overload, b->overload)) return NULL;
    if (sv_eq(a->text, b->text) && sv_eq(a->overload, b->overload)) return "the same number or name, but not of the same thing";
    return a->kind == LIST ? "another node" : "another value";
}

typedef struct Pair { const Node *a, *b; } Pair;

static int by_place(const void *x, const void *y) {
    const Pair *a = x, *b = y;
    return a->a->place < b->a->place ? -1 : a->a->place > b->a->place;
}

static void compare_kids(Diff *d, const Node *a, const Node *b, const Step *up);

/* A node itself first, then what is missing on it, then its kids from left to right: so the outermost difference wins. */
static void compare(Diff *d, const Node *a, const Node *b, const Step *up, const Node *beside) {
    const char *what = own_difference(d, a, b, up ? up->node : NULL);
    if (what) differ(d, what, a, b, up, beside);
    else if (a->kid_count || b->kid_count) compare_kids(d, a, b, up);
}

static void compare_kids(Diff *d, const Node *a, const Node *b, const Step *up) {
    Step *here = ONE_NEW(d->arena, Step);
    *here = (Step){a, up};
    NodeVec va = sorted_kids(d, a), vb = sorted_kids(d, b);
    Pair *pairs = ONE_NEW_N(d->arena, Pair, va.count + 1);
    uint32_t count = 0;
    for (uint32_t i = 0, k = 0; i < va.count || k < vb.count;) {
        const Node *x = i < va.count ? va.items[i] : NULL, *y = k < vb.count ? vb.items[k] : NULL;
        bool same = x && y && sv_eq(role(x), role(y));
        if (same) {
            pairs[count++] = (Pair){x, y};
            i++, k++;
        } else if (x && (!y || by_role(&x, &y) < 0)) {
            differ(d, "only in A", x, NULL, here, b);
            return;
        } else {
            differ(d, "only in B", NULL, y, here, b);
            return;
        }
    }
    qsort(pairs, count, sizeof *pairs, by_place);
    for (uint32_t i = 0; i < count && !d->what; i++)
        if (!pairs[i].a->kid_count || !pairs[i].b->kid_count) compare(d, pairs[i].a, pairs[i].b, here, b);
    for (uint32_t i = 0; i < count && !d->what; i++) compare(d, pairs[i].a, pairs[i].b, here, b);
}

/* ---- Showing ---- */

static void put_node(OneText *o, const Node *n, uint32_t depth) {
    if (n->key.len) one_text(o, "%.*s=", (int)n->key.len, n->key.ptr);
    int len = (int)n->text.len;
    switch (n->kind) {
    case WORD: one_text(o, "%.*s", len, n->text.ptr); return;
    case STRING: one_text(o, "\"%.*s\"", len, n->text.ptr); return;
    case REF:
        one_text(o, "@\"%.*s\"", len, n->text.ptr);
        if (n->overload.ptr) one_text(o, "#\"%.*s\"", (int)n->overload.len, n->overload.ptr);
        return;
    case LIST: one_text(o, "(%.*s", len, n->text.ptr); break;
    case GROUP: one_text(o, "{"); break;
    }
    for (uint32_t i = 0; i < n->kid_count; i++) {
        const Node *k = n->kids[i];
        if (k->kind < LIST) one_text(o, " "), put_node(o, k, depth);
        else if (depth) one_text(o, " "), put_node(o, k, depth - 1);
        else if (!i || n->kids[i - 1]->kind < LIST) one_text(o, " ..");
    }
    one_text(o, n->kind == LIST ? ")" : " }");
}

static void show_side(Arena *arena, const char *side, const File *f, const Node *n, const Node *around) {
    OneText o = {arena, NULL, 0, 0};
    if (n) put_node(&o, n, 1);
    else one_text(&o, "nothing, in "), put_node(&o, around, 0);
    if (!n) n = around;
    printf("  %s %s:%u:%u: %s\n", side, f->path, n->line, n->col, o.items);
}

/* How a node is reached from its parent: `init (call)`, `2 (let_var)`. */
static void show_way(const Step *s) {
    if (!s) return;
    show_way(s->up);
    const Node *n = s->node;
    printf("%s", s->up ? " > " : "  in ");
    if (n->key.len) printf("%.*s ", (int)n->key.len, n->key.ptr);
    else if (s->up && n->kind == LIST) {
        uint32_t number = 1;
        for (uint32_t i = 0; i < n->place; i++) number += role(s->up->node->kids[i]).len == 0;
        printf("%u ", number);
    }
    if (n->kind == LIST) printf("(%.*s)", (int)n->text.len, n->text.ptr);
    else printf("{ }");
}

typedef struct Totals { uint32_t same, different, only_a, only_b, refused; } Totals;

static bool compare_items(Diff *d, const File *fa, const File *fb, const Item *a, const Item *b, Totals *t) {
    if (a->refused || b->refused) {
        const Item *x = a->refused ? a : b;
        const Node *why = kid_with_key(x->node, "refused");
        printf("%.*s\n  not compared, refused in %s: %.*s\n", (int)a->name.len, a->name.ptr, a->refused ? "A" : "B",
               (int)why->text.len, why->text.ptr);
        t->refused++;
        return true;
    }
    d->what = NULL;
    d->to_a = d->to_b = (Map){d->arena, NULL, 0, 0};
    compare(d, a->node, b->node, NULL, NULL);
    if (!d->what) {
        t->same++;
        return true;
    }
    t->different++;
    printf("%.*s\n", (int)a->name.len, a->name.ptr);
    show_way(d->at);
    printf(": %s\n", d->what);
    show_side(d->arena, "A", fa, d->a, d->at ? d->at->node : a->node);
    show_side(d->arena, "B", fb, d->b, d->beside ? d->beside : b->node);
    return false;
}

static void only_there(const char *side, const Item *x, uint32_t *count) {
    printf("%.*s\n  only in %s\n", (int)x->name.len, x->name.ptr, side);
    ++*count;
}

static int run(int argc, char **argv) {
    Arena arena;
    arena_init(&arena, 1 << 20);
    const char **ignored = ONE_NEW_N(&arena, const char *, argc + 1);
    uint32_t ignored_count = 0;
    bool first = false, loc = false;
    int i = 1;
    for (; i < argc && strncmp(argv[i], "--", 2) == 0; i++) {
        if (strcmp(argv[i], "--first") == 0) first = true;
        else if (strcmp(argv[i], "--loc") == 0) loc = true;
        else if (strcmp(argv[i], "--ignore") == 0 && i + 1 < argc) ignored[ignored_count++] = argv[++i];
        else die(argv[i], 0, "unknown option");
    }
    if (argc - i != 2) die("tt_compare [--first] [--loc] [--ignore KEY] ... A.tt B.tt", 0, "usage");
    if (!loc) ignored[ignored_count++] = "loc";
    File a = {.arena = &arena, .path = argv[i]}, b = {.arena = &arena, .path = argv[i + 1]};
    Diff d = {.arena = &arena, .ignored = ignored, .ignored_count = ignored_count};
    read_items(&a);
    read_items(&b);
    Totals t = {0};
    bool go = true;
    for (uint32_t k = 0; k < a.items.count && go; k++) {
        const Item *x = a.items.items[k];
        Item *y = b.by_name.count ? *map_at(&b.by_name, x->name) : NULL;
        if (y) y->taken = true;
        if (y) go = compare_items(&d, &a, &b, x, y, &t) || !first;
        else only_there("A", x, &t.only_a), go = !first;
    }
    for (uint32_t k = 0; k < b.items.count && go; k++)
        if (!b.items.items[k]->taken) only_there("B", b.items.items[k], &t.only_b), go = !first;
    printf("%u equal, %u different, %u only in A, %u only in B, %u not compared%s\n", t.same, t.different, t.only_a, t.only_b,
           t.refused, go ? "" : ", the rest not looked at");
    arena_free(&arena);
    return t.different || t.only_a || t.only_b || t.refused;
}

typedef struct Start { int argc; char **argv; int status; } Start;

static void *start(void *arg) {
    Start *s = arg;
    s->status = run(s->argc, s->argv);
    return NULL;
}

/* A tree can be nested as deep as an expression is long, so the work has a large stack. */
int main(int argc, char **argv) {
    Start s = {argc, argv, 2};
    pthread_attr_t attr;
    pthread_t thread;
    if (pthread_attr_init(&attr) || pthread_attr_setstacksize(&attr, (size_t)1 << 30) || pthread_create(&thread, &attr, start, &s))
        return run(argc, argv);
    pthread_join(thread, NULL);
    pthread_attr_destroy(&attr);
    return s.status;
}
