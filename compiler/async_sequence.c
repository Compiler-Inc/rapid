#include "async_sequence.h"

#define NEXT "_$sScI4next7ElementQzSgyYaKF"
#define NEXT_ISOLATED "_$sScI4next9isolation7ElementQzSgScA_pSgYi_tYa7FailureQzYKF"
#define DEFAULT_NEXT "_$sScIsE4next7ElementQzSgyYa7FailureQzYKF"
#define DEFAULT_NEXT_ISOLATED "_$sScIsE4next9isolation7ElementQzSgScA_pSgYi_tYa7FailureQzYKF"

static void word(MeBuilder *m, int t, uint32_t w) { me_emit_u32(m, t, w); }
static void zero(MeBuilder *m, int t, int reg) { word(m, t, me_movz_x(reg, 0)); }
static AfMeta symbol(const char *name) { return (AfMeta){.kind = AF_META_SYMBOL, .symbol = name}; }
static AfMeta stored(AfMem mem) { return (AfMeta){.kind = AF_META_MEM, .mem = mem}; }
static bool absent(AfMeta meta) {
    return meta.kind != AF_META_MEM && (!meta.symbol || !*meta.symbol);
}

/* ---- Associated types and task memory, with every operand in a context slot ---- */

static void keep(AfFunc *f, AfMeta meta, AfMem slot) {
    if (meta.kind == AF_META_MEM && !afq_slot(f, meta.mem)) return;
    if (absent(meta)) { me_fail(af_builder(f), "operation needs type metadata"); return; }
    af_meta(af_builder(f), af_text(f), 0, meta);
    af_store(af_builder(f), af_text(f), 0, slot, 8);
}

static void associated_type(AfFunc *f, AfMem type, AfMem witness, const char *base,
                            const char *requirement, AfMem out) {
    MeBuilder *m = af_builder(f);
    int t = af_text(f);
    zero(m, t, 0);
    af_load(m, t, 1, witness, 8);
    af_load(m, t, 2, type, 8);
    af_meta(m, t, 3, symbol(base));
    af_meta(m, t, 4, symbol(requirement));
    me_emit_bl(m, t, "_swift_getAssociatedTypeWitness");
    af_store(m, t, 0, out, 8);
}

static void associated_witness(AfFunc *f, AfMem type, AfMem witness, AfMem associated,
                               const char *base, const char *requirement) {
    MeBuilder *m = af_builder(f);
    int t = af_text(f);
    af_load(m, t, 0, witness, 8);
    af_load(m, t, 1, type, 8);
    af_load(m, t, 2, associated, 8);
    af_meta(m, t, 3, symbol(base));
    af_meta(m, t, 4, symbol(requirement));
    me_emit_bl(m, t, "_swift_getAssociatedConformanceWitness");
}

/* Task memory for a value of the type whose metadata is in x0. */
static void allocate(AfFunc *f, AfMem out) {
    MeBuilder *m = af_builder(f);
    int t = af_text(f);
    word(m, t, 0xf85f8009u); /* ldur x9, [x0, #-8] */
    word(m, t, me_ldr_x_imm(9, 9, AFQ_SIZE));
    word(m, t, me_add_imm(9, 9, 15));
    word(m, t, 0x927ced20u); /* and x0, x9, #~15 */
    me_emit_bl(m, t, "_swift_task_alloc");
    af_store(m, t, 0, out, 8);
}

static void deallocate(AfFunc *f, AfMem buffer) {
    af_load(af_builder(f), af_text(f), 0, buffer, 8);
    me_emit_bl(af_builder(f), af_text(f), "_swift_task_dealloc");
}

static void destroy_at(AfFunc *f, AfMem address, AfMem type) {
    af_load(af_builder(f), af_text(f), 0, address, 8);
    af_load(af_builder(f), af_text(f), 1, type, 8);
    afq_witness(af_builder(f), af_text(f), 1, AFQ_DESTROY);
}

/* Box the Failure at the address in from. Its metadata and an iterator type with its
 * witness are in slots. An NSError, or a value that holds one, becomes that NSError.
 * Leaves the any Error in x0 and in box. */
static void box_failure(AfFunc *f, AfMem iterator_type, AfMem iterator_witness, AfMem type,
                        AfMem from, AfMem box) {
    MeBuilder *m = af_builder(f);
    int t = af_text(f);
    AfMem witness = af_slot(f, 8, 8);
    associated_witness(f, iterator_type, iterator_witness, type, "_$sScITL",
                       "_$sScI7FailureScI_s5ErrorTn");
    af_store(m, t, 0, witness, 8);
    word(m, t, me_mov_x(2, 0));
    af_load(m, t, 0, from, 8);
    af_load(m, t, 1, type, 8);
    me_emit_bl(m, t, AF_EMBEDDED_ERROR);
    af_store(m, t, 0, box, 8);
    AfBlock wrap = af_block(f), done = af_block(f);
    af_branch_zero(f, 0, true, true, wrap);
    destroy_at(f, from, type);
    af_jump(f, done);
    af_place(f, wrap);
    af_load(m, t, 0, type, 8);
    af_load(m, t, 1, witness, 8);
    zero(m, t, 2);
    zero(m, t, 3);
    me_emit_bl(m, t, "_swift_allocError");
    af_store(m, t, 0, box, 8);
    word(m, t, me_mov_x(0, 1));
    af_load(m, t, 1, from, 8);
    af_load(m, t, 2, type, 8);
    afq_witness(m, t, 2, AFQ_TAKE);
    af_jump(f, done);
    af_place(f, done);
    af_load(m, t, 0, box, 8);
}

