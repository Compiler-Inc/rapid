/* sdk_demangle.c: mangled types as type trees.
 *
 * The mangling is a postfix language: operators take their operands from a stack, and names and
 * types that occurred are numbered so that they can be referred to. */
#include "sdk_demangle.h"

#include <stdlib.h>

typedef enum Kind {
    N_IDENT, N_MODULE, N_LIST_END, N_FIRST, N_VARIADIC, N_SIGNATURE, N_REQUIREMENT, N_CONFORMANCE, N_EFFECT,
    N_PRIVATE_NAME,              /* a declaration's name that is no identifier: text is the plain name */
    N_EXTENSION,                 /* child 0: the type */
    N_FIRST_TYPE,                /* everything from here on is a type */
    N_NOMINAL,                   /* op: C V O P a; child 0: context, child 1: name */
    N_BOUND,                     /* child 0: nominal; the others: arguments */
    N_BUILTIN, N_PARAM, N_MEMBER, N_TUPLE, N_FUNC, N_PROTOCOLS, N_CLASS_BOUND, N_WITH_SUPERCLASS,
    N_CONSTRAINED, N_METATYPE, N_EXISTENTIAL_METATYPE, N_SPECIFIED, N_DYNAMIC_SELF, N_STORAGE,
    N_PACK, N_PACK_EXPANSION, N_PACK_ELEMENT, N_INTEGER, N_ELEMENT /* of a tuple; text: label */
} Kind;

typedef struct Node {
    Kind kind;
    char op;                     /* the letter that made it, where one kind has several */
    bool variadic;
    bool standard;               /* a nominal type with a short name */
    uint32_t end;                /* of a nominal type: where its mangling ends */
    uint32_t depth, index;       /* of a type parameter; index of an effect's letter pair */
    StrView text;
    struct Node **kids;
    uint32_t count, cap;
} Node;

typedef struct List { Node **items; uint32_t count, cap; } List;

enum { MAX_WORDS = 26, MAX_REPEAT = 2048, MAX_NESTING = 200 };

typedef struct Demangler {
    Arena *arena;
    StrView s;
    uint32_t pos;
    List stack, subs;
    StrView words[MAX_WORDS];
    uint32_t word_count;
    const SdkParamNames *names;
    const char *why;
} Demangler;

static Node *fail(Demangler *d, const char *why) {
    if (!d->why) d->why = why;
    return NULL;
}

static void push(Arena *arena, List *l, Node *n) {
    if (l->count == l->cap) {
        uint32_t cap = l->cap ? l->cap * 2 : 16;
        Node **items = ARENA_ALLOC_N(arena, Node *, cap);
        if (l->count) memcpy(items, l->items, l->count * sizeof(*items));
        l->items = items;
        l->cap = cap;
    }
    l->items[l->count++] = n;
}

static Node *node(Demangler *d, Kind kind) {
    Node *n = ARENA_ALLOC(d->arena, Node);
    n->kind = kind;
    n->text = sv_empty();
    return n;
}

static void add_kid(Demangler *d, Node *n, Node *kid) {
    List l = { n->kids, n->count, n->cap };
    push(d->arena, &l, kid);
    n->kids = l.items;
    n->count = l.count;
    n->cap = l.cap;
}

static void reverse_kids(Node *n, uint32_t from) {
    for (uint32_t a = from, b = n->count; a + 1 < b; a++, b--) {
        Node *t = n->kids[a];
        n->kids[a] = n->kids[b - 1];
        n->kids[b - 1] = t;
    }
}

static Node *top(const Demangler *d) { return d->stack.count ? d->stack.items[d->stack.count - 1] : NULL; }

static Node *pop(Demangler *d, Kind kind) {
    Node *n = top(d);
    if (!n || n->kind != kind) return NULL;
    d->stack.count--;
    return n;
}

static bool is_type(const Node *n) { return n->kind > N_FIRST_TYPE && n->kind != N_ELEMENT; }

static Node *pop_type(Demangler *d) {
    Node *n = top(d);
    if (!n || !is_type(n)) return NULL;
    d->stack.count--;
    return n;
}

static Node *need_type(Demangler *d) {
    Node *n = pop_type(d);
    return n ? n : fail(d, "type expected");
}

static Node *remember(Demangler *d, Node *n) {
    if (n) push(d->arena, &d->subs, n);
    return n;
}

static char peek(const Demangler *d) { return d->pos < d->s.len ? d->s.ptr[d->pos] : 0; }
static char next(Demangler *d) { return d->pos < d->s.len ? d->s.ptr[d->pos++] : 0; }
static bool next_if(Demangler *d, char c) {
    if (peek(d) != c || !c) return false;
    d->pos++;
    return true;
}

static bool is_digit(char c) { return c >= '0' && c <= '9'; }
static bool is_lower(char c) { return c >= 'a' && c <= 'z'; }
static bool is_upper(char c) { return c >= 'A' && c <= 'Z'; }

/* -1: no number here */
static int64_t natural(Demangler *d) {
    if (!is_digit(peek(d))) return -1;
    int64_t v = 0;
    while (is_digit(peek(d))) {
        v = v * 10 + (next(d) - '0');
        if (v > INT32_MAX) { fail(d, "number too large"); return -1; }
    }
    return v;
}

/* `_` is 0, `0_` is 1; -1: no index here */
static int64_t index_number(Demangler *d) {
    if (next_if(d, '_')) return 0;
    int64_t v = natural(d);
    if (v >= 0 && next_if(d, '_')) return v + 1;
    fail(d, "index expected");
    return -1;
}

/* ---- Names ---- */

static bool ends_word(char c, char before) { return c == '_' || c == 0 || (!is_upper(before) && is_upper(c)); }
static bool starts_word(char c) { return !is_digit(c) && c != '_' && c != 0; }

static void find_words(Demangler *d, StrView s) {
    int64_t start = -1;
    for (uint32_t i = 0; i <= s.len; i++) {
        char c = i < s.len ? s.ptr[i] : 0;
        if (start >= 0 && ends_word(c, s.ptr[i - 1])) {
            if (i - start >= 2 && d->word_count < MAX_WORDS)
                d->words[d->word_count++] = sv_make(s.ptr + start, i - (uint32_t)start);
            start = -1;
        }
        if (start < 0 && starts_word(c)) start = i;
    }
}

typedef struct Text { char *s; uint32_t len, cap; } Text;

static void append(Demangler *d, Text *t, StrView s) {
    if (t->len + s.len > t->cap) {
        t->cap = (t->len + s.len) * 2;
        char *p = arena_alloc(d->arena, t->cap, 1);
        if (t->len) memcpy(p, t->s, t->len);
        t->s = p;
    }
    if (s.len) memcpy(t->s + t->len, s.ptr, s.len);
    t->len += s.len;
}

