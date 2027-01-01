/*
 * test_wave7b.c — Tests for Wave-7B:
 *   1. String concatenation (+), comparisons (<, <=, >, >=, ==, !=),
 *      String.count, String.isEmpty, ternary, if-expr, switch-expr,
 *      multi-field String struct ARC, and x10 reload across String assignment.
 *   2. Standalone script `_main` via cg_fn_emit_script_main, Swift.print(...)
 *      (0-arg, Int, Bool, String, Double, multi-arg, custom sep/term, heap Strings),
 *      and assert/precondition traps.
 */
#include "../src/codegen_abi.h"
#include "../src/codegen_enum.h"
#include "../src/codegen_fn.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint8_t g_pool[1 << 21];
static size_t g_pool_pos = 0;

static void *palloc(size_t sz) {
    sz = (sz + 7u) & ~7u;
    if (g_pool_pos + sz > sizeof(g_pool)) {
        fprintf(stderr, "pool exhausted\n");
        exit(2);
    }
    void *p = g_pool + g_pool_pos;
    g_pool_pos += sz;
    memset(p, 0, sz);
    return p;
}

static CgExpr *ex_int(int64_t v) {
    CgExpr *e = palloc(sizeof(*e));
    e->kind = CG_EXPR_INT_LIT; e->type = cg_ty_int(); e->u.int_val = v; return e;
}
static CgExpr *ex_dbl(double v) {
    CgExpr *e = palloc(sizeof(*e));
    e->kind = CG_EXPR_DOUBLE_LIT; e->type = cg_ty_double(); e->u.double_val = v; return e;
}
static CgExpr *ex_bool(bool v) {
    CgExpr *e = palloc(sizeof(*e));
    e->kind = CG_EXPR_BOOL_LIT; e->type = cg_ty_bool(); e->u.bool_val = v; return e;
}
static CgExpr *ex_str(const char *s) {
    CgExpr *e = palloc(sizeof(*e));
    e->kind = CG_EXPR_STRING_LIT; e->type = cg_ty_string();
    e->u.str_val.ptr = s; e->u.str_val.len = strlen(s); return e;
}
static CgExpr *ex_var(const char *n, CgType t) {
    CgExpr *e = palloc(sizeof(*e));
    e->kind = CG_EXPR_VAR; e->type = t; e->u.var_name = n; return e;
}
static CgExpr *ex_field(CgExpr *base, const char *fn, CgType ft) {
    CgExpr *e = palloc(sizeof(*e));
    e->kind = CG_EXPR_FIELD; e->type = ft;
    e->u.field.base = base; e->u.field.field_name = fn; return e;
}
static CgExpr *ex_bin(CgBinOp op, CgExpr *l, CgExpr *r, CgType t) {
    CgExpr *e = palloc(sizeof(*e));
    e->kind = CG_EXPR_BINOP; e->type = t;
    e->u.binop.op = op; e->u.binop.lhs = l; e->u.binop.rhs = r; return e;
}
static CgExpr *ex_cat(CgExpr *l, CgExpr *r) {
    return ex_bin(CG_OP_ADD, l, r, cg_ty_string());
}
static CgExpr *ex_count(CgExpr *s) {
    CgExpr *e = palloc(sizeof(*e));
    e->kind = CG_EXPR_STRING_COUNT; e->type = cg_ty_int(); e->u.str_operand = s; return e;
}
static CgExpr *ex_isempty(CgExpr *s) {
    CgExpr *e = palloc(sizeof(*e));
    e->kind = CG_EXPR_STRING_IS_EMPTY; e->type = cg_ty_bool(); e->u.str_operand = s; return e;
}
static CgExpr *ex_tern(CgExpr *cond, CgExpr *te, CgExpr *ee, CgType t) {
    CgExpr *e = palloc(sizeof(*e));
    e->kind = CG_EXPR_TERNARY; e->type = t;
    e->u.ternary.cond = cond; e->u.ternary.then_expr = te; e->u.ternary.else_expr = ee; return e;
}
static CgExpr *ex_if_expr(CgExpr *cond, CgStmt *ts, CgExpr *te, CgStmt *es, CgExpr *ee, CgType t) {
    CgExpr *e = palloc(sizeof(*e));
    e->kind = CG_EXPR_IF_EXPR; e->type = t;
    e->u.ternary.cond = cond;
    e->u.ternary.then_stmts = ts; e->u.ternary.then_expr = te;
    e->u.ternary.else_stmts = es; e->u.ternary.else_expr = ee;
    return e;
}
static CgExpr *ex_enum(const CgModule *mod, int eidx, int cidx, CgExpr *payload) {
    CgExpr *e = palloc(sizeof(*e));
    e->kind = CG_EXPR_ENUM_CASE; e->type = cg_ty_enum(mod, eidx);
    e->u.enum_case.enum_idx = eidx; e->u.enum_case.case_idx = cidx; e->u.enum_case.payload = payload;
    return e;
}
static CgExpr *ex_sinit2(const CgModule *mod, int sidx, CgExpr *a0, CgExpr *a1) {
    CgExpr *e = palloc(sizeof(*e));
    e->kind = CG_EXPR_STRUCT_INIT; e->type = cg_ty_struct(mod, sidx);
    e->u.struct_init.struct_idx = sidx;
    e->u.struct_init.args[0] = a0; e->u.struct_init.args[1] = a1; e->u.struct_init.nargs = 2;
    return e;
}
static CgExpr *ex_call1(const char *sym, CgType ret, CgExpr *a0, CgType t0) {
    CgExpr *e = palloc(sizeof(*e));
    e->kind = CG_EXPR_CALL; e->type = ret;
    e->u.call.sym = sym; e->u.call.ret_ty = ret;
    e->u.call.args[0] = a0; e->u.call.arg_tys[0] = t0; e->u.call.nargs = 1;
    return e;
}
static CgExpr *ex_print(int n, ...) {
    CgExpr *e = palloc(sizeof(*e));
    e->kind = CG_EXPR_PRINT; e->type = cg_ty_void();
    e->u.print_call.nargs = n;
    va_list ap; va_start(ap, n);
    for (int i = 0; i < n; i++) {
        CgExpr *a = va_arg(ap, CgExpr *);
        e->u.print_call.args[i] = a;
        e->u.print_call.arg_tys[i] = a->type;
    }
    va_end(ap);
    return e;
}
static CgExpr *ex_print_sep(CgExpr *sep, CgExpr *term, int n, ...) {
    CgExpr *e = palloc(sizeof(*e));
    e->kind = CG_EXPR_PRINT; e->type = cg_ty_void();
    e->u.print_call.nargs = n;
    e->u.print_call.separator = sep;
    e->u.print_call.terminator = term;
    va_list ap; va_start(ap, n);
    for (int i = 0; i < n; i++) {
        CgExpr *a = va_arg(ap, CgExpr *);
        e->u.print_call.args[i] = a;
        e->u.print_call.arg_tys[i] = a->type;
    }
    va_end(ap);
    return e;
}

