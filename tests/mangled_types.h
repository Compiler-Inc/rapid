/* mangled_types.h: reads the mangled types of a tree dump, only far enough to list the
 * nominal types in them. An operator that is not known makes the whole type unread. */
#ifndef MANGLED_TYPES_H
#define MANGLED_TYPES_H

#include "../compiler/arena.h"
#include <stdio.h>
#include <stdlib.h>

typedef enum MtKind { MT_MODULE, MT_IDENT, MT_NOMINAL, MT_ALIAS, MT_LIST, MT_FIRST, MT_TYPE, MT_MARK, MT_REQ } MtKind;

typedef struct Mt {
    MtKind kind;
    char letter;                    /* V C O P a; of a type: G bound, g optional, c function, t tuple, s array, u generic */
    StrView text;
    struct Mt **kids;               /* of a nominal: its context only */
    uint32_t count;
} Mt;

typedef struct MtRead {
    Arena *arena;
    const char *p, *end;
    Mt *stack[512];
    uint32_t depth;
    Mt *subs[1024];
    uint32_t sub_count;
    StrView words[26];
    uint32_t word_count;
    const char *why;
    char bad[8];
} MtRead;

static bool mt_fail(MtRead *m, const char *why) {
    if (!m->why) {
        m->why = why;
        size_t n = (size_t)(m->end - m->p) < sizeof(m->bad) - 1 ? (size_t)(m->end - m->p) : sizeof(m->bad) - 1;
        memcpy(m->bad, m->p, n);
        m->bad[n] = 0;
    }
    return false;
}

static bool mt_push(MtRead *m, Mt *n) {
    if (m->depth == 512) return mt_fail(m, "too deep");
    m->stack[m->depth++] = n;
    return true;
}

static Mt *mt_node(MtRead *m, MtKind k, StrView text) {
    Mt *n = ARENA_ALLOC(m->arena, Mt);
    n->kind = k;
    n->text = text;
    return n;
}

static bool mt_sub(MtRead *m, Mt *n) {
    if (m->sub_count == 1024) return mt_fail(m, "too many substitutions");
    m->subs[m->sub_count++] = n;
    return true;
}

static Mt *mt_pop(MtRead *m) {
    if (m->depth) return m->stack[--m->depth];
    mt_fail(m, "nothing left to take");
    return NULL;
}

static bool mt_digit(char c) { return c >= '0' && c <= '9'; }
static bool mt_upper(char c) { return c >= 'A' && c <= 'Z'; }
static bool mt_lower(char c) { return c >= 'a' && c <= 'z'; }

static uint32_t mt_number(MtRead *m) {
    uint32_t n = 0;
    while (m->p < m->end && mt_digit(*m->p) && n < 100000) n = n * 10 + (uint32_t)(*m->p++ - '0');
    return n;
}

/* `_` is 0, `0_` is 1. */
static uint32_t mt_index(MtRead *m) {
    uint32_t n = 0;
    if (m->p < m->end && mt_digit(*m->p)) n = mt_number(m) + 1;
    if (m->p < m->end && *m->p == '_') m->p++;
    else mt_fail(m, "bad index");
    return n;
}

static void mt_add_words(MtRead *m, StrView s) {
    uint32_t start = UINT32_MAX;
    for (uint32_t i = 0; i <= s.len; i++) {
        char c = i < s.len ? s.ptr[i] : 0, prev = i ? s.ptr[i - 1] : 0;
        bool ends = !c || c == '_' || (!mt_upper(prev) && mt_upper(c));
        if (start != UINT32_MAX && ends) {
            if (i - start >= 2 && m->word_count < 26) m->words[m->word_count++] = sv_make(s.ptr + start, i - start);
            start = UINT32_MAX;
        }
        if (start == UINT32_MAX && c && c != '_' && !mt_digit(c)) start = i;
    }
}

