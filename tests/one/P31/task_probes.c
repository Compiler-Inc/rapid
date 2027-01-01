/*
 * What the emitter has for tasks, as functions that a Swift program calls: the Builtin functions, async let, continuations
 * and waits.
 *
 *   task_probes OUT.o
 *
 * Each function has the symbol, the parameters and the meaning of its twin in task_stock.swift. A function that is
 * generic there may have a concrete one here as well: `_Int` and so on behind the name, called with the same arguments.
 */
#include "em.h"
#include "em_internal.h"
#include "fixture.h"

static OneCx *cx;
static IrModule ir;
static const Ty *word, *pointer, *object, *bit, *executor, *any_executor, *any_error, *made, *param, *nothing, *token, *maybe_int;
static const GenSig *generic, *conforming;
static const Dcl *protocol;

/* ---- What the file asks of the rest of the compiler ---- */

typedef struct Known { const char *name, *metadata; bool call; uint32_t size; bool takable; const Ty *ty; } Known;
static Known known[] = {
    {"Int", "$sSiN", false, 8, true, NULL}, {"String", "$sSSN", false, 16, true, NULL},
    {"Big", "$s6client3BigVMa", true, 40, true, NULL}, {"Object", "$s6client6ObjectCMa", true, 8, true, NULL},
    {"Frail", "$s6client5FrailVMa", true, 16, false, NULL},
};
enum { KNOWN = sizeof(known) / sizeof(known[0]) };

bool em_metadata(EmFn *e, int reg, const Ty *type) {
    if (type == nothing) {
        em_symbol(e, reg, "$sytN", false);
        em_lea(e, reg, (EmMem){(uint8_t)reg, 8});
        return true;
    }
    for (uint32_t k = 0; k < KNOWN; ++k) {
        if (known[k].ty != type) continue;
        if (known[k].call) {
            em_const(e, 0, 0);
            em_runtime(e, known[k].metadata);
        } else em_symbol(e, 0, known[k].metadata, false);
        for (int r = 1; r < 16; ++r) em_const(e, r, 0xDEAD0000u + (uint32_t)r);    /* a call may leave anything there */
        em_word(e, me_mov_x(reg, 0));
        return true;
    }
    /* What is left is a type parameter: its metadata came with the call. */
    bool found;
    return em_lookup_generic(e, reg, ABI_ARG_METADATA, type, NULL, &found) &&
           (found || one_refuse(e->cx, ONE_EMIT, ONE_WHY_UNKNOWN, ONE_CAP_BASE, one_no_loc(), "no such type in the test"));
}

const Dcl *dcl_find_type(OneCx *c, const char *module, const char *path) {
    (void)c;
    CHECK(!strcmp(module, "_Concurrency") && (!strcmp(path, "SerialExecutor") || !strcmp(path, "TaskExecutor")));
    return protocol;
}

TyAnswer ty_conforms(OneCx *c, const Ty *t, const Dcl *proto, const GenSig *sig, const Conf **out) {
    CHECK(sig == conforming && t == param && proto == protocol);
    Conf *conf = ONE_NEW(c->arena, Conf);
    *conf = (Conf){.kind = CONF_ABSTRACT, .type = t, .proto = proto};
    *out = conf;
    return TY_YES;
}

/* ---- IR by hand ---- */

static IrValue *value(IrBlock *b, const Ty *ty, bool is_addr, IrInst *def) {
    IrValue *v = ONE_NEW(cx->arena, IrValue);
    *v = (IrValue){.ty = ty, .is_addr = is_addr, .block = b, .def = def, .id = b->func->value_count++};
    if (!def) {
        v->index = b->params.count;
        *ONE_PUSH(cx->arena, &b->params) = v;
        return v;
    }
    CHECK(!def->result_count);
    IrValue **results = ONE_NEW_N(cx->arena, IrValue *, 1);
    results[0] = v;
    def->results = results;
    def->result_count = 1;
    return v;
}

static IrInst *add(IrBlock *b, IrOp op, IrValue *const *args, uint32_t count) {
    IrInst *i = ONE_NEW(cx->arena, IrInst);
    *i = (IrInst){.op = op, .block = b, .prev = b->last, .operand_count = count, .operands = ONE_NEW_N(cx->arena, IrValue *, count + 1)};
    for (uint32_t j = 0; j < count; ++j) {
        i->operands[j] = args[j];
        ++args[j]->uses;
    }
    if (b->last) b->last->next = i;
    else b->first = i;
    b->last = i;
    return i;
}

