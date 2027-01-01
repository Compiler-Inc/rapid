#include "async_continuation.h"

/*
 * The runtime's continuation context, 64 bytes, begins like any async context:
 *   0 parent context      8 resume address      16 flags      24 synchronization
 *   32 error              40 address of the result            48 executor pair
 * The handle of an UnsafeContinuation is the suspended task. Its word at 64 points
 * to that context while the task waits.
 */
enum { CC_SIZE = 64, CC_ERROR = 32, CC_RESULT = 40, TASK_CONTEXT = 64 };

#define ERROR_LIST "_af_error_protocols"

static void word(MeBuilder *m, int t, uint32_t w) { me_emit_u32(m, t, w); }
static void mov(MeBuilder *m, int t, int to, int from) {
    if (to != from) word(m, t, me_mov_x(to, from));
}
static size_t here(MeBuilder *m, int t) {
    MeSec *s = me_section(m, t);
    return s ? s->len : 0;
}
static AfMeta symbol(const char *name) { return (AfMeta){.kind = AF_META_SYMBOL, .symbol = name}; }
static AfMeta stored(AfMem mem) { return (AfMeta){.kind = AF_META_MEM, .mem = mem}; }

/* ---- Scratch space, metadata and values ---- */

void afq_open(Afq *q, MeBuilder *m, int text, uint32_t words) {
    *q = (Afq){.m = m, .t = text, .bytes = (words * 8 + 15) & ~15u};
    if (q->bytes > 4080) { me_fail(m, "too many scratch words"); q->bytes = 0; }
    if (q->bytes) word(m, text, me_sub_imm(31, 31, q->bytes));
    word(m, text, me_add_imm(21, 31, 0));
}

void afq_close(Afq *q) { word(q->m, q->t, me_add_imm(31, 21, q->bytes)); }

AfMem afq_word(Afq *q) {
    AfMem mem = {.base = 21, .off = q->used};
    if (q->bytes - q->used < 8) me_fail(q->m, "out of scratch words");
    else q->used += 8;
    return mem;
}

AfMem afq_mem(Afq *q, AfMem mem) {
    if (mem.base == 31) return (AfMem){.base = 21, .off = mem.off + q->bytes};
    if (mem.base != 19 && !(mem.base >= 22 && mem.base <= 29))
        me_fail(q->m, "operand has a volatile base register");
    return mem;
}

bool afq_slot(AfFunc *f, AfMem mem) {
    return mem.base == 22 || me_fail(af_builder(f), "suspending operand is not a context slot");
}

AfMeta afq_settle(Afq *q, AfMeta meta) {
    if (meta.kind == AF_META_MEM) {
        if (meta.mem.base != 21) meta.mem = afq_mem(q, meta.mem); /* else settled before */
        return meta;
    }
    if (!meta.symbol || !*meta.symbol) {
        me_fail(q->m, "operation needs type metadata");
        return meta;
    }
    if (meta.kind == AF_META_SYMBOL) return meta;
    AfMem mem = afq_word(q);
    af_meta(q->m, q->t, 0, meta);
    af_store(q->m, q->t, 0, mem, 8);
    return stored(mem);
}

/* any Error has no exported metadata symbol. The runtime unifies the result. */
static void error_type(MeBuilder *m, int t) {
    if (me_find_sym(m, ERROR_LIST) < 0) {
        int data = me_sec(m, "__DATA", "__const", 3, S_REGULAR);
        if (data < 0) return;
        me_align(m, data, 3);
        me_def_here(m, ERROR_LIST, data, false, false, false);
        me_emit_ptr(m, data, "_$ss5ErrorMp");
    }
    word(m, t, me_movz_w(0, 1)); /* no class constraint */
    word(m, t, me_movz_x(1, 0)); /* no superclass */
    word(m, t, me_movz_x(2, 1));
    me_emit_adr_sym(m, t, 3, ERROR_LIST);
    me_emit_bl(m, t, "_swift_getExistentialTypeMetadata");
}