static bool mt_identifier(MtRead *m) {
    char *out = arena_alloc(m->arena, (size_t)(m->end - m->p) * 8 + 512, 1);
    uint32_t len = 0;
    bool words = false;
    if (*m->p == '0') {
        m->p++;
        if (m->p < m->end && *m->p == '0') return mt_fail(m, "an encoded identifier");
        words = true;
    }
    do {
        while (words && m->p < m->end && (mt_lower(*m->p) || mt_upper(*m->p))) {
            uint32_t w = (uint32_t)(mt_lower(*m->p) ? *m->p - 'a' : *m->p - 'A');
            words = mt_lower(*m->p++);
            if (w >= m->word_count) return mt_fail(m, "no such word");
            if (len + m->words[w].len > 400) return mt_fail(m, "a long identifier");
            memcpy(out + len, m->words[w].ptr, m->words[w].len);
            len += m->words[w].len;
        }
        if (m->p < m->end && *m->p == '0') { m->p++; break; }
        uint32_t n = mt_number(m);
        if (!n || n > (size_t)(m->end - m->p)) return mt_fail(m, "bad identifier");
        memcpy(out + len, m->p, n);
        mt_add_words(m, sv_make(out + len, n));
        len += n;
        m->p += n;
    } while (words);
    Mt *id = mt_node(m, MT_IDENT, sv_make(out, len));
    return mt_sub(m, id) && mt_push(m, id);
}

static Mt *mt_nominal(MtRead *m, char letter, Mt *context, StrView name) {
    Mt *n = mt_node(m, letter == 'a' ? MT_ALIAS : MT_NOMINAL, name);
    n->letter = letter;
    n->count = 1;
    n->kids = ARENA_ALLOC_N(m->arena, Mt *, 1);
    n->kids[0] = context;
    return n;
}

static bool mt_known(MtRead *m, const char *table, char c, const char *module) {
    for (const char *t = table; *t;) {
        const char *end = strchr(t, ' ');
        if (!end) end = t + strlen(t);
        if (t[0] == c)
            return mt_push(m, mt_nominal(m, t[1], mt_node(m, MT_MODULE, sv_from_cstr(module)), sv_make(t + 2, (uint32_t)(end - t - 2))));
        t = *end ? end + 1 : end;
    }
    return mt_fail(m, "an unknown standard type");
}

static const char MT_SWIFT[] =
    "aVArray bVBool DVDictionary dVDouble fVFloat hVSet IVDefaultIndices iVInt JVCharacter NVClosedRange nVRange "
    "OVObjectIdentifier PVUnsafePointer pVUnsafeMutablePointer RVUnsafeBufferPointer rVUnsafeMutableBufferPointer SVString "
    "sVSubstring uVUInt VVUnsafeRawPointer vVUnsafeMutableRawPointer WVUnsafeRawBufferPointer wVUnsafeMutableRawBufferPointer "
    "qOOptional BPBinaryFloatingPoint EPEncodable ePDecodable FPFloatingPoint GPRandomNumberGenerator HPHashable jPNumeric "
    "KPBidirectionalCollection kPRandomAccessCollection LPComparable lPCollection MPMutableCollection "
    "mPRangeReplaceableCollection QPEquatable TPSequence tPIteratorProtocol UPUnsignedInteger XPRangeExpression "
    "YPRawRepresentable yPStringProtocol xPStrideable ZPSignedInteger zPBinaryInteger";
static const char MT_CONCURRENCY[] =
    "APActor CVCheckedContinuation cVUnsafeContinuation EVCancellationError eVUnownedSerialExecutor FPExecutor "
    "fPSerialExecutor GVTaskGroup gVThrowingTaskGroup hPTaskExecutor IPAsyncIteratorProtocol iPAsyncSequence JVUnownedJob "
    "LPGlobalActor MCMainActor PVTaskPriority SVAsyncStream sVAsyncThrowingStream TVTask tVUnsafeCurrentTask";

static Mt *mt_wrap(MtRead *m, uint32_t from) {
    Mt *t = mt_node(m, MT_TYPE, sv_empty());
    t->count = m->depth - from;
    t->kids = ARENA_ALLOC_N(m->arena, Mt *, t->count + 1);
    memcpy(t->kids, m->stack + from, t->count * sizeof(Mt *));
    m->depth = from;
    return t;
}

