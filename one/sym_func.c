/*
 * sym_func.c: names of functions, accessors, inits, closures and thunks.
 */
#include "sym_priv.h"

#include "dcl_image.h"
#include "dcl_lists.h"
#include "sdk_image.h"

#include <string.h>

/* ---- Facts about a declaration ---- */

const Dcl *sym_storage_of(const Dcl *d) { return d->kind == DCL_ACCESSOR ? d->parent : d; }

static const AstAttr *find_attr(const Dcl *d, const char *name) {
    const AstAttrList *list = d->kind == DCL_ACCESSOR ? (d->acc_ast ? &d->acc_ast->attrs : NULL)
                                                      : (d->ast ? &d->ast->attrs : NULL);
    for (uint32_t i = 0; list && i < list->count; i++)
        if (sv_eq_cstr(list->items[i].name, name)) return &list->items[i];
    return NULL;
}

bool sym_has_attr(const Dcl *d, const char *name) { return find_attr(d, name) != NULL; }

/* Source access can be capped by the enclosing type. A public member of
 * an internal type exposed to inlined code still has public ABI, unless
 * the accessor has more restrictive access than its storage. */
bool sym_exposes_member(const Dcl *d) {
    const Dcl *s = sym_storage_of(d);
    if (d->access < s->access) return false;
    if (sym_has_attr(d, "@usableFromInline") || sym_has_attr(d, "@_alwaysEmitIntoClient") ||
        (s != d && (sym_has_attr(s, "@usableFromInline") || sym_has_attr(s, "@_alwaysEmitIntoClient")))) return true;
    if (!s->ast) return false;
    const uint64_t exposed = MOD_PUBLIC | MOD_OPEN;
    const uint64_t restricted = MOD_PRIVATE | MOD_FILEPRIVATE | MOD_INTERNAL | MOD_PACKAGE;
    if (s->ast->mods & exposed) return true;
    return !(s->ast->mods & restricted) && s->parent && s->parent->kind == DCL_EXTENSION && s->parent->ast &&
           (s->parent->ast->mods & exposed);
}

StrView sym_attr_text(const Dcl *d, const char *name) {
    const AstAttr *a = find_attr(d, name);
    StrView s = a ? a->raw_args : sv_empty();
    uint32_t from = 0, to;
    while (from < s.len && s.ptr[from] != '"') from++;
    for (to = from + 1u; to < s.len && s.ptr[to] != '"'; to++)
        if (s.ptr[to] == '\\') return sv_empty();
    return to < s.len ? sv_make(s.ptr + from + 1u, to - from - 1u) : sv_empty();
}

/* The bare text between the parentheses of an attribute: `(Name)` or `Name`. */
const char *sym_plain_arg(OneCx *cx, StrView s) {
    while (s.len && (s.ptr[0] == '(' || s.ptr[0] == ' ')) s.ptr++, s.len--;
    while (s.len && (s.ptr[s.len - 1u] == ')' || s.ptr[s.len - 1u] == ' ')) s.len--;
    for (uint32_t i = 0; i < s.len; i++)
        if (s.ptr[i] == '"' || s.ptr[i] == ' ' || s.ptr[i] == '`') return NULL;
    return s.len ? one_printf(cx->module->arena, "%.*s", (int)s.len, s.ptr) : NULL;
}

/* What `@preconcurrency` hides: @Sendable, global actors, @isolated(any) and Sendable, at every depth of functions, tuples,
 * existentials and generic arguments, but not inside a metatype. `sending` stays. */
static const Ty *before_concurrency(OneCx *cx, const Ty *t);

static const Ty *func_before(OneCx *cx, const Ty *t) {
    TyFunc f = t->as.func;
    TyParam *params = ONE_NEW_N(cx->scratch, TyParam, f.param_count + 1u);
    for (uint32_t i = 0; i < f.param_count; i++) {
        params[i] = f.params[i];
        params[i].type = before_concurrency(cx, params[i].type);
    }
    f.params = params;
    f.result = before_concurrency(cx, f.result);
    f.sendable = false;
    if (f.iso == TY_ISO_GLOBAL_ACTOR || f.iso == TY_ISO_ERASED) f.iso = TY_ISO_NONE;
    f.global_actor = NULL;
    return ty_func(cx, &f);
}

static const Ty *exist_before(OneCx *cx, const Ty *t) {
    const Dcl **protos = ONE_NEW_N(cx->scratch, const Dcl *, t->as.exist.proto_count + 1u);
    uint32_t count = 0;
    for (uint32_t i = 0; i < t->as.exist.proto_count; i++)
        if (!dcl_is_known(cx, t->as.exist.protos[i], DCL_K_SENDABLE)) protos[count++] = t->as.exist.protos[i];
    if (count == t->as.exist.proto_count) return t;
    return ty_exist(cx, protos, count, t->as.exist.superclass, t->as.exist.any_object, t->as.exist.reqs,
                    t->as.exist.req_count);
}

