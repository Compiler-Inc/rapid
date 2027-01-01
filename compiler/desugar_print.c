/* The source printer: a whole syntax tree back to Swift that means the same.
 *
 * - Parentheses come from the shape of the tree. Between two operators of the standard library they are left out if
 *   the standard precedence groups give the same grouping; next to any other operator they are always written.
 *   (The parser keeps the parentheses of the source as tuples with one element, so most need no thought here.)
 * - A line never continues the one before it: where it could, a `;` goes in between.
 * - Inside string interpolations everything stays on one line.
 * - The parser drops a few details. Where a source location gives that away, printing fails instead of leaving the
 *   detail out. */

#include "desugar.h"
#include "lexer.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct Printer {
    char *text;
    size_t len, cap;
    const char *why;            /* set once: the first thing that cannot be printed */
    char why_buf[160];
    uint32_t indent;
    uint32_t one_line;          /* > 0: no line breaks */
    bool in_if_directive;       /* the condition of a `#if` */
    bool no_braces;             /* a pattern before a body: `{` in its expressions needs parentheses */
    bool own_operators;         /* standard operators or groups are declared anew: trust no precedence */
    const AstExpr *chain_base;  /* stands for what a `#if` around members is applied to; prints as nothing */
    bool keep_dollar;
    StrView *dollar;            /* declared names with a leading `$` */
    uint32_t dollar_count, dollar_cap;
    char prefix[24];            /* replaces a leading `$` */
    bool clash;                 /* a name of the source starts with `prefix` */
} Printer;

/* ---- Output ---- */

static void fail(Printer *p, const char *fmt, ...) {
    if (p->why) return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(p->why_buf, sizeof(p->why_buf), fmt, ap);
    va_end(ap);
    p->why = p->why_buf;
}

static bool reserve(Printer *p, size_t extra) {
    if (p->len + extra + 1 <= p->cap) return true;
    size_t cap = p->cap ? p->cap : 4096;
    while (cap < p->len + extra + 1) cap *= 2;
    char *text = realloc(p->text, cap);
    if (!text) {
        fail(p, "out of memory");
        return false;
    }
    p->text = text;
    p->cap = cap;
    return true;
}

static void put_n(Printer *p, const char *s, size_t n) {
    if (n == 0 || !reserve(p, n)) return;
    memcpy(p->text + p->len, s, n);
    p->len += n;
}

static void put(Printer *p, const char *s) { put_n(p, s, strlen(s)); }
static void put_sv(Printer *p, StrView s) { put_n(p, s.ptr, s.len); }

static void insert_at(Printer *p, size_t at, const char *s) {
    size_t n = strlen(s);
    if (!reserve(p, n)) return;
    memmove(p->text + at + n, p->text + at, p->len - at);
    memcpy(p->text + at, s, n);
    p->len += n;
}

static void put_indent(Printer *p) {
    for (uint32_t i = 0; i < p->indent; i++) put(p, "    ");
}

/* A line break that the grammar needs. */
static void new_line(Printer *p) {
    if (p->one_line) {
        fail(p, "something that needs a line of its own is inside a string interpolation or a `#if` condition");
        return;
    }
    put(p, "\n");
    put_indent(p);
}

static bool has_newline(StrView s) {
    return s.len > 0 && (memchr(s.ptr, '\n', s.len) || memchr(s.ptr, '\r', s.len));
}

/* ---- Names ---- */

typedef enum NameUse {
    NAME_REF,       /* an expression */
    NAME_MEMBER,    /* after a dot */
    NAME_DECL,
    NAME_PARAM,     /* also its own label */
    NAME_LABEL,
    NAME_TYPE,
} NameUse;

static bool is_reserved_word(StrView s) {
    switch (lookup_keyword(s)) {
        case KW_IMPORT: case KW_STRUCT: case KW_CLASS: case KW_ENUM: case KW_PROTOCOL: case KW_EXTENSION:
        case KW_FUNC: case KW_INIT: case KW_DEINIT: case KW_SUBSCRIPT: case KW_VAR: case KW_LET: case KW_TYPEALIAS:
        case KW_ASSOCIATEDTYPE: case KW_PRECEDENCEGROUP: case KW_OPERATOR: case KW_CASE: case KW_IF: case KW_ELSE:
        case KW_GUARD: case KW_SWITCH: case KW_DEFAULT: case KW_FOR: case KW_IN: case KW_WHILE: case KW_REPEAT:
        case KW_DO: case KW_CATCH: case KW_DEFER: case KW_RETURN: case KW_THROW: case KW_THROWS: case KW_RETHROWS:
        case KW_BREAK: case KW_CONTINUE: case KW_FALLTHROUGH: case KW_WHERE: case KW_AS: case KW_IS: case KW_TRY:
        case KW_INOUT: case KW_SUPER: case KW_SELF: case KW_SELF_UPPER: case KW_ANY_UPPER: case KW_TRUE:
        case KW_FALSE: case KW_NIL: case KW_PUBLIC: case KW_PRIVATE: case KW_FILEPRIVATE: case KW_INTERNAL:
        case KW_STATIC:
            return true;
        default:
            return false;
    }
}

static bool is_one_of(StrView s, const char *const *words) {
    for (; *words; words++) {
        if (sv_eq_cstr(s, *words)) return true;
    }
    return false;
}
#define ONE_OF(s, ...) is_one_of((s), (const char *const[]){ __VA_ARGS__, NULL })

static bool is_digit(char c) { return c >= '0' && c <= '9'; }

static bool is_name_char(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || c == '$' || is_digit(c) ||
           (unsigned char)c >= 0x80;
}

static bool is_operator_char(char c) { return c != '\0' && strchr("/=-+!*%<>&|^~?.", c) != NULL; }

static bool is_plain_name(StrView s) {
    if (s.len == 0 || is_digit(s.ptr[0])) return false;
    for (uint32_t i = 0; i < s.len; i++) {
        if (!is_name_char(s.ptr[i])) return false;
    }
    return true;
}

/* An operator used as a name. Outside ASCII only the lexer can tell. */
static bool is_operator_name(StrView s) {
    if (s.len == 0 || (unsigned char)s.ptr[0] < 0x80) return s.len > 0 && is_operator_char(s.ptr[0]);
    char first[8] = { 0 };
    uint32_t n = 1;
    while (n < s.len && n < 4 && ((unsigned char)s.ptr[n] & 0xC0) == 0x80) n++;
    memcpy(first, s.ptr, n);
    Lexer lex;
    lexer_init(&lex, first, n);
    return lexer_next(&lex).kind == TOK_OP;
}

/* `$0`: a closure argument. */
static bool is_closure_arg(StrView s) {
    if (s.len < 2 || s.ptr[0] != '$') return false;
    for (uint32_t i = 1; i < s.len; i++) {
        if (!is_digit(s.ptr[i])) return false;
    }
    return true;
}

static bool is_declared_dollar(const Printer *p, StrView s) {
    for (uint32_t i = 0; i < p->dollar_count; i++) {
        if (sv_eq(p->dollar[i], s)) return true;
    }
    return false;
}

static void note_declared_dollar(Printer *p, StrView s) {
    if (p->keep_dollar || is_declared_dollar(p, s)) return;
    if (p->dollar_count == p->dollar_cap) {
        uint32_t cap = p->dollar_cap ? p->dollar_cap * 2 : 16;
        StrView *grown = realloc(p->dollar, cap * sizeof(*grown));
        if (!grown) {
            fail(p, "out of memory");
            return;
        }
        p->dollar = grown;
        p->dollar_cap = cap;
    }
    p->dollar[p->dollar_count++] = s;
}

/* Source may use the `$x` of a property wrapper, but it cannot declare one. So a `$` name is respelled if the tree
   declares it, or if ds_fresh made it. */
static bool is_respelled(const Printer *p, StrView s) {
    if (p->keep_dollar || s.len < 2 || s.ptr[0] != '$' || is_closure_arg(s)) return false;
    return sv_starts_with_cstr(s, "$__") || is_declared_dollar(p, s);
}

static bool needs_backticks(StrView s, NameUse use) {
    if (!is_plain_name(s)) return !((use == NAME_MEMBER || use == NAME_TYPE) && s.len > 0 &&
                                    (is_digit(s.ptr[0]) || s.ptr[0] == '-'));
    if (!is_reserved_word(s)) return false;
    switch (use) {
        case NAME_REF: return !ONE_OF(s, "self", "Self", "Any", "init", "super");
        case NAME_DECL: return !ONE_OF(s, "self");
        case NAME_LABEL: return ONE_OF(s, "inout", "var", "let");
        case NAME_TYPE: return !ONE_OF(s, "Self", "Any", "class");
        case NAME_PARAM: case NAME_MEMBER: return false;
    }
    return false;
}

static void put_name(Printer *p, StrView s, bool backticked, NameUse use) {
    if (s.len == 0) {
        fail(p, "a name is missing");
        return;
    }
    if (s.ptr[0] == '`') { /* some labels are kept as written */
        put_sv(p, s);
        return;
    }
    if (s.ptr[0] == '$' && s.len > 1 && !is_closure_arg(s) && !backticked) {
        if ((use == NAME_DECL || use == NAME_PARAM) && !sv_starts_with_cstr(s, "$__")) note_declared_dollar(p, s);
        if (is_respelled(p, s)) {
            put(p, p->prefix);
            s = sv_make(s.ptr + 1, s.len - 1);
        }
        put_sv(p, s);
        return;
    }
    if (sv_starts_with_cstr(s, p->prefix)) p->clash = true;
    bool ticks = backticked || needs_backticks(s, use);
    if (ticks) put(p, "`");
    put_sv(p, s);
    if (ticks) put(p, "`");
}

static void put_ident(Printer *p, AstIdent id, NameUse use) { put_name(p, id.name, id.backticked, use); }

/* Text kept as written, except that the generated names in it are respelled like everywhere else. */
static void put_raw(Printer *p, StrView s, const char *what) {
    if (p->one_line && has_newline(s)) fail(p, "%s with a line break is inside a string interpolation", what);
    uint32_t done = 0;
    for (uint32_t i = 0; i + 1 < s.len; i++) {
        if (s.ptr[i] != '$') continue;
        uint32_t end = i + 1;
        while (end < s.len && is_name_char(s.ptr[end])) end++;
        if (is_respelled(p, sv_make(s.ptr + i, end - i))) {
            put_sv(p, sv_make(s.ptr + done, i - done));
            put(p, p->prefix);
            done = i + 1;
        }
        i = end - 1;
    }
    put_sv(p, sv_make(s.ptr + done, s.len - done));
}

/* ---- Forward declarations ---- */

static void put_expr(Printer *p, const AstExpr *e);
static void put_type(Printer *p, const AstType *t);
static void put_stmt(Printer *p, const AstStmt *s);
static void put_decl(Printer *p, const AstDecl *d);
static void put_pattern(Printer *p, const AstPattern *pat);
static void put_block(Printer *p, AstStmt *const *body, uint32_t count);
static void put_stmts(Printer *p, AstStmt *const *body, uint32_t count);
static void put_if_config(Printer *p, const AstIfConfigClause *clauses, uint32_t count, bool is_chain);

/* ---- Attributes ---- */

static void put_attr(Printer *p, const AstAttr *a) {
    if (a->name.len == 0) {
        fail(p, "an attribute has no name");
        return;
    }
    if (a->name.ptr[0] != '@') put(p, "@");
    put_raw(p, a->name, "an attribute");
    if (a->has_args && a->raw_args.len == 0) fail(p, "the arguments of an attribute are missing");
    if (a->has_args) put_raw(p, a->raw_args, "an attribute");
}

static void put_attrs(Printer *p, AstAttrList attrs) {
    for (uint32_t i = 0; i < attrs.count; i++) {
        put_attr(p, &attrs.items[i]);
        put(p, " ");
    }
}

/* ---- Types ---- */

typedef enum TypeLevel {
    TYPE_WHOLE,         /* anything goes */
    TYPE_IN_COMPOSITION,
    TYPE_BEFORE_SUFFIX, /* `?`, `.Type`, `.Member` */
} TypeLevel;

static bool type_stands_alone(const AstType *t) {
    switch (t->kind) {
        case TYPE_NAMED: case TYPE_OPTIONAL: case TYPE_IUO: case TYPE_ARRAY: case TYPE_DICT: case TYPE_INLINE_ARRAY:
        case TYPE_TUPLE: case TYPE_METATYPE: case TYPE_SELF: case TYPE_ANY:
            return true;
        default:
            return false;
    }
}