/* Everything since the `y` that starts a list. */
static uint32_t mt_list_start(MtRead *m) {
    uint32_t i = m->depth;
    while (i && m->stack[i - 1]->kind != MT_LIST) i--;
    if (!i) mt_fail(m, "a list without a start");
    return i ? i - 1 : 0;
}

/* The elements of a tuple or protocol list: `y`, or the first one, a mark, and the rest. */
static uint32_t mt_elements(MtRead *m) {
    if (m->depth && m->stack[m->depth - 1]->kind == MT_LIST) return m->depth - 1;
    uint32_t i = m->depth;
    while (i && m->stack[i - 1]->kind != MT_FIRST) i--;
    if (i < 2) { mt_fail(m, "a tuple without a first element"); return 0; }
    i--;                                                /* the mark; the element is in front of it */
    uint32_t e = i - 1;
    while (e && (m->stack[e]->kind == MT_MARK || m->stack[e]->kind == MT_IDENT)) e--;
    return e;
}

static bool mt_wrap_push(MtRead *m, uint32_t from, bool substitutes) {
    if (m->why) return false;
    Mt *t = mt_wrap(m, from);
    return (!substitutes || mt_sub(m, t)) && mt_push(m, t);
}

/* What the last node is, for readers of the tree. */
static bool mt_mark_as(MtRead *m, bool ok, char letter) {
    if (ok && !m->why) m->stack[m->depth - 1]->letter = letter;
    return ok;
}

static bool mt_wrap_top(MtRead *m, uint32_t n, bool substitutes) {
    if (m->depth < n) return mt_fail(m, "nothing left to take");
    return mt_wrap_push(m, m->depth - n, substitutes);
}

static bool mt_repeat(MtRead *m, uint32_t n, Mt *node) {
    for (uint32_t i = 0; i < n; i++) if (!mt_push(m, node)) return false;
    return true;
}

static bool mt_substitution(MtRead *m) {                /* after `A` */
    while (m->p < m->end) {
        uint32_t n = mt_digit(*m->p) ? mt_number(m) : 0;
        if (m->p >= m->end) break;
        char c = *m->p++;
        uint32_t i = c == '_' ? (n ? n + 26 : 26) : mt_lower(c) ? (uint32_t)(c - 'a') : (uint32_t)(c - 'A');
        if (c == '_' && m->p[-2] >= '0' && m->p[-2] <= '9') i = n + 27;
        if (i >= m->sub_count) return mt_fail(m, "no such substitution");
        if (!mt_repeat(m, c == '_' || !n ? 1 : n, m->subs[i])) return false;
        if (!mt_lower(c)) return true;
    }
    return mt_fail(m, "bad substitution");
}

static bool mt_standard(MtRead *m) {                    /* after `S` */
    uint32_t n = mt_digit(*m->p) ? mt_number(m) : 1;
    char c = *m->p++;
    if (c == 'o') return mt_push(m, mt_node(m, MT_MODULE, sv_from_cstr("__C")));
    if (c == 'C') return mt_push(m, mt_node(m, MT_MODULE, sv_from_cstr("__C_Synthesized")));
    if (c == 'g') {
        if (!mt_known(m, MT_SWIFT, 'q', "Swift")) return false;
        return mt_mark_as(m, mt_wrap_top(m, 2, true), 'g');
    }
    bool ok = c == 'c' ? mt_known(m, MT_CONCURRENCY, *m->p++, "Swift") : mt_known(m, MT_SWIFT, c, "Swift");
    return ok && mt_repeat(m, n - 1, m->stack[m->depth - 1]);
}

static bool mt_make_nominal(MtRead *m, char letter) {
    Mt *name = mt_pop(m);
    if (name && name->kind == MT_MARK) name = mt_pop(m);    /* a related or private name */
    Mt *context = mt_pop(m);
    if (!name || !context) return false;
    if (name->kind != MT_IDENT) return mt_fail(m, "a type without a name");
    if (context->kind == MT_IDENT) context = mt_node(m, MT_MODULE, context->text);
    Mt *n = mt_nominal(m, letter, context, name->text);
    return mt_sub(m, n) && mt_push(m, n);
}

