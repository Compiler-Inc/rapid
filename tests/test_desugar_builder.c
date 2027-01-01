/* Result builders: every case is compiled and run by the reference compiler before and after the pass, and both must
 * print the same.
 *
 * The pass declares variables without a type (`let $b`, assigned in each branch) and arrays of `[_]`, which source
 * cannot spell; see the top of desugar_builder.c. For these programs only, `spell_types` below gives such a variable a
 * type by inference from closures that never run: each branch is copied into one, which gives the type of the value of
 * that branch, and a conditional expression over all assignments gives their common type, as the reference compiler
 * does it. The statements that do run are those of the pass. */

#include "desugar_harness.h"

/* ---- Variables without a type, spelled in source ---- */

static const char k_helpers[] =
    "func ds_type<T>(_ body: () async throws -> T) -> T? { nil }\n"
    "func ds_elements<T>(_ body: () async throws -> T) -> [T] { [] }\n"
    "struct DsSlot<T> { var kept: T?; var value: T { get { return kept! } set { kept = newValue } } }\n"
    "func ds_join<T>(_ value: @autoclosure () -> T) -> DsSlot<T> { DsSlot(kept: nil) }\n"
    "func ds_variable<T>(_ body: () async throws -> T) -> DsSlot<T> { DsSlot(kept: nil) }\n"
    "func ds_no() -> Bool { false }\n";

typedef struct Speller {
    DsCtx *c;
    bool used;
} Speller;

static AstPatternBinding *only_binding(const AstStmt *s) {
    if (s->kind != STMT_DECL || (s->as.decl->kind != DECL_LET && s->as.decl->kind != DECL_VAR)) return NULL;
    AstPatternBinding *b = s->as.decl->as.var_decl.bindings;
    bool ours = b->pattern->kind == PAT_IDENT && sv_starts_with_cstr(b->pattern->as.ident.name, "$__builder");
    return ours ? b : NULL;
}

static bool is_untyped(const AstStmt *s) {
    const AstPatternBinding *b = only_binding(s);
    return b && !b->type && !b->init;
}

static bool is_open_array(const AstStmt *s) {
    const AstPatternBinding *b = only_binding(s);
    return b && b->type && b->type->kind == TYPE_ARRAY && b->init;
}

/* Replaces the statements that give `name` a value: `name = value`, `name.append(value)`. */
typedef struct Setter {
    DsCtx *c;
    StrView name;
    bool result;            /* return what is assigned, not what the branch computed */
    bool dead;              /* put fatalError() there */
    AstExpr *assigned;      /* a copy of the first value */
} Setter;

static AstExpr *value_for(const AstStmt *s, StrView name) {
    if (s->kind != STMT_EXPR) return NULL;
    const AstExpr *e = s->as.expr;
    if (e->kind == EXPR_ASSIGN) {
        const AstExpr *to = e->as.op_expr.lhs;
        return to->kind == EXPR_IDENT && sv_eq(to->as.ident.name, name) ? e->as.op_expr.rhs : NULL;
    }
    if (e->kind != EXPR_CALL || e->as.call.callee->kind != EXPR_MEMBER) return NULL;
    const AstExpr *base = e->as.call.callee->as.member.base;
    return base && base->kind == EXPR_IDENT && sv_eq(base->as.ident.name, name) ? e->as.call.args[0].value : NULL;
}

/* The variable that holds what a branch computed: the innermost argument. NULL in the `else` that the pass adds. */
static AstExpr **payload_of(AstExpr **slot) {
    while ((*slot)->kind == EXPR_CALL && (*slot)->as.call.arg_count == 1) slot = &(*slot)->as.call.args[0].value;
    return (*slot)->kind == EXPR_IDENT ? slot : NULL;
}

static AstStmt *fatal(DsCtx *c, SrcLoc loc) {
    return ds_expr_stmt(c, ds_call(c, ds_ident(c, sv_from_cstr("fatalError"), loc), NULL, NULL, 0, loc));
}

static DsWalk replace_setter(void *ctx, AstStmt **slot, const DsScope *scope) {
    (void)scope;
    Setter *r = (Setter *)ctx;
    AstExpr *value = value_for(*slot, r->name);
    if (!value) return DS_GO;
    if (!r->assigned) r->assigned = ds_clone_expr(r->c, value);
    AstExpr **payload = r->result ? &value : payload_of(&value);
    *slot = r->dead || !payload ? fatal(r->c, (*slot)->loc) : ds_return(r->c, *payload, (*slot)->loc);
    return DS_SKIP;
}

static DsWalk no_closures(void *ctx, AstExpr **slot, const DsScope *scope) {
    (void)ctx, (void)slot, (void)scope;
    return DS_SKIP;
}

static void replace_in(Setter *r, AstStmt **items, uint32_t count) {
    DsVisitor v = { .ctx = r, .stmt = replace_setter, .expr = no_closures };
    for (uint32_t i = 0; i < count; i++) ds_walk_stmt(&v, &items[i], NULL);
}

/* The list of statements of branch `i` of an `if` or `switch`; false if there are no more. */
static bool branch_of(AstStmt *s, uint32_t i, AstStmt ***items, uint32_t *count) {
    if (s->kind == STMT_LABELED) s = s->as.labeled.stmt;
    if (s->kind == STMT_SWITCH) {
        if (i >= s->as.switch_stmt.case_count) return false;
        *items = s->as.switch_stmt.cases[i].stmts;
        *count = s->as.switch_stmt.cases[i].stmt_count;
        return true;
    }
    if (s->kind != STMT_IF) return false;
    for (; i > 0 && s->as.if_stmt.else_if; i--) s = s->as.if_stmt.else_if;
    if (i > 1) return false;
    *items = i == 0 ? s->as.if_stmt.then_body : s->as.if_stmt.else_body;
    *count = i == 0 ? s->as.if_stmt.then_count : s->as.if_stmt.else_count;
    return true;
}

static AstExpr *never_run(DsCtx *c, const char *helper, AstStmt *body, SrcLoc loc) {
    AstStmt **items = ARENA_ALLOC_N(c->arena, AstStmt *, 2);
    items[0] = body;
    items[1] = fatal(c, loc);
    return ds_call1(c, ds_ident(c, sv_from_cstr(helper), loc), NULL, ds_closure(c, items, 2, loc), loc);
}

static AstExpr *unwrapped(DsCtx *c, StrView name, SrcLoc loc) {
    AstExpr *e = ds_expr(c, EXPR_FORCE_UNWRAP, loc);
    e->as.unary.inner = ds_ident(c, name, loc);
    return e;
}

static AstStmt *new_var(DsCtx *c, bool is_var, StrView name, AstExpr *init) {
    return ds_decl_stmt(c, ds_var(c, is_var, name, NULL, init, init->loc));
}

/* An empty DsSlot for the common type of all assignments to `name` in `control`. */
static AstExpr *joined_type(DsCtx *c, StrView name, AstStmt *control, DsVec *out) {
    AstStmt **items = NULL;
    uint32_t count = 0;
    SrcLoc loc = control->loc;
    if (!branch_of(control, 0, &items, &count)) { /* `do`: one assignment */
        AstStmt *copy = ds_clone_stmt(c, control);
        Setter all = { .c = c, .name = name, .result = true };
        replace_in(&all, &copy, 1);
        return never_run(c, "ds_variable", copy, loc);
    }
    DsVec values = { 0 };
    for (uint32_t i = 0; branch_of(control, i, &items, &count); i++) {
        AstStmt *copy = ds_clone_stmt(c, control);
        Setter mine = { .c = c, .name = name }, others = { .c = c, .name = name, .dead = true };
        (void)branch_of(copy, i, &items, &count);
        replace_in(&mine, items, count);
        replace_in(&others, &copy, 1);
        AstExpr **payload = mine.assigned ? payload_of(&mine.assigned) : NULL;
        if (payload) {
            StrView type = ds_fresh(c, "type");
            ds_push(c, out, new_var(c, false, type, never_run(c, "ds_type", copy, loc)));
            *payload = unwrapped(c, type, loc);
        }
        if (mine.assigned) ds_push(c, &values, mine.assigned);
    }
    AstExpr *all = (AstExpr *)values.items[values.count - 1];
    for (uint32_t i = values.count - 1; i-- > 0;) {
        AstExpr *t = ds_expr(c, EXPR_TERNARY, loc);
        t->as.ternary.cond = ds_call(c, ds_ident(c, sv_from_cstr("ds_no"), loc), NULL, NULL, 0, loc);
        t->as.ternary.then_expr = (AstExpr *)values.items[i];
        t->as.ternary.else_expr = all;
        all = t;
    }
    return ds_call1(c, ds_ident(c, sv_from_cstr("ds_join"), loc), NULL, all, loc);
}

static DsWalk use_value(void *ctx, AstExpr **slot, const DsScope *scope) {
    (void)scope;
    Setter *r = (Setter *)ctx;
    if ((*slot)->kind != EXPR_IDENT || !sv_eq((*slot)->as.ident.name, r->name)) return DS_GO;
    *slot = ds_member(r->c, *slot, "value", (*slot)->loc);
    return DS_SKIP;
}

