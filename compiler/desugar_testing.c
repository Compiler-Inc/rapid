/* The macros of the testing library: `#expect`, `#require`, `@Test`, `@Suite`, `@Tag`, `#_sourceLocation`.
 *
 * What they expand to depends on how a condition is written and contains its source text, so this file works with the
 * tokens of the file (DsCtx.source) next to the tree. The result is what the reference compiler's macros write, apart
 * from three spellings with the same value: names that are unique are numbered, `#fileID` and `#filePath` stand for the
 * two names of the file, and comments inside of an expression are left out. */

#include "desugar_macro.h"
#include <stdio.h>
#include <string.h>

/* ---- Tokens and their text ---- */

bool mac_lex_file(Mac *m, SrcLoc loc) {
    if (m->tokens) return true;
    const StrView source = m->c->source;
    if (source.len == 0) return mac_refuse(m, loc, "this macro reports its source text, which was not passed on");
    uint32_t cap = source.len / 4 + 16;
    Token *list = ARENA_ALLOC_N(m->c->arena, Token, cap);
    Lexer lex;
    lexer_init(&lex, source.ptr, (uint32_t)source.len);
    uint32_t n = 0;
    for (;;) {
        const Token t = lexer_next(&lex);
        if (n == cap) {
            Token *more = ARENA_ALLOC_N(m->c->arena, Token, cap * 2);
            memcpy(more, list, cap * sizeof(Token));
            list = more;
            cap *= 2;
        }
        list[n++] = t;
        if (t.kind == TOK_EOF) break;
    }
    m->tokens = list;
    m->token_count = n;
    return true;
}

uint32_t mac_token_end(const Mac *m, uint32_t i) { return m->tokens[i].start + m->tokens[i].len; }
StrView mac_token_text(const Mac *m, uint32_t i) {
    return sv_make(m->c->source.ptr + m->tokens[i].start, m->tokens[i].len);
}

/* The text from the token `i` to the one before `end`; a version like 14.4.1 is several of them. */
static StrView text_between(const Mac *m, uint32_t i, uint32_t end) {
    return sv_make(m->c->source.ptr + m->tokens[i].start, mac_token_end(m, end - 1) - m->tokens[i].start);
}

/* The first token that ends after `offset`. */
uint32_t mac_token_at(const Mac *m, uint32_t offset) {
    uint32_t low = 0, high = m->token_count - 1;
    while (low < high) {
        const uint32_t mid = (low + high) / 2;
        if (mac_token_end(m, mid) > offset) high = mid;
        else low = mid + 1;
    }
    return low;
}

static bool opens(TokKind k) {
    return k == TOK_LPAREN || k == TOK_LBRACE || k == TOK_LBRACKET || k == TOK_STRING_HEAD;
}
static bool closes(TokKind k) {
    return k == TOK_RPAREN || k == TOK_RBRACE || k == TOK_RBRACKET || k == TOK_STRING_TAIL;
}

/* The token that closes the bracket at `i`, or 0. */
uint32_t mac_closing(const Mac *m, uint32_t i) {
    uint32_t depth = 0;
    for (; i < m->token_count; i++) {
        depth += opens(m->tokens[i].kind);
        if (closes(m->tokens[i].kind) && --depth == 0) return i;
    }
    return 0;
}

/* The last token of a macro's name: `#expect`, or `expect` in `#Testing::expect`. */
static uint32_t name_end(const Mac *m, uint32_t at) {
    const bool selected = at + 3 < m->token_count && m->tokens[at + 1].kind == TOK_COLON &&
                          m->tokens[at + 2].kind == TOK_COLON && m->tokens[at + 2].start == m->tokens[at + 1].start + 1;
    return selected ? at + 3 : at;
}

/* An expression and where it is written: it starts with the token `from`, and the text ends at `end`. */
typedef struct Part {
    const AstExpr *e;
    uint32_t from, end;
} Part;

/* The last token of a part, which may go on after it (`?.` after `a`). */
static uint32_t last_token(const Mac *m, Part p) { return mac_token_at(m, p.end - 1); }

static StrView part_text(const Mac *m, Part p) {
    const uint32_t start = m->tokens[p.from].start;
    return sv_make(m->c->source.ptr + start, p.end - start);
}

/* A text that nothing was put into has no buffer. */
static const char *text_of(const Text *t) { return t->len > 0 ? t->ptr : ""; }

/* ---- Text as a literal ---- */

/* The bytes of the line break at `s`, or 0. Those outside of ASCII are U+0085, U+2028 and U+2029. */
static uint32_t line_break(StrView s, size_t i) {
    const unsigned char *p = (const unsigned char *)s.ptr + i;
    const size_t left = s.len - i;
    if (p[0] == '\r') return left > 1 && p[1] == '\n' ? 2 : 1;
    if (p[0] >= '\n' && p[0] <= '\f') return 1;
    if (left > 1 && p[0] == 0xC2 && p[1] == 0x85) return 2;
    return left > 2 && p[0] == 0xE2 && p[1] == 0x80 && (p[2] == 0xA8 || p[2] == 0xA9) ? 3 : 0;
}

/* How many `#` a raw literal needs: one more than there are after a quote or backslash, which add up over several of
 * them in a row. 0 if there is nothing to escape. */
static uint32_t hashes_for(StrView s) {
    uint32_t run = 0, most = 0;
    bool raw = false, counting = false;
    for (size_t i = 0; i < s.len; i++) {
        if (s.ptr[i] == '"' || s.ptr[i] == '\\') {
            raw = counting = true;
        } else if (counting && s.ptr[i] == '#') {
            if (++run > most) most = run;
        } else {
            counting = false;
            run = 0;
        }
    }
    return raw ? most + 1 : 0;
}

/* As the reference compiler's macros quote it: raw if there is something to escape. */
static void put_quoted(Text *t, StrView s) {
    const uint32_t hashes = hashes_for(s);
    for (uint32_t i = 0; i < hashes; i++) mac_put(t, "#");
    mac_put(t, "\"");
    size_t plain = 0;
    for (size_t i = 0; i < s.len; i++) {
        const unsigned char ch = (unsigned char)s.ptr[i];
        const uint32_t wide = ch >= 0x80 ? line_break(s, i) : 0;
        if (ch >= 0x20 && ch != 0x7F && wide == 0) continue;
        mac_put(t, "%v\\", sv_make(s.ptr + plain, i - plain));
        for (uint32_t k = 0; k < hashes; k++) mac_put(t, "#");
        if (ch == '\n') mac_put(t, "n");
        else if (ch == '\r') mac_put(t, "r");
        else if (ch == '\t') mac_put(t, "t");
        else if (ch == 0) mac_put(t, "0");
        else if (wide > 0) mac_put(t, wide == 2 ? "u{85}" : (unsigned char)s.ptr[i + 2] == 0xA8 ? "u{2028}" : "u{2029}");
        else mac_put(t, "u{%s%s}", ch >> 4 == 7 ? "7" : ch >> 4 ? "1" : "", (const char[]){ "0123456789abcdef"[ch & 15], 0 });
        if (wide > 0) i += wide - 1;
        plain = i + 1;
    }
    mac_put(t, "%v\"", sv_make(s.ptr + plain, s.len - plain));
    for (uint32_t i = 0; i < hashes; i++) mac_put(t, "#");
}

/* Letters, digits and `_`: in other names the backticks are a part of the name. */
static bool is_word(StrView s) {
    for (size_t i = 0; i < s.len; i++) {
        const unsigned char ch = (unsigned char)s.ptr[i];
        const bool digit = ch >= '0' && ch <= '9';
        if (digit && i == 0) return false;
        if (!digit && ch != '_' && ch < 0x80 && !((ch | 0x20) >= 'a' && (ch | 0x20) <= 'z')) return false;
    }
    return s.len > 0;
}

/* The tick around a label that is no word, and nothing for others. */
static const char *tick_of(StrView label) { return label.len == 0 || is_word(label) ? "" : "`"; }

/* ---- What a check shows and calls ---- */

/* The expression as it is, as a description of it. */
static void put_shown(Mac *m, Text *shown, Part p) {
    StrView value;
    const StrView text = part_text(m, p);
    if (p.e->kind == EXPR_STRING && ds_string_value(m->c, text, &value)) {
        mac_put(shown, ".__fromStringLiteral(");
        put_quoted(shown, text);
        mac_put(shown, ", ");
        put_quoted(shown, value);
        mac_put(shown, ")");
        return;
    }
    mac_put(shown, ".__fromSyntaxNode(");
    put_quoted(shown, text);
    mac_put(shown, ")");
}

/* The call that checks a condition: its name and arguments, open for more of them, and what it shows. */
typedef struct Check {
    Text call, shown;
    const char *why;        /* the condition is refused */
} Check;

static const char k_lost[] = "the condition of this check was not found in the text";
static const char k_super[] = "a check of a member of 'super'";

