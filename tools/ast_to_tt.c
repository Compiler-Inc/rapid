/*
 * ast_to_tt.c: turns the typed-tree dump of the stock compiler into the text form of our typed tree (one/tt.h).
 *
 *     ast_to_tt --module M --out DIR [--swift-version 5|6] [--protocols FILE] [--stats FILE]
 *               Name.swift Name.json Name.txt [Name2.swift ...]
 *
 * Takes three files per source file of one module: the source, and what `swiftc -frontend -dump-ast` prints as JSON and
 * as text. Both dumps come from the same walk over the same tree and complement each other: JSON has exact (mangled)
 * types and declarations, the text says which expressions are places and where a local variable is declared. The
 * expressions of both are therefore matched one by one; a file where the numbers differ is refused.
 *
 * Writes DIR/Name.tt. A body with something that has no exact counterpart is written as `refused="<reason>"` without
 * statements, never approximately. --stats gets one line per body: "ok" or "refused", the reason, the name.
 * --protocols: symbols of libraries, one per line. Those that end in Tl and Tb tell which protocol declares an associated type.
 */
#include "one.h"

#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define KNOWN_WORDS 26

static _Noreturn void die(const char *what, const char *arg) {
    fprintf(stderr, "ast_to_tt: %s: %s\n", what, arg);
    exit(2);
}

/* ---- Hash table from text to pointer. Keys are not copied. ---- */

typedef struct MapEntry { StrView key; void *value; } MapEntry;
typedef struct Map { Arena *arena; MapEntry *slots; uint32_t cap, count; } Map;

static uint32_t text_hash(StrView s) {
    uint32_t h = 2166136261u;
    for (uint32_t i = 0; i < s.len; i++) h = (h ^ (unsigned char)s.ptr[i]) * 16777619u;
    return h;
}

static MapEntry *map_slot(MapEntry *slots, uint32_t cap, StrView key) {
    uint32_t i = text_hash(key) & (cap - 1);
    while (slots[i].key.ptr && !sv_eq(slots[i].key, key)) i = (i + 1) & (cap - 1);
    return &slots[i];
}

static void map_grow(Map *m) {
    uint32_t cap = m->cap ? m->cap * 2 : 64;
    MapEntry *slots = ONE_NEW_N(m->arena, MapEntry, cap);
    for (uint32_t i = 0; i < m->cap; i++)
        if (m->slots[i].key.ptr) *map_slot(slots, cap, m->slots[i].key) = m->slots[i];
    m->slots = slots;
    m->cap = cap;
}

/* The place for the value of `key`; NULL in it if the key is new. Valid until the next call. */
static void **map_at(Map *m, StrView key) {
    if (m->count * 2 >= m->cap) map_grow(m);
    MapEntry *e = map_slot(m->slots, m->cap, key);
    if (!e->key.ptr) {
        e->key = key.ptr ? key : sv_empty();
        m->count++;
    }
    return &e->value;
}

static void *map_get(const Map *m, StrView key) {
    return m->cap ? map_slot(m->slots, m->cap, key)->value : NULL;
}

/* ---- Demangled names: types and declarations as one kind of node ----
 * Nodes are interned, so equal types are the same pointer. */

typedef enum NodeKind {
    N_MODULE = 1, N_IDENT, N_PRIVATE, N_LOCAL_NAME,     /* PRIVATE, LOCAL_NAME: the name behind the discriminator */
    N_STRUCT, N_ENUM, N_CLASS, N_PROTOCOL, N_ALIAS,     /* kids: context, name */
    N_EXTENSION,                                        /* kids: module, type */
    N_BOUND,                                            /* kids: nominal, one ARGS per level, outermost first */
    N_ARGS,
    N_BUILTIN, N_TUPLE, N_ELEM,                         /* ELEM: text is the label, num != 0 for a variadic one */
    N_FUNC,                                             /* kids: params (type), result; `num` F_*; more kids: actor, error */
    N_META, N_EXIST, N_ANY_OBJECT,                      /* EXIST kids: protocols, then superclass, ANY_OBJECT or a REQ */
    N_PARAM, N_ASSOC,                                   /* PARAM: num is depth << 16 | index. ASSOC kids: base, protocol */
    N_OPAQUE_RESULT,                                    /* the `some` of the declaration itself; num is its number */
    N_OPAQUE,                                           /* kids: declaration, ARGS ..; num is its number */
    N_SELF_TYPE, N_INOUT, N_SHARED, N_OWNED, N_ISOLATED, N_SENDING, N_WEAK, N_UNOWNED, N_UNMANAGED,
    N_PACK, N_EXPANSION, N_PACK_ELEMENT, N_INTEGER,
    N_FUNCTION, N_INIT, N_ALLOC_INIT, N_DEINIT, N_VAR, N_SUBSCRIPT, N_STATIC, N_LABELS, /* declarations */
    N_REQ, N_SIG,                                       /* REQ: subject, other; text is the kind */
    N_OPENED,                                           /* kid: the existential; num: number in the body. Made by us */
    /* Only on the stack of the demangler */
    N_EMPTY, N_FIRST, N_VARIADIC, N_THROWS, N_ASYNC, N_SENDABLE, N_ACTOR, N_ISO_ANY, N_ISO_CALLER, N_SENDING_RESULT,
    N_OPAQUE_OF, N_CONFORMANCE
} NodeKind;

enum {
    F_ASYNC = 1, F_THROWS = 2, F_SENDABLE = 4, F_NOESCAPE = 8, F_AUTOCLOSURE = 16, F_BLOCK = 32, F_C = 64, F_THIN = 128,
    F_ISO_ANY = 256, F_ISO_CALLER = 512, F_SENDING_RESULT = 1024, F_ACTOR = 2048, F_TYPED = 4096
};

enum { HAS_OPENED = 1, HAS_PARAM = 2, HAS_OPAQUE = 4, HAS_FOREIGN = 8, HAS_LOCAL = 16, HAS_ORDER = 32, HAS_BARE = 64 };

typedef struct Node Node;
struct Node {
    NodeKind kind;
    uint32_t num, has, id, kid_count;
    StrView text;
    const Node *const *kids;
};

typedef ONE_VEC(const Node *) NodeVec;

typedef struct Names {
    Arena *arena;
    const Node **table;         /* open hash of all nodes */
    uint32_t cap, count;
    Map by_mangled;             /* mangled text without prefix to Node */
    Map homes;                  /* "Swift.Task" to "_Concurrency": where the module in the symbols is not the real one */
} Names;

static uint32_t node_hash(NodeKind kind, StrView text, uint32_t num, const Node *const *kids, uint32_t n) {
    uint32_t h = text_hash(text) ^ (uint32_t)kind * 0x9e3779b1u ^ num * 0x85ebca6bu;
    for (uint32_t i = 0; i < n; i++) h = (h ^ kids[i]->id) * 16777619u + (h >> 13);
    return h ^ (h >> 15);
}

static uint32_t own_flags(NodeKind kind, StrView text) {
    if (kind == N_OPENED) return HAS_OPENED;
    if (kind == N_PARAM || kind == N_SELF_TYPE) return HAS_PARAM;
    if (kind == N_OPAQUE || kind == N_OPAQUE_RESULT) return HAS_OPAQUE;
    if (kind == N_LOCAL_NAME) return HAS_LOCAL;
    if (kind == N_EXIST && text.len) return HAS_ORDER;
    return kind == N_MODULE && sv_eq_cstr(text, "__C") ? HAS_FOREIGN : 0;
}

static bool node_same(const Node *x, NodeKind kind, StrView text, uint32_t num, const Node *const *kids, uint32_t n) {
    return x->kind == kind && x->num == num && x->kid_count == n && sv_eq(x->text, text) &&
           (n == 0 || memcmp(x->kids, kids, n * sizeof *kids) == 0);
}

static void names_grow(Names *names) {
    uint32_t cap = names->cap ? names->cap * 2 : 1024;
    const Node **table = ONE_NEW_N(names->arena, const Node *, cap);
    for (uint32_t i = 0; i < names->cap; i++) {
        const Node *x = names->table[i];
        if (!x) continue;
        uint32_t at = node_hash(x->kind, x->text, x->num, x->kids, x->kid_count) & (cap - 1);
        while (table[at]) at = (at + 1) & (cap - 1);
        table[at] = x;
    }
    names->table = table;
    names->cap = cap;
}

static const Node *node_make(Names *names, NodeKind kind, StrView text, uint32_t num, const Node *const *kids,
                             uint32_t n) {
    if (names->count * 2 >= names->cap) names_grow(names);
    uint32_t at = node_hash(kind, text, num, kids, n) & (names->cap - 1);
    for (; names->table[at]; at = (at + 1) & (names->cap - 1))
        if (node_same(names->table[at], kind, text, num, kids, n)) return names->table[at];
    Node *x = ONE_NEW(names->arena, Node);
    const Node **copy = n ? ONE_NEW_N(names->arena, const Node *, n) : NULL;
    x->has = own_flags(kind, text);
    if (kind == N_ASSOC && n == 1) x->has |= HAS_BARE;        /* its protocol is not known yet */
    for (uint32_t i = 0; i < n; i++) {
        copy[i] = kids[i];
        x->has |= kids[i]->has;
    }
    x->kind = kind;
    x->num = num;
    x->text = text;
    x->kids = copy;
    x->kid_count = n;
    x->id = ++names->count;
    names->table[at] = x;
    return x;
}

static const Node *node0(Names *names, NodeKind kind, const char *text) {
    return node_make(names, kind, sv_from_cstr(text), 0, NULL, 0);
}
static const Node *node1(Names *names, NodeKind kind, const Node *a) {
    return node_make(names, kind, sv_empty(), 0, &a, 1);
}
static const Node *node2(Names *names, NodeKind kind, const Node *a, const Node *b) {
    const Node *kids[] = {a, b};
    return node_make(names, kind, sv_empty(), 0, kids, 2);
}
static const Node *swift_type(Names *names, NodeKind kind, const char *module, const char *name) {
    return node2(names, kind, node0(names, N_MODULE, module), node0(names, N_IDENT, name));
}

/* The type `name` of a module as the symbols call it, in the module that has it. */
static const Node *at_home(Names *names, NodeKind kind, const Node *module, const Node *name) {
    if (names->homes.count && module->kind == N_MODULE) {
        const char *key = one_printf(names->arena, "%.*s.%.*s", (int)module->text.len, module->text.ptr, (int)name->text.len, name->text.ptr);
        const Node *home = map_get(&names->homes, sv_from_cstr(key));
        if (home) module = home;
    }
    return node2(names, kind, module, name);
}

/* ---- The demangler ----
 * The grammar is a stack machine: operators pop their operands. Everything that does not occur in types and names of
 * declarations is refused by returning NULL. */

typedef struct Dem {
    Names *names;
    const char *at, *end;
    NodeVec stack, subs;
    StrView words[KNOWN_WORDS];
    uint32_t word_count;
    bool bad;
} Dem;

static bool is_digit(char c) { return c >= '0' && c <= '9'; }
static bool is_lower(char c) { return c >= 'a' && c <= 'z'; }
static bool is_upper(char c) { return c >= 'A' && c <= 'Z'; }

static char peek(const Dem *d) { return d->at < d->end ? *d->at : 0; }
static char next(Dem *d) { return d->at < d->end ? *d->at++ : 0; }
static bool next_if(Dem *d, char c) {
    if (peek(d) != c) return false;
    d->at++;
    return true;
}
static const Node *bad(Dem *d) {
    d->bad = true;
    return NULL;
}
static void push(Dem *d, const Node *x) {
    if (x) *ONE_PUSH(d->names->arena, &d->stack) = x;
    else d->bad = true;
}
static const Node *subst(Dem *d, const Node *x) {
    if (x) *ONE_PUSH(d->names->arena, &d->subs) = x;
    return x;
}
static const Node *top(const Dem *d) { return d->stack.count ? d->stack.items[d->stack.count - 1] : NULL; }
static const Node *pop(Dem *d) { return d->stack.count ? d->stack.items[--d->stack.count] : NULL; }
static const Node *pop_kind(Dem *d, NodeKind kind) {
    const Node *x = top(d);
    return x && x->kind == kind ? pop(d) : NULL;
}

static bool is_type(const Node *x) {
    switch (x->kind) {
    case N_STRUCT: case N_ENUM: case N_CLASS: case N_PROTOCOL: case N_ALIAS: case N_BOUND: case N_BUILTIN: case N_TUPLE:
    case N_FUNC: case N_META: case N_EXIST: case N_PARAM: case N_ASSOC: case N_OPAQUE_RESULT: case N_OPAQUE:
    case N_SELF_TYPE: case N_INOUT: case N_SHARED: case N_OWNED: case N_ISOLATED: case N_SENDING: case N_WEAK:
    case N_UNOWNED: case N_UNMANAGED: case N_PACK: case N_EXPANSION: case N_PACK_ELEMENT: case N_INTEGER: return true;
    default: return false;
    }
}
static bool is_decl_name(const Node *x) {
    return x->kind == N_IDENT || x->kind == N_PRIVATE || x->kind == N_LOCAL_NAME;
}
static bool is_nominal(const Node *x) {
    return x->kind == N_STRUCT || x->kind == N_ENUM || x->kind == N_CLASS || x->kind == N_PROTOCOL || x->kind == N_ALIAS;
}
static bool is_entity(const Node *x) { return x->kind >= N_FUNCTION && x->kind <= N_STATIC; }

static const Node *pop_type(Dem *d) { return top(d) && is_type(top(d)) ? pop(d) : bad(d); }
static const Node *pop_name(Dem *d) { return top(d) && is_decl_name(top(d)) ? pop(d) : bad(d); }

static const Node *pop_module(Dem *d) {
    const Node *x = pop_kind(d, N_MODULE);
    if (x) return x;
    x = pop_kind(d, N_IDENT);
    return x ? node_make(d->names, N_MODULE, x->text, 0, NULL, 0) : NULL;
}

static const Node *pop_context(Dem *d) {
    const Node *x = pop_module(d);
    if (x) return x;
    x = top(d);
    if (!x) return bad(d);
    if (x->kind == N_BOUND) return pop(d)->kids[0];
    return is_nominal(x) || is_entity(x) || x->kind == N_EXTENSION ? pop(d) : bad(d);
}

static int natural(Dem *d) {
    if (!is_digit(peek(d))) return -1;
    int n = 0;
    while (is_digit(peek(d))) {
        if (n > 100000000) return -1;
        n = n * 10 + (next(d) - '0');
    }
    return n;
}
static int index_of(Dem *d) {
    if (next_if(d, '_')) return 0;
    int n = natural(d);
    return n >= 0 && next_if(d, '_') ? n + 1 : -1;
}

/* Remembers the words of a name: later names refer to them by letter. */
static void note_words(Dem *d, const char *s, uint32_t n) {
    int start = -1;
    for (uint32_t i = 0; i <= n; i++) {
        char c = i < n ? s[i] : 0;
        bool ends = c == '_' || c == 0 || (i > 0 && !is_upper(s[i - 1]) && is_upper(c));
        if (start >= 0 && ends) {
            if (i - (uint32_t)start >= 2 && d->word_count < KNOWN_WORDS)
                d->words[d->word_count++] = sv_make(s + start, i - (uint32_t)start);
            start = -1;
        }
        if (start < 0 && c && c != '_' && !is_digit(c)) start = (int)i;
    }
}

static const Node *identifier(Dem *d) {
    OneText out = {d->names->arena, NULL, 0, 0};
    bool words = false;
    if (next_if(d, '0')) {
        if (peek(d) == '0') return bad(d);      /* punycode: no such name in our inputs; refused, not misread */
        words = true;
    }
    do {
        while (words && (is_lower(peek(d)) || is_upper(peek(d)))) {
            char c = next(d);
            uint32_t w = (uint32_t)(is_lower(c) ? c - 'a' : c - 'A');
            if (is_upper(c)) words = false;
            if (w >= d->word_count) return bad(d);
            one_text_sv(&out, d->words[w]);
        }
        if (next_if(d, '0')) break;
        int n = natural(d);
        if (n <= 0 || n > d->end - d->at) return bad(d);
        one_text_sv(&out, sv_make(d->at, (uint32_t)n));
        note_words(d, d->at, (uint32_t)n);
        d->at += n;
    } while (words);
    return subst(d, node_make(d->names, N_IDENT, sv_make(out.items, out.count), 0, NULL, 0));
}

static const Node *operator_name(Dem *d) {
    static const char chars[] = "& @/= >    <*!|+?%-~   ^ .";
    const Node *id = pop_kind(d, N_IDENT);
    char fix = next(d);
    if (!id || (fix != 'i' && fix != 'p' && fix != 'P')) return bad(d);
    char *s = ONE_NEW_N(d->names->arena, char, id->text.len + 1);
    for (uint32_t i = 0; i < id->text.len; i++) {
        char c = id->text.ptr[i];
        s[i] = is_lower(c) ? chars[c - 'a'] : c;
        if (s[i] == ' ') return bad(d);
    }
    return node_make(d->names, N_IDENT, sv_make(s, id->text.len), 0, NULL, 0);
}

typedef struct Std { char letter; NodeKind kind; const char *name; } Std;
static const Std std_types[] = {
    {'A', N_STRUCT, "AutoreleasingUnsafeMutablePointer"}, {'a', N_STRUCT, "Array"}, {'b', N_STRUCT, "Bool"},
    {'D', N_STRUCT, "Dictionary"}, {'d', N_STRUCT, "Double"}, {'f', N_STRUCT, "Float"}, {'h', N_STRUCT, "Set"},
    {'I', N_STRUCT, "DefaultIndices"}, {'i', N_STRUCT, "Int"}, {'J', N_STRUCT, "Character"},
    {'N', N_STRUCT, "ClosedRange"}, {'n', N_STRUCT, "Range"}, {'O', N_STRUCT, "ObjectIdentifier"},
    {'P', N_STRUCT, "UnsafePointer"}, {'p', N_STRUCT, "UnsafeMutablePointer"}, {'q', N_ENUM, "Optional"},
    {'R', N_STRUCT, "UnsafeBufferPointer"}, {'r', N_STRUCT, "UnsafeMutableBufferPointer"}, {'S', N_STRUCT, "String"},
    {'s', N_STRUCT, "Substring"}, {'u', N_STRUCT, "UInt"}, {'V', N_STRUCT, "UnsafeRawPointer"},
    {'v', N_STRUCT, "UnsafeMutableRawPointer"}, {'W', N_STRUCT, "UnsafeRawBufferPointer"},
    {'w', N_STRUCT, "UnsafeMutableRawBufferPointer"}, {'B', N_PROTOCOL, "BinaryFloatingPoint"},
    {'E', N_PROTOCOL, "Encodable"}, {'e', N_PROTOCOL, "Decodable"}, {'F', N_PROTOCOL, "FloatingPoint"},
    {'G', N_PROTOCOL, "RandomNumberGenerator"}, {'H', N_PROTOCOL, "Hashable"}, {'j', N_PROTOCOL, "Numeric"},
    {'K', N_PROTOCOL, "BidirectionalCollection"}, {'k', N_PROTOCOL, "RandomAccessCollection"},
    {'L', N_PROTOCOL, "Comparable"}, {'l', N_PROTOCOL, "Collection"}, {'M', N_PROTOCOL, "MutableCollection"},
    {'m', N_PROTOCOL, "RangeReplaceableCollection"}, {'Q', N_PROTOCOL, "Equatable"}, {'T', N_PROTOCOL, "Sequence"},
    {'t', N_PROTOCOL, "IteratorProtocol"}, {'U', N_PROTOCOL, "UnsignedInteger"}, {'X', N_PROTOCOL, "RangeExpression"},
    {'x', N_PROTOCOL, "Strideable"}, {'Y', N_PROTOCOL, "RawRepresentable"}, {'y', N_PROTOCOL, "StringProtocol"},
    {'Z', N_PROTOCOL, "SignedInteger"}, {'z', N_PROTOCOL, "BinaryInteger"}, {0, 0, NULL}};
static const Std concurrency_types[] = {
    {'A', N_PROTOCOL, "Actor"}, {'C', N_STRUCT, "CheckedContinuation"}, {'c', N_STRUCT, "UnsafeContinuation"},
    {'E', N_STRUCT, "CancellationError"}, {'e', N_STRUCT, "UnownedSerialExecutor"}, {'F', N_PROTOCOL, "Executor"},
    {'f', N_PROTOCOL, "SerialExecutor"}, {'G', N_STRUCT, "TaskGroup"}, {'g', N_STRUCT, "ThrowingTaskGroup"},
    {'h', N_PROTOCOL, "TaskExecutor"}, {'I', N_PROTOCOL, "AsyncIteratorProtocol"}, {'i', N_PROTOCOL, "AsyncSequence"},
    {'J', N_STRUCT, "UnownedJob"}, {'M', N_CLASS, "MainActor"}, {'P', N_STRUCT, "TaskPriority"},
    {'S', N_STRUCT, "AsyncStream"}, {'s', N_STRUCT, "AsyncThrowingStream"}, {'T', N_STRUCT, "Task"},
    {'t', N_STRUCT, "UnsafeCurrentTask"}, {0, 0, NULL}};

static const Node *empty_tuple(Names *names) { return node_make(names, N_TUPLE, sv_empty(), 0, NULL, 0); }

static const Node *optional_of(Names *names, const Node *wrapped) {
    return node2(names, N_BOUND, swift_type(names, N_ENUM, "Swift", "Optional"), node1(names, N_ARGS, wrapped));
}

static const Node *standard(Dem *d) {
    if (next_if(d, 'o')) return node0(d->names, N_MODULE, "__C");
    if (next_if(d, 'C')) return node0(d->names, N_MODULE, "__C_Synthesized");
    if (next_if(d, 'g')) {
        const Node *t = pop_type(d);
        return t ? subst(d, optional_of(d->names, t)) : NULL;
    }
    int repeat = natural(d);
    const bool waits = next_if(d, 'c');
    const Std *s = waits ? concurrency_types : std_types;
    for (char c = next(d); s->letter && s->letter != c;) s++;
    if (!s->letter) return bad(d);
    const Node *x = swift_type(d->names, s->kind, waits ? "_Concurrency" : "Swift", s->name);
    while (repeat-- > 1) push(d, x);
    return x;
}

static const Node *back_reference(Dem *d) {
    int repeat = -1;
    for (;;) {
        char c = next(d);
        if (c == '_') {
            uint32_t i = (uint32_t)(repeat + 27);
            return i < d->subs.count ? d->subs.items[i] : bad(d);
        }
        if (is_lower(c) || is_upper(c)) {
            uint32_t i = (uint32_t)(is_lower(c) ? c - 'a' : c - 'A');
            if (i >= d->subs.count) return bad(d);
            while (repeat-- > 1) push(d, d->subs.items[i]);
            if (is_upper(c)) return d->subs.items[i];
            push(d, d->subs.items[i]);
            repeat = -1;
            continue;
        }
        if (!is_digit(c)) return bad(d);
        d->at--;
        repeat = natural(d);
    }
}

static const Node *builtin(Dem *d) {
    char c = next(d);
    static const struct { char c; const char *name; } plain[] = {
        {'b', "BridgeObject"}, {'B', "UnsafeValueBuffer"}, {'e', "Executor"}, {'I', "IntLiteral"}, {'O', "UnknownObject"},
        {'o', "NativeObject"}, {'D', "DefaultActorStorage"}, {'d', "NonDefaultDistributedActorStorage"},
        {'p', "RawPointer"}, {'j', "Job"}, {'c', "RawUnsafeContinuation"}, {'t', "SILToken"}, {'w', "Word"},
        {'P', "PackIndex"}};
    for (size_t i = 0; i < sizeof plain / sizeof *plain; i++)
        if (plain[i].c == c) return node0(d->names, N_BUILTIN, plain[i].name);
    int n = c == 'f' || c == 'i' || c == 'v' ? index_of(d) : -1;
    if (n <= 0) return bad(d);
    if (c == 'i') return node0(d->names, N_BUILTIN, one_printf(d->names->arena, "Int%d", n - 1));
    if (c == 'f') return node0(d->names, N_BUILTIN, one_printf(d->names->arena, "FPIEEE%d", n - 1));
    const Node *e = pop_type(d);
    if (!e || e->kind != N_BUILTIN) return bad(d);
    return node0(d->names, N_BUILTIN,
                 one_printf(d->names->arena, "Vec%dx%.*s", n - 1, (int)e->text.len, e->text.ptr));
}

static const Node *nominal(Dem *d, NodeKind kind) {
    const Node *name = pop_name(d), *cx = name ? pop_context(d) : NULL;
    return cx ? subst(d, at_home(d->names, kind, cx, name)) : NULL;
}

static void reverse(NodeVec *v) {
    for (uint32_t i = 0, j = v->count; i + 1 < j; i++) {
        const Node *t = v->items[i];
        v->items[i] = v->items[--j];
        v->items[j] = t;
    }
}

static const Node *from_vec(Dem *d, NodeKind kind, NodeVec *v) {
    reverse(v);
    return node_make(d->names, kind, sv_empty(), 0, v->items, v->count);
}

/* Lists of type arguments, one per level of nesting, innermost popped first. */
static bool pop_type_lists(Dem *d, NodeVec *lists) {
    Arena *a = d->names->arena;
    while (pop_kind(d, N_CONFORMANCE)) {}
    for (;;) {
        NodeVec args = {0};
        while (top(d) && is_type(top(d))) *ONE_PUSH(a, &args) = pop(d);
        *ONE_PUSH(a, lists) = from_vec(d, N_ARGS, &args);
        if (pop_kind(d, N_EMPTY)) break;
        if (!pop_kind(d, N_FIRST)) return false;
    }
    reverse(lists);
    return true;
}

static const Node *bound_generic(Dem *d) {
    NodeVec lists = {0}, kids = {0};
    if (!pop_type_lists(d, &lists)) return bad(d);
    const Node *t = pop_type(d);
    if (!t || !is_nominal(t)) return bad(d);
    *ONE_PUSH(d->names->arena, &kids) = t;
    for (uint32_t i = 0; i < lists.count; i++)
        if (lists.items[i]->kid_count) *ONE_PUSH(d->names->arena, &kids) = lists.items[i];
    return subst(d, node_make(d->names, N_BOUND, sv_empty(), 0, kids.items, kids.count));
}

static const Node *tuple(Dem *d, NodeKind kind) {
    NodeVec v = {0};
    if (pop_kind(d, N_EMPTY)) return from_vec(d, kind, &v);
    for (bool first = false; !first;) {
        first = pop_kind(d, N_FIRST) != NULL;
        bool variadic = kind == N_TUPLE && pop_kind(d, N_VARIADIC);
        const Node *label = kind == N_TUPLE ? pop_kind(d, N_IDENT) : NULL, *t = pop_type(d);
        if (!t) return NULL;
        *ONE_PUSH(d->names->arena, &v) =
            kind == N_TUPLE ? node_make(d->names, N_ELEM, label ? label->text : sv_empty(), variadic, &t, 1) : t;
    }
    return from_vec(d, kind, &v);
}

static const Node *func_params(Dem *d) {
    return pop_kind(d, N_EMPTY) ? node_make(d->names, N_TUPLE, sv_empty(), 0, NULL, 0) : pop_type(d);
}

static const Node *func_type(Dem *d, uint32_t flags) {
    if (pop_kind(d, N_SENDING_RESULT)) flags |= F_SENDING_RESULT;
    const Node *actor = pop_kind(d, N_ACTOR);
    if (pop_kind(d, N_ISO_ANY)) flags |= F_ISO_ANY;
    if (pop_kind(d, N_ISO_CALLER)) flags |= F_ISO_CALLER;
    const Node *error = pop_kind(d, N_THROWS);
    if (pop_kind(d, N_SENDABLE)) flags |= F_SENDABLE;
    if (pop_kind(d, N_ASYNC)) flags |= F_ASYNC;
    const Node *params = func_params(d), *result = params ? func_params(d) : NULL;
    if (!result) return bad(d);
    const Node *kids[4] = {params, result};
    uint32_t n = 2;
    if (actor) flags |= F_ACTOR, kids[n++] = actor->kids[0];
    if (error) flags |= F_THROWS;
    if (error && error->kid_count) flags |= F_TYPED, kids[n++] = error->kids[0];
    return node_make(d->names, N_FUNC, sv_empty(), flags, kids, n);
}

static uint32_t func_arity(const Node *t) {
    const Node *p = t->kids[0];
    return p->kind == N_TUPLE ? p->kid_count : 1;
}

/* Labels stand before the type: `y` for none at all, else one entry per parameter. NULL: there are no parameters. */
static const Node *pop_labels(Dem *d, const Node *type) {
    if (pop_kind(d, N_EMPTY)) return node_make(d->names, N_LABELS, sv_empty(), 0, NULL, 0);
    if (!type || type->kind != N_FUNC || func_arity(type) == 0) return NULL;
    const Node *x = top(d);
    if (!x || (x->kind != N_IDENT && x->kind != N_FIRST)) return NULL;
    NodeVec v = {0};
    for (uint32_t i = 0, n = func_arity(type); i < n; i++) {
        x = pop(d);
        if (!x || (x->kind != N_IDENT && x->kind != N_FIRST)) return bad(d);
        *ONE_PUSH(d->names->arena, &v) = x;
    }
    return from_vec(d, N_LABELS, &v);
}

static const Node *entity(Dem *d, NodeKind kind, const Node *type, const Node *labels, const Node *name) {
    const Node *cx = pop_context(d);
    if (!cx || !type) return bad(d);
    if (!name) name = node0(d->names, N_IDENT, "");
    if (!labels) labels = node_make(d->names, N_LABELS, sv_empty(), 0, NULL, 0);
    const Node *kids[] = {cx, name, labels, type};
    return node_make(d->names, kind, sv_empty(), 0, kids, 4);
}

static const Node *plain_function(Dem *d) {
    pop_kind(d, N_SIG);
    const Node *type = func_type(d, 0), *labels = pop_labels(d, type), *name = pop_name(d);
    return name ? entity(d, N_FUNCTION, type, labels, name) : NULL;
}

