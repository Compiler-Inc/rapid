/*
 * tt_print.c: the typed tree as text. tt_parse.c reads exactly this; the grammar is at the end of tt.h.
 *
 * Numbers that mean nothing outside one body (holes, labels of jump targets) are given anew in the order in which they
 * appear, so that equal trees give equal texts. What a body has by its declaration is left out.
 */
#include "tt_priv.h"

const char *const tt_accessor_words[DCL_ACC_COUNT] = {
    [DCL_GET] = "get", [DCL_SET] = "set", [DCL_MODIFY] = "modify", [DCL_READ] = "read", [DCL_WILL_SET] = "willSet",
    [DCL_DID_SET] = "didSet", [DCL_INIT_ACC] = "init", [DCL_ADDRESS] = "address", [DCL_MUT_ADDRESS] = "mutableAddress",
    [DCL_BORROW] = "borrow", [DCL_MUTATE] = "mutate",
};
const char *const tt_dispatch_words[TT_VALUE + 1] = {
    [TT_DIRECT] = "direct", [TT_CLASS] = "class", [TT_SUPER] = "super", [TT_WITNESS] = "witness", [TT_OBJC] = "objc",
    [TT_OBJC_SUPER] = "objc_super", [TT_VALUE] = "value",
};
const char *const tt_capture_words[TT_CAP_METATYPE + 1] = {
    [TT_CAP_VALUE] = "value", [TT_CAP_BOX] = "box", [TT_CAP_ADDRESS] = "address", [TT_CAP_WEAK] = "weak",
    [TT_CAP_UNOWNED] = "unowned", [TT_CAP_UNMANAGED] = "unmanaged", [TT_CAP_METATYPE] = "metatype",
};
const char *const tt_kp_words[TT_KP_TUPLE + 1] = {
    [TT_KP_STORED] = "stored", [TT_KP_COMPUTED] = "computed", [TT_KP_CHAIN] = "chain", [TT_KP_FORCE] = "force",
    [TT_KP_WRAP] = "wrap", [TT_KP_TUPLE] = "tuple",
};
const char *const tt_ref_words[TY_REF_UNMANAGED + 1] = {
    [TY_REF_WEAK] = "weak", [TY_REF_UNOWNED] = "unowned", [TY_REF_UNMANAGED] = "unmanaged",
};
const char *const tt_own_words[TY_OWN_SHARED + 1] = {
    [TY_OWN_DEFAULT] = "default", [TY_OWN_BORROWING] = "borrowing", [TY_OWN_CONSUMING] = "consuming",
    [TY_OWN_INOUT] = "inout", [TY_OWN_SHARED] = "__shared",
};
/* IMPLICIT is not written: that the text made a declaration says nothing about it. */
const char *const tt_dcl_flag_words[TT_DCL_FLAG_WORDS] = {
    "static", "final", "override", "mutating", "consuming", "borrowing", "let", NULL, "objc", "dynamic", "optional",
    "required", "convenience", "failable", "iuo", "indirect", "frozen", "resilient", "transparent", "inlinable",
    "unavailable", "marker", "class_bound", "default_actor", "main", "noncopyable", "lazy", "async", "throws",
    "raw_layout", "isolated_deinit",
};

typedef struct Printer {
    OneCx *cx;
    OneText *out;
    TtMap outside;              /* Dcl to its text, for what is not in a body; for the whole file */
    TtMap locals, labels, holes;
    TtNames counts;
    uint32_t label_count, hole_count;
    uint32_t indent;
} Printer;

/* ---- Names ---- */

static OneText new_text(OneCx *cx) {
    OneText t = {cx->arena, NULL, 0, 0};
    one_text(&t, "%s", "");
    return t;
}

/* Backticks where the name could be taken for a numbered or a global one. */
const char *tt_local_name(OneCx *cx, TtNames *counts, const Dcl *d) {
    OneText t = new_text(cx);
    bool plain = d->name.len > 0;
    for (uint32_t i = 0; i < d->name.len; i++)
        if (strchr("`~.", d->name.ptr[i])) plain = false;
    if (d->name.len && !plain) one_text(&t, "`");
    if (d->name.len) one_text_sv(&t, d->name);
    else one_text(&t, "_");
    if (d->name.len && !plain) one_text(&t, "`");
    void **slot = tt_names_at(counts, sv_make(t.items, t.count));
    uintptr_t n = (uintptr_t)*slot + 1;
    *slot = (void *)n;
    return n == 1 ? t.items : one_printf(cx->arena, "%s~%u", t.items, (unsigned)n);
}

