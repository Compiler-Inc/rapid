/*
 * mx_expand.c: attached macros and macros that declare something, where a plugin expands them. The order is that of the
 * language: what a type gives its members, then for each declaration its members, its peers and accessors, its extensions
 * and its body; what comes out may use macros itself. A macro of the library that we expand ourselves (desugar_macro.c)
 * is left for the pass after this one, unless an option names a plugin for its module.
 */
#include "mx_in.h"

#include "dcl_in.h"
#include "desugar.h"
#include "expand_internal.h"
#include "parser.h"
#include "sym_priv.h"
#include "tq_checker.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef ONE_VEC(AstDecl *) DeclVec;

/* ---- The module ---- */

MxModule *mx_module(OneCx *cx) {
    OneModule *m = cx->module;
    if (m->macros) return m->macros;
    MxModule *x = m->macros = ONE_NEW(m->arena, MxModule);
    OneText t = {.arena = m->arena};
    one_put_build_configuration(m->options, &t);
    x->host = mx_host_new(m->arena, m->options);
    x->texts = mx_texts_new(m->arena);
    x->configuration = t.items;
    return x;
}

void mx_close(OneModule *m) {
    if (m->macros) mx_host_close(m->macros->host);
}

/* "Module.Type" in its parts. */
static bool implementation(OneCx *cx, const Dcl *macro, StrView *module, StrView *type) {
    const char *text = macro ? dcl_macro_impl(cx, macro) : NULL, *dot = text ? strchr(text, '.') : NULL;
    if (!dot) return false;
    *module = sv_make(text, (uint32_t)(dot - text));
    *type = sv_from_cstr(dot + 1);
    return true;
}

bool mx_expands(OneCx *cx, const Dcl *macro) {
    StrView module, type;
    const MxModule *x = mx_module(cx);
    return x && implementation(cx, macro, &module, &type) && !ds_expands_itself(dcl_macro_impl(cx, macro)) && mx_serves(x->host, module);
}

/* ---- One use ---- */

static void place_attrs(const AstAttrList *attrs, SrcLoc loc) {
    for (uint32_t i = 0; i < attrs->count; i++) attrs->items[i].loc = loc;
}
static void place_params(const AstParam *params, uint32_t count, SrcLoc loc) {
    for (uint32_t i = 0; i < count; i++) place_attrs(&params[i].attrs, loc);
}

/* Puts every node, and every attribute, at the use: what a plugin made has no place in the file, and a lookup in a body
 * compares their offsets. */
static DsWalk place_expr(void *ctx, AstExpr **slot, const DsScope *scope) {
    const SrcLoc loc = *(const SrcLoc *)ctx;
    AstExpr *e = *slot;
    (void)scope;
    e->loc = loc;
    if (e->kind == EXPR_CLOSURE) {
        place_attrs(&e->as.closure.attrs, loc);
        for (uint32_t i = 0; i < e->as.closure.param_count; i++) place_attrs(&e->as.closure.params[i].attrs, loc);
    }
    return DS_GO;
}
static DsWalk place_stmt(void *ctx, AstStmt **slot, const DsScope *scope) {
    (void)scope;
    (*slot)->loc = *(const SrcLoc *)ctx;
    return DS_GO;
}
static DsWalk place_type(void *ctx, AstType **slot, const DsScope *scope) {
    (void)scope;
    (*slot)->loc = *(const SrcLoc *)ctx;
    return DS_GO;
}
static DsWalk place_pattern(void *ctx, AstPattern **slot, const DsScope *scope) {
    (void)scope;
    (*slot)->loc = *(const SrcLoc *)ctx;
    return DS_GO;
}
static DsWalk place_decl(void *ctx, AstDecl **slot, const DsScope *scope) {
    const SrcLoc loc = *(const SrcLoc *)ctx;
    AstDecl *d = *slot;
    (void)scope;
    d->loc = loc;
    place_attrs(&d->attrs, loc);
    if (d->kind == DECL_FUNC || d->kind == DECL_INIT || d->kind == DECL_SUBSCRIPT) {
        place_params(d->as.func_decl.params, d->as.func_decl.param_count, loc);
    }
    for (uint32_t i = 0; (d->kind == DECL_VAR || d->kind == DECL_LET) && i < d->as.var_decl.binding_count; i++) {
        const AstPatternBinding *b = &d->as.var_decl.bindings[i];
        for (uint32_t k = 0; k < b->accessor_count; k++) place_attrs(&b->accessors[k].attrs, loc);
    }
    return DS_GO;
}

static bool wrong(OneCx *cx, SrcLoc loc, const char *text) {
    return one_refuse(cx, ONE_DESUGAR, ONE_WHY_SOURCE, ONE_CAP_MACROS, loc, "%s", text);
}

/* What the plugin reports. An error is one of the program; anything less is only shown. */
static bool take_diagnostics(OneCx *cx, const MxValue *answer, SrcLoc loc) {
    const MxValue *list = mx_member(answer, "diagnostics");
    bool ok = true;
    for (const MxValue *d = list && list->kind == MX_ARRAY ? list->first : NULL; d; d = d->next) {
        const StrView severity = mx_string(mx_member(d, "severity")), message = mx_string(mx_member(d, "message"));
        const char *text = one_printf(cx->arena, "%.*s", (int)message.len, message.ptr);
        if (sv_eq_cstr(severity, "error")) ok = wrong(cx, loc, text);
        else fprintf(stderr, "%s:%u:%u: %.*s: %s\n", cx->module->files[cx->file].path, loc.line, loc.col, (int)severity.len, severity.ptr, text);
    }
    return ok;
}

SourceFile *mx_expand_use(OneCx *cx, const MxUse *use, const char *head, const char *tail) {
    MxModule *x = mx_module(cx);
    Arena *arena = cx->module->arena;
    const SrcLoc loc = mx_loc(x->texts, use->piece);
    if (mx_is_inside(x->texts, use->piece, use->macro)) {
        wrong(cx, loc, one_printf(arena, "recursive expansion of macro '%.*s'", (int)use->macro->name.len, use->macro->name.ptr));
        return NULL;
    }
    StrView text = {0};
    const bool use_native = mx_serves(x->host, use->module) && mx_try_native_preview(arena, x->texts, use, &text);
    if (!use_native) {
        const char *why = NULL, *message = mx_request(arena, x->texts, use, x->configuration, &why);
        if (!message) {
            one_refuse(cx, ONE_DESUGAR, ONE_WHY_UNSUPPORTED, ONE_CAP_MACROS, loc, "%s", why);
            return NULL;
        }
        const MxValue *answer = mx_ask(x->host, arena, use->module, sv_from_cstr(message), MX_EXPANDED, &why);
        if (!answer) {
            wrong(cx, loc, why);
            return NULL;
        }
        if (!take_diagnostics(cx, answer, loc)) return NULL;
        const MxValue *expanded = mx_member(answer, "expandedSource");
        if (!expanded || expanded->kind != MX_STRING) {
            wrong(cx, loc, "the plugin has expanded a macro to nothing");
            return NULL;
        }
        text = mx_string(expanded);
    }
    OneText t = {.arena = arena};
    one_text(&t, "%s", head);
    const uint32_t before = t.count;
    one_text_sv(&t, text);
    one_text(&t, "%s", tail);
    ParseResult result = {0};
    SrcLoc place = loc;
    if (use->column) place.col = use->column;
    SourceFile *file = parse_expansion(arena, t.items, t.count, cx->module->operators,
                                       !one_has_6(cx->options, "BareSlashRegexLiterals"), place, &result);
    if (!file || !result.ok) {
        wrong(cx, loc, one_printf(arena, "the expansion of macro '%.*s' does not parse: %s", (int)use->macro->name.len,
                                  use->macro->name.ptr, result.first_error.msg ? result.first_error.msg : "no message"));
        return NULL;
    }
    const char *name = one_printf(arena, "@__swiftmacro_%s.swift", use->discriminator + 2);
    MxSource *made = mx_text_add(x->texts, sv_make(t.items + before, text.len), name,
                                 one_printf(arena, "%s/%s", cx->options->module_name, name), use);
    mx_text_contexts(x->texts, made, file, before);
    ds_walk_file(&(DsVisitor){.ctx = &place, .decl = place_decl, .stmt = place_stmt, .expr = place_expr, .type = place_type,
                              .pattern = place_pattern}, file);
    cx->cap_used[ONE_CAP_MACROS] = 1;
    return one_choose_branches(cx, file) ? file : NULL;
}

