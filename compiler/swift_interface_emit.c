/* The syntax tree determines visibility. Source tokens preserve signatures,
 * defaults and serialized bodies, including syntax elided by the parser. */
#define _POSIX_C_SOURCE 200809L
#include "swift_interface_emit.h"
#include "lexer.h"
#include "parser.h"

#include <ctype.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef struct {
    Token tok;
    size_t mate;
} Part;

typedef struct {
    const char *source;
    const SourceFile *file;
    Part *parts;
    size_t n, capacity;
} Input;

typedef struct {
    char *data;
    size_t len, cap;
} Buffer;

typedef struct {
    const SwiftInterfaceOptions *options;
    SwiftInterfaceDiagnostic *diag;
    Input *files, *in;
    size_t index, count;
    Buffer out;
    SrcLoc at;
    bool failed;
    unsigned conditional;
} Writer;

typedef struct {
    AstDeclKind owner;
    bool implicit_public;
    bool frozen;
} Scope;

static bool fail(Writer *w, const char *format, ...) {
    if (!w->failed && w->diag) {
        va_list args;
        va_start(args, format);
        vsnprintf(w->diag->message, sizeof(w->diag->message), format, args);
        va_end(args);
        w->diag->loc = w->at;
        w->diag->unit_index = w->index;
    }
    w->failed = true;
    return false;
}

static void *grow(Writer *w, void *old, size_t *capacity, size_t count, size_t size) {
    if (count <= *capacity) return old;
    size_t n = *capacity ? *capacity : 64;
    while (n < count && n <= SIZE_MAX / 2) n *= 2;
    if (n < count || n > SIZE_MAX / size) {
        fail(w, "interface exceeds size limit");
        return NULL;
    }
    void *p = realloc(old, n * size);
    if (!p) {
        fail(w, "out of memory generating interface");
        return NULL;
    }
    *capacity = n;
    return p;
}

static void add(Writer *w, const char *bytes, size_t len) {
    Buffer *b = &w->out;
    if (w->failed || !len) return;
    if (len >= SIZE_MAX - b->len) { fail(w, "interface too large"); return; }
    char *p = grow(w, b->data, &b->cap, b->len + len + 1, 1);
    if (!p) return;
    b->data = p;
    memcpy(p + b->len, bytes, len);
    b->len += len;
    p[b->len] = '\0';
}

static void write_text(Writer *w, const char *s) { add(w, s, strlen(s)); }

static void indent(Writer *w, unsigned level) {
    for (unsigned i = 0; i < level; ++i) write_text(w, "  ");
}

static void truncate_output(Writer *w, size_t pos) {
    w->out.len = pos;
    if (w->out.data) w->out.data[pos] = '\0';
}

static bool opener(TokKind k) {
    return k == TOK_LBRACE || k == TOK_LPAREN || k == TOK_LBRACKET || k == TOK_STRING_HEAD;
}

/* The open token's mate field acts as the stack link until the closing
 * delimiter arrives. A default closure or interpolated string may itself
 * contain complete declarations. */
static bool tokenize(Writer *w, Input *in, uint32_t length) {
    Lexer lex;
    lexer_init(&lex, in->source, length);
    size_t head = SIZE_MAX;
    for (;;) {
        Token t = lexer_next(&lex);
        w->at = (SrcLoc){t.start, t.len, t.line, t.col};
        if (t.kind == TOK_EOF) break;
        if (t.kind == TOK_INVALID || t.start > length || !t.len || t.len > length - t.start)
            return fail(w, "invalid source token");
        Part *p = grow(w, in->parts, &in->capacity, in->n + 1, sizeof(*p));
        if (!p) return false;
        in->parts = p;
        size_t i = in->n++;
        p[i] = (Part){t, i};
        if (opener(t.kind)) {
            p[i].mate = head;
            head = i;
        } else if (t.kind == TOK_RBRACE || t.kind == TOK_RPAREN ||
                   t.kind == TOK_RBRACKET || t.kind == TOK_STRING_TAIL) {
            TokKind match = t.kind == TOK_RBRACE ? TOK_LBRACE :
                            t.kind == TOK_RPAREN ? TOK_LPAREN :
                            t.kind == TOK_RBRACKET ? TOK_LBRACKET : TOK_STRING_HEAD;
            if (head == SIZE_MAX || p[head].tok.kind != match)
                return fail(w, "unbalanced delimiter");
            size_t prev = p[head].mate;
            p[head].mate = i;
            p[i].mate = head;
            head = prev;
        }
    }
    if (head != SIZE_MAX || lex.unterminated_comment) return fail(w, "incomplete source");
    return true;
}

static size_t token_at(const Input *in, uint32_t offset) {
    size_t lo = 0, hi = in->n;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (in->parts[mid].tok.start < offset) lo = mid + 1;
        else hi = mid;
    }
    return lo;
}

static bool token_is(const Input *in, size_t i, const char *s) {
    if (i >= in->n) return false;
    Token t = in->parts[i].tok;
    return t.len == strlen(s) && !memcmp(in->source + t.start, s, t.len);
}

static size_t skip(const Input *in, size_t i) {
    return opener(in->parts[i].tok.kind) ? in->parts[i].mate + 1 : i + 1;
}

static size_t find_kind(const Input *in, size_t start, size_t end, TokKind kind) {
    for (size_t i = start; i < end; i = skip(in, i))
        if (in->parts[i].tok.kind == kind) return i;
    return end;
}