void af_witness_table(MeBuilder *m, int text, const char *conformance, AfMeta type) {
    if (!conformance || !*conformance) { me_fail(m, "witness table without a conformance"); return; }
    af_meta(m, text, 1, type);
    af_meta(m, text, 0, symbol(conformance));
    zero(m, text, 2);
    me_emit_bl(m, text, "_swift_getWitnessTable");
}

/* ---- for await ---- */

/* The size of an Optional<T> whose T has a fixed layout, if a slot can hold it. */
static bool optional_size(const CgAbiType *abi, uint32_t *size, uint32_t *align) {
    CgAbiLayout l = cg_abi_layout_of(abi), o;
    if (l.is_resilient || l.resilience != CG_ABI_FIXED || l.align > 16) return false;
    cg_abi_layout_optional(abi, &o);
    *size = o.size;
    *align = o.align > 8 ? o.align : 8;
    return o.size > 0;
}

void af_for_await_begin(AfFunc *f, AfForAwait *loop) {
    MeBuilder *m = af_builder(f);
    int t = af_text(f);
    afq_slot(f, loop->sequence);
    if (loop->isolated) afq_slot(f, loop->isolation);
    if (loop->has_executor) afq_slot(f, loop->executor);
    if (loop->failure == AF_FAIL_TYPED) {
        afq_slot(f, loop->typed_error);
        if (loop->untyped_next) me_fail(m, "next() cannot throw a typed error");
    }
    loop->state = 1;
    loop->sequence_type = af_slot(f, 8, 8);
    loop->sequence_witness = af_slot(f, 8, 8);
    loop->iterator_type = af_slot(f, 8, 8);
    loop->iterator_witness = af_slot(f, 8, 8);
    loop->iterator = af_slot(f, 8, 8);
    loop->element_type = af_slot(f, 8, 8);
    loop->status = af_slot(f, 8, 8);
    keep(f, loop->type, loop->sequence_type);
    keep(f, loop->witness, loop->sequence_witness);
    associated_type(f, loop->sequence_type, loop->sequence_witness, "_$sSciTL",
                    "_$s13AsyncIteratorSciTl", loop->iterator_type);
    associated_witness(f, loop->sequence_type, loop->sequence_witness, loop->iterator_type,
                       "_$sSciTL", "_$sSci13AsyncIteratorSci_ScITn");
    af_store(m, t, 0, loop->iterator_witness, 8);
    if (absent(loop->element.meta))
        associated_type(f, loop->sequence_type, loop->sequence_witness, "_$sSciTL",
                        "_$s7ElementSciTl", loop->element_type);
    else
        keep(f, loop->element.meta, loop->element_type);

    /* Storage for the failure. next() throws an any Error without it. */
    loop->failure_allocated = false;
    loop->error = loop->status;
    if (!loop->untyped_next && loop->failure == AF_FAIL_ANY) {
        loop->error = af_slot(f, 8, 8);
    } else if (!loop->untyped_next && loop->failure == AF_FAIL_BOXED) {
        loop->failure_meta = af_slot(f, 8, 8);
        loop->failure_buffer = af_slot(f, 8, 8);
        associated_type(f, loop->iterator_type, loop->iterator_witness, "_$sScITL",
                        "_$s7FailureScITl", loop->failure_meta);
        allocate(f, loop->failure_buffer);
        loop->failure_allocated = true;
    }

    /* The payload of an Optional is at offset 0, so the element is used in place. */
    uint32_t size, align;
    loop->optional_allocated = !loop->element.abi || !optional_size(loop->element.abi, &size, &align);
    if (loop->element.abi && loop->optional_allocated) {
        me_fail(m, "element type has no layout that fits a context slot");
        return;
    }
    if (loop->optional_allocated) {
        loop->optional = af_slot(f, 8, 8);
        zero(m, t, 0);
        af_load(m, t, 1, loop->element_type, 8);
        me_emit_bl(m, t, "_$sSqMa");
        allocate(f, loop->optional);
    } else {
        loop->optional = af_slot(f, size, align);
    }
    loop->value = loop->optional;

    af_load(m, t, 0, loop->iterator_type, 8);
    allocate(f, loop->iterator);
    af_load(m, t, 8, loop->iterator, 8);
    af_load(m, t, 0, loop->sequence_type, 8);
    af_load(m, t, 1, loop->sequence_witness, 8);
    af_load(m, t, 20, loop->sequence, 8);
    me_emit_bl(m, t, "_$sSci17makeAsyncIterator0bC0QzyFTj");

    loop->next = af_block(f);
    loop->leave = af_block(f);
    if (loop->failure != AF_FAIL_NEVER) loop->failed = af_block(f);
    af_place(f, loop->next);
    AfCall call;
    af_call_begin(f, &call, (AfCallee){.kind = AF_CALLEE_SYMBOL,
        .symbol = loop->untyped_next ? NEXT "TjTu" : NEXT_ISOLATED "TjTu",
        .throws = true, .results = AF_RESULTS(0, 0)});
    afq_value(m, t, 0, loop->element.abi, loop->optional);
    if (loop->untyped_next) {
        af_load(m, t, 1, loop->iterator_type, 8);
        af_load(m, t, 2, loop->iterator_witness, 8);
    } else {
        if (loop->isolated) {
            af_load(m, t, 1, loop->isolation, 8);
            af_load(m, t, 2, af_at(loop->isolation, 8), 8);
        } else {
            zero(m, t, 1);
            zero(m, t, 2);
        }
        if (loop->failure == AF_FAIL_ANY) af_address(m, t, 3, loop->error);
        else if (loop->failure == AF_FAIL_BOXED) af_load(m, t, 3, loop->failure_buffer, 8);
        else if (loop->failure == AF_FAIL_TYPED)
            afq_value(m, t, 3, loop->failure_type.abi, loop->typed_error);
        else zero(m, t, 3);
        af_load(m, t, 4, loop->iterator_type, 8);
        af_load(m, t, 5, loop->iterator_witness, 8);
    }
    af_load(m, t, 20, loop->iterator, 8);
    af_call_end(f, &call);
    if (loop->failure != AF_FAIL_NEVER) af_store(m, t, 20, loop->status, 8);
    if (loop->has_executor) af_hop(f, loop->executor);
    if (loop->failure != AF_FAIL_NEVER) {
        af_load(m, t, 9, loop->status, 8);
        af_branch_zero(f, 9, true, false, loop->failed);
    }
    afq_value(m, t, 0, loop->element.abi, loop->optional);
    word(m, t, me_movz_w(1, 1));
    af_load(m, t, 2, loop->element_type, 8);
    afq_witness(m, t, 2, AFQ_GET_TAG);
    af_branch_zero(f, 0, false, false, loop->leave);
}