static bool is_type_name(const Dcl *d) {
    return dcl_is_type(d) || d->kind == DCL_PROTOCOL || d->kind == DCL_TYPEALIAS || d->kind == DCL_ASSOC;
}

/* Whether the text can point at `d` by its full name, or has to declare it. A variable that no lookup finds stands in
 * some block, whatever its parent is. */
static bool is_outside(Printer *p, const Dcl *d) {
    if (d->kind == DCL_PARAM || dcl_is_local(d)) return is_type_name(d);
    if (d->kind != DCL_VAR || dcl_nominal(p->cx, d)) return true;
    return tt_find_dcl(p->cx, sv_from_cstr(dcl_full_name(p->cx, d)), NULL) == d;
}

/* Overloads are told apart by the type, which stands behind every function, init and subscript. */
static const char *outside_text(Printer *p, const Dcl *d) {
    OneText t = new_text(p->cx);
    const Dcl *typed = d->kind == DCL_ACCESSOR && d->parent ? d->parent : d;
    one_text(&t, "@\"%s\"", dcl_full_name(p->cx, d));
    if (typed->kind == DCL_FUNC || typed->kind == DCL_INIT || typed->kind == DCL_SUBSCRIPT) {
        one_text(&t, "#\"");
        ty_print(&t, dcl_type(p->cx, typed));
        one_text(&t, "\"");
    }
    return t.items;
}

static const char *local_name(Printer *p, const Dcl *d) {
    void **slot = tt_map_at(&p->locals, d);
    if (!*slot) *slot = (void *)(uintptr_t)tt_local_name(p->cx, &p->counts, d);
    return *slot;
}

static const char *dcl_text(Printer *p, const Dcl *d) {
    const char *known = tt_map_get(&p->outside, d);
    if (known) return known;
    if (tt_map_get(&p->locals, d) || !is_outside(p, d)) return one_printf(p->cx->arena, "@\"%s\"", local_name(p, d));
    const char *text = outside_text(p, d);
    *tt_map_at(&p->outside, d) = (void *)(uintptr_t)text;
    return text;
}

/* ---- Pieces: each starts with a space ---- */

static void put_key(Printer *p, const char *key) {
    if (key) one_text(p->out, " %s=", key);
    else one_text(p->out, " ");
}

static void put_flag(Printer *p, bool set, const char *word) {
    if (set) one_text(p->out, " %s", word);
}

static void put_quoted(Printer *p, const char *key, StrView s) {
    put_key(p, key);
    one_text(p->out, "\"");
    uint32_t from = 0;
    for (uint32_t i = 0; i < s.len; i++) {
        unsigned char c = (unsigned char)s.ptr[i];
        if (c >= 0x20 && c != 0x7f && c != '"' && c != '\\') continue;
        one_text_sv(p->out, sv_make(s.ptr + from, i - from));
        if (c == '"' || c == '\\') one_text(p->out, "\\%c", c);
        else one_text(p->out, "\\x%02x", c);
        from = i + 1;
    }
    if (from < s.len) one_text_sv(p->out, sv_make(s.ptr + from, s.len - from));
    one_text(p->out, "\"");
}

static void put_ty(Printer *p, const char *key, const Ty *t) {
    if (!t) return;
    put_key(p, key);
    one_text(p->out, "\"");
    ty_print(p->out, t);
    one_text(p->out, "\"");
}

static void put_subs(Printer *p, const Substs *subs) {
    if (!subs) return;
    one_text(p->out, " subs=\"");
    ty_print_substs(p->out, subs);
    one_text(p->out, "\"");
}

static void put_conf(Printer *p, const char *key, const Conf *c) {
    if (!c) return;
    put_key(p, key);
    one_text(p->out, "\"");
    ty_print_conf(p->out, c);
    one_text(p->out, "\"");
}

static void put_dcl(Printer *p, const char *key, const Dcl *d) {
    if (!d) return;
    put_key(p, key);
    one_text(p->out, "%s", dcl_text(p, d));
}

static void put_loc(Printer *p, const char *key, SrcLoc loc) {
    if (loc.line) one_text(p->out, " %s=%u:%u", key, loc.line, loc.col);
}

static void put_hole(Printer *p, const char *key, uint32_t hole) {
    if (!hole) return;
    void **slot = tt_map_at(&p->holes, (const void *)((uintptr_t)hole << 3));
    if (!*slot) *slot = (void *)(uintptr_t)++p->hole_count;
    one_text(p->out, " %s=%u", key, (unsigned)(uintptr_t)*slot);
}

