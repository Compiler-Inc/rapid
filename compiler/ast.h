#ifndef RAPIDC_AST_H
#define RAPIDC_AST_H

#include "arena.h"
#include <stdbool.h>
#include <stdint.h>

typedef struct AstDecl AstDecl;
typedef struct AstType AstType;
typedef struct AstStmt AstStmt;
typedef struct AstPattern AstPattern;
typedef struct AstExpr AstExpr;
typedef struct AstAttr AstAttr;

typedef struct SrcLoc {
    uint32_t offset;
    uint32_t len;
    uint32_t line;
    uint32_t col;
} SrcLoc;

typedef struct AstIdent {
    StrView name;
    StrView module;      /* the `Module` of `Module::name`, else empty */
    SrcLoc loc;
    bool backticked;
    bool is_module;      /* the `Module` in front of `::`, never a declaration */
} AstIdent;

/* Declaration modifier bitmask (defines for strict ISO C11 -Wpedantic compliance) */
#define MOD_PUBLIC         (1ull << 0)
#define MOD_PRIVATE        (1ull << 1)
#define MOD_FILEPRIVATE    (1ull << 2)
#define MOD_INTERNAL       (1ull << 3)
#define MOD_PACKAGE        (1ull << 4)
#define MOD_OPEN           (1ull << 5)
#define MOD_STATIC         (1ull << 6)
#define MOD_CLASS          (1ull << 7)
#define MOD_FINAL          (1ull << 8)
#define MOD_OVERRIDE       (1ull << 9)
#define MOD_MUTATING       (1ull << 10)
#define MOD_NONMUTATING    (1ull << 11)
#define MOD_LAZY           (1ull << 12)
#define MOD_WEAK           (1ull << 13)
#define MOD_UNOWNED        (1ull << 14)
#define MOD_OPTIONAL       (1ull << 15)
#define MOD_REQUIRED       (1ull << 16)
#define MOD_CONVENIENCE    (1ull << 17)
#define MOD_INDIRECT       (1ull << 18)
#define MOD_NONISOLATED    (1ull << 19)
#define MOD_ISOLATED       (1ull << 20)
#define MOD_DISTRIBUTED    (1ull << 21)
#define MOD_DYNAMIC        (1ull << 22)
#define MOD_CONSUMING      (1ull << 23)
#define MOD_BORROWING      (1ull << 24)
#define MOD_SENDING        (1ull << 25)
#define MOD_INFIX          (1ull << 26)
#define MOD_PREFIX         (1ull << 27)
#define MOD_POSTFIX        (1ull << 28)
#define MOD_PRIVATE_SET    (1ull << 29)
#define MOD_FILEPRIV_SET   (1ull << 30)
#define MOD_INTERNAL_SET   (1ull << 31)
#define MOD_PACKAGE_SET    (1ull << 32)
#define MOD_PUBLIC_SET     (1ull << 33)
#define MOD_OPEN_SET       (1ull << 34)
#define MOD_ASYNC          (1ull << 35)
#define MOD_THROWS         (1ull << 36)
#define MOD_RETHROWS       (1ull << 37)
#define MOD_UNSAFE         (1ull << 38)
#define MOD_UNOWNED_SAFE   (1ull << 39)
#define MOD_UNOWNED_UNSAFE (1ull << 40)
#define MOD_NONSENDING     (1ull << 41)     /* nonisolated(nonsending): together with MOD_NONISOLATED */

struct AstAttr {
    StrView name;
    StrView raw_args;
    bool has_args;
    SrcLoc loc;
};

typedef struct AstAttrList {
    AstAttr *items;
    uint32_t count;
} AstAttrList;

typedef struct AstGenericParam {
    AstIdent name;
    AstType *constraint;
    bool is_pack;
    bool is_value;      /* `let N: Int` */
    bool is_suppressed; /* ~Copyable */
    AstAttrList attrs;
} AstGenericParam;

typedef enum AstGenericReqKind {
    REQ_CONFORM = 0,
    REQ_SAME_TYPE,
} AstGenericReqKind;

typedef struct AstGenericReq {
    AstGenericReqKind kind;
    AstType *lhs;
    AstType *rhs;
} AstGenericReq;

typedef struct AstWhereClause {
    AstGenericReq *reqs;
    uint32_t req_count;
} AstWhereClause;

