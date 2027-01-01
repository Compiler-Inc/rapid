/*
 * tb_stmt.c: statements. One function per kind; `block` builds a list of them, in one of two ways: as statements, or
 * as one branch of an `if`, `switch` or `do` that stands for a value (`value` is then its type).
 */
#include "tb.h"
#include "avail_words.h"
#include "../sdk/target.h"

typedef ONE_VEC(TtStmt *) Stmts;

static bool statement(TbFn *f, const AstStmt *s, StrView label, Stmts *out);
static TtStmt *control(TbFn *f, const AstStmt *s, StrView label, const Ty *value);

static void put(TbFn *f, Stmts *out, TtStmt *s) { *ONE_PUSH(f->cx->arena, out) = s; }

static TtStmt *expr_stmt(TbFn *f, TtStmtKind kind, TtExpr *e, SrcLoc loc) {
    if (!e) return NULL;
    TtStmt *s = tt_stmt(f->cx, kind, loc);
    s->as.expr = e;
    return s;
}

static const Ty *known_type(TbFn *f, DclKnown which) {
    const Dcl *d = dcl_known(f->cx, which);
    return d ? ty_nominal(f->cx, d, NULL, 0) : NULL;
}

static TtExpr *nil_of(TbFn *f, const Ty *optional, SrcLoc loc) { return tt_expr(f->cx, TT_E_NIL, optional, loc); }

/* ---- Lists of statements ---- */

static const Dcl *local_dcl(TbFn *f, const AstDecl *d) {
    const Dcl *known = dcl_of_ast(f->cx, d, 0);
    if (!known) known = dcl_add_local(f->cx, d, 0, f->scope);
    if (known) dcl_set_body_around(known, f->body);
    return known;
}

/* Local functions of one block may call each other, whichever comes first. */
static void declare_functions(TbFn *f, AstStmt *const *stmts, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) {
        if (stmts[i]->kind != STMT_DECL || stmts[i]->as.decl->kind != DECL_FUNC) continue;
        const Dcl *d = local_dcl(f, stmts[i]->as.decl);
        if (d && dcl_is_local(d)) tb_declare_func(f, d);
    }
}

/* Ordinary `let`/`var` bindings of a block may be captured by earlier local functions in the same or nested blocks.
 * Pre-register their declarations in `f->locals` by Dcl pointer so capture resolution succeeds; lowering still checks
 * whether each variable is live at every call or closure formation site. */
static void predeclare_pat(TbFn *f, const AstDecl *d, const AstPattern *p, const Ty *ty) {
    if (!p || !ty_known(ty)) return;
    switch (p->kind) {
        case PAT_VALUE_BINDING: predeclare_pat(f, d, p->as.binding.inner, ty); break;
        case PAT_IDENT: {
            const Dcl *var = f->tq->pattern_var(f->tq->ctx, p);
            if (!var || !dcl_is_in_code(var)) break;
            const Ty *checked = f->tq->pattern_type(f->tq->ctx, p);
            const Ty *t = ty_known(checked) ? checked : ty;
            if (d->mods & (MOD_WEAK | MOD_UNOWNED | MOD_UNOWNED_SAFE | MOD_UNOWNED_UNSAFE)) {
                TyRefKind rk = d->mods & MOD_WEAK ? TY_REF_WEAK
                             : d->mods & MOD_UNOWNED_UNSAFE ? TY_REF_UNMANAGED : TY_REF_UNOWNED;
                tb_declare_ref(f, var, d->kind == DECL_LET ? TB_LET : TB_VAR, t, rk);
            } else {
                tb_declare(f, var, d->kind == DECL_LET ? TB_LET : TB_VAR, t);
            }
            break;
        }
        case PAT_TUPLE:
            if (ty->kind == TY_TUPLE && ty->as.tuple.count == p->as.tuple.elem_count) {
                for (uint32_t i = 0; i < p->as.tuple.elem_count; i++)
                    predeclare_pat(f, d, p->as.tuple.elems[i].pat, ty->as.tuple.elems[i].type);
            }
            break;
        default: break;
    }
}

static void declare_variables(TbFn *f, AstStmt *const *stmts, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) {
        if (!stmts[i] || stmts[i]->kind != STMT_DECL) continue;
        const AstDecl *d = stmts[i]->as.decl;
        if (!d || (d->kind != DECL_LET && d->kind != DECL_VAR)) continue;
        for (uint32_t j = 0; j < d->as.var_decl.binding_count; j++) {
            const AstPatternBinding *b = &d->as.var_decl.bindings[j];
            if (b->accessor_count) continue;
            const Ty *ty = f->tq->binding_type(f->tq->ctx, d, j);
            if (ty_known(ty)) predeclare_pat(f, d, b->pattern, ty);
        }
    }
}

bool tb_stmts(TbFn *f, AstStmt *const *stmts, uint32_t count, TtStmt *const **out, uint32_t *out_count) {
    const Dcl *self = f->self;          /* `guard let self` counts up to the end of its block */
    Stmts list = {0};
    bool ok = true;
    declare_functions(f, stmts, count);
    declare_variables(f, stmts, count);
    for (uint32_t i = 0; i < count; i++) ok = statement(f, stmts[i], sv_empty(), &list) && ok;
    if (!ok) tb_failed(f);
    f->self = self;
    *out = list.items;
    *out_count = list.count;
    return ok;
}

/* The one statement of a branch that stands for a value. */
static TtStmt *branch_value(TbFn *f, const AstStmt *s, const Ty *value) {
    if (s->kind == STMT_EXPR) {
        const AstExpr *e = s->as.expr;
        return expr_stmt(f, TT_S_YIELD_VALUE, tb_result(f, e, value), s->loc);
    }
    if (s->kind == STMT_IF || s->kind == STMT_SWITCH || s->kind == STMT_DO) return control(f, s, sv_empty(), value);
    Stmts list = {0};
    return s->kind == STMT_THROW && statement(f, s, sv_empty(), &list) ? list.items[0] : NULL;
}

static bool block(TbFn *f, AstStmt *const *stmts, uint32_t count, const Ty *value, TtStmt *const **out,
                  uint32_t *out_count) {
    if (!value) return tb_stmts(f, stmts, count, out, out_count);
    if (count != 1) {
        return tb_refuse(f, UNSUPPORTED, CONTROL, count ? stmts[0]->loc : one_no_loc(),
                         "a branch used as a value has more than one statement");
    }
    TtStmt **items = ONE_NEW(f->cx->arena, TtStmt *);
    items[0] = branch_value(f, stmts[0], value);
    *out = items;
    *out_count = 1;
    return items[0] != NULL;
}

/* A `do` that stands for a value may do something before its last statement gives it. */
static bool value_block(TbFn *f, AstStmt *const *stmts, uint32_t count, const Ty *value, TtStmt *const **out,
                        uint32_t *out_count) {
    if (!value || count < 2) return block(f, stmts, count, value, out, out_count);
    const Dcl *self = f->self;
    Stmts list = {0};
    bool ok = true;
    declare_functions(f, stmts, count - 1);
    for (uint32_t i = 0; i + 1 < count; i++) ok = statement(f, stmts[i], sv_empty(), &list) && ok;
    TtStmt *last = ok ? branch_value(f, stmts[count - 1], value) : NULL;
    f->self = self;
    if (!last) return tb_failed(f), false;
    *ONE_PUSH(f->cx->arena, &list) = last;
    *out = list.items;
    *out_count = list.count;
    return true;
}

/* ---- Jumps ---- */

static TbJump enter(TbFn *f, TtStmt *s, StrView label, bool is_loop, bool is_switch) {
    return (TbJump){.up = f->jumps, .stmt = s, .label = label, .is_loop = is_loop, .is_switch = is_switch};
}

