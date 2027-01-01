/*
 * sym_old.c: the mangling from before Swift 5. The Objective-C runtime still knows classes by it: _TtC1M3Box,
 * _TtCV1M5Outer5Inner, _TtCE1MSS5Inner, _TtCF1M4makeFT_P_L_3Box. All rules are measured on the stock compiler
 * (tests/one/P33/old_names.swift).
 *
 * The kind comes first, then the context, then the name. What it has said before, a module or a type, is a number. It cannot
 * say what is generic, isolated or sendable: such a name is not known.
 */
#include "sym_priv.h"

#include "sdk_image.h"

#include <string.h>

typedef struct Old {
    OneCx *cx;
    OneText out;
    ONE_VEC(const Dcl *) said;
    bool generic;                  /* parameters are left out */
    bool bad;
} Old;

static void put(Old *o, const char *text) { one_text(&o->out, "%s", text); }

static void put_index(Old *o, uint32_t i) {
    if (i) one_text(&o->out, "%u", i - 1u);
    put(o, "_");
}

static void put_ident(Old *o, StrView s) {
    for (uint32_t i = 0; i < s.len; i++)
        if ((unsigned char)s.ptr[i] >= 0x80) o->bad = true;
    if (!s.len) o->bad = true;
    one_text(&o->out, "%u", s.len);
    one_text_sv(&o->out, s);
}

static bool said_before(Old *o, const Dcl *d) {
    for (uint32_t i = 0; i < o->said.count; i++) {
        if (o->said.items[i] != d) continue;
        put(o, "S");
        put_index(o, i);
        return true;
    }
    return false;
}

static void say(Old *o, const Dcl *d) { *ONE_PUSH(o->cx->scratch, &o->said) = d; }

static void put_module(Old *o, const Dcl *module) {
    const char *name = dcl_module_abi_name(o->cx, module);
    if (!name) {
        o->bad = true;
    } else if (strcmp(name, "Swift") == 0) {
        put(o, "s");
        if (!o->generic && module != dcl_module(o->cx, sv_from_cstr("Swift")) &&
            module != dcl_module(o->cx, sv_from_cstr("_Concurrency"))) o->bad = true;     /* others that are written so: not measured */
    } else if (!said_before(o, module)) {
        put_ident(o, sv_from_cstr(name));
        say(o, module);
    }
}

static void put_context(Old *o, const Dcl *d);
static void put_type(Old *o, const Ty *t);

/* The types that had two letters then as well. */
static const char *standard(OneCx *cx, const Dcl *type) {
    static const char *const kSame[] = {"SP", "SQ", "SR", "SS", "SV", "Sa", "Sb", "Sd", "Sf", "Si", "Sp", "Sq", "Sr", "Su", "Sv"};
    const char *s = sym_standard(cx, type);
    for (size_t i = 0; s && i < sizeof(kSame) / sizeof(*kSame); i++)
        if (strcmp(s, kSame[i]) == 0) return s;
    return NULL;
}

/* The text that tells private declarations of files apart, or the number of a local one, and the name. */
static void put_name(Old *o, const Dcl *d) {
    const char *text = dcl_discriminator(o->cx, d);
    if (dcl_is_in_code(d)) {
        put(o, "L");
        put_index(o, dcl_local_index(o->cx, d));
    } else if (text) {
        put(o, "P");
        put_ident(o, sv_from_cstr(text));
    }
    put_ident(o, d->name);
}

/* A struct, enum or class. Its parameters are not said: a class that has some is not known by such a name. */
static void put_nominal(Old *o, const Dcl *d) {
    const char *letters = standard(o->cx, d);
    if (letters) {
        put(o, letters);
        return;
    }
    if (said_before(o, d)) return;
    if (dcl_foreign(o->cx, d)) {
        SymForeign f;
        if (!sym_foreign_type(o->cx, d, &f) || strcmp(f.module, "So") != 0 || strlen(f.kind) != 1u) {
            o->bad = true;
            return;
        }
        one_text(&o->out, "%sSo", f.kind);
        put_ident(o, sv_from_cstr(f.name));
    } else {
        put(o, d->kind == DCL_STRUCT ? "V" : d->kind == DCL_ENUM ? "O" : "C");
        put_context(o, d);
        put_name(o, d);
    }
    say(o, d);
}