static const Ty *before_concurrency(OneCx *cx, const Ty *t) {
    if (!t) return NULL;
    switch (t->kind) {
    case TY_FUNC: return func_before(cx, t);
    case TY_EXIST: return exist_before(cx, t);
    case TY_EXIST_META: return ty_metatype(cx, before_concurrency(cx, t->as.inner));
    case TY_TUPLE: {
        TyElem *elems = ONE_NEW_N(cx->scratch, TyElem, t->as.tuple.count + 1u);
        for (uint32_t i = 0; i < t->as.tuple.count; i++)
            elems[i] = (TyElem){t->as.tuple.elems[i].label, before_concurrency(cx, t->as.tuple.elems[i].type)};
        return ty_tuple(cx, elems, t->as.tuple.count);
    }
    case TY_NOMINAL: {
        if (!t->as.nominal.arg_count) return t;
        const Ty **args = ONE_NEW_N(cx->scratch, const Ty *, t->as.nominal.arg_count);
        for (uint32_t i = 0; i < t->as.nominal.arg_count; i++) args[i] = before_concurrency(cx, t->as.nominal.args[i]);
        return ty_nominal(cx, t->as.nominal.decl, args, t->as.nominal.arg_count);
    }
    default: return t;
    }
}

/* Whether the symbol of `d` hides that: `@preconcurrency` is written there, or its actor comes from before concurrency, as
 * for the members of a type that conforms to a protocol of that kind. An interface writes it out. */
static bool hides_concurrency(OneCx *cx, const Dcl *d, bool *known) {
    *known = true;
    if (sym_has_attr(d, "@preconcurrency")) return true;
    if (d->image && !dcl_built_here(d)) return false;
    return dcl_is_older(cx, d, known);
}

const Ty *sym_type_of(OneCx *cx, const Dcl *d) {
    const Ty *t = dcl_type(cx, d);
    if (!ty_known(t)) return NULL;
    const Ty *before = before_concurrency(cx, t);
    if (before == t) return t;
    bool known;
    const bool hides = hides_concurrency(cx, d, &known);
    return !known ? NULL : hides ? before : t;
}

/* ---- Names ---- */

/* The letter of an operator character; other characters stay. */
static char operator_letter(char c) {
    static const char kFrom[] = "&@/=>*!|+?%-~^.<", kTo[] = "acdegmnopqrstxzl";
    const char *at = c ? strchr(kFrom, c) : NULL;
    return at ? kTo[at - kFrom] : 0;
}

static void put_operator(SymM *m, const Dcl *d) {
    char *text = one_alloc(m->cx->scratch, (size_t)d->name.len + 1u);
    for (uint32_t i = 0; i < d->name.len; i++) {
        char c = operator_letter(d->name.ptr[i]);
        text[i] = c ? c : d->name.ptr[i];
    }
    sym_put_ident(m, sv_make(text, d->name.len));
    const DclParam *params;
    uint32_t count;
    if (!dcl_params(m->cx, d, &params, &count)) m->bad = true;
    else if (count == 2u) sym_put(m, "oi");
    else if (d->ast && d->ast->mods & MOD_PREFIX) sym_put(m, "op");
    else if (d->ast && d->ast->mods & MOD_POSTFIX) sym_put(m, "oP");
    else m->bad = true;
}

/* The text that keeps private declarations of different files apart. Inits and subscripts have no name before it. */
static void put_discriminator(SymM *m, const Dcl *d, const char *letters) {
    const char *text = dcl_discriminator(m->cx, d);
    if (!text) return;
    sym_put_ident(m, sv_from_cstr(text));
    sym_put(m, letters);
}

void sym_put_name_as(SymM *m, const Dcl *d, StrView name) {
    if (dl_is_operator(d)) put_operator(m, d);
    else sym_put_source_ident(m, name);
    if (dcl_is_in_code(d)) {
        sym_put(m, "L");
        sym_put_index(m, dcl_local_index(m->cx, d));
        return;
    }
    put_discriminator(m, d, "LL");
}

void sym_put_name(SymM *m, const Dcl *d) { sym_put_name_as(m, d, d->name); }

/* ---- Contexts ---- */

static void put_closure(SymM *m, const TtBody *b);

/* What is inside an init or deinit belongs to the form that does the work. */
static TlEntry inner_entry(const Dcl *d) {
    return d->kind == DCL_INIT ? TL_ENTRY_INIT : d->kind == DCL_DEINIT ? TL_ENTRY_DESTROY : TL_ENTRY_SELF;
}

/* The initial value of a variable, or a default argument. */
static void put_value(SymM *m, const Dcl *of) {
    if (of->kind == DCL_VAR) sym_put_variable(m, of, "p", "fi", true);
    else sym_put_entity(m, of, TL_ENTRY_DEFAULT_ARG);
}