static TtStmt *jump(TbFn *f, const AstStmt *s) {
    bool is_continue = s->kind == STMT_CONTINUE;
    StrView label = s->as.label.name;
    for (const TbJump *j = f->jumps; j; j = j->up) {
        bool fits = label.len ? sv_eq(j->label, label) : j->is_loop || (j->is_switch && !is_continue);
        if (!fits) continue;
        if (is_continue && !j->is_loop) break;
        TtStmt *t = tt_stmt(f->cx, is_continue ? TT_S_CONTINUE : TT_S_BREAK, s->loc);
        t->as.target = j->stmt;
        return t;
    }
    tb_refuse(f, SOURCE, CONTROL, s->loc, "a jump has no statement to go to");
    return NULL;
}

static TtStmt *fallthrough(TbFn *f, const AstStmt *s) {
    if (f->clause + 1 >= f->clause_count) {
        tb_refuse(f, SOURCE, PATTERNS, s->loc, "fallthrough without a clause that follows");
        return NULL;
    }
    TtStmt *t = tt_stmt(f->cx, TT_S_FALLTHROUGH, s->loc);
    t->as.fall = f->clause + 1;
    return t;
}

/* ---- Availability ---- */

static bool is_word(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_'; }
static bool is_digit(char c) { return c >= '0' && c <= '9'; }

/* "17", "17.4", "17.4.1" as major << 16 | minor << 8 | patch. False: something else, or too large. */
static bool take_version(StrView text, uint32_t *at, uint32_t *out) {
    uint32_t part = 0, value = 0, digits = 0;
    *out = 0;
    for (;; (*at)++) {
        char c = *at < text.len ? text.ptr[*at] : 0;
        if (is_digit(c)) {
            value = value * 10 + (uint32_t)(c - '0');
            digits++;
            if (value > (part ? 255u : 65535u)) return false;
            continue;
        }
        if (!digits) return false;
        *out |= value << (16 - 8 * part);
        if (c != '.') return true;
        if (++part > 2) return false;
        value = digits = 0;
    }
}

/* Each platform, even one we do not target, may have only one version in the condition. */
static bool first_version(uint32_t *seen, size_t domain) {
    if (domain >= 32 || (*seen & (1u << domain))) return false;
    *seen |= 1u << domain;
    return true;
}

/* Skip ASCII whitespace and `//` or nested block comments. False on an unclosed block comment. */
static bool skip_space_and_comments(StrView text, uint32_t *at) {
    uint32_t i = *at;
    while (i < text.len) {
        const char c = text.ptr[i];
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
            i++;
        } else if (c == '/' && i + 1 < text.len && text.ptr[i + 1] == '/') {
            for (i += 2; i < text.len && text.ptr[i] != '\n'; i++) {}
        } else if (c == '/' && i + 1 < text.len && text.ptr[i + 1] == '*') {
            uint32_t depth = 1;
            for (i += 2; i < text.len && depth; i++) {
                if (i + 1 < text.len && text.ptr[i] == '/' && text.ptr[i + 1] == '*') {
                    depth++;
                    i++;
                } else if (i + 1 < text.len && text.ptr[i] == '*' && text.ptr[i + 1] == '/') {
                    depth--;
                    i++;
                }
            }
            if (depth) return false;
        } else {
            break;
        }
    }
    *at = i;
    return true;
}

typedef enum AvailMatch { AV_BAD, AV_OTHER, AV_OURS, AV_OURS_EXT } AvailMatch;

/* Classify a platform name in an availability condition and enforce one entry per domain. App-extension domains
 * apply only when building an app extension, and take precedence over base platform and family entries. */
static AvailMatch match_platform(StrView name, uint32_t platform, bool app_extension, uint32_t *seen) {
    static const char *const others[] = {"watchOS", "visionOS", "macCatalyst", "DriverKit",
                                         "watchOSApplicationExtension", "visionOSApplicationExtension",
                                         "macCatalystApplicationExtension", "Android", "Windows", "OpenBSD", "FreeBSD"};
    const uint32_t device = sdk_device_platform(platform);
    if (sv_eq_cstr(name, "iOS")) return !first_version(seen, SDK_IOS) ? AV_BAD : device == SDK_IOS ? AV_OURS : AV_OTHER;
    if (sv_eq_cstr(name, "tvOS")) return !first_version(seen, SDK_TVOS) ? AV_BAD : device == SDK_TVOS ? AV_OURS : AV_OTHER;
    if (sv_eq_cstr(name, "macOS") || sv_eq_cstr(name, "OSX"))
        return !first_version(seen, SDK_MACOS) ? AV_BAD : device == SDK_MACOS ? AV_OURS : AV_OTHER;
    if (sv_eq_cstr(name, "iOSApplicationExtension"))
        return !first_version(seen, 4) ? AV_BAD : device == SDK_IOS && app_extension ? AV_OURS_EXT : AV_OTHER;
    if (sv_eq_cstr(name, "tvOSApplicationExtension"))
        return !first_version(seen, 5) ? AV_BAD : device == SDK_TVOS && app_extension ? AV_OURS_EXT : AV_OTHER;
    if (sv_eq_cstr(name, "macOSApplicationExtension") || sv_eq_cstr(name, "OSXApplicationExtension"))
        return !first_version(seen, 6) ? AV_BAD : device == SDK_MACOS && app_extension ? AV_OURS_EXT : AV_OTHER;
    for (size_t i = 0; i < sizeof others / sizeof *others; i++) {
        if (sv_eq_cstr(name, others[i])) return first_version(seen, 7 + i) ? AV_OTHER : AV_BAD;
    }
    return AV_BAD;
}

/* The least version of our platform that the text names, 0 if it leaves the platform to `*`. Only `#available` has a
 * `*`, which tells it from `#unavailable`. */
static bool read_availability(StrView text, const OneOptions *options, uint32_t *version, bool *has_star) {
    uint32_t ext_version = 0, base_version = 0, family = 0, seen = 0;
    *version = 0;
    *has_star = false;
    for (uint32_t i = 0; i < text.len;) {
        if (!skip_space_and_comments(text, &i)) return false;
        if (i >= text.len) break;
        char c = text.ptr[i];
        if (c == '(' || c == ')' || c == ',') {
            i++;
        } else if (c == '*') {
            *has_star = true;
            i++;
        } else {
            uint32_t start = i, number;
            while (i < text.len && is_word(text.ptr[i])) i++;
            StrView name = sv_make(text.ptr + start, i - start);
            if (!name.len || !skip_space_and_comments(text, &i) || !take_version(text, &i, &number) ||
                (!number && options->language_mode >= 6)) return false;
            if (avail_is_family(name)) {
                if (!first_version(&seen, 0)) return false;
                family = number;
                continue;
            }
            const AvailMatch match = match_platform(name, options->platform, options->app_extension, &seen);
            if (match == AV_BAD) return false;
            if (match == AV_OURS_EXT) ext_version = number;
            else if (match == AV_OURS) base_version = number;
        }
    }
    /* Mode 5 treats zero as an omitted version. Extension > platform > family precedence holds in any order. */
    *version = ext_version ? ext_version : base_version ? base_version : family;
    return true;
}

bool tb_available(OneCx *cx, const AstCondition *c, uint32_t *version, bool *negated) {
    const uint32_t platform = cx->options->platform;
    bool has_star;
    if (!sdk_platform(platform) ||
        !read_availability(c->avail_text, cx->options, version, &has_star)) return false;
    *negated = !has_star;
    return true;
}

static TtExpr *availability(TbFn *f, const AstCondition *c) {
    uint32_t version;
    bool negated;
    const Ty *boolean = known_type(f, DCL_K_BOOL);
    if (!boolean || !tb_available(f->cx, c, &version, &negated)) {
        tb_refuse(f, UNKNOWN, AVAILABILITY, c->loc, "an availability condition is not understood");
        return NULL;
    }
    TtExpr *e = tt_expr(f->cx, TT_E_AVAILABLE, boolean, c->loc);
    e->as.available.version = version;
    e->as.available.negated = negated;
    return e;
}

/* ---- Conditions ---- */

