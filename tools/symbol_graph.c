/* Swift symbol graphs and import graphs share a streaming JSON writer.
 * Neither operation reads files or invokes a toolchain. */
#include "symbol_graph.h"
#include "lexer.h"
#include "parser.h"
#include "swift_mangle.h"

#include <ctype.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    char *data;
    size_t len, cap;
    SwiftGraphDiagnostic *diag;
    size_t unit;
    SrcLoc loc;
    bool failed;
    const SwiftGraphUnit *units;
    size_t unit_count;
    const char **module_index;
    size_t module_index_cap;
} Json;

typedef struct GraphSymbol {
    const AstDecl *decl;
    const struct GraphSymbol *parent;
    StrView name;
    uint32_t index;
    const char *usr;
    const AstDecl *extension;
} GraphSymbol;

static bool fail(Json *j, const char *fmt, ...) {
    if (j->diag && !j->failed) {
        va_list args;
        va_start(args, fmt);
        vsnprintf(j->diag->message, sizeof(j->diag->message), fmt, args);
        va_end(args);
        j->diag->unit_index = j->unit;
        j->diag->loc = j->loc;
    }
    j->failed = true;
    return false;
}

static bool reserve(Json *j, void **ptr, size_t *cap, size_t min, size_t item_size) {
    if (j->failed) return false;
    if (min <= *cap) return true;
    size_t n = *cap ? *cap : 16;
    while (n < min && n <= SIZE_MAX / 2) n *= 2;
    if (n < min || !item_size || n > SIZE_MAX / item_size)
        return fail(j, "graph exceeds addressable memory");
    void *p = realloc(*ptr, n * item_size);
    if (!p) return fail(j, "cannot allocate graph buffer");
    *ptr = p;
    *cap = n;
    return true;
}

static void bytes(Json *j, const char *s, size_t n) {
    if (!n || j->failed) return;
    if (!s || n >= SIZE_MAX - j->len) { fail(j, "invalid graph string length"); return; }
    void *ptr = j->data;
    if (!reserve(j, &ptr, &j->cap, j->len + n + 1, 1)) return;
    j->data = ptr;
    memcpy(j->data + j->len, s, n);
    j->len += n;
    j->data[j->len] = 0;
}

static void put(Json *j, const char *s) { bytes(j, s, strlen(s)); }

static void number(Json *j, size_t n) {
    char buf[3 * sizeof(size_t) + 1];
    int written = snprintf(buf, sizeof(buf), "%zu", n);
    if (written > 0) bytes(j, buf, (size_t)written);
}

static void escape_json(Json *j, StrView v) {
    const char hex[] = "0123456789abcdef";
    uint32_t from = 0;
    for (uint32_t i = 0; i < v.len && !j->failed; ++i) {
        unsigned char c = (unsigned char)v.ptr[i];
        if (c != '"' && c != '\\' && c >= 32) continue;
        bytes(j, v.ptr + from, i - from);
        if (c >= 32) {
            put(j, "\\");
            bytes(j, v.ptr + i, 1);
        } else {
            char esc[6] = {'\\', 'u', '0', '0', hex[c >> 4], hex[c & 15]};
            bytes(j, esc, sizeof(esc));
        }
        from = i + 1;
    }
    if (from < v.len) bytes(j, v.ptr + from, v.len - from);
}

static void quoted(Json *j, StrView v) {
    put(j, "\"");
    escape_json(j, v);
    put(j, "\"");
}

static void quote(Json *j, const char *s) { quoted(j, sv_from_cstr(s)); }

static bool begin_json(Json *j, const SwiftGraphUnit *units, size_t count,
                       const SwiftGraphOptions *options, char **out_json,
                       size_t *out_len, SwiftGraphDiagnostic *diagnostic) {
    *j = (Json){.diag = diagnostic, .units = units, .unit_count = count};
    if (diagnostic) memset(diagnostic, 0, sizeof(*diagnostic));
    if (out_len) *out_len = 0;
    if (!out_json) return fail(j, "missing graph output");
    *out_json = NULL;
    if (!options || !options->module_name || !*options->module_name)
        return fail(j, "missing graph module name");
    if (!units || !count || count > SIZE_MAX / sizeof(*units))
        return fail(j, "missing source files");
    if ((options->define_count && !options->defines) ||
        (options->available_module_count && !options->available_modules))
        return fail(j, "missing build configuration");
    for (size_t i = 0; i < options->define_count; ++i)
        if (!options->defines[i]) return fail(j, "invalid build define");
    for (size_t i = 0; i < options->available_module_count; ++i)
        if (!options->available_modules[i]) return fail(j, "invalid module list");
    for (size_t i = 0; i < count; ++i) {
        j->unit = i;
        const SwiftGraphUnit *u = units + i;
        if (!u->source || u->length >= UINT32_MAX || memchr(u->source, 0, u->length) ||
            (u->module_name && !*u->module_name))
            return fail(j, "invalid source unit");
    }
    j->unit = 0;
    return true;
}

static bool finish_json(Json *j, char **out_json, size_t *out_len) {
    free(j->module_index);
    if (!j->len && !j->failed) fail(j, "empty graph");
    if (j->failed) {
        free(j->data);
        return false;
    }
    *out_json = j->data;
    if (out_len) *out_len = j->len;
    return true;
}

/* Dependency scanner. */

/* Condition evaluation is shared by import scanning and symbol selection. */
typedef struct {
    Lexer lex;
    Token tok;
} DepCursor;

static void dep_next(DepCursor *c) {
    c->tok = lexer_next(&c->lex);
    /* Interpolation expressions are never file-scope declarations. */
    while (c->lex.interp_depth && c->tok.kind != TOK_EOF)
        c->tok = lexer_next(&c->lex);
}

static StrView dep_text(const DepCursor *c) {
    StrView v = tok_text(&c->lex, c->tok);
    if (c->tok.kind == TOK_BACKTICK_IDENT && v.len >= 2)
        return sv_make(v.ptr + 1, v.len - 2);
    return v;
}

static bool dep_contains(const char *const *list, size_t count, StrView name) {
    for (size_t i = 0; i < count; ++i)
        if (sv_eq_cstr(name, list[i])) return true;
    return false;
}

static bool dep_version(StrView op, StrView version) {
    const unsigned current[] = {6, 4, 4};
    unsigned requested[3] = {0};
    size_t part = 0;
    bool digit = false;
    for (uint32_t i = 0; i < version.len; ++i) {
        char ch = version.ptr[i];
        if (ch >= '0' && ch <= '9') {
            if (requested[part] > 1000000) return false;
            requested[part] = requested[part] * 10 + (unsigned)(ch - '0');
            digit = true;
        } else if (ch == '.' && digit && part < 2) {
            ++part;
            digit = false;
        } else if (ch != ' ' && ch != '\t') return false;
    }
    if (!digit) return false;
    int cmp = 0;
    for (size_t i = 0; i < 3 && !cmp; ++i)
        cmp = (current[i] > requested[i]) - (current[i] < requested[i]);
    if (sv_eq_cstr(op, ">=")) return cmp >= 0;
    if (sv_eq_cstr(op, "<=")) return cmp <= 0;
    if (sv_eq_cstr(op, ">")) return cmp > 0;
    if (sv_eq_cstr(op, "<")) return cmp < 0;
    if (sv_eq_cstr(op, "==")) return cmp == 0;
    return sv_eq_cstr(op, "!=") && cmp != 0;
}

static const char *dep_os(const char *os) {
    /* Accept both graph target names and conditional compilation names. */
    if (!os || !strcmp(os, "macosx") || !strcmp(os, "macos") || !strcmp(os, "OSX"))
        return "macOS";
    if (!strcmp(os, "ios")) return "iOS";
    if (!strcmp(os, "tvos")) return "tvOS";
    if (!strcmp(os, "watchos")) return "watchOS";
    if (!strcmp(os, "xros") || !strcmp(os, "visionos")) return "visionOS";
    if (!strcmp(os, "linux")) return "Linux";
    if (!strcmp(os, "windows")) return "Windows";
    if (!strcmp(os, "android")) return "Android";
    if (!strcmp(os, "wasi")) return "WASI";
    return os;
}

/* The same lookup serves standalone graph conditions and the import scan.
 * Keys borrow module names. Keep at least half the slots empty for probing. */
static size_t dep_module_slot(const Json *j, StrView name) {
    size_t mask = j->module_index_cap - 1;
    size_t slot = sv_hash(name) & mask;
    while (j->module_index[slot] && !sv_eq_cstr(name, j->module_index[slot]))
        slot = (slot + 1) & mask;
    return slot;
}

static bool dep_index_modules(Json *j, const SwiftGraphOptions *o) {
    if (j->module_index) return true;
    if (o->available_module_count >= SIZE_MAX - j->unit_count)
        return fail(j, "too many modules");
    size_t total = j->unit_count + o->available_module_count + 1;
    size_t cap = 16;
    while (cap / 2 < total) {
        if (cap > SIZE_MAX / sizeof(*j->module_index) / 2)
            return fail(j, "module index exceeds addressable memory");
        cap *= 2;
    }
    j->module_index = calloc(cap, sizeof(*j->module_index));
    if (!j->module_index) return fail(j, "cannot allocate module index");
    j->module_index_cap = cap;
    for (size_t i = 0; i < total; ++i) {
        const char *name;
        if (i < j->unit_count) name = j->units[i].module_name;
        else if (i == j->unit_count) name = o->module_name;
        else name = o->available_modules[i - j->unit_count - 1];
        if (!name) name = o->module_name;
        j->module_index[dep_module_slot(j, sv_from_cstr(name))] = name;
    }
    return true;
}

static bool dep_can_import(Json *j, const SwiftGraphOptions *o, DepCursor *c) {
    uint32_t start = c->tok.start;
    StrView name = dep_text(c);
    dep_next(c);
    while (tok_is_op(c->tok, &c->lex, ".")) {
        dep_next(c);
        if (c->tok.kind != TOK_IDENT && c->tok.kind != TOK_BACKTICK_IDENT) return false;
        name = sv_make(c->lex.src + start, c->tok.start + c->tok.len - start);
        dep_next(c);
    }
    bool standard = sv_eq_cstr(name, "Swift") || sv_eq_cstr(name, "_Concurrency") ||
                    sv_eq_cstr(name, "_StringProcessing") || sv_eq_cstr(name, "SwiftOnoneSupport");
    if (!dep_index_modules(j, o)) return false;
    bool found = standard || sv_eq_cstr(name, "_SwiftConcurrencyShims") ||
                 j->module_index[dep_module_slot(j, name)] != NULL;
    if (c->tok.kind == TOK_COMMA) {
        dep_next(c);
        bool versioned = sv_eq_cstr(dep_text(c), "_version");
        dep_next(c);
        if (c->tok.kind != TOK_COLON) return false;
        dep_next(c);
        start = c->tok.start;
        while (c->tok.kind != TOK_RPAREN && c->tok.kind != TOK_EOF) dep_next(c);
        /* Only the standard libraries have known versions in a source scan. */
        if (standard && versioned)
            found = dep_version(sv_from_cstr(">="), sv_make(c->lex.src + start, c->tok.start - start));
    }
    if (c->tok.kind != TOK_RPAREN) return false;
    dep_next(c);
    return found;
}

static bool dep_predicate(Json *j, const SwiftGraphOptions *o, DepCursor *c, StrView fn) {
    dep_next(c); /* opening parenthesis */
    if (sv_eq_cstr(fn, "canImport")) return dep_can_import(j, o, c);
    StrView arg = dep_text(c);
    uint32_t start = c->tok.start + c->tok.len;
    unsigned depth = 1;
    while (c->tok.kind != TOK_EOF) {
        if (c->tok.kind == TOK_LPAREN) ++depth;
        if (c->tok.kind == TOK_RPAREN && --depth == 0) break;
        dep_next(c);
    }
    if (depth != 0 || c->tok.start < start) return false;
    StrView rest = sv_make(c->lex.src + start, c->tok.start - start);
    dep_next(c);
    if (sv_eq_cstr(fn, "swift") || sv_eq_cstr(fn, "compiler"))
        return dep_version(arg, rest);
    const char *arch = o->architecture ? o->architecture : "arm64";
    if (!strcmp(arch, "arm64e") || !strcmp(arch, "aarch64")) arch = "arm64";
    if (!strcmp(arch, "x86_64h")) arch = "x86_64";
    const char *os = dep_os(o->operating_system);
    if (sv_eq_cstr(fn, "os")) return sv_eq_cstr(arg, os) ||
                                   (sv_eq_cstr(arg, "OSX") && !strcmp(os, "macOS"));
    if (sv_eq_cstr(fn, "arch")) return sv_eq_cstr(arg, arch);
    if (sv_eq_cstr(fn, "targetEnvironment")) return sv_eq_cstr(arg, o->target_environment);
    if (sv_eq_cstr(fn, "_endian")) return sv_eq_cstr(arg, "little");
    if (sv_eq_cstr(fn, "_pointerBitWidth"))
        return sv_eq_cstr(arg, strstr(arch, "64") ? "_64" : "_32");
    if (sv_eq_cstr(fn, "_runtime")) {
        bool objc = !strcmp(os, "macOS") || !strcmp(os, "iOS") ||
                    !strcmp(os, "visionOS") || !strcmp(os, "watchOS") || !strcmp(os, "tvOS");
        return sv_eq_cstr(arg, objc ? "_ObjC" : "_Native");
    }
    return false;
}

static bool dep_expr(Json *j, const SwiftGraphOptions *o, DepCursor *c,
                     unsigned precedence, unsigned depth) {
    if (depth > 128) return fail(j, "conditional expression nested too deeply");
    bool invert = false, value;
    while (tok_is_op(c->tok, &c->lex, "!")) {
        invert = !invert;
        dep_next(c);
    }
    if (c->tok.kind == TOK_LPAREN) {
        dep_next(c);
        value = dep_expr(j, o, c, 1, depth + 1);
        if (c->tok.kind != TOK_RPAREN) return false;
        dep_next(c);
    } else if (c->tok.kind == TOK_IDENT || c->tok.kind == TOK_BACKTICK_IDENT) {
        StrView name = dep_text(c);
        dep_next(c);
        if (c->tok.kind == TOK_LPAREN) value = dep_predicate(j, o, c, name);
        else value = sv_eq_cstr(name, "true") ||
                     (!sv_eq_cstr(name, "false") && dep_contains(o->defines, o->define_count, name));
    } else return false;
    value ^= invert;
    while (!j->failed) {
        unsigned level = tok_is_op(c->tok, &c->lex, "&&") ? 2 :
                         tok_is_op(c->tok, &c->lex, "||") ? 1 : 0;
        if (level < precedence) break;
        dep_next(c);
        /* Consume the right side even when the left determines the value. */
        bool rhs = dep_expr(j, o, c, level + 1, depth + 1);
        value = level == 2 ? (value && rhs) : (value || rhs);
    }
    return value;
}

static bool dep_condition(Json *j, const SwiftGraphOptions *options, StrView expression) {
    DepCursor c;
    lexer_init(&c.lex, expression.ptr, expression.len);
    dep_next(&c);
    return dep_expr(j, options, &c, 1, 0) && c.tok.kind == TOK_EOF;
}

typedef struct {
    const char *name;
    StrView *imports;
    size_t count, cap;
    size_t first, last;  /* One-based source indices, zero for an empty list. */
} DepModule;

typedef struct {
    StrView expression;
    size_t first;       /* Entry for the matching #if in this branch chain. */
    uint32_t scope;
    bool taken, active;
} DepBranch;

typedef struct {
    DepBranch *branches;
    size_t count, cap;
    uint32_t scope;
} DepScopes;

static bool dep_directive(Json *j, const SwiftGraphOptions *o, DepCursor *c, DepScopes *s) {
    TokKind kind = c->tok.kind;
    dep_next(c);
    size_t first = s->count;
    bool taken = false;
    if (kind != TOK_HASH_IF) {
        if (!s->count) return fail(j, "unmatched conditional compilation directive");
        const DepBranch *last = &s->branches[s->count - 1];
        first = last->first;
        s->scope = last->scope;
        if (kind == TOK_HASH_ENDIF) {
            s->count = first;
            return true;
        }
        if (!last->expression.len) return fail(j, "unexpected branch after #else");
        taken = last->taken;
    }
    StrView expr = sv_empty();
    if (kind != TOK_HASH_ELSE) {
        uint32_t start = c->tok.start, end = start;
        while (c->tok.kind != TOK_EOF && !(c->tok.flags & TOK_FLAG_AT_BOL)) {
            end = c->tok.start + c->tok.len;
            dep_next(c);
        }
        if (end == start) return fail(j, "missing conditional compilation expression");
        expr = sv_make(c->lex.src + start, end - start);
    }
    bool selected = !o->evaluate_conditionals ||
                    (!taken && (!expr.len || dep_condition(j, o, expr)));
    bool parent = !first || s->branches[first - 1].active;
    void *p = s->branches;
    if (!reserve(j, &p, &s->cap, s->count + 1, sizeof(DepBranch))) return false;
    s->branches = p;
    s->branches[s->count++] = (DepBranch){expr, first, s->scope, taken || selected, parent && selected};
    return true;
}

/* A later branch excludes every earlier sibling, including across #elseif. */
static void dep_write_guard(Json *j, const DepScopes *s) {
    if (s->count < 2) {
        quoted(j, s->count ? s->branches[0].expression : sv_empty());
        return;
    }
    Json text = {0};
    for (size_t i = 0; i < s->count && !text.failed; ++i) {
        const DepBranch *b = &s->branches[i];
        if (!b->expression.len) continue;
        if (text.len) put(&text, " && ");
        if (i + 1 < s->count && b->first == s->branches[i + 1].first) put(&text, "!");
        put(&text, "(");
        bytes(&text, b->expression.ptr, b->expression.len);
        put(&text, ")");
    }
    if (text.failed || text.len >= UINT32_MAX) fail(j, "cannot format import condition");
    else quote(j, text.data);
    free(text.data);
}

static bool dep_add(Json *j, DepModule *m, StrView name) {
    for (size_t i = 0; i < m->count; ++i)
        if (sv_eq(m->imports[i], name)) return true;
    void *p = m->imports;
    if (!reserve(j, &p, &m->cap, m->count + 1, sizeof(StrView))) return false;
    m->imports = p;
    m->imports[m->count++] = name;
    return true;
}

static bool dep_access(KwKind kw) {
    return kw == KW_PUBLIC || kw == KW_INTERNAL || kw == KW_PACKAGE ||
           kw == KW_PRIVATE || kw == KW_FILEPRIVATE;
}