/* ---- What a macro declares about itself ---- */

/* The next word or string of `a, b: c(d)` from *at, without the blanks. */
static StrView next_part(StrView s, uint32_t *at, char *sign) {
    while (*at < s.len && strchr(" \t\r\n", s.ptr[*at])) ++*at;
    const uint32_t from = *at;
    uint32_t depth = 0;
    while (*at < s.len && (depth || !strchr(",:()", s.ptr[*at]))) {
        ++*at;
    }
    uint32_t to = *at;
    while (to > from && strchr(" \t\r\n", s.ptr[to - 1])) to--;
    *sign = *at < s.len ? s.ptr[(*at)++] : '\0';
    return sv_make(s.ptr + from, to - from);
}

typedef struct Role {
    MxRole role;
    StrView args;                      /* `(member, names: named(x))` */
} Role;

static bool read_role(const AstAttr *a, bool freestanding, Role *out) {
    if (!sv_eq_cstr(a->name, freestanding ? "@freestanding" : "@attached") || a->raw_args.len < 2) return false;
    uint32_t at = 0;
    char sign;
    out->args = sv_make(a->raw_args.ptr + 1, a->raw_args.len - 2);
    const StrView name = next_part(out->args, &at, &sign);
    for (uint32_t i = 0; i < MX_ROLE_COUNT; i++) {
        if (!sv_eq_cstr(name, mx_role_names[i])) continue;
        out->role = (MxRole)i;
        return true;
    }
    return false;
}

/* Whether `names:` covers what an expansion declares for something called `base`. */
static bool covers(const Role *r, StrView name, StrView base) {
    uint32_t at = 0;
    char sign = ',';
    bool in_names = false;
    /* `$s...fMu_`: names that the plugin made unique. */
    if (name.len > 5 && sv_starts_with_cstr(name, "$s") && !strncmp(name.ptr + name.len - 4, "fMu", 3)) return true;
    while (sign) {
        const StrView word = next_part(r->args, &at, &sign);
        if (sign == ':') {
            in_names = sv_eq_cstr(word, "names");
            continue;
        }
        if (!in_names) continue;
        if (sv_eq_cstr(word, "arbitrary") || (sv_eq_cstr(word, "overloaded") && sv_eq(name, base))) return true;
        if (sign != '(') continue;
        const uint32_t from = at;
        uint32_t depth = 1;
        while (at < r->args.len && depth) {
            depth += r->args.ptr[at] == '(';
            depth -= r->args.ptr[at] == ')';
            at++;
        }
        StrView given = sv_make(r->args.ptr + from, at - from - (depth ? 0u : 1u));
        for (uint32_t i = 0; i < given.len; i++) {             /* `named(f(_:))` is about f */
            if (given.ptr[i] == '(') given.len = i;
        }
        const bool tail = name.len >= given.len && !memcmp(name.ptr + name.len - given.len, given.ptr, given.len);
        const bool front = name.len >= given.len && !memcmp(name.ptr, given.ptr, given.len);
        if (sv_eq_cstr(word, "named") && sv_eq(given, name)) return true;
        if (name.len != given.len + base.len) continue;
        if (sv_eq_cstr(word, "prefixed") && front && sv_eq(sv_make(name.ptr + given.len, base.len), base)) return true;
        if (sv_eq_cstr(word, "suffixed") && tail && sv_eq(sv_make(name.ptr, base.len), base)) return true;
    }
    return false;
}

/* ---- Names of expansions ---- */

/* How often a macro was used in one role on one declaration. */
typedef struct Uses {
    StrView macro;
    MxRole role;
    uint32_t count;
} Uses;

/* What is being expanded, from the outside in. */
typedef struct Site {
    const struct Site *outer;
    AstDecl *owner;                    /* the type or extension whose members are looked at; NULL: the file */
    const Dcl *dcl;                    /* the same, NULL if it was made by an expansion */
    const char *inside;                /* the same as symbols name it, if it has no `dcl` */
    ONE_VEC(Uses) given;               /* by the macros that give attributes to its members */
} Site;

typedef struct Expander {
    OneCx *cx;
    DeclVec extensions;                /* of the file, made by macros */
    bool ok;
    bool dropped;                      /* drop_unseen has found something */
} Expander;

static uint32_t count_use(Expander *x, Site *s, const Dcl *macro, MxRole role) {
    for (uint32_t i = 0; i < s->given.count; i++) {
        Uses *u = &s->given.items[i];
        if (u->role == role && sv_eq(u->macro, macro->name)) return u->count++;
    }
    *ONE_PUSH(x->cx->arena, &s->given) = (Uses){macro->name, role, 1};
    return 0;
}

/* The name that symbols have for a declaration; NULL: it has none of its own. */
static bool name_of(const AstDecl *d, StrView *out) {
    switch (d->kind) {
        case DECL_STRUCT: case DECL_CLASS: case DECL_ACTOR: case DECL_ENUM: case DECL_PROTOCOL: *out = d->as.type_decl.name.name; return true;
        case DECL_FUNC: *out = d->as.func_decl.name.name; return true;
        case DECL_INIT: *out = sv_from_cstr("init"); return true;
        case DECL_DEINIT: *out = sv_from_cstr("deinit"); return true;
        case DECL_SUBSCRIPT: *out = sv_from_cstr("subscript"); return true;
        case DECL_TYPEALIAS: case DECL_ASSOCIATEDTYPE: *out = d->as.alias_decl.name.name; return true;
        case DECL_MACRO: *out = d->as.macro_decl.name.name; return true;
        case DECL_ENUM_CASE:
            if (!d->as.enum_case.elem_count) return false;
            *out = d->as.enum_case.elems[0].name.name;
            return true;
        case DECL_VAR: case DECL_LET: {
            const AstPattern *p = d->as.var_decl.binding_count ? d->as.var_decl.bindings[0].pattern : NULL;
            while (p && p->kind == PAT_VALUE_BINDING) p = p->as.binding.inner;
            if (!p || p->kind != PAT_IDENT) return false;
            *out = p->as.ident.name;
            return true;
        }
        default: return false;
    }
}

static const char *const k_letters[MX_ROLE_COUNT] = {
    [MX_EXPRESSION] = "fMf", [MX_DECLARATION] = "fMf", [MX_ACCESSOR] = "fMa", [MX_MEMBER] = "fMm",
    [MX_MEMBER_ATTRIBUTE] = "fMr", [MX_PEER] = "fMp", [MX_EXTENSION] = "fMe", [MX_BODY] = "fMb",
};

static void put_private(Expander *x, SymM *m, const char *letters) {
    const char *text = dcl_file_discriminator(x->cx, x->cx->file);
    if (!text) return;
    sym_put_ident(m, sv_from_cstr(text));
    sym_put(m, letters);
}

