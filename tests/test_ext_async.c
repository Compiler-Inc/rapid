/*
 * Build with -Icompiler, compiler/{arena,codegen_abi,codegen_async,codegen_actors}.c
 * and -fsanitize=address,undefined. Run on arm64 with swiftc in PATH.
 * The declaration module supplies types only. Only the emitted object and
 * separately compiled Swift code supply implementations to the executable.
 */
#include "codegen_actors.h"
#include "codegen_async.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define CHECK(cond) do { if (!(cond)) { \
    fprintf(stderr, "check failed at line %d: %s\n", __LINE__, #cond); exit(1); \
} } while (0)

#define PACK     "_$s6Origin4packyS2i_S6iSSS2bS2iSgSbtYaF"
#define PLUS     "_$s6Origin4plusyS2iYaF"
#define RISKY    "_$s6Origin5riskyyS2iYaKF"
#define MIRROR   "_$s6Origin6mirroryS2SYaF"
#define OPTIONAL "_$s6Origin8optionalySiSgSiYaF"
#define MAYBE_INT    "_$s6Origin8maybeIntySiSgSiYaKF"
#define MAYBE_BOOL   "_$s6Origin9maybeBoolySbSgSiYaKF"
#define MAYBE_TEXT   "_$s6Origin9maybeTextySSSgSiYaKF"
#define NOTHING  "_$s6Origin7nothingyyYaF"
#define COMBINE  "_$s6Origin7combineySiSS_SitYaF"
#define UPDATE   "_$s6Origin4PeerC6updateyS2iYaKF"
#define ADD      "_$s4Flow7CounterC3addyS2iYaF"

static CgaExpr await_one(const char *sym, const char *tu, CgaExpr *arg, CgaTypeKind result,
                         bool task, bool throwing) {
    CgaExpr e = {.kind = task ? CGA_EXPR_TASK_AWAIT : CGA_EXPR_AWAIT, .type = result};
    e.u.call.sym = sym;
    e.u.call.tu_sym = tu;
    e.u.call.is_async = true;
    e.u.call.is_throwing = throwing;
    e.u.call.ret_ty = result;
    if (arg) {
        e.u.call.nargs = 1;
        e.u.call.args[0] = arg;
        e.u.call.arg_tys[0] = arg->type;
    }
    return e;
}

static void unary(CgaContext *ctx, const char *name, CgaTypeKind input, bool throws, CgaExpr *body) {
    CgaStmt ret = {.kind = CGA_STMT_RETURN, .u.ret_expr = body};
    CgaFuncDesc fn = {
        .name = name, .is_public = true, .is_async = true, .is_throws = throws,
        .ret_ty = body->type, .body = &ret, .nparams = input != CGA_TY_VOID,
        .params = {{"x", "_", input}}
    };
    CHECK(cga_emit_func(ctx, &fn));
    CHECK(me_find_sym(&ctx->mod->me, fn.tu_sym) >= 0);
}

/* Swift flattens try? when the callee already returns an optional. */
static void emit_try_optional(CgaContext *ctx, CgaExpr *x, const char *sym, const char *tu,
                              CgaTypeKind result, const char *direct, const char *task) {
    CgaExpr call = await_one(sym, tu, x, result, false, true);
    CgaExpr guarded = {.kind = CGA_EXPR_TRY_OPT, .type = result, .u.try_inner = &call};
    unary(ctx, direct, CGA_TY_INT, false, &guarded);
    call.kind = CGA_EXPR_TASK_AWAIT;
    unary(ctx, task, CGA_TY_INT, false, &guarded);

    /* Exercise both error conventions. The bridge returns a synchronous
     * error to Swift and to another emitted function using try?. */
    char bridge[64], wrapper[64];
    snprintf(bridge, sizeof(bridge), "_bridge_%s", direct);
    snprintf(wrapper, sizeof(wrapper), "_wrap_%s", direct);
    CgaParam param = {"x", "_", CGA_TY_INT};
    CHECK(cga_emit_task_semaphore_bridge(ctx, bridge, sym, tu, &param, 1, result, true, true));
    call.kind = CGA_EXPR_CALL;
    call.u.call.sym = bridge;
    call.u.call.tu_sym = NULL;
    call.u.call.is_async = false;
    CgaStmt ret = {.kind = CGA_STMT_RETURN, .u.ret_expr = &guarded};
    CgaFuncDesc fn = {.name = wrapper, .mangled_sym = wrapper, .is_public = true,
                      .ret_ty = result, .nparams = 1, .params = {param}, .body = &ret};
    CHECK(cga_emit_func(ctx, &fn));
}

/* The second word of a String is on the stack, followed by two packed
 * booleans, alignment padding, an Int, an Int? and one more boolean. */
static void emit_wide(CgaContext *ctx) {
    const CgaTypeKind i = CGA_TY_INT, b = CGA_TY_BOOL;
    const CgaTypeKind types[] = {i, i, i, i, i, i, i, CGA_TY_STRING, b, b, i, CGA_TY_OPT_INT, b};
    const char *names[] = {"a", "b", "c", "d", "e", "f", "g", "h", "i", "j", "k", "l", "m"};
    CgaExpr args[13] = {0};
    CgaExpr pack = await_one(PACK, PACK "Tu", NULL, i, false, false);
    pack.u.call.nargs = 13;
    CgaStmt ret = {.kind = CGA_STMT_RETURN, .u.ret_expr = &pack};
    CgaFuncDesc fn = {.name = "wide", .is_public = true, .is_async = true,
                      .ret_ty = i, .body = &ret, .nparams = 13};
    for (int j = 0; j < fn.nparams; j++) {
        fn.params[j] = (CgaParam){names[j], "_", types[j]};
        args[j] = (CgaExpr){.kind = CGA_EXPR_VAR, .type = types[j], .u.var_name = names[j]};
        pack.u.call.args[j] = &args[j];
        pack.u.call.arg_tys[j] = types[j];
    }
    CHECK(cga_emit_func(ctx, &fn));
    fn.name = "wideTask";
    pack.kind = CGA_EXPR_TASK_AWAIT;
    CHECK(cga_emit_func(ctx, &fn));
}

/* Pass both former queue limits, including the 512 return funclets.
 * Reuse a single expression to exercise many task sites in one caller. */
static void emit_many_tasks(CgaContext *ctx) {
    enum { count = 257 };
    CgaParam param = {"x", "_", CGA_TY_INT};
    CgaExpr x = {.kind = CGA_EXPR_VAR, .type = CGA_TY_INT, .u.var_name = "x"};
    CgaExpr task = await_one(PLUS, PLUS "Tu", &x, CGA_TY_INT, true, false);
    CgaStmt step = {.kind = CGA_STMT_ASSIGN, .u.assign = {"x", &task}};
    CgaStmt ret = {.kind = CGA_STMT_RETURN, .u.ret_expr = &x};
    CgaStmt *body[count + 1];
    for (int i = 0; i < count; i++) {
        body[i] = &step;
        char sym[64];
        snprintf(sym, sizeof(sym), "_syncBridge%d", i);
        CHECK(cga_emit_task_semaphore_bridge(ctx, sym, PLUS, PLUS "Tu", &param,
                                             1, CGA_TY_INT, false, true));
    }
    body[count] = &ret;
    CgaStmt block = {.kind = CGA_STMT_BLOCK, .u.block = {body, count + 1}};
    CgaFuncDesc fn = {.name = "manyTasks", .is_public = true, .is_async = true,
                      .ret_ty = CGA_TY_INT, .body = &block, .nparams = 1, .params = {param}};
    CHECK(cga_emit_func(ctx, &fn));
    CHECK(ctx->npending_sem_tasks == count && ctx->npending_tasks == count);
    CHECK(ctx->ncont_funclets == 1 + count * 2);
}

