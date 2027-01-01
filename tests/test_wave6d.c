/*
 * test_wave6d.c — Driver for Wave-6D verification:
 *   1. --emit-obj <out.o> [--platform macos|ios-simulator]
 *      Emits real Swift 6.4.4 arm64 Mach-O module `W6D` covering:
 *        - actor Ledger (DefaultActor layout, Actor PWT, isolated async methods,
 *          nonisolated sync method, String + Int stored fields, proper deinit)
 *        - @MainActor async function hopping via swift_task_getMainExecutor()
 *        - async let (2 concurrent child tasks, free fn & actor method)
 *        - withTaskGroup(of: Int.self) summing n concurrent child tasks
 *   2. --desugar-rb <in.swift> <out.swift>
 *      Parses any Swift file with @resultBuilder types using rapidc_v6 parser,
 *      runs cg_rb_desugar_file(), emits pure desugared Swift, prints stats.
 */
#include "arena.h"
#include "codegen_actors.h"
#include "parser.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6;
}

static CgActExpr *ex_int(Arena *a, int64_t v) {
    CgActExpr *e = ARENA_ALLOC(a, CgActExpr);
    e->kind = CG_ACT_EXPR_INT_LIT; e->type = cg_act_ty(CG_ACT_TY_INT); e->u.int_val = v; return e;
}
static CgActExpr *ex_var(Arena *a, const char *n, CgActType t) {
    CgActExpr *e = ARENA_ALLOC(a, CgActExpr);
    e->kind = CG_ACT_EXPR_VAR; e->type = t; e->u.var_name = n; return e;
}
static CgActExpr *ex_field(Arena *a, const char *n, CgActType t) {
    CgActExpr *e = ARENA_ALLOC(a, CgActExpr);
    e->kind = CG_ACT_EXPR_FIELD; e->type = t; e->u.field_name = n; return e;
}
static CgActExpr *ex_str_count(Arena *a, CgActExpr *s) {
    CgActExpr *e = ARENA_ALLOC(a, CgActExpr);
    e->kind = CG_ACT_EXPR_STR_COUNT; e->type = cg_act_ty(CG_ACT_TY_INT); e->u.unary = s; return e;
}
static CgActExpr *ex_is_main(Arena *a) {
    CgActExpr *e = ARENA_ALLOC(a, CgActExpr);
    e->kind = CG_ACT_EXPR_IS_MAIN_THREAD; e->type = cg_act_ty(CG_ACT_TY_BOOL); return e;
}
static CgActExpr *ex_bin(Arena *a, CgActBinOp op, CgActExpr *l, CgActExpr *r, CgActType t) {
    CgActExpr *e = ARENA_ALLOC(a, CgActExpr);
    e->kind = CG_ACT_EXPR_BINOP; e->type = t;
    e->u.binop.op = op; e->u.binop.lhs = l; e->u.binop.rhs = r; return e;
}
static CgActExpr *ex_alet_get(Arena *a, const char *n, CgActType t) {
    CgActExpr *e = ARENA_ALLOC(a, CgActExpr);
    e->kind = CG_ACT_EXPR_ASYNC_LET_GET; e->type = t; e->u.var_name = n; return e;
}
static CgActExpr *ex_await1(Arena *a, const char *sym, const char *tu,
                            CgActExpr *recv, CgActExpr *arg0, CgActType at0, CgActType rt) {
    CgActExpr *e = ARENA_ALLOC(a, CgActExpr);
    e->kind = CG_ACT_EXPR_AWAIT; e->type = rt;
    e->u.call.sym = sym; e->u.call.tu_sym = tu; e->u.call.ret_ty = rt;
    e->u.call.receiver = recv;
    e->u.call.args[0] = arg0; e->u.call.arg_tys[0] = at0; e->u.call.nargs = arg0 ? 1 : 0;
    e->u.call.is_async = true;
    return e;
}
static CgActStmt *st_block(Arena *a, CgActStmt **items, int n) {
    CgActStmt *s = ARENA_ALLOC(a, CgActStmt);
    s->kind = CG_ACT_STMT_BLOCK;
    s->u.block.stmts = ARENA_ALLOC_N(a, CgActStmt *, (size_t)n);
    memcpy(s->u.block.stmts, items, (size_t)n * sizeof(CgActStmt *));
    s->u.block.count = n;
    return s;
}
static CgActStmt *st_var(Arena *a, const char *n, CgActType t, CgActExpr *init) {
    CgActStmt *s = ARENA_ALLOC(a, CgActStmt);
    s->kind = CG_ACT_STMT_VAR;
    s->u.var_decl.name = n; s->u.var_decl.type = t; s->u.var_decl.init = init;
    return s;
}
static CgActStmt *st_set_field(Arena *a, const char *fn, CgActExpr *val) {
    CgActStmt *s = ARENA_ALLOC(a, CgActStmt);
    s->kind = CG_ACT_STMT_SET_FIELD;
    s->u.set_field.field_name = fn; s->u.set_field.value = val;
    return s;
}
static CgActStmt *st_if(Arena *a, CgActExpr *cond, CgActStmt *tb, CgActStmt *eb) {
    CgActStmt *s = ARENA_ALLOC(a, CgActStmt);
    s->kind = CG_ACT_STMT_IF;
    s->u.if_stmt.cond = cond; s->u.if_stmt.then_br = tb; s->u.if_stmt.else_br = eb;
    return s;
}
static CgActStmt *st_ret(Arena *a, CgActExpr *e) {
    CgActStmt *s = ARENA_ALLOC(a, CgActStmt);
    s->kind = CG_ACT_STMT_RETURN; s->u.ret_expr = e; return s;
}
static CgActStmt *st_alet(Arena *a, const char *n, CgActType t, CgActExpr *call) {
    CgActStmt *s = ARENA_ALLOC(a, CgActStmt);
    s->kind = CG_ACT_STMT_ASYNC_LET;
    s->u.async_let.name = n; s->u.async_let.type = t; s->u.async_let.call = call;
    return s;
}

