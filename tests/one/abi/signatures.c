/* Random generic declarations, compared with the stock compiler.
 *   signatures gen SEED COUNT > f.swift    then -emit-silgen and -emit-ir of f.swift, -module-name P
 *   signatures check f.sil f.ll            lowered types of the first against arguments of the second
 * Some generated lines are invalid Swift: delete the lines with errors and compile again. */
#include "fixture.h"

#include <stdarg.h>

/* ---- Declarations that generated code uses ---- */

static const char prelude[] =
    "import Foundation\n"
    "public protocol Alpha { static func read() -> Int }\n"
    "public protocol Beta { static func count() -> Int }\n"
    "public protocol Derived: Alpha {}\n"
    "public protocol Source { associatedtype Item }\n"
    "public protocol Linked { associatedtype Near: Any1<Self> }\n"
    "public protocol Bound: AnyObject {}\n"
    "@objc public protocol Oc {}\n"
    "@_marker public protocol Mark {}\n"
    "extension Int: Alpha, Beta, Source { public typealias Item = Int; public static func read() -> Int { 0 }\n"
    "  public static func count() -> Int { 0 } }\n"
    "public class Any1<T> { public init() {}; public class In<V: Beta> {} }\n"
    "extension Any1: Source { public typealias Item = T }\n"
    "public class Node<T: Alpha> {}\n"
    "public class Two<A, B: Beta> {}\n"
    "public class Kid<U: Alpha>: Any1<U> {}\n"
    "public class SNode<S: Source> where S.Item: Alpha {}\n"
    "public class ONode<T: Oc> {}\n"
    "public class VNode<let N: Int, T> {}\n"
    "public class PNode<each T> {}\n"
    "public class PMix<A: Alpha, each U: Alpha, B> {}\n"
    "public struct Cell<T> { var t: T }\n"
    "public struct Duo<A: Alpha, B> { var a: A, b: B }\n"
    "public struct CellA<T: Alpha>: Alpha { var t: T; public static func read() -> Int { 0 } }\n"
    "public struct Ref<T> { var a: Any1<T> }\n"
    "public struct PCell<each T> { var t: (repeat each T) }\n"
    "public enum Pick<T> { case one(T), two(Int) }\n";

typedef struct {
    const char *name, *generics;
    DclKind kind;
    uint32_t flags;
    char layout;            /* w: one word, c: from a header, s: of the standard library */
    const Dcl *decl;
    const GenSig *sig;
} Name;
static Name names[] = {
    {"Alpha", "", DCL_PROTOCOL, 0, 0, NULL, NULL}, {"Beta", "", DCL_PROTOCOL, 0, 0, NULL, NULL},
    {"Derived", "", DCL_PROTOCOL, 0, 0, NULL, NULL}, {"Source", "", DCL_PROTOCOL, 0, 0, NULL, NULL},
    {"Linked", "", DCL_PROTOCOL, 0, 0, NULL, NULL},
    {"Bound", "", DCL_PROTOCOL, DCL_F_CLASS_BOUND, 0, NULL, NULL},
    {"Oc", "", DCL_PROTOCOL, DCL_F_CLASS_BOUND | DCL_F_OBJC, 0, NULL, NULL},
    {"Mark", "", DCL_PROTOCOL, DCL_F_MARKER, 0, NULL, NULL},
    {"Sendable", "", DCL_PROTOCOL, DCL_F_MARKER, 's', NULL, NULL},
    {"Copyable", "", DCL_PROTOCOL, DCL_F_MARKER, 's', NULL, NULL},
    {"Escapable", "", DCL_PROTOCOL, DCL_F_MARKER, 's', NULL, NULL},
    {"Error", "", DCL_PROTOCOL, 0, 's', NULL, NULL}, {"Hashable", "", DCL_PROTOCOL, 0, 's', NULL, NULL},
    {"Item", "", DCL_ASSOC, 0, 0, NULL, NULL}, {"Near", "", DCL_ASSOC, 0, 0, NULL, NULL},
    {"Int", "", DCL_STRUCT, 0, 'w', NULL, NULL}, {"Plain", "", DCL_STRUCT, 0, 'w', NULL, NULL},
    {"Any1", "<T>", DCL_CLASS, 0, 0, NULL, NULL},
    {"Any1.In", "<T><V where V : Beta>", DCL_CLASS, 0, 0, NULL, NULL},
    {"Node", "<T where T : Alpha>", DCL_CLASS, 0, 0, NULL, NULL},
    {"Two", "<A, B where B : Beta>", DCL_CLASS, 0, 0, NULL, NULL},
    {"Kid", "<U where U : Alpha>", DCL_CLASS, 0, 0, NULL, NULL},
    {"SNode", "<S where S : Source, S.Item : Alpha>", DCL_CLASS, 0, 0, NULL, NULL},
    {"ONode", "<T where T : Oc>", DCL_CLASS, 0, 0, NULL, NULL},
    {"VNode", "<let N : Int, T>", DCL_CLASS, 0, 0, NULL, NULL},
    {"PNode", "<each T>", DCL_CLASS, 0, 0, NULL, NULL},
    {"PMix", "<A, each U, B where A : Alpha, repeat each U : Alpha>", DCL_CLASS, 0, 0, NULL, NULL},
    {"NSCache", "<K, V where K : AnyObject, V : AnyObject>", DCL_CLASS, DCL_F_OBJC, 'c', NULL, NULL},
    {"Cell", "<T>", DCL_STRUCT, 0, 0, NULL, NULL},
    {"Duo", "<A, B where A : Alpha>", DCL_STRUCT, 0, 0, NULL, NULL},
    {"CellA", "<T where T : Alpha>", DCL_STRUCT, 0, 0, NULL, NULL},
    {"Ref", "<T>", DCL_STRUCT, 0, 'w', NULL, NULL}, {"PCell", "<each T>", DCL_STRUCT, 0, 0, NULL, NULL},
    {"Pick", "<T>", DCL_ENUM, 0, 0, NULL, NULL}, {"Optional", "<T>", DCL_ENUM, 0, 's', NULL, NULL},
    {"Array", "<T>", DCL_STRUCT, 0, 's', NULL, NULL},
};
enum { NAMES = sizeof(names) / sizeof(names[0]) };

