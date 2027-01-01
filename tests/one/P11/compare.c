/*
 * compare.c: asks tq.h about every expression of a program and compares the answers with those of the stock compiler.
 *
 *   compare <prelude or SDK image> <library table or -> [-v] <list> <file.swift> ... [-- <list> <file.swift> ...] ...
 *
 * A list is what stock_list.c wrote for the program, read through swift-demangle. The report has one line per question:
 * how many expressions were compared, how many answers were known, how many of them were wrong; then the reasons that
 * were given most often for "not known". compare.sh does all of it for the features. Exit status 1: an answer is wrong.
 */
#include "tq_checker.h"

#include "dcl_image.h"
#include "expand.h"
#include "parser.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

typedef struct Line { long start, end; const char *kind, *type, *want, *decl, *flags; } Line;
typedef struct Lines { Line *items; size_t count, cap; } Lines;

typedef enum Question { Q_TYPE = 0, Q_WANT, Q_REF, Q_CALL, Q_THROWS, Q_CLOSURE, Q_HOP, Q_PLACE, Q_COUNT } Question;
static const char *const question_names[Q_COUNT] = {"type", "want", "ref", "call", "throws", "closure", "hop",
                                                  "place"};

typedef struct Reason { const char *text; uint32_t count; } Reason;
static struct { uint32_t compared, known, wrong; } totals[Q_COUNT];
static Reason reasons[8192];
static uint32_t reason_count, unmatched, refused, programs;
static bool verbose;
static const char *current;             /* the file being compared */

static char *read_file(const char *path, size_t *len) {
    FILE *in = fopen(path, "rb");
    if (!in) { perror(path); exit(2); }
    fseek(in, 0, SEEK_END);
    *len = (size_t)ftell(in);
    rewind(in);
    char *text = malloc(*len + 1);
    if (!text || fread(text, 1, *len, in) != *len) exit(2);
    text[*len] = '\0';
    fclose(in);
    return text;
}

/* ---- Texts of types ---- */

static bool word(char c) { return isalnum((unsigned char)c) || c == '_' || c == '$' || (unsigned char)c >= 0x80; }

/* "M.(Entry in _0F..)" to "M.Entry", "any P<Self.P.Element == T>" to "any P<T>" */
static void without_notes(const char *in, char *out, size_t cap) {
    size_t n = 0;
    while (*in && n + 1 < cap) {
        const char *after = *in == '(' && strncmp(in, "(extension ", 11) ? strstr(in, " in _") : NULL;
        size_t len = 1;
        while (word(in[len])) ++len;
        if (after == in + len) {
            memcpy(out + n, in + 1, len - 1 < cap - n ? len - 1 : 0);
            n += len - 1;
            in = strchr(in, ')') + 1;
            continue;
        }
        const char *same = !strncmp(in, "Self.", 5) ? strstr(in, " == ") : NULL;
        len = 0;
        while (same && in + len < same && (word(in[len]) || in[len] == '.')) ++len;
        if (same && in + len == same) { in = same + 4; continue; }
        out[n++] = *in++;
    }
    out[n] = '\0';
}

static void without_modules(char *text) {
    char *to = text;
    for (const char *in = text; *in;) {
        size_t len = 0;
        while (word(in[len])) ++len;
        if (len && in[len] == '.' && word(in[len + 1])) { in += len + 1; continue; }
        if (!len) len = 1;
        memmove(to, in, len);
        to += len;
        in += len;
    }
    *to = '\0';
}