static bool dep_import(Json *j, DepModule *m, DepCursor *c, const DepScopes *s,
                       bool *has_records) {
    bool testable = false, exported = false, implementation = false;
    StrView access = sv_empty();
    while (c->tok.kind == TOK_ATTR || dep_access(c->tok.kw)) {
        if (c->tok.kind != TOK_ATTR) {
            access = dep_text(c);
            dep_next(c);
            continue;
        }
        StrView name = dep_text(c);
        testable |= sv_eq_cstr(name, "@testable");
        exported |= sv_eq_cstr(name, "@_exported");
        implementation |= sv_eq_cstr(name, "@_implementationOnly");
        dep_next(c);
        if (c->tok.kind == TOK_LPAREN) {
            unsigned depth = 0;
            do {
                if (c->tok.kind == TOK_LPAREN) ++depth;
                if (c->tok.kind == TOK_RPAREN) --depth;
                dep_next(c);
            } while (depth && c->tok.kind != TOK_EOF);
        }
    }
    if (c->tok.kw != KW_IMPORT) return true;
    Token keyword = c->tok;
    dep_next(c);
    StrView kind = sv_from_cstr("module");
    switch (c->tok.kw) {
        case KW_TYPEALIAS: case KW_STRUCT: case KW_CLASS: case KW_ENUM:
        case KW_PROTOCOL: case KW_VAR: case KW_LET: case KW_FUNC:
            kind = dep_text(c);
            dep_next(c);
            break;
        default: break;
    }
    bool active = !s->count || s->branches[s->count - 1].active;
    j->loc = (SrcLoc){keyword.start, keyword.len, keyword.line, keyword.col};
    if ((c->tok.kind != TOK_IDENT && c->tok.kind != TOK_BACKTICK_IDENT) ||
        c->tok.kw == KW_IMPORT || !dep_text(c).len)
        return !active || fail(j, "expected module name after import");
    StrView imported = dep_text(c);
    uint32_t start = c->tok.start, end = start + c->tok.len;
    dep_next(c);
    while (tok_is_op(c->tok, &c->lex, ".")) {
        dep_next(c);
        if (c->tok.kind != TOK_IDENT && c->tok.kind != TOK_BACKTICK_IDENT &&
            c->tok.kind != TOK_OP) return !active || fail(j, "expected import path component");
        end = c->tok.start + c->tok.len;
        dep_next(c);
    }
    if (active && !dep_add(j, m, imported)) return false;
    if (*has_records) put(j, ",");
    *has_records = true;
    put(j, "{\"module\":"); quote(j, m->name);
    put(j, ",\"imported\":"); quoted(j, imported);
    put(j, ",\"path\":"); quote(j, j->units[j->unit].path);
    put(j, ",\"line\":"); number(j, keyword.line);
    put(j, ",\"kind\":"); quoted(j, kind);
    put(j, ",\"testable\":"); put(j, testable ? "true" : "false");
    put(j, ",\"exported\":"); put(j, exported ? "true" : "false");
    put(j, ",\"implementationOnly\":"); put(j, implementation ? "true" : "false");
    put(j, ",\"condition\":"); dep_write_guard(j, s);
    put(j, ",\"active\":"); put(j, active ? "true" : "false");
    put(j, ",\"accessLevel\":"); quoted(j, access.len ? access : sv_from_cstr("public"));
    put(j, ",\"explicitAccess\":"); put(j, access.len ? "true" : "false");
    put(j, ",\"importPath\":"); quoted(j, sv_make(c->lex.src + start, end - start));
    put(j, "}");
    return !j->failed;
}

static void dep_scan_unit(Json *j, const SwiftGraphOptions *o, DepModule *m, bool *has_records) {
    const SwiftGraphUnit *u = &j->units[j->unit];
    DepCursor c;
    lexer_init(&c.lex, u->source, (uint32_t)u->length);
    dep_next(&c);
    DepScopes s = {0};
    bool start = true;
    while (c.tok.kind != TOK_EOF && !j->failed) {
        Token t = c.tok;
        j->loc = (SrcLoc){t.start, t.len, t.line, t.col};
        if (t.kind == TOK_HASH_IF || t.kind == TOK_HASH_ELSEIF ||
            t.kind == TOK_HASH_ELSE || t.kind == TOK_HASH_ENDIF) {
            if (!dep_directive(j, o, &c, &s)) break;
            start = true;
            continue;
        }
        if (!s.scope && (start || (t.flags & TOK_FLAG_AT_BOL)) &&
            (t.kw == KW_IMPORT || t.kind == TOK_ATTR || dep_access(t.kw))) {
            if (!dep_import(j, m, &c, &s, has_records)) break;
            start = false;
            continue;
        }
        if (t.kind == TOK_LBRACE || t.kind == TOK_LPAREN || t.kind == TOK_LBRACKET) ++s.scope;
        if (s.scope && (t.kind == TOK_RBRACE || t.kind == TOK_RPAREN || t.kind == TOK_RBRACKET))
            --s.scope;
        start = t.kind == TOK_SEMI;
        dep_next(&c);
    }
    if (s.count || c.lex.unterminated_comment)
        j->loc = (SrcLoc){c.tok.start, c.tok.len, c.tok.line, c.tok.col};
    if (s.count) fail(j, "unterminated #if in source file");
    if (c.lex.unterminated_comment) fail(j, "unterminated comment in source file");
    free(s.branches);
}

static void dep_write_module(Json *j, const DepModule *m, const size_t *next) {
    put(j, "{\"swift\":"); quote(j, m->name);
    put(j, "},{\"modulePath\":");
    Json path = {0};
    put(&path, m->name);
    put(&path, ".swiftmodule");
    if (path.failed || path.len >= UINT32_MAX) fail(j, "cannot format module path");
    else quote(j, path.data);
    free(path.data);
    put(j, ",\"sourceFiles\":[");
    for (size_t n = m->first; n; n = next[n - 1]) {
        if (n != m->first) put(j, ",");
        quote(j, j->units[n - 1].path);
    }
    put(j, "],\"directDependencies\":[");
    for (size_t i = 0; i < m->count; ++i) {
        if (i) put(j, ",");
        put(j, "{\"swift\":"); quoted(j, m->imports[i]); put(j, "}");
    }
    put(j, "],\"details\":{\"swift\":{}}}");
}

bool swift_scan_dependencies(const SwiftGraphUnit *units, size_t count,
                             const SwiftGraphOptions *options, char **out_json,
                             size_t *out_len, SwiftGraphDiagnostic *diagnostic) {
    Json j;
    if (!begin_json(&j, units, count, options, out_json, out_len, diagnostic)) return false;
    if (!dep_index_modules(&j, options)) return finish_json(&j, out_json, out_len);
    DepModule *modules = calloc(count + 1, sizeof(*modules));
    DepModule **by_slot = calloc(j.module_index_cap, sizeof(*by_slot));
    size_t *next = calloc(count, sizeof(*next));
    if (!modules || !by_slot || !next) {
        free(next);
        free(by_slot);
        free(modules);
        fail(&j, "cannot allocate dependency modules");
        return finish_json(&j, out_json, out_len);
    }
    size_t module_count = 1;
    modules[0].name = options->module_name;
    by_slot[dep_module_slot(&j, sv_from_cstr(options->module_name))] = modules;
    put(&j, "{\"mainModuleName\":"); quote(&j, modules[0].name);
    put(&j, ",\"dependencies\":[");
    bool has_records = false;
    for (size_t i = 0; i < count && !j.failed; ++i) {
        const char *name = units[i].module_name ? units[i].module_name : modules[0].name;
        size_t slot = dep_module_slot(&j, sv_from_cstr(name));
        DepModule *m = by_slot[slot];
        if (!m) {
            by_slot[slot] = m = &modules[module_count++];
            m->name = name;
        }
        if (m->last) next[m->last - 1] = i + 1;
        else m->first = i + 1;
        m->last = i + 1;
        j.unit = i;
        dep_scan_unit(&j, options, m, &has_records);
    }
    put(&j, "],\"imports\":[");
    for (size_t i = 0; i < modules[0].count && !j.failed; ++i) {
        if (i) put(&j, ",");
        quoted(&j, modules[0].imports[i]);
    }
    put(&j, "],\"modules\":[");
    for (size_t i = 0; i < module_count; ++i) {
        if (i) put(&j, ",");
        if (!j.failed) dep_write_module(&j, &modules[i], next);
        free(modules[i].imports);
    }
    put(&j, "]}");
    free(next);
    free(by_slot);
    free(modules);
    return finish_json(&j, out_json, out_len);
}

/* End dependency scanner. */

/* Symbol identifiers. */

/* The Swift USR uses the declaration mangling, including substitutions,
 * with its own prefix and suffixes for cases and protocol requirements.
 * Keep one mangling context across the owner, labels and signature. */
typedef struct {
    SmCtx c;
    Arena arena;
    Json *json;
    const AstDecl *owner;
    SmType self;
    AstGenericClause outer, inner, alias;
    const SmType *const *alias_args;
    AstWhereClause extension_where, function_where;
    int depth;
    unsigned nesting;
} Usc;

static const char *usc_string(Usc *u, StrView name) {
    char *s = arena_copy_bytes(&u->arena, name.ptr, name.len);
    if (!s) fail(u->json, "out of memory copying symbol name");
    return s ? s : "";
}

static void usc_ident(Usc *u, StrView name) {
    const char *s = usc_string(u, name);
    char key[SM_TSUB_KEY_CAP];
    int len = snprintf(key, sizeof(key), "I:%s", s);
    bool fits = len > 0 && (size_t)len < sizeof(key);
    int i = fits ? sm_tsub_find(&u->c.subs, key) : -1;
    if (i >= 0) sm_ctx_sub(&u->c, i);
    else {
        sm_ctx_ident(&u->c, s);
        if (fits) sm_tsub_add(&u->c.subs, key);
    }
}

static char usc_kind(const AstDecl *d) {
    if (!d) return 'V';
    switch (d->kind) {
    case DECL_ACTOR: case DECL_CLASS: return 'C';
    case DECL_PROTOCOL: return 'P';
    case DECL_ENUM: return 'O';
    default: return 'V';
    }
}

static const AstDecl *usc_lookup(AstDecl *const *decls, uint32_t n, StrView name) {
    for (uint32_t i = 0; i < n; ++i) {
        const AstDecl *d = decls[i];
        if (!d) continue;
        if (d->kind >= DECL_STRUCT && d->kind <= DECL_PROTOCOL &&
            sv_eq(d->as.type_decl.name.name, name)) return d;
        if ((d->kind == DECL_TYPEALIAS || d->kind == DECL_ASSOCIATEDTYPE) &&
            sv_eq(d->as.alias_decl.name.name, name)) return d;
        if (d->kind == DECL_IF_CONFIG) {
            for (uint32_t k = 0; k < d->as.if_config.clause_count; ++k) {
                const AstIfConfigClause *cl = &d->as.if_config.clauses[k];
                const AstDecl *found = usc_lookup(cl->decls, cl->decl_count, name);
                if (found) return found;
            }
        }
    }
    return NULL;
}

static const AstDecl *usc_global(Usc *u, StrView name) {
    for (size_t i = 0; i < u->json->unit_count; ++i) {
        const SwiftGraphUnit *unit = &u->json->units[i];
        const SourceFile *f = unit->file;
        if (!f || (unit->module_name && strcmp(unit->module_name, u->c.cur_mod))) continue;
        const AstDecl *d = usc_lookup(f->decls, f->decl_count, name);
        if (d) return d;
    }
    return NULL;
}

static SmType *usc_new(Usc *u, SmTypeKind kind) {
    SmType *t = ARENA_ALLOC(&u->arena, SmType);
    if (t) t->kind = kind;
    else fail(u->json, "out of memory building symbol type");
    return t;
}

static SmType *usc_param(Usc *u, int depth, int index) {
    SmType *t = usc_new(u, SM_TY_GENERIC_PARAM);
    if (t) { t->gp_depth = depth; t->gp_index = index; }
    return t;
}

static SmType *usc_generic(Usc *u, StrView name) {
    for (uint32_t i = 0; i < u->inner.param_count; ++i)
        if (sv_eq(name, u->inner.params[i].name.name)) return usc_param(u, u->depth, (int)i);
    for (uint32_t i = 0; i < u->outer.param_count; ++i)
        if (sv_eq(name, u->outer.params[i].name.name)) return usc_param(u, 0, (int)i);
    return NULL;
}

static SmType *usc_type(Usc *u, const AstType *a, bool parameter);

static const SmType **usc_list(Usc *u, AstType *const *types, uint32_t n, bool parameters) {
    if (!n) return NULL;
    const SmType **list = ARENA_ALLOC_N(&u->arena, const SmType *, n);
    if (!list) {
        fail(u->json, "out of memory building symbol type list");
        return NULL;
    }
    for (uint32_t i = 0; i < n; ++i) list[i] = usc_type(u, types[i], parameters);
    return list;
}

static bool usc_same_name(const AstType *a, const AstType *b) {
    if (!a || !b) return a == b;
    return a->kind == TYPE_NAMED && b->kind == TYPE_NAMED &&
           sv_eq(a->as.named.name.name, b->as.named.name.name) &&
           usc_same_name(a->as.named.base, b->as.named.base);
}

static const AstType *usc_concrete(const AstType *a, AstWhereClause where_clause) {
    for (uint32_t i = 0; i < where_clause.req_count; ++i) {
        const AstGenericReq *r = &where_clause.reqs[i];
        if (r->kind == REQ_SAME_TYPE && usc_same_name(a, r->lhs)) return r->rhs;
    }
    return NULL;
}

static SmType *usc_named(Usc *u, const AstType *a, bool parameter) {
    const AstType *concrete = usc_concrete(a, u->function_where);
    if (!concrete) concrete = usc_concrete(a, u->extension_where);
    if (concrete) return usc_type(u, concrete, parameter);
    StrView name = a->as.named.name.name;
    const AstType *base = a->as.named.base;
    uint32_t n = a->as.named.generic_arg_count;
    AstType **args = a->as.named.generic_args;
    if (!base) {
        for (uint32_t i = 0; i < u->alias.param_count; ++i) {
            if (!sv_eq(name, u->alias.params[i].name.name)) continue;
            if (!u->alias_args || !u->alias_args[i]) return NULL;
            SmType *resolved = usc_new(u, u->alias_args[i]->kind);
            if (resolved) *resolved = *u->alias_args[i];
            return resolved;
        }
        SmType *g = usc_generic(u, name);
        if (g) return g;
    }
    const char *module = u->c.cur_mod;
    if (base && base->kind == TYPE_NAMED && !base->as.named.base &&
        (sv_eq_cstr(base->as.named.name.name, "Swift") ||
         sv_eq_cstr(base->as.named.name.name, module))) {
        module = usc_string(u, base->as.named.name.name);
        base = NULL;
    }
    if (!base) {
        static const struct { const char *name; SmTypeKind kind; } builtins[] = {
            {"Int", SM_TY_INT}, {"UInt", SM_TY_UINT}, {"Bool", SM_TY_BOOL},
            {"String", SM_TY_STRING}, {"Float", SM_TY_FLOAT}, {"Double", SM_TY_DOUBLE},
            {"Void", SM_TY_VOID}, {"Any", SM_TY_ANY}, {"AnyObject", SM_TY_ANYOBJECT},
            {"Array", SM_TY_ARRAY}, {"Set", SM_TY_SET}, {"Dictionary", SM_TY_DICT},
            {"Optional", SM_TY_OPTIONAL}, {"UnsafePointer", SM_TY_PTR},
            {"UnsafeMutablePointer", SM_TY_MUT_PTR}, {"UnsafeRawPointer", SM_TY_RAW_PTR},
            {"UnsafeMutableRawPointer", SM_TY_MUT_RAW_PTR}
        };
        for (size_t i = 0; i < sizeof(builtins) / sizeof(*builtins); ++i) {
            if (!sv_eq_cstr(name, builtins[i].name)) continue;
            SmType *t = usc_new(u, builtins[i].kind);
            if (t && n) t->inner = usc_type(u, args[0], false);
            if (t && n > 1) t->val = usc_type(u, args[1], false);
            return t;
        }
    }

    SmType *outer = base ? usc_type(u, base, false) : NULL;
    const AstDecl *d = NULL;
    if (!base && u->owner) {
        if (sv_eq(name, u->owner->as.type_decl.name.name)) {
            if (!n) return &u->self;
            d = u->owner;
        } else {
            d = usc_lookup(u->owner->as.type_decl.members,
                           u->owner->as.type_decl.member_count, name);
            if (d) outer = &u->self;
        }
    }
    if (!base && !d) {
        for (int i = u->self.npath - 2; i >= 0; --i) {
            if (!sv_eq_cstr(name, u->self.path[i].name)) continue;
            SmType *scope = usc_new(u, SM_TY_NOMINAL);
            if (scope) {
                scope->path = u->self.path;
                scope->npath = i + 1;
                scope->module = u->c.cur_mod;
            }
            return scope;
        }
        d = usc_global(u, name);
    }
    const AstDecl *scope = NULL;
    if (base && outer && outer->kind == SM_TY_NOMINAL) {
        for (int i = 0; i < outer->npath; ++i) {
            StrView part = sv_from_cstr(outer->path[i].name);
            scope = i == 0 ? usc_global(u, part) :
                usc_lookup(scope->as.type_decl.members, scope->as.type_decl.member_count, part);
            if (!scope || scope->kind < DECL_STRUCT || scope->kind > DECL_PROTOCOL) break;
            if (i + 1 == outer->npath)
                d = usc_lookup(scope->as.type_decl.members, scope->as.type_decl.member_count, name);
        }
    }
    if (d && d->kind == DECL_TYPEALIAS && d->as.alias_decl.aliased_type) {
        /* Generic aliases disappear from the precise identifier. Resolve
         * arguments in the caller's scope before opening the alias body. */
        AstGenericClause saved = u->alias;
        const SmType *const *saved_args = u->alias_args;
        if (n && n == d->as.alias_decl.generics.param_count) {
            u->alias_args = usc_list(u, args, n, false);
            u->alias = d->as.alias_decl.generics;
        } else if (scope && outer && outer->ngen_args &&
                   (uint32_t)outer->ngen_args == scope->as.type_decl.generics.param_count) {
            u->alias = scope->as.type_decl.generics;
            u->alias_args = outer->gen_args;
        }
        SmType *resolved = usc_type(u, d->as.alias_decl.aliased_type, parameter);
        u->alias = saved;
        u->alias_args = saved_args;
        return resolved;
    }
    if ((d && d->kind == DECL_ASSOCIATEDTYPE) ||
        (outer && outer->kind == SM_TY_GENERIC_PARAM)) {
        SmType *t = usc_new(u, SM_TY_DEP_MEMBER);
        if (t) {
            t->dep_base = outer;
            t->dep_name = usc_string(u, name);
        }
        return t;
    }

    const char *s = usc_string(u, name);
    char kind = usc_kind(d);
    if (!d && !base) {
        if (sm_fixed_int_code(s) || sv_eq_cstr(name, "Result") || sv_eq_cstr(name, "Character") ||
            sv_eq_cstr(name, "Substring") || sv_eq_cstr(name, "Range") ||
            sv_eq_cstr(name, "ClosedRange") || sv_eq_cstr(name, "Duration")) module = "Swift";
        if (sv_eq_cstr(name, "Never") || sv_eq_cstr(name, "Result")) kind = 'O';
    }
    SmType *t = usc_new(u, SM_TY_NOMINAL);
    if (!t) return NULL;
    int count = outer && outer->kind == SM_TY_NOMINAL ? outer->npath : 0;
    SmNominalSeg *path = ARENA_ALLOC_N(&u->arena, SmNominalSeg, count + 1);
    if (!path) {
        fail(u->json, "out of memory building symbol path");
        return NULL;
    }
    if (count) memcpy(path, outer->path, sizeof(*path) * (size_t)count);
    path[count] = (SmNominalSeg){s, kind};
    t->path = path;
    t->npath = count + 1;
    t->module = module;
    t->gen_args = usc_list(u, args, n, false);
    t->ngen_args = (int)n;
    return t;
}