static const Node *init_or_deinit(Dem *d) {
    char c = next(d);
    if (c == 'd' || c == 'D') return entity(d, N_DEINIT, node0(d->names, N_BUILTIN, ""), NULL, NULL);
    if (c != 'c' && c != 'C') return bad(d);
    const Node *type = pop_type(d), *labels = pop_labels(d, type);
    pop_kind(d, N_PRIVATE);
    return entity(d, c == 'c' ? N_INIT : N_ALLOC_INIT, type, labels, NULL);
}

/* The accessor letters behind a variable or subscript. `num` tells them apart, 0 is the storage itself. */
static const Node *accessor(Dem *d, const Node *storage) {
    char c = next(d);
    if (!storage || !c || !strchr("pgsMrwWimxy", c)) return bad(d);
    return c == 'p' ? storage
                    : node_make(d->names, storage->kind, storage->text, (uint32_t)c, storage->kids, storage->kid_count);
}

static const Node *variable(Dem *d) {
    const Node *type = pop_type(d), *labels = pop_labels(d, type), *name = pop_name(d);
    return name ? accessor(d, entity(d, N_VAR, type, labels, name)) : NULL;
}

static const Node *subscript(Dem *d) {
    pop_kind(d, N_PRIVATE);
    const Node *type = pop_type(d), *labels = pop_labels(d, type);
    return accessor(d, entity(d, N_SUBSCRIPT, type, labels, NULL));
}

static const Node *param_node(Names *names, uint32_t depth, uint32_t index) {
    return node_make(names, N_PARAM, sv_empty(), depth << 16 | index, NULL, 0);
}

static const Node *generic_param(Dem *d) {
    if (next_if(d, 's')) return node0(d->names, N_SELF_TYPE, "");     /* of a constrained existential */
    if (next_if(d, 'z')) return param_node(d->names, 0, 0);
    if (next_if(d, 'd')) {
        int depth = index_of(d), index = index_of(d);
        return depth < 0 || index < 0 ? bad(d) : param_node(d->names, (uint32_t)depth + 1, (uint32_t)index);
    }
    int index = index_of(d);
    return index < 0 ? bad(d) : param_node(d->names, 0, (uint32_t)index + 1);
}

static const Node *pop_protocol(Dem *d) {
    if (top(d) && top(d)->kind == N_PROTOCOL) return pop(d);
    const Node *name = pop_name(d), *cx = name ? pop_context(d) : NULL;
    return cx ? node2(d->names, N_PROTOCOL, cx, name) : NULL;
}

typedef struct AssocName { const Node *proto; StrView name; } AssocName;

static bool pop_assoc_name(Dem *d, AssocName *out) {
    out->proto = top(d) && top(d)->kind == N_PROTOCOL ? pop(d) : NULL;
    const Node *id = pop_kind(d, N_IDENT);
    if (id) out->name = id->text;
    return id != NULL;
}

static const Node *assoc_node(Names *names, const Node *base, const AssocName *name) {
    const Node *kids[] = {base, name->proto};
    return node_make(names, N_ASSOC, name->name, 0, kids, name->proto ? 2 : 1);
}

static const Node *assoc_type(Dem *d, const Node *base, bool chain) {
    ONE_VEC(AssocName) names = {0};
    for (bool first = false; !first;) {
        first = !chain || pop_kind(d, N_FIRST) != NULL;
        if (!pop_assoc_name(d, ONE_PUSH(d->names->arena, &names))) return bad(d);
    }
    if (!base) base = pop_type(d);
    for (uint32_t i = names.count; base && i > 0; i--) base = assoc_node(d->names, base, &names.items[i - 1]);
    return subst(d, base);
}

static const Node *opaque_type(Dem *d) {
    int index = index_of(d);
    NodeVec lists = {0}, kids = {0};
    if (index < 0 || !pop_type_lists(d, &lists)) return bad(d);
    const Node *of = pop_kind(d, N_OPAQUE_OF);
    if (!of) return bad(d);
    *ONE_PUSH(d->names->arena, &kids) = of->kids[0];
    for (uint32_t i = 0; i < lists.count; i++) *ONE_PUSH(d->names->arena, &kids) = lists.items[i];
    return subst(d, node_make(d->names, N_OPAQUE, sv_empty(), (uint32_t)index, kids.items, kids.count));
}

static const Node *archetype(Dem *d) {
    const Node *a, *b;
    int n;
    switch (next(d)) {
    case 'x': return assoc_type(d, NULL, false);
    case 'X': return assoc_type(d, NULL, true);
    case 'z': return assoc_type(d, param_node(d->names, 0, 0), false);
    case 'Z': return assoc_type(d, param_node(d->names, 0, 0), true);
    case 'y': a = generic_param(d); return a ? assoc_type(d, a, false) : NULL;
    case 'Y': a = generic_param(d); return a ? assoc_type(d, a, true) : NULL;
    case 'r': return node0(d->names, N_OPAQUE_RESULT, "");
    case 'R': n = index_of(d); return n < 0 ? bad(d) : node_make(d->names, N_OPAQUE_RESULT, sv_empty(), (uint32_t)n + 1, NULL, 0);
    case 'O': a = pop(d); return a && is_entity(a) ? node1(d->names, N_OPAQUE_OF, a) : bad(d);
    case 'o': return opaque_type(d);
    case 'P': return tuple(d, N_PACK);
    case 'p': a = pop_type(d); b = a ? pop_type(d) : NULL; return b ? node2(d->names, N_EXPANSION, b, a) : NULL;
    case 'e': n = index_of(d); a = pop_type(d);
        return a && n >= 0 ? node_make(d->names, N_PACK_ELEMENT, sv_empty(), (uint32_t)n, &a, 1) : bad(d);
    default: return bad(d);
    }
}

static const Node *protocol_list(Dem *d, const Node *extra) {
    NodeVec v = {0};
    if (extra) *ONE_PUSH(d->names->arena, &v) = extra;
    if (!pop_kind(d, N_EMPTY))
        for (bool first = false; !first;) {
            first = pop_kind(d, N_FIRST) != NULL;
            const Node *p = pop_protocol(d);
            if (!p) return NULL;
            *ONE_PUSH(d->names->arena, &v) = p;
        }
    return from_vec(d, N_EXIST, &v);
}

static const Node *constrained_existential(Dem *d) {
    NodeVec v = {0};
    uint32_t equal = 0;
    for (bool first = false; !first;) {
        first = pop_kind(d, N_FIRST) != NULL;
        const Node *r = pop_kind(d, N_REQ);
        if (!r) return bad(d);
        equal += r->kid_count == 2;
        *ONE_PUSH(d->names->arena, &v) = r;
    }
    const Node *base = pop_type(d);
    if (!base || base->kind != N_EXIST) return bad(d);
    for (uint32_t i = base->kid_count; i > 0; i--) *ONE_PUSH(d->names->arena, &v) = base->kids[i - 1];
    const Node *t = from_vec(d, N_EXIST, &v);
    /* The name does not say in which order the protocol lists several primary types. */
    return equal < 2 ? t : node_make(d->names, N_EXIST, sv_from_cstr("order"), 0, t->kids, t->kid_count);
}

static const Node *wrap_type(Dem *d, NodeKind kind) {
    const Node *t = pop_type(d);
    return t ? node1(d->names, kind, t) : NULL;
}

static const Node *special_type(Dem *d) {
    const Node *t;
    switch (next(d)) {
    case 'E': return func_type(d, F_NOESCAPE);
    case 'A': return func_type(d, F_AUTOCLOSURE);
    case 'K': return func_type(d, F_AUTOCLOSURE | F_NOESCAPE);
    case 'B': return func_type(d, F_BLOCK);
    case 'L': return func_type(d, F_BLOCK);
    case 'C': return func_type(d, F_C);
    case 'f': return func_type(d, F_THIN);
    case 'D': return wrap_type(d, N_SELF_TYPE);
    case 'o': return wrap_type(d, N_UNOWNED);
    case 'u': return wrap_type(d, N_UNMANAGED);
    case 'w': return wrap_type(d, N_WEAK);
    case 'p': return wrap_type(d, N_META);
    case 'l': return protocol_list(d, node0(d->names, N_ANY_OBJECT, ""));
    case 'c': t = pop_type(d); return t ? protocol_list(d, t) : NULL;
    case 'P': return constrained_existential(d);
    default: return bad(d);
    }
}

static const Node *annotation(Dem *d) {
    const Node *t;
    switch (next(d)) {
    case 'a': return node0(d->names, N_ASYNC, "");
    case 'b': return node0(d->names, N_SENDABLE, "");
    case 'c': return wrap_type(d, N_ACTOR);
    case 'i': return wrap_type(d, N_ISOLATED);
    case 'u': return wrap_type(d, N_SENDING);
    case 'A': return node0(d->names, N_ISO_ANY, "");
    case 'C': return node0(d->names, N_ISO_CALLER, "");
    case 'T': return node0(d->names, N_SENDING_RESULT, "");
    case 'K': t = pop_type(d); return t ? node1(d->names, N_THROWS, t) : NULL;
    default: return bad(d);
    }
}

static const Node *local_name(Dem *d) {
    if (next_if(d, 'L')) {
        const Node *id = pop_kind(d, N_IDENT), *name = id ? pop_name(d) : NULL;
        return name ? node_make(d->names, N_PRIVATE, name->text, 0, &id, 1) : bad(d);
    }
    int n = index_of(d);
    const Node *name = n >= 0 ? pop_name(d) : NULL;
    return name ? node_make(d->names, N_LOCAL_NAME, name->text, (uint32_t)n, NULL, 0) : bad(d);
}

static const Node *extension(Dem *d) {
    pop_kind(d, N_SIG);
    const Node *module = pop_module(d), *type = module ? pop_type(d) : NULL;
    if (type && type->kind == N_BOUND) type = type->kids[0];
    return type && is_nominal(type) ? node2(d->names, N_EXTENSION, module, type) : bad(d);
}

/* A requirement: which type it is about, then what it demands. Only `==` in an existential matters to us. */
static const Node *requirement(Dem *d) {
    static const char kinds[] = "cCbBtTsSmMlLpPQhvViIjJ";
    char c = peek(d);
    if (c && strchr(kinds, c)) d->at++;
    else c = 0;
    int inverse = c && strchr("iIjJ", c) ? index_of(d) : 0;
    if (inverse < 0) return bad(d);
    const Node *subject, *p;
    if (c && strchr("BSLQI", c)) subject = pop_type(d);
    else if (c && strchr("ctmpj", c)) p = generic_param(d), subject = p ? assoc_type(d, p, false) : NULL;
    else if (c && strchr("CTMPJ", c)) p = generic_param(d), subject = p ? assoc_type(d, p, true) : NULL;
    else subject = generic_param(d);
    if (!subject) return NULL;
    if (!c || strchr("pPQ", c)) return (p = pop_protocol(d)) ? node_make(d->names, N_REQ, sv_from_cstr(":"), 0, (const Node *[]){subject, p}, 2) : NULL;
    if (strchr("tTsS", c)) return (p = pop_type(d)) ? node_make(d->names, N_REQ, sv_from_cstr("=="), 0, (const Node *[]){subject, p}, 2) : NULL;
    if (strchr("cCbBh", c)) return (p = pop_type(d)) ? node_make(d->names, N_REQ, sv_from_cstr("<"), 0, (const Node *[]){subject, p}, 2) : NULL;
    if (strchr("iIjJ", c)) return node_make(d->names, N_REQ, sv_from_cstr(inverse ? "~Swift.Escapable" : "~Swift.Copyable"), 0, &subject, 1);
    if (strchr("mMlL", c) && next(d) != 'C') return bad(d);
    return node_make(d->names, N_REQ, sv_from_cstr("layout"), 0, &subject, 1);
}

static const Node *signature(Dem *d, bool counts) {
    while (counts && !next_if(d, 'l'))
        if (!next_if(d, 'z') && index_of(d) < 0) return bad(d);
    while (pop_kind(d, N_REQ)) {}
    return node0(d->names, N_SIG, "");
}

/* A concrete conformance that is not in the module of the type or protocol. The text form looks them up again. */
static const Node *conformance(Dem *d) {
    char c = next(d);
    if (c != 'C' && c != 'c' && c != 'P' && c != 'p' && c != 'X' && c != 'g') return bad(d);
    return bad(d);
}

static const Node *integer(Dem *d) {
    bool negative = next_if(d, 'n');
    int n = index_of(d);
    return n < 0 ? bad(d) : node0(d->names, N_INTEGER, one_printf(d->names->arena, "%s%d", negative ? "-" : "", n));
}

static const Node *operation(Dem *d) {
    const Node *t;
    switch (next(d)) {
    case 'A': return back_reference(d);
    case 'B': return builtin(d);
    case 'C': return nominal(d, N_CLASS);
    case 'E': return extension(d);
    case 'F': return plain_function(d);
    case 'G': return bound_generic(d);
    case 'H': return conformance(d);
    case 'K': return node0(d->names, N_THROWS, "");
    case 'L': return local_name(d);
    case 'O': return nominal(d, N_ENUM);
    case 'P': return nominal(d, N_PROTOCOL);
    case 'Q': return archetype(d);
    case 'R': return requirement(d);
    case 'S': return standard(d);
    case 'V': return nominal(d, N_STRUCT);
    case 'X': return special_type(d);
    case 'Y': return annotation(d);
    case 'Z': t = pop(d); return t && is_entity(t) ? node1(d->names, N_STATIC, t) : bad(d);
    case '_': return node0(d->names, N_FIRST, "");
    case '$': return integer(d);
    case 'a': return nominal(d, N_ALIAS);
    case 'c': return func_type(d, 0);
    case 'd': return node0(d->names, N_VARIADIC, "");
    case 'f': return init_or_deinit(d);
    case 'h': return wrap_type(d, N_SHARED);
    case 'i': return subscript(d);
    case 'l': return signature(d, false);
    case 'm': return wrap_type(d, N_META);
    case 'n': return wrap_type(d, N_OWNED);
    case 'o': return operator_name(d);
    case 'p': return protocol_list(d, NULL);
    case 'q': return generic_param(d);
    case 'r': return signature(d, true);
    case 's': return node0(d->names, N_MODULE, "Swift");
    case 't': return tuple(d, N_TUPLE);
    case 'u': pop_kind(d, N_SIG); return pop_type(d);
    case 'v': return variable(d);
    case 'x': return param_node(d->names, 0, 0);
    case 'y': return node0(d->names, N_EMPTY, "");
    case 'z': return wrap_type(d, N_INOUT);
    default: d->at--; return is_digit(peek(d)) ? identifier(d) : bad(d);
    }
}

/* The node of a mangled type or declaration. `labels` gets the argument labels that stand before a type. NULL: not
 * understood. */
static const Node *demangle(Names *names, StrView mangled, const Node **labels) {
    Dem d = {.names = names, .at = mangled.ptr, .end = mangled.ptr + mangled.len};
    while (d.at < d.end && !d.bad) push(&d, operation(&d));
    if (d.bad) return NULL;
    pop_kind(&d, N_SIG);
    const Node *x = pop(&d);
    if (labels) *labels = x ? pop_labels(&d, x) : NULL;
    else if (x) pop_labels(&d, x);
    return x && d.stack.count == 0 && !d.bad ? x : NULL;
}

typedef struct Mangled { const Node *node, *labels; } Mangled;

static const Mangled *mangled_get(Names *names, StrView text) {
    void **slot = map_at(&names->by_mangled, text);
    if (*slot) return *slot;
    Mangled *m = ONE_NEW(names->arena, Mangled);
    m->node = demangle(names, text, &m->labels);
    /* The table may have moved while the parts were interned, but only this function adds to it. */
    *slot = m;
    return m;
}

/* "$s....D" */
static const Mangled *type_text(Names *names, StrView s) {
    if (s.len < 4 || memcmp(s.ptr, "$s", 2) != 0 || s.ptr[s.len - 1] != 'D') return NULL;
    return mangled_get(names, sv_make(s.ptr + 2, s.len - 3));
}

/* ---- Writing types as ty_print does ---- */

static void put_type(OneText *o, const Node *t);
static void put_path(OneText *o, const Node *x);

static void put_labels(OneText *o, const Node *labels, uint32_t arity) {
    one_text(o, "(");
    for (uint32_t i = 0; i < arity; i++) {
        const Node *l = i < labels->kid_count ? labels->kids[i] : NULL;
        if (l && l->kind == N_IDENT) one_text_sv(o, l->text);
        else one_text(o, "_");
        one_text(o, ":");
    }
    one_text(o, ")");
}

static const char *accessor_name(uint32_t letter) {
    switch (letter) {
    case 'g': return ".get"; case 's': return ".set"; case 'M': return ".modify"; case 'x': return ".modify";
    case 'r': return ".read"; case 'y': return ".read"; case 'w': return ".willSet"; case 'W': return ".didSet";
    case 'i': return ".init"; default: return "";
    }
}

static void put_entity(OneText *o, const Node *x) {
    put_path(o, x->kids[0]);
    const Node *type = x->kids[3];
    uint32_t arity = type->kind == N_FUNC ? func_arity(type) : 0;
    one_text(o, ".");
    if (x->kind == N_INIT || x->kind == N_ALLOC_INIT) one_text(o, "init");
    else if (x->kind == N_DEINIT) one_text(o, "deinit");
    else if (x->kind == N_SUBSCRIPT) one_text(o, "subscript");
    else one_text_sv(o, x->kids[1]->text);
    if (x->kind != N_VAR && x->kind != N_DEINIT) put_labels(o, x->kids[2], arity);
    one_text(o, "%s", accessor_name(x->num));
}

static const Node *module_of(const Node *x) {
    while (x && x->kind != N_MODULE) x = x->kid_count ? x->kids[0] : NULL;
    return x;
}

/* "M.Box.set(_:at:)". A member that a module adds to a type of another one: "M.(Swift.Int).twice()". */
static void put_path(OneText *o, const Node *x) {
    switch (x->kind) {
    case N_MODULE: one_text_sv(o, x->text); break;
    case N_EXTENSION:
        if (module_of(x->kids[1]) == x->kids[0]) { put_path(o, x->kids[1]); break; }
        put_path(o, x->kids[0]);
        one_text(o, ".(");
        put_path(o, x->kids[1]);
        one_text(o, ")");
        break;
    case N_BOUND: put_path(o, x->kids[0]); break;
    case N_STATIC: put_path(o, x->kids[0]); break;
    case N_STRUCT: case N_ENUM: case N_CLASS: case N_PROTOCOL: case N_ALIAS:
        put_path(o, x->kids[0]);
        one_text(o, ".");
        one_text_sv(o, x->kids[1]->text);
        break;
    default: put_entity(o, x);
    }
}

static void put_list(OneText *o, const Node *const *items, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) {
        if (i) one_text(o, ", ");
        put_type(o, items[i]);
    }
}

static void put_all_args(OneText *o, const Node *t) {
    one_text(o, "<");
    bool any = false;
    for (uint32_t i = 1; i < t->kid_count; i++) {
        if (!t->kids[i]->kid_count) continue;
        if (any) one_text(o, ", ");
        put_list(o, t->kids[i]->kids, t->kids[i]->kid_count);
        any = true;
    }
    one_text(o, ">");
}

static void put_func(OneText *o, const Node *t) {
    static const struct { uint32_t bit; const char *text; } marks[] = {
        {F_AUTOCLOSURE, "@autoclosure "}, {F_NOESCAPE, "@noescape "}, {F_BLOCK, "@formal(block) "}, {F_C, "@formal(c) "},
        {F_THIN, "@formal(thin) "}, {F_ISO_ANY, "@isolated(any) "}, {F_SENDABLE, "@Sendable "},
        {F_ISO_CALLER, "nonisolated(nonsending) "}};
    if (t->num & F_ACTOR) {
        one_text(o, "@");
        put_type(o, t->kids[2]);
        one_text(o, " ");
    }
    for (size_t i = 0; i < sizeof marks / sizeof *marks; i++)
        if (t->num & marks[i].bit) one_text(o, "%s", marks[i].text);
    if (t->kids[0]->kind == N_TUPLE) put_type(o, t->kids[0]);
    else {
        one_text(o, "(");
        put_type(o, t->kids[0]);
        one_text(o, ")");
    }
    if (t->num & F_ASYNC) one_text(o, " async");
    if (t->num & F_THROWS) one_text(o, " throws");
    if (t->num & F_TYPED) {
        one_text(o, "(");
        put_type(o, t->kids[t->kid_count - 1]);
        one_text(o, ")");
    }
    one_text(o, " -> %s", t->num & F_SENDING_RESULT ? "sending " : "");
    put_type(o, t->kids[1]);
}

static void put_exist(OneText *o, const Node *t) {
    if (!t->kid_count) { one_text(o, "Any"); return; }
    if (t->kid_count == 1 && t->kids[0]->kind == N_ANY_OBJECT) { one_text(o, "AnyObject"); return; }
    one_text(o, "any ");
    uint32_t parts = 0, equal = 0;
    for (uint32_t i = 0; i < t->kid_count; i++) {
        const Node *k = t->kids[i];
        if (k->kind == N_REQ && k->kid_count == 2) { equal++; continue; }
        one_text(o, parts++ ? " & " : "");
        if (k->kind == N_REQ) one_text_sv(o, k->text);
        else if (k->kind == N_ANY_OBJECT) one_text(o, "AnyObject");
        else put_type(o, k);
    }
    for (uint32_t i = 0, n = 0; i < t->kid_count; i++) {
        if (t->kids[i]->kind != N_REQ || t->kids[i]->kid_count != 2) continue;
        one_text(o, n++ ? ", " : "<");
        put_type(o, t->kids[i]->kids[1]);
    }
    if (equal) one_text(o, ">");
}

static void put_wrapped(OneText *o, const char *before, const Node *t) {
    one_text(o, "%s", before);
    put_type(o, t->kids[0]);
}

static void put_meta(OneText *o, const Node *t) {
    const Node *of = t->kids[0];
    bool parens = of->kind == N_FUNC || of->kind == N_SELF_TYPE || (of->kind == N_EXIST && of->kid_count > 0 && of->kids[0]->kind != N_ANY_OBJECT);
    if (of->kind == N_EXIST && parens) {
        put_type(o, of);
        one_text(o, ".Type");
        return;
    }
    one_text(o, parens ? "(" : "");
    put_type(o, of);
    one_text(o, parens ? ").Type" : ".Type");
}

static void put_repeated(OneText *o, const Node *t) {
    bool parens = t->kind == N_FUNC || t->kind == N_EXIST;
    one_text(o, parens ? "(" : "");
    put_type(o, t);
    one_text(o, parens ? ")..." : "...");
}

static void put_type(OneText *o, const Node *t) {
    switch (t->kind) {
    case N_BOUND: put_path(o, t->kids[0]); put_all_args(o, t); break;
    case N_BUILTIN: one_text(o, "Builtin."); one_text_sv(o, t->text); break;
    case N_TUPLE: case N_PACK:
        one_text(o, t->kind == N_PACK ? "Pack{" : "(");
        put_list(o, t->kids, t->kid_count);
        one_text(o, t->kind == N_PACK ? "}" : ")");
        break;
    case N_ELEM:
        if (t->text.len) { one_text_sv(o, t->text); one_text(o, ": "); }
        if (t->num) put_repeated(o, t->kids[0]);
        else put_type(o, t->kids[0]);
        break;
    case N_FUNC: put_func(o, t); break;
    case N_META: put_meta(o, t); break;
    case N_EXIST: put_exist(o, t); break;
    case N_PARAM: one_text(o, "$%u_%u", t->num >> 16, t->num & 0xffff); break;
    case N_ASSOC:
        put_type(o, t->kids[0]);
        one_text(o, ".");
        if (t->kid_count > 1) { one_text(o, "["); put_path(o, t->kids[1]); one_text(o, "]"); }
        one_text_sv(o, t->text);
        break;
    case N_OPAQUE:
        one_text(o, "@opaque(");
        put_path(o, t->kids[0]);
        one_text(o, ", %u", t->num);
        for (uint32_t i = 1; i < t->kid_count; i++)
            if (t->kids[i]->kid_count) { one_text(o, ", "); put_all_args(o, t); break; }
        one_text(o, ")");
        break;
    case N_OPAQUE_RESULT: one_text(o, "@opaque_result(%u)", t->num); break;
    case N_OPENED: one_text(o, "@opened(%u, ", t->num); put_type(o, t->kids[0]); one_text(o, ")"); break;
    case N_SELF_TYPE: put_wrapped(o, "@dynamic_self ", t); break;
    case N_INOUT: put_wrapped(o, "inout ", t); break;
    case N_SHARED: put_wrapped(o, "borrowing ", t); break;
    case N_OWNED: put_wrapped(o, "consuming ", t); break;
    case N_ISOLATED: put_wrapped(o, "isolated ", t); break;
    case N_SENDING: put_wrapped(o, "sending ", t); break;
    case N_WEAK: put_wrapped(o, "@sil_weak ", t); break;
    case N_UNOWNED: put_wrapped(o, "@sil_unowned ", t); break;
    case N_UNMANAGED: put_wrapped(o, "@sil_unmanaged ", t); break;
    case N_EXPANSION: put_wrapped(o, "repeat ", t); break;
    case N_PACK_ELEMENT: put_wrapped(o, "each ", t); break;
    case N_INTEGER: one_text_sv(o, t->text); break;
    default: put_path(o, t);
    }
}

/* ---- JSON ---- */

typedef struct TextNote TextNote;
typedef struct J J;
struct J {
    enum { J_NULL = 0, J_BOOL, J_NUMBER, J_STRING, J_ARRAY, J_OBJECT } type;
    bool truth;
    StrView key, text;          /* `text` of an OBJECT is its _kind */
    J *first, *last, *next;
    TextNote *note;             /* expressions: what the text dump says about the same node */
    uint32_t hole;              /* not 0: written as this PLACEHOLDER */
    J *target;                  /* break, continue: where to; a target points at itself */
    uint32_t label;
};

/* What only the text dump says about an expression. */
struct TextNote {
    bool lvalue;
    uint32_t line, col;
    StrView type;               /* as in source, unqualified; behind `@lvalue ` */
    StrView path;               /* "M.(file).go().x" of the declaration */
    StrView at;                 /* "main.swift:3:7": where that is declared; empty if elsewhere */
};
typedef ONE_VEC(TextNote) NoteVec;

typedef struct JsonReader {
    Arena *arena;
    const char *p, *end, *file;
    const NoteVec *notes;
    uint32_t next_note;
} JsonReader;

static bool ends_with(StrView s, const char *tail) {
    size_t n = strlen(tail);
    return s.len >= n && memcmp(s.ptr + s.len - n, tail, n) == 0;
}

static uint32_t hex4(const char *p) {
    uint32_t v = 0;
    for (int i = 0; i < 4; i++) {
        char c = p[i];
        v = v * 16 + (uint32_t)(is_digit(c) ? c - '0' : (c | 32) - 'a' + 10);
    }
    return v;
}

static char *put_utf8(char *o, uint32_t c) {
    if (c < 0x80) { *o++ = (char)c; return o; }
    if (c < 0x800) *o++ = (char)(0xc0 | c >> 6);
    else {
        if (c < 0x10000) *o++ = (char)(0xe0 | c >> 12);
        else *o++ = (char)(0xf0 | c >> 18), *o++ = (char)(0x80 | (c >> 12 & 63));
        *o++ = (char)(0x80 | (c >> 6 & 63));
    }
    *o++ = (char)(0x80 | (c & 63));
    return o;
}

static StrView json_string(JsonReader *r) {
    const char *from = ++r->p;
    bool escaped = false;
    while (r->p < r->end && *r->p != '"') {
        if (*r->p == '\\') escaped = true, r->p++;
        r->p++;
    }
    if (r->p >= r->end) die("a string does not end", r->file);
    const char *to = r->p++;
    if (!escaped) return sv_make(from, (uint32_t)(to - from));
    char *out = one_alloc(r->arena, (size_t)(to - from) + 1), *o = out;
    for (const char *p = from; p < to; p++) {
        if (*p != '\\') { *o++ = *p; continue; }
        switch (*++p) {
        case 'n': *o++ = '\n'; break;
        case 't': *o++ = '\t'; break;
        case 'r': *o++ = '\r'; break;
        case 'b': *o++ = '\b'; break;
        case 'f': *o++ = '\f'; break;
        case 'u': {
            if (to - p < 5) die("bad escape", r->file);
            uint32_t c = hex4(p + 1);
            p += 4;
            if (c >= 0xd800 && c < 0xdc00 && to - p > 6 && p[1] == '\\' && p[2] == 'u') {
                c = 0x10000 + ((c - 0xd800) << 10) + (hex4(p + 3) - 0xdc00);
                p += 6;
            }
            o = put_utf8(o, c);
            break;
        }
        default: *o++ = *p;
        }
    }
    return sv_make(out, (uint32_t)(o - out));
}

static J *json_value(JsonReader *r);

static void json_append(J *parent, J *child) {
    if (parent->last) parent->last->next = child;
    else parent->first = child;
    parent->last = child;
}

static bool json_more(JsonReader *r, char close) {
    if (r->p < r->end && *r->p == ',') r->p++;
    if (r->p >= r->end) die("the JSON text ends too early", r->file);
    if (*r->p != close) return true;
    r->p++;
    return false;
}

static void json_object(JsonReader *r, J *v) {
    r->p++;
    while (json_more(r, '}')) {
        if (*r->p != '"') die("a key is expected", r->file);
        StrView key = json_string(r);
        if (r->p >= r->end || *r->p++ != ':') die("':' is expected", r->file);
        J *member = json_value(r);
        member->key = key;
        json_append(v, member);
        if (v->first != member || !sv_eq_cstr(key, "_kind")) continue;
        v->text = member->text;
        if (!ends_with(v->text, "_expr")) continue;
        if (r->next_note >= r->notes->count) die("the two dumps differ", r->file);
        v->note = &r->notes->items[r->next_note++];
    }
}