static IrBlock *block(IrFunc *f) {
    IrBlock *b = ONE_NEW(cx->arena, IrBlock);
    b->id = f->block_count++;
    b->func = f;
    *ONE_PUSH(cx->arena, &f->blocks) = b;
    return b;
}

static IrFunc *declare(const char *symbol, const IrSig *sig, bool here) {
    IrFunc *f = ONE_NEW(cx->arena, IrFunc);
    *f = (IrFunc){.module = &ir, .symbol = symbol, .linkage = here ? IR_PUBLIC : IR_EXTERNAL, .sig = sig, .generics = sig->generics,
                  .stage = IR_CANONICAL, .is_declaration = !here, .id = ir.funcs.count};
    *ONE_PUSH(cx->arena, &ir.funcs) = f;
    if (!here) return f;
    IrBlock *b = block(f);
    for (uint32_t i = 0; i < sig->param_count; ++i) value(b, sig->params[i].ty, ir_conv_is_addr(sig->params[i].conv), NULL);
    return f;
}

static const Ty *function_type(const IrSig *sig, uint32_t size) {
    return fx_type(cx, (Ty){.kind = TY_LFUNC, .flags = TY_HAS_LOWERED, .as.lfunc = sig}, fx_fixed(size, 8));
}

static const Substs *type_argument(const Ty *type) {
    Substs *subs = ONE_NEW(cx->arena, Substs);
    const Ty **types = ONE_NEW_N(cx->arena, const Ty *, 1);
    types[0] = type;
    *subs = (Substs){.sig = generic, .types = types};
    return subs;
}

static IrInst *call(IrBlock *b, IrOp op, IrFunc *f, const Ty *type, IrValue *const *args, uint32_t count) {
    IrInst *ref = add(b, IR_FUNCTION_REF_OP, NULL, 0);
    ref->at.func = f;
    IrValue *in[8] = {value(b, function_type(f->sig, 8), false, ref)};
    CHECK(count < 8);
    for (uint32_t i = 0; i < count; ++i) in[i + 1] = args[i];
    IrInst *i = add(b, op, in, count + 1);
    if (type) i->at.subs = type_argument(type);
    return i;
}

/* A function of the client between two instructions of the same function. */
static void inside(IrBlock *b) {
    static IrFunc *f;
    if (!f) f = declare("t_inside", fx_sig(cx, &(IrSig){.rep = IR_REP_THIN}), false);
    call(b, IR_APPLY_OP, f, NULL, NULL, 0);
}

static IrInst *builtin(IrBlock *b, const char *name, const Ty *type, const Ty *result, IrValue *const *args, uint32_t count) {
    IrInst *i = add(b, IR_BUILTIN_OP, args, count);
    i->at.text = sv_from_cstr(name);
    if (type) i->at.subs = type_argument(type);
    if (result) value(b, result, false, i);
    return i;
}

#define SLOT(t, c) {.ty = (t), .conv = (c)}
#define SLOTS(...) (IrSlotTy[]){__VA_ARGS__}, (uint32_t)(sizeof((IrSlotTy[]){__VA_ARGS__}) / sizeof(IrSlotTy))

static IrBlock *open(const char *name, const GenSig *sig, const Ty *result, const IrSlotTy *params, uint32_t count) {
    IrSlotTy out = SLOT(result, IR_OUT_OWNED);
    IrSig s = {.rep = IR_REP_THIN, .generics = sig, .params = params, .param_count = count, .results = &out, .result_count = result ? 1 : 0};
    return declare(name, fx_sig(cx, &s), true)->blocks.items[0];
}

/* Ends the function; it gives what `last` gives, if that is something. */
static void end(IrBlock *b, const IrInst *last) {
    if (last && last->result_count) add(b, IR_RETURN_OP, last->results, 1);
    else add(b, IR_RETURN_OP, NULL, 0);
}

/* ---- The functions ---- */

static const char *named(const char *stem, const char *type) {
    return type ? one_printf(cx->arena, "%s_%s", stem, type) : stem;
}

