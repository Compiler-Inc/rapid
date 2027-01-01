/*
 * test_wave8b.c — Emit W8BLib.o, W8BScript.o, W8BScript_ios.o, W8BTrapOpt.o, W8BTrapArr.o
 *                 exercising Wave-8B codegen_fn.{h,c} features:
 *                 1. Wrapping/bitwise/smart-shift ops + repeat-while
 *                 2. General inout parameters (Int, Bool, Double, String, Struct, forwarding)
 *                 3. First-class Optionals (Int?, Bool?, Double?, String?) + ?? + ! + if let + guard let
 *                 4. First-class [Int] & [String] Arrays (lit, count, get, set, append, for-in, CoW)
 *                 5. Closures (0-cap, Int+String capture, HOF map/filter), String interp, Tuple returns
 */
#include "codegen_fn.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- Tiny arena allocator for AST nodes ---- */
static uint8_t g_pool[4 * 1024 * 1024];
static size_t g_pool_pos = 0;

static void *w_alloc(size_t sz) {
    sz = (sz + 7u) & ~7u;
    if (g_pool_pos + sz > sizeof(g_pool)) {
        fprintf(stderr, "AST pool exhausted\n");
        exit(1);
    }
    void *p = g_pool + g_pool_pos;
    g_pool_pos += sz;
    memset(p, 0, sz);
    return p;
}

static CgExpr *ex_int(int64_t v) {
    CgExpr *e = w_alloc(sizeof(*e));
    e->kind = CG_EXPR_INT_LIT; e->type = cg_ty_int(); e->u.int_val = v;
    return e;
}
static CgExpr *ex_bool(bool v) {
    CgExpr *e = w_alloc(sizeof(*e));
    e->kind = CG_EXPR_BOOL_LIT; e->type = cg_ty_bool(); e->u.bool_val = v;
    return e;
}
static CgExpr *ex_double(double v) {
    CgExpr *e = w_alloc(sizeof(*e));
    e->kind = CG_EXPR_DOUBLE_LIT; e->type = cg_ty_double(); e->u.double_val = v;
    return e;
}
static CgExpr *ex_str(const char *s) {
    CgExpr *e = w_alloc(sizeof(*e));
    e->kind = CG_EXPR_STRING_LIT; e->type = cg_ty_string();
    e->u.str_val.ptr = s; e->u.str_val.len = strlen(s);
    return e;
}
static CgExpr *ex_var(const char *name, CgType ty) {
    CgExpr *e = w_alloc(sizeof(*e));
    e->kind = CG_EXPR_VAR; e->type = ty; e->u.var_name = name;
    return e;
}
static CgExpr *ex_field(CgExpr *base, const char *fname, CgType fty) {
    CgExpr *e = w_alloc(sizeof(*e));
    e->kind = CG_EXPR_FIELD; e->type = fty;
    e->u.field.base = base; e->u.field.field_name = fname;
    return e;
}
static CgExpr *ex_unop(CgUnOp op, CgExpr *operand, CgType ty) {
    CgExpr *e = w_alloc(sizeof(*e));
    e->kind = CG_EXPR_UNOP; e->type = ty;
    e->u.unop.op = op; e->u.unop.operand = operand;
    return e;
}
static CgExpr *ex_binop(CgBinOp op, CgExpr *lhs, CgExpr *rhs, CgType ty) {
    CgExpr *e = w_alloc(sizeof(*e));
    e->kind = CG_EXPR_BINOP; e->type = ty;
    e->u.binop.op = op; e->u.binop.lhs = lhs; e->u.binop.rhs = rhs;
    return e;
}
static CgExpr *ex_str_count(CgExpr *s) {
    CgExpr *e = w_alloc(sizeof(*e));
    e->kind = CG_EXPR_STRING_COUNT; e->type = cg_ty_int(); e->u.str_operand = s;
    return e;
}
static CgExpr *ex_nil(CgType opt_ty) {
    CgExpr *e = w_alloc(sizeof(*e));
    e->kind = CG_EXPR_NIL; e->type = opt_ty;
    return e;
}
static CgExpr *ex_some(CgExpr *val) {
    CgExpr *e = w_alloc(sizeof(*e));
    e->kind = CG_EXPR_OPT_SOME; e->type = cg_ty_optional(val->type); e->u.opt_val = val;
    return e;
}
static CgExpr *ex_coalesce(CgExpr *opt, CgExpr *fallback) {
    CgExpr *e = w_alloc(sizeof(*e));
    e->kind = CG_EXPR_COALESCE; e->type = cg_ty_opt_wrapped(opt->type);
    e->u.coalesce.opt = opt; e->u.coalesce.fallback = fallback;
    return e;
}
static CgExpr *ex_force(CgExpr *opt) {
    CgExpr *e = w_alloc(sizeof(*e));
    e->kind = CG_EXPR_FORCE_UNWRAP; e->type = cg_ty_opt_wrapped(opt->type);
    e->u.opt_val = opt;
    return e;
}
static CgExpr *ex_arr_lit(CgType elem_ty, CgExpr **elems, int count) {
    CgExpr *e = w_alloc(sizeof(*e));
    e->kind = CG_EXPR_ARRAY_LIT; e->type = cg_ty_array(elem_ty);
    if (count > 0) {
        CgExpr **cp = w_alloc((size_t)count * sizeof(CgExpr *));
        memcpy(cp, elems, (size_t)count * sizeof(CgExpr *));
        e->u.array_lit.elems = cp;
    }
    e->u.array_lit.count = count;
    return e;
}
static CgExpr *ex_arr_get(CgExpr *arr, CgExpr *idx) {
    CgExpr *e = w_alloc(sizeof(*e));
    e->kind = CG_EXPR_ARRAY_GET; e->type = cg_ty_array_elem(arr->type);
    e->u.array_get.array = arr; e->u.array_get.index = idx;
    return e;
}
static CgExpr *ex_arr_count(CgExpr *arr) {
    CgExpr *e = w_alloc(sizeof(*e));
    e->kind = CG_EXPR_ARRAY_COUNT; e->type = cg_ty_int();
    e->u.array_operand = arr;
    return e;
}
static CgExpr *ex_interp(const CgInterpPart *parts, int nparts) {
    CgExpr *e = w_alloc(sizeof(*e));
    e->kind = CG_EXPR_STR_INTERP; e->type = cg_ty_string();
    CgInterpPart *cp = w_alloc((size_t)nparts * sizeof(CgInterpPart));
    memcpy(cp, parts, (size_t)nparts * sizeof(CgInterpPart));
    e->u.str_interp.parts = cp;
    e->u.str_interp.nparts = nparts;
    return e;
}
static CgInterpPart ip_lit(const char *s) {
    CgInterpPart p;
    memset(&p, 0, sizeof(p));
    p.is_literal = true; p.lit_ptr = s; p.lit_len = strlen(s);
    return p;
}
static CgInterpPart ip_ex(CgExpr *e) {
    CgInterpPart p;
    memset(&p, 0, sizeof(p));
    p.is_literal = false; p.expr = e;
    return p;
}
static CgExpr *ex_tuple2(CgExpr *e0, CgExpr *e1) {
    CgExpr *e = w_alloc(sizeof(*e));
    e->kind = CG_EXPR_TUPLE_LIT; e->type = cg_ty_tuple2(e0->type, e1->type);
    e->u.tuple_lit.elems[0] = e0; e->u.tuple_lit.elems[1] = e1;
    e->u.tuple_lit.count = 2;
    return e;
}
static CgExpr *ex_tuple3(CgExpr *e0, CgExpr *e1, CgExpr *e2) {
    CgExpr *e = w_alloc(sizeof(*e));
    e->kind = CG_EXPR_TUPLE_LIT; e->type = cg_ty_tuple3(e0->type, e1->type, e2->type);
    e->u.tuple_lit.elems[0] = e0; e->u.tuple_lit.elems[1] = e1; e->u.tuple_lit.elems[2] = e2;
    e->u.tuple_lit.count = 3;
    return e;
}
static CgExpr *ex_tuple_get(CgExpr *tup, int idx) {
    CgExpr *e = w_alloc(sizeof(*e));
    e->kind = CG_EXPR_TUPLE_GET; e->type = cg_ty_tuple_elem(tup->type, idx);
    e->u.tuple_get.tuple = tup; e->u.tuple_get.index = idx;
    return e;
}
static CgExpr *ex_call(const char *sym, CgType ret_ty, int nargs, CgExpr **args, bool *inout_flags) {
    CgExpr *e = w_alloc(sizeof(*e));
    e->kind = CG_EXPR_CALL; e->type = ret_ty;
    e->u.call.sym = sym; e->u.call.ret_ty = ret_ty; e->u.call.nargs = nargs;
    for (int i = 0; i < nargs; i++) {
        e->u.call.args[i] = args[i];
        e->u.call.arg_tys[i] = args[i]->type;
        if (inout_flags) e->u.call.arg_is_inout[i] = inout_flags[i];
    }
    return e;
}
static CgExpr *ex_cls_call(CgExpr *callee, int nargs, CgExpr **args) {
    CgExpr *e = w_alloc(sizeof(*e));
    CgType ret_ty = cg_ty_closure_ret(callee->type);
    e->kind = CG_EXPR_CLOSURE_CALL; e->type = ret_ty;
    e->u.closure_call.callee = callee;
    e->u.closure_call.ret_ty = ret_ty;
    e->u.closure_call.nargs = nargs;
    for (int i = 0; i < nargs; i++) {
        e->u.closure_call.args[i] = args[i];
        e->u.closure_call.arg_tys[i] = args[i]->type;
    }
    return e;
}
static CgExpr *ex_print(int nargs, CgExpr **args) {
    CgExpr *e = w_alloc(sizeof(*e));
    e->kind = CG_EXPR_PRINT; e->type = cg_ty_void();
    e->u.print_call.nargs = nargs;
    for (int i = 0; i < nargs; i++) {
        e->u.print_call.args[i] = args[i];
        e->u.print_call.arg_tys[i] = args[i]->type;
    }
    return e;
}