typedef struct AstGenericClause {
    AstGenericParam *params;
    uint32_t param_count;
    AstWhereClause where; /* inside the angle brackets: `-> <T: P where T.A == Int> T` */
} AstGenericClause;

typedef struct AstParam {
    AstAttrList attrs;
    StrView label;       /* external label (empty if omitted, "_" if wildcard) */
    AstIdent name;       /* internal parameter name */
    AstType *type;
    AstExpr *default_val;
    bool is_variadic;
} AstParam;

typedef struct AstCallArg {
    StrView label;
    AstExpr *value;
    SrcLoc loc;
} AstCallArg;

typedef struct AstTrailingClosure {
    StrView label;       /* empty for first unlabeled closure */
    AstExpr *closure;
} AstTrailingClosure;

typedef struct AstAccessor {
    StrView kind;        /* get, set, willSet, didSet, _read, _modify, init, unsafeAddress, etc. */
    SrcLoc loc;          /* of that word, or of the `{` of a getter without one; line 0: not written */
    AstIdent param_name; /* optional (newValue) / (oldValue) */
    AstAttrList attrs;
    uint64_t mods;
    bool is_async;
    bool is_throws;
    AstType *throws_type;
    AstStmt **body;
    uint32_t body_count;
    SrcLoc body_end;     /* the closing brace; line 0 if there is none */
    bool has_body;
    bool of_wrapper;     /* an init accessor that stands for the init of a wrapper; made by expansion only */
} AstAccessor;

typedef struct AstPatternBinding {
    AstPattern *pattern;
    AstType *type;
    AstExpr *init;
    AstAccessor *accessors;
    uint32_t accessor_count;
    bool has_accessor_block;
    bool init_is_moved;  /* made by expansion only: inits assign the first value, `init` still says the type */
    /* Only made, never written or stored: where nobody has written the type of a lazy variable. */
    bool typed_by_getter;           /* the variable has the type of its value, which stands in its getter: ast_lazy_value */
    bool is_lazy;                   /* the getter makes the value of a `lazy` variable, which has lost that word */
    const AstDecl *storage_of;      /* this is the storage of that variable: an Optional of its type */
} AstPatternBinding;

typedef struct AstEnumCaseElem {
    AstIdent name;
    AstParam *assoc_params;
    uint32_t assoc_count;
    bool has_assoc_params;
    AstExpr *raw_value;
} AstEnumCaseElem;

typedef struct AstIfConfigClause {
    StrView directive;   /* #if, #elseif, #else */
    AstExpr *condition;  /* NULL for #else */
    AstDecl **decls;
    uint32_t decl_count;
    AstStmt **stmts;
    uint32_t stmt_count;
    SrcLoc loc;
    /* Around switch cases. `stmts` then holds one stand-in, a STMT_DECL of a DECL_MACRO that no stage supports, so
       that a stage unaware of `cases` fails instead of losing them. A branch that did not parse has only that. */
    struct AstSwitchCase *cases;
    uint32_t case_count;
    /* In EXPR_IF_CONFIG: the members this branch adds, applied to the placeholder `chain_base`. To select the
       branch: `*chain_base = *base; result = chain`; if no branch is active, the result is `base`. Select outer
       branches first: the `base` of a `#if` nested in one may be this placeholder. `chain_base` is NULL if the
       branch did not parse. If `base` is a key path, the members here and after the `#endif` belong to the path. */
    AstExpr *chain;
    AstExpr *chain_base;
} AstIfConfigClause;

typedef struct AstCondition {
    enum {
        COND_EXPR = 0,
        COND_BINDING,    /* let/var pat = expr */
        COND_CASE,       /* case pat = expr */
        COND_AVAILABILITY, /* #available(...) / #unavailable(...) */
    } kind;
    bool is_var;
    AstPattern *pattern;
    AstType *type;
    AstExpr *expr;
    StrView avail_text;
    SrcLoc loc;
} AstCondition;

typedef struct AstSwitchCase {
    bool is_default;
    bool is_unknown;
    AstPattern **patterns;
    AstExpr **where_clauses;
    uint32_t pattern_count;
    AstStmt **stmts;
    uint32_t stmt_count;
    AstIfConfigClause *if_config; /* this entry is a `#if` around cases: see AstIfConfigClause.cases */
    uint32_t if_config_count;
    SrcLoc loc;
    /* This entry is a `#warning` or `#error` outside the cases. Such an entry and one with `if_config` are no
       cases: their single PAT_ERROR and statement are there to be refused by stages that do not know that.
       A real case has no statements if a `#if` around cases or the end of a branch follows its label. */
    AstExpr *directive;
} AstSwitchCase;