/* A place in an extension counts as a place in the type itself. */
static bool mt_extension(MtRead *m) {
    while (m->depth && m->stack[m->depth - 1]->kind == MT_REQ) m->depth--;
    if (!mt_pop(m) || !m->depth) return mt_fail(m, "an extension without a type");
    Mt *t = m->stack[m->depth - 1];
    return t->kind == MT_NOMINAL ? mt_sub(m, t) : mt_fail(m, "an extension of something else");
}

static bool mt_param_index(MtRead *m) {                 /* z, `_`, `0_`, `d__` */
    if (*m->p == 'z') { m->p++; return true; }
    if (*m->p == 'd') { m->p++; mt_index(m); }
    if (*m->p == 's') { m->p++; return true; }
    mt_index(m);
    return !m->why;
}

/* A member of a parameter: its name, and the protocol that declares it. The protocol is not
 * written in the source, so it does not count. */
static bool mt_dependent(MtRead *m, bool index, bool list) {
    if (index && !mt_param_index(m)) return false;
    if (list) m->depth = mt_elements(m);
    else {
        Mt *t = mt_pop(m);
        if (t && t->kind == MT_NOMINAL) t = mt_pop(m);
        if (!t || t->kind != MT_IDENT) return mt_fail(m, "a member without a name");
    }
    if (m->why) return false;
    Mt *d = mt_node(m, MT_MARK, sv_empty());
    d->kind = MT_TYPE;
    return mt_sub(m, d) && mt_push(m, d);
}

static bool mt_q(MtRead *m) {                           /* after `Q` */
    char c = *m->p++;
    if (c == 'z') return mt_dependent(m, false, false);
    if (c == 'y') return mt_dependent(m, true, false);
    if (c == 'Z') return mt_dependent(m, false, true);
    if (c == 'Y') return mt_dependent(m, true, true);
    if (c == 'x') { Mt *t = mt_pop(m); return t && mt_wrap_top(m, 1, true); }
    if (c == 'r' || c == 'R') {
        if (c == 'R') mt_index(m);
        return mt_push(m, mt_node(m, MT_TYPE, sv_empty()));
    }
    if (c == 'p') return mt_wrap_top(m, 2, true);
    if (c == 'P') return mt_wrap_push(m, mt_elements(m), true);
    if (c == 'e') return mt_wrap_top(m, 1, true);
    m->p--;
    return mt_fail(m, "an unknown Q");
}

static bool mt_requirement(MtRead *m) {                 /* after `R` */
    char c = *m->p;
    uint32_t take = 1;
    bool index = true, member = false;
    if (strchr("bpstPlLiIBCTtSQXcmMEvVhg", c) && c) m->p++;
    if (c == 'p' || c == 't' || c == 'b') member = c != 'b';
    if (c == 'P' || c == 'T') { index = c == 'P'; member = true; }
    if (c == 'l' || c == 'L' || c == 'm' || c == 'M') take = 0;
    if (c == 'i' || c == 'I' || c == 'v') take = 0;
    if (c == 'I') return mt_fail(m, "a suppressed member requirement");
    if (c == 'i') mt_index(m);
    if (c == 'L') return mt_fail(m, "a layout of a member");
    if (index && !mt_param_index(m)) return false;
    if (c == 'l' || c == 'm') { if (m->p < m->end) m->p++; }
    if (member && c != 'P' && c != 'T') {
        Mt *t = mt_pop(m);
        if (t && t->kind == MT_NOMINAL) t = mt_pop(m);
        if (!t || t->kind != MT_IDENT) return mt_fail(m, "a requirement of an unnamed member");
    } else if (member) return mt_fail(m, "a requirement of a member path");
    Mt *req = mt_node(m, MT_REQ, sv_empty());
    if (take) {
        Mt *t = mt_pop(m);
        if (!t) return false;
        req->kids = ARENA_ALLOC_N(m->arena, Mt *, 1);
        req->kids[0] = t;
        req->count = 1;
    }
    return mt_push(m, req);
}