static J *json_value(JsonReader *r) {
    J *v = ONE_NEW(r->arena, J);
    char c = r->p < r->end ? *r->p : 0;
    if (c == '{') { v->type = J_OBJECT; json_object(r, v); }
    else if (c == '[') {
        v->type = J_ARRAY;
        r->p++;
        while (json_more(r, ']')) json_append(v, json_value(r));
    } else if (c == '"') { v->type = J_STRING; v->text = json_string(r); }
    else {
        const char *from = r->p;
        while (r->p < r->end && *r->p != ',' && *r->p != '}' && *r->p != ']' && *r->p != '\n') r->p++;
        v->text = sv_make(from, (uint32_t)(r->p - from));
        if (!v->text.len) die("a value is expected", r->file);
        v->type = is_digit(*from) || *from == '-' ? J_NUMBER : *from == 'n' ? J_NULL : J_BOOL;
        v->truth = *from == 't';
    }
    return v;
}

static J *get(const J *o, const char *key) {
    if (!o) return NULL;
    for (J *m = o->first; m; m = m->next)
        if (sv_eq_cstr(m->key, key)) return m->type == J_NULL ? NULL : m;
    return NULL;
}
static bool flag(const J *o, const char *key) { const J *m = get(o, key); return m && m->type == J_BOOL && m->truth; }
static StrView str(const J *o, const char *key) { const J *m = get(o, key); return m ? m->text : sv_empty(); }
static bool is(const J *o, const char *kind) { return o && o->type == J_OBJECT && sv_eq_cstr(o->text, kind); }
static J *items(const J *o, const char *key) { const J *m = get(o, key); return m ? m->first : NULL; }
static uint32_t count_of(const J *first) {
    uint32_t n = 0;
    for (; first; first = first->next) n++;
    return n;
}
static uint32_t number_of(const J *o, const char *key, uint32_t otherwise) {
    StrView s = str(o, key);
    if (!s.len || !is_digit(s.ptr[0])) return otherwise;
    uint32_t v = 0;
    for (uint32_t i = 0; i < s.len && is_digit(s.ptr[i]); i++) v = v * 10 + (uint32_t)(s.ptr[i] - '0');
    return v;
}
/* A place in the text that a macro made is no place in the file. */
static bool is_elsewhere(const J *o) { return get(get(o, "range"), "buffer_id") != NULL; }
static uint32_t start_of(const J *o) { return is_elsewhere(o) ? UINT32_MAX : number_of(get(o, "range"), "start", UINT32_MAX); }
static uint32_t end_of(const J *o) { return is_elsewhere(o) ? UINT32_MAX : number_of(get(o, "range"), "end", UINT32_MAX); }
static StrView base_name(const J *decl_name) {
    const J *base = get(decl_name, "base_name");
    return get(base, "special") ? str(base, "special") : str(base, "name");
}
static StrView name_of(const J *decl) { return base_name(get(decl, "name")); }

/* ---- The text dump: one note per expression ---- */

static StrView find_attr(StrView line, const char *attr) {
    size_t n = strlen(attr);
    const char *p = line.ptr, *end = line.ptr + line.len;
    for (; (size_t)(end - p) > n; p++) {
        p = memchr(p, ' ', (size_t)(end - p));
        if (!p || (size_t)(end - p) <= n) break;
        if (memcmp(p + 1, attr, n) == 0) return sv_make(p + 1 + n, (uint32_t)(end - p - 1 - (long)n));
    }
    return sv_empty();
}

static StrView until(StrView s, const char *stops) {
    uint32_t i = 0;
    while (i < s.len && !strchr(stops, s.ptr[i])) i++;
    return sv_make(s.ptr, i);
}

static uint32_t digits_back(StrView *s) {
    uint32_t v = 0, scale = 1;
    while (s->len && is_digit(s->ptr[s->len - 1])) v += scale * (uint32_t)(s->ptr[--s->len] - '0'), scale *= 10;
    if (s->len && s->ptr[s->len - 1] == ':') s->len--;
    return v;
}

/* `dir/Box.swift:3:5` without its folder: the names of the files of a module differ. */
static StrView file_part(StrView place) {
    uint32_t i = place.len;
    while (i > 0 && place.ptr[i - 1] != '/') i--;
    return sv_make(place.ptr + i, place.len - i);
}

static void read_note(StrView line, StrView file, TextNote *n) {
    StrView type = find_attr(line, "type=\""), loc = until(find_attr(line, "location="), " )");
    StrView decl = until(find_attr(line, "decl=\""), "\"");
    n->lvalue = sv_starts_with_cstr(type, "@lvalue ");
    n->type = until(n->lvalue ? sv_make(type.ptr + 8, type.len - 8) : type, "\"");
    n->col = digits_back(&loc);
    n->line = digits_back(&loc);
    if (!sv_eq(file_part(loc), file)) n->line = n->col = 0;     /* inside a macro expansion */
    for (uint32_t i = 0; i + 7 < decl.len; i++)
        if (memcmp(decl.ptr + i, " [with ", 7) == 0) decl.len = i;
    n->path = decl;
    for (uint32_t i = decl.len; i > 0; i--)
        if (decl.ptr[i - 1] == '@' && i < decl.len && memchr(decl.ptr + i, ':', decl.len - i)) {
            n->at = file_part(sv_make(decl.ptr + i, decl.len - i));
            n->path.len = i - 1;
            break;
        }
}

/* A node starts on a line of its own: `   (label=kind_expr attributes`. */
static bool is_expr_word(StrView line, uint32_t from, StrView *rest) {
    uint32_t i = from;
    while (i < line.len && (is_lower(line.ptr[i]) || line.ptr[i] == '_')) i++;
    *rest = sv_make(line.ptr + i, line.len - i);
    return ends_with(sv_make(line.ptr + from, i - from), "_expr") && (i == line.len || line.ptr[i] == ' ');
}

static bool is_expr_line(StrView line, StrView *rest) {
    uint32_t i = 0;
    while (i < line.len && line.ptr[i] == ' ') i++;
    if (i >= line.len || line.ptr[i++] != '(') return false;
    if (is_expr_word(line, i, rest)) return true;
    while (i < line.len && (is_lower(line.ptr[i]) || is_digit(line.ptr[i]) || strchr("_# ", line.ptr[i]))) i++;
    return i < line.len && line.ptr[i] == '=' && is_expr_word(line, i + 1, rest);
}

static void read_notes(Arena *arena, StrView text, StrView file, NoteVec *out) {
    const char *p = text.ptr, *end = p + text.len;
    while (p < end) {
        const char *nl = memchr(p, '\n', (size_t)(end - p));
        if (!nl) nl = end;
        StrView rest;
        if (is_expr_line(sv_make(p, (uint32_t)(nl - p)), &rest)) read_note(rest, file, ONE_PUSH(arena, out));
        p = nl + 1;
    }
}

/* ---- Files and declarations of the module ---- */

typedef struct Source {
    const char *name;           /* "Box.swift" */
    StrView text;
    StrView code;               /* the same with spaces for comments, for looking at single words */
    J *root;
    ONE_VEC(uint32_t) lines;    /* offset of every line */
    uint32_t first_body, body_count;    /* in Tool.bodies */
} Source;

typedef enum Owner { OWN_NONE = 0, OWN_STRUCT, OWN_ENUM, OWN_CLASS, OWN_PROTOCOL } Owner;

typedef struct Decl {
    const J *json;
    const struct Decl *parent;  /* type or extension around it */
    const J *of;                /* accessors: the property */
    const Source *file;
    StrView usr;
    const char *path;           /* "M.Box.set(_:at:)", without quotes and accessor */
    const char *suffix;         /* ".get" */
    const Node *type;
    bool twin;                  /* the text form has the same name for another one */
} Decl;

typedef struct Tool {
    Arena *arena;
    Names names;
    Map protos;                 /* path to the Proto */
    Map types;                  /* path to the Decl of a type */
    Map writers;                /* kind of expression to its row in `handlers`, from 1 */
    Map decls;                  /* USR to Decl */
    Map twin_types;             /* paths that several types have */
    Map cases;                  /* "M.Kind.a" without labels to the Decl of the case; to `several` if labels tell two apart */
    Map underlying;             /* text of an opaque type to the Node behind it; to `several_nodes` if there are two */
    ONE_VEC(Decl *) all;
    char *twin_nodes;           /* by the id of a node: 0 not looked at, 1 names no type of `twin_types`, 2 names one */
    uint32_t twin_room;
    const char *module;
    ONE_VEC(Source) files;
    ONE_VEC(Decl *) bodies;             /* everything with code, file after file */
    FILE *stats;
    uint32_t done, refused;
    uint32_t language;                  /* 5 or 6 */
    StrView opaque_lines;               /* the same in every file */
} Tool;

static const Decl several;
static const Node several_nodes;

static const Node *type_of(Tool *t, StrView mangled) {
    const Mangled *m = type_text(&t->names, mangled);
    return m ? m->node : NULL;
}

static bool is_type_decl(const J *d) {
    return is(d, "struct_decl") || is(d, "enum_decl") || is(d, "class_decl") || is(d, "protocol");
}

static bool plain_name(StrView s) {
    bool op = s.len > 0, id = s.len > 0 && !is_digit(s.ptr[0]);
    for (uint32_t i = 0; i < s.len; i++) {
        char c = s.ptr[i];
        if ((unsigned char)c >= 0x80) continue;
        if (!strchr("/=-+!*%<>&|^~?.", c)) op = false;
        if (!is_lower(c) && !is_upper(c) && !is_digit(c) && c != '_' && c != '$') id = false;
    }
    return op || id;
}

static void put_name(OneText *o, StrView name) {
    const char *tick = plain_name(name) ? "" : "`";
    one_text(o, "%s", tick);
    one_text_sv(o, name);
    one_text(o, "%s", tick);
}

static OneText new_text(Tool *t) {
    OneText o = {t->arena, NULL, 0, 0};
    one_text(&o, "%s", "");
    return o;
}

static const char *member_path(Tool *t, const Decl *parent, const J *d) {
    OneText o = new_text(t);
    one_text(&o, "%s.", parent ? parent->path : t->module);
    put_name(&o, name_of(d));
    const J *list = get(d, "params");
    if (list && !is(d, "destructor_decl")) {
        one_text(&o, "(");
        for (const J *p = items(list, "params"); p; p = p->next) {
            StrView label = str(p, "apiName");
            one_text_sv(&o, label.len ? label : sv_from_cstr("_"));
            one_text(&o, ":");
        }
        one_text(&o, ")");
    } else if (is(d, "subscript_decl")) {
        one_text(&o, "(");
        for (const J *a = items(get(d, "name"), "args"); a; a = a->next) {
            one_text_sv(&o, a->text.len ? a->text : sv_from_cstr("_"));
            one_text(&o, ":");
        }
        one_text(&o, ")");
    }
    return o.items;
}

static const char *extension_path(Tool *t, const J *ext) {
    const Node *type = type_of(t, str(ext, "extended_type"));
    if (type && type->kind == N_BOUND) type = type->kids[0];
    if (type && type->kind == N_EXIST && type->kid_count == 1) type = type->kids[0];
    if (!type || !is_nominal(type)) return NULL;
    OneText o = new_text(t);
    const Node *home = module_of(type);
    bool foreign = !sv_eq_cstr(home->text, t->module);
    if (foreign) one_text(&o, "%s.(", t->module);
    put_path(&o, type);
    if (foreign) one_text(&o, ")");
    return o.items;
}

static const char *path_text(Tool *t, const Node *x) {
    OneText o = new_text(t);
    put_path(&o, x);
    return o.items;
}


/* ---- What a protocol declares ----
 * "Element" of a Collection is that of Sequence, and the text of a type says so: `$0_0.[Swift.Sequence]Element`. Symbols
 * leave the protocol out where only one is possible, so the tool has to find it. The symbols of a library tell enough:
 * `7ElementSTTl` exists only for the protocol that declares it first, and `SlSTTb` says that a Collection is a Sequence. */

typedef struct Proto { const Node *node; NodeVec bases; ONE_VEC(StrView) assocs; } Proto;

static const char *node_text(Tool *t, const Node *x) {
    OneText o = new_text(t);
    put_type(&o, x);
    return o.items;
}

static Proto *proto_at(Tool *t, const Node *node) {
    void **at = map_at(&t->protos, sv_from_cstr(path_text(t, node)));
    if (!*at) {
        Proto *p = ONE_NEW(t->arena, Proto);
        p->node = node;
        *at = p;
    }
    return *at;
}

static void read_protocols(Tool *t, StrView text) {
    for (uint32_t i = 0, end; i < text.len; i = end + 1) {
        for (end = i; end < text.len && text.ptr[end] != '\n';) end++;
        StrView s = sv_make(text.ptr + i, end - i);
        bool assoc = ends_with(s, "Tl");
        if (!sv_starts_with_cstr(s, "_$s") || (!assoc && !ends_with(s, "Tb"))) continue;
        Dem d = {.names = &t->names, .at = s.ptr + 3, .end = s.ptr + s.len - 2};
        while (d.at < d.end && !d.bad) push(&d, operation(&d));
        const Node *last = d.bad ? NULL : pop_kind(&d, N_PROTOCOL);
        const Node *first = last ? assoc ? pop_kind(&d, N_IDENT) : pop_kind(&d, N_PROTOCOL) : NULL;
        if (!first || d.stack.count) continue;
        if (assoc) *ONE_PUSH(t->arena, &proto_at(t, last)->assocs) = first->text;
        else *ONE_PUSH(t->arena, &proto_at(t, first)->bases) = last;
    }
}

static const Node *protocol_of(Tool *t, StrView usr) {
    if (!sv_starts_with_cstr(usr, "s:")) return NULL;
    const Node *x = mangled_get(&t->names, sv_make(usr.ptr + 2, usr.len - 2))->node;
    return x && x->kind == N_PROTOCOL ? x : NULL;
}

static void index_protocol(Tool *t, const J *d) {
    const Node *node = protocol_of(t, str(d, "usr"));
    if (!node) return;
    Proto *p = proto_at(t, node);
    for (const J *b = items(get(d, "inherits"), "protocols"); b; b = b->next) {
        const Node *base = protocol_of(t, b->text);
        if (base) *ONE_PUSH(t->arena, &p->bases) = base;
    }
    for (const J *m = items(d, "members"); m; m = m->next)
        if (is(m, "associated_type_decl")) *ONE_PUSH(t->arena, &p->assocs) = name_of(m);
}

/* NULL if it is not known, or if two protocols declare one on their own. */
static const Node *find_root(Tool *t, const Node *proto, StrView name, bool *several) {
    const Proto *p = map_get(&t->protos, sv_from_cstr(path_text(t, proto)));
    const Node *found = NULL;
    for (uint32_t i = 0; p && i < p->bases.count; i++) {
        const Node *root = find_root(t, p->bases.items[i], name, several);
        if (root && found && root != found) *several = true;
        if (root) found = root;
    }
    for (uint32_t i = 0; p && !found && i < p->assocs.count; i++)
        if (sv_eq(p->assocs.items[i], name)) found = proto;
    return found;
}

typedef struct Req { const Node *type, *proto; } Req;
typedef ONE_VEC(Req) ReqVec;

/* The same type with a protocol at every associated type, as far as the requirements around it tell. */
static const Node *with_protocols(Tool *t, const Node *x, const ReqVec *reqs) {
    if (!x || !(x->has & HAS_BARE)) return x;
    const Node **kids = ONE_NEW_N(t->arena, const Node *, x->kid_count + 1);
    uint32_t count = x->kid_count;
    for (uint32_t i = 0; i < count; i++) kids[i] = with_protocols(t, x->kids[i], reqs);
    if (x->kind == N_ASSOC && count == 1) {
        const Node *found = NULL;
        bool several = false;
        for (uint32_t i = 0; i < reqs->count; i++) {
            const Node *root = reqs->items[i].type == kids[0] ? find_root(t, reqs->items[i].proto, x->text, &several) : NULL;
            if (root && found && root != found) several = true;
            if (root) found = root;
        }
        if (found && !several) kids[count++] = found;
    }
    return node_make(&t->names, x->kind, x->text, x->num, kids, count);
}

static void add_req(Tool *t, ReqVec *reqs, StrView type, StrView proto) {
    Req r = {with_protocols(t, type_of(t, type), reqs), protocol_of(t, proto)};
    if (r.type && r.proto) *ONE_PUSH(t->arena, reqs) = r;
}

static ReqVec reqs_of_map(Tool *t, const J *map) {
    ReqVec v = {0};
    for (const J *r = items(map, "reqs"); r; r = r->next) add_req(t, &v, str(r, "type"), str(get(r, "conformance"), "protocol"));
    return v;
}

/* A property has no signature of its own: it is that of its type. */
static ReqVec reqs_of_decl(Tool *t, const Decl *d) {
    ReqVec v = {0};
    const J *sig = NULL;
    for (; d && !sig; d = d->parent) {
        sig = get(d->json, "generic_signature");
        if (!sig && d->of) sig = get(d->of, "generic_signature");
    }
    for (const J *r = items(sig, "generic_reqs"); r; r = r->next)
        if (sv_eq_cstr(str(r, "kind"), "conforms_to")) add_req(t, &v, str(r, "first_type"), str(r, "protocol"));
    return v;
}

/* ---- `borrowing`, which only the text dump says ---- */

typedef struct FuncText { StrView params, result; } FuncText;

/* Behind the next `stop` outside of brackets, or at the end. */
static uint32_t pass(StrView s, uint32_t i, char stop) {
    uint32_t depth = 0;
    for (; i < s.len; i++) {
        char c = s.ptr[i];
        if (c == stop && !depth) return i + 1;
        if (strchr("([<", c)) depth++;
        else if (depth && (strchr(")]", c) || (c == '>' && s.ptr[i - 1] != '-'))) depth--;
    }
    return s.len;
}

static bool split_func(StrView s, FuncText *out) {
    uint32_t i = 0;
    while (i < s.len && (s.ptr[i] == '@' || is_lower(s.ptr[i]))) i = pass(s, i, ' ');
    if (i >= s.len || s.ptr[i] != '(') return false;
    uint32_t end = pass(s, i + 1, ')'), at = end;
    while (!(at + 4 <= s.len && memcmp(s.ptr + at, " -> ", 4) == 0)) {       /* " async", " throws(E)" */
        if (at >= s.len || s.ptr[at] != ' ') return false;
        uint32_t next = pass(s, at + 1, ' ');
        at = next < s.len ? next - 1 : s.len;
    }
    out->params = sv_make(s.ptr + i + 1, end - i - 2);
    out->result = sv_make(s.ptr + at + 4, s.len - at - 4);
    return true;
}

static const Node *with_owner(Names *names, const Node *param, StrView text) {
    if (param->kind == N_ELEM) {
        uint32_t colon = pass(text, 0, ':');
        const Node *kid = with_owner(names, param->kids[0], colon < text.len ? sv_make(text.ptr + colon + 1, text.len - colon - 1) : text);
        return node_make(names, N_ELEM, param->text, param->num, &kid, 1);
    }
    if (param->kind == N_SHARED || param->kind == N_OWNED || param->kind == N_INOUT) return param;
    if (sv_starts_with_cstr(text, "borrowing ")) return node1(names, N_SHARED, param);
    return sv_starts_with_cstr(text, "consuming ") ? node1(names, N_OWNED, param) : param;
}

/* `text` is the same function type as the source would write it. */
static const Node *with_owners(Names *names, const Node *f, StrView text) {
    FuncText s;
    if (!f || f->kind != N_FUNC || !split_func(text, &s)) return f;
    const Node *old = f->kids[0];
    uint32_t n = old->kind == N_TUPLE ? old->kid_count : 1, i = 0;
    const Node **params = ONE_NEW_N(names->arena, const Node *, n + 1), **kids = ONE_NEW_N(names->arena, const Node *, f->kid_count);
    for (uint32_t at = 0; at < s.params.len; i++) {
        while (at < s.params.len && s.params.ptr[at] == ' ') at++;
        uint32_t end = pass(s.params, at, ',');
        if (i < n) params[i] = with_owner(names, old->kind == N_TUPLE ? old->kids[i] : old, sv_make(s.params.ptr + at, end - at));
        at = end;
    }
    if (i != n) return f;
    memcpy(kids, f->kids, f->kid_count * sizeof *kids);
    kids[0] = old->kind == N_TUPLE ? node_make(names, N_TUPLE, old->text, old->num, params, n) : params[0];
    kids[1] = with_owners(names, f->kids[1], s.result);
    return node_make(names, N_FUNC, f->text, f->num, kids, f->kid_count);
}

/* The type of a member as declared; at a use of it the text dump puts `(Self) -> ` in front. */
static const Node *with_owners_of(Names *names, const Node *f, StrView text) {
    uint32_t in_text = 0, in_type = 0;
    FuncText s;
    for (StrView rest = text; split_func(rest, &s); rest = s.result) in_text++;
    for (const Node *x = f; x && x->kind == N_FUNC; x = x->kids[1]) in_type++;
    if (in_text == in_type + 1 && split_func(text, &s)) text = s.result;
    return with_owners(names, f, text);
}

/* A module can take the symbols of another one: "_Concurrency.(file).Task.cancel()" is `sScT6cancelyyF`, as if it were in
 * Swift. Where the dump shows both for one member, it says where the type is. */
static void learn_home(Tool *t, Names *probe, StrView path, StrView usr) {
    uint32_t dot = 0;
    while (dot < path.len && path.ptr[dot] != '.') dot++;
    if (path.len < dot + 8 || memcmp(path.ptr + dot, ".(file).", 8) != 0) return;
    StrView rest = sv_make(path.ptr + dot + 8, path.len - dot - 8);
    const Node *x = mangled_get(probe, sv_make(usr.ptr + 2, usr.len - 2))->node;
    while (x && x->kid_count && x->kids[0]->kind != N_MODULE) x = x->kids[0];
    if (!x || !is_nominal(x) || sv_eq(x->kids[0]->text, sv_make(path.ptr, dot))) return;
    StrView name = x->kids[1]->text;
    if (rest.len <= name.len || memcmp(rest.ptr, name.ptr, name.len) != 0 || rest.ptr[name.len] != '.') return;
    const char *key = one_printf(t->arena, "%.*s.%.*s", (int)x->kids[0]->text.len, x->kids[0]->text.ptr, (int)name.len, name.ptr);
    *map_at(&t->names.homes, sv_from_cstr(key)) = (void *)(uintptr_t)node_make(&t->names, N_MODULE, sv_make(path.ptr, dot), 0, NULL, 0);
}

static void learn_homes(Tool *t, Names *probe, const J *x) {
    StrView usr = x->note ? str(get(x, "decl"), "decl_usr") : sv_empty();
    if (sv_starts_with_cstr(usr, "s:")) learn_home(t, probe, x->note->path, usr);
    for (const J *k = x->first; k; k = k->next)
        if (k->type == J_ARRAY || k->type == J_OBJECT) learn_homes(t, probe, k);
}

static void index_decl(Tool *t, const Source *file, const J *d, const Decl *parent);

static Decl *enter(Tool *t, const Source *file, const J *d, const Decl *parent) {
    Decl *x = ONE_NEW(t->arena, Decl);
    x->json = d;
    x->parent = parent;
    x->file = file;
    x->usr = str(d, "usr");
    x->suffix = "";
    if (x->usr.len) *map_at(&t->decls, x->usr) = x;
    *ONE_PUSH(t->arena, &t->all) = x;
    return x;
}

static void index_accessors(Tool *t, const Decl *storage, const J *list) {
    static const char *const kinds[][2] = {{"get", ".get"}, {"set", ".set"}, {"_modify", ".modify"}, {"_read", ".read"},
        {"modify", ".modify"}, {"read", ".read"}, {"willSet", ".willSet"}, {"didSet", ".didSet"}, {"init", ".init"},
        {"unsafeAddress", ".address"}, {"unsafeMutableAddress", ".mutableAddress"}};
    for (const J *a = list; a; a = a->next) {
        Decl *x = enter(t, storage->file, a, storage->parent);
        x->of = storage->json;
        x->path = storage->path;
        x->suffix = "?";
        for (size_t i = 0; i < sizeof kinds / sizeof *kinds; i++)
            if (flag(a, kinds[i][0])) x->suffix = kinds[i][1];
        if (get(a, "body")) *ONE_PUSH(t->arena, &t->bodies) = x;
    }
}

static const char *case_key(Tool *t, const char *type, StrView name) {
    return one_printf(t->arena, "%s.%.*s", type, (int)name.len, name.ptr);
}

static void enter_case(Tool *t, const Source *file, const J *element, const Decl *type) {
    Decl *x = enter(t, file, element, type);
    x->path = member_path(t, type, element);
    if (!type || !type->path) return;
    void **known = map_at(&t->cases, sv_from_cstr(case_key(t, type->path, name_of(element))));
    *known = *known ? (void *)(uintptr_t)&several : x;
}

static void index_locals(Tool *t, const Source *file, const J *x, const Decl *parent) {
    for (const J *k = x ? x->first : NULL; k; k = k->next) {
        if (k->type == J_ARRAY || k->type == J_OBJECT) {
            if (is_type_decl(k)) index_decl(t, file, k, parent);
            else if (!sv_eq_cstr(k->key, "original_init") && !sv_eq_cstr(k->key, "desugared_loop"))
                index_locals(t, file, k, parent);
        }
    }
}

static void index_members(Tool *t, const Source *file, const Decl *owner) {
    for (const J *m = items(owner->json, "members"); m; m = m->next) index_decl(t, file, m, owner);
}

static void index_decl(Tool *t, const Source *file, const J *d, const Decl *parent) {
    if (is_type_decl(d)) {
        Decl *x = enter(t, file, d, parent);
        x->path = member_path(t, parent, d);
        void **known = map_at(&t->types, sv_from_cstr(x->path));
        if (*known) *map_at(&t->twin_types, sv_from_cstr(x->path)) = x;
        else *known = x;
        if (is(d, "protocol")) index_protocol(t, d);
        index_members(t, file, x);
    } else if (is(d, "extension_decl")) {
        Decl *x = enter(t, file, d, parent);
        x->path = extension_path(t, d);
        if (x->path) index_members(t, file, x);
    } else if (is(d, "func_decl") || is(d, "constructor_decl") || is(d, "destructor_decl")) {
        Decl *x = enter(t, file, d, parent);
        x->path = member_path(t, parent, d);
        x->type = type_of(t, str(d, "interface_type"));
        if (get(d, "body")) *ONE_PUSH(t->arena, &t->bodies) = x;
        index_locals(t, file, get(d, "body"), x);
    } else if (is(d, "var_decl") || is(d, "subscript_decl")) {
        Decl *x = enter(t, file, d, parent);
        x->path = member_path(t, parent, d);
        x->type = type_of(t, str(d, "interface_type"));
        index_accessors(t, x, items(d, "accessors"));
    } else if (is(d, "enum_case_decl")) {
        for (const J *e = items(d, "elements"); e; e = e->next)
            if (!map_get(&t->decls, str(e, "usr"))) enter_case(t, file, e, parent);
    } else if (is(d, "top_level_code_decl")) {
        for (const J *e = items(get(d, "body"), "elements"); e; e = e->next)
            if (is(e, "var_decl") && str(e, "usr").len) index_decl(t, file, e, NULL);
        index_locals(t, file, get(d, "body"), NULL);
    } else if (is(d, "enum_element_decl") && !map_get(&t->decls, str(d, "usr"))) {
        enter_case(t, file, d, parent);
    }
}

static void put_head(Tool *t, OneText *o, const Decl *d);

static bool is_in_twin(const Tool *t, const Decl *d) {
    for (const Decl *p = d; t->twin_types.count && p; p = p->parent)
        if (p->path && map_get(&t->twin_types, sv_from_cstr(p->path))) return true;
    return false;
}

/* Private declarations of two files, members of two extensions that differ in their conditions, or a static and an
 * instance member can have one name and one type. The text form has no way to say which is meant. A requirement and its
 * default implementation are told apart: only one of them has a body, only the other one is reached through a witness. */
static void find_twins(Tool *t) {
    Map seen = {t->arena, NULL, 0, 0};
    for (uint32_t i = 0; i < t->all.count; i++) {
        Decl *d = t->all.items[i];
        if (!d->path || d->of || is(d->json, "extension_decl")) continue;
        d->twin = is_in_twin(t, d);
        if (is_type_decl(d->json)) continue;
        OneText o = new_text(t);
        if (d->parent && is(d->parent->json, "protocol")) one_text(&o, "requirement ");
        if (is(d->json, "enum_element_decl")) one_text(&o, "%s", d->path);      /* written without its type */
        else put_head(t, &o, d);
        void **at = map_at(&seen, sv_make(o.items, o.count));
        if (*at) ((Decl *)*at)->twin = d->twin = true;
        else *at = d;
    }
    for (uint32_t i = 0; i < t->all.count; i++) {       /* accessors share the lot of their property */
        Decl *d = t->all.items[i];
        const Decl *storage = d->of ? map_get(&t->decls, str(d->of, "usr")) : NULL;
        if (storage) d->twin = storage->twin;
    }
}

/* Whether a type names one of several types with the same path. Each node is looked at once. */
static bool names_twin(Tool *t, const Node *x) {
    if (!t->twin_types.count || x->kind == N_MODULE || x->kind == N_IDENT) return false;
    if (x->id >= t->twin_room) {
        uint32_t room = x->id * 2 + 64;
        char *more = ONE_NEW_N(t->arena, char, room);
        if (t->twin_room) memcpy(more, t->twin_nodes, t->twin_room);
        t->twin_nodes = more;
        t->twin_room = room;
    }
    if (t->twin_nodes[x->id]) return t->twin_nodes[x->id] == 2;
    bool found = is_nominal(x) && map_get(&t->twin_types, sv_from_cstr(path_text(t, x)));
    for (uint32_t i = 0; i < x->kid_count && !found; i++) found = names_twin(t, x->kids[i]);
    t->twin_nodes[x->id] = found ? 2 : 1;
    return found;
}