static void put_iso(Printer *p, const char *key, DclIso iso) {
    static const char *const words[] = {
        [DCL_ISO_NONE] = "none", [DCL_ISO_CALLER] = "caller", [DCL_ISO_SELF] = "self", [DCL_ISO_PARAM] = "param",
        [DCL_ISO_ERASED] = "erased", [DCL_ISO_UNKNOWN] = "unknown",
    };
    if (iso.kind == DCL_ISO_GLOBAL_ACTOR) {
        put_ty(p, key, iso.actor);
        return;
    }
    put_key(p, key);
    one_text(p->out, "%s", words[iso.kind]);
    if (iso.kind == DCL_ISO_PARAM && iso.param) one_text(p->out, ":%u", iso.param);
}

/* Stands for what the stack has no room for. No reader takes it. */
#define TOO_DEEP "(?too_deep)"

static void put_expr(Printer *p, const char *key, const TtExpr *e);
static void put_stmts(Printer *p, const char *key, TtStmt *const *items, uint32_t count);
static void put_stmt(Printer *p, const TtStmt *s);
static void put_body_rest(Printer *p, const TtBody *b, const Ty *default_type, const char *loc_key);

static void put_exprs(Printer *p, const char *key, TtExpr *const *items, uint32_t count) {
    put_key(p, key);
    one_text(p->out, "{");
    for (uint32_t i = 0; i < count; i++) put_expr(p, NULL, items[i]);
    one_text(p->out, " }");
}

/* A child that may be missing, and is then left out. */
static void put_opt(Printer *p, const char *key, const TtExpr *e) {
    if (e) put_expr(p, key, e);
}

static void put_ref(Printer *p, const TtRef *r) {
    put_dcl(p, "ref", r->decl);
    put_subs(p, r->subs);
    if (r->dispatch != TT_DIRECT)
        one_text(p->out, " dispatch=%s", (unsigned)r->dispatch <= TT_VALUE ? tt_dispatch_words[r->dispatch] : "?");
    put_conf(p, "conf", r->conf);
    put_flag(p, r->allocating, "allocating");
    put_flag(p, r->direct_storage, "direct");
    put_opt(p, "base", r->base);
}

/* The init of a literal. Its conformance is that of the literal, so only what differs from a plain init is written. */
static void put_init(Printer *p, const TtRef *r) {
    if (!r->decl) return;
    put_dcl(p, "init", r->decl);
    put_subs(p, r->subs);
    if (r->dispatch != TT_DIRECT)
        one_text(p->out, " dispatch=%s", (unsigned)r->dispatch <= TT_VALUE ? tt_dispatch_words[r->dispatch] : "?");
    put_flag(p, r->allocating, "allocating");
}

static void put_hop(Printer *p, const TtHop *hop) {
    if (!hop->needed) return;
    put_iso(p, "hop", hop->to);
    put_opt(p, "actor", hop->actor);
}

static void put_args(Printer *p, const TtArg *args, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) {
        if (args[i].kind == TT_ARG_PACK) put_exprs(p, "pack", args[i].items, args[i].item_count);
        else put_expr(p, args[i].kind == TT_ARG_VARIADIC ? "variadic" : args[i].local_default ? "local_default" : NULL, args[i].expr);
    }
}

static void put_order(Printer *p, const TtCall *c) {
    bool as_written = c->order != NULL;
    for (uint32_t i = 0; as_written && i < c->arg_count; i++) as_written = c->order[i] == i;
    if (as_written || !c->arg_count) return;
    one_text(p->out, " order=\"");
    for (uint32_t i = 0; c->order && i < c->arg_count; i++) one_text(p->out, i ? " %u" : "%u", c->order[i]);
    one_text(p->out, "\"");
}

static void put_effects(Printer *p, bool can_throw, bool is_async) {
    put_flag(p, can_throw, "throws");
    put_flag(p, is_async, "async");
}

static void put_call(Printer *p, const TtCall *c) {
    if (c->callee.dispatch == TT_VALUE && !c->callee.decl) put_opt(p, "value", c->value);
    else put_ref(p, &c->callee);
    put_ty(p, "func", c->func_type);
    put_order(p, c);
    put_effects(p, c->can_throw, c->is_async);
    put_hop(p, &c->hop);
    put_args(p, c->args, c->arg_count);
}