/* `let x = y`: y is an Optional, and x matches what is in it. */
static TtPat *unwrapping(TbFn *f, const AstCondition *c, const Ty *optional) {
    const Ty *wrapped = ty_wrapped(f->cx, optional);
    if (!wrapped) {
        tb_refuse(f, UNKNOWN, OPTIONALS, c->loc, "the value of an optional binding is no Optional");
        return NULL;
    }
    TtPat *inner = tb_pattern(f, c->pattern, wrapped);
    if (!inner) return NULL;
    TtPat *some = tb_new_pat(f, TT_P_SOME, optional, c->loc);
    TtPat **subs = ONE_NEW(f->cx->arena, TtPat *);
    subs[0] = inner;
    some->subs = subs;
    some->sub_count = 1;
    return some;
}

/* `if let x: T = y` looks into a T?, while `if case let x: T = y` matches a T. */
static TtExpr *bound_value(TbFn *f, const AstCondition *c) {
    if (!c->type) return tb_value(f, c->expr);
    const Ty *want = f->tq->want(f->tq->ctx, c->expr);
    if (ty_known(want)) return tb_value_as(f, c->expr, want);
    const Ty *written = f->tq->written(f->tq->ctx, c->type);
    if (ty_known(written)) return tb_value_as(f, c->expr, c->kind == COND_BINDING ? ty_optional(f->cx, written) : written);
    tb_refuse(f, UNKNOWN, PATTERNS, c->loc, "the type written for a conditional binding is not known");
    return NULL;
}

static bool condition(TbFn *f, const AstCondition *c, TtCond *out) {
    out->kind = TT_COND_BOOL;
    if (c->kind == COND_AVAILABILITY) return (out->expr = availability(f, c)) != NULL;
    if (!c->expr) return tb_refuse(f, UNKNOWN, OPTIONALS, c->loc, "a binding without a value was not expanded");
    if (c->kind == COND_EXPR) return (out->expr = tb_condition(f, c->expr)) != NULL;
    out->kind = TT_COND_PATTERN;
    out->expr = bound_value(f, c);
    if (!out->expr) return false;
    const Ty *ty = out->expr->ty;
    out->pat = c->kind == COND_BINDING ? unwrapping(f, c, ty) : tb_pattern(f, c->pattern, ty);
    return out->pat != NULL;
}

static bool conditions(TbFn *f, const AstCondition *conds, uint32_t count, const TtCond **out, uint32_t *out_count) {
    TtCond *list = ONE_NEW_N(f->cx->arena, TtCond, count);
    bool ok = true;
    for (uint32_t i = 0; i < count; i++) ok = condition(f, &conds[i], &list[i]) && ok;
    *out = list;
    *out_count = count;
    return ok;
}

/* ---- if, guard, loops ---- */

static bool else_part(TbFn *f, const AstStmt *s, const Ty *value, TtStmt *t) {
    if (!s->as.if_stmt.else_if) {
        if (!s->as.if_stmt.else_count && !value) return true;
        return block(f, s->as.if_stmt.else_body, s->as.if_stmt.else_count, value, &t->as.if_.else_items,
                     &t->as.if_.else_count);
    }
    TtStmt **items = ONE_NEW(f->cx->arena, TtStmt *);
    items[0] = control(f, s->as.if_stmt.else_if, sv_empty(), value);
    t->as.if_.else_items = items;
    t->as.if_.else_count = 1;
    return items[0] != NULL;
}

/* `case let self?:` counts up to the end of its clause. */
static bool own_self(TbFn *f, const Dcl *self, bool ok) {
    f->self = self;
    return ok;
}

static bool if_statement(TbFn *f, const AstStmt *s, const Ty *value, TtStmt *t) {
    const Dcl *self = f->self;
    bool ok = conditions(f, s->as.if_stmt.conds, s->as.if_stmt.cond_count, &t->as.if_.conds, &t->as.if_.cond_count);
    ok = block(f, s->as.if_stmt.then_body, s->as.if_stmt.then_count, value, &t->as.if_.then_items,
               &t->as.if_.then_count) && ok;
    f->self = self;
    return else_part(f, s, value, t) && ok;
}

static bool guard_statement(TbFn *f, const AstStmt *s, TtStmt *t) {
    const Dcl *self = f->self;
    bool ok = conditions(f, s->as.if_stmt.conds, s->as.if_stmt.cond_count, &t->as.if_.conds, &t->as.if_.cond_count);
    const Dcl *bound = f->self;
    f->self = self;                     /* `guard let self else`: the new one is for what follows */
    ok = tb_stmts(f, s->as.if_stmt.else_body, s->as.if_stmt.else_count, &t->as.if_.else_items,
                    &t->as.if_.else_count) && ok;
    f->self = bound;
    return ok;
}

static bool while_statement(TbFn *f, const AstStmt *s, TtStmt *t) {
    bool ok = conditions(f, s->as.while_stmt.conds, s->as.while_stmt.cond_count, &t->as.loop.conds,
                         &t->as.loop.cond_count);
    return tb_stmts(f, s->as.while_stmt.body, s->as.while_stmt.body_count, &t->as.loop.items, &t->as.loop.count) && ok;
}

static bool repeat_statement(TbFn *f, const AstStmt *s, TtStmt *t) {
    bool ok = tb_stmts(f, s->as.repeat_while.body, s->as.repeat_while.body_count, &t->as.loop.items, &t->as.loop.count);
    TtCond *cond = ONE_NEW(f->cx->arena, TtCond);
    cond->kind = TT_COND_BOOL;
    cond->expr = tb_condition(f, s->as.repeat_while.cond);
    t->as.loop.conds = cond;
    t->as.loop.cond_count = 1;
    return ok && cond->expr;
}

/* ---- for-in ---- */

/* A requirement whose only generic parameter is Self. */
static bool requirement(TbFn *f, const Dcl *req, const Ty *self, const Conf *conf, SrcLoc loc, TtRef *out) {
    const GenSig *sig = NULL;
    if (!req || !conf || !dcl_sig(f->cx, req, &sig) || !sig || sig->param_count != 1 || sig->conf_count != 1) {
        return tb_refuse(f, UNKNOWN, PROTOCOLS, loc, "a requirement of a sequence or its iterator is not known");
    }
    *out = (TtRef){.decl = req, .subs = ty_substs_with(f->cx, sig, &self, &conf), .dispatch = TT_WITNESS, .conf = conf};
    return true;
}

/* Where the type states the conformance itself, a loop calls what satisfies the requirement and not the table
 * (measured). If that function is not known, the call through the table does the same. */
static void use_witness(TbFn *f, TtRef *ref) {
    const Conf *conf = ref->conf;
    while (conf->kind == CONF_INHERITED && conf->base) conf = conf->base;
    DclWitness w;
    if (conf->kind != CONF_CONCRETE || !conf->stated || conf->stated->iso.kind != DCL_ISO_NONE) return;
    if (!dcl_witness(f->cx, conf->stated, ref->decl, &w) || !w.decl || w.decl->kind != DCL_FUNC) return;
    const GenSig *sig = NULL;
    if (!dcl_sig(f->cx, w.decl, &sig) || (sig && !w.subs)) return;
    TqRef named = {.decl = w.decl};
    const Substs *subs = sig && conf->subs ? ty_substs_compose(f->cx, w.subs, conf->subs, f->body->sig) : w.subs;
    *ref = (TtRef){.decl = w.decl, .subs = sig ? subs : NULL, .dispatch = tb_dispatch(f, &named, true)};
}

/* A class may have its function from a superclass: *base is then seen as one of that. */
static bool as_owner(TbFn *f, const Dcl *func, TtExpr **base) {
    const Dcl *owner = dcl_nominal(f->cx, func);
    const Ty *t = (*base)->ty;
    if (!owner || owner->kind != DCL_CLASS || ty_decl(t) == owner) return true;
    while (ty_known(t) && ty_decl(t) != owner) t = ty_superclass(f->cx, t, f->body->sig);
    return ty_known(t) && (*base = tb_convert(f, *base, t, false));
}