static void put_value(Mac *m, Check *k, Part p) {
    mac_put(&k->call, "__checkValue(%e", p.e);
    put_shown(m, &k->shown, p);
}

/* `try`, `await` or `unsafe` in the expression, not counting what closures in it do. */
static bool has_effect(const Mac *m, Part p) {
    uint32_t braces = 0;
    for (uint32_t i = p.from; i < m->token_count && m->tokens[i].start < p.end; i++) {
        const Token t = m->tokens[i];
        if (t.kind == TOK_LBRACE) braces++;
        if (t.kind == TOK_RBRACE) braces--;
        const bool is_member = i > p.from && m->tokens[i - 1].kind == TOK_OP &&
                               m->c->source.ptr[mac_token_end(m, i - 1) - 1] == '.';
        if (braces == 0 && !is_member && (t.kw == KW_TRY || t.kw == KW_AWAIT || t.kw == KW_UNSAFE)) return true;
    }
    return false;
}

/* The operands of the operator that is written at `op`. */
static bool split_at(const Mac *m, Part p, SrcLoc op, const AstExpr *l, const AstExpr *r, Part *left, Part *right) {
    const uint32_t at = mac_token_at(m, op.offset);
    if (m->tokens[at].start != op.offset || at <= p.from || op.offset >= p.end) return false;
    *left = (Part){ l, p.from, mac_token_end(m, at - 1) };
    *right = (Part){ r, at + 1, p.end };
    return m->tokens[at + 1].start < p.end;
}

static DsWalk skip_type(void *ctx, AstType **slot, const DsScope *scope) {
    (void)ctx, (void)slot, (void)scope;
    return DS_SKIP;
}

/* `[Int?]` and `Int?` in an expression are written like optional chains; the arguments in `A<Int?>` are types. */
static bool type_has_chain(const AstType *t) {
    if (!t) return false;
    switch (t->kind) {
        case TYPE_OPTIONAL: return true;
        case TYPE_NAMED: return type_has_chain(t->as.named.base);
        case TYPE_ARRAY: case TYPE_IUO: return type_has_chain(t->as.unary.inner);
        case TYPE_DICT: return type_has_chain(t->as.dict.key) || type_has_chain(t->as.dict.value);
        case TYPE_METATYPE: return type_has_chain(t->as.metatype.base);
        case TYPE_TUPLE:
            for (uint32_t i = 0; i < t->as.tuple.elem_count; i++) {
                if (type_has_chain(t->as.tuple.elems[i].type)) return true;
            }
            return false;
        default: return false;
    }
}

static DsWalk find_chain(void *ctx, AstExpr **slot, const DsScope *scope) {
    (void)scope;
    const AstExpr *e = *slot;
    if (e->kind != EXPR_OPTIONAL_CHAIN && !(e->kind == EXPR_TYPE && type_has_chain(e->as.type_expr.type))) return DS_GO;
    *(bool *)ctx = true;
    return DS_STOP;
}

/* Is there an optional chain anywhere in the expression, be it in an argument or a closure? */
static bool has_chain(const AstExpr *e) {
    bool found = false;
    AstExpr *root = (AstExpr *)(uintptr_t)e;
    ds_walk_expr(&(DsVisitor){ .ctx = &found, .expr = find_chain, .type = skip_type }, &root, NULL);
    return found;
}

/* What a member, whose name is the token `at`, is taken from. A `?` that ends it is not a part of it. The member is
 * looked up with `?`, *optional, if there is a chain anywhere in the base: also in one that is no optional. */
static bool split_member(const Mac *m, Part p, const AstExpr *base, uint32_t at, Part *out, bool *optional) {
    if (at <= p.from) return false;
    uint32_t end = mac_token_end(m, at - 1);
    if (m->c->source.ptr[end - 1] != '.') return false;
    end--;
    const bool direct = base->kind == EXPR_OPTIONAL_CHAIN;
    *optional = direct || has_chain(base);
    if (end == m->tokens[at - 1].start) end = at - 1 > p.from ? mac_token_end(m, at - 2) : 0;
    if (direct && end > 0 && m->c->source.ptr[end - 1] != '?') return false;
    if (direct && end > 0) end--;
    *out = (Part){ direct ? base->as.unary.inner : base, p.from, end };
    return end > m->tokens[p.from].start;
}

/* The arguments between the parentheses at `open` and `close`. A comma may be a part of one, as in `[A<B, C>]`. */
static bool split_args(Mac *m, uint32_t open, uint32_t close, const AstCallArg *args, uint32_t count, Part *out) {
    if (count == 0) return close == open + 1;
    for (uint32_t n = 0, i = open + 1; n < count; n++) {
        const bool last = n + 1 == count;
        const uint32_t next = last ? close : mac_token_at(m, args[n + 1].loc.offset);
        if (!args[n].value || m->tokens[i].start != args[n].loc.offset || next <= i || next > close) return false;
        const bool comma = m->tokens[next - 1].kind == TOK_COMMA;
        if (!last && !comma) return false;
        const uint32_t end = comma ? next - 1 : next;
        if (args[n].label.len > 0) {
            if (i + 2 >= end || m->tokens[i + 1].kind != TOK_COLON) return false;
            i += 2;
        }
        if (end <= i) return false;
        out[n] = (Part){ args[n].value, i, mac_token_end(m, end - 1) };
        i = next;
    }
    return true;
}

static bool is_kind(const AstExpr *e, AstExprKind kind, const char *op) {
    return e->kind == kind && sv_eq_cstr(e->as.op_expr.op, op);
}

/* `f(1, b: 2)`, `a.f(1)`, `a?.f()`. False if the call is checked by its value only. */
static bool put_call(Mac *m, Check *k, Part p) {
    const AstExpr *callee = p.e->as.call.callee;
    const uint32_t count = p.e->as.call.arg_count;
    if (p.e->as.call.trailer_count > 0 || callee->kind == EXPR_CLOSURE) return false;
    uint32_t open = last_token(m, p), depth = 0, inouts = 0;
    const uint32_t close = open;
    while (open > p.from) {
        depth += closes(m->tokens[open].kind);
        depth -= opens(m->tokens[open].kind);
        if (depth == 0) break;
        open--;
    }
    const AstCallArg *args = p.e->as.call.args;
    Part *parts = ARENA_ALLOC_N(m->c->arena, Part, count + 1);
    if (open <= p.from || !split_args(m, open, close, args, count, parts)) return k->why = k_lost, false;
    for (uint32_t i = 0; i < count; i++) inouts += args[i].value->kind == EXPR_INOUT;
    if (inouts > 0 && count > 1) return false;
    const bool is_member = callee->kind == EXPR_MEMBER;
    Part base = {0};
    bool optional = false;
    if (is_member && !split_member(m, p, callee->as.member.base, open - 1, &base, &optional)) {
        return k->why = k_lost, false;
    }
    if (is_member && base.e->kind == EXPR_SUPER) return k->why = k_super, false;
    mac_put(&k->call, inouts ? "__checkInoutFunctionCall(" : "__checkFunctionCall(");
    if (is_member) {
        mac_put(&k->call, "%e.self,calling: {\n  " DOLLAR "0%s.%v(", base.e, optional ? "?" : "", mac_token_text(m, open - 1));
    } else {
        mac_put(&k->call, "(),calling: { %s\n  %e(", count == 0 ? "_ in" : "", callee);
    }
    for (uint32_t i = 0; i < count; i++) {
        const char *tick = tick_of(args[i].label);
        mac_put(&k->call, "%s%s%v%s%s%s" DOLLAR "%d", i ? "," : "", tick, args[i].label, tick, args[i].label.len ? ": " : "",
                inouts ? "&" : "", i + 1);
    }
    mac_put(&k->call, ")\n}");
    for (uint32_t i = 0; i < count; i++) mac_put(&k->call, ",%e", args[i].value);
    mac_put(&k->shown, ".__fromFunctionCall(");
    if (is_member) put_shown(m, &k->shown, base);
    else mac_put(&k->shown, "nil");
    const bool is_implicit = callee->kind == EXPR_IMPLICIT_MEMBER;
    mac_put(&k->shown, ",");
    put_quoted(&k->shown, is_member || is_implicit ? mac_token_text(m, open - 1)
                                                   : part_text(m, (Part){ callee, p.from, mac_token_end(m, open - 1) }));
    for (uint32_t i = 0; i < count; i++) {
        mac_put(&k->shown, ",(");
        if (args[i].label.len) put_quoted(&k->shown, mac_token_text(m, parts[i].from - 2));
        else mac_put(&k->shown, "nil");
        mac_put(&k->shown, ",");
        put_shown(m, &k->shown, parts[i]);
        mac_put(&k->shown, ")");
    }
    mac_put(&k->shown, ")");
    return true;
}

