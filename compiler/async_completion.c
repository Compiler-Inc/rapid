#include "async_completion.h"
#include "async_task.h"

enum { BLOCK_FLAGS = 8, BLOCK_INVOKE = 16, BLOCK_DESCRIPTOR = 24, BLOCK_BOX = 32, BLOCK_SIZE = 40 };
enum { MAX_ARGS = 128 };    /* keeps every frame below a page */

static const CgAbiType word_abi = { .kind = CG_ABI_INT };
static const CgAbiType object_abi = { .kind = CG_ABI_ANYOBJECT };

static AfType word_type(void) {
    return (AfType){ &word_abi, { .kind = AF_META_SYMBOL, .symbol = "_$sSiN" } };
}

static AfType object_type(void) { return (AfType){ .abi = &object_abi }; }

static void put(MeBuilder *m, int t, uint32_t word) { me_emit_u32(m, t, word); }
static size_t here(MeBuilder *m, int t) {
    MeSec *s = me_section(m, t);
    return s ? s->len : 0;
}
static AfMem cell(AfMem cells, int i) { return af_at(cells, 8 * (uint32_t)i); }
static bool counted(AfCArg a) { return a.kind == AF_C_OBJECT || a.kind == AF_C_BLOCK; }
static uint32_t width(AfCArg a) { return counted(a) ? 8 : a.size; }

static char *join(MeBuilder *m, const char *a, const char *b) {
    size_t n = strlen(a), k = strlen(b);
    char *out = malloc(n + k + 1);
    if (!out) { me_fail(m, "async completion: out of memory"); return NULL; }
    memcpy(out, a, n);
    memcpy(out + n, b, k + 1);
    return out;
}

static bool valid(MeBuilder *m, const AfCArg *args, int count) {
    if (count < 0 || count > MAX_ARGS) return me_fail(m, "async completion: too many arguments");
    for (int i = 0; i < count; ++i) {
        uint8_t s = args[i].size;
        bool ok = args[i].kind == AF_C_INTEGER ? s == 1 || s == 2 || s == 4 || s == 8 :
                  args[i].kind == AF_C_FLOAT ? s == 4 || s == 8 : counted(args[i]);
        if (!ok) return me_fail(m, "async completion: invalid argument");
    }
    return true;
}

/* ---- The C convention ---- */

typedef struct {
    int gp, fp;
    uint32_t stack;
} CState;

typedef struct {
    int reg;            /* or -1: on the stack */
    uint32_t stack;
} CPlace;

/* Stack arguments take their natural size and alignment on this platform. */
static CPlace place(CState *s, AfCArg a) {
    if (a.kind == AF_C_FLOAT) {
        if (s->fp < 8) return (CPlace){ s->fp++, 0 };
    } else if (s->gp < 8) {
        return (CPlace){ s->gp++, 0 };
    }
    uint32_t size = width(a);
    s->stack = (s->stack + size - 1) & ~(size - 1);
    CPlace p = { -1, s->stack };
    s->stack += size;
    return p;
}

/* Save incoming arguments into cells. stack is where the caller's stack arguments are. */
static void receive(MeBuilder *m, int t, const AfCArg *args, int count, CState s, AfMem stack,
                    AfMem cells) {
    for (int i = 0; i < count; ++i) {
        CPlace p = place(&s, args[i]);
        int reg = p.reg;
        if (reg >= 0 && args[i].kind == AF_C_FLOAT) {
            if (width(args[i]) < 8) af_store(m, t, 31, cell(cells, i), 8);
            af_store_fp(m, t, reg, cell(cells, i), width(args[i]));
            continue;
        }
        if (reg < 0) {
            af_load(m, t, 9, af_at(stack, p.stack), width(args[i]));
            reg = 9;
        } else if (width(args[i]) < 8) {        /* the upper bits are not defined */
            put(m, t, 0xD3400000u | (8 * width(args[i]) - 1) << 10 | (uint32_t)reg << 5 | (uint32_t)reg);
        }
        af_store(m, t, reg, cell(cells, i), 8);
    }
}