static void create(const char *stem, const char *row, const char *suffix, const Ty *type, bool plain) {
    IrSlotTy out = SLOT(type ? type : nothing, IR_INDIRECT_OUT), error = SLOT(any_error, IR_IN_OWNED);
    error.conv = IR_OUT_OWNED;
    IrSig op = {.rep = IR_REP_THICK, .async = true, .results = &out, .result_count = plain ? 0 : 1, .error = &error};
    IrBlock *b = open(named(stem, suffix), type == param ? generic : NULL, made,
                      SLOTS(SLOT(word, IR_IN_TRIVIAL), SLOT(executor, IR_IN_TRIVIAL), SLOT(pointer, IR_IN_TRIVIAL),
                            SLOT(executor, IR_IN_TRIVIAL), SLOT(any_executor, IR_IN_OWNED), SLOT(pointer, IR_IN_TRIVIAL),
                            SLOT(function_type(fx_sig(cx, &op), 16), IR_IN_OWNED)));
    end(b, builtin(b, row, type, made, b->params.items, 7));
}

static void resume(const char *stem, const char *row, const char *suffix, const Ty *type) {
    IrBlock *b = open(named(stem, suffix), type == param ? generic : NULL, NULL,
                      SLOTS(SLOT(pointer, IR_IN_TRIVIAL), SLOT(type, IR_INDIRECT_IN)));
    builtin(b, row, type, NULL, b->params.items, 2);
    end(b, NULL);
}

static void local(const char *suffix, const Ty *type) {
    IrBlock *b = open(named("t_local", suffix), type == param ? generic : NULL, NULL,
                      SLOTS(SLOT(pointer, IR_IN_TRIVIAL), SLOT(type, IR_INDIRECT_IN)));
    IrInst *push = builtin(b, "addTaskLocalValue", type, pointer, b->params.items, 2);
    inside(b);
    builtin(b, "removeTaskLocalValue", NULL, NULL, push->results, 1);
    end(b, NULL);
}

static void handler(const char *name, const char *push, const char *pop, uint32_t params) {
    const Ty *byte = ty_builtin(cx, "Int8");
    IrSlotTy in[2] = {SLOT(byte, IR_IN_TRIVIAL), SLOT(byte, IR_IN_TRIVIAL)};
    IrSig sig = {.rep = IR_REP_THICK, .noescape = true, .params = in, .param_count = params};
    IrBlock *b = open(name, NULL, NULL, SLOTS(SLOT(function_type(fx_sig(cx, &sig), 16), IR_IN_GUARANTEED)));
    IrInst *record = builtin(b, push, NULL, pointer, b->params.items, 1);
    inside(b);
    builtin(b, pop, NULL, NULL, record->results, 1);
    end(b, NULL);
}

static void reference(const char *name, const char *row, bool has_type, bool has_operand) {
    IrSlotTy in = SLOT(has_type ? param : object, IR_IN_GUARANTEED);
    IrBlock *b = open(name, has_type ? conforming : NULL, executor, &in, has_operand ? 1 : 0);
    end(b, builtin(b, row, has_type ? param : NULL, executor, b->params.items, has_operand ? 1 : 0));
}

/* ---- The functions that wait ---- */

static IrFunc *more, *see, *failed, *give, *fill;           /* of the client */

static IrFunc *client(const char *name, const Ty *result, const IrSlotTy *params, uint32_t count) {
    IrSlotTy out = SLOT(result, IR_OUT_TRIVIAL);
    return declare(name, fx_sig(cx, &(IrSig){.rep = IR_REP_THIN, .params = params, .param_count = count, .results = &out,
                                             .result_count = result ? 1 : 0}), false);
}

static void branch(IrInst *term, IrBlock *yes, IrBlock *no) {
    const uint32_t own = term->operand_count;
    term->at.succ_count = no ? 2 : 1;
    term->at.succs = ONE_NEW_N(cx->arena, IrSucc, 2);
    term->at.succs[0] = (IrSucc){.block = yes, .first = own};
    if (no) term->at.succs[1] = (IrSucc){.block = no, .first = own};
}
static void jump(IrBlock *from, IrBlock *to) { branch(add(from, IR_BR_OP, NULL, 0), to, NULL); }

/* The client says how often a loop runs. */
static void ask(IrBlock *b, IrBlock *yes, IrBlock *no) {
    IrValue *answer = value(b, bit, false, call(b, IR_APPLY_OP, more, NULL, NULL, 0));
    branch(add(b, IR_COND_BR_OP, &answer, 1), yes, no);
}