AfqFailure afq_settle_failure(Afq *q, AfqFailure e) {
    if (e.kind == AFQ_NEVER) {
        e.type = symbol("_$ss5NeverON");
        e.witness = symbol("_$ss5NeverOs5ErrorsWP");
    } else if (e.kind == AFQ_ANY_ERROR) {
        AfMem mem = afq_word(q);
        error_type(q->m, q->t);
        af_store(q->m, q->t, 0, mem, 8);
        e.type = stored(mem);
        e.witness = symbol("_$ss5ErrorWS");
    }
    return e;
}

void afq_apply(Afq *q, const char *accessor, AfMeta element, AfqFailure e) {
    word(q->m, q->t, me_movz_x(0, 0)); /* complete metadata */
    af_meta(q->m, q->t, 1, element);
    if (e.kind != AFQ_NO_FAILURE) {
        af_meta(q->m, q->t, 2, e.type);
        af_meta(q->m, q->t, 3, e.witness);
    }
    me_emit_bl(q->m, q->t, accessor);
}

void afq_alloca(Afq *q) {
    word(q->m, q->t, 0xf85f8009u); /* ldur x9, [x0, #-8] */
    word(q->m, q->t, me_ldr_x_imm(9, 9, AFQ_SIZE));
    word(q->m, q->t, me_add_imm(9, 9, 15));
    word(q->m, q->t, 0x927ced29u); /* and x9, x9, #~15 */
    af_meta(q->m, q->t, 16, symbol("___chkstk_darwin")); /* keeps x0-x15 */
    word(q->m, q->t, 0xd63f0200u); /* blr x16 */
    word(q->m, q->t, 0xcb2963ffu); /* sub sp, sp, x9 */
    word(q->m, q->t, me_add_imm(0, 31, 0));
}

void afq_witness(MeBuilder *m, int t, int metadata, uint32_t offset) {
    word(m, t, 0xf85f8000u | ((uint32_t)metadata << 5) | 9); /* ldur x9, [metadata, #-8] */
    word(m, t, me_ldr_x_imm(9, 9, offset));
    word(m, t, 0xd63f0120u); /* blr x9 */
}

void afq_value(MeBuilder *m, int t, int reg, const CgAbiType *abi, AfMem value) {
    if (abi) af_address(m, t, reg, value);
    else af_load(m, t, reg, value, 8);
}

static bool resilient(const CgAbiLayout *l) {
    return l->is_resilient || l->resilience != CG_ABI_FIXED;
}

bool afq_empty(AfType type) {
    if (!type.abi) return false;
    CgAbiLayout l = cg_abi_layout_of(type.abi);
    return !resilient(&l) && !l.size;
}

void afq_take(MeBuilder *m, int t, AfType type, AfMem value) {
    if (type.abi) {
        CgAbiLayout l = cg_abi_layout_of(type.abi);
        if (resilient(&l)) {
            me_fail(m, "resilient type described with a fixed layout");
            return;
        }
        if (!l.is_non_bitwise_takable) {
            if (l.size > 256) {
                af_address(m, t, 1, value);
                me_emit_mov_imm64(m, t, 2, l.size);
                me_emit_bl(m, t, "_memcpy");
                return;
            }
            for (uint32_t off = 0, n; off < l.size; off += n) {
                n = l.size - off >= 8 ? 8 : l.size - off >= 4 ? 4 : l.size - off >= 2 ? 2 : 1;
                af_load(m, t, 9, af_at(value, off), n);
                af_store(m, t, 9, (AfMem){.base = 0, .off = off}, n);
            }
            return;
        }
    }
    afq_value(m, t, 1, type.abi, value);
    af_meta(m, t, 2, type.meta);
    afq_witness(m, t, 2, AFQ_TAKE);
}

/* ---- Types ---- */

static AfqFailure failure_of(AfContinuationType type) {
    return (AfqFailure){.kind = type.throwing ? AFQ_ANY_ERROR : AFQ_NEVER};
}