static CgStmt *st_block(int n, ...) {
    CgStmt *s = palloc(sizeof(*s));
    s->kind = CG_STMT_BLOCK; s->u.block.count = n;
    s->u.block.stmts = palloc((size_t)(n ? n : 1) * sizeof(CgStmt *));
    va_list ap; va_start(ap, n);
    for (int i = 0; i < n; i++) s->u.block.stmts[i] = va_arg(ap, CgStmt *);
    va_end(ap);
    return s;
}
static CgStmt *st_var(const char *n, CgType t, CgExpr *init, bool is_var) {
    CgStmt *s = palloc(sizeof(*s));
    s->kind = CG_STMT_VAR;
    s->u.var_decl.name = n; s->u.var_decl.type = t; s->u.var_decl.init = init; s->u.var_decl.is_var = is_var;
    return s;
}
static CgStmt *st_assign(const char *var, const char *field, CgExpr *rhs) {
    CgStmt *s = palloc(sizeof(*s));
    s->kind = CG_STMT_ASSIGN;
    s->u.assign.var_name = var; s->u.assign.field_name = field; s->u.assign.rhs = rhs;
    return s;
}
static CgStmt *st_comp(const char *var, CgBinOp op, CgExpr *rhs) {
    CgStmt *s = palloc(sizeof(*s));
    s->kind = CG_STMT_COMPOUND_ASSIGN;
    s->u.comp_assign.var_name = var; s->u.comp_assign.op = op; s->u.comp_assign.rhs = rhs;
    return s;
}
static CgStmt *st_expr(CgExpr *e) {
    CgStmt *s = palloc(sizeof(*s));
    s->kind = CG_STMT_EXPR; s->u.expr = e; return s;
}
static CgStmt *st_ret(CgExpr *e) {
    CgStmt *s = palloc(sizeof(*s));
    s->kind = CG_STMT_RETURN; s->u.ret_expr = e; return s;
}
static CgStmt *st_if(CgExpr *cond, CgStmt *th, CgStmt *el) {
    CgStmt *s = palloc(sizeof(*s));
    s->kind = CG_STMT_IF;
    s->u.if_stmt.cond = cond; s->u.if_stmt.then_br = th; s->u.if_stmt.else_br = el;
    return s;
}
static CgStmt *st_while(CgExpr *cond, CgStmt *body) {
    CgStmt *s = palloc(sizeof(*s));
    s->kind = CG_STMT_WHILE; s->u.while_stmt.cond = cond; s->u.while_stmt.body = body;
    return s;
}
static CgStmt *st_for(const char *iter, CgExpr *start, CgExpr *end, bool incl, CgStmt *body) {
    CgStmt *s = palloc(sizeof(*s));
    s->kind = CG_STMT_FOR_RANGE;
    s->u.for_range.iter_name = iter; s->u.for_range.start = start;
    s->u.for_range.end = end; s->u.for_range.inclusive = incl; s->u.for_range.body = body;
    return s;
}
static CgStmt *st_switch_int(CgExpr *scrut, CgIntCase *cases, int ncases, CgStmt *def) {
    CgStmt *s = palloc(sizeof(*s));
    s->kind = CG_STMT_SWITCH_INT;
    s->u.switch_int.scrutinee = scrut; s->u.switch_int.cases = cases;
    s->u.switch_int.ncases = ncases; s->u.switch_int.default_body = def;
    return s;
}
static CgStmt *st_assert(CgExpr *cond, bool is_pre) {
    CgStmt *s = palloc(sizeof(*s));
    s->kind = CG_STMT_ASSERT;
    s->u.assert_stmt.cond = cond; s->u.assert_stmt.is_precondition = is_pre;
    return s;
}