static IrValue *local_memory(IrBlock *b, const Ty *ty) {
    IrInst *i = add(b, IR_ALLOC_STACK_OP, NULL, 0);
    i->at.ty = ty;
    return value(b, ty, true, i);
}
static void drop_memory(IrBlock *b, IrValue *memory) { add(b, IR_DEALLOC_STACK_OP, &memory, 1); }

static IrBlock *open_async(const char *name, const GenSig *sig, const Ty *out, bool throws, const IrSlotTy *params, uint32_t count) {
    IrSlotTy result = SLOT(out, IR_INDIRECT_OUT), error = SLOT(any_error, IR_OUT_OWNED);
    IrSig s = {.rep = IR_REP_THIN, .async = true, .generics = sig, .params = params, .param_count = count,
               .results = &result, .result_count = out ? 1 : 0, .error = throws ? &error : NULL};
    IrFunc *f = declare(name, fx_sig(cx, &s), true);
    if (!out) return f->blocks.items[0];
    /* The address of the result is the first parameter of the block. */
    IrBlock *b = f->blocks.items[0];
    b->params.count = 0;
    f->value_count = 0;
    value(b, out, true, NULL);
    for (uint32_t i = 0; i < count; ++i) value(b, params[i].ty, ir_conv_is_addr(params[i].conv), NULL);
    return b;
}

static IrFunc *wait_function(const char *name, const GenSig *sig, const Ty *out, const Ty *subject, bool body_error, bool throws) {
    IrSlotTy result = SLOT(out, IR_INDIRECT_OUT), error = SLOT(any_error, IR_OUT_OWNED);
    IrSlotTy params[2] = {SLOT(subject, IR_IN_GUARANTEED), SLOT(any_error, IR_IN_GUARANTEED)};
    if (subject == pointer) params[0].conv = IR_IN_TRIVIAL;
    return declare(name, fx_sig(cx, &(IrSig){.rep = IR_REP_THIN, .async = true, .generics = sig, .params = params,
                   .param_count = body_error ? 2 : 1, .results = &result, .result_count = 1, .error = throws ? &error : NULL}), false);
}

static void task_value(const char *suffix, const Ty *type, bool throws) {
    const IrSlotTy task = SLOT(object, IR_IN_GUARANTEED);
    IrBlock *b = open_async(named(throws ? "w_value_throwing" : "w_value", suffix), type == param ? generic : NULL, type, throws, &task, 1);
    IrFunc *f = wait_function(throws ? "swift_task_future_wait_throwing" : "swift_task_future_wait", generic, param, object, false, throws);
    IrInst *wait = call(b, throws ? IR_TRY_APPLY_OP : IR_APPLY_OP, f, type, b->params.items, 2);
    if (!throws) { end(b, NULL); return; }
    IrBlock *yes = block(b->func), *no = block(b->func);
    branch(wait, yes, no);
    end(yes, NULL);
    IrValue *error = value(no, any_error, false, NULL);
    add(no, IR_THROW_OP, &error, 1);
}

/* Makes a group, lets the client add children, shows what they give until nothing comes. */
static void group(const char *suffix, const Ty *child, const Ty *next_type, bool has_flags) {
    IrBlock *b = open_async(named("w_group", suffix), NULL, NULL, false, NULL, 0);
    IrBlock *loop = block(b->func), *got = block(b->func), *bad = block(b->func), *done = block(b->func);
    IrValue *flags = NULL;
    if (has_flags) {
        IrInst *zero = add(b, IR_INTEGER_LITERAL_OP, NULL, 0);
        zero->at.ty = word;
        zero->at.text = sv_from_cstr("0");
        flags = value(b, word, false, zero);
    }
    IrValue *next = local_memory(b, next_type);
    IrInst *made_group = builtin(b, has_flags ? "createTaskGroupWithFlags" : "createTaskGroup", child, pointer, &flags, has_flags);
    IrValue *the_group = made_group->results[0];
    call(b, IR_APPLY_OP, fill, NULL, &the_group, 1);
    jump(b, loop);
    IrValue *in[2] = {next, the_group};
    IrFunc *f = wait_function("swift_taskGroup_wait_next_throwing", NULL, next_type, pointer, false, true);
    branch(call(loop, IR_TRY_APPLY_OP, f, NULL, in, 2), got, bad);
    IrValue *again = value(got, bit, false, call(got, IR_APPLY_OP, see, NULL, &next, 1));
    branch(add(got, IR_COND_BR_OP, &again, 1), loop, done);
    IrValue *error = value(bad, any_error, false, NULL);
    call(bad, IR_APPLY_OP, failed, NULL, &error, 1);
    jump(bad, loop);
    builtin(done, "destroyTaskGroup", NULL, NULL, &the_group, 1);
    drop_memory(done, next);
    end(done, NULL);
}

