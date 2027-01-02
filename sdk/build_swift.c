/* build_swift.c: the declarations of a Swift interface, joined with the facts in decls.tsv. */
#include "sdk_build.h"
#include "sdk_demangle.h"
#include "target.h"
#include "../compiler/parser.h"

#include <stdlib.h>

/* What the stock compiler of this SDK answers in `#if`. */
enum { COMPILER_MAJOR = 6, COMPILER_MINOR = 4, COMPILER_PATCH = 4 };

#define DECLS_HEADER "#start\tend\tkind\tname\tusr\textended_usr\tinterface_type\tflags\taccess\tgeneric_signature\trequirement_signature\tconformances\tparams"
enum { ROW_START, ROW_END, ROW_KIND, ROW_NAME, ROW_USR, ROW_EXTENDED, ROW_TYPE, ROW_FLAGS, ROW_ACCESS,
       ROW_GENERICS, ROW_REQUIREMENTS, ROW_CONFORMANCES, ROW_PARAMS, ROW_FIELDS };

/* Declarations made from one AstDecl have consecutive ids. */
typedef struct Spot { uint32_t offset, count; SdkDeclId first; } Spot;

typedef struct Loader {
    SdkBuild *b;
    SdkModuleId module;
    StrView text;
    StrView flags;               /* the interface's swift-module-flags */
    bool from_clang;
    const char *problem;         /* the first thing that is not understood */
    uint32_t problem_at;
    Spot *spots;                 /* ascending offsets */
    size_t spot_count, spot_cap;
} Loader;

/* What a declaration takes over from what contains it. */
typedef struct Outer {
    SdkDeclId id;
    AstDeclKind kind;            /* DECL_IMPORT at file scope */
    uint32_t introduced, deprecated;
    uint32_t flags;              /* UNAVAILABLE, DEPRECATED, MAIN_ACTOR, SPI */
} Outer;

static void problem(Loader *l, uint32_t at, const char *what) {
    if (l->problem) return;
    l->problem = what;
    l->problem_at = at;
}

static bool is_any(StrView s, const char *const *names) {
    for (; *names; names++) if (sv_eq_cstr(s, *names)) return true;
    return false;
}
#define IS_ANY(s, ...) is_any((s), (const char *const[]){ __VA_ARGS__, NULL })

static StrView trim(StrView s) {
    while (s.len && (s.ptr[0] == ' ' || s.ptr[0] == '\n' || s.ptr[0] == '\t')) { s.ptr++; s.len--; }
    while (s.len && (s.ptr[s.len - 1] == ' ' || s.ptr[s.len - 1] == '\n' || s.ptr[s.len - 1] == '\t')) s.len--;
    return s;
}

/* The next word of a list that spaces separate; empty at the end. */
static StrView next_word(StrView *s) {
    uint32_t i = 0;
    while (i < s->len && s->ptr[i] == ' ') i++;
    uint32_t start = i;
    while (i < s->len && s->ptr[i] != ' ') i++;
    StrView w = sv_make(s->ptr + start, i - start);
    *s = sv_make(s->ptr + i, s->len - i);
    return w;
}

/* The word after `option`, or empty. */
static StrView flag_value(StrView flags, const char *option) {
    for (StrView w; (w = next_word(&flags)).len;)
        if (sv_eq_cstr(w, option)) return next_word(&flags);
    return sv_empty();
}

static bool has_flag(StrView flags, const char *flag, const char *value) {
    for (StrView w; (w = next_word(&flags)).len;)
        if (sv_eq_cstr(w, flag)) {
            StrView rest = flags;
            if (!value || sv_eq_cstr(next_word(&rest), value)) return true;
        }
    return false;
}

/* ---- Conditions of #if ---- */

typedef struct Version { uint32_t part[6]; } Version;

static int compare_versions(Version a, Version b) {
    for (int i = 0; i < 6; i++) if (a.part[i] != b.part[i]) return a.part[i] < b.part[i] ? -1 : 1;
    return 0;
}

static bool read_version(StrView s, Version *v) {
    memset(v, 0, sizeof(*v));
    uint32_t n = 0, digits = 0;
    for (uint32_t i = 0; i < s.len; i++) {
        if (s.ptr[i] == '.') {
            if (!digits || ++n > 5) return false;
            digits = 0;
        } else if (s.ptr[i] >= '0' && s.ptr[i] <= '9' && v->part[n] < 100000000u) {
            v->part[n] = v->part[n] * 10 + (uint32_t)(s.ptr[i] - '0');
            digits++;
        } else {
            return false;
        }
    }
    return digits > 0;
}

static Version compiler_version(const Loader *l) {
    StrView ver = flag_value(l->flags, "-interface-compiler-version");
    Version v;
    if (ver.len && read_version(ver, &v)) return v;
    return (Version){{ COMPILER_MAJOR, COMPILER_MINOR, COMPILER_PATCH }};
}

/* `>=5.3` or `<6`, against what we are. */
static bool version_test(Loader *l, const AstExpr *arg, Version ours) {
    if (arg->kind != EXPR_PREFIX || !arg->as.op_expr.rhs) { problem(l, arg->loc.offset, "version in #if"); return false; }
    const AstExpr *first = arg->as.op_expr.rhs;
    while (first->kind == EXPR_MEMBER && first->as.member.base) first = first->as.member.base;
    uint32_t start = first->loc.offset, end = start;
    while (end < l->text.len && (l->text.ptr[end] == '.' || (l->text.ptr[end] >= '0' && l->text.ptr[end] <= '9'))) end++;
    Version v;
    if (!read_version(sv_make(l->text.ptr + start, end - start), &v)) { problem(l, start, "version in #if"); return false; }
    int c = compare_versions(ours, v);
    return sv_eq_cstr(arg->as.op_expr.op, "<") ? c < 0 : c >= 0;
}

static Version language_version(const Loader *l) {
    StrView mode = flag_value(l->flags, "-language-mode");
    if (!mode.len) mode = flag_value(l->flags, "-swift-version");
    if (sv_eq_cstr(mode, "4") || sv_eq_cstr(mode, "4.2")) return (Version){{ 4, 2, 0 }};
    if (mode.len == 0 || mode.ptr[0] == '5') return (Version){{ 5, 10, 0 }};
    Version cv = compiler_version(l);
    return (Version){{ cv.part[0], cv.part[1], 0 }};
}

/* Features that are on without a flag, off unless a flag turns them on, and never on here. */
static bool feature_on(Loader *l, StrView name, uint32_t at) {
    char flag[128];
    if (name.len >= sizeof(flag)) { problem(l, at, "feature in #if"); return false; }
    memcpy(flag, name.ptr, name.len);
    flag[name.len] = 0;
    if (has_flag(l->flags, "-enable-experimental-feature", flag) || has_flag(l->flags, "-enable-upcoming-feature", flag)) return true;
    if (IS_ANY(name, "Embedded", "Lifetimes", "LifetimeDependence", "Reparenting", "AddressableTypes", "AddressableParameters",
               "UnderscoreOwned")) return false;
    if (sv_starts_with_cstr(name, "Builtin")) return true;
    if (IS_ANY(name, "TildeSendable", "InlineAlways", "AsyncExecutionBehaviorAttributes", "ABIAttributeSE0479",
               "InoutLifetimeDependence", "LifetimeDependenceMutableAccessors", "NonexhaustiveAttribute", "BorrowInout",
               "AlwaysInheritActorContext", "AddressOfProperty2", "BorrowAndMutateAccessors", "NonescapableAccessorOnTrivial",
               "GeneralizedIsSameMetaTypeBuiltin", "SendableCompletionHandlers", "InlineArrayTypeSugar")) return true;
    problem(l, at, "feature in #if");
    return false;
}

static bool on_simulator(const Loader *l) {
    return l->b->target && strstr(l->b->target, "-simulator") != NULL;
}

static bool is_platform(const Loader *l, StrView name) {
    return sv_eq_cstr(name, sdk_target_platform(l->b->target)) ||
           (sv_eq_cstr(name, "OSX") && sdk_target_is_mac(l->b->target));
}

static bool platform_test(Loader *l, StrView fn, const AstExpr *arg) {
    StrView v = arg->kind == EXPR_IDENT ? arg->as.ident.name : sv_empty();
    if (sv_eq_cstr(fn, "os")) return sv_eq_cstr(v, "anyAppleOS") || is_platform(l, v);
    if (sv_eq_cstr(fn, "arch")) return sv_eq_cstr(v, "arm64");
    if (sv_eq_cstr(fn, "targetEnvironment")) return sv_eq_cstr(v, "simulator") && on_simulator(l);
    if (sv_eq_cstr(fn, "_runtime")) return IS_ANY(v, "_ObjC", "_multithreaded");
    if (sv_eq_cstr(fn, "_endian")) return sv_eq_cstr(v, "little");
    if (sv_eq_cstr(fn, "_pointerBitWidth")) return sv_eq_cstr(v, "_64");
    if (sv_eq_cstr(fn, "_ptrauth")) return sv_eq_cstr(v, "_none");
    if (sv_eq_cstr(fn, "_objectFileFormat")) return sv_eq_cstr(v, "MachO");
    if (sv_eq_cstr(fn, "_hasAtomicBitWidth")) return IS_ANY(v, "_8", "_16", "_32", "_64", "_128");
    if (sv_eq_cstr(fn, "hasFeature")) return feature_on(l, v, arg->loc.offset);
    if (sv_eq_cstr(fn, "hasAttribute") && IS_ANY(v, "c", "_cdecl", "abi", "available", "inlinable", "_lifetime")) return true;
    problem(l, arg->loc.offset, "test in #if");
    return false;
}

