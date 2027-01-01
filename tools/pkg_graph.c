#define _POSIX_C_SOURCE 200809L
#include "pkg_graph.h"

#include <ctype.h>
#include <limits.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

/* SHARED STORAGE */

typedef struct PgTrait {
    const char *name;
    PgStrings enabled_traits;
} PgTrait;

typedef struct PgCtx {
    PgGraph g;
    const char *src, *end;
    size_t bom;
    struct PgBlock *blocks;
    size_t bytes_left;
    struct PgSlot *names;
    size_t mask;
    struct PgWatch **watches;
    size_t watch_mask;
    PgStrings *ignored;
    PgTrait *traits;
    size_t trait_count;
    size_t *offsets, *users, *order;
    const char *cycle, *root;
    jmp_buf abort_parse;
    PgError *error;
} PgCtx;

#define PG_PUSH(ctx, array, count, value) do { \
    if (!(count) || !((count) & ((count) - 1))) \
        (array) = pg_grow((ctx), (array), (count), sizeof(*(array))); \
    (array)[(count)++] = (value); \
} while (0)
/* The graph owns an arena. Parse failures can discard partial syntax trees
 * and declaration arrays without walking them or leaking side allocations. */
typedef struct PgBlock {
    struct PgBlock *next;
    size_t used, size;
    max_align_t data[];
} PgBlock;

static _Noreturn void pg_fail(PgCtx *ctx, PgStatus code, const char *at, const char *fmt, ...) {
    PgError *e = ctx->error;
    if (e) {
        e->code = code;
        e->line = e->column = 1;
        if (at && (uintptr_t)at >= (uintptr_t)ctx->src && (uintptr_t)at <= (uintptr_t)ctx->end) {
            e->offset = ctx->bom + (size_t)(at - ctx->src);
            for (const char *p = ctx->src; p < at; ++p) {
                if (*p == '\n' || (*p == '\r' && (p + 1 == at || p[1] != '\n'))) {
                    ++e->line;
                    e->column = 1;
                } else ++e->column;
            }
        }
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(e->message, sizeof(e->message), fmt, ap);
        va_end(ap);
    }
    longjmp(ctx->abort_parse, 1);
}

static void *pg_alloc(PgCtx *ctx, size_t bytes) {
    const size_t mask = _Alignof(max_align_t) - 1;
    if (bytes > SIZE_MAX - mask - sizeof(PgBlock))
        pg_fail(ctx, PG_LIMIT, NULL, "graph allocation is too large");
    size_t n = ((bytes ? bytes : 1) + mask) & ~mask;
    if (n > ctx->bytes_left) pg_fail(ctx, PG_LIMIT, NULL, "manifest expansion is too large");
    ctx->bytes_left -= n;
    PgBlock *b = ctx->blocks;
    if (!b || n > b->size - b->used) {
        size_t size = n > 32768 ? n : 32768;
        b = calloc(1, sizeof(*b) + size);
        if (!b) pg_fail(ctx, PG_NOMEM, NULL, "out of memory");
        b->size = size;
        b->next = ctx->blocks;
        ctx->blocks = b;
    }
    void *p = (unsigned char *)b->data + b->used;
    b->used += n;
    return p;
}

static void *pg_grow(PgCtx *ctx, void *prev, size_t count, size_t width) {
    if (count > SIZE_MAX / 2 / width)
        pg_fail(ctx, PG_LIMIT, NULL, "too many elements");
    void *p = pg_alloc(ctx, (count ? 2 * count : 1) * width);
    if (count) memcpy(p, prev, count * width);
    return p;
}

static char *pg_copy(PgCtx *ctx, const char *s, size_t n) {
    if (n == SIZE_MAX) pg_fail(ctx, PG_LIMIT, NULL, "string is too long");
    char *copy = pg_alloc(ctx, n + 1);
    if (n) memcpy(copy, s, n);
    return copy;
}

static char *pg_fmt(PgCtx *ctx, const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    int len = vsnprintf(NULL, 0, fmt, args);
    va_end(args);
    if (len < 0) pg_fail(ctx, PG_LIMIT, NULL, "invalid string length");
    char *s = pg_alloc(ctx, (size_t)len + 1);
    va_start(args, fmt);
    vsnprintf(s, (size_t)len + 1, fmt, args);
    va_end(args);
    return s;
}

static const char *pg_join(PgCtx *ctx, const char *dir, const char *path) {
    if (!path || !*path || !strcmp(path, ".")) return dir ? dir : "";
    if (!dir || !*dir || !strcmp(dir, ".") || *path == '/') return path;
    size_t a = strlen(dir), b = strlen(path);
    if (a > SIZE_MAX - b - 2) pg_fail(ctx, PG_LIMIT, NULL, "path is too long");
    char *joined = pg_alloc(ctx, a + b + 2);
    memcpy(joined, dir, a);
    if (dir[a - 1] != '/') joined[a++] = '/';
    memcpy(joined + a, path, b);
    return joined;
}

static const char *pg_identity(PgCtx *ctx, const char *location) {
    const char *end = location + strcspn(location, "?#");
    while (end > location && end[-1] == '/') --end;
    const char *start = end;
    while (start > location && start[-1] != '/' && start[-1] != ':') --start;
    if (end - start > 4 && !memcmp(end - 4, ".git", 4)) end -= 4;
    return pg_copy(ctx, start, (size_t)(end - start));
}

static uint64_t pg_hash(const char *s) {
    uint64_t h = UINT64_C(14695981039346656037);
    while (*s) h = (h ^ (uint8_t)*s++) * UINT64_C(1099511628211);
    return h;
}

static size_t pg_utf8(char *dest, uint32_t cp) {
    if (cp > 0x10ffff || (cp >= 0xd800 && cp <= 0xdfff)) return 0;
    if (cp < 0x80) { dest[0] = (char)cp; return 1; }
    unsigned n = cp <= 0x7ff ? 2 : cp <= 0xffff ? 3 : 4;
    for (unsigned i = n - 1; i; --i) {
        dest[i] = (char)(0x80 | (cp & 63));
        cp >>= 6;
    }
    dest[0] = (char)((n == 2 ? 0xc0 : n == 3 ? 0xe0 : 0xf0) | cp);
    return n;
}

static void pg_string(PgCtx *ctx, PgStrings *strings, const char *value) {
    PG_PUSH(ctx, strings->items, strings->count, value);
}

static PgTarget *pg_add_target(PgCtx *ctx, const char *name, PgKind kind) {
    if (!name || !*name) pg_fail(ctx, PG_SYNTAX, NULL, "target has no name");
    PgTarget t = {.name = name, .kind = kind};
    PG_PUSH(ctx, ctx->g.targets, ctx->g.target_count, t);
    return &ctx->g.targets[ctx->g.target_count - 1];
}

static void pg_dependency(PgCtx *ctx, PgTarget *target, const char *name,
                          PgDependencyKind kind, const char *package, const char *condition) {
    if (!name || !*name) pg_fail(ctx, PG_SYNTAX, NULL, "missing dependency name in %s", target->name);
    PgDependency d = {name, package, condition, kind, SIZE_MAX};
    PG_PUSH(ctx, target->dependencies, target->dependency_count, d);
}

/* PACKAGE PARSER */

/* Token ranges refer to the original manifest. Group openers jump to
 * their matching close so a nested call never contributes outer labels. */
typedef struct SwToken {
    const char *at, *text;
    uint32_t len, next;
} SwToken;

typedef struct SwExpr { size_t begin, end; } SwExpr;
typedef struct SwAddition { SwExpr value; bool single; } SwAddition;
typedef struct SwBinding {
    const char *name;
    SwExpr value;
    SwAddition *extra;
    size_t count;
    size_t active_at;
} SwBinding;
typedef struct SwParser {
    PgCtx *ctx;
    SwToken *tokens;
    size_t count, mask, budget;
    SwBinding *bindings;
} SwParser;
typedef void (*SwItem)(SwParser *, SwExpr, void *);

static bool sw_ident(unsigned char ch) {
    return ch == '_' || ch == '$' || isalpha(ch) || ch >= 128;
}

static const char *sw_comment(PgCtx *ctx, const char *p) {
    const char *start = p;
    if (p[1] == '/') {
        for (p += 2; p < ctx->end && *p != '\n' && *p != '\r'; ++p) {}
        return p;
    }
    size_t depth = 1;
    for (p += 2; ctx->end - p >= 2;) {
        if (p[0] == '/' && p[1] == '*') { ++depth; p += 2; }
        else if (p[0] == '*' && p[1] == '/') {
            p += 2;
            if (!--depth) return p;
        } else ++p;
    }
    pg_fail(ctx, PG_SYNTAX, start, "Unterminated block comment");
}

static const char *sw_quote(PgCtx *ctx, const char *start, size_t *hashes) {
    const char *p = start;
    while (p < ctx->end && *p == '#') ++p;
    *hashes = (size_t)(p - start);
    return p < ctx->end && *p == '"' ? p : NULL;
}

static bool sw_hashes(const char *p, const char *end, size_t n) {
    if (n > (size_t)(end - p)) return false;
    for (size_t i = 0; i < n; ++i) if (p[i] != '#') return false;
    return true;
}

static const char *sw_literal(PgCtx *ctx, const char *start, const char *quote,
                              size_t hashes, unsigned depth, const char **text);

/* Skip interpolations without interpreting expressions or executing code. */
static const char *sw_interpolation(PgCtx *ctx, const char *p, unsigned depth) {
    size_t open = 1;
    while (p < ctx->end) {
        size_t hashes;
        const char *quote = sw_quote(ctx, p, &hashes);
        if (quote) p = sw_literal(ctx, p, quote, hashes, depth, NULL);
        else if (hashes) p += hashes;
        else if (ctx->end - p >= 2 && *p == '/' && (p[1] == '/' || p[1] == '*'))
            p = sw_comment(ctx, p);
        else {
            if (*p == '(') ++open;
            if (*p++ == ')' && !--open) return p;
        }
    }
    pg_fail(ctx, PG_SYNTAX, p, "Unterminated string interpolation");
}

static const char *sw_literal(PgCtx *ctx, const char *start, const char *quote,
                              size_t hashes, unsigned depth, const char **text) {
    if (depth > 64) pg_fail(ctx, PG_LIMIT, start, "Too many nested interpolations");
    size_t width = ctx->end - quote >= 3 && !memcmp(quote, "\"\"\"", 3) ? 3 : 1;
    const char *body = quote + width, *p = body;
    bool escaped = false;
    while (p < ctx->end) {
        if (*p == '"' && (size_t)(ctx->end - p) >= width && !memcmp(p, quote, width) &&
            sw_hashes(p + width, ctx->end, hashes)) break;
        if (width == 1 && (*p == '\r' || *p == '\n'))
            pg_fail(ctx, PG_SYNTAX, start, "Unterminated string");
        if (*p == '\\' && sw_hashes(p + 1, ctx->end, hashes)) {
            escaped = true;
            p += hashes + 1;
            if (p == ctx->end) break;
            if (*p == '(') {
                p = sw_interpolation(ctx, p + 1, depth + 1);
                text = NULL;
            } else ++p;
        } else ++p;
    }
    if (p == ctx->end) pg_fail(ctx, PG_SYNTAX, start, "Unterminated string");
    const char *after = p + width + hashes;
    if (!text) return after;
    if (width == 3) {
        if (body < p && *body == '\r') ++body;
        if (body < p && *body == '\n') ++body;
        const char *tail = p;
        while (tail > body && (tail[-1] == ' ' || tail[-1] == '\t')) --tail;
        if (tail > body && tail[-1] == '\n') {
            p = tail - 1;
            if (p > body && p[-1] == '\r') --p;
        }
    }
    if (!escaped) {
        *text = pg_copy(ctx, body, (size_t)(p - body));
        return after;
    }
    char *decoded = pg_alloc(ctx, (size_t)(p - body) + 1);
    size_t len = 0;
    for (const char *q = body; q < p;) {
        if (*q != '\\' || !sw_hashes(q + 1, p, hashes)) {
            decoded[len++] = *q++;
            continue;
        }
        const char *escape = q;
        q += hashes + 1;
        if (q == p) pg_fail(ctx, PG_SYNTAX, escape, "Incomplete string escape");
        switch (*q++) {
        case 't': decoded[len++] = '\t'; break;
        case 'n': decoded[len++] = '\n'; break;
        case 'r': decoded[len++] = '\r'; break;
        case '\'': case '"': case '\\': decoded[len++] = q[-1]; break;
        case '\r': if (q < p && *q == '\n') ++q; break;
        case '\n': break;
        case 'u': {
            if (q == p || *q++ != '{') pg_fail(ctx, PG_SYNTAX, escape, "Invalid Unicode escape");
            uint32_t value = 0;
            unsigned digits = 0;
            while (q < p && isxdigit((unsigned char)*q)) {
                unsigned ch = (unsigned char)*q++;
                value = value * 16 + (ch <= '9' ? ch - '0' : (ch | 32u) - 'a' + 10);
                ++digits;
            }
            if (!value || digits > 8 || value > 0x10ffff || (value >= 0xd800 && value <= 0xdfff) ||
                q == p || *q++ != '}') pg_fail(ctx, PG_SYNTAX, escape, "Invalid Unicode scalar");
            len += pg_utf8(decoded + len, value);
            break;
        }
        default: pg_fail(ctx, PG_SYNTAX, escape, "Invalid string escape");
        }
    }
    decoded[len] = 0;
    *text = decoded;
    return after;
}