static void put_confs(Printer *p, const char *key, const Conf *const *confs, uint32_t count) {
    if (!count) return;
    one_text(p->out, " %s={", key);
    for (uint32_t i = 0; i < count; i++) put_conf(p, NULL, confs[i]);
    one_text(p->out, " }");
}

static void put_keypath(Printer *p, const TtKeyPath *k) {
    put_ty(p, "root", k->root);
    put_ty(p, "value", k->value);
    for (uint32_t i = 0; i < k->part_count; i++) {
        const TtKeyPathPart *part = &k->parts[i];
        one_text(p->out, " (%s", (unsigned)part->kind <= TT_KP_TUPLE ? tt_kp_words[part->kind] : "?");
        put_ty(p, "ty", part->type);
        if (part->kind == TT_KP_TUPLE) one_text(p->out, " index=%u", part->index);
        if (part->kind == TT_KP_STORED || part->kind == TT_KP_COMPUTED) put_ref(p, &part->ref);
        if (part->arg_count) {
            one_text(p->out, " args={");
            put_args(p, part->args, part->arg_count);
            one_text(p->out, " }");
        }
        if (part->equatable) put_confs(p, "equatable", part->equatable, part->arg_count);
        if (part->hashable) put_confs(p, "hashable", part->hashable, part->arg_count);
        one_text(p->out, ")");
    }
}

static void put_convert(Printer *p, const TtExpr *e) {
    const char *how = tt_conv_name(e->as.convert.how);
    one_text(p->out, " how=%s", how ? how : "?");
    put_flag(p, e->as.convert.is_explicit, "explicit");
    put_confs(p, "confs", e->as.convert.confs, e->as.convert.conf_count);
    put_hole(p, "hole", e->as.convert.hole);
    put_opt(p, "inner", e->as.convert.inner);
    put_hole(p, "hole2", e->as.convert.hole2);
    put_opt(p, "inner2", e->as.convert.inner2);
    if (e->as.convert.elem_count) put_exprs(p, "elems", e->as.convert.elems, e->as.convert.elem_count);
    put_expr(p, NULL, e->as.convert.expr);
}

static void put_expr_fields(Printer *p, const TtExpr *e) {
    switch (tt_expr_shape(e->kind)) {
    case TT_SH_LIT:
        put_quoted(p, "text", e->as.lit.text);
        put_flag(p, e->as.lit.negative, "negative");
        put_conf(p, "conf", e->as.lit.conf);
        put_init(p, &e->as.lit.init);
        put_ty(p, "raw", e->as.lit.raw);
        break;
    case TT_SH_LIST:
        put_conf(p, "conf", e->as.list.conf);
        put_init(p, &e->as.list.init);
        for (uint32_t i = 0; i < e->as.list.count; i++) put_expr(p, NULL, e->as.list.items[i]);
        break;
    case TT_SH_REF: put_ref(p, &e->as.ref); break;
    case TT_SH_CALL: put_call(p, &e->as.call); break;
    case TT_SH_ELEM:
        one_text(p->out, " index=%u", e->as.elem.index);
        put_expr(p, NULL, e->as.elem.base);
        break;
    case TT_SH_LOAD:
        put_effects(p, e->as.load.can_throw, e->as.load.is_async);
        put_hop(p, &e->as.load.hop);
        put_expr(p, NULL, e->as.load.place);
        break;
    case TT_SH_UNARY: put_expr(p, NULL, e->as.unary); break;
    case TT_SH_BINARY:
        put_expr(p, NULL, e->as.binary.lhs);
        put_expr(p, NULL, e->as.binary.rhs);
        break;
    case TT_SH_TERNARY:
        put_expr(p, NULL, e->as.ternary.cond);
        put_expr(p, NULL, e->as.ternary.yes);
        put_expr(p, NULL, e->as.ternary.no);
        break;
    case TT_SH_STMT:
        put_key(p, NULL);
        put_stmt(p, e->as.stmt);
        break;
    case TT_SH_CLOSURE:
        if (e->as.closure) put_body_rest(p, e->as.closure, e->ty, "from");
        break;
    case TT_SH_KEYPATH:
        if (e->as.keypath) put_keypath(p, e->as.keypath);
        break;
    case TT_SH_CAST:
        put_ty(p, "to", e->as.cast.to);
        put_flag(p, e->as.cast.bridges, "bridges");
        put_expr(p, NULL, e->as.cast.expr);
        break;
    case TT_SH_CONVERT: put_convert(p, e); break;
    case TT_SH_OPEN:
        put_hole(p, "hole", e->as.open.hole);
        if (e->as.open.opened_id) one_text(p->out, " opened=%u", e->as.open.opened_id);
        put_expr(p, "value", e->as.open.value);
        put_expr(p, "body", e->as.open.body);
        break;
    case TT_SH_BUILTIN:
        put_quoted(p, "name", e->as.builtin.name);
        put_subs(p, e->as.builtin.subs);
        for (uint32_t i = 0; i < e->as.builtin.arg_count; i++) put_expr(p, NULL, e->as.builtin.args[i]);
        break;
    case TT_SH_HOLE: put_hole(p, "hole", e->as.hole); break;
    case TT_SH_AVAILABLE: {
        uint32_t v = e->as.available.version;
        one_text(p->out, " version=\"%u.%u.%u\"", v >> 16, (v >> 8) & 255, v & 255);
        put_flag(p, e->as.available.negated, "negated");
        break;
    }
    case TT_SH_DEFAULT_ARG:
        put_dcl(p, "func", e->as.default_arg.func);
        one_text(p->out, " param=%u", e->as.default_arg.param);
        put_subs(p, e->as.default_arg.subs);
        break;
    default: break;
    }
}