typedef struct AstCatchClause {
    AstPattern **patterns;
    AstExpr **where_clauses;
    uint32_t pattern_count;
    AstStmt **body;
    uint32_t body_count;
    SrcLoc loc;
    SrcLoc brace;        /* the opening brace of the body */
} AstCatchClause;

typedef struct AstCaptureItem {
    uint64_t mods;       /* MOD_WEAK, MOD_UNOWNED, etc. */
    AstIdent name;
    AstExpr *init;
} AstCaptureItem;

/* ---- Declarations ---- */
typedef enum AstDeclKind {
    DECL_ERROR = 0,
    DECL_IMPORT,
    DECL_STRUCT,
    DECL_CLASS,
    DECL_ACTOR,
    DECL_ENUM,
    DECL_PROTOCOL,
    DECL_EXTENSION,
    DECL_ENUM_CASE,
    DECL_FUNC,
    DECL_INIT,
    DECL_DEINIT,
    DECL_SUBSCRIPT,
    DECL_VAR,
    DECL_LET,
    DECL_TYPEALIAS,
    DECL_ASSOCIATEDTYPE,
    DECL_PRECEDENCEGROUP,
    DECL_OPERATOR,
    DECL_MACRO,
    DECL_POUND_EXPR,
    DECL_IF_CONFIG,
    DECL_STMT,
} AstDeclKind;

struct AstDecl {
    AstDeclKind kind;
    SrcLoc loc;
    StrView text;            /* in the source that was parsed, from the first attribute to the last token; empty if made */
    AstAttrList attrs;
    uint64_t mods;
    union {
        struct {
            StrView import_kind; /* struct, class, func, etc. (optional) */
            StrView path;        /* Foundation, UIKit.UIView, etc. */
        } import_decl;

        struct {
            AstIdent name;
            AstGenericClause generics;
            AstType **inherits;
            uint32_t inherit_count;
            AstWhereClause where_clause;
            AstDecl **members;
            uint32_t member_count;
            AstType *ext_type; /* used by DECL_EXTENSION */
            SrcLoc open;       /* the `{` */
            bool distributed_storage; /* the identity and transport precede the actor's local stored properties */
        } type_decl;

        struct {
            bool is_indirect;
            AstEnumCaseElem *elems;
            uint32_t elem_count;
        } enum_case;

        struct {
            AstIdent name;
            StrView failable;    /* "", "?", or "!" for init */
            AstGenericClause generics;
            AstParam *params;
            uint32_t param_count;
            AstGenericClause ret_generics; /* `-> <T: P> T`: names of an opaque result */
            AstType *ret_type;
            AstType *throws_type;
            AstWhereClause where_clause;
            AstStmt **body;
            uint32_t body_count;
            SrcLoc body_end; /* the closing brace; line 0 if there is none */
            bool has_body;
            bool memberwise; /* an initializer expanded for wrapped storage */
            bool remote_proxy_init;   /* the runtime allocates an actor with only the shared prefix initialized */
            AstExpr *distributed_target;  /* the call target, filled when the signature has been resolved */
            const AstDecl *distributed_body;  /* the isolated implementation, called directly on a known local self */
            /* for subscript accessors */
            AstAccessor *accessors;
            uint32_t accessor_count;
        } func_decl;

        struct {
            AstPatternBinding *bindings;
            uint32_t binding_count;
        } var_decl;

        struct {
            AstIdent name;
            AstGenericClause generics;
            AstType **inherits;
            uint32_t inherit_count;
            AstWhereClause where_clause;
            AstType *aliased_type;
        } alias_decl;

        struct {
            AstIdent name;
            StrView body_raw;
            StrView associativity; /* left, right, none; empty if omitted (none) */
            bool is_assignment;
            StrView *higher_than;
            uint32_t higher_count;
            StrView *lower_than;
            uint32_t lower_count;
        } precedence_decl;

        struct {
            StrView op;
            AstIdent precedence_group;
        } operator_decl;