static bool put_property(Mac *m, Check *k, Part p) {
    Part base;
    bool optional;
    const uint32_t name = last_token(m, p);
    if (!split_member(m, p, p.e->as.member.base, name, &base, &optional)) return k->why = k_lost, false;
    if (base.e->kind == EXPR_SUPER) return k->why = k_super, false;
    mac_put(&k->call, "__checkPropertyAccess(%e.self,getting: { " DOLLAR "0%s.%v }", base.e, optional ? "?" : "",
            mac_token_text(m, name));
    mac_put(&k->shown, ".__fromPropertyAccess(");
    put_shown(m, &k->shown, base);
    mac_put(&k->shown, ",.__fromSyntaxNode(");
    put_quoted(&k->shown, mac_token_text(m, name));
    mac_put(&k->shown, "))");
    return true;
}

static bool put_operands(Mac *m, Check *k, Part p) {
    Part left, right;
    const AstExpr *e = p.e;
    const bool is_cast = e->kind == EXPR_CAST;
    const StrView op = is_cast ? e->as.cast.op : e->as.op_expr.op;
    const bool fits = split_at(m, p, e->loc, is_cast ? e->as.cast.expr : e->as.op_expr.lhs,
                               is_cast ? NULL : e->as.op_expr.rhs, &left, &right);
    if (!fits) return k->why = k_lost, false;
    if (is_cast) {
        const bool is = sv_eq_cstr(op, "is");
        if (!is) right.from++; /* the `?` of `as?` */
        mac_put(&k->call, "__checkCast(%e,%s: (%t).self", left.e, is ? "is" : "as", e->as.cast.type);
    } else {
        mac_put(&k->call, "__checkBinaryOperation(%e,{ " DOLLAR "0 %v " DOLLAR "1() },%e", left.e, op, right.e);
    }
    mac_put(&k->shown, ".__fromBinaryOperation(");
    put_shown(m, &k->shown, left);
    mac_put(&k->shown, ",\"%v\",", op);
    if (is_cast) {
        mac_put(&k->shown, ".__fromSyntaxNode(");
        put_quoted(&k->shown, part_text(m, right));
        mac_put(&k->shown, ")");
    } else {
        put_shown(m, &k->shown, right);
    }
    mac_put(&k->shown, ")");
    return true;
}

/* Is it a check or a location that was expanded before? In the condition it is still a macro. */
static bool was_macro(const Mac *m, Part p) {
    if (p.e->kind != EXPR_CALL || p.e->as.call.callee->kind != EXPR_MEMBER) return false;
    const StrView name = p.e->as.call.callee->as.member.member.name;
    return m->tokens[p.from].kind == TOK_HASH_IDENT &&
           (sv_eq_cstr(name, "__expected") || sv_eq_cstr(name, "__required") || sv_eq_cstr(name, "__here"));
}

/* Operators whose precedence the macro knows. */
static bool is_known_operator(StrView op) {
    static const char *const k_known[] = {
        "<<", ">>", "&<<", "&>>", "*", "/", "%", "&*", "&", "+", "-", "&+", "&-", "|", "^", "...", "..<", "??",
        "<", "<=", ">", ">=", "==", "!=", "===", "!==", "~=", "&&", "||", NULL
    };
    for (uint32_t i = 0; k_known[i]; i++) {
        if (sv_eq_cstr(op, k_known[i])) return true;
    }
    return false;
}

/* The last operand of an operator, NULL for other expressions. */
static const AstExpr *right_operand(const AstExpr *e) {
    if (e->kind == EXPR_BINARY || e->kind == EXPR_ASSIGN) return e->as.op_expr.rhs;
    return e->kind == EXPR_TERNARY ? e->as.ternary.else_expr : NULL;
}

/* Is there an operator that the macro does not know, outside of parentheses? */
static bool has_unknown_operator(Mac *m, const AstExpr *e) {
    DsVec open = {0};
    ds_push(m->c, &open, (void *)(uintptr_t)e);
    while (open.count > 0) {
        const AstExpr *x = (const AstExpr *)open.items[--open.count];
        if (x->kind == EXPR_BINARY && !is_known_operator(x->as.op_expr.op)) return true;
        const AstExpr *left = x->kind == EXPR_CAST ? x->as.cast.expr : x->kind == EXPR_TERNARY ? x->as.ternary.cond :
                              right_operand(x) ? x->as.op_expr.lhs : NULL;
        if (left) ds_push(m->c, &open, (void *)(uintptr_t)left);
        if (right_operand(x)) ds_push(m->c, &open, (void *)(uintptr_t)right_operand(x));
    }
    return false;
}

/* The macro does not see the operators and precedences of the file: one that it does not know takes all that is in front
 * of it as its left side, and what follows takes that. Is this how the expression is parsed? */
static bool splits_alike(Mac *m, const AstExpr *e) {
    const AstExpr *right = right_operand(e);
    if (!right) return true;
    if (has_unknown_operator(m, right)) return false;
    return e->kind != EXPR_BINARY || is_known_operator(e->as.op_expr.op) || !(right_operand(right) || right->kind == EXPR_CAST);
}

/* Chooses the check by how the condition is written. */
static void put_check(Mac *m, Check *k, Part p) {
    while (p.e->kind == EXPR_TUPLE && p.e->as.tuple.elem_count == 1 && p.e->as.tuple.elems[0].label.len == 0) {
        const uint32_t close = last_token(m, p);
        if (m->tokens[p.from].kind != TOK_LPAREN || m->tokens[close].kind != TOK_RPAREN || close <= p.from + 1) break;
        p = (Part){ p.e->as.tuple.elems[0].value, p.from + 1, mac_token_end(m, close - 1) };
    }
    bool done = false;
    if (was_macro(m, p)) {
        put_value(m, k, p);
        return;
    }
    if (!splits_alike(m, p.e)) {
        k->why = "a condition that depends on the precedence of an operator of the file";
        return;
    }
    switch (p.e->kind) {
        case EXPR_BINARY: done = put_operands(m, k, p); break;
        case EXPR_CAST:
            done = (sv_eq_cstr(p.e->as.cast.op, "is") || sv_eq_cstr(p.e->as.cast.op, "as?")) && put_operands(m, k, p);
            break;
        case EXPR_CALL: done = put_call(m, k, p); break;
        case EXPR_MEMBER: done = p.e->as.member.base && put_property(m, k, p); break;
        case EXPR_PREFIX:
            if (!is_kind(p.e, EXPR_PREFIX, "!") || !p.e->as.op_expr.rhs) break;
            mac_put(&k->shown, ".__fromNegation(");
            Part inner = { p.e->as.op_expr.rhs, p.from + 1, p.end };
            put_check(m, k, inner);
            mac_put(&k->shown, ", %s)", inner.e->kind == EXPR_TUPLE ? "true" : "false");
            done = true;
            break;
        default: break;
    }
    if (!done && !k->why) put_value(m, k, p);
}

/* ---- Comments in front of something ---- */

/* Where the comment that starts at `i` ends: a block may have others inside. */
static uint32_t comment_end(const char *s, uint32_t i, uint32_t end) {
    if (s[i + 1] == '/') {
        while (i < end && s[i] != '\n' && s[i] != '\r') i++;
        return i;
    }
    uint32_t depth = 0;
    do {
        const bool opening = s[i] == '/' && s[i + 1] == '*', closing_one = s[i] == '*' && s[i + 1] == '/';
        depth += opening;
        depth -= closing_one;
        i += opening || closing_one ? 2 : 1;
    } while (depth > 0 && i < end);
    return i;
}

/* The text of the comment. One over several lines loses its empty lines and the white space that all lines start with,
 * where the first line starts with what is in front of the comment (not before `floor`). */
static StrView comment_text(Mac *m, uint32_t from, uint32_t to, uint32_t floor) {
    const char *s = m->c->source.ptr;
    const StrView whole = sv_make(s, to);
    bool one_line = true;
    for (uint32_t i = from; i < to && one_line; i++) one_line = line_break(whole, i) == 0;
    if (one_line) return sv_make(s + from, to - from);
    while (from > floor && (s[from - 1] == ' ' || s[from - 1] == '\t')) from--;
    uint32_t common = 0;
    while (s[from + common] == ' ' || s[from + common] == '\t') common++;
    char *out = (char *)arena_alloc(m->c->arena, to - from, 1);
    size_t n = 0;
    for (int pass = 0; pass < 2; pass++) {
        for (uint32_t i = from; i < to;) {
            uint32_t end = i, same = 0;
            while (end < to && !line_break(whole, end)) end++;
            while (same < common && i + same < end && s[i + same] == s[from + same]) same++;
            if (end > i && pass == 0) {
                common = same;
            } else if (end > i) {
                if (n > 0) out[n++] = '\n';
                memcpy(out + n, s + i + common, end - i - common);
                n += end - i - common;
            }
            i = end < to ? end + line_break(whole, end) : end;
        }
    }
    return sv_make(out, n);
}