static TtExpr *requirement_call(TbFn *f, const Dcl *req, TtExpr *base, const Conf *conf, SrcLoc loc) {
    TtRef ref, table;
    if (!requirement(f, req, base->ty, conf, loc, &ref)) return NULL;
    table = ref;
    use_witness(f, &ref);
    if (ref.dispatch != TT_WITNESS && !as_owner(f, ref.decl, &base)) ref = table;
    if (!base) return NULL;
    ref.base = base;
    const Ty *type = dcl_type(f->cx, ref.decl);
    if (ty_known(type) && ref.subs) type = ty_subst(f->cx, type, ref.subs, f->body->sig);
    if (!ty_known(type) || type->kind != TY_FUNC) {
        tb_refuse(f, UNKNOWN, PROTOCOLS, loc, "the type of a requirement of a sequence is not known");
        return NULL;
    }
    TtExpr *call = tt_expr(f->cx, TT_E_CALL, type->as.func.result, loc);
    call->as.call.callee = ref;
    call->as.call.func_type = type;
    call->as.call.is_async = type->as.func.async;
    tb_note_type(f, type);
    return call;
}

/* `next(isolation: #isolation)` */
static bool pass_isolation(TbFn *f, TtExpr *call) {
    const TyFunc *t = &call->as.call.func_type->as.func;
    if (!t->param_count) return true;
    if (t->param_count != 1 || !t->params[0].isolated) {
        return tb_refuse(f, UNKNOWN, STRUCTURED, call->loc, "the parameters of `next` are not known");
    }
    TtArg *arg = ONE_NEW(f->cx->arena, TtArg);
    arg->expr = tt_expr(f->cx, TT_E_CURRENT_ISO, t->params[0].type, call->loc);
    call->as.call.args = arg;
    call->as.call.arg_count = 1;
    call->as.call.order = ONE_NEW(f->cx->arena, uint32_t);
    return true;
}

static TtExpr *next_call(TbFn *f, const TqForIn *q, uint32_t hole, SrcLoc loc, bool *by_value) {
    const Dcl *proto = q->next ? dcl_nominal(f->cx, q->next) : NULL;
    const Conf *conf = NULL;
    if (!proto || ty_conforms(f->cx, q->iterator_type, proto, f->body->sig, &conf) != TY_YES) conf = NULL;
    TtExpr *iterator = tt_expr(f->cx, TT_E_PLACEHOLDER, q->iterator_type, loc);
    iterator->as.hole = hole;
    TtExpr *call = requirement_call(f, q->next, iterator, conf, loc);
    if (!call || !pass_isolation(f, call)) return NULL;
    /* The `next` of a class changes the instance, and that of a struct may change what it refers to; one that a protocol gives
     * changes the place that holds the iterator. */
    iterator->lvalue = (call->as.call.callee.decl->flags & DCL_F_MUTATING) != 0;
    *by_value = !iterator->lvalue;
    const Ty *thrown = call->as.call.func_type->as.func.thrown;
    call->as.call.can_throw = q->thrown != NULL && thrown != NULL && !ty_is_never(f->cx, thrown);
    /* Match the hop target to the callee's real isolation (nonisolated leaves the caller's actor;
     * actor- or global-actor-isolated `next()` hops to that isolation). */
    DclIso here = f->body->iso;
    if (call->as.call.is_async && !call->as.call.arg_count && here.kind != DCL_ISO_CALLER) {
        DclIso target = dcl_isolation(f->cx, call->as.call.callee.decl);
        if (target.kind == DCL_ISO_NONE) {
            if (here.kind != DCL_ISO_NONE) {
                call->as.call.hop.needed = true;
                call->as.call.hop.to = target;
            }
        } else if (target.kind == DCL_ISO_GLOBAL_ACTOR) {
            if (here.kind != DCL_ISO_GLOBAL_ACTOR || here.actor != target.actor) {
                call->as.call.hop.needed = true;
                call->as.call.hop.to = target;
            }
        } else if (target.kind == DCL_ISO_SELF) {
            TtExpr *actor = tt_expr(f->cx, TT_E_PLACEHOLDER, q->iterator_type, loc);
            actor->as.hole = hole;
            call->as.call.hop.needed = true;
            call->as.call.hop.to = target;
            call->as.call.hop.actor = actor;
        } else if (target.kind == DCL_ISO_ERASED) {
            call->as.call.hop.needed = true;
            call->as.call.hop.to = target;
        }
    }
    return call;
}

static bool sequence_facts(TbFn *f, const AstStmt *s, const TqForIn *q) {
    if (!q || !q->sequence || !ty_known(q->sequence_type) || !ty_known(q->iterator_type) || !ty_known(q->element_type)) {
        return tb_refuse(f, UNKNOWN, CONTROL, s->loc, "the sequence of a loop is not known");
    }
    if (q->sequence_type->kind == TY_EXIST) {
        return tb_refuse(f, UNSUPPORTED, EXISTENTIALS, s->loc, "a loop over an existential sequence");
    }
    return true;
}

/* `for x: T in`: `next` gives a T? then. */
static const Ty *element_type(TbFn *f, const AstStmt *s, const TqForIn *q) {
    if (!s->as.for_in.type || s->as.for_in.is_case) return q->element_type;
    const Ty *pat = f->tq->pattern_type(f->tq->ctx, s->as.for_in.pattern);
    if (ty_known(pat)) return pat;
    return f->tq->written(f->tq->ctx, s->as.for_in.type);
}

/* `next` ends the loop with nil, also where the elements become Optionals: they are converted one by one. */
static TtExpr *convert_elements(TbFn *f, TtExpr *next, const Ty *element) {
    const Ty *have = ty_wrapped(f->cx, next->ty);
    if (!have || have == element) return tb_convert(f, next, ty_optional(f->cx, element), false);
    TtExpr *hole = tt_expr(f->cx, TT_E_PLACEHOLDER, have, next->loc);
    hole->as.hole = tt_new_hole(f->cx);
    TtExpr *all = tt_expr(f->cx, TT_E_CONVERT, ty_optional(f->cx, element), next->loc);
    all->as.convert.how = TT_C_MAP_OPTIONAL;
    all->as.convert.expr = next;
    all->as.convert.hole = hole->as.hole;
    all->as.convert.inner = tb_convert(f, hole, element, false);
    tb_note_type(f, all->ty);
    return all->as.convert.inner ? all : NULL;
}

/* `for x in repeat each t`: the pattern looks at the element of each round. */
static bool pack_elements(TbFn *f, const AstStmt *s, TtStmt *t) {
    if (s->as.for_in.type && !s->as.for_in.is_case)
        return tb_refuse(f, UNSUPPORTED, PACKS, s->loc, "a loop over a parameter pack whose variable has a written type");
    TtExpr *all = tb_expr(f, s->as.for_in.sequence);
    if (!all) return false;
    if (all->kind != TT_E_PACK_EXPAND) return tb_refuse(f, UNSUPPORTED, PACKS, s->loc, "a loop over a parameter pack of this form");
    t->as.for_in.make_iterator = all;
    t->as.for_in.pat = tb_pattern(f, s->as.for_in.pattern, all->as.unary->ty);
    return t->as.for_in.pat != NULL;
}

