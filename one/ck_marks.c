/* ck_marks.c: words and attributes in front of declarations: whether they may stand there. */
#include "ck.h"

#include "desugar.h"
#include "expand_internal.h"
#include "lexer.h"

#include <string.h>

/* ---- The table ---- */

typedef enum Answer { NOT_ON = 0, ONLY, OF_TYPE, NOT_MEASURED } Answer;
typedef struct Mark { const char *word, *kinds; Answer answer; } Mark;

static const Mark marks[] = {
#define CK_MARK(word, kinds, answer) {word, kinds, answer},
#define CK_KNOWN(word) {word, "", NOT_MEASURED},
#include "ck_marks.def"
#undef CK_MARK
#undef CK_KNOWN
};

static const struct { uint64_t bit; const char *word; } words[] = {
    {MOD_PUBLIC, "public"}, {MOD_PRIVATE, "private"}, {MOD_FILEPRIVATE, "fileprivate"}, {MOD_INTERNAL, "internal"},
    {MOD_PACKAGE, "package"}, {MOD_OPEN, "open"}, {MOD_FINAL, "final"}, {MOD_STATIC, "static"}, {MOD_CLASS, "class"},
    {MOD_OVERRIDE, "override"}, {MOD_MUTATING, "mutating"}, {MOD_NONMUTATING, "nonmutating"}, {MOD_LAZY, "lazy"},
    {MOD_WEAK, "weak"}, {MOD_UNOWNED, "unowned"}, {MOD_UNOWNED_SAFE, "unowned(safe)"},
    {MOD_UNOWNED_UNSAFE, "unowned(unsafe)"}, {MOD_OPTIONAL, "optional"}, {MOD_REQUIRED, "required"},
    {MOD_CONVENIENCE, "convenience"}, {MOD_INDIRECT, "indirect"}, {MOD_NONISOLATED, "nonisolated"},
    {MOD_ISOLATED, "isolated"}, {MOD_DISTRIBUTED, "distributed"}, {MOD_DYNAMIC, "dynamic"}, {MOD_CONSUMING, "consuming"},
    {MOD_BORROWING, "borrowing"}, {MOD_PREFIX, "prefix"}, {MOD_POSTFIX, "postfix"}, {MOD_PRIVATE_SET, "private(set)"},
    {MOD_FILEPRIV_SET, "fileprivate(set)"}, {MOD_INTERNAL_SET, "internal(set)"}, {MOD_PACKAGE_SET, "package(set)"},
    {MOD_PUBLIC_SET, "public(set)"}, {MOD_OPEN_SET, "open(set)"},
};
enum { WORD_COUNT = sizeof words / sizeof words[0], MARK_COUNT = sizeof marks / sizeof marks[0] };

#define ACCESS_WORDS (MOD_PUBLIC | MOD_PRIVATE | MOD_FILEPRIVATE | MOD_INTERNAL | MOD_PACKAGE | MOD_OPEN)
#define SETTER_WORDS (MOD_PRIVATE_SET | MOD_FILEPRIV_SET | MOD_INTERNAL_SET | MOD_PACKAGE_SET | MOD_PUBLIC_SET | MOD_OPEN_SET)

static const Mark *mark_of(StrView word) {
    for (uint32_t i = 0; i < MARK_COUNT; i++)
        if (sv_eq_cstr(word, marks[i].word)) return &marks[i];
    return NULL;
}

/* The letter of ck_marks.def. 0: none. */
static char letter_of(const AstDecl *d) {
    switch (d->kind) {
        case DECL_STRUCT: return 'S';
        case DECL_CLASS: return 'C';
        case DECL_ENUM: return 'E';
        case DECL_PROTOCOL: return 'P';
        case DECL_EXTENSION: return 'X';
        case DECL_ACTOR: return 'A';
        case DECL_FUNC: return 'F';
        case DECL_VAR: case DECL_LET: return 'V';
        case DECL_TYPEALIAS: return 'T';
        case DECL_PRECEDENCEGROUP: return 'G';
        case DECL_ENUM_CASE: return 'K';
        case DECL_INIT: return 'I';
        case DECL_DEINIT: return 'D';
        case DECL_SUBSCRIPT: return 'U';
        case DECL_ASSOCIATEDTYPE: return 'N';
        default: return 0;
    }
}

