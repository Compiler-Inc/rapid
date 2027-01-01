/*
 * ty_text.c: the text form of types, signatures, substitutions and conformances: printing and reading. ty.h describes it.
 */
#include "ty_table.h"
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

/* ---- Printing: names ---- */

static bool word_char(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' ||
           (unsigned char)c >= 0x80;
}

static bool plain_word(StrView s) {
    if (!s.len || (s.ptr[0] >= '0' && s.ptr[0] <= '9')) return false;
    for (uint32_t i = 0; i < s.len; i++)
        if (!word_char(s.ptr[i])) return false;
    return true;
}

/* `.Type` behind a type means its metatype, so a nested type of that name is set in backticks. */
static void put_word(OneText *out, StrView s, bool nested) {
    bool quoted = !plain_word(s) || (nested && (sv_eq_cstr(s, "Type") || sv_eq_cstr(s, "Protocol")));
    if (quoted) one_text(out, "`");
    one_text_sv(out, s);
    if (quoted) one_text(out, "`");
}

static void put_args(OneText *out, const Ty *const *args, uint32_t count) {
    if (!count) return;
    for (uint32_t i = 0; i < count; i++) {
        one_text(out, i ? ", " : "<");
        ty_print(out, args[i]);
    }
    one_text(out, ">");
}

/* Arguments stand at the level that declares the parameters, if the names tell which one that is. */
static void put_name(OneText *out, const TyTable *table, const Dcl *d, const Ty *const *args, uint32_t arg_count) {
    const TyName *n = ty_name_known(table, d);
    if (!n || n->full) {
        one_text(out, "%s", n ? n->full : "_");
        put_args(out, args, arg_count);
        return;
    }
    bool levels = n->param_count == arg_count;
    for (uint32_t i = 0; i < n->part_count; i++) {
        if (i) one_text(out, ".");
        put_word(out, n->parts[i].name, i > 0);
        if (!levels) continue;
        put_args(out, args, n->parts[i].own_params);
        args += n->parts[i].own_params;
    }
    if (!levels) put_args(out, args, arg_count);
}

/* ---- Printing: types ---- */

/* What `.Type` could not follow directly. */
static bool needs_parens(const Ty *t) {
    switch (t->kind) {
    case TY_FUNC: case TY_LFUNC: case TY_EXIST: case TY_PACK_EXPANSION: case TY_REF: case TY_SELF: case TY_ERROR_BOX:
    case TY_BLOCK_STORAGE:
        return true;
    case TY_METATYPE: case TY_EXIST_META: return t->meta != TY_META_NONE;
    case TY_PARAM: return t->as.param.is_pack;
    default: return false;
    }
}

static void put_inner(OneText *out, const Ty *t) {
    bool parens = needs_parens(t);
    if (parens) one_text(out, "(");
    ty_print(out, t);
    if (parens) one_text(out, ")");
}

static void put_param(OneText *out, const Ty *t, bool each) {
    one_text(out, "%s$%u_%u", each && t->as.param.is_pack ? "each " : "", t->as.param.depth, t->as.param.index);
}

/* `each` false: at the top of a requirement, where the parameter list has said it already. */
static void put_assoc(OneText *out, const Ty *t, bool each) {
    const Ty *base = t->as.assoc.base;
    if (base->kind == TY_ASSOC) put_assoc(out, base, each);
    else if (base->kind == TY_PARAM && !each) put_param(out, base, false);
    else put_inner(out, base);
    one_text(out, ".[");
    put_name(out, ty_table_of(t), t->as.assoc.assoc->parent, NULL, 0);
    one_text(out, "]");
    put_word(out, t->as.assoc.assoc->name, false);
}

static void put_dependent(OneText *out, const Ty *t) {
    if (t->kind == TY_PARAM) put_param(out, t, false);
    else if (t->kind == TY_ASSOC) put_assoc(out, t, false);
    else ty_print(out, t);
}

static void put_tuple(OneText *out, const Ty *t) {
    one_text(out, "(");
    for (uint32_t i = 0; i < t->as.tuple.count; i++) {
        if (i) one_text(out, ", ");
        if (t->as.tuple.elems[i].label.len) {
            put_word(out, t->as.tuple.elems[i].label, false);
            one_text(out, ": ");
        }
        ty_print(out, t->as.tuple.elems[i].type);
    }
    one_text(out, ")");
}

static void put_func_marks(OneText *out, const TyFunc *f) {
    static const char *const reps[] = {"", "@formal(thin) ", "@formal(c) ", "@formal(block) "};
    if (f->iso == TY_ISO_GLOBAL_ACTOR) {
        one_text(out, "@");
        ty_print(out, f->global_actor);
        one_text(out, " ");
    }
    if (f->iso == TY_ISO_ERASED) one_text(out, "@isolated(any) ");
    if (f->iso == TY_ISO_CALLER) one_text(out, "nonisolated(nonsending) ");
    one_text(out, "%s%s%s", reps[f->rep], f->escaping ? "" : "@noescape ", f->sendable ? "@Sendable " : "");
}

static void put_func_param(OneText *out, const TyParam *p) {
    static const char *const owns[] = {"", "borrowing ", "consuming ", "inout ", "__shared "};
    one_text(out, "%s%s%s%s", p->isolated ? "isolated " : "", p->sending ? "sending " : "",
             p->autoclosure ? "@autoclosure " : "", owns[p->own]);
    if (!p->variadic) {
        ty_print(out, p->type);
        return;
    }
    put_inner(out, p->type);
    one_text(out, "...");
}

static bool is_any_error(const Ty *t) {
    const TyName *n = t->kind == TY_EXIST && t->as.exist.proto_count == 1 && !t->as.exist.superclass
                          ? ty_name_known(ty_table_of(t), t->as.exist.protos[0]) : NULL;
    return n && !n->full && n->part_count == 2 && sv_eq_cstr(n->parts[0].name, "Swift") &&
           sv_eq_cstr(n->parts[1].name, "Error");
}

static void put_func(OneText *out, const TyFunc *f) {
    put_func_marks(out, f);
    one_text(out, "(");
    for (uint32_t i = 0; i < f->param_count; i++) {
        if (i) one_text(out, ", ");
        put_func_param(out, &f->params[i]);
    }
    one_text(out, ")%s", f->async ? " async" : "");
    if (f->thrown) one_text(out, " throws");
    if (f->thrown && !is_any_error(f->thrown)) {
        one_text(out, "(");
        ty_print(out, f->thrown);
        one_text(out, ")");
    }
    one_text(out, " -> %s", f->sending_result ? "sending " : "");
    ty_print(out, f->result);
}

/* ---- Printing: existentials ---- */

static const GenReq *primary_req(const Ty *t, const Dcl *assoc) {
    for (uint32_t i = 0; i < t->as.exist.req_count; i++) {
        const Ty *s = t->as.exist.reqs[i].subject;
        if (s->as.assoc.assoc == assoc && s->as.assoc.base->kind == TY_PARAM) return &t->as.exist.reqs[i];
    }
    return NULL;
}