typedef struct SwConditional {
    bool parent, pending, has_else;
} SwConditional;

typedef struct SwBranches {
    SwConditional stack[128];
    size_t depth;
    bool enabled;
} SwBranches;

/* A host-dependent condition leaves the entire remaining chain unknown. */
static const char *sw_directive(PgCtx *ctx, SwBranches *branches, const char *start) {
    const char *p = start + 1;
    while (p < ctx->end && (sw_ident((unsigned char)*p) || isdigit((unsigned char)*p))) ++p;
    size_t n = (size_t)(p - start);
    bool first = n == 3 && !memcmp(start, "#if", 3);
    bool last = n == 6 && !memcmp(start, "#endif", 6);
    bool fallback = n == 5 && !memcmp(start, "#else", 5);
    if (first) {
        if (branches->depth == sizeof(branches->stack) / sizeof(branches->stack[0]))
            pg_fail(ctx, PG_LIMIT, start, "Too many nested conditions");
        branches->stack[branches->depth++] = (SwConditional){
            .parent = branches->enabled, .pending = branches->enabled
        };
    } else if (!last && !fallback && !(n == 7 && !memcmp(start, "#elseif", 7))) return start;
    if (!branches->depth) pg_fail(ctx, PG_SYNTAX, start, "Unmatched conditional directive");
    SwConditional *branch = &branches->stack[branches->depth - 1];
    if (last) {
        branches->enabled = branch->parent;
        --branches->depth;
        return p;
    }
    if (branch->has_else) pg_fail(ctx, PG_SYNTAX, start, "Unexpected branch after #else");
    if (fallback) {
        branch->has_else = true;
        branches->enabled = branch->pending;
        return p;
    }
    const char *expr = NULL, *end = NULL;
    while (p < ctx->end && *p != '\n' && *p != '\r') {
        if (ctx->end - p >= 2 && p[0] == '/' && (p[1] == '/' || p[1] == '*')) {
            p = sw_comment(ctx, p);
            continue;
        }
        if (!isspace((unsigned char)*p)) {
            if (!expr) expr = p;
            end = p + 1;
        }
        ++p;
    }
    if (!expr) pg_fail(ctx, PG_SYNTAX, start, "Missing compilation condition");
    branches->enabled = false;
    if (branch->pending) {
        bool negate = *expr == '!';
        if (negate) {
            ++expr;
            while (expr < end && isspace((unsigned char)*expr)) ++expr;
        }
        bool yes = end - expr == 4 && !memcmp(expr, "true", 4);
        bool no = end - expr == 5 && !memcmp(expr, "false", 5);
        if (!yes && !no) {
            ++ctx->g.unresolved_expressions;
            branch->pending = false;
        } else if (yes != negate) {
            branches->enabled = true;
            branch->pending = false;
        }
    }
    return p;
}

static void sw_lex(SwParser *s) {
    PgCtx *ctx = s->ctx;
    const char *p = ctx->src;
    uint32_t open = UINT32_MAX;
    SwBranches branches = {.enabled = true};
    while (p < ctx->end) {
        if (isspace((unsigned char)*p)) { ++p; continue; }
        if (ctx->end - p >= 2 && p[0] == '/' && (p[1] == '/' || p[1] == '*')) {
            p = sw_comment(ctx, p);
            continue;
        }
        if (s->count >= UINT32_MAX - 1) pg_fail(ctx, PG_LIMIT, p, "Too many manifest tokens");
        SwToken t = {.at = p, .next = (uint32_t)s->count + 1};
        size_t hashes;
        const char *quote = sw_quote(ctx, p, &hashes);
        if (!quote && hashes == 1) {
            const char *next = sw_directive(ctx, &branches, p);
            if (next != p) { p = next; continue; }
        }
        if (!branches.enabled) {
            if (quote) p = sw_literal(ctx, p, quote, hashes, 0, NULL);
            else p += hashes ? hashes : 1;
            continue;
        }
        if (quote) p = sw_literal(ctx, p, quote, hashes, 0, &t.text);
        else if (hashes) p += hashes;
        else if (sw_ident((unsigned char)*p)) {
            do ++p; while (p < ctx->end && (sw_ident((unsigned char)*p) || isdigit((unsigned char)*p)));
        } else if (*p == '\x60') {
            ++p;
            while (p < ctx->end && *p != '\x60') ++p;
            if (p == ctx->end) pg_fail(ctx, PG_SYNTAX, t.at, "Unterminated escaped identifier");
            ++p;
        } else if (strchr("([{", *p)) {
            t.next = open;
            open = (uint32_t)s->count;
            ++p;
        } else if (strchr(")]}", *p)) {
            char expect = *p == ')' ? '(' : *p == ']' ? '[' : '{';
            if (open == UINT32_MAX || *s->tokens[open].at != expect)
                pg_fail(ctx, PG_SYNTAX, p, "Mismatched closing delimiter");
            uint32_t prev = s->tokens[open].next;
            s->tokens[open].next = t.next;
            open = prev;
            ++p;
        } else ++p;
        if ((size_t)(p - t.at) > UINT32_MAX) pg_fail(ctx, PG_LIMIT, t.at, "Token too long");
        t.len = (uint32_t)(p - t.at);
        PG_PUSH(ctx, s->tokens, s->count, t);
    }
    if (branches.depth) pg_fail(ctx, PG_SYNTAX, ctx->end, "Missing #endif");
    if (open != UINT32_MAX) pg_fail(ctx, PG_SYNTAX, s->tokens[open].at, "Unclosed delimiter");
    s->budget = s->count * 64 + 4096;
}

static bool sw_is(SwParser *s, size_t pos, const char *word) {
    return pos < s->count && s->tokens[pos].len == strlen(word) &&
           !memcmp(s->tokens[pos].at, word, s->tokens[pos].len);
}

static const char *sw_at(SwParser *s, size_t pos) {
    return pos < s->count ? s->tokens[pos].at : s->ctx->end;
}

static const char *sw_id(SwParser *s, size_t pos) {
    if (pos >= s->count) return NULL;
    SwToken *t = &s->tokens[pos];
    bool ticks = t->at[0] == '\x60';
    if (!ticks && !sw_ident((unsigned char)t->at[0])) return NULL;
    if (!t->text) t->text = pg_copy(s->ctx, t->at + ticks, t->len - 2 * (unsigned)ticks);
    return t->text;
}

static const char *sw_raw(SwParser *s, SwExpr e) {
    if (e.begin >= e.end) return NULL;
    const SwToken *last = &s->tokens[e.end - 1];
    const char *at = s->tokens[e.begin].at;
    return pg_copy(s->ctx, at, (size_t)(last->at + last->len - at));
}

static SwBinding *sw_slot(SwParser *s, const char *name) {
    size_t i = pg_hash(name) & s->mask;
    while (s->bindings[i].name && strcmp(s->bindings[i].name, name)) i = (i + 1) & s->mask;
    return &s->bindings[i];
}

static void sw_step(SwParser *s, size_t pos) {
    if (!s->budget) pg_fail(s->ctx, PG_LIMIT, sw_at(s, pos), "Manifest expansion is too large");
    --s->budget;
}

static SwExpr sw_resolve(SwParser *s, SwExpr e) {
    for (unsigned depth = 0; e.begin < e.end; ++depth) {
        sw_step(s, e.begin);
        if (depth > 128) pg_fail(s->ctx, PG_LIMIT, sw_at(s, e.begin), "Cyclic or deep expression");
        if (sw_is(s, e.begin, "(") && s->tokens[e.begin].next == e.end) {
            ++e.begin;
            --e.end;
            continue;
        }
        const char *name = e.end == e.begin + 1 ? sw_id(s, e.begin) : NULL;
        if (!name) break;
        SwBinding *b = sw_slot(s, name);
        if (!b->name) break;
        e = b->value;
    }
    return e;
}

static SwExpr sw_take(SwParser *s, SwExpr *rest, char sep) {
    size_t i = rest->begin;
    while (i < rest->end && *s->tokens[i].at != sep) i = s->tokens[i].next;
    SwExpr e = {rest->begin, i};
    rest->begin = i + (i < rest->end);
    if (e.begin == e.end || (sep == '+' && i < rest->end && rest->begin == rest->end))
        pg_fail(s->ctx, PG_SYNTAX, sw_at(s, i), "Expected an expression");
    return e;
}

static SwExpr sw_arg(SwParser *s, SwExpr args, const char *label, size_t position) {
    while (args.begin < args.end) {
        SwExpr field = sw_take(s, &args, ',');
        if (field.begin + 1 < field.end && sw_is(s, field.begin + 1, ":")) {
            if (!label || !sw_is(s, field.begin, label)) continue;
            field.begin += 2;
            if (field.begin == field.end)
                pg_fail(s->ctx, PG_SYNTAX, sw_at(s, field.begin - 1), "Empty argument %s", label);
            return field;
        }
        if (!label) {
            if (!position) return field;
            --position;
        }
    }
    return (SwExpr){0};
}

static const char *sw_call(SwParser *s, SwExpr e, SwExpr *args) {
    e = sw_resolve(s, e);
    for (size_t i = e.begin; i < e.end; ++i) {
        if (sw_is(s, i, "(") && i > e.begin && s->tokens[i].next == e.end) {
            *args = (SwExpr){i + 1, e.end - 1};
            return sw_id(s, i - 1);
        }
        if (!sw_is(s, i, ".") && !sw_id(s, i)) break;
    }
    return NULL;
}

static const char *sw_join(SwParser *s, const PgStrings *parts, bool spaces) {
    if (parts->count == 1) return parts->items[0];
    size_t n = 0;
    for (size_t i = 0; i < parts->count; ++i) {
        size_t len = strlen(parts->items[i]);
        if (n > SIZE_MAX - 2 || len > SIZE_MAX - n - 2)
            pg_fail(s->ctx, PG_LIMIT, s->ctx->src, "String is too long");
        n += len + (i && spaces);
    }
    char *text = pg_alloc(s->ctx, n + 1), *out = text;
    for (size_t i = 0; i < parts->count; ++i) {
        if (i && spaces) *out++ = ' ';
        size_t len = strlen(parts->items[i]);
        memcpy(out, parts->items[i], len);
        out += len;
    }
    return text;
}

static const char *sw_string(SwParser *s, SwExpr e, unsigned depth) {
    e = sw_resolve(s, e);
    if (e.begin == e.end || (e.end == e.begin + 1 && sw_is(s, e.begin, "nil"))) return NULL;
    if (depth > 64) pg_fail(s->ctx, PG_LIMIT, sw_at(s, e.begin), "String expression is too deep");
    if (e.end == e.begin + 1 && !sw_id(s, e.begin) && s->tokens[e.begin].text)
        return s->tokens[e.begin].text;
    SwExpr tail = e;
    SwExpr part = sw_take(s, &tail, '+');
    if (part.end == e.end) {
        ++s->ctx->g.unresolved_expressions;
        return NULL;
    }
    PgStrings strings = {0};
    for (;;) {
        const char *value = sw_string(s, part, depth + 1);
        if (!value) return NULL;
        pg_string(s->ctx, &strings, value);
        if (tail.begin == tail.end) break;
        part = sw_take(s, &tail, '+');
    }
    return sw_join(s, &strings, false);
}