static bool sequence_elements(TbFn *f, const AstStmt *s, TtStmt *t) {
    const TqForIn *q = f->tq->for_in(f->tq->ctx, s);
    if (!sequence_facts(f, s, q)) return false;
    SrcLoc loc = s->as.for_in.sequence->loc;
    TtExpr *sequence = tb_convert(f, tb_forced_to(f, tb_value_any(f, s->as.for_in.sequence), q->sequence_type), q->sequence_type, false);
    sequence = tb_hand_on(f, sequence);                                      /* makeIterator() keeps the sequence */
    TtExpr *make = sequence ? requirement_call(f, q->make_iterator, sequence, q->sequence, loc) : NULL;
    uint32_t hole = tt_new_hole(f->cx);
    TtExpr *next = make ? next_call(f, q, hole, loc, &t->as.for_in.by_value) : NULL;
    const Ty *element = element_type(f, s, q);
    next = next && ty_known(element) ? convert_elements(f, next, element) : NULL;
    t->as.for_in.make_iterator = tb_convert(f, make, q->iterator_type, false);
    t->as.for_in.next = next;
    t->as.for_in.hole = hole;
    t->as.for_in.is_async = q->is_async;
    t->as.for_in.pat = ty_known(element) ? tb_pattern(f, s->as.for_in.pattern, element) : NULL;
    bool ok = t->as.for_in.make_iterator && next && t->as.for_in.pat;
    if (!ty_known(element)) ok = tb_refuse(f, UNKNOWN, CONTROL, s->loc, "the type written for a loop variable is not known");
    return ok;
}

static bool for_in_statement(TbFn *f, const AstStmt *s, TtStmt *t) {
    bool ok = s->as.for_in.sequence->kind == EXPR_REPEAT ? pack_elements(f, s, t) : sequence_elements(f, s, t);
    if (!t->as.for_in.pat) return false;
    if (s->as.for_in.where_expr) {
        t->as.for_in.where = tb_condition(f, s->as.for_in.where_expr);
        ok = ok && t->as.for_in.where;
    }
    return tb_stmts(f, s->as.for_in.body, s->as.for_in.body_count, &t->as.for_in.items, &t->as.for_in.count) && ok;
}

/* ---- switch and catch ---- */

/* `#warning` between cases does nothing; `#error` and a `#if` that is still there do not belong here. */
static bool is_real_case(TbFn *f, const AstSwitchCase *c, bool *ok) {
    if (c->if_config) {
        *ok = tb_refuse(f, BUG, CONTROL, c->loc, "a conditional block is left between the cases of a switch");
        return false;
    }
    if (!c->directive) return true;
    StrView name = c->directive->kind == EXPR_POUND_EXPR ? c->directive->as.pound.name : sv_empty();
    if (!sv_eq_cstr(name, "#warning") && !sv_eq_cstr(name, "warning")) {
        *ok = tb_refuse(f, SOURCE, CONTROL, c->loc, "an #error between the cases of a switch");
    }
    return false;
}

static bool switch_clause(TbFn *f, const AstSwitchCase *c, const Ty *subject, const Ty *value, TtClause *out) {
    const Dcl *self = f->self;
    out->loc = c->loc;
    out->is_default = c->is_default;
    out->is_unknown = c->is_unknown;
    bool ok = c->is_default || tb_clause(f, c->patterns, c->where_clauses, c->pattern_count, subject, out);
    return own_self(f, self, block(f, c->stmts, c->stmt_count, value, &out->body, &out->body_count) && ok);
}

static bool switch_statement(TbFn *f, const AstStmt *s, const Ty *value, TtStmt *t) {
    const AstSwitchCase *cases = s->as.switch_stmt.cases;
    uint32_t count = 0, all = s->as.switch_stmt.case_count;
    bool ok = true;
    TtExpr *subject = tb_value_any(f, s->as.switch_stmt.subject);
    if (!subject) return false;
    const AstSwitchCase **real = ONE_NEW_N(f->cx->arena, const AstSwitchCase *, all);
    for (uint32_t i = 0; i < all; i++) {
        if (is_real_case(f, &cases[i], &ok)) real[count++] = &cases[i];
    }
    TtClause *clauses = ONE_NEW_N(f->cx->arena, TtClause, count);
    uint32_t old_clause = f->clause, old_count = f->clause_count;
    f->clause_count = count;
    for (f->clause = 0; f->clause < count; f->clause++) {
        ok = switch_clause(f, real[f->clause], subject->ty, value, &clauses[f->clause]) && ok;
    }
    f->clause = old_clause;
    f->clause_count = old_count;
    t->as.switch_.subject = subject;
    t->as.switch_.clauses = clauses;
    t->as.switch_.clause_count = count;
    return ok;
}

static bool names_nothing(const AstCatchClause *c) { return !c->pattern_count || (c->pattern_count == 1 && !c->patterns[0]); }

/* The variable of a clause that does not use it. */
static bool unused_error(TbFn *f, TtPat *p) {
    Dcl like = {.kind = DCL_VAR, .flags = DCL_F_IMPLICIT | DCL_F_LET, .name = sv_from_cstr("error"), .parent = f->scope,
                .file = f->cx->file, .loc = p->loc};
    p->kind = TT_P_VAR;
    p->decl = dcl_add_fact(f->cx, &like, p->ty, NULL, NULL, 0, NULL, (DclIso){0});
    if (!p->decl) return tb_refuse(f, BUG, ERRORS, p->loc, "the variable of a `catch` cannot be made");
    tb_declare(f, p->decl, TB_LET, p->ty);
    return true;
}

/* `catch {` and `catch where ...` bind `error`. Its declaration is found when it is used (tb_local). */
static bool plain_catch(TbFn *f, const AstCatchClause *c, const Ty *error, const Ty *value, TtClause *out) {
    TtPat **pats = ONE_NEW(f->cx->arena, TtPat *);
    TtExpr **wheres = ONE_NEW(f->cx->arena, TtExpr *);
    TbCatch open = {.up = f->catches, .pat = tb_new_pat(f, TT_P_ANY, error, c->loc)};
    f->catches = &open;
    const AstExpr *where = c->pattern_count ? c->where_clauses[0] : NULL;
    pats[0] = open.pat;
    if (where) wheres[0] = tb_condition(f, where);
    out->pats = pats;
    out->wheres = wheres;
    out->pat_count = 1;
    bool ok = block(f, c->body, c->body_count, value, &out->body, &out->body_count) && (!where || wheres[0]);
    f->catches = open.up;
    return (open.pat->kind != TT_P_ANY || unused_error(f, open.pat)) && ok;
}

static bool catch_clause(TbFn *f, const AstCatchClause *c, const Ty *error, const Ty *value, TtClause *out) {
    const Dcl *self = f->self;
    out->loc = c->loc;
    out->place = c->pattern_count && c->patterns[0] ? c->patterns[0]->loc : c->brace;
    if (names_nothing(c)) return plain_catch(f, c, error, value, out);
    bool ok = tb_clause(f, c->patterns, c->where_clauses, c->pattern_count, error, out);
    return own_self(f, self, block(f, c->body, c->body_count, value, &out->body, &out->body_count) && ok);
}

/* Only the text of a clause counts: covering every case of a typed error does not make a `do` exhaustive (measured). */
static bool catches_all(TbFn *f, const TtClause *c) {
    for (uint32_t i = 0; i < c->pat_count; i++) {
        if (c->pats[i] && !c->wheres[i] && tb_always_matches(f, c->pats[i])) return true;
    }
    return false;
}

static bool do_statement(TbFn *f, const AstStmt *s, const Ty *value, TtStmt *t) {
    bool ok = value_block(f, s->as.do_stmt.body, s->as.do_stmt.body_count, value, &t->as.do_.items, &t->as.do_.count);
    uint32_t count = s->as.do_stmt.catch_count;
    if (!count) return ok;
    bool known = false;
    const Ty *thrown = f->tq->thrown(f->tq->ctx, s, &known);
    if (!known || (thrown && !ty_known(thrown))) {
        return tb_refuse(f, UNKNOWN, ERRORS, s->loc, "it is not decided which errors a `do` can meet");
    }
    if (!thrown) {                      /* the clauses never run, but they are checked, and their closures counted */
        const Dcl *error = dcl_known(f->cx, DCL_K_ERROR);
        if (!error) return tb_refuse(f, UNKNOWN, ERRORS, s->loc, "the type of errors is not known");
        thrown = ty_exist(f->cx, &error, 1, NULL, false, NULL, 0);
    }
    t->as.do_.thrown = thrown;
    TtClause *catches = ONE_NEW_N(f->cx->arena, TtClause, count);
    for (uint32_t i = 0; i < count; i++) {
        ok = catch_clause(f, &s->as.do_stmt.catches[i], thrown, value, &catches[i]) && ok;
        if (catches_all(f, &catches[i])) t->as.do_.exhaustive = true;
    }
    t->as.do_.catches = catches;
    t->as.do_.catch_count = count;
    return ok;
}

