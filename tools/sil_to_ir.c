/*
 * sil_to_ir.c: turns the textual SIL of the stock compiler into the .ir text form of one/ir.h.
 *
 *     swiftc -wmo -emit-silgen -Xllvm -sil-print-types -Xllvm -sil-print-no-uses -module-name M ... -o x.sil
 *     sil_to_ir --names tests/one/stock/ir/sdk.names [--module M] [--out-dir DIR] [--report FILE]
 *               [--canonical-of RAW.sil] x.sil ...
 *
 * Without --out-dir the text goes to standard output. `-sil-print-types` is required: a project_box, for one, needs the
 * type of its operand. Canonical SIL comes from -emit-sil -Xllvm -sil-print-canonical-module; it is printed without the
 * declarations of the module and calls itself raw, so --canonical-of names the raw SIL of the same module.
 *
 * What it does: gives every type its full name, generic parameters their (depth, index), associated types their
 * protocol; applies @substituted; drops the types of operands; numbers the values again; splits a tuple of several
 * direct results into results. Every line that is not a plain renaming has its own function below, and the table `ops`
 * says which.
 *
 * What it does not know it does not guess. A function with a construct that has no counterpart is written as a
 * declaration, and the report counts each reason by functions and by places. Whatever is left out of a converted
 * function because it has no meaning for code (lexical flags, notes for diagnostics) is counted too.
 *
 * Which instructions exist is read from ir_ops.def and builtins.def when this file is compiled: a line added there
 * makes the functions that wait for it convert.
 *
 * It ends with 0 if everything is converted, 1 if the report names a reason, 2 if nothing was done.
 *
 * The names file has one line for each type of a library, `#` starts a comment:
 *     type Swift.Int                     alias Foundation.TimeInterval = Swift.Double
 *     protocol Swift.Collection : Swift.Sequence { Index: Swift.Comparable, SubSequence }
 */
#include "one.h"

#include <ctype.h>
#include <errno.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

/* ---- Small things ---- */

typedef struct Map {              /* text -> pointer; open addressing, never shrinks */
    StrView *keys;
    void **values;
    uint32_t cap, count;
} Map;

static uint32_t map_slot(const Map *m, StrView key) {
    uint32_t h = 2166136261u;
    for (uint32_t i = 0; i < key.len; i++) h = (h ^ (unsigned char)key.ptr[i]) * 16777619u;
    uint32_t at = h & (m->cap - 1);
    while (m->keys[at].ptr && !sv_eq(m->keys[at], key)) at = (at + 1) & (m->cap - 1);
    return at;
}

static void *map_get(const Map *m, StrView key) {
    return m->cap ? m->values[map_slot(m, key)] : NULL;
}

static void map_put(Arena *a, Map *m, StrView key, void *value) {
    if (m->count * 2 >= m->cap) {
        Map bigger = {0};
        bigger.cap = m->cap ? m->cap * 2 : 64;
        bigger.keys = ONE_NEW_N(a, StrView, bigger.cap);
        bigger.values = ONE_NEW_N(a, void *, bigger.cap);
        for (uint32_t i = 0; i < m->cap; i++) {
            if (!m->keys[i].ptr) continue;
            uint32_t at = map_slot(&bigger, m->keys[i]);
            bigger.keys[at] = m->keys[i];
            bigger.values[at] = m->values[i];
        }
        bigger.count = m->count;
        *m = bigger;
    }
    uint32_t at = map_slot(m, key);
    if (!m->keys[at].ptr) m->count++;
    m->keys[at] = key;
    m->values[at] = value;
}

static StrView sv_range(const char *from, const char *to) { return sv_make(from, (uint32_t)(to - from)); }

static StrView sv_trim(StrView s) {
    while (s.len && isspace((unsigned char)s.ptr[0])) s.ptr++, s.len--;
    while (s.len && isspace((unsigned char)s.ptr[s.len - 1])) s.len--;
    return s;
}

static bool sv_ends_with(StrView s, const char *tail) {
    size_t n = strlen(tail);
    return s.len >= n && memcmp(s.ptr + s.len - n, tail, n) == 0;
}

/* Whether `word` is one of the words in `list`, which are separated by single spaces. */
static bool in_list(const char *list, StrView word) {
    for (const char *p = list; *p;) {
        const char *end = strchr(p, ' ');
        size_t n = end ? (size_t)(end - p) : strlen(p);
        if (n == word.len && memcmp(p, word.ptr, n) == 0) return true;
        p += end ? n + 1 : n;
    }
    return false;
}

static void put(OneText *t, StrView s) { one_text_sv(t, s); }
static void puts_(OneText *t, const char *s) { one_text_sv(t, sv_from_cstr(s)); }

/* ---- Counting reasons ---- */

typedef struct Count {
    StrView text;
    uint32_t places, funcs;
    uint32_t last_func;           /* so that a function counts once */
    const char *example;
} Count;
typedef struct Tally {
    ONE_VEC(Count *) items;
    Map by_text;
} Tally;

static void tally_add(Arena *a, Tally *t, StrView text, uint32_t func, const char *example) {
    Count *c = map_get(&t->by_text, text);
    if (!c) {
        c = ONE_NEW(a, Count);
        c->text = arena_copy_sv(a, text);
        c->example = example ? arena_copy_cstr(a, example) : "";
        map_put(a, &t->by_text, c->text, c);
        *ONE_PUSH(a, &t->items) = c;
    }
    c->places++;
    if (c->last_func != func) c->funcs++;
    c->last_func = func;
}

/* ---- Names of types ---- */

typedef ONE_VEC(StrView) Words;
typedef struct Assoc { StrView name; Words bounds; } Assoc;
typedef struct Proto {
    StrView full;                 /* "Swift.Sequence" */
    Words bases;       /* as written: full in the names file, short in the module */
    ONE_VEC(Assoc) assocs;
    uint32_t mark;                /* the last search that came by */
    bool declares;                /* what it found: this protocol or a base declares the name */
    bool twice;                   /* there is another one with this name inside of another type */
} Proto;
typedef struct Name {             /* a type at the top level of a module */
    StrView module, name;
    StrView alias;                /* what it stands for, or empty */
    Proto *proto;                 /* NULL: no protocol */
    bool twice;                   /* two of that name: nobody can tell which one is meant */
    bool always;                  /* seen without an import */
} Name;

/* ---- Types ----
 * Read into a small tree, because @substituted has to be applied. */

typedef struct Type Type;
typedef struct Gen Gen;

typedef struct Req { const Type *subject, *type; bool same; StrView layout; } Req;
typedef struct GenName {
    StrView name;                 /* empty for one that is only known by position */
    uint32_t depth, index;
    bool is_pack, is_value, not_copyable, not_escapable;
} GenName;
struct Gen {                      /* a generic signature, and the scope of its names */
    ONE_VEC(GenName) names;
    ONE_VEC(Req) reqs;
    uint32_t depth_count;
};

typedef struct Slot {             /* tuple element, parameter, result */
    StrView label;
    Words words;       /* conventions; `inout` and the like of a formal function */
    const Type *type;
    bool variadic;
} Slot;
typedef ONE_VEC(Slot) Slots;

typedef enum TypeKind {
    T_BAD = 0, T_NAME, T_PARAM, T_MEMBER, T_TUPLE, T_FUNC, T_META, T_ANY, T_AND, T_WORD, T_PACK, T_BOX, T_OPENED,
    T_ELEMENT, T_INT, T_NOT, T_OPAQUE
} TypeKind;

typedef struct Part { StrView name; ONE_VEC(const Type *) args; } Part;
struct Type {
    TypeKind kind;
    StrView module;               /* NAME: empty for Any, AnyObject and Builtin. OPAQUE: symbol of the owner */
    ONE_VEC(Part) parts;          /* NAME: the path */
    const Name *top;              /* NAME: the first part, if it is declared */
    Gen *gen;                     /* PARAM: where it is declared. FUNC: its own signature */
    uint32_t depth, index;        /* PARAM */
    bool is_pack;                 /* PARAM */
    StrView word;                 /* MEMBER, OPAQUE: name; META: Type or Protocol; WORD: the word; INT: digits */
    Proto **owner;                /* MEMBER: the protocol that declares it, once somebody has asked */
    const Type *inner;            /* MEMBER, META, ANY, WORD, OPENED (the existential), ELEMENT, NOT */
    ONE_VEC(const Type *) items;  /* AND, PACK */
    Slots slots;                  /* TUPLE, BOX, and the parameters of FUNC */
    Slots results;                /* FUNC: with errors and yields if lowered */
    Words words;       /* FUNC: attributes */
    const Type *thrown;           /* formal FUNC */
    bool lowered, async, throws;  /* FUNC; the last two if formal */
    uint32_t id;                  /* OPENED, ELEMENT; OPAQUE: which of several */
};

/* ---- State ---- */

typedef struct Program {          /* one run of the tool */
    Arena arena;                  /* names and counts */
    Map names;                    /* short name -> Name, of libraries */
    Map protos;                   /* full name -> Proto, of libraries */
    Map modules;                  /* names of modules */
    Map ops, builtins;            /* what ir_ops.def and builtins.def have */
    Map forms;                    /* name in SIL -> Op, of those in the table `ops` below */
    ONE_VEC(StrView) builtin_stems;
    Tally reasons, left_out;
    StrView module;
    StrView raw;                  /* --canonical-of: the raw SIL, or empty */
    Map outputs;                  /* files that have been written */
    uint32_t files, funcs, converted, addressors, declarations, proto_mark;
    uint32_t items;               /* functions, globals and the declarations of a file: what a reason is counted by */
} Program;

typedef struct Tool Tool;
typedef struct Value {            /* a value of SIL, by its number there */
    enum { V_NONE = 0, V_VALUE, V_VOID, V_SEVERAL } kind;
    uint32_t id;                  /* VALUE: our number; SEVERAL: of the first, the others follow */
    uint32_t count;               /* SEVERAL */
    StrView literal;              /* digits of an integer_literal */
    bool from_box;                /* address inside a box */
    StrView symbol, substs;       /* of the function that a function_ref or a closure of one stands for */
    StrView entry;                /* the head of the first block of the function behind it, if it is in the file */
    bool keep_whole;              /* somebody needs the tuple itself */
    bool is_function;             /* a function_ref */
    bool is_metatype;
    bool named_only;              /* a closure that is not made: assign_or_init names its function */
    bool in_init, elsewhere;      /* used by an assign_or_init; by what is neither that nor a destroy_value */
    uint32_t closure;             /* [on_stack], also after a conversion: our number of the partial_apply, plus 1 */
} Value;

/* What lies on the stack of the function at some point. Ways through the function share what is below. */
typedef struct Frame Frame;
struct Frame { uint32_t id; const Frame *below; };
typedef struct Entered { bool known; const Frame *stack; } Entered;

typedef struct Normal {           /* a block that a try_apply may return to */
    bool seen;                    /* its head has been written */
    const Type *sig;              /* of the callee; NULL: no try_apply comes here */
    const Slot *whole;            /* what our switch_enum hands to its default block, where SIL's hands over nothing */
} Normal;

struct Tool {                     /* one file */
    Program *pg;
    Arena arena;                  /* the file */
    const char *path;
    const char *at, *end;         /* what is being read: one line, mostly */
    OneText *out, body, line, patterns;   /* patterns: of the key paths in the function */
    Map names;                    /* types of the module */
    Map locals;                   /* names of types inside functions; SIL does not declare them */
    bool imports;                 /* there is an import that somebody wrote */
    Map protos;
    Map nested;                   /* those inside of types, by the last part of the name */
    Map addressors;               /* symbol of a global -> Addressor */
    Map tokens;                   /* symbols of the once-tokens */
    Map comments;                 /* symbol -> what the printer says that it is: "Box.get()" */
    Map entries;                  /* symbol -> the head of its first block */
    Map own_types;                /* symbol -> the type in its head, if that has a `some` type in it */
    ONE_VEC(Gen *) scopes;        /* innermost last */
    const Type *self;             /* what Self means in the type of a member */
    bool formal;                  /* reading a type as the language sees it */
    uint32_t nesting;             /* of the type that is being read */
    /* one function */
    StrView symbol;
    bool line_failed, failed;
    ONE_VEC(Value) values;
    uint32_t next_value, next_pattern;
    ONE_VEC(const Type *) entry;  /* types of the parameters of the first block */
    Map opaque;                   /* owners whose `opaque` line is written */
    OneText opaques;
    StrView code;                 /* the lines of the function, as SIL has them */
    StrView entry_line;           /* of the function whose signature is being read; empty: not known */
    Map ids;                      /* of opened types and pack elements */
    uint32_t next_id;
    const Type *sig;
    const Type *written;          /* the last type of the line */
    bool of_box;                  /* the result of the line is an address inside a box */
    uint32_t callee;              /* of the line, as SIL numbers it, plus 1 */
    uint32_t destroyed;           /* what the line leaves behind it to be destroyed, by our number plus 1 */
    ONE_VEC(Normal) normal;       /* by block number */
    ONE_VEC(const char *) heads;  /* what stands behind `bb1(`, by block number; empty until somebody asks */
    ONE_VEC(uint32_t) refs;       /* how often a block is named, likewise */
    bool on_stack;                /* there is a closure on the stack, so its order is followed: */
    Entered stack;
    ONE_VEC(Entered) entered;     /* by block number: the stack at its begin */
    ONE_VEC(uint32_t) ended;      /* closures that nobody needs any more, but something newer lies on them */
};

typedef struct Addressor { StrView symbol, once, token; } Addressor;