/* A one-byte optional tag and the two following flags share a word.
 * Use the same captured values in both kinds of closure. */
static void emit_captures(CgaContext *ctx) {
    CgaExpr args[5] = {0};
    CgaExpr call = await_one("_captureSink", "_captureSinkTu", NULL, CGA_TY_INT, true, false);
    CgaStmt ret = {.kind = CGA_STMT_RETURN, .u.ret_expr = &call};
    CgaFuncDesc fn = {.name = "captureTask", .mangled_sym = "_captureTask", .is_public = true,
        .is_async = true, .ret_ty = CGA_TY_INT, .body = &ret, .nparams = 5,
        .params = {{"a", "_", CGA_TY_OPT_INT}, {"b", "_", CGA_TY_BOOL},
                   {"c", "_", CGA_TY_OPT_BOOL}, {"s", "_", CGA_TY_OPT_STRING},
                   {"d", "_", CGA_TY_DATA}}};
    call.u.call.nargs = fn.nparams;
    for (int j = 0; j < fn.nparams; j++) {
        args[j] = (CgaExpr){.kind = CGA_EXPR_VAR, .type = fn.params[j].type,
                            .u.var_name = fn.params[j].name};
        call.u.call.args[j] = &args[j];
        call.u.call.arg_tys[j] = fn.params[j].type;
    }
    CHECK(cga_emit_func(ctx, &fn));
    CHECK(cga_emit_task_semaphore_bridge(ctx, "_captureSync", "_captureSink", "_captureSinkTu",
                                        fn.params, fn.nparams, CGA_TY_INT, false, true));
}

static void emit_async(CgaContext *ctx) {
    emit_wide(ctx);
    CgaTypeKind i = CGA_TY_INT, s = CGA_TY_STRING;
    CgaExpr x = {.kind = CGA_EXPR_VAR, .type = i, .u.var_name = "x"};
    CgaExpr text = {.kind = CGA_EXPR_VAR, .type = s, .u.var_name = "x"};
    CgaExpr plus = await_one(PLUS, PLUS "Tu", &x, i, false, false);
    CgaExpr risky = await_one(RISKY, RISKY "Tu", &plus, i, false, true);
    CgaExpr nested = await_one(PLUS, PLUS "Tu", &risky, i, false, false);
    unary(ctx, "nested", i, true, &nested);

    CgaExpr sync = {.kind = CGA_EXPR_CALL, .type = i, .u.call = {
        .sym = "_$s6Origin7checkedyS2iKF", .ret_ty = CGA_TY_INT,
        .args = {&x}, .arg_tys = {CGA_TY_INT}, .nargs = 1, .is_throwing = true
    }};
    CgaExpr relay = await_one(PLUS, PLUS "Tu", &sync, i, false, false);
    unary(ctx, "relay", i, true, &relay);

    CgaExpr spawned = await_one(RISKY, RISKY "Tu", &x, i, true, true);
    unary(ctx, "spawned", i, true, &spawned);
    CgaExpr guarded = {.kind = CGA_EXPR_TRY_OPT, .type = CGA_TY_OPT_INT, .u.try_inner = &spawned};
    unary(ctx, "guarded", i, false, &guarded);
    CgaExpr nested_task = await_one(RISKY, RISKY "Tu", &risky, i, true, true);
    guarded.u.try_inner = &nested_task;
    unary(ctx, "guardedNested", i, false, &guarded);

    /* The inner expression can throw before the outer synchronous call.
     * Exercise both a suspended argument and a plain x21 error. */
    CgaExpr outer = sync;
    outer.u.call.args[0] = &spawned;
    guarded.u.try_inner = &outer;
    unary(ctx, "guardedArgument", i, false, &guarded);
    outer.u.call.args[0] = &sync;
    CgaStmt checked_ret = {.kind = CGA_STMT_RETURN, .u.ret_expr = &guarded};
    CgaFuncDesc checked_fn = {.name = "syncArgument", .is_public = true,
        .ret_ty = CGA_TY_OPT_INT, .nparams = 1, .params = {{"x", "_", i}}, .body = &checked_ret};
    CHECK(cga_emit_func(ctx, &checked_fn));
    CgaExpr sem = await_one(MAYBE_INT, MAYBE_INT "Tu", &x, CGA_TY_OPT_INT, false, true);
    sem.kind = CGA_EXPR_TASK_SEM_AWAIT;
    guarded.u.try_inner = &sem;
    checked_fn.name = "guardedBridge";
    CHECK(cga_emit_func(ctx, &checked_fn));

    CgaExpr inner = await_one(MIRROR, MIRROR "Tu", &text, s, false, false);
    CgaExpr task = await_one(MIRROR, MIRROR "Tu", &inner, s, true, false);
    unary(ctx, "textTask", s, false, &task);
    CgaExpr maybe = await_one(OPTIONAL, OPTIONAL "Tu", &x, CGA_TY_OPT_INT, true, false);
    unary(ctx, "taskMaybe", i, false, &maybe);
    emit_try_optional(ctx, &x, MAYBE_INT, MAYBE_INT "Tu", CGA_TY_OPT_INT, "tryInt", "taskInt");
    emit_try_optional(ctx, &x, MAYBE_BOOL, MAYBE_BOOL "Tu", CGA_TY_OPT_BOOL, "tryBool", "taskBool");
    emit_try_optional(ctx, &x, MAYBE_TEXT, MAYBE_TEXT "Tu", CGA_TY_OPT_STRING, "tryText", "taskText");
    CgaExpr nothing = await_one(NOTHING, NOTHING "Tu", NULL, CGA_TY_VOID, true, false);
    unary(ctx, "voidTask", CGA_TY_VOID, false, &nothing);

    CgaExpr n = {.kind = CGA_EXPR_VAR, .type = i, .u.var_name = "n"};
    CgaExpr last = await_one(RISKY, RISKY "Tu", &n, i, false, true);
    CgaExpr combine = await_one(COMBINE, COMBINE "Tu", &inner, i, false, false);
    combine.u.call.args[1] = &last;
    combine.u.call.arg_tys[1] = i;
    combine.u.call.nargs = 2;
    CgaStmt both = {.kind = CGA_STMT_RETURN, .u.ret_expr = &combine};
    CgaFuncDesc fn = {
        .name = "combined", .is_async = true, .is_throws = true, .is_public = true,
        .nparams = 2, .params = {{"x", "_", s}, {"n", "_", i}}, .ret_ty = i, .body = &both
    };
    CHECK(cga_emit_func(ctx, &fn));

    CgaExpr fallback = {.kind = CGA_EXPR_INT_LIT, .type = i, .u.int_val = -111};
    CgaStmt run = {.kind = CGA_STMT_RETURN, .u.ret_expr = &spawned};
    CgaStmt recover = {.kind = CGA_STMT_RETURN, .u.ret_expr = &fallback};
    CgaStmt handler = {.kind = CGA_STMT_DO_CATCH, .u.do_catch = {
        .body = &run, .ncatches = 1, .catches = {{.error_idx = -1, .body = &recover}}
    }};
    fn = (CgaFuncDesc){.name = "caught", .is_async = true, .is_public = true,
        .nparams = 1, .params = {{"x", "_", i}}, .ret_ty = i, .body = &handler};
    CHECK(cga_emit_func(ctx, &fn));

    CgaErrorEnumDesc *error = calloc(1, sizeof(*error));
    CHECK(error);
    error->name = "Fault";
    error->is_public = true;
    error->ncases = 2;
    error->cases[0] = (CgaErrorCase){.name = "declined", .has_payload = true, .payload_ty = cg_ty_int()};
    error->cases[1] = (CgaErrorCase){.name = "missing", .decl_index = 1};
    CHECK(cga_register_error_enum(ctx, error) == 0);
    free(error);
    CgaStmt fail = {.kind = CGA_STMT_THROW, .u.throw_stmt = {.payload = &plus}};
    fn.name = "rejected";
    fn.is_throws = true;
    fn.body = &fail;
    CHECK(cga_emit_func(ctx, &fn));
}