static void spell(Writer *w, size_t from, size_t to) {
    const Input *in = w->in;
    if (to > in->n || from > to) { fail(w, "invalid source range"); return; }
    for (size_t i = from; i < to && !w->failed; ++i) {
        Token t = in->parts[i].tok;
        if (i > from) {
            Token prev = in->parts[i - 1].tok;
            if (t.start != prev.start + prev.len)
                write_text(w, (t.flags & TOK_FLAG_AT_BOL) ? "\n" : " ");
        }
        add(w, in->source + t.start, t.len);
    }
}

static bool attr(AstAttrList list, const char *name) {
    for (uint32_t i = 0; i < list.count; ++i)
        if (sv_eq_cstr(list.items[i].name, name)) return true;
    return false;
}

static bool serialized(AstAttrList attrs) {
    return attr(attrs, "@inlinable") || attr(attrs, "@_alwaysEmitIntoClient") ||
           attr(attrs, "@_transparent");
}

static bool public_api(const AstDecl *d) {
    return (d->mods & (MOD_PUBLIC | MOD_OPEN)) != 0;
}

static bool abi_visible(const AstDecl *d) {
    return public_api(d) || attr(d->attrs, "@usableFromInline") || serialized(d->attrs);
}

static bool is_nominal(AstDeclKind k) {
    return k == DECL_ENUM || k == DECL_STRUCT || k == DECL_CLASS ||
           k == DECL_PROTOCOL || k == DECL_ACTOR;
}

/* Suppress conformances and extensions whose targets are known to be
 * private to this module. Leave unresolved imported names intact. */
static int path_access(AstDecl *const *decls, uint32_t count, const AstType **path,
                       size_t components, unsigned depth) {
    if (depth > 128 || !decls || !components) return 0;
    StrView name = path[components - 1]->as.named.name.name;
    int result = 0;
    for (uint32_t i = 0; i < count; ++i) {
        const AstDecl *d = decls[i];
        if (!d) continue;
        if (d->kind == DECL_IF_CONFIG) {
            for (uint32_t j = 0; j < d->as.if_config.clause_count; ++j) {
                const AstIfConfigClause *c = &d->as.if_config.clauses[j];
                int a = path_access(c->decls, c->decl_count, path, components, depth + 1);
                if (a > 0) return a;
                if (a < 0) result = a;
            }
            continue;
        }
        if (d->kind == DECL_TYPEALIAS) {
            if (!sv_eq(d->as.alias_decl.name.name, name)) continue;
        } else if (!is_nominal(d->kind) || !sv_eq(d->as.type_decl.name.name, name)) continue;
        if (!abi_visible(d) || attr(d->attrs, "@_spi")) {
            result = -1;
        } else if (components > 1 && is_nominal(d->kind)) {
            int a = path_access(d->as.type_decl.members, d->as.type_decl.member_count,
                                path, components - 1, depth + 1);
            if (a > 0) return a;
            if (a < 0) result = a;
        } else return 1;
    }
    return result;
}

static bool hidden_local(const Writer *w, const AstType *t) {
    const AstType *path[128];
    size_t count = 0;
    while (t && t->kind == TYPE_ATTRIBUTED) t = t->as.attributed.inner;
    while (t && t->kind == TYPE_NAMED && count < sizeof(path) / sizeof(*path)) {
        path[count++] = t;
        t = t->as.named.base;
    }
    if (t || !count) return false;
    if (count > 1 && sv_eq_cstr(path[count - 1]->as.named.name.name, w->options->module_name))
        --count;
    bool hidden = false;
    for (size_t i = 0; i < w->count; ++i) {
        const SourceFile *file = w->files[i].file;
        int access = path_access(file->decls, file->decl_count, path, count, 0);
        if (access > 0) return false;
        if (access < 0) hidden = true;
    }
    return hidden;
}

static bool stored(const AstPatternBinding *b) {
    if (!b->has_accessor_block && !b->accessor_count) return true;
    for (uint32_t i = 0; i < b->accessor_count; ++i) {
        StrView kind = b->accessors[i].kind;
        if (sv_eq_cstr(kind, "willSet") || sv_eq_cstr(kind, "didSet")) return true;
    }
    return false;
}

static bool visible(const Writer *w, const AstDecl *d, Scope scope) {
    if ((d->kind != DECL_IMPORT && attr(d->attrs, "@_spi")) ||
        attr(d->attrs, "@_implementationOnly") ||
        attr(d->attrs, "@testable")) return false;
    switch (d->kind) {
    case DECL_IMPORT:
        return !(d->mods & (MOD_PRIVATE | MOD_FILEPRIVATE | MOD_INTERNAL | MOD_PACKAGE));
    case DECL_IF_CONFIG:
    case DECL_OPERATOR:
    case DECL_PRECEDENCEGROUP:
        return true;
    case DECL_EXTENSION:
        return !(d->mods & (MOD_PRIVATE | MOD_FILEPRIVATE | MOD_INTERNAL | MOD_PACKAGE)) &&
               !hidden_local(w, d->as.type_decl.ext_type);
    case DECL_ENUM_CASE:
        return scope.owner == DECL_ENUM;
    case DECL_STMT:
    case DECL_DEINIT:
    case DECL_POUND_EXPR:
        return false;
    case DECL_VAR:
    case DECL_LET:
        if (scope.frozen && !(d->mods & (MOD_STATIC | MOD_CLASS)) &&
            d->as.var_decl.binding_count && stored(&d->as.var_decl.bindings[0])) return true;
        break;
    default:
        break;
    }
    if (d->mods & (MOD_PRIVATE | MOD_FILEPRIVATE)) return false;
    if (abi_visible(d)) return true;
    return scope.implicit_public && !(d->mods & (MOD_INTERNAL | MOD_PACKAGE));
}