static const char *keyword_of(char letter) {
    static const char *const names[] = {"Sstruct", "Cclass", "Eenum", "Pprotocol", "Ffunc", "Vvar", "Iinit", "Ddeinit"};
    for (size_t i = 0; i < sizeof names / sizeof names[0]; i++)
        if (names[i][0] == letter) return names[i] + 1;
    return "import";
}

/* ---- The place ---- */

typedef struct Place {
    OneCx *cx;
    const AstDecl *decl;
    char kind;                      /* letter_of */
    bool top, local;                /* neither: a member */
    char around;                    /* a member: S, C, E, P or A, of an extension that of its type; 0: not known */
    const Dcl *type;                /* of a member; NULL: not known, or local */
    bool in_extension;
    bool is_static, is_computed, is_stored, has_init, has_setter;       /* of a variable or subscript */
} Place;

static bool is_word(StrView have, const char *want) { return sv_eq_cstr(have, want); }

/* `{ get }` and `{ get set }` of a protocol count as computed. Without an accessor that is read it is a getter. */
static void look_at_storage(Place *p) {
    const AstDecl *d = p->decl;
    if (d->kind == DECL_SUBSCRIPT) {
        p->is_computed = true;
        for (uint32_t i = 0; i < d->as.func_decl.accessor_count; i++) {
            const StrView word = d->as.func_decl.accessors[i].kind;
            p->has_setter |= is_word(word, "set") || is_word(word, "_modify") || is_word(word, "unsafeMutableAddress") ||
                             is_word(word, "modify") || is_word(word, "yielding mutate") || is_word(word, "mutate");
        }
        return;
    }
    p->is_stored = true;
    for (uint32_t b = 0; b < d->as.var_decl.binding_count; b++) {
        const AstPatternBinding *pb = &d->as.var_decl.bindings[b];
        p->has_init |= pb->init != NULL;
        if (!pb->has_accessor_block) continue;
        bool observes = pb->accessor_count > 0;
        for (uint32_t i = 0; i < pb->accessor_count; i++) {
            const StrView word = pb->accessors[i].kind;
            observes &= is_word(word, "willSet") || is_word(word, "didSet");
            p->has_setter |= is_word(word, "set") || is_word(word, "_modify") || is_word(word, "unsafeMutableAddress") ||
                             is_word(word, "modify") || is_word(word, "mutate") || is_word(word, "init");
        }
        p->is_stored = observes;
        p->is_computed = !observes;
    }
    p->has_setter |= p->is_stored && d->kind == DECL_VAR;
}

static Place place_of(OneCx *cx, const AstDecl *d, const DsScope *scope) {
    Place p = {.cx = cx, .decl = d, .kind = letter_of(d), .is_static = (d->mods & (MOD_STATIC | MOD_CLASS)) != 0};
    if (p.kind == 'V' || p.kind == 'U') look_at_storage(&p);
    p.top = !scope;
    if (!scope) return p;
    const AstDecl *outer = scope->accessor || scope->closure ? NULL : scope->decl;
    switch (outer ? letter_of(outer) : 0) {
        case 'S': case 'C': case 'E': case 'P': case 'A':
            p.around = letter_of(outer);
            p.type = dcl_of_ast(cx, outer, 0);
            break;
        case 'X': {
            const Dcl *ext = dcl_of_ast(cx, outer, 0);
            p.in_extension = true;
            p.type = ext ? dcl_nominal(cx, ext) : NULL;
            if (!p.type) break;
            switch (p.type->kind) {
                case DCL_STRUCT: p.around = 'S'; break;
                case DCL_CLASS: p.around = 'C'; break;
                case DCL_ENUM: p.around = 'E'; break;
                case DCL_PROTOCOL: p.around = 'P'; break;
                case DCL_ACTOR: p.around = 'A'; break;
                default: break;
            }
            break;
        }
        default: p.local = true;
    }
    return p;
}