/* Pass cells and call the block in the slot. Cells and block are not on the stack. */
static void call_block(MeBuilder *m, int t, AfMem block, const AfCArg *args, int count, AfMem cells) {
    CState s = { .gp = 1 }, again = s;
    for (int i = 0; i < count; ++i) (void)place(&s, args[i]);
    uint32_t bytes = (s.stack + 15) & ~15u;
    if (bytes) put(m, t, me_sub_imm(31, 31, bytes));
    for (int i = 0; i < count; ++i) {
        CPlace p = place(&again, args[i]);
        uint32_t size = width(args[i]);
        if (p.reg < 0) {
            af_load(m, t, 9, cell(cells, i), size);
            af_store(m, t, 9, (AfMem){ 31, p.stack }, size);
        } else if (args[i].kind == AF_C_FLOAT) {
            af_load_fp(m, t, p.reg, cell(cells, i), size);
        } else {
            uint32_t r = (uint32_t)p.reg;
            af_load(m, t, p.reg, cell(cells, i), 8);
            /* The caller extends small integers to 32 bits: sxtb or sxth. */
            if (args[i].is_signed && size < 4)
                put(m, t, 0x13000000u | (8 * size - 1) << 10 | r << 5 | r);
        }
    }
    af_load(m, t, 0, block, 8);
    af_load(m, t, 16, (AfMem){ 0, BLOCK_INVOKE }, 8);
    put(m, t, 0xD63F0200u);                         /* blr x16 */
    if (bytes) put(m, t, me_add_imm(31, 31, bytes));
}

/* Own the objects among the cells. */
static void own(MeBuilder *m, int t, const AfCArg *args, int count, AfMem cells) {
    for (int i = 0; i < count; ++i) {
        if (!counted(args[i])) continue;
        af_load(m, t, 0, cell(cells, i), 8);
        me_emit_bl(m, t, args[i].kind == AF_C_BLOCK ? "__Block_copy" : "_objc_retain");
        if (args[i].kind == AF_C_BLOCK) af_store(m, t, 0, cell(cells, i), 8);
    }
}

/* A C function. x20 and x21 are saved because Swift code uses them. The caller's stack
 * arguments are at x29 + 16. */
static void enter(MeBuilder *m, int t, uint32_t bytes) {
    put(m, t, 0xA9BE57F4u);                         /* stp x20, x21, [sp, #-32]! */
    put(m, t, 0xA9017BFDu);                         /* stp x29, x30, [sp, #16] */
    put(m, t, me_add_imm(29, 31, 16));
    if (bytes) put(m, t, me_sub_imm(31, 31, bytes));
}

static void leave(MeBuilder *m, int t, uint32_t bytes) {
    if (bytes) put(m, t, me_add_imm(31, 31, bytes));
    put(m, t, 0xA9417BFDu);                         /* ldp x29, x30, [sp, #16] */
    put(m, t, 0xA8C257F4u);                         /* ldp x20, x21, [sp], #32 */
    put(m, t, 0xD65F03C0u);
}

/* ---- Import ---- */

/* A single value resumes the continuation itself. Several travel in a heap array whose
 * address does, so that a second call cannot touch the context of the first. */
static int results_of(const AfCompletion *c) { return c->count - (c->error != 0); }

static AfContinuationType wait_type(const AfCompletion *c) {
    return (AfContinuationType){ .result = word_type(), .throwing = c->error != 0, .checked = true };
}