void sym_place_of(OneCx *cx, const TtBody *body, const TtBody **closure, const Dcl **d) {
    *closure = NULL;
    *d = !body ? NULL : body->decl ? body->decl : body->value_of;
    if (*d) return;
    if (body && body->outer) *closure = body;
    else *d = dcl_this_module(cx);                             /* top-level code */
}

void sym_put_place(SymM *m, const TtBody *closure, const Dcl *d) {
    if (closure) put_closure(m, closure);
    else if (d->kind == DCL_MODULE) sym_put_module(m, d);
    else if (d->kind == DCL_VAR || d->kind == DCL_PARAM) put_value(m, d);
    else sym_put_entity(m, d, inner_entry(d));
}

/* The body around `body`, as a part of a name. */
static void put_body_context(SymM *m, const TtBody *body) {
    const TtBody *closure;
    const Dcl *d;
    sym_place_of(m->cx, body, &closure, &d);
    sym_put_place(m, closure, d);
}

void sym_put_context(SymM *m, const Dcl *d) {
    const Dcl *p = d->parent;
    const TtBody *body = NULL;
    if (!p || (dcl_is_in_code(d) && !dcl_body_around(m->cx, d, &body))) {
        m->bad = true;
        return;
    }
    if (body) {
        put_body_context(m, body);
        return;
    }
    switch (p->kind) {
    case DCL_MODULE: sym_put_module_of(m, d); return;
    case DCL_STRUCT:
    case DCL_ENUM:
    case DCL_CLASS:
    case DCL_ACTOR:
    case DCL_PROTOCOL:
    case DCL_EXTENSION: sym_put_member_context(m, p, d); return;
    case DCL_VAR:
    case DCL_PARAM: put_value(m, p); return;
    case DCL_SUBSCRIPT: sym_put_context(m, p); return;
    case DCL_FUNC:
    case DCL_ACCESSOR:
    case DCL_CASE:
    case DCL_INIT:
    case DCL_DEINIT: sym_put_entity(m, p, inner_entry(p)); return;
    default: m->bad = true; return;
    }
}

/* ---- Types of declarations ---- */

static bool sig_around(SymM *m, const Dcl *d, const GenSig **out) {
    *out = NULL;
    const Dcl *p = d->parent;
    if (p && p->kind == DCL_PARAM) p = p->parent;
    /* a local function says everything again */
    if (!p || p->kind == DCL_MODULE || dcl_is_in_code(d)) return true;
    if (dcl_sig(m->cx, p, out)) return true;
    m->bad = true;
    return false;
}

/* Which parameters are written with `word`; NULL: none. In the name of an init
 * `__owned` is said and `consuming` is not. The types do not tell them apart. */
static const bool *params_with(OneCx *cx, const Dcl *d, uint32_t count, const char *word) {
    const AstParam *params = NULL;
    uint32_t written = 0;
    const AstDecl *ast = d->ast;
    if (ast && (d->kind == DCL_FUNC || d->kind == DCL_INIT || d->kind == DCL_SUBSCRIPT)) {
        params = ast->as.func_decl.params;
        written = ast->as.func_decl.param_count;
    }
    if (!params || written != count) return NULL;
    bool *found = NULL;
    for (uint32_t i = 0; i < count; i++)
        for (const AstType *t = params[i].type; t && t->kind == TYPE_ATTRIBUTED; t = t->as.attributed.inner)
            if (ast_has_specifier(t, word)) {
                if (!found) found = ONE_NEW_N(cx->scratch, bool, count);
                found[i] = true;
            }
    return found;
}

/* `sending` is not part of the name of a function that says it, only of function types in it, but what is sent is given
 * away. */
static const TyParam *named_params(OneCx *cx, const Dcl *d, const TyFunc *type) {
    TyParam *params = ONE_NEW_N(cx->scratch, TyParam, type->param_count + 1u);
    const bool *silent = d->kind == DCL_INIT ? params_with(cx, d, type->param_count, "consuming") : NULL;
    for (uint32_t i = 0; i < type->param_count; i++) {
        TyParam *p = &params[i];
        *p = type->params[i];
        if (silent && silent[i]) p->own = TY_OWN_DEFAULT;
        else if (p->sending && p->own == TY_OWN_DEFAULT) p->own = TY_OWN_CONSUMING;
        else if (p->sending && p->own == TY_OWN_SHARED) p->own = TY_OWN_DEFAULT;
        p->sending = false;
    }
    return params;
}

/* The context says what need not be copyable, but one that is nested in an extension only as far as that knows it. */
static bool put_own_sig(SymM *m, const Dcl *d, const GenSig *sig, const GenSig *outer) {
    const Dcl *p = d->parent, *ext = outer && p && p->kind != DCL_EXTENSION ? sym_extension_around(p) : NULL;
    const GenSig *known;
    if (!ext) return sym_put_sig(m, sig, outer);
    if (!dcl_sig(m->cx, ext, &known)) m->bad = true;
    return sym_put_sig_from(m, sig, outer, !m->bad && known ? known->depth_count : 0u);
}