static bool in_class(const Place *p) { return p->around == 'C' || p->around == 'A'; }
/* A member of something that is known to be no class. */
static bool in_value(const Place *p) { return p->around == 'S' || p->around == 'E'; }
/* Known to be no member of a class: also at the top, in a body and in a protocol. */
static bool not_in_class(const Place *p) { return p->top || p->local || in_value(p) || p->around == 'P'; }
static bool in_objc_protocol(const Place *p) {
    const AstDecl *proto = p->around == 'P' && p->type ? p->type->ast : NULL;
    for (uint32_t i = 0; proto && i < proto->attrs.count; i++)
        if (is_word(proto->attrs.items[i].name, "@objc")) return true;
    return false;
}
static const char *type_name(const Place *p) { return p->type ? one_printf(p->cx->arena, "%.*s", (int)p->type->name.len, p->type->name.ptr) : "_"; }

/* ---- Rules for single words. True: said something, so that the next word is looked at. ---- */

static bool refuse_access(const Place *p, uint64_t bit, const char *word, SrcLoc loc) {
    OneCx *cx = p->cx;
    const bool setter = (bit & SETTER_WORDS) != 0;
    if (p->local)
        return ck_error(cx, loc, "attr_name_only_at_non_local_scope", "attribute '%s' can only be used in a non-local scope", word);
    if (p->around == 'P' && !p->in_extension)
        return ck_error(cx, loc, "access_control_in_protocol", "'%s' modifier cannot be used in protocols", word);
    if (p->kind == 'X' && p->decl->as.type_decl.inherit_count)
        return ck_error(cx, loc, "extension_access_with_conformances",
                        "'%s' modifier cannot be used with extensions that declare protocol conformances", word);
    if ((bit & (MOD_PACKAGE | MOD_PACKAGE_SET)) && !cx->module->options->package_name)
        return ck_error(cx, loc, "access_control_requires_package_name",
                        "the package access level requires a package name; set it with the compiler flag -package-name");
    if (setter && !p->has_setter) {
        const char *what = p->decl->kind == DECL_LET ? "constants" : p->kind == 'U' ? "read-only subscripts"
                           : p->top ? "read-only variables" : "read-only properties";
        return ck_error(cx, loc, "access_control_setter_read_only", "'%s' modifier cannot be applied to %s", word, what);
    }
    if (bit != MOD_OPEN || p->kind == 'X') return true;
    if (p->kind == 'C') {
        if (p->decl->mods & MOD_FINAL)
            return ck_error(cx, loc, "open_decl_cannot_be_final", "class cannot be declared both 'final' and 'open'");
        return true;
    }
    const bool member = in_class(p) && (p->kind == 'F' || p->kind == 'V' || p->kind == 'U');
    if (member && (p->decl->mods & MOD_FINAL))
        return ck_error(cx, loc, "open_decl_cannot_be_final", "member cannot be declared both 'final' and 'open'");
    /* Swift 4 diagnosed 'open' on an implicitly final member as a warning. */
    if (member && (cx->options->language_mode != 4 ||
                   (cx->options->warnings_as_errors && !cx->options->suppress_warnings))) {
        const char *what = (p->decl->mods & MOD_STATIC) ? "static declarations" :
                           p->decl->kind == DECL_LET ? "'let' properties" :
                           p->type && (p->type->flags & DCL_F_FINAL) ? "members of 'final' classes" : NULL;
        if (what)
            return ck_error(cx, loc, "implicitly_final_cannot_be_open",
                            "%s are implicitly 'final'; use 'public' instead of 'open'", what);
    }
    if ((member && p->around == 'C') || (p->in_extension && !p->around)) return true;
    return ck_error(cx, loc, "access_control_open_bad_decl",
                    "only classes and overridable class members can be declared 'open'; use 'public'");
}

static bool refuse_mutating(const Place *p, uint64_t bit, const char *word, SrcLoc loc) {
    if (p->top || p->local)
        return ck_error(p->cx, loc, "mutating_invalid_global_scope", "'%s' is only valid on methods", word);
    const bool owns = (bit & (MOD_CONSUMING | MOD_BORROWING)) != 0;
    if (in_class(p) && !owns)
        return ck_error(p->cx, loc, "mutating_invalid_classes", "'%s' is not valid on %s methods in classes", word,
                        p->is_static ? "static" : "instance");
    if (p->is_static)
        return ck_error(p->cx, loc, "static_functions_not_mutating", "static functions must not be declared mutating");
    return true;
}

static bool is_operator_func(const AstDecl *d) {
    return !d->as.func_decl.name.backticked && lexer_is_operator_name(d->as.func_decl.name.name);
}