static CgActExpr call(const char *symbol, const char *tu, CgActExpr *receiver,
                      CgActExpr *arg, CgActType result, bool throwing) {
    CgActExpr e = {.kind = tu ? CG_ACT_EXPR_AWAIT : CG_ACT_EXPR_CALL, .type = result};
    e.u.call.sym = symbol;
    e.u.call.tu_sym = tu;
    e.u.call.is_async = tu != NULL;
    e.u.call.is_throwing = throwing;
    e.u.call.ret_ty = result;
    e.u.call.receiver = receiver;
    if (arg) {
        e.u.call.args[0] = arg;
        e.u.call.arg_tys[0] = arg->type;
        e.u.call.nargs = 1;
    }
    return e;
}

#define BLOCK(...) { .kind = CG_ACT_STMT_BLOCK, .u.block = { \
    (CgActStmt *[]){__VA_ARGS__}, (int)(sizeof((CgActStmt *[]){__VA_ARGS__}) / sizeof(CgActStmt *)) } }
#define RET(expr) { .kind = CG_ACT_STMT_RETURN, .u.ret_expr = &(expr) }
#define GET(name, ty) { .kind = CG_ACT_EXPR_ASYNC_LET_GET, .type = (ty), .u.var_name = (name) }
#define CHILD(name, expr) { .kind = CG_ACT_STMT_ASYNC_LET, .u.async_let = {(name), (expr).type, &(expr)} }
#define VAR(name, ty) { .kind = CG_ACT_EXPR_VAR, .type = (ty), .u.var_name = (name) }

static CgActFuncDesc function(const char *name, CgActStmt *body, CgActType result,
                              CgActExpr *first, CgActExpr *second) {
    CgActFuncDesc f = {.name = name, .is_public = true, .is_async = true, .ret_ty = result, .body = body};
    if (first) f.params[f.nparams++] = (CgActParam){first->u.var_name, "_", first->type};
    if (second) f.params[f.nparams++] = (CgActParam){second->u.var_name, "_", second->type};
    return f;
}

static void expect_rejected_actor(CgActContext *ctx, CgActActorDesc *a) {
    MeBuilder *m = &ctx->mod->me;
    const int text = ctx->mod->secs.text;
    int actors = ctx->nactors, entries = ctx->nentry_funclets, conts = ctx->ncont_funclets;
    size_t symbols = m->nsyms, bytes = m->secs[text].len, relocs = m->secs[text].nrels;
    CHECK(cg_act_emit_actor(ctx, a) == -1);
    CHECK(ctx->nactors == actors && ctx->nentry_funclets == entries &&
          ctx->ncont_funclets == conts && m->nsyms == symbols && me_ok(m));
    CHECK(m->secs[text].len == bytes && m->secs[text].nrels == relocs);
}

static uint32_t section_word(const MeSec *s, size_t offset) {
    uint32_t word;
    CHECK(offset <= s->len && sizeof(word) <= s->len - offset);
    memcpy(&word, s->data + offset, sizeof(word));
    return word;
}

static void check_table(MeBuilder *m, const char *name, int count) {
    int base = me_find_sym(m, name);
    CHECK(base >= 0 && m->syms[base].sec_off == 0 && m->syms[base].sec_idx >= 0);
    const MeSec *s = &m->secs[m->syms[base].sec_idx];
    CHECK(s->len == (size_t)count * 4 && s->nrels == (size_t)count * 2);
    for (size_t i = 0; i < s->len / 4; ++i) {
        CHECK(section_word(s, 4 * i) == 0u - (uint32_t)(4 * i));
        CHECK(s->rels[2 * i].r_symbolnum == (unsigned)base);
        unsigned target = s->rels[2 * i + 1].r_symbolnum;
        CHECK(target < m->nsyms && m->syms[target].sec_idx >= 0);
    }
}

static void check_capture_descriptors(MeBuilder *m, int adapters) {
    int index = me_find_sym(m, "l_task_cap_0");
    if (index < 0) index = me_find_sym(m, "l_sem_cap_0");
    CHECK(index >= 0 && m->syms[index].sec_idx >= 0);
    const MeSec *s = &m->secs[m->syms[index].sec_idx];
    size_t next = 0;
    for (int i = 0; i < adapters; ++i) {
        uint32_t count = section_word(s, next);
        CHECK(count <= CG_MAX_PARAMS);
        CHECK(section_word(s, next + 4) == 0 && section_word(s, next + 8) == 0);
        next += 12 + 4 * count;
    }
    CHECK(next == s->len);
    CHECK(me_find_sym(m, "_symbolic SiSg") >= 0 && me_find_sym(m, "_symbolic SbSg") >= 0);
    CHECK(me_find_sym(m, "_symbolic SSSg") >= 0 && me_find_sym(m, "l_cga_capture_data") >= 0);
}

