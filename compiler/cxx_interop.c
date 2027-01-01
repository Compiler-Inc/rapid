#include "cxx_interop.h"
#include "clang_import.h"

#include <ctype.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct CxxModule {
    CxxRecord *records;
    CxxEnum *enums;
    CxxFunction *functions;
    const char **namespaces;
    size_t record_count, enum_count, function_count, namespace_count;
    struct CpBody *bodies;
    size_t body_count;
    struct CpAlias *aliases;
    size_t alias_count;
    struct CxxBlock *blocks;
    struct CbSlot *slots;
    size_t capacity, occupied;
    CxxClangType *interfaces;
    size_t interface_count;
    bool failed;
};

static bool abi_layout_all(CxxModule *m);
static void *module_alloc(CxxModule *m, size_t bytes);

/* Every published string, token and declaration is owned by the module.
 * Growing a declaration array never invalidates a previously parsed name. */
typedef struct CxxBlock {
    struct CxxBlock *next;
    size_t used, capacity;
    max_align_t data[];
} CxxBlock;

typedef struct CpAlias {
    const char *name, *target;
} CpAlias;

static void *module_alloc(CxxModule *m, size_t bytes) {
    if (m->failed || bytes > SIZE_MAX - sizeof(CxxBlock) - sizeof(max_align_t)) {
        m->failed = true;
        return NULL;
    }
    size_t n = bytes ? (bytes - 1) / sizeof(max_align_t) + 1 : 1;
    CxxBlock *b = m->blocks;
    if (!b || b->capacity - b->used < n) {
        size_t capacity = n < 8192 / sizeof(max_align_t) ? 8192 / sizeof(max_align_t) : n;
        b = calloc(1, sizeof(*b) + capacity * sizeof(max_align_t));
        if (!b) {
            m->failed = true;
            return NULL;
        }
        b->next = m->blocks;
        b->capacity = capacity;
        m->blocks = b;
    }
    void *ptr = b->data + b->used;
    b->used += n;
    return ptr;
}

/* Reserve powers of two for a dense array with count elements. */
static void *cp_grow(CxxModule *m, void *items, size_t count, size_t size) {
    if (count && (count & (count - 1))) return items;
    if (count > SIZE_MAX / size / 2) {
        m->failed = true;
        return NULL;
    }
    void *p = module_alloc(m, (count ? count * 2 : 1) * size);
    if (p && count) memcpy(p, items, count * size);
    return p;
}

#define CP_PUSH(m, ptr, count, item) do { \
    void *cp_new = cp_grow((m), (ptr), (count), sizeof(*(ptr))); \
    if (cp_new) { (ptr) = cp_new; (ptr)[(count)++] = (item); } \
} while (0)

static const char *cp_copy(CxxModule *m, const char *p, size_t n) {
    char *s = module_alloc(m, n + 1);
    if (!s) return "";
    memcpy(s, p, n);
    return s;
}

static const char *cp_concat(CxxModule *m, const char *a, const char *sep, const char *b) {
    size_t n = strlen(a), k = strlen(sep), z = strlen(b);
    if (k >= SIZE_MAX - n || z >= SIZE_MAX - n - k) {
        m->failed = true;
        return "";
    }
    char *s = module_alloc(m, n + k + z + 1);
    if (!s) return "";
    memcpy(s, a, n);
    memcpy(s + n, sep, k);
    memcpy(s + n + k, b, z);
    return s;
}

static const char *cp_qualify(CxxModule *m, const char *owner, const char *name) {
    if (!strncmp(name, "::", 2)) return name + 2;
    return owner && *owner ? cp_concat(m, owner, "::", name) : name;
}

void cxx_free(CxxModule *m) {
    if (!m) return;
    CxxBlock *b = m->blocks;
    while (b) {
        CxxBlock *next = b->next;
        free(b);
        b = next;
    }
    free(m->slots);
    free(m);
}

size_t cxx_record_count(const CxxModule *m) { return m ? m->record_count : 0; }
size_t cxx_enum_count(const CxxModule *m) { return m ? m->enum_count : 0; }
size_t cxx_function_count(const CxxModule *m) { return m ? m->function_count : 0; }
size_t cxx_namespace_count(const CxxModule *m) { return m ? m->namespace_count : 0; }

const CxxRecord *cxx_record_at(const CxxModule *m, size_t i) {
    return m && i < m->record_count ? &m->records[i] : NULL;
}

const CxxEnum *cxx_enum_at(const CxxModule *m, size_t i) {
    return m && i < m->enum_count ? &m->enums[i] : NULL;
}

const CxxFunction *cxx_function_at(const CxxModule *m, size_t i) {
    return m && i < m->function_count ? &m->functions[i] : NULL;
}

const char *cxx_namespace_at(const CxxModule *m, size_t i) {
    return m && i < m->namespace_count ? m->namespaces[i] : NULL;
}

/* C and Objective-C imports are indexed by declaration kind. Selectors
 * have separate class and instance tables scoped to the declaring type. */
typedef enum CbKind {
    CB_TYPE, CB_RECORD, CB_ENUM, CB_CONSTANT, CB_FUNCTION,
    CB_CLASS, CB_PROTOCOL, CB_INSTANCE, CB_STATIC
} CbKind;

typedef struct CbSlot {
    const char *name;
    const CxxClangType *owner;
    const void *value;
    CbKind kind;
} CbSlot;

static CbSlot *cb_slot(CbSlot *slots, size_t capacity, CbKind kind,
                       const CxxClangType *owner, const char *name) {
    uint64_t hash = (UINT64_C(14695981039346656037) ^ (uintptr_t)owner) + kind;
    for (const unsigned char *s = (const unsigned char *)name; *s; ++s)
        hash = (hash ^ *s) * UINT64_C(1099511628211);
    hash ^= hash >> 32; /* mix aligned owner addresses into the low bits */
    size_t mask = capacity - 1;
    for (size_t i = (size_t)hash & mask;; i = (i + 1) & mask) {
        CbSlot *slot = &slots[i];
        if (!slot->name || (slot->owner == owner && slot->kind == kind &&
                            !strcmp(slot->name, name))) return slot;
    }
}

static const void *cb_find(const CxxModule *m, CbKind kind, const CxxClangType *owner,
                           const char *name) {
    if (!m || !m->slots || !name || !*name) return NULL;
    return cb_slot(m->slots, m->capacity, kind, owner, name)->value;
}

static void cb_bind(CxxModule *m, CbKind kind, const CxxClangType *owner, const char *name,
                    const void *value, bool replace) {
    if (m->failed || !name || !*name || !value) return;
    if (m->occupied >= m->capacity - m->capacity / 4) {
        if (m->capacity > SIZE_MAX / sizeof(CbSlot) / 2) { m->failed = true; return; }
        size_t capacity = m->capacity ? m->capacity * 2 : 128;
        CbSlot *slots = calloc(capacity, sizeof(*slots));
        if (!slots) { m->failed = true; return; }
        for (size_t i = 0; i < m->capacity; ++i) {
            CbSlot old = m->slots[i];
            if (old.name) *cb_slot(slots, capacity, old.kind, old.owner, old.name) = old;
        }
        free(m->slots);
        m->slots = slots;
        m->capacity = capacity;
    }
    CbSlot *entry = cb_slot(m->slots, m->capacity, kind, owner, name);
    if (!entry->name) ++m->occupied;
    else if (!replace) return;
    *entry = (CbSlot){name, owner, value, kind};
}

const CxxClangType *cxx_find_clang_type(const CxxModule *m, const char *name) {
    return cb_find(m, CB_TYPE, NULL, name);
}

const CxxClangConstant *cxx_find_clang_const(const CxxModule *m, const char *name) {
    return cb_find(m, CB_CONSTANT, NULL, name);
}

const CxxFunction *cxx_find_objc_method(const CxxModule *m, const char *name,
                                        const char *selector, bool is_class_method) {
    const CxxClangType *owner = cb_find(m, CB_CLASS, NULL, name);
    if (!owner) owner = cb_find(m, CB_PROTOCOL, NULL, name);
    if (!owner) {
        const CxxClangType *alias = cxx_find_clang_type(m, name);
        if (alias) owner = cb_find(m, CB_CLASS, NULL, alias->objc_bridge);
    }
    if (!owner || !selector || !*selector) return NULL;
    CbKind kind = is_class_method ? CB_STATIC : CB_INSTANCE;
    bool protocols = false;
    const CxxClangType *at = owner;
    for (size_t i = 0; at && i < m->interface_count; ++i) {
        const CxxFunction *f = cb_find(m, kind, at, selector);
        if (f) return f;
        if (at->protocol_count) protocols = true;
        at = cb_find(m, CB_CLASS, NULL, at->superclass);
    }
    if (!protocols) return NULL;

    /* Only a miss along the superclass chain needs a traversal. Visit each
     * inherited protocol once, even with diamonds or cyclic declarations. */
    const CxxClangType **queue = malloc(m->interface_count * sizeof(*queue));
    bool *seen = calloc(m->interface_count, sizeof(*seen));
    const CxxFunction *result = NULL;
    if (queue && seen) {
        size_t n = 1;
        queue[0] = owner;
        seen[owner - m->interfaces] = true;
        for (size_t i = 0; i < n && !result; ++i) {
            at = queue[i];
            if (at->is_protocol) result = cb_find(m, kind, at, selector);
            for (size_t j = 0; j <= at->protocol_count; ++j) {
                const CxxClangType *next = j == at->protocol_count ?
                    cb_find(m, CB_CLASS, NULL, at->superclass) :
                    cb_find(m, CB_PROTOCOL, NULL, at->protocols[j]);
                if (next && !seen[next - m->interfaces]) {
                    seen[next - m->interfaces] = true;
                    queue[n++] = next;
                }
            }
        }
    }
    free(queue);
    free(seen);
    return result;
}

static bool cp_name_eq(const char *a, const char *b) {
    if (!strncmp(b, "::", 2)) b += 2;
    while (*a || *b) {
        while (isspace((unsigned char)*a)) a++;
        while (isspace((unsigned char)*b)) b++;
        if (*a != *b) return false;
        if (!*a) break;
        a++;
        b++;
    }
    return true;
}

const CxxRecord *cxx_find_record(const CxxModule *m, const char *name) {
    if (!m || !name) return NULL;
    if (m->slots) return cb_find(m, CB_RECORD, NULL, !strncmp(name, "::", 2) ? name + 2 : name);
    for (size_t i = 0; i < m->record_count; i++)
        if (cp_name_eq(m->records[i].qualified_name, name)) return &m->records[i];
    return NULL;
}

const CxxEnum *cxx_find_enum(const CxxModule *m, const char *name) {
    if (!m || !name) return NULL;
    if (m->slots) return cb_find(m, CB_ENUM, NULL, !strncmp(name, "::", 2) ? name + 2 : name);
    for (size_t i = 0; i < m->enum_count; i++)
        if (cp_name_eq(m->enums[i].qualified_name, name)) return &m->enums[i];
    return NULL;
}

const CxxFunction *cxx_find_function(const CxxModule *m, const char *name, size_t overload) {
    if (!m || !name) return NULL;
    if (m->slots && !overload)
        return cb_find(m, CB_FUNCTION, NULL, !strncmp(name, "::", 2) ? name + 2 : name);
    for (size_t i = 0; i < m->function_count; i++) {
        const CxxFunction *f = &m->functions[i];
        if ((cp_name_eq(f->qualified_name, name) ||
             (m->slots && !f->is_objc && !strcmp(f->swift_name, name))) && !overload--)
            return f;
    }
    return NULL;
}

typedef struct CpToken {
    const char *text;
    size_t pair;
} CpToken;

typedef struct CpBody {
    size_t record, start, end;
    CpToken *tokens;
} CpBody;

typedef struct CpParser {
    CxxModule *m;
    CpToken *tokens;
    size_t count;
} CpParser;

typedef struct CpScope {
    const char *path;
    size_t record;
    CxxAccess access;
    bool c_linkage;
} CpScope;

typedef struct CpTemplate {
    const char **params;
    size_t count;
} CpTemplate;

static bool cp_word(char c) {
    return isalnum((unsigned char)c) || c == '_' || (unsigned char)c >= 128;
}

static bool cp_id(const char *s) {
    return cp_word(*s) && !isdigit((unsigned char)*s);
}

static const char *cp_at(const CpParser *p, size_t i) {
    return i < p->count ? p->tokens[i].text : "";
}

static bool cp_is(const CpParser *p, size_t i, const char *s) {
    return !strcmp(cp_at(p, i), s);
}

static void cp_lex(CpParser *p, const char *s, size_t length) {
    size_t stack = SIZE_MAX;
    for (size_t i = 0; i < length && !p->m->failed;) {
        size_t start = i;
        char c = s[i++];
        if (isspace((unsigned char)c)) continue;
        if (c == '#' || (c == '/' && i < length && s[i] == '/')) {
            while (i < length) {
                if (s[i++] == '\n' && s[i - 2] != '\\') break;
            }
            continue;
        }
        if (c == '/' && i < length && s[i] == '*') {
            i++;
            while (i + 1 < length && !(s[i] == '*' && s[i + 1] == '/')) i++;
            if (i + 1 >= length) { p->m->failed = true; break; }
            i += 2;
            continue;
        }
        if (c == '\'' || c == '"') {
            while (i < length && s[i] != c) {
                if (s[i] == '\\' && i + 1 < length) i++;
                i++;
            }
            if (i == length) { p->m->failed = true; break; }
            i++;
        } else if (cp_word(c)) {
            while (i < length && (cp_word(s[i]) || (isdigit((unsigned char)c) && s[i] == '\''))) i++;
        } else if (c == '.' && i + 1 < length && s[i] == '.' && s[i + 1] == '.') {
            i += 2;
        } else if (i < length && ((c == ':' && s[i] == ':') || (c == '&' && s[i] == '&') ||
                                   (c == '-' && s[i] == '>'))) i++;
        CpToken token = {cp_copy(p->m, s + start, i - start), SIZE_MAX};
        if (c == '(' || c == '{' || c == '[') {
            token.pair = stack;
            stack = p->count;
        } else if (c == ')' || c == '}' || c == ']') {
            char open = c == ')' ? '(' : c == '}' ? '{' : '[';
            if (stack == SIZE_MAX || cp_at(p, stack)[0] != open) { p->m->failed = true; break; }
            token.pair = stack;
            stack = p->tokens[stack].pair;
            p->tokens[token.pair].pair = p->count;
        }
        CP_PUSH(p->m, p->tokens, p->count, token);
    }
    if (stack != SIZE_MAX) p->m->failed = true;
}

static size_t cp_after(const CpParser *p, size_t i, size_t end) {
    size_t close = p->tokens[i].pair;
    if (close > i && close < end) return close + 1;
    if (cp_is(p, i, "<")) {
        size_t depth = 1;
        for (size_t j = i + 1; j < end; j++) {
            if (cp_is(p, j, "<")) depth++;
            else if (cp_is(p, j, ">") && !--depth) return j + 1;
            else if (cp_is(p, j, ";")) break;
            else if (p->tokens[j].pair > j && p->tokens[j].pair < end)
                j = p->tokens[j].pair;
        }
    }
    return i + 1;
}

static size_t cp_until(const CpParser *p, size_t i, size_t end, const char *token) {
    while (i < end && !cp_is(p, i, token)) i = cp_after(p, i, end);
    return i;
}