/* A function type that belongs to a declaration: labels first, then the type, then the generic signature. Where the
 * function runs is not part of its name. `type_letters` closes the type of an init or a subscript. */
static void put_function(SymM *m, const Dcl *d, const TyFunc *type, const char *type_letters) {
    const DclParam *params;
    uint32_t count;
    const GenSig *sig, *outer;
    if (!dcl_params(m->cx, d, &params, &count) || count != type->param_count || !dcl_sig(m->cx, d, &sig) ||
        !sig_around(m, d, &outer)) {
        m->bad = true;
        return;
    }
    bool labels = false;
    for (uint32_t i = 0; i < count && !dl_is_operator(d); i++) labels |= params[i].label.len != 0;
    if (count && !labels) sym_put(m, "y");
    for (uint32_t i = 0; labels && i < count; i++) {
        if (params[i].label.len) sym_put_source_ident(m, params[i].label);
        else sym_put(m, "_");
    }
    TyFunc f = *type;
    if (f.iso != TY_ISO_PARAM) f.iso = TY_ISO_NONE;
    f.params = named_params(m->cx, d, type);
    f.sending_result = false;
    m->sig = sig;
    m->literal = params_with(m->cx, d, count, "_const");
    sym_put_func(m, &f, labels);
    sym_put(m, type_letters);
    const GenSig *bare = sig ? sym_sig_before_concurrency(m, sig) : NULL;
    if (bare != sig) {
        bool known;
        if (!hides_concurrency(m->cx, d, &known)) bare = sig;
        m->bad |= !known;
    }
    if (put_own_sig(m, d, bare, outer) && type_letters[0]) sym_put(m, "u");
}

static const Ty *known_type(SymM *m, const Dcl *d, TyKind kind) {
    const Ty *t = sym_type_of(m->cx, d);
    if (t && (kind == TY_UNKNOWN || t->kind == kind)) return t;
    m->bad = true;
    return NULL;
}

static bool is_static(const Dcl *d) { return (d->flags & DCL_F_STATIC) != 0; }

static void put_func_entity(SymM *m, const Dcl *d) {
    const Ty *t = known_type(m, d, TY_FUNC);
    if (!t) return;
    sym_put_context(m, d);
    sym_put_name(m, d);
    m->owner = d;
    put_function(m, d, &t->as.func, "");
    sym_put(m, is_static(d) ? "FZ" : "F");
}

static void put_init(SymM *m, const Dcl *d, bool allocating) {
    const Ty *t = known_type(m, d, TY_FUNC);
    if (!t) return;
    sym_put_context(m, d);
    m->owner = d;
    put_function(m, d, &t->as.func, "c");
    put_discriminator(m, d, "Ll");
    sym_put(m, allocating ? "fC" : "fc");
}

/* `stock`: what the image of a library says; NULL for other declarations. */
static bool is_named(OneCx *cx, const Dcl *d, const char *stock) {
    if (!stock) return true;
    SymM *m = sym_begin(cx);
    sym_put_entity(m, d, d->kind == DCL_INIT ? TL_ENTRY_INIT : TL_ENTRY_SELF);
    const char *name = sym_end(m);
    return name && !strcmp(name, stock);
}

/* `@abi(func old())`: the symbols are those of the declaration in there. If it cannot be read, no symbol is better than one
 * that nobody else uses. */
static const Dcl *named_by(SymM *m, const Dcl *d) {
    if (!sym_has_attr(d, "@abi")) return d;
    const SymKey key = sym_key(d, NULL, 0, SYM_N_ABI);
    const Dcl *other = (const Dcl *)(const void *)sym_known(m->cx, key);
    if (!other) {
        other = dcl_abi_decl(m->cx, d);
        if (other && !is_named(m->cx, other, dcl_image_entity(m->cx, d))) other = NULL;
        sym_keep(m->cx, key, (const char *)(const void *)other);
    }
    if (other) return other;
    m->bad = true;
    return d;
}

/* `what`: p for the variable itself or the letter of an accessor; `suffix`: what belongs to a static one as a whole. */
void sym_put_variable(SymM *m, const Dcl *var, const char *what, const char *suffix, bool marks_static) {
    var = named_by(m, var);
    const Ty *t = known_type(m, var, TY_UNKNOWN);
    const GenSig *sig;
    if (!t) return;
    if (!dcl_sig(m->cx, var, &sig)) {
        m->bad = true;
        return;
    }
    sym_put_context(m, var);
    sym_put_name(m, var);
    m->owner = var;
    /* the labels of a function, which a value does not have */
    if (t->kind == TY_FUNC && t->as.func.param_count) sym_put(m, "y");
    if (t->kind == TY_FUNC) {
        TyFunc f = t->as.func;
        f.params = named_params(m->cx, var, &t->as.func);
        f.sending_result = false;
        t = ty_func(m->cx, &f);
    }
    sym_put_type(m, t, sig);
    sym_put(m, "v");
    sym_put(m, what);
    if (marks_static && is_static(var)) sym_put(m, "Z");
    sym_put(m, suffix);
}

