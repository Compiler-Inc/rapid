/*
 * lw_main.c: where a program starts. `main` is a C function. It runs the top-level statements, or calls the static main()
 * of the type with @main through a function `$main` of that type. An error that nobody catches goes to the runtime.
 */
#include "lw_isolation.h"
#include "lw_whole.h"

static bool refuse_main(OneCx *cx, SrcLoc loc, OneWhy why, OneCap cap, const char *text) {
    return one_refuse(cx, ONE_LOWER, why, cap, loc, "%s", text);
}

/* ---- The C function ---- */

typedef struct Main {
    LwFn *f;
    const Ty *number;            /* Int32 */
    const Ty *error;             /* any Error */
    LwJump failed;
} Main;

static const Ty *known(OneCx *cx, DclKnown which, const Ty *arg) {
    const Dcl *d = dcl_known(cx, which);
    return d ? ty_nominal(cx, d, arg ? &arg : NULL, arg ? 1 : 0) : NULL;
}

/* (Int32, UnsafeMutablePointer<UnsafeMutablePointer<Int8>?>) -> Int32 */
static LwFn *begin_main(IrModule *m, SrcLoc loc, SrcLoc end, bool is_type_main, Main *out) {
    OneCx *cx = m->cx;
    const Dcl *error = dcl_known(cx, DCL_K_ERROR);
    const Ty *number = known(cx, DCL_K_INT32, NULL), *byte = known(cx, DCL_K_INT8, NULL);
    const Ty *text = byte ? known(cx, DCL_K_UNSAFE_MUTABLE_POINTER, byte) : NULL;
    const Ty *list = text ? known(cx, DCL_K_UNSAFE_MUTABLE_POINTER, ty_optional(cx, text)) : NULL;
    if (!number || !list || !error) {
        refuse_main(cx, loc, ONE_WHY_UNKNOWN, ONE_CAP_GLOBALS, "the types of the main function are not known");
        return NULL;
    }
    const IrSlotTy params[2] = {{.ty = number, .conv = IR_IN_TRIVIAL}, {.ty = list, .conv = IR_IN_TRIVIAL}};
    const IrSlotTy result = {.ty = number, .conv = IR_OUT_TRIVIAL};
    const IrSig sig = {.rep = IR_REP_C, .params = params, .param_count = 2, .results = &result, .result_count = 1};
    IrFunc *func = ir_func(m, one_entry_name(cx->options), IR_PUBLIC, ir_sig(cx, &sig), NULL);
    if (!func) return NULL;
    func->program_entry = is_type_main ? IR_ENTRY_MAIN : IR_ENTRY_SCRIPT;
    func->loc = loc;
    func->end = end;
    out->f = lw_begin(m, func, loc);
    out->number = number;
    out->error = ty_exist(cx, &error, 1, NULL, false, NULL, 0);
    return out->f;
}

static void catch_errors(Main *w) {
    LwFn *f = w->f;
    w->failed = lw_jump_here(f);
    irb_param(&f->b, w->failed.block, lw_type(f, w->error), false, IR_OWNED);
    lw_push_error_target(f, &w->failed, w->error);
}

static bool return_status(Main *w, int64_t status) {
    LwFn *f = w->f;
    IrValue *raw = irb_int(&f->b, ty_builtin(f->cx, "Int32"), status);
    return lw_return(f, lw_plain(irb_struct(&f->b, w->number, &raw, 1)));
}

/* Ends the program with a message. */
static bool report_error(Main *w) {
    LwFn *f = w->f;
    lw_pop_error_target(f);
    if (!w->failed.used) return true;
    irb_at(&f->b, w->failed.block);
    LwVal error = lw_own(f, w->failed.block->params.items[0]), nothing;
    return lw_call_decl(f, dcl_known(f->cx, DCL_K_ERROR_IN_MAIN), NULL, &error, 1, lw_want(LW_IGNORE), &nothing) &&
           return_status(w, 1);
}

/* ---- Top-level statements ---- */

typedef ONE_VEC(const Dcl *) Names;

static bool collect(LwFn *f, const TtPat *pat, Names *out) {
    if (pat->kind == TT_P_VAR) *ONE_PUSH(f->cx->arena, out) = pat->decl;
    for (uint32_t i = 0; i < pat->sub_count; i++) if (!collect(f, pat->subs[i], out)) return false;
    return true;
}

/* Variables of top-level code are globals that every file sees; they are set when the statement runs. Other files and
 * functions can name one whose statement is never reached. */
static bool only_storage(LwFn *f, const Names *names) {
    for (uint32_t i = 0; i < names->count; i++) if (!wf_storage(f->m, names->items[i])) return false;
    return true;
}