static bool emit_fn0(CgModule *mod, const char *name, CgType ret, CgStmt *body) {
    CgFuncDesc fn;
    memset(&fn, 0, sizeof(fn));
    fn.name = name; fn.ret_ty = ret; fn.owner_struct_idx = -1; fn.is_public = true; fn.body = body;
    return cg_emit_func(mod, &fn);
}

static bool emit_fn1(CgModule *mod, const char *name, const char *p0, CgType t0, CgType ret, CgStmt *body) {
    CgFuncDesc fn;
    memset(&fn, 0, sizeof(fn));
    fn.name = name; fn.ret_ty = ret; fn.owner_struct_idx = -1; fn.is_public = true;
    fn.params[0].name = p0; fn.params[0].type = t0; fn.nparams = 1;
    fn.body = body;
    return cg_emit_func(mod, &fn);
}

static bool emit_fn2(CgModule *mod, const char *name,
                     const char *p0, CgType t0, const char *p1, CgType t1,
                     CgType ret, CgStmt *body) {
    CgFuncDesc fn;
    memset(&fn, 0, sizeof(fn));
    fn.name = name; fn.ret_ty = ret; fn.owner_struct_idx = -1; fn.is_public = true;
    fn.params[0].name = p0; fn.params[0].type = t0;
    fn.params[1].name = p1; fn.params[1].type = t1;
    fn.nparams = 2; fn.body = body;
    return cg_emit_func(mod, &fn);
}

static bool emit_fn4(CgModule *mod, const char *name,
                     const char *p0, const char *p1, const char *p2, const char *p3,
                     CgType t, CgType ret, CgStmt *body) {
    CgFuncDesc fn;
    memset(&fn, 0, sizeof(fn));
    fn.name = name; fn.ret_ty = ret; fn.owner_struct_idx = -1; fn.is_public = true;
    fn.params[0].name = p0; fn.params[0].type = t;
    fn.params[1].name = p1; fn.params[1].type = t;
    fn.params[2].name = p2; fn.params[2].type = t;
    fn.params[3].name = p3; fn.params[3].type = t;
    fn.nparams = 4; fn.body = body;
    return cg_emit_func(mod, &fn);
}