static void define_invoke(AfModule *mod, const AfCompletion *c) {
    MeBuilder *m = &mod->mod->me;
    int t = mod->text, n = c->count;
    cg_emit_align_text(mod->mod);
    me_def_here(m, c->invoke, t, false, false, false);
    uint32_t bytes = (8 * (uint32_t)n + 24 + 15) & ~15u;
    AfMem cells = { 31, 24 }, box = { 31, 0 }, handle = { 31, 8 }, value = { 31, 16 };
    enter(m, t, bytes);
    af_load(m, t, 9, (AfMem){ 0, BLOCK_BOX }, 8);
    af_store(m, t, 9, box, 8);
    /* x9 is free again, and no argument register was touched. */
    receive(m, t, c->args, n, (CState){ .gp = 1 }, (AfMem){ 29, 16 }, cells);
    af_box_field(m, t, &c->box, box, 1, handle);
    size_t failed = 0, done = 0;
    if (c->error) {
        af_load(m, t, 0, cell(cells, c->error - 1), 8);
        failed = me_emit_cbnz_x_ph(m, t, 0);
    }
    own(m, t, c->args, n, cells);
    int results = results_of(c);
    if (results > 1) {
        me_emit_mov_imm64(m, t, 0, 8 * (uint64_t)n);
        put(m, t, 0x92800000u | 1u);
        me_emit_bl(m, t, "_swift_slowAlloc");
        af_store(m, t, 0, value, 8);
        for (int i = 0; i < n; ++i) {
            af_load(m, t, 9, cell(cells, i), 8);
            af_store(m, t, 9, (AfMem){ 0, 8 * (uint32_t)i }, 8);
        }
    } else if (results) {
        int only = c->error == 1;
        af_load(m, t, 9, cell(cells, only), 8);
        af_store(m, t, 9, value, 8);
    } else {
        af_store(m, t, 31, value, 8);
    }
    af_resume_returning(m, t, wait_type(c), handle, &value);
    if (c->error) {
        done = me_emit_b_ph(m, t);
        me_patch_cb(m, t, failed, here(m, t));
        me_emit_bl(m, t, "_objc_retain");           /* an NSError is an `any Error` */
        af_store(m, t, 0, value, 8);
        af_resume_throwing(m, t, wait_type(c), handle, value);
        me_patch_b(m, t, done, here(m, t));
    }
    leave(m, t, bytes);
}

/* Copying the block shares the box, destroying it releases the box. */
static void define_helpers(AfModule *mod) {
    MeBuilder *m = &mod->mod->me;
    int t = mod->text;
    if (me_find_sym(m, "l_async_block_copy") >= 0) return;
    cg_emit_align_text(mod->mod);
    me_def_here(m, "l_async_block_copy", t, false, false, false);
    af_load(m, t, 0, (AfMem){ 1, BLOCK_BOX }, 8);
    me_emit_b(m, t, "_swift_retain");
    me_def_here(m, "l_async_block_dispose", t, false, false, false);
    af_load(m, t, 0, (AfMem){ 0, BLOCK_BOX }, 8);
    me_emit_b(m, t, "_swift_release");
}

bool af_completion_define(AfModule *mod, AfCompletion *c, const char *symbol,
                          const AfCArg *args, int count, int error, const char *signature) {
    MeBuilder *m = &mod->mod->me;
    memset(c, 0, sizeof(*c));
    if (!me_ok(m) || !valid(m, args, count)) return false;
    if (mod->open) return me_fail(m, "async completion: define a handler outside of functions");
    if (error < 0 || error > count || (error && args[error - 1].kind != AF_C_OBJECT))
        return me_fail(m, "async completion: the error must be an object argument");
    c->args = malloc((size_t)(count ? count : 1) * sizeof(*c->args));
    if (!c->args) return me_fail(m, "async completion: out of memory");
    if (count) memcpy(c->args, args, (size_t)count * sizeof(*args));
    c->count = count;
    c->error = error;
    c->has_signature = signature != NULL;
    c->descriptor = join(m, symbol, "Bd");
    c->invoke = join(m, symbol, "Bi");
    char *box = join(m, symbol, "Bb");
    /* The checked continuation, behind its metadata. */
    AfCapture captures[2] = { { word_type(), 0 }, { { 0 }, 1 } };
    if (box) af_box_define(mod, &c->box, box, captures, 2);
    free(box);
    if (!me_ok(m) || !af_free_symbol(m, c->invoke) || !af_free_symbol(m, c->descriptor)) return false;
    define_helpers(mod);
    define_invoke(mod, c);
    char text[64];
    if (signature) cg_emit_cstring(mod->mod, signature, strlen(signature), text, sizeof(text));
    int data = mod->mod->secs.data_const;
    me_align(m, data, 3);
    me_def_here(m, c->descriptor, data, false, false, false);
    me_emit_u64(m, data, 0);
    me_emit_u64(m, data, BLOCK_SIZE);
    me_emit_ptr(m, data, "l_async_block_copy");
    me_emit_ptr(m, data, "l_async_block_dispose");
    if (signature) me_emit_ptr(m, data, text);
    return me_ok(m);
}