static void put_site(Expander *x, SymM *m, const Site *s) {
    if (s->dcl) sym_put_type_context(m, s->dcl);
    else if (s->inside) sym_put(m, s->inside);
    else sym_put_module(m, dcl_this_module(x->cx));
}

static const char *end_name(Expander *x, SymM *m, const Dcl *macro, MxRole role, uint32_t number, SrcLoc loc) {
    sym_put_ident(m, macro->name);
    sym_put(m, k_letters[role]);
    sym_put_index(m, number);
    const char *name = sym_end(m);
    if (!name) {
        x->ok = one_refuse(x->cx, ONE_DESUGAR, ONE_WHY_UNKNOWN, ONE_CAP_MACROS, loc,
                           "a macro is used in a place whose symbol name is not known");
    }
    return name;
}

static const char *attached_name(Expander *x, const Site *s, const AstDecl *d, const Dcl *macro, MxRole role, uint32_t number, SrcLoc loc) {
    SymM *m = sym_begin(x->cx);
    StrView name;
    put_site(x, m, s);
    if (name_of(d, &name)) {
        sym_put_source_ident(m, name);
        if (d->mods & (MOD_PRIVATE | MOD_FILEPRIVATE)) put_private(x, m, "LL");
    }
    return end_name(x, m, macro, role, number, loc);
}

/* A use of its own has no name but its place: line and column. One in an expansion has all the same place, so it is
 * named after the expansion and counted. */
static const char *freestanding_name(Expander *x, Site *s, StrView piece, const Dcl *macro, SrcLoc loc, bool is_private) {
    SymM *m = sym_begin(x->cx);
    const char *around = mx_expansion_of(mx_module(x->cx)->texts, piece);
    const SrcLoc in_body = mx_loc_in_body(mx_module(x->cx)->texts, piece);
    const SrcLoc at = in_body.line ? in_body : loc;
    if (around && !in_body.line) {
        sym_put(m, around);
    } else {
        const char *path = x->cx->module->files[x->cx->file].path, *slash = strrchr(path, '/');
        sym_put_module(m, dcl_this_module(x->cx));
        sym_put_ident(m, sv_from_cstr(slash ? slash + 1 : path));
        sym_put(m, "fMX");
        sym_put_index(m, at.line);
        sym_put_index(m, at.col);
        if (is_private) put_private(x, m, "Ll");
    }
    return end_name(x, m, macro, MX_DECLARATION, count_use(x, s, macro, MX_DECLARATION), loc);
}

/* ---- Declarations ---- */

static StrView attr_text(const AstAttr *a) {
    const char *end = a->raw_args.len ? a->raw_args.ptr + a->raw_args.len : a->name.ptr + a->name.len;
    return sv_make(a->name.ptr, (uint32_t)(end - a->name.ptr));
}

static const char *head_of_type(const AstDecl *owner) {
    if (!owner) return "";
    switch (owner->kind) {
        case DECL_CLASS: return "class X {\n";
        case DECL_ACTOR: return "actor X {\n";
        case DECL_ENUM: return "enum X {\n";
        case DECL_PROTOCOL: return "protocol X {\n";
        case DECL_EXTENSION: return "extension X {\n";
        default: return "struct X {\n";
    }
}

/* What an expansion declares in `owner`. False: refused. */
static bool declarations(const SourceFile *file, const AstDecl *owner, AstDecl ***out, uint32_t *count) {
    if (!file) return false;
    *out = owner && file->decl_count ? file->decls[0]->as.type_decl.members : file->decls;
    *count = owner && file->decl_count ? file->decls[0]->as.type_decl.member_count : file->decl_count;
    return true;
}

static bool check_names(Expander *x, const Role *r, const Dcl *macro, AstDecl *const *decls, uint32_t count, StrView base, SrcLoc loc) {
    bool ok = true;
    for (uint32_t i = 0; i < count; i++) {
        StrView name;
        if (decls[i]->kind == DECL_EXTENSION || !name_of(decls[i], &name) || covers(r, name, base)) continue;
        ok = wrong(x->cx, loc, one_printf(x->cx->arena, "declaration name '%.*s' is not covered by macro '%.*s'",
                                          (int)name.len, name.ptr, (int)macro->name.len, macro->name.ptr));
    }
    return ok;
}

static void append(Expander *x, AstDecl ***list, uint32_t *count, AstDecl *const *more, uint32_t more_count) {
    AstDecl **all = ONE_NEW_N(x->cx->module->arena, AstDecl *, *count + more_count + 1);
    if (*count) memcpy(all, *list, *count * sizeof(*all));
    if (more_count) memcpy(all + *count, more, more_count * sizeof(*all));
    *list = all;
    *count += more_count;
}

/* Attribute lookup distinguishes a macro from a wrapper. It may return any overload, so only select a plugin
 * after matching all declarations against the argument labels, including declarations without a plugin. */
static const Dcl *macro_of(Expander *x, const Site *s, const AstAttr *a) {
    const Dcl *macro = NULL;
    if (dcl_attr_at(x->cx, a, s->dcl, x->cx->file, false, &macro) != DCL_ATTR_MACRO) return NULL;
    DclList matches;
    if (!one_attached_macros(x->cx, a, &matches)) {
        if (!mx_expands(x->cx, macro)) return NULL; /* The ordinary expansion pass still checks this use. */
        x->ok = one_refuse(x->cx, ONE_DESUGAR, ONE_WHY_UNKNOWN, ONE_CAP_MACROS, a->loc,
                           "the declarations or arguments of the attached macro are not known");
        return NULL;
    }
    if (!matches.count) {
        if (!mx_expands(x->cx, macro)) return NULL;
        x->ok = wrong(x->cx, a->loc, "no macro of that name takes these arguments");
        return NULL;
    }
    for (uint32_t i = 0; i < matches.count; i++) {
        const Dcl *candidate = matches.items[i];
        if (!mx_expands(x->cx, candidate)) continue;
        if (matches.count > 1) {
            x->ok = one_refuse(x->cx, ONE_DESUGAR, ONE_WHY_UNKNOWN, ONE_CAP_MACROS, a->loc,
                               "which attached macro is meant depends on argument types");
            return NULL;
        }
        return candidate;
    }
    return NULL;
}

typedef struct Attached {
    const Dcl *macro;
    StrView text;
    SrcLoc loc;
} Attached;

static MxUse use_of(const Attached *a, MxRole role, const char *name, StrView decl) {
    MxUse u = {.role = role, .macro = a->macro, .piece = a->text, .discriminator = name, .decl = decl};
    return u;
}

static SourceFile *ask(Expander *x, const Attached *a, MxUse u, const char *head, const char *tail) {
    if (!u.discriminator || !implementation(x->cx, a->macro, &u.module, &u.type)) return NULL;
    SourceFile *file = mx_expand_use(x->cx, &u, head, tail);
    if (!file) x->ok = false;
    return file;
}

/* `@attached(memberAttribute)`: what the macro writes in front of the member. */
static void give_attributes(Expander *x, Site *s, const Attached *a, AstDecl *d) {
    const char *name = attached_name(x, s, d, a->macro, MX_MEMBER_ATTRIBUTE, count_use(x, s, a->macro, MX_MEMBER_ATTRIBUTE), a->loc);
    MxUse u = use_of(a, MX_MEMBER_ATTRIBUTE, name, d->text);
    u.parent = s->owner->text;
    const SourceFile *file = ask(x, a, u, "", "\nvar x: Int\n");
    if (!file || !file->decl_count) return;
    const AstAttrList *more = &file->decls[0]->attrs;
    AstAttr *all = ONE_NEW_N(x->cx->module->arena, AstAttr, d->attrs.count + more->count + 1);
    if (d->attrs.count) memcpy(all, d->attrs.items, d->attrs.count * sizeof(*all));
    if (more->count) memcpy(all + d->attrs.count, more->items, more->count * sizeof(*all));
    d->attrs = (AstAttrList){all, d->attrs.count + more->count};
    d->mods |= file->decls[0]->mods;
}

