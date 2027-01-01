#include "parser.h"
#include "lexer.h"
#include "number_literal.h"
#include "text_literal.h"

#include <stddef.h>
#include <stdio.h>
#include <string.h>

#define PARSER_MAX_DEPTH 1024
#define PARSER_MAX_ERRORS 128

/* The innermost declaration context. Order matters: everything from CTX_STRUCT on is a type body. */
typedef enum DeclCtx {
    CTX_FILE = 0,
    CTX_LOCAL, /* function/closure/accessor/statement body */
    CTX_STRUCT,
    CTX_CLASS,
    CTX_ACTOR,
    CTX_ENUM,
    CTX_PROTOCOL,
    CTX_EXTENSION,
} DeclCtx;

typedef struct Parser {
    Arena *arena;
    Lexer lex;
    Token tok;
    Token prev;

    bool allow_trailing_closure;
    bool in_switch_case;
    bool in_var_init;
    bool in_if_config_cond;
    bool in_let_pattern;         /* inside the pattern of a `let`/`var` binding */
    bool closure_has_params;     /* innermost closure declares explicit parameters (`$0` not allowed) */
    bool source_location_open;   /* an unclosed `#sourceLocation(file:line:)` is active */
    bool silent_speculative;
    bool is_interface;           /* a generated module interface: declarations without bodies (never changes) */
    bool is_expansion;           /* made by a macro: `$x` may be declared (never changes) */
    SrcLoc place;                /* of all that it holds; line 0: each thing has its own (never changes) */
    const OperatorTable *operators; /* declared infix operators, or NULL (never changes) */
    DeclCtx ctx;                 /* what kind of declaration context we are directly in */
    uint32_t if_cond_parens;     /* paren nesting inside the current `#if` condition */
    uint32_t depth;

    uint32_t error_count;
    ParseError first_error;

    /* A cache of a fact about the source text, so rewinding neither saves nor restores it. */
    uint32_t no_decl_from, no_decl_to;   /* the modifier words in this range lead to no declaration */
    SrcLoc block_end;            /* the closing brace of the last block, for whoever asked for the block */
    AstDecl **aliases;           /* see SourceFile. Rewinding takes none out */
    uint32_t alias_count, alias_cap;
} Parser;

typedef struct ParserState {
    Lexer lex;
    Token tok;
    Token prev;
    bool allow_trailing_closure;
    bool in_switch_case;
    bool in_var_init;
    bool in_if_config_cond;
    bool in_let_pattern;         /* inside the pattern of a `let`/`var` binding */
    bool closure_has_params;     /* innermost closure declares explicit parameters (`$0` not allowed) */
    bool source_location_open;   /* an unclosed `#sourceLocation(file:line:)` is active */
    bool silent_speculative;
    DeclCtx ctx;                 /* what kind of declaration context we are directly in */
    uint32_t if_cond_parens;     /* paren nesting inside the current `#if` condition */
    uint32_t depth;
    uint32_t error_count;
    ParseError first_error;
} ParserState;

/* Saving and rewinding happen for every few tokens, so only the interpolation frames in use are copied. */
static inline void copy_lexer(Lexer *to, const Lexer *from) {
    memcpy(to, from, offsetof(Lexer, interp));
    const uint32_t near = from->interp_depth < LEX_NEAR_INTERP ? from->interp_depth : LEX_NEAR_INTERP;
    for (uint32_t i = 0; i < near; i++) to->interp[i] = from->interp[i];
    memcpy(&to->prev, &from->prev, sizeof(Lexer) - offsetof(Lexer, prev));
}

static inline ParserState p_save(const Parser *p) {
    ParserState s;
    copy_lexer(&s.lex, &p->lex);
    s.tok = p->tok;
    s.prev = p->prev;
    s.allow_trailing_closure = p->allow_trailing_closure;
    s.in_switch_case = p->in_switch_case;
    s.in_var_init = p->in_var_init;
    s.in_if_config_cond = p->in_if_config_cond;
    s.in_let_pattern = p->in_let_pattern;
    s.closure_has_params = p->closure_has_params;
    s.source_location_open = p->source_location_open;
    s.ctx = p->ctx;
    s.if_cond_parens = p->if_cond_parens;
    s.silent_speculative = p->silent_speculative;
    s.depth = p->depth;
    s.error_count = p->error_count;
    s.first_error = p->first_error;
    return s;
}

static inline void p_restore(Parser *p, ParserState s) {
    bool saw_unterm = p->lex.unterminated_comment;
    copy_lexer(&p->lex, &s.lex);
    if (saw_unterm) p->lex.unterminated_comment = true;
    p->tok = s.tok;
    p->prev = s.prev;
    p->allow_trailing_closure = s.allow_trailing_closure;
    p->in_switch_case = s.in_switch_case;
    p->in_var_init = s.in_var_init;
    p->in_if_config_cond = s.in_if_config_cond;
    p->in_let_pattern = s.in_let_pattern;
    p->closure_has_params = s.closure_has_params;
    p->source_location_open = s.source_location_open;
    p->ctx = s.ctx;
    p->if_cond_parens = s.if_cond_parens;
    p->silent_speculative = s.silent_speculative;
    p->depth = s.depth;
    p->error_count = s.error_count;
    p->first_error = s.first_error;
}

static inline SrcLoc tok_loc(const Parser *p, Token t) {
    SrcLoc loc;
    loc.offset = t.start;
    loc.len = t.len;
    loc.line = p->place.line ? p->place.line : t.line;
    loc.col = p->place.line ? p->place.col : t.col;
    return loc;
}

static inline StrView p_text(const Parser *p, Token t) {
    return sv_make(p->lex.src + t.start, t.len);
}

static inline bool p_at(const Parser *p, TokKind k) {
    return p->tok.kind == k;
}

static inline bool p_at_kw(const Parser *p, KwKind kw) {
    return p->tok.kind == TOK_IDENT && p->tok.kw == kw;
}

static inline bool p_at_op(const Parser *p, const char *op) {
    if (p->tok.kind != TOK_OP) return false;
    return sv_eq_cstr(p_text(p, p->tok), op);
}

static inline bool p_op_starts_with(const Parser *p, char c) {
    return p->tok.kind == TOK_OP && p->tok.len > 0 && p->lex.src[p->tok.start] == c;
}

/* ---- Operator fixity ----
   The language decides prefix/postfix/infix purely from the characters touching the operator. */

static bool op_left_bound(const Parser *p, Token t) {
    if (t.start == 0) return false;
    const char *s = p->lex.src;
    char c = s[t.start - 1];
    switch (c) {
        case ' ': case '\t': case '\r': case '\n': case '\v': case '\f': case '\0':
        case '(': case '[': case '{': case ',': case ';': case ':':
            return false;
        case '/': /* end of a block comment counts as whitespace */
            return !(t.start >= 2 && s[t.start - 2] == '*');
        case (char)0xA0: /* no-break space */
            return !(t.start >= 2 && s[t.start - 2] == (char)0xC2);
        default:
            return true;
    }
}

static bool op_right_bound(const Parser *p, Token t, bool left_bound) {
    uint32_t end = t.start + t.len;
    if (end >= p->lex.len) return false;
    const char *s = p->lex.src;
    char next = end + 1 < p->lex.len ? s[end + 1] : '\0';
    switch (s[end]) {
        case ' ': case '\t': case '\r': case '\n': case '\v': case '\f': case '\0':
        case ')': case ']': case '}': case ',': case ';': case ':':
            return false;
        case '.': /* `x^.y` is postfix, `^.y` is prefix */
            return !left_bound;
        case '/':
            return next != '/' && next != '*';
        case (char)0xC2:
            return next != (char)0xA0;
        default:
            return true;
    }
}

typedef enum OpFixity { FIXITY_INFIX, FIXITY_PREFIX, FIXITY_POSTFIX } OpFixity;

static OpFixity op_fixity(const Parser *p, Token t) {
    bool lb = op_left_bound(p, t);
    bool rb = op_right_bound(p, t, lb);
    return lb == rb ? FIXITY_INFIX : lb ? FIXITY_POSTFIX : FIXITY_PREFIX;
}

static void p_error(Parser *p, const char *msg);
static void p_error_in(Parser *p, Token t, uint32_t at, const char *msg);

/* An interpolation in a single-line string must end on its line; only a multi-line string nested in it
   may contain line breaks. The current token starts a line: which literal's interpolation is it in? */
static void p_check_interp_newline(Parser *p) {
    uint32_t depth = p->lex.interp_depth;
    if (p->tok.kind == TOK_STRING_TAIL) return; /* its literal is already left: see parse_string_interp */
    if (p->tok.kind == TOK_STRING_HEAD) depth--; /* the lexer has already entered the nested literal */
    if (depth > 0 && !lexer_interp(&p->lex, depth).is_multiline) p_error(p, "unterminated string literal");
}

static bool starts_with(StrView s, const char *with) {
    const size_t n = strlen(with);
    return s.len >= n && !memcmp(s.ptr, with, n);
}

static bool is_extended_regex(StrView s) {
    uint32_t hashes = 0;
    while (hashes < s.len && s.ptr[hashes] == '#') hashes++;
    return hashes && hashes < s.len && s.ptr[hashes] == '/';
}

/* What the stock compiler says about a token that is none. */
static TextFault token_fault(Parser *p, Token t) {
    static const char open[] = "\xE2\x80\x9C", close[] = "\xE2\x80\x9D";
    const StrView rest = sv_make(p->lex.src + t.start, p->lex.len - t.start);
    const char c = rest.len ? rest.ptr[0] : 0;
    if (c >= '0' && c <= '9') return number_fault(p->arena, rest);
    if (is_extended_regex(rest)) {
        bool many_lines;
        TextFault fault = {0};
        text_regex_length(rest, &many_lines, &fault.message);
        return fault;
    }
    if (c == '"' || c == '#' || c == ')') return (TextFault){"unterminated string literal", 0};
    if (c == '\'') return (TextFault){"single-quoted string literal found, use '\"'", 0};
    if (c == '$') return (TextFault){"'$' is not an identifier; use backticks to escape it", 0};
    for (uint32_t i = 0; i + 1 < t.len; i++)
        if (rest.ptr[i] == '*' && rest.ptr[i + 1] == '/') return (TextFault){"unexpected end of block comment", i};
    if (starts_with(rest, open) || starts_with(rest, close)) {
        /* The one that closes is found first. */
        uint32_t at = 0;
        while (at < rest.len && rest.ptr[at] != '\n' && !starts_with(sv_make(rest.ptr + at, rest.len - at), close)) at++;
        return (TextFault){"unicode curly quote found, replace with '\"'", at < rest.len && rest.ptr[at] != '\n' ? at : 0};
    }
    return (TextFault){c == '`' ? "invalid token" : "invalid character in source file", 0};
}

/* Rules about the current token that hold wherever it is consumed, also in regions that are only skipped. */
static void p_check_token(Parser *p) {
    Token t = p->tok;
    if (t.kind == TOK_INVALID) {
        const TextFault fault = token_fault(p, t);
        p_error_in(p, t, fault.at, fault.message);
        return;
    }
    if (t.len > 2) return;
    const char *text = p->lex.src + t.start;
    char next = t.start + t.len < p->lex.len ? text[t.len] : '\0';
    if (t.len == 1 && text[0] == '=') {
        if (next == ' ' && t.start > 0 && text[-1] == ' ') return;
        if (op_fixity(p, t) != FIXITY_INFIX) p_error(p, "'=' must have consistent whitespace on both sides");
    } else if (text[t.len - 1] == '.' && (t.len == 1 || text[0] == '?')) {
        /* `foo. bar`: a dot that touches what is before it must also touch the member name */
        if ((next | 0x20) >= 'a' && (next | 0x20) <= 'z') return;
        t.start += t.len - 1; /* the `.` of `?.` */
        t.len = 1;
        if (op_fixity(p, t) != FIXITY_POSTFIX) return;
        const char *after = p->lex.src + t.start + 1, *end = p->lex.src + p->lex.len;
        while (after < end && (*after == ' ' || *after == '\t')) after++;
        if (after == end || strchr("\r\n)]},;:", *after)) p_error_in(p, t, 0, "expected member name following '.'");
        else p_error(p, "extraneous whitespace after '.' is not permitted");
    }
}

/* What the lexer finds wrong comes before what the parser would say about it. */
static void p_check_lexer(Parser *p, Token before) {
    if (p->tok.kind == TOK_INVALID) p_check_token(p);
    if (p->lex.unterminated_comment && !p->error_count)
        p_error_in(p, before, p->lex.len - 1 - before.start, "unterminated '/*' comment");
}

static Token p_advance(Parser *p) {
    if (p->tok.kind == TOK_OP) p_check_token(p);
    Token cur = p->tok;
    p->prev = cur;
    p->tok = lexer_next(&p->lex);
    p_check_lexer(p, cur);
    if (p->lex.interp_depth > 0 && (p->tok.flags & TOK_FLAG_AT_BOL)) p_check_interp_newline(p);
    return cur;
}

static Token p_consume_op_char(Parser *p, char c) {
    Token cur = p->tok;
    if (cur.kind == TOK_OP && cur.len > 0 && p->lex.src[cur.start] == c) {
        if (cur.len == 1) {
            return p_advance(p);
        }
        cur.len = 1;
        p->prev = cur;
        p->tok.start += 1;
        p->tok.len -= 1;
        p->tok.col += 1;
        p->tok.flags &= (uint8_t)~(TOK_FLAG_SPACE_LEFT | TOK_FLAG_AT_BOL);
        p->tok.flags |= TOK_FLAG_SPLIT;
        return cur;
    }
    return cur;
}

static void p_error_at(Parser *p, SrcLoc loc, StrView text, const char *msg) {
    if (!p->silent_speculative && p->error_count == 0) p->first_error = (ParseError){.loc = loc, .msg = msg, .tok_text = text};
    p->error_count++;
}

static void p_error(Parser *p, const char *msg) { p_error_at(p, tok_loc(p, p->tok), p_text(p, p->tok), msg); }

/* `at` bytes behind the start of a token, perhaps on a later line. */
static void p_error_in(Parser *p, Token t, uint32_t at, const char *msg) {
    SrcLoc loc = tok_loc(p, t);
    const char *from = p->lex.src + t.start;
    for (uint32_t i = 0; i < at; i++) {
        loc.col++;
        if (from[i] != '\n') continue;
        loc.line++;
        loc.col = 1;
    }
    loc.offset += at;
    loc.len = 1;
    p_error_at(p, loc, sv_make(from + at, t.start + at < p->lex.len ? 1 : 0), msg);
}

static bool p_expect(Parser *p, TokKind k, const char *msg) {
    if (p->tok.kind == k) {
        p_advance(p);
        return true;
    }
    p_error(p, msg);
    return false;
}

static bool p_expect_op(Parser *p, const char *op, const char *msg) {
    if (p_at_op(p, op)) {
        p_advance(p);
        return true;
    }
    p_error(p, msg);
    return false;
}

static inline void p_skip_semis(Parser *p) {
    while (p->tok.kind == TOK_SEMI) p_advance(p);
}

/* `;` only separates; it can neither lead a list nor be doubled up. */
static void p_reject_stray_semis(Parser *p) {
    if (p->tok.kind != TOK_SEMI) return;
    p_error(p, "unexpected ';' separator");
    p_skip_semis(p);
}

/* After a statement or declaration: consume one `;`, or require that the next one starts a new line. */
static void p_end_of_item(Parser *p, const char *msg) {
    switch (p->tok.kind) {
        case TOK_SEMI:
            p_advance(p);
            return;
        case TOK_EOF: case TOK_RBRACE:
        case TOK_HASH_ELSEIF: case TOK_HASH_ELSE: case TOK_HASH_ENDIF:
            return;
        default:
            break;
    }
    if ((p->tok.flags & TOK_FLAG_AT_BOL) || p->prev.kind == TOK_SEMI || p->prev.kind == TOK_HASH_ENDIF) return;
    if (p->in_switch_case &&
        (p_at_kw(p, KW_CASE) || p_at_kw(p, KW_DEFAULT) ||
         (p->tok.kind == TOK_ATTR && sv_eq_cstr(p_text(p, p->tok), "@unknown")))) return;
    p_error(p, msg);
}

static const char *const MSG_CONSECUTIVE_STMTS = "consecutive statements on a line must be separated by ';'";
static const char *const MSG_CONSECUTIVE_DECLS = "consecutive declarations on a line must be separated by ';'";

/* Generic arena-backed growable list helper */
#define DECL_VEC(Name, T) \
    typedef struct Name { T *data; uint32_t len; uint32_t cap; } Name; \
    static inline void Name##_push(Arena *a, Name *v, T item) { \
        if (v->len == v->cap) { \
            uint32_t ncap = v->cap == 0 ? 4 : v->cap * 2; \
            T *ndata = ARENA_ALLOC_N(a, T, ncap); \
            if (v->len > 0) memcpy(ndata, v->data, sizeof(T) * v->len); \
            v->data = ndata; \
            v->cap = ncap; \
        } \
        v->data[v->len++] = item; \
    }

DECL_VEC(DeclVec, AstDecl *)
DECL_VEC(StmtVec, AstStmt *)
DECL_VEC(ExprVec, AstExpr *)
DECL_VEC(TypeVec, AstType *)
DECL_VEC(AttrVec, AstAttr)
DECL_VEC(SpecVec, StrView)
DECL_VEC(ParamVec, AstParam)
DECL_VEC(GParamVec, AstGenericParam)
DECL_VEC(GReqVec, AstGenericReq)
DECL_VEC(CallArgVec, AstCallArg)
DECL_VEC(TrailerVec, AstTrailingClosure)
DECL_VEC(AccessorVec, AstAccessor)

static void note_alias(Parser *p, AstDecl *alias) {
    DeclVec v = {p->aliases, p->alias_count, p->alias_cap};
    DeclVec_push(p->arena, &v, alias);
    p->aliases = v.data;
    p->alias_count = v.len;
    p->alias_cap = v.cap;
}
DECL_VEC(BindingVec, AstPatternBinding)
DECL_VEC(EnumElemVec, AstEnumCaseElem)
DECL_VEC(IfCfgVec, AstIfConfigClause)
DECL_VEC(CondVec, AstCondition)
DECL_VEC(SwitchCaseVec, AstSwitchCase)
DECL_VEC(CatchVec, AstCatchClause)
DECL_VEC(CaptureVec, AstCaptureItem)
DECL_VEC(TupleTypeVec, AstTupleTypeElem)
DECL_VEC(TuplePatVec, AstTuplePatElem)
DECL_VEC(PatVec, AstPattern *)
DECL_VEC(DictElemVec, AstDictElem)
DECL_VEC(ClosureParamVec, AstClosureParam)
DECL_VEC(KeyPathVec, AstKeyPathComp)
DECL_VEC(NameVec, StrView)

/* Precedence groups: the standard ones from loose to tight, then those declared in the source. */
typedef uint32_t OpGroup;
enum {
    GROUP_ASSIGNMENT, GROUP_ARROW, GROUP_TERNARY, GROUP_DEFAULT, GROUP_OR, GROUP_AND, GROUP_COMPARISON,
    GROUP_COALESCING, GROUP_CASTING, GROUP_RANGE, GROUP_ADDITION, GROUP_MULTIPLICATION, GROUP_SHIFT,
    GROUP_UNKNOWN, /* of an operator that is not declared in any file we know */
    GROUP_DECLARED,
};
#define GROUP_NONE UINT32_MAX

/* Which operators may be taken: those that bind tighter than `group`, or also those in it if not `strict`. */
typedef struct FoldBound {
    OpGroup group;
    bool strict;
    bool in_pattern; /* a `=` ends the pattern of `if case a + b = c` */
} FoldBound;
#define ANY_OPERATOR ((FoldBound){ GROUP_NONE, false, false })

/* Forward declarations */
static AstDecl *parse_decl(Parser *p, bool allow_stmt);
static AstStmt *parse_stmt(Parser *p);
static AstStmt **parse_stmt_block(Parser *p, uint32_t *out_count);
static AstType *parse_type(Parser *p);
static AstType *parse_primary_type(Parser *p);
static AstType *parse_composition_type(Parser *p);
static AstExpr *parse_expr(Parser *p);
static AstExpr *parse_prefix_expr(Parser *p);
static AstExpr *parse_operator_expr(Parser *p);
static AstExpr *parse_operators(Parser *p, AstExpr *lhs, FoldBound bound);
static bool p_at_if_config_boundary(const Parser *p);
static bool probe_payload_pattern(Parser *p);
static bool probe_hash_if_modifier_chain(Parser *p);
static void check_pound_directive(Parser *p);
static AstExpr *parse_pound_expr(Parser *p);
static bool p_at_trailing_closure(Parser *p);
static bool at_function_arrow(Parser *p);
static AstDecl *make_unparsed_branch(Parser *p, SrcLoc loc);
static AstStmt *make_unparsed_stmt(Parser *p, SrcLoc loc);
static AstExpr *parse_postfix_suffixes(Parser *p, AstExpr *e);
static AstStmt *parse_if_stmt(Parser *p);
static AstStmt *parse_switch_stmt(Parser *p);
static AstExpr *parse_member_after_dot(Parser *p, AstExpr *base, SrcLoc loc);
static AstDecl *make_decl(Parser *p, AstDeclKind kind, SrcLoc loc, AstAttrList attrs, uint64_t mods);
static AstStmt *make_stmt(Parser *p, AstStmtKind kind, SrcLoc loc);
static AstExpr *parse_postfix_expr(Parser *p);
static AstExpr *parse_primary_expr(Parser *p);
static AstExpr *parse_closure_expr(Parser *p);
static AstPattern *parse_pattern(Parser *p, bool in_binding);
/* What the branches of a `#if` hold */
typedef enum IfConfigContents { IF_CONFIG_DECLS, IF_CONFIG_STMTS, IF_CONFIG_CASES, IF_CONFIG_MEMBERS } IfConfigContents;
static AstIfConfigClause *parse_if_config_clauses(Parser *p, uint32_t *out_count, IfConfigContents contents);
static bool is_decl_start(Parser *p);
static bool is_line_directive(StrView name);
static AstDecl *parse_var_decl(Parser *p, AstAttrList attrs, uint64_t mods, SrcLoc loc, bool is_let);
static AstIdent parse_ident_any(Parser *p, bool allow_keywords);
static void parse_generic_params(Parser *p, AstGenericClause *gc);
static void parse_generic_params_impl(Parser *p, AstGenericClause *gc, bool allow_where);
static void parse_where_clause(Parser *p, AstWhereClause *wc);
static AstParam *parse_param_list(Parser *p, uint32_t *out_count);
static AstType *parse_throws_clause(Parser *p, bool *out_throws, bool *out_rethrows);
static bool parse_accessor_or_body(Parser *p, AstAccessor **out_acc, uint32_t *out_acc_count,
                                   AstStmt ***out_body, uint32_t *out_body_count, bool *out_has_body,
                                   bool is_subscript);

/* Nesting deeper than the parser follows is an error whatever comes next: give up on the rest of the file. */
static void p_too_deep(Parser *p) {
    p_error(p, "max parser recursion depth exceeded");
    p->lex.pos = p->lex.len;
    p->tok = (Token){ .kind = TOK_EOF, .start = p->lex.len, .line = p->tok.line, .col = p->tok.col };
}

static inline bool enter_depth(Parser *p) {
    if (p->depth >= PARSER_MAX_DEPTH) {
        p_too_deep(p);
        return false;
    }
    p->depth++;
    return true;
}

static inline void leave_depth(Parser *p) {
    if (p->depth > 0) p->depth--;
}

static inline bool p_should_abort(const Parser *p) {
    return !p->silent_speculative && p->error_count >= PARSER_MAX_ERRORS;
}

static inline bool is_ident_like(Token t) {
    return t.kind == TOK_IDENT || t.kind == TOK_BACKTICK_IDENT;
}

static inline bool is_label_like(Token t) {
    return t.kind == TOK_IDENT || t.kind == TOK_BACKTICK_IDENT || t.kind == TOK_UNDERSCORE;
}

/* `Module::name` (the current token is the module name). Space may surround `::` but not split it. */
static bool p_at_module_selector(const Parser *p) {
    if (!is_ident_like(p->tok)) return false;
    uint32_t end = p->tok.start + p->tok.len;
    while (end < p->lex.len && (p->lex.src[end] == ' ' || p->lex.src[end] == '\t' ||
                                p->lex.src[end] == '\r' || p->lex.src[end] == '\n')) end++;
    return end + 2 < p->lex.len && p->lex.src[end] == ':' && p->lex.src[end + 1] == ':' && p->lex.src[end + 2] != ':';
}

/* Consume `Module::` and return the module name token. */
static Token p_take_module_selector(Parser *p) {
    Token module = p_advance(p);
    p_advance(p);
    p_advance(p);
    if (p->tok.flags & TOK_FLAG_AT_BOL) p_error(p, "expected identifier after module selector");
    if (p_at_module_selector(p)) p_error(p, "module selector cannot specify a submodule");
    return module;
}

static bool is_under_decl_modifier(StrView s) {
    return sv_eq_cstr(s, "__consuming") || sv_eq_cstr(s, "__borrowing") ||
           sv_eq_cstr(s, "__owned") || sv_eq_cstr(s, "__shared");
}

/* Keywords the language reserves everywhere: usable as a name only between backticks
   (or as an argument label / after `.`). Contextual keywords are deliberately absent. */
static bool is_reserved_keyword(KwKind kw) {
    switch (kw) {
        case KW_IMPORT: case KW_STRUCT: case KW_CLASS: case KW_ENUM:
        case KW_PROTOCOL: case KW_EXTENSION: case KW_FUNC: case KW_INIT:
        case KW_DEINIT: case KW_SUBSCRIPT: case KW_VAR: case KW_LET:
        case KW_TYPEALIAS: case KW_ASSOCIATEDTYPE: case KW_PRECEDENCEGROUP:
        case KW_OPERATOR: case KW_CASE: case KW_IF: case KW_ELSE:
        case KW_GUARD: case KW_SWITCH: case KW_DEFAULT: case KW_FOR:
        case KW_IN: case KW_WHILE: case KW_REPEAT: case KW_DO:
        case KW_CATCH: case KW_DEFER: case KW_RETURN: case KW_THROW:
        case KW_THROWS: case KW_RETHROWS: case KW_BREAK: case KW_CONTINUE:
        case KW_FALLTHROUGH: case KW_WHERE: case KW_AS: case KW_IS:
        case KW_TRY: case KW_INOUT: case KW_SUPER: case KW_SELF:
        case KW_SELF_UPPER: case KW_ANY_UPPER:
        case KW_TRUE: case KW_FALSE: case KW_NIL:
        case KW_PUBLIC: case KW_PRIVATE: case KW_FILEPRIVATE: case KW_INTERNAL:
        case KW_STATIC:
            return true;
        default:
            return false;
    }
}

/* `Self` and `Any` are reserved too, but they name types. */
static bool is_reserved_type_keyword(KwKind kw) {
    return is_reserved_keyword(kw) && kw != KW_SELF_UPPER && kw != KW_ANY_UPPER;
}

static inline bool p_at_reserved(const Parser *p) {
    return p->tok.kind == TOK_IDENT && is_reserved_keyword(p->tok.kw);
}

/* Reserved keywords that nevertheless begin an expression. */
static bool is_expr_keyword(KwKind kw) {
    return kw == KW_SELF || kw == KW_SUPER || kw == KW_TRUE || kw == KW_FALSE || kw == KW_NIL ||
           kw == KW_SELF_UPPER || kw == KW_ANY_UPPER || kw == KW_IF || kw == KW_SWITCH ||
           kw == KW_DO || kw == KW_TRY || kw == KW_REPEAT;
}

static AstIdent make_ident(const Parser *p, Token t) {
    AstIdent id;
    id.module = sv_empty();
    id.is_module = false;
    id.loc = tok_loc(p, t);
    id.backticked = (t.kind == TOK_BACKTICK_IDENT);
    StrView raw = p_text(p, t);
    if (id.backticked && raw.len >= 2) {
        id.name = sv_make(raw.ptr + 1, raw.len - 2);
    } else {
        id.name = raw;
    }
    return id;
}

/* The module of `Module::name`, consumed with its `::`; empty if there is none. */
static StrView p_take_module_name(Parser *p) {
    return p_at_module_selector(p) ? make_ident(p, p_take_module_selector(p)).name : sv_empty();
}

/* The same as a name of its own, the base of a leading `Module::name`. */
static AstIdent p_take_module_ident(Parser *p) {
    AstIdent id = make_ident(p, p_take_module_selector(p));
    id.is_module = true;
    return id;
}

static const AstType *without_attributes(const AstType *t) {
    while (t->kind == TYPE_ATTRIBUTED) t = t->as.attributed.inner;
    return t;
}

/* The text of a label, without the backticks of an escaped one: `in`: and in: are the same label. */
static StrView label_text(const Parser *p, Token t) {
    return make_ident(p, t).name;
}

/* `$0`, `$12`: an anonymous closure argument, never a name. `$x` and `$0a` are names. */
static bool is_anon_closure_arg(const Parser *p, Token t) {
    if (t.kind != TOK_DOLLAR_IDENT) return false;
    for (uint32_t i = 1; i < t.len; i++) {
        char c = p->lex.src[t.start + i];
        if (c < '0' || c > '9') return false;
    }
    return true;
}

/* `$x`, also between backticks: such names are reserved for the compiler and macros (a lone escaped `$` is not). */
static bool is_dollar_name(const Parser *p, Token t) {
    if (p->is_expansion) return false;
    return t.kind == TOK_DOLLAR_IDENT ||
           (t.kind == TOK_BACKTICK_IDENT && t.len > 3 && p->lex.src[t.start + 1] == '$');
}

static AstIdent parse_ident_any(Parser *p, bool allow_keywords) {
    if (p->tok.kind == TOK_IDENT || p->tok.kind == TOK_BACKTICK_IDENT ||
        (allow_keywords && (p->tok.kind == TOK_UNDERSCORE ||
                            (p->tok.kind == TOK_DOLLAR_IDENT && !is_anon_closure_arg(p, p->tok))))) {
        return make_ident(p, p_advance(p));
    }
    p_error(p, "expected identifier");
    AstIdent id = { .loc = tok_loc(p, p->tok) };
    return id;
}

/* The name being introduced by a declaration: reserved keywords, `_` and `$x` are not allowed. */
static AstIdent parse_decl_name(Parser *p) {
    if (p_at_reserved(p) || p_at(p, TOK_UNDERSCORE)) {
        p_error(p, "keyword cannot be used as an identifier here");
    } else if (is_dollar_name(p, p->tok)) {
        p_error(p, "cannot declare entity with a '$'-prefixed name");
    }
    return parse_ident_any(p, true);
}

/* Like a declared name, except that `self` and `Self` are plain identifiers here. */
static AstIdent parse_plain_name(Parser *p) {
    if (p_at_kw(p, KW_SELF) || p_at_kw(p, KW_SELF_UPPER)) return make_ident(p, p_advance(p));
    return parse_decl_name(p);
}

/* Skip from the current opening bracket to just after the one that closes it, or to the end of the file. */
static bool p_skip_balanced(Parser *p, TokKind open, TokKind close) {
    uint32_t depth = 0;
    do {
        if (p_at(p, open)) {
            if (++depth > PARSER_MAX_DEPTH) p_too_deep(p);
        } else if (p_at(p, close)) {
            depth--;
        }
        p_advance(p);
    } while (depth > 0 && !p_at(p, TOK_EOF));
    return depth == 0;
}

/* Consume balanced (...) raw slice */
static StrView consume_balanced_parens_raw(Parser *p) {
    uint32_t start = p->tok.start;
    if (!p_at(p, TOK_LPAREN)) return sv_empty();
    if (!p_skip_balanced(p, TOK_LPAREN, TOK_RPAREN)) p_error(p, "unclosed '('");
    return sv_make(p->lex.src + start, p->prev.start + p->prev.len - start);
}

static StrView consume_balanced_braces_raw(Parser *p) {
    uint32_t start = p->tok.start;
    if (!p_at(p, TOK_LBRACE)) return sv_empty();
    if (!p_skip_balanced(p, TOK_LBRACE, TOK_RBRACE)) p_error(p, "unclosed '{'");
    return sv_make(p->lex.src + start, p->prev.start + p->prev.len - start);
}

/* Rewind to `at` but keep the errors found since: used to check the grammar of a region whose
   raw text is what ends up in the tree. */
static void p_rewind_keeping_errors(Parser *p, ParserState at) {
    uint32_t errors = p->error_count;
    ParseError first_error = p->first_error;
    p_restore(p, at);
    p->error_count = errors;
    p->first_error = first_error;
}

static bool p_at_word(const Parser *p, const char *word) {
    return p->tok.kind == TOK_IDENT && sv_eq_cstr(p_text(p, p->tok), word);
}

/* ---- Availability specifications ---- */

/* `13`, `13.1` or `13.1.2`; anything longer is left for the caller to trip over. */
static bool parse_version_number(Parser *p) {
    StrView t = p_text(p, p->tok);
    for (uint32_t i = 0; i < t.len; i++) {
        if (t.ptr[i] != '.' && (t.ptr[i] < '0' || t.ptr[i] > '9')) return false;
    }
    if (p_at(p, TOK_INT)) {
        p_advance(p);
        return true;
    }
    if (!p_at(p, TOK_FLOAT)) return false;
    p_advance(p);
    if (p_at_op(p, ".") && !(p->tok.flags & TOK_FLAG_SPACE_LEFT)) {
        p_advance(p);
        if (!p_at(p, TOK_INT)) return false;
        p_advance(p);
    }
    return true;
}

static bool p_at_availability_option(const Parser *p) {
    return p_at_word(p, "introduced") || p_at_word(p, "deprecated") || p_at_word(p, "obsoleted") ||
           p_at_word(p, "message") || p_at_word(p, "renamed") || p_at_word(p, "unavailable") ||
           p_at_word(p, "noasync");
}

/* `iOS 13, macOS 10.15, *` up to the closing paren. */
static void check_platform_versions(Parser *p, bool star_required, bool unavailable) {
    uint32_t count = 0;
    bool has_star = false, has_version = false;
    for (;;) {
        count++;
        if (p_at_op(p, "*")) {
            if (unavailable) {
                p_error(p, "platform wildcard '*' is always implicit in #unavailable");
                return;
            }
            has_star = true;
            p_advance(p);
        } else if (p_at_availability_option(p)) {
            p_error(p, "option can't be combined with a shorthand platform version");
            return;
        } else if (is_ident_like(p->tok) && !p_at_reserved(p)) {
            p_advance(p);
            if (p_at(p, TOK_INT) || p_at(p, TOK_FLOAT)) {
                has_version = true;
                if (!parse_version_number(p)) {
                    p_error(p, "expected version number");
                    return;
                }
            }
        } else {
            p_error(p, "expected platform name");
            return;
        }
        if (!p_at(p, TOK_COMMA)) break;
        p_advance(p);
        if (unavailable && p_at(p, TOK_RPAREN)) break;
    }
    if (!p_at(p, TOK_RPAREN)) {
        p_error(p, "expected ')' in availability specification");
    } else if (star_required && !has_star && (has_version || count > 1)) {
        p_error(p, "must handle potential future platforms with '*'");
    }
}

static StrView without_version_names(Parser *p, StrView args);

/* `#available(...)` / `#unavailable(...)`, positioned at the paren. */
static StrView parse_availability_condition(Parser *p, bool is_unavailable) {
    if (!p_at(p, TOK_LPAREN) || (p->tok.flags & TOK_FLAG_AT_BOL)) {
        p_error(p, "expected availability condition");
        return sv_empty();
    }
    ParserState open = p_save(p);
    p_advance(p);
    check_platform_versions(p, !is_unavailable, is_unavailable);
    p_rewind_keeping_errors(p, open);
    return without_version_names(p, consume_balanced_parens_raw(p));
}

/* Length of the identifier at the start of `s`; every non-ASCII byte counts as part of it. */
static uint32_t leading_identifier(StrView s) {
    uint32_t n = 0;
    while (n < s.len) {
        unsigned char c = (unsigned char)s.ptr[n];
        bool letter = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || c >= 0x80;
        if (!letter && (n == 0 || !((c >= '0' && c <= '9') || c == '$'))) break;
        n++;
    }
    return n;
}

static bool is_operator_text(StrView s) {
    for (uint32_t i = 0; i < s.len; i++) {
        if ((unsigned char)s.ptr[i] < 0x80 && !strchr("/=-+!*%<>&|^~.?", s.ptr[i])) return false;
    }
    return s.len > 0;
}

/* The new name in `renamed: "..."`: an operator, `Base.name`, or `Base.name(label:_:)`, where the
   last form may start with `getter:` or `setter:`. */
static bool is_renamed_target(StrView s) {
    if (is_operator_text(s)) return true;
    bool is_call = s.len > 0 && s.ptr[s.len - 1] == ')';
    if (is_call && s.len > 7 && (memcmp(s.ptr, "getter:", 7) == 0 || memcmp(s.ptr, "setter:", 7) == 0)) {
        s = sv_make(s.ptr + 7, s.len - 7);
    }
    uint32_t i = 0;
    for (;;) { /* dotted name: an empty piece is tolerated just before the last one, or after a lone name */
        uint32_t n = leading_identifier(sv_make(s.ptr + i, s.len - i));
        if (n == 0 || (n == 1 && s.ptr[i] == '_')) return false;
        bool first = i == 0;
        i += n;
        if (i == s.len || s.ptr[i] != '.') break;
        i++;
        if (first && (i == s.len || s.ptr[i] == '(')) break;
        if (i < s.len && s.ptr[i] == '.') {
            i++;
            uint32_t last = i + leading_identifier(sv_make(s.ptr + i, s.len - i));
            if (last < s.len && s.ptr[last] == '.') return false;
        }
    }
    if (!is_call) return i == s.len;
    if (s.ptr[i] != '(') return false;
    for (i++; i + 1 < s.len; i++) { /* labels, each ending in `:` */
        uint32_t n = leading_identifier(sv_make(s.ptr + i, s.len - i));
        i += n;
        if (n == 0 || s.ptr[i] != ':') return false;
    }
    return i + 1 == s.len;
}

static void check_text(Parser *p, Token t, uint32_t hashes, bool multiline);

/* `@available(...)`, positioned at the paren: `iOS 13, *` or `platform, option: value, ...`. */
static void check_available_attr_args(Parser *p) {
    p_advance(p);
    if ((!p_at_op(p, "*") && !is_ident_like(p->tok)) || p_at_reserved(p)) {
        p_error(p, "expected platform name or '*' for 'available' attribute");
        return;
    }
    /* only a name defined elsewhere can stand for a whole version list */
    const bool platform = p_at_word(p, "iOS") || p_at_word(p, "macOS") || p_at_word(p, "tvOS") ||
                          p_at_word(p, "watchOS") || p_at_word(p, "visionOS") || p_at_word(p, "macCatalyst") ||
                          p_at_word(p, "OSX") || p_at_word(p, "Windows");
    bool names_versions = !platform && !p_at_op(p, "*") && !p_at_availability_option(p) && !p_at_word(p, "swift");
    ParserState first = p_save(p);
    p_advance(p);
    /* A synthesized header can print only the platform. Its symbol
     * record carries the options that the printed interface omits. */
    if (platform && p->is_interface && p_at(p, TOK_RPAREN)) return;
    if (p_at(p, TOK_INT) || p_at(p, TOK_FLOAT)) {
        p_restore(p, first);
        check_platform_versions(p, false, false);
        return;
    }
    if (!p_at(p, TOK_COMMA)) {
        p_error(p, "expected ',' in 'available' attribute");
        return;
    }
    p_advance(p);
    if (names_versions && p_at_op(p, "*")) { /* an availability macro or custom domain: `@available(MyRelease, *)` */
        p_advance(p);
        if (!p_at(p, TOK_RPAREN)) p_error(p, "expected ')' in 'available' attribute");
        return;
    }
    bool has_flag = false; /* a bare `deprecated`, `unavailable` or `noasync` */
    for (;;) {
        if (!p_at_availability_option(p)) {
            p_error(p, "expected 'available' option such as 'unavailable', 'introduced' or 'message'");
            return;
        }
        bool is_string = p_at_word(p, "message") || p_at_word(p, "renamed");
        bool is_flag = p_at_word(p, "unavailable") || p_at_word(p, "noasync");
        bool value_optional = p_at_word(p, "deprecated");
        bool is_renamed = p_at_word(p, "renamed");
        p_advance(p);
        if (p_at(p, TOK_COLON) && !is_flag) {
            p_advance(p);
            if (is_string) {
                if (!p_at(p, TOK_STRING) || (p->tok.flags & TOK_FLAG_RAW_STR)) {
                    p_error(p, "expected a plain string literal in 'available' attribute");
                    return;
                }
                StrView text = p_text(p, p->tok);
                if (is_renamed && (text.len < 2 || !is_renamed_target(sv_make(text.ptr + 1, text.len - 2)))) {
                    p_error(p, "'renamed' must be an operator, a name, or a full function name");
                }
                check_text(p, p->tok, 0, (p->tok.flags & TOK_FLAG_MULTI_STR) != 0);
                p_advance(p);
            } else if (!parse_version_number(p)) {
                p_error(p, "expected version number in 'available' attribute");
                return;
            }
        } else if (!is_flag && !value_optional) {
            p_error(p, "expected ':' after option in 'available' attribute");
            return;
        } else {
            if (has_flag) p_error(p, "at most one of 'deprecated', 'unavailable' and 'noasync' may stand alone");
            has_flag = true;
        }
        if (!p_at(p, TOK_COMMA)) break;
        p_advance(p);
    }
    if (!p_at(p, TOK_RPAREN)) p_error(p, "expected ')' in 'available' attribute");
}

/* ---- Built-in attribute shapes ---- */

/* Unrolled, so that the compiler knows the length of every name: these lists are asked about each attribute. */
static inline __attribute__((always_inline)) bool sv_in_list(StrView s, const char *const *names, size_t count) {
#pragma clang loop unroll(full)
    for (size_t i = 0; i < count; i++) {
        size_t len = strlen(names[i]);
        if (s.len == len && memcmp(s.ptr, names[i], len) == 0) return true;
    }
    return false;
}

#define SV_IN(s, ...) sv_in_list(s, (const char *const[]){__VA_ARGS__}, \
                                 sizeof((const char *const[]){__VA_ARGS__}) / sizeof(const char *))

static StrView sv_trim_space(StrView s) {
    while (s.len > 0 && (s.ptr[0] == ' ' || s.ptr[0] == '\t' || s.ptr[0] == '\n' || s.ptr[0] == '\r')) {
        s.ptr++;
        s.len--;
    }
    while (s.len > 0 && (s.ptr[s.len - 1] == ' ' || s.ptr[s.len - 1] == '\t' ||
                         s.ptr[s.len - 1] == '\n' || s.ptr[s.len - 1] == '\r')) {
        s.len--;
    }
    return s;
}

/* Attributes that never take arguments: a `(` after one belongs to whatever comes next. */
static bool attr_never_takes_args(StrView name) {
    return SV_IN(name, "@escaping", "@Sendable", "@noescape", "@autoclosure", "@concurrent", "@unchecked",
                 "@retroactive", "@preconcurrency", "@unsafe", "@safe", "@main", "@inlinable",
                 "@usableFromInline", "@discardableResult", "@frozen", "@propertyWrapper", "@resultBuilder",
                 "@dynamicMemberLookup", "@dynamicCallable", "@globalActor", "@testable", "@nonobjc",
                 "@objcMembers", "@IBAction", "@IBOutlet", "@IBDesignable", "@IBInspectable",
                 "@IBSegueAction", "@GKInspectable", "@NSManaged", "@NSCopying", "@NSApplicationMain",
                 "@UIApplicationMain", "@LLDBDebuggerFunction", "@warn_unqualified_access",
                 "@requires_stored_property_inits", "@noDerivative", "@used", "@_used", "@reparentable",
                 "@reparented", "@_transparent", "@_alwaysEmitIntoClient", "@_fixed_layout", "@_exported",
                 "@_implementationOnly", "@_spiOnly", "@_hasStorage", "@_hasInitialValue", "@_borrowed",
                 "@_nonoverride", "@_objc_non_lazy_realization", "@_weakLinked", "@_disfavoredOverload",
                 "@_marker", "@_show_in_interface", "@_specializeExtension", "@_unsafeInheritExecutor",
                 "@_implicitSelfCapture", "@_eagerMove", "@_noEagerMove", "@_lexicalLifetimes",
                 "@_noImplicitCopy", "@_noLocks", "@_noAllocation", "@_noRuntime", "@_noExistentials",
                 "@_noObjCBridging", "@_noMetadata", "@_moveOnly", "@_staticExclusiveOnly", "@_nonescapable",
                 "@_addressable", "@_addressableSelf", "@_addressableForDependencies",
                 "@_unsafeNonescapableResult", "@_unsafeSelfDependentResult", "@_compilerInitialized",
                 "@_hasMissingDesignatedInitializers", "@_inheritsConvenienceInitializers",
                 "@_unavailableInEmbedded", "@_local");
}

/* Attributes that are meaningless without arguments. */
static bool attr_requires_args(StrView name) {
    return SV_IN(name, "@available", "@backDeployed", "@inline", "@storageRestrictions", "@attached",
                 "@freestanding", "@section", "@specialized", "@exclusivity", "@abi", "@export", "@warn",
                 "@diagnose", "@lifetime", "@derivative", "@transpose", "@_silgen_name",
                 "@_dynamicReplacement", "@_backDeploy", "@_spi", "@_spi_available", "@_cdecl", "@_section",
                 "@_semantics", "@_alignment", "@_effects", "@_optimize", "@_originallyDefinedIn",
                 "@_implements", "@_documentation", "@_specialize", "@_typeEraser", "@_extern", "@_expose",
                 "@_rawLayout", "@_private", "@_lifetime", "@_objcRuntimeName", "@_projectedValueProperty",
                 "@_swift_native_objc_runtime_base", "@_allowFeatureSuppression",
                 "@_disallowFeatureSuppression", "@convention", "@isolated");
}

static bool attr_may_take_args(StrView name) {
    return SV_IN(name, "@objc", "@c", "@implementation", "@nonexhaustive", "@differentiable",
                 "@_objcImplementation", "@_inheritActorContext", "@_nonSendable", "@_preInverseGenerics",
                 "@_unavailableFromAsync");
}

/* At the `(` of an attribute's arguments? Built-in attributes allow space before it on the same line,
   and two of them even a line break. */
static bool p_at_attr_args(const Parser *p, StrView name) {
    if (!p_at(p, TOK_LPAREN) || attr_never_takes_args(name)) return false;
    if (!(p->tok.flags & TOK_FLAG_SPACE_LEFT) || SV_IN(name, "@storageRestrictions", "@_implements")) return true;
    return !(p->tok.flags & TOK_FLAG_AT_BOL) && (attr_requires_args(name) || attr_may_take_args(name));
}

/* The word itself, also between backticks. */
static bool p_at_attr_word(const Parser *p, const char *word) {
    return is_ident_like(p->tok) && sv_eq_cstr(make_ident(p, p->tok).name, word);
}

/* An identifier that is not a reserved keyword: `a`, `` `class` `` or `$a`, but not `$0`. */
static bool p_at_attr_name(const Parser *p) {
    if (p_at(p, TOK_DOLLAR_IDENT)) {
        char c = p->tok.len > 1 ? p->lex.src[p->tok.start + 1] : '0';
        return c < '0' || c > '9';
    }
    return is_ident_like(p->tok) && !p_at_reserved(p);
}

/* `word :`, but not the module name of `Module::Name` */
static bool p_at_word_colon(Parser *p) {
    if (p_at_module_selector(p)) return false;
    ParserState saved = p_save(p);
    bool word = is_label_like(p->tok);
    p_advance(p);
    bool yes = word && p_at(p, TOK_COLON);
    p_restore(p, saved);
    return yes;
}

/* `label:` */
static bool take_attr_label(Parser *p, const char *label) {
    if (!p_at_attr_word(p, label) || !p_at_word_colon(p)) return false;
    p_advance(p);
    p_advance(p);
    return true;
}

static void check_attr_string(Parser *p) {
    if (!p_at(p, TOK_STRING) || (p->tok.flags & TOK_FLAG_RAW_STR)) {
        p_error(p, "expected a plain string literal in attribute");
        return;
    }
    p_advance(p);
}

/* `name` or selector pieces that each end in ':'; a piece may be empty, as in `(::)`. */
static void check_objc_name(Parser *p) {
    bool first = true;
    do {
        if (is_label_like(p->tok) || p_at_attr_name(p)) {
            p_advance(p);
            if (first && p_at(p, TOK_RPAREN)) return;
        } else if (!p_at(p, TOK_COLON)) {
            p_error(p, "expected name within parentheses of '@objc'");
            return;
        }
        if (!p_expect(p, TOK_COLON, "missing ':' after selector piece in '@objc'")) return;
        first = false;
    } while (!p_at(p, TOK_RPAREN));
}

/* `iOS 13, macOS 12.1, *`: here every platform needs a version, and one platform is needed. */
static void check_attr_platform_versions(Parser *p) {
    bool has_version = false;
    for (;;) {
        if (p_at_op(p, "*")) {
            p_advance(p);
        } else if (!p_at_attr_name(p)) {
            p_error(p, "expected platform in attribute");
            return;
        } else {
            p_advance(p);
            if (!parse_version_number(p)) {
                p_error(p, "expected version number in attribute");
                return;
            }
            has_version = true;
        }
        if (!p_at(p, TOK_COMMA)) break;
        p_advance(p);
    }
    if (!has_version) p_error(p, "expected at least one platform version in attribute");
}

/* `initializes: a, b, accesses: c`, each label at most once and in either order. */
static void check_storage_restrictions(Parser *p) {
    bool seen_initializes = false, seen_accesses = false;
    do {
        bool *seen = p_at_attr_word(p, "initializes") ? &seen_initializes : &seen_accesses;
        if (*seen || !(take_attr_label(p, "initializes") || take_attr_label(p, "accesses"))) {
            p_error(p, "expected 'initializes:' or 'accesses:' in '@storageRestrictions'");
            return;
        }
        *seen = true;
        for (;;) {
            if (!is_ident_like(p->tok) || (p_at_reserved(p) && !p_at_kw(p, KW_SELF))) {
                p_error(p, "expected property name in '@storageRestrictions' list");
                return;
            }
            p_advance(p);
            if (!p_at(p, TOK_COMMA)) break;
            p_advance(p);
            if (p_at_word_colon(p)) break;
        }
    } while (!p_at(p, TOK_RPAREN));
}

/* `c`, `c, cType: "..."` or `witness_method: P` */
static void check_convention(Parser *p) {
    bool is_witness = p_at_attr_word(p, "witness_method");
    if (!p_at_attr_name(p)) {
        p_error(p, "expected convention name identifier in 'convention' attribute");
        return;
    }
    p_advance(p);
    if (is_witness) {
        if (!p_expect(p, TOK_COLON, "expected ':' after 'witness_method'")) return;
        if (!p_at_attr_name(p)) p_error(p, "expected protocol name in 'convention' attribute");
        else p_advance(p);
    } else if (p_at(p, TOK_COMMA)) {
        p_advance(p);
        if (!take_attr_label(p, "cType")) p_error(p, "expected 'cType:' in 'convention' attribute");
        else check_attr_string(p);
    }
}

/* A declaration name used as an argument: any word or operator, optionally with labels as in `f(a:_:)`. */
static bool take_attr_decl_name(Parser *p) {
    bool is_op = p_at(p, TOK_OP) && !SV_IN(p_text(p, p->tok), "=", "->", "?", ".");
    if (!is_op && !is_label_like(p->tok) && !p_at_attr_name(p)) return false;
    p_advance(p);
    if (!p_at(p, TOK_LPAREN)) return true;
    p_advance(p);
    while (is_label_like(p->tok)) {
        p_advance(p);
        if (!p_expect(p, TOK_COLON, "expected ':' after argument label in declaration name")) return true;
    }
    (void)p_expect(p, TOK_RPAREN, "expected ')' in declaration name");
    return true;
}

/* `arbitrary`, `overloaded`, `named(f(a:))`, `prefixed(_)` or `suffixed(Kind)` */
static void check_introduced_name(Parser *p) {
    if (p_at_attr_word(p, "arbitrary") || p_at_attr_word(p, "overloaded")) {
        p_advance(p);
    } else if (p_at_attr_word(p, "named") || p_at_attr_word(p, "prefixed") || p_at_attr_word(p, "suffixed")) {
        p_advance(p);
        if (!p_expect(p, TOK_LPAREN, "introduced name kind requires a single argument '(name)'")) return;
        if (!take_attr_decl_name(p)) p_error(p, "introduced name argument should be a name");
        else (void)p_expect(p, TOK_RPAREN, "expected ')' after introduced name");
    } else {
        p_error(p, "unknown introduced name kind");
    }
}

/* `role, names: ..., conformances: ...`: each label at most once and in either order.
   Unlabeled items continue the names once there are any. */
static void check_macro_role(Parser *p, bool is_attached) {
    StrView role = is_ident_like(p->tok) ? make_ident(p, p->tok).name : sv_empty();
    if (is_attached ? !SV_IN(role, "peer", "accessor", "member", "memberAttribute", "extension",
                             "conformance", "body", "preamble", "codeItem")
                    : !SV_IN(role, "expression", "declaration", "codeItem")) {
        p_error(p, "expected a macro role");
        return;
    }
    p_advance(p);
    bool seen_names = false, seen_conformances = false;
    while (p_at(p, TOK_COMMA) && p->error_count == 0) {
        p_advance(p);
        bool in_conformances = !seen_names;
        if (!seen_names && take_attr_label(p, "names")) {
            seen_names = true;
            in_conformances = false;
        } else if (!seen_conformances && take_attr_label(p, "conformances")) {
            seen_conformances = in_conformances = true;
        } else if (p_at_word_colon(p) || (!seen_names && !seen_conformances)) {
            p_error(p, "expected 'names:' or 'conformances:' in macro role attribute");
            return;
        }
        if (!in_conformances) {
            check_introduced_name(p);
            continue;
        }
        (void)parse_expr(p); /* conformances are types, read with the expression grammar */
        while (p_at_op(p, "->")) {
            p_advance(p);
            (void)parse_expr(p);
        }
    }
}

/* `copy a`, `borrow a`, `&a` or `a`, separated by commas and optionally led by a target `x:` */
static void check_lifetime(Parser *p) {
    if ((p_at_attr_name(p) || p_at_kw(p, KW_SELF)) && p_at_word_colon(p)) {
        p_advance(p);
        p_advance(p);
    }
    for (;;) {
        bool is_kind = p_at_attr_word(p, "copy") || p_at_attr_word(p, "borrow");
        if (is_kind || p_at_op(p, "&")) p_advance(p);
        if (!is_kind || !(p_at(p, TOK_COMMA) || p_at(p, TOK_RPAREN))) {
            if (!p_at_attr_name(p) && !p_at_kw(p, KW_SELF)) {
                p_error(p, "expected 'copy', 'borrow' or '&' followed by an identifier in lifetime attribute");
                return;
            }
            p_advance(p);
        }
        if (!p_at(p, TOK_COMMA)) return;
        p_advance(p);
    }
}

/* `group, as: error` and an optional `, reason: "..."` */
static void check_diagnose(Parser *p) {
    if (!p_at_attr_name(p)) {
        p_error(p, "expected a diagnostic group in attribute");
        return;
    }
    p_advance(p);
    if (!p_expect(p, TOK_COMMA, "expected ',' in attribute")) return;
    if (!take_attr_label(p, "as") ||
        !(p_at_attr_word(p, "error") || p_at_attr_word(p, "warning") || p_at_attr_word(p, "ignored"))) {
        p_error(p, "expected 'as:' followed by 'error', 'warning' or 'ignored'");
        return;
    }
    p_advance(p);
    if (!p_at(p, TOK_COMMA)) return;
    p_advance(p);
    if (!take_attr_label(p, "reason")) p_error(p, "expected 'reason:' in attribute");
    else check_attr_string(p);
}

/* The options of attributes that take exactly one word from a fixed set. */
static bool attr_option_ok(const Parser *p, StrView name) {
    StrView opt = make_ident(p, p->tok).name;
    if (sv_eq_cstr(name, "@inline")) return SV_IN(opt, "never", "always", "__always");
    if (sv_eq_cstr(name, "@isolated")) return SV_IN(opt, "any");
    if (sv_eq_cstr(name, "@exclusivity")) return SV_IN(opt, "checked", "unchecked");
    if (sv_eq_cstr(name, "@export")) return SV_IN(opt, "interface", "implementation");
    if (sv_eq_cstr(name, "@nonexhaustive")) return SV_IN(opt, "warn");
    if (sv_eq_cstr(name, "@_optimize")) return SV_IN(opt, "none", "speed", "size");
    if (sv_eq_cstr(name, "@_inheritActorContext")) return SV_IN(opt, "always");
    return SV_IN(opt, "_assumed"); /* @_nonSendable */
}

/* Check the arguments of attributes whose grammar is fixed by the language, positioned at the paren.
   The caller rewinds: the raw text is what ends up in the tree. */
static void check_builtin_attr_args(Parser *p, StrView name) {
    p_advance(p);
    if (sv_eq_cstr(name, "@objc")) {
        check_objc_name(p);
    } else if (SV_IN(name, "@inline", "@isolated", "@exclusivity", "@export", "@nonexhaustive", "@_optimize",
                     "@_inheritActorContext", "@_nonSendable")) {
        if (!is_ident_like(p->tok) || !attr_option_ok(p, name)) p_error(p, "unknown option for attribute");
        else p_advance(p);
    } else if (SV_IN(name, "@_spi", "@c", "@implementation", "@_objcImplementation", "@_objcRuntimeName",
                     "@_projectedValueProperty", "@_swift_native_objc_runtime_base")) {
        bool blank_ok = sv_eq_cstr(name, "@_spi") && p_at(p, TOK_UNDERSCORE);
        if (!blank_ok && !p_at_attr_name(p)) p_error(p, "expected an identifier in attribute");
        else p_advance(p);
    } else if (SV_IN(name, "@_cdecl", "@_silgen_name", "@_semantics", "@section", "@_section")) {
        if (sv_eq_cstr(name, "@_silgen_name")) (void)take_attr_label(p, "raw");
        check_attr_string(p);
    } else if (sv_eq_cstr(name, "@_alignment")) {
        if (!p_at(p, TOK_INT)) p_error(p, "alignment value must be a positive integer literal");
        else p_advance(p);
    } else if (SV_IN(name, "@backDeployed", "@_backDeploy")) {
        if (!take_attr_label(p, "before")) p_error(p, "expected 'before:' in '@backDeployed' attribute");
        else check_attr_platform_versions(p);
    } else if (sv_eq_cstr(name, "@_originallyDefinedIn")) {
        if (!take_attr_label(p, "module")) p_error(p, "expected 'module:' in '@_originallyDefinedIn'");
        else check_attr_string(p);
        if (p_expect(p, TOK_COMMA, "expected ',' in attribute")) check_attr_platform_versions(p);
    } else if (sv_eq_cstr(name, "@storageRestrictions")) {
        check_storage_restrictions(p);
    } else if (sv_eq_cstr(name, "@convention")) {
        check_convention(p);
    } else if (SV_IN(name, "@attached", "@freestanding")) {
        check_macro_role(p, sv_eq_cstr(name, "@attached"));
    } else if (SV_IN(name, "@_lifetime", "@lifetime")) {
        check_lifetime(p);
    } else if (SV_IN(name, "@diagnose", "@warn")) {
        check_diagnose(p);
    } else if (sv_eq_cstr(name, "@_private")) {
        if (!take_attr_label(p, "sourceFile")) p_error(p, "expected 'sourceFile:' in '_private' attribute");
        else check_attr_string(p);
    } else if (sv_eq_cstr(name, "@_preInverseGenerics")) {
        if (!take_attr_label(p, "except")) p_error(p, "expected 'except:' in '@_preInverseGenerics'");
        else (void)parse_type(p);
    } else if (sv_eq_cstr(name, "@_unavailableFromAsync")) {
        if (!take_attr_label(p, "message")) p_error(p, "expected 'message:' in '@_unavailableFromAsync'");
        else check_attr_string(p);
    } else if (sv_eq_cstr(name, "@_dynamicReplacement")) {
        if (!take_attr_label(p, "for") || !take_attr_decl_name(p)) p_error(p, "expected 'for:' and a function name");
    } else if (sv_eq_cstr(name, "@_typeEraser")) {
        (void)parse_type(p);
    } else if (sv_eq_cstr(name, "@_implements")) {
        (void)parse_type(p);
        if (!p_expect(p, TOK_COMMA, "expected ',' in '_implements' attribute")) return;
        bool is_name = p_at(p, TOK_OP) || p_at_kw(p, KW_SELF) || p_at_attr_name(p);
        if (!is_name || !take_attr_decl_name(p)) p_error(p, "expected a member name in '_implements' attribute");
    } else if (sv_eq_cstr(name, "@specialized")) {
        AstWhereClause wc;
        if (!p_at_kw(p, KW_WHERE)) p_error(p, "expected a where clause in 'specialized' attribute");
        else parse_where_clause(p, &wc);
    } else {
        return;
    }
    if (!p_at(p, TOK_RPAREN)) p_error(p, "expected ')' in attribute");
}

/* What is left to check once the arguments, if any, have been taken. */
static void check_builtin_attr(Parser *p, const AstAttr *a) {
    if (!a->has_args) {
        if (attr_requires_args(a->name)) p_error(p, "expected '(' in attribute");
        return;
    }
    StrView args = a->raw_args;
    if (args.len < 2 || args.ptr[args.len - 1] != ')') return;
    args = sv_trim_space(sv_make(args.ptr + 1, args.len - 2));
    if (args.len > 0 && args.ptr[args.len - 1] == ',' &&
        SV_IN(a->name, "@transpose", "@derivative", "@differentiable")) {
        p_error(p, "unexpected ',' separator");
    }
}

/* ---- Where an attribute may appear ---- */

/* Attribute name without `@`, backticks and anything that qualifies it further: `final` for
   `@final.x`. Empty for `@Module::name`, which is never built in. */
static StrView attr_base_name(StrView name) {
    uint32_t start = name.len > 1 && name.ptr[1] == '`' ? 2 : 1, end = start;
    while (end < name.len && name.ptr[end] != '`' && name.ptr[end] != '.' && name.ptr[end] != '<' &&
           name.ptr[end] != ':') end++;
    if (end < name.len && name.ptr[end] == ':') return sv_empty();
    return sv_make(name.ptr + start, end - start);
}

/* Modifiers are written without `@`. */
static bool is_modifier_name(StrView n) {
    return SV_IN(n, "final", "weak", "unowned", "lazy", "mutating", "nonmutating", "override", "required") ||
           SV_IN(n, "convenience", "optional", "dynamic", "indirect", "distributed", "consuming", "borrowing") ||
           SV_IN(n, "infix", "prefix", "postfix", "open", "package", "async", "actor", "_const", "__consuming");
}

/* Conventions and ownership of the intermediate language; reserved in source. */
static bool is_lowered_type_attr(StrView n) {
    return SV_IN(n, "noescape", "owned", "guaranteed", "unowned_inner_pointer", "error", "error_indirect") ||
           SV_IN(n, "error_unowned", "in_guaranteed", "in_constant", "inout_aliasable", "out", "callee_owned") ||
           SV_IN(n, "callee_guaranteed", "yields", "yield_once", "yield_once_2", "yield_many", "thin", "thick") ||
           SV_IN(n, "sil_weak", "sil_unowned", "sil_unmanaged", "sil_isolated", "box", "block_storage") ||
           SV_IN(n, "dynamic_self", "captures_generics", "moveOnly", "direct", "pseudogeneric", "autoreleased") ||
           SV_IN(n, "unimplementable", "objc_metatype", "pack_owned", "pack_guaranteed", "pack_inout") ||
           SV_IN(n, "pack_out", "pack_element");
}

static bool is_decl_only_attr(StrView n) {
    return SV_IN(n, "available", "objc", "main", "inlinable", "discardableResult", "frozen", "usableFromInline") ||
           SV_IN(n, "nonobjc", "objcMembers", "IBAction", "IBOutlet", "IBInspectable", "IBDesignable") ||
           SV_IN(n, "IBSegueAction", "GKInspectable", "NSCopying", "NSManaged", "NSApplicationMain") ||
           SV_IN(n, "UIApplicationMain", "dynamicCallable", "dynamicMemberLookup", "propertyWrapper") ||
           SV_IN(n, "resultBuilder", "globalActor", "testable", "requires_stored_property_inits", "inline") ||
           SV_IN(n, "warn_unqualified_access", "backDeployed", "attached", "freestanding", "implementation") ||
           SV_IN(n, "abi", "storageRestrictions", "specialized", "section", "used", "exclusivity", "const") ||
           SV_IN(n, "nonexhaustive", "constInitialized", "export", "c", "lifetime", "derivative", "transpose") ||
           SV_IN(n, "safe", "sending", "__shared", "__owned", "reasync", "__setter_access") ||
           SV_IN(n, "_transparent", "_spi", "_exported", "_implementationOnly", "_silgen_name", "_cdecl") ||
           SV_IN(n, "_semantics", "_alignment", "_effects", "_optimize", "_originallyDefinedIn", "_implements") ||
           SV_IN(n, "_documentation", "_fixed_layout", "_alwaysEmitIntoClient", "_neverEmitIntoClient") ||
           SV_IN(n, "_specialize", "_dynamicReplacement", "_disfavoredOverload", "_nonoverride", "_marker") ||
           SV_IN(n, "_hasStorage", "_hasInitialValue", "_inheritsConvenienceInitializers", "_moveOnly") ||
           SV_IN(n, "_hasMissingDesignatedInitializers", "_inheritActorContext", "_staticInitializeObjCMetadata") ||
           SV_IN(n, "_rawLayout", "_eagerMove", "_noEagerMove", "_unavailableFromAsync", "_noLocks") ||
           SV_IN(n, "_noAllocation", "_noRuntime", "_noExistentials", "_noObjCBridging", "_assemblyVision") ||
           SV_IN(n, "_spi_available", "_spiOnly", "_weakLinked", "_typeEraser", "_show_in_interface") ||
           SV_IN(n, "_restatedObjCConformance", "_objcRuntimeName", "_objcImplementation", "_expose", "_extern") ||
           SV_IN(n, "_implicitSelfCapture", "_allowFeatureSuppression", "_projectedValueProperty", "_borrowed") ||
           SV_IN(n, "_nonEphemeral", "_frozen", "_noImplicitCopy", "_nonSendable", "_unsafeInheritExecutor") ||
           SV_IN(n, "_compilerInitialized", "_preInverseGenerics", "_addressableSelf", "_nonescapable") ||
           SV_IN(n, "_addressableForDependencies", "_unsafeSelfDependentResult", "_staticExclusiveOnly") ||
           SV_IN(n, "_lexicalLifetimes", "_backDeploy", "_objc_non_lazy_realization");
}

static bool is_type_only_attr(StrView n) {
    return SV_IN(n, "escaping", "autoclosure", "convention", "unchecked", "retroactive", "reparented") ||
           SV_IN(n, "opened", "_addressable", "_opaqueReturnTypeOf") || is_lowered_type_attr(n);
}

static void check_attr_position(Parser *p, StrView name, bool on_type) {
    StrView n = attr_base_name(name);
    if (name.len > n.len + 1 && name.ptr[1] != '`' &&
        (is_decl_only_attr(n) || is_type_only_attr(n) || SV_IN(n, "Sendable", "nonisolated", "isolated"))) {
        p_error(p, "a built-in attribute has no members or generic arguments");
    }
    if (on_type) {
        if (is_modifier_name(n) || is_decl_only_attr(n)) {
            p_error(p, "attribute can only be applied to declarations, not types");
        } else if (is_lowered_type_attr(n)) {
            p_error(p, "unknown attribute");
        }
    } else if (is_modifier_name(n) || SV_IN(n, "nonisolated", "isolated", "_local")) {
        p_error(p, "this is a declaration modifier, not an attribute");
    } else if (is_type_only_attr(n)) {
        p_error(p, "attribute can only be applied to types, not declarations");
    }
}

/* A property wrapper, macro, result builder or global actor takes the arguments of a call. */
static bool is_custom_attr(StrView name) {
    StrView n = attr_base_name(name);
    if (n.len == 0 || (name.len > n.len + 1 && name.ptr[1] != '`')) return true;
    return !is_decl_only_attr(n) && !is_type_only_attr(n) && !is_modifier_name(n) && !attr_never_takes_args(name) &&
           !attr_requires_args(name) && !attr_may_take_args(name) &&
           !SV_IN(n, "nonisolated", "isolated", "rethrows", "unknown", "_nonEphemeral", "_functionBuilder");
}

static bool p_at_effect(const Parser *p);

/* The parens after a custom attribute hold its arguments unless what follows them shows that they are a
   parameter list, a parenthesized type, or the parameters of a closure: `{ @MainActor (x) in`. */
static bool p_at_custom_attr_args(Parser *p) {
    if (!p_at(p, TOK_LPAREN) || (p->tok.flags & TOK_FLAG_AT_BOL)) return false;
    ParserState saved = p_save(p);
    bool spaced = (p->tok.flags & TOK_FLAG_SPACE_LEFT) != 0;
    p->silent_speculative = true;
    (void)consume_balanced_parens_raw(p);
    bool no = p_at_effect(p) || p_at_kw(p, KW_THROW) || p_at_op(p, "->") || p_at_word(p, "reasync") ||
              p_at(p, TOK_RPAREN) || p_at(p, TOK_RBRACE) || p_at(p, TOK_RBRACKET) || p_op_starts_with(p, '>') ||
              (spaced && p_at_kw(p, KW_IN));
    p_restore(p, saved);
    return !no;
}

static AstCallArg *parse_arg_list(Parser *p, uint32_t *out_count, TokKind close_tok);

static bool can_start_generic_args(const Parser *p);
static bool probe_generic_spec(Parser *p);
static AstType **parse_generic_args(Parser *p, uint32_t *out_count);
static bool probe_accessor_block(Parser *p);
static bool probe_accessor_after_init(Parser *p);

static AstAttrList parse_attrs_on(Parser *p, bool on_type) {
    AttrVec v = {0};
    while (p_at(p, TOK_ATTR)) {
        KwKind name_kw = lookup_keyword(sv_make(p->lex.src + p->tok.start + 1, p->tok.len - 1));
        if ((is_reserved_keyword(name_kw) && (name_kw != KW_RETHROWS || on_type)) ||
            SV_IN(p_text(p, p->tok), "@_", "@any", "@some", "@each")) {
            p_error(p, "expected an attribute name");
        }
        Token t = p_advance(p);
        AstAttr a;
        memset(&a, 0, sizeof(a));
        a.loc = tok_loc(p, t);
        uint32_t name_start = t.start;
        uint32_t name_end = t.start + t.len;
        if (p_at(p, TOK_COLON) && !(p->tok.flags & TOK_FLAG_SPACE_LEFT) &&
            name_end + 1 < p->lex.len && p->lex.src[name_end + 1] == ':') { /* `@Module::Name` */
            p_advance(p);
            p_advance(p);
            if (is_ident_like(p->tok)) {
                Token member = p_advance(p);
                name_end = member.start + member.len;
            } else {
                p_error(p, "expected an attribute name");
            }
        }
        /* Optional generic args on attribute type e.g. `@A<Float>` */
        if (can_start_generic_args(p)) {
            uint32_t gcnt = 0;
            (void)parse_generic_args(p, &gcnt);
            name_end = p->prev.start + p->prev.len;
        }
        /* Qualified attributes like `@Module.Name` or `@B<Float>.Generic<Float>` */
        while (p_at_op(p, ".") && !(p->tok.flags & TOK_FLAG_SPACE_LEFT)) {
            ParserState dot_save = p_save(p);
            p_advance(p);
            if (p_at_module_selector(p)) (void)p_take_module_selector(p);
            if (is_ident_like(p->tok) && !(p->tok.flags & TOK_FLAG_SPACE_LEFT)) {
                if (p_at_reserved(p) && !p_at_kw(p, KW_SELF) && !p_at_kw(p, KW_SELF_UPPER)) {
                    p_error(p, "expected identifier in dotted attribute name");
                }
                name_end = p->tok.start + p->tok.len;
                p_advance(p);
                if (can_start_generic_args(p)) {
                    uint32_t gcnt = 0;
                    (void)parse_generic_args(p, &gcnt);
                    name_end = p->prev.start + p->prev.len;
                }
            } else {
                p_restore(p, dot_save);
                break;
            }
        }
        a.name = sv_make(p->lex.src + name_start, name_end - name_start);
        if (is_custom_attr(a.name) ? p_at_custom_attr_args(p) : p_at_attr_args(p, a.name)) {
            ParserState open = p_save(p);
            a.has_args = true;
            bool is_available = sv_eq_cstr(a.name, "@available");
            if (is_available && !p->silent_speculative) {
                check_available_attr_args(p);
                p_rewind_keeping_errors(p, open);
            }
            a.raw_args = consume_balanced_parens_raw(p);
            if (is_available || SV_IN(a.name, "@backDeployed", "@_backDeploy", "@_originallyDefinedIn")) {
                a.raw_args = without_version_names(p, a.raw_args);
            }
            if (!attr_requires_args(a.name) && at_function_arrow(p)) {
                /* `@MainActor() -> Void`: the parens start the function type */
                p_restore(p, open);
                a.has_args = false;
                a.raw_args = sv_empty();
            } else if (!is_available && !p->silent_speculative && p->error_count == 0) {
                ParserState after = p_save(p);
                p_restore(p, open);
                if (is_custom_attr(a.name)) { /* checked once per nesting level: closures hold attributes */
                    uint32_t count = 0;
                    p_advance(p);
                    (void)parse_arg_list(p, &count, TOK_RPAREN);
                } else {
                    check_builtin_attr_args(p, a.name);
                }
                p_rewind_keeping_errors(p, after);
            }
        }
        if (on_type || !p->silent_speculative) { /* no probe of a declaration or closure depends on these */
            if (!on_type && sv_eq_cstr(a.name, "@unknown")) {
                p_error(p, "'@unknown' may only be used on switch cases");
            }
            check_attr_position(p, a.name, on_type);
            check_builtin_attr(p, &a);
        }
        AttrVec_push(p->arena, &v, a);
    }
    AstAttrList list = { v.data, v.len };
    return list;
}

static AstAttrList parse_attrs(Parser *p) {
    return parse_attrs_on(p, false);
}

#define MODS_ACCESS (MOD_PUBLIC | MOD_PRIVATE | MOD_FILEPRIVATE | MOD_INTERNAL | MOD_PACKAGE | MOD_OPEN)
#define MODS_ACCESS_SET (MOD_PUBLIC_SET | MOD_PRIVATE_SET | MOD_FILEPRIV_SET | MOD_INTERNAL_SET | \
                         MOD_PACKAGE_SET | MOD_OPEN_SET)
#define MODS_FIXITY (MOD_INFIX | MOD_PREFIX | MOD_POSTFIX)
#define MODS_REFERENCE (MOD_WEAK | MOD_UNOWNED | MOD_UNOWNED_SAFE | MOD_UNOWNED_UNSAFE)

/* Record one modifier, diagnosing repeats and mutually exclusive groups. */
static void add_modifier(Parser *p, uint64_t *mods, uint64_t bit) {
    if ((*mods & bit) || ((bit & MODS_REFERENCE) && (*mods & MODS_REFERENCE))) {
        p_error(p, "duplicate modifier");
    } else if (((bit & MODS_ACCESS) && (*mods & MODS_ACCESS)) ||
               ((bit & MODS_ACCESS_SET) && (*mods & MODS_ACCESS_SET))) {
        p_error(p, "multiple incompatible access-level modifiers specified");
    }
    *mods |= bit;
}

static bool is_decl_keyword(KwKind kw);

/* Can the current word be a declaration modifier? Most of these are ordinary names elsewhere. */
static bool p_at_modifier_word(const Parser *p) {
    if (p->tok.kind != TOK_IDENT) return false;
    switch (p->tok.kw) {
        case KW_PUBLIC: case KW_PRIVATE: case KW_FILEPRIVATE: case KW_INTERNAL: case KW_PACKAGE: case KW_OPEN:
        case KW_STATIC: case KW_FINAL: case KW_OVERRIDE: case KW_MUTATING: case KW_NONMUTATING: case KW_LAZY:
        case KW_WEAK: case KW_UNOWNED: case KW_OPTIONAL: case KW_REQUIRED: case KW_CONVENIENCE: case KW_INDIRECT:
        case KW_NONISOLATED: case KW_ISOLATED: case KW_DISTRIBUTED: case KW_DYNAMIC: case KW_CONSUMING:
        case KW_BORROWING: case KW_INFIX: case KW_PREFIX: case KW_POSTFIX:
            return true;
        case KW_NONE:
            return SV_IN(p_text(p, p->tok), "__consuming", "_const", "_local");
        default:
            return false;
    }
}

/* `isolated`, `_const` and `_local` are modifiers when the declaration goes on after them. */
static bool next_continues_decl(Parser *p) {
    ParserState saved = p_save(p);
    p_advance(p);
    bool yes = p_at_modifier_word(p) || p_at(p, TOK_HASH_IDENT) ||
               (p->tok.kind == TOK_IDENT && is_decl_keyword(p->tok.kw));
    p_restore(p, saved);
    return yes;
}

/* After `class`: a member keyword or another modifier makes `class` a modifier too. A modifier word
   that is not reserved can also be the name of the class: `class final: Base {}`. */
static bool p_at_class_member(Parser *p) {
    if (p_at_kw(p, KW_FUNC) || p_at_kw(p, KW_VAR) || p_at_kw(p, KW_LET) ||
        p_at_kw(p, KW_SUBSCRIPT) || p_at_kw(p, KW_INIT)) return true;
    if (!p_at_modifier_word(p)) return false;
    if (is_reserved_keyword(p->tok.kw)) return true;
    ParserState saved = p_save(p);
    p_advance(p);
    bool is_name = p_at(p, TOK_LBRACE) || p_at(p, TOK_COLON) || p_op_starts_with(p, '<') || p_at_kw(p, KW_WHERE);
    p_restore(p, saved);
    return !is_name;
}

/* The argument of a modifier, as in `private(set)`. A space before it is accepted, a line break is not. */
static bool p_at_modifier_arg(const Parser *p) {
    return p_at(p, TOK_LPAREN) && !(p->tok.flags & TOK_FLAG_AT_BOL);
}

/* `package` as the last statement before `case` */
static bool next_is_switch_label(Parser *p) {
    ParserState saved = p_save(p);
    p_advance(p);
    bool yes = p_at_kw(p, KW_CASE) && (p->tok.flags & TOK_FLAG_AT_BOL);
    p_restore(p, saved);
    return yes;
}

static uint64_t parse_modifiers(Parser *p) {
    uint64_t mods = 0;
    bool saw_const = false, saw_local = false;
    while (p->tok.kind == TOK_IDENT) {
        KwKind kw = p->tok.kw;
        switch (kw) {
            case KW_PUBLIC:
            case KW_PRIVATE:
            case KW_FILEPRIVATE:
            case KW_INTERNAL:
            case KW_PACKAGE:
            case KW_OPEN: {
                if (kw == KW_PACKAGE && p->in_switch_case && next_is_switch_label(p)) return mods;
                uint64_t base_bit = 0, set_bit = 0;
                if (kw == KW_PUBLIC) { base_bit = MOD_PUBLIC; set_bit = MOD_PUBLIC_SET; }
                else if (kw == KW_PRIVATE) { base_bit = MOD_PRIVATE; set_bit = MOD_PRIVATE_SET; }
                else if (kw == KW_FILEPRIVATE) { base_bit = MOD_FILEPRIVATE; set_bit = MOD_FILEPRIV_SET; }
                else if (kw == KW_INTERNAL) { base_bit = MOD_INTERNAL; set_bit = MOD_INTERNAL_SET; }
                else if (kw == KW_PACKAGE) { base_bit = MOD_PACKAGE; set_bit = MOD_PACKAGE_SET; }
                else if (kw == KW_OPEN) { base_bit = MOD_OPEN; set_bit = MOD_OPEN_SET; }
                ParserState saved = p_save(p);
                p_advance(p);
                if (p_at_modifier_arg(p)) {
                    p_advance(p);
                    if (p_at_kw(p, KW_SET)) {
                        p_advance(p);
                        if (p_at(p, TOK_RPAREN)) {
                            p_advance(p);
                            add_modifier(p, &mods, set_bit);
                            continue;
                        }
                    }
                    p_restore(p, saved);
                    return mods;
                }
                add_modifier(p, &mods, base_bit);
                continue;
            }
            case KW_STATIC: add_modifier(p, &mods, MOD_STATIC); p_advance(p); continue;
            case KW_CLASS: {
                /* `class` is a modifier only when followed by func/var/let/subscript/init or another modifier */
                ParserState saved = p_save(p);
                p_advance(p);
                if (p_at_class_member(p)) {
                    add_modifier(p, &mods, MOD_CLASS);
                    continue;
                }
                p_restore(p, saved);
                return mods;
            }
            case KW_ASYNC: { /* `async let` */
                ParserState saved = p_save(p);
                p_advance(p);
                if (p_at_kw(p, KW_LET) || p_at_kw(p, KW_VAR)) {
                    add_modifier(p, &mods, MOD_ASYNC);
                    continue;
                }
                p_restore(p, saved);
                return mods;
            }
            case KW_FINAL: add_modifier(p, &mods, MOD_FINAL); p_advance(p); continue;
            case KW_OVERRIDE: add_modifier(p, &mods, MOD_OVERRIDE); p_advance(p); continue;
            case KW_MUTATING: add_modifier(p, &mods, MOD_MUTATING); p_advance(p); continue;
            case KW_NONMUTATING: add_modifier(p, &mods, MOD_NONMUTATING); p_advance(p); continue;
            case KW_LAZY: add_modifier(p, &mods, MOD_LAZY); p_advance(p); continue;
            case KW_WEAK: add_modifier(p, &mods, MOD_WEAK); p_advance(p); continue;
            case KW_UNOWNED: {
                p_advance(p);
                if (p_at_modifier_arg(p)) {
                    ParserState saved = p_save(p);
                    p_advance(p);
                    if (p->tok.kind == TOK_IDENT && sv_eq_cstr(p_text(p, p->tok), "safe")) {
                        p_advance(p);
                        if (p_at(p, TOK_RPAREN)) { p_advance(p); add_modifier(p, &mods, MOD_UNOWNED_SAFE); continue; }
                    } else if (p_at_kw(p, KW_UNSAFE)) {
                        p_advance(p);
                        if (p_at(p, TOK_RPAREN)) { p_advance(p); add_modifier(p, &mods, MOD_UNOWNED_UNSAFE); continue; }
                    }
                    p_restore(p, saved);
                }
                add_modifier(p, &mods, MOD_UNOWNED);
                continue;
            }
            case KW_OPTIONAL: add_modifier(p, &mods, MOD_OPTIONAL); p_advance(p); continue;
            case KW_REQUIRED: add_modifier(p, &mods, MOD_REQUIRED); p_advance(p); continue;
            case KW_CONVENIENCE: add_modifier(p, &mods, MOD_CONVENIENCE); p_advance(p); continue;
            case KW_INDIRECT: add_modifier(p, &mods, MOD_INDIRECT); p_advance(p); continue;
            case KW_NONISOLATED: {
                p_advance(p);
                if (p_at_modifier_arg(p)) {
                    ParserState saved = p_save(p);
                    p_advance(p);
                    if (p_at_kw(p, KW_UNSAFE)) {
                        p_advance(p);
                        if (p_at(p, TOK_RPAREN)) {
                            p_advance(p);
                            add_modifier(p, &mods, MOD_NONISOLATED);
                            add_modifier(p, &mods, MOD_UNSAFE);
                            continue;
                        }
                    } else if (p->tok.kind == TOK_IDENT && sv_eq_cstr(p_text(p, p->tok), "nonsending")) {
                        p_advance(p);
                        if (p_at(p, TOK_RPAREN)) {
                            p_advance(p);
                            add_modifier(p, &mods, MOD_NONISOLATED);
                            add_modifier(p, &mods, MOD_NONSENDING);
                            continue;
                        }
                    }
                    p_restore(p, saved);
                }
                add_modifier(p, &mods, MOD_NONISOLATED);
                continue;
            }
            case KW_ISOLATED: {
                if (!next_continues_decl(p)) return mods;
                add_modifier(p, &mods, MOD_ISOLATED);
                p_advance(p);
                continue;
            }
            case KW_DISTRIBUTED: add_modifier(p, &mods, MOD_DISTRIBUTED); p_advance(p); continue;
            case KW_DYNAMIC: add_modifier(p, &mods, MOD_DYNAMIC); p_advance(p); continue;
            case KW_CONSUMING: add_modifier(p, &mods, MOD_CONSUMING); p_advance(p); continue;
            case KW_BORROWING: add_modifier(p, &mods, MOD_BORROWING); p_advance(p); continue;
            case KW_INFIX: add_modifier(p, &mods, MOD_INFIX); p_advance(p); continue;
            case KW_PREFIX: add_modifier(p, &mods, MOD_PREFIX); p_advance(p); continue;
            case KW_POSTFIX: add_modifier(p, &mods, MOD_POSTFIX); p_advance(p); continue;
            case KW_ACTOR: {
                /* `distributed actor` handled above; `actor` itself is the decl keyword */
                return mods;
            }
            case KW_NONE: {
                StrView s = p_text(p, p->tok);
                if (sv_eq_cstr(s, "__consuming")) { add_modifier(p, &mods, MOD_CONSUMING); p_advance(p); continue; }
                bool is_const = sv_eq_cstr(s, "_const");
                if ((is_const || sv_eq_cstr(s, "_local")) && next_continues_decl(p)) {
                    bool *seen = is_const ? &saw_const : &saw_local;
                    if (*seen) p_error(p, "duplicate modifier");
                    *seen = true;
                    p_advance(p);
                    continue;
                }
                return mods;
            }
            default:
                return mods;
        }
    }
    return mods;
}

static bool is_decl_keyword(KwKind kw) {
    switch (kw) {
        case KW_IMPORT:
        case KW_STRUCT:
        case KW_CLASS:
        case KW_ACTOR:
        case KW_ENUM:
        case KW_PROTOCOL:
        case KW_EXTENSION:
        case KW_FUNC:
        case KW_INIT:
        case KW_DEINIT:
        case KW_SUBSCRIPT:
        case KW_VAR:
        case KW_LET:
        case KW_TYPEALIAS:
        case KW_ASSOCIATEDTYPE:
        case KW_PRECEDENCEGROUP:
        case KW_OPERATOR:
        case KW_MACRO:
        case KW_CASE:
            return true;
        default:
            return false;
    }
}

static bool is_decl_start(Parser *p) {
    if (p_at(p, TOK_HASH_IF)) return true;
    if (p->tok.kind == TOK_IDENT && is_decl_keyword(p->tok.kw)) {
        /* `actor` is contextual: only starts a decl when followed by an identifier (e.g. `actor Foo`),
           not when used as a variable/expression like `actor.assumeIsolated { ... }`. */
        if (p->tok.kw == KW_ACTOR) {
            ParserState saved = p_save(p);
            p_advance(p);
            bool yes = is_ident_like(p->tok) && !p_at_reserved(p);
            p_restore(p, saved);
            return yes;
        }
        /* `macro` is contextual too: `macro name` declares, `macro = 5` / `macro.x` / `macro as T` does not. */
        if (p->tok.kw == KW_MACRO) {
            ParserState saved = p_save(p);
            p_advance(p);
            bool yes = is_ident_like(p->tok) && !p_at_reserved(p);
            p_restore(p, saved);
            return yes;
        }
        /* Guard against `case` being confused in statements; `is_decl_start` handles enum case inside types */
        return true;
    }
    /* outside a type, a plain `async let` is left to parse_stmt */
    if (p_at(p, TOK_ATTR) || p_at_modifier_word(p) || (p_at_kw(p, KW_ASYNC) && p->ctx >= CTX_STRUCT)) {
        bool has_attrs = p_at(p, TOK_ATTR);
        /* The words of a run of modifiers without a declaration are statements, asked about one by one. */
        if (!has_attrs && p->tok.start >= p->no_decl_from && p->tok.start < p->no_decl_to) return false;
        ParserState saved = p_save(p);
        p->silent_speculative = true;
        (void)parse_attrs(p);
        uint32_t mods_start = p->tok.start;
        uint64_t mods = parse_modifiers(p);
        /* the call settles whether a contextual `actor` or `macro` declares something */
        bool yes = (p->tok.kind == TOK_IDENT && is_decl_keyword(p->tok.kw) && is_decl_start(p)) ||
                   p_at(p, TOK_HASH_IF) || p_at(p, TOK_HASH_IDENT);
        if (!yes && p->tok.start > mods_start) {
            p->no_decl_from = mods_start;
            p->no_decl_to = p->tok.start;
        }
        /* outside a type, a leading `open(set)` calls a function named `open` */
        if ((mods & MOD_OPEN_SET) && !has_attrs && p->ctx < CTX_STRUCT) yes = false;
        p_restore(p, saved);
        return yes;
    }
    return false;
}

/* ---- Types ---- */

static AstType *make_type(Parser *p, AstTypeKind kind, SrcLoc loc) {
    AstType *t = ARENA_ALLOC(p->arena, AstType);
    t->kind = kind;
    t->loc = loc;
    return t;
}

static AstType *make_wrapper_type(Parser *p, AstTypeKind kind, SrcLoc loc, AstType *inner) {
    AstType *t = make_type(p, kind, loc);
    t->as.unary.inner = inner;
    return t;
}

/* The specifier `word` in front of `t`. */
static AstType *with_specifier(Parser *p, Token word, SrcLoc loc, AstType *t) {
    const uint32_t old = t->kind == TYPE_ATTRIBUTED ? t->as.attributed.specifier_count : 0;
    StrView *words = ARENA_ALLOC_N(p->arena, StrView, old + 1);
    words[0] = p_text(p, word);
    if (old) memcpy(words + 1, t->as.attributed.specifiers, old * sizeof *words);
    if (t->kind != TYPE_ATTRIBUTED) {
        AstType *at = make_type(p, TYPE_ATTRIBUTED, loc);
        at->as.attributed.inner = t;
        t = at;
    }
    t->as.attributed.specifier = words[0];
    t->as.attributed.specifiers = words;
    t->as.attributed.specifier_count = old + 1;
    return t;
}

static bool can_start_generic_args(const Parser *p) {
    return p_op_starts_with(p, '<') && !(p->tok.flags & TOK_FLAG_SPACE_LEFT);
}

static AstType **parse_generic_args(Parser *p, uint32_t *out_count) {
    TypeVec args = {0};
    if (!enter_depth(p)) { *out_count = 0; return NULL; }
    p_consume_op_char(p, '<');
    while (!p_at(p, TOK_EOF) && !p_op_starts_with(p, '>') && !p_should_abort(p)) {
        /* SE-0452: generic value argument (integer literal, optionally negated) */
        AstType *arg = NULL;
        if (p_at(p, TOK_INT)) {
            Token nt = p_advance(p);
            arg = make_type(p, TYPE_NAMED, tok_loc(p, nt));
            arg->as.named.name = make_ident(p, nt);
        } else if (p_at_op(p, "-")) {
            ParserState saved = p_save(p);
            Token minus = p_advance(p);
            if (p_at(p, TOK_INT)) {
                Token nt = p_advance(p);
                arg = make_type(p, TYPE_NAMED, tok_loc(p, minus));
                arg->as.named.name.loc = tok_loc(p, minus);
                arg->as.named.name.name = sv_make(p->lex.src + minus.start, (nt.start + nt.len) - minus.start);
            } else {
                p_restore(p, saved);
                arg = parse_type(p);
            }
        } else {
            arg = parse_type(p);
        }
        TypeVec_push(p->arena, &args, arg);
        if (p_at(p, TOK_COMMA)) {
            p_advance(p);
            continue;
        }
        break;
    }
    if (p_op_starts_with(p, '>')) {
        p_consume_op_char(p, '>');
    } else {
        p_error(p, "expected '>' to close generic argument list");
    }
    leave_depth(p);
    *out_count = args.len;
    return args.data ? args.data : ARENA_ALLOC_N(p->arena, AstType *, 1);
}

static AstType *parse_throws_clause(Parser *p, bool *out_throws, bool *out_rethrows) {
    *out_throws = false;
    *out_rethrows = false;
    if (p_at_kw(p, KW_THROWS)) {
        *out_throws = true;
        p_advance(p);
        if (p_at(p, TOK_LPAREN)) {
            p_advance(p);
            AstType *et = parse_type(p);
            p_expect(p, TOK_RPAREN, "expected ')' after typed throws type");
            return et;
        }
        return NULL;
    }
    if (p_at_kw(p, KW_RETHROWS)) {
        *out_rethrows = true;
        p_advance(p);
        return NULL;
    }
    return NULL;
}

typedef struct Effects {
    bool is_async, is_throws, is_rethrows;
    AstType *throws_type;
} Effects;

static bool p_at_effect(const Parser *p) {
    return p_at_kw(p, KW_ASYNC) || p_at_kw(p, KW_THROWS) || p_at_kw(p, KW_RETHROWS);
}

/* `async throws(E)`. `rethrows` is only meaningful on function declarations, and `reasync` only in
 * the interface of a library. */
static Effects parse_effects(Parser *p, bool is_func_decl) {
    Effects fx = {0};
    /* a probe, which no error count stops, gives up on endless repeats */
    for (uint32_t words = 0; words < PARSER_MAX_ERRORS || !p->silent_speculative; words++) {
        bool is_reasync = is_func_decl && p->is_interface && p->tok.kind == TOK_IDENT && p->tok.kw == KW_NONE &&
                          sv_eq_cstr(p_text(p, p->tok), "reasync");
        if (is_reasync || p_at_kw(p, KW_ASYNC)) {
            if (fx.is_async) p_error(p, "'async' has already been specified");
            else if (fx.is_throws || fx.is_rethrows) p_error(p, "'async' must precede 'throws'");
            fx.is_async = true;
            p_advance(p);
            continue;
        }
        if (p_at_kw(p, KW_THROWS) || p_at_kw(p, KW_RETHROWS)) {
            if (fx.is_throws || fx.is_rethrows) p_error(p, "'throws' has already been specified");
            if (p_at_kw(p, KW_RETHROWS) && !is_func_decl) {
                p_error(p, "only function declarations may be marked 'rethrows'");
            }
            bool t = false, rt = false;
            AstType *et = parse_throws_clause(p, &t, &rt);
            if (et) fx.throws_type = et;
            fx.is_throws |= t;
            fx.is_rethrows |= rt;
            continue;
        }
        break;
    }
    return fx;
}

/* At `->`, or at effect keywords that lead to one (possibly on the next line)? */
static bool at_function_arrow(Parser *p) {
    if (p_at_op(p, "->")) return true;
    if (!p_at_effect(p)) return false;
    ParserState saved = p_save(p);
    p->silent_speculative = true;
    while (p_at_effect(p)) {
        bool may_have_type = p_at_kw(p, KW_THROWS);
        p_advance(p);
        if (may_have_type && p_at(p, TOK_LPAREN)) {
            (void)consume_balanced_parens_raw(p);
        }
    }
    bool yes = p_at_op(p, "->");
    p_restore(p, saved);
    return yes;
}

/* A word that goes before a whole type and is followed by one: `sending P`, `each T`, `any P`. */
static bool p_at_type_specifier(Parser *p) {
    if (!(p_at_kw(p, KW_INOUT) || p_at_kw(p, KW_BORROWING) || p_at_kw(p, KW_CONSUMING) || p_at_kw(p, KW_ISOLATED) ||
          p_at_kw(p, KW_SENDING) || p_at_kw(p, KW_REPEAT) || p_at_kw(p, KW_EACH) || p_at_kw(p, KW_ANY) ||
          p_at_kw(p, KW_SOME))) return false;
    ParserState saved = p_save(p);
    p_advance(p);
    bool yes = is_ident_like(p->tok) && !p_at_reserved(p) && !(p->tok.flags & TOK_FLAG_AT_BOL);
    p_restore(p, saved);
    return yes || p_at_kw(p, KW_INOUT) || p_at_kw(p, KW_REPEAT);
}

static AstType *parse_single_type(Parser *p) {
    if (!enter_depth(p)) return make_type(p, TYPE_ERROR, tok_loc(p, p->tok));
    SrcLoc loc = tok_loc(p, p->tok);

    /* Type attributes & specifiers in any order:
       `sending @escaping T`, `__shared sending T`, `nonisolated(nonsending) @escaping () async -> ()` */
    AttrVec all = {0};
    AstAttrList attrs = {0};
    StrView spec = sv_empty();
    SpecVec specs = {0};
    bool saw_sending = false, saw_borrowing = false, saw_ownership = false, saw_isolated = false;
    for (;;) {
        if (p_at(p, TOK_ATTR)) {
            AstAttrList more = parse_attrs_on(p, true);
            if (all.len == 0) {
                all = (AttrVec){ more.items, more.count, more.count };
            } else {
                for (uint32_t i = 0; i < more.count; i++) AttrVec_push(p->arena, &all, more.items[i]);
            }
            attrs = (AstAttrList){ all.data, all.len };
            continue;
        }
        if (p->tok.kind == TOK_IDENT) {
            StrView cur_s = p_text(p, p->tok);
            bool is_spec = (
                p->tok.kw == KW_INOUT || p->tok.kw == KW_BORROWING ||
                p->tok.kw == KW_CONSUMING || p->tok.kw == KW_ISOLATED ||
                p->tok.kw == KW_SENDING || p->tok.kw == KW_OWNED ||
                p->tok.kw == KW_SHARED || p->tok.kw == KW_NONISOLATED || sv_eq_cstr(cur_s, "_const") ||
                is_under_decl_modifier(cur_s));
            if (is_spec) {
                ParserState saved = p_save(p);
                bool bare_nonisolated = p->tok.kw == KW_NONISOLATED;
                KwKind spec_kw = p->tok.kw;
                p_advance(p);
                if (saved.tok.kw == KW_NONISOLATED &&
                    p_at_modifier_arg(p)) {
                    ParserState lp = p_save(p);
                    p_advance(p);
                    if (p_at_word(p, "nonsending")) {
                        p_advance(p);
                        if (p_at(p, TOK_RPAREN)) {
                            p_advance(p);
                            bare_nonisolated = false;
                        } else {
                            p_restore(p, lp);
                        }
                    } else {
                        p_restore(p, lp);
                    }
                }
                /* Only treat as specifier if followed by something that starts a type */
                bool next_decl = p_at_reserved(p) && is_decl_keyword(p->tok.kw); /* `let a: unsafe`, line end, `let` */
                if ((p_at(p, TOK_IDENT) && !next_decl) || p_at(p, TOK_BACKTICK_IDENT) || p_at(p, TOK_LPAREN) ||
                    p_at(p, TOK_LBRACKET) || p_at(p, TOK_ATTR) || p_op_starts_with(p, '~') ||
                    p_at(p, TOK_UNDERSCORE)) {
                    if (bare_nonisolated && (attrs.count == 0 || p_at(p, TOK_LPAREN))) {
                        p_error(p, "expected '(nonsending)' after 'nonisolated' in a type");
                    }
                    if (attrs.count > 0 && spec_kw != KW_NONISOLATED) {
                        p_error(p, "parameter specifier must come before type attributes");
                    }
                    if (spec_kw == KW_ISOLATED) {
                        if (saw_isolated) p_error(p, "parameter may have at most one 'isolated' specifier");
                        saw_isolated = true;
                    }
                    if (spec_kw == KW_INOUT || spec_kw == KW_BORROWING || spec_kw == KW_CONSUMING ||
                        is_under_decl_modifier(cur_s)) {
                        if (saw_ownership) {
                            p_error(p, "at most one of 'inout', 'borrowing' or 'consuming' may be specified");
                        }
                        saw_ownership = true;
                    }
                    /* Swift 6 specifier order/conflict rules for `sending` */
                    if (spec_kw == KW_SENDING) {
                        if (saw_sending) p_error(p, "parameter may have at most one 'sending' specifier");
                        if (saw_borrowing) {
                            p_error(p, "'sending' cannot be used together with 'borrowing'");
                        }
                        saw_sending = true;
                    } else if (spec_kw == KW_BORROWING) {
                        if (saw_sending) {
                            p_error(p, "'sending' cannot be used together with 'borrowing'");
                        }
                        saw_borrowing = true;
                    } else if (spec_kw == KW_CONSUMING || spec_kw == KW_INOUT) {
                        if (saw_sending) {
                            p_error(p, "'sending' must be placed after parameter specifier");
                        }
                    }
                    if (spec.len == 0) spec = cur_s;
                    SpecVec_push(p->arena, &specs, cur_s);
                    continue;
                }
                p_restore(p, saved);
            }
        }
        break;
    }

    AstType *t = NULL;
    bool suppressed = false;

    if (p_at_kw(p, KW_SOME) || p_at_kw(p, KW_ANY)) {
        /* Note: `any` / `some` only act as type modifiers if followed by a type */
        bool is_any = p_at_kw(p, KW_ANY);
        ParserState saved = p_save(p);
        p_advance(p);
        if (p_at(p, TOK_IDENT) || p_at(p, TOK_BACKTICK_IDENT) || p_at(p, TOK_LPAREN) ||
            p_at(p, TOK_LBRACKET) || p_at(p, TOK_ATTR) || p_op_starts_with(p, '~') ||
            p_at(p, TOK_UNDERSCORE)) {
            if (p_at(p, TOK_ATTR) || p_at_type_specifier(p)) {
                p_error(p, "'any'/'some' must be followed by a constraint");
            }
            t = make_type(p, is_any ? TYPE_EXISTENTIAL : TYPE_OPAQUE, loc);
            /* The word applies once: in `any any P` the second one is a type name, and `P` is left over. */
            bool is_name = p_at_kw(p, KW_ANY) || p_at_kw(p, KW_SOME) || p_at_kw(p, KW_EACH);
            AstType *inner = is_name ? parse_primary_type(p) : parse_composition_type(p);
            const AstType *last =
                inner->kind == TYPE_COMPOSITION ? inner->as.comp.types[inner->as.comp.type_count - 1] : NULL;
            if (last && (last->kind == TYPE_OPTIONAL || last->kind == TYPE_IUO) && p->prev.kind != TOK_RPAREN) {
                p_error(p, "confusing use of optional after a composition; use parentheses to clarify precedence");
            }
            t->as.unary.inner = inner;
            if (inner->kind == TYPE_OPTIONAL || inner->kind == TYPE_IUO) { /* `any P?` is `(any P)?` */
                AstType **slot = &inner->as.unary.inner;
                while ((*slot)->kind == TYPE_OPTIONAL || (*slot)->kind == TYPE_IUO) slot = &(*slot)->as.unary.inner;
                t->as.unary.inner = *slot;
                *slot = t;
                t = inner;
            }
            if (attrs.count > 0 || spec.len > 0) {
                AstType *at = make_type(p, TYPE_ATTRIBUTED, loc);
                at->as.attributed.attrs = attrs;
                at->as.attributed.specifier = spec;
                at->as.attributed.specifiers = specs.data;
                at->as.attributed.specifier_count = specs.len;
                at->as.attributed.inner = t;
                t = at;
            }
            leave_depth(p);
            return t;
        }
        p_restore(p, saved);
        p_error(p, "expected a type after 'any' or 'some'");
    }

    if (p_op_starts_with(p, '~')) {
        p_consume_op_char(p, '~');
        suppressed = true; /* applies to the whole of `~A.B` */
        t = parse_primary_type(p);
    } else if (p_at_kw(p, KW_REPEAT)) {
        ParserState saved = p_save(p);
        p_advance(p);
        if ((p_at(p, TOK_IDENT) && !p_at_kw(p, KW_REPEAT)) || p_at(p, TOK_LPAREN) || p_at(p, TOK_LBRACKET) ||
            p_at(p, TOK_BACKTICK_IDENT) || p_at(p, TOK_ATTR)) {
            t = make_type(p, TYPE_PACK_EXPANSION, loc);
            t->as.unary.inner = parse_type(p);
        } else {
            p_restore(p, saved);
            t = parse_primary_type(p);
        }
    } else if (p_at_kw(p, KW_EACH)) {
        ParserState saved = p_save(p);
        p_advance(p);
        if (p_at(p, TOK_IDENT) || p_at(p, TOK_BACKTICK_IDENT) || p_at(p, TOK_LPAREN) || p_at(p, TOK_LBRACKET)) {
            t = make_type(p, TYPE_PACK_ELEMENT, loc);
            t->as.unary.inner = parse_primary_type(p);
        } else {
            p_restore(p, saved);
            p_error(p, "expected type");
            t = parse_primary_type(p);
        }
    } else {
        t = parse_primary_type(p);
    }

    /* Postfix: .Member, .Type, .Protocol, ?, !, function arrow `async throws -> R` */
    for (;;) {
        if (p_at_op(p, ".")) {
            ParserState saved = p_save(p);
            p_advance(p);
            if (p_at_kw(p, KW_TYPE_UPPER)) {
                p_advance(p);
                AstType *mt = make_type(p, TYPE_METATYPE, loc);
                mt->as.metatype.base = t;
                mt->as.metatype.is_protocol = false;
                t = mt;
            } else if (p_at_kw(p, KW_PROTOCOL_UPPER)) {
                p_advance(p);
                AstType *mt = make_type(p, TYPE_METATYPE, loc);
                mt->as.metatype.base = t;
                mt->as.metatype.is_protocol = true;
                t = mt;
            } else if ((is_ident_like(p->tok) && !is_reserved_type_keyword(p->tok.kw) && !p_at_kw(p, KW_ANY_UPPER)) ||
                       p_at_kw(p, KW_SELF_UPPER)) {
                StrView from = p_take_module_name(p); /* `Base.Module::Member` */
                AstIdent member = make_ident(p, p_advance(p));
                member.module = from;
                AstType *nt = make_type(p, TYPE_NAMED, member.loc);
                nt->as.named.base = t;
                nt->as.named.name = member;
                if (p_op_starts_with(p, '<')) {
                    nt->as.named.generic_args = parse_generic_args(p, &nt->as.named.generic_arg_count);
                }
                t = nt;
            } else {
                p_restore(p, saved);
                break;
            }
            continue;
        }
        if (suppressed) t = make_wrapper_type(p, TYPE_SUPPRESSED, loc, t);
        suppressed = false;
        if (p_op_starts_with(p, '?') && !(p->tok.flags & TOK_FLAG_SPACE_LEFT)) {
            p_consume_op_char(p, '?'); /* `T?.Member` leaves the `.` for the next round */
            AstType *opt = make_type(p, TYPE_OPTIONAL, loc);
            opt->as.unary.inner = t;
            t = opt;
            continue;
        }
        if (p_op_starts_with(p, '!') && !(p->tok.flags & TOK_FLAG_SPACE_LEFT)) {
            p_consume_op_char(p, '!'); /* `var x: Int!=nil` leaves the `=` */
            AstType *iuo = make_type(p, TYPE_IUO, loc);
            iuo->as.unary.inner = t;
            t = iuo;
            continue;
        }
        break;
    }
    if (suppressed) t = make_wrapper_type(p, TYPE_SUPPRESSED, loc, t);

    if (attrs.count > 0 || spec.len > 0) {
        AstType *at = make_type(p, TYPE_ATTRIBUTED, loc);
        at->as.attributed.attrs = attrs;
        at->as.attributed.specifier = spec;
        at->as.attributed.specifiers = specs.data;
        at->as.attributed.specifier_count = specs.len;
        at->as.attributed.inner = t;
        t = at;
    }

    leave_depth(p);
    return t;
}

/* Just inside `[`: is this `count of Element`? */
static bool at_inline_array_count(Parser *p) {
    if (!p_at(p, TOK_INT) && !is_label_like(p->tok)) return false;
    ParserState saved = p_save(p);
    p_advance(p);
    bool yes = p->tok.kind == TOK_IDENT && !(p->tok.flags & TOK_FLAG_AT_BOL) &&
               sv_eq_cstr(p_text(p, p->tok), "of");
    if (yes) {
        p_advance(p);
        yes = is_label_like(p->tok) || p_at(p, TOK_LPAREN) || p_at(p, TOK_LBRACKET) || p_at(p, TOK_ATTR);
    }
    p_restore(p, saved);
    return yes;
}

static AstType *parse_primary_type(Parser *p) {
    SrcLoc loc = tok_loc(p, p->tok);

    if (p_at(p, TOK_LPAREN)) {
        p_advance(p);
        TupleTypeVec elems = {0};
        bool named_first = false; /* some element starts with a label other than `_` */
        bool two_labels = false;
        while (!p_at(p, TOK_RPAREN) && !p_at(p, TOK_EOF)) {
            AstTupleTypeElem e;
            memset(&e, 0, sizeof(e));
            /* Optional label: `name: Type` or `_ name: Type` */
            if (is_label_like(p->tok) && !p_at_kw(p, KW_INOUT) && !p_at_module_selector(p)) {
                ParserState saved = p_save(p);
                Token first = p_advance(p);
                if (p_at(p, TOK_COLON)) {
                    p_advance(p);
                    e.label = label_text(p, first);
                    if (first.kind != TOK_UNDERSCORE) named_first = true;
                } else if (is_label_like(p->tok) && !p_at_module_selector(p)) {
                    Token second = p_advance(p);
                    if (p_at(p, TOK_COLON)) {
                        p_advance(p);
                        e.label = label_text(p, second);
                        two_labels = true;
                        if (first.kind != TOK_UNDERSCORE) named_first = true;
                    } else {
                        p_restore(p, saved);
                    }
                } else {
                    p_restore(p, saved);
                }
            }
            e.type = parse_type(p);
            if (p_at_op(p, "...")) {
                p_advance(p);
                e.type->is_variadic = true;
            }
            TupleTypeVec_push(p->arena, &elems, e);
            if (p_at(p, TOK_COMMA)) {
                p_advance(p);
                continue;
            }
            break;
        }
        p_expect(p, TOK_RPAREN, "expected ')' in tuple or function type");
        bool is_func = at_function_arrow(p);
        if (is_func && named_first) {
            p_error(p, "function types cannot have argument labels; use '_' before the name");
        } else if (!is_func && two_labels) {
            p_error(p, "tuple element cannot have two labels");
        }
        /* `(repeat each T)` is a tuple, whatever the pack holds; `(T!)` keeps its parens because IUO is invalid inside parens */
        if (elems.len == 1 && elems.data[0].label.len == 0 && !is_func &&
            elems.data[0].type->kind != TYPE_PACK_EXPANSION &&
            elems.data[0].type->kind != TYPE_IUO) {
            return elems.data[0].type;
        }
        AstType *tup = make_type(p, TYPE_TUPLE, loc);
        tup->as.tuple.elems = elems.data;
        tup->as.tuple.elem_count = elems.len;
        return tup;
    }

    if (p_at(p, TOK_LBRACKET)) {
        p_advance(p);
        /* Swift 6.2 InlineArray: `[3 of Int]`, `[N of Int]`, `[_ of Int]` */
        if (at_inline_array_count(p)) {
            Token cnt = p_advance(p);
            p_advance(p); /* 'of' */
            AstType *ia = make_type(p, TYPE_INLINE_ARRAY, loc);
            AstExpr *ce = ARENA_ALLOC(p->arena, AstExpr);
            ce->loc = tok_loc(p, cnt);
            if (cnt.kind == TOK_INT) {
                ce->kind = EXPR_INT;
                ce->as.lit = p_text(p, cnt);
            } else if (cnt.kind == TOK_UNDERSCORE) {
                ce->kind = EXPR_WILDCARD;
            } else {
                ce->kind = EXPR_IDENT;
                ce->as.ident = make_ident(p, cnt);
            }
            ia->as.inline_array.count_expr = ce;
            ia->as.inline_array.elem_type = parse_type(p);
            p_expect(p, TOK_RBRACKET, "expected ']' in inline array type");
            return ia;
        }
        AstType *first = parse_type(p);
        if (p_at(p, TOK_COLON)) {
            p_advance(p);
            AstType *val = parse_type(p);
            p_expect(p, TOK_RBRACKET, "expected ']' in dictionary type");
            AstType *dt = make_type(p, TYPE_DICT, loc);
            dt->as.dict.key = first;
            dt->as.dict.value = val;
            return dt;
        }
        p_expect(p, TOK_RBRACKET, "expected ']' in array type");
        AstType *at = make_type(p, TYPE_ARRAY, loc);
        at->as.unary.inner = first;
        return at;
    }

    if (p_at_kw(p, KW_SELF_UPPER)) {
        p_advance(p);
        if (can_start_generic_args(p)) {
            uint32_t gcnt = 0;
            (void)parse_generic_args(p, &gcnt); /* grammatical, though never meaningful */
        }
        return make_type(p, TYPE_SELF, loc);
    }

    if (p_at_kw(p, KW_ANY_UPPER)) {
        p_advance(p);
        return make_type(p, TYPE_ANY, loc);
    }

    if (p_at(p, TOK_UNDERSCORE)) {
        Token u = p_advance(p);
        AstType *nt = make_type(p, TYPE_NAMED, loc);
        nt->as.named.name = make_ident(p, u);
        return nt;
    }

    if (p_at(p, TOK_BACKTICK_IDENT) ||
        (p_at(p, TOK_IDENT) && !is_reserved_type_keyword(p->tok.kw))) {
        AstType *module = NULL;
        if (p_at_module_selector(p)) { /* `Module::Name` is kept as `Module.Name` */
            module = make_type(p, TYPE_NAMED, loc);
            module->as.named.name = p_take_module_ident(p);
            if (!is_ident_like(p->tok)) p_error(p, "expected type name after module selector");
        }
        Token idt = p_advance(p);
        AstType *nt = make_type(p, TYPE_NAMED, loc);
        nt->as.named.base = module;
        nt->as.named.name = make_ident(p, idt);
        if (module) nt->as.named.name.module = module->as.named.name.name;
        if (p_op_starts_with(p, '<')) {
            nt->as.named.generic_args = parse_generic_args(p, &nt->as.named.generic_arg_count);
        }
        return nt;
    }

    p_error(p, "expected type");
    return make_type(p, TYPE_ERROR, loc);
}

/* `&` in a type joins constraints; `P &Q` starts an inout expression instead. */
static bool p_at_composition_op(const Parser *p) {
    return p_at_op(p, "&") && op_fixity(p, p->tok) != FIXITY_PREFIX;
}

/* A type without a function arrow. */
static AstType *parse_composition_type(Parser *p) {
    SrcLoc loc = tok_loc(p, p->tok);
    const bool in_parens = p_at(p, TOK_LPAREN);
    AstType *t = parse_single_type(p);

    /* Protocol composition: P & Q & R (allowed across newlines) */
    if (p_at_composition_op(p)) {
        TypeVec comp = {0};
        /* `@A inout P & Q`: the attributes and specifiers belong to the composition */
        AstType *prefix = t->kind == TYPE_ATTRIBUTED && !in_parens ? t : NULL;
        if (prefix) t = prefix->as.attributed.inner;
        TypeVec_push(p->arena, &comp, t);
        while (p_at_composition_op(p)) {
            p_advance(p);
            if (p_at(p, TOK_ATTR) || p_at_type_specifier(p)) {
                p_error(p, "'any', specifiers and attributes should appear at the beginning of a composition");
            }
            TypeVec_push(p->arena, &comp, parse_single_type(p));
        }
        AstType *ct = make_type(p, TYPE_COMPOSITION, prefix ? t->loc : loc);
        ct->as.comp.types = comp.data;
        ct->as.comp.type_count = comp.len;
        t = ct;
        if (prefix) {
            prefix->as.attributed.inner = ct;
            t = prefix;
        }
    }
    return t;
}

static AstType *parse_type(Parser *p) {
    if (!enter_depth(p)) return make_type(p, TYPE_ERROR, tok_loc(p, p->tok));
    SrcLoc loc = tok_loc(p, p->tok);

    AstType *t = parse_composition_type(p);

    /* Function type arrow: (...) async throws(E) -> ReturnType */
    if (at_function_arrow(p)) {
        const AstType *input = t;
        while (input->kind == TYPE_ATTRIBUTED) input = input->as.attributed.inner;
        if (input->kind != TYPE_TUPLE && input->kind != TYPE_ERROR) {
            p_error(p, "single argument function types require parentheses");
        }
        Effects fx = parse_effects(p, false);
        p_advance(p); /* '->' */
        if (p_at_kw(p, KW_REPEAT) || p_at_kw(p, KW_AWAIT) || p_at_kw(p, KW_ASYNC)) {
            p_error(p, "expected type for function result");
        }
        AstType *ret = parse_type(p);
        /* `@A inout (P) -> R`: the attributes and specifiers belong to the function type */
        AstType *prefix = t->kind == TYPE_ATTRIBUTED && t->as.attributed.inner->kind == TYPE_TUPLE ? t : NULL;
        if (prefix) t = prefix->as.attributed.inner;
        AstType *ft = make_type(p, TYPE_FUNC, prefix ? t->loc : loc);
        TypeVec params = {0};
        if (t->kind == TYPE_TUPLE) {
            for (uint32_t i = 0; i < t->as.tuple.elem_count; i++) {
                TypeVec_push(p->arena, &params, t->as.tuple.elems[i].type);
                if (t->as.tuple.elems[i].label.len == 0) continue;
                if (!ft->as.func.labels) {
                    ft->as.func.labels = ARENA_ALLOC_N(p->arena, StrView, t->as.tuple.elem_count);
                    memset(ft->as.func.labels, 0, t->as.tuple.elem_count * sizeof(StrView));
                }
                ft->as.func.labels[i] = t->as.tuple.elems[i].label;
            }
        } else {
            TypeVec_push(p->arena, &params, t);
        }
        ft->as.func.params = params.data;
        ft->as.func.param_count = params.len;
        ft->as.func.is_async = fx.is_async;
        ft->as.func.is_throws = fx.is_throws || fx.is_rethrows;
        ft->as.func.throws_type = fx.throws_type;
        ft->as.func.ret_type = ret;
        t = ft;
        if (prefix) {
            prefix->as.attributed.inner = ft;
            t = prefix;
        }
    }

    leave_depth(p);
    return t;
}

/* ---- Patterns ---- */

static AstPattern *make_pat(Parser *p, AstPatternKind kind, SrcLoc loc) {
    AstPattern *pat = ARENA_ALLOC(p->arena, AstPattern);
    pat->kind = kind;
    pat->loc = loc;
    return pat;
}

/* After what could be a pattern: does a member access or an operator make it an expression? */
static bool pattern_goes_on_as_expr(Parser *p) {
    if (p_at_op(p, ".") || p_at_op(p, "?.")) return true;
    if (p_at(p, TOK_HASH_IF)) return (p->tok.flags & TOK_FLAG_AT_BOL) && probe_hash_if_modifier_chain(p);
    if (p->tok.kind != TOK_OP || p_at_op(p, "=") || p_at_op(p, "->")) return false;
    OpFixity fixity = op_fixity(p, p->tok);
    if (p_op_starts_with(p, '?')) return fixity == FIXITY_INFIX && (p_at_op(p, "?") || p_at_op(p, "??"));
    return fixity != FIXITY_PREFIX;
}

/* `case (1 << 63) - 1:` starts like a tuple pattern but is an expression. */
static bool probe_paren_expr_pattern(Parser *p) {
    ParserState saved = p_save(p);
    p->silent_speculative = true;
    p_advance(p);
    bool is_expr = false;
    if (p->tok.kind == TOK_OP && !p_at_op(p, ".")) { /* an operator by itself: `(+)` */
        p_advance(p);
        is_expr = p_at(p, TOK_RPAREN);
    }
    p_restore(p, saved);
    p->silent_speculative = true;
    (void)consume_balanced_parens_raw(p);
    is_expr = is_expr || pattern_goes_on_as_expr(p);
    p_restore(p, saved);
    return is_expr;
}

/* Does the parenthesized payload hold patterns (`let x`, `label: var y`, `_`, `is T`) rather than only
   expressions? Closures inside it are skipped: their statements are not patterns. */
static bool probe_payload_pattern(Parser *p) {
    ParserState saved = p_save(p);
    p->silent_speculative = true;
    p_advance(p);
    bool yes = false;
    if (p_at(p, TOK_UNDERSCORE)) { /* not the first label of `foo(_:)` */
        ParserState underscore = p_save(p);
        p_advance(p);
        yes = !p_at(p, TOK_COLON);
        p_restore(p, underscore);
    }
    bool at_element = true; /* right after `(`, `,` or a label's `:` */
    bool after_dot = false;
    for (int depth = 1, braces = 0; depth > 0 && !yes && !p_at(p, TOK_EOF); p_advance(p)) {
        if (depth + braces > PARSER_MAX_DEPTH) p_too_deep(p);
        if (p_at(p, TOK_LPAREN)) depth++;
        else if (p_at(p, TOK_RPAREN)) depth--;
        else if (p_at(p, TOK_LBRACE)) braces++;
        else if (p_at(p, TOK_RBRACE)) braces--;
        else if (braces == 0 && !after_dot) {
            yes = p_at_kw(p, KW_LET) || p_at_kw(p, KW_VAR) || p_at_kw(p, KW_INOUT) ||
                  (at_element && p_at_kw(p, KW_IS));
        }
        after_dot = p_at_op(p, ".") || p_at_op(p, "?.");
        at_element = p_at(p, TOK_LPAREN) || p_at(p, TOK_COMMA) || p_at(p, TOK_COLON);
    }
    p_restore(p, saved);
    return yes;
}

/* `.name` starts an enum case pattern unless it goes on as an expression: `.min + 1`, `.min...`, `.a.b`, `.a[1]`. */
static bool probe_dot_expr_pattern(Parser *p) {
    ParserState saved = p_save(p);
    p->silent_speculative = true;
    bool holds_patterns = false, is_path = false;
    p_advance(p);
    while (is_ident_like(p->tok)) {
        if (p_at_module_selector(p)) (void)p_take_module_selector(p);
        p_advance(p);
        if (!p_at_op(p, ".")) break;
        is_path = true;
        p_advance(p);
    }
    if (p_at(p, TOK_LPAREN) && !(p->tok.flags & TOK_FLAG_AT_BOL)) {
        holds_patterns = probe_payload_pattern(p);
        (void)consume_balanced_parens_raw(p);
    }
    bool same_line = !(p->tok.flags & TOK_FLAG_AT_BOL);
    bool goes_on = pattern_goes_on_as_expr(p) || (same_line && p_at(p, TOK_LBRACKET)) ||
                   (p->allow_trailing_closure && p_at(p, TOK_LBRACE));
    if (!goes_on && p_op_starts_with(p, '?') && !(p->tok.flags & TOK_FLAG_SPACE_LEFT)) {
        /* `.a?` is an optional pattern, but a chain when a member follows on the next line */
        while (p_op_starts_with(p, '?') && !p_at_op(p, "?.")) p_consume_op_char(p, '?');
        goes_on = (p_at_op(p, ".") || p_at_op(p, "?.") || p_at(p, TOK_HASH_IF)) && pattern_goes_on_as_expr(p);
    }
    p_restore(p, saved);
    return !holds_patterns && (is_path || goes_on);
}

/* `(a, label: let b)`: a tuple pattern, or the payload of an enum case. */
static AstPattern *parse_tuple_pattern(Parser *p, bool in_binding) {
    SrcLoc loc = tok_loc(p, p->tok);
    p_advance(p);
    bool old_tc = p->allow_trailing_closure;
    p->allow_trailing_closure = true;
    TuplePatVec elems = {0};
    while (!p_at(p, TOK_RPAREN) && !p_at(p, TOK_EOF)) {
        AstTuplePatElem e;
        memset(&e, 0, sizeof(e));
        if (is_label_like(p->tok) && !p_at_module_selector(p)) {
            ParserState saved = p_save(p);
            Token lbl = p_advance(p);
            if (p_at(p, TOK_COLON)) {
                p_advance(p);
                e.label = label_text(p, lbl);
            } else {
                p_restore(p, saved);
            }
        }
        e.pat = parse_pattern(p, in_binding);
        TuplePatVec_push(p->arena, &elems, e);
        if (p_at(p, TOK_COMMA)) { p_advance(p); continue; }
        break;
    }
    p->allow_trailing_closure = old_tc;
    p_expect(p, TOK_RPAREN, "expected ')' in tuple pattern");
    AstPattern *pat = make_pat(p, PAT_TUPLE, loc);
    pat->as.tuple.elems = elems.data;
    pat->as.tuple.elem_count = elems.len;
    return pat;
}

static AstPattern *parse_pattern(Parser *p, bool in_binding) {
    if (!enter_depth(p)) return make_pat(p, PAT_ERROR, tok_loc(p, p->tok));
    SrcLoc loc = tok_loc(p, p->tok);
    AstPattern *pat = NULL;

    if (p_at_kw(p, KW_LET) || p_at_kw(p, KW_VAR) || p_at_kw(p, KW_INOUT)) {
        bool is_var = p_at_kw(p, KW_VAR);
        bool is_inout = p_at_kw(p, KW_INOUT);
        if (p->in_let_pattern) p_error(p, "'let'/'var' cannot appear nested inside another 'let' or 'var' pattern");
        p_advance(p);
        pat = make_pat(p, PAT_VALUE_BINDING, loc);
        pat->as.binding.is_var = is_var;
        pat->as.binding.is_inout = is_inout;
        bool old_lp = p->in_let_pattern;
        p->in_let_pattern = true;
        pat->as.binding.inner = parse_pattern(p, false);
        p->in_let_pattern = old_lp;
        leave_depth(p);
        return pat;
    }

    if (p_at_kw(p, KW_IS) && !in_binding) {
        p_advance(p);
        pat = make_pat(p, PAT_IS, loc);
        pat->as.is_pat.type = parse_type(p);
        leave_depth(p);
        return pat;
    }

    if (p_at(p, TOK_UNDERSCORE)) {
        p_advance(p);
        pat = make_pat(p, PAT_WILDCARD, loc);
    } else if (p_at(p, TOK_LPAREN) && (in_binding || !probe_paren_expr_pattern(p))) {
        pat = parse_tuple_pattern(p, in_binding);
    } else if (p_at_op(p, ".") && !probe_dot_expr_pattern(p)) {
        if (in_binding) p_error(p, "expected pattern");
        AstIdent name = {0};
        do { /* `.a`, or `.b.a(let x)` where `b` is a static member */
            p_advance(p);
            StrView from = p_take_module_name(p);
            name = parse_ident_any(p, true);
            name.module = from;
        } while (p_at_op(p, "."));
        pat = make_pat(p, PAT_ENUM_CASE, loc);
        pat->as.enum_case.case_name = name;
        if (p_at(p, TOK_LPAREN) && !(p->tok.flags & TOK_FLAG_AT_BOL)) {
            pat->as.enum_case.sub_pat = parse_tuple_pattern(p, false);
        }
    } else if (!in_binding) {
        /* Enum case pattern with sub-pattern: `Foo.bar(let x)` / `Err.case(label: var y)` */
        if (is_ident_like(p->tok)) {
            ParserState pat_save = p_save(p);
            StrView from = sv_empty();
            AstType *enum_type = NULL; /* the `A.B` of `A.B.name(...)` */
            if (p_at_module_selector(p)) {
                enum_type = make_type(p, TYPE_NAMED, loc);
                enum_type->as.named.name = p_take_module_ident(p);
                from = enum_type->as.named.name.name;
            }
            AstIdent last_name = make_ident(p, p_advance(p));
            last_name.module = from;
            for (;;) {
                AstType *named = make_type(p, TYPE_NAMED, last_name.loc);
                named->as.named.base = enum_type;
                named->as.named.name = last_name;
                if (p_op_starts_with(p, '<') && probe_generic_spec(p)) {
                    named->as.named.generic_args = parse_generic_args(p, &named->as.named.generic_arg_count);
                }
                if (!p_at_op(p, ".")) break;
                p_advance(p);
                from = p_take_module_name(p);
                if (!is_ident_like(p->tok) && !p_at_kw(p, KW_INIT)) break;
                enum_type = named;
                last_name = make_ident(p, p_advance(p));
                last_name.module = from;
            }
            if (p_at(p, TOK_LPAREN) && !(p->tok.flags & TOK_FLAG_AT_BOL)) {
                if (p->in_let_pattern || probe_payload_pattern(p)) {
                    pat = make_pat(p, PAT_ENUM_CASE, loc);
                    pat->as.enum_case.type = enum_type;
                    pat->as.enum_case.case_name = last_name;
                    pat->as.enum_case.sub_pat = parse_tuple_pattern(p, false);
                }
            }
            if (!pat) p_restore(p, pat_save);
        }
        if (!pat) { /* any other expression */
            pat = make_pat(p, PAT_EXPR, loc);
            pat->as.expr_pat.expr = parse_operators(p, parse_prefix_expr(p), (FoldBound){ GROUP_NONE, false, true });
        }
    } else if (is_ident_like(p->tok) || ((p->is_interface || p->is_expansion) && p_at(p, TOK_DOLLAR_IDENT))) {
        if (p_at_reserved(p) && !p_at_kw(p, KW_SELF)) {
            p_error(p, "keyword cannot be used as an identifier here");
        } else if (!p->is_interface && is_dollar_name(p, p->tok)) {
            p_error(p, "cannot declare entity with a '$'-prefixed name");
        }
        AstIdent id = make_ident(p, p_advance(p));
        pat = make_pat(p, PAT_IDENT, loc);
        pat->as.ident = id;
    } else {
        p_error(p, "expected pattern");
        pat = make_pat(p, PAT_ERROR, loc);
    }

    /* Optional pattern suffix `p?`, `p??` */
    while (p_op_starts_with(p, '?') && !(p->tok.flags & TOK_FLAG_SPACE_LEFT) && !p_at_op(p, "?.")) {
        p_consume_op_char(p, '?');
        AstPattern *opt = make_pat(p, PAT_OPTIONAL, loc);
        opt->as.optional.inner = pat;
        pat = opt;
    }

    /* `pat as Type` inside switch/catch/if-case */
    if (!in_binding && p_at_kw(p, KW_AS)) {
        p_advance(p);
        AstPattern *asp = make_pat(p, PAT_IS, loc);
        asp->as.is_pat.sub = pat;
        asp->as.is_pat.type = parse_type(p);
        pat = asp;
    }

    leave_depth(p);
    return pat;
}

/* `let x? = y`, `let self = y`: fine in an `if let`, but a plain declaration or loop
   variable must always match and must introduce a new name. */
static void check_irrefutable_pattern(Parser *p, const AstPattern *pat) {
    switch (pat->kind) {
        case PAT_IDENT:
            if (!pat->as.ident.backticked && sv_eq_cstr(pat->as.ident.name, "self")) {
                p_error(p, "keyword 'self' cannot be used as an identifier here");
            }
            break;
        case PAT_TUPLE:
            for (uint32_t i = 0; i < pat->as.tuple.elem_count; i++) {
                check_irrefutable_pattern(p, pat->as.tuple.elems[i].pat);
            }
            break;
        case PAT_VALUE_BINDING:
            if (!pat->as.binding.is_var && !pat->as.binding.is_inout) {
                p_error(p, "'let' pattern cannot appear nested in an already immutable context");
            }
            break;
        case PAT_OPTIONAL:
            p_error(p, "expected a pattern that always matches");
            break;
        default:
            break;
    }
}

/* ---- Expressions ---- */

static AstExpr *make_expr(Parser *p, AstExprKind kind, SrcLoc loc) {
    AstExpr *e = ARENA_ALLOC(p->arena, AstExpr);
    e->kind = kind;
    e->loc = loc;
    return e;
}

static bool tok_can_be_arg_label(Token t) {
    return (t.kind == TOK_IDENT && t.kw != KW_INOUT) || t.kind == TOK_BACKTICK_IDENT || t.kind == TOK_UNDERSCORE;
}

/* Argument labels are names, keywords other than `inout`, or `$name`; never `$0`. */
static bool p_at_arg_label(const Parser *p) {
    if (p_at(p, TOK_DOLLAR_IDENT)) return !is_anon_closure_arg(p, p->tok);
    return tok_can_be_arg_label(p->tok);
}

/* What may follow a `.`: any word, keywords included, or `$name`; never `$0`. */
static bool p_at_member_name(const Parser *p) {
    return is_label_like(p->tok) || (p_at(p, TOK_DOLLAR_IDENT) && !is_anon_closure_arg(p, p->tok));
}

/* A bare operator passed as a value: `sorted(by: >)`, `reduce(0, +)`, `arr[...]`. */
static AstExpr *parse_operator_arg(Parser *p, TokKind close_tok) {
    if (p->tok.kind != TOK_OP || p_at_op(p, ".") || p_at_op(p, "->") || p_at_op(p, "=") || p_at_op(p, "?") ||
        op_fixity(p, p->tok) == FIXITY_PREFIX) return NULL;
    ParserState saved = p_save(p);
    Token op = p_advance(p);
    if (!p_at(p, close_tok) && !p_at(p, TOK_COMMA)) {
        p_restore(p, saved);
        return NULL;
    }
    AstExpr *e = make_expr(p, EXPR_IDENT, tok_loc(p, op));
    e->as.ident.name = p_text(p, op);
    e->as.ident.loc = tok_loc(p, op);
    return e;
}

static AstCallArg *parse_arg_list(Parser *p, uint32_t *out_count, TokKind close_tok) {
    CallArgVec args = {0};
    if (!enter_depth(p)) { *out_count = 0; return NULL; }
    bool old_vi = p->in_var_init;
    p->in_var_init = false;
    while (!p_at(p, close_tok) && !p_at(p, TOK_EOF) && !p_should_abort(p)) {
        uint32_t before = p->tok.start;
        if (p_at(p, TOK_HASH_IF)) {
            /* #if cannot wrap individual arguments; parse it anyway to recover */
            p_error(p, "expected expression in argument list");
            uint32_t cc = 0;
            AstIfConfigClause *clauses = parse_if_config_clauses(p, &cc, IF_CONFIG_DECLS);
            (void)clauses; (void)cc;
            if (p_at(p, TOK_COMMA)) p_advance(p);
            if (p->tok.start == before && !p_at(p, TOK_EOF)) p_advance(p);
            continue;
        }
        AstCallArg arg;
        memset(&arg, 0, sizeof(arg));
        arg.loc = tok_loc(p, p->tok);
        if (p_at_arg_label(p) && !p_at_module_selector(p)) {
            ParserState saved = p_save(p);
            Token lbl = p_advance(p);
            if (p_at(p, TOK_COLON)) {
                p_advance(p);
                arg.label = label_text(p, lbl);
            } else {
                p_restore(p, saved);
            }
        }
        bool old_tc = p->allow_trailing_closure;
        p->allow_trailing_closure = true;
        arg.value = parse_operator_arg(p, close_tok);
        if (!arg.value) arg.value = parse_expr(p);
        p->allow_trailing_closure = old_tc;
        CallArgVec_push(p->arena, &args, arg);
        if (p_at(p, TOK_COMMA)) {
            p_advance(p);
            continue;
        }
        break;
    }
    p->in_var_init = old_vi;
    p_expect(p, close_tok, close_tok == TOK_RPAREN ? "expected ')'" : "expected ']'");
    leave_depth(p);
    *out_count = args.len;
    return args.data;
}

/* Compound function name `menu(in:)`, `init(_:string:)`: labels only, kept as arguments without values. */
static AstCallArg *parse_compound_name_labels(Parser *p, uint32_t *out_count) {
    CallArgVec args = {0};
    ParserState saved = p_save(p);
    while (p_at_arg_label(p)) {
        AstCallArg arg;
        memset(&arg, 0, sizeof(arg));
        arg.loc = tok_loc(p, p->tok);
        arg.label = label_text(p, p_advance(p));
        if (!p_at(p, TOK_COLON)) break;
        p_advance(p);
        CallArgVec_push(p->arena, &args, arg);
        if (p_at(p, TOK_RPAREN)) {
            p_advance(p);
            *out_count = args.len;
            return args.data;
        }
    }
    p_restore(p, saved);
    return NULL;
}

/* The caller has checked that a trailing closure starts here (p_at_trailing_closure). */
static AstTrailingClosure *parse_trailing_closures(Parser *p, uint32_t *out_count) {
    TrailerVec tv = {0};
    /* First unlabeled trailing closure */
    AstTrailingClosure first;
    first.label = sv_empty();
    first.closure = parse_closure_expr(p);
    TrailerVec_push(p->arena, &tv, first);

    /* Additional labeled trailing closures: `label: { ... }`; `default:` is always a switch label */
    while (p_at_arg_label(p) && !p_at_kw(p, KW_DEFAULT)) {
        ParserState saved = p_save(p);
        Token lbl = p_advance(p);
        if (p_at(p, TOK_COLON)) {
            p_advance(p);
            if (p_at(p, TOK_LBRACE)) {
                AstTrailingClosure tc;
                tc.label = label_text(p, lbl);
                tc.closure = parse_closure_expr(p);
                TrailerVec_push(p->arena, &tv, tc);
                continue;
            }
        }
        p_restore(p, saved);
        break;
    }
    *out_count = tv.len;
    return tv.data;
}

/* Specifiers that older code writes before a parameter name: `isolated x: T`. */
static bool is_param_specifier_word(const Parser *p, Token t) {
    StrView s = p_text(p, t);
    return t.kind == TOK_IDENT &&
           (t.kw == KW_ISOLATED || t.kw == KW_SENDING || t.kw == KW_BORROWING || t.kw == KW_CONSUMING ||
            is_under_decl_modifier(s) || sv_eq_cstr(s, "_const"));
}

/* A closure parameter is a name, or `$name` to receive a projected value; never `$0`. Without parentheses
   it cannot be a keyword: `{ a, open in`, but not `{ self in`. */
static bool p_at_bare_closure_param(const Parser *p) {
    return p_at_arg_label(p) && !p_at_reserved(p);
}

static bool probe_closure_header(Parser *p) {
    if (!p_at(p, TOK_LBRACE)) return false;
    ParserState saved = p_save(p);
    p->silent_speculative = true;
    p_advance(p); /* '{' */

    /* Optional attrs before capture list (e.g. `{ @MainActor [weak self] in`) */
    (void)parse_attrs(p);

    /* Optional capture list `[...]` */
    if (p_at(p, TOK_LBRACKET)) (void)p_skip_balanced(p, TOK_LBRACKET, TOK_RBRACKET);

    /* Parenthesized params `(a, b)` */
    bool has_params = true;
    if (p_at(p, TOK_LPAREN)) {
        (void)p_skip_balanced(p, TOK_LPAREN, TOK_RPAREN);
    } else if (p_at_bare_closure_param(p)) {
        /* Unparenthesized param list: `x, y in` */
        p_advance(p);
        while (p_at(p, TOK_COMMA)) {
            p_advance(p);
            if (p_at_bare_closure_param(p)) p_advance(p);
            else { p_restore(p, saved); return false; }
        }
    } else {
        has_params = false;
    }

    /* Effects and a result type only follow parameters. */
    if (has_params) (void)parse_effects(p, false);
    /* After an arrow only `in` can follow the result type: `{ a -> b }` is a header missing its `in`. */
    bool is_hdr = p_at_kw(p, KW_IN) || (has_params && p_at_op(p, "->"));
    p_restore(p, saved);
    return is_hdr;
}

/* `weak`, `unowned`, `unowned(safe)` or `unowned(unsafe)` before a captured name. */
static uint64_t parse_capture_specifier(Parser *p) {
    if (p_advance(p).kw == KW_WEAK) return MOD_WEAK;
    if (!p_at(p, TOK_LPAREN)) return MOD_UNOWNED;
    p_advance(p);
    uint64_t mods = p_at_kw(p, KW_UNSAFE) ? MOD_UNOWNED_UNSAFE : MOD_UNOWNED_SAFE;
    if (p_at_kw(p, KW_UNSAFE) || p_at_word(p, "safe")) p_advance(p);
    else p_error(p, "expected 'safe' or 'unsafe'");
    p_expect(p, TOK_RPAREN, "expected ')' after specifier for 'unowned'");
    return mods;
}

static AstExpr *parse_closure_expr(Parser *p) {
    if (!enter_depth(p)) return make_expr(p, EXPR_ERROR, tok_loc(p, p->tok));
    SrcLoc loc = tok_loc(p, p->tok);
    AstExpr *e = make_expr(p, EXPR_CLOSURE, loc);

    bool has_header = probe_closure_header(p);
    bool has_param_clause = false; /* explicit parameters, including an empty `()` */
    p_expect(p, TOK_LBRACE, "expected '{' for closure");
    uint32_t header_start = p->tok.start;

    if (has_header) {
        /* Optional attrs before capture list (e.g. `@MainActor [weak self] in`) */
        e->as.closure.attrs = parse_attrs(p);

        /* Capture list */
        if (p_at(p, TOK_LBRACKET)) {
            CaptureVec caps = {0};
            p_advance(p);
            while (!p_at(p, TOK_RBRACKET) && !p_at(p, TOK_EOF)) {
                AstCaptureItem ci;
                memset(&ci, 0, sizeof(ci));
                if (p_at_kw(p, KW_WEAK) || p_at_kw(p, KW_UNOWNED)) { /* others, like `prefix`, are names here */
                    ci.mods = parse_capture_specifier(p);
                }
                if ((p_at_arg_label(p) && !p_at_reserved(p) && !p_at(p, TOK_UNDERSCORE)) || p_at_kw(p, KW_SELF)) {
                    ci.name = make_ident(p, p_advance(p));
                    if (is_dollar_name(p, p->prev) && p_at_op(p, "=")) {
                        p_error(p, "cannot declare entity with a '$'-prefixed name");
                    }
                } else {
                    p_error(p, "expected a name in closure capture list");
                }
                if (p_at_op(p, "=")) {
                    p_advance(p);
                    ci.init = parse_expr(p);
                } else if (!p_at(p, TOK_COMMA) && !p_at(p, TOK_RBRACKET)) {
                    p_error(p, "fields may only be captured by assigning to a specific name");
                    ci.init = parse_expr(p);
                }
                CaptureVec_push(p->arena, &caps, ci);
                if (p_at(p, TOK_COMMA)) { p_advance(p); continue; }
                break;
            }
            p_expect(p, TOK_RBRACKET, "expected ']' to close capture list");
            e->as.closure.captures = caps.data;
            e->as.closure.capture_count = caps.len;
        }

        ClosureParamVec params = {0};
        const SrcLoc params_at = tok_loc(p, p->tok);
        if (p_at(p, TOK_LPAREN)) {
            has_param_clause = true;
            p_advance(p);
            while (!p_at(p, TOK_RPAREN) && !p_at(p, TOK_EOF)) {
                AstClosureParam cp;
                memset(&cp, 0, sizeof(cp));
                Token word = {0}; /* the specifier of `isolated _ x: T` */
                bool has_word = false;
                cp.attrs = parse_attrs(p);
                if (p_at_arg_label(p)) {
                    Token first = p_advance(p);
                    /* `(sending x)`, `(isolated _ x: T)`: a specifier before the name; `sending` alone is a name */
                    bool is_specifier = first.kw == KW_ISOLATED || first.kw == KW_SENDING ||
                                        sv_eq_cstr(p_text(p, first), "_const");
                    if (is_specifier && p_at(p, TOK_UNDERSCORE)) {
                        ParserState saved = p_save(p);
                        Token label = p_advance(p);
                        if (p_at_arg_label(p)) {
                            word = first;
                            has_word = true;
                            first = label;
                        } else {
                            p_restore(p, saved);
                        }
                    }
                    cp.first_name = make_ident(p, first);
                    if (p_at_arg_label(p)) {
                        if (is_dollar_name(p, p->tok)) p_error(p, "cannot declare entity with a '$'-prefixed name");
                        cp.second_name = make_ident(p, p_advance(p));
                        if (first.kind != TOK_UNDERSCORE && !(is_specifier && !p_at(p, TOK_COLON))) {
                            p_error(p, "closure cannot have keyword arguments");
                        }
                    }
                } else if (p_at(p, TOK_LBRACKET) || p_at(p, TOK_LPAREN)) { /* a type without a name: `([Int]) in` */
                    cp.type = parse_type(p);
                    const AstTypeKind kind = without_attributes(cp.type)->kind;
                    if ((kind != TYPE_ARRAY && kind != TYPE_DICT && kind != TYPE_FUNC) || p_at(p, TOK_COLON)) {
                        p_error(p, "unnamed parameters must be written with the empty name '_'");
                    }
                } else {
                    p_error(p, "expected parameter name followed by ':'");
                }
                if (p_at(p, TOK_COLON)) {
                    p_advance(p);
                    cp.type = parse_type(p);
                    if (has_word) cp.type = with_specifier(p, word, cp.type->loc, cp.type);
                    if (p_at_op(p, "...")) { cp.is_variadic = true; p_advance(p); }
                } else if (has_word) {
                    p_error(p, "expected ':' and the type of the parameter");
                }
                ClosureParamVec_push(p->arena, &params, cp);
                if (p_at(p, TOK_COMMA)) { p_advance(p); continue; }
                break;
            }
            p_expect(p, TOK_RPAREN, "expected ')' in closure parameter list");
        } else {
            while (p_at_bare_closure_param(p)) {
                AstClosureParam cp;
                memset(&cp, 0, sizeof(cp));
                cp.first_name = make_ident(p, p_advance(p));
                ClosureParamVec_push(p->arena, &params, cp);
                if (p_at(p, TOK_COMMA)) { p_advance(p); continue; }
                break;
            }
        }
        if (params.len > 0) has_param_clause = true;
        e->as.closure.params = params.data;
        e->as.closure.param_count = params.len;
        if (has_param_clause) e->as.closure.params_at = params_at;

        Effects fx = parse_effects(p, false);
        e->as.closure.is_async = fx.is_async;
        e->as.closure.throws_type = fx.throws_type;
        e->as.closure.is_throws = fx.is_throws || fx.is_rethrows;
        if (p_at_op(p, "->")) {
            p_advance(p);
            e->as.closure.ret_type = parse_type(p);
        }
        if (p->tok.start == header_start) p_error(p, "expected expression"); /* `{ in ... }` */
        if (p_at_kw(p, KW_IN)) p_advance(p);
        else p_error(p, "expected 'in' after closure signature");
    }

    StmtVec body = {0};
    bool old_tc = p->allow_trailing_closure;
    bool old_sw = p->in_switch_case;
    bool old_vi = p->in_var_init;
    bool old_lp = p->in_let_pattern;
    bool old_cp = p->closure_has_params;
    DeclCtx old_ctx = p->ctx;
    p->allow_trailing_closure = true;
    p->in_switch_case = false;
    p->in_var_init = false;
    p->in_let_pattern = false;
    p->closure_has_params = has_param_clause;
    p->ctx = CTX_LOCAL;
    while (!p_at(p, TOK_RBRACE) && !p_at(p, TOK_EOF) && !p_should_abort(p)) {
        p_reject_stray_semis(p);
        if (p_at(p, TOK_RBRACE) || p_at(p, TOK_EOF)) break;
        uint32_t before = p->tok.start;
        AstStmt *s = parse_stmt(p);
        StmtVec_push(p->arena, &body, s);
        if (p->tok.start == before && !p_at(p, TOK_EOF)) p_advance(p);
        p_end_of_item(p, MSG_CONSECUTIVE_STMTS);
    }
    p->in_let_pattern = old_lp;
    p->closure_has_params = old_cp;
    p->ctx = old_ctx;
    p->allow_trailing_closure = old_tc;
    p->in_switch_case = old_sw;
    p->in_var_init = old_vi;
    if (p_at(p, TOK_RBRACE)) e->as.closure.body_end = tok_loc(p, p->tok);
    p_expect(p, TOK_RBRACE, "expected '}' to close closure");
    e->as.closure.body = body.data;
    e->as.closure.body_count = body.len;

    leave_depth(p);
    return e;
}

/* Does the current token start a declaration or a statement that is not also an expression? */
static bool p_at_next_item(Parser *p) {
    if (p->tok.kind == TOK_IDENT) {
        switch (p->tok.kw) {
            case KW_IF: case KW_FOR: case KW_WHILE: case KW_GUARD: case KW_SWITCH: case KW_DO: case KW_REPEAT:
            case KW_RETURN: case KW_THROW: case KW_BREAK: case KW_CONTINUE: case KW_FALLTHROUGH: case KW_DEFER:
            case KW_DEFAULT:
                return true;
            case KW_ASYNC: { /* `async let` */
                ParserState saved = p_save(p);
                p_advance(p);
                bool yes = is_decl_start(p);
                p_restore(p, saved);
                return yes;
            }
            default:
                break;
        }
    }
    if (p_at(p, TOK_ATTR)) return true; /* of a declaration or `@unknown default`; no need to look further */
    return is_decl_start(p) || (p_at(p, TOK_HASH_IDENT) && is_line_directive(p_text(p, p->tok)));
}

static bool scan_generic_spec(Parser *p) {
    ParserState saved = p_save(p);
    p->silent_speculative = true;
    p_consume_op_char(p, '<');
    uint32_t count = 0;
    while (!p_at(p, TOK_EOF) && !p_op_starts_with(p, '>')) {
        uint32_t before = p->tok.start;
        if (p_at(p, TOK_INT)) {
            p_advance(p);
        } else if (p_at_op(p, "-") && !(p->tok.flags & TOK_FLAG_SPACE_RIGHT)) {
            ParserState ms = p_save(p);
            p_advance(p);
            if (p_at(p, TOK_INT)) {
                p_advance(p);
            } else {
                p_restore(p, ms);
                (void)parse_type(p);
            }
        } else {
            (void)parse_type(p);
        }
        if (p->error_count > saved.error_count || p->tok.start == before) {
            p_restore(p, saved);
            return false;
        }
        count++;
        if (p_at(p, TOK_COMMA)) { p_advance(p); continue; }
        break;
    }
    if (!p_op_starts_with(p, '>')) {
        p_restore(p, saved);
        return false;
    }
    p_consume_op_char(p, '>');
    /* Empty generic arg list `G< >()` is valid for parameter-pack types when followed by `(` or `.` */
    if (count == 0 && !p_at(p, TOK_LPAREN) && !p_at_op(p, ".")) {
        p_restore(p, saved);
        return false;
    }
    /* The token after `>` decides, whatever the spacing: `(a < b, c > (d))` holds one call of `a<b, c>`. */
    bool ok = false;
    switch (p->tok.kind) {
        case TOK_LPAREN: case TOK_LBRACKET:
            ok = !(p->tok.flags & TOK_FLAG_AT_BOL);
            break;
        case TOK_LBRACE: case TOK_RPAREN: case TOK_RBRACKET: case TOK_RBRACE: case TOK_COMMA: case TOK_SEMI:
        case TOK_COLON: case TOK_EOF: case TOK_STRING_MID: case TOK_STRING_TAIL:
            ok = true;
            break;
        case TOK_OP:
            ok = p_at_op(p, ".") ||
                 (p_at_op(p, "&") && op_fixity(p, p->tok) == FIXITY_INFIX && (p->tok.flags & TOK_FLAG_SPACE_LEFT)) ||
                 ((p_op_starts_with(p, '?') || p_op_starts_with(p, '!')) && op_left_bound(p, p->tok));
            break;
        default:
            ok = p_at_next_item(p);
            break;
    }
    p_restore(p, saved);
    return ok;
}

static bool probe_generic_spec(Parser *p) {
    /* The operator `<>` is one token. An empty pack needs separate `<` and `>` tokens. */
    if (!p_op_starts_with(p, '<') || p_at_op(p, "<>")) return false;
    /* In `a <b <c <d ...` every `<` tries the whole rest: give back the memory of each try. */
    ArenaBlock *block = p->arena->cur;
    size_t used = block ? block->used : 0, total = p->arena->total_used;
    bool yes = scan_generic_spec(p);
    if (block) {
        for (ArenaBlock *b = block->next; b; b = b->next) b->used = 0;
        block->used = used;
        p->arena->cur = block;
        p->arena->total_used = total;
    }
    return yes;
}

/* ---- String literal contents ---- */

/* A piece of a string that starts at `start` in the source: text_literal.c knows the rules. */
static void check_text(Parser *p, Token t, uint32_t hashes, bool multiline) {
    TextFault fault;
    if (!text_check_piece(p_text(p, t), hashes, multiline, &fault)) p_error_in(p, t, fault.at, fault.message);
}

/* A whole long string, from its first token to its last one. */
static void check_text_layout(Parser *p, Token first, Token last, uint32_t hashes) {
    TextFault fault;
    const StrView whole = sv_make(p->lex.src + first.start, last.start + last.len - first.start);
    if (!text_check_layout(p->arena, whole, hashes, &fault)) p_error_in(p, first, fault.at, fault.message);
}

static uint32_t count_leading_hashes(StrView text) {
    uint32_t n = 0;
    while (n < text.len && text.ptr[n] == '#') n++;
    return n;
}

static AstExpr *parse_string_interp(Parser *p) {
    SrcLoc loc = tok_loc(p, p->tok);
    AstExpr *e = make_expr(p, EXPR_STRING_INTERP, loc);
    ExprVec parts = {0};

    bool multiline = (p->tok.flags & TOK_FLAG_MULTI_STR) != 0;
    uint32_t hashes = count_leading_hashes(p_text(p, p->tok));
    check_text(p, p->tok, hashes, multiline);
    Token head = p_advance(p);
    AstExpr *seg = make_expr(p, EXPR_STRING, tok_loc(p, head));
    seg->as.lit = p_text(p, head);
    ExprVec_push(p->arena, &parts, seg);

    bool old_tc = p->allow_trailing_closure;
    p->allow_trailing_closure = true;
    for (;;) {
        bool is_empty = p_at(p, TOK_STRING_MID) || p_at(p, TOK_STRING_TAIL);
        if (is_empty) { /* `\()` interpolates the empty tuple */
            ExprVec_push(p->arena, &parts, make_expr(p, EXPR_TUPLE, tok_loc(p, p->tok)));
        }
        CallArgVec args = {0};
        while (!is_empty) {
            AstCallArg arg;
            memset(&arg, 0, sizeof(arg));
            arg.loc = tok_loc(p, p->tok);
            if (p_at_arg_label(p) && !p_at_module_selector(p)) {
                ParserState saved = p_save(p);
                Token label = p_advance(p);
                if (p_at(p, TOK_COLON)) {
                    p_advance(p);
                    arg.label = label_text(p, label);
                } else {
                    p_restore(p, saved);
                }
            }
            arg.value = parse_expr(p);
            CallArgVec_push(p->arena, &args, arg);
            if (p_at(p, TOK_COMMA)) {
                p_advance(p);
                if (p_at(p, TOK_STRING_MID) || p_at(p, TOK_STRING_TAIL)) break; /* trailing comma */
                continue;
            }
            break;
        }
        if (args.len == 1 && args.data[0].label.len == 0) {
            ExprVec_push(p->arena, &parts, args.data[0].value);
        } else if (args.len > 0) {
            /* `\(x, privacy: .public)`: the call `appendInterpolation(x, privacy: .public)` it stands for, as one part,
               so that no later stage takes the further arguments for text or values of their own */
            AstExpr *call = make_expr(p, EXPR_CALL, args.data[0].loc);
            call->as.call.callee = make_expr(p, EXPR_IDENT, call->loc);
            call->as.call.callee->as.ident.name = sv_from_cstr("appendInterpolation");
            call->as.call.callee->as.ident.loc = call->loc;
            call->as.call.args = args.data;
            call->as.call.arg_count = args.len;
            ExprVec_push(p->arena, &parts, call);
        }

        if (p_at(p, TOK_STRING_MID) || p_at(p, TOK_STRING_TAIL)) {
            /* p_check_interp_newline covers everything but the last piece */
            if (!multiline && p_at(p, TOK_STRING_TAIL) && (p->tok.flags & TOK_FLAG_AT_BOL)) {
                p_error(p, "unterminated string literal");
            }
            check_text(p, p->tok, hashes, multiline);
        }
        if (p_at(p, TOK_STRING_MID)) {
            Token mid = p_advance(p);
            AstExpr *ms = make_expr(p, EXPR_STRING, tok_loc(p, mid));
            ms->as.lit = p_text(p, mid);
            ExprVec_push(p->arena, &parts, ms);
            continue;
        }
        if (p_at(p, TOK_STRING_TAIL)) {
            if (multiline) {
                check_text_layout(p, head, p->tok, hashes);
            }
            Token tail = p_advance(p);
            AstExpr *ts = make_expr(p, EXPR_STRING, tok_loc(p, tail));
            ts->as.lit = p_text(p, tail);
            ExprVec_push(p->arena, &parts, ts);
            break;
        }
        p_error(p, "unterminated string interpolation");
        break;
    }
    p->allow_trailing_closure = old_tc;
    e->as.interp.parts = parts.data;
    e->as.interp.part_count = parts.len;
    return e;
}

/* Is `{` the start of a trailing closure? In a condition (`if xs.contains { $0 > 1 } { ... }`) it is only
   one if what follows the closing brace shows that the condition goes on. */
static bool p_at_trailing_closure(Parser *p) {
    if (!p_at(p, TOK_LBRACE)) return false;
    if (p->allow_trailing_closure) return true;
    if (p->in_if_config_cond || p->silent_speculative) return false;
    ParserState saved = p_save(p);
    p->silent_speculative = true;
    p_advance(p);
    bool yes = false;
    /* `{ case` opens a switch body, and a body that starts on the next line is a block. */
    if (!p_at_kw(p, KW_CASE) && !(p->tok.flags & TOK_FLAG_AT_BOL)) {
        p_restore(p, saved);
        p->silent_speculative = true;
        (void)p_skip_balanced(p, TOK_LBRACE, TOK_RBRACE);
        bool same_line = !(p->tok.flags & TOK_FLAG_AT_BOL);
        yes = p_at(p, TOK_LBRACE) || p_at(p, TOK_COMMA) || p_at_kw(p, KW_WHERE) ||
              (same_line && (p_at(p, TOK_LBRACKET) || p_at(p, TOK_LPAREN) || p_at(p, TOK_COLON) ||
                             p_at_kw(p, KW_IS) || p_at_kw(p, KW_AS) || p_at_op(p, ".") ||
                             (p_at(p, TOK_OP) && op_fixity(p, p->tok) != FIXITY_PREFIX)));
    }
    p_restore(p, saved);
    return yes;
}

/* `#selector(...)`: one expression, optionally after `getter:` or `setter:`, which is its label. Positioned after the
   paren. */
static void parse_selector_arg(Parser *p, AstExpr *e) {
    AstCallArg *arg = ARENA_ALLOC(p->arena, AstCallArg);
    *arg = (AstCallArg){.loc = tok_loc(p, p->tok)};
    if (p_at_word(p, "getter") || p_at_word(p, "setter")) {
        ParserState saved = p_save(p);
        Token word = p_advance(p);
        if (p_at(p, TOK_COLON)) {
            p_advance(p);
            arg->label = p_text(p, word);
        } else {
            p_restore(p, saved);
        }
    }
    if (p->tok.kind == TOK_OP && op_fixity(p, p->tok) != FIXITY_PREFIX) {
        p_error(p, "expected expression in '#selector'"); /* an operator is not a method name */
    }
    bool old_tc = p->allow_trailing_closure, old_vi = p->in_var_init;
    p->allow_trailing_closure = true;
    p->in_var_init = false;
    arg->value = parse_expr(p);
    p->allow_trailing_closure = old_tc;
    p->in_var_init = old_vi;
    e->as.pound.args = arg;
    e->as.pound.arg_count = 1;
}

/* `#keyPath(...)`: names joined by dots, each with optional argument labels; keywords are names only
   after a dot. Positioned after the paren. */
static void check_objc_keypath_arg(Parser *p) {
    for (bool first = true;; first = false) {
        bool is_name = is_ident_like(p->tok) || (!first && p_at(p, TOK_UNDERSCORE));
        if (first && p_at_reserved(p)) is_name = p_at_kw(p, KW_SELF) || p_at_kw(p, KW_SELF_UPPER);
        if (p_at(p, TOK_DOLLAR_IDENT)) { /* `$name`, but not the closure argument `$0` */
            is_name = !is_anon_closure_arg(p, p->tok);
        }
        if (!is_name) {
            p_error(p, "expected property or type name within '#keyPath(...)'");
            return;
        }
        p_advance(p);
        if (p_at(p, TOK_LPAREN) && !(p->tok.flags & TOK_FLAG_AT_BOL)) {
            uint32_t label_count = 0;
            p_advance(p);
            if (!parse_compound_name_labels(p, &label_count)) p_error(p, "expected argument labels in '#keyPath(...)'");
        }
        if (!p_at_op(p, ".") || op_fixity(p, p->tok) != FIXITY_INFIX) return;
        p_advance(p);
    }
}

/* Directives that are spelled like macro expansions but stand on a line of their own. */
static bool is_line_directive(StrView name) {
    return SV_IN(name, "#warning", "#error", "#sourceLocation");
}

static AstExpr *parse_pound_parts(Parser *p) {
    Token ht = p_advance(p);
    SrcLoc loc = tok_loc(p, ht);
    StrView name = p_text(p, ht);
    uint32_t name_end = ht.start + ht.len;
    if (p_at(p, TOK_COLON) && p->tok.start == name_end && name_end + 1 < p->lex.len &&
        p->lex.src[name_end + 1] == ':') { /* `#Module::name(...)` */
        p_advance(p);
        p_advance(p);
        if (is_ident_like(p->tok)) (void)p_advance(p);
        else p_error(p, "expected a macro name after module selector");
        name = sv_make(name.ptr, p->prev.start + p->prev.len - ht.start);
    }
    AstExpr *e = make_expr(p, EXPR_POUND_EXPR, loc);
    e->as.pound.name = name;

    bool is_selector = sv_eq_cstr(name, "#selector");
    bool is_objc_keypath = sv_eq_cstr(name, "#keyPath");

    /* Optional generic args: `#name<T>` */
    if (!is_selector && !is_objc_keypath && can_start_generic_args(p)) {
        e->as.pound.generic_args = parse_generic_args(p, &e->as.pound.generic_arg_count);
    }

    /* #selector(...) and #keyPath(...) have a grammar of their own; of the second the tree keeps only the name */
    if (is_selector || is_objc_keypath) {
        if (!p_expect(p, TOK_LPAREN, "expected '(' after directive")) return e;
        if (is_selector) parse_selector_arg(p, e);
        else check_objc_keypath_arg(p);
        p_expect(p, TOK_RPAREN, "expected ')' after directive");
        return e;
    }
    if (!p_at(p, TOK_LPAREN) && SV_IN(name, "#colorLiteral", "#imageLiteral", "#fileLiteral")) {
        p_error(p, "expected '(' after directive");
    }
    if (SV_IN(name, "#available", "#unavailable")) {
        p_error(p, "availability may only be tested in the condition of an 'if', 'guard' or 'while' statement");
    }

    if (p_at(p, TOK_LPAREN) && !(p->tok.flags & TOK_FLAG_AT_BOL)) {
        p_advance(p);
        e->as.pound.args = parse_arg_list(p, &e->as.pound.arg_count, TOK_RPAREN);
    }
    if (is_line_directive(name)) {
        if (!p_at(p, TOK_EOF) && !(p->tok.flags & TOK_FLAG_AT_BOL)) {
            p_error(p, "extra tokens following directive");
        }
        return e;
    }

    /* directly after a macro's name `{` is always its closure: `guard #check { a } else { return }` */
    bool bare_macro = p->prev.kind == TOK_HASH_IDENT && p_at(p, TOK_LBRACE) && !p->in_if_config_cond &&
                      !SV_IN(name, "#file", "#fileID", "#filePath", "#line", "#column", "#function", "#dsohandle");
    if (bare_macro || p_at_trailing_closure(p)) {
        e->as.pound.trailers = parse_trailing_closures(p, &e->as.pound.trailer_count);
    }
    return e;
}

static StrView text_since(const Parser *p, uint32_t start) {
    const uint32_t end = p->prev.start + p->prev.len;
    return end > start ? sv_make(p->lex.src + start, end - start) : sv_empty();
}

static AstExpr *parse_pound_expr(Parser *p) {
    const uint32_t start = p->tok.start;
    AstExpr *e = parse_pound_parts(p);
    e->as.pound.text = text_since(p, start);
    return e;
}

static AstExpr *parse_keypath_expr(Parser *p) {
    SrcLoc loc = tok_loc(p, p->tok);
    p_advance(p); /* '\' */
    AstExpr *e = make_expr(p, EXPR_KEYPATH, loc);

    /* Root type (optional if starts with `.`) */
    if (!p_op_starts_with(p, '.')) {
        if (!is_label_like(p->tok) && !p_at(p, TOK_LBRACKET) && !p_at(p, TOK_LPAREN)) {
            p_error(p, "expected expression path in key path");
        } else {
            e->as.keypath.root_type = parse_primary_type(p); /* up to the first `.`, `?` or `!` */
        }
    }

    KeyPathVec comps = {0};
    uint32_t path_start = p->tok.start;
    uint32_t path_end = path_start;
    bool after_dot = false;
    /* Consume `.member`, `?[idx]`, `[idx]`, `!`, `?` chain */
    while (!p_at(p, TOK_EOF)) {
        bool dot_then_postfix = p_op_starts_with(p, '.') && p->tok.len > 1 &&
                                (p->lex.src[p->tok.start + 1] == '?' || p->lex.src[p->tok.start + 1] == '!');
        if (dot_then_postfix) { /* `\.?.name`, `\.!` */
            path_end = p->tok.start + 1;
            p_consume_op_char(p, '.');
            after_dot = true;
            continue;
        }
        AstKeyPathComp comp = { .loc = tok_loc(p, p->tok), .after_dot = after_dot };
        after_dot = false;
        if (p_at_op(p, ".") || (p_at_op(p, "?.") && !(p->tok.flags & TOK_FLAG_SPACE_LEFT))) {
            if (p_at_op(p, "?.")) {
                comp.kind = KEYPATH_OPTIONAL_CHAIN;
                comp.loc.len = 1;
                KeyPathVec_push(p->arena, &comps, comp);
                comp.after_dot = false;
            }
            path_end = p->tok.start + p->tok.len;
            p_advance(p);
            StrView from = p_take_module_name(p);
            if (p_at_member_name(p) || p_at(p, TOK_INT) || p_at(p, TOK_FLOAT)) {
                path_end = p->tok.start + p->tok.len;
                comp.kind = KEYPATH_MEMBER;
                comp.name = make_ident(p, p->tok);
                comp.name.module = from;
                const char *dot = p_at(p, TOK_FLOAT) ? memchr(comp.name.name.ptr, '.', comp.name.name.len) : NULL;
                if (dot) { /* `.0.1` is one token, but two members */
                    StrView both = comp.name.name;
                    uint32_t first = comp.name.loc.len = comp.name.name.len = (uint32_t)(dot - both.ptr);
                    comp.loc = comp.name.loc;
                    KeyPathVec_push(p->arena, &comps, comp);
                    comp.name.loc.offset += first + 1;
                    comp.name.loc.col += first + 1;
                    comp.name.loc.len = both.len - first - 1;
                    comp.name.name = sv_make(dot + 1, both.len - first - 1);
                }
                comp.loc = comp.name.loc;
                KeyPathVec_push(p->arena, &comps, comp);
                p_advance(p);
            } else if (p_op_starts_with(p, '?') || p_op_starts_with(p, '!')) {
                after_dot = true;
            } else if (!p_at(p, TOK_LBRACKET)) {
                p_error(p, "expected member name following '.'");
                break;
            }
            continue;
        }
        if (p_op_starts_with(p, '<') && probe_generic_spec(p)) { /* `\A.B<C>.d` */
            comp.kind = KEYPATH_SPECIALIZE;
            comp.type_args = parse_generic_args(p, &comp.type_arg_count);
            KeyPathVec_push(p->arena, &comps, comp);
            path_end = p->prev.start + p->prev.len;
            continue;
        }
        if (p_op_starts_with(p, '?') && !(p->tok.flags & TOK_FLAG_SPACE_LEFT) &&
            !(p_at_op(p, "??") && op_fixity(p, p->tok) == FIXITY_INFIX)) {
            path_end = p->tok.start + 1;
            comp.kind = KEYPATH_OPTIONAL_CHAIN;
            comp.loc.len = 1;
            KeyPathVec_push(p->arena, &comps, comp);
            p_consume_op_char(p, '?');
            continue;
        }
        if (p_op_starts_with(p, '!') && !(p->tok.flags & TOK_FLAG_SPACE_LEFT) &&
            !p_at_op(p, "!=")) {
            path_end = p->tok.start + 1;
            comp.kind = KEYPATH_FORCE_UNWRAP;
            comp.loc.len = 1;
            KeyPathVec_push(p->arena, &comps, comp);
            p_consume_op_char(p, '!');
            continue;
        }
        bool at_call = p_at(p, TOK_LPAREN); /* `\S.method(1)` */
        if ((at_call || p_at(p, TOK_LBRACKET)) && !(p->tok.flags & TOK_FLAG_AT_BOL)) {
            p_advance(p);
            comp.kind = at_call ? KEYPATH_CALL : KEYPATH_SUBSCRIPT;
            if (at_call) comp.args = parse_compound_name_labels(p, &comp.arg_count);
            if (!comp.args) comp.args = parse_arg_list(p, &comp.arg_count, at_call ? TOK_RPAREN : TOK_RBRACKET);
            KeyPathVec_push(p->arena, &comps, comp);
            path_end = p->prev.start + p->prev.len;
            continue;
        }
        break;
    }
    e->as.keypath.path_raw = sv_make(p->lex.src + path_start, path_end - path_start);
    e->as.keypath.comps = comps.data;
    e->as.keypath.comp_count = comps.len;
    return e;
}

/* Does this need type syntax, such as `any P` or `(A) -> B`? `(a, [b])` is an ordinary expression too. */
static bool is_type_syntax(const AstType *t) {
    switch (t->kind) {
        case TYPE_FUNC: case TYPE_EXISTENTIAL: case TYPE_OPAQUE: case TYPE_ATTRIBUTED: case TYPE_INLINE_ARRAY:
            return true;
        case TYPE_ARRAY: case TYPE_OPTIONAL: case TYPE_IUO: return is_type_syntax(t->as.unary.inner);
        case TYPE_DICT: return is_type_syntax(t->as.dict.key) || is_type_syntax(t->as.dict.value);
        case TYPE_METATYPE: return is_type_syntax(t->as.metatype.base);
        case TYPE_COMPOSITION:
            for (uint32_t i = 0; i < t->as.comp.type_count; i++) {
                if (is_type_syntax(t->as.comp.types[i])) return true;
            }
            return false;
        case TYPE_TUPLE:
            for (uint32_t i = 0; i < t->as.tuple.elem_count; i++) {
                if (is_type_syntax(t->as.tuple.elems[i].type)) return true;
            }
            return false;
        default: return false;
    }
}

/* After `[...]` whose contents could be types or values: `[[A]]()` and `[[A]].self` name a type, while
   `[[a]].count` starts with a literal. */
static bool at_type_use(Parser *p) {
    if (p_at(p, TOK_LPAREN) || p_at_op(p, "?.")) return true;
    if (!p_at_op(p, ".")) return p_op_starts_with(p, '?') || p_op_starts_with(p, '!');
    ParserState saved = p_save(p);
    p_advance(p);
    bool yes = p_at_kw(p, KW_SELF) || p_at_kw(p, KW_INIT) || p_at_kw(p, KW_TYPE_UPPER);
    p_restore(p, saved);
    return yes;
}

/* `any`/`some` in front of a constraint on the same line (`any P`, `any ~P`), not used as a name: `any`,
   `any.foo`, `any(1)`. `any (P)` can be read both ways: `paren_ok` tells which one is wanted. */
static bool at_constraint_word(Parser *p, bool paren_ok) {
    if (!p_at_kw(p, KW_ANY) && !p_at_kw(p, KW_SOME)) return false;
    ParserState saved = p_save(p);
    p_advance(p);
    bool yes = !(p->tok.flags & TOK_FLAG_AT_BOL) &&
               ((is_ident_like(p->tok) && !p_at_reserved(p)) ||
                (paren_ok && p_at(p, TOK_LPAREN) && (p->tok.flags & TOK_FLAG_SPACE_LEFT)) ||
                (p_op_starts_with(p, '~') && op_fixity(p, p->tok) == FIXITY_PREFIX));
    p_restore(p, saved);
    return yes;
}

static AstExpr *parse_array_or_dict(Parser *p) {
    SrcLoc loc = tok_loc(p, p->tok);
    if (!enter_depth(p)) return make_expr(p, EXPR_ERROR, loc);
    bool old_vi = p->in_var_init;
    p->in_var_init = false;
    ParserState open = p_save(p);
    p_advance(p); /* '[' */
    if (p_at(p, TOK_RBRACKET)) {
        p_advance(p);
        p->in_var_init = old_vi;
        leave_depth(p);
        AstExpr *e = make_expr(p, EXPR_ARRAY, loc);
        return e;
    }
    if (p_at(p, TOK_COLON)) {
        p_advance(p);
        p_expect(p, TOK_RBRACKET, "expected ']' for empty dictionary literal");
        p->in_var_init = old_vi;
        leave_depth(p);
        AstExpr *e = make_expr(p, EXPR_DICT, loc);
        return e;
    }

    if (at_inline_array_count(p)) {
        p_restore(p, open);
        AstExpr *te = make_expr(p, EXPR_TYPE, loc);
        te->as.type_expr.type = parse_primary_type(p);
        p->in_var_init = old_vi;
        leave_depth(p);
        return te;
    }

    bool name_first = is_ident_like(p->tok) && !p_at_reserved(p) && !p_at_kw(p, KW_NONISOLATED) &&
                      !at_constraint_word(p, true);

    /* Fast speculative check for array/dict type expressions like `[() async -> ()]()` or `[any P].self` */
    if (p_at(p, TOK_LPAREN) || p_at_kw(p, KW_ANY) || p_at_kw(p, KW_SOME) ||
        p_at(p, TOK_ATTR) || p_at_kw(p, KW_NONISOLATED) || p_at(p, TOK_LBRACKET) || name_first) {
        ParserState saved = p_save(p);
        p->silent_speculative = true;
        AstType *elem_t = parse_type(p);
        if (p->error_count == saved.error_count && p_at(p, TOK_RBRACKET) && !name_first) {
            p_advance(p);
            if (at_type_use(p) || (p_at_op(p, ".") && is_type_syntax(elem_t))) {
                p_restore(p, saved);
                AstType *arr_t = make_type(p, TYPE_ARRAY, loc);
                arr_t->as.unary.inner = parse_type(p);
                p_expect(p, TOK_RBRACKET, "expected ']' in array type");
                p->in_var_init = old_vi;
                leave_depth(p);
                AstExpr *te = make_expr(p, EXPR_TYPE, loc);
                te->as.type_expr.type = arr_t;
                return te;
            }
        } else if (p->error_count == saved.error_count && p_at(p, TOK_COLON)) {
            p_advance(p);
            AstType *val_t = parse_type(p);
            /* `[Key: Value]()` with plain names stays a dictionary literal; only a function type forces this */
            if (p->error_count == saved.error_count && p_at(p, TOK_RBRACKET) &&
                (!name_first || is_type_syntax(val_t))) {
                p_advance(p);
                bool needs_type = is_type_syntax(elem_t) || is_type_syntax(val_t);
                if (at_type_use(p) || (p_at_op(p, ".") && needs_type)) {
                    p_restore(p, saved);
                    AstType *dt = make_type(p, TYPE_DICT, loc);
                    dt->as.dict.key = parse_type(p);
                    p_expect(p, TOK_COLON, "expected ':' in dictionary type");
                    dt->as.dict.value = parse_type(p);
                    p_expect(p, TOK_RBRACKET, "expected ']' in dictionary type");
                    p->in_var_init = old_vi;
                    leave_depth(p);
                    AstExpr *te = make_expr(p, EXPR_TYPE, loc);
                    te->as.type_expr.type = dt;
                    return te;
                }
            }
        }
        p_restore(p, saved);
    }

    bool old_tc = p->allow_trailing_closure;
    p->allow_trailing_closure = true;

    /* #if cannot wrap individual elements; parse it anyway to recover */
    while (p_at(p, TOK_HASH_IF) && !p_should_abort(p)) {
        p_error(p, "expected expression in container literal");
        uint32_t cc = 0;
        uint32_t before = p->tok.start;
        (void)parse_if_config_clauses(p, &cc, IF_CONFIG_DECLS);
        if (p_at(p, TOK_COMMA)) p_advance(p);
        if (p->tok.start == before && !p_at(p, TOK_EOF)) p_advance(p);
        if (p_at(p, TOK_RBRACKET)) {
            p_advance(p);
            p->allow_trailing_closure = old_tc;
            p->in_var_init = old_vi;
            leave_depth(p);
            return make_expr(p, EXPR_ARRAY, loc);
        }
    }

    AstExpr *first = parse_expr(p);
    if (p_at(p, TOK_COLON)) {
        /* Dictionary literal */
        DictElemVec elems = {0};
        p_advance(p);
        AstExpr *val = parse_expr(p);
        AstDictElem de = { first, val };
        DictElemVec_push(p->arena, &elems, de);
        while (p_at(p, TOK_COMMA) && !p_should_abort(p)) {
            p_advance(p);
            if (p_at(p, TOK_RBRACKET)) break;
            if (p_at(p, TOK_HASH_IF)) {
                p_error(p, "expected expression in container literal");
                uint32_t cc = 0;
                uint32_t before = p->tok.start;
                (void)parse_if_config_clauses(p, &cc, IF_CONFIG_DECLS);
                if (p->tok.start == before && !p_at(p, TOK_EOF)) p_advance(p);
                continue;
            }
            AstExpr *k = parse_expr(p);
            p_expect(p, TOK_COLON, "expected ':' in dictionary literal");
            AstExpr *v = parse_expr(p);
            AstDictElem next_de = { k, v };
            DictElemVec_push(p->arena, &elems, next_de);
        }
        p_expect(p, TOK_RBRACKET, "expected ']' to close dictionary literal");
        p->allow_trailing_closure = old_tc;
        p->in_var_init = old_vi;
        leave_depth(p);
        AstExpr *e = make_expr(p, EXPR_DICT, loc);
        e->as.dict.elems = elems.data;
        e->as.dict.elem_count = elems.len;
        return e;
    }

    /* Array literal */
    ExprVec elems = {0};
    ExprVec_push(p->arena, &elems, first);
    while (p_at(p, TOK_COMMA) && !p_should_abort(p)) {
        p_advance(p);
        if (p_at(p, TOK_RBRACKET)) break;
        if (p_at(p, TOK_HASH_IF)) {
            p_error(p, "expected expression in container literal");
            uint32_t cc = 0;
            uint32_t before = p->tok.start;
            (void)parse_if_config_clauses(p, &cc, IF_CONFIG_DECLS);
            if (p->tok.start == before && !p_at(p, TOK_EOF)) p_advance(p);
            continue;
        }
        ExprVec_push(p->arena, &elems, parse_expr(p));
    }
    p_expect(p, TOK_RBRACKET, "expected ']' to close array literal");
    p->allow_trailing_closure = old_tc;
    p->in_var_init = old_vi;
    leave_depth(p);
    AstExpr *e = make_expr(p, EXPR_ARRAY, loc);
    e->as.array.elems = elems.data;
    e->as.array.elem_count = elems.len;
    return e;
}

static bool probe_paren_type_expr(Parser *p) {
    if (!p_at(p, TOK_LPAREN)) return false;
    ParserState saved = p_save(p);
    p->silent_speculative = true;
    p_advance(p); /* '(' */
    /* Only trigger for forms that cannot be ordinary parenthesized expressions:
       (any T), (@attr ...), (consuming T),
       or (T1, ...) followed by async/throws/rethrows/-> */
    bool starts_type_only = (
        (p_at_kw(p, KW_ANY) && at_constraint_word(p, true)) || p_at(p, TOK_ATTR) ||
        (p_at(p, TOK_IDENT) && (p->tok.kw == KW_NONISOLATED || p->tok.kw == KW_SENDING ||
                                p->tok.kw == KW_CONSUMING || p->tok.kw == KW_BORROWING ||
                                p->tok.kw == KW_OWNED || p->tok.kw == KW_SHARED ||
                                is_under_decl_modifier(p_text(p, p->tok)))));
    if (!starts_type_only && !p_at(p, TOK_LPAREN) && !p_at(p, TOK_RPAREN)) {
        p_restore(p, saved);
        return false;
    }
    p_restore(p, saved);
    saved = p_save(p);
    p->silent_speculative = true;
    AstType *t = parse_primary_type(p);
    bool ok = (t != NULL && t->kind != TYPE_ERROR && p->error_count == saved.error_count);
    if (ok && starts_type_only && is_type_syntax(t)) { /* `(consuming)` may just be a variable */
        /* Confirm this isn't e.g. `(anyFunc + 1)` — for `any`/`some`/`@attr` etc.
           parse_primary_type must have produced a type node ending cleanly at `)`. */
        if (p_at_op(p, ".") || p_at_op(p, "?.") || p_op_starts_with(p, '?') ||
            p_op_starts_with(p, '!') || p_at(p, TOK_LPAREN) || p_at(p, TOK_RPAREN) ||
            p_at(p, TOK_COMMA) || p_at(p, TOK_RBRACKET) || p_at(p, TOK_SEMI) ||
            p_at(p, TOK_EOF) || p_at_kw(p, KW_AS) || p_at_kw(p, KW_IS)) {
            p_restore(p, saved);
            return true;
        }
    }
    if (ok && !starts_type_only) {
        /* For `((Int) -> Int)?.self` or `((Character, repeat each T, Bool) -> ()).self`,
           require inner type to be TYPE_FUNC (possibly wrapped in optional/IUO). */
        const AstType *inner = without_attributes(t);
        while (inner->kind == TYPE_OPTIONAL || inner->kind == TYPE_IUO) inner = without_attributes(inner->as.unary.inner);
        if (inner->kind == TYPE_FUNC) {
            p_restore(p, saved);
            return true;
        }
    }
    p_restore(p, saved);
    return false;
}

static AstExpr *parse_primary_expr(Parser *p) {
    SrcLoc loc = tok_loc(p, p->tok);
    AstExpr *e = NULL;

    switch (p->tok.kind) {
        case TOK_INT: {
            Token t = p_advance(p);
            e = make_expr(p, EXPR_INT, loc);
            e->as.lit = p_text(p, t);
            break;
        }
        case TOK_FLOAT: {
            Token t = p_advance(p);
            e = make_expr(p, EXPR_FLOAT, loc);
            e->as.lit = p_text(p, t);
            break;
        }
        case TOK_STRING: {
            StrView text = p_text(p, p->tok);
            uint32_t hashes = count_leading_hashes(text);
            bool multiline = (p->tok.flags & TOK_FLAG_MULTI_STR) != 0;
            check_text(p, p->tok, hashes, multiline);
            if (multiline) check_text_layout(p, p->tok, p->tok, hashes);
            Token t = p_advance(p);
            e = make_expr(p, EXPR_STRING, loc);
            e->as.lit = p_text(p, t);
            break;
        }
        case TOK_STRING_HEAD:
            e = parse_string_interp(p);
            break;
        case TOK_REGEX: {
            Token t = p_advance(p);
            e = make_expr(p, EXPR_REGEX, loc);
            e->as.lit = p_text(p, t);
            break;
        }
        case TOK_DOLLAR_IDENT: {
            if (p->closure_has_params && is_anon_closure_arg(p, p->tok)) {
                p_error(p, "anonymous closure arguments cannot be used inside a closure that has explicit arguments");
            }
            Token t = p_advance(p);
            e = make_expr(p, EXPR_IDENT, loc);
            e->as.ident = make_ident(p, t);
            break;
        }
        case TOK_UNDERSCORE: {
            p_advance(p);
            e = make_expr(p, EXPR_WILDCARD, loc);
            break;
        }
        case TOK_HASH_IDENT:
            if (is_line_directive(p_text(p, p->tok))) p_error(p, "expected expression, not a directive");
            e = parse_pound_expr(p);
            break;
        case TOK_BACKSLASH:
            e = parse_keypath_expr(p);
            break;
        case TOK_LPAREN: {
            if (!enter_depth(p)) return make_expr(p, EXPR_ERROR, loc);
            if (probe_paren_type_expr(p)) {
                AstType *pt = parse_primary_type(p);
                while (p_op_starts_with(p, '?') && !(p->tok.flags & TOK_FLAG_SPACE_LEFT) &&
                       !p_at_op(p, "?.") && !p_at_op(p, "??")) {
                    p_consume_op_char(p, '?');
                    AstType *opt = make_type(p, TYPE_OPTIONAL, loc);
                    opt->as.unary.inner = pt;
                    pt = opt;
                }
                while (p_op_starts_with(p, '!') && !(p->tok.flags & TOK_FLAG_SPACE_LEFT) &&
                       !p_at_op(p, "!=") && !p_at_op(p, "!==")) {
                    p_consume_op_char(p, '!');
                    AstType *iuo = make_type(p, TYPE_IUO, loc);
                    iuo->as.unary.inner = pt;
                    pt = iuo;
                }
                e = make_expr(p, EXPR_TYPE, loc);
                e->as.type_expr.type = pt;
                leave_depth(p);
                break;
            }
            p->if_cond_parens++;
            p_advance(p);
            uint32_t ac = 0;
            AstCallArg *elems = parse_arg_list(p, &ac, TOK_RPAREN);
            p->if_cond_parens--;
            e = make_expr(p, EXPR_TUPLE, loc);
            e->as.tuple.elems = elems;
            e->as.tuple.elem_count = ac;
            leave_depth(p);
            break;
        }
        case TOK_LBRACKET:
            e = parse_array_or_dict(p);
            break;
        case TOK_LBRACE:
            e = parse_closure_expr(p);
            break;
        case TOK_BACKTICK_IDENT: {
            if (p_at_module_selector(p)) {
                e = make_expr(p, EXPR_IDENT, loc);
                e->as.ident = p_take_module_ident(p);
                if (p_at(p, TOK_INT) || p_at(p, TOK_FLOAT)) p_error(p, "expected identifier after module selector");
                e = parse_member_after_dot(p, e, loc);
                if (e->kind == EXPR_MEMBER) e->as.member.member.module = e->as.member.base->as.ident.name;
                break;
            }
            Token t = p_advance(p);
            e = make_expr(p, EXPR_IDENT, loc);
            e->as.ident = make_ident(p, t);
            break;
        }
        case TOK_IDENT: {
            KwKind kw = p->tok.kw;
            if (!is_reserved_keyword(kw) && p_at_module_selector(p)) {
                e = make_expr(p, EXPR_IDENT, loc);
                e->as.ident = p_take_module_ident(p);
                if (p_at(p, TOK_INT) || p_at(p, TOK_FLOAT)) p_error(p, "expected identifier after module selector");
                e = parse_member_after_dot(p, e, loc);
                if (e->kind == EXPR_MEMBER) e->as.member.member.module = e->as.member.base->as.ident.name;
                break;
            }
            if (kw == KW_TRUE || kw == KW_FALSE) {
                p_advance(p);
                e = make_expr(p, EXPR_BOOL, loc);
                e->as.bool_val = (kw == KW_TRUE);
            } else if (kw == KW_NIL) {
                p_advance(p);
                e = make_expr(p, EXPR_NIL, loc);
            } else if (kw == KW_SELF) {
                p_advance(p);
                e = make_expr(p, EXPR_SELF, loc);
            } else if (kw == KW_SUPER) {
                p_advance(p);
                e = make_expr(p, EXPR_SUPER, loc);
            } else if (kw == KW_IF) {
                e = make_expr(p, EXPR_IF, loc);
                e->as.stmt_expr.stmt = parse_if_stmt(p);
            } else if (kw == KW_SWITCH) {
                e = make_expr(p, EXPR_SWITCH, loc);
                e->as.stmt_expr.stmt = parse_switch_stmt(p);
            } else if (kw == KW_DO) {
                e = make_expr(p, EXPR_DO, loc);
                e->as.stmt_expr.stmt = parse_stmt(p);
            } else {
                /* A bare `init(...)` is diagnosed later with better context. */
                if (p_at_reserved(p) && !is_expr_keyword(kw) && kw != KW_INIT) {
                    p_error(p, "expected expression");
                }
                if (p_at_kw(p, KW_ANY)) { /* `any P` names a type; `any` alone is an ordinary identifier */
                    if (at_constraint_word(p, false)) {
                        e = make_expr(p, EXPR_TYPE, loc);
                        e->as.type_expr.type = parse_type(p);
                        break;
                    }
                }
                Token t = p_advance(p);
                e = make_expr(p, EXPR_IDENT, loc);
                e->as.ident = make_ident(p, t);
            }
            break;
        }
        case TOK_ATTR: {
            /* Attributed function type used as a value: `@Sendable () -> Void` */
            ParserState saved = p_save(p);
            p->silent_speculative = true;
            (void)parse_type(p);
            bool is_type = p->error_count == saved.error_count;
            p_restore(p, saved);
            if (!is_type) p_error(p, "expected expression");
            e = make_expr(p, EXPR_TYPE, loc);
            e->as.type_expr.type = parse_type(p);
            break;
        }
        case TOK_OP: {
            /* Implicit member `.foo` */
            if (p_at_op(p, ".")) {
                p_advance(p);
                StrView from = p_take_module_name(p);
                if (p_at_member_name(p)) {
                    e = make_expr(p, EXPR_IMPLICIT_MEMBER, loc);
                    e->as.ident = make_ident(p, p_advance(p));
                    e->as.ident.module = from;
                    break;
                }
                if (p_at(p, TOK_INT) || p_at(p, TOK_FLOAT)) {
                    const StrView digits = p_text(p, p->tok);
                    char words[256];
                    snprintf(words, sizeof words, "'.%.*s' is not a valid floating point literal; it must be written '0.%.*s'",
                             (int)digits.len, digits.ptr, (int)digits.len, digits.ptr);
                    p_error_at(p, loc, digits, arena_copy_cstr(p->arena, words));
                } else {
                    p_error(p, "expected member name after '.'");
                }
                e = make_expr(p, EXPR_ERROR, loc);
                break;
            }
            if (p_at_op(p, "->") || p_at_op(p, "=")) p_error(p, "expected expression");
            /* Other prefix operators only get here after `&`, as in `&...x` */
            Token op = p_advance(p);
            e = make_expr(p, EXPR_PREFIX, loc);
            e->as.op_expr.op = p_text(p, op);
            if (p_at(p, TOK_RBRACKET) || p_at(p, TOK_RPAREN) || p_at(p, TOK_COMMA) ||
                p_at(p, TOK_SEMI) || p_at(p, TOK_COLON) || p_at(p, TOK_RBRACE) || p_at(p, TOK_EOF)) {
                e->as.op_expr.rhs = NULL;
                break;
            }
            if (!enter_depth(p)) {
                e->as.op_expr.rhs = make_expr(p, EXPR_ERROR, loc);
                break;
            }
            e->as.op_expr.rhs = parse_postfix_expr(p);
            leave_depth(p);
            break;
        }
        default:
            if (p_at(p, TOK_HASH)) p_error_in(p, p->tok, 1, "expected a macro identifier for a pound literal expression");
            p_error(p, "expected expression");
            e = make_expr(p, EXPR_ERROR, loc);
            break;
    }

    return e;
}

static AstExpr *parse_member_after_dot(Parser *p, AstExpr *base, SrcLoc loc) {
    /* Swift requires identifier or 'init' after 'super.' (not $0 or tuple index) */
    if (base && base->kind == EXPR_SUPER &&
        (p_at(p, TOK_DOLLAR_IDENT) || p_at(p, TOK_INT) || p_at(p, TOK_FLOAT))) {
        p_error(p, "expected identifier or 'init' after 'super.'");
        return base;
    }
    if (base && (base->kind == EXPR_INT || base->kind == EXPR_FLOAT) &&
        (p_at(p, TOK_INT) || p_at(p, TOK_FLOAT)) && !p->in_if_config_cond) { /* `1.2.3` is a version there */
        p_error(p, "expected named member of numeric literal");
    }
    /* Handle tuple index chaining `x.0.1` where lexer emits FLOAT `0.1` */
    if (p_at(p, TOK_FLOAT)) {
        Token fl = p_advance(p);
        StrView text = p_text(p, fl);
        uint32_t dot = 0;
        while (dot < text.len && text.ptr[dot] != '.') dot++;
        for (uint32_t i = 0; i < text.len; i++) {
            if ((text.ptr[i] | 0x20) == 'e') { /* `t.0.1e3` */
                p_error(p, "expected member name after '.'");
                break;
            }
        }
        if (dot < text.len) {
            AstExpr *m1 = make_expr(p, EXPR_MEMBER, loc);
            m1->as.member.base = base;
            m1->as.member.member.name = sv_make(text.ptr, dot);
            m1->as.member.member.loc = tok_loc(p, fl);
            AstExpr *m2 = make_expr(p, EXPR_MEMBER, loc);
            m2->as.member.base = m1;
            m2->as.member.member.name = sv_make(text.ptr + dot + 1, text.len - dot - 1);
            m2->as.member.member.loc = tok_loc(p, fl);
            return m2;
        }
    }
    if (p_at_member_name(p) || p_at(p, TOK_INT)) {
        StrView from = p_take_module_name(p);
        AstExpr *m = make_expr(p, EXPR_MEMBER, loc);
        m->as.member.base = base;
        m->as.member.member = make_ident(p, p_advance(p));
        m->as.member.member.module = from;
        return m;
    }
    p_error(p, "expected member name after '.'");
    return base;
}

/* Most literals can never be called with a trailing closure; `[Int] { ... }` can. */
static bool is_literal_expr(const AstExpr *e) {
    switch (e->kind) {
        case EXPR_INT: case EXPR_FLOAT: case EXPR_STRING: case EXPR_STRING_INTERP:
        case EXPR_BOOL: case EXPR_NIL:
            return true;
        case EXPR_REGEX:
            return e->as.lit.ptr[0] == '#';
        case EXPR_TUPLE:
            return e->as.tuple.elem_count != 1 || e->as.tuple.elems[0].label.len > 0;
        default:
            return false;
    }
}

/* Skip a directive with its condition or arguments, which end with the line unless a paren is open. */
static void skip_directive_line(Parser *p) {
    uint32_t parens = 0;
    do {
        if (p_at(p, TOK_LPAREN)) parens++;
        else if (p_at(p, TOK_RPAREN) && parens > 0) parens--;
        p_advance(p);
    } while (!p_at(p, TOK_EOF) && (parens > 0 || !(p->tok.flags & TOK_FLAG_AT_BOL)));
}

static bool probe_hash_if_modifier_chain(Parser *p) {
    if (!p_at(p, TOK_HASH_IF)) return false;
    ParserState saved = p_save(p);
    p->silent_speculative = true;
    do skip_directive_line(p); /* `#if` and its condition (avoiding recursive parse_expr) */
    while (p_at(p, TOK_HASH_IF));
    bool is_chain = p_at_op(p, ".") || p_at_op(p, "?.");
    p_restore(p, saved);
    return is_chain;
}

/* Can argument labels complete this into a function name, `name(a:b:)`? */
static bool can_be_compound_name(const Parser *p, const AstExpr *e) {
    switch (e->kind) {
        case EXPR_IDENT:
            return !sv_eq_cstr(e->as.ident.name, "Any") &&
                   !(e->loc.len > 1 && p->lex.src[e->loc.offset] == '$' &&
                     p->lex.src[e->loc.offset + 1] >= '0' && p->lex.src[e->loc.offset + 1] <= '9');
        case EXPR_SELF: case EXPR_IMPLICIT_MEMBER: case EXPR_KEYPATH:
            return true;
        case EXPR_MEMBER: {
            StrView name = e->as.member.member.name;
            return !sv_eq_cstr(name, "self") && !(name.len > 0 && name.ptr[0] >= '0' && name.ptr[0] <= '9');
        }
        default:
            return false;
    }
}

/* `a`, `a.b` or `a.b(c:)`, but not a call or `.b`. */
static bool is_name_expr(const Parser *p, const AstExpr *e) {
    if (e->kind == EXPR_CALL) { /* only a compound name has labels without values */
        if (e->as.call.arg_count == 0 || e->as.call.args[0].value) return false;
        e = e->as.call.callee;
    }
    return e->kind != EXPR_IMPLICIT_MEMBER && can_be_compound_name(p, e);
}

static AstExpr *parse_postfix_expr(Parser *p) {
    AstExpr *e = parse_primary_expr(p);
    /* An `if` or `switch` expression ends at its last brace: what follows is not a suffix. */
    if (e->kind == EXPR_IF || e->kind == EXPR_SWITCH) return e;
    /* `any P` and `@A () -> B` are types, which can be followed by `.self` but not be called */
    if (e->kind == EXPR_TYPE && p->lex.src[e->loc.offset] != '(' && p->lex.src[e->loc.offset] != '[') {
        while (p_at_op(p, ".")) {
            SrcLoc loc = tok_loc(p, p->tok);
            p_advance(p);
            e = parse_member_after_dot(p, e, loc);
        }
        return e;
    }
    return parse_postfix_suffixes(p, e);
}

/* `a[i] { ... }`: closures after a subscript are further arguments of it. */
static void append_closure_args(Parser *p, AstExpr *sub) {
    uint32_t closure_count = 0, arg_count = sub->as.call.arg_count;
    const AstTrailingClosure *closures = parse_trailing_closures(p, &closure_count);
    AstCallArg *args = ARENA_ALLOC_N(p->arena, AstCallArg, arg_count + closure_count);
    if (arg_count > 0) memcpy(args, sub->as.call.args, sizeof(AstCallArg) * arg_count);
    for (uint32_t i = 0; i < closure_count; i++) {
        AstCallArg *arg = &args[arg_count + i];
        arg->label = closures[i].label;
        arg->value = closures[i].closure;
        arg->value->as.closure.trails_subscript = true;
        arg->loc = closures[i].closure->loc;
    }
    sub->as.call.args = args;
    sub->as.call.arg_count = arg_count + closure_count;
}

static AstExpr *parse_postfix_suffixes(Parser *p, AstExpr *e) {
    const AstExpr *closed = NULL; /* `f { 1 }`: takes no further closure, though `f() { 1 }` does */
    bool is_keypath = e->kind == EXPR_KEYPATH; /* `\.a { }` never passes a closure to the key path */
    for (;;) {
        if (p_should_abort(p)) break;
        /* A `#if` condition ends with its line (unless parenthesized). */
        if (p->in_if_config_cond && p->if_cond_parens == 0 && (p->tok.flags & TOK_FLAG_AT_BOL)) break;
        SrcLoc loc = tok_loc(p, p->tok);

        /* Member access `.foo` or optional chain `?.foo` (allowed across newlines!) */
        if (p_at_op(p, ".")) {
            p_advance(p);
            e = parse_member_after_dot(p, e, loc);
            continue;
        }
        if (p_at_op(p, "?.") && !op_left_bound(p, p->tok)) break;
        if (p_at_op(p, "?.")) {
            p_advance(p);
            AstExpr *oc = make_expr(p, EXPR_OPTIONAL_CHAIN, loc);
            oc->as.unary.inner = e;
            e = parse_member_after_dot(p, oc, loc);
            continue;
        }

        /* Members chained inside `#if`: `#if os(iOS) .a() #endif` */
        if (p_at(p, TOK_HASH_IF) && (p->tok.flags & TOK_FLAG_AT_BOL) && probe_hash_if_modifier_chain(p)) {
            AstExpr *ic = make_expr(p, EXPR_IF_CONFIG, loc);
            ic->as.if_config.base = e;
            ic->as.if_config.clauses = parse_if_config_clauses(p, &ic->as.if_config.clause_count, IF_CONFIG_MEMBERS);
            e = ic;
            continue;
        }

        /* Function call `f(...)` — NOT across newline */
        if (p_at(p, TOK_LPAREN) && !(p->tok.flags & TOK_FLAG_AT_BOL)) {
            if (p->in_if_config_cond && e->kind == EXPR_CALL) {
                /* Reject chained call like `#if os(x:)(macOS)` in conditional compilation */
                p_error(p, "invalid conditional compilation expression");
                break;
            }
            p_advance(p);
            AstExpr *call = make_expr(p, EXPR_CALL, loc);
            call->as.call.callee = e;
            if (!p->in_if_config_cond && can_be_compound_name(p, e)) {
                call->as.call.args = parse_compound_name_labels(p, &call->as.call.arg_count);
                if (call->as.call.args) {
                    e = call;
                    continue;
                }
            }
            p->if_cond_parens++;
            call->as.call.args = parse_arg_list(p, &call->as.call.arg_count, TOK_RPAREN);
            p->if_cond_parens--;
            if (!is_keypath && p_at_trailing_closure(p) &&
                !(p->in_var_init && probe_accessor_after_init(p))) {
                call->as.call.trailers = parse_trailing_closures(p, &call->as.call.trailer_count);
            }
            e = call;
            continue;
        }

        /* Subscript `a[...]` — NOT across newline */
        if (p_at(p, TOK_LBRACKET) && !(p->tok.flags & TOK_FLAG_AT_BOL)) {
            p_advance(p);
            AstExpr *sub = make_expr(p, EXPR_SUBSCRIPT, loc);
            sub->as.call.callee = e;
            sub->as.call.args = parse_arg_list(p, &sub->as.call.arg_count, TOK_RBRACKET);
            if (!is_keypath && p_at_trailing_closure(p) && !(p->in_var_init && probe_accessor_after_init(p))) {
                append_closure_args(p, sub);
            }
            e = sub;
            continue;
        }

        /* Trailing closure without parens `foo { ... } label: { ... }` (never on a literal) */
        if (p_at(p, TOK_LBRACE)) {
            if (is_keypath || e == closed || is_literal_expr(e) || !p_at_trailing_closure(p)) break;
            if (p->in_var_init && probe_accessor_after_init(p)) {
                break;
            }
            AstExpr *call = make_expr(p, EXPR_CALL, loc);
            call->as.call.callee = e;
            call->as.call.trailers = parse_trailing_closures(p, &call->as.call.trailer_count);
            closed = call;
            e = call;
            continue;
        }

        /* Postfix `!` force unwrap (must be attached on left, not `!=`) */
        if (p_op_starts_with(p, '!') && !(p->tok.flags & TOK_FLAG_SPACE_LEFT) &&
            !p_at_op(p, "!=") && !p_at_op(p, "!==")) {
            p_consume_op_char(p, '!');
            AstExpr *fw = make_expr(p, EXPR_FORCE_UNWRAP, loc);
            fw->as.unary.inner = e;
            e = fw;
            continue;
        }

        /* Postfix `?`: always when attached on the left (`a??` is two of them), so that
           infix `??` and the ternary need a space there */
        if (p_op_starts_with(p, '?') && op_left_bound(p, p->tok)) {
            p_consume_op_char(p, '?');
            AstExpr *oc = make_expr(p, EXPR_OPTIONAL_CHAIN, loc);
            oc->as.unary.inner = e;
            e = oc;
            continue;
        }

        /* Generic specialization `foo<Bar>(...)` or `Array<Int>.self`; with a space only after a name */
        if (p_op_starts_with(p, '<') &&
            (!(p->tok.flags & (TOK_FLAG_SPACE_LEFT | TOK_FLAG_SPACE_RIGHT)) || is_name_expr(p, e)) &&
            probe_generic_spec(p)) {
            AstExpr *sp = make_expr(p, EXPR_SPECIALIZE, loc);
            sp->as.specialize.base = e;
            sp->as.specialize.type_args = parse_generic_args(p, &sp->as.specialize.type_arg_count);
            e = sp;
            continue;
        }

        /* Postfix operator, custom or `...` (attached on the left only) */
        if (p->tok.kind == TOK_OP && op_fixity(p, p->tok) == FIXITY_POSTFIX &&
            !p_at_op(p, "=") && !p_at_op(p, "->")) {
            if (p_at_op(p, "!=")) p_error(p, "'=' must have consistent whitespace on both sides"); /* read as `x! =` */
            Token op = p_advance(p);
            AstExpr *pe = make_expr(p, EXPR_POSTFIX, loc);
            pe->as.op_expr.op = p_text(p, op);
            pe->as.op_expr.lhs = e;
            e = pe;
            continue;
        }

        break;
    }

    return e;
}

/* True when the current word is directly followed, on the same line, by something it could govern:
   `yield x`, `then 5`, `borrow y`. `yield(x)`, `yield.x` and `yield = x` are ordinary expressions. */
static bool next_token_starts_operand(Parser *p) {
    ParserState saved = p_save(p);
    p_advance(p);
    bool yes = false;
    if (!(p->tok.flags & TOK_FLAG_AT_BOL)) {
        switch (p->tok.kind) {
            case TOK_IDENT:
                yes = !is_reserved_keyword(p->tok.kw) || is_expr_keyword(p->tok.kw);
                break;
            case TOK_BACKTICK_IDENT: case TOK_DOLLAR_IDENT: case TOK_HASH_IDENT:
            case TOK_INT: case TOK_FLOAT: case TOK_STRING: case TOK_STRING_HEAD:
            case TOK_REGEX: case TOK_BACKSLASH:
                yes = true;
                break;
            case TOK_OP:
                yes = op_fixity(p, p->tok) == FIXITY_PREFIX;
                break;
            default:
                break;
        }
    }
    p_restore(p, saved);
    return yes;
}

/* The labels of a function name, `(_:to:)`? */
static bool p_at_compound_labels(Parser *p) {
    if (!p_at(p, TOK_LPAREN) || (p->tok.flags & TOK_FLAG_SPACE_LEFT)) return false;
    ParserState saved = p_save(p);
    uint32_t count = 0;
    p_advance(p);
    (void)parse_compound_name_labels(p, &count);
    p_restore(p, saved);
    return count > 0;
}

/* `word operand`, kept in the tree as the call `word(operand)`. The operand of `using` is a single word. */
static AstExpr *parse_word_operand_expr(Parser *p) {
    SrcLoc loc = tok_loc(p, p->tok);
    AstExpr *callee = make_expr(p, EXPR_IDENT, loc);
    callee->as.ident = make_ident(p, p_advance(p));
    AstCallArg *arg = ARENA_ALLOC_N(p->arena, AstCallArg, 1);
    memset(arg, 0, sizeof(*arg));
    arg->loc = tok_loc(p, p->tok);
    if (sv_eq_cstr(callee->as.ident.name, "using")) {
        arg->value = make_expr(p, EXPR_IDENT, arg->loc);
        arg->value->as.ident = make_ident(p, p_advance(p));
    } else {
        arg->value = parse_expr(p);
    }
    AstExpr *call = make_expr(p, EXPR_CALL, loc);
    call->as.call.callee = callee;
    call->as.call.args = arg;
    call->as.call.arg_count = 1;
    return call;
}

/* After `copy`, `consume` or `each`: does an operand follow on the same line, or was the word
   just a variable with that name? */
static bool p_at_ownership_operand(const Parser *p) {
    return (is_ident_like(p->tok) || p_at(p, TOK_DOLLAR_IDENT)) && !(p->tok.flags & TOK_FLAG_AT_BOL) &&
           (!p_at_reserved(p) || p_at_kw(p, KW_SELF));
}

/* The operand of `copy`, `consume` or `each`, which may start with another such word. */
static AstExpr *parse_ownership_operand(Parser *p) {
    if (!enter_depth(p)) return make_expr(p, EXPR_ERROR, tok_loc(p, p->tok));
    AstExpr *e = parse_prefix_expr(p);
    leave_depth(p);
    return e;
}

/* `!!a` in a `#if` condition is a double negation, not a use of an operator `!!`: turn it into nested
   `!` nodes. Longer runs than anybody writes stay one operator, which the condition check rejects. */
static void split_negations(Parser *p, AstExpr *e) {
    StrView op = e->as.op_expr.op;
    if (op.len > 16) return;
    for (uint32_t i = 0; i < op.len; i++) {
        if (op.ptr[i] != '!') return;
    }
    for (uint32_t i = op.len - 1; i > 0; i--) {
        AstExpr *inner = make_expr(p, EXPR_PREFIX, e->loc);
        inner->loc.offset += i;
        inner->loc.col += i;
        inner->loc.len = 1;
        inner->as.op_expr.op = sv_make(op.ptr + i, 1);
        inner->as.op_expr.rhs = e->as.op_expr.rhs;
        e->as.op_expr.rhs = inner;
    }
    e->loc.len = 1;
    e->as.op_expr.op.len = 1;
}

static AstExpr *parse_prefix_expr(Parser *p) {
    SrcLoc loc = tok_loc(p, p->tok);

    if (p_at_kw(p, KW_TRY)) {
        if (p->in_if_config_cond) {
            p_error(p, "invalid conditional compilation expression");
        }
        if (!enter_depth(p)) return make_expr(p, EXPR_ERROR, loc);
        p_advance(p);
        StrView q = sv_empty();
        if (p_op_starts_with(p, '?') && !(p->tok.flags & TOK_FLAG_SPACE_LEFT)) {
            q = sv_from_cstr("?");
            p_consume_op_char(p, '?');
        } else if (p_op_starts_with(p, '!') && !(p->tok.flags & TOK_FLAG_SPACE_LEFT)) {
            q = sv_from_cstr("!");
            p_consume_op_char(p, '!');
        }
        AstExpr *e = make_expr(p, EXPR_TRY, loc);
        e->as.try_expr.qualifier = q;
        e->as.try_expr.expr = parse_prefix_expr(p); /* see marked_operand */
        leave_depth(p);
        return e;
    }
    if (p_at_kw(p, KW_AWAIT)) {
        if (p->in_if_config_cond) {
            p_error(p, "invalid conditional compilation expression");
        }
        if (!enter_depth(p)) return make_expr(p, EXPR_ERROR, loc);
        p_advance(p);
        AstExpr *e = make_expr(p, EXPR_AWAIT, loc);
        e->as.unary.inner = parse_prefix_expr(p);
        leave_depth(p);
        return e;
    }
    if (p_at_kw(p, KW_UNSAFE)) {
        ParserState saved = p_save(p);
        p_advance(p);
        /* `unsafe` as keyword only if followed by expression start; prefix-positioned `.` starts an implicit member. */
        bool at_operator = p->tok.kind == TOK_OP && op_fixity(p, p->tok) != FIXITY_PREFIX;
        bool is_variable = (p->tok.flags & TOK_FLAG_AT_BOL) ||
                           ((p_at(p, TOK_LPAREN) || p_at(p, TOK_LBRACKET)) && !(p->tok.flags & TOK_FLAG_SPACE_LEFT)) ||
                           (p_at(p, TOK_LBRACE) && !p->allow_trailing_closure) || p_at(p, TOK_RBRACKET) ||
                           p_at(p, TOK_STRING_MID) || p_at(p, TOK_STRING_TAIL) || p_at_compound_labels(p);
        if (!is_variable && !at_operator && !p_at(p, TOK_COMMA) && !p_at(p, TOK_RPAREN) &&
            !p_at(p, TOK_COLON) && !p_at(p, TOK_RBRACE) && !p_at(p, TOK_EOF)) {
            if (!enter_depth(p)) return make_expr(p, EXPR_ERROR, loc);
            AstExpr *e = make_expr(p, EXPR_UNSAFE, loc);
            e->as.unary.inner = parse_prefix_expr(p);
            leave_depth(p);
            return e;
        }
        p_restore(p, saved);
    }
    if (p_at_kw(p, KW_CONSUME)) {
        ParserState saved = p_save(p);
        p_advance(p);
        if (p_at_ownership_operand(p)) {
            AstExpr *e = make_expr(p, EXPR_CONSUME, loc);
            e->as.unary.inner = parse_ownership_operand(p);
            return e;
        }
        p_restore(p, saved);
    }
    if (p_at_kw(p, KW_COPY)) {
        ParserState saved = p_save(p);
        p_advance(p);
        if (p_at_ownership_operand(p)) {
            AstExpr *e = make_expr(p, EXPR_COPY, loc);
            e->as.unary.inner = parse_ownership_operand(p);
            return e;
        }
        p_restore(p, saved);
    }
    if (p_at_kw(p, KW_REPEAT)) {
        /* In expression position the repeated pattern can start with a closure.
         * A repeat-while loop is parsed by the statement parser. */
        p_advance(p);
        if (!enter_depth(p)) return make_expr(p, EXPR_ERROR, loc);
        AstExpr *e = make_expr(p, EXPR_REPEAT, loc);
        e->as.unary.inner = parse_expr(p); /* everything that follows: `repeat sum += each x` */
        leave_depth(p);
        return e;
    }
    if (p_at_kw(p, KW_EACH)) {
        ParserState saved = p_save(p);
        p_advance(p);
        if (p_at_ownership_operand(p)) {
            AstExpr *e = make_expr(p, EXPR_EACH, loc);
            e->as.unary.inner = parse_ownership_operand(p);
            return e;
        }
        p_restore(p, saved);
    }
    /* Ownership operator spelled as a contextual word: `borrow x` */
    if (p->tok.kind == TOK_IDENT && p->tok.kw == KW_NONE && SV_IN(p_text(p, p->tok), "borrow", "_borrow") &&
        next_token_starts_operand(p)) {
        return parse_word_operand_expr(p);
    }
    return parse_operator_expr(p);
}

/* `/ a/` where only an operand can be. */
static bool begins_spaced_regex(const Parser *p, Token t) {
    const char *at = p->lex.src + t.start, *end = p->lex.src + p->lex.len;
    if (t.len != 1 || *at != '/' || ++at == end || (*at != ' ' && *at != '\t')) return false;
    for (; at < end && *at != '\n' && *at != '\r'; at++) {
        if (*at == '\\' && at + 1 < end) at++;
        else if (*at == '/') return at[-1] != ' ' && at[-1] != '\t';
    }
    return false;
}

/* `-x`, `!x`, `&x` or an operand. After a prefix operator words like `await` and `copy` are ordinary
   names: `!(await a)` needs its parentheses. */
static AstExpr *parse_operator_expr(Parser *p) {
    SrcLoc loc = tok_loc(p, p->tok);
    if (p->tok.kind == TOK_OP && !p_at_op(p, ".") && !p_at_op(p, "->") && !p_at_op(p, "=")) {
        OpFixity fix = op_fixity(p, p->tok);
        if (fix == FIXITY_PREFIX && p_at_op(p, "&")) {
            p_advance(p);
            AstExpr *e = make_expr(p, EXPR_INOUT, loc);
            e->as.unary.inner = parse_postfix_expr(p);
            return e;
        }
        if (p_at_op(p, "?") || p_at_op(p, "?.")) p_error(p, "expected expression");
        if (fix != FIXITY_PREFIX && begins_spaced_regex(p, p->tok))
            p_error_in(p, p->tok, 1, "regex literal may not start with space; add backslash to escape");
        if (fix != FIXITY_PREFIX) p_error(p, "unary operator cannot be separated from its operand");
        /* Prefix operator (`!`, `-`, `+`, `~`, `...`, `..<`, custom prefix op) */
        if (!enter_depth(p)) return make_expr(p, EXPR_ERROR, loc);
        Token op = p_advance(p);
        AstExpr *e = make_expr(p, EXPR_PREFIX, loc);
        e->as.op_expr.op = p_text(p, op);
        if (p_at_kw(p, KW_TRY) || p_at_kw(p, KW_REPEAT)) p_error(p, "expected expression");
        e->as.op_expr.rhs = parse_operator_expr(p);
        if (p->in_if_config_cond) split_negations(p, e);
        leave_depth(p);
        return e;
    }

    return parse_postfix_expr(p);
}

static const struct { const char *name; char assoc; } standard_groups[GROUP_DECLARED] = {
    [GROUP_ASSIGNMENT]     = {"AssignmentPrecedence", 'r'},
    [GROUP_ARROW]          = {"FunctionArrowPrecedence", 'r'},
    [GROUP_TERNARY]        = {"TernaryPrecedence", 'r'},
    [GROUP_DEFAULT]        = {"DefaultPrecedence", 'n'}, /* unrelated to the groups below */
    [GROUP_OR]             = {"LogicalDisjunctionPrecedence", 'l'},
    [GROUP_AND]            = {"LogicalConjunctionPrecedence", 'l'},
    [GROUP_COMPARISON]     = {"ComparisonPrecedence", 'n'},
    [GROUP_COALESCING]     = {"NilCoalescingPrecedence", 'r'},
    [GROUP_CASTING]        = {"CastingPrecedence", 'n'},
    [GROUP_RANGE]          = {"RangeFormationPrecedence", 'n'},
    [GROUP_ADDITION]       = {"AdditionPrecedence", 'l'},
    [GROUP_MULTIPLICATION] = {"MultiplicationPrecedence", 'l'},
    [GROUP_SHIFT]          = {"BitwiseShiftPrecedence", 'n'},
    [GROUP_UNKNOWN]        = {"", 'n'},
};

/* The group of an operator of the standard library. */
static OpGroup standard_op_group(StrView op) {
    const char a = op.ptr[0], b = op.len > 1 ? op.ptr[1] : '\0';
    if (op.len == 1) {
        switch (a) {
            case '=': return GROUP_ASSIGNMENT;
            case '|': case '^': case '+': case '-': return GROUP_ADDITION;
            case '*': case '/': case '%': case '&': return GROUP_MULTIPLICATION;
            case '<': case '>': return GROUP_COMPARISON;
            default: return GROUP_UNKNOWN;
        }
    }
    if (op.len == 2) {
        switch (a) {
            case '=': return b == '=' ? GROUP_COMPARISON : GROUP_UNKNOWN;
            case '!': return b == '=' ? GROUP_COMPARISON : GROUP_UNKNOWN;
            case '<': case '>': return b == '=' ? GROUP_COMPARISON : b == a ? GROUP_SHIFT : GROUP_UNKNOWN;
            case '~': return b == '=' ? GROUP_COMPARISON : b == '>' ? GROUP_DEFAULT : GROUP_UNKNOWN;
            case '+': case '-': case '*': case '/': case '%': case '^':
                return b == '=' ? GROUP_ASSIGNMENT : GROUP_UNKNOWN;
            case '|': return b == '=' ? GROUP_ASSIGNMENT : b == '|' ? GROUP_OR : GROUP_UNKNOWN;
            case '&':
                switch (b) {
                    case '=': return GROUP_ASSIGNMENT;
                    case '&': return GROUP_AND;
                    case '+': case '-': return GROUP_ADDITION;
                    case '*': case '/': case '%': return GROUP_MULTIPLICATION;
                    default: return GROUP_UNKNOWN;
                }
            case '?': return b == '?' ? GROUP_COALESCING : GROUP_UNKNOWN;
            case '.': /* on vectors */
                return b == '|' || b == '^' ? GROUP_OR : b == '&' ? GROUP_AND
                       : b == '<' || b == '>' ? GROUP_COMPARISON : GROUP_UNKNOWN;
            default: return GROUP_UNKNOWN;
        }
    }
    if (SV_IN(op, "===", "!==", ".==", ".!=", ".<=", ".>=")) return GROUP_COMPARISON;
    if (SV_IN(op, "...", "..<")) return GROUP_RANGE;
    if (SV_IN(op, "&<<", "&>>")) return GROUP_SHIFT;
    if (SV_IN(op, "<<=", ">>=", "&+=", "&-=", "&*=", "&<<=", "&>>=", ".&=", ".|=", ".^=")) return GROUP_ASSIGNMENT;
    return GROUP_UNKNOWN;
}

typedef struct DeclaredOp { StrView op; OpGroup group; } DeclaredOp;

/* Declared infix operators and all precedence groups. Group numbers index `names`, `assocs` and `higher`. */
struct OperatorTable {
    DeclaredOp *ops;    /* hash table; an empty `op` is a free slot */
    uint32_t op_mask;
    uint32_t group_count;
    StrView *names;
    char *assocs;
    bool *assigns;      /* `assignment: true` */
    uint64_t *higher;   /* bit matrix: row `a` has the bits of all groups that bind tighter than `a` */
    uint32_t row_words;
    OpGroup in_effect[GROUP_DECLARED]; /* for `=`, `->`, `? :`, casts and ungrouped operators, which find their
                                          group by name: a declared group may hide the standard one */
    const ParseAvailability *names_of_versions; /* or NULL */
};

static StrView without_version_names(Parser *p, StrView args) {
    const ParseAvailability *names = p->operators ? p->operators->names_of_versions : NULL;
    const char *why = NULL;
    if (names) args = names->expand(names, p->arena, args, &why);
    if (why) p_error(p, why);
    return args;
}

static bool bit_at(const uint64_t *matrix, uint32_t row_words, uint32_t row, uint32_t col) {
    return matrix[(size_t)row * row_words + col / 64] >> (col % 64) & 1;
}

static void set_bit(uint64_t *matrix, uint32_t row_words, uint32_t row, uint32_t col) {
    matrix[(size_t)row * row_words + col / 64] |= 1ull << (col % 64);
}

static DeclaredOp *op_slot(const OperatorTable *t, StrView op) {
    uint32_t i = sv_hash(op) & t->op_mask;
    while (t->ops[i].op.len > 0 && !sv_eq(t->ops[i].op, op)) i = (i + 1) & t->op_mask;
    return &t->ops[i];
}

/* The group of an operator that is part of the language. */
static OpGroup language_group(const Parser *p, OpGroup standard) {
    return p->operators && !p->in_if_config_cond ? p->operators->in_effect[standard] : standard;
}

static OpGroup op_group(const Parser *p, StrView op) {
    if (sv_eq_cstr(op, "=")) return language_group(p, GROUP_ASSIGNMENT);
    /* Conditions of `#if` do not see declared operators */
    const DeclaredOp *declared = p->operators && !p->in_if_config_cond ? op_slot(p->operators, op) : NULL;
    return declared && declared->op.len > 0 ? declared->group : standard_op_group(op);
}

static bool binds_tighter(const Parser *p, OpGroup a, OpGroup b) {
    /* Nearly every operator binds tighter than an assignment, `->` or `? :` */
    if (a == GROUP_UNKNOWN || b == GROUP_UNKNOWN) return b <= GROUP_TERNARY;
    if (a >= GROUP_DECLARED || b >= GROUP_DECLARED) return bit_at(p->operators->higher, p->operators->row_words, b, a);
    return a > b && (b < GROUP_DEFAULT || (a != GROUP_DEFAULT && b != GROUP_DEFAULT));
}

/* In `x a y b z`, which side does `y` belong to? 'l' or 'r', 'n' if the rules leave it open. */
static char fold_side(const Parser *p, OpGroup a, OpGroup b) {
    if (a == b) return p->operators ? p->operators->assocs[a] : standard_groups[a].assoc;
    return binds_tighter(p, a, b) ? 'l' : binds_tighter(p, b, a) ? 'r' : 'n';
}

/* A group unrelated to the bound is within it: it only has to go with its neighbours. */
static bool in_bound(const Parser *p, FoldBound bound, OpGroup g) {
    if (bound.group == GROUP_NONE) return true;
    return g == bound.group ? !bound.strict : fold_side(p, g, bound.group) != 'r';
}

/* An operator between two operands. `? :` brings its middle operand, and a cast its type but no right operand. */
typedef struct InfixOp {
    AstExprKind kind;
    OpGroup group;
    SrcLoc loc;
    StrView text;
    AstExpr *middle;
    AstType *type;
} InfixOp;

/* The infix operator at the current token, or GROUP_NONE if the expression ends here. */
static OpGroup peek_infix(Parser *p, bool in_pattern) {
    if (p_should_abort(p)) return GROUP_NONE;
    if (p->in_if_config_cond && p->if_cond_parens == 0 && (p->tok.flags & TOK_FLAG_AT_BOL)) return GROUP_NONE;
    if (p_at_kw(p, KW_IS) || p_at_kw(p, KW_AS)) return language_group(p, GROUP_CASTING);
    /* `cond ? a : b`, also written `cond ?.a : .b` */
    if ((p_at_op(p, "?") || p_at_op(p, "?.")) && !op_left_bound(p, p->tok)) {
        return language_group(p, GROUP_TERNARY);
    }
    /* A function type used as a value, `(Int) throws -> Void`: the arrow joins two expressions */
    if (p_at_op(p, "->") || p_at_effect(p)) {
        return !p->in_if_config_cond && at_function_arrow(p) ? language_group(p, GROUP_ARROW) : GROUP_NONE;
    }
    if (p->tok.kind != TOK_OP || p_at_op(p, ".") || p_at_op(p, "?.")) return GROUP_NONE;
    if (p_at_op(p, "=")) return in_pattern ? GROUP_NONE : op_group(p, p_text(p, p->tok));
    /* `a +b` is not a binary expression: `+b` starts something new. */
    if (op_fixity(p, p->tok) != FIXITY_INFIX) return GROUP_NONE;
    return op_group(p, p_text(p, p->tok));
}

/* Take the operator that `peek_infix` found. */
static InfixOp take_infix(Parser *p, OpGroup group) {
    InfixOp op = { .kind = EXPR_BINARY, .group = group, .loc = tok_loc(p, p->tok) };
    if (p_at_kw(p, KW_IS) || p_at_kw(p, KW_AS)) {
        op.kind = EXPR_CAST;
        Token kw = p_advance(p);
        op.text = p_text(p, kw);
        char mark = '\0'; /* `as?`, `as!` */
        if (kw.kw == KW_AS && !(p->tok.flags & TOK_FLAG_SPACE_LEFT)) {
            if (p_op_starts_with(p, '?') && !p_at_op(p, "??") && !p_at_op(p, "?.")) mark = '?';
            else if (p_op_starts_with(p, '!') && !p_at_op(p, "!=")) mark = '!';
        }
        if (mark) {
            p_consume_op_char(p, mark);
            op.text = mark == '?' ? sv_from_cstr("as?") : sv_from_cstr("as!");
        }
        op.type = parse_type(p);
        if (p_at_op(p, "...")) p_error(p, "'...' after a type is only allowed in a parameter list");
    } else if (p_at_op(p, "?") || p_at_op(p, "?.")) {
        op.kind = EXPR_TERNARY;
        p_consume_op_char(p, '?');
        op.middle = parse_expr(p);
        p_expect(p, TOK_COLON, "expected ':' in ternary expression");
    } else if (p_at_op(p, "->") || p_at_effect(p)) {
        (void)parse_effects(p, false);
        op.text = p_text(p, p_advance(p));
        if (p_at_kw(p, KW_TRY) || p_at_kw(p, KW_AWAIT) || p_at_effect(p)) {
            p_error(p, "expected expression after '->'");
        }
    } else {
        op.text = p_text(p, p_advance(p));
        if (p->operators ? standard_op_group(op.text) == GROUP_ASSIGNMENT : group == GROUP_ASSIGNMENT) {
            op.kind = EXPR_ASSIGN;
        }
        if (p->in_if_config_cond && p->if_cond_parens == 0 && (p->tok.flags & TOK_FLAG_AT_BOL)) {
            p_error(p, "incomplete condition in conditional compilation directive");
        }
    }
    return op;
}

/* Where the operand of `try`, `await` or `unsafe` is stored in `e`, behind all of them in `try await x`. NULL if there
   is none. The parser first gives these words only the operand next to them. */
static AstExpr **marked_operand(AstExpr *e) {
    AstExpr **operand = NULL;
    for (;; e = *operand) {
        if (e->kind == EXPR_TRY) operand = &e->as.try_expr.expr;
        else if (e->kind == EXPR_AWAIT || e->kind == EXPR_UNSAFE) operand = &e->as.unary.inner;
        else return operand;
    }
}

static AstExpr *make_infix(Parser *p, const InfixOp *op, AstExpr *lhs, AstExpr *rhs, const char *problem) {
    AstExpr **marked = marked_operand(lhs);
    AstExpr *left = marked ? *marked : lhs;
    AstExpr *e = make_expr(p, op->kind, op->loc);
    e->fold_error = problem;
    if (op->kind == EXPR_CAST) {
        e->as.cast.op = op->text;
        e->as.cast.expr = left;
        e->as.cast.type = op->type;
    } else if (op->kind == EXPR_TERNARY) {
        e->as.ternary.cond = left;
        e->as.ternary.then_expr = op->middle;
        e->as.ternary.else_expr = rhs;
    } else {
        e->as.op_expr.op = op->text;
        e->as.op_expr.lhs = left;
        e->as.op_expr.rhs = rhs;
    }
    if (!marked) return e;
    *marked = e; /* `try a + b` is `try (a + b)` */
    return lhs;
}

/* Why nothing says how to group two neighbouring operators. */
static const char *fold_problem(OpGroup a, OpGroup b) {
    if (a == GROUP_UNKNOWN || b == GROUP_UNKNOWN) {
        return "the precedence of an operator next to another one is not known: "
               "it is not declared here, or not clearly";
    }
    return a == b ? "adjacent operators are in non-associative precedence group"
                  : "adjacent operators are in unordered precedence groups";
}

/* `try`, `await` or `unsafe` to the right of an operator: only after an assignment or in `? :`, and only if they
   cover all that follows. */
static const char *marker_problem(const Parser *p, const InfixOp *op, bool at_end) {
    bool assigns = op->kind == EXPR_ASSIGN || op->kind == EXPR_TERNARY || op->group == GROUP_ASSIGNMENT ||
                   (p->operators && p->operators->assigns[op->group]);
    if (!assigns) {
        if (op->group == GROUP_UNKNOWN && at_end) return NULL; /* maybe an assignment */
        return "'try', 'await' and 'unsafe' cannot appear to the right of a non-assignment operator";
    }
    return at_end ? NULL : "'try', 'await' or 'unsafe' following an assignment does not cover everything to its right";
}

/* The operators and operands after `lhs`, as far as `bound` allows. Only neighbours are compared, one pair at a time,
   because precedence groups need not all be related to each other. */
static AstExpr *parse_operators(Parser *p, AstExpr *lhs, FoldBound bound) {
    OpGroup next = peek_infix(p, bound.in_pattern);
    if (next == GROUP_NONE || !in_bound(p, bound, next) || !enter_depth(p)) return lhs;
    bool goes_on = true;
    while (goes_on) {
        InfixOp op = take_infix(p, next);
        AstExpr *rhs = op.kind == EXPR_CAST ? NULL : parse_prefix_expr(p);
        const char *problem = NULL;
        for (;;) {
            next = peek_infix(p, bound.in_pattern);
            goes_on = next != GROUP_NONE && in_bound(p, bound, next);
            char side = !goes_on || op.kind == EXPR_CAST ? 'l' : fold_side(p, op.group, next);
            if (side == 'n') problem = fold_problem(op.group, next);
            if (side != 'r') break;
            /* The operand is the start of a longer one */
            rhs = parse_operators(p, rhs, (FoldBound){ op.group, op.group != next, bound.in_pattern });
        }
        if (!problem && rhs && marked_operand(rhs)) problem = marker_problem(p, &op, next == GROUP_NONE);
        lhs = make_infix(p, &op, lhs, rhs, p->in_if_config_cond ? NULL : problem);
    }
    leave_depth(p);
    return lhs;
}

static AstExpr *parse_expr(Parser *p) {
    if (!enter_depth(p)) return make_expr(p, EXPR_ERROR, tok_loc(p, p->tok));
    AstExpr *e = parse_operators(p, parse_prefix_expr(p), ANY_OPERATOR);
    leave_depth(p);
    return e;
}

/* ---- Conditions & Statements ---- */

static AstStmt *make_stmt(Parser *p, AstStmtKind kind, SrcLoc loc) {
    AstStmt *s = ARENA_ALLOC(p->arena, AstStmt);
    s->kind = kind;
    s->loc = loc;
    return s;
}

/* `x`, `_`, `(a, (b, _))`: could be the pattern of a binding. */
static bool is_name_pattern_expr(const AstExpr *e) {
    if (e->kind != EXPR_TUPLE) return e->kind == EXPR_IDENT || e->kind == EXPR_WILDCARD;
    for (uint32_t i = 0; i < e->as.tuple.elem_count; i++) {
        const AstCallArg *elem = &e->as.tuple.elems[i];
        if (elem->label.len > 0 || !elem->value || !is_name_pattern_expr(elem->value)) return false;
    }
    return true;
}

/* Does the expression start with `name =`? However the operators after it are grouped, it is the first one. */
static bool starts_with_binding(const AstExpr *e) {
    for (const AstExpr *left = e;; e = left) {
        if (e->kind == EXPR_BINARY || e->kind == EXPR_ASSIGN) left = e->as.op_expr.lhs;
        else if (e->kind == EXPR_TERNARY) left = e->as.ternary.cond;
        else if (e->kind == EXPR_CAST) left = e->as.cast.expr;
        else return false;
        if (e->kind == EXPR_ASSIGN && sv_eq_cstr(e->as.op_expr.op, "=") && is_name_pattern_expr(left)) return true;
    }
}

static AstCondition *parse_condition_list(Parser *p, uint32_t *out_count) {
    CondVec conds = {0};
    if (p_at(p, TOK_LBRACE)) p_error(p, "missing condition in statement");
    bool old_tc = p->allow_trailing_closure;
    p->allow_trailing_closure = false;

    for (;;) {
        AstCondition c;
        memset(&c, 0, sizeof(c));
        c.loc = tok_loc(p, p->tok);

        if (p_at(p, TOK_HASH_IDENT) &&
            (sv_eq_cstr(p_text(p, p->tok), "#available") ||
             sv_eq_cstr(p_text(p, p->tok), "#unavailable"))) {
            bool is_unavailable = sv_eq_cstr(p_text(p, p->tok), "#unavailable");
            p_advance(p);
            c.kind = COND_AVAILABILITY;
            c.avail_text = parse_availability_condition(p, is_unavailable);
        } else if (p_at_kw(p, KW_CASE)) {
            p_advance(p);
            c.kind = COND_CASE;
            c.pattern = parse_pattern(p, false);
            if (p_at(p, TOK_COLON)) {
                p_advance(p);
                c.type = parse_type(p);
            }
            p_expect_op(p, "=", "expected '=' in case condition");
            c.expr = parse_expr(p);
        } else if (p_at_kw(p, KW_LET) || p_at_kw(p, KW_VAR)) {
            c.kind = COND_BINDING;
            c.is_var = p_at_kw(p, KW_VAR);
            p_advance(p);
            bool old_lp = p->in_let_pattern;
            p->in_let_pattern = true;
            c.pattern = parse_pattern(p, true);
            p->in_let_pattern = old_lp;
            if (p_at(p, TOK_COLON)) {
                p_advance(p);
                c.type = parse_type(p);
            }
            if (p_at_op(p, "=")) {
                p_advance(p);
                c.expr = parse_expr(p);
            } else if (c.pattern->kind != PAT_IDENT && c.pattern->kind != PAT_ERROR) {
                p_error(p, "unwrap condition requires a valid identifier");
            }
            /* Note: Swift 5.7 `if let x {` has no `=` initializer — valid! */
        } else {
            c.kind = COND_EXPR;
            c.expr = parse_expr(p);
            /* `if let a = b, c = d`: after a binding, `c = d` is a binding that lacks its `let` */
            if (conds.len > 0 && (conds.data[conds.len - 1].kind == COND_BINDING ||
                                  conds.data[conds.len - 1].kind == COND_CASE) &&
                starts_with_binding(c.expr)) {
                p_error(p, "expected 'let', 'var' or 'case' in condition");
            }
        }

        CondVec_push(p->arena, &conds, c);
        if (p_at(p, TOK_COMMA)) {
            p_advance(p);
            continue;
        }
        break;
    }

    p->allow_trailing_closure = old_tc;
    *out_count = conds.len;
    return conds.data;
}

static AstStmt **parse_stmt_block(Parser *p, uint32_t *out_count) {
    StmtVec stmts = {0};
    p->block_end = (SrcLoc){0};
    if (!enter_depth(p)) { *out_count = 0; return NULL; }
    p_expect(p, TOK_LBRACE, "expected '{'");
    bool old_tc = p->allow_trailing_closure; /* off in `if let a = if b { f { 1 } } else { c } { ... }` */
    bool old_sw = p->in_switch_case;
    bool old_vi = p->in_var_init;
    p->allow_trailing_closure = true;
    p->in_switch_case = false;
    p->in_var_init = false;
    DeclCtx old_ctx = p->ctx;
    p->ctx = CTX_LOCAL;
    while (!p_at(p, TOK_RBRACE) && !p_at(p, TOK_EOF) && !p_should_abort(p)) {
        p_reject_stray_semis(p);
        if (p_at(p, TOK_RBRACE) || p_at(p, TOK_EOF)) break;
        uint32_t before = p->tok.start;
        StmtVec_push(p->arena, &stmts, parse_stmt(p));
        if (p->tok.start == before && !p_at(p, TOK_EOF)) p_advance(p);
        p_end_of_item(p, MSG_CONSECUTIVE_STMTS);
    }
    p->ctx = old_ctx;
    p->allow_trailing_closure = old_tc;
    p->in_switch_case = old_sw;
    p->in_var_init = old_vi;
    p->block_end = p_at(p, TOK_RBRACE) ? tok_loc(p, p->tok) : (SrcLoc){0};
    p_expect(p, TOK_RBRACE, "expected '}'");
    leave_depth(p);
    *out_count = stmts.len;
    return stmts.data;
}

static bool p_at_switch_label(const Parser *p) {
    return p_at_kw(p, KW_CASE) || p_at_kw(p, KW_DEFAULT) ||
           (p_at(p, TOK_ATTR) && sv_eq_cstr(p_text(p, p->tok), "@unknown"));
}

/* After a case, does the `#if` at the current token hold further cases, or statements of that case? The first line
   that is no `#if`, `#elseif` or `#else` decides for all its branches. */
static bool if_config_holds_cases(Parser *p) {
    ParserState saved = p_save(p);
    p->silent_speculative = true;
    do skip_directive_line(p);
    while (p_at(p, TOK_HASH_IF) || p_at(p, TOK_HASH_ELSEIF) || p_at(p, TOK_HASH_ELSE));
    if (p_at(p, TOK_ATTR)) (void)parse_attrs(p);
    bool holds_cases = p_at_kw(p, KW_CASE) || p_at_kw(p, KW_DEFAULT);
    p_restore(p, saved);
    return holds_cases;
}

/* An entry of a switch that is no case. A stage that does not know about it meets an unusable pattern, never an
   empty case. */
static AstSwitchCase make_switch_entry(Parser *p, AstStmt *stand_in) {
    AstSwitchCase sc;
    memset(&sc, 0, sizeof(sc));
    sc.loc = stand_in->loc;
    sc.patterns = ARENA_ALLOC_N(p->arena, AstPattern *, 1);
    sc.patterns[0] = make_pat(p, PAT_ERROR, sc.loc);
    sc.where_clauses = ARENA_ALLOC_N(p->arena, AstExpr *, 1);
    sc.pattern_count = 1;
    sc.stmts = ARENA_ALLOC_N(p->arena, AstStmt *, 1);
    sc.stmts[0] = stand_in;
    sc.stmt_count = 1;
    return sc;
}

/* The cases of a `switch`, or of a branch of a `#if` in one. */
static AstSwitchCase *parse_switch_cases(Parser *p, uint32_t *out_count, bool in_branch) {
    SwitchCaseVec cases = {0};
    if (!enter_depth(p)) { *out_count = 0; return NULL; }
    bool old_tc = p->allow_trailing_closure;
    bool old_sw = p->in_switch_case;
    DeclCtx old_ctx = p->ctx;
    p->allow_trailing_closure = true;
    p->in_switch_case = true;
    p->ctx = CTX_LOCAL;
    bool seen_default = false;

    while (!p_at(p, TOK_RBRACE) && !p_at(p, TOK_EOF) && !p_should_abort(p)) {
        p_reject_stray_semis(p);
        if (p_at(p, TOK_RBRACE) || p_at(p, TOK_EOF)) break;

        if (p_at(p, TOK_HASH_IDENT) && SV_IN(p_text(p, p->tok), "#warning", "#error")) {
            check_pound_directive(p);
            AstStmt *st = make_stmt(p, STMT_EXPR, tok_loc(p, p->tok));
            st->as.expr = parse_pound_expr(p);
            AstSwitchCase sc = make_switch_entry(p, st);
            sc.directive = st->as.expr;
            SwitchCaseVec_push(p->arena, &cases, sc);
            continue;
        }
        if (p_at(p, TOK_HASH_IF)) { /* around cases */
            AstSwitchCase sc = make_switch_entry(p, make_unparsed_stmt(p, tok_loc(p, p->tok)));
            sc.if_config = parse_if_config_clauses(p, &sc.if_config_count, IF_CONFIG_CASES);
            SwitchCaseVec_push(p->arena, &cases, sc);
            continue;
        }
        /* Handle `#elseif`/`#else`/`#endif` if called from inside parse_if_config_clauses */
        if (p_at_if_config_boundary(p)) break;

        AstSwitchCase sc;
        memset(&sc, 0, sizeof(sc));
        sc.loc = tok_loc(p, p->tok);
        if (p_at(p, TOK_ATTR) && sv_eq_cstr(p_text(p, p->tok), "@unknown")) {
            p_advance(p);
            sc.is_unknown = true;
        }

        if (seen_default && !in_branch && (p_at_kw(p, KW_DEFAULT) || p_at_kw(p, KW_CASE))) {
            p_error(p, "additional 'case' blocks cannot appear after the 'default' block of a 'switch'");
            seen_default = false; /* report once */
        }
        if (p_at_kw(p, KW_DEFAULT)) {
            p_advance(p);
            seen_default = true;
            sc.is_default = true;
            p_expect(p, TOK_COLON, "expected ':' after 'default'");
        } else if (p_at_kw(p, KW_CASE)) {
            p_advance(p);
            PatVec pats = {0};
            ExprVec wheres = {0};
            bool old_tc = p->allow_trailing_closure;
            p->allow_trailing_closure = true; /* the label ends in `:`, not in a body */
            for (;;) {
                AstPattern *pat = parse_pattern(p, false);
                AstExpr *wh = NULL;
                if (p_at_kw(p, KW_WHERE)) {
                    p_advance(p);
                    wh = parse_expr(p);
                }
                PatVec_push(p->arena, &pats, pat);
                ExprVec_push(p->arena, &wheres, wh);
                if (p_at(p, TOK_COMMA)) { p_advance(p); continue; }
                break;
            }
            p->allow_trailing_closure = old_tc;
            sc.patterns = pats.data;
            sc.where_clauses = wheres.data;
            sc.pattern_count = pats.len;
            p_expect(p, TOK_COLON, "expected ':' after switch case pattern");
        } else {
            p_error(p, "statements inside a switch must be covered by a 'case' or 'default'");
            break;
        }

        StmtVec stmts = {0};
        while (!p_should_abort(p)) {
            p_reject_stray_semis(p);
            if (p_at(p, TOK_RBRACE) || p_at(p, TOK_EOF) || p_at_switch_label(p) || p_at_if_config_boundary(p)) break;
            /* A `#if` with whole cases ends this case and stands next to it */
            if (p_at(p, TOK_HASH_IF) && if_config_holds_cases(p)) break;
            uint32_t before = p->tok.start;
            StmtVec_push(p->arena, &stmts, parse_stmt(p));
            if (p->tok.start == before && !p_at(p, TOK_EOF)) p_advance(p);
            p_end_of_item(p, MSG_CONSECUTIVE_STMTS);
        }
        if (stmts.len == 0 && !p_at(p, TOK_HASH_IF) && !p_at_if_config_boundary(p)) {
            p_error(p, "label in a 'switch' should have at least one executable statement");
        }
        sc.stmts = stmts.data;
        sc.stmt_count = stmts.len;
        SwitchCaseVec_push(p->arena, &cases, sc);
    }

    p->allow_trailing_closure = old_tc;
    p->in_switch_case = old_sw;
    p->ctx = old_ctx;
    leave_depth(p);
    *out_count = cases.len;
    return cases.data;
}

static AstStmt *parse_if_stmt(Parser *p) {
    AstStmt *head = NULL, **link = &head;
    for (uint32_t links = 0;; links++) { /* one round per `else if` */
        if (links > 64 * PARSER_MAX_DEPTH) p_too_deep(p); /* later stages follow the chain recursively */
        AstStmt *s = *link = make_stmt(p, STMT_IF, tok_loc(p, p->tok));
        p_advance(p); /* 'if' */
        s->as.if_stmt.conds = parse_condition_list(p, &s->as.if_stmt.cond_count);
        s->as.if_stmt.then_body = parse_stmt_block(p, &s->as.if_stmt.then_count);
        s->end = p->block_end;
        if (!p_at_kw(p, KW_ELSE)) return head;
        p_advance(p);
        if (!p_at_kw(p, KW_IF)) {
            s->as.if_stmt.else_body = parse_stmt_block(p, &s->as.if_stmt.else_count);
            s->as.if_stmt.else_end = p->block_end;
            if (!s->as.if_stmt.else_count) s->as.if_stmt.else_body = ARENA_ALLOC_N(p->arena, AstStmt *, 1);
            return head;
        }
        link = &s->as.if_stmt.else_if;
    }
}

static AstStmt *parse_switch_stmt(Parser *p) {
    SrcLoc loc = tok_loc(p, p->tok);
    p_advance(p); /* 'switch' */
    AstStmt *s = make_stmt(p, STMT_SWITCH, loc);
    bool old_tc = p->allow_trailing_closure;
    p->allow_trailing_closure = false;
    if (p_at(p, TOK_LBRACE)) p_error(p, "expected expression in 'switch' statement");
    s->as.switch_stmt.subject = parse_expr(p);
    p->allow_trailing_closure = old_tc;
    p_expect(p, TOK_LBRACE, "expected '{' in switch statement");
    s->as.switch_stmt.cases = parse_switch_cases(p, &s->as.switch_stmt.case_count, false);
    p_expect(p, TOK_RBRACE, "expected '}' to close switch statement");
    return s;
}

/* `if c { 1 } else { 2 } as Int` as a statement: the cast turns the statement into an expression.
   In expression position the surrounding operator parser handles the cast itself. */
static AstStmt *finish_stmt_expr(Parser *p, AstStmt *s, AstExprKind kind) {
    if (!p_at_kw(p, KW_AS) || (p->tok.flags & TOK_FLAG_AT_BOL)) return s;
    AstExpr *inner = make_expr(p, kind, s->loc);
    inner->as.stmt_expr.stmt = s;
    AstStmt *es = make_stmt(p, STMT_EXPR, s->loc);
    es->as.expr = parse_operators(p, inner, ANY_OPERATOR);
    return es;
}

/* `file: "name", line: 12)`; consumes tokens, so call it speculatively. */
static bool at_source_location_args(Parser *p) {
    if (!take_attr_label(p, "file") || !p_at(p, TOK_STRING) || (p->tok.flags & TOK_FLAG_RAW_STR)) return false;
    p_advance(p);
    if (!p_at(p, TOK_COMMA)) return false;
    p_advance(p);
    if (!take_attr_label(p, "line") || !p_at(p, TOK_INT) || sv_eq_cstr(p_text(p, p->tok), "0")) return false;
    p_advance(p);
    return p_at(p, TOK_RPAREN);
}

static void check_pound_directive(Parser *p) {
    StrView name = p_text(p, p->tok);
    if (sv_eq_cstr(name, "#line")) {
        p_error(p, "#line directive was renamed to #sourceLocation");
        return;
    }
    ParserState saved = p_save(p);
    if (SV_IN(name, "#warning", "#error")) {
        p_advance(p);
        bool opens = p_at(p, TOK_LPAREN) && !(p->tok.flags & TOK_FLAG_AT_BOL);
        if (opens) p_advance(p);
        bool has_text = opens && p_at(p, TOK_STRING);
        if (has_text) p_advance(p);
        has_text = has_text && p_at(p, TOK_RPAREN);
        p_restore(p, saved);
        if (!has_text) p_error(p, "expected a string literal in parentheses after the directive");
        return;
    }
    if (!sv_eq_cstr(name, "#sourceLocation")) return;
    p_advance(p);
    bool closing = true, well_formed = true;
    if (p_at(p, TOK_LPAREN)) {
        p_advance(p);
        closing = p_at(p, TOK_RPAREN);
        well_formed = closing || at_source_location_args(p);
    }
    p_restore(p, saved);
    if (!well_formed) {
        p_error(p, "expected 'file:' and 'line:' in #sourceLocation directive");
    } else if (closing && !p->source_location_open) {
        p_error(p, "parameterless closing #sourceLocation() directive without prior opening directive");
    }
    p->source_location_open = !closing;
}

/* `yield x`, `then x`, `discard self`: contextual words that head a statement when an operand follows.
   `using nonisolated` / `using @MainActor` sets the default isolation of a file. */
static bool at_word_stmt(Parser *p) {
    if (p->tok.kind != TOK_IDENT || p->tok.kw != KW_NONE) return false;
    StrView s = p_text(p, p->tok);
    if (sv_eq_cstr(s, "yield") || sv_eq_cstr(s, "then") || sv_eq_cstr(s, "discard")) {
        return next_token_starts_operand(p);
    }
    if (p->ctx == CTX_FILE && sv_eq_cstr(s, "using")) {
        ParserState saved = p_save(p);
        p_advance(p);
        bool yes = (p_at_kw(p, KW_NONISOLATED) ||
                    (p_at(p, TOK_ATTR) && sv_eq_cstr(p_text(p, p->tok), "@MainActor"))) &&
                   !(p->tok.flags & TOK_FLAG_AT_BOL);
        p_restore(p, saved);
        return yes;
    }
    return false;
}

static bool at_label(Parser *p) {
    ParserState saved = p_save(p);
    p_advance(p);
    bool yes = p_at(p, TOK_COLON);
    p_restore(p, saved);
    return yes;
}

/* The value of a `return` may be on the next line, unless that line starts a statement or declaration. */
static bool next_line_continues_return(Parser *p) {
    if (p_at_kw(p, KW_DO)) return false;
    if (p_at_kw(p, KW_REPEAT)) { /* a loop, or `repeat each x` */
        ParserState saved = p_save(p);
        p_advance(p);
        bool is_loop = p_at(p, TOK_LBRACE);
        p_restore(p, saved);
        return !is_loop;
    }
    if (p_at(p, TOK_IDENT)) {
        bool is_expr_word = !is_reserved_keyword(p->tok.kw) || is_expr_keyword(p->tok.kw);
        return (is_expr_word || p_at_kw(p, KW_IF) || p_at_kw(p, KW_SWITCH)) && !is_decl_start(p) &&
               !at_word_stmt(p) && !at_label(p);
    }
    if (p_at(p, TOK_HASH_IDENT)) {
        return !is_line_directive(p_text(p, p->tok)) && !sv_eq_cstr(p_text(p, p->tok), "#line");
    }
    return !p_at(p, TOK_HASH_IF) && !p_at(p, TOK_ATTR) && !p_at(p, TOK_RPAREN) && !p_at(p, TOK_RBRACKET) &&
           !p_at(p, TOK_COMMA) && !p_at(p, TOK_COLON);
}

static AstStmt *parse_stmt(Parser *p) {
    if (!enter_depth(p)) return make_stmt(p, STMT_ERROR, tok_loc(p, p->tok));
    p_skip_semis(p);
    SrcLoc loc = tok_loc(p, p->tok);

    /* Labeled statement: `outer: for ...` / `while` / `repeat` / `do` / `switch` / `if` */
    if (is_ident_like(p->tok) && !p_at_reserved(p)) {
        ParserState saved = p_save(p);
        Token lbl = p_advance(p);
        if (p_at(p, TOK_COLON)) {
            p_advance(p);
            if (p_at_kw(p, KW_FOR) || p_at_kw(p, KW_WHILE) || p_at_kw(p, KW_REPEAT) ||
                p_at_kw(p, KW_DO) || p_at_kw(p, KW_SWITCH) || p_at_kw(p, KW_IF)) {
                AstStmt *ls = make_stmt(p, STMT_LABELED, loc);
                ls->as.labeled.label = make_ident(p, lbl);
                ls->as.labeled.stmt = parse_stmt(p);
                leave_depth(p);
                return ls;
            }
        }
        p_restore(p, saved);
    }

    if (p_at(p, TOK_HASH_IF)) {
        AstStmt *s = make_stmt(p, STMT_IF_CONFIG, loc);
        s->as.if_config.clauses = parse_if_config_clauses(p, &s->as.if_config.clause_count, IF_CONFIG_STMTS);
        leave_depth(p);
        return s;
    }

    if (p_at_kw(p, KW_IF)) {
        AstStmt *s = finish_stmt_expr(p, parse_if_stmt(p), EXPR_IF);
        leave_depth(p);
        return s;
    }

    if (p_at_kw(p, KW_GUARD)) {
        p_advance(p);
        AstStmt *s = make_stmt(p, STMT_GUARD, loc);
        s->as.if_stmt.conds = parse_condition_list(p, &s->as.if_stmt.cond_count);
        if (!p_at_kw(p, KW_ELSE)) {
            p_error(p, "expected 'else' in guard statement");
        } else {
            p_advance(p);
            s->as.if_stmt.else_body = parse_stmt_block(p, &s->as.if_stmt.else_count);
            s->as.if_stmt.else_end = p->block_end;
        }
        leave_depth(p);
        return s;
    }

    if (p_at_kw(p, KW_SWITCH)) {
        AstStmt *s = finish_stmt_expr(p, parse_switch_stmt(p), EXPR_SWITCH);
        leave_depth(p);
        return s;
    }

    if (p_at_kw(p, KW_FOR)) {
        p_advance(p);
        AstStmt *s = make_stmt(p, STMT_FOR_IN, loc);
        if (p_at_kw(p, KW_TRY)) { s->as.for_in.is_try = true; p_advance(p); }
        if (p_at_kw(p, KW_AWAIT)) { s->as.for_in.is_await = true; p_advance(p); }
        if (p_at_kw(p, KW_UNSAFE)) {
            ParserState saved = p_save(p);
            p_advance(p);
            if (p_at_kw(p, KW_IN) || p_at(p, TOK_COLON)) p_restore(p, saved); /* a variable named `unsafe` */
            else s->as.for_in.is_unsafe = true;
        }
        if (p_at_kw(p, KW_CASE)) { s->as.for_in.is_case = true; p_advance(p); }
        if (!s->as.for_in.is_case && p_at_kw(p, KW_LET)) {
            p_error(p, "'let' pattern cannot appear nested in an already immutable context");
        }
        s->as.for_in.pattern = parse_pattern(p, !s->as.for_in.is_case);
        if (!s->as.for_in.is_case) check_irrefutable_pattern(p, s->as.for_in.pattern);
        if (p_at(p, TOK_COLON)) {
            p_advance(p);
            s->as.for_in.type = parse_type(p);
        }
        if (!p_at_kw(p, KW_IN)) {
            p_error(p, "expected 'in' in for-in loop");
        } else {
            p_advance(p);
        }
        bool old_tc = p->allow_trailing_closure;
        p->allow_trailing_closure = false;
        if (p_at(p, TOK_LBRACE)) p_error(p, "expected Sequence expression for for-each loop");
        s->as.for_in.sequence = parse_expr(p);
        if (p_at_kw(p, KW_WHERE)) {
            p_advance(p);
            s->as.for_in.where_expr = parse_expr(p);
        }
        p->allow_trailing_closure = old_tc;
        s->as.for_in.body = parse_stmt_block(p, &s->as.for_in.body_count);
        s->end = p->block_end;
        leave_depth(p);
        return s;
    }

    if (p_at_kw(p, KW_WHILE)) {
        p_advance(p);
        AstStmt *s = make_stmt(p, STMT_WHILE, loc);
        s->as.while_stmt.conds = parse_condition_list(p, &s->as.while_stmt.cond_count);
        s->as.while_stmt.body = parse_stmt_block(p, &s->as.while_stmt.body_count);
        s->end = p->block_end;
        leave_depth(p);
        return s;
    }

    if (p_at_kw(p, KW_REPEAT)) {
        ParserState saved = p_save(p);
        p_advance(p);
        if (p_at(p, TOK_LBRACE)) {
            AstStmt *s = make_stmt(p, STMT_REPEAT_WHILE, loc);
            s->as.repeat_while.body = parse_stmt_block(p, &s->as.repeat_while.body_count);
            s->end = p->block_end;
            if (p_at_kw(p, KW_WHILE)) {
                p_advance(p);
                if (p_at(p, TOK_LBRACE)) p_error(p, "missing condition in 'while' statement");
                s->as.repeat_while.cond = parse_expr(p);
            } else {
                p_error(p, "expected 'while' after repeat block");
            }
            leave_depth(p);
            return s;
        }
        p_restore(p, saved);
    }

    if (p_at_kw(p, KW_DO)) {
        p_advance(p);
        AstStmt *s = make_stmt(p, STMT_DO, loc);
        bool has_throws = p_at_kw(p, KW_THROWS);
        if (has_throws) {
            bool t = false, rt = false;
            s->as.do_stmt.throws_type = parse_throws_clause(p, &t, &rt);
        }
        s->as.do_stmt.body = parse_stmt_block(p, &s->as.do_stmt.body_count);
        s->end = p->block_end;
        CatchVec catches = {0};
        while (p_at_kw(p, KW_CATCH)) {
            AstCatchClause cc;
            memset(&cc, 0, sizeof(cc));
            cc.loc = tok_loc(p, p->tok);
            p_advance(p);
            if (!p_at(p, TOK_LBRACE)) {
                PatVec pats = {0};
                ExprVec wheres = {0};
                for (;;) {
                    AstPattern *pat = NULL;
                    AstExpr *wh = NULL;
                    if (p_at_kw(p, KW_WHERE)) {
                        p_advance(p);
                        bool old_tc = p->allow_trailing_closure;
                        p->allow_trailing_closure = false;
                        wh = parse_expr(p);
                        p->allow_trailing_closure = old_tc;
                    } else {
                        bool old_pat_tc = p->allow_trailing_closure;
                        p->allow_trailing_closure = false;
                        pat = parse_pattern(p, false);
                        p->allow_trailing_closure = old_pat_tc;
                        if (p_at_kw(p, KW_WHERE)) {
                            p_advance(p);
                            bool old_tc = p->allow_trailing_closure;
                            p->allow_trailing_closure = false;
                            wh = parse_expr(p);
                            p->allow_trailing_closure = old_tc;
                        }
                    }
                    PatVec_push(p->arena, &pats, pat);
                    ExprVec_push(p->arena, &wheres, wh);
                    if (p_at(p, TOK_COMMA)) { p_advance(p); continue; }
                    break;
                }
                cc.patterns = pats.data;
                cc.where_clauses = wheres.data;
                cc.pattern_count = pats.len;
            }
            cc.brace = tok_loc(p, p->tok);
            cc.body = parse_stmt_block(p, &cc.body_count);
            CatchVec_push(p->arena, &catches, cc);
        }
        if (has_throws && catches.len == 0) {
            p_error(p, "a 'do' statement with a 'throws' clause must have at least one 'catch'");
        }
        s->as.do_stmt.catches = catches.data;
        s->as.do_stmt.catch_count = catches.len;
        leave_depth(p);
        return s;
    }

    if (p_at_kw(p, KW_DEFER)) {
        p_advance(p);
        AstStmt *s = make_stmt(p, STMT_DEFER, loc);
        s->as.block.body = parse_stmt_block(p, &s->as.block.body_count);
        s->end = p->block_end;
        leave_depth(p);
        return s;
    }

    if (p_at_kw(p, KW_RETURN)) {
        p_advance(p);
        AstStmt *s = make_stmt(p, STMT_RETURN, loc);
        if (!p_at(p, TOK_RBRACE) && !p_at(p, TOK_SEMI) && !p_at(p, TOK_EOF) &&
            !p_at(p, TOK_HASH_ELSEIF) && !p_at(p, TOK_HASH_ELSE) && !p_at(p, TOK_HASH_ENDIF) &&
            (!(p->tok.flags & TOK_FLAG_AT_BOL) || next_line_continues_return(p)) &&
            !(p->in_switch_case && (p_at_kw(p, KW_CASE) || p_at_kw(p, KW_DEFAULT)))) {
            s->as.expr = parse_expr(p);
        }
        leave_depth(p);
        return s;
    }

    if (p_at_kw(p, KW_THROW)) {
        p_advance(p);
        AstStmt *s = make_stmt(p, STMT_THROW, loc);
        s->as.expr = parse_expr(p);
        leave_depth(p);
        return s;
    }

    if (p_at_kw(p, KW_BREAK)) {
        p_advance(p);
        AstStmt *s = make_stmt(p, STMT_BREAK, loc);
        if (!(p->tok.flags & TOK_FLAG_AT_BOL) && is_ident_like(p->tok) && !p_at_reserved(p)) {
            s->as.label = make_ident(p, p_advance(p));
        }
        leave_depth(p);
        return s;
    }

    if (p_at_kw(p, KW_CONTINUE)) {
        p_advance(p);
        AstStmt *s = make_stmt(p, STMT_CONTINUE, loc);
        if (!(p->tok.flags & TOK_FLAG_AT_BOL) && is_ident_like(p->tok) && !p_at_reserved(p)) {
            s->as.label = make_ident(p, p_advance(p));
        }
        leave_depth(p);
        return s;
    }

    if (p_at_kw(p, KW_FALLTHROUGH)) {
        p_advance(p);
        AstStmt *s = make_stmt(p, STMT_FALLTHROUGH, loc);
        leave_depth(p);
        return s;
    }

    /* `async let x = ...` local binding */
    if (p_at_kw(p, KW_ASYNC)) {
        ParserState saved = p_save(p);
        p_advance(p);
        if (p_at_kw(p, KW_LET) || p_at_kw(p, KW_VAR)) {
            bool is_let = p_at_kw(p, KW_LET);
            p_advance(p);
            AstAttrList empty = {0};
            AstDecl *d = parse_var_decl(p, empty, MOD_ASYNC, loc, is_let);
            AstStmt *s = make_stmt(p, STMT_DECL, loc);
            s->as.decl = d;
            leave_depth(p);
            return s;
        }
        p_restore(p, saved);
    }

    /* Reference binding `inout x = y`: kept as a word expression, no meaning is attached here */
    if (p_at_kw(p, KW_INOUT) && next_token_starts_operand(p)) {
        AstStmt *s = make_stmt(p, STMT_EXPR, loc);
        s->as.expr = parse_word_operand_expr(p);
        leave_depth(p);
        return s;
    }

    /* Declaration inside function body */
    if (is_decl_start(p) && !p_at_kw(p, KW_CASE)) {
        AstDecl *d = parse_decl(p, false);
        AstStmt *s = make_stmt(p, STMT_DECL, loc);
        s->as.decl = d;
        leave_depth(p);
        return s;
    }

    if (at_word_stmt(p)) {
        AstStmt *s = make_stmt(p, STMT_EXPR, loc);
        s->as.expr = parse_word_operand_expr(p);
        leave_depth(p);
        return s;
    }

    if (p_at(p, TOK_ATTR)) {
        ParserState saved = p_save(p);
        AstAttrList attrs = parse_attrs(p);
        if (p_at_if_config_boundary(p)) {
            AstStmt *s = make_stmt(p, STMT_DECL, loc);
            s->as.decl = make_unparsed_branch(p, loc);
            s->as.decl->attrs = attrs;
            leave_depth(p);
            return s;
        }
        p_restore(p, saved);
        p_error(p, "expected declaration");
    }
    /* Expression statement */
    bool is_directive = p_at(p, TOK_HASH_IDENT) && is_line_directive(p_text(p, p->tok));
    if (p_at(p, TOK_HASH_IDENT)) check_pound_directive(p);
    AstStmt *s = make_stmt(p, STMT_EXPR, loc);
    s->as.expr = is_directive ? parse_pound_expr(p) : parse_expr(p);
    leave_depth(p);
    return s;
}

/* ---- Declarations ---- */

static AstDecl *make_decl(Parser *p, AstDeclKind kind, SrcLoc loc, AstAttrList attrs, uint64_t mods) {
    AstDecl *d = ARENA_ALLOC(p->arena, AstDecl);
    d->kind = kind;
    d->loc = loc;
    d->attrs = attrs;
    d->mods = mods;
    return d;
}

static void parse_generic_params(Parser *p, AstGenericClause *gc) {
    parse_generic_params_impl(p, gc, false);
}

/* A generic parameter's constraint starts with a name, `Any` or `~`: not `[Int]`, `(P)`, `Self`, `@A P`. */
static bool p_at_generic_constraint(const Parser *p) {
    return (is_ident_like(p->tok) && !p_at_reserved(p)) || p_at_kw(p, KW_ANY_UPPER) || p_op_starts_with(p, '~');
}

/* `protocol P<A, B>`: the primary associated types are plain names. */
static void parse_primary_associated_types(Parser *p, AstGenericClause *gc) {
    GParamVec params = {0};
    p_consume_op_char(p, '<');
    while (!p_at(p, TOK_EOF) && !p_op_starts_with(p, '>')) {
        AstGenericParam gp;
        memset(&gp, 0, sizeof(gp));
        gp.name = parse_plain_name(p);
        GParamVec_push(p->arena, &params, gp);
        if (!p_at(p, TOK_COMMA)) break;
        p_advance(p);
    }
    if (params.len == 0) p_error(p, "expected an identifier to name primary associated type");
    if (p_op_starts_with(p, '>')) {
        p_consume_op_char(p, '>');
    } else {
        p_error(p, "expected '>' to complete primary associated type list");
    }
    gc->params = params.data;
    gc->param_count = params.len;
}

static void parse_generic_params_impl(Parser *p, AstGenericClause *gc, bool allow_where) {
    memset(gc, 0, sizeof(*gc));
    if (!p_op_starts_with(p, '<')) return;
    p_consume_op_char(p, '<');
    GParamVec params = {0};
    while (!p_at(p, TOK_EOF) && !p_op_starts_with(p, '>') && !p_should_abort(p)) {
        AstGenericParam gp;
        memset(&gp, 0, sizeof(gp));
        gp.attrs = parse_attrs(p);
        if (p_at_kw(p, KW_EACH)) {
            gp.is_pack = true;
            p_advance(p);
        } else if (p_at_kw(p, KW_LET)) {
            /* SE-0452: generic value parameter `<let N: Int>` */
            gp.is_value = true;
            p_advance(p);
        }
        gp.name = parse_plain_name(p);
        if (p_at(p, TOK_COLON)) {
            p_advance(p);
            if (p_op_starts_with(p, '~')) gp.is_suppressed = true;
            if (!p_at_generic_constraint(p)) {
                p_error(p, "expected a class type or protocol-constrained type in generic parameter");
            }
            gp.constraint = parse_type(p);
        }
        GParamVec_push(p->arena, &params, gp);
        if (p_at(p, TOK_COMMA)) { p_advance(p); continue; }
        break;
    }
    if (params.len == 0) p_error(p, "expected an identifier to name generic parameter");
    if (p_at_kw(p, KW_WHERE)) {
        if (!allow_where) p_error(p, "'where' clause must follow the declaration, not its generic parameters");
        /* Named opaque result types allow inline `where` inside `<R: Collection where ...>` */
        parse_where_clause(p, &gc->where);
    }
    if (p_op_starts_with(p, '>')) {
        p_consume_op_char(p, '>');
    } else {
        p_error(p, "expected '>' to close generic parameter list");
    }
    gc->params = params.data;
    gc->param_count = params.len;
}

/* SE-0452: either side of a same-type requirement may be an integer, `where N == 2`, `where -2 == N`. */
static AstType *parse_requirement_operand(Parser *p) {
    Token first = p->tok;
    if (p_at_op(p, "-")) {
        ParserState saved = p_save(p);
        p_advance(p);
        if (!p_at(p, TOK_INT)) p_restore(p, saved);
    }
    if (!p_at(p, TOK_INT)) return parse_type(p);
    Token value = p_advance(p);
    AstType *t = make_type(p, TYPE_NAMED, tok_loc(p, first));
    t->as.named.name.loc = tok_loc(p, first);
    t->as.named.name.name = sv_make(p->lex.src + first.start, value.start + value.len - first.start);
    return t;
}

static void parse_where_clause(Parser *p, AstWhereClause *wc) {
    memset(wc, 0, sizeof(*wc));
    if (!p_at_kw(p, KW_WHERE)) return;
    p_advance(p);
    GReqVec reqs = {0};
    for (;;) {
        AstGenericReq req;
        memset(&req, 0, sizeof(req));
        req.lhs = parse_requirement_operand(p);
        if (p_at(p, TOK_COLON)) {
            req.kind = REQ_CONFORM;
            p_advance(p);
            req.rhs = parse_type(p);
        } else if (p_at_op(p, "==")) {
            req.kind = REQ_SAME_TYPE;
            p_advance(p);
            req.rhs = parse_requirement_operand(p);
        } else {
            p_error(p, "expected ':' or '==' in where clause");
            break;
        }
        GReqVec_push(p->arena, &reqs, req);
        if (p_at(p, TOK_COMMA)) { p_advance(p); continue; }
        break;
    }
    wc->reqs = reqs.data;
    wc->req_count = reqs.len;
}

static AstType **parse_inheritance_clause(Parser *p, uint32_t *out_count, bool is_protocol) {
    if (!p_at(p, TOK_COLON)) {
        *out_count = 0;
        return NULL;
    }
    p_advance(p);
    TypeVec v = {0};
    for (;;) {
        /* Normalize before lookup so the keyword and its modern spelling
         * follow the same shadowing rules. Keep the original location. */
        if (p_at_kw(p, KW_CLASS)) {
            if (!is_protocol) p_error(p, "'class' constraint can only appear on protocol declarations");
            else if (v.len > 0) p_error(p, "'class' must come first in the requirement list");
            Token ct = p_advance(p);
            AstType *t = make_type(p, TYPE_NAMED, tok_loc(p, ct));
            t->as.named.name = make_ident(p, ct);
            t->as.named.name.name = sv_from_cstr("AnyObject");
            TypeVec_push(p->arena, &v, t);
        } else {
            /* `struct S: nonisolated P`: only here does `nonisolated` go before any type */
            Token word = p->tok;
            bool is_isolation = p_at_kw(p, KW_NONISOLATED);
            if (is_isolation) p_advance(p);
            AstType *t = parse_type(p);
            if (is_isolation) t = with_specifier(p, word, tok_loc(p, word), t);
            TypeVec_push(p->arena, &v, t);
        }
        if (p_at(p, TOK_COMMA)) { p_advance(p); continue; }
        break;
    }
    *out_count = v.len;
    return v.data;
}

static bool attrs_contain(AstAttrList attrs, const char *name) {
    for (uint32_t i = 0; i < attrs.count; i++) {
        if (sv_eq_cstr(attrs.items[i].name, name)) return true;
    }
    return false;
}

static AstExpr *parse_default(Parser *p) {
    AstExpr *e = parse_expr(p);
    if (e && e->kind == EXPR_POUND_EXPR) e->as.pound.is_default = true;
    return e;
}

static AstParam *parse_param_list(Parser *p, uint32_t *out_count) {
    ParamVec params = {0};
    p_expect(p, TOK_LPAREN, "expected '(' for parameter list");
    while (!p_at(p, TOK_RPAREN) && !p_at(p, TOK_EOF)) {
        AstParam param;
        memset(&param, 0, sizeof(param));
        Token word = {0}; /* the specifier of `isolated label name: T` */
        bool has_word = false;
        param.attrs = parse_attrs(p);
        if (attrs_contain(param.attrs, "@constInitialized")) {
            p_error(p, "@constInitialized may only be used on 'var' declarations");
        }
        if (tok_can_be_arg_label(p->tok)) {
            if (p_at_kw(p, KW_INOUT)) {
                p_error(p, "'inout' before a parameter name is not allowed, "
                           "place it before the parameter type instead");
            }
            Token first = p_advance(p);
            if (is_param_specifier_word(p, first) && tok_can_be_arg_label(p->tok)) {
                /* `isolated label name: T` means `label name: isolated T`; with only one name `isolated` is the label */
                ParserState saved = p_save(p);
                Token label = p_advance(p);
                bool two_names = tok_can_be_arg_label(p->tok);
                if (two_names && (first.kw == KW_BORROWING || first.kw == KW_CONSUMING ||
                                  is_under_decl_modifier(p_text(p, first)))) {
                    p_error(p, "ownership specifier before a parameter name is not allowed, "
                               "place it before the parameter type instead");
                }
                if (two_names) {
                    word = first;
                    has_word = true;
                    first = label;
                } else {
                    p_restore(p, saved);
                }
            }
            if (tok_can_be_arg_label(p->tok)) {
                if (p_at_kw(p, KW_INOUT)) p_error(p, "expected parameter name followed by ':'");
                param.label = label_text(p, first);
                param.name = make_ident(p, p_advance(p));
            } else {
                param.label = label_text(p, first);
                param.name = make_ident(p, first);
            }
        } else {
            p_error(p, "expected parameter name followed by ':'");
        }
        p_expect(p, TOK_COLON, "expected ':' in parameter declaration");
        param.type = parse_type(p);
        if (has_word) param.type = with_specifier(p, word, param.type->loc, param.type);
        if (p_at_op(p, "...")) {
            param.is_variadic = true;
            p_advance(p);
        }
        if (p_at_op(p, "=")) {
            p_advance(p);
            param.default_val = parse_default(p);
        }
        ParamVec_push(p->arena, &params, param);
        if (p_at(p, TOK_COMMA)) { p_advance(p); continue; }
        break;
    }
    p_expect(p, TOK_RPAREN, "expected ')' to close parameter list");
    *out_count = params.len;
    return params.data;
}

/* Functions, initializers and subscripts required by a protocol cannot supply default arguments. Interfaces of
   Objective-C protocols do list them. */
static void check_protocol_defaults(Parser *p, const AstDecl *d) {
    if (p->ctx != CTX_PROTOCOL || p->is_interface) return;
    for (uint32_t i = 0; i < d->as.func_decl.param_count; i++) {
        if (d->as.func_decl.params[i].default_val) {
            p_error(p, "default argument not permitted in a protocol requirement");
        }
    }
}

static bool is_accessor_keyword(Token t) {
    if (t.kind != TOK_IDENT) return false;
    switch (t.kw) {
        case KW_GET: case KW_SET: case KW_WILLSET: case KW_DIDSET:
        case KW_MODIFY: case KW_READ: case KW_INIT:
            return true;
        default:
            return false;
    }
}

/* Accessor introducers. `read` and `modify` are only accessors after another accessor,
   because on their own they are indistinguishable from a call with a trailing closure. */
static bool at_accessor_word(Parser *p, bool after_accessor) {
    if (is_accessor_keyword(p->tok)) return true;
    if (p->tok.kind != TOK_IDENT) return false;
    StrView s = p_text(p, p->tok);
    if (SV_IN(s, "unsafeAddress", "unsafeMutableAddress", "borrow", "mutate")) return true;
    return after_accessor && SV_IN(s, "read", "modify");
}

/* The only modifiers an accessor takes, at most one of them. */
static uint64_t parse_accessor_modifier(Parser *p) {
    uint64_t mod = 0;
    if (p_at_kw(p, KW_MUTATING)) mod = MOD_MUTATING;
    else if (p_at_kw(p, KW_NONMUTATING)) mod = MOD_NONMUTATING;
    else if (p_at_kw(p, KW_BORROWING)) mod = MOD_BORROWING;
    else if (p_at_kw(p, KW_CONSUMING) ||
             (p_at(p, TOK_IDENT) && sv_eq_cstr(p_text(p, p->tok), "__consuming"))) mod = MOD_CONSUMING;
    if (mod) p_advance(p);
    return mod;
}

/* An accessor word that starts the block is never an expression: `{ get.x }` is a malformed getter. */
static bool probe_accessor_block(Parser *p) {
    if (!p_at(p, TOK_LBRACE)) return false;
    ParserState saved = p_save(p);
    p->silent_speculative = true;
    p_advance(p); /* '{' */
    if (p_at(p, TOK_RBRACE)) { p_restore(p, saved); return true; }
    (void)parse_attrs(p);
    (void)parse_accessor_modifier(p);
    bool ok = at_accessor_word(p, false);
    p_restore(p, saved);
    return ok;
}

/* After an initializer the block holds accessors only when it starts with an observer or an init
   accessor: `var x = foo { didSet {} }`. Any other block, `var x = foo { get() }` included, is a
   trailing closure. */
static bool probe_accessor_after_init(Parser *p) {
    ParserState saved = p_save(p);
    p->silent_speculative = true;
    p_advance(p); /* '{' */
    (void)parse_attrs(p);
    bool ok = p_at_kw(p, KW_WILLSET) || p_at_kw(p, KW_DIDSET) || p_at_kw(p, KW_INIT);
    p_restore(p, saved);
    return ok;
}

enum {
    ACC_GET = 1u << 0, ACC_SET = 1u << 1, ACC_WILLSET = 1u << 2, ACC_DIDSET = 1u << 3,
    ACC_READ = 1u << 4, ACC_MODIFY = 1u << 5, ACC_INIT = 1u << 6,
    ACC_ADDRESS = 1u << 7, ACC_MUTABLE_ADDRESS = 1u << 8,
    ACC_BORROW = 1u << 9, ACC_MUTATE = 1u << 10,
    ACC_READERS = ACC_GET | ACC_READ | ACC_ADDRESS | ACC_BORROW,
    ACC_WRITERS = ACC_SET | ACC_MODIFY | ACC_MUTABLE_ADDRESS | ACC_MUTATE,
    ACC_OBSERVERS = ACC_WILLSET | ACC_DIDSET,
};

static uint32_t accessor_bit(StrView kind) {
    static const struct { const char *name; uint32_t bit; } table[] = {
        {"get", ACC_GET}, {"set", ACC_SET}, {"willSet", ACC_WILLSET}, {"didSet", ACC_DIDSET},
        {"_read", ACC_READ}, {"read", ACC_READ}, {"borrow", ACC_BORROW},
        {"_modify", ACC_MODIFY}, {"modify", ACC_MODIFY}, {"mutate", ACC_MUTATE},
        {"init", ACC_INIT},
        {"unsafeAddress", ACC_ADDRESS}, {"unsafeMutableAddress", ACC_MUTABLE_ADDRESS},
    };
    for (size_t i = 0; i < sizeof(table) / sizeof(table[0]); i++) {
        if (sv_eq_cstr(kind, table[i].name)) return table[i].bit;
    }
    return 0;
}

static uint32_t accessor_mask(const AstAccessor *accs, uint32_t count) {
    uint32_t mask = 0;
    for (uint32_t i = 0; i < count; i++) mask |= accessor_bit(accs[i].kind);
    return mask;
}

/* Rules about which accessors may appear together. */
static void check_accessor_set(Parser *p, const AstAccessor *accs, uint32_t count, bool is_subscript) {
    bool in_protocol = p->ctx == CTX_PROTOCOL;
    uint32_t seen = 0;
    bool getter_has_effects = false;
    for (uint32_t i = 0; i < count; i++) {
        uint32_t bit = accessor_bit(accs[i].kind);
        if (seen & bit) p_error(p, "variable already has this accessor");
        seen |= bit;
        if (accs[i].is_async || accs[i].is_throws) {
            if (bit == ACC_GET) getter_has_effects = true;
            else p_error(p, "only 'get' accessors can be 'async' or 'throws'");
        }
        if (in_protocol) {
            if (!(bit & (ACC_GET | ACC_SET | ACC_BORROW | ACC_MUTATE))) {
                p_error(p, "expected 'get' or 'set' in a protocol property");
            }
            if (accs[i].param_name.name.len) p_error(p, "protocol accessors cannot have a parameter name");
            if (accs[i].has_body) p_error(p, "protocol accessors cannot have a default implementation");
        } else if (!accs[i].has_body && !p->is_interface && !attrs_contain(accs[i].attrs, "@_silgen_name")) {
            p_error(p, "expected '{' to start accessor definition");
        }
    }
    if (is_subscript && (seen & (ACC_OBSERVERS | ACC_INIT))) {
        p_error(p, "accessor is not allowed in subscripts");
    }
    if ((seen & (ACC_WRITERS | ACC_INIT)) && !(seen & ACC_READERS)) {
        p_error(p, "variable with a setter must also have a getter");
    }
    uint32_t readers = seen & ACC_READERS;
    if (readers & (readers - 1)) p_error(p, "variable cannot provide more than one kind of getter");
    if ((seen & ACC_MUTABLE_ADDRESS) && (seen & (ACC_SET | ACC_MODIFY))) {
        p_error(p, "variable cannot provide more than one kind of setter");
    }
    if (seen & ((seen & ACC_BORROW) ? ACC_WRITERS & ~ACC_MUTATE : ACC_MUTATE)) {
        p_error(p, "'borrow' and 'mutate' accessors can only be combined with each other");
    }
    if ((seen & (ACC_BORROW | ACC_MUTATE)) && (p->ctx == CTX_FILE || p->ctx == CTX_LOCAL)) {
        p_error(p, "'borrow' and 'mutate' accessors are only allowed in type members");
    }
    if (in_protocol && is_subscript && count == 0) p_error(p, "subscript declarations must have a getter");
    if (getter_has_effects && (seen & ACC_WRITERS)) {
        p_error(p, "setter is not allowed with a getter that is 'async' or 'throws'");
    }
}

static bool parse_accessor_or_body(Parser *p, AstAccessor **out_acc, uint32_t *out_acc_count,
                                   AstStmt ***out_body, uint32_t *out_body_count, bool *out_has_body,
                                   bool is_subscript) {
    *out_acc = NULL;
    *out_acc_count = 0;
    *out_body = NULL;
    *out_body_count = 0;
    *out_has_body = false;
    if (!p_at(p, TOK_LBRACE)) return false;
    *out_has_body = true;
    bool old_cp = p->closure_has_params;
    p->closure_has_params = false; /* an accessor is not part of the closure around it */

    if (probe_accessor_block(p)) {
        AccessorVec accs = {0};
        p_advance(p); /* '{' */
        while (!p_at(p, TOK_RBRACE) && !p_at(p, TOK_EOF)) {
            p_reject_stray_semis(p);
            if (p_at(p, TOK_RBRACE) || p_at(p, TOK_EOF)) break;
            AstAccessor ac;
            memset(&ac, 0, sizeof(ac));
            ac.attrs = parse_attrs(p);
            ac.mods = parse_accessor_modifier(p);
            if (!at_accessor_word(p, accs.len > 0)) {
                p_error(p, "expected accessor keyword");
                break;
            }
            ac.loc = tok_loc(p, p->tok);
            ac.kind = p_text(p, p_advance(p));
            /* Optional `(newValue)` / `(oldValue)` / `(initialValue)` */
            if (p_at(p, TOK_LPAREN)) {
                if (!(accessor_bit(ac.kind) & (ACC_SET | ACC_OBSERVERS | ACC_INIT))) {
                    p_error(p, "expected '{' to start accessor definition");
                }
                p_advance(p);
                ac.param_name = parse_decl_name(p);
                p_expect(p, TOK_RPAREN, "expected ')' after accessor parameter name");
            }
            Effects fx = parse_effects(p, false);
            ac.is_async = fx.is_async;
            ac.is_throws = fx.is_throws || fx.is_rethrows;
            ac.throws_type = fx.throws_type;
            if (p_at(p, TOK_LBRACE)) {
                ac.has_body = true;
                ac.body = parse_stmt_block(p, &ac.body_count);
                ac.body_end = p->block_end;
            }
            AccessorVec_push(p->arena, &accs, ac);
        }
        p_expect(p, TOK_RBRACE, "expected '}' to close accessor block");
        check_accessor_set(p, accs.data, accs.len, is_subscript);
        p->block_end = (SrcLoc){0}; /* this block is not a body */
        *out_acc = accs.data;
        *out_acc_count = accs.len;
        p->closure_has_params = old_cp;
        return true;
    }

    if (p->ctx == CTX_PROTOCOL) p_error(p, "expected 'get' or 'set' in a protocol property");
    *out_body = parse_stmt_block(p, out_body_count);
    p->closure_has_params = old_cp;
    return true;
}

static AstDecl *parse_var_decl(Parser *p, AstAttrList attrs, uint64_t mods, SrcLoc loc, bool is_let) {
    AstDecl *d = make_decl(p, is_let ? DECL_LET : DECL_VAR, loc, attrs, mods);
    BindingVec bindings = {0};
    bool has_accessor_block = false, has_computed = false;
    for (;;) {
        AstPatternBinding b;
        memset(&b, 0, sizeof(b));
        bool old_lp = p->in_let_pattern;
        p->in_let_pattern = true;
        b.pattern = parse_pattern(p, true);
        p->in_let_pattern = old_lp;
        check_irrefutable_pattern(p, b.pattern);
        if (p_at(p, TOK_COLON)) {
            p_advance(p);
            b.type = parse_type(p);
        }
        if (p_at_op(p, "=")) {
            if (p->ctx == CTX_PROTOCOL) p_error(p, "initial value is not allowed in a protocol property");
            p_advance(p);
            bool old_vi = p->in_var_init;
            p->in_var_init = true;
            b.init = parse_expr(p);
            p->in_var_init = old_vi;
        }
        /* Accessor or computed property block (note: not a trailing closure on `= expr`!) */
        /* After an initializer, a `{` on the next line that holds no accessors is a new statement */
        if (p_at(p, TOK_LBRACE) &&
            !(b.init && (p->tok.flags & TOK_FLAG_AT_BOL) && !probe_accessor_after_init(p))) {
            AstStmt **body = NULL;
            uint32_t body_count = 0;
            bool has_body = false;
            const SrcLoc open = tok_loc(p, p->tok);
            parse_accessor_or_body(p, &b.accessors, &b.accessor_count, &body, &body_count, &has_body, false);
            b.has_accessor_block = has_body;
            has_accessor_block = true;
            uint32_t mask = accessor_mask(b.accessors, b.accessor_count);
            bool is_computed = body_count > 0 || (mask & (ACC_READERS | ACC_WRITERS));
            has_computed |= is_computed;
            if (is_let && !p->is_interface) { /* interfaces show C constants as `let x: T { get }` */
                p_error(p, "'let' declarations cannot have accessors");
            } else if (b.pattern->kind != PAT_IDENT && b.pattern->kind != PAT_ERROR) {
                p_error(p, "getter/setter can only be defined for a single variable");
            } else if (!b.type && (is_computed || b.accessor_count == 0)) { /* a wrapper can type an observed one */
                p_error_at(p, b.pattern->loc, sv_empty(), "computed property must have an explicit type");
            }
            if (b.accessor_count == 0 && p->ctx != CTX_PROTOCOL) { /* `var x: Void { }` too */
                AstAccessor implicit;
                memset(&implicit, 0, sizeof(implicit));
                implicit.kind = sv_from_cstr("get");
                implicit.loc = open;
                implicit.has_body = true;
                implicit.body = body;
                implicit.body_count = body_count;
                implicit.body_end = p->block_end;
                AccessorVec av = {0};
                AccessorVec_push(p->arena, &av, implicit);
                b.accessors = av.data;
                b.accessor_count = av.len;
            }
        }
        BindingVec_push(p->arena, &bindings, b);
        if (p_at(p, TOK_COMMA)) {
            /* Check if followed by a pattern binding rather than e.g. trailing decl */
            p_advance(p);
            continue;
        }
        break;
    }
    if (attrs_contain(attrs, "@const") && !is_let && p->ctx != CTX_PROTOCOL) {
        p_error(p, "@const may only be used on 'let' declarations");
    }
    if (attrs_contain(attrs, "@constInitialized")) {
        if (p->ctx == CTX_LOCAL) {
            p_error(p, "attribute @constInitialized can only be used in a non-local scope");
        } else if (p->ctx == CTX_PROTOCOL) {
            p_error(p, "@constInitialized cannot be used inside a protocol declaration");
        } else if (p->ctx != CTX_FILE && !(mods & (MOD_STATIC | MOD_CLASS))) {
            p_error(p, "properties with attribute @constInitialized must be static");
        } else if (has_computed) {
            p_error(p, "@constInitialized must not be used on computed properties");
        }
    }
    if (has_accessor_block && bindings.len > 1) {
        p_error(p, "declarations with multiple variables cannot have explicit getters/setters");
    }
    /* `var a, b: Int` declares two integers; initialized or tuple bindings do not share a type annotation */
    for (uint32_t i = bindings.len; i-- > 1;) {
        AstPatternBinding *before = &bindings.data[i - 1];
        const AstPatternBinding *after = &bindings.data[i];
        if (!before->type && !before->init && !after->init &&
            before->pattern && before->pattern->kind == PAT_IDENT &&
            after->pattern && after->pattern->kind == PAT_IDENT) {
            before->type = after->type;
        }
    }
    d->as.var_decl.bindings = bindings.data;
    d->as.var_decl.binding_count = bindings.len;
    return d;
}

static DeclCtx type_body_ctx(AstDeclKind kind) {
    switch (kind) {
        case DECL_CLASS: return CTX_CLASS;
        case DECL_ACTOR: return CTX_ACTOR;
        case DECL_ENUM: return CTX_ENUM;
        case DECL_PROTOCOL: return CTX_PROTOCOL;
        case DECL_EXTENSION: return CTX_EXTENSION;
        default: return CTX_STRUCT;
    }
}

static AstDecl *parse_type_decl(Parser *p, AstDeclKind kind, AstAttrList attrs, uint64_t mods, SrcLoc loc) {
    AstDecl *d = make_decl(p, kind, loc, attrs, mods);
    if (kind == DECL_EXTENSION) {
        d->as.type_decl.ext_type = parse_type(p);
    } else {
        d->as.type_decl.name = parse_decl_name(p);
        if (p_op_starts_with(p, '<')) {
            if (kind == DECL_PROTOCOL) parse_primary_associated_types(p, &d->as.type_decl.generics);
            else parse_generic_params(p, &d->as.type_decl.generics);
        }
    }
    if (p_at(p, TOK_COLON)) {
        d->as.type_decl.inherits = parse_inheritance_clause(p, &d->as.type_decl.inherit_count, kind == DECL_PROTOCOL);
    }
    if (p_at_kw(p, KW_WHERE)) {
        parse_where_clause(p, &d->as.type_decl.where_clause);
    }
    d->as.type_decl.open = tok_loc(p, p->tok);
    p_expect(p, TOK_LBRACE, "expected '{' in type declaration");
    DeclVec members = {0};
    DeclCtx old_ctx = p->ctx;
    bool old_sw = p->in_switch_case;
    bool old_cp = p->closure_has_params;
    p->ctx = type_body_ctx(kind);
    p->in_switch_case = false;
    p->closure_has_params = false; /* a local type is not part of the closure around it */
    while (!p_at(p, TOK_RBRACE) && !p_at(p, TOK_EOF) && !p_should_abort(p)) {
        p_reject_stray_semis(p);
        if (p_at(p, TOK_RBRACE) || p_at(p, TOK_EOF)) break;
        uint32_t before = p->tok.start;
        DeclVec_push(p->arena, &members, parse_decl(p, false));
        if (p->tok.start == before && !p_at(p, TOK_EOF)) p_advance(p);
        p_end_of_item(p, MSG_CONSECUTIVE_DECLS);
    }
    p->ctx = old_ctx;
    p->in_switch_case = old_sw;
    p->closure_has_params = old_cp;
    p_expect(p, TOK_RBRACE, "expected '}' to close type declaration");
    d->as.type_decl.members = members.data;
    d->as.type_decl.member_count = members.len;
    return d;
}

/* ---- Conditional compilation ---- */

/* How a condition is decided by version checks. Code behind one may use syntax this parser has never
   heard of, so unless the branch is certainly active it is allowed not to parse. VERSION_UNKNOWN means
   a version check takes part but the outcome also depends on flags or on the selected language mode,
   which `swift(...)` reports and the parser is not told. */
typedef enum VersionCheck { VERSION_IRRELEVANT, VERSION_EXCLUDED, VERSION_INCLUDED, VERSION_UNKNOWN } VersionCheck;

#define LANGUAGE_VERSION_MAJOR 6
#define LANGUAGE_VERSION_MINOR 4
#define OLDEST_LANGUAGE_MODE 4

static bool is_version_function(StrView name) {
    return SV_IN(name, "swift", "compiler", "_compiler_version");
}

static bool is_logic_op(const AstExpr *e) {
    return SV_IN(e->as.op_expr.op, "&&", "||");
}

static VersionCheck combine_version_checks(const AstExpr *op, VersionCheck l, VersionCheck r) {
    bool is_and = sv_eq_cstr(op->as.op_expr.op, "&&");
    VersionCheck decisive = is_and ? VERSION_EXCLUDED : VERSION_INCLUDED;
    if (l == decisive || r == decisive) return decisive;
    if (l == r) return l;
    return is_and || (l != VERSION_IRRELEVANT && r != VERSION_IRRELEVANT) ? VERSION_UNKNOWN : VERSION_IRRELEVANT;
}

/* `a && b || c ...` leans to the left and may be long. Returns its leftmost operand, and in `spine` the
   operators from the outermost to the innermost, so that they can be visited without recursion. */
static const AstExpr *leftmost_operand(Parser *p, const AstExpr *e, const AstExpr ***spine, uint32_t *count) {
    uint32_t n = 0;
    for (const AstExpr *x = e; x->kind == EXPR_BINARY && is_logic_op(x); x = x->as.op_expr.lhs) n++;
    *spine = ARENA_ALLOC_N(p->arena, const AstExpr *, n);
    *count = n;
    for (uint32_t i = 0; i < n; i++, e = e->as.op_expr.lhs) (*spine)[i] = e;
    return e;
}

static VersionCheck eval_version_check(Parser *p, const AstExpr *e) {
    if (e->kind == EXPR_TUPLE && e->as.tuple.elem_count == 1 && e->as.tuple.elems[0].value) {
        return eval_version_check(p, e->as.tuple.elems[0].value);
    }
    if (e->kind == EXPR_PREFIX && sv_eq_cstr(e->as.op_expr.op, "!") && e->as.op_expr.rhs) {
        VersionCheck v = eval_version_check(p, e->as.op_expr.rhs);
        return v == VERSION_INCLUDED ? VERSION_EXCLUDED : v == VERSION_EXCLUDED ? VERSION_INCLUDED : v;
    }
    if (e->kind == EXPR_BINARY && is_logic_op(e)) {
        const AstExpr **spine;
        uint32_t count;
        VersionCheck v = eval_version_check(p, leftmost_operand(p, e, &spine, &count));
        while (count-- > 0) {
            v = combine_version_checks(spine[count], v, eval_version_check(p, spine[count]->as.op_expr.rhs));
        }
        return v;
    }
    if (e->kind != EXPR_CALL || e->as.call.callee->kind != EXPR_IDENT || e->as.call.arg_count != 1 ||
        !is_version_function(e->as.call.callee->as.ident.name)) return VERSION_IRRELEVANT;
    const AstExpr *arg = e->as.call.args[0].value;
    if (!arg || arg->kind != EXPR_PREFIX || !arg->as.op_expr.rhs) return VERSION_UNKNOWN;
    const AstExpr *version = arg->as.op_expr.rhs;
    while (version->kind == EXPR_MEMBER && version->as.member.base) version = version->as.member.base;
    if (version->kind != EXPR_INT && version->kind != EXPR_FLOAT) return VERSION_UNKNOWN;
    uint32_t part[2] = {0, 0}, index = 0;
    for (uint32_t i = 0; i < version->as.lit.len; i++) {
        char c = version->as.lit.ptr[i];
        if (c == '.') {
            if (++index > 1) break;
        } else if (c >= '0' && c <= '9' && part[index] < 100000) {
            part[index] = part[index] * 10 + (uint32_t)(c - '0');
        }
    }
    bool at_least = part[0] < LANGUAGE_VERSION_MAJOR ||
                    (part[0] == LANGUAGE_VERSION_MAJOR && part[1] <= LANGUAGE_VERSION_MINOR);
    if (at_least && part[0] >= OLDEST_LANGUAGE_MODE && sv_eq_cstr(e->as.call.callee->as.ident.name, "swift")) {
        return VERSION_UNKNOWN;
    }
    bool holds = sv_eq_cstr(arg->as.op_expr.op, "<") ? !at_least : at_least;
    return holds ? VERSION_INCLUDED : VERSION_EXCLUDED;
}

/* `_compiler_version("700.*.10")`: one to five dot-separated numbers, the second may be `*`. */
static bool is_legacy_version_string(StrView lit) {
    if (lit.len < 2) return false;
    uint32_t component = 0, digits = 0, value = 0;
    bool star = false;
    for (uint32_t i = 1; i < lit.len; i++) {
        char c = lit.ptr[i];
        if (c == '.' || i == lit.len - 1) {
            if (digits == 0 && !star) return false;
            if (value > (component == 0 ? 9223371u : 999u) || ++component > 5) return false;
            digits = value = 0;
            star = false;
        } else if (c == '*' && component == 1 && digits == 0 && !star) {
            star = true;
        } else if (c >= '0' && c <= '9' && !star) {
            digits++;
            if (value < 100000000u) value = value * 10 + (uint32_t)(c - '0');
        } else {
            return false;
        }
    }
    return true;
}

static bool is_version_literal(const AstExpr *e) {
    if (e->kind == EXPR_MEMBER) { /* `5.1.2` arrives as the member `2` of `5.1` */
        StrView part = e->as.member.member.name;
        return part.len > 0 && part.ptr[0] >= '0' && part.ptr[0] <= '9' && e->as.member.base &&
               is_version_literal(e->as.member.base);
    }
    return e->kind == EXPR_INT || e->kind == EXPR_FLOAT;
}

/* Only `!`, `&&`, `||`, parentheses, flags, booleans and the built-in platform tests are allowed. */
static const char *invalid_if_condition(Parser *p, const AstExpr *e) {
    static const char *const invalid = "invalid conditional compilation expression";
    switch (e->kind) {
        case EXPR_IDENT: case EXPR_BOOL: case EXPR_ERROR:
            return NULL;
        case EXPR_TUPLE:
            if (e->as.tuple.elem_count != 1 || e->as.tuple.elems[0].label.len > 0 ||
                !e->as.tuple.elems[0].value) return invalid;
            return invalid_if_condition(p, e->as.tuple.elems[0].value);
        case EXPR_PREFIX:
            if (!sv_eq_cstr(e->as.op_expr.op, "!") || !e->as.op_expr.rhs) return invalid;
            return invalid_if_condition(p, e->as.op_expr.rhs);
        case EXPR_BINARY: {
            const AstExpr **spine;
            uint32_t count;
            const AstExpr *left = leftmost_operand(p, e, &spine, &count);
            if (left->kind == EXPR_BINARY) return "expected '&&' or '||' expression";
            const char *msg = invalid_if_condition(p, left);
            VersionCheck v = eval_version_check(p, left);
            while (count-- > 0 && !msg) {
                const AstExpr *rhs = spine[count]->as.op_expr.rhs;
                /* `compiler(>=N) && newCheck(...)`: the right side may be from a newer language version */
                if (v != VERSION_EXCLUDED) msg = invalid_if_condition(p, rhs);
                if (count > 0) v = combine_version_checks(spine[count], v, eval_version_check(p, rhs));
            }
            return msg;
        }
        case EXPR_CALL:
            break;
        default:
            return invalid;
    }

    const AstExpr *callee = e->as.call.callee;
    if (callee->kind != EXPR_IDENT || e->as.call.trailer_count > 0) return invalid;
    StrView fn = callee->as.ident.name;
    const AstCallArg *args = e->as.call.args;
    uint32_t count = e->as.call.arg_count;
    const AstExpr *first = count > 0 ? args[0].value : NULL;

    if (sv_eq_cstr(fn, "canImport")) {
        if (!first || args[0].label.len > 0) return "'canImport' requires a module name";
        while (first->kind == EXPR_MEMBER && first->as.member.base) first = first->as.member.base;
        if (first->kind != EXPR_IDENT) return "expected module name";
        if (count > 2 || (count == 2 && !SV_IN(args[1].label, "_version", "_underlyingVersion"))) {
            return "second parameter of 'canImport' should be labeled as _version or _underlyingVersion";
        }
        return NULL;
    }
    bool is_version = is_version_function(fn);
    if (!is_version && !SV_IN(fn, "os", "arch", "targetEnvironment", "hasFeature", "hasAttribute", "_endian",
                              "_pointerBitWidth", "_runtime", "_ptrauth", "_hasAtomicBitWidth",
                              "_objectFileFormat")) {
        return NULL; /* not a test we know: name resolution, not grammar */
    }
    if (count != 1 || !first || args[0].label.len > 0) return "platform condition requires a single unlabeled argument";
    if (is_version) {
        if (sv_eq_cstr(fn, "_compiler_version") && first->kind == EXPR_STRING) {
            return is_legacy_version_string(first->as.lit) ? NULL : "'_compiler_version' check has an invalid version";
        }
        bool ok = first->kind == EXPR_PREFIX && SV_IN(first->as.op_expr.op, ">=", "<") &&
                  first->as.op_expr.rhs && is_version_literal(first->as.op_expr.rhs);
        return ok ? NULL : "version check requires a single argument of the form '>=N' or '<N'";
    }
    if (first->kind != EXPR_IDENT) return "platform condition requires an identifier argument";
    if (sv_eq_cstr(fn, "_runtime") && !SV_IN(first->as.ident.name, "_ObjC", "_Native", "_multithreaded")) {
        return "unexpected argument for the '_runtime' condition; expected '_Native' or '_ObjC'";
    }
    return NULL;
}

#define UNPARSED_BRANCH "unparsed #if branch"

static bool p_at_if_config_boundary(const Parser *p) {
    return p_at(p, TOK_HASH_ELSEIF) || p_at(p, TOK_HASH_ELSE) || p_at(p, TOK_HASH_ENDIF);
}

/* Stands in for a branch the tree cannot represent: one that did not parse, or one holding only the
   attributes of the declaration after `#endif`, which are then the `attrs` of the stand-in. If it turns
   out to be the active branch, later stages meet a declaration they do not support instead of silently
   ignoring its contents. */
static AstDecl *make_unparsed_branch(Parser *p, SrcLoc loc) {
    AstDecl *d = make_decl(p, DECL_MACRO, loc, (AstAttrList){0}, 0);
    d->as.macro_decl.name.name = sv_from_cstr(UNPARSED_BRANCH);
    d->as.macro_decl.name.loc = loc;
    return d;
}

static AstStmt *make_unparsed_stmt(Parser *p, SrcLoc loc) {
    AstStmt *s = make_stmt(p, STMT_DECL, loc);
    s->as.decl = make_unparsed_branch(p, loc);
    return s;
}

static bool is_unparsed_branch(const AstDecl *d) {
    if (d->kind == DECL_STMT && d->as.stmt_decl.stmt->kind == STMT_DECL) d = d->as.stmt_decl.stmt->as.decl;
    return d->kind == DECL_MACRO && sv_eq_cstr(d->as.macro_decl.name.name, UNPARSED_BRANCH);
}

static bool branch_ends_with_attrs(const AstIfConfigClause *cl) {
    const AstDecl *last = cl->decl_count > 0 ? cl->decls[cl->decl_count - 1] : NULL;
    const AstStmt *stmt = cl->stmt_count > 0 ? cl->stmts[cl->stmt_count - 1] : NULL;
    if (stmt && stmt->kind == STMT_DECL) last = stmt->as.decl;
    for (uint32_t i = 0; last && last->kind == DECL_IF_CONFIG && i < last->as.if_config.clause_count; i++) {
        if (branch_ends_with_attrs(&last->as.if_config.clauses[i])) return true;
    }
    return last && is_unparsed_branch(last);
}

/* Skip an excluded branch token by token, up to the directive that ends it. */
static void skip_excluded_branch(Parser *p) {
    uint32_t errors = p->error_count;
    ParseError first_error = p->first_error;
    Lexer before;
    copy_lexer(&before, &p->lex);
    uint32_t interp_depth = before.interp_depth;
    if (p_at(p, TOK_STRING_HEAD)) interp_depth--; /* the lexer has already entered this literal */
    uint32_t nested = 0;
    while (!p_at(p, TOK_EOF)) {
        if (p_at(p, TOK_HASH_IF)) {
            nested++;
        } else if (p_at(p, TOK_HASH_ENDIF)) {
            if (nested == 0) break;
            nested--;
        } else if (nested == 0 && (p_at(p, TOK_HASH_ELSEIF) || p_at(p, TOK_HASH_ELSE))) {
            break;
        }
        p_advance(p);
    }
    lexer_restore_interp(&p->lex, &before, interp_depth);
    p->error_count = errors;
    p->first_error = first_error;
}

static AstIfConfigClause *parse_if_config_clauses(Parser *p, uint32_t *out_count, IfConfigContents contents) {
    IfCfgVec clauses = {0};
    if (!enter_depth(p)) { *out_count = 0; return NULL; }
    bool old_tc = p->allow_trailing_closure;
    bool seen_else = false;
    bool dangling_attrs = false; /* some branch holds attributes for the declaration that follows */
    bool lenient_rest = false; /* an earlier branch is, or may be, chosen by a version check */

    while ((p_at(p, TOK_HASH_IF) || p_at(p, TOK_HASH_ELSEIF) || p_at(p, TOK_HASH_ELSE)) &&
           !p_should_abort(p)) {
        AstIfConfigClause cl;
        memset(&cl, 0, sizeof(cl));
        cl.loc = tok_loc(p, p->tok);
        cl.directive = p_text(p, p->tok);
        bool has_cond = !p_at(p, TOK_HASH_ELSE);
        bool lenient = lenient_rest;
        if (p_at(p, TOK_HASH_IF) && clauses.len > 0) break; /* a new #if where #endif is missing */
        if (seen_else) p_error(p, "further conditions after #else are unreachable");
        seen_else |= !has_cond;
        p_advance(p);
        if (has_cond) {
            bool old_ic = p->in_if_config_cond;
            uint32_t old_parens = p->if_cond_parens;
            p->if_cond_parens = 0;
            p->allow_trailing_closure = false;
            p->in_if_config_cond = true;
            uint32_t errors_before = p->error_count;
            ParserState cond_start = p_save(p);
            if (p->tok.flags & TOK_FLAG_AT_BOL) p_error(p, "incomplete condition in conditional compilation directive");
            cl.condition = parse_expr(p);
            const char *problem = lenient || p->error_count > errors_before
                                      ? NULL : invalid_if_condition(p, cl.condition);
            if (problem) {
                Token next = p->tok;
                p->tok = cond_start.tok; /* report at the condition, not after it */
                p_error(p, problem);
                p->tok = next;
            }
            VersionCheck version = eval_version_check(p, cl.condition);
            lenient |= version == VERSION_EXCLUDED || version == VERSION_UNKNOWN;
            lenient_rest |= version == VERSION_INCLUDED || version == VERSION_UNKNOWN;
            p->if_cond_parens = old_parens;
            p->in_if_config_cond = old_ic;
            p->allow_trailing_closure = old_tc;
            if (!p_at(p, TOK_EOF) && !(p->tok.flags & TOK_FLAG_AT_BOL)) {
                p_error(p, "invalid conditional compilation expression");
                while (!p_at(p, TOK_EOF) && !(p->tok.flags & TOK_FLAG_AT_BOL)) p_advance(p);
            }
        } else if (!p_at(p, TOK_EOF) && !(p->tok.flags & TOK_FLAG_AT_BOL)) {
            p_error(p, "extra tokens following conditional compilation directive");
            while (!p_at(p, TOK_EOF) && !(p->tok.flags & TOK_FLAG_AT_BOL)) p_advance(p);
        }

        ParserState body_start = p_save(p);
        if (contents == IF_CONFIG_MEMBERS) {
            /* Members and `#if` around members; anything else is reported as a missing `#endif` */
            cl.chain_base = make_expr(p, EXPR_ERROR, tok_loc(p, p->tok));
            cl.chain = parse_postfix_suffixes(p, cl.chain_base);
        } else if (contents == IF_CONFIG_CASES) {
            cl.cases = parse_switch_cases(p, &cl.case_count, true);
            if (cl.case_count > 0) { /* for stages that do not look at `cases` */
                cl.stmts = ARENA_ALLOC_N(p->arena, AstStmt *, 1);
                cl.stmts[cl.stmt_count++] = make_unparsed_stmt(p, cl.loc);
            }
        } else if (contents == IF_CONFIG_STMTS) {
            StmtVec stmts = {0};
            bool old_sw = p->in_switch_case;
            p->in_switch_case = false; /* no cases in here */
            while (!p_at_if_config_boundary(p) && !p_at(p, TOK_EOF) && !p_should_abort(p)) {
                p_reject_stray_semis(p);
                if (p_at_if_config_boundary(p) || p_at(p, TOK_EOF)) break;
                uint32_t before = p->tok.start;
                StmtVec_push(p->arena, &stmts, parse_stmt(p));
                if (p->tok.start == before && !p_at(p, TOK_EOF)) p_advance(p);
                p_end_of_item(p, MSG_CONSECUTIVE_STMTS);
            }
            p->in_switch_case = old_sw;
            cl.stmts = stmts.data;
            cl.stmt_count = stmts.len;
        } else {
            DeclVec decls = {0};
            while (!p_at(p, TOK_HASH_ELSEIF) && !p_at(p, TOK_HASH_ELSE) &&
                   !p_at(p, TOK_HASH_ENDIF) && !p_at(p, TOK_EOF) && !p_should_abort(p)) {
                p_reject_stray_semis(p);
                if (p_at(p, TOK_HASH_ELSEIF) || p_at(p, TOK_HASH_ELSE) ||
                    p_at(p, TOK_HASH_ENDIF) || p_at(p, TOK_EOF)) break;
                uint32_t before = p->tok.start;
                /* Statements are only possible at file scope; inside a type `#if` holds members. */
                DeclVec_push(p->arena, &decls, parse_decl(p, p->ctx == CTX_FILE));
                if (p->tok.start == before && !p_at(p, TOK_EOF)) p_advance(p);
                p_end_of_item(p, p->ctx == CTX_FILE ? MSG_CONSECUTIVE_STMTS : MSG_CONSECUTIVE_DECLS);
            }
            cl.decls = decls.data;
            cl.decl_count = decls.len;
        }
        bool at_directive = p_at_if_config_boundary(p);
        dangling_attrs |= p->error_count == body_start.error_count && at_directive && !p->in_switch_case &&
                          (contents == IF_CONFIG_DECLS || contents == IF_CONFIG_STMTS) && branch_ends_with_attrs(&cl);
        if (lenient && (p->error_count > body_start.error_count || !at_directive)) {
            p_restore(p, body_start);
            skip_excluded_branch(p);
            cl.stmt_count = cl.decl_count = cl.case_count = 0;
            cl.cases = NULL;
            cl.chain_base = NULL;
            if (contents == IF_CONFIG_MEMBERS) cl.chain = make_expr(p, EXPR_ERROR, cl.loc);
            if (contents == IF_CONFIG_STMTS || contents == IF_CONFIG_CASES) {
                cl.stmts = ARENA_ALLOC_N(p->arena, AstStmt *, 1);
                cl.stmts[cl.stmt_count++] = make_unparsed_stmt(p, cl.loc);
            } else {
                cl.decls = ARENA_ALLOC_N(p->arena, AstDecl *, 1);
                cl.decls[cl.decl_count++] = make_unparsed_branch(p, cl.loc);
            }
        }
        IfCfgVec_push(p->arena, &clauses, cl);
    }

    if (p_expect(p, TOK_HASH_ENDIF, "expected '#endif'")) {
        if (!p_at(p, TOK_EOF) && !(p->tok.flags & TOK_FLAG_AT_BOL)) {
            p_error(p, "extra tokens following conditional compilation directive");
        } else if (dangling_attrs && !p_at_if_config_boundary(p) && !is_decl_start(p)) {
            p_error(p, "expected declaration");
        }
    }
    leave_depth(p);
    *out_count = clauses.len;
    return clauses.data;
}

/* Is a declaration introduced by the current keyword allowed here, with these modifiers? */
static void check_decl_placement(Parser *p, uint64_t mods) {
    KwKind kw = p->tok.kw;
    DeclCtx ctx = p->ctx;
    bool in_type = ctx >= CTX_STRUCT;

    if (mods & (MOD_STATIC | MOD_CLASS)) {
        bool is_member_kind = kw == KW_FUNC || kw == KW_VAR || kw == KW_LET || kw == KW_SUBSCRIPT;
        if ((mods & MOD_STATIC) && (mods & MOD_CLASS)) {
            p_error(p, "'static' and 'class' cannot be combined");
        } else if (!is_member_kind) {
            p_error(p, "declaration cannot be marked 'static' or 'class'");
        } else if (!in_type) {
            p_error(p, "static members may only be declared on a type");
        } else if ((mods & MOD_CLASS) && ctx != CTX_CLASS && ctx != CTX_ACTOR && ctx != CTX_EXTENSION) {
            p_error(p, "class members are only allowed within classes; use 'static'");
        }
    }
    if ((mods & MOD_INFIX) && kw == KW_FUNC) {
        p_error(p, "'infix' modifier is not required or allowed on func declarations");
    }
    if (kw == KW_FUNC || kw == KW_OPERATOR) {
        uint64_t fixity = mods & MODS_FIXITY;
        if (fixity & (fixity - 1)) p_error(p, "'infix', 'prefix' and 'postfix' contradict each other");
    }
    if (kw == KW_OPERATOR && (mods & ~MODS_FIXITY)) {
        p_error(p, "unexpected modifier in operator declaration");
    }

    switch (kw) {
        case KW_IMPORT: case KW_EXTENSION: case KW_OPERATOR: case KW_PRECEDENCEGROUP:
            if (ctx != CTX_FILE) p_error(p, "declaration is only valid at file scope");
            break;
        case KW_INIT: case KW_SUBSCRIPT:
            if (!in_type) p_error(p, "initializers and subscripts may only be declared within a type");
            break;
        case KW_DEINIT:
            if (!in_type || ctx == CTX_PROTOCOL || ctx == CTX_EXTENSION) {
                p_error(p, "deinitializers may only be declared within a class, actor, or noncopyable type");
            }
            break;
        case KW_CASE:
            if (ctx != CTX_ENUM) p_error(p, "enum 'case' is not allowed outside of an enum");
            break;
        case KW_ASSOCIATEDTYPE:
            if (ctx != CTX_PROTOCOL) p_error(p, "associated types can only be defined in a protocol");
            break;
        default:
            break;
    }
}

static void apply_effects(AstDecl *d, Effects fx) {
    if (fx.is_async) d->mods |= MOD_ASYNC;
    if (fx.is_throws) d->mods |= MOD_THROWS;
    if (fx.is_rethrows) d->mods |= MOD_RETHROWS;
    d->as.func_decl.throws_type = fx.throws_type;
}

static void check_operator_func(Parser *p, const AstDecl *d) {
    if (p->ctx == CTX_PROTOCOL && !(d->mods & MOD_STATIC)) {
        p_error(p, "operator declared in protocol must be 'static'");
    }
    for (uint32_t i = 0; i < d->as.func_decl.param_count; i++) {
        const AstParam *a = &d->as.func_decl.params[i];
        bool has_two_names = a->label.len > 0 && a->label.ptr + a->label.len <= a->name.name.ptr;
        if (has_two_names && !sv_eq_cstr(a->label, "_")) {
            p_error(p, "operator cannot have keyword arguments");
        }
    }
}

/* `case a = <literal>`: a number (optionally negated), plain string, boolean or nil. */
static bool is_raw_value_literal(const AstExpr *e) {
    if (e->kind == EXPR_PREFIX && sv_eq_cstr(e->as.op_expr.op, "-") && e->as.op_expr.rhs) {
        return e->as.op_expr.rhs->kind == EXPR_INT || e->as.op_expr.rhs->kind == EXPR_FLOAT;
    }
    return e->kind == EXPR_INT || e->kind == EXPR_FLOAT || e->kind == EXPR_STRING ||
           e->kind == EXPR_BOOL || e->kind == EXPR_NIL || e->kind == EXPR_ERROR;
}

/* A module or precedence group being referred to: any identifier that is not reserved, `$x` included. */
static bool p_at_plain_reference(const Parser *p) {
    return (is_ident_like(p->tok) && !p_at_reserved(p)) ||
           (is_dollar_name(p, p->tok) && !is_anon_closure_arg(p, p->tok));
}

/* precedencegroup { associativity: left  assignment: true  higherThan: A, B  lowerThan: C } */
static void parse_precedence_attributes(Parser *p, AstDecl *d) {
    if (!p_at(p, TOK_LBRACE)) {
        p_error(p, "expected '{' after name of precedence group");
        return;
    }
    p_advance(p);
    uint32_t seen = 0;
    NameVec related[2] = {0}; /* higherThan, lowerThan */
    while (!p_at(p, TOK_RBRACE) && !p_at(p, TOK_EOF)) {
        static const char *const names[] = { "associativity", "assignment", "higherThan", "lowerThan" };
        uint32_t which = 0;
        while (which < 4 && !(is_ident_like(p->tok) && sv_eq_cstr(make_ident(p, p->tok).name, names[which]))) which++;
        if (which == 4) {
            p_error(p, "expected operator attribute identifier in precedence group");
            return;
        }
        if (seen & (1u << which)) p_error(p, "attribute was specified more than once");
        seen |= 1u << which;
        p_advance(p);
        if (!p_expect(p, TOK_COLON, "expected ':' after precedence group attribute")) return;
        StrView value = make_ident(p, p->tok).name;
        if (which == 0 && !(sv_eq_cstr(value, "left") || sv_eq_cstr(value, "right") || sv_eq_cstr(value, "none"))) {
            p_error(p, "expected 'none', 'left', or 'right' after 'associativity'");
            return;
        }
        if (which == 1 && !p_at_kw(p, KW_TRUE) && !p_at_kw(p, KW_FALSE)) {
            p_error(p, "expected 'true' or 'false' after 'assignment'");
            return;
        }
        if (which == 0) d->as.precedence_decl.associativity = value;
        if (which == 1) d->as.precedence_decl.is_assignment = p_at_kw(p, KW_TRUE);
        for (;;) {
            if (which >= 2 ? !p_at_plain_reference(p) : !is_ident_like(p->tok)) {
                p_error(p, "expected name of related precedence group");
                return;
            }
            if (which >= 2) NameVec_push(p->arena, &related[which - 2], make_ident(p, p->tok).name);
            p_advance(p);
            if (which < 2) break;
            if (p_at(p, TOK_COMMA)) { p_advance(p); continue; }
            break;
        }
        d->as.precedence_decl.higher_than = related[0].data;
        d->as.precedence_decl.higher_count = related[0].len;
        d->as.precedence_decl.lower_than = related[1].data;
        d->as.precedence_decl.lower_count = related[1].len;
    }
}

/* The name and body after `precedencegroup`. */
static void parse_precedence_group(Parser *p, AstDecl *d) {
    d->as.precedence_decl.name = parse_plain_name(p);
    ParserState at_body = p_save(p);
    parse_precedence_attributes(p, d);
    p_rewind_keeping_errors(p, at_body);
    d->as.precedence_decl.body_raw = consume_balanced_braces_raw(p);
}

/* Does the token after a freestanding `#name(...)` extend it into a larger expression? */
static bool pound_expr_continues(const Parser *p) {
    switch (p->tok.kind) {
        case TOK_EOF: case TOK_SEMI: case TOK_RBRACE: case TOK_HASH_IF:
        case TOK_HASH_ELSEIF: case TOK_HASH_ELSE: case TOK_HASH_ENDIF:
            return false;
        case TOK_LBRACE: /* the macro's own closures are behind us, so this one is passed to its result */
            return true;
        case TOK_OP:
            return p_at_op(p, ".") || p_at_op(p, "?.") || op_fixity(p, p->tok) != FIXITY_PREFIX;
        default:
            return !(p->tok.flags & TOK_FLAG_AT_BOL);
    }
}

static bool is_single_use_attr(StrView name) {
    return SV_IN(name,
                 "@inline", "@objc", "@nonobjc", "@discardableResult", "@inlinable", "@usableFromInline", "@frozen",
                 "@main", "@objcMembers", "@IBOutlet", "@IBAction", "@IBInspectable", "@IBDesignable",
                 "@IBSegueAction", "@GKInspectable", "@NSCopying", "@NSManaged", "@NSApplicationMain",
                 "@UIApplicationMain", "@dynamicCallable", "@dynamicMemberLookup", "@preconcurrency",
                 "@propertyWrapper", "@resultBuilder", "@globalActor", "@testable", "@warn_unqualified_access",
                 "@requires_stored_property_inits", "@implementation", "@abi", "@storageRestrictions", "@section",
                 "@used", "@exclusivity", "@const", "@nonexhaustive", "@export", "@c", "@safe", "@unsafe",
                 "@Sendable", "@concurrent", "@LLDBDebuggerFunction", "@noDerivative", "@reparentable",
                 "@_transparent", "@_exported", "@_implementationOnly", "@_silgen_name", "@_cdecl", "@_alignment",
                 "@_optimize", "@_implements", "@_documentation", "@_fixed_layout", "@_alwaysEmitIntoClient",
                 "@_neverEmitIntoClient", "@_alwaysEmitConformanceMetadata", "@_dynamicReplacement",
                 "@_disfavoredOverload", "@_nonoverride", "@_marker", "@_hasStorage", "@_hasInitialValue",
                 "@_inheritsConvenienceInitializers", "@_hasMissingDesignatedInitializers", "@_moveOnly",
                 "@_inheritActorContext", "@_rawLayout", "@_eagerMove", "@_noEagerMove", "@_unavailableFromAsync",
                 "@_noLocks", "@_noAllocation", "@_noRuntime", "@_noExistentials", "@_noObjCBridging", "@_noMetadata",
                 "@_assemblyVision", "@_spiOnly", "@_weakLinked", "@_show_in_interface", "@_objcRuntimeName",
                 "@_objcImplementation", "@_implicitSelfCapture", "@_projectedValueProperty", "@_borrowed",
                 "@_nonEphemeral", "@_noImplicitCopy", "@_unsafeInheritExecutor", "@_addressableSelf",
                 "@_addressableForDependencies", "@_unsafeSelfDependentResult", "@_staticExclusiveOnly",
                 "@_lexicalLifetimes");
}

static bool attr_repeats(AstAttrList attrs, uint32_t index) {
    for (uint32_t i = 0; i < index; i++) {
        if (sv_eq(attrs.items[i].name, attrs.items[index].name)) return true;
    }
    return false;
}

/* The dotted path from `start` up to offset `end` without spaces or comments: `Foo . Bar` is `Foo.Bar`. */
static StrView path_without_spaces(Parser *p, ParserState start, uint32_t end) {
    ParserState after = p_save(p);
    uint32_t len = 0;
    char *out = arena_alloc(p->arena, end - start.tok.start, 1);
    p_restore(p, start);
    while (p->tok.start < end) {
        Token t = p_advance(p);
        memcpy(out + len, p->lex.src + t.start, t.len);
        len += t.len;
    }
    p_restore(p, after);
    return sv_make(out, len);
}

/* `#foo` can stand for declarations when it is a macro, but not when it is one of the built-in values. */
static void reject_pound_value(Parser *p) {
    if (SV_IN(p_text(p, p->tok), "#selector", "#keyPath", "#colorLiteral", "#imageLiteral", "#fileLiteral",
              "#file", "#fileID", "#filePath", "#function", "#column", "#dsohandle")) {
        p_error(p, "expected declaration");
    }
}

/* Attributes continued by a `#if` whose branches hold more of them, up to the declaration after `#endif`. The
   result is a stand-in with the first attributes and the `#if` itself. */
static AstDecl *parse_split_attrs(Parser *p, SrcLoc loc, AstAttrList attrs, uint64_t mods) {
    if (mods) p_error(p, "expected declaration");
    SrcLoc if_loc = tok_loc(p, p->tok);
    uint32_t count = 0;
    AstIfConfigClause *clauses = parse_if_config_clauses(p, &count, IF_CONFIG_DECLS);
    for (uint32_t i = 0; i < count; i++) {
        bool only_attrs = clauses[i].decl_count > 0 || p->ctx == CTX_FILE;
        for (uint32_t j = 0; j < clauses[i].decl_count; j++) {
            const AstDecl *d = clauses[i].decls[j];
            only_attrs &= d->kind == DECL_IF_CONFIG || is_unparsed_branch(d);
        }
        if (!only_attrs) p_error(p, "expected declaration");
    }
    if (!is_decl_start(p) && !p_at_if_config_boundary(p)) p_error(p, "expected declaration");
    AstDecl *more = make_decl(p, DECL_IF_CONFIG, if_loc, (AstAttrList){0}, 0);
    more->as.if_config.clauses = clauses;
    more->as.if_config.clause_count = count;
    AstDecl *d = make_unparsed_branch(p, loc);
    d->attrs = attrs;
    d->as.macro_decl.more_attrs = more;
    return d;
}

static AstDecl *parse_one_decl(Parser *p, bool allow_stmt) {
    if (!enter_depth(p)) return make_decl(p, DECL_ERROR, tok_loc(p, p->tok), (AstAttrList){0}, 0);
    p_skip_semis(p);
    SrcLoc loc = tok_loc(p, p->tok);

    if (p_at(p, TOK_HASH_IF)) {
        AstDecl *d = make_decl(p, DECL_IF_CONFIG, loc, (AstAttrList){0}, 0);
        d->as.if_config.clauses = parse_if_config_clauses(p, &d->as.if_config.clause_count, IF_CONFIG_DECLS);
        leave_depth(p);
        return d;
    }

    if (p_at(p, TOK_HASH_IDENT)) {
        ParserState saved = p_save(p);
        check_pound_directive(p);
        if (!allow_stmt) reject_pound_value(p);
        AstDecl *d = make_decl(p, DECL_POUND_EXPR, loc, (AstAttrList){0}, 0);
        d->as.pound_decl.expr = parse_pound_expr(p);
        if (!allow_stmt || p_should_abort(p) || !pound_expr_continues(p)) {
            leave_depth(p);
            return d;
        }
        p_restore(p, saved); /* `#foo().bar`, `#line + 1`: an ordinary expression statement */
    }

    if (allow_stmt && !is_decl_start(p)) {
        if (p_at(p, TOK_LBRACE)) {
            p_error(p, "top-level statement cannot begin with a closure expression");
        }
        AstDecl *d = make_decl(p, DECL_STMT, loc, (AstAttrList){0}, 0);
        d->as.stmt_decl.stmt = parse_stmt(p);
        leave_depth(p);
        return d;
    }

    AstAttrList attrs = parse_attrs(p);
    if (attrs.count > 0 && p_at_if_config_boundary(p)) {
        leave_depth(p);
        AstDecl *d = make_unparsed_branch(p, loc);
        d->attrs = attrs;
        return d;
    }
    for (uint32_t i = 0; i < attrs.count; i++) {
        if (is_single_use_attr(attrs.items[i].name) && attr_repeats(attrs, i)) p_error(p, "duplicate attribute");
    }
    uint64_t mods = parse_modifiers(p);
    if (p->ctx == CTX_LOCAL && (mods & (MODS_ACCESS | MODS_ACCESS_SET))) {
        p_error(p, "access modifiers can only be used in a non-local scope");
    }

    if (p_at(p, TOK_HASH_IF)) {
        AstDecl *d = parse_split_attrs(p, loc, attrs, mods);
        leave_depth(p);
        return d;
    }

    if (attrs_contain(attrs, "@constInitialized") && !p_at_kw(p, KW_VAR) && !p_at_kw(p, KW_LET)) {
        p_error(p, "@constInitialized may only be used on 'var' declarations");
    }

    if (p_at(p, TOK_HASH_IDENT)) {
        reject_pound_value(p);
        AstDecl *d = make_decl(p, DECL_POUND_EXPR, loc, attrs, mods);
        d->as.pound_decl.expr = parse_pound_expr(p);
        leave_depth(p);
        return d;
    }

    if (p->tok.kind == TOK_IDENT) {
        check_decl_placement(p, mods);
        switch (p->tok.kw) {
            case KW_IMPORT: {
                p_advance(p);
                AstDecl *d = make_decl(p, DECL_IMPORT, loc, attrs, mods);
                bool has_kind = false;
                /* Optional import kind: struct/class/enum/protocol/func/var/let/typealias */
                if (p->tok.kind == TOK_IDENT && (
                    p->tok.kw == KW_STRUCT || p->tok.kw == KW_CLASS || p->tok.kw == KW_ENUM ||
                    p->tok.kw == KW_PROTOCOL || p->tok.kw == KW_FUNC || p->tok.kw == KW_VAR ||
                    p->tok.kw == KW_LET || p->tok.kw == KW_TYPEALIAS)) {
                    has_kind = true;
                    d->as.import_decl.import_kind = p_text(p, p_advance(p));
                }
                uint32_t start = p->tok.start;
                uint32_t end = start;
                bool spaced = false;
                ParserState path_start = p_save(p);
                if (p_at_plain_reference(p)) {
                    end = p->tok.start + p->tok.len;
                    p_advance(p);
                    bool dotted = false;
                    /* the dots have a space on both sides or on neither */
                    while (p_at_op(p, ".") && !(p->tok.flags & TOK_FLAG_AT_BOL) &&
                           (p->tok.start == end || op_fixity(p, p->tok) != FIXITY_PREFIX)) {
                        bool dot_spaced = p->tok.start != end;
                        dotted = true;
                        spaced |= dot_spaced;
                        p_advance(p);
                        if (p_at_plain_reference(p)) {
                            end = p->tok.start + p->tok.len;
                            p_advance(p);
                        } else {
                            p_error(p, "expected member name following '.'");
                            break;
                        }
                    }
                    /* `import struct M.S`: a kind describes a member, not the module itself */
                    if (has_kind && !dotted) p_error(p, "expected module name in import declaration");
                } else {
                    p_error(p, "expected module name in import declaration");
                }
                d->as.import_decl.path = sv_make(p->lex.src + start, end - start);
                if (spaced) d->as.import_decl.path = path_without_spaces(p, path_start, end);
                leave_depth(p);
                return d;
            }
            case KW_STRUCT:
                p_advance(p);
                { AstDecl *d = parse_type_decl(p, DECL_STRUCT, attrs, mods, loc); leave_depth(p); return d; }
            case KW_CLASS:
                p_advance(p);
                { AstDecl *d = parse_type_decl(p, DECL_CLASS, attrs, mods, loc); leave_depth(p); return d; }
            case KW_ACTOR: {
                ParserState saved = p_save(p);
                p_advance(p);
                if (is_ident_like(p->tok)) {
                    AstDecl *d = parse_type_decl(p, DECL_ACTOR, attrs, mods, loc);
                    leave_depth(p);
                    return d;
                }
                p_restore(p, saved);
                break;
            }
            case KW_ENUM:
                p_advance(p);
                { AstDecl *d = parse_type_decl(p, DECL_ENUM, attrs, mods, loc); leave_depth(p); return d; }
            case KW_PROTOCOL:
                p_advance(p);
                { AstDecl *d = parse_type_decl(p, DECL_PROTOCOL, attrs, mods, loc); leave_depth(p); return d; }
            case KW_EXTENSION:
                p_advance(p);
                { AstDecl *d = parse_type_decl(p, DECL_EXTENSION, attrs, mods, loc); leave_depth(p); return d; }
            case KW_CASE: {
                p_advance(p);
                AstDecl *d = make_decl(p, DECL_ENUM_CASE, loc, attrs, mods);
                d->as.enum_case.is_indirect = (mods & MOD_INDIRECT) != 0;
                EnumElemVec elems = {0};
                for (;;) {
                    AstEnumCaseElem el;
                    memset(&el, 0, sizeof(el));
                    el.name = parse_decl_name(p);
                    if (p_at(p, TOK_LPAREN) && !(p->tok.flags & TOK_FLAG_AT_BOL)) {
                        el.has_assoc_params = true;
                        ParamVec pv = {0};
                        p_advance(p);
                        while (!p_at(p, TOK_RPAREN) && !p_at(p, TOK_EOF)) {
                            AstParam ap;
                            memset(&ap, 0, sizeof(ap));
                            /* attributes belong to the type; a label cannot have any */
                            ParserState before = p_save(p);
                            const bool has_attrs = parse_attrs_on(p, true).count > 0;
                            bool has_label = false;
                            if (tok_can_be_arg_label(p->tok) && !p_at_module_selector(p)) {
                                ParserState saved = p_save(p);
                                Token t1 = p_advance(p);
                                bool unlabeled_name = false;
                                if (t1.kind == TOK_UNDERSCORE && tok_can_be_arg_label(p->tok)) {
                                    /* `_ name: T`: the name documents, the element stays unlabeled */
                                    ParserState at_name = p_save(p);
                                    p_advance(p);
                                    unlabeled_name = p_at(p, TOK_COLON);
                                    if (!unlabeled_name) p_restore(p, at_name);
                                }
                                if (p_at(p, TOK_COLON)) {
                                    if (has_attrs) p_error(p, "expected parameter name followed by ':'");
                                    p_advance(p);
                                    has_label = true;
                                    if (!unlabeled_name) ap.label = label_text(p, t1);
                                } else {
                                    p_restore(p, saved);
                                }
                            }
                            if (has_attrs && !has_label) p_restore(p, before);
                            ap.type = parse_type(p);
                            if (p_at_op(p, "...")) {
                                ap.is_variadic = true;
                                p_advance(p);
                            }
                            if (p_at_op(p, "=")) {
                                p_advance(p);
                                ap.default_val = parse_default(p);
                            }
                            ParamVec_push(p->arena, &pv, ap);
                            if (p_at(p, TOK_COMMA)) { p_advance(p); continue; }
                            break;
                        }
                        if (pv.len == 0) p_error(p, "enum case with associated values must have at least one");
                        p_expect(p, TOK_RPAREN, "expected ')' in enum case associated values");
                        el.assoc_params = pv.data;
                        el.assoc_count = pv.len;
                    }
                    if (p_at_op(p, "=")) {
                        p_advance(p);
                        el.raw_value = parse_expr(p);
                        if (!is_raw_value_literal(el.raw_value)) {
                            p_error(p, "raw value for enum case must be a literal");
                        }
                    }
                    EnumElemVec_push(p->arena, &elems, el);
                    if (p_at(p, TOK_COMMA)) { p_advance(p); continue; }
                    break;
                }
                d->as.enum_case.elems = elems.data;
                d->as.enum_case.elem_count = elems.len;
                leave_depth(p);
                return d;
            }
            case KW_FUNC: {
                p_advance(p);
                AstDecl *d = make_decl(p, DECL_FUNC, loc, attrs, mods);
                bool is_operator_func = p->tok.kind == TOK_OP;
                /* Function name or operator name (handling `func !!<T>(...)` / `func <+><T>(...)`
                   where lexer glued the trailing '<' onto the operator token). */
                if (p->tok.kind == TOK_OP) {
                    Token op = p->tok;
                    if (SV_IN(p_text(p, op), "?", "->", ".", "?.", "=")) {
                        p_error(p, "expected identifier in function declaration"); /* punctuation, not operators */
                    }
                    bool split_lt = false;
                    if (op.len > 1 && p->lex.src[op.start + op.len - 1] == '<') {
                        ParserState saved = p_save(p);
                        p->silent_speculative = true;
                        p->tok.start += (op.len - 1);
                        p->tok.len = 1;
                        p->tok.col += (op.len - 1);
                        AstGenericClause dummy_gc;
                        parse_generic_params(p, &dummy_gc);
                        if (p->error_count == saved.error_count && p_at(p, TOK_LPAREN)) {
                            split_lt = true;
                        }
                        p_restore(p, saved);
                    }
                    if (split_lt) {
                        d->as.func_decl.name.name = sv_make(p->lex.src + op.start, op.len - 1);
                        d->as.func_decl.name.loc = tok_loc(p, op);
                        p->tok.start += (op.len - 1);
                        p->tok.len = 1;
                        p->tok.col += (op.len - 1);
                        p->tok.flags |= TOK_FLAG_SPLIT;
                    } else {
                        p_advance(p);
                        d->as.func_decl.name.name = p_text(p, op);
                        d->as.func_decl.name.loc = tok_loc(p, op);
                    }
                } else {
                    d->as.func_decl.name = parse_decl_name(p);
                }
                bool old_cp = p->closure_has_params;
                p->closure_has_params = false; /* a local function is not part of the closure around it */
                if (p_op_starts_with(p, '<')) {
                    parse_generic_params(p, &d->as.func_decl.generics);
                }
                d->as.func_decl.params = parse_param_list(p, &d->as.func_decl.param_count);
                if (p_at(p, TOK_LPAREN)) p_error(p, "cannot have more than one parameter list");
                check_protocol_defaults(p, d);
                if (is_operator_func) check_operator_func(p, d);
                apply_effects(d, parse_effects(p, true));
                if (p_at_op(p, "->")) {
                    p_advance(p);
                    /* Named opaque result type: `-> <R: Collection where ...> R` */
                    if (p_op_starts_with(p, '<')) {
                        parse_generic_params_impl(p, &d->as.func_decl.ret_generics, true);
                    }
                    if (p_at_kw(p, KW_ASYNC)) p_error(p, "'async' may only occur before '->'");
                    d->as.func_decl.ret_type = parse_type(p);
                }
                if (p_at_kw(p, KW_WHERE)) {
                    parse_where_clause(p, &d->as.func_decl.where_clause);
                }
                if (p_at(p, TOK_LBRACE)) {
                    if (p->ctx == CTX_PROTOCOL) p_error(p, "protocol methods must not have bodies");
                    d->as.func_decl.has_body = true;
                    d->as.func_decl.body = parse_stmt_block(p, &d->as.func_decl.body_count);
                    d->as.func_decl.body_end = p->block_end;
                }
                p->closure_has_params = old_cp;
                leave_depth(p);
                return d;
            }
            case KW_INIT: {
                Token it = p_advance(p);
                AstDecl *d = make_decl(p, DECL_INIT, loc, attrs, mods);
                d->as.func_decl.name = make_ident(p, it);
                if (p_op_starts_with(p, '?')) {
                    d->as.func_decl.failable = sv_from_cstr("?");
                    p_consume_op_char(p, '?');
                } else if (p_op_starts_with(p, '!')) {
                    d->as.func_decl.failable = sv_from_cstr("!");
                    p_consume_op_char(p, '!');
                }
                if (p_op_starts_with(p, '<')) {
                    parse_generic_params(p, &d->as.func_decl.generics);
                }
                d->as.func_decl.params = parse_param_list(p, &d->as.func_decl.param_count);
                check_protocol_defaults(p, d);
                apply_effects(d, parse_effects(p, true));
                if (p_at_kw(p, KW_WHERE)) {
                    parse_where_clause(p, &d->as.func_decl.where_clause);
                }
                if (p_at(p, TOK_LBRACE)) {
                    if (p->ctx == CTX_PROTOCOL) p_error(p, "protocol initializers must not have bodies");
                    d->as.func_decl.has_body = true;
                    d->as.func_decl.body = parse_stmt_block(p, &d->as.func_decl.body_count);
                    d->as.func_decl.body_end = p->block_end;
                }
                leave_depth(p);
                return d;
            }
            case KW_DEINIT: {
                p_advance(p);
                AstDecl *d = make_decl(p, DECL_DEINIT, loc, attrs, mods);
                if (p_at(p, TOK_LBRACE)) {
                    d->as.func_decl.has_body = true;
                    d->as.func_decl.body = parse_stmt_block(p, &d->as.func_decl.body_count);
                    d->as.func_decl.body_end = p->block_end;
                } else if (!p->is_interface) {
                    p_error(p, "expected '{' for deinitializer");
                }
                leave_depth(p);
                return d;
            }
            case KW_SUBSCRIPT: {
                const SrcLoc word = tok_loc(p, p_advance(p));
                AstDecl *d = make_decl(p, DECL_SUBSCRIPT, loc, attrs, mods);
                d->as.func_decl.name.loc = word;
                if (p_op_starts_with(p, '<')) {
                    parse_generic_params(p, &d->as.func_decl.generics);
                }
                d->as.func_decl.params = parse_param_list(p, &d->as.func_decl.param_count);
                check_protocol_defaults(p, d);
                if (p_at_op(p, "->")) {
                    p_advance(p);
                    d->as.func_decl.ret_type = parse_type(p);
                } else {
                    p_error(p, "expected '->' for subscript element type");
                }
                if (p_at_kw(p, KW_WHERE)) {
                    parse_where_clause(p, &d->as.func_decl.where_clause);
                }
                if (p_at(p, TOK_LBRACE)) {
                    parse_accessor_or_body(p, &d->as.func_decl.accessors, &d->as.func_decl.accessor_count,
                                           &d->as.func_decl.body, &d->as.func_decl.body_count,
                                           &d->as.func_decl.has_body, true);
                    d->as.func_decl.body_end = p->block_end;
                } else if (!p->is_interface) {
                    p_error(p, "expected '{' in subscript to specify getter and setter implementation");
                }
                leave_depth(p);
                return d;
            }
            case KW_VAR:
                p_advance(p);
                { AstDecl *d = parse_var_decl(p, attrs, mods, loc, false); leave_depth(p); return d; }
            case KW_LET:
                p_advance(p);
                { AstDecl *d = parse_var_decl(p, attrs, mods, loc, true); leave_depth(p); return d; }
            case KW_TYPEALIAS: {
                p_advance(p);
                AstDecl *d = make_decl(p, DECL_TYPEALIAS, loc, attrs, mods);
                d->as.alias_decl.name = parse_decl_name(p);
                if (p_op_starts_with(p, '<')) {
                    parse_generic_params(p, &d->as.alias_decl.generics);
                }
                if (p_at_op(p, "=")) {
                    p_advance(p);
                    d->as.alias_decl.aliased_type = parse_type(p);
                } else {
                    p_error(p, "expected '=' in type alias declaration");
                }
                if (p_at_kw(p, KW_WHERE)) {
                    parse_where_clause(p, &d->as.alias_decl.where_clause);
                }
                note_alias(p, d);
                leave_depth(p);
                return d;
            }
            case KW_ASSOCIATEDTYPE: {
                p_advance(p);
                AstDecl *d = make_decl(p, DECL_ASSOCIATEDTYPE, loc, attrs, mods);
                if (p_at_kw(p, KW_EACH)) p_error(p, "associated types cannot be variadic");
                d->as.alias_decl.name = parse_decl_name(p);
                if (p_at(p, TOK_COLON)) {
                    d->as.alias_decl.inherits = parse_inheritance_clause(p, &d->as.alias_decl.inherit_count, false);
                }
                if (p_at_op(p, "=")) {
                    p_advance(p);
                    d->as.alias_decl.aliased_type = parse_type(p);
                }
                if (p_at_kw(p, KW_WHERE)) {
                    parse_where_clause(p, &d->as.alias_decl.where_clause);
                }
                leave_depth(p);
                return d;
            }
            case KW_PRECEDENCEGROUP: {
                p_advance(p);
                AstDecl *d = make_decl(p, DECL_PRECEDENCEGROUP, loc, attrs, mods);
                parse_precedence_group(p, d);
                leave_depth(p);
                return d;
            }
            case KW_OPERATOR: {
                p_advance(p);
                AstDecl *d = make_decl(p, DECL_OPERATOR, loc, attrs, mods);
                if (attrs.count > 0) p_error(p, "unexpected attribute in operator declaration");
                if (!(mods & MODS_FIXITY)) {
                    p_error(p, "operator must be declared as 'prefix', 'postfix', or 'infix'");
                }
                if ((mods & MOD_POSTFIX) && (p_op_starts_with(p, '?') || p_op_starts_with(p, '!'))) {
                    p_error(p, "postfix operator names starting with '?' or '!' are disallowed");
                }
                if ((p_op_starts_with(p, '?') || p_op_starts_with(p, '!')) && !(p->tok.flags & TOK_FLAG_SPACE_LEFT)) {
                    p_error(p, "'?' and '!' directly after 'operator' are not part of a name");
                }
                if (p_at_op(p, ".") || p_at_op(p, "?.")) p_error(p, "'.' is not allowed in operator names");
                if (p->tok.kind == TOK_OP) {
                    d->as.operator_decl.op = p_text(p, p_advance(p));
                } else {
                    p_error(p, "expected operator symbol");
                }
                if (p_at(p, TOK_COLON)) {
                    if (!(mods & MOD_INFIX)) p_error(p, "only infix operators may declare a precedence");
                    p_advance(p);
                    if (!p_at_plain_reference(p)) p_error(p, "expected precedence group name after ':'");
                    d->as.operator_decl.precedence_group = parse_ident_any(p, true);
                }
                if (p_at(p, TOK_LBRACE)) {
                    p_error(p, "operator should no longer be declared with body");
                }
                leave_depth(p);
                return d;
            }
            case KW_MACRO: {
                p_advance(p);
                AstDecl *d = make_decl(p, DECL_MACRO, loc, attrs, mods);
                d->as.macro_decl.name = parse_decl_name(p);
                if (p_op_starts_with(p, '<')) {
                    parse_generic_params(p, &d->as.macro_decl.generics);
                }
                if (p_at(p, TOK_LPAREN)) {
                    d->as.macro_decl.params = parse_param_list(p, &d->as.macro_decl.param_count);
                } else {
                    p_error(p, "expected '(' for macro parameters");
                }
                if (p_at_op(p, "->")) {
                    p_advance(p);
                    d->as.macro_decl.ret_type = parse_type(p);
                }
                if (p_at_op(p, "=")) {
                    p_advance(p);
                    d->as.macro_decl.init = parse_expr(p);
                }
                if (p_at_kw(p, KW_WHERE)) {
                    parse_where_clause(p, &d->as.macro_decl.where_clause);
                }
                leave_depth(p);
                return d;
            }
            default:
                break;
        }
    }

    if (allow_stmt && !(mods & MOD_CLASS)) { /* a declaration has to follow the modifier `class` */
        AstDecl *d = make_decl(p, DECL_STMT, loc, attrs, mods);
        d->as.stmt_decl.stmt = parse_stmt(p);
        leave_depth(p);
        return d;
    }

    p_error(p, "expected declaration");
    AstDecl *err = make_decl(p, DECL_ERROR, loc, attrs, mods);
    if (!p_at(p, TOK_EOF)) p_advance(p);
    leave_depth(p);
    return err;
}

static AstDecl *parse_decl(Parser *p, bool allow_stmt) {
    p_skip_semis(p);
    const uint32_t start = p->tok.start;
    AstDecl *d = parse_one_decl(p, allow_stmt);
    d->text = text_since(p, start);
    return d;
}

/* Offset of the first byte that is not well-formed UTF-8, or `len`. Such a byte is an error anywhere in
   a file, comments and strings included. */
static uint32_t find_invalid_utf8(const char *src, uint32_t len) {
    const unsigned char *s = (const unsigned char *)src;
    uint32_t i = 0;
    while (i < len) {
        while (len - i >= 64) { /* skip plain ASCII quickly */
            unsigned char any = 0;
            for (uint32_t k = 0; k < 64; k++) any |= s[i + k];
            if (any & 0x80) break;
            i += 64;
        }
        if (i == len) break;
        if (s[i] < 0x80) { i++; continue; }
        uint32_t n = (s[i] & 0xE0) == 0xC0 ? 2 : (s[i] & 0xF0) == 0xE0 ? 3 : (s[i] & 0xF8) == 0xF0 ? 4 : 0;
        if (n == 0 || len - i < n) return i;
        for (uint32_t k = 1; k < n; k++) {
            if ((s[i + k] & 0xC0) != 0x80) return i;
        }
        bool overlong = s[i] < 0xC2 || (s[i] == 0xE0 && s[i + 1] < 0xA0) || (s[i] == 0xF0 && s[i + 1] < 0x90);
        bool surrogate = s[i] == 0xED && s[i + 1] >= 0xA0;
        bool too_large = s[i] > 0xF4 || (s[i] == 0xF4 && s[i + 1] > 0x8F);
        if (overlong || surrogate || too_large) return i;
        i += n;
    }
    return len;
}

/* ---- Operator declarations ---- */

/* `pair` is the index of two letters in `text` that seldom follow each other in source code. Blocks without them are
   skipped quickly, as nearly all files declare no operators. */
static bool contains_text(StrView src, const char *text, uint32_t pair) {
    const uint32_t n = (uint32_t)strlen(text);
    const char *s = src.ptr + pair;
    const char first = text[pair], second = text[pair + 1];
    for (uint32_t at = 0; src.len >= n && at <= src.len - n;) {
        uint32_t end = src.len - n + 1 - at < 64 ? src.len - n + 1 : at + 64;
        unsigned char any = 0;
        for (uint32_t i = at; i < end; i++) any |= (unsigned char)((s[i] == first) & (s[i + 1] == second));
        for (; any && at < end; at++) {
            if (memcmp(src.ptr + at, text, n) == 0) return true;
        }
        at = end;
    }
    return false;
}

/* The condition of the `#if` or `#elseif` just taken, for `scan_operator_decls`. */
static VersionCheck scan_if_condition(Parser *p) {
    VersionCheck version = VERSION_IRRELEVANT;
    if (!(p->tok.flags & TOK_FLAG_AT_BOL)) {
        p->in_if_config_cond = true;
        version = eval_version_check(p, parse_expr(p));
        p->in_if_config_cond = false;
        p->error_count = 0; /* the parser proper reports errors */
    }
    while (!p_at(p, TOK_EOF) && !(p->tok.flags & TOK_FLAG_AT_BOL)) p_advance(p);
    return version;
}

/* Collect the precedence groups and infix operators of a file, in all branches of a `#if` that the language version
   does not exclude. */
static void scan_operator_decls(Arena *arena, StrView src, bool slash_is_operator, DeclVec *groups, DeclVec *ops) {
    if (!contains_text(src, "infix", 3) && !contains_text(src, "precedencegroup", 9)) return;
    Parser p;
    memset(&p, 0, sizeof(p));
    p.arena = arena;
    p.silent_speculative = true;
    lexer_init(&p.lex, src.ptr, src.len);
    p.lex.arena = arena;
    p.lex.slash_is_operator = slash_is_operator;
    p.tok = lexer_next(&p.lex);
    enum { MAX_NESTED = 64 };
    bool decided[MAX_NESTED] = {false}; /* the version chose an earlier branch of this `#if` */
    uint32_t nested = 0;
    while (!p_at(&p, TOK_EOF)) {
        if (p_at(&p, TOK_HASH_IF) || p_at_if_config_boundary(&p)) {
            TokKind directive = p.tok.kind;
            p_advance(&p);
            if (directive == TOK_HASH_ENDIF) {
                if (nested > 0) nested--;
                continue;
            }
            if (directive == TOK_HASH_IF && nested++ < MAX_NESTED) decided[nested - 1] = false;
            VersionCheck version = directive == TOK_HASH_ELSE ? VERSION_IRRELEVANT : scan_if_condition(&p);
            bool *chosen = nested > 0 && nested <= MAX_NESTED ? &decided[nested - 1] : NULL;
            bool excluded = version == VERSION_EXCLUDED || (chosen && *chosen);
            if (chosen && version == VERSION_INCLUDED) *chosen = true;
            if (excluded) skip_excluded_branch(&p);
            continue;
        }
        bool is_group = p_at_kw(&p, KW_PRECEDENCEGROUP), is_infix = p_at_word(&p, "infix");
        SrcLoc loc = tok_loc(&p, p.tok);
        p_advance(&p);
        if (is_group && p_at_plain_reference(&p)) {
            AstDecl *d = make_decl(&p, DECL_PRECEDENCEGROUP, loc, (AstAttrList){0}, 0);
            parse_precedence_group(&p, d);
            if (d->as.precedence_decl.body_raw.len > 0) DeclVec_push(arena, groups, d);
        } else if (is_infix && p_at_kw(&p, KW_OPERATOR)) {
            p_advance(&p);
            if (p.tok.kind != TOK_OP) continue;
            AstDecl *d = make_decl(&p, DECL_OPERATOR, loc, (AstAttrList){0}, MOD_INFIX);
            d->as.operator_decl.op = p_text(&p, p_advance(&p));
            if (p_at(&p, TOK_COLON)) {
                p_advance(&p);
                d->as.operator_decl.precedence_group = make_ident(&p, p.tok);
            }
            DeclVec_push(arena, ops, d);
        }
    }
}

/* A declared group hides a standard one of the same name. */
static OpGroup find_group(const OperatorTable *t, StrView name) {
    for (OpGroup g = GROUP_DECLARED; g < t->group_count; g++) {
        if (sv_eq(t->names[g], name)) return g;
    }
    for (OpGroup g = 0; g < GROUP_UNKNOWN; g++) {
        if (sv_eq_cstr(name, standard_groups[g].name)) return g;
    }
    return GROUP_UNKNOWN;
}

static bool same_names(const StrView *a, uint32_t a_count, const StrView *b, uint32_t b_count) {
    if (a_count != b_count) return false;
    for (uint32_t i = 0; i < a_count; i++) {
        if (!sv_eq(a[i], b[i])) return false;
    }
    return true;
}

static bool same_group(const AstDecl *x, const AstDecl *y) {
    const char *none = "none";
    StrView a = x->as.precedence_decl.associativity, b = y->as.precedence_decl.associativity;
    if (a.len == 0) a = sv_from_cstr(none);
    if (b.len == 0) b = sv_from_cstr(none);
    return sv_eq(a, b) && x->as.precedence_decl.is_assignment == y->as.precedence_decl.is_assignment &&
           same_names(x->as.precedence_decl.higher_than, x->as.precedence_decl.higher_count,
                      y->as.precedence_decl.higher_than, y->as.precedence_decl.higher_count) &&
           same_names(x->as.precedence_decl.lower_than, x->as.precedence_decl.lower_count,
                      y->as.precedence_decl.lower_than, y->as.precedence_decl.lower_count);
}

/* Add to each row the rows of the groups in it. */
static void close_relation(uint64_t *matrix, uint32_t row_words, uint32_t n) {
    for (uint32_t via = 0; via < n; via++) {
        for (uint32_t row = 0; row < n; row++) {
            if (!bit_at(matrix, row_words, row, via)) continue;
            for (uint32_t w = 0; w < row_words; w++) {
                matrix[(size_t)row * row_words + w] |= matrix[(size_t)via * row_words + w];
            }
        }
    }
}

const OperatorTable *parse_operator_table_for(Arena *arena, const StrView *sources, uint32_t source_count,
                                              bool slash_is_operator, const ParseAvailability *names) {
    DeclVec groups = {0}, ops = {0};
    for (uint32_t i = 0; i < source_count; i++) scan_operator_decls(arena, sources[i], slash_is_operator, &groups, &ops);
    if (ops.len == 0 && groups.len == 0 && !names) return NULL;

    OperatorTable *t = ARENA_ALLOC(arena, OperatorTable);
    t->names_of_versions = names;
    enum { MAX_DECLARED_GROUPS = 500 }; /* operators in groups beyond these count as unknown */
    uint32_t declared = groups.len < MAX_DECLARED_GROUPS ? groups.len : MAX_DECLARED_GROUPS;
    uint32_t n = t->group_count = GROUP_DECLARED + declared;
    t->row_words = (n + 63) / 64;
    t->names = ARENA_ALLOC_N(arena, StrView, n);
    t->assocs = ARENA_ALLOC_N(arena, char, n);
    t->assigns = ARENA_ALLOC_N(arena, bool, n);
    size_t matrix_words = (size_t)n * t->row_words;
    t->higher = ARENA_ALLOC_N(arena, uint64_t, matrix_words);
    bool *unusable = ARENA_ALLOC_N(arena, bool, n); /* contradictory or circular */
    unusable[GROUP_UNKNOWN] = true;
    for (OpGroup g = 0; g < GROUP_DECLARED; g++) t->assocs[g] = standard_groups[g].assoc;
    t->assigns[GROUP_ASSIGNMENT] = true;
    for (OpGroup g = GROUP_DECLARED; g < n; g++) {
        const AstDecl *d = groups.data[g - GROUP_DECLARED];
        StrView assoc = d->as.precedence_decl.associativity;
        t->names[g] = d->as.precedence_decl.name.name;
        t->assocs[g] = sv_eq_cstr(assoc, "left") ? 'l' : sv_eq_cstr(assoc, "right") ? 'r' : 'n';
        OpGroup first = find_group(t, t->names[g]);
        t->assigns[g] = d->as.precedence_decl.is_assignment;
        /* Declared twice, such as in two branches of a `#if`: usable if both say the same */
        if (!same_group(d, groups.data[first - GROUP_DECLARED])) unusable[first] = true;
    }

    /* A group binds tighter than another if `lowerThan` steps up from the looser one, then `higherThan` steps
       down from the tighter one, meet at some group. Steps in any other order do not carry over. */
    uint64_t *lower = ARENA_ALLOC_N(arena, uint64_t, matrix_words);
    set_bit(t->higher, t->row_words, GROUP_TERNARY, GROUP_DEFAULT);
    for (OpGroup g = GROUP_ASSIGNMENT, last = GROUP_ASSIGNMENT; ++g < GROUP_UNKNOWN;) {
        if (g == GROUP_DEFAULT) continue;
        set_bit(t->higher, t->row_words, last, g);
        last = g;
    }
    for (OpGroup g = GROUP_DECLARED; g < n; g++) {
        const AstDecl *d = groups.data[g - GROUP_DECLARED];
        if (unusable[find_group(t, t->names[g])]) continue;
        for (uint32_t i = 0; i < d->as.precedence_decl.higher_count; i++) {
            OpGroup other = find_group(t, d->as.precedence_decl.higher_than[i]);
            if (!unusable[other]) set_bit(t->higher, t->row_words, other, g);
        }
        for (uint32_t i = 0; i < d->as.precedence_decl.lower_count; i++) {
            OpGroup other = find_group(t, d->as.precedence_decl.lower_than[i]);
            if (!unusable[other]) set_bit(lower, t->row_words, g, other);
        }
    }
    close_relation(t->higher, t->row_words, n);
    close_relation(lower, t->row_words, n);
    uint64_t *both = ARENA_ALLOC_N(arena, uint64_t, matrix_words);
    for (size_t i = 0; i < matrix_words; i++) both[i] = t->higher[i] | lower[i];
    for (uint32_t row = 0; row < n; row++) {
        for (uint32_t via = 0; via < n; via++) {
            if (!bit_at(lower, t->row_words, row, via)) continue;
            for (uint32_t w = 0; w < t->row_words; w++) {
                both[(size_t)row * t->row_words + w] |= t->higher[(size_t)via * t->row_words + w];
            }
        }
    }
    t->higher = both;
    for (OpGroup g = GROUP_DECLARED; g < n; g++) unusable[g] |= bit_at(t->higher, t->row_words, g, g);
    for (OpGroup g = 0; g < GROUP_DECLARED; g++) {
        OpGroup in_effect = g == GROUP_UNKNOWN ? g : find_group(t, sv_from_cstr(standard_groups[g].name));
        t->in_effect[g] = unusable[in_effect] ? GROUP_UNKNOWN : in_effect;
    }

    uint32_t slots = 8;
    while (slots < ops.len * 2) slots *= 2;
    t->op_mask = slots - 1;
    t->ops = ARENA_ALLOC_N(arena, DeclaredOp, slots);
    for (uint32_t i = 0; i < ops.len; i++) {
        const AstIdent *name = &ops.data[i]->as.operator_decl.precedence_group;
        OpGroup g = name->name.len > 0 ? find_group(t, name->name) : t->in_effect[GROUP_DEFAULT];
        if (unusable[g]) g = GROUP_UNKNOWN;
        DeclaredOp *slot = op_slot(t, ops.data[i]->as.operator_decl.op);
        if (slot->op.len > 0 && slot->group != g) g = GROUP_UNKNOWN; /* declared twice, differently */
        slot->op = ops.data[i]->as.operator_decl.op;
        slot->group = g;
    }
    return t;
}

const OperatorTable *parse_operator_table(Arena *arena, const StrView *sources, uint32_t source_count) {
    return parse_operator_table_for(arena, sources, source_count, false, NULL);
}

const OperatorTable *parse_operator_table_5(Arena *arena, const StrView *sources, uint32_t source_count) {
    return parse_operator_table_for(arena, sources, source_count, true, NULL);
}

SourceFile *parse_source_file(Arena *arena, const char *src, uint32_t len, ParseResult *out_result) {
    const StrView source = sv_make(src, len);
    return parse_source_file_with(arena, src, len, parse_operator_table(arena, &source, 1), out_result);
}

AstType *parse_attribute_type(Arena *arena, const AstAttr *attr) {
    StrView name = attr->name;
    if (name.len < 2 || name.ptr[0] != '@' || !is_custom_attr(name)) return NULL;
    Parser p = {.arena = arena, .is_expansion = true, .place = attr->loc};
    lexer_init(&p.lex, name.ptr + 1, name.len - 1u);
    p.lex.arena = arena;
    p.tok = lexer_next(&p.lex);
    AstType *type = parse_type(&p);
    return !p.error_count && p_at(&p, TOK_EOF) && type && type->kind == TYPE_NAMED ? type : NULL;
}

static SourceFile *parse_source(Arena *arena, const char *src, uint32_t len, const OperatorTable *operators,
                                bool slash_is_operator, const SrcLoc *place, ParseResult *out_result) {
    Parser p;
    memset(&p, 0, sizeof(p));
    p.is_expansion = place != NULL;
    if (place) p.place = *place;
    p.arena = arena;
    p.operators = operators;
    p.allow_trailing_closure = true;
    static const char interface_header[] = "// swift-interface-format-version:";
    p.is_interface = len >= sizeof(interface_header) - 1 &&
                     memcmp(src, interface_header, sizeof(interface_header) - 1) == 0;
    lexer_init(&p.lex, src, len);
    p.lex.arena = arena;
    p.lex.slash_is_operator = slash_is_operator;
    p.tok = lexer_next(&p.lex);

    uint32_t bad_byte = find_invalid_utf8(p.lex.src, len);
    if (bad_byte < len) {
        Token first = p.tok;
        p.tok = (Token){ .kind = TOK_INVALID, .start = bad_byte, .len = 1, .line = 1, .col = 1 };
        for (uint32_t i = 0; i < bad_byte; i++) {
            p.tok.col++;
            if (p.lex.src[i] == '\n') { p.tok.line++; p.tok.col = 1; }
        }
        p_error(&p, "invalid UTF-8 found in source file");
        p.tok = first;
    }
    p_check_lexer(&p, (Token){.line = 1, .col = 1});

    SourceFile *sf = ARENA_ALLOC(arena, SourceFile);
    sf->has_shebang = p.lex.has_shebang;

    DeclVec decls = {0};
    while (!p_at(&p, TOK_EOF) && !p_should_abort(&p)) {
        p_reject_stray_semis(&p);
        if (p_at(&p, TOK_EOF)) break;
        uint32_t before_pos = p.tok.start;
        AstDecl *d = parse_decl(&p, true);
        DeclVec_push(arena, &decls, d);
        /* Guarantee forward progress on any error */
        if (p.tok.start == before_pos && !p_at(&p, TOK_EOF)) {
            p_error(&p, "stalled parser recovery");
            p_advance(&p);
        }
        p_end_of_item(&p, MSG_CONSECUTIVE_STMTS);
    }

    sf->aliases = p.aliases;
    sf->alias_count = p.alias_count;
    sf->decls = decls.data;
    sf->decl_count = decls.len;

    if (out_result) {
        out_result->ok = (p.error_count == 0);
        out_result->error_count = p.error_count;
        out_result->first_error = p.first_error;
        out_result->decl_count = sf->decl_count;
        out_result->node_count = ast_count_nodes(sf);
    }
    return sf;
}

SourceFile *parse_source_file_with(Arena *arena, const char *src, uint32_t len, const OperatorTable *operators,
                                   ParseResult *out_result) {
    return parse_source(arena, src, len, operators, false, NULL, out_result);
}

SourceFile *parse_source_file_5(Arena *arena, const char *src, uint32_t len, const OperatorTable *operators,
                                ParseResult *out_result) {
    return parse_source(arena, src, len, operators, true, NULL, out_result);
}

SourceFile *parse_expansion(Arena *arena, const char *src, uint32_t len, const OperatorTable *operators, bool slash_is_operator,
                            SrcLoc place, ParseResult *out_result) {
    return parse_source(arena, src, len, operators, slash_is_operator, &place, out_result);
}