static bool loop_open(AfFunc *f, const AfForAwait *loop) {
    return loop->state == 1 || me_fail(af_builder(f), "async loop is not open");
}

void af_for_await_skip(AfFunc *f, const AfForAwait *loop) {
    if (!loop_open(f, loop)) return;
    MeBuilder *m = af_builder(f);
    int t = af_text(f);
    bool plain = loop->element.abi && !cg_abi_layout_of(loop->element.abi).is_nontrivial;
    if (!plain) {
        afq_value(m, t, 0, loop->element.abi, loop->value);
        af_load(m, t, 1, loop->element_type, 8);
        afq_witness(m, t, 1, AFQ_DESTROY);
    }
    af_jump(f, loop->next);
}

void af_for_await_abandon(AfFunc *f, const AfForAwait *loop) {
    if (!loop_open(f, loop)) return;
    destroy_at(f, loop->iterator, loop->iterator_type);
    deallocate(f, loop->iterator);
    if (loop->optional_allocated) deallocate(f, loop->optional);
    if (loop->failure_allocated) deallocate(f, loop->failure_buffer);
}

void af_for_await_end(AfFunc *f, AfForAwait *loop) {
    if (!loop_open(f, loop)) return;
    af_jump(f, loop->next);
    if (loop->failure != AF_FAIL_NEVER) {
        af_place(f, loop->failed);
        if (loop->failure_allocated)
            box_failure(f, loop->iterator_type, loop->iterator_witness, loop->failure_meta,
                        loop->failure_buffer, loop->error);
        af_for_await_abandon(f, loop);
        af_jump(f, loop->thrown);
    }
    af_place(f, loop->leave);
    af_for_await_abandon(f, loop);
    loop->state = 2;
}

/* ---- Streams ---- */

typedef struct {
    Afq q;
    AfMeta element;
    AfqFailure failure;
    bool throwing;
} Stream;

static void stream_open(Stream *s, MeBuilder *m, int text, AfStreamType type) {
    afq_open(&s->q, m, text, 8);
    s->throwing = type.throwing;
    s->element = afq_settle(&s->q, type.element);
    s->failure = (AfqFailure){.kind = type.throwing ? AFQ_ANY_ERROR : AFQ_NO_FAILURE};
    s->failure = afq_settle_failure(&s->q, s->failure);
}