/* `conformances:` of the role: what may be named there is what the type does not state itself. */
static const char *missing_conformances(Expander *x, const Site *s, const AstDecl *d, const Role *r) {
    OneText t = {.arena = x->cx->arena};
    const Dcl *type = s->dcl || !s->owner ? dcl_of_ast(x->cx, d, 0) : NULL;
    const DclVec *stated = type ? dcl_stated_protocols(x->cx, type) : NULL;
    uint32_t at = 0;
    char sign = ',';
    bool here = false;
    while (sign) {
        const StrView word = next_part(r->args, &at, &sign);
        if (sign == ':') {
            here = sv_eq_cstr(word, "conformances");
            continue;
        }
        if (!here || !word.len) continue;
        bool there = false;
        for (uint32_t i = 0; stated && i < stated->count; i++) there |= sv_eq(stated->items[i]->name, word);
        if (!there) one_text(&t, "%s%.*s", t.count ? ", " : "", (int)word.len, word.ptr);
    }
    return t.count ? t.items : NULL;
}

static void add_members(Expander *x, const Site *s, const Attached *a, const Role *r, AstDecl *d, uint32_t number) {
    const char *name = attached_name(x, s, d, a->macro, MX_MEMBER, number, a->loc);
    AstDecl **more;
    uint32_t count;
    MxUse u = use_of(a, MX_MEMBER, name, d->text);
    u.conformances = missing_conformances(x, s, d, r);
    if (!declarations(ask(x, a, u, head_of_type(d), "\n}\n"), d, &more, &count)) return;
    if (!check_names(x, r, a->macro, more, count, sv_empty(), a->loc)) x->ok = false;
    append(x, &d->as.type_decl.members, &d->as.type_decl.member_count, more, count);
}

static void add_peers(Expander *x, const Site *s, const Attached *a, const Role *r, const AstDecl *d, uint32_t number, DeclVec *peers) {
    const char *name = attached_name(x, s, d, a->macro, MX_PEER, number, a->loc);
    AstDecl **more;
    uint32_t count;
    StrView base = sv_empty();
    (void)name_of(d, &base);
    const char *tail = s->owner ? "\n}\n" : "";
    if (!declarations(ask(x, a, use_of(a, MX_PEER, name, d->text), head_of_type(s->owner), tail), s->owner, &more, &count)) return;
    if (!check_names(x, r, a->macro, more, count, base, a->loc)) x->ok = false;
    for (uint32_t i = 0; i < count; i++) *ONE_PUSH(x->cx->arena, peers) = more[i];
}

/* A getter makes a stored property a computed one, which has no initial value; observers leave it as it is. */
static void add_accessors(Expander *x, const Site *s, const Attached *a, AstDecl *d, uint32_t number) {
    if (d->kind != DECL_VAR || d->as.var_decl.binding_count != 1) {
        x->ok = wrong(x->cx, a->loc, "accessor macro can only be applied to a single variable");
        return;
    }
    const char *name = attached_name(x, s, d, a->macro, MX_ACCESSOR, number, a->loc);
    const SourceFile *file = ask(x, a, use_of(a, MX_ACCESSOR, name, d->text), "var x: Int ", "\n");
    if (!file) return;
    const AstPatternBinding *from = file->decl_count == 1 && file->decls[0]->kind == DECL_VAR ? file->decls[0]->as.var_decl.bindings : NULL;
    AstPatternBinding *to = &d->as.var_decl.bindings[0];
    if (!from || (to->accessor_count && from->accessor_count)) {
        x->ok = wrong(x->cx, a->loc, from ? "a macro gives accessors to a property that has some" : "a macro gives something else than accessors");
        return;
    }
    if (!from->accessor_count) return;
    to->accessors = from->accessors;
    to->accessor_count = from->accessor_count;
    to->has_accessor_block = true;
    for (uint32_t i = 0; i < to->accessor_count; i++) {
        if (sv_eq_cstr(to->accessors[i].kind, "get") || sv_eq_cstr(to->accessors[i].kind, "_read")) to->init = NULL;
    }
}

static void set_body(Expander *x, const Site *s, const Attached *a, AstDecl *d, uint32_t number) {
    const char *name = attached_name(x, s, d, a->macro, MX_BODY, number, a->loc);
    const SourceFile *file = ask(x, a, use_of(a, MX_BODY, name, d->text), "func x() ", "\n");
    if (!file) return;
    const AstDecl *from = file->decl_count == 1 && file->decls[0]->kind == DECL_FUNC ? file->decls[0] : NULL;
    if (!from || !from->as.func_decl.has_body) {
        x->ok = wrong(x->cx, a->loc, "a macro gives something else than a body");
        return;
    }
    d->as.func_decl.body = from->as.func_decl.body;
    d->as.func_decl.body_count = from->as.func_decl.body_count;
    d->as.func_decl.body_end = d->loc;
    d->as.func_decl.has_body = true;
}

/* The type as an extension of the file names it. False: it is inside something that has no name there. */
static bool put_type_name(OneText *t, const Site *s, const AstDecl *d) {
    if (s->owner) {
        if (s->owner->kind == DECL_EXTENSION) {
            const AstType *of = s->owner->as.type_decl.ext_type;
            if (of->kind != TYPE_NAMED || of->as.named.base) return false;
            one_text_sv(t, of->as.named.name.name);
        } else if (!put_type_name(t, s->outer, s->owner)) {
            return false;
        }
        one_text(t, ".");
    }
    one_text_sv(t, d->as.type_decl.name.name);
    return true;
}

static void add_extensions(Expander *x, const Site *s, const Attached *a, const Role *r, const AstDecl *d, uint32_t number) {
    OneText type = {.arena = x->cx->arena};
    if (!put_type_name(&type, s, d)) {
        x->ok = one_refuse(x->cx, ONE_DESUGAR, ONE_WHY_UNSUPPORTED, ONE_CAP_MACROS, a->loc, "an extension macro on a type in this extension");
        return;
    }
    MxUse u = use_of(a, MX_EXTENSION, attached_name(x, s, d, a->macro, MX_EXTENSION, number, a->loc), d->text);
    u.extended = type.items;
    u.conformances = missing_conformances(x, s, d, r);
    const SourceFile *file = ask(x, a, u, "", "\n");
    if (!file) return;
    for (uint32_t i = 0; i < file->decl_count; i++) {
        AstDecl *e = file->decls[i];
        if (e->kind != DECL_EXTENSION) {
            x->ok = wrong(x->cx, a->loc, "an extension macro can only make extensions");
            continue;
        }
        if (!check_names(x, r, a->macro, e->as.type_decl.members, e->as.type_decl.member_count, sv_empty(), a->loc)) x->ok = false;
        *ONE_PUSH(x->cx->arena, &x->extensions) = e;
    }
}

/* ---- The order ---- */

static bool is_type(const AstDecl *d) {
    return d->kind == DECL_STRUCT || d->kind == DECL_CLASS || d->kind == DECL_ACTOR || d->kind == DECL_ENUM ||
           d->kind == DECL_PROTOCOL || d->kind == DECL_EXTENSION;
}