/* The comments that stand in front of the token `at`, on lines of their own and with no empty line after them. */
static uint32_t put_comments(Mac *m, uint32_t at, Text *out, uint32_t count) {
    const char *s = m->c->source.ptr;
    const uint32_t end = m->tokens[at].start;
    uint32_t i = at > 0 ? mac_token_end(m, at - 1) : 0;
    /* The rest of the line belongs to what is before it. */
    for (bool same_line = at > 0; same_line && i < end;) {
        if (s[i] == '\n') break;
        i = s[i] == '/' ? comment_end(s, i, end) : i + 1;
    }
    const uint32_t floor = i;
    struct { uint32_t from, to; } *found = ARENA_ALLOC_N(m->c->arena, __typeof__(*found), (end - i) / 2 + 1);
    uint32_t n = 0, lines = 0;
    while (i < end) {
        if (s[i] != '/') {
            if (s[i] == '\n' && ++lines == 2) n = 0;
            i++;
            continue;
        }
        const uint32_t from = i;
        lines = 0;
        i = comment_end(s, i, end);
        found[n].from = from;
        found[n++].to = i;
    }
    for (uint32_t k = 0; k < n; k++) {
        const StrView text = sv_make(s + found[k].from, found[k].to - found[k].from);
        const uint32_t before = k > 0 ? found[k - 1].to : floor;
        const bool line = text.ptr[1] == '/';
        const bool doc = line ? text.len > 2 && text.ptr[2] == '/' : text.len > 4 && text.ptr[2] == '*';
        mac_put(out, "%s.__%s(", count++ ? "," : "", line ? doc ? "documentationLine" : "line"
                                                                  : doc ? "documentationBlock" : "block");
        put_quoted(out, line ? text : comment_text(m, found[k].from, found[k].to, before));
        mac_put(out, ")");
    }
    return count;
}

/* ---- #expect and #require ---- */

/* Is the use inside of a `try` (which does not count with `ignore_try`), `await` or `unsafe` in the same body? In an
 * argument of another macro only what is in there counts. */
static bool is_marked(const Mac *m, const DsScope *scope, bool ignore_try) {
    for (uint32_t i = m->effect_count; i > 0 && m->effects[i - 1].scope == scope; i--) {
        if (m->effects[i - 1].expr->kind == EXPR_POUND_EXPR) return false;
        if (!ignore_try || m->effects[i - 1].expr->kind != EXPR_TRY) return true;
    }
    return false;
}

/* Is it `( throws : X . self`, in the tokens from the parenthesis on? */
static bool throws_type(const Mac *m, uint32_t open) {
    const uint32_t close = mac_closing(m, open);
    if (!close || m->tokens[open + 2].kind != TOK_COLON || !sv_eq_cstr(mac_token_text(m, open + 1), "throws")) return false;
    uint32_t end = open + 3;
    while (end < close && m->tokens[end].kind != TOK_COMMA) end = opens(m->tokens[end].kind) ? mac_closing(m, end) + 1 : end + 1;
    return end > open + 4 && sv_eq_cstr(mac_token_text(m, end - 1), "self") && sv_eq_cstr(mac_token_text(m, end - 2), ".");
}

static void note_expect(Mac *m, uint32_t offset) {
    if (m->expect_count == m->expect_cap) {
        uint32_t *more = ARENA_ALLOC_N(m->c->arena, uint32_t, m->expect_cap * 2 + 8);
        if (m->expect_count) memcpy(more, m->expects, m->expect_count * sizeof(uint32_t));
        m->expects = more;
        m->expect_cap = m->expect_cap * 2 + 8;
    }
    m->expects[m->expect_count++] = offset;
}

/* Is there an `#expect` in the tokens that is the same macro as the one around it, at the offset `around`: with a
 * condition, or with a type of error? A macro cannot be used in its own expansion. `#require` and other errors have
 * several declarations, and which one is meant is up to the type checker. */
static bool has_same_expect(const Mac *m, uint32_t around, uint32_t from, uint32_t end, bool throws) {
    for (uint32_t k = m->expect_count; k > 0 && m->expects[k - 1] >= around; k--) {
        const uint32_t i = mac_token_at(m, m->expects[k - 1]);
        if (i < from || i + 2 >= end) continue;
        const uint32_t open = name_end(m, i) + 1;
        const uint32_t close = m->tokens[open].kind == TOK_LPAREN ? mac_closing(m, open) : 0;
        if (!close) continue;
        const bool labeled = m->tokens[open + 2].kind == TOK_COLON;
        if (throws ? throws_type(m, open) : !labeled && m->tokens[close + 1].kind != TOK_LBRACE) return true;
    }
    return false;
}

typedef struct Use {
    Part condition, throws, performing, location;
    bool matcher;           /* `throws:` comes after what is performed, and is a closure */
    DsVec comments;         /* AstExpr */
} Use;

static bool sort_arg(Mac *m, Use *u, StrView label, Part p, SrcLoc loc) {
    if (sv_eq_cstr(label, "throws")) {
        u->matcher = u->performing.e != NULL;
        u->throws = p;
    } else if (sv_eq_cstr(label, "performing")) {
        u->performing = p;
    } else if (sv_eq_cstr(label, "sourceLocation")) {
        u->location = p;
    } else if (label.len > 0) {
        return mac_refuse_name(m, loc, "a check with the argument is not expanded:", label);
    } else {
        ds_push(m->c, &u->comments, (void *)(uintptr_t)p.e);
        if (!u->condition.e) u->condition = p;
    }
    return true;
}

/* Finds the arguments and closures of the macro at the token `at`. */
static bool read_use(Mac *m, const AstExpr *e, uint32_t at, Use *u) {
    static const char k_no_args[] = "the arguments of this check were not found in the text";
    const uint32_t count = e->as.pound.arg_count;
    Part *parts = ARENA_ALLOC_N(m->c->arena, Part, count + 1);
    uint32_t i = name_end(m, at) + 1;
    if (m->tokens[i].kind == TOK_LPAREN) {
        const uint32_t close = mac_closing(m, i);
        if (!close || !split_args(m, i, close, e->as.pound.args, count, parts)) return mac_refuse(m, e->loc, k_no_args);
        i = close + 1;
    } else if (count > 0) {
        return mac_refuse(m, e->loc, k_no_args);
    }
    for (uint32_t k = 0; k < count; k++) {
        if (!sort_arg(m, u, e->as.pound.args[k].label, parts[k], e->loc)) return false;
    }
    for (uint32_t k = 0; k < e->as.pound.trailer_count; k++) {
        const AstTrailingClosure *c = &e->as.pound.trailers[k];
        if (c->label.len > 0) i += 2;
        if (i >= m->token_count || m->tokens[i].kind != TOK_LBRACE) return mac_refuse(m, e->loc, k_no_args);
        const uint32_t close = mac_closing(m, i);
        const StrView label = c->label.len ? c->label : sv_from_cstr("performing");
        if (!sort_arg(m, u, label, (Part){ c->closure, i, mac_token_end(m, close) }, e->loc)) return false;
        i = close + 1;
    }
    if (u->throws.e ? !u->performing.e : u->performing.e || !u->condition.e) {
        return mac_refuse(m, e->loc, "a check without a condition, or with only one of 'throws' and 'performing'");
    }
    return true;
}

/* A closure that is only one statement is shown as that. */
static Part body_of(const Mac *m, Part p) {
    if (p.e->kind != EXPR_CLOSURE || p.e->as.closure.body_count != 1) return p;
    uint32_t close = last_token(m, p);
    if (m->tokens[close - 1].kind == TOK_SEMI) close--;
    for (uint32_t i = p.from + 1, depth = 0; i < close; i++) {
        if (depth == 0 && m->tokens[i].kw == KW_IN) return p; /* it has a signature */
        depth += opens(m->tokens[i].kind);
        depth -= closes(m->tokens[i].kind);
    }
    return (Part){ p.e, p.from + 1, mac_token_end(m, close - 1) };
}

/* The value in the text `let x = ...`. */
bool mac_expression(Mac *m, const Text *t, SrcLoc loc, AstExpr **out) {
    AstDecl **decls;
    uint32_t count;
    if (!mac_parse(m, t, loc, &decls, &count)) return false;
    *out = decls[0]->as.var_decl.bindings[0].init;
    return true;
}

bool mac_expand_source_location(Mac *m, AstExpr **slot) {
    Text t = { .c = m->c };
    mac_put(&t, "let x = Testing.SourceLocation.__here()\n");
    if (!mac_expression(m, &t, (*slot)->loc, slot)) return false;
    m->c->rewrites++;
    return true;
}