static void put_type_at(Printer *p, const AstType *t, TypeLevel level) {
    if (!t) {
        fail(p, "a type is missing");
        return;
    }
    bool bare = level == TYPE_WHOLE || type_stands_alone(t) ||
                (level == TYPE_IN_COMPOSITION && t->kind == TYPE_SUPPRESSED);
    if (!bare) put(p, "(");
    put_type(p, t);
    if (!bare) put(p, ")");
}

/* What the parser leaves out of the tree can still be seen in the source next to a name. That is only looked at if the
   place of the name has its length: the name then points into the source, which ends with a NUL. */
static bool is_in_source(AstIdent name) {
    uint32_t ticks = name.loc.len - name.name.len;
    return name.name.len > 0 && name.loc.offset > 0 && (ticks == 0 || (ticks == 2 && name.backticked));
}

static const char *text_behind(AstIdent name) {
    if (!is_in_source(name)) return "";
    return name.name.ptr + name.name.len + (name.loc.len > name.name.len ? 1 : 0);
}

/* `a.Kit::b` is a member `b` in the tree, without `Kit`. `from`: a place in front of the selector. */
static void put_lost_selector(Printer *p, AstIdent name, uint32_t from) {
    if (!is_in_source(name) || from == 0 || from >= name.loc.offset) return;
    const char *end = name.name.ptr - (name.loc.len > name.name.len ? 1 : 0), *c = end;
    const char *limit = end - (name.loc.offset - from);
    while (c > limit && (c[-1] == ' ' || c[-1] == '\n')) c--;
    if (c - limit < 3 || c[-1] != ':' || c[-2] != ':') return;
    end = c;
    c -= 2;
    while (c > limit && (is_name_char(c[-1]) || c[-1] == '`')) c--;
    if (end - c < 3) fail(p, "a module selector that cannot be read");
    put_n(p, c, (size_t)(end - c));
}

static void put_type_args(Printer *p, AstType *const *args, uint32_t count) {
    put(p, "<");
    if (count == 0) put(p, " "); /* `<>` would be an operator */
    for (uint32_t i = 0; i < count; i++) {
        if (i > 0) put(p, ", ");
        put_type(p, args[i]);
    }
    put(p, ">");
}

static bool is_empty_list(const char *c) {
    if (*c++ != '<') return false;
    while (*c == ' ') c++;
    return *c == '>';
}

static void put_named_type(Printer *p, const AstType *t) {
    const AstType *base = t->as.named.base;
    if (base) {
        put_type_at(p, base, TYPE_BEFORE_SUFFIX);
        bool selector = base->kind == TYPE_NAMED && base->as.named.name.is_module;
        put(p, selector ? "::" : ".");
        if (!selector) put_lost_selector(p, t->as.named.name, base->loc.offset);
    }
    put_ident(p, t->as.named.name, NAME_TYPE);
    if (t->as.named.generic_arg_count > 0) {
        put_type_args(p, t->as.named.generic_args, t->as.named.generic_arg_count);
    } else if (is_empty_list(text_behind(t->as.named.name))) {
        put(p, "< >"); /* a type with a parameter pack */
    }
}

static void put_tuple_type(Printer *p, const AstType *t) {
    put(p, "(");
    for (uint32_t i = 0; i < t->as.tuple.elem_count; i++) {
        const AstTupleTypeElem *e = &t->as.tuple.elems[i];
        if (i > 0) put(p, ", ");
        if (e->label.len > 0) {
            put_name(p, e->label, false, NAME_LABEL);
            put(p, ": ");
        }
        put_type(p, e->type);
    }
    put(p, ")");
}

static void put_effects(Printer *p, bool is_async, const char *throws_word, const AstType *error) {
    if (is_async) put(p, " async");
    if (throws_word) {
        put(p, " ");
        put(p, throws_word);
    } else if (error) {
        fail(p, "an error type without `throws`");
    }
    if (error) {
        put(p, "(");
        put_type(p, error);
        put(p, ")");
    }
}

static void put_type_prefix(Printer *p, const AstType *t, bool in_inheritance) {
    StrView spec = t->as.attributed.specifier;
    if (in_inheritance) put_attrs(p, t->as.attributed.attrs); /* `@unchecked nonisolated P` */
    /* a node that no parser made may have only the first */
    const StrView *words = t->as.attributed.specifier_count > 0 ? t->as.attributed.specifiers : &spec;
    uint32_t count = t->as.attributed.specifier_count > 0 ? t->as.attributed.specifier_count : spec.len > 0;
    for (uint32_t i = 0; i < count; i++) {
        put_sv(p, words[i]);
        if (sv_eq_cstr(words[i], "nonisolated") && !in_inheritance) put(p, "(nonsending)");
        put(p, " ");
    }
    if (!in_inheritance) put_attrs(p, t->as.attributed.attrs);
}

static void put_function_type(Printer *p, const AstType *t) {
    put(p, "(");
    for (uint32_t i = 0; i < t->as.func.param_count; i++) {
        if (i > 0) put(p, ", ");
        const StrView label = t->as.func.labels ? t->as.func.labels[i] : sv_empty();
        if (label.len > 0) {
            if (!sv_eq_cstr(label, "_")) put(p, "_ ");
            put_name(p, label, false, NAME_LABEL);
            put(p, ": ");
        }
        put_type(p, t->as.func.params[i]);
        if (t->as.func.params[i] && t->as.func.params[i]->is_variadic) put(p, "...");
    }
    put(p, ")");
    put_effects(p, t->as.func.is_async, t->as.func.is_throws ? "throws" : NULL, t->as.func.throws_type);
    put(p, " -> ");
    put_type(p, t->as.func.ret_type);
}

static void put_composition(Printer *p, const AstType *t) {
    if (t->as.comp.type_count == 0) fail(p, "an empty composition of types");
    for (uint32_t i = 0; i < t->as.comp.type_count; i++) {
        const AstType *part = t->as.comp.types[i];
        if (i > 0) put(p, " & ");
        bool is_optional = part && (part->kind == TYPE_OPTIONAL || part->kind == TYPE_IUO);
        if (is_optional) put(p, "("); /* a `?` at the end would belong to the whole */
        put_type_at(p, part, TYPE_IN_COMPOSITION);
        if (is_optional) put(p, ")");
    }
}

/* After `any` and `some` a `?` would belong to the whole. */
static void put_constraint(Printer *p, const AstType *t) {
    bool bare = t && (t->kind == TYPE_COMPOSITION || t->kind == TYPE_SUPPRESSED ||
                      (type_stands_alone(t) && t->kind != TYPE_OPTIONAL && t->kind != TYPE_IUO));
    if (!bare) put(p, "(");
    put_type(p, t);
    if (!bare) put(p, ")");
}

static void put_attributed_type(Printer *p, const AstType *t, bool in_inheritance) {
    const AstType *inner = t->as.attributed.inner;
    if (in_inheritance && inner && inner->kind == TYPE_ATTRIBUTED) {
        put_type_prefix(p, t, true);
        put_attributed_type(p, inner, true);
        return;
    }
    put_type_prefix(p, t, in_inheritance);
    bool bare = inner && inner->kind != TYPE_ATTRIBUTED; /* `inout P & Q` is `inout (P & Q)` */
    if (!bare) put(p, "(");
    put_type(p, inner);
    if (!bare) put(p, ")");
}

static void put_type(Printer *p, const AstType *t) {
    if (!t) {
        fail(p, "a type is missing");
        return;
    }
    if (p->why) return;
    switch (t->kind) {
        case TYPE_ERROR: fail(p, "a type that did not parse"); return;
        case TYPE_NAMED: put_named_type(p, t); return;
        case TYPE_OPTIONAL: put_type_at(p, t->as.unary.inner, TYPE_BEFORE_SUFFIX); put(p, "?"); return;
        case TYPE_IUO: put_type_at(p, t->as.unary.inner, TYPE_BEFORE_SUFFIX); put(p, "!"); return;
        case TYPE_ARRAY: put(p, "["); put_type(p, t->as.unary.inner); put(p, "]"); return;
        case TYPE_DICT:
            put(p, "[");
            put_type(p, t->as.dict.key);
            put(p, ": ");
            put_type(p, t->as.dict.value);
            put(p, "]");
            return;
        case TYPE_INLINE_ARRAY:
            put(p, "[");
            put_expr(p, t->as.inline_array.count_expr);
            put(p, " of ");
            put_type(p, t->as.inline_array.elem_type);
            put(p, "]");
            return;
        case TYPE_TUPLE: put_tuple_type(p, t); return;
        case TYPE_FUNC: put_function_type(p, t); return;
        case TYPE_OPAQUE: put(p, "some "); put_constraint(p, t->as.unary.inner); return;
        case TYPE_EXISTENTIAL: put(p, "any "); put_constraint(p, t->as.unary.inner); return;
        case TYPE_COMPOSITION: put_composition(p, t); return;
        case TYPE_ATTRIBUTED: put_attributed_type(p, t, false); return;
        case TYPE_METATYPE:
            put_type_at(p, t->as.metatype.base, TYPE_BEFORE_SUFFIX);
            put(p, t->as.metatype.is_protocol ? ".Protocol" : ".Type");
            return;
        case TYPE_SUPPRESSED: {
            const AstType *inner = t->as.unary.inner;
            bool bare = inner && inner->kind != TYPE_OPTIONAL && inner->kind != TYPE_IUO;
            put(p, "~");
            put_type_at(p, inner, bare ? TYPE_BEFORE_SUFFIX : TYPE_WHOLE);
            if (!bare) fail(p, "an optional type after `~`");
            return;
        }
        case TYPE_PACK_EXPANSION: put(p, "repeat "); put_type(p, t->as.unary.inner); return;
        case TYPE_PACK_ELEMENT: put(p, "each "); put_type_at(p, t->as.unary.inner, TYPE_BEFORE_SUFFIX); return;
        case TYPE_SELF: put(p, "Self"); return;
        case TYPE_ANY: put(p, "Any"); return;
    }
    fail(p, "an unknown kind of type");
}

/* ---- Operators ---- */

/* How tightly the operators of the standard library bind, 0 for all others. */
enum { BIND_ASSIGN = 1, BIND_ARROW, BIND_TERNARY, BIND_OR, BIND_AND, BIND_COMPARE, BIND_COALESCE, BIND_CAST, BIND_RANGE,
       BIND_ADD, BIND_MULTIPLY, BIND_SHIFT };

static int binary_strength(StrView op) {
    if (ONE_OF(op, "->")) return BIND_ARROW;
    if (ONE_OF(op, "||")) return BIND_OR;
    if (ONE_OF(op, "&&")) return BIND_AND;
    if (ONE_OF(op, "==", "!=", "<", ">", "<=", ">=", "===", "!==", "~=")) return BIND_COMPARE;
    if (ONE_OF(op, "??")) return BIND_COALESCE;
    if (ONE_OF(op, "...", "..<")) return BIND_RANGE;
    if (ONE_OF(op, "+", "-", "|", "^", "&+", "&-")) return BIND_ADD;
    if (ONE_OF(op, "*", "/", "%", "&", "&*")) return BIND_MULTIPLY;
    if (ONE_OF(op, "<<", ">>", "&<<", "&>>")) return BIND_SHIFT;
    return 0;
}

static bool is_operator_expr(const AstExpr *e) {
    return e->kind == EXPR_BINARY || e->kind == EXPR_ASSIGN || e->kind == EXPR_TERNARY || e->kind == EXPR_CAST;
}

static int strength(const Printer *p, const AstExpr *e) {
    if (p->own_operators) return 0;
    switch (e->kind) {
        case EXPR_BINARY: return binary_strength(e->as.op_expr.op);
        case EXPR_ASSIGN: return BIND_ASSIGN;
        case EXPR_TERNARY: return BIND_TERNARY;
        case EXPR_CAST: return BIND_CAST;
        default: return 0;
    }
}

static bool groups_right(int bind) {
    return bind == BIND_ASSIGN || bind == BIND_ARROW || bind == BIND_TERNARY || bind == BIND_COALESCE;
}

static bool groups_left(int bind) {
    return bind == BIND_OR || bind == BIND_AND || bind == BIND_ADD || bind == BIND_MULTIPLY;
}

/* Does the text of `e` end in the type of a cast? The type would swallow a `<` or `&` that follows. */
static bool ends_in_type(const AstExpr *e) {
    for (;;) {
        if (e->kind == EXPR_CAST) return true;
        if (e->kind == EXPR_BINARY || e->kind == EXPR_ASSIGN) e = e->as.op_expr.rhs;
        else if (e->kind == EXPR_TERNARY) e = e->as.ternary.else_expr;
        else return false;
        if (!e) return false;
    }
}

static bool is_marker(const AstExpr *e) {
    return e->kind == EXPR_TRY || e->kind == EXPR_AWAIT || e->kind == EXPR_UNSAFE;
}