static bool check_word(const Place *p, uint64_t bit, const char *word, SrcLoc loc) {
    OneCx *cx = p->cx;
    const AstDecl *d = p->decl;
    if (bit & (ACCESS_WORDS | SETTER_WORDS)) return refuse_access(p, bit, word, loc);
    if (bit & (MOD_MUTATING | MOD_NONMUTATING | MOD_CONSUMING | MOD_BORROWING)) return refuse_mutating(p, bit, word, loc);
    if (bit == MOD_FINAL) {
        if (p->kind == 'C' || p->kind == 'A') return true;
        if (not_in_class(p))
            return ck_error(cx, loc, "member_cannot_be_final", "only classes and class members may be marked with 'final'");
        if (d->mods & MOD_STATIC)
            return ck_error(cx, loc, "static_decl_already_final", "static declarations are already final");
    }
    if (bit == MOD_OVERRIDE && p->kind != 'N' && (p->top || p->local || in_value(p) || (p->around == 'P' && p->in_extension)))
        return ck_error(cx, loc, "override_nonclass_decl", "'override' can only be specified on class members");
    if (bit == MOD_NONISOLATED && p->around == 'A' && p->is_stored && p->has_setter && !p->is_static && !(d->mods & MOD_UNSAFE))
        return ck_error(cx, loc, "nonisolated_mutable_storage", "'nonisolated' cannot be applied to mutable stored properties");
    if (bit == MOD_LAZY) {
        if (d->kind == DECL_LET) return ck_error(cx, loc, "lazy_not_on_let", "'lazy' cannot be used on a let");
        if (!p->has_init) return ck_error(cx, loc, "lazy_requires_initializer", "lazy properties must have an initializer");
    }
    if (bit == MOD_OPTIONAL) {
        if (p->around != 'P' || p->in_extension)
            return ck_error(cx, loc, "optional_attribute_non_protocol", "'optional' can only be applied to protocol members");
        if (!in_objc_protocol(p))
            return ck_error(cx, loc, "optional_attribute_non_objc_protocol",
                            "'optional' can only be applied to members of an '@objc' protocol");
    }
    if (bit == MOD_REQUIRED) {
        if (p->around == 'C' && p->in_extension)
            return ck_error(cx, loc, "required_initializer_in_extension",
                            "'required' initializer must be declared directly in class '%s' (not in an extension)", type_name(p));
        if (in_value(p) || p->around == 'P' || p->around == 'A')
            return ck_error(cx, loc, "required_initializer_nonclass", "'required' initializer in non-class type '%s'", type_name(p));
    }
    if (bit == MOD_CONVENIENCE && (in_value(p) || p->around == 'P' || p->around == 'A'))
        return ck_error(cx, loc, "no_convenience_keyword_init", "initializers in %s are not marked with 'convenience'",
                        p->around == 'S' ? "structs" : p->around == 'E' ? "enums" : p->around == 'A' ? "actors" : "protocols");
    if (bit == MOD_INDIRECT && p->kind == 'K') {
        for (uint32_t i = 0; i < d->as.enum_case.elem_count; i++) {
            const AstEnumCaseElem *e = &d->as.enum_case.elems[i];
            if (!e->has_assoc_params)
                return ck_error(cx, loc, "indirect_case_without_payload",
                                "enum case '%.*s' without associated value cannot be 'indirect'", (int)e->name.name.len, e->name.name.ptr);
        }
    }
    if (bit == MOD_DISTRIBUTED && p->kind == 'C')
        return ck_error(cx, loc, "distributed_actor_not_actor",
                        "'distributed' can only be applied to 'actor' definitions, and distributed actor-isolated async functions");
    if ((bit & (MOD_PREFIX | MOD_POSTFIX)) && p->kind == 'F') {
        if (!is_operator_func(d))
            return ck_error(cx, loc, "attribute_requires_operator_identifier", "'%s' requires a function with an operator identifier", word);
        if (d->as.func_decl.param_count != 1)
            return ck_error(cx, loc, "attribute_requires_single_argument", "'%s' requires a function with one argument", word);
    }
    return true;
}

/* ---- Rules for single attributes ---- */

static bool contains(StrView text, const char *word) {
    const size_t n = strlen(word);
    for (uint32_t i = 0; i + n <= text.len; i++)
        if (!memcmp(text.ptr + i, word, n)) return true;
    return false;
}