static bool usc_attr(AstAttrList attrs, const char *name) {
    for (uint32_t i = 0; i < attrs.count; ++i) {
        StrView s = attrs.items[i].name;
        if (s.len && s.ptr[0] == '@') { ++s.ptr; --s.len; }
        if (sv_eq_cstr(s, name)) return true;
    }
    return false;
}

static const AstType *underlying(const AstType *t) {
    while (t && t->kind == TYPE_ATTRIBUTED) t = t->as.attributed.inner;
    return t;
}

/* Is the attribute anywhere in front of the type that `t` is around? */
static bool type_has_attr(const AstType *t, const char *name) {
    for (; t && t->kind == TYPE_ATTRIBUTED; t = t->as.attributed.inner) {
        if (usc_attr(t->as.attributed.attrs, name)) return true;
    }
    return false;
}

/* A tuple that is the only parameter, `((A, B)) -> C`, is not the two parameters of `(A, B) -> C`. */
static const SmType *usc_only_param(Usc *u, const SmType *only) {
    const SmType *t = only && only->kind == SM_TY_INOUT ? only->inner : only;
    if (!t || t->kind != SM_TY_TUPLE) return only;
    SmType *list = usc_new(u, SM_TY_TUPLE);
    SmTupleElem *item = ARENA_ALLOC(&u->arena, SmTupleElem);
    if (!list || !item) {
        fail(u->json, "out of memory building a parameter list");
        return NULL;
    }
    *item = (SmTupleElem){.type = only};
    list->tuple_elems = item;
    list->ntuple_elems = 1;
    return list;
}

/* What stands around a function type can only be written if it has a place in the identifier. */
static bool usc_func_words(Usc *u, const AstType *whole) {
    const char *lost = NULL;
    for (const AstType *t = whole; t && t->kind == TYPE_ATTRIBUTED; t = t->as.attributed.inner) {
        for (uint32_t i = 0; i < t->as.attributed.attrs.count; ++i) {
            const AstAttrList one = {.items = &t->as.attributed.attrs.items[i], .count = 1};
            if (!usc_attr(one, "escaping") && !usc_attr(one, "Sendable") && !usc_attr(one, "MainActor") &&
                !usc_attr(one, "preconcurrency")) lost = "an attribute";
        }
        for (uint32_t i = 0; i < t->as.attributed.specifier_count; ++i)
            if (!sv_eq_cstr(t->as.attributed.specifiers[i], "inout")) lost = "a specifier";
    }
    /* In language mode 6 such a function is Sendable without saying so, in mode 5 it is not. */
    if (type_has_attr(whole, "MainActor") && !type_has_attr(whole, "Sendable")) lost = "the isolation";
    const AstType *fn = underlying(whole);
    for (uint32_t i = 0; fn->kind == TYPE_FUNC && i <= fn->as.func.param_count; ++i) {
        const AstType *part = i < fn->as.func.param_count ? fn->as.func.params[i] : fn->as.func.ret_type;
        if (!part || part->kind != TYPE_ATTRIBUTED) continue;
        for (uint32_t k = 0; k < part->as.attributed.specifier_count; ++k)
            if (!sv_eq_cstr(part->as.attributed.specifiers[k], "inout")) lost = "a specifier of a parameter or result";
    }
    if (!lost) return true;
    fail(u->json, "%s of a function type is not supported", lost);
    return false;
}

/* `whole` is the function type with its attributes. */
static SmType *usc_closure(Usc *u, const AstType *whole, bool parameter) {
    SmType *t = usc_new(u, SM_TY_CLOSURE);
    if (!t) return NULL;
    const AstType *a = underlying(whole);
    uint32_t n = a->as.func.param_count;
    AstType **params = a->as.func.params;
    if (ast_func_type_is_variadic(a)) {
        fail(u->json, "a function type with a variadic parameter is not supported");
        return NULL;
    }
    if (!usc_func_words(u, whole)) return NULL;
    const SmType **list = usc_list(u, params, n, true);
    if (n == 1 && list) list[0] = usc_only_param(u, list[0]);
    t->fn_params = list;
    t->nfn_params = (int)n;
    t->fn_ret = usc_type(u, a->as.func.ret_type, false);
    t->fn_async = a->as.func.is_async;
    t->fn_throws = a->as.func.is_throws;
    if (a->as.func.throws_type) t->fn_error_ty = usc_type(u, a->as.func.throws_type, false);
    t->fn_escaping = !parameter || type_has_attr(whole, "escaping");
    t->fn_sendable = type_has_attr(whole, "Sendable");
    t->fn_main_actor = type_has_attr(whole, "MainActor");
    return t;
}

/* `@Sendable F` with a function type F. */
static SmType *usc_around_alias(Usc *u, const AstType *whole, SmType *t) {
    if (!t || t->kind != SM_TY_CLOSURE) return t;
    if (!usc_func_words(u, whole)) return NULL;
    SmType *with = usc_new(u, SM_TY_CLOSURE);
    if (!with) return NULL;
    *with = *t;
    with->fn_sendable |= type_has_attr(whole, "Sendable");
    with->fn_main_actor |= type_has_attr(whole, "MainActor");
    return with;
}

static SmType *usc_convert(Usc *u, const AstType *a, bool parameter) {
    if (!a) return usc_new(u, SM_TY_VOID);
    SmType *t;
    switch (a->kind) {
    case TYPE_SELF: return &u->self;
    case TYPE_NAMED: return usc_named(u, a, parameter);
    case TYPE_ANY: return usc_new(u, SM_TY_ANY);
    case TYPE_OPAQUE: return usc_new(u, SM_TY_OPAQUE);
    case TYPE_FUNC: return usc_closure(u, a, parameter);
    case TYPE_ATTRIBUTED:
        if (!sv_eq_cstr(a->as.attributed.specifier, "inout") && underlying(a) && underlying(a)->kind == TYPE_FUNC)
            return usc_closure(u, a, parameter);
        if (!sv_eq_cstr(a->as.attributed.specifier, "inout")) {
            t = usc_type(u, a->as.attributed.inner, parameter && !usc_attr(a->as.attributed.attrs, "escaping"));
            return usc_around_alias(u, a, t);
        }
        t = usc_new(u, SM_TY_INOUT);
        if (t && underlying(a) && underlying(a)->kind == TYPE_FUNC) t->inner = usc_closure(u, a, false);
        else if (t) t->inner = usc_around_alias(u, a, usc_type(u, a->as.attributed.inner, false));
        return t;
    case TYPE_ARRAY: case TYPE_OPTIONAL: case TYPE_IUO:
        t = usc_new(u, a->kind == TYPE_ARRAY ? SM_TY_ARRAY : SM_TY_OPTIONAL);
        if (t) t->inner = usc_type(u, a->as.unary.inner, false);
        return t;
    case TYPE_METATYPE:
        t = usc_new(u, SM_TY_METATYPE);
        if (t) t->inner = usc_type(u, a->as.metatype.base, false);
        return t;
    case TYPE_DICT:
        t = usc_new(u, SM_TY_DICT);
        if (t) {
            t->inner = usc_type(u, a->as.dict.key, false);
            t->val = usc_type(u, a->as.dict.value, false);
        }
        return t;
    case TYPE_TUPLE: {
        uint32_t n = a->as.tuple.elem_count;
        if (!n) return usc_new(u, SM_TY_VOID);
        if (n == 1) return usc_type(u, a->as.tuple.elems[0].type, parameter);
        t = usc_new(u, SM_TY_TUPLE);
        SmTupleElem *items = ARENA_ALLOC_N(&u->arena, SmTupleElem, n);
        if (!items || !t) {
            fail(u->json, "out of memory building tuple signature");
            return NULL;
        }
        t->tuple_elems = items;
        t->ntuple_elems = (int)n;
        for (uint32_t i = 0; i < n; ++i) {
            const AstTupleTypeElem *e = &a->as.tuple.elems[i];
            if (e->label.len && !sv_eq_cstr(e->label, "_")) items[i].label = usc_string(u, e->label);
            items[i].type = usc_type(u, e->type, false);
        }
        return t;
    }
    case TYPE_EXISTENTIAL:
        if (a->as.unary.inner && a->as.unary.inner->kind == TYPE_COMPOSITION)
            return usc_type(u, a->as.unary.inner, false);
        t = usc_new(u, SM_TY_EXISTENTIAL);
        if (t) {
            t->nprotos = 1;
            t->protos = usc_list(u, &a->as.unary.inner, 1, false);
        }
        return t;
    case TYPE_COMPOSITION:
        t = usc_new(u, SM_TY_EXISTENTIAL);
        if (t) {
            t->nprotos = (int)a->as.comp.type_count;
            t->protos = usc_list(u, a->as.comp.types, a->as.comp.type_count, false);
        }
        return t;
    default: return usc_new(u, SM_TY_ANY);
    }
}

static SmType *usc_type(Usc *u, const AstType *a, bool parameter) {
    if (u->json->failed) return NULL;
    if (u->nesting >= 128) {
        fail(u->json, "cyclic or excessively nested type in symbol signature");
        return NULL;
    }
    ++u->nesting;
    SmType *t = usc_convert(u, a, parameter);
    --u->nesting;
    return t;
}

static void usc_index(SmCtx *c, int index) {
    if (c->ok) c->ok = sm_emit_index(c->buf, c->cap, &c->pos, index);
}

static void usc_ref(SmCtx *c, const SmType *param) {
    if (!param || (!param->gp_depth && !param->gp_index)) sm_ctx_ch(c, 'z');
    else if (!param->gp_depth) usc_index(c, param->gp_index - 1);
    else {
        sm_ctx_ch(c, 'd');
        usc_index(c, param->gp_depth - 1);
        usc_index(c, param->gp_index);
    }
}

static const struct { const char *name, *usr; } protocol_usrs[] = {
    {"Sequence", "s:ST"},
    {"Collection", "s:Sl"},
    {"IteratorProtocol", "s:St"},
    {"BidirectionalCollection", "s:SK"},
    {"RandomAccessCollection", "s:Sk"},
    {"MutableCollection", "s:SM"},
    {"RangeReplaceableCollection", "s:Sm"},
    {"BinaryInteger", "s:Sz"},
    {"Numeric", "s:Sj"},
    {"Strideable", "s:Sx"},
    {"BinaryFloatingPoint", "s:SB"},
    {"FloatingPoint", "s:SF"},
    {"StringProtocol", "s:Sy"},
    {"RawRepresentable", "s:SY"},
    {"SignedInteger", "s:SZ"},
    {"UnsignedInteger", "s:SU"},
    {"AsyncSequence", "s:Sci"},
    {"AsyncIteratorProtocol", "s:ScI"},
};

static void usc_protocol(Usc *u, const char *s) {
    const char *abbr = sm_std_proto_abbrev("Swift", s);
    if (abbr) { sm_ctx_raw(&u->c, abbr); return; }
    for (size_t i = 0; i < sizeof(protocol_usrs) / sizeof(*protocol_usrs); ++i)
        if (!strcmp(s, protocol_usrs[i].name)) {
            sm_ctx_raw(&u->c, protocol_usrs[i].usr + 2);
            return;
        }
    static const char *const standard[] = {
        "Error", "Sendable", "Identifiable", "CaseIterable", "AdditiveArithmetic",
        "FixedWidthInteger", "SignedNumeric", "CustomStringConvertible",
        "CustomDebugStringConvertible", "LosslessStringConvertible"
    };
    const char *module = u->c.cur_mod;
    for (size_t i = 0; i < sizeof(standard) / sizeof(*standard); ++i)
        if (!strcmp(standard[i], s)) module = "Swift";
    if (!strncmp(s, "ExpressibleBy", 13)) module = "Swift";
    sm_ctx_module(&u->c, module);
    usc_ident(u, sv_from_cstr(s));
}

static void usc_emit(Usc *u, const SmType *t) {
    SmCtx *c = &u->c;
    if (!t || !c->ok || u->json->failed) return;
    if (t->kind == SM_TY_DEP_MEMBER) {
        char key[SM_TSUB_KEY_CAP] = {0};
        size_t pos = 0;
        sm_type_key(t, key, sizeof(key), &pos);
        int sub = sm_tsub_find(&c->subs, key);
        if (sub >= 0) { sm_ctx_sub(c, sub); return; }
        usc_ident(u, sv_from_cstr(t->dep_name));
        sm_ctx_ch(c, 'Q');
        if (t->dep_base && (t->dep_base->gp_index || t->dep_base->gp_depth))
            sm_ctx_ch(c, 'y');
        usc_ref(c, t->dep_base);
        sm_tsub_add(&c->subs, key);
    } else if (t->kind == SM_TY_NOMINAL && t->ngen_args) {
        char key[SM_TSUB_KEY_CAP] = {0};
        size_t pos = 0;
        sm_type_key(t, key, sizeof(key), &pos);
        int sub = sm_tsub_find(&c->subs, key);
        if (sub >= 0) { sm_ctx_sub(c, sub); return; }
        sm_ctx_emit_nominal_path(c, t->module, t->path, t->npath);
        sm_ctx_ch(c, 'y');
        for (int i = 0; i < t->ngen_args; ++i) usc_emit(u, t->gen_args[i]);
        sm_ctx_ch(c, 'G');
        sm_tsub_add(&c->subs, key);
    } else if (t->kind == SM_TY_EXISTENTIAL && t->nprotos) {
        for (int i = 0; i < t->nprotos; ++i) {
            const SmType *p = t->protos[i];
            if (p && p->npath == 1) usc_protocol(u, p->path[0].name);
            else usc_emit(u, p);
            if (!i) sm_ctx_ch(c, '_');
        }
        sm_ctx_ch(c, 'p');
    } else if (t->kind == SM_TY_TUPLE) {
        for (int i = 0; i < t->ntuple_elems; ++i) {
            usc_emit(u, t->tuple_elems[i].type);
            if (t->tuple_elems[i].label) usc_ident(u, sv_from_cstr(t->tuple_elems[i].label));
            if (!i) sm_ctx_ch(c, '_');
        }
        sm_ctx_ch(c, 't');
    } else if (t->npath == 1 && !strcmp(t->module, "Swift") &&
               !strcmp(t->path[0].name, "Character")) sm_ctx_std(c, 'J');
    else if (t->npath == 1 && !strcmp(t->module, "Swift") &&
             !strcmp(t->path[0].name, "Substring")) sm_ctx_std(c, 's');
    else if (t->npath == 1 && t->path[0].kind_ch == 'P') {
        usc_protocol(u, t->path[0].name);
        sm_ctx_raw(c, "_p");
    } else if (!sm_ctx_emit_type(c, t) && c->ok)
        fail(u->json, "invalid type in symbol signature");
}

static int usc_protocol_order(const void *left, const void *right) {
    const AstType *a = *(AstType *const *)left;
    const AstType *b = *(AstType *const *)right;
    if (a->kind != TYPE_NAMED || b->kind != TYPE_NAMED)
        return (int)a->kind - (int)b->kind;
    StrView x = a->as.named.name.name, y = b->as.named.name.name;
    int cmp = memcmp(x.ptr, y.ptr, x.len < y.len ? x.len : y.len);
    return cmp ? cmp : (x.len > y.len) - (x.len < y.len);
}

static void usc_requirement(Usc *u, const SmType *lhs, const AstType *rhs, bool same) {
    if (!lhs || !rhs || u->json->failed) return;
    if (rhs->kind == TYPE_COMPOSITION) {
        uint32_t count = rhs->as.comp.type_count;
        AstType **types = ARENA_ALLOC_N(&u->arena, AstType *, count);
        if (!types) { fail(u->json, "out of memory sorting generic constraints"); return; }
        if (count) memcpy(types, rhs->as.comp.types, count * sizeof(*types));
        qsort(types, count, sizeof(*types), usc_protocol_order);
        for (uint32_t i = 0; i < count; ++i) usc_requirement(u, lhs, types[i], same);
        return;
    }
    if (same) usc_emit(u, usc_type(u, rhs, false));
    else if (rhs->kind == TYPE_NAMED) {
        const char *s = usc_string(u, rhs->as.named.name.name);
        if (!strcmp(s, "Codable")) {
            sm_ctx_raw(&u->c, "SeR");
            usc_ref(&u->c, lhs);
            sm_ctx_raw(&u->c, "SE");
        } else usc_protocol(u, s);
    } else return;
    if (lhs->kind == SM_TY_DEP_MEMBER) {
        char key[SM_TSUB_KEY_CAP] = {0};
        size_t pos = 0;
        sm_type_key(lhs, key, sizeof(key), &pos);
        int sub = sm_tsub_find(&u->c.subs, key);
        if (sub >= 0 && !same) {
            sm_ctx_sub(&u->c, sub);
            sm_ctx_raw(&u->c, "RQ");
            return;
        }
        usc_ident(u, sv_from_cstr(lhs->dep_name));
        sm_ctx_raw(&u->c, same ? "Rt" : "Rp");
        sm_tsub_add(&u->c.subs, key);
        lhs = lhs->dep_base;
    } else sm_ctx_raw(&u->c, same ? "Rs" : "R");
    usc_ref(&u->c, lhs);
}