static bool condition(Loader *l, const AstExpr *e);

static bool call_condition(Loader *l, const AstExpr *e) {
    const AstExpr *callee = e->as.call.callee, *arg = e->as.call.arg_count ? e->as.call.args[0].value : NULL;
    if (callee->kind != EXPR_IDENT || !arg) { problem(l, e->loc.offset, "test in #if"); return false; }
    StrView fn = callee->as.ident.name;
    if (sv_eq_cstr(fn, "compiler")) return version_test(l, arg, compiler_version(l));
    if (sv_eq_cstr(fn, "swift")) return version_test(l, arg, language_version(l));
    if (!sv_eq_cstr(fn, "canImport")) return platform_test(l, fn, arg);
    if (e->as.call.arg_count == 1) {
        while (arg->kind == EXPR_MEMBER && arg->as.member.base) arg = arg->as.member.base;
        return arg->kind == EXPR_IDENT && sdk_build_find_module(l->b, arg->as.ident.name) != SDK_NONE;
    }
    if (e->as.call.arg_count != 2) { problem(l, e->loc.offset, "version in canImport"); return false; }
    StrView label = e->as.call.args[1].label;
    bool underlying = sv_eq_cstr(label, "_underlyingVersion");
    if (!underlying && !sv_eq_cstr(label, "_version")) { problem(l, e->loc.offset, "version in canImport"); return false; }
    const AstExpr *vexpr = e->as.call.args[1].value;
    Version want;
    bool parsed = false;
    if (vexpr && vexpr->kind == EXPR_STRING && vexpr->as.lit.len >= 2 &&
        vexpr->as.lit.ptr[0] == '"' && vexpr->as.lit.ptr[vexpr->as.lit.len - 1] == '"') {
        parsed = read_version(sv_make(vexpr->as.lit.ptr + 1, vexpr->as.lit.len - 2), &want);
    } else if (vexpr) {
        const AstExpr *first = vexpr;
        while (first->kind == EXPR_MEMBER && first->as.member.base) first = first->as.member.base;
        uint32_t start = first->loc.offset, end = start;
        while (end < l->text.len && (l->text.ptr[end] == '.' || (l->text.ptr[end] >= '0' && l->text.ptr[end] <= '9'))) end++;
        parsed = read_version(sv_make(l->text.ptr + start, end - start), &want);
    }
    if (!parsed) { problem(l, vexpr ? vexpr->loc.offset : e->loc.offset, "version in canImport"); return false; }
    bool is_sub = arg->kind == EXPR_MEMBER;
    const AstExpr *top = arg;
    while (top->kind == EXPR_MEMBER && top->as.member.base) top = top->as.member.base;
    if (top->kind != EXPR_IDENT) { problem(l, e->loc.offset, "version in canImport"); return false; }
    SdkModuleId id = sdk_build_find_module(l->b, top->as.ident.name);
    if (id == SDK_NONE) return false;
    if (!underlying && !is_sub && l->b->modules[id].interface_flags) {
        StrView ver = flag_value(sv_from_cstr(l->b->modules[id].interface_flags), "-user-module-version");
        Version have;
        if (ver.len && read_version(ver, &have)) return compare_versions(have, want) >= 0;
    }
    problem(l, e->loc.offset, "version in canImport");
    return false;
}

static bool condition(Loader *l, const AstExpr *e) {
    switch (e->kind) {
        case EXPR_BOOL: return e->as.bool_val;
        case EXPR_IDENT:
            if (e->as.ident.name.len > 1 && e->as.ident.name.ptr[0] == '$')
                return feature_on(l, sv_make(e->as.ident.name.ptr + 1, e->as.ident.name.len - 1), e->loc.offset);
            return false;        /* a flag that nobody set */
        case EXPR_TUPLE:
            if (e->as.tuple.elem_count == 1) return condition(l, e->as.tuple.elems[0].value);
            break;
        case EXPR_PREFIX:
            if (sv_eq_cstr(e->as.op_expr.op, "!")) return !condition(l, e->as.op_expr.rhs);
            break;
        case EXPR_BINARY:
            if (sv_eq_cstr(e->as.op_expr.op, "&&")) return condition(l, e->as.op_expr.lhs) && condition(l, e->as.op_expr.rhs);
            if (sv_eq_cstr(e->as.op_expr.op, "||")) return condition(l, e->as.op_expr.lhs) || condition(l, e->as.op_expr.rhs);
            break;
        case EXPR_CALL: return call_condition(l, e);
        default: break;
    }
    problem(l, e->loc.offset, "condition of #if");
    return false;
}

static const AstIfConfigClause *active_clause(Loader *l, const AstIfConfigClause *clauses, uint32_t count) {
    for (uint32_t i = 0; i < count; i++)
        if (!clauses[i].condition || condition(l, clauses[i].condition)) return &clauses[i];
    return NULL;
}

/* ---- Deciding every #if inside a declaration ---- */

static void decide_decl(Loader *l, AstDecl *d);
static void decide_expr(Loader *l, AstExpr *e);
static void decide_stmts(Loader *l, AstStmt ***list, uint32_t *count);
static void decide_type(Loader *l, AstType *t);

static bool has_decl_if(AstDecl **list, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) if (list[i]->kind == DECL_IF_CONFIG) return true;
    return false;
}

static uint32_t copy_active_decls(Loader *l, AstDecl **list, uint32_t count, AstDecl **out) {
    uint32_t n = 0;
    for (uint32_t i = 0; i < count; i++) {
        if (list[i]->kind != DECL_IF_CONFIG) {
            if (out) out[n] = list[i];
            n++;
            continue;
        }
        const AstIfConfigClause *c = active_clause(l, list[i]->as.if_config.clauses, list[i]->as.if_config.clause_count);
        if (c) n += copy_active_decls(l, c->decls, c->decl_count, out ? out + n : NULL);
    }
    return n;
}

static void decide_decls(Loader *l, AstDecl ***list, uint32_t *count) {
    if (has_decl_if(*list, *count)) {
        uint32_t n = copy_active_decls(l, *list, *count, NULL);
        AstDecl **out = ARENA_ALLOC_N(&l->b->arena, AstDecl *, n);
        *count = copy_active_decls(l, *list, *count, out);
        *list = out;
    }
    for (uint32_t i = 0; i < *count; i++) decide_decl(l, (*list)[i]);
}

static uint32_t copy_active_stmts(Loader *l, AstStmt **list, uint32_t count, AstStmt **out) {
    uint32_t n = 0;
    for (uint32_t i = 0; i < count; i++) {
        if (list[i]->kind != STMT_IF_CONFIG) {
            if (out) out[n] = list[i];
            n++;
            continue;
        }
        const AstIfConfigClause *c = active_clause(l, list[i]->as.if_config.clauses, list[i]->as.if_config.clause_count);
        if (c) n += copy_active_stmts(l, c->stmts, c->stmt_count, out ? out + n : NULL);
    }
    return n;
}

static uint32_t copy_active_cases(Loader *l, const AstSwitchCase *list, uint32_t count, AstSwitchCase *out) {
    uint32_t n = 0;
    for (uint32_t i = 0; i < count; i++) {
        if (!list[i].if_config) {
            if (list[i].directive) continue;    /* #warning */
            if (out) out[n] = list[i];
            n++;
            continue;
        }
        const AstIfConfigClause *c = active_clause(l, list[i].if_config, list[i].if_config_count);
        if (c) n += copy_active_cases(l, c->cases, c->case_count, out ? out + n : NULL);
    }
    return n;
}

static void decide_exprs(Loader *l, AstExpr **list, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) if (list[i]) decide_expr(l, list[i]);
}

static void decide_args(Loader *l, AstCallArg *args, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) if (args[i].value) decide_expr(l, args[i].value);
}

static void decide_trailers(Loader *l, AstTrailingClosure *t, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) decide_expr(l, t[i].closure);
}

static void decide_pattern(Loader *l, AstPattern *p) {
    while (p) {
        switch (p->kind) {
            case PAT_VALUE_BINDING: p = p->as.binding.inner; continue;
            case PAT_ENUM_CASE: p = p->as.enum_case.sub_pat; continue;
            case PAT_OPTIONAL: p = p->as.optional.inner; continue;
            case PAT_IS: p = p->as.is_pat.sub; continue;
            case PAT_EXPR: decide_expr(l, p->as.expr_pat.expr); return;
            case PAT_TUPLE:
                for (uint32_t i = 0; i < p->as.tuple.elem_count; i++) decide_pattern(l, p->as.tuple.elems[i].pat);
                return;
            case PAT_ERROR: problem(l, p->loc.offset, "pattern"); return;
            default: return;
        }
    }
}

static void decide_conditions(Loader *l, AstCondition *c, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) {
        decide_pattern(l, c[i].pattern);
        if (c[i].expr) decide_expr(l, c[i].expr);
    }
}

static void decide_cases(Loader *l, AstSwitchCase **list, uint32_t *count) {
    bool any = false;
    for (uint32_t i = 0; i < *count; i++) any |= (*list)[i].if_config || (*list)[i].directive;
    if (any) {
        uint32_t n = copy_active_cases(l, *list, *count, NULL);
        AstSwitchCase *out = ARENA_ALLOC_N(&l->b->arena, AstSwitchCase, n);
        *count = copy_active_cases(l, *list, *count, out);
        *list = out;
    }
    for (uint32_t i = 0; i < *count; i++) {
        AstSwitchCase *c = &(*list)[i];
        for (uint32_t k = 0; k < c->pattern_count; k++) {
            decide_pattern(l, c->patterns[k]);
            if (c->where_clauses && c->where_clauses[k]) decide_expr(l, c->where_clauses[k]);
        }
        decide_stmts(l, &c->stmts, &c->stmt_count);
    }
}

