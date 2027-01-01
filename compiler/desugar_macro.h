/* What the files of the macro pass share: its state, and expansions that are written as text with holes. */

#ifndef RAPIDC_DESUGAR_MACRO_H
#define RAPIDC_DESUGAR_MACRO_H

#include "desugar.h"
#include "lexer.h"

/* What the file declares under one name. */
typedef struct DeclSearch {
    StrView name;
    const AstDecl *type;        /* the last one */
    uint32_t types, macros, funcs;
} DeclSearch;

/* A `try`, `await`, `unsafe` or macro that the walk is inside of. */
typedef struct MacEffect {
    const AstExpr *expr;
    const DsScope *scope;
    bool unused;                /* nobody takes the value */
} MacEffect;

typedef struct Mac {
    DsCtx *c;
    SourceFile *sf;
    DsVec added;                /* extensions that expansions add at file scope */
    DeclSearch *slots;          /* hash table of the names; slot_count is a power of two */
    uint32_t slot_count, name_count;
    const DsScope *owner_scope; /* what is around the type whose members are being expanded */
    MacEffect *effects;
    uint32_t effect_count, effect_cap;
    const AstExpr *unused;      /* the macro that the current statement consists of, if nobody takes its value */
    uint32_t value_depth;       /* `if`, `switch` and `do` around that are expressions */
    Token *tokens;              /* of DsCtx.source; made when the first macro needs its own text */
    uint32_t token_count;
    uint32_t *expects;          /* offsets of each `#expect` that is expanded, inner ones before the one around them */
    uint32_t expect_count, expect_cap;
} Mac;

/* Both return false. The second one names the culprit after `why`. */
bool mac_refuse(Mac *m, SrcLoc loc, const char *why);
bool mac_refuse_name(Mac *m, SrcLoc loc, const char *why, StrView name);
const char *mac_format(Mac *m, const char *format, ...);

typedef struct Text {
    DsCtx *c;
    char *ptr;
    size_t len, cap;
    DsVec exprs, types;
} Text;

#define DOLLAR "ds_dollar_"     /* stands for `$` in a name: source may not declare such a name */

/* %s text, %v StrView, %n name as it is referred to, %e expression, %t type, %d number. Nothing else is special. */
void mac_put(Text *t, const char *format, ...);
/* The text of `more` with its holes. */
void mac_append(Text *t, const Text *more);
/* The declarations of a text, with its holes filled and every node at `loc`, or false after a refusal. */
bool mac_parse(Mac *m, const Text *t, SrcLoc loc, AstDecl ***decls, uint32_t *count);
/* The text between the two is that of members of a type. The second one adds them to `out`. */
void mac_begin_members(Text *t, AstDeclKind owner);
bool mac_end_members(Mac *m, Text *t, SrcLoc loc, DsVec *out);
/* Gives the property `b` the accessors in the text, which starts after the `{`. */
bool mac_set_accessors(Mac *m, AstPatternBinding *b, Text *accessors, SrcLoc loc);
AstAttrList mac_without_attr(Mac *m, AstAttrList list, const AstAttr *gone);
/* The type as an extension at file scope names it, `Outer.Inner`, or NULL if it is local. `scope` is around it. */
AstType *mac_qualified_type(Mac *m, const AstDecl *d, const DsScope *scope);

/* Does the file declare a type of that name? */
bool mac_declares_type(const Mac *m, const char *name);
/* The full type of a property: as annotated (may be NULL), or of its initial value. NULL after a refusal. */
AstType *mac_property_type(Mac *m, AstType *annotation, const AstExpr *init, SrcLoc loc);
/* `#Predicate`: the closure whose body builds the value of `closure`, which is changed. NULL after a refusal. */
AstExpr *mac_predicate_closure(Mac *m, AstExpr *closure);

/* ---- Tokens and their text: desugar_testing.c ---- */

/* Makes Mac.tokens. False if the source text was not passed on. */
bool mac_lex_file(Mac *m, SrcLoc loc);
uint32_t mac_token_end(const Mac *m, uint32_t i);   /* as an offset */
StrView mac_token_text(const Mac *m, uint32_t i);
/* The first token that ends after `offset`. */
uint32_t mac_token_at(const Mac *m, uint32_t offset);
/* The token that closes the bracket at `i`, or 0. */
uint32_t mac_closing(const Mac *m, uint32_t i);
/* The value in the text `let x = ...`, with its holes filled, or false after a refusal. */
bool mac_expression(Mac *m, const Text *t, SrcLoc loc, AstExpr **out);

/* ---- The testing library: desugar_testing.c ---- */

/* `#expect` or, if it is `required`, `#require`; `scope` is where it is used, `unused` says that nobody takes the value. */
bool mac_expand_check(Mac *m, AstExpr **slot, const DsScope *scope, bool required, bool unused);
bool mac_expand_source_location(Mac *m, AstExpr **slot);
/* A function with `@Test`, a type with `@Suite`, a property with `@Tag`. `owner` is the type or extension that it is a
 * member of, or NULL. The declaration without the attribute and what the macro adds next to it go to `out`. */
bool mac_expand_test(Mac *m, const AstDecl *owner, AstDecl *d, const AstAttr *attr, DsVec *out);
bool mac_expand_suite(Mac *m, const AstDecl *owner, AstDecl *d, const AstAttr *attr, DsVec *out);
bool mac_expand_tag(Mac *m, const AstDecl *owner, AstDecl *d, const AstAttr *attr, DsVec *out);

/* ---- The AppIntents library: desugar_intents.c. The type loses the attribute, extensions go to `added`. ---- */

bool mac_expand_union_value(Mac *m, AstDecl *d, const DsScope *scope, const AstAttr *attr);
/* `@AppIntent(.tool)` or `@AppEntity(.generable)` */
bool mac_expand_trait(Mac *m, AstDecl *d, const DsScope *scope, const AstAttr *attr, bool is_entity);

/* ---- Smaller macros: desugar_more.c ---- */

/* A protocol with `@Resolvable`; `owner` and `out` are as above. */
bool mac_expand_resolvable(Mac *m, const AstDecl *owner, AstDecl *d, const AstAttr *attr, DsVec *out);
/* A property with `@SessionPropertyEntry`. */
bool mac_expand_session_entry(Mac *m, const AstDecl *owner, AstDecl *d, const AstAttr *attr, DsVec *out);
/* A type with `@ReportableMetadata`; `scope` is around it. */
bool mac_expand_reportable(Mac *m, AstDecl *d, const DsScope *scope, const AstAttr *attr);

/* ---- Tips: desugar_tips.c ---- */

/* `@Parameter static var x: T = v` in a tip, a member of `owner`; and `#Rule(input, ...) { ... }`. */
bool mac_expand_tip_parameter(Mac *m, const AstDecl *owner, AstDecl *d, const AstAttr *attr, DsVec *out);
bool mac_expand_tip_rule(Mac *m, AstExpr **slot);

/* ---- Playgrounds: desugar_playground.c ---- */

/* Is this `#name` a declaration at file scope? */
bool mac_is_file_member(const Mac *m, const AstExpr *use);
/* `#Playground { ... }` at file scope: what it declares is added to `out`. */
bool mac_expand_playground(Mac *m, AstDecl *d, DsVec *out);

#endif /* RAPIDC_DESUGAR_MACRO_H */