/* One list of statements. The walk gets to the lists inside of it, copies included, afterwards. */
static void spell_list(Speller *sp, AstStmt ***items, uint32_t *count) {
    DsVec out = { 0 };
    bool changed = false;
    for (uint32_t i = 0; i < *count; i++) {
        AstStmt *s = (*items)[i];
        bool untyped = is_untyped(s);
        if (i + 1 == *count || (!untyped && !is_open_array(s))) {
            ds_push(sp->c, &out, s);
            continue;
        }
        changed = true;
        StrView name = only_binding(s)->pattern->as.ident.name;
        AstStmt *next = (*items)[i + 1];
        if (!untyped) {
            AstStmt *copy = ds_clone_stmt(sp->c, next);
            Setter all = { .c = sp->c, .name = name, .result = true };
            replace_in(&all, &copy, 1);
            ds_push(sp->c, &out, new_var(sp->c, true, name, never_run(sp->c, "ds_elements", copy, s->loc)));
            continue;
        }
        AstExpr *type = joined_type(sp->c, name, next, &out);
        ds_push(sp->c, &out, new_var(sp->c, true, name, type));
        Setter uses = { .c = sp->c, .name = name };
        DsVisitor v = { .ctx = &uses, .expr = use_value };
        for (uint32_t k = i + 1; k < *count; k++) ds_walk_stmt(&v, &(*items)[k], NULL);
        ds_push(sp->c, &out, (*items)[i + 1]);
        i++;
    }
    if (!changed) return;
    sp->used = true;
    *items = (AstStmt **)out.items;
    *count = out.count;
}

static void spell_accessors(Speller *sp, AstAccessor *accessors, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) spell_list(sp, &accessors[i].body, &accessors[i].body_count);
}

static DsWalk spell_decl(void *ctx, AstDecl **slot, const DsScope *scope) {
    (void)scope;
    Speller *sp = (Speller *)ctx;
    AstDecl *d = *slot;
    if (d->kind == DECL_FUNC || d->kind == DECL_INIT || d->kind == DECL_SUBSCRIPT || d->kind == DECL_DEINIT) {
        spell_list(sp, &d->as.func_decl.body, &d->as.func_decl.body_count);
        spell_accessors(sp, d->as.func_decl.accessors, d->as.func_decl.accessor_count);
    } else if (d->kind == DECL_VAR) {
        AstPatternBinding *b = d->as.var_decl.bindings;
        for (uint32_t i = 0; i < d->as.var_decl.binding_count; i++) {
            spell_accessors(sp, b[i].accessors, b[i].accessor_count);
        }
    }
    return DS_GO;
}

static DsWalk spell_closure(void *ctx, AstExpr **slot, const DsScope *scope) {
    (void)scope;
    if ((*slot)->kind == EXPR_CLOSURE) {
        spell_list((Speller *)ctx, &(*slot)->as.closure.body, &(*slot)->as.closure.body_count);
    }
    return DS_GO;
}

static DsWalk spell_stmt(void *ctx, AstStmt **slot, const DsScope *scope) {
    (void)scope;
    Speller *sp = (Speller *)ctx;
    AstStmt *s = *slot;
    if (s->kind == STMT_IF) {
        spell_list(sp, &s->as.if_stmt.then_body, &s->as.if_stmt.then_count);
        spell_list(sp, &s->as.if_stmt.else_body, &s->as.if_stmt.else_count);
    } else if (s->kind == STMT_SWITCH) {
        for (uint32_t i = 0; i < s->as.switch_stmt.case_count; i++) {
            spell_list(sp, &s->as.switch_stmt.cases[i].stmts, &s->as.switch_stmt.cases[i].stmt_count);
        }
    } else if (s->kind == STMT_DO) {
        spell_list(sp, &s->as.do_stmt.body, &s->as.do_stmt.body_count);
    } else if (s->kind == STMT_FOR_IN) {
        spell_list(sp, &s->as.for_in.body, &s->as.for_in.body_count);
    } else if (s->kind == STMT_IF_CONFIG) {
        for (uint32_t i = 0; i < s->as.if_config.clause_count; i++) {
            spell_list(sp, &s->as.if_config.clauses[i].stmts, &s->as.if_config.clauses[i].stmt_count);
        }
    }
    return DS_GO;
}

static void add_helpers(DsCtx *c, SourceFile *sf) {
    ParseResult pr;
    SourceFile *more = parse_source_file(c->arena, k_helpers, (uint32_t)strlen(k_helpers), &pr);
    DsVec all = { 0 };
    for (uint32_t i = 0; i < sf->decl_count; i++) ds_push(c, &all, sf->decls[i]);
    for (uint32_t i = 0; i < more->decl_count; i++) ds_push(c, &all, more->decls[i]);
    sf->decls = (AstDecl **)all.items;
    sf->decl_count = all.count;
}

/* What the pass itself made, for the checks of single cases. */
static char *g_tree;

/* ds_apply_builder for each function with a builder, twice from the same statements: the results must be equal, and the
 * statements as they were. Prints what is wrong and refuses. */
typedef struct Repeat {
    DsCtx *c;
    uint32_t done;
    bool ok;
} Repeat;

static const char *dump_body(DsCtx *c, const AstDecl *d, AstStmt **body, uint32_t count) {
    AstDecl with = *d;
    with.as.func_decl.body = body;
    with.as.func_decl.body_count = count;
    const char *why = NULL, *text = ds_print_decl(c->arena, &with, &(DsPrintOptions){ .keep_dollar = true }, &why);
    return text ? text : "";
}

static DsWalk apply_twice(void *ctx, AstDecl **slot, const DsScope *scope) {
    (void)scope;
    Repeat *r = (Repeat *)ctx;
    DsCtx *c = r->c;
    AstDecl *d = *slot;
    const DsBuilder *b = NULL;
    for (uint32_t i = 0; i < d->attrs.count && !b; i++) b = c->facts->builder(c->facts->ctx, &d->attrs.items[i]);
    if (d->kind != DECL_FUNC || !d->as.func_decl.has_body || !b) return DS_GO;
    const char *before = dump_body(c, d, d->as.func_decl.body, d->as.func_decl.body_count), *made[2];
    DsCtx saved = *c;
    for (int i = 0; i < 2; i++) {
        AstStmt **body = d->as.func_decl.body;
        uint32_t count = d->as.func_decl.body_count;
        bool ok = ds_apply_builder(c, b, &body, &count, d->loc);
        made[i] = ok ? dump_body(c, d, body, count) : "refused";
        *c = saved;
    }
    r->done++;
    if (*before && *made[0] && strcmp(made[0], made[1]) == 0 &&
        strcmp(before, dump_body(c, d, d->as.func_decl.body, d->as.func_decl.body_count)) == 0) return DS_GO;
    r->ok = ds_refuse(c, "test", d->loc, "applying the builder again differs, or changed the statements");
    return DS_GO;
}

static bool builders_then_types(DsCtx *c, SourceFile *sf) {
    Repeat r = { .c = c, .ok = true };
    ds_walk_file(&(DsVisitor){ .ctx = &r, .decl = apply_twice }, sf);
    const char *log = getenv("DS_REPEAT_LOG"); /* one line per case, to see that the check has run */
    FILE *f = log ? fopen(log, "a") : NULL;
    if (f) fprintf(f, "%u\n", r.done), fclose(f);
    bool ok = ds_result_builders(c, sf) && r.ok;
    DsPrintOptions keep = { .keep_dollar = true };
    const char *why = NULL;
    if (!g_tree) g_tree = ds_print_file(c->arena, sf, &keep, &why);
    Speller sp = { .c = c };
    DsVisitor v = { .ctx = &sp, .decl = spell_decl, .stmt = spell_stmt, .expr = spell_closure };
    ds_walk_file(&v, sf);
    if (sp.used) add_helpers(c, sf);
    return ok;
}

/* The exact form that desugar_builder.c promises to later stages. */
static bool check_shape(DsCtx *c, SourceFile *sf, const char *text, const char **why) {
    (void)c, (void)sf, (void)text;
    static const char *const want[] = {
        "let $__builder1\n", "$__builder1 = B.buildEither(first: $__builder4)", "var $__builder8: [_] = []",
        "$__builder8.append(B.buildBlock($__builder9))", "= B.buildArray($__builder8)",
        "= B.buildOptional(Swift.Optional.some(", "= B.buildOptional(nil)", "return B.buildFinalResult(B.buildBlock(",
    };
    for (uint32_t i = 0; i < DS_COUNT(want); i++) {
        if (g_tree && strstr(g_tree, want[i])) continue;
        printf("  the tree lacks: %s\n", want[i]);
        ds_print_lines(g_tree ? g_tree : "(nothing)", 200);
        *why = "another shape than the one that is documented";
        return false;
    }
    return true;
}


/* ---- Builders that several cases use ---- */

#define LIST \
    "@resultBuilder enum B {\n" \
    "  static func buildExpression(_ x: Int) -> [String] { print(\"expr\", x); return [\"\\(x)\"] }\n" \
    "  static func buildExpression(_ x: String) -> [String] { print(\"expr\", x); return [x] }\n" \
    "  static func buildExpression(_ x: [String]) -> [String] { print(\"list\", x.count); return x }\n" \
    "  static func buildExpression(_ x: ()) -> [String] { print(\"void\"); return [] }\n" \
    "  static func buildBlock(_ x: [String]...) -> [String] { print(\"block\", x.count); return x.flatMap { $0 } }\n" \
    "  static func buildOptional(_ x: [String]?) -> [String] { print(\"optional\", x != nil); return x ?? [\"none\"] }\n" \
    "  static func buildEither(first x: [String]) -> [String] { print(\"first\"); return [\"<\"] + x }\n" \
    "  static func buildEither(second x: [String]) -> [String] { print(\"second\"); return [\">\"] + x }\n" \
    "  static func buildArray(_ x: [[String]]) -> [String] { print(\"array\", x.count); return x.flatMap { $0 + [\";\"] } }\n" \
    "  static func buildLimitedAvailability(_ x: [String]) -> [String] { print(\"limited\"); return x + [\"new\"] }\n" \
    "  static func buildFinalResult(_ x: [String]) -> [String] { print(\"final\"); return x + [\"end\"] }\n" \
    "}\n" \
    "func b(@B _ body: () throws -> [String]) rethrows -> [String] { try body() }\n" \
    "struct Oops: Error { var n = 0 }\n" \
    "@discardableResult func say(_ n: Int) -> Int { print(\"say\", n); return n }\n"