static void put_subscript(SymM *m, const Dcl *d, const char *what) {
    const Ty *t = known_type(m, d, TY_FUNC);
    if (!t) return;
    sym_put_context(m, d);
    m->owner = d;
    put_function(m, d, &t->as.func, "c");
    put_discriminator(m, d, "Ll");
    sym_put(m, "i");
    sym_put(m, what);
    if (is_static(d)) sym_put(m, "Z");
}

static void put_storage(SymM *m, const Dcl *d, const char *what) {
    d = named_by(m, d);
    if (d->kind == DCL_SUBSCRIPT) put_subscript(m, d, what);
    else sym_put_variable(m, d, what, "", true);
}

/* (Self.Type) -> Self, or (Self.Type) -> (values) -> Self. The labels are not part of the name. */
static void put_case(SymM *m, const Dcl *d) {
    const Ty *t = known_type(m, d, TY_UNKNOWN);
    const Dcl *type = dcl_nominal(m->cx, d);
    const GenSig *sig, *outer = NULL;
    if (!t || !type || !dcl_sig(m->cx, type, &sig)) {
        m->bad = true;
        return;
    }
    const Ty *self = dcl_self_type(m->cx, type);
    sym_put_context(m, d);
    sym_put_name(m, d);
    sym_put(m, "y");
    m->sig = sig;
    if (t->kind == TY_FUNC && t->as.func.param_count) {
        const DclParam *params;
        uint32_t count;
        if (!dcl_params(m->cx, d, &params, &count) || !count) {
            m->bad = true;
            return;
        }
        sym_put_func(m, &t->as.func, params[0].label.len != 0);
        sym_put(m, "c");
    } else {
        sym_put_type(m, self, sig);
    }
    sym_put_type(m, ty_metatype(m->cx, self), sig);
    sym_put_sig(m, sig, outer);
    sym_put(m, "F");
}

static const char *const kAccessors[DCL_ACC_COUNT] = {
    [DCL_GET] = "g", [DCL_SET] = "s", [DCL_MODIFY] = "M", [DCL_READ] = "r", [DCL_WILL_SET] = "w",
    [DCL_DID_SET] = "W", [DCL_INIT_ACC] = "i", [DCL_ADDRESS] = "lu", [DCL_MUT_ADDRESS] = "au",
    [DCL_BORROW] = "b", [DCL_MUTATE] = "z",
};

static void put_default_arg(SymM *m, const Dcl *func, uint32_t index) {
    if (func->kind == DCL_SUBSCRIPT) put_storage(m, func, "p");
    else sym_put_entity(m, func, func->kind == DCL_INIT ? TL_ENTRY_INIT : TL_ENTRY_SELF);
    sym_put(m, "fA");
    sym_put_index(m, index);
}

void sym_put_entity(SymM *m, const Dcl *d, TlEntry entry) {
    const Dcl *owner = m->owner;
    const GenSig *sig = m->sig;
    bool no_inverse = m->no_inverse;
    if (d->kind != DCL_ACCESSOR) d = named_by(m, d);
    /* a subscript or variable speaks for its accessors */
    if (sym_has_attr(sym_storage_of(d), "@_preInverseGenerics")) m->no_inverse = true;
    switch (d->kind) {
    case DCL_FUNC: put_func_entity(m, d); break;
    case DCL_INIT: put_init(m, d, entry != TL_ENTRY_INIT); break;
    case DCL_DEINIT:
        sym_put_context(m, d);
        sym_put(m, entry == TL_ENTRY_DESTROY ? "fd" : entry == TL_ENTRY_ISOLATED_DEALLOC ? "fZ" : "fD");
        break;
    case DCL_ACCESSOR: put_storage(m, d->parent, kAccessors[d->acc]); break;
    case DCL_VAR:
    case DCL_SUBSCRIPT: put_storage(m, d, "p"); break;
    case DCL_CASE: put_case(m, d); break;
    case DCL_PARAM:
        if (d->parent && d->sub != UINT32_MAX) put_default_arg(m, d->parent, d->sub);
        else m->bad = true;
        break;
    default: m->bad = true; break;
    }
    m->owner = owner;
    m->sig = sig;
    m->no_inverse = no_inverse;
}

/* ---- Closures ---- */

/* The name has the closure as it is written: without the @isolated(any) of its place, but with a global actor that is not
 * simply the one around it. */
static const Ty *closure_type(OneCx *cx, const TtBody *b) {
    if (b->type->kind != TY_FUNC || b->type->as.func.iso != TY_ISO_ERASED || b->autoclosure) return b->type;    /* kept there */
    TyFunc f = b->type->as.func;
    const DclIso around = b->outer ? b->outer->iso : (DclIso){0};
    const bool own = b->iso.kind == DCL_ISO_GLOBAL_ACTOR && (around.kind != b->iso.kind || around.actor != b->iso.actor);
    f.iso = own ? TY_ISO_GLOBAL_ACTOR : TY_ISO_NONE;
    f.global_actor = own ? b->iso.actor : NULL;
    return ty_func(cx, &f);
}