static Node *identifier(Demangler *d) {
    bool words = false;
    Text t = {0};
    if (peek(d) == '0') {
        d->pos++;
        if (peek(d) == '0') return fail(d, "encoded name");
        words = true;
    }
    do {
        while (words && (is_lower(peek(d)) || is_upper(peek(d)))) {
            char c = next(d);
            uint32_t i = (uint32_t)(is_lower(c) ? c - 'a' : c - 'A');
            if (is_upper(c)) words = false;
            if (i >= d->word_count) return fail(d, "word out of range");
            append(d, &t, d->words[i]);
        }
        if (next_if(d, '0')) break;
        int64_t n = natural(d);
        if (n <= 0 || (uint64_t)n > d->s.len - d->pos) return fail(d, "name expected");
        StrView part = sv_make(d->s.ptr + d->pos, (uint32_t)n);
        append(d, &t, part);
        find_words(d, part);
        d->pos += (uint32_t)n;
    } while (words);
    Node *n = node(d, N_IDENT);
    n->text = sv_make(t.s, t.len);
    return remember(d, n);
}

static Node *module(Demangler *d, const char *name) {
    Node *n = node(d, N_MODULE);
    n->text = sv_from_cstr(name);
    return n;
}

static Node *pop_module(Demangler *d) {
    Node *n = pop(d, N_MODULE);
    if (n) return n;
    n = pop(d, N_IDENT);
    if (!n) return NULL;
    Node *m = node(d, N_MODULE);
    m->text = n->text;
    return m;
}

static Node *pop_context(Demangler *d) {
    Node *n = pop_module(d);
    if (!n) n = pop(d, N_EXTENSION);
    if (!n && top(d) && (top(d)->kind == N_NOMINAL || top(d)->kind == N_BOUND)) n = pop_type(d);
    return n ? n : fail(d, "context that is no type");
}

static Node *pop_decl_name(Demangler *d) {
    Node *n = pop(d, N_IDENT);
    if (!n) n = pop(d, N_PRIVATE_NAME);
    return n ? n : fail(d, "name expected");
}

static Node *nominal(Demangler *d, char op, Node *context, Node *name) {
    if (!context || !name) return NULL;
    Node *n = node(d, N_NOMINAL);
    n->op = op;
    n->end = d->pos;
    add_kid(d, n, context);
    add_kid(d, n, name);
    return n;
}

static Node *pop_nominal(Demangler *d, char op) {
    Node *name = pop_decl_name(d);
    Node *context = name ? pop_context(d) : NULL;
    return nominal(d, op, context, name);
}

static Node *named_in(Demangler *d, const char *of, char op, const char *name) {
    Node *n = node(d, N_IDENT);
    n->text = sv_from_cstr(name);
    n = nominal(d, op, module(d, of), n);
    n->standard = true;
    return n;
}

static Node *named(Demangler *d, char op, const char *name) { return named_in(d, "Swift", op, name); }

/* `L`: names of private and of related declarations */
static Node *local_name(Demangler *d) {
    Node *n = node(d, N_PRIVATE_NAME);
    if (next_if(d, 'L')) {
        if (!pop(d, N_IDENT)) return fail(d, "discriminator expected");
        Node *name = pop_decl_name(d);
        if (!name) return NULL;
        n->text = name->text;
        return n;
    }
    char c = next(d);
    if (c < 'a' || c > 'j') return fail(d, "local name");
    Node *name = pop(d, N_IDENT);
    if (!name) return fail(d, "name expected");
    n->text = name->text;
    return n;
}

/* ---- Substitutions ---- */

static Node *repeated(Demangler *d, int64_t repeat, int64_t index) {
    if (index < 0 || index >= d->subs.count || repeat > MAX_REPEAT) return fail(d, "substitution out of range");
    Node *n = d->subs.items[index];
    while (repeat-- > 1) push(d->arena, &d->stack, n);
    return n;
}

static Node *substitutions(Demangler *d) {
    int64_t repeat = -1;
    for (;;) {
        char c = next(d);
        if (is_lower(c)) {
            Node *n = repeated(d, repeat, c - 'a');
            if (!n) return NULL;
            push(d->arena, &d->stack, n);
            repeat = -1;
        } else if (is_upper(c)) {
            return repeated(d, repeat, c - 'A');
        } else if (c == '_') {
            return repeated(d, 1, repeat + 27);
        } else {
            if (!is_digit(c)) return fail(d, "substitution expected");
            d->pos--;
            repeat = natural(d);
            if (repeat < 0) return NULL;
        }
    }
}

typedef struct Known { char letter, op; const char *name; } Known;

static const Known known[] = {
    { 'A', 'V', "AutoreleasingUnsafeMutablePointer" }, { 'a', 'V', "Array" }, { 'b', 'V', "Bool" },
    { 'D', 'V', "Dictionary" }, { 'd', 'V', "Double" }, { 'f', 'V', "Float" }, { 'h', 'V', "Set" },
    { 'I', 'V', "DefaultIndices" }, { 'i', 'V', "Int" }, { 'J', 'V', "Character" }, { 'N', 'V', "ClosedRange" },
    { 'n', 'V', "Range" }, { 'O', 'V', "ObjectIdentifier" }, { 'P', 'V', "UnsafePointer" },
    { 'p', 'V', "UnsafeMutablePointer" }, { 'R', 'V', "UnsafeBufferPointer" }, { 'r', 'V', "UnsafeMutableBufferPointer" },
    { 'S', 'V', "String" }, { 's', 'V', "Substring" }, { 'u', 'V', "UInt" }, { 'V', 'V', "UnsafeRawPointer" },
    { 'v', 'V', "UnsafeMutableRawPointer" }, { 'W', 'V', "UnsafeRawBufferPointer" },
    { 'w', 'V', "UnsafeMutableRawBufferPointer" }, { 'q', 'O', "Optional" },
    { 'B', 'P', "BinaryFloatingPoint" }, { 'E', 'P', "Encodable" }, { 'e', 'P', "Decodable" }, { 'F', 'P', "FloatingPoint" },
    { 'G', 'P', "RandomNumberGenerator" }, { 'H', 'P', "Hashable" }, { 'j', 'P', "Numeric" },
    { 'K', 'P', "BidirectionalCollection" }, { 'k', 'P', "RandomAccessCollection" }, { 'L', 'P', "Comparable" },
    { 'l', 'P', "Collection" }, { 'M', 'P', "MutableCollection" }, { 'm', 'P', "RangeReplaceableCollection" },
    { 'Q', 'P', "Equatable" }, { 'T', 'P', "Sequence" }, { 't', 'P', "IteratorProtocol" }, { 'U', 'P', "UnsignedInteger" },
    { 'X', 'P', "RangeExpression" }, { 'x', 'P', "Strideable" }, { 'Y', 'P', "RawRepresentable" },
    { 'y', 'P', "StringProtocol" }, { 'Z', 'P', "SignedInteger" }, { 'z', 'P', "BinaryInteger" },
};