static void put_comment_list(Mac *m, Text *t, const Use *u, uint32_t at) {
    Text list = { .c = m->c };
    uint32_t n = put_comments(m, at, &list, 0);
    bool literals = true;
    const uint32_t first = u->throws.e ? 0 : 1;
    for (uint32_t i = first; i < u->comments.count; i++) {
        const AstExpr *e = (const AstExpr *)u->comments.items[i];
        literals &= e->kind == EXPR_STRING || e->kind == EXPR_STRING_INTERP;
    }
    mac_put(t, literals ? "[%s" : "([%s", text_of(&list));
    for (uint32_t i = first; i < u->comments.count; i++) mac_put(t, "%s%e", n++ ? "," : "", (AstExpr *)u->comments.items[i]);
    mac_put(t, literals ? "]" : "] as [Testing.Comment?]).compactMap(\\.self)");
}

/* `#require(throws:)` gives the error, but `__required()` can also give it as an Optional. The declared result of the
 * macro decides that in the reference compiler; here ` as X` says it. */
static bool put_error_type(Mac *m, Text *t, const Use *u, SrcLoc loc) {
    if (u->matcher) {
        mac_put(t, " as any Swift.Error");
        return true;
    }
    const uint32_t last = last_token(m, u->throws);
    if (last < u->throws.from + 2 || !sv_eq_cstr(mac_token_text(m, last), "self") || !sv_eq_cstr(mac_token_text(m, last - 1), ".")) {
        return mac_refuse(m, loc, "a check that gives an error whose type is not known here");
    }
    mac_put(t, " as %v", text_between(m, u->throws.from, last - 1));
    return true;
}

bool mac_expand_check(Mac *m, AstExpr **slot, const DsScope *scope, bool required, bool unused) {
    AstExpr *e = *slot;
    if (!mac_lex_file(m, e->loc)) return false;
    const uint32_t at = mac_token_at(m, e->loc.offset);
    if (at + 1 >= m->token_count || m->tokens[at].start != e->loc.offset || m->tokens[at].kind != TOK_HASH_IDENT) {
        return mac_refuse(m, e->loc, "this check is not in the text of the file");
    }
    Use u = {0};
    if (!read_use(m, e, at, &u)) return false;
    const uint32_t open = name_end(m, at) + 1;
    if (!required) note_expect(m, e->loc.offset);
    if (u.condition.e && !u.performing.e) {
        if (u.condition.e->kind == EXPR_ASSIGN) return mac_refuse(m, e->loc, "a check of an assignment");
        if (!required && has_same_expect(m, e->loc.offset, open, mac_closing(m, open), false)) {
            return mac_refuse(m, e->loc, "'#expect' in the condition or comment of another one");
        }
    }
    if (u.throws.e && !u.matcher && !required && m->tokens[open].kind == TOK_LPAREN && throws_type(m, open) &&
        has_same_expect(m, e->loc.offset, open + 1, last_token(m, u.performing), true)) {
        return mac_refuse(m, e->loc, "'#expect(throws:)' with a type inside of another one");
    }
    const bool by_value = is_marked(m, scope, required);
    Check k = { .call = { .c = m->c }, .shown = { .c = m->c } };
    const Part what = u.throws.e ? u.throws : u.condition;
    if (u.matcher) put_shown(m, &k.shown, body_of(m, what));
    else if (by_value || has_effect(m, what)) put_value(m, &k, what);
    else put_check(m, &k, what);
    if (k.why) return mac_refuse(m, e->loc, k.why);
    Text t = { .c = m->c };
    if (u.throws.e) {
        /* what is thrown is only shown like a condition, and never called */
        mac_put(&t, "let x = Testing.__checkClosureCall(");
        if (u.matcher) mac_put(&t, "performing: %e,throws: %e", u.performing.e, u.throws.e);
        else mac_put(&t, "throws: %e,performing: %e", u.throws.e, u.performing.e);
    } else {
        mac_put(&t, "let x = Testing.");
        mac_append(&t, &k.call);
    }
    mac_put(&t, ",expression: %s,comments: ", k.shown.ptr);
    put_comment_list(m, &t, &u, at);
    mac_put(&t, ",isRequired: %s,sourceLocation: ", required ? "true" : "false");
    if (u.location.e) mac_put(&t, "%e", u.location.e);
    else mac_put(&t, "Testing.SourceLocation.__here()");
    mac_put(&t, ").%s()", required ? "__required" : "__expected");
    if (required && u.throws.e && !unused && !put_error_type(m, &t, &u, e->loc)) return false;
    mac_put(&t, "\n");
    if (!mac_expression(m, &t, e->loc, slot)) return false;
    m->c->rewrites++;
    return true;
}

/* ---- Attributes of declarations ---- */

#define HIDDEN(what) \
    "@available(*, deprecated, message: \"This " what " is an implementation detail of the testing library. " \
    "Do not use it directly.\")\n"
#define MARKED "unsafe try await Testing.__requiringUnsafe(Testing.__requiringTry(Testing.__requiringAwait("

/* Can it be written without the backticks wherever a function is named? */
static bool is_plain_name(StrView s) {
    return is_word(s) && !sv_eq_cstr(s, "self") && !sv_eq_cstr(s, "Self") && !sv_eq_cstr(s, "init") && !sv_eq_cstr(s, "_");
}

typedef struct Marked {
    Mac *m;
    AstDecl *d;
    const AstAttr *attr;
    const AstDecl *owner;
    AstType *owner_type;    /* `Outer.Inner`, or NULL at the top of the file */
    uint32_t first;         /* token of the declaration */
    uint32_t end_line, end_col;
    Text args;              /* `displayName: ...,traits: [...]` */
    Text arguments;         /* `,arguments: {...}` */
    Text guards, limits;    /* `#available(...)` conditions, and `#unavailable(...)` */
    uint32_t guard_count, limit_count;
    bool unavailable;       /* everywhere: the test is never called */
    bool parameterized;
    StrView thunk, generator;
} Marked;

static bool refuse_mark(const Marked *k, const char *why) { return mac_refuse(k->m, k->attr->loc, why); }

static bool is_container(const AstDecl *d) {
    return d && (d->kind == DECL_STRUCT || d->kind == DECL_ENUM || d->kind == DECL_CLASS || d->kind == DECL_ACTOR ||
                 d->kind == DECL_EXTENSION);
}

static bool has_attr(const AstDecl *d, const char *name) {
    for (uint32_t i = 0; i < d->attrs.count; i++) {
        StrView n = d->attrs.items[i].name;
        if (n.len > 0 && n.ptr[0] == '@') n = sv_make(n.ptr + 1, n.len - 1);
        if (sv_eq_cstr(n, name)) return true;
    }
    return false;
}

/* `@Test` and `@Testing.Test` are the same. */
static bool is_repeated(const AstDecl *d, const char *name) {
    uint32_t count = 0;
    for (uint32_t i = 0; i < d->attrs.count; i++) {
        const StrView n = d->attrs.items[i].name;
        const size_t len = strlen(name);
        if (n.len < len || memcmp(n.ptr + n.len - len, name, len) != 0) continue;
        count += n.len == len || n.ptr[n.len - len - 1] == '@' || strchr(".:", n.ptr[n.len - len - 1]) != NULL;
    }
    return count > 1;
}

/* The type that the declaration is in. */
static bool find_owner(Marked *k) {
    Mac *m = k->m;
    if (!k->owner) return true;
    bool limited = has_attr(k->owner, "available");
    for (const DsScope *s = m->owner_scope; s; s = s->parent) limited |= s->decl && has_attr(s->decl, "available");
    if (limited && k->d->kind != DECL_VAR) return refuse_mark(k, "a test or suite in a type or extension with '@available'");
    if (k->owner->kind == DECL_EXTENSION) {
        if (k->owner->as.type_decl.where_clause.req_count > 0) return refuse_mark(k, "a test in an extension with conditions");
        k->owner_type = k->owner->as.type_decl.ext_type;
    } else {
        k->owner_type = mac_qualified_type(m, k->owner, m->owner_scope);
        if (k->owner->as.type_decl.generics.param_count > 0) k->owner_type = NULL;
    }
    for (const DsScope *s = m->owner_scope; s; s = s->parent) {
        if (!is_container(s->decl) || s->decl->as.type_decl.generics.param_count > 0) k->owner_type = NULL;
    }
    return k->owner_type || refuse_mark(k, "this macro in a local or generic type");
}

/* Where the declaration starts and ends: after the `{` ... `}` that follows its name. */
static bool find_extent(Marked *k, StrView name) {
    Mac *m = k->m;
    if (!mac_lex_file(m, k->attr->loc)) return false;
    const uint32_t at = mac_token_at(m, k->attr->loc.offset);
    uint32_t i = at;
    if (m->tokens[at].start != k->attr->loc.offset) return refuse_mark(k, "this declaration is not in the text of the file");
    const char *want = name.ptr;
    if (want < m->c->source.ptr || want >= m->c->source.ptr + m->c->source.len) {
        return refuse_mark(k, "this declaration is not in the text of the file");
    }
    i = mac_token_at(m, (uint32_t)(want - m->c->source.ptr));
    if (i <= at) return refuse_mark(k, "the name in front of the macro");
    while (i < m->token_count && m->tokens[i].kind != TOK_LBRACE) {
        const uint32_t skip = opens(m->tokens[i].kind) ? mac_closing(m, i) : i;
        i = (skip ? skip : m->token_count) + 1;
    }
    const uint32_t close = i < m->token_count ? mac_closing(m, i) : 0;
    if (!close) return refuse_mark(k, "this declaration has no body");
    k->end_line = m->tokens[close].line;
    k->end_col = m->tokens[close].col + 1;
    k->first = at;
    uint32_t start = k->d->loc.offset;
    for (uint32_t a = 0; a < k->d->attrs.count; a++) {
        if (k->d->attrs.items[a].loc.offset < start) start = k->d->attrs.items[a].loc.offset;
    }
    k->first = mac_token_at(m, start);
    return true;
}

