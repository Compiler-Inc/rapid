/*
 * rt_source.h — descriptions (rt_type.h) from parsed Swift source, and of common standard library types.
 *
 * Usage: rt_source_new, rt_source_add for each file of the module, rt_source_resolve once, then look things up.
 * Names are resolved in the module first, then in the standard table. A name that is in neither is refused.
 */
#ifndef RT_SOURCE_H
#define RT_SOURCE_H

#include "ast.h"
#include "rt_type.h"

typedef struct RtSource RtSource;

RtSource *rt_source_new(RtEmit *e);
/* origin: RT_ORIGIN_FILE for the file that the object is for, RT_ORIGIN_MODULE for its siblings. The tree must live
 * as long as the source. `discriminator` names the file's private declarations, "_" and 32 hex digits; without one
 * they are refused. */
bool rt_source_add(RtSource *s, const SourceFile *file, RtOrigin origin, const char *discriminator);
/* Resolve all types, requirements and conformance lists. Refuses names that it does not know. */
bool rt_source_resolve(RtSource *s);

/* Struct, enum, class and protocol declarations in source order, nested ones after their parent. */
size_t rt_source_count(const RtSource *s);
const RtDecl *rt_source_decl(const RtSource *s, size_t i);
/* The syntax tree of declaration i, for what the description leaves out (methods, bodies). */
const AstDecl *rt_source_ast(const RtSource *s, size_t i);
/* By qualified name: "Outer.Inner". NULL if there is none. */
const RtDecl *rt_source_find(const RtSource *s, const char *name);
/* The type that `t` means inside `context` (its generic parameters are visible), or NULL after a refusal. */
const RtType *rt_source_type(RtSource *s, const AstType *t, const RtDecl *context);
/* The same for source text such as "[String: Box<Int>]?". */
const RtType *rt_source_parse_type(RtSource *s, const char *text, const RtDecl *context);

/* Standard declarations by source name ("Int", "Array", "Hashable", "Date"); NULL if the table lacks it. */
const RtDecl *rt_std_decl(RtEmit *e, const char *name);
const char *rt_std_name(size_t i);                          /* the names in the table, NULL after the last one */
const RtType *rt_std_type(RtEmit *e, const char *name);     /* without generic arguments */
const RtType *rt_type_apply(RtEmit *e, const RtDecl *d, const RtType *const *args, size_t nargs);
const RtType *rt_type_param(RtEmit *e, unsigned depth, unsigned index);
/* Is any parameter of the signature a pack / the parameter with that ordinal? */
bool rt_sig_has_pack(const RtGenericSig *sig);
bool rt_sig_is_pack(const RtGenericSig *sig, size_t ordinal);
/* The type of `self` inside d: d applied to its own parameters. */
const RtType *rt_type_of_decl(RtEmit *e, const RtDecl *d);
/* `t` with the parameters replaced by `args` (all depths, outermost first), as laid out by `sig`. An expansion becomes
 * one element for each member of the pack. NULL after a refusal: packs of different lengths. */
const RtType *rt_type_substitute(RtEmit *e, const RtType *t, const RtGenericSig *sig, const RtType *const *args);
size_t rt_sig_param_count(const RtGenericSig *sig);
size_t rt_sig_param_ordinal(const RtGenericSig *sig, unsigned depth, unsigned index);
/* p is `from` or inherits it. */
bool rt_protocol_inherits(const RtDecl *p, const RtDecl *from);
/* Is protocol i of an existential also required by another one? Then it has neither a name nor a witness table. */
bool rt_proto_is_implied(const RtType *t, size_t i);
/* Does a member type conform to `to` because the protocols of its base demand it? Then no signature repeats it. */
bool rt_sig_implies(const RtGenericSig *sig, const RtType *subject, const RtDecl *to);
/* The type that same-type requirements put in place of a parameter or member type, else `t` itself. */
const RtType *rt_sig_reduced(const RtGenericSig *sig, const RtType *t);
/* Is a parameter or member type known to be a class, by its own requirements or by what protocols demand?
 * `superclass`: set to the class it inherits from, or to NULL. */
bool rt_sig_class_bound(const RtGenericSig *sig, const RtType *t, const RtType **superclass);
bool rt_type_equal(const RtType *a, const RtType *b);

#endif /* RT_SOURCE_H */