static const char *cp_join(CpParser *p, size_t start, size_t end) {
    size_t n = 1;
    for (size_t i = start; i < end; i++) n += strlen(cp_at(p, i)) + 1;
    char *s = module_alloc(p->m, n);
    if (!s) return "";
    char *q = s;
    for (size_t i = start; i < end; i++) {
        const char *t = cp_at(p, i);
        if (q != s && cp_word(*t) && (cp_word(q[-1]) || q[-1] == '>' || q[-1] == '*'))
            *q++ = ' ';
        size_t size = strlen(t);
        memcpy(q, t, size);
        q += size;
    }
    return s;
}

static bool cp_builtin(const char *s) {
    static const char *const words[] = {
        "const", "volatile", "unsigned", "signed", "long", "short", "void",
        "char", "int", "float", "double", "wchar_t", "bool", "char8_t", "char16_t",
        "char32_t", "auto", "__int128", "decltype", "restrict", "__restrict"
    };
    for (size_t i = 0; i < sizeof(words) / sizeof(*words); i++)
        if (!strcmp(words[i], s)) return true;
    return false;
}

static const char *cp_resolve(CxxModule *m, const char *scope, const char *name) {
    if (cp_builtin(name) || !cp_id(name) || !strncmp(name, "std::", 5)) return name;
    const char *owner = scope;
    for (;;) {
        const char *candidate = cp_qualify(m, owner, name);
        for (size_t i = m->alias_count; i; i--)
            if (!strcmp(candidate, m->aliases[i - 1].name)) return m->aliases[i - 1].target;
        if (cxx_find_record(m, candidate) || cxx_find_enum(m, candidate)) return candidate;
        if (!owner || !*owner) break;
        const char *colon = strrchr(owner, ':');
        if (!colon) owner = "";
        else owner = cp_copy(m, owner, (size_t)(colon - owner) - 1);
    }
    static const char *const aliases[][2] = {
        {"int8_t","signed char"}, {"uint8_t","unsigned char"}, {"int16_t","short"},
        {"uint16_t","unsigned short"}, {"int32_t","int"}, {"uint32_t","unsigned int"},
        {"int64_t","long long"}, {"uint64_t","unsigned long long"}, {"intptr_t","long"},
        {"uintptr_t","unsigned long"}, {"size_t","unsigned long"}, {"ptrdiff_t","long"}
    };
    for (size_t i = 0; i < sizeof(aliases) / sizeof(*aliases); i++)
        if (!strcmp(name, aliases[i][0])) return aliases[i][1];
    return name;
}

typedef struct CpText {
    char *data;
    size_t len, cap;
} CpText;

static void cp_put(CxxModule *m, CpText *s, const char *piece, size_t n) {
    if (!n || m->failed) return;
    if (n >= SIZE_MAX - s->len) { m->failed = true; return; }
    size_t need = s->len + n + 1;
    if (s->cap < need) {
        size_t cap = need < 32 ? 32 : need;
        if (s->cap && s->cap <= SIZE_MAX / 2 && cap < s->cap * 2) cap = s->cap * 2;
        char *next = module_alloc(m, cap);
        if (!next) return;
        if (s->len) memcpy(next, s->data, s->len);
        s->data = next;
        s->cap = cap;
    }
    memcpy(s->data + s->len, piece, n);
    s->len += n;
}

static const char *cp_type(CpParser *p, const char *scope, size_t start, size_t end) {
    CpText out = {0};
    for (size_t i = start; i < end;) {
        const char *piece = cp_at(p, i);
        if (!strcmp(piece, "struct") || !strcmp(piece, "class") || !strcmp(piece, "enum") ||
            !strcmp(piece, "typename") || !strcmp(piece, "register") || !strcmp(piece, "mutable")) {
            i++;
            continue;
        }
        if (cp_id(piece)) {
            size_t first = i++;
            while (i + 1 < end && cp_is(p, i, "::") && cp_id(cp_at(p, i + 1))) i += 2;
            if (i > first + 1) piece = cp_join(p, first, i);
            piece = cp_resolve(p->m, scope, piece);
        } else i++;
        if (out.len && cp_word(*piece)) {
            char last = out.data[out.len - 1];
            if (cp_word(last) || last == '>' || last == '*') cp_put(p->m, &out, " ", 1);
        }
        cp_put(p->m, &out, piece, strlen(piece));
    }
    return out.data ? out.data : "";
}

static void cp_alias(CpParser *p, const char *scope, const char *name, const char *target) {
    CpAlias a = {cp_qualify(p->m, scope, name), target};
    CP_PUSH(p->m, p->m->aliases, p->m->alias_count, a);
}

static uint64_t cp_number(const char *s) {
    if (*s == '\'') return (unsigned char)s[1];
    unsigned base = 10;
    if (s[0] == '0') {
        base = 8;
        if (s[1] == 'x' || s[1] == 'X') { base = 16; s += 2; }
        else if (s[1] == 'b' || s[1] == 'B') { base = 2; s += 2; }
    }
    uint64_t result = 0;
    for (; *s; s++) {
        if (*s == '\'') continue;
        if (!isxdigit((unsigned char)*s)) break;
        unsigned n = isdigit((unsigned char)*s) ? *s - '0' : tolower((unsigned char)*s) - 'a' + 10;
        if (n >= base) break;
        result = result * base + n;
    }
    return result;
}

static uint64_t cp_constant(CpParser *p, const CxxEnum *e, size_t a, size_t b, unsigned depth) {
    if (a >= b || depth > 64) return 0;
    if (cp_is(p, a, "(") && p->tokens[a].pair == b - 1)
        return cp_constant(p, e, a + 1, b - 1, depth + 1);
    size_t op = b;
    int rank = 9;
    for (size_t i = a; i < b; i++) {
        if (p->tokens[i].pair > i && p->tokens[i].pair < b) { i = p->tokens[i].pair; continue; }
        if (i == a) continue;
        const char *token = cp_at(p, i);
        if (token[1]) continue;
        char c = token[0];
        int r = c == '|' ? 1 : c == '^' ? 2 : c == '&' ? 3 :
                c == '<' || c == '>' ? 4 : c == '+' || c == '-' ? 5 :
                c == '*' || c == '/' || c == '%' ? 6 : 10;
        if (r <= rank) { op = i; rank = r; }
        if (r == 4 && cp_is(p, i + 1, token)) i++;
    }
    if (op != b) {
        uint64_t l = cp_constant(p, e, a, op, depth + 1);
        uint64_t r = cp_constant(p, e, op + (rank == 4 ? 2 : 1), b, depth + 1);
        switch (*cp_at(p, op)) {
            case '|': return l | r;
            case '^': return l ^ r;
            case '&': return l & r;
            case '<': return r < 64 ? l << r : 0;
            case '>': return r < 64 ? l >> r : 0;
            case '+': return l + r;
            case '-': return l - r;
            case '*': return l * r;
            case '/': return r ? l / r : 0;
            case '%': return r ? l % r : 0;
        }
    }
    if (cp_is(p, a, "-")) return 0 - cp_constant(p, e, a + 1, b, depth + 1);
    if (cp_is(p, a, "~")) return ~cp_constant(p, e, a + 1, b, depth + 1);
    if (cp_is(p, a, "+")) return cp_constant(p, e, a + 1, b, depth + 1);
    if (e) {
        for (size_t i = 0; i < e->case_count; i++)
            if (!strcmp(e->cases[i].name, cp_at(p, b - 1))) return (uint64_t)e->cases[i].value;
    }
    return cp_number(cp_at(p, a));
}

static size_t cp_enum(CpParser *p, CpScope scope, size_t i, size_t end) {
    CxxEnum e = {0};
    e.is_scoped = cp_is(p, i, "class") || cp_is(p, i, "struct");
    if (e.is_scoped) i++;
    if (cp_id(cp_at(p, i))) e.name = cp_at(p, i++);
    e.underlying_type = "int";
    if (cp_is(p, i, ":")) {
        size_t a = ++i;
        while (i < end && !cp_is(p, i, "{") && !cp_is(p, i, ";")) i++;
        e.underlying_type = cp_type(p, scope.path, a, i);
    }
    if (i >= end || !cp_is(p, i, "{")) return i;
    size_t close = p->tokens[i].pair;
    uint64_t next = 0;
    for (i++; i < close;) {
        size_t stop = i;
        while (stop < close && !cp_is(p, stop, ",")) {
            if (cp_is(p, stop, "(")) stop = p->tokens[stop].pair;
            stop++;
        }
        if (cp_id(cp_at(p, i))) {
            if (cp_is(p, i + 1, "=")) next = cp_constant(p, &e, i + 2, stop, 0);
            CxxEnumCase item = {.name = cp_at(p, i), .value = (int64_t)next, .uvalue = next};
            ++next;
            CP_PUSH(p->m, e.cases, e.case_count, item);
        }
        i = stop + 1;
    }
    i = close + 1;
    if (!e.name && cp_id(cp_at(p, i))) e.name = cp_at(p, i++);
    if (e.name) {
        e.qualified_name = cp_qualify(p->m, scope.path, e.name);
        CP_PUSH(p->m, p->m->enums, p->m->enum_count, e);
    }
    return i;
}

/* DECLARATOR PARSERS */

/* In "const T *x, y" the declaration specifiers are shared, but the
 * indirection and array suffixes belong to each individual declarator. */
typedef struct CpDeclarator {
    const char *base, *name, *type;
    size_t array_count;
} CpDeclarator;

static bool cp_decl_has_name(CpParser *p, size_t i, size_t end, bool shared) {
    if (i >= end) return false;
    const char *last = cp_at(p, end - 1);
    if (!cp_id(last) || cp_builtin(last) || (i + 1 < end && cp_is(p, end - 2, "::")))
        return false;
    if (shared) return true;
    /* An unnamed parameter such as "const Widget" has no preceding type. */
    for (; i + 1 < end; i++) {
        if (cp_is(p, i, "const") || cp_is(p, i, "volatile") || cp_is(p, i, "mutable") ||
            cp_is(p, i, "class") || cp_is(p, i, "struct") || cp_is(p, i, "enum") ||
            cp_is(p, i, "typename") || cp_is(p, i, "register") || cp_is(p, i, "::")) continue;
        return true;
    }
    return false;
}

static CpDeclarator cp_declarator(CpParser *p, const char *scope, size_t i, size_t end,
                                   const char *base, bool parameter) {
    CpDeclarator d = {.base = base, .name = "", .type = ""};
    while (i + 1 < end && cp_is(p, i, "[") && cp_is(p, i + 1, "["))
        i = cp_after(p, i, end);
    size_t stop = i, ptr = end;
    while (stop < end) {
        if (cp_is(p, stop, "{") || cp_is(p, stop, "[") || cp_is(p, stop, ":")) break;
        if (ptr == end && (cp_is(p, stop, "*") || cp_is(p, stop, "&") || cp_is(p, stop, "&&")))
            ptr = stop;
        /* Remove the identifier from a parenthesized function pointer or
         * array reference without dropping its parameter list or bound. */
        if (cp_is(p, stop, "(") && stop + 1 < end && (cp_is(p, stop + 1, "*") ||
            cp_is(p, stop + 1, "&") || cp_is(p, stop + 1, "&&"))) {
            size_t close = cp_after(p, stop, end) - 1;
            if (close <= stop + 1) return d;
            if (!base) d.base = cp_type(p, scope, i, stop);
            size_t name = close;
            if (cp_decl_has_name(p, stop + 2, close, true)) d.name = cp_at(p, --name);
            const char *prefix = cp_concat(p->m, d.base, "", cp_type(p, scope, stop, name));
            d.type = cp_concat(p->m, prefix, "", cp_type(p, scope, close, end));
            return d;
        }
        stop = cp_after(p, stop, end);
    }
    size_t type_end = stop;
    if (cp_decl_has_name(p, i, stop, base != NULL)) d.name = cp_at(p, --type_end);
    if (!base) {
        if (ptr > type_end) ptr = type_end;
        d.base = cp_type(p, scope, i, ptr);
        i = ptr;
    }
    if (stop < end && cp_is(p, stop, ":")) return d; /* unsupported bit field */
    d.type = i < type_end ? cp_concat(p->m, d.base, "", cp_type(p, scope, i, type_end)) : d.base;
    if (stop >= end || !cp_is(p, stop, "[") || cp_is(p, stop + 1, "[")) return d;

    if (parameter) {
        /* Only the outermost dimension decays in a parameter. */
        size_t next = cp_after(p, stop, end);
        if (next < end && cp_is(p, next, "["))
            d.type = cp_concat(p->m, d.type, "(*)", cp_join(p, next, end));
        else d.type = cp_concat(p->m, d.type, "", "*");
        return d;
    }

    size_t count = 1;
    while (stop < end && cp_is(p, stop, "[") && !cp_is(p, stop + 1, "[")) {
        size_t next = cp_after(p, stop, end);
        bool known = next > stop + 2;
        for (size_t j = stop + 1; j + 1 < next; j++)
            if (cp_id(cp_at(p, j))) known = false;
        uint64_t bound = known ? cp_constant(p, NULL, stop + 1, next - 1, 0) : 0;
        if (!bound || bound > INT64_MAX || bound > SIZE_MAX / count) {
            d.type = "";
            return d;
        }
        count *= (size_t)bound;
        stop = next;
    }
    d.array_count = count;
    return d;
}

static void cp_parameters(CpParser *p, CxxFunction *f, const char *scope, size_t i, size_t end) {
    if (i + 1 == end && cp_is(p, i, "void")) return;
    while (i < end && !p->m->failed) {
        size_t next = cp_until(p, i, end, ",");
        size_t stop = cp_until(p, i, next, "=");
        bool has_default = stop < next;
        if (stop > i && cp_is(p, stop - 1, "...")) {
            f->is_variadic = true;
            stop--;
        }
        if (i < stop) {
            CpDeclarator d = cp_declarator(p, scope, i, stop, NULL, true);
            CxxParam param = {.name = d.name, .type = d.type, .has_default = has_default};
            CP_PUSH(p->m, f->params, f->param_count, param);
        }
        i = next + 1;
    }
}

static void cp_fields(CpParser *p, CpScope scope, size_t i, size_t end, bool is_static,
                      size_t alignment) {
    if (scope.record >= p->m->record_count) return;
    const char *base = NULL;
    while (i < end && !p->m->failed) {
        size_t next = cp_until(p, i, end, ",");
        size_t stop = cp_until(p, i, next, "=");
        CpDeclarator d = cp_declarator(p, scope.path, i, stop, base, false);
        base = d.base;
        if (*d.name || !*d.type) {
            CxxRecord *record = &p->m->records[scope.record];
            CxxField field = {.name = d.name, .type = d.type, .access = scope.access,
                              .array_count = d.array_count, .requested_align = alignment,
                              .is_static = is_static,
                              .has_initializer = stop != next || cp_until(p, i, stop, "{") < stop};
            CP_PUSH(p->m, record->fields, record->field_count, field);
        }
        i = next + 1;
    }
}

/* END DECLARATORS */

static bool cp_same_signature(const CxxFunction *a, const CxxFunction *b) {
    if (a->param_count != b->param_count || a->is_const != b->is_const ||
        a->is_volatile != b->is_volatile || a->ref_qualifier != b->ref_qualifier ||
        a->is_variadic != b->is_variadic || strcmp(a->qualified_name, b->qualified_name)) return false;
    for (size_t j = 0; j < a->param_count; j++)
        if (strcmp(a->params[j].type, b->params[j].type)) return false;
    return true;
}