static bool is_statement_expr(const AstExpr *e) {
    return e->kind == EXPR_IF || e->kind == EXPR_SWITCH || e->kind == EXPR_DO;
}

/* `yield x`, `discard self`: kept as a call at the location of the word. */
static bool is_word_call(const AstExpr *e) {
    if (e->kind != EXPR_CALL || e->as.call.arg_count != 1 || e->as.call.trailer_count > 0) return false;
    const AstExpr *callee = e->as.call.callee;
    const AstCallArg *arg = &e->as.call.args[0];
    return callee->kind == EXPR_IDENT && !callee->as.ident.backticked && arg->label.len == 0 && arg->value &&
           e->loc.offset == callee->loc.offset && arg->loc.offset > e->loc.offset &&
           ONE_OF(callee->as.ident.name, "yield", "then", "discard", "using", "borrow", "_borrow", "inout");
}

static bool is_simple_type_expr(const AstExpr *e) {
    const AstType *t = e->as.type_expr.type;
    return t && type_stands_alone(t);
}

/* Can `e` be followed by `.member` or `(...)`, and preceded by a prefix operator, without parentheses? */
static bool is_postfix_expr(const AstExpr *e) {
    switch (e->kind) {
        case EXPR_INT: case EXPR_FLOAT: case EXPR_STRING: case EXPR_STRING_INTERP: case EXPR_REGEX: case EXPR_BOOL:
        case EXPR_NIL: case EXPR_IMPLICIT_MEMBER: case EXPR_SELF: case EXPR_SUPER: case EXPR_WILDCARD:
        case EXPR_MEMBER: case EXPR_OPTIONAL_CHAIN: case EXPR_FORCE_UNWRAP: case EXPR_SUBSCRIPT:
        case EXPR_SPECIALIZE: case EXPR_POSTFIX: case EXPR_CLOSURE: case EXPR_TUPLE: case EXPR_ARRAY: case EXPR_DICT:
        case EXPR_KEYPATH: case EXPR_POUND_EXPR: case EXPR_IF_CONFIG: case EXPR_TYPE: case EXPR_ERROR:
        case EXPR_IDENT: /* an operator gets its own parentheses */
            return true;
        case EXPR_CALL: return !is_word_call(e);
        default: return false;
    }
}

static void put_in_parens(Printer *p, const AstExpr *e) {
    put(p, "(");
    put_expr(p, e);
    put(p, ")");
}

static bool operand_needs_parens(const Printer *p, const AstExpr *parent, StrView op, const AstExpr *e, bool is_left) {
    bool takes_statement = !is_left && (parent->kind == EXPR_ASSIGN || parent->kind == EXPR_TERNARY);
    if (is_marker(e) || is_statement_expr(e)) return !takes_statement;
    if (e->kind == EXPR_SPECIALIZE) return !sv_eq_cstr(op, "&"); /* `A<B> & C` is a type */
    if (e->kind == EXPR_REPEAT || is_word_call(e)) return true;
    if (!is_operator_expr(e)) return false;
    int outer = strength(p, parent), inner = strength(p, e);
    if (outer == 0 || inner == 0) return true;
    if (is_left && ends_in_type(e) && op.len > 0 && (op.ptr[0] == '<' || sv_eq_cstr(op, "&"))) return true;
    if (is_left && (e->kind == EXPR_ASSIGN || e->kind == EXPR_TERNARY)) return true;
    if (inner != outer) return inner < outer;
    return is_left ? !groups_left(outer) : !groups_right(outer);
}

static void put_operand(Printer *p, const AstExpr *parent, StrView op, const AstExpr *e, bool is_left) {
    if (!e) {
        fail(p, "an operand is missing");
        return;
    }
    if (operand_needs_parens(p, parent, op, e, is_left)) put_in_parens(p, e);
    else put_expr(p, e);
}

static void put_binary(Printer *p, const AstExpr *e) {
    StrView op = e->as.op_expr.op;
    if (op.len == 0) fail(p, "an operator is missing");
    if (sv_eq_cstr(op, "->") && e->loc.len > 2) fail(p, "the effects of a function type used as a value are not in the tree");
    put_operand(p, e, op, e->as.op_expr.lhs, true);
    put(p, " ");
    put_sv(p, op);
    put(p, " ");
    put_operand(p, e, op, e->as.op_expr.rhs, false);
}

static void put_ternary(Printer *p, const AstExpr *e) {
    put_operand(p, e, sv_empty(), e->as.ternary.cond, true);
    put(p, " ? ");
    put_expr(p, e->as.ternary.then_expr);
    put(p, " : ");
    put_operand(p, e, sv_empty(), e->as.ternary.else_expr, false);
}

static void put_cast(Printer *p, const AstExpr *e) {
    const AstExpr *value = e->as.cast.expr;
    /* `x as Any as? T` and `if ... as T` need no parentheses, and the latter may have none */
    if (value && (value->kind == EXPR_CAST || is_statement_expr(value))) put_expr(p, value);
    else put_operand(p, e, sv_empty(), value, true);
    put(p, " ");
    put_sv(p, e->as.cast.op);
    put(p, " ");
    put_type(p, e->as.cast.type);
}

static void put_prefix(Printer *p, const AstExpr *e) {
    StrView op = e->as.op_expr.op;
    const AstExpr *operand = e->as.op_expr.rhs;
    if (op.len == 0 || !operand) {
        fail(p, "a prefix operator without an operand");
        return;
    }
    put_sv(p, op);
    size_t start = p->len;
    if (is_postfix_expr(operand)) put_expr(p, operand);
    else put_in_parens(p, operand);
    if (p->why || start == p->len) return;
    /* the operator must not grow */
    char first = p->text[start];
    bool grows = first == '.' ? memchr(op.ptr, '.', op.len) != NULL : is_operator_char(first);
    if (grows) {
        insert_at(p, start, "(");
        put(p, ")");
    }
}

/* ---- Expressions with suffixes ---- */

/* `next`: the first character of what follows `e`, or 'o' for a postfix operator, 'i' for a `#if` around members. */
static bool suffix_needs_parens(const AstExpr *e, char next) {
    if (!is_postfix_expr(e)) return true;
    switch (e->kind) {
        case EXPR_KEYPATH: return next != 'i';
        case EXPR_IF_CONFIG: return next != '.' && next != 'i' && next != '?';
        case EXPR_POSTFIX: return next != '.' || memchr(e->as.op_expr.op.ptr, '.', e->as.op_expr.op.len) != NULL;
        case EXPR_SPECIALIZE: return next == 'o';
        case EXPR_WILDCARD: return true;
        case EXPR_POUND_EXPR:
            return next == '<' || next == '{' || (next == '(' && e->as.pound.arg_count + e->as.pound.trailer_count == 0);
        default: return false;
    }
}

static void put_base(Printer *p, const AstExpr *e, char next) {
    if (!e) {
        fail(p, "a base is missing");
        return;
    }
    if (suffix_needs_parens(e, next)) put_in_parens(p, e);
    else put_expr(p, e);
}

static void put_member(Printer *p, const AstExpr *e) {
    const AstExpr *base = e->as.member.base;
    AstIdent name = e->as.member.member;
    bool index_of_number = base && base->kind == EXPR_INT && name.name.len > 0 && is_digit(name.name.ptr[0]);
    if (index_of_number && !p->in_if_directive) put_in_parens(p, base);
    else put_base(p, base, '.');
    bool selector = base && base->kind == EXPR_IDENT && base->as.ident.is_module;
    put(p, selector ? "::" : ".");
    if (!selector) put_lost_selector(p, name, e->loc.offset);
    put_ident(p, name, NAME_MEMBER);
}

/* `f<Int>` */
static void put_specialization(Printer *p, const AstExpr *e) {
    put_type_args(p, e->as.specialize.type_args, e->as.specialize.type_arg_count);
}

static void put_arg_value(Printer *p, const AstExpr *e) {
    if (e->kind == EXPR_IDENT && is_operator_name(e->as.ident.name)) put_sv(p, e->as.ident.name);
    else put_expr(p, e);
}

static void put_args(Printer *p, const AstCallArg *args, uint32_t count) {
    bool names_only = count > 0 && !args[0].value; /* `f(a:b:)` */
    for (uint32_t i = 0; i < count; i++) {
        if ((args[i].value == NULL) != names_only) {
            fail(p, "an argument has no value");
            return;
        }
        if (i > 0 && !names_only) put(p, ", ");
        if (args[i].label.len > 0) {
            put_name(p, args[i].label, false, NAME_LABEL);
            put(p, names_only ? ":" : ": ");
        } else if (names_only) {
            fail(p, "a label is missing in a compound name");
        }
        if (!names_only) put_arg_value(p, args[i].value);
    }
}

static void put_trailing_closure(Printer *p, StrView label, const AstExpr *closure, bool is_first) {
    if (!closure || closure->kind != EXPR_CLOSURE || (is_first ? label.len > 0 : label.len == 0)) {
        fail(p, "a trailing closure that cannot be written as one");
        return;
    }
    put(p, " ");
    if (!is_first) {
        put_name(p, label, false, NAME_LABEL);
        put(p, ": ");
    }
    put_expr(p, closure);
}

static void put_trailing_closures(Printer *p, const AstTrailingClosure *trailers, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) put_trailing_closure(p, trailers[i].label, trailers[i].closure, i == 0);
}

/* The parser adds the closures behind `a[i] { ... }` to the arguments of the subscript. Returns how many arguments
   are inside the brackets. */
static uint32_t args_in_brackets(const AstExpr *e) {
    const AstCallArg *args = e->as.call.args;
    for (uint32_t i = e->as.call.arg_count; i-- > 0;) {
        if (!args[i].value || args[i].value->kind != EXPR_CLOSURE) break;
        if (args[i].label.len == 0) return i;
    }
    return e->as.call.arg_count;
}

/* A literal, or a call that already has its closure: `{` right behind it starts something new. */
static bool rejects_closure(const AstExpr *callee) {
    switch (callee->kind) {
        case EXPR_INT: case EXPR_FLOAT: case EXPR_STRING: case EXPR_STRING_INTERP: case EXPR_REGEX: case EXPR_BOOL:
        case EXPR_NIL: case EXPR_TUPLE: case EXPR_CLOSURE: case EXPR_IF_CONFIG:
            return true;
        case EXPR_CALL: return callee->as.call.trailer_count > 0;
        case EXPR_SUBSCRIPT: return args_in_brackets(callee) < callee->as.call.arg_count;
        case EXPR_IDENT: return ONE_OF(callee->as.ident.name, "unsafe", "init");
        default: return false;
    }
}

static void put_call(Printer *p, const AstExpr *e) {
    const AstExpr *callee = e->as.call.callee;
    if (!callee) {
        fail(p, "a call without a callee");
        return;
    }
    if (is_word_call(e)) {
        put_sv(p, callee->as.ident.name);
        put(p, " ");
        put_expr(p, e->as.call.args[0].value);
        return;
    }
    bool parens = e->as.call.arg_count > 0 || e->as.call.trailer_count == 0 || rejects_closure(callee);
    put_base(p, callee, parens ? '(' : '{');
    if (parens) {
        put(p, "(");
        put_args(p, e->as.call.args, e->as.call.arg_count);
        put(p, ")");
    }
    put_trailing_closures(p, e->as.call.trailers, e->as.call.trailer_count);
}

static void put_subscript(Printer *p, const AstExpr *e) {
    uint32_t inside = args_in_brackets(e);
    if (e->as.call.trailer_count > 0) fail(p, "a subscript with separate trailing closures");
    put_base(p, e->as.call.callee, '[');
    put(p, "[");
    put_args(p, e->as.call.args, inside);
    put(p, "]");
    for (uint32_t i = inside; i < e->as.call.arg_count; i++) {
        put_trailing_closure(p, e->as.call.args[i].label, e->as.call.args[i].value, i == inside);
    }
}

static void put_pound(Printer *p, const AstExpr *e) {
    StrView name = e->as.pound.name;
    if (e->as.pound.expansion) {
        put(p, "(");
        put_expr(p, e->as.pound.expansion);
        put(p, ")");
        return;
    }
    if (sv_eq_cstr(name, "#keyPath")) {
        fail(p, "the argument of `%.*s` is not in the tree", (int)name.len, name.ptr);
        return;
    }
    if (name.len == e->loc.len && *text_behind((AstIdent){ .name = name, .loc = e->loc }) == '<') {
        fail(p, "the generic arguments of a macro are not in the tree");
    }
    if (name.len == 0 || name.ptr[0] != '#') put(p, "#");
    put_sv(p, name);
    if (e->as.pound.arg_count > 0 || sv_eq_cstr(name, "#sourceLocation")) {
        put(p, "(");
        put_args(p, e->as.pound.args, e->as.pound.arg_count);
        put(p, ")");
    }
    put_trailing_closures(p, e->as.pound.trailers, e->as.pound.trailer_count);
}