typedef struct Place { uint32_t line, col; } Place;

static Place place_of(const Source *file, uint32_t offset) {
    uint32_t lo = 0, hi = file->lines.count;
    while (hi - lo > 1) {
        uint32_t mid = lo + (hi - lo) / 2;
        if (file->lines.items[mid] <= offset) lo = mid;
        else hi = mid;
    }
    return (Place){lo + 1, offset - file->lines.items[lo] + 1};
}

static const Decl *find_decl(const Tool *t, StrView usr) { return usr.len ? map_get(&t->decls, usr) : NULL; }

/* ---- Isolation ---- */

typedef enum IsoKind { ISO_NONE = 0, ISO_SELF, ISO_ACTOR, ISO_PARAM, ISO_UNKNOWN } IsoKind;
typedef struct Iso { IsoKind kind; const Node *actor; uint32_t param; } Iso;

static bool has_attr(const J *d, const char *kind) {
    for (const J *a = items(d, "attrs"); a; a = a->next)
        if (is(a, kind)) return true;
    return false;
}

/* The compiler writes an inferred global actor as an implicit attribute, so it is always there to be read. */
static const Node *actor_attr(Tool *t, const J *d) {
    for (const J *a = items(d, "attrs"); a; a = a->next) {
        const Node *type = is(a, "custom_attr") ? type_of(t, str(a, "type")) : NULL;
        if (!type) continue;
        if (type == swift_type(&t->names, N_CLASS, "_Concurrency", "MainActor")) return type;
        if (is_nominal(type) && type->kind != N_PROTOCOL) {
            OneText o = new_text(t);
            put_path(&o, type);
            const Decl *own = map_get(&t->types, sv_from_cstr(o.items));
            if (own && has_attr(own->json, "global_actor_attr")) return type;
        }
    }
    return NULL;
}

static bool is_static(const J *d) { return flag(d, "static"); }

static Iso iso_of(Tool *t, const Decl *d) {
    Iso none = {ISO_NONE, NULL, 0};
    const J *j = d->of ? d->of : d->json;
    if (flag(j, "nonisolated") || flag(d->json, "nonisolated") || has_attr(j, "nonisolated_attr")) return none;
    const Node *actor = actor_attr(t, d->json);
    if (!actor) actor = actor_attr(t, j);
    if (actor) return (Iso){ISO_ACTOR, actor, 0};
    for (const J *p = items(get(d->json, "params"), "params"); p; p = p->next)
        if (flag(p, "isolated")) return (Iso){ISO_UNKNOWN, NULL, 0};
    const Decl *owner = d->parent;
    if (!owner || is_static(j) || is(j, "destructor_decl")) return none;
    if (is(j, "var_decl") && flag(j, "let")) return none;
    return flag(owner->json, "actor") ? (Iso){ISO_SELF, NULL, 0} : none;
}

static bool iso_same(Iso a, Iso b) { return a.kind == b.kind && a.actor == b.actor && a.param == b.param; }

/* ---- Local variables ---- */

typedef struct Local Local;
struct Local {
    StrView name, at;           /* `at`: "main.swift:3:7", known from the first use on */
    const char *text;           /* "x'2" */
    Local *shadowed;
    const Node *type;
    const Node *ref;            /* weak and unowned variables: the type of the storage */
    bool is_let, is_inout, is_func, several, is_async;
    uint32_t hole;              /* not 0: stands for this placeholder */
    bool hole_is_place;
    const char *global;         /* a variable of the module: its path */
    const J *captures;          /* of a local function */
    uint32_t scope_mark;        /* the capture list with an entry of this name */
    uint32_t capture_mark;      /* the last capture list that it was put into */
    bool escapes;               /* there: the closure outlives the call */
};
typedef ONE_VEC(Local *) LocalVec;

/* What an opaque value stands for: a placeholder, element `elem - 1` of one, or `value`. */
typedef struct Opaque { const Node *type; uint32_t hole, elem; const Node *whole; J *value; } Opaque;


/* The body that is being written, with everything inside it. */
typedef struct Body {
    Tool *tool;
    const Source *file;
    const Decl *decl;           /* NULL in the main file */
    OneText *out;
    const char *why;            /* the first reason to refuse */
    uint32_t indent, holes, opened, labels, capture_lists;
    Map locals, name_counts, opaques;
    LocalVec scope;
    ReqVec reqs;                /* what the generic parameters around it conform to */
    Iso iso;
    const Node *result_as;      /* the type that the next call gives, if a method returns dynamic Self */
    uint32_t awaits;            /* how many `await` are around */
    bool is_explicit;           /* the next conversion was written with `as` */
    Map *clause;                /* variables of the clause whose patterns are written */
    const J *outer_siblings;    /* the same for the statement of the main file */
    const J *siblings;          /* what follows a binding: the declarations of its variables */
    const Node *failure;        /* type of `return nil` in an init */
    bool in_ref;                /* the node around deals with weak or unowned storage */
    const Node *tuple_as;       /* type of the next tuple pattern, where the dump leaves its labels out */
    bool pattern_let;
} Body;

static void refuse(Body *b, const char *why) { if (!b->why) b->why = why; }
static void refuse_kind(Body *b, const char *what, StrView kind) {
    if (!b->why) b->why = one_printf(b->tool->arena, "%s %.*s", what, (int)kind.len, kind.ptr);
}

static uint32_t needed_number(Body *b, const J *e, const char *key) {
    const uint32_t n = number_of(e, key, UINT32_MAX);
    if (n != UINT32_MAX) return n;
    refuse_kind(b, "a node without its number:", sv_from_cstr(key));
    return 0;
}

static Local *find_local(const Body *b, StrView name) { return map_get(&b->locals, name); }

static Local *declare(Body *b, StrView name, const Node *type) {
    Local *v = ONE_NEW(b->tool->arena, Local);
    OneText o = new_text(b->tool);
    put_name(&o, name.len ? name : sv_from_cstr("_"));
    void **count = map_at(&b->name_counts, name);
    uintptr_t n = (uintptr_t)*count + 1;
    *count = (void *)n;
    if (n > 1) one_text(&o, "~%u", (unsigned)n);
    v->name = name;
    v->text = o.items;
    v->type = type;
    void **slot = map_at(&b->locals, name);
    v->shadowed = *slot;
    *slot = v;
    *ONE_PUSH(b->tool->arena, &b->scope) = v;
    return v;
}

static uint32_t open_scope(const Body *b) { return b->scope.count; }
static void close_scope(Body *b, uint32_t mark) {
    while (b->scope.count > mark) {
        Local *v = b->scope.items[--b->scope.count];
        *map_at(&b->locals, v->name) = v->shadowed;
    }
}

/* ---- Pieces of text ---- */

/* Every type of a body goes through here. */
static void put_type_of(Body *b, const Node *t) {
    if (t->has & HAS_ORDER) refuse(b, "an existential with several primary types: their order is not said");
    if (names_twin(b->tool, t)) refuse(b, "a type whose name another one has too");
    put_type(b->out, with_protocols(b->tool, t, &b->reqs));
}

static void put_quoted_type(Body *b, const char *key, const Node *t) {
    if (!t) { refuse(b, "a type that the tool cannot read"); return; }
    one_text(b->out, " %s=\"", key);
    put_type_of(b, t);
    one_text(b->out, "\"");
}

static void put_string(Body *b, const char *key, StrView s) {
    one_text(b->out, " %s=\"", key);
    for (uint32_t i = 0; i < s.len; i++) {
        unsigned char c = (unsigned char)s.ptr[i];
        if (c == '"' || c == '\\') one_text(b->out, "\\%c", c);
        else if (c < 0x20 || c == 0x7f) one_text(b->out, "\\x%02x", c);
        else one_text_sv(b->out, sv_make(s.ptr + i, 1));
    }
    one_text(b->out, "\"");
}

static void put_conf_text(Body *b, const char *key, const Node *type, const char *proto) {
    one_text(b->out, key ? " %s=\"" : " \"", key);
    put_type_of(b, type);
    one_text(b->out, ": %s\"", proto);
}

/* Opens `(name ty=".." lvalue loc=1:2`. The caller writes the rest and `)`. */
static void open_as(Body *b, const char *name, const Node *type, bool lvalue, const TextNote *at) {
    one_text(b->out, "(%s", name);
    put_quoted_type(b, "ty", type);
    if (lvalue) one_text(b->out, " lvalue");
    if (at && at->line) one_text(b->out, " loc=%u:%u", at->line, at->col);
}
static void close(Body *b) { one_text(b->out, ")"); }

static uint32_t new_hole(Body *b) { return ++b->holes; }

static void expr(Body *b, J *e);
static void place(Body *b, J *e);
static void child(Body *b, J *e) { one_text(b->out, " "); expr(b, e); }
static void child_place(Body *b, J *e) { one_text(b->out, " "); place(b, e); }

/* ---- Types of expressions ----
 * The mangled type of a dump writes the type inside an opened existential as the existential itself. While something is
 * open, the type is therefore worked out from the parts, and the two must agree apart from that. */

static const Node *without_opened(Names *names, const Node *t) {
    if (!(t->has & HAS_OPENED)) return t;
    if (t->kind == N_OPENED) return t->kids[0];
    const Node **kids = ONE_NEW_N(names->arena, const Node *, t->kid_count);
    for (uint32_t i = 0; i < t->kid_count; i++) kids[i] = without_opened(names, t->kids[i]);
    return node_make(names, t->kind, t->text, t->num, kids, t->kid_count);
}

/* `given` with the opened types that `worked_out` has in the same places. */
/* Whether nothing says which type it is: with `any P<Int>` it is Int. */
static bool is_free(const Node *assoc) {
    while (assoc->kind == N_ASSOC) assoc = assoc->kids[0];
    if (assoc->kind != N_OPENED) return false;
    for (uint32_t i = 0; i < assoc->kids[0]->kid_count; i++)
        if (assoc->kids[0]->kids[i]->kind != N_PROTOCOL) return false;
    return true;
}

static const Node *with_opened(Names *names, const Node *given, const Node *worked_out) {
    if (!given || !worked_out || !(worked_out->has & HAS_OPENED)) return given;
    if (without_opened(names, worked_out) == given) return worked_out;
    if (worked_out->kind == N_ASSOC && is_free(worked_out)) return worked_out;     /* the dump writes `Any` or a bound instead */
    if (given->kind != worked_out->kind || given->kid_count != worked_out->kid_count) return given;
    const Node **kids = ONE_NEW_N(names->arena, const Node *, given->kid_count);
    for (uint32_t i = 0; i < given->kid_count; i++) kids[i] = with_opened(names, given->kids[i], worked_out->kids[i]);
    return node_make(names, given->kind, given->text, given->num, kids, given->kid_count);
}

typedef struct Subst { const Node *param, *type; } Subst;
typedef ONE_VEC(Subst) SubstVec;

static const Node *substitute(Names *names, const Node *t, const SubstVec *s) {
    if (!t || !(t->has & HAS_PARAM)) return t;
    if (t->kind == N_PARAM) {
        for (uint32_t i = 0; i < s->count; i++)
            if (s->items[i].param == t) return s->items[i].type;
        return t;
    }
    const Node **kids = ONE_NEW_N(names->arena, const Node *, t->kid_count);
    for (uint32_t i = 0; i < t->kid_count; i++) kids[i] = substitute(names, t->kids[i], s);
    return node_make(names, t->kind, t->text, t->num, kids, t->kid_count);
}

static bool conforms_abstractly(const J *map, StrView param) {
    for (const J *r = items(map, "reqs"); r; r = r->next)
        if (sv_eq(str(r, "type"), param) && is(get(r, "conformance"), "abstract_conformance")) return true;
    return false;
}

/* The opened type for an existential, if exactly one with that text is open. */
static const Node *opened_for(Body *b, const Node *exist) {
    const Node *found = NULL;
    for (uint32_t i = 0; i < b->opaques.cap; i++) {
        const Opaque *o = b->opaques.slots[i].value;
        const Node *t = o ? o->type : NULL;
        if (t && t->kind == N_META) t = t->kids[0];
        if (!t || t->kind != N_OPENED || t->kids[0] != exist) continue;
        if (found && found != t) refuse(b, "two opened values of the same existential type");
        found = t;
    }
    return found;
}

static SubstVec substs_of(Body *b, const J *decl_ref) {
    SubstVec v = {0};
    const J *map = get(decl_ref, "substitutions");
    for (const J *s = items(map, "substitutions"); s; s = s->next) {
        Subst one = {type_of(b->tool, str(s, "generic_param")), type_of(b->tool, str(s, "replacement_type"))};
        if (!one.param || !one.type) refuse(b, "a type that the tool cannot read");
        else if (one.type->kind == N_EXIST && b->opened && conforms_abstractly(map, str(s, "generic_param"))) {
            const Node *open = opened_for(b, one.type);
            if (open) one.type = open;
        }
        if (one.param && one.type) *ONE_PUSH(b->tool->arena, &v) = one;
    }
    return v;
}

static const Node *result_type(const Node *f) { return f && f->kind == N_FUNC ? f->kids[1] : NULL; }
static const Node *wrapped_type(const Node *t) {
    return t && t->kind == N_BOUND && t->kids[0]->kind == N_ENUM && sv_eq_cstr(t->kids[0]->kids[1]->text, "Optional") &&
                   t->kid_count == 2 && t->kids[1]->kid_count == 1 ? t->kids[1]->kids[0] : NULL;
}

static const Node *expr_type(Body *b, const J *e);

static const Node *worked_out_type(Body *b, const J *e) {
    Names *names = &b->tool->names;
    if (is(e, "opaque_value_expr")) {
        const Opaque *o = map_get(&b->opaques, str(e, "identity"));
        return o ? o->type : NULL;
    }
    if (is(e, "declref_expr") || is(e, "member_ref_expr") || is(e, "subscript_expr")) {
        const J *d = get(e, "decl");
        const Local *v = str(d, "decl_usr").len ? NULL : find_local(b, str(d, "base_name"));
        if (v) return v->type;
        SubstVec s = substs_of(b, d);
        const Node *t = substitute(names, type_of(b->tool, str(d, "type_usr")), &s);
        return is(e, "subscript_expr") ? result_type(t) : t;
    }
    if (is(e, "dot_syntax_call_expr") || is(e, "constructor_ref_call_expr")) {
        const J *fn = get(e, "fn");                     /* named here without the level of self */
        return str(get(fn, "decl"), "decl_usr").len ? worked_out_type(b, fn) : expr_type(b, fn);
    }
    if (is(e, "call_expr") || is(e, "binary_expr") || is(e, "prefix_unary_expr") || is(e, "postfix_unary_expr"))
        return result_type(expr_type(b, get(e, "fn")));
    const J *sub = get(e, "sub_expr");
    if (is(e, "paren_expr") || is(e, "load_expr") || is(e, "await_expr") || is(e, "try_expr") || is(e, "inout_expr") ||
        is(e, "function_conversion_expr")) return expr_type(b, sub);
    if (is(e, "inject_into_optional")) {
        const Node *t = expr_type(b, sub);
        return t ? optional_of(names, t) : NULL;
    }
    if (is(e, "bind_optional_expr") || is(e, "force_value_expr")) return wrapped_type(expr_type(b, sub));
    if (is(e, "tuple_element_expr")) {
        const Node *t = expr_type(b, get(e, "base"));
        uint32_t i = number_of(e, "field #", UINT32_MAX);
        return t && t->kind == N_TUPLE && i < t->kid_count ? t->kids[i]->kids[0] : NULL;
    }
    return NULL;
}

static const Node *expr_type(Body *b, const J *e) {
    const Node *given = type_of(b->tool, str(e, "type"));
    if (!given || !b->opened || given->kind == N_BUILTIN) return given;
    return with_opened(&b->tool->names, given, worked_out_type(b, e));
}

static const Node *value_type(Body *b, const J *e) {        /* without `inout` */
    const Node *t = expr_type(b, e);
    if (t && t->kind == N_FUNC && e->note) return with_owners(&b->tool->names, t, e->note->type);
    return t && t->kind == N_INOUT ? t->kids[0] : t;
}

/* ---- References to declarations ---- */

typedef enum RefKind { REF_FUNC = 0, REF_INIT, REF_VAR, REF_SUBSCRIPT, REF_CASE, REF_LOCAL } RefKind;

typedef struct Ref {
    RefKind kind;
    Local *local;
    const Decl *own;            /* declared in this module */
    const Node *node, *type;    /* the demangled USR (NULL for C and Objective-C); the type without self */
    const char *path;
    Owner owner;
    const Node *protocol;
    bool in_extension, is_static, is_final, is_objc, knows_final;
    SubstVec subs;
} Ref;

static Owner owner_of(const Node *x) {
    if (!x) return OWN_NONE;
    if (x->kind == N_EXTENSION) x = x->kids[1];
    return x->kind == N_STRUCT ? OWN_STRUCT : x->kind == N_ENUM ? OWN_ENUM : x->kind == N_CLASS ? OWN_CLASS
         : x->kind == N_PROTOCOL ? OWN_PROTOCOL : OWN_NONE;
}

/* The module that the text dump names is the real one; symbols may carry an older name. */
static StrView real_module(const J *e) {
    if (!e || !e->note) return sv_empty();
    StrView p = e->note->path;
    uint32_t i = 0;
    while (i < p.len && p.ptr[i] != '.') i++;
    return i < p.len && p.len > i + 7 && memcmp(p.ptr + i, ".(file)", 7) == 0 ? sv_make(p.ptr, i) : sv_empty();
}

static const char *library_path(Body *b, const Node *x, StrView module) {
    OneText o = new_text(b->tool);
    const Node *cx = x->kids[0];
    const char *full = path_text(b->tool, x);
    if (!module.len) return full;
    if (cx->kind == N_EXTENSION && module_of(cx->kids[1]) != cx->kids[0]) return full;
    if (cx->kind != N_MODULE && !sv_eq(module_of(cx)->text, module)) {      /* an extension, with the symbols of the type */
        OneText type = new_text(b->tool);
        put_path(&type, cx);
        one_text(&o, "%.*s.(%s)%s", (int)module.len, module.ptr, type.items, full + type.count);
        return o.items;
    }
    const char *dot = strchr(full, '.');
    if (cx->kind == N_MODULE || dot) one_text(&o, "%.*s%s", (int)module.len, module.ptr, dot);
    return o.items;
}

/* The Swift name of something from a header: owner from the text dump, labels from the mangled type. */
static const char *foreign_path(Body *b, const J *e, const J *d, Ref *r) {
    if (!e || !e->note || !e->note->path.len) return NULL;
    OneText o = new_text(b->tool);
    StrView p = e->note->path, name = str(d, "base_name");
    uint32_t dot = 0, depth = 0;
    for (uint32_t i = 0; i < p.len; i++) {
        if (p.ptr[i] == '(') depth++;
        if (p.ptr[i] == ')') depth--;
        if (p.ptr[i] == '.' && !depth && p.len - i > name.len && memcmp(p.ptr + i + 1, name.ptr, name.len) == 0) dot = i;
    }
    for (uint32_t i = 0; i < dot; i++) {
        if (p.len - i > 7 && memcmp(p.ptr + i, ".(file)", 7) == 0) { i += 6; continue; }
        if (p.len - i > 10 && memcmp(p.ptr + i, " extension", 10) == 0) { i += 9; continue; }
        one_text_sv(&o, sv_make(p.ptr + i, 1));
    }
    one_text(&o, ".");
    put_name(&o, name);
    const Mangled *m = type_text(&b->tool->names, str(d, "type_usr"));
    if (r->kind == REF_FUNC || r->kind == REF_INIT || r->kind == REF_SUBSCRIPT)
        if (m && m->node && m->node->kind == N_FUNC)
            put_labels(&o, m->labels ? m->labels : node0(&b->tool->names, N_LABELS, ""), func_arity(m->node));
    return o.items;
}

static void foreign_ref(Body *b, const J *e, const J *d, Ref *r) {
    StrView usr = str(d, "decl_usr"), name = str(d, "base_name");
    r->is_objc = false;
    for (uint32_t i = 0; i + 5 <= usr.len; i++)
        if (memcmp(usr.ptr + i, "objc(", 5) == 0) r->is_objc = true;
    const char *member = NULL;
    for (uint32_t i = 0; i + 4 <= usr.len; i++)
        if (memcmp(usr.ptr + i, "(im)", 4) == 0 || memcmp(usr.ptr + i, "(cm)", 4) == 0 || memcmp(usr.ptr + i, "(py)", 4) == 0)
            member = usr.ptr + i;
    r->type = type_of(b->tool, str(d, "type_usr"));
    r->owner = r->is_objc ? OWN_CLASS : OWN_NONE;
    if (sv_eq_cstr(name, "init")) r->kind = REF_INIT;
    else if (sv_eq_cstr(name, "subscript")) r->kind = REF_SUBSCRIPT;
    else if (member) r->kind = member[1] == 'p' ? REF_VAR : REF_FUNC;
    else if (sv_starts_with_cstr(usr, "c:@F@")) r->kind = REF_FUNC;
    else if (sv_starts_with_cstr(usr, "c:@E@") && r->type && r->type->kind == N_FUNC) r->kind = REF_CASE;
    else if (r->type && r->type->kind == N_FUNC && !sv_starts_with_cstr(usr, "c:@S@")) refuse(b, "a header declaration of unclear kind");
    else r->kind = REF_VAR;
    if (member && member[1] == 'c') r->is_static = true;
    r->path = r->own ? r->own->path : foreign_path(b, e, d, r);
}

static void swift_ref(Body *b, const J *e, const J *d, Ref *r) {
    const Mangled *m = mangled_get(&b->tool->names, sv_make(str(d, "decl_usr").ptr + 2, str(d, "decl_usr").len - 2));
    const Node *x = m->node;
    if (x && x->kind == N_STATIC) r->is_static = true, x = x->kids[0];
    if (!x || !is_entity(x)) { refuse_kind(b, "a declaration name that the tool cannot read:", str(d, "decl_usr")); return; }
    r->node = x;
    r->type = x->kids[3];
    const Node *cx = x->kids[0];
    r->owner = owner_of(cx);
    r->in_extension = cx->kind == N_EXTENSION;
    if (r->owner == OWN_PROTOCOL && !r->in_extension) r->protocol = cx;
    r->kind = x->kind == N_INIT || x->kind == N_ALLOC_INIT ? REF_INIT : x->kind == N_VAR ? REF_VAR
            : x->kind == N_SUBSCRIPT ? REF_SUBSCRIPT : REF_FUNC;
    const Node *self = r->type->kind == N_FUNC ? r->type->kids[0] : NULL;
    if (r->own ? is(r->own->json, "enum_element_decl")
               : r->kind == REF_FUNC && !r->is_static && r->owner == OWN_ENUM && self && self->kind == N_META) {
        r->kind = REF_CASE;
        r->type = r->type->kids[1];
    }
    r->path = r->own ? one_printf(b->tool->arena, "%s%s", r->own->path, r->own->suffix) : library_path(b, x, real_module(e));
}

static void own_facts(Ref *r) {
    const J *j = r->own->json;
    const Decl *owner = r->own->parent;
    r->knows_final = true;
    r->is_static = r->is_static || is_static(j);
    r->is_final = flag(j, "final") || (owner && flag(owner->json, "final")) || flag(j, "willSet") || flag(j, "didSet");
    r->is_objc = flag(j, "dynamic") || (owner && is(owner->json, "protocol") && flag(owner->json, "@objc"));
    r->in_extension = owner && is(owner->json, "extension_decl");
    if (owner && is(owner->json, "protocol")) r->owner = OWN_PROTOCOL;
    else if (owner && is(owner->json, "class_decl")) r->owner = OWN_CLASS;
}

/* The variable that a name means here. The text dump says where it is declared, which must be the same every time. */
static Local *local_ref(Body *b, const J *e, const J *d) {
    Local *v = find_local(b, str(d, "base_name"));
    if (!v) { refuse(b, "a local declaration that the tool did not see"); return NULL; }
    StrView at = e && e->note ? e->note->at : sv_empty();
    if (v->several || !at.len) return v;
    if (!v->at.len) v->at = at;
    else if (!sv_eq(v->at, at)) refuse(b, "a name that is not the variable the tool expected");
    return v;
}

static Ref resolve(Body *b, const J *e, const J *d) {
    Ref r = {0};
    StrView usr = str(d, "decl_usr");
    r.own = find_decl(b->tool, usr);
    if (!usr.len || (!r.own && find_local(b, str(d, "base_name")) && find_local(b, str(d, "base_name"))->is_func &&
                     sv_starts_with_cstr(usr, "s:"))) {
        r.kind = REF_LOCAL;
        r.local = local_ref(b, e, d);
        return r;
    }
    if (sv_starts_with_cstr(usr, "s:")) swift_ref(b, e, d, &r);
    else if (sv_starts_with_cstr(usr, "c:")) foreign_ref(b, e, d, &r);
    else refuse(b, "a declaration name that the tool cannot read");
    if (r.own) own_facts(&r);
    if (r.own && r.own->twin) refuse(b, "a name that two members share");
    r.subs = substs_of(b, d);
    if (e && e->note) r.type = with_owners_of(&b->tool->names, r.type, e->note->type);
    if (r.type && (r.type->has & HAS_BARE)) {
        const ReqVec reqs = reqs_of_map(b->tool, get(d, "substitutions"));
        r.type = with_protocols(b->tool, r.type, &reqs);
    }
    if (!r.path) refuse(b, "a declaration without a name");
    return r;
}

static bool has_overload_type(const Ref *r) { return r->kind == REF_FUNC || r->kind == REF_INIT || r->kind == REF_SUBSCRIPT; }

static void put_dcl(Body *b, const char *key, const Ref *r) {
    if (r->local) { one_text(b->out, " %s=@\"%s\"", key, r->local->text); return; }
    one_text(b->out, " %s=@\"%s\"", key, r->path ? r->path : "?");
    if (!has_overload_type(r) || !r->type) return;
    if (names_twin(b->tool, r->type)) refuse(b, "a type whose name another one has too");
    one_text(b->out, "#\"");
    put_type(b->out, r->type);
    one_text(b->out, "\"");
}

static void put_subst_vec(Body *b, const SubstVec *s) {
    if (!s->count) return;
    one_text(b->out, " subs=\"<");
    for (uint32_t i = 0; i < s->count; i++) {
        if (i) one_text(b->out, ", ");
        put_type_of(b, s->items[i].type);
    }
    one_text(b->out, ">\"");
}

static void put_subs(Body *b, const Ref *r) { put_subst_vec(b, &r->subs); }

typedef enum Via { VIA_DIRECT = 0, VIA_CLASS, VIA_SUPER, VIA_WITNESS, VIA_OBJC, VIA_OBJC_SUPER } Via;
static const char *const via_words[] = {"direct", "class", "super", "witness", "objc", "objc_super"};

/* How a member is reached. A library does not say in the dump whether a member of a class is final. */
static Via via_of(Body *b, const Ref *r, bool super, bool fixed_type) {
    if (r->is_objc) return super ? VIA_OBJC_SUPER : VIA_OBJC;
    if (r->protocol) return VIA_WITNESS;
    if (r->owner == OWN_PROTOCOL && !r->in_extension) return VIA_WITNESS;
    if (r->owner != OWN_CLASS || r->in_extension) return VIA_DIRECT;
    if (r->kind == REF_INIT && (super || fixed_type)) return VIA_DIRECT;
    if (!r->knows_final) { refuse(b, "a member of a library class: the dump does not say if it is final"); return VIA_DIRECT; }
    if (r->is_final) return VIA_DIRECT;
    return super ? VIA_SUPER : VIA_CLASS;
}

static void put_via(Body *b, const Ref *r, Via via) {
    if (via != VIA_DIRECT) one_text(b->out, " dispatch=%s", via_words[via]);
    if (via != VIA_WITNESS) return;
    if (!r->protocol || !r->subs.count) { refuse(b, "a requirement without its conformance"); return; }
    put_conf_text(b, "conf", r->subs.items[0].type, path_text(b->tool, r->protocol));
}

/* ---- Reads: hops, errors, waiting ---- */

typedef struct Effects { bool hops, throws, waits; Iso to; } Effects;

static bool is_place(const J *e) { return e->note && e->note->lvalue; }

static J *decl_ref_of(const J *e) {
    return is(e, "declref_expr") || is(e, "member_ref_expr") || is(e, "subscript_expr") ? get(e, "decl") : NULL;
}

static const J *getter_of(const J *storage) {
    for (const J *a = items(storage, "accessors"); a; a = a->next)
        if (flag(a, "get")) return a;
    return NULL;
}

/* What the read of this one name does, not of the names below it. */
static Effects effects_of(Body *b, const J *e) {
    Effects fx = {0};
    const J *d = decl_ref_of(e);
    if (!d) return fx;
    fx.throws = get(e, "throws") != NULL;
    const Decl *own = find_decl(b->tool, str(d, "decl_usr"));
    if (own && (is(own->json, "var_decl") || is(own->json, "subscript_decl"))) {
        const J *getter = getter_of(own->json);
        const Node *type = getter ? type_of(b->tool, str(getter, "interface_type")) : NULL;
        const Node *inner = own->parent ? result_type(type) : type;
        if (inner && inner->kind == N_FUNC) {
            fx.waits = inner->num & F_ASYNC;
            fx.throws = fx.throws || inner->num & F_THROWS;
        }
        fx.to = iso_of(b->tool, own);
        const J *base = get(e, "base");
        bool own_self = is(base, "declref_expr") && sv_eq_cstr(str(get(base, "decl"), "base_name"), "self") && b->iso.kind == ISO_SELF;
        bool same = fx.to.kind == ISO_NONE || (fx.to.kind == ISO_SELF ? own_self : iso_same(fx.to, b->iso));
        fx.hops = !same && b->awaits;
        return fx;
    }
    const Local *v = str(d, "decl_usr").len ? NULL : find_local(b, str(d, "base_name"));
    fx.waits = v && v->is_async;
    return fx;
}

