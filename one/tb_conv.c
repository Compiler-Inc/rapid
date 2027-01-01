/*
 * tb_conv.c: conversions. From the type a value has and the type its place wants follows one chain of CONVERT nodes.
 *
 * `rule_of` decides which rule applies, `build` makes the nodes. The order of the rules in rule_of is that of the
 * language, and each pair of types has one rule only, so the answer never depends on what was tried before.
 * Measured with the stock compiler (Optional): if the source is the wanted type with some `?` taken off, it is wrapped
 * that often; else both Optionals are mapped as deep as the types allow, and what is left over is wrapped inside.
 */
#include "tb.h"
#include "ty_say.h"

#include "dcl_image.h"
#include "dcl_sendable.h"
#include "ty_table.h"

typedef enum Rule {
    R_NONE = 0,         /* no rule fits */
    R_NOT_COPYABLE, R_NOT_ESCAPABLE, /* the destination existential requires a marker the source lacks */
    R_UNKNOWN,          /* a fact is missing: a type, a conformance, a superclass */
    R_SAME,
    R_TO_OPAQUE, R_FROM_OPAQUE,
    R_WRAP, R_MAP,
    R_HASHABLE,
    R_ERASE, R_EXIST_TO_EXIST, R_META_TO_OBJECT, R_ERASE_META,
    R_UPCAST, R_UPCAST_META,
    R_CF,               /* between a class of Core Foundation and the one of Objective-C that it is bridged to */
    R_OPEN_UPCAST,      /* any C & P, or any P with P: C, to C: opened, then upcast */
    R_TUPLE, R_FUNC, R_COLLECTION,
    R_DOUBLE_CGFLOAT,
    R_ARRAY_TO_PTR, R_STRING_TO_PTR, R_PTR_TO_PTR, R_INOUT_TO_PTR,
    R_BRIDGE_TO_OBJC, R_BRIDGE_FROM_OBJC,
    R_TO_REF, R_FROM_REF,
} Rule;

typedef struct Conv {
    OneCx *cx;
    const GenSig *in;       /* signature that dependent types belong to */
    const TbFn *body;       /* source and declaration for diagnostics, NULL for conversions during lowering */
    bool is_explicit;       /* written with `as`: bridging is allowed */
    bool to_c;              /* the argument of a function or method of a header, called by its name */
    bool in_function;       /* what a function takes or gives: the elements of a tuple stay in their places */
} Conv;

/* An id for questions about an opened existential. It never gets into a tree. */
#define QUESTION_ID UINT32_MAX

static Rule rule_of(const Conv *c, const Ty *from, const Ty *to);
static const Ty *bridged_class(const Conv *c, const Ty *t, bool *unknown);
static bool is_error(const Conv *c, const Ty *t);
static const Ty *ns_error(const Conv *c);

static bool fits(Rule r) { return r > R_UNKNOWN; }

static bool is_known(const Conv *c, const Ty *t, DclKnown which) {
    return t->kind == TY_NOMINAL && dcl_is_known(c->cx, t->as.nominal.decl, which);
}

static const Ty *only_arg(const Ty *t) {
    return t->kind == TY_NOMINAL && t->as.nominal.arg_count == 1 ? t->as.nominal.args[0] : NULL;
}

/* ---- Classes ---- */

static TyAnswer derives(const Conv *c, const Ty *from, const Ty *to) {
    if (!ty_known(from) || !ty_known(to)) return TY_CANNOT_TELL;
    to = ty_reduce(c->cx, to, c->in);
    if (!ty_known(to)) return TY_CANNOT_TELL;
    const Ty *t = ty_reduce(c->cx, from, c->in);
    while (t) {
        if (t == to) return TY_YES;
        if (!ty_known(t)) return TY_CANNOT_TELL;
        t = t->kind == TY_SELF ? t->as.inner : ty_superclass(c->cx, t, c->in);
    }
    return TY_NO;
}

static Rule rule_for(TyAnswer a, Rule yes) {
    return a == TY_YES ? yes : a == TY_NO ? R_NONE : R_UNKNOWN;
}

/* The class of Objective-C that the header bridges `t` to. NULL: none is recorded. */
static const Ty *core_object(const Conv *c, const Ty *t) {
    const SdkForeign *f = t->kind == TY_NOMINAL ? dcl_foreign(c->cx, t->as.nominal.decl) : NULL;
    const SdkImage *image = dcl_sdk_image(c->cx);
    if (!f || f->kind != SDK_FOREIGN_CF_CLASS || !image || !f->selector || !*f->selector) return NULL;
    const SdkDeclId id = sdk_objc_class(image, sv_from_cstr(f->selector));
    const Dcl *d = id ? dcl_image_decl(c->cx, id) : NULL;
    return d ? ty_nominal(c->cx, d, NULL, 0) : NULL;
}

static bool is_core_class(const Conv *c, const Ty *t) {
    const SdkForeign *f = t->kind == TY_NOMINAL ? dcl_foreign(c->cx, t->as.nominal.decl) : NULL;
    return f && f->kind == SDK_FOREIGN_CF_CLASS;
}

/* A generic parameter bounded by one of the two is not converted to the other. */
static Rule class_to_class(const Conv *c, const Ty *from, const Ty *to) {
    const Rule up = rule_for(derives(c, from, to), R_UPCAST);
    if (up != R_NONE || from->kind != TY_NOMINAL || is_core_class(c, from) == is_core_class(c, to)) return up;
    const Ty *object = core_object(c, is_core_class(c, from) ? from : to);
    if (!object) return R_NONE;
    return rule_for(is_core_class(c, from) ? derives(c, object, to) : derives(c, from, object), R_CF);
}

/* ---- Opaque types ---- */

/* Is `plain` the type `veiled` when one looks through the `some` types in it? */
static bool is_behind(const Conv *c, const Ty *veiled, const Ty *plain) {
    if (veiled == plain) return true;
    if (!(veiled->flags & TY_HAS_OPAQUE)) return false;
    if (veiled->kind == TY_OPAQUE) {
        const DclBehind *all;
        uint32_t count;
        if (!dcl_opaque_choices(c->cx, veiled->as.opaque.owner, veiled->as.opaque.index, &all, &count)) return false;
        for (uint32_t i = 0; i < count; i++) {
            const Ty *u = ty_subst(c->cx, all[i].type, veiled->as.opaque.subs, c->in);
            if (ty_known(u) && u != veiled && is_behind(c, u, plain)) return true;
        }
        return false;
    }
    if (veiled->kind != plain->kind) return false;
    switch (veiled->kind) {
        case TY_NOMINAL:
            if (veiled->as.nominal.decl != plain->as.nominal.decl) return false;
            if (veiled->as.nominal.arg_count != plain->as.nominal.arg_count) return false;
            for (uint32_t i = 0; i < veiled->as.nominal.arg_count; i++) {
                if (!is_behind(c, veiled->as.nominal.args[i], plain->as.nominal.args[i])) return false;
            }
            return true;
        case TY_TUPLE:
            if (veiled->as.tuple.count != plain->as.tuple.count) return false;
            for (uint32_t i = 0; i < veiled->as.tuple.count; i++) {
                const TyElem *a = &veiled->as.tuple.elems[i], *b = &plain->as.tuple.elems[i];
                if (!sv_eq(a->label, b->label) || !is_behind(c, a->type, b->type)) return false;
            }
            return true;
        case TY_METATYPE: return is_behind(c, veiled->as.inner, plain->as.inner);
        default: return false;
    }
}

/* ---- Existentials ---- */

static const Ty *resolve_exist_subject(const Conv *c, const Ty *t, const Ty *subject) {
    if (subject->kind == TY_PARAM) return t;
    if (subject->kind != TY_ASSOC) return NULL;
    const Ty *base = resolve_exist_subject(c, t, subject->as.assoc.base);
    if (!ty_known(base)) return NULL;
    if (subject->as.assoc.base->kind == TY_PARAM) {
        const Conf *conf = NULL;
        if (ty_conforms(c->cx, base, subject->as.assoc.assoc->parent, c->in, &conf) != TY_YES) return NULL;
        return ty_witness_type(c->cx, conf, subject->as.assoc.assoc, c->in);
    }
    return ty_assoc(c->cx, base, subject->as.assoc.assoc, c->in);
}