static bool is_version(StrView s) {
    uint32_t dots = 0;
    for (size_t i = 0; i < s.len; i++) {
        if (s.ptr[i] == '.') dots++;
        else if (s.ptr[i] < '0' || s.ptr[i] > '9') return false;
    }
    return s.len > 0 && dots <= 2 && s.ptr[0] != '.' && s.ptr[s.len - 1] != '.';
}

/* From this version on, or up to it if `until`. */
static void put_available(Marked *k, const AstAttr *a, StrView platform, StrView version, StrView message, bool until,
                          Text *traits) {
    const char *test = mac_format(k->m, until ? "#unavailable(%.*s %.*s)" : "#available(%.*s %.*s, *)", (int)platform.len,
                                  platform.ptr, (int)version.len, version.ptr);
    uint32_t *count = until ? &k->limit_count : &k->guard_count;
    mac_put(until ? &k->limits : &k->guards, "%s%s", (*count)++ ? "," : "", test);
    mac_put(traits, ",.__available(\"%v\", %s: (", platform, until ? "obsoleted" : "introduced");
    size_t from = 0;
    uint32_t numbers = 0;
    for (size_t i = 0; i <= version.len; i++) {
        if (i < version.len && version.ptr[i] != '.') continue;
        mac_put(traits, "%s%v", numbers++ ? ", " : "", sv_make(version.ptr + from, i - from));
        from = i + 1;
    }
    while (numbers++ < 3) mac_put(traits, ", nil");
    mac_put(traits, "), message: %v, sourceLocation: Testing.SourceLocation(__uncheckedFileID: #fileID, filePath: #filePath, "
            "line: %d, column: %d)) {\n  if %s {\n    return true\n  }\n  return false\n}",
            message.len ? message : sv_from_cstr("nil"), a->loc.line, a->loc.col, test);
}

/* `@available(macOS 15, iOS 18, *)` and `@available(macOS, introduced: 15, obsoleted: 26, message: "x")`. What only
 * warns is left out. `swift` and a platform without the test need an `#if` in the expansion, which is not made.
 * The traits come in three groups: unavailable, introduced, obsoleted. */
static bool read_available(Marked *k, const AstAttr *a, Text traits[3]) {
    static const char k_other[] = "a test with this kind of '@available'";
    /* The parser has expanded named versions in raw_args. Read that list for
     * both the runtime guards and the traits, keeping the attribute's location. */
    DsCtx args = { .arena = k->m->c->arena, .source = a->raw_args };
    Mac tokens = { .c = &args };
    if (!args.source.len || !mac_lex_file(&tokens, a->loc)) return refuse_mark(k, k_other);
    const Mac *m = &tokens;
    const uint32_t close = m->tokens[0].kind == TOK_LPAREN ? mac_closing(m, 0) : 0;
    if (!close) return refuse_mark(k, k_other);
    StrView platform = {0}, version = {0}, message = {0}, end_version = {0};
    bool unavailable = false;
    for (uint32_t i = 1; i < close; i += 2) {
        uint32_t end = i;
        while (end < close && m->tokens[end].kind != TOK_COMMA) end++;
        const StrView word = mac_token_text(m, i);
        const uint32_t n = end - i;
        if (n == 0) return refuse_mark(k, k_other);
        if (sv_eq_cstr(word, "swift") || sv_eq_cstr(word, "noasync")) {
            return refuse_mark(k, k_other);
        }
        if (n == 1 && i == 1) {
            platform = word;                            /* the long form, or `*` */
        } else if (n == 1 && sv_eq_cstr(word, "unavailable") && sv_eq_cstr(platform, "*")) {
            unavailable = true;
        } else if (n == 1) {
            if (!sv_eq_cstr(word, "*") && !sv_eq_cstr(word, "deprecated")) return refuse_mark(k, k_other);
        } else if (m->tokens[i + 1].kind != TOK_COLON) {
            const StrView v = text_between(m, i + 1, end);     /* the short form */
            if (!is_version(v)) return refuse_mark(k, k_other);
            put_available(k, a, word, v, sv_empty(), false, &traits[1]);
        } else if (n > 2) {
            if (sv_eq_cstr(word, "introduced")) version = text_between(m, i + 2, end);
            else if (sv_eq_cstr(word, "obsoleted")) end_version = text_between(m, i + 2, end);
            else if (sv_eq_cstr(word, "message")) message = text_between(m, i + 2, end);
            else if (!sv_eq_cstr(word, "deprecated") && !sv_eq_cstr(word, "renamed")) return refuse_mark(k, k_other);
        } else {
            return refuse_mark(k, k_other);
        }
        i = end - 1;
    }
    if (unavailable) {
        k->unavailable = true;
        mac_put(&traits[0], ",.__unavailable(message: %v, sourceLocation: Testing.SourceLocation(__uncheckedFileID: #fileID, "
                "filePath: #filePath, line: %d, column: %d))", message.len ? message : sv_from_cstr("nil"), a->loc.line,
                a->loc.col);
    }
    for (int until = 0; until < 2; until++) {
        const StrView v = until ? end_version : version;
        if (v.len == 0) continue;
        if (!is_version(v) || platform.len == 0) return refuse_mark(k, k_other);
        put_available(k, a, platform, v, message, until, &traits[1 + until]);
    }
    return true;
}

/* The arguments of the attribute, then the comments in front, then availability. */
static bool read_args(Marked *k, AstIdent name) {
    Mac *m = k->m;
    AstCallArg *args;
    uint32_t count, i = 0, traits = 0;
    if (!ds_parse_attr_args(m->c, k->attr, &args, &count)) return refuse_mark(k, "the arguments of this macro do not parse");
    const bool raw = name.backticked && !is_plain_name(name.name);
    if (count > 0 && args[0].label.len == 0 && args[0].value->kind == EXPR_STRING_INTERP) {
        return refuse_mark(k, "the name of a test has to be constant");
    }
    if (count > 0 && args[0].label.len == 0 && args[0].value->kind == EXPR_STRING) {
        if (raw) return refuse_mark(k, "a test with two names");
        mac_put(&k->args, "displayName: %e,", args[0].value);
        i = 1;
    } else if (raw) {
        mac_put(&k->args, "displayName: ");
        put_quoted(&k->args, name.name);
        mac_put(&k->args, ",");
    }
    mac_put(&k->args, "traits: [");
    for (; i < count && args[i].label.len == 0; i++) mac_put(&k->args, "%s%e", traits++ ? "," : "", args[i].value);
    Text comments = { .c = m->c }, available[3] = { { .c = m->c }, { .c = m->c }, { .c = m->c } };
    traits = put_comments(m, k->first, &comments, traits);
    for (uint32_t a = 0; a < k->d->attrs.count; a++) {
        const AstAttr *other = &k->d->attrs.items[a];
        StrView n = other->name;
        if (n.len > 0 && n.ptr[0] == '@') n = sv_make(n.ptr + 1, n.len - 1);
        if (sv_eq_cstr(n, "available") && !read_available(k, other, available)) return false;
    }
    /* each of them starts with a comma */
    mac_put(&k->args, "%s", text_of(&comments));
    for (int group = 0; group < 3; group++) {
        if (available[group].len == 0) continue;
        mac_put(&k->args, "%s", text_of(&available[group]) + (traits == 0));
        traits++;
    }
    mac_put(&k->args, "]");
    for (const uint32_t first = i; i < count; i++) {
        const bool fits = i == first ? sv_eq_cstr(args[i].label, "arguments") : args[i].label.len == 0;
        if (!fits) return mac_refuse_name(m, k->attr->loc, "this macro does not have the argument", args[i].label);
        mac_put(&k->arguments, "%s{%e}", i == first ? ",arguments: " : ",", args[i].value);
        k->parameterized = true;
        if (i == first + 2) return refuse_mark(k, "a test with more than two collections of arguments");
    }
    return true;
}

static void put_bounds(const Marked *k, Text *t) {
    mac_put(t, "sourceBounds: Testing.__SourceBounds(__uncheckedLowerBound: Testing.SourceLocation(__uncheckedFileID: #fileID, "
            "filePath: #filePath, line: %d, column: %d), upperBound: (%d, %d))", k->attr->loc.line, k->attr->loc.col + 1,
            k->end_line, k->end_col);
}