static bool is_any(const char *word, const char *const *of, size_t count) {
    for (size_t i = 0; i < count; i++)
        if (!strcmp(word, of[i])) return true;
    return false;
}
#define IS_ANY(word, ...) is_any(word, (const char *const[]){__VA_ARGS__}, sizeof((const char *const[]){__VA_ARGS__}) / sizeof(char *))

static bool check_objc(const Place *p, SrcLoc loc) {
    OneCx *cx = p->cx;
    const AstDecl *d = p->decl;
    if (p->kind == 'E') {
        if (!d->as.type_decl.inherit_count)
            return ck_error(cx, loc, "objc_enum_no_raw_type", "'@objc' enum must declare an integer raw type");
        return true;
    }
    if (p->kind == 'X') {
        const Dcl *ext = dcl_of_ast(cx, d, 0), *type = ext ? dcl_nominal(cx, ext) : NULL;
        if (type && type->kind != DCL_CLASS && type->kind != DCL_ACTOR)
            return ck_error(cx, loc, "objc_extension_not_class", "'@objc' can only be applied to an extension of a class");
        return true;
    }
    if (p->kind == 'K') {
        const AstDecl *type = p->type ? p->type->ast : NULL;
        if (!type) return true;
        for (uint32_t i = 0; i < type->attrs.count; i++)
            if (is_word(type->attrs.items[i].name, "@objc")) return true;
        return ck_error(cx, loc, "objc_enum_case_req_objc_enum", "'@objc' enum case is not allowed outside of an '@objc' enum");
    }
    if (p->kind == 'C' || p->kind == 'P' || p->kind == 'A') return true;
    if (p->top || p->local || in_value(p) || (p->around == 'P' && (p->in_extension || (p->type && !in_objc_protocol(p)))))
        return ck_error(cx, loc, "invalid_objc_decl_context",
                        "'@objc' can only be used with members of classes, '@objc' protocols, and concrete extensions of classes");
    return true;
}

static bool check_managed(const Place *p, SrcLoc loc) {
    OneCx *cx = p->cx;
    if (p->kind == 'F') {
        if (not_in_class(p) || p->is_static)
            return ck_error(cx, loc, "attr_NSManaged_not_instance_member", "'@NSManaged' only allowed on an instance property or method");
        if (p->decl->as.func_decl.has_body)
            return ck_error(cx, loc, "attr_NSManaged_method_body",
                            "'@NSManaged' method cannot have a body; it must be provided at runtime");
        return true;
    }
    if (p->decl->kind == DECL_LET)
        return ck_error(cx, loc, "attr_NSManaged_let_property", "'@NSManaged' not allowed on a 'let' property");
    if (!p->is_stored) return ck_error(cx, loc, "attr_NSManaged_not_stored", "'@NSManaged' not allowed on computed properties");
    if (p->has_init)
        return ck_error(cx, loc, "attr_NSManaged_initial_value", "'@NSManaged' property cannot have an initial value");
    if (not_in_class(p) || p->is_static)
        return ck_error(cx, loc, "attr_NSManaged_not_instance_member", "'@NSManaged' only allowed on an instance property or method");
    return true;
}

static bool check_available(const Place *p, const AstAttr *attr) {
    if (!contains(attr->raw_args, "*, unavailable") && !contains(attr->raw_args, "*,unavailable")) return true;
    if (p->kind == 'D' || p->kind == 'N')
        return ck_error(p->cx, attr->loc, "availability_decl_no_unavailable", "%s cannot be marked unavailable with '@available'",
                        p->kind == 'D' ? "deinitializer" : "associated type");
    if (p->kind == 'V' && p->is_stored && !p->top && (!p->is_static || p->local) && p->around != 'P')
        return ck_error(p->cx, attr->loc, "availability_stored_property_no_unavailable",
                        "stored properties cannot be marked unavailable with '@available'");
    if (p->around == 'P' && !p->in_extension && p->type && !in_objc_protocol(p) && p->kind != 'T')
        return ck_error(p->cx, attr->loc, "unavailable_method_non_objc_protocol",
                        "protocol members can only be marked unavailable in an '@objc' protocol");
    return true;
}