static const char *sw_arg_string(SwParser *s, SwExpr args, const char *label) {
    return sw_string(s, sw_arg(s, args, label, 0), 0);
}

static const char *sw_name(SwParser *s, SwExpr args) {
    SwExpr value = sw_arg(s, args, "name", 0);
    if (value.begin == value.end) pg_fail(s->ctx, PG_SYNTAX, sw_at(s, args.begin), "Missing name argument");
    const char *name = sw_string(s, value, 0);
    if (name && !*name) pg_fail(s->ctx, PG_SYNTAX, sw_at(s, value.begin), "Empty name");
    return name;
}

static const char *sw_atom(SwParser *s, SwExpr e) {
    e = sw_resolve(s, e);
    if (e.begin + 2 == e.end && sw_is(s, e.begin, ".")) return sw_id(s, e.begin + 1);
    return sw_string(s, e, 0);
}

static void sw_list(SwParser *s, SwExpr e, SwItem item, void *owner, unsigned depth) {
    if (e.begin >= e.end) return;
    if (depth > 96) pg_fail(s->ctx, PG_LIMIT, sw_at(s, e.begin), "Array expression is too deep");
    while (e.begin < e.end) {
        SwExpr part = sw_take(s, &e, '+');
        sw_step(s, part.begin);
        if (sw_is(s, part.begin, "(") && s->tokens[part.begin].next == part.end) {
            sw_list(s, (SwExpr){part.begin + 1, part.end - 1}, item, owner, depth + 1);
        } else if (sw_is(s, part.begin, "[") && s->tokens[part.begin].next == part.end) {
            SwExpr rest = {part.begin + 1, part.end - 1};
            while (rest.begin < rest.end) {
                SwExpr elem = sw_take(s, &rest, ',');
                item(s, sw_resolve(s, elem), owner);
            }
        } else {
            if (part.end == part.begin + 1 && sw_is(s, part.begin, "nil")) continue;
            const char *name = part.end == part.begin + 1 ? sw_id(s, part.begin) : NULL;
            SwBinding *b = name ? sw_slot(s, name) : NULL;
            if (!b || !b->name || (b->active_at && part.begin >= b->active_at)) {
                ++s->ctx->g.unresolved_expressions;
                continue;
            }
            size_t previous = b->active_at;
            b->active_at = part.begin;
            sw_list(s, b->value, item, owner, depth + 1);
            for (size_t i = 0; i < b->count; ++i) {
                SwAddition add = b->extra[i];
                /* The array is copied at this use, including when assigned to an alias. */
                if (add.value.end > part.begin) break;
                if (add.single) item(s, sw_resolve(s, add.value), owner);
                else sw_list(s, add.value, item, owner, depth + 1);
            }
            b->active_at = previous;
        }
    }
}

static void sw_text_item(SwParser *s, SwExpr e, void *dest) {
    const char *value = sw_string(s, e, 0);
    if (value) pg_string(s->ctx, dest, value);
}

static void sw_dependency(SwParser *s, SwExpr e, void *owner) {
    SwExpr args = {0};
    const char *call = sw_call(s, e, &args);
    const char *name, *package = NULL, *condition = NULL;
    PgDependencyKind kind = PG_BY_NAME;
    if (!call) name = sw_string(s, e, 0);
    else {
        if (!strcmp(call, "target")) kind = PG_TARGET;
        else if (!strcmp(call, "product") || !strcmp(call, "plugin")) kind = PG_PRODUCT;
        else if (strcmp(call, "byName")) { ++s->ctx->g.unresolved_expressions; return; }
        name = sw_name(s, args);
        size_t unresolved = s->ctx->g.unresolved_expressions;
        package = sw_arg_string(s, args, "package");
        if (s->ctx->g.unresolved_expressions != unresolved) kind = PG_EXTERNAL;
        else if (!strcmp(call, "plugin") && !package) kind = PG_BY_NAME;
        SwExpr when = sw_resolve(s, sw_arg(s, args, "condition", 0));
        if (!sw_is(s, when.begin, "nil")) condition = sw_raw(s, when);
    }
    if (name && !*name) pg_fail(s->ctx, PG_SYNTAX, sw_at(s, e.begin), "Empty dependency name");
    if (name) pg_dependency(s->ctx, owner, name, kind, package, condition);
}

static void sw_resource(SwParser *s, SwExpr e, void *owner) {
    PgTarget *t = owner;
    SwExpr args = {0};
    const char *rule = sw_call(s, e, &args);
    if (!rule || (strcmp(rule, "copy") && strcmp(rule, "process") && strcmp(rule, "embedInCode"))) {
        ++s->ctx->g.unresolved_expressions;
        return;
    }
    SwExpr path = sw_arg(s, args, NULL, 0);
    if (path.begin == path.end) pg_fail(s->ctx, PG_SYNTAX, sw_at(s, e.begin), "Missing resource path");
    PgResource r = {sw_string(s, path, 0), rule, sw_atom(s, sw_arg(s, args, "localization", 0))};
    if (r.path) PG_PUSH(s->ctx, t->resources, t->resource_count, r);
}

static void sw_setting(SwParser *s, SwExpr e, void *owner) {
    PgTarget *t = owner;
    SwExpr args = {0};
    const char *key = sw_call(s, e, &args);
    if (!key) { ++s->ctx->g.unresolved_expressions; return; }
    SwExpr value = sw_arg(s, args, NULL, 0);
    SwExpr condition = sw_arg(s, args, "condition", 0);
    if (condition.begin == condition.end) condition = sw_arg(s, args, NULL, 1);
    condition = sw_resolve(s, condition);
    PgSetting setting = {.key = key, .condition = sw_raw(s, condition)};
    if (!strcmp(key, "unsafeFlags")) {
        PgStrings flags = {0};
        sw_list(s, value, sw_text_item, &flags, 0);
        setting.value = sw_join(s, &flags, true);
    } else if (value.begin == value.end) setting.value = "true";
    else setting.value = sw_atom(s, value);
    if (!setting.value) return;
    const char *define = sw_arg_string(s, args, "to");
    if (define) setting.value = pg_fmt(s->ctx, "%s=%s", setting.value, define);
    SwExpr when = {0};
    if (sw_call(s, condition, &when))
        setting.configuration = sw_atom(s, sw_arg(s, when, "configuration", 0));
    if (!strcmp(key, "linkedFramework")) pg_string(s->ctx, &t->frameworks, setting.value);
    PG_PUSH(s->ctx, t->settings, t->setting_count, setting);
}

static void sw_target(SwParser *s, SwExpr e, void *owner) {
    (void)owner;
    static const struct { const char *name; PgKind kind; } kinds[] = {
        {"target", PG_LIBRARY}, {"executableTarget", PG_EXECUTABLE}, {"testTarget", PG_TEST},
        {"binaryTarget", PG_BINARY}, {"systemLibrary", PG_SYSTEM}, {"plugin", PG_PLUGIN},
        {"macro", PG_MACRO}
    };
    SwExpr args = {0};
    const char *call = sw_call(s, e, &args);
    PgKind kind = PG_OTHER;
    if (call) {
        for (size_t i = 0; i < sizeof(kinds) / sizeof(*kinds); ++i)
            if (!strcmp(call, kinds[i].name)) { kind = kinds[i].kind; break; }
    }
    if (kind == PG_OTHER) { ++s->ctx->g.unresolved_expressions; return; }
    const char *name = sw_name(s, args);
    if (!name) return;
    PgTarget *t = pg_add_target(s->ctx, name, kind);
    t->product_type = call;
    t->path = sw_arg_string(s, args, "path");
    SwExpr sources = sw_arg(s, args, "sources", 0);
    t->explicit_sources = sources.begin != sources.end && !sw_is(s, sw_resolve(s, sources).begin, "nil");
    size_t unresolved = s->ctx->g.unresolved_expressions;
    sw_list(s, sources, sw_text_item, &t->sources, 0);
    if (s->ctx->g.unresolved_expressions != unresolved) t->explicit_sources = false;
    sw_list(s, sw_arg(s, args, "exclude", 0), sw_text_item, &t->exclude, 0);
    sw_list(s, sw_arg(s, args, "dependencies", 0), sw_dependency, t, 0);
    sw_list(s, sw_arg(s, args, "plugins", 0), sw_dependency, t, 0);
    sw_list(s, sw_arg(s, args, "resources", 0), sw_resource, t, 0);
    static const char *const settings[] = {"swiftSettings", "cSettings", "cxxSettings", "linkerSettings"};
    for (size_t i = 0; i < sizeof(settings) / sizeof(*settings); ++i)
        sw_list(s, sw_arg(s, args, settings[i], 0), sw_setting, t, 0);
    const char *headers = sw_arg_string(s, args, "publicHeadersPath");
    if (headers) pg_string(s->ctx, &t->headers, headers);
    if (kind == PG_BINARY || kind == PG_SYSTEM) {
        static const char *const fields[] = {"url", "checksum", "pkgConfig"};
        for (size_t i = 0; i < sizeof(fields) / sizeof(*fields); ++i) {
            PgSetting setting = {.key = fields[i], .value = sw_arg_string(s, args, fields[i])};
            if (setting.value) PG_PUSH(s->ctx, t->settings, t->setting_count, setting);
        }
    }
}

static void sw_product(SwParser *s, SwExpr e, void *owner) {
    (void)owner;
    SwExpr args = {0};
    const char *call = sw_call(s, e, &args);
    PgProduct product = {0};
    if (call && !strcmp(call, "library")) product.kind = PG_LIBRARY;
    else if (call && !strcmp(call, "executable")) product.kind = PG_EXECUTABLE;
    else if (call && !strcmp(call, "plugin")) product.kind = PG_PLUGIN;
    else if (call && (!strcmp(call, "iOSApplication") || !strcmp(call, "macOSApplication")))
        product.kind = PG_APPLICATION;
    else { ++s->ctx->g.unresolved_expressions; return; }
    product.name = sw_name(s, args);
    if (!product.name) return;
    product.type = sw_atom(s, sw_arg(s, args, "type", 0));
    if (!product.type) product.type = call;
    sw_list(s, sw_arg(s, args, "targets", 0), sw_text_item, &product.targets, 0);
    PG_PUSH(s->ctx, s->ctx->g.products, s->ctx->g.product_count, product);
}

static void sw_trait(SwParser *s, SwExpr e, void *owner) {
    (void)owner;
    SwExpr args = {0};
    const char *call = sw_call(s, e, &args);
    PgTrait trait = {0};
    if (!call) {
        trait.name = sw_string(s, e, 0);
        if (!trait.name) return;
        if (!*trait.name) pg_fail(s->ctx, PG_SYNTAX, sw_at(s, e.begin), "Empty trait name");
    } else if (!strcmp(call, "default")) {
        trait.name = "default";
    } else if (!strcmp(call, "trait")) {
        trait.name = sw_name(s, args);
        if (!trait.name) return;
    } else {
        ++s->ctx->g.unresolved_expressions;
        return;
    }
    if (call) sw_list(s, sw_arg(s, args, "enabledTraits", 0), sw_text_item, &trait.enabled_traits, 0);
    PG_PUSH(s->ctx, s->ctx->traits, s->ctx->trait_count, trait);
}

static bool pg_has_string(const PgStrings *list, const char *value) {
    for (size_t i = 0; i < list->count; ++i)
        if (!strcmp(list->items[i], value)) return true;
    return false;
}

static void pg_add_default_trait(PgCtx *ctx, const char *name) {
    if (!name || !*name || !strcmp(name, "default")) return;
    if (!pg_has_string(&ctx->g.default_traits, name))
        pg_string(ctx, &ctx->g.default_traits, name);
}

static void pg_resolve_default_traits(PgCtx *ctx) {
    for (size_t i = 0; i < ctx->trait_count; ++i) {
        const PgTrait *t = &ctx->traits[i];
        if (!strcmp(t->name, "default"))
            for (size_t j = 0; j < t->enabled_traits.count; ++j)
                pg_add_default_trait(ctx, t->enabled_traits.items[j]);
    }
    for (size_t i = 0; i < ctx->g.default_traits.count; ++i) {
        const char *name = ctx->g.default_traits.items[i];
        for (size_t t = 0; t < ctx->trait_count; ++t) {
            if (!strcmp(ctx->traits[t].name, name))
                for (size_t j = 0; j < ctx->traits[t].enabled_traits.count; ++j)
                    pg_add_default_trait(ctx, ctx->traits[t].enabled_traits.items[j]);
        }
    }
}

