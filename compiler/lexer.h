#ifndef RAPIDC_LEXER_H
#define RAPIDC_LEXER_H

#include "arena.h"
#include <stdbool.h>
#include <stdint.h>

typedef enum TokKind {
    TOK_EOF = 0,
    TOK_INVALID,

    /* Identifiers & directives */
    TOK_IDENT,
    TOK_BACKTICK_IDENT,
    TOK_DOLLAR_IDENT,
    TOK_ATTR,           /* @name */
    TOK_HASH_IDENT,     /* #file, #selector, #Preview, etc. */
    TOK_HASH_IF,        /* #if */
    TOK_HASH_ELSEIF,    /* #elseif */
    TOK_HASH_ELSE,      /* #else */
    TOK_HASH_ENDIF,     /* #endif */

    /* Literals */
    TOK_INT,
    TOK_FLOAT,
    TOK_STRING,         /* "..." / """...""" / #"..."# (no interp) */
    TOK_STRING_HEAD,    /* "abc\( */
    TOK_STRING_MID,     /* )def\( */
    TOK_STRING_TAIL,    /* )ghi" */
    TOK_REGEX,          /* /.../ or #/.../# */

    /* Delimiters & punctuation */
    TOK_LPAREN,         /* ( */
    TOK_RPAREN,         /* ) */
    TOK_LBRACE,         /* { */
    TOK_RBRACE,         /* } */
    TOK_LBRACKET,       /* [ */
    TOK_RBRACKET,       /* ] */
    TOK_COMMA,          /* , */
    TOK_SEMI,           /* ; */
    TOK_COLON,          /* : */
    TOK_BACKSLASH,      /* \ */
    TOK_AT,             /* @ (standalone) */
    TOK_HASH,           /* # (standalone) */
    TOK_UNDERSCORE,     /* _ */

    /* Operators (may be split by parser for >, ?, !, etc.) */
    TOK_OP,             /* general operator: +, -, *, /, =, ==, ->, ., ..<, ..., ?, !, <, >, >>, ??, ?., etc. */
} TokKind;

typedef enum KwKind {
    KW_NONE = 0,
    /* Declarations & modifiers */
    KW_IMPORT,
    KW_STRUCT,
    KW_CLASS,
    KW_ACTOR,
    KW_ENUM,
    KW_PROTOCOL,
    KW_EXTENSION,
    KW_FUNC,
    KW_INIT,
    KW_DEINIT,
    KW_SUBSCRIPT,
    KW_VAR,
    KW_LET,
    KW_TYPEALIAS,
    KW_ASSOCIATEDTYPE,
    KW_PRECEDENCEGROUP,
    KW_OPERATOR,
    KW_MACRO,
    KW_CASE,
    KW_INDIRECT,

    /* Access & decl modifiers */
    KW_PUBLIC,
    KW_PRIVATE,
    KW_FILEPRIVATE,
    KW_INTERNAL,
    KW_PACKAGE,
    KW_OPEN,
    KW_STATIC,
    KW_FINAL,
    KW_OVERRIDE,
    KW_MUTATING,
    KW_NONMUTATING,
    KW_LAZY,
    KW_WEAK,
    KW_UNOWNED,
    KW_OPTIONAL,
    KW_REQUIRED,
    KW_CONVENIENCE,
    KW_NONISOLATED,
    KW_ISOLATED,
    KW_DISTRIBUTED,
    KW_DYNAMIC,
    KW_INFIX,
    KW_PREFIX,
    KW_POSTFIX,
    KW_CONSUMING,
    KW_BORROWING,
    KW_SENDING,
    KW_INOUT,
    KW_OWNED,
    KW_SHARED,

    /* Accessors */
    KW_GET,
    KW_SET,
    KW_WILLSET,
    KW_DIDSET,
    KW_MODIFY,
    KW_READ,

    /* Statements */
    KW_IF,
    KW_ELSE,
    KW_GUARD,
    KW_SWITCH,
    KW_DEFAULT,
    KW_FOR,
    KW_IN,
    KW_WHILE,
    KW_REPEAT,
    KW_DO,
    KW_CATCH,
    KW_DEFER,
    KW_RETURN,
    KW_THROW,
    KW_THROWS,
    KW_RETHROWS,
    KW_BREAK,
    KW_CONTINUE,
    KW_FALLTHROUGH,
    KW_WHERE,

    /* Expressions & types */
    KW_ASYNC,
    KW_AWAIT,
    KW_TRY,
    KW_UNSAFE,
    KW_AS,
    KW_IS,
    KW_SOME,
    KW_ANY,
    KW_ANY_UPPER,       /* Any */
    KW_SELF,            /* self */
    KW_SELF_UPPER,      /* Self */
    KW_SUPER,           /* super */
    KW_TRUE,
    KW_FALSE,
    KW_NIL,
    KW_CONSUME,
    KW_COPY,
    KW_EACH,
    KW_TYPE_UPPER,      /* Type */
    KW_PROTOCOL_UPPER,  /* Protocol */
    KW_PRECEDENCE_HIGHER, /* higherThan */
    KW_PRECEDENCE_LOWER,  /* lowerThan */
    KW_PRECEDENCE_ASSOC,  /* associativity */
    KW_PRECEDENCE_ASSIGN, /* assignment */
} KwKind;