static void cp_add_function(CxxModule *m, size_t record, CxxFunction f) {
    for (size_t j = 0; j < m->function_count; j++)
        if (cp_same_signature(&m->functions[j], &f)) return;
    size_t index = m->function_count;
    CP_PUSH(m, m->functions, m->function_count, f);
    if (record != SIZE_MAX && !m->failed) {
        CxxRecord *owner = &m->records[record];
        CP_PUSH(m, owner->methods, owner->method_count, index);
    }
}

static const char *cp_basename(CxxModule *m, const char *name) {
    const char *lt = strchr(name, '<');
    return lt ? cp_copy(m, name, (size_t)(lt - name)) : name;
}

/* Walk backwards over a terminal template-id, including nested arguments. */
static size_t cp_name_start(CpParser *p, size_t start, size_t end) {
    if (end <= start) return start;
    size_t n = end - 1;
    if (cp_is(p, n, ">")) {
        size_t depth = 1;
        while (n > start && depth) {
            n--;
            if (cp_is(p, n, ">")) depth++;
            if (cp_is(p, n, "<")) depth--;
        }
        if (n > start) n--;
    }
    if (n > start && cp_is(p, n - 1, "~")) n--;
    return n;
}

static void cp_function(CpParser *p, CpScope scope, CpTemplate tmpl, CxxFunction f,
                        size_t start, size_t open, size_t end) {
    if (open <= start || p->tokens[open].pair >= end) return;
    CxxModule *m = p->m;
    size_t op = cp_until(p, start, open, "operator");
    size_t name = op < open ? op : cp_name_start(p, start, open);
    f.name = cp_join(p, name, open);
    size_t owner = name;
    while (owner >= start + 2 && cp_is(p, owner - 1, "::"))
        owner = cp_name_start(p, start, owner - 1);
    if (owner < name) {
        const char *prefix = cp_type(p, scope.path, owner, name - 1);
        const CxxRecord *r = cxx_find_record(m, prefix);
        if (r) {
            scope.record = (size_t)(r - m->records);
            scope.path = r->qualified_name;
        } else scope.path = cp_qualify(m, scope.path, prefix);
    }
    f.qualified_name = cp_qualify(m, scope.path, f.name);
    f.owner = scope.record == SIZE_MAX ? NULL : scope.path;
    f.kind = f.owner ? CXX_METHOD : CXX_FREE;
    if (f.owner) {
        const char *cls = cp_basename(m, m->records[scope.record].name);
        if (!strcmp(f.name, cls)) f.kind = CXX_CONSTRUCTOR;
        if (f.name[0] == '~') f.kind = CXX_DESTRUCTOR;
    }
    f.access = scope.access;
    f.is_extern_c = scope.c_linkage;
    f.template_params = tmpl.params;
    f.template_count = tmpl.count;
    f.is_dependent = tmpl.count || (f.owner && m->records[scope.record].template_count);
    f.vtable_slot = SIZE_MAX;
    f.return_type = start < owner ? cp_type(p, scope.path, start, owner) : "void";
    if (op < open && op + 1 < open && cp_id(cp_at(p, op + 1)) &&
        !cp_is(p, op + 1, "new") && !cp_is(p, op + 1, "delete")) {
        f.return_type = cp_type(p, scope.path, op + 1, open);
    }
    size_t close = p->tokens[open].pair;
    cp_parameters(p, &f, scope.path, open + 1, close);
    for (size_t i = close + 1; i < end; i = cp_after(p, i, end)) {
        if (cp_is(p, i, ":")) break;
        if (cp_is(p, i, "const")) f.is_const = true;
        if (cp_is(p, i, "volatile")) f.is_volatile = true;
        if (cp_is(p, i, "&")) f.ref_qualifier = CXX_LVALUE;
        if (cp_is(p, i, "&&")) f.ref_qualifier = CXX_RVALUE;
        if (cp_is(p, i, "noexcept"))
            f.is_noexcept = !(cp_is(p, i + 1, "(") && cp_is(p, i + 2, "false"));
        if (cp_is(p, i, "override")) f.is_virtual = f.is_override = true;
        if (cp_is(p, i, "=")) {
            f.is_defaulted = cp_is(p, i + 1, "default");
            f.is_deleted = cp_is(p, i + 1, "delete");
            if (cp_is(p, i + 1, "0")) f.is_pure = f.is_virtual = true;
            break;
        }
        if (cp_is(p, i, "->")) {
            f.return_type = cp_type(p, scope.path, i + 1, cp_until(p, i + 1, end, "="));
            break;
        }
    }
    if (strchr(f.name, '<') && op == open) {
        /* Explicit instantiations encode the dependent signature. */
        const char *primary = cp_qualify(m, scope.path, cp_basename(m, f.name));
        const CxxFunction *base = cxx_find_function(m, primary, 0);
        if (base && base->template_count && base->param_count == f.param_count) {
            f.template_params = base->template_params;
            f.template_count = base->template_count;
            f.template_pattern = base;
            f.is_dependent = false;
        }
    }
    cp_add_function(m, scope.record, f);
}

static size_t cp_attribute(CpParser *p, size_t i, size_t end, size_t *alignment) {
    if (cp_is(p, i, "[") && cp_is(p, i + 1, "[")) return cp_after(p, i, end);
    if (cp_is(p, i + 1, "(") && i + 1 < end &&
        (cp_is(p, i, "alignas") || cp_is(p, i, "__attribute__") || cp_is(p, i, "__declspec"))) {
        if (cp_is(p, i, "alignas") && alignment)
            *alignment = (size_t)cp_number(cp_at(p, i + 2));
        return cp_after(p, i + 1, end);
    }
    return i;
}

static size_t cp_member(CpParser *p, CpScope scope, CpTemplate tmpl,
                        size_t i, size_t end, size_t align) {
    CxxFunction f = {0};
    while (i < end) {
        const char *s = cp_at(p, i);
        size_t next = cp_attribute(p, i, end, &align);
        if (next != i) { i = next; continue; }
        if (!strcmp(s, "static")) f.is_static = true;
        else if (!strcmp(s, "virtual")) f.is_virtual = true;
        else if (!strcmp(s, "explicit") && cp_is(p, i + 1, "(")) i = p->tokens[i + 1].pair;
        else if (strcmp(s, "inline") && strcmp(s, "explicit") && strcmp(s, "constexpr") &&
                 strcmp(s, "consteval") && strcmp(s, "friend") && strcmp(s, "extern") &&
                 strcmp(s, "mutable") && strcmp(s, "constinit")) break;
        i++;
    }
    size_t start = i, open = end;
    bool init = false, equal = false, operator_name = false;
    while (i < end && !cp_is(p, i, ";")) {
        if (cp_is(p, i, "{") && open < end) {
            if (!init || !i || (!cp_id(cp_at(p, i - 1)) && !cp_is(p, i - 1, ">"))) break;
        }
        if (cp_is(p, i, ":") && open < end) init = true;
        if (cp_is(p, i, "operator") && open == end) operator_name = true;
        if (cp_is(p, i, "=") && !operator_name) equal = true;
        if (cp_is(p, i, "(") && !equal && open == end &&
            !cp_is(p, i - 1, "operator") && !cp_is(p, i - 1, "decltype") &&
            !cp_is(p, i - 1, "alignas") && !cp_is(p, i - 1, "__attribute__")) open = i;
        if (cp_is(p, i, "<") && operator_name && open == end) i++;
        else i = cp_after(p, i, end);
    }
    if (open < end) cp_function(p, scope, tmpl, f, start, open, i);
    else cp_fields(p, scope, start, i, f.is_static, align);
    return i < end ? cp_after(p, i, end) : end;
}

static void cp_scope(CpParser *p, CpScope scope, size_t i, size_t end, unsigned depth);

static bool cp_access(CpParser *p, size_t i, CxxAccess *out) {
    if (cp_is(p, i, "public")) *out = CXX_PUBLIC;
    else if (cp_is(p, i, "private")) *out = CXX_PRIVATE;
    else if (cp_is(p, i, "protected")) *out = CXX_PROTECTED;
    else return false;
    return true;
}

static size_t cp_record(CpParser *p, CpScope scope, CpTemplate tmpl, size_t i,
                        size_t end, unsigned depth, size_t align, bool is_typedef) {
    CxxModule *m = p->m;
    CxxRecord record = {.is_class = cp_is(p, i, "class"), .is_union = cp_is(p, i, "union"),
                        .template_params = tmpl.params, .template_count = tmpl.count};
    size_t start = i++;
    i = cp_attribute(p, i, end, &align);
    record.requested_align = align;
    if (i >= end) return end;
    if (cp_id(cp_at(p, i))) {
        size_t a = i++;
        if (i < end && cp_is(p, i, "<")) i = cp_after(p, i, end);
        record.name = cp_join(p, a, i);
    } else if (cp_is(p, i, "{") && cp_id(cp_at(p, p->tokens[i].pair + 1))) {
        record.name = cp_at(p, p->tokens[i].pair + 1);
    } else return cp_after(p, i, end);
    if (cp_is(p, i, "final")) i++;
    if (i < end && !cp_is(p, i, ":") && !cp_is(p, i, "{") && !cp_is(p, i, ";"))
        return cp_member(p, scope, tmpl, start, end, align);
    record.qualified_name = cp_qualify(m, scope.path, record.name);
    CxxAccess access = record.is_class ? CXX_PRIVATE : CXX_PUBLIC;
    if (cp_is(p, i, ":")) {
        i++;
        while (i < end && !cp_is(p, i, "{") && !cp_is(p, i, ";")) {
            CxxBase base = {.access = access};
            while (i < end) {
                if (cp_is(p, i, "virtual")) base.is_virtual = true;
                else if (!cp_access(p, i, &base.access)) break;
                i++;
            }
            size_t a = i;
            while (i < end && !cp_is(p, i, "{") && !cp_is(p, i, ",") && !cp_is(p, i, ";"))
                i = cp_after(p, i, end);
            base.name = cp_type(p, scope.path, a, i);
            if (i > a) CP_PUSH(m, record.bases, record.base_count, base);
            if (cp_is(p, i, ",")) i++;
        }
    }
    record.is_defined = i < end && cp_is(p, i, "{");
    const CxxRecord *prior = cxx_find_record(m, record.qualified_name);
    size_t index = m->record_count;
    if (!prior) CP_PUSH(m, m->records, m->record_count, record);
    else {
        index = (size_t)(prior - m->records);
        if (record.is_defined) m->records[index] = record;
    }
    if (m->failed || !record.is_defined) return i;
    size_t close = p->tokens[i].pair;
    if (tmpl.count) {
        CpBody body = {index, i + 1, close, p->tokens};
        CP_PUSH(m, m->bodies, m->body_count, body);
    }
    CpScope inner = {record.qualified_name, index, access, false};
    cp_scope(p, inner, i + 1, close, depth + 1);
    i = close + 1;
    if (is_typedef && i < end && cp_id(cp_at(p, i))) {
        cp_alias(p, scope.path, cp_at(p, i), record.qualified_name);
        i++;
    }
    return i;
}

static size_t cp_namespace(CpParser *p, CpScope scope, size_t i, size_t end, unsigned depth) {
    CxxModule *m = p->m;
    while (i < end && cp_id(cp_at(p, i))) {
        scope.path = cp_qualify(m, scope.path, cp_at(p, i++));
        bool known = false;
        for (size_t j = 0; j < m->namespace_count; j++)
            if (!strcmp(m->namespaces[j], scope.path)) known = true;
        if (!known) CP_PUSH(m, m->namespaces, m->namespace_count, scope.path);
        if (!cp_is(p, i, "::")) break;
        i++;
    }
    if (i >= end || !cp_is(p, i, "{")) return cp_until(p, i, end, ";");
    size_t close = p->tokens[i].pair;
    cp_scope(p, scope, i + 1, close, depth + 1);
    return close + 1;
}

static size_t cp_template(CpParser *p, CpTemplate *tmpl, size_t i, size_t end) {
    if (i >= end || !cp_is(p, i, "<")) return i;
    size_t after = cp_after(p, i, end);
    if (after == i + 1) { p->m->failed = true; return end; }
    for (i++; i < after - 1;) {
        size_t next = cp_until(p, i, after - 1, ",");
        size_t last = cp_until(p, i, next, "=");
        if (last > i && cp_id(cp_at(p, last - 1)))
            CP_PUSH(p->m, tmpl->params, tmpl->count, cp_at(p, last - 1));
        i = next + 1;
    }
    return after;
}

static void cp_scope(CpParser *p, CpScope scope, size_t i, size_t end, unsigned depth) {
    if (depth > 96) { p->m->failed = true; return; }
    while (i < end && !p->m->failed) {
        if (cp_is(p, i, ";")) { i++; continue; }
        if (cp_is(p, i + 1, ":") && cp_access(p, i, &scope.access)) { i += 2; continue; }
        size_t start = i, align = 0;
        CpScope current = scope;
        CpTemplate tmpl = {0};
        i = cp_attribute(p, i, end, &align);
        if (cp_is(p, i, "extern")) {
            i++;
            if (cp_is(p, i, "\"C\"") || cp_is(p, i, "\"C++\"")) {
                current.c_linkage = cp_is(p, i++, "\"C\"");
                if (i < end && cp_is(p, i, "{")) {
                    size_t close = p->tokens[i].pair;
                    cp_scope(p, current, i + 1, close, depth + 1);
                    i = close + 1;
                    continue;
                }
            }
        }
        if (cp_is(p, i, "template")) i = cp_template(p, &tmpl, i + 1, end);
        if (cp_is(p, i, "inline")) i++;
        bool td = cp_is(p, i, "typedef");
        if (td) i++;
        if (i >= end) break;
        if (cp_is(p, i, "namespace")) i = cp_namespace(p, current, i + 1, end, depth);
        else if (cp_is(p, i, "struct") || cp_is(p, i, "class") || cp_is(p, i, "union"))
            i = cp_record(p, current, tmpl, i, end, depth, align, td);
        else if (cp_is(p, i, "enum")) i = cp_enum(p, current, i + 1, end);
        else if (td || cp_is(p, i, "using") || cp_is(p, i, "static_assert")) {
            size_t stop = cp_until(p, i, end, ";");
            if (td && stop > i + 1) cp_alias(p, scope.path, cp_at(p, stop - 1),
                                             cp_type(p, scope.path, i, stop - 1));
            else if (cp_is(p, i, "using") && cp_is(p, i + 2, "=") && i + 3 < stop)
                cp_alias(p, scope.path, cp_at(p, i + 1), cp_type(p, scope.path, i + 3, stop));
            i = stop;
        } else i = cp_member(p, current, tmpl, i, end, align);
        if (i <= start) i = start + 1;
    }
}

/* Replay a primary class template with concrete arguments. Reusing the
 * declaration parser handles dependent fields, array bounds and methods in
 * exactly the same way as an explicitly written specialization. */
