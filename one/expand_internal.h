/*
 * expand_internal.h: between the files of the expansion package (expand.c, ifconfig.c, ds_facts.c, conf_facts.c).
 */
#ifndef RAPIDC_ONE_EXPAND_INTERNAL_H
#define RAPIDC_ONE_EXPAND_INTERNAL_H

#include "desugar.h"
#include "expand.h"

/* ---- ifconfig.c ---- */

/* What a `#if` condition says under the options of `cx`. UNKNOWN: *why tells the reason, in plain words. */
typedef enum IfAnswer { IF_NO = 0, IF_YES, IF_UNKNOWN } IfAnswer;
IfAnswer one_if_condition(OneCx *cx, const AstExpr *condition, const char **why);

/* The facts behind the conditions as JSON, as the stock compiler tells them to the plugins of macros. */
void one_put_build_configuration(const OneOptions *o, OneText *t);

/* The parser's stand-in for what it could not keep: a `#if` branch that did not parse, or attributes next to a `#if`. */
bool one_is_unparsed_branch(const AstDecl *d);
/* `#warning`, `#error`, `#sourceLocation`: instructions to the compiler, gone after the choice of branches. */
bool one_is_directive(const AstExpr *e);

/* ---- ds_facts.c: what the passes ask, answered by dcl.h ---- */

/* For the passes over all files of the module, once the names are entered. */
typedef struct OneFacts OneFacts;
OneFacts *one_facts_new(OneCx *cx);
const DsFacts *one_facts(const OneFacts *f);
DclAttr one_facts_attr(OneFacts *f, const AstAttr *attr, const Dcl **out);
/* Why `macro`, which `attr` means, cannot be used like that on `on`; NULL: no reason is known. A parameter: `on` is NULL. */
const char *one_facts_misused(OneFacts *f, const AstAttr *attr, const Dcl *macro, const AstDecl *on);

/* The declaration that a walk is in: the nearest type or extension that dcl.h knows. NULL: the module. */
const Dcl *one_walk_scope(OneCx *cx, const DsScope *scope);
/* Whether the walk is inside a function, accessor or closure. */
bool one_walk_in_body(const DsScope *scope);

/* What a builder can do, from its declaration, spelled as `type`. NULL: not known, for the reason *why. */
const DsBuilder *one_builder_facts(OneCx *cx, const Dcl *builder, AstType *type, const char **why);

/* A type as source spells it, with the module in front of every name. Generic parameters get the names they have in
 * `names`. NULL if it cannot be written that way. */
AstType *one_ast_type(OneCx *cx, const Ty *t, const Dcl *names, SrcLoc loc);

/* Can a use with these labels mean a macro with these parameters? The rule of calls, without the types: the arguments
 * take the parameters in order, closures behind them the rest, and what is passed over needs a default value. */
bool one_macro_takes(const AstDecl *macro, const AstExpr *use);
/* For an attribute already known to name a macro, all declarations compatible with the written arguments.
 * False if the set is unknown. An empty known set means the argument labels or their number are wrong. */
bool one_attached_macros(OneCx *cx, const AstAttr *attr, DclList *out);

/* `#name(...)` whose expansions stand behind it: it is there only until the checker has seen its arguments. */
static inline bool one_is_expanded(const AstDecl *d) {
    const AstExpr *e = d->kind == DECL_POUND_EXPR ? d->as.pound_decl.expr : NULL;
    return e && e->kind == EXPR_POUND_EXPR && e->as.pound.choice_count > 0;
}

/* Hands the refusals of a pass on, as reasons of `cap`. False if there are any. */
bool one_take_refusals(OneCx *cx, const DsCtx *c, OneCap cap);

/* ---- conf_facts.c ---- */

/* Adds the derived members to the trees of all files. `noted` is called for each conformance, with the declaration
 * that got its members. */
bool one_derive_members(OneCx *cx, OneFacts *f, void (*noted)(void *ctx, const AstDecl *where, OneCap cap), void *ctx);

#endif /* RAPIDC_ONE_EXPAND_INTERNAL_H */