static bool check_options(Writer *w) {
    const SwiftInterfaceOptions *opts = w->options;
    if (!opts || !opts->module_name || !opts->module_name[0] ||
        isdigit((unsigned char)opts->module_name[0])) return fail(w, "invalid module name");
    for (const unsigned char *p = (const unsigned char *)opts->module_name; *p; ++p)
        if (!isalnum(*p) && *p != '_') return fail(w, "invalid module name");
    const char *target = opts->target_triple;
    if (target) {
        if (!isalnum((unsigned char)*target) || !strchr(target, '-'))
            return fail(w, "invalid target triple");
        for (const unsigned char *p = (const unsigned char *)target; *p; ++p)
            if (!isalnum(*p) && *p != '-' && *p != '_' && *p != '.')
                return fail(w, "invalid target triple");
    }
    const char *version = opts->compiler_version;
    if (version) {
        if (!isdigit((unsigned char)*version)) return fail(w, "invalid compiler version");
        for (const char *p = version; *p; ++p)
            if (!isdigit((unsigned char)*p) && (*p != '.' || !isdigit((unsigned char)p[1])))
                return fail(w, "invalid compiler version");
    }
    return true;
}

static void emit_header(Writer *w) {
    const SwiftInterfaceOptions *o = w->options;
    write_text(w, "// swift-interface-format-version: 1.0\n// swift-compiler-version: Swift version ");
    write_text(w, o->compiler_version ? o->compiler_version : "6.4.4");
    write_text(w, "\n// swift-module-flags:");
    if (o->target_triple) {
        write_text(w, " -target ");
        write_text(w, o->target_triple);
    }
    if (o->language_mode == 4)
        write_text(w, o->language_mode_minor == 2 ? " -language-mode 4.2" : " -language-mode 4");
    else
        write_text(w, o->language_mode == 5 ? " -language-mode 5" : " -language-mode 6");
    if (!o->disable_library_evolution) write_text(w, " -enable-library-evolution");
    write_text(w, " -module-name ");
    write_text(w, o->module_name);
    write_text(w, "\nimport Swift\nimport _Concurrency\n");
}

static bool hidden_accessor(const AstAccessor *a) {
    return attr(a->attrs, "@_spi") || attr(a->attrs, "@_implementationOnly");
}

/* A serialized declaration can still have a private-to-SPI setter.
 * Preserve the exact getter body and skip only the hidden accessor. */
static bool emit_serialized(Writer *w, size_t start, size_t end,
                            const AstAccessor *accessors, uint32_t count) {
    const Input *in = w->in;
    if (count && !accessors) return fail(w, "missing serialized accessors");
    for (uint32_t i = 0; i < count; ++i) {
        const AstAccessor *a = &accessors[i];
        if (!hidden_accessor(a)) continue;
        size_t first = token_at(in, a->attrs.items[0].loc.offset);
        if (first < start || first >= end) return fail(w, "invalid serialized accessor");
        size_t body = find_kind(in, first, end, TOK_LBRACE);
        if (body >= end || skip(in, body) >= end)
            return fail(w, "missing serialized accessor body");
        spell(w, start, first);
        write_text(w, " ");
        start = skip(in, body);
        if (start < end && in->parts[start].tok.kind == TOK_SEMI) ++start;
    }
    spell(w, start, end);
    return !w->failed;
}

static bool emit_accessors(Writer *w, const AstAccessor *accessors, uint32_t count,
                           size_t open, size_t end) {
    const Input *in = w->in;
    if (open >= end || in->parts[open].mate + 1 != end || (count && !accessors))
        return fail(w, "missing accessor block");
    write_text(w, " {");
    if (!count) write_text(w, " get");
    size_t pos = open + 1;
    for (uint32_t i = 0; i < count; ++i) {
        const AstAccessor *a = &accessors[i];
        while (pos < end - 1 && in->parts[pos].tok.kind == TOK_SEMI) ++pos;
        /* An implicit getter has no keyword or attribute tokens. Anchor
         * explicit attributes independently of any bodyless requirements. */
        size_t after_attrs = pos;
        if (a->attrs.count) {
            if (!a->attrs.items) return fail(w, "missing accessor attributes");
            size_t first = token_at(in, a->attrs.items[0].loc.offset);
            const AstAttr *last = &a->attrs.items[a->attrs.count - 1];
            uint64_t limit = (uint64_t)last->loc.offset + last->name.len + last->raw_args.len;
            if (limit > UINT32_MAX || first < pos || first >= end - 1)
                return fail(w, "invalid accessor attributes");
            after_attrs = token_at(in, (uint32_t)limit);
            if (after_attrs <= first || after_attrs >= end - 1)
                return fail(w, "invalid accessor attribute range");
            pos = first;
        }
        size_t body = a->has_body ? find_kind(in, after_attrs, end - 1, TOK_LBRACE) : end - 1;
        size_t next = body < end - 1 ? skip(in, body) : after_attrs;
        if (hidden_accessor(a)) {
            pos = next;
            continue;
        }
        if (serialized(a->attrs)) {
            if (body == end - 1) return fail(w, "missing serialized accessor body");
            write_text(w, " ");
            spell(w, pos, next);
            pos = next;
            continue;
        }
        if (a->attrs.count) {
            write_text(w, " ");
            spell(w, pos, after_attrs);
        }
        if (a->mods & MOD_NONMUTATING) write_text(w, " nonmutating");
        if (a->mods & MOD_MUTATING) write_text(w, " mutating");
        write_text(w, " ");
        add(w, a->kind.ptr, a->kind.len);
        if (a->is_async) write_text(w, " async");
        if (a->is_throws) {
            write_text(w, " throws");
            if (a->throws_type) {
                size_t type = token_at(in, a->throws_type->loc.offset);
                if (type <= after_attrs || type >= end - 1 || in->parts[type - 1].tok.kind != TOK_LPAREN)
                    return fail(w, "invalid typed accessor error");
                spell(w, type - 1, skip(in, type - 1));
            }
        }
        pos = next;
    }
    write_text(w, " }");
    return !w->failed;
}