static bool declare_globals(LwFn *f, const TtStmt *s, const Names *names) {
    IrValue **addrs = ONE_NEW_N(f->cx->arena, IrValue *, names->count + 1);
    f->b.loc = s->loc;
    if (!one_use(f->cx, ONE_LOWER, ONE_CAP_GLOBALS, s->loc)) return false;
    for (uint32_t i = 0; i < names->count; i++) {
        IrGlobal *g = wf_storage(f->m, names->items[i]);
        if (!g) return false;
        if (g->section.len || g->is_used) {
            return lw_refuse(f, ONE_WHY_TODO, ONE_CAP_GLOBALS, s->loc, "a variable of a script that is laid down before it starts");
        }
        irb_inst(&f->b, IR_ALLOC_GLOBAL_OP, NULL, 0, &(IrAttrs){.global = g}, NULL, 0);
        addrs[i] = irb_global_addr(&f->b, g, false);
        if (!s->as.let_var.init) addrs[i] = irb_mark_uninit(&f->b, addrs[i], IR_UNINIT_VAR, names->items[i]);
    }
    if (s->as.let_var.init && !wf_set_globals(f, s->as.let_var.pat, names->items, addrs, names->count, s->as.let_var.init)) return false;
    for (uint32_t i = 0; i < names->count; i++) {
        lw_bind(f, names->items[i], lw_plain(addrs[i]));
        lw_var(f, names->items[i])->global = ir_global(f->m, sym_global(f->cx, names->items[i]), IR_HIDDEN, addrs[i]->ty, names->items[i]);
    }
    return true;
}

static bool top_statement(LwFn *f, const TtStmt *s) {
    if (s->kind == TT_S_LET_VAR) {
        Names names = {0};
        collect(f, s->as.let_var.pat, &names);
        if (names.count && !dcl_is_in_code(names.items[0])) {
            return irb_reachable(&f->b) ? declare_globals(f, s, &names) : only_storage(f, &names);
        }
    }
    return irb_reachable(&f->b) || s->kind == TT_S_FUNC ? lw_stmt(f, s) : true;
}

static bool script(IrModule *m, const TtBody *top) {
    OneCx *cx = m->cx;
    if (top->refused) return false;                          /* the tree builder has said why */
    if (ty_is(top->type, TY_FUNC) && top->type->as.func.async) return lw_async_script(m, top, top_statement);
    Main w;
    LwFn *f = begin_main(m, top->loc, top->end, false, &w);
    if (!f) return false;
    TtBody *body = ONE_NEW(cx->arena, TtBody);
    const Dcl **params = ONE_NEW_N(cx->arena, const Dcl *, 2);
    *body = *top;
    params[0] = wf_param(cx, dcl_this_module(cx), "count", f->func->sig->params[0].ty);
    params[1] = wf_param(cx, dcl_this_module(cx), "arguments", f->func->sig->params[1].ty);
    body->params = params;
    body->param_count = 2;
    if (!f->b.block || !lw_bind_params(f, body)) return lw_end(f);
    catch_errors(&w);
    bool ok = true;
    for (uint32_t i = 0; ok && i < top->stmt_count; i++) ok = top_statement(f, top->stmts[i]);
    if (ok) {
        f->b.loc = top->end;
        return_status(&w, 0);
        lw_end_scope(f, w.failed.scope);
        report_error(&w);
    }
    return lw_end(f);
}

/* ---- A type with @main ---- */

/* The static main() of the type or of a protocol it conforms to. */
static const Dcl *main_of(OneCx *cx, const Dcl *nominal) {
    DclList all;
    const Dcl *found = NULL;
    if (!dcl_lookup(cx, nominal, sv_from_cstr("main"), &all)) return NULL;
    for (uint32_t i = 0; i < all.count; i++) {
        const DclParam *params;
        uint32_t count;
        const Dcl *d = all.items[i];
        if (d->kind != DCL_FUNC || !(d->flags & DCL_F_STATIC) || !dcl_params(cx, d, &params, &count) || count) continue;
        if (found) return NULL;                              /* the checker would have to choose */
        found = d;
    }
    return found;
}

static bool proto_refines(OneCx *cx, const Dcl *proto, const Dcl *base, bool *known) {
    DclList family;
    bool class_bound = false;
    *known = dcl_proto_family(cx, proto, &family, &class_bound);
    if (!*known) return false;
    for (uint32_t i = 0; i < family.count; i++) {
        if (family.items[i] == base) return true;
    }
    return false;
}

static const Dcl *find_main(OneCx *cx, const Dcl *type) {
    const Dcl *own = main_of(cx, type);
    const DclConf *const *confs;
    uint32_t count;
    if (own || !dcl_conformances(cx, type, &confs, &count)) return own;
    typedef struct MainCand { const Dcl *proto, *func; } MainCand;
    MainCand *cands = ONE_NEW_N(cx->scratch, MainCand, count ? count : 1);
    uint32_t n = 0;
    for (uint32_t i = 0; i < count; i++) {
        const Dcl *p = confs[i]->proto;
        const Dcl *d = main_of(cx, p);
        if (!d) continue;
        bool dup = false;
        for (uint32_t k = 0; k < n; k++) dup |= cands[k].proto == p;
        if (!dup) cands[n++] = (MainCand){p, d};
    }
    if (!n) return NULL;
    if (n == 1) return cands[0].func;
    /* A member on a refining protocol shadows one on a base protocol. */
    const Dcl *best = NULL;
    for (uint32_t i = 0; i < n; i++) {
        bool beats_all = true;
        for (uint32_t k = 0; k < n && beats_all; k++) {
            bool known = false;
            if (i != k && (!proto_refines(cx, cands[i].proto, cands[k].proto, &known) || !known)) beats_all = false;
        }
        if (!beats_all) continue;
        if (best) return NULL;
        best = cands[i].func;
    }
    return best;
}