static void put_iso(Body *b, const char *key, Iso iso) {
    if (iso.kind == ISO_ACTOR) { put_quoted_type(b, key, iso.actor); return; }
    if (iso.kind == ISO_UNKNOWN || iso.kind == ISO_PARAM) refuse(b, "an isolated parameter");
    one_text(b->out, " %s=%s", key, iso.kind == ISO_SELF ? "self" : "none");
}

/* A name that means the same each time and costs nothing to repeat. */
static bool is_constant(Body *b, const J *e) {
    if (!is(e, "declref_expr") || is_place(e)) return false;
    const Local *v = str(get(e, "decl"), "decl_usr").len ? NULL : find_local(b, str(get(e, "decl"), "base_name"));
    return v && !v->is_async && !v->hole;
}

static void put_hop(Body *b, Iso to, J *actor) {
    put_iso(b, "hop", to);
    if (to.kind != ISO_SELF) return;
    if (!actor || !is_constant(b, actor)) { refuse(b, "a hop to an actor that is no plain variable"); return; }
    one_text(b->out, " actor=");
    expr(b, actor);
}

static void read_node(Body *b, J *e);
static J *without_parens(J *e);

/* The type of the storage if `e` names a weak or unowned variable. The dump gives such a name the type of its value. */
static const Node *ref_storage(Body *b, J *e) {
    e = without_parens(e);
    if (!is(e, "declref_expr") && !is(e, "member_ref_expr")) return NULL;
    const J *d = get(e, "decl");
    const Decl *own = find_decl(b->tool, str(d, "decl_usr"));
    const Local *v = own ? NULL : find_local(b, str(d, "base_name"));
    if (v && !str(d, "decl_usr").len) return v->ref;
    const Node *t = own ? type_of(b->tool, str(own->json, "interface_type")) : NULL, *type = value_type(b, e);
    if (!t || !type || (t->kind != N_WEAK && t->kind != N_UNOWNED && t->kind != N_UNMANAGED)) return NULL;
    return node1(&b->tool->names, t->kind, type);
}

static void open_strong(Body *b, const J *e, const Node *type) {
    open_as(b, "convert", type, false, e->note);
    one_text(b->out, " how=lvalue_ref ");
}

static bool any_effect(Effects fx) { return fx.hops || fx.throws || fx.waits; }

/* A stored variable of the module that may only be set elsewhere (`private(set)`): the dump gives it as a value, but it
 * is read like every other variable. */
static bool is_read_only_here(Body *b, const J *e) {
    if (!is(e, "declref_expr") || !e->note || e->note->lvalue) return false;
    const Decl *own = find_decl(b->tool, str(get(e, "decl"), "decl_usr"));
    if (!own || !is(own->json, "var_decl") || flag(own->json, "let")) return false;
    for (const J *a = items(own->json, "accessors"); a; a = a->next)
        if (flag(a, "get") && !flag(a, "implicit")) return false;
    return true;
}

/* `e` read as a value, with the LOAD that says what happens on the way. */
static void load(Body *b, J *at, J *e, bool must) {
    if (is(e, "paren_expr")) { load(b, at, get(e, "sub_expr"), must); return; }
    if (is(e, "await_expr") || is(e, "try_expr")) {
        bool waits = is(e, "await_expr");
        open_as(b, waits ? "await" : "try", value_type(b, at), false, e->note);
        b->awaits += waits;
        one_text(b->out, " ");
        load(b, at, get(e, "sub_expr"), must);
        b->awaits -= waits;
        close(b);
        return;
    }
    if ((is(e, "bind_optional_expr") || is(e, "force_value_expr")) && ref_storage(b, get(e, "sub_expr"))) must = false;
    if (is_read_only_here(b, e)) e->note->lvalue = must = true;
    Effects fx = effects_of(b, e);
    const Node *ref = ref_storage(b, e);
    J *base = is(e, "member_ref_expr") ? get(e, "base") : NULL;
    if (!any_effect(fx) && base && is_place(base) && any_effect(effects_of(b, base))) {
        if (ref) refuse(b, "weak or unowned storage of another actor");
        /* Only a whole value crosses a border, so the member is one of a value. */
        Ref r = resolve(b, e, get(e, "decl"));
        open_as(b, "member", value_type(b, e), false, e->note);
        put_dcl(b, "ref", &r);
        put_subs(b, &r);
        put_via(b, &r, via_of(b, &r, false, false));
        one_text(b->out, " base=");
        load(b, base, base, true);
        close(b);
        return;
    }
    bool wrap = must || any_effect(fx);
    if (wrap) {
        if (ref) open_strong(b, at, value_type(b, at));
        open_as(b, "load", ref ? ref : value_type(b, at), false, at->note);
        b->in_ref = ref != NULL;
        if (fx.throws) one_text(b->out, " throws");
        if (fx.waits) one_text(b->out, " async");
        if (fx.hops) put_hop(b, fx.to, get(e, "base"));
        one_text(b->out, " ");
    }
    if (decl_ref_of(e)) read_node(b, e);
    else expr(b, e);
    if (wrap) close(b);
    if (wrap && ref) close(b);
}

static void load_expr(Body *b, J *e) { load(b, e, get(e, "sub_expr"), true); }

/* ---- Names and members ---- */

static J *without_parens(J *e) {
    while (is(e, "paren_expr") || is(e, "unsafe_expr") || is(e, "dot_self_expr")) e = get(e, "sub_expr");
    return e;
}

static J *without_inout(J *e) {
    e = without_parens(e);
    return is(e, "inout_expr") ? without_parens(get(e, "sub_expr")) : e;
}

/* The receiver. If the member returns dynamic Self, it keeps the type it had before the upcast. */
static void put_base(Body *b, J *base, bool keep_type) {
    if (!base) return;
    base = without_inout(base);
    while (keep_type && (is(base, "derived_to_base_expr") || is(base, "archetype_to_super_expr") || is(base, "metatype_conversion_expr")))
        base = without_inout(get(base, "sub_expr"));
    one_text(b->out, " base=");
    expr(b, base);
}

static bool is_super(J *base) {
    base = without_inout(base);
    while (is(base, "derived_to_base_expr")) base = without_inout(get(base, "sub_expr"));
    return is(base, "super_ref_expr");
}

static void put_hole_ref(Body *b, const J *e, const Node *type, bool lvalue, uint32_t hole) {
    open_as(b, "placeholder", type, lvalue, e->note);
    one_text(b->out, " hole=%u)", hole);
}

/* What stands around a name of weak or unowned storage. True: a CONVERT is open. */
static bool enter_ref(Body *b, J *e, const Node **type) {
    const Node *ref = ref_storage(b, e);
    bool known = b->in_ref;
    b->in_ref = false;
    if (!ref) return false;
    if (!known && is_place(e)) refuse(b, "weak or unowned storage as a place");
    if (!known) open_strong(b, e, *type);
    *type = ref;
    return !known;
}

static void name_node(Body *b, J *e) {
    Ref r = resolve(b, e, get(e, "decl"));
    const Node *type = value_type(b, e);
    if (r.local && r.local->hole) { put_hole_ref(b, e, type, r.local->hole_is_place, r.local->hole); return; }
    bool is_func = r.local ? r.local->is_func : r.kind == REF_FUNC || r.kind == REF_INIT || r.kind == REF_CASE;
    bool strong = enter_ref(b, e, &type);
    open_as(b, is_func ? "func" : "var", type, is_place(e), e->note);
    put_dcl(b, "ref", &r);
    put_subs(b, &r);
    if (flag(e, "direct_to_storage")) one_text(b->out, " direct");
    close(b);
    if (strong) close(b);
}

static void member_node(Body *b, J *e) {
    J *base = get(e, "base");
    Ref r = resolve(b, e, get(e, "decl"));
    bool super = flag(e, "super") || is_super(base), direct = flag(e, "direct_to_storage");
    const Node *type = value_type(b, e);
    bool strong = enter_ref(b, e, &type);
    open_as(b, r.is_static ? "var" : "member", type, is_place(e), e->note);
    put_dcl(b, "ref", &r);
    put_subs(b, &r);
    bool stored_let = r.own && flag(r.own->json, "let");
    put_via(b, &r, direct || stored_let || flag(e, "direct_to_impl") ? VIA_DIRECT : via_of(b, &r, super, false));
    if (direct) one_text(b->out, " direct");
    put_base(b, base, false);
    close(b);
    if (strong) close(b);
}

/* ---- Calls ---- */

static bool is_default_arg(const J *arg) { return is(get(arg, "expr"), "default_argument_expr"); }

static void put_order(Body *b, const J *args) {
    uint32_t n = count_of(args), at = 0;
    bool defaults = false, as_written = true;
    for (const J *a = args; a; a = a->next) {
        if (is_default_arg(a)) defaults = true;
        else if (defaults) as_written = false;
    }
    if (as_written) return;
    one_text(b->out, " order=\"");
    for (int round = 0; round < 2; round++) {
        uint32_t i = 0;
        for (const J *a = args; a; a = a->next, i++)
            if (is_default_arg(a) == (round == 1)) one_text(b->out, at++ ? " %u" : "%u", i);
    }
    if (at != n) refuse(b, "arguments that the tool cannot order");
    one_text(b->out, "\"");
}

static void put_args(Body *b, J *args) {
    for (J *a = args; a; a = a->next) {
        J *e = without_parens(get(a, "expr"));
        if (is(e, "vararg_expansion_expr")) {
            one_text(b->out, " variadic=");
            expr(b, get(e, "sub_expr"));
        } else if (is(e, "pack_expr")) {
            one_text(b->out, " pack={");
            for (J *x = items(e, "elements"); x; x = x->next) child(b, x);
            one_text(b->out, " }");
        } else {
            child(b, e);
        }
    }
}

static bool has_text(StrView s, const char *part) {
    size_t n = strlen(part);
    for (uint32_t i = 0; i + n <= s.len; i++)
        if (memcmp(s.ptr + i, part, n) == 0) return true;
    return false;
}

/* The compiler names the isolation of the callee in words. */
static Iso crossing_of(Body *b, const J *call, const Ref *r) {
    StrView s = str(call, "isolation_crossing");
    if (!s.len || sv_eq_cstr(s, "none")) return (Iso){ISO_UNKNOWN, NULL, 0};
    uint32_t at = 0;
    while (at + 8 < s.len && memcmp(s.ptr + at, "callee='", 8) != 0) at++;
    StrView to = sv_make(s.ptr + at, s.len - at);
    if (has_text(to, "instance of actor")) return (Iso){ISO_SELF, NULL, 0};
    if (has_text(to, "global actor MainActor")) return (Iso){ISO_ACTOR, swift_type(&b->tool->names, N_CLASS, "_Concurrency", "MainActor"), 0};
    if (has_text(to, "global actor") && r->own) return iso_of(b->tool, r->own);
    if (!has_text(to, "='nonisolated'") && !has_text(to, "='preconcurrency nonisolated'") && !has_text(to, "='@concurrent'"))
        refuse_kind(b, "a border of isolation:", s);
    return (Iso){ISO_NONE, NULL, 0};
}

static void put_effects(Body *b, const J *call, const Node *func) {
    if (get(call, "throws")) one_text(b->out, " throws");
    if (func && func->kind == N_FUNC && func->num & F_ASYNC) one_text(b->out, " async");
}

/* What is called: a declaration with or without receiver, or a function value (`decl` NULL). */
typedef struct Callee { J *name, *decl, *base, *value; const Node *type; bool is_init, delegates; } Callee;

static Callee callee_of(Body *b, J *fn) {
    Callee c = {0};
    J *f = without_parens(fn);
    while (is(f, "function_conversion_expr")) {
        J *inner = without_parens(get(f, "sub_expr"));
        if (!is(inner, "function_conversion_expr") && !is(inner, "declref_expr") && !is(inner, "dot_syntax_call_expr") &&
            !is(inner, "constructor_ref_call_expr")) break;
        f = inner;
    }
    c.value = f;
    c.type = value_type(b, f);
    if (is(f, "declref_expr")) {
        const J *d = get(f, "decl");
        const Local *v = str(d, "decl_usr").len ? NULL : find_local(b, str(d, "base_name"));
        const Ref r = v ? (Ref){0} : resolve(b, f, d);
        bool is_accessor = r.own && is(r.own->json, "accessor_decl");
        if (v ? v->is_func : r.kind != REF_VAR || is_accessor) c.name = f, c.decl = get(f, "decl");
        return c;
    }
    if (!is(f, "dot_syntax_call_expr") && !is(f, "constructor_ref_call_expr")) return c;
    J *name = without_parens(get(f, "fn"));
    while (is(name, "function_conversion_expr")) name = without_parens(get(name, "sub_expr"));
    if (!is(name, "declref_expr") && !is(name, "other_constructor_ref_expr")) return c;
    c.name = name;
    c.decl = get(name, "decl");
    c.base = get(items(get(f, "args"), "args"), "expr");
    c.is_init = is(f, "constructor_ref_call_expr");
    c.delegates = is(name, "other_constructor_ref_expr");
    return c;
}

/* `T.init` on a type that is written goes straight to it, `type(of: x).init` through the table. */
static bool is_written_type(J *base) {
    base = without_inout(base);
    while (is(base, "derived_to_base_expr")) base = without_inout(get(base, "sub_expr"));
    return is(base, "type_expr");
}

static const Node *with_result(Names *names, const Node *f, const Node *result) {
    if (!f || f->kind != N_FUNC || f->kids[1] == result) return f;
    const Node **kids = ONE_NEW_N(names->arena, const Node *, f->kid_count);
    memcpy(kids, f->kids, f->kid_count * sizeof *kids);
    kids[1] = result;
    return node_make(names, f->kind, f->text, f->num, kids, f->kid_count);
}

static void put_callee(Body *b, const Callee *c, const Ref *r, bool keep_type) {
    put_dcl(b, "ref", r);
    put_subs(b, r);
    if (r->local || r->kind == REF_CASE) return;
    bool super = c->base && is_super(c->base), is_class = r->owner == OWN_CLASS;
    bool fixed = r->kind == REF_INIT && (super || (c->is_init && is_written_type(c->base)));
    put_via(b, r, via_of(b, r, super, fixed || (r->is_static && !is_class)));
    if (r->kind == REF_INIT && !c->delegates) one_text(b->out, " allocating");
    put_base(b, c->base, keep_type && r->kind != REF_INIT);
}

static bool is_optional(const Node *t) { return wrapped_type(t) != NULL; }

/* Functions of the Builtin module have no symbol name: only the text dump says where they are from. */
static bool builtin_call(Body *b, J *e) {
    J *f = without_parens(get(e, "fn"));
    if (!is(f, "declref_expr") || str(get(f, "decl"), "decl_usr").len || !f->note) return false;
    if (!sv_starts_with_cstr(f->note->path, "Builtin.")) return false;
    open_as(b, "builtin", value_type(b, e), false, e->note);
    put_string(b, "name", str(get(f, "decl"), "base_name"));
    SubstVec subs = substs_of(b, get(f, "decl"));
    put_subst_vec(b, &subs);
    put_args(b, items(get(e, "args"), "args"));
    close(b);
    return true;
}

static void call_node(Body *b, J *e) {
    if (builtin_call(b, e)) return;
    const Node *type = value_type(b, e), *as = b->result_as;
    b->result_as = NULL;
    Callee c = callee_of(b, get(e, "fn"));
    J *args = items(get(e, "args"), "args");
    Ref r = {0};
    if (c.decl) r = resolve(b, c.name, c.decl);
    const Node *func = c.type;
    if (as && c.decl) type = as, func = with_result(&b->tool->names, func, as);
    if (c.delegates) type = is_optional(result_type(func)) ? optional_of(&b->tool->names, empty_tuple(&b->tool->names)) : empty_tuple(&b->tool->names);
    Iso to = crossing_of(b, e, &r);
    /* Nobody goes anywhere for a callee without an isolation, nor for an actor that does not exist yet. */
    if (to.kind == ISO_NONE || (to.kind == ISO_SELF && r.kind == REF_INIT)) to.kind = ISO_UNKNOWN;
    uint32_t hole = 0;
    J *actor = c.base ? without_inout(c.base) : NULL;
    if (to.kind == ISO_SELF && !(actor && is_constant(b, actor))) {
        if (!actor) { refuse(b, "a hop to an actor without a receiver"); return; }
        hole = new_hole(b);
        open_as(b, "let", type, false, e->note);
        one_text(b->out, " hole=%u value=", hole);
        expr(b, actor);
        one_text(b->out, " body=");
    }
    J *held = NULL;
    if (hole) {
        held = ONE_NEW(b->tool->arena, J);
        *held = *actor;
        held->hole = hole;
        c.base = held;
    }
    open_as(b, r.kind == REF_CASE && c.decl ? "case" : "call", type, false, e->note);
    if (c.decl) {
        put_callee(b, &c, &r, as != NULL);
    } else {
        one_text(b->out, " value=");
        expr(b, c.value);
    }
    put_quoted_type(b, "func", func);
    put_order(b, args);
    put_effects(b, e, func);
    if (to.kind != ISO_UNKNOWN) {
        put_iso(b, "hop", to);
        if (to.kind == ISO_SELF) { one_text(b->out, " actor="); expr(b, held ? held : actor); }
    }
    put_args(b, args);
    close(b);
    if (hole) close(b);
}

/* A member that is named and not called: an enum case without values, or a method as a function value. */
static void unapplied_node(Body *b, J *e) {
    Callee c = callee_of(b, e);
    if (!c.decl) {
        refuse(b, "a method as a value that needs its own closure");
        return;
    }
    Ref r = resolve(b, c.name, c.decl);
    const Node *type = value_type(b, e);
    bool is_case = r.kind == REF_CASE && type && type->kind != N_FUNC;
    open_as(b, is_case ? "case" : "func", type, false, e->note);
    put_callee(b, &c, &r, false);
    if (is_case) {
        Names *names = &b->tool->names;
        const Node *kids[2] = {empty_tuple(names), type};
        put_quoted_type(b, "func", node_make(names, N_FUNC, sv_empty(), 0, kids, 2));
    }
    close(b);
}

/* The type of a subscript for these arguments: the declaration tells the kind of each parameter, the arguments its type,
 * since names like `Self.Index` are worked out there already. */
static const Node *subscript_type(Body *b, const Ref *r, const J *args, const Node *element) {
    Names *names = &b->tool->names;
    const Node *f = r->type;
    uint32_t n = count_of(args), i = 0;
    if (!f || f->kind != N_FUNC || !element) return NULL;
    const Node *const *old = f->kids[0]->kind == N_TUPLE ? f->kids[0]->kids : NULL;
    if (old && f->kids[0]->kid_count != n) return NULL;
    const Node **params = ONE_NEW_N(names->arena, const Node *, n + 1);
    for (const J *a = args; a; a = a->next, i++) {
        const Node *t = value_type(b, get(a, "expr"));
        if (!t) return NULL;
        const Node *elem = old ? old[i] : NULL;
        const Node *declared = elem ? elem->kids[0] : f->kids[0];
        if (t->kind == N_FUNC && declared->kind == N_FUNC)
            t = node_make(names, N_FUNC, t->text, t->num | (declared->num & F_AUTOCLOSURE), t->kids, t->kid_count);
        params[i] = elem ? node_make(names, N_ELEM, elem->text, elem->num, &t, 1) : t;
    }
    const Node *kids[2] = {old ? node_make(names, N_TUPLE, sv_empty(), 0, params, n) : n ? params[0] : empty_tuple(names), element};
    return node_make(names, N_FUNC, f->text, f->num, kids, 2);
}

static void subscript_node(Body *b, J *e) {
    const J *d = get(e, "decl");
    if (!d) { refuse(b, "a subscript without a declaration"); return; }
    Ref r = resolve(b, e, d);
    J *args = items(get(e, "args"), "args"), *base = get(e, "base");
    open_as(b, "subscript", value_type(b, e), is_place(e), e->note);
    put_dcl(b, "ref", &r);
    put_subs(b, &r);
    put_via(b, &r, flag(e, "direct_to_impl") ? VIA_DIRECT : via_of(b, &r, flag(e, "super") || is_super(base), false));
    put_base(b, base, false);
    put_quoted_type(b, "func", subscript_type(b, &r, args, value_type(b, e)));
    put_order(b, args);
    put_args(b, args);
    close(b);
}

static void read_node(Body *b, J *e) {
    if (is(e, "declref_expr")) name_node(b, e);
    else if (is(e, "member_ref_expr")) member_node(b, e);
    else subscript_node(b, e);
}

static void read_expr(Body *b, J *e) {
    if (is_place(e)) read_node(b, e);
    else load(b, e, e, false);
}

static void default_arg(Body *b, J *e) {
    Ref r = resolve(b, NULL, get(e, "default_args_owner"));
    open_as(b, "default_arg", value_type(b, e), false, e->note);
    put_dcl(b, "func", &r);
    one_text(b->out, " param=%u", needed_number(b, e, "param"));
    put_subs(b, &r);
    close(b);
}

/* ---- Literals ---- */

static const char *literal_protocol(StrView label) {
    static const char *const rows[][2] = {
        {"_builtinIntegerLiteral", "Swift._ExpressibleByBuiltinIntegerLiteral"},
        {"_builtinFloatLiteral", "Swift._ExpressibleByBuiltinFloatLiteral"},
        {"_builtinBooleanLiteral", "Swift._ExpressibleByBuiltinBooleanLiteral"},
        {"_builtinStringLiteral", "Swift._ExpressibleByBuiltinStringLiteral"},
        {"_builtinExtendedGraphemeClusterLiteral", "Swift._ExpressibleByBuiltinExtendedGraphemeClusterLiteral"},
        {"_builtinUnicodeScalarLiteral", "Swift._ExpressibleByBuiltinUnicodeScalarLiteral"},
        {"integerLiteral", "Swift.ExpressibleByIntegerLiteral"}, {"floatLiteral", "Swift.ExpressibleByFloatLiteral"},
        {"booleanLiteral", "Swift.ExpressibleByBooleanLiteral"}, {"stringLiteral", "Swift.ExpressibleByStringLiteral"},
        {"extendedGraphemeClusterLiteral", "Swift.ExpressibleByExtendedGraphemeClusterLiteral"},
        {"unicodeScalarLiteral", "Swift.ExpressibleByUnicodeScalarLiteral"}, {"nilLiteral", "Swift.ExpressibleByNilLiteral"},
        {"arrayLiteral", "Swift.ExpressibleByArrayLiteral"}, {"dictionaryLiteral", "Swift.ExpressibleByDictionaryLiteral"},
    };
    for (size_t i = 0; i < sizeof rows / sizeof *rows; i++)
        if (sv_eq_cstr(label, rows[i][0])) return rows[i][1];
    return NULL;
}

/* conf=, init= and, for a literal with one value, raw=. */
static void put_literal_init(Body *b, const J *init, const Node *type, bool with_raw) {
    const Mangled *m = type_text(&b->tool->names, str(init, "type_usr"));
    const Node *label = m && m->labels && m->labels->kid_count ? m->labels->kids[0] : NULL;
    const char *proto = label ? literal_protocol(label->text) : NULL;
    if (!proto || !type) { refuse(b, "a literal whose protocol is not known"); return; }
    Ref r = resolve(b, NULL, init);
    put_conf_text(b, "conf", type, proto);
    put_dcl(b, "init", &r);
    put_subs(b, &r);
    if (!with_raw) return;
    const Node *f = substitute(&b->tool->names, r.type, &r.subs);
    const Node *raw = f && f->kind == N_FUNC ? f->kids[0] : NULL;       /* of a string the first of the pieces */
    if (raw && raw->kind == N_TUPLE && raw->kid_count) raw = raw->kids[0]->kids[0];
    if (!raw || raw->kind == N_ASSOC) refuse(b, "a literal whose value has an unknown type");
    put_quoted_type(b, "raw", raw);
}

static void literal(Body *b, J *e, const char *name, StrView text) {
    const J *init = get(e, "initializer");
    if (!init) init = get(e, "builtin_initializer");
    const Node *type = value_type(b, e);
    open_as(b, name, type, false, e->note);
    put_string(b, "text", text);
    if (flag(e, "negative")) one_text(b->out, " negative");
    if (init) put_literal_init(b, init, type, true);
    else if (!type || type->kind != N_BUILTIN) refuse(b, "a literal without an init");
    close(b);
}

static void number_literal(Body *b, J *e) {
    StrView s = str(e, "value");
    char *digits = one_alloc(b->tool->arena, s.len + 1);
    uint32_t n = 0;
    for (uint32_t i = 0; i < s.len; i++)
        if (s.ptr[i] != '_') digits[n++] = s.ptr[i];
    literal(b, e, is(e, "integer_literal_expr") ? "int" : "float", sv_make(digits, n));
}

static void bool_literal(Body *b, J *e) { literal(b, e, "bool", sv_from_cstr(flag(e, "value") ? "true" : "false")); }
static void string_literal(Body *b, J *e) { literal(b, e, "string", str(e, "value")); }

static const char *function_name(const Body *b) {
    const Decl *d = b->decl;
    if (!d) return b->tool->module;
    OneText o = new_text(b->tool);
    one_text_sv(&o, name_of(d->of ? d->of : d->json));
    const char *paren = !d->of ? strrchr(d->path, '(') : NULL;
    if (paren) one_text(&o, "%s", paren);
    return o.items;
}

static void magic_literal(Body *b, J *e) {
    StrView kind = str(e, "kind");
    bool line = sv_eq_cstr(kind, "#line"), column = sv_eq_cstr(kind, "#column");
    if (!e->note || !e->note->line) { refuse(b, "a literal like #line without a place"); return; }
    if (line || column) {
        literal(b, e, "int", sv_from_cstr(one_printf(b->tool->arena, "%u", line ? e->note->line : e->note->col)));
    } else if (sv_eq_cstr(kind, "#fileID")) {
        literal(b, e, "string", sv_from_cstr(one_printf(b->tool->arena, "%s/%s", b->tool->module, b->file->name)));
    } else if (sv_eq_cstr(kind, "#function")) {
        literal(b, e, "string", sv_from_cstr(function_name(b)));
    } else {
        refuse_kind(b, "a literal", kind);
    }
}

static void nil_literal(Body *b, J *e) {
    const Node *type = value_type(b, e);
    const J *init = get(e, "initializer");
    open_as(b, "nil", type, false, e->note);
    if (init) put_literal_init(b, init, type, false);
    else if (!is_optional(type)) refuse(b, "nil without an init");
    close(b);
}

static bool is_std(const Node *t, const char *name) {
    return t && t->kind == N_BOUND && t->kids[0]->kind == N_STRUCT && sv_eq_cstr(module_of(t)->text, "Swift") &&
           sv_eq_cstr(t->kids[0]->kids[1]->text, name);
}

static void list_literal(Body *b, J *e) {
    bool dict = is(e, "dictionary_expr");
    const Node *type = value_type(b, e);
    const J *init = get(e, "initializer");
    open_as(b, dict ? "dict" : "array", type, false, e->note);
    if (!is_std(type, dict ? "Dictionary" : "Array")) {
        if (init) put_literal_init(b, init, type, false);
        else refuse(b, "a collection literal without an init");
    }
    for (J *x = items(e, "elements"); x; x = x->next) {
        if (!dict) { child(b, x); continue; }
        J *pair = without_parens(x);
        if (!is(pair, "tuple_expr")) { refuse(b, "a dictionary literal without pairs"); break; }
        for (J *k = items(pair, "elements"); k; k = k->next) child(b, k);
    }
    close(b);
}

static void brace(Body *b, J *elements);
static void new_line(Body *b) { one_text(b->out, "\n%*s", (int)(b->indent * 2), ""); }

static void int_argument(Body *b, uint32_t value) {
    one_text(b->out, " (int ty=\"Swift.Int\" text=\"%u\" conf=\"Swift.Int: Swift._ExpressibleByBuiltinIntegerLiteral\""
                     " init=@\"Swift.Int.init(_builtinIntegerLiteral:)\"#\"(Builtin.IntLiteral) -> Swift.Int\""
                     " raw=\"Builtin.IntLiteral\")", value);
}

/* The init for strings, called with a block that fills a buffer: what the compiler does without saying it in the tree. */
static void interpolation(Body *b, J *e) {
    J *tap = get(e, "appending_expr");
    const Node *type = value_type(b, e), *buffer = value_type(b, tap);
    Names *names = &b->tool->names;
    if (!type || !buffer || !is(tap, "tap_expr")) { refuse(b, "a string interpolation without its parts"); return; }
    Ref result = resolve(b, NULL, get(e, "result_init")), make = resolve(b, NULL, get(e, "builder_init"));
    open_as(b, "call", type, false, e->note);
    put_dcl(b, "ref", &result);
    put_subs(b, &result);
    one_text(b->out, " allocating base=");
    open_as(b, "type", node1(names, N_META, type), false, NULL);
    close(b);
    const Node *kids[2] = {buffer, type};
    put_quoted_type(b, "func", node_make(names, N_FUNC, sv_empty(), 0, kids, 2));
    one_text(b->out, " ");
    open_as(b, "stmt", buffer, false, NULL);
    one_text(b->out, " (do do={");
    uint32_t scope = open_scope(b);
    b->indent++;
    new_line(b);
    StrView name = str(get(tap, "var"), "base_name");
    Local *v = declare(b, name, buffer);
    one_text(b->out, "(let_var pat=");
    open_as(b, "var", buffer, false, NULL);
    one_text(b->out, " var @\"%s\") init=", v->text);
    open_as(b, "call", buffer, false, NULL);
    put_dcl(b, "ref", &make);
    put_subs(b, &make);
    one_text(b->out, " allocating base=");
    open_as(b, "type", node1(names, N_META, buffer), false, NULL);
    close(b);
    put_quoted_type(b, "func", make.type);
    int_argument(b, needed_number(b, e, "literal_capacity"));
    int_argument(b, needed_number(b, e, "interpolation_count"));
    one_text(b->out, "))");
    brace(b, items(get(tap, "body"), "elements"));
    new_line(b);
    one_text(b->out, "(yield_value ");
    open_as(b, "load", buffer, false, NULL);
    one_text(b->out, " ");
    open_as(b, "var", buffer, true, NULL);
    one_text(b->out, " ref=@\"%s\")))", v->text);
    b->indent--;
    new_line(b);
    one_text(b->out, "}");
    close_scope(b, scope);
    one_text(b->out, ")))");
}