static void check_actor_isolation(void) {
    CgModule *mod = calloc(1, sizeof(*mod));
    CgActContext *ctx = calloc(1, sizeof(*ctx));
    CgActActorDesc *a = calloc(1, sizeof(*a));
    CHECK(mod && ctx && a);
    cg_mod_init(mod, "Guards");
    cg_act_init(ctx, mod);
    CgActType i = cg_act_ty(CG_ACT_TY_INT), actor = cg_act_ty_actor(0);
    CgActExpr self = VAR("self", actor), peer = VAR("peer", actor), n = VAR("n", i);
    CgActExpr value = {.kind = CG_ACT_EXPR_FIELD, .type = i, .u.field_name = "value"};
    CgActExpr seed = {.kind = CG_ACT_EXPR_FIELD, .type = i, .u.field_name = "seed"};
    CgActStmt read = RET(value), immutable = RET(seed);
    CgActStmt write = {.kind = CG_ACT_STMT_SET_FIELD, .u.set_field = {"value", &seed}};
    CgActStmt illegal = BLOCK(&write, &immutable);
    a->name = "State";
    a->nfields = 2;
    a->fields[0] = (CgActFieldDesc){.name = "value", .type = i, .is_var = true};
    a->fields[1] = (CgActFieldDesc){.name = "seed", .type = i};
    a->nmethods = 4;
    a->methods[3] = function("read", &read, i, NULL, NULL);
    a->methods[3].is_async = false;
    char sym[CG_SYM_CAP];
    CHECK(cg_act_mangle_func(sym, sizeof(sym), "Guards", "State", &a->methods[3]));
    CgActExpr direct = call(sym, NULL, &self, NULL, i, false);
    CgActExpr cross = call(sym, NULL, &peer, NULL, i, false);
    CgActStmt inline_read = RET(direct), other_read = RET(cross);
    a->methods[0] = function("same", &inline_read, i, NULL, NULL);
    a->methods[1] = function("other", &other_read, i, &peer, NULL);
    a->methods[2] = function("initial", &immutable, i, NULL, NULL);
    a->methods[2].is_nonisolated = true;
    expect_rejected_actor(ctx, a); /* unawaited call on a different instance */
    cross.kind = CG_ACT_EXPR_AWAIT;
    a->methods[0].is_nonisolated = true;
    expect_rejected_actor(ctx, a); /* self without isolation */
    a->methods[0].is_nonisolated = false;
    a->methods[2].body = &read;
    expect_rejected_actor(ctx, a);
    a->methods[2].body = &illegal;
    expect_rejected_actor(ctx, a);
    a->methods[2].body = &immutable;
    a->methods[3].nparams = CG_MAX_PARAMS + 1;
    expect_rejected_actor(ctx, a);
    a->methods[3].nparams = 0;
    char oversized[CG_SYM_CAP + 1];
    memset(oversized, 'x', CG_SYM_CAP);
    oversized[CG_SYM_CAP] = 0;
    a->fields[0].name = oversized;
    expect_rejected_actor(ctx, a);
    a->fields[0].name = "value";

    CgActStmt local = {.kind = CG_ACT_STMT_VAR, .u.var_decl = {"tmp", i, &seed}};
    CgActStmt *locals[CG_ACT_MAX_LOCALS + 1];
    for (int j = 0; j <= CG_ACT_MAX_LOCALS; j++) locals[j] = &local;
    CgActStmt crowded = {.kind = CG_ACT_STMT_BLOCK, .u.block = {locals, CG_ACT_MAX_LOCALS + 1}};
    a->methods[3].body = &crowded;
    expect_rejected_actor(ctx, a);
    /* Force a late stack-frame overflow after resolving an import. */
    int ref = me_undef(&mod->me, sym);
    CgActExpr sum = {.kind = CG_ACT_EXPR_BINOP, .type = i, .u.binop = {CG_ACT_OP_ADD, &seed, &seed}};
    CgActStmt discard = {.kind = CG_ACT_STMT_EXPR, .u.expr = &sum};
    CgActStmt *items[513];
    for (int j = 0; j < 513; j++) items[j] = &discard;
    CgActStmt huge = {.kind = CG_ACT_STMT_BLOCK, .u.block = {items, 513}};
    a->methods[3].body = &huge;
    expect_rejected_actor(ctx, a);
    CHECK(me_find_sym(&mod->me, sym) == ref && mod->me.syms[ref].sec_idx == -1);
    a->methods[3].body = &read;
    CHECK(cg_act_emit_actor(ctx, a) == 0);
    CHECK(mod->me.syms[ref].sec_idx == mod->secs.text);

    CgActExpr setter = call(ctx->actors[0].fields[0].vs_sym, NULL, &peer, &n,
                            cg_act_ty(CG_ACT_TY_VOID), false);
    setter.kind = CG_ACT_EXPR_AWAIT;
    CgActStmt mutate = {.kind = CG_ACT_STMT_EXPR, .u.expr = &setter};
    CgActFuncDesc invalid = function("mutate", &mutate, setter.type, &peer, &n);
    size_t symbols = mod->me.nsyms;
    CHECK(!cg_act_emit_func(ctx, &invalid) && mod->me.nsyms == symbols);
    CgActExpr fake = {.kind = CG_ACT_EXPR_BINOP, .type = actor, .u.binop = {CG_ACT_OP_ADD, &n, &n}};
    CgActStmt forged = RET(fake);
    invalid = function("forged", &forged, actor, &n, NULL);
    CHECK(!cg_act_emit_func(ctx, &invalid) && mod->me.nsyms == symbols);
    CgActExpr literal = {.kind = CG_ACT_EXPR_STRING_LIT, .type = cg_act_ty(CG_ACT_TY_STRING),
                         .u.str_val = {"text", 4}};
    fake = (CgActExpr){.kind = CG_ACT_EXPR_STR_COUNT, .type = actor, .u.unary = &literal};
    CHECK(!cg_act_emit_func(ctx, &invalid) && mod->me.nsyms == symbols);

    CgActExpr inc = call(PLUS, PLUS "Tu", NULL, &n, i, false);
    CgActStmt result = RET(inc);
    CgActFuncDesc f = function("badCapture", &result, i, &n, NULL);
    size_t before = mod->me.nsyms;
    inc.u.call.arg_tys[0] = cg_act_ty((CgActTypeKind)99);
    CHECK(!cg_act_emit_func(ctx, &f) && mod->me.nsyms == before);
    inc.u.call.arg_tys[0] = i;

    /* Exercise all three metadata vectors past their former limits. */
    int entries = ctx->nentry_funclets, returns = ctx->nret_funclets, conts = ctx->ncont_funclets;
    const int count = 513;
    for (int j = 0; j < count; j++) {
        char name[32];
        snprintf(name, sizeof(name), "forward%d", j);
        f.name = name;
        CHECK(cg_act_emit_func(ctx, &f));
    }
    CHECK(ctx->nentry_funclets == entries + count && ctx->nret_funclets == returns + count);
    CHECK(ctx->ncont_funclets == conts + 2 * count);
    cg_act_finalize(ctx);
    int sec = me_sec(&mod->me, "__TEXT", "__swift_as_ret", 2, S_COALESCED);
    CHECK(sec >= 0 && mod->me.secs[sec].len == (size_t)ctx->nret_funclets * 4 && me_ok(&mod->me));
    CgaContext *async = calloc(1, sizeof(*async));
    CHECK(async);
    cga_init(async, mod);
    emit_wide(async);
    cga_finalize(async);
    check_table(&mod->me, "___swift_async_entry_functlets", ctx->nentry_funclets + async->nentry_funclets);
    check_table(&mod->me, "___swift_async_ret_functlets", ctx->nret_funclets + async->nret_funclets);
    check_table(&mod->me, "___swift_async_cont_functlets", ctx->ncont_funclets + async->ncont_funclets);
    cga_free(async);
    free(async);
    cg_act_free(ctx);
    cg_mod_free(mod);
    free(a);
    free(ctx);
    free(mod);
}