/* Project types only for expressions whose Swift default type is known
 * without resolving overloads or consulting an imported module. */
static bool infer_literal(Writer *w, const AstExpr *e, unsigned depth) {
    if (!e || depth > 64) return false;
    switch (e->kind) {
    case EXPR_INT: write_text(w, "Int"); break;
    case EXPR_FLOAT: write_text(w, "Double"); break;
    case EXPR_BOOL: write_text(w, "Bool"); break;
    case EXPR_STRING:
    case EXPR_STRING_INTERP: write_text(w, "String"); break;
    case EXPR_PREFIX:
        if (!sv_eq_cstr(e->as.op_expr.op, "-") && !sv_eq_cstr(e->as.op_expr.op, "+")) return false;
        return infer_literal(w, e->as.op_expr.rhs, depth + 1);
    case EXPR_TUPLE:
        write_text(w, "(");
        for (uint32_t i = 0; i < e->as.tuple.elem_count; ++i) {
            const AstCallArg *a = &e->as.tuple.elems[i];
            if (i) write_text(w, ", ");
            if (a->label.len) {
                add(w, a->label.ptr, a->label.len);
                write_text(w, ": ");
            }
            if (!infer_literal(w, a->value, depth + 1)) return false;
        }
        write_text(w, ")");
        break;
    case EXPR_ARRAY:
    case EXPR_DICT: {
        bool dict = e->kind == EXPR_DICT;
        uint32_t count = dict ? e->as.dict.elem_count : e->as.array.elem_count;
        if (!count) return false;
        write_text(w, "[");
        size_t first = w->out.len;
        for (uint32_t i = 0; i < count; ++i) {
            size_t mark = w->out.len;
            if (dict) {
                if (!infer_literal(w, e->as.dict.elems[i].key, depth + 1)) return false;
                write_text(w, ": ");
            }
            const AstExpr *item = dict ? e->as.dict.elems[i].value : e->as.array.elems[i];
            if (!infer_literal(w, item, depth + 1)) return false;
            if (i) {
                if (mark - first != w->out.len - mark ||
                    memcmp(w->out.data + mark, w->out.data + first, mark - first)) return false;
                truncate_output(w, mark);
            }
        }
        write_text(w, "]");
        break;
    }
    default: return false;
    }
    return !w->failed;
}

static bool emit_property(Writer *w, const AstDecl *d, size_t start, size_t end, Scope scope,
                          unsigned depth) {
    const Input *in = w->in;
    uint32_t count = d->as.var_decl.binding_count;
    if (!count || !d->as.var_decl.bindings) return fail(w, "missing property binding");
    if (serialized(d->attrs)) {
        const AstPatternBinding *b = d->as.var_decl.bindings;
        return emit_serialized(w, start, end, b->accessors, b->accessor_count);
    }
    size_t at = start;
    for (uint32_t j = 0; j < count; ++j) {
        const AstPatternBinding *b = &d->as.var_decl.bindings[j];
        size_t next = end;
        if (j + 1 < count) {
            if (!b[1].pattern) return fail(w, "missing variable name");
            next = token_at(in, b[1].pattern->loc.offset);
            if (next <= at || next >= end || in->parts[next - 1].tok.kind != TOK_COMMA)
                return fail(w, "invalid variable range");
        }
        size_t stop = next == end ? next : next - 1;
        size_t cut = at;
        while (cut < stop && in->parts[cut].tok.kind != TOK_LBRACE && !token_is(in, cut, "="))
            cut = skip(in, cut);
        if (cut <= at || cut > stop) return fail(w, "invalid property signature");
        if (j) write_text(w, ", ");
        if (d->mods & MOD_LAZY) {
            size_t lazy = at;
            while (lazy < cut && !token_is(in, lazy, "lazy")) lazy = skip(in, lazy);
            if (lazy >= cut || count != 1) return fail(w, "invalid lazy property");
            if (lazy > at) {
                spell(w, at, lazy);
                write_text(w, " ");
            }
            spell(w, lazy + 1, cut);
        } else {
            spell(w, at, cut);
        }
        if (!b->type && b->init) {
            write_text(w, ": ");
            if (!infer_literal(w, b->init, 0))
                return fail(w, "public property requires an explicit type");
        }
        if (d->mods & MOD_LAZY) {
            write_text(w, scope.owner == DECL_STRUCT ? " { mutating get set }" : " { get set }");
            /* A fixed-layout value also exposes the optional backing field,
             * in its original position relative to other stored fields. */
            if (scope.frozen) {
                if (!b->pattern || b->pattern->kind != PAT_IDENT)
                    return fail(w, "missing lazy property name");
                write_text(w, "\n");
                indent(w, depth);
                write_text(w, "private var $__lazy_storage_$_");
                add(w, b->pattern->as.ident.name.ptr, b->pattern->as.ident.name.len);
                write_text(w, ": (");
                if (b->type) {
                    size_t colon = find_kind(in, at, cut, TOK_COLON);
                    if (colon >= cut) return fail(w, "invalid lazy property type");
                    spell(w, colon + 1, cut);
                } else if (!infer_literal(w, b->init, 0)) {
                    return fail(w, "missing lazy property type");
                }
                write_text(w, ")?");
            }
        } else if (!stored(b) && !emit_accessors(w, b->accessors, b->accessor_count, cut, stop))
            return false;
        at = next;
    }
    return !w->failed;
}