static void put_protocol(Old *o, const Dcl *p) {
    if (said_before(o, p)) return;
    if (dcl_foreign(o->cx, p)) {
        o->bad = true;
        return;
    }
    put_context(o, p);
    put_name(o, p);
    say(o, p);
}

/* ---- Types ---- */

static bool is_plain(const TyParam *p) {
    return (p->own == TY_OWN_DEFAULT || p->own == TY_OWN_INOUT) && !p->sending && !p->isolated && !p->autoclosure;
}

/* One parameter without a label stands alone, unless it is a tuple, which would be taken for the list. */
static void put_params(Old *o, const TyFunc *f, const DclParam *names) {
    const TyParam *only = f->param_count == 1u ? &f->params[0] : NULL;
    const bool alone = only && !(names && names[0].label.len) && !only->variadic && !ty_is(only->type, TY_TUPLE);
    const bool variadic = f->param_count && f->params[f->param_count - 1u].variadic;
    if (!alone) put(o, variadic ? "t" : "T");
    for (uint32_t i = 0; i < f->param_count; i++) {
        const TyParam *p = &f->params[i];
        if (!is_plain(p) || (p->variadic && i + 1u < f->param_count)) o->bad = true;
        if (names && names[i].label.len) put_ident(o, names[i].label);
        if (p->own == TY_OWN_INOUT) put(o, "R");
        put_type(o, p->type);
    }
    if (!alone) put(o, "_");
}

static void put_func_type(Old *o, const TyFunc *f, const DclParam *names) {
    if (f->rep != TY_REP_THICK || f->iso != TY_ISO_NONE || f->sending_result) o->bad = true;
    put(o, f->thrown ? "Fz" : "F");
    put_params(o, f, names);
    put_type(o, f->result);
}

static void put_existential(Old *o, const Ty *t) {
    if (t->as.exist.superclass || t->as.exist.req_count) o->bad = true;
    put(o, "P");
    for (uint32_t i = 0; i < t->as.exist.proto_count; i++) put_protocol(o, t->as.exist.protos[i]);
    if (t->as.exist.any_object) put(o, "s9AnyObject");
    put(o, "_");
}

static void put_type(Old *o, const Ty *t) {
    if (!ty_known(t) || o->bad) {
        o->bad = true;
        return;
    }
    switch (t->kind) {
    case TY_NOMINAL: {
        const Dcl *d = t->as.nominal.decl;
        const GenSig *outer = NULL;
        if (!t->as.nominal.arg_count) {
            put_nominal(o, d);
            return;
        }
        if (!d->parent || (d->parent->kind != DCL_MODULE && (!dcl_sig(o->cx, d->parent, &outer) || outer))) o->bad = true;
        put(o, "G");
        put_nominal(o, d);
        for (uint32_t i = 0; i < t->as.nominal.arg_count; i++) put_type(o, t->as.nominal.args[i]);
        put(o, "_");
        return;
    }
    case TY_TUPLE:
        put(o, "T");
        for (uint32_t i = 0; i < t->as.tuple.count; i++) {
            if (t->as.tuple.elems[i].label.len) put_ident(o, t->as.tuple.elems[i].label);
            put_type(o, t->as.tuple.elems[i].type);
        }
        put(o, "_");
        return;
    case TY_FUNC: put_func_type(o, &t->as.func, NULL); return;
    case TY_EXIST: put_existential(o, t); return;
    case TY_METATYPE:
        put(o, "M");
        put_type(o, t->as.inner);
        return;
    case TY_EXIST_META:
        put(o, "PM");
        put_type(o, t->as.inner);
        return;
    default: o->bad = true; return;
    }
}

/* ---- Code ---- */

static void put_function(Old *o, const Dcl *d);