#define TREE \
    "enum Either<A, B> { case a(A), b(B) }\n" \
    "struct Many<V> { var v: V }\n" \
    "@resultBuilder enum T {\n" \
    "  static func buildBlock() -> Many<()> { Many(v: ()) }\n" \
    "  static func buildBlock<A>(_ a: A) -> A { a }\n" \
    "  static func buildBlock<A, B, each C>(_ a: A, _ b: B, _ c: repeat each C) -> Many<(A, B, repeat each C)> { Many(v: (a, b, repeat each c)) }\n" \
    "  static func buildOptional<A>(_ x: A?) -> A? { x }\n" \
    "  static func buildEither<A, B>(first x: A) -> Either<A, B> { .a(x) }\n" \
    "  static func buildEither<A, B>(second x: B) -> Either<A, B> { .b(x) }\n" \
    "  static func buildArray<A>(_ x: [A]) -> [A] { x }\n" \
    "}\n" \
    "func show<X>(_ x: X) { print(X.self, x) }\n"

#define SUM \
    "@resultBuilder enum N { static func buildBlock(_ x: Int...) -> Int { x.reduce(0, +) } }\n"

#define PART \
    "@resultBuilder enum P {\n" \
    "  static func buildPartialBlock<A>(first x: A) -> A { print(\"first\", x); return x }\n" \
    "  static func buildPartialBlock<A, B>(accumulated x: A, next y: B) -> (A, B) { print(\"next\", y); return (x, y) }\n" \
    "}\n"

/* ---- Cases ---- */