static bool build_lib(const char *out_path, CgPlatform plat) {
    CgModule mod;
    cg_mod_init(&mod, "W7BLib");
    CgType tS = cg_ty_string();
    CgType tI = cg_ty_int();
    CgType tB = cg_ty_bool();

    /* Struct Pair { var first: String; var second: String } */
    CgStructDesc pair_d;
    memset(&pair_d, 0, sizeof(pair_d));
    pair_d.name = "Pair";
    pair_d.is_public = true;
    pair_d.fields[0].name = "first";  pair_d.fields[0].type = tS; pair_d.fields[0].is_var = true;
    pair_d.fields[1].name = "second"; pair_d.fields[1].type = tS; pair_d.fields[1].is_var = true;
    pair_d.nfields = 2;
    int pair_idx = cg_mod_add_struct(&mod, &pair_d);
    cg_emit_struct_accessors(&mod, pair_idx);

    /* Enum Msg { case text(String); case none } */
    CgEnumDesc msg_d;
    memset(&msg_d, 0, sizeof(msg_d));
    msg_d.name = "Msg";
    msg_d.is_public = true;
    msg_d.cases[0].name = "text"; msg_d.cases[0].has_payload = true; msg_d.cases[0].payload_ty = tS; msg_d.cases[0].decl_index = 0;
    msg_d.cases[1].name = "none"; msg_d.cases[1].has_payload = false; msg_d.cases[1].decl_index = 1;
    msg_d.ncases = 2;
    int msg_idx = cg_mod_add_enum(&mod, &msg_d);
    cg_emit_enum(&mod, msg_idx);

    bool ok = true;
    /* 1. short + short */
    ok &= emit_fn0(&mod, "concatShortShort", tS, st_ret(ex_cat(ex_str("ab"), ex_str("cd"))));
    /* 2. short + short -> heap (>15B) */
    ok &= emit_fn0(&mod, "concatShortToHeap", tS,
                   st_ret(ex_cat(ex_str("0123456789"), ex_str("0123456789"))));
    /* 3. heap + short */
    ok &= emit_fn0(&mod, "concatHeapShort", tS,
                   st_ret(ex_cat(ex_str("0123456789abcdef"), ex_str("!"))));
    /* 4. short + heap */
    ok &= emit_fn0(&mod, "concatShortHeap", tS,
                   st_ret(ex_cat(ex_str(">"), ex_str("0123456789abcdef"))));
    /* 5. heap + heap */
    ok &= emit_fn0(&mod, "concatHeapHeap", tS,
                   st_ret(ex_cat(ex_str("0123456789abcdef"), ex_str("ghijklmnopqrstuv"))));
    /* 6. empty cases */
    ok &= emit_fn0(&mod, "concatEmpty", tS,
                   st_ret(ex_cat(ex_cat(ex_str(""), ex_str("xy")), ex_cat(ex_str(""), ex_str("z")))));
    /* 7. 4-way chain with dynamic params */
    ok &= emit_fn4(&mod, "concatChain4", "a", "b", "c", "d", tS, tS,
                   st_ret(ex_cat(ex_cat(ex_var("a", tS), ex_var("b", tS)),
                                 ex_cat(ex_var("c", tS), ex_var("d", tS)))));
    /* 8. var reassignment + compound += (tests x10 reload!) */
    ok &= emit_fn0(&mod, "concatVars", tS, st_block(4,
        st_var("s", tS, ex_str("start"), true),
        st_comp("s", CG_OP_ADD, ex_str("_mid")),
        st_assign("s", NULL, ex_cat(ex_var("s", tS), ex_str("_0123456789abcdef"))),
        st_ret(ex_var("s", tS))));
    /* 9. 1,000-iter concat loop building a heap String */
    ok &= emit_fn1(&mod, "concatLoop", "n", tI, tI, st_block(3,
        st_var("s", tS, ex_str(""), true),
        st_for("i", ex_int(0), ex_var("n", tI), false, st_comp("s", CG_OP_ADD, ex_str("x"))),
        st_ret(ex_count(ex_var("s", tS)))));
    /* 10. 1,000-iter 4-way heap concat + compare + discard (leak stress test) */
    ok &= emit_fn1(&mod, "concatLoopStress", "n", tI, tI, st_block(3,
        st_var("hits", tI, ex_int(0), true),
        st_for("i", ex_int(0), ex_var("n", tI), false, st_block(2,
            st_var("tmp", tS,
                   ex_cat(ex_cat(ex_str("alpha_0123456789"), ex_str("_beta_")),
                          ex_cat(ex_str("gamma_9876543210"), ex_str("_delta"))),
                   false),
            st_if(ex_bin(CG_OP_EQ, ex_var("tmp", tS),
                         ex_str("alpha_0123456789_beta_gamma_9876543210_delta"), tB),
                  st_comp("hits", CG_OP_ADD, ex_int(1)),
                  NULL))),
        st_ret(ex_var("hits", tI))));
    /* 11. String comparisons (==, !=, <, <=, >, >=) bitmask */
    ok &= emit_fn0(&mod, "strCompareMask", tI, st_block(7,
        st_var("m", tI, ex_int(0), true),
        st_if(ex_bin(CG_OP_EQ, ex_cat(ex_str("ab"), ex_str("cd")), ex_str("abcd"), tB),
              st_comp("m", CG_OP_ADD, ex_int(1)), NULL),
        st_if(ex_bin(CG_OP_NE, ex_cat(ex_str("0123456789"), ex_str("abcdef")), ex_str("other"), tB),
              st_comp("m", CG_OP_ADD, ex_int(2)), NULL),
        st_if(ex_bin(CG_OP_LT, ex_str("abc"), ex_str("abd"), tB),
              st_comp("m", CG_OP_ADD, ex_int(4)), NULL),
        st_if(ex_bin(CG_OP_LE, ex_str("abc"), ex_str("abc"), tB),
              st_comp("m", CG_OP_ADD, ex_int(8)), NULL),
        st_if(ex_bin(CG_OP_GT, ex_str("z"), ex_str("a"), tB),
              st_comp("m", CG_OP_ADD, ex_int(16)), NULL),
        st_ret(ex_tern(ex_bin(CG_OP_GE, ex_str("z"), ex_str("z"), tB),
                       ex_bin(CG_OP_ADD, ex_var("m", tI), ex_int(32), tI),
                       ex_var("m", tI), tI))));
    /* 12. String.count / String.isEmpty */
    ok &= emit_fn1(&mod, "strCount", "s", tS, tI, st_ret(ex_count(ex_var("s", tS))));
    ok &= emit_fn1(&mod, "strIsEmpty", "s", tS, tB, st_ret(ex_isempty(ex_var("s", tS))));
    /* 13. Ternary with String concat */
    CgFuncDesc tern_fn;
    memset(&tern_fn, 0, sizeof(tern_fn));
    tern_fn.name = "ternConcat"; tern_fn.ret_ty = tS; tern_fn.owner_struct_idx = -1; tern_fn.is_public = true;
    tern_fn.params[0].name = "c"; tern_fn.params[0].type = tB;
    tern_fn.params[1].name = "a"; tern_fn.params[1].type = tS;
    tern_fn.params[2].name = "b"; tern_fn.params[2].type = tS;
    tern_fn.nparams = 3;
    tern_fn.body = st_ret(ex_tern(ex_var("c", tB),
                                  ex_cat(ex_var("a", tS), ex_str("_then_0123456789")),
                                  ex_cat(ex_var("b", tS), ex_str("_else")), tS));
    ok &= cg_emit_func(&mod, &tern_fn);
    /* 14. if value expression with scoped prefix statement */
    ok &= emit_fn1(&mod, "ifExprTest", "x", tI, tS,
        st_ret(ex_if_expr(
            ex_bin(CG_OP_GT, ex_var("x", tI), ex_int(0), tB),
            st_var("tmp", tS, ex_cat(ex_str("pos_"), ex_str("0123456789abcdef")), false),
            ex_var("tmp", tS),
            NULL,
            ex_str("neg_or_zero"),
            tS)));
    /* 15. switch Int value expression */
    CgIntValueCase *swi = palloc(2 * sizeof(CgIntValueCase));
    swi[0].value = 0; swi[0].value_expr = ex_str("zero");
    swi[1].value = 1; swi[1].value_expr = ex_cat(ex_str("one_"), ex_str("0123456789abcdef"));
    CgExpr *swi_e = palloc(sizeof(*swi_e));
    swi_e->kind = CG_EXPR_SWITCH_INT; swi_e->type = tS;
    swi_e->u.switch_int_expr.scrutinee = ex_var("x", tI);
    swi_e->u.switch_int_expr.cases = swi;
    swi_e->u.switch_int_expr.ncases = 2;
    swi_e->u.switch_int_expr.default_expr = ex_str("many");
    ok &= emit_fn1(&mod, "switchIntExpr", "x", tI, tS, st_ret(swi_e));
    /* 16. switch Enum value expression with String payload */
    CgEnumValueArm *swe = palloc(2 * sizeof(CgEnumValueArm));
    swe[0].case_idx = 0; swe[0].bind_name = "txt";
    swe[0].value_expr = ex_cat(ex_str("msg:"), ex_var("txt", tS));
    swe[1].case_idx = 1; swe[1].value_expr = ex_str("empty");
    CgExpr *swe_e = palloc(sizeof(*swe_e));
    swe_e->kind = CG_EXPR_SWITCH_ENUM; swe_e->type = tS;
    swe_e->u.switch_enum_expr.enum_idx = msg_idx;
    swe_e->u.switch_enum_expr.scrutinee =
        ex_tern(ex_var("hasText", tB),
                ex_enum(&mod, msg_idx, 0, ex_str("hello_0123456789")),
                ex_enum(&mod, msg_idx, 1, NULL),
                cg_ty_enum(&mod, msg_idx));
    swe_e->u.switch_enum_expr.arms = swe;
    swe_e->u.switch_enum_expr.narms = 2;
    ok &= emit_fn1(&mod, "switchEnumExpr", "hasText", tB, tS, st_ret(swe_e));
    /* 17. Multi-field String struct init, assign (x10 + x19 safety), and concat */
    CgType tP = cg_ty_struct(&mod, pair_idx);
    ok &= emit_fn0(&mod, "pairConcat", tS, st_block(4,
        st_var("p", tP, ex_sinit2(&mod, pair_idx,
                                  ex_cat(ex_str("0123456789"), ex_str("abcdef")),
                                  ex_cat(ex_str("ghijkl"), ex_str("mnopqrstuvwxyz"))), true),
        st_assign("p", "first", ex_cat(ex_str("FIRST_"), ex_str("0123456789abcdef"))),
        st_assign("p", "second", ex_cat(ex_str("SECOND_"), ex_str("0123456789abcdef"))),
        st_ret(ex_cat(ex_field(ex_var("p", tP), "first", tS),
                      ex_cat(ex_str(":"), ex_field(ex_var("p", tP), "second", tS))))));
    /* 18. Deep 12-way concat chain (tests expression temp estimator!) */
    CgExpr *deep = ex_str("a0");
    const char *pieces[] = { "b1", "c2", "d3", "e4", "f5", "g6", "h7", "i8", "j9", "k0", "l1" };
    for (int i = 0; i < 11; i++) deep = ex_cat(deep, ex_str(pieces[i]));
    ok &= emit_fn0(&mod, "concatDeep", tS, st_ret(deep));
    /* 19. Direct concat of two String params (matches T4 repro shape) */
    ok &= emit_fn2(&mod, "concatParams", "a", tS, "b", tS, tS,
                   st_ret(ex_cat(ex_var("a", tS), ex_var("b", tS))));

    if (!ok || !cg_mod_write_obj(&mod, out_path, plat)) {
        fprintf(stderr, "failed to write %s\n", out_path);
        cg_mod_free(&mod);
        return false;
    }
    cg_mod_free(&mod);
    return true;
}