/* After `Sc` */
static const Known known_concurrency[] = {
    { 'A', 'P', "Actor" }, { 'C', 'V', "CheckedContinuation" }, { 'c', 'V', "UnsafeContinuation" },
    { 'E', 'V', "CancellationError" }, { 'e', 'V', "UnownedSerialExecutor" }, { 'F', 'P', "Executor" },
    { 'f', 'P', "SerialExecutor" }, { 'G', 'V', "TaskGroup" }, { 'g', 'V', "ThrowingTaskGroup" },
    { 'h', 'P', "TaskExecutor" }, { 'I', 'P', "AsyncIteratorProtocol" }, { 'i', 'P', "AsyncSequence" },
    { 'J', 'V', "UnownedJob" }, { 'M', 'C', "MainActor" }, { 'P', 'V', "TaskPriority" }, { 'S', 'V', "AsyncStream" },
    { 's', 'V', "AsyncThrowingStream" }, { 'T', 'V', "Task" }, { 't', 'V', "UnsafeCurrentTask" },
};

static Node *find_known(Demangler *d, const char *of, const Known *k, size_t count, char letter) {
    for (size_t i = 0; i < count; i++) if (k[i].letter == letter) return named_in(d, of, k[i].op, k[i].name);
    return fail(d, "standard type");
}

static Node *bound(Demangler *d, Node *generic, Node *arg) {
    if (!generic || !arg) return NULL;
    Node *n = node(d, N_BOUND);
    add_kid(d, n, generic);
    add_kid(d, n, arg);
    return n;
}

static Node *standard(Demangler *d) {
    if (next_if(d, 'o')) return module(d, "__C");
    if (next_if(d, 'C')) return module(d, "__C_Synthesized");
    if (next_if(d, 'g')) return remember(d, bound(d, named(d, 'O', "Optional"), need_type(d)));
    int64_t repeat = is_digit(peek(d)) ? natural(d) : 0;
    if (repeat < 0 || repeat > MAX_REPEAT) return fail(d, "repeat count");
    Node *n = next_if(d, 'c')
        ? find_known(d, "_Concurrency", known_concurrency, sizeof(known_concurrency) / sizeof(known_concurrency[0]), next(d))
        : find_known(d, "Swift", known, sizeof(known) / sizeof(known[0]), next(d));
    while (n && repeat-- > 1) push(d->arena, &d->stack, n);
    return n;
}

/* ---- Types ---- */

static Node *param(Demangler *d, uint32_t depth, int64_t index) {
    if (index < 0) return NULL;
    Node *n = node(d, N_PARAM);
    n->depth = depth;
    n->index = (uint32_t)index;
    return n;
}

static Node *param_index(Demangler *d) {
    if (next_if(d, 'd')) {
        int64_t depth = index_number(d);
        return depth < 0 ? NULL : param(d, (uint32_t)depth + 1, index_number(d));
    }
    if (next_if(d, 'z')) return param(d, 0, 0);
    if (next_if(d, 's')) return node(d, N_DYNAMIC_SELF);   /* of a constrained existential */
    int64_t i = index_number(d);
    return i < 0 ? NULL : param(d, 0, i + 1);
}

static bool is_protocol(const Node *n) { return n->kind == N_NOMINAL && n->op == 'P'; }

static Node *pop_protocol(Demangler *d) {
    Node *n = pop_type(d);
    if (n) return is_protocol(n) ? n : fail(d, "protocol expected");
    return pop_nominal(d, 'P');
}

/* The name of an associated type; its protocol is only checked. */
static Node *pop_assoc_name(Demangler *d) {
    Node *protocol = pop_type(d);
    if (protocol && !is_protocol(protocol)) return fail(d, "protocol expected");
    Node *id = pop(d, N_IDENT);
    return id ? id : fail(d, "associated type expected");
}

static Node *member(Demangler *d, Node *base, Node *name) {
    if (!base || !name) return NULL;
    Node *n = node(d, N_MEMBER);
    n->text = name->text;
    add_kid(d, n, base);
    return n;
}

static Node *assoc_simple(Demangler *d, Node *base, bool own_base) {
    Node *name = pop_assoc_name(d);
    if (!name) return NULL;
    return member(d, own_base ? base : need_type(d), name);
}

static Node *assoc_compound(Demangler *d, Node *base, bool own_base) {
    Node *names = node(d, N_TUPLE);
    for (bool first = false; !first;) {
        first = pop(d, N_FIRST) != NULL;
        Node *name = pop_assoc_name(d);
        if (!name) return NULL;
        add_kid(d, names, name);
    }
    if (!own_base) base = need_type(d);
    for (uint32_t i = names->count; base && i-- > 0;) base = member(d, base, names->kids[i]);
    return base;
}

static Node *wrap(Demangler *d, Kind kind, char op, Node *inner) {
    if (!inner) return NULL;
    Node *n = node(d, kind);
    n->op = op;
    add_kid(d, n, inner);
    return n;
}

static Node *pack(Demangler *d) {
    Node *n = node(d, N_PACK);
    if (!pop(d, N_LIST_END)) {
        for (bool first = false; !first;) {
            first = pop(d, N_FIRST) != NULL;
            Node *t = need_type(d);
            if (!t) return NULL;
            add_kid(d, n, t);
        }
        reverse_kids(n, 0);
    }
    return n;
}

static Node *archetype(Demangler *d) {
    switch (next(d)) {
        case 'a': { Node *id = pop(d, N_IDENT); return remember(d, id ? member(d, need_type(d), id) : fail(d, "name expected")); }
        case 'x': return remember(d, assoc_simple(d, NULL, false));
        case 'X': return remember(d, assoc_compound(d, NULL, false));
        case 'y': { Node *b = param_index(d); return b ? remember(d, assoc_simple(d, b, true)) : NULL; }
        case 'Y': { Node *b = param_index(d); return b ? remember(d, assoc_compound(d, b, true)) : NULL; }
        case 'z': return remember(d, assoc_simple(d, param(d, 0, 0), true));
        case 'Z': return remember(d, assoc_compound(d, param(d, 0, 0), true));
        case 'p': { Node *count = need_type(d); return count ? wrap(d, N_PACK_EXPANSION, 0, need_type(d)) : NULL; }
        case 'e': return index_number(d) < 0 ? NULL : wrap(d, N_PACK_ELEMENT, 0, need_type(d));
        case 'P': return pack(d);
        default: return fail(d, "opaque result type");
    }
}

static Node *protocol_list(Demangler *d) {
    Node *n = node(d, N_PROTOCOLS);
    if (!pop(d, N_LIST_END)) {
        for (bool first = false; !first;) {
            first = pop(d, N_FIRST) != NULL;
            Node *p = pop_protocol(d);
            if (!p) return NULL;
            add_kid(d, n, p);
        }
        reverse_kids(n, 0);
    }
    return n;
}

static Node *tuple(Demangler *d) {
    Node *n = node(d, N_TUPLE);
    if (!pop(d, N_LIST_END)) {
        for (bool first = false; !first;) {
            first = pop(d, N_FIRST) != NULL;
            Node *e = node(d, N_ELEMENT);
            e->variadic = pop(d, N_VARIADIC) != NULL;
            Node *label = pop(d, N_IDENT);
            if (label) e->text = label->text;
            Node *t = need_type(d);
            if (!t) return NULL;
            add_kid(d, e, t);
            add_kid(d, n, e);
        }
        reverse_kids(n, 0);
    }
    return n;
}