static Name *named(const char *s, size_t n) {
    for (Name *p = names; p < names + NAMES; ++p)
        if (strlen(p->name) == n && !strncmp(p->name, s, n)) return p;
    return NULL;
}
static Name *name_of(const Dcl *d) {
    for (Name *p = names; p < names + NAMES; ++p) if (p->decl == d) return p;
    fputs("a declaration without a name\n", stderr);
    exit(1);
}

/* ---- Generator ---- */

static uint64_t state;
static uint32_t rnd(uint32_t n) {
    state ^= state << 13;
    state ^= state >> 7;
    state ^= state << 17;
    return (uint32_t)((state >> 20) % n);
}

typedef struct { char text[16384]; size_t used; } Text;
static void put(Text *t, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void put(Text *t, const char *fmt, ...) {
    va_list a;
    va_start(a, fmt);
    int n = vsnprintf(t->text + t->used, sizeof(t->text) - t->used, fmt, a);
    va_end(a);
    CHECK(n >= 0 && (size_t)n < sizeof(t->text) - t->used);
    t->used += (size_t)n;
}

typedef enum { ANY, ALPHA, BETA, OBJECT, OBJC, SOURCE } Need;
typedef struct { char name[8]; bool pack, value, source, linked, used; } Generic;
typedef struct { Generic all[12]; uint32_t count; } Scope;

static Generic *pick(Scope *s, bool pack, bool value) {
    if (!s->count) return NULL;
    for (uint32_t tries = 0; tries < 8; ++tries) {
        Generic *g = &s->all[rnd(s->count)];
        if (g->pack == pack && g->value == value) return g;
    }
    return NULL;
}

static void type(Text *t, Scope *s, uint32_t depth, Need need);

static void pattern(Text *t, Scope *s, uint32_t depth, Need need) {
    Generic *g = pick(s, true, false);
    if (!g) { type(t, s, depth, need); return; }
    put(t, "repeat ");
    uint32_t k = rnd(10);
    Generic *h = pick(s, true, false);
    if (g->source && k < 4) put(t, "(each %s).Item", g->name);
    else if (need == ANY && k == 5) put(t, "Any1<each %s>", g->name);
    else if (need == ANY && k == 6) put(t, "(each %s, each %s)", g->name, h ? h->name : g->name);
    else put(t, "each %s", g->name);
}

static void elements(Text *t, Scope *s, uint32_t depth, Need need) {
    uint32_t n = rnd(4) ? 1 : rnd(4);
    for (uint32_t i = 0; i < n; ++i) {
        if (i) put(t, ", ");
        if (rnd(4)) pattern(t, s, depth, need);
        else type(t, s, depth, need);
    }
}

static void type(Text *t, Scope *s, uint32_t depth, Need need) {
    Generic *g = pick(s, false, false);
    if (g && (depth > 3 || rnd(5) < 2)) {
        if (need != SOURCE && need != OBJECT && g->source && !rnd(3)) put(t, "%s.Item", g->name);
        else if ((need == ANY || need == OBJECT) && g->linked && !rnd(2)) put(t, "%s.Near", g->name);
        else put(t, "%s", g->name);
        return;
    }
    ++depth;
    if (need == ALPHA) {
        if (depth > 3 || rnd(2)) { put(t, "Int"); return; }
        put(t, "CellA<"); type(t, s, depth, ALPHA); put(t, ">");
        return;
    }
    if (need == BETA) { put(t, "Int"); return; }
    if (need == OBJC) { put(t, "%s", g ? g->name : "Int"); return; }
    if (need == SOURCE || need == OBJECT) { put(t, "Any1<"); type(t, s, depth, ANY); put(t, ">"); return; }
    if (depth > 4) { put(t, "Int"); return; }
    switch (rnd(26)) {
    case 0: put(t, "Int"); break;
    case 1: case 2: put(t, "Any1<"); type(t, s, depth, ANY); put(t, ">"); break;
    case 3: case 4: put(t, "Node<"); type(t, s, depth, ALPHA); put(t, ">"); break;
    case 5: case 6: put(t, "Two<"); type(t, s, depth, ANY); put(t, ", "); type(t, s, depth, BETA); put(t, ">"); break;
    case 7: put(t, "Kid<"); type(t, s, depth, ALPHA); put(t, ">"); break;
    case 8: put(t, "SNode<"); type(t, s, depth, SOURCE); put(t, ">"); break;
    case 9: put(t, "ONode<"); type(t, s, depth, OBJC); put(t, ">"); break;
    case 10: {
        Generic *n = pick(s, false, true);
        put(t, "VNode<%s, ", n ? n->name : "4"); type(t, s, depth, ANY); put(t, ">");
        break;
    }
    case 11: case 12: put(t, "PNode<"); elements(t, s, depth, ANY); put(t, ">"); break;
    case 13:
        put(t, "PMix<"); type(t, s, depth, ALPHA); put(t, ", "); elements(t, s, depth, ALPHA);
        put(t, ", "); type(t, s, depth, ANY); put(t, ">");
        break;
    case 14:
        put(t, "NSCache<"); type(t, s, depth, OBJECT); put(t, ", "); type(t, s, depth, OBJECT); put(t, ">");
        break;
    case 15: put(t, "Cell<"); type(t, s, depth, ANY); put(t, ">"); break;
    case 16: put(t, "Duo<"); type(t, s, depth, ALPHA); put(t, ", "); type(t, s, depth, ANY); put(t, ">"); break;
    case 17: put(t, "Pick<"); type(t, s, depth, ANY); put(t, ">"); break;
    case 18: put(t, "("); type(t, s, depth, ANY); put(t, ", "); type(t, s, depth, ANY); put(t, ")"); break;
    case 19: put(t, "["); type(t, s, depth, ANY); put(t, "]"); break;
    case 20: put(t, "Any1<"); type(t, s, depth, ANY); put(t, ">.In<"); type(t, s, depth, BETA); put(t, ">"); break;
    case 21: put(t, "("); type(t, s, depth, ANY); put(t, ").Type"); break;
    case 22: put(t, "("); type(t, s, depth, ANY); put(t, ")?"); break;
    case 23: put(t, "(("); type(t, s, depth, ANY); put(t, ") -> Int)"); break;
    case 24: put(t, "PCell<"); elements(t, s, depth, ANY); put(t, ">"); break;
    default: put(t, "Ref<"); type(t, s, depth, ANY); put(t, ">"); break;
    }
}

/* New generic parameters. Constraints go to `where`. */
static void generics(Text *t, Text *where, Scope *s, uint32_t n, char letter) {
    if (!n) return;
    uint32_t first = s->count;
    put(t, "<");
    for (uint32_t i = 0; i < n; ++i) {
        Generic *g = &s->all[s->count++];
        *g = (Generic){.pack = !rnd(5), .used = false};
        g->value = !g->pack && !rnd(12);
        snprintf(g->name, sizeof(g->name), "%c%u", letter, i);
        put(t, "%s%s%s%s", i ? ", " : "", g->pack ? "each " : g->value ? "let " : "", g->name, g->value ? ": Int" : "");
        if (g->value) continue;
        static const char *const plain[] = {"Alpha", "Beta", "Derived", "Mark", "Error", "Hashable", "Sendable",
                                            "Bound", "AnyObject", "Oc", "Alpha & Beta", "Beta & Error & Alpha"};
        g->source = !rnd(4);
        g->linked = !g->pack && !g->source && !rnd(8);
        const char *lead = g->pack ? "repeat each " : "";
        if (g->source) put(where, ", %s%s: Source", lead, g->name);
        if (g->linked) put(where, ", %s: Linked", g->name);
        if (!rnd(2)) put(where, ", %s%s: %s", lead, g->name, plain[rnd(12)]);
        else if (!g->source && !g->linked && !rnd(4)) {
            static const char *const super[] = {"Any1<", "Node<", "Kid<", "Two<Int, ", "PNode<"};
            uint32_t k = rnd(5);
            put(where, ", %s%s: %s", lead, g->name, super[k]);
            type(where, s, 2, k == 0 || k == 4 ? ANY : k == 3 ? BETA : ALPHA);
            put(where, ">");
        }
        if (g->source && !g->pack && !rnd(2)) {
            Generic *h = pick(s, false, false);
            put(where, ", %s.Item", g->name);
            uint32_t k = rnd(6);
            if (k < 2) put(where, ": %s", k ? "Alpha" : "Beta & Alpha");
            else if (k == 2 && h && h != g) put(where, " == %s", h->name);
            else if (k == 3 && h && h != g && h->source) put(where, " == %s.Item", h->name);
            else { put(where, " == "); type(where, s, 2, ANY); }
        }
    }
    put(t, ">");
    CHECK(s->count > first);
}

static void parameters(Text *t, Scope *s, uint32_t first) {
    uint32_t n = rnd(4) + (s->count == first), k = 0;
    size_t start = t->used;
    put(t, "(");
    for (; k < n; ++k) {
        static const char *const own[] = {"", "", "", "", "", "inout ", "consuming ", "borrowing "};
        put(t, "%sp%u: ", k ? ", " : "", k);
        if (!rnd(8)) { pattern(t, s, 0, ANY); continue; }
        put(t, "%s", own[rnd(8)]);
        type(t, s, 0, ANY);
        if (!rnd(6)) put(t, ".Type");
    }
    /* What nothing mentions has to be said once. */
    for (uint32_t i = first; i < s->count; ++i) {
        const Generic *g = &s->all[i];
        if (strstr(t->text + start, g->name) && rnd(4)) continue;
        put(t, "%sq%u: ", k++ ? ", " : "", i);
        if (g->value) put(t, "VNode<%s, Int>%s", g->name, rnd(2) ? "" : "?");
        else if (g->pack) put(t, rnd(3) ? "repeat each %s" : "repeat (each %s).Type", g->name);
        else put(t, rnd(3) ? "%s" : "%s.Type", g->name);
    }
    put(t, ")");
    if (!rnd(10)) put(t, " async");
    if (!rnd(10)) put(t, " throws");
}

static void finish(Text *out, const Text *where) {
    if (where->used) put(out, " where %s", where->text + 2);
}

/* An extension names the parameters of its type as the declaration does. */
static uint32_t extension(Text *out, Scope *s, Text *where, bool conforming) {
    static const char *const open[] = {"Any1", "Node", "Two", "Kid", "PNode", "PMix", "VNode", "Cell", "Duo", "CellA",
                                       "PCell", "Pick", "Ref", "Any1.In", "Source", "Linked", "Bound"};
    static const char *const params[] = {"T", "T", "A B", "U", "*T", "A *U B", "#N T", "T", "A B", "T", "*T", "T",
                                         "T", "T V", "Self", "Self", "Self"};
    uint32_t k = rnd(conforming ? 14 : 17);
    for (const char *p = params[k]; *p; ) {
        Generic *g = &s->all[s->count++];
        *g = (Generic){.pack = *p == '*', .value = *p == '#', .used = true};
        if (*p == '*' || *p == '#') ++p;
        size_t n = strcspn(p, " ");
        memcpy(g->name, p, n);
        p += n + (p[n] == ' ');
        g->source = !strcmp(open[k], "Source");
        g->linked = !strcmp(open[k], "Linked");
        if (!g->value && !g->source && !g->linked && !rnd(conforming ? 2 : 4)) {
            static const char *const more[] = {"Beta", "Derived", "Error", "Oc", "Beta & Hashable", "Source"};
            uint32_t m = rnd(6);
            put(where, ", %s%s: %s", g->pack ? "repeat each " : "", g->name, more[m]);
            g->source |= m == 5;
        } else if (!g->value && !g->pack && !g->source && !g->linked && conforming && !rnd(6)) {
            put(where, ", %s == ", g->name);
            type(where, &(Scope){.count = 0}, 1, ANY);
        }
    }
    if (k >= 14 && !rnd(3)) put(where, ", Self: %s", rnd(2) ? "Any1<Int>" : "Beta");
    put(out, "extension %s", open[k]);
    return k;
}

static void one(uint32_t id) {
    Text out = {.used = 0}, where = {.used = 0}, outer = {.used = 0};
    Scope s = {.count = 0};
    uint32_t kind = rnd(10);
    if (kind < 4) {
        put(&out, "public func f%u", id);
        generics(&out, &where, &s, 1 + rnd(4), 'G');
        parameters(&out, &s, 0);
        finish(&out, &where);
        put(&out, " { fatalError() }");
    } else if (kind < 7) {
        extension(&out, &s, &outer, false);
        uint32_t first = s.count;
        Text member = {.used = 0};
        static const char *const form[] = {"", "", "static ", "mutating ", "final "};
        put(&member, "public %sfunc m%u", form[rnd(5)], id);
        generics(&member, &where, &s, rnd(3), 'M');
        /* A parameter of the type may be fixed to one that has those of the method in it. */
        if (s.count > first && !rnd(3) && !s.all[0].value && !s.all[0].pack) {
            if (rnd(2) || strcmp(s.all[0].name, "Self")) put(&where, ", %s == ", s.all[0].name);
            else put(&where, ", Self: Any1<");
            bool super = where.text[where.used - 1] == '<';
            Scope inner = {.count = 0};
            for (uint32_t i = first; i < s.count; ++i) inner.all[inner.count++] = s.all[i];
            type(&where, &inner, 1, ANY);
            if (super) put(&where, ">");
        }
        parameters(&member, &s, first);
        finish(&member, &where);
        finish(&out, &outer);
        put(&out, " { %s { fatalError() } }", member.text);
    } else {
        /* A protocol and a type that conforms, conditionally perhaps. */
        Text req = {.used = 0};
        Scope own = {.count = 0};
        static const char *const form[] = {"", "", "static ", "mutating "};
        const char *how = form[rnd(4)];
        put(&req, "func r%u", id);
        generics(&req, &where, &own, rnd(3), 'R');
        parameters(&req, &own, 0);
        finish(&req, &where);
        put(&out, "public protocol Q%u%s { %s%s }; ", id, rnd(4) ? "" : ": AnyObject", how, req.text);
        if (!rnd(3)) {
            put(&out, "extension Q%u { public %s%s { fatalError() } }; ", id, how, req.text);
            extension(&out, &s, &outer, true);
            put(&out, ": Q%u", id);
            finish(&out, &outer);
            put(&out, " {}");
        } else {
            extension(&out, &s, &outer, true);
            put(&out, ": Q%u", id);
            finish(&out, &outer);
            put(&out, " { public %s%s { fatalError() } }", how, req.text);
        }
    }
    puts(out.text);
}

/* ---- Reader of lowered function types ---- */

typedef struct { const char *name; size_t length; const Ty *type; } Bound;
typedef struct {
    OneCx *cx;
    const char *p, *why;
    Bound bound[24];
    uint32_t bound_count;
} Reader;

static const Ty *read_type(Reader *r);

static void *bad(Reader *r, const char *why) {
    if (!r->why) r->why = why;
    return NULL;
}
static bool eat(Reader *r, const char *word) {
    while (*r->p == ' ') ++r->p;
    size_t n = strlen(word);
    if (strncmp(r->p, word, n)) return false;
    r->p += n;
    return true;
}
static size_t word(const char *p) {
    size_t n = 0;
    while ((p[n] >= 'a' && p[n] <= 'z') || (p[n] >= 'A' && p[n] <= 'Z') || (p[n] >= '0' && p[n] <= '9') ||
           p[n] == '_' || (unsigned char)p[n] >= 0x80) ++n;
    return n;
}

static const Ty *opaque(Reader *r, const char *start) {
    char text[1024];
    size_t n = (size_t)(r->p - start);
    if (n >= sizeof(text)) return bad(r, "long type");
    memcpy(text, start, n);
    text[n] = '\0';
    return fx_opaque(r->cx, text);
}

/* Everything up to the end of an argument, unread. */
static const Ty *unread(Reader *r, const char *start) {
    int depth = 0;
    for (; *r->p; ++r->p) {
        if (strchr("(<{[", *r->p)) ++depth;
        else if (*r->p == '>' && r->p[-1] == '-') continue;
        else if (strchr(")>}]", *r->p) && depth-- == 0) break;
        else if (*r->p == ',' && !depth) break;
    }
    return opaque(r, start);
}

typedef struct { const Ty *items[24]; uint32_t count; } List;
static bool list(Reader *r, List *l, const char *end) {
    l->count = 0;
    while (!eat(r, end)) {
        if (l->count && !eat(r, ",")) return bad(r, "list") != NULL;
        if (l->count == 24 || !(l->items[l->count++] = read_type(r))) return bad(r, "element") != NULL;
    }
    return true;
}

/* The arguments of all contexts, those for a pack parameter gathered in a pack. */
static const Ty *nominal(Reader *r, const Name *n, const List *flat) {
    uint32_t want = n->sig ? n->sig->param_count : 0, at = 0;
    const Ty *args[24];
    for (uint32_t i = 0; i < want; ++i) {
        if (!n->sig->params[i].is_pack) { if (at < flat->count) args[i] = flat->items[at]; ++at; continue; }
        if (flat->count + 1 < want) return bad(r, "too few arguments");
        uint32_t size = flat->count + 1 - want;
        args[i] = ty_pack(r->cx, flat->items + at, size);
        at += size;
    }
    if (at != flat->count) return bad(r, "wrong number of arguments");
    return ty_nominal(r->cx, n->decl, args, want);
}

static const Ty *postfix(Reader *r, const Ty *t, const char *start) {
    while (t) {
        if (*r->p == '?') { ++r->p; t = ty_nominal(r->cx, named("Optional", 8)->decl, &t, 1); continue; }
        if (!strncmp(r->p, ".Type", 5) && !word(r->p + 5)) { r->p += 5; t = ty_metatype(r->cx, t); continue; }
        if (*r->p != '.') break;
        size_t n = word(r->p + 1);
        Name *member = named(r->p + 1, n);
        if (!member || member->kind != DCL_ASSOC) return bad(r, "member");
        r->p += 1 + n;
        t = ty_assoc(r->cx, t, member->decl, NULL);
    }
    (void)start;
    return t;
}

static const Ty *read_type(Reader *r) {
    static const struct { const char *text; TyMetaRep rep; } metas[] = {
        {"@thick ", TY_META_THICK}, {"@thin ", TY_META_THIN}, {"@objc_metatype ", TY_META_OBJC}};
    for (unsigned i = 0; i < 3; ++i) {
        if (!eat(r, metas[i].text)) continue;
        const Ty *t = read_type(r);
        if (!ty_is(t, TY_METATYPE)) return bad(r, "metatype");
        return ty_metatype_as(r->cx, t, metas[i].rep);
    }
    if (eat(r, "repeat ")) {
        const Ty *t = read_type(r);
        return t ? ty_pack_expansion(r->cx, t) : NULL;
    }
    bool dynamic = eat(r, "@dynamic_self ");
    while (*r->p == ' ') ++r->p;
    const char *start = r->p;
    List l;
    if (eat(r, "Pack{")) return list(r, &l, "}") ? ty_pack(r->cx, l.items, l.count) : NULL;
    if (!strncmp(r->p, "any ", 4) || !strncmp(r->p, "some ", 5) || *r->p == '@') return unread(r, start);
    if (eat(r, "(")) {
        if (!list(r, &l, ")")) return NULL;
        if (!strncmp(r->p, " -> ", 4)) return unread(r, start);
        if (l.count == 1 && l.items[0]->kind != TY_PACK_EXPANSION) return postfix(r, l.items[0], start);
        TyElem elems[24] = {{.type = NULL}};
        for (uint32_t i = 0; i < l.count; ++i) elems[i].type = l.items[i];
        return postfix(r, ty_tuple(r->cx, elems, l.count), start);
    }
    if (*r->p == '-' || (*r->p >= '0' && *r->p <= '9')) return ty_integer(r->cx, strtoll(r->p, (char **)&r->p, 10));
    eat(r, "each ");
    size_t n = word(r->p);
    for (uint32_t i = r->bound_count; i-- > 0;) {
        if (r->bound[i].length != n || strncmp(r->bound[i].name, r->p, n)) continue;
        r->p += n;
        return postfix(r, r->bound[i].type, start);
    }
    Name *d = named(r->p, n);
    if (!d || d->kind == DCL_PROTOCOL || d->kind == DCL_ASSOC) return bad(r, "unknown name");
    r->p += n;
    l.count = 0;
    if (*r->p == '<') { ++r->p; if (!list(r, &l, ">")) return NULL; }
    if (!strncmp(r->p, ".In<", 4)) {
        List in;
        r->p += 4;
        d = named("Any1.In", 7);
        if (!list(r, &in, ">") || in.count != 1 || l.count != 1) return bad(r, "nested type");
        l.items[l.count++] = in.items[0];
    }
    const Ty *t = nominal(r, d, &l);
    if (t && dynamic) t = ty_dynamic_self(r->cx, t);
    return postfix(r, t, start);
}

/* Parameters before members, then by base, name and protocol. */
static int order(const Ty *a, const Ty *b) {
    if (a == b) return 0;
    if (a->kind != b->kind) return a->kind == TY_PARAM ? -1 : 1;
    if (a->kind == TY_PARAM) {
        if (a->as.param.depth != b->as.param.depth) return a->as.param.depth < b->as.param.depth ? -1 : 1;
        return a->as.param.index < b->as.param.index ? -1 : 1;
    }
    int base = order(a->as.assoc.base, b->as.assoc.base);
    return base ? base : strcmp(name_of(a->as.assoc.assoc)->name, name_of(b->as.assoc.assoc)->name);
}
static bool param_like(const Ty *t) {
    while (ty_is(t, TY_ASSOC)) t = t->as.assoc.base;
    return ty_is(t, TY_PARAM);
}
static int by_order(const void *x, const void *y) {
    const GenReq *a = x, *b = y;
    if (a->kind != b->kind) return a->kind < b->kind ? -1 : 1;
    int c = order(a->subject, b->subject);
    if (c || a->kind != GEN_CONFORMS) return c;
    const Name *p = name_of(a->proto), *q = name_of(b->proto);
    if (p->layout != q->layout) return p->layout == 's' ? 1 : -1;      /* the test module comes before Swift */
    return strcmp(p->name, q->name);
}

/* All depths. A clause per depth repeats the requirements that its parameters complete. */
static const GenSig *read_generics(Reader *r) {
    GenParam params[24] = {{.is_pack = false}};
    GenReq reqs[64] = {{.kind = GEN_CONFORMS}};
    uint32_t depths[8] = {0};
    GenSig g = {.params = params, .reqs = reqs, .depth_counts = depths};
    while (eat(r, "<")) {
        uint32_t d = g.depth_count++;
        CHECK(d < 8);
        do {
            bool pack = eat(r, "each "), value = !pack && eat(r, "let ");
            while (*r->p == ' ') ++r->p;
            size_t n = word(r->p);
            CHECK(g.param_count < 24);
            params[g.param_count++] = (GenParam){.is_pack = pack, .is_value = value};
            r->bound[r->bound_count++] = (Bound){r->p, n, ty_param(r->cx, d, depths[d]++, pack)};
            r->p += n;
            if (value && !eat(r, ": Int")) return bad(r, "value parameter");
        } while (eat(r, ","));
        if (eat(r, "where ")) do {
            CHECK(g.req_count < 64);
            GenReq *q = &reqs[g.req_count];
            const Ty *a = read_type(r);
            if (!a) return NULL;
            if (eat(r, "==")) {
                const Ty *b = read_type(r);
                if (!b) return NULL;
                bool swap = !param_like(a) || (param_like(b) && order(a, b) < 0);
                *q = (GenReq){.kind = GEN_SAME_TYPE, .subject = swap ? b : a, .type = swap ? a : b};
                ++g.req_count;
                continue;
            }
            if (!eat(r, ":")) return bad(r, "requirement");
            while (*r->p == ' ') ++r->p;
            if (word(r->p) == 3 && eat(r, "Any")) {
                /* (repeat (each A, each B)) : Any */
                if (!ty_is(a, TY_TUPLE) || !ty_is(a->as.tuple.elems[0].type, TY_PACK_EXPANSION) ||
                    !ty_is(a->as.tuple.elems[0].type->as.inner, TY_TUPLE)) return bad(r, "shape");
                const Ty *pair = a->as.tuple.elems[0].type->as.inner;
                *q = (GenReq){.kind = GEN_SAME_SHAPE, .subject = pair->as.tuple.elems[0].type,
                              .type = pair->as.tuple.elems[1].type};
                ++g.req_count;
                continue;
            }
            if (ty_is(a, TY_PACK_EXPANSION)) a = a->as.inner;
            if (eat(r, "~")) { r->p += word(r->p); continue; }
            size_t n = word(r->p);
            const Name *d2 = named(r->p, n);
            if (n == 9 && !strncmp(r->p, "AnyObject", 9)) {
                r->p += n;
                *q = (GenReq){.kind = GEN_ANY_OBJECT, .subject = a};
            } else if (d2 && d2->kind == DCL_PROTOCOL) {
                r->p += n;
                *q = (GenReq){.kind = GEN_CONFORMS, .subject = a, .proto = d2->decl};
                ++g.conf_count;
            } else {
                const Ty *b = read_type(r);
                if (!b) return NULL;
                *q = (GenReq){.kind = GEN_SUPERCLASS, .subject = a, .type = b};
            }
            ++g.req_count;
        } while (eat(r, ","));
        if (!eat(r, ">")) return bad(r, "end of parameters");
    }
    if (!g.param_count) return NULL;
    qsort(reqs, g.req_count, sizeof(reqs[0]), by_order);
    return fx_gen(r->cx, &g);
}

static bool read_slot(Reader *r, IrSlotTy *slot, IrConv plain) {
    static const struct { const char *text; IrConv conv; } convs[] = {
        {"@in_guaranteed ", IR_INDIRECT_IN_GUARANTEED}, {"@in ", IR_INDIRECT_IN}, {"@inout ", IR_INDIRECT_INOUT},
        {"@guaranteed ", IR_IN_GUARANTEED}, {"@owned ", IR_IN_OWNED}, {"@pack_guaranteed ", IR_PACK_GUARANTEED},
        {"@pack_owned ", IR_PACK_OWNED}, {"@pack_inout ", IR_PACK_INOUT}, {"@out ", IR_INDIRECT_OUT}};
    *slot = (IrSlotTy){.conv = plain};
    for (unsigned i = 0; i < sizeof(convs) / sizeof(convs[0]); ++i)
        if (eat(r, convs[i].text)) { slot->conv = convs[i].conv; break; }
    while (*r->p == ' ') ++r->p;
    if (*r->p == '@' && strncmp(r->p, "@thi", 4) && strncmp(r->p, "@dyn", 4) && strncmp(r->p, "@obj", 4))
        return bad(r, "convention") != NULL;
    if (!(slot->ty = read_type(r))) return false;
    if (ir_conv_is_addr(slot->conv) || !ty_is(slot->ty, TY_NOMINAL)) return true;
    /* Directly passed structs and enums: only those of one word are modelled. */
    const Name *n = name_of(slot->ty->as.nominal.decl);
    if (n->kind == DCL_CLASS || n->layout == 'w') return true;
    const Ty *of = slot->ty->as.nominal.args[0];
    bool object = ty_is(of, TY_NOMINAL) && of->as.nominal.decl->kind == DCL_CLASS;
    if (strcmp(n->name, "Array") && (strcmp(n->name, "Optional") || !object)) return bad(r, "layout") != NULL;
    fx_one_word(slot->ty);
    return true;
}

static const IrSig *read_sig(Reader *r) {
    IrSig sig = {.rep = IR_REP_THIN};
    if (eat(r, "@convention(method)")) sig.rep = IR_REP_METHOD;
    else if (eat(r, "@convention(witness_method: ")) {
        /* The protocol is the one of the line. */
        size_t n = word(r->p);
        if (r->p[n] != ')') return bad(r, "witness");
        r->p += n + 1;
        sig.rep = IR_REP_WITNESS;
        sig.witness_proto = named("Bound", 5)->decl;
    } else if (!eat(r, "@convention(thin)")) return bad(r, "representation");
    sig.async = eat(r, "@async");
    sig.generics = read_generics(r);
    if (r->why) return NULL;
    IrSlotTy params[32];
    if (!eat(r, "(")) return bad(r, "parameters");
    while (!eat(r, ")")) {
        if (sig.param_count && !eat(r, ",")) return bad(r, "parameters");
        if (sig.param_count == 32 || !read_slot(r, &params[sig.param_count++], IR_IN_TRIVIAL)) return bad(r, "parameter");
    }
    if (!eat(r, "-> ")) return bad(r, "result");
    /* Direct results take part in nothing here: all generated functions return nothing. */
    sig.params = params;
    return fx_sig(r->cx, &sig);
}

/* ---- Comparison ---- */

static void print(Text *t, const Reader *r, const Ty *ty) {
    if (ty_is(ty, TY_ASSOC)) {
        const Ty *base = ty->as.assoc.base;
        bool pack = ty_is(base, TY_PARAM) && base->as.param.is_pack;
        if (pack) put(t, "(");
        print(t, r, base);
        put(t, "%s.%s", pack ? ")" : "", name_of(ty->as.assoc.assoc)->name);
        return;
    }
    for (uint32_t i = 0; i < r->bound_count; ++i) {
        if (r->bound[i].type != ty) continue;
        put(t, "%s%.*s", ty->as.param.is_pack ? "each " : "", (int)r->bound[i].length, r->bound[i].name);
        return;
    }
    if (ty_is(ty, TY_NOMINAL)) put(t, "%s<", name_of(ty->as.nominal.decl)->name);
    else put(t, "?");
}

/* What the words of a nominal type's metadata are, said a second time and simply. */
typedef struct { AbiArgKind kind; const Ty *type; const Dcl *proto; } Word;
static const Ty *unpack(const Ty *t) {
    if (!ty_is(t, TY_PACK)) return t;
    if (t->as.pack.count != 1 || t->as.pack.elems[0]->kind != TY_PACK_EXPANSION) return NULL;
    return t->as.pack.elems[0]->as.inner;
}
static uint32_t words_of(OneCx *cx, const Ty *t, const GenSig *in, Word *out) {
    const Substs *subs = ty_nominal_substs(cx, t, in);
    CHECK(subs);
    const GenSig *g = subs->sig;
    uint32_t n = 0, c = 0;
    for (uint32_t i = 0; i < g->param_count; ++i)
        if (g->params[i].is_pack) out[n++] = (Word){ABI_ARG_PACK_LENGTH, unpack(subs->types[i]), NULL};
    for (uint32_t i = 0; i < g->param_count; ++i)
        out[n++] = (Word){g->params[i].is_pack ? ABI_ARG_METADATA_PACK : g->params[i].is_value ?
                          ABI_ARG_GENERIC_VALUE : ABI_ARG_METADATA, unpack(subs->types[i]), NULL};
    for (uint32_t i = 0; i < g->req_count; ++i) {
        const GenReq *q = &g->reqs[i];
        if (q->kind != GEN_CONFORMS) continue;
        const Conf *conf = subs->confs[c++];
        if (q->proto->flags & (DCL_F_MARKER | DCL_F_OBJC)) continue;
        out[n++] = (Word){(q->subject->flags & TY_HAS_PACK) ? ABI_ARG_WITNESS_PACK : ABI_ARG_WITNESS,
                          unpack(conf->type), q->proto};
    }
    CHECK(n < 16);
    return n;
}

static const Ty *instance(const Ty *t) {
    if (ty_is(t, TY_METATYPE)) t = t->as.inner;
    return ty_is(t, TY_SELF) ? t->as.inner : t;
}
static const Ty *shape_of(const GenSig *g, const Ty *t) {
    while (ty_is(t, TY_ASSOC)) t = t->as.assoc.base;
    for (bool again = true; again;) {
        again = false;
        for (uint32_t i = 0; i < g->req_count; ++i) {
            const GenReq *q = &g->reqs[i];
            if (q->kind != GEN_SAME_SHAPE || (q->subject != t && q->type != t)) continue;
            const Ty *other = q->subject == t ? q->type : q->subject;
            if (order(other, t) < 0) { t = other; again = true; }
        }
    }
    return t;
}

/* Follows a recipe and returns why it does not lead to its key. */
static const char *follow(OneCx *cx, const AbiCall *c, const AbiGeneric *key) {
    const GenSig *in = c->sig->generics;
    if (key->arg >= c->arg_count) return "no argument";
    const AbiArg *arg = &c->args[key->arg];
    if (!key->step_count) return arg->kind == key->kind || arg->kind == ABI_ARG_SELF_METADATA ||
                                 arg->kind == ABI_ARG_SELF_WITNESS ? NULL : "wrong argument";
    if (key->steps[0].kind == ABI_STEP_COND_CONF)
        return arg->kind == ABI_ARG_SELF_WITNESS && key->step_count == 1 ? NULL : "wrong table";
    const Ty *t;
    if (arg->kind == ABI_ARG_SELF_METADATA) t = instance(c->sig->params[c->sig->param_count - 1].ty);
    else if (arg->kind == ABI_ARG_VALUE) t = instance(c->sig->params[arg->index].ty);
    else return "wrong source";
    if (key->of_instance != (arg->kind == ABI_ARG_VALUE && !ty_is(c->sig->params[arg->index].ty, TY_METATYPE)))
        return "instance or metadata";
    for (uint32_t i = 0; i < key->step_count; ++i) {
        const AbiStep *s = &key->steps[i];
        if (param_like(t)) t = ty_superclass(cx, t, in);
        if (!ty_is(t, TY_NOMINAL) || t->as.nominal.decl != s->owner) return "wrong owner";
        Word words[16];
        uint32_t n = words_of(cx, t, in, words);
        if (s->index >= n) return "index";
        const Word *w = &words[s->index];
        if (i + 1 < key->step_count) {
            if (w->kind != ABI_ARG_METADATA || s->kind != ABI_STEP_TYPE_ARG) return "step";
            t = w->type;
        } else if (w->kind != key->kind || w->proto != key->proto || !w->type ||
                   (key->kind == ABI_ARG_PACK_LENGTH ? shape_of(in, w->type) : w->type) != key->type) return "wrong word";
    }
    return NULL;
}

typedef struct { const char *symbol, *args; } Definition;
static int by_symbol(const void *a, const void *b) {
    const Definition *x = a, *y = b;
    size_t m = strcspn(x->symbol, "\""), n = strcspn(y->symbol, "\"");
    int c = strncmp(x->symbol, y->symbol, m < n ? m : n);
    return c ? c : (m > n) - (m < n);
}

/* "ptr name, i64, ..." without the arguments that have a register of their own. */
static bool stock_args(const char *p, Text *out) {
    CHECK(*p == '(');
    ++p;
    while (*p && *p != ')') {
        const char *start = p;
        int depth = 0;
        bool quote = false;
        for (; *p && (depth || quote || (*p != ',' && *p != ')')); ++p) {
            if (*p == '"') quote = !quote;
            if (quote) continue;
            depth += (*p == '(') - (*p == ')');
        }
        size_t n = (size_t)(p - start);
        char arg[2048];
        if (n >= sizeof(arg)) return false;
        memcpy(arg, start, n);
        arg[n] = '\0';
        while (*p == ',' || *p == ' ') ++p;
        if (strstr(arg, "swiftself") || strstr(arg, " sret(") || strstr(arg, "swiftasync") || strstr(arg, "swifterror"))
            continue;
        const char *name = strstr(arg, " %");
        put(out, "%.*s", (int)strcspn(arg, " "), arg);
        if (name && (name[2] < '0' || name[2] > '9')) {
            put(out, " ");
            for (const char *q = name + 2; *q; ++q) {
                unsigned byte;
                if (*q == '"') continue;
                if (*q == '\\' && sscanf(q + 1, "%2X", &byte) == 1) { put(out, "%c", (int)byte); q += 2; }
                else put(out, "%c", *q);
                /* A bound type is spelled with aliases there: its declaration is enough. */
                if (*q == '<') break;
            }
        }
        put(out, ", ");
    }
    return true;
}

static void our_args(const Reader *r, const AbiCall *c, Text *out) {
    for (uint32_t i = 0; i < c->arg_count; ++i) {
        const AbiArg *a = &c->args[i];
        if (!a->count) continue;
        if (a->spots[0].where == ABI_X && a->spots[0].reg > 7) continue;
        const AbiGeneric *key = a->index < c->generic_count ? &c->generics[a->index] : NULL;
        switch (a->kind) {
        case ABI_ARG_VALUE:
            put(out, "%s", ty_is(a->type, TY_NOMINAL) && (a->type->as.nominal.decl->kind == DCL_ENUM ||
                (a->type->as.nominal.decl->kind == DCL_STRUCT && !a->type->as.nominal.arg_count)) ? "i64" : "ptr");
            break;
        case ABI_ARG_ADDRESS: put(out, "ptr"); break;
        case ABI_ARG_PACK_LENGTH: put(out, "i64"); break;
        case ABI_ARG_GENERIC_VALUE: put(out, "i64 "); print(out, r, key->type); break;
        case ABI_ARG_METADATA: case ABI_ARG_METADATA_PACK: put(out, "ptr "); print(out, r, key->type); break;
        case ABI_ARG_WITNESS: case ABI_ARG_WITNESS_PACK:
            put(out, "ptr "); print(out, r, key->type); put(out, ".%s", name_of(key->proto)->name); break;
        case ABI_ARG_SELF_WITNESS: put(out, "ptr SelfWitnessTable"); break;
        case ABI_ARG_SELF_METADATA:
            put(out, "ptr ");
            if (c->sig->rep == IR_REP_WITNESS) put(out, "Self");
            else print(out, r, a->type);
            break;
        default: put(out, "?%d", (int)a->kind); break;
        }
        put(out, ", ");
    }
}

static char *whole(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) { perror(path); exit(2); }
    CHECK(!fseek(f, 0, SEEK_END));
    long n = ftell(f);
    rewind(f);
    char *text = malloc((size_t)n + 1);
    CHECK(n >= 0 && text && fread(text, 1, (size_t)n, f) == (size_t)n);
    text[n] = '\0';
    fclose(f);
    return text;
}

