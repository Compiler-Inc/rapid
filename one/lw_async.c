/*
 * lw_async.c: `await`, and how a program with an async `main` starts.
 */
#include "lw_isolation.h"

/* Proposed for lw.h (REVIEW_BUILDERS.md, P17); the line goes when it is there. */
bool lw_bind_params(LwFn *f, const TtBody *body);

/* Waiting is part of the calls and reads inside. */
bool lw_expr_await(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) { return lw_expr(f, e->as.unary, want, out); }

/* ---- async main ----
 * The task runs `async_Main`, which calls the program and leaves the process; `main` makes the task, runs its first
 * right away and then serves the main queue for good. */

static bool refuse(LwFn *f, OneWhy why, const char *what) {
    return lw_refuse(f, why, ONE_CAP_ASYNC, f->b.loc, "%s", what);
}

/* `$main` of the type, which lw_main.c has just made: it calls the main function that the checker would choose. */
static const Dcl *entry_of(const IrModule *m, const Dcl *type) {
    for (uint32_t i = m->funcs.count; i-- > 0;) {
        const Dcl *d = m->funcs.items[i]->decl;
        if (d && d->parent == type && d->kind == DCL_FUNC && sv_eq_cstr(d->name, "$main")) return d;
    }
    return NULL;
}

static IrSlotTy slot(const Ty *ty, IrConv conv) { return (IrSlotTy){.ty = ty, .conv = conv}; }

/* A function of the runtime, with the machine types that it has in C. */
static IrFunc *runtime_func(LwFn *f, const char *name, IrRep rep, const IrSlotTy *params, uint32_t count) {
    const IrSig sig = {.rep = rep, .params = params, .param_count = count};
    return ir_func(f->m, name, IR_EXTERNAL, ir_sig(f->cx, &sig), NULL);
}

static bool call_runtime(LwFn *f, const char *name, IrRep rep, IrValue *const *args, uint32_t count) {
    IrSlotTy params[2];
    for (uint32_t i = 0; i < count; i++) params[i] = slot(args[i]->ty, IR_IN_TRIVIAL);
    IrFunc *func = runtime_func(f, name, rep, params, count);
    if (func) irb_apply(&f->b, irb_func_ref(&f->b, func), NULL, args, count, 0);
    return func != NULL;
}

/* The program may call `exit` too, and then the function is there with the number type of the library. */
static bool exit_process(LwFn *f) {
    IrValue *zero = irb_int(&f->b, ty_builtin(f->cx, "Int32"), 0);
    IrFunc *func = ir_find_func(f->m, "exit");
    if (func) {
        const IrSig *sig = func->sig;
        if (sig->rep != IR_REP_C || sig->param_count != 1) return refuse(f, ONE_WHY_UNKNOWN, "`exit` is another function here");
        if (sig->params[0].ty != zero->ty) zero = irb_struct(&f->b, sig->params[0].ty, &zero, 1);
        irb_apply(&f->b, irb_func_ref(&f->b, func), NULL, &zero, 1, 0);
    } else if (!call_runtime(f, "exit", IR_REP_C, &zero, 1)) {
        return false;
    }
    irb_unreachable(&f->b);
    return true;
}

static bool call_entry(LwFn *f, const Dcl *type, const Dcl *entry) {
    TtExpr *self = tt_expr(f->cx, TT_E_TYPE, ty_metatype(f->cx, dcl_self_type(f->cx, type)), f->b.loc);
    LwVal metatype, nothing;
    return lw_expr(f, self, lw_want(LW_ANY), &metatype) &&
           lw_call_decl(f, entry, NULL, &metatype, 1, lw_want(LW_IGNORE), &nothing) &&
           (!irb_reachable(&f->b) || exit_process(f));
}

/* What the program does: the main function of a type, or the statements of a main file. */
typedef struct Program {
    const Dcl *type, *entry;
    const TtBody *top;
    LwTopStatement *statement;
} Program;