/* ---- Conversions ---- */

static void open_convert(Body *b, J *e, const Node *type, const char *how) {
    open_as(b, "convert", type, false, e->note);
    one_text(b->out, " how=%s", how);
    if (b->is_explicit) one_text(b->out, " explicit");
    b->is_explicit = false;
}

static void convert(Body *b, J *e, const char *how) {
    open_convert(b, e, value_type(b, e), how);
    child(b, get(e, "sub_expr"));
    close(b);
}

/* One conformance for each protocol of `to`, in its order. */
static void put_confs(Body *b, const Node *from, const Node *to) {
    if (!from || !to || to->kind != N_EXIST) return;
    bool first = true;
    for (uint32_t i = 0; i < to->kid_count; i++) {
        if (to->kids[i]->kind != N_PROTOCOL) continue;
        if (first) one_text(b->out, " confs={");
        first = false;
        put_conf_text(b, NULL, from, path_text(b->tool, to->kids[i]));
    }
    if (!first) one_text(b->out, " }");
}

static void erasure(Body *b, J *e) {
    const Node *type = value_type(b, e), *from = value_type(b, get(e, "sub_expr"));
    if (!type || !from) { refuse(b, "a type that the tool cannot read"); return; }
    if (from == type) { expr(b, get(e, "sub_expr")); return; }
    bool exist = from->kind == N_EXIST;
    open_convert(b, e, type, exist ? "exist_to_exist" : "erase");
    if (!exist) put_confs(b, from, type);
    child(b, get(e, "sub_expr"));
    close(b);
}

static void metatype_conversion(Body *b, J *e) {
    const Node *type = value_type(b, e), *from = value_type(b, get(e, "sub_expr"));
    if (!type || !from) { refuse(b, "a type that the tool cannot read"); return; }
    if (from == type) { expr(b, get(e, "sub_expr")); return; }
    const Node *inner = type->kind == N_META ? type->kids[0] : NULL;
    bool to_exist = inner && inner->kind == N_EXIST, from_exist = from->kind == N_META && from->kids[0]->kind == N_EXIST;
    const char *how = !inner ? "meta_to_object" : !to_exist ? "upcast_meta" : from_exist ? "exist_to_exist" : "erase_meta";
    open_convert(b, e, type, how);
    if (to_exist && !from_exist && from->kind == N_META) put_confs(b, from->kids[0], inner);
    child(b, get(e, "sub_expr"));
    close(b);
}

static void hashable_erasure(Body *b, J *e) {
    const Node *from = value_type(b, get(e, "sub_expr"));
    open_convert(b, e, value_type(b, e), "hashable");
    if (from) {
        one_text(b->out, " confs={");
        put_conf_text(b, NULL, from, "Swift.Hashable");
        one_text(b->out, " }");
    }
    child(b, get(e, "sub_expr"));
    close(b);
}

static void function_conversion(Body *b, J *e) {
    J *sub = get(e, "sub_expr");
    if (value_type(b, e) == value_type(b, sub)) expr(b, sub);
    else convert(b, e, "func");
}

static Opaque *bind_opaque(Body *b, const J *opaque, const Node *type, uint32_t hole) {
    Opaque *o = ONE_NEW(b->tool->arena, Opaque);
    o->type = type;
    o->hole = hole;
    if (!str(opaque, "identity").len) refuse(b, "an opaque value without a number");
    *map_at(&b->opaques, str(opaque, "identity")) = o;
    return o;
}

static const J *opaque_below(const J *e) {
    while (e && !is(e, "opaque_value_expr")) e = get(e, "sub_expr") ? get(e, "sub_expr") : get(e, "existential_value");
    return e;
}

/* A generic argument of the type of a collection: 0 for the elements or keys, 1 for the values. */
static const Node *collection_arg(const Node *type, uint32_t i) {
    const Node *args = type && type->kid_count > 1 ? type->kids[1] : NULL;
    return args && i < args->kid_count ? args->kids[i] : NULL;
}

static void put_inner(Body *b, J *inner, const Node *element, const char *hole_key, const char *key) {
    const J *opaque = opaque_below(inner);
    if (!opaque) { refuse(b, "a collection conversion without its element"); return; }
    if (element != value_type(b, opaque)) refuse(b, "a collection conversion whose element has another type than the collection");
    uint32_t hole = new_hole(b);
    bind_opaque(b, opaque, value_type(b, opaque), hole);
    one_text(b->out, " %s=%u %s=", hole_key, hole, key);
    expr(b, inner);
}

static void collection_upcast(Body *b, J *e) {
    J *key = get(e, "key_conversion"), *value = get(e, "value_conversion");
    open_convert(b, e, value_type(b, e), "collection");
    const Node *from = value_type(b, get(e, "sub_expr"));
    if (key) put_inner(b, key, collection_arg(from, 0), "hole", "inner");
    if (value) put_inner(b, value, collection_arg(from, key ? 1 : 0), key ? "hole2" : "hole", key ? "inner2" : "inner");
    child(b, get(e, "sub_expr"));
    close(b);
}

static void tuple_conversion(Body *b, J *e) {
    J *result = get(e, "result_expr"), *sub = get(e, "sub_expr");
    const Node *from = value_type(b, sub);
    uint32_t hole = new_hole(b), i = 0;
    if (!from || from->kind != N_TUPLE || !is(result, "tuple_expr")) { refuse(b, "a tuple conversion of unknown shape"); return; }
    for (const J *o = items(e, "destructured"); o; o = o->next, i++) {
        if (i >= from->kid_count) { refuse(b, "a tuple conversion of unknown shape"); return; }
        Opaque *part = bind_opaque(b, o, from->kids[i]->kids[0], hole);
        part->elem = i + 1;
        part->whole = from;
    }
    open_convert(b, e, value_type(b, e), "tuple");
    one_text(b->out, " hole=%u elems={", hole);
    for (J *x = items(result, "elements"); x; x = x->next) child(b, x);
    one_text(b->out, " }");
    child(b, sub);
    close(b);
}

static void opaque_value(Body *b, J *e) {
    const Opaque *o = map_get(&b->opaques, str(e, "identity"));
    if (!o) { refuse(b, "an opaque value from nowhere"); return; }
    if (o->value) { expr(b, o->value); return; }
    if (!o->elem) { put_hole_ref(b, e, o->type, is_place(e), o->hole); return; }
    open_as(b, "elem", o->type, false, e->note);
    one_text(b->out, " index=%u ", o->elem - 1);
    put_hole_ref(b, e, o->whole, false, o->hole);
    close(b);
}

static const Node *opened_type(Body *b, const Node *exist, uint32_t id) {
    Names *names = &b->tool->names;
    if (exist->kind == N_META) return node1(names, N_META, opened_type(b, exist->kids[0], id));
    return node_make(names, N_OPENED, sv_empty(), id, &exist, 1);
}

static bool is_opaque(const J *e, const J *opaque) {
    return is(e, "opaque_value_expr") && sv_eq(str(e, "identity"), str(opaque, "identity"));
}

static void assign_to(Body *b, const J *e, J *dest);

/* `x.n = v` with `x: any P` assigns inside of the OPEN: `write` is the assignment, or NULL. */
static void open_around(Body *b, J *e, const J *write) {
    J *value = get(e, "existential_value"), *body = get(e, "sub_expr");
    const J *opaque = get(e, "opaque_value");
    const Node *from = value_type(b, value), *type = value_type(b, e);
    if (!from || !type) { refuse(b, "a type that the tool cannot read"); return; }
    if ((is(body, "erasure_expr") || is(body, "metatype_conversion_expr")) && is_opaque(get(body, "sub_expr"), opaque)) {
        if (from == type) { expr(b, value); return; }
        open_convert(b, e, type, "exist_to_exist");
        child(b, value);
        close(b);
        return;
    }
    uint32_t hole = new_hole(b), id = ++b->opened;
    if (!write && is_place(e)) refuse(b, "an existential opened as a place, outside of an assignment");
    open_as(b, "open", write ? empty_tuple(&b->tool->names) : type, false, e->note);
    one_text(b->out, " hole=%u opened=%u value=", hole, id);
    expr(b, value);
    const Node *opened = opened_type(b, from, id);
    const Node *exist = from->kind == N_META ? from->kids[0] : from, *one = opened->kind == N_META ? opened->kids[0] : opened;
    for (uint32_t i = 0; i < exist->kid_count; i++)
        if (exist->kids[i]->kind == N_PROTOCOL) *ONE_PUSH(b->tool->arena, &b->reqs) = (Req){one, exist->kids[i]};
    bind_opaque(b, opaque, opened, hole);
    one_text(b->out, " body=");
    if (write) assign_to(b, write, without_parens(body));
    else expr(b, body);
    *map_at(&b->opaques, str(opaque, "identity")) = NULL;
    close(b);
}

static void open_existential(Body *b, J *e) { open_around(b, e, NULL); }

static void coercion(Body *b, J *e) {
    J *sub = without_parens(get(e, "sub_expr"));
    static const char *const kinds[] = {"derived_to_base_expr", "erasure_expr", "function_conversion_expr", "inject_into_optional",
        "collection_upcast_expr", "bridge_to_objc_expr", "bridge_from_objc_expr", "any_hashable_erasure_expr", "destructure_tuple_expr"};
    for (size_t i = 0; i < sizeof kinds / sizeof *kinds; i++)
        if (is(sub, kinds[i])) b->is_explicit = true;
    expr(b, sub);
    b->is_explicit = false;
}

/* ---- Other expressions ---- */

static void wrapper(Body *b, J *e, const char *name) {
    open_as(b, name, value_type(b, e), is_place(e), e->note);
    child(b, get(e, "sub_expr"));
    close(b);
}

static void await_expr(Body *b, J *e) {
    b->awaits++;
    wrapper(b, e, "await");
    b->awaits--;
}

static void force_value(Body *b, J *e) {
    if (!flag(e, "implicit_iuo_unwrap")) { wrapper(b, e, "force"); return; }
    open_as(b, "convert", value_type(b, e), is_place(e), e->note);
    one_text(b->out, " how=iuo");
    child(b, get(e, "sub_expr"));
    close(b);
}

/* `x?` or `x!`. Of a weak variable it is a value: what stands behind is an object and needs no place. */
static void unwrap(Body *b, J *e, const char *name) {
    J *sub = without_parens(get(e, "sub_expr"));
    if (!is_place(e) || !ref_storage(b, sub)) { wrapper(b, e, name); return; }
    open_as(b, name, value_type(b, e), false, e->note);
    one_text(b->out, " ");
    load(b, sub, sub, true);
    close(b);
}

static void bind_optional(Body *b, J *e) {
    if (needed_number(b, e, "depth")) refuse(b, "a `?` that ends an outer chain");
    unwrap(b, e, "opt_bind");
}

static void type_node(Body *b, J *e) {
    open_as(b, "type", value_type(b, e), false, e->note);
    close(b);
}

static void type_of_node(Body *b, J *e) {
    open_as(b, "type_of", value_type(b, e), false, e->note);
    child(b, get(e, "base"));
    close(b);
}

static void super_ref(Body *b, J *e) {
    const Local *self = find_local(b, sv_from_cstr("self"));
    if (!self) { refuse(b, "super without self"); return; }
    open_convert(b, e, value_type(b, e), "upcast");
    one_text(b->out, " ");
    open_as(b, "var", self->type, false, e->note);
    one_text(b->out, " ref=@\"%s\"))", self->text);
}

static void cast(Body *b, J *e) {
    const Node *to = type_of(b->tool, str(e, "written_type")), *from = value_type(b, get(e, "sub_expr"));
    if (from && to && (from->has | to->has) & HAS_FOREIGN) refuse(b, "a cast with an Objective-C type: whether it bridges is not said");
    open_as(b, is(e, "is_subtype_expr") ? "is" : is(e, "conditional_checked_cast_expr") ? "as_opt" : "as_force", value_type(b, e),
            false, e->note);
    put_quoted_type(b, "to", to);
    child(b, get(e, "sub_expr"));
    close(b);
}

static void ternary(Body *b, J *e) {
    open_as(b, "ternary", value_type(b, e), false, e->note);
    child(b, get(e, "cond_expr"));
    child(b, get(e, "then_expr"));
    child(b, get(e, "else_expr"));
    close(b);
}

static void tuple_node(Body *b, J *e) {
    if (is_place(e)) refuse(b, "an assignment to several places at once");
    open_as(b, "tuple", value_type(b, e), false, e->note);
    for (J *x = items(e, "elements"); x; x = x->next) child(b, x);
    close(b);
}

static void tuple_element(Body *b, J *e) {
    open_as(b, "elem", value_type(b, e), is_place(e), e->note);
    one_text(b->out, " index=%u", needed_number(b, e, "field #"));
    child(b, get(e, "base"));
    close(b);
}

static void assign_to(Body *b, const J *e, J *dest) {
    if (is(dest, "open_existential_expr")) { open_around(b, dest, e); return; }
    if (is(dest, "tuple_expr")) refuse(b, "an assignment to several places at once");
    bool discards = is(dest, "discard_assignment_expr");
    open_as(b, discards ? "discard" : "assign", empty_tuple(&b->tool->names), false, e->note);
    const Node *ref = discards ? NULL : ref_storage(b, dest);
    b->in_ref = ref != NULL;
    if (!discards) child_place(b, dest);
    one_text(b->out, " ");
    if (ref) open_strong(b, e, ref);
    expr(b, get(e, "src"));
    if (ref) close(b);
    close(b);
}

static void assign(Body *b, J *e) { assign_to(b, e, without_parens(get(e, "dest"))); }

static void inout_node(Body *b, J *e) {
    J *sub = without_parens(get(e, "sub_expr"));
    open_as(b, "inout", value_type(b, sub), false, e->note);
    child_place(b, sub);
    close(b);
}

static void keypath_application(Body *b, J *e) {
    open_as(b, "apply_keypath", value_type(b, e), is_place(e), e->note);
    child(b, get(e, "base"));
    child(b, get(e, "keypath"));
    close(b);
}

static void isolation_node(Body *b, J *e) {
    open_as(b, "current_iso", value_type(b, e), false, e->note);
    close(b);
}

static void selector(Body *b, J *e) {
    Ref r = resolve(b, NULL, get(e, "decl"));
    if (!sv_eq_cstr(str(e, "kind"), "method") || !r.path) { refuse(b, "a selector of a property"); return; }
    open_as(b, "selector", value_type(b, e), false, e->note);
    put_dcl(b, "ref", &r);
    put_subs(b, &r);
    close(b);
}

/* self.init and super.init: the call fills `self` and has no value of its own. */
static void delegation(Body *b, J *e) {
    static const char *const names[][2] = {{"try_expr", "try"}, {"force_try_expr", "try_force"}, {"await_expr", "await"},
                                           {"force_value_expr", "force"}};
    J *sub = without_parens(get(e, "sub_expr"));
    uint32_t opened = 0;
    while (sub && !is(sub, "call_expr")) {
        const char *name = NULL;
        for (size_t i = 0; i < sizeof names / sizeof *names; i++)
            if (is(sub, names[i][0])) name = names[i][1];
        if (name) {
            open_as(b, name, empty_tuple(&b->tool->names), false, sub->note);
            one_text(b->out, " ");
            opened++;
            if (is(sub, "await_expr")) b->awaits++;
        } else if (!is(sub, "covariant_return_conversion_expr")) {
            refuse_kind(b, "a delegating init below", sub->text);
        }
        sub = without_parens(get(sub, "sub_expr"));
    }
    if (sub && is_optional(result_type(callee_of(b, get(sub, "fn")).type)) && opened) refuse(b, "a delegating init that may fail below `try`");
    expr(b, sub);
    while (opened--) close(b);
}

static void covariant_result(Body *b, J *e) {
    J *sub = without_parens(get(e, "sub_expr"));
    if (is(sub, "call_expr")) b->result_as = value_type(b, e);
    else refuse(b, "a conversion to dynamic Self that is no call");
    expr(b, sub);
}

/* ---- Key paths ---- */

static bool is_stored_part(Body *b, const Ref *r) {
    if (!r->own) {
        if (r->node || r->is_objc) refuse(b, "a key path to a library property: whether it is stored is not said");
        return true;
    }
    const J *j = r->own->json;
    if (!sv_eq_cstr(str(j, "readImpl"), "stored")) return false;
    StrView write = str(j, "writeImpl");
    if (write.len && !sv_eq_cstr(write, "stored")) return false;
    return r->owner != OWN_CLASS || r->is_final || flag(j, "let");
}

static void keypath_of(Body *b, J *e, const Node *type) {
    if (!type || type->kind != N_BOUND || type->kid_count != 2 || type->kids[1]->kid_count != 2 || flag(e, "objc")) {
        refuse(b, "a key path without root and value");
        return;
    }
    open_as(b, "keypath", type, false, e->note);
    put_quoted_type(b, "root", type->kids[1]->kids[0]);
    put_quoted_type(b, "value", type->kids[1]->kids[1]);
    for (J *c = items(e, "components"); c; c = c->next) {
        if (is(c, "identity")) continue;
        const Node *part = type_of(b->tool, str(c, "type"));
        const char *name = is(c, "optional_chain") ? "chain" : is(c, "optional_wrap") ? "wrap" : is(c, "optional_force") ? "force" : NULL;
        if (!name && !is(c, "member")) { refuse_kind(b, "a key path part", c->text); break; }
        Ref r = {0};
        if (!name) {
            r = resolve(b, NULL, get(c, "decl"));
            name = is_stored_part(b, &r) ? "stored" : "computed";
        }
        one_text(b->out, " (%s", name);
        put_quoted_type(b, "ty", part);
        if (is(c, "member")) {
            put_dcl(b, "ref", &r);
            put_subs(b, &r);
            put_via(b, &r, sv_eq_cstr(sv_from_cstr(name), "stored") ? VIA_DIRECT : via_of(b, &r, false, false));
        }
        one_text(b->out, ")");
    }
    close(b);
}

static void keypath(Body *b, J *e) {
    const Node *type = value_type(b, e);
    if (type && type->kind == N_EXIST) {
        /* The type of the literal is `any KeyPath<A, B> & Sendable`: the object itself, then its conversion. */
        const Node *cls = NULL;
        for (uint32_t i = 0; i < type->kid_count; i++)
            if (type->kids[i]->kind == N_BOUND) cls = type->kids[i];
        open_convert(b, e, type, "erase");
        put_confs(b, cls, type);
        one_text(b->out, " ");
        keypath_of(b, e, cls);
        close(b);
        return;
    }
    keypath_of(b, e, type);
}

/* ---- Patterns ---- */

/* The declaration of a variable that a binding makes stands behind the binding. */
static const J *declared_var(const Body *b, StrView name) {
    for (const J *s = b->siblings; s && (is(s, "var_decl") || is(s, "pattern_binding_decl")); s = s->next)
        if (is(s, "var_decl") && sv_eq(name_of(s), name)) return s;
    return NULL;
}

static const struct { NodeKind kind; const char *word; } ref_words[] = {{N_WEAK, "weak"}, {N_UNOWNED, "unowned"}, {N_UNMANAGED, "unmanaged"}};
enum { REF_WORDS = sizeof ref_words / sizeof *ref_words };

static void put_ref_kind(Body *b, const Node *held, Local *v) {
    for (uint32_t i = 0; i < REF_WORDS; i++) {
        if (held->kind != ref_words[i].kind || !v->type) continue;
        one_text(b->out, " ref=%s", ref_words[i].word);
        v->ref = node1(&b->tool->names, held->kind, v->type);
    }
}

/* Where a variable is declared, in the words of the text dump. Empty if the source has no such name there. */
static StrView written_at(Body *b, const J *var, StrView name) {
    const Source *file = b->file;
    uint32_t at = start_of(var);
    if (flag(var, "implicit") || !name.len || at >= file->text.len || name.len > file->text.len - at) return sv_empty();
    if (memcmp(file->text.ptr + at, name.ptr, name.len) != 0) return sv_empty();
    const Place p = place_of(file, at);
    return sv_from_cstr(one_printf(b->tool->arena, "%s:%u:%u", file->name, p.line, p.col));
}

static void var_pattern(Body *b, const J *p) {
    const Node *type = type_of(b->tool, str(p, "type"));
    StrView name = name_of(p);
    const J *d = declared_var(b, name);
    const Decl *own = d ? find_decl(b->tool, str(d, "usr")) : NULL;
    const Node *held = d ? type_of(b->tool, str(d, "interface_type")) : NULL;
    if (!type) type = held;
    bool is_let = d ? flag(d, "let") : b->pattern_let;
    if (d && get(d, "accessors") && !own) refuse(b, "a local variable with accessors");
    one_text(b->out, "(var");
    put_quoted_type(b, "ty", type);
    if (own) {
        if (own->twin) refuse(b, "a name that two members share");
        one_text(b->out, " %s @\"%s\")", is_let ? "let" : "var", own->path);
        return;
    }
    Local *v = b->clause ? map_get(b->clause, name) : NULL;
    if (!v) {
        v = declare(b, name, type);
        v->is_let = is_let;
        if (d) v->at = written_at(b, d, name);
        if (b->clause) *map_at(b->clause, name) = v, v->several = true;
    }
    one_text(b->out, " %s @\"%s\"", is_let ? "let" : "var", v->text);
    if (held) put_ref_kind(b, held, v);
    one_text(b->out, ")");
}

static void pattern(Body *b, J *p);

static void open_pattern(Body *b, const char *name, const J *p) {
    const Node *as = b->tuple_as;
    b->tuple_as = NULL;
    one_text(b->out, "(%s", name);
    put_quoted_type(b, "ty", as ? as : type_of(b->tool, str(p, "type")));
}

static void put_case_subs(Body *b, J *sub, uint32_t values) {
    if (!sub) {
        if (values) refuse(b, "an enum pattern that leaves its values out");
        return;
    }
    if (is(sub, "pattern_paren") && values != 1) sub = get(sub, "sub_pattern");
    if (is(sub, "pattern_tuple") && values > 1) {
        for (J *x = items(sub, "elements"); x; x = x->next) one_text(b->out, " "), pattern(b, x);
        return;
    }
    if (values == 1 && is(sub, "pattern_tuple") && count_of(items(sub, "elements")) == 1) sub = items(sub, "elements");
    one_text(b->out, " ");
    pattern(b, sub);
}

static void case_pattern(Body *b, J *p) {
    const Node *type = type_of(b->tool, str(p, "type"));
    const J *element = get(p, "element");
    StrView name = base_name(element);
    J *sub = get(p, "sub_pattern");
    if (is_optional(type) && sv_eq_cstr(name, "some") && sub) {
        open_pattern(b, "some", p);
        one_text(b->out, " ");
        pattern(b, sub);
        close(b);
        return;
    }
    const Node *nominal = type && type->kind == N_BOUND ? type->kids[0] : type;
    if (!nominal || nominal->kind != N_ENUM) { refuse(b, "an enum pattern on another type"); return; }
    OneText path = new_text(b->tool);
    const Decl *own = NULL;
    put_path(&path, nominal);
    if (map_get(&b->tool->types, sv_from_cstr(path.items))) {
        own = map_get(&b->tool->cases, sv_from_cstr(case_key(b->tool, path.items, name)));
        if (own == &several) own = NULL, refuse(b, "one of several enum cases with one name: the dump does not say its labels");
        if (!own) refuse(b, "an enum case that the tool did not find");
    }
    if (own && own->twin) refuse(b, "a name that two members share");
    if (!own && sub) refuse(b, "a pattern for a library enum case with values: the dump does not name its labels");
    one_text(&path, ".");
    put_name(&path, name);
    open_pattern(b, "case", p);
    one_text(b->out, " ref=@\"%s\"", own ? own->path : path.items);
    put_case_subs(b, sub, own ? count_of(items(get(own->json, "params"), "params")) : 0);
    close(b);
}

static void match_pattern(Body *b, J *p) {
    J *match = get(p, "match_expr");
    const Node *type = type_of(b->tool, str(p, "type"));
    if (!match) { refuse(b, "a comparison in a derived member, which the dump does not write out"); return; }
    if (!type) type = value_type(b, get(p, "sub_expr"));
    uint32_t scope = open_scope(b), hole = new_hole(b);
    Local *v = declare(b, sv_from_cstr("$match"), type);
    v->hole = hole;
    v->several = true;
    one_text(b->out, "(expr");
    put_quoted_type(b, "ty", type);
    one_text(b->out, " hole=%u ", hole);
    expr(b, match);
    close(b);
    close_scope(b, scope);
}

static void pattern(Body *b, J *p) {
    if (is(p, "pattern_named")) { var_pattern(b, p); return; }
    if (is(p, "pattern_paren") || is(p, "pattern_typed")) { pattern(b, get(p, "sub_pattern")); return; }
    if (is(p, "pattern_binding")) {
        bool outer = b->pattern_let;
        b->pattern_let = sv_eq_cstr(str(p, "kind"), "let");
        pattern(b, get(p, "sub_pattern"));
        b->pattern_let = outer;
        return;
    }
    if (is(p, "pattern_enum_element")) { case_pattern(b, p); return; }
    if (is(p, "pattern_expr")) { match_pattern(b, p); return; }
    if (is(p, "pattern_bool")) {
        const StrView value = str(p, "value");
        if (!sv_eq_cstr(value, "true") && !sv_eq_cstr(value, "false")) refuse(b, "a pattern of an unknown Bool");
        one_text(b->out, "(bool ty=\"Swift.Bool\" %.*s)", (int)value.len, value.ptr);
        return;
    }
    bool is_tuple = is(p, "pattern_tuple"), is_cast = is(p, "pattern_is");
    const char *name = is(p, "pattern_any") ? "any" : is_tuple ? "tuple" : is(p, "pattern_optional_some") ? "some" : is_cast ? "is" : NULL;
    if (!name) { refuse_kind(b, "a pattern", p ? p->text : sv_from_cstr("that is missing")); return; }
    open_pattern(b, name, p);
    if (is_cast) {
        const Node *from = type_of(b->tool, str(p, "type")), *to = type_of(b->tool, str(p, "cast_to"));
        if (from && to && (from->has | to->has) & HAS_FOREIGN) refuse(b, "a cast with an Objective-C type: whether it bridges is not said");
        put_quoted_type(b, "to", to);
    }
    for (J *x = is_tuple ? items(p, "elements") : NULL; x; x = x->next) one_text(b->out, " "), pattern(b, x);
    if (!is_tuple && get(p, "sub_pattern")) one_text(b->out, " "), pattern(b, get(p, "sub_pattern"));
    close(b);
}

/* ---- Closures and local functions ---- */

/* The compiler counts closures and autoclosures apart, and says the number. */
static void put_params(Body *b, const J *list) {
    one_text(b->out, " params={");
    for (const J *p = items(list, "params"); p; p = p->next) {
        const Node *type = type_of(b->tool, str(p, "interface_type"));
        Local *v = declare(b, name_of(p), type);
        v->is_let = true;
        v->is_inout = flag(p, "inout");
        one_text(b->out, " (param @\"%s\"", v->text);
        put_quoted_type(b, "ty", type);
        if (v->is_inout) one_text(b->out, " own=inout");
        else if (flag(p, "borrowing")) one_text(b->out, " own=borrowing");
        else if (flag(p, "consuming")) one_text(b->out, " own=consuming");
        StrView label = str(p, "apiName");
        if (label.len) put_string(b, "label", label);
        one_text(b->out, ")");
    }
    one_text(b->out, " }");
}

static const char *capture_kind(Body *b, const Local *v, bool escapes) {
    if (v->is_inout) {
        if (escapes) refuse(b, "an inout parameter in a closure that escapes");
        return "address";
    }
    if (v->is_let) return "value";
    return escapes ? "box" : "address";
}

typedef struct Inner { StrView name; const Node *type; const char *text; const char *kind; bool is_let; } Inner;
typedef ONE_VEC(Inner) InnerVec;

static uint32_t skip_space_back(StrView s, uint32_t at) {
    while (at > 0 && strchr(" \t\r\n", s.ptr[at - 1])) at--;
    return at;
}

static StrView word_before(StrView s, uint32_t at) {
    uint32_t from = at;
    while (from > 0 && (is_lower(s.ptr[from - 1]) || is_upper(s.ptr[from - 1]) || is_digit(s.ptr[from - 1]) || s.ptr[from - 1] == '_' ||
                        (unsigned char)s.ptr[from - 1] >= 0x80)) from--;
    return sv_make(s.ptr + from, at - from);
}

/* What stands in the source before the name of an entry: `[weak x]`. The dump does not say it. */
static const char *entry_kind(Body *b, const J *binding, StrView name) {
    const StrView s = b->file->code;
    uint32_t at = start_of(binding);
    if (at == UINT32_MAX && !is_elsewhere(binding)) return "value";     /* made by the compiler, not written */
    const uint32_t tick = at < s.len && s.ptr[at] == '`';
    if (at + tick >= s.len || name.len > s.len - at - tick || memcmp(s.ptr + at + tick, name.ptr, name.len) != 0) {
        refuse(b, "a capture list that is not in the source");
        return "value";
    }
    at = skip_space_back(s, at);
    bool is_unsafe = false;
    if (at > 0 && s.ptr[at - 1] == ')') {
        at = skip_space_back(s, at - 1);
        const StrView how = word_before(s, at);
        is_unsafe = sv_eq_cstr(how, "unsafe");
        at = skip_space_back(s, at - how.len);
        at = skip_space_back(s, at ? at - 1 : 0);
    }
    const StrView word = word_before(s, at);
    if (sv_eq_cstr(word, "weak")) return "weak";
    if (sv_eq_cstr(word, "unowned")) return is_unsafe ? "unmanaged" : "unowned";
    if (word.len) refuse_kind(b, "a capture list entry with", word);
    return "value";
}