        struct {
            AstIdent name;
            AstGenericClause generics;
            AstParam *params;
            uint32_t param_count;
            AstType *ret_type;
            AstExpr *init;
            AstWhereClause where_clause;
            struct AstDecl *more_attrs; /* only in the parser's stand-in for attributes that a `#if` continues: the `#if` */
        } macro_decl;

        struct {
            AstExpr *expr;
        } pound_decl;

        struct {
            AstIfConfigClause *clauses;
            uint32_t clause_count;
        } if_config;

        struct {
            AstStmt *stmt;
        } stmt_decl;
    } as;
};

/* ---- Types ---- */
/* One macro that `#name(...)` can mean, and what it makes of the use. The checker says which one is meant (pound.macro);
 * what the others have made is taken away then, and the use with it. */
typedef struct AstMacroChoice {
    const AstDecl *macro;
    AstDecl *const *decls;
    uint32_t decl_count;
    const char *why;                 /* it could not be expanded, for this reason; NULL: it was */
} AstMacroChoice;

typedef enum AstTypeKind {
    TYPE_ERROR = 0,
    TYPE_NAMED,
    TYPE_OPTIONAL,
    TYPE_IUO,
    TYPE_ARRAY,
    TYPE_DICT,
    TYPE_INLINE_ARRAY,
    TYPE_TUPLE,
    TYPE_FUNC,
    TYPE_OPAQUE,
    TYPE_EXISTENTIAL,
    TYPE_COMPOSITION,
    TYPE_ATTRIBUTED,
    TYPE_METATYPE,
    TYPE_SUPPRESSED,
    TYPE_PACK_EXPANSION,
    TYPE_PACK_ELEMENT,
    TYPE_SELF,
    TYPE_ANY,
} AstTypeKind;

typedef struct AstTupleTypeElem {
    StrView label;
    AstType *type;
} AstTupleTypeElem;

struct AstType {
    AstTypeKind kind;
    SrcLoc loc;
    bool is_variadic;            /* parameter of a function type, written `T...` */
    union {
        struct {
            AstType *base;       /* optional qualifier for A<T>.B */
            AstIdent name;
            AstType **generic_args;      /* not NULL for `Name< >`, which gives an empty pack */
            uint32_t generic_arg_count;
            bool of_property;    /* the type of the property `name` of the type around it; made by expansion only */
            bool is_module;      /* a module, whether the file sees it or not; made by expansion only */
        } named;

        struct {
            AstType *inner;
        } unary;

        struct {
            AstType *key;
            AstType *value;
        } dict;

        struct {
            AstExpr *count_expr;
            AstType *elem_type;
        } inline_array;

        struct {
            AstTupleTypeElem *elems;
            uint32_t elem_count;
        } tuple;

        struct {
            AstType **params;
            StrView *labels; /* the names in `(_ a: A, _ b: B) -> C`, NULL if there are none */
            uint32_t param_count;
            bool is_async;
            bool is_throws;
            AstType *throws_type;
            AstType *ret_type;
        } func;

        struct {
            AstType **types;
            uint32_t type_count;
        } comp;

        struct {
            AstAttrList attrs;
            StrView specifier; /* the first of `specifiers`: inout, borrowing, consuming, isolated, sending */
            StrView *specifiers; /* all, in source order */
            uint32_t specifier_count;
            AstType *inner;
        } attributed;

        struct {
            AstType *base;
            bool is_protocol;  /* .Protocol vs .Type */
        } metatype;
    } as;
};

/* ---- Patterns ---- */
typedef enum AstPatternKind {
    PAT_ERROR = 0,
    PAT_WILDCARD,
    PAT_IDENT,
    PAT_VALUE_BINDING,
    PAT_TUPLE,
    PAT_ENUM_CASE,
    PAT_OPTIONAL,
    PAT_IS,
    PAT_EXPR,
} AstPatternKind;

typedef struct AstTuplePatElem {
    StrView label;
    AstPattern *pat;
} AstTuplePatElem;

struct AstPattern {
    AstPatternKind kind;
    SrcLoc loc;
    union {
        AstIdent ident;
        struct {
            bool is_var;
            bool is_inout;
            AstPattern *inner;
        } binding;
        struct {
            AstTuplePatElem *elems;
            uint32_t elem_count;
        } tuple;
        struct {
            AstType *type;
            AstIdent case_name;
            AstPattern *sub_pat;
        } enum_case;
        struct {
            AstPattern *inner;
        } optional;
        struct {
            AstPattern *sub; /* what stands before `as`; NULL for `is T` */
            AstType *type;
        } is_pat;
        struct {
            AstExpr *expr;
        } expr_pat;
    } as;
};