static void sw_package(SwParser *s, SwExpr e, void *owner) {
    (void)owner;
    SwExpr args = {0};
    const char *call = sw_call(s, e, &args);
    if (!call || strcmp(call, "package")) { ++s->ctx->g.unresolved_expressions; return; }
    PgPackage package = {0};
    package.identity = sw_arg_string(s, args, "name");
    package.location = sw_arg_string(s, args, "url");
    if (!package.location) package.location = sw_arg_string(s, args, "path");
    if (!package.location) package.location = sw_arg_string(s, args, "id");
    if (!package.location) {
        if (sw_arg(s, args, "url", 0).end || sw_arg(s, args, "path", 0).end ||
            sw_arg(s, args, "id", 0).end) return;
        pg_fail(s->ctx, PG_SYNTAX, sw_at(s, e.begin), "Missing package location");
    }
    if (!package.identity) package.identity = pg_identity(s->ctx, package.location);
    while (args.begin < args.end) {
        SwExpr field = sw_take(s, &args, ',');
        if (sw_is(s, field.begin, "name") || sw_is(s, field.begin, "url") ||
            sw_is(s, field.begin, "path") || sw_is(s, field.begin, "id")) continue;
        package.requirement = sw_raw(s, field);
        break;
    }
    PG_PUSH(s->ctx, s->ctx->g.packages, s->ctx->g.package_count, package);
}

/* A newline ends a declaration unless a continued operator or member
 * expression spans it. Group interiors are skipped as one token. */
static size_t sw_end(SwParser *s, size_t first) {
    size_t i = first;
    while (i < s->count && !sw_is(s, i, ";") && !sw_is(s, i, ",")) {
        if (i > first) {
            const SwToken *prev = &s->tokens[i - 1];
            const char *gap = prev->at + prev->len;
            size_t n = (size_t)(s->tokens[i].at - gap);
            if ((memchr(gap, '\n', n) || memchr(gap, '\r', n)) &&
                !sw_is(s, i - 1, "+") && !sw_is(s, i - 1, ".") &&
                !sw_is(s, i, "+") && !sw_is(s, i, ".") && !sw_is(s, i, "(")) break;
        }
        i = s->tokens[i].next;
    }
    return i;
}

static SwExpr sw_bindings(SwParser *s) {
    size_t count = 0, cap = 8;
    for (size_t i = 0; i < s->count; i = s->tokens[i].next)
        if (sw_is(s, i, "let") || sw_is(s, i, "var")) ++count;
    while (cap < 2 * count) cap *= 2;
    s->bindings = pg_alloc(s->ctx, cap * sizeof(*s->bindings));
    s->mask = cap - 1;
    SwExpr root = {0};
    for (size_t i = 0; i < s->count; i = s->tokens[i].next) {
        if (sw_is(s, i, "Package") && sw_is(s, i + 1, "(")) {
            if (!root.end) root = (SwExpr){i + 2, s->tokens[i + 1].next - 1};
            else ++s->ctx->g.unresolved_expressions;
            continue;
        }
        if (!sw_is(s, i, "let") && !sw_is(s, i, "var")) continue;
        const char *name = sw_id(s, i + 1);
        if (!name) continue;
        size_t eq = i + 2;
        if (sw_is(s, eq, ":")) {
            for (++eq; eq < s->count && !sw_is(s, eq, "=") && !sw_is(s, eq, "{") &&
                 !sw_is(s, eq, ";") && !sw_is(s, eq, "let") && !sw_is(s, eq, "var");)
                eq = s->tokens[eq].next;
        }
        if (!sw_is(s, eq, "=")) continue;
        SwExpr value = {eq + 1, sw_end(s, eq + 1)};
        if (value.begin == value.end)
            pg_fail(s->ctx, PG_SYNTAX, sw_at(s, eq), "Missing initializer for %s", name);
        SwBinding *b = sw_slot(s, name);
        *b = (SwBinding){.name = name, .value = value};
        if (!strcmp(name, "package") && sw_is(s, eq + 1, ".") && sw_is(s, eq + 2, "init") &&
            sw_is(s, eq + 3, "(")) root = (SwExpr){eq + 4, s->tokens[eq + 3].next - 1};
    }
    return root;
}

/* Keep explicit top-level additions in statement order. In particular,
 * an append inside a function or a conditional body is never executed. */
static void sw_additions(SwParser *s, SwExpr root, bool package) {
    for (size_t i = 0; i < s->count; i = s->tokens[i].next) {
        if (!sw_is(s, i + 1, ".") && !sw_is(s, i + 1, "+")) continue;
        size_t op = i + 1;
        SwItem item = NULL;
        SwBinding *b = NULL;
        if (package) {
            if (i <= root.end || !sw_is(s, i, "package")) continue;
            if (sw_is(s, i + 2, "targets")) item = sw_target;
            else if (sw_is(s, i + 2, "products")) item = sw_product;
            else if (sw_is(s, i + 2, "dependencies")) item = sw_package;
            else if (sw_is(s, i + 2, "traits")) item = sw_trait;
            else continue;
            op += 2;
        } else {
            if (sw_is(s, i, "package") || (i && sw_is(s, i - 1, "."))) continue;
            const char *name = sw_id(s, i);
            if (!name) continue;
            b = sw_slot(s, name);
            if (!b->name || i < b->value.end) continue;
        }
        SwAddition add = {0};
        if (sw_is(s, op, "+") && sw_is(s, op + 1, "=")) {
            add.value = (SwExpr){op + 2, sw_end(s, op + 2)};
        } else if (sw_is(s, op, ".") && sw_is(s, op + 1, "append") && sw_is(s, op + 2, "(")) {
            SwExpr args = {op + 3, s->tokens[op + 2].next - 1};
            add.value = sw_arg(s, args, "contentsOf", 0);
            if (!add.value.end) {
                add.single = true;
                add.value = sw_arg(s, args, NULL, 0);
            }
        } else continue;
        if (add.value.begin == add.value.end)
            pg_fail(s->ctx, PG_SYNTAX, sw_at(s, op), "Missing appended value");
        if (b) PG_PUSH(s->ctx, b->extra, b->count, add);
        else if (add.single) item(s, sw_resolve(s, add.value), NULL);
        else sw_list(s, add.value, item, NULL, 0);
    }
}

static void pg_swift(PgCtx *ctx) {
    SwParser s = {.ctx = ctx};
    sw_lex(&s);
    SwExpr args = sw_bindings(&s);
    if (!args.end && ctx->g.unresolved_expressions)
        pg_fail(ctx, PG_UNSUPPORTED, ctx->src, "Package initializer requires a compilation condition");
    if (!args.end) pg_fail(ctx, PG_SYNTAX, ctx->src, "Expected a Package initializer");
    sw_additions(&s, args, false);
    ctx->g.format = PG_SWIFT;
    ctx->g.name = sw_name(&s, args);
    if (!ctx->g.name)
        pg_fail(ctx, PG_UNSUPPORTED, sw_at(&s, args.begin), "Package name requires evaluation");
    sw_list(&s, sw_arg(&s, args, "products", 0), sw_product, NULL, 0);
    sw_list(&s, sw_arg(&s, args, "dependencies", 0), sw_package, NULL, 0);
    sw_list(&s, sw_arg(&s, args, "traits", 0), sw_trait, NULL, 0);
    sw_list(&s, sw_arg(&s, args, "targets", 0), sw_target, NULL, 0);
    sw_additions(&s, args, true);
    pg_resolve_default_traits(ctx);
}

/* PROJECT PARSER */

/* Read the property list before following references. Objects can appear in
 * any order, and only the parent group records membership. */
typedef struct PbNode {
    const char *key, *text, *at;
    struct PbNode *first, *next;
    char type;
} PbNode;

typedef struct PbObject {
    PbNode *node;
    const char *isa, *path, *package;
    struct PbObject *parent, *producer, *next_product;
    bool resolving, external_path;
} PbObject;

typedef struct PbProject {
    PgCtx *ctx;
    const char *p, *base;
    PbObject *objects, *project, **products;
    size_t mask, *names;
} PbProject;

static bool pb_eq(const char *a, const char *b) {
    return a == b || (a && b && !strcmp(a, b));
}

static void pb_space(PbProject *p) {
    const char *end = p->ctx->end;
    for (;;) {
        while (p->p < end && isspace((unsigned char)*p->p)) p->p++;
        if (end - p->p < 2 || *p->p != '/') return;
        if (p->p[1] == '/') {
            p->p += 2;
            while (p->p < end && *p->p != '\n' && *p->p != '\r') p->p++;
        } else if (p->p[1] == '*') {
            const char *start = p->p;
            p->p += 2;
            while (end - p->p >= 2 && (p->p[0] != '*' || p->p[1] != '/')) p->p++;
            if (end - p->p < 2) pg_fail(p->ctx, PG_SYNTAX, start, "unterminated project comment");
            p->p += 2;
        } else return;
    }
}

static bool pb_take(PbProject *p, char c) {
    pb_space(p);
    if (p->p == p->ctx->end || *p->p != c) return false;
    p->p++;
    return true;
}

static void pb_need(PbProject *p, char c) {
    if (!pb_take(p, c)) pg_fail(p->ctx, PG_SYNTAX, p->p, "expected '%c'", c);
}

static uint32_t pb_hex(PbProject *p, const char *s, const char *end) {
    if (end - s < 4) pg_fail(p->ctx, PG_SYNTAX, s, "short Unicode escape");
    uint32_t cp = 0;
    for (int i = 0; i < 4; i++) {
        int c = tolower((unsigned char)s[i]);
        if (!isxdigit(c)) pg_fail(p->ctx, PG_SYNTAX, s + i, "invalid Unicode escape");
        cp = 16 * cp + (unsigned)(c <= '9' ? c - '0' : c - 'a' + 10);
    }
    return cp;
}

static const char *pb_quoted(PbProject *p) {
    const char *start = ++p->p, *end = p->ctx->end;
    while (p->p < end && *p->p != '"') {
        if (*p->p == '\\' && end - p->p > 1) p->p++;
        p->p++;
    }
    if (p->p == end) pg_fail(p->ctx, PG_SYNTAX, start - 1, "unterminated project string");
    end = p->p++;
    char *text = pg_alloc(p->ctx, (size_t)(end - start) + 1), *out = text;
    const char *s = start;
    while (s < end) {
        if (*s != '\\') { *out++ = *s++; continue; }
        s++;
        char c = *s++;
        if (c == 'U' || c == 'u') {
            uint32_t cp = pb_hex(p, s, end);
            s += 4;
            if (cp >= 0xd800 && cp <= 0xdbff && end - s >= 6 &&
                s[0] == '\\' && (s[1] == 'U' || s[1] == 'u')) {
                uint32_t lo = pb_hex(p, s + 2, end);
                if (lo < 0xdc00 || lo > 0xdfff)
                    pg_fail(p->ctx, PG_SYNTAX, s, "invalid low surrogate");
                cp = 0x10000 + (cp - 0xd800) * 1024 + lo - 0xdc00;
                s += 6;
            }
            size_t n = pg_utf8(out, cp);
            if (!n || !cp) pg_fail(p->ctx, PG_SYNTAX, s - 4, "invalid Unicode character");
            out += n;
        } else if (c >= '0' && c <= '7') {
            unsigned value = (unsigned)(c - '0');
            for (int i = 0; i < 2 && s < end && *s >= '0' && *s <= '7'; i++)
                value = 8 * value + (unsigned)(*s++ - '0');
            if (!value || value > 255) pg_fail(p->ctx, PG_SYNTAX, s - 1, "invalid byte escape");
            *out++ = (char)value;
        } else if (c == '\r' || c == '\n') {
            if (c == '\r' && s < end && *s == '\n') s++;
        } else {
            const char *codes = "abfnrtv", *escape = strchr(codes, c);
            *out++ = escape ? "\a\b\f\n\r\t\v"[escape - codes] : c;
        }
    }
    *out = 0;
    return text;
}