/* `any P<Int>`: the associated types must be those that are written. */
static TyAnswer meets_requirements(const Conv *c, const Ty *t, const Ty *exist) {
    for (uint32_t i = 0; i < exist->as.exist.req_count; i++) {
        const GenReq *req = &exist->as.exist.reqs[i];
        const Conf *conf = NULL;
        if (req->kind != GEN_SAME_TYPE || req->subject->kind != TY_ASSOC) return TY_CANNOT_TELL;
        if (req->subject->as.assoc.base->kind == TY_PARAM) {
            TyAnswer a = ty_conforms(c->cx, t, req->subject->as.assoc.assoc->parent, c->in, &conf);
            if (a != TY_YES) return a;
        }
        const Ty *is = resolve_exist_subject(c, t, req->subject);
        if (!ty_known(is)) return TY_CANNOT_TELL;
        const Ty *want = ty_reduce(c->cx, req->type, c->in);
        if (!ty_known(want)) return TY_CANNOT_TELL;
        if (ty_reduce(c->cx, is, c->in) != want) return TY_NO;
    }
    return TY_YES;
}

static bool excused_marker(const Conv *c, const Ty *t, const Dcl *proto, const Conf **out) {
    const bool is_question = t->kind == TY_OPENED && t->as.opened.id == QUESTION_ID;
    const bool is_sendable = dcl_is_known(c->cx, proto, DCL_K_SENDABLE);
    if (is_sendable) {
        bool ok = dcl_sendable(c->cx, t, c->in).answer == TY_YES;
        if (!ok && ty_is_class(c->cx, t, c->in)) {
            const Ty *super = ty_superclass(c->cx, t, c->in);
            ok = super && ty_known(super) && dcl_sendable(c->cx, super, c->in).answer == TY_YES;
        }
        if (!ok) {
            /* Swift 5 mode allows existential-to-existential Sendable erasure too. */
            ok = c->cx->options->language_mode < 6u ||
                 (c->body && !c->body->given.is_argument && dcl_predates_concurrency(c->cx, c->body->given.to)) ||
                 (!is_question && (dcl_is_excused(c->cx, t) == TY_YES ||
                                   (c->body && c->body->scope && dcl_predates_concurrency(c->cx, c->body->scope))));
        }
        if (!ok) return false;
        if (out) *out = ty_simple_conf(c->cx, CONF_MARKER, t, proto);
        return true;
    }
    if (!is_question && (proto->flags & DCL_F_MARKER) && c->cx->options->language_mode < 6u &&
        !dcl_is_known(c->cx, proto, DCL_K_COPYABLE) && !dcl_is_known(c->cx, proto, DCL_K_ESCAPABLE) &&
        !dcl_is_known(c->cx, proto, DCL_K_BITWISE_COPYABLE)) {
        if (out) *out = ty_simple_conf(c->cx, CONF_MARKER, t, proto);
        return true;
    }
    return false;
}

/* Can a value of type `t` (not an existential) be put into `exist`? `confs` NULL: only asked. */
static TyAnswer satisfies(const Conv *c, const Ty *t, const Ty *exist, const Conf **confs, bool allow_excused) {
    TyAnswer result = TY_YES;
    if (exist->as.exist.any_object && !ty_is_class(c->cx, t, c->in)) return TY_NO;
    if (exist->as.exist.superclass) {
        TyAnswer a = derives(c, t, exist->as.exist.superclass);
        if (a == TY_NO) return TY_NO;
        if (a != TY_YES) result = a;
    }
    for (uint32_t i = 0; i < exist->as.exist.proto_count; i++) {
        const Conf *conf = NULL;
        const Dcl *proto = exist->as.exist.protos[i];
        TyAnswer a = ty_conforms(c->cx, t, proto, c->in, &conf);
        if (a != TY_YES && allow_excused && excused_marker(c, t, proto, &conf)) a = TY_YES;
        if (a == TY_NO) return TY_NO;
        if (a != TY_YES) result = a;
        if (confs) confs[i] = conf;
    }
    if (result != TY_YES) return result;
    return meets_requirements(c, t, exist);
}

static bool is_any_object(const Ty *exist) {
    return exist->as.exist.any_object && !exist->as.exist.proto_count && !exist->as.exist.superclass;
}

static bool is_plain_any(const Ty *exist) {
    return !exist->as.exist.any_object && !exist->as.exist.proto_count && !exist->as.exist.superclass;
}

/* `any ~Copyable` is no Any: what is inside may lack what the other one takes for granted. */
static bool lacks_marker(const Ty *from, const Ty *to) { return from->as.exist.inverses & ~to->as.exist.inverses; }

/* Erasure to an existential metatype constrains its instance. Erasure of a metatype to Any constrains the metatype.
 * Decide here so a function conversion also checks what it will erase, in both parameter and result positions. */
static Rule erase_rule(const Conv *c, const Ty *from, const Ty *to, Rule rule) {
    const uint32_t loose = to->as.exist.inverses;
    if (!(loose & TY_NOT_COPYABLE) && ty_conforms(c->cx, from, dcl_known(c->cx, DCL_K_COPYABLE), c->in, NULL) == TY_NO)
        return R_NOT_COPYABLE;
    if (!(loose & TY_NOT_ESCAPABLE) && ty_conforms(c->cx, from, dcl_known(c->cx, DCL_K_ESCAPABLE), c->in, NULL) == TY_NO)
        return R_NOT_ESCAPABLE;
    return rule_for(satisfies(c, from, to, NULL, true), rule);
}

/* Explicit `as`: a value type bridged to an Objective-C class (or NSError for Error) can erase through that class. */
static Rule bridge_to_existential(const Conv *c, const Ty *from, const Ty *to) {
    bool unknown = false;
    if (!c->is_explicit || ty_is_class(c->cx, from, c->in)) return R_NONE;
    const Ty *cls = bridged_class(c, from, &unknown);
    if (!cls && !unknown && is_error(c, from)) cls = ns_error(c);
    if (cls) return fits(erase_rule(c, cls, to, R_ERASE)) ? R_BRIDGE_TO_OBJC : R_NONE;
    return unknown ? R_UNKNOWN : R_NONE;
}

/* Everything can be put into an object with `as`; what is none already needs it. */
static Rule to_any_object(const Conv *c, const Ty *from, const Ty *to) {
    bool is_meta = from->kind == TY_METATYPE || from->kind == TY_EXIST_META, is_exist = from->kind == TY_EXIST;
    const Ty *t = is_meta ? from->as.inner : from;
    if (is_exist || from->kind == TY_EXIST_META) t = ty_opened(c->cx, QUESTION_ID, t);
    if (!ty_is_class(c->cx, t, c->in)) return c->is_explicit ? R_BRIDGE_TO_OBJC : R_NONE;
    if (is_meta) return R_META_TO_OBJECT;
    return is_exist ? R_EXIST_TO_EXIST : rule_for(satisfies(c, from, to, NULL, true), R_ERASE);
}

static Rule to_existential(const Conv *c, const Ty *from, const Ty *to) {
    if (is_any_object(to)) return to_any_object(c, from, to);
    if (from->kind != TY_EXIST) {
        Rule r = erase_rule(c, from, to, R_ERASE);
        return r == R_NONE ? bridge_to_existential(c, from, to) : r;
    }
    if (lacks_marker(from, to)) return R_NONE;
    if (is_plain_any(to)) return R_EXIST_TO_EXIST;
    return rule_for(satisfies(c, ty_opened(c->cx, QUESTION_ID, from), to, NULL, true), R_EXIST_TO_EXIST);
}

static Rule to_existential_meta(const Conv *c, const Ty *from, const Ty *to) {
    if (to->as.inner->kind != TY_EXIST) return rule_for(TY_CANNOT_TELL, R_NONE);         /* `any P.Type.Type` */
    if (from->kind == TY_METATYPE) return erase_rule(c, from->as.inner, to->as.inner, R_ERASE_META);
    if (from->kind != TY_EXIST_META) return R_NONE;
    if (from->as.inner->kind != TY_EXIST) {
        /* A nested existential metatype (`any P.Type.Type`) boxes into plain `Any.Type`. */
        if (from->as.inner->kind == TY_EXIST_META && is_plain_any(to->as.inner)) return R_EXIST_TO_EXIST;
        return rule_for(TY_CANNOT_TELL, R_NONE);
    }
    if (lacks_marker(from->as.inner, to->as.inner)) return R_NONE;
    if (is_plain_any(to->as.inner)) return R_EXIST_TO_EXIST;
    return rule_for(satisfies(c, ty_opened(c->cx, QUESTION_ID, from->as.inner), to->as.inner, NULL, true), R_EXIST_TO_EXIST);
}