/* Drops what the two texts write differently or what is only about how a value is passed. */
static void plain(const char *in, char *out, size_t cap) {
    static const char *const skip[] = {
        "@escaping ", "@noescape ", "@Sendable ", "@autoclosure ", "__owned ", "__shared ", "any ", "some ",
        "borrowing ", "consuming ", "sending ", "@isolated(any) ", "nonisolated(nonsending) ", "@Swift.MainActor ",
        "@_Concurrency.MainActor ", "isolated ", "inout ", "Swift.AnyObject", "AnyObject", "&Swift.Sendable",
        "& Swift.Sendable", "& AnyObject", "ObjectiveC.NSObjectProtocol & ", " "};
    size_t n = 0;
    const bool func = strstr(in, "->") != NULL;
    while (*in && n + 24 < cap) {
        bool skipped = false;
        /* Labels are no part of a function type. */
        if (func && n && (in[-1] == '(' || in[-1] == ' ') && word(*in)) {
            size_t len = 1;
            while (word(in[len])) ++len;
            if (in[len] == ':' && in[len + 1] == ' ') { in += len + 2; continue; }
        }
        if (!n || !word(in[-1]) || *in == ' ')
            for (size_t i = 0; i < sizeof(skip) / sizeof(*skip) && !skipped; ++i)
                if (!strncmp(in, skip[i], strlen(skip[i]))) { in += strlen(skip[i]); skipped = true; }
        if (skipped) continue;
        if (in[0] == '$' && isdigit((unsigned char)in[1])) {        /* $1_0 is B1 or so for the stock tools */
            char *after = NULL;
            unsigned long depth = strtoul(in + 1, &after, 10);
            unsigned long index = *after == '_' ? strtoul(after + 1, &after, 10) : 0;
            out[n++] = (char)('A' + index % 26);
            if (depth) n += (size_t)snprintf(out + n, cap - n, "%lu", depth);
            in = after;
            continue;
        }
        if (!strncmp(in, "_Concurrency.", 13) && !(n && word(in[-1]))) {       /* the stock tools say Swift */
            n += (size_t)snprintf(out + n, cap - n, "Swift.");
            in += 13;
            continue;
        }
        if (!strncmp(in, "@dynamic_self ", 14)) {              /* `@dynamic_self M.Box` is Self */
            n += (size_t)snprintf(out + n, cap - n, "Self");
            for (in += 14; word(*in) || *in == '.'; ) ++in;
            continue;
        }
        if (*in == '[' || *in == ']') {                             /* $0_0.[M.P]Item is A.M.P.Item */
            if (*in++ == ']') out[n++] = '.';
            continue;
        }
        if (*in == '(') {                                           /* (Any)... is Any... */
            const char *end = strchr(in, ')');
            size_t len = end ? (size_t)(end - in) : 0;
            if (len && !strncmp(end, ")...", 4) && !memchr(in + 1, '(', len - 1) && n + len < cap) {
                memcpy(out + n, in + 1, len - 1);
                n += len - 1;
                in = end + 1;
                continue;
            }
        }
        if (!strncmp(in, "Swift.Void", 10) && !word(in[10])) { out[n++] = '('; out[n++] = ')'; in += 10; continue; }
        out[n++] = *in++;
    }
    out[n] = '\0';
}

static bool same_type(OneCx *cx, const Ty *t, const char *stock) {
    char a[4096], b[4096];
    char clean[4096];
    const char *ours = ty_str(cx, t);
    /* An opaque type is named by its declaration here and there, in two ways that cannot be compared. */
    if (strstr(ours, "@opaque(") && strstr(stock, "<<opaque return type")) return true;
    plain(ours, a, sizeof(a));
    without_notes(stock, clean, sizeof(clean));
    plain(clean, b, sizeof(b));
    if (strstr(b, "__C.")) { without_modules(a); without_modules(b); }
    return !strcmp(a, b);
}

/* "static (extension in M):M.Box<A>.make<B>(x: B) -> A" to "M.Box.make" */
static void decl_path(const char *in, char *out, size_t cap) {
    size_t n = 0;
    int depth = 0;
    if (!strncmp(in, "static ", 7)) in += 7;
    if (!strncmp(in, "(extension in ", 14) && strstr(in, "):")) in = strstr(in, "):") + 2;
    if (!strncmp(in, "static ", 7)) in += 7;
    if (!strncmp(in, "_Concurrency.", 13)) {
        n = (size_t)snprintf(out, cap, "Swift.");
        in += 13;
    }
    for (; *in && n + 1 < cap; ++in) {
        bool operator_name = n && out[n - 1] == '.' && !word(*in);
        if (operator_name) {
            while (*in && *in != ' ' && n + 1 < cap) out[n++] = *in++;
            break;
        }
        if (!strncmp(in, " : ", 3)) break;
        if (*in == '<') ++depth;
        else if (*in == '>' && depth) --depth;
        else if (!depth && (*in == '(' || *in == ' ')) break;
        else if (!depth) out[n++] = *in;
    }
    out[n] = '\0';
}