/* `()` or a type */
static Node *function_part(Demangler *d) {
    if (pop(d, N_LIST_END)) return node(d, N_TUPLE);
    return need_type(d);
}

/* op: 'c' for an escaping function, else the letter after X. Child 0: parameters, 1: result, then effects. */
static Node *function(Demangler *d, char op) {
    Node *n = node(d, N_FUNC), *effects = node(d, N_TUPLE), *e;
    n->op = op;
    while ((e = pop(d, N_EFFECT)) != NULL) add_kid(d, effects, e);
    Node *params = function_part(d), *result = params ? function_part(d) : NULL;
    if (!result) return NULL;
    add_kid(d, n, params);
    add_kid(d, n, result);
    for (uint32_t i = 0; i < effects->count; i++) add_kid(d, n, effects->kids[i]);
    return n;
}

static Node *bind_args(Demangler *d, Node *n, Node *const *lists, uint32_t count) {
    if (count == 0 || !n) return n;
    if (n->kind != N_NOMINAL) return fail(d, "arguments for something that is no type");
    if (count > 1) {
        Node *context = n->kids[0];
        Node *outer = context->kind == N_EXTENSION ? context->kids[0] : context;
        outer = bind_args(d, outer, lists + 1, count - 1);
        if (!outer) return NULL;
        uint32_t end = n->end;
        n = nominal(d, n->op, outer, n->kids[1]);
        n->end = end;
    }
    if (lists[0]->count == 0) return n;
    Node *b = node(d, N_BOUND);
    add_kid(d, b, n);
    for (uint32_t i = 0; i < lists[0]->count; i++) add_kid(d, b, lists[0]->kids[i]);
    return b;
}

static Node *bound_generic(Demangler *d) {
    while (pop(d, N_CONFORMANCE)) {}
    Node *lists = node(d, N_TUPLE);
    for (;;) {
        Node *list = node(d, N_TUPLE), *t;
        while ((t = pop_type(d)) != NULL) add_kid(d, list, t);
        reverse_kids(list, 0);
        add_kid(d, lists, list);
        if (pop(d, N_LIST_END)) break;
        if (!pop(d, N_FIRST)) return fail(d, "list of arguments expected");
    }
    return remember(d, bind_args(d, need_type(d), lists->kids, lists->count));
}

static Node *extension(Demangler *d) {
    (void)pop(d, N_SIGNATURE);
    if (!pop_module(d)) return fail(d, "module expected");
    return wrap(d, N_EXTENSION, 0, need_type(d));
}

static Node *builtin(Demangler *d) {
    static const struct { char c; const char *name; } names[] = {
        { 'b', "BridgeObject" }, { 'B', "UnsafeValueBuffer" }, { 'e', "Executor" }, { 'I', "IntLiteral" },
        { 'O', "UnknownObject" }, { 'o', "NativeObject" }, { 'p', "RawPointer" }, { 'j', "Job" },
        { 'D', "DefaultActorStorage" }, { 'd', "NonDefaultDistributedActorStorage" }, { 'c', "RawUnsafeContinuation" },
        { 't', "SILToken" }, { 'w', "Word" },
    };
    char c = next(d), text[64];
    Node *n = node(d, N_BUILTIN);
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++)
        if (names[i].c == c) { n->text = sv_from_cstr(names[i].name); return n; }
    if (c != 'i' && c != 'f' && c != 'v') return fail(d, "builtin type");
    Node *element = c == 'v' ? pop(d, N_BUILTIN) : NULL;
    if (c == 'v' && !element) return fail(d, "element of a vector");
    int64_t size = index_number(d) - 1;
    if (size <= 0) return fail(d, "size of a builtin type");
    if (c == 'v') snprintf(text, sizeof(text), "Vec%lldx%.*s", (long long)size, (int)element->text.len, element->text.ptr);
    else snprintf(text, sizeof(text), c == 'i' ? "Int%lld" : "FPIEEE%lld", (long long)size);
    n->text = sv_from_cstr(arena_copy_cstr(d->arena, text));
    return n;
}

static Node *effect(Demangler *d, char op, Node *type) {
    Node *n = node(d, N_EFFECT);
    n->op = op;
    if (type) add_kid(d, n, type);
    return n;
}

/* `Y`: a specifier becomes part of the type, an effect waits for the function. */
static Node *annotation(Demangler *d) {
    char c = next(d);
    switch (c) {
        case 'a': case 'b': case 'A': case 'C': case 'T': return effect(d, c, NULL);
        case 'c': case 'K': { Node *t = need_type(d); return t ? effect(d, c, t) : NULL; }
        case 'i': case 'u': case 't': return wrap(d, N_SPECIFIED, c, need_type(d));
        default: return fail(d, "type annotation");
    }
}

static Node *constrained(Demangler *d) {
    Node *reqs = node(d, N_TUPLE);
    for (bool first = false; !first;) {
        first = pop(d, N_FIRST) != NULL;
        Node *r = pop(d, N_REQUIREMENT);
        if (!r) return fail(d, "requirement expected");
        add_kid(d, reqs, r);
    }
    reverse_kids(reqs, 0);
    Node *n = wrap(d, N_CONSTRAINED, 0, need_type(d));
    for (uint32_t i = 0; n && i < reqs->count; i++) add_kid(d, n, reqs->kids[i]);
    return n;
}

static Node *with_superclass(Demangler *d) {
    Node *cls = need_type(d), *list = cls ? protocol_list(d) : NULL;
    if (!list) return NULL;
    Node *n = wrap(d, N_WITH_SUPERCLASS, 0, cls);
    add_kid(d, n, list);
    return n;
}

static Node *special(Demangler *d) {
    char c = next(d);
    switch (c) {
        case 'E': case 'A': case 'K': case 'B': case 'C': case 'L': case 'f': return function(d, c);
        case 'D': return need_type(d) ? node(d, N_DYNAMIC_SELF) : NULL;
        case 'o': case 'u': case 'w': return wrap(d, N_STORAGE, c, need_type(d));
        case 'p': return wrap(d, N_EXISTENTIAL_METATYPE, 0, need_type(d));
        case 'c': return with_superclass(d);
        case 'l': return wrap(d, N_CLASS_BOUND, 0, protocol_list(d));
        case 'P': return constrained(d);
        default: return fail(d, "special type");
    }
}

/* ---- Requirements and conformances: only what types need ---- */

static bool take_layout(Demangler *d) {
    char c = next(d);
    if (strchr("UNRTBCDt", c) && c) return true;
    if ((c == 'E' || c == 'e' || c == 'M' || c == 'm' || c == 'S') && index_number(d) >= 0)
        return c == 'e' || c == 'm' || c == 'S' || index_number(d) >= 0;
    return false;
}

