#ifndef RAPIDC_TYPECHECK_IMAGE_H
#define RAPIDC_TYPECHECK_IMAGE_H

#include "typecheck_internal.h"
#include "../sdk/sdk_image.h"

/* Declarations of the SDK image as declarations of the checker.
 *
 * TcOptions.image is the open image, borrowed until tc_destroy. A declaration is converted on
 * first use, once for each id, by the same functions that read the declarations of a program.
 * It keeps its tree in `ast_decl`, has origin TC_ORIGIN_IMAGE and its id in `image_id`, and
 * is_from_sdk == false: labels and defaults are all known. What its generic parameters must
 * satisfy is in `rules`, by declaration; bounds and where clauses in the tree are not read.
 *
 * Not known is an answer of its own. A declaration that cannot be read in full is still handed
 * out, with `not_known` set. When it could be the one that is meant, the use has no answer
 * (tc_mk_unknown). It must never be left out of an overload set, nor chosen, nor turned into
 * an error. */

typedef enum TcImageAnswer { TC_IMAGE_NO = 0, TC_IMAGE_YES, TC_IMAGE_UNKNOWN } TcImageAnswer;

/* typecheck_join.c: whether two types of values, which are not the same, have no type in common that both convert to by themselves. */
TcImageAnswer tc_share_no_type(TcContext *ctx, TcType *a, TcType *b);

/* ---- typecheck_image.c ---- */

/* NULL without an image. */
SdkImage *tc_image(const TcContext *ctx);
void tc_image_free(TcContext *ctx);

/* What the file being checked may name: its module is reached by the imports, and it is neither
 * unavailable nor only for library bodies. */
bool tc_image_sees(TcContext *ctx, SdkDeclId id);
/* Whether the current file itself reaches `id` (its own imports, sibling @_exported imports, and bridging header). */
bool tc_image_file_sees(TcContext *ctx, SdkDeclId id);
/* The same for a member of `type`, or a protocol of it. There it is enough that a module of the build that is imported here,
 * or one below it, imports the library module. A type can also be at hand although no file imports its module: an alias of
 * another module names it, or a function returns it. What its own module says about it comes with it then. With
 * TcOptions.members_need_import neither is enough. */
bool tc_image_sees_member(TcContext *ctx, SdkDeclId type, SdkDeclId member);
bool tc_image_file_sees_member(TcContext *ctx, SdkDeclId member);
bool tc_image_in_aside(const TcContext *ctx);
bool tc_image_sees_module(TcContext *ctx, StrView name);
TcImageAnswer tc_image_reads_module(TcContext *ctx, SdkModuleId module);

/* The one entry of a type, protocol or alias, the same that its name in a source file finds.
 * TC_NO_INDEX when it cannot be made. Making one can move the table. */
uint32_t tc_image_typedef(TcContext *ctx, SdkDeclId type);
/* SDK_NONE for a type of the program or of a module file. */
SdkDeclId tc_image_id(const TcContext *ctx, uint32_t tid);
/* The declaration behind a type: Int, [T], T? and so on have one too. */
SdkDeclId tc_image_decl_of_type(TcContext *ctx, TcType *type);
/* Called by tc_resolve_ast_type for a name in a tree of the image. NULL when the name is a
 * generic parameter or the tree is not from the image: then the usual lookup goes on. */
TcType *tc_image_named_type(TcContext *ctx, const AstType *at);

/* A member of a type or of an extension. Its types are written with the generic parameters of
 * the entry of its type (owner_type_idx), and with `Self` in a protocol: tc_member_to_cand and
 * tc_receiver_subst put the receiver in, as for members of the program. Valid until tc_destroy.
 * NULL only when `id` is no property, function, initializer, case or subscript. */
const TcMemberDef *tc_image_member(TcContext *ctx, SdkDeclId id);
/* One member of a program type, whose signature may not be entered yet. */
TcMemberDef tc_image_read_source(TcContext *ctx, uint32_t tid, const AstDecl *d, uint32_t file, StrView name,
                                 const struct TcImageRules *rules);
/* A function or variable at top level; the same rules. */
TcSymbol *tc_image_symbol(TcContext *ctx, SdkDeclId id);
/* What an alias stands for, in the generic parameters of its entry. */
TcType *tc_image_alias_target(TcContext *ctx, uint32_t tid);

/* A declaration is read away from the place that asks for it: no name, parameter or context
 * from there can get into its signature, and reading it reports nothing. */