static void own_path(OneCx *cx, const Dcl *d, OneText *out) {
    const Dcl *up = d->parent;
    if (up && up->kind == DCL_EXTENSION) up = dcl_nominal(cx, up);
    if (up) { own_path(cx, up, out); one_text(out, "."); }
    if (d->kind == DCL_INIT) one_text(out, "init");
    else if (d->kind == DCL_SUBSCRIPT) one_text(out, "subscript");
    else if (!up && sv_eq_cstr(d->name, "_Concurrency")) one_text(out, "Swift");      /* so the stock tools print it */
    else one_text_sv(out, d->name);
}

/* ---- The lines of the stock compiler ---- */

static void read_line(Lines *l, char *line) {
    char *field[8] = {0};
    for (uint32_t i = 0; i < 8 && line; ++i) {
        field[i] = line;
        line = strchr(line, '\t');
        if (line) *line++ = '\0';
    }
    if (!field[7]) return;
    if (l->count == l->cap) {
        l->cap = l->cap ? l->cap * 2 : 256;
        l->items = realloc(l->items, l->cap * sizeof(Line));
        if (!l->items) exit(2);
    }
    l->items[l->count++] = (Line){strtol(field[1], NULL, 10), strtol(field[2], NULL, 10), field[3], field[4], field[5],
                                  field[6], field[7]};
}

/* The lines of one source file; the text is cut up in place, and once only. */
static Lines lines_of(char *text, const char *name) {
    Lines l = {0};
    bool here = false;
    const char *base = strrchr(name, '/');
    base = base ? base + 1 : name;
    for (char *at = text; at && *at;) {
        char *next = strchr(at, '\n');
        if (at[0] == 'F' && at[1] == '\t') {
            size_t len = next ? (size_t)(next - at) : strlen(at), n = strlen(base);
            char before = len >= n + 2 ? at[len - n - 1] : '\0';
            here = (before == '/' || before == '\t') && !strncmp(at + len - n, base, n);
        } else if (here && at[0] == 'E') {
            if (next) *next = '\0';
            read_line(&l, at);
        }
        at = next ? next + 1 : NULL;
    }
    return l;
}

/* The kind that the stock compiler has for an expression of ours; NULL: it is found by the place of its name. */
static bool kind_fits(const AstExpr *e, const char *kind) {
    switch (e->kind) {
        case EXPR_INT: return !strcmp(kind, "integer_literal_expr") || !strcmp(kind, "float_literal_expr");
        case EXPR_FLOAT: return !strcmp(kind, "float_literal_expr");
        case EXPR_STRING: return !strcmp(kind, "string_literal_expr");
        case EXPR_STRING_INTERP: return !strcmp(kind, "interpolated_string_literal_expr");
        case EXPR_BOOL: return !strcmp(kind, "boolean_literal_expr");
        case EXPR_NIL: return !strcmp(kind, "nil_literal_expr");
        case EXPR_IDENT: return !strcmp(kind, "declref_expr") || !strcmp(kind, "member_ref_expr");
        case EXPR_SELF: return !strcmp(kind, "declref_expr");
        case EXPR_MEMBER:
            return !strcmp(kind, "member_ref_expr") || !strcmp(kind, "dot_syntax_call_expr") ||
                   !strcmp(kind, "tuple_element_expr") || !strcmp(kind, "dynamic_member_ref_expr");
        case EXPR_FORCE_UNWRAP: return !strcmp(kind, "force_value_expr");
        case EXPR_OPTIONAL_CHAIN: return !strcmp(kind, "bind_optional_expr");
        case EXPR_CALL: return !strcmp(kind, "call_expr");
        case EXPR_SUBSCRIPT: return !strcmp(kind, "subscript_expr");
        case EXPR_PREFIX: return !strcmp(kind, "prefix_unary_expr");
        case EXPR_POSTFIX: return !strcmp(kind, "postfix_unary_expr");
        case EXPR_BINARY: return !strcmp(kind, "binary_expr");
        case EXPR_ASSIGN:
            return !strcmp(kind, sv_eq_cstr(e->as.op_expr.op, "=") ? "assign_expr" : "binary_expr");
        case EXPR_TERNARY: return !strcmp(kind, "ternary_expr");
        case EXPR_CAST:
            return strstr(kind, "checked_cast_expr") || !strcmp(kind, "coerce_expr") ||
                   !strcmp(kind, "is_subtype_expr");
        case EXPR_TRY:
            return !strcmp(kind, "try_expr") || !strcmp(kind, "optional_try_expr") || !strcmp(kind, "force_try_expr");
        case EXPR_AWAIT: return !strcmp(kind, "await_expr");
        case EXPR_CLOSURE: return !strcmp(kind, "closure_expr");
        case EXPR_TUPLE: return !strcmp(kind, e->as.tuple.elem_count == 1 ? "paren_expr" : "tuple_expr");
        case EXPR_ARRAY: return !strcmp(kind, "array_expr");
        case EXPR_DICT: return !strcmp(kind, "dictionary_expr");
        case EXPR_KEYPATH: return !strcmp(kind, "keypath_expr");
        default: return false;
    }
}