/* What the stock compiler says about a role on a declaration that cannot have it. */
static bool fits(MxRole role, const AstDecl *d) {
    switch (role) {
        case MX_MEMBER: case MX_MEMBER_ATTRIBUTE: return is_type(d);
        case MX_EXTENSION: return is_type(d) && d->kind != DECL_EXTENSION;
        case MX_ACCESSOR: return d->kind == DECL_VAR || d->kind == DECL_LET;
        case MX_BODY: return d->kind == DECL_FUNC || d->kind == DECL_INIT || d->kind == DECL_DEINIT;
        default: return role == MX_PEER;
    }
}

/* Check every role before removing the attribute, including memberAttribute, which only runs if there are members. */
static bool applies(Expander *x, const Dcl *macro, const AstDecl *d, SrcLoc loc) {
    const AstAttrList *attrs = &macro->ast->attrs;
    for (uint32_t i = 0; i < attrs->count; i++) {
        if (!sv_eq_cstr(attrs->items[i].name, "@attached")) continue;
        Role r;
        if (!read_role(&attrs->items[i], false, &r))
            return one_refuse(x->cx, ONE_DESUGAR, ONE_WHY_UNKNOWN, ONE_CAP_MACROS, loc, "unknown attached macro role");
        if (!fits(r.role, d))
            return wrong(x->cx, loc, one_printf(x->cx->arena, "'%s' macro cannot be attached to this declaration", mx_role_names[r.role]));
    }
    return true;
}

typedef ONE_VEC(Attached) AttachedVec;

/* Takes the macros of plugins off a declaration. */
static AttachedVec take_attached(Expander *x, const Site *s, AstDecl *d) {
    AttachedVec all = {0};
    uint32_t kept = 0;
    AstAttr *left = ONE_NEW_N(x->cx->module->arena, AstAttr, d->attrs.count + 1);
    for (uint32_t i = 0; i < d->attrs.count; i++) {
        const AstAttr *a = &d->attrs.items[i];
        const Dcl *macro = macro_of(x, s, a);
        if (macro && !applies(x, macro, d, a->loc)) x->ok = false, macro = NULL;
        if (macro) *ONE_PUSH(x->cx->arena, &all) = (Attached){macro, attr_text(a), a->loc};
        else left[kept++] = *a;
    }
    if (all.count) d->attrs = (AstAttrList){left, kept};
    return all;
}

static void expand_role(Expander *x, const Site *s, const AttachedVec *all, MxRole role, AstDecl *d, DeclVec *peers) {
    for (uint32_t i = 0; i < all->count; i++) {
        const Attached *a = &all->items[i];
        const AstAttrList *attrs = &a->macro->ast->attrs;
        uint32_t number = 0;
        for (uint32_t k = 0; k < i; k++) number += all->items[k].macro == a->macro;
        for (uint32_t k = 0; k < attrs->count; k++) {
            Role r;
            if (!read_role(&attrs->items[k], false, &r) || r.role != role) continue;
            switch (role) {
                case MX_MEMBER: add_members(x, s, a, &r, d, number); break;
                case MX_PEER: add_peers(x, s, a, &r, d, number, peers); break;
                case MX_ACCESSOR: add_accessors(x, s, a, d, number); break;
                case MX_EXTENSION: add_extensions(x, s, a, &r, d, number); break;
                case MX_BODY: set_body(x, s, a, d, number); break;
                default: break;
            }
        }
    }
}

static bool has_role(const Dcl *macro, MxRole role) {
    Role r;
    for (uint32_t i = 0; i < macro->ast->attrs.count; i++) {
        if (read_role(&macro->ast->attrs.items[i], false, &r) && r.role == role) return true;
    }
    return false;
}

static void expand_list(Expander *x, Site *s, AstDecl ***list, uint32_t *count, const AttachedVec *givers);

static void expand_members(Expander *x, const Site *s, AstDecl *d, const AttachedVec *all) {
    Site in = {.outer = s, .owner = d, .dcl = dcl_of_ast(x->cx, d, 0)};
    if (!in.dcl) {
        SymM *m = sym_begin(x->cx);
        StrView name;
        const char *around = mx_expansion_of(mx_module(x->cx)->texts, d->text);
        if (around) sym_put(m, around);
        else put_site(x, m, s);
        if (name_of(d, &name)) sym_put_source_ident(m, name);
        const char *text = sym_end(m);
        in.inside = text ? text + 2 : NULL;
    }
    expand_list(x, &in, &d->as.type_decl.members, &d->as.type_decl.member_count, all);
}

/* The macros that `#name(...)` can mean, by their labels, if plugins expand them. They have one role, or it is refused. */
static uint32_t freestanding_macros(Expander *x, const AstExpr *e, Role *role, const Dcl ***out) {
    DclList found;
    if (e->kind != EXPR_POUND_EXPR || ast_is_expanded(e) || e->as.pound.choice_count || e->as.pound.is_default) return 0;
    const DsMacroUse use = ds_macro_use(e);
    if (!dcl_macros(x->cx, x->cx->file, use.module, use.name, true, &found)) return 0;
    const Dcl **macros = NULL;
    uint32_t count = 0;
    bool other = false;
    for (uint32_t i = 0; i < found.count; i++) {
        const Dcl *macro = found.items[i];
        if (macro->ast && !one_macro_takes(macro->ast, e)) continue;
        if (!macro->ast || !mx_expands(x->cx, macro)) {
            other = true;
            continue;
        }
        Role r = {0};
        bool known = false;
        for (uint32_t k = 0; k < macro->ast->attrs.count && !known; k++) known = read_role(&macro->ast->attrs.items[k], true, &r);
        if (!known) {
            other = true;
            continue;
        }
        if (count && r.role != role->role) {
            x->ok = one_refuse(x->cx, ONE_DESUGAR, ONE_WHY_UNKNOWN, ONE_CAP_MACROS, mx_loc(mx_module(x->cx)->texts, e->as.pound.text),
                               "macros with different roles can be meant here");
            return 0;
        }
        if (!macros) macros = ONE_NEW_N(x->cx->module->arena, const Dcl *, found.count);
        if (!count) *role = r;
        macros[count++] = macro;
    }
    if (count && other) {
        x->ok = one_refuse(x->cx, ONE_DESUGAR, ONE_WHY_UNKNOWN, ONE_CAP_MACROS, mx_loc(mx_module(x->cx)->texts, e->as.pound.text),
                           "only some of the matching macros can be expanded by a plugin");
        return 0;
    }
    *out = macros;
    return count;
}

/* The one macro that `#name(...)` means. NULL: none, or refused. */
static const Dcl *freestanding_macro(Expander *x, const AstExpr *e, Role *role) {
    const Dcl **macros;
    const uint32_t count = freestanding_macros(x, e, role, &macros);
    if (count < 2) return count ? macros[0] : NULL;
    x->ok = one_refuse(x->cx, ONE_DESUGAR, ONE_WHY_UNKNOWN, ONE_CAP_MACROS, mx_loc(mx_module(x->cx)->texts, e->as.pound.text),
                       "which one of several macros is meant depends on types, which are not known here");
    return NULL;
}

