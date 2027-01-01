#include "lexer.h"
#include "text_literal.h"

#include <string.h>

static inline bool is_ascii_alpha(unsigned char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

static inline bool is_ascii_digit(unsigned char c) {
    return c >= '0' && c <= '9';
}

static inline bool is_hex_digit(unsigned char c) {
    return is_ascii_digit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

static inline bool is_oct_digit(unsigned char c) {
    return c >= '0' && c <= '7';
}

static inline bool is_bin_digit(unsigned char c) {
    return c == '0' || c == '1';
}

static inline bool is_ident_start_ascii(unsigned char c) {
    return is_ascii_alpha(c) || c == '_';
}

static inline bool is_ident_cont_ascii(unsigned char c) {
    return is_ascii_alpha(c) || is_ascii_digit(c) || c == '_';
}

static inline bool is_ascii_op_char(unsigned char c) {
    switch (c) {
        case '/': case '=': case '-': case '+': case '!': case '*':
        case '%': case '<': case '>': case '&': case '|': case '^':
        case '~': case '?': case '.':
            return true;
        default:
            return false;
    }
}

static inline bool is_ascii_space_or_ctrl(unsigned char c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n' ||
           c == '\v' || c == '\f' || c == 0;
}

/* Decode one UTF-8 scalar. Returns its byte length, or 0 when the bytes are malformed. */
static uint32_t utf8_decode(const unsigned char *s, uint32_t avail, uint32_t *out_cp) {
    if (avail == 0) return 0;
    if (s[0] < 0x80) { *out_cp = s[0]; return 1; }
    uint32_t n = 0, cp = 0;
    if ((s[0] & 0xE0) == 0xC0) { n = 2; cp = s[0] & 0x1Fu; }
    else if ((s[0] & 0xF0) == 0xE0) { n = 3; cp = s[0] & 0x0Fu; }
    else if ((s[0] & 0xF8) == 0xF0) { n = 4; cp = s[0] & 0x07u; }
    else return 0;
    if (avail < n) return 0;
    for (uint32_t i = 1; i < n; i++) {
        if ((s[i] & 0xC0) != 0x80) return 0;
        cp = (cp << 6) | (s[i] & 0x3Fu);
    }
    *out_cp = cp;
    return n;
}

typedef struct CpRange { uint32_t lo, hi; } CpRange;

static bool cp_in_ranges(uint32_t cp, const CpRange *r, size_t n) {
    for (size_t i = 0; i < n; i++) {
        if (cp < r[i].lo) return false; /* tables are sorted */
        if (cp <= r[i].hi) return true;
    }
    return false;
}

/* `operator-head` scalars from the language's lexical grammar (non-ASCII part). */
static bool is_op_head_cp(uint32_t cp) {
    static const CpRange heads[] = {
        {0x00A1, 0x00A7}, {0x00A9, 0x00A9}, {0x00AB, 0x00AC}, {0x00AE, 0x00AE},
        {0x00B0, 0x00B1}, {0x00B6, 0x00B6}, {0x00BB, 0x00BB}, {0x00BF, 0x00BF},
        {0x00D7, 0x00D7}, {0x00F7, 0x00F7}, {0x2016, 0x2017}, {0x2020, 0x2027},
        {0x2030, 0x203E}, {0x2041, 0x2053}, {0x2055, 0x205E}, {0x2190, 0x23FF},
        {0x2500, 0x2775}, {0x2794, 0x2BFF}, {0x2E00, 0x2E7F}, {0x3001, 0x3003},
        {0x3008, 0x3020}, {0x3030, 0x3030},
    };
    return cp_in_ranges(cp, heads, sizeof(heads) / sizeof(heads[0]));
}

/* Scalars that may continue, but not start, an operator. */
static bool is_op_cont_cp(uint32_t cp) {
    static const CpRange conts[] = {
        {0x0300, 0x036F}, {0x1DC0, 0x1DFF}, {0x20D0, 0x20FF},
        {0xFE00, 0xFE0F}, {0xFE20, 0xFE2F}, {0xE0100, 0xE01EF},
    };
    return is_op_head_cp(cp) || cp_in_ranges(cp, conts, sizeof(conts) / sizeof(conts[0]));
}

/* Non-ASCII scalars allowed inside identifiers. */
static bool is_ident_cp(uint32_t cp) {
    static const CpRange idents[] = {
        {0x00A8, 0x00A8}, {0x00AA, 0x00AA}, {0x00AD, 0x00AD}, {0x00AF, 0x00AF},
        {0x00B2, 0x00B5}, {0x00B7, 0x00BA}, {0x00BC, 0x00BE}, {0x00C0, 0x00D6},
        {0x00D8, 0x00F6}, {0x00F8, 0x167F}, {0x1681, 0x180D}, {0x180F, 0x1FFF},
        {0x200B, 0x200D}, {0x202A, 0x202E}, {0x203F, 0x2040}, {0x2054, 0x2054},
        {0x2060, 0x218F}, {0x2460, 0x24FF}, {0x2776, 0x2793}, {0x2C00, 0x2DFF},
        {0x2E80, 0x2FFF}, {0x3004, 0x3007}, {0x3021, 0x302F}, {0x3031, 0xD7FF},
        {0xF900, 0xFD3D}, {0xFD40, 0xFDCF}, {0xFDF0, 0xFE44}, {0xFE47, 0xFFF8},
        {0x10000, 0xEFFFD},
    };
    return cp_in_ranges(cp, idents, sizeof(idents) / sizeof(idents[0]));
}

/* Combining marks may continue an identifier but not start one. */
static bool is_combining_cp(uint32_t cp) {
    return (cp >= 0x0300 && cp <= 0x036F) || (cp >= 0x1DC0 && cp <= 0x1DFF) ||
           (cp >= 0x20D0 && cp <= 0x20FF) || (cp >= 0xFE20 && cp <= 0xFE2F);
}

/* The text between backticks: any mix of characters except control characters, `\` and spacing other than
   a plain space, as long as it does not consist of operator characters or blanks alone. */
static bool is_valid_escaped_name(const unsigned char *s, uint32_t len) {
    bool only_ops = true, blank = true;
    for (uint32_t i = 0, n; i < len; i += n) {
        uint32_t cp = 0;
        n = utf8_decode(s + i, len - i, &cp);
        if (n == 0 || cp < 0x20 || cp == 0x7F || cp == '\\' || cp == 0xA0 || cp == 0x1680 ||
            (cp >= 0x2000 && cp <= 0x200A) || cp == 0x2028 || cp == 0x2029 || cp == 0x202F ||
            cp == 0x205F || cp == 0x3000) return false;
        only_ops &= cp < 0x80 ? is_ascii_op_char((unsigned char)cp) : i == 0 ? is_op_head_cp(cp) : is_op_cont_cp(cp);
        blank &= cp == ' ';
    }
    return !only_ops && !blank;
}

/* Byte length of a non-ASCII identifier scalar at `s`, or 0. */
static uint32_t utf8_ident_len(const unsigned char *s, uint32_t avail) {
    uint32_t cp = 0;
    uint32_t n = utf8_decode(s, avail, &cp);
    return (n > 1 && is_ident_cp(cp)) ? n : 0;
}

/* Byte length of a non-ASCII operator-head scalar at `s`, or 0. */
static uint32_t utf8_op_len(const unsigned char *s, uint32_t avail) {
    uint32_t cp = 0;
    uint32_t n = utf8_decode(s, avail, &cp);
    return (n > 1 && is_op_head_cp(cp)) ? n : 0;
}

bool lexer_is_operator_name(StrView name) {
    if (!name.len) return false;
    const unsigned char *s = (const unsigned char *)name.ptr;
    return *s < 0x80 ? is_ascii_op_char(*s) : utf8_op_len(s, name.len) != 0;
}

/* Byte length of a non-ASCII operator-continuation scalar at `s`, or 0. */
static uint32_t utf8_op_cont_len(const unsigned char *s, uint32_t avail) {
    uint32_t cp = 0;
    uint32_t n = utf8_decode(s, avail, &cp);
    return (n > 1 && is_op_cont_cp(cp)) ? n : 0;
}

static uint32_t utf8_space_len(const unsigned char *s, uint32_t avail) {
    if (avail >= 2 && s[0] == 0xC2 && s[1] == 0xA0) return 2; /* NBSP; no other Unicode space separates tokens */
    return 0;
}

static inline bool is_right_space(const Lexer *lex, uint32_t pos) {
    if (pos >= lex->len) return true;
    unsigned char c = (unsigned char)lex->src[pos];
    if (is_ascii_space_or_ctrl(c)) return true;
    if (c == '/' && pos + 1 < lex->len) {
        unsigned char c2 = (unsigned char)lex->src[pos + 1];
        if (c2 == '/' || c2 == '*') return true;
    }
    return false;
}

static inline void advance(Lexer *lex) {
    if (lex->pos >= lex->len) return;
    unsigned char c = (unsigned char)lex->src[lex->pos++];
    if (c == '\n') {
        lex->line++;
        lex->col = 1;
    } else {
        lex->col++;
    }
}

static inline void advance_n(Lexer *lex, uint32_t n) {
    for (uint32_t i = 0; i < n && lex->pos < lex->len; i++) {
        advance(lex);
    }
}

static inline unsigned char peek_at(const Lexer *lex, uint32_t off) {
    uint32_t idx = lex->pos + off;
    if (idx >= lex->len) return 0;
    return (unsigned char)lex->src[idx];
}

void lexer_init(Lexer *lex, const char *src, uint32_t len) {
    memset(lex, 0, sizeof(*lex));
    lex->src = src ? src : "";
    lex->len = len;
    lex->pos = 0;
    lex->line = 1;
    lex->col = 1;
    lex->can_start_regex = true;

    /* Strip UTF-8 BOM */
    if (lex->len >= 3 &&
        (unsigned char)lex->src[0] == 0xEF &&
        (unsigned char)lex->src[1] == 0xBB &&
        (unsigned char)lex->src[2] == 0xBF) {
        lex->pos = 3;
    }
    /* Skip shebang #!... */
    if (lex->pos + 1 < lex->len && lex->src[lex->pos] == '#' && lex->src[lex->pos + 1] == '!') {
        lex->has_shebang = true;
        while (lex->pos < lex->len && lex->src[lex->pos] != '\n') {
            lex->pos++;
        }
    }
}

static const DeepInterp *deep_node(const Lexer *lex, uint32_t depth) {
    const DeepInterp *node = lex->deep_interp;
    for (uint32_t d = lex->interp_depth; d > depth; d--) node = node->outer;
    return node;
}

InterpFrame lexer_interp(const Lexer *lex, uint32_t depth) {
    return depth <= LEX_NEAR_INTERP ? lex->interp[depth - 1u] : deep_node(lex, depth)->frame;
}

void lexer_restore_interp(Lexer *lex, const Lexer *from, uint32_t depth) {
    memcpy(lex->interp, from->interp, sizeof lex->interp);
    lex->deep_interp = depth > LEX_NEAR_INTERP ? deep_node(from, depth) : NULL;
    lex->interp_depth = depth;
}

/* The node around the innermost one stays; that one is made anew. */
static bool set_interp(Lexer *lex, InterpFrame frame, const DeepInterp *outer) {
    if (lex->interp_depth <= LEX_NEAR_INTERP) {
        lex->interp[lex->interp_depth - 1u] = frame;
        return true;
    }
    if (!lex->arena) return false;
    DeepInterp *node = ARENA_ALLOC(lex->arena, DeepInterp);
    *node = (DeepInterp){frame, outer};
    lex->deep_interp = node;
    return true;
}

static bool enter_interp(Lexer *lex, InterpFrame frame) {
    lex->interp_depth++;
    if (set_interp(lex, frame, lex->deep_interp)) return true;
    lex->interp_depth--;
    return false;
}

static void leave_interp(Lexer *lex) {
    if (!lex->interp_depth) return;
    if (lex->interp_depth > LEX_NEAR_INTERP) lex->deep_interp = lex->deep_interp->outer;
    lex->interp_depth--;
}

/* Parentheses of the innermost interpolation. */
static void set_parens(Lexer *lex, InterpFrame frame, uint32_t count) {
    frame.paren_depth = count;
    (void)set_interp(lex, frame, lex->interp_depth > LEX_NEAR_INTERP ? lex->deep_interp->outer : NULL);
}

void lexer_rewind_to(Lexer *lex, uint32_t pos, uint32_t line, uint32_t col) {
    lex->pos = pos;
    lex->line = line;
    lex->col = col;
}

const char *tok_kind_name(TokKind kind) {
    switch (kind) {
        case TOK_EOF: return "EOF";
        case TOK_INVALID: return "INVALID";
        case TOK_IDENT: return "IDENT";
        case TOK_BACKTICK_IDENT: return "BACKTICK_IDENT";
        case TOK_DOLLAR_IDENT: return "DOLLAR_IDENT";
        case TOK_ATTR: return "ATTR";
        case TOK_HASH_IDENT: return "HASH_IDENT";
        case TOK_HASH_IF: return "#if";
        case TOK_HASH_ELSEIF: return "#elseif";
        case TOK_HASH_ELSE: return "#else";
        case TOK_HASH_ENDIF: return "#endif";
        case TOK_INT: return "INT";
        case TOK_FLOAT: return "FLOAT";
        case TOK_STRING: return "STRING";
        case TOK_STRING_HEAD: return "STRING_HEAD";
        case TOK_STRING_MID: return "STRING_MID";
        case TOK_STRING_TAIL: return "STRING_TAIL";
        case TOK_REGEX: return "REGEX";
        case TOK_LPAREN: return "(";
        case TOK_RPAREN: return ")";
        case TOK_LBRACE: return "{";
        case TOK_RBRACE: return "}";
        case TOK_LBRACKET: return "[";
        case TOK_RBRACKET: return "]";
        case TOK_COMMA: return ",";
        case TOK_SEMI: return ";";
        case TOK_COLON: return ":";
        case TOK_BACKSLASH: return "\\";
        case TOK_AT: return "@";
        case TOK_HASH: return "#";
        case TOK_UNDERSCORE: return "_";
        case TOK_OP: return "OP";
    }
    return "?";
}

KwKind lookup_keyword(StrView s) {
    if (s.len < 2 || s.len > 15) return KW_NONE;
    const char *p = s.ptr;
    switch (p[0]) {
        case 'A':
            if (s.len == 3 && p[1] == 'n' && p[2] == 'y') return KW_ANY_UPPER;
            break;
        case 'P':
            if (s.len == 8 && memcmp(p, "Protocol", 8) == 0) return KW_PROTOCOL_UPPER;
            break;
        case 'S':
            if (s.len == 4 && memcmp(p, "Self", 4) == 0) return KW_SELF_UPPER;
            break;
        case 'T':
            if (s.len == 4 && memcmp(p, "Type", 4) == 0) return KW_TYPE_UPPER;
            break;
        case '_':
            if (s.len == 5 && memcmp(p, "_read", 5) == 0) return KW_READ;
            if (s.len == 7 && memcmp(p, "_modify", 7) == 0) return KW_MODIFY;
            if (s.len == 7 && memcmp(p, "__owned", 7) == 0) return KW_OWNED;
            if (s.len == 8 && memcmp(p, "__shared", 8) == 0) return KW_SHARED;
            break;
        case 'a':
            if (s.len == 2 && p[1] == 's') return KW_AS;
            if (s.len == 3 && p[1] == 'n' && p[2] == 'y') return KW_ANY;
            if (s.len == 5 && memcmp(p, "actor", 5) == 0) return KW_ACTOR;
            if (s.len == 5 && memcmp(p, "async", 5) == 0) return KW_ASYNC;
            if (s.len == 5 && memcmp(p, "await", 5) == 0) return KW_AWAIT;
            if (s.len == 10 && memcmp(p, "assignment", 10) == 0) return KW_PRECEDENCE_ASSIGN;
            if (s.len == 13 && memcmp(p, "associativity", 13) == 0) return KW_PRECEDENCE_ASSOC;
            if (s.len == 14 && memcmp(p, "associatedtype", 14) == 0) return KW_ASSOCIATEDTYPE;
            break;
        case 'b':
            if (s.len == 5 && memcmp(p, "break", 5) == 0) return KW_BREAK;
            if (s.len == 9 && memcmp(p, "borrowing", 9) == 0) return KW_BORROWING;
            break;
        case 'c':
            if (s.len == 4 && memcmp(p, "case", 4) == 0) return KW_CASE;
            if (s.len == 4 && memcmp(p, "copy", 4) == 0) return KW_COPY;
            if (s.len == 5 && memcmp(p, "class", 5) == 0) return KW_CLASS;
            if (s.len == 5 && memcmp(p, "catch", 5) == 0) return KW_CATCH;
            if (s.len == 7 && memcmp(p, "consume", 7) == 0) return KW_CONSUME;
            if (s.len == 8 && memcmp(p, "continue", 8) == 0) return KW_CONTINUE;
            if (s.len == 9 && memcmp(p, "consuming", 9) == 0) return KW_CONSUMING;
            if (s.len == 11 && memcmp(p, "convenience", 11) == 0) return KW_CONVENIENCE;
            break;
        case 'd':
            if (s.len == 2 && p[1] == 'o') return KW_DO;
            if (s.len == 5 && memcmp(p, "defer", 5) == 0) return KW_DEFER;
            if (s.len == 6 && memcmp(p, "deinit", 6) == 0) return KW_DEINIT;
            if (s.len == 6 && memcmp(p, "didSet", 6) == 0) return KW_DIDSET;
            if (s.len == 7 && memcmp(p, "default", 7) == 0) return KW_DEFAULT;
            if (s.len == 7 && memcmp(p, "dynamic", 7) == 0) return KW_DYNAMIC;
            if (s.len == 11 && memcmp(p, "distributed", 11) == 0) return KW_DISTRIBUTED;
            break;
        case 'e':
            if (s.len == 4 && memcmp(p, "else", 4) == 0) return KW_ELSE;
            if (s.len == 4 && memcmp(p, "enum", 4) == 0) return KW_ENUM;
            if (s.len == 4 && memcmp(p, "each", 4) == 0) return KW_EACH;
            if (s.len == 9 && memcmp(p, "extension", 9) == 0) return KW_EXTENSION;
            break;
        case 'f':
            if (s.len == 3 && memcmp(p, "for", 3) == 0) return KW_FOR;
            if (s.len == 4 && memcmp(p, "func", 4) == 0) return KW_FUNC;
            if (s.len == 5 && memcmp(p, "final", 5) == 0) return KW_FINAL;
            if (s.len == 5 && memcmp(p, "false", 5) == 0) return KW_FALSE;
            if (s.len == 11 && memcmp(p, "fileprivate", 11) == 0) return KW_FILEPRIVATE;
            if (s.len == 11 && memcmp(p, "fallthrough", 11) == 0) return KW_FALLTHROUGH;
            break;
        case 'g':
            if (s.len == 3 && memcmp(p, "get", 3) == 0) return KW_GET;
            if (s.len == 5 && memcmp(p, "guard", 5) == 0) return KW_GUARD;
            break;
        case 'h':
            if (s.len == 10 && memcmp(p, "higherThan", 10) == 0) return KW_PRECEDENCE_HIGHER;
            break;
        case 'i':
            if (s.len == 2 && p[1] == 'f') return KW_IF;
            if (s.len == 2 && p[1] == 'n') return KW_IN;
            if (s.len == 2 && p[1] == 's') return KW_IS;
            if (s.len == 4 && memcmp(p, "init", 4) == 0) return KW_INIT;
            if (s.len == 5 && memcmp(p, "infix", 5) == 0) return KW_INFIX;
            if (s.len == 5 && memcmp(p, "inout", 5) == 0) return KW_INOUT;
            if (s.len == 6 && memcmp(p, "import", 6) == 0) return KW_IMPORT;
            if (s.len == 8 && memcmp(p, "indirect", 8) == 0) return KW_INDIRECT;
            if (s.len == 8 && memcmp(p, "internal", 8) == 0) return KW_INTERNAL;
            if (s.len == 8 && memcmp(p, "isolated", 8) == 0) return KW_ISOLATED;
            break;
        case 'l':
            if (s.len == 3 && memcmp(p, "let", 3) == 0) return KW_LET;
            if (s.len == 4 && memcmp(p, "lazy", 4) == 0) return KW_LAZY;
            if (s.len == 9 && memcmp(p, "lowerThan", 9) == 0) return KW_PRECEDENCE_LOWER;
            break;
        case 'm':
            if (s.len == 5 && memcmp(p, "macro", 5) == 0) return KW_MACRO;
            if (s.len == 8 && memcmp(p, "mutating", 8) == 0) return KW_MUTATING;
            break;
        case 'n':
            if (s.len == 3 && memcmp(p, "nil", 3) == 0) return KW_NIL;
            if (s.len == 11 && memcmp(p, "nonisolated", 11) == 0) return KW_NONISOLATED;
            if (s.len == 11 && memcmp(p, "nonmutating", 11) == 0) return KW_NONMUTATING;
            break;
        case 'o':
            if (s.len == 4 && memcmp(p, "open", 4) == 0) return KW_OPEN;
            if (s.len == 8 && memcmp(p, "operator", 8) == 0) return KW_OPERATOR;
            if (s.len == 8 && memcmp(p, "optional", 8) == 0) return KW_OPTIONAL;
            if (s.len == 8 && memcmp(p, "override", 8) == 0) return KW_OVERRIDE;
            break;
        case 'p':
            if (s.len == 6 && memcmp(p, "public", 6) == 0) return KW_PUBLIC;
            if (s.len == 6 && memcmp(p, "prefix", 6) == 0) return KW_PREFIX;
            if (s.len == 7 && memcmp(p, "private", 7) == 0) return KW_PRIVATE;
            if (s.len == 7 && memcmp(p, "package", 7) == 0) return KW_PACKAGE;
            if (s.len == 7 && memcmp(p, "postfix", 7) == 0) return KW_POSTFIX;
            if (s.len == 8 && memcmp(p, "protocol", 8) == 0) return KW_PROTOCOL;
            if (s.len == 15 && memcmp(p, "precedencegroup", 15) == 0) return KW_PRECEDENCEGROUP;
            break;
        case 'r':
            if (s.len == 6 && memcmp(p, "repeat", 6) == 0) return KW_REPEAT;
            if (s.len == 6 && memcmp(p, "return", 6) == 0) return KW_RETURN;
            if (s.len == 8 && memcmp(p, "required", 8) == 0) return KW_REQUIRED;
            if (s.len == 8 && memcmp(p, "rethrows", 8) == 0) return KW_RETHROWS;
            break;
        case 's':
            if (s.len == 3 && memcmp(p, "set", 3) == 0) return KW_SET;
            if (s.len == 4 && memcmp(p, "self", 4) == 0) return KW_SELF;
            if (s.len == 4 && memcmp(p, "some", 4) == 0) return KW_SOME;
            if (s.len == 5 && memcmp(p, "super", 5) == 0) return KW_SUPER;
            if (s.len == 6 && memcmp(p, "static", 6) == 0) return KW_STATIC;
            if (s.len == 6 && memcmp(p, "struct", 6) == 0) return KW_STRUCT;
            if (s.len == 6 && memcmp(p, "switch", 6) == 0) return KW_SWITCH;
            if (s.len == 7 && memcmp(p, "sending", 7) == 0) return KW_SENDING;
            if (s.len == 9 && memcmp(p, "subscript", 9) == 0) return KW_SUBSCRIPT;
            break;
        case 't':
            if (s.len == 3 && memcmp(p, "try", 3) == 0) return KW_TRY;
            if (s.len == 4 && memcmp(p, "true", 4) == 0) return KW_TRUE;
            if (s.len == 5 && memcmp(p, "throw", 5) == 0) return KW_THROW;
            if (s.len == 6 && memcmp(p, "throws", 6) == 0) return KW_THROWS;
            if (s.len == 9 && memcmp(p, "typealias", 9) == 0) return KW_TYPEALIAS;
            break;
        case 'u':
            if (s.len == 6 && memcmp(p, "unsafe", 6) == 0) return KW_UNSAFE;
            if (s.len == 7 && memcmp(p, "unowned", 7) == 0) return KW_UNOWNED;
            break;
        case 'v':
            if (s.len == 3 && memcmp(p, "var", 3) == 0) return KW_VAR;
            break;
        case 'w':
            if (s.len == 4 && memcmp(p, "weak", 4) == 0) return KW_WEAK;
            if (s.len == 5 && memcmp(p, "where", 5) == 0) return KW_WHERE;
            if (s.len == 5 && memcmp(p, "while", 5) == 0) return KW_WHILE;
            if (s.len == 7 && memcmp(p, "willSet", 7) == 0) return KW_WILLSET;
            break;
        default:
            break;
    }
    return KW_NONE;
}

static void skip_ws_and_comments(Lexer *lex, bool *saw_space, bool *saw_nl) {
    *saw_space = (lex->pos == 0);
    *saw_nl = (lex->pos == 0 || lex->col == 1);

    while (lex->pos < lex->len) {
        unsigned char c = (unsigned char)lex->src[lex->pos];
        if (c == ' ' || c == '\t' || c == '\r' || c == '\v' || c == '\f' || c == '\0') {
            *saw_space = true;
            if (c == '\r') {
                lex->pos++;
                if (lex->pos < lex->len && lex->src[lex->pos] == '\n') {
                    lex->pos++;
                }
                lex->line++;
                lex->col = 1;
                *saw_nl = true;
            } else {
                advance(lex);
            }
            continue;
        }
        if (c == '\n') {
            *saw_space = true;
            *saw_nl = true;
            advance(lex);
            continue;
        }
        if (c == '/' && lex->pos + 1 < lex->len) {
            unsigned char c2 = (unsigned char)lex->src[lex->pos + 1];
            if (c2 == '/') {
                *saw_space = true;
                advance_n(lex, 2);
                while (lex->pos < lex->len && lex->src[lex->pos] != '\n' && lex->src[lex->pos] != '\r') {
                    advance(lex);
                }
                continue;
            }
            if (c2 == '*') {
                *saw_space = true;
                advance_n(lex, 2);
                uint32_t depth = 1;
                while (lex->pos < lex->len && depth > 0) {
                    unsigned char bc = (unsigned char)lex->src[lex->pos];
                    if (bc == '/' && lex->pos + 1 < lex->len && lex->src[lex->pos + 1] == '*') {
                        depth++;
                        advance_n(lex, 2);
                    } else if (bc == '*' && lex->pos + 1 < lex->len && lex->src[lex->pos + 1] == '/') {
                        depth--;
                        advance_n(lex, 2);
                    } else {
                        if (bc == '\n') *saw_nl = true;
                        advance(lex);
                    }
                }
                if (depth > 0) {
                    lex->unterminated_comment = true;
                }
                continue;
            }
        }
        if (c >= 0xC0) {
            uint32_t sl = utf8_space_len((const unsigned char *)lex->src + lex->pos, lex->len - lex->pos);
            if (sl > 0) {
                *saw_space = true;
                advance_n(lex, sl);
                continue;
            }
        }
        break;
    }
}

static bool match_hashes(const Lexer *lex, uint32_t pos, uint32_t count) {
    if (pos > lex->len || lex->len - pos < count) return false;
    for (uint32_t i = 0; i < count; i++) {
        if (lex->src[pos + i] != '#') return false;
    }
    return true;
}

/* Scan body of a string literal (starting after opening quote or after interp `)`). */
static Token scan_string_segment(Lexer *lex, uint32_t start, uint32_t line, uint32_t col,
                                   uint8_t base_flags, uint32_t hash_count,
                                   bool is_multiline, bool is_continuation) {
    Token tok;
    memset(&tok, 0, sizeof(tok));
    tok.start = start;
    tok.line = line;
    tok.col = col;
    tok.flags = base_flags;
    if (hash_count > 0) tok.flags |= TOK_FLAG_RAW_STR;
    if (is_multiline) tok.flags |= TOK_FLAG_MULTI_STR;

    while (lex->pos < lex->len) {
        unsigned char c = (unsigned char)lex->src[lex->pos];
        if (c == '\\') {
            if (match_hashes(lex, lex->pos + 1, hash_count)) {
                uint32_t after = lex->pos + 1 + hash_count;
                if (after < lex->len && lex->src[after] == '(') {
                    /* Interpolation! */
                    lex->pos = after + 1;
                    lex->col += 2 + hash_count;
                    if (!is_continuation) {
                        const bool open = enter_interp(lex, (InterpFrame){hash_count, 0, is_multiline});
                        tok.kind = open ? TOK_STRING_HEAD : TOK_INVALID;
                    } else {
                        tok.kind = TOK_STRING_MID;
                    }
                    tok.len = lex->pos - start;
                    lex->can_start_regex = true;
                    return tok;
                }
                /* Escaped character sequence */
                advance_n(lex, 1 + hash_count);
                if (lex->pos < lex->len) {
                    unsigned char ec = (unsigned char)lex->src[lex->pos];
                    if (ec == '\r') {
                        advance(lex);
                        if (lex->pos < lex->len && lex->src[lex->pos] == '\n') advance(lex);
                    } else {
                        advance(lex);
                    }
                }
                continue;
            }
            advance(lex);
            continue;
        }
        if (c == '"') {
            if (is_multiline) {
                if (lex->pos + 2 < lex->len &&
                    lex->src[lex->pos + 1] == '"' &&
                    lex->src[lex->pos + 2] == '"' &&
                    match_hashes(lex, lex->pos + 3, hash_count)) {
                    advance_n(lex, 3 + hash_count);
                    if (is_continuation) {
                        leave_interp(lex);
                        tok.kind = TOK_STRING_TAIL;
                    } else {
                        tok.kind = TOK_STRING;
                    }
                    tok.len = lex->pos - start;
                    if (is_right_space(lex, lex->pos)) tok.flags |= TOK_FLAG_SPACE_RIGHT;
                    lex->can_start_regex = false;
                    return tok;
                }
                advance(lex);
                continue;
            } else {
                if (match_hashes(lex, lex->pos + 1, hash_count)) {
                    advance_n(lex, 1 + hash_count);
                    if (is_continuation) {
                        leave_interp(lex);
                        tok.kind = TOK_STRING_TAIL;
                    } else {
                        tok.kind = TOK_STRING;
                    }
                    tok.len = lex->pos - start;
                    if (is_right_space(lex, lex->pos)) tok.flags |= TOK_FLAG_SPACE_RIGHT;
                    lex->can_start_regex = false;
                    return tok;
                }
                advance(lex);
                continue;
            }
        }
        if (!is_multiline && (c == '\n' || c == '\r')) {
            /* Unterminated single-line string */
            if (is_continuation) leave_interp(lex);
            tok.kind = TOK_INVALID;
            tok.len = lex->pos - start;
            lex->can_start_regex = false;
            return tok;
        }
        advance(lex);
    }

    if (is_continuation) leave_interp(lex);
    tok.kind = TOK_INVALID;
    tok.len = lex->pos - start;
    lex->can_start_regex = false;
    return tok;
}

/* #/.../#, whatever is wrong with it: nothing else begins like it. */
static Token scan_extended_regex(Lexer *lex, uint32_t start, uint32_t line, uint32_t col, uint8_t base_flags) {
    bool many_lines;
    const char *wrong;
    const uint32_t end = start + text_regex_length(sv_make(lex->src + start, lex->len - start), &many_lines, &wrong);
    while (lex->pos < end) advance(lex);
    Token tok = {.kind = wrong ? TOK_INVALID : TOK_REGEX, .flags = base_flags | TOK_FLAG_RAW_STR, .start = start,
                 .len = end - start, .line = line, .col = col};
    if (is_right_space(lex, lex->pos)) tok.flags |= TOK_FLAG_SPACE_RIGHT;
    lex->can_start_regex = false;
    return tok;
}

static bool is_ident_start_at(const Lexer *lex, uint32_t pos) {
    if (pos >= lex->len) return false;
    const unsigned char *s = (const unsigned char *)lex->src + pos;
    uint32_t cp = 0;
    return is_ident_start_ascii(*s) ||
           (utf8_decode(s, lex->len - pos, &cp) > 1 && is_ident_cp(cp) && !is_combining_cp(cp));
}

static bool try_scan_bare_regex(Lexer *lex, uint32_t start, uint32_t line, uint32_t col,
                                uint8_t base_flags, Token *out) {
    if (!lex->can_start_regex && !(base_flags & TOK_FLAG_AT_BOL)) return false;
    if (start < lex->no_bare_regex_line_end) return false;
    if (start + 1 >= lex->len) return false;
    unsigned char first = (unsigned char)lex->src[start + 1];
    /* SE-0354: bare regex cannot start with whitespace, tab, newline, /, *, or be empty */
    if (first == ' ' || first == '\t' || first == '\n' || first == '\r' ||
        first == '/' || first == '*' || first == ')') {
        return false;
    }

    uint32_t p = start + 1;
    uint32_t class_depth = 0, open_parens = 0;
    uint32_t escape_end = 0; /* just after the last `\x` */
    bool closed = false;
    bool has_named_capture = false;
    while (p < lex->len) {
        unsigned char c = (unsigned char)lex->src[p];
        if (c == '\n' || c == '\r') break;
        if ((c && c < ' ') || c == 0x7F) return false;
        if (c == '\\') {
            p++;
            if (p >= lex->len || lex->src[p] == '\n' || lex->src[p] == '\r') break;
            p++;
            escape_end = p;
            continue;
        }
        if (c == '(' && class_depth == 0) {
            open_parens++;
            /* Allow SE-0354 named-capture bare regexes (?'name'...), (?<name>...), (?P<name>...)
             * even when slash_is_operator is set for legacy language mode 5. */
            if (lex->slash_is_operator && !has_named_capture && p + 4 < lex->len && lex->src[p + 1] == '?') {
                uint32_t q = p + 2;
                char close = '\0';
                if (lex->src[q] == '\'' || lex->src[q] == '<') {
                    close = lex->src[q] == '\'' ? '\'' : '>';
                    q++;
                } else if (lex->src[q] == 'P' && q + 1 < lex->len && lex->src[q + 1] == '<') {
                    close = '>';
                    q += 2;
                }
                if (close && is_ident_start_at(lex, q)) {
                    uint32_t n = q;
                    while (n < lex->len) {
                        unsigned char nc = (unsigned char)lex->src[n];
                        if (is_ident_cont_ascii(nc)) {
                            n++;
                        } else if (nc >= 0x80) {
                            uint32_t ul = utf8_ident_len((const unsigned char *)lex->src + n, lex->len - n);
                            if (ul == 0) break;
                            n += ul;
                        } else {
                            break;
                        }
                    }
                    if (n < lex->len && lex->src[n] == close) has_named_capture = true;
                }
            }
        } else if (c == ')' && class_depth == 0) {
            /* This `)` closes something opened before the `/`, which is thus an operator: `f(/a).g(/b)` */
            if (open_parens == 0) return false;
            open_parens--;
        }
        if (c == '[') {
            class_depth++;
            p++;
            continue;
        }
        if (c == ']' && class_depth > 0) {
            class_depth--;
            p++;
            continue;
        }
        if (c == '/') {
            /* The first unescaped `/` ends the literal, also inside `[...]`. No space or tab may precede it, unless
               that is escaped, and it must not begin a comment. */
            char next = p + 1 < lex->len ? lex->src[p + 1] : '\0';
            bool after_space = (lex->src[p - 1] == ' ' || lex->src[p - 1] == '\t') && escape_end != p;
            if (after_space || next == '/' || next == '*') return false;
            closed = true;
            p++;
            break;
        }
        p++;
    }
    if (!closed) {
        if (!lex->slash_is_operator) lex->no_bare_regex_line_end = p; /* no unescaped `/` is left on this line */
        return false;
    }
    if (lex->slash_is_operator && !has_named_capture) return false;

    lex->col += (p - lex->pos);
    lex->pos = p;
    memset(out, 0, sizeof(*out));
    out->kind = TOK_REGEX;
    out->flags = base_flags;
    out->start = start;
    out->len = p - start;
    out->line = line;
    out->col = col;
    if (is_right_space(lex, lex->pos)) out->flags |= TOK_FLAG_SPACE_RIGHT;
    lex->can_start_regex = false;
    return true;
}

static void scan_ident_chars(Lexer *lex) {
    while (lex->pos < lex->len) {
        unsigned char c = (unsigned char)lex->src[lex->pos];
        if (is_ident_cont_ascii(c) || c == '$') {
            advance(lex);
        } else if (c >= 0x80) {
            const unsigned char *s = (const unsigned char *)lex->src + lex->pos;
            uint32_t avail = lex->len - lex->pos;
            uint32_t n = utf8_ident_len(s, avail);
            if (n == 0) break;
            advance_n(lex, n);
        } else {
            break;
        }
    }
}

static bool kw_allows_regex_after(KwKind kw) {
    switch (kw) {
        case KW_RETURN: case KW_THROW: case KW_CASE: case KW_WHERE:
        case KW_IN: case KW_IF: case KW_ELSE: case KW_GUARD:
        case KW_WHILE: case KW_SWITCH: case KW_TRY: case KW_AWAIT:
        case KW_UNSAFE: case KW_AS: case KW_IS: case KW_DO:
        case KW_REPEAT: case KW_LET: case KW_VAR: case KW_CONSUME:
        case KW_COPY: case KW_EACH: case KW_CATCH:
            return true;
        default:
            return false;
    }
}

static Token scan_number(Lexer *lex, uint32_t start, uint32_t line, uint32_t col, uint8_t flags) {
    Token tok;
    memset(&tok, 0, sizeof(tok));
    tok.start = start;
    tok.line = line;
    tok.col = col;
    tok.flags = flags;
    bool is_float = false;
    bool malformed = false;
    bool complete = false; /* `1.5` can be directly followed by a word, as in `1.5as Float` */

    unsigned char c = (unsigned char)lex->src[lex->pos];
    if (c == '0' && lex->pos + 1 < lex->len) {
        unsigned char c2 = (unsigned char)lex->src[lex->pos + 1];
        if (c2 == 'x') {
            advance_n(lex, 2);
            malformed = !is_hex_digit(peek_at(lex, 0));
            while (lex->pos < lex->len && (is_hex_digit((unsigned char)lex->src[lex->pos]) || lex->src[lex->pos] == '_')) {
                advance(lex);
            }
            if (lex->pos + 1 < lex->len && lex->src[lex->pos] == '.' && is_hex_digit((unsigned char)lex->src[lex->pos + 1])) {
                /* A hex fraction requires a `p` exponent; otherwise `.` starts a member (`0xff.description`). */
                uint32_t look = lex->pos + 1;
                while (look < lex->len && (is_hex_digit((unsigned char)lex->src[look]) || lex->src[look] == '_')) {
                    look++;
                }
                uint32_t digits = look + 1;
                if (digits < lex->len && (lex->src[digits] == '+' || lex->src[digits] == '-')) digits++;
                if (look < lex->len && (lex->src[look] == 'p' || lex->src[look] == 'P') &&
                    digits < lex->len && is_ascii_digit((unsigned char)lex->src[digits])) {
                    is_float = true;
                    advance_n(lex, look - lex->pos);
                } else if (is_ascii_digit((unsigned char)lex->src[lex->pos + 1])) {
                    malformed = true;              /* `0x1.8` cannot be a member */
                    advance_n(lex, look - lex->pos);
                }
            }
            if (lex->pos < lex->len && (lex->src[lex->pos] == 'p' || lex->src[lex->pos] == 'P')) {
                is_float = true;
                advance(lex);
                if (lex->pos < lex->len && (lex->src[lex->pos] == '+' || lex->src[lex->pos] == '-')) advance(lex);
                if (!is_ascii_digit(peek_at(lex, 0))) malformed = true;
                while (lex->pos < lex->len && (is_ascii_digit((unsigned char)lex->src[lex->pos]) || lex->src[lex->pos] == '_')) {
                    advance(lex);
                }
            }
            goto finish;
        }
        if (c2 == 'b') {
            advance_n(lex, 2);
            malformed = !is_bin_digit(peek_at(lex, 0));
            while (lex->pos < lex->len && (is_bin_digit((unsigned char)lex->src[lex->pos]) || lex->src[lex->pos] == '_')) {
                advance(lex);
            }
            goto finish;
        }
        if (c2 == 'o') {
            advance_n(lex, 2);
            malformed = !is_oct_digit(peek_at(lex, 0));
            while (lex->pos < lex->len && (is_oct_digit((unsigned char)lex->src[lex->pos]) || lex->src[lex->pos] == '_')) {
                advance(lex);
            }
            goto finish;
        }
    }

    while (lex->pos < lex->len && (is_ascii_digit((unsigned char)lex->src[lex->pos]) || lex->src[lex->pos] == '_')) {
        advance(lex);
    }
    if (lex->pos + 1 < lex->len && lex->src[lex->pos] == '.' && is_ascii_digit((unsigned char)lex->src[lex->pos + 1])) {
        is_float = true;
        advance(lex);
        while (lex->pos < lex->len && (is_ascii_digit((unsigned char)lex->src[lex->pos]) || lex->src[lex->pos] == '_')) {
            advance(lex);
        }
        complete = (peek_at(lex, 0) | 0x20) != 'e';
    }
    if (lex->pos < lex->len && (lex->src[lex->pos] == 'e' || lex->src[lex->pos] == 'E')) {
        uint32_t look = lex->pos + 1;
        if (look < lex->len && (lex->src[look] == '+' || lex->src[look] == '-')) look++;
        if (look < lex->len && is_ascii_digit((unsigned char)lex->src[look])) {
            is_float = true;
            advance(lex);
            if (lex->pos < lex->len && (lex->src[lex->pos] == '+' || lex->src[lex->pos] == '-')) advance(lex);
            while (lex->pos < lex->len && (is_ascii_digit((unsigned char)lex->src[lex->pos]) || lex->src[lex->pos] == '_')) {
                advance(lex);
            }
        }
    }

finish:
    /* Trailing identifier characters make the whole literal invalid (`0b12`, `0QWERTY`, `1.0e`). */
    if (!complete && lex->pos < lex->len && is_ident_cont_ascii((unsigned char)lex->src[lex->pos])) {
        malformed = true;
        scan_ident_chars(lex);
    }
    tok.kind = malformed ? TOK_INVALID : is_float ? TOK_FLOAT : TOK_INT;
    tok.len = lex->pos - start;
    if (is_right_space(lex, lex->pos)) tok.flags |= TOK_FLAG_SPACE_RIGHT;
    lex->can_start_regex = false;
    return tok;
}

Token lexer_next(Lexer *lex) {
    bool saw_space = false;
    bool saw_nl = false;
    skip_ws_and_comments(lex, &saw_space, &saw_nl);

    uint8_t flags = 0;
    if (saw_nl) flags |= TOK_FLAG_AT_BOL;
    if (saw_space) flags |= TOK_FLAG_SPACE_LEFT;

    uint32_t start = lex->pos;
    uint32_t line = lex->line;
    uint32_t col = lex->col;

    Token tok;
    memset(&tok, 0, sizeof(tok));
    tok.start = start;
    tok.line = line;
    tok.col = col;
    tok.flags = flags;

    if (lex->pos >= lex->len) {
        tok.kind = TOK_EOF;
        tok.flags |= TOK_FLAG_SPACE_RIGHT;
        return tok;
    }

    unsigned char c = (unsigned char)lex->src[lex->pos];

    /* Single-character delimiters */
    switch (c) {
        case '(':
            advance(lex);
            if (lex->interp_depth > 0) {
                const InterpFrame f = lexer_interp(lex, lex->interp_depth);
                set_parens(lex, f, f.paren_depth + 1);
            }
            tok.kind = TOK_LPAREN;
            tok.len = 1;
            if (is_right_space(lex, lex->pos)) tok.flags |= TOK_FLAG_SPACE_RIGHT;
            lex->can_start_regex = true;
            return tok;
        case ')':
            advance(lex);
            if (lex->interp_depth > 0) {
                const InterpFrame f = lexer_interp(lex, lex->interp_depth);
                if (f.paren_depth > 0) {
                    set_parens(lex, f, f.paren_depth - 1);
                } else {
                    /* Resume scanning string literal after interpolation */
                    return scan_string_segment(lex, start, line, col, flags,
                                               f.hash_count, f.is_multiline, true);
                }
            }
            tok.kind = TOK_RPAREN;
            tok.len = 1;
            if (is_right_space(lex, lex->pos)) tok.flags |= TOK_FLAG_SPACE_RIGHT;
            lex->can_start_regex = false;
            return tok;
        case '{':
            advance(lex);
            tok.kind = TOK_LBRACE;
            tok.len = 1;
            if (is_right_space(lex, lex->pos)) tok.flags |= TOK_FLAG_SPACE_RIGHT;
            lex->can_start_regex = true;
            return tok;
        case '}':
            advance(lex);
            tok.kind = TOK_RBRACE;
            tok.len = 1;
            if (is_right_space(lex, lex->pos)) tok.flags |= TOK_FLAG_SPACE_RIGHT;
            lex->can_start_regex = false;
            return tok;
        case '[':
            advance(lex);
            tok.kind = TOK_LBRACKET;
            tok.len = 1;
            if (is_right_space(lex, lex->pos)) tok.flags |= TOK_FLAG_SPACE_RIGHT;
            lex->can_start_regex = true;
            return tok;
        case ']':
            advance(lex);
            tok.kind = TOK_RBRACKET;
            tok.len = 1;
            if (is_right_space(lex, lex->pos)) tok.flags |= TOK_FLAG_SPACE_RIGHT;
            lex->can_start_regex = false;
            return tok;
        case ',':
            advance(lex);
            tok.kind = TOK_COMMA;
            tok.len = 1;
            if (is_right_space(lex, lex->pos)) tok.flags |= TOK_FLAG_SPACE_RIGHT;
            lex->can_start_regex = true;
            return tok;
        case ';':
            advance(lex);
            tok.kind = TOK_SEMI;
            tok.len = 1;
            if (is_right_space(lex, lex->pos)) tok.flags |= TOK_FLAG_SPACE_RIGHT;
            lex->can_start_regex = true;
            return tok;
        case ':':
            advance(lex);
            tok.kind = TOK_COLON;
            tok.len = 1;
            if (is_right_space(lex, lex->pos)) tok.flags |= TOK_FLAG_SPACE_RIGHT;
            lex->can_start_regex = true;
            return tok;
        case '\\':
            advance(lex);
            tok.kind = TOK_BACKSLASH;
            tok.len = 1;
            if (is_right_space(lex, lex->pos)) tok.flags |= TOK_FLAG_SPACE_RIGHT;
            lex->can_start_regex = false;
            return tok;
        default:
            break;
    }

    /* String literals */
    if (c == '"') {
        if (peek_at(lex, 1) == '"' && peek_at(lex, 2) == '"') {
            advance_n(lex, 3);
            return scan_string_segment(lex, start, line, col, flags, 0, true, false);
        }
        advance(lex);
        return scan_string_segment(lex, start, line, col, flags, 0, false, false);
    }

    /* Hash constructs: raw strings #"..."#, extended regex #/.../#, #if/#elseif/#else/#endif, #ident */
    if (c == '#') {
        uint32_t hashes = 0;
        uint32_t p = lex->pos;
        while (p < lex->len && lex->src[p] == '#') {
            hashes++;
            p++;
        }
        if (p < lex->len && lex->src[p] == '"') {
            advance_n(lex, hashes);
            if (text_opens_long(lex->src + p, lex->src + lex->len, hashes)) {
                advance_n(lex, 3);
                return scan_string_segment(lex, start, line, col, flags, hashes, true, false);
            }
            advance(lex);
            return scan_string_segment(lex, start, line, col, flags, hashes, false, false);
        }
        if (p < lex->len && lex->src[p] == '/') {
            return scan_extended_regex(lex, start, line, col, flags);
        }
        if (hashes == 1 && is_ident_start_at(lex, p)) {
            advance(lex); /* '#' */
            scan_ident_chars(lex);
            tok.len = lex->pos - start;
            StrView text = sv_make(lex->src + start, tok.len);
            if (sv_eq_cstr(text, "#if")) {
                tok.kind = TOK_HASH_IF;
                lex->can_start_regex = true;
            } else if (sv_eq_cstr(text, "#elseif")) {
                tok.kind = TOK_HASH_ELSEIF;
                lex->can_start_regex = true;
            } else if (sv_eq_cstr(text, "#else")) {
                tok.kind = TOK_HASH_ELSE;
                lex->can_start_regex = true;
            } else if (sv_eq_cstr(text, "#endif")) {
                tok.kind = TOK_HASH_ENDIF;
                lex->can_start_regex = false;
            } else {
                tok.kind = TOK_HASH_IDENT;
                lex->can_start_regex = false;
            }
            if (is_right_space(lex, lex->pos)) tok.flags |= TOK_FLAG_SPACE_RIGHT;
            return tok;
        }
        advance(lex);
        tok.kind = TOK_HASH;
        tok.len = 1;
        if (is_right_space(lex, lex->pos)) tok.flags |= TOK_FLAG_SPACE_RIGHT;
        lex->can_start_regex = false;
        return tok;
    }

    /* Attributes @name */
    if (c == '@') {
        advance(lex);
        if (is_ident_start_at(lex, lex->pos)) {
            scan_ident_chars(lex);
            tok.kind = TOK_ATTR;
            tok.len = lex->pos - start;
        } else if (peek_at(lex, 0) == '`') { /* escaped attribute name: @`odd name` */
            uint32_t end = lex->pos + 1;
            while (end < lex->len && lex->src[end] != '`' && lex->src[end] != '\n' && lex->src[end] != '\r') end++;
            const unsigned char *name = (const unsigned char *)lex->src + lex->pos + 1;
            bool valid = end < lex->len && lex->src[end] == '`' && is_valid_escaped_name(name, end - lex->pos - 1);
            if (valid) advance_n(lex, end + 1 - lex->pos);
            tok.kind = valid ? TOK_ATTR : TOK_AT;
            tok.len = lex->pos - start;
        } else {
            tok.kind = TOK_AT;
            tok.len = 1;
        }
        if (is_right_space(lex, lex->pos)) tok.flags |= TOK_FLAG_SPACE_RIGHT;
        lex->can_start_regex = false;
        return tok;
    }

    /* Backtick-escaped identifiers */
    if (c == '`') {
        advance(lex);
        while (lex->pos < lex->len && lex->src[lex->pos] != '`' &&
               lex->src[lex->pos] != '\n' && lex->src[lex->pos] != '\r') {
            advance(lex);
        }
        if (lex->pos < lex->len && lex->src[lex->pos] == '`') {
            bool valid = is_valid_escaped_name((const unsigned char *)lex->src + start + 1, lex->pos - start - 1);
            advance(lex);
            tok.kind = valid ? TOK_BACKTICK_IDENT : TOK_INVALID;
        } else {
            tok.kind = TOK_INVALID;
        }
        tok.len = lex->pos - start;
        if (is_right_space(lex, lex->pos)) tok.flags |= TOK_FLAG_SPACE_RIGHT;
        lex->can_start_regex = false;
        return tok;
    }

    /* Dollar identifiers ($0, $1, $foo) */
    if (c == '$') {
        advance(lex);
        scan_ident_chars(lex);
        tok.len = lex->pos - start;
        tok.kind = tok.len > 1 ? TOK_DOLLAR_IDENT : TOK_INVALID; /* a lone `$` is not an identifier */
        if (is_right_space(lex, lex->pos)) tok.flags |= TOK_FLAG_SPACE_RIGHT;
        lex->can_start_regex = false;
        return tok;
    }

    /* Numbers */
    if (is_ascii_digit(c)) {
        return scan_number(lex, start, line, col, flags);
    }

    /* Bare regex literal /.../ */
    if (c == '/') {
        if (try_scan_bare_regex(lex, start, line, col, flags, &tok)) {
            return tok;
        }
    }

    /* Operators (ASCII & common Unicode) */
    if (is_ascii_op_char(c) ||
        (c >= 0xC0 && utf8_op_len((const unsigned char *)lex->src + lex->pos, lex->len - lex->pos) > 0)) {
        bool started_with_dot = (c == '.');
        if (started_with_dot) {
            while (lex->pos < lex->len && lex->src[lex->pos] == '.') {
                advance(lex);
            }
            /* Include operator chars after dots in e.g. ..< */
            while (lex->pos < lex->len) {
                unsigned char oc = (unsigned char)lex->src[lex->pos];
                if (is_ascii_op_char(oc)) {
                    if (oc == '/' && lex->pos + 1 < lex->len &&
                        (lex->src[lex->pos + 1] == '/' || lex->src[lex->pos + 1] == '*')) {
                        break;
                    }
                    advance(lex);
                } else {
                    uint32_t ol = utf8_op_cont_len((const unsigned char *)lex->src + lex->pos, lex->len - lex->pos);
                    if (ol == 0) break;
                    advance_n(lex, ol);
                }
            }
        } else {
            while (lex->pos < lex->len) {
                unsigned char oc = (unsigned char)lex->src[lex->pos];
                /* Don't swallow comment start inside an operator */
                if (oc == '/' && lex->pos + 1 < lex->len &&
                    (lex->src[lex->pos + 1] == '/' || lex->src[lex->pos + 1] == '*')) {
                    break;
                }
                /* `!/re/.isEmpty`: the operand of a prefix operator can be a regex literal */
                if (oc == '/' && lex->pos == start + 1 && lex->can_start_regex && strchr("!&-", c)) {
                    uint32_t pos = lex->pos, at_col = lex->col;
                    Token regex;
                    bool is_regex = try_scan_bare_regex(lex, pos, line, at_col, flags, &regex);
                    lex->pos = pos;
                    lex->col = at_col;
                    lex->can_start_regex = true;
                    if (is_regex) break;
                }
                if (oc == '.') {
                    /* Stop before `.` unless this is `?.` (and NOT `?...` variadic optional!) */
                    if (lex->pos == start + 1 && lex->src[start] == '?' &&
                        !(lex->pos + 1 < lex->len && lex->src[lex->pos + 1] == '.')) {
                        advance(lex);
                    }
                    break;
                }
                if (is_ascii_op_char(oc)) {
                    advance(lex);
                } else if (oc >= 0xC0) {
                    uint32_t ol = utf8_op_cont_len((const unsigned char *)lex->src + lex->pos, lex->len - lex->pos);
                    if (ol > 0) {
                        advance_n(lex, ol);
                    } else {
                        break;
                    }
                } else {
                    break;
                }
            }
        }
        tok.kind = TOK_OP;
        tok.len = lex->pos - start;
        for (uint32_t i = start; i + 1 < lex->pos; i++) {
            if (lex->src[i] == '*' && lex->src[i + 1] == '/') {
                tok.kind = TOK_INVALID; /* stray end of block comment */
                break;
            }
        }
        if (is_right_space(lex, lex->pos)) tok.flags |= TOK_FLAG_SPACE_RIGHT;
        /* Postfix !/? without trailing space? In Swift `x!/2` is possible, so if `!` or `?` attached on left, regex unlikely */
        if ((tok.len == 1 && (lex->src[start] == '!' || lex->src[start] == '?')) &&
            !(tok.flags & TOK_FLAG_SPACE_LEFT) && (tok.flags & TOK_FLAG_SPACE_RIGHT)) {
            /* `x! / y` divides; the operand of `try!` can be a literal */
            lex->can_start_regex = start >= 3 && memcmp(lex->src + start - 3, "try", 3) == 0 &&
                                   (start == 3 || !(is_ident_cont_ascii((unsigned char)lex->src[start - 4]) ||
                                                    (unsigned char)lex->src[start - 4] >= 0x80 ||
                                                    strchr(".`$", lex->src[start - 4])));
        } else if (tok.len == 1 && lex->src[start] == '.' ) {
            lex->can_start_regex = false;
        } else if (tok.len == 2 && lex->src[start] == '?' && lex->src[start + 1] == '.') {
            lex->can_start_regex = false;
        } else {
            lex->can_start_regex = true;
        }
        return tok;
    }

    /* Identifiers & keywords */
    if (is_ident_start_at(lex, lex->pos)) {
        scan_ident_chars(lex);
        tok.len = lex->pos - start;
        StrView text = sv_make(lex->src + start, tok.len);
        if (tok.len == 1 && text.ptr[0] == '_') {
            tok.kind = TOK_UNDERSCORE;
            lex->can_start_regex = false;
        } else {
            tok.kind = TOK_IDENT;
            tok.kw = lookup_keyword(text);
            lex->can_start_regex = kw_allows_regex_after(tok.kw);
        }
        if (is_right_space(lex, lex->pos)) tok.flags |= TOK_FLAG_SPACE_RIGHT;
        return tok;
    }

    /* Unknown / stray byte or a scalar that belongs to neither identifiers nor operators */
    uint32_t bad_cp = 0;
    uint32_t bad_len = utf8_decode((const unsigned char *)lex->src + lex->pos, lex->len - lex->pos, &bad_cp);
    advance_n(lex, bad_len > 0 ? bad_len : 1);
    tok.kind = TOK_INVALID;
    tok.len = lex->pos - start;
    if (is_right_space(lex, lex->pos)) tok.flags |= TOK_FLAG_SPACE_RIGHT;
    lex->can_start_regex = false;
    return tok;
}