typedef struct TcAside {
    TcGenParamInfo gens[64];
    uint32_t gen_count, owner, file;
    const TcModule *reading;
    uint64_t reading_access;
    TcType *self, *sdk_self, *fixed_self;
    TcScope *scope;
    const struct TcImageRules *body_rules;
    TcSubstPair body_eqs[32];
    uint32_t body_eq_count;
    bool open, silent, failed, in_extension;
    const AstDecl *typed_decl;
    int32_t cost;
} TcAside;

void tc_step_aside(TcContext *ctx, TcAside *a);
void tc_step_back(TcContext *ctx, const TcAside *a);

/* Top-level functions with this name that the file can see: the first `max` go to `out`. The
 * result is how many there are; when it is more than `max`, the use has no answer. */
uint32_t tc_image_functions(TcContext *ctx, StrView name, TcSymbol **out, uint32_t max);

/* The top-level variable with this name that the file can see. The names of the program come
 * first, so ask after those. Several: an import or the context decides, so it is `not_known`. */
TcSymbol *tc_image_variable(TcContext *ctx, StrView name);
/* A type or variable of a header whose module declares one of that name in Swift too: the Swift
 * one is meant. */
bool tc_image_hidden(TcContext *ctx, SdkDeclId id);
/* Two names of one type, as aliases in two modules can be: no two types. */
bool tc_image_same_named(TcContext *ctx, uint32_t a, uint32_t b);

/* Where typecheck_image_ops.c keeps the operators it has looked up. */
void **tc_image_operator_tables(TcContext *ctx);

/* ---- typecheck_image_ops.c ---- */

/* The type of an operator with its operands. NULL when an operand has a type that the rules in
 * typecheck_operator.c still take. */
TcType *tc_image_operator(TcContext *ctx, const AstExpr *expr, TcType *expected);
TcType *tc_image_written_out(TcContext *ctx, TcType *t);
void tc_image_settle_literals(TcContext *ctx, TcType *type);
TcType *tc_image_operator_value(TcContext *ctx, const AstExpr *expr, StrView op, TcType *want);
/* `target op= value`, with the type of the target; false as above. */
TcType *tc_image_assignment(TcContext *ctx, const AstExpr *expr, TcType *target, const AstDecl **selected);
/* Settles a tree of literals whose type is known now. */
void tc_image_finish_tree(TcContext *ctx, const AstExpr *tree, TcType *type);

/* ---- typecheck_image_members.c ---- */

typedef struct TcImageMembers {
    const TcMemberDef *const *items; /* own ones, then inherited ones, each once */
    uint32_t count;
    bool unknown;                    /* the list may lack one */
} TcImageMembers;

/* Everything called `name` that the type or its values have: its own, those of its extensions,
 * superclasses, and protocols it conforms to, from the image and from the program.
 * A requirement is there only for a protocol, since another type has its own declaration for
 * it. One that is overridden is left out. Conditions are not checked here, since they depend
 * on the receiver: tc_image_requirements does that. Kept for each type and name; the items
 * stay valid until tc_destroy. */
const TcImageMembers *tc_image_members(TcContext *ctx, uint32_t tid, StrView name);

/* ---- typecheck_image_conform.c ---- */

/* What must hold for a use of a declaration, in the generic parameters of the entries. */
typedef struct TcImageRule {
    SdkRequirementKind kind;
    TcType *subject;
    TcType *other;                 /* SAME_TYPE, SUPERCLASS */
    uint32_t def;                  /* CONFORMS: entry of the protocol */
} TcImageRule;

typedef struct TcImageRules {
    TcImageRule *items;
    uint32_t count;
    bool unknown;                  /* there are others that cannot be read */
} TcImageRules;

/* The rules of a function, member or type; NULL when there are none. `owner` is the entry of
 * the type around it or TC_NO_INDEX, `own` are the parameters of the declaration itself. */
const TcImageRules *tc_image_rules(TcContext *ctx, SdkDeclId id, uint32_t owner, const TcGenParamInfo *own,
                                   uint32_t own_count);
/* What the where clause of the library extension `parent` adds, or NULL. */
const TcImageRules *tc_image_added_rules(TcContext *ctx, SdkDeclId parent, uint32_t owner);
bool tc_image_says_self(TcContext *ctx, const TcImageRules *rules);
/* What a library type demands of its parameters: it holds in an extension that the program writes. */
const TcImageRules *tc_image_type_rules(TcContext *ctx, uint32_t owner);

/* Whether the value of a type is always one object. */
TcImageAnswer tc_image_class(TcContext *ctx, TcType *type);
/* Whether one of the bounds that the program writes, `P & Q` or AnyObject, lets only classes in. */
bool tc_image_bounds_class(TcContext *ctx, const AstType *bounds);
/* Whether a file can write `name.` before what the module has: also one that is always there or
 * that an imported one passes on. */