static long start_of(const AstExpr *e, const char *text, size_t len) {
    switch (e->kind) {
        case EXPR_MEMBER: return start_of(e->as.member.base, text, len);
        case EXPR_CALL: case EXPR_SUBSCRIPT: return start_of(e->as.call.callee, text, len);
        case EXPR_SPECIALIZE: return start_of(e->as.specialize.base, text, len);
        case EXPR_OPTIONAL_CHAIN: case EXPR_FORCE_UNWRAP: return start_of(e->as.unary.inner, text, len);
        case EXPR_POSTFIX: case EXPR_BINARY: case EXPR_ASSIGN:
            return start_of(e->as.op_expr.lhs ? e->as.op_expr.lhs : e->as.op_expr.rhs, text, len);
        case EXPR_PREFIX: {
            const char *op = e->as.op_expr.op.ptr;
            return op >= text && op < text + len ? op - text : (long)e->loc.offset;
        }
        case EXPR_TERNARY: return start_of(e->as.ternary.cond, text, len);
        case EXPR_CAST: return start_of(e->as.cast.expr, text, len);
        default: return (long)e->loc.offset;
    }
}

/* Where the name of a used declaration stands. */
static long name_of(const AstExpr *e, const char *text, size_t len) {
    const char *at = NULL;
    switch (e->kind) {
        case EXPR_CALL: return name_of(e->as.call.callee, text, len);
        case EXPR_SPECIALIZE: return name_of(e->as.specialize.base, text, len);
        case EXPR_MEMBER: return (long)e->as.member.member.loc.offset;
        case EXPR_IDENT: return (long)e->loc.offset;
        case EXPR_BINARY: case EXPR_ASSIGN: case EXPR_PREFIX: case EXPR_POSTFIX: at = e->as.op_expr.op.ptr; break;
        default: break;
    }
    return at >= text && at < text + len ? at - text : -1;
}

static int by_place(const void *a, const void *b) {
    const Line *x = a, *y = b;
    if (x->start != y->start) return x->start < y->start ? -1 : 1;
    return (x->end > y->end) - (x->end < y->end);
}

static size_t first_at(const Lines *l, long start) {
    size_t lo = 0, hi = l->count;
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        if (l->items[mid].start < start) lo = mid + 1; else hi = mid;
    }
    return lo;
}