/* ---- Statements that contain others ---- */

static TtStmtKind control_kind(AstStmtKind k) {
    switch (k) {
        case STMT_IF: return TT_S_IF;
        case STMT_SWITCH: return TT_S_SWITCH;
        case STMT_FOR_IN: return TT_S_FOR_IN;
        case STMT_WHILE: return TT_S_WHILE;
        case STMT_REPEAT_WHILE: return TT_S_REPEAT;
        case STMT_DO: return TT_S_DO;
        default: return TT_S_NONE;
    }
}

/* A branch that gives its value does so where it ends. */
static void ends_at(TtStmt *const *items, uint32_t count, SrcLoc end) {
    if (count == 1 && items[0]->kind == TT_S_YIELD_VALUE && end.line) items[0]->loc = end;
}

/* Everything that a label may stand in front of. */
static TtStmt *control(TbFn *f, const AstStmt *s, StrView label, const Ty *value) {
    TtStmtKind kind = control_kind(s->kind);
    if (kind == TT_S_NONE) {
        tb_refuse(f, SOURCE, CONTROL, s->loc, "a label in front of a statement that takes none");
        return NULL;
    }
    TtStmt *t = tt_stmt(f->cx, kind, s->loc);
    t->end = s->end;
    if (kind == TT_S_IF) t->as.if_.else_end = s->as.if_stmt.else_end;
    bool is_loop = kind == TT_S_FOR_IN || kind == TT_S_WHILE || kind == TT_S_REPEAT;
    const Dcl *self = f->self;
    TbJump here = enter(f, t, label, is_loop, kind == TT_S_SWITCH);
    f->jumps = &here;
    bool ok = false;
    switch (kind) {
        case TT_S_IF: ok = if_statement(f, s, value, t); break;
        case TT_S_SWITCH: ok = switch_statement(f, s, value, t); break;
        case TT_S_DO: ok = do_statement(f, s, value, t); break;
        case TT_S_FOR_IN: ok = for_in_statement(f, s, t); break;
        case TT_S_WHILE: ok = while_statement(f, s, t); break;
        default: ok = repeat_statement(f, s, t); break;
    }
    f->jumps = here.up;
    f->self = self;
    if (ok && kind == TT_S_IF) {
        ends_at(t->as.if_.then_items, t->as.if_.then_count, t->end);
        ends_at(t->as.if_.else_items, t->as.if_.else_count, t->as.if_.else_end);
    }
    return ok ? t : NULL;
}

/* A label means one statement in all that is inside of it. */
static TtStmt *labeled(TbFn *f, const AstStmt *s) {
    const AstIdent *label = &s->as.labeled.label;
    for (const TbJump *j = f->jumps; j; j = j->up) {
        if (!label->name.len || !sv_eq(j->label, label->name)) continue;
        tb_refuse(f, SOURCE, CONTROL, label->loc, "label '%.*s' cannot be reused on an inner statement", (int)label->name.len,
                  label->name.ptr);
        return NULL;
    }
    return control(f, s->as.labeled.stmt, label->name, NULL);
}

/* A jump cannot leave a `defer`. */
static TtStmt *defer_statement(TbFn *f, const AstStmt *s) {
    TtStmt *t = tt_stmt(f->cx, TT_S_DEFER, s->loc);
    t->end = s->end;
    TbJump *outside = f->jumps;
    f->jumps = NULL;
    bool ok = tb_stmts(f, s->as.block.body, s->as.block.body_count, &t->as.block.items, &t->as.block.count);
    f->jumps = outside;
    return ok ? t : NULL;
}

/* ---- Statements used as values ---- */

static bool is_value_block(AstStmt *const *stmts, uint32_t count, bool *has_value) {
    if (count != 1) return false;
    if (stmts[0]->kind == STMT_THROW) return true;
    if (stmts[0]->kind != STMT_EXPR && !tb_is_value_stmt(stmts[0])) return false;
    *has_value = true;
    return true;
}

bool tb_is_value_stmt(const AstStmt *s) {
    bool has_value = false;
    if (s->kind == STMT_IF) {
        if (!is_value_block(s->as.if_stmt.then_body, s->as.if_stmt.then_count, &has_value)) return false;
        if (s->as.if_stmt.else_if) return tb_is_value_stmt(s->as.if_stmt.else_if);
        return is_value_block(s->as.if_stmt.else_body, s->as.if_stmt.else_count, &has_value) && has_value;
    }
    if (s->kind == STMT_SWITCH) {
        for (uint32_t i = 0; i < s->as.switch_stmt.case_count; i++) {
            const AstSwitchCase *c = &s->as.switch_stmt.cases[i];
            if (!c->directive && !is_value_block(c->stmts, c->stmt_count, &has_value)) return false;
        }
        return has_value;
    }
    return false;
}

TtExpr *tb_stmt_value(TbFn *f, const AstStmt *s, const Ty *ty) {
    if (!ty_known(ty)) {
        tb_refuse(f, UNKNOWN, CONTROL, s->loc, "the type of a statement used as a value is not known");
        return NULL;
    }
    TtStmt *t = control(f, s, sv_empty(), ty);
    if (!t) return NULL;
    TtExpr *e = tt_expr(f->cx, TT_E_STMT, ty, s->loc);
    e->as.stmt = t;
    return e;
}

/* ---- Variables ---- */

/* `var x: Int?` starts as nil, and a tuple of such types as a tuple of nils. Only types written with `?` or `!`. */
static bool has_default(const AstType *t) {
    if (t->kind == TYPE_OPTIONAL || t->kind == TYPE_IUO) return true;
    if (t->kind != TYPE_TUPLE) return false;
    for (uint32_t i = 0; i < t->as.tuple.elem_count; i++) {
        if (!has_default(t->as.tuple.elems[i].type)) return false;
    }
    return true;
}

static TtExpr *default_value(TbFn *f, const Ty *ty, SrcLoc loc) {
    if (ty_wrapped(f->cx, ty)) return nil_of(f, ty, loc);
    if (ty->kind != TY_TUPLE) return NULL;
    TtExpr *tuple = tt_expr(f->cx, TT_E_TUPLE, ty, loc);
    TtExpr **items = ONE_NEW_N(f->cx->arena, TtExpr *, ty->as.tuple.count);
    for (uint32_t i = 0; i < ty->as.tuple.count; i++) {
        items[i] = default_value(f, ty->as.tuple.elems[i].type, loc);
        if (!items[i]) return NULL;
    }
    tuple->as.list.items = items;
    tuple->as.list.count = ty->as.tuple.count;
    return tuple;
}

static TtExpr *async_initial_value(TbFn *f, const AstDecl *d, uint32_t index, const Ty *ty) {
    bool known = false;
    const Ty *thrown = f->tq->async_let_thrown(f->tq->ctx, d, index, &known);
    if (known && (!thrown || ty_known(thrown))) {
        return tb_async_value(f, d->as.var_decl.bindings[index].init, ty, thrown);
    }
    tb_refuse(f, UNKNOWN, STRUCTURED, d->loc, "it is not decided what the value of an `async let` throws");
    return NULL;
}