static bool check_attr(const Place *p, const AstAttr *attr, const char *word) {
    OneCx *cx = p->cx;
    const SrcLoc loc = attr->loc;
    const bool outside = not_in_class(p) || p->is_static;
    if (!strcmp(word, "@_implementationOnly") && p->kind && strchr("FVIU", p->kind) && !(p->decl->mods & MOD_OVERRIDE))
        return ck_error(cx, loc, "implementation_only_override", "'%s' can only be used on overrides", word);
    if (!strcmp(word, "@objc")) return check_objc(p, loc);
    if (!strcmp(word, "@NSManaged")) return check_managed(p, loc);
    if (!strcmp(word, "@available")) return check_available(p, attr);
    if (!strcmp(word, "@nonobjc")) {
        const Dcl *ext = p->kind == 'X' ? dcl_of_ast(cx, p->decl, 0) : NULL, *type = ext ? dcl_nominal(cx, ext) : NULL;
        if (type && type->kind != DCL_CLASS && type->kind != DCL_ACTOR)
            return ck_error(cx, loc, "invalid_nonobjc_extension", "only extensions of classes can be declared '@nonobjc'");
        if (p->kind == 'F' && not_in_class(p))
            return ck_error(cx, loc, "invalid_nonobjc_decl", "only class members and extensions of classes can be declared '@nonobjc'");
    }
    if (IS_ANY(word, "@inlinable", "@_optimize") && p->kind == 'V' && p->is_stored)
        return ck_error(cx, loc, "attribute_invalid_on_stored_property", "'%s' attribute cannot be applied to stored properties", word);
    if (IS_ANY(word, "@IBAction", "@IBSegueAction") && outside)
        return ck_error(cx, loc, "invalid_ibaction_decl", "only instance methods can be declared '%s'", word);
    if (IS_ANY(word, "@IBOutlet", "@IBInspectable", "@GKInspectable") && outside)
        return ck_error(cx, loc, "attr_must_be_used_on_class_instance", "only class instance properties can be declared '%s'", word);
    if (!strcmp(word, "@IBOutlet") && !p->has_setter)
        return ck_error(cx, loc, "iboutlet_only_mutable", "'@IBOutlet' requires property to be mutable");
    if (!strcmp(word, "@NSCopying")) {
        if (not_in_class(p))
            return ck_error(cx, loc, "nscopying_only_on_class_properties", "'@NSCopying' may only be used on properties in classes");
        if (!p->has_setter) return ck_error(cx, loc, "nscopying_only_mutable", "'@NSCopying' requires property to be mutable");
    }
    if (!strcmp(word, "@warn_unqualified_access") && (p->top || p->local))
        return ck_error(cx, loc, "attr_methods_only", "only methods can be declared '%s'", word);
    if (IS_ANY(word, "@_silgen_name", "@_cdecl", "@section") && p->local)
        return ck_error(cx, loc, "attr_name_only_at_non_local_scope", "attribute '%s' can only be used in a non-local scope", word + 1);
    if (IS_ANY(word, "@_cdecl", "@c") && p->kind == 'F' && !p->top && !p->local)
        return ck_error(cx, loc, "cdecl_not_at_top_level", "'%s' can only be applied to global functions", word);
    if (!strcmp(word, "@concurrent")) {
        if (p->kind == 'V' && p->is_stored)
            return ck_error(cx, loc, "attr_not_on_stored_properties", "'%s' must not be used on stored properties", word);
        if (p->kind == 'F' && !(p->decl->mods & MOD_ASYNC))
            return ck_error(cx, loc, "execution_behavior_only_on_async", "cannot use '%s' on non-async %s", word,
                            p->top || p->local ? "global function" : "instance method");
    }
    return true;
}

/* ---- The walk ---- */

static bool stands(const Place *p, const Mark *m, SrcLoc loc) {
    if (m->answer == NOT_MEASURED || !p->kind || strchr(m->kinds, p->kind)) return true;
    const bool attribute = m->word[0] == '@';
    const char *name = m->word + attribute;
    switch (m->answer) {
        case OF_TYPE:
            return ck_error(p->cx, loc, "type_attribute_applied_to_decl", "attribute can only be applied to types, not declarations");
        case ONLY: {
            const char *first = *m->kinds ? keyword_of(m->kinds[0]) : strstr("@testable @_exported", m->word) ? "import" : "param";
            return ck_error(p->cx, loc, "attr_only_one_decl_kind", "'%s' may only be used on '%s' declarations", m->word, first);
        }
        default: break;
    }
    if (attribute)
        return ck_error(p->cx, loc, "invalid_decl_attribute", "'@%s' attribute cannot be applied to this declaration", name);
    return ck_error(p->cx, loc, "invalid_decl_modifier", "'%s' modifier cannot be applied to this declaration", name);
}