static bool contains(StrView s, const char *part) {
    size_t n = strlen(part);
    for (size_t i = 0; i + n <= s.len; i++) {
        if (memcmp(s.ptr + i, part, n) == 0) return true;
    }
    return false;
}

static void put_key_path_component(Printer *p, const AstKeyPathComp *c, StrView raw) {
    uintptr_t start = (uintptr_t)raw.ptr, name = (uintptr_t)c->name.name.ptr;
    switch (c->kind) {
        case KEYPATH_MEMBER:
            put(p, ".");
            if (name > start && name < start + raw.len && name - start < c->name.loc.offset) {
                put_lost_selector(p, c->name, c->name.loc.offset - (uint32_t)(name - start));
            }
            put_ident(p, c->name, NAME_MEMBER);
            return;
        case KEYPATH_SUBSCRIPT: put(p, "["); put_args(p, c->args, c->arg_count); put(p, "]"); return;
        case KEYPATH_CALL: put(p, "("); put_args(p, c->args, c->arg_count); put(p, ")"); return;
        case KEYPATH_SPECIALIZE: put_type_args(p, c->type_args, c->type_arg_count); return;
        case KEYPATH_OPTIONAL_CHAIN: put(p, "?"); return;
        case KEYPATH_FORCE_UNWRAP: put(p, "!"); return;
    }
    fail(p, "an unknown component of a key path");
}

static void put_key_path(Printer *p, const AstExpr *e) {
    StrView raw = e->as.keypath.path_raw;
    put(p, "\\");
    if (e->as.keypath.root_type) put_type_at(p, e->as.keypath.root_type, TYPE_BEFORE_SUFFIX);
    if (e->as.keypath.comp_count == 0) {
        if (!e->as.keypath.root_type && raw.len == 0) fail(p, "an empty key path");
        put_raw(p, raw, "a key path");
        return;
    }
    /* `\T.?.x` and `\T?.x` differ, and so do `\T.[0]` and a subscript on nothing */
    AstKeyPathCompKind first = e->as.keypath.comps[0].kind;
    bool is_mark = first == KEYPATH_OPTIONAL_CHAIN || first == KEYPATH_FORCE_UNWRAP;
    if (is_mark && raw.len == 0) fail(p, "a key path that starts with `?` or `!`");
    if (first != KEYPATH_MEMBER && (raw.len == 0 || raw.ptr[0] == '.')) put(p, ".");
    for (uint32_t i = 0; i < e->as.keypath.comp_count; i++) {
        if (i > 0 && e->as.keypath.comps[i].after_dot) put(p, ".");
        put_key_path_component(p, &e->as.keypath.comps[i], raw);
    }
}

/* ---- Strings ---- */

/* A whole literal starts and ends with a quote, the pieces around interpolations with parentheses. */
static bool is_string_piece(StrView s, bool is_first, bool is_last) {
    uint32_t start = 0, end = s.len;
    while (is_first && start < s.len && s.ptr[start] == '#') start++;
    while (is_last && end > start && s.ptr[end - 1] == '#') end--;
    if (end < start + 1 + (is_first && is_last)) return false;
    return s.ptr[start] == (is_first ? '"' : ')') && s.ptr[end - 1] == (is_last ? '"' : '(');
}

static void put_interpolated(Printer *p, const AstExpr *e) {
    /* `\(x, format: y)` is kept as a call at the location of its first argument */
    const AstExpr *callee = e->kind == EXPR_CALL ? e->as.call.callee : NULL;
    if (callee && callee->kind == EXPR_IDENT && e->as.call.trailer_count == 0 && e->as.call.arg_count > 0 &&
        sv_eq_cstr(callee->as.ident.name, "appendInterpolation") && callee->loc.offset == e->loc.offset) {
        put_args(p, e->as.call.args, e->as.call.arg_count);
    } else {
        put_expr(p, e);
    }
}

static void put_interpolation(Printer *p, const AstExpr *e) {
    uint32_t count = e->as.interp.part_count;
    if (count < 3 || count % 2 == 0) {
        fail(p, "an interpolated string without its pieces");
        return;
    }
    p->one_line++;
    for (uint32_t i = 0; i < count && !p->why; i++) {
        const AstExpr *part = e->as.interp.parts[i];
        if (i % 2 == 1) {
            put_interpolated(p, part);
        } else if (part->kind == EXPR_STRING && is_string_piece(part->as.lit, i == 0, i + 1 == count)) {
            put_sv(p, part->as.lit);
        } else {
            fail(p, "an interpolated string with an unexpected piece");
        }
    }
    p->one_line--;
}

/* ---- Closures ---- */

static bool is_plain_closure_param(const AstClosureParam *c) {
    return c->attrs.count == 0 && !c->type && c->second_name.name.len == 0 && !c->is_variadic &&
           (c->first_name.backticked || !is_reserved_word(c->first_name.name));
}

static void put_closure_param_name(Printer *p, AstIdent name) {
    if (is_declared_dollar(p, name.name)) fail(p, "a closure parameter and a declaration share a `$` name");
    put_ident(p, name, NAME_LABEL);
}

static void put_closure_param(Printer *p, const AstClosureParam *c) {
    put_attrs(p, c->attrs);
    if (c->first_name.name.len > 0) put_closure_param_name(p, c->first_name);
    if (c->second_name.name.len > 0) {
        put(p, " ");
        put_closure_param_name(p, c->second_name);
    }
    if (c->type) {
        if (c->first_name.name.len > 0) put(p, ": ");
        put_type(p, c->type);
    } else if (c->first_name.name.len == 0) {
        fail(p, "a closure parameter without name and type");
    }
    if (c->is_variadic) put(p, "...");
}

static const char *reference_word(uint64_t mods) {
    switch (mods) {
        case 0: return "";
        case MOD_WEAK: return "weak ";
        case MOD_UNOWNED: return "unowned ";
        case MOD_UNOWNED_SAFE: return "unowned(safe) ";
        case MOD_UNOWNED_UNSAFE: return "unowned(unsafe) ";
        default: return NULL;
    }
}

static void put_captures(Printer *p, const AstCaptureItem *items, uint32_t count) {
    put(p, " [");
    for (uint32_t i = 0; i < count; i++) {
        const char *word = reference_word(items[i].mods);
        if (i > 0) put(p, ", ");
        if (word) put(p, word);
        else fail(p, "a capture with an unknown modifier");
        put_ident(p, items[i].name, NAME_REF);
        if (items[i].init) {
            put(p, " = ");
            put_expr(p, items[i].init);
        }
    }
    put(p, "]");
}

static void put_closure_header(Printer *p, const AstExpr *e) {
    const AstClosureParam *params = e->as.closure.params;
    uint32_t count = e->as.closure.param_count;
    bool has_effects = e->as.closure.is_async || e->as.closure.is_throws || e->as.closure.ret_type;
    if (e->as.closure.attrs.count + e->as.closure.capture_count + count == 0 && !has_effects) return;
    for (uint32_t i = 0; i < e->as.closure.attrs.count; i++) {
        put(p, " ");
        put_attr(p, &e->as.closure.attrs.items[i]);
    }
    if (e->as.closure.capture_count > 0) put_captures(p, e->as.closure.captures, e->as.closure.capture_count);
    bool plain = count > 0 && !e->as.closure.ret_type;
    for (uint32_t i = 0; i < count; i++) plain &= is_plain_closure_param(&params[i]);
    if (count > 0 || has_effects) {
        put(p, plain ? " " : " (");
        for (uint32_t i = 0; i < count; i++) {
            if (i > 0) put(p, ", ");
            put_closure_param(p, &params[i]);
        }
        if (!plain) put(p, ")");
    }
    put_effects(p, e->as.closure.is_async, e->as.closure.is_throws ? "throws" : NULL, e->as.closure.throws_type);
    if (e->as.closure.ret_type) {
        put(p, " -> ");
        put_type(p, e->as.closure.ret_type);
    }
    put(p, " in");
}

/* The statements of a body behind its `{`, and the `}`. A single short statement stays on the line. */
static void put_closure_body(Printer *p, AstStmt *const *body, uint32_t count) {
    if (count > 0 && p->one_line) {
        put(p, " ");
        put_stmts(p, body, count);
    } else if (count > 0) {
        size_t space = p->len;
        put(p, " ");
        p->indent++;
        put_stmts(p, body, count);
        if (p->why) return;
        size_t length = p->len - space;
        if (count > 1 || length > 90 || memchr(p->text + space, '\n', length)) {
            p->text[space] = '\n';
            for (uint32_t i = 0; i < p->indent; i++) insert_at(p, space + 1, "    ");
            p->indent--;
            new_line(p);
            put(p, "}");
            return;
        }
        p->indent--;
    }
    put(p, " }");
}

static void put_closure(Printer *p, const AstExpr *e) {
    bool in_if = p->in_if_directive, no_braces = p->no_braces;
    p->in_if_directive = p->no_braces = false;
    put(p, "{");
    put_closure_header(p, e);
    put_closure_body(p, e->as.closure.body, e->as.closure.body_count);
    p->in_if_directive = in_if;
    p->no_braces = no_braces;
}

/* ---- All expressions ---- */

static void put_elements(Printer *p, const AstExpr *e) {
    put(p, "[");
    if (e->kind == EXPR_ARRAY) {
        for (uint32_t i = 0; i < e->as.array.elem_count; i++) {
            if (i > 0) put(p, ", ");
            put_expr(p, e->as.array.elems[i]);
        }
    } else {
        if (e->as.dict.elem_count == 0) put(p, ":");
        for (uint32_t i = 0; i < e->as.dict.elem_count; i++) {
            if (i > 0) put(p, ", ");
            put_expr(p, e->as.dict.elems[i].key);
            put(p, ": ");
            put_expr(p, e->as.dict.elems[i].value);
        }
    }
    put(p, "]");
}

/* `copy x`: without a name behind it the word is itself a name. */
static void put_ownership(Printer *p, const char *word, const AstExpr *operand) {
    put(p, word);
    size_t start = p->len;
    bool nested = operand && (operand->kind == EXPR_COPY || operand->kind == EXPR_CONSUME || operand->kind == EXPR_EACH);
    if (operand && (nested || is_postfix_expr(operand))) put_expr(p, operand);
    else fail(p, "the operand of `%s` is not a name", word);
    if (!p->why && (p->len == start || !((is_name_char(p->text[start]) && !is_digit(p->text[start])) || p->text[start] == '`'))) {
        fail(p, "the operand of `%s` is not a name", word);
    }
}

static void put_marked(Printer *p, const char *word, StrView qualifier, const AstExpr *operand) {
    put(p, word);
    put_sv(p, qualifier);
    put(p, " ");
    size_t start = p->len;
    put_expr(p, operand);
    /* `unsafe .x` is a member of a variable named `unsafe` */
    if (!p->why && p->len > start && p->text[start] == '.' && strcmp(word, "unsafe") == 0) {
        insert_at(p, start, "(");
        put(p, ")");
    }
}

static void put_inout(Printer *p, const AstExpr *operand) {
    put(p, "&");
    if (operand && is_postfix_expr(operand)) put_expr(p, operand);
    else put_in_parens(p, operand);
}

static void put_type_expr(Printer *p, const AstExpr *e) {
    bool bare = is_simple_type_expr(e);
    if (!bare) put(p, "(");
    put_type(p, e->as.type_expr.type);
    if (!bare) put(p, ")");
}

static void put_postfix_operator(Printer *p, const AstExpr *e) {
    put_base(p, e->as.op_expr.lhs, 'o');
    if (e->as.op_expr.op.len == 0) fail(p, "an operator is missing");
    put_sv(p, e->as.op_expr.op);
}

static void put_reference(Printer *p, const AstExpr *e) {
    if (is_operator_name(e->as.ident.name)) {
        put(p, "(");
        put_sv(p, e->as.ident.name);
        put(p, ")");
    } else {
        put_ident(p, e->as.ident, NAME_REF);
    }
}

static void put_implicit_member(Printer *p, const AstExpr *e) {
    put(p, ".");
    put_lost_selector(p, e->as.ident, e->loc.offset);
    put_ident(p, e->as.ident, NAME_MEMBER);
}