/* *out NULL if the variable is set later. */
static bool initial_value(TbFn *f, const AstDecl *d, uint32_t index, const Ty *ty, TtExpr **out) {
    const AstPatternBinding *b = &d->as.var_decl.bindings[index];
    *out = NULL;
    if (b->init) {
        *out = d->mods & MOD_ASYNC ? async_initial_value(f, d, index, ty) : tb_value_as(f, b->init, ty);
        return *out != NULL;
    }
    if (d->kind != DECL_VAR || !b->type || !has_default(b->type)) return true;
    *out = default_value(f, ty, b->pattern->loc);
    return *out || tb_refuse(f, UNKNOWN, OPTIONALS, d->loc, "the value a variable starts with is not known");
}

static void note_reference(TbFn *f, const AstDecl *d, const TtPat *pat) {
    if (pat->kind != TT_P_VAR || !(d->mods & (MOD_WEAK | MOD_UNOWNED | MOD_UNOWNED_SAFE | MOD_UNOWNED_UNSAFE))) return;
    TyRefKind kind = d->mods & MOD_WEAK ? TY_REF_WEAK
                   : d->mods & MOD_UNOWNED_UNSAFE ? TY_REF_UNMANAGED : TY_REF_UNOWNED;
    tb_declare_ref(f, pat->decl, d->kind == DECL_LET ? TB_LET : TB_VAR, pat->ty, kind);
}

static bool stored_variable(TbFn *f, const AstDecl *d, uint32_t index, const Ty *ty, Stmts *out) {
    const AstPatternBinding *b = &d->as.var_decl.bindings[index];
    TtStmt *s = tt_stmt(f->cx, d->mods & MOD_ASYNC ? TT_S_ASYNC_LET : TT_S_LET_VAR, b->pattern->loc);
    bool ok = initial_value(f, d, index, ty, &s->as.let_var.init);
    s->as.let_var.pat = tb_pattern(f, b->pattern, ty);
    if (!s->as.let_var.pat) return false;
    note_reference(f, d, s->as.let_var.pat);
    put(f, out, s);
    return ok;
}

static bool accessor_kind(StrView word, DclAcc *out) {
    static const struct { const char *word; DclAcc acc; } kinds[] = {
        {"get", DCL_GET}, {"set", DCL_SET}, {"_modify", DCL_MODIFY}, {"modify", DCL_MODIFY}, {"_read", DCL_READ},
        {"read", DCL_READ}, {"willSet", DCL_WILL_SET}, {"didSet", DCL_DID_SET},
        {"borrow", DCL_BORROW}, {"mutate", DCL_MUTATE},
    };
    for (size_t i = 0; i < sizeof kinds / sizeof *kinds; i++) {
        if (!sv_eq_cstr(word, kinds[i].word)) continue;
        *out = kinds[i].acc;
        return true;
    }
    return false;
}

/* A local variable with accessors: its memory if it has any, then each accessor as a local function. An observed one also
 * has the setter that calls the observers. */
static bool computed_variable(TbFn *f, const AstDecl *d, uint32_t index, const Ty *ty, Stmts *out) {
    const AstPatternBinding *b = &d->as.var_decl.bindings[index];
    const Dcl *var = b->pattern->kind == PAT_IDENT ? f->tq->pattern_var(f->tq->ctx, b->pattern) : NULL;
    if (!var) return tb_refuse(f, UNKNOWN, ACCESSORS, d->loc, "a local variable with accessors is not known");
    dcl_set_body_around(var, f->body);
    const Dcl **accessors = ONE_NEW_N(f->cx->arena, const Dcl *, b->accessor_count + 1);
    uint32_t count = b->accessor_count;
    bool observed = false;
    for (uint32_t i = 0; i < b->accessor_count; i++) {
        DclAcc acc;
        accessors[i] = accessor_kind(b->accessors[i].kind, &acc) ? dcl_accessor(f->cx, var, acc) : NULL;
        if (!accessors[i]) return tb_refuse(f, UNKNOWN, ACCESSORS, d->loc, "an accessor of a local variable is not known");
        observed = observed || acc == DCL_WILL_SET || acc == DCL_DID_SET;
    }
    if (observed) {
        accessors[count] = dcl_accessor(f->cx, var, DCL_SET);
        if (!accessors[count++]) return tb_refuse(f, UNKNOWN, ACCESSORS, d->loc, "the setter of an observed variable is not known");
    }
    bool ok = !observed || stored_variable(f, d, index, ty, out);
    tb_declare_computed(f, var, TB_VAR, ty, observed, accessors, count);
    for (uint32_t i = 0; i < count; i++) {
        TtStmt *s = tt_stmt(f->cx, TT_S_FUNC, d->loc);
        s->as.func = tb_func(f->cx, f->tq, f->file, f, accessors[i]);
        ok = ok && !s->as.func->refused;
        put(f, out, s);
    }
    return ok;
}

static bool variables(TbFn *f, const AstDecl *d, Stmts *out) {
    bool ok = true;
    for (uint32_t i = 0; i < d->as.var_decl.binding_count; i++) {
        const Ty *ty = f->tq->binding_type(f->tq->ctx, d, i);
        if (!ty_known(ty)) {
            ok = tb_refuse(f, UNKNOWN, BASE, d->loc, "the type of a variable is not known");
        } else if (d->as.var_decl.bindings[i].accessor_count) {
            ok = computed_variable(f, d, i, ty, out) && ok;
        } else {
            ok = stored_variable(f, d, i, ty, out) && ok;
        }
    }
    return ok;
}

/* ---- Other declarations ---- */

static bool local_function(TbFn *f, const AstDecl *d, Stmts *out) {
    const Dcl *func = local_dcl(f, d);
    if (!func) return tb_refuse(f, UNKNOWN, CLOSURES, d->loc, "a local function is not known");
    if (!dcl_is_local(func)) return true;       /* of the main file: built like any function */
    TtStmt *s = tt_stmt(f->cx, TT_S_FUNC, d->loc);
    s->as.func = tb_func(f->cx, f->tq, f->file, f, func);
    put(f, out, s);
    return !s->as.func->refused;
}

static bool local_type(TbFn *f, const AstDecl *d, Stmts *out) {
    const Dcl *type = local_dcl(f, d);
    if (!type) return tb_refuse(f, UNKNOWN, BASE, d->loc, "a local type is not known");
    if (!dcl_is_local(type)) return true;
    TtStmt *s = tt_stmt(f->cx, TT_S_TYPE, d->loc);
    s->as.decl = type;
    put(f, out, s);
    return tb_local_type(f, type);
}

static bool expression(TbFn *f, const AstExpr *e, SrcLoc loc, Stmts *out);

static bool declaration(TbFn *f, const AstDecl *d, Stmts *out) {
    switch (d->kind) {
        case DECL_VAR:
        case DECL_LET: return variables(f, d, out);
        case DECL_FUNC: return local_function(f, d, out);
        case DECL_STRUCT:
        case DECL_CLASS:
        case DECL_ACTOR:
        case DECL_ENUM:
        case DECL_PROTOCOL: return local_type(f, d, out);
        case DECL_STMT: return statement(f, d->as.stmt_decl.stmt, sv_empty(), out);
        case DECL_POUND_EXPR: return expression(f, d->as.pound_decl.expr, d->loc, out);
        case DECL_IMPORT:
        case DECL_EXTENSION:
        case DECL_TYPEALIAS:
        case DECL_OPERATOR:
        case DECL_PRECEDENCEGROUP:
        case DECL_MACRO: return true;
        case DECL_IF_CONFIG: return tb_refuse(f, BUG, CONTROL, d->loc, "a conditional block is left in a body");
        default: return tb_refuse(f, SOURCE, BASE, d->loc, "a declaration that cannot stand inside a function");
    }
}

/* ---- return, throw, yield, expressions ---- */