static void cp_specialize(CxxModule *m, const char *name) {
    const CxxRecord *existing = cxx_find_record(m, name);
    if (existing && existing->is_defined) return;
    const char *lt = strchr(name, '<');
    if (!lt || !lt[1]) return;
    const CxxRecord *primary = cxx_find_record(m, cp_basename(m, name));
    if (!primary || !primary->template_count) return;
    size_t key = (size_t)(primary - m->records);
    const CpBody *body = NULL;
    for (size_t i = 0; i < m->body_count; i++) {
        if (m->bodies[i].record == key) { body = &m->bodies[i]; break; }
    }
    if (!body) return;
    const char **args = module_alloc(m, primary->template_count * sizeof(*args));
    if (!args) return;
    size_t n = 0;
    const char *arg = lt + 1;
    unsigned depth = 0;
    for (const char *c = arg; *c; c++) {
        if (*c == '<') depth++;
        else if (*c == '>' && depth) depth--;
        else if ((*c == ',' || *c == '>') && !depth) {
            if (n >= primary->template_count || c == arg) return;
            args[n] = cp_copy(m, arg, (size_t)(c - arg));
            if (!strcmp(args[n], primary->template_params[n])) return;
            n++;
            arg = c + 1;
            if (*c == '>') break;
        }
    }
    if (n != primary->template_count) return;
    size_t count = body->end - body->start;
    CpParser sub = {.m = m, .count = count, .tokens = module_alloc(m, count * sizeof(CpToken))};
    if (!sub.tokens) return;
    for (size_t i = 0; i < count; i++) {
        CpToken token = body->tokens[body->start + i];
        if (token.pair != SIZE_MAX) token.pair -= body->start;
        for (size_t j = 0; j < n; j++) {
            if (!strcmp(token.text, primary->template_params[j])) { token.text = args[j]; break; }
        }
        sub.tokens[i] = token;
    }
    CxxRecord r = {.name = cp_concat(m, primary->name, "", lt), .qualified_name = name,
                   .is_class = primary->is_class, .is_union = primary->is_union,
                   .requested_align = primary->requested_align, .is_defined = true};
    for (size_t i = 0; i < primary->base_count; i++) {
        CxxBase base = primary->bases[i];
        for (size_t j = 0; j < n; j++)
            if (!strcmp(base.name, primary->template_params[j])) base.name = args[j];
        CP_PUSH(m, r.bases, r.base_count, base);
    }
    size_t idx = m->record_count;
    if (existing) {
        idx = (size_t)(existing - m->records);
        m->records[idx] = r;
    } else CP_PUSH(m, m->records, m->record_count, r);
    CpScope scope = {name, idx, r.is_class ? CXX_PRIVATE : CXX_PUBLIC, false};
    cp_scope(&sub, scope, 0, count, 1);
}

static void cp_materialize(CxxModule *m, const char *s) {
    if (!s) return;
    for (const char *i = s; *i; i++) {
        if (*i != '<') continue;
        const char *first = i, *end = i + 1;
        while (first > s && (cp_word(first[-1]) || first[-1] == ':')) first--;
        if (first == i) continue;
        size_t depth = 1;
        while (depth && *end) {
            if (*end == '<') depth++;
            else if (*end == '>') depth--;
            end++;
        }
        if (!depth) cp_specialize(m, cp_copy(m, first, (size_t)(end - first)));
    }
}

static void cp_specializations(CxxModule *m) {
    if (!m->body_count) return;
    size_t records = m->record_count, functions = m->function_count;
    for (size_t i = 0; i < records && !m->failed; i++) {
        CxxRecord r = m->records[i];
        if (r.template_count) continue;
        if (!r.is_defined) cp_materialize(m, r.qualified_name);
        for (size_t j = 0; j < r.field_count; j++) cp_materialize(m, r.fields[j].type);
        for (size_t j = 0; j < r.base_count; j++) cp_materialize(m, r.bases[j].name);
    }
    for (size_t i = 0; i < functions && !m->failed; i++) {
        CxxFunction f = m->functions[i];
        if (f.template_count) continue;
        cp_materialize(m, f.return_type);
        for (size_t j = 0; j < f.param_count; j++) cp_materialize(m, f.params[j].type);
    }
    size_t aliases = m->alias_count;
    for (size_t i = 0; i < aliases && !m->failed; i++) cp_materialize(m, m->aliases[i].target);
}

CxxModule *cxx_parse(const char *source, size_t length) {
    if (!source || length > PTRDIFF_MAX || memchr(source, 0, length)) return NULL;
    CxxModule *m = calloc(1, sizeof(*m));
    if (!m) return NULL;
    CpParser parser = {.m = m};
    cp_lex(&parser, source, length);
    CpScope global = {"", SIZE_MAX, CXX_PUBLIC, false};
    cp_scope(&parser, global, 0, parser.count, 0);
    if (!m->failed) cp_specializations(m);
    if (m->failed || !abi_layout_all(m)) {
        cxx_free(m);
        return NULL;
    }
    return m;
}

CxxModule *cxx_import_file(const char *path) {
    if (!path || !*path) return NULL;
    FILE *file = fopen(path, "rb");
    if (!file) return NULL;
    CxxModule *m = NULL;
    long n;
    if (!fseek(file, 0, SEEK_END) && (n = ftell(file)) >= 0 && !fseek(file, 0, SEEK_SET)) {
        char *source = malloc((size_t)n + 1);
        if (source && fread(source, 1, (size_t)n, file) == (size_t)n)
            m = cxx_parse(source, (size_t)n);
        free(source);
    }
    fclose(file);
    return m;
}

#undef CP_PUSH

/* Copy the importer's resolved declarations, including packed and bitfield
 * layouts. Running the C++ layout pass on them would lose those offsets. */
static const char *cb_text(CxxModule *m, StrView s) {
    if (!s.len) return "";
    if (!s.ptr || memchr(s.ptr, 0, s.len)) { m->failed = true; return ""; }
    return cp_copy(m, s.ptr, s.len);
}

static const char *cb_swift(CxxModule *m, const char *fallback, StrView renamed, bool refined) {
    if (renamed.len) return cb_text(m, renamed);
    if (!refined || !*fallback || !strncmp(fallback, "__", 2)) return fallback;
    return cp_concat(m, "__", "", fallback);
}

static void *cb_array(CxxModule *m, size_t count, size_t width, const void *source) {
    if (!count) return NULL;
    if (!source || count > SIZE_MAX / width) { m->failed = true; return NULL; }
    return module_alloc(m, count * width);
}

static CxxNullability cb_nullability(ClangNullability n) {
    if (n == CLANG_NONNULL) return CXX_NONNULL;
    if (n == CLANG_NULLABLE) return CXX_NULLABLE;
    return CXX_NULLABILITY_UNSPECIFIED;
}

/* Source spellings take precedence over secondary Swift lookup keys. */
static void cb_names(CxxModule *m, CbKind kind, const char *name, const char *swift, const void *item) {
    cb_bind(m, kind, NULL, name, item, true);
    if (strcmp(name, swift)) cb_bind(m, kind, NULL, swift, item, false);
}

static CxxClangType *cb_type(CxxModule *m, const char *name) {
    CxxClangType *t = (CxxClangType *)cb_find(m, CB_TYPE, NULL, name);
    if (t && !strcmp(t->name, name)) return t;
    t = module_alloc(m, sizeof(*t));
    if (!t) return NULL;
    t->name = t->c_target = t->swift_name = name;
    t->objc_bridge = t->superclass = t->swift_target = "";
    cb_bind(m, CB_TYPE, NULL, name, t, true);
    return t;
}

static void cb_records(CxxModule *m, const ClangModule *src) {
    m->records = cb_array(m, src->struct_count, sizeof(*m->records), src->structs);
    for (size_t i = 0; i < src->struct_count && !m->failed; ++i) {
        const ClangStruct *s = &src->structs[i];
        CxxRecord *r = &m->records[m->record_count++];
        r->name = r->qualified_name = cb_text(m, s->name);
        r->is_defined = s->is_defined;
        r->is_union = s->is_union;
        r->size = r->data_size = s->size;
        r->align = s->align;
        r->layout_known = s->is_defined && s->align;
        r->is_trivial = r->trivial_for_calls = true;
        r->is_refined_for_swift = s->is_refined_for_swift;
        r->swift_name = cb_swift(m, r->name, s->swift_name, r->is_refined_for_swift);
        cb_names(m, CB_RECORD, r->name, r->swift_name, r);
        CxxClangType *t = cb_type(m, r->name);
        if (!t) return;
        t->swift_name = r->swift_name;
        t->is_refined_for_swift = r->is_refined_for_swift;
        t->size = r->size;
        t->align = r->align;
        cb_bind(m, CB_TYPE, NULL, t->swift_name, t, false);
        r->fields = cb_array(m, s->field_count, sizeof(*r->fields), s->fields);
        for (size_t j = 0; j < s->field_count && !m->failed; ++j) {
            const ClangField *f = &s->fields[j];
            r->fields[r->field_count++] = (CxxField){
                .name = cb_text(m, f->name), .type = cb_text(m, f->c_type),
                .offset = f->byte_offset, .size = f->size, .align = f->align,
                .array_count = f->array_count, .is_array = f->is_array,
                .bit_offset = f->bit_offset, .bit_width = f->bit_width, .is_bitfield = f->is_bitfield,
                .swift_type = cb_text(m, f->swift_type), .nullability = cb_nullability(f->nullability)
            };
        }
    }
}

static void cb_enums(CxxModule *m, const ClangModule *src) {
    m->enums = cb_array(m, src->enum_count, sizeof(*m->enums), src->enums);
    for (size_t i = 0; i < src->enum_count && !m->failed; ++i) {
        const ClangEnum *in = &src->enums[i];
        CxxEnum *e = &m->enums[m->enum_count++];
        e->name = e->qualified_name = cb_text(m, in->name);
        e->underlying_type = cb_text(m, in->c_underlying_type);
        e->swift_underlying_type = cb_text(m, in->swift_underlying_type);
        e->swift_name = cb_swift(m, e->name, in->swift_name, in->is_refined_for_swift);
        e->is_options = in->is_options;
        e->is_typed_enum = in->is_typed_enum;
        e->is_extensible = in->is_extensible;
        e->is_refined_for_swift = in->is_refined_for_swift;
        cb_names(m, CB_ENUM, e->name, e->swift_name, e);
        CxxClangType *t = cb_type(m, e->name);
        if (!t) return;
        t->swift_name = e->swift_name;
        t->is_refined_for_swift = e->is_refined_for_swift;
        t->size = in->size;
        t->align = in->align;
        cb_bind(m, CB_TYPE, NULL, t->swift_name, t, false);
        e->cases = cb_array(m, in->case_count, sizeof(*e->cases), in->cases);
        for (size_t j = 0; j < in->case_count && !m->failed; ++j) {
            const ClangEnumCase *c = &in->cases[j];
            CxxEnumCase *item = &e->cases[e->case_count++];
            item->name = cb_text(m, c->name);
            item->value = c->value;
            item->uvalue = c->uvalue;
            item->is_unsigned = c->is_unsigned;
            item->raw_value_str = cb_text(m, c->raw_value_str);
            item->swift_name = cb_swift(m, item->name, c->swift_name, false);
        }
    }
}

static void cb_types(CxxModule *m, const ClangModule *src) {
    for (size_t i = 0; i < src->type_count && !m->failed; ++i) {
        const ClangType *in = &src->types[i];
        CxxClangType *t = cb_type(m, cb_text(m, in->name));
        if (!t) return;
        t->c_target = cb_text(m, in->c_target);
        t->swift_name = cb_swift(m, t->name, in->swift_name, false);
        t->swift_target = t->swift_name;
        t->size = in->size;
        t->align = in->align;
        t->is_class = in->kind == CLANG_TYPE_CLASS;
        t->is_protocol = in->kind == CLANG_TYPE_PROTOCOL;
        t->is_func_ptr = in->is_func_ptr;
        cb_bind(m, CB_TYPE, NULL, t->swift_name, t, false);
    }
    cb_records(m, src);
    cb_enums(m, src);
    for (size_t i = 0; i < src->typedef_count && !m->failed; ++i) {
        const ClangTypedef *in = &src->typedefs[i];
        CxxClangType *t = cb_type(m, cb_text(m, in->name));
        if (!t) return;
        t->c_target = cb_text(m, in->c_target);
        t->swift_target = cb_text(m, in->swift_target);
        t->objc_bridge = cb_text(m, in->objc_bridge);
        t->is_func_ptr = in->is_func_ptr;
        t->is_refined_for_swift |= in->is_refined_for_swift;
        if (in->swift_name.len || in->is_refined_for_swift)
            t->swift_name = cb_swift(m, t->name, in->swift_name, t->is_refined_for_swift);
        t->nullability = cb_nullability(in->nullability);
        t->array_count = in->array_count;
        if (in->size) t->size = in->size;
        if (in->align) t->align = in->align;
        cb_bind(m, CB_TYPE, NULL, t->swift_name, t, false);
        if (t->array_count || t->is_func_ptr || !strcmp(t->name, t->c_target)) continue;
        const void *record = cb_find(m, CB_RECORD, NULL, t->c_target);
        const void *enumeration = cb_find(m, CB_ENUM, NULL, t->c_target);
        if (record) cb_names(m, CB_RECORD, t->name, t->swift_name, record);
        if (enumeration && !in->is_typed_enum)
            cb_names(m, CB_ENUM, t->name, t->swift_name, enumeration);
    }
    for (size_t i = 0; i < src->const_count && !m->failed; ++i) {
        const ClangConst *in = &src->consts[i];
        CxxClangConstant *c = module_alloc(m, sizeof(*c));
        if (!c) return;
        c->name = cb_text(m, in->name);
        c->symbol = in->is_extern ? cp_concat(m, "_", "", c->name) : "";
        c->type = cb_text(m, in->c_type);
        c->value = cb_text(m, in->value);
        c->swift_name = cb_swift(m, c->name, in->swift_name, in->is_refined_for_swift);
        c->swift_type = cb_text(m, in->swift_type);
        c->nullability = cb_nullability(in->nullability);
        c->is_string = in->is_string;
        c->is_float = in->is_float;
        c->is_extern = in->is_extern;
        c->is_refined_for_swift = in->is_refined_for_swift;
        cb_names(m, CB_CONSTANT, c->name, c->swift_name, c);
        cb_bind(m, CB_CONSTANT, NULL, c->symbol, c, false);
    }
}

static CxxParam *cb_parameters(CxxModule *m, const ClangParam *src, size_t count) {
    CxxParam *params = cb_array(m, count, sizeof(*params), src);
    for (size_t i = 0; i < count && !m->failed; ++i) {
        params[i] = (CxxParam){
            .name = cb_text(m, src[i].name), .type = cb_text(m, src[i].c_type),
            .swift_type = cb_text(m, src[i].swift_type), .nullability = cb_nullability(src[i].nullability)
        };
    }
    return params;
}

static void cb_functions(CxxModule *m, const ClangModule *src) {
    for (size_t i = 0; i < src->func_count && !m->failed; ++i) {
        const ClangFunc *in = &src->funcs[i];
        if (in->is_static) continue;
        CxxFunction *f = &m->functions[m->function_count++];
        f->name = f->qualified_name = cb_text(m, in->name);
        f->symbol = in->mangled_sym.len ? cb_text(m, in->mangled_sym) : cp_concat(m, "_", "", f->name);
        f->owner = f->selector = "";
        f->kind = CXX_FREE;
        f->is_extern_c = true;
        f->is_variadic = in->is_variadic;
        f->is_refined_for_swift = in->is_refined_for_swift;
        f->swift_name = cb_swift(m, f->name, in->swift_name, f->is_refined_for_swift);
        f->return_type = cb_text(m, in->c_return_type);
        f->swift_return_type = cb_text(m, in->swift_return_type);
        f->return_nullability = cb_nullability(in->return_nullability);
        f->params = cb_parameters(m, in->params, in->param_count);
        f->param_count = in->param_count;
        f->vtable_slot = SIZE_MAX;
        cb_names(m, CB_FUNCTION, f->name, f->swift_name, f);
        cb_bind(m, CB_FUNCTION, NULL, f->symbol, f, false);
    }
}