static bool build_script(const char *out_path, CgPlatform plat) {
    CgModule mod;
    cg_mod_init(&mod, "W7BScript");
    CgType tS = cg_ty_string();
    CgType tI = cg_ty_int();
    CgType tB = cg_ty_bool();

    /* Helper free func: greet(_ name: String) -> String */
    emit_fn1(&mod, "greet", "name", tS, tS,
             st_ret(ex_cat(ex_str("hello, "), ex_cat(ex_var("name", tS), ex_str("!")))));

    /* Switch Int cases */
    CgIntCase swc[2];
    swc[0].value = 10; swc[0].body = st_expr(ex_print(1, ex_str("sw:ten")));
    swc[1].value = 15; swc[1].body = st_expr(ex_print(1, ex_str("sw:fifteen")));

    /* Top-level script body */
    CgStmt *body = st_block(18,
        st_var("sum", tI, ex_int(0), true),
        st_for("i", ex_int(1), ex_int(5), true, st_comp("sum", CG_OP_ADD, ex_var("i", tI))),
        st_var("k", tI, ex_int(0), true),
        st_while(ex_bin(CG_OP_LT, ex_var("k", tI), ex_int(3), tB), st_comp("k", CG_OP_ADD, ex_int(1))),
        st_var("msg", tS, ex_call1("_$s9W7BScript5greetyS2SF", tS, ex_str("rapid_0123456789"), tS), true),
        st_expr(ex_print(0)),
        st_expr(ex_print(1, ex_int(42))),
        st_expr(ex_print(1, ex_bool(true))),
        st_expr(ex_print(1, ex_bool(false))),
        st_expr(ex_print(1, ex_str("hello"))),
        st_expr(ex_print(1, ex_dbl(3.5))),
        st_expr(ex_print(4, ex_var("sum", tI), ex_bin(CG_OP_EQ, ex_var("k", tI), ex_int(3), tB),
                         ex_cat(ex_str("hi"), ex_str("!")), ex_dbl(2.25))),
        st_expr(ex_print_sep(ex_str(" | "), ex_str(";\n"), 3, ex_int(1), ex_int(2), ex_int(3))),
        st_expr(ex_print(1, ex_var("msg", tS))),
        st_expr(ex_print(2, ex_count(ex_var("msg", tS)), ex_isempty(ex_var("msg", tS)))),
        st_if(ex_bin(CG_OP_EQ, ex_var("sum", tI), ex_int(15), tB),
              st_expr(ex_print(1, ex_tern(ex_bool(true), ex_str("branch:ok"), ex_str("branch:no"), tS))),
              st_expr(ex_print(1, ex_str("branch:fail")))),
        st_switch_int(ex_var("sum", tI), swc, 2, st_expr(ex_print(1, ex_str("sw:other")))),
        st_block(2,
            st_assert(ex_bin(CG_OP_EQ, ex_var("sum", tI), ex_int(15), tB), false),
            st_assert(ex_bin(CG_OP_GT, ex_count(ex_var("msg", tS)), ex_int(15), tB), true)));

    bool ok = cg_fn_emit_script_main(&mod, body);
    if (!ok || !cg_mod_write_obj(&mod, out_path, plat)) {
        fprintf(stderr, "failed to write %s\n", out_path);
        cg_mod_free(&mod);
        return false;
    }
    cg_mod_free(&mod);
    return true;
}