static CgStmt *st_block(CgStmt **list, int count) {
    CgStmt *s = w_alloc(sizeof(*s));
    s->kind = CG_STMT_BLOCK;
    CgStmt **cp = w_alloc((size_t)(count ? count : 1) * sizeof(CgStmt *));
    for (int i = 0; i < count; i++) cp[i] = list[i];
    s->u.block.stmts = cp; s->u.block.count = count;
    return s;
}
static CgStmt *st_var(const char *name, CgType ty, CgExpr *init, bool is_var) {
    CgStmt *s = w_alloc(sizeof(*s));
    s->kind = CG_STMT_VAR;
    s->u.var_decl.name = name; s->u.var_decl.type = ty;
    s->u.var_decl.init = init; s->u.var_decl.is_var = is_var;
    return s;
}
static CgStmt *st_assign(const char *name, const char *field, CgExpr *rhs) {
    CgStmt *s = w_alloc(sizeof(*s));
    s->kind = CG_STMT_ASSIGN;
    s->u.assign.var_name = name; s->u.assign.field_name = field;
    s->u.assign.rhs = rhs;
    return s;
}
static CgStmt *st_comp(const char *name, CgBinOp op, CgExpr *rhs) {
    CgStmt *s = w_alloc(sizeof(*s));
    s->kind = CG_STMT_COMPOUND_ASSIGN;
    s->u.comp_assign.var_name = name; s->u.comp_assign.op = op; s->u.comp_assign.rhs = rhs;
    return s;
}
static CgStmt *st_expr(CgExpr *e) {
    CgStmt *s = w_alloc(sizeof(*s));
    s->kind = CG_STMT_EXPR; s->u.expr = e;
    return s;
}
static CgStmt *st_if(CgExpr *cond, CgStmt *then_br, CgStmt *else_br) {
    CgStmt *s = w_alloc(sizeof(*s));
    s->kind = CG_STMT_IF;
    s->u.if_stmt.cond = cond; s->u.if_stmt.then_br = then_br; s->u.if_stmt.else_br = else_br;
    return s;
}
static CgStmt *st_repeat(CgExpr *cond, CgStmt *body) {
    CgStmt *s = w_alloc(sizeof(*s));
    s->kind = CG_STMT_REPEAT_WHILE;
    s->u.while_stmt.cond = cond; s->u.while_stmt.body = body;
    return s;
}
static CgStmt *st_for_range(const char *it, CgExpr *start, CgExpr *end, bool incl, CgStmt *body) {
    CgStmt *s = w_alloc(sizeof(*s));
    s->kind = CG_STMT_FOR_RANGE;
    s->u.for_range.iter_name = it; s->u.for_range.start = start;
    s->u.for_range.end = end; s->u.for_range.inclusive = incl; s->u.for_range.body = body;
    return s;
}
static CgStmt *st_for_arr(const char *elem, CgExpr *arr, CgStmt *body) {
    CgStmt *s = w_alloc(sizeof(*s));
    s->kind = CG_STMT_FOR_IN_ARRAY;
    s->u.for_in_array.elem_name = elem; s->u.for_in_array.array_expr = arr;
    s->u.for_in_array.body = body;
    return s;
}
static CgStmt *st_if_let(const char *name, CgExpr *opt, CgStmt *then_br, CgStmt *else_br) {
    CgStmt *s = w_alloc(sizeof(*s));
    s->kind = CG_STMT_IF_LET;
    s->u.if_let.bind_name = name; s->u.if_let.opt_expr = opt;
    s->u.if_let.then_br = then_br; s->u.if_let.else_br = else_br;
    return s;
}
static CgStmt *st_guard_let(const char *name, CgExpr *opt, CgStmt *else_br) {
    CgStmt *s = w_alloc(sizeof(*s));
    s->kind = CG_STMT_GUARD_LET;
    s->u.guard_let.bind_name = name; s->u.guard_let.opt_expr = opt;
    s->u.guard_let.else_br = else_br;
    return s;
}
static CgStmt *st_arr_set(const char *var, CgExpr *idx, CgExpr *val) {
    CgStmt *s = w_alloc(sizeof(*s));
    s->kind = CG_STMT_ARRAY_SET;
    s->u.array_set.var_name = var; s->u.array_set.index = idx; s->u.array_set.value = val;
    return s;
}
static CgStmt *st_arr_append(const char *var, CgExpr *val) {
    CgStmt *s = w_alloc(sizeof(*s));
    s->kind = CG_STMT_ARRAY_APPEND;
    s->u.array_append.var_name = var; s->u.array_append.value = val;
    return s;
}
static CgStmt *st_ret(CgExpr *e) {
    CgStmt *s = w_alloc(sizeof(*s));
    s->kind = CG_STMT_RETURN; s->u.ret_expr = e;
    return s;
}
static CgStmt *st_break(void) { CgStmt *s = w_alloc(sizeof(*s)); s->kind = CG_STMT_BREAK; return s; }
static CgStmt *st_cont(void)  { CgStmt *s = w_alloc(sizeof(*s)); s->kind = CG_STMT_CONTINUE; return s; }