static void put_expr(Printer *p, const char *key, const TtExpr *e) {
    put_key(p, key);
    if (!e) {
        one_text(p->out, "(none)");
        return;
    }
    if (!tt_stack_left()) {
        one_text(p->out, TOO_DEEP);
        return;
    }
    const char *name = tt_expr_name(e->kind);
    one_text(p->out, "(%s", name ? name : "?");
    put_ty(p, "ty", e->ty);
    put_flag(p, e->lvalue, "lvalue");
    put_loc(p, "loc", e->loc);
    put_expr_fields(p, e);
    one_text(p->out, ")");
}

/* ---- Patterns ---- */

/* Of a declaration that the text makes. `let` has a word of its own at most places. */
static void put_dcl_flags(Printer *p, uint32_t flags) {
    for (uint32_t i = 0; i < TT_DCL_FLAG_WORDS; i++)
        if (flags >> i & 1 && tt_dcl_flag_words[i]) one_text(p->out, " %s", tt_dcl_flag_words[i]);
}

static void put_var_pat(Printer *p, const Dcl *d) {
    DclStorage s = {0};
    if (!d) return;
    one_text(p->out, d->flags & DCL_F_LET ? " let" : " var");
    if (!is_outside(p, d)) put_dcl_flags(p, d->flags & ~(uint32_t)DCL_F_LET);
    put_dcl(p, NULL, d);
    if (dcl_storage(p->cx, d, &s) && s.is_ref) one_text(p->out, " ref=%s", tt_ref_words[s.ref]);
}

static void put_pat(Printer *p, const char *key, const TtPat *pat) {
    put_key(p, key);
    if (!pat) {
        one_text(p->out, "(none)");
        return;
    }
    const char *name = tt_pat_name(pat->kind);
    one_text(p->out, "(%s", name ? name : "?");
    put_ty(p, "ty", pat->ty);
    put_loc(p, "loc", pat->loc);
    if (pat->kind == TT_P_VAR) put_var_pat(p, pat->decl);
    else put_dcl(p, "ref", pat->decl);
    if (pat->kind == TT_P_BOOL) one_text(p->out, pat->value ? " true" : " false");
    put_ty(p, "to", pat->cast);
    put_hole(p, "hole", pat->hole);
    put_opt(p, NULL, pat->match);
    for (uint32_t i = 0; i < pat->sub_count; i++) put_pat(p, NULL, pat->subs[i]);
    one_text(p->out, ")");
}

/* ---- Statements ---- */

static void new_line(Printer *p) {
    one_text(p->out, "\n%*s", (int)(p->indent * 2), "");
}

static void put_stmts(Printer *p, const char *key, TtStmt *const *items, uint32_t count) {
    put_key(p, key);
    one_text(p->out, "{");
    p->indent++;
    for (uint32_t i = 0; i < count; i++) {
        new_line(p);
        put_stmt(p, items[i]);
    }
    p->indent--;
    if (count) new_line(p);
    else one_text(p->out, " ");
    one_text(p->out, "}");
}

static void put_conds(Printer *p, const TtCond *conds, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) {
        if (conds[i].kind == TT_COND_BOOL) {
            put_expr(p, "cond", conds[i].expr);
            continue;
        }
        one_text(p->out, " cond=(match");
        put_pat(p, "pat", conds[i].pat);
        put_expr(p, NULL, conds[i].expr);
        one_text(p->out, ")");
    }
}