static void usc_signature(Usc *u, AstGenericClause params, AstWhereClause where_clause,
                          int depth, bool extension) {
    SmCtx *c = &u->c;
    uint32_t n = params.param_count;
    if (!n && !where_clause.req_count) return;
    /* Canonical order interleaves inline and where requirements by
     * generic parameter. An outer parameter precedes an inner member
     * even when it is on the right of a same-type requirement. */
    uint32_t count = where_clause.req_count;
    const SmType **subjects = count ? ARENA_ALLOC_N(&u->arena, const SmType *, count) : NULL;
    if (count && !subjects) { fail(u->json, "out of memory building generic signature"); return; }
    for (uint32_t k = 0; k < count; ++k) {
        const AstGenericReq *req = &where_clause.reqs[k];
        if (depth && req->kind == REQ_SAME_TYPE && req->rhs && req->rhs->kind == TYPE_NAMED &&
            !req->rhs->as.named.base) {
            const SmType *base = usc_generic(u, req->rhs->as.named.name.name);
            if (base && base->gp_depth < depth) {
                usc_requirement(u, base, req->lhs, true);
                continue;
            }
        }
        subjects[k] = usc_type(u, req->lhs, false);
    }
    for (uint32_t i = 0; i <= n; ++i) {
        if (!extension && i < n && params.params[i].constraint)
            usc_requirement(u, usc_param(u, depth, (int)i), params.params[i].constraint, false);
        for (uint32_t k = 0; k < count; ++k) {
            const SmType *s = subjects[k];
            if (!s) continue;
            uint32_t slot = s->kind == SM_TY_GENERIC_PARAM && s->gp_depth == depth &&
                            (uint32_t)s->gp_index < n ? (uint32_t)s->gp_index : n;
            if (i != slot) continue;
            const AstGenericReq *req = &where_clause.reqs[k];
            usc_requirement(u, s, req->rhs, req->kind == REQ_SAME_TYPE);
        }
    }
    if (extension) {
        if (n != 1 || params.params[0].constraint ||
            (u->owner && u->owner->as.type_decl.where_clause.req_count)) sm_ctx_ch(c, 'r');
    } else if (n > 1) {
        sm_ctx_ch(c, 'r');
        usc_index(c, (int)n - 1);
    } else if (!n) sm_ctx_ch(c, 'r');
    sm_ctx_ch(c, 'l');
}

static void usc_context(Usc *u, const GraphSymbol *symbol) {
    SmCtx *c = &u->c;
    const AstDecl *ext = symbol->extension;
    const GraphSymbol *p = symbol->parent;
    if (!p || !p->decl || p->decl->kind < DECL_STRUCT || p->decl->kind > DECL_PROTOCOL) {
        if (ext && ext->as.type_decl.ext_type) {
            SmType *type = usc_type(u, ext->as.type_decl.ext_type, false);
            if (type) u->self = *type;
            usc_emit(u, type);
            sm_ctx_module(c, c->cur_mod);
            sm_ctx_ch(c, 'E');
        } else sm_ctx_module(c, c->cur_mod);
        return;
    }
    u->owner = p->decl;
    int n = 0;
    for (const GraphSymbol *s = p; s; s = s->parent) ++n;
    SmNominalSeg *path = ARENA_ALLOC_N(&u->arena, SmNominalSeg, n);
    if (!path) { fail(u->json, "out of memory building enclosing type"); return; }
    int i = n;
    for (const GraphSymbol *s = p; s; s = s->parent)
        path[--i] = (SmNominalSeg){usc_string(u, s->name), usc_kind(s->decl)};
    sm_ctx_emit_nominal_path(c, c->cur_mod, path, n);
    bool protocol = p->decl->kind == DECL_PROTOCOL;
    if (protocol) {
        sm_ctx_ch(c, 'P');
        u->self.kind = SM_TY_GENERIC_PARAM;
        u->depth = 1;
    } else {
        u->outer = p->decl->as.type_decl.generics;
        u->self = (SmType){.kind = SM_TY_NOMINAL, .module = c->cur_mod, .path = path, .npath = n};
        if (u->outer.param_count) {
            u->depth = 1;
            const SmType **args = ARENA_ALLOC_N(&u->arena, const SmType *, u->outer.param_count);
            if (!args) { fail(u->json, "out of memory building enclosing parameters"); return; }
            for (uint32_t k = 0; k < u->outer.param_count; ++k)
                args[k] = usc_param(u, 0, (int)k);
            u->self.gen_args = args;
            u->self.ngen_args = (int)u->outer.param_count;
        }
    }
    if (ext && (protocol || ext->as.type_decl.where_clause.req_count)) {
        sm_ctx_module(c, c->cur_mod);
        if (ext->as.type_decl.where_clause.req_count)
            usc_signature(u, u->outer, ext->as.type_decl.where_clause, 0, true);
        sm_ctx_ch(c, 'E');
        u->extension_where = ext->as.type_decl.where_clause;
    }
}

static StrView usc_label(const AstParam *p, bool subscript) {
    StrView l = p->label;
    if (l.len >= 2 && l.ptr[0] == '`' && l.ptr[l.len - 1] == '`') l = sv_make(l.ptr + 1, l.len - 2);
    if (sv_eq_cstr(l, "_") || (subscript && l.ptr == p->name.name.ptr)) return sv_empty();
    return l;
}

static void usc_params(Usc *u, const AstParam *params, uint32_t count, bool labeled) {
    if (!count) { sm_ctx_ch(&u->c, 'y'); return; }
    bool tuple = labeled || count > 1 || params[0].is_variadic;
    for (uint32_t i = 0; i < count; ++i) {
        const SmType *t = usc_type(u, params[i].type, true);
        if (t && t->kind == SM_TY_TUPLE) tuple = true;
        usc_emit(u, t);
        if (params[i].is_variadic) sm_ctx_ch(&u->c, 'd');
        if (!i && tuple) sm_ctx_ch(&u->c, '_');
    }
    if (tuple) sm_ctx_ch(&u->c, 't');
}

static void usc_function(Usc *u, const AstDecl *d) {
    const AstParam *params = d->as.func_decl.params;
    uint32_t n = d->as.func_decl.param_count;
    bool subscript = d->kind == DECL_SUBSCRIPT;
    bool labeled = false;
    u->inner = d->as.func_decl.generics;
    u->function_where = d->as.func_decl.where_clause;
    for (uint32_t i = 0; i < n; ++i)
        if (usc_label(&params[i], subscript).len) labeled = true;
    if (d->kind == DECL_FUNC && d->as.func_decl.name.name.len &&
        sm_operator_char_code(d->as.func_decl.name.name.ptr[0])) labeled = false;
    if (n && !labeled) sm_ctx_ch(&u->c, 'y');
    if (labeled) {
        for (uint32_t i = 0; i < n; ++i) {
            StrView l = usc_label(&params[i], subscript);
            if (l.len) usc_ident(u, l);
            else sm_ctx_ch(&u->c, '_');
        }
    }
    if (d->kind == DECL_INIT) {
        usc_emit(u, &u->self);
        if (d->as.func_decl.failable.len) sm_ctx_raw(&u->c, "Sg");
    } else {
        const AstType *ret = d->as.func_decl.ret_type;
        usc_emit(u, usc_type(u, ret, false));
        if (ret && ret->kind == TYPE_SELF && u->owner && u->owner->kind == DECL_CLASS)
            sm_ctx_raw(&u->c, "XD");
    }
    usc_params(u, params, n, labeled);
    if (d->mods & MOD_ASYNC) sm_ctx_raw(&u->c, "Ya");
    if (d->as.func_decl.throws_type) {
        usc_emit(u, usc_type(u, d->as.func_decl.throws_type, false));
        sm_ctx_raw(&u->c, "YK");
    } else if (d->mods & (MOD_THROWS | MOD_RETHROWS)) sm_ctx_ch(&u->c, 'K');
    u->function_where = (AstWhereClause){0};
    usc_signature(u, u->inner, d->as.func_decl.where_clause, u->depth, false);
    sm_ctx_raw(&u->c, d->kind == DECL_INIT ? "cfc" : subscript ? "cip" : "F");
}

static void usc_case(Usc *u, const AstEnumCaseElem *e) {
    sm_ctx_ch(&u->c, 'y');
    usc_emit(u, &u->self);
    if (e->assoc_count) {
        usc_params(u, e->assoc_params, e->assoc_count, usc_label(e->assoc_params, false).len != 0);
        sm_ctx_ch(&u->c, 'c');
    }
    usc_emit(u, &u->self);
    sm_ctx_ch(&u->c, 'm');
    if (u->owner) usc_signature(u, u->outer, u->owner->as.type_decl.where_clause, 0, false);
    sm_ctx_ch(&u->c, 'F');
}

static void usc_inferred(Usc *u, const AstExpr *e) {
    if (!e) { sm_ctx_raw(&u->c, "yp"); return; }
    switch (e->kind) {
    case EXPR_INT: sm_ctx_std(&u->c, 'i'); return;
    case EXPR_FLOAT: sm_ctx_std(&u->c, 'd'); return;
    case EXPR_BOOL: sm_ctx_std(&u->c, 'b'); return;
    case EXPR_STRING: case EXPR_STRING_INTERP: sm_ctx_std(&u->c, 'S'); return;
    case EXPR_CAST: usc_emit(u, usc_type(u, e->as.cast.type, false)); return;
    case EXPR_PREFIX: usc_inferred(u, e->as.op_expr.rhs); return;
    case EXPR_ARRAY:
        sm_ctx_raw(&u->c, "Say");
        usc_inferred(u, e->as.array.elem_count ? e->as.array.elems[0] : NULL);
        sm_ctx_ch(&u->c, 'G');
        return;
    case EXPR_DICT:
        sm_ctx_raw(&u->c, "SDy");
        usc_inferred(u, e->as.dict.elem_count ? e->as.dict.elems[0].key : NULL);
        usc_inferred(u, e->as.dict.elem_count ? e->as.dict.elems[0].value : NULL);
        sm_ctx_ch(&u->c, 'G');
        return;
    case EXPR_CALL: case EXPR_MEMBER: {
        const AstExpr *base = e->kind == EXPR_CALL ? e->as.call.callee : e->as.member.base;
        AstType a = {.kind = TYPE_NAMED};
        if (base && base->kind == EXPR_SPECIALIZE) {
            a.as.named.generic_args = base->as.specialize.type_args;
            a.as.named.generic_arg_count = base->as.specialize.type_arg_count;
            base = base->as.specialize.base;
        }
        if (base && base->kind == EXPR_IDENT) {
            a.as.named.name = base->as.ident;
            usc_emit(u, usc_type(u, &a, false));
            return;
        }
        break;
    }
    default: break;
    }
    sm_ctx_raw(&u->c, "yp");
}

static const AstType *binding_annotation(const GraphSymbol *s) {
    const AstDecl *d = s->decl;
    for (uint32_t i = s->index; i < d->as.var_decl.binding_count; ++i) {
        const AstPatternBinding *b = d->as.var_decl.bindings + i;
        if (b->type || b->init) return b->type;
    }
    return NULL;
}

static void usc_declaration(Usc *u, const GraphSymbol *symbol) {
    const AstDecl *d = symbol->decl;
    SmCtx *c = &u->c;
    sm_ctx_raw(c, "s:");
    usc_context(u, symbol);
    if (u->json->failed) return;
    if (d->kind == DECL_FUNC && symbol->name.len && sm_operator_char_code(symbol->name.ptr[0])) {
        char *op = arena_copy_bytes(&u->arena, symbol->name.ptr, symbol->name.len);
        if (!op) { fail(u->json, "out of memory copying operator"); return; }
        if (sm_mangle_operator_name(op, (size_t)symbol->name.len + 1, op)) {
            sm_ctx_ident(c, op);
            sm_ctx_raw(c, d->mods & MOD_PREFIX ? "op" : d->mods & MOD_POSTFIX ? "oP" : "oi");
        } else usc_ident(u, symbol->name);
    } else if (d->kind != DECL_INIT && d->kind != DECL_SUBSCRIPT && d->kind != DECL_DEINIT)
        usc_ident(u, symbol->name);
    switch (d->kind) {
    case DECL_STRUCT: case DECL_CLASS: case DECL_ENUM: case DECL_ACTOR: case DECL_PROTOCOL:
        sm_ctx_ch(c, usc_kind(d));
        return;
    case DECL_TYPEALIAS: sm_ctx_ch(c, 'a'); return;
    case DECL_ASSOCIATEDTYPE: sm_ctx_raw(c, "Qa"); return;
    case DECL_DEINIT: sm_ctx_raw(c, "fd"); return;
    case DECL_ENUM_CASE: usc_case(u, &d->as.enum_case.elems[symbol->index]); return;
    case DECL_LET: case DECL_VAR: {
        const AstPatternBinding *b = &d->as.var_decl.bindings[symbol->index];
        const AstType *type = binding_annotation(symbol);
        const AstType *fn = underlying(type);
        if (fn && fn->kind == TYPE_FUNC && fn->as.func.param_count) sm_ctx_ch(c, 'y');
        if (type) usc_emit(u, usc_type(u, type, false));
        else usc_inferred(u, b->init);
        sm_ctx_raw(c, "vp");
        break;
    }
    case DECL_FUNC: case DECL_INIT: case DECL_SUBSCRIPT: usc_function(u, d); break;
    default: return;
    }
    if (d->mods & (MOD_CLASS | MOD_STATIC)) sm_ctx_ch(c, 'Z');
}

static char *mangle_reference(Json *j, const SwiftGraphOptions *options, const GraphSymbol *symbol,
                              StrView parameter, bool extension_only, int depth, int index) {
    char *buf = NULL;
    size_t cap = 256;
    while (!j->failed) {
        char *grown = realloc(buf, cap);
        if (!grown) { fail(j, "out of memory building symbol identifier"); break; }
        buf = grown;
        Usc u = {.json = j};
        arena_init(&u.arena, 4096);
        sm_ctx_init(&u.c, buf, cap, options->module_name);
        if (extension_only) {
            sm_ctx_raw(&u.c, "s:");
            usc_context(&u, symbol);
        } else usc_declaration(&u, symbol);
        if (parameter.len && !j->failed) {
            usc_ident(&u, parameter);
            if (!extension_only && (symbol->decl->kind == DECL_FUNC ||
                symbol->decl->kind == DECL_SUBSCRIPT || symbol->decl->kind == DECL_INIT))
                sm_ctx_raw(&u.c, "L_");
            sm_ctx_emit_generic_param(&u.c, depth, index);
            sm_ctx_raw(&u.c, "mfp");
        }
        arena_free(&u.arena);
        if (!j->failed && u.c.ok) return buf;
        if (cap > SIZE_MAX / 2) { fail(j, "symbol identifier exceeds addressable memory"); break; }
        cap *= 2;
    }
    free(buf);
    return NULL;
}

static char *symbol_usr(Json *j, const SwiftGraphOptions *options, const GraphSymbol *symbol) {
    return mangle_reference(j, options, symbol, sv_empty(), false, 0, 0);
}

/* End symbol identifiers. */

/* Collect nominal declarations before resolving extensions. A type may
 * be declared later in a different file. AST pointers are borrowed. */
typedef struct GraphNode {
    GraphSymbol symbol;
    const struct GraphNode *parent;
    size_t unit;
    SrcLoc location;
    const char *kind, *display, *access;
    StrView component;
    const char **parameter_usrs, **extension_usrs;
    struct GraphNode *next_type;
} GraphNode;

typedef struct Extension {
    const AstDecl *decl;
    const GraphNode *target;
    size_t unit;
    struct Extension *next;
} Extension;

typedef struct {
    Json *out;
    const SwiftGraphOptions *options;
    Arena arena;
    GraphNode **nodes;
    size_t count, capacity;
    GraphNode **types;
    size_t type_cap;
    Extension *extensions, *last_extension;
} Graph;

static bool nominal(AstDeclKind k) {
    return k == DECL_STRUCT || k == DECL_ENUM || k == DECL_CLASS ||
           k == DECL_PROTOCOL || k == DECL_ACTOR;
}

static bool callable(AstDeclKind k) {
    return k == DECL_FUNC || k == DECL_INIT || k == DECL_SUBSCRIPT;
}

static bool has_attr(AstAttrList list, const char *name) {
    for (uint32_t i = 0; i < list.count; ++i)
        if (sv_eq_cstr(list.items[i].name, name)) return true;
    return false;
}

static StrView trim_view(StrView s) {
    while (s.len && isspace((unsigned char)s.ptr[0])) { ++s.ptr; --s.len; }
    while (s.len && isspace((unsigned char)s.ptr[s.len - 1])) --s.len;
    return s;
}

static const GraphNode *type_by_name(const Graph *g, const GraphNode *parent, StrView name) {
    size_t slot = sv_hash(name) % g->type_cap;
    for (const GraphNode *n = g->types[slot]; n; n = n->next_type)
        if (n->parent == parent && sv_eq(n->symbol.name, name)) return n;
    return NULL;
}

static const GraphNode *lookup_type(const Graph *g, const GraphNode *scope, const AstType *type) {
    const AstType *t = underlying(type);
    if (!t || t->kind != TYPE_NAMED) return NULL;
    StrView name = t->as.named.name.name;
    const AstType *base = t->as.named.base;
    if (base) {
        if (base->kind == TYPE_NAMED && !base->as.named.base &&
            sv_eq_cstr(base->as.named.name.name, g->options->module_name))
            return type_by_name(g, NULL, name);
        const GraphNode *parent = lookup_type(g, scope, base);
        return parent ? type_by_name(g, parent, name) : NULL;
    }
    for (; scope; scope = scope->parent) {
        const GraphNode *n = type_by_name(g, scope, name);
        if (n) return n;
    }
    return type_by_name(g, NULL, name);
}

static const char *standard_usr(StrView name) {
    for (size_t i = 0; i < sizeof(protocol_usrs) / sizeof(*protocol_usrs); ++i)
        if (sv_eq_cstr(name, protocol_usrs[i].name)) return protocol_usrs[i].usr;
    static const struct { const char *name, *usr; } types[] = {
        {"Result","s:s6ResultO"}, {"Substring","s:Ss"},
        {"Bool","s:Sb"}, {"Int","s:Si"}, {"UInt","s:Su"}, {"Double","s:Sd"}, {"Float","s:Sf"},
        {"String","s:SS"}, {"Character","s:SJ"}, {"Array","s:Sa"}, {"Dictionary","s:SD"},
        {"Optional","s:Sq"}, {"Set","s:Sh"}, {"Void","s:s4Voida"}, {"Never","s:s5NeverO"},
        {"Int8","s:s4Int8V"}, {"Int16","s:s5Int16V"}, {"Int32","s:s5Int32V"},
        {"Int64","s:s5Int64V"}, {"UInt8","s:s5UInt8V"}, {"UInt16","s:s6UInt16V"},
        {"UInt32","s:s6UInt32V"}, {"UInt64","s:s6UInt64V"}, {"Sendable","s:s8SendableP"},
        {"Comparable","s:SL"}, {"Equatable","s:SQ"}, {"Hashable","s:SH"}, {"Error","s:s5ErrorP"},
        {"Identifiable","s:s12IdentifiableP"},
        {"AdditiveArithmetic", "s:s18AdditiveArithmeticP"},
        {"FixedWidthInteger", "s:s17FixedWidthIntegerP"},
        {"SignedNumeric", "s:s13SignedNumericP"},
        {"CustomDebugStringConvertible", "s:s28CustomDebugStringConvertibleP"},
        {"LosslessStringConvertible", "s:s25LosslessStringConvertibleP"},
        {"ExpressibleByIntegerLiteral", "s:s27ExpressibleByIntegerLiteralP"},
        {"ExpressibleByStringLiteral", "s:s26ExpressibleByStringLiteralP"},
        {"ExpressibleByFloatLiteral", "s:s25ExpressibleByFloatLiteralP"},
        {"ExpressibleByBooleanLiteral", "s:s27ExpressibleByBooleanLiteralP"},
        {"ExpressibleByArrayLiteral", "s:s25ExpressibleByArrayLiteralP"},
        {"ExpressibleByDictionaryLiteral", "s:s30ExpressibleByDictionaryLiteralP"},
        {"CustomStringConvertible","s:s23CustomStringConvertibleP"},
        {"Encodable","s:SE"}, {"Decodable","s:Se"},
        {"CaseIterable","s:s12CaseIterableP"}, {"Actor","s:ScA"}
    };
    for (size_t i = 0; i < sizeof(types) / sizeof(*types); ++i)
        if (sv_eq_cstr(name, types[i].name)) return types[i].usr;
    return NULL;
}