static bool emit_function(Writer *w, const AstDecl *d, size_t start, size_t end) {
    const Input *in = w->in;
    size_t body = find_kind(in, start, end, TOK_LBRACE);
    if (body < end && in->parts[body].mate + 1 != end)
        return fail(w, "unexpected tokens following declaration body");
    if (serialized(d->attrs)) {
        if (d->kind == DECL_SUBSCRIPT)
            return emit_serialized(w, start, end, d->as.func_decl.accessors,
                                   d->as.func_decl.accessor_count);
        spell(w, start, end);
    } else {
        spell(w, start, body);
        if (d->kind == DECL_SUBSCRIPT)
            return emit_accessors(w, d->as.func_decl.accessors, d->as.func_decl.accessor_count,
                                  body, end);
    }
    return !w->failed;
}

static bool emit_decls(Writer *, AstDecl *const *, uint32_t, size_t, size_t, Scope, unsigned);

static bool raw_type_name(StrView s) {
    static const char *const types[] = {
        "String", "Character", "Double", "Float", "Float16", "Float32", "Float64",
        "Int", "Int8", "Int16", "Int32", "Int64",
        "Int128", "UInt", "UInt8", "UInt16", "UInt32", "UInt64", "UInt128"
    };
    for (size_t i = 0; i < sizeof(types) / sizeof(*types); ++i)
        if (sv_eq_cstr(s, types[i])) return true;
    return false;
}

/* Look in the use site's lexical scope first. A protocol or nominal can
 * shadow a standard type, even when it has a name such as String. */
static const AstDecl *raw_named_decl(AstDecl *const *decls, uint32_t count, StrView name) {
    for (uint32_t i = 0; i < count; ++i) {
        const AstDecl *d = decls[i];
        if (!d) continue;
        if (d->kind == DECL_IMPORT && sv_eq_cstr(d->as.import_decl.import_kind, "protocol")) {
            StrView path = d->as.import_decl.path;
            uint32_t leaf = path.len;
            while (leaf && path.ptr[leaf - 1] != '.') --leaf;
            if (leaf < path.len && sv_eq(sv_make(path.ptr + leaf, path.len - leaf), name)) return d;
        }
        if (d->kind == DECL_TYPEALIAS && sv_eq(d->as.alias_decl.name.name, name)) return d;
        if (is_nominal(d->kind) && sv_eq(d->as.type_decl.name.name, name)) return d;
    }
    return NULL;
}

static bool raw_scope(AstDecl *const *decls, uint32_t count, const AstDecl *use,
                      StrView name, const AstDecl **binding) {
    for (uint32_t i = 0; i < count; ++i) {
        const AstDecl *d = decls[i];
        if (!d) continue;
        bool found = d == use;
        if (!found && (is_nominal(d->kind) || d->kind == DECL_EXTENSION))
            found = raw_scope(d->as.type_decl.members, d->as.type_decl.member_count,
                              use, name, binding);
        if (d->kind == DECL_IF_CONFIG) {
            for (uint32_t j = 0; !found && j < d->as.if_config.clause_count; ++j) {
                const AstIfConfigClause *c = &d->as.if_config.clauses[j];
                found = raw_scope(c->decls, c->decl_count, use, name, binding);
            }
        }
        if (found) {
            if (!*binding) *binding = raw_named_decl(decls, count, name);
            return true;
        }
    }
    return false;
}

static bool raw_same_path(const AstType *a, const AstType *b) {
    while (a && b) {
        if (a->kind != TYPE_NAMED || b->kind != TYPE_NAMED ||
            !sv_eq(a->as.named.name.name, b->as.named.name.name)) return false;
        a = a->as.named.base;
        b = b->as.named.base;
    }
    return !a && !b;
}

static const AstDecl *raw_lookup(const Writer *w, const AstDecl *use, const AstType *t) {
    if (!t || t->kind != TYPE_NAMED) return NULL;
    StrView name = t->as.named.name.name;
    const AstType *base = t->as.named.base;
    if (base) {
        const AstDecl *owner = raw_lookup(w, use, base);
        if (owner && is_nominal(owner->kind)) {
            const AstDecl *member = raw_named_decl(owner->as.type_decl.members,
                                                    owner->as.type_decl.member_count, name);
            if (member) return member;
        }
        for (size_t i = 0; i < w->count; ++i) {
            const SourceFile *f = w->files[i].file;
            for (uint32_t j = 0; j < f->decl_count; ++j) {
                const AstDecl *ext = f->decls[j];
                if (!ext || ext->kind != DECL_EXTENSION ||
                    !raw_same_path(ext->as.type_decl.ext_type, base)) continue;
                const AstDecl *member = raw_named_decl(ext->as.type_decl.members,
                                                        ext->as.type_decl.member_count, name);
                if (member) return member;
            }
        }
        if (base->kind != TYPE_NAMED || base->as.named.base ||
            !sv_eq_cstr(base->as.named.name.name, w->options->module_name)) return NULL;
    }
    const AstDecl *binding = NULL;
    if (!base) {
        for (size_t i = 0; i < w->count; ++i) {
            const SourceFile *f = w->files[i].file;
            if (raw_scope(f->decls, f->decl_count, use, name, &binding)) break;
        }
    }
    for (size_t i = 0; !binding && i < w->count; ++i) {
        const SourceFile *f = w->files[i].file;
        binding = raw_named_decl(f->decls, f->decl_count, name);
    }
    return binding;
}

typedef struct RawAlias {
    const AstDecl *decl;
    const struct RawAlias *previous;
} RawAlias;