static void emit_actors(CgActContext *ctx) {
    const CgActType i = cg_act_ty(CG_ACT_TY_INT), b = cg_act_ty(CG_ACT_TY_BOOL);
    const CgActType str = cg_act_ty(CG_ACT_TY_STRING), counter = cg_act_ty_actor(0);
    CgActExpr n = VAR("n", i), self = VAR("self", counter), other = VAR("other", counter);
    CgActExpr peer = VAR("peer", cg_act_ty_actor(-1));
    CgActExpr v = {.kind = CG_ACT_EXPR_FIELD, .type = i, .u.field_name = "value"};
    CgActExpr sum = {.kind = CG_ACT_EXPR_BINOP, .type = i, .u.binop = {CG_ACT_OP_ADD, &v, &n}};
    CgActStmt set = {.kind = CG_ACT_STMT_SET_FIELD, .u.set_field = {"value", &sum}};
    CgActStmt read = RET(v), add = BLOCK(&set, &read);
    CgActActorDesc *a = calloc(1, sizeof(*a));
    CHECK(a);
    a->name = "Counter";
    a->is_public = true;
    a->fields[0] = (CgActFieldDesc){.name = "value", .type = i, .is_var = true};
    a->fields[1] = (CgActFieldDesc){.name = "flag", .type = b, .is_var = true};
    a->fields[2] = (CgActFieldDesc){.name = "mark", .type = b, .is_var = true};
    a->fields[3] = (CgActFieldDesc){.name = "label", .type = str, .is_var = true};
    a->nfields = 4;
    a->methods[0] = function("add", &add, i, &n, NULL);
    a->methods[1] = function("read", &read, i, NULL, NULL);

    /* Assert isolation inside the method immediately after crossing back. */
    CgActExpr check = call("_checkOwner", NULL, NULL, &self, i, false);
    CgActStmt assert_owner = {.kind = CG_ACT_STMT_EXPR, .u.expr = &check};
    CgActExpr updated = call(UPDATE, UPDATE "Tu", &peer, &n, i, true);
    CgActStmt save = {.kind = CG_ACT_STMT_VAR, .u.var_decl = {"r", i, &updated}};
    CgActExpr r = VAR("r", i);
    CgActStmt ret_r = RET(r), cross = BLOCK(&save, &assert_owner, &ret_r);
    a->methods[2] = function("cross", &cross, i, &peer, &n);
    a->methods[2].is_throws = true;
    a->methods[2].mangled_sym = "_$s4Flow7CounterC5crossySi6Origin4PeerC_SitYaKF";

    CgActExpr direct = call("_$s6Origin4PeerC8syncReadSiyF", NULL, &peer, NULL, i, false);
    direct.kind = CG_ACT_EXPR_AWAIT;
    CgActStmt peek = {.kind = CG_ACT_STMT_VAR, .u.var_decl = {"r", i, &direct}};
    CgActStmt inspect = BLOCK(&peek, &assert_owner, &ret_r);
    a->methods[3] = function("inspect", &inspect, i, &peer, NULL);
    a->methods[3].mangled_sym = "_$s4Flow7CounterC7inspectySi6Origin4PeerCYaF";

    CgActExpr deposit = call(ADD, ADD "Tu", &other, &n, i, false);
    CgActStmt first = CHILD("a", deposit), second = CHILD("b", deposit);
    CgActExpr get_a = GET("a", i), get_b = GET("b", i);
    CgActStmt wait_a = {.kind = CG_ACT_STMT_EXPR, .u.expr = &get_a};
    CgActStmt wait_b = {.kind = CG_ACT_STMT_EXPR, .u.expr = &get_b};
    CgActStmt children = BLOCK(&first, &second, &wait_a, &wait_b, &assert_owner, &read);
    a->methods[4] = function("children", &children, i, &other, &n);

    CgActExpr code = {.kind = CG_ACT_EXPR_INT_LIT, .type = i, .u.int_val = 71};
    CgActStmt ret_code = RET(code);
    a->methods[5] = function("code", &ret_code, i, NULL, NULL);
    a->methods[5].is_async = false;
    a->methods[5].is_nonisolated = true;
    CgActExpr inc = call(PLUS, PLUS "Tu", NULL, &n, i, false);
    CgActStmt ret_inc = RET(inc);
    a->methods[6] = function("plain", &ret_inc, i, &n, NULL);
    a->methods[6].is_nonisolated = true;
    CgActExpr invoke = call("_$s4Flow7CounterC4codeSiyF", NULL, &other, NULL, i, false);
    CgActStmt ret_call = RET(invoke);
    a->methods[7] = function("calling", &ret_call, i, &other, NULL);
    a->nmethods = 8;
    CHECK(cg_act_emit_actor(ctx, a) == 0);
    CHECK(ctx->actors[0].fields[2].offset == 121 && ctx->actors[0].fields[3].offset == 128);
    memset(a, 0, sizeof(*a));
    a->name = "Box";
    a->is_public = true;
    a->fields[0] = (CgActFieldDesc){.name = "seed", .type = i, .is_var = true};
    a->nfields = 1;
    CHECK(cg_act_emit_actor(ctx, a) == 1);
    CHECK(me_find_sym(&ctx->mod->me, "_$s4Flow3BoxC4seedACSi_tcfCTq") >= 0);
    CHECK(me_find_sym(&ctx->mod->me, ADD "Tq") >= 0);
    free(a);

    CgActExpr triple = call(RISKY, RISKY "Tu", NULL, &n, i, true);
    CgActStmt one = CHILD("a", inc), two = CHILD("b", triple);
    CgActExpr total = {.kind = CG_ACT_EXPR_BINOP, .type = i, .u.binop = {CG_ACT_OP_ADD, &get_a, &get_b}};
    CgActStmt ret_total = RET(total), pair = BLOCK(&one, &two, &ret_total);
    CgActFuncDesc f = function("pair", &pair, i, &n, NULL);
    f.is_throws = true;
    CHECK(cg_act_emit_func(ctx, &f));

    CgActExpr zero = {.kind = CG_ACT_EXPR_INT_LIT, .type = i};
    CgActExpr positive = {.kind = CG_ACT_EXPR_BINOP, .type = b, .u.binop = {CG_ACT_OP_GT, &n, &zero}};
    CgActStmt ret_zero = RET(zero), stop = {.kind = CG_ACT_STMT_IF, .u.if_stmt = {&positive, &ret_zero, NULL}};
    CgActStmt inner = BLOCK(&one, &wait_a), scoped = BLOCK(&stop, &inner, &ret_inc);
    f = function("scoped", &scoped, i, &n, NULL);
    CHECK(cg_act_emit_func(ctx, &f));

    /* Late child slots exceed both immediate address ranges. Keep the
     * first and last live simultaneously while others finish on return. */
    {
        enum { scopes = 44, children = 12 };
        CgActStmt *sequence[scopes + children + 1], decls[children];
        char names[children][16];
        for (int j = 0; j < scopes; ++j) sequence[j] = &inner;
        for (int j = 0; j < children; ++j) {
            snprintf(names[j], sizeof(names[j]), "child%d", j);
            decls[j] = (CgActStmt)CHILD(names[j], inc);
            sequence[scopes + j] = &decls[j];
        }
        CgActExpr first = GET(names[0], i), last = GET(names[children - 1], i);
        CgActExpr sum = {.kind = CG_ACT_EXPR_BINOP, .type = i, .u.binop = {CG_ACT_OP_ADD, &first, &last}};
        CgActStmt done = RET(sum);
        sequence[scopes + children] = &done;
        CgActStmt many = {.kind = CG_ACT_STMT_BLOCK, .u.block = {sequence, scopes + children + 1}};
        f = function("children", &many, i, &n, NULL);
        CHECK(cg_act_emit_func(ctx, &f));
    }

    /* Reusing a child declaration in a nested scope must preserve the
     * outer value after the inner task has finished. */
    CgActExpr high = {.kind = CG_ACT_EXPR_INT_LIT, .type = i, .u.int_val = 100};
    CgActExpr saved = VAR("saved", i);
    CgActStmt init_saved = {.kind = CG_ACT_STMT_VAR, .u.var_decl = {"saved", i, &zero}};
    CgActStmt shadow_n = {.kind = CG_ACT_STMT_VAR, .u.var_decl = {"n", i, &high}};
    CgActStmt remember = {.kind = CG_ACT_STMT_ASSIGN, .u.assign = {"saved", &get_a}};
    CgActStmt nested_a = BLOCK(&shadow_n, &one, &remember);
    CgActExpr both = {.kind = CG_ACT_EXPR_BINOP, .type = i, .u.binop = {CG_ACT_OP_ADD, &saved, &get_a}};
    CgActStmt ret_both = RET(both), shadowed = BLOCK(&init_saved, &one, &wait_a, &nested_a, &ret_both);
    f = function("shadowed", &shadowed, i, &n, NULL);
    CHECK(cg_act_emit_func(ctx, &f));

    CgActExpr text = VAR("text", str);
    CgActExpr mirror = call(MIRROR, MIRROR "Tu", NULL, &text, str, false);
    CgActExpr result = GET("textChild", str);
    CgActStmt child = CHILD("textChild", mirror), ret_text = RET(result);
    CgActStmt read_text = {.kind = CG_ACT_STMT_EXPR, .u.expr = &result};
    CgActStmt child_text = BLOCK(&child, &read_text, &read_text, &ret_text);
    f = function("childText", &child_text, str, &text, NULL);
    CHECK(cg_act_emit_func(ctx, &f));

    CgActExpr group = {.kind = CG_ACT_EXPR_TASK_GROUP, .type = i,
        .u.task_group = {.count_expr = &n, .child_sym = PLUS, .child_tu_sym = PLUS "Tu"}};
    CgActStmt ret_group = RET(group);
    f = function("grouped", &ret_group, i, &n, NULL);
    CHECK(cg_act_emit_func(ctx, &f));

    CgActExpr current = {.kind = CG_ACT_EXPR_IS_MAIN_THREAD, .type = b};
    CgActStmt on_main = RET(current);
    CgActStmt awaited = {.kind = CG_ACT_STMT_EXPR, .u.expr = &inc};
    CgActStmt main_check = BLOCK(&awaited, &one, &wait_a, &on_main);
    f = function("mainCheck", &main_check, b, &n, NULL);
    f.is_main_actor = true;
    CHECK(cg_act_emit_func(ctx, &f));
}