/* A new name, spelled with DOLLAR. */
static StrView new_name(Mac *m, const char *stem) {
    const StrView name = ds_fresh(m->c, stem);
    const char *text = mac_format(m, DOLLAR "%.*s", (int)name.len - 1, name.ptr + 1);
    return sv_from_cstr(text);
}

/* What the library looks for in the object file. */
static void put_record(const Marked *k, Text *t, const char *kind) {
    mac_put(t, "@section(\"__DATA_CONST,__swift5_tests\")\n@used\n" HIDDEN("property")
            "private nonisolated %slet %v: Testing.__TestContentRecord = (\n  0x74657374,\n  0,\n"
            "  { outValue, type, _, _ in\n    Testing.Test.__store(%v, into: outValue, asTypeAt: type)\n  },\n  %s,\n  0\n)\n",
            k->owner ? "static " : "", new_name(k->m, "test_record"), k->generator, kind);
}

/* Adds the declaration without its attribute, and what the text declares. */
static bool finish(Marked *k, Text *t, DsVec *out) {
    Mac *m = k->m;
    AstDecl **decls;
    uint32_t count;
    ds_push(m->c, out, k->d);
    if (k->owner) {
        if (!mac_end_members(m, t, k->attr->loc, out)) return false;
    } else {
        if (!mac_parse(m, t, k->attr->loc, &decls, &count)) return false;
        for (uint32_t i = 0; i < count; i++) ds_push(m->c, out, decls[i]);
    }
    k->d->attrs = mac_without_attr(m, k->d->attrs, k->attr);
    return true;
}

/* A static property without a use: it is an error in a generic type, whose parameters an extension does not show. */
static void put_extension_check(const Marked *k, Text *t) {
    bool in_extension = k->owner && k->owner->kind == DECL_EXTENSION;
    for (const DsScope *s = k->owner ? k->m->owner_scope : NULL; s; s = s->parent) {
        in_extension |= s->decl->kind == DECL_EXTENSION;
    }
    if (in_extension) mac_put(t, "private static let %v: Void = ()\n", new_name(k->m, "test_check"));
}

/* ---- @Suite ---- */

bool mac_expand_suite(Mac *m, const AstDecl *owner, AstDecl *d, const AstAttr *attr, DsVec *out) {
    Marked k = { .m = m, .d = d, .attr = attr, .owner = owner, .args = { .c = m->c }, .arguments = { .c = m->c },
                 .guards = { .c = m->c }, .limits = { .c = m->c } };
    if (d->kind == DECL_EXTENSION || d->kind == DECL_PROTOCOL) return refuse_mark(&k, "'@Suite' on something else than a type");
    const AstIdent name = d->as.type_decl.name;
    if (is_repeated(d, "Suite")) return refuse_mark(&k, "'@Suite' more than once");
    if (d->as.type_decl.generics.param_count > 0) return refuse_mark(&k, "'@Suite' on a generic type");
    if (!find_owner(&k) || !find_extent(&k, name.name) || !read_args(&k, name)) return false;
    if (k.parameterized || has_attr(d, "available")) return refuse_mark(&k, "'@Suite' with arguments or '@available'");
    Text t = { .c = m->c };
    if (owner) mac_begin_members(&t, owner->kind);
    put_extension_check(&k, &t);
    k.generator = new_name(m, "test_suite");
    mac_put(&t, HIDDEN("property") "@Sendable private %sfunc %v() async -> Testing.Test {\n  .__type(\n    %n.self,\n    ",
            owner ? "static " : "", k.generator, &name);
    mac_append(&t, &k.args);
    mac_put(&t, ",");
    put_bounds(&k, &t);
    mac_put(&t, "\n  )\n}\n");
    put_record(&k, &t, "0b1");
    return finish(&k, &t, out);
}

/* ---- @Test ---- */

/* Is the name, a part of the source, written in backticks? */
static bool is_escaped(const Mac *m, StrView name) {
    return name.ptr > m->c->source.ptr && name.ptr < m->c->source.ptr + m->c->source.len && name.ptr[-1] == '`';
}

static bool has_opaque(const AstType *t) {
    if (!t) return false;
    switch (t->kind) {
        case TYPE_OPAQUE: return true;
        case TYPE_OPTIONAL: case TYPE_IUO: case TYPE_ARRAY: case TYPE_EXISTENTIAL: return has_opaque(t->as.unary.inner);
        case TYPE_DICT: return has_opaque(t->as.dict.key) || has_opaque(t->as.dict.value);
        case TYPE_ATTRIBUTED: return has_opaque(t->as.attributed.inner);
        case TYPE_METATYPE: return has_opaque(t->as.metatype.base);
        case TYPE_NAMED:
            for (uint32_t i = 0; i < t->as.named.generic_arg_count; i++) {
                if (has_opaque(t->as.named.generic_args[i])) return true;
            }
            return has_opaque(t->as.named.base);
        case TYPE_TUPLE:
            for (uint32_t i = 0; i < t->as.tuple.elem_count; i++) {
                if (has_opaque(t->as.tuple.elems[i].type)) return true;
            }
            return false;
        default: return false;
    }
}

/* The type without `borrowing`, `@Sendable` and the like around it; those inside of it stay. */
static const AstType *unmarked(const AstType *t) {
    while (t->kind == TYPE_ATTRIBUTED) t = t->as.attributed.inner;
    return t;
}

/* The call that is made up hands the value on, which is an error for `sending` in language mode 6. */
static bool is_sent(const AstType *t) {
    for (; t->kind == TYPE_ATTRIBUTED; t = t->as.attributed.inner) {
        if (ast_has_specifier(t, "sending")) return true;
    }
    return false;
}

/* `x arg0:Int,_ arg1:String`, and `x: arg0,arg1`. */
static bool put_params(const Marked *k, Text *params, Text *passed) {
    const AstDecl *d = k->d;
    for (uint32_t i = 0; i < d->as.func_decl.param_count; i++) {
        const AstParam *p = &d->as.func_decl.params[i];
        const StrView label = p->label;
        const bool blank = sv_eq_cstr(label, "_");
        const char *tick = tick_of(label);
        const bool simple = p->type && !is_sent(p->type) && p->attrs.count == 0 && !p->is_variadic;
        if (!simple) return refuse_mark(k, "a test with a parameter that is more than a name and a type");
        if (has_opaque(p->type)) return refuse_mark(k, "'@Test' on a generic function");
        if (blank && is_escaped(k->m, label)) return refuse_mark(k, "a parameter with the label '_' in backticks");
        mac_put(params, "%s%s%v%s arg%d:%t", i ? "," : "", tick, label, tick, i, p->type);
        mac_put(passed, i ? "," : "");
        if (!blank) mac_put(passed, "%s%v%s: ", tick, label, tick);
        mac_put(passed, "arg%d", i);
    }
    return true;
}

/* How XCTest would name the method, for a program that runs its tests with that. NULL for most tests. */
static const char *selector_of(const Marked *k) {
    const StrView name = k->d->as.func_decl.name.name;
    if (!sv_starts_with_cstr(name, "test") || k->d->as.func_decl.param_count > 0) return NULL;
    if (k->owner && (k->owner->kind == DECL_STRUCT || k->owner->kind == DECL_ENUM)) return NULL;
    for (const DsScope *s = k->owner ? k->m->owner_scope : NULL; s; s = s->parent) {
        if (s->decl->kind == DECL_STRUCT || s->decl->kind == DECL_ENUM) return NULL;
    }
    const uint64_t mods = k->d->mods;
    const char *suffix = mods & MOD_ASYNC ? "WithCompletionHandler:" : mods & MOD_THROWS ? "AndReturnError:" : "";
    return mac_format(k->m, "Testing.__xcTestCompatibleSelector(\"%.*s%s\")", (int)name.len, name.ptr, suffix);
}

static void put_body(const Marked *k, Text *t, const char *passed, const char *selector) {
    const AstDecl *d = k->d;
    const AstIdent *name = &d->as.func_decl.name;
    const bool is_static = (d->mods & (MOD_STATIC | MOD_CLASS)) != 0;
    if (k->unavailable) return;
    if (!k->owner) {
        mac_put(t, "_ = " MARKED "%n(%s))))\n", name, passed);
        return;
    }
    if (is_static) {
        mac_put(t, "_ = " MARKED "%t.%n(%s))))\n", k->owner_type, name, passed);
        return;
    }
    if (selector) {
        mac_put(t, "if try await Testing.__invokeXCTestMethod(%s, onInstanceOf: %t.self, sourceLocation: "
                "Testing.SourceLocation(__uncheckedFileID: #fileID, filePath: #filePath, line: %d, column: %d)) {\n  return\n}\n",
                selector, k->owner_type, name->loc.line, name->loc.col);
    }
    const StrView self = new_name(k->m, "test_self");
    mac_put(t, "%s %v = " MARKED "%t())))\n", d->mods & MOD_MUTATING ? "var" : "let", self, k->owner_type);
    mac_put(t, "_ = " MARKED "%v.%n(%s))))\n", self, name, passed);
}