/* op: P protocol, s same type, b superclass, l layout, h same shape, i inverse, v and V markers */
static Node *requirement(Demangler *d) {
    char c = next(d), what, on;
    switch (c) {
        case 'V': case 'v': case 'h': what = c; on = 'g'; break;
        case 'c': what = 'b'; on = 'a'; break;
        case 'C': what = 'b'; on = 'c'; break;
        case 'b': what = 'b'; on = 'g'; break;
        case 'B': what = 'b'; on = 's'; break;
        case 't': what = 's'; on = 'a'; break;
        case 'T': what = 's'; on = 'c'; break;
        case 's': what = 's'; on = 'g'; break;
        case 'S': what = 's'; on = 's'; break;
        case 'm': what = 'l'; on = 'a'; break;
        case 'M': what = 'l'; on = 'c'; break;
        case 'l': what = 'l'; on = 'g'; break;
        case 'L': what = 'l'; on = 's'; break;
        case 'p': what = 'P'; on = 'a'; break;
        case 'P': what = 'P'; on = 'c'; break;
        case 'Q': what = 'P'; on = 's'; break;
        case 'i': what = 'i'; on = 'g'; break;
        case 'I': what = 'i'; on = 's'; break;
        case 'j': what = 'i'; on = 'a'; break;
        case 'J': what = 'i'; on = 'c'; break;
        default: what = 'P'; on = 'g'; d->pos--; break;
    }
    if (what == 'i' && index_number(d) < 0) return NULL;
    Node *subject = on == 's' ? need_type(d) : param_index(d);
    if (!subject) return NULL;
    if (on == 'a') subject = remember(d, assoc_simple(d, subject, true));
    if (on == 'c') subject = remember(d, assoc_compound(d, subject, true));
    Node *n = wrap(d, N_REQUIREMENT, what, subject);
    if (!n) return NULL;
    if (what == 'l') return take_layout(d) ? n : fail(d, "layout");
    if (what == 'P' || what == 's' || what == 'b' || what == 'h' || what == 'V') {
        Node *other = what == 'P' ? pop_protocol(d) : need_type(d);
        if (!other) return NULL;
        add_kid(d, n, other);
    }
    return n;
}

static Node *signature(Demangler *d, bool counts) {
    if (counts)
        while (!next_if(d, 'l'))
            if (!next_if(d, 'z') && index_number(d) < 0) return NULL;
    while (pop(d, N_REQUIREMENT)) {}
    return node(d, N_SIGNATURE);
}

static Node *pop_conformances(Demangler *d) {
    if (!pop(d, N_LIST_END))
        for (bool first = false; !first;) {
            first = pop(d, N_FIRST) != NULL;
            if (!pop(d, N_CONFORMANCE)) return fail(d, "conformance expected");
        }
    return node(d, N_CONFORMANCE);
}

static Node *conformance(Demangler *d) {
    char c = next(d);
    switch (c) {
        case 'P': case 'p': return pop_protocol(d) ? node(d, N_CONFORMANCE) : NULL;
        case 'C': {              /* concrete: type, the reference, its conditions */
            if (!pop_conformances(d)) return NULL;
            if (!pop(d, N_CONFORMANCE) && (!pop_module(d) || !pop_protocol(d))) return fail(d, "conformance expected");
            return need_type(d) ? node(d, N_CONFORMANCE) : NULL;
        }
        case 'D': return index_number(d) >= 0 && pop_protocol(d) && need_type(d) ? node(d, N_CONFORMANCE) : NULL;
        case 'I':
            if (index_number(d) < 0 || !pop_protocol(d)) return NULL;
            return pop(d, N_CONFORMANCE) ? node(d, N_CONFORMANCE) : fail(d, "conformance expected");
        case 'A':
            if (index_number(d) < 0 || !pop_protocol(d) || !need_type(d)) return NULL;
            return pop(d, N_CONFORMANCE) ? node(d, N_CONFORMANCE) : fail(d, "conformance expected");
        default: return fail(d, "conformance");
    }
}

static Node *integer(Demangler *d) {
    bool negative = next_if(d, 'n');
    int64_t v = index_number(d);
    if (v < 0) return NULL;
    char text[32];
    snprintf(text, sizeof(text), "%s%lld", negative ? "-" : "", (long long)v);
    Node *n = node(d, N_INTEGER);
    n->text = sv_from_cstr(arena_copy_cstr(d->arena, text));
    return n;
}

static Node *step(Demangler *d) {
    char c = next(d);
    switch (c) {
        case 'A': return substitutions(d);
        case 'B': return builtin(d);
        case 'C': case 'V': case 'O': case 'P': case 'a': return remember(d, pop_nominal(d, c));
        case 'E': return extension(d);
        case 'G': return bound_generic(d);
        case 'H': return conformance(d);
        case 'K': return effect(d, 'k', NULL);
        case 'L': return local_name(d);
        case 'Q': return archetype(d);
        case 'R': return requirement(d);
        case 'S': return standard(d);
        case 'X': return special(d);
        case 'Y': return annotation(d);
        case 'c': return function(d, 'c');
        case 'd': return node(d, N_VARIADIC);
        case 'g':                /* a conformance that arguments of a generic type rely on */
            if (index_number(d) < 0) return NULL;
            return pop(d, N_CONFORMANCE) ? node(d, N_CONFORMANCE) : fail(d, "conformance expected");
        case 'h': case 'n': case 'z': return wrap(d, N_SPECIFIED, c, need_type(d));
        case 'l': case 'r': return signature(d, c == 'r');
        case 'm': return wrap(d, N_METATYPE, 0, need_type(d));
        case 'p': return protocol_list(d);
        case 'q': return param_index(d);
        case 's': return module(d, "Swift");
        case 't': return tuple(d);
        case 'x': return param(d, 0, 0);
        case 'y': return node(d, N_LIST_END);
        case '_': return node(d, N_FIRST);
        case '$': return integer(d);
        default:
            if (!is_digit(c)) return fail(d, "operator");
            d->pos--;
            return identifier(d);
    }
}

/* ---- Nodes to trees ---- */

static AstType *tree(Demangler *d, const Node *n, uint32_t nesting);

static AstType *make(Demangler *d, AstTypeKind kind) {
    AstType *t = ARENA_ALLOC(d->arena, AstType);
    t->kind = kind;
    return t;
}

static AstType *make_named(Demangler *d, AstType *base, StrView name) {
    AstType *t = make(d, TYPE_NAMED);
    t->as.named.base = base;
    t->as.named.name.name = name;
    return t;
}

static AstType *attributed(Demangler *d, AstType *inner, const char *specifier) {
    if (!inner) return NULL;
    if (inner->kind == TYPE_ATTRIBUTED && !inner->as.attributed.specifier.len) {
        if (*specifier) ast_add_specifier(d->arena, inner, specifier);
        return inner;
    }
    AstType *t = make(d, TYPE_ATTRIBUTED);
    if (*specifier) ast_add_specifier(d->arena, t, specifier);
    t->as.attributed.inner = inner;
    return t;
}