static void decide_catches(Loader *l, AstCatchClause *c, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) {
        for (uint32_t k = 0; k < c[i].pattern_count; k++) {
            decide_pattern(l, c[i].patterns[k]);
            if (c[i].where_clauses && c[i].where_clauses[k]) decide_expr(l, c[i].where_clauses[k]);
        }
        decide_stmts(l, &c[i].body, &c[i].body_count);
    }
}

static void decide_stmt(Loader *l, AstStmt *s) {
    while (s) {
        switch (s->kind) {
            case STMT_DECL: decide_decl(l, s->as.decl); return;
            case STMT_EXPR: case STMT_RETURN: case STMT_THROW:
                if (s->as.expr) decide_expr(l, s->as.expr);
                return;
            case STMT_DEFER: decide_stmts(l, &s->as.block.body, &s->as.block.body_count); return;
            case STMT_IF: case STMT_GUARD:
                decide_conditions(l, s->as.if_stmt.conds, s->as.if_stmt.cond_count);
                decide_stmts(l, &s->as.if_stmt.then_body, &s->as.if_stmt.then_count);
                decide_stmts(l, &s->as.if_stmt.else_body, &s->as.if_stmt.else_count);
                s = s->as.if_stmt.else_if;
                continue;
            case STMT_SWITCH:
                decide_expr(l, s->as.switch_stmt.subject);
                decide_cases(l, &s->as.switch_stmt.cases, &s->as.switch_stmt.case_count);
                return;
            case STMT_FOR_IN:
                decide_pattern(l, s->as.for_in.pattern);
                decide_expr(l, s->as.for_in.sequence);
                if (s->as.for_in.where_expr) decide_expr(l, s->as.for_in.where_expr);
                decide_stmts(l, &s->as.for_in.body, &s->as.for_in.body_count);
                return;
            case STMT_WHILE:
                decide_conditions(l, s->as.while_stmt.conds, s->as.while_stmt.cond_count);
                decide_stmts(l, &s->as.while_stmt.body, &s->as.while_stmt.body_count);
                return;
            case STMT_REPEAT_WHILE:
                decide_stmts(l, &s->as.repeat_while.body, &s->as.repeat_while.body_count);
                decide_expr(l, s->as.repeat_while.cond);
                return;
            case STMT_DO:
                decide_stmts(l, &s->as.do_stmt.body, &s->as.do_stmt.body_count);
                decide_catches(l, s->as.do_stmt.catches, s->as.do_stmt.catch_count);
                return;
            case STMT_LABELED: s = s->as.labeled.stmt; continue;
            case STMT_ERROR: case STMT_IF_CONFIG: problem(l, s->loc.offset, "statement"); return;
            case STMT_BREAK: case STMT_CONTINUE: case STMT_FALLTHROUGH: return;
        }
        return;
    }
}

static void decide_stmts(Loader *l, AstStmt ***list, uint32_t *count) {
    bool any = false;
    for (uint32_t i = 0; i < *count; i++) any |= (*list)[i]->kind == STMT_IF_CONFIG;
    if (any) {
        uint32_t n = copy_active_stmts(l, *list, *count, NULL);
        AstStmt **out = ARENA_ALLOC_N(&l->b->arena, AstStmt *, n);
        *count = copy_active_stmts(l, *list, *count, out);
        *list = out;
    }
    for (uint32_t i = 0; i < *count; i++) decide_stmt(l, (*list)[i]);
}

/* `x #if A .f() #else .g() #endif`: the members of the active branch go where the #if was. */
static void decide_chain(Loader *l, AstExpr *e) {
    AstExpr *base = e->as.if_config.base;
    const AstIfConfigClause *c = active_clause(l, e->as.if_config.clauses, e->as.if_config.clause_count);
    if (!base || base->kind == EXPR_KEYPATH || (c && !c->chain_base)) { problem(l, e->loc.offset, "#if around members"); return; }
    const AstExpr *result = base;
    if (c) {
        *c->chain_base = *base;
        result = c->chain;
    }
    AstExpr copy = *result;
    *e = copy;
}

static void decide_closure(Loader *l, AstExpr *e) {
    for (uint32_t i = 0; i < e->as.closure.capture_count; i++)
        if (e->as.closure.captures[i].init) decide_expr(l, e->as.closure.captures[i].init);
    decide_stmts(l, &e->as.closure.body, &e->as.closure.body_count);
}

static void decide_keypath(Loader *l, AstExpr *e) {
    for (uint32_t i = 0; i < e->as.keypath.comp_count; i++)
        decide_args(l, e->as.keypath.comps[i].args, e->as.keypath.comps[i].arg_count);
}

/* Everything but the leftmost operand, which is returned: sums and chains lean left and can be long. */
static AstExpr *decide_operands(Loader *l, AstExpr *e) {
    switch (e->kind) {
        case EXPR_STRING_INTERP: decide_exprs(l, e->as.interp.parts, e->as.interp.part_count); return NULL;
        case EXPR_MEMBER: return e->as.member.base;
        case EXPR_OPTIONAL_CHAIN: case EXPR_FORCE_UNWRAP: case EXPR_AWAIT: case EXPR_UNSAFE: case EXPR_CONSUME:
        case EXPR_COPY: case EXPR_EACH: case EXPR_REPEAT: case EXPR_INOUT:
            return e->as.unary.inner;
        case EXPR_CALL: case EXPR_SUBSCRIPT:
            decide_args(l, e->as.call.args, e->as.call.arg_count);
            decide_trailers(l, e->as.call.trailers, e->as.call.trailer_count);
            return e->as.call.callee;
        case EXPR_SPECIALIZE: return e->as.specialize.base;
        case EXPR_PREFIX: case EXPR_POSTFIX: case EXPR_BINARY: case EXPR_ASSIGN:
            if (e->as.op_expr.rhs) decide_expr(l, e->as.op_expr.rhs);
            return e->as.op_expr.lhs;
        case EXPR_TERNARY:
            decide_expr(l, e->as.ternary.cond);
            decide_expr(l, e->as.ternary.then_expr);
            return e->as.ternary.else_expr;
        case EXPR_CAST: return e->as.cast.expr;
        case EXPR_TRY: return e->as.try_expr.expr;
        case EXPR_CLOSURE: decide_closure(l, e); return NULL;
        case EXPR_TUPLE: decide_args(l, e->as.tuple.elems, e->as.tuple.elem_count); return NULL;
        case EXPR_ARRAY: decide_exprs(l, e->as.array.elems, e->as.array.elem_count); return NULL;
        case EXPR_DICT:
            for (uint32_t i = 0; i < e->as.dict.elem_count; i++) {
                decide_expr(l, e->as.dict.elems[i].key);
                decide_expr(l, e->as.dict.elems[i].value);
            }
            return NULL;
        case EXPR_KEYPATH: decide_keypath(l, e); return NULL;
        case EXPR_POUND_EXPR:
            decide_args(l, e->as.pound.args, e->as.pound.arg_count);
            decide_trailers(l, e->as.pound.trailers, e->as.pound.trailer_count);
            return NULL;
        case EXPR_IF: case EXPR_SWITCH: case EXPR_DO: decide_stmt(l, e->as.stmt_expr.stmt); return NULL;
        case EXPR_ERROR: problem(l, e->loc.offset, "expression"); return NULL;
        default: return NULL;
    }
}

static void decide_expr(Loader *l, AstExpr *e) {
    while (e) {
        while (e->kind == EXPR_IF_CONFIG && !l->problem) decide_chain(l, e);
        if (e->fold_error) problem(l, e->loc.offset, e->fold_error);
        if (l->problem) return;
        e = decide_operands(l, e);
    }
}

/* Only looks for what did not parse: a type holds no #if. */
static void decide_type(Loader *l, AstType *t) {
    if (t && t->kind == TYPE_ERROR) problem(l, t->loc.offset, "type");
}

static void decide_params(Loader *l, AstParam *p, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) {
        decide_type(l, p[i].type);
        if (p[i].default_val) decide_expr(l, p[i].default_val);
    }
}

static void decide_accessors(Loader *l, AstAccessor *a, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) decide_stmts(l, &a[i].body, &a[i].body_count);
}