static void put_expr(Printer *p, const AstExpr *e) {
    if (!e) {
        fail(p, "an expression is missing");
        return;
    }
    if (p->why) return;
    if (e->fold_error) {
        fail(p, "%s", e->fold_error);
        return;
    }
    switch (e->kind) {
        case EXPR_ERROR:
            if (e != p->chain_base) fail(p, "an expression that did not parse");
            return;
        case EXPR_STRING:
            if (!is_string_piece(e->as.lit, true, true)) fail(p, "a string literal without its quotes");
            put_sv(p, e->as.lit);
            return;
        case EXPR_INT: case EXPR_FLOAT: case EXPR_REGEX:
            if (e->as.lit.len == 0) fail(p, "an empty literal");
            put_sv(p, e->as.lit);
            return;
        case EXPR_STRING_INTERP: put_interpolation(p, e); return;
        case EXPR_BOOL: put(p, e->as.bool_val ? "true" : "false"); return;
        case EXPR_NIL: put(p, "nil"); return;
        case EXPR_IDENT: put_reference(p, e); return;
        case EXPR_IMPLICIT_MEMBER: put_implicit_member(p, e); return;
        case EXPR_SELF: put(p, "self"); return;
        case EXPR_SUPER: put(p, "super"); return;
        case EXPR_WILDCARD: put(p, "_"); return;
        case EXPR_MEMBER: put_member(p, e); return;
        case EXPR_OPTIONAL_CHAIN: put_base(p, e->as.unary.inner, '?'); put(p, "?"); return;
        case EXPR_FORCE_UNWRAP: put_base(p, e->as.unary.inner, '!'); put(p, "!"); return;
        case EXPR_CALL: put_call(p, e); return;
        case EXPR_SUBSCRIPT: put_subscript(p, e); return;
        case EXPR_SPECIALIZE:
            put_base(p, e->as.specialize.base, '<');
            put_specialization(p, e);
            return;
        case EXPR_PREFIX: put_prefix(p, e); return;
        case EXPR_POSTFIX: put_postfix_operator(p, e); return;
        case EXPR_BINARY: case EXPR_ASSIGN: put_binary(p, e); return;
        case EXPR_TERNARY: put_ternary(p, e); return;
        case EXPR_CAST: put_cast(p, e); return;
        case EXPR_TRY: put_marked(p, "try", e->as.try_expr.qualifier, e->as.try_expr.expr); return;
        case EXPR_AWAIT: put_marked(p, "await", sv_empty(), e->as.unary.inner); return;
        case EXPR_UNSAFE: put_marked(p, "unsafe", sv_empty(), e->as.unary.inner); return;
        case EXPR_REPEAT: put_marked(p, "repeat", sv_empty(), e->as.unary.inner); return;
        case EXPR_CONSUME: put_ownership(p, "consume ", e->as.unary.inner); return;
        case EXPR_COPY: put_ownership(p, "copy ", e->as.unary.inner); return;
        case EXPR_EACH: put_ownership(p, "each ", e->as.unary.inner); return;
        case EXPR_INOUT: put_inout(p, e->as.unary.inner); return;
        case EXPR_CLOSURE: put_closure(p, e); return;
        case EXPR_TUPLE:
            put(p, "(");
            put_args(p, e->as.tuple.elems, e->as.tuple.elem_count);
            put(p, ")");
            return;
        case EXPR_ARRAY: case EXPR_DICT: put_elements(p, e); return;
        case EXPR_KEYPATH: put_key_path(p, e); return;
        case EXPR_POUND_EXPR: put_pound(p, e); return;
        case EXPR_IF: case EXPR_SWITCH: case EXPR_DO: put_stmt(p, e->as.stmt_expr.stmt); return;
        case EXPR_IF_CONFIG:
            put_base(p, e->as.if_config.base, 'i');
            put_if_config(p, e->as.if_config.clauses, e->as.if_config.clause_count, true);
            new_line(p); /* nothing may follow `#endif` on its line */
            return;
        case EXPR_TYPE: put_type_expr(p, e); return;
    }
    fail(p, "an unknown kind of expression");
}

/* ---- Conditions ---- */

/* Is there a `{` outside all brackets? Before a body it would be taken for the body. */
static bool shows_brace(const AstExpr *e) {
    if (!e) return false;
    switch (e->kind) {
        case EXPR_CLOSURE: case EXPR_IF: case EXPR_SWITCH: case EXPR_DO: return true;
        case EXPR_IF_CONFIG:
            for (uint32_t i = 0; i < e->as.if_config.clause_count; i++) {
                if (shows_brace(e->as.if_config.clauses[i].chain)) return true;
            }
            return shows_brace(e->as.if_config.base);
        case EXPR_CALL: return e->as.call.trailer_count > 0 || shows_brace(e->as.call.callee) ||
                               (is_word_call(e) && shows_brace(e->as.call.args[0].value));
        case EXPR_SUBSCRIPT: return args_in_brackets(e) < e->as.call.arg_count || shows_brace(e->as.call.callee);
        case EXPR_POUND_EXPR: /* a macro without arguments takes any `{` behind it */
            return e->as.pound.trailer_count > 0 || e->as.pound.arg_count == 0;
        case EXPR_MEMBER: return shows_brace(e->as.member.base);
        case EXPR_SPECIALIZE: return shows_brace(e->as.specialize.base);
        case EXPR_OPTIONAL_CHAIN: case EXPR_FORCE_UNWRAP: case EXPR_AWAIT: case EXPR_UNSAFE: case EXPR_CONSUME:
        case EXPR_COPY: case EXPR_EACH: case EXPR_REPEAT: case EXPR_INOUT:
            return shows_brace(e->as.unary.inner);
        case EXPR_TRY: return shows_brace(e->as.try_expr.expr);
        case EXPR_CAST: return shows_brace(e->as.cast.expr);
        case EXPR_PREFIX: case EXPR_POSTFIX: case EXPR_BINARY: case EXPR_ASSIGN:
            return shows_brace(e->as.op_expr.lhs) || shows_brace(e->as.op_expr.rhs);
        case EXPR_TERNARY:
            return shows_brace(e->as.ternary.cond) || shows_brace(e->as.ternary.then_expr) ||
                   shows_brace(e->as.ternary.else_expr);
        default: return false;
    }
}

/* An expression with a body behind it. */
static void put_before_body(Printer *p, const AstExpr *e) {
    if (shows_brace(e)) put_in_parens(p, e);
    else put_expr(p, e);
}

/* The tree has no field for `#unavailable`. The location is that of the word; and only `#available` takes a `*`. */
static void put_availability(Printer *p, const AstCondition *c) {
    bool by_word = c->loc.len == strlen("#unavailable"), by_star = !contains(c->avail_text, "*");
    if (c->avail_text.len == 0) fail(p, "an availability condition without its text");
    if (by_word != by_star && !(c->loc.len == strlen("#available"))) {
        fail(p, "cannot tell `#available` from `#unavailable`");
    }
    put(p, by_word ? "#unavailable" : "#available");
    put_raw(p, c->avail_text, "an availability condition");
}

static void put_condition(Printer *p, const AstCondition *c) {
    if (c->kind == COND_EXPR) {
        put_before_body(p, c->expr);
        return;
    }
    if (c->kind == COND_AVAILABILITY) {
        put_availability(p, c);
        return;
    }
    if (c->kind != COND_BINDING && c->kind != COND_CASE) {
        fail(p, "an unknown kind of condition");
        return;
    }
    bool old = p->no_braces;
    p->no_braces = true;
    put(p, c->kind == COND_CASE ? "case " : c->is_var ? "var " : "let ");
    put_pattern(p, c->pattern);
    p->no_braces = old;
    if (c->type) {
        put(p, ": ");
        put_type(p, c->type);
    }
    if (c->expr) {
        put(p, " = ");
        put_before_body(p, c->expr);
    } else if (c->kind == COND_CASE) {
        fail(p, "a `case` condition without a value");
    }
}

static void put_conditions(Printer *p, const AstCondition *conds, uint32_t count) {
    if (count == 0) fail(p, "a statement without its condition");
    for (uint32_t i = 0; i < count; i++) {
        if (i > 0) put(p, ", ");
        put_condition(p, &conds[i]);
    }
}

/* ---- Patterns ---- */

static void put_tuple_pattern(Printer *p, const AstPattern *pat) {
    bool old = p->no_braces;
    p->no_braces = false;
    put(p, "(");
    for (uint32_t i = 0; i < pat->as.tuple.elem_count; i++) {
        if (i > 0) put(p, ", ");
        if (pat->as.tuple.elems[i].label.len > 0) {
            put_name(p, pat->as.tuple.elems[i].label, false, NAME_LABEL);
            put(p, ": ");
        }
        put_pattern(p, pat->as.tuple.elems[i].pat);
    }
    put(p, ")");
    p->no_braces = old;
}

static void put_enum_case_pattern(Printer *p, const AstPattern *pat) {
    AstIdent name = pat->as.enum_case.case_name;
    const AstPattern *payload = pat->as.enum_case.sub_pat;
    if (pat->as.enum_case.type) {
        put_type_at(p, pat->as.enum_case.type, TYPE_BEFORE_SUFFIX);
    } else if (name.loc.offset > pat->loc.offset + 1) {
        fail(p, "only the last name of an enum case pattern is in the tree");
    }
    put(p, ".");
    put_ident(p, name, NAME_MEMBER);
    if (!payload) return;
    if (payload->kind == PAT_TUPLE) {
        put_tuple_pattern(p, payload);
    } else {
        put(p, "(");
        put_pattern(p, payload);
        put(p, ")");
    }
}

/* `is T`, or `PATTERN as T`. A `let` in front would reach over the `as`. */
static void put_is_pattern(Printer *p, const AstPattern *pat) {
    const AstPattern *sub = pat->as.is_pat.sub;
    const bool parens = sub && (sub->kind == PAT_VALUE_BINDING || sub->kind == PAT_IS);
    if (parens) put(p, "(");
    if (sub) put_pattern(p, sub);
    if (parens) put(p, ")");
    put(p, sub ? " as " : "is ");
    put_type(p, pat->as.is_pat.type);
}

static void put_expr_pattern(Printer *p, const AstExpr *e) {
    bool parens = !e || e->kind == EXPR_ASSIGN || e->kind == EXPR_TERNARY || (p->no_braces && shows_brace(e));
    bool old = p->no_braces;
    p->no_braces = false;
    if (parens) put_in_parens(p, e);
    else put_expr(p, e);
    p->no_braces = old;
}

static void put_pattern(Printer *p, const AstPattern *pat) {
    if (!pat) {
        fail(p, "a pattern is missing");
        return;
    }
    if (p->why) return;
    switch (pat->kind) {
        case PAT_ERROR: fail(p, "a pattern that did not parse"); return;
        case PAT_WILDCARD: put(p, "_"); return;
        case PAT_IDENT: put_ident(p, pat->as.ident, NAME_DECL); return;
        case PAT_VALUE_BINDING:
            put(p, pat->as.binding.is_inout ? "inout " : pat->as.binding.is_var ? "var " : "let ");
            put_pattern(p, pat->as.binding.inner);
            return;
        case PAT_TUPLE: put_tuple_pattern(p, pat); return;
        case PAT_ENUM_CASE: put_enum_case_pattern(p, pat); return;
        case PAT_OPTIONAL: {
            const AstPattern *inner = pat->as.optional.inner;
            bool bare = inner && inner->kind != PAT_VALUE_BINDING && inner->kind != PAT_EXPR && inner->kind != PAT_IS;
            if (!bare) put(p, "(");
            put_pattern(p, inner);
            put(p, bare ? "?" : ")?");
            return;
        }
        case PAT_IS: put_is_pattern(p, pat); return;
        case PAT_EXPR: put_expr_pattern(p, pat->as.expr_pat.expr); return;
    }
    fail(p, "an unknown kind of pattern");
}

/* ---- Lists of statements and declarations ---- */

/* Does the text start with something that could go on with the line before it? For a `#if`, its first line counts. */
static bool could_continue_line(const char *text, size_t len) {
    size_t i = 0;
    while (i < len) {
        while (i < len && (text[i] == ' ' || text[i] == '\n')) i++;
        bool directive = len - i > 3 && (memcmp(text + i, "#if", 3) == 0 || memcmp(text + i, "#el", 3) == 0);
        if (!directive) break;
        while (i < len && text[i] != '\n') i++;
    }
    if (i >= len) return false;
    char c = text[i];
    return !(is_name_char(c) || c == '@' || c == '"' || c == '`' || c == '#');
}

/* A `return` would take its value from the next line, and a word like `open` alone could modify the next declaration. */
static bool stmt_is_open_ended(const AstStmt *s) {
    if (s->kind == STMT_RETURN) return s->as.expr == NULL;
    if (s->kind != STMT_EXPR || !s->as.expr || s->as.expr->kind != EXPR_IDENT) return false;
    return !s->as.expr->as.ident.backticked &&
           ONE_OF(s->as.expr->as.ident.name, "actor", "async", "borrowing", "consuming", "convenience", "distributed",
                  "dynamic", "final", "indirect", "infix", "isolated", "lazy", "macro", "mutating", "nonisolated",
                  "nonmutating", "open", "optional", "override", "package", "postfix", "prefix", "required", "sending",
                  "unowned", "weak", "using", "yield", "then", "discard", "type");
}