/* Whether an operation that moves a T needs its metadata. */
static bool needs_meta(AfContinuationType type) {
    if (type.checked || !type.result.abi) return true;
    return cg_abi_layout_of(type.result.abi).is_non_bitwise_takable;
}

void af_continuation_metadata(MeBuilder *m, int text, AfContinuationType type) {
    Afq q;
    afq_open(&q, m, text, 4);
    AfMeta result = afq_settle(&q, type.result.meta);
    AfqFailure failure = afq_settle_failure(&q, failure_of(type));
    afq_apply(&q, type.checked ? "_$sScCMa" : "_$sSccMa", result, failure);
    afq_close(&q);
}

/* A String literal in x0 and x1. */
static void literal(MeBuilder *m, int t, const char *s) {
    size_t n = strlen(s);
    uint64_t lo, hi;
    if (me_pack_small_ascii_string(s, n, &lo, &hi)) {
        me_emit_mov_imm64(m, t, 0, lo);
        me_emit_mov_imm64(m, t, 1, hi);
        return;
    }
    bool ascii = true;
    for (size_t i = 0; i < n; ++i) ascii = ascii && (unsigned char)s[i] < 0x80;
    int data = me_sec(m, "__TEXT", "__cstring", 0, S_CSTRING_LITERALS);
    if (data < 0) return;
    char name[48];
    snprintf(name, sizeof(name), "l_.af_function.%zu", here(m, data));
    me_def_here(m, name, data, false, false, false);
    me_emit_cstr(m, data, s);
    me_emit_adr_sym(m, t, 0, name);
    me_emit_mov_imm64(m, t, 1, n);
    word(m, t, me_movz_w(2, ascii));
    me_emit_bl(m, t, "_$sSS21_builtinStringLiteral17utf8CodeUnitCount7isASCIISSBp_BwBi1_tcfC");
}

/* ---- Suspending ---- */

void af_continuation_begin(AfFunc *f, AfContinuation *c) {
    MeBuilder *m = af_builder(f);
    int t = af_text(f);
    bool empty = afq_empty(c->type.result);
    if (!empty) afq_slot(f, c->result);
    if (c->has_executor) afq_slot(f, c->executor);
    if (c->type.throwing) afq_slot(f, c->error);
    c->context = af_slot(f, CC_SIZE, 16);
    c->handle = af_slot(f, 8, 8);
    c->metadata = c->handle;
    c->state = 1;

    /* The checked wrapper has a run-time size, so it lives in task memory. */
    AfMem raw = c->handle, name = raw;
    if (c->type.checked) {
        if (!c->function) {
            me_fail(m, "checked continuation without a function name");
            return;
        }
        c->metadata = af_slot(f, 8, 8);
        raw = af_slot(f, 8, 8);
        name = af_slot(f, 16, 8);
        af_continuation_metadata(m, t, c->type);
        af_store(m, t, 0, c->metadata, 8);
        word(m, t, 0xf85f8009u); /* ldur x9, [x0, #-8] */
        word(m, t, me_ldr_x_imm(9, 9, AFQ_SIZE));
        word(m, t, me_add_imm(9, 9, 15));
        word(m, t, 0x927ced20u); /* and x0, x9, #~15 */
        me_emit_bl(m, t, "_swift_task_alloc");
        af_store(m, t, 0, c->handle, 8);
        literal(m, t, c->function);
        af_store(m, t, 0, name, 8);
        af_store(m, t, 1, af_at(name, 8), 8);
    }

    c->at = af_resume_point(f);
    af_store(m, t, 22, c->context, 8);
    af_resume_address(f, 9, c->at);
    af_store(m, t, 9, af_at(c->context, 8), 8);
    if (!empty) {
        afq_value(m, t, 9, c->type.result.abi, c->result);
        af_store(m, t, 9, af_at(c->context, CC_RESULT), 8);
    }
    af_address(m, t, 0, c->context);
    word(m, t, me_movz_x(1, c->type.throwing));
    me_emit_bl(m, t, "_swift_continuation_init");
    af_store(m, t, 0, raw, 8);

    if (c->type.checked) {
        /* CheckedContinuation.init(continuation:function:) consumes the String. */
        Afq q;
        afq_open(&q, m, t, 4);
        AfMeta result = afq_settle(&q, c->type.result.meta);
        AfqFailure failure = afq_settle_failure(&q, failure_of(c->type));
        af_load(m, t, 0, raw, 8);
        af_load(m, t, 1, name, 8);
        af_load(m, t, 2, af_at(name, 8), 8);
        af_meta(m, t, 3, result);
        af_meta(m, t, 4, failure.type);
        af_meta(m, t, 5, failure.witness);
        af_load(m, t, 8, c->handle, 8);
        me_emit_bl(m, t, "_$sScC12continuation8functionScCyxq_GSccyxq_G_SStcfC");
        afq_close(&q);
    }
}