/* ---- Optional ---- */

static uint32_t optional_depth(const Conv *c, const Ty *t, const Ty **base) {
    uint32_t depth = 0;
    for (const Ty *in = ty_wrapped(c->cx, t); in; in = ty_wrapped(c->cx, t)) {
        t = in;
        depth++;
    }
    *base = t;
    return depth;
}

/* The deepest mapping that works: `j` levels of `from` are taken off, then the rest must fit the innermost type. */
static Rule to_optional(const Conv *c, const Ty *from, const Ty *to) {
    const Ty *base, *unused;
    uint32_t to_depth = optional_depth(c, to, &base);
    for (const Ty *t = ty_wrapped(c->cx, to); t; t = ty_wrapped(c->cx, t)) {
        if (t == from) return R_WRAP;
    }
    uint32_t from_depth = optional_depth(c, from, &unused);
    uint32_t most = from_depth < to_depth ? from_depth : to_depth;
    for (uint32_t j = most + 1; j-- > 0;) {
        const Ty *t = from;
        for (uint32_t i = 0; i < j; i++) t = ty_wrapped(c->cx, t);
        Rule r = rule_of(c, t, base);
        if (r != R_NONE && !fits(r)) return r;
        if (r != R_NONE) return j ? R_MAP : R_WRAP;
    }
    return R_NONE;
}

/* ---- Tuples ---- */

static Rule to_tuple(const Conv *c, const Ty *from, const Ty *to) {
    if (from->kind != TY_TUPLE || from->as.tuple.count != to->as.tuple.count) return R_NONE;
    const uint32_t *order = ty_tuple_order(c->cx, from, to);
    if (!order && c->in_function) {
        for (uint32_t i = 0; i < to->as.tuple.count; i++) {
            Rule r = rule_of(c, from->as.tuple.elems[i].type, to->as.tuple.elems[i].type);
            if (!fits(r)) return r;
        }
        return R_TUPLE;
    }
    for (uint32_t i = 0; order && i < to->as.tuple.count; i++) {
        if (c->in_function && order[i] != i) return R_NONE;
        Rule r = rule_of(c, from->as.tuple.elems[order[i]].type, to->as.tuple.elems[i].type);
        if (!fits(r)) return r;
    }
    return order ? R_TUPLE : R_NONE;
}

/* ---- Functions ---- */

static bool effects_fit(const Conv *c, const TyFunc *from, const TyFunc *to) {
    if (from->async && !to->async) return false;
    if (!from->escaping && from->rep != TY_REP_C && from->rep != TY_REP_THIN && to->escaping) return false;
    if (!from->thrown || from->thrown == to->thrown || ty_is_never(c->cx, from->thrown)) return true;
    return to->thrown && to->thrown->kind == TY_EXIST && fits(rule_of(c, from->thrown, to->thrown));
}

/* A function of several values also serves as one of a single tuple of them: `pairs.map { k, v in ... }`. One of none
 * serves for `()`. */
static bool takes_apart(const TyFunc *a, const TyFunc *b) {
    if (b->param_count != 1 || a->param_count == 1 || b->params[0].type->kind != TY_TUPLE) return false;
    if (b->params[0].own == TY_OWN_INOUT || b->params[0].variadic || b->params[0].isolated) return false;
    return b->params[0].type->as.tuple.count == a->param_count;
}

static Rule params_fit(const Conv *plain, const TyFunc *a, const TyFunc *b) {
    bool apart = takes_apart(a, b);
    if (!apart && a->param_count != b->param_count) return R_NONE;
    for (uint32_t i = 0; i < a->param_count; i++) {
        const TyParam *p = &a->params[i], *q = &b->params[apart ? 0 : i];
        const Ty *given = apart ? q->type->as.tuple.elems[i].type : q->type;
        if (p->variadic != q->variadic || p->isolated != q->isolated) return R_NONE;
        if ((p->own == TY_OWN_INOUT) != (q->own == TY_OWN_INOUT)) return R_NONE;
        if (p->own == TY_OWN_INOUT && p->type != given) return R_NONE;
        Rule r = rule_of(plain, given, p->type);
        if (!fits(r)) return r;
    }
    return R_FUNC;
}

/* Isolation and representation may change in every way that the checker lets through; the node says from what to what. */
static Rule to_function(const Conv *c, const Ty *from, const Ty *to) {
    if (from->kind != TY_FUNC) return R_NONE;
    const TyFunc *a = &from->as.func, *b = &to->as.func;
    Conv plain = {.cx = c->cx, .in = c->in, .in_function = true};
    if (!effects_fit(&plain, a, b)) return R_NONE;
    Rule params = params_fit(&plain, a, b);
    if (!fits(params)) return params;
    Rule r = rule_of(&plain, a->result, b->result);
    return fits(r) ? R_FUNC : r;
}

/* ---- Pointers ---- */

typedef struct Pointer {
    bool is_pointer, is_mutable, is_raw, is_autoreleasing;
    const Ty *pointee;
} Pointer;

static Pointer pointer_of(const Conv *c, const Ty *t) {
    Pointer p = {0};
    if (t->kind != TY_NOMINAL) return p;
    p.pointee = only_arg(t);
    if (is_known(c, t, DCL_K_UNSAFE_POINTER)) p.is_pointer = true;
    else if (is_known(c, t, DCL_K_UNSAFE_MUTABLE_POINTER)) p.is_pointer = p.is_mutable = true;
    else if (is_known(c, t, DCL_K_UNSAFE_RAW_POINTER)) p.is_pointer = p.is_raw = true;
    else if (is_known(c, t, DCL_K_UNSAFE_MUTABLE_RAW_POINTER)) p.is_pointer = p.is_raw = p.is_mutable = true;
    else if (is_known(c, t, DCL_K_AUTORELEASING_POINTER)) p.is_pointer = p.is_mutable = p.is_autoreleasing = true;
    return p;
}

static bool is_byte(const Conv *c, const Ty *t) {
    return t && (is_known(c, t, DCL_K_INT8) || is_known(c, t, DCL_K_UINT8));
}

/* What C makes no difference between: integers of one width with and without a sign, and a Bool where one byte is wanted. */
static bool counterpart(const Conv *c, const Ty *from, const Ty *to) {
    static const DclKnown pairs[][2] = {{DCL_K_INT, DCL_K_UINT}, {DCL_K_INT8, DCL_K_UINT8}, {DCL_K_INT16, DCL_K_UINT16},
                                        {DCL_K_INT32, DCL_K_UINT32}, {DCL_K_INT64, DCL_K_UINT64}};
    if (!from || !to) return false;
    if (is_known(c, from, DCL_K_BOOL)) return is_byte(c, to);
    for (size_t i = 0; i < sizeof pairs / sizeof *pairs; i++) {
        if ((is_known(c, from, pairs[i][0]) && is_known(c, to, pairs[i][1])) ||
            (is_known(c, from, pairs[i][1]) && is_known(c, to, pairs[i][0]))) return true;
    }
    return false;
}

static bool points_to(const Conv *c, const Ty *from, const Ty *to) { return from == to || (c->to_c && counterpart(c, from, to)); }

static Rule to_pointer(const Conv *c, const Ty *from, Pointer to) {
    if (to.is_autoreleasing) return R_NONE;
    if (!to.is_mutable && is_known(c, from, DCL_K_ARRAY)) {
        return to.is_raw || points_to(c, only_arg(from), to.pointee) ? R_ARRAY_TO_PTR : R_NONE;
    }
    if (!to.is_mutable && is_known(c, from, DCL_K_STRING)) {
        return to.is_raw || is_byte(c, to.pointee) ? R_STRING_TO_PTR : R_NONE;
    }
    Pointer p = pointer_of(c, from);
    if (!p.is_pointer || p.is_autoreleasing || (to.is_mutable && !p.is_mutable)) return R_NONE;
    if (to.is_raw) return R_PTR_TO_PTR;
    if (p.is_raw) return c->to_c && is_byte(c, to.pointee) ? R_PTR_TO_PTR : R_NONE;
    return points_to(c, p.pointee, to.pointee) ? R_PTR_TO_PTR : R_NONE;
}