static void decide_decl(Loader *l, AstDecl *d) {
    switch (d->kind) {
        case DECL_STRUCT: case DECL_CLASS: case DECL_ACTOR: case DECL_ENUM: case DECL_PROTOCOL: case DECL_EXTENSION:
            decide_decls(l, &d->as.type_decl.members, &d->as.type_decl.member_count);
            return;
        case DECL_ENUM_CASE:
            for (uint32_t i = 0; i < d->as.enum_case.elem_count; i++)
                decide_params(l, d->as.enum_case.elems[i].assoc_params, d->as.enum_case.elems[i].assoc_count);
            return;
        case DECL_FUNC: case DECL_INIT: case DECL_DEINIT: case DECL_SUBSCRIPT:
            decide_params(l, d->as.func_decl.params, d->as.func_decl.param_count);
            decide_type(l, d->as.func_decl.ret_type);
            decide_stmts(l, &d->as.func_decl.body, &d->as.func_decl.body_count);
            decide_accessors(l, d->as.func_decl.accessors, d->as.func_decl.accessor_count);
            return;
        case DECL_VAR: case DECL_LET:
            for (uint32_t i = 0; i < d->as.var_decl.binding_count; i++) {
                AstPatternBinding *v = &d->as.var_decl.bindings[i];
                decide_pattern(l, v->pattern);
                decide_type(l, v->type);
                if (v->init) decide_expr(l, v->init);
                decide_accessors(l, v->accessors, v->accessor_count);
            }
            return;
        case DECL_TYPEALIAS: case DECL_ASSOCIATEDTYPE: decide_type(l, d->as.alias_decl.aliased_type); return;
        case DECL_MACRO:
            if (sv_eq_cstr(d->as.macro_decl.name.name, "unparsed #if branch"))
                problem(l, d->loc.offset, "active #if branch that did not parse");
            return;
        case DECL_IMPORT: case DECL_PRECEDENCEGROUP: case DECL_OPERATOR: return;
        case DECL_IF_CONFIG: {   /* a single one, in a statement */
            const AstIfConfigClause *c = active_clause(l, d->as.if_config.clauses, d->as.if_config.clause_count);
            if (c && c->decl_count) problem(l, d->loc.offset, "#if in a statement");
            return;
        }
        case DECL_POUND_EXPR: case DECL_STMT: case DECL_ERROR: problem(l, d->loc.offset, "declaration"); return;
    }
}

/* ---- Attributes and availability ---- */

/* "MainActor" for "@_Concurrency::MainActor" and "@Swift.MainActor" */
static StrView attr_word(StrView name) {
    uint32_t start = name.len && name.ptr[0] == '@' ? 1 : 0;
    for (uint32_t i = start; i < name.len && name.ptr[i] != '<'; i++)
        if (name.ptr[i] == '.' || name.ptr[i] == ':') start = i + 1;
    uint32_t end = start;
    while (end < name.len && name.ptr[end] != '<') end++;
    return sv_make(name.ptr + start, end - start);
}

static bool has_attr(AstAttrList list, const char *word) {
    for (uint32_t i = 0; i < list.count; i++) if (sv_eq_cstr(attr_word(list.items[i].name), word)) return true;
    return false;
}

/* The next argument between top-level commas; false at the end. */
static bool next_arg(StrView *s, StrView *arg) {
    if (!s->len) return false;
    uint32_t i = 0, depth = 0;
    bool quoted = false;
    for (; i < s->len; i++) {
        char c = s->ptr[i];
        if (quoted) {
            if (c == '\\') i++;
            else if (c == '"') quoted = false;
        } else if (c == '"') quoted = true;
        else if (c == '(') depth++;
        else if (c == ')') { if (depth) depth--; }
        else if (c == ',' && !depth) break;
    }
    if (i > s->len) i = s->len;
    *arg = trim(sv_make(s->ptr, i));
    uint32_t used = i < s->len ? i + 1 : i;
    *s = sv_make(s->ptr + used, s->len - used);
    return true;
}

/* major << 16 | minor << 8 | patch; a version "far in the future" keeps its order */
static uint32_t pack_version(Loader *l, StrView s, uint32_t at) {
    Version v;
    if (!read_version(trim(s), &v)) { problem(l, at, "version in @available"); return 0; }
    for (int i = 1; i < 3; i++) if (v.part[i] > 255) v.part[i] = 255;
    if (v.part[0] > 65535) return 65535u << 16;
    return v.part[0] << 16 | v.part[1] << 8 | v.part[2];
}

typedef struct Facts {
    uint32_t introduced, any_introduced;    /* for the target's platform, and for all of the family */
    uint32_t deprecated;
    bool unavailable, is_deprecated;
} Facts;

enum { DEPRECATED_ALWAYS = 1 };

static uint32_t target_version(const Loader *l) { return sdk_target_version(l->b->target); }

static bool label(StrView arg, const char *name, StrView *value) {
    size_t n = strlen(name);
    if (arg.len <= n || memcmp(arg.ptr, name, n) != 0) return false;
    StrView rest = trim(sv_make(arg.ptr + n, arg.len - (uint32_t)n));
    if (!rest.len || rest.ptr[0] != ':') return false;
    *value = trim(sv_make(rest.ptr + 1, rest.len - 1));
    return true;
}

static void later(uint32_t *a, uint32_t v) { if (v > *a) *a = v; }

/* `iOS 17.0, macOS 14.0, *` */
static void short_availability(Loader *l, StrView arg, uint32_t at, Facts *f) {
    uint32_t n = 0;
    while (n < arg.len && arg.ptr[n] != ' ') n++;
    StrView platform = sv_make(arg.ptr, n), version = sv_make(arg.ptr + n, arg.len - n);
    if (is_platform(l, platform)) later(&f->introduced, pack_version(l, version, at));
    else if (sv_eq_cstr(platform, "anyAppleOS")) later(&f->any_introduced, pack_version(l, version, at));
}

/* The image folds obsoletion through 5.0 into the flag. Earlier modes consult the original attributes. */
static void language_availability(Loader *l, StrView args, uint32_t at, Facts *f) {
    StrView arg, v;
    while (next_arg(&args, &arg)) {
        if (label(arg, "obsoleted", &v)) f->unavailable |= pack_version(l, v, at) <= 5u << 16;
        else if (label(arg, "deprecated", &v) && pack_version(l, v, at) <= 5u << 16) {
            f->is_deprecated = true;
            f->deprecated = DEPRECATED_ALWAYS;
        }
    }
}

/* `iOS, introduced: 13.0, deprecated: 17.0`; the platform is taken off already */
static void long_availability(Loader *l, StrView args, uint32_t at, bool family, Facts *f) {
    StrView arg, v;
    while (next_arg(&args, &arg)) {
        if (sv_eq_cstr(arg, "unavailable")) f->unavailable = true;
        else if (sv_eq_cstr(arg, "deprecated")) { f->is_deprecated = true; f->deprecated = DEPRECATED_ALWAYS; }
        else if (label(arg, "introduced", &v)) later(family ? &f->any_introduced : &f->introduced, pack_version(l, v, at));
        else if (label(arg, "deprecated", &v)) {
            uint32_t d = pack_version(l, v, at);
            if (!f->deprecated || d < f->deprecated) f->deprecated = d;
            f->is_deprecated |= d <= target_version(l);
        } else if (label(arg, "obsoleted", &v)) f->unavailable |= pack_version(l, v, at) <= target_version(l);
        else if (!sv_eq_cstr(arg, "noasync") && !label(arg, "message", &v) && !label(arg, "renamed", &v))
            problem(l, at, "argument of @available");
    }
}

static bool is_long_form(StrView rest) {
    StrView arg, v;
    if (!next_arg(&rest, &arg)) return false;
    return IS_ANY(arg, "unavailable", "deprecated", "noasync") || label(arg, "introduced", &v) || label(arg, "deprecated", &v) ||
           label(arg, "obsoleted", &v) || label(arg, "message", &v) || label(arg, "renamed", &v);
}

static void read_available(Loader *l, const AstAttr *a, Facts *f) {
    StrView args = trim(a->raw_args), arg;
    if (args.len < 2) { problem(l, a->loc.offset, "@available"); return; }
    args = trim(sv_make(args.ptr + 1, args.len - 2));
    StrView rest = args;
    if (!next_arg(&rest, &arg)) { problem(l, a->loc.offset, "@available"); return; }
    if (is_long_form(rest)) {
        if (sv_eq_cstr(arg, "swift")) language_availability(l, rest, a->loc.offset, f);
        else if (IS_ANY(arg, "*", "anyAppleOS") || is_platform(l, arg)) long_availability(l, rest, a->loc.offset, sv_eq_cstr(arg, "anyAppleOS"), f);
        return;
    }
    while (next_arg(&args, &arg)) short_availability(l, arg, a->loc.offset, f);
}

/* `@backDeployed(before: iOS 17.0, macOS 14.0)` */
static uint32_t back_deployed_before(Loader *l, AstAttrList attrs) {
    Facts f = {0};
    for (uint32_t i = 0; i < attrs.count; i++) {
        if (!sv_eq_cstr(attrs.items[i].name, "@backDeployed")) continue;
        StrView args = trim(attrs.items[i].raw_args), list, arg;
        if (args.len < 2 || !label(trim(sv_make(args.ptr + 1, args.len - 2)), "before", &list)) {
            problem(l, attrs.items[i].loc.offset, "@backDeployed");
            continue;
        }
        while (next_arg(&list, &arg)) short_availability(l, arg, attrs.items[i].loc.offset, &f);
    }
    return f.introduced ? f.introduced : f.any_introduced;
}

static void set_availability(Loader *l, SdkBuildDecl *d, AstAttrList attrs, const Outer *outer) {
    Facts f = {0};
    for (uint32_t i = 0; i < attrs.count; i++)
        if (sv_eq_cstr(attrs.items[i].name, "@available")) read_available(l, &attrs.items[i], &f);
    d->introduced = f.introduced ? f.introduced : f.any_introduced;
    later(&d->introduced, outer->introduced);
    d->deprecated = f.deprecated;
    d->back_deployed_before = back_deployed_before(l, attrs);
    if (outer->deprecated && (!d->deprecated || outer->deprecated < d->deprecated)) d->deprecated = outer->deprecated;
    if (f.unavailable) d->flags |= SDK_DECL_UNAVAILABLE;
    if (f.is_deprecated) d->flags |= SDK_DECL_DEPRECATED;
    d->flags |= outer->flags & (SDK_DECL_UNAVAILABLE | SDK_DECL_DEPRECATED | SDK_DECL_SPI);
}