void af_continuation_call(AfFunc *f, const AfContinuation *c, AfMem body) {
    MeBuilder *m = af_builder(f);
    int t = af_text(f);
    if (c->state != 1) me_fail(m, "continuation body outside its scope");
    /* Either kind arrives in x0: a loadable pointer, or a resilient struct's address. */
    af_load(m, t, 9, body, 8);
    af_load(m, t, 20, af_at(body, 8), 8);
    af_load(m, t, 0, c->handle, 8);
    word(m, t, 0xd63f0120u); /* blr x9 */
}

void af_continuation_await(AfFunc *f, AfContinuation *c) {
    MeBuilder *m = af_builder(f);
    int t = af_text(f);
    if (c->state != 1) {
        me_fail(m, "continuation awaited outside its scope");
        return;
    }
    c->state = 2;
    if (c->type.checked) {
        /* Dropping the last reference before a resume is what reports a leak. */
        af_load(m, t, 0, c->handle, 8);
        af_load(m, t, 1, c->metadata, 8);
        afq_witness(m, t, 1, AFQ_DESTROY);
        af_load(m, t, 0, c->handle, 8);
        me_emit_bl(m, t, "_swift_task_dealloc");
    }
    af_address(m, t, 0, c->context);
    af_suspend(f, &(AfSuspend){.symbol = "_swift_continuation_await", .resume_reg = -1,
                               .context_reg = -1, .resumes_callee = true, .at = c->at});
    if (c->has_executor) af_hop(f, c->executor);
    if (!c->type.throwing) return;
    AfBlock returned = af_block(f);
    af_load(m, t, 9, af_at(c->context, CC_ERROR), 8);
    af_branch_zero(f, 9, true, true, returned);
    af_load(m, t, 9, af_at(c->context, CC_ERROR), 8);
    af_store(m, t, 9, c->error, 8);
    af_jump(f, c->thrown);
    af_place(f, returned);
}

/* ---- Resuming ---- */

static void resume_checked(Afq *q, AfContinuationType type, AfMem handle, bool throwing,
                           const AfMem *value, bool is_address) {
    MeBuilder *m = q->m;
    int t = q->t;
    AfMeta result = afq_settle(q, type.result.meta);
    AfqFailure failure = afq_settle_failure(q, failure_of(type));
    afq_apply(q, "_$sScCMa", result, failure);
    mov(m, t, 1, 0);
    if (!value) af_address(m, t, 0, (AfMem){.base = 21});
    else if (is_address) af_load(m, t, 0, *value, 8);
    else af_address(m, t, 0, *value);
    af_load(m, t, 20, handle, 8);
    me_emit_bl(m, t, throwing ? "_$sScC6resume8throwingyq_n_tF" : "_$sScC6resume9returningyxn_tF");
}