void af_completion_free(AfCompletion *c) {
    free(c->args);
    free(c->descriptor);
    free(c->invoke);
    af_box_free(&c->box);
    memset(c, 0, sizeof(*c));
}

void af_completion_begin(AfFunc *f, const AfCompletion *c, AfCompletionCall *call) {
    memset(call, 0, sizeof(*call));
    MeBuilder *m = af_builder(f);
    if (!m || !me_ok(m)) return;
    int t = af_text(f);
    call->block = af_slot(f, BLOCK_SIZE, 8);
    call->values = af_slot(f, 8 * (uint32_t)(c->count ? c->count : 1), 8);
    call->packed = af_slot(f, 8, 8);
    AfContinuation *w = &call->wait;
    w->type = wait_type(c);
    w->function = c->error ? "_createCheckedThrowingContinuation(_:)" : "_createCheckedContinuation(_:)";
    w->result = call->packed;
    if (c->error) {
        call->error = w->error = af_slot(f, 8, 8);
        call->thrown = w->thrown = af_block(f);
    }
    af_continuation_begin(f, w);

    /* The box takes the continuation, so only its memory is left to free. */
    AfMem object = af_at(call->block, BLOCK_BOX);
    AfValue parts[2] = { af_value(w->metadata), af_value_at(w->handle) };
    af_box_make(m, t, &c->box, parts, object);
    af_load(m, t, 0, w->handle, 8);
    me_emit_bl(m, t, "_swift_task_dealloc");
    w->type.checked = false;

    af_meta(m, t, 9, (AfMeta){ .kind = AF_META_SYMBOL, .symbol = "__NSConcreteStackBlock" });
    af_store(m, t, 9, call->block, 8);
    /* Has copy helpers, and a signature. */
    me_emit_mov_imm64(m, t, 9, c->has_signature ? 0x42000000u : 0x02000000u);
    af_store(m, t, 9, af_at(call->block, BLOCK_FLAGS), 8);
    me_emit_adr_sym(m, t, 9, c->invoke);
    af_store(m, t, 9, af_at(call->block, BLOCK_INVOKE), 8);
    me_emit_adr_sym(m, t, 9, c->descriptor);
    af_store(m, t, 9, af_at(call->block, BLOCK_DESCRIPTOR), 8);
}

void af_completion_await(AfFunc *f, const AfCompletion *c, AfCompletionCall *call) {
    MeBuilder *m = af_builder(f);
    if (!m || !me_ok(m)) return;
    int t = af_text(f);
    af_load(m, t, 0, af_at(call->block, BLOCK_BOX), 8);
    me_emit_bl(m, t, "_swift_release");
    af_continuation_await(f, &call->wait);
    int results = results_of(c);
    if (results > 1) {
        af_load(m, t, 0, call->packed, 8);
        for (int i = 0; i < c->count; ++i) {
            af_load(m, t, 9, (AfMem){ 0, 8 * (uint32_t)i }, 8);
            af_store(m, t, 9, cell(call->values, i), 8);
        }
        put(m, t, 0x92800000u | 1u);
        put(m, t, 0x92800000u | 2u);
        me_emit_bl(m, t, "_swift_slowDealloc");
        return;
    }
    if (c->error) af_store(m, t, 31, cell(call->values, c->error - 1), 8);
    if (results) {
        af_load(m, t, 9, call->packed, 8);
        af_store(m, t, 9, cell(call->values, c->error == 1), 8);
    }
}