static void discarding_group(void) {
    const IrSlotTy in = SLOT(any_error, IR_IN_GUARANTEED);
    IrBlock *b = open_async("w_discarding", NULL, NULL, true, &in, 1), *yes = block(b->func), *no = block(b->func);
    IrInst *number = add(b, IR_INTEGER_LITERAL_OP, NULL, 0);
    number->at.ty = word;
    number->at.text = sv_from_cstr("256");
    IrValue *flags = value(b, word, false, number);
    IrValue *unused = local_memory(b, bit);
    IrValue *the_group = builtin(b, "createTaskGroupWithFlags", nothing, pointer, &flags, 1)->results[0];
    call(b, IR_APPLY_OP, fill, NULL, &the_group, 1);
    IrValue *wait[3] = {unused, the_group, b->params.items[0]};
    IrFunc *f = wait_function("swift_taskGroup_waitAll", NULL, bit, pointer, true, true);
    branch(call(b, IR_TRY_APPLY_OP, f, NULL, wait, 3), yes, no);
    IrValue *error = value(no, any_error, false, NULL);
    IrBlock *both[2] = {yes, no};
    for (uint32_t i = 0; i < 2; ++i) {
        builtin(both[i], "destroyTaskGroup", NULL, NULL, &the_group, 1);
        drop_memory(both[i], unused);
    }
    end(yes, NULL);
    add(no, IR_THROW_OP, &error, 1);
}

static IrValue *start(IrBlock *b, IrValue *closure, IrValue *buffer, const Ty *type) {
    IrValue *in[2] = {closure, buffer};
    IrInst *i = add(b, IR_START_ASYNC_LET_OP, in, 2);
    i->at.ty = type;
    i->at.subs = type_argument(type);
    return value(b, token, false, i);
}

/* `depth` child tasks one in the other, each read as often as the client wants, all that in a loop. */
static void child(const char *suffix, const Ty *type, bool throws, uint32_t depth) {
    IrSlotTy out = SLOT(type, IR_INDIRECT_OUT), error_slot = SLOT(any_error, IR_OUT_OWNED);
    IrSig op = {.rep = IR_REP_THICK, .async = true, .results = &out, .result_count = 1, .error = &error_slot};
    const IrSlotTy in = SLOT(function_type(fx_sig(cx, &op), 16), IR_IN_GUARANTEED);
    const char *stem = depth > 1 ? (throws ? "w_lets_throwing" : "w_lets") : throws ? "w_let_throwing" : "w_let";
    IrBlock *entry = open_async(named(stem, suffix), type == param ? generic : NULL, NULL, false, &in, 1);
    IrFunc *f = entry->func;
    IrBlock *round = block(f), *b = block(f), *leave = block(f);
    jump(entry, round);
    ask(round, b, leave);
    end(leave, NULL);
    IrValue *buffers[3], *tokens[3];
    CHECK(depth <= 3);
    for (uint32_t n = 0; n < depth; ++n) {
        buffers[n] = local_memory(b, type);
        tokens[n] = start(b, entry->params.items[0], buffers[n], type);
    }
    for (uint32_t n = 0; n < depth; ++n) {
        IrBlock *head = block(f), *body = block(f), *next = block(f);
        jump(b, head);
        ask(head, body, next);
        IrBlock *got = body;
        if (throws) {
            got = block(f);
            IrBlock *bad = block(f);
            branch(add(body, IR_TRY_GET_ASYNC_LET_OP, &tokens[n], 1), got, bad);
            IrValue *error = value(bad, any_error, false, NULL);
            call(bad, IR_APPLY_OP, failed, NULL, &error, 1);
            jump(bad, head);
        } else add(body, IR_GET_ASYNC_LET_OP, &tokens[n], 1);
        value(got, bit, false, call(got, IR_APPLY_OP, see, NULL, &buffers[n], 1));
        jump(got, head);
        b = next;
    }
    for (uint32_t n = depth; n-- > 0;) {
        add(b, IR_END_ASYNC_LET_OP, &tokens[n], 1);
        drop_memory(b, buffers[n]);
    }
    jump(b, round);
}