static const DsCase k_cases[] = {
    { .name = "shape", .src =
          LIST
          "@B func f(_ n: Int) -> [String] {\n"
          "  say(n)\n"
          "  if n > 1 { \"a\"; \"b\" } else { \"c\" }\n"
          "  for i in 0..<n { i }\n"
          "  if n == 1 { \"one\" }\n"
          "}\n"
          "print(f(0), f(1), f(2))\n",
      .check = check_shape },
    { .name = "all kinds together", .src =
          LIST
          "nonisolated(unsafe) var g = 0\n"
          "@B func f(_ n: Int, _ o: Int?) -> [String] {\n"
          "  say(1)\n"
          "  let q = say(5)\n"
          "  g = q\n"
          "  g += 1\n"
          "  if n == 0 { \"a\" } else if n == 1 { 2; 3 } else { \"c\" }\n"
          "  if let o { o }\n"
          "  switch n { case 0, 1: \"s\"; case let k where k > 5: k; default: \"d\" }\n"
          "  for i in 0..<n where i != 1 { i }\n"
          "  do { let z = say(2); z }\n"
          "  if #available(macOS 13, *) { 7 } else { \"old\" }\n"
          "}\n"
          "for n in [0, 1, 2, 7] { print(f(n, n == 1 ? nil : n), g) }\n",
      .mode = 56, .opt = true, .has = { "B.buildExpression", "B.buildFinalResult" }, .hasnt = { "#if" } },
    { .name = "components are typed on their own", .src =
          TREE
          "@T func f() -> Many<(Int, Double, String, [Int], (Int, Int))> { 1; 2.5; \"x\"; [1, 2]; (3, 4) }\n"
          "show(f())\n",
      .mode = 56 },
    { .name = "literal does not take the parameter type", .src =
          TREE
          "@T func f(_ n: Int8) -> some Any { 1; n; n + 1; nil as Int?; -3; 1 as Float }\n"
          "show(f(3))\n" },
    { .name = "no buildExpression", .src =
          SUM
          "@N func f(_ n: Int) -> Int { n; n * 2; 3 }\n"
          "print(f(4))\n",
      .has = { "N.buildBlock" } },
    { .name = "empty bodies", .src =
          TREE
          SUM
          "@T func f() -> Many<()> { }\n"
          "@N func g() -> Int { }\n"
          "func c(@N _ x: () -> Int) -> Int { x() }\n"
          "struct S { @N var v: Int { } ; @N subscript(i: Int) -> Int { } }\n"
          "show(f()); print(g(), c { }, S().v, S()[1])\n" },
    { .name = "void expressions and assignments", .src =
          "@resultBuilder enum V {\n"
          "  static func buildExpression<A>(_ x: A) -> String { \"\\(A.self)\" }\n"
          "  static func buildBlock(_ x: String...) -> [String] { x }\n"
          "}\n"
          "nonisolated(unsafe) var g = 1\n"
          "@V func f(_ o: Int!) -> [String] { o; g = 2; _ = g; g += 1; (g = g * 2); Int.self; nil as Int?; { 1 }; () }\n"
          "print(f(2), g)\n",
      .mode = 56 },
    { .name = "void components without buildExpression", .src =
          "func name<A>(_ x: A) -> String { \"\\(A.self)\" }\n"
          "@resultBuilder enum V { static func buildBlock<each A>(_ x: repeat each A) -> [String] { var r: [String] = []; repeat r.append(name(each x)); return r } }\n"
          "nonisolated(unsafe) var g = 1\n"
          "@V func f() -> [String] { g = 4; print(\"hi\"); g }\n"
          "print(f(), g)\n" },
    { .name = "if else types", .src =
          TREE
          "@T func f(_ n: Int) -> some Any { if n == 0 { 1 } else { \"two\"; 2.0 } }\n"
          "show(f(0)); show(f(1))\n",
      .mode = 56, .opt = true },
    { .name = "if chains give a balanced tree", .src =
          TREE
          "@T func f3(_ n: Int) -> some Any { if n == 0 { 0 } else if n == 1 { \"1\" } else { 2.0 } }\n"
          "@T func f4(_ n: Int) -> some Any { if n == 0 { 0 } else if n == 1 { \"1\" } else if n == 2 { 2.0 } else { [3] } }\n"
          "@T func f5(_ n: Int) -> some Any { if n == 0 { 0 } else if n == 1 { \"1\" } else if n == 2 { 2.0 } else if n == 3 { [3] } else { [\"4\"] } }\n"
          "@T func f6(_ n: Int) -> some Any { if n == 0 { 0 } else if n == 1 { \"1\" } else if n == 2 { 2.0 } else if n == 3 { [3] } else if n == 4 { [\"4\"] } else { [5.0] } }\n"
          "for i in 0..<3 { show(f3(i)) }\n"
          "for i in 0..<4 { show(f4(i)) }\n"
          "for i in 0..<5 { show(f5(i)) }\n"
          "for i in 0..<6 { show(f6(i)) }\n" },
    { .name = "order of injections for many branches", .src =
          "@resultBuilder enum R {\n"
          "  static func buildBlock(_ x: Int) -> String { \"\\(x)\" }\n"
          "  static func buildBlock(_ x: String) -> String { x }\n"
          "  static func buildEither(first x: String) -> String { \"F\" + x }\n"
          "  static func buildEither(second x: String) -> String { \"S\" + x }\n"
          "  static func buildOptional(_ x: String?) -> String { \"O\" + (x ?? \"-\") }\n"
          "}\n"
          "@R func f13(_ n: Int) -> String { switch n { case 0: 0; case 1: 1; case 2: 2; case 3: 3; case 4: 4; case 5: 5; case 6: 6; case 7: 7; case 8: 8; case 9: 9; case 10: 10; case 11: 11; default: 12 } }\n"
          "@R func f7(_ n: Int) -> String { switch n { case 0: 0; case 1: 1; case 2: 2; case 3: 3; case 4: 4; case 5: 5; default: 6 } }\n"
          "@R func f9(_ n: Int) -> String { switch n { case 0: 0; case 1: 1; case 2: 2; case 3: 3; case 4: 4; case 5: 5; case 6: 6; case 7: 7; default: 8 } }\n"
          "@R func o3(_ n: Int) -> String { if n == 0 { 0 } else if n == 1 { 1 } else if n == 2 { 2 } }\n"
          "@R func o1(_ n: Int) -> String { if n == 0 { 0 } }\n"
          "print((0..<13).map { f13($0) }, (0..<7).map { f7($0) }, (0..<9).map { f9($0) }, (0..<4).map { o3($0) }, (0..<2).map { o1($0) })\n",
      .mode = 56 },
    { .name = "optional without else", .src =
          TREE
          "@T func f(_ n: Int) -> some Any { if n == 0 { 1; \"x\" }; if n > 0 { 1 } else if n > 1 { \"s\" } }\n"
          "show(f(0)); show(f(1)); show(f(-1))\n",
      .mode = 56 },
    { .name = "empty else is an else", .src =
          LIST
          "@B func f(_ n: Int) -> [String] { if n == 0 { \"a\" } else { }; if n == 1 { } else if n == 0 { \"b\" } else { } }\n"
          "print(f(0), f(1), f(2))\n" },
    { .name = "empty then branches", .src =
          LIST
          "@B func f(_ n: Int) -> [String] { if n == 0 { }; if n == 1 { } else { \"b\" }; for _ in 0..<n { }; do { } }\n"
          "print(f(0), f(1))\n" },
    { .name = "buildIf is the older name", .src =
          "@resultBuilder enum R { static func buildBlock<A>(_ x: A) -> A { x }; static func buildIf<A>(_ x: A?) -> A? { print(\"if\"); return x } }\n"
          "@resultBuilder enum Q { static func buildBlock<A>(_ x: A) -> A { x }; static func buildIf<A>(_ x: A?) -> A? { print(\"if\"); return x }\n"
          "  static func buildOptional<A>(_ x: A?) -> [A] { print(\"optional\"); return x.map { [$0] } ?? [] } }\n"
          "@R func f(_ n: Int) -> Any { if n == 1 { 1 } }\n"
          "@Q func g(_ n: Int) -> Any { if n == 1 { 1 } }\n"
          "print(f(1), f(0), g(1), g(0))\n" },
    { .name = "conditions with bindings", .src =
          LIST
          "enum E { case a(Int, String), b, c([Int]) }\n"
          "@B func f(_ e: E, _ s: String?) -> [String] {\n"
          "  if case .a(let n, let t) = e, n > 0 { n; t } else if case .c(let l) = e, let x = l.first { x } else if let s, !s.isEmpty { s } else { \"none\" }\n"
          "  if let s = s, let n = Int(s) { n; s }\n"
          "  if case .b = e { \"b\" }\n"
          "}\n"
          "print(f(.a(1, \"t\"), nil), f(.a(0, \"t\"), \"4\"), f(.b, \"\"), f(.c([]), \"q\"), f(.c([3]), nil))\n",
      .mode = 56 },
    { .name = "shadowed names", .src =
          LIST
          "@B func f(_ s: String?, n: Int) -> [String] {\n"
          "  if let s { let n = s + \"!\"; n; if let n = Int(s) { n } }\n"
          "  n\n"
          "  for n in 0..<n { let n = n * 10; n }\n"
          "}\n"
          "print(f(\"5\", n: 2), f(nil, n: 1))\n" },
    { .name = "availability", .src =
          LIST
          "@B func f(_ n: Int) -> [String] {\n"
          "  if #available(macOS 12, *) { 1 } else if n == 1 { 2 } else { 3 }\n"
          "  if #unavailable(macOS 12) { 4 } else if n == 1 { 5 } else { 6 }\n"
          "  if #unavailable(macOS 12) { 7 } else { 8 }\n"
          "  if n == 1, #available(macOS 12, *), #available(macOS 13, *) { 9 } else { 10 }\n"
          "  if n == 2 { 11 } else if #available(macOS 12, *) { 12 }\n"
          "  if #available(macOS 12, *) { 13 }\n"
          "}\n"
          "print(f(1), f(2))\n",
      .mode = 56 },
    { .name = "availability erases a type", .src =
          "enum Either<A, B> { case a(A), b(B) }\n"
          "@resultBuilder enum R {\n"
          "  static func buildBlock<A>(_ a: A) -> A { a }\n"
          "  static func buildEither<A, B>(first x: A) -> Either<A, B> { .a(x) }\n"
          "  static func buildEither<A, B>(second x: B) -> Either<A, B> { .b(x) }\n"
          "  static func buildOptional<A>(_ x: A?) -> A? { x }\n"
          "  static func buildLimitedAvailability<A>(_ x: A) -> Any { print(\"erase\", A.self); return x }\n"
          "}\n"
          "@available(macOS 13, *) struct New { var n = 1 }\n"
          "@R func f() -> some Any { if #available(macOS 13, *) { New() } }\n"
          "@R func g() -> some Any { if #available(macOS 13, *) { New() } else { \"old\" } }\n"
          "print(type(of: f()), f(), type(of: g()), g())\n" },
    { .name = "availability without buildLimitedAvailability", .src =
          TREE
          "@T func f() -> some Any { if #available(macOS 13, *) { 1 } else { \"s\" } }\n"
          "show(f())\n" },
    { .name = "switch patterns", .src =
          LIST
          "enum E { case a(Int), b(Int), c(x: String, y: Bool), d }\n"
          "@B func f(_ e: E) -> [String] {\n"
          "  switch e {\n"
          "  case .a(let n) where n > 10, .b(let n) where n < 0: \"big\"; n\n"
          "  case .a(let n), .b(let n): n\n"
          "  case let .c(x, true): x\n"
          "  case .c(x: \"q\", _): \"q!\"\n"
          "  case .c: \"other\"\n"
          "  case .d: \"d\"; \"dd\"\n"
          "  }\n"
          "}\n"
          "for e in [E.a(11), .a(1), .b(-1), .b(3), .c(x: \"x\", y: true), .c(x: \"q\", y: false), .c(x: \"z\", y: false), .d] { print(f(e)) }\n",
      .mode = 56 },
    { .name = "switch over tuples and ranges", .src =
          LIST
          "@B func f(_ p: (Int, String?)) -> [String] {\n"
          "  switch p {\n"
          "  case (0, nil): \"zero\"\n"
          "  case (1...9, let s?): s\n"
          "  case (let n, _) where n.isMultiple(of: 7): n\n"
          "  case (_, .some(\"x\")): \"x\"\n"
          "  case is (Int, String?): \"rest\"\n"
          "  default: \"never\"\n"
          "  }\n"
          "}\n"
          "for p in [(0, nil), (4, \"four\"), (14, nil), (20, \"x\"), (20, nil)] as [(Int, String?)] { print(f(p)) }\n" },
    { .name = "switch types", .src =
          TREE
          "@T func f(_ n: Int) -> some Any { switch n { case 0: 1; case 1: \"s\"; 2; default: if n == 2 { 1.5 } } }\n"
          "for n in 0..<4 { show(f(n)) }\n" },
    { .name = "switch with one case", .src =
          SUM
          "@N func f(_ n: Int) -> Int { switch n { default: n; 1 } }\n"
          "enum U { case only(Int) }\n"
          "@N func g(_ u: U) -> Int { switch u { case .only(let n): n } }\n"
          "print(f(3), g(.only(9)))\n" },
    { .name = "unknown default", .src =
          LIST
          "@B func f(_ r: FloatingPointRoundingRule) -> [String] { switch r { case .up: \"up\"; case .down, .towardZero: \"down\"; case .awayFromZero, .toNearestOrEven, .toNearestOrAwayFromZero: \"other\"; @unknown default: \"?\" } }\n"
          "print(f(.up), f(.down), f(.awayFromZero))\n",
      .has = { "@unknown default" } },
    { .name = "with an import", .src =
          SUM
          "import Foundation\n"
          "struct S { @N var v: Int { 1; 2 } }\n"
          "func run(@N _ x: () -> Int) -> Int { x() }\n"
          "print(S().v, run { 3; 4 }, [2, 1].sorted())\n" },
    { .name = "loops", .src =
          LIST
          "@B func f(_ d: [(String, Int?)]) -> [String] {\n"
          "  for (k, v) in d where !k.isEmpty { k; if let v { v } }\n"
          "  for case (let k, let v?) in d { k; v }\n"
          "  for case let (k, 3?) in d where k != \"z\" { k }\n"
          "  for i: Int in stride(from: 6, to: 0, by: -3) { for j in 0..<2 { i * 10 + j }; i }\n"
          "  for _ in d { }\n"
          "}\n"
          "print(f([(\"a\", 1), (\"\", 2), (\"b\", nil), (\"c\", 3), (\"z\", 3)]), f([]))\n",
      .mode = 56, .opt = true },
    { .name = "loop types", .src =
          TREE
          "@T func f(_ n: Int) -> some Any { for i in 0..<n { i; if i == 1 { \"one\" } else { 2.0 } }; for i in 0..<n { for j in 0..<i { j } } }\n"
          "show(f(0)); show(f(3))\n" },
    { .name = "async loops and awaits", .src =
          LIST
          "func seq() -> AsyncThrowingStream<Int, any Error> { AsyncThrowingStream { c in for i in 1...3 { c.yield(i) }; c.finish(); return } }\n"
          "@Sendable func slow(_ n: Int) async -> Int { await Task.yield(); print(\"slow\", n); return n }\n"
          "@B func f(_ fail: Bool) async throws -> [String] {\n"
          "  await slow(1)\n"
          "  for try await x in seq() { x; if x == 2 { await slow(x) } }\n"
          "  if await slow(3) == 3 { \"three\" } else { try await slow(4) }\n"
          "  switch await slow(5) { case 5: \"five\"; default: \"?\" }\n"
          "  if fail { throw Oops(n: 1) }\n"
          "  \"done\"\n"
          "}\n"
          "print(try await f(false))\n"
          "do { print(try await f(true)) } catch { print(error) }\n",
      .mode = 56 },
    { .name = "async let", .src =
          LIST
          "func slow(_ n: Int) async -> Int { n }\n"
          "@B func f() async -> [String] { async let x = slow(7); async let (y, z) = (slow(8), slow(9)); \"s\"; await x; await y + z }\n"
          "print(await f())\n" },
    { .name = "do and labels", .src =
          LIST
          "@B func f(_ n: Int) -> [String] {\n"
          "  outer: for i in 0..<n { inner: for j in 0..<i { j }; i }\n"
          "  l: if n == 1 { 1 } else { 2 }\n"
          "  m: do { let n = n + 1; n; do { n + 1; do { } } }\n"
          "  s: switch n { default: \"sw\" }\n"
          "  o: if n == 2 { \"two\" }\n"
          "}\n"
          "print(f(1), f(2))\n" },
    { .name = "declarations", .src =
          LIST
          "@propertyWrapper struct W { var n: Int; var wrappedValue: Int { get { print(\"get\"); return n } set { print(\"set\"); n = newValue } }; init(wrappedValue: Int) { n = wrappedValue }; var projectedValue: String { \"p\\(n)\" } }\n"
          "@B func f(_ n: Int) -> [String] {\n"
          "  let x: Int\n"
          "  if n > 1 { let t = n; t } else { \"small\" }\n"
          "  x = n\n"
          "  lazy var y = { print(\"lazy\"); return x + 1 }()\n"
          "  var z: Int { print(\"computed\"); return y + 1 }\n"
          "  @W var w = 3\n"
          "  var o = 1 { didSet { print(\"did\", oldValue, o) } }\n"
          "  o = 5\n"
          "  w = 6\n"
          "  w += 1\n"
          "  var q: Int?\n"
          "  z; w; $w; o; q ?? 9\n"
          "  q = 4\n"
          "  let (a, (c, _)) = (say(1), (2, 3)), e = 8\n"
          "  a; c; e\n"
          "  _ = a + c\n"
          "  let v = if n > 1 { \"many\" } else { \"few\" }\n"
          "  v\n"
          "  let u = switch n { case 1: 10; default: 20 }\n"
          "  u\n"
          "}\n"
          "print(f(1), f(2))\n",
      .mode = 56 },
    { .name = "unused declarations only", .src =
          SUM
          "@N func f(_ n: Int) -> Int { let a = n, b = 2; var c: Int { a + b }; let d: Int; n }\n"
          "@resultBuilder enum M { static func buildBlock(_ x: ()...) -> Int { x.count } }\n"
          "@M func g() -> Int { let a = 1; _ = a; print(\"p\", a) }\n"
          "@M func h() -> Int { let a = 1; let _ = a }\n"
          "print(f(4), g(), h())\n" },
    { .name = "throwing", .src =
          LIST
          "func risky(_ n: Int) throws -> Int { if n == 3 { throw Oops(n: n) }; return n }\n"
          "@B func f(_ n: Int) throws -> [String] {\n"
          "  say(0)\n"
          "  try risky(n)\n"
          "  if n == 4 { throw Oops(n: 40) }\n"
          "  switch n { case 5: throw Oops(n: 50); case 6: \"x\"; throw Oops(n: 60); default: \"ok\" }\n"
          "  for i in 0..<n { if i == 6 { throw Oops(n: 70) } }\n"
          "  if n == 1 { \"last\" } else { (try? risky(3)) ?? 0; try! risky(2) }\n"
          "}\n"
          "for n in 1...7 { do { print(try f(n)) } catch { print(error) } }\n",
      .mode = 56, .opt = true },
    { .name = "body that only throws", .src =
          LIST
          "@B func f() throws -> [String] { throw Oops(n: 9) }\n"
          "@B func g() throws(Oops) -> [String] { \"a\"; throw Oops(n: 8) }\n"
          "do { print(try f()) } catch { print(error) }\n"
          "do { print(try g()) } catch { print(error.n) }\n" },
    { .name = "inout and mutation", .src =
          LIST
          "@B func f(_ log: inout [String], _ n: Int) -> [String] {\n"
          "  log.append(\"start\")\n"
          "  var k = 0\n"
          "  if n > 0 { log.append(\"then\"); k += 1; k } else { log = []; k }\n"
          "  for i in 0..<n { log.append(\"i\\(i)\"); k += i; k }\n"
          "  do { k *= 2; log.count }\n"
          "  k\n"
          "}\n"
          "var l: [String] = [\"x\"]\n"
          "print(f(&l, 3), l); print(f(&l, 0), l)\n"
          "struct M { var n = 0; @B mutating func bump() -> [String] { n += 1; n; if n > 1 { n = 10; n }; self.n += 1; n } }\n"
          "var m = M(); print(m.bump(), m.bump(), m)\n",
      .opt = true },
    { .name = "object lifetime", .src =
          "final class Obj { let n: Int; init(_ n: Int) { self.n = n; print(\"init\", n) }; deinit { print(\"deinit\", n) } }\n"
          "@resultBuilder enum R {\n"
          "  static func buildExpression(_ x: Obj) -> Obj { print(\"e\", x.n); return x }\n"
          "  static func buildBlock(_ x: Obj...) -> [Obj] { print(\"block\", x.map(\\.n)); return x }\n"
          "}\n"
          "@R func f() -> [Obj] { Obj(1); let keep = Obj(2); Obj(3); keep }\n"
          "@R func g() -> [Obj] { let k = Obj(4); weak let w = k; w!; Obj(5) }\n"
          "do { let r = f(); print(\"have\", r.count, r[1] === r[2]) }\n"
          "do { let r = g(); print(\"have\", r.count, r[0].n) }\n",
      .mode = 56 },
    { .name = "object lifetime in branches", .src =
          "final class Obj { let n: Int; init(_ n: Int) { self.n = n; print(\"init\", n) }; deinit { print(\"deinit\", n) } }\n"
          "@resultBuilder enum R {\n"
          "  static func buildBlock(_ x: Obj...) -> Obj { print(\"block\", x.map(\\.n)); return x[0] }\n"
          "  static func buildEither(first x: Obj) -> Obj { print(\"first\"); return x }\n"
          "  static func buildEither(second x: Obj) -> Obj { print(\"second\"); return Obj(x.n + 100) }\n"
          "  static func buildArray(_ x: [Obj]) -> Obj { print(\"array\", x.count); return x.last ?? Obj(0) }\n"
          "}\n"
          "@R func f(_ n: Int) -> Obj {\n"
          "  if n == 1 { let t = Obj(1); t; Obj(2) } else { Obj(3) }\n"
          "  for i in 0..<n { Obj(10 + i); Obj(20 + i) }\n"
          "}\n"
          "do { let r = f(1); print(\"have\", r.n) }\n"
          "do { let r = f(2); print(\"have\", r.n) }\n" },
    { .name = "class branches join at their superclass", .src =
          "class A { var name: String { \"A\" } }; class C1: A { override var name: String { \"C1\" } }; class C2: A { override var name: String { \"C2\" } }\n"
          "@resultBuilder enum R { static func buildBlock<X>(_ x: X) -> X { print(X.self); return x }; static func buildEither<X>(first x: X) -> X { x }; static func buildEither<X>(second x: X) -> X { x } }\n"
          "@R func f(_ n: Int) -> A { if n == 1 { C1() } else { C2() } }\n"
          "print(f(1).name, f(2).name)\n" },
    { .name = "partial blocks", .src =
          PART
          "@P func f() -> ((Int, String), Double) { 1; \"a\"; 2.0 }\n"
          "@P func g() -> Int { 7 }\n"
          "func h<X>(@P _ c: () -> X) -> X { c() }\n"
          "print(f(), g(), h { 1; \"x\" }, h { h { 2; 3 }; 4 })\n",
      .mode = 56, .has = { "P.buildPartialBlock(first:", "P.buildPartialBlock(accumulated:" } },
    { .name = "partial blocks before buildBlock", .src =
          "@resultBuilder enum R {\n"
          "  static func buildBlock() -> Int { print(\"empty\"); return 0 }\n"
          "  static func buildBlock(_ x: Int...) -> Int { print(\"block\"); return 5 }\n"
          "  static func buildPartialBlock(first x: Int) -> Int { print(\"first\"); return x }\n"
          "  static func buildPartialBlock(accumulated x: Int, next y: Int) -> Int { print(\"next\"); return x * 10 + y }\n"
          "  static func buildEither(first x: Int) -> Int { x }\n"
          "  static func buildEither(second x: Int) -> Int { -x }\n"
          "  static func buildArray(_ x: [Int]) -> Int { x.reduce(0, +) }\n"
          "  static func buildFinalResult(_ x: Int) -> String { \"=\\(x)\" }\n"
          "}\n"
          "@R func f(_ n: Int) -> String { 1; 2; if n == 1 { 3; 4 } else { 9 }; for i in 0..<n { i; 1 }; do { 5; 6 } }\n"
          "@R func e() -> String { }\n"
          "print(f(1), f(2), e())\n" },
    { .name = "partial blocks with only a first", .src =
          "@resultBuilder enum R { static func buildPartialBlock(first x: Int) -> [Int] { [x] }; static func buildPartialBlock(first x: String) -> [Int] { [x.count] }\n"
          "  static func buildPartialBlock(accumulated x: [Int], next y: Int) -> [Int] { x + [y] }; static func buildPartialBlock(accumulated x: [Int], next y: String) -> [Int] { x + [y.count * 100] } }\n"
          "@R func f() -> [Int] { 1; \"ab\"; 3 }\n"
          "@R func g() -> [Int] { \"abc\"; \"ab\" }\n"
          "print(f(), g())\n" },
    { .name = "buildBlock chosen by the result type", .src =
          "@resultBuilder enum R { static func buildBlock(_ x: Int...) -> Int { x.count }; static func buildBlock(_ x: Int...) -> String { \"s\\(x.count)\" } }\n"
          "@resultBuilder enum Q { static func buildBlock(_ x: Int...) -> Int { x.count }; static func buildFinalResult(_ x: Int) -> Int { x }; static func buildFinalResult(_ x: Int) -> String { \"q\\(x)\" } }\n"
          "@R func f() -> Int { 1; 2 }\n"
          "@R func g() -> String { 1; 2 }\n"
          "@Q func h() -> Int { 1; 2 }\n"
          "@Q func k() -> String { 1; 2 }\n"
          "print(f(), g(), h(), k())\n" },
    { .name = "generic builder", .src =
          "@resultBuilder struct G<T> {\n"
          "  static func buildBlock(_ x: [T]...) -> [T] { x.flatMap { $0 } }\n"
          "  static func buildExpression(_ x: T) -> [T] { [x] }\n"
          "  static func buildExpression(_ x: [T]) -> [T] { x }\n"
          "  static func buildOptional(_ x: [T]?) -> [T] { x ?? [] }\n"
          "  static func buildEither(first x: [T]) -> [T] { x }\n"
          "  static func buildEither(second x: [T]) -> [T] { x }\n"
          "  static func buildArray(_ x: [[T]]) -> [T] { x.flatMap { $0 } }\n"
          "}\n"
          "@G<String> func f(_ n: Int) -> [String] { \"a\"; if n > 0 { \"b\" }; for i in 0..<n { \"\\(i)\" }; [\"x\", \"y\"] }\n"
          "@G<E> func g<E: Comparable>(_ a: E, _ b: E) -> [E] { a; if a < b { b } else { a; a } }\n"
          "@G<Double> var d: [Double] { 1; 2.5 }\n"
          "struct Box<E> { let e: E; @G<E> var twice: [E] { e; e }; @G<(E, Int)> func pair(_ n: Int) -> [(E, Int)] { (e, 1); for i in 2..<n { (e, i) } } }\n"
          "print(f(2), g(1, 2), g(\"b\", \"a\"), d, Box(e: 3).twice, Box(e: \"p\").pair(4))\n",
      .mode = 56 },
    { .name = "generic function with where clause", .src =
          LIST
          "@B func f<S: Sequence>(_ s: S, _ key: (S.Element) -> String) -> [String] where S.Element: Equatable { for x in s { key(x) }; if let first = s.first(where: { _ in true }), first == first { key(first) } }\n"
          "extension Array where Element == Int { @B var described: [String] { for x in self { x }; count; if isEmpty { \"empty\" } } }\n"
          "extension Dictionary { @B func keysOnly() -> [String] where Key == String { for k in keys.sorted() { k } } }\n"
          "print(f([1, 2]) { \"k\\($0)\" }, [3, 4].described, [].described, [\"b\": 1, \"a\": 2].keysOnly())\n" },
    { .name = "nested types and builders", .src =
          "struct Outer {\n"
          "  @resultBuilder struct Builder { static func buildBlock(_ x: Int...) -> [Int] { x } }\n"
          "  struct Inner { @Builder var v: [Int] { 1; 2 }; @Outer.Builder static func s(_ n: Int) -> [Int] { n; n }\n"
          "    @resultBuilder enum Builder2 { static func buildBlock(_ x: Int...) -> Int { x.count } } }\n"
          "  @Inner.Builder2 func c() -> Int { 5; 5; 5 }\n"
          "  static func run(@Builder _ x: () -> [Int]) -> [Int] { x() }\n"
          "}\n"
          "@Outer.Builder func f() -> [Int] { 7 }\n"
          "@Outer.Inner.Builder2 func g() -> Int { 7; 8 }\n"
          "print(Outer.Inner().v, Outer.Inner.s(3), Outer().c(), f(), g(), Outer.run { 1; 2; 3 })\n" },
    { .name = "builder parts in an extension and a protocol", .src =
          "protocol Base { associatedtype E }\n"
          "extension Base { static func buildBlock(_ x: [E]...) -> [E] { x.flatMap { $0 } }; static func buildExpression(_ x: E) -> [E] { [x] } }\n"
          "@resultBuilder enum R: Base { typealias E = Int }\n"
          "extension R { static func buildOptional(_ x: [Int]?) -> [Int] { x ?? [0] } }\n"
          "@R func f(_ n: Int) -> [Int] { n; if n > 1 { n * 2 } }\n"
          "print(f(1), f(2))\n" },
    { .name = "getters and subscripts", .src =
          LIST
          "struct S {\n"
          "  var n = 1\n"
          "  @B var a: [String] { n; \"a\" }\n"
          "  @B var c: [String] { get { n; \"c\" } set { print(\"set\", newValue); n += 1 } }\n"
          "  var d: [String] { @B get { n; \"d\" } nonmutating set { print(newValue) } }\n"
          "  @B subscript(i: Int) -> [String] { i; n }\n"
          "  @B subscript(j j: Int) -> [String] { get { j; \"j\" } set { n = j } }\n"
          "  subscript(k k: Int) -> [String] { @B get { k; \"k\" } }\n"
          "  @B static var e: [String] { \"e\"; 5 }\n"
          "  @B static subscript(s s: String) -> [String] { s; s }\n"
          "  @B var f: [String] { mutating get { n += 1; n } }\n"
          "}\n"
          "var s = S()\n"
          "print(s.a, s.c, s.d, s[3], s[j: 4], s[k: 5], S.e, S[s: \"q\"], s.f)\n"
          "s.c = [\"z\"]; s.d = [\"y\"]; s[j: 9] = []; print(s.n)\n",
      .mode = 56 },
    { .name = "setter with a builder of void", .src =
          "@resultBuilder enum V { static func buildExpression<X>(_ x: X) { print(\"e\", x) }; static func buildBlock(_ x: ()...) { print(\"block\", x.count) } }\n"
          "struct S { var x: Int { get { 1 } @V nonmutating set { newValue; 2 } }; @V func f() { 1; 2 } }\n"
          "S().x = 5; S().f()\n" },
    { .name = "effectful getters", .src =
          LIST
          "struct S { @B var a: [String] { get async throws { try await g(); \"a\" } }; func g() async throws -> Int { 3 } }\n"
          "print(try await S().a)\n" },
    { .name = "global property", .src =
          LIST
          "@B var top: [String] { \"top\"; 1 }\n"
          "print(top)\n" },
    { .name = "local functions and properties", .src =
          LIST
          "func outer(_ n: Int) -> [String] {\n"
          "  @B func f(_ m: Int) -> [String] { m; if m > n { \"more\" } }\n"
          "  @B var v: [String] { n; \"v\" }\n"
          "  func plain() -> Int { let x = 1; return x + n }\n"
          "  return f(1) + v + f(plain())\n"
          "}\n"
          "print(outer(0), outer(5))\n" },
    { .name = "classes, overrides and super", .src =
          LIST
          "class A { @B func f() -> [String] { \"A\" }; @B class func c() -> [String] { \"class\" }; @B var v: [String] { \"v\" } }\n"
          "final class C: A { @B override func f() -> [String] { super.f(); \"C\"; self.v }; override class func c() -> [String] { return super.c() + [\"sub\"] }; @B override var v: [String] { get { for x in super.v { x }; \"w\" } } }\n"
          "print(C().f(), C.c(), A.c())\n" },
    { .name = "modifiers and attributes stay", .src =
          LIST
          "public class A {\n"
          "  public init() {}\n"
          "  @available(macOS 10.15, *) @B @discardableResult fileprivate final func f(_ x: Int = 3, y z: String...) -> [String] { x; z.count }\n"
          "  @MainActor @B func m() -> [String] { n; if n == 1 { n + 1 } }\n"
          "  @MainActor var n = 1\n"
          "  @inline(never) @B nonisolated func k() -> [String] { \"k\" }\n"
          "}\n"
          "A().f(); print(A().f(y: \"a\", \"b\"), A().k())\n"
          "MainActor.assumeIsolated { print(A().m()) }\n",
      .mode = 56, .has = { "@discardableResult", "fileprivate final", "@available", "@MainActor" } },
    { .name = "actors", .src =
          LIST
          "actor A { var n = 2; @B func f() -> [String] { n; n += 1; for i in 0..<n { i } }; @B func g(_ o: A) async -> [String] { await o.n; n; if await o.n == 3 { \"three\" } } }\n"
          "let a = A(), c = A()\n"
          "print(await a.f(), await a.g(c), await c.g(a))\n" },
    { .name = "sendable closure and global actor closure", .src =
          LIST
          "func run(@B _ x: @MainActor () -> [String]) async -> [String] { await x() }\n"
          "func bg(@B _ x: @Sendable () async -> [String]) async -> [String] { await x() }\n"
          "enum State { @MainActor static var n = 4 }\n"
          "print(await run { State.n; if State.n == 4 { State.n + 1 } }, await bg { await State.n; \"bg\" })\n" },
    { .name = "requirement gives the builder", .src =
          LIST
          "protocol V { @B var x: [String] { get }; @B func y(_ n: Int) -> [String]; @B subscript(i: Int) -> [String] { get }; @B static func z() -> [String] }\n"
          "struct S: V { var x: [String] { 1; 2 }; func y(_ n: Int) -> [String] { 3; if n == 1 { 4 } }; subscript(i: Int) -> [String] { get { i; i } }; static func z() -> [String] { \"z\"; \"z\" } }\n"
          "struct R: V { var x: [String] { return [\"r\"] }; func y(_ n: Int) -> [String] { if n == 1 { return [\"1\"] }; return [] }; subscript(i: Int) -> [String] { get { i } set { } }; static func z() -> [String] { return [] } }\n"
          "func other() -> [String] { [\"plain\"] }\n"
          "print(S().x, S().y(1), S()[2], S.z(), R().x, R().y(1), R()[4], other())\n",
      .mode = 56 },
    { .name = "requirement of an associated type", .src =
          "protocol V { associatedtype Body; @L var body: Body { get } }\n"
          "@resultBuilder enum L { static func buildBlock<X>(_ x: X) -> X { x }; static func buildBlock<X, Y>(_ x: X, _ y: Y) -> (X, Y) { (x, y) }; static func buildEither<X>(first x: X) -> [X] { [x] }; static func buildEither<X>(second x: X) -> [X] { [x, x] } }\n"
          "struct Leaf: V { var n: Int; var body: Never { return fatalError() } }\n"
          "struct S: V { var on: Bool; var body: some Any { Leaf(n: 1); if on { Leaf(n: 2) } else { Leaf(n: 3) } } }\n"
          "struct Q: V { var body: some Any { Leaf(n: 4) } }\n"
          "print(S(on: true).body, S(on: false).body, Q().body)\n" },
    { .name = "closures", .src =
          LIST
          SUM
          "struct Stack { let v: [String]; init(_ n: Int = 0, @B content: () -> [String]) { v = content() + [\"\\(n)\"] } }\n"
          "func two(@B _ x: () -> [String], @N sum: () -> Int, plain: (Int) -> Int) -> [String] { x() + [\"\\(sum())\", \"\\(plain(1))\"] }\n"
          "let k = 3\n"
          "print(Stack { \"a\"; k }.v, Stack(1) { if k > 2 { \"big\" } }.v, Stack(content: { for i in 0..<k { i } }).v)\n"
          "print(two { \"x\"; \"y\" } sum: { 1; k } plain: { $0 + 1 })\n"
          "print(two({ \"x\" }, sum: { }, plain: { let z = $0; return z }))\n",
      .mode = 56, .opt = true },
    { .name = "closures in closures", .src =
          LIST
          "print(b { \"a\"; b { \"b\"; b { }; \"c\" }; [3, 1].sorted().map { String($0 * 2) }; { () -> [String] in [\"own\"] }(); if b({ \"x\" }).count > 1 { b { \"deep\" } } })\n" },
    { .name = "closure parameters and captures", .src =
          LIST
          "func each(_ n: Int, @B _ x: (Int, inout Int) -> [String]) -> [String] { var t = 0; return (0..<n).flatMap { x($0, &t) } + [\"\\(t)\"] }\n"
          "func keep(@B _ x: @escaping () -> [String]) -> () -> [String] { x }\n"
          "class C { var n = 1; func f() -> () -> [String] { keep { [weak self] in if let self { self.n } else { \"gone\" } } }; func g() -> () -> [String] { keep { [self, k = n * 2] in n; k } } }\n"
          "print(each(3) { i, t in t += i; i; if t > 1 { t } })\n"
          "print(each(1) { (a: Int, b: inout Int) -> [String] in b = 7; a })\n"
          "var c: C? = C(); let f = c!.f(), g = c!.g(); c!.n = 5; print(f(), g()); c = nil; print(f(), g())\n",
      .mode = 56 },
    { .name = "generic result of a closure", .src =
          TREE
          "func h<X>(@T _ c: () -> X) -> X { c() }\n"
          "func k<X, Y>(_ x: X, @T _ c: (X) throws -> Y) rethrows -> (X, Y) { (x, try c(x)) }\n"
          "show(h { 1; \"x\" }); show(h { if ds { 1 } else { \"x\" } }); show(k(2) { n in for i in 0..<n { i; \"i\" } }); show(h { h { 1 }; h { 2.0; 3 } })\n"
          "var ds: Bool { true }\n" },
    { .name = "closures through other parameters", .src =
          SUM
          "struct S { let v: Int; subscript(@N x: () -> Int) -> Int { x() + v }; func callAsFunction(@N _ x: () -> Int) -> Int { v * x() }; static func make(@N _ x: () -> Int) -> S { S(v: x()) } }\n"
          "let s = S(v: 100)\n"
          "print(s[{ 1; 2 }], s { 3; 4 }, S.make { 5; 6 }.v)\n" },
    { .name = "memberwise initializer", .src =
          LIST
          "struct S { @B var c: () -> [String]; @B let d: [String]; var n = 0 }\n"
          "struct Q { @B var d: [String] }\n"
          "print(S(c: { 1; 2 }, d: { 3; 4 }).c(), S { 1 } d: { 5; 6 }.d, Q { 7; 8 }.d)\n" },
    { .name = "default arguments have no builder", .src =
          LIST
          "func f(@B _ c: () -> [String] = { [\"d\"] + b { 1; 2 } }) -> [String] { c() }\n"
          "print(f(), f { 3; 4 })\n" },
    { .name = "explicit return turns the builder off", .src =
          LIST
          "@B func f(_ n: Int) -> [String] { if n == 1 { return [\"one\"] }; return [\"r\"] }\n"
          "@B var v: [String] { get { return [\"v\"] } }\n"
          "struct S { @B subscript(i: Int) -> [String] { return [\"\\(i)\"] } }\n"
          "@B func g(_ n: Int) -> [String] { for i in 0..<n { while true { do { repeat { switch i { default: return [\"deep\"] } } while true } } }; fatalError() }\n"
          "print(f(1), f(2), v, S()[1], g(1), b { return [\"c\"] }, b { if v.count == 1 { return [\"x\"] }; return [] })\n",
      .mode = 56, .untouched = true },
    { .name = "return of something inside does not", .src =
          LIST
          "@B func f() -> [String] { [1, 2].map { (n: Int) -> String in return \"\\(n)\" }; var x: Int { return 4 }; x; { return 5 }() }\n"
          "print(f())\n" },
    { .name = "conditional compilation", .src =
          LIST
          "@B func f(_ n: Int) -> [String] {\n"
          "  \"a\"\n"
          "  #if FOO\n"
          "  let x = 1; x\n"
          "  \"foo\"\n"
          "  #elseif BAR\n"
          "  let x = \"bar\"\n"
          "  #else\n"
          "  let x = 3\n"
          "  #endif\n"
          "  x\n"
          "  #if BAR\n"
          "  \"bar\"\n"
          "  #endif\n"
          "  if n == 1 {\n"
          "    #if !FOO\n"
          "    \"not\"\n"
          "    #else\n"
          "    \"yes\"; \"yes\"\n"
          "    #endif\n"
          "    \"tail\"\n"
          "  } else {\n"
          "    \"else\"\n"
          "    #if FOO\n"
          "    #endif\n"
          "  }\n"
          "  for i in 0..<n {\n"
          "    #if FOO\n"
          "    i\n"
          "    #if BAR\n"
          "    \"both\"\n"
          "    #else\n"
          "    \"one\"\n"
          "    #endif\n"
          "    #endif\n"
          "  }\n"
          "}\n"
          "print(f(1), f(2), b {\n"
          "  #if FOO\n"
          "  \"in\"\n"
          "  #endif\n"
          "})\n",
      .mode = 56, .flags = { "-DFOO" }, .has = { "#if FOO", "#else" } },
    { .name = "conditional compilation of cases", .src =
          LIST
          "@B func f(_ n: Int) -> [String] {\n"
          "  switch n {\n"
          "  case 0: \"zero\"\n"
          "  #if FOO\n"
          "  case 1: \"one\"\n"
          "  case 2: \"two\"\n"
          "  #else\n"
          "  case 3: \"three\"\n"
          "  #endif\n"
          "  case 4: \"four\"\n"
          "  #if BAR\n"
          "  case 5: \"five\"\n"
          "  #endif\n"
          "  default: \"many\"\n"
          "  }\n"
          "  \"after\"\n"
          "}\n"
          "for i in 0..<6 { print(f(i)) }\n",
      .flags = { "-DFOO" } },
    { .name = "conditional compilation around returns", .src =
          LIST
          "@B func f() -> [String] {\n"
          "  #if FOO\n"
          "  return [\"foo\"]\n"
          "  #else\n"
          "  return [\"bar\"]\n"
          "  #endif\n"
          "}\n"
          "print(f())\n",
      .flags = { "-DFOO" }, .untouched = true },
    { .name = "members under conditional compilation", .src =
          LIST
          "struct S {\n"
          "  #if FOO\n"
          "  @B var v: [String] { 1; 2 }\n"
          "  #else\n"
          "  @B var v: [String] { 3 }\n"
          "  #endif\n"
          "}\n"
          "print(S().v)\n",
      .flags = { "-DFOO" } },
    { .name = "return in some builds", .src =
          LIST
          "@B func f() -> [String] {\n"
          "  #if FOO\n"
          "  return [\"foo\"]\n"
          "  #else\n"
          "  \"bar\"\n"
          "  #endif\n"
          "}\n"
          "print(f())\n",
      .refuse = "only some branches" },
    { .name = "too many conditions one after the other", .src =
          LIST
          "@B func f() -> [String] {\n"
          "  #if A0\n"
          "  0\n"
          "  #endif\n"
          "  #if A1\n"
          "  1\n"
          "  #endif\n"
          "  #if A2\n"
          "  2\n"
          "  #endif\n"
          "  #if A3\n"
          "  3\n"
          "  #endif\n"
          "  #if A4\n"
          "  4\n"
          "  #endif\n"
          "  #if A5\n"
          "  5\n"
          "  #endif\n"
          "  #if A6\n"
          "  6\n"
          "  #endif\n"
          "  #if A7\n"
          "  7\n"
          "  #endif\n"
          "  #if A8\n"
          "  8\n"
          "  #endif\n"
          "  #if A9\n"
          "  9\n"
          "  #endif\n"
          "  #if A10\n"
          "  10\n"
          "  #endif\n"
          "  #if A11\n"
          "  11\n"
          "  #endif\n"
          "  #if A12\n"
          "  12\n"
          "  #endif\n"
          "  #if A13\n"
          "  13\n"
          "  #endif\n"
          "  #if A14\n"
          "  14\n"
          "  #endif\n"
          "  #if A15\n"
          "  15\n"
          "  #endif\n"
          "}\n"
          "print(f())\n",
      .refuse = "too many `#if`" },
    { .name = "closures in conditions and sequences", .src =
          LIST
          "@B func f(_ n: Int) -> [String] {\n"
          "  if b({ 1; n }).count > n { \"more\" } else { \"less\" }\n"
          "  for x in b({ \"p\"; if n == 1 { \"q\" } }) where b({ x }).count == 2 { x }\n"
          "  switch b({ n }).first { case \"1\"?: \"one\"; case let s? where b({ s; s }).count == 3: s; default: \"none\" }\n"
          "  let v = b { \"v\"; n }, w = b { }\n"
          "  v + w\n"
          "}\n"
          "print(f(1), f(2))\n",
      .mode = 56 },
    { .name = "recursion and enum members", .src =
          LIST
          "indirect enum Tree { case leaf(Int), node(Tree, Tree)\n"
          "  @B func walk() -> [String] { switch self { case .leaf(let n): n; case .node(let l, let r): l.walk(); if case .leaf = r { \"leaf\" }; r.walk() } }\n"
          "  @B static func down(_ n: Int) -> [String] { n; if n > 0 { down(n - 1) } } }\n"
          "print(Tree.node(.leaf(1), .node(.leaf(2), .leaf(3))).walk(), Tree.down(2))\n" },
    { .name = "rethrows and generic closures", .src =
          LIST
          "@B func twice<E: Error>(_ x: () throws(E) -> Int) throws(E) -> [String] { try x(); let y = try x(); y + 1 }\n"
          "@B func again(_ x: () throws -> Int) rethrows -> [String] { try x(); if try x() > 1 { \"big\" } }\n"
          "print(twice { return 1 }, again { return 2 })\n"
          "do { print(try again { throw Oops(n: 3) }) } catch { print(error) }\n" },
    { .name = "literals of the place", .src =
          LIST
          "@B func f(_ x: Int) -> [String] { #function; if x == 1 { #function } }\n"
          "print(f(1), b { #function })\n" },
    { .name = "many components", .src =
          LIST
          "@B func f() -> [String] { 1; 2; 3; 4; 5; 6; 7; 8; 9; 10; 11; 12; 13; 14; 15; 16; 17; 18; 19; 20; 21; 22; 23; 24; 25; 26; 27; 28; 29; 30; 31; 32; 33; 34; 35; 36; 37; 38; 39; 40 }\n"
          "print(f())\n" },
    { .name = "deep nesting", .src =
          TREE
          "@T func f(_ n: Int) -> some Any { if n > 0 { for i in 0..<n { switch i { case 0: do { if n == 1 { 1 } else { \"x\" } }; default: 2.0 } } } }\n"
          "show(f(0)); show(f(1)); show(f(2))\n" },
    { .name = "crash inside", .src =
          LIST
          "@B func f(_ a: [Int]) -> [String] { say(1); a[0]; say(2) }\n"
          "print(f([]))\n",
      .exit_with = "crash" },
    { .name = "fixed arities", .src =
          "@resultBuilder enum R { static func buildBlock(_ a: Int) -> String { \"1\" }; static func buildBlock(_ a: Int, _ b: Int) -> String { \"2\" }; static func buildBlock(_ a: Int, _ b: Int, _ c: Int) -> String { \"3\" } }\n"
          "@R func f() -> String { 1; 2; 3 }\n"
          "@R func g() -> String { 1; 2 }\n"
          "print(f(), g())\n" },
    { .name = "refuse too many components", .src =
          "@resultBuilder enum R { static func buildBlock(_ a: Int, _ b: Int) -> String { \"2\" } }\n"
          "@R func f() -> String { 1; 2; 3 }\n",
      .refuse = "more components", .skip_original = true },
    { .name = "refuse empty block", .src =
          "@resultBuilder enum R { static func buildBlock(_ a: Int) -> Int { a } }\n"
          "@R func f() -> Int { }\n",
      .refuse = "empty block", .skip_original = true },
    { .name = "refuse defer", .src =
          LIST
          "@B func f() -> [String] { defer { print(1) }; 1 }\n",
      .refuse = "defer", .skip_original = true },
    { .name = "refuse guard", .src =
          LIST
          "@B func f(_ n: Int) throws -> [String] { guard n > 1 else { throw Oops() }; 1 }\n",
      .refuse = "guard", .skip_original = true },
    { .name = "refuse while", .src =
          LIST
          "@B func f(_ n: Int) -> [String] { while n > 1 { 1 }; 1 }\n",
      .refuse = "while", .skip_original = true },
    { .name = "refuse repeat", .src =
          LIST
          "@B func f(_ n: Int) -> [String] { repeat { 1 } while n > 1 }\n",
      .refuse = "while", .skip_original = true },
    { .name = "refuse break", .src =
          LIST
          "@B func f(_ n: Int) -> [String] { switch n { case 0: break; default: 1 } }\n",
      .refuse = "break", .skip_original = true },
    { .name = "refuse continue", .src =
          LIST
          "@B func f(_ n: Int) -> [String] { for i in 0..<n { if i == 2 { continue }; i } }\n",
      .refuse = "continue", .skip_original = true },
    { .name = "refuse fallthrough", .src =
          LIST
          "@B func f(_ n: Int) -> [String] { switch n { case 0: 2; fallthrough; default: 1 } }\n",
      .refuse = "fallthrough", .skip_original = true },
    { .name = "refuse catch", .src =
          LIST
          "@B func f() -> [String] { do { 1 } catch { 2 } }\n",
      .refuse = "catch", .skip_original = true },
    { .name = "refuse local function", .src =
          LIST
          "@B func f() -> [String] { func g() -> Int { 1 }; g() }\n",
      .refuse = "declaration", .skip_original = true },
    { .name = "refuse local type", .src =
          LIST
          "@B func f() -> [String] { struct S { var x = 1 }; S().x }\n",
      .refuse = "declaration", .skip_original = true },
    { .name = "refuse if as an operand", .src =
          LIST
          "@B func f(_ n: Int) -> [String] { if n == 1 { 2 } else { 3 } as Int }\n",
      .refuse = "inside an expression", .skip_original = true },
    { .name = "refuse missing buildEither", .src =
          SUM
          "@N func f(_ n: Int) -> Int { if n == 1 { 1 } else { 2 } }\n",
      .refuse = "buildEither", .skip_original = true },
    { .name = "refuse missing buildEither for switch", .src =
          SUM
          "@N func f(_ n: Int) -> Int { switch n { case 1: 1; default: 2 } }\n",
      .refuse = "buildEither", .skip_original = true },
    { .name = "refuse missing buildOptional", .src =
          SUM
          "@N func f(_ n: Int) -> Int { if n == 1 { 1 } }\n",
      .refuse = "buildOptional", .skip_original = true },
    { .name = "refuse missing buildArray", .src =
          SUM
          "@N func f(_ n: Int) -> Int { for i in 0..<n { i } }\n",
      .refuse = "buildArray", .skip_original = true },
    { .name = "refuse builder on init", .src =
          SUM
          "struct S { @N init() { 1 } }\n",
      .refuse = "initializer", .skip_original = true },
    { .name = "refuse two builders", .src =
          LIST
          SUM
          "@B @N func f() -> [String] { 1 }\n",
      .refuse = "two builders", .skip_original = true },
    { .name = "refuse unknown attribute", .src =
          "@Elsewhere func f() -> Int { 1; 2 }\n",
      .refuse = "not known", .skip_original = true },
    { .name = "refuse unknown protocol", .src =
          "struct S: Elsewhere { var body: Int { 1; 2 } }\n",
      .refuse = "not known", .skip_original = true },
    { .name = "refuse closure for an unknown function", .src =
          "import Elsewhere\n"
          "let x = stack { 1; 2 }\n",
      .refuse = "not known", .skip_original = true },
    { .name = "closures that are passed on", .src =
          LIST
          "func pick(_ x: Bool, _ f: @escaping () -> [String]) -> () -> [String] { f }\n"
          "let r = b(pick(true, { [\"p\"] }))\n"
          "let n = 1 + b { 1; 2 }.count\n"
          "print(r, n)\n" },
    { .name = "refuse closure at an operator", .src =
          LIST
          "infix operator +++\n"
          "func +++ (l: Int, @B r: () -> [String]) -> [String] { return r() }\n"
          "print(1 +++ { 1; 2 }, 1 +++ { return [\"r\"] })\n",
      .refuse = "operand of an operator" },
    { .name = "closures behind casts and choices are plain", .src =
          LIST
          "let t = true\n"
          "print(b(t ? { [\"a\"] } : { [\"b\"] }), b({ [\"c\"] } as () -> [String]))\n" },
    { .name = "refuse read accessor", .src =
          LIST
          "struct S { var s = [\"s\"]; @B var x: [String] { _read { yield s } } }\n"
          "print(S().x)\n",
      .refuse = "without `get`" },
    { .name = "conformance in an extension gives a builder there only", .src =
          SUM
          "protocol P { @N var a: Int { get }; var b: Int { get } }\n"
          "struct S { }\n"
          "extension S { var b: Int { 1 } }\n"
          "extension S: P { var a: Int { 1; 2 } }\n"
          "extension P { var c: Int { 4 } }\n"
          "print(S().a, S().b, S().c)\n" },
    { .name = "refuse unexpanded macro", .src =
          LIST
          "@B func f() -> [String] { #things(1); 2 }\n",
      .refuse = "macro", .skip_original = true },
    { .name = "refuse wrapper argument closure", .src =
          LIST
          "@propertyWrapper struct Q { var wrappedValue: [String]; init(@B _ c: () -> [String]) { wrappedValue = c() } }\n"
          "struct S { @Q({ 1; 2 }) var x }\n"
          "print(S().x)\n",
      .refuse = "property wrapper" },
    { .name = "refused use leaves the others", .src =
          LIST
          "@B func f() -> [String] { defer { }; 1 }\n"
          "@B func g() -> [String] { 1 }\n",
      .refuse = "defer", .skip_original = true, .has = { "return B.buildFinalResult" } },
    { .name = "nothing to do", .src =
          "struct S { var n = 0 { didSet { print(n) } }; var c: Int { n + 1 }; subscript(i: Int) -> Int { get { i } set { n = i } }; func f() { } }\n"
          "var s = S(); s.n = 2; s[1] = 5; s.f(); print([1, 2].map { $0 + s.c }, { 1 }())\n",
      .untouched = true },
};

int main(int argc, char **argv) {
    return ds_run_cases("builder", k_cases, DS_COUNT(k_cases), builders_then_types, argc, argv);
}