static void put_clauses(Printer *p, const TtClause *clauses, uint32_t count) {
    p->indent++;
    for (uint32_t i = 0; i < count; i++) {
        const TtClause *c = &clauses[i];
        new_line(p);
        one_text(p->out, "(clause");
        put_loc(p, "loc", c->loc);
        put_flag(p, c->is_default, "default");
        put_flag(p, c->is_unknown, "unknown");
        for (uint32_t j = 0; j < c->pat_count; j++) {
            put_pat(p, "pat", c->pats[j]);
            if (c->wheres) put_opt(p, "where", c->wheres[j]);
        }
        put_stmts(p, "do", c->body, c->body_count);
        one_text(p->out, ")");
    }
    p->indent--;
}

static void put_target(Printer *p, const TtStmt *target) {
    void *label = target ? tt_map_get(&p->labels, target) : NULL;
    if (label) one_text(p->out, " to=%u", (unsigned)(uintptr_t)label);
    else one_text(p->out, " to=none");
}

static void put_for(Printer *p, const TtStmt *s) {
    put_flag(p, s->as.for_in.is_async, "async");
    put_flag(p, s->as.for_in.by_value, "by_value");
    put_pat(p, "pat", s->as.for_in.pat);
    put_expr(p, "iterator", s->as.for_in.make_iterator);
    put_hole(p, "hole", s->as.for_in.hole);
    put_opt(p, "next", s->as.for_in.next);
    put_opt(p, "where", s->as.for_in.where);
    put_stmts(p, "do", s->as.for_in.items, s->as.for_in.count);
}

static void put_local_func(Printer *p, const TtBody *b) {
    if (!b) return;
    if (b->decl) {
        put_dcl(p, NULL, b->decl);
        if (!is_outside(p, b->decl)) put_dcl_flags(p, b->decl->flags);
    }
    put_ty(p, "ty", b->type);
    put_body_rest(p, b, b->type, "from");
}

static void put_stmt_fields(Printer *p, const TtStmt *s) {
    switch (tt_stmt_shape(s->kind)) {
    case TT_SH_S_EXPR: put_opt(p, NULL, s->as.expr); break;
    case TT_SH_S_LET:
        put_pat(p, "pat", s->as.let_var.pat);
        put_opt(p, "init", s->as.let_var.init);
        break;
    case TT_SH_S_FUNC: put_local_func(p, s->as.func); break;
    case TT_SH_S_DECL: put_dcl(p, NULL, s->as.decl); break;
    case TT_SH_S_TARGET: put_target(p, s->as.target); break;
    case TT_SH_S_FALL: one_text(p->out, " to=%u", s->as.fall); break;
    case TT_SH_S_BLOCK: put_stmts(p, NULL, s->as.block.items, s->as.block.count); break;
    case TT_SH_S_IF:
        put_conds(p, s->as.if_.conds, s->as.if_.cond_count);
        if (s->kind == TT_S_IF || s->as.if_.then_count)
            put_stmts(p, "then", s->as.if_.then_items, s->as.if_.then_count);
        if (s->kind == TT_S_GUARD || s->as.if_.else_count)
            put_stmts(p, "else", s->as.if_.else_items, s->as.if_.else_count);
        break;
    case TT_SH_S_LOOP:
        put_conds(p, s->as.loop.conds, s->as.loop.cond_count);
        put_stmts(p, "do", s->as.loop.items, s->as.loop.count);
        break;
    case TT_SH_S_FOR: put_for(p, s); break;
    case TT_SH_S_SWITCH:
        put_expr(p, "subject", s->as.switch_.subject);
        put_clauses(p, s->as.switch_.clauses, s->as.switch_.clause_count);
        break;
    case TT_SH_S_DO:
        put_ty(p, "thrown", s->as.do_.thrown);
        put_flag(p, s->as.do_.exhaustive, "exhaustive");
        put_stmts(p, "do", s->as.do_.items, s->as.do_.count);
        put_clauses(p, s->as.do_.catches, s->as.do_.catch_count);
        break;
    default: break;
    }
}