static const char *type_usr(const Graph *g, const GraphNode *owner, const AstType *type) {
    const AstType *t = underlying(type);
    if (!t || t->kind != TYPE_NAMED) return NULL;
    const GraphNode *decl = lookup_type(g, owner, t);
    if (decl) return decl->symbol.usr;
    return standard_usr(t->as.named.name.name);
}

static AstGenericClause generics_of(const AstDecl *d) {
    if (nominal(d->kind) && d->kind != DECL_PROTOCOL) return d->as.type_decl.generics;
    if (callable(d->kind)) return d->as.func_decl.generics;
    if (d->kind == DECL_TYPEALIAS) return d->as.alias_decl.generics;
    return (AstGenericClause){0};
}

static AstWhereClause where_of(const AstDecl *d) {
    if (d && (nominal(d->kind) || d->kind == DECL_EXTENSION)) return d->as.type_decl.where_clause;
    if (d && callable(d->kind)) return d->as.func_decl.where_clause;
    if (d && (d->kind == DECL_TYPEALIAS || d->kind == DECL_ASSOCIATEDTYPE))
        return d->as.alias_decl.where_clause;
    return (AstWhereClause){0};
}

static const AstParam *params_of(const GraphSymbol *s, uint32_t *count) {
    const AstDecl *d = s->decl;
    *count = 0;
    if (d->kind == DECL_ENUM_CASE) {
        const AstEnumCaseElem *e = &d->as.enum_case.elems[s->index];
        *count = e->assoc_count;
        return e->assoc_params;
    }
    if (!callable(d->kind)) return NULL;
    *count = d->as.func_decl.param_count;
    return d->as.func_decl.params;
}

static StrView param_label(const GraphSymbol *s, const AstParam *p) {
    StrView label = p->label;
    if (!label.len || (s->decl->kind == DECL_SUBSCRIPT && label.ptr == p->name.name.ptr))
        return sv_from_cstr("_");
    if (label.len > 1 && label.ptr[0] == '`' && label.ptr[label.len - 1] == '`')
        return sv_make(label.ptr + 1, label.len - 2);
    return label;
}

static void append_view(Json *j, StrView s) { bytes(j, s.ptr, s.len); }

static StrView keep_text(Graph *g, Json *tmp) {
    StrView result = sv_empty();
    if (!tmp->failed && tmp->len && tmp->len < UINT32_MAX)
        result = arena_copy_sv(&g->arena, sv_make(tmp->data, (uint32_t)tmp->len));
    if (tmp->failed || (tmp->len && !result.len))
        fail(g->out, "cannot build symbol spelling");
    free(tmp->data);
    return result;
}

/* A generic parameter USR belongs to the context declaring it. Member
 * functions reuse the enclosing type's parameters at the outer depth. */
static bool parameter_identifiers(Graph *g, GraphNode *n, bool extension_only) {
    const GraphNode *scope = extension_only ? n->parent : n;
    if (!scope) return true;
    AstGenericClause gc = generics_of(scope->symbol.decl);
    if (!gc.param_count) return true;
    const char **ids = ARENA_ALLOC_N(&g->arena, const char *, gc.param_count);
    if (!ids) return fail(g->out, "cannot allocate generic identifiers");
    if (extension_only) n->extension_usrs = ids;
    else n->parameter_usrs = ids;
    int depth = 0;
    for (const GraphNode *p = scope->parent; p; p = p->parent)
        if (generics_of(p->symbol.decl).param_count || p->symbol.decl->kind == DECL_PROTOCOL)
            ++depth;
    for (uint32_t i = 0; i < gc.param_count; ++i) {
        char *usr = mangle_reference(g->out, g->options, &n->symbol, gc.params[i].name.name,
                                     extension_only, depth, (int)i);
        if (!usr) return false;
        ids[i] = arena_copy_cstr(&g->arena, usr);
        free(usr);
        if (!ids[i]) return fail(g->out, "cannot allocate parameter identifier");
    }
    return true;
}

static const char *reference_usr(const Graph *g, const GraphNode *node, StrView name) {
    for (const GraphNode *p = node; p; p = p->parent) {
        AstGenericClause gc = generics_of(p->symbol.decl);
        for (uint32_t i = 0; i < gc.param_count; ++i)
            if (sv_eq(gc.params[i].name.name, name))
                return p == node->parent && node->extension_usrs ?
                       node->extension_usrs[i] : p->parameter_usrs[i];
        const GraphNode *child = type_by_name(g, p, name);
        if (child) return child->symbol.usr;
    }
    const GraphNode *type = type_by_name(g, NULL, name);
    return type ? type->symbol.usr : standard_usr(name);
}

static bool operator_function(const GraphSymbol *s) {
    return s->decl->kind == DECL_FUNC && s->name.len && sm_operator_char_code(s->name.ptr[0]);
}

static StrView component_name(Graph *g, const GraphSymbol *s) {
    uint32_t count;
    const AstParam *params = params_of(s, &count);
    if (!callable(s->decl->kind) && !count) return s->name;
    Json tmp = {0};
    append_view(&tmp, s->name);
    put(&tmp, "(");
    for (uint32_t i = 0; i < count; ++i) {
        if (operator_function(s)) put(&tmp, "_");
        else append_view(&tmp, param_label(s, params + i));
        put(&tmp, ":");
    }
    put(&tmp, ")");
    return keep_text(g, &tmp);
}

static const char *access_level(const Graph *g, const GraphNode *parent,
                                const AstDecl *ext, const AstDecl *d) {
    if ((d->mods & (MOD_PRIVATE | MOD_FILEPRIVATE)) || has_attr(d->attrs, "@_spi") ||
        has_attr(d->attrs, "@_implementationOnly")) return NULL;
    if (parent && (!strcmp(parent->access, "internal") || !strcmp(parent->access, "package")))
        return parent->access;
    if (d->mods & MOD_OPEN) return "open";
    if (d->mods & MOD_PUBLIC) return "public";
    if (!(d->mods & (MOD_INTERNAL | MOD_PACKAGE)) &&
        ((ext && (ext->mods & MOD_PUBLIC)) || (!ext && parent &&
        (parent->symbol.decl->kind == DECL_PROTOCOL || d->kind == DECL_ENUM_CASE))))
        return "public";
    return !g->options->include_internal ? NULL : (d->mods & MOD_PACKAGE) ? "package" : "internal";
}

static SrcLoc keyword_location(const SwiftGraphUnit *unit, SrcLoc start, KwKind kw) {
    Lexer lex;
    lexer_init(&lex, unit->source, (uint32_t)unit->length);
    lexer_rewind_to(&lex, start.offset, start.line, start.col);
    for (;;) {
        Token tok = lexer_next(&lex);
        if (tok.kw == kw) return (SrcLoc){tok.start, tok.len, tok.line, tok.col};
        if (tok.kind == TOK_EOF || tok.kind == TOK_INVALID || tok.kind == TOK_LBRACE)
            return start;
    }
}

static bool describe_node(Graph *g, GraphNode *n) {
    const AstDecl *d = n->symbol.decl;
    uint32_t index = n->symbol.index;
    bool type_member = (d->mods & (MOD_STATIC | MOD_CLASS)) != 0;
    AstIdent id = {0};
    if (nominal(d->kind)) id = d->as.type_decl.name;
    if (callable(d->kind)) { id = d->as.func_decl.name; n->symbol.name = id.name; }
    switch (d->kind) {
    case DECL_STRUCT: n->kind = "swift.struct"; n->display = "Structure"; break;
    case DECL_ACTOR:
    case DECL_CLASS: n->kind = "swift.class"; n->display = "Class"; break;
    case DECL_ENUM: n->kind = "swift.enum"; n->display = "Enumeration"; break;
    case DECL_PROTOCOL: n->kind = "swift.protocol"; n->display = "Protocol"; break;
    case DECL_ENUM_CASE:
        id = d->as.enum_case.elems[index].name;
        n->kind = "swift.enum.case"; n->display = "Case"; break;
    case DECL_INIT: n->kind = "swift.init"; n->display = "Initializer"; break;
    case DECL_SUBSCRIPT:
        id.name = sv_from_cstr("subscript");
        id.loc = keyword_location(&g->out->units[n->unit], d->loc, KW_SUBSCRIPT);
        n->kind = type_member ? "swift.type.subscript" : "swift.subscript";
        n->display = type_member ? "Type Subscript" : "Instance Subscript"; break;
    case DECL_FUNC:
        if (operator_function(&n->symbol)) { n->kind = "swift.func.op"; n->display = "Operator"; }
        else if (!n->parent) { n->kind = "swift.func"; n->display = "Function"; }
        else if (type_member) { n->kind = "swift.type.method"; n->display = "Type Method"; }
        else { n->kind = "swift.method"; n->display = "Instance Method"; }
        break;
    case DECL_TYPEALIAS:
    case DECL_ASSOCIATEDTYPE:
        id = d->as.alias_decl.name;
        n->kind = d->kind == DECL_TYPEALIAS ? "swift.typealias" : "swift.associatedtype";
        n->display = d->kind == DECL_TYPEALIAS ? "Type Alias" : "Associated Type";
        break;
    case DECL_LET:
    case DECL_VAR: {
        const AstPattern *p = d->as.var_decl.bindings[index].pattern;
        if (!p || p->kind != PAT_IDENT) return false;
        id = p->as.ident;
        if (!n->parent) { n->kind = "swift.var"; n->display = "Global Variable"; }
        else if (type_member) { n->kind = "swift.type.property"; n->display = "Type Property"; }
        else { n->kind = "swift.property"; n->display = "Instance Property"; }
        break;
    }
    default: return false;
    }
    n->symbol.name = id.name;
    n->location = id.loc;
    n->component = component_name(g, &n->symbol);
    return id.name.len && !g->out->failed;
}

static bool collect_decls(Graph *, AstDecl *const *, uint32_t,
                          const GraphNode *, const AstDecl *, unsigned);

static bool collect_conditional(Graph *g, const AstDecl *d, const GraphNode *parent,
                                const AstDecl *ext, unsigned depth) {
    Json *j = g->out;
    const SwiftGraphUnit *unit = &j->units[j->unit];
    for (uint32_t i = 0; i < d->as.if_config.clause_count; ++i) {
        const AstIfConfigClause *c = d->as.if_config.clauses + i;
        if (g->options->evaluate_conditionals && !sv_eq_cstr(c->directive, "#else")) {
            size_t start = (size_t)c->loc.offset + c->loc.len;
            if (start > unit->length) return fail(j, "invalid conditional range");
            size_t end = start;
            while (end < unit->length && unit->source[end] != '\n' && unit->source[end] != '\r') ++end;
            StrView condition = trim_view(sv_make(unit->source + start, (uint32_t)(end - start)));
            if (!dep_condition(j, g->options, condition)) continue;
        }
        if (!collect_decls(g, c->decls, c->decl_count, parent, ext, depth + 1)) return false;
        if (g->options->evaluate_conditionals) break;
    }
    return !j->failed;
}

static bool collect_decls(Graph *g, AstDecl *const *decls, uint32_t count,
                          const GraphNode *parent, const AstDecl *ext, unsigned depth) {
    Json *j = g->out;
    if (depth > 128 || (count && !decls)) return fail(j, "invalid or deeply nested declarations");
    for (uint32_t i = 0; i < count; ++i) {
        const AstDecl *d = decls[i];
        if (!d || d->kind == DECL_ERROR || d->loc.offset >= j->units[j->unit].length)
            return fail(j, "invalid source declaration");
        j->loc = d->loc;
        if (d->kind == DECL_IF_CONFIG) {
            if (!collect_conditional(g, d, parent, ext, depth)) return false;
            continue;
        }
        if (d->kind == DECL_EXTENSION) {
            if ((d->mods & (MOD_PRIVATE | MOD_FILEPRIVATE)) || has_attr(d->attrs, "@_spi")) continue;
            Extension *item = ARENA_ALLOC(&g->arena, Extension);
            if (!item) return fail(j, "cannot allocate extension");
            item->decl = d;
            item->unit = j->unit;
            if (g->last_extension) g->last_extension->next = item;
            else g->extensions = item;
            g->last_extension = item;
            continue;
        }
        const char *access = access_level(g, parent, ext, d);
        if (!access) continue;
        uint32_t items = 1;
        if (d->kind == DECL_LET || d->kind == DECL_VAR) items = d->as.var_decl.binding_count;
        if (d->kind == DECL_ENUM_CASE) items = d->as.enum_case.elem_count;
        for (uint32_t k = 0; k < items; ++k) {
            GraphNode *node = ARENA_ALLOC(&g->arena, GraphNode);
            if (!node) return fail(j, "cannot allocate symbol");
            node->unit = j->unit;
            node->parent = parent;
            node->access = access;
            node->symbol = (GraphSymbol){d, parent ? &parent->symbol : NULL, sv_empty(), k, NULL, ext};
            if (!describe_node(g, node)) {
                if (j->failed) return false;
                continue;
            }
            void *ptr = g->nodes;
            if (!reserve(j, &ptr, &g->capacity, g->count + 1, sizeof(*g->nodes))) return false;
            g->nodes = ptr;
            g->nodes[g->count++] = node;
            node->symbol.usr = symbol_usr(j, g->options, &node->symbol);
            if (!node->symbol.usr) return fail(j, "cannot construct symbol identifier");
            if (!parameter_identifiers(g, node, false) ||
                (ext && !parameter_identifiers(g, node, true))) return false;
            if (nominal(d->kind) || d->kind == DECL_TYPEALIAS || d->kind == DECL_ASSOCIATEDTYPE) {
                size_t slot = sv_hash(node->symbol.name) % g->type_cap;
                node->next_type = g->types[slot];
                g->types[slot] = node;
            }
            if (nominal(d->kind) && !collect_decls(g, d->as.type_decl.members,
                d->as.type_decl.member_count, node, NULL, depth + 1)) return false;
        }
    }
    return !j->failed;
}

static void spell_type(Json *s, const AstType *t, unsigned depth) {
    if (!t || depth > 96) { fail(s, "missing or deeply nested type"); return; }
    switch (t->kind) {
    case TYPE_NAMED:
        if (t->as.named.base) {
            spell_type(s, t->as.named.base, depth + 1);
            put(s, ".");
        }
        append_view(s, t->as.named.name.name);
        if (t->as.named.generic_arg_count) {
            put(s, "<");
            for (uint32_t i = 0; i < t->as.named.generic_arg_count; ++i) {
                if (i) put(s, ", ");
                spell_type(s, t->as.named.generic_args[i], depth + 1);
            }
            put(s, ">");
        }
        break;
    case TYPE_ARRAY: case TYPE_OPTIONAL: case TYPE_IUO: case TYPE_OPAQUE:
    case TYPE_EXISTENTIAL: case TYPE_SUPPRESSED: case TYPE_PACK_EXPANSION:
    case TYPE_PACK_ELEMENT: {
        bool parens = (t->kind == TYPE_OPTIONAL || t->kind == TYPE_IUO) && t->as.unary.inner &&
            (t->as.unary.inner->kind == TYPE_FUNC || t->as.unary.inner->kind == TYPE_EXISTENTIAL ||
             t->as.unary.inner->kind == TYPE_ATTRIBUTED);
        if (t->kind == TYPE_ARRAY) put(s, "[");
        if (t->kind == TYPE_OPAQUE) put(s, "some ");
        if (t->kind == TYPE_EXISTENTIAL) put(s, "any ");
        if (t->kind == TYPE_SUPPRESSED) put(s, "~");
        if (t->kind == TYPE_PACK_EXPANSION) put(s, "repeat ");
        if (t->kind == TYPE_PACK_ELEMENT) put(s, "each ");
        if (parens) put(s, "(");
        spell_type(s, t->as.unary.inner, depth + 1);
        if (parens) put(s, ")");
        if (t->kind == TYPE_ARRAY) put(s, "]");
        if (t->kind == TYPE_OPTIONAL) put(s, "?");
        if (t->kind == TYPE_IUO) put(s, "!");
        break;
    }
    case TYPE_DICT:
        put(s, "[");
        spell_type(s, t->as.dict.key, depth + 1);
        put(s, " : ");
        spell_type(s, t->as.dict.value, depth + 1);
        put(s, "]");
        break;
    case TYPE_TUPLE:
        put(s, "(");
        for (uint32_t i = 0; i < t->as.tuple.elem_count; ++i) {
            const AstTupleTypeElem *e = t->as.tuple.elems + i;
            if (i) put(s, ", ");
            if (e->label.len) { append_view(s, e->label); put(s, ": "); }
            spell_type(s, e->type, depth + 1);
        }
        put(s, ")");
        break;
    case TYPE_FUNC:
        put(s, "(");
        for (uint32_t i = 0; i < t->as.func.param_count; ++i) {
            if (i) put(s, ", ");
            spell_type(s, t->as.func.params[i], depth + 1);
            if (t->as.func.params[i]->is_variadic) put(s, "...");
        }
        put(s, ")");
        if (t->as.func.is_async) put(s, " async");
        if (t->as.func.is_throws) put(s, " throws");
        if (t->as.func.throws_type) {
            put(s, "(");
            spell_type(s, t->as.func.throws_type, depth + 1);
            put(s, ")");
        }
        put(s, " -> ");
        spell_type(s, t->as.func.ret_type, depth + 1);
        break;
    case TYPE_COMPOSITION:
        for (uint32_t i = 0; i < t->as.comp.type_count; ++i) {
            if (i) put(s, " & ");
            spell_type(s, t->as.comp.types[i], depth + 1);
        }
        break;
    case TYPE_ATTRIBUTED:
        for (uint32_t i = 0; i < t->as.attributed.specifier_count; ++i) {
            const StrView word = t->as.attributed.specifiers[i];
            append_view(s, word);
            put(s, sv_eq_cstr(word, "nonisolated") ? "(nonsending) " : " ");
        }
        for (uint32_t i = 0; i < t->as.attributed.attrs.count; ++i) {
            const AstAttr *a = t->as.attributed.attrs.items + i;
            append_view(s, a->name);
            append_view(s, a->raw_args);
            put(s, " ");
        }
        spell_type(s, t->as.attributed.inner, depth + 1);
        break;
    case TYPE_METATYPE:
        spell_type(s, t->as.metatype.base, depth + 1);
        put(s, t->as.metatype.is_protocol ? ".Protocol" : ".Type");
        break;
    case TYPE_SELF: put(s, "Self"); break;
    case TYPE_ANY: put(s, "Any"); break;
    case TYPE_INLINE_ARRAY:
        put(s, "InlineArray<");
        if (t->as.inline_array.count_expr && t->as.inline_array.count_expr->kind == EXPR_INT)
            append_view(s, t->as.inline_array.count_expr->as.lit);
        else put(s, "_");
        put(s, ", ");
        spell_type(s, t->as.inline_array.elem_type, depth + 1);
        put(s, ">");
        break;
    default: fail(s, "invalid symbol type");
    }
}