/* ---- Declarations ---- */

static bool is_type_kind(AstDeclKind k) {
    return k == DECL_STRUCT || k == DECL_CLASS || k == DECL_ACTOR || k == DECL_ENUM || k == DECL_PROTOCOL;
}

static bool has_isolated_param(const AstDecl *d) {
    if (d->kind != DECL_FUNC && d->kind != DECL_INIT && d->kind != DECL_SUBSCRIPT) return false;
    for (uint32_t i = 0; i < d->as.func_decl.param_count; i++)
        for (const AstType *t = d->as.func_decl.params[i].type; t && t->kind == TYPE_ATTRIBUTED; t = t->as.attributed.inner)
            if (ast_has_specifier(t, "isolated")) return true;
    return false;
}

/* Types in a type, cases and `deinit` do not take over the isolation of what contains them. */
static bool on_main_actor(const AstDecl *d, const Outer *outer) {
    if (has_attr(d->attrs, "MainActor")) return true;
    if (!(outer->flags & SDK_DECL_MAIN_ACTOR) || (d->mods & MOD_NONISOLATED) || has_attr(d->attrs, "concurrent")) return false;
    for (uint32_t i = 0; i < d->attrs.count; i++) {  /* another global actor */
        StrView w = attr_word(d->attrs.items[i].name);
        if (w.len > 5 && memcmp(w.ptr + w.len - 5, "Actor", 5) == 0) return false;
    }
    if (d->kind == DECL_DEINIT) return (d->mods & MOD_ISOLATED) != 0;
    return (d->kind == DECL_FUNC || d->kind == DECL_INIT || d->kind == DECL_SUBSCRIPT || d->kind == DECL_VAR ||
            d->kind == DECL_LET) && !has_isolated_param(d);
}

static uint32_t emission_flags(AstAttrList attrs, bool has_body) {
    if (has_attr(attrs, "_alwaysEmitIntoClient")) return SDK_DECL_CLIENT_EMITTED;
    for (uint32_t i = 0; i < attrs.count; i++)
        if (sv_eq_cstr(attrs.items[i].name, "@export") && sv_eq_cstr(trim(attrs.items[i].raw_args), "(implementation)"))
            return SDK_DECL_CLIENT_EMITTED;
    return has_body ? SDK_DECL_INLINABLE : 0;
}

static void set_accessors(SdkBuildDecl *d, const AstAccessor *a, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) {
        d->has_body |= a[i].has_body;
        if (!(d->flags & SDK_DECL_CLIENT_EMITTED)) d->flags |= emission_flags(a[i].attrs, a[i].has_body);
        if (has_attr(a[i].attrs, "_transparent")) d->flags |= SDK_DECL_TRANSPARENT;
        if (a[i].is_async) d->mods |= MOD_ASYNC;
        if (a[i].is_throws) d->mods |= MOD_THROWS;
    }
}

static bool is_generic(const AstDecl *d) {
    switch (d->kind) {
        case DECL_STRUCT: case DECL_CLASS: case DECL_ACTOR: case DECL_ENUM:
            return d->as.type_decl.generics.param_count || d->as.type_decl.where_clause.req_count;
        case DECL_FUNC: case DECL_INIT: case DECL_SUBSCRIPT:
            return d->as.func_decl.generics.param_count || d->as.func_decl.where_clause.req_count;
        case DECL_TYPEALIAS: return d->as.alias_decl.generics.param_count || d->as.alias_decl.where_clause.req_count;
        case DECL_MACRO: return d->as.macro_decl.generics.param_count || d->as.macro_decl.where_clause.req_count;
        default: return false;
    }
}

static void set_flags(Loader *l, SdkBuildDecl *d, const AstDecl *ast, const Outer *outer) {
    AstAttrList at = ast->attrs;
    if (ast->mods & (MOD_STATIC | MOD_CLASS)) d->flags |= SDK_DECL_STATIC;
    if (is_generic(ast)) d->flags |= SDK_DECL_GENERIC;
    if (outer->kind == DECL_PROTOCOL) d->flags |= SDK_DECL_PROTOCOL_MEMBER;
    if (outer->kind == DECL_EXTENSION) d->flags |= SDK_DECL_EXTENSION_MEMBER;
    if (has_attr(at, "_transparent")) d->flags |= SDK_DECL_TRANSPARENT;
    if (has_attr(at, "frozen")) d->flags |= SDK_DECL_FROZEN;
    if (has_attr(at, "usableFromInline")) d->flags |= SDK_DECL_USABLE_FROM_INLINE;
    if (has_attr(at, "_disfavoredOverload")) d->flags |= SDK_DECL_DISFAVORED;
    if (has_attr(at, "_spi")) d->flags |= SDK_DECL_SPI;
    if (on_main_actor(ast, outer)) d->flags |= SDK_DECL_MAIN_ACTOR;
    if (is_type_kind(ast->kind) && ast->kind != DECL_PROTOCOL &&
        (has_attr(at, "frozen") || has_attr(at, "_fixed_layout") || !(l->b->modules[l->module].info.flags & SDK_MOD_RESILIENT)))
        d->flags |= SDK_DECL_FIXED_LAYOUT;
    set_availability(l, d, at, outer);
}

typedef struct Name { char *s; size_t len, cap; } Name;

static void name_add(Name *n, const char *s, size_t len) {
    if (n->len + len > n->cap) {
        n->cap = (n->len + len) * 2;
        n->s = realloc(n->s, n->cap);
        if (!n->s) { fprintf(stderr, "sdk build: out of memory\n"); exit(2); }
    }
    memcpy(n->s + n->len, s, len);
    n->len += len;
}

static bool is_operator(StrView s) {
    return s.len && !((unsigned char)s.ptr[0] >= 0x80 || s.ptr[0] == '_' || s.ptr[0] == '$' || (s.ptr[0] >= '0' && s.ptr[0] <= '9') ||
                      (s.ptr[0] >= 'a' && s.ptr[0] <= 'z') || (s.ptr[0] >= 'A' && s.ptr[0] <= 'Z'));
}

/* "f(_:to:)". `x: T` has the label x in a function, and none in a subscript, a case or an operator. */
static const char *full_name(Loader *l, StrView base, const AstParam *params, uint32_t count, bool names_are_labels) {
    Name n = {0};
    name_add(&n, base.ptr, base.len);
    name_add(&n, "(", 1);
    for (uint32_t i = 0; i < count; i++) {
        StrView s = params[i].label;     /* the parser gives `x: T` the label x in every case */
        if (s.len && !names_are_labels && s.ptr == params[i].name.name.ptr) s = sv_empty();
        if (!s.len && names_are_labels) s = params[i].name.name;
        if (s.len) name_add(&n, s.ptr, s.len);
        else name_add(&n, "_", 1);
        name_add(&n, ":", 1);
    }
    name_add(&n, ")", 1);
    const char *out = arena_copy_bytes(&l->b->arena, n.s, n.len);
    free(n.s);
    return out;
}

static StrView name_from_pattern(const AstPattern *p, uint32_t *index);

static void add_spot(Loader *l, uint32_t offset, SdkDeclId first, uint32_t count) {
    if (l->spot_count == l->spot_cap) {
        l->spot_cap = l->spot_cap ? l->spot_cap * 2 : 1024;
        l->spots = realloc(l->spots, l->spot_cap * sizeof(*l->spots));
        if (!l->spots) { fprintf(stderr, "sdk build: out of memory\n"); exit(2); }
    }
    l->spots[l->spot_count++] = (Spot){ offset, count, first };
}

static SdkDeclId new_decl(Loader *l, AstDecl *ast, uint32_t element, StrView name, const Outer *outer) {
    SdkBuild *b = l->b;
    SdkDeclId id = sdk_build_add_decl(b);
    SdkBuildDecl *d = &b->decls[id];
    d->ast = ast;
    d->element = element;
    d->kind = ast->kind;
    d->module = l->module;
    d->parent = outer->id;
    d->mods = ast->mods;
    d->name = d->full_name = arena_copy_bytes(&b->arena, name.ptr, name.len);
    d->src_start = ast->loc.offset;
    d->src_end = ast->loc.offset + ast->loc.len;
    d->from_clang_text = l->from_clang;
    set_flags(l, d, ast, outer);
    if (outer->id) sdk_build_add_member(b, outer->id, id);
    else sdk_build_push(&b->modules[l->module].decls, &b->modules[l->module].decl_count, &b->modules[l->module].decl_cap, id);
    return id;
}

static void add_one(Loader *l, AstDecl *ast, StrView name, const Outer *outer) {
    add_spot(l, ast->loc.offset, new_decl(l, ast, 0, name, outer), 1);
}

static void add_function(Loader *l, AstDecl *ast, const Outer *outer) {
    StrView name = ast->kind == DECL_FUNC ? ast->as.func_decl.name.name
                 : sv_from_cstr(ast->kind == DECL_INIT ? "init" : ast->kind == DECL_DEINIT ? "deinit" : "subscript");
    add_one(l, ast, name, outer);
    SdkBuildDecl *d = &l->b->decls[l->b->decl_count - 1];
    if (ast->kind != DECL_DEINIT)
        d->full_name = full_name(l, name, ast->as.func_decl.params, ast->as.func_decl.param_count,
                                 ast->kind != DECL_SUBSCRIPT && !(ast->kind == DECL_FUNC && is_operator(name) && !ast->as.func_decl.name.backticked));
    d->has_body = ast->as.func_decl.has_body && !ast->as.func_decl.accessor_count;
    d->flags |= emission_flags(ast->attrs, d->has_body);
    set_accessors(d, ast->as.func_decl.accessors, ast->as.func_decl.accessor_count);
}