static void resume_value(Afq *q, AfContinuationType type, AfMem handle, const AfMem *value,
                         bool is_address) {
    MeBuilder *m = q->m;
    int t = q->t;
    if (type.checked) {
        resume_checked(q, type, handle, false, value, is_address);
        return;
    }
    if (value && !afq_empty(type.result)) {
        if (needs_meta(type)) type.result.meta = afq_settle(q, type.result.meta);
        AfMem from = *value;
        if (is_address && type.result.abi) {
            /* The value sits inside another one that is only known by address. */
            af_load(m, t, 20, from, 8);
            from = (AfMem){.base = 20};
        }
        af_load(m, t, 9, handle, 8);
        word(m, t, me_ldr_x_imm(9, 9, TASK_CONTEXT));
        word(m, t, me_ldr_x_imm(0, 9, CC_RESULT));
        afq_take(m, t, type.result, from);
    }
    af_load(m, t, 0, handle, 8);
    me_emit_bl(m, t, type.throwing ? "_swift_continuation_throwingResume"
                                      : "_swift_continuation_resume");
}

static void resume_error(Afq *q, AfContinuationType type, AfMem handle, AfMem error) {
    if (type.checked) {
        resume_checked(q, type, handle, true, &error, false);
        return;
    }
    af_load(q->m, q->t, 0, handle, 8);
    af_load(q->m, q->t, 1, error, 8);
    me_emit_bl(q->m, q->t, "_swift_continuation_throwingResumeWithError");
}

void af_resume_returning(MeBuilder *m, int text, AfContinuationType type, AfMem handle,
                         const AfMem *value) {
    if (!value && !afq_empty(type.result)) {
        me_fail(m, "continuation resumed without its value");
        return;
    }
    Afq q;
    afq_open(&q, m, text, 4);
    AfMem from = value ? afq_mem(&q, *value) : (AfMem){0};
    resume_value(&q, type, afq_mem(&q, handle), value ? &from : NULL, !type.result.abi);
    afq_close(&q);
}

void af_resume_throwing(MeBuilder *m, int text, AfContinuationType type, AfMem handle, AfMem error) {
    if (!type.throwing) {
        me_fail(m, "error for a continuation that cannot throw");
        return;
    }
    Afq q;
    afq_open(&q, m, text, 4);
    resume_error(&q, type, afq_mem(&q, handle), afq_mem(&q, error));
    afq_close(&q);
}

void af_resume_with(MeBuilder *m, int text, AfContinuationType type, AfMem handle, AfMem result) {
    Afq q;
    if (!type.throwing) {
        /* Result<T, Never> has only the success case, at offset 0. */
        afq_open(&q, m, text, 4);
        AfMem from = afq_mem(&q, result);
        resume_value(&q, type, afq_mem(&q, handle), &from, true);
        afq_close(&q);
        return;
    }
    afq_open(&q, m, text, 8);
    handle = afq_mem(&q, handle);
    result = afq_mem(&q, result);
    /* Generic enums never pack their tag into spare bits of a payload, so both
     * payloads sit unchanged at offset 0. */
    type.result.meta = afq_settle(&q, type.result.meta);
    AfqFailure failure = afq_settle_failure(&q, failure_of(type));
    afq_apply(&q, "_$ss6ResultOMa", type.result.meta, failure);
    mov(m, text, 1, 0);
    af_load(m, text, 0, result, 8);
    me_emit_bl(m, text, "_swift_getEnumCaseMultiPayload");
    size_t failed = me_emit_cbnz_w_ph(m, text, 0);
    Afq branch = q;
    resume_value(&branch, type, handle, &result, true);
    size_t done = me_emit_b_ph(m, text);
    me_patch_cb(m, text, failed, here(m, text));
    AfMem error = afq_word(&q);
    af_load(m, text, 9, result, 8);
    word(m, text, me_ldr_x_imm(9, 9, 0));
    af_store(m, text, 9, error, 8);
    resume_error(&q, type, handle, error);
    me_patch_b(m, text, done, here(m, text));
    afq_close(&q);
}