/* Leaves the function with `result` where the test is not available. */
static void put_guards(const Marked *k, Text *t, const char *result) {
    if (k->limit_count > 0) mac_put(t, "guard %s else {\n  return %s\n}\n", text_of(&k->limits), result);
    if (k->guard_count > 0) mac_put(t, "guard %s else {\n  return %s\n}\n", text_of(&k->guards), result);
}

/* The function that runs the test. */
static bool put_thunk(const Marked *k, Text *t, const char *selector) {
    const AstDecl *d = k->d;
    Text passed = { .c = k->m->c };
    Text *params = t;
    mac_put(t, HIDDEN("function") "@Sendable private %sfunc %v(", k->owner ? "static " : "", k->thunk);
    if (!put_params(k, params, &passed)) return false;
    mac_put(t, ") async throws -> Void {\n");
    put_guards(k, t, "");
    /* A function that is not async and says nothing about its actor runs on the one the library chooses. */
    const bool direct = (d->mods & (MOD_ASYNC | MOD_NONISOLATED)) || has_attr(d, "MainActor") ||
                        has_attr(d, "_Concurrency.MainActor") || has_attr(d, "_Concurrency::MainActor");
    if (direct) {
        put_body(k, t, text_of(&passed), selector);
    } else {
        Text again = { .c = k->m->c };
        const StrView local = new_name(k->m, "test_local");
        mac_put(t, "@Sendable func %v(", local);
        if (!put_params(k, params, &again)) return false;
        mac_put(t, "%s_:isolated (any _Concurrency.Actor)?=Testing.__defaultSynchronousIsolationContext) async throws {\n",
                d->as.func_decl.param_count ? "," : "");
        put_body(k, t, text_of(&passed), selector);
        mac_put(t, "}\ntry await %v(%s)\n", local, text_of(&passed));
    }
    mac_put(t, "}\n");
    return true;
}

/* The library's description of the test. Without `runs` it is the one for a platform that is too old. */
static void put_description(const Marked *k, Text *t, const char *selector, bool runs) {
    const AstDecl *d = k->d;
    const AstIdent name = d->as.func_decl.name;
    Text shown = { .c = k->m->c };
    const char *tick = name.backticked && !is_plain_name(name.name) ? "`" : "";
    mac_put(&shown, "%s%v%s(", tick, name.name, tick);
    for (uint32_t i = 0; i < d->as.func_decl.param_count; i++) {
        const StrView label = d->as.func_decl.params[i].label;
        tick = is_escaped(k->m, label) && !is_plain_name(label) ? "`" : "";
        mac_put(&shown, "%s%v%s:", tick, label, tick);
    }
    mac_put(&shown, ")");
    mac_put(t, ".__function(\n  named: ");
    put_quoted(t, sv_make(shown.ptr, shown.len));
    if (k->owner) mac_put(t, ",\n  in: %t.self", k->owner_type);
    else mac_put(t, ",\n  in: nil as Swift.Never.Type?");
    mac_put(t, ",\n  xcTestCompatibleSelector: %s,\n  ", selector ? selector : "nil");
    mac_append(t, &k->args);
    if (runs) mac_append(t, &k->arguments);
    mac_put(t, ",");
    put_bounds(k, t);
    if (!runs) {
        mac_put(t, ",\n  testFunction: {}\n)\n");
        return;
    }
    mac_put(t, ",\n  parameters: [");
    for (uint32_t i = 0; i < d->as.func_decl.param_count; i++) {
        const AstParam *p = &d->as.func_decl.params[i];
        const bool two = p->label.ptr != p->name.name.ptr;
        mac_put(t, "%s(firstName: \"%v\",secondName: ", i ? "," : "", p->label);
        if (two) mac_put(t, "\"%v\"", p->name.name);
        else mac_put(t, "nil");
        mac_put(t, ",type: (%t).self)", unmarked(p->type));
    }
    mac_put(t, "],\n  testFunction: %v\n)\n", k->thunk);
}

bool mac_expand_test(Mac *m, const AstDecl *owner, AstDecl *d, const AstAttr *attr, DsVec *out) {
    Marked k = { .m = m, .d = d, .attr = attr, .owner = owner, .args = { .c = m->c }, .arguments = { .c = m->c },
                 .guards = { .c = m->c }, .limits = { .c = m->c } };
    if (d->kind != DECL_FUNC || !d->as.func_decl.has_body) return refuse_mark(&k, "'@Test' on something else than a function");
    const AstIdent name = d->as.func_decl.name;
    if (is_repeated(d, "Test")) return refuse_mark(&k, "'@Test' more than once");
    if (d->as.func_decl.generics.param_count > 0) return refuse_mark(&k, "'@Test' on a generic function");
    if (!find_owner(&k) || !find_extent(&k, name.name) || !read_args(&k, name)) return false;
    if (k.parameterized != (d->as.func_decl.param_count > 0)) {
        return refuse_mark(&k, "'@Test' needs 'arguments' if the function has parameters, and only then");
    }
    k.thunk = new_name(m, "test_run");
    k.generator = new_name(m, "test");
    const char *selector = selector_of(&k);
    Text t = { .c = m->c };
    if (owner) mac_begin_members(&t, owner->kind);
    put_extension_check(&k, &t);
    if (!put_thunk(&k, &t, selector)) return false;
    /* What the arguments are may need the platform: without that the test has none. */
    if (k.parameterized && has_attr(d, "available")) {
        const StrView other = new_name(m, "test_unavailable");
        mac_put(&t, HIDDEN("property") "private %snonisolated func %v() async -> Testing.Test {\n  ", owner ? "static " : "", other);
        put_description(&k, &t, selector, false);
        mac_put(&t, "}\n" HIDDEN("property") "@Sendable private %sfunc %v() async -> Testing.Test {\n",
                owner ? "static " : "", k.generator);
        put_guards(&k, &t, mac_format(m, "await %.*s()", (int)other.len, other.ptr));
        mac_put(&t, "return ");
    } else {
        mac_put(&t, HIDDEN("property") "@Sendable private %sfunc %v() async -> Testing.Test {\n  return ",
                owner ? "static " : "", k.generator);
    }
    put_description(&k, &t, selector, true);
    mac_put(&t, "}\n");
    put_record(&k, &t, k.parameterized ? "0b10" : "0");
    return finish(&k, &t, out);
}

/* ---- @Tag ---- */

static bool is_tag(const AstType *t) {
    if (!t || t->kind != TYPE_NAMED || !sv_eq_cstr(t->as.named.name.name, "Tag")) return false;
    const AstType *base = t->as.named.base;
    return !base || (base->kind == TYPE_NAMED && !base->as.named.base && sv_eq_cstr(base->as.named.name.name, "Testing"));
}

/* Is the member in an extension of `Tag`, or in a type in there? `Self` is only a tag directly in the first one. */
static bool is_in_tag(const Mac *m, const AstDecl *owner, const AstType *type) {
    const AstDecl *outer = owner;
    for (const DsScope *s = m->owner_scope; s; s = s->parent) outer = s->decl;
    const AstType *in = outer && outer->kind == DECL_EXTENSION ? outer->as.type_decl.ext_type : NULL;
    if (type->kind == TYPE_SELF) return outer == owner && is_tag(in);
    if (!is_tag(type)) return false;
    while (in && in->kind == TYPE_NAMED && !is_tag(in)) in = in->as.named.base;
    return is_tag(in);
}

bool mac_expand_tag(Mac *m, const AstDecl *owner, AstDecl *d, const AstAttr *attr, DsVec *out) {
    Marked k = { .m = m, .d = d, .attr = attr, .owner = owner };
    AstPatternBinding *b = d->kind == DECL_VAR && d->as.var_decl.binding_count == 1 ? &d->as.var_decl.bindings[0] : NULL;
    const bool fits = b && b->type && !b->init && b->accessor_count == 0 && b->pattern->kind == PAT_IDENT &&
                      (d->mods & MOD_STATIC) && owner;
    if (!fits) return refuse_mark(&k, "'@Tag' on something else than a static property without a value in a type");
    if (!is_in_tag(m, owner, b->type)) return refuse_mark(&k, "'@Tag' outside of an extension of 'Tag', or on another type");
    if (!find_owner(&k)) return false;
    Text t = { .c = m->c };
    mac_put(&t, "get {\n  Testing.Tag.__fromStaticMember(of: %t.self, ", k.owner_type);
    put_quoted(&t, b->pattern->as.ident.name);
    mac_put(&t, ")\n}");
    if (!mac_set_accessors(m, b, &t, attr->loc)) return false;
    d->attrs = mac_without_attr(m, d->attrs, attr);
    ds_push(m->c, out, d);
    return true;
}