/* ---- Statements ---- */
typedef enum AstStmtKind {
    STMT_ERROR = 0,
    STMT_DECL,
    STMT_EXPR,
    STMT_RETURN,
    STMT_THROW,
    STMT_BREAK,
    STMT_CONTINUE,
    STMT_FALLTHROUGH,
    STMT_DEFER,
    STMT_IF,
    STMT_GUARD,
    STMT_SWITCH,
    STMT_FOR_IN,
    STMT_WHILE,
    STMT_REPEAT_WHILE,
    STMT_DO,
    STMT_LABELED,
    STMT_IF_CONFIG,
} AstStmtKind;

struct AstStmt {
    AstStmtKind kind;
    SrcLoc loc;
    SrcLoc end;                    /* the closing brace of its block, of the first one of an `if`; line 0 if there is none */
    union {
        AstDecl *decl;
        AstExpr *expr;
        AstIdent label;
        struct {
            AstStmt **body;
            uint32_t body_count;
        } block;
        struct {
            AstCondition *conds;
            uint32_t cond_count;
            AstStmt **then_body;
            uint32_t then_count;
            AstStmt *else_if;      /* optional */
            /* No else, or an `else if`: else_body is NULL. `else { }`: not NULL, and else_count is 0. The two differ
               in a result builder and nowhere else, so other code only needs else_count. */
            AstStmt **else_body;
            uint32_t else_count;
            SrcLoc else_end;       /* the closing brace of else_body */
        } if_stmt;
        struct {
            AstExpr *subject;
            AstSwitchCase *cases;
            uint32_t case_count;
        } switch_stmt;
        struct {
            bool is_case;
            bool is_try;
            bool is_await;
            bool is_unsafe;
            AstPattern *pattern;
            AstExpr *sequence;
            AstExpr *where_expr;
            AstStmt **body;
            uint32_t body_count;
            AstType *type; /* `for x: T in`, NULL if omitted */
        } for_in;
        struct {
            AstCondition *conds;
            uint32_t cond_count;
            AstStmt **body;
            uint32_t body_count;
        } while_stmt;
        struct {
            AstStmt **body;
            uint32_t body_count;
            AstExpr *cond;
        } repeat_while;
        struct {
            AstType *throws_type;
            AstStmt **body;
            uint32_t body_count;
            AstCatchClause *catches;
            uint32_t catch_count;
        } do_stmt;
        struct {
            AstIdent label;
            AstStmt *stmt;
        } labeled;
        struct {
            AstIfConfigClause *clauses;
            uint32_t clause_count;
        } if_config;
    } as;
};

/* ---- Expressions ---- */
typedef enum AstExprKind {
    EXPR_ERROR = 0,
    EXPR_INT,
    EXPR_FLOAT,
    EXPR_STRING,
    EXPR_STRING_INTERP,
    EXPR_REGEX,
    EXPR_BOOL,
    EXPR_NIL,
    EXPR_IDENT,
    EXPR_IMPLICIT_MEMBER,
    EXPR_SELF,
    EXPR_SUPER,
    EXPR_WILDCARD,
    EXPR_MEMBER,
    EXPR_OPTIONAL_CHAIN,
    EXPR_FORCE_UNWRAP,
    EXPR_CALL,
    EXPR_SUBSCRIPT,
    EXPR_SPECIALIZE,
    EXPR_PREFIX,
    EXPR_POSTFIX,
    EXPR_BINARY,
    EXPR_ASSIGN,
    EXPR_TERNARY,
    EXPR_CAST,
    EXPR_TRY,
    EXPR_AWAIT,
    EXPR_UNSAFE,
    EXPR_CONSUME,
    EXPR_COPY,
    EXPR_EACH,
    EXPR_REPEAT,                /* `(repeat each t)` is a tuple, not parentheses */
    EXPR_INOUT,
    EXPR_CLOSURE,
    EXPR_TUPLE,
    EXPR_ARRAY,
    EXPR_DICT,
    EXPR_KEYPATH,
    EXPR_POUND_EXPR,
    EXPR_IF,
    EXPR_SWITCH,
    EXPR_DO,
    EXPR_IF_CONFIG,
    EXPR_TYPE,
} AstExprKind;