/* The names of a pattern, one after the other. */
static StrView name_from_pattern(const AstPattern *p, uint32_t *index) {
    while (p && p->kind == PAT_VALUE_BINDING) p = p->as.binding.inner;
    if (!p) return sv_empty();
    if (p->kind == PAT_IDENT) return (*index)-- == 0 ? p->as.ident.name : sv_empty();
    if (p->kind != PAT_TUPLE) return sv_empty();
    for (uint32_t i = 0; i < p->as.tuple.elem_count; i++) {
        StrView n = name_from_pattern(p->as.tuple.elems[i].pat, index);
        if (n.len) return n;
    }
    return sv_empty();
}

static void add_variables(Loader *l, AstDecl *ast, const Outer *outer) {
    SdkDeclId first = l->b->decl_count;
    for (uint32_t i = 0; i < ast->as.var_decl.binding_count; i++) {
        const AstPatternBinding *v = &ast->as.var_decl.bindings[i];
        for (uint32_t k = 0;; k++) {
            uint32_t index = k;
            StrView name = name_from_pattern(v->pattern, &index);
            if (!name.len) {
                if (k == 0) problem(l, ast->loc.offset, "variable without a name");
                break;
            }
            SdkDeclId id = new_decl(l, ast, i, name, outer);     /* may move the table */
            SdkBuildDecl *d = &l->b->decls[id];
            d->has_body = false;
            d->flags |= has_attr(ast->attrs, "_alwaysEmitIntoClient") ? SDK_DECL_CLIENT_EMITTED : 0;
            set_accessors(d, v->accessors, v->accessor_count);
        }
    }
    add_spot(l, ast->loc.offset, first, l->b->decl_count - first);
}

static void add_cases(Loader *l, AstDecl *ast, const Outer *outer) {
    SdkDeclId first = l->b->decl_count;
    for (uint32_t i = 0; i < ast->as.enum_case.elem_count; i++) {
        const AstEnumCaseElem *e = &ast->as.enum_case.elems[i];
        SdkDeclId id = new_decl(l, ast, i, e->name.name, outer);
        if (e->has_assoc_params)
            l->b->decls[id].full_name = full_name(l, e->name.name, e->assoc_params, e->assoc_count, false);
    }
    add_spot(l, ast->loc.offset, first, l->b->decl_count - first);
}

static void add_decl(Loader *l, AstDecl *ast, const Outer *outer);

static void add_type(Loader *l, AstDecl *ast, const Outer *outer) {
    add_one(l, ast, ast->kind == DECL_EXTENSION ? sv_empty() : ast->as.type_decl.name.name, outer);
    SdkDeclId id = l->b->decl_count - 1;
    const SdkBuildDecl *d = &l->b->decls[id];
    Outer inner = { id, ast->kind, d->introduced, d->deprecated, d->flags };
    for (uint32_t i = 0; i < ast->as.type_decl.member_count; i++) add_decl(l, ast->as.type_decl.members[i], &inner);
}

static void add_decl(Loader *l, AstDecl *ast, const Outer *outer) {
    switch (ast->kind) {
        case DECL_IMPORT: return;
        case DECL_STRUCT: case DECL_CLASS: case DECL_ACTOR: case DECL_ENUM: case DECL_PROTOCOL: case DECL_EXTENSION:
            add_type(l, ast, outer);
            return;
        case DECL_ENUM_CASE: add_cases(l, ast, outer); return;
        case DECL_FUNC: case DECL_INIT: case DECL_DEINIT: case DECL_SUBSCRIPT: add_function(l, ast, outer); return;
        case DECL_VAR: case DECL_LET: add_variables(l, ast, outer); return;
        case DECL_TYPEALIAS: case DECL_ASSOCIATEDTYPE: add_one(l, ast, ast->as.alias_decl.name.name, outer); return;
        case DECL_PRECEDENCEGROUP: add_one(l, ast, ast->as.precedence_decl.name.name, outer); return;
        case DECL_OPERATOR: add_one(l, ast, ast->as.operator_decl.op, outer); return;
        case DECL_MACRO:
            add_one(l, ast, ast->as.macro_decl.name.name, outer);
            l->b->decls[l->b->decl_count - 1].full_name = full_name(l, ast->as.macro_decl.name.name, ast->as.macro_decl.params,
                                                                    ast->as.macro_decl.param_count, true);
            return;
        case DECL_IF_CONFIG: case DECL_POUND_EXPR: case DECL_STMT: case DECL_ERROR:
            problem(l, ast->loc.offset, "declaration");
            return;
    }
}

static uint32_t line_of(StrView text, uint32_t at) {
    uint32_t line = 1;
    for (uint32_t i = 0; i < at && i < text.len; i++) line += text.ptr[i] == '\n';
    return line;
}

static bool add_source(Loader *l, const SourceFile *source) {
    AstDecl **decls = source->decls;
    uint32_t count = source->decl_count;
    decide_decls(l, &decls, &count);
    const Outer file = { .kind = DECL_IMPORT };
    for (uint32_t i = 0; i < count && !l->problem; i++) add_decl(l, decls[i], &file);
    if (!l->problem) return true;
    return sdk_build_fail(l->b, "%s:%u: not understood: %s", l->b->modules[l->module].info.name,
                          line_of(l->text, l->problem_at), l->problem);
}

static StrView header_line(StrView text, const char *key) {
    size_t n = strlen(key);
    for (uint32_t i = 0; i < text.len && text.ptr[i] == '/';) {
        const char *eol = memchr(text.ptr + i, '\n', text.len - i);
        uint32_t end = eol ? (uint32_t)(eol - text.ptr) : text.len;
        if (end - i >= n && memcmp(text.ptr + i, key, n) == 0)
            return trim(sv_make(text.ptr + i + n, end - i - (uint32_t)n));
        i = end + 1;
    }
    return sv_empty();
}

bool sdk_build_add_source(SdkBuild *b, SdkModuleId module, StrView text, const SourceFile *source, bool from_clang) {
    Loader l = { .b = b, .module = module, .text = text, .from_clang = from_clang,
                 .flags = header_line(text, "// swift-module-flags:") };
    bool ok = add_source(&l, source);
    free(l.spots);
    return ok;
}

/* ---- Operators and imports of all interfaces ---- */

typedef struct Source {
    bool read, missing;
    StrView text, operators;     /* operators: only the declarations of them */
    uint32_t *imports, *exports; /* exports: imports that whoever imports this module sees too */
    uint32_t import_count, import_cap, export_count, export_cap;
    uint32_t seen;               /* number of the last walk that came here */
} Source;

typedef struct SdkSwiftSources {
    Source *of;                  /* by module */
    uint32_t count, walk;
    StrView *table_key;          /* operator texts of the tables made so far, one after the other */
    const OperatorTable *last_table;
    uint32_t last_count;
} SdkSwiftSources;

static bool read_text(SdkBuild *b, SdkModuleId module, StrView *text) {
    const char *name = b->modules[module].info.name;
    size_t n = strlen(b->dir) + strlen(name) + sizeof("/.swiftinterface");
    char *path = arena_alloc(&b->arena, n, 1);
    snprintf(path, n, "%s/%s.swiftinterface", b->dir, name);
    FILE *f = fopen(path, "r");
    if (!f) return sdk_build_fail(b, "%s: cannot be read", path);
    bool ok = fseek(f, 0, SEEK_END) == 0;
    long size = ok ? ftell(f) : -1;
    ok = size >= 0 && (unsigned long)size < UINT32_MAX && fseek(f, 0, SEEK_SET) == 0;
    char *p = ok ? arena_alloc(&b->arena, (size_t)size + 1, 1) : NULL;
    ok = ok && fread(p, 1, (size_t)size, f) == (size_t)size;
    fclose(f);
    if (!ok) return sdk_build_fail(b, "%s: cannot be read", path);
    p[size] = 0;
    *text = sv_make(p, (uint32_t)size);
    return true;
}

static bool in_list(const uint32_t *list, uint32_t count, uint32_t value) {
    for (uint32_t i = 0; i < count; i++) if (list[i] == value) return true;
    return false;
}

/* `@_exported import struct M.T`: M */
static void scan_import(SdkBuild *b, Source *s, StrView line) {
    bool exported = false;
    StrView w = next_word(&line);
    for (; w.len && w.ptr[0] == '@'; w = next_word(&line)) exported |= sv_eq_cstr(w, "@_exported");
    if (IS_ANY(w, "public", "package", "internal")) w = next_word(&line);
    if (!sv_eq_cstr(w, "import")) return;
    w = next_word(&line);
    if (IS_ANY(w, "struct", "class", "enum", "protocol", "func", "var", "let", "typealias")) w = next_word(&line);
    uint32_t n = 0;
    while (n < w.len && w.ptr[n] != '.' && w.ptr[n] != ':') n++;
    SdkModuleId id = sdk_build_find_module(b, sv_make(w.ptr, n));
    if (!id) return;             /* reported when the module itself is loaded */
    if (!in_list(s->imports, s->import_count, id)) sdk_build_push(&s->imports, &s->import_count, &s->import_cap, id);
    if (exported && !in_list(s->exports, s->export_count, id)) sdk_build_push(&s->exports, &s->export_count, &s->export_cap, id);
}