static void put_closure(SymM *m, const TtBody *b) {
    if (!ty_known(b->type)) {
        m->bad = true;
        return;
    }
    put_body_context(m, b->outer);
    m->of_closure = b->type->kind == TY_FUNC;
    sym_put_type(m, closure_type(m->cx, b), b->outer ? b->outer->sig : NULL);
    sym_put(m, b->autoclosure ? "fu" : "fU");
    sym_put_index(m, b->number);
}

const char *sym_closure(OneCx *cx, const TtBody *closure) {
    SymM *m = sym_begin(cx);
    if (closure->decl) sym_put_entity(m, closure->decl, TL_ENTRY_SELF);
    else put_closure(m, closure);
    return sym_end(m);
}

/* ---- Entry points ---- */

/* The name that the source gives: for `@_silgen_name` the Swift function, for `@_cdecl` and `@c` the C one. */
static const char *written_name(OneCx *cx, TlFuncRef f) {
    const Dcl *d = f.decl;
    StrView text = sv_empty();
    if (f.foreign) {
        text = sym_attr_text(d, "@_cdecl");
        if (!text.len) text = sym_attr_text(d, "@c");
        if (!text.len && find_attr(d, "@c")) {
            const AstAttr *a = find_attr(d, "@c");
            text = a->has_args ? a->raw_args : d->name;
        }
        const struct SdkForeign *c = dcl_foreign(cx, d);
        if (!text.len && c && c->kind == SDK_FOREIGN_FUNCTION && c->c_name) text = sv_from_cstr(c->c_name);
    } else if (f.entry == TL_ENTRY_SELF || f.entry == TL_ENTRY_ALLOC) {
        text = sym_attr_text(d, "@_silgen_name");
    }
    return text.len ? arena_copy_bytes(cx->module->arena, one_printf(cx->scratch, "%.*s", (int)text.len, text.ptr),
                                       text.len + 1u)
                    : NULL;
}

/* A function that a header declares has no Swift name of its own: it is called under its C name or by selector. */
static bool has_swift_name(OneCx *cx, const Dcl *d) {
    return !dcl_foreign(cx, sym_storage_of(d)) || (d->kind == DCL_ACCESSOR && !d->parent) ||
           dcl_reach(cx, d) == DCL_CLIENT;
}

/* `@abi(init<S>(_: S))` gives a function the name of another declaration. The image has that name from stock, which ends in
 * the letter of the entry: c and C of an init, p of a property and one letter for each of its accessors. */
static const char *name_of_abi(OneCx *cx, const Dcl *d, TlEntry entry, const char *suffix) {
    static const char accessors[DCL_ACC_COUNT] = {[DCL_GET] = 'g', [DCL_SET] = 's', [DCL_MODIFY] = 'M', [DCL_READ] = 'r',
                                                  [DCL_BORROW] = 'b', [DCL_MUTATE] = 'z'};
    const char *stock = dcl_image_entity(cx, sym_storage_of(d));
    const size_t length = stock ? strlen(stock) : 0;
    if (length < 2) return NULL;
    char last = stock[length - 1];
    if (d->kind == DCL_ACCESSOR) last = last == 'p' ? accessors[d->acc] : 0;
    else if (d->kind == DCL_INIT) last = last == 'c' ? (entry == TL_ENTRY_INIT ? 'c' : 'C') : 0;
    else if (d->kind != DCL_FUNC || last != 'F') last = 0;
    return last ? one_printf(cx->module->arena, "%.*s%c%s", (int)(length - 1), stock, last, suffix) : NULL;
}

static const char *entity_name(OneCx *cx, const Dcl *d, TlEntry entry, const char *suffix) {
    if (sym_has_attr(sym_storage_of(d), "@abi") && dcl_image_entity(cx, sym_storage_of(d))) return name_of_abi(cx, d, entry, suffix);
    if (d->image && !dcl_built_here(d) && d->kind == DCL_FUNC && d->parent && d->parent->kind == DCL_EXTENSION &&
        (entry == TL_ENTRY_SELF || entry == TL_ENTRY_ALLOC) && !suffix[0]) {
        const char *from_image = dcl_image_symbol(cx, d, SDK_SYM_ENTITY);
        if (from_image && from_image[0]) return from_image;
    }
    SymM *m = sym_begin(cx);
    if (entry == TL_ENTRY_DEFAULT_ARG) m->bad = true;
    else sym_put_entity(m, d, entry);
    sym_put(m, suffix);
    return sym_end(m);
}

static const char *default_arg_name(OneCx *cx, const Dcl *func, uint32_t index) {
    SymM *m = sym_begin(cx);
    if (sym_has_attr(func, "@_preInverseGenerics")) m->no_inverse = true;
    put_default_arg(m, func, index);
    return sym_end(m);
}