/* `[x = e]`: the value is worked out before the names inside exist. */
static void read_entries(Body *b, const J *list, InnerVec *out) {
    for (const J *binding = items(list, "captures"); binding; binding = binding->next) {
        const J *entry = items(binding, "pattern_entries");
        const J *p = get(entry, "pattern");
        J *init = get(entry, "processed_init");
        while (is(p, "pattern_typed") || is(p, "pattern_binding")) p = get(p, "sub_pattern");
        if (!is(p, "pattern_named") || !init) { refuse(b, "a capture list entry of unknown shape"); return; }
        OneText *outer = b->out, text = new_text(b->tool);
        b->out = &text;
        expr(b, init);
        b->out = outer;
        *ONE_PUSH(b->tool->arena, out) = (Inner){name_of(p), type_of(b->tool, str(p, "type")), text.items, entry_kind(b, binding, name_of(p)), true};
    }
}

typedef struct CaptureList { LocalVec vars; uint32_t mark; } CaptureList;

/* Who uses a local function needs all that it captures; `through` says that a list is that of such a function. A variable
 * can be there twice; it is shared if one of the two outlives the call. */
static void capture_all(Body *b, const J *list, CaptureList *all, bool through) {
    for (const J *c = list; c; c = c->next) {
        const J *d = get(c, "decl");
        if (str(d, "decl_usr").len) continue;           /* something of the module needs no capture */
        Local *v = find_local(b, str(d, "base_name"));
        if (!v) { refuse(b, "a capture that the tool cannot name"); continue; }
        if (v->scope_mark == all->mark && !through) continue;       /* an entry of its own list */
        if (v->capture_mark == all->mark) {
            v->escapes = v->escapes || !flag(c, "is_no_escape");
            continue;
        }
        if (through && (v->shadowed || v->scope_mark == all->mark))
            refuse(b, "a captured function that captures one of two variables with one name");
        v->capture_mark = all->mark;
        v->escapes = !flag(c, "is_no_escape");
        if (v->is_func) { capture_all(b, v->captures, all, true); continue; }
        if (v->hole) { refuse(b, "a closure that uses a value without a name"); continue; }
        *ONE_PUSH(b->tool->arena, &all->vars) = v;
    }
}

static void put_captures(Body *b, const J *list, const InnerVec *inner) {
    bool any = false;
    CaptureList all = {.mark = ++b->capture_lists};
    for (uint32_t i = 0; i < inner->count; i++) {
        const Inner *x = &inner->items[i];
        Local *v = declare(b, x->name, x->type);
        v->scope_mark = all.mark;
        v->is_let = !sv_eq_cstr(sv_from_cstr(x->kind), "weak");
        for (uint32_t k = 0; k < REF_WORDS; k++)
            if (x->type && strcmp(x->kind, ref_words[k].word) == 0) v->ref = node1(&b->tool->names, ref_words[k].kind, x->type);
        one_text(b->out, any ? " (%s inner=@\"%s\"" : " captures={ (%s inner=@\"%s\"", x->kind, v->text);
        any = true;
        put_quoted_type(b, "ty", x->type);
        one_text(b->out, " init=%s)", x->text);
    }
    capture_all(b, list, &all, false);
    for (uint32_t i = 0; i < all.vars.count; i++) {
        const Local *v = all.vars.items[i];
        one_text(b->out, any ? " (%s var=@\"%s\"" : " captures={ (%s var=@\"%s\"", capture_kind(b, v, v->escapes), v->text);
        any = true;
        put_quoted_type(b, "ty", v->type);
        one_text(b->out, ")");
    }
    if (any) one_text(b->out, " }");
}

static Iso closure_iso(Body *b, const J *e) {
    const Node *actor = type_of(b->tool, str(e, "global_actor_isolated"));
    if (get(e, "global_actor_isolated")) return actor ? (Iso){ISO_ACTOR, actor, 0} : (Iso){ISO_UNKNOWN, NULL, 0};
    if (get(e, "actor_isolated")) return (Iso){ISO_SELF, NULL, 0};
    return (Iso){ISO_NONE, NULL, 0};
}

static void statements(Body *b, J *elements) {
    one_text(b->out, " {");
    b->indent++;
    brace(b, elements);
    b->indent--;
    if (elements) new_line(b);
    else one_text(b->out, " ");
    one_text(b->out, "}");
}

static void block(Body *b, const char *key, J *body) {
    uint32_t scope = open_scope(b);
    one_text(b->out, " %s=", key);
    statements(b, items(body, "elements"));
    close_scope(b, scope);
}

/* Everything of a closure or local function behind its type. */
static void nested_body(Body *b, const J *e, const J *entries, Iso iso) {
    const J *list = items(e, "captures");
    InnerVec inner = {0};
    if (entries) read_entries(b, entries, &inner);
    uint32_t scope = open_scope(b), awaits = b->awaits;
    Iso outer = b->iso;
    Map *clause = b->clause;
    const J *siblings = b->siblings;
    b->iso = iso;
    b->awaits = 0;
    b->clause = NULL;
    b->siblings = NULL;
    put_iso(b, "iso", iso);
    put_params(b, get(e, "params"));
    put_captures(b, list, &inner);
    J *single = get(e, "single_expr_body");
    if (single) {
        one_text(b->out, " { (return ");
        expr(b, single);
        one_text(b->out, ") }");
    } else {
        statements(b, items(get(e, "body"), "elements"));
    }
    b->iso = outer;
    b->awaits = awaits;
    b->clause = clause;
    b->siblings = siblings;
    close_scope(b, scope);
}

static void closure(Body *b, J *e, const J *entries) {
    const Node *type = value_type(b, e);
    bool is_auto = is(e, "autoclosure_expr");
    if (type && type->has & HAS_OPENED) refuse(b, "a closure that uses an opened type");
    open_as(b, "closure", type, false, e->note);
    one_text(b->out, " number=%u%s", needed_number(b, e, "discriminator"), is_auto ? " auto" : "");
    nested_body(b, e, entries, closure_iso(b, e));
    close(b);
}

static void closure_node(Body *b, J *e) { closure(b, e, NULL); }

static void capture_list(Body *b, J *e) {
    J *body = get(e, "closure_body");
    if (is(body, "closure_expr") || is(body, "autoclosure_expr")) closure(b, body, e);
    else refuse(b, "a capture list without its closure");
}

static void declare_func(Body *b, const J *f) {
    Local *v = declare(b, name_of(f), type_of(b->tool, str(f, "interface_type")));
    v->is_func = true;
    v->captures = items(f, "captures");
}

static void local_func(Body *b, J *f) {
    Local *v = find_local(b, name_of(f));
    const Node *type = type_of(b->tool, str(f, "interface_type"));
    if (!v || v->type != type) { refuse(b, "two local functions with one name"); return; }
    if (get(f, "generic_signature")) refuse(b, "a generic local function: the tool cannot write its signature");
    one_text(b->out, "(func @\"%s\"", v->text);
    put_quoted_type(b, "ty", type);
    const Node *actor = actor_attr(b->tool, f);
    Iso iso = actor ? (Iso){ISO_ACTOR, actor, 0} : flag(f, "nonisolated") ? (Iso){ISO_NONE, NULL, 0} : b->iso;
    nested_body(b, f, NULL, iso);
    close(b);
}

/* ---- Statements ---- */

static bool is_loop(const J *s) { return is(s, "for_each_stmt") || is(s, "while_stmt") || is(s, "repeat_while_stmt"); }

typedef struct Target { J *stmt; StrView label; const struct Target *outer; } Target;

static StrView word_at(StrView s, uint32_t at) {
    while (at < s.len && (s.ptr[at] == ' ' || s.ptr[at] == '\t')) at++;
    if (at >= s.len) return sv_empty();
    uint32_t from = at;
    while (at < s.len && (is_lower(s.ptr[at]) || is_upper(s.ptr[at]) || s.ptr[at] == '_' || (at > from && is_digit(s.ptr[at])) ||
                          (unsigned char)s.ptr[at] >= 0x80)) at++;
    return sv_make(s.ptr + from, at - from);
}

/* `name:` at the start of a statement. */
static StrView label_of(const Body *b, const J *s) {
    const StrView code = b->file->code;
    uint32_t at = start_of(s);
    if (at >= code.len) return sv_empty();
    StrView w = word_at(code, at);
    if (!w.len) return w;
    uint32_t end = (uint32_t)(w.ptr - code.ptr) + w.len;
    while (end < code.len && strchr(" \t\r\n", code.ptr[end])) end++;
    return end < code.len && code.ptr[end] == ':' ? w : sv_empty();
}

static void find_target(Body *b, J *s, const Target *outer) {
    bool leaves = is(s, "break_stmt");
    uint32_t at = start_of(s);
    if (is_elsewhere(s)) { refuse(b, "a jump in the text of a macro: its label is not known"); return; }
    StrView label = sv_empty();
    if (at < b->file->code.len) label = word_at(b->file->code, at + (leaves ? 5 : 8));
    for (const Target *t = outer; t; t = t->outer) {
        bool fits = label.len ? sv_eq(t->label, label) : is_loop(t->stmt) || (leaves && is(t->stmt, "switch_stmt"));
        if (!fits) continue;
        s->target = t->stmt;
        t->stmt->target = t->stmt;
        return;
    }
    /* `break` behind which the next line starts with a word. */
    if (label.len) {
        for (const Target *t = outer; t; t = t->outer)
            if (is_loop(t->stmt) || (leaves && is(t->stmt, "switch_stmt"))) {
                refuse(b, "a jump whose label is unclear");
                return;
            }
    }
    refuse(b, "a jump that leads nowhere");
}

/* Jumps name their target only in the source. Found before anything is written, so that targets can be numbered. */
static void find_targets(Body *b, J *x, const Target *outer) {
    for (J *k = x ? x->first : NULL; k; k = k->next) {
        if (k->type != J_ARRAY && k->type != J_OBJECT) continue;
        if (sv_eq_cstr(k->key, "original_init") || sv_eq_cstr(k->key, "desugared_loop")) continue;
        if (is(k, "break_stmt") || is(k, "continue_stmt")) { find_target(b, k, outer); continue; }
        bool barrier = is(k, "closure_expr") || is(k, "autoclosure_expr") || is(k, "func_decl") || is_type_decl(k);
        bool is_target = is_loop(k) || is(k, "switch_stmt") || is(k, "if_stmt") || is(k, "do_stmt") || is(k, "do_catch_stmt");
        if (is_target) {
            Target t = {k, label_of(b, k), outer};
            find_targets(b, k, &t);
        } else {
            find_targets(b, k, barrier ? NULL : outer);
        }
    }
}

static void put_loc(Body *b, const J *s) {
    uint32_t at = start_of(s);
    if (at >= b->file->text.len || flag(s, "implicit")) return;
    const Place p = place_of(b->file, at);
    one_text(b->out, " loc=%u:%u", p.line, p.col);
}

static void open_stmt(Body *b, const char *name, J *s) {
    one_text(b->out, "(%s", name);
    put_loc(b, s);
    if (s->target != s) return;
    s->label = ++b->labels;
    one_text(b->out, " id=%u", s->label);
}

/* The dump calls #unavailable by the same name. But the language wants `*` in #available and forbids it in #unavailable. */
static void availability(Body *b, J *c) {
    uint32_t v[3] = {0, 0, 0}, n = 0;
    StrView text = sv_empty();
    bool has_star = false;
    for (const J *x = items(c, "queries"); x; x = x->next) {
        if (sv_eq_cstr(str(x, "domain"), "iOS")) text = str(x, "version");
        if (sv_eq_cstr(str(x, "domain"), "*")) has_star = true;
    }
    for (uint32_t i = 0; i < text.len && n < 3; i++) {
        if (text.ptr[i] == '.') n++;
        else if (is_digit(text.ptr[i])) v[n] = v[n] * 10 + (uint32_t)(text.ptr[i] - '0');
    }
    if (!text.len) refuse(b, "#available without a version for this system");
    one_text(b->out, "(available ty=\"Swift.Bool\" version=\"%u.%u.%u\"%s)", v[0], v[1], v[2], has_star ? "" : " negated");
}

static void conditions(Body *b, J *list) {
    for (J *c = list; c; c = c->next) {
        one_text(b->out, " cond=");
        if (is(c, "pattern")) {
            OneText *outer = b->out, value = new_text(b->tool);
            b->out = &value;                            /* its names are not those of the pattern */
            expr(b, get(c, "initializer"));
            b->out = outer;
            one_text(b->out, "(match pat=");
            b->pattern_let = true;
            pattern(b, get(c, "pattern"));
            one_text(b->out, " %s)", value.items);
        } else if (ends_with(c->text, "_expr")) {
            expr(b, c);
        } else if (has_text(c->text, "available")) {
            availability(b, c);
        } else {
            refuse_kind(b, "a condition", c->text);
        }
    }
}

static void statement(Body *b, J *s);

static void if_stmt(Body *b, J *s) {
    uint32_t scope = open_scope(b);
    open_stmt(b, "if", s);
    conditions(b, items(s, "conditions"));
    block(b, "then", get(s, "then_stmt"));
    close_scope(b, scope);
    J *other = get(s, "else_stmt");
    if (is(other, "brace_stmt")) {
        block(b, "else", other);
    } else if (other) {
        one_text(b->out, " else={");
        b->indent++;
        new_line(b);
        statement(b, other);
        b->indent--;
        new_line(b);
        one_text(b->out, "}");
    }
    close(b);
}

static void guard_stmt(Body *b, J *s) {
    /* The names of the conditions live on behind the statement, but not inside its block. */
    OneText *outer = b->out, conds = new_text(b->tool);
    b->out = &conds;
    uint32_t scope = open_scope(b);
    conditions(b, items(s, "conditions"));
    b->out = outer;
    open_stmt(b, "guard", s);
    one_text(b->out, "%s", conds.items);
    LocalVec made = {0};
    for (uint32_t i = scope; i < b->scope.count; i++) *ONE_PUSH(b->tool->arena, &made) = b->scope.items[i];
    close_scope(b, scope);
    block(b, "else", get(s, "body"));
    for (uint32_t i = 0; i < made.count; i++) {
        void **slot = map_at(&b->locals, made.items[i]->name);
        made.items[i]->shadowed = *slot;
        *slot = made.items[i];
        *ONE_PUSH(b->tool->arena, &b->scope) = made.items[i];
    }
    close(b);
}

static void while_stmt(Body *b, J *s) {
    uint32_t scope = open_scope(b);
    open_stmt(b, "while", s);
    conditions(b, items(s, "conditions"));
    block(b, "do", get(s, "body"));
    close_scope(b, scope);
    close(b);
}

static void repeat_stmt(Body *b, J *s) {
    open_stmt(b, "repeat", s);
    one_text(b->out, " cond=");
    expr(b, get(s, "cond"));
    block(b, "do", get(s, "body"));
    close(b);
}

static J *opaque_sequence(J *call) {
    J *f = without_parens(get(call, "fn"));
    J *base = is(f, "dot_syntax_call_expr") ? without_inout(get(items(get(f, "args"), "args"), "expr")) : NULL;
    while (base && !is(base, "opaque_value_expr"))
        base = is(base, "load_expr") || is(base, "derived_to_base_expr") ? without_inout(get(base, "sub_expr")) : NULL;
    return base;
}

static bool is_loop_element(const J *e) {
    return is(e, "declref_expr") && sv_eq_cstr(str(get(e, "decl"), "base_name"), "$element");
}

/* `for (i, x) in list.enumerated()`: the tuple is taken apart and put together with nothing changed but its labels. */
static bool only_drops_labels(const J *e) {
    if (!is(e, "destructure_tuple_expr") || !is_loop_element(get(e, "sub_expr"))) return false;
    const J *part = items(e, "destructured"), *x = items(get(e, "result_expr"), "elements");
    for (; part && x; part = part->next, x = x->next)
        if (!is_opaque(x, part)) return false;
    return !part && !x;
}

/* The loop that the compiler made of `for`: an iterator, and a `while let` around its `next`. */
static void for_stmt(Body *b, J *s) {
    J *binding = items(get(s, "desugared_loop"), "elements"), *loop = binding;
    while (loop && !is(loop, "while_stmt")) loop = loop->next;
    J *entry = items(binding, "pattern_entries"), *make = get(entry, "processed_init");
    J *cond = items(loop, "conditions"), *next = get(cond, "initializer");
    J *first = items(items(get(loop, "body"), "elements"), "pattern_entries");
    J *element = without_parens(get(first, "processed_init"));
    const J *p = get(entry, "pattern");
    while (is(p, "pattern_typed") || is(p, "pattern_binding")) p = get(p, "sub_pattern");
    J *call = without_parens(make);
    while (is(call, "await_expr") || is(call, "try_expr")) call = without_parens(get(call, "sub_expr"));
    J *sequence = opaque_sequence(call);
    if (!make || !next || !sequence || !is(p, "pattern_named")) { refuse(b, "a loop of unknown shape"); return; }
    const Node *labelled = only_drops_labels(element) ? value_type(b, get(element, "sub_expr")) : NULL;
    if (element && !labelled && !is_loop_element(element)) {
        refuse(b, "a loop that converts its elements");
        return;
    }
    bind_opaque(b, sequence, value_type(b, get(s, "parsed_sequence")), 0)->value = get(s, "parsed_sequence");
    OneText *outer = b->out, iterator = new_text(b->tool);
    b->out = &iterator;
    expr(b, make);
    b->out = outer;
    uint32_t scope = open_scope(b), hole = new_hole(b);
    const Node *type = value_type(b, make);
    const Node *nominal = type && type->kind == N_BOUND ? type->kids[0] : type;
    J *inner = without_parens(next);
    while (is(inner, "await_expr") || is(inner, "try_expr") || is(inner, "open_existential_expr")) inner = without_parens(get(inner, "sub_expr"));
    const Node *next_type = is(inner, "call_expr") ? callee_of(b, get(inner, "fn")).type : NULL;
    bool waits = next_type && next_type->kind == N_FUNC && next_type->num & F_ASYNC;
    open_stmt(b, "for_in", s);
    if (waits) one_text(b->out, " async");
    uint32_t hidden = open_scope(b);
    Local *it = declare(b, name_of(p), type);
    it->hole = hole;
    it->several = true;
    it->hole_is_place = !(nominal && nominal->kind == N_CLASS);
    OneText step = new_text(b->tool);
    b->out = &step;
    b->awaits += waits;
    expr(b, next);
    b->awaits -= waits;
    b->out = outer;
    close_scope(b, hidden);
    one_text(b->out, " pat=");
    b->pattern_let = true;
    b->tuple_as = labelled;
    pattern(b, get(s, "pattern"));
    b->tuple_as = NULL;
    one_text(b->out, " iterator=%s hole=%u next=%s", iterator.items, hole, step.items);
    if (get(s, "where")) one_text(b->out, " where="), expr(b, get(s, "where"));
    block(b, "do", get(s, "body"));
    close_scope(b, scope);
    close(b);
}

static bool always_matches(const J *p) {
    while (is(p, "pattern_binding") || is(p, "pattern_paren") || is(p, "pattern_typed")) p = get(p, "sub_pattern");
    return is(p, "pattern_any") || is(p, "pattern_named");
}

static void clause(Body *b, J *c) {
    Map vars = {b->tool->arena, NULL, 0, 0};
    uint32_t scope = open_scope(b);
    new_line(b);
    one_text(b->out, "(clause");
    put_loc(b, c);
    J *labels = items(c, "case_label_items");
    if (flag(labels, "default")) one_text(b->out, " default");
    if (has_attr(c, "unknown_attr") || flag(c, "unknown")) one_text(b->out, " unknown");
    b->clause = labels && labels->next ? &vars : NULL;
    for (J *l = labels; l; l = l->next) {
        if (flag(l, "default")) continue;
        one_text(b->out, " pat=");
        b->pattern_let = true;
        pattern(b, get(l, "pattern"));
        if (get(l, "where_expr")) one_text(b->out, " where="), expr(b, get(l, "where_expr"));
    }
    b->clause = NULL;
    block(b, "do", get(c, "body"));
    close_scope(b, scope);
    close(b);
}

static void clauses(Body *b, J *list) {
    b->indent++;
    for (J *c = list; c; c = c->next) clause(b, c);
    b->indent--;
}

/* `fallthrough` names no clause; it is always the next one. */
static void mark_fallthrough(J *x, uint32_t to) {
    for (J *k = x ? x->first : NULL; k; k = k->next) {
        if (k->type != J_ARRAY && k->type != J_OBJECT) continue;
        if (is(k, "fallthrough_stmt")) k->label = to;
        else if (!is(k, "switch_stmt") && !is(k, "closure_expr") && !is(k, "func_decl")) mark_fallthrough(k, to);
    }
}

static void switch_stmt(Body *b, J *s) {
    uint32_t i = 1;
    open_stmt(b, "switch", s);
    one_text(b->out, " subject=");
    expr(b, get(s, "subject_expr"));
    for (J *c = items(s, "cases"); c; c = c->next, i++) mark_fallthrough(get(c, "body"), i);
    clauses(b, items(s, "cases"));
    close(b);
}

static void do_stmt(Body *b, J *s) {
    J *catches = items(s, "catch_stmts"), *last = catches;
    open_stmt(b, "do", s);
    if (catches) {
        const J *p = get(items(catches, "case_label_items"), "pattern");
        while (is(p, "pattern_binding") && !get(p, "type")) p = get(p, "sub_pattern");
        put_quoted_type(b, "thrown", type_of(b->tool, str(p, "type")));
        while (last->next) last = last->next;
        for (const J *l = items(last, "case_label_items"); l; l = l->next)
            if (!get(l, "where_expr") && always_matches(get(l, "pattern"))) { one_text(b->out, " exhaustive"); break; }
    }
    block(b, "do", get(s, "body"));
    clauses(b, catches);
    close(b);
}

static J *async_value(J *init) {
    while (is(init, "await_expr") || is(init, "try_expr") || is(init, "paren_expr")) init = get(init, "sub_expr");
    J *f = is(init, "call_expr") ? without_parens(get(init, "fn")) : NULL;
    if (is(f, "capture_list") && is(get(f, "closure_body"), "autoclosure_expr")) return f;
    return is(f, "autoclosure_expr") ? f : NULL;
}

static void binding(Body *b, J *d) {
    bool first = true;
    for (J *entry = items(d, "pattern_entries"); entry; entry = entry->next) {
        J *init = get(entry, "processed_init"), *later = async_value(init), *p = get(entry, "pattern");
        if (!init) init = get(entry, "original_init");
        OneText *outer = b->out, value = new_text(b->tool);
        b->out = &value;
        if (init) expr(b, later ? later : init);
        b->out = outer;
        if (!first) new_line(b);
        first = false;
        one_text(b->out, later ? "(async_let" : "(let_var");
        put_loc(b, d);
        one_text(b->out, " pat=");
        b->siblings = d->next ? d->next : b->outer_siblings;
        b->pattern_let = true;
        uint32_t from = b->scope.count;
        pattern(b, p);
        for (uint32_t i = from; later && i < b->scope.count; i++) b->scope.items[i]->is_async = true;
        b->siblings = NULL;
        if (init) one_text(b->out, " init=%s", value.items);
        close(b);
    }
}

static void failure(Body *b, J *s) {
    open_stmt(b, "return", s);
    one_text(b->out, " ");
    open_as(b, "nil", b->failure, false, NULL);
    if (!is_optional(b->failure)) refuse(b, "`return nil` outside of an init that may fail");
    one_text(b->out, "))");
}

static void one_value(Body *b, J *s, const char *name, J *value) {
    open_stmt(b, name, s);
    if (value) child(b, value);
    close(b);
}

static void jump(Body *b, J *s) {
    one_text(b->out, is(s, "break_stmt") ? "(break" : "(continue");
    put_loc(b, s);
    if (!s->target || !s->target->label) refuse(b, "a jump that leads nowhere");
    else one_text(b->out, " to=%u", s->target->label);
    close(b);
}

static void yield(Body *b, J *s) {
    J *value = items(s, "yields");
    if (!value || value->next) { refuse(b, "a yield of several values"); return; }
    one_value(b, s, "yield", without_inout(value));
}

static void statement(Body *b, J *s) {
    if (is(s, "return_stmt")) one_value(b, s, "return", get(s, "result"));
    else if (is(s, "if_stmt")) if_stmt(b, s);
    else if (is(s, "guard_stmt")) guard_stmt(b, s);
    else if (is(s, "for_each_stmt")) for_stmt(b, s);
    else if (is(s, "while_stmt")) while_stmt(b, s);
    else if (is(s, "repeat_while_stmt")) repeat_stmt(b, s);
    else if (is(s, "switch_stmt")) switch_stmt(b, s);
    else if (is(s, "do_stmt") || is(s, "do_catch_stmt")) do_stmt(b, s);
    else if (is(s, "throw_stmt")) one_value(b, s, "throw", get(s, "sub_expr"));
    else if (is(s, "then_stmt")) one_value(b, s, "yield_value", get(s, "result"));
    else if (is(s, "break_stmt") || is(s, "continue_stmt")) jump(b, s);
    else if (is(s, "fallthrough_stmt")) one_text(b->out, "(fallthrough to=%u)", s->label);
    else if (is(s, "fail_stmt")) failure(b, s);
    else if (is(s, "yield_stmt")) yield(b, s);
    else if (is(s, "pattern_binding_decl")) binding(b, s);
    else if (is(s, "func_decl")) local_func(b, s);
    else if (is(s, "brace_stmt")) {
        uint32_t scope = open_scope(b);
        one_text(b->out, "(block");
        statements(b, items(s, "elements"));
        close_scope(b, scope);
        close(b);
    } else if (is(s, "defer_stmt")) {
        uint32_t scope = open_scope(b);
        open_stmt(b, "defer", s);
        statements(b, items(get(get(s, "temp_decl"), "body"), "elements"));
        close_scope(b, scope);
        close(b);
    } else if (is_type_decl(s)) {
        const Decl *d = find_decl(b->tool, str(s, "usr"));
        if (!d) refuse(b, "a type declared in a function");
        else if (d->twin) refuse(b, "a type whose name another one has too");
        else one_text(b->out, "(type @\"%s\")", d->path);
    } else if (s && s->type == J_OBJECT && (ends_with(s->text, "_expr") || is(s, "inject_into_optional") || is(s, "capture_list"))) {
        one_text(b->out, "(expr ");
        expr(b, s);
        close(b);
    } else {
        refuse_kind(b, "a statement", s ? s->text : sv_from_cstr("that is missing"));
    }
}

/* Variables are declared by their bindings; functions may be used before they are written. */
static void brace(Body *b, J *elements) {
    for (const J *s = elements; s; s = s->next)
        if (is(s, "func_decl")) declare_func(b, s);
    for (J *s = elements; s && !b->why; s = s->next) {
        if (is(s, "var_decl")) {
            if (get(s, "accessors") && !find_decl(b->tool, str(s, "usr"))) refuse(b, "a local variable with accessors");
            continue;
        }
        if (is(s, "typealias_decl") || is(s, "typealias")) continue;
        new_line(b);
        statement(b, s);
    }
}

static void statement_value(Body *b, J *e) {
    open_as(b, "stmt", value_type(b, e), false, e->note);
    one_text(b->out, " ");
    b->indent++;
    statement(b, get(e, "stmt"));
    b->indent--;
    close(b);
}

/* ---- One table for all expressions ---- */

typedef void Handler(Body *b, J *e);

static void through(Body *b, J *e) { expr(b, get(e, "sub_expr")); }
static void placeholder_value(Body *b, J *e) { expr(b, get(e, "original_wrapped_value")); }
static void optional_scope(Body *b, J *e) { wrapper(b, e, "opt_scope"); }
static void try_node(Body *b, J *e) { wrapper(b, e, "try"); }
static void try_optional(Body *b, J *e) { wrapper(b, e, "try_opt"); }
static void try_forced(Body *b, J *e) { wrapper(b, e, "try_force"); }
static void consume(Body *b, J *e) { wrapper(b, e, "consume"); }
static void copy(Body *b, J *e) { wrapper(b, e, "copy"); }
static void upcast(Body *b, J *e) { convert(b, e, "upcast"); }
static void wrap(Body *b, J *e) { convert(b, e, "wrap"); }
static void to_opaque(Body *b, J *e) { convert(b, e, "to_opaque"); }
static void bridge_to(Body *b, J *e) { convert(b, e, "bridge_to_objc"); }
static void bridge_from(Body *b, J *e) { convert(b, e, "bridge_from_objc"); }
static void foreign_cast(Body *b, J *e) { convert(b, e, "cf"); }
static void inout_pointer(Body *b, J *e) { convert(b, e, "inout_to_ptr"); }
static void array_pointer(Body *b, J *e) { convert(b, e, "array_to_ptr"); }
static void string_pointer(Body *b, J *e) { convert(b, e, "string_to_ptr"); }
static void pointer_pointer(Body *b, J *e) { convert(b, e, "ptr_to_ptr"); }