static void put_stmt(Printer *p, const TtStmt *s) {
    if (!s) {
        one_text(p->out, "(none)");
        return;
    }
    if (!tt_stack_left()) {
        one_text(p->out, TOO_DEEP);
        return;
    }
    const char *name = tt_stmt_name(s->kind);
    void *label = tt_map_get(&p->labels, s);
    one_text(p->out, "(%s", name ? name : "?");
    put_loc(p, "loc", s->loc);
    if (label) one_text(p->out, " id=%u", (unsigned)(uintptr_t)label);
    put_stmt_fields(p, s);
    one_text(p->out, ")");
}

/* ---- Bodies ---- */

static void put_params(Printer *p, const TtBody *b) {
    const TyFunc *f = ty_is(b->type, TY_FUNC) ? &b->type->as.func : NULL;
    const DclParam *known = NULL;
    uint32_t known_count = 0;
    if (!b->decl || !dcl_params(p->cx, b->decl, &known, &known_count)) known_count = 0;
    one_text(p->out, " params={");
    for (uint32_t i = 0; i < b->param_count; i++) {
        const Dcl *d = b->params[i];
        bool self = b->has_self && i + 1 == b->param_count;
        one_text(p->out, " (param");
        if (d) {
            put_dcl(p, NULL, d);
            put_ty(p, "ty", dcl_type(p->cx, d));
            put_dcl_flags(p, d->flags);
        }
        put_flag(p, self, "self");
        if (!self && f && i < f->param_count && f->params[i].own != TY_OWN_DEFAULT)
            one_text(p->out, " own=%s", tt_own_words[f->params[i].own]);
        if (i < known_count && known[i].label.len) put_quoted(p, "label", known[i].label);
        one_text(p->out, ")");
    }
    one_text(p->out, " }");
}

/* A captured variable that gets a new declaration inside is a `let`, a weak one a `var`: other flags are written. */
static void put_inner(Printer *p, const TtCapture *c) {
    if (!c->inner || c->inner == c->var) return;
    put_dcl(p, "inner", c->inner);
    bool is_let = c->inner->flags & DCL_F_LET;
    if (is_let != (c->kind != TT_CAP_WEAK)) one_text(p->out, is_let ? " let" : " var");
    put_dcl_flags(p, c->inner->flags & ~(uint32_t)DCL_F_LET);
}

static void put_captures(Printer *p, const TtBody *b) {
    if (!b->capture_count) return;
    one_text(p->out, " captures={");
    for (uint32_t i = 0; i < b->capture_count; i++) {
        const TtCapture *c = &b->captures[i];
        one_text(p->out, " (%s", (unsigned)c->kind <= TT_CAP_METATYPE ? tt_capture_words[c->kind] : "?");
        put_dcl(p, "var", c->var);
        put_inner(p, c);
        put_ty(p, "ty", c->type);
        if (c->is_actor) one_text(p->out, " actor");
        put_opt(p, "init", c->init);
        one_text(p->out, ")");
    }
    one_text(p->out, " }");
}

static bool same_params(const TtBody *b, const TtBodyFacts *f) {
    if (b->param_count != f->param_count || b->has_self != f->has_self) return false;
    for (uint32_t i = 0; i < b->param_count; i++)
        if (b->params[i] != f->params[i]) return false;
    return true;
}

/* Names the parameters in their order, as the reader does. */
static void name_params(Printer *p, const TtBody *b) {
    for (uint32_t i = 0; i < b->param_count; i++)
        if (b->params[i]) (void)local_name(p, b->params[i]);
}

static void put_sig(Printer *p, const GenSig *sig, const GenSig *usual) {
    if (sig == usual) return;
    if (!sig) {
        one_text(p->out, " sig=none");
        return;
    }
    one_text(p->out, " sig=\"");
    ty_print_sig(p->out, sig);
    one_text(p->out, "\"");
}

/* Everything after the declaration, except what goes without saying: `usual_type`, and for a body that others can find
 * what its declaration says. A local function writes all of it, since the text is all there is of it. */
static void put_body_rest(Printer *p, const TtBody *b, const Ty *usual_type, const char *loc_key) {
    TtBodyFacts facts;
    bool outside = b->decl && is_outside(p, b->decl);
    (void)tt_body_facts(p->cx, outside ? b->decl : NULL, b->outer, &facts);
    if (!facts.type) facts.type = usual_type;
    if (b->type != facts.type) put_ty(p, "type", b->type);
    put_sig(p, b->sig, facts.sig);
    if (b->number || b->outer) one_text(p->out, " number=%u", b->number);
    put_flag(p, b->autoclosure, "auto");
    if (!tt_iso_same(b->iso, facts.iso)) put_iso(p, "iso", b->iso);
    put_flag(p, b->checks_actor, "checks_actor");
    put_flag(p, b->older, "older");
    if (b->refused) one_text(p->out, " refused=\"\"");
    put_loc(p, loc_key, b->loc);
    put_loc(p, "end", b->end);
    if (b->symbol) put_quoted(p, "symbol", sv_from_cstr(b->symbol));
    if (same_params(b, &facts)) name_params(p, b);
    else put_params(p, b);
    put_captures(p, b);
    put_stmts(p, NULL, b->stmts, b->stmt_count);
}