static void declare(OneCx *cx) {
    for (Name *n = names; n < names + NAMES; ++n) {
        uint32_t flags = n->flags;
        n->decl = fx_decl(cx, n->kind, n->name, flags, NULL);
        if (n->layout == 'w') fx_word(n->decl);
        if (n->layout == 'c') fx_foreign(n->decl);
    }
    for (Name *n = names; n < names + NAMES; ++n) {
        Reader r = {.cx = cx, .p = n->generics};
        n->sig = read_generics(&r);
        CHECK(!r.why);
        fx_generics(n->decl, n->sig);
    }
    const Ty *t = ty_param(cx, 0, 0, false);
    fx_witness(named("Any1", 4)->decl, named("Item", 4)->decl, t);
    const Ty *integer = ty_nominal(cx, named("Int", 3)->decl, NULL, 0);
    fx_witness(named("Int", 3)->decl, named("Item", 4)->decl, integer);
    fx_bound(named("Near", 4)->decl, ty_nominal(cx, named("Any1", 4)->decl, &t, 1));
}

static int check(OneCx *cx, const char *lowered, const char *ir) {
    declare(cx);
    char *text = whole(ir);
    ONE_VEC(Definition) defs = {0};
    for (char *p = text; (p = strstr(p, "\ndefine ")); ++p) {
        char *end = strchr(p + 1, '\n'), *name = strstr(p, "@\"");
        if (!end) break;
        if (!name || name > end) continue;
        const char *args = strchr(name + 2, '"');
        if (args && args < end) *ONE_PUSH(cx->module->arena, &defs) = (Definition){name + 2, args + 1};
        p = end - 1;
    }
    if (defs.count) qsort(defs.items, defs.count, sizeof(Definition), by_symbol);

    uint32_t compared = 0, wrong = 0, unread_count = 0, absent = 0;
    char *sil = whole(lowered);
    for (char *line = strtok(sil, "\n"); line; line = strtok(NULL, "\n")) {
        if (strncmp(line, "sil ", 4) || !strstr(line, " {")) continue;
        char *name = strstr(line, " @$s"), *type_at = strstr(line, " : $");
        if (!name || !type_at) continue;
        *type_at = '\0';
        name += 2;
        char *key = one_alloc(cx->scratch, strlen(name) + 2);
        memcpy(key, name, strlen(name));
        key[strlen(name)] = '"';
        const Definition *d = bsearch(&(Definition){key, NULL}, defs.items, defs.count, sizeof(Definition), by_symbol);
        Reader r = {.cx = cx, .p = type_at + 4};
        const IrSig *sig = read_sig(&r);
        if (!sig) { ++unread_count; if (getenv("VERBOSE")) printf("unread (%s): %s\n", r.why, type_at + 4); continue; }
        if (!sig->generics && sig->rep != IR_REP_WITNESS) continue;
        if (!d) { ++absent; continue; }
        ++compared;
        const AbiCall *c = abi_call(cx, sig);
        Text stock = {.used = 0}, ours = {.used = 0};
        CHECK(stock_args(d->args, &stock));
        if (c) our_args(&r, c, &ours);
        else put(&ours, "refused");
        const char *why = c && !strcmp(stock.text, ours.text) ? NULL : "arguments";
        for (uint32_t i = 0; c && !why && i < c->generic_count; ++i) why = follow(cx, c, &c->generics[i]);
        if (why && ++wrong <= 40) printf("%s: %s\n  %s\n  stock %s\n  ours  %s\n", why, name, type_at + 4, stock.text, ours.text);
        arena_reset(cx->scratch);
    }
    printf("signatures: %u compared, %u different, %u unread, %u absent\n", compared, wrong, unread_count, absent);
    free(sil);
    free(text);
    return wrong || !compared;
}

int main(int argc, char **argv) {
    if (argc == 4 && !strcmp(argv[1], "gen")) {
        state = strtoull(argv[2], NULL, 10) * UINT64_C(0x9e3779b97f4a7c15) + 1;
        fputs(prelude, stdout);
        uint32_t n = (uint32_t)strtoul(argv[3], NULL, 10);
        for (uint32_t i = 0; i < n; ++i) one(i);
        return 0;
    }
    if (argc != 4 || strcmp(argv[1], "check")) {
        fputs("usage: signatures gen SEED COUNT | signatures check file.sil file.ll\n", stderr);
        return 2;
    }
    Arena module, file, scratch;
    arena_init(&module, 1 << 20);
    arena_init(&file, 65536);
    arena_init(&scratch, 65536);
    OneModule m = {.arena = &module};
    OneCx cx = {.module = &m, .arena = &file, .scratch = &scratch};
    int result = check(&cx, argv[2], argv[3]);
    arena_free(&scratch);
    arena_free(&file);
    arena_free(&module);
    return result;
}