static bool build_trap(const char *out_path, CgPlatform plat) {
    CgModule mod;
    cg_mod_init(&mod, "W7BTrap");
    CgStmt *body = st_block(2,
        st_expr(ex_print(1, ex_str("before_trap"))),
        st_assert(ex_bool(false), false));
    bool ok = cg_fn_emit_script_main(&mod, body);
    if (!ok || !cg_mod_write_obj(&mod, out_path, plat)) {
        fprintf(stderr, "failed to write %s\n", out_path);
        cg_mod_free(&mod);
        return false;
    }
    cg_mod_free(&mod);
    return true;
}

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: %s <out_dir>\n", argv[0]);
        return 1;
    }
    const char *dir = argv[1];
    char p[512];

    snprintf(p, sizeof(p), "%s/W7BLib.o", dir);
    if (!build_lib(p, CG_PLAT_MACOS)) return 1;
    snprintf(p, sizeof(p), "%s/W7BScript.o", dir);
    if (!build_script(p, CG_PLAT_MACOS)) return 1;
    snprintf(p, sizeof(p), "%s/W7BTrap.o", dir);
    if (!build_trap(p, CG_PLAT_MACOS)) return 1;
    snprintf(p, sizeof(p), "%s/W7BScript_ios.o", dir);
    if (!build_script(p, CG_PLAT_IOS_SIM)) return 1;
    snprintf(p, sizeof(p), "%s/W7BLib_ios.o", dir);
    if (!build_lib(p, CG_PLAT_IOS_SIM)) return 1;
    printf("W7B_EMIT_OK\n");
    return 0;
}