static const char *type_suffix_name(OneCx *cx, const Dcl *type, const char *suffix) {
    SymM *m = sym_begin(cx);
    sym_put_nominal(m, type);
    sym_put(m, suffix);
    return sym_end(m);
}

static const char *make_func(OneCx *cx, TlFuncRef f) {
    const char *written = written_name(cx, f);
    if (written) return written;
    if (f.entry == TL_ENTRY_ASYNC_MAIN) return "async_Main";
    if (!has_swift_name(cx, f.decl) || (f.foreign && f.entry != TL_ENTRY_OBJC)) return NULL;
    switch (f.entry) {
    case TL_ENTRY_SELF:
    case TL_ENTRY_ALLOC:
    case TL_ENTRY_INIT:
    case TL_ENTRY_DEALLOC:
    case TL_ENTRY_DESTROY:
    case TL_ENTRY_ISOLATED_DEALLOC:
    case TL_ENTRY_CASE: {
        if (f.entry == TL_ENTRY_SELF && f.decl->kind == DCL_FUNC && f.decl->ast &&
            (f.decl->ast->mods & MOD_DISTRIBUTED)) return entity_name(cx, f.decl, f.entry, "TE");
        bool deinit = f.decl->kind == DCL_DEINIT;
        return entity_name(cx, f.decl, deinit && f.entry == TL_ENTRY_SELF ? TL_ENTRY_DEALLOC : f.entry, "");
    }
    case TL_ENTRY_DEFAULT_ARG: return default_arg_name(cx, f.decl, f.index);
    case TL_ENTRY_STORED_INIT: {
        SymM *m = sym_begin(cx);
        if (f.decl->kind == DCL_VAR && !is_static(f.decl)) sym_put_variable(m, f.decl, "p", "fi", true);
        else m->bad = true;
        return sym_end(m);
    }
    case TL_ENTRY_GLOBAL_INIT: return sym_global_once(cx, f.decl);
    case TL_ENTRY_ADDRESSOR: return sym_global_addressor(cx, f.decl);
    case TL_ENTRY_OBJC:
        /* called for the class itself when its stored properties are to be destroyed */
        if (f.decl->kind == DCL_CLASS) return type_suffix_name(cx, f.decl, "fETo");
        return entity_name(cx, f.decl, f.decl->kind == DCL_INIT ? TL_ENTRY_INIT : TL_ENTRY_DEALLOC, "To");
    case TL_ENTRY_WITNESS: return f.conf ? sym_witness(cx, f.conf, f.decl) : NULL;
    case TL_ENTRY_VTABLE_THUNK: return f.base ? sym_vtable_thunk(cx, f.decl, f.base) : NULL;
    case TL_ENTRY_CURRY: return entity_name(cx, f.decl, TL_ENTRY_ALLOC, "Tc");
    case TL_ENTRY_DISPATCH: return sym_dispatch_thunk(cx, f.decl, true);
    case TL_ENTRY_ASYNC_MAIN: break;
    }
    return NULL;
}

const char *sym_func(OneCx *cx, TlFuncRef f) {
    if (!f.decl) return NULL;
    if (f.constant) {
        const uint32_t number = f.constant->number;
        f.constant = NULL;
        const char *of = sym_func(cx, f);
        return of ? one_printf(cx->arena, "%s.constant.%u", of, number) : NULL;
    }
    SymKey key = sym_key(f.decl, f.conf ? (const void *)f.conf : f.base, f.index,
                         SYM_N_FUNC | (uint32_t)f.entry << 8 | (f.foreign ? 1u << 16 : 0u));
    const char *known = sym_known(cx, key);
    return known ? known : sym_keep(cx, key, make_func(cx, f));
}

const char *sym_witness(OneCx *cx, const DclConf *conf, const Dcl *requirement) {
    SymKey key = sym_key(conf, requirement, 0, SYM_N_WITNESS);
    const char *known = sym_known(cx, key);
    if (known) return known;
    SymM *m = sym_begin(cx);
    sym_put_conformance(m, conf, true);
    sym_put_entity(m, requirement, TL_ENTRY_ALLOC);
    sym_put(m, "TW");
    return sym_keep(cx, key, sym_end(m));
}

const char *sym_vtable_thunk(OneCx *cx, const Dcl *func, const Dcl *base) {
    SymKey key = sym_key(func, base, 0, SYM_N_VTABLE);
    const char *known = sym_known(cx, key);
    if (known) return known;
    SymM *m = sym_begin(cx);
    sym_put_entity(m, func, TL_ENTRY_ALLOC);
    sym_put_entity(m, base, TL_ENTRY_ALLOC);
    sym_put(m, "TV");
    return sym_keep(cx, key, sym_end(m));
}