/* `&x` for a pointer parameter. An Array gives its elements, unless the pointer is to the Array itself. */
static Rule inout_to_pointer(const Conv *c, const Ty *place, Pointer to) {
    if (!to.is_pointer) return R_NONE;
    if (!to.is_raw && to.pointee == place) return R_INOUT_TO_PTR;
    if (to.is_autoreleasing) return R_NONE;
    if (is_known(c, place, DCL_K_ARRAY)) return to.is_raw || points_to(c, only_arg(place), to.pointee) ? R_ARRAY_TO_PTR : R_NONE;
    return to.is_raw || points_to(c, place, to.pointee) ? R_INOUT_TO_PTR : R_NONE;
}

/* ---- Bridging, only for `as` ---- */

/* The Objective-C class that a type says it is bridged to. NULL: none, or not known (*unknown). */
static const Ty *bridged_class(const Conv *c, const Ty *t, bool *unknown) {
    const Dcl *proto = dcl_known(c->cx, DCL_K_OBJC_BRIDGEABLE);
    const Conf *conf = NULL;
    if (!proto) return NULL;
    TyAnswer a = ty_conforms(c->cx, t, proto, c->in, &conf);
    if (a != TY_YES) {
        *unknown = a == TY_CANNOT_TELL;
        return NULL;
    }
    const DclReq *reqs;
    uint32_t count;
    *unknown = true;
    if (!dcl_requirements(c->cx, proto, &reqs, &count)) return NULL;
    for (uint32_t i = 0; i < count; i++) {
        if (reqs[i].kind != DCL_REQ_ASSOC_TYPE) continue;
        const Ty *cls = ty_witness_type(c->cx, conf, reqs[i].decl, c->in);
        *unknown = !ty_known(cls);
        return *unknown ? NULL : cls;
    }
    return NULL;
}

static bool is_error(const Conv *c, const Ty *t) {
    const Dcl *error = dcl_known(c->cx, DCL_K_ERROR);
    const Conf *conf;
    return error && ty_conforms(c->cx, t, error, c->in, &conf) == TY_YES;
}

static const Ty *ns_error(const Conv *c) {
    const Dcl *d = dcl_known(c->cx, DCL_K_NSERROR);
    return d ? ty_nominal(c->cx, d, NULL, 0) : NULL;
}

/* `next` where the classes in between fit, else why they do not. */
static Rule then(Rule classes, Rule next) { return fits(classes) ? next : classes; }

static Rule bridging(const Conv *c, const Ty *from, const Ty *to) {
    bool unknown = false;
    bool from_class = ty_is_class(c->cx, from, c->in), to_class = ty_is_class(c->cx, to, c->in);
    if (from_class == to_class) return R_NONE;
    if (to_class) {
        const Ty *cls = bridged_class(c, from, &unknown);
        if (cls) return then(class_to_class(c, cls, to), R_BRIDGE_TO_OBJC);
        if (unknown) return R_UNKNOWN;
        const Ty *error = is_error(c, from) ? ns_error(c) : NULL;
        return error ? then(class_to_class(c, error, to), R_BRIDGE_TO_OBJC) : R_NONE;
    }
    const Ty *cls = bridged_class(c, to, &unknown);
    if (cls) return then(class_to_class(c, from, cls), R_BRIDGE_FROM_OBJC);
    return unknown ? R_UNKNOWN : R_NONE;
}

/* ---- Nominal types ---- */

static bool is_collection(const Conv *c, const Ty *t) {
    return is_known(c, t, DCL_K_ARRAY) || is_known(c, t, DCL_K_DICTIONARY) || is_known(c, t, DCL_K_SET);
}

static Rule same_collection(const Conv *c, const Ty *from, const Ty *to) {
    for (uint32_t i = 0; i < to->as.nominal.arg_count; i++) {
        Rule r = rule_of(c, from->as.nominal.args[i], to->as.nominal.args[i]);
        if (!fits(r)) return r;
    }
    return R_COLLECTION;
}

/* The class that every value of `exist` belongs to: it is written, or a protocol asks for it. NULL: none. */
static const Ty *class_of_existential(const Conv *c, const Ty *exist) {
    if (exist->as.exist.superclass) return exist->as.exist.superclass;
    for (uint32_t i = 0; i < exist->as.exist.proto_count; i++) {
        const GenSig *sig = NULL;
        if (!dcl_sig(c->cx, exist->as.exist.protos[i], &sig) || !sig) continue;
        const Ty *bound = ty_superclass(c->cx, ty_param(c->cx, 0, 0, false), sig);
        if (bound && ty_known(bound) && !ty_is_dependent(bound)) return bound;
    }
    return NULL;
}

static bool is_objc_protocol_class(const Dcl *d) {
    return d && d->parent && d->parent->kind == DCL_MODULE &&
           sv_eq_cstr(d->parent->name, "ObjectiveC") && sv_eq_cstr(d->name, "Protocol");
}

static bool is_objc_protocol_meta(OneCx *cx, const Ty *meta) {
    if (!ty_is(meta, TY_METATYPE) || !ty_is(meta->as.inner, TY_EXIST)) return false;
    const Ty *t = meta->as.inner;
    if (t->as.exist.proto_count != 1 || t->as.exist.superclass) return false;
    const Dcl *p = t->as.exist.protos[0];
    return (p->flags & DCL_F_OBJC) || dcl_foreign(cx, p) != NULL;
}

static Rule to_nominal(const Conv *c, const Ty *from, const Ty *to) {
    if (from->kind == TY_NOMINAL && from->as.nominal.decl == to->as.nominal.decl && is_collection(c, to)) {
        return same_collection(c, from, to);
    }
    if (is_objc_protocol_class(to->as.nominal.decl) && is_objc_protocol_meta(c->cx, from)) {
        return R_META_TO_OBJECT;
    }
    if (is_known(c, to, DCL_K_ANY_HASHABLE)) {
        const Dcl *hashable = dcl_known(c->cx, DCL_K_HASHABLE);
        const Conf *conf;
        return hashable ? rule_for(ty_conforms(c->cx, from, hashable, c->in, &conf), R_HASHABLE) : R_UNKNOWN;
    }
    if ((is_known(c, to, DCL_K_DOUBLE) && is_known(c, from, DCL_K_CGFLOAT)) ||
        (is_known(c, to, DCL_K_CGFLOAT) && is_known(c, from, DCL_K_DOUBLE))) {
        return R_DOUBLE_CGFLOAT;
    }
    Pointer pointer = pointer_of(c, to);
    if (pointer.is_pointer) return to_pointer(c, from, pointer);
    if (ty_is_class(c->cx, to, c->in)) {
        if (from->kind == TY_EXIST) {
            const Ty *bound = class_of_existential(c, from);
            if (bound) return rule_for(derives(c, bound, to), R_OPEN_UPCAST);
        } else if (ty_is_class(c->cx, from, c->in)) return class_to_class(c, from, to);
    }
    return c->is_explicit ? bridging(c, from, to) : R_NONE;
}

static Rule to_dependent(const Conv *c, const Ty *from, const Ty *to) {
    /* A final class cannot be subclassed, so its dynamic Self is identical to the class itself. */
    if (to->kind == TY_SELF && from == to->as.inner && ty_decl(from) && (ty_decl(from)->flags & DCL_F_FINAL))
        return R_SAME;
    if (ty_is_class(c->cx, to, c->in)) {
        if (from->kind == TY_EXIST) {
            const Ty *bound = class_of_existential(c, from);
            if (bound) return rule_for(derives(c, bound, to), R_OPEN_UPCAST);
        } else if (ty_is_class(c->cx, from, c->in)) {
            return class_to_class(c, from, to);
        }
    }
    return c->is_explicit ? bridging(c, from, to) : R_NONE;
}