/* In the arguments of a macro, one that only adds declarations beside another and names none adds nothing that is seen. */
static DsWalk drop_unseen(void *ctx, AstDecl **slot, const DsScope *scope) {
    Expander *x = ctx;
    AstDecl *d = *slot;
    uint32_t kept = 0;
    (void)scope;
    AstAttr *left = ONE_NEW_N(x->cx->module->arena, AstAttr, d->attrs.count + 1);
    for (uint32_t i = 0; i < d->attrs.count; i++) {
        const Dcl *macro = NULL;
        DclList matches;
        bool unseen = dcl_attr_at(x->cx, &d->attrs.items[i], NULL, x->cx->file, true, &macro) == DCL_ATTR_MACRO &&
                      one_attached_macros(x->cx, &d->attrs.items[i], &matches) && matches.count == 1;
        if (unseen) macro = matches.items[0];
        bool peer = false;
        for (uint32_t k = 0; unseen && k < macro->ast->attrs.count; k++) {
            Role r;
            if (!sv_eq_cstr(macro->ast->attrs.items[k].name, "@attached")) continue;
            if (!read_role(&macro->ast->attrs.items[k], false, &r)) {
                unseen = false;
                break;
            }
            unseen = r.role == MX_PEER && !memchr(r.args.ptr, ',', r.args.len);
            peer |= unseen;
        }
        if (!unseen || !peer) left[kept++] = d->attrs.items[i];
    }
    if (kept < d->attrs.count) {
        d->attrs = (AstAttrList){left, kept};
        x->dropped = true;
    }
    return DS_GO;
}

/* `#name(...)` at the top of a file, once for each macro that it can mean. The checker is asked later, see mx_choose: the use
 * stays until then, for its arguments, and in front of what all the macros have made of it. What macro number i has made stands
 * in column i + 1 of the word `#name`, where nothing else can stand: so each error of the checker says whose it is. The last
 * letter of a discriminator keeps the names apart; it becomes `_` again. */
static bool expand_choices(Expander *x, Site *s, AstDecl *d, const Dcl *const *macros, uint32_t count, const MxUse *use, SrcLoc loc) {
    AstExpr *e = d->as.pound_decl.expr;
    Arena *arena = x->cx->module->arena;
    if (count + 1 >= e->as.pound.name.len || count > 26) {
        x->ok = one_refuse(x->cx, ONE_DESUGAR, ONE_WHY_UNSUPPORTED, ONE_CAP_MACROS, d->loc, "too many macros can be meant");
        return false;
    }
    AstMacroChoice *choices = ONE_NEW_N(arena, AstMacroChoice, count);
    for (uint32_t i = 0; i < count; i++) {
        const Attached a = {macros[i], use->piece, loc};
        MxUse u = *use;
        Role r;
        for (uint32_t k = 0; k < macros[i]->ast->attrs.count; k++) if (read_role(&macros[i]->ast->attrs.items[k], true, &r)) break;
        u.macro = macros[i];
        if (count > 1) {
            char *text = arena_copy_bytes(arena, use->discriminator, strlen(use->discriminator));
            text[strlen(text) - 1] = (char)('a' + i);
            u.discriminator = text;
            u.column = loc.col + i + 1;
        }
        AstDecl **made;
        AstMacroChoice *c = &choices[i];
        const uint32_t before = x->cx->refusals.count;
        const bool was_ok = x->ok;
        c->macro = macros[i]->ast;
        const SourceFile *file = ask(x, &a, u, "", "");
        if (declarations(file, NULL, &made, &c->decl_count)) {
            x->ok = check_names(x, &r, macros[i], made, c->decl_count, sv_empty(), loc) && x->ok;
            c->decls = made;
        }
        x->dropped = false;
        if (file) ds_walk_file(&(DsVisitor){.ctx = x, .decl = drop_unseen}, (SourceFile *)(uintptr_t)file);
        if (x->dropped) {
            x->ok = one_refuse(x->cx, ONE_DESUGAR, ONE_WHY_UNSUPPORTED, ONE_CAP_MACROS, loc,
                               "a macro on a local declaration in the expansion of another macro");
        }
        if (count == 1) continue;
        if (x->cx->refusals.count > before) {                  /* it matters only if this macro is meant */
            c->why = x->cx->refusals.items[before].text;
            c->decls = NULL;
            c->decl_count = 0;
            x->cx->refusals.count = before;
            x->ok = was_ok;
            continue;
        }
        for (uint32_t k = 0; k < c->decl_count; k++) {
            StrView name;
            if (name_of(c->decls[k], &name) && covers(&(Role){0}, name, sv_empty())) continue;
            x->ok = one_refuse(x->cx, ONE_DESUGAR, ONE_WHY_UNKNOWN, ONE_CAP_MACROS, loc,
                               "which one of several macros is meant depends on types, and they declare names that others see");
            return false;
        }
    }
    if (!x->ok) return false;
    e->as.pound.choices = choices;
    e->as.pound.choice_count = count;
    const DsVisitor v = {.ctx = x, .decl = drop_unseen};
    for (uint32_t i = 0; i < e->as.pound.arg_count; i++) ds_walk_expr(&v, &e->as.pound.args[i].value, NULL);
    for (uint32_t i = 0; i < e->as.pound.trailer_count; i++) ds_walk_expr(&v, &e->as.pound.trailers[i].closure, NULL);
    (void)s;
    return true;
}

/* `#name(...)` as a declaration: what stands in its place. False: nothing, it stays. */
static bool expand_freestanding(Expander *x, Site *s, AstDecl *d, AstDecl ***out, uint32_t *count) {
    AstExpr *e = d->as.pound_decl.expr;
    Role r;
    const Dcl **macros;
    const uint32_t macro_count = freestanding_macros(x, e, &r, &macros);
    const Dcl *macro = macro_count == 1 ? macros[0] : NULL;
    if (macro_count && r.role == MX_EXPRESSION) {              /* a statement at the top of a file */
        AstStmt *statement = ONE_NEW(x->cx->module->arena, AstStmt);
        statement->kind = STMT_EXPR;
        statement->loc = d->loc;
        statement->as.expr = e;
        d->kind = DECL_STMT;
        d->as.stmt_decl.stmt = statement;
    }
    if (!macro_count || r.role != MX_DECLARATION) return false;
    if (macro_count > 1 && s->owner) return freestanding_macro(x, e, &r) != NULL;      /* says why not */
    const SrcLoc loc = mx_loc(mx_module(x->cx)->texts, e->as.pound.text);
    const Attached a = {macros[0], e->as.pound.text, loc};
    MxUse u = use_of(&a, MX_DECLARATION, freestanding_name(x, s, e->as.pound.text, macros[0], loc, true), sv_empty());
    if (d->attrs.count || d->mods) u.whole = d->text;
    /* In a file: what a use in an expansion is given was made by a macro, and stock checks that as well. */
    if (!s->owner && u.discriminator) {
        if (!expand_choices(x, s, d, macros, macro_count, &u, loc)) return false;
        *out = NULL;
        *count = 0;
        return true;
    }
    if (!macro || !declarations(ask(x, &a, u, head_of_type(s->owner), s->owner ? "\n}\n" : ""), s->owner, out, count)) return false;
    if (!check_names(x, &r, macro, *out, *count, sv_empty(), d->loc)) x->ok = false;
    return true;
}