/* `any P<Int>`: only if all primary associated types are given. */
static bool put_primary(OneText *out, const Ty *t, const TyName *n) {
    if (!n || !n->primary_count || !n->primary_roots) return false;
    for (uint32_t i = 0; i < n->primary_count; i++)
        if (!primary_req(t, n->primary_roots[i])) return false;
    for (uint32_t i = 0; i < n->primary_count; i++) {
        one_text(out, i ? ", " : "<");
        ty_print(out, primary_req(t, n->primary_roots[i])->type);
    }
    one_text(out, ">");
    return true;
}

static bool is_primary(const Ty *t, const GenReq *r) {
    if (r->subject->as.assoc.base->kind != TY_PARAM) return false;
    for (uint32_t i = 0; i < t->as.exist.proto_count; i++) {
        const TyName *n = ty_name_known(ty_table_of(t), t->as.exist.protos[i]);
        bool all = n && n->primary_roots, here = false;
        for (uint32_t k = 0; all && k < n->primary_count; k++) {
            all = primary_req(t, n->primary_roots[k]) != NULL;
            here |= n->primary_roots[k] == r->subject->as.assoc.assoc;
        }
        if (all && here) return true;
    }
    return false;
}

/* The requirement without its `$0_0`. */
static void put_other_reqs(OneText *out, const Ty *t) {
    bool any = false;
    for (uint32_t i = 0; i < t->as.exist.req_count; i++) {
        const GenReq *r = &t->as.exist.reqs[i];
        if (is_primary(t, r)) continue;
        OneText subject = {.arena = out->arena};
        put_dependent(&subject, r->subject);
        one_text(out, "%s%s == ", any ? ", " : "<", subject.items + strlen("$0_0"));
        ty_print(out, r->type);
        any = true;
    }
    if (any) one_text(out, ">");
}

/* `A & B`; returns the number of parts. */
static uint32_t put_composition(OneText *out, const Ty *t) {
    const TyTable *table = ty_table_of(t);
    uint32_t n = 0;
    bool implied = t->as.exist.superclass != NULL;
    if (t->as.exist.superclass) {
        ty_print(out, t->as.exist.superclass);
        n++;
    }
    for (uint32_t i = 0; i < t->as.exist.proto_count; i++, n++) {
        const TyName *name = ty_name_known(table, t->as.exist.protos[i]);
        if (n) one_text(out, " & ");
        put_name(out, table, t->as.exist.protos[i], NULL, 0);
        put_primary(out, t, name);
        implied |= name && name->class_bound;
    }
    put_other_reqs(out, t);
    if (t->as.exist.inverses & TY_NOT_COPYABLE) one_text(out, "%s~Copyable", n++ ? " & " : "");
    if (t->as.exist.inverses & TY_NOT_ESCAPABLE) one_text(out, "%s~Escapable", n++ ? " & " : "");
    if (t->as.exist.any_object && !implied) one_text(out, "%sAnyObject", n++ ? " & " : "");
    if (!n) one_text(out, "Any");
    return n ? n : 1;
}

static void put_exist(OneText *out, const Ty *t) {
    if (t->as.exist.proto_count || t->as.exist.inverses) one_text(out, "any ");
    put_composition(out, t);
}

static void put_exist_meta(OneText *out, const Ty *t) {
    if (t->as.inner->kind != TY_EXIST) {
        put_inner(out, t->as.inner);
        one_text(out, ".Type");
        return;
    }
    OneText parts = {.arena = out->arena};
    bool several = put_composition(&parts, t->as.inner) > 1;
    one_text(out, several ? "any (%s).Type" : "any %s.Type", parts.items);
}

/* ---- Printing: the rest ---- */

static void put_opaque(OneText *out, const Ty *t) {
    one_text(out, "@opaque(");
    put_name(out, ty_table_of(t), t->as.opaque.owner, NULL, 0);
    one_text(out, ", %u", t->as.opaque.index);
    if (t->as.opaque.subs) {
        one_text(out, ", ");
        ty_print_substs(out, t->as.opaque.subs);
    }
    one_text(out, ")");
}

static void put_marked(OneText *out, const char *mark, const Ty *t) {
    one_text(out, "%s ", mark);
    ty_print(out, t);
}

void ty_print(OneText *out, const Ty *t) {
    static const char *const metas[] = {"", "@thin ", "@thick ", "@objc_metatype "};
    static const char *const refs[] = {"@sil_weak", "@sil_unowned", "@sil_unmanaged"};
    if (!t) {
        one_text(out, "_");
        return;
    }
    switch (t->kind) {
    case TY_BUILTIN: one_text(out, "Builtin."); one_text_sv(out, t->as.builtin); break;
    case TY_NOMINAL:
        put_name(out, ty_table_of(t), t->as.nominal.decl, t->as.nominal.args, t->as.nominal.arg_count);
        break;
    case TY_TUPLE: put_tuple(out, t); break;
    case TY_FUNC: put_func(out, &t->as.func); break;
    case TY_LFUNC: ir_print_sig(out, t->as.lfunc); break;
    case TY_METATYPE: one_text(out, "%s", metas[t->meta]); put_inner(out, t->as.inner); one_text(out, ".Type"); break;
    case TY_EXIST: put_exist(out, t); break;
    case TY_EXIST_META: one_text(out, "%s", metas[t->meta]); put_exist_meta(out, t); break;
    case TY_PARAM: put_param(out, t, true); break;
    case TY_ASSOC: put_assoc(out, t, true); break;
    case TY_OPAQUE: put_opaque(out, t); break;
    case TY_OPENED: one_text(out, "@opened(%u, ", t->as.opened.id); ty_print(out, t->as.opened.exist); one_text(out, ")"); break;
    case TY_PACK:
        one_text(out, "Pack{");
        for (uint32_t i = 0; i < t->as.pack.count; i++) {
            if (i) one_text(out, ", ");
            ty_print(out, t->as.pack.elems[i]);
        }
        one_text(out, "}");
        break;
    case TY_PACK_EXPANSION: put_marked(out, "repeat", t->as.inner); break;
    case TY_SELF: put_marked(out, "@dynamic_self", t->as.inner); break;
    case TY_REF: put_marked(out, refs[t->as.ref.kind], t->as.ref.type); break;
    case TY_INTEGER: one_text(out, "%lld", (long long)t->as.integer); break;
    case TY_ERROR_BOX: put_marked(out, "@error_box", t->as.inner); break;
    case TY_PACK_ELEMENT:
        one_text(out, "@element(%u, ", t->as.pack_element.id);
        ty_print(out, t->as.pack_element.pack);
        one_text(out, ")");
        break;
    case TY_BLOCK_STORAGE: put_marked(out, "@block_storage", t->as.inner); break;
    case TY_UNKNOWN: case TY_KIND_COUNT: one_text(out, "_"); break;
    }
}

const char *ty_str(OneCx *cx, const Ty *t) {
    OneText out = {.arena = cx->arena};
    ty_print(&out, t);
    return out.items;
}