static Rule rule_of(const Conv *c, const Ty *from, const Ty *to) {
    if (from == to) return ty_known(from) ? R_SAME : R_UNKNOWN;
    if (!ty_known(from) || !ty_known(to)) return R_UNKNOWN;
    from = ty_reduce(c->cx, from, c->in);
    to = ty_reduce(c->cx, to, c->in);
    if (!ty_known(from) || !ty_known(to)) return R_UNKNOWN;
    if (from == to) return R_SAME;
    if ((from->flags | to->flags) & TY_HAS_OPAQUE) {
        if (is_behind(c, to, from)) return R_TO_OPAQUE;
        if (is_behind(c, from, to)) return R_FROM_OPAQUE;
    }
    if (to->kind == TY_REF) {
        Rule r = rule_of(c, from, to->as.ref.type);
        return fits(r) ? R_TO_REF : r;
    }
    if (from->kind == TY_REF) return from->as.ref.type == to ? R_FROM_REF : R_NONE;
    if (ty_wrapped(c->cx, to)) return to_optional(c, from, to);
    switch (to->kind) {
        case TY_EXIST: return to_existential(c, from, to);
        case TY_EXIST_META: return to_existential_meta(c, from, to);
        case TY_METATYPE:
            if (from->kind != TY_METATYPE) return R_NONE;
            if (!ty_is_class(c->cx, from->as.inner, c->in)) return R_NONE;
            return rule_for(derives(c, from->as.inner, to->as.inner), R_UPCAST_META);
        case TY_TUPLE: return to_tuple(c, from, to);
        case TY_FUNC: return to_function(c, from, to);
        case TY_NOMINAL: return to_nominal(c, from, to);
        case TY_PARAM:
        case TY_ASSOC:
        case TY_OPENED:
        case TY_OPAQUE:
        case TY_SELF: return to_dependent(c, from, to);
        default: return R_NONE;
    }
}

/* ---- Nodes ---- */

static TtExpr *build(const Conv *c, TtExpr *e, const Ty *to);

static TtExpr *node(const Conv *c, TtConvKind how, TtExpr *e, const Ty *to) {
    TtExpr *n = tt_expr(c->cx, TT_E_CONVERT, to, e->loc);
    n->as.convert.how = how;
    n->as.convert.expr = e;
    return n;
}

static TtExpr *placeholder(const Conv *c, uint32_t hole, const Ty *ty, SrcLoc loc) {
    TtExpr *p = tt_expr(c->cx, TT_E_PLACEHOLDER, ty, loc);
    p->as.hole = hole;
    return p;
}

/* The conversion of one element, applied to a placeholder. */
static TtExpr *element(const Conv *c, const Ty *from, const Ty *to, uint32_t *hole, SrcLoc loc) {
    *hole = tt_new_hole(c->cx);
    return build(c, placeholder(c, *hole, from, loc), to);
}

static TtExpr *build_erase(const Conv *c, TtConvKind how, TtExpr *e, const Ty *t, const Ty *exist, const Ty *to) {
    TtExpr *n = node(c, how, e, to);
    uint32_t count = exist->as.exist.proto_count;
    const Conf **confs = count ? ONE_NEW_N(c->cx->arena, const Conf *, count) : NULL;
    if (satisfies(c, t, exist, confs, true) != TY_YES) return NULL;
    n->as.convert.confs = confs;
    n->as.convert.conf_count = count;
    return n;
}

/* Open an existential and re-erase it when an excused marker (e.g. Sendable in Swift 5 mode) supplies a conformance. */
static TtExpr *build_exist_to_exist(const Conv *c, TtExpr *e, const Ty *rf, const Ty *rt, const Ty *to) {
    const bool is_meta = rt->kind == TY_EXIST_META;
    const Ty *from_exist = is_meta ? rf->as.inner : rf;
    const Ty *to_exist = is_meta ? rt->as.inner : rt;
    if (is_plain_any(to_exist) ||
        satisfies(c, ty_opened(c->cx, QUESTION_ID, from_exist), to_exist, NULL, false) == TY_YES) {
        return node(c, TT_C_EXIST_TO_EXIST, e, to);
    }
    uint32_t hole = tt_new_hole(c->cx);
    const Ty *opened = ty_opened(c->cx, hole, from_exist);
    const Ty *inner_ty = is_meta ? ty_metatype(c->cx, opened) : opened;
    TtExpr *n = tt_expr(c->cx, TT_E_OPEN, to, e->loc);
    n->as.open.value = e;
    n->as.open.hole = n->as.open.opened_id = hole;
    n->as.open.body = build_erase(c, is_meta ? TT_C_ERASE_META : TT_C_ERASE,
                                  placeholder(c, hole, inner_ty, e->loc), opened, to_exist, to);
    return n->as.open.body ? n : NULL;
}

static TtExpr *build_hashable(const Conv *c, TtExpr *e, const Ty *to) {
    const Conf **conf = ONE_NEW(c->cx->arena, const Conf *);
    if (ty_conforms(c->cx, ty_reduce(c->cx, e->ty, c->in), dcl_known(c->cx, DCL_K_HASHABLE), c->in, conf) != TY_YES) return NULL;
    TtExpr *n = node(c, TT_C_HASHABLE, e, to);
    n->as.convert.confs = conf;
    n->as.convert.conf_count = 1;
    return n;
}

static TtExpr *build_tuple(const Conv *c, TtExpr *e, const Ty *to) {
    const Ty *from = ty_reduce(c->cx, e->ty, c->in), *rt = ty_reduce(c->cx, to, c->in);
    uint32_t count = rt->as.tuple.count;
    TtExpr *n = node(c, TT_C_TUPLE, e, to);
    TtExpr **elems = ONE_NEW_N(c->cx->arena, TtExpr *, count);
    n->as.convert.hole = tt_new_hole(c->cx);
    const uint32_t *order = ty_tuple_order(c->cx, from, rt);
    if (!order) return NULL;
    for (uint32_t i = 0; i < count; i++) {
        TtExpr *part = tt_expr(c->cx, TT_E_ELEM, from->as.tuple.elems[order[i]].type, e->loc);
        part->as.elem.base = placeholder(c, n->as.convert.hole, from, e->loc);
        part->as.elem.index = order[i];
        elems[i] = build(c, part, rt->as.tuple.elems[i].type);
        if (!elems[i]) return NULL;
    }
    n->as.convert.elems = elems;
    n->as.convert.elem_count = count;
    return n;
}

static TtExpr *build_collection(const Conv *c, TtExpr *e, const Ty *to) {
    const Ty *rf = ty_reduce(c->cx, e->ty, c->in), *rt = ty_reduce(c->cx, to, c->in);
    TtExpr *n = node(c, TT_C_COLLECTION, e, to);
    const Ty *const *from = rf->as.nominal.args, *const *want = rt->as.nominal.args;
    n->as.convert.inner = element(c, from[0], want[0], &n->as.convert.hole, e->loc);
    if (!n->as.convert.inner) return NULL;
    if (rt->as.nominal.arg_count < 2) return n;
    n->as.convert.inner2 = element(c, from[1], want[1], &n->as.convert.hole2, e->loc);
    return n->as.convert.inner2 ? n : NULL;
}

static TtExpr *build_map(const Conv *c, TtExpr *e, const Ty *to) {
    const Ty *rf = ty_reduce(c->cx, e->ty, c->in), *rt = ty_reduce(c->cx, to, c->in);
    TtExpr *n = node(c, TT_C_MAP_OPTIONAL, e, to);
    n->as.convert.inner = element(c, ty_wrapped(c->cx, rf), ty_wrapped(c->cx, rt), &n->as.convert.hole, e->loc);
    return n->as.convert.inner ? n : NULL;
}

/* `any C & P` to C: the class reference is inside the existential. */
static TtExpr *build_open_upcast(const Conv *c, TtExpr *e, const Ty *to) {
    TtExpr *n = tt_expr(c->cx, TT_E_OPEN, to, e->loc);
    uint32_t hole = tt_new_hole(c->cx);
    n->as.open.value = e;
    n->as.open.hole = n->as.open.opened_id = hole;
    n->as.open.body = node(c, TT_C_UPCAST, placeholder(c, hole, ty_opened(c->cx, hole, e->ty), e->loc), to);
    return n;
}