static StrView type_text(Graph *g, const AstType *type) {
    if (type && type->kind == TYPE_NAMED && !type->as.named.base &&
        !type->as.named.generic_arg_count) return type->as.named.name.name;
    Json tmp = {0};
    spell_type(&tmp, type, 0);
    return keep_text(g, &tmp);
}

static void comma(Json *j, bool *first) {
    if (!*first) put(j, ",");
    *first = false;
}

/* The same normalized requirements feed declaration fragments, generic
 * metadata and the constraints on a conditional conformance. */
typedef struct {
    StrView lhs, rhs;
    const char *kind, *precise;
    uint32_t rank;
} Requirement;

typedef struct {
    Requirement *items;
    size_t count, cap;
} Requirements;

static int compare_names(StrView, StrView);

static uint32_t generic_rank(const GraphNode *n, StrView name) {
    uint32_t rank = 0;
    while (n) {
        AstGenericClause gc = generics_of(n->symbol.decl);
        for (uint32_t i = 0; i < gc.param_count; ++i) {
            StrView param = gc.params[i].name.name;
            if (name.len >= param.len && !memcmp(name.ptr, param.ptr, param.len) &&
                (name.len == param.len || name.ptr[param.len] == '.')) return rank + i;
        }
        n = n->parent;
        rank += 0x10000;
    }
    return UINT32_MAX;
}

static int requirement_order(const Requirement *a, const Requirement *b) {
    bool associated_a = memchr(a->lhs.ptr, '.', a->lhs.len) != NULL;
    bool associated_b = memchr(b->lhs.ptr, '.', b->lhs.len) != NULL;
    if (associated_a != associated_b) return associated_a ? 1 : -1;
    if ((a->rank >> 16) != (b->rank >> 16)) return (a->rank >> 16) < (b->rank >> 16) ? 1 : -1;
    if (a->rank != b->rank) return a->rank < b->rank ? -1 : 1;
    int order = compare_names(a->lhs, b->lhs);
    if (!order) order = strcmp(a->kind, b->kind);
    if (!order) order = compare_names(a->rhs, b->rhs);
    return order;
}

static void add_requirement(Graph *g, Requirements *list, Requirement req) {
    size_t i = 0;
    while (i < list->count) {
        int order = requirement_order(list->items + i, &req);
        if (!order) return;
        if (order > 0) break;
        ++i;
    }
    void *ptr = list->items;
    if (!reserve(g->out, &ptr, &list->cap, list->count + 1, sizeof(req))) return;
    list->items = ptr;
    memmove(list->items + i + 1, list->items + i, (list->count - i) * sizeof(req));
    list->items[i] = req;
    ++list->count;
}

static void constraint(Graph *g, const GraphNode *n, StrView lhs, const AstType *rhs,
                       bool same, Requirements *list) {
    if (!rhs) return;
    if (!same && rhs->kind == TYPE_COMPOSITION) {
        for (uint32_t i = 0; i < rhs->as.comp.type_count; ++i)
            constraint(g, n, lhs, rhs->as.comp.types[i], false, list);
        return;
    }
    const char *usr = type_usr(g, n, rhs);
    const GraphNode *target = lookup_type(g, n, rhs);
    StrView right = type_text(g, rhs);
    if (same && memchr(lhs.ptr, '.', lhs.len) && !memchr(right.ptr, '.', right.len) &&
        generic_rank(n, right) != UINT32_MAX) {
        StrView tmp = right;
        right = lhs;
        lhs = tmp;
        usr = NULL;
    }
    if (n->parent && n->parent->symbol.decl->kind == DECL_PROTOCOL &&
        !sv_starts_with_cstr(lhs, "Self.") && !sv_eq_cstr(lhs, "Self") &&
        generic_rank(n, lhs) == UINT32_MAX) {
        Json text = {0};
        put(&text, "Self."); append_view(&text, lhs);
        lhs = keep_text(g, &text);
    }
    const char *kind = same ? "sameType" :
        (target && target->symbol.decl->kind == DECL_CLASS) ? "superclass" : "conformance";
    Requirement req = {lhs, right, kind, usr, generic_rank(n, lhs)};
    if (!same && sv_eq_cstr(right, "Codable") && !target) {
        req.rhs = sv_from_cstr("Decodable"); req.precise = "s:Se";
        add_requirement(g, list, req);
        req.rhs = sv_from_cstr("Encodable"); req.precise = "s:SE";
    }
    add_requirement(g, list, req);
}

static void collect_requirements(Graph *g, const GraphNode *n, AstGenericClause gc,
                                 AstWhereClause clause, Requirements *list) {
    for (uint32_t i = 0; i < gc.param_count; ++i)
        constraint(g, n, gc.params[i].name.name, gc.params[i].constraint, false, list);
    for (uint32_t i = 0; i < clause.req_count; ++i) {
        const AstGenericReq *req = clause.reqs + i;
        constraint(g, n, type_text(g, req->lhs), req->rhs, req->kind == REQ_SAME_TYPE, list);
    }
}

static void write_requirements(Json *j, const Requirements *list, bool *first) {
    for (size_t i = 0; i < list->count; ++i) {
        const Requirement *r = list->items + i;
        comma(j, first);
        put(j, "{\"kind\":"); quote(j, r->kind);
        put(j, ",\"lhs\":"); quoted(j, r->lhs);
        put(j, ",\"rhs\":"); quoted(j, r->rhs);
        if (r->precise) { put(j, ",\"rhsPrecise\":"); quote(j, r->precise); }
        put(j, "}");
    }
}

static void where_constraints(Graph *g, const GraphNode *n, AstWhereClause clause, bool *first) {
    Requirements r = {0};
    collect_requirements(g, n, (AstGenericClause){0}, clause, &r);
    write_requirements(g->out, &r, first);
    free(r.items);
}

static void emit_generics(Graph *g, const GraphNode *n) {
    Json *j = g->out;
    const GraphNode *path[130];
    size_t count = 0;
    bool params = false, constraints = false, first = true;
    for (const GraphNode *p = n; p; p = p->parent) {
        if (count == sizeof(path) / sizeof(*path)) { fail(j, "deep generic nesting"); return; }
        path[count++] = p;
        AstGenericClause gc = generics_of(p->symbol.decl);
        if (gc.param_count) params = true;
        for (uint32_t k = 0; k < gc.param_count; ++k)
            if (gc.params[k].constraint) constraints = true;
        if (where_of(p->symbol.decl).req_count || where_of(p->symbol.extension).req_count)
            constraints = true;
    }
    if (n->symbol.extension) {
        put(j, ",\"swiftExtension\":{\"extendedModule\":"); quote(j, g->options->module_name);
        put(j, ",\"typeKind\":"); quote(j, n->parent->kind);
        AstWhereClause ext = where_of(n->symbol.extension);
        if (ext.req_count) {
            put(j, ",\"constraints\":[");
            where_constraints(g, n, ext, &first);
            put(j, "]");
        }
        put(j, "}");
    }
    AstDeclKind kind = n->symbol.decl->kind;
    if ((!params && !constraints) || kind == DECL_VAR || kind == DECL_LET ||
        kind == DECL_ENUM_CASE || kind == DECL_ASSOCIATEDTYPE) return;
    put(j, ",\"swiftGenerics\":{");
    if (params) {
        put(j, "\"parameters\":[");
        unsigned depth = 0;
        first = true;
        for (size_t i = count; i; --i) {
            AstGenericClause gc = generics_of(path[i - 1]->symbol.decl);
            if (path[i - 1]->symbol.decl->kind == DECL_PROTOCOL) ++depth;
            if (!gc.param_count) continue;
            for (uint32_t k = 0; k < gc.param_count; ++k) {
                comma(j, &first);
                put(j, "{\"name\":"); quoted(j, gc.params[k].name.name);
                put(j, ",\"index\":"); number(j, k);
                put(j, ",\"depth\":"); number(j, depth); put(j, "}");
            }
            ++depth;
        }
        put(j, "]");
    }
    if (constraints) {
        if (params) put(j, ",");
        put(j, "\"constraints\":[");
        first = true;
        Requirements all = {0};
        for (size_t i = count; i; --i) {
            const GraphSymbol *s = &path[i - 1]->symbol;
            collect_requirements(g, n, generics_of(s->decl), where_of(s->decl), &all);
            collect_requirements(g, n, (AstGenericClause){0}, where_of(s->extension), &all);
        }
        /* A concrete same-type binding discharges inherited conformances. */
        size_t kept = 0;
        for (size_t i = 0; i < all.count; ++i) {
            Requirement r = all.items[i];
            bool bound = false;
            if (!strcmp(r.kind, "conformance")) {
                for (size_t k = 0; k < all.count; ++k)
                    if (sv_eq(all.items[k].lhs, r.lhs) &&
                        ((!strcmp(all.items[k].kind, "sameType") && all.items[k].precise) ||
                         (r.precise && !strcmp(r.precise, "s:SQ") && all.items[k].precise &&
                          (!strcmp(all.items[k].precise, "s:SH") ||
                           !strcmp(all.items[k].precise, "s:SL"))))) {
                        bound = true;
                        break;
                    }
            }
            if (!bound) all.items[kept++] = r;
        }
        all.count = kept;
        write_requirements(j, &all, &first);
        free(all.items);
        put(j, "]");
    }
    put(j, "}");
}

static void version_json(Json *j, StrView text) {
    size_t v[3] = {0};
    uint32_t at = 0, components = 0;
    for (size_t i = 0; i < 3; ++i) {
        if (at == text.len || !isdigit((unsigned char)text.ptr[at])) {
            fail(j, "invalid version number");
            return;
        }
        while (at < text.len && isdigit((unsigned char)text.ptr[at])) {
            unsigned digit = (unsigned)(text.ptr[at++] - '0');
            if (v[i] > (UINT32_MAX - digit) / 10) { fail(j, "version out of range"); return; }
            v[i] = 10 * v[i] + digit;
        }
        ++components;
        if (at == text.len) break;
        if (text.ptr[at++] != '.' || i == 2) { fail(j, "invalid version number"); return; }
    }
    put(j, "{\"major\":"); number(j, v[0]);
    if (components >= 2) { put(j, ",\"minor\":"); number(j, v[1]); }
    if (components == 3) { put(j, ",\"patch\":"); number(j, v[2]); }
    put(j, "}");
}

static void graph_header(Json *j, const SwiftGraphOptions *o) {
    put(j, "{\"metadata\":{\"formatVersion\":{\"major\":0,\"minor\":6,\"patch\":0},"
           "\"generator\":\"rapidc\"},\"module\":{\"name\":");
    quote(j, o->module_name);
    put(j, ",\"platform\":{\"architecture\":");
    quote(j, o->architecture ? o->architecture : "arm64");
    put(j, ",\"vendor\":"); quote(j, o->vendor ? o->vendor : "unknown");
    put(j, ",\"operatingSystem\":{\"name\":");
    quote(j, o->operating_system ? o->operating_system : "macosx");
    if (o->minimum_version) {
        put(j, ",\"minimumVersion\":");
        version_json(j, sv_from_cstr(o->minimum_version));
    }
    put(j, "}");
    if (o->target_environment) { put(j, ",\"environment\":"); quote(j, o->target_environment); }
    put(j, "}},\"symbols\":[");
}

static StrView next_argument(StrView *args) {
    bool string = false;
    uint32_t i = 0;
    for (; i < args->len; ++i) {
        char c = args->ptr[i];
        if (c == '\\' && string && i + 1 < args->len) { ++i; continue; }
        if (c == '"') string = !string;
        if (!string && c == ',') break;
    }
    StrView item = trim_view(sv_make(args->ptr, i));
    if (i < args->len) ++i;
    args->ptr += i;
    args->len -= i;
    return item;
}

static void attribute_string(Json *j, StrView text) {
    if (text.len < 2 || text.ptr[0] != '"' || text.ptr[text.len - 1] != '"') {
        quoted(j, text);
        return;
    }
    Json value = {0};
    for (uint32_t i = 1; i + 1 < text.len; ++i) {
        char c = text.ptr[i];
        if (c == '\\' && i + 2 < text.len) {
            c = text.ptr[++i];
            if (c == 'n') c = '\n';
            else if (c == 'r') c = '\r';
            else if (c == 't') c = '\t';
            else if (c == '0') c = '\0';
        }
        bytes(&value, &c, 1);
    }
    if (value.failed) fail(j, "cannot format attribute");
    else quoted(j, sv_make(value.data, (uint32_t)value.len));
    free(value.data);
}

static void availability_entry(Json *j, StrView domain, StrView introduced, StrView args,
                               bool *first) {
    put(j, *first ? ",\"availability\":[{\"domain\":" : ",{\"domain\":");
    *first = false;
    quoted(j, domain);
    if (introduced.len) { put(j, ",\"introduced\":"); version_json(j, introduced); }
    while (args.len) {
        StrView a = next_argument(&args);
        if (sv_eq_cstr(a, "unavailable")) put(j, ",\"isUnconditionallyUnavailable\":true");
        if (sv_eq_cstr(a, "deprecated")) put(j, ",\"isUnconditionallyDeprecated\":true");
        const char *colon = memchr(a.ptr, ':', a.len);
        if (!colon) continue;
        StrView key = trim_view(sv_make(a.ptr, (uint32_t)(colon - a.ptr)));
        StrView value = trim_view(sv_make(colon + 1, (uint32_t)(a.ptr + a.len - colon - 1)));
        if (sv_eq_cstr(key, "message") || sv_eq_cstr(key, "renamed")) {
            put(j, ","); quoted(j, key); put(j, ":"); attribute_string(j, value);
        } else if (sv_eq_cstr(key, "introduced") || sv_eq_cstr(key, "obsoleted") ||
                   sv_eq_cstr(key, "deprecated")) {
            put(j, ","); quoted(j, key); put(j, ":"); version_json(j, value);
        }
    }
    put(j, "}");
}

typedef struct {
    StrView domain, introduced, args;
} Availability;

typedef struct {
    Availability *items;
    size_t count, capacity;
} AvailabilityList;

static int compare_names(StrView a, StrView b) {
    int order = memcmp(a.ptr, b.ptr, a.len < b.len ? a.len : b.len);
    if (order) return order;
    return (a.len > b.len) - (a.len < b.len);
}

/* A nearer annotation overrides the enclosing declaration for that
 * platform. Emit domains in a stable order across declaration files. */
static void availability_attrs(Json *j, AstAttrList attrs, AvailabilityList *list) {
    for (uint32_t i = 0; i < attrs.count; ++i) {
        const AstAttr *a = attrs.items + i;
        if (!sv_eq_cstr(a->name, "@available") || a->raw_args.len < 2) continue;
        StrView args = sv_make(a->raw_args.ptr + 1, a->raw_args.len - 2);
        bool shorthand = false;
        while (args.len) {
            StrView head = next_argument(&args);
            if (!head.len || (shorthand && sv_eq_cstr(head, "*"))) continue;
            uint32_t n = 0;
            while (n < head.len && !isspace((unsigned char)head.ptr[n])) ++n;
            StrView domain = sv_make(head.ptr, n);
            StrView version = trim_view(sv_make(head.ptr + n, head.len - n));
            size_t k = 0;
            while (k < list->count && compare_names(list->items[k].domain, domain) < 0) ++k;
            if (k == list->count || !sv_eq(domain, list->items[k].domain)) {
                void *ptr = list->items;
                if (!reserve(j, &ptr, &list->capacity, list->count + 1, sizeof(Availability))) return;
                list->items = ptr;
                memmove(list->items + k + 1, list->items + k,
                        (list->count - k) * sizeof(Availability));
                ++list->count;
            }
            list->items[k] = (Availability){domain, version, version.len ? sv_empty() : args};
            if (!version.len) break;
            shorthand = true;
        }
    }
}

static void inherited_availability(Json *j, const GraphNode *node, AvailabilityList *list) {
    if (node->symbol.extension) availability_attrs(j, node->symbol.extension->attrs, list);
    else if (node->parent) inherited_availability(j, node->parent, list);
    availability_attrs(j, node->symbol.decl->attrs, list);
}

static void availability(Json *j, const GraphNode *node) {
    AvailabilityList list = {0};
    inherited_availability(j, node, &list);
    bool first = true;
    for (size_t i = 0; i < list.count; ++i) {
        Availability a = list.items[i];
        availability_entry(j, a.domain, a.introduced, a.args, &first);
    }
    if (!first) put(j, "]");
    free(list.items);
}

static void file_uri(Json *j, const char *path) {
    const char hex[] = "0123456789ABCDEF";
    if (!path) path = "";
    if (!strncmp(path, "file://", 7)) { quote(j, path); return; }
    put(j, "\"file://");
    for (const unsigned char *p = (const unsigned char *)path; *p; ++p) {
        unsigned char c = *p;
        if (isalnum(c) || strchr("/-_.~:", c)) bytes(j, (const char *)p, 1);
        else {
            char esc[] = {'%', hex[c >> 4], hex[c & 15]};
            bytes(j, esc, sizeof(esc));
        }
    }
    put(j, "\"");
}

static void position(Json *j, uint32_t line, uint32_t column) {
    put(j, "{\"line\":"); number(j, line);
    put(j, ",\"character\":"); number(j, column); put(j, "}");
}

static uint32_t line_start(const char *s, uint32_t end) {
    while (end && s[end - 1] != '\n' && s[end - 1] != '\r') --end;
    return end;
}

static uint32_t previous_end(const char *s, uint32_t start) {
    if (start && s[start - 1] == '\n') --start;
    if (start && s[start - 1] == '\r') --start;
    return start;
}

static void doc_line(Json *j, const char *s, uint32_t start, uint32_t end,
                     uint32_t line, uint32_t column, bool *first) {
    comma(j, first);
    put(j, "{\"range\":{\"start\":"); position(j, line, column);
    put(j, ",\"end\":"); position(j, line, column + end - start);
    put(j, "},\"text\":"); quoted(j, sv_make(s + start, end - start)); put(j, "}");
}

/* Only the doc block immediately preceding the attributes belongs to
 * the declaration. Compute zero-based byte ranges in the original file. */