static void stream_part(Stream *s, AfStreamPart part) {
    static const char *const accessors[][2] = {
        [AF_STREAM] = {"_$sScSMa", "_$sScsMa"},
        [AF_STREAM_ITERATOR] = {"_$sScS8IteratorVMa", "_$sScs8IteratorVMa"},
        [AF_STREAM_CONTINUATION] = {"_$sScS12ContinuationVMa", "_$sScs12ContinuationVMa"},
        [AF_STREAM_YIELD_RESULT] = {"_$sScS12ContinuationV11YieldResultOMa",
                                    "_$sScs12ContinuationV11YieldResultOMa"},
        [AF_STREAM_POLICY] = {"_$sScS12ContinuationV15BufferingPolicyOMa",
                              "_$sScs12ContinuationV15BufferingPolicyOMa"},
        [AF_STREAM_TERMINATION] = {"_$sScS12ContinuationV11TerminationOMa",
                                   "_$sScs12ContinuationV11TerminationOMa"},
    };
    if ((unsigned)part > AF_STREAM_TERMINATION) { me_fail(s->q.m, "invalid stream type"); return; }
    afq_apply(&s->q, accessors[part][s->throwing], s->element, s->failure);
}

void af_stream_metadata(MeBuilder *m, int text, AfStreamType type, AfStreamPart part) {
    Stream s;
    stream_open(&s, m, text, type);
    stream_part(&s, part);
    afq_close(&s.q);
}

/* A buffering policy in stack memory. The case numbers belong to the library. */
static AfMem stream_policy(Stream *s, AfBuffering buffering, AfMem type) {
    static const char *const cases[][2] = {
        [AF_UNBOUNDED] = {
            "_$sScS12ContinuationV15BufferingPolicyO9unboundedyADyx__GAFmlFWC",
            "_$sScs12ContinuationV15BufferingPolicyO9unboundedyADyxq___GAFms5ErrorR_r0_lFWC"},
        [AF_BUFFER_OLDEST] = {
            "_$sScS12ContinuationV15BufferingPolicyO15bufferingOldestyADyx__GSicAFmlFWC",
            "_$sScs12ContinuationV15BufferingPolicyO15bufferingOldestyADyxq___GSicAFms5ErrorR_r0_lFWC"},
        [AF_BUFFER_NEWEST] = {
            "_$sScS12ContinuationV15BufferingPolicyO15bufferingNewestyADyx__GSicAFmlFWC",
            "_$sScs12ContinuationV15BufferingPolicyO15bufferingNewestyADyxq___GSicAFms5ErrorR_r0_lFWC"},
    };
    MeBuilder *m = s->q.m;
    int t = s->q.t;
    AfMem policy = afq_word(&s->q);
    if ((unsigned)buffering.kind > AF_BUFFER_NEWEST) {
        me_fail(m, "invalid buffering policy");
        return policy;
    }
    stream_part(s, AF_STREAM_POLICY);
    af_store(m, t, 0, type, 8);
    afq_alloca(&s->q);
    af_store(m, t, 0, policy, 8);
    if (buffering.kind != AF_UNBOUNDED) {
        af_load(m, t, 9, afq_mem(&s->q, buffering.limit), 8);
        word(m, t, me_str_x_imm(9, 0, 0));
    }
    af_meta(m, t, 1, symbol(cases[buffering.kind][s->throwing]));
    word(m, t, me_ldrw_imm(1, 1, 0));
    af_load(m, t, 2, type, 8);
    afq_witness(m, t, 2, AFQ_PUT_ENUM_TAG);
    return policy;
}

void af_stream_make(MeBuilder *m, int text, AfStreamType type, AfBuffering buffering,
                    AfMem stream, AfMem continuation) {
    Stream s;
    stream_open(&s, m, text, type);
    AfMem policy_type = afq_word(&s.q);
    AfMem policy = stream_policy(&s, buffering, policy_type);
    af_load(m, text, 0, afq_mem(&s.q, stream), 8);
    af_load(m, text, 1, afq_mem(&s.q, continuation), 8);
    af_meta(m, text, 2, s.element);
    af_load(m, text, 3, policy, 8);
    af_meta(m, text, 4, s.element);
    me_emit_bl(m, text, type.throwing
        ? "_$sScs10makeStream2of8throwing15bufferingPolicyScsyxs5Error_pG6stream_"
          "Scs12ContinuationVyxsAE_p_G12continuationtxm_sAE_pmAI09BufferingF0OyxsAE_p__GtsAE_pRs_rlFZ"
        : "_$sScS10makeStream2of15bufferingPolicyScSyxG6stream_"
          "ScS12ContinuationVyx_G12continuationtxm_AG09BufferingE0Oyx__GtFZ");
    /* The policy was borrowed. */
    af_load(m, text, 0, policy, 8);
    af_load(m, text, 1, policy_type, 8);
    afq_witness(m, text, 1, AFQ_DESTROY);
    afq_close(&s.q);
}