/* A function of the library that is part of the language and waits for the function it is given. */
bool tc_awaits_argument(const AstDecl *d);

/* Whether `value as target` is wrong for certain: neither a conversion nor Objective-C leads there. */
bool tc_cannot_coerce(TcContext *ctx, TcType *value, TcType *target);
bool tc_always_core_class(TcContext *ctx, TcType *value, TcType *target);
bool tc_is_toll_free(TcContext *ctx, TcType *from, TcType *to);

/* By declaration, with conditions. Types of the program and generic parameters count too. */
TcImageAnswer tc_image_conforms(TcContext *ctx, TcType *type, SdkDeclId protocol);

/* Whether the rules hold with the generic parameters and Self replaced as in `sub`. Called
 * twice: before the arguments are checked, to bind what a same-type rule fixes, and with
 * `final` when all of them are. YES without rules. */
TcImageAnswer tc_image_requirements(TcContext *ctx, const TcImageRules *rules, TcSubst *sub, bool final);
/* The same for a declaration of the program, whose bounds and where clauses are in its tree. */
const TcImageRules *tc_candidate_rules(TcContext *ctx, const TcSpecCand *c);
/* Only those of the extension of a protocol that a member is in, with the conformance of Self. */
const TcImageRules *tc_extension_rules(TcContext *ctx, const TcSpecCand *c);
/* Whether a type fits a generic parameter of a declaration with these rules as far as being
 * copyable and escapable goes. */
TcImageAnswer tc_image_plain(TcContext *ctx, const TcImageRules *rules, TcType *param, TcType *type);
/* The first implicit bound a call's substitutions disprove, or NULL. */
const char *tc_image_implicit_misfit(TcContext *ctx, const TcSpecCand *c, const TcSubst *sub);
/* Goes, after tc_step_aside, to a place inside a declaration where its rules hold. */
void tc_image_enter(TcContext *ctx, uint32_t owner, const TcGenParamInfo *own, uint32_t own_count, const TcImageRules *rules);
/* Which rule did not hold in the last call that answered no. */
const char *tc_image_failed_rule(TcContext *ctx);

/* The definition whose members a value of a generic parameter or of a member of one has here:
 * the protocols and the class that its bounds name. TC_NO_INDEX without any. */
uint32_t tc_image_param_def(TcContext *ctx, TcType *param);
/* What A of the type inside of `any P` is in the box; an error where P says too little. */
TcType *tc_image_fixed_member(TcContext *ctx, TcType *box, const StrView *names, uint32_t count);
TcType *tc_image_boxed_member(TcContext *ctx, TcType *type, StrView name);
/* The type that stands for Self in a protocol and its extensions, not `any P`. */
bool tc_image_is_self(TcContext *ctx, const TcType *type);
bool tc_names_a_param(TcContext *ctx, TcType *type);
/* The same for Self in a protocol member that demands more of it than the protocol, as in an
 * extension `where Self: Q`; TC_NO_INDEX for any other type. */
uint32_t tc_image_self_def(TcContext *ctx, TcType *type);
/* What `where Self == T` and `where Self: C` around the body say about Self of a protocol; NULL
 * for any other type and without such a rule. */
TcType *tc_image_fixed_self(TcContext *ctx, TcType *type);
TcType *tc_image_self_class(TcContext *ctx, TcType *type);

/* The class that the bounds of a parameter, a protocol for its Self, or `any C & P` name. NULL without one. */
TcType *tc_image_class_bound(TcContext *ctx, TcType *type);
TcImageAnswer tc_image_is_object(TcContext *ctx, uint32_t tid);

/* Equates what two protocols of a parameter say about one superclass. */
void tc_image_join_classes(TcContext *ctx, TcType *param);

/* The member type `name` of a type, by witness, inference or default. For a generic parameter
 * and for Self of a protocol it is a parameter again, one for all paths that must be equal.
 * NULL: no such member. The error type: not known. */
TcType *tc_image_project(TcContext *ctx, TcType *base, StrView name);
TcType *tc_image_project_args(TcContext *ctx, TcType *base, StrView name, TcType *const *args, uint32_t arg_count);
TcImageAnswer tc_image_alias_applies(TcContext *ctx, TcType *type, uint32_t tid, StrView name);
TcType *tc_image_inferred_alias(TcContext *ctx, TcType *type, uint32_t tid, StrView name);
/* The associated type of a protocol or of one that it refines. */
TcAssociated *tc_image_associated(TcContext *ctx, uint32_t proto, StrView name);
/* Whether a protocol of the type, or the protocol itself, declares a type with this name. */
bool tc_image_requires(TcContext *ctx, uint32_t tid, StrView name);
/* The k-th name in the angle brackets of a protocol, or an empty one. */
StrView tc_image_primary(TcContext *ctx, uint32_t proto, uint32_t k);
/* The type, protocol or alias that a name in an inheritance clause means. */
uint32_t tc_image_named_def(TcContext *ctx, StrView name);
bool tc_image_library_type(TcContext *ctx, StrView name, TcNameRef *out);
/* The type M.name of the library module M: of M itself, of what M exports, or of a module that M and another import add
 * (sdk_overlay). TC_NO_INDEX if there is none. */