static void documentation(Graph *g, const GraphNode *node) {
    Json *j = g->out;
    const SwiftGraphUnit *u = j->units + node->unit;
    const char *s = u->source;
    SrcLoc loc = node->symbol.decl->loc;
    uint32_t end = loc.offset, first = end, line = loc.line ? loc.line - 1 : 0;
    while (end && (s[end - 1] == ' ' || s[end - 1] == '\t')) --end;
    if (end && (s[end - 1] == '\n' || s[end - 1] == '\r')) {
        end = previous_end(s, end);
        if (line) --line;
    }
    while (end && (s[end - 1] == ' ' || s[end - 1] == '\t')) --end;
    bool block = end >= 2 && s[end - 2] == '*' && s[end - 1] == '/';
    if (block) {
        end -= 2;
        first = end;
        while (first && !(s[first - 1] == '/' && s[first] == '*')) {
            --first;
            if (s[first] == '\n' && line) --line;
        }
        if (!first || first + 1 >= end || s[first + 1] != '*') return;
        first += 2;
    } else {
        if (end >= loc.offset || !end) return;
        uint32_t limit = end;
        for (;;) {
            uint32_t start = line_start(s, limit), p = start;
            while (p < limit && (s[p] == ' ' || s[p] == '\t')) ++p;
            if (limit - p < 3 || memcmp(s + p, "///", 3)) break;
            if (first != loc.offset && line) --line;
            first = start;
            if (!start) break;
            limit = previous_end(s, start);
        }
    }
    if (first >= end) return;
    put(j, ",\"docComment\":{\"uri\":"); file_uri(j, u->path);
    put(j, ",\"module\":"); quote(j, g->options->module_name);
    put(j, ",\"lines\":[");
    bool initial = true;
    for (uint32_t p = first; p < end; ++line) {
        uint32_t base = line_start(s, p), stop = p;
        while (stop < end && s[stop] != '\r' && s[stop] != '\n') ++stop;
        while (p < stop && (s[p] == ' ' || s[p] == '\t')) ++p;
        if (!block) p += 3;
        else if (p < stop && s[p] == '*') ++p;
        if (p < stop && s[p] == ' ') ++p;
        uint32_t last = stop;
        if (block) while (last > p && isspace((unsigned char)s[last - 1])) --last;
        if (!block || last > p || (!initial && stop < end))
            doc_line(j, s, p, last, line, p - base, &initial);
        p = stop;
        if (p < end && s[p] == '\r') ++p;
        if (p < end && s[p] == '\n') ++p;
    }
    put(j, "]}");
}

typedef struct {
    Graph *g;
    const GraphNode *node;
    bool first, last_text, returns, heading;
} Fragments;

static void fragment(Fragments *f, const char *kind, StrView spelling, const char *usr) {
    Json *j = f->g->out;
    if (!spelling.len || j->failed) return;
    bool text = !usr && !strcmp(kind, "text");
    if (text && f->last_text) {
        /* Coalesce punctuation into the previous text fragment. */
        j->len -= 2;
        escape_json(j, spelling);
        put(j, "\"}");
        return;
    }
    f->last_text = text;
    comma(j, &f->first);
    put(j, "{\"kind\":"); quote(j, kind);
    put(j, ",\"spelling\":"); quoted(j, spelling);
    if (usr) { put(j, ",\"preciseIdentifier\":"); quote(j, usr); }
    put(j, "}");
}

static void text_fragment(Fragments *f, const char *text) {
    fragment(f, "text", sv_from_cstr(text), NULL);
}

static void keyword(Fragments *f, const char *key) {
    fragment(f, "keyword", sv_from_cstr(key), NULL);
}

static const char *fragment_reference(Fragments *f, StrView name) {
    if (f->returns && generic_rank(f->node, name) != UINT32_MAX) return NULL;
    return reference_usr(f->g, f->node, name);
}

static const char *protocol_member(Graph *g, const GraphNode *scope,
                                   const AstType *t, StrView name) {
    if (!t) return NULL;
    if (t->kind == TYPE_COMPOSITION) {
        for (uint32_t i = 0; i < t->as.comp.type_count; ++i) {
            const char *usr = protocol_member(g, scope, t->as.comp.types[i], name);
            if (usr) return usr;
        }
    }
    if (t->kind != TYPE_NAMED) return NULL;
    const GraphNode *owner = lookup_type(g, scope, t);
    if (owner) {
        const GraphNode *child = type_by_name(g, owner, name);
        return child ? child->symbol.usr : NULL;
    }
    StrView base = t->as.named.name.name;
    if (sv_eq_cstr(name, "Element") && (sv_eq_cstr(base, "Sequence") ||
        sv_eq_cstr(base, "Collection") || sv_eq_cstr(base, "MutableCollection") ||
        sv_eq_cstr(base, "RandomAccessCollection") || sv_eq_cstr(base, "BidirectionalCollection")))
        return "s:ST7ElementQa";
    return NULL;
}

static const char *associated_usr(Graph *g, const GraphNode *node, StrView base, StrView name) {
    for (const GraphNode *n = node; n; n = n->parent) {
        AstGenericClause gen = generics_of(n->symbol.decl);
        for (uint32_t i = 0; i < gen.param_count; ++i) {
            if (!sv_eq(gen.params[i].name.name, base)) continue;
            const char *usr = protocol_member(g, n, gen.params[i].constraint, name);
            if (usr) return usr;
        }
        AstWhereClause clauses[] = {where_of(n->symbol.decl), where_of(n->symbol.extension)};
        for (unsigned k = 0; k < 2; ++k) {
            for (uint32_t i = 0; i < clauses[k].req_count; ++i) {
                const AstGenericReq *req = &clauses[k].reqs[i];
                if (req->kind != REQ_CONFORM || !req->lhs || req->lhs->kind != TYPE_NAMED ||
                    !sv_eq(req->lhs->as.named.name.name, base)) continue;
                const char *usr = protocol_member(g, n, req->rhs, name);
                if (usr) return usr;
            }
        }
    }
    return NULL;
}

static void type_fragment(Fragments *f, const AstType *t) {
    Graph *g = f->g;
    StrView text = type_text(g, t);
    if (!text.len || g->out->failed) return;
    if (t && t->kind == TYPE_NAMED && !t->as.named.base && !t->as.named.generic_arg_count) {
        if (f->returns && f->node->parent &&
            f->node->parent->symbol.decl->kind == DECL_PROTOCOL) {
            const GraphNode *assoc = type_by_name(g, f->node->parent, text);
            if (assoc && assoc->symbol.decl->kind == DECL_ASSOCIATEDTYPE) {
                fragment(f, "typeIdentifier", sv_from_cstr("Self"), NULL);
                text_fragment(f, ".");
            }
        }
        fragment(f, "typeIdentifier", text, fragment_reference(f, text));
        return;
    }
    Lexer lex;
    lexer_init(&lex, text.ptr, text.len);
    uint32_t offset = 0;
    StrView previous = sv_empty();
    const GraphNode *path = NULL;
    for (;;) {
        Token tok = lexer_next(&lex);
        if (tok.kind == TOK_EOF || tok.kind == TOK_INVALID) break;
        if (tok.kind != TOK_IDENT && tok.kind != TOK_ATTR && tok.kind != TOK_BACKTICK_IDENT)
            continue;
        if (f->returns && tok.kw == KW_ANY) continue;
        if ((tok.kw == KW_TYPE_UPPER || tok.kw == KW_PROTOCOL_UPPER) && tok.start &&
            text.ptr[tok.start - 1] == '.') continue;
        StrView name = tok_text(&lex, tok);
        if (f->heading && sv_eq_cstr(name, "@escaping")) {
            offset = tok.start + tok.len;
            if (offset < text.len && text.ptr[offset] == ' ') ++offset;
            continue;
        }
        if (offset < tok.start)
            fragment(f, "text", sv_make(text.ptr + offset, tok.start - offset), NULL);
        const char *kind = tok.kind == TOK_ATTR ? "attribute" :
                           tok.kw != KW_NONE && tok.kw != KW_SELF_UPPER ?
                           "keyword" : "typeIdentifier";
        bool member = tok.start && text.ptr[tok.start - 1] == '.';
        const char *usr = NULL;
        if (member && t->kind == TYPE_NAMED && tok.start + tok.len == text.len &&
            t->as.named.base && (path = lookup_type(g, f->node, t)) != NULL) {
            usr = path->symbol.usr;
        } else if (member) {
            usr = associated_usr(g, f->node, previous, name);
            path = path ? type_by_name(g, path, name) : NULL;
            if (!usr && path) usr = path->symbol.usr;
        } else {
            usr = fragment_reference(f, name);
            path = type_by_name(g, NULL, name);
        }
        if (!member && f->returns && f->node->parent &&
            f->node->parent->symbol.decl->kind == DECL_PROTOCOL) {
            const GraphNode *assoc = type_by_name(g, f->node->parent, name);
            if (assoc && assoc->symbol.decl->kind == DECL_ASSOCIATEDTYPE) {
                fragment(f, "typeIdentifier", sv_from_cstr("Self"), NULL);
                text_fragment(f, ".");
            }
        }
        fragment(f, kind, name, usr);
        previous = name;
        offset = tok.start + tok.len;
    }
    if (offset < text.len)
        fragment(f, "text", sv_make(text.ptr + offset, text.len - offset), NULL);
}

static void default_fragment(Fragments *f, const AstExpr *value) {
    if (!value) return;
    const SwiftGraphUnit *u = &f->g->out->units[f->node->unit];
    SrcLoc loc = value->loc;
    if (loc.offset > u->length || loc.len > u->length - loc.offset) return;
    switch (value->kind) {
    case EXPR_BOOL: case EXPR_NIL: case EXPR_STRING: case EXPR_INT: case EXPR_FLOAT: break;
    default: return;
    }
    text_fragment(f, " = ");
    fragment(f, "text", sv_make(u->source + loc.offset, loc.len), NULL);
}

static void parameters(Fragments *f, bool heading) {
    const GraphSymbol *s = &f->node->symbol;
    uint32_t count = 0;
    const AstParam *args = params_of(s, &count);
    if (!count && s->decl->kind == DECL_ENUM_CASE) return;
    text_fragment(f, "(");
    for (uint32_t i = 0; i < count; ++i) {
        const AstParam *p = args + i;
        StrView label = param_label(s, p), internal = p->name.name;
        if (i) text_fragment(f, ", ");
        bool external = !sv_eq_cstr(label, "_");
        if (operator_function(s)) {
            if (!heading) {
                fragment(f, "internalParam", internal, NULL);
                text_fragment(f, ": ");
            }
        } else if (external || (!heading && internal.len && s->decl->kind != DECL_SUBSCRIPT)) {
            fragment(f, "externalParam", label, NULL);
            if (heading && s->decl->kind == DECL_SUBSCRIPT) text_fragment(f, " _");
            if (!heading && internal.len && !sv_eq(label, internal)) {
                text_fragment(f, " ");
                fragment(f, "internalParam", internal, NULL);
            }
            text_fragment(f, ": ");
        } else if (!heading && internal.len) {
            fragment(f, "internalParam", internal, NULL);
            text_fragment(f, ": ");
        }
        if (operator_function(s) && p->type && p->type->kind == TYPE_SELF) {
            text_fragment(f, "\x60Self\x60");
            f->last_text = false;
        } else type_fragment(f, p->type);
        if (p->is_variadic) text_fragment(f, "...");
        if (!heading) default_fragment(f, p->default_val);
    }
    text_fragment(f, ")");
}

static void accessor_fragments(Fragments *f, const AstAccessor *a, uint32_t count) {
    const AstDecl *d = f->node->symbol.decl;
    bool setter_visible = !(d->mods & (MOD_PRIVATE_SET | MOD_FILEPRIV_SET |
                                      MOD_INTERNAL_SET | MOD_PACKAGE_SET));
    bool setter = false;
    const AstAccessor *getter = NULL;
    for (uint32_t i = 0; i < count; ++i) {
        if (sv_eq_cstr(a[i].kind, "get")) getter = a + i;
        if (sv_eq_cstr(a[i].kind, "set") && !has_attr(a[i].attrs, "@_spi")) setter = true;
    }
    if (d->kind != DECL_SUBSCRIPT && !getter && setter_visible) return;
    if (!getter && !setter_visible) { text_fragment(f, " { get }"); return; }
    text_fragment(f, " { "); keyword(f, "get");
    if (getter && getter->is_async) { text_fragment(f, " "); keyword(f, "async"); }
    if (getter && getter->is_throws) { text_fragment(f, " "); keyword(f, "throws"); }
    if (setter && setter_visible) { text_fragment(f, " "); keyword(f, "set"); }
    text_fragment(f, " }");
}

static bool inferred_spelling(Graph *g, Json *s, const AstExpr *e, unsigned depth) {
    if (!e || depth > 64) return false;
    switch (e->kind) {
    case EXPR_INT: put(s, "Int"); return true;
    case EXPR_FLOAT: put(s, "Double"); return true;
    case EXPR_BOOL: put(s, "Bool"); return true;
    case EXPR_STRING: case EXPR_STRING_INTERP: put(s, "String"); return true;
    case EXPR_PREFIX: return inferred_spelling(g, s, e->as.op_expr.rhs, depth + 1);
    case EXPR_ARRAY:
        if (!e->as.array.elem_count) return false;
        put(s, "[");
        if (!inferred_spelling(g, s, e->as.array.elems[0], depth + 1)) return false;
        put(s, "]");
        return true;
    case EXPR_DICT:
        if (!e->as.dict.elem_count) return false;
        put(s, "[");
        if (!inferred_spelling(g, s, e->as.dict.elems[0].key, depth + 1)) return false;
        put(s, " : ");
        if (!inferred_spelling(g, s, e->as.dict.elems[0].value, depth + 1)) return false;
        put(s, "]");
        return true;
    case EXPR_CAST:
        spell_type(s, e->as.cast.type, depth + 1);
        return !s->failed;
    case EXPR_CALL: case EXPR_MEMBER: {
        const AstExpr *base = e->kind == EXPR_CALL ? e->as.call.callee : e->as.member.base;
        if (!base || base->kind != EXPR_IDENT) return false;
        StrView name = base->as.ident.name;
        if (!type_by_name(g, NULL, name) && !standard_usr(name)) return false;
        append_view(s, name);
        return true;
    }
    default: return false;
    }
}

static void binding_type(Fragments *f) {
    const GraphSymbol *s = &f->node->symbol;
    const AstPatternBinding *b = &s->decl->as.var_decl.bindings[s->index];
    const AstType *type = binding_annotation(s);
    if (type) { text_fragment(f, ": "); type_fragment(f, type); return; }
    Json tmp = {0};
    if (inferred_spelling(f->g, &tmp, b->init, 0)) {
        StrView view = keep_text(f->g, &tmp);
        const GraphNode *decl = type_by_name(f->g, NULL, view);
        text_fragment(f, ": ");
        fragment(f, "typeIdentifier", view, decl ? decl->symbol.usr : standard_usr(view));
    } else {
        if (tmp.failed) fail(f->g->out, "cannot infer property type");
        free(tmp.data);
    }
}

static void result_fragments(Fragments *f, const AstType *type) {
    const GraphNode *parent = f->node->parent;
    if (type->kind != TYPE_SELF || !parent ||
        (parent->symbol.decl->kind != DECL_STRUCT && parent->symbol.decl->kind != DECL_ENUM)) {
        type_fragment(f, type);
        return;
    }
    fragment(f, "typeIdentifier", parent->symbol.name, parent->symbol.usr);
    AstGenericClause gc = generics_of(parent->symbol.decl);
    if (!gc.param_count) return;
    text_fragment(f, "<");
    for (uint32_t i = 0; i < gc.param_count; ++i) {
        if (i) text_fragment(f, ", ");
        fragment(f, "typeIdentifier", gc.params[i].name.name, NULL);
    }
    text_fragment(f, ">");
}