static void check_operator_marks(OneCx *cx, const AstDecl *d) {
    for (uint32_t i = 0; i < d->attrs.count; i++)
        (void)ck_error(cx, d->attrs.items[i].loc, "operator_decl_should_not_contain_other_attributes",
                       "unexpected attribute '%.*s' in operator declaration", (int)d->attrs.items[i].name.len, d->attrs.items[i].name.ptr);
}

/* `var x { 3 }`. A wrapper or a macro may say the type of what it stands on, and an expansion leaves types open: asked
 * before that. */
static void check_computed_types(OneCx *cx, const AstDecl *d) {
    for (uint32_t i = 0; i < d->as.var_decl.binding_count && !d->attrs.count; i++) {
        const AstPatternBinding *b = &d->as.var_decl.bindings[i];
        bool observes = b->accessor_count > 0;
        if (!b->has_accessor_block || b->type || !b->pattern || b->pattern->kind != PAT_IDENT) continue;
        for (uint32_t k = 0; k < b->accessor_count; k++)
            observes &= sv_eq_cstr(b->accessors[k].kind, "willSet") || sv_eq_cstr(b->accessors[k].kind, "didSet");
        if (!observes) (void)ck_error(cx, b->pattern->loc, "computed_property_missing_type", "computed property must have an explicit type");
    }
}

static DsWalk check_decl(void *ctx, AstDecl **slot, const DsScope *scope) {
    OneCx *cx = ctx;
    const AstDecl *d = *slot;
    if (d->kind == DECL_OPERATOR) check_operator_marks(cx, d);
    if (d->kind == DECL_VAR) check_computed_types(cx, d);
    if (d->kind == DECL_MACRO) return DS_SKIP;
    if (!letter_of(d) || (!d->mods && !d->attrs.count)) return DS_GO;
    const Place p = place_of(cx, d, scope);
    for (uint32_t i = 0; i < WORD_COUNT; i++) {
        if (!(d->mods & words[i].bit)) continue;
        const char *word = words[i].word;
        /* `indirect case` and accessors have their word in the tree as well. */
        const Mark *m = mark_of(sv_from_cstr(word));
        if (!m) continue;
        const uint32_t before = cx->refusals.count;
        if (stands(&p, m, d->loc)) (void)check_word(&p, words[i].bit, word, d->loc);
        if (cx->refusals.count > before) cx->refusals.items[before].loc = ck_word(cx, d, word);
    }
    for (uint32_t i = 0; i < d->attrs.count; i++) {
        const AstAttr *a = &d->attrs.items[i];
        const StrView mark_name = sv_eq_cstr(a->name, "@_frozen") ? sv_from_cstr("@frozen") : a->name;
        const Mark *m = mark_of(mark_name);
        if (m) {
            if (stands(&p, m, a->loc)) (void)check_attr(&p, a, m->word);
            continue;
        }
        const Dcl *what = NULL;
        const char first = a->name.len > 1 ? a->name.ptr[1] : 0;
        if (first != '_' && !(first >= 'a' && first <= 'z')) continue;
        if (memchr(a->name.ptr, '.', a->name.len) || memchr(a->name.ptr, ':', a->name.len)) continue;
        /* A type, a wrapper or a macro can have such a name too. */
        const DclAttr role = dcl_attr_at(cx, a, one_walk_scope(cx, scope), cx->file, one_walk_in_body(scope), &what);
        if (role == DCL_ATTR_BUILT_IN)
            (void)ck_error(cx, a->loc, "unknown_attr_name", "unknown attribute '%.*s'", (int)a->name.len - 1, a->name.ptr + 1);
    }
    return DS_GO;
}

void ck_marks(OneCx *cx, SourceFile *source) {
    const DsVisitor v = {.ctx = cx, .decl = check_decl};
    (void)ds_walk_file(&v, source);
}