/* Implicit case values only establish a raw type when an alias chain
 * reaches a known primitive. Unknown imported names may be protocols. */
static bool raw_implicit(const Writer *w, const AstType *type, const RawAlias *use) {
    if (!type || type->kind != TYPE_NAMED) return false;
    const AstType *base = type->as.named.base;
    bool builtin = raw_type_name(type->as.named.name.name);
    if (base && base->kind == TYPE_NAMED && !base->as.named.base &&
        sv_eq_cstr(base->as.named.name.name, "Swift")) return builtin;
    const AstDecl *d = raw_lookup(w, use->decl, type);
    if (!d) return !base && builtin;
    if (d->kind != DECL_TYPEALIAS) return false;
    for (const RawAlias *p = use; p; p = p->previous)
        if (p->decl == d) return false;
    return raw_implicit(w, d->as.alias_decl.aliased_type, &(RawAlias){d, use});
}

static size_t raw_type_start(const Input *in, const AstType *type) {
    while (type->kind == TYPE_NAMED && type->as.named.base) type = type->as.named.base;
    return token_at(in, type->loc.offset);
}

/* Preserve qualifiers, generic arguments and escaped names as written. */
static void raw_spelling(Writer *w, const AstDecl *d, const AstType *type) {
    const Input *in = w->in;
    size_t first = raw_type_start(in, type);
    size_t last = first;
    if (d->as.type_decl.inherit_count > 1) {
        last = raw_type_start(in, d->as.type_decl.inherits[1]);
        while (last > first && in->parts[--last].tok.kind != TOK_COMMA) {}
    } else {
        while (last < in->n && in->parts[last].tok.kind != TOK_LBRACE &&
               in->parts[last].tok.kw != KW_WHERE) last = skip(in, last);
    }
    if (last <= first || last >= in->n) { fail(w, "invalid enum raw type range"); return; }
    spell(w, first, last);
}

/* A raw enum loaded from a library interface needs declarations for
 * its synthesized RawRepresentable members. */
static void emit_raw_members(Writer *w, const AstDecl *d, unsigned depth) {
    if (!d->as.type_decl.inherit_count) return;
    const AstType *type = d->as.type_decl.inherits[0];
    if (!type || type->kind != TYPE_NAMED) return;
    bool raw = false;
    bool alias = false, initializer = false, getter = false;
    for (uint32_t i = 0; i < d->as.type_decl.member_count; ++i) {
        const AstDecl *m = d->as.type_decl.members[i];
        if (m->kind == DECL_ENUM_CASE) {
            for (uint32_t j = 0; j < m->as.enum_case.elem_count; ++j)
                if (m->as.enum_case.elems[j].raw_value) raw = true;
        }
        if (!abi_visible(m)) continue;
        if (m->kind == DECL_TYPEALIAS && sv_eq_cstr(m->as.alias_decl.name.name, "RawValue"))
            alias = true;
        if (m->kind == DECL_INIT && m->as.func_decl.param_count == 1 &&
            sv_eq_cstr(m->as.func_decl.params[0].label, "rawValue")) initializer = true;
        if (m->kind == DECL_VAR || m->kind == DECL_LET) {
            for (uint32_t j = 0; j < m->as.var_decl.binding_count; ++j) {
                const AstPattern *p = m->as.var_decl.bindings[j].pattern;
                if (p && p->kind == PAT_IDENT && sv_eq_cstr(p->as.ident.name, "rawValue")) getter = true;
            }
        }
    }
    if (!raw && !raw_implicit(w, type, &(RawAlias){d, NULL})) return;
    if (!alias) {
        indent(w, depth);
        write_text(w, "public typealias RawValue = ");
        raw_spelling(w, d, type);
        write_text(w, "\n");
    }
    if (!initializer) {
        indent(w, depth);
        write_text(w, "public init?(rawValue: RawValue)\n");
    }
    if (!getter) {
        indent(w, depth);
        write_text(w, "public var rawValue: RawValue { get }\n");
    }
}

/* Inheritance contains both layout types and protocol conformances.
 * Keep imported names verbatim, but omit local implementation protocols.
 * The AST anchors each item, so generic constraints and nested type
 * arguments do not confuse the separators. */
static size_t inherit_separator(const Input *in, const AstType *type,
                                size_t start, size_t end, TokKind kind) {
    if (!type) return end;
    size_t pos = token_at(in, type->loc.offset);
    if (pos >= end) return end;
    while (pos > start)
        if (in->parts[--pos].tok.kind == kind) return pos;
    return end;
}

static bool emit_inheritance(Writer *w, const AstDecl *d, size_t start, size_t body,
                             bool *has_inheritance) {
    const Input *in = w->in;
    uint32_t count = d->as.type_decl.inherit_count;
    AstType *const *types = d->as.type_decl.inherits;
    if (count && !types) return fail(w, "missing inheritance list");
    bool filter = false;
    for (uint32_t i = 0; i < count; ++i) {
        if (!types[i]) return fail(w, "missing inherited type");
        if (hidden_local(w, types[i])) filter = true;
    }
    if (!filter) {
        *has_inheritance = count != 0;
        spell(w, start, body);
        return !w->failed;
    }

    size_t delim = inherit_separator(in, types[0], start, body, TOK_COLON);
    if (delim == body) return fail(w, "invalid inheritance clause");
    size_t where = delim + 1;
    while (where < body && in->parts[where].tok.kw != KW_WHERE) where = skip(in, where);
    spell(w, start, delim);
    *has_inheritance = false;
    for (uint32_t i = 0; i < count; ++i) {
        size_t next = i + 1 == count ? where :
                      inherit_separator(in, types[i + 1], delim + 1, where, TOK_COMMA);
        if (next <= delim + 1 || (next >= where && i + 1 < count))
            return fail(w, "invalid inherited type range");
        if (!hidden_local(w, types[i])) {
            write_text(w, *has_inheritance ? ", " : ": ");
            spell(w, delim + 1, next);
            *has_inheritance = true;
        }
        delim = next;
    }
    if (where < body) {
        write_text(w, " ");
        spell(w, where, body);
    }
    return !w->failed;
}