/* ---- Printing: signatures ---- */

static void put_sig_params(OneText *out, const GenSig *s) {
    for (uint32_t d = 0, p = 0; d < s->depth_count; d++)
        for (uint32_t i = 0; i < s->depth_counts[d]; i++, p++) {
            const GenParam *g = &s->params[p];
            one_text(out, "%s%s$%u_%u", p ? ", " : "", g->is_pack ? "each " : g->is_value ? "let " : "", d, i);
            if (g->not_copyable) one_text(out, ": ~Swift.Copyable");
            if (g->not_escapable) one_text(out, "%s~Swift.Escapable", g->not_copyable ? " & " : ": ");
        }
}

static void put_req(OneText *out, const TyTable *table, const GenReq *r) {
    put_dependent(out, r->subject);
    switch (r->kind) {
    case GEN_CONFORMS: one_text(out, ": "); put_name(out, table, r->proto, NULL, 0); break;
    case GEN_INVERSE: one_text(out, ": ~"); put_name(out, table, r->proto, NULL, 0); break;
    case GEN_SUPERCLASS: one_text(out, ": "); ty_print(out, r->type); break;
    case GEN_ANY_OBJECT: one_text(out, ": AnyObject"); break;
    case GEN_SAME_TYPE: one_text(out, " == "); put_dependent(out, r->type); break;
    case GEN_SAME_SHAPE: one_text(out, " ~ "); put_dependent(out, r->type); break;
    }
}

void ty_print_sig(OneText *out, const GenSig *sig) {
    one_text(out, "<");
    if (sig) {
        put_sig_params(out, sig);
        for (uint32_t i = 0; i < sig->req_count; i++) {
            one_text(out, i ? ", " : " where ");
            put_req(out, ((const TySigNode *)(const void *)sig)->table, &sig->reqs[i]);
        }
    }
    one_text(out, ">");
}

/* ---- Printing: substitutions and conformances ---- */

static const TyConfNode *conf_node(const Conf *c) { return (const TyConfNode *)(const void *)c; }

void ty_print_substs(OneText *out, const Substs *subs) {
    one_text(out, "<");
    bool plain = true;
    for (uint32_t i = 0; subs && i < subs->sig->param_count; i++) {
        if (i) one_text(out, ", ");
        ty_print(out, subs->types[i]);
    }
    for (uint32_t i = 0; subs && i < subs->sig->conf_count; i++) plain &= conf_node(subs->confs[i])->plain;
    for (uint32_t i = 0; !plain && i < subs->sig->conf_count; i++) {
        one_text(out, i ? ", " : " | ");
        ty_print_conf(out, subs->confs[i]);
    }
    one_text(out, ">");
}

void ty_print_conf(OneText *out, const Conf *c) {
    if (needs_parens(c->type) && c->type->kind != TY_EXIST && c->type->kind != TY_PARAM) put_inner(out, c->type);
    else ty_print(out, c->type);
    one_text(out, ": ");
    put_name(out, conf_node(c)->table, c->proto, NULL, 0);
    switch (c->kind) {
    case CONF_CONCRETE:
        if (conf_node(c)->plain) break;
        one_text(out, " module ");
        put_word(out, dcl_module_of(c->stated->where)->name, false);
        if (c->subs) one_text(out, " ");
        if (c->subs) ty_print_substs(out, c->subs);
        break;
    case CONF_ABSTRACT: one_text(out, " abstract"); break;
    case CONF_SELF: one_text(out, " self"); break;
    case CONF_BUILTIN: one_text(out, " builtin"); break;
    case CONF_MARKER: one_text(out, " marker"); break;
    case CONF_INHERITED:
        one_text(out, " inherited (");
        ty_print_conf(out, c->base);
        one_text(out, ")");
        break;
    case CONF_PACK:
        one_text(out, " pack (");
        for (uint32_t i = 0; i < c->elem_count; i++) {
            if (i) one_text(out, ", ");
            ty_print_conf(out, c->elems[i]);
        }
        one_text(out, ")");
        break;
    }
}

/* ---- Reading: words ---- */

typedef struct Reader {
    OneCx *cx;
    const char *at;
    const GenSig *in;
    const GenParam *params;         /* of the signature that is being read, to know packs */
    const uint32_t *depth_counts;
    uint32_t depth_count;
    uint32_t nested;                /* how many types and conformances are being read around this place */
    bool blank;                     /* `_` was read: the text itself says "not known" */
    const char *why;                /* the first reason */
} Reader;

/* Returns NULL, so that `return fail(..)` works. */
__attribute__((format(printf, 2, 3)))
static const Ty *fail(Reader *r, const char *fmt, ...) {
    if (r->why) return NULL;
    char text[256];
    va_list args;
    va_start(args, fmt);
    vsnprintf(text, sizeof text, fmt, args);
    va_end(args);
    r->why = one_printf(r->cx->arena, "%s at \"%.24s\"", text, r->at);
    return NULL;
}

static void spaces(Reader *r) {
    while (*r->at == ' ' || *r->at == '\n' || *r->at == '\t') r->at++;
}

static bool take(Reader *r, const char *what) {
    spaces(r);
    size_t n = strlen(what);
    if (strncmp(r->at, what, n)) return false;
    if (word_char(what[n - 1]) && word_char(r->at[n])) return false;
    r->at += n;
    return true;
}

static bool expect(Reader *r, const char *what) {
    if (take(r, what)) return true;
    fail(r, "'%s' expected", what);
    return false;
}

static bool next_is(Reader *r, const char *what) {
    const char *at = r->at;
    bool yes = take(r, what);
    r->at = at;
    return yes;
}

/* An identifier, or one in backticks. */
static bool word(Reader *r, StrView *out) {
    if (*r->at == '`') {
        const char *end = strchr(r->at + 1, '`');
        if (!end) return false;
        *out = sv_make(r->at + 1, (uint32_t)(end - r->at - 1));
        r->at = end + 1;
        return out->len != 0;
    }
    const char *start = r->at;
    if (*start >= '0' && *start <= '9') return false;
    while (word_char(*r->at)) r->at++;
    *out = sv_make(start, (uint32_t)(r->at - start));
    return out->len != 0;
}

static bool number(Reader *r, uint32_t *out) {
    uint64_t n = 0;
    spaces(r);
    const char *start = r->at;
    for (; *r->at >= '0' && *r->at <= '9' && n <= UINT32_MAX; r->at++) n = n * 10 + (uint64_t)(*r->at - '0');
    *out = (uint32_t)n;
    if (r->at != start && n <= UINT32_MAX) return true;
    fail(r, "a number expected");
    return false;
}

/* ---- Reading: names ---- */

static const Ty *read_type(Reader *r);

typedef struct NameText { const char *module; OneText path; TyVec args; } NameText;

/* `(_:at:)` of a function that a local type is in, or `(Swift.Int)` of an extension. */
static bool balanced(Reader *r, OneText *out) {
    const char *start = r->at;
    uint32_t open = 0;
    do {
        if (!*r->at) return false;
        open += *r->at == '(';
        open -= *r->at == ')';
        r->at++;
    } while (open);
    one_text_sv(out, sv_make(start, (uint32_t)(r->at - start)));
    return true;
}