static bool mt_builtin(MtRead *m) {                     /* after `B` */
    char c = *m->p++;
    if (c == 'i' || c == 'f') mt_index(m);
    if (c == 'v') { mt_index(m); mt_pop(m); }
    if (m->why) return false;
    Mt *t = mt_node(m, MT_TYPE, sv_empty());
    return mt_sub(m, t) && mt_push(m, t);
}

/* Parameters, result, and marks in between; the result comes first. */
static bool mt_function(MtRead *m) {
    while (m->depth && m->stack[m->depth - 1]->kind == MT_MARK) m->depth--;
    if (m->depth < 2) return mt_fail(m, "a function without a type");
    bool none = m->stack[m->depth - 1]->kind == MT_LIST;
    if (none) m->stack[m->depth - 1] = mt_node(m, MT_TYPE, sv_empty());
    if (m->stack[m->depth - 2]->kind == MT_LIST) m->stack[m->depth - 2] = mt_node(m, MT_TYPE, sv_empty());
    return mt_mark_as(m, mt_wrap_top(m, 2, true), 'c');
}

static bool mt_x(MtRead *m) {                           /* after `X` */
    char c = *m->p++;
    if (strchr("EAKBCUfFzL", c) && c) return mt_function(m);
    if (c == 'l') return mt_wrap_push(m, mt_elements(m), true);
    if (c == 'c') {
        Mt *super = mt_pop(m);
        return super && mt_wrap_push(m, mt_elements(m), true) && mt_push(m, super) && mt_wrap_top(m, 2, true);
    }
    if (c == 'p' || c == 'D' || c == 'o' || c == 'u' || c == 'w') return mt_wrap_top(m, 1, true);
    if (c == 'm' || c == 'M') { m->p++; return mt_wrap_top(m, 1, true); }
    if (c == 'S') {
        char s = *m->p++;
        const char *known = s == 'q' ? "q" : s == 'a' ? "a" : s == 'D' ? "D" : NULL;
        if (!known) { m->p--; return mt_fail(m, "an unknown XS"); }
        if (!mt_known(m, MT_SWIFT, *known, "Swift")) return false;
        return mt_mark_as(m, mt_wrap_top(m, s == 'D' ? 3 : 2, true), s == 'q' ? 'g' : 's');
    }
    m->p--;
    return mt_fail(m, "an unknown X");
}

static bool mt_y(MtRead *m) {                           /* after `Y` */
    char c = *m->p++;
    if (strchr("abiTuAjkltCrR", c) && c) return mt_push(m, mt_node(m, MT_MARK, sv_empty()));
    if (c == 'c' || c == 'K') {                         /* an actor or error type goes with the function */
        Mt *t = mt_pop(m);
        if (!t || !m->depth) return false;
        return mt_push(m, t) && mt_wrap_top(m, 2, false);
    }
    m->p--;
    return mt_fail(m, "an unknown Y");
}

static bool mt_signature(MtRead *m, bool counts) {
    while (counts && m->p < m->end && *m->p != 'l') {
        if (*m->p == 'z') m->p++;
        else mt_index(m);
        if (m->why) return false;
    }
    if (counts) m->p++;
    uint32_t from = m->depth;
    while (from && m->stack[from - 1]->kind == MT_REQ) from--;
    Mt *t = mt_wrap(m, from);
    t->kind = MT_REQ;
    return mt_push(m, t);
}