/* Puts a declaration into the list, with all that its macros make next to it or in its place. */
static void expand_one(Expander *x, Site *s, AstDecl *d, const AttachedVec *givers, DeclVec *out) {
    AstDecl **made;
    uint32_t made_count;
    if (d->kind == DECL_POUND_EXPR && !one_is_expanded(d) && expand_freestanding(x, s, d, &made, &made_count)) {
        if (one_is_expanded(d)) {
            const AstExpr *use = d->as.pound_decl.expr;
            *ONE_PUSH(x->cx->module->arena, out) = d;
            for (uint32_t c = 0; c < use->as.pound.choice_count; c++) {
                AstMacroChoice *choice = (AstMacroChoice *)(uintptr_t)&use->as.pound.choices[c];
                const uint32_t from = out->count;
                for (uint32_t i = 0; i < choice->decl_count; i++) expand_one(x, s, choice->decls[i], NULL, out);
                /* With all that macros in it have made. */
                AstDecl **all = ONE_NEW_N(x->cx->module->arena, AstDecl *, out->count - from + 1);
                memcpy(all, out->items + from, (out->count - from) * sizeof(*all));
                choice->decls = all;
                choice->decl_count = out->count - from;
            }
            return;
        }
        for (uint32_t i = 0; i < made_count; i++) expand_one(x, s, made[i], NULL, out);
        return;
    }
    *ONE_PUSH(x->cx->module->arena, out) = d;
    for (uint32_t i = 0; givers && i < givers->count; i++) {
        if (has_role(givers->items[i].macro, MX_MEMBER_ATTRIBUTE)) give_attributes(x, s, &givers->items[i], d);
    }
    const AttachedVec all = take_attached(x, s, d);
    DeclVec peers = {0};
    expand_role(x, s, &all, MX_MEMBER, d, &peers);
    if (is_type(d)) expand_members(x, s, d, &all);
    static const MxRole k_order[] = {MX_ACCESSOR, MX_PEER, MX_EXTENSION, MX_BODY};
    for (uint32_t i = 0; i < sizeof(k_order) / sizeof(*k_order); i++) expand_role(x, s, &all, k_order[i], d, &peers);
    for (uint32_t i = 0; i < peers.count; i++) expand_one(x, s, peers.items[i], NULL, out);
}

/* The macros of a type give attributes to the members that are written in it, not to those that macros have made. */
static void expand_list(Expander *x, Site *s, AstDecl ***list, uint32_t *count, const AttachedVec *givers) {
    DeclVec out = {0};
    for (uint32_t i = 0; i < *count; i++) {
        const bool made = mx_expansion_of(mx_module(x->cx)->texts, (*list)[i]->text) != NULL;
        expand_one(x, s, (*list)[i], made ? NULL : givers, &out);
    }
    *list = out.items;
    *count = out.count;
}

/* ---- Expressions ---- */

typedef struct Exprs {
    Expander *x;
    TqMap bodies;                      /* what a use is counted in, a function, accessor, closure or initial value -> Site */
    Site top;                          /* outside of them */
    const DsScope *entered;            /* where the expansion that is looked at stands, */
    Site *expansion;                   /* and what the uses in it are counted in; NULL: none is looked at */
} Exprs;

static bool is_hidden(const AstDecl *d) { return (d->mods & (MOD_PRIVATE | MOD_FILEPRIVATE)) != 0; }

/* Closures in an initial value count with the type or the file around it. `is_private`: the name says which file it is. */
static Site *body_of(Exprs *k, const DsScope *scope, bool *is_private) {
    if (k->expansion && scope == k->entered) {
        *is_private = false;
        return k->expansion;
    }
    const DsScope *around = scope;
    while (around && around->closure) around = around->parent;
    *is_private = true;
    if (!around) return &k->top;
    const void *node = around->decl;
    if (!around->accessor && is_type(around->decl)) {
        *is_private = is_hidden(around->decl);
    } else if (scope->closure) {
        node = scope->closure;
    } else if (scope->accessor) {
        const StrView kind = scope->accessor->kind;
        node = scope->accessor;
        *is_private = is_hidden(scope->decl) || sv_eq_cstr(kind, "didSet") || sv_eq_cstr(kind, "willSet");
    } else {
        *is_private = is_hidden(scope->decl);
    }
    Site *s = tq_map_get(&k->bodies, node);
    if (!s) tq_map_put(k->x->cx->arena, &k->bodies, node, s = ONE_NEW(k->x->cx->arena, Site));
    return s;
}

/* A use in an argument is only syntax for the macro around it, but its type counts, and it has a number. */
static DsWalk mark_expr(void *ctx, AstExpr **slot, const DsScope *scope) {
    Exprs *k = ctx;
    Role r;
    bool is_private;
    const Dcl *macro = freestanding_macro(k->x, *slot, &r);
    if (!macro || r.role != MX_EXPRESSION) return DS_GO;
    (*slot)->as.pound.macro = macro->ast;
    (void)count_use(k->x, body_of(k, scope, &is_private), macro, MX_DECLARATION);
    return DS_GO;
}

static void mark_arguments(Exprs *k, AstExpr *e, const DsScope *scope) {
    const DsVisitor v = {.ctx = k, .expr = mark_expr};
    for (uint32_t i = 0; i < e->as.pound.arg_count; i++) ds_walk_expr(&v, &e->as.pound.args[i].value, scope);
    for (uint32_t i = 0; i < e->as.pound.trailer_count; i++) ds_walk_expr(&v, &e->as.pound.trailers[i].closure, scope);
}

static DsWalk enter_expr(void *ctx, AstExpr **slot, const DsScope *scope);
static DsWalk enter_decl(void *ctx, AstDecl **slot, const DsScope *scope);

static DsWalk enter_expr(void *ctx, AstExpr **slot, const DsScope *scope) {
    Exprs *k = ctx;
    Expander *x = k->x;
    AstExpr *e = *slot;
    Role r;
    const Dcl *macro = freestanding_macro(x, e, &r);
    if (!macro || r.role != MX_EXPRESSION) return DS_GO;
    const Attached a = {macro, e->as.pound.text, mx_loc(mx_module(x->cx)->texts, e->as.pound.text)};
    bool is_private;
    Site *s = body_of(k, scope, &is_private);
    const char *name = freestanding_name(x, s, a.text, macro, a.loc, is_private);
    const SourceFile *file = ask(x, &a, use_of(&a, MX_EXPRESSION, name, sv_empty()), "let x = ", "\n");
    if (!file) return DS_SKIP;
    const AstPatternBinding *b = file->decl_count == 1 && file->decls[0]->kind == DECL_LET && file->decls[0]->as.var_decl.binding_count == 1
                                     ? file->decls[0]->as.var_decl.bindings : NULL;
    if (!b || !b->init || b->accessor_count) {
        x->ok = wrong(x->cx, a.loc, "the expansion of a macro is not one expression");
        return DS_SKIP;
    }
    e->as.pound.macro = macro->ast;
    e->as.pound.expansion = b->init;
    mark_arguments(k, e, scope);
    const DsVisitor v = {.ctx = k, .expr = enter_expr, .decl = enter_decl};
    const DsScope *entered = k->entered;
    Site inside = {0}, *expansion = k->expansion;
    k->entered = scope;
    k->expansion = &inside;
    ds_walk_expr(&v, &e->as.pound.expansion, scope);
    k->entered = entered;
    k->expansion = expansion;
    return DS_SKIP;
}

static DsWalk enter_decl(void *ctx, AstDecl **slot, const DsScope *scope) {
    Expander *x = ((Exprs *)ctx)->x;
    const AstDecl *d = *slot;
    if (d->kind == DECL_MACRO) return DS_SKIP;                 /* nothing in it is a use */
    if (one_is_expanded(d)) {
        mark_arguments(ctx, (*slot)->as.pound_decl.expr, scope);
        return DS_SKIP;
    }
    if (d->kind != DECL_FUNC && d->kind != DECL_INIT && d->kind != DECL_SUBSCRIPT) return DS_GO;
    for (uint32_t i = 0; i < d->as.func_decl.param_count; i++) {
        const AstExpr *value = d->as.func_decl.params[i].default_val;
        Role r;
        if (!value || !freestanding_macro(x, value, &r)) continue;
        x->ok = one_refuse(x->cx, ONE_DESUGAR, ONE_WHY_UNSUPPORTED, ONE_CAP_MACROS, value->loc,
                           "a macro as a default value, which every call expands for itself");
    }
    return DS_GO;
}

/* ---- The files ---- */