static bool read_args(Reader *r, TyVec *out) {
    do {
        const Ty *t = read_type(r);
        if (!t) return false;
        *ONE_PUSH(r->cx->scratch, out) = t;
    } while (take(r, ","));
    return expect(r, ">");
}

/* The next part of a name, behind a point. */
static bool more_name(const Reader *r) {
    if (r->at[0] != '.') return false;
    if (r->at[1] == '`' || r->at[1] == '(') return true;
    if (!word_char(r->at[1])) return false;
    static const char *const special[] = {"Type", "Protocol"};
    for (int i = 0; i < 2; i++) {
        size_t n = strlen(special[i]);
        if (!strncmp(r->at + 1, special[i], n) && !word_char(r->at[1 + n])) return false;
    }
    return true;
}

/* `with_args`: for a protocol in an existential the arguments mean something else. */
static bool read_name(Reader *r, NameText *n, bool with_args) {
    StrView w;
    Arena *arena = r->cx->scratch;
    spaces(r);
    memset(n, 0, sizeof *n);
    n->path.arena = arena;
    if (!word(r, &w)) {
        fail(r, "a type expected");
        return false;
    }
    n->module = arena_copy_cstr(arena, one_printf(arena, "%.*s", (int)w.len, w.ptr));
    if (!more_name(r)) {
        fail(r, "a name without its module");
        return false;
    }
    while (more_name(r)) {
        r->at++;
        if (n->path.count) one_text(&n->path, ".");
        if (*r->at != '(') {
            if (!word(r, &w)) {
                fail(r, "a name expected");
                return false;
            }
            one_text_sv(&n->path, w);
        }
        if (*r->at == '(' && !balanced(r, &n->path)) {
            fail(r, "')' missing");
            return false;
        }
        if (*r->at == '<' && r->at[1] != '.' && with_args) {
            r->at++;
            if (!read_args(r, &n->args)) return false;
        }
    }
    return true;
}

static const Dcl *find_type(Reader *r, const NameText *n) {
    const Dcl *d = dcl_find_type(r->cx, n->module, n->path.items);
    if (!d) fail(r, "no type %s.%s", n->module, n->path.items);
    return d;
}

static const Dcl *read_proto(Reader *r) {
    NameText n;
    if (!read_name(r, &n, false)) return NULL;
    const Dcl *d = find_type(r, &n);
    if (d && d->kind != DCL_PROTOCOL) {
        fail(r, "%s.%s is no protocol", n.module, n.path.items);
        return NULL;
    }
    return d;
}

static const Ty *read_nominal(Reader *r) {
    NameText n;
    const GenSig *sig = NULL;
    if (!read_name(r, &n, true)) return NULL;
    const Dcl *d = find_type(r, &n);
    if (!d) return NULL;
    if (!dcl_is_type(d)) return fail(r, "%s.%s is no type of its own", n.module, n.path.items);
    if (dcl_sig(r->cx, d, &sig) && (sig ? sig->param_count : 0) != n.args.count)
        return fail(r, "%s.%s with %u generic arguments", n.module, n.path.items, n.args.count);
    return ty_nominal(r->cx, d, n.args.items, n.args.count);
}

/* ---- Reading: dependent types ---- */

/* NULL: the signature has no such parameter. */
static const GenParam *param_there(const Reader *r, uint32_t depth, uint32_t index) {
    GenSig own = {.depth_counts = r->depth_counts, .depth_count = r->depth_count, .params = r->params};
    const GenSig *s = r->params ? &own : r->in;
    uint32_t i = ty_param_index(s, depth, index);
    return i == UINT32_MAX ? NULL : &s->params[i];
}

static bool read_position(Reader *r, uint32_t *depth, uint32_t *index) {
    if (!expect(r, "$") || !number(r, depth)) return false;
    if (*r->at != '_') return fail(r, "'_' expected") != NULL;
    r->at++;
    return number(r, index);
}

static const Ty *read_param(Reader *r) {
    uint32_t depth, index;
    bool each = take(r, "each");
    if (!read_position(r, &depth, &index)) return NULL;
    if (!r->in && !r->params) return ty_param(r->cx, depth, index, each);
    const GenParam *p = param_there(r, depth, index);
    if (!p) return fail(r, "a parameter that the signature does not have");
    if (each && !p->is_pack) return fail(r, "a parameter that is no pack");
    return ty_param(r->cx, depth, index, p->is_pack);
}

/* `[M.P]Name` behind the point. */
static const Ty *read_assoc(Reader *r, const Ty *base) {
    StrView name;
    r->at++;
    const Dcl *p = read_proto(r);
    if (!p || !expect(r, "]")) return NULL;
    if (!word(r, &name)) return fail(r, "the name of an associated type expected");
    const TyProto *facts = ty_proto(r->cx, p);
    const TyProtoAssoc *a = facts ? ty_proto_assoc(facts, name) : NULL;
    if (!a || a->root->parent != p) return fail(r, "the protocol does not declare %.*s first", (int)name.len, name.ptr);
    const Ty *t = ty_assoc_raw(r->cx, base, a->root);
    return ty_known(t) ? t : fail(r, "an associated type of a type that is no parameter");
}

/* ---- Reading: existentials ---- */

typedef struct Parts {
    ONE_VEC(const Dcl *) protos;
    ONE_VEC(GenReq) reqs;
    const Ty *superclass;
    bool any_object, nothing;
    uint32_t inverses;
} Parts;

/* `<Swift.Int>`: the primary associated types in their order. */
static bool read_primary(Reader *r, const Dcl *p, Parts *out) {
    TyVec args = {0};
    const TyName *n = ty_name(r->cx, p);
    if (!read_args(r, &args)) return false;
    if (!ty_name_facts(r->cx, p) || n->primary_count != args.count) {
        fail(r, "a protocol with other primary associated types");
        return false;
    }
    for (uint32_t i = 0; i < args.count; i++) {
        const Ty *subject = ty_assoc_raw(r->cx, ty_param(r->cx, 0, 0, false), n->primary_roots[i]);
        GenReq q = {.kind = GEN_SAME_TYPE, .subject = subject, .type = args.items[i]};
        *ONE_PUSH(r->cx->scratch, &out->reqs) = q;
    }
    return true;
}

/* `<.[M.P]A == X>` */
static bool read_other_reqs(Reader *r, Parts *out) {
    do {
        const Ty *subject = ty_param(r->cx, 0, 0, false);
        spaces(r);
        while (subject && r->at[0] == '.' && r->at[1] == '[') {
            r->at++;
            subject = read_assoc(r, subject);
        }
        if (!subject || !expect(r, "==")) return false;
        GenReq q = {.kind = GEN_SAME_TYPE, .subject = subject, .type = read_type(r)};
        if (!q.type) return false;
        *ONE_PUSH(r->cx->scratch, &out->reqs) = q;
    } while (take(r, ","));
    return expect(r, ">");
}