void af_stream_create(MeBuilder *m, int text, AfStreamType type, AfBuffering buffering,
                      AfMem build, AfMem stream) {
    Stream s;
    stream_open(&s, m, text, type);
    AfMem policy_type = afq_word(&s.q);
    AfMem policy = stream_policy(&s, buffering, policy_type);
    build = afq_mem(&s.q, build);
    af_meta(m, text, 0, s.element);
    af_load(m, text, 1, policy, 8); /* consumed */
    af_load(m, text, 2, build, 8);
    af_load(m, text, 3, af_at(build, 8), 8);
    af_meta(m, text, 4, s.element);
    af_load(m, text, 8, afq_mem(&s.q, stream), 8);
    me_emit_bl(m, text, type.throwing
        ? "_$sScs_15bufferingPolicy_Scsyxs5Error_pGxm_Scs12ContinuationV09BufferingB0"
          "OyxsAB_p__GyAEyxsAB_p_GXEtcsAB_pRs_rlufC"
        : "_$sScS_15bufferingPolicy_ScSyxGxm_ScS12ContinuationV09BufferingB0Oyx__GyADyx_GXEtcfC");
    afq_close(&s.q);
}

void af_stream_unfolding(MeBuilder *m, int text, AfStreamType type, AfMem produce,
                         const AfMem *on_cancel, AfMem stream) {
    if (type.throwing && on_cancel) {
        me_fail(m, "a throwing stream has no cancellation callback");
        return;
    }
    Stream s;
    stream_open(&s, m, text, type);
    produce = afq_mem(&s.q, produce);
    af_load(m, text, 0, produce, 8);
    af_load(m, text, 1, af_at(produce, 8), 8);
    af_load(m, text, 8, afq_mem(&s.q, stream), 8);
    if (type.throwing) {
        af_meta(m, text, 2, s.element);
        me_emit_bl(m, text, "_$sScs9unfoldingScsyxs5Error_pGxSgyYaKc_tcsAB_pRs_rlufC");
    } else {
        zero(m, text, 2);
        zero(m, text, 3);
        if (on_cancel) {
            AfMem handler = afq_mem(&s.q, *on_cancel);
            af_load(m, text, 2, handler, 8);
            af_load(m, text, 3, af_at(handler, 8), 8);
        }
        af_meta(m, text, 4, s.element);
        me_emit_bl(m, text, "_$sScS9unfolding8onCancelScSyxGxSgyYac_yyYbcSgtcfC");
    }
    afq_close(&s.q);
}

/* Both forms of yield differ only in the entry they call. */
static void stream_yield(MeBuilder *m, int text, AfStreamType type, AfMem continuation,
                         const AfMem *value, const AfMem *result, const char *entry) {
    Stream s;
    stream_open(&s, m, text, type);
    AfMem out = afq_word(&s.q), out_type = afq_word(&s.q);
    if (result) {
        af_load(m, text, 0, afq_mem(&s.q, *result), 8);
    } else {
        stream_part(&s, AF_STREAM_YIELD_RESULT);
        af_store(m, text, 0, out_type, 8);
        afq_alloca(&s.q);
    }
    af_store(m, text, 0, out, 8);
    stream_part(&s, AF_STREAM_CONTINUATION);
    word(m, text, me_mov_x(1, 0));
    if (value) af_load(m, text, 0, afq_mem(&s.q, *value), 8);
    else af_address(m, text, 0, out);
    af_load(m, text, 8, out, 8);
    af_load(m, text, 20, afq_mem(&s.q, continuation), 8);
    me_emit_bl(m, text, entry);
    if (!result) {
        /* It can own an element that was dropped. */
        af_load(m, text, 0, out, 8);
        af_load(m, text, 1, out_type, 8);
        afq_witness(m, text, 1, AFQ_DESTROY);
    }
    afq_close(&s.q);
}

void af_stream_yield(MeBuilder *m, int text, AfStreamType type, AfMem continuation,
                     const AfMem *element, const AfMem *result) {
    stream_yield(m, text, type, continuation, element, result, type.throwing
        ? "_$sScs12ContinuationV5yieldyAB11YieldResultOyxq___GxnF"
        : "_$sScS12ContinuationV5yieldyAB11YieldResultOyx__GxnF");
}

void af_stream_yield_with(MeBuilder *m, int text, AfStreamType type, AfMem continuation,
                          AfMem value, const AfMem *result) {
    stream_yield(m, text, type, continuation, &value, result, type.throwing
        ? "_$sScs12ContinuationV5yield4withAB11YieldResultOyxs5Error_p__Gs0E0OyxsAG_pG_tsAG_pRs_rlF"
        : "_$sScS12ContinuationV5yield4withAB11YieldResultOyx__Gs0E0Oyxs5NeverOG_tF");
}