TtStmt *tb_return(TbFn *f, const AstExpr *e, SrcLoc loc) {
    if (!e) return tt_stmt(f->cx, TT_S_RETURN, loc);
    if (f->body->decl && f->body->decl->kind == DCL_ACCESSOR && f->body->decl->acc == DCL_MUTATE) {
        const AstExpr *inner = e;
        while (inner->kind == EXPR_UNSAFE) inner = inner->as.unary.inner;
        TtExpr *place = tb_expr(f, inner->kind == EXPR_INOUT ? inner->as.unary.inner : e);
        if (place && !place->lvalue) {
            tb_refuse(f, UNKNOWN, ACCESSORS, loc, "the operand of return in mutate is no place that can be changed");
            return NULL;
        }
        return expr_stmt(f, TT_S_RETURN, place, loc);
    }
    bool in_init = f->body->decl && f->body->decl->kind == DCL_INIT;
    if (!in_init) return expr_stmt(f, TT_S_RETURN, tb_result(f, e, f->result), loc);
    if (e->kind != EXPR_NIL || !(f->body->decl->flags & DCL_F_FAILABLE)) {
        tb_refuse(f, SOURCE, BASE, loc, "an init returns a value");
        return NULL;
    }
    const Ty *optional = ty_wrapped(f->cx, f->result) ? f->result : ty_optional(f->cx, f->result);
    return expr_stmt(f, TT_S_RETURN, nil_of(f, optional, e->loc), loc);
}

static TtStmt *throw_statement(TbFn *f, const AstStmt *s) {
    bool known = false;
    const Ty *thrown = f->tq->thrown(f->tq->ctx, s, &known);
    if (!known || !ty_known(thrown)) {
        tb_refuse(f, UNKNOWN, ERRORS, s->loc, "the type of the error that is thrown is not known");
        return NULL;
    }
    return expr_stmt(f, TT_S_THROW, tb_value_as(f, s->as.expr, thrown), s->loc);
}

/* `yield x` and `yield &x` are calls of a function `yield` in the syntax tree. */
static const AstExpr *yielded(const TbFn *f, const AstExpr *e) {
    const Dcl *d = f->body->decl;
    if (!d || d->kind != DCL_ACCESSOR || (d->acc != DCL_READ && d->acc != DCL_MODIFY)) return NULL;
    if (e->kind != EXPR_CALL || e->as.call.callee->kind != EXPR_IDENT || e->as.call.arg_count != 1) return NULL;
    return sv_eq_cstr(e->as.call.callee->as.ident.name, "yield") ? e->as.call.args[0].value : NULL;
}

static TtStmt *yield_statement(TbFn *f, const AstExpr *e, SrcLoc loc) {
    if (f->body->decl->acc == DCL_MODIFY) {
        const AstExpr *inner = e->kind == EXPR_UNSAFE ? e->as.unary.inner : e;
        TtExpr *place = tb_expr(f, inner->kind == EXPR_INOUT ? inner->as.unary.inner : e);
        if (place && !place->lvalue) {
            tb_refuse(f, UNKNOWN, ACCESSORS, loc, "the operand of yield is no place that can be changed");
            return NULL;
        }
        return expr_stmt(f, TT_S_YIELD, place, loc);
    }
    const Dcl *storage = f->body->decl->parent;
    const Ty *t = storage ? dcl_type(f->cx, storage) : NULL;
    if (ty_known(t) && storage->kind == DCL_SUBSCRIPT) t = t->as.func.result;
    if (ty_known(t)) return expr_stmt(f, TT_S_YIELD, tb_value_as(f, e, t), loc);
    tb_refuse(f, UNKNOWN, ACCESSORS, loc, "the type of a property is not known");
    return NULL;
}

/* `discard self` is a call of a function `discard` in the syntax tree. */
static const AstExpr *discarded(const TbFn *f, const AstExpr *e) {
    const Dcl *d = f->body->decl;
    const Dcl *type = d ? dcl_nominal(f->cx, d) : NULL;
    if (!d || d->kind != DCL_FUNC || !(d->flags & DCL_F_CONSUMING) ||
        !type || (type->kind != DCL_STRUCT && type->kind != DCL_ENUM)) return NULL;
    if (e->kind != EXPR_CALL || e->as.call.callee->kind != EXPR_IDENT || e->as.call.arg_count != 1 ||
        e->as.call.trailer_count || e->as.call.args[0].label.len ||
        e->as.call.args[0].value->kind != EXPR_SELF || f->tq->call(f->tq->ctx, e)) return NULL;
    return sv_eq_cstr(e->as.call.callee->as.ident.name, "discard") ? e->as.call.args[0].value : NULL;
}

static bool expression(TbFn *f, const AstExpr *e, SrcLoc loc, Stmts *out) {
    const AstExpr *operand = yielded(f, e);
    const AstExpr *dropped = operand ? NULL : discarded(f, e);
    TtStmt *s = operand ? yield_statement(f, operand, loc)
              : dropped ? expr_stmt(f, TT_S_DISCARD, tb_expr(f, dropped), loc)
                        : expr_stmt(f, TT_S_EXPR, tb_value_any(f, e), loc);
    if (s) put(f, out, s);
    return s != NULL;
}

static bool statement(TbFn *f, const AstStmt *s, StrView label, Stmts *out) {
    TtStmt *t = NULL;
    switch (s->kind) {
        case STMT_DECL: return declaration(f, s->as.decl, out);
        case STMT_EXPR: return expression(f, s->as.expr, s->loc, out);
        case STMT_RETURN: t = tb_return(f, s->as.expr, s->loc); break;
        case STMT_THROW: t = throw_statement(f, s); break;
        case STMT_BREAK:
        case STMT_CONTINUE: t = jump(f, s); break;
        case STMT_FALLTHROUGH: t = fallthrough(f, s); break;
        case STMT_DEFER: t = defer_statement(f, s); break;
        case STMT_GUARD:
            t = tt_stmt(f->cx, TT_S_GUARD, s->loc);
            t->as.if_.else_end = s->as.if_stmt.else_end;
            if (!guard_statement(f, s, t)) t = NULL;
            break;
        case STMT_IF:
        case STMT_SWITCH:
        case STMT_FOR_IN:
        case STMT_WHILE:
        case STMT_REPEAT_WHILE:
        case STMT_DO: t = control(f, s, label, NULL); break;
        case STMT_LABELED: t = labeled(f, s); break;
        case STMT_IF_CONFIG: return tb_refuse(f, BUG, CONTROL, s->loc, "a conditional block is left in a body");
        case STMT_ERROR: return tb_refuse(f, SOURCE, BASE, s->loc, "a statement that could not be parsed");
    }
    if (t) put(f, out, t);
    return t != NULL;
}

/* ---- Bodies ---- */

/* The one statement whose value a body returns without saying so. NULL with *ok true: it has none. */
static TtStmt *implicit_return(TbFn *f, const AstStmt *s, bool *ok) {
    bool in_init = f->body->decl && f->body->decl->kind == DCL_INIT;
    if (s->kind == STMT_EXPR && !yielded(f, s->as.expr) && (!in_init || s->as.expr->kind == EXPR_NIL)) {
        TtStmt *t = tb_return(f, s->as.expr, s->loc);
        *ok = t != NULL;
        return t;
    }
    if (s->kind != STMT_IF && s->kind != STMT_SWITCH && s->kind != STMT_DO) return NULL;
    TtStmt *t = expr_stmt(f, TT_S_RETURN, tb_stmt_value(f, s, f->result), s->loc);
    *ok = t != NULL;
    return t;
}

bool tb_fill_body(TbFn *f, const TqBody *body) {
    bool ok = true;
    if (body->implicit_return && body->count == 1) {
        TtStmt *s = implicit_return(f, body->stmts[0], &ok);
        if (!ok) tb_failed(f);
        if (s && f->body->end.line) s->loc = f->body->end;
        if (s || !ok) {
            TtStmt **stmts = ONE_NEW(f->cx->arena, TtStmt *);
            stmts[0] = s;
            f->body->stmts = stmts;
            f->body->stmt_count = s ? 1 : 0;
            return ok;
        }
    }
    return tb_stmts(f, body->stmts, body->count, &f->body->stmts, &f->body->stmt_count);
}