/* `$main` is a member that no source shows. */
static const Dcl *entry_of(OneCx *cx, const Dcl *type, const Dcl *target) {
    const uint32_t effects = target->flags & (DCL_F_THROWS | DCL_F_ASYNC);
    const Dcl like = {.kind = DCL_FUNC, .flags = DCL_F_STATIC | DCL_F_FINAL | DCL_F_IMPLICIT | effects,
                      .name = sv_from_cstr("$main"), .parent = type, .access = DCL_INTERNAL, .loc = type->loc, .file = type->file};
    return dcl_add_fact(cx, &like, dcl_type(cx, target), NULL, NULL, 0, NULL, dcl_isolation(cx, target));
}

static bool entry(IrModule *m, const Dcl *type, const Dcl *target, const Dcl *entry_point) {
    OneCx *cx = m->cx;
    LwFn *f = wf_open(m, (TlFuncRef){.decl = entry_point}, NULL, type->loc, type->loc);
    if (!f) return false;
    if (!f->b.block) return lw_end(f);
    const Ty *self = dcl_self_type(cx, type);
    const GenSig *sig;
    if (f->func->sig->async) {
        TtBody *body = ONE_NEW(cx->arena, TtBody);
        body->iso = dcl_isolation(cx, target);
        f->body = body;
        lw_hop_back(f);
    }
    if (!dcl_sig(cx, target, &sig)) {
        refuse_main(cx, type->loc, ONE_WHY_UNKNOWN, ONE_CAP_GLOBALS, "the main() of the type with @main is not known");
        return lw_end(f);
    }
    const bool of_protocol = dcl_nominal(cx, target)->kind == DCL_PROTOCOL;
    const Ty *formal = ty_metatype(cx, self);
    LwVal metatype = lw_param(f, 0), nothing;
    lw_bind(f, wf_param(cx, entry_point, "self", formal), metatype);
    if (of_protocol) {                                       /* thick, as for any type */
        metatype = lw_plain(irb_metatype(&f->b, ty_metatype_as(cx, formal, TY_META_THICK)));
    }
    const Substs *subs = sig ? ty_substs(cx, sig, &self, NULL) : NULL;
    const bool dispatched = !of_protocol && ty_is_class(cx, self, NULL) && !(target->flags & DCL_F_FINAL) &&
                            target->parent->kind != DCL_EXTENSION;
    const TtRef ref = {.decl = target, .subs = subs, .dispatch = dispatched ? TT_CLASS : TT_DIRECT};
    LwCallee callee;
    if (lw_callee(f, &ref, metatype.v, &callee) &&
        lw_apply(f, &callee, &metatype, 1, NULL, callee.sig->error != NULL, ty_void(cx), lw_want(LW_IGNORE), &nothing)) {
        lw_return(f, lw_plain(NULL));
    }
    return lw_end(f);
}

static bool typed_main(IrModule *m, const Dcl *type) {
    OneCx *cx = m->cx;
    if (!one_use(cx, ONE_LOWER, ONE_CAP_GLOBALS, type->loc)) return false;
    const Dcl *target = find_main(cx, type);
    const Ty *func = target ? dcl_type(cx, target) : NULL;
    if (!func || !ty_known(func) || !ty_is(func, TY_FUNC)) {
        return refuse_main(cx, type->loc, ONE_WHY_UNKNOWN, ONE_CAP_GLOBALS, "the main() of the type with @main is not known");
    }
    const Dcl *entry_point = entry_of(cx, type, target);
    const bool made = entry(m, type, target, entry_point);
    if (func->as.func.async) return lw_async_main(m, type) && made;
    Main w;
    LwFn *f = begin_main(m, type->loc, type->loc, true, &w);
    if (!f) return false;
    if (!f->b.block) return lw_end(f);
    catch_errors(&w);
    IrFunc *callee = lw_func(f, (TlFuncRef){.decl = entry_point});
    LwVal metatype, nothing;
    if (callee && callee->sig->param_count == 1) {
        metatype = lw_plain(irb_metatype(&f->b, callee->sig->params[0].ty));
        if (wf_call(f, (TlFuncRef){.decl = entry_point}, NULL, &metatype, 1, ty_void(cx), lw_want(LW_IGNORE), &nothing)) {
            return_status(&w, 0);
            report_error(&w);
        }
    } else if (callee) {
        refuse_main(cx, type->loc, ONE_WHY_BUG, ONE_CAP_GLOBALS, "the entry of the type with @main has other parameters");
    }
    return lw_end(f) && made;
}

bool lw_main(IrModule *m, const TtBody *top_level, const Dcl *main_type) {
    return main_type ? typed_main(m, main_type) : script(m, top_level);
}