static bool read_part(Reader *r, Parts *out) {
    if (take(r, "~Copyable")) return out->inverses |= TY_NOT_COPYABLE;
    if (take(r, "~Escapable")) return out->inverses |= TY_NOT_ESCAPABLE;
    if (take(r, "AnyObject")) return out->any_object = true;
    if (take(r, "Any")) return out->nothing = true;
    spaces(r);
    const char *start = r->at;
    NameText n;
    if (!read_name(r, &n, false)) return false;
    const Dcl *d = find_type(r, &n);
    if (!d) return false;
    if (d->kind != DCL_PROTOCOL) {
        r->at = start;
        out->superclass = read_nominal(r);
        return out->superclass != NULL;
    }
    *ONE_PUSH(r->cx->scratch, &out->protos) = d;
    if (r->at[0] == '<' && r->at[1] != '.') {
        r->at++;
        if (!read_primary(r, d, out)) return false;
    }
    if (r->at[0] != '<') return true;
    r->at++;
    return read_other_reqs(r, out);
}

static const Ty *read_composition(Reader *r) {
    Parts p = {0};
    do {
        if (!read_part(r, &p)) return NULL;
    } while (take(r, "&"));
    if (p.superclass && !p.protos.count) return fail(r, "an existential of a class alone");
    if (p.inverses) {
        const bool more = p.protos.count || p.superclass || p.any_object || p.nothing;
        return more ? fail(r, "`~Copyable` beside something else") : ty_exist_inverse(r->cx, p.inverses);
    }
    const Ty *t = ty_exist(r->cx, p.protos.items, p.protos.count, p.superclass, p.any_object, p.reqs.items, p.reqs.count);
    return ty_known(t) ? t : fail(r, "an existential that cannot be made");
}

/* Behind `any`. */
static const Ty *read_any(Reader *r) {
    bool parens = take(r, "(");
    const Ty *t = read_composition(r);
    if (!t || (parens && !expect(r, ")"))) return NULL;
    if (r->at[0] != '.' || !next_is(r, ".Type")) return t;
    take(r, ".Type");
    return ty_metatype(r->cx, t);
}

/* ---- Reading: functions and tuples ---- */

typedef struct Item { TyParam param; StrView label; bool special; /* only a parameter can be like that */ } Item;
typedef ONE_VEC(Item) Items;

static bool read_item(Reader *r, Item *out) {
    memset(out, 0, sizeof *out);
    spaces(r);
    const char *start = r->at;
    StrView label;
    if (word(r, &label) && r->at[0] == ':') {
        r->at++;
        out->label = label;
    } else {
        r->at = start;
    }
    TyParam *p = &out->param;
    for (bool more = true; more; ) {
        more = false;
        if (take(r, "isolated")) more = p->isolated = true;
        else if (take(r, "sending")) more = p->sending = true;
        else if (take(r, "@autoclosure")) more = p->autoclosure = true;
        else if (take(r, "inout")) more = (p->own = TY_OWN_INOUT) != TY_OWN_DEFAULT;
        else if (take(r, "__shared")) more = (p->own = TY_OWN_SHARED) != TY_OWN_DEFAULT;
        else if (take(r, "borrowing")) more = (p->own = TY_OWN_BORROWING) != TY_OWN_DEFAULT;
        else if (take(r, "consuming")) more = (p->own = TY_OWN_CONSUMING) != TY_OWN_DEFAULT;
        out->special |= more;
    }
    p->type = read_type(r);
    if (p->type && take(r, "...")) out->special = p->variadic = true;
    return p->type != NULL;
}

static bool read_items(Reader *r, Items *out) {
    if (!expect(r, "(")) return false;
    if (take(r, ")")) return true;
    do {
        Item i;
        if (!read_item(r, &i)) return false;
        *ONE_PUSH(r->cx->scratch, out) = i;
    } while (take(r, ","));
    return expect(r, ")");
}

/* What follows the parameters. */
static const Ty *read_func(Reader *r, TyFunc *f, const Items *items) {
    TyParam *params = ONE_NEW_N(r->cx->scratch, TyParam, items->count + 1);
    for (uint32_t i = 0; i < items->count; i++) {
        if (items->items[i].label.len) return fail(r, "a label in a function type");
        params[i] = items->items[i].param;
    }
    f->params = params;
    f->param_count = items->count;
    f->async = take(r, "async");
    if (take(r, "throws")) {
        if (r->at[0] == '(') {
            r->at++;
            f->thrown = read_type(r);
            if (!f->thrown || !expect(r, ")")) return NULL;
        } else {
            const Dcl *error = dcl_known(r->cx, DCL_K_ERROR);
            if (!error) return fail(r, "Error is not known");
            f->thrown = ty_exist(r->cx, &error, 1, NULL, false, NULL, 0);
        }
    }
    if (!expect(r, "->")) return NULL;
    f->sending_result = take(r, "sending");
    f->result = read_type(r);
    if (!f->result) return NULL;
    uint32_t mark = one_mark(r->cx);
    const Ty *t = ty_func(r->cx, f);
    return one_clean_since(r->cx, mark) ? t : fail(r, "a function type that contradicts itself");
}

static bool func_follows(Reader *r) { return next_is(r, "->") || next_is(r, "async") || next_is(r, "throws"); }

/* `*parens` is set if it is one type in parentheses. */
static const Ty *read_tuple(Reader *r, bool *parens) {
    Items items = {0};
    TyFunc f = {.escaping = true};
    if (!read_items(r, &items)) return NULL;
    if (func_follows(r)) return read_func(r, &f, &items);
    TyElem *elems = ONE_NEW_N(r->cx->scratch, TyElem, items.count + 1);
    for (uint32_t i = 0; i < items.count; i++) {
        if (items.items[i].special) return fail(r, "a tuple with an element that only a parameter can be");
        elems[i] = (TyElem){items.items[i].label, items.items[i].param.type};
    }
    *parens = items.count == 1 && !elems[0].label.len && elems[0].type->kind != TY_PACK_EXPANSION;
    return ty_tuple(r->cx, elems, items.count);
}

static bool read_formal_rep(Reader *r, TyFunc *f) {
    if (take(r, "c")) f->rep = TY_REP_C;
    else if (take(r, "block")) f->rep = TY_REP_BLOCK;
    else if (take(r, "thin")) f->rep = TY_REP_THIN;
    else fail(r, "c, block or thin expected");
    return !r->why && expect(r, ")");
}

static const Ty *read_marked_func(Reader *r) {
    TyFunc f = {.escaping = true};
    Items items = {0};
    for (;;) {
        if (next_is(r, "(")) break;
        if (take(r, "@noescape")) f.escaping = false;
        else if (take(r, "@escaping")) f.escaping = true;
        else if (take(r, "@Sendable")) f.sendable = true;
        else if (take(r, "@isolated(any)")) f.iso = TY_ISO_ERASED;
        else if (take(r, "nonisolated(nonsending)")) f.iso = TY_ISO_CALLER;
        else if (take(r, "@formal(")) {
            if (!read_formal_rep(r, &f)) return NULL;
        } else if (take(r, "@")) {
            f.iso = TY_ISO_GLOBAL_ACTOR;
            if (!(f.global_actor = read_nominal(r))) return NULL;
        } else {
            return fail(r, "a function type expected");
        }
    }
    return read_items(r, &items) ? read_func(r, &f, &items) : NULL;
}

