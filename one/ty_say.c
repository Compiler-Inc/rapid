/*
 * ty_say.c: types for people. An alias that the source wrote is gone by now, so its meaning is written instead.
 */
#include "ty_say.h"

typedef struct Say {
    OneCx *cx;
    OneText out;
    const Dcl *scope;
} Say;

static void say(Say *s, const Ty *t);

/* `(A) -> B?` is a function that gives an Optional: what stands in front of a `?` or `.Type` has to be one word. */
static void say_word(Say *s, const Ty *t) {
    const bool several = t->kind == TY_FUNC || t->kind == TY_EXIST || t->kind == TY_OPAQUE;
    if (several) one_text(&s->out, "(");
    say(s, t);
    if (several) one_text(&s->out, ")");
}

static void say_list(Say *s, const Ty *const *items, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) {
        if (i) one_text(&s->out, ", ");
        say(s, items[i]);
    }
}

static uint32_t own_params(OneCx *cx, const Dcl *type) {
    const GenSig *sig;
    if (!dcl_sig(cx, type, &sig) || !sig) return 0;
    const Dcl *around = type->parent ? dcl_nominal(cx, type->parent) : NULL;
    const GenSig *outer = NULL;
    if (around) (void)dcl_sig(cx, around, &outer);
    return sig->param_count - (outer ? outer->param_count : 0);
}

/* `args` are those of the type and of all types around it, outermost first. */
static void say_nominal(Say *s, const Dcl *d, const Ty *const *args, uint32_t count) {
    const uint32_t own = own_params(s->cx, d), before = count > own ? count - own : 0;
    const Dcl *around = d->parent && d->parent->kind != DCL_MODULE && !dcl_is_local(d) ? dcl_nominal(s->cx, d->parent) : NULL;
    if (around) {
        say_nominal(s, around, args, before);
        one_text(&s->out, ".");
    }
    one_text_sv(&s->out, d->name);
    if (!own || count < own) return;
    one_text(&s->out, "<");
    say_list(s, args + before, own);
    one_text(&s->out, ">");
}

static void say_type(Say *s, const Ty *t) {
    const Dcl *d = t->as.nominal.decl;
    const Ty *const *args = t->as.nominal.args;
    if (dcl_is_known(s->cx, d, DCL_K_OPTIONAL)) {
        say_word(s, args[0]);
        one_text(&s->out, "?");
    } else if (dcl_is_known(s->cx, d, DCL_K_ARRAY)) {
        one_text(&s->out, "[");
        say(s, args[0]);
        one_text(&s->out, "]");
    } else if (dcl_is_known(s->cx, d, DCL_K_DICTIONARY)) {
        one_text(&s->out, "[");
        say(s, args[0]);
        one_text(&s->out, " : ");
        say(s, args[1]);
        one_text(&s->out, "]");
    } else {
        say_nominal(s, d, args, t->as.nominal.arg_count);
    }
}

static void say_func(Say *s, const TyFunc *f) {
    static const char *const words[] = {"", "borrowing ", "consuming ", "inout ", "__shared "};
    if (f->sendable) one_text(&s->out, "@Sendable ");
    one_text(&s->out, "(");
    for (uint32_t i = 0; i < f->param_count; i++) {
        const TyParam *p = &f->params[i];
        if (i) one_text(&s->out, ", ");
        one_text(&s->out, "%s%s", words[p->own], p->type->kind == TY_FUNC && p->type->as.func.escaping ? "@escaping " : "");
        say(s, p->type);
        if (p->variadic) one_text(&s->out, "...");
    }
    one_text(&s->out, ")%s%s -> ", f->async ? " async" : "", f->thrown ? " throws" : "");
    say(s, f->result);
}

static void say_exist(Say *s, const Ty *t) {
    const uint8_t not = t->as.exist.inverses;
    if (!t->as.exist.proto_count && !t->as.exist.superclass && !not) {
        one_text(&s->out, t->as.exist.any_object ? "AnyObject" : "Any");
        return;
    }
    const char *between = "";
    one_text(&s->out, "any ");
    if (t->as.exist.superclass) {
        say(s, t->as.exist.superclass);
        between = " & ";
    }
    for (uint32_t i = 0; i < t->as.exist.proto_count; i++, between = " & ") {
        one_text(&s->out, "%s", between);
        one_text_sv(&s->out, t->as.exist.protos[i]->name);
    }
    if (not & TY_NOT_COPYABLE) one_text(&s->out, "%s~Copyable", between), between = " & ";
    if (not & TY_NOT_ESCAPABLE) one_text(&s->out, "%s~Escapable", between);
}

static void say_param(Say *s, const Ty *t) {
    const Dcl *type = s->scope ? dcl_nominal(s->cx, s->scope) : NULL;
    if (type && type->kind == DCL_PROTOCOL && !t->as.param.depth && !t->as.param.index) {
        one_text(&s->out, "Self");
        return;
    }
    const StrView name = s->scope ? dcl_generic_name(s->cx, s->scope, t->as.param.depth, t->as.param.index) : sv_empty();
    if (name.len) one_text_sv(&s->out, name);
    else one_text(&s->out, "%s", ty_str(s->cx, t));
}