static void add_attr(Demangler *d, AstType *t, StrView name, const char *args) {
    AstAttrList *l = &t->as.attributed.attrs;
    AstAttr *items = ARENA_ALLOC_N(d->arena, AstAttr, l->count + 1);
    if (l->count) memcpy(items, l->items, l->count * sizeof(*items));
    items[l->count].name = name;
    items[l->count].raw_args = sv_from_cstr(args);
    items[l->count].has_args = *args != 0;
    l->items = items;
    l->count++;
}

static AstType *context_tree(Demangler *d, const Node *n, uint32_t nesting) {
    if (n->kind == N_EXTENSION) n = n->kids[0];
    if (n->kind == N_MODULE) return make_named(d, NULL, n->text);
    return tree(d, n, nesting);
}

static AstType *nominal_tree(Demangler *d, const Node *n, uint32_t nesting) {
    if (nesting > MAX_NESTING) { fail(d, "nested too deeply"); return NULL; }
    AstType *base = context_tree(d, n->kids[0], nesting + 1);
    return base ? make_named(d, base, n->kids[1]->text) : NULL;
}

static bool is_swift(const Node *n, const char *name) {
    return n->kind == N_NOMINAL && n->kids[0]->kind == N_MODULE && sv_eq_cstr(n->kids[0]->text, "Swift") &&
           sv_eq_cstr(n->kids[1]->text, name);
}

static AstType *unary(Demangler *d, AstTypeKind kind, AstType *inner) {
    if (!inner) return NULL;
    AstType *t = make(d, kind);
    t->as.unary.inner = inner;
    return t;
}

static uint32_t count_args(const Node *n) {
    uint32_t count = 0;
    for (uint32_t i = 1; i < n->count; i++) count += n->kids[i]->kind == N_PACK ? n->kids[i]->count : 1;
    return count;
}

static AstType *bound_tree(Demangler *d, const Node *n, uint32_t nesting) {
    const Node *g = n->kids[0];
    uint32_t count = 0;
    AstType **args = ARENA_ALLOC_N(d->arena, AstType *, count_args(n));
    for (uint32_t i = 1; i < n->count; i++) {
        bool pack = n->kids[i]->kind == N_PACK;    /* `G<A, B>` with a pack (A, B) */
        Node *const *items = pack ? n->kids[i]->kids : &n->kids[i];
        for (uint32_t k = 0; k < (pack ? n->kids[i]->count : 1); k++)
            if (!(args[count++] = tree(d, items[k], nesting + 1))) return NULL;
    }
    if (count == 1 && is_swift(g, "Optional")) return unary(d, TYPE_OPTIONAL, args[0]);
    if (count == 1 && is_swift(g, "Array")) return unary(d, TYPE_ARRAY, args[0]);
    if (is_swift(g, "Dictionary") && count == 2) {
        AstType *t = make(d, TYPE_DICT);
        t->as.dict.key = args[0];
        t->as.dict.value = args[1];
        return t;
    }
    AstType *t = nominal_tree(d, g, nesting + 1);
    if (!t) return NULL;
    t->as.named.generic_args = args;
    t->as.named.generic_arg_count = count;
    return t;
}

static AstType *tuple_tree(Demangler *d, const Node *n, uint32_t nesting) {
    AstType *t = make(d, TYPE_TUPLE);
    t->as.tuple.elem_count = n->count;
    t->as.tuple.elems = ARENA_ALLOC_N(d->arena, AstTupleTypeElem, n->count);
    for (uint32_t i = 0; i < n->count; i++) {
        t->as.tuple.elems[i].label = n->kids[i]->text;
        if (n->kids[i]->variadic) { fail(d, "variadic parameter"); return NULL; }
        if (!(t->as.tuple.elems[i].type = tree(d, n->kids[i]->kids[0], nesting + 1))) return NULL;
    }
    return t;
}

/* A function as a parameter is noescape unless marked. */
static AstType *param_tree(Demangler *d, const Node *n, uint32_t nesting) {
    AstType *t = tree(d, n, nesting);
    if (!t || n->kind != N_FUNC || (n->op != 'c' && n->op != 'A')) return t;
    if (t->kind != TYPE_ATTRIBUTED) t = attributed(d, t, "");
    add_attr(d, t, sv_from_cstr("@escaping"), "");
    return t;
}

static bool function_params(Demangler *d, const Node *n, AstType *f, uint32_t nesting) {
    bool list = n->kind == N_TUPLE;
    f->as.func.param_count = list ? n->count : 1;
    f->as.func.params = ARENA_ALLOC_N(d->arena, AstType *, f->as.func.param_count);
    for (uint32_t i = 0; i < f->as.func.param_count; i++) {
        const Node *p = list ? n->kids[i]->kids[0] : n;
        bool variadic = list && n->kids[i]->variadic;
        if (variadic && !(d->names && d->names->variadic_as_array)) { fail(d, "variadic parameter"); return false; }
        if (!(f->as.func.params[i] = param_tree(d, p, nesting + 1))) return false;
        if (variadic) f->as.func.params[i] = unary(d, TYPE_ARRAY, f->as.func.params[i]);
    }
    return true;
}

static void add_function_attrs(Demangler *d, const Node *n, AstType *t, uint32_t nesting) {
    if (n->op == 'B' || n->op == 'L') add_attr(d, t, sv_from_cstr("@convention"), "(block)");
    if (n->op == 'C') add_attr(d, t, sv_from_cstr("@convention"), "(c)");
    if (n->op == 'f') add_attr(d, t, sv_from_cstr("@convention"), "(thin)");
    if (n->op == 'K' || n->op == 'A') add_attr(d, t, sv_from_cstr("@autoclosure"), "");
    for (uint32_t i = 2; i < n->count; i++) {
        const Node *e = n->kids[i];
        if (e->op == 'b') add_attr(d, t, sv_from_cstr("@Sendable"), "");
        if (e->op == 'A') add_attr(d, t, sv_from_cstr("@isolated"), "(any)");
        if (e->op == 'C') ast_add_specifier(d->arena, t, "nonisolated");
        if (e->op != 'c') continue;
        const Node *actor = e->kids[0]->kind == N_BOUND ? e->kids[0]->kids[0] : e->kids[0];
        AstType *a = nominal_tree(d, actor, nesting + 1);
        Text name = {0};
        append(d, &name, sv_from_cstr("@"));
        if (a && a->as.named.base) {
            append(d, &name, a->as.named.base->as.named.name.name);
            append(d, &name, sv_from_cstr("."));
        }
        if (a) append(d, &name, a->as.named.name.name);
        add_attr(d, t, sv_make(name.s, name.len), "");
    }
}