/* The types come before the signature and are written without it. `actor`: the global actor that the thunk goes to. */
const char *sym_reabstraction(OneCx *cx, const IrSig *from, const IrSig *to, const GenSig *sig, const Ty *actor) {
    SymM *m = sym_begin(cx);
    m->facts = sig;
    sym_put_lowered(m, from, NULL);
    sym_put_lowered(m, to, NULL);
    m->facts = NULL;
    sym_put_sig(m, sig, NULL);
    sym_put(m, "TR");
    if (actor) {
        sym_put_type(m, actor, sig);
        sym_put(m, "TU");
    }
    return sym_end(m);
}

const char *sym_partial_apply(OneCx *cx, const char *callee, uint32_t number) {
    /* a callee without a name of its own is a captured value */
    const char *name = callee ? callee : "$s";
    if (callee && strncmp(callee, "$s", 2) != 0) {
        SymM *m = sym_begin(cx);
        sym_put_ident(m, sv_from_cstr(callee));
        name = sym_end(m);
        if (!name) return NULL;
    }
    return number ? one_printf(cx->module->arena, "%sTA.%u", name, number) : one_printf(cx->module->arena, "%sTA", name);
}

const char *sym_async_pointer(OneCx *cx, const char *func) {
    return func ? one_printf(cx->module->arena, "%sTu", func) : NULL;
}

/* The names that belong to a slot of a vtable or witness table. */
static const char *slot_name(OneCx *cx, const Dcl *func, bool allocating, const char *suffix) {
    if (!has_swift_name(cx, func)) return NULL;
    return entity_name(cx, func, allocating ? TL_ENTRY_ALLOC : TL_ENTRY_INIT, suffix);
}

const char *sym_method_descriptor(OneCx *cx, const Dcl *func, bool allocating) {
    return slot_name(cx, func, allocating, "Tq");
}

const char *sym_dispatch_thunk(OneCx *cx, const Dcl *func, bool allocating) {
    return slot_name(cx, func, allocating, "Tj");
}

/* The thunk that a client calls instead of a function that older systems do not have. */
const char *sym_back_deploy(OneCx *cx, const Dcl *func) {
    return has_swift_name(cx, func) ? entity_name(cx, func, TL_ENTRY_ALLOC, "Twb") : NULL;
}

/* The body that this object has a copy of for systems without the function. */
const char *sym_back_deploy_copy(OneCx *cx, const Dcl *func) {
    return has_swift_name(cx, func) ? entity_name(cx, func, TL_ENTRY_ALLOC, "TwB") : NULL;
}

const char *sym_foreign(OneCx *cx, const Dcl *func) {
    const struct SdkForeign *c = dcl_foreign(cx, func);
    if (!c || (c->kind != SDK_FOREIGN_FUNCTION && c->kind != SDK_FOREIGN_GLOBAL)) return NULL;
    if (func->kind == DCL_ACCESSOR && func->acc != DCL_GET) {                       /* two functions as one property */
        return func->acc == DCL_SET && c->setter && c->setter[0] ? c->setter : NULL;
    }
    return c->c_name && c->c_name[0] ? c->c_name : NULL;
}

/* ---- Key paths ---- */

/* A getter or setter is made for one property in one type. A subscript can be generic itself, so all arguments follow. */
static void put_keypath_access(SymM *m, const IrKeyPath *path, uint32_t part) {
    const IrKeyPathPart *p = &path->parts[part];
    if (!p->decl) {
        m->bad = true;
        return;
    }
    sym_put_entity(m, sym_storage_of(p->decl), TL_ENTRY_SELF);
    sym_put_sig(m, path->generics, NULL);
    sym_put_type(m, part ? path->parts[part - 1u].ty : path->root, path->generics);
    for (uint32_t i = 0; p->decl->kind == DCL_SUBSCRIPT && p->subs && i < p->subs->sig->param_count; i++) {
        const Ty *sub = p->subs->types[i];
        if (sub->flags & TY_HAS_OPENED) sub = ty_replace_opened(m->cx, sub, 0, ty_param(m->cx, 0, 0, false));
        sym_put_type(m, sub, path->generics);
    }
}

/* Two sets of captured arguments are compared the same way whatever they belong to. Their associated types always have
 * their protocol: the types are written before a signature is known. */
static void put_keypath_args(SymM *m, const IrKeyPath *path, uint32_t part) {
    const IrKeyPathPart *p = &path->parts[part];
    if (!p->arg_count) m->bad = true;
    m->facts = path->generics;
    for (uint32_t i = 0; i < p->arg_count; i++) sym_put_type(m, p->arg_types[i], NULL);
    m->facts = NULL;
    sym_put_sig(m, path->generics, NULL);
}

const char *sym_keypath_accessor(OneCx *cx, const IrKeyPath *path, uint32_t part, uint32_t which) {
    static const char *const kSuffix[] = {"TK", "Tk", "TH", "Th"};      /* RqKeyPathFunc */
    if (part >= path->part_count || which >= 4u) return NULL;
    SymM *m = sym_begin(cx);
    if (which < 2u) put_keypath_access(m, path, part);
    else put_keypath_args(m, path, part);
    sym_put(m, kSuffix[which]);
    return sym_end(m);
}
