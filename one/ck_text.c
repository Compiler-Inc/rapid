/* ck_text.c: how messages name types and declarations: as a program writes them, without modules. */
#include "ck.h"
#include "dcl_in.h"

#include <string.h>

static void put(OneCx *cx, OneText *out, const Ty *t);

/* Arguments are listed with the outermost context first: `Outer<Int>.Inner<String>`. Returns how many `d` and what is
 * around it took. */
static uint32_t put_nominal(OneCx *cx, OneText *out, const Dcl *d, const Ty *const *args, uint32_t count) {
    uint32_t used = 0;
    const Dcl *outer = d->parent;
    if (outer && outer->kind == DCL_EXTENSION) outer = dcl_rec(outer)->body->nominal;
    if (outer && dcl_is_type(outer)) {
        used = put_nominal(cx, out, outer, args, count);
        one_text(out, ".");
    }
    one_text_sv(out, d->name);
    AstGenericClause own;
    AstWhereClause where;
    uint32_t mine = dcl_own_generics(d, &own, &where) ? own.param_count : count - used;
    if (mine > count - used) mine = count - used;
    for (uint32_t i = 0; i < mine; i++) {
        one_text(out, i ? ", " : "<");
        put(cx, out, args[used + i]);
    }
    if (mine) one_text(out, ">");
    return used + mine;
}

/* `(any P)?`, `((Int) -> Int)?` */
static void put_part(OneCx *cx, OneText *out, const Ty *t) {
    const bool wrap = t->kind == TY_FUNC || (t->kind == TY_EXIST && (t->as.exist.proto_count || t->as.exist.inverses));
    if (wrap) one_text(out, "(");
    put(cx, out, t);
    if (wrap) one_text(out, ")");
}

static void put_func(OneCx *cx, OneText *out, const TyFunc *f) {
    static const char *const owns[] = {"", "borrowing ", "consuming ", "inout ", "__shared "};
    if (f->sendable) one_text(out, "@Sendable ");
    if (f->rep == TY_REP_C) one_text(out, "@convention(c) ");
    if (f->rep == TY_REP_BLOCK) one_text(out, "@convention(block) ");
    if (f->iso == TY_ISO_GLOBAL_ACTOR && f->global_actor) {
        one_text(out, "@");
        put(cx, out, f->global_actor);
        one_text(out, " ");
    }
    one_text(out, "(");
    for (uint32_t i = 0; i < f->param_count; i++) {
        const TyParam *p = &f->params[i];
        if (i) one_text(out, ", ");
        one_text(out, "%s%s%s", p->autoclosure ? "@autoclosure " : "", p->sending ? "sending " : "", owns[p->own]);
        if (p->type->kind == TY_FUNC && p->type->as.func.escaping && !p->variadic) one_text(out, "@escaping ");
        put(cx, out, p->type);
        if (p->variadic) one_text(out, "...");
    }
    one_text(out, ")%s", f->async ? " async" : "");
    if (f->thrown && ty_is(f->thrown, TY_EXIST)) one_text(out, " throws");
    else if (f->thrown) {
        one_text(out, " throws(");
        put(cx, out, f->thrown);
        one_text(out, ")");
    }
    one_text(out, " -> ");
    put(cx, out, f->result);
}

static void put_exist(OneCx *cx, OneText *out, const Ty *t) {
    uint32_t n = 0;
    if (t->as.exist.proto_count) one_text(out, "any ");
    if (t->as.exist.superclass) {
        put(cx, out, t->as.exist.superclass);
        n++;
    }
    for (uint32_t i = 0; i < t->as.exist.proto_count; i++, n++) {
        if (n) one_text(out, " & ");
        one_text_sv(out, t->as.exist.protos[i]->name);
    }
    if (!n) one_text(out, t->as.exist.any_object ? "AnyObject" : "Any");
}

static void put(OneCx *cx, OneText *out, const Ty *t) {
    const Ty *inner = t ? ty_wrapped(cx, t) : NULL;
    if (inner) {
        put_part(cx, out, inner);
        one_text(out, "?");
        return;
    }
    switch (t ? t->kind : TY_UNKNOWN) {
        case TY_NOMINAL: {
            const Dcl *d = t->as.nominal.decl;
            const Ty *const *args = t->as.nominal.args;
            if (dcl_is_known(cx, d, DCL_K_ARRAY) && t->as.nominal.arg_count == 1) {
                one_text(out, "[");
                put(cx, out, args[0]);
                one_text(out, "]");
            } else if (dcl_is_known(cx, d, DCL_K_DICTIONARY) && t->as.nominal.arg_count == 2) {
                one_text(out, "[");
                put(cx, out, args[0]);
                one_text(out, " : ");
                put(cx, out, args[1]);
                one_text(out, "]");
            } else {
                (void)put_nominal(cx, out, d, args, t->as.nominal.arg_count);
            }
            return;
        }
        case TY_TUPLE:
            one_text(out, "(");
            for (uint32_t i = 0; i < t->as.tuple.count; i++) {
                const TyElem *e = &t->as.tuple.elems[i];
                if (i) one_text(out, ", ");
                if (e->label.len) one_text(out, "%.*s: ", (int)e->label.len, e->label.ptr);
                put(cx, out, e->type);
            }
            one_text(out, ")");
            return;
        case TY_FUNC: put_func(cx, out, &t->as.func); return;
        case TY_METATYPE: put_part(cx, out, t->as.inner); one_text(out, ".Type"); return;
        case TY_EXIST:
            if (t->as.exist.req_count || t->as.exist.inverses) break;
            put_exist(cx, out, t);
            return;
        case TY_SELF: one_text(out, "Self"); return;
        default: break;
    }
    ty_print(out, t);
}

const char *ck_type_text(OneCx *cx, const Ty *t) {
    OneText out = {.arena = cx->arena};
    put(cx, &out, t);
    return out.items ? out.items : "";
}

const char *ck_name(OneCx *cx, const Dcl *d) {
    const char *full = dcl_full_name(cx, d);
    const Dcl *outer = d->parent;
    if (outer && outer->kind == DCL_EXTENSION) outer = dcl_rec(outer)->body->nominal;
    const char *around = outer ? dcl_full_name(cx, outer) : "";
    const size_t size = strlen(around);
    return size && !strncmp(full, around, size) && full[size] == '.' ? full + size + 1 : full;
}