static const char origin_source[] =
    "public enum Failure: Error { case negative(Int) }\n"
    "@inline(never) public func plus(_ n: Int) async -> Int {\n"
    "    await Task.yield()\n"
    "    return n + 1\n"
    "}\n"
    "@inline(never) public func risky(_ n: Int) async throws -> Int {\n"
    "    await Task.yield()\n"
    "    if n < 0 { throw Failure.negative(n) }\n"
    "    return n * 3\n"
    "}\n"
    "public func checked(_ n: Int) throws -> Int {\n"
    "    if n < 0 { throw Failure.negative(n) }\n"
    "    return n\n"
    "}\n"
    "public func mirror(_ s: String) async -> String {\n"
    "    await Task.yield()\n"
    "    return s + \"!\"\n"
    "}\n"
    "public func combine(_ text: String, _ n: Int) async -> Int { text.count + n }\n"
    "public func nothing() async { await Task.yield() }\n"
    "public func optional(_ n: Int) async -> Int? { n < 0 ? nil : n }\n"
    "public func maybeInt(_ n: Int) async throws -> Int? {\n"
    "    await Task.yield()\n"
    "    if n < -1 { throw Failure.negative(n) }\n"
    "    return n < 0 ? nil : n\n"
    "}\n"
    "public func maybeBool(_ n: Int) async throws -> Bool? {\n"
    "    try await maybeInt(n).map { $0 != 0 }\n"
    "}\n"
    "public func maybeText(_ n: Int) async throws -> String? {\n"
    "    try await maybeInt(n).map { String(repeating: \"heap\", count: $0 * 16) }\n"
    "}\n"
    "public actor Peer {\n"
    "    var state = 0\n"
    "    public init() {}\n"
    "    public func update(_ n: Int) async throws -> Int {\n"
    "        let v = try await risky(n)\n"
    "        preconditionIsolated()\n"
    "        state += v\n"
    "        return state\n"
    "    }\n"
    "    public func syncRead() -> Int {\n"
    "        preconditionIsolated()\n"
    "        return state\n"
    "    }\n"
    "}\n"
    "public func pack(_ a: Int, _ b: Int, _ c: Int, _ d: Int, _ e: Int, _ f: Int, _ g: Int,\n"
    "                 _ h: String, _ i: Bool, _ j: Bool, _ k: Int, _ l: Int?, _ m: Bool) async -> Int {\n"
    "    await Task.yield()\n"
    "    let first = a + b + c + d + e + f + g\n"
    "    return first + h.count + k + (i ? 1 : 0) + (j ? 2 : 0) + (l ?? 0) + (m ? 4 : 0)\n"
    "}\n";