static void declaration_fragments(Graph *g, const GraphNode *node, bool heading) {
    const GraphSymbol *s = &node->symbol;
    const AstDecl *d = s->decl;
    AstDeclKind k = d->kind;
    Fragments f = {.g = g, .node = node, .first = true, .heading = heading};
    bool main_actor = has_attr(d->attrs, "@MainActor") ||
        (s->extension && has_attr(s->extension->attrs, "@MainActor")) ||
        (node->parent && !(d->mods & MOD_NONISOLATED) &&
         has_attr(node->parent->symbol.decl->attrs, "@MainActor"));
    if (!heading && main_actor) {
        fragment(&f, "attribute", sv_from_cstr("@"), NULL);
        fragment(&f, "attribute", sv_from_cstr("MainActor"), "s:ScM");
        text_fragment(&f, " ");
    }
    static const struct { uint64_t flag; const char *name; } mods[] = {
        {MOD_INDIRECT,"indirect"}, {MOD_NONISOLATED,"nonisolated"}, {MOD_STATIC,"static"}, {MOD_CLASS,"class"},
        {MOD_MUTATING,"mutating"}, {MOD_NONMUTATING,"nonmutating"},
        {MOD_FINAL,"final"}, {MOD_OVERRIDE,"override"}, {MOD_REQUIRED,"required"}, {MOD_CONVENIENCE,"convenience"}
    };
    for (size_t i = 0; i < sizeof(mods) / sizeof(*mods); ++i)
        if ((d->mods & mods[i].flag) && (!heading || (mods[i].flag & (MOD_STATIC | MOD_CLASS)))) {
            if (mods[i].flag == MOD_NONISOLATED)
                fragment(&f, "attribute", sv_from_cstr(mods[i].name), NULL);
            else keyword(&f, mods[i].name);
            text_fragment(&f, " ");
        }
    keyword(&f, k == DECL_ENUM_CASE ? "case" : ast_decl_kind_name(k));
    if (k != DECL_INIT && k != DECL_SUBSCRIPT) {
        text_fragment(&f, " ");
        StrView name = s->name;
        if (k == DECL_FUNC && d->as.func_decl.name.backticked &&
            node->location.len == s->name.len + 2)
            name = sv_make(g->out->units[node->unit].source + node->location.offset,
                           node->location.len);
        fragment(&f, "identifier", name, NULL);
    } else if (k == DECL_INIT) fragment(&f, "text", d->as.func_decl.failable, NULL);
    AstGenericClause gc = generics_of(d);
    if (k == DECL_PROTOCOL) gc = d->as.type_decl.generics;
    if ((!heading || callable(k)) && gc.param_count) {
        text_fragment(&f, "<");
        for (uint32_t i = 0; i < gc.param_count; ++i) {
            if (i) text_fragment(&f, ", ");
            const AstGenericParam *param = gc.params + i;
            if (param->is_pack) { keyword(&f, "each"); text_fragment(&f, " "); }
            if (k == DECL_PROTOCOL)
                fragment(&f, "typeIdentifier", param->name.name, reference_usr(g, node, param->name.name));
            else fragment(&f, "genericParameter", param->name.name, NULL);
        }
        text_fragment(&f, ">");
    }
    if (operator_function(s)) {
        text_fragment(&f, " ");
        f.last_text = false;
    }
    if (callable(k) || k == DECL_ENUM_CASE) parameters(&f, heading);
    if (callable(k)) {
        if (d->mods & MOD_ASYNC) { text_fragment(&f, " "); keyword(&f, "async"); }
        if (d->mods & (MOD_THROWS | MOD_RETHROWS)) {
            text_fragment(&f, " ");
            keyword(&f, (d->mods & MOD_RETHROWS) ? "rethrows" : "throws");
            if (d->as.func_decl.throws_type) {
                text_fragment(&f, "("); type_fragment(&f, d->as.func_decl.throws_type);
                text_fragment(&f, ")");
            }
        }
        const AstType *ret = d->as.func_decl.ret_type;
        bool unit = ret && ((ret->kind == TYPE_TUPLE && !ret->as.tuple.elem_count) ||
            (ret->kind == TYPE_NAMED && sv_eq_cstr(ret->as.named.name.name, "Void")));
        if (ret && (!unit || k == DECL_SUBSCRIPT)) {
            text_fragment(&f, " -> ");
            result_fragments(&f, ret);
        }
    }
    if (k == DECL_VAR || k == DECL_LET) binding_type(&f);
    bool opaque = callable(k) && d->as.func_decl.ret_type &&
                  d->as.func_decl.ret_type->kind == TYPE_OPAQUE;
    if (heading && k != DECL_ASSOCIATEDTYPE) {
        if (opaque) text_fragment(&f, "\n");
        return;
    }
    if (k == DECL_PROTOCOL) {
        for (uint32_t i = 0; i < d->as.type_decl.inherit_count; ++i) {
            text_fragment(&f, i ? ", " : " : ");
            type_fragment(&f, d->as.type_decl.inherits[i]);
        }
    }
    if (k == DECL_TYPEALIAS || k == DECL_ASSOCIATEDTYPE) {
        for (uint32_t i = 0; i < d->as.alias_decl.inherit_count; ++i) {
            text_fragment(&f, i ? ", " : " : ");
            type_fragment(&f, d->as.alias_decl.inherits[i]);
        }
        if (d->as.alias_decl.aliased_type) {
            text_fragment(&f, " = "); type_fragment(&f, d->as.alias_decl.aliased_type);
        }
    }
    Requirements reqs = {0};
    collect_requirements(g, node, gc, where_of(d), &reqs);
    if (reqs.count) { text_fragment(&f, " "); keyword(&f, "where"); text_fragment(&f, " "); }
    for (size_t i = 0; i < reqs.count; ++i) {
        const Requirement *r = reqs.items + i;
        if (i) text_fragment(&f, ", ");
        for (unsigned side = 0; side < 2; ++side) {
            StrView text = side ? r->rhs : r->lhs;
            if (side) text_fragment(&f, !strcmp(r->kind, "sameType") ? " == " : " : ");
            const char *dot = memchr(text.ptr, '.', text.len);
            if (!dot) {
                fragment(&f, "typeIdentifier", text, side ? r->precise : NULL);
                continue;
            }
            StrView base = sv_make(text.ptr, (uint32_t)(dot - text.ptr));
            StrView leaf = sv_make(dot + 1, text.len - base.len - 1);
            fragment(&f, "typeIdentifier", base, NULL);
            text_fragment(&f, ".");
            fragment(&f, "typeIdentifier", leaf, associated_usr(g, node, base, leaf));
        }
    }
    free(reqs.items);
    if (opaque) text_fragment(&f, "\n");
    if (k == DECL_VAR) {
        const AstPatternBinding *b = &d->as.var_decl.bindings[s->index];
        accessor_fragments(&f, b->accessors, b->accessor_count);
    }
    if (k == DECL_SUBSCRIPT)
        accessor_fragments(&f, d->as.func_decl.accessors, d->as.func_decl.accessor_count);
}

static void function_signature(Graph *g, const GraphNode *n) {
    const GraphSymbol *s = &n->symbol;
    if (!callable(s->decl->kind)) return;
    Json *j = g->out;
    uint32_t count = 0;
    const AstParam *params = params_of(s, &count);
    put(j, ",\"functionSignature\":{");
    if (count) put(j, "\"parameters\":[");
    for (uint32_t i = 0; i < count; ++i) {
        const AstParam *p = params + i;
        if (i) put(j, ",");
        StrView label = param_label(s, p);
        bool unlabeled = sv_eq_cstr(label, "_");
        put(j, "{\"name\":"); quoted(j, unlabeled ? p->name.name : label);
        if (!unlabeled && !sv_eq(label, p->name.name)) {
            put(j, ",\"internalName\":"); quoted(j, p->name.name);
        }
        put(j, ",\"declarationFragments\":[");
        Fragments f = {.g = g, .node = n, .first = true};
        fragment(&f, "identifier", p->name.name, NULL);
        if (operator_function(s) && p->type && p->type->kind == TYPE_SELF)
            text_fragment(&f, ": \x60Self\x60");
        else {
            text_fragment(&f, ": ");
            type_fragment(&f, p->type);
        }
        if (p->is_variadic) text_fragment(&f, "...");
        put(j, "]}");
    }
    if (count) put(j, "]");
    if (s->decl->kind != DECL_INIT) {
        if (count) put(j, ",");
        put(j, "\"returns\":[");
        Fragments f = {.g = g, .node = n, .first = true, .returns = true};
        const AstType *ret = s->decl->as.func_decl.ret_type;
        if (ret) result_fragments(&f, ret);
        else text_fragment(&f, "()");
        put(j, "]");
    }
    put(j, "}");
}

static void path_components(Json *j, const GraphNode *n) {
    if (n->parent) { path_components(j, n->parent); put(j, ","); }
    quoted(j, n->component);
}

static void qualified_title(Json *title, const GraphNode *n) {
    if (n->parent) {
        qualified_title(title, n->parent);
        put(title, ".");
    }
    append_view(title, n->component);
}

static void emit_symbol(Graph *g, const GraphNode *n) {
    Json *j = g->out;
    const GraphSymbol *s = &n->symbol;
    j->unit = n->unit;
    j->loc = n->location;
    put(j, "{\"kind\":{\"identifier\":"); quote(j, n->kind);
    put(j, ",\"displayName\":"); quote(j, n->display);
    put(j, "},\"identifier\":{\"precise\":"); quote(j, s->usr);
    put(j, ",\"interfaceLanguage\":\"swift\"},\"pathComponents\":[");
    path_components(j, n);
    put(j, "],\"names\":{\"title\":");
    if (n->parent && (s->decl->kind == DECL_ENUM_CASE || s->decl->kind == DECL_TYPEALIAS ||
                      nominal(s->decl->kind))) {
        Json title = {0};
        qualified_title(&title, n);
        quoted(j, keep_text(g, &title));
    } else quoted(j, n->component);
    if (nominal(s->decl->kind) || s->decl->kind == DECL_TYPEALIAS) {
        put(j, ",\"navigator\":[{\"kind\":\"identifier\",\"spelling\":");
        quoted(j, s->name);
        put(j, "}]");
    }
    put(j, ",\"subHeading\":["); declaration_fragments(g, n, true); put(j, "]}");
    emit_generics(g, n);
    function_signature(g, n);
    documentation(g, n);
    availability(j, n);
    put(j, ",\"declarationFragments\":["); declaration_fragments(g, n, false);
    put(j, "],\"accessLevel\":"); quote(j, n->access);
    if (j->units[n->unit].path) {
        put(j, ",\"location\":{\"uri\":"); file_uri(j, j->units[n->unit].path);
        put(j, ",\"position\":");
        position(j, j->loc.line ? j->loc.line - 1 : 0, j->loc.col ? j->loc.col - 1 : 0);
        put(j, "}");
    }
    put(j, "}");
}

static void edge(Graph *g, bool *first, const char *kind, const GraphNode *from, const char *to,
                 StrView fallback, const GraphNode *origin, const AstDecl *conformance) {
    if (!from || !to) return;
    Json *j = g->out;
    comma(j, first);
    put(j, "{\"kind\":"); quote(j, kind);
    put(j, ",\"source\":"); quote(j, from->symbol.usr);
    put(j, ",\"target\":"); quote(j, to);
    if (fallback.len) {
        put(j, ",\"targetFallback\":\"");
        put(j, sv_eq_cstr(fallback, "Actor") ? "_Concurrency." : "Swift.");
        append_view(j, fallback);
        put(j, "\"");
    }
    if (origin) {
        Json title = {0};
        qualified_title(&title, origin);
        put(j, ",\"sourceOrigin\":{\"identifier\":"); quote(j, origin->symbol.usr);
        put(j, ",\"displayName\":"); quoted(j, keep_text(g, &title)); put(j, "}");
    }
    if (conformance && conformance->kind == DECL_EXTENSION && where_of(conformance).req_count) {
        bool initial = true;
        put(j, ",\"swiftConstraints\":[");
        where_constraints(g, from, where_of(conformance), &initial);
        put(j, "]");
    }
    put(j, "}");
}

static bool enum_raw_primitive(StrView name) {
    static const char *const builtins[] = {
        "String", "Character", "Int", "UInt", "Float", "Double", "Float16", "Float80",
        "Int8", "Int16", "Int32", "Int64", "Int128", "UInt8", "UInt16", "UInt32",
        "UInt64", "UInt128"
    };
    for (size_t i = 0; i < sizeof(builtins) / sizeof(*builtins); ++i)
        if (sv_eq_cstr(name, builtins[i])) return true;
    return false;
}

/* Follow only locally declared aliases. An unresolved qualified name does
 * not identify a standard library declaration by its final component. */
static const GraphNode *inherited_type(const Graph *g, const GraphNode *scope,
                                       const AstType *type, StrView *fallback) {
    for (size_t i = 0; i <= g->count; ++i) {
        const AstType *t = underlying(type);
        if (!t || t->kind != TYPE_NAMED) return NULL;
        const GraphNode *to = lookup_type(g, scope, t);
        if (!to) {
            const AstType *base = t->as.named.base;
            if (fallback && (!base || (base->kind == TYPE_NAMED && !base->as.named.base &&
                                       sv_eq_cstr(base->as.named.name.name, "Swift"))))
                *fallback = t->as.named.name.name;
            return NULL;
        }
        if (to->symbol.decl->kind != DECL_TYPEALIAS) return to;
        scope = to->parent;
        type = to->symbol.decl->as.alias_decl.aliased_type;
    }
    return NULL;
}

static void inheritance_edges(Graph *g, const GraphNode *n, const AstDecl *d, bool *first) {
    for (uint32_t i = 0; i < d->as.type_decl.inherit_count; ++i) {
        StrView fallback = sv_empty();
        const GraphNode *to = inherited_type(g, n->parent, d->as.type_decl.inherits[i], &fallback);
        if (!to && d->kind == DECL_ENUM && i == 0 && enum_raw_primitive(fallback)) continue;
        if (to && to->symbol.decl->kind != DECL_PROTOCOL && to->symbol.decl->kind != DECL_CLASS)
            continue;
        const char *usr = to ? to->symbol.usr : standard_usr(fallback);
        const char *kind = to && to->symbol.decl->kind == DECL_CLASS ? "inheritsFrom" : "conformsTo";
        edge(g, first, kind, n, usr, fallback, NULL, d);
    }
}

/* Compare complete signatures in the witness's lexical context. This
 * resolves Self and explicit associated type aliases and distinguishes
 * overloaded requirements with identical labels. */
static const GraphNode *find_member(Graph *g, const GraphNode *owner, const GraphNode *member) {
    if (!owner) return NULL;
    const AstDeclKind kind = member->symbol.decl->kind;
    const GraphNode *match = NULL;
    for (size_t i = 0; i < g->count && !g->out->failed; ++i) {
        const GraphNode *candidate = g->nodes[i];
        if (candidate->parent != owner || candidate->symbol.extension ||
            !sv_eq(candidate->component, member->component)) continue;
        const AstDeclKind other = candidate->symbol.decl->kind;
        if (other != kind && !(other == DECL_VAR && kind == DECL_LET)) continue;
        GraphSymbol projected = candidate->symbol;
        projected.parent = member->symbol.parent;
        projected.extension = member->symbol.extension;
        char *usr = symbol_usr(g->out, g->options, &projected);
        if (!usr) return NULL;
        bool same = !strcmp(usr, member->symbol.usr);
        free(usr);
        if (same) {
            if (match) return NULL;
            match = candidate;
        }
    }
    return match;
}

typedef struct {
    const GraphNode *owner;
    const GraphNode **nodes;
    size_t count, capacity;
} LocalProtocols;

static void add_protocols(Graph *g, LocalProtocols *set, const GraphNode *scope,
                          const AstDecl *decl) {
    for (uint32_t i = 0; i < decl->as.type_decl.inherit_count; ++i) {
        const GraphNode *p = inherited_type(g, scope, decl->as.type_decl.inherits[i], NULL);
        if (!p || p->symbol.decl->kind != DECL_PROTOCOL) continue;
        size_t k = 0;
        while (k < set->count && set->nodes[k] != p) ++k;
        if (k != set->count) continue;
        void *ptr = set->nodes;
        if (!reserve(g->out, &ptr, &set->capacity, k + 1, sizeof(*set->nodes))) return;
        set->nodes = ptr;
        set->nodes[set->count++] = p;
    }
}

static const GraphNode *witness_origin(Graph *g, LocalProtocols *set, const GraphNode *n) {
    const GraphNode *owner = n->parent;
    AstDeclKind kind = n->symbol.decl->kind;
    if (!owner || (!callable(kind) && kind != DECL_VAR && kind != DECL_LET)) return NULL;
    if (set->owner != owner) {
        set->owner = owner;
        set->count = 0;
        add_protocols(g, set, owner->parent, owner->symbol.decl);
        for (const Extension *e = g->extensions; e; e = e->next)
            if (e->target == owner) add_protocols(g, set, owner->parent, e->decl);
        /* A worklist handles diamonds and cycles in unvalidated source. */
        for (size_t i = 0; i < set->count; ++i) {
            const GraphNode *p = set->nodes[i];
            add_protocols(g, set, p->parent, p->symbol.decl);
        }
    }
    const GraphNode *result = NULL;
    for (size_t i = 0; i < set->count; ++i) {
        const GraphNode *found = find_member(g, set->nodes[i], n);
        if (!found) continue;
        if (result) return NULL;
        result = found;
    }
    return result;
}

static void relationships(Graph *g) {
    Json *j = g->out;
    bool first = true;
    LocalProtocols protocols = {0};
    put(j, "],\"relationships\":[");
    for (size_t i = 0; i < g->count && !j->failed; ++i) {
        const GraphNode *n = g->nodes[i];
        const AstDecl *d = n->symbol.decl;
        j->unit = n->unit;
        j->loc = n->location;
        if (nominal(d->kind)) inheritance_edges(g, n, d, &first);
        if (!n->parent) continue;
        const AstDecl *parent = n->parent->symbol.decl;
        bool protocol = parent->kind == DECL_PROTOCOL;
        const GraphNode *req = protocol && n->symbol.extension ? find_member(g, n->parent, n) : NULL;
        if (req) {
            edge(g, &first, "defaultImplementationOf", n, req->symbol.usr, sv_empty(), NULL, NULL);
        } else {
            const char *kind = protocol && !n->symbol.extension ? "requirementOf" : "memberOf";
            const GraphNode *origin = protocol ? NULL : witness_origin(g, &protocols, n);
            edge(g, &first, kind, n, n->parent->symbol.usr, sv_empty(), origin, NULL);
        }
        if ((d->mods & MOD_OVERRIDE) && parent->kind == DECL_CLASS &&
            parent->as.type_decl.inherit_count) {
            const GraphNode *base = inherited_type(g, n->parent->parent,
                                                   parent->as.type_decl.inherits[0], NULL);
            if (!base || base->symbol.decl->kind != DECL_CLASS) continue;
            const GraphNode *original = find_member(g, base, n);
            if (original)
                edge(g, &first, "overrides", n, original->symbol.usr, sv_empty(), NULL, NULL);
        }
    }
    free(protocols.nodes);
    for (const Extension *e = g->extensions; e && !j->failed; e = e->next)
        if (e->target) inheritance_edges(g, e->target, e->decl, &first);
    put(j, "]}");
}

static bool build_graph(Graph *g, SwiftGraphUnit *units, size_t count) {
    Json *j = g->out;
    size_t decl_count = 0;
    for (size_t i = 0; i < count; ++i) {
        SwiftGraphUnit *unit = units + i;
        j->unit = i;
        if (unit->module_name && strcmp(unit->module_name, g->options->module_name)) {
            unit->file = NULL;
            continue;
        }
        if (!unit->file) {
            ParseResult result = {0};
            unit->file = parse_source_file(&g->arena, unit->source, (uint32_t)unit->length, &result);
            if (!unit->file || !result.ok) {
                j->loc = result.first_error.loc;
                return fail(j, "%s", result.first_error.msg ? result.first_error.msg : "parse failed");
            }
        }
        if (unit->file->decl_count && !unit->file->decls) return fail(j, "missing declaration list");
        if (unit->file->decl_count > SIZE_MAX - decl_count) return fail(j, "too many declarations");
        decl_count += unit->file->decl_count;
    }
    g->type_cap = decl_count < 64 ? 64 : decl_count;
    g->types = calloc(g->type_cap, sizeof(*g->types));
    if (!g->types) return fail(j, "cannot allocate type index");
    for (size_t i = 0; i < count; ++i) {
        const SourceFile *f = units[i].file;
        j->unit = i;
        if (f && !collect_decls(g, f->decls, f->decl_count, NULL, NULL, 0)) return false;
    }
    for (Extension *e = g->extensions; e; e = e->next) {
        j->unit = e->unit;
        const AstDecl *d = e->decl;
        e->target = lookup_type(g, NULL, d->as.type_decl.ext_type);
        if (!e->target || !nominal(e->target->symbol.decl->kind)) continue;
        if (!collect_decls(g, d->as.type_decl.members, d->as.type_decl.member_count,
                           e->target, d, 1)) return false;
    }
    return true;
}

bool swift_symbol_graph_emit(const SwiftGraphUnit *units, size_t count,
                             const SwiftGraphOptions *options, char **out_json,
                             size_t *out_len, SwiftGraphDiagnostic *diagnostic) {
    Json j;
    if (!begin_json(&j, units, count, options, out_json, out_len, diagnostic)) return false;
    Graph g = {.out = &j, .options = options};
    arena_init(&g.arena, 16384);
    SwiftGraphUnit *input = malloc(count * sizeof(*input));
    if (!input) fail(&j, "cannot allocate source file list");
    else {
        memcpy(input, units, count * sizeof(*input));
        j.units = input;
        if (build_graph(&g, input, count)) {
            graph_header(&j, options);
            for (size_t i = 0; i < g.count && !j.failed; ++i) {
                if (i) put(&j, ",");
                emit_symbol(&g, g.nodes[i]);
            }
            if (!j.failed) relationships(&g);
        }
    }
    for (size_t i = 0; i < g.count; ++i) free((void *)g.nodes[i]->symbol.usr);
    free(g.nodes);
    free(g.types);
    free(input);
    arena_free(&g.arena);
    return finish_json(&j, out_json, out_len);
}