static void cb_method(CxxModule *m, const CxxClangType *owner, const ClangObjCMethod *in,
                      bool getter, bool setter) {
    const char *selector = cb_text(m, in->selector);
    if (!*selector) return;
    CbKind kind = in->is_class_method ? CB_STATIC : CB_INSTANCE;
    const CxxFunction *prior = cb_find(m, kind, owner, selector);
    if (prior && !strcmp(prior->selector, selector)) {
        /* A header can declare the accessor explicitly as well. Preserve
         * its signature and fill any missing property annotations. */
        if (!getter && !setter) return;
        CxxFunction *f = &m->functions[prior - m->functions];
        f->is_property_getter |= getter;
        f->is_property_setter |= setter;
        f->is_optional |= in->is_optional;
        f->is_refined_for_swift |= in->is_refined_for_swift;
        if (getter && !f->return_nullability)
            f->return_nullability = cb_nullability(in->return_nullability);
        if (setter && f->param_count == 1 && !f->params[0].nullability)
            f->params[0].nullability = cb_nullability(in->params[0].nullability);
        const char *alias = cb_swift(m, selector, in->swift_name, in->is_refined_for_swift);
        if (!strcmp(f->swift_name, selector)) f->swift_name = alias;
        cb_bind(m, kind, owner, alias, f, false);
        return;
    }

    CxxFunction *f = &m->functions[m->function_count++];
    f->name = f->selector = selector;
    f->owner = owner->name;
    f->qualified_name = cp_qualify(m, f->owner, selector);
    f->symbol = "_objc_msgSend";
    f->kind = CXX_METHOD;
    f->is_static = in->is_class_method;
    f->is_objc = true;
    f->is_property_getter = getter;
    f->is_property_setter = setter;
    f->is_optional = in->is_optional;
    f->is_variadic = in->is_variadic;
    f->is_refined_for_swift = in->is_refined_for_swift;
    f->swift_name = cb_swift(m, selector, in->swift_name, f->is_refined_for_swift);
    f->return_type = cb_text(m, in->c_return_type);
    f->swift_return_type = cb_text(m, in->swift_return_type);
    f->return_nullability = cb_nullability(in->return_nullability);
    f->params = cb_parameters(m, in->params, in->param_count);
    f->param_count = in->param_count;
    f->vtable_slot = SIZE_MAX;
    cb_bind(m, kind, owner, selector, f, true);
    cb_bind(m, kind, owner, f->swift_name, f, false);
    cb_bind(m, CB_FUNCTION, NULL, f->qualified_name, f, false);
    if (strcmp(f->swift_name, selector))
        cb_bind(m, CB_FUNCTION, NULL, cp_qualify(m, f->owner, f->swift_name), f, false);
}

static void cb_property(CxxModule *m, const CxxClangType *owner, const ClangObjCProperty *p) {
    if (!p->name.len) return;
    if (!p->name.ptr) { m->failed = true; return; }
    ClangObjCMethod accessor = {
        .selector = p->getter_name.len ? p->getter_name : p->name,
        .c_return_type = p->c_type, .swift_return_type = p->swift_type,
        .swift_name = p->swift_name.len ? p->swift_name : p->name,
        .return_nullability = p->is_nullable ? CLANG_NULLABLE : p->nullability,
        .is_class_method = p->is_class_prop, .is_optional = p->is_optional,
        .is_refined_for_swift = p->is_refined_for_swift
    };
    if (!p->swift_name.len && p->is_refined_for_swift)
        accessor.swift_name = sv_from_cstr(cb_swift(m, cb_text(m, p->name), p->swift_name, true));
    cb_method(m, owner, &accessor, true, false);
    if (p->is_readonly || m->failed) return;
    ClangParam value = {.name = p->name, .c_type = p->c_type, .swift_type = p->swift_type,
                        .nullability = accessor.return_nullability};
    accessor.params = &value;
    accessor.param_count = 1;
    accessor.selector = p->setter_name;
    if (!accessor.selector.len) {
        size_t n = p->name.len;
        if (n > UINT32_MAX - 4) { m->failed = true; return; }
        char *s = module_alloc(m, n + 5);
        if (!s) return;
        memcpy(s, "set", 3);
        memcpy(s + 3, p->name.ptr, n);
        s[3] = (char)toupper((unsigned char)s[3]);
        s[n + 3] = ':';
        accessor.selector = sv_make(s, (uint32_t)n + 4);
    }
    accessor.c_return_type = sv_from_cstr("void");
    accessor.swift_return_type = sv_from_cstr("Void");
    accessor.return_nullability = CLANG_NULLABILITY_UNSPECIFIED;
    cb_method(m, owner, &accessor, false, true);
}

static void cb_interfaces(CxxModule *m, const ClangModule *src) {
    m->interfaces = cb_array(m, src->interface_count, sizeof(*m->interfaces), src->interfaces);
    for (size_t i = 0; i < src->interface_count && !m->failed; ++i) {
        const ClangObjCInterface *in = &src->interfaces[i];
        CxxClangType *t = &m->interfaces[m->interface_count++];
        t->name = t->c_target = cb_text(m, in->name);
        t->swift_name = cb_swift(m, t->name, in->swift_name, in->is_refined_for_swift);
        t->swift_target = t->swift_name;
        t->objc_bridge = "";
        t->is_refined_for_swift = in->is_refined_for_swift;
        t->is_protocol = in->is_protocol;
        t->is_class = !in->is_protocol;
        t->superclass = cb_text(m, in->superclass);
        t->size = t->align = 8;
        const char **protocols = cb_array(m, in->protocol_count, sizeof(*protocols), in->protocols);
        for (size_t j = 0; j < in->protocol_count && !m->failed; ++j)
            protocols[t->protocol_count++] = cb_text(m, in->protocols[j]);
        t->protocols = protocols;
        cb_names(m, t->is_protocol ? CB_PROTOCOL : CB_CLASS, t->name, t->swift_name, t);
        if (!t->is_protocol || !cb_find(m, CB_CLASS, NULL, t->name)) {
            /* Replace the provisional type for forward declarations under
             * both names, without shadowing a different source spelling. */
            const CxxClangType *old = cxx_find_clang_type(m, t->swift_name);
            cb_bind(m, CB_TYPE, NULL, t->name, t, true);
            cb_bind(m, CB_TYPE, NULL, t->swift_name, t, old && !strcmp(old->name, t->name));
        }
        for (size_t j = 0; j < in->method_count && !m->failed; ++j)
            cb_method(m, t, &in->methods[j], false, false);
        for (size_t j = 0; j < in->property_count && !m->failed; ++j)
            cb_property(m, t, &in->properties[j]);
    }
}

CxxModule *cxx_import_clang(const ClangModule *src) {
    if (!src || (src->type_count && !src->types) || (src->typedef_count && !src->typedefs) ||
        (src->const_count && !src->consts) || (src->func_count && !src->funcs) ||
        (src->interface_count && !src->interfaces)) return NULL;
    /* Allocate final storage once. Lookup slots point into this storage. */
    size_t count = src->func_count;
    for (size_t i = 0; i < src->interface_count; ++i) {
        const ClangObjCInterface *in = &src->interfaces[i];
        uint64_t more = in->method_count + UINT64_C(2) * in->property_count;
        if (more > SIZE_MAX - count || (in->method_count && !in->methods) ||
            (in->property_count && !in->properties)) return NULL;
        count += (size_t)more;
    }
    CxxModule *m = calloc(1, sizeof(*m));
    if (!m) return NULL;
    m->functions = cb_array(m, count, sizeof(*m->functions), src);
    cb_types(m, src);
    cb_functions(m, src);
    cb_interfaces(m, src);
    if (m->failed) {
        cxx_free(m);
        return NULL;
    }
    return m;
}

/* ABI LAYOUT */

/* Arm64 uses the LP64 data model. Distinguish construction from the copy,
 * move and destruction operations that govern the calling convention. */
typedef struct AbiMeta {
    bool visited;
    bool empty, pod;
    size_t dtor_slot;
    CxxTypeABI type;
} AbiMeta;

typedef struct AbiContext {
    const CxxModule *module;
    CxxModule *building;
    AbiMeta *meta;
    size_t budget;
} AbiContext;

static bool abi_align(size_t value, size_t alignment, size_t *out) {
    if (!alignment || (alignment & (alignment - 1)) ||
        value > SIZE_MAX - (alignment - 1)) return false;
    *out = (value + alignment - 1) & ~(alignment - 1);
    return true;
}

static CxxTypeABI abi_scalar(size_t size, size_t alignment, CxxPassKind pass) {
    return (CxxTypeABI){ .size = size, .align = alignment,
        .is_trivial = true, .trivial_for_calls = true, .pass = pass,
        .register_count = size ? (unsigned)((size + 7) / 8) : 0 };
}

static void abi_aggregate(CxxTypeABI *type, unsigned members) {
    if (!type->trivial_for_calls || (!members && type->size > 16)) {
        type->pass = CXX_PASS_INDIRECT;
        type->register_count = 1;
    } else if (members) {
        type->pass = CXX_PASS_HFA;
        type->register_count = members;
    } else {
        type->pass = CXX_PASS_INTEGER;
        type->register_count = (unsigned)((type->size + 7) / 8);
    }
}

static bool abi_word(char c) {
    return isalnum((unsigned char)c) || c == '_' || (unsigned char)c >= 128;
}

static bool abi_token(const char *begin, size_t len, const char *name) {
    return len == strlen(name) && !memcmp(begin, name, len);
}

/* Retain cv-qualification inside a specialization. Only outer qualifiers
 * may be dropped without changing which specialization the spelling names. */
static char *abi_spelling(AbiContext *ctx, const char *source) {
    if (!source) return NULL;
    char *text = malloc(strlen(source) + 1);
    if (!text) {
        if (ctx->building) ctx->building->failed = true;
        return NULL;
    }
    size_t used = 0, nesting = 0;
    while (*source) {
        if (isspace((unsigned char)*source)) {
            source++;
        } else if (abi_word(*source)) {
            const char *begin = source;
            do { source++; } while (abi_word(*source));
            size_t n = (size_t)(source - begin);
            if (!nesting && (abi_token(begin, n, "const") || abi_token(begin, n, "volatile") ||
                abi_token(begin, n, "struct") || abi_token(begin, n, "class") ||
                abi_token(begin, n, "enum") || abi_token(begin, n, "union") ||
                abi_token(begin, n, "typename") ||
                (ctx->module && ctx->module->slots && (abi_token(begin, n, "_Nonnull") ||
                 abi_token(begin, n, "_Nullable") || abi_token(begin, n, "_Null_unspecified") ||
                 abi_token(begin, n, "restrict") || abi_token(begin, n, "__restrict"))))) continue;
            if (used && abi_word(text[used - 1])) text[used++] = ' ';
            memcpy(text + used, begin, n);
            used += n;
        } else {
            if (*source == '<') nesting++;
            if (*source == '>' && nesting) nesting--;
            text[used++] = *source++;
        }
    }
    text[used] = '\0';
    if (used >= 2 && text[0] == ':' && text[1] == ':') memmove(text, text + 2, used - 1);
    return text;
}

static bool abi_primitive(const char *name, CxxTypeABI *out) {
    static const struct { const char *name; unsigned size; } integers[] = {
        {"bool",1}, {"char",1}, {"signed char",1}, {"unsigned char",1}, {"char8_t",1},
        {"int8_t",1}, {"uint8_t",1}, {"byte",1},
        {"short",2}, {"short int",2}, {"signed short",2}, {"signed short int",2},
        {"unsigned short",2}, {"unsigned short int",2}, {"short unsigned int",2},
        {"char16_t",2}, {"int16_t",2}, {"uint16_t",2},
        {"int",4}, {"signed",4}, {"signed int",4}, {"unsigned",4}, {"unsigned int",4},
        {"wchar_t",4}, {"char32_t",4}, {"int32_t",4}, {"uint32_t",4},
        {"long",8}, {"long int",8}, {"signed long",8}, {"signed long int",8},
        {"unsigned long",8}, {"unsigned long int",8}, {"long unsigned int",8},
        {"long long",8}, {"long long int",8}, {"signed long long",8}, {"signed long long int",8},
        {"unsigned long long",8}, {"unsigned long long int",8}, {"long long unsigned int",8},
        {"int64_t",8}, {"uint64_t",8}, {"size_t",8}, {"ptrdiff_t",8}, {"intptr_t",8},
        {"uintptr_t",8}, {"nullptr_t",8}, {"__int128",16}, {"unsigned __int128",16},
        {"__int128_t",16}, {"__uint128_t",16}
    };
    if (!strcmp(name, "void")) {
        *out = abi_scalar(0, 1, CXX_PASS_VOID);
        return true;
    }
    if (!strcmp(name, "float") || !strcmp(name, "double") || !strcmp(name, "long double") ||
        !strcmp(name, "_Float16") || !strcmp(name, "__fp16")) {
        size_t size = *name == 'f' ? 4 : *name == '_' ? 2 : 8;
        *out = abi_scalar(size, size, CXX_PASS_FLOAT);
        return true;
    }
    for (size_t i = 0; i < sizeof(integers) / sizeof(integers[0]); i++) {
        if (!strcmp(integers[i].name, name)) {
            *out = abi_scalar(integers[i].size, integers[i].size, CXX_PASS_INTEGER);
            return true;
        }
    }
    return false;
}

static bool abi_layout_record(AbiContext *ctx, size_t index, unsigned depth);
static bool abi_type(AbiContext *ctx, const char *type, CxxTypeABI *out, unsigned depth);

/* Collect floating-point elements of nested aggregates. Different element
 * widths, extra padding and more than four elements rule out an HFA. */
static unsigned abi_hfa(AbiContext *ctx, const CxxRecord *r, unsigned depth) {
    if (!r->trivial_for_calls || r->size > 32 || depth > 128) return 0;
    size_t element_size = 0, count = 0;
    for (size_t i = 0; i < r->base_count + r->field_count; i++) {
        const char *type;
        size_t copies = 1;
        if (i < r->base_count) {
            type = r->bases[i].name;
            const CxxRecord *base = cxx_find_record(ctx->module, type);
            if (base && !base->base_count && !base->field_count && !base->has_vptr) continue;
        } else {
            const CxxField *field = &r->fields[i - r->base_count];
            if (field->is_static) continue;
            if (field->is_bitfield || (field->is_array && !field->array_count)) return 0;
            type = field->type;
            if (field->array_count) copies = field->array_count;
        }
        CxxTypeABI part;
        if (!abi_type(ctx, type, &part, depth + 1) ||
            (part.pass != CXX_PASS_FLOAT && part.pass != CXX_PASS_HFA) ||
            !part.register_count || copies > 4) return 0;
        size_t width = part.size / part.register_count;
        if (element_size && element_size != width) return 0;
        element_size = width;
        size_t n = copies * part.register_count;
        if (!r->is_union) count += n;
        else if (n > count) count = n;
        if (count > 4) return 0;
    }
    return count * element_size == r->size ? (unsigned)count : 0;
}

/* Respect a typedef's explicit alignment and array dimensions. The target
 * still determines whether a scalar or aggregate travels in FP registers. */