/* Several calls can start at one place, `a.b().c()`: the outer ones end later, and our outer nodes come first. */
static const Line *stock_line(const Lines *l, const TqFile *f, uint32_t at, const long *starts) {
    const AstExpr *e = f->nodes.items[at]->expr;
    uint32_t inner = 0, ours = 0, theirs = 0;
    long end = e->kind == EXPR_MEMBER ? (long)e->as.member.member.loc.offset : e->kind == EXPR_IDENT ? starts[at] : -1;
    for (uint32_t i = at; end < 0 && i < f->nodes.count && i < at + 400; ++i) {
        const AstExpr *other = f->nodes.items[i]->expr;
        if (starts[i] == starts[at] && other->kind == e->kind && i > at) ++inner;
    }
    for (uint32_t i = at; end < 0 && i-- > 0 && at - i < 400;)
        ours += starts[i] == starts[at] && f->nodes.items[i]->expr->kind == e->kind;
    ours += inner + 1;
    const Line *found = NULL;
    for (size_t i = first_at(l, starts[at]); i < l->count && l->items[i].start == starts[at]; ++i) {
        const Line *line = &l->items[i];
        if (strchr(line->flags, 'i') || !kind_fits(e, line->kind) || !strcmp(line->type, "-")) continue;
        if (end >= 0) {
            if (line->end == end) return line;
            continue;
        }
        if (theirs++ == inner) found = line;
    }
    return ours == theirs ? found : NULL;
}

/* ---- Comparing ---- */

static bool is_operator(const AstExpr *e) {
    return e->kind == EXPR_BINARY || e->kind == EXPR_PREFIX || e->kind == EXPR_POSTFIX ||
           (e->kind == EXPR_ASSIGN && !sv_eq_cstr(e->as.op_expr.op, "="));
}

/* What the reason is about: the operator or the last name. */
static StrView subject(const AstExpr *e) {
    if (is_operator(e)) return e->as.op_expr.op;
    if (e->kind == EXPR_CALL) return subject(e->as.call.callee);
    if (e->kind == EXPR_SPECIALIZE) return subject(e->as.specialize.base);
    if (e->kind == EXPR_MEMBER) return e->as.member.member.name;
    if (e->kind == EXPR_IDENT || e->kind == EXPR_IMPLICIT_MEMBER) return e->as.ident.name;
    return sv_from_cstr(ast_expr_kind_name(e->kind));
}

static void note_reason(Question q, const char *why, StrView op) {
    if (!why) why = "no reason given";
    char text[256];
    snprintf(text, sizeof(text), "%s: %s%s%.*s", question_names[q], why, op.len ? " " : "", (int)op.len,
             op.len ? op.ptr : "");
    for (uint32_t i = 0; i < reason_count; ++i)
        if (!strcmp(reasons[i].text, text)) { ++reasons[i].count; return; }
    if (reason_count < sizeof(reasons) / sizeof(*reasons)) reasons[reason_count++] = (Reason){strdup(text), 1};
}

static bool score(Question q, bool known, const TqApi *api, const AstExpr *e) {
    ++totals[q].compared;
    if (!known && verbose) {
        const char *why = api->why(api->ctx);
        printf("OPEN %s %s:%u:%u %s\n", question_names[q], current, e->loc.line, e->loc.col, why ? why : "");
    }
    if (known) ++totals[q].known;
    else note_reason(q, api->why(api->ctx), verbose || is_operator(e) ? subject(e) : sv_empty());
    return known;
}

static void wrong(Question q, const char *path, const AstExpr *e, const char *ours, const char *stock) {
    ++totals[q].wrong;
    if (totals[q].wrong <= 400)
        printf("WRONG %s %s:%u:%u %s: ours %s, stock %s\n", question_names[q], path, e->loc.line, e->loc.col,
               ast_expr_kind_name(e->kind), ours, stock);
}

/* Result builders put calls of their own at the place of others: `own` is taken if it is among them. */
static const Line *decl_line(const Lines *l, long at, bool init, const char *own) {
    if (at < 0) return NULL;
    const Line *first = NULL;
    for (size_t i = 0; i < l->count; ++i) {
        const Line *line = &l->items[i];
        if (line->decl[0] == '-' || line->decl[0] == 'c') continue;
        bool here = !strcmp(line->kind, "member_ref_expr") ? line->end == at
                                                          : line->start == at && !strcmp(line->kind, "declref_expr");
        if (!here || (strstr(line->decl, ".init(") || strstr(line->decl, ".init<")) != init) continue;
        char path[1024], clean[4096];
        without_notes(line->decl, clean, sizeof(clean));
        decl_path(clean, path, sizeof(path));
        if (own && !strcmp(own, path)) return line;
        if (!first) first = line;
    }
    return first;
}