/* Nothing may stand behind `#endif` or `#sourceLocation(...)` on its line. */
static bool ends_line(const AstStmt *s, const AstDecl *d) {
    if (d && d->kind == DECL_STMT) s = d->as.stmt_decl.stmt;
    if (s && s->kind == STMT_DECL) d = s->as.decl;
    if ((s && s->kind == STMT_IF_CONFIG) || (d && d->kind == DECL_IF_CONFIG)) return true;
    const AstExpr *e = s && s->kind == STMT_EXPR ? s->as.expr : d && d->kind == DECL_POUND_EXPR ? d->as.pound_decl.expr : NULL;
    return e && (e->kind == EXPR_IF_CONFIG || (e->kind == EXPR_POUND_EXPR && sv_eq_cstr(e->as.pound.name, "#sourceLocation")));
}

static bool decl_is_open_ended(const AstDecl *d) {
    return d->kind == DECL_STMT && d->as.stmt_decl.stmt && stmt_is_open_ended(d->as.stmt_decl.stmt);
}

/* One list, either of statements or of declarations, each on its own line. */
static void put_items(Printer *p, AstStmt *const *stmts, AstDecl *const *decls, uint32_t count) {
    for (uint32_t i = 0; i < count && !p->why; i++) {
        size_t end = p->len;
        if (i > 0) {
            if (p->one_line) put(p, "; ");
            else new_line(p);
        }
        size_t start = p->len;
        if (stmts ? !stmts[i] : !decls[i]) {
            fail(p, "an entry of a body is missing");
            return;
        }
        if (stmts) put_stmt(p, stmts[i]);
        else put_decl(p, decls[i]);
        if (i == 0 || p->one_line || p->why) continue;
        bool open_ended = stmts ? stmt_is_open_ended(stmts[i - 1]) : decl_is_open_ended(decls[i - 1]);
        if (stmts ? ends_line(stmts[i - 1], NULL) : ends_line(NULL, decls[i - 1])) continue;
        if (open_ended || could_continue_line(p->text + start, p->len - start)) insert_at(p, end, ";");
    }
}

static void put_stmts(Printer *p, AstStmt *const *body, uint32_t count) { put_items(p, body, NULL, count); }

static void put_braced(Printer *p, AstStmt *const *stmts, AstDecl *const *decls, uint32_t count) {
    bool no_braces = p->no_braces;
    p->no_braces = false;
    if (count == 0) {
        put(p, "{ }");
    } else if (p->one_line) {
        put(p, "{ ");
        put_items(p, stmts, decls, count);
        put(p, " }");
    } else {
        put(p, "{");
        p->indent++;
        new_line(p);
        put_items(p, stmts, decls, count);
        p->indent--;
        new_line(p);
        put(p, "}");
    }
    p->no_braces = no_braces;
}

static void put_block(Printer *p, AstStmt *const *body, uint32_t count) { put_braced(p, body, NULL, count); }

/* ---- Conditional compilation ---- */

static bool is_unparsed_stand_in(const AstDecl *d) {
    return d && d->kind == DECL_MACRO && sv_eq_cstr(d->as.macro_decl.name.name, "unparsed #if branch");
}

static void put_cases(Printer *p, const AstSwitchCase *cases, uint32_t count);

static void put_branch(Printer *p, const AstIfConfigClause *c, bool is_chain) {
    if (is_chain) {
        if (!c->chain_base) {
            fail(p, "a `#if` branch that did not parse");
            return;
        }
        if (c->chain == c->chain_base) return;
        const AstExpr *outer = p->chain_base;
        p->chain_base = c->chain_base;
        new_line(p);
        put_expr(p, c->chain);
        p->chain_base = outer;
    } else if (c->case_count > 0) {
        new_line(p);
        put_cases(p, c->cases, c->case_count);
    } else {
        if (c->decl_count > 0 && c->stmt_count > 0) fail(p, "a `#if` branch with declarations and statements");
        if (c->decl_count + c->stmt_count == 0) return;
        new_line(p);
        put_items(p, c->stmt_count > 0 ? c->stmts : NULL, c->decls, c->decl_count + c->stmt_count);
    }
}

static void put_if_config(Printer *p, const AstIfConfigClause *clauses, uint32_t count, bool is_chain) {
    if (count == 0) fail(p, "a `#if` without branches");
    for (uint32_t i = 0; i < count && !p->why; i++) {
        const AstIfConfigClause *c = &clauses[i];
        if (i > 0 || is_chain) new_line(p);
        put_sv(p, i == 0 ? sv_from_cstr("#if") : c->condition ? sv_from_cstr("#elseif") : sv_from_cstr("#else"));
        if (c->condition) {
            put(p, " ");
            p->one_line++;
            p->in_if_directive = true;
            put_expr(p, c->condition);
            p->in_if_directive = false;
            p->one_line--;
        } else if (i == 0) {
            fail(p, "a `#if` without a condition");
        }
        p->indent++;
        put_branch(p, c, is_chain);
        p->indent--;
    }
    new_line(p);
    put(p, "#endif");
}

/* ---- Statements ---- */

static void put_case_label(Printer *p, const AstSwitchCase *c) {
    if (c->is_unknown) put(p, "@unknown ");
    if (c->is_default) {
        put(p, "default:");
        return;
    }
    if (c->pattern_count == 0) fail(p, "a `case` without a pattern");
    put(p, "case ");
    for (uint32_t i = 0; i < c->pattern_count; i++) {
        if (i > 0) put(p, ", ");
        put_pattern(p, c->patterns[i]);
        if (c->where_clauses && c->where_clauses[i]) {
            put(p, " where ");
            put_expr(p, c->where_clauses[i]);
        }
    }
    put(p, ":");
}

static void put_cases(Printer *p, const AstSwitchCase *cases, uint32_t count) {
    for (uint32_t i = 0; i < count && !p->why; i++) {
        const AstSwitchCase *c = &cases[i];
        if (i > 0) {
            if (p->one_line) put(p, "; ");
            else new_line(p);
        }
        if (c->if_config) {
            put_if_config(p, c->if_config, c->if_config_count, false);
            continue;
        }
        if (c->directive) {
            put_expr(p, c->directive);
            continue;
        }
        put_case_label(p, c);
        bool split = i + 1 == count || cases[i + 1].if_config || cases[i + 1].directive;
        if (c->stmt_count == 0) {
            if (!split) put(p, " break");
            continue;
        }
        p->indent++;
        if (p->one_line) put(p, " ");
        else new_line(p);
        put_stmts(p, c->stmts, c->stmt_count);
        p->indent--;
    }
}

static void put_switch(Printer *p, const AstStmt *s) {
    bool no_braces = p->no_braces;
    p->no_braces = false;
    put(p, "switch ");
    put_before_body(p, s->as.switch_stmt.subject);
    put(p, " {");
    if (s->as.switch_stmt.case_count > 0) {
        if (p->one_line) put(p, " ");
        else new_line(p);
        put_cases(p, s->as.switch_stmt.cases, s->as.switch_stmt.case_count);
    }
    if (p->one_line) put(p, " ");
    else new_line(p);
    put(p, "}");
    p->no_braces = no_braces;
}

static void put_if(Printer *p, const AstStmt *s) {
    for (;;) {
        put(p, "if ");
        put_conditions(p, s->as.if_stmt.conds, s->as.if_stmt.cond_count);
        put(p, " ");
        put_block(p, s->as.if_stmt.then_body, s->as.if_stmt.then_count);
        const AstStmt *next = s->as.if_stmt.else_if;
        if (!next) break;
        if (next->kind != STMT_IF || s->as.if_stmt.else_count > 0) {
            fail(p, "an `else if` that is no `if`");
            return;
        }
        put(p, " else ");
        s = next;
    }
    if (s->as.if_stmt.else_count > 0 || s->as.if_stmt.else_body) {
        put(p, " else ");
        put_block(p, s->as.if_stmt.else_body, s->as.if_stmt.else_count);
    }
}

static void put_for(Printer *p, const AstStmt *s) {
    put(p, "for ");
    if (s->as.for_in.is_try) put(p, "try ");
    if (s->as.for_in.is_await) put(p, "await ");
    if (s->as.for_in.is_unsafe) put(p, "unsafe ");
    if (s->as.for_in.is_case) put(p, "case ");
    put_pattern(p, s->as.for_in.pattern);
    if (s->as.for_in.type) {
        put(p, ": ");
        put_type(p, s->as.for_in.type);
    }
    put(p, " in ");
    put_before_body(p, s->as.for_in.sequence);
    if (s->as.for_in.where_expr) {
        put(p, " where ");
        put_before_body(p, s->as.for_in.where_expr);
    }
    put(p, " ");
    put_block(p, s->as.for_in.body, s->as.for_in.body_count);
}

static void put_catch(Printer *p, const AstCatchClause *c) {
    bool old = p->no_braces;
    p->no_braces = true;
    put(p, " catch ");
    for (uint32_t i = 0; i < c->pattern_count; i++) {
        const AstExpr *where = c->where_clauses ? c->where_clauses[i] : NULL;
        if (i > 0) put(p, ", ");
        if (c->patterns[i]) put_pattern(p, c->patterns[i]);
        else if (!where) fail(p, "a `catch` without a pattern");
        if (where) {
            put(p, c->patterns[i] ? " where " : "where ");
            put_before_body(p, where);
        }
    }
    if (c->pattern_count > 0) put(p, " ");
    p->no_braces = old;
    put_block(p, c->body, c->body_count);
}

static void put_do(Printer *p, const AstStmt *s) {
    put(p, "do ");
    if (s->as.do_stmt.throws_type) {
        put(p, "throws(");
        put_type(p, s->as.do_stmt.throws_type);
        put(p, ") ");
    }
    put_block(p, s->as.do_stmt.body, s->as.do_stmt.body_count);
    for (uint32_t i = 0; i < s->as.do_stmt.catch_count; i++) put_catch(p, &s->as.do_stmt.catches[i]);
}

/* `return`, `throw`: with their value on the same line. */
static void put_with_value(Printer *p, const char *word, const AstExpr *value) {
    put(p, word);
    if (!value) return;
    put(p, " ");
    put_expr(p, value);
}

static void put_jump(Printer *p, const char *word, AstIdent label) {
    put(p, word);
    if (label.name.len == 0) return;
    put(p, " ");
    put_ident(p, label, NAME_REF);
}

static void put_expr_stmt(Printer *p, const AstExpr *e) {
    size_t start = p->len;
    put_expr(p, e);
    /* a statement cannot start with a closure; but one that only holds a closure is its value */
    if (p->why || p->len == start || p->text[start] != '{' || e->kind == EXPR_CLOSURE) return;
    insert_at(p, start, "(");
    put(p, ")");
}

static void put_stmt(Printer *p, const AstStmt *s) {
    if (!s) {
        fail(p, "a statement is missing");
        return;
    }
    if (p->why) return;
    switch (s->kind) {
        case STMT_ERROR: fail(p, "a statement that did not parse"); return;
        case STMT_DECL: put_decl(p, s->as.decl); return;
        case STMT_EXPR: put_expr_stmt(p, s->as.expr); return;
        case STMT_RETURN: put_with_value(p, "return", s->as.expr); return;
        case STMT_THROW:
            if (!s->as.expr) fail(p, "a `throw` without a value");
            put_with_value(p, "throw", s->as.expr);
            return;
        case STMT_BREAK: put_jump(p, "break", s->as.label); return;
        case STMT_CONTINUE: put_jump(p, "continue", s->as.label); return;
        case STMT_FALLTHROUGH: put(p, "fallthrough"); return;
        case STMT_DEFER: put(p, "defer "); put_block(p, s->as.block.body, s->as.block.body_count); return;
        case STMT_IF: put_if(p, s); return;
        case STMT_GUARD:
            put(p, "guard ");
            put_conditions(p, s->as.if_stmt.conds, s->as.if_stmt.cond_count);
            put(p, " else ");
            put_block(p, s->as.if_stmt.else_body, s->as.if_stmt.else_count);
            return;
        case STMT_SWITCH: put_switch(p, s); return;
        case STMT_FOR_IN: put_for(p, s); return;
        case STMT_WHILE:
            put(p, "while ");
            put_conditions(p, s->as.while_stmt.conds, s->as.while_stmt.cond_count);
            put(p, " ");
            put_block(p, s->as.while_stmt.body, s->as.while_stmt.body_count);
            return;
        case STMT_REPEAT_WHILE:
            put(p, "repeat ");
            put_block(p, s->as.repeat_while.body, s->as.repeat_while.body_count);
            put(p, " while ");
            put_before_body(p, s->as.repeat_while.cond);
            return;
        case STMT_DO: put_do(p, s); return;
        case STMT_LABELED:
            put_ident(p, s->as.labeled.label, NAME_REF);
            put(p, ": ");
            put_stmt(p, s->as.labeled.stmt);
            return;
        case STMT_IF_CONFIG: put_if_config(p, s->as.if_config.clauses, s->as.if_config.clause_count, false); return;
    }
    fail(p, "an unknown kind of statement");
}