static AstType *function_tree(Demangler *d, const Node *n, uint32_t nesting) {
    AstType *f = make(d, TYPE_FUNC);
    if (!function_params(d, n->kids[0], f, nesting)) return NULL;
    if (!(f->as.func.ret_type = tree(d, n->kids[1], nesting + 1))) return NULL;
    for (uint32_t i = 2; i < n->count; i++) {
        const Node *e = n->kids[i];
        if (e->op == 'a') f->as.func.is_async = true;
        if (e->op == 'k' || e->op == 'K') f->as.func.is_throws = true;
        if (e->op == 'K' && !(f->as.func.throws_type = tree(d, e->kids[0], nesting + 1))) return NULL;
        if (e->op == 'T') f->as.func.ret_type = attributed(d, f->as.func.ret_type, "sending");
    }
    AstType *t = attributed(d, f, "");
    add_function_attrs(d, n, t, nesting);
    return t->as.attributed.attrs.count || t->as.attributed.specifier.len ? t : f;
}

/* `P & Q`, `C & P`, `AnyObject`, `Any`; bare: without `any` in front */
static AstType *composition(Demangler *d, const Node *cls, const Node *list, bool any_object, uint32_t nesting) {
    uint32_t extra = cls || any_object ? 1 : 0, count = list->count + extra;
    if (!count) return make(d, TYPE_ANY);
    AstType **types = ARENA_ALLOC_N(d->arena, AstType *, count);
    if (cls && !(types[0] = tree(d, cls, nesting + 1))) return NULL;
    if (any_object) types[list->count] = make_named(d, make_named(d, NULL, sv_from_cstr("Swift")), sv_from_cstr("AnyObject"));
    for (uint32_t i = 0; i < list->count; i++)
        if (!(types[i + (cls ? 1 : 0)] = tree(d, list->kids[i], nesting + 1))) return NULL;
    if (count == 1) return types[0];
    AstType *t = make(d, TYPE_COMPOSITION);
    t->as.comp.types = types;
    t->as.comp.type_count = count;
    return t;
}

static AstType *bare_existential(Demangler *d, const Node *n, uint32_t nesting) {
    if (n->kind == N_PROTOCOLS) return composition(d, NULL, n, false, nesting);
    if (n->kind == N_CLASS_BOUND) return composition(d, NULL, n->kids[0], true, nesting);
    if (n->kind == N_WITH_SUPERCLASS) return composition(d, n->kids[0], n->kids[1], false, nesting);
    fail(d, "existential");
    return NULL;
}

static AstType *existential(Demangler *d, AstType *bare) {
    if (!bare || bare->kind == TYPE_ANY) return bare;
    if (bare->kind == TYPE_NAMED && sv_eq_cstr(bare->as.named.name.name, "AnyObject")) return bare;
    return unary(d, TYPE_EXISTENTIAL, bare);
}

/* `any P<A, B>`: the arguments are in the order of the requirements. */
static AstType *constrained_tree(Demangler *d, const Node *n, uint32_t nesting) {
    AstType *base = bare_existential(d, n->kids[0], nesting + 1);
    if (!base) return NULL;
    if (base->kind != TYPE_NAMED) { fail(d, "constrained composition"); return NULL; }
    AstType **args = ARENA_ALLOC_N(d->arena, AstType *, n->count);
    for (uint32_t i = 1; i < n->count; i++) {
        const Node *r = n->kids[i];
        if (r->op != 's') { fail(d, "requirement of an existential"); return NULL; }
        if (!(args[i - 1] = tree(d, r->kids[1], nesting + 1))) return NULL;
    }
    base->as.named.generic_args = args;
    base->as.named.generic_arg_count = n->count - 1;
    return unary(d, TYPE_EXISTENTIAL, base);
}

static AstType *metatype(Demangler *d, const Node *n, uint32_t nesting) {
    const Node *inner = n->kids[0];
    bool boxed = inner->kind == N_PROTOCOLS || inner->kind == N_CLASS_BOUND || inner->kind == N_WITH_SUPERCLASS;
    AstType *base = n->kind == N_EXISTENTIAL_METATYPE && boxed ? bare_existential(d, inner, nesting + 1) : tree(d, inner, nesting + 1);
    if (!base) return NULL;
    AstType *t = make(d, TYPE_METATYPE);
    t->as.metatype.base = base;
    t->as.metatype.is_protocol = n->kind == N_METATYPE && (boxed || inner->kind == N_CONSTRAINED || is_protocol(inner));
    return n->kind == N_EXISTENTIAL_METATYPE && base->kind != TYPE_ANY ? existential(d, t) : t;
}

static AstType *param_name(Demangler *d, const Node *n) {
    const char *name = d->names ? d->names->name(d->names->context, n->depth, n->index) : NULL;
    if (!name) { fail(d, "unknown type parameter"); return NULL; }
    if (strcmp(name, "Self") == 0) return make(d, TYPE_SELF);
    return make_named(d, NULL, sv_from_cstr(name));
}

static const char *specifier_word(char op) {
    switch (op) {
        case 'z': return "inout";
        case 'h': return "borrowing";
        case 'n': return "consuming";
        case 'i': return "isolated";
        case 'u': return "sending";
        case 't': return "_const";
        default: return "";
    }
}

static AstType *tree(Demangler *d, const Node *n, uint32_t nesting) {
    if (nesting > MAX_NESTING) { fail(d, "nested too deeply"); return NULL; }
    switch (n->kind) {
        case N_NOMINAL: return nominal_tree(d, n, nesting);
        case N_BOUND: return bound_tree(d, n, nesting);
        case N_BUILTIN: return make_named(d, make_named(d, NULL, sv_from_cstr("Builtin")), n->text);
        case N_PARAM: return param_name(d, n);
        case N_MEMBER: { AstType *b = tree(d, n->kids[0], nesting + 1); return b ? make_named(d, b, n->text) : NULL; }
        case N_TUPLE: return tuple_tree(d, n, nesting);
        case N_FUNC: return function_tree(d, n, nesting);
        case N_PROTOCOLS: case N_CLASS_BOUND: case N_WITH_SUPERCLASS: return existential(d, bare_existential(d, n, nesting));
        case N_CONSTRAINED: return constrained_tree(d, n, nesting);
        case N_METATYPE: case N_EXISTENTIAL_METATYPE: return metatype(d, n, nesting);
        case N_SPECIFIED: return attributed(d, param_tree(d, n->kids[0], nesting + 1), specifier_word(n->op));
        case N_DYNAMIC_SELF: return make(d, TYPE_SELF);
        case N_STORAGE: return tree(d, n->kids[0], nesting + 1);
        case N_PACK_EXPANSION: return unary(d, TYPE_PACK_EXPANSION, tree(d, n->kids[0], nesting + 1));
        case N_PACK_ELEMENT: return unary(d, TYPE_PACK_ELEMENT, tree(d, n->kids[0], nesting + 1));
        case N_INTEGER: return make_named(d, NULL, n->text);
        default: fail(d, "pack in a type"); return NULL;
    }
}

static const char unknown_type[] = "not a mangled type";

/* Labels of a function stand before its type: identifiers, `_` without one, `y` when there is none. */
static bool only_labels(const Demangler *d) {
    for (uint32_t i = 0; i + 1 < d->stack.count; i++) {
        Kind k = d->stack.items[i]->kind;
        if (k != N_LIST_END && k != N_FIRST && k != N_IDENT) return false;
    }
    return true;
}