static void compare_decl(Question q, OneCx *cx, const TqApi *api, const Lines *l, const char *path, const AstExpr *e,
                         const Dcl *d, long at) {
    OneText own = {.arena = cx->arena};
    if (d) own_path(cx, d, &own);
    const Line *line = decl_line(l, at, d && d->kind == DCL_INIT, own.items);
    if (!line) { if (d) return; line = decl_line(l, at, true, NULL); }
    if (!line || !score(q, d != NULL, api, e)) return;
    char stock[1024], clean[4096];
    without_notes(line->decl, clean, sizeof(clean));
    decl_path(clean, stock, sizeof(stock));
    if (strcmp(own.items ? own.items : "", stock)) wrong(q, path, e, own.items ? own.items : "", line->decl);
}

/* A read loads inside of `x!`, so its type tells nothing. */
static void compare_place(const TqApi *api, const AstExpr *e, const Line *line, const char *path) {
    if (e->kind != EXPR_IDENT && e->kind != EXPR_SELF && e->kind != EXPR_MEMBER && e->kind != EXPR_SUBSCRIPT)
        return;
    if (strchr(line->flags, 'u')) return;
    bool ours = false, stock = strchr(line->flags, 'l') != NULL;
    if (score(Q_PLACE, api->is_lvalue(api->ctx, e, &ours), api, e) && ours != stock)
        wrong(Q_PLACE, path, e, ours ? "a place" : "a value", stock ? "a place" : "a value");
}

static void compare_node(OneCx *cx, const TqApi *api, const Lines *l, uint32_t at, const long *starts, const char *path,
                         const char *text, size_t len) {
    const TqFile *f = api->ctx;
    const AstExpr *e = f->nodes.items[at]->expr;
    const Line *line = stock_line(l, f, at, starts);
    if ((e->kind == EXPR_CALL || is_operator(e)) && !tq_is_literal(e)) {
        const TqCall *c = api->call(api->ctx, e);
        if (!c || c->kind == TQ_CALL_FUNC) compare_decl(Q_CALL, cx, api, l, path, e, c ? c->callee.decl : NULL,
                                                        name_of(e, text, len));
        if (c && line && score(Q_THROWS, true, api, e)) {
            bool stock = strchr(line->flags, 't') != NULL;
            if (c->can_throw != stock)
                wrong(Q_THROWS, path, e, c->can_throw ? "throws" : "does not", stock ? "throws" : "does not");
        }
        TqHop hop;
        if (c && line && f->nodes.items[at]->awaited && score(Q_HOP, api->hop(api->ctx, e, &hop), api, e)) {
            bool stock = strchr(line->flags, 'h') != NULL;
            if (hop.needed != stock) wrong(Q_HOP, path, e, hop.needed ? "hops" : "stays", stock ? "hops" : "stays");
        }
    } else if (e->kind == EXPR_IDENT || e->kind == EXPR_MEMBER) {
        const TqNode *up = f->nodes.items[at]->parent;
        if (!up || up->expr->kind != EXPR_CALL || up->expr->as.call.callee != e) {
            const TqRef *r = api->ref(api->ctx, e);
            if (!r || !dcl_is_local(r->decl))
                compare_decl(Q_REF, cx, api, l, path, e, r ? r->decl : NULL, name_of(e, text, len));
        }
    }
    if (!line) { ++unmatched; return; }
    if (e->kind == EXPR_CLOSURE) {
        const TqClosure *c = api->closure(api->ctx, e);
        if (score(Q_CLOSURE, c != NULL, api, e) && !same_type(cx, c->type, line->type))
            wrong(Q_CLOSURE, path, e, ty_str(cx, c->type), line->type);
        return;
    }
    compare_place(api, e, line, path);
    const Ty *t = api->type(api->ctx, e);
    const TqNode *n = f->nodes.items[at];
    /* A member function without its base has another type in the stock tree. */
    const TqRef *r = e->kind == EXPR_IDENT && t && t->kind == TY_FUNC ? api->ref(api->ctx, e) : NULL;
    if (r && r->base != TQ_BASE_NONE) return;
    /* The stock compiler converts an Optional inside of its chain. */
    bool inside = !strcmp(line->type, "Swift.Optional<Any>") || !strcmp(line->type, "Swift.Optional<Swift.AnyObject>");
    if (t && ty_wrapped(cx, t) && inside) return;
    const Ty *whole = t && ty_wrapped(cx, t) && !strcmp(line->type, line->want) ? api->want(api->ctx, e) : NULL;
    if (score(Q_TYPE, t != NULL, api, e) && !same_type(cx, t, line->type) &&
        !(whole && same_type(cx, whole, line->type)))
        wrong(Q_TYPE, path, e, ty_str(cx, t), line->type);
    /* The conversion of a base to the class that has the member is left to the tree builder. */
    if (n->role == TQ_ROLE_PLAIN && n->parent) return;
    if (!strcmp(line->type, line->want) && !t) return;
    const Ty *want = api->want(api->ctx, e);
    if (score(Q_WANT, want != NULL, api, e) && !same_type(cx, want, line->want))
        wrong(Q_WANT, path, e, ty_str(cx, want), line->want);
}