static bool mt_step(MtRead *m) {
    char c = *m->p;
    if (mt_digit(c)) return mt_identifier(m);
    m->p++;
    switch (c) {
        case 'A': return mt_substitution(m);
        case 'B': return mt_builtin(m);
        case 'S': return mt_standard(m);
        case 's': return mt_push(m, mt_node(m, MT_MODULE, sv_from_cstr("Swift")));
        case 'V': case 'C': case 'O': case 'P': case 'a': return mt_make_nominal(m, c);
        case 'E': return mt_extension(m);
        case 'L':
            if (*m->p == 'L') {                         /* a private name: the file's name is not wanted */
                m->p++;
                Mt *file = mt_pop(m);
                return file != NULL;
            }
            if (*m->p == 'l') { m->p++; return mt_pop(m) != NULL; }
            if (mt_lower(*m->p) || mt_upper(*m->p)) { m->p++; return true; }
            mt_index(m);
            return !m->why;
        case 'y': return mt_push(m, mt_node(m, MT_LIST, sv_empty()));
        case '_': return mt_push(m, mt_node(m, MT_FIRST, sv_empty()));
        case 't': return mt_mark_as(m, mt_wrap_push(m, mt_elements(m), true), 't');
        case 'p': return mt_wrap_push(m, mt_elements(m), true);
        case 'G': return mt_mark_as(m, mt_wrap_push(m, mt_list_start(m) ? mt_list_start(m) - 1 : 0, true), 'G');
        case 'c': return mt_function(m);
        case 'm': return mt_wrap_top(m, 1, true);
        case 'd': case 'z': case 'h': case 'n': case 'K': return mt_push(m, mt_node(m, MT_MARK, sv_empty()));
        case 'x': return mt_push(m, mt_node(m, MT_TYPE, sv_empty()));
        case 'q': m->p += 0; return mt_param_index(m) && mt_push(m, mt_node(m, MT_TYPE, sv_empty()));
        case 'Q': return mt_q(m);
        case 'R': return mt_requirement(m);
        case 'X': return mt_x(m);
        case 'Y': return mt_y(m);
        case 'l': return mt_signature(m, false);
        case 'r': return mt_signature(m, true);
        case 'u': return mt_mark_as(m, mt_wrap_top(m, 2, true), 'u');
        case 'D': return true;
        case '$': mt_index(m); return !m->why && mt_push(m, mt_node(m, MT_TYPE, sv_empty()));
        default: m->p--; return mt_fail(m, "an unknown operator");
    }
}

/* The type, or NULL with the reason in m->why and the text there in m->bad. */
static Mt *mt_read(MtRead *m, Arena *arena, const char *mangled) {
    memset(m, 0, offsetof(MtRead, stack));
    m->depth = m->sub_count = m->word_count = 0;
    m->why = NULL;
    m->arena = arena;
    if (strncmp(mangled, "$s", 2)) { mt_fail(m, "not a Swift type"); return NULL; }
    m->p = mangled + 2;
    m->end = mangled + strlen(mangled);
    while (m->p < m->end) if (!mt_step(m)) return NULL;
    if (m->depth != 1) { mt_fail(m, "parts are left over"); return NULL; }
    return m->stack[0];
}

/* The nominal types in it, without those that only say where another one is. */
static void mt_list(const Mt *t, const Mt ***items, uint32_t *count, uint32_t *cap) {
    if (t->kind == MT_NOMINAL || t->kind == MT_ALIAS) {
        if (*count == *cap) {
            *cap = *cap ? *cap * 2 : 32;
            *items = realloc(*items, *cap * sizeof(**items));
            if (!*items) exit(2);
        }
        (*items)[(*count)++] = t;
        return;
    }
    for (uint32_t i = 0; i < t->count; i++) mt_list(t->kids[i], items, count, cap);
}

/* "Outer.Inner", and the module in front in *module. */
static void mt_path(const Mt *t, char *out, size_t cap, StrView *module) {
    const Mt *up = t->count ? t->kids[0] : NULL;
    size_t n = 0;
    out[0] = 0;
    if (up && (up->kind == MT_NOMINAL || up->kind == MT_ALIAS)) {
        mt_path(up, out, cap, module);
        n = strlen(out);
        snprintf(out + n, cap - n, ".");
        n = strlen(out);
    } else if (up) {
        *module = up->text;
    }
    snprintf(out + n, cap - n, "%.*s", (int)t->text.len, t->text.ptr);
}

#endif /* MANGLED_TYPES_H */