static const char *pb_text(PbProject *p) {
    pb_space(p);
    const char *s = p->p, *end = p->ctx->end;
    if (s < end && *s == '"') return pb_quoted(p);
    while (p->p < end && !isspace((unsigned char)*p->p) && !strchr("{}(),;=\"", *p->p)) {
        if (end - p->p >= 2 && *p->p == '/') {
            if (p->p[1] == '*' || (p->p[1] == '/' && (p->p == s || p->p[-1] != ':'))) break;
        }
        if (end - p->p >= 2 && *p->p == '$' && (p->p[1] == '(' || p->p[1] == '{')) {
            char close = p->p[1] == '(' ? ')' : '}';
            p->p += 2;
            while (p->p < end && *p->p != close && *p->p != ';') p->p++;
            if (p->p == end || *p->p != close)
                pg_fail(p->ctx, PG_SYNTAX, s, "unclosed build variable");
        }
        p->p++;
    }
    if (p->p == s) pg_fail(p->ctx, PG_SYNTAX, s, "expected a project string");
    return pg_copy(p->ctx, s, (size_t)(p->p - s));
}

static PbNode *pb_value(PbProject *p, unsigned depth) {
    pb_space(p);
    if (depth > 128) pg_fail(p->ctx, PG_LIMIT, p->p, "project nesting limit exceeded");
    PbNode *v = pg_alloc(p->ctx, sizeof(*v));
    v->at = p->p;
    if (pb_take(p, '{')) v->type = '{';
    else if (pb_take(p, '(')) v->type = '(';
    else { v->text = pb_text(p); return v; }
    PbNode **tail = &v->first;
    bool dict = v->type == '{';
    while (!pb_take(p, dict ? '}' : ')')) {
        const char *key = dict ? pb_text(p) : NULL;
        if (dict) pb_need(p, '=');
        PbNode *entry = pb_value(p, depth + 1);
        entry->key = key;
        *tail = entry;
        tail = &entry->next;
        if (dict) pb_need(p, ';');
        else if (!pb_take(p, ',')) { pb_need(p, ')'); break; }
    }
    return v;
}

static PbNode *pb_get(const PbNode *dict, const char *key) {
    for (PbNode *n = dict ? dict->first : NULL; n; n = n->next)
        if (pb_eq(n->key, key)) return n;
    return NULL;
}

static const char *pb_str(const PbNode *dict, const char *key) {
    PbNode *n = pb_get(dict, key);
    return n ? n->text : NULL;
}

static PbNode *pb_list(PbProject *p, PbNode *dict, const char *key) {
    PbNode *n = pb_get(dict, key);
    if (!n) return NULL;
    if (n->type != '(') pg_fail(p->ctx, PG_SYNTAX, n->at, "expected a list for %s", key);
    return n->first;
}

static PbObject *pb_slot(PbProject *p, const char *id) {
    size_t i = pg_hash(id) & p->mask;
    while (p->objects[i].node && !pb_eq(p->objects[i].node->key, id)) i = (i + 1) & p->mask;
    return &p->objects[i];
}

static PbObject *pb_ref(PbProject *p, PbNode *ref) {
    if (!ref) return NULL;
    if (!ref->text) pg_fail(p->ctx, PG_SYNTAX, ref->at, "expected an object reference");
    PbObject *obj = pb_slot(p, ref->text);
    if (!obj->node) pg_fail(p->ctx, PG_MISSING, ref->at, "missing project object %s", ref->text);
    return obj;
}

static bool pb_group(const PbObject *obj) {
    return pb_eq(obj->isa, "PBXGroup") || pb_eq(obj->isa, "PBXVariantGroup") ||
           pb_eq(obj->isa, "XCVersionGroup") || pb_eq(obj->isa, "PBXFileSystemSynchronizedRootGroup");
}

static void pb_index(PbProject *p, PbNode *doc) {
    PbNode *objects = pb_get(doc, "objects");
    if (!objects || objects->type != '{')
        pg_fail(p->ctx, PG_SYNTAX, doc->at, "expected project objects dictionary");
    size_t count = 0, cap = 16;
    for (PbNode *n = objects->first; n; n = n->next) {
        if (++count >= cap / 2) {
            if (cap > SIZE_MAX / 2 / sizeof(PbObject))
                pg_fail(p->ctx, PG_LIMIT, n->at, "too many project objects");
            cap *= 2;
        }
    }
    p->mask = cap - 1;
    p->names = pg_alloc(p->ctx, cap * sizeof(*p->names));
    p->objects = pg_alloc(p->ctx, cap * sizeof(*p->objects));
    p->products = pg_alloc(p->ctx, cap * sizeof(*p->products));
    for (PbNode *n = objects->first; n; n = n->next) {
        if (n->type != '{') pg_fail(p->ctx, PG_SYNTAX, n->at, "invalid object %s", n->key);
        PbObject *obj = pb_slot(p, n->key);
        if (obj->node) pg_fail(p->ctx, PG_DUPLICATE, n->at, "duplicate object %s", n->key);
        obj->node = n;
        obj->isa = pb_str(n, "isa");
    }
    p->project = pb_ref(p, pb_get(doc, "rootObject"));
    if (!p->project || !pb_eq(p->project->isa, "PBXProject"))
        pg_fail(p->ctx, PG_SYNTAX, doc->at, "expected a project root object");
    p->base = pb_str(p->project->node, "projectDirPath");
    if (!p->base || pb_eq(p->base, ".")) p->base = "";
    for (PbNode *n = objects->first; n; n = n->next) {
        PbObject *obj = pb_slot(p, n->key);
        if (!pb_group(obj)) continue;
        for (PbNode *r = pb_list(p, n, "children"); r; r = r->next) {
            PbObject *child = pb_ref(p, r);
            if (!child->parent) child->parent = obj;
        }
    }
}

static const char *pb_root_path(const char *path) {
    static const char *const roots[] = {
        "$(SRCROOT)", "$(PROJECT_DIR)", "$" "{SRCROOT}", "$" "{PROJECT_DIR}"
    };
    if (!path || *path != '$') return NULL;
    for (size_t i = 0; i < sizeof(roots) / sizeof(*roots); i++) {
        size_t n = strlen(roots[i]);
        if (!strncmp(path, roots[i], n) && (!path[n] || path[n] == '/')) {
            path += n;
            while (*path == '/') path++;
            return path;
        }
    }
    return NULL;
}

static const char *pb_path(PbProject *p, PbObject *obj, unsigned depth) {
    if (obj->path) return obj->path;
    if (obj->resolving) pg_fail(p->ctx, PG_CYCLE, obj->node->at, "cyclic project groups");
    if (depth > 128) pg_fail(p->ctx, PG_LIMIT, obj->node->at, "project group nesting limit exceeded");
    obj->resolving = true;
    const char *path = pb_str(obj->node, "path"), *tree = pb_str(obj->node, "sourceTree");
    if (!path && !pb_group(obj)) path = pb_str(obj->node, "name");
    const char *dir = p->base, *rooted = pb_root_path(path);
    bool grouped = !tree || pb_eq(tree, "<group>");
    obj->external_path = pb_eq(obj->isa, "PBXReferenceProxy") ||
        (!grouped && !pb_eq(tree, "SOURCE_ROOT") && !pb_eq(tree, "PROJECT_DIR") &&
         !pb_eq(tree, "<absolute>"));
    if (rooted) path = rooted;
    else if (obj->external_path || pb_eq(tree, "<absolute>") ||
             (path && (*path == '/' || *path == '$'))) dir = "";
    else if (grouped && obj->parent) {
        dir = pb_path(p, obj->parent, depth + 1);
        obj->external_path = obj->parent->external_path;
    }
    obj->path = pg_join(p->ctx, dir, path);
    obj->resolving = false;
    return obj->path;
}

/* Array-valued build settings preserve the order of their arguments. */
static const char *pb_flat(PbProject *p, PbNode *v) {
    if (!v || v->text) return v ? v->text : NULL;
    if (v->type != '(') return NULL;
    size_t size = 1;
    for (PbNode *e = v->first; e; e = e->next) {
        if (!e->text) return NULL;
        size += strlen(e->text) + 1;
    }
    char *result = pg_alloc(p->ctx, size), *out = result;
    for (PbNode *e = v->first; e; e = e->next) {
        if (e != v->first) *out++ = ' ';
        size_t len = strlen(e->text);
        memcpy(out, e->text, len);
        out += len;
    }
    *out = 0;
    return result;
}

static void pb_settings(PbProject *p, PbNode *owner, PgSetting **settings, size_t *count) {
    PbObject *list = pb_ref(p, pb_get(owner, "buildConfigurationList"));
    if (!list) return;
    for (PbNode *r = pb_list(p, list->node, "buildConfigurations"); r; r = r->next) {
        PbNode *conf = pb_ref(p, r)->node, *values = pb_get(conf, "buildSettings");
        const char *name = pb_str(conf, "name");
        if (!values) continue;
        if (values->type != '{')
            pg_fail(p->ctx, PG_SYNTAX, values->at, "expected a build settings dictionary");
        for (PbNode *n = values->first; n; n = n->next) {
            const char *value = pb_flat(p, n);
            if (!value) { p->ctx->g.unresolved_expressions++; continue; }
            PgSetting setting = {n->key, value, name, strchr(n->key, '[')};
            PG_PUSH(p->ctx, *settings, *count, setting);
        }
    }
}

static void pb_unique(PbProject *p, PgStrings *list, const char *path) {
    for (size_t i = 0; i < list->count; i++)
        if (pb_eq(path, list->items[i])) return;
    pg_string(p->ctx, list, path);
}

/* Keep build settings verbatim. Only resolve project-root prefixes for
 * explicit input watches, without evaluating variables or running scripts. */
static void pb_input(PbProject *p, PgTarget *t, const char *path) {
    if (!path || !*path) return;
    const char *rooted = pb_root_path(path);
    if (rooted) path = rooted;
    if (*path == '$' || strstr(path, "$(") || strstr(path, "$" "{")) return;
    pb_unique(p, &t->inputs, pg_join(p->ctx, p->base, path));
}

static void pb_config_inputs(PbProject *p, PgTarget *t, const PgSetting *settings, size_t count) {
    static const char *const keys[] = {
        "INFOPLIST_FILE", "CODE_SIGN_ENTITLEMENTS", "SWIFT_OBJC_BRIDGING_HEADER",
        "GCC_PREFIX_HEADER", "MODULEMAP_FILE"
    };
    for (size_t i = 0; i < count; i++) {
        const char *key = settings[i].key;
        size_t n = strcspn(key, "[");
        for (size_t k = 0; k < sizeof(keys) / sizeof(*keys); k++) {
            if (strlen(keys[k]) != n || memcmp(key, keys[k], n)) continue;
            pb_input(p, t, pg_setting(&p->ctx->g, t, key, settings[i].configuration));
            break;
        }
    }
}

static void pb_script_inputs(PbProject *p, PgTarget *t, PbNode *phase, const char *key) {
    for (PbNode *r = pb_list(p, phase, key); r; r = r->next) {
        if (!r->text) pg_fail(p->ctx, PG_SYNTAX, r->at, "expected an input path");
        pb_input(p, t, r->text);
    }
}

static const char *pb_package(PbProject *p, PbObject *obj) {
    if (obj->package) return obj->package;
    const char *location = pb_str(obj->node, "repositoryURL");
    if (!location) location = pb_str(obj->node, "relativePath");
    if (!location || !*location)
        pg_fail(p->ctx, PG_SYNTAX, obj->node->at, "package reference has no location");
    obj->package = pb_str(obj->node, "name");
    if (!obj->package) obj->package = pg_identity(p->ctx, location);
    PbNode *req = pb_get(obj->node, "requirement");
    const char *kind = pb_str(req, "kind"), *value = pb_str(req, "minimumVersion");
    if (!value) value = pb_str(req, "version");
    if (!value) value = pb_str(req, "branch");
    if (!value) value = pb_str(req, "revision");
    const char *upper = pb_str(req, "maximumVersion");
    if (value && upper) value = pg_fmt(p->ctx, "%s..<%s", value, upper);
    if (kind) value = value ? pg_fmt(p->ctx, "%s: %s", kind, value) : kind;
    PgPackage package = {obj->package, location, value};
    PG_PUSH(p->ctx, p->ctx->g.packages, p->ctx->g.package_count, package);
    return obj->package;
}