/* The client resumes it, at once or later. */
static IrBlock *wait_once(IrBlock *b, IrValue *memory, const Ty *type, IrBlock *bad) {
    IrInst *get = add(b, IR_GET_CONTINUATION_OP, &memory, 1);
    get->at.ty = type;
    get->at.flags = bad ? IR_F_THROWS : 0;
    IrValue *continuation = value(b, pointer, false, get);
    call(b, IR_APPLY_OP, give, NULL, &continuation, 1);
    IrBlock *wait = block(b->func), *next = block(b->func);
    jump(b, wait);
    IrInst *await = add(wait, IR_AWAIT_CONTINUATION_OP, &continuation, 1);
    await->at.flags = get->at.flags;
    branch(await, next, bad);
    return next;
}

static void continuation(const char *suffix, const Ty *type, bool throws) {
    IrBlock *b = open_async(named(throws ? "w_wait_throwing" : "w_wait", suffix), type == param ? generic : NULL, type, throws, NULL, 0);
    IrBlock *bad = throws ? block(b->func) : NULL;
    if (bad) {
        IrValue *error = value(bad, any_error, false, NULL);
        add(bad, IR_THROW_OP, &error, 1);
    }
    end(wait_once(b, b->params.items[0], type, bad), NULL);
}

/* Several continuations of one function, each used again and again. */
static void continuations(void) {
    IrBlock *entry = open_async("w_waits", NULL, NULL, false, NULL, 0);
    IrFunc *f = entry->func;
    IrBlock *head = block(f), *body = block(f), *done = block(f), *b = body;
    IrValue *memory = local_memory(entry, word);
    jump(entry, head);
    ask(head, body, done);
    for (uint32_t n = 0; n < 3; ++n) {
        IrBlock *bad = n == 1 ? block(f) : NULL;
        b = wait_once(b, memory, word, bad);
        if (bad) {
            IrValue *error = value(bad, any_error, false, NULL);
            call(bad, IR_APPLY_OP, failed, NULL, &error, 1);
            jump(bad, head);
        }
        value(b, bit, false, call(b, IR_APPLY_OP, see, NULL, &memory, 1));
    }
    jump(b, head);
    drop_memory(done, memory);
    end(done, NULL);
}

static void write_waits(void) {
    more = client("t_more", bit, NULL, 0);
    see = client("t_see", bit, SLOTS(SLOT(word, IR_INDIRECT_IN_GUARANTEED)));
    failed = client("t_failed", NULL, SLOTS(SLOT(any_error, IR_IN_OWNED)));
    give = client("t_give", NULL, SLOTS(SLOT(pointer, IR_IN_TRIVIAL)));
    fill = client("t_fill", NULL, SLOTS(SLOT(pointer, IR_IN_TRIVIAL)));
    for (uint32_t k = 0; k <= KNOWN; ++k) {
        const char *suffix = k < KNOWN ? known[k].name : NULL;
        const Ty *type = k < KNOWN ? known[k].ty : param;
        for (uint32_t throws = 0; throws < 2; ++throws) {
            task_value(suffix, type, throws);
            child(suffix, type, throws, 1);
            child(suffix, type, throws, 3);
            continuation(suffix, type, throws);
        }
        if (k == 0) group(suffix, type, maybe_int, false);
        else if (k == 1) group(suffix, type, type, true);
    }
    discarding_group();
    continuations();
}

static void write_all(void) {
    for (uint32_t k = 0; k <= KNOWN; ++k) {
        const char *suffix = k < KNOWN ? known[k].name : NULL;
        const Ty *type = k < KNOWN ? known[k].ty : param;
        create("t_create", "createTask", suffix, type, false);
        resume("t_resume", "resumeNonThrowingContinuationReturning", suffix, type);
        resume("t_resume_throwing", "resumeThrowingContinuationReturning", suffix, type);
        local(suffix, type);
    }
    create("t_create", "createTask", "Void", nothing, false);
    create("t_discard", "createDiscardingTask", NULL, NULL, true);

    IrBlock *b = open("t_resume_error", NULL, NULL, SLOTS(SLOT(pointer, IR_IN_TRIVIAL), SLOT(any_error, IR_IN_OWNED)));
    builtin(b, "resumeThrowingContinuationThrowing", NULL, NULL, b->params.items, 2);
    end(b, NULL);

    handler("t_cancel", "taskAddCancellationHandler", "taskRemoveCancellationHandler", 0);
    handler("t_escalate", "taskAddPriorityEscalationHandler", "taskRemovePriorityEscalationHandler", 2);

    b = open("t_shield", NULL, bit, NULL, 0);
    IrInst *pushed = builtin(b, "taskCancellationShieldPush", NULL, bit, NULL, 0);
    inside(b);
    builtin(b, "taskCancellationShieldPop", NULL, NULL, NULL, 0);
    end(b, pushed);

    reference("t_main", "buildMainActorExecutorRef", false, false);
    reference("t_default", "buildDefaultActorExecutorRef", false, true);
    reference("t_ordinary", "buildOrdinarySerialExecutorRef", true, true);
    reference("t_complex", "buildComplexEqualitySerialExecutorRef", true, true);
    reference("t_task_executor", "buildOrdinaryTaskExecutorRef", true, true);
}