/* ---- Whole texts ---- */

static bool note_target(void *ctx, const TtStmt *s) {
    Printer *p = ctx;
    if (tt_stmt_shape(s->kind) == TT_SH_S_TARGET && s->as.target) *tt_map_at(&p->labels, s->as.target) = p;
    return true;
}

static bool number_target(void *ctx, const TtStmt *s) {
    Printer *p = ctx;
    if (tt_map_get(&p->labels, s)) *tt_map_at(&p->labels, s) = (void *)(uintptr_t)++p->label_count;
    return true;
}

/* Local names, holes and labels begin again. A target that is not in the tree keeps no label: `to=none`. */
static void start_item(Printer *p, const TtBody *b, const TtExpr *e) {
    Arena *arena = p->cx->arena;
    p->locals = (TtMap){arena, NULL, 0, 0};
    p->labels = p->locals;
    p->holes = p->locals;
    p->counts = (TtNames){arena, NULL, 0, 0};
    p->label_count = p->hole_count = 0;
    const TtVisit mark = {.ctx = p, .stmt = note_target}, number = {.ctx = p, .stmt = number_target};
    tt_walk_body(&mark, b);
    tt_walk_expr(&mark, e);
    tt_walk_body(&number, b);
    tt_walk_expr(&number, e);
    for (uint32_t i = 0; i < p->labels.cap; i++)
        if (p->labels.slots[i].value == p) p->labels.slots[i].value = NULL;
}

static Printer new_printer(OneCx *cx, OneText *out) {
    Printer p = {.cx = cx, .out = out, .outside = {cx->arena, NULL, 0, 0}};
    return p;
}

static void put_top_body(Printer *p, const char *word, const TtBody *b) {
    start_item(p, b, NULL);
    one_text(p->out, "%s", word);
    if (b->decl) one_text(p->out, " %s", dcl_text(p, b->decl));
    put_body_rest(p, b, b->decl ? NULL : tt_getter_type(p->cx, ty_void(p->cx)), "loc");
    one_text(p->out, "\n");
}

/* `vars` are those of the pattern. An initial value always returns something, so no statements mean that there is none:
 * the main file sets its variables itself. */
static void put_global(Printer *p, const TtGlobal *g) {
    start_item(p, g->init, NULL);
    one_text(p->out, "global");
    if (g->init && g->init->decl) one_text(p->out, " %s", dcl_text(p, g->init->decl));
    put_flag(p, g->top_level, "top_level");
    if (g->pat) put_pat(p, "pat", g->pat);
    if (g->init) put_body_rest(p, g->init, g->pat ? tt_getter_type(p->cx, g->pat->ty) : NULL, "loc");
    else one_text(p->out, " { }");
    one_text(p->out, "\n");
}

void tt_print_expr(OneCx *cx, OneText *out, const TtExpr *e) {
    Printer p = new_printer(cx, out);
    start_item(&p, NULL, e);
    OneText t = new_text(cx);
    p.out = &t;
    put_expr(&p, NULL, e);
    one_text_sv(out, sv_make(t.items + 1, t.count - 1));    /* without the space in front */
}

void tt_print_body(OneCx *cx, OneText *out, const TtBody *body) {
    Printer p = new_printer(cx, out);
    put_top_body(&p, "body", body);
}

void tt_print_file(OneCx *cx, OneText *out, const TtFile *file) {
    Printer p = new_printer(cx, out);
    if (file->types.count) {
        start_item(&p, NULL, NULL);
        one_text(out, "types {");
        for (uint32_t i = 0; i < file->types.count; i++) put_dcl(&p, NULL, file->types.items[i]);
        one_text(out, " }\n");
    }
    for (uint32_t i = 0; i < file->globals.count; i++) put_global(&p, &file->globals.items[i]);
    if (file->main) put_top_body(&p, "main", file->main);
    for (uint32_t i = 0; i < file->bodies.count; i++) put_top_body(&p, "body", file->bodies.items[i]);
}