static PgKind pb_kind(PbObject *obj) {
    if (pb_eq(obj->isa, "PBXAggregateTarget")) return PG_AGGREGATE;
    if (pb_eq(obj->isa, "PBXLegacyTarget")) return PG_EXECUTABLE;
    const char *type = pb_str(obj->node, "productType");
    if (!type) return PG_OTHER;
    if (strstr(type, "unit-test") || strstr(type, "ui-testing") || strstr(type, "test-bundle"))
        return PG_TEST;
    if (strstr(type, "extension")) return PG_EXTENSION;
    if (strstr(type, "application")) return PG_APPLICATION;
    if (strstr(type, "framework")) return PG_FRAMEWORK;
    if (strstr(type, "library")) return PG_LIBRARY;
    if (strstr(type, "tool") || strstr(type, "executable") || strstr(type, "xpc-service"))
        return PG_EXECUTABLE;
    if (strstr(type, "plugin")) return PG_PLUGIN;
    return PG_OTHER;
}

/* Index all producers before walking phases, including products of targets
 * declared later in the project. Separate references can name the same file. */
static void pb_target(PbProject *p, PbObject *obj) {
    PgCtx *ctx = p->ctx;
    PbNode *node = obj->node;
    const char *name = pb_str(node, "name");
    if (!name || !*name) pg_fail(ctx, PG_SYNTAX, node->at, "project target has no name");
    PgTarget *t = pg_add_target(ctx, name, pb_kind(obj));
    t->id = node->key;
    t->product_type = pb_str(node, "productType");
    t->explicit_sources = true;
    PbObject *file = pb_ref(p, pb_get(node, "productReference"));
    if (file) {
        if (file->producer)
            pg_fail(ctx, PG_DUPLICATE, node->at, "duplicate product reference %s", file->node->key);
        file->producer = obj;
        size_t slot = pg_hash(pb_path(p, file, 0)) & p->mask;
        file->next_product = p->products[slot];
        p->products[slot] = file;
    }
    const char *product_name = pb_str(node, "productName");
    if (t->kind == PG_AGGREGATE || (!file && !product_name && !t->product_type)) return;
    if (!product_name || !*product_name) product_name = name;
    size_t i = pg_hash(product_name) & p->mask;
    while (p->names[i] && !pb_eq(ctx->g.products[p->names[i] - 1].name, product_name))
        i = (i + 1) & p->mask;
    if (!p->names[i]) {
        PgProduct value = {.name = product_name, .kind = t->kind, .type = t->product_type};
        PG_PUSH(ctx, ctx->g.products, ctx->g.product_count, value);
        p->names[i] = ctx->g.product_count;
    }
    pg_string(ctx, &ctx->g.products[p->names[i] - 1].targets, name);
}

static PbObject *pb_producer(PbProject *p, PbObject *file) {
    if (file->producer) return file->producer;
    if (pb_eq(file->isa, "PBXReferenceProxy") ||
        !pb_eq(pb_str(file->node, "sourceTree"), "BUILT_PRODUCTS_DIR")) return NULL;
    const char *path = pb_path(p, file, 0);
    PbObject *result = NULL;
    for (PbObject *o = p->products[pg_hash(path) & p->mask]; o; o = o->next_product) {
        if (!pb_eq(path, o->path)) continue;
        if (result) return NULL; /* Ambiguous product name. */
        result = o->producer;
    }
    return result;
}

static void pb_dep(PbProject *p, PgTarget *t, const char *name, PgDependencyKind kind,
                   const char *package, const char *condition, const char *at) {
    if (!name || !*name) pg_fail(p->ctx, PG_SYNTAX, at, "missing dependency name in %s", t->name);
    for (size_t i = 0; i < t->dependency_count; i++) {
        PgDependency *d = &t->dependencies[i];
        if (d->kind == kind && pb_eq(d->name, name) && pb_eq(d->package, package) &&
            (!d->condition || pb_eq(condition, d->condition))) return;
    }
    pg_dependency(p->ctx, t, name, kind, package, condition);
}

static const char *pb_condition(PbProject *p, PbNode *node) {
    const char *condition = pb_str(node, "platformFilter");
    return condition ? condition : pb_flat(p, pb_get(node, "platformFilters"));
}

static void pb_package_product(PbProject *p, PgTarget *t, PbObject *product,
                               const char *condition, bool fallback) {
    PbObject *package = pb_ref(p, pb_get(product->node, "package"));
    const char *name = pb_str(product->node, "productName");
    const char *identity = package ? pb_package(p, package) : NULL;
    PgDependencyKind kind = package ? PG_PRODUCT : PG_EXTERNAL;
    if (fallback) {
        for (size_t i = 0; i < t->dependency_count; i++) {
            PgDependency *d = &t->dependencies[i];
            if (d->kind == kind && pb_eq(d->name, name) && pb_eq(d->package, identity)) return;
        }
    }
    pb_dep(p, t, name, kind, identity, condition, product->node->at);
}

static void pb_dependencies(PbProject *p, PgTarget *t, PbNode *node) {
    for (PbNode *r = pb_list(p, node, "dependencies"); r; r = r->next) {
        PbObject *dep = pb_ref(p, r);
        const char *condition = pb_condition(p, dep->node);
        PbObject *product = pb_ref(p, pb_get(dep->node, "productRef"));
        if (product) { pb_package_product(p, t, product, condition, false); continue; }
        PbObject *local = pb_ref(p, pb_get(dep->node, "target"));
        if (!local && (pb_eq(dep->isa, "PBXNativeTarget") || pb_eq(dep->isa, "PBXLegacyTarget") ||
                       pb_eq(dep->isa, "PBXAggregateTarget"))) local = dep;
        const char *name = pb_str(dep->node, "name");
        if (!local) {
            PbObject *proxy = pb_ref(p, pb_get(dep->node, "targetProxy"));
            if (proxy) {
                const char *remote = pb_str(proxy->node, "remoteGlobalIDString");
                const char *portal = pb_str(proxy->node, "containerPortal");
                if (remote && (!portal || pb_eq(portal, p->project->node->key))) {
                    PbObject *candidate = pb_slot(p, remote);
                    if (candidate->node) local = candidate;
                }
                if (!name) name = pb_str(proxy->node, "remoteInfo");
                if (!name) name = remote;
            }
        }
        if (local) name = pb_str(local->node, "name");
        pb_dep(p, t, name, local ? PG_TARGET : PG_EXTERNAL, NULL, condition, r->at);
    }
}

static void pb_resource(PbProject *p, PgTarget *t, PbObject *file, const char *rule,
                        const char *language) {
    PgResource res = {pb_path(p, file, 0), rule, language};
    PG_PUSH(p->ctx, t->resources, t->resource_count, res);
}

static void pb_phases(PbProject *p, PgTarget *t, PbNode *node) {
    for (PbNode *r = pb_list(p, node, "buildPhases"); r; r = r->next) {
        PbObject *phase = pb_ref(p, r);
        if (pb_eq(phase->isa, "PBXShellScriptBuildPhase")) {
            pb_script_inputs(p, t, phase->node, "inputPaths");
            pb_script_inputs(p, t, phase->node, "inputFileListPaths");
            continue;
        }
        bool sources = pb_eq(phase->isa, "PBXSourcesBuildPhase");
        bool headers = pb_eq(phase->isa, "PBXHeadersBuildPhase");
        bool linked = pb_eq(phase->isa, "PBXFrameworksBuildPhase");
        bool copy = pb_eq(phase->isa, "PBXCopyFilesBuildPhase");
        if (!sources && !headers && !linked && !copy && !pb_eq(phase->isa, "PBXResourcesBuildPhase"))
            continue;
        for (PbNode *f = pb_list(p, phase->node, "files"); f; f = f->next) {
            PbObject *build = pb_ref(p, f), *file = build;
            const char *condition = pb_condition(p, build->node);
            if (pb_eq(build->isa, "PBXBuildFile")) {
                PbNode *ref = pb_get(build->node, "fileRef");
                if (!ref) ref = pb_get(build->node, "productRef");
                file = pb_ref(p, ref);
                if (!file) pg_fail(p->ctx, PG_MISSING, f->at, "build file has no reference");
            }
            if (pb_eq(file->isa, "XCSwiftPackageProductDependency")) {
                pb_package_product(p, t, file, condition, false);
                if (linked) pb_unique(p, &t->frameworks, pb_str(file->node, "productName"));
                continue;
            }
            const char *path = pb_path(p, file, 0);
            if (linked || copy) {
                PbObject *owner = pb_producer(p, file);
                if (owner && owner->node != node)
                    pb_dep(p, t, pb_str(owner->node, "name"), PG_TARGET, NULL, condition, f->at);
                if (linked || strstr(path, ".framework") || strstr(path, ".xcframework")) {
                    pb_unique(p, &t->frameworks, path);
                    if (!owner && !file->external_path && *path && *path != '$')
                        pb_unique(p, &t->inputs, path);
                    continue;
                }
                if (owner) continue;
            }
            if (sources) pg_string(p->ctx, &t->sources, path);
            else if (headers) pg_string(p->ctx, &t->headers, path);
            else if (pb_eq(file->isa, "PBXVariantGroup")) {
                for (PbNode *v = pb_list(p, file->node, "children"); v; v = v->next) {
                    PbObject *variant = pb_ref(p, v);
                    pb_resource(p, t, variant, copy ? "copy" : "process", pb_str(variant->node, "name"));
                }
            } else pb_resource(p, t, file, copy ? "copy" : "process", NULL);
        }
    }
}

/* Synchronized directories are inputs even when the sources phase is empty.
 * Keep target-specific exceptions separate from the group's other users. */
static void pb_synced(PbProject *p, PgTarget *t, PbNode *node) {
    for (PbNode *r = pb_list(p, node, "fileSystemSynchronizedGroups"); r; r = r->next) {
        PbObject *group = pb_ref(p, r);
        const char *dir = pb_path(p, group, 0);
        pg_string(p->ctx, &t->groups, dir);
        for (PbNode *e = pb_list(p, group->node, "exceptions"); e; e = e->next) {
            PbNode *set = pb_ref(p, e)->node;
            if (!pb_eq(pb_str(set, "target"), t->id)) continue;
            for (PbNode *x = pb_list(p, set, "membershipExceptions"); x; x = x->next) {
                if (!x->text) pg_fail(p->ctx, PG_SYNTAX, x->at, "expected a file path");
                pg_string(p->ctx, &t->exclude, pg_join(p->ctx, dir, x->text));
            }
        }
    }
}

static void pg_pbx(PgCtx *ctx) {
    ctx->g.format = PG_PBX;
    PbProject p = {.ctx = ctx, .p = ctx->src};
    PbNode *doc = pb_value(&p, 0);
    (void)pb_take(&p, ';');
    pb_space(&p);
    if (p.p != ctx->end) pg_fail(ctx, PG_SYNTAX, p.p, "trailing project data");
    pb_index(&p, doc);
    PbNode *project = p.project->node;
    const char *bundle = ctx->g.name;
    ctx->g.name = pb_str(project, "name");
    PbObject *main = pb_ref(&p, pb_get(project, "mainGroup"));
    if (main && !ctx->g.name) ctx->g.name = pb_str(main->node, "name");
    if (!ctx->g.name) ctx->g.name = bundle ? bundle : "Project";
    pb_settings(&p, project, &ctx->g.settings, &ctx->g.setting_count);
    for (PbNode *r = pb_list(&p, project, "packageReferences"); r; r = r->next)
        pb_package(&p, pb_ref(&p, r));
    for (PbNode *r = pb_list(&p, project, "targets"); r; r = r->next)
        pb_target(&p, pb_ref(&p, r));
    for (size_t i = 0; i < ctx->g.target_count; i++) {
        PgTarget *t = ctx->g.targets + i;
        PbNode *node = pb_slot(&p, t->id)->node;
        pb_settings(&p, node, &t->settings, &t->setting_count);
        pb_config_inputs(&p, t, ctx->g.settings, ctx->g.setting_count);
        pb_config_inputs(&p, t, t->settings, t->setting_count);
        pb_dependencies(&p, t, node);
        pb_phases(&p, t, node);
        /* Phase entries carry conditions absent from the target's inventory. */
        for (PbNode *r = pb_list(&p, node, "packageProductDependencies"); r; r = r->next) {
            PbObject *product = pb_ref(&p, r);
            pb_package_product(&p, t, product, pb_condition(&p, product->node), true);
        }
        pb_synced(&p, t, node);
    }
}

/* DEPENDENCY GRAPH */

typedef struct PgSlot {
    const char *key;
    size_t target, product; /* one-based, zero denotes an absent entry */
} PgSlot;