enum {
    TOK_FLAG_AT_BOL      = 1u << 0, /* preceded by newline (or start of file) */
    TOK_FLAG_SPACE_LEFT  = 1u << 1, /* preceded by whitespace or newline or BOF */
    TOK_FLAG_SPACE_RIGHT = 1u << 2, /* followed by whitespace or newline or EOF */
    TOK_FLAG_RAW_STR     = 1u << 3,
    TOK_FLAG_MULTI_STR   = 1u << 4,
    TOK_FLAG_SPLIT       = 1u << 5, /* produced by splitting an operator token */
};

typedef struct Token {
    TokKind kind;
    KwKind kw;
    uint8_t flags;
    uint8_t _pad;
    uint32_t start;
    uint32_t len;
    uint32_t line;
    uint32_t col;
} Token;

/* An interpolation that is open: how its string is quoted, and the parentheses open in it. */
typedef struct InterpFrame {
    uint32_t hash_count;
    uint32_t paren_depth;
    bool is_multiline;
} InterpFrame;

/* Lexers are copied and rewound all the time. So what lies deeper than the frames in the lexer itself is a list whose
 * nodes never change. */
typedef struct DeepInterp {
    InterpFrame frame;
    const struct DeepInterp *outer;
} DeepInterp;

#define LEX_NEAR_INTERP 32u

typedef struct Lexer {
    const char *src;
    uint32_t len;
    uint32_t pos;
    uint32_t line;
    uint32_t col;
    bool has_shebang;
    bool can_start_regex;
    bool slash_is_operator;          /* `/.../` is no literal, as before language mode 6 */
    uint32_t interp_depth;
    Arena *arena;                    /* for deep interpolations; NULL: they are invalid */
    const DeepInterp *deep_interp;
    InterpFrame interp[LEX_NEAR_INTERP];
    Token prev;
    bool has_prev;
    bool unterminated_comment;
    uint32_t no_bare_regex_line_end;
} Lexer;

void lexer_init(Lexer *lex, const char *src, uint32_t len);
Token lexer_next(Lexer *lex);
/* Quoting of the string whose interpolation is the `depth`-th open one, counted from 1. */
InterpFrame lexer_interp(const Lexer *lex, uint32_t depth);
/* Goes back to the `depth` outermost interpolations of `from`, an earlier state of the same lexer. */
void lexer_restore_interp(Lexer *lex, const Lexer *from, uint32_t depth);
void lexer_rewind_to(Lexer *lex, uint32_t pos, uint32_t line, uint32_t col);

static inline StrView tok_text(const Lexer *lex, Token tok) {
    return sv_make(lex->src + tok.start, tok.len);
}

static inline bool tok_is_op(Token tok, const Lexer *lex, const char *op) {
    if (tok.kind != TOK_OP) return false;
    return sv_eq_cstr(sv_make(lex->src + tok.start, tok.len), op);
}

/* Whether a name is one of an operator: by its first character. What stands in backticks is none, and is not asked here. */
bool lexer_is_operator_name(StrView name);

const char *tok_kind_name(TokKind kind);
KwKind lookup_keyword(StrView s);

#endif /* RAPIDC_LEXER_H */