typedef struct AstDictElem {
    AstExpr *key;
    AstExpr *value;
} AstDictElem;

typedef struct AstClosureParam {
    AstAttrList attrs;
    AstIdent first_name;
    AstIdent second_name;
    AstType *type;
    bool is_variadic;
} AstClosureParam;

typedef enum AstKeyPathCompKind {
    KEYPATH_MEMBER = 0,     /* .name, .0, .self */
    KEYPATH_SUBSCRIPT,      /* [args] */
    KEYPATH_CALL,           /* (args); in `.f(a:b:)` the arguments have labels only */
    KEYPATH_SPECIALIZE,     /* <types> */
    KEYPATH_OPTIONAL_CHAIN, /* ? */
    KEYPATH_FORCE_UNWRAP,   /* ! */
} AstKeyPathCompKind;

typedef struct AstKeyPathComp {
    AstKeyPathCompKind kind;
    SrcLoc loc;
    AstIdent name;
    AstCallArg *args;
    uint32_t arg_count;
    AstType **type_args;
    uint32_t type_arg_count;
    bool after_dot;         /* a mark that a dot stands before: `\S?` names a type, `\S.?` looks into it */
} AstKeyPathComp;

struct AstExpr {
    AstExprKind kind;
    SrcLoc loc;
    union {
        StrView lit;
        bool bool_val;
        AstIdent ident;
        struct {
            AstExpr **parts;
            uint32_t part_count;
        } interp;
        struct {
            AstExpr *base;
            AstIdent member;
        } member;
        struct {
            AstExpr *inner;
        } unary;
        struct {
            AstExpr *callee;
            AstCallArg *args;
            uint32_t arg_count;
            AstTrailingClosure *trailers;
            uint32_t trailer_count;
        } call;
        struct {
            AstExpr *base;
            AstType **type_args;
            uint32_t type_arg_count;
        } specialize;
        struct {
            StrView op;
            AstExpr *lhs;
            AstExpr *rhs;
            bool is_initial;     /* of an assignment in an initializer: the right side stands at a property of the type */
        } op_expr;
        struct {
            AstExpr *cond;
            AstExpr *then_expr;
            AstExpr *else_expr;
        } ternary;
        struct {
            StrView op;          /* is, as, as?, as! */
            AstExpr *expr;
            AstType *type;
        } cast;
        struct {
            StrView qualifier;   /* "", "?", "!" for try */
            AstExpr *expr;
        } try_expr;
        struct {
            AstCaptureItem *captures;
            uint32_t capture_count;
            AstClosureParam *params;
            uint32_t param_count;
            bool is_async;
            bool is_throws;
            AstType *throws_type;
            AstType *ret_type;
            AstStmt **body;
            uint32_t body_count;
            SrcLoc body_end; /* the closing brace; line 0 if there is none */
            AstAttrList attrs; /* `{ @MainActor in ... }` */
            bool trails_subscript; /* stands behind the brackets, and is among their arguments */
            SrcLoc params_at; /* the first parameter, or the parenthesis in front of it; line 0 if none is written */
            bool fills_wrapper; /* the initial value of a wrapped variable: an argument of the init of the wrapper */
        } closure;
        struct {
            AstCallArg *elems;
            uint32_t elem_count;
        } tuple;
        struct {
            AstExpr **elems;
            uint32_t elem_count;
        } array;
        struct {
            AstDictElem *elems;
            uint32_t elem_count;
        } dict;
        struct {
            AstType *root_type;
            StrView path_raw;
            AstKeyPathComp *comps; /* `path_raw` in pieces, without module selectors (`\T.Module::x`);
                                      none in trees that were not parsed from source */
            uint32_t comp_count;
        } keypath;
        struct {
            StrView name;
            StrView text;            /* the whole expression as written; empty if made */
            const AstDecl *macro;    /* the macro, if a plugin expands it */
            AstExpr *expansion;      /* what the plugin made of it; NULL: it is in an argument of a macro and never runs.
                                      * Also without `macro`, of one with `is_default` that we expand ourselves */
            AstType **generic_args;  /* `#name<A, B>` */
            uint32_t generic_arg_count;
            AstCallArg *args;
            uint32_t arg_count;
            AstTrailingClosure *trailers;
            uint32_t trailer_count;
            const struct AstMacroChoice *choices;    /* `#name(...)` as a declaration whose expansions stand behind it */
            uint32_t choice_count;
            bool is_default;         /* all of a default argument: it stands for the place of each call */
        } pound;
        struct {
            AstStmt *stmt;
        } stmt_expr;
        struct {
            AstIfConfigClause *clauses;
            uint32_t clause_count;
            AstExpr *base; /* what the members in the branches are applied to */
        } if_config;
        struct {
            AstType *type;
        } type_expr;
    } as;
    /* Set on an operator that is not grouped as the rules demand: the precedence groups leave its order with a
       neighbour open, or a `try` to its right is misplaced. A message for the user. The grouping in the tree is
       then a guess, and later stages must reject the expression. */
    const char *fold_error;
};