static const char flow_source[] =
    "import Origin\n"
    "public enum Fault: Error { case declined(Int), missing }\n"
    "public func manyTasks(_ x: Int) async -> Int { fatalError() }\n"
    "public func nested(_ n: Int) async throws -> Int { fatalError() }\n"
    "public func relay(_ n: Int) async throws -> Int { fatalError() }\n"
    "public func caught(_ n: Int) async -> Int { fatalError() }\n"
    "public func rejected(_ n: Int) async throws -> Int { fatalError() }\n"
    "public func spawned(_ n: Int) async throws -> Int { fatalError() }\n"
    "public func guardedNested(_ n: Int) async -> Int? { fatalError() }\n"
    "public func guardedArgument(_ n: Int) async -> Int? { fatalError() }\n"
    "public func syncArgument(_ n: Int) -> Int? { fatalError() }\n"
    "public func guardedBridge(_ n: Int) -> Int? { fatalError() }\n"
    "public func guarded(_ n: Int) async -> Int? { fatalError() }\n"
    "public func textTask(_ s: String) async -> String { fatalError() }\n"
    "public func taskMaybe(_ n: Int) async -> Int? { fatalError() }\n"
    "public func tryInt(_ n: Int) async -> Int? { fatalError() }\n"
    "public func taskInt(_ n: Int) async -> Int? { fatalError() }\n"
    "public func tryBool(_ n: Int) async -> Bool? { fatalError() }\n"
    "public func taskBool(_ n: Int) async -> Bool? { fatalError() }\n"
    "public func tryText(_ n: Int) async -> String? { fatalError() }\n"
    "public func taskText(_ n: Int) async -> String? { fatalError() }\n"
    "public func voidTask() async { fatalError() }\n"
    "public func combined(_ s: String, _ n: Int) async throws -> Int { fatalError() }\n"
    "public func pair(_ n: Int) async throws -> Int { fatalError() }\n"
    "public func children(_ n: Int) async -> Int { fatalError() }\n"
    "public func shadowed(_ n: Int) async -> Int { fatalError() }\n"
    "public func scoped(_ n: Int) async -> Int { fatalError() }\n"
    "public func childText(_ s: String) async -> String { fatalError() }\n"
    "public func grouped(_ n: Int) async -> Int { fatalError() }\n"
    "@MainActor public func mainCheck(_ n: Int) async -> Bool { fatalError() }\n"
    "public actor Counter {\n"
    "    public var value: Int\n"
    "    public var flag: Bool\n"
    "    public var mark: Bool\n"
    "    public var label: String\n"
    "    public init(value: Int, flag: Bool, mark: Bool, label: String) { fatalError() }\n"
    "    public func add(_ n: Int) async -> Int { fatalError() }\n"
    "    public func read() async -> Int { fatalError() }\n"
    "    public func cross(_ peer: Peer, _ n: Int) async throws -> Int { fatalError() }\n"
    "    public func inspect(_ peer: Peer) async -> Int { fatalError() }\n"
    "    public func children(_ other: Counter, _ n: Int) async -> Int { fatalError() }\n"
    "    public nonisolated func code() -> Int { fatalError() }\n"
    "    public nonisolated func plain(_ n: Int) async -> Int { fatalError() }\n"
    "    public func calling(_ other: Counter) async -> Int { fatalError() }\n"
    "}\n"
    "public func wide(_ a: Int, _ b: Int, _ c: Int, _ d: Int, _ e: Int, _ f: Int, _ g: Int,\n"
    "                 _ h: String, _ i: Bool, _ j: Bool, _ k: Int, _ l: Int?, _ m: Bool) async -> Int { fatalError() }\n"
    "public func wideTask(_ a: Int, _ b: Int, _ c: Int, _ d: Int, _ e: Int, _ f: Int, _ g: Int,\n"
    "                 _ h: String, _ i: Bool, _ j: Bool, _ k: Int, _ l: Int?, _ m: Bool) async -> Int { fatalError() }\n"
    "public actor Box {\n"
    "    public var seed: Int\n"
    "    public init(seed: Int) { fatalError() }\n"
    "}\n";

static const char client_source[] =
    "import Flow\n"
    "import Origin\n"
    "import Foundation\n"
    "@_silgen_name(\"captureTask\") func captureTask(_ a: Int?, _ b: Bool, _ c: Bool?, "
    "_ s: String?, _ d: Data) async -> Int\n"
    "@_silgen_name(\"captureSync\") func captureSync(_ a: Int?, _ b: Bool, _ c: Bool?, "
    "_ s: String?, _ d: Data) -> Int\n"
    "@_silgen_name(\"captureSink\") public func captureSink(_ a: Int?, _ b: Bool, _ c: Bool?, "
    "_ s: String?, _ d: Data) async -> Int {\n"
    "    await Task.yield()\n"
    "    let v = (a ?? -1) + (b ? 10 : 0) + (c == nil ? 100 : (c == true ? 20 : 0))\n"
    "    return v + (s?.count ?? 0) + d.count + Int(d.first ?? 0)\n"
    "}\n"
    "@_silgen_name(\"bridge_tryInt\") func bridgeInt(_ n: Int) throws -> Int?\n"
    "@_silgen_name(\"wrap_tryInt\") func wrapInt(_ n: Int) -> Int?\n"
    "@_silgen_name(\"wrap_tryBool\") func wrapBool(_ n: Int) -> Bool?\n"
    "@_silgen_name(\"wrap_tryText\") func wrapText(_ n: Int) -> String?\n"
    "@_silgen_name(\"syncBridge256\") func syncBridge(_ x: Int) -> Int\n"
    "@_silgen_name(\"checkOwner\") public func checkOwner(_ owner: Counter) -> Int {\n"
    "    owner.preconditionIsolated()\n"
    "    return 1\n"
    "}\n"
    "func check(_ condition: Bool, _ line: Int = #line) {\n"
    "    if !condition { fatalError(\"failure on line \\(line)\") }\n"
    "}\n"
    "@MainActor func expectFailure(_ expected: Int, _ action: () async throws -> Int) async {\n"
    "    do {\n"
    "        _ = try await action()\n"
    "        fatalError(\"missing error\")\n"
    "    } catch Failure.negative(let n) { check(n == expected) }\n"
    "    catch { fatalError(\"unexpected error\") }\n"
    "}\n"
    "@main struct Runner {\n"
    "    static func main() async throws {\n"
    "        check(syncBridge(6) == 7)\n"
    "        check(await manyTasks(3) == 260)\n"
    "        check(try await nested(4) == 16)\n"
    "        await expectFailure(-3) { try await nested(-4) }\n"
    "        check(try await relay(6) == 7)\n"
    "        await expectFailure(-4) { try await relay(-4) }\n"
    "        do {\n"
    "            _ = try await rejected(17)\n"
    "            fatalError(\"did not throw\")\n"
    "        } catch Fault.declined(let n) { check(n == 18) }\n"
    "        check(try await spawned(4) == 12)\n"
    "        await expectFailure(-7) { try await spawned(-7) }\n"
    "        check(await caught(-3) == -111)\n"
    "        check(await caught(4) == 12)\n"
    "        check(await guarded(3) == 9)\n"
    "        check(await guarded(-3) == nil)\n"
    "        check(await guardedNested(2) == 27)\n"
    "        check(await guardedNested(-4) == nil)\n"
    "        check(await guardedArgument(7) == 21)\n"
    "        check(await guardedArgument(-4) == nil)\n"
    "        check(syncArgument(7) == 7)\n"
    "        check(syncArgument(-4) == nil)\n"
    "        check(await taskMaybe(-2) == nil)\n"
    "        check(await taskMaybe(2) == 2)\n"
    "        await expectFailure(-23) { try bridgeInt(-23) ?? 0 }\n"
    "        for n in [-1, 0, 7, -2] {\n"
    "            let i: Int? = n < 0 ? nil : n\n"
    "            let b: Bool? = n < 0 ? nil : n != 0\n"
    "            let s: String? = n < 0 ? nil : String(repeating: \"heap\", count: n * 16)\n"
    "            check(wrapInt(n) == i)\n"
    "            check(guardedBridge(n) == i)\n"
    "            check(wrapBool(n) == b)\n"
    "            check(wrapText(n) == s)\n"
    "            check(await tryInt(n) == i)\n"
    "            check(await taskInt(n) == i)\n"
    "            check(await tryBool(n) == b)\n"
    "            check(await taskBool(n) == b)\n"
    "            check(await tryText(n) == s)\n"
    "            check(await taskText(n) == s)\n"
    "        }\n"
    "        await voidTask()\n"
    "        let text = String(repeating: \"heap\", count: 90)\n"
    "        let bytes = Data(repeating: 19, count: 512)\n"
    "        check(await captureTask(7, true, nil, text, bytes) == 1008)\n"
    "        check(captureSync(nil, false, true, text, bytes) == 910)\n"
    "        check(await captureTask(nil, false, false, nil, Data([5])) == 5)\n"
    "        check(captureSync(0, true, nil, nil, Data()) == 110)\n"
    "        check(await wide(1, 2, 3, 4, 5, 6, 7, text, true, false, 8, 9, true) == text.count + 50)\n"
    "        check(await wideTask(1, 2, 3, 4, 5, 6, 7, text, false, true, 8, nil, false) == text.count + 38)\n"
    "        check(await textTask(text) == text + \"!!\")\n"
    "        check(try await combined(text, 5) == text.count + 16)\n"
    "        await expectFailure(-5) { try await combined(text, -5) }\n"
    "        check(try await pair(5) == 21)\n"
    "        await expectFailure(-9) { try await pair(-9) }\n"
    "        check(await shadowed(5) == 107)\n"
    "        check(await children(20) == 42)\n"
    "        check(await scoped(2) == 0)\n"
    "        check(await scoped(-3) == -2)\n"
    "        check(await childText(text) == text + \"!\")\n"
    "        check(await grouped(0) == 0)\n"
    "        check(await grouped(8) == 36)\n"
    "        check(await mainCheck(3))\n"
    "        weak var released: Box?\n"
    "        do {\n"
    "            let ephemeral = Box(seed: 42)\n"
    "            released = ephemeral\n"
    "            check(await ephemeral.seed == 42)\n"
    "        }\n"
    "        check(released == nil)\n"
    "        let c = Counter(value: 3, flag: true, mark: false, label: text)\n"
    "        let d = Counter(value: 1, flag: false, mark: true, label: text)\n"
    "        let peer = Peer()\n"
    "        check(c.code() == 71)\n"
    "        check(await c.flag)\n"
    "        check(await c.mark == false)\n"
    "        check(await c.label == text)\n"
    "        check(await c.plain(11) == 12)\n"
    "        check(await c.calling(d) == 71)\n"
    "        check(await c.add(4) == 7)\n"
    "        check(try await c.cross(peer, 5) == 15)\n"
    "        await expectFailure(-2) { try await c.cross(peer, -2) }\n"
    "        check(await c.inspect(peer) == 15)\n"
    "        check(await c.children(d, 5) == 7)\n"
    "        check(await d.read() == 11)\n"
    "        await withTaskGroup(of: Void.self) { group in\n"
    "            for _ in 0..<128 { group.addTask { _ = await c.add(1) } }\n"
    "        }\n"
    "        check(await c.read() == 135)\n"
    "        print(\"OK: bidirectional async, throws, tasks, structured children and actor isolation\")\n"
    "    }\n"
    "}\n";