void af_stream_finish(MeBuilder *m, int text, AfStreamType type, AfMem continuation,
                      const AfMem *error) {
    if (error && !type.throwing) { me_fail(m, "stream cannot finish with an error"); return; }
    Stream s;
    stream_open(&s, m, text, type);
    AfMem slot = afq_word(&s.q);
    stream_part(&s, AF_STREAM_CONTINUATION);
    if (type.throwing) {
        word(m, text, me_mov_x(1, 0));
        /* An any Error? is the box itself, or zero. */
        zero(m, text, 9);
        if (error) af_load(m, text, 9, afq_mem(&s.q, *error), 8);
        af_store(m, text, 9, slot, 8);
        af_address(m, text, 0, slot);
    }
    af_load(m, text, 20, afq_mem(&s.q, continuation), 8);
    me_emit_bl(m, text, type.throwing ? "_$sScs12ContinuationV6finish8throwingyq_Sgn_tF"
                                      : "_$sScS12ContinuationV6finishyyF");
    afq_close(&s.q);
}

void af_stream_on_termination(MeBuilder *m, int text, AfStreamType type, AfMem continuation,
                              const AfMem *handler) {
    Stream s;
    stream_open(&s, m, text, type);
    stream_part(&s, AF_STREAM_CONTINUATION);
    word(m, text, me_mov_x(2, 0));
    zero(m, text, 0);
    zero(m, text, 1);
    if (handler) {
        AfMem from = afq_mem(&s.q, *handler);
        af_load(m, text, 0, from, 8);
        af_load(m, text, 1, af_at(from, 8), 8);
    }
    af_load(m, text, 20, afq_mem(&s.q, continuation), 8);
    me_emit_bl(m, text, type.throwing
        ? "_$sScs12ContinuationV13onTerminationyAB0C0Oyxq___GYbcSgvs"
        : "_$sScS12ContinuationV13onTerminationyAB0C0Oyx__GYbcSgvs");
    afq_close(&s.q);
}

/* ---- Witnesses ---- */

AfFunc *af_next_witness_begin(AfModule *mod, const char *name, AfLinkage linkage, bool isolated,
                              AfNextWitness *w) {
    AfFunc *f = af_begin(mod, &(AfOptions){.symbol = name, .linkage = linkage, .throws = true});
    if (!f) return NULL;
    MeBuilder *m = af_builder(f);
    int t = af_text(f);
    *w = (AfNextWitness){.isolated = isolated};
    w->self = af_slot(f, 8, 8);
    w->result = af_slot(f, 8, 8);
    w->type = af_slot(f, 8, 8);
    w->witness = af_slot(f, 8, 8);
    af_store(m, t, 20, w->self, 8);
    af_store(m, t, 0, w->result, 8);
    if (isolated) {
        w->isolation = af_slot(f, 16, 8);
        w->failure = af_slot(f, 8, 8);
        af_store(m, t, 1, w->isolation, 8);
        af_store(m, t, 2, af_at(w->isolation, 8), 8);
        af_store(m, t, 3, w->failure, 8);
    }
    af_store(m, t, isolated ? 4 : 1, w->type, 8);
    af_store(m, t, isolated ? 5 : 2, w->witness, 8);
    return f;
}

static void witness_return(AfFunc *f, const AfNextWitness *w, AfMeta element, int none) {
    MeBuilder *m = af_builder(f);
    int t = af_text(f);
    if (absent(element)) { me_fail(m, "operation needs type metadata"); return; }
    af_meta(m, t, 3, element);
    af_load(m, t, 0, w->result, 8);
    word(m, t, me_movz_w(1, (uint16_t)none));
    word(m, t, me_movz_w(2, 1));
    afq_witness(m, t, 3, AFQ_PUT_TAG);
    af_return(f);
}

void af_next_witness_some(AfFunc *f, const AfNextWitness *w, AfMeta element) {
    if (f) witness_return(f, w, element, 0);
}

void af_next_witness_none(AfFunc *f, const AfNextWitness *w, AfMeta element) {
    if (f) witness_return(f, w, element, 1);
}

void af_next_witness_throw(AfFunc *f, const AfNextWitness *w, AfType failure, AfMem error) {
    if (!f) return;
    MeBuilder *m = af_builder(f);
    int t = af_text(f);
    if (!w->isolated) {
        af_load(m, t, 20, error, 8);
        af_throw(f);
        return;
    }
    if (!afq_empty(failure)) {
        bool fixed = failure.abi && !cg_abi_layout_of(failure.abi).is_non_bitwise_takable;
        if (!fixed) {
            AfMem type = af_slot(f, 8, 8);
            keep(f, failure.meta, type);
            failure.meta = stored(type);
        }
        af_load(m, t, 0, w->failure, 8);
        afq_take(m, t, failure, error);
    }
    word(m, t, me_movz_w(20, 1));
    af_throw(f);
}