/* ---- Export ---- */

/* The method's own arguments, then self, then the handler. */
static int captures_of(const AfExport *e) { return e->method->nparams + 1; }

static uint32_t size_of(AfType type) { return type.abi ? cg_abi_layout_of(type.abi).size : UINT32_MAX; }

static AfMem value_slot(AfFunc *f, AfType type) {
    CgAbiLayout l = cg_abi_layout_of(type.abi);
    return af_slot(f, l.size, l.align ? l.align : 1);
}

static bool check_bridge(MeBuilder *m, const AfBridge *b, AfCArg c, AfType swift, bool to_swift) {
    if (!b || !b->symbol)
        return size_of(swift) == width(c) || me_fail(m, "async completion: this value needs a bridge");
    const AfPlan *p = b->plan;
    if (!p || !p->synchronous || p->context || p->error != AF_NO_ERROR || p->nresults != 1 || p->nparams != 1)
        return me_fail(m, "async completion: invalid bridge");
    AfType from = p->params[0].type, to = p->results[0].type;
    if (size_of(from) != (to_swift ? width(c) : size_of(swift)) ||
        size_of(to) != (to_swift ? size_of(swift) : width(c)))
        return me_fail(m, "async completion: a bridge does not fit its value");
    return true;
}

static void bridge(AfFunc *f, const AfBridge *b, AfValue from, AfValue to) {
    AfCallArgs args = { .params = &from, .generics = b->generics, .results = &to };
    af_invoke(f, b->plan, (AfCallee){ .kind = AF_CALLEE_SYMBOL, .symbol = b->symbol }, &args);
}