/* ---- Parts of declarations ---- */

static const struct { uint64_t bit; const char *text; } modifier_words[] = {
    {MOD_PUBLIC, "public"}, {MOD_PRIVATE, "private"}, {MOD_FILEPRIVATE, "fileprivate"}, {MOD_INTERNAL, "internal"},
    {MOD_PACKAGE, "package"}, {MOD_OPEN, "open"}, {MOD_PRIVATE_SET, "private(set)"},
    {MOD_FILEPRIV_SET, "fileprivate(set)"}, {MOD_INTERNAL_SET, "internal(set)"}, {MOD_PACKAGE_SET, "package(set)"},
    {MOD_PUBLIC_SET, "public(set)"}, {MOD_OPEN_SET, "open(set)"}, {MOD_ISOLATED, "isolated"},
    {MOD_DISTRIBUTED, "distributed"}, {MOD_FINAL, "final"}, {MOD_OVERRIDE, "override"}, {MOD_REQUIRED, "required"},
    {MOD_CONVENIENCE, "convenience"}, {MOD_OPTIONAL, "optional"}, {MOD_DYNAMIC, "dynamic"},
    {MOD_INDIRECT, "indirect"}, {MOD_LAZY, "lazy"}, {MOD_WEAK, "weak"}, {MOD_UNOWNED, "unowned"},
    {MOD_UNOWNED_SAFE, "unowned(safe)"}, {MOD_UNOWNED_UNSAFE, "unowned(unsafe)"}, {MOD_MUTATING, "mutating"},
    {MOD_NONMUTATING, "nonmutating"}, {MOD_CONSUMING, "consuming"}, {MOD_BORROWING, "borrowing"},
    {MOD_INFIX, "infix"}, {MOD_PREFIX, "prefix"}, {MOD_POSTFIX, "postfix"}, {MOD_STATIC, "static"},
    {MOD_CLASS, "class"},
};

/* All of `mods` but the bits in `elsewhere`, which the caller writes. */
static void put_modifiers(Printer *p, uint64_t mods, uint64_t elsewhere) {
    mods &= ~elsewhere;
    if (mods & MOD_NONISOLATED) {
        put(p, mods & MOD_UNSAFE ? "nonisolated(unsafe) " : mods & MOD_NONSENDING ? "nonisolated(nonsending) " : "nonisolated ");
    }
    else if (mods & MOD_UNSAFE) fail(p, "`unsafe` without `nonisolated`");
    mods &= ~(MOD_NONISOLATED | MOD_UNSAFE | MOD_NONSENDING);
    for (size_t i = 0; i < sizeof(modifier_words) / sizeof(modifier_words[0]); i++) {
        if (!(mods & modifier_words[i].bit)) continue;
        put(p, modifier_words[i].text);
        put(p, " ");
        mods &= ~modifier_words[i].bit;
    }
    if (mods) fail(p, "a modifier that does not belong here");
}

/* Is `word` among the modifiers of `d` in the source? The parser drops some, and tells others not apart. That can only
   be seen in front of a name. */
static bool is_written_modifier(const AstDecl *d, const char *word) {
    AstIdent name = { .backticked = false };
    if (d->kind == DECL_FUNC) name = d->as.func_decl.name;
    if ((d->kind == DECL_VAR || d->kind == DECL_LET) && d->as.var_decl.binding_count > 0) {
        const AstPattern *first = d->as.var_decl.bindings[0].pattern;
        if (first && first->kind == PAT_IDENT) name = first->as.ident;
    }
    if (!is_in_source(name) || d->loc.offset >= name.loc.offset || d->loc.len == 0) return false;
    const char *c = name.name.ptr - (name.loc.offset - d->loc.offset);
    size_t length = strlen(word);
    uint32_t depth = 0;
    bool in_string = false, after_word = false;
    for (; c < name.name.ptr; c++) {
        if (*c == '\\' && in_string) c++;
        else if (*c == '"') in_string = !in_string;
        else if (in_string) continue;
        else if (*c == '(' || *c == ')') depth = *c == '(' ? depth + 1 : depth > 0 ? depth - 1 : 0;
        else if (depth == 0 && !after_word && strncmp(c, word, length) == 0 && !is_name_char(c[length])) return true;
        after_word = is_name_char(*c) || *c == '@';
    }
    return false;
}

/* Modifiers that the tree lacks, or has in another form. Returns the bits that are done with. */
static uint64_t put_lost_modifiers(Printer *p, const AstDecl *d) {
    uint64_t done = 0;
    if (is_written_modifier(d, "_const")) put(p, "_const ");
    if (is_written_modifier(d, "_local")) put(p, "_local ");
    if ((d->mods & MOD_CONSUMING) && is_written_modifier(d, "__consuming")) {
        put(p, "__consuming ");
        done |= MOD_CONSUMING;
    }
    return done;
}

static void put_decl_attrs(Printer *p, AstAttrList attrs) {
    for (uint32_t i = 0; i < attrs.count; i++) {
        put_attr(p, &attrs.items[i]);
        if (attrs.items[i].has_args && !p->one_line) new_line(p);
        else put(p, " ");
    }
}

static void put_where(Printer *p, const AstWhereClause *w);

static void put_generics(Printer *p, const AstGenericClause *g) {
    if (g->param_count == 0) return;
    put(p, "<");
    for (uint32_t i = 0; i < g->param_count; i++) {
        const AstGenericParam *param = &g->params[i];
        if (i > 0) put(p, ", ");
        put_attrs(p, param->attrs);
        if (param->is_pack) put(p, "each ");
        if (param->is_value) put(p, "let ");
        put_ident(p, param->name, NAME_DECL);
        if (param->constraint) {
            put(p, ": ");
            put_type(p, param->constraint);
        }
    }
    put_where(p, &g->where);
    put(p, ">");
}

static void put_where(Printer *p, const AstWhereClause *w) {
    for (uint32_t i = 0; i < w->req_count; i++) {
        put(p, i == 0 ? " where " : ", ");
        put_type(p, w->reqs[i].lhs);
        put(p, w->reqs[i].kind == REQ_SAME_TYPE ? " == " : ": ");
        put_type(p, w->reqs[i].rhs);
    }
}

static void put_inherited(Printer *p, AstType *const *types, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) {
        put(p, i == 0 ? ": " : ", ");
        if (types[i] && types[i]->kind == TYPE_ATTRIBUTED) put_attributed_type(p, types[i], true);
        else put_type(p, types[i]);
    }
}

/* The label and name of a parameter. One that is written once has its label at the same place in the source. */
static void put_param_names(Printer *p, const AstParam *a) {
    StrView name = a->name.name;
    if (name.len == 0) {
        fail(p, "a parameter without a name");
        return;
    }
    bool same = a->label.len == 0 || sv_eq(a->label, name);
    uintptr_t label_end = (uintptr_t)a->label.ptr + a->label.len, name_start = (uintptr_t)name.ptr;
    bool written_twice = same && a->label.len > 0 && label_end <= name_start && name_start - label_end < 256;
    if (!same || written_twice) {
        put_name(p, a->label, false, NAME_LABEL);
        put(p, " ");
        put_ident(p, a->name, NAME_DECL);
    } else {
        bool ticks = a->name.backticked || needs_backticks(name, NAME_LABEL);
        put_name(p, name, ticks, NAME_PARAM);
    }
}

static void put_param_type(Printer *p, const AstParam *a) {
    put_type(p, a->type);
    if (a->is_variadic) put(p, "...");
    if (a->default_val) {
        put(p, " = ");
        put_expr(p, a->default_val);
    }
}

static void put_params(Printer *p, const AstParam *params, uint32_t count) {
    put(p, "(");
    for (uint32_t i = 0; i < count; i++) {
        if (i > 0) put(p, ", ");
        put_attrs(p, params[i].attrs);
        put_param_names(p, &params[i]);
        put(p, ": ");
        put_param_type(p, &params[i]);
    }
    put(p, ")");
}

/* ---- Accessors ---- */

static void put_accessor(Printer *p, const AstAccessor *a) {
    put_attrs(p, a->attrs);
    put_modifiers(p, a->mods, 0);
    if (a->kind.len == 0) fail(p, "an accessor without a kind");
    put_sv(p, a->kind);
    if (a->param_name.name.len > 0) {
        put(p, "(");
        put_ident(p, a->param_name, NAME_DECL);
        put(p, ")");
    }
    put_effects(p, a->is_async, a->is_throws ? "throws" : NULL, a->throws_type);
    if (a->has_body || a->body_count > 0) {
        put(p, " ");
        put_block(p, a->body, a->body_count);
    }
}

static void put_accessors(Printer *p, const AstAccessor *accessors, uint32_t count) {
    bool bodies = false;
    for (uint32_t i = 0; i < count; i++) bodies |= accessors[i].has_body || accessors[i].body_count > 0;
    bool lines = bodies && !p->one_line;
    put(p, " {");
    p->indent++;
    for (uint32_t i = 0; i < count; i++) {
        if (lines) new_line(p);
        else put(p, i > 0 && bodies ? "; " : " ");
        put_accessor(p, &accessors[i]);
    }
    p->indent--;
    if (lines) new_line(p);
    else put(p, " ");
    put(p, "}");
}

/* A getter without `get`. Its body must not start with a word that introduces an accessor. */
static void put_implicit_getter(Printer *p, AstStmt *const *body, uint32_t count) {
    put(p, " ");
    size_t start = p->len;
    put_block(p, body, count);
    if (p->why || count == 0) return;
    size_t i = start + 1, word;
    while (i < p->len && (p->text[i] == ' ' || p->text[i] == '\n')) i++;
    for (word = i; i < p->len && is_name_char(p->text[i]);) i++;
    StrView first = sv_make(p->text + word, (uint32_t)(i - word));
    bool ambiguous = p->text[word] == '@' ||
                     ONE_OF(first, "get", "set", "willSet", "didSet", "_read", "_modify", "init", "unsafeAddress",
                            "unsafeMutableAddress", "borrow", "mutate", "mutating", "nonmutating", "borrowing",
                            "consuming", "__consuming");
    if (!ambiguous) return;
    insert_at(p, start, "{ get ");
    put(p, " }");
}

/* ---- Declarations ---- */

static void put_binding(Printer *p, const AstPatternBinding *b) {
    put_pattern(p, b->pattern);
    if (b->type) {
        put(p, ": ");
        put_type(p, b->type);
    }
    if (b->init) {
        put(p, " = ");
        put_expr(p, b->init);
    }
    if (b->accessor_count > 0) {
        StrView first = b->accessors[0].kind;
        if (b->init && !ONE_OF(first, "willSet", "didSet", "init")) fail(p, "a computed variable with an initial value");
        put_accessors(p, b->accessors, b->accessor_count);
    } else if (b->has_accessor_block) {
        put(p, " { }");
    }
}

static void put_var(Printer *p, const AstDecl *d) {
    if (d->mods & MOD_ASYNC) put(p, "async ");
    put(p, d->kind == DECL_LET ? "let " : "var ");
    if (d->as.var_decl.binding_count == 0) fail(p, "a variable declaration without variables");
    for (uint32_t i = 0; i < d->as.var_decl.binding_count; i++) {
        if (i > 0) put(p, ", ");
        put_binding(p, &d->as.var_decl.bindings[i]);
    }
}

static const char *type_keyword(AstDeclKind kind) {
    switch (kind) {
        case DECL_STRUCT: return "struct ";
        case DECL_CLASS: return "class ";
        case DECL_ACTOR: return "actor ";
        case DECL_ENUM: return "enum ";
        case DECL_PROTOCOL: return "protocol ";
        default: return "extension ";
    }
}

static void put_type_decl(Printer *p, const AstDecl *d) {
    put(p, type_keyword(d->kind));
    if (d->kind == DECL_EXTENSION) {
        put_type(p, d->as.type_decl.ext_type);
        if (d->as.type_decl.generics.param_count > 0) fail(p, "an extension with generic parameters");
    } else {
        put_ident(p, d->as.type_decl.name, NAME_DECL);
        put_generics(p, &d->as.type_decl.generics);
    }
    put_inherited(p, d->as.type_decl.inherits, d->as.type_decl.inherit_count);
    put_where(p, &d->as.type_decl.where_clause);
    put(p, " ");
    put_braced(p, NULL, d->as.type_decl.members, d->as.type_decl.member_count);
}