static void report_refusals(const OneCx *cx, const char *path) {
    ++refused;
    for (uint32_t i = 0; i < cx->refusals.count && i < 3; ++i)
        printf("REFUSED %s:%u %s\n", path, cx->refusals.items[i].loc.line, cx->refusals.items[i].text);
}

/* Asked about Int first, the conformance lookup of the library runs into its own question and answers "not known" from
 * then on; asked about Double first it does not. To be taken out when dcl_conformance.c answers in any order. */
static void ask_double_first(OneCx *cx) {
    const Dcl *type = dcl_find_type(cx, "Swift", "Double"), *proto = dcl_find_type(cx, "Swift", "FloatingPoint");
    const DclConf *conf = NULL;
    if (type && proto) dcl_find_conformance(cx, type, proto, &conf);
}

static double checking, asking;         /* milliseconds */
static uint32_t lines;

static double now(void) {
    struct timespec t;
    clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &t);
    return (double)t.tv_sec * 1e3 + (double)t.tv_nsec / 1e6;
}

/* What the tree builder asks about each expression, for the time it takes. */
static void ask_everything(const TqApi *api) {
    const TqFile *f = api->ctx;
    for (uint32_t i = 0; i < f->nodes.count; ++i) {
        const AstExpr *e = f->nodes.items[i]->expr;
        api->type(api->ctx, e);
        api->want(api->ctx, e);
        if (e->kind == EXPR_CALL || is_operator(e)) api->call(api->ctx, e);
        if (e->kind == EXPR_IDENT || e->kind == EXPR_MEMBER) api->ref(api->ctx, e);
        if (e->kind == EXPR_CLOSURE) api->closure(api->ctx, e);
    }
}