/* The operation of the task: () async -> () with the captures as its context. */
static void define_body(AfModule *mod, const AfExport *e, const AfBox *box, const char *symbol) {
    MeBuilder *m = &mod->mod->me;
    const AfPlan *p = e->method;
    int nargs = p->nparams - e->has_self, results = p->nresults;
    bool throws = p->error != AF_NO_ERROR;
    AfSlotType nothing = { .indirect = true };
    AfPlan body = {0};
    AfArgs in = {0};
    AfValue *params = calloc((size_t)p->nparams + 1, sizeof(*params));
    AfValue *values = calloc((size_t)results + 1, sizeof(*values));
    bool *drop = calloc((size_t)p->nparams + 1, sizeof(*drop));
    AfCArg *reply = calloc((size_t)results + 1, sizeof(*reply));
    AfFunc *f = NULL;
    if (!params || !values || !drop || !reply) { me_fail(m, "async completion: out of memory"); goto done; }
    if (!af_plan(m, &(AfSignature){ .results = &nothing, .nresults = 1, .context = true }, &body)) goto done;
    f = af_enter_plan(mod, &body, symbol, AF_LOCAL, &in);
    if (!f || !me_ok(m)) goto done;
    int t = af_text(f);

    AfMem handler = af_slot(f, 8, 8), cells = af_slot(f, 8 * (uint32_t)(results + 1), 8);
    af_load(m, t, 9, in.context, 8);
    af_load(m, t, 9, (AfMem){ 9, box->offsets[box->count - 1] }, 8);
    af_store(m, t, 9, handler, 8);
    for (int i = 0; i < p->nparams; ++i) {
        AfType type = p->params[i].type;
        AfValue given = af_box_field(m, t, box, in.context, i, af_slot(f, 8, 8));
        const AfBridge *b = i < nargs && e->arg_bridges ? &e->arg_bridges[i] : NULL;
        params[i] = given;
        if (b && b->symbol) {
            params[i] = af_value(value_slot(f, type));
            bridge(f, b, given, params[i]);
            drop[i] = !p->params[i].owned;
        } else if (p->params[i].owned) {
            params[i] = af_value(value_slot(f, type));
            af_copy_value(m, t, type, params[i], given);
        }
    }
    for (int i = 0; i < results; ++i) {
        values[i] = af_value(value_slot(f, p->results[i].type));
        reply[i] = e->results[i];
    }
    reply[results] = (AfCArg){ .kind = AF_C_OBJECT };
    AfCallArgs args = { .params = params, .results = values };
    if (throws) {
        args.error = af_value(af_slot(f, 8, 8));
        args.on_error = af_block(f);
    }
    af_invoke(f, p, e->callee, &args);
    for (int i = 0; i < p->nparams; ++i)
        if (drop[i]) af_destroy_value(m, t, p->params[i].type, params[i]);

    for (int i = 0; i < results; ++i) {
        const AfBridge *b = e->result_bridges ? &e->result_bridges[i] : NULL;
        af_store(m, t, 31, cell(cells, i), 8);
        if (b && b->symbol) {
            bridge(f, b, values[i], af_value(cell(cells, i)));
            af_destroy_value(m, t, p->results[i].type, values[i]);
        } else {
            af_load(m, t, 9, values[i].mem, width(reply[i]));
            af_store(m, t, 9, cell(cells, i), 8);
        }
    }
    af_store(m, t, 31, cell(cells, results), 8);
    AfBlock silent = af_block(f);
    af_load(m, t, 9, handler, 8);
    af_branch_zero(f, 9, true, true, silent);
    call_block(m, t, handler, reply, results + throws, cells);
    af_jump(f, silent);
    af_place(f, silent);
    for (int i = 0; i < results; ++i)
        if (counted(reply[i])) af_destroy_value(m, t, object_type(), af_value(cell(cells, i)));
    af_give(f, &body, &in, NULL);

    if (throws) {
        af_place(f, args.on_error);
        for (int i = 0; i < p->nparams; ++i)
            if (drop[i]) af_destroy_value(m, t, p->params[i].type, params[i]);
        AfBlock ignored = af_block(f);
        af_load(m, t, 9, handler, 8);
        af_branch_zero(f, 9, true, true, ignored);
        af_load(m, t, 0, args.error.mem, 8);        /* borrowed */
        me_emit_bl(m, t, "_$s10Foundation22_convertErrorToNSErrorySo0E0Cs0C0_pF");
        af_store(m, t, 0, cell(cells, results), 8);
        for (int i = 0; i < results; ++i) af_store(m, t, 31, cell(cells, i), 8);
        call_block(m, t, handler, reply, results + 1, cells);
        af_load(m, t, 0, cell(cells, results), 8);
        me_emit_bl(m, t, "_objc_release");
        af_jump(f, ignored);
        af_place(f, ignored);
        af_load(m, t, 0, args.error.mem, 8);
        me_emit_bl(m, t, "_swift_errorRelease");
        af_give(f, &body, &in, NULL);
    }
done:
    if (f) af_end(f);
    af_args_free(&in);
    af_plan_free(&body);
    free(params);
    free(values);
    free(drop);
    free(reply);
}

