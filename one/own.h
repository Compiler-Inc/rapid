/*
 * own.h: the rules of ownership that need no flow: what may be declared, and what a single use may ask of a value that
 * cannot be copied, cannot escape, or is only lent. Whether a value is still there when it is used is the business of
 * ir_move.c, which sees the paths.
 *
 * What the stock compiler rejects is refused with ONE_WHY_SOURCE, at its place and in its words. Each text has the name
 * that it has in the table of stock's messages: own_error(cx, loc, inverse_on_class, ...). A program that stock accepts
 * and that we cannot judge is refused with another reason.
 */
#ifndef RAPIDC_ONE_OWN_H
#define RAPIDC_ONE_OWN_H

#include "tt.h"

#ifdef __cplusplus
extern "C" {
#endif

/* own_decl.c: the declarations of the file outside of bodies. */
void own_check_decls(OneCx *cx);
/* own_use.c: the bodies, and the declarations inside them. */
void own_check_tree(OneCx *cx, const TtFile *file);

/* own_decl.c, for own_use.c: a type or function that stands in a body. */
void own_check_local(OneCx *cx, const Dcl *d);
/* Can a value of the type be copied (DCL_K_COPYABLE), may it leave the scope of what it depends on (DCL_K_ESCAPABLE)? */
TyAnswer own_can(OneCx *cx, const Ty *t, DclKnown what, const GenSig *sig);
/* The first type given for a parameter that lacks a required marker, or NULL. */
const Ty *own_missing(OneCx *cx, const GenSig *sig, const GenParam *param, const Ty *arg, const char **marker);

#define own_error(cx, loc, id, ...) \
    one_refuse((cx), ONE_CHECK, ONE_WHY_SOURCE, ONE_CAP_OWNERSHIP, (loc), OWN_SAY_##id, __VA_ARGS__)
/* A text without a name or type in it. */
#define own_error_plain(cx, loc, id) \
    one_refuse((cx), ONE_CHECK, ONE_WHY_SOURCE, ONE_CAP_OWNERSHIP, (loc), "%s", OWN_SAY_##id)

/* ---- Declarations ---- */
#define OWN_SAY_inverse_on_class "%s cannot be '~%s'"
#define OWN_SAY_inverse_extension "cannot suppress '%s' in extension"
#define OWN_SAY_inverse_but_also_conforms "%s '%.*s' required to be '%s' but is marked with '~%s'"
#define OWN_SAY_inverse_generic_but_also_conforms "'%s' required to be '%s' but is marked with '~%s'"
#define OWN_SAY_inverse_conflicts_explicit_composition \
    "composition cannot contain '~%s' when another member requires '%s'"
#define OWN_SAY_inverse_with_class_constraint "composition involving %s cannot contain '~%s'"
#define OWN_SAY_inverse_type_member_in_conforming_type "%s '%.*s' of '%s'-conforming %s '%.*s' has non-%s type '%s'"
#define OWN_SAY_inverse_conditional_must_be_fully_explicit \
    "conditional conformance to '%s' must explicitly state whether '%.*s' is required to conform to '%s' or not"
#define OWN_SAY_inverse_cannot_be_conditional_on_requirement \
    "conditional conformance to suppressible protocol '%s' cannot depend on '%s'"
#define OWN_SAY_requires_not_suitable_inverse_outer_subject \
    "cannot suppress '~%s' on generic parameter '%.*s' defined in outer scope"
#define OWN_SAY_inverse_type_not_invertible "type '%s' cannot be suppressed"
#define OWN_SAY_suppress_nonsuppressable_protocol "conformance to '%.*s' cannot be suppressed"
#define OWN_SAY_copyable_illegal_deinit "deinitializer cannot be declared in %s '%.*s' that conforms to 'Copyable'"
#define OWN_SAY_destructor_decl_on_noncopyable_enum "deinitializers are not yet supported on noncopyable enums"
#define OWN_SAY_noncopyable_enums_do_not_support_indirect \
    "noncopyable enum '%.*s' cannot be marked indirect or have indirect cases yet"
#define OWN_SAY_enum_raw_type_nonconforming_and_noncopyable \
    "'%.*s' declares raw type '%s', but cannot yet conform to RawRepresentable because it is noncopyable"
#define OWN_SAY_noncopyable_objc_enum "noncopyable enums cannot be marked '@objc'"
#define OWN_SAY_noncopyable_parameter_requires_ownership "parameter of noncopyable type '%s' must specify ownership"
#define OWN_SAY_noncopyable_parameter_subscript_unsupported "subscripts cannot have noncopyable parameters yet"
#define OWN_SAY_attr_only_valid_on_func_or_init_params "'%s' may only be used on function or initializer parameters"
#define OWN_SAY_attr_not_on_variadic_parameters "'%s' must not be used on variadic parameters"
#define OWN_SAY_ownership_specifier_nonescaping_closure "'%s' cannot be applied to nonescaping closure"
#define OWN_SAY_cannot_provide_default_value_inout "cannot provide default value to inout parameter '%.*s'"
#define OWN_SAY_noncopyable_effectful_getter "%s of noncopyable type cannot be 'async' or 'throws'"
#define OWN_SAY_noncopyable_cannot_have_read_set_accessor "noncopyable %s cannot provide a read and set accessor"
#define OWN_SAY_functions_mutating_and_not "method must not be declared both '%s' and '%s'"
#define OWN_SAY_tuple_move_only_not_supported "tuple with noncopyable element type '%s' is not supported"
#define OWN_SAY_type_does_not_conform "type '%s' does not conform to protocol '%s'"
#define OWN_SAY_lifetime_dependence_feature_required_return "%s cannot return a ~Escapable result"

/* ---- Uses ---- */
#define OWN_SAY_tuple_containing_move_only_not_supported "type '%s' containing noncopyable element is not supported"
#define OWN_SAY_type_does_not_conform_decl_owner "%s '%s' requires that '%s' conform to '%s'"
#define OWN_SAY_consume_self_in_deinit "'self' cannot be consumed during 'deinit'"
#define OWN_SAY_implicit_conversion_consuming "implicit conversion to '%s' is consuming"
#define OWN_SAY_noncopyable_cast "noncopyable types cannot be conditionally cast"
#define OWN_SAY_sil_movechecking_guaranteed_value_consumed "'%.*s' is borrowed and cannot be consumed"
#define OWN_SAY_sil_movechecking_borrowed_parameter_captured_by_closure \
    "'%.*s' cannot be captured by an escaping closure since it is a borrowed parameter"
#define OWN_SAY_lifetime_variable_outside_scope "lifetime-dependent variable '%.*s' escapes its scope"
#define OWN_SAY_lifetime_value_outside_scope "lifetime-dependent value escapes its scope"

#ifdef __cplusplus
}
#endif

#endif /* RAPIDC_ONE_OWN_H */