/* One of the words with @ in front says so. */
static bool is_lowered(const Reader *r) {
    for (const char *s = r->at; *s == '@'; ) {
        if (!strncmp(s, "@convention", 11) || !strncmp(s, "@callee_", 8)) return true;
        while (*s == '@' || *s == '.' || word_char(*s)) s++;
        if (*s == '(')
            while (*s && *s++ != ')') {}
        while (*s == ' ') s++;
    }
    return false;
}

static const Ty *read_lowered(Reader *r) {
    const char *why = NULL;
    const struct IrSig *sig = ir_parse_sig(r->cx, &r->at, &why);
    if (sig) return ty_lfunc(r->cx, sig);
    return fail(r, "%s", why ? why : "a lowered function type that cannot be read");
}

/* ---- Reading: types ---- */

static const Ty *read_opened(Reader *r) {
    uint32_t id;
    if (!number(r, &id) || !expect(r, ",")) return NULL;
    const Ty *t = read_type(r);
    if (!t || !expect(r, ")")) return NULL;
    return t->kind == TY_EXIST ? ty_opened(r->cx, id, t) : fail(r, "an existential expected");
}

static const Ty *read_element(Reader *r) {
    uint32_t id;
    if (!number(r, &id) || !expect(r, ",")) return NULL;
    const Ty *t = read_type(r);
    if (!t || !expect(r, ")")) return NULL;
    return t->kind == TY_PARAM && t->as.param.is_pack ? ty_pack_element(r->cx, id, t) : fail(r, "a parameter pack expected");
}

/* "Box.f(_:)" is "Box" and "f(_:)". */
static const Dcl *find_owner(Reader *r, const NameText *n) {
    char *path = arena_copy_cstr(r->cx->scratch, n->path.items);
    uint32_t end = n->path.count, open = 0;
    while (end && (open || path[end - 1] != '.')) {
        end--;
        open += path[end] == ')';
        open -= path[end] == '(';
    }
    const char *type = NULL;
    if (end) {
        path[end - 1] = 0;
        type = path;
        size_t len = strlen(path);
        if (path[0] == '(' && path[len - 1] == ')') {
            path[len - 1] = 0;
            type++;
        }
    }
    const Dcl *d = dcl_find(r->cx, n->module, type, path + end, NULL);
    if (!d) fail(r, "no single declaration %s.%s", n->module, n->path.items);
    return d;
}

static const Substs *read_substs(Reader *r, const GenSig *sig);

static const Ty *read_opaque(Reader *r) {
    NameText n;
    uint32_t index;
    const Substs *subs = NULL;
    if (!read_name(r, &n, false) || !expect(r, ",") || !number(r, &index)) return NULL;
    const Dcl *owner = find_owner(r, &n);
    if (!owner) return NULL;
    if (take(r, ",")) {
        const GenSig *sig = NULL;
        if (!dcl_sig(r->cx, owner, &sig) || !sig) return fail(r, "a declaration that is not generic");
        if (!(subs = read_substs(r, sig))) return NULL;
    }
    return expect(r, ")") ? ty_opaque(r->cx, owner, index, subs) : NULL;
}

static const Ty *read_pack(Reader *r) {
    TyVec elems = {0};
    if (take(r, "}")) return ty_pack(r->cx, NULL, 0);
    do {
        const Ty *t = read_type(r);
        if (!t) return NULL;
        *ONE_PUSH(r->cx->scratch, &elems) = t;
    } while (take(r, ","));
    return expect(r, "}") ? ty_pack(r->cx, elems.items, elems.count) : NULL;
}

static const Ty *read_integer(Reader *r) {
    char *end;
    errno = 0;
    long long v = strtoll(r->at, &end, 10);
    if (end == r->at || errno) return fail(r, "an integer expected");
    r->at = end;
    return ty_integer(r->cx, v);
}

static const Ty *read_builtin(Reader *r) {
    StrView w;
    if (!word(r, &w)) return fail(r, "the name of a builtin type expected");
    return ty_builtin(r->cx, one_printf(r->cx->scratch, "%.*s", (int)w.len, w.ptr));
}

static const Ty *read_meta_as(Reader *r, TyMetaRep rep) {
    const Ty *t = read_type(r);
    if (!t) return NULL;
    if ((t->kind != TY_METATYPE && t->kind != TY_EXIST_META) || t->meta || (t->kind == TY_EXIST_META && rep == TY_META_THIN))
        return fail(r, "not a metatype that can be held like that");
    return ty_metatype_as(r->cx, t, rep);
}

/* The words with @ that stand in front of one type. *done false: it was none of them. */
static const Ty *read_marked(Reader *r, bool *done) {
    const Ty *t;
    *done = true;
    if (take(r, "@opened(")) return read_opened(r);
    if (take(r, "@element(")) return read_element(r);
    if (take(r, "@opaque(")) return read_opaque(r);
    if (take(r, "@thin")) return read_meta_as(r, TY_META_THIN);
    if (take(r, "@thick")) return read_meta_as(r, TY_META_THICK);
    if (take(r, "@objc_metatype")) return read_meta_as(r, TY_META_OBJC);
    if (take(r, "@sil_weak")) return (t = read_type(r)) ? ty_ref(r->cx, TY_REF_WEAK, t) : NULL;
    if (take(r, "@sil_unowned")) return (t = read_type(r)) ? ty_ref(r->cx, TY_REF_UNOWNED, t) : NULL;
    if (take(r, "@sil_unmanaged")) return (t = read_type(r)) ? ty_ref(r->cx, TY_REF_UNMANAGED, t) : NULL;
    if (take(r, "@error_box")) return (t = read_type(r)) ? ty_error_box(r->cx, t) : NULL;
    if (take(r, "@block_storage")) return (t = read_type(r)) ? ty_block_storage(r->cx, t) : NULL;
    if (take(r, "@dynamic_self")) return (t = read_type(r)) ? ty_dynamic_self(r->cx, t) : NULL;
    *done = false;
    return NULL;
}

static const Ty *read_start(Reader *r, bool *parens) {
    spaces(r);
    char c = *r->at;
    if (c == '(') return read_tuple(r, parens);
    if (c == '$' || next_is(r, "each")) return read_param(r);
    if (c == '-' || (c >= '0' && c <= '9')) return read_integer(r);
    if (c == '@') {
        bool done;
        const Ty *t = read_marked(r, &done);
        if (done) return t;
        return is_lowered(r) ? read_lowered(r) : read_marked_func(r);
    }
    if (next_is(r, "nonisolated(nonsending)")) return read_marked_func(r);
    if (take(r, "any")) return read_any(r);
    if (next_is(r, "Any") || next_is(r, "AnyObject")) return read_composition(r);
    if (take(r, "Pack{")) return read_pack(r);
    if (take(r, "Builtin.")) return read_builtin(r);
    if (take(r, "_")) {
        r->blank = true;
        return ty_unknown(r->cx);
    }
    return read_nominal(r);
}