static bool abi_clang(AbiContext *ctx, const CxxClangType *t, CxxTypeABI *out, unsigned depth) {
    if (t->is_class || t->is_protocol || t->is_func_ptr || *t->objc_bridge) {
        *out = abi_scalar(8, t->align ? t->align : 8, CXX_PASS_INTEGER);
        return true;
    }
    if (*t->c_target && strcmp(t->name, t->c_target) &&
        abi_type(ctx, t->c_target, out, depth + 1)) {
        if (t->array_count) {
            if (!out->size || t->array_count > SIZE_MAX / out->size) return false;
            unsigned members = 0;
            if ((out->pass == CXX_PASS_FLOAT || out->pass == CXX_PASS_HFA) &&
                t->array_count <= 4 / out->register_count)
                members = (unsigned)t->array_count * out->register_count;
            out->size *= t->array_count;
            abi_aggregate(out, members);
        }
        if (t->align) out->align = t->align;
        return !t->size || out->size == t->size;
    }
    if (abi_primitive(t->name, out)) return true;
    if (!t->size || !t->align) return false;
    bool floating = !strcmp(t->swift_target, "Float") || !strcmp(t->swift_target, "Double") ||
                    !strcmp(t->swift_target, "Float16");
    *out = abi_scalar(t->size, t->align, floating ? CXX_PASS_FLOAT : CXX_PASS_INTEGER);
    if (t->size > 16) abi_aggregate(out, 0);
    return true;
}

static bool abi_resolve(AbiContext *ctx, char *s, CxxTypeABI *out, unsigned depth) {
    size_t len = strlen(s);
    if (!len || depth > 128) return false;
    if (strstr(s, "(*)(") || strstr(s, "(*)[") || strstr(s, "(^)(") ||
        (ctx->module && ctx->module->slots && s[len - 1] == '>' &&
         (!strncmp(s, "id<", 3) || !strncmp(s, "Class<", 6)))) {
        *out = abi_scalar(8, 8, CXX_PASS_INTEGER);
        return true;
    }
    if (s[len - 1] == '*' || s[len - 1] == '&') {
        if (len == 1 || (len == 2 && s[0] == '&')) return false;
        *out = abi_scalar(8, 8, s[len - 1] == '&' ? CXX_PASS_REFERENCE : CXX_PASS_INTEGER);
        return true;
    }
    if (s[len - 1] == ']') {
        char *open = strrchr(s, '[');
        if (!open || !isdigit((unsigned char)open[1])) return false;
        char *tail;
        unsigned long long count = strtoull(open + 1, &tail, 10);
        if (!count || count == ULLONG_MAX || tail != s + len - 1) return false;
        *open = '\0';
        if (!abi_resolve(ctx, s, out, depth + 1) || !out->size || count > SIZE_MAX / out->size)
            return false;
        unsigned members = 0;
        if ((out->pass == CXX_PASS_FLOAT || out->pass == CXX_PASS_HFA) &&
            count <= 4 / out->register_count) members = (unsigned)count * out->register_count;
        out->size *= count;
        abi_aggregate(out, members);
        return true;
    }
    const CxxClangType *imported = cxx_find_clang_type(ctx->module, s);
    const CxxRecord *record = ctx->module ? cxx_find_record(ctx->module, s) : NULL;
    if (record) {
        if (ctx->building) {
            size_t index = (size_t)(record - ctx->module->records);
            if (!abi_layout_record(ctx, index, depth + 1)) return false;
            *out = ctx->meta[index].type;
        } else {
            if (!record->layout_known) return false;
            out->size = record->size;
            out->align = imported && imported->align ? imported->align : record->align;
            out->is_trivial = record->is_trivial;
            out->trivial_for_calls = record->trivial_for_calls;
            abi_aggregate(out, abi_hfa(ctx, record, depth));
        }
        return true;
    }
    const CxxEnum *enumeration = ctx->module ? cxx_find_enum(ctx->module, s) : NULL;
    if (enumeration) {
        const char *underlying = enumeration->underlying_type;
        if (!abi_type(ctx, underlying && *underlying ? underlying : "int", out, depth + 1))
            return false;
        if (imported && imported->align) out->align = imported->align;
        return true;
    }
    if (imported) return abi_clang(ctx, imported, out, depth);
    if (ctx->module) {
        for (size_t i = 0; i < ctx->module->alias_count; i++) {
            const CpAlias *alias = &ctx->module->aliases[i];
            if (!strcmp(s, alias->name)) return abi_type(ctx, alias->target, out, depth + 1);
        }
    }
    if (strncmp(s, "std::", 5)) return abi_primitive(s, out);
    s += 5;
    if (!strncmp(s, "__1::", 5)) s += 5;
    if (abi_primitive(s, out)) return true;
    char *args = strchr(s, '<');
    if (args) {
        char *end = s + strlen(s) - 1;
        if (*end != '>' || args + 1 == end) return false;
        *end = '\0';
        *args++ = '\0';
    }
    if ((!args && (!strcmp(s, "string") || !strcmp(s, "wstring") || !strcmp(s, "u8string") ||
                   !strcmp(s, "u16string") || !strcmp(s, "u32string"))) ||
        (args && (!strcmp(s, "basic_string") || !strcmp(s, "vector")))) {
        /* The default allocator has no stored state. */
        if (args) {
            size_t nesting = 0;
            unsigned position = 1;
            for (const char *p = args; *p; p++) {
                if (*p == '<') nesting++;
                else if (*p == '>') {
                    if (!nesting) return false;
                    nesting--;
                } else if (*p == ',' && !nesting) {
                    position++;
                    if (position == (!strcmp(s, "vector") ? 2u : 3u) &&
                        strncmp(p + 1, "std::allocator<", 15) &&
                        strncmp(p + 1, "std::__1::allocator<", 20)) return false;
                }
            }
            if (nesting) return false;
        }
        *out = (CxxTypeABI){ .size = 24, .align = 8, .pass = CXX_PASS_INDIRECT,
                             .register_count = 1, .data_offset = 0, .size_offset = 8,
                             .capacity_offset = 16 };
        if (!strcmp(s, "vector")) {
            /* Regular vectors store end pointers. A packed vector stores a bit
             * count and a word capacity in their place. */
            out->storage = !strncmp(args, "bool", 4) && (!args[4] || args[4] == ',')
                           ? CXX_STORAGE_BIT_VECTOR : CXX_STORAGE_VECTOR;
        } else {
            out->storage = CXX_STORAGE_STRING;
            out->tag_offset = 23;
            out->long_mask = 0x80;
            size_t width = 1;
            if (!strcmp(s, "u16string") || (args && !strncmp(args, "char16_t", 8))) width = 2;
            if (!strcmp(s, "wstring") || !strcmp(s, "u32string") ||
                (args && (!strncmp(args, "char32_t", 8) || !strncmp(args, "wchar_t", 7)))) width = 4;
            out->inline_capacity = 23 / width - 1;
        }
        return true;
    }
    if (args && !strcmp(s, "optional")) {
        CxxTypeABI payload;
        if (!abi_type(ctx, args, &payload, depth + 1) || !payload.size ||
            payload.size == SIZE_MAX || payload.pass == CXX_PASS_REFERENCE) return false;
        out->align = payload.align;
        out->storage = CXX_STORAGE_OPTIONAL;
        out->tag_offset = payload.size;
        if (!abi_align(payload.size + 1, payload.align, &out->size)) return false;
        out->trivial_for_calls = payload.trivial_for_calls;
        abi_aggregate(out, 0);
        return true;
    }
    return false;
}

static bool abi_type(AbiContext *ctx, const char *type, CxxTypeABI *out, unsigned depth) {
    *out = (CxxTypeABI){0};
    if (!type || depth > 128 || !ctx->budget) return false;
    ctx->budget--;
    char *s = abi_spelling(ctx, type);
    if (!s) return false;
    bool ok = abi_resolve(ctx, s, out, depth);
    free(s);
    return ok;
}

bool cxx_type_abi(const CxxModule *module, const char *type, CxxTypeABI *out) {
    if (!out) return false;
    AbiContext ctx = { .module = module, .budget = 65536 };
    if (abi_type(&ctx, type, out, 0)) return true;
    *out = (CxxTypeABI){0};
    return false;
}

bool cxx_call_abi(const CxxModule *module, const CxxFunction *function, CxxCallABI *out) {
    if (!out) return false;
    *out = (CxxCallABI){ .this_register = -1, .result_register = -1, .selector_register = -1 };
    if (!function || function->is_deleted || function->is_dependent) return false;
    if (function->is_objc) out->selector_register = 1;
    if (function->is_objc || (function->kind != CXX_FREE && !function->is_static)) {
        out->has_this = true;
        out->this_register = 0;
    }
    if (function->kind == CXX_CONSTRUCTOR || function->kind == CXX_DESTRUCTOR) {
        /* The complete and base variants return the object address on arm64. */
        out->result = abi_scalar(8, 8, CXX_PASS_INTEGER);
    } else if (!cxx_type_abi(module, function->return_type, &out->result)) return false;
    out->indirect_result = out->result.pass == CXX_PASS_INDIRECT;
    if (out->result.pass != CXX_PASS_VOID) out->result_register = out->indirect_result ? 8 : 0;
    return true;
}

static bool abi_overrides(const CxxFunction *fn, const CxxFunction *base) {
    if (fn->kind != CXX_METHOD || base->kind != CXX_METHOD ||
        strcmp(fn->name, base->name) || fn->is_const != base->is_const ||
        fn->is_volatile != base->is_volatile || fn->ref_qualifier != base->ref_qualifier ||
        fn->is_variadic != base->is_variadic || fn->param_count != base->param_count) return false;
    for (size_t i = 0; i < fn->param_count; i++)
        if (strcmp(fn->params[i].type, base->params[i].type)) return false;
    return true;
}

/* A copy or move constructor accepts its own class by reference and may
 * have further defaulted arguments. A converting constructor alone does
 * not force an indirect result. */
static bool abi_copy_ctor(AbiContext *ctx, const CxxRecord *r, const CxxFunction *fn) {
    if (!fn->param_count || fn->template_count) return false;
    for (size_t i = 1; i < fn->param_count; i++)
        if (!fn->params[i].has_default) return false;
    char *type = abi_spelling(ctx, fn->params[0].type);
    if (!type) return false;
    size_t len = strlen(type);
    bool reference = len && type[len - 1] == '&';
    while (len && type[len - 1] == '&') type[--len] = '\0';
    bool match = reference && (!strcmp(type, r->qualified_name) || !strcmp(type, r->name));
    free(type);
    return match;
}

/* Slots start at the vtable address point, excluding RTTI and offset-to-top.
 * Overrides keep their inherited indices. Each virtual destructor has a
 * complete and a deleting entry, even when implicitly declared. */
static bool abi_methods(AbiContext *ctx, CxxRecord *r, AbiMeta *meta, const CxxRecord *primary) {
    CxxModule *m = ctx->building;
    size_t inherited = primary ? primary->vtable_count : 0;
    meta->dtor_slot = primary ? ctx->meta[primary - m->records].dtor_slot : SIZE_MAX;
    if (inherited > SIZE_MAX / sizeof(size_t) || r->method_count >
        (SIZE_MAX / sizeof(size_t) - inherited) / 2) return false;
    bool has_virtual = primary != NULL;
    bool ctor = false, default_ctor = false, copy = false, eligible = false;
    for (size_t i = 0; i < r->method_count; i++) {
        CxxFunction *fn = &m->functions[r->methods[i]];
        if (fn->is_virtual || fn->is_override || fn->is_pure) has_virtual = true;
        if (fn->kind == CXX_CONSTRUCTOR) {
            ctor = true;
            if (!fn->is_defaulted) meta->pod = false;
            if (!fn->param_count || fn->params[0].has_default)
                default_ctor = fn->is_defaulted && !fn->is_deleted;
            if (abi_copy_ctor(ctx, r, fn)) {
                copy = true;
                if (!fn->is_deleted) {
                    eligible = true;
                    if (!fn->is_defaulted) r->trivial_for_calls = false;
                }
            }
        } else if (fn->kind == CXX_DESTRUCTOR && !fn->is_defaulted) {
            r->trivial_for_calls = false;
        } else if (fn->kind == CXX_METHOD && !strcmp(fn->name, "operator=") &&
                   !fn->is_defaulted && !fn->is_deleted && abi_copy_ctor(ctx, r, fn)) {
            r->is_trivial = false;
        }
    }
    if (ctor && !default_ctor) r->is_trivial = false;
    if ((copy && !eligible) || has_virtual) r->trivial_for_calls = false;
    if (!r->trivial_for_calls) r->is_trivial = false;
    if (!r->is_trivial) meta->pod = false;
    if (!has_virtual) return true;
    r->has_vptr = true;
    r->vtable = module_alloc(m, (inherited + 2 * r->method_count) * sizeof(size_t));
    if (!r->vtable) return false;
    if (inherited) memcpy(r->vtable, primary->vtable, inherited * sizeof(size_t));
    r->vtable_count = inherited;
    if (meta->dtor_slot != SIZE_MAX) {
        r->vtable[meta->dtor_slot] = SIZE_MAX;
        r->vtable[meta->dtor_slot + 1] = SIZE_MAX;
    }
    for (size_t i = 0; i < r->method_count; i++) {
        size_t index = r->methods[i];
        CxxFunction *fn = &m->functions[index];
        if (fn->is_static || fn->kind == CXX_CONSTRUCTOR) continue;
        bool destructor = fn->kind == CXX_DESTRUCTOR;
        size_t slot = destructor ? meta->dtor_slot : SIZE_MAX;
        for (size_t j = 0; !destructor && j < inherited; j++) {
            size_t prior = r->vtable[j];
            if (prior != SIZE_MAX && abi_overrides(fn, &m->functions[prior])) {
                slot = j;
                break;
            }
        }
        if (slot == SIZE_MAX) {
            if (!fn->is_virtual && !fn->is_pure && !fn->is_override) continue;
            slot = r->vtable_count;
            r->vtable_count += destructor ? 2 : 1;
        } else fn->is_override = true;
        fn->is_virtual = true;
        fn->vtable_slot = slot;
        r->vtable[slot] = index;
        if (destructor) {
            meta->dtor_slot = slot;
            r->vtable[slot + 1] = index;
        }
    }
    for (size_t i = 0; i < r->vtable_count; i++)
        if (r->vtable[i] != SIZE_MAX && m->functions[r->vtable[i]].is_pure)
            r->is_abstract = true;
    return true;
}