static void put_code(Old *o, const TtBody *closure, const Dcl *d) {
    if (closure) {
        const TtBody *around;
        const Dcl *of;
        sym_place_of(o->cx, closure->outer, &around, &of);
        put(o, "F");
        put_code(o, around, of);
        put(o, closure->autoclosure ? "u" : "U");
        put_index(o, closure->number);
        put_type(o, closure->type);
    } else if (d->kind == DCL_MODULE) {
        put_module(o, d);
    } else if (d->kind == DCL_VAR) {
        put(o, d->flags & DCL_F_STATIC ? "IZv" : "Iv");
        put_context(o, d);
        put_name(o, d);
        put_type(o, sym_type_of(o->cx, d));
        put(o, "i");
    } else if (d->kind == DCL_PARAM) {
        put(o, "I");
        put_function(o, d->parent);
        put(o, "A");
        put_index(o, d->sub);
    } else {
        put_function(o, d);
    }
}

static void put_function(Old *o, const Dcl *d) {
    const Dcl *s = sym_storage_of(d);
    const Ty *type = d->kind == DCL_DEINIT ? NULL : sym_type_of(o->cx, s);
    const DclParam *params = NULL;
    uint32_t count = 0;
    put(o, (d->flags | s->flags) & DCL_F_STATIC && d->kind != DCL_INIT ? "ZF" : "F");
    put_context(o, s);
    switch (d->kind) {
    case DCL_DEINIT: put(o, "d"); return;
    case DCL_INIT:
        if (dcl_discriminator(o->cx, d)) o->bad = true;
        put(o, "c");
        break;
    case DCL_FUNC:
        /* an operator says where it stands */
        if (d->name.len && !(d->name.ptr[0] == '_' || (d->name.ptr[0] | 32) - 'a' + 0u < 26u)) o->bad = true;
        put_name(o, d);
        break;
    case DCL_ACCESSOR:
        if (d->acc != DCL_GET && d->acc != DCL_SET) o->bad = true;
        put(o, d->acc == DCL_GET ? "g" : "s");
        if (s->kind == DCL_SUBSCRIPT) put(o, "9subscript");
        else put_name(o, s);
        if (s->kind == DCL_SUBSCRIPT && dcl_discriminator(o->cx, s)) o->bad = true;
        break;
    default: o->bad = true; return;
    }
    if (s->kind == DCL_VAR) {
        put_type(o, type);
        return;
    }
    if (!ty_is(type, TY_FUNC) || !dcl_params(o->cx, s, &params, &count) || count != type->as.func.param_count) o->bad = true;
    else put_func_type(o, &type->as.func, params);
}

/* What is around `d`. */
static void put_context(Old *o, const Dcl *d) {
    const Dcl *p = d->parent;
    const GenSig *sig = NULL;
    if (!p) {
        o->bad = true;
    } else if (dcl_is_in_code(d)) {
        const TtBody *body = NULL, *closure = NULL;
        if (!dcl_body_around(o->cx, d, &body)) o->bad = true;
        if (body) sym_place_of(o->cx, body, &closure, &p);
        put_code(o, closure, p);
    } else if (p->kind == DCL_MODULE) {
        put_module(o, p);
    } else if (p->kind == DCL_EXTENSION) {
        const Dcl *type = dcl_nominal(o->cx, p);
        if (!type || type->kind == DCL_PROTOCOL || !dcl_sig(o->cx, p, &sig) || (sig && !o->generic)) {
            o->bad = true;
            return;
        }
        if (dcl_foreign(o->cx, type) || dcl_module_of(type) != dcl_module_of(p)) {
            put(o, sig ? "e" : "E");
            put_module(o, dcl_module_of(p));
        }
        put_nominal(o, type);
    } else if (dcl_is_type(p) && dcl_sig(o->cx, p, &sig) && (!sig || o->generic)) {
        put_nominal(o, p);
    } else {
        o->bad = true;
    }
}

const char *sym_old_class(OneCx *cx, const Dcl *cls, bool generic) {
    Old o = {.cx = cx, .out = {.arena = cx->arena}, .generic = generic};
    const GenSig *sig;
    if (!dcl_sig(cx, cls, &sig) || (sig && !generic)) return NULL;
    put(&o, "_Tt");
    put_nominal(&o, cls);
    return o.bad ? NULL : o.out.items;
}