/* `some P & Q`. False: it promises more than protocols. */
static bool say_opaque(Say *s, const Ty *t) {
    const GenSig *sig = dcl_opaque_sig(s->cx, t->as.opaque.owner);
    if (!sig || !sig->depth_count) return false;
    uint32_t count = 0;
    for (uint32_t i = 0; i < sig->req_count; i++) {
        const Ty *of = sig->reqs[i].subject;
        const bool own = of->kind == TY_PARAM && of->as.param.depth + 1 == sig->depth_count && of->as.param.index == t->as.opaque.index;
        if (sig->reqs[i].kind != GEN_CONFORMS && (own || of->kind != TY_PARAM)) return false;
        count += own;
    }
    if (!count) return false;
    const char *lead = "some ";
    for (uint32_t i = 0; i < sig->req_count; i++) {
        const Ty *of = sig->reqs[i].subject;
        if (of->kind != TY_PARAM || of->as.param.depth + 1 != sig->depth_count || of->as.param.index != t->as.opaque.index) continue;
        one_text(&s->out, "%s", lead);
        one_text_sv(&s->out, sig->reqs[i].proto->name);
        lead = " & ";
    }
    return true;
}

static void say_tuple(Say *s, const Ty *t) {
    one_text(&s->out, "(");
    for (uint32_t i = 0; i < t->as.tuple.count; i++) {
        const TyElem *e = &t->as.tuple.elems[i];
        if (i) one_text(&s->out, ", ");
        if (e->label.len) {
            one_text_sv(&s->out, e->label);
            one_text(&s->out, ": ");
        }
        say(s, e->type);
    }
    one_text(&s->out, ")");
}

static void say(Say *s, const Ty *t) {
    switch (t->kind) {
    case TY_NOMINAL: say_type(s, t); break;
    case TY_TUPLE: say_tuple(s, t); break;
    case TY_FUNC: say_func(s, &t->as.func); break;
    case TY_EXIST: say_exist(s, t); break;
    case TY_PARAM: say_param(s, t); break;
    case TY_ASSOC:
        say(s, t->as.assoc.base);
        one_text(&s->out, ".");
        one_text_sv(&s->out, t->as.assoc.assoc->name);
        break;
    case TY_METATYPE:
    case TY_EXIST_META:
        say_word(s, t->as.inner);
        one_text(&s->out, ".Type");
        break;
    case TY_OPAQUE: if (!say_opaque(s, t)) one_text(&s->out, "%s", ty_str(s->cx, t)); break;
    case TY_SELF: one_text(&s->out, "Self"); break;
    default: one_text(&s->out, "%s", ty_str(s->cx, t)); break;
    }
}

const char *ty_say(OneCx *cx, const Ty *t, const Dcl *scope) {
    Say s = {.cx = cx, .out = {.arena = cx->arena}, .scope = scope};
    say(&s, t);
    return s.out.items;
}

const char *ty_say_kind(const Dcl *type) {
    const bool generic = type->ast && type->kind != DCL_EXTENSION && type->kind != DCL_PROTOCOL &&
                         type->ast->as.type_decl.generics.param_count > 0;
    switch (type->kind) {
    case DCL_STRUCT: return generic ? "generic struct" : "struct";
    case DCL_ENUM: return generic ? "generic enum" : "enum";
    case DCL_CLASS: return generic ? "generic class" : "class";
    case DCL_ACTOR: return generic ? "generic actor" : "actor";
    case DCL_PROTOCOL: return "protocol";
    case DCL_EXTENSION: return "extension";
    default: return "type";
    }
}

static bool is_word(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || c == '`' || (unsigned char)c >= 0x80;
}

const char *ty_say_code(const Dcl *d) {
    if (!d) return "closure";
    if (d->kind == DCL_ACCESSOR) return "getter";
    if (d->kind == DCL_INIT) return "initializer";
    if (d->kind == DCL_SUBSCRIPT) return "subscript";
    if (d->name.len && !is_word(d->name.ptr[0])) return "operator function";
    if (dcl_is_in_code(d)) return "local function";
    if (!d->parent || d->parent->kind == DCL_MODULE) return "global function";
    if (!(d->flags & DCL_F_STATIC)) return "instance method";
    return d->ast && (d->ast->mods & MOD_CLASS) ? "class method" : "static method";
}

const char *ty_say_name(OneCx *cx, const Dcl *d) {
    const DclParam *params;
    uint32_t count;
    if (!dcl_params(cx, d, &params, &count)) count = 0;
    bool labels = d->kind == DCL_INIT || d->kind == DCL_SUBSCRIPT;
    for (uint32_t i = 0; i < count; i++) labels |= params[i].label.len != 0;
    OneText out = {.arena = cx->arena};
    one_text(&out, "%.*s%s", (int)d->name.len, d->name.ptr, labels ? "(" : "");
    for (uint32_t i = 0; labels && i < count; i++) one_text(&out, "%.*s:", params[i].label.len ? (int)params[i].label.len : 1, params[i].label.len ? params[i].label.ptr : "_");
    if (labels) one_text(&out, ")");
    return out.items;
}