static uint32_t line_end(StrView t, uint32_t at) {
    const char *eol = memchr(t.ptr + at, '\n', t.len - at);
    return eol ? (uint32_t)(eol - t.ptr) + 1 : t.len;
}

static uint32_t *to_arena(SdkBuild *b, uint32_t *list, uint32_t count) {
    uint32_t *out = ARENA_ALLOC_N(&b->arena, uint32_t, count);
    if (count) memcpy(out, list, count * sizeof(*out));
    free(list);
    return out;
}

/* Interfaces have each of these at the start of a line. */
static void scan_lines(SdkBuild *b, Source *s) {
    Name ops = {0};
    StrView t = s->text;
    for (uint32_t at = 0, end; at < t.len; at = end) {
        end = line_end(t, at);
        char c = t.ptr[at];
        if (c != 'i' && c != 'p' && c != '@') continue;
        StrView line = trim(sv_make(t.ptr + at, end - at));
        if (sv_starts_with_cstr(line, "precedencegroup ")) {
            while (end < t.len && !memchr(t.ptr + at, '}', end - at)) end = line_end(t, end);
            name_add(&ops, t.ptr + at, end - at);
        } else if (sv_starts_with_cstr(line, "infix operator ")) {
            name_add(&ops, t.ptr + at, end - at);
        } else if (c == 'i' || c == '@' || sv_starts_with_cstr(line, "public import ")) {
            scan_import(b, s, line);
        }
    }
    s->imports = to_arena(b, s->imports, s->import_count);
    s->exports = to_arena(b, s->exports, s->export_count);
    s->operators = sv_make(arena_copy_bytes(&b->arena, ops.s, ops.len), (uint32_t)ops.len);
    free(ops.s);
}

static bool open_source(SdkBuild *b, SdkModuleId module, Source **out) {
    if (!b->swift) b->swift = ARENA_ALLOC(&b->arena, SdkSwiftSources);
    if (b->swift->count < b->module_count) {
        Source *of = ARENA_ALLOC_N(&b->arena, Source, b->module_count);
        if (b->swift->count) memcpy(of, b->swift->of, b->swift->count * sizeof(*of));
        b->swift->of = of;
        b->swift->count = b->module_count;
    }
    Source *s = &b->swift->of[module];
    if (!s->read && !s->missing) {
        s->missing = !(b->modules[module].info.flags & SDK_MOD_SWIFT) || !read_text(b, module, &s->text);
        s->read = !s->missing;
        if (s->read) scan_lines(b, s);
    }
    *out = s;
    return s->read;
}

typedef struct Visible { StrView *texts; uint32_t count; } Visible;

static void see_module(SdkBuild *b, SdkModuleId module, Visible *v) {
    Source *s;
    if (!module || !open_source(b, module, &s) || s->seen == b->swift->walk) return;
    s->seen = b->swift->walk;
    if (s->operators.len) v->texts[v->count++] = s->operators;
    for (uint32_t i = 0; i < s->export_count; i++) see_module(b, s->exports[i], v);
}

/* The operators that the module sees. Most modules see the same ones, so the last table is kept. */
static const OperatorTable *operators_for(SdkBuild *b, SdkModuleId module) {
    Visible v = { ARENA_ALLOC_N(&b->arena, StrView, b->module_count), 0 };
    Source *s;
    if (!open_source(b, module, &s)) return NULL;
    b->swift->walk++;
    see_module(b, sdk_build_find_module(b, sv_from_cstr("Swift")), &v);
    see_module(b, sdk_build_find_module(b, sv_from_cstr("_Concurrency")), &v);
    see_module(b, sdk_build_find_module(b, sv_from_cstr("_StringProcessing")), &v);
    see_module(b, module, &v);
    for (uint32_t i = 0; i < s->import_count; i++) see_module(b, s->imports[i], &v);
    SdkSwiftSources *all = b->swift;
    bool same = all->table_key && v.count == all->last_count;
    for (uint32_t i = 0; same && i < v.count; i++) same = v.texts[i].ptr == all->table_key[i].ptr;
    if (!same) {
        all->last_table = parse_operator_table(&b->arena, v.texts, v.count);
        all->table_key = v.texts;
        all->last_count = v.count;
    }
    return all->last_table;
}

/* ---- Joining with decls.tsv ---- */

static bool kind_matches(StrView row, AstDeclKind kind) {
    static const struct { const char *row; AstDeclKind kind; } kinds[] = {
        { "struct", DECL_STRUCT }, { "class", DECL_CLASS }, { "class", DECL_ACTOR }, { "enum", DECL_ENUM },
        { "protocol", DECL_PROTOCOL }, { "extension", DECL_EXTENSION }, { "enum_element", DECL_ENUM_CASE },
        { "func", DECL_FUNC }, { "constructor", DECL_INIT }, { "destructor", DECL_DEINIT },
        { "subscript", DECL_SUBSCRIPT }, { "var", DECL_VAR }, { "var", DECL_LET }, { "typealias", DECL_TYPEALIAS },
        { "associated_type", DECL_ASSOCIATEDTYPE }, { "macro", DECL_MACRO }, { "precedence_group", DECL_PRECEDENCEGROUP },
        { "infix_operator", DECL_OPERATOR }, { "prefix_operator", DECL_OPERATOR }, { "postfix_operator", DECL_OPERATOR },
    };
    for (size_t i = 0; i < sizeof(kinds) / sizeof(kinds[0]); i++)
        if (kinds[i].kind == kind && sv_eq_cstr(row, kinds[i].row)) return true;
    return false;
}

static const Spot *spot_at(const Loader *l, uint32_t offset) {
    size_t lo = 0, hi = l->spot_count;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (l->spots[mid].offset <= offset) lo = mid + 1;
        else hi = mid;
    }
    return lo ? &l->spots[lo - 1] : NULL;
}

static uint32_t read_number(StrView s) {
    uint32_t v = 0;
    for (uint32_t i = 0; i < s.len; i++) v = v * 10 + (uint32_t)(s.ptr[i] - '0');
    return v;
}

static const char *keep_text(Loader *l, StrView s) {
    return s.len ? arena_copy_bytes(&l->b->arena, s.ptr, s.len) : NULL;
}

static bool has_word(StrView list, const char *word) {
    uint32_t start = 0;
    for (uint32_t i = 0; i <= list.len; i++)
        if (i == list.len || list.ptr[i] == ',') {
            if (sv_eq_cstr(sv_make(list.ptr + start, i - start), word)) return true;
            start = i + 1;
        }
    return false;
}

/* "$s4Test1CCmD", the type of the type C, names C itself: "$s4Test1CC" */
static const char *mangled_nominal(Loader *l, StrView type) {
    if (type.len < 5 || memcmp(type.ptr + type.len - 2, "mD", 2) != 0) return NULL;
    char last = type.ptr[type.len - 3];
    if (last != 'C' && last != 'V' && last != 'O') return NULL;
    return arena_copy_bytes(&l->b->arena, type.ptr, type.len - 2);
}

static void set_facts(Loader *l, SdkBuildDecl *d, const StrView *row) {
    StrView usr = row[ROW_USR];
    d->usr = keep_text(l, usr);
    d->interface_type = keep_text(l, row[ROW_TYPE]);
    d->extended_usr = keep_text(l, row[ROW_EXTENDED]);
    d->conformances = keep_text(l, row[ROW_CONFORMANCES]);
    d->generics_text = keep_text(l, row[d->kind == DECL_PROTOCOL ? ROW_REQUIREMENTS : ROW_GENERICS]);
    if (sv_starts_with_cstr(usr, "s:") && d->kind != DECL_EXTENSION) {
        char *m = arena_copy_bytes(&l->b->arena, usr.ptr, usr.len);
        m[0] = '$';              /* "s:" is as long as "$s" */
        m[1] = 's';
        d->mangled = m;
    } else if (is_type_kind(d->kind)) {
        d->mangled = mangled_nominal(l, row[ROW_TYPE]);
    }
    if (d->kind == DECL_INIT && has_word(row[ROW_FLAGS], "convenience")) d->mods |= MOD_CONVENIENCE;
}

static bool join_row(Loader *l, const StrView *row, bool *joined, SdkDeclId base) {
    const Spot *s = spot_at(l, read_number(row[ROW_START]));
    const char *why = "no declaration here";
    for (uint32_t i = 0; s && i < s->count; i++) {
        SdkBuildDecl *d = &l->b->decls[s->first + i];
        if (!kind_matches(row[ROW_KIND], d->kind)) { why = "another kind of declaration here"; continue; }
        if (!sv_eq_cstr(row[ROW_NAME], d->full_name)) { why = "another name here"; continue; }
        if (joined[s->first + i - base]) { why = "second row for one declaration"; continue; }
        joined[s->first + i - base] = true;
        set_facts(l, d, row);
        return true;
    }
    char at[64];
    snprintf(at, sizeof(at), "at %u, after %u", read_number(row[ROW_START]), s ? s->offset : 0);
    Name name = {0};
    name_add(&name, row[ROW_NAME].ptr, row[ROW_NAME].len);
    name_add(&name, " ", 1);
    name_add(&name, at, strlen(at) + 1);
    sdk_build_report(l->b, l->module, "row", name.s, why);
    free(name.s);
    return false;
}

static AstDeclKind implicit_kind(StrView kind) {
    if (sv_eq_cstr(kind, "typealias")) return DECL_TYPEALIAS;
    if (sv_eq_cstr(kind, "constructor")) return DECL_INIT;
    if (sv_eq_cstr(kind, "destructor")) return DECL_DEINIT;
    if (sv_eq_cstr(kind, "func")) return DECL_FUNC;
    if (sv_eq_cstr(kind, "var")) return DECL_VAR;
    return DECL_ERROR;
}