/* Reading works by recursion, so there is an end to it. */
static bool enter(Reader *r) {
    if (r->nested >= TY_NESTED_MOST) return fail(r, "nested too deeply") != NULL;
    r->nested++;
    return true;
}

static const Ty *read_type_inside(Reader *r) {
    bool parens = false;
    if (take(r, "repeat")) {
        const Ty *pattern = read_type(r);
        return pattern ? ty_pack_expansion(r->cx, pattern) : NULL;
    }
    const Ty *t = read_start(r, &parens);
    while (t && r->at[0] == '.') {
        if (r->at[1] == '[') {
            r->at++;
            t = read_assoc(r, t);
        } else if (take(r, ".Type")) {
            t = parens ? ty_metatype_exact(r->cx, t) : ty_metatype(r->cx, t);
        } else {
            break;
        }
        parens = false;
    }
    if (t && !ty_known(t) && !r->blank) return fail(r, "a type that cannot be made");
    return t;
}

static const Ty *read_type(Reader *r) {
    if (!enter(r)) return NULL;
    const Ty *t = read_type_inside(r);
    r->nested--;
    return t;
}

/* ---- Reading: signatures ---- */

typedef struct SigText {
    ONE_VEC(GenParam) params;
    ONE_VEC(uint32_t) counts;
    ONE_VEC(GenReq) reqs;
} SigText;

static bool read_inverses(Reader *r, GenParam *p) {
    do {
        if (!expect(r, "~")) return false;
        const Dcl *d = read_proto(r);
        if (!d) return false;
        bool copyable = dcl_is_known(r->cx, d, DCL_K_COPYABLE);
        if (!copyable && !dcl_is_known(r->cx, d, DCL_K_ESCAPABLE)) return fail(r, "only Copyable and Escapable") != NULL;
        *(copyable ? &p->not_copyable : &p->not_escapable) = true;
    } while (take(r, "&"));
    return true;
}

static bool read_sig_param(Reader *r, SigText *s) {
    GenParam p = {.is_pack = take(r, "each")};
    uint32_t depth, index;
    p.is_value = !p.is_pack && take(r, "let");
    if (!read_position(r, &depth, &index)) return false;
    if (depth > s->params.count + 64 || depth + 1 < s->counts.count) return fail(r, "parameters out of order") != NULL;
    while (s->counts.count <= depth) *ONE_PUSH(r->cx->scratch, &s->counts) = 0;
    if (index != s->counts.items[depth]++) return fail(r, "parameters out of order") != NULL;
    if (take(r, ":") && !read_inverses(r, &p)) return false;
    *ONE_PUSH(r->cx->scratch, &s->params) = p;
    return true;
}

static bool read_bound(Reader *r, GenReq *q) {
    if (take(r, "AnyObject")) {
        q->kind = GEN_ANY_OBJECT;
        return true;
    }
    if (take(r, "~")) {
        q->kind = GEN_INVERSE;
        return (q->proto = read_proto(r)) != NULL;
    }
    spaces(r);
    const char *start = r->at;
    NameText n;
    if (!read_name(r, &n, false)) return false;
    const Dcl *d = find_type(r, &n);
    if (!d) return false;
    if (d->kind == DCL_PROTOCOL) {
        q->proto = d;
        return true;
    }
    r->at = start;
    q->kind = GEN_SUPERCLASS;
    return (q->type = read_nominal(r)) != NULL;
}

static bool read_req(Reader *r, SigText *s) {
    GenReq q = {.kind = GEN_CONFORMS, .subject = read_type(r)};
    if (!q.subject) return false;
    if (take(r, "==")) {
        q.kind = GEN_SAME_TYPE;
        q.type = read_type(r);
    } else if (take(r, "~")) {
        q.kind = GEN_SAME_SHAPE;
        q.type = read_type(r);
    } else if (!expect(r, ":") || !read_bound(r, &q)) {
        return false;
    }
    *ONE_PUSH(r->cx->scratch, &s->reqs) = q;
    return !r->why;
}

static const GenSig *read_sig(Reader *r) {
    SigText s = {0};
    if (!expect(r, "<") || take(r, ">")) return NULL;
    do {
        if (!read_sig_param(r, &s)) return NULL;
    } while (take(r, ","));
    r->params = s.params.items;
    r->depth_counts = s.counts.items;
    r->depth_count = s.counts.count;
    if (take(r, "where"))
        do {
            if (!read_req(r, &s)) return NULL;
        } while (take(r, ","));
    r->params = NULL;
    if (!expect(r, ">")) return NULL;
    GenSig written = {.depth_counts = s.counts.items, .depth_count = s.counts.count, .params = s.params.items,
                      .param_count = s.params.count, .reqs = s.reqs.items, .req_count = s.reqs.count};
    const GenSig *sig = ty_find_sig(r->cx, &written);       /* one of ty_req_sig may not be minimal by itself */
    if (!sig || !ty_machine(sig))
        sig = ty_sig(r->cx, s.counts.items, s.counts.count, s.params.items, s.reqs.items, s.reqs.count);
    if (!sig) fail(r, "a signature that contradicts itself or is not understood");
    return sig;
}

/* ---- Reading: substitutions and conformances ---- */

static const Conf *read_conf(Reader *r);

/* Each conformance is the one that the requirement at its place asks for. */
static bool confs_fit(Reader *r, const GenSig *sig, const Ty **types, const Conf *const *confs) {
    TyMachine *env = ty_machine(r->in);
    for (uint32_t i = 0; i < sig->param_count; i++) types[i] = ty_reduce_in(r->cx, types[i], env);
    for (uint32_t i = 0, n = 0; i < sig->req_count; i++) {
        const GenReq *q = &sig->reqs[i];
        if (q->kind != GEN_CONFORMS) continue;
        const Conf *c = confs[n++];
        if (c->proto != q->proto || c->type != ty_subst_types_in(r->cx, q->subject, sig, types, env))
            return fail(r, "a conformance that the signature does not ask for at this place") != NULL;
    }
    return true;
}

static const Substs *read_substs(Reader *r, const GenSig *sig) {
    TyVec types = {0};
    ONE_VEC(const Conf *) confs = {0};
    if (!expect(r, "<")) return NULL;
    if (!next_is(r, ">"))
        do {
            const Ty *t = read_type(r);
            if (!t) return NULL;
            *ONE_PUSH(r->cx->scratch, &types) = t;
        } while (take(r, ","));
    bool given = take(r, "|");
    if (given)
        do {
            const Conf *c = read_conf(r);
            if (!c) return NULL;
            *ONE_PUSH(r->cx->scratch, &confs) = c;
        } while (take(r, ","));
    if (!expect(r, ">")) return NULL;
    if (types.count != (sig ? sig->param_count : 0) || (given && confs.count != (sig ? sig->conf_count : 0))) {
        fail(r, "substitutions that do not fit the signature");
        return NULL;
    }
    if (!sig) {
        fail(r, "substitutions for something that is not generic");
        return NULL;
    }
    if (given && !confs_fit(r, sig, types.items, confs.items)) return NULL;
    const Substs *subs = given ? ty_substs_with(r->cx, sig, types.items, confs.items)
                               : ty_substs(r->cx, sig, types.items, r->in);
    if (!subs) fail(r, "a conformance that the substitutions need is missing");
    return subs;
}