static const Ty *record(const char *name, uint32_t words, bool takable) {
    const Ty *fields[8];
    uint32_t offsets[8];
    for (uint32_t i = 0; i < words; ++i) {
        fields[i] = word;
        offsets[i] = 8 * i;
    }
    const Ty *t = fx_record(cx, fx_decl(cx, DCL_STRUCT, name, 0, NULL), NULL, 0, fields, offsets, words, 8 * words, 8);
    ((TlInfo *)(uintptr_t)tl_info(cx, t, NULL))->takable = takable;
    return t;
}

int main(int argc, char **argv) {
    if (argc != 2) return 2;
    cx = one_test_cx("probes");
    CgModule *cg = calloc(1, sizeof(*cg));
    CHECK(cx && cg);
    cg_mod_init(cg, "probes");
    ir.cx = cx;
    word = ty_builtin(cx, "Int64");
    pointer = ty_builtin(cx, "RawPointer");
    object = ty_builtin(cx, "NativeObject");
    bit = fx_type(cx, (Ty){.kind = TY_BUILTIN, .as.builtin = sv_from_cstr("Int1")}, fx_fixed(1, 1));
    nothing = ty_tuple(cx, NULL, 0);
    executor = record("Executor", 2, true);
    any_executor = record("AnyExecutor", 2, true);
    made = record("Made", 2, true);
    TlInfo reference = fx_fixed(8, 8);
    reference.is.single_ref = true;
    const Dcl **error = ONE_NEW_N(cx->arena, const Dcl *, 1);
    error[0] = dcl_known(cx, DCL_K_ERROR);
    any_error = fx_type(cx, (Ty){.kind = TY_EXIST, .as.exist = {.protos = error, .proto_count = 1}}, reference);
    for (uint32_t k = 0; k < KNOWN; ++k) known[k].ty = record(known[k].name, known[k].size / 8, known[k].takable);

    param = ty_param(cx, 0, 0, false);
    protocol = fx_decl(cx, DCL_PROTOCOL, "Runs", DCL_F_CLASS_BOUND, NULL);
    uint32_t one = 1;
    GenParam plain = {0};
    GenReq runs = {.kind = GEN_CONFORMS, .subject = param, .proto = protocol};
    generic = fx_gen(cx, &(GenSig){.depth_counts = &one, .depth_count = 1, .params = &plain, .param_count = 1});
    conforming = fx_gen(cx, &(GenSig){.depth_counts = &one, .depth_count = 1, .params = &plain, .param_count = 1,
                                      .reqs = &runs, .req_count = 1, .conf_count = 1});
    token = ty_builtin(cx, "SILToken");
    maybe_int = fx_record(cx, fx_decl(cx, DCL_STRUCT, "MaybeInt", 0, NULL), NULL, 0, NULL, NULL, 0, 9, 8);
    write_all();
    write_waits();

    EmModule *em = em_module_new(cx, &ir, cg);
    bool ok = em != NULL;
    for (uint32_t n = 0; ok && n < ir.funcs.count; ++n)
        if (!(ok = em_function(em, ir.funcs.items[n]))) fprintf(stderr, "%s: ", ir.funcs.items[n]->symbol);
    ok = ok && em_finish(em) && !cx->refusals.count && cg_mod_write_obj(cg, argv[1], CG_PLAT_MACOS);
    for (uint32_t n = 0; n < cx->refusals.count; ++n)
        fprintf(stderr, "%s %s\n", cx->refusals.items[n].place, cx->refusals.items[n].text);
    cg_mod_free(cg);
    free(cg);
    one_test_cx_free(cx);
    return ok ? 0 : 1;
}