static int cmd_emit_obj(const char *out_path, CgPlatform plat) {
    double t0 = now_ms();
    Arena a;
    arena_init(&a, 64 * 1024);

    CgModule mod;
    cg_mod_init(&mod, "W6D");
    CgActContext ctx;
    cg_act_init(&ctx, &mod);

    CgActType ty_int = cg_act_ty(CG_ACT_TY_INT);
    CgActType ty_str = cg_act_ty(CG_ACT_TY_STRING);

    /* 1. actor Ledger { var balance: Int; var tag: String; ... } */
    CgActActorDesc ledger;
    memset(&ledger, 0, sizeof(ledger));
    ledger.name = "Ledger";
    ledger.is_public = true;
    ledger.nfields = 2;
    ledger.fields[0].name = "balance"; ledger.fields[0].type = ty_int; ledger.fields[0].is_var = true;
    ledger.fields[1].name = "tag";     ledger.fields[1].type = ty_str; ledger.fields[1].is_var = true;

    /* Isolated async func deposit(_ amount: Int) async -> Int */
    {
        CgActFuncDesc *m = &ledger.methods[ledger.nmethods++];
        m->name = "deposit";
        m->is_public = true;
        m->is_async = true;
        m->ret_ty = ty_int;
        m->nparams = 1;
        m->params[0].name = "amount"; m->params[0].label = "_"; m->params[0].type = ty_int;
        CgActStmt *s0 = st_set_field(&a, "balance",
            ex_bin(&a, CG_ACT_OP_ADD, ex_field(&a, "balance", ty_int), ex_var(&a, "amount", ty_int), ty_int));
        CgActStmt *s1 = st_ret(&a, ex_field(&a, "balance", ty_int));
        CgActStmt *arr[] = { s0, s1 };
        m->body = st_block(&a, arr, 2);
    }
    /* Isolated async func current() async -> Int */
    {
        CgActFuncDesc *m = &ledger.methods[ledger.nmethods++];
        m->name = "current";
        m->is_public = true;
        m->is_async = true;
        m->ret_ty = ty_int;
        m->nparams = 0;
        m->body = st_ret(&a, ex_field(&a, "balance", ty_int));
    }
    /* Isolated async func tagLength() async -> Int */
    {
        CgActFuncDesc *m = &ledger.methods[ledger.nmethods++];
        m->name = "tagLength";
        m->is_public = true;
        m->is_async = true;
        m->ret_ty = ty_int;
        m->nparams = 0;
        m->body = st_ret(&a, ex_str_count(&a, ex_field(&a, "tag", ty_str)));
    }
    /* nonisolated func kindCode() -> Int { return 77 } */
    {
        CgActFuncDesc *m = &ledger.methods[ledger.nmethods++];
        m->name = "kindCode";
        m->is_public = true;
        m->is_nonisolated = true;
        m->ret_ty = ty_int;
        m->nparams = 0;
        m->body = st_ret(&a, ex_int(&a, 77));
    }

    int ledger_idx = cg_act_emit_actor(&ctx, &ledger);
    if (ledger_idx < 0) {
        fprintf(stderr, "failed to emit actor Ledger\n");
        return 1;
    }
    const CgActActorDesc *emitted_ledger = &ctx.actors[ledger_idx];

    /* 2. @MainActor public func mainActorCheck(_ a: Int, _ b: Int) async -> Int
     *    Returns (a * 10 + b) if on main thread, else -1. */
    CgActFuncDesc ma_fn;
    memset(&ma_fn, 0, sizeof(ma_fn));
    ma_fn.name = "mainActorCheck";
    ma_fn.is_public = true;
    ma_fn.is_async = true;
    ma_fn.is_main_actor = true;
    ma_fn.ret_ty = ty_int;
    ma_fn.nparams = 2;
    ma_fn.params[0].name = "a"; ma_fn.params[0].label = "_"; ma_fn.params[0].type = ty_int;
    ma_fn.params[1].name = "b"; ma_fn.params[1].label = "_"; ma_fn.params[1].type = ty_int;
    ma_fn.body = st_if(&a, ex_is_main(&a),
        st_ret(&a, ex_bin(&a, CG_ACT_OP_ADD,
            ex_bin(&a, CG_ACT_OP_MUL, ex_var(&a, "a", ty_int), ex_int(&a, 10), ty_int),
            ex_var(&a, "b", ty_int), ty_int)),
        st_ret(&a, ex_int(&a, -1)));
    cg_act_emit_func(&ctx, &ma_fn);

    /* 3. public func doubleAsync(_ x: Int) async -> Int { return x * 2 + 1 } */
    CgActFuncDesc dbl_fn;
    memset(&dbl_fn, 0, sizeof(dbl_fn));
    dbl_fn.name = "doubleAsync";
    dbl_fn.is_public = true;
    dbl_fn.is_async = true;
    dbl_fn.ret_ty = ty_int;
    dbl_fn.nparams = 1;
    dbl_fn.params[0].name = "x"; dbl_fn.params[0].label = "_"; dbl_fn.params[0].type = ty_int;
    dbl_fn.body = st_ret(&a, ex_bin(&a, CG_ACT_OP_ADD,
        ex_bin(&a, CG_ACT_OP_MUL, ex_var(&a, "x", ty_int), ex_int(&a, 2), ty_int),
        ex_int(&a, 1), ty_int));
    cg_act_emit_func(&ctx, &dbl_fn);

    /* 4. public func testAsyncLet(_ a: Int, _ b: Int) async -> Int */
    CgActFuncDesc al_fn;
    memset(&al_fn, 0, sizeof(al_fn));
    al_fn.name = "testAsyncLet";
    al_fn.is_public = true;
    al_fn.is_async = true;
    al_fn.ret_ty = ty_int;
    al_fn.nparams = 2;
    al_fn.params[0].name = "a"; al_fn.params[0].label = "_"; al_fn.params[0].type = ty_int;
    al_fn.params[1].name = "b"; al_fn.params[1].label = "_"; al_fn.params[1].type = ty_int;
    {
        CgActStmt *s0 = st_alet(&a, "x", ty_int,
            ex_await1(&a, dbl_fn.sym, dbl_fn.tu_sym, NULL, ex_var(&a, "a", ty_int), ty_int, ty_int));
        CgActStmt *s1 = st_alet(&a, "y", ty_int,
            ex_await1(&a, dbl_fn.sym, dbl_fn.tu_sym, NULL, ex_var(&a, "b", ty_int), ty_int, ty_int));
        CgActStmt *s2 = st_var(&a, "vx", ty_int, ex_alet_get(&a, "x", ty_int));
        CgActStmt *s3 = st_var(&a, "vy", ty_int, ex_alet_get(&a, "y", ty_int));
        CgActStmt *s4 = st_ret(&a, ex_bin(&a, CG_ACT_OP_ADD,
            ex_var(&a, "vx", ty_int), ex_var(&a, "vy", ty_int), ty_int));
        CgActStmt *arr[] = { s0, s1, s2, s3, s4 };
        al_fn.body = st_block(&a, arr, 5);
    }
    cg_act_emit_func(&ctx, &al_fn);

    /* 5. public func testActorAsyncLet(_ ledger: Ledger, _ a: Int, _ b: Int) async -> Int */
    CgActType ty_ledger = cg_act_ty_actor(ledger_idx);
    CgActFuncDesc aal_fn;
    memset(&aal_fn, 0, sizeof(aal_fn));
    aal_fn.name = "testActorAsyncLet";
    aal_fn.is_public = true;
    aal_fn.is_async = true;
    aal_fn.ret_ty = ty_int;
    aal_fn.nparams = 3;
    aal_fn.params[0].name = "ledger"; aal_fn.params[0].label = "_"; aal_fn.params[0].type = ty_ledger;
    aal_fn.params[1].name = "a";      aal_fn.params[1].label = "_"; aal_fn.params[1].type = ty_int;
    aal_fn.params[2].name = "b";      aal_fn.params[2].label = "_"; aal_fn.params[2].type = ty_int;
    {
        const CgActFuncDesc *dep = &emitted_ledger->methods[0];
        const CgActFuncDesc *cur = &emitted_ledger->methods[1];
        CgActStmt *s0 = st_alet(&a, "r1", ty_int,
            ex_await1(&a, dep->sym, dep->tu_sym, ex_var(&a, "ledger", ty_ledger),
                      ex_var(&a, "a", ty_int), ty_int, ty_int));
        CgActStmt *s1 = st_alet(&a, "r2", ty_int,
            ex_await1(&a, dep->sym, dep->tu_sym, ex_var(&a, "ledger", ty_ledger),
                      ex_var(&a, "b", ty_int), ty_int, ty_int));
        CgActStmt *s2 = st_var(&a, "v1", ty_int, ex_alet_get(&a, "r1", ty_int));
        CgActStmt *s3 = st_var(&a, "v2", ty_int, ex_alet_get(&a, "r2", ty_int));
        CgActStmt *s4 = st_var(&a, "finalVal", ty_int,
            ex_await1(&a, cur->sym, cur->tu_sym, ex_var(&a, "ledger", ty_ledger),
                      NULL, ty_int, ty_int));
        /* Notice v1 + v2 is nondeterministic under concurrent scheduling, so return finalVal + (v1>0 ? 0 : 0) */
        (void)s2; (void)s3;
        CgActStmt *s5 = st_ret(&a, ex_var(&a, "finalVal", ty_int));
        CgActStmt *arr[] = { s0, s1, s2, s3, s4, s5 };
        aal_fn.body = st_block(&a, arr, 6);
    }
    cg_act_emit_func(&ctx, &aal_fn);

    /* 6. public func testTaskGroup(_ n: Int) async -> Int */
    CgActFuncDesc tg_fn;
    memset(&tg_fn, 0, sizeof(tg_fn));
    tg_fn.name = "testTaskGroup";
    tg_fn.is_public = true;
    tg_fn.is_async = true;
    tg_fn.ret_ty = ty_int;
    tg_fn.nparams = 1;
    tg_fn.params[0].name = "n"; tg_fn.params[0].label = "_"; tg_fn.params[0].type = ty_int;
    {
        CgActExpr *tg_ex = ARENA_ALLOC(&a, CgActExpr);
        tg_ex->kind = CG_ACT_EXPR_TASK_GROUP;
        tg_ex->type = ty_int;
        tg_ex->u.task_group.count_expr = ex_var(&a, "n", ty_int);
        tg_ex->u.task_group.child_sym = dbl_fn.sym;
        tg_ex->u.task_group.child_tu_sym = dbl_fn.tu_sym;
        CgActStmt *s0 = st_var(&a, "sum", ty_int, tg_ex);
        CgActStmt *s1 = st_ret(&a, ex_var(&a, "sum", ty_int));
        CgActStmt *arr[] = { s0, s1 };
        tg_fn.body = st_block(&a, arr, 2);
    }
    cg_act_emit_func(&ctx, &tg_fn);

    cg_act_finalize(&ctx);
    bool ok = cg_mod_write_obj(&mod, out_path, plat);
    double t1 = now_ms();

    cg_act_free(&ctx);
    cg_mod_free(&mod);
    arena_free(&a);

    if (!ok) {
        fprintf(stderr, "failed to write %s\n", out_path);
        return 1;
    }
    fprintf(stderr, "emit_obj_ms=%.3f path=%s\n", t1 - t0, out_path);
    return 0;
}