typedef struct {
    const char *name;
    const char *label;
    CgType type;
    bool is_inout;
} W8BParam;

static void emit_fn_sym(CgModule *mod, const char *name, const char *mangled,
                        CgType ret, int nparams, const W8BParam *params, CgStmt *body) {
    CgFuncDesc fn;
    memset(&fn, 0, sizeof(fn));
    fn.name = name;
    fn.mangled_sym = mangled;
    fn.ret_ty = ret;
    fn.nparams = nparams;
    for (int i = 0; i < nparams; i++) {
        fn.params[i].name = params[i].name;
        fn.params[i].label = params[i].label;
        fn.params[i].type = params[i].type;
        fn.param_is_inout[i] = params[i].is_inout;
    }
    fn.owner_struct_idx = -1;
    fn.is_public = true;
    fn.body = body;
    if (!cg_emit_func(mod, &fn)) {
        fprintf(stderr, "cg_emit_func failed for %s\n", name);
        exit(1);
    }
}

static void build_w8b_lib(CgModule *mod) {
    CgType t_void = cg_ty_void();
    CgType t_int = cg_ty_int();
    CgType t_bool = cg_ty_bool();
    CgType t_dbl = cg_ty_double();
    CgType t_str = cg_ty_string();
    CgType t_oint = cg_ty_optional(t_int);
    CgType t_obool = cg_ty_optional(t_bool);
    CgType t_odbl = cg_ty_optional(t_dbl);
    CgType t_ostr = cg_ty_optional(t_str);
    CgType t_aint = cg_ty_array(t_int);
    CgType t_astr = cg_ty_array(t_str);

    /* Box struct: { x: Int, d: Double, b: Bool, s: String } */
    CgStructDesc box;
    memset(&box, 0, sizeof(box));
    box.name = "Box";
    box.is_public = true;
    box.nfields = 4;
    box.fields[0] = (CgField){ "x", t_int,  0, true };
    box.fields[1] = (CgField){ "d", t_dbl,  0, true };
    box.fields[2] = (CgField){ "b", t_bool, 0, true };
    box.fields[3] = (CgField){ "s", t_str,  0, true };
    int box_idx = cg_mod_add_struct(mod, &box);
    cg_emit_struct_accessors(mod, box_idx);
    CgType t_box = cg_ty_struct(mod, box_idx);

    /* ---- 1. Wrapping, bitwise, smart shifts, repeat-while ---- */
    {
        W8BParam p[2] = { {"a", "_", t_int, false}, {"b", "_", t_int, false} };
        emit_fn_sym(mod, "wrapAdd", NULL, t_int, 2, p,
                    st_ret(ex_binop(CG_OP_WRAP_ADD, ex_var("a", t_int), ex_var("b", t_int), t_int)));
        emit_fn_sym(mod, "wrapSub", NULL, t_int, 2, p,
                    st_ret(ex_binop(CG_OP_WRAP_SUB, ex_var("a", t_int), ex_var("b", t_int), t_int)));
        emit_fn_sym(mod, "wrapMul", NULL, t_int, 2, p,
                    st_ret(ex_binop(CG_OP_WRAP_MUL, ex_var("a", t_int), ex_var("b", t_int), t_int)));

        CgExpr *band = ex_binop(CG_OP_BIT_AND, ex_var("a", t_int), ex_var("b", t_int), t_int);
        CgExpr *bor  = ex_binop(CG_OP_BIT_OR,  ex_var("a", t_int), ex_var("b", t_int), t_int);
        CgExpr *bnot = ex_unop(CG_OP_BIT_NOT, ex_var("a", t_int), t_int);
        emit_fn_sym(mod, "bitwiseOps", NULL, t_int, 2, p,
                    st_ret(ex_binop(CG_OP_BIT_XOR, ex_binop(CG_OP_BIT_XOR, band, bor, t_int), bnot, t_int)));

        CgExpr *shl = ex_binop(CG_OP_SHL, ex_var("a", t_int), ex_var("b", t_int), t_int);
        CgExpr *shr = ex_binop(CG_OP_SHR, ex_var("a", t_int), ex_var("b", t_int), t_int);
        emit_fn_sym(mod, "smartShift", NULL, t_int, 2, p,
                    st_ret(ex_binop(CG_OP_BIT_XOR, shl, shr, t_int)));
    }
    {
        W8BParam p[1] = { {"n", "_", t_int, false} };
        CgStmt *lb[4] = {
            st_comp("i", CG_OP_ADD, ex_int(1)),
            st_if(ex_binop(CG_OP_EQ, ex_var("i", t_int), ex_int(3), t_bool), st_cont(), NULL),
            st_comp("sum", CG_OP_ADD, ex_var("i", t_int)),
            st_if(ex_binop(CG_OP_GE, ex_var("i", t_int), ex_int(7), t_bool), st_break(), NULL),
        };
        CgStmt *b[4] = {
            st_var("i", t_int, ex_int(0), true),
            st_var("sum", t_int, ex_int(0), true),
            st_repeat(ex_binop(CG_OP_LT, ex_var("i", t_int), ex_var("n", t_int), t_bool), st_block(lb, 4)),
            st_ret(ex_var("sum", t_int)),
        };
        emit_fn_sym(mod, "repeatWhileSum", NULL, t_int, 1, p, st_block(b, 4));
    }

    /* ---- 2. General inout parameters ---- */
    {
        W8BParam p[1] = { {"x", "_", t_int, true} };
        emit_fn_sym(mod, "inoutInt", NULL, t_void, 1, p,
                    st_comp("x", CG_OP_ADD, ex_int(10)));
    }
    {
        W8BParam p[1] = { {"b", "_", t_bool, true} };
        emit_fn_sym(mod, "inoutBool", NULL, t_void, 1, p,
                    st_assign("b", NULL, ex_unop(CG_UOP_NOT, ex_var("b", t_bool), t_bool)));
    }
    {
        W8BParam p[1] = { {"d", "_", t_dbl, true} };
        emit_fn_sym(mod, "inoutDouble", NULL, t_void, 1, p,
                    st_comp("d", CG_OP_MUL, ex_double(2.5)));
    }
    {
        W8BParam p[1] = { {"s", "_", t_str, true} };
        emit_fn_sym(mod, "inoutString", NULL, t_void, 1, p,
                    st_comp("s", CG_OP_ADD, ex_str("_0123456789abcdef")));
    }
    {
        W8BParam p[1] = { {"b", "_", t_box, true} };
        CgExpr *fx = ex_field(ex_var("b", t_box), "x", t_int);
        CgExpr *fd = ex_field(ex_var("b", t_box), "d", t_dbl);
        CgExpr *fb = ex_field(ex_var("b", t_box), "b", t_bool);
        CgExpr *fs = ex_field(ex_var("b", t_box), "s", t_str);
        CgExpr *fwd_arg[1] = { ex_var("b", t_box) };
        (void)fwd_arg;
        CgStmt *b[4] = {
            st_assign("b", "x", ex_binop(CG_OP_ADD, fx, ex_int(5), t_int)),
            st_assign("b", "d", ex_binop(CG_OP_ADD, fd, ex_double(1.5), t_dbl)),
            st_assign("b", "b", ex_unop(CG_UOP_NOT, fb, t_bool)),
            st_assign("b", "s", ex_binop(CG_OP_ADD, fs, ex_str("_box"), t_str)),
        };
        emit_fn_sym(mod, "inoutBox", NULL, t_void, 1, p, st_block(b, 4));
    }
    {
        W8BParam p[2] = { {"a", "_", t_int, true}, {"b", "_", t_int, true} };
        CgStmt *b[3] = {
            st_var("tmp", t_int, ex_var("a", t_int), false),
            st_assign("a", NULL, ex_var("b", t_int)),
            st_assign("b", NULL, ex_var("tmp", t_int)),
        };
        emit_fn_sym(mod, "swapInts", NULL, t_void, 2, p, st_block(b, 3));
    }
    {
        W8BParam p[2] = { {"a", "_", t_str, true}, {"b", "_", t_str, true} };
        CgStmt *b[3] = {
            st_var("tmp", t_str, ex_var("a", t_str), false),
            st_assign("a", NULL, ex_var("b", t_str)),
            st_assign("b", NULL, ex_var("tmp", t_str)),
        };
        emit_fn_sym(mod, "swapStrings", NULL, t_void, 2, p, st_block(b, 3));
    }
    {
        /* Forward inoutInt inside inoutFwd */
        W8BParam p[1] = { {"x", "_", t_int, true} };
        CgExpr *args[1] = { ex_var("x", t_int) };
        bool io[1] = { true };
        CgStmt *b[2] = {
            st_expr(ex_call("_$s6W8BLib8inoutIntyySizF", t_void, 1, args, io)),
            st_expr(ex_call("_$s6W8BLib8inoutIntyySizF", t_void, 1, args, io)),
        };
        emit_fn_sym(mod, "inoutFwd", NULL, t_void, 1, p, st_block(b, 2));
    }

    /* ---- 3. First-class Optionals ---- */
    {
        W8BParam pi[1] = { {"x", "_", t_oint, false} };
        emit_fn_sym(mod, "optIntId", "_$s6W8BLib8optIntIdySiSgACF", t_oint, 1, pi, st_ret(ex_var("x", t_oint)));
        W8BParam pb[1] = { {"x", "_", t_obool, false} };
        emit_fn_sym(mod, "optBoolId", "_$s6W8BLib9optBoolIdySbSgACF", t_obool, 1, pb, st_ret(ex_var("x", t_obool)));
        W8BParam pd[1] = { {"x", "_", t_odbl, false} };
        emit_fn_sym(mod, "optDoubleId", "_$s6W8BLib11optDoubleIdySdSgACF", t_odbl, 1, pd, st_ret(ex_var("x", t_odbl)));
        W8BParam ps[1] = { {"x", "_", t_ostr, false} };
        emit_fn_sym(mod, "optStringId", "_$s6W8BLib11optStringIdySSSgACF", t_ostr, 1, ps, st_ret(ex_var("x", t_ostr)));

        W8BParam pm[1] = { {"v", "_", t_int, false} };
        emit_fn_sym(mod, "makeOptInt", NULL, t_oint, 1, pm,
                    st_if(ex_binop(CG_OP_LT, ex_var("v", t_int), ex_int(0), t_bool),
                          st_ret(ex_nil(t_oint)),
                          st_ret(ex_some(ex_var("v", t_int)))));
        W8BParam pms[1] = { {"s", "_", t_str, false} };
        emit_fn_sym(mod, "makeOptStr", NULL, t_ostr, 1, pms,
                    st_if(ex_binop(CG_OP_EQ, ex_str_count(ex_var("s", t_str)), ex_int(0), t_bool),
                          st_ret(ex_nil(t_ostr)),
                          st_ret(ex_some(ex_var("s", t_str)))));

        W8BParam pci[2] = { {"x", "_", t_oint, false}, {"d", "_", t_int, false} };
        emit_fn_sym(mod, "optCoalesceInt", NULL, t_int, 2, pci,
                    st_ret(ex_coalesce(ex_var("x", t_oint), ex_var("d", t_int))));
        W8BParam pcs[2] = { {"x", "_", t_ostr, false}, {"d", "_", t_str, false} };
        emit_fn_sym(mod, "optCoalesceStr", NULL, t_str, 2, pcs,
                    st_ret(ex_coalesce(ex_var("x", t_ostr), ex_var("d", t_str))));

        /* Short-circuit test: x ?? force(nil) must NOT trap when x is non-nil */
        emit_fn_sym(mod, "optCoalesceShortCircuit", NULL, t_int, 1, pi,
                    st_ret(ex_coalesce(ex_var("x", t_oint), ex_force(ex_nil(t_oint)))));

        emit_fn_sym(mod, "optForceInt", NULL, t_int, 1, pi, st_ret(ex_force(ex_var("x", t_oint))));
        emit_fn_sym(mod, "optForceStr", NULL, t_str, 1, ps, st_ret(ex_force(ex_var("x", t_ostr))));

        emit_fn_sym(mod, "optIfLetInt", NULL, t_int, 1, pi,
                    st_if_let("v", ex_var("x", t_oint),
                              st_ret(ex_binop(CG_OP_ADD, ex_var("v", t_int), ex_int(100), t_int)),
                              st_ret(ex_int(-1))));
        emit_fn_sym(mod, "optIfLetStr", NULL, t_str, 1, ps,
                    st_if_let("v", ex_var("x", t_ostr),
                              st_ret(ex_binop(CG_OP_ADD, ex_str("got:"), ex_var("v", t_str), t_str)),
                              st_ret(ex_str("was_nil"))));
        emit_fn_sym(mod, "optIfLetBool", NULL, t_int, 1, pb,
                    st_if_let("v", ex_var("x", t_obool),
                              st_if(ex_var("v", t_bool), st_ret(ex_int(1)), st_ret(ex_int(0))),
                              st_ret(ex_int(-1))));
        CgStmt *gli[2] = {
            st_guard_let("v", ex_var("x", t_oint), st_ret(ex_int(-99))),
            st_ret(ex_binop(CG_OP_MUL, ex_var("v", t_int), ex_int(3), t_int)),
        };
        emit_fn_sym(mod, "optGuardLetInt", NULL, t_int, 1, pi, st_block(gli, 2));
        CgStmt *gls[2] = {
            st_guard_let("v", ex_var("x", t_ostr), st_ret(ex_str("missing"))),
            st_ret(ex_binop(CG_OP_ADD, ex_var("v", t_str), ex_str("!"), t_str)),
        };
        emit_fn_sym(mod, "optGuardLetStr", NULL, t_str, 1, ps, st_block(gls, 2));
    }

    /* ---- 4. First-class [Int] & [String] Arrays ---- */
    {
        CgExpr *ie[4] = { ex_int(10), ex_int(20), ex_int(30), ex_int(40) };
        emit_fn_sym(mod, "arrIntMake", NULL, t_aint, 0, NULL, st_ret(ex_arr_lit(t_int, ie, 4)));
        emit_fn_sym(mod, "arrIntEmpty", NULL, t_aint, 0, NULL, st_ret(ex_arr_lit(t_int, NULL, 0)));

        W8BParam pa[1] = { {"a", "_", t_aint, false} };
        emit_fn_sym(mod, "arrIntCount", NULL, t_int, 1, pa, st_ret(ex_arr_count(ex_var("a", t_aint))));

        W8BParam pag[2] = { {"a", "_", t_aint, false}, {"i", "_", t_int, false} };
        emit_fn_sym(mod, "arrIntGet", NULL, t_int, 2, pag,
                    st_ret(ex_arr_get(ex_var("a", t_aint), ex_var("i", t_int))));

        W8BParam pam[1] = { {"a", "_", t_aint, true} };
        CgStmt *mb[2] = {
            st_arr_set("a", ex_int(0), ex_int(999)),
            st_arr_append("a", ex_int(50)),
        };
        emit_fn_sym(mod, "arrIntMutate", NULL, t_void, 1, pam, st_block(mb, 2));

        CgStmt *fb[3] = {
            st_if(ex_binop(CG_OP_EQ, ex_var("el", t_int), ex_int(20), t_bool), st_cont(), NULL),
            st_comp("acc", CG_OP_ADD, ex_var("el", t_int)),
            st_if(ex_binop(CG_OP_EQ, ex_var("el", t_int), ex_int(40), t_bool), st_break(), NULL),
        };
        CgStmt *sb[3] = {
            st_var("acc", t_int, ex_int(0), true),
            st_for_arr("el", ex_var("a", t_aint), st_block(fb, 3)),
            st_ret(ex_var("acc", t_int)),
        };
        emit_fn_sym(mod, "arrIntSumForIn", NULL, t_int, 1, pa, st_block(sb, 3));

        CgExpr *se[3] = { ex_str("hi"), ex_str("alpha_0123456789abcdef"), ex_str("end") };
        emit_fn_sym(mod, "arrStrMake", NULL, t_astr, 0, NULL, st_ret(ex_arr_lit(t_str, se, 3)));

        W8BParam pasm[1] = { {"a", "_", t_astr, true} };
        CgStmt *smb[2] = {
            st_arr_set("a", ex_int(0), ex_str("replaced_0123456789abcdef")),
            st_arr_append("a", ex_str("appended_9876543210abcdef")),
        };
        emit_fn_sym(mod, "arrStrMutate", NULL, t_void, 1, pasm, st_block(smb, 2));

        W8BParam pas[1] = { {"a", "_", t_astr, false} };
        W8BParam pasg[2] = { {"a", "_", t_astr, false}, {"i", "_", t_int, false} };
        emit_fn_sym(mod, "arrStrGet", NULL, t_str, 2, pasg,
                    st_ret(ex_arr_get(ex_var("a", t_astr), ex_var("i", t_int))));

        CgStmt *sfb[1] = {
            st_comp("total", CG_OP_ADD, ex_str_count(ex_var("s", t_str))),
        };
        CgStmt *ssb[3] = {
            st_var("total", t_int, ex_int(0), true),
            st_for_arr("s", ex_var("a", t_astr), st_block(sfb, 1)),
            st_ret(ex_var("total", t_int)),
        };
        emit_fn_sym(mod, "arrStrTotalLen", NULL, t_int, 1, pas, st_block(ssb, 3));

        /* Stress loop for ARC/CoW leak verification */
        W8BParam pn[1] = { {"n", "_", t_int, false} };
        CgExpr *sse[2] = { ex_str("x_0123456789abcdef"), ex_str("y") };
        CgStmt *stb[4] = {
            st_var("arr", t_astr, ex_arr_lit(t_str, sse, 2), true),
            st_arr_append("arr", ex_str("z_0123456789abcdef")),
            st_arr_set("arr", ex_int(1), ex_str("w_9876543210abcdef")),
            st_comp("hits", CG_OP_ADD, ex_arr_count(ex_var("arr", t_astr))),
        };
        CgStmt *stb_all[3] = {
            st_var("hits", t_int, ex_int(0), true),
            st_for_range("_", ex_int(0), ex_var("n", t_int), false, st_block(stb, 4)),
            st_ret(ex_var("hits", t_int)),
        };
        emit_fn_sym(mod, "arrStress", NULL, t_int, 1, pn, st_block(stb_all, 3));
    }

    /* ---- 5. Closures, String Interpolation, Tuple Returns ---- */
    {
        CgType p_i1[1] = { t_int };
        CgType p_i2[2] = { t_int, t_int };
        CgType t_cls_ii = cg_ty_closure(t_int, p_i1, 1);
        CgType t_cls_ii_noesc = cg_ty_closure_noescape(t_int, p_i1, 1);
        CgType t_cls_ib_noesc = cg_ty_closure_noescape(t_bool, p_i1, 1);
        CgType t_cls_iii = cg_ty_closure(t_int, p_i2, 2);

        /* makeAdder(k) -> { v in v + k } */
        W8BParam pk[1] = { {"k", "_", t_int, false} };
        CgExpr *cls1 = w_alloc(sizeof(*cls1));
        cls1->kind = CG_EXPR_CLOSURE; cls1->type = t_cls_ii;
        cls1->u.closure.nparams = 1;
        cls1->u.closure.param_names[0] = "v";
        cls1->u.closure.param_tys[0] = t_int;
        cls1->u.closure.ret_ty = t_int;
        cls1->u.closure.ncaptures = 1;
        cls1->u.closure.captures[0] = (CgCapture){ "k", "k", t_int };
        cls1->u.closure.body = st_ret(ex_binop(CG_OP_ADD, ex_var("v", t_int), ex_var("k", t_int), t_int));
        emit_fn_sym(mod, "makeAdder", "_$s6W8BLib9makeAdderyS2icSiF", t_cls_ii, 1, pk, st_ret(cls1));

        /* makeStrAdder(k, s) -> { v in v + k + s.count } */
        W8BParam pks[2] = { {"k", "_", t_int, false}, {"s", "_", t_str, false} };
        CgExpr *cls2 = w_alloc(sizeof(*cls2));
        cls2->kind = CG_EXPR_CLOSURE; cls2->type = t_cls_ii;
        cls2->u.closure.nparams = 1;
        cls2->u.closure.param_names[0] = "v";
        cls2->u.closure.param_tys[0] = t_int;
        cls2->u.closure.ret_ty = t_int;
        cls2->u.closure.ncaptures = 2;
        cls2->u.closure.captures[0] = (CgCapture){ "k", "k", t_int };
        cls2->u.closure.captures[1] = (CgCapture){ "s", "s", t_str };
        cls2->u.closure.body = st_ret(ex_binop(CG_OP_ADD,
                                               ex_binop(CG_OP_ADD, ex_var("v", t_int), ex_var("k", t_int), t_int),
                                               ex_str_count(ex_var("s", t_str)), t_int));
        emit_fn_sym(mod, "makeStrAdder", "_$s6W8BLib12makeStrAdderyS2icSi_SStF", t_cls_ii, 2, pks, st_ret(cls2));

        /* makeZeroCap() -> { a, b in a * b + 1 } */
        CgExpr *cls0 = w_alloc(sizeof(*cls0));
        cls0->kind = CG_EXPR_CLOSURE; cls0->type = t_cls_iii;
        cls0->u.closure.nparams = 2;
        cls0->u.closure.param_names[0] = "a"; cls0->u.closure.param_tys[0] = t_int;
        cls0->u.closure.param_names[1] = "b"; cls0->u.closure.param_tys[1] = t_int;
        cls0->u.closure.ret_ty = t_int;
        cls0->u.closure.ncaptures = 0;
        cls0->u.closure.body = st_ret(ex_binop(CG_OP_ADD,
                                               ex_binop(CG_OP_MUL, ex_var("a", t_int), ex_var("b", t_int), t_int),
                                               ex_int(1), t_int));
        emit_fn_sym(mod, "makeZeroCap", "_$s6W8BLib11makeZeroCapS2i_SitcyF", t_cls_iii, 0, NULL, st_ret(cls0));

        /* applyEsc(x, f: @escaping (Int)->Int) -> Int */
        W8BParam pae[2] = { {"x", "_", t_int, false}, {"f", "_", t_cls_ii, false} };
        CgExpr *ca1[1] = { ex_var("x", t_int) };
        emit_fn_sym(mod, "applyEsc", "_$s6W8BLib8applyEscyS2i_S2ictF", t_int, 2, pae,
                    st_ret(ex_cls_call(ex_var("f", t_cls_ii), 1, ca1)));

        /* applyNoEsc(x, f: (Int)->Int) -> Int */
        W8BParam pan[2] = { {"x", "_", t_int, false}, {"f", "_", t_cls_ii_noesc, false} };
        emit_fn_sym(mod, "applyNoEsc", "_$s6W8BLib10applyNoEscyS2i_S2iXEtF", t_int, 2, pan,
                    st_ret(ex_cls_call(ex_var("f", t_cls_ii_noesc), 1, ca1)));

        /* applyBinary(a, b, f: @escaping (Int, Int)->Int) -> Int */
        W8BParam pab[3] = { {"a", "_", t_int, false}, {"b", "_", t_int, false}, {"f", "_", t_cls_iii, false} };
        CgExpr *ca2[2] = { ex_var("a", t_int), ex_var("b", t_int) };
        emit_fn_sym(mod, "applyBinary", "_$s6W8BLib11applyBinaryyS2i_S3i_SitctF", t_int, 3, pab,
                    st_ret(ex_cls_call(ex_var("f", t_cls_iii), 2, ca2)));

        /* mapInts(a: [Int], f: (Int)->Int) -> [Int] */
        W8BParam pmap[2] = { {"a", "_", t_aint, false}, {"f", "_", t_cls_ii_noesc, false} };
        CgExpr *map_arg[1] = { ex_var("el", t_int) };
        CgStmt *map_b[3] = {
            st_var("out", t_aint, ex_arr_lit(t_int, NULL, 0), true),
            st_for_arr("el", ex_var("a", t_aint),
                       st_arr_append("out", ex_cls_call(ex_var("f", t_cls_ii_noesc), 1, map_arg))),
            st_ret(ex_var("out", t_aint)),
        };
        emit_fn_sym(mod, "mapInts", "_$s6W8BLib7mapIntsySaySiGAC_S2iXEtF", t_aint, 2, pmap, st_block(map_b, 3));

        /* filterInts(a: [Int], pred: (Int)->Bool) -> [Int] */
        W8BParam pflt[2] = { {"a", "_", t_aint, false}, {"pred", "_", t_cls_ib_noesc, false} };
        CgStmt *flt_b[3] = {
            st_var("out", t_aint, ex_arr_lit(t_int, NULL, 0), true),
            st_for_arr("el", ex_var("a", t_aint),
                       st_if(ex_cls_call(ex_var("pred", t_cls_ib_noesc), 1, map_arg),
                             st_arr_append("out", ex_var("el", t_int)), NULL)),
            st_ret(ex_var("out", t_aint)),
        };
        emit_fn_sym(mod, "filterInts", "_$s6W8BLib10filterIntsySaySiGAC_SbSiXEtF", t_aint, 2, pflt, st_block(flt_b, 3));

        /* closureStress(n) -> Int (creates + invokes closure capturing heap String n times) */
        W8BParam pn[1] = { {"n", "_", t_int, false} };
        CgExpr *ms_args[2] = { ex_int(7), ex_str("heap_capture_0123456789") };
        CgExpr *ev_args[1] = { ex_int(3) };
        CgStmt *cs_loop[2] = {
            st_var("fn", t_cls_ii, ex_call("_$s6W8BLib12makeStrAdderyS2icSi_SStF", t_cls_ii, 2, ms_args, NULL), false),
            st_comp("acc", CG_OP_ADD, ex_cls_call(ex_var("fn", t_cls_ii), 1, ev_args)),
        };
        CgStmt *cs_b[3] = {
            st_var("acc", t_int, ex_int(0), true),
            st_for_range("_", ex_int(0), ex_var("n", t_int), false, st_block(cs_loop, 2)),
            st_ret(ex_var("acc", t_int)),
        };
        emit_fn_sym(mod, "closureStress", NULL, t_int, 1, pn, st_block(cs_b, 3));
    }

    /* String interpolation */
    {
        W8BParam p[4] = {
            {"i", "_", t_int, false}, {"b", "_", t_bool, false},
            {"d", "_", t_dbl, false}, {"s", "_", t_str, false},
        };
        CgInterpPart parts[10] = {
            ip_lit("i="), ip_ex(ex_var("i", t_int)),
            ip_lit(", b="), ip_ex(ex_var("b", t_bool)),
            ip_lit(", d="), ip_ex(ex_var("d", t_dbl)),
            ip_lit(", s="), ip_ex(ex_var("s", t_str)),
            ip_lit(", sum="), ip_ex(ex_binop(CG_OP_ADD, ex_var("i", t_int), ex_int(1), t_int)),
        };
        emit_fn_sym(mod, "interpMulti", NULL, t_str, 4, p, st_ret(ex_interp(parts, 10)));

        W8BParam pn[1] = { {"n", "_", t_int, false} };
        CgInterpPart sp[6] = {
            ip_lit("iter="), ip_ex(ex_var("k", t_int)),
            ip_lit("_ok="), ip_ex(ex_bool(true)),
            ip_lit("_val="), ip_ex(ex_str("0123456789abcdef")),
        };
        CgStmt *lb[2] = {
            st_var("s", t_str, ex_interp(sp, 6), false),
            st_comp("acc", CG_OP_ADD, ex_str_count(ex_var("s", t_str))),
        };
        CgStmt *b[3] = {
            st_var("acc", t_int, ex_int(0), true),
            st_for_range("k", ex_int(0), ex_var("n", t_int), false, st_block(lb, 2)),
            st_ret(ex_var("acc", t_int)),
        };
        emit_fn_sym(mod, "interpHeapStress", NULL, t_int, 1, pn, st_block(b, 3));
    }

    /* Tuple returns */
    {
        CgType t_t2 = cg_ty_tuple2(t_int, t_int);
        CgType t_t3 = cg_ty_tuple3(t_int, t_int, t_int);
        CgType t_tis = cg_ty_tuple2(t_int, t_str);

        W8BParam p2[2] = { {"a", "_", t_int, false}, {"b", "_", t_int, false} };
        emit_fn_sym(mod, "tuple2", "_$s6W8BLib6tuple2ySi_SitSi_SitF", t_t2, 2, p2,
                    st_ret(ex_tuple2(ex_var("a", t_int), ex_var("b", t_int))));

        W8BParam p3[3] = { {"a", "_", t_int, false}, {"b", "_", t_int, false}, {"c", "_", t_int, false} };
        emit_fn_sym(mod, "tuple3", "_$s6W8BLib6tuple3ySi_S2itSi_S2itF", t_t3, 3, p3,
                    st_ret(ex_tuple3(ex_var("a", t_int), ex_var("b", t_int), ex_var("c", t_int))));

        W8BParam pis[2] = { {"a", "_", t_int, false}, {"s", "_", t_str, false} };
        emit_fn_sym(mod, "tupleIS", "_$s6W8BLib7tupleISySi_SStSi_SStF", t_tis, 2, pis,
                    st_ret(ex_tuple2(ex_var("a", t_int), ex_var("s", t_str))));

        CgExpr *args[2] = { ex_var("a", t_int), ex_var("s", t_str) };
        CgInterpPart parts[4] = {
            ip_lit("k="), ip_ex(ex_tuple_get(ex_var("t", t_tis), 0)),
            ip_lit(",v="), ip_ex(ex_tuple_get(ex_var("t", t_tis), 1)),
        };
        CgStmt *tb[2] = {
            st_var("t", t_tis, ex_call("_$s6W8BLib7tupleISySi_SStSi_SStF", t_tis, 2, args, NULL), false),
            st_ret(ex_interp(parts, 4)),
        };
        emit_fn_sym(mod, "tupleUse", NULL, t_str, 2, pis, st_block(tb, 2));
    }
}