static bool emit_nominal(Writer *w, const AstDecl *d, size_t start, size_t end, unsigned depth) {
    const Input *in = w->in;
    size_t body = find_kind(in, start, end, TOK_LBRACE);
    if (body == end || in->parts[body].mate + 1 != end)
        return fail(w, "missing type body or mismatched source range");
    size_t mark = w->out.len;
    bool has_inheritance;
    if (!emit_inheritance(w, d, start, body, &has_inheritance)) return false;
    write_text(w, " {\n");
    size_t members = w->out.len;
    Scope scope = {
        .owner = d->kind,
        .implicit_public = d->kind == DECL_PROTOCOL ||
                           (d->kind == DECL_EXTENSION && public_api(d)),
        .frozen = d->kind == DECL_STRUCT &&
                  (w->options->disable_library_evolution || attr(d->attrs, "@frozen"))
    };
    if (!emit_decls(w, d->as.type_decl.members, d->as.type_decl.member_count, body + 1,
                    end - 1, scope, depth + 1)) return false;
    if (d->kind == DECL_ENUM) emit_raw_members(w, d, depth + 1);
    if (d->kind == DECL_EXTENSION && members == w->out.len && !has_inheritance) {
        truncate_output(w, mark);
        return true;
    }
    indent(w, depth);
    write_text(w, "}");
    return !w->failed;
}

static bool emit_conditional(Writer *w, const AstDecl *d, size_t start, size_t end,
                             Scope scope, unsigned depth) {
    const Input *in = w->in;
    if (end <= start || in->parts[end - 1].tok.kind != TOK_HASH_ENDIF ||
        !d->as.if_config.clause_count) return fail(w, "incomplete conditional declaration");
    ++w->conditional;
    size_t mark = w->out.len;
    bool any = false;
    for (uint32_t i = 0; i < d->as.if_config.clause_count; ++i) {
        const AstIfConfigClause *c = &d->as.if_config.clauses[i];
        size_t next = i + 1 == d->as.if_config.clause_count ? end - 1 :
                      token_at(in, c[1].loc.offset);
        if (next <= start || next >= end) return fail(w, "invalid conditional range");
        size_t body = start + 1;
        while (body < next && !(in->parts[body].tok.flags & TOK_FLAG_AT_BOL)) ++body;
        if (i) indent(w, depth);
        spell(w, start, body);
        write_text(w, "\n");
        size_t before = w->out.len;
        if (!emit_decls(w, c->decls, c->decl_count, body, next, scope, depth + 1)) return false;
        if (w->out.len != before) any = true;
        start = next;
    }
    --w->conditional;
    if (any) {
        indent(w, depth);
        write_text(w, "#endif");
    } else {
        truncate_output(w, mark);
    }
    return !w->failed;
}

static bool duplicate_import(const Writer *w, const AstDecl *d) {
    if (d->attrs.count || d->mods) return false;
    StrView path = d->as.import_decl.path;
    if (!d->as.import_decl.import_kind.len &&
        (sv_eq_cstr(path, "Swift") || sv_eq_cstr(path, "_Concurrency"))) return true;
    if (w->conditional) return false;
    for (size_t i = 0; i <= w->index; ++i) {
        const SourceFile *f = w->files[i].file;
        for (uint32_t j = 0; j < f->decl_count; ++j) {
            const AstDecl *p = f->decls[j];
            if (p == d) return false;
            if (p && p->kind == DECL_IMPORT && !p->mods && !p->attrs.count &&
                sv_eq(p->as.import_decl.path, path) &&
                sv_eq(p->as.import_decl.import_kind, d->as.import_decl.import_kind)) return true;
        }
    }
    return false;
}

static bool emit_decls(Writer *w, AstDecl *const *decls, uint32_t count,
                       size_t lower, size_t upper, Scope scope, unsigned depth) {
    const Input *in = w->in;
    if (depth > 128 || (count && !decls) || lower > upper || upper > in->n)
        return fail(w, "invalid or deeply nested declaration list");
    for (uint32_t i = 0; i < count; ++i) {
        const AstDecl *d = decls[i];
        if (!d || (i + 1 < count && !decls[i + 1])) return fail(w, "missing declaration");
        w->at = d->loc;
        size_t start = token_at(in, d->loc.offset);
        size_t end = i + 1 == count ? upper : token_at(in, decls[i + 1]->loc.offset);
        if (start < lower || start >= end || end > upper ||
            in->parts[start].tok.start != d->loc.offset || d->kind == DECL_ERROR)
            return fail(w, "declaration does not match source");
        /* `#if X @a #endif func f()` and `@a #if X @b #endif func f()`: whether they are seen depends on the next declaration. */
        if ((d->kind == DECL_IF_CONFIG && in->parts[start].tok.kind != TOK_HASH_IF) ||
            (d->kind == DECL_MACRO && sv_eq_cstr(d->as.macro_decl.name.name, "unparsed #if branch")))
            return fail(w, "attributes inside a #if");
        while (end > start && in->parts[end - 1].tok.kind == TOK_SEMI) --end;
        if (start == end || !visible(w, d, scope)) continue;
        if (d->kind == DECL_IMPORT && duplicate_import(w, d)) continue;

        size_t mark = w->out.len;
        indent(w, depth);
        size_t before = w->out.len;
        if (d->kind == DECL_IMPORT && attr(d->attrs, "@_spi")) {
            while (start < end && !token_is(in, start, "import")) start = skip(in, start);
            if (start == end) return fail(w, "missing import keyword");
            spell(w, start, end);
        } else if (is_nominal(d->kind) || d->kind == DECL_EXTENSION) {
            if (!emit_nominal(w, d, start, end, depth)) return false;
        } else if (d->kind == DECL_IF_CONFIG) {
            if (!emit_conditional(w, d, start, end, scope, depth)) return false;
        } else if (d->kind == DECL_VAR || d->kind == DECL_LET) {
            if (!emit_property(w, d, start, end, scope, depth)) return false;
        } else if (d->kind == DECL_FUNC || d->kind == DECL_INIT || d->kind == DECL_SUBSCRIPT) {
            if (!emit_function(w, d, start, end)) return false;
        } else {
            spell(w, start, end);
        }
        if (w->failed) return false;
        if (w->out.len == before) truncate_output(w, mark);
        else write_text(w, "\n");
    }
    return !w->failed;
}