/* To the class that the type names, NSError for an error, then up to the wanted one or erased to an existential. */
static TtExpr *build_bridge_to(const Conv *c, TtExpr *e, const Ty *to) {
    const Ty *rf = ty_reduce(c->cx, e->ty, c->in), *rt = ty_reduce(c->cx, to, c->in);
    bool unknown = false;
    if (rt->kind == TY_EXIST && is_any_object(rt)) return node(c, TT_C_BRIDGE_TO_OBJC, e, to);
    const Ty *cls = bridged_class(c, rf, &unknown);
    if (!cls && !unknown && is_error(c, rf)) cls = ns_error(c);
    return cls ? build(c, node(c, TT_C_BRIDGE_TO_OBJC, e, cls), to) : NULL;
}

/* An object of a subclass or Core Foundation is first one of the class that the type names. */
static TtExpr *build_bridge_from(const Conv *c, TtExpr *e, const Ty *to) {
    const Ty *rf = ty_reduce(c->cx, e->ty, c->in), *rt = ty_reduce(c->cx, to, c->in);
    bool unknown = false;
    const Ty *cls = bridged_class(c, rt, &unknown);
    TtExpr *object = cls && cls != rf ? build(c, e, cls) : e;
    return object ? node(c, TT_C_BRIDGE_FROM_OBJC, object, to) : NULL;
}

static TtExpr *bad_erasure(const Conv *c, const TtExpr *e, const Ty *to, Rule why) {
    const Dcl *scope = c->body ? c->body->scope : NULL;
    const char *marker = why == R_NOT_COPYABLE ? "Copyable" : "Escapable";
    const Ty *from = ty_is(to, TY_EXIST_META) && ty_is(e->ty, TY_METATYPE) ? e->ty->as.inner : e->ty;
    const char *name = ty_say(c->cx, from, scope);
    if (ty_is(to, TY_FUNC))
        one_refuse(c->cx, ONE_TREE, ONE_WHY_SOURCE, ONE_CAP_OWNERSHIP, e->loc,
                   "cannot convert value of type '%s' to specified type '%s'", name, ty_say(c->cx, to, scope));
    else if (c->body && c->body->given.is_argument)
        one_refuse(c->cx, ONE_TREE, ONE_WHY_SOURCE, ONE_CAP_OWNERSHIP, e->loc,
                   "argument type '%s' does not conform to expected type '%s'", name, marker);
    else if (scope && scope->kind == DCL_PARAM)
        one_refuse(c->cx, ONE_TREE, ONE_WHY_SOURCE, ONE_CAP_OWNERSHIP, e->loc,
                   "default argument value of type '%s' does not conform to '%s'", name, marker);
    else
        one_refuse(c->cx, ONE_TREE, ONE_WHY_SOURCE, ONE_CAP_OWNERSHIP, e->loc,
                   "value of type '%s' does not conform to specified type '%s'", name, marker);
    return NULL;
}

static TtExpr *build(const Conv *c, TtExpr *e, const Ty *to) {
    const Rule rule = rule_of(c, e->ty, to);
    const Ty *rf = ty_reduce(c->cx, e->ty, c->in), *rt = ty_reduce(c->cx, to, c->in);
    switch (rule) {
        case R_NONE:
        case R_UNKNOWN: return NULL;
        case R_NOT_COPYABLE: case R_NOT_ESCAPABLE: return bad_erasure(c, e, to, rule);
        case R_SAME: return e;
        case R_TO_OPAQUE: return node(c, TT_C_TO_OPAQUE, e, to);
        case R_FROM_OPAQUE: return node(c, TT_C_FROM_OPAQUE, e, to);
        case R_WRAP: {
            TtExpr *inner = build(c, e, ty_wrapped(c->cx, rt));
            return inner ? node(c, TT_C_WRAP, inner, to) : NULL;
        }
        case R_MAP: return build_map(c, e, to);
        case R_HASHABLE: return build_hashable(c, e, to);
        case R_ERASE: return build_erase(c, TT_C_ERASE, e, rf, rt, to);
        case R_ERASE_META: return build_erase(c, TT_C_ERASE_META, e, rf->as.inner, rt->as.inner, to);
        case R_EXIST_TO_EXIST: return build_exist_to_exist(c, e, rf, rt, to);
        case R_META_TO_OBJECT: return node(c, TT_C_META_TO_OBJECT, e, to);
        case R_UPCAST: return node(c, TT_C_UPCAST, e, to);
        case R_CF: return node(c, TT_C_CF, e, to);
        case R_UPCAST_META: return node(c, TT_C_UPCAST_META, e, to);
        case R_OPEN_UPCAST: return build_open_upcast(c, e, to);
        case R_TUPLE: return build_tuple(c, e, to);
        case R_FUNC: return node(c, TT_C_FUNC, e, to);
        case R_COLLECTION: return build_collection(c, e, to);
        case R_DOUBLE_CGFLOAT: return node(c, TT_C_DOUBLE_CGFLOAT, e, to);
        case R_ARRAY_TO_PTR: return node(c, TT_C_ARRAY_TO_PTR, e, to);
        case R_STRING_TO_PTR: return node(c, TT_C_STRING_TO_PTR, e, to);
        case R_PTR_TO_PTR: return node(c, TT_C_PTR_TO_PTR, e, to);
        case R_INOUT_TO_PTR: return node(c, TT_C_INOUT_TO_PTR, e, to);
        case R_BRIDGE_TO_OBJC: return build_bridge_to(c, e, to);
        case R_BRIDGE_FROM_OBJC: return build_bridge_from(c, e, to);
        case R_TO_REF: {
            TtExpr *value = build(c, e, ty_reduce(c->cx, to, c->in)->as.ref.type);
            return value ? node(c, TT_C_LVALUE_REF, value, to) : NULL;
        }
        case R_FROM_REF: return node(c, TT_C_LVALUE_REF, e, to);
    }
    return NULL;
}

/* `&x`: the pointer, then as many Optionals around it as the parameter has. */
static TtExpr *build_inout(const Conv *c, TtExpr *e, const Ty *to) {
    const Ty *base;
    optional_depth(c, ty_reduce(c->cx, to, c->in), &base);
    const Ty *place = ty_reduce(c->cx, e->ty, c->in);
    Rule r = inout_to_pointer(c, place, pointer_of(c, base));
    if (r == R_NONE) {
        /* An IUO place (`T!`) passed to `Unsafe[Mutable]Pointer<T>[?]` unwraps in place, trapping if nil. */
        const Ty *inner = ty_wrapped(c->cx, e->ty);
        if (inner && e->as.unary && e->as.unary->lvalue && ty_wrapped(c->cx, e->as.unary->ty) == inner) {
            r = inout_to_pointer(c, ty_reduce(c->cx, inner, c->in), pointer_of(c, base));
            if (r != R_NONE) {
                TtExpr *forced = tt_expr(c->cx, TT_E_FORCE, inner, e->as.unary->loc);
                forced->lvalue = true;
                forced->as.unary = e->as.unary;
                TtExpr *in = tt_expr(c->cx, TT_E_INOUT, inner, e->loc);
                in->as.unary = forced;
                e = in;
            }
        }
    }
    if (r == R_NONE) return NULL;
    TtExpr *p = node(c, r == R_ARRAY_TO_PTR ? TT_C_ARRAY_TO_PTR : TT_C_INOUT_TO_PTR, e, base);
    return build(c, p, to);
}

/* ---- Refusing ---- */

static OneCap capability(const Ty *from, const Ty *to) {
    TyKind a = from->kind, b = to->kind;
    if (a == TY_FUNC || b == TY_FUNC) return ONE_CAP_CLOSURES;
    if (a == TY_PACK || b == TY_PACK || a == TY_PACK_EXPANSION || b == TY_PACK_EXPANSION) return ONE_CAP_PACKS;
    if (a == TY_OPAQUE || b == TY_OPAQUE) return ONE_CAP_OPAQUE;
    if (a == TY_EXIST || b == TY_EXIST || a == TY_EXIST_META || b == TY_EXIST_META) return ONE_CAP_EXISTENTIALS;
    if (a == TY_TUPLE && b == TY_TUPLE) return ONE_CAP_TUPLES;
    return ONE_CAP_BASE;
}