/* MOD_PREFIX, MOD_POSTFIX or 0: functions of one name that differ in this are different operators. */
/* A `#name` with what it stands for. */
static inline bool ast_is_expanded(const AstExpr *e) {
    return e->kind == EXPR_POUND_EXPR && (e->as.pound.macro || e->as.pound.expansion);
}

/* `#colorLiteral(...)`, `#imageLiteral(...)` or `#fileLiteral(...)`: a literal, of a type that conforms to its protocol. */
static inline bool ast_is_object_literal(const AstExpr *e) {
    return e->kind == EXPR_POUND_EXPR && (sv_eq_cstr(e->as.pound.name, "#colorLiteral") ||
        sv_eq_cstr(e->as.pound.name, "#imageLiteral") || sv_eq_cstr(e->as.pound.name, "#fileLiteral"));
}

/* In a protocol inheritance clause the parser normalizes the keyword
 * to AnyObject. Only the original spelling needs a warning. */
static inline bool ast_legacy_class_constraint(const AstDecl *d, const AstType *t) {
    if (!d || d->kind != DECL_PROTOCOL || !t || t->kind != TYPE_NAMED ||
        !sv_eq_cstr(t->as.named.name.name, "AnyObject")) return false;
    const SrcLoc loc = t->as.named.name.loc;
    if (loc.offset < d->loc.offset || loc.len != sizeof("class") - 1) return false;
    const uint32_t at = loc.offset - d->loc.offset;
    return at <= d->text.len && loc.len <= d->text.len - at &&
           sv_eq_cstr(sv_make(d->text.ptr + at, loc.len), "class");
}

static inline uint64_t ast_fixity(const AstDecl *d) { return d ? d->mods & (MOD_PREFIX | MOD_POSTFIX) : 0; }

typedef struct SourceFile {
    AstDecl **decls;
    uint32_t decl_count;
    AstDecl **aliases;           /* every `typealias`, at any depth. Also those that an attempt of the parser gave up, and in
                                  * a `#if` those of every branch: who looks here first looks at the tree afterwards */
    uint32_t alias_count;
    bool has_shebang;
} SourceFile;

const char *ast_decl_kind_name(AstDeclKind k);

/* The value of a binding with typed_by_getter: the first `let` of its getter holds it. */
static inline AstExpr *ast_lazy_value(const AstPatternBinding *b) {
    for (uint32_t i = 0; b->typed_by_getter && i < b->accessors[0].body_count; i++) {
        const AstStmt *s = b->accessors[0].body[i];
        if (s->kind == STMT_DECL && s->as.decl->kind == DECL_LET) return s->as.decl->as.var_decl.bindings[0].init;
    }
    return NULL;
}
const char *ast_type_kind_name(AstTypeKind k);
/* Is a parameter of the function type `T...`? */
bool ast_func_type_is_variadic(const AstType *t);
/* Does `word` stand among the specifiers of this TYPE_ATTRIBUTED? What it is around is not looked at. */
bool ast_has_specifier(const AstType *t, const char *word);
/* Writes `word` behind the specifiers of this TYPE_ATTRIBUTED. */
void ast_add_specifier(Arena *arena, AstType *t, const char *word);
const char *ast_stmt_kind_name(AstStmtKind k);
const char *ast_expr_kind_name(AstExprKind k);
const char *ast_pattern_kind_name(AstPatternKind k);
uint32_t ast_count_nodes(const SourceFile *sf);

#endif /* RAPIDC_AST_H */