static MxSource *file_source_of(OneCx *cx, MxModule *m, OneFile *f) {
    if (cx->file < m->file_source_count && m->file_sources[cx->file]) return m->file_sources[cx->file];
    const char *slash = strrchr(f->path, '/');
    MxSource *s = mx_text_add(m->texts, f->text, f->path,
                              one_printf(cx->module->arena, "%s/%s", cx->options->module_name, slash ? slash + 1 : f->path), NULL);
    mx_text_contexts(m->texts, s, f->source, 0);
    if (!m->file_sources && cx->module->file_count) {
        m->file_sources = ONE_NEW_N(cx->module->arena, MxSource *, cx->module->file_count);
        m->file_source_count = cx->module->file_count;
    }
    if (cx->file < m->file_source_count) m->file_sources[cx->file] = s;
    return s;
}

void mx_collect_file(OneCx *cx) {
    OneFile *f = &cx->module->files[cx->file];
    if (!f->source || !f->text.len) return;
    bool any = false;
    for (uint32_t i = 0; i < f->source->decl_count; i++) {
        if (f->source->decls[i]->kind == DECL_POUND_EXPR && !one_is_expanded(f->source->decls[i])) {
            any = true;
            break;
        }
    }
    if (!any) return;
    MxModule *m = mx_module(cx);
    if (!m) return;
    (void)file_source_of(cx, m, f);
    Expander x = {.cx = cx, .ok = true};
    Site site = {0};
    Arena *arena = cx->module->arena;
    for (uint32_t i = 0; i < f->source->decl_count; i++) {
        AstDecl *d = f->source->decls[i];
        if (d->kind != DECL_POUND_EXPR || one_is_expanded(d)) continue;
        AstExpr *e = d->as.pound_decl.expr;
        const uint32_t ref_before = cx->refusals.count;
        Role r;
        const Dcl **macros = NULL;
        const uint32_t macro_count = freestanding_macros(&x, e, &r, &macros);
        cx->refusals.count = ref_before;
        if (!macro_count || r.role != MX_DECLARATION) continue;
        const SrcLoc loc = mx_loc(m->texts, e->as.pound.text);
        const Attached a = {macros[0], e->as.pound.text, loc};
        MxUse u = use_of(&a, MX_DECLARATION, freestanding_name(&x, &site, e->as.pound.text, macros[0], loc, true), sv_empty());
        if (d->attrs.count || d->mods) u.whole = d->text;
        if (!u.discriminator) continue;
        for (uint32_t k = 0; k < macro_count && k <= 26; k++) {
            MxUse uk = u;
            uk.macro = macros[k];
            if (macro_count > 1) {
                char *text = arena_copy_bytes(arena, u.discriminator, strlen(u.discriminator));
                text[strlen(text) - 1] = (char)('a' + k);
                uk.discriminator = text;
                uk.column = loc.col + k + 1;
            }
            if (!implementation(cx, macros[k], &uk.module, &uk.type)) continue;
            if (mx_serves(m->host, uk.module) && mx_try_native_preview(NULL, m->texts, &uk, NULL)) continue;
            const char *why = NULL;
            const char *msg = mx_request(arena, m->texts, &uk, m->configuration, &why);
            if (msg) *ONE_PUSH(arena, &m->prefetch) = (MxPrefetchJob){uk.module, sv_from_cstr(msg)};
        }
    }
}

void mx_prefetch_collected(OneCx *cx) {
    MxModule *m = cx->module->macros;
    if (!m || m->prefetch.count < 8u) return;
    mx_host_prefetch(m->host, m->prefetch.items, m->prefetch.count);
    m->prefetch.count = 0;
}

bool mx_expand_file(OneCx *cx) {
    OneFile *f = &cx->module->files[cx->file];
    MxModule *m = mx_module(cx);
    if (!m || !f->source || !f->text.len) return true;
    (void)file_source_of(cx, m, f);
    Expander x = {.cx = cx, .ok = true};
    Site site = {0};
    expand_list(&x, &site, &f->source->decls, &f->source->decl_count, NULL);
    /* Extensions may use macros themselves. */
    DeclVec more = {0};
    for (uint32_t i = 0; i < x.extensions.count; i++) expand_one(&x, &site, x.extensions.items[i], NULL, &more);
    append(&x, &f->source->decls, &f->source->decl_count, more.items, more.count);
    Exprs k = {.x = &x};
    ds_walk_file(&(DsVisitor){.ctx = &k, .expr = enter_expr, .decl = enter_decl}, f->source);
    return x.ok;
}

/* ---- Which macro was meant ---- */

static bool is_among(const AstMacroChoice *c, const AstDecl *d) {
    for (uint32_t i = 0; i < c->decl_count; i++) if (c->decls[i] == d) return true;
    return false;
}

static bool choose(OneCx *cx, const AstDecl *use, AstDecl **decls, uint32_t count) {
    const AstExpr *e = use->as.pound_decl.expr;
    const uint32_t of = e->as.pound.choice_count;
    const AstMacroChoice *meant = NULL;
    const SrcLoc loc = mx_loc(mx_module(cx)->texts, e->as.pound.text);
    for (uint32_t i = 0; i < of; i++) {
        const AstMacroChoice *c = &e->as.pound.choices[i];
        if (e->as.pound.macro == c->macro) {
            meant = c;
            continue;
        }
        if (of > 1) tq_forget_errors(cx, cx->file, loc.line, loc.col + i + 1);
        for (uint32_t k = 0; k < count; k++) {
            if (decls[k] && is_among(c, decls[k])) {
                dcl_forget(cx, decls[k]);
                decls[k] = NULL;
            }
        }
    }
    /* In its arguments, or in what the macro that is meant has made of them. */
    SrcLoc at;
    const char *wrong_here = tq_error_between(cx, cx->file, loc, mx_loc_behind(mx_module(cx)->texts, e->as.pound.text), &at);
    if (wrong_here) return one_refuse(cx, ONE_CHECK, ONE_WHY_SOURCE, ONE_CAP_MACROS, at, "%s", wrong_here);
    if (!meant) {
        return one_refuse(cx, ONE_DESUGAR, ONE_WHY_UNKNOWN, ONE_CAP_MACROS, loc,
                                                        "the checker cannot tell which macro is meant");
    }
    if (meant->why) return one_refuse(cx, ONE_DESUGAR, ONE_WHY_SOURCE, ONE_CAP_MACROS, loc, "%s", meant->why);
    if (of == 1 || !meant->decl_count) return true;
    const char *made = mx_expansion_of(mx_module(cx)->texts, meant->decls[0]->text);
    if (made) mx_text_rename(mx_module(cx)->texts, meant->decls[0]->text, made);
    return true;
}

bool mx_choose(OneCx *cx) {
    SourceFile *source = cx->module->files[cx->file].source;
    bool any = false, ok = true;
    for (uint32_t i = 0; source && i < source->decl_count; i++) any |= one_is_expanded(source->decls[i]);
    if (!any) return true;
    if (!tq_opens(cx)) return false;
    const uint32_t count = source->decl_count;
    AstDecl **decls = ONE_NEW_N(cx->module->arena, AstDecl *, count);
    memcpy(decls, source->decls, count * sizeof(*decls));
    for (uint32_t i = 0; i < count; i++) {
        if (!decls[i] || !one_is_expanded(decls[i])) continue;
        ok = choose(cx, decls[i], decls, count) && ok;
        decls[i] = NULL;
    }
    source->decls = decls;
    source->decl_count = 0;
    for (uint32_t i = 0; i < count; i++) if (decls[i]) decls[source->decl_count++] = decls[i];
    return ok;
}