static void fail(Tool *t, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void fail(Tool *t, const char *fmt, ...) {
    if (t->line_failed) return;   /* the first reason of a line; what follows from it is no reason of its own */
    va_list ap, again;
    va_start(ap, fmt);
    va_copy(again, ap);
    int len = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    char *text = arena_alloc(&t->arena, (size_t)len + 1, 1);
    vsnprintf(text, (size_t)len + 1, fmt, again);
    va_end(again);
    t->line_failed = t->failed = true;
    tally_add(&t->pg->arena, &t->pg->reasons, sv_from_cstr(text), t->pg->items,
              one_printf(&t->arena, "%s %.*s", t->path, (int)t->symbol.len, t->symbol.ptr));
}

static void leave_out(Tool *t, const char *what, StrView detail) {
    const char *text = one_printf(&t->arena, "%s%.*s", what, (int)detail.len, detail.ptr);
    tally_add(&t->pg->arena, &t->pg->left_out, sv_from_cstr(text), t->pg->items, "");
}

/* ---- Reading characters ---- */

static void space(Tool *t) { while (t->at < t->end && (*t->at == ' ' || *t->at == '\t')) t->at++; }
static bool done(Tool *t) { return t->line_failed || t->at >= t->end; }

static bool looking_at(Tool *t, const char *s) {
    size_t n = strlen(s);
    return (size_t)(t->end - t->at) >= n && memcmp(t->at, s, n) == 0;
}
/* Skips space in front and takes `s`. */
static bool eat(Tool *t, const char *s) {
    space(t);
    if (!looking_at(t, s)) return false;
    t->at += strlen(s);
    return true;
}
static void need(Tool *t, const char *s) {
    if (!eat(t, s) && !t->line_failed) fail(t, "text not understood: `%s` expected", s);
}

static bool is_word_char(char c) { return isalnum((unsigned char)c) || c == '_' || c == '$' || (unsigned char)c >= 0x80; }

static StrView word(Tool *t) {
    space(t);
    const char *from = t->at;
    if (t->at < t->end && *t->at == '`') {
        const char *end = memchr(t->at + 1, '`', (size_t)(t->end - t->at - 1));
        if (end) {
            t->at = end + 1;
            return sv_range(from, t->at);
        }
    }
    while (t->at < t->end && is_word_char(*t->at)) t->at++;
    return sv_range(from, t->at);
}
static StrView plain(StrView w) {                  /* a name without the backticks that it may have */
    return w.len > 1 && *w.ptr == '`' ? sv_make(w.ptr + 1, w.len - 2) : w;
}
static StrView peek_word(Tool *t) {
    const char *at = t->at;
    StrView w = word(t);
    t->at = at;
    return w;
}
static bool eat_word(Tool *t, const char *s) {
    if (!sv_eq_cstr(peek_word(t), s)) return false;
    word(t);
    return true;
}

/* Behind the closing bracket or quote that belongs to the one at `at`. */
static const char *behind_quote(const char *at, const char *end) {   /* `name` */
    const char *close = memchr(at + 1, '`', (size_t)(end - at - 1));
    return close ? close + 1 : end;
}
static const char *behind_match(const char *at, const char *end) {
    if (*at == '"') {
        for (at++; at < end && *at != '"'; at++) if (*at == '\\') at++;
        return at < end ? at + 1 : end;
    }
    uint32_t depth = 0;
    while (at < end) {
        char c = *at;
        if (c == '"') { at = behind_match(at, end); continue; }
        if (c == '-' && at + 1 < end && at[1] == '>') { at += 2; continue; }
        if (strchr("([{<", c)) depth++;
        if (strchr(")]}>", c) && --depth == 0) return at + 1;
        at++;
    }
    return end;
}

/* ---- Making types ---- */

static Type *new_type(Tool *t, TypeKind kind) {
    Type *ty = ONE_NEW(&t->arena, Type);
    ty->kind = kind;
    return ty;
}

static Type *library_type(Tool *t, const char *name, const Type *a, const Type *b) {
    Type *ty = new_type(t, T_NAME);
    ty->module = sv_from_cstr("Swift");
    ty->top = map_get(&t->pg->names, sv_from_cstr(name));
    Part *p = ONE_PUSH(&t->arena, &ty->parts);
    p->name = sv_from_cstr(name);
    if (a) *ONE_PUSH(&t->arena, &p->args) = a;
    if (b) *ONE_PUSH(&t->arena, &p->args) = b;
    return ty;
}

static const Type *word_type(Tool *t, StrView w, const Type *inner) {
    Type *ty = new_type(t, T_WORD);
    ty->word = w;
    ty->inner = inner;
    return ty;
}

static bool is_optional(const Type *ty) {
    return ty->kind == T_NAME && ty->parts.count == 1 && sv_eq_cstr(ty->module, "Swift")
        && sv_eq_cstr(ty->parts.items[0].name, "Optional");
}

static bool has_word(const Words *words, const char *word) {
    for (uint32_t i = 0; i < words->count; i++) if (sv_eq_cstr(words->items[i], word)) return true;
    return false;
}

static bool is_dependent(const Type *ty) {
    if (ty->kind == T_WORD && sv_eq_cstr(ty->word, "each")) return is_dependent(ty->inner);
    return ty->kind == T_PARAM || ty->kind == T_MEMBER || ty->kind == T_OPENED || ty->kind == T_ELEMENT
        || ty->kind == T_OPAQUE;
}

/* ---- Associated types: which protocol declares one ---- */

static Proto *find_proto(Tool *t, StrView name) {
    const Name *n = map_get(&t->names, name);
    if (n) return n->twice ? NULL : n->proto;
    Proto *p = map_get(&t->protos, name);
    if (!p) p = map_get(&t->pg->protos, name);
    if (!p) p = map_get(&t->protos, sv_from_cstr(one_printf(&t->arena, "%.*s.%.*s", (int)t->pg->module.len, t->pg->module.ptr,
                                                            (int)name.len, name.ptr)));
    if (p) return p;
    n = map_get(&t->pg->names, name);
    return n && !n->twice ? n->proto : NULL;
}

static Assoc *own_assoc(Proto *p, StrView name) {
    for (uint32_t i = 0; i < p->assocs.count; i++)
        if (sv_eq(p->assocs.items[i].name, name)) return &p->assocs.items[i];
    return NULL;
}

typedef struct Found { ONE_VEC(Proto *) declare; StrView unknown; } Found;

/* The protocol and all it inherits. A protocol that repeats an associated type of a base is not the one that declares
 * it: the topmost is, so whoever has a base that declares the name is left out. Each is looked at once. */
static bool collect_proto(Tool *t, Found *f, Proto *p, StrView assoc, uint32_t mark) {
    if (p->mark == mark) return p->declares;
    p->mark = mark;
    p->declares = false;
    bool in_base = false;
    for (uint32_t i = 0; i < p->bases.count; i++) {
        Proto *base = find_proto(t, p->bases.items[i]);
        if (!base) {
            f->unknown = p->bases.items[i];
            continue;
        }
        in_base |= collect_proto(t, f, base, assoc, mark);
    }
    bool here = own_assoc(p, assoc) != NULL;
    if (here && !in_base) *ONE_PUSH(&t->arena, &f->declare) = p;
    return p->declares = here || in_base;
}

static void print_type(Tool *t, OneText *out, const Type *ty);

static Proto *declaring_proto(Tool *t, const Type *member);

static const char *type_text(Tool *t, const Type *ty) {
    OneText text = {&t->arena, NULL, 0, 0};
    print_type(t, &text, ty);
    return text.items ? text.items : "";
}

static const Type *without_each(const Type *ty) {     /* also without `repeat` */
    while (ty->kind == T_WORD && (sv_eq_cstr(ty->word, "each") || sv_eq_cstr(ty->word, "repeat"))) ty = ty->inner;
    return ty;
}

/* Whether two dependent types are the same path from the same parameter. */
static bool same_dependent(Tool *t, const Type *a, const Type *b) {
    a = without_each(a);
    b = without_each(b);
    if (a->kind == T_ELEMENT) return same_dependent(t, a->inner, b);
    if (b->kind == T_ELEMENT) return same_dependent(t, a, b->inner);
    if (a->kind != b->kind) return false;
    if (a->kind == T_PARAM) return a->gen == b->gen && a->depth == b->depth && a->index == b->index;
    return a->kind == T_MEMBER && sv_eq(a->word, b->word) && same_dependent(t, a->inner, b->inner);
}

static Proto *nested_proto(Tool *t, const Type *ty) {   /* M.Outer.P */
    OneText path = {&t->arena, NULL, 0, 0};
    put(&path, ty->module);
    for (uint32_t i = 0; i < ty->parts.count; i++) {
        puts_(&path, ".");
        put(&path, ty->parts.items[i].name);
    }
    StrView full = sv_make(path.items, path.count);
    Proto *p = map_get(&t->protos, full);
    return p ? p : map_get(&t->pg->protos, full);
}

static void collect_bound(Tool *t, Found *f, const Type *bound, StrView assoc, uint32_t mark) {
    if (bound->kind == T_ANY) bound = bound->inner;
    if (bound->kind == T_AND) {
        for (uint32_t i = 0; i < bound->items.count; i++) collect_bound(t, f, bound->items.items[i], assoc, mark);
        return;
    }
    if (bound->kind != T_NAME || !bound->top) return;
    Proto *p = bound->parts.count == 1 ? bound->top->proto : nested_proto(t, bound);
    if (p) collect_proto(t, f, p, assoc, mark);
}

/* All protocols that `base` is known to conform to, and among them those that declare `assoc`. */
static void collect_bounds(Tool *t, Found *f, const Type *base, StrView assoc, uint32_t mark) {
    base = without_each(base);
    if (base->kind == T_OPENED) {
        collect_bound(t, f, base->inner, assoc, mark);
        return;
    }
    /* First of all: it is a search of its own, whose marks must not mix with ours. */
    Proto *owner = base->kind == T_MEMBER ? declaring_proto(t, base) : NULL;
    const Type *root = base;
    while (root->kind == T_MEMBER || root->kind == T_ELEMENT || root->kind == T_WORD) root = root->inner;
    const Gen *g = root->kind == T_PARAM ? root->gen : NULL;
    for (uint32_t i = 0; g && i < g->reqs.count; i++) {
        const Req *r = &g->reqs.items[i];
        if (!r->same && r->type && same_dependent(t, without_each(r->subject), base)) collect_bound(t, f, r->type, assoc, mark);
    }
    Assoc *a = owner ? own_assoc(owner, base->word) : NULL;
    for (uint32_t i = 0; a && i < a->bounds.count; i++) {
        Proto *p = find_proto(t, a->bounds.items[i]);
        if (p) collect_proto(t, f, p, assoc, mark);
        else f->unknown = a->bounds.items[i];
    }
}

/* The protocol that declares an associated type. Asked for when the type is written: only then is the signature that its
 * base belongs to complete. */
static Proto *declaring_proto(Tool *t, const Type *member) {
    if (*member->owner) return *member->owner;
    Found found = {0};
    collect_bounds(t, &found, member->inner, member->word, ++t->pg->proto_mark);
    if (!found.unknown.len && found.declare.count == 1) return *member->owner = found.declare.items[0];
    StrView name = found.unknown.len ? found.unknown : member->word;
    fail(t, found.unknown.len ? "protocol not known: %.*s"
            : found.declare.count ? "associated type declared by several protocols: %.*s"
                                  : "protocol of an associated type not known: %.*s", (int)name.len, name.ptr);
    return NULL;
}

static const Type *member_type(Tool *t, const Type *base, StrView name) {
    Type *ty = new_type(t, T_MEMBER);
    ty->inner = base;
    ty->word = name;
    ty->owner = ONE_NEW(&t->arena, Proto *);
    return ty;
}

/* ---- Reading types ---- */

static const Type *read_type(Tool *t);
static const Type *read_text_type(Tool *t, StrView text);
static Gen *read_generics(Tool *t);

static const Type *bad_type(Tool *t) {
    if (!t->line_failed) fail(t, "type not understood");
    return new_type(t, T_BAD);
}

static bool eat_position(StrView w, uint32_t *depth, uint32_t *index) {   /* τ_0_1 */
    if (w.len < 6 || memcmp(w.ptr, "\xCF\x84_", 3) != 0) return false;
    char text[32];
    if (w.len - 3 >= sizeof text) return false;
    memcpy(text, w.ptr + 3, w.len - 3);
    text[w.len - 3] = 0;
    return sscanf(text, "%u_%u", depth, index) == 2;
}

static const Type *param_of(Tool *t, Gen *g, const GenName *n) {
    Type *ty = new_type(t, T_PARAM);
    ty->gen = g;
    ty->depth = n->depth;
    ty->index = n->index;
    ty->is_pack = n->is_pack;
    return ty;
}

static const Type *find_param(Tool *t, StrView w) {
    uint32_t depth = 0, index = 0;
    bool by_position = eat_position(w, &depth, &index);
    for (uint32_t s = t->scopes.count; s-- > 0;) {
        Gen *g = t->scopes.items[s];
        for (uint32_t i = 0; i < g->names.count; i++) {
            const GenName *n = &g->names.items[i];
            if (by_position ? n->depth == depth && n->index == index : sv_eq(n->name, w)) return param_of(t, g, n);
        }
    }
    return NULL;
}

static void read_type_args(Tool *t, Part *part, bool formal) {
    need(t, "<");
    bool before = t->formal;
    t->formal = formal;
    while (!t->line_failed && !eat(t, ">")) {
        *ONE_PUSH(&t->arena, &part->args) = read_type(t);
        if (!eat(t, ",") && !looking_at(t, ">")) need(t, ">");
    }
    t->formal = before;
}

/* The declared type `w` stands for; NULL with a reason if nobody knows it. */
static const Name *find_name(Tool *t, StrView w) {
    w = plain(w);
    const Name *own = map_get(&t->names, w), *other = map_get(&t->pg->names, w), *n = own ? own : other;
    if (map_get(&t->locals, w)) fail(t, "type declared inside a function");
    else if (!n) fail(t, "type name not known: %.*s", (int)w.len, w.ptr);
    else if (n->twice) fail(t, "two types of the same name");
    else if (own && other && (other->always || t->imports)) fail(t, "type with the name of one in a library: %.*s", (int)w.len, w.ptr);
    return t->line_failed ? NULL : n;
}

static const Name *name_in_module(Tool *t, StrView module, StrView w) {
    w = plain(w);
    const Name *n = map_get(sv_eq(module, t->pg->module) ? &t->names : &t->pg->names, w);
    if (n && sv_eq(n->module, module)) return n;
    Name *made = ONE_NEW(&t->arena, Name);
    made->module = module;
    made->name = w;
    return made;
}

static const Type *read_name(Tool *t, StrView w) {
    if (sv_eq_cstr(w, "Void")) return new_type(t, T_TUPLE);
    Type *ty = new_type(t, T_NAME);
    if (sv_eq_cstr(w, "Any") || sv_eq_cstr(w, "AnyObject")) {
        ONE_PUSH(&t->arena, &ty->parts)->name = w;
        return ty;
    }
    if (sv_eq_cstr(w, "Builtin")) {
        ONE_PUSH(&t->arena, &ty->parts)->name = w;
        need(t, ".");
        ONE_PUSH(&t->arena, &ty->parts)->name = word(t);
        return ty;
    }
    const Name *n = NULL;
    bool is_module = map_get(&t->pg->modules, w) || sv_eq(w, t->pg->module);
    if (looking_at(t, "::") || (is_module && looking_at(t, ".") && !map_get(&t->names, w) && !map_get(&t->pg->names, w))) {
        t->at += looking_at(t, "::") ? 2 : 1;
        n = name_in_module(t, w, word(t));
    } else {
        n = find_name(t, w);
    }
    if (!n) return bad_type(t);
    if (n->alias.len) return read_text_type(t, n->alias);
    ty->module = n->module;
    ty->top = n;
    Part *part = ONE_PUSH(&t->arena, &ty->parts);
    part->name = n->name;
    if (looking_at(t, "<")) read_type_args(t, part, t->formal || !is_optional(ty));
    return ty;
}

static const Type *read_text_type(Tool *t, StrView text) {
    const char *at = t->at, *end = t->end;
    t->at = text.ptr;
    t->end = text.ptr + text.len;
    const Type *ty = read_type(t);
    t->at = at;
    t->end = end;
    return ty;
}

/* A number for each opened type and each opened pack element, in the order in which they appear in the function. */
static uint32_t id_of(Tool *t, StrView uuid) {
    uint32_t *id = map_get(&t->ids, uuid);
    if (!id) {
        id = ONE_NEW(&t->arena, uint32_t);
        *id = t->next_id++;
        map_put(&t->arena, &t->ids, uuid, id);
    }
    return *id;
}

static StrView read_string(Tool *t) {              /* with its quotes */
    space(t);
    if (!looking_at(t, "\"")) {
        fail(t, "text not understood: string expected");
        return sv_empty();
    }
    const char *from = t->at;
    t->at = behind_match(t->at, t->end);
    return sv_range(from, t->at);
}

static const Type *read_opened(Tool *t) {          /* @opened("..", any P) Self */
    Type *ty = new_type(t, T_OPENED);
    need(t, "(");
    ty->id = id_of(t, read_string(t));
    need(t, ",");
    bool before = t->formal;
    t->formal = true;
    ty->inner = read_type(t);
    t->formal = before;
    need(t, ")");
    if (!eat_word(t, "Self")) fail(t, "opened type other than Self");
    return ty;
}

static const Type *read_pack_element(Tool *t) {    /* @pack_element("..") each T */
    need(t, "(");
    uint32_t id = id_of(t, read_string(t));
    need(t, ")");
    Type *ty = new_type(t, T_ELEMENT);
    ty->id = id;
    if (!eat_word(t, "each")) return bad_type(t);
    ty->inner = find_param(t, word(t));
    return ty->inner ? ty : bad_type(t);
}

static const Type *read_box(Tool *t) {             /* { var Int, let T } */
    Type *ty = new_type(t, T_BOX);
    while (!t->line_failed && !eat(t, "}")) {
        Slot *s = ONE_PUSH(&t->arena, &ty->slots);
        if (!eat_word(t, "var") && !eat_word(t, "let")) return bad_type(t);
        const Type *field = read_type(t);
        s = &ty->slots.items[ty->slots.count - 1];
        s->type = field;
        eat(t, ",");
    }
    return ty;
}

/* Words that say how a value is passed. The others in front of a type belong to the type. */
static const char slot_words[] =
    "@owned @guaranteed @unowned @in @in_guaranteed @inout @inout_aliasable @out @autoreleased "
    "@unowned_inner_pointer @pack_guaranteed @pack_owned @pack_inout @pack_out @error @error_indirect @yields "
    "@sil_isolated @sil_sending @sil_implicit_leading_param @closureCapture";
static const char formal_words[] =
    "inout borrowing consuming __owned __shared isolated sending _const @autoclosure @noDerivative @_nonEphemeral";
static const char func_words[] =
    "@callee_guaranteed @async @Sendable @noescape @escaping @pseudogeneric @yield_once @yield_once_2 "
    "@caller_isolated @concurrent";
static const char type_words[] =
    "@thin @thick @objc_metatype @sil_weak @sil_unowned @sil_unmanaged @dynamic_self @block_storage";

/* `@word` or `@word(...)`, without moving; empty if there is none. */
static StrView peek_attribute(Tool *t) {
    space(t);
    if (t->at >= t->end || *t->at != '@') return sv_empty();
    const char *p = t->at + 1;
    while (p < t->end && is_word_char(*p)) p++;
    return sv_range(t->at, p);
}

static void read_slot_words(Tool *t, Slot *s) {
    for (;;) {
        StrView w = peek_attribute(t);
        const char *list = slot_words;
        if (!w.len || t->formal) {
            if (!w.len) w = peek_word(t);
            list = formal_words;
        }
        if (!w.len) return;
        /* for the checks of the compiler itself */
        bool note = in_list("@lifetime @pointer_escape @noImplicitCopy @_eagerMove @_noEagerMove", w);
        bool reborrow = sv_eq_cstr(w, "@reborrow");
        if (!note && !reborrow && !in_list(list, w)) return;
        space(t);
        t->at += w.len;
        if (reborrow) w = sv_from_cstr("@guaranteed");
        if (note) {
            if (looking_at(t, "(")) t->at = behind_match(t->at, t->end);
            leave_out(t, "note at a value: ", w);
            continue;
        }
        if (sv_eq_cstr(w, "@closureCapture")) continue;
        if (sv_eq_cstr(w, "__owned")) w = sv_from_cstr("consuming");
        if (sv_eq_cstr(w, "__shared")) w = sv_from_cstr("borrowing");
        *ONE_PUSH(&t->arena, &s->words) = w;
    }
}

static Slot read_slot(Tool *t) {
    Slot s = {0};
    read_slot_words(t, &s);
    const char *at = t->at;
    StrView label = word(t);
    if (label.len && looking_at(t, ":") && !looking_at(t, "::")) {
        t->at++;
        s.label = label;
        read_slot_words(t, &s);
    } else {
        t->at = at;
    }
    s.type = read_type(t);
    if (eat(t, "...")) s.variadic = true;
    return s;
}

static void read_slots(Tool *t, Slots *slots) {    /* behind the opening parenthesis */
    while (!t->line_failed && !eat(t, ")")) {
        Slot s = read_slot(t);
        *ONE_PUSH(&t->arena, slots) = s;
        if (!eat(t, ",")) space(t);
        if (t->at >= t->end) fail(t, "type not understood");
    }
}

static const Type *read_formal_rest(Tool *t, Type *ty) {
    if (eat_word(t, "async")) ty->async = true;
    if (eat_word(t, "throws") || eat_word(t, "rethrows")) {
        ty->throws = true;
        if (looking_at(t, "(")) {
            t->at++;
            ty->thrown = read_type(t);
            need(t, ")");
        }
    }
    need(t, "->");
    Slot result = {0};
    read_slot_words(t, &result);
    result.type = read_type(t);
    *ONE_PUSH(&t->arena, &ty->results) = result;
    return ty;
}

static const Type *read_lowered_rest(Tool *t, Type *ty) {
    need(t, "->");
    Slot result = {0};
    read_slot_words(t, &result);                  /* also a note in front of several results */
    if (!result.words.count && eat(t, "(")) {
        read_slots(t, &ty->results);
        return ty;
    }
    result.type = read_type(t);
    *ONE_PUSH(&t->arena, &ty->results) = result;
    return ty;
}

/* In parentheses: a tuple, a function, or a type in brackets. */
static const Type *read_parens(Tool *t, Type *ty) {
    bool formal = t->formal;
    if (ty->lowered) t->formal = false;
    need(t, "(");
    read_slots(t, &ty->slots);
    space(t);
    if (ty->lowered) {
        read_lowered_rest(t, ty);
        t->formal = formal;
        return ty;
    }
    StrView w = peek_word(t);
    if (looking_at(t, "->") || sv_eq_cstr(w, "async") || sv_eq_cstr(w, "throws") || sv_eq_cstr(w, "rethrows")) {
        ty->kind = T_FUNC;
        return read_formal_rest(t, ty);
    }
    if (ty->words.count) return bad_type(t);
    ty->kind = T_TUPLE;
    const Slot *only = ty->slots.items;
    /* `(radius: Double)` is only the payload of a case, which we have without its label. */
    if (ty->slots.count == 1 && !only->variadic && !only->words.count) return only->type;
    return ty;
}

static const Type *subst_type(Tool *t, const Type *ty, const Gen *g, const Part *with);

/* ---- What stands behind `for` ----
 * `@substituted <A> (@in_guaranteed A) -> () for <(Int) -> C>` names the types as the language sees them. Where one takes
 * the place of a parameter of the pattern, it has to be lowered as the pattern `A` was, which says nothing about it: all
 * goes by address. The rules are what the stock compiler does with a function that is stored in a `Box<T>`. */

static const Type *lower_type(Tool *t, const Type *ty);

static void lower_words(Tool *t, const Type *from, Type *to) {
    static const char *const kept[] = {"@noescape", "@Sendable", "@isolated(any)"};
    for (uint32_t i = 0; i < from->words.count; i++) {
        StrView w = from->words.items[i];
        bool keep = false;
        for (size_t k = 0; k < sizeof kept / sizeof *kept; k++) keep |= sv_eq_cstr(w, kept[k]);
        if (keep) {
            *ONE_PUSH(&t->arena, &to->words) = w;
        } else if (sv_eq_cstr(w, "nonisolated(nonsending)")) {
            *ONE_PUSH(&t->arena, &to->words) = sv_from_cstr("@caller_isolated");
            Slot caller = {0};
            static const char *const words[] = {"@sil_isolated", "@sil_implicit_leading_param", "@guaranteed"};
            for (size_t k = 0; k < 3; k++) *ONE_PUSH(&t->arena, &caller.words) = sv_from_cstr(words[k]);
            Type *actor = new_type(t, T_NAME);
            ONE_PUSH(&t->arena, &actor->parts)->name = sv_from_cstr("Builtin");
            ONE_PUSH(&t->arena, &actor->parts)->name = sv_from_cstr("ImplicitActor");
            caller.type = actor;
            *ONE_PUSH(&t->arena, &to->slots) = caller;
        } else if (sv_starts_with_cstr(w, "@convention") || (!sv_eq_cstr(w, "@escaping") && !memchr(w.ptr, '.', w.len))) {
            fail(t, "function type behind `for`: %.*s", (int)w.len, w.ptr);
        }                                          /* else a global actor, or @escaping */
    }
    if (from->async) *ONE_PUSH(&t->arena, &to->words) = sv_from_cstr("@async");
    *ONE_PUSH(&t->arena, &to->words) = sv_from_cstr("@callee_guaranteed");
}

static const Type *with_noescape(Tool *t, const Type *function) {
    Type *ty = new_type(t, T_FUNC);
    *ty = *function;
    memset(&ty->words, 0, sizeof ty->words);
    *ONE_PUSH(&t->arena, &ty->words) = sv_from_cstr("@noescape");
    for (uint32_t i = 0; i < function->words.count; i++) *ONE_PUSH(&t->arena, &ty->words) = function->words.items[i];
    return ty;
}

static Slot lower_param(Tool *t, const Slot *s) {
    Slot to = {0};
    bool in_place = has_word(&s->words, "inout"), sending = has_word(&s->words, "sending");
    if (sending) *ONE_PUSH(&t->arena, &to.words) = sv_from_cstr("@sil_sending");
    if (has_word(&s->words, "isolated")) *ONE_PUSH(&t->arena, &to.words) = sv_from_cstr("@sil_isolated");
    bool taken = sending || has_word(&s->words, "consuming");
    *ONE_PUSH(&t->arena, &to.words) = sv_from_cstr(in_place ? "@inout" : taken ? "@in" : "@in_guaranteed");
    const Type *ty = s->type;
    if (ty->kind == T_WORD || ty->kind == T_PACK) fail(t, "function type behind `for`: parameter pack");
    if (s->variadic) ty = library_type(t, "Array", ty, NULL);
    else if (ty->kind == T_FUNC && !ty->lowered && !in_place && !has_word(&ty->words, "@escaping")) ty = with_noescape(t, ty);
    to.type = lower_type(t, ty);
    return to;
}

static const Type *lower_function(Tool *t, const Type *ty) {
    Type *to = new_type(t, T_FUNC);
    to->lowered = true;
    lower_words(t, ty, to);
    for (uint32_t i = 0; i < ty->slots.count && !t->line_failed; i++) {
        Slot s = lower_param(t, &ty->slots.items[i]);
        *ONE_PUSH(&t->arena, &to->slots) = s;
    }
    const Slot *value = &ty->results.items[0];
    Slot out = {0};
    if (has_word(&value->words, "sending")) *ONE_PUSH(&t->arena, &out.words) = sv_from_cstr("@sil_sending");
    *ONE_PUSH(&t->arena, &out.words) = sv_from_cstr("@out");
    out.type = lower_type(t, value->type);
    *ONE_PUSH(&t->arena, &to->results) = out;
    if (!ty->throws) return to;
    Slot error = {0};
    *ONE_PUSH(&t->arena, &error.words) = sv_from_cstr(ty->thrown ? "@error_indirect" : "@error");
    Type *any = new_type(t, T_ANY);
    any->inner = library_type(t, "Error", NULL, NULL);
    error.type = ty->thrown ? lower_type(t, ty->thrown) : any;
    *ONE_PUSH(&t->arena, &to->results) = error;
    return to;
}

static void lower_slots(Tool *t, Slots *slots) {
    Slots to = {0};
    for (uint32_t i = 0; i < slots->count; i++) {
        Slot s = slots->items[i];
        s.type = lower_type(t, s.type);
        *ONE_PUSH(&t->arena, &to) = s;
    }
    *slots = to;
}

/* What is lowered already stays as it is. */
static const Type *lower_type(Tool *t, const Type *ty) {
    if (ty->kind == T_META || (ty->kind == T_ANY && ty->inner->kind == T_META)) return word_type(t, sv_from_cstr("@thick"), ty);
    if (ty->kind == T_FUNC && !ty->lowered) return lower_function(t, ty);
    for (uint32_t i = 0; ty->kind == T_PACK && i < ty->items.count; i++) {
        const Type *item = ty->items.items[i];
        bool meta = item->kind == T_META || (item->kind == T_ANY && item->inner->kind == T_META);
        if (meta || (item->kind == T_FUNC && !item->lowered)) fail(t, "function type behind `for`: parameter pack");
    }
    if (ty->kind != T_FUNC && ty->kind != T_TUPLE && !is_optional(ty)) return ty;
    Type *to = new_type(t, ty->kind);
    *to = *ty;
    lower_slots(t, &to->slots);
    lower_slots(t, &to->results);
    if (!is_optional(ty) || !ty->parts.items[0].args.count) return to;
    Part part = {ty->parts.items[0].name, {0}};
    const Type *inner = lower_type(t, ty->parts.items[0].args.items[0]);
    *ONE_PUSH(&t->arena, &part.args) = inner;
    memset(&to->parts, 0, sizeof to->parts);
    *ONE_PUSH(&t->arena, &to->parts) = part;
    return to;
}

/* Whether parameter `at` of the first block, whose head is `line`, is a function that does not escape. */
static bool entry_is_noescape(StrView line, uint32_t at) {
    const char *p = memchr(line.ptr, '(', line.len), *end = line.ptr + line.len;
    for (p = p ? p + 1 : end; p < end; p++) {
        if (*p == '$' && at == 0) {
            StrView type = sv_range(p + 1 < end && p[1] == '*' ? p + 2 : p + 1, end);
            return sv_starts_with_cstr(type, "@noescape ");
        }
        if (*p == ',') at--;
        else if (strchr("([{<\"", *p)) p = behind_match(p, end) - 1;
    }
    return false;
}

typedef struct Uses { uint32_t param, others; bool nested; } Uses;   /* param: 1 + index */

static void find_uses(const Type *ty, const Gen *g, const GenName *n, bool top, Uses *uses) {
    for (uint32_t i = 0; i < ty->slots.count; i++) {
        const Slot *s = &ty->slots.items[i];
        if (s->type->kind == T_FUNC) find_uses(s->type, g, n, false, uses);
        if (s->type->kind != T_PARAM || s->type->gen != g || s->type->depth != n->depth || s->type->index != n->index) continue;
        if (has_word(&s->words, "@inout")) uses->others++;
        else if (top) uses->param = i + 1;
        else uses->nested = true;
    }
    for (uint32_t i = 0; i < ty->results.count; i++) {
        const Type *r = ty->results.items[i].type;
        if (r->kind == T_FUNC) find_uses(r, g, n, false, uses);
        if (r->kind == T_PARAM && r->gen == g && r->depth == n->depth && r->index == n->index) uses->others++;
    }
}

/* `(Int) -> C` behind `for` does not say whether it escapes. As a result it always does; as a parameter it is known from
 * the function itself, if that is here. */
static const Type *with_escaping(Tool *t, const Type *body, const Gen *pattern, uint32_t i, const Type *arg) {
    if (arg->kind != T_FUNC || arg->lowered) return arg;
    Uses uses = {0};
    find_uses(body, pattern, &pattern->names.items[i], true, &uses);
    if (!uses.param && !uses.nested) return arg;
    uint32_t at = uses.param - 1;
    for (uint32_t k = 0; k < body->results.count; k++)
        for (uint32_t w = 0; w < body->results.items[k].words.count; w++)
            at += in_list("@out @pack_out @error_indirect", body->results.items[k].words.items[w]);
    bool known = !uses.nested && t->entry_line.len, noescape = known && entry_is_noescape(t->entry_line, at);
    if (!known || (noescape && uses.others)) {
        fail(t, "function type behind `for`: not known whether it escapes");
        return arg;
    }
    return noescape ? with_noescape(t, arg) : arg;
}

static const Type *read_substituted(Tool *t, Type *ty) {
    Gen *pattern = read_generics(t);
    *ONE_PUSH(&t->arena, &t->scopes) = pattern;
    const Type *body = read_parens(t, ty);
    t->scopes.count--;
    if (!eat_word(t, "for")) return bad_type(t);
    Part with = {0};
    read_type_args(t, &with, true);
    if (with.args.count != pattern->names.count) return bad_type(t);
    for (uint32_t i = 0; i < with.args.count && !t->line_failed; i++)
        with.args.items[i] = with_escaping(t, body, pattern, i, with.args.items[i]);
    if (t->line_failed) return body;
    body = subst_type(t, body, pattern, &with);
    return t->line_failed ? body : lower_type(t, body);
}

/* A function type, whose attributes have been read into `ty`. */
static const Type *read_function(Tool *t, Type *ty, bool substituted) {
    if (substituted) return read_substituted(t, ty);
    space(t);
    if (!looking_at(t, "<")) return read_parens(t, ty);
    ty->gen = read_generics(t);
    *ONE_PUSH(&t->arena, &t->scopes) = ty->gen;
    const Type *body = read_parens(t, ty);
    t->scopes.count--;
    return body;
}

/* Here, and only here, a protocol inside of a type is written without that type. */
static void write_witness_protocol(Tool *t, OneText *out) {
    StrView w = plain(peek_word(t));
    const Proto *nested = map_get(&t->nested, w);
    if (!nested) {
        print_type(t, out, read_type(t));
        return;
    }
    word(t);
    if (nested->twice || map_get(&t->names, w) || map_get(&t->pg->names, w)) fail(t, "protocol inside of a type: not known which one");
    put(out, nested->full);
}

/* @convention(method), @convention(witness_method: P), @convention(c, cType: "..") */
static void read_convention(Tool *t, Type *ty) {
    need(t, "(");
    StrView name = word(t);
    if (sv_starts_with_cstr(name, "keypath_accessor_"))    /* keypath_getter with us */
        name = sv_from_cstr(one_printf(&t->arena, "keypath_%.*s", (int)name.len - 17, name.ptr + 17));
    OneText text = {&t->arena, NULL, 0, 0};
    one_text(&text, "@convention(%.*s", (int)name.len, name.ptr);
    if (sv_eq_cstr(name, "witness_method")) {
        need(t, ":");
        puts_(&text, ": ");
        write_witness_protocol(t, &text);
    } else if (eat(t, ",")) {
        while (!done(t) && *t->at != ')') t->at = *t->at == '"' ? behind_match(t->at, t->end) : t->at + 1;
    }
    need(t, ")");
    puts_(&text, ")");
    ty->lowered = !t->formal;
    *ONE_PUSH(&t->arena, &ty->words) = sv_make(text.items, text.count);
}

/* A global actor, `@MainActor () -> ()`, is an attribute with the name of a type. */
static void read_actor(Tool *t, Type *ty) {
    t->at++;
    const Type *actor = read_name(t, word(t));
    *ONE_PUSH(&t->arena, &ty->words) = sv_from_cstr(one_printf(&t->arena, "@%s", type_text(t, actor)));
}

/* `static Box.shape<A>(_:)` or `Box.body.getter`, as the printer writes it, with the module in front and without the rest.
 * NULL if the comment is about something else. */
static const char *opaque_owner(Tool *t, StrView comment, StrView symbol) {
    if (sv_starts_with_cstr(comment, "static ")) comment.ptr += 7, comment.len -= 7;
    if (sv_ends_with(comment, ".getter")) comment.len -= 7;
    if (!comment.len || memchr(comment.ptr, ' ', comment.len)) return NULL;
    uint32_t first = 0;
    while (first < comment.len && is_word_char(comment.ptr[first])) first++;
    OneText text = {&t->arena, NULL, 0, 0};
    const char *own = one_printf(&t->arena, "$s%u%.*s", t->pg->module.len, (int)t->pg->module.len, t->pg->module.ptr);
    if (first < comment.len && comment.ptr[first] == '.') {
        const Name *n = find_name(t, sv_make(comment.ptr, first));
        if (!n) return NULL;
        put(&text, n->module);
    } else if (sv_starts_with_cstr(symbol, own)) {
        put(&text, t->pg->module);
    } else {
        return NULL;
    }
    puts_(&text, ".");
    const char *end = comment.ptr + comment.len, *generics = memchr(comment.ptr, '<', comment.len);
    if (!generics) generics = end;
    put(&text, sv_range(comment.ptr, generics));
    if (generics < end) put(&text, sv_range(behind_match(generics, end), end));
    return text.items;
}

/* @_opaqueReturnTypeOf("$s1M3BoxV5shapeQrvp", 0) __<Int>: the owner is named by its symbol, a property by one that no
 * function has. The comment at the function, or at the getter, tells the name. */
static const Type *read_opaque(Tool *t) {
    need(t, "(");
    StrView quoted = read_string(t);
    need(t, ",");
    StrView index = word(t);
    need(t, ")");
    if (!eat_word(t, "__") || quoted.len < 4) return bad_type(t);
    char *symbol = one_printf(&t->arena, "@%.*s", (int)quoted.len - 2, quoted.ptr + 1);
    size_t last = strlen(symbol) - 1;
    if (symbol[last] == 'p') symbol[last] = 'g';
    const StrView *comment = map_get(&t->comments, sv_from_cstr(symbol));
    const char *owner = comment ? opaque_owner(t, *comment, sv_from_cstr(symbol + 1)) : NULL;
    if (!owner) {
        fail(t, "opaque result type: SIL gives a mangled symbol only");
        return bad_type(t);
    }
    Type *ty = new_type(t, T_OPAQUE);
    ty->word = sv_from_cstr(owner);
    ty->module = sv_from_cstr(symbol);
    ty->id = (uint32_t)strtoul(index.ptr, NULL, 10);
    Part args = {0};
    if (looking_at(t, "<")) read_type_args(t, &args, true);
    *ONE_PUSH(&t->arena, &ty->parts) = args;
    return ty;
}

static const Type *read_attributed(Tool *t) {
    Type *ty = new_type(t, T_FUNC);
    bool substituted = false;
    for (;;) {
        StrView w = peek_attribute(t);
        if (!w.len) break;
        if (in_list(type_words, w)) {
            if (ty->words.count) return bad_type(t);
            t->at += w.len;
            return word_type(t, w, read_type(t));
        }
        const char *start = t->at;
        t->at += w.len;
        if (sv_eq_cstr(w, "@opened")) return read_opened(t);
        if (sv_eq_cstr(w, "@pack_element")) return read_pack_element(t);
        if (sv_eq_cstr(w, "@substituted")) { substituted = true; continue; }
        if (sv_eq_cstr(w, "@convention")) { read_convention(t, ty); continue; }
        if (sv_eq_cstr(w, "@isolated")) {
            need(t, "(any)");
            *ONE_PUSH(&t->arena, &ty->words) = sv_from_cstr("@isolated(any)");
            continue;
        }
        if (in_list(func_words, w)) {
            if (sv_starts_with_cstr(w, "@callee_")) ty->lowered = true;
            *ONE_PUSH(&t->arena, &ty->words) = w;
            continue;
        }
        if (sv_eq_cstr(w, "@_opaqueReturnTypeOf")) return read_opaque(t);
        t->at = start;
        if (!t->formal || !isupper((unsigned char)w.ptr[1])) {
            fail(t, "type attribute without counterpart: %.*s", (int)w.len, w.ptr);
            return bad_type(t);
        }
        read_actor(t, ty);
    }
    return read_function(t, ty, substituted);
}

static const Type *read_collection(Tool *t) {      /* [T], [K : V] */
    const Type *first = read_type(t), *second = NULL;
    if (eat(t, ":")) second = read_type(t);
    need(t, "]");
    return second ? library_type(t, "Dictionary", first, second) : library_type(t, "Array", first, NULL);
}

static const Type *read_pack(Tool *t) {            /* Pack{A, repeat each B} */
    Type *ty = new_type(t, T_PACK);
    need(t, "{");
    while (!t->line_failed && !eat(t, "}")) {
        const Type *item = read_type(t);
        *ONE_PUSH(&t->arena, &ty->items) = item;
        if (!eat(t, ",")) space(t);
        if (t->at >= t->end) return bad_type(t);
    }
    return ty;
}

/* `<T> { var Box<T> } <Int>`: a box in generic code. */
static const Type *read_generic_box(Tool *t) {
    Gen *g = read_generics(t);
    *ONE_PUSH(&t->arena, &t->scopes) = g;
    need(t, "{");
    const Type *box = read_box(t);
    t->scopes.count--;
    Part with = {0};
    space(t);
    read_type_args(t, &with, true);
    if (with.args.count != g->names.count) return bad_type(t);
    return t->line_failed ? box : subst_type(t, box, g, &with);
}

static const Type *read_worded(Tool *t, StrView w) {
    if (sv_eq_cstr(w, "any")) {
        Type *ty = new_type(t, T_ANY);
        ty->inner = read_type(t);
        return ty;
    }
    if (sv_eq_cstr(w, "repeat")) return word_type(t, w, read_type(t));
    if (sv_eq_cstr(w, "each")) {
        const Type *inner = find_param(t, word(t));
        return inner ? word_type(t, w, inner) : bad_type(t);
    }
    if (sv_eq_cstr(w, "nonisolated")) {            /* nonisolated(nonsending) () async -> () */
        need(t, "(nonsending)");
        Type *ty = new_type(t, T_FUNC);
        *ONE_PUSH(&t->arena, &ty->words) = sv_from_cstr("nonisolated(nonsending)");
        return read_parens(t, ty);
    }
    if (sv_eq_cstr(w, "some")) fail(t, "opaque type in a formal type");
    return NULL;
}

static const Type *read_self(Tool *t) {
    if (!t->self) {
        fail(t, "dynamic Self without its class");
        return bad_type(t);
    }
    return t->self->kind == T_NAME ? word_type(t, sv_from_cstr("@dynamic_self"), t->self) : t->self;
}

/* Types are read, changed and written by functions that call themselves. The stack of the program (see main) is made for
 * this many levels; an alias that means itself ends here too. */
enum { MOST_NESTING = 10000 };

static const Type *read_unnested(Tool *t);
static const Type *read_core(Tool *t) {
    if (t->nesting >= MOST_NESTING) {
        fail(t, "type nested more than %d levels deep", MOST_NESTING);
        return bad_type(t);
    }
    t->nesting++;
    const Type *ty = read_unnested(t);
    t->nesting--;
    return ty;
}

static const Type *read_unnested(Tool *t) {
    space(t);
    if (t->at >= t->end) return bad_type(t);
    char c = *t->at;
    if (c == '@') return read_attributed(t);
    if (c == '(') return read_parens(t, new_type(t, T_FUNC));
    if (eat(t, "[")) return read_collection(t);
    if (eat(t, "{")) return read_box(t);
    if (c == '<') return read_generic_box(t);
    if (eat(t, "~")) {
        Type *ty = new_type(t, T_NOT);
        ty->inner = read_core(t);
        return ty;
    }
    if (c == '-' || isdigit((unsigned char)c)) {
        Type *ty = new_type(t, T_INT);
        const char *from = t->at++;
        while (t->at < t->end && isdigit((unsigned char)*t->at)) t->at++;
        ty->word = sv_range(from, t->at);
        return ty;
    }
    StrView w = word(t);
    if (!w.len) return bad_type(t);
    const Type *worded = read_worded(t, w);
    if (worded || t->line_failed) return worded ? worded : bad_type(t);
    if (sv_eq_cstr(w, "Pack") && looking_at(t, "{")) return read_pack(t);
    const Type *param = find_param(t, w);
    if (param) return param;
    if (sv_eq_cstr(w, "Self")) return read_self(t);
    if (sv_starts_with_cstr(w, "$s")) {
        fail(t, "type that only a macro can name");
        return bad_type(t);
    }
    return read_name(t, w);
}

static const Type *read_member(Tool *t, const Type *base) {   /* behind the dot */
    StrView name = word(t);
    if (sv_eq_cstr(name, "Type") || sv_eq_cstr(name, "Protocol")) {
        Type *ty = new_type(t, T_META);
        ty->inner = base;
        ty->word = name;
        return ty;
    }
    if (is_dependent(base)) return member_type(t, base, name);
    if (base->kind != T_NAME) return bad_type(t);
    Type *ty = new_type(t, T_NAME);
    *ty = *base;
    memset(&ty->parts, 0, sizeof ty->parts);
    for (uint32_t i = 0; i < base->parts.count; i++) *ONE_PUSH(&t->arena, &ty->parts) = base->parts.items[i];
    Part part = {plain(name), {0}};
    if (looking_at(t, "<")) read_type_args(t, &part, true);
    *ONE_PUSH(&t->arena, &ty->parts) = part;
    return ty;
}

static const Type *read_postfix(Tool *t) {
    const Type *ty = read_core(t);
    while (!done(t)) {
        if (looking_at(t, "...")) break;
        if (*t->at == '.' && t->at + 1 < t->end && is_word_char(t->at[1])) {
            t->at++;
            ty = read_member(t, ty);
        } else if (*t->at == '?' || *t->at == '!') {
            t->at++;
            ty = library_type(t, "Optional", ty, NULL);
        } else {
            break;
        }
    }
    return ty;
}

static const Type *read_type(Tool *t) {
    const Type *first = read_postfix(t), *all = first;
    if (!t->line_failed && eat(t, "& ")) {
        Type *ty = new_type(t, T_AND);
        *ONE_PUSH(&t->arena, &ty->items) = first;
        do *ONE_PUSH(&t->arena, &ty->items) = read_postfix(t);
        while (eat(t, "& "));
        all = ty;
    }
    while (t->at[-1] == ' ') t->at--;              /* looking for more has skipped them; whoever copies needs them */
    return all;
}

/* ---- Generic signatures ---- */

static void read_generic_names(Tool *t, Gen *g) {  /* `T, each U` up to `where` or `>` */
    uint32_t depth = g->depth_count++, index = 0;
    while (!done(t)) {
        space(t);
        if (looking_at(t, ">") || sv_eq_cstr(peek_word(t), "where")) return;
        GenName n = {0};
        n.is_pack = eat_word(t, "each");
        n.is_value = eat_word(t, "let");
        n.name = word(t);
        n.depth = depth;
        n.index = index++;
        if (!n.name.len) { fail(t, "generic signature not understood"); return; }
        if (eat_position(n.name, &n.depth, &n.index)) {
            n.name = sv_empty();
            if (n.depth >= g->depth_count) g->depth_count = n.depth + 1;
        }
        if (eat(t, ":")) read_type(t);             /* the type of a value parameter: always Int */
        *ONE_PUSH(&t->arena, &g->names) = n;
        eat(t, ",");
    }
}

static bool set_inverse(Gen *g, const Type *subject, const Type *type) {
    if (type->kind != T_NOT || type->inner->kind != T_NAME) return false;
    subject = without_each(subject);
    for (uint32_t i = 0; subject->kind == T_PARAM && i < g->names.count; i++) {
        GenName *n = &g->names.items[i];
        if (n->depth != subject->depth || n->index != subject->index) continue;
        if (sv_eq_cstr(type->inner->parts.items[0].name, "Copyable")) n->not_copyable = true;
        else n->not_escapable = true;
        return true;
    }
    return false;
}

static void read_requirements(Tool *t, Gen *g) {
    while (!done(t)) {
        Req r = {0};
        r.subject = read_type(t);
        if (eat(t, "==")) r.same = true;
        else need(t, ":");
        space(t);
        if (in_list("_NativeClass _Class _NativeRefCountedObject _RefCountedObject _Trivial", peek_word(t))) r.layout = word(t);
        else r.type = read_type(t);
        if (t->line_failed) return;
        if (r.same || !r.type || !set_inverse(g, r.subject, r.type)) *ONE_PUSH(&t->arena, &g->reqs) = r;
        if (!eat(t, ",")) return;
    }
}

/* One or several `<...>`, one for each depth. */
static Gen *read_generics(Tool *t) {
    Gen *g = ONE_NEW(&t->arena, Gen);
    bool before = t->formal;
    t->formal = true;
    *ONE_PUSH(&t->arena, &t->scopes) = g;
    while (!t->line_failed && eat(t, "<")) {
        read_generic_names(t, g);
        if (eat_word(t, "where")) read_requirements(t, g);
        need(t, ">");
    }
    t->scopes.count--;
    t->formal = before;
    return g;
}

/* ---- Substituting ---- */

static void subst_slots(Tool *t, const Slots *from, Slots *to, const Gen *g, const Part *with) {
    memset(to, 0, sizeof *to);
    for (uint32_t i = 0; i < from->count; i++) {
        Slot s = from->items[i];
        s.type = subst_type(t, s.type, g, with);
        *ONE_PUSH(&t->arena, to) = s;
    }
}

static const Type *subst_param(const Type *ty, const Gen *g, const Part *with) {
    if (ty->gen != g) return ty;
    for (uint32_t i = 0; i < g->names.count; i++)
        if (g->names.items[i].depth == ty->depth && g->names.items[i].index == ty->index) return with->args.items[i];
    return ty;
}

/* `repeat each T` with a pack for T gives the elements of the pack. */
static const Type *expansion_pack(const Type *ty, const Gen *g, const Part *with) {
    if (ty->kind != T_WORD || !sv_eq_cstr(ty->word, "repeat")) return NULL;
    const Type *each = ty->inner;
    if (each->kind != T_WORD || each->inner->kind != T_PARAM) return NULL;
    const Type *pack = subst_param(each->inner, g, with);
    return pack->kind == T_PACK ? pack : NULL;
}

static const Type *subst_word(Tool *t, const Type *ty, const Gen *g, const Part *with) {
    const Type *inner = subst_type(t, ty->inner, g, with);
    if (inner->kind == T_PACK) {
        fail(t, "pack expansion in a substituted signature");
        return ty;
    }
    return inner == ty->inner ? ty : word_type(t, ty->word, inner);
}

static const Type *subst_type(Tool *t, const Type *ty, const Gen *g, const Part *with) {
    if (ty->kind == T_BAD || ty->kind == T_INT) return ty;
    if (ty->kind == T_PARAM) return subst_param(ty, g, with);
    if (ty->kind == T_WORD) return subst_word(t, ty, g, with);
    Type *to = new_type(t, ty->kind);
    *to = *ty;
    if (ty->inner) to->inner = subst_type(t, ty->inner, g, with);
    if (ty->kind == T_MEMBER) to->owner = ONE_NEW(&t->arena, Proto *);
    if (ty->thrown) to->thrown = subst_type(t, ty->thrown, g, with);
    if (ty->kind == T_MEMBER && !is_dependent(to->inner)) fail(t, "associated type of a concrete type in @substituted");
    subst_slots(t, &ty->slots, &to->slots, g, with);
    subst_slots(t, &ty->results, &to->results, g, with);
    memset(&to->items, 0, sizeof to->items);
    for (uint32_t i = 0; i < ty->items.count; i++) {
        const Type *pack = expansion_pack(ty->items.items[i], g, with);
        for (uint32_t k = 0; pack && k < pack->items.count; k++) *ONE_PUSH(&t->arena, &to->items) = pack->items.items[k];
        if (!pack) *ONE_PUSH(&t->arena, &to->items) = subst_type(t, ty->items.items[i], g, with);
    }
    memset(&to->parts, 0, sizeof to->parts);
    for (uint32_t i = 0; i < ty->parts.count; i++) {
        Part part = {ty->parts.items[i].name, {0}};
        for (uint32_t k = 0; k < ty->parts.items[i].args.count; k++)
            *ONE_PUSH(&t->arena, &part.args) = subst_type(t, ty->parts.items[i].args.items[k], g, with);
        *ONE_PUSH(&t->arena, &to->parts) = part;
    }
    return to;
}

/* ---- Writing types ---- */

/* The stock compiler marks a formal parameter that escapes, we mark one that does not. */
static void print_formal_param(Tool *t, OneText *out, const Slot *s) {
    bool can_say = s->type->kind == T_FUNC && !s->type->lowered && !s->variadic && !has_word(&s->words, "inout");
    if (can_say && !has_word(&s->type->words, "@escaping")) puts_(out, "@noescape ");
    print_type(t, out, s->type);
}

static void print_slots(Tool *t, OneText *out, const Slots *slots, bool formal_params) {
    puts_(out, "(");
    for (uint32_t i = 0; i < slots->count; i++) {
        const Slot *s = &slots->items[i];
        if (i) puts_(out, ", ");
        if (s->label.len) one_text(out, "%.*s: ", (int)s->label.len, s->label.ptr);
        for (uint32_t k = 0; k < s->words.count; k++) one_text(out, "%.*s ", (int)s->words.items[k].len, s->words.items[k].ptr);
        if (formal_params) print_formal_param(t, out, s);
        else print_type(t, out, s->type);
        if (s->variadic) puts_(out, "...");
    }
    puts_(out, ")");
}

static void print_generics(Tool *t, OneText *out, const Gen *g) {
    puts_(out, "<");
    for (uint32_t i = 0; i < g->names.count; i++) {
        const GenName *n = &g->names.items[i];
        one_text(out, "%s%s$%u_%u", i ? ", " : "", n->is_pack ? "each " : n->is_value ? "let " : "", n->depth, n->index);
        if (n->not_copyable || n->not_escapable)
            one_text(out, ": %s%s%s", n->not_copyable ? "~Swift.Copyable" : "",
                     n->not_copyable && n->not_escapable ? " & " : "", n->not_escapable ? "~Swift.Escapable" : "");
    }
    for (uint32_t i = 0; i < g->reqs.count; i++) {
        const Req *r = &g->reqs.items[i];
        puts_(out, i ? ", " : " where ");
        print_type(t, out, without_each(r->subject));
        puts_(out, r->same ? " == " : ": ");
        if (r->type) print_type(t, out, r->type);
        else put(out, r->layout);
    }
    puts_(out, ">");
}

/* `@caller_isolated` says no more than the parameter with `@sil_implicit_leading_param` does. */
static void print_function(Tool *t, OneText *out, const Type *ty) {
    for (uint32_t i = 0; i < ty->words.count; i++)
        if (!in_list("@escaping @caller_isolated", ty->words.items[i]))
            one_text(out, "%.*s ", (int)ty->words.items[i].len, ty->words.items[i].ptr);
    if (ty->gen) {
        print_generics(t, out, ty->gen);
        puts_(out, " ");
    }
    print_slots(t, out, &ty->slots, !ty->lowered);
    if (ty->async) puts_(out, " async");
    if (ty->throws) puts_(out, " throws");
    if (ty->thrown) {
        puts_(out, "(");
        print_type(t, out, ty->thrown);
        puts_(out, ")");
    }
    puts_(out, " -> ");
    if (ty->lowered && ty->results.count != 1) {
        print_slots(t, out, &ty->results, false);
        return;
    }
    const Slot *r = &ty->results.items[0];
    for (uint32_t k = 0; k < r->words.count; k++) one_text(out, "%.*s ", (int)r->words.items[k].len, r->words.items[k].ptr);
    print_type(t, out, r->type);
}

static void print_args(Tool *t, OneText *out, const Part *p) {
    for (uint32_t k = 0; k < p->args.count; k++) {
        puts_(out, k ? ", " : "<");
        print_type(t, out, p->args.items[k]);
    }
    if (p->args.count) puts_(out, ">");
}

static void print_name(Tool *t, OneText *out, const Type *ty) {
    if (ty->module.len) one_text(out, "%.*s.", (int)ty->module.len, ty->module.ptr);
    for (uint32_t i = 0; i < ty->parts.count; i++) {
        const Part *p = &ty->parts.items[i];
        if (i) puts_(out, ".");
        const char *quote = i && in_list("Type Protocol", p->name) ? "`" : "";   /* not the metatype */
        one_text(out, "%s%.*s%s", quote, (int)p->name.len, p->name.ptr, quote);
        print_args(t, out, p);
    }
}

static void print_list(Tool *t, OneText *out, const Type *ty, const char *between) {
    for (uint32_t i = 0; i < ty->items.count; i++) {
        if (i) puts_(out, between);
        print_type(t, out, ty->items.items[i]);
    }
}

static void print_member(Tool *t, OneText *out, const Type *ty) {
    const Proto *p = declaring_proto(t, ty);
    print_type(t, out, ty->inner);
    if (p) one_text(out, ".[%.*s]%.*s", (int)p->full.len, p->full.ptr, (int)ty->word.len, ty->word.ptr);
}

static void print_type(Tool *t, OneText *out, const Type *ty) {
    bool brackets;
    switch (ty->kind) {
    case T_BAD: puts_(out, "<bad>"); break;
    case T_NAME: print_name(t, out, ty); break;
    case T_PARAM: one_text(out, "$%u_%u", ty->depth, ty->index); break;
    case T_MEMBER: print_member(t, out, ty); break;
    case T_TUPLE: print_slots(t, out, &ty->slots, false); break;
    case T_FUNC: print_function(t, out, ty); break;
    case T_META:
        brackets = ty->inner->kind == T_ANY || ty->inner->kind == T_AND || ty->inner->kind == T_FUNC;
        if (brackets) puts_(out, "(");
        print_type(t, out, ty->inner);
        one_text(out, "%s.%.*s", brackets ? ")" : "", (int)ty->word.len, ty->word.ptr);
        break;
    case T_ANY:
        puts_(out, "any ");
        print_type(t, out, ty->inner);
        break;
    case T_AND: print_list(t, out, ty, " & "); break;
    case T_WORD:
        one_text(out, "%.*s ", (int)ty->word.len, ty->word.ptr);
        print_type(t, out, ty->inner);
        break;
    case T_PACK:
        puts_(out, "Pack{");
        print_list(t, out, ty, ", ");
        puts_(out, "}");
        break;
    case T_BOX: puts_(out, "Builtin.NativeObject"); break;
    case T_OPENED:
    case T_ELEMENT:
        one_text(out, "@%s(%u, %s", ty->kind == T_OPENED ? "opened" : "element", ty->id, ty->kind == T_OPENED ? "" : "each ");
        print_type(t, out, ty->inner);
        puts_(out, ")");
        break;
    case T_OPAQUE:
        one_text(out, "@opaque(%.*s, %u)", (int)ty->word.len, ty->word.ptr, ty->id);
        print_args(t, out, ty->parts.items);
        break;
    case T_INT: put(out, ty->word); break;
    case T_NOT:
        puts_(out, "~");
        print_type(t, out, ty->inner);
        break;
    }
}

/* ---- Instructions ----
 * A line is copied piece by piece: values get their new numbers, types their full names, and the type behind an operand
 * goes. That is all for most instructions; the others have a function. */

typedef struct Op Op;
typedef bool (*Form)(Tool *t, const Op *op);
struct Op {
    const char *sil;
    const char *ours;             /* name in ir_ops.def; NULL: the same */
    Form form;                    /* NULL: copy piece by piece */
    const char *keep, *drop;      /* flags in [ ]: with a counterpart, and without any meaning for code */
};

static Value *value_at(Tool *t, uint32_t n) {
    while (t->values.count <= n) ONE_PUSH(&t->arena, &t->values);
    return &t->values.items[n];
}

/* The number of a value or block. SIL counts from 0 in each function, so none is larger than its text is long. */
static bool read_number(Tool *t, uint32_t *n) {
    uint64_t number = 0;
    while (t->at < t->end && isdigit((unsigned char)*t->at)) {
        if (number < UINT32_MAX) number = number * 10 + (uint64_t)(*t->at - '0');
        t->at++;
    }
    if (number > t->code.len) fail(t, "text not understood: number of a value or block");
    *n = t->line_failed ? 0 : (uint32_t)number;
    return !t->line_failed;
}

static bool read_value(Tool *t, uint32_t *n) {     /* %12 */
    if (!eat(t, "%")) return false;
    if (t->at >= t->end || !isdigit((unsigned char)*t->at)) return false;
    return read_number(t, n);
}

static uint32_t block_number(Tool *t) {            /* bb12 */
    uint32_t n = 0;
    if (!eat(t, "bb") || t->at >= t->end || !isdigit((unsigned char)*t->at)) fail(t, "text not understood: block expected");
    else read_number(t, &n);
    return n;
}

/* The end of the type at `at`, without understanding it: operands may have types that nobody has to know. */
static const char *behind_type(const char *at, const char *end) {
    static const char *const stops[] = {" to ", " in ", " into ", " of ", " with ", " as ", " on ", " from ", " depends_on ", " : "};
    while (at < end) {
        if (strchr("([{<\"", *at)) { at = behind_match(at, end); continue; }
        if (strchr(",;)]}", *at)) return at;
        if (*at == ' ')
            for (size_t i = 0; i < sizeof stops / sizeof *stops; i++) {
                size_t n = strlen(stops[i]);
                if ((size_t)(end - at) >= n && memcmp(at, stops[i], n) == 0) return at;
            }
        at++;
    }
    return end;
}

static void skip_annotation(Tool *t) {             /* ` : $T` behind an operand */
    if (!looking_at(t, " : $")) return;
    t->at = behind_type(t->at + 4, t->end);
}

static bool line_has(Tool *t, const char *flag) {
    size_t n = strlen(flag);
    for (const char *p = t->at; p < t->end && *p == '['; p = behind_match(p, t->end) + 1)
        if ((size_t)(t->end - p) >= n && memcmp(p, flag, n) == 0) return true;
    return false;
}

static bool sv_has(StrView text, const char *part) {
    size_t n = strlen(part);
    for (const char *p = text.ptr, *end = p + text.len; (size_t)(end - p) >= n; p++)
        if (!memcmp(p, part, n)) return true;
    return false;
}

/* Starts a line that SIL has not, in front of the current one. */
static uint32_t extra_value(Tool *t, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static uint32_t extra_value(Tool *t, const char *fmt, ...) {
    char text[64];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(text, sizeof text, fmt, ap);
    va_end(ap);
    one_text(&t->body, "  %%%u = %s\n", t->next_value, text);
    return t->next_value++;
}

static void write_operand(Tool *t, uint32_t n) {
    const Value *v = n < t->values.count ? &t->values.items[n] : NULL;
    if (!v || v->kind == V_NONE) fail(t, "text not understood: value used before its line");
    else if (v->kind == V_VOID) one_text(&t->line, "%%%u", extra_value(t, "tuple ()"));
    else if (v->kind == V_SEVERAL) fail(t, "tuple of several results used as a whole");
    else one_text(&t->line, "%%%u", v->id);
}

static bool operand(Tool *t) {                     /* %1 : $T, or undef : $T */
    uint32_t n;
    if (eat_word(t, "undef")) {
        need(t, ": $");
        const char *star = eat(t, "*") ? "*" : "";
        const char *type = type_text(t, read_type(t));
        one_text(&t->body, "  %%%u = undef $%s%s\n", t->next_value, star, type);
        one_text(&t->line, "%%%u", t->next_value++);
        return !t->line_failed;
    }
    if (!read_value(t, &n)) return false;
    write_operand(t, n);
    skip_annotation(t);
    return !t->line_failed;
}

static const Type *write_type(Tool *t) {           /* $T or $*T, at the dollar sign */
    need(t, "$");
    puts_(&t->line, "$");
    if (eat(t, "*")) puts_(&t->line, "*");
    const Type *ty = t->written = read_type(t);
    if (!t->line_failed) print_type(t, &t->line, ty);
    return ty;
}

static void write_formal(Tool *t) {                /* a type without dollar sign, as the language sees it */
    bool before = t->formal;
    t->formal = true;
    const Type *ty = read_type(t);
    t->formal = before;
    if (!t->line_failed) print_type(t, &t->line, ty);
}

static void write_substitutions(Tool *t) {         /* <Int, T> behind a function value */
    if (!looking_at(t, "<")) return;
    Part part = {0};
    read_type_args(t, &part, true);
    print_args(t, &t->line, &part);
}

/* #Box.count, #Array."+"!foreign, #f. Returns the type it is a member of, or NULL. */
static const Type *write_member(Tool *t) {
    need(t, "#");
    puts_(&t->line, "#");
    ONE_VEC(StrView) path = {0};
    do {
        StrView w = looking_at(t, "\"") ? read_string(t) : word(t);
        if (!w.len) fail(t, "text not understood: name of a member");
        *ONE_PUSH(&t->arena, &path) = w;
    } while (!done(t) && eat(t, "."));
    if (t->line_failed) return NULL;
    bool of_type = looking_at(t, "!ivar");         /* a function of the class itself */
    uint32_t types = of_type ? path.count : path.count - 1;
    const Type *owner = NULL;
    if (types) {
        StrView whole = sv_range(path.items[0].ptr, path.items[types - 1].ptr + path.items[types - 1].len);
        owner = read_text_type(t, whole);
        if (t->line_failed) return NULL;
        print_type(t, &t->line, owner);
    } else {
        put(&t->line, t->pg->module);
    }
    if (!of_type) {
        puts_(&t->line, ".");
        put(&t->line, plain(path.items[path.count - 1]));
    }
    while (t->at < t->end && (*t->at == '!' || (*t->at == '.' && looking_at(t, ".foreign")))) {
        const char *from = t->at++;
        word(t);
        put(&t->line, sv_range(from, t->at));
    }
    return owner;
}

/* A member and its formal type: #C.f : <T> (C<T>) -> (Int) -> () */
static void write_typed_member(Tool *t) {
    const Type *owner = write_member(t);
    if (t->line_failed || !eat(t, ":")) return;
    space(t);
    if (looking_at(t, "$")) {                     /* a stored property in a key path: its lowered type */
        puts_(&t->line, " : ");
        write_type(t);
        return;
    }
    const Type *before = t->self;
    t->self = owner;
    uint32_t scopes = t->scopes.count;
    if (looking_at(t, "<")) {
        Gen *g = read_generics(t);
        *ONE_PUSH(&t->arena, &t->scopes) = g;
    }
    puts_(&t->line, " : ");
    write_formal(t);
    t->scopes.count = scopes;
    t->self = before;
}

static void write_flag(Tool *t, const Op *op) {    /* [take], [tail_elems $T * %1 : $Builtin.Word] */
    const char *end = behind_match(t->at, t->end);
    StrView all = sv_range(t->at + 1, end - 1);
    StrView name = all;
    for (uint32_t i = 0; i < all.len; i++)
        if (!is_word_char(all.ptr[i])) { name.len = i; break; }
    if (sv_eq_cstr(name, "tail_elems") && in_list(op->keep, name)) {
        t->at += 1 + name.len;
        puts_(&t->line, "[tail_elems ");
        space(t);
        write_type(t);
        need(t, "*");
        puts_(&t->line, " * ");
        operand(t);
        need(t, "]");
        puts_(&t->line, "] ");
        return;
    }
    if (in_list(op->keep, name)) {
        one_text(&t->line, "[%.*s] ", (int)all.len, all.ptr);
    } else if (in_list(op->drop, name)) {
        leave_out(t, one_printf(&t->arena, "flag: %s ", op->sil), sv_range(all.ptr - 1, all.ptr + name.len + 1));
    } else {
        fail(t, "flag without counterpart: %s [%.*s]", op->sil, (int)name.len, name.ptr);
        return;
    }
    t->at = end;
    space(t);
}
static void write_flags(Tool *t, const Op *op) {
    space(t);
    while (!done(t) && *t->at == '[') write_flag(t, op);
}

static void write_symbol(Tool *t) {                /* @$s1M1fyyF, @"with space" */
    const char *from = t->at;
    if (!eat(t, "@")) { fail(t, "text not understood: `@` expected"); return; }
    if (t->at < t->end && *t->at == '"') t->at = behind_match(t->at, t->end);
    else while (t->at < t->end && !strchr(" ,)<:", *t->at)) t->at++;
    put(&t->line, sv_range(from, t->at));
}

/* One piece of a line: a value, type, member, symbol, string, or a character. */
static void write_piece(Tool *t) {
    char c = *t->at;
    if (c == '%') {
        operand(t);
        write_substitutions(t);
    } else if (c == '$') write_type(t);
    else if (c == '#') write_member(t);
    else if (c == '@') write_symbol(t);
    else if (c == '"') put(&t->line, read_string(t));
    else if (looking_at(t, "undef")) operand(t);
    else if (is_word_char(c)) put(&t->line, word(t));
    else {
        one_text(&t->line, "%c", c);
        t->at++;
    }
}

static void write_rest(Tool *t) { while (!done(t)) write_piece(t); }

/* ---- Instructions with a form of their own ---- */

static bool form_field_of_box(Tool *t, const Op *op) {   /* project_box %1 : ${ var T }, 0; dealloc_box %1 : ${ var T } */
    write_flags(t, op);
    uint32_t n;
    if (!read_value(t, &n)) return false;
    write_operand(t, n);
    need(t, ": $");
    const Type *box = read_type(t);
    if (t->line_failed) return false;
    if (box->kind != T_BOX || box->slots.count != 1) {
        fail(t, "box with several fields");
        return false;
    }
    puts_(&t->line, ", $");
    print_type(t, &t->line, box->slots.items[0].type);
    t->of_box = true;
    if (eat(t, ",")) need(t, "0");
    return !t->line_failed;
}

/* `, let, name "x", argno 1, expr op_deref`: the rest says how a debugger finds the value, which we do ourselves. */
static void write_variable(Tool *t) {
    bool first = true;
    while (eat(t, ",")) {
        if (first && eat_word(t, "let")) puts_(&t->line, ", let");
        else if (first && eat_word(t, "var")) puts_(&t->line, ", var");
        else if (eat_word(t, "name")) {
            puts_(&t->line, ", name ");
            put(&t->line, read_string(t));
        } else {
            t->at = t->end;
        }
        first = false;
    }
    t->at = t->end;
}

static bool form_alloc(Tool *t, const Op *op) {    /* alloc_stack $T, var, name "x"; alloc_box ${ var T }, .. */
    write_flags(t, op);
    need(t, "$");
    const Type *ty = read_type(t);
    if (t->line_failed) return false;
    if (ty->kind == T_BOX) {
        if (ty->slots.count != 1) {
            fail(t, "box with several fields");
            return false;
        }
        ty = ty->slots.items[0].type;
    }
    puts_(&t->line, "$");
    print_type(t, &t->line, ty);
    write_variable(t);
    return !t->line_failed;
}

static bool form_debug_value(Tool *t, const Op *op) {
    write_flags(t, op);
    operand(t);
    write_variable(t);
    return !t->line_failed;
}

/* partial_apply [isolated_any]: in SIL the isolation is the first capture and a parameter of the function too. Here it is
 * an operand of its own, which the closure copies, and what the function gets is a capture like any other. */
static void write_isolation(Tool *t) {
    uint32_t n;
    need(t, "(");
    if (t->line_failed || !read_value(t, &n) || value_at(t, n)->kind != V_VALUE) {
        fail(t, "text not understood: isolation of a closure");
        return;
    }
    uint32_t isolation = value_at(t, n)->id;
    one_text(&t->line, "(%%%u, %%%u", isolation, extra_value(t, "copy_value %%%u", isolation));
    skip_annotation(t);
    t->destroyed = isolation + 1;
}

static bool form_call(Tool *t, const Op *op) {     /* %1<T>(%2 : $A) : $sig, normal bb1, error bb2 */
    bool isolated = sv_eq_cstr(sv_from_cstr(op->sil), "partial_apply") && line_has(t, "[isolated_any]");
    write_flags(t, op);
    const char *at = t->at;
    uint32_t callee;
    t->callee = read_value(t, &callee) ? callee + 1 : 0;
    t->at = at;
    operand(t);
    space(t);
    write_substitutions(t);
    if (isolated) write_isolation(t);
    write_rest(t);
    return !t->line_failed;
}

static bool form_method(Tool *t, const Op *op) {   /* class_method %1 : $C, #C.f : type, $sig */
    write_flags(t, op);
    operand(t);
    need(t, ",");
    puts_(&t->line, ", ");
    space(t);
    write_typed_member(t);
    write_rest(t);
    return !t->line_failed;
}

static bool form_witness_method(Tool *t, const Op *op) {   /* $T, #P.f : type, %opened : $U : $sig */
    write_flags(t, op);
    write_type(t);
    need(t, ",");
    puts_(&t->line, ", ");
    space(t);
    write_typed_member(t);
    uint32_t opened;
    if (eat(t, ",") && read_value(t, &opened)) skip_annotation(t);
    need(t, ":");
    puts_(&t->line, " :");
    write_rest(t);
    return !t->line_failed;
}

/* The access that SILGen leaves open. A later pass decides it by where the memory is: a box is checked at run time,
 * memory of the frame and an inout parameter are not. */
static bool form_begin_access(Tool *t, const Op *op) {
    need(t, "[");
    StrView kind = word(t);
    need(t, "]");
    need(t, "[");
    StrView how = word(t);
    need(t, "]");
    one_text(&t->line, "[%.*s] ", (int)kind.len, kind.ptr);
    size_t mark = t->line.count;
    write_flags(t, op);
    uint32_t n;
    if (!read_value(t, &n)) return false;
    if (sv_eq_cstr(how, "unknown")) {
        how = sv_from_cstr(value_at(t, n)->from_box ? "dynamic" : "static");
        leave_out(t, "decided here: begin_access [unknown] is ", how);
    }
    if (!in_list("dynamic static", how)) fail(t, "flag without counterpart: begin_access [%.*s]", (int)how.len, how.ptr);
    if (t->line.count != mark) return false;
    one_text(&t->line, "[%.*s] ", (int)how.len, how.ptr);
    write_operand(t, n);
    skip_annotation(t);
    return !t->line_failed;
}

static bool form_mark_uninit(Tool *t, const Op *op) {
    (void)op;
    need(t, "[");
    StrView kind = word(t);
    need(t, "]");
    if (!in_list("var rootself derivedself delegatingself out", kind)) {
        fail(t, "flag without counterpart: mark_uninitialized [%.*s]", (int)kind.len, kind.ptr);
        return false;
    }
    one_text(&t->line, "[%.*s] ", (int)kind.len, kind.ptr);
    uint32_t n;
    if (!read_value(t, &n)) return false;
    t->of_box = value_at(t, n)->from_box;
    write_operand(t, n);
    skip_annotation(t);
    return !t->line_failed;
}

/* take_always A in %1 : $*T to B in %2 : $*U, bb1, bb2; without the first word and the second `in` for objects */
static bool form_cast_in(Tool *t, const Op *op) {   /* A in %1 to B */
    write_flags(t, op);
    StrView w = peek_word(t);
    if (in_list("take_always take_on_success copy_on_success", w)) {
        word(t);
        one_text(&t->line, "%.*s ", (int)w.len, w.ptr);
    }
    write_formal(t);
    need(t, "in");
    puts_(&t->line, " in ");
    operand(t);
    need(t, "to");
    puts_(&t->line, " to ");
    write_formal(t);
    return !t->line_failed;
}
static bool form_cast(Tool *t, const Op *op) {
    if (!form_cast_in(t, op)) return false;
    write_rest(t);
    return !t->line_failed;
}
static bool form_drop_deinit(Tool *t, const Op *op) {
    (void)op;
    uint32_t n;
    if (!read_value(t, &n)) return false;
    if (looking_at(t, " : $*")) fail(t, "drop_deinit of an address");
    write_operand(t, n);
    skip_annotation(t);
    return !t->line_failed;
}

/* unconditional_checked_cast %1 : $A to B: the only one that names the source type nowhere but at the operand */
static bool form_cast_object(Tool *t, const Op *op) {
    write_flags(t, op);
    uint32_t n;
    if (!read_value(t, &n)) return false;
    need(t, ": $");
    write_formal(t);
    puts_(&t->line, " in ");
    write_operand(t, n);
    need(t, "to");
    puts_(&t->line, " to ");
    write_formal(t);
    return !t->line_failed;
}

static bool form_switch_value(Tool *t, const Op *op) {   /* the cases are values there and numbers here */
    (void)op;
    bool one_bit = sv_has(sv_range(t->at, t->end), " : $Builtin.Int1,");
    operand(t);
    while (eat(t, ",")) {
        puts_(&t->line, ", ");
        if (eat_word(t, "case")) {
            uint32_t n;
            if (!read_value(t, &n) || !value_at(t, n)->literal.len) {
                fail(t, "switch_value: case is no literal");
                return false;
            }
            StrView digits = value_at(t, n)->literal;
            if (one_bit && sv_eq_cstr(digits, "-1")) digits = sv_from_cstr("1");   /* the bit, read with a sign */
            if (digits.ptr[0] == '-') fail(t, "switch_value: case below zero");
            one_text(&t->line, "case %.*s", (int)digits.len, digits.ptr);
            skip_annotation(t);
        } else {
            need(t, "default");
            puts_(&t->line, "default ");
            space(t);
        }
        while (!done(t) && *t->at != ',') write_piece(t);
    }
    return !t->line_failed;
}

/* These take a metatype first that only names a type. The type is among the type arguments, so ours have none. */
static const char builtins_of_a_type[] =
    "bindMemory allocWithTailElems projectTailElems ispod isbitwisetakable isOptional isConcrete canBeClass getObjCTypeEncoding "
    "destroyArray copyArray takeArrayNoAlias takeArrayFrontToBack takeArrayBackToFront assignCopyArrayNoAlias "
    "assignCopyArrayFrontToBack assignCopyArrayBackToFront assignTakeArray gep";

static bool skip_named_type(Tool *t, StrView name) {   /* (%1 : $@thin T.Type, %2 : ..) */
    for (uint32_t i = 0; i < name.len; i++) if (name.ptr[i] == '_') name.len = i;
    const char *at = t->at;
    uint32_t n;
    if (!in_list(builtins_of_a_type, name) || !eat(t, "(") || !read_value(t, &n)) {
        t->at = at;
        return false;
    }
    const char *type = t->at;
    skip_annotation(t);
    if (!sv_ends_with(sv_range(type, t->at), ".Type")) {
        t->at = at;
        return false;
    }
    eat(t, ",");
    space(t);
    return true;
}

static bool form_builtin(Tool *t, const Op *op) {  /* "name"<T>(%1 : $A) : $R */
    (void)op;
    StrView quoted = read_string(t);
    if (t->line_failed) return false;
    StrView name = sv_make(quoted.ptr + 1, quoted.len - 2);
    const Program *pg = t->pg;
    bool known = map_get(&pg->builtins, name) != NULL;
    for (uint32_t i = 0; !known && i < pg->builtin_stems.count; i++) {
        StrView stem = pg->builtin_stems.items[i];
        known = name.len >= stem.len && memcmp(name.ptr, stem.ptr, stem.len) == 0;
    }
    if (!known) fail(t, "builtin without a row in builtins.def: %.*s", (int)name.len, name.ptr);
    put(&t->line, quoted);
    write_substitutions(t);
    if (skip_named_type(t, name)) puts_(&t->line, "(");
    write_rest(t);
    return !t->line_failed;
}

static bool form_open_pack_element(Tool *t, const Op *op) {
    (void)op;                                      /* %1 of <each T> at <Pack{repeat each U}>, shape $each T, uuid ".." */
    operand(t);
    need(t, "of");
    Gen *g = read_generics(t);
    need(t, "at");
    space(t);
    Part at = {0};
    read_type_args(t, &at, true);
    need(t, ", shape $");
    *ONE_PUSH(&t->arena, &t->scopes) = g;
    const Type *shape = read_type(t);
    t->scopes.count--;
    need(t, ", uuid");
    uint32_t id = id_of(t, read_string(t));
    if (!t->line_failed && at.args.count != g->names.count) fail(t, "text not understood: open_pack_element");
    if (t->line_failed) return false;
    for (uint32_t i = 0; i < at.args.count; i++) {  /* the opened signature must be that of the function */
        const Type *p = at.args.items[i];
        const GenName *n = &g->names.items[i];
        const Type *q = p->kind == T_PACK && p->items.count == 1 ? without_each(p->items.items[0]) : p;
        if (q->kind == T_PARAM && q->depth == n->depth && q->index == n->index) continue;
        fail(t, "open_pack_element of another signature");
        return false;
    }
    puts_(&t->line, " of $");
    print_type(t, &t->line, shape);
    one_text(&t->line, ", id %u", id);
    return true;
}

/* A component of a key path, a line of the pattern:
 *   settable_property $T,  id @f : $sig, getter @g : $sig, setter @s : $sig, indices [%$0 : $A : $A],
 *       indices_equals @e : $sig, indices_hash @h : $sig, external #Array.subscript<A> */
static void write_accessors(Tool *t) {
    need(t, "$");
    const Type *value = read_type(t);
    const char *type = one_printf(&t->arena, "$%s", type_text(t, value));
    const char *behind = t->at;
    StrView external = sv_from_cstr(", external ");
    for (const char *p = t->at; p < t->end && *p != ';' && *p != ')';) {   /* the declaration comes first with us */
        if ((size_t)(t->end - p) > external.len && memcmp(p, external.ptr, external.len) == 0) {
            t->at = p + external.len;
            write_member(t);
            write_substitutions(t);
            puts_(&t->line, " ");
            break;
        }
        p = strchr("([{<\"", *p) ? behind_match(p, t->end) : p + 1;
    }
    one_text(&t->line, ": %s", type);
    t->at = behind;
    while (!t->line_failed && eat(t, ",")) {
        static const struct { const char *sil, *ours; } names[] = {
            {"getter", ", get "}, {"setter", ", set "}, {"indices_equals", ", equals "}, {"indices_hash", ", hash "}};
        StrView w = word(t);
        const char *ours = NULL;
        for (size_t i = 0; i < sizeof names / sizeof *names; i++) if (sv_eq_cstr(w, names[i].sil)) ours = names[i].ours;
        space(t);
        if (ours) {
            puts_(&t->line, ours);
            write_symbol(t);
            skip_annotation(t);
        } else if (sv_eq_cstr(w, "indices")) {         /* [%$0 : $Int : $Int] */
            need(t, "[");
            puts_(&t->line, ", args (");
            for (bool first = true; !t->line_failed && !eat(t, "]"); first = false) {
                if (!first) puts_(&t->line, ", ");
                need(t, "%$");
                word(t);
                need(t, ":");
                space(t);
                write_type(t);
                skip_annotation(t);
                eat(t, ",");
            }
            puts_(&t->line, ")");
        } else if (sv_eq_cstr(w, "id") || sv_eq_cstr(w, "external")) {
            while (!done(t) && !strchr(",;)", *t->at)) t->at = strchr("([{<\"", *t->at) ? behind_match(t->at, t->end) : t->at + 1;
        } else {
            fail(t, "key path: property without counterpart: %.*s", (int)w.len, w.ptr);
        }
    }
    t->written = value;
}

static void write_component(Tool *t) {
    static const struct { const char *sil, *ours; } names[] = {
        {"stored_property", "stored "}, {"gettable_property", "gettable "}, {"settable_property", "settable "},
        {"optional_chain", "chain "}, {"optional_force", "force "}, {"optional_wrap", "wrap "}, {"tuple_element", "tuple "}};
    StrView w = word(t);
    const char *ours = NULL;
    for (size_t i = 0; i < sizeof names / sizeof *names; i++) if (sv_eq_cstr(w, names[i].sil)) ours = names[i].ours;
    if (!ours) { fail(t, "key path: component without counterpart: %.*s", (int)w.len, w.ptr); return; }
    one_text(&t->line, "  %s", ours);
    space(t);
    if (sv_ends_with(w, "table_property")) {
        write_accessors(t);
    } else if (sv_eq_cstr(w, "tuple_element")) {
        need(t, "#");
        StrView index = word(t);
        need(t, ":");
        puts_(&t->line, ": ");
        write_type(t);
        one_text(&t->line, ", index %.*s", (int)index.len, index.ptr);
    } else {
        if (looking_at(t, "#")) {
            write_member(t);
            puts_(&t->line, " ");
        }
        need(t, ":");
        puts_(&t->line, ": ");
        write_type(t);
    }
    puts_(&t->line, "\n");
}

/* $KeyPath<A, B>, <T> (root $A; ..) <Int> (%1 : $C): the pattern becomes an item of the module, `sil_keypath 0 ..`. */
static bool form_keypath(Tool *t, const Op *op) {
    write_flags(t, op);
    write_type(t);
    need(t, ",");
    space(t);
    uint32_t scopes = t->scopes.count, number = t->next_pattern;
    OneText line = t->line;
    t->line = t->patterns;
    one_text(&t->line, "\nsil_keypath %u ", number);
    if (looking_at(t, "<")) {
        Gen *g = read_generics(t);
        *ONE_PUSH(&t->arena, &t->scopes) = g;
        print_generics(t, &t->line, g);
        puts_(&t->line, " ");
    }
    need(t, "(");
    if (eat_word(t, "objc")) fail(t, "key path with a name for Objective-C");
    if (!eat_word(t, "root")) fail(t, "text not understood: key path");
    space(t);
    const Type *value = write_type(t);
    puts_(&t->line, " to $");
    OneText parts = {&t->arena, NULL, 0, 0}, head = t->line;
    t->line = parts;
    while (!t->line_failed && eat(t, ";")) {
        write_component(t);
        value = t->written;
    }
    parts = t->line;
    t->line = head;
    need(t, ")");
    if (!t->line_failed) {
        print_type(t, &t->line, value);
        one_text(&t->line, " {\n%s}\n", parts.count ? parts.items : "");
    }
    t->patterns = t->line;
    t->line = line;
    t->scopes.count = scopes;
    if (t->line_failed) return false;
    t->next_pattern++;
    one_text(&t->line, ", pattern %u", number);
    space(t);
    write_substitutions(t);
    space(t);
    if (done(t)) puts_(&t->line, "()");
    write_rest(t);
    return !t->line_failed;
}

/* #Box.value, self %1 : $*Box, value %2 : $Int, init %3 : $.., set %4 : $..: the functions behind the two closures,
 * whose captures, `self` or its type, follow from the rest. */
static bool form_assign_or_init(Tool *t, const Op *op) {
    (void)op;
    space(t);
    write_member(t);
    need(t, ", self");
    puts_(&t->line, ", self ");
    operand(t);
    need(t, ", value");
    puts_(&t->line, ", value ");
    operand(t);
    StrView substs = sv_empty();
    static const char *const kinds[] = {"init", "set"};
    for (uint32_t i = 0; i < 2; i++) {
        need(t, ",");
        if (!eat_word(t, kinds[i])) return false;
        uint32_t n;
        if (eat_word(t, "undef")) { skip_annotation(t); continue; }
        if (!read_value(t, &n)) return false;
        const Value *v = value_at(t, n);
        if (!v->symbol.len) {
            fail(t, "assign_or_init with a function that is not known");
            return false;
        }
        if (v->substs.len) substs = v->substs;
        one_text(&t->line, ", %s %.*s", kinds[i], (int)v->symbol.len, v->symbol.ptr);
        skip_annotation(t);
    }
    if (substs.len && !t->line_failed) {               /* they stand behind the property */
        const char *comma = strstr(t->line.items, ", self ");
        char *tail = one_printf(&t->arena, "%s", comma ? comma : "");
        t->line.count -= (uint32_t)strlen(tail);
        put(&t->line, substs);
        puts_(&t->line, tail);
    }
    return !t->line_failed;
}

/* Goes to the next ` bb12` of the line, which only stands behind an instruction that ends a block. */
static bool next_block(Tool *t) {
    for (; t->at < t->end && !t->line_failed; t->at++) {
        if (*t->at == '"') t->at = behind_match(t->at, t->end) - 1;
        else if (*t->at == '/' && looking_at(t, "// ")) break;
        else if (*t->at == ' ' && t->end - t->at > 3 && t->at[1] == 'b' && t->at[2] == 'b' && isdigit((unsigned char)t->at[3])) {
            t->at++;
            return true;
        }
    }
    return false;
}

static void find_heads(Tool *t) {
    const char *at = t->at, *line_end = t->end, *end = t->code.ptr + t->code.len;
    for (const char *p = t->code.ptr; p && p < end;) {
        const char *nl = memchr(p, '\n', (size_t)(end - p));
        t->at = p;
        t->end = nl ? nl : end;
        if (looking_at(t, "bb")) {
            uint32_t block = block_number(t);
            while (t->heads.count <= block) *ONE_PUSH(&t->arena, &t->heads) = NULL;
            if (looking_at(t, "(")) t->heads.items[block] = t->at + 1;
        }
        while (next_block(t)) {
            uint32_t block = block_number(t);
            while (!t->line_failed && t->refs.count <= block) *ONE_PUSH(&t->arena, &t->refs) = 0;
            if (!t->line_failed) t->refs.items[block]++;
        }
        p = nl ? nl + 1 : NULL;
    }
    t->at = at;
    t->end = line_end;
}

/* Of the block that is named behind the comma: what stands behind `(` in its head, or empty. */
static StrView params_at(Tool *t) {
    uint32_t block = block_number(t);
    if (!t->line_failed && !t->heads.count) find_heads(t);
    const char *from = !t->line_failed && block < t->heads.count ? t->heads.items[block] : NULL;
    if (!from) return sv_empty();
    const char *end = t->code.ptr + t->code.len, *nl = memchr(from, '\n', (size_t)(end - from));
    return sv_range(from, nl ? nl : end);
}

static StrView params_of_block(Tool *t) {
    need(t, ",");
    return params_at(t);
}

/* The one of ir_ops.def gives away what it casts. SIL's may also lend it to the block for yes. */
static bool form_cast_br(Tool *t, const Op *op) {
    if (!form_cast_in(t, op)) return false;
    const char *blocks = t->at;
    if (sv_has(params_of_block(t), ": @guaranteed ")) fail(t, "checked_cast_br of a borrowed object");
    t->at = blocks;
    write_rest(t);
    return !t->line_failed;
}

/* %1 : $T, #P.f!foreign, bb1, bb2: the signature of the method is the type of the parameter of the first block. */
static bool form_dynamic_method(Tool *t, const Op *op) {
    (void)op;
    operand(t);
    need(t, ",");
    puts_(&t->line, ", ");
    space(t);
    write_typed_member(t);
    const char *rest = t->at, *line_end = t->end;
    uint32_t n;
    StrView params = params_of_block(t);
    if (!params.len) fail(t, "text not understood: block of a dynamic_method_br");
    if (t->line_failed) return false;
    t->at = params.ptr;
    t->end = params.ptr + params.len;
    puts_(&t->line, ", ");
    if (!read_value(t, &n)) return false;
    need(t, ":");
    space(t);
    write_type(t);
    t->at = rest;
    t->end = line_end;
    write_rest(t);
    return !t->line_failed;
}

static bool is_direct(const Slot *result) {
    for (uint32_t i = 0; i < result->words.count; i++)
        if (in_list("@out @pack_out @error @error_indirect @yields", result->words.items[i])) return false;
    return true;
}
static uint32_t direct_results(const Type *sig) {
    uint32_t n = 0;
    for (uint32_t i = 0; sig->kind == T_FUNC && i < sig->results.count; i++) n += is_direct(&sig->results.items[i]);
    return n;
}

static bool form_return(Tool *t, const Op *op) {
    (void)op;
    uint32_t n, direct = direct_results(t->sig);
    if (!read_value(t, &n)) return false;
    const Value v = *value_at(t, n);
    if (v.kind == V_NONE) fail(t, "text not understood: value used before its line");
    if (direct == 0) return !t->line_failed;
    if (direct == 1) {
        write_operand(t, n);
        return !t->line_failed;
    }
    uint32_t first = v.id;
    if (v.kind == V_NONE || v.kind == V_VOID || (v.kind == V_SEVERAL && v.count != direct)) return false;
    if (v.kind != V_SEVERAL) {
        OneText *b = &t->body;
        first = t->next_value;
        for (uint32_t i = 0; i < direct; i++) one_text(b, "%s%%%u", i ? ", " : "  (", t->next_value++);
        one_text(b, ") = destructure_tuple %%%u\n", v.id);
    }
    for (uint32_t i = 0; i < direct; i++) one_text(&t->line, "%s%%%u", i ? ", " : "", first + i);
    return !t->line_failed;
}

static bool form_end_apply(Tool *t, const Op *op) {   /* %1 as $() */
    (void)op;
    operand(t);
    if (!eat(t, "as")) return !t->line_failed;
    if (!eat(t, "$()")) fail(t, "end_apply with a result");
    return !t->line_failed;
}

static bool form_pack_index(Tool *t, const Op *op) {  /* scalar_pack_index 2 of $Pack{A, B, C} */
    (void)op;
    StrView digits = word(t);
    need(t, "of");
    need(t, "$");
    const Type *pack = read_type(t);
    if (t->line_failed) return false;
    for (uint32_t i = 0; i < pack->items.count && i < (uint32_t)strtoul(digits.ptr, NULL, 10); i++)
        if (pack->items.items[i]->kind == T_WORD) {
            fail(t, "pack index behind an expansion");
            return false;
        }
    one_text(&t->line, "$Builtin.Word, %.*s", (int)digits.len, digits.ptr);
    return true;
}

static bool form_continuation(Tool *t, const Op *op) {   /* get_async_continuation_addr [throws] T, %1 : $*T */
    write_flags(t, op);
    puts_(&t->line, "$");
    write_formal(t);
    write_rest(t);
    return !t->line_failed;
}

#define SCOPE_FLAGS "lexical var_decl pointer_escape"
/* What is not here has the same name in ir_ops.def, no flags, and is copied piece by piece. An instruction that
 * ir_ops.def does not have is refused, whether it stands here or not. */
static const Op ops[] = {
    {"alloc_stack", NULL, form_alloc, "", SCOPE_FLAGS " dynamic_lifetime moveable_value_debuginfo"},
    {"alloc_box", NULL, form_alloc, "", SCOPE_FLAGS " dynamic_lifetime moveable_value_debuginfo reflection"},
    {"project_box", NULL, form_field_of_box, "", ""},
    {"dealloc_box", NULL, form_field_of_box, "", "dead_end"},
    {"alloc_ref", NULL, NULL, "objc tail_elems", ""},
    {"alloc_ref_dynamic", NULL, NULL, "objc tail_elems", ""},
    {"load", NULL, NULL, "take copy trivial", ""},
    {"load_borrow", NULL, NULL, "", "unchecked"},
    {"store", NULL, NULL, "init assign trivial", ""},
    {"copy_addr", NULL, NULL, "take init", ""},
    {"load_weak", "load_ref", NULL, "take", ""},
    {"load_unowned", "load_ref", NULL, "take", ""},
    {"store_weak", "store_ref", NULL, "init", ""},
    {"store_unowned", "store_ref", NULL, "init", ""},
    {"mark_uninitialized", "mark_uninit", form_mark_uninit, "", ""},
    {"begin_access", NULL, form_begin_access, "", "no_nested_conflict builtin"},
    {"move_value", NULL, NULL, "", SCOPE_FLAGS},
    {"begin_borrow", NULL, NULL, "", SCOPE_FLAGS " fixed"},
    {"destroy_value", NULL, NULL, "", "dead_end poison"},
    {"extend_lifetime", "fix_lifetime", NULL, "", ""},
    {"mark_dependence", NULL, NULL, "", "nonescaping unresolved"},
    {"index_addr", NULL, NULL, "", "stack_protection"},
    {"address_to_pointer", NULL, NULL, "", "stack_protection"},
    {"pointer_to_address", NULL, NULL, "", "strict invariant align"},
    {"debug_value", NULL, form_debug_value, "", "trace poison moveable_value_debuginfo"},
    {"function_ref", NULL, NULL, "", ""},
    {"partial_apply", NULL, form_call, "on_stack isolated_any", "callee_guaranteed"},
    {"apply", NULL, form_call, "nothrow", "noasync caller_isolation callee_isolation"},
    {"try_apply", NULL, form_call, "", "noasync caller_isolation callee_isolation"},
    {"begin_apply", NULL, form_call, "nothrow", "noasync caller_isolation callee_isolation"},
    {"end_apply", NULL, form_end_apply, "", ""},
    {"thin_to_thick_function", "thin_to_thick", NULL, "", ""},
    {"convert_function", NULL, NULL, "", "without_actually_escaping"},
    {"convert_escape_to_noescape", NULL, NULL, "", "not_guaranteed"},
    {"class_method", NULL, form_method, "", ""},
    {"super_method", NULL, form_method, "", ""},
    {"objc_method", NULL, form_method, "", ""},
    {"objc_super_method", NULL, form_method, "", ""},
    {"witness_method", NULL, form_witness_method, "", ""},
    {"builtin", NULL, form_builtin, "", ""},
    {"mark_unresolved_non_copyable_value", NULL, NULL, "consumable_and_assignable no_consume_or_assign "
     "assignable_but_not_consumable initable_but_not_consumable", "strict"},
    {"ref_element_addr", NULL, NULL, "", "immutable"},
    {"ref_tail_addr", NULL, NULL, "", "immutable"},
    {"end_init_let_ref", "move_value", NULL, "", ""},
    {"unchecked_take_enum_data_addr", "take_enum_data_addr", NULL, "", ""},
    {"checked_cast_br", NULL, form_cast_br, "exact", ""},
    {"drop_deinit", NULL, form_drop_deinit, "", ""},
    {"checked_cast_addr_br", NULL, form_cast, "", ""},
    {"unconditional_checked_cast_addr", NULL, form_cast, "", ""},
    {"unconditional_checked_cast", NULL, form_cast_object, "", ""},
    {"keypath", NULL, form_keypath, "", ""},
    {"assign_or_init", NULL, form_assign_or_init, "", ""},
    {"dynamic_method_br", NULL, form_dynamic_method, "", ""},
    {"open_pack_element", NULL, form_open_pack_element, "", ""},
    {"scalar_pack_index", "integer_literal", form_pack_index, "", ""},
    {"get_async_continuation_addr", NULL, form_continuation, "throws", ""},
    {"hop_to_executor", NULL, NULL, "", "mandatory"},
    {"switch_value", NULL, form_switch_value, "", ""},
    {"throw_addr", "throw", NULL, "", ""},
    {"return", NULL, form_return, "", ""},
};
/* No meaning for code: they are there for warnings, or for the check of variables that are used too early. */
static const char left_out_ops[] = "ignored_use mark_function_escape debug_step";

/* ---- Lines of a body ---- */

typedef ONE_VEC(uint32_t) Numbers;

static void read_results(Tool *t, Numbers *results) {   /* `%1 = ` or `(%1, %2) = ` */
    const char *at = t->at;
    bool several = eat(t, "(");
    uint32_t n;
    while (read_value(t, &n)) {
        *ONE_PUSH(&t->arena, results) = n;
        if (!eat(t, ",")) break;
    }
    if (several) eat(t, ")");
    if (results->count && eat(t, "=")) return;
    results->count = 0;
    t->at = at;
}

static void define(Tool *t, uint32_t sil, uint32_t kind, uint32_t id, uint32_t count) {
    Value *v = value_at(t, sil);
    v->kind = kind;
    v->id = id;
    v->count = count;
}

/* The tuple that SIL makes of several direct results: only made if somebody needs it as one value. */
static void define_several(Tool *t, uint32_t sil, uint32_t first, uint32_t count) {
    if (!value_at(t, sil)->keep_whole) {
        define(t, sil, V_SEVERAL, first, count);
        return;
    }
    one_text(&t->body, "  %%%u = tuple (", t->next_value);
    for (uint32_t i = 0; i < count; i++) one_text(&t->body, "%s%%%u", i ? ", " : "", first + i);
    puts_(&t->body, ")\n");
    define(t, sil, V_VALUE, t->next_value++, 1);
}

static void write_numbers(Tool *t, uint32_t first, uint32_t count, bool brackets) {
    puts_(&t->body, brackets ? "(" : "");
    for (uint32_t i = 0; i < count; i++) one_text(&t->body, "%s%%%u", i ? ", " : "", first + i);
    puts_(&t->body, brackets ? ") = " : " = ");
}

/* Gives the results of the line their numbers and writes it. `count`: how many results our instruction has. */
static void finish_line(Tool *t, const char *ours, const Numbers *results, uint32_t count) {
    uint32_t first = t->next_value;
    t->next_value += count;
    puts_(&t->body, "  ");
    if (count) write_numbers(t, first, count, count > 1);
    one_text(&t->body, "%s%s%s\n", ours, t->line.count ? " " : "", t->line.count ? t->line.items : "");
    if (t->destroyed) one_text(&t->body, "  destroy_value %%%u\n", t->destroyed - 1);
    if (results->count == 1 && count != 1) {
        if (count) define_several(t, results->items[0], first, count);
        else define(t, results->items[0], V_VOID, 0, 0);
        return;
    }
    for (uint32_t i = 0; i < results->count; i++) {
        define(t, results->items[i], V_VALUE, first + i, 1);
        value_at(t, results->items[i])->from_box = t->of_box;
    }
}

/* The parts of a tuple that never was one. */
static bool take_apart(Tool *t, const Numbers *results) {
    const char *at = t->at;
    uint32_t n;
    if (!read_value(t, &n) || value_at(t, n)->kind != V_SEVERAL || value_at(t, n)->count != results->count) {
        t->at = at;
        return false;
    }
    uint32_t first = value_at(t, n)->id;
    for (uint32_t i = 0; i < results->count; i++) define(t, results->items[i], V_VALUE, first + i, 1);
    return true;
}

/* The normal block of a try_apply gets one parameter for each direct result. */
static void note_normal_block(Tool *t, StrView rest, const Type *sig) {
    static const char mark[] = ", normal ";
    for (uint32_t i = rest.len; i-- > 0;) {
        if (rest.len - i < sizeof mark || memcmp(rest.ptr + i, mark, sizeof mark - 1) != 0) continue;
        t->at = rest.ptr + i + sizeof mark - 1;
        uint32_t block = block_number(t);
        if (t->line_failed) return;
        while (t->normal.count <= block) ONE_PUSH(&t->arena, &t->normal);
        if (t->normal.items[block].seen && direct_results(sig) != 1) fail(t, "normal block of a try_apply in front of it");
        t->normal.items[block].sig = sig;
        return;
    }
    fail(t, "text not understood: normal block expected");
}

static const Op *find_op(Tool *t, StrView name, Op *plain) {
    const size_t *known = map_get(&t->pg->forms, name);
    if (known) return &ops[*known];
    memset(plain, 0, sizeof *plain);
    plain->sil = one_printf(&t->arena, "%.*s", (int)name.len, name.ptr);
    plain->keep = plain->drop = "";
    return plain;
}

static uint32_t result_count(Tool *t, StrView name, const Numbers *results) {
    if (sv_eq_cstr(name, "apply")) return t->written ? direct_results(t->written) : results->count;
    if (sv_eq_cstr(name, "open_pack_element") || sv_eq_cstr(name, "end_apply")) return 0;
    if (sv_eq_cstr(name, "builtin") && t->written && t->written->kind == T_TUPLE && !t->written->slots.count) return 0;
    return results->count;
}

/* These name the signature of the function behind their first operand again, or a function. */
static const char same_function_ops[] =
    "function_ref thin_to_thick_function convert_escape_to_noescape partial_apply apply try_apply begin_apply";

static Value first_operand(Tool *t) {              /* behind the flags, without moving */
    const char *at = t->at;
    Value v = {0};
    uint32_t n;
    while (t->at < t->end && *t->at == '[') { t->at = behind_match(t->at, t->end); space(t); }
    if (read_value(t, &n)) v = *value_at(t, n);
    t->at = at;
    return v;
}

static StrView entry_of_line(Tool *t, StrView name) {
    if (!in_list(same_function_ops, name)) return sv_empty();
    if (!sv_eq_cstr(name, "function_ref")) return first_operand(t).entry;
    const char *end = memchr(t->at, ' ', (size_t)(t->end - t->at));
    const StrView *entry = map_get(&t->entries, sv_range(t->at, end ? end : t->end));
    return entry ? *entry : sv_empty();
}

/* Whose function a function_ref, or a closure of one, is. `t->line` holds the line as we write it. */
static void note_function(Tool *t, StrView name, uint32_t result) {
    const char *p = t->line.items, *end = p + t->line.count;
    if (!in_list("apply try_apply begin_apply", name)) value_at(t, result)->entry = t->entry_line;
    if (sv_eq_cstr(name, "function_ref")) {
        const char *colon = strstr(p, " : ");
        value_at(t, result)->symbol = arena_copy_sv(&t->arena, sv_range(p, colon ? colon : end));
        return;
    }
    if (!sv_eq_cstr(name, "partial_apply") || !t->callee) return;
    const Value callee = *value_at(t, t->callee - 1);
    while (p < end && *p != '<' && *p != '(') p++;
    Value *v = value_at(t, result);
    v->symbol = callee.symbol;
    if (p < end && *p == '<') v->substs = arena_copy_sv(&t->arena, sv_range(p, behind_match(p, end)));
}

/* ---- Closures on the stack ----
 * In SIL such a closure ends with destroy_value, wherever it is not needed any more. Ours ends with dealloc_stack, in the
 * order of the stack. If something newer lies on it, its end waits for the end of that, as long as nothing in between
 * could touch what the closure has captured. */

static void drop_ended(Tool *t) {                  /* the ends that are not hidden any more */
    for (bool again = true; again;) {
        again = false;
        for (uint32_t i = 0; i < t->ended.count && t->stack.stack; i++) {
            if (t->ended.items[i] != t->stack.stack->id) continue;
            one_text(&t->body, "  dealloc_stack %%%u\n", t->ended.items[i]);
            t->stack.stack = t->stack.stack->below;
            t->ended.items[i] = t->ended.items[--t->ended.count];
            again = true;
            break;
        }
    }
}

static void end_closure(Tool *t, uint32_t id) {
    const Frame *f = t->stack.stack;
    while (f && f->id != id) f = f->below;
    if (!t->stack.known || !f) { fail(t, "closure on the stack: the order is not known"); return; }
    *ONE_PUSH(&t->arena, &t->ended) = id;
    drop_ended(t);
}

static void push_frame(Tool *t, uint32_t id) {
    Frame *f = ONE_NEW(&t->arena, Frame);
    *f = (Frame){id, t->stack.stack};
    t->stack.stack = f;
}

/* Behind an instruction that has been written; `rest` is what SIL has behind its name. */
static void follow_stack(Tool *t, StrView name, StrView rest, const Numbers *results, const Value *first) {
    static const char harmless[] = "dealloc_stack debug_value function_ref integer_literal metatype string_literal tuple unreachable";
    bool look = in_list(harmless, name) || (sv_eq_cstr(name, "load") && !sv_starts_with_cstr(rest, "[take]"));
    if (t->ended.count && !look) { fail(t, "closure on the stack that ends out of order"); return; }
    if (sv_eq_cstr(name, "unreachable")) t->ended.count = 0;   /* nobody comes back to use the stack */
    if (results->count == 1 && (sv_eq_cstr(name, "alloc_stack") || value_at(t, results->items[0])->closure == t->next_value))
        push_frame(t, value_at(t, results->items[0])->id);
    if (sv_eq_cstr(name, "dealloc_stack")) {
        if (!t->stack.known || !t->stack.stack || t->stack.stack->id != first->id) {
            fail(t, t->stack.known ? "closure on the stack that ends out of order" : "closure on the stack: the order is not known");
            return;
        }
        t->stack.stack = t->stack.stack->below;
        drop_ended(t);
    }
    const char *at = t->at, *end = t->end;
    t->at = sv_eq_cstr(name, "br") ? rest.ptr - 1 : rest.ptr;   /* with the space in front of the block */
    t->end = rest.ptr + rest.len;
    while (next_block(t)) {
        uint32_t block = block_number(t);
        if (t->line_failed) break;
        while (t->entered.count <= block) *ONE_PUSH(&t->arena, &t->entered) = (Entered){0};
        if (!t->entered.items[block].known) t->entered.items[block] = t->stack;
    }
    t->at = at;
    t->end = end;
}

/* ---- What our switch_enum and signatures say, and SIL leaves out ---- */

/* The default block of our switch_enum gets the whole operand. SIL hands nothing over if no case that is left has a
 * payload. The blocks of the other cases tell whether the payloads are owned or lent; if none is, the enum is trivial. */
static void note_default_block(Tool *t) {
    const char *at = t->at;
    uint32_t n;
    Slot whole = {0};
    if (!read_value(t, &n) || !eat(t, ": $")) { fail(t, "text not understood: switch_enum"); return; }
    whole.type = read_type(t);
    while (!t->line_failed && eat(t, ",")) {
        bool is_default = eat_word(t, "default");
        if (!is_default) {
            need(t, "case");
            while (t->at < t->end && *t->at != ':') t->at++;
            need(t, ":");
        }
        space(t);
        const char *here = t->at;
        uint32_t block = block_number(t);
        if (t->line_failed) break;
        const char *behind = t->at;
        t->at = here;
        StrView params = params_at(t);
        t->at = behind;
        if (!is_default) {
            if (sv_has(params, ": @owned ")) *ONE_PUSH(&t->arena, &whole.words) = sv_from_cstr("@owned");
            else if (sv_has(params, ": @guaranteed ")) *ONE_PUSH(&t->arena, &whole.words) = sv_from_cstr("@guaranteed");
            continue;
        }
        if (params.len) break;                     /* SIL hands it over too */
        while (t->normal.count <= block) ONE_PUSH(&t->arena, &t->normal);
        if (whole.words.count > 1) whole.words.count = 1;
        if (t->normal.items[block].seen || block >= t->refs.count || t->refs.items[block] != 1)
            fail(t, "default block of a switch_enum that others go to");
        Slot *keep = ONE_NEW(&t->arena, Slot);
        *keep = whole;
        t->normal.items[block].whole = keep;
        break;
    }
    t->at = at;
}

/* A function whose result is `some P` is called by its own signature, `@out @opaque(..)`. SIL writes the type behind it. */
static void use_own_type(Tool *t, StrView name) {
    bool ref = sv_eq_cstr(name, "function_ref");
    if (!t->own_types.count || (!ref && !in_list("partial_apply apply try_apply begin_apply", name))) return;
    const char *stop = memchr(t->at, ' ', (size_t)(t->end - t->at));
    const Value callee = ref ? (Value){0} : first_operand(t);
    StrView symbol = ref ? sv_range(t->at, stop ? stop : t->end) : callee.is_function ? callee.symbol : sv_empty();
    const StrView *own = symbol.len ? map_get(&t->own_types, symbol) : NULL;
    if (!own) return;
    const char *type = t->at;
    while (type < t->end && !(*type == ':' && t->end - type > 3 && !memcmp(type, ": $", 3))) {
        type = strchr("([{<\"", *type) ? behind_match(type, t->end) : type + 1;
    }
    if (type >= t->end) return;
    type += 3;
    const char *behind = type;                     /* only `, normal bb1, error bb2` comes after it */
    while (behind < t->end && *behind != ',') behind = strchr("([{<\"", *behind) ? behind_match(behind, t->end) : behind + 1;
    char *line = one_printf(&t->arena, "%.*s%.*s%.*s", (int)(type - t->at), t->at, (int)own->len, own->ptr, (int)(t->end - behind), behind);
    t->end = line + (type - t->at) + own->len + (t->end - behind);
    t->at = line;
}

/* A closure that is made for an assign_or_init alone. The line there names the function, so nobody needs the closure. */
static bool is_named_only(Tool *t, StrView name, const Numbers *results) {
    if (!sv_eq_cstr(name, "partial_apply") || results->count != 1) return false;
    const Value *v = value_at(t, results->items[0]);
    if (!v->in_init || v->elsewhere) return false;
    if (line_has(t, "[on_stack]")) return true;    /* its captures are only lent to it */
    const char *at = t->at, *open = t->at;
    while (open < t->end && *open != '(') open++;
    bool trivial = open < t->end;
    t->at = open + trivial;
    for (uint32_t n; trivial && read_value(t, &n); eat(t, ",")) trivial = value_at(t, n)->is_metatype;
    t->at = at;
    return trivial;
}

static void write_instruction(Tool *t, StrView name, const Numbers *results) {
    Op plain;
    const Op *op = find_op(t, name, &plain);
    const char *ours = op->ours ? op->ours : op->sil;
    if (!map_get(&t->pg->ops, sv_from_cstr(ours))) {
        fail(t, "no instruction in ir_ops.def: %s", ours);
        return;
    }
    use_own_type(t, name);
    StrView rest = sv_range(t->at, t->end);
    t->entry_line = entry_of_line(t, name);
    const Value first = first_operand(t);
    bool named_only = is_named_only(t, name, results), closure = sv_eq_cstr(name, "partial_apply") && line_has(t, "[on_stack]");
    if (sv_eq_cstr(name, "switch_enum") && sv_has(rest, ", default bb")) note_default_block(t);
    if (in_list("mark_unresolved_non_copyable_value drop_deinit", name)) t->of_box = first_operand(t).from_box;
    if (op->form) {
        if (!op->form(t, op)) fail(t, "text not understood: %s", op->sil);
    } else {
        write_flags(t, op);
        while (!done(t)) {
            if (*t->at == '[') write_flag(t, op);
            else write_piece(t);
        }
    }
    if (sv_eq_cstr(name, "function_ref") && !(t->line.count && *t->line.items == '@')) fail(t, "text not understood: function_ref without a function");
    if (t->line_failed) return;
    if (named_only) {
        note_function(t, name, results->items[0]);
        value_at(t, results->items[0])->named_only = true;
        leave_out(t, "instruction: closure that assign_or_init names by its function", sv_empty());
        return;
    }
    if (sv_eq_cstr(name, "try_apply") && t->written) note_normal_block(t, rest, t->written);
    finish_line(t, ours, results, result_count(t, name, results));
    if (results->count == 1) {
        note_function(t, name, results->items[0]);
        Value *v = value_at(t, results->items[0]);
        v->is_function = sv_eq_cstr(name, "function_ref");
        v->is_metatype = sv_eq_cstr(name, "metatype");
        if (closure) v->closure = v->id + 1;
        else if (in_list("convert_function mark_dependence move_value", name)) v->closure = first.closure;
    }
    if (t->on_stack) follow_stack(t, name, rest, results, &first);
    if (sv_eq_cstr(name, "integer_literal") && results->count == 1) {
        const char *comma = memchr(rest.ptr, ',', rest.len);
        if (comma) value_at(t, results->items[0])->literal = sv_trim(sv_range(comma + 1, rest.ptr + rest.len));
    }
}

/* `, forwarding: @owned` behind the parts of a struct that cannot be copied: our values know who owns them. */
static void drop_forwarding(Tool *t) {
    static const char *const notes[] = {", forwarding: @owned", ", forwarding: @guaranteed"};
    for (size_t i = 0; i < sizeof notes / sizeof *notes; i++) {
        if (!sv_ends_with(sv_range(t->at, t->end), notes[i])) continue;
        t->end -= strlen(notes[i]);
        leave_out(t, "note at an instruction: ", sv_from_cstr(notes[i] + 2));
    }
}

/* `tuple $(radius: Double) (%1)`, `tuple_extract %1 : $(radius: Double), 0` and the like: the part is the whole. */
static bool of_one_part(Tool *t, StrView name, uint32_t *n) {
    if (!in_list("tuple destructure_tuple tuple_extract tuple_element_addr", name)) return false;
    const char *at = t->at;
    bool make = sv_eq_cstr(name, "tuple"), one = false;
    if (make ? eat(t, "$(") : read_value(t, n) && eat(t, ": $") && (eat(t, "*") || true) && eat(t, "(")) {
        const char *close = behind_match(t->at - 1, t->end);
        StrView label = word(t);
        one = label.len && looking_at(t, ": ");
        for (const char *p = t->at; one && p < close - 1;) {
            if (*p == ',') one = false;
            else p = strchr("([{<\"", *p) ? behind_match(p, close - 1) : p + 1;
        }
        t->at = close;
        if (one && make) one = eat(t, "(") && read_value(t, n) && eat(t, ")");
        one = one && (value_at(t, *n)->kind == V_VALUE || value_at(t, *n)->kind == V_VOID);
    }
    if (!one) t->at = at;
    return one;
}

static void convert_line(Tool *t) {
    Numbers results = {0};
    drop_forwarding(t);
    read_results(t, &results);
    StrView name = word(t);
    space(t);
    t->line.count = 0;
    t->written = NULL;
    t->of_box = false;
    t->destroyed = 0;
    uint32_t n;
    if (sv_eq_cstr(name, "debug_value") && sv_eq_cstr(peek_word(t), "undef")) {
        leave_out(t, "instruction: debug_value undef", sv_empty());
    } else if (in_list(left_out_ops, name)) {
        leave_out(t, "instruction: ", name);
    } else if (sv_eq_cstr(name, "destructure_tuple") && take_apart(t, &results)) {
        return;
    } else if (in_list("dynamic_pack_index borrowed", name) && results.count == 1 && read_value(t, &n)) {
        /* We count in the whole pack anyway; and `borrowed %1 from (%2)` is %1, with a note where the borrow began. */
        const Value same = *value_at(t, n);
        *value_at(t, results.items[0]) = same;
    } else if (results.count == 1 && of_one_part(t, name, &n)) {
        const Value same = *value_at(t, n);
        *value_at(t, results.items[0]) = same;
        leave_out(t, "instruction for the one part of a payload with a label: ", name);
    } else if (sv_eq_cstr(name, "destroy_value") && first_operand(t).named_only) {
        return;
    } else if (sv_eq_cstr(name, "destroy_value") && first_operand(t).closure) {
        end_closure(t, first_operand(t).closure - 1);
    } else {
        write_instruction(t, name, &results);
    }
    if (!t->line_failed) return;
    for (uint32_t i = 0; i < results.count; i++)   /* so that the lines behind it are still looked at */
        if (value_at(t, results.items[i])->kind == V_NONE) define(t, results.items[i], V_VALUE, t->next_value++, 1);
}

static void write_block_param(Tool *t, OneText *head, uint32_t id, const Slot *s, bool address) {
    one_text(head, "%%%u : ", id);
    for (uint32_t i = 0; i < s->words.count; i++) one_text(head, "%.*s ", (int)s->words.items[i].len, s->words.items[i].ptr);
    puts_(head, address ? "$*" : "$");
    print_type(t, head, s->type);
}

/* The direct results of a try_apply, each a parameter. The signature says who owns one: a tuple is owned as a whole. */
static void split_block_param(Tool *t, OneText *head, uint32_t sil, const Slot *s, const Type *callee) {
    uint32_t first = t->next_value, count = 0, direct = direct_results(callee);
    if (s->type->kind != T_TUPLE || s->type->slots.count != direct) {
        fail(t, "text not understood: parameter of a normal block");
        return;
    }
    for (uint32_t i = 0; i < callee->results.count; i++) {
        const Slot *r = &callee->results.items[i];
        if (!is_direct(r)) continue;
        Slot part = {.type = s->type->slots.items[count].type};
        if (has_word(&r->words, "@owned") || has_word(&r->words, "@autoreleased")) *ONE_PUSH(&t->arena, &part.words) = sv_from_cstr("@owned");
        else if (r->words.count) *ONE_PUSH(&t->arena, &part.words) = sv_from_cstr("@unowned");
        if (count++) puts_(head, ", ");
        write_block_param(t, head, t->next_value++, &part, false);
    }
    define_several(t, sil, first, direct);
}

static void convert_block_head(Tool *t) {          /* bb1(%5 : @owned $T, %6 : $*U): */
    OneText head = {&t->arena, NULL, 0, 0};
    uint32_t block = block_number(t);
    while (t->normal.count <= block) ONE_PUSH(&t->arena, &t->normal);
    const Type *callee = t->normal.items[block].sig;
    uint32_t direct = callee ? direct_results(callee) : 1;
    t->normal.items[block].seen = true;
    uint32_t start = t->body.count;
    bool any = false;
    if (eat(t, "(")) {
        while (!t->line_failed && !eat(t, ")")) {
            uint32_t n;
            Slot s = {0};
            if (!read_value(t, &n)) { fail(t, "text not understood: block parameter"); return; }
            need(t, ":");
            read_slot_words(t, &s);
            need(t, "$");
            bool address = eat(t, "*");
            s.type = read_type(t);
            eat(t, ",");
            if (t->line_failed) { define(t, n, V_VALUE, t->next_value++, 1); continue; }
            if (direct == 0) { define(t, n, V_VOID, 0, 0); continue; }
            if (any) puts_(&head, ", ");
            any = true;
            if (direct > 1) { split_block_param(t, &head, n, &s, callee); continue; }
            if (block == 0) *ONE_PUSH(&t->arena, &t->entry) = s.type;
            define(t, n, V_VALUE, t->next_value++, 1);
            write_block_param(t, &head, value_at(t, n)->id, &s, address);
        }
    }
    const Slot *whole = t->normal.items[block].whole;
    if (whole && !any && !t->line_failed) {
        uint32_t id = t->next_value++;
        any = true;
        write_block_param(t, &head, id, whole, false);
        if (has_word(&whole->words, "@owned")) one_text(&t->body, "  destroy_value %%%u\n", id);
    }
    if (t->on_stack) {
        if (t->ended.count) fail(t, "closure on the stack that ends out of order");
        t->stack = block == 0 ? (Entered){true, NULL} : block < t->entered.count ? t->entered.items[block] : (Entered){0};
    }
    /* define_several may have written the first line of the block already */
    StrView first_lines = arena_copy_sv(&t->arena, sv_make(t->body.items ? t->body.items + start : "", t->body.count - start));
    t->body.count = start;
    one_text(&t->body, any ? "bb%u(%s):\n" : "bb%u:\n", block, any ? head.items : "");
    put(&t->body, first_lines);
}

/* ---- Functions ---- */

typedef struct Lines { const char *at, *end; } Lines;

static bool next_line(Lines *l, StrView *line) {
    if (l->at >= l->end) return false;
    const char *nl = memchr(l->at, '\n', (size_t)(l->end - l->at));
    *line = sv_range(l->at, nl ? nl : l->end);
    l->at = nl ? nl + 1 : l->end;
    return true;
}

static StrView without_comment(StrView line) {
    for (uint32_t i = 0; i + 1 < line.len; i++) {
        if (line.ptr[i] == '"') {
            i = (uint32_t)(behind_match(line.ptr + i, line.ptr + line.len) - line.ptr) - 1;
        } else if (line.ptr[i] == '/' && line.ptr[i + 1] == '/' && (i == 0 || isspace((unsigned char)line.ptr[i - 1]))) {
            line.len = i;
            break;
        }
    }
    while (line.len && isspace((unsigned char)line.ptr[line.len - 1])) line.len--;
    return line;
}

static void read_line(Tool *t, StrView line) {
    t->at = line.ptr;
    t->end = line.ptr + line.len;
    t->line_failed = false;
}

/* Marks the values that are used other than by taking a tuple apart or returning it. */
static void mark_whole_uses(Tool *t, StrView line) {
    const char *eq = NULL;
    for (uint32_t i = 0; i + 2 < line.len && !eq; i++) if (memcmp(line.ptr + i, " = ", 3) == 0) eq = line.ptr + i + 3;
    if (!eq || (line.ptr[2] != '%' && line.ptr[2] != '(')) eq = line.ptr;
    StrView rest = sv_trim(sv_range(eq, line.ptr + line.len));
    if (sv_starts_with_cstr(rest, "destructure_tuple ") || sv_starts_with_cstr(rest, "return ")) return;
    for (uint32_t i = 0; i < rest.len; i++) {
        if (rest.ptr[i] == '"') i = (uint32_t)(behind_match(rest.ptr + i, rest.ptr + rest.len) - rest.ptr) - 1;
        else if (rest.ptr[i] == '%') {
            uint32_t n;
            read_line(t, sv_range(rest.ptr + i, rest.ptr + rest.len));
            if (!read_value(t, &n)) continue;
            Value *v = value_at(t, n);
            v->keep_whole = true;
            if (sv_starts_with_cstr(rest, "assign_or_init ")) v->in_init = true;
            else if (!sv_starts_with_cstr(rest, "destroy_value ")) v->elsewhere = true;
        }
    }
}

/* `switch_enum %1 : $T, .., default bb2 // #T.last!enumelt`: one case is left. SIL hands its payload to the block, ours the
 * whole enum to a default. So it becomes a case like the others. */
static StrView with_last_case(Tool *t, StrView line) {
    static const char mark[] = ", default bb";
    if (!sv_has(line, "  switch_enum %")) return line;
    const char *end = line.ptr + line.len, *p = line.ptr;
    while ((size_t)(end - p) >= sizeof mark && memcmp(p, mark, sizeof mark - 1)) p++;
    const char *block = p + sizeof mark - 3, *stop = block + 2;
    if ((size_t)(end - p) < sizeof mark) return line;
    while (stop < end && isdigit((unsigned char)*stop)) stop++;
    if (end - stop < 5 || memcmp(stop, " // #", 5)) return line;
    const char *name = stop + 4, *name_end = name;
    while (name_end < end && *name_end != ' ') name_end = *name_end == '`' ? behind_quote(name_end, end) : name_end + 1;
    if (!sv_ends_with(sv_range(name, name_end), "!enumelt")) return line;
    return sv_from_cstr(one_printf(&t->arena, "%.*s, case %.*s: %.*s", (int)(p - line.ptr), line.ptr, (int)(name_end - name), name,
                                   (int)(stop - block), block));
}

/* Whether a closure is made on the stack that is not there for an assign_or_init alone. */
static bool has_stack_closure(Tool *t, Lines body) {
    if (!sv_has(sv_range(body.at, body.end), "[on_stack]")) return false;
    StrView line;
    while (next_line(&body, &line)) {
        Numbers results = {0};
        if (!sv_has(line, "[on_stack]")) continue;
        read_line(t, line);
        read_results(t, &results);
        const Value *v = results.count == 1 ? value_at(t, results.items[0]) : NULL;
        if (!v || !v->in_init || v->elsewhere) return true;
    }
    return false;
}

static void convert_body(Tool *t, Lines body) {
    StrView line;
    for (Lines l = body; next_line(&l, &line);) mark_whole_uses(t, without_comment(line));
    t->on_stack = has_stack_closure(t, body);
    while (next_line(&body, &line)) {
        line = without_comment(with_last_case(t, line));
        if (!sv_trim(line).len) continue;
        if (*line.ptr == '[') {                    /* what the optimizer found out: [global: read] */
            leave_out(t, "effects of a function", sv_empty());
            continue;
        }
        read_line(t, line);
        if (looking_at(t, "bb")) convert_block_head(t);
        else convert_line(t);
    }
}

typedef struct Head {             /* `sil hidden [ossa] @name : $sig {` */
    const char *linkage;
    bool transparent, thunk, dynamic, weak, addressor;
    StrView symbol, sig;
} Head;

static const char *linkage_of(StrView w) {
    if (sv_eq_cstr(w, "public_external") || sv_eq_cstr(w, "package") || sv_eq_cstr(w, "package_external")) return "";
    if (sv_eq_cstr(w, "hidden_external") || sv_eq_cstr(w, "non_abi")) return "non_abi ";   /* no symbol in the library */
    if (sv_eq_cstr(w, "hidden")) return "hidden ";
    if (sv_eq_cstr(w, "shared")) return "shared ";
    if (sv_eq_cstr(w, "private")) return "private ";
    return NULL;
}

/* For the optimizer, which made its choices from the same source as we do, for warnings, or already in the symbol. */
static const char function_flags_without_meaning[] =
    "ossa serialized serialized_for_package _semantics _specialize heuristic_always_inline always_inline noinline available "
    "readonly readnone readwrite releasenone no_locks no_allocation exact_self_class global_init_once_fn lazy_getter "
    "export_implementation clang asmname perf_constraint without_actually_escaping";

static void read_function_flag(Tool *t, Head *h) {
    const char *end = behind_match(t->at, t->end);
    t->at++;
    StrView name = word(t);
    if (sv_eq_cstr(name, "transparent")) h->transparent = true;
    else if (sv_eq_cstr(name, "thunk") || sv_eq_cstr(name, "reabstraction_thunk") || sv_eq_cstr(name, "signature_optimized_thunk"))
        h->thunk = true;
    else if (sv_eq_cstr(name, "dynamically_replacable")) h->dynamic = true;
    else if (sv_eq_cstr(name, "weak_imported")) h->weak = true;
    else if (sv_eq_cstr(name, "global_init")) h->addressor = true;
    else if (sv_eq_cstr(name, "canonical") && t->pg->raw.len) leave_out(t, "flag of a function: ", name);   /* so is the module */
    else if (!in_list(function_flags_without_meaning, name)) fail(t, "flag of a function without counterpart: %.*s", (int)name.len, name.ptr);
    else if (!sv_eq_cstr(name, "ossa")) leave_out(t, "flag of a function: ", name);
    t->at = end;
}

static bool read_head(Tool *t, Head *h) {
    h->linkage = "";
    need(t, "sil");
    for (space(t); !done(t) && *t->at != '@'; space(t)) {
        if (*t->at == '[') {
            read_function_flag(t, h);
            continue;
        }
        StrView w = word(t);
        h->linkage = linkage_of(w);
        if (!h->linkage) {
            fail(t, "linkage not known: %.*s", (int)w.len, w.ptr);
            return false;
        }
    }
    const char *from = t->at;
    while (t->at < t->end && *t->at != ' ') t->at = *t->at == '"' ? behind_match(t->at, t->end) : t->at + 1;
    h->symbol = sv_range(from, t->at);
    need(t, ": $");
    h->sig = sv_range(t->at, t->end);
    if (sv_ends_with(h->sig, " {")) h->sig.len -= 2;
    return !t->line_failed;
}

static void write_head(Tool *t, const Head *h, const char *sig, bool body) {
    one_text(t->out, "sil %s%s%s%s%s%s", h->linkage, h->transparent ? "[transparent] " : "", h->thunk ? "[thunk] " : "",
             h->dynamic ? "[dynamically_replacable] " : "", h->weak ? "[weak_imported] " : "", body ? "[ossa] " : "");
    put(t->out, h->symbol);
    one_text(t->out, " : $%s%s\n", sig, body ? " {" : "");
}

static bool has_blocks(Lines body) {
    StrView line;
    while (next_line(&body, &line)) if (sv_starts_with_cstr(line, "bb")) return true;
    return false;
}

static void start_function(Tool *t) {
    memset(&t->values, 0, sizeof t->values);
    memset(&t->ids, 0, sizeof t->ids);
    memset(&t->normal, 0, sizeof t->normal);
    t->next_value = t->next_id = 0;
    t->failed = t->line_failed = false;
    t->scopes.count = 0;
    t->body.count = t->line.count = t->patterns.count = t->entry.count = 0;
    t->self = NULL;
    t->formal = false;
    t->nesting = 0;
    t->code = t->entry_line = t->symbol = sv_empty();
    t->heads.count = t->refs.count = t->entered.count = t->ended.count = 0;
    t->on_stack = false;
    t->stack = (Entered){0};
    t->pg->items++;
}

/* opaque @"M.shape()" { "Swift.Int" }: SIL never says what is behind an opaque result, but the function that makes it does:
 * its first block gets the memory for indirect results in front, and that has the real type. */
static void note_opaque(Tool *t) {
    uint32_t at = 0;
    for (uint32_t i = 0; i < t->sig->results.count; i++) {
        const Slot *r = &t->sig->results.items[i];
        if (!has_word(&r->words, "@out")) continue;
        const Type *real = at < t->entry.count ? t->entry.items[at] : NULL, *ty = r->type;
        at++;
        bool own = ty->kind == T_OPAQUE && ty->id == 0 && sv_eq(ty->module, t->symbol);
        if (!own || !real || real->kind == T_OPAQUE || map_get(&t->opaque, ty->word)) continue;
        map_put(&t->arena, &t->opaque, ty->word, t);
        one_text(&t->opaques, "opaque @\"%.*s\" { \"", (int)ty->word.len, ty->word.ptr);
        print_type(t, &t->opaques, real);
        puts_(&t->opaques, "\" }\n");
    }
}

static void convert_function(Tool *t, StrView line, Lines body, bool closed) {
    bool defined = has_blocks(body);
    if (defined) t->pg->funcs++;
    else t->pg->declarations++;
    start_function(t);
    read_line(t, without_comment(line));
    Head h = {0};
    const char *name = memchr(line.ptr, '@', line.len);
    t->symbol = name ? sv_range(name, line.ptr + line.len) : line;
    if (name) t->symbol.len = (uint32_t)(strcspn(name, " \n"));
    if (!closed) fail(t, "text ends inside of a function");
    if (!read_head(t, &h)) {
        one_text(t->out, "\n// not converted, head: %.*s\n", (int)t->symbol.len, t->symbol.ptr);
        return;
    }
    t->symbol = h.symbol;
    bool addressor = h.addressor && map_get(&t->addressors, h.symbol);
    t->end = h.sig.ptr + h.sig.len;
    const StrView *entry = map_get(&t->entries, h.symbol);
    t->entry_line = entry ? *entry : sv_empty();
    t->sig = read_type(t);
    t->entry_line = sv_empty();
    const char *sig = t->line_failed ? "" : type_text(t, t->sig);
    if (t->line_failed) {                          /* writing it may be what fails: a protocol is not known */
        one_text(t->out, "\n// not converted, signature: %.*s\n", (int)h.symbol.len, h.symbol.ptr);
        return;
    }
    t->code = sv_range(body.at, body.end);
    uint32_t first_pattern = t->next_pattern;
    if (addressor) {                               /* what it does is in the record of its global, which names it */
        t->pg->addressors++;
        t->pg->converted++;
        write_head(t, &h, sig, false);
        return;
    }
    if (defined) {
        if (t->sig->gen) *ONE_PUSH(&t->arena, &t->scopes) = t->sig->gen;
        convert_body(t, body);
        if (t->failed) puts_(t->out, "\n// not converted, see the report\n");
        else t->pg->converted++;
    }
    bool write = defined && !t->failed;
    if (write && t->patterns.count) {
        put(t->out, sv_make(t->patterns.items, t->patterns.count));
        puts_(t->out, "\n");
    } else {
        t->next_pattern = first_pattern;
        if (write) puts_(t->out, "\n");
    }
    write_head(t, &h, sig, write);
    if (!write) return;
    put(t->out, sv_make(t->body.items, t->body.count));
    puts_(t->out, "}\n");
    note_opaque(t);
}

/* ---- Declarations of the module ---- */

static void add_name(Tool *t, StrView name, StrView alias, Proto *proto) {
    name = plain(name);
    Name *n = map_get(&t->names, name);
    if (n) { n->twice = true; return; }
    n = ONE_NEW(&t->arena, Name);
    n->module = t->pg->module;
    n->name = name;
    n->alias = alias;
    n->proto = proto;
    map_put(&t->arena, &t->names, name, n);
}

/* `A, B & C where ...` as a list; an alias such as Codable gives what it stands for. */
static void add_bounds(Tool *t, Words *to, StrView text) {
    for (uint32_t from = 0, i = 0; i <= text.len; i++) {
        if (i < text.len && text.ptr[i] != ',' && text.ptr[i] != '&') continue;
        StrView one = sv_trim(sv_make(text.ptr + from, i - from));
        from = i + 1;
        if (!one.len || in_list("AnyObject Any Copyable Escapable ~Copyable ~Escapable", one)) continue;
        const Name *n = map_get(&t->pg->names, one);
        if (n && n->alias.len && !map_get(&t->names, one)) add_bounds(t, to, n->alias);
        else *ONE_PUSH(&t->arena, to) = one;
    }
}

/* What stands behind a colon, up to `where`, `=`, `{` or the end. */
static StrView clause(StrView line) {
    const char *end = line.ptr + line.len;
    for (const char *p = line.ptr; p < end; p++) {
        if (*p == '{' || *p == '=') return sv_range(line.ptr, p);
        if (*p == ' ' && end - p >= 7 && memcmp(p, " where ", 7) == 0) return sv_range(line.ptr, p);
    }
    return line;
}

typedef struct Scope { StrView path; Proto *proto; } Scope;

static const char modifiers[] =
    "public internal private fileprivate open final indirect static class override mutating nonmutating required "
    "convenience lazy weak unowned nonisolated dynamic optional prefix postfix infix";

static StrView skip_modifiers(Tool *t) {           /* the keyword of the declaration */
    for (;;) {
        StrView w = peek_attribute(t);
        if (w.len) {
            t->at += w.len;
            if (t->at < t->end && *t->at == '(') t->at = behind_match(t->at, t->end);
            continue;
        }
        const char *at = t->at;
        w = word(t);
        bool is_type = sv_eq_cstr(w, "class") && !in_list("func var subscript let", peek_word(t));
        if (!w.len || is_type || !in_list(modifiers, w)) {
            if (!w.len) t->at = at;
            return w;
        }
    }
}

static Proto *add_protocol(Tool *t, StrView path, StrView name) {
    Proto *p = ONE_NEW(&t->arena, Proto);
    p->full = sv_from_cstr(one_printf(&t->arena, "%.*s.%.*s%s%.*s", (int)t->pg->module.len, t->pg->module.ptr,
                                      (int)path.len, path.ptr, path.len ? "." : "", (int)name.len, name.ptr));
    if (looking_at(t, "<")) t->at = behind_match(t->at, t->end);
    if (eat(t, ":")) add_bounds(t, &p->bases, clause(sv_range(t->at, t->end)));
    map_put(&t->arena, &t->protos, p->full, p);
    if (!path.len) return p;
    Proto *same = map_get(&t->nested, plain(name));
    if (same) same->twice = true;
    else map_put(&t->arena, &t->nested, plain(name), p);
    return p;
}

static void add_assoc(Tool *t, Proto *p) {
    Assoc a = {word(t), {0}};
    if (eat(t, ":")) add_bounds(t, &a.bounds, clause(sv_range(t->at, t->end)));
    *ONE_PUSH(&t->arena, &p->assocs) = a;
}

/* Notes the types at the top level, and all protocols. The printer puts one declaration on a line. */
static void note_declaration(Tool *t, StrView line, Scope *stack, uint32_t depth) {
    read_line(t, line);
    StrView keyword = skip_modifiers(t);
    Scope scope = depth ? stack[depth - 1] : (Scope){sv_empty(), NULL};
    Scope next = {scope.path, NULL};
    if (in_list("struct class enum protocol actor extension", keyword)) {
        StrView name = word(t);
        while (looking_at(t, ".")) {
            t->at++;
            StrView part = word(t);
            name = sv_range(name.ptr, part.ptr + part.len);
        }
        if (sv_eq_cstr(keyword, "protocol")) next.proto = add_protocol(t, scope.path, name);
        if (!depth && !sv_eq_cstr(keyword, "extension")) add_name(t, name, sv_empty(), next.proto);
        next.path = sv_from_cstr(one_printf(&t->arena, "%.*s%s%.*s", (int)scope.path.len, scope.path.ptr,
                                            scope.path.len ? "." : "", (int)name.len, name.ptr));
    } else if (sv_eq_cstr(keyword, "typealias") && !depth) {
        StrView name = word(t);
        if (eat(t, "=")) add_name(t, name, sv_trim(sv_range(t->at, t->end)), NULL);
    } else if (sv_eq_cstr(keyword, "associatedtype") && scope.proto) {
        add_assoc(t, scope.proto);
    }
    stack[depth] = next;
}

static bool drop_word(StrView *line) {             /* attributes that only this printer writes */
    static const char *const drop[] = {"@_hasStorage ", "@_hasInitialValue ", "@_inheritsConvenienceInitializers ",
                                       "@_hasMissingDesignatedInitializers ", "@objc deinit"};
    for (size_t i = 0; i < sizeof drop / sizeof *drop; i++) {
        if (!sv_starts_with_cstr(*line, drop[i])) continue;
        uint32_t n = (uint32_t)strlen(drop[i]);
        if (sv_starts_with_cstr(*line, "@objc deinit")) n = 6;
        line->ptr += n;
        line->len -= n;
        return true;
    }
    return false;
}

/* The part of a declaration behind its attributes. Swift has no word for how a weak variable is stored, and no name with
 * `$s` in front, which is what a macro makes: those get a `_` for the `$`. No function that uses one is converted. */
static void write_plain_declaration(Tool *t, OneText *out, StrView text) {
    static const char *const storage[] = {"@sil_weak ", "@sil_unowned ", "@sil_unmanaged "};
    const char *end = text.ptr + text.len;
    for (const char *p = text.ptr; p < end;) {
        const char *q = p;
        StrView rest = sv_range(p, end);
        for (size_t i = 0; i < sizeof storage / sizeof *storage; i++)
            if (sv_starts_with_cstr(rest, storage[i])) q = p + strlen(storage[i]);
        if (q > p) { p = q; continue; }
        bool starts = p == text.ptr || !is_word_char(p[-1]);
        if (starts && sv_starts_with_cstr(rest, "$s")) {
            leave_out(t, "`$` of a name that a macro made", sv_empty());
            puts_(out, "_");
            p++;
            continue;
        }
        const char *close = *p == '`' ? memchr(p + 1, '`', (size_t)(end - p - 1)) : NULL;
        q = *p == '"' ? behind_match(p, end) : close ? close + 1 : p + 1;
        put(out, sv_range(p, q));
        p = q;
    }
}

/* Writes one line. True: the accessors of a stored variable begin here and go on; they are none that anybody wrote. */
static bool write_declaration(Tool *t, OneText *out, StrView line) {
    if (sv_eq_cstr(line, "import Builtin") || sv_eq_cstr(line, "import Swift") || sv_eq_cstr(line, "import SwiftShims")) return false;
    StrView text = sv_trim(line);
    put(out, sv_range(line.ptr, text.ptr));
    bool stored = false;
    while (text.len) {
        stored |= sv_starts_with_cstr(text, "@_hasStorage ");
        if (drop_word(&text)) continue;
        const char *space_at = memchr(text.ptr, ' ', text.len);
        if (*text.ptr != '@' || !space_at) break;
        const char *end = memchr(text.ptr, '(', (size_t)(space_at - text.ptr));
        end = end ? behind_match(end, text.ptr + text.len) : space_at;
        while (end < text.ptr + text.len && *end == ' ') end++;
        put(out, sv_range(text.ptr, end));
        text = sv_range(end, text.ptr + text.len);
    }
    const char *accessors = stored ? memchr(text.ptr, '{', text.len) : NULL;
    bool open = accessors && !sv_ends_with(text, "}");
    if (accessors) text = sv_trim(sv_range(text.ptr, accessors));
    write_plain_declaration(t, out, text);
    puts_(out, "\n");
    return open;
}

static bool is_sil_item(StrView line) {
    return sv_starts_with_cstr(line, "sil ") || (sv_starts_with_cstr(line, "sil_") && !sv_starts_with_cstr(line, "sil_stage"));
}

static void whole_file_reason(Tool *t, const char *what) {
    start_function(t);
    fail(t, "%s", what);
}

static void convert_declarations(Tool *t, Lines l) {
    StrView line;
    ONE_VEC(Scope) stack = {0};
    uint32_t depth = 0;
    puts_(t->out, "decls {\n");
    while (next_line(&l, &line) && !is_sil_item(line)) {
        line = without_comment(line);
        if (sv_starts_with_cstr(line, "sil_stage") || !sv_trim(line).len) continue;
        if (sv_starts_with_cstr(line, "import ") && !in_list("Builtin Swift SwiftShims", sv_make(line.ptr + 7, line.len - 7)))
            t->imports = true;
        StrView text = sv_trim(line);
        if (write_declaration(t, t->out, line)) {
            while (next_line(&l, &line) && !sv_eq_cstr(sv_trim(line), "}")) { }
            continue;
        }
        if (sv_eq_cstr(text, "}")) { if (depth) depth--; continue; }
        while (stack.count <= depth) ONE_PUSH(&t->arena, &stack);
        note_declaration(t, text, stack.items, depth);
        if (sv_ends_with(text, "{")) depth++;
    }
    puts_(t->out, "}\n");
    if (depth) whole_file_reason(t, "text ends inside of a declaration");
}

/* ---- Globals ---- */

static StrView symbol_behind(Lines body, const char *op, bool last) {
    StrView line, found = sv_empty();
    while (next_line(&body, &line)) {
        const char *at = NULL;
        size_t n = strlen(op);
        for (uint32_t i = 0; i + n < line.len && !at; i++) if (memcmp(line.ptr + i, op, n) == 0) at = line.ptr + i + n;
        if (!at) continue;
        const char *end = at;
        while (end < line.ptr + line.len && *end != ' ') end++;
        found = sv_range(at, end);
        if (!last) break;
    }
    return found;
}

/* Before anything is written: which function is the addressor of which global. */
static void note_addressor(Tool *t, StrView line, Lines body) {
    Head h = {0};
    read_line(t, without_comment(line));
    if (!read_head(t, &h) || !has_blocks(body)) return;
    Addressor *a = ONE_NEW(&t->arena, Addressor);
    a->symbol = h.symbol;
    a->token = symbol_behind(body, "= global_addr ", false);
    a->once = symbol_behind(body, "= function_ref ", false);
    StrView global = symbol_behind(body, "= global_addr ", true);
    if (!a->once.len || !a->token.len || sv_eq(global, a->token)) return;
    map_put(&t->arena, &t->addressors, global, a);
    map_put(&t->arena, &t->addressors, h.symbol, a);
    map_put(&t->arena, &t->tokens, a->token, a);
}

static void convert_global(Tool *t, StrView line) {   /* sil_global hidden [let] @x : $T */
    start_function(t);
    t->symbol = without_comment(line);
    read_line(t, t->symbol);
    need(t, "sil_global");
    const char *linkage = "";
    bool let = false;
    for (space(t); !done(t) && *t->at != '@'; space(t)) {
        if (eat(t, "[let]")) { let = true; continue; }
        if (*t->at == '[') {
            t->at++;
            StrView flag = word(t);
            if (!sv_eq_cstr(flag, "serialized")) fail(t, "flag of a global without counterpart: %.*s", (int)flag.len, flag.ptr);
            else leave_out(t, "flag of a global: ", flag);
            need(t, "]");
            continue;
        }
        linkage = linkage_of(word(t));
        if (!linkage) fail(t, "linkage not known");
    }
    write_symbol(t);
    StrView symbol = sv_make(t->line.items, t->line.count);
    if (map_get(&t->tokens, symbol)) return;
    need(t, ": $");
    const char *type = type_text(t, read_type(t));
    if (!done(t)) fail(t, "global with a static initial value");
    if (t->line_failed) {
        one_text(t->out, "// not converted: sil_global %.*s\n", (int)symbol.len, symbol.ptr);
        return;
    }
    one_text(t->out, "sil_global %s%s", linkage, let ? "[let] " : "");
    const Addressor *a = map_get(&t->addressors, symbol);
    if (a) one_text(t->out, "[addressor=%.*s] [once=%.*s] [token=%.*s] ", (int)a->symbol.len, a->symbol.ptr,
                    (int)a->once.len, a->once.ptr, (int)a->token.len, a->token.ptr);
    one_text(t->out, "%.*s : $%s\n", (int)symbol.len, symbol.ptr, type);
}

/* ---- One file ---- */

/* The lines of an item behind its first one, up to a line that is `}`; empty if the first line opens nothing. */
static Lines item_body(Lines *l, StrView line, bool *closed) {
    Lines body = {l->at, l->at};
    *closed = true;
    if (!sv_ends_with(without_comment(line), "{")) return body;
    StrView next;
    while (next_line(l, &next)) {
        if (sv_starts_with_cstr(next, "}")) return body;
        body.end = l->at;
    }
    *closed = false;
    return body;
}

/* What the first pass notes by symbol: the line `// Box.get()` above a function, and the head of its first block. */
static void note_function_item(Tool *t, StrView comment, StrView line, Lines body) {
    const char *at = memchr(line.ptr, '@', line.len);
    if (!at) return;
    const char *end = memchr(at, ' ', (size_t)(line.ptr + line.len - at));
    StrView symbol = sv_range(at, end ? end : line.ptr + line.len), entry;
    StrView *notes = ONE_NEW_N(&t->arena, StrView, 3), head = without_comment(line);
    const char *type = strstr(head.ptr, " : $");
    if (type && type < head.ptr + head.len && sv_has(head, "@_opaqueReturnTypeOf(")) {
        const char *stop = head.ptr + head.len;
        if (stop[-1] == '{') stop--;
        notes[2] = sv_trim(sv_range(type + 4, stop));
        map_put(&t->arena, &t->own_types, symbol, &notes[2]);
    }
    notes[0] = comment;
    if (comment.len) map_put(&t->arena, &t->comments, symbol, &notes[0]);
    while (next_line(&body, &entry))
        if (sv_starts_with_cstr(entry, "bb0")) {
            notes[1] = without_comment(entry);
            map_put(&t->arena, &t->entries, symbol, &notes[1]);
            return;
        }
}

/* `// init(n:) in Result #1 in outer()`: the only place that tells of a type inside a function. */
static void note_local(Tool *t, StrView comment) {
    for (uint32_t i = 1; i + 2 < comment.len; i++) {
        if (comment.ptr[i] != '#' || comment.ptr[i - 1] != ' ' || !isdigit((unsigned char)comment.ptr[i + 1])) continue;
        uint32_t from = i - 1;
        while (from && is_word_char(comment.ptr[from - 1])) from--;
        StrView name = sv_make(comment.ptr + from, i - 1 - from);
        if (name.len) map_put(&t->arena, &t->locals, name, t);
    }
}

static void convert_items(Tool *t, Lines l, bool first_pass) {
    StrView line, comment = sv_empty();
    while (next_line(&l, &line)) {
        if (first_pass && sv_starts_with_cstr(line, "// ")) note_local(t, line);
        if (!line.len) comment = line;
        if (sv_starts_with_cstr(line, "// ") && !comment.len) comment = sv_make(line.ptr + 3, line.len - 3);
        if (!is_sil_item(line)) continue;
        bool closed;
        Lines body = item_body(&l, line, &closed);
        if (first_pass && sv_starts_with_cstr(line, "sil ")) note_function_item(t, comment, line, body);
        if (first_pass) {
            const char *flag = " [global_init] ";
            for (uint32_t i = 0; i + 15 < line.len && line.ptr[i] != '@'; i++)
                if (memcmp(line.ptr + i, flag, 15) == 0) note_addressor(t, line, body);
        } else if (sv_starts_with_cstr(line, "sil ")) {
            convert_function(t, line, body, closed);
        } else if (!closed) {
            whole_file_reason(t, "text ends inside of an item");
        } else if (sv_starts_with_cstr(line, "sil_global ")) {
            convert_global(t, line);
        } else {
            const char *end = memchr(line.ptr, ' ', line.len);
            leave_out(t, "made from the declarations: ", sv_range(line.ptr, end ? end : line.ptr + line.len));
        }
    }
}

static void convert_file(Program *pg, const char *path, StrView text, OneText *out) {
    Tool tool;
    memset(&tool, 0, sizeof tool);
    Tool *t = &tool;
    t->pg = pg;
    t->path = path;
    arena_init(&t->arena, 1u << 20);
    t->out = out;
    t->body.arena = t->line.arena = t->patterns.arena = t->opaques.arena = &t->arena;
    pg->files++;
    Lines all = {text.ptr, text.ptr + text.len}, l = all;
    StrView line;
    bool raw = next_line(&l, &line) && sv_starts_with_cstr(line, "sil_stage raw") && !pg->raw.len;
    if (l.at == all.at || !sv_starts_with_cstr(line, "sil_stage ")) whole_file_reason(t, "text does not begin with sil_stage");
    one_text(out, "sil_stage %s\n\n", raw ? "raw" : "canonical");
    convert_declarations(t, pg->raw.len ? (Lines){pg->raw.ptr, pg->raw.ptr + pg->raw.len} : all);
    puts_(out, "\n");
    convert_items(t, all, true);
    OneText rest = {out->arena, NULL, 0, 0};
    t->out = &rest;
    convert_items(t, all, false);
    if (t->opaques.count) {
        put(out, sv_make(t->opaques.items, t->opaques.count));
        puts_(out, "\n");
    }
    if (rest.count) put(out, sv_make(rest.items, rest.count));
    arena_free(&t->arena);
}

/* ---- The program ---- */

static _Noreturn void die(const char *what, const char *detail) {
    fprintf(stderr, "sil_to_ir: %s: %s\n", what, detail);
    exit(2);
}

static StrView read_file(Arena *a, const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) die(path, strerror(errno));
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    rewind(f);
    if (size < 0 || size > INT32_MAX) die(path, "too large");
    char *text = arena_alloc(a, (size_t)size + 1, 1);
    if (fread(text, 1, (size_t)size, f) != (size_t)size) die(path, "cannot be read");
    text[size] = 0;
    fclose(f);
    return sv_make(text, (uint32_t)size);
}

static Name *library_name(Program *pg, StrView full) {   /* "Swift.Int": the module ends at the first dot */
    const char *dot = memchr(full.ptr, '.', full.len);
    if (!dot) die("names file, no module", arena_copy_cstr(&pg->arena, one_printf(&pg->arena, "%.*s", (int)full.len, full.ptr)));
    Name *n = ONE_NEW(&pg->arena, Name);
    n->module = sv_range(full.ptr, dot);
    n->name = sv_range(dot + 1, full.ptr + full.len);
    Name *before = map_get(&pg->names, n->name);
    n->always = in_list("Swift _Concurrency _StringProcessing", n->module);
    if (before && !sv_eq(before->module, n->module)) before->twice = true;
    else map_put(&pg->arena, &pg->names, n->name, n);
    map_put(&pg->arena, &pg->modules, n->module, n);
    return n;
}

static StrView take_until(StrView *s, const char *stops) {
    uint32_t i = 0;
    while (i < s->len && !strchr(stops, s->ptr[i])) i++;
    StrView head = sv_trim(sv_make(s->ptr, i));
    s->ptr += i;
    s->len -= i;
    return head;
}

static void split_names(Program *pg, StrView text, Words *to) {
    while (text.len) {
        StrView one = take_until(&text, ",&");
        if (one.len && !in_list("AnyObject Any", one)) *ONE_PUSH(&pg->arena, to) = one;
        if (text.len) text.ptr++, text.len--;
    }
}

/* protocol M.P : M.Q, M.R { Element, Iterator: Swift.IteratorProtocol & M.S } */
static void library_protocol(Program *pg, StrView rest) {
    StrView full = take_until(&rest, " :{");
    Proto *p = ONE_NEW(&pg->arena, Proto);
    p->full = full;
    library_name(pg, full)->proto = p;
    map_put(&pg->arena, &pg->protos, full, p);
    take_until(&rest, ":{");
    if (rest.len && *rest.ptr == ':') {
        rest.ptr++, rest.len--;
        split_names(pg, take_until(&rest, "{"), &p->bases);
    }
    while (rest.len && *rest.ptr != '}') {
        rest.ptr++, rest.len--;
        Assoc a = {take_until(&rest, ":,}"), {0}};
        if (rest.len && *rest.ptr == ':') {
            rest.ptr++, rest.len--;
            split_names(pg, take_until(&rest, ",}"), &a.bounds);
        }
        if (a.name.len) *ONE_PUSH(&pg->arena, &p->assocs) = a;
    }
}

static void read_names(Program *pg, const char *path) {
    StrView text = read_file(&pg->arena, path), line;
    for (Lines l = {text.ptr, text.ptr + text.len}; next_line(&l, &line);) {
        const char *hash = memchr(line.ptr, '#', line.len);
        line = sv_trim(hash ? sv_range(line.ptr, hash) : line);
        if (!line.len) continue;
        StrView kind = take_until(&line, " ");
        line = sv_trim(line);
        if (sv_eq_cstr(kind, "type")) library_name(pg, line);
        else if (sv_eq_cstr(kind, "protocol")) library_protocol(pg, line);
        else if (sv_eq_cstr(kind, "alias")) {
            Name *n = library_name(pg, take_until(&line, " ="));
            take_until(&line, "=");
            if (line.len) n->alias = sv_trim(sv_make(line.ptr + 1, line.len - 1));
        } else die("names file, line not understood", one_printf(&pg->arena, "%.*s", (int)line.len, line.ptr));
    }
}

static void read_tables(Program *pg) {
    static const char *const op_names[] = {
#define IR_OP(ID, name, operands, results, attributes, flags) #name,
#include "ir_ops.def"
    };
    static const char *const builtin_names[] = {
#define ONE_BUILTIN(ID, name, operands, results, who, flags) name,
#include "builtins.def"
#undef ONE_BUILTIN
    };
    for (size_t i = 0; i < sizeof op_names / sizeof *op_names; i++)
        map_put(&pg->arena, &pg->ops, sv_from_cstr(op_names[i]), pg);
    for (size_t i = 0; i < sizeof ops / sizeof *ops; i++) {
        size_t *at = ONE_NEW(&pg->arena, size_t);
        *at = i;
        map_put(&pg->arena, &pg->forms, sv_from_cstr(ops[i].sil), at);
    }
    for (size_t i = 0; i < sizeof builtin_names / sizeof *builtin_names; i++) {
        StrView name = sv_from_cstr(builtin_names[i]);
        if (sv_ends_with(name, "*")) *ONE_PUSH(&pg->arena, &pg->builtin_stems) = sv_make(name.ptr, name.len - 1);
        else map_put(&pg->arena, &pg->builtins, name, pg);
    }
}

static int by_places(const void *a, const void *b) {
    const Count *x = *(Count *const *)a, *y = *(Count *const *)b;
    if (x->funcs != y->funcs) return x->funcs < y->funcs ? 1 : -1;
    if (x->places != y->places) return x->places < y->places ? 1 : -1;
    uint32_t n = x->text.len < y->text.len ? x->text.len : y->text.len;
    int order = memcmp(x->text.ptr, y->text.ptr, n);
    return order ? order : (x->text.len > y->text.len) - (x->text.len < y->text.len);
}

static void report_tally(FILE *f, Tally *t, const char *title, bool examples) {
    if (!t->items.count) return;
    qsort(t->items.items, t->items.count, sizeof *t->items.items, by_places);
    fprintf(f, "\n%s\n%9s %7s\n", title, "functions", "places");
    for (uint32_t i = 0; i < t->items.count; i++) {
        const Count *c = t->items.items[i];
        fprintf(f, "%9u %7u  %.*s", c->funcs, c->places, (int)c->text.len, c->text.ptr);
        fprintf(f, examples && c->example[0] ? "   e.g. %s\n" : "\n", c->example);
    }
}

static void report(Program *pg, FILE *f) {
    double share = pg->funcs ? 100.0 * pg->converted / pg->funcs : 100.0;
    fprintf(f, "%u files, %u functions with a body, %u converted (%.1f %%), %u of them addressors that became part of "
               "their global; %u declarations\n",
            pg->files, pg->funcs, pg->converted, share, pg->addressors, pg->declarations);
    report_tally(f, &pg->reasons, "not converted, by reason", true);
    report_tally(f, &pg->left_out, "left out of what was converted, no meaning for code", false);
}

static void write_output(Program *pg, const char *dir, const char *path, const OneText *text) {
    if (!dir) {
        fwrite(text->items, 1, text->count, stdout);
        return;
    }
    const char *base = strrchr(path, '/');
    base = base ? base + 1 : path;
    const char *dot = strrchr(base, '.');
    int n = dot ? (int)(dot - base) : (int)strlen(base);
    const char *to = one_printf(&pg->arena, "%s/%.*s.ir", dir, n, base);
    if (map_get(&pg->outputs, sv_from_cstr(to))) die("two inputs for one output", to);
    map_put(&pg->arena, &pg->outputs, sv_from_cstr(to), pg);
    FILE *f = fopen(to, "wb");
    if (!f) die(to, strerror(errno));
    fwrite(text->items, 1, text->count, f);
    if (fclose(f)) die(to, strerror(errno));
}

static int run(int argc, char **argv) {
    Program pg;
    memset(&pg, 0, sizeof pg);
    arena_init(&pg.arena, 1u << 16);
    pg.module = sv_from_cstr("M");
    const char *out_dir = NULL, *report_path = NULL;
    read_tables(&pg);
    Arena files;
    arena_init(&files, 1u << 20);
    for (int i = 1; i < argc; i++) {
        bool more = i + 1 < argc;
        if (more && !strcmp(argv[i], "--names")) read_names(&pg, argv[++i]);
        else if (more && !strcmp(argv[i], "--module")) pg.module = sv_from_cstr(argv[++i]);
        else if (more && !strcmp(argv[i], "--canonical-of")) pg.raw = read_file(&pg.arena, argv[++i]);
        else if (more && !strcmp(argv[i], "--out-dir")) out_dir = argv[++i];
        else if (more && !strcmp(argv[i], "--report")) report_path = argv[++i];
        else if (argv[i][0] == '-') die("option not known", argv[i]);
        else {
            OneText out = {&files, NULL, 0, 0};
            convert_file(&pg, argv[i], read_file(&files, argv[i]), &out);
            write_output(&pg, out_dir, argv[i], &out);
            arena_reset(&files);
        }
    }
    if (!pg.files) die("usage", "sil_to_ir --names FILE [--module M] [--out-dir DIR] [--report FILE] [--canonical-of RAW.sil] FILE.sil ...");
    FILE *f = report_path ? fopen(report_path, "wb") : stderr;
    if (!f) die(report_path, strerror(errno));
    report(&pg, f);
    if (f != stderr) fclose(f);
    bool complete = !pg.reasons.items.count;
    arena_free(&files);
    arena_free(&pg.arena);
    return complete ? 0 : 1;
}

typedef struct Args { int argc; char **argv; int status; } Args;
static void *run_in_thread(void *p) {
    Args *args = p;
    args->status = run(args->argc, args->argv);
    return NULL;
}

/* 0: everything is converted. 1: something is not, the report says what. 2: nothing was done, for the reason printed. */
int main(int argc, char **argv) {
    Args args = {argc, argv, 2};
    pthread_t thread;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    if (pthread_attr_setstacksize(&attr, (size_t)1 << 29) || pthread_create(&thread, &attr, run_in_thread, &args)) die("no thread", strerror(errno));
    pthread_join(thread, NULL);
    pthread_attr_destroy(&attr);
    return args.status;
}