/* What a value and its place have to do with an opaque type. */
static const char *opaque_gap(OneCx *cx, const Ty *from, const Ty *to) {
    if (to->kind == TY_FUNC && from->kind == TY_FUNC) return one_printf(cx->arena, ": %s to %s", ty_str(cx, from), ty_str(cx, to));
    const Ty *veiled = to->kind == TY_OPAQUE ? to : from;
    if (veiled->kind != TY_OPAQUE) return "";
    const DclBehind *all;
    uint32_t count;
    if (!dcl_opaque_choices(cx, veiled->as.opaque.owner, veiled->as.opaque.index, &all, &count))
        return one_printf(cx->arena, ": only another file knows what is behind %s", ty_str(cx, veiled));
    if (!count) return one_printf(cx->arena, ": %s", tq_last_gap(cx));
    return one_printf(cx->arena, ": behind it is %s, not %s", ty_str(cx, all[0].type), ty_str(cx, veiled == to ? from : to));
}

static const char *kind_word(const Ty *t) {
    switch (t->kind) {
        case TY_UNKNOWN: return "an unknown type";
        case TY_NOMINAL: return "a named type";
        case TY_TUPLE: return "a tuple";
        case TY_FUNC: return "a function";
        case TY_METATYPE: return "a metatype";
        case TY_EXIST: return "an existential";
        case TY_EXIST_META: return "an existential metatype";
        case TY_PARAM: return "a generic parameter";
        case TY_ASSOC: return "an associated type";
        case TY_OPAQUE: return "an opaque type";
        case TY_OPENED: return "an opened type";
        case TY_SELF: return "dynamic Self";
        case TY_REF: return "a weak or unowned reference";
        default: return "another kind of type";
    }
}

/* Find the opening of the source pack in the element expression. A nested
 * expansion has a separate opening and cannot supply this one. */
static const Ty *open_element(const Ty *t, const Ty *pack) {
    if (!t || !(t->flags & TY_HAS_PACK_ELEMENT) || t->kind == TY_PACK_EXPANSION) return NULL;
    if (t->kind == TY_PACK_ELEMENT) return t->as.pack_element.pack == pack ? t : NULL;
    for (uint32_t i = 0, n = ty_child_count(t); i < n; ++i) {
        const Ty *part = open_element(ty_child(t, i), pack);
        if (part) return part;
    }
    return NULL;
}

static TtExpr *convert(OneCx *cx, TtExpr *e, const Ty *want, const GenSig *in, bool is_explicit, bool to_c, const TbFn *body) {
    if (!e) return NULL;
    if (e->ty == want && ty_known(want)) return e;
    /* A weak or unowned value is read first, then what was read is converted. */
    if (e->ty->kind == TY_REF && ty_known(want) && want->kind != TY_REF && want != e->ty->as.ref.type) {
        return convert(cx, convert(cx, e, e->ty->as.ref.type, in, false, false, body), want, in, is_explicit, to_c, body);
    }
    if (!ty_known(want) || !ty_known(e->ty)) {
        one_refuse(cx, ONE_TREE, ONE_WHY_UNKNOWN, ONE_CAP_BASE, e->loc, "the type of a value or of its place is not known");
        return NULL;
    }
    if (e->lvalue) {
        one_refuse(cx, ONE_TREE, ONE_WHY_BUG, ONE_CAP_BASE, e->loc, "a place is converted before it is loaded");
        return NULL;
    }
    /* Apply conversions such as optional injection inside the repeat. The
     * expanded argument remains one pack of the same shape. */
    if (e->kind == TT_E_PACK_EXPAND && ty_is(e->ty, TY_PACK_EXPANSION) && ty_is(want, TY_PACK_EXPANSION)) {
        const Ty *from = ty_first_pack(e->ty->as.inner), *to = ty_first_pack(want->as.inner);
        const Ty *opened = from ? open_element(e->as.unary->ty, from) : NULL;
        if (opened && to && ty_even_packs(in, from, to)) {
            const Ty *part = ty_pack_round(cx, want->as.inner, opened->as.pack_element.id, in);
            TtExpr *value = convert(cx, e->as.unary, part, in, is_explicit, to_c, body);
            if (!value) return NULL;
            TtExpr *result = tt_expr(cx, TT_E_PACK_EXPAND, want, e->loc);
            result->as.unary = value;
            return result;
        }
    }
    Conv c = {.cx = cx, .in = in, .body = body, .is_explicit = is_explicit, .to_c = to_c};
    uint32_t mark = one_mark(cx);
    TtExpr *made = e->kind == TT_E_INOUT ? build_inout(&c, e, want) : build(&c, e, want);
    if (!made && is_explicit && body && e->kind != TT_E_INOUT && one_clean_since(cx, mark)) {
        const Ty *inner = ty_wrapped(cx, e->ty);
        /* The declaration carries the implicit-unwrap flag even after a read of mutable storage. */
        const TtExpr *source = e->kind == TT_E_LOAD ? e->as.load.place : e;
        const Dcl *d = source->kind == TT_E_VAR || source->kind == TT_E_MEMBER ? source->as.ref.decl
                     : source->kind == TT_E_CALL || source->kind == TT_E_SUBSCRIPT ? source->as.call.callee.decl : NULL;
        if (inner && d && (d->flags & DCL_F_IUO))
            made = build(&c, node(&c, TT_C_IUO, e, inner), want);
    }
    if (!made) {
        if (!one_clean_since(cx, mark)) return NULL;
        one_refuse(cx, ONE_TREE, ONE_WHY_UNKNOWN, capability(e->ty, want), e->loc,
                   "no conversion is known from %s to %s%s", kind_word(e->ty), kind_word(want), opaque_gap(cx, e->ty, want));
        return NULL;
    }
    if (is_explicit && made->kind == TT_E_CONVERT) made->as.convert.is_explicit = true;
    return made;
}

TtExpr *tt_convert(OneCx *cx, TtExpr *e, const Ty *want, const GenSig *in, bool is_explicit) {
    return convert(cx, e, want, in, is_explicit, false, NULL);
}

bool tt_bridges_to(OneCx *cx, const Ty *from, const Ty *to, const GenSig *in) {
    if (!ty_is_class(cx, to, in) || ty_is_class(cx, from, in)) return false;
    const Conv c = {.cx = cx, .in = in};
    bool unknown = false;
    return bridged_class(&c, from, &unknown) == to || (ns_error(&c) == to && is_error(&c, from));
}

/* A function that lives only as long as the call it was passed to is put where it could be kept. A library body has no places, and
 * was checked where the library was built. */
static bool lets_escape(TbFn *f, const TtExpr *e, const Ty *want) {
    if (e->ty->kind != TY_FUNC || e->ty->as.func.escaping || e->ty->as.func.rep == TY_REP_C ||
        e->ty->as.func.rep == TY_REP_THIN || !e->loc.line || !ty_known(want)) return false;
    const TbGiven *g = &f->given;
    const AstExpr *whole = g->expr ? tb_core(g->expr) : NULL;
    if (whole && (whole->loc.line != e->loc.line || whole->loc.col != e->loc.col)) whole = NULL;
    if (whole && whole->kind == EXPR_CALL && e->kind != TT_E_CALL) whole = NULL;       /* the callee of `make()` starts at the same place */
    const Ty *generic = whole && g->param && (g->param->kind == TY_PARAM || g->param->kind == TY_ASSOC) ? g->param : NULL;
    const Ty *to = want;
    for (const Ty *in; (in = ty_wrapped(f->cx, to)) != NULL;) to = in;
    if (!generic && to->kind != TY_EXIST && (to->kind != TY_FUNC || !to->as.func.escaping)) return false;
    const Dcl *d = e->kind == TT_E_VAR && !e->as.ref.base && e->as.ref.decl->kind == DCL_PARAM ? e->as.ref.decl : NULL;
    if (!d || (!generic && to->kind == TY_EXIST)) {
        tb_refuse(f, SOURCE, CLOSURES, e->loc, "converting non-escaping value to '%s' may allow it to escape",
                  ty_say(f->cx, generic ? generic : to, generic ? g->to : f->scope));
    } else if (generic) {
        tb_refuse(f, SOURCE, CLOSURES, e->loc, "converting non-escaping parameter '%.*s' to generic parameter '%s' may allow it to escape",
                  (int)d->name.len, d->name.ptr, ty_say(f->cx, generic, g->to));
    } else {
        tb_refuse(f, SOURCE, CLOSURES, e->loc, "%s non-escaping parameter '%.*s' %s an '@escaping' closure",
                  !whole ? "using" : g->is_argument ? "passing" : "assigning", (int)d->name.len, d->name.ptr,
                  !whole ? "in a context expecting" : g->is_argument ? "to function expecting" : "to");
    }
    return true;
}