static const struct { const char *kind; Handler *write; } handlers[] = {
    {"integer_literal_expr", number_literal}, {"float_literal_expr", number_literal}, {"boolean_literal_expr", bool_literal},
    {"string_literal_expr", string_literal}, {"magic_identifier_literal_expr", magic_literal}, {"nil_literal_expr", nil_literal},
    {"array_expr", list_literal}, {"dictionary_expr", list_literal}, {"interpolated_string_literal_expr", interpolation},
    {"declref_expr", read_expr}, {"member_ref_expr", read_expr}, {"subscript_expr", read_expr}, {"load_expr", load_expr},
    {"call_expr", call_node}, {"binary_expr", call_node}, {"prefix_unary_expr", call_node}, {"postfix_unary_expr", call_node},
    {"dot_syntax_call_expr", unapplied_node}, {"constructor_ref_call_expr", unapplied_node},
    {"default_argument_expr", default_arg}, {"paren_expr", through}, {"unsafe_expr", through}, {"dot_self_expr", through},
    {"lazy_initializer_expr", through}, {"property_wrapper_value_placeholder_expr", placeholder_value},
    {"coerce_expr", coercion}, {"optional_evaluation_expr", optional_scope}, {"bind_optional_expr", bind_optional},
    {"force_value_expr", force_value}, {"try_expr", try_node}, {"optional_try_expr", try_optional}, {"force_try_expr", try_forced},
    {"await_expr", await_expr}, {"consume_expr", consume}, {"copy_expr", copy}, {"type_expr", type_node},
    {"metatype_expr", type_of_node}, {"super_ref_expr", super_ref}, {"is_subtype_expr", cast},
    {"conditional_checked_cast_expr", cast}, {"forced_checked_cast_expr", cast}, {"ternary_expr", ternary}, {"tuple_expr", tuple_node},
    {"tuple_element_expr", tuple_element}, {"assign_expr", assign}, {"inout_expr", inout_node},
    {"keypath_application_expr", keypath_application}, {"keypath_expr", keypath},
    {"current_context_isolation_expr", isolation_node}, {"objc_selector_expr", selector},
    {"rebind_self_in_constructor_expr", delegation}, {"covariant_return_conversion_expr", covariant_result},
    {"closure_expr", closure_node}, {"autoclosure_expr", closure_node}, {"capture_list", capture_list},
    {"single_value_stmt_expr", statement_value}, {"opaque_value_expr", opaque_value}, {"open_existential_expr", open_existential},
    {"inject_into_optional", wrap}, {"derived_to_base_expr", upcast}, {"archetype_to_super_expr", upcast},
    {"erasure_expr", erasure}, {"metatype_conversion_expr", metatype_conversion}, {"class_metatype_to_object_expr", metatype_conversion},
    {"existential_metatype_to_object_expr", metatype_conversion}, {"any_hashable_erasure_expr", hashable_erasure},
    {"function_conversion_expr", function_conversion}, {"collection_upcast_expr", collection_upcast},
    {"destructure_tuple_expr", tuple_conversion}, {"underlying_to_opaque_expr", to_opaque}, {"bridge_to_objc_expr", bridge_to},
    {"bridge_from_objc_expr", bridge_from}, {"foreign_object_conversion_expr", foreign_cast}, {"inout_to_pointer", inout_pointer},
    {"inout_to_pointer_expr", inout_pointer}, {"array_to_pointer", array_pointer}, {"array_to_pointer_expr", array_pointer},
    {"string_to_pointer", string_pointer}, {"string_to_pointer_expr", string_pointer}, {"pointer_to_pointer", pointer_pointer},
    {"pointer_to_pointer_expr", pointer_pointer},
};

static void fill_handlers(Tool *t) {
    for (size_t i = 0; i < sizeof handlers / sizeof *handlers; i++)
        *map_at(&t->writers, sv_from_cstr(handlers[i].kind)) = (void *)(uintptr_t)(i + 1);
}

static void expr(Body *b, J *e) {
    if (b->why) return;
    if (!e) { refuse(b, "an expression that is missing"); return; }
    if (e->hole) { put_hole_ref(b, e, value_type(b, e), false, e->hole); return; }
    uintptr_t row = (uintptr_t)map_get(&b->tool->writers, e->text);
    if (row) handlers[row - 1].write(b, e);
    else refuse_kind(b, "an expression", e->text);
}

static void place(Body *b, J *e) { expr(b, without_inout(e)); }

/* ---- Bodies and files ---- */

static Body new_body(Tool *t, const Source *file, const Decl *d, OneText *out) {
    Map empty = {t->arena, NULL, 0, 0};
    Body b = {.tool = t, .file = file, .decl = d, .out = out, .indent = 0, .locals = empty, .name_counts = empty, .opaques = empty};
    if (d) b.iso = iso_of(t, d);
    if (d) b.reqs = reqs_of_decl(t, d);
    return b;
}

/* The parameters and, last, self. Their declaration says all about them, so the text only starts with their names. */
static void enter_params(Body *b, const J *f) {
    for (const J *p = items(get(f, "params"), "params"); p; p = p->next) {
        Local *v = declare(b, name_of(p), type_of(b->tool, str(p, "interface_type")));
        v->is_let = true;
        v->is_inout = flag(p, "inout");
        if (flag(f, "implicit") && flag(f, "set") && sv_eq_cstr(v->name, "value")) v->text = "newValue";      /* our name for it */
    }
    const J *self = get(f, "implicit_self_decl");
    if (!self) return;
    Local *v = declare(b, sv_from_cstr("self"), type_of(b->tool, str(self, "interface_type")));
    v->is_let = true;
    v->is_inout = flag(self, "inout");
}

static void put_result(Tool *t, OneText *out, const char *head, const Body *b, const OneText *text) {
    const char *what = head;
    if (b->why) {
        t->refused++;
        one_text(out, "%s refused=\"%s\" { }\n", what, b->why);
    } else {
        t->done++;
        one_text(out, "%s%s\n", what, text->items);
    }
    if (t->stats) fprintf(t->stats, "%s\t%s\t%s\n", b->why ? "refused" : "ok", b->why ? b->why : "", what);
}

/* `f` with the types of its parameters and result, for a member the type behind that of self. */
static const Node *own_type(const Tool *t, const Decl *d) {
    Tool *tool = (Tool *)(uintptr_t)t;
    const J *j = d->of ? d->of : d->json;
    const Node *type = type_of(tool, str(j, "interface_type"));
    bool member = d->parent && !is(j, "var_decl") && !is(j, "subscript_decl");
    if (member) type = result_type(type);
    if (!type || !(type->has & HAS_BARE)) return type;
    const ReqVec reqs = reqs_of_decl(tool, d);
    return with_protocols(tool, type, &reqs);
}

static void put_head(Tool *t, OneText *o, const Decl *d) {
    const J *j = d->of ? d->of : d->json;
    one_text(o, "body @\"%s%s\"", d->path, d->suffix);
    if (is(j, "var_decl") || is(j, "destructor_decl")) return;
    const Node *type = own_type(t, d);
    one_text(o, "#\"");
    if (type) put_type(o, type);
    one_text(o, "\"");
}

/* Some derived bodies are dumped before their types are known. */
static bool is_untyped(const J *x) {
    if (x && x->note) return !str(x, "type").len;
    for (const J *k = x ? x->first : NULL; k; k = k->next)
        if ((k->type == J_ARRAY || k->type == J_OBJECT) && (k->note || k->first)) {
            if (is_untyped(k)) return true;
            if (k->note) return false;
        }
    return false;
}

static void write_body(Tool *t, OneText *out, const Decl *d) {
    OneText text = new_text(t), head = new_text(t);
    Body b = new_body(t, d->file, d, &text);
    J *body = get(d->json, "body");
    put_head(t, &head, d);
    if (!own_type(t, d)) refuse(&b, "a type that the tool cannot read");
    else if (names_twin(t, own_type(t, d))) refuse(&b, "a type whose name another one has too");
    if (strcmp(d->suffix, "?") == 0) refuse(&b, "an accessor of an unknown kind");
    if (d->twin) refuse(&b, "a name that two members share");
    if (is(d->json, "constructor_decl")) b.failure = result_type(own_type(t, d));
    if (flag(d->json, "implicit") && is_untyped(body)) refuse(&b, "a derived member: the dump holds its body from before type checking");
    find_targets(&b, body, NULL);
    enter_params(&b, d->json);
    statements(&b, items(body, "elements"));
    put_result(t, out, head.items, &b, &text);
}

/* What the module really has code for. An accessor that the compiler adds to plain storage only touches it. */
static bool is_wanted(const Decl *d) {
    if (!d->of || !flag(d->json, "implicit")) return true;
    if (flag(d->json, "_modify") || flag(d->json, "_read")) return false;
    if (flag(d->of, "lazy") || !sv_eq_cstr(str(d->of, "readImpl"), "stored")) return true;
    StrView write = str(d->of, "writeImpl");
    return flag(d->json, "set") && write.len && !sv_eq_cstr(write, "stored");
}

/* Does top-level code suspend? Closures and functions in it do not count. */
static bool waits(const J *x) {
    if (is(x, "closure_expr") || is(x, "func_decl")) return false;
    if (is(x, "await_expr")) return true;
    for (J *e = is(x, "pattern_binding_decl") ? items(x, "pattern_entries") : NULL; e; e = e->next)
        if (async_value(get(e, "processed_init"))) return true;
    for (const J *k = x->first; k; k = k->next)
        if ((k->type == J_ARRAY || k->type == J_OBJECT) && !is_type_decl(k) && waits(k)) return true;
    return false;
}

static void write_main(Tool *t, OneText *out, const Source *file) {
    bool any = false, is_async = false;
    for (const J *d = items(file->root, "items"); d; d = d->next) {
        if (!is(d, "top_level_code_decl")) continue;
        any = true;
        is_async = is_async || waits(d);
    }
    if (!any) return;
    OneText text = new_text(t);
    Body b = new_body(t, file, NULL, &text);
    one_text(&text, " type=\"()%s throws -> ()\"", is_async ? " async" : "");
    if (is_async || t->language >= 6) b.iso = (Iso){ISO_ACTOR, swift_type(&t->names, N_CLASS, "_Concurrency", "MainActor"), 0};
    put_iso(&b, "iso", b.iso);
    one_text(&text, " {");
    b.indent = 1;
    for (J *d = items(file->root, "items"); d; d = d->next) {
        if (!is(d, "top_level_code_decl")) continue;
        find_targets(&b, get(d, "body"), NULL);
        b.outer_siblings = d->next;
        brace(&b, items(get(d, "body"), "elements"));
    }
    one_text(&text, "\n}");
    put_result(t, out, "main", &b, &text);
}

/* Globals of files without top-level code, and stored statics. */
static void write_global(Tool *t, OneText *out, const Source *file, J *d, const Decl *owner) {
    for (J *entry = items(d, "pattern_entries"); entry; entry = entry->next) {
        J *init = get(entry, "processed_init"), *p = get(entry, "pattern");
        const J *named = p, *var = NULL;
        while (is(named, "pattern_typed") || is(named, "pattern_binding")) named = get(named, "sub_pattern");
        for (const J *s = d->next; s && !var && is(s, "var_decl"); s = s->next)
            if (!is(named, "pattern_named") || sv_eq(name_of(s), name_of(named))) var = s;
        if (!init || !var || (owner && !is_static(var))) continue;
        OneText text = new_text(t), head = new_text(t);
        const Decl *own = find_decl(t, str(var, "usr"));
        Body b = new_body(t, file, own, &text);
        b.siblings = d->next;
        b.pattern_let = true;
        one_text(&text, " pat=");
        pattern(&b, p);
        b.siblings = NULL;
        find_targets(&b, init, NULL);
        one_text(&text, " {\n  (return ");
        b.indent = 1;
        expr(&b, init);
        one_text(&text, ")\n}");
        one_text(&head, "global");
        if (b.why) one_text(&head, " @\"%s\"", own ? own->path : "?");
        put_result(t, out, head.items, &b, &text);
    }
}

static void write_globals(Tool *t, OneText *out, const Source *file, const J *list, const Decl *owner) {
    for (J *d = (J *)(uintptr_t)list; d; d = d->next) {
        if (is(d, "pattern_binding_decl")) write_global(t, out, file, d, owner);
        else if (is_type_decl(d)) write_globals(t, out, file, items(d, "members"), find_decl(t, str(d, "usr")));
        else if (is(d, "extension_decl")) write_globals(t, out, file, items(d, "members"), (const Decl *)&(Decl){.json = d});
    }
}

/* ---- decls { source } ---- */

typedef struct Cut { uint32_t from, to; const char *with; } Cut;
typedef ONE_VEC(Cut) CutVec;

static void add_cut(Tool *t, CutVec *cuts, uint32_t from, uint32_t to, const char *with) {
    *ONE_PUSH(t->arena, cuts) = (Cut){from, to, with};
}

/* A brace_stmt from `{` to `}`; the getter that is written without `get` has the braces of the property. */
static void cut_body(Tool *t, const Source *file, const J *body, const char *with, CutVec *cuts) {
    uint32_t from = start_of(body), to = end_of(body);
    if (from >= file->text.len || to >= file->text.len || from >= to) return;
    if (file->text.ptr[from] == '{' && file->text.ptr[to] == '}') add_cut(t, cuts, from, to + 1, with);
}

/* A closure as a parameter would need `@escaping` to mean the same in source. */
static bool reads_back(const Node *t) {
    if (t->has || t->kind == N_BUILTIN || t->kind == N_PACK) return false;
    if (t->kind == N_FUNC && t->num) return false;
    for (uint32_t i = 0; t->kind == N_FUNC && i < t->kids[0]->kid_count; i++) {
        const Node *p = t->kids[0]->kids[i];
        if (p->kind == N_FUNC || (p->kind == N_ELEM && p->kids[0]->kind == N_FUNC)) return false;
    }
    if (t->kind == N_FUNC && t->kids[0]->kind == N_FUNC) return false;
    for (uint32_t i = 0; i < t->kid_count; i++)
        if (!reads_back(t->kids[i])) return false;
    return true;
}

/* `let x = 5`: only the checker knows the type, so it is written behind the name. */
static void add_annotation(Tool *t, const Source *file, const J *var, CutVec *cuts) {
    StrView name = name_of(var), s = file->text;
    uint32_t at = start_of(var);
    const Node *type = type_of(t, str(var, "interface_type"));
    if (!type || flag(var, "implicit") || at >= s.len || name.len > s.len - at || memcmp(s.ptr + at, name.ptr, name.len) != 0) return;
    at += name.len;
    uint32_t next = at;
    while (next < s.len && s.ptr[next] == ' ') next++;
    if (next >= s.len || s.ptr[next] != '=' || !reads_back(type)) return;
    OneText o = new_text(t);
    one_text(&o, ": ");
    put_type(&o, type);
    add_cut(t, cuts, at, at, o.items);
}

/* Without its body nobody can see that an observer uses `oldValue`, so the name is written. */
static const char *empty_body(const J *accessor) {
    if (!flag(accessor, "didSet")) return "{ }";
    const J *list = get(accessor, "params");
    bool is_written = list && start_of(list) != start_of(accessor);
    return items(list, "params") && !is_written ? "(oldValue) { }" : "{ }";
}

static void cut_decl(Tool *t, const Source *file, const J *d, CutVec *cuts) {
    if (is(d, "top_level_code_decl")) {
        const J *first = items(get(d, "body"), "elements");
        bool is_binding = is(first, "pattern_binding_decl");
        if (!is_binding) { add_cut(t, cuts, start_of(d), UINT32_MAX, ""); return; }
        for (const J *e = first; e; e = e->next) cut_decl(t, file, e, cuts);
        return;
    }
    if (is(d, "func_decl") || is(d, "constructor_decl") || is(d, "destructor_decl")) {
        if (!flag(d, "implicit")) cut_body(t, file, get(d, "body"), "{ }", cuts);
        return;
    }
    if (is(d, "var_decl") || is(d, "subscript_decl")) {
        if (is(d, "var_decl")) add_annotation(t, file, d, cuts);
        uint32_t accessors = 0;
        for (const J *a = items(d, "accessors"); a; a = a->next) accessors += !flag(a, "implicit");
        for (const J *a = items(d, "accessors"); a; a = a->next) {
            if (flag(a, "implicit")) continue;
            bool shorthand = accessors == 1 && flag(a, "get") && start_of(a) == start_of(get(a, "body"));
            cut_body(t, file, get(a, "body"), shorthand ? "{ get { } }" : empty_body(a), cuts);
        }
        return;
    }
    for (const J *m = items(d, "members"); m; m = m->next) cut_decl(t, file, m, cuts);
}

static int by_place(const void *a, const void *b) {
    const Cut *x = a, *y = b;
    return x->from < y->from ? -1 : x->from > y->from;
}

/* Bodies stand in the tree, so the declarations come without them. Statements of the main file are left out up to the
 * next declaration. */
static void write_decls(Tool *t, OneText *out, const Source *file) {
    CutVec cuts = {0};
    for (const J *d = items(file->root, "items"); d; d = d->next) {
        uint32_t before = cuts.count;
        cut_decl(t, file, d, &cuts);
        if (is(d, "top_level_code_decl") && cuts.count > before && cuts.items[before].to == UINT32_MAX) {
            uint32_t next = d->next ? start_of(d->next) : file->text.len;
            cuts.items[before].to = next < file->text.len ? next : file->text.len;
        }
    }
    if (cuts.count) qsort(cuts.items, cuts.count, sizeof *cuts.items, by_place);
    one_text(out, "decls {\n");
    uint32_t at = 0;
    for (uint32_t i = 0; i < cuts.count; i++) {
        const Cut *c = &cuts.items[i];
        if (c->from < at) continue;
        one_text_sv(out, sv_make(file->text.ptr + at, c->from - at));
        one_text(out, "%s", c->with);
        at = c->to;
    }
    one_text_sv(out, sv_make(file->text.ptr + at, file->text.len - at));
    one_text(out, "}\n\n");
}

/* ---- What lies behind `some` ----
 * Every return of a declaration with opaque results has a node that hides the types. */

static void learn_hidden(Tool *t, const Node *seen, const Node *real) {
    if (!seen || !real || seen == real) return;
    if (seen->kind == N_OPAQUE) {
        void **at = map_at(&t->underlying, sv_from_cstr(node_text(t, seen)));
        const bool same = !*at || *at == (void *)(uintptr_t)real;
        *at = (void *)(uintptr_t)(same ? real : &several_nodes);
        return;
    }
    if (seen->kind != real->kind || seen->kid_count != real->kid_count) return;
    for (uint32_t i = 0; i < seen->kid_count; i++) learn_hidden(t, seen->kids[i], real->kids[i]);
}

static void learn_underlying(Tool *t, const J *x) {
    if (is(x, "underlying_to_opaque_expr")) learn_hidden(t, type_of(t, str(x, "type")), type_of(t, str(get(x, "sub_expr"), "type")));
    for (const J *k = x->first; k; k = k->next)
        if ((k->type == J_ARRAY || k->type == J_OBJECT) && !sv_eq_cstr(k->key, "original_init")) learn_underlying(t, k);
}

/* The opaque results of the declaration that `x` belongs to, by their index. */
static void find_results(const Node *x, const Node **owner, const Node **results, uint32_t count) {
    if (x->kind == N_OPAQUE && (!*owner || *owner == x->kids[0])) {
        *owner = x->kids[0];
        if (x->num < count) results[x->num] = x;
        return;
    }
    for (uint32_t i = 0; i < x->kid_count; i++) find_results(x->kids[i], owner, results, count);
}

/* How many results of `owner` a type shows. */
static uint32_t results_in(const Node *x, const Node *owner) {
    if (x->kind == N_OPAQUE && x->kids[0] == owner) return x->num + 1;
    uint32_t n = 0;
    for (uint32_t i = 0; i < x->kid_count; i++) {
        const uint32_t k = results_in(x->kids[i], owner);
        if (k > n) n = k;
    }
    return n;
}

/* The dump describes the results of functions only. Those of a property or subscript are seen in its type. */
static void write_opaque(Tool *t, OneText *out, const Decl *d) {
    const J *hidden = get(d->json, "opaque_result_decl");
    const uint32_t all = count_of(items(hidden, "generic_params"));
    const uint32_t outer = count_of(items(get(hidden, "generic_signature"), "generic_params"));
    const Node *type = hidden ? type_of(t, str(hidden, "declared_interface_type")) : d->type, *owner = NULL;
    uint32_t count = all > outer ? all - outer : 0;
    if (!hidden) {
        if (!type || d->usr.len < 2) return;
        owner = mangled_get(&t->names, sv_make(d->usr.ptr + 2, d->usr.len - 2))->node;
        count = owner ? results_in(type, owner) : 0;
        if (!count) return;
    }
    const Node **results = ONE_NEW_N(t->arena, const Node *, count + 1);
    OneText text = new_text(t), head = new_text(t);
    Body b = new_body(t, d->file, d, &text);
    put_head(t, &head, d);
    if (d->twin) refuse(&b, "a name that two members share");
    if (!type || !count) refuse(&b, "opaque results that the tool cannot read");
    else find_results(type, &owner, results, count);
    for (uint32_t i = 0; i < count; i++) {
        const Node *real = results[i] ? map_get(&t->underlying, sv_from_cstr(node_text(t, results[i]))) : NULL;
        if (!real) { refuse(&b, "an opaque result whose type is not in the dump"); break; }
        if (real == &several_nodes) { refuse(&b, "an opaque result with several types"); break; }
        one_text(&text, " \"");
        put_type_of(&b, real);
        one_text(&text, "\"");
    }
    const char *what = head.items + strlen("body ");
    if (!b.why) one_text(out, "opaque %s {%s }\n", what, text.items);
    else if (t->stats) fprintf(t->stats, "refused\t%s\topaque %s\n", b.why, what);
}

static void write_opaques(Tool *t) {
    OneText lines = new_text(t);
    for (uint32_t i = 0; i < t->all.count; i++) {
        const Decl *d = t->all.items[i];
        const bool is_storage = is(d->json, "var_decl") || is(d->json, "subscript_decl");
        if (is_storage || get(d->json, "opaque_result_decl")) write_opaque(t, &lines, d);
    }
    t->opaque_lines = sv_make(lines.items ? lines.items : "", lines.count);
}

/* ---- The program ---- */

static StrView read_file(Arena *arena, const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f || fseek(f, 0, SEEK_END)) die("cannot read", path);
    long size = ftell(f);
    if (size < 0 || (unsigned long)size >= UINT32_MAX) die("not a file that can be read", path);
    rewind(f);
    char *text = one_alloc(arena, (size_t)size + 1);
    size_t got = fread(text, 1, (size_t)size, f);
    if (got != (size_t)size) die("cannot read", path);
    fclose(f);
    return sv_make(text, (uint32_t)got);
}

static const char *file_name(const char *path) {
    const char *slash = strrchr(path, '/');
    return slash ? slash + 1 : path;
}

/* ---- Comments out of the source ---- */

typedef struct Blank { char *s; uint32_t len, at; } Blank;

static bool blank_sees(const Blank *b, const char *text) {
    size_t n = strlen(text);
    return b->len - b->at >= n && memcmp(b->s + b->at, text, n) == 0;
}

static void blank_code(Blank *b, bool in_string);

static uint32_t hashes_at(const Blank *b, uint32_t at) {
    uint32_t n = 0;
    while (at + n < b->len && b->s[at + n] == '#') n++;
    return n;
}

/* At a quote or the # before it. A string of one line ends with the line, whatever is in it. */
static void blank_string(Blank *b) {
    uint32_t hashes = hashes_at(b, b->at);
    b->at += hashes;
    if (b->at >= b->len || b->s[b->at] != '"') return;
    const char *end = blank_sees(b, "\"\"\"") ? "\"\"\"" : "\"";
    for (b->at += (uint32_t)strlen(end); b->at < b->len;) {
        if (blank_sees(b, end) && hashes_at(b, b->at + (uint32_t)strlen(end)) >= hashes) {
            b->at += (uint32_t)strlen(end) + hashes;
            return;
        }
        char c = b->s[b->at++];
        if (c == '\n' && !end[1]) return;
        if (c != '\\' || hashes_at(b, b->at) < hashes) continue;
        b->at += hashes;
        if (b->at < b->len && b->s[b->at++] == '(') blank_code(b, true);
    }
}

static void blank_comment(Blank *b) {
    const bool is_line = b->s[b->at + 1] == '/';
    for (uint32_t depth = 0; b->at < b->len;) {
        if (is_line && b->s[b->at] == '\n') return;
        const bool opens = !is_line && blank_sees(b, "/*"), closes = !is_line && blank_sees(b, "*/");
        for (uint32_t n = opens || closes ? 2 : 1; n; n--, b->at++)
            if (b->s[b->at] != '\n') b->s[b->at] = ' ';
        depth = depth + opens - closes;
        if (!is_line && !depth) return;
    }
}

static void blank_code(Blank *b, bool in_string) {
    for (uint32_t depth = 1; b->at < b->len;) {
        char c = b->s[b->at];
        if (c == '"' || c == '#') { blank_string(b); continue; }
        if (blank_sees(b, "//") || blank_sees(b, "/*")) { blank_comment(b); continue; }
        b->at++;
        depth = depth + (c == '(') - (c == ')');
        if (in_string && !depth) return;
    }
}

static StrView without_comments(Arena *arena, StrView text) {
    Blank b = {one_alloc(arena, (size_t)text.len + 1), text.len, 0};
    memcpy(b.s, text.ptr, (size_t)text.len + 1);
    blank_code(&b, false);
    return sv_make(b.s, text.len);
}

static void add_source(Tool *t, const char *swift, const char *json, const char *text) {
    Source *s = ONE_PUSH(t->arena, &t->files);
    NoteVec *notes = ONE_NEW(t->arena, NoteVec);
    StrView tree = read_file(t->arena, json);
    memset(s, 0, sizeof *s);
    s->name = file_name(swift);
    s->text = read_file(t->arena, swift);
    s->code = without_comments(t->arena, s->text);
    *ONE_PUSH(t->arena, &s->lines) = 0;
    for (uint32_t i = 0; i < s->text.len; i++)
        if (s->text.ptr[i] == '\n') *ONE_PUSH(t->arena, &s->lines) = i + 1;
    read_notes(t->arena, read_file(t->arena, text), sv_from_cstr(s->name), notes);
    JsonReader r = {t->arena, tree.ptr, tree.ptr + tree.len, json, notes, 0};
    s->root = json_value(&r);
    if (r.next_note != notes->count) die("the two dumps differ", json);
}

static void write_file(Tool *t, const char *dir, const Source *file) {
    OneText out = new_text(t);
    for (uint32_t i = 0; i < t->files.count; i++) write_decls(t, &out, &t->files.items[i]);
    one_text_sv(&out, t->opaque_lines);
    write_globals(t, &out, file, items(file->root, "items"), NULL);
    write_main(t, &out, file);
    for (uint32_t i = file->first_body; i < file->first_body + file->body_count; i++)
        if (is_wanted(t->bodies.items[i])) write_body(t, &out, t->bodies.items[i]);
    size_t stem = strlen(file->name) - (ends_with(sv_from_cstr(file->name), ".swift") ? 6 : 0);
    const char *path = one_printf(t->arena, "%s/%.*s.tt", dir, (int)stem, file->name);
    FILE *f = fopen(path, "wb");
    if (!f || fwrite(out.items, 1, out.count, f) != out.count || fclose(f) != 0) die("cannot write", path);
}

/* For the test: one mangled type per line of the input, written with its text or `?`. */
static int print_types(Names *names) {
    OneText all = {names->arena, NULL, 0, 0};
    char block[65536];
    for (size_t n; (n = fread(block, 1, sizeof block, stdin)) > 0;) one_text_sv(&all, sv_make(block, (uint32_t)n));
    for (uint32_t from = 0, to; from < all.count; from = to + 1) {
        for (to = from; to < all.count && all.items[to] != '\n';) to++;
        const StrView line = sv_make(all.items + from, to - from);
        const Mangled *m = type_text(names, line);
        OneText o = {names->arena, NULL, 0, 0};
        if (m && m->node) put_type(&o, m->node);
        printf("%.*s\t%s\n", (int)line.len, line.ptr, m && m->node ? o.items : "?");
    }
    return 0;
}

static int run(int argc, char **argv) {
    Arena arena;
    arena_init(&arena, 1 << 20);
    Tool t = {.arena = &arena, .module = "main", .language = 6};
    t.names.arena = t.names.by_mangled.arena = t.names.homes.arena = t.protos.arena = t.decls.arena = t.types.arena = t.writers.arena = t.twin_types.arena = &arena;
    t.cases.arena = t.underlying.arena = &arena;
    const char *dir = ".", *protocols = NULL;
    int i = 1;
    for (; i + 1 < argc && strncmp(argv[i], "--", 2) == 0; i += 2) {
        if (strcmp(argv[i], "--module") == 0) t.module = argv[i + 1];
        else if (strcmp(argv[i], "--out") == 0) dir = argv[i + 1];
        else if (strcmp(argv[i], "--types") == 0) return print_types(&t.names);
        else if (strcmp(argv[i], "--protocols") == 0) protocols = argv[i + 1];
        else if (strcmp(argv[i], "--swift-version") == 0) t.language = argv[i + 1][0] == '5' ? 5 : 6;
        else if (strcmp(argv[i], "--stats") == 0) {
            t.stats = fopen(argv[i + 1], "a");
            if (!t.stats) die("cannot write", argv[i + 1]);
        } else die("unknown option", argv[i]);
    }
    if (i >= argc || (argc - i) % 3) die("usage: ast_to_tt --module M --out DIR [--swift-version 5|6] [--protocols FILE] [--stats FILE] F.swift F.json F.txt ...", "");
    for (; i < argc; i += 3) add_source(&t, argv[i], argv[i + 1], argv[i + 2]);
    fill_handlers(&t);
    Names probe = {.arena = &arena, .by_mangled = {.arena = &arena}};
    for (uint32_t f = 0; f < t.files.count; f++) learn_homes(&t, &probe, t.files.items[f].root);
    if (protocols) read_protocols(&t, read_file(&arena, protocols));
    for (uint32_t f = 0; f < t.files.count; f++) {
        Source *file = &t.files.items[f];
        file->first_body = t.bodies.count;
        for (const J *d = items(file->root, "items"); d; d = d->next) index_decl(&t, file, d, NULL);
        file->body_count = t.bodies.count - file->first_body;
    }
    find_twins(&t);
    for (uint32_t f = 0; f < t.files.count; f++) learn_underlying(&t, t.files.items[f].root);
    write_opaques(&t);
    for (uint32_t f = 0; f < t.files.count; f++) write_file(&t, dir, &t.files.items[f]);
    if (t.stats && fclose(t.stats) != 0) die("cannot write", "the file of --stats");
    arena_free(&arena);
    return 0;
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