static PgSlot *pg_slot(const PgCtx *ctx, const char *key) {
    size_t i = pg_hash(key) & ctx->mask;
    while (ctx->names[i].key && strcmp(ctx->names[i].key, key))
        i = (i + 1) & ctx->mask;
    return &ctx->names[i];
}

const PgTarget *pg_target(const PgGraph *graph, const char *name) {
    if (!graph || !name) return NULL;
    size_t id = pg_slot((const PgCtx *)graph, name)->target;
    return id ? graph->targets + id - 1 : NULL;
}

const PgProduct *pg_product(const PgGraph *graph, const char *name) {
    if (!graph || !name) return NULL;
    size_t id = pg_slot((const PgCtx *)graph, name)->product;
    return id ? graph->products + id - 1 : NULL;
}

static const char *pg_value(const PgSetting *settings, size_t count, const char *key,
                            const char *configuration) {
    const char *fallback = NULL;
    for (size_t i = count; i; --i) {
        const PgSetting *s = settings + i - 1;
        if (!s->key || strcmp(s->key, key) || !s->value) continue;
        if (!strcmp(s->value, "$(inherited)") || !strcmp(s->value, "$" "{inherited}")) continue;
        if (!s->configuration || !*s->configuration) {
            if (!fallback) fallback = s->value;
        } else if (configuration && !strcmp(configuration, s->configuration)) return s->value;
    }
    return fallback;
}

const char *pg_setting(const PgGraph *graph, const PgTarget *target, const char *key,
                       const char *configuration) {
    if (!graph || !key) return NULL;
    const char *local = target ? pg_value(target->settings, target->setting_count, key, configuration) : NULL;
    return local ? local : pg_value(graph->settings, graph->setting_count, key, configuration);
}

static void pg_index(PgCtx *ctx) {
    PgGraph *g = &ctx->g;
    size_t n = g->target_count, m = g->product_count;
    if (n > UINT32_MAX || m > UINT32_MAX) pg_fail(ctx, PG_LIMIT, NULL, "too many declarations");
    size_t cap = 8;
    while (cap < (n + m) * 2) cap *= 2;
    ctx->names = pg_alloc(ctx, cap * sizeof(*ctx->names));
    ctx->mask = cap - 1;
    for (size_t i = 0; i < n; ++i) {
        PgTarget *t = &g->targets[i];
        if (!t->name || !*t->name) pg_fail(ctx, PG_SYNTAX, NULL, "target has no name");
        PgSlot *slot = pg_slot(ctx, t->name);
        if (slot->target) pg_fail(ctx, PG_DUPLICATE, NULL, "duplicate target '%s'", t->name);
        slot->key = t->name;
        slot->target = i + 1;
        if (g->format == PG_SWIFT && !t->path) {
            const char *base = t->kind == PG_TEST ? "Tests" : t->kind == PG_PLUGIN ? "Plugins" : "Sources";
            t->path = pg_join(ctx, base, t->name);
        }
    }
    for (size_t i = 0; i < m; ++i) {
        const PgProduct *p = g->products + i;
        if (!p->name || !*p->name) pg_fail(ctx, PG_SYNTAX, NULL, "product has no name");
        PgSlot *slot = pg_slot(ctx, p->name);
        if (slot->product) pg_fail(ctx, PG_DUPLICATE, NULL, "duplicate product '%s'", p->name);
        slot->key = p->name;
        slot->product = i + 1;
        for (size_t j = 0; j < p->targets.count; ++j) {
            const char *key = p->targets.items[j];
            if (!pg_slot(ctx, key)->target)
                pg_fail(ctx, PG_MISSING, NULL, "product '%s' requires missing target '%s'", p->name, key);
        }
    }
}

/* Use a generation number to collapse repeated dependencies without
 * clearing an N-element set before each target. */
static void pg_edge(PgCtx *ctx, size_t *seen, size_t i, size_t dependency) {
    if (seen[dependency] == i + 1) return;
    seen[dependency] = i + 1;
    PgTarget *t = &ctx->g.targets[i];
    PG_PUSH(ctx, t->prerequisites, t->prerequisite_count, dependency);
    ++ctx->offsets[dependency + 1];
}

static void pg_edges(PgCtx *ctx) {
    PgGraph *g = &ctx->g;
    size_t n = g->target_count;
    size_t *seen = pg_alloc(ctx, n * sizeof(*seen));
    ctx->offsets = pg_alloc(ctx, (n + 1) * sizeof(*ctx->offsets));
    for (size_t i = 0; i < n; ++i) {
        PgTarget *t = g->targets + i;
        for (size_t j = 0; j < t->dependency_count; ++j) {
            PgDependency *d = t->dependencies + j;
            d->target = SIZE_MAX;
            if (d->kind == PG_EXTERNAL || (d->package && *d->package)) continue;
            PgSlot *slot = pg_slot(ctx, d->name);
            if (d->kind != PG_PRODUCT && slot->target) {
                d->target = slot->target - 1;
                pg_edge(ctx, seen, i, d->target);
            } else if (d->kind == PG_TARGET) {
                pg_fail(ctx, PG_MISSING, NULL, "target '%s' requires missing target '%s'", t->name, d->name);
            } else if (slot->product) {
                PgStrings members = g->products[slot->product - 1].targets;
                for (size_t k = 0; k < members.count; ++k) {
                    size_t index = pg_slot(ctx, members.items[k])->target - 1;
                    if (members.count == 1) d->target = index;
                    pg_edge(ctx, seen, i, index);
                }
            }
        }
    }

    /* Contiguous reverse edges drive both sorting and invalidation. */
    for (size_t i = 0; i < n; ++i) {
        ctx->offsets[i + 1] += ctx->offsets[i];
        seen[i] = ctx->offsets[i];
    }
    ctx->users = pg_alloc(ctx, ctx->offsets[n] * sizeof(*ctx->users));
    for (size_t i = 0; i < n; ++i) {
        const PgTarget *t = g->targets + i;
        for (size_t j = 0; j < t->prerequisite_count; ++j)
            ctx->users[seen[t->prerequisites[j]]++] = i;
    }
}

/* Only nodes with positive indegree remain after Kahn's algorithm. Each
 * has an edge to another such node. Follow these edges until a node
 * repeats and report just the cycle, omitting the path leading into it. */
static void pg_cycle(PgCtx *ctx, const size_t *degree, size_t *seen) {
    size_t n = ctx->g.target_count, i = 0;
    while (i < n && !degree[i]) ++i;
    memset(seen, 0, n * sizeof(*seen));
    while (!seen[i]) {
        const PgTarget *t = &ctx->g.targets[i];
        size_t j = 0;
        while (j < t->prerequisite_count && !degree[t->prerequisites[j]]) ++j;
        if (j == t->prerequisite_count) pg_fail(ctx, PG_INVALID, NULL, "inconsistent graph");
        seen[i] = t->prerequisites[j] + 1;
        i = seen[i] - 1;
    }
    size_t start = i, used = 0;
    char *path = pg_alloc(ctx, 512);
    for (;;) {
        int written = snprintf(path + used, 512 - used, "%s%s", used ? " -> " : "dependency cycle: ",
                               ctx->g.targets[i].name);
        if (written < 0 || (size_t)written >= 512 - used) break;
        if (used && i == start) break;
        used += (size_t)written;
        i = seen[i] - 1;
    }
    ctx->cycle = path;
}

static void pg_enqueue(size_t *heap, size_t *count, size_t i) {
    size_t pos = (*count)++;
    while (pos && heap[(pos - 1) / 2] > i) {
        heap[pos] = heap[(pos - 1) / 2];
        pos = (pos - 1) / 2;
    }
    heap[pos] = i;
}

static size_t pg_dequeue(size_t *heap, size_t *count) {
    size_t id = heap[0], last = heap[--*count];
    size_t pos = 0;
    while (pos * 2 + 1 < *count) {
        size_t child = pos * 2 + 1;
        if (child + 1 < *count && heap[child + 1] < heap[child]) ++child;
        if (heap[child] >= last) break;
        heap[pos] = heap[child];
        pos = child;
    }
    heap[pos] = last;
    return id;
}

static void pg_sort(PgCtx *ctx) {
    size_t n = ctx->g.target_count;
    size_t *degree = pg_alloc(ctx, n * sizeof(*degree));
    size_t *heap = pg_alloc(ctx, n * sizeof(*heap));
    size_t ready = 0, used = 0;
    ctx->order = pg_alloc(ctx, n * sizeof(*ctx->order));
    for (size_t i = 0; i < n; ++i) {
        degree[i] = ctx->g.targets[i].prerequisite_count;
        if (!degree[i]) pg_enqueue(heap, &ready, i);
    }
    while (ready) {
        size_t current = pg_dequeue(heap, &ready);
        ctx->order[used++] = current;
        for (size_t j = ctx->offsets[current]; j < ctx->offsets[current + 1]; ++j) {
            size_t target = ctx->users[j];
            if (!--degree[target]) pg_enqueue(heap, &ready, target);
        }
    }
    if (used < n) pg_cycle(ctx, degree, heap);
}

const char *pg_status_string(PgStatus code) {
    switch (code) {
        case PG_OK: return "success";
        case PG_INVALID: return "invalid argument";
        case PG_IO: return "cannot read manifest";
        case PG_SYNTAX: return "invalid manifest syntax";
        case PG_UNSUPPORTED: return "unsupported manifest construct";
        case PG_DUPLICATE: return "duplicate declaration";
        case PG_MISSING: return "missing target";
        case PG_CYCLE: return "dependency cycle";
        case PG_LIMIT: return "manifest limit exceeded";
        case PG_NOMEM: return "out of memory";
    }
    return "unknown error";
}

static PgStatus pg_error(PgError *e, PgStatus code, const char *detail) {
    if (e) {
        e->code = code;
        snprintf(e->message, sizeof(e->message), "%s", detail ? detail : pg_status_string(code));
    }
    return code;
}

void pg_free(PgGraph *g) {
    if (!g) return;
    PgCtx *ctx = (PgCtx *)g;
    while (ctx->blocks) {
        PgBlock *b = ctx->blocks;
        ctx->blocks = b->next;
        free(b);
    }
    free(ctx);
}

static PgFormat pg_detect(const char *p, const char *end) {
    for (;;) {
        while (p < end && isspace((unsigned char)*p)) ++p;
        if (end - p < 2 || *p != '/') break;
        if (p[1] == '/') {
            while (p < end && *p != '\n' && *p != '\r') ++p;
        } else if (p[1] == '*') {
            p += 2;
            while (end - p >= 2 && (p[0] != '*' || p[1] != '/')) ++p;
            if (end - p >= 2) p += 2;
        } else break;
    }
    return p < end && *p == '{' ? PG_PBX : PG_SWIFT;
}

static void pg_watch_paths(PgCtx *ctx);

static PgGraph *pg_decode(const char *src, size_t length, PgFormat format,
                          const char *file, PgError *error) {
    if (error) *error = (PgError){0};
    if (!src || (format != PG_AUTO && format != PG_SWIFT && format != PG_PBX)) {
        pg_error(error, PG_INVALID, NULL);
        return NULL;
    }
    if (length > INT32_MAX) { pg_error(error, PG_LIMIT, NULL); return NULL; }
    PgCtx *ctx = calloc(1, sizeof(*ctx));
    if (!ctx) { pg_error(error, PG_NOMEM, NULL); return NULL; }
    ctx->error = error;
    if (setjmp(ctx->abort_parse)) {
        pg_free(&ctx->g);
        return NULL;
    }
    /* Bound repeated expansions of aliases, strings and group paths. */
    size_t base = 4 * 1024 * 1024;
    ctx->bytes_left = length <= (SIZE_MAX - base) / 128 ? base + 128 * length : SIZE_MAX;
    ctx->src = pg_copy(ctx, src, length);
    ctx->end = ctx->src + length;
    const char *nul = memchr(ctx->src, 0, length);
    if (nul) pg_fail(ctx, PG_SYNTAX, nul, "unexpected zero byte");
    if (length >= 3 && !memcmp(ctx->src, "\xef\xbb\xbf", 3)) {
        ctx->bom = 3;
        ctx->src += ctx->bom;
    }
    ctx->g.format = format == PG_AUTO ? pg_detect(ctx->src, ctx->end) : format;
    if (file) {
        const char *slash = strrchr(file, '/');
        if (slash) {
            size_t n = (size_t)(slash - file);
            if (ctx->g.format == PG_PBX && n >= 10 && !memcmp(slash - 10, ".xcodeproj", 10)) {
                size_t end = n - 10;
                n = end;
                while (n && file[n - 1] != '/') --n;
                if (n < end) ctx->g.name = pg_copy(ctx, file + n, end - n);
                if (n) --n;
            }
            if (!n && *file == '/') n = 1;
            if (n) ctx->root = pg_copy(ctx, file, n);
        }
    }
    if (ctx->g.format == PG_SWIFT) pg_swift(ctx);
    else pg_pbx(ctx);
    pg_index(ctx);
    pg_edges(ctx);
    pg_sort(ctx);
    pg_watch_paths(ctx);
    ctx->error = NULL;
    return &ctx->g;
}