static void build_w8b_script(CgModule *mod) {
    CgType t_int = cg_ty_int();
    CgType t_str = cg_ty_string();
    CgType t_aint = cg_ty_array(t_int);
    CgType t_oint = cg_ty_optional(t_int);

    CgExpr *elems[3] = { ex_int(3), ex_int(6), ex_int(9) };
    CgExpr *p1[1] = { ex_var("msg", t_str) };
    CgInterpPart parts[6] = {
        ip_lit("sum="), ip_ex(ex_var("sum", t_int)),
        ip_lit(" ok="), ip_ex(ex_bool(true)),
        ip_lit(" pi="), ip_ex(ex_double(3.5)),
    };
    CgStmt *loop_body[1] = { st_comp("sum", CG_OP_ADD, ex_var("x", t_int)) };
    CgStmt *stmts[6] = {
        st_var("arr", t_aint, ex_arr_lit(t_int, elems, 3), true),
        st_arr_append("arr", ex_int(12)),
        st_var("sum", t_int, ex_coalesce(ex_nil(t_oint), ex_int(0)), true),
        st_for_arr("x", ex_var("arr", t_aint), st_block(loop_body, 1)),
        st_var("msg", t_str, ex_interp(parts, 6), false),
        st_expr(ex_print(1, p1)),
    };
    cg_fn_emit_script_main(mod, st_block(stmts, 6));
}