static char *read_file_all(const char *path, size_t *out_len) {
    FILE *fp = fopen(path, "rb");
    if (!fp) return NULL;
    fseek(fp, 0, SEEK_END);
    long sz = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    char *buf = (char *)malloc((size_t)sz + 1);
    if (!buf) { fclose(fp); return NULL; }
    size_t nr = fread(buf, 1, (size_t)sz, fp);
    fclose(fp);
    buf[nr] = '\0';
    if (out_len) *out_len = nr;
    return buf;
}

static int cmd_desugar_rb(const char *in_path, const char *out_path) {
    size_t src_len = 0;
    char *src = read_file_all(in_path, &src_len);
    if (!src) {
        fprintf(stderr, "cannot read %s\n", in_path);
        return 1;
    }
    double t0 = now_ms();
    Arena a;
    arena_init(&a, 64 * 1024);
    ParseResult pr;
    SourceFile *sf = parse_source_file(&a, src, (uint32_t)src_len, &pr);
    if (!sf || !pr.ok || pr.error_count > 0) {
        fprintf(stderr, "parse error (%u errors): %s\n", pr.error_count,
                pr.first_error.msg ? pr.first_error.msg : "unknown");
        arena_free(&a);
        free(src);
        return 1;
    }
    CgRbReport rep;
    if (!cg_rb_desugar_file(&a, sf, &rep)) {
        fprintf(stderr, "desugar failed: %s\n", rep.error);
        arena_free(&a);
        free(src);
        return 1;
    }
    size_t out_cap = src_len * 8 + 65536;
    char *out_buf = (char *)malloc(out_cap);
    size_t out_len = 0;
    if (!cg_rb_emit_swift(sf, out_buf, out_cap, &out_len)) {
        fprintf(stderr, "emit swift overflow\n");
        free(out_buf);
        arena_free(&a);
        free(src);
        return 1;
    }
    double t1 = now_ms();

    FILE *fp = fopen(out_path, "wb");
    if (!fp) {
        fprintf(stderr, "cannot write %s\n", out_path);
        free(out_buf);
        arena_free(&a);
        free(src);
        return 1;
    }
    fwrite(out_buf, 1, out_len, fp);
    fclose(fp);

    fprintf(stderr,
            "{\"builders\":%d,\"funcs\":%d,\"stmts\":%d,\"ifs\":%d,\"either\":%d,\"arrays\":%d,\"exprs\":%d,\"ms\":%.3f}\n",
            rep.nbuilders, rep.transformed_funcs, rep.transformed_stmts,
            rep.transformed_ifs, rep.transformed_either, rep.transformed_arrays,
            rep.transformed_exprs, t1 - t0);

    free(out_buf);
    arena_free(&a);
    free(src);
    return 0;
}

int main(int argc, char **argv) {
    if (argc >= 3 && strcmp(argv[1], "--emit-obj") == 0) {
        CgPlatform plat = CG_PLAT_MACOS;
        if (argc >= 5 && strcmp(argv[3], "--platform") == 0 &&
            strcmp(argv[4], "ios-simulator") == 0) {
            plat = CG_PLAT_IOS_SIM;
        }
        return cmd_emit_obj(argv[2], plat);
    }
    if (argc >= 4 && strcmp(argv[1], "--desugar-rb") == 0) {
        return cmd_desugar_rb(argv[2], argv[3]);
    }
    fprintf(stderr, "usage:\n  %s --emit-obj <out.o> [--platform macos|ios-simulator]\n  %s --desugar-rb <in.swift> <out.swift>\n",
            argv[0], argv[0]);
    return 2;
}