static void put_enum_case(Printer *p, const AstDecl *d) {
    if (d->as.enum_case.is_indirect && !(d->mods & MOD_INDIRECT)) put(p, "indirect ");
    put(p, "case ");
    if (d->as.enum_case.elem_count == 0) fail(p, "an enum `case` without names");
    for (uint32_t i = 0; i < d->as.enum_case.elem_count; i++) {
        const AstEnumCaseElem *e = &d->as.enum_case.elems[i];
        if (i > 0) put(p, ", ");
        put_ident(p, e->name, NAME_DECL);
        if (e->has_assoc_params || e->assoc_count > 0) {
            put(p, "(");
            for (uint32_t j = 0; j < e->assoc_count; j++) {
                const AstParam *a = &e->assoc_params[j];
                if (j > 0) put(p, ", ");
                if (a->label.len > 0) {
                    put_name(p, a->label, false, NAME_LABEL);
                    put(p, ": ");
                }
                put_param_type(p, a);
            }
            put(p, ")");
        }
        if (e->raw_value) {
            put(p, " = ");
            put_expr(p, e->raw_value);
        }
    }
}

static void put_function(Printer *p, const AstDecl *d) {
    switch (d->kind) {
        case DECL_FUNC:
            put(p, "func ");
            if (is_operator_name(d->as.func_decl.name.name)) {
                if (sv_eq_cstr(d->as.func_decl.name.name, "?")) fail(p, "`?` cannot be declared as an operator");
                put_sv(p, d->as.func_decl.name.name);
                put(p, " "); /* `==<T>` would be another operator */
            } else {
                put_ident(p, d->as.func_decl.name, NAME_DECL);
            }
            break;
        case DECL_INIT:
            put(p, "init");
            put_sv(p, d->as.func_decl.failable);
            break;
        case DECL_SUBSCRIPT: put(p, "subscript"); break;
        default: put(p, "deinit"); break;
    }
    if (d->kind != DECL_DEINIT) {
        put_generics(p, &d->as.func_decl.generics);
        put_params(p, d->as.func_decl.params, d->as.func_decl.param_count);
    }
    const char *throws_word = d->mods & MOD_RETHROWS ? "rethrows" : d->mods & MOD_THROWS ? "throws" : NULL;
    if ((d->mods & MOD_RETHROWS) && (d->mods & MOD_THROWS)) fail(p, "a function that throws and rethrows");
    put_effects(p, (d->mods & MOD_ASYNC) != 0, throws_word, d->as.func_decl.throws_type);
    if (d->as.func_decl.ret_type) {
        put(p, " -> ");
        put_generics(p, &d->as.func_decl.ret_generics);
        if (d->as.func_decl.ret_generics.param_count > 0) put(p, " ");
        put_type(p, d->as.func_decl.ret_type);
    } else if (d->kind == DECL_SUBSCRIPT) {
        fail(p, "a subscript without a type");
    }
    put_where(p, &d->as.func_decl.where_clause);
    if (d->as.func_decl.accessor_count > 0) {
        put_accessors(p, d->as.func_decl.accessors, d->as.func_decl.accessor_count);
    } else if (d->kind == DECL_SUBSCRIPT && d->as.func_decl.has_body) {
        put_implicit_getter(p, d->as.func_decl.body, d->as.func_decl.body_count);
    } else if (d->as.func_decl.has_body || d->as.func_decl.body_count > 0) {
        put(p, " ");
        put_block(p, d->as.func_decl.body, d->as.func_decl.body_count);
    }
}

static void put_alias(Printer *p, const AstDecl *d) {
    put(p, d->kind == DECL_TYPEALIAS ? "typealias " : "associatedtype ");
    put_ident(p, d->as.alias_decl.name, NAME_DECL);
    put_generics(p, &d->as.alias_decl.generics);
    put_inherited(p, d->as.alias_decl.inherits, d->as.alias_decl.inherit_count);
    if (d->as.alias_decl.aliased_type) {
        put(p, " = ");
        put_type(p, d->as.alias_decl.aliased_type);
    } else if (d->kind == DECL_TYPEALIAS) {
        fail(p, "a type alias without a type");
    }
    put_where(p, &d->as.alias_decl.where_clause);
}

static void put_related_groups(Printer *p, const char *word, const StrView *names, uint32_t count) {
    if (count == 0) return;
    new_line(p);
    put(p, word);
    for (uint32_t i = 0; i < count; i++) {
        put(p, i == 0 ? ": " : ", ");
        put_name(p, names[i], false, NAME_REF);
    }
}

static void put_precedence_group(Printer *p, const AstDecl *d) {
    put(p, "precedencegroup ");
    put_ident(p, d->as.precedence_decl.name, NAME_REF);
    put(p, " {");
    p->indent++;
    if (d->as.precedence_decl.associativity.len > 0) {
        new_line(p);
        put(p, "associativity: ");
        put_sv(p, d->as.precedence_decl.associativity);
    }
    if (d->as.precedence_decl.is_assignment) {
        new_line(p);
        put(p, "assignment: true");
    }
    put_related_groups(p, "higherThan", d->as.precedence_decl.higher_than, d->as.precedence_decl.higher_count);
    put_related_groups(p, "lowerThan", d->as.precedence_decl.lower_than, d->as.precedence_decl.lower_count);
    p->indent--;
    new_line(p);
    put(p, "}");
}

static void put_operator_decl(Printer *p, const AstDecl *d) {
    put(p, "operator ");
    if (d->as.operator_decl.op.len == 0) fail(p, "an operator declaration without its operator");
    put_sv(p, d->as.operator_decl.op);
    if (d->as.operator_decl.precedence_group.name.len > 0) {
        put(p, " : ");
        put_ident(p, d->as.operator_decl.precedence_group, NAME_REF);
    }
}

static void put_macro_decl(Printer *p, const AstDecl *d) {
    if (is_unparsed_stand_in(d)) {
        fail(p, "a `#if` branch or attributes that the tree cannot hold");
        return;
    }
    put(p, "macro ");
    put_ident(p, d->as.macro_decl.name, NAME_DECL);
    put_generics(p, &d->as.macro_decl.generics);
    put_params(p, d->as.macro_decl.params, d->as.macro_decl.param_count);
    if (d->as.macro_decl.ret_type) {
        put(p, " -> ");
        put_type(p, d->as.macro_decl.ret_type);
    }
    if (d->as.macro_decl.init) {
        put(p, " = ");
        put_expr(p, d->as.macro_decl.init);
    }
    put_where(p, &d->as.macro_decl.where_clause);
}

static void put_import(Printer *p, const AstDecl *d) {
    put(p, "import ");
    if (d->as.import_decl.import_kind.len > 0) {
        put_sv(p, d->as.import_decl.import_kind);
        put(p, " ");
    }
    if (d->as.import_decl.path.len == 0) fail(p, "an import without a module");
    put_sv(p, d->as.import_decl.path);
}

static void put_decl(Printer *p, const AstDecl *d) {
    if (!d) {
        fail(p, "a declaration is missing");
        return;
    }
    if (p->why) return;
    if ((d->kind == DECL_STMT || d->kind == DECL_IF_CONFIG) && (d->attrs.count > 0 || d->mods)) {
        fail(p, "a statement with attributes or modifiers");
        return;
    }
    put_decl_attrs(p, d->attrs);
    uint64_t done = put_lost_modifiers(p, d);
    switch (d->kind) {
        case DECL_FUNC: case DECL_INIT: case DECL_DEINIT: case DECL_SUBSCRIPT:
            put_modifiers(p, d->mods, done | MOD_ASYNC | MOD_THROWS | MOD_RETHROWS);
            put_function(p, d);
            return;
        case DECL_VAR: case DECL_LET:
            put_modifiers(p, d->mods, done | MOD_ASYNC);
            put_var(p, d);
            return;
        default:
            put_modifiers(p, d->mods, 0);
            break;
    }
    switch (d->kind) {
        case DECL_IMPORT: put_import(p, d); return;
        case DECL_STRUCT: case DECL_CLASS: case DECL_ACTOR: case DECL_ENUM: case DECL_PROTOCOL: case DECL_EXTENSION:
            put_type_decl(p, d);
            return;
        case DECL_ENUM_CASE: put_enum_case(p, d); return;
        case DECL_TYPEALIAS: case DECL_ASSOCIATEDTYPE: put_alias(p, d); return;
        case DECL_PRECEDENCEGROUP: put_precedence_group(p, d); return;
        case DECL_OPERATOR: put_operator_decl(p, d); return;
        case DECL_MACRO: put_macro_decl(p, d); return;
        case DECL_POUND_EXPR: put_expr(p, d->as.pound_decl.expr); return;
        case DECL_IF_CONFIG: put_if_config(p, d->as.if_config.clauses, d->as.if_config.clause_count, false); return;
        case DECL_STMT: put_stmt(p, d->as.stmt_decl.stmt); return;
        case DECL_ERROR: fail(p, "a declaration that did not parse"); return;
        default: fail(p, "an unknown kind of declaration"); return;
    }
}

/* ---- Entry points ---- */

/* Does the file give an operator of the standard library, or one of its groups, another meaning? */
static bool redefines_operators(AstDecl *const *decls, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) {
        const AstDecl *d = decls[i];
        if (!d) continue;
        if (d->kind == DECL_OPERATOR && (d->mods & MOD_INFIX) &&
            (binary_strength(d->as.operator_decl.op) || sv_eq_cstr(d->as.operator_decl.op, "="))) return true;
        if (d->kind == DECL_PRECEDENCEGROUP &&
            ONE_OF(d->as.precedence_decl.name.name, "AssignmentPrecedence", "FunctionArrowPrecedence",
                   "TernaryPrecedence", "DefaultPrecedence", "LogicalDisjunctionPrecedence",
                   "LogicalConjunctionPrecedence", "ComparisonPrecedence", "NilCoalescingPrecedence",
                   "CastingPrecedence", "RangeFormationPrecedence", "AdditionPrecedence",
                   "MultiplicationPrecedence", "BitwiseShiftPrecedence")) return true;
        if (d->kind != DECL_IF_CONFIG) continue;
        for (uint32_t j = 0; j < d->as.if_config.clause_count; j++) {
            const AstIfConfigClause *c = &d->as.if_config.clauses[j];
            if (redefines_operators(c->decls, c->decl_count)) return true;
        }
    }
    return false;
}

typedef struct Source {
    const SourceFile *file;
    const AstDecl *decl;
    const AstExpr *expr;
    const AstType *type;
} Source;

static void put_source(Printer *p, const Source *s) {
    if (s->file) {
        p->own_operators = redefines_operators(s->file->decls, s->file->decl_count);
        put_items(p, NULL, s->file->decls, s->file->decl_count);
        put(p, "\n");
    } else if (s->decl) {
        put_decl(p, s->decl);
    } else if (s->type) {
        put_type(p, s->type);
    } else {
        put_expr(p, s->expr);
    }
}

/* Which `$` names are declared is known after the first round only, and also whether the names that replace them are
   free. Few trees need a second round. */
static char *print_source(Arena *arena, const Source *s, const DsPrintOptions *o, const char **why) {
    Printer p = { .keep_dollar = o && o->keep_dollar };
    uint32_t known = 0;
    for (uint32_t round = 0;; round++) {
        snprintf(p.prefix, sizeof(p.prefix), round ? "__ds%u_" : "__ds_", round);
        p.len = 0;
        p.clash = false;
        put_source(&p, s);
        if (p.why || (!p.clash && p.dollar_count == known)) break;
        known = p.dollar_count;
    }
    char *result = NULL;
    if (p.why) {
        if (why) *why = arena_copy_cstr(arena, p.why);
    } else {
        result = arena_copy_bytes(arena, p.text ? p.text : "", p.len);
        if (why) *why = NULL;
    }
    free(p.text);
    free(p.dollar);
    return result;
}

char *ds_print_file(Arena *arena, const SourceFile *sf, const DsPrintOptions *o, const char **why) {
    return print_source(arena, &(Source){ .file = sf }, o, why);
}

char *ds_print_decl(Arena *arena, const AstDecl *d, const DsPrintOptions *o, const char **why) {
    return print_source(arena, &(Source){ .decl = d }, o, why);
}

char *ds_print_expr(Arena *arena, const AstExpr *e, const DsPrintOptions *o, const char **why) {
    return print_source(arena, &(Source){ .expr = e }, o, why);
}

char *ds_print_type(Arena *arena, const AstType *t, const DsPrintOptions *o, const char **why) {
    return print_source(arena, &(Source){ .type = t }, o, why);
}