static bool abi_layout_record(AbiContext *ctx, size_t index, unsigned depth) {
    CxxModule *m = ctx->building;
    CxxRecord *r = &m->records[index];
    AbiMeta *meta = &ctx->meta[index];
    if (meta->visited) return r->layout_known;
    if (!r->is_defined || r->template_count || depth > 128) return false;
    meta->visited = true; /* Break cycles through by-value members or bases. */
    r->is_trivial = r->trivial_for_calls = true;
    meta->empty = true;
    meta->pod = r->base_count == 0;
    const CxxRecord *primary = NULL;
    for (size_t i = 0; i < r->base_count; i++) {
        const CxxRecord *b = cxx_find_record(m, r->bases[i].name);
        if (!b || r->bases[i].is_virtual ||
            !abi_layout_record(ctx, (size_t)(b - m->records), depth + 1)) return false;
        if (b->has_vptr) {
            /* Secondary address points require separate adjustment thunks. */
            if (primary) return false;
            primary = b;
        }
        r->is_trivial &= b->is_trivial;
        r->trivial_for_calls &= b->trivial_for_calls;
    }
    if (!abi_methods(ctx, r, meta, primary)) return false;
    size_t align = r->requested_align ? r->requested_align : 1;
    if (align & (align - 1)) return false;
    size_t used = 0, extent = 0;
    if (r->has_vptr) {
        if (align < 8) align = 8;
        used = extent = 8;
        meta->empty = false;
    }
    /* Place the primary dynamic base first, regardless of declaration order. */
    for (size_t i = 0; i <= r->base_count; i++) {
        const CxxRecord *b = i ? cxx_find_record(m, r->bases[i - 1].name) : primary;
        if (!b || (i && b == primary)) continue;
        if (align < b->align) align = b->align;
        if (ctx->meta[b - m->records].empty) {
            if (extent < b->size) extent = b->size;
            continue;
        }
        size_t offset = 0;
        if (i && !abi_align(used, b->align, &offset)) return false;
        if (i) r->bases[i - 1].offset = offset;
        if (b->size > SIZE_MAX - offset) return false;
        used = offset + b->data_size;
        if (extent < offset + b->size) extent = offset + b->size;
        meta->empty = false;
    }
    for (size_t i = 0; i < r->field_count; i++) {
        CxxField *f = &r->fields[i];
        if (f->is_static) {
            f->offset = SIZE_MAX;
            continue;
        }
        meta->empty = false;
        CxxTypeABI field;
        if (!abi_type(ctx, f->type, &field, depth + 1) || !field.size) return false;
        r->is_trivial &= field.is_trivial && !f->has_initializer;
        if (f->has_initializer) meta->pod = false;
        r->trivial_for_calls &= field.trivial_for_calls;
        if (f->access != CXX_PUBLIC || !field.is_trivial) meta->pod = false;
        size_t count = f->array_count ? f->array_count : 1;
        if (count > SIZE_MAX / field.size) return false;
        f->size = count * field.size;
        if (f->requested_align & (f->requested_align - 1)) return false;
        f->align = f->requested_align > field.align ? f->requested_align : field.align;
        if (align < f->align) align = f->align;
        size_t offset = 0;
        if (!r->is_union && !abi_align(used, f->align, &offset)) return false;
        /* A field cannot alias a base subobject of the same type. */
        for (size_t j = 0; j < r->base_count && !offset; j++)
            if (!strcmp(f->type, r->bases[j].name)) offset = f->align;
        if (f->size > SIZE_MAX - offset) return false;
        f->offset = offset;
        if (used < offset + f->size) used = offset + f->size;
    }
    if (extent < used) extent = used;
    if (!abi_align(extent ? extent : 1, align, &r->size)) return false;
    r->align = align;
    r->data_size = meta->pod ? r->size : used;
    r->layout_known = true;
    meta->type = (CxxTypeABI){ .size = r->size, .align = r->align, .is_trivial = r->is_trivial,
                              .trivial_for_calls = r->trivial_for_calls };
    abi_aggregate(&meta->type, abi_hfa(ctx, r, depth));
    return true;
}

static bool abi_layout_all(CxxModule *m) {
    for (size_t i = 0; i < m->function_count; i++)
        m->functions[i].vtable_slot = SIZE_MAX;
    if (!m->record_count) return !m->failed;
    AbiMeta *meta = calloc(m->record_count, sizeof(*meta));
    if (!meta) return false;
    AbiContext ctx = { .module = m, .building = m, .meta = meta };
    for (size_t i = 0; i < m->record_count && !m->failed; i++) {
        ctx.budget = SIZE_MAX;
        (void)abi_layout_record(&ctx, i, 0);
    }
    free(meta);
    return !m->failed;
}

/* NAME MANGLING */

/* Preserve the expanded encodings alongside the symbol. A substitution is
 * identified by its entire expanded form, independent of how its children
 * were abbreviated in this occurrence. Offsets survive buffer growth. */
typedef struct { const char *p; size_t n; } mang_view;
typedef struct { char *p; size_t n, cap; } mang_buf;
typedef struct { size_t expanded, output; } mang_mark;
typedef struct { size_t offset, length; } mang_entry;
typedef struct {
    mang_buf expanded, output;
    mang_entry *table;
    size_t count, capacity;
    const CxxFunction *fn;
    unsigned depth;
    bool failed;
} mang_ctx;

static mang_view mang_text(const char *s) {
    return (mang_view){s, s ? strlen(s) : 0};
}

static mang_view mang_slice(mang_view v, size_t start, size_t end) {
    while (start < end && isspace((unsigned char)v.p[start])) start++;
    while (start < end && isspace((unsigned char)v.p[end - 1])) end--;
    return (mang_view){v.p + start, end - start};
}

static bool mang_eq(mang_view v, const char *s) {
    return v.n == strlen(s) && !memcmp(v.p, s, v.n);
}

static bool mang_word(char c) {
    return isalnum((unsigned char)c) || c == '_' || c == '$' || (unsigned char)c >= 128;
}

static bool mang_strip(mang_view *v, const char *word, bool end) {
    size_t n = strlen(word);
    if (n > v->n || memcmp(v->p + (end ? v->n - n : 0), word, n)) return false;
    if (n < v->n && mang_word(v->p[end ? v->n - n - 1 : n])) return false;
    *v = mang_slice(*v, end ? 0 : n, end ? v->n - n : v->n);
    return true;
}

/* Find a delimiter outside nested argument lists. */
static size_t mang_delim(mang_view v, char delim) {
    size_t depth = 0;
    for (size_t i = 0; i < v.n; i++) {
        char c = v.p[i];
        if (!depth && c == delim) return i;
        if (c == '<' || c == '(' || c == '[') depth++;
        if (depth && (c == '>' || c == ')' || c == ']')) depth--;
    }
    return v.n;
}

static void mang_write(mang_ctx *m, mang_buf *buf, const char *p, size_t n) {
    if (m->failed || !n) return;
    /* Repeated default template arguments can grow exponentially. */
    if (n > 16 * 1024 * 1024 - buf->n) {
        m->failed = true;
        return;
    }
    if (buf->n + n > buf->cap) {
        size_t cap = buf->cap ? buf->cap : 128;
        while (cap < buf->n + n) cap *= 2;
        char *s = realloc(buf->p, cap);
        if (!s) { m->failed = true; return; }
        buf->p = s;
        buf->cap = cap;
    }
    memcpy(buf->p + buf->n, p, n);
    buf->n += n;
}

static void mang_bytes(mang_ctx *m, mang_view v) {
    mang_write(m, &m->expanded, v.p, v.n);
    mang_write(m, &m->output, v.p, v.n);
}

static void mang_code(mang_ctx *m, const char *s) { mang_bytes(m, mang_text(s)); }

static void mang_number(mang_ctx *m, size_t n) {
    char digits[32];
    int len = snprintf(digits, sizeof(digits), "%zu", n);
    mang_bytes(m, (mang_view){digits, (size_t)len});
}

static mang_mark mang_here(const mang_ctx *m) {
    return (mang_mark){m->expanded.n, m->output.n};
}

static bool mang_sub(mang_ctx *m, mang_mark mark) {
    if (m->failed) return false;
    size_t length = m->expanded.n - mark.expanded;
    for (size_t i = 0; i < m->count; i++) {
        mang_entry e = m->table[i];
        if (e.length != length || memcmp(m->expanded.p + mark.expanded,
                                         m->expanded.p + e.offset, length)) continue;
        char buf[32];
        size_t at = sizeof(buf);
        buf[--at] = '_';
        if (i) {
            size_t n = i - 1;
            do {
                buf[--at] = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ"[n % 36];
                n /= 36;
            } while (n);
        }
        buf[--at] = 'S';
        m->output.n = mark.output;
        mang_write(m, &m->output, buf + at, sizeof(buf) - at);
        return true;
    }
    if (m->count == m->capacity) {
        size_t cap = m->capacity ? m->capacity * 2 : 16;
        mang_entry *p = realloc(m->table, cap * sizeof(*p));
        if (!p) { m->failed = true; return false; }
        m->table = p;
        m->capacity = cap;
    }
    m->table[m->count++] = (mang_entry){mark.expanded, length};
    return false;
}

static void mang_identifier(mang_ctx *m, mang_view v) {
    if (!v.n || isdigit((unsigned char)v.p[0])) { m->failed = true; return; }
    for (size_t i = 0; i < v.n; i++) {
        if (!mang_word(v.p[i])) { m->failed = true; return; }
    }
    mang_number(m, v.n);
    mang_bytes(m, v);
}

static void mang_type(mang_ctx *m, mang_view v, bool parameter);

static const char *mang_builtin(mang_view v) {
    static const struct { const char *name, *code; } types[] = {
        {"void","v"}, {"bool","b"}, {"char","c"}, {"wchar_t","w"},
        {"char8_t","Du"}, {"char16_t","Ds"}, {"char32_t","Di"},
        {"float","f"}, {"double","d"}, {"long double","e"}, {"__fp16","Dh"},
        {"std::nullptr_t","Dn"}, {"decltype(nullptr)","Dn"}, {"nullptr_t","Dn"},
        {"int8_t","a"}, {"uint8_t","h"}, {"int16_t","s"}, {"uint16_t","t"},
        {"int32_t","i"}, {"uint32_t","j"}, {"int64_t","x"}, {"uint64_t","y"},
        {"size_t","m"}, {"ssize_t","l"}, {"ptrdiff_t","l"},
        {"intptr_t","l"}, {"uintptr_t","m"}, {"__int128_t","n"}, {"__uint128_t","o"}
    };
    if (v.n > 5 && !memcmp(v.p, "std::", 5)) v = mang_slice(v, 5, v.n);
    for (size_t i = 0; i < sizeof(types) / sizeof(*types); i++)
        if (mang_eq(v, types[i].name)) return types[i].code;
    bool uns = false, sign = false, ch = false, sh = false, big = false;
    unsigned longs = 0;
    if (!v.n) return NULL;
    while (v.n) {
        if (mang_strip(&v, "unsigned", false)) uns = true;
        else if (mang_strip(&v, "signed", false)) sign = true;
        else if (mang_strip(&v, "long", false)) longs++;
        else if (mang_strip(&v, "short", false)) sh = true;
        else if (mang_strip(&v, "char", false)) ch = true;
        else if (mang_strip(&v, "__int128", false)) big = true;
        else if (!mang_strip(&v, "int", false)) return NULL;
    }
    if (ch) return uns ? "h" : sign ? "a" : "c";
    if (sh) return uns ? "t" : "s";
    if (big) return uns ? "o" : "n";
    if (longs == 1) return uns ? "m" : "l";
    if (longs == 2) return uns ? "y" : "x";
    return uns ? "j" : "i";
}

static void mang_argument(mang_ctx *m, mang_view a) {
    if (mang_eq(a, "true") || mang_eq(a, "false")) {
        mang_code(m, mang_eq(a, "true") ? "Lb1E" : "Lb0E");
    } else if (a.n && (isdigit((unsigned char)a.p[0]) || a.p[0] == '-')) {
        bool negative = a.p[0] == '-';
        if (negative) a = mang_slice(a, 1, a.n);
        unsigned longs = 0, base = 10;
        bool uns = false;
        while (a.n) {
            int c = tolower((unsigned char)a.p[a.n - 1]);
            if (c == 'u') uns = true;
            else if (c == 'l') longs++;
            else break;
            a.n--;
        }
        if (a.n >= 2 && a.p[0] == '0') {
            if (a.p[1] == 'x' || a.p[1] == 'X') base = 16;
            else if (a.p[1] == 'b' || a.p[1] == 'B') base = 2;
            else base = 8;
            if (base != 8) a = mang_slice(a, 2, a.n);
        }
        size_t value = 0;
        if (!a.n) m->failed = true;
        for (size_t i = 0; i < a.n; i++) {
            int c = tolower((unsigned char)a.p[i]);
            if (c == '\'') continue;
            unsigned digit = (unsigned)(c >= 'a' ? c - 'a' + 10 : c - '0');
            if (digit >= base || value > (SIZE_MAX - digit) / base) { m->failed = true; return; }
            value = value * base + digit;
        }
        mang_code(m, "L");
        mang_code(m, longs >= 2 ? (uns ? "y" : "x") : longs ? (uns ? "m" : "l") : uns ? "j" : "i");
        if (negative && value) mang_code(m, "n");
        mang_number(m, value);
        mang_code(m, "E");
    } else mang_type(m, a, false);
}

static void mang_args(mang_ctx *m, mang_view args) {
    mang_code(m, "I");
    while (args.n && !m->failed) {
        size_t i = mang_delim(args, ',');
        mang_argument(m, mang_slice(args, 0, i));
        args = mang_slice(args, i + (i < args.n), args.n);
    }
    mang_code(m, "E");
}

/* A nested name's prefix excludes N and its qualifiers. For a complete
 * repeated type the substitution replaces both enclosing delimiters. */
static void mang_path(mang_ctx *m, mang_view path, bool owner) {
    bool std = path.n >= 5 && !memcmp(path.p, "std::", 5);
    if (std) path = mang_slice(path, 5, path.n);
    bool nested = !owner && mang_delim(path, ':') < path.n;
    size_t before = m->output.n;
    if (nested) mang_code(m, "N");
    mang_mark prefix = mang_here(m);
    if (std) mang_code(m, "St");
    if (!path.n) {
        if (!std || !owner) m->failed = true;
        return;
    }
    bool replaced = false;
    while (path.n && !m->failed) {
        size_t split = mang_delim(path, ':');
        mang_view part = mang_slice(path, 0, split);
        size_t bracket = mang_delim(part, '<');
        mang_identifier(m, mang_slice(part, 0, bracket));
        if (bracket < part.n) {
            if (part.p[part.n - 1] != '>') { m->failed = true; return; }
            mang_sub(m, prefix);
            mang_args(m, mang_slice(part, bracket + 1, part.n - 1));
        }
        if (!owner && split == path.n) prefix.output = before;
        replaced = mang_sub(m, prefix);
        if (split == path.n) break;
        if (split + 2 >= path.n || path.p[split + 1] != ':') { m->failed = true; return; }
        path = mang_slice(path, split + 2, path.n);
    }
    if (nested) {
        if (replaced) mang_write(m, &m->expanded, "E", 1);
        else mang_code(m, "E");
    }
}

/* The arm64 standard library places container types in std::__1. Supply
 * the omitted template parameters before encoding each specialization. */