/* The method itself: capture everything, start the task, return. */
static void define_entry(AfModule *mod, const AfExport *e, const AfBox *box, const char *descriptor,
                         const AfCArg *given, int count) {
    MeBuilder *m = &mod->mod->me;
    int t = mod->text, nargs = count - 1;
    uint32_t bytes = (AF_TASK_SCRATCH + 40 + 8 * (uint32_t)count + 15) & ~15u;
    AfMem scratch = { 31, 0 }, thick = { 31, AF_TASK_SCRATCH }, nothing = af_at(thick, 16),
          object = af_at(thick, 24), self = af_at(thick, 32), cells = af_at(thick, 40);
    AfValue *parts = calloc((size_t)count + 1, sizeof(*parts));
    if (!parts) { me_fail(m, "async completion: out of memory"); return; }
    if (!af_free_symbol(m, e->symbol)) { free(parts); return; }
    cg_emit_align_text(mod->mod);
    me_def_here(m, e->symbol, t, e->linkage != AF_LOCAL, e->linkage == AF_WEAK_PRIVATE_EXTERN,
                e->linkage == AF_PRIVATE_EXTERN || e->linkage == AF_WEAK_PRIVATE_EXTERN);
    enter(m, t, bytes);
    af_store(m, t, 0, self, 8);
    receive(m, t, given, count, (CState){ .gp = 2 }, (AfMem){ 29, 16 }, cells);
    own(m, t, given, count, cells);
    int n = 0;
    for (int i = 0; i < nargs; ++i) parts[n++] = af_value(cell(cells, i));
    if (e->has_self) {
        af_load(m, t, 0, self, 8);
        me_emit_bl(m, t, "_objc_retain");
        parts[n++] = af_value(self);
    }
    parts[n++] = af_value(cell(cells, nargs));
    af_box_make(m, t, box, parts, object);
    af_closure(m, t, descriptor, &object, thick);
    af_meta(m, t, 9, (AfMeta){ .kind = AF_META_SYMBOL, .symbol = "_$sytN" });
    af_store(m, t, 9, nothing, 8);
    af_task_create(m, t, &(AfTaskInit){ .operation = thick, .result = { .kind = AF_META_MEM, .mem = nothing },
                                        .scratch = scratch }, NULL);
    leave(m, t, bytes);
    free(parts);
}

bool af_export_completion(AfModule *mod, const AfExport *e) {
    MeBuilder *m = &mod->mod->me;
    const AfPlan *p = e->method;
    if (!me_ok(m)) return false;
    if (mod->open) return me_fail(m, "async completion: export a method outside of functions");
    if (p->synchronous || p->context || p->ngenerics || p->error == AF_TYPED_ERROR ||
        e->callee.kind != AF_CALLEE_SYMBOL || (e->has_self && !p->nparams))
        return me_fail(m, "async completion: this method cannot be exported");
    int nargs = p->nparams - e->has_self, count = nargs + 1;
    if (!valid(m, e->args, nargs) || !valid(m, e->results, p->nresults)) return false;
    for (int i = 0; i < nargs; ++i)
        if (!check_bridge(m, e->arg_bridges ? &e->arg_bridges[i] : NULL, e->args[i], p->params[i].type, true))
            return false;
    for (int i = 0; i < p->nresults; ++i)
        if (!check_bridge(m, e->result_bridges ? &e->result_bridges[i] : NULL, e->results[i],
                          p->results[i].type, false))
            return false;
    if (e->has_self && (p->self != nargs || p->param_routes[nargs].address))
        return me_fail(m, "async completion: self must be an object or a class");

    AfCArg *given = calloc((size_t)count, sizeof(*given));
    AfCapture *captures = calloc((size_t)captures_of(e), sizeof(*captures));
    char *body = join(m, e->symbol, "Ub"), *descriptor = join(m, e->symbol, "UbTu"), *name = join(m, e->symbol, "Ux");
    AfBox box = {0};
    if (!given || !captures) me_fail(m, "async completion: out of memory");
    if (me_ok(m)) {
        int n = 0;
        if (nargs) memcpy(given, e->args, (size_t)nargs * sizeof(*given));
        given[nargs] = (AfCArg){ .kind = AF_C_BLOCK };
        for (int i = 0; i < nargs; ++i)
            captures[n++].type = counted(given[i]) ? object_type() : word_type();
        if (e->has_self) captures[n++].type = object_type();
        captures[n++].type = object_type();
        if (af_box_define(mod, &box, name, captures, n)) {
            define_body(mod, e, &box, body);
            define_entry(mod, e, &box, descriptor, given, count);
        }
    }
    af_box_free(&box);
    free(given);
    free(captures);
    free(body);
    free(descriptor);
    free(name);
    return me_ok(m);
}