void af_next_witness_forward(AfModule *mod, const char *name, AfLinkage linkage, bool isolated) {
    AfNextWitness w;
    AfFunc *f = af_next_witness_begin(mod, name, linkage, isolated, &w);
    if (!f) return;
    MeBuilder *m = af_builder(f);
    int t = af_text(f);
    AfMem type = {0}, buffer = {0}, box = {0};
    if (!isolated) {
        type = af_slot(f, 8, 8);
        buffer = af_slot(f, 8, 8);
        box = af_slot(f, 8, 8);
        associated_type(f, w.type, w.witness, "_$sScITL", "_$s7FailureScITl", type);
        af_load(m, t, 0, type, 8);
        allocate(f, buffer);
    }
    /* The defaults are ordinary generic methods: Self and its table come before the
     * address for the typed error. */
    AfCall call;
    af_call_begin(f, &call, (AfCallee){.kind = AF_CALLEE_SYMBOL,
        .symbol = isolated ? DEFAULT_NEXT_ISOLATED "Tu" : DEFAULT_NEXT "Tu",
        .throws = true, .results = AF_RESULTS(0, 0)});
    int reg = 1;
    if (isolated) {
        af_load(m, t, reg++, w.isolation, 8);
        af_load(m, t, reg++, af_at(w.isolation, 8), 8);
    }
    af_load(m, t, reg++, w.type, 8);
    af_load(m, t, reg++, w.witness, 8);
    af_load(m, t, reg, isolated ? w.failure : buffer, 8);
    af_load(m, t, 0, w.result, 8);
    af_load(m, t, 20, w.self, 8);
    af_call_end(f, &call);
    AfBlock failed = af_block(f);
    af_branch_zero(f, 20, true, false, failed);
    if (!isolated) deallocate(f, buffer);
    af_return(f);
    af_place(f, failed);
    if (isolated) {
        word(m, t, me_movz_w(20, 1));
    } else {
        box_failure(f, w.type, w.witness, type, buffer, box);
        deallocate(f, buffer);
        af_load(m, t, 20, box, 8);
    }
    af_throw(f);
    af_end(f);
}

/* ---- Conformance records ---- */

/* A constant that points to an imported symbol, for indirect relative references. */
static void got_slot(AfModule *mod, const char *target, char out[CG_SYM_CAP]) {
    if (strlen(target) + 8 > CG_SYM_CAP) {
        me_fail(&mod->mod->me, "symbol name too long");
        *out = 0;
        return;
    }
    cg_emit_got_slot(mod->mod, target, out, CG_SYM_CAP);
}

/* A private symbol derived from another one. Free it. */
static char *derived(MeBuilder *m, const char *name, const char *suffix) {
    size_t n = strlen(name), k = strlen(suffix) + 1;
    char *s = malloc(n + k);
    if (!s) { me_fail(m, "out of memory"); return NULL; }
    memcpy(s, name, n);
    memcpy(s + n, suffix, k);
    return s;
}

typedef struct {
    const char *requirement;
    const char *target;
    bool name;      /* target is a mangled name, marked by an odd address */
} Requirement;

static void conformance(AfModule *mod, const char *name, const char *type, const char *protocol,
                        const Requirement *requirements, int count) {
    CgModule *cg = mod->mod;
    MeBuilder *m = &cg->me;
    int data = cg->secs.text_const;
    int index = me_find_sym(m, name);
    if (index >= 0 && m->syms[index].sec_idx >= 0) {
        me_fail(m, "conformance already defined");
        return;
    }
    char slot[CG_SYM_CAP];
    char *cache = derived(m, name, "MK"), *record = derived(m, name, ".record");
    if (!cache || !record) goto done;
    me_align(m, cg->secs.bss, 4);
    me_def_here(m, cache, cg->secs.bss, false, false, false);
    me_emit(m, cg->secs.bss, NULL, 128);
    got_slot(mod, protocol, slot);
    me_align(m, data, 2);
    me_def_here(m, name, data, true, false, false);
    me_emit_rel32(m, data, slot, name, 1);
    me_emit_rel32(m, data, type, name, -4);
    me_emit_u32(m, data, 0);          /* no static table */
    me_emit_u32(m, data, 0x30000);    /* resilient witnesses, generic witness table */
    me_emit_u32(m, data, (uint32_t)count);
    int32_t at = 20;
    for (int i = 0; i < count && me_ok(m); ++i, at += 8) {
        got_slot(mod, requirements[i].requirement, slot);
        me_emit_rel32(m, data, slot, name, 1 - at);
        me_emit_rel32(m, data, requirements[i].target, name, requirements[i].name - at - 4);
    }
    me_emit_u16(m, data, 0);          /* words in the table, taken from the protocol */
    me_emit_u16(m, data, 1);          /* instantiated for each type */
    me_emit_u32(m, data, 0);          /* no instantiation function */
    me_emit_rel32(m, data, cache, name, -at - 8);
    me_align(m, cg->secs.proto, 2);
    int proto = cg->secs.proto;
    me_def_here(m, record, proto, false, false, false);
    me_emit_rel32(m, proto, name, record, 0);
    if (proto >= 0 && me_ok(m)) m->secs[proto].flags |= S_ATTR_NO_DEAD_STRIP;
done:
    free(cache);
    free(record);
}

