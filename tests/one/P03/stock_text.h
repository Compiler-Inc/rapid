/* stock_text.h: our types in the spelling of swift-demangle, which is what the stock dump has. */
#ifndef RAPIDC_ONE_P03_STOCK_TEXT_H
#define RAPIDC_ONE_P03_STOCK_TEXT_H

#include "dcl_in.h"

typedef struct Speller { OneCx *cx; OneText *out; } Speller;

static inline void spell(Speller *s, const Ty *t);

/* A for (0, 0), B1 for (1, 1). */
static inline void spell_param(OneText *out, uint32_t depth, uint32_t index) {
    do {
        one_text(out, "%c", (char)('A' + index % 26));
        index /= 26;
    } while (index);
    if (depth) one_text(out, "%u", depth);
}

static inline void spell_module(OneCx *cx, OneText *out, const Dcl *d) {
    const Dcl *m = dcl_module_of(d);
    const char *name = dcl_module_abi_name(cx, m);
    const bool from_header = (d->flags & DCL_F_OBJC) && d->image && (dcl_is_type(d) || d->kind == DCL_PROTOCOL);
    if (from_header) one_text(out, "__C");
    else if (name) one_text(out, "%s", name);
    else one_text_sv(out, m->name);
}

/* Each type in the path gets its own arguments. */
static inline void spell_nominal(Speller *s, const Dcl *d, const Ty *const *args, uint32_t count) {
    const Dcl *around = d->parent;
    const GenSig *outer = NULL;
    if (around && around->kind == DCL_EXTENSION) {
        const Dcl *type = dcl_nominal(s->cx, d);
        const bool foreign = type && dcl_module_of(type) != dcl_module_of(d);
        if (foreign) {
            one_text(s->out, "(extension in ");
            one_text_sv(s->out, dcl_module_of(d)->name);
            one_text(s->out, "):");
        }
        around = type;
    }
    uint32_t before = 0;
    if (around && around->kind != DCL_MODULE && (dcl_is_type(around) || around->kind == DCL_PROTOCOL)) {
        if (dcl_sig(s->cx, around, &outer) && outer) before = outer->param_count;
        if (before > count) before = count;
        spell_nominal(s, around, args, before);
    } else {
        spell_module(s->cx, s->out, d);
    }
    const char *file = d->access <= DCL_FILEPRIVATE && !d->image ? dcl_discriminator(s->cx, d) : NULL;
    one_text(s->out, file ? ".(" : ".");
    if (d->image && sv_eq_cstr(d->name, "NSObjectProtocol")) one_text(s->out, "NSObject");        /* its name in C */
    else one_text_sv(s->out, d->name);
    if (file) one_text(s->out, " in %s)", file);
    for (uint32_t i = before; i < count; i++) {
        one_text(s->out, i == before ? "<" : ", ");
        spell(s, args[i]);
    }
    if (count > before) one_text(s->out, ">");
}

static inline void spell_func(Speller *s, const TyFunc *f) {
    if (f->global_actor) {
        one_text(s->out, "@");
        spell(s, f->global_actor);
        one_text(s->out, " ");
    }
    if (f->iso == TY_ISO_ERASED) one_text(s->out, "@isolated(any) ");
    if (f->sendable) one_text(s->out, "@Sendable ");
    one_text(s->out, "(");
    for (uint32_t i = 0; i < f->param_count; i++) {
        const TyParam *p = &f->params[i];
        if (i) one_text(s->out, ", ");
        if (p->isolated) one_text(s->out, "isolated ");
        if (p->sending) one_text(s->out, "sending ");
        if (p->own == TY_OWN_INOUT) one_text(s->out, "inout ");
        if (p->own == TY_OWN_CONSUMING) one_text(s->out, "__owned ");
        if (p->autoclosure) one_text(s->out, "@autoclosure ");
        spell(s, p->type);
        if (p->variadic) one_text(s->out, "...");
    }
    one_text(s->out, ")");
    if (f->async) one_text(s->out, " async");
    if (f->thrown) {
        one_text(s->out, " throws");
        const Dcl *error = dcl_known(s->cx, DCL_K_ERROR);
        if (!(f->thrown->kind == TY_EXIST && f->thrown->as.exist.proto_count == 1 && f->thrown->as.exist.protos[0] == error)) {
            one_text(s->out, "(");
            spell(s, f->thrown);
            one_text(s->out, ")");
        }
    }
    one_text(s->out, " -> ");
    if (f->sending_result) one_text(s->out, "sending ");
    spell(s, f->result);
}

/* `P & AnyObject`: the type also says it where a protocol or the class implies it, stock does not. */
static inline bool says_any_object(const Ty *t) {
    if (!t->as.exist.any_object || t->as.exist.superclass) return false;
    for (uint32_t i = 0; i < t->as.exist.proto_count; i++) {
        if (t->as.exist.protos[i]->flags & DCL_F_CLASS_BOUND) return false;
    }
    return true;
}