TtExpr *tb_convert(TbFn *f, TtExpr *e, const Ty *want, bool is_explicit) {
    if (e && lets_escape(f, e, want)) return NULL;
    TtExpr *made = convert(f->cx, e, want, f->body->sig, is_explicit, false, f);
    if (made && made != e) tb_note_type(f, want);
    return made;
}

TtExpr *tb_convert_for_c(TbFn *f, TtExpr *e, const Ty *want) {
    if (e && lets_escape(f, e, want)) return NULL;
    TtExpr *made = convert(f->cx, e, want, f->body->sig, false, true, f);
    if (made && made != e) tb_note_type(f, want);
    return made;
}

bool tb_converts(TbFn *f, const Ty *from, const Ty *to) {
    Conv c = {.cx = f->cx, .in = f->body->sig};
    return fits(rule_of(&c, from, to));
}

/* ---- Values in their places ---- */

/* A value of type T! stays Optional where that fits: in an Any, or in a T??. */
static TtExpr *force_iuo(TbFn *f, const AstExpr *ast, TtExpr *e, const Ty *want) {
    const Ty *wrapped = ty_wrapped(f->cx, e->ty);
    if (!wrapped || !ast || e->ty == want) return e;
    bool known = true;
    bool forced = f->tq->forces(f->tq->ctx, ast, &known);
    if (!known) {
        tb_refuse(f, UNKNOWN, OPTIONALS, e->loc, "it is not decided whether an implicitly unwrapped value is forced");
        return NULL;
    }
    if (!forced) return e;
    Conv c = {.cx = f->cx, .in = f->body->sig};
    const Rule as_it_is = rule_of(&c, e->ty, want);
    if (as_it_is == R_UNKNOWN) {
        tb_refuse(f, UNKNOWN, OPTIONALS, e->loc, "it is not known whether an implicitly unwrapped value fits as it is");
        return NULL;
    }
    if (e->kind != TT_E_OPT_SCOPE) return fits(as_it_is) ? e : node(&c, TT_C_IUO, e, wrapped);

    /* The chain short-circuits before an implicit force or promotion of the member. */
    if (as_it_is == R_WRAP) {
        e->as.unary = tb_convert(f, e->as.unary, want, false);
        if (!e->as.unary) return NULL;
        e->ty = want;
    } else if (as_it_is == R_MAP && ty_wrapped(f->cx, wrapped)) {
        /* When both layers are mapped, the outside one belongs to the selector.
         * A nil receiver then gives the same result as a nil value from the getter. */
        const Ty *payload = ty_wrapped(f->cx, ty_reduce(f->cx, want, c.in));
        e->nil_in_payload = payload && rule_of(&c, wrapped, payload) == R_MAP;
    } else if (!fits(as_it_is) && ty_wrapped(f->cx, wrapped)) {
        e->as.unary = node(&c, TT_C_IUO, e->as.unary, wrapped);
        e->ty = wrapped;
    }
    return e;
}

TtExpr *tb_forced_to(TbFn *f, TtExpr *e, const Ty *want) {
    if (!e || ty_wrapped(f->cx, e->ty) != want) return e;
    Conv c = {.cx = f->cx, .in = f->body->sig};
    return node(&c, TT_C_IUO, e, want);
}

/* What the checker says about the place must be what the builder knows. Behind `some P` it may name the hidden type. */
static const Ty *agreed_want(TbFn *f, const AstExpr *ast, const Ty *want) {
    const Ty *asked = ast ? f->tq->want(f->tq->ctx, ast) : want;
    if (!want) want = asked;
    if (ty_known(want) && (!ast || asked == want || (want->flags & TY_HAS_OPAQUE))) return want;
    SrcLoc loc = ast ? ast->loc : one_no_loc();
    if (!ty_known(want) || !ty_known(asked)) {
        tb_refuse(f, UNKNOWN, BASE, loc, "the type that a place wants is not known");
    } else {
        tb_refuse(f, BUG, BASE, loc, "checker and tree builder want different types for the same place");
    }
    return NULL;
}

static TtExpr *fit(TbFn *f, const AstExpr *ast, TtExpr *e, const Ty *want, bool to_c) {
    if (!e) return NULL;
    want = agreed_want(f, ast, want);
    if (!want) return NULL;
    /* Read weak and unowned storage before asking if the value needs to be unwrapped. */
    e = want->kind == TY_REF ? tb_load(f, ast, e) : tb_read(f, ast, e);
    if (e) e = force_iuo(f, ast, e, want);
    /* An implicit closure made for this place can take a shorter lifetime or give up Sendable directly.
     * Keep the regular conversion for any change to the signature, isolation or representation. */
    if (!to_c && e && e->kind == TT_E_CLOSURE && e->as.closure->autoclosure && e->ty != want && ty_is(want, TY_FUNC)) {
        TyFunc type = e->ty->as.func;
        type.escaping = type.escaping && want->as.func.escaping;
        type.sendable = type.sendable && want->as.func.sendable;
        if (ty_func(f->cx, &type) == want) {
            e->ty = e->as.closure->type = want;
            tb_note_type(f, want);
        }
    }
    return to_c ? tb_convert_for_c(f, e, want) : tb_convert(f, e, want, false);
}

TtExpr *tb_fit(TbFn *f, const AstExpr *ast, TtExpr *e, const Ty *want) { return fit(f, ast, e, want, false); }

TtExpr *tb_value_for_c(TbFn *f, const AstExpr *e, const Ty *want) { return fit(f, e, tb_expr(f, e), want, true); }

TtExpr *tb_value(TbFn *f, const AstExpr *e) { return tb_fit(f, e, tb_expr(f, e), NULL); }

TtExpr *tb_value_as(TbFn *f, const AstExpr *e, const Ty *want) { return tb_fit(f, e, tb_expr(f, e), want); }

TtExpr *tb_value_any(TbFn *f, const AstExpr *e) {
    /* A switch or type(of:) sees the value, even without a contextual type. */
    return tb_read(f, e, tb_expr(f, e));
}

/* A literal whose only statement throws has no value-producing path. If an
 * immediate call was defaulted to Void, its Never context still determines
 * the unannotated result. Keep the body, value and call signatures identical. */
static void infer_throwing_result(TbFn *f, const AstExpr *written, TtExpr *expr, const Ty *want) {
    const AstExpr *ast = tb_core(written);
    TtExpr *call = expr;
    if (ast->kind == EXPR_TRY && (call->kind == TT_E_TRY || call->kind == TT_E_TRY_FORCE)) {
        ast = tb_core(ast->as.try_expr.expr);
        call = call->as.unary;
    }
    if (ast->kind != EXPR_CALL || call->kind != TT_E_CALL || call->as.call.callee.dispatch != TT_VALUE) return;
    const AstExpr *callee = tb_core(ast->as.call.callee);
    TtExpr *value = call->as.call.value;
    if (callee->kind != EXPR_CLOSURE || callee->as.closure.ret_type || !value || value->kind != TT_E_CLOSURE) return;
    TtBody *body = value->as.closure;
    if (body->stmt_count != 1 || body->stmts[0]->kind != TT_S_THROW) return;
    TyFunc type = body->type->as.func;
    type.result = want;
    call->as.call.func_type = value->ty = body->type = ty_func(f->cx, &type);
    expr->ty = call->ty = want;
}

TtExpr *tb_result(TbFn *f, const AstExpr *e, const Ty *want) {
    TtExpr *v = tb_expr(f, e);
    if (v && ty_is_void(v->ty) && ty_is_never(f->cx, want)) infer_throwing_result(f, e, v, want);
    if (!v || !ty_is_never(f->cx, v->ty) || ty_is_never(f->cx, want)) return tb_fit(f, e, v, want);
    v = tb_load(f, e, v);
    if (!v) return NULL;
    TtExpr *n = tt_expr(f->cx, TT_E_NEVER, want, v->loc);
    n->as.unary = v;
    return n;
}