static void write_file(const char *path, const char *content) {
    FILE *f = fopen(path, "w");
    CHECK(f);
    CHECK(fputs(content, f) >= 0);
    CHECK(fclose(f) == 0);
}

static void generate(void) {
    check_actor_isolation();
    CgModule *mod = calloc(1, sizeof(*mod));
    CgaContext *async = calloc(1, sizeof(*async));
    CgActContext *actors = calloc(1, sizeof(*actors));
    CHECK(mod && async && actors);
    cg_mod_init(mod, "Flow");
    cga_init(async, mod);
    cg_act_init(actors, mod);
    emit_many_tasks(async);
    emit_async(async);
    emit_captures(async);
    emit_actors(actors);
    int adapters = async->npending_tasks + async->npending_sem_tasks;
    int entries = async->nentry_funclets, returns = async->nret_funclets;
    int continuations = async->ncont_funclets;
    cga_finalize(async);
    CHECK(async->nentry_funclets == entries + adapters);
    CHECK(async->nret_funclets == returns + adapters);
    CHECK(async->ncont_funclets == continuations + adapters);
    cg_act_finalize(actors);
    check_table(&mod->me, "___swift_async_entry_functlets", actors->nentry_funclets + async->nentry_funclets);
    check_table(&mod->me, "___swift_async_ret_functlets", actors->nret_funclets + async->nret_funclets);
    check_table(&mod->me, "___swift_async_cont_functlets", actors->ncont_funclets + async->ncont_funclets);
    check_capture_descriptors(&mod->me, adapters);
    CHECK(async->nentry_funclets && async->ncont_funclets && async->nret_funclets);
    CHECK(actors->nentry_funclets && actors->ncont_funclets && actors->nret_funclets);
    CHECK(me_find_sym(&mod->me, "_$s4Flow6nestedyS2iYaKF.0") >= 0);
    CHECK(me_find_sym(&mod->me, "_$s4Flow6nestedyS2iYaKF.1") >= 0);
    CHECK(me_find_sym(&mod->me, ADD ".0") >= 0);
    CHECK(cg_mod_write_obj(mod, "Flow.o", CG_PLAT_MACOS));
    cga_free(async);
    cg_act_free(actors);
    cg_mod_free(mod);
    free(async);
    free(actors);
    free(mod);
    write_file("Origin.swift", origin_source);
    write_file("Flow.swift", flow_source);
    write_file("Client.swift", client_source);
}

int main(int argc, char **argv) {
    if (argc == 3 && strcmp(argv[1], "--emit") == 0) {
        CHECK(chdir(argv[2]) == 0);
        generate();
        return 0;
    }
    CHECK(argc == 1);
    char dir[] = "/tmp/ext-async.XXXXXX";
    CHECK(mkdtemp(dir));
    CHECK(chdir(dir) == 0);
    generate();
    CHECK(system("timeout 5 swiftc -parse-as-library -swift-version 6 -warnings-as-errors "
                 "-emit-module -emit-object -module-name Origin Origin.swift -o Origin.o") == 0);
    CHECK(system("timeout 5 swiftc -parse-as-library -swift-version 6 -warnings-as-errors "
                 "-I. -emit-module -module-name Flow Flow.swift") == 0);
    CHECK(system("timeout 5 swiftc -parse-as-library -swift-version 6 -warnings-as-errors "
                 "-I. Client.swift Flow.o Origin.o -o run") == 0);
    CHECK(system("timeout 5 ./run") == 0);
    CHECK(system("timeout 5 leaks -quiet -atExit -- ./run") == 0);
    const char *files[] = {"Origin.swift", "Origin.swiftdoc", "Origin.swiftmodule",
        "Origin.swiftsourceinfo", "Origin.abi.json", "Origin.o", "Flow.swift", "Flow.o",
        "Flow.swiftmodule", "Flow.swiftdoc", "Flow.swiftsourceinfo", "Flow.abi.json",
        "Client.swift", "run"};
    for (size_t i = 0; i < sizeof(files) / sizeof(files[0]); i++) (void)unlink(files[i]);
    CHECK(chdir("/") == 0);
    CHECK(rmdir(dir) == 0);
    return 0;
}