/* The mangled name of an associated conformance: a call of accessor, which takes the
 * associated type in x0, the conforming type in x1 and its table in x2. */
static void accessor_name(AfModule *mod, const char *name, const char *accessor) {
    CgModule *cg = mod->mod;
    MeBuilder *m = &cg->me;
    me_align(m, cg->secs.typeref, 1);
    me_def_here(m, name, cg->secs.typeref, false, false, false);
    me_emit_u8(m, cg->secs.typeref, 0xff);
    me_emit_u8(m, cg->secs.typeref, 7);
    me_emit_rel32(m, cg->secs.typeref, accessor, name, -2);
    me_emit_u8(m, cg->secs.typeref, 0);
}

static bool named(MeBuilder *m, const char *const *names, int count) {
    for (int i = 0; i < count; ++i)
        if (!names[i] || !*names[i]) return me_fail(m, "conformance with a missing symbol");
    return true;
}

void af_iterator_conformance(AfModule *mod, const AfIteratorConformance *c) {
    MeBuilder *m = &mod->mod->me;
    int t = mod->text;
    if (mod->open) { me_fail(m, "conformance inside an open function"); return; }
    if (!named(m, (const char *const[]){c->symbol, c->type, c->element, c->failure, c->next,
                                        c->next_isolated}, 6)) return;
    if (c->failure_witness.kind == AF_META_MEM || absent(c->failure_witness)) {
        me_fail(m, "conformance needs a constant Failure: Error");
        return;
    }
    char *accessor = derived(m, c->symbol, ".failure");
    char *name = derived(m, c->symbol, ".failure_name");
    char *next = derived(m, c->next, "Tu"), *isolated = derived(m, c->next_isolated, "Tu");
    if (accessor && name && next && isolated) {
        me_align(m, t, 2);
        me_def_here(m, accessor, t, false, false, false);
        word(m, t, 0xa9bf7bfdu); /* stp x29, x30, [sp, #-16]! */
        word(m, t, me_add_imm(29, 31, 0));
        af_meta(m, t, 0, c->failure_witness);
        word(m, t, 0xa8c17bfdu); /* ldp x29, x30, [sp], #16 */
        word(m, t, 0xd65f03c0u);
        accessor_name(mod, name, accessor);
        conformance(mod, c->symbol, c->type, "_$sScIMp", (const Requirement[]){
            {"_$sScI7FailureScI_s5ErrorTn", name, true},
            {"_$s7ElementScITl", c->element, true},
            {"_$s7FailureScITl", c->failure, true},
            {NEXT "Tq", next, false},
            {NEXT_ISOLATED "Tq", isolated, false},
        }, 5);
    }
    free(accessor);
    free(name);
    free(next);
    free(isolated);
}

void af_sequence_conformance(AfModule *mod, const AfSequenceConformance *c) {
    MeBuilder *m = &mod->mod->me;
    int t = mod->text;
    if (mod->open) { me_fail(m, "conformance inside an open function"); return; }
    if (!named(m, (const char *const[]){c->symbol, c->type, c->iterator, c->element, c->failure,
                                        c->iterator_conformance, c->make_iterator}, 7)) return;
    char *accessor = derived(m, c->symbol, ".iterator");
    char *name = derived(m, c->symbol, ".iterator_name");
    if (accessor && name) {
        me_align(m, t, 2);
        me_def_here(m, accessor, t, false, false, false);
        word(m, t, 0xa9bf7bfdu); /* stp x29, x30, [sp, #-16]! */
        word(m, t, me_add_imm(29, 31, 0));
        word(m, t, me_mov_x(1, 0));
        af_meta(m, t, 0, symbol(c->iterator_conformance));
        zero(m, t, 2);
        me_emit_bl(m, t, "_swift_getWitnessTable");
        word(m, t, 0xa8c17bfdu); /* ldp x29, x30, [sp], #16 */
        word(m, t, 0xd65f03c0u);
        accessor_name(mod, name, accessor);
        conformance(mod, c->symbol, c->type, "_$sSciMp", (const Requirement[]){
            {"_$sSci13AsyncIteratorSci_ScITn", name, true},
            {"_$s13AsyncIteratorSciTl", c->iterator, true},
            {"_$s7ElementSciTl", c->element, true},
            {"_$s7FailureSciTl", c->failure, true},
            {"_$sSci17makeAsyncIterator0bC0QzyFTq", c->make_iterator, false},
        }, 5);
    }
    free(accessor);
    free(name);
}