/* The one type that the text stands for, or NULL. */
static const Node *read_type(Demangler *d) {
    if (!sv_starts_with_cstr(d->s, "$s") || d->s.len < 3) return NULL;
    d->pos = 2;
    if (d->s.ptr[d->s.len - 1] == 'D') d->s.len--;
    while (d->pos < d->s.len) {
        Node *n = step(d);
        if (!n) return NULL;
        push(d->arena, &d->stack, n);
    }
    const Node *last = top(d);
    if (!last || !is_type(last)) return NULL;
    return d->stack.count == 1 || (last->kind == N_FUNC && only_labels(d)) ? last : NULL;
}

AstType *sdk_demangle_type(Arena *arena, StrView mangled, const SdkParamNames *names, const char **why) {
    Demangler d = { .arena = arena, .s = mangled, .names = names };
    const Node *n = read_type(&d);
    AstType *t = n ? tree(&d, n, 0) : NULL;
    *why = t ? NULL : d.why ? d.why : unknown_type;
    return t;
}

StrView sdk_demangle_nominal(Arena *arena, StrView mangled) {
    Demangler d = { .arena = arena, .s = mangled };
    const Node *n = read_type(&d);
    if (n && n->kind == N_BOUND) n = n->kids[0];
    if (n && n->kind == N_NOMINAL) return sv_make(arena_copy_bytes(arena, mangled.ptr, n->end), n->end);
    if (!n || n->kind != N_PROTOCOLS || n->count != 1 || d.s.len < 5) return sv_empty();
    char *s = arena_copy_bytes(arena, d.s.ptr, d.s.len);     /* "$s4Test1P_p", where the type itself is "$s4Test1PP" */
    uint32_t len = d.s.len - 2;
    if (!n->kids[0]->standard) s[len++] = 'P';
    s[len] = 0;
    return sv_make(s, len);
}

StrView sdk_demangle_metatype(Arena *arena, StrView mangled) {
    if (mangled.len && mangled.ptr[mangled.len - 1] == 'D') mangled.len--;
    if (mangled.len < 4 || mangled.ptr[mangled.len - 1] != 'm') return sv_empty();
    mangled.len--;
    return sdk_demangle_nominal(arena, mangled);
}

/* ---- Printing ---- */

static void put(FILE *f, StrView s) { fwrite(s.ptr, 1, s.len, f); }

static void print_list(FILE *f, AstType *const *types, uint32_t count, const char *between) {
    for (uint32_t i = 0; i < count; i++) {
        if (i) fputs(between, f);
        sdk_print_type(f, types[i]);
    }
}

static void print_in_parens(FILE *f, const AstType *t) {
    bool simple = t->kind == TYPE_NAMED || t->kind == TYPE_ARRAY || t->kind == TYPE_DICT || t->kind == TYPE_TUPLE ||
                  t->kind == TYPE_OPTIONAL || t->kind == TYPE_SELF || t->kind == TYPE_ANY;
    if (!simple) fputc('(', f);
    sdk_print_type(f, t);
    if (!simple) fputc(')', f);
}

static void print_function(FILE *f, const AstType *t) {
    fputc('(', f);
    print_list(f, t->as.func.params, t->as.func.param_count, ", ");
    fputs(t->as.func.is_async ? ") async" : ")", f);
    if (t->as.func.is_throws) fputs(" throws", f);
    if (t->as.func.throws_type) { fputc('(', f); sdk_print_type(f, t->as.func.throws_type); fputc(')', f); }
    fputs(" -> ", f);
    sdk_print_type(f, t->as.func.ret_type);
}

static void print_attributed(FILE *f, const AstType *t) {
    for (uint32_t i = 0; i < t->as.attributed.specifier_count; i++) {
        StrView s = t->as.attributed.specifiers[i];
        put(f, s);
        fputs(sv_eq_cstr(s, "nonisolated") ? "(nonsending) " : " ", f);
    }
    for (uint32_t i = 0; i < t->as.attributed.attrs.count; i++) {
        put(f, t->as.attributed.attrs.items[i].name);
        put(f, t->as.attributed.attrs.items[i].raw_args);
        fputc(' ', f);
    }
    sdk_print_type(f, t->as.attributed.inner);
}

static void print_tuple(FILE *f, const AstType *t) {
    fputc('(', f);
    for (uint32_t i = 0; i < t->as.tuple.elem_count; i++) {
        if (i) fputs(", ", f);
        if (t->as.tuple.elems[i].label.len) { put(f, t->as.tuple.elems[i].label); fputs(": ", f); }
        sdk_print_type(f, t->as.tuple.elems[i].type);
    }
    fputc(')', f);
}

static void print_named(FILE *f, const AstType *t) {
    if (t->as.named.base) { print_in_parens(f, t->as.named.base); fputc('.', f); }
    put(f, t->as.named.name.name);
    if (!t->as.named.generic_arg_count) return;
    fputc('<', f);
    print_list(f, t->as.named.generic_args, t->as.named.generic_arg_count, ", ");
    fputc('>', f);
}

void sdk_print_type(FILE *f, const AstType *t) {
    switch (t->kind) {
        case TYPE_NAMED: print_named(f, t); return;
        case TYPE_OPTIONAL: print_in_parens(f, t->as.unary.inner); fputc('?', f); return;
        case TYPE_IUO: print_in_parens(f, t->as.unary.inner); fputc('!', f); return;
        case TYPE_ARRAY: fputc('[', f); sdk_print_type(f, t->as.unary.inner); fputc(']', f); return;
        case TYPE_DICT:
            fputc('[', f);
            sdk_print_type(f, t->as.dict.key);
            fputs(" : ", f);
            sdk_print_type(f, t->as.dict.value);
            fputc(']', f);
            return;
        case TYPE_TUPLE: print_tuple(f, t); return;
        case TYPE_FUNC: print_function(f, t); return;
        case TYPE_OPAQUE: fputs("some ", f); sdk_print_type(f, t->as.unary.inner); return;
        case TYPE_EXISTENTIAL: fputs("any ", f); sdk_print_type(f, t->as.unary.inner); return;
        case TYPE_COMPOSITION: print_list(f, t->as.comp.types, t->as.comp.type_count, " & "); return;
        case TYPE_ATTRIBUTED: print_attributed(f, t); return;
        case TYPE_METATYPE:
            print_in_parens(f, t->as.metatype.base);
            fputs(t->as.metatype.is_protocol ? ".Protocol" : ".Type", f);
            return;
        case TYPE_SUPPRESSED: fputc('~', f); sdk_print_type(f, t->as.unary.inner); return;
        case TYPE_PACK_EXPANSION: fputs("repeat ", f); sdk_print_type(f, t->as.unary.inner); return;
        case TYPE_PACK_ELEMENT: fputs("each ", f); sdk_print_type(f, t->as.unary.inner); return;
        case TYPE_SELF: fputs("Self", f); return;
        case TYPE_ANY: fputs("Any", f); return;
        case TYPE_INLINE_ARRAY: case TYPE_ERROR: fputs("<error>", f); return;
    }
}