static void build_trap_opt(CgModule *mod) {
    CgType t_oint = cg_ty_optional(cg_ty_int());
    CgExpr *args[1] = { ex_force(ex_nil(t_oint)) };
    CgStmt *s[1] = { st_expr(ex_print(1, args)) };
    cg_fn_emit_script_main(mod, st_block(s, 1));
}

static void build_trap_arr(CgModule *mod) {
    CgType t_int = cg_ty_int();
    CgExpr *el[2] = { ex_int(1), ex_int(2) };
    CgStmt *s[1] = { st_expr(ex_arr_get(ex_arr_lit(t_int, el, 2), ex_int(5))) };
    cg_fn_emit_script_main(mod, st_block(s, 1));
}

int main(int argc, char **argv) {
    if (argc < 2) { fprintf(stderr, "usage: %s <out_dir>\n", argv[0]); return 1; }
    const char *dir = argv[1];
    char path[512];

    CgModule lib;
    cg_mod_init(&lib, "W8BLib");
    build_w8b_lib(&lib);
    snprintf(path, sizeof(path), "%s/W8BLib.o", dir);
    if (!cg_mod_write_obj(&lib, path, CG_PLAT_MACOS)) return 2;
    cg_mod_free(&lib);

    CgModule scr;
    cg_mod_init(&scr, "W8BScript");
    build_w8b_script(&scr);
    snprintf(path, sizeof(path), "%s/W8BScript.o", dir);
    if (!cg_mod_write_obj(&scr, path, CG_PLAT_MACOS)) return 3;
    snprintf(path, sizeof(path), "%s/W8BScript_ios.o", dir);
    if (!cg_mod_write_obj(&scr, path, CG_PLAT_IOS_SIM)) return 4;
    cg_mod_free(&scr);

    CgModule to;
    cg_mod_init(&to, "W8BTrapOpt");
    build_trap_opt(&to);
    snprintf(path, sizeof(path), "%s/W8BTrapOpt.o", dir);
    if (!cg_mod_write_obj(&to, path, CG_PLAT_MACOS)) return 5;
    cg_mod_free(&to);

    CgModule ta;
    cg_mod_init(&ta, "W8BTrapArr");
    build_trap_arr(&ta);
    snprintf(path, sizeof(path), "%s/W8BTrapArr.o", dir);
    if (!cg_mod_write_obj(&ta, path, CG_PLAT_MACOS)) return 6;
    cg_mod_free(&ta);

    printf("W8B_EMIT_OK\n");
    return 0;
}