static bool run_statements(LwFn *f, const Program *p) {
    if (!lw_bind_params(f, p->top)) return false;
    lw_hop_back(f);
    for (uint32_t i = 0; i < p->top->stmt_count; i++) if (!p->statement(f, p->top->stmts[i])) return false;
    f->b.loc = p->top->end;
    return !irb_reachable(&f->b) || exit_process(f);
}

static bool run(LwFn *f, const Program *p) { return p->top ? run_statements(f, p) : call_entry(f, p->type, p->entry); }

/* The errors of the program end here. */
static bool run_program(LwFn *f, Program *p) {
    if (!p->top) p->entry = entry_of(f->m, p->type);
    const Ty *func = p->top ? p->top->type : p->entry ? dcl_type(f->cx, p->entry) : NULL;
    if (!func || !ty_is(func, TY_FUNC)) return refuse(f, ONE_WHY_UNKNOWN, "the async main function of the program is not found");
    const Ty *thrown = func->as.func.thrown;
    if (!thrown || ty_is_never(f->cx, thrown)) return run(f, p);
    if (ir_find_builtin(sv_from_cstr("errorInMain")) == IR_BI_NONE) {
        return refuse(f, ONE_WHY_TODO, "a program whose async main function throws");
    }
    const Ty *error = f->func->sig->error->ty;
    LwJump failed = lw_jump_here(f);
    IrValue *what = irb_param(&f->b, failed.block, error, false, IR_OWNED);
    lw_push_error_target(f, &failed, error);
    if (!run(f, p)) return false;
    lw_pop_error_target(f);
    if (!failed.used) return true;
    irb_at(&f->b, failed.block);
    irb_builtin(&f->b, "errorInMain", NULL, NULL, &what, 1);
    irb_unreachable(&f->b);
    return true;
}

/* As the operation of a task of type `() async throws -> T` has it, for T = (): so it needs no thunk. */
static const IrSig *program_sig(OneCx *cx) {
    const Dcl *proto = dcl_known(cx, DCL_K_ERROR);
    if (!proto) return NULL;
    const IrSlotTy result = slot(ty_void(cx), IR_INDIRECT_OUT);
    const IrSlotTy error = slot(ty_exist(cx, &proto, 1, NULL, false, NULL, 0), IR_OUT_OWNED);
    return ir_sig(cx, &(IrSig){.rep = IR_REP_THIN, .async = true, .results = &result, .result_count = 1,
                                .error = &error});
}

static IrFunc *program_task(IrModule *m, Program *p, SrcLoc loc) {
    const IrSig *sig = program_sig(m->cx);
    IrFunc *func = sig ? ir_func(m, "async_Main", IR_PRIVATE, sig, NULL) : NULL;
    if (!func) return NULL;
    LwFn *f = lw_begin(m, func, loc);
    run_program(f, p);
    return lw_end(f) ? func : NULL;
}

static IrValue *nil_of(LwFn *f, const Ty *wrapped) {
    TtExpr *nil = tt_expr(f->cx, TT_E_NIL, ty_optional(f->cx, wrapped), f->b.loc);
    LwVal v;
    return lw_expr(f, nil, lw_want(LW_OWNED), &v) ? lw_forward(f, v) : NULL;
}

/* Swift.Int of the flags as the library has it: a struct around the number. */
static IrValue *task_flags(LwFn *f, int64_t flags) {
    const Dcl *decl = dcl_known(f->cx, DCL_K_INT);
    if (!decl) { refuse(f, ONE_WHY_UNKNOWN, "the type Int is not known"); return NULL; }
    IrValue *number = irb_int(&f->b, ty_builtin(f->cx, "Int64"), flags);
    return irb_struct(&f->b, lw_type(f, ty_nominal(f->cx, decl, NULL, 0)), &number, 1);
}