PgGraph *pg_parse(const char *source, size_t length, PgFormat format, PgError *error) {
    return pg_decode(source, length, format, NULL, error);
}

PgGraph *pg_load(const char *path, PgError *error) {
    if (error) *error = (PgError){0};
    if (!path || !*path) { pg_error(error, PG_INVALID, NULL); return NULL; }
    struct stat st;
    char *expanded = NULL;
    if (!stat(path, &st) && S_ISDIR(st.st_mode)) {
        size_t len = strlen(path);
        while (len && path[len - 1] == '/') --len;
        bool project = len >= 10 && !memcmp(path + len - 10, ".xcodeproj", 10);
        const char *leaf = project ? "/project.pbxproj" : "/Package.swift";
        expanded = malloc(len + strlen(leaf) + 1);
        if (!expanded) { pg_error(error, PG_NOMEM, NULL); return NULL; }
        memcpy(expanded, path, len);
        strcpy(expanded + len, leaf);
        path = expanded;
    }
    FILE *f = fopen(path, "rb");
    PgGraph *g = NULL;
    PgStatus status = PG_IO;
    char *bytes = NULL;
    if (!f || fseek(f, 0, SEEK_END)) goto done;
    long length = ftell(f);
    if (length < 0 || fseek(f, 0, SEEK_SET)) goto done;
    if (length > INT32_MAX) { status = PG_LIMIT; goto done; }
    bytes = malloc((size_t)length + 1);
    if (!bytes) { status = PG_NOMEM; goto done; }
    if (fread(bytes, 1, (size_t)length, f) != (size_t)length) goto done;
    status = PG_OK;
    g = pg_decode(bytes, (size_t)length, PG_AUTO, path, error);
done:
    if (status != PG_OK) pg_error(error, status, NULL);
    if (f) fclose(f);
    free(bytes);
    free(expanded);
    return g;
}

/* INCREMENTAL PLANNING */

/* Lexical normalization also works for deleted or generated files. */
static void pg_normalize(char *out, const char *path) {
    const char *rooted = pb_root_path(path);
    if (rooted) path = rooted;
    size_t base = *path == '/', len = base;
    if (base) *out = '/';
    while (*path) {
        if (*path == '/') { ++path; continue; }
        const char *part = path;
        while (*path && *path != '/') ++path;
        size_t n = (size_t)(path - part);
        if (n == 1 && *part == '.') continue;
        if (n == 2 && !memcmp(part, "..", 2)) {
            size_t start = len;
            while (start > base && out[start - 1] != '/') --start;
            if (len > base && (len - start != 2 || memcmp(out + start, "..", 2))) {
                len = start > base ? start - 1 : base;
                continue;
            }
            if (base) continue;
        }
        if (len > base) out[len++] = '/';
        memcpy(out + len, part, n);
        len += n;
    }
    out[len] = 0;
}

typedef struct PgWatch {
    const char *path;
    size_t length, target;
    struct PgWatch *next;
    bool explicit_input;
} PgWatch;

static const char *pg_path(PgCtx *ctx, const char *base, const char *path) {
    const char *joined = pg_join(ctx, base, path);
    if (!strstr(joined, "//") && !strstr(joined, "/.") && *joined != '.' &&
        *joined != '$' && (!*joined || joined[strlen(joined) - 1] != '/')) return joined;
    char *out = pg_alloc(ctx, strlen(joined) + 1);
    pg_normalize(out, joined);
    return out;
}

static void pg_watch_one(PgCtx *ctx, size_t target, const char *path, bool explicit_input) {
    PgWatch **head = &ctx->watches[pg_hash(path) & ctx->watch_mask];
    PgWatch *w = pg_alloc(ctx, sizeof(*w));
    *w = (PgWatch){path, strlen(path), target, *head, explicit_input};
    *head = w;
}

/* Outside-project references have no project prefix after normalization.
 * Index their absolute form as well as the spelling relative to the root. */
static const char *pg_outside(PgCtx *ctx, const char *path) {
    if (ctx->root && *ctx->root && (!strncmp(path, "../", 3) || !strcmp(path, "..")))
        return pg_path(ctx, ctx->root, path);
    return NULL;
}

static void pg_watch(PgCtx *ctx, size_t target, const char *path, bool explicit_input) {
    pg_watch_one(ctx, target, path, explicit_input);
    const char *other = pg_outside(ctx, path);
    if (other) pg_watch_one(ctx, target, other, explicit_input);
}

static void pg_watch_paths(PgCtx *ctx) {
    const PgGraph *g = &ctx->g;
    if (ctx->root) ctx->root = pg_path(ctx, NULL, ctx->root);
    size_t count = g->target_count;
    for (size_t i = 0; i < g->target_count; ++i) {
        const PgTarget *t = &g->targets[i];
        count += t->sources.count + t->headers.count + t->inputs.count +
                 t->groups.count + t->resource_count;
    }
    size_t cap = 8;
    while (cap < count * 2) cap *= 2;
    ctx->watch_mask = cap - 1;
    ctx->watches = pg_alloc(ctx, cap * sizeof(*ctx->watches));
    ctx->ignored = pg_alloc(ctx, g->target_count * sizeof(*ctx->ignored));
    for (size_t i = 0; i < g->target_count; ++i) {
        const PgTarget *t = &g->targets[i];
        const char *base = g->format == PG_SWIFT ? t->path : NULL;
        if (base && !t->explicit_sources) pg_watch(ctx, i, pg_path(ctx, NULL, base), false);
        PgStrings inputs[] = {t->sources, t->headers, t->groups};
        for (size_t k = 0; k < sizeof(inputs) / sizeof(*inputs); ++k) {
            for (size_t j = 0; j < inputs[k].count; ++j)
                pg_watch(ctx, i, pg_path(ctx, base, inputs[k].items[j]), false);
        }
        for (size_t j = 0; j < t->inputs.count; ++j)
            pg_watch(ctx, i, pg_path(ctx, base, t->inputs.items[j]), true);
        for (size_t j = 0; j < t->resource_count; ++j)
            pg_watch(ctx, i, pg_path(ctx, base, t->resources[j].path), false);
        for (size_t j = 0; j < t->exclude.count; ++j) {
            const char *path = pg_path(ctx, base, t->exclude.items[j]);
            pg_string(ctx, &ctx->ignored[i], path);
            const char *other = pg_outside(ctx, path);
            if (other) pg_string(ctx, &ctx->ignored[i], other);
        }
    }
}

static bool pg_ignored(PgStrings ignored, const char *path) {
    for (size_t j = 0; j < ignored.count; ++j) {
        const char *p = ignored.items[j];
        size_t n = strlen(p);
        if (!n || (!strncmp(p, path, n) && (!path[n] || path[n] == '/'))) return true;
    }
    return false;
}

/* Hash all component prefixes in one pass. A directory watch covers all
 * descendants, but an exclusion applies only to its declaring target. */
static void pg_mark_path(const PgCtx *ctx, const char *path, unsigned char *dirty) {
    uint64_t h = UINT64_C(14695981039346656037);
    bool relative = *path != '/' && strcmp(path, "..") && strncmp(path, "../", 3);
    for (size_t n = 0;; ++n) {
        if ((!n && relative) || (n && (path[n] == '/' || !path[n]))) {
            const PgWatch *w = ctx->watches[h & ctx->watch_mask];
            for (; w; w = w->next) {
                if (!dirty[w->target] && w->length == n && !memcmp(path, w->path, n) &&
                    (w->explicit_input || !pg_ignored(ctx->ignored[w->target], path)))
                    dirty[w->target] = 1;
            }
        }
        if (!path[n]) break;
        h = (h ^ (uint8_t)path[n]) * UINT64_C(1099511628211);
    }
}

static PgStatus pg_changes(const PgCtx *ctx, const PgChanges *changes,
                           unsigned char *dirty, PgError *error) {
    size_t n = ctx->g.target_count;
    for (size_t i = 0; i < changes->target_count; ++i) {
        const char *name = changes->targets[i];
        if (!name || !*name) return pg_error(error, PG_INVALID, NULL);
        size_t id = pg_slot(ctx, name)->target;
        if (!id) {
            if (error) {
                error->code = PG_MISSING;
                snprintf(error->message, sizeof(error->message), "unknown changed target '%s'", name);
            }
            return PG_MISSING;
        }
        dirty[id - 1] = 1;
    }
    size_t max = 0;
    for (size_t i = 0; i < changes->file_count; ++i) {
        const char *file = changes->files[i];
        if (!file || !*file) return pg_error(error, PG_INVALID, NULL);
        size_t length = strlen(file);
        if (length > max) max = length;
    }
    if (!max) return PG_OK;
    char *buffer = malloc(max + 1);
    if (!buffer) return pg_error(error, PG_NOMEM, NULL);
    size_t root = ctx->root ? strlen(ctx->root) : 0;
    for (size_t i = 0; i < changes->file_count; ++i) {
        pg_normalize(buffer, changes->files[i]);
        const char *path = buffer;
        if (root && !strncmp(path, ctx->root, root) &&
            (path[root] == '/' || (root == 1 && *path == '/'))) {
            if (*path == '/') pg_mark_path(ctx, path, dirty);
            path += root + (path[root] == '/');
        }
        const char *leaf = strrchr(path, '/');
        leaf = leaf ? leaf + 1 : path;
        size_t len = strlen(leaf);
        if ((ctx->g.format == PG_SWIFT &&
             (!strcmp(path, "Package.swift") || !strcmp(path, "Package.resolved"))) ||
            (ctx->g.format == PG_PBX &&
             (!strcmp(leaf, "project.pbxproj") || !strcmp(leaf, "Package.resolved") ||
              (len >= 9 && !strcmp(leaf + len - 9, ".xcconfig"))))) {
            memset(dirty, 1, n);
            break;
        }
        pg_mark_path(ctx, path, dirty);
    }
    free(buffer);
    return PG_OK;
}

PgStatus pg_plan(const PgGraph *graph, const PgChanges *changes, PgPlan *plan, PgError *error) {
    if (error) *error = (PgError){0};
    if (plan) *plan = (PgPlan){0};
    if (!graph || !plan || (changes && ((changes->target_count && !changes->targets) ||
                                        (changes->file_count && !changes->files))))
        return pg_error(error, PG_INVALID, NULL);
    const PgCtx *ctx = (const PgCtx *)graph;
    if (ctx->cycle) return pg_error(error, PG_CYCLE, ctx->cycle);
    if (changes && !changes->target_count && !changes->file_count) return PG_OK;
    size_t n = graph->target_count;
    size_t *order = malloc((n ? n : 1) * sizeof(*order));
    if (!order) return pg_error(error, PG_NOMEM, NULL);
    if (!changes) {
        memcpy(order, ctx->order, n * sizeof(*order));
        *plan = (PgPlan){order, n};
        return PG_OK;
    }
    unsigned char *dirty = calloc(n ? n : 1, 1);
    if (!dirty) { free(order); return pg_error(error, PG_NOMEM, NULL); }
    PgStatus status = pg_changes(ctx, changes, dirty, error);
    if (status != PG_OK) {
        free(dirty);
        free(order);
        return status;
    }
    /* All prerequisites precede their users. Propagate dirtiness while
     * filtering the canonical order, without a second graph traversal. */
    plan->order = order;
    for (size_t i = 0; i < n; ++i) {
        size_t id = ctx->order[i];
        if (!dirty[id]) continue;
        order[plan->count++] = id;
        for (size_t j = ctx->offsets[id]; j < ctx->offsets[id + 1]; ++j)
            dirty[ctx->users[j]] = 1;
    }
    free(dirty);
    return PG_OK;
}

void pg_plan_free(PgPlan *plan) {
    if (!plan) return;
    free(plan->order);
    *plan = (PgPlan){0};
}