uint32_t tc_image_type_in(TcContext *ctx, StrView module, StrView name);
/* Declared by the program or by a module that it builds, not by the SDK. */
static inline bool tc_is_program_type(const TcTypeDef *td) { return td->ast_decl || td->is_from_rmod; }
/* The condition under which the program makes the type conform; NULL when there is none. */
const AstWhereClause *tc_image_stated_where(TcContext *ctx, uint32_t tid, uint32_t proto);
/* When Array conforms to `proto` only for one concrete Element type, return that type. */
TcType *tc_image_array_element(TcContext *ctx, uint32_t proto);
/* Told for each extension of the program before any alias is resolved. */
void tc_image_note_extension(TcContext *ctx, uint32_t tid, const AstDecl *d, uint32_t file);
/* Answers by name for tc_check_type_conforms and tc_nominal_is_subtype_of. */
bool tc_image_conforms_to(TcContext *ctx, TcType *type, StrView protocol);
bool tc_image_conforms_to_def(TcContext *ctx, TcType *type, uint32_t def);
/* Whether a type passes that lacks the protocol: Sendable in language mode 5, and in a trial, because an
 * overload is chosen before its missing Sendable is an error. Who lets one pass counts it in missing_sendable. */
bool tc_excuses(TcContext *ctx, uint32_t protocol);
bool tc_excuses_sendable(const TcContext *ctx);
bool tc_image_is_kind_of(TcContext *ctx, uint32_t tid, StrView name);
bool tc_image_is_kind_of_def(TcContext *ctx, uint32_t tid, uint32_t def);
/* For the name lookup in typecheck_names.c; see there. */
TcImageAnswer tc_image_nested_type(TcContext *ctx, uint32_t tid, StrView name, bool aliases, TcNameRef *out);

/* The superclass of a class, with the arguments of `type`, whose entry is `tid`, put in. NULL
 * for a root class, the error type when the arguments are not known. */
TcType *tc_image_superclass(TcContext *ctx, TcType *type, uint32_t tid);
TcType *tc_image_conformance_owner(TcContext *ctx, TcType *type, uint32_t proto);
/* `Self` inside a protocol. */
TcType *tc_image_self(TcContext *ctx, uint32_t proto);

/* All protocols that the type states, each before those it refines. A protocol is the first
 * in its own list. Conditions are not checked. */
uint32_t tc_image_protocols(TcContext *ctx, uint32_t tid, const uint32_t **out, bool *unknown);
/* The same for what the type or extension around a member states, so that the member can be a witness of it. False: not
 * known. */
/* Whether a member can be the one that a requirement asks for, by its name, labels and the form of its types. */
bool tc_may_satisfy(TcContext *ctx, const TcMemberDef *want, const TcMemberDef *have);
bool tc_image_stated_beside(TcContext *ctx, uint32_t tid, const AstDecl *member, const uint32_t **protos, uint32_t *count);
void tc_image_facts_free(TcContext *ctx);
void tc_image_members_free(TcContext *ctx);

/* ---- typecheck_builtin_func.c ---- */

/* The type `Builtin.<name>`: IntN, FPIEEEN, VecNx..., RawPointer, NativeObject and so on. NULL when there is none. */
TcType *tc_builtin_named(TcContext *ctx, StrView name);
/* The same with generic arguments: Builtin.Borrow<T> and Builtin.FixedArray<n, T>. */
TcType *tc_builtin_generic(TcContext *ctx, StrView name, TcType *const *args, uint32_t count);
/* Whether a type is one of the module `Builtin`, and which. `name` can be NULL. */
bool tc_is_builtin_type(TcContext *ctx, TcType *type, StrView *name);

/* The function `Builtin.<name>`, with the types that its name spells out. The same name gives the
 * same symbol until tc_destroy. A `T.self` argument is a parameter of metatype type. NULL when the
 * signature is not known; not_known is set when a library type in it cannot be found. */
TcSymbol *tc_builtin_symbol(TcContext *ctx, StrView name);

#endif