/* `prelude` NULL: the library is that of the image. */
static void compare_program(const char *prelude, size_t prelude_len, const char *image, const char *table,
                            const char *list, char *const *paths, uint32_t count) {
    OneCx *cx = one_test_cx("M");
    OneModule *m = cx->module;
    OneOptions options = *cx->options;
    options.sdk_table_path = table;
    options.sdk_image_path = image;
    if (image) {
        options.target = "arm64-apple-macosx15.0";
        options.platform = 1;
        options.min_os = 15u << 16;
    }
    cx->options = m->options = &options;
    m->files = ONE_NEW_N(m->arena, OneFile, count);
    m->file_count = count;
    char **texts = ONE_NEW_N(m->arena, char *, count);
    size_t *lens = ONE_NEW_N(m->arena, size_t, count);
    const char *why = NULL;
    ++programs;
    if (prelude && !dcl_add_prelude(cx, prelude, prelude_len, &why)) { fprintf(stderr, "prelude: %s\n", why); exit(2); }
    if (!prelude && !dcl_open_images(cx)) { report_refusals(cx, image); exit(2); }
    ask_double_first(cx);
    bool ok = true;
    for (uint32_t i = 0; i < count; ++i) {
        texts[i] = read_file(paths[i], &lens[i]);
        ParseResult result = {0};
        m->files[i].path = paths[i];
        m->files[i].source = parse_source_file(m->arena, texts[i], (uint32_t)lens[i], &result);
        if (!result.ok || !m->files[i].source) { printf("%s does not parse\n", paths[i]); ok = false; }
        else one_normal_forms(cx, m->files[i].source);
    }
    for (uint32_t i = 0; ok && i < count; ++i) { cx->file = i; dcl_add_names(cx, m->files[i].source, i); }
    for (uint32_t i = 0; ok && !prelude && i < count; ++i) { cx->file = i; ok = one_expand_decls(cx, m->files[i].source, i); }
    for (uint32_t i = 0; ok && i < count; ++i) { cx->file = i; dcl_add_members(cx, m->files[i].source, i); }
    size_t len = 0;
    char *stock = read_file(list, &len);
    for (uint32_t i = 0; ok && i < count; ++i) {
        cx->file = i;
        cx->source = m->files[i].source;
        cx->checks = NULL;
        cx->refusals.count = 0;
        current = paths[i];
        double start = now();
        const TqApi *api = tq_check_file(cx);
        checking += now() - start;
        if (cx->refusals.count) report_refusals(cx, paths[i]);
        if (!api) continue;
        const TqFile *f = api->ctx;
        start = now();
        ask_everything(api);
        asking += now() - start;
        for (size_t k = 0; k < lens[i]; ++k) lines += texts[i][k] == '\n';
        long *starts = calloc(f->nodes.count + 1, sizeof(*starts));
        if (!starts) exit(2);
        for (uint32_t k = 0; k < f->nodes.count; ++k) starts[k] = start_of(f->nodes.items[k]->expr, texts[i], lens[i]);
        char *copy = strdup(stock);
        Lines l = lines_of(copy, paths[i]);
        if (l.count) qsort(l.items, l.count, sizeof(Line), by_place);
        for (uint32_t k = 0; k < f->nodes.count; ++k) compare_node(cx, api, &l, k, starts, paths[i], texts[i], lens[i]);
        free(l.items);
        free(copy);
        free(starts);
    }
    free(stock);
    for (uint32_t i = 0; i < count; ++i) free(texts[i]);
    if (image) dcl_close_images(m);
    one_test_cx_free(cx);
}

static int by_count(const void *a, const void *b) {
    uint32_t one = ((const Reason *)a)->count, other = ((const Reason *)b)->count;
    return (one < other) - (one > other);
}

static bool is_image(const char *text, size_t len) { return len > 7 && !memcmp(text + 1, "SDKIMG", 6); }

int main(int argc, char **argv) {
    if (argc < 5) { fprintf(stderr, "usage: see the top of compare.c\n"); return 2; }
    size_t len = 0;
    char *prelude = read_file(argv[1], &len);
    const char *image = is_image(prelude, len) ? argv[1] : NULL;
    if (image) { free(prelude); prelude = NULL; }
    const char *table = strcmp(argv[2], "-") ? argv[2] : NULL;
    int at = 3;
    if (!strcmp(argv[at], "-v")) { verbose = true; ++at; }
    while (at + 1 < argc) {
        int end = at;
        while (end < argc && strcmp(argv[end], "--")) ++end;
        compare_program(prelude, len, image, table, argv[at], &argv[at + 1], (uint32_t)(end - at - 1));
        at = end + 1;
    }
    free(prelude);
    uint32_t bad = 0;
    for (uint32_t q = 0; q < Q_COUNT; ++q) {
        printf("%-8s %6u compared %6u known (%3u%%) %4u wrong\n", question_names[q], totals[q].compared,
               totals[q].known,
               totals[q].compared ? 100 * totals[q].known / totals[q].compared : 0, totals[q].wrong);
        bad += totals[q].wrong;
    }
    qsort(reasons, reason_count, sizeof(*reasons), by_count);
    for (uint32_t i = 0; i < reason_count; ++i) {
        if (i < 60) printf("%6u %s\n", reasons[i].count, reasons[i].text);
        free((char *)(uintptr_t)reasons[i].text);
    }
    fprintf(stderr, "%u lines: %.1f ms checking, %.1f ms for all answers\n", lines, checking, asking);
    printf("%u programs, %u files refused, %u expressions without a counterpart\n", programs, refused, unmatched);
    return bad ? 1 : 0;
}