static const Conf *found_conf(Reader *r, const Ty *t, const Dcl *proto) {
    const Conf *c;
    if (ty_conforms(r->cx, t, proto, r->in, &c) == TY_YES) return c;
    fail(r, "a conformance that is not known");
    return NULL;
}

/* `module M <..>` */
static const Conf *read_concrete(Reader *r, const Ty *t, const Dcl *proto) {
    StrView module;
    const DclConf *stated = NULL;
    spaces(r);
    if (!word(r, &module) || !ty_decl(t) || !dcl_find_conformance(r->cx, ty_decl(t), proto, &stated) || !stated ||
        !sv_eq(dcl_module_of(stated->where)->name, module)) {
        fail(r, "no conformance stated in that module");
        return NULL;
    }
    Conf c = {.kind = CONF_CONCRETE, .type = t, .proto = proto, .stated = stated};
    if (stated->sig && !(c.subs = read_substs(r, stated->sig))) return NULL;
    return ty_intern_conf(r->cx, &c);
}

static const Conf *read_conf_list(Reader *r, const Ty *t, const Dcl *proto) {
    ONE_VEC(const Conf *) elems = {0};
    if (!expect(r, "(")) return NULL;
    if (!next_is(r, ")"))
        do {
            const Conf *c = read_conf(r);
            if (!c) return NULL;
            *ONE_PUSH(r->cx->scratch, &elems) = c;
        } while (take(r, ","));
    if (!expect(r, ")")) return NULL;
    bool fit = t->kind == TY_PACK && t->as.pack.count == elems.count;
    for (uint32_t i = 0; fit && i < elems.count; i++) {
        const Ty *e = t->as.pack.elems[i];
        fit = elems.items[i]->proto == proto && elems.items[i]->type == (e->kind == TY_PACK_EXPANSION ? e->as.inner : e);
    }
    if (!fit) {
        fail(r, "not one conformance for each element");
        return NULL;
    }
    Conf c = {.kind = CONF_PACK, .type = t, .proto = proto, .elems = elems.items, .elem_count = elems.count};
    return ty_intern_conf(r->cx, &c);
}

static const Conf *read_inherited(Reader *r, const Ty *t, const Dcl *proto) {
    Conf c = {.kind = CONF_INHERITED, .type = t, .proto = proto};
    if (!expect(r, "(") || !(c.base = read_conf(r)) || !expect(r, ")")) return NULL;
    bool above = false;
    for (const Ty *s = t; s && ty_known(s) && !above; ) {
        s = ty_superclass(r->cx, s, r->in);
        above = s == c.base->type;
    }
    if (above && c.base->proto == proto) return ty_intern_conf(r->cx, &c);
    fail(r, "not the conformance of a superclass");
    return NULL;
}

static const Conf *simple(Reader *r, ConfKind kind, const Ty *t, const Dcl *proto, bool fits) {
    if (fits) return ty_simple_conf(r->cx, kind, t, proto);
    fail(r, "a type that does not conform in this way");
    return NULL;
}

/* Without the signature nothing is known about its parameters. */
static bool may_be_abstract(Reader *r, const Ty *t, const Dcl *proto) {
    const Conf *c;
    if (!ty_is_param_like(t)) return false;
    return (!r->in && ty_head(t)->kind == TY_PARAM) || ty_conforms(r->cx, t, proto, r->in, &c) != TY_NO;
}

static bool is_structural(const Ty *t) {
    return t->kind == TY_TUPLE || t->kind == TY_FUNC || t->kind == TY_LFUNC || t->kind == TY_METATYPE ||
           t->kind == TY_EXIST_META || t->kind == TY_BUILTIN;
}

static const Conf *read_conf_inside(Reader *r) {
    const Ty *t = read_type(r);
    if (!t || !expect(r, ":")) return NULL;
    const Dcl *proto = read_proto(r);
    if (!proto) return NULL;
    t = ty_reduce(r->cx, t, r->in);
    if (!ty_known(t)) {
        fail(r, "a conformance of a type that is not known");
        return NULL;
    }
    if (take(r, "abstract")) return simple(r, CONF_ABSTRACT, t, proto, may_be_abstract(r, t, proto));
    if (take(r, "self")) return simple(r, CONF_SELF, t, proto, t->kind == TY_EXIST);
    if (take(r, "marker")) return simple(r, CONF_MARKER, t, proto, ty_is_marker(r->cx, proto));
    if (take(r, "builtin")) return simple(r, CONF_BUILTIN, t, proto, is_structural(t));
    if (take(r, "inherited")) return read_inherited(r, t, proto);
    if (take(r, "pack")) return read_conf_list(r, t, proto);
    if (take(r, "module")) return read_concrete(r, t, proto);
    return found_conf(r, t, proto);
}

static const Conf *read_conf(Reader *r) {
    if (!enter(r)) return NULL;
    const Conf *c = read_conf_inside(r);
    r->nested--;
    return c;
}

/* ---- Entry points ---- */

static Reader reader(OneCx *cx, const char **text, const GenSig *in) {
    Reader r = {.cx = cx, .at = *text, .in = in};
    return r;
}

static void leave(const Reader *r, const char **text, const char **why) {
    *text = r->at;
    if (why) *why = r->why;
}

const Ty *ty_parse(OneCx *cx, const char **text, const GenSig *in, const char **why) {
    Reader r = reader(cx, text, in);
    const Ty *t = read_type(&r);
    if (t && !ty_known(t = ty_reduce(cx, t, in))) fail(&r, "a type that the signature does not have");
    leave(&r, text, why);
    return r.why ? NULL : t;
}

const GenSig *ty_parse_sig(OneCx *cx, const char **text, const char **why) {
    Reader r = reader(cx, text, NULL);
    const GenSig *s = read_sig(&r);
    leave(&r, text, why);
    return r.why ? NULL : s;
}

const Substs *ty_parse_substs(OneCx *cx, const char **text, const GenSig *sig, const GenSig *in, const char **why) {
    Reader r = reader(cx, text, in);
    const Substs *s = read_substs(&r, sig);
    leave(&r, text, why);
    return r.why ? NULL : s;
}

const Conf *ty_parse_conf(OneCx *cx, const char **text, const GenSig *in, const char **why) {
    Reader r = reader(cx, text, in);
    const Conf *c = read_conf(&r);
    leave(&r, text, why);
    return r.why ? NULL : c;
}