static bool prepare(Writer *w, const SwiftInterfaceUnit *src, Arena *arena) {
    if (!src || !w->count || w->count > SIZE_MAX / sizeof(Input))
        return fail(w, "missing source units");
    w->files = calloc(w->count, sizeof(Input));
    if (!w->files) return fail(w, "out of memory preparing sources");
    for (size_t i = 0; i < w->count; ++i) {
        w->index = i;
        w->at = (SrcLoc){0};
        Input *in = w->files + i;
        in->file = src[i].file;
        in->source = src[i].source;
        size_t len = src[i].length;
        if (!in->source || len >= UINT32_MAX || memchr(in->source, 0, len))
            return fail(w, "invalid source buffer");
        if (!tokenize(w, in, (uint32_t)len)) return false;
        if (!in->file) {
            ParseResult result = {0};
            in->file = parse_source_file(arena, in->source, (uint32_t)len, &result);
            if (!in->file || !result.ok) {
                w->at = result.first_error.loc;
                return fail(w, "%s", result.first_error.msg ? result.first_error.msg : "parse failed");
            }
        }
        if (in->file->decl_count && !in->file->decls) return fail(w, "missing declarations");
    }
    return true;
}

bool swift_interface_emit_buf(const SwiftInterfaceUnit *units, size_t count,
                              const SwiftInterfaceOptions *options,
                              char **out_buf, size_t *out_len,
                              SwiftInterfaceDiagnostic *diagnostic) {
    if (diagnostic) memset(diagnostic, 0, sizeof(*diagnostic));
    if (out_len) *out_len = 0;
    Writer w = {.options = options, .diag = diagnostic, .count = count};
    if (!out_buf) return fail(&w, "missing output buffer");
    *out_buf = NULL;
    if (!check_options(&w)) return false;
    Arena arena;
    arena_init(&arena, 16384);
    if (prepare(&w, units, &arena)) {
        emit_header(&w);
        for (size_t i = 0; !w.failed && i < count; ++i) {
            w.index = i;
            w.in = &w.files[i];
            const SourceFile *f = w.in->file;
            if (!emit_decls(&w, f->decls, f->decl_count, 0, w.in->n, (Scope){0}, 0)) break;
        }
    }
    if (w.files)
        for (size_t i = 0; i < count; ++i) free(w.files[i].parts);
    free(w.files);
    arena_free(&arena);
    if (w.failed) { free(w.out.data); return false; }
    *out_buf = w.out.data;
    if (out_len) *out_len = w.out.len;
    return true;
}

bool swift_interface_emit_source(const char *source, size_t length,
                                 const SwiftInterfaceOptions *options,
                                 char **out_buf, size_t *out_len,
                                 SwiftInterfaceDiagnostic *diagnostic) {
    SwiftInterfaceUnit unit = {NULL, source, length};
    return swift_interface_emit_buf(&unit, 1, options, out_buf, out_len, diagnostic);
}

bool swift_interface_emit_file(const SwiftInterfaceUnit *units, size_t count,
                               const SwiftInterfaceOptions *options,
                               const char *out_path, SwiftInterfaceDiagnostic *diagnostic) {
    if (diagnostic) memset(diagnostic, 0, sizeof(*diagnostic));
    Writer w = {.diag = diagnostic};
    if (!out_path || !*out_path) return fail(&w, "missing output path");
    char *text = NULL;
    size_t len = 0;
    if (!swift_interface_emit_buf(units, count, options, &text, &len, diagnostic)) return false;
    size_t n = strlen(out_path);
    const char suffix[] = ".tmp.XXXXXX";
    char *path = n <= SIZE_MAX - sizeof(suffix) ? malloc(n + sizeof(suffix)) : NULL;
    if (!path) { free(text); return fail(&w, "cannot allocate output path"); }
    memcpy(path, out_path, n);
    memcpy(path + n, suffix, sizeof(suffix));
    int fd = mkstemp(path);
    int error = fd < 0 ? errno : 0;
    bool ok = false;
    if (fd >= 0) {
        FILE *f = fdopen(fd, "wb");
        if (f) {
            ok = fwrite(text, 1, len, f) == len;
            if (!ok) error = errno;
            if (fclose(f)) { error = errno; ok = false; }
        } else {
            error = errno;
            close(fd);
        }
        if (ok && rename(path, out_path)) { error = errno; ok = false; }
        if (!ok) unlink(path);
    }
    if (!ok) fail(&w, "cannot write module interface: %s", strerror(error ? error : EIO));
    free(path);
    free(text);
    return ok;
}