static bool start_program(LwFn *f, IrFunc *program) {
    enum { INHERITS_NOTHING = 2048 };                         /* measured: the flags of the stock compiler */
    const Dcl *executor = dcl_find(f->cx, "_Concurrency", "", "TaskExecutor", NULL);
    if (!executor) return refuse(f, ONE_WHY_UNKNOWN, "the protocol TaskExecutor is not known");
    if (ir_find_builtin(sv_from_cstr("createTask")) == IR_BI_NONE ||
        ir_find_builtin(sv_from_cstr("convertTaskToJob")) == IR_BI_NONE) {
        return refuse(f, ONE_WHY_TODO, "a program whose main function is async");
    }
    const Ty *pointer = ty_builtin(f->cx, "RawPointer"), *serial = ty_builtin(f->cx, "Executor");
    const Ty *preferred = ty_exist(f->cx, &executor, 1, NULL, true, NULL, 0), *nothing = ty_void(f->cx);
    IrSig thick = *program->sig;
    thick.rep = IR_REP_THICK;
    IrValue *thin = irb_func_ref(&f->b, program);
    const IrAttrs as_thick = {.sig = ir_sig(f->cx, &thick)};
    IrValue *operation = irb_inst(&f->b, IR_THIN_TO_THICK_OP, &thin, 1, &as_thick, NULL, 0)->results[0];
    IrValue *args[7] = {task_flags(f, INHERITS_NOTHING), nil_of(f, serial), nil_of(f, pointer), nil_of(f, serial),
                        nil_of(f, preferred), nil_of(f, pointer), operation};
    for (uint32_t i = 0; i < 7; i++) if (!args[i]) return false;
    const TyElem parts[2] = {{.type = ty_builtin(f->cx, "NativeObject")}, {.type = pointer}};
    IrValue *made = irb_builtin(&f->b, "createTask", ty_substs_plain(f->cx, &nothing, 1),
                                ty_tuple(f->cx, parts, 2), args, 7);
    uint32_t count;
    IrValue *const *task = irb_destructure(&f->b, made, &count);
    IrValue *job[2];
    job[0] = irb_builtin(&f->b, "convertTaskToJob", NULL, ty_builtin(f->cx, "Job"), &task[0], 1);
    job[1] = irb_builtin(&f->b, "buildMainActorExecutorRef", NULL, serial, NULL, 0);
    if (!call_runtime(f, "swift_job_run", IR_REP_THIN, job, 2)) return false;
    if (!call_runtime(f, "swift_task_asyncMainDrainQueue", IR_REP_THIN, NULL, 0)) return false;
    irb_unreachable(&f->b);
    return true;
}

static bool start(IrModule *m, Program *p, SrcLoc loc) {
    OneCx *cx = m->cx;
    if (!one_use(cx, ONE_LOWER, ONE_CAP_ASYNC, loc)) return false;
    IrFunc *program = program_task(m, p, loc);
    if (!program) return false;
    const Ty *number = ty_builtin(cx, "Int32");
    const IrSlotTy params[2] = {slot(number, IR_IN_TRIVIAL), slot(ty_builtin(cx, "RawPointer"), IR_IN_TRIVIAL)};
    const IrSlotTy result = slot(number, IR_OUT_TRIVIAL);
    const IrSig sig = {.rep = IR_REP_C, .params = params, .param_count = 2, .results = &result, .result_count = 1};
    IrFunc *func = ir_func(m, one_entry_name(cx->options), IR_PUBLIC, ir_sig(cx, &sig), NULL);
    if (!func) return false;
    func->program_entry = p->type ? IR_ENTRY_MAIN : IR_ENTRY_SCRIPT;
    LwFn *f = lw_begin(m, func, loc);
    start_program(f, program);
    return lw_end(f);
}

bool lw_async_main(IrModule *m, const Dcl *type) { return start(m, &(Program){.type = type}, type->loc); }

bool lw_async_script(IrModule *m, const TtBody *top, LwTopStatement *statement) {
    return start(m, &(Program){.top = top, .statement = statement}, top->loc);
}