/* What stands in parentheses in front of `?` and in the metatype of the type itself. */
static inline bool in_parens(const Ty *t) {
    if (t->kind != TY_EXIST) return t->kind == TY_FUNC;
    return t->as.exist.req_count || t->as.exist.proto_count + (t->as.exist.superclass != NULL) + says_any_object(t) > 1;
}

static inline void spell_in_parens(Speller *s, const Ty *t) {
    const bool wrap = in_parens(t);
    if (wrap) one_text(s->out, "(");
    spell(s, t);
    if (wrap) one_text(s->out, ")");
}

static inline void spell_exist(Speller *s, const Ty *t) {
    uint32_t n = 0;
    if (t->as.exist.req_count) one_text(s->out, "any ");
    if (t->as.exist.superclass) {
        spell(s, t->as.exist.superclass);
        n++;
    }
    for (uint32_t i = 0; i < t->as.exist.proto_count; i++) {
        if (n++) one_text(s->out, " & ");
        spell_nominal(s, t->as.exist.protos[i], NULL, 0);
    }
    if (says_any_object(t)) one_text(s->out, n++ ? " & Swift.AnyObject" : "Swift.AnyObject");
    if (!n) one_text(s->out, "Any");
    for (uint32_t i = 0; i < t->as.exist.req_count; i++) {
        one_text(s->out, i ? ", " : "<");
        const Ty *member = t->as.exist.reqs[i].subject;               /* PARAM(0,0).Name */
        one_text(s->out, "Self.");
        spell_nominal(s, member->as.assoc.assoc->parent, NULL, 0);
        one_text(s->out, ".");
        one_text_sv(s->out, member->as.assoc.assoc->name);
        one_text(s->out, " == ");
        spell(s, t->as.exist.reqs[i].type);
    }
    if (t->as.exist.req_count) one_text(s->out, ">");
}

static inline void spell(Speller *s, const Ty *t) {
    OneText *out = s->out;
    switch (t->kind) {
        case TY_BUILTIN:
            one_text(out, "Builtin.");
            one_text_sv(out, t->as.builtin);
            return;
        case TY_NOMINAL: {
            const Dcl *d = t->as.nominal.decl;
            const Ty *const *a = t->as.nominal.args;
            if (d == dcl_known(s->cx, DCL_K_OPTIONAL)) {
                spell_in_parens(s, a[0]);
                one_text(out, "?");
            } else if (d == dcl_known(s->cx, DCL_K_ARRAY)) {
                one_text(out, "[");
                spell(s, a[0]);
                one_text(out, "]");
            } else if (d == dcl_known(s->cx, DCL_K_DICTIONARY)) {
                one_text(out, "[");
                spell(s, a[0]);
                one_text(out, " : ");
                spell(s, a[1]);
                one_text(out, "]");
            } else {
                spell_nominal(s, d, a, t->as.nominal.arg_count);
            }
            return;
        }
        case TY_TUPLE:
            one_text(out, "(");
            for (uint32_t i = 0; i < t->as.tuple.count; i++) {
                if (i) one_text(out, ", ");
                if (t->as.tuple.elems[i].label.len) {
                    one_text_sv(out, t->as.tuple.elems[i].label);
                    one_text(out, ": ");
                }
                spell(s, t->as.tuple.elems[i].type);
            }
            one_text(out, ")");
            return;
        case TY_FUNC: spell_func(s, &t->as.func); return;
        case TY_METATYPE:
            spell_in_parens(s, t->as.inner);
            one_text(out, t->as.inner->kind == TY_EXIST && !t->as.inner->as.exist.req_count ? ".Protocol" : ".Type");
            return;
        case TY_EXIST_META:
            spell(s, t->as.inner);
            one_text(out, ".Type");
            return;
        case TY_EXIST: spell_exist(s, t); return;
        case TY_PARAM: spell_param(out, t->as.param.depth, t->as.param.index); return;
        case TY_ASSOC:
            spell(s, t->as.assoc.base);
            one_text(out, ".");
            spell_nominal(s, t->as.assoc.assoc->parent, NULL, 0);
            one_text(out, ".");
            one_text_sv(out, t->as.assoc.assoc->name);
            return;
        case TY_SELF: one_text(out, "Self"); return;
        case TY_OPAQUE: one_text(out, "some"); return;
        case TY_PACK_EXPANSION:
            one_text(out, "repeat ");
            spell(s, t->as.inner);
            return;
        case TY_PACK:
            one_text(out, "Pack{");
            for (uint32_t i = 0; i < t->as.pack.count; i++) {
                if (i) one_text(out, ", ");
                spell(s, t->as.pack.elems[i]);
            }
            one_text(out, "}");
            return;
        default: one_text(out, "?"); return;
    }
}

#endif /* RAPIDC_ONE_P03_STOCK_TEXT_H */