static void mang_named(mang_ctx *m, mang_view v) {
    if (v.n < 5 || memcmp(v.p, "std::", 5)) { mang_path(m, v, false); return; }
    mang_view tail = mang_slice(v, 5, v.n);
    bool qualified = tail.n >= 5 && !memcmp(tail.p, "__1::", 5);
    if (qualified) tail = mang_slice(tail, 5, tail.n);
    static const struct { const char *name, *args; } aliases[] = {
        {"string", "basic_string<char>"}, {"wstring", "basic_string<wchar_t>"},
        {"u16string", "basic_string<char16_t>"}, {"u32string", "basic_string<char32_t>"},
        {"u8string", "basic_string<char8_t>"}, {"string_view", "basic_string_view<char>"}
    };
    for (size_t i = 0; i < sizeof(aliases) / sizeof(*aliases); i++)
        if (mang_eq(tail, aliases[i].name)) { tail = mang_text(aliases[i].args); break; }
    size_t lt = mang_delim(tail, '<');
    mang_view name = mang_slice(tail, 0, lt);
    bool vector = mang_eq(name, "vector");
    bool string = mang_eq(name, "basic_string"), view = mang_eq(name, "basic_string_view");
    if (!qualified && !vector && !string && !view && !mang_eq(name, "optional") &&
        !mang_eq(name, "pair") && !mang_eq(name, "tuple") && !mang_eq(name, "array") &&
        !mang_eq(name, "allocator") && !mang_eq(name, "char_traits") &&
        !mang_eq(name, "unique_ptr") && !mang_eq(name, "shared_ptr") &&
        !mang_eq(name, "default_delete") && !mang_eq(name, "weak_ptr") &&
        !mang_eq(name, "function") && !mang_eq(name, "byte") && !mang_eq(name, "span")) {
        mang_path(m, v, false);
        return;
    }
    mang_buf buf = {0};
    mang_write(m, &buf, "std::__1::", 10);
    if (lt < tail.n && tail.p[tail.n - 1] == '>') {
        mang_view args = mang_slice(tail, lt + 1, tail.n - 1);
        size_t comma = mang_delim(args, ',');
        mang_view first = mang_slice(args, 0, comma);
        bool one = comma == args.n;
        /* Extents are unsigned long non-type arguments on this target. */
        bool extent = mang_eq(name, "array") || mang_eq(name, "span");
        if (extent && !one) {
            mang_view n = mang_slice(args, comma + 1, args.n);
            mang_write(m, &buf, tail.p, (size_t)(n.p - tail.p));
            if (mang_eq(n, "std::dynamic_extent")) n = mang_text("18446744073709551615");
            if (n.n && isdigit((unsigned char)n.p[0])) {
                while (n.n && strchr("uUlL", n.p[n.n - 1])) n.n--;
                mang_write(m, &buf, n.p, n.n);
                mang_write(m, &buf, "ul", 2);
            } else mang_write(m, &buf, n.p, n.n);
        } else {
            mang_write(m, &buf, tail.p, tail.n - 1);
            if (one && mang_eq(name, "span")) {
                const char *dynamic = ",18446744073709551615ul";
                mang_write(m, &buf, dynamic, strlen(dynamic));
            }
        }
        if (one && (string || view)) {
            const char *traits = ",std::__1::char_traits<";
            mang_write(m, &buf, traits, strlen(traits));
            mang_write(m, &buf, first.p, first.n);
            mang_write(m, &buf, ">", 1);
        }
        bool two = false;
        if (!one) {
            mang_view rest = mang_slice(args, comma + 1, args.n);
            two = mang_delim(rest, ',') == rest.n;
        }
        if ((vector && one) || (string && (one || two)) || (mang_eq(name,"unique_ptr") && one)) {
            const char *alloc = vector || string ? ",std::__1::allocator<" : ",std::__1::default_delete<";
            mang_write(m, &buf, alloc, strlen(alloc));
            mang_write(m, &buf, first.p, first.n);
            mang_write(m, &buf, ">", 1);
        }
        mang_write(m, &buf, ">", 1);
    } else mang_write(m, &buf, tail.p, tail.n);
    if (!m->failed) mang_path(m, (mang_view){buf.p, buf.n}, false);
    free(buf.p);
}

static void mang_array(mang_ctx *m, mang_view base, mang_view dims, bool parameter) {
    if (!dims.n) { mang_type(m, base, false); return; }
    if (m->depth >= 64 || dims.p[0] != '[') { m->failed = true; return; }
    const char *end = memchr(dims.p, ']', dims.n);
    if (!end) { m->failed = true; return; }
    size_t n = (size_t)(end - dims.p);
    mang_mark mark = mang_here(m);
    if (parameter) mang_code(m, "P");
    else {
        mang_code(m, "A");
        mang_view size = mang_slice(dims, 1, n);
        for (size_t i = 0; i < size.n; i++)
            if (!isdigit((unsigned char)size.p[i])) { m->failed = true; return; }
        mang_bytes(m, size);
        mang_code(m, "_");
    }
    m->depth++;
    mang_array(m, base, mang_slice(dims, n + 1, dims.n), false);
    m->depth--;
    mang_sub(m, mark);
}

static void mang_function_type(mang_ctx *m, mang_view result, mang_view args) {
    mang_mark mark = mang_here(m);
    if (mang_strip(&args, "noexcept", true)) mang_code(m, "Do");
    if (args.n < 2 || args.p[0] != '(' || args.p[args.n - 1] != ')') {
        m->failed = true;
        return;
    }
    args = mang_slice(args, 1, args.n - 1);
    mang_code(m, "F");
    mang_type(m, result, false);
    if (!args.n) mang_code(m, "v");
    while (args.n && !m->failed) {
        size_t comma = mang_delim(args, ',');
        mang_view arg = mang_slice(args, 0, comma);
        if (mang_eq(arg, "...")) mang_code(m, "z");
        else mang_type(m, arg, true);
        args = mang_slice(args, comma + (comma < args.n), args.n);
    }
    mang_code(m, "E");
    mang_sub(m, mark);
}

static void mang_type_body(mang_ctx *m, mang_view v, bool parameter) {
    if (!v.n) { m->failed = true; return; }
    mang_mark mark = mang_here(m);
    bool c = false, vol = false, r = false;
    for (;;) {
        if (mang_strip(&v, "const", true)) c = true;
        else if (mang_strip(&v, "volatile", true)) vol = true;
        else if (mang_strip(&v, "__restrict", true) || mang_strip(&v, "__restrict__", true)) r = true;
        else break;
    }
    if (!v.n) { m->failed = true; return; }
    char last = v.p[v.n - 1];
    if (last != '*' && last != '&' && last != ']' && last != ')' &&
        mang_delim(v, '(') == v.n) {
        for (;;) {
            if (mang_strip(&v, "const", false)) c = true;
            else if (mang_strip(&v, "volatile", false)) vol = true;
            else if (mang_strip(&v, "__restrict", false) || mang_strip(&v, "__restrict__", false)) r = true;
            else break;
        }
    }
    if ((c || vol || r) && !parameter) {
        if (r) mang_code(m, "r");
        if (vol) mang_code(m, "V");
        if (c) mang_code(m, "K");
        mang_type(m, v, false);
        mang_sub(m, mark);
        return;
    }
    if (!v.n) { m->failed = true; return; }
    if (last == '&' || last == '*') {
        bool rval = last == '&' && v.n >= 2 && v.p[v.n - 2] == '&';
        mang_view inner = mang_slice(v, 0, v.n - (rval ? 2 : 1));
        if (last == '*' && inner.n > 2 && !memcmp(inner.p + inner.n - 2, "::", 2)) {
            size_t k = inner.n - 2;
            while (k && !isspace((unsigned char)inner.p[k - 1])) k--;
            if (!k) { m->failed = true; return; }
            mang_code(m, "M");
            mang_type(m, mang_slice(inner, k, inner.n - 2), false);
            inner = mang_slice(inner, 0, k);
        } else mang_code(m, last == '*' ? "P" : rval ? "O" : "R");
        mang_type(m, inner, false);
        mang_sub(m, mark);
        return;
    }
    const char *builtin = mang_builtin(v);
    if (builtin) { mang_code(m, builtin); return; }
    size_t paren = mang_delim(v, '(');
    if (paren < v.n) {
        mang_view result = mang_slice(v, 0, paren);
        mang_view tail = mang_slice(v, paren, v.n);
        const char *end = memchr(tail.p, ')', tail.n);
        if (!end) { m->failed = true; return; }
        size_t close = (size_t)(end - tail.p);
        mang_view op = mang_slice(tail, 1, close);
        bool ptr = mang_eq(op, "*") || mang_eq(op, "&") || mang_eq(op, "&&");
        if (ptr) {
            mang_code(m, mang_eq(op, "*") ? "P" : mang_eq(op, "&") ? "R" : "O");
            tail = mang_slice(tail, close + 1, tail.n);
        } else if (parameter) mang_code(m, "P");
        if (ptr && tail.n && tail.p[0] == '[') mang_array(m, result, tail, false);
        else mang_function_type(m, result, tail);
        if (ptr || parameter) mang_sub(m, mark);
        return;
    }
    if (last == ']') {
        size_t bracket = mang_delim(v, '[');
        if (bracket == v.n) { m->failed = true; return; }
        mang_array(m, mang_slice(v, 0, bracket), mang_slice(v, bracket, v.n), parameter);
        return;
    }
    if (!mang_strip(&v, "struct", false) && !mang_strip(&v, "class", false))
        mang_strip(&v, "enum", false);
    if (v.n > 2 && !memcmp(v.p, "::", 2)) v = mang_slice(v, 2, v.n);
    for (size_t i = 0; i < m->fn->template_count; i++) {
        const char *formal = m->fn->template_params[i];
        if (!formal || !mang_eq(v, formal)) continue;
        mang_code(m, "T");
        if (i) mang_number(m, i - 1);
        mang_code(m, "_");
        mang_sub(m, mark);
        return;
    }
    mang_named(m, v);
}

static void mang_type(mang_ctx *m, mang_view v, bool parameter) {
    if (m->failed) return;
    if (!v.n || m->depth >= 64) { m->failed = true; return; }
    m->depth++;
    mang_type_body(m, mang_slice(v, 0, v.n), parameter);
    m->depth--;
}

static void mang_operator(mang_ctx *m, mang_view op) {
    static const struct { const char *op, *code; } operators[] = {
        {"new","nw"}, {"new[]","na"}, {"delete","dl"}, {"delete[]","da"},
        {"~","co"}, {"/","dv"}, {"%","rm"}, {"|","or"}, {"^","eo"}, {"=","aS"},
        {"+=","pL"}, {"-=","mI"}, {"*=","mL"}, {"/=","dV"}, {"%=","rM"},
        {"&=","aN"}, {"|=","oR"}, {"^=","eO"}, {"<<","ls"}, {">>","rs"},
        {"<<=","lS"}, {">>=","rS"}, {"==","eq"}, {"!=","ne"}, {"<","lt"},
        {">","gt"}, {"<=","le"}, {">=","ge"}, {"<=>","ss"}, {"!","nt"},
        {"&&","aa"}, {"||","oo"}, {"++","pp"}, {"--","mm"}, {",","cm"},
        {"->*","pm"}, {"->","pt"}, {"()","cl"}, {"[]","ix"}, {"co_await","aw"}
    };
    bool unary = m->fn->param_count == (size_t)(m->fn->kind == CXX_FREE || m->fn->is_static);
    if (mang_eq(op, "new []")) mang_code(m, "na");
    else if (mang_eq(op, "delete []")) mang_code(m, "da");
    else if (mang_eq(op, "+")) mang_code(m, unary ? "ps" : "pl");
    else if (mang_eq(op, "-")) mang_code(m, unary ? "ng" : "mi");
    else if (mang_eq(op, "*")) mang_code(m, unary ? "de" : "ml");
    else if (mang_eq(op, "&")) mang_code(m, unary ? "ad" : "an");
    else {
        for (size_t i = 0; i < sizeof(operators) / sizeof(*operators); i++) {
            if (mang_eq(op, operators[i].op)) { mang_code(m, operators[i].code); return; }
        }
        mang_code(m, "cv");
        mang_type(m, op, false);
    }
}

static void mang_function(mang_ctx *m, CxxVariant variant) {
    const CxxFunction *f = m->fn;
    mang_view name = mang_text(f->name);
    mang_view owner = mang_text(f->owner);
    mang_view full = mang_text(f->qualified_name);
    if (full.n >= 2 && !memcmp(full.p, "::", 2)) full = mang_slice(full, 2, full.n);
    if (name.n && full.n >= name.n + 2 && !memcmp(full.p + full.n - name.n, name.p, name.n) &&
        !memcmp(full.p + full.n - name.n - 2, "::", 2))
        owner = mang_slice(full, 0, full.n - name.n - 2);
    if (!name.n && full.n) {
        size_t at = 0;
        name = full;
        for (;;) {
            size_t colon = mang_delim(name, ':');
            if (colon == name.n || colon + 2 >= name.n || name.p[colon + 1] != ':') break;
            at += colon + 2;
            name = mang_slice(full, at, full.n);
        }
        if (at) owner = mang_slice(full, 0, at - 2);
    }
    if (owner.n >= 2 && !memcmp(owner.p, "::", 2)) owner = mang_slice(owner, 2, owner.n);
    if (!name.n || (f->kind != CXX_FREE && !owner.n)) { m->failed = true; return; }
    if ((f->is_objc || f->is_extern_c) && f->symbol && *f->symbol) {
        mang_bytes(m, mang_text(f->symbol + (f->symbol[0] == '_')));
        return;
    }
    if (f->is_extern_c || (!owner.n && mang_eq(name, "main"))) {
        mang_bytes(m, name);
        return;
    }
    mang_code(m, "_Z");
    bool nested = owner.n && !mang_eq(owner, "std");
    if (nested) {
        mang_code(m, "N");
        if (f->is_volatile) mang_code(m, "V");
        if (f->is_const) mang_code(m, "K");
        if (f->ref_qualifier == CXX_LVALUE) mang_code(m, "R");
        if (f->ref_qualifier == CXX_RVALUE) mang_code(m, "O");
    }
    mang_mark prefix = mang_here(m);
    if (nested) mang_path(m, owner, true);
    else if (owner.n) mang_code(m, "St");
    if (f->is_static && f->kind == CXX_FREE) mang_code(m, "L");
    bool result = false;
    if (f->kind == CXX_CONSTRUCTOR) {
        mang_code(m, variant == CXX_BASE ? "C2" : "C1");
    } else if (f->kind == CXX_DESTRUCTOR) {
        mang_code(m, variant == CXX_BASE ? "D2" : variant == CXX_DELETING ? "D0" : "D1");
    } else if (mang_strip(&name, "operator", false)) {
        mang_operator(m, name);
    } else {
        size_t lt = mang_delim(name, '<');
        mang_identifier(m, mang_slice(name, 0, lt));
        if (lt < name.n) {
            if (name.p[name.n - 1] != '>') { m->failed = true; return; }
            mang_sub(m, prefix);
            mang_args(m, mang_slice(name, lt + 1, name.n - 1));
            result = true;
        }
    }
    if (nested) mang_code(m, "E");
    if (result) mang_type(m, mang_text(f->return_type), false);
    if (!f->param_count && !f->is_variadic) mang_code(m, "v");
    for (size_t i = 0; i < f->param_count && !m->failed; i++)
        mang_type(m, mang_text(f->params[i].type), true);
    if (f->is_variadic) mang_code(m, "z");
}

bool cxx_mangle(const CxxFunction *f, CxxVariant variant, char *out, size_t capacity) {
    if (!out || !capacity) return false;
    out[0] = '\0';
    if (!f || f->is_dependent || (f->param_count && !f->params) || (f->template_count && !f->template_params) ||
        (unsigned)f->kind > CXX_DESTRUCTOR || (unsigned)variant > CXX_DELETING ||
        (variant == CXX_DELETING && f->kind != CXX_DESTRUCTOR) ||
        (variant == CXX_BASE && f->kind != CXX_CONSTRUCTOR && f->kind != CXX_DESTRUCTOR))
        return false;
    CxxFunction signature = *f;
    if (f->template_pattern) {
        signature.params = f->template_pattern->params;
        signature.param_count = f->template_pattern->param_count;
        signature.return_type = f->template_pattern->return_type;
        if (signature.param_count && !signature.params) return false;
    }
    mang_ctx m = {.fn = &signature};
    mang_function(&m, variant);
    bool ok = !m.failed && m.output.n && m.output.n < capacity;
    if (ok) {
        memcpy(out, m.output.p, m.output.n);
        out[m.output.n] = '\0';
    }
    free(m.output.p);
    free(m.expanded.p);
    free(m.table);
    return ok;
}

/* END */