/* The tree of a member that no text states, without its types: they may name type parameters of
 * another module, so build_generics.c adds them. */
static AstDecl *implicit_tree(Loader *l, AstDeclKind kind, StrView name, bool is_static) {
    Arena *a = &l->b->arena;
    AstDecl *d = ARENA_ALLOC(a, AstDecl);
    d->kind = kind;
    d->mods = MOD_PUBLIC | (is_static ? MOD_STATIC : 0);
    if (kind == DECL_TYPEALIAS) d->as.alias_decl.name.name = name;
    else if (kind == DECL_FUNC || kind == DECL_INIT || kind == DECL_DEINIT) d->as.func_decl.name.name = name;
    if (kind != DECL_VAR) return d;
    AstPattern *p = ARENA_ALLOC(a, AstPattern);
    p->kind = PAT_IDENT;
    p->as.ident.name = name;
    d->as.var_decl.bindings = ARENA_ALLOC(a, AstPatternBinding);
    d->as.var_decl.bindings[0].pattern = p;
    d->as.var_decl.binding_count = 1;
    return d;
}

static bool add_implicit(Loader *l, const StrView *row) {
    SdkBuild *b = l->b;
    StrView access = row[ROW_ACCESS];
    if (sv_eq_cstr(access, "internal") || sv_eq_cstr(access, "fileprivate") || sv_eq_cstr(access, "private")) return true;
    const Spot *s = spot_at(l, read_number(row[ROW_START]));
    AstDeclKind kind = implicit_kind(row[ROW_KIND]);
    const char *full = keep_text(l, row[ROW_NAME]);
    if (!s || kind == DECL_ERROR || !full) {
        sdk_build_report(b, l->module, "implicit", full ? full : "", s ? "unknown kind of declaration" : "outside of any type");
        return true;
    }
    const SdkBuildDecl *p = &b->decls[s->first];
    const Outer outer = { s->first, p->kind, p->introduced, p->deprecated, p->flags };
    StrView name = sv_make(full, (uint32_t)strcspn(full, "("));
    if (!name.len) name = sv_from_cstr(full);
    uint32_t at = p->src_start;
    SdkDeclId id = new_decl(l, implicit_tree(l, kind, name, has_word(row[ROW_FLAGS], "static")), 0, name, &outer);
    SdkBuildDecl *d = &b->decls[id];
    d->full_name = full;
    d->src_start = d->src_end = at;
    d->flags |= SDK_DECL_IMPLICIT;
    set_facts(l, d, row);
    d->implicit_params = kind == DECL_INIT || kind == DECL_FUNC ? keep_text(l, row[ROW_PARAMS]) : NULL;
    b->modules[l->module].implicit++;
    return true;
}

static bool check_header(SdkBuild *b, SdkTsv *t) {
    size_t n = sizeof(DECLS_HEADER) - 1;
    if (t->size <= n || memcmp(t->text, DECLS_HEADER, n) != 0 || t->text[n] != '\n')
        return sdk_build_fail(b, "%s: another header than expected", t->path);
    t->pos = n + 1;
    t->line = 1;
    return true;
}

static bool join_rows(Loader *l, SdkTsv *t, SdkDeclId base) {
    SdkBuild *b = l->b;
    SdkBuildModule *m = &b->modules[l->module];
    uint32_t count = b->decl_count - base;
    bool *joined = calloc((size_t)count + 1, 1);
    if (!joined) return sdk_build_fail(b, "out of memory");
    StrView row[ROW_FIELDS];
    int n;
    bool ok = check_header(b, t);
    while (ok && (n = sdk_tsv_row(t, &b->arena, row, ROW_FIELDS)) != 0) {
        if (n != ROW_FIELDS) ok = sdk_build_fail(b, "%s:%u: %d fields", t->path, t->line, n);
        else if (has_word(row[ROW_FLAGS], "implicit")) ok = add_implicit(l, row);
        else { m->rows++; m->joined += join_row(l, row, joined, base); }
    }
    for (uint32_t i = 0; ok && i < count; i++)
        if (!joined[i]) sdk_build_report(b, l->module, "declaration", b->decls[base + i].full_name, "no row");
    free(joined);
    return ok;
}

/* ---- One module ---- */

static void set_module(SdkBuild *b, SdkModuleId module, StrView flags) {
    SdkBuildModule *m = &b->modules[module];
    if (!m->interface_flags || !*m->interface_flags) m->interface_flags = arena_copy_bytes(&b->arena, flags.ptr, flags.len);
    if (has_flag(flags, "-enable-library-evolution", NULL)) m->info.flags |= SDK_MOD_RESILIENT;
    StrView mode = flag_value(flags, "-language-mode");
    if (!mode.len) mode = flag_value(flags, "-swift-version");
    if (mode.len) m->info.flags |= mode.ptr[0] >= '6' ? SDK_MOD_MODE_6 : SDK_MOD_MODE_5;
    if (mode.len && mode.ptr[0] < '6' && !has_flag(flags, "-enable-upcoming-feature", "ImplicitOpenExistentials") &&
        !has_flag(flags, "-enable-experimental-feature", "ImplicitOpenExistentials")) m->info.flags |= SDK_MOD_KEEPS_BOXES;
    StrView abi = flag_value(flags, "-module-abi-name");
    if (abi.len) m->info.abi_name = arena_copy_bytes(&b->arena, abi.ptr, abi.len);
}

static void set_imports(SdkBuild *b, SdkModuleId module, const SourceFile *source) {
    SdkBuildModule *m = &b->modules[module];
    for (uint32_t i = 0; i < source->decl_count; i++) {
        if (source->decls[i]->kind != DECL_IMPORT) continue;
        StrView path = source->decls[i]->as.import_decl.path;
        uint32_t n = 0;
        while (n < path.len && path.ptr[n] != '.' && path.ptr[n] != ':') n++;
        SdkModuleId id = sdk_build_find_module(b, sv_make(path.ptr, n));
        if (!id) {
            sdk_build_report(b, module, "import", arena_copy_bytes(&b->arena, path.ptr, path.len), "no such module");
            continue;
        }
        if (!in_list(m->imports, m->import_count, id)) sdk_build_push(&m->imports, &m->import_count, &m->import_cap, id);
        if (id != module && !in_list(m->swift_imports, m->swift_import_count, id))
            sdk_build_push(&m->swift_imports, &m->swift_import_count, &m->swift_import_cap, id);
    }
}

/* `import M` in the interface of M means its headers. Without them the stock compiler cannot import M. */
static bool lacks_its_headers(const SdkBuild *b, SdkModuleId module, const SourceFile *source) {
    const SdkModule *m = &b->modules[module].info;
    for (uint32_t i = 0; i < source->decl_count && !(m->flags & SDK_MOD_CLANG); i++)
        if (source->decls[i]->kind == DECL_IMPORT && sv_eq_cstr(source->decls[i]->as.import_decl.path, m->name)) return true;
    return false;
}

/* Declarations as the text states them; nothing else is known about them. */
static bool without_facts(SdkBuild *b, SdkModuleId module, SdkDeclId base, const char *path) {
    if (!b->allow_missing) return sdk_build_fail(b, "%s: cannot be read", path);
    for (SdkDeclId i = base; i < b->decl_count; i++) b->decls[i].flags |= SDK_DECL_GENERICS_UNKNOWN;
    sdk_build_report(b, module, "no facts", path, "no such file: only what the text of the interface says is known");
    return true;
}

bool sdk_load_swift(SdkBuild *b, SdkModuleId module) {
    Source *s;
    b->error[0] = 0;
    if (!open_source(b, module, &s))
        return b->error[0] ? false : sdk_build_fail(b, "%s: has no Swift interface", b->modules[module].info.name);
    const char *name = b->modules[module].info.name;
    b->modules[module].text = s->text;
    Loader l = { .b = b, .module = module, .text = s->text, .flags = header_line(s->text, "// swift-module-flags:") };
    set_module(b, module, l.flags);
    ParseResult r;
    const SourceFile *f = parse_source_file_with(&b->arena, s->text.ptr, s->text.len, operators_for(b, module), &r);
    b->error[0] = 0;
    if (!r.ok) return sdk_build_fail(b, "%s:%u:%u: %s, at '%.*s' (%u errors)", name, r.first_error.loc.line, r.first_error.loc.col,
                                     r.first_error.msg, (int)r.first_error.tok_text.len, r.first_error.tok_text.ptr, r.error_count);
    if (lacks_its_headers(b, module, f)) {
        sdk_build_report(b, module, "not importable", name, "its interface imports its headers, and the SDK has none");
        b->modules[module].info.flags &= ~(uint32_t)SDK_MOD_SWIFT;
        return true;
    }
    set_imports(b, module, f);
    size_t n = strlen(b->dir) + strlen(name) + sizeof("/.decls.tsv");
    char *path = arena_alloc(&b->arena, n, 1);
    snprintf(path, n, "%s/%s.decls.tsv", b->dir, name);
    SdkTsv t;
    SdkDeclId base = b->decl_count;
    bool ok = add_source(&l, f);
    if (ok && !sdk_tsv_open(&t, path)) ok = without_facts(b, module, base, path);
    else if (ok) { ok = join_rows(&l, &t, base); sdk_tsv_close(&t); }
    free(l.spots);
    return ok;
}
