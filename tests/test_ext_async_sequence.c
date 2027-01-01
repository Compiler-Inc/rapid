/* for await, async streams and conformances from async_sequence.c against swiftc, in both
 * directions, with real suspensions, other executors, cancellation and errors.
 *
 *   test_ext_async_sequence [part ...]
 *   test_ext_async_sequence --emit-only   leave the objects and clients behind
 */
#include "../compiler/async_sequence.h"
#include <assert.h>
#include <stdlib.h>
#include <sys/wait.h>
#include <unistd.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); exit(1); } } while (0)
#define SYM(s) (AfMeta){ .kind = AF_META_SYMBOL, .symbol = s }
#define ACC(s) (AfMeta){ .kind = AF_META_ACCESSOR, .symbol = s }

static CgAbiType int_abi, string_abi, big_abi, oops_abi, void_abi;

static void init_types(void) {
    CgAbiType object = cg_abi_type_prim(CG_ABI_CLASS);
    CgAbiLayout l;
    int_abi = cg_abi_type_prim(CG_ABI_INT);
    string_abi = cg_abi_type_prim(CG_ABI_STRING);
    CgAbiType big[] = { int_abi, string_abi, object, int_abi, string_abi, object, int_abi };
    cg_abi_layout_struct(big, 7, &l);
    big_abi = cg_abi_type_struct_val(&l);
    CgAbiType oops[] = { int_abi, object };
    cg_abi_layout_struct(oops, 2, &l);
    oops_abi = cg_abi_type_struct_val(&l);
    memset(&l, 0, sizeof(l));
    cg_abi_layout_struct(NULL, 0, &l);
    void_abi = cg_abi_type_struct_val(&l);
}

static AfMem at(uint8_t base, uint32_t off) { return (AfMem){ .base = base, .off = off }; }
static AfMeta in(AfMem mem) { return (AfMeta){ .kind = AF_META_MEM, .mem = mem }; }
static void w(AfFunc *f, uint32_t word) { me_emit_u32(af_builder(f), af_text(f), word); }
static void ld(AfFunc *f, int reg, AfMem m) { af_load(af_builder(f), af_text(f), reg, m, 8); }
static void st(AfFunc *f, int reg, AfMem m) { af_store(af_builder(f), af_text(f), reg, m, 8); }
static void bl(AfFunc *f, const char *s) { me_emit_bl(af_builder(f), af_text(f), s); }

static AfFunc *fn(AfModule *m, const char *symbol, bool throws, uint32_t stack) {
    return af_begin(m, &(AfOptions){ .symbol = symbol, .linkage = AF_PUBLIC, .throws = throws,
                                     .incoming_bytes = stack });
}
static AfMem arg(AfFunc *f, int reg) { AfMem s = af_slot(f, 8, 8); st(f, reg, s); return s; }

/* ---- Loops ---- */

/* The body: call the thick closure at body with the element's address. Its answer is
 * 0 continue, 1 break, 2 return, 3 throw, 4 skip. The closure consumes the element
 * except for 4. */
static void body(AfFunc *f, AfForAwait *loop, AfMem closure) {
    MeBuilder *b = af_builder(f);
    int t = af_text(f);
    AfMem answer = af_slot(f, 8, 8);
    AfBlock next = af_block(f), skip = af_block(f), back = af_block(f), throw = af_block(f);
    afq_value(b, t, 0, loop->element.abi, loop->value);
    ld(f, 9, closure);
    ld(f, 20, af_at(closure, 8));
    w(f, 0xd63f0120u);
    st(f, 0, answer);
    const AfBlock targets[] = { next, loop->leave, back, throw, skip };
    for (uint32_t i = 0; i < 5; ++i) {
        ld(f, 9, answer);
        w(f, 0x7100013fu | i << 10); /* cmp w9, #i */
        af_branch_cond(f, 0, targets[i]);
    }
    af_unreachable(f);
    af_place(f, skip);
    af_for_await_skip(f, loop);
    af_place(f, back);
    af_for_await_abandon(f, loop);
    w(f, me_movz_w(0, 2));
    af_return(f);
    af_place(f, throw);
    af_for_await_abandon(f, loop);
    bl(f, "_client_error");
    w(f, me_mov_x(20, 0));
    af_throw(f);
    af_place(f, next);
}

/* each<S: AsyncSequence>(s, body, fail, isolation, executor). Nine words and the table, so
 * the last two are on the stack. Returns 0 at the end, 1 after the loop for break too,
 * 2 for return, and 4 after a typed failure. hook checks the executor of an isolated loop. */
static void emit_each(AfModule *m, const char *symbol, AfFailure failure, bool untyped,
                      const char *hook) {
    bool isolated = hook != NULL;
    AfFunc *f = fn(m, symbol, true, 16);
    AfMem s = arg(f, 0), closure = af_slot(f, 16, 8), fail, isolation = af_slot(f, 16, 8);
    AfMem executor = af_slot(f, 16, 8);
    st(f, 1, closure);
    st(f, 2, af_at(closure, 8));
    fail = arg(f, 3);
    st(f, 4, isolation);
    st(f, 5, af_at(isolation, 8));
    st(f, 6, executor);
    st(f, 7, af_at(executor, 8));
    AfForAwait loop = { .type = in(af_incoming_slot(f, 0, 8)), .witness = in(af_incoming_slot(f, 8, 8)),
                        .sequence = s, .failure = failure, .typed_error = fail, .untyped_next = untyped,
                        .isolated = isolated, .isolation = isolation, .has_executor = isolated,
                        .executor = executor, .thrown = af_block(f) };
    if (isolated) af_hop(f, executor);
    af_for_await_begin(f, &loop);
    if (isolated) bl(f, hook);
    body(f, &loop, closure);
    af_for_await_end(f, &loop);
    if (isolated) bl(f, hook);
    w(f, me_movz_w(0, 0));
    af_return(f);
    af_place(f, loop.thrown);
    if (isolated) bl(f, hook);
    if (failure == AF_FAIL_TYPED) {
        w(f, me_movz_w(0, 4));
        af_return(f);
    } else {
        ld(f, 20, loop.error);
        af_throw(f);
    }
    af_end(f);
}

/* The sequence is AsyncThrowingStream<Element, any Error> or AsyncStream<Element>, with an
 * element of known layout. Arguments: stream, body. */
static void emit_concrete(AfModule *m, const char *symbol, AfType element, bool throwing, bool untyped) {
    AfFunc *f = fn(m, symbol, true, 0);
    MeBuilder *b = af_builder(f);
    int t = af_text(f);
    AfMem s = arg(f, 0), closure = af_slot(f, 16, 8), type = af_slot(f, 8, 8), table = af_slot(f, 8, 8);
    st(f, 1, closure);
    st(f, 2, af_at(closure, 8));
    af_stream_metadata(b, t, (AfStreamType){ .element = element.meta, .throwing = throwing }, AF_STREAM);
    st(f, 0, type);
    af_witness_table(b, t, throwing ? "_$sScsyxq_GScisMc" : "_$sScSyxGScisMc", in(type));
    st(f, 0, table);
    AfForAwait loop = { .type = in(type), .witness = in(table), .sequence = s, .element = element,
                        .untyped_next = untyped, .failure = throwing ? AF_FAIL_ANY : AF_FAIL_NEVER };
    if (throwing) loop.thrown = af_block(f);
    af_for_await_begin(f, &loop);
    body(f, &loop, closure);
    af_for_await_end(f, &loop);
    w(f, me_movz_w(0, 0));
    af_return(f);
    if (throwing) {
        af_place(f, loop.thrown);
        ld(f, 20, loop.error);
        af_throw(f);
    }
    af_end(f);
}

/* for await a in outer { for await b in make(a) { total += b; if b == 7 { break } } } over
 * AsyncStream<Int>, with everything inline. */
static void emit_nested(AfModule *m) {
    AfFunc *f = fn(m, "_nested", false, 0);
    MeBuilder *b = af_builder(f);
    int t = af_text(f);
    AfType element = { &int_abi, SYM("_$sSiN") };
    AfMem s = arg(f, 0), type = af_slot(f, 8, 8), table = af_slot(f, 8, 8), total = af_slot(f, 8, 8);
    AfMem inner_stream = af_slot(f, 8, 8), inner = af_slot(f, 8, 8);
    af_store(b, t, 31, total, 8);
    af_stream_metadata(b, t, (AfStreamType){ .element = element.meta }, AF_STREAM);
    st(f, 0, type);
    af_witness_table(b, t, "_$sScSyxGScisMc", in(type));
    st(f, 0, table);
    af_address(b, t, 9, inner_stream);
    st(f, 9, inner);
    AfForAwait a = { .type = in(type), .witness = in(table), .sequence = s, .element = element };
    af_for_await_begin(f, &a);
    /* An async stream is one reference with a resilient type. */
    ld(f, 0, a.value);
    af_address(b, t, 8, inner_stream);
    bl(f, "_client_stream");
    AfForAwait c = { .type = in(type), .witness = in(table), .sequence = inner, .element = element };
    af_for_await_begin(f, &c);
    ld(f, 9, c.value);
    ld(f, 10, total);
    w(f, 0x8b0a012au); /* add x10, x9, x10 */
    st(f, 10, total);
    w(f, 0xf1001d3fu); /* cmp x9, #7 */
    af_branch_cond(f, 0, c.leave);
    af_for_await_end(f, &c);
    af_for_await_end(f, &a);
    ld(f, 0, total);
    af_return(f);
    af_end(f);
}

static void emit_loops(AfModule *m) {
    emit_each(m, "_each_boxed", AF_FAIL_BOXED, false, NULL);
    emit_each(m, "_each_untyped", AF_FAIL_ANY, true, NULL);
    emit_each(m, "_each_typed", AF_FAIL_TYPED, false, NULL);
    emit_each(m, "_each_main", AF_FAIL_BOXED, false, "_client_on_main");
    emit_each(m, "_each_actor", AF_FAIL_ANY, true, "_client_on_actor");
    emit_each(m, "_each_actor_typed", AF_FAIL_TYPED, false, "_client_on_actor");
    emit_concrete(m, "_each_int", (AfType){ &int_abi, SYM("_$sSiN") }, false, false);
    emit_concrete(m, "_each_int_untyped", (AfType){ &int_abi, SYM("_$sSiN") }, false, true);
    emit_concrete(m, "_each_string", (AfType){ &string_abi, SYM("_$sSSN") }, true, false);
    emit_concrete(m, "_each_big", (AfType){ &big_abi, ACC("_$s6Client3BigVMa") }, true, true);
    emit_concrete(m, "_each_void", (AfType){ &void_abi, SYM("_$sytN") }, false, false);
    af_next_witness_forward(m, "_forward_next", AF_PUBLIC, false);
    emit_nested(m);
}

/* ---- Streams ---- */

/* A synchronous function that keeps its first eight arguments in words at sp. */
static void sync_open(AfModule *m, const char *kind, const char *key) {
    MeBuilder *b = &m->mod->me;
    char name[96];
    snprintf(name, sizeof(name), "_%s_%s", kind, key);
    me_align(b, m->text, 2);
    me_def_here(b, name, m->text, true, false, false);
    static const uint32_t code[] = { 0xa9bf7bfd, 0x910003fd, 0xa9bf53f3, 0xa9bf5bf5, 0xd10103ff,
                                     0xa90007e0, 0xa9010fe2, 0xa90217e4, 0xa9031fe6 };
    for (size_t i = 0; i < sizeof(code) / 4; ++i) me_emit_u32(b, m->text, code[i]);
}
static void sync_close(AfModule *m) {
    static const uint32_t code[] = { 0x910103ff, 0xa8c15bf5, 0xa8c153f3, 0xa8c17bfd, 0xd65f03c0 };
    for (size_t i = 0; i < sizeof(code) / 4; ++i) me_emit_u32(&m->mod->me, m->text, code[i]);
}
static AfMem word(int i) { return at(31, 8 * (uint32_t)i); }
static void retain(AfModule *m, int i) {
    af_load(&m->mod->me, m->text, 0, word(i), 8);
    me_emit_bl(&m->mod->me, m->text, "_swift_retain");
}

static void emit_stream_kind(AfModule *m, bool throwing) {
    MeBuilder *b = &m->mod->me;
    int t = m->text;
    const char *key = throwing ? "t" : "n";
#define TYPE(i) (AfStreamType){ .element = in(word(i)), .throwing = throwing }
    static const char *const kinds[] = { "make_unbounded", "make_oldest", "make_newest" };
    for (int k = 0; k < 3; ++k) {
        sync_open(m, kinds[k], key); /* stream, continuation, limit, T */
        AfBuffering buffering = { .limit = word(2) };
        buffering.kind = k == 0 ? AF_UNBOUNDED : k == 1 ? AF_BUFFER_OLDEST : AF_BUFFER_NEWEST;
        af_stream_make(b, t, TYPE(3), buffering, word(0), word(1));
        sync_close(m);
    }
    sync_open(m, "create", key); /* stream, limit, build, T */
    af_stream_create(b, t, TYPE(4), (AfBuffering){ .kind = AF_BUFFER_NEWEST, .limit = word(1) }, word(2), word(0));
    sync_close(m);
    sync_open(m, "unfold", key); /* stream, produce, [on_cancel,] T */
    retain(m, 2);
    AfMem cancel = word(3);
    if (!throwing) retain(m, 4);
    af_stream_unfolding(b, t, TYPE(throwing ? 3 : 5), word(1), throwing ? NULL : &cancel, word(0));
    sync_close(m);
    static const char *const names[] = { "stream", "iterator", "continuation", "result", "policy", "termination" };
    for (int k = 0; k < 6; ++k) { /* T */
        char kind[32];
        snprintf(kind, sizeof(kind), "type_%s", names[k]);
        sync_open(m, kind, key);
        af_stream_metadata(b, t, TYPE(0), (AfStreamPart)k);
        sync_close(m);
    }
    sync_open(m, "yield", key); /* continuation, value, result, T */
    AfMem value = word(1), result = word(2);
    af_stream_yield(b, t, TYPE(3), word(0), &value, &result);
    sync_close(m);
    sync_open(m, "yield_drop", key); /* continuation, value, T */
    af_stream_yield(b, t, TYPE(2), word(0), &value, NULL);
    sync_close(m);
    sync_open(m, "yield_with", key); /* continuation, Result, T */
    af_stream_yield_with(b, t, TYPE(2), word(0), word(1), NULL);
    sync_close(m);
    sync_open(m, "yield_void", key); /* continuation */
    af_stream_yield(b, t, (AfStreamType){ .element = SYM("_$sytN"), .throwing = throwing }, word(0), NULL, NULL);
    sync_close(m);
    sync_open(m, "finish", key); /* continuation, T */
    af_stream_finish(b, t, TYPE(1), word(0), NULL);
    sync_close(m);
    if (throwing) {
        sync_open(m, "fail", key); /* continuation, error, T. The error is borrowed. */
        af_load(b, t, 0, word(1), 8);
        me_emit_bl(b, t, "_swift_errorRetain");
        AfMem error = word(1);
        af_stream_finish(b, t, TYPE(2), word(0), &error);
        sync_close(m);
    }
    sync_open(m, "handler", key); /* continuation, closure, T */
    retain(m, 2);
    AfMem handler = word(1);
    af_stream_on_termination(b, t, TYPE(3), word(0), &handler);
    sync_close(m);
    sync_open(m, "no_handler", key); /* continuation, T */
    af_stream_on_termination(b, t, TYPE(1), word(0), NULL);
    sync_close(m);
#undef TYPE
}

static void emit_streams(AfModule *m) { emit_stream_kind(m, false); }
static void emit_throwing_streams(AfModule *m) { emit_stream_kind(m, true); }

/* ---- Conformances ---- */

/* A private mangled type name: a reference to a type descriptor with a suffix, or text. */
static void type_name(AfModule *m, const char *name, const char *descriptor, const char *suffix) {
    MeBuilder *b = &m->mod->me;
    int s = m->mod->secs.typeref;
    me_align(b, s, 1);
    me_def_here(b, name, s, false, false, false);
    if (descriptor) {
        me_emit_u8(b, s, 1);
        me_emit_rel32(b, s, descriptor, name, -1);
    }
    me_emit_cstr(b, s, suffix);
}

/* makeAsyncIterator: tail call entry(self, out, Self). */
static void make_iterator(AfModule *m, const char *symbol, const char *entry) {
    MeBuilder *b = &m->mod->me;
    me_align(b, m->text, 2);
    me_def_here(b, symbol, m->text, true, false, false);
    me_emit_u32(b, m->text, me_mov_x(2, 0));
    me_emit_u32(b, m->text, me_mov_x(0, 20));
    me_emit_u32(b, m->text, me_mov_x(1, 8));
    me_emit_b(b, m->text, entry);
}

static void emit_conform(AfModule *m) {
    /* Oops: Error, found through its record. */
    sync_open(m, "oops", "table");
    af_witness_table(&m->mod->me, m->text, "_$s6Client4OopsVs5ErrorAAMc", ACC("_$s6Client4OopsVMa"));
    sync_close(m);

    AfNextWitness n;
    AfCall call;

    /* CountIterator: next() -> String? that calls a throwing method, any Error. */
    AfFunc *f = af_next_witness_begin(m, "_count_next", AF_PUBLIC, false, &n);
    AfMem error = af_slot(f, 8, 8);
    AfBlock failed = af_block(f), none = af_block(f);
    af_call_begin(f, &call, (AfCallee){ .symbol = "_count_stepTu", .throws = true, .results = AF_RESULTS(2, 0) });
    ld(f, 20, n.self);
    af_call_end(f, &call);
    st(f, 20, error);
    af_branch_zero(f, 20, true, false, failed);
    af_branch_zero(f, 1, true, true, none);
    ld(f, 9, n.result);
    w(f, 0xa9000520u); /* stp x0, x1, [x9] */
    af_next_witness_some(f, &n, SYM("_$sSSN"));
    af_place(f, none);
    af_next_witness_none(f, &n, SYM("_$sSSN"));
    af_place(f, failed);
    af_next_witness_throw(f, &n, (AfType){0}, error);
    af_end(f);
    af_next_witness_forward(m, "_count_next_isolated", AF_PUBLIC, true);
    make_iterator(m, "_count_iterate", "_count_make");
    type_name(m, "_name_string", NULL, "SS");
    type_name(m, "_name_int", NULL, "Si");
    type_name(m, "_name_never", NULL, "s5NeverO");
    type_name(m, "_name_error", NULL, "s5Error_p");
    type_name(m, "_name_param", NULL, "x");
    type_name(m, "_name_count", "_$s6Client13CountIteratorVMn", "");
    type_name(m, "_name_oops", "_$s6Client4OopsVMn", "");
    type_name(m, "_name_typed", "_$s6Client13TypedIteratorVMn", "");
    type_name(m, "_name_items", "_$s6Client13ItemsIteratorVMn", "yxG");
    af_iterator_conformance(m, &(AfIteratorConformance){
        .symbol = "_$s6Client13CountIteratorVScIAAMc", .type = "_$s6Client13CountIteratorVMn",
        .element = "_name_string", .failure = "_name_error", .failure_witness = SYM("_$ss5ErrorWS"),
        .next = "_count_next", .next_isolated = "_count_next_isolated" });
    af_sequence_conformance(m, &(AfSequenceConformance){
        .symbol = "_$s6Client5CountVSciAAMc", .type = "_$s6Client5CountVMn", .iterator = "_name_count",
        .element = "_name_string", .failure = "_name_error",
        .iterator_conformance = "_$s6Client13CountIteratorVScIAAMc", .make_iterator = "_count_iterate" });

    /* TypedIterator: next(isolation:) throws(Oops) -> Int?. */
    f = af_next_witness_begin(m, "_typed_next_isolated", AF_PUBLIC, true, &n);
    AfMem oops = af_slot(f, 16, 8), answer = af_slot(f, 8, 8);
    failed = af_block(f);
    none = af_block(f);
    ld(f, 0, n.isolation);
    ld(f, 1, af_at(n.isolation, 8));
    bl(f, "_client_isolation");
    af_call_begin(f, &call, (AfCallee){ .symbol = "_typed_stepTu", .results = AF_RESULTS(1, 0) });
    ld(f, 0, n.self);
    af_address(af_builder(f), af_text(f), 1, oops);
    af_call_end(f, &call);
    st(f, 0, answer);
    af_branch_zero(f, 0, true, true, none);
    w(f, 0xb100041fu); /* cmn x0, #1 */
    af_branch_cond(f, 0, failed);
    ld(f, 0, answer);
    ld(f, 9, n.result);
    w(f, me_str_x_imm(0, 9, 0));
    af_next_witness_some(f, &n, SYM("_$sSiN"));
    af_place(f, none);
    af_next_witness_none(f, &n, SYM("_$sSiN"));
    af_place(f, failed);
    af_next_witness_throw(f, &n, (AfType){ &oops_abi, ACC("_$s6Client4OopsVMa") }, oops);
    af_end(f);
    af_next_witness_forward(m, "_typed_next", AF_PUBLIC, false);
    make_iterator(m, "_typed_iterate", "_typed_make");
    af_iterator_conformance(m, &(AfIteratorConformance){
        .symbol = "_$s6Client13TypedIteratorVScIAAMc", .type = "_$s6Client13TypedIteratorVMn",
        .element = "_name_int", .failure = "_name_oops", .failure_witness = ACC("_oops_table"),
        .next = "_typed_next", .next_isolated = "_typed_next_isolated" });
    af_sequence_conformance(m, &(AfSequenceConformance){
        .symbol = "_$s6Client5TypedVSciAAMc", .type = "_$s6Client5TypedVMn", .iterator = "_name_typed",
        .element = "_name_int", .failure = "_name_oops",
        .iterator_conformance = "_$s6Client13TypedIteratorVScIAAMc", .make_iterator = "_typed_iterate" });

    /* ItemsIterator<T>: next() -> T?. The argument is a word of the type's metadata. */
    f = af_next_witness_begin(m, "_items_next", AF_PUBLIC, false, &n);
    AfMem element = af_slot(f, 8, 8);
    none = af_block(f);
    ld(f, 9, n.type);
    w(f, me_ldr_x_imm(9, 9, 16));
    st(f, 9, element);
    af_call_begin(f, &call, (AfCallee){ .symbol = "_items_stepTu", .results = AF_RESULTS(1, 0) });
    ld(f, 0, n.self);
    ld(f, 1, n.result);
    ld(f, 2, element);
    af_call_end(f, &call);
    w(f, 0x12000000u); /* and w0, w0, #1 */
    af_branch_zero(f, 0, false, true, none);
    af_next_witness_some(f, &n, in(element));
    af_place(f, none);
    af_next_witness_none(f, &n, in(element));
    af_end(f);
    af_next_witness_forward(m, "_items_next_isolated", AF_PUBLIC, true);
    MeBuilder *b = &m->mod->me;
    me_align(b, m->text, 2);
    me_def_here(b, "_items_iterate", m->text, true, false, false);
    me_emit_u32(b, m->text, me_ldr_x_imm(2, 0, 16));
    me_emit_u32(b, m->text, me_mov_x(0, 20));
    me_emit_u32(b, m->text, me_mov_x(1, 8));
    me_emit_b(b, m->text, "_items_make");
    af_iterator_conformance(m, &(AfIteratorConformance){
        .symbol = "_$s6Client13ItemsIteratorVyxGScIAAMc", .type = "_$s6Client13ItemsIteratorVMn",
        .element = "_name_param", .failure = "_name_never", .failure_witness = SYM("_$ss5NeverOs5ErrorsWP"),
        .next = "_items_next", .next_isolated = "_items_next_isolated" });
    af_sequence_conformance(m, &(AfSequenceConformance){
        .symbol = "_$s6Client5ItemsVyxGSciAAMc", .type = "_$s6Client5ItemsVMn", .iterator = "_name_items",
        .element = "_name_param", .failure = "_name_never",
        .iterator_conformance = "_$s6Client13ItemsIteratorVyxGScIAAMc", .make_iterator = "_items_iterate" });

    /* Our loop over our own type, with the table from our own record. */
    f = fn(m, "_count_loop", true, 0);
    b = af_builder(f);
    AfMem s = arg(f, 0), closure = af_slot(f, 16, 8), table = af_slot(f, 8, 8);
    st(f, 1, closure);
    st(f, 2, af_at(closure, 8));
    af_witness_table(b, m->text, "_$s6Client5CountVSciAAMc", ACC("_$s6Client5CountVMa"));
    st(f, 0, table);
    AfForAwait loop = { .type = ACC("_$s6Client5CountVMa"), .witness = in(table), .sequence = s,
                        .element = { &string_abi, SYM("_$sSSN") }, .failure = AF_FAIL_ANY, .thrown = af_block(f) };
    af_for_await_begin(f, &loop);
    body(f, &loop, closure);
    af_for_await_end(f, &loop);
    w(f, me_movz_w(0, 0));
    af_return(f);
    af_place(f, loop.thrown);
    ld(f, 20, loop.error);
    af_throw(f);
    af_end(f);

    /* The same with a typed failure of known layout: (sequence, Oops) -> sum, or -1. */
    f = fn(m, "_typed_loop", false, 0);
    s = arg(f, 0);
    AfMem out = arg(f, 1), sum = af_slot(f, 8, 8), caught = af_slot(f, 16, 8);
    table = af_slot(f, 8, 8);
    af_store(b = af_builder(f), m->text, 31, sum, 8);
    af_witness_table(b, m->text, "_$s6Client5TypedVSciAAMc", ACC("_$s6Client5TypedVMa"));
    st(f, 0, table);
    loop = (AfForAwait){ .type = ACC("_$s6Client5TypedVMa"), .witness = in(table), .sequence = s,
                         .element = { &int_abi, SYM("_$sSiN") }, .failure = AF_FAIL_TYPED,
                         .failure_type = { &oops_abi, ACC("_$s6Client4OopsVMa") }, .typed_error = caught,
                         .thrown = af_block(f) };
    af_for_await_begin(f, &loop);
    ld(f, 9, loop.value);
    ld(f, 10, sum);
    w(f, 0x8b0a012au); /* add x10, x9, x10 */
    st(f, 10, sum);
    af_for_await_end(f, &loop);
    ld(f, 0, sum);
    af_return(f);
    af_place(f, loop.thrown);
    ld(f, 9, out);
    ld(f, 10, caught);
    ld(f, 11, af_at(caught, 8));
    w(f, 0xa9002d2au); /* stp x10, x11, [x9] */
    w(f, 0x92800000u); /* mov x0, #-1 */
    af_return(f);
    af_end(f);
    emit_each(m, "_each_boxed", AF_FAIL_BOXED, false, NULL);
    emit_each(m, "_each_untyped", AF_FAIL_ANY, true, NULL);
}

/* ---- Clients ---- */

static const char prelude[] =
    "import Foundation\n"
    "nonisolated(unsafe) var alive = 0\n"
    "let lock = NSLock()\n"
    "public final class Token: Sendable {\n"
    "    public let id: Int\n"
    "    public init(_ i: Int) { id = i; lock.withLock { alive += 1 } }\n"
    "    deinit { lock.withLock { alive -= 1 } }\n"
    "}\n"
    "public struct Big: Sendable, Equatable {\n"
    "    var a: Int, s: String, t: Token, b: Int, u: String, v: Token, c: Int\n"
    "    public init(_ i: Int) {\n"
    "        a = i; s = \"first string that is not inline \\(i)\"; t = Token(i); b = -i\n"
    "        u = \"u\\(i)\"; v = Token(i + 1); c = i * 3\n"
    "    }\n"
    "    public static func == (x: Big, y: Big) -> Bool {\n"
    "        x.a == y.a && x.s == y.s && x.t.id == y.t.id && x.b == y.b && x.u == y.u && x.v.id == y.v.id && x.c == y.c\n"
    "    }\n"
    "}\n"
    "public struct Oops: Error { let id: Int, token: Token; init(_ i: Int) { id = i; token = Token(i) } }\n"
    "func expect(_ ok: Bool, _ tag: Int = 0, line: Int = #line) {\n"
    "    if !ok { print(\"failed at line \\(line), tag \\(tag)\"); exit(1) }\n"
    "}\n"
    "func onMainThread() -> Bool { Thread.isMainThread }\n"
    "func text(_ i: Int) -> String { \"a string too long to be stored inline \\(i)\" }\n"
    "/* Pass initialized memory whose value the callee consumes. */\n"
    "func give<V, R>(_ value: V, _ body: (UnsafeMutablePointer<V>) -> R) -> R {\n"
    "    let p = UnsafeMutablePointer<V>.allocate(capacity: 1)\n"
    "    p.initialize(to: value)\n"
    "    defer { p.deallocate() }\n"
    "    return body(p)\n"
    "}\n"
    "@_silgen_name(\"client_error\") public func clientError() -> any Error { Oops(1000) }\n"
    "@main struct Client {\n"
    "    static func main() async throws {\n"
    "        try await test()\n"
    "        for _ in 0..<500 where lock.withLock({ alive }) != 0 { try await Task.sleep(nanoseconds: 1_000_000) }\n"
    "        expect(lock.withLock { alive } == 0, lock.withLock { alive })\n"
    "        print(\"client passed\")\n"
    "    }\n"
    "}\n";

static const char client_each[] =
    "typealias Each<S: AsyncSequence> = (UnsafeMutablePointer<S>, (UnsafeMutablePointer<S.Element>) -> Int32,\n"
    "    UnsafeMutablePointer<S.Failure>, (any Actor)?, UnownedSerialExecutor) async throws -> Int32\n"
    "@_silgen_name(\"each_boxed\") func eachBoxed<S: AsyncSequence>(_ s: UnsafeMutablePointer<S>,\n"
    "    _ body: (UnsafeMutablePointer<S.Element>) -> Int32, _ fail: UnsafeMutablePointer<S.Failure>,\n"
    "    _ isolation: (any Actor)?, _ executor: UnownedSerialExecutor) async throws -> Int32\n"
    "@_silgen_name(\"each_untyped\") func eachUntyped<S: AsyncSequence>(_ s: UnsafeMutablePointer<S>,\n"
    "    _ body: (UnsafeMutablePointer<S.Element>) -> Int32, _ fail: UnsafeMutablePointer<S.Failure>,\n"
    "    _ isolation: (any Actor)?, _ executor: UnownedSerialExecutor) async throws -> Int32\n";

static const char client_loops[] =
    "@_silgen_name(\"each_typed\") func eachTyped<S: AsyncSequence>(_ s: UnsafeMutablePointer<S>,\n"
    "    _ body: (UnsafeMutablePointer<S.Element>) -> Int32, _ fail: UnsafeMutablePointer<S.Failure>,\n"
    "    _ isolation: (any Actor)?, _ executor: UnownedSerialExecutor) async throws -> Int32\n"
    "@_silgen_name(\"each_main\") @MainActor func eachMain<S: AsyncSequence>(_ s: UnsafeMutablePointer<S>,\n"
    "    _ body: (UnsafeMutablePointer<S.Element>) -> Int32, _ fail: UnsafeMutablePointer<S.Failure>,\n"
    "    _ isolation: (any Actor)?, _ executor: UnownedSerialExecutor) async throws -> Int32\n"
    "@_silgen_name(\"each_int\") func eachInt(_ s: UnsafeMutablePointer<AsyncStream<Int>>, _ body: (UnsafeMutablePointer<Int>) -> Int32) async throws -> Int32\n"
    "@_silgen_name(\"each_void\") func eachVoid(_ s: UnsafeMutablePointer<AsyncStream<Void>>, _ body: (UnsafeMutablePointer<Void>) -> Int32) async throws -> Int32\n"
    "@_silgen_name(\"each_string\") func eachString(_ s: UnsafeMutablePointer<AsyncThrowingStream<String, any Error>>, _ body: (UnsafeMutablePointer<String>) -> Int32) async throws -> Int32\n"
    "@_silgen_name(\"each_big\") func eachBig(_ s: UnsafeMutablePointer<AsyncThrowingStream<Big, any Error>>, _ body: (UnsafeMutablePointer<Big>) -> Int32) async throws -> Int32\n"
    "@_silgen_name(\"each_int_untyped\") func eachIntUntyped(_ s: UnsafeMutablePointer<AsyncStream<Int>>, _ body: (UnsafeMutablePointer<Int>) -> Int32) async throws -> Int32\n"
    "@_silgen_name(\"each_actor\") func eachActor<S: AsyncSequence>(_ s: UnsafeMutablePointer<S>,\n"
    "    _ body: (UnsafeMutablePointer<S.Element>) -> Int32, _ fail: UnsafeMutablePointer<S.Failure>,\n"
    "    _ isolation: (any Actor)?, _ executor: UnownedSerialExecutor) async throws -> Int32\n"
    "@_silgen_name(\"each_actor_typed\") func eachActorTyped<S: AsyncSequence>(_ s: UnsafeMutablePointer<S>,\n"
    "    _ body: (UnsafeMutablePointer<S.Element>) -> Int32, _ fail: UnsafeMutablePointer<S.Failure>,\n"
    "    _ isolation: (any Actor)?, _ executor: UnownedSerialExecutor) async throws -> Int32\n"
    "@_silgen_name(\"nested\") func nested(_ s: UnsafeMutablePointer<AsyncStream<Int>>) async -> Int\n"
    "@_silgen_name(\"client_stream\") public func clientStream(_ n: Int) -> AsyncStream<Int> { ints(n) }\n"
    "@_silgen_name(\"client_on_main\") public func clientOnMain() { expect(onMainThread()) }\n"
    "actor Keeper {}\n"
    "let keeper = Keeper()\n"
    "@_silgen_name(\"client_on_actor\") public func clientOnActor() { keeper.preconditionIsolated() }\n"
    "\n"
    "func ints(_ n: Int) -> AsyncStream<Int> {\n"
    "    AsyncStream { c in Task.detached { for i in 1...n { if i % 3 == 0 { await Task.yield() }; c.yield(i) }; c.finish() } }\n"
    "}\n"
    "/* Suspends in different ways, fails after count elements if asked, and owns a token\n"
    " * in the sequence, the iterator, the elements and the error. */\n"
    "struct Source<E: Sendable, F: Error>: AsyncSequence, Sendable {\n"
    "    let count: Int, fail: F?, make: @Sendable (Int) -> E\n"
    "    let token = Token(1)\n"
    "    struct AsyncIterator: AsyncIteratorProtocol {\n"
    "        let s: Source, token = Token(2)\n"
    "        var i = 0\n"
    "        mutating func next() async throws(F) -> E? { try await next(isolation: nil) }\n"
    "        mutating func next(isolation: isolated (any Actor)?) async throws(F) -> E? {\n"
    "            isolation?.preconditionIsolated()\n"
    "            if isolation === MainActor.shared { expect(onMainThread()) }\n"
    "            expect(token.id == 2 && s.token.id == 1)\n"
    "            i += 1\n"
    "            if i % 3 == 0 { await Task.yield() }\n"
    "            if i % 7 == 0 { try? await Task.sleep(nanoseconds: 1000) }\n"
    "            if i <= s.count { return s.make(i) }\n"
    "            if let f = s.fail { throw f }\n"
    "            return nil\n"
    "        }\n"
    "    }\n"
    "    func makeAsyncIterator() -> AsyncIterator { AsyncIterator(s: self) }\n"
    "}\n"
    "/* mode: how the body reacts to its stop-th element. Odd elements are skipped in mode 4. */\n"
    "func check<S: AsyncSequence>(_ s: S, count: Int, fails: Bool, which: Int, mode: Int32, stop: Int,\n"
    "        _ same: @escaping (S.Element, Int) -> Bool, _ failure: (S.Failure) -> Bool) async throws where S: Sendable {\n"
    "    var seen = 0\n"
    "    let failed = UnsafeMutablePointer<S.Failure>.allocate(capacity: 1)\n"
    "    let p = UnsafeMutablePointer<S>.allocate(capacity: 1)\n"
    "    p.initialize(to: s)\n"
    "    defer { p.deallocate(); failed.deallocate() }\n"
    "    let body: (UnsafeMutablePointer<S.Element>) -> Int32 = { e in\n"
    "        seen += 1\n"
    "        if mode == 4 && seen % 2 == 1 { expect(same(e.pointee, seen)); return 4 }\n"
    "        expect(same(e.move(), seen), seen)\n"
    "        return mode < 4 && seen == stop ? mode : 0\n"
    "    }\n"
    "    let main = MainActor.sharedUnownedExecutor\n"
    "    let typed = which == 2 || which == 5\n"
    "    let stopped = mode > 0 && mode < 4 && stop <= count\n"
    "    do {\n"
    "        let r: Int32 = switch which {\n"
    "        case 0: try await eachBoxed(p, body, failed, nil, main)\n"
    "        case 1: try await eachUntyped(p, body, failed, nil, main)\n"
    "        case 2: try await eachTyped(p, body, failed, nil, main)\n"
    "        case 4: try await eachActor(p, body, failed, nil, keeper.unownedExecutor)\n"
    "        case 5: try await eachActorTyped(p, body, failed, keeper, keeper.unownedExecutor)\n"
    "        default: try await onMain(Un(v: (p, body, failed)))\n"
    "        }\n"
    "        if r == 4 { expect(typed && fails && !stopped && failure(failed.move())) }\n"
    "        else { expect((stopped || !fails) && r == (stopped && mode == 2 ? 2 : 0) && !(stopped && mode == 3)) }\n"
    "    } catch let e as Oops where e.id == 1000 { expect(stopped && mode == 3 && e.token.id == 1000) }\n"
    "    catch { expect(!typed && fails && !stopped && failure(error as! S.Failure)) }\n"
    "    expect(seen == (stopped ? stop : count), seen)\n"
    "}\n"
    "struct Un<V>: @unchecked Sendable { let v: V }\n"
    "@MainActor func onMain<S: AsyncSequence>(_ a: Un<(UnsafeMutablePointer<S>, (UnsafeMutablePointer<S.Element>) -> Int32,\n"
    "        UnsafeMutablePointer<S.Failure>)>) async throws -> Int32 {\n"
    "    try await eachMain(a.v.0, a.v.1, a.v.2, MainActor.shared, MainActor.sharedUnownedExecutor)\n"
    "}\n"
    "struct Wide: Error { var a = 1, b = 2, c = 3, d = 4, e = 5; let t = Token(9) }\n"
    "enum Bare: Error { case only }\n"
    "func all<E: Sendable>(_ which: Int, _ make: @escaping @Sendable (Int) -> E, _ same: @escaping (E, Int) -> Bool) async throws {\n"
    "    for count in [0, 1, 9] { for mode in Int32(0)..<5 { for stop in [1, 4] where mode < 4 || stop == 1 {\n"
    "        try await check(Source<E, Never>(count: count, fail: nil, make: make), count: count, fails: false,\n"
    "            which: which, mode: mode, stop: stop, same) { _ in false }\n"
    "        try await check(Source<E, Oops>(count: count, fail: Oops(5), make: make), count: count, fails: true,\n"
    "            which: which, mode: mode, stop: stop, same) { $0.id == 5 && $0.token.id == 5 }\n"
    "        try await check(Source<E, Wide>(count: count, fail: Wide(), make: make), count: count, fails: true,\n"
    "            which: which, mode: mode, stop: stop, same) { $0.e == 5 && $0.t.id == 9 }\n"
    "        try await check(Source<E, Bare>(count: count, fail: .only, make: make), count: count, fails: true,\n"
    "            which: which, mode: mode, stop: stop, same) { $0 == .only }\n"
    "        try await check(Source<E, any Error>(count: count, fail: Oops(6), make: make), count: count, fails: true,\n"
    "            which: which, mode: mode, stop: stop, same) { ($0 as! Oops).id == 6 }\n"
    "    } } }\n"
    "}\n"
    "func test() async throws {\n"
    "    for which in 0..<6 {\n"
    "        try await all(which, { $0 }) { $0 == $1 }\n"
    "        try await all(which, { text($0) }) { $0 == text($1) }\n"
    "        try await all(which, { Big($0) }) { $0 == Big($1) }\n"
    "        try await all(which, { Token($0) }) { $0.id == $1 }\n"
    "        try await all(which, { _ in () }) { (_: Void, _) in true }\n"
    "        try await all(which, { $0 % 2 == 0 ? nil : $0 }) { (e: Int?, i) in e == (i % 2 == 0 ? nil : i) }\n"
    "        try await all(which, { Token($0) as any Sendable }) { ($0 as! Token).id == $1 }\n"
    "        /* Library sequences, and one that is only known as an existential. */\n"
    "        try await check(ints(20).map { text($0) }, count: 20, fails: false, which: which, mode: 0, stop: 0, { $0 == text($1) }) { _ in false }\n"
    "        try await check(ints(20).filter { $0 % 2 == 0 }, count: 10, fails: false, which: which, mode: 1, stop: 3, { $0 == 2 * $1 }) { _ in false }\n"
    "        let any: any AsyncSequence<Int, Never> & Sendable = ints(8)\n"
    "        try await check(any, count: 8, fails: false, which: which, mode: 0, stop: 0, { $0 as Int == $1 }) { _ in false }\n"
    "    }\n"
    "    for i in 0..<100 {\n"
    "        var sum = 0, n = 0\n"
    "        let r = try await give(ints(10)) { p in UncheckedBox(p) }.run { p in try await eachInt(p) { sum += $0.pointee; return i % 2 == 0 || sum < 10 ? 0 : 1 } }\n"
    "        expect(r == 0 && sum == (i % 2 == 0 ? 55 : 10))\n"
    "        sum = 0\n"
    "        _ = try await box(ints(10)).run { p in try await eachIntUntyped(p) { sum += $0.pointee; return 0 } }\n"
    "        expect(sum == 55)\n"
    "        _ = try await box(ints(6).voids()).run { p in try await eachVoid(p) { _ in n += 1; return 0 } }\n"
    "        expect(n == 6)\n"
    "        for (k, mode) in [Int32(0), 1, 2, 3, 4].enumerated() {\n"
    "            n = 0\n"
    "            do {\n"
    "                let r = try await box(strings(i % 9, { text($0) })).run { p in try await eachString(p) { e in\n"
    "                    n += 1\n"
    "                    if mode == 4 && n % 2 == 0 { expect(e.pointee == text(n)); return 4 }\n"
    "                    expect(e.move() == text(n)); return n == 3 && mode < 4 ? mode : 0 } }\n"
    "                expect(n == 3 && r == (k == 2 ? 2 : 0))\n"
    "            } catch let e as Oops { expect(e.id == 1000 ? k == 3 && n == 3 : n == i % 9) }\n"
    "            n = 0\n"
    "            do {\n"
    "                let r = try await box(strings(i % 9, { Big($0) })).run { p in try await eachBig(p) { e in\n"
    "                    n += 1\n"
    "                    if mode == 4 && n % 2 == 0 { expect(e.pointee == Big(n)); return 4 }\n"
    "                    expect(e.move() == Big(n)); return n == 3 && mode < 4 ? mode : 0 } }\n"
    "                expect(n == 3 && r == (k == 2 ? 2 : 0))\n"
    "            } catch let e as Oops { expect(e.id == 1000 ? k == 3 && n == 3 : n == i % 9) }\n"
    "        }\n"
    "        let total = try await box(ints(10)).run { p in await nested(p) }\n"
    "        expect(total == (1...10).reduce(0) { $0 + (1...min($1, 7)).reduce(0, +) })\n"
    "    }\n"
    "    try await cancelled()\n"
    "    await foreign()\n"
    "}\n"
    "/* A Failure that is an NSError, or holds one, becomes that NSError and not a box around it. */\n"
    "final class Mine: NSError, @unchecked Sendable {\n"
    "    let token = Token(11)\n"
    "    init() { super.init(domain: \"mine\", code: 3, userInfo: [\"key\": 5]) }\n"
    "    required init?(coder: NSCoder) { nil }\n"
    "}\n"
    "extension AsyncIteratorProtocol {\n"
    "    @_silgen_name(\"forward_next\") mutating func forwardNext() async throws -> Element?\n"
    "}\n"
    "func caught<S: AsyncSequence>(_ how: Int, _ s: S) async -> any Error where S: Sendable {\n"
    "    let p = UnsafeMutablePointer<S>.allocate(capacity: 1), f = UnsafeMutablePointer<S.Failure>.allocate(capacity: 1)\n"
    "    defer { p.deallocate(); f.deallocate() }\n"
    "    if how == 1 || how == 2 { p.initialize(to: s) }\n"
    "    let body: (UnsafeMutablePointer<S.Element>) -> Int32 = { _ = $0.move(); return 0 }\n"
    "    do {\n"
    "        switch how {\n"
    "        case 0: for try await _ in s {}\n"
    "        case 1: _ = try await eachBoxed(p, body, f, nil, MainActor.sharedUnownedExecutor)\n"
    "        case 2: _ = try await onMain(Un(v: (p, body, f)))\n"
    "        default: var i = s.makeAsyncIterator(); while try await i.forwardNext() != nil {}\n"
    "        }\n"
    "        fatalError(\"no error\")\n"
    "    } catch { return error }\n"
    "}\n"
    "func foreign() async {\n"
    "    for how in 0..<4 { for _ in 0..<20 {\n"
    "        let mine = Mine()\n"
    "        let a = await caught(how, Source<Int, Mine>(count: 2, fail: mine, make: { $0 }))\n"
    "        expect(a as NSError === mine && type(of: a) == Mine.self, how)\n"
    "        let b = await caught(how, Source<Int, any Error>(count: 2, fail: mine, make: { $0 }))\n"
    "        expect(b as NSError === mine && type(of: b) == Mine.self, how)\n"
    "        let url = URLError(.badURL, userInfo: [\"key\": mine])\n"
    "        let c = await caught(how, Source<Int, URLError>(count: 2, fail: url, make: { $0 }))\n"
    "        let n = c as NSError\n"
    "        expect(n.domain == NSURLErrorDomain && n.code == -1000 && n.userInfo[\"key\"] as AnyObject === mine, how)\n"
    "        expect((c as? URLError)?.code == .badURL && (c as? URLError)?.userInfo[\"key\"] as AnyObject === mine, how)\n"
    "        let d = await caught(how, Source<Int, Oops>(count: 2, fail: Oops(5), make: { $0 }))\n"
    "        expect((d as? Oops)?.token.id == 5 && type(of: d) == Oops.self, how)\n"
    "    } }\n"
    "}\n"
    "/* Cancelling the task ends a stream that would otherwise wait forever. */\n"
    "func cancelled() async throws {\n"
    "    for i in 0..<100 {\n"
    "        let (stream, c) = AsyncStream.makeStream(of: Big.self)\n"
    "        let (started, go) = AsyncStream.makeStream(of: Void.self)\n"
    "        let task = Task.detached {\n"
    "            var n = 0\n"
    "            let fail = UnsafeMutablePointer<Never>.allocate(capacity: 1)\n"
    "            defer { fail.deallocate() }\n"
    "            _ = try await box(stream).run { p in try await eachBoxed(p, { e in\n"
    "                n += 1; expect(e.move() == Big(n)); if n == 2 { go.finish() }; return 0 }, fail, nil, MainActor.sharedUnownedExecutor) }\n"
    "            expect(Task.isCancelled)\n"
    "            return n\n"
    "        }\n"
    "        c.yield(Big(1)); c.yield(Big(2))\n"
    "        for await _ in started {}\n"
    "        if i % 2 == 0 { await Task.yield() }\n"
    "        task.cancel()\n"
    "        let n = try await task.value\n"
    "        expect(n == 2)\n"
    "        withExtendedLifetime(c) {}\n"
    "    }\n"
    "}\n"
    "struct UncheckedBox<S>: @unchecked Sendable {\n"
    "    let p: UnsafeMutablePointer<S>\n"
    "    init(_ p: UnsafeMutablePointer<S>) { let q = UnsafeMutablePointer<S>.allocate(capacity: 1); q.moveInitialize(from: p, count: 1); self.p = q }\n"
    "    func run<R>(_ body: (UnsafeMutablePointer<S>) async throws -> R) async throws -> R { defer { p.deallocate() }; return try await body(p) }\n"
    "}\n"
    "func box<S>(_ s: S) -> UncheckedBox<S> { give(s) { UncheckedBox($0) } }\n"
    "func strings<E: Sendable>(_ n: Int, _ make: @escaping @Sendable (Int) -> E) -> AsyncThrowingStream<E, any Error> {\n"
    "    AsyncThrowingStream { c in Task.detached {\n"
    "        var i = 0\n"
    "        while i < n { i += 1; if i % 2 == 0 { await Task.yield() }; c.yield(make(i)) }\n"
    "        c.finish(throwing: Oops(i)) } }\n"
    "}\n"
    "extension AsyncStream<Int> {\n"
    "    func voids() -> AsyncStream<Void> { AsyncStream<Void> { c in Task.detached { for await _ in self { c.yield() }; c.finish() } } }\n"
    "}\n";

/* $S is the stream type, $K the suffix of our functions, $A the way to await it. Lines that
 * start with ! are for throwing streams only, with ? for the others. */
static const char client_stream[] =
    "@_silgen_name(\"make_unbounded_$K\") func makeUnbounded<T>(_ s: UnsafeMutablePointer<$S>, _ c: UnsafeMutablePointer<$S.Continuation>, _ limit: Int, _ t: T.Type)\n"
    "@_silgen_name(\"make_oldest_$K\") func makeOldest<T>(_ s: UnsafeMutablePointer<$S>, _ c: UnsafeMutablePointer<$S.Continuation>, _ limit: Int)\n"
    "@_silgen_name(\"make_newest_$K\") func makeNewest<T>(_ s: UnsafeMutablePointer<$S>, _ c: UnsafeMutablePointer<$S.Continuation>, _ limit: Int)\n"
    "@_silgen_name(\"create_$K\") func create<T>(_ s: UnsafeMutablePointer<$S>, _ limit: Int, _ build: ($S.Continuation) -> Void)\n"
    "?@_silgen_name(\"unfold_$K\") func unfold<T>(_ s: UnsafeMutablePointer<$S>, _ f: @escaping () async -> T?, _ c: @escaping @Sendable () -> Void)\n"
    "!@_silgen_name(\"unfold_$K\") func unfold<T>(_ s: UnsafeMutablePointer<$S>, _ f: @escaping () async throws -> T?)\n"
    "@_silgen_name(\"yield_$K\") func yield<T>(_ c: UnsafePointer<$S.Continuation>, _ v: UnsafeMutablePointer<T>, _ r: UnsafeMutablePointer<$S.Continuation.YieldResult>)\n"
    "@_silgen_name(\"yield_drop_$K\") func yieldDrop<T>(_ c: UnsafePointer<$S.Continuation>, _ v: UnsafeMutablePointer<T>)\n"
    "?@_silgen_name(\"yield_with_$K\") func yieldWith<T>(_ c: UnsafePointer<$S.Continuation>, _ v: UnsafePointer<Result<T, Never>>)\n"
    "!@_silgen_name(\"yield_with_$K\") func yieldWith<T>(_ c: UnsafePointer<$S.Continuation>, _ v: UnsafePointer<Result<T, any Error>>)\n"
    "@_silgen_name(\"finish_$K\") func finish<T>(_ c: UnsafePointer<$S.Continuation>)\n"
    "!@_silgen_name(\"fail_$K\") func fail<T>(_ c: UnsafePointer<$S.Continuation>, _ e: any Error)\n"
    "@_silgen_name(\"handler_$K\") func handler<T>(_ c: UnsafePointer<$S.Continuation>, _ f: @escaping @Sendable ($S.Continuation.Termination) -> Void)\n"
    "@_silgen_name(\"no_handler_$K\") func noHandler<T>(_ c: UnsafePointer<$S.Continuation>)\n"
    "@_silgen_name(\"type_stream_$K\") func typeStream<T>() -> $S.Type\n"
    "@_silgen_name(\"type_iterator_$K\") func typeIterator<T>() -> $S.Iterator.Type\n"
    "@_silgen_name(\"type_continuation_$K\") func typeContinuation<T>() -> $S.Continuation.Type\n"
    "@_silgen_name(\"type_result_$K\") func typeResult<T>() -> $S.Continuation.YieldResult.Type\n"
    "@_silgen_name(\"type_policy_$K\") func typePolicy<T>() -> $S.Continuation.BufferingPolicy.Type\n"
    "@_silgen_name(\"type_termination_$K\") func typeTermination<T>() -> $S.Continuation.Termination.Type\n"
    "final class Box<V>: @unchecked Sendable { var v: V; init(_ v: V) { self.v = v } }\n"
    "\n"
    "func made<T>(_ kind: Int, _ limit: Int, _ t: T.Type) -> ($S, $S.Continuation) {\n"
    "    let s = UnsafeMutablePointer<$S>.allocate(capacity: 1), c = UnsafeMutablePointer<$S.Continuation>.allocate(capacity: 1)\n"
    "    defer { s.deallocate(); c.deallocate() }\n"
    "    switch kind { case 0: makeUnbounded(s, c, limit, t); case 1: makeOldest(s, c, limit); default: makeNewest(s, c, limit) }\n"
    "    return (s.move(), c.move())\n"
    "}\n"
    "func put<T>(_ c: $S.Continuation, _ v: T) -> $S.Continuation.YieldResult {\n"
    "    let r = UnsafeMutablePointer<$S.Continuation.YieldResult>.allocate(capacity: 1)\n"
    "    defer { r.deallocate() }\n"
    "    give(v) { v in withUnsafePointer(to: c) { yield($0, v, r) } }\n"
    "    return r.move()\n"
    "}\n"
    "func collect<T>(_ s: $S) async throws -> [T] { var r = [T](); for $A x in s { r.append(x) }; return r }\n"
    "\n"
    "func run<T: Sendable & Equatable>(_ mk: @escaping @Sendable (Int) -> T) async throws {\n"
    "    let mine: [Any.Type] = [typeStream() as $S.Type, typeIterator() as $S.Iterator.Type, typeContinuation() as $S.Continuation.Type,\n"
    "        typeResult() as $S.Continuation.YieldResult.Type, typePolicy() as $S.Continuation.BufferingPolicy.Type,\n"
    "        typeTermination() as $S.Continuation.Termination.Type]\n"
    "    let theirs: [Any.Type] = [$S.self, $S.Iterator.self, $S.Continuation.self, $S.Continuation.YieldResult.self,\n"
    "        $S.Continuation.BufferingPolicy.self, $S.Continuation.Termination.self]\n"
    "    for i in 0..<6 { expect(mine[i] == theirs[i], i) }\n"
    "    /* Every element arrives in order, whoever waits first. */\n"
    "    var (s, c) = made(0, 0, T.self)\n"
    "    let sent = c\n"
    "    Task.detached {\n"
    "        for i in 0..<40 {\n"
    "            if i % 5 == 0 { await Task.yield() }\n"
    "            if i % 3 == 0 { give(mk(i)) { v in withUnsafePointer(to: sent) { yieldDrop($0, v) } } }\n"
    "            else if i % 3 == 1 { withUnsafePointer(to: .success(mk(i))) { v in withUnsafePointer(to: sent) { yieldWith($0, v) } } }\n"
    "            else if case .enqueued(let n) = put(sent, mk(i)) { expect(n == .max || n > 0) } else { expect(false) }\n"
    "        }\n"
    "        withUnsafePointer(to: sent) { finish($0) }\n"
    "    }\n"
    "    let got = try await collect(s)\n"
    "    expect(got == (0..<40).map(mk))\n"
    "    if case .terminated = put(c, mk(1)) {} else { expect(false) }\n"
    "\n"
    "    /* Bounded buffers, and what they drop. */\n"
    "    for kind in 1...2 {\n"
    "        (s, c) = made(kind, 2, T.self)\n"
    "        for i in 0..<5 {\n"
    "            switch put(c, mk(i)) {\n"
    "            case .enqueued(let left): expect(i < 2 && left == 1 - i, left)\n"
    "            case .dropped(let v): expect(i >= 2 && v == mk(kind == 1 ? i : [0, 1, 0, 1, 3][i]), i)\n"
    "            default: expect(false)\n"
    "            }\n"
    "            if i > 2 { give(mk(i)) { v in withUnsafePointer(to: c) { yieldDrop($0, v) } } }\n"
    "        }\n"
    "        withUnsafePointer(to: c) { finish($0) }\n"
    "        let got = try await collect(s)\n"
    "        expect(got == (kind == 1 ? [mk(0), mk(1)] : [mk(4), mk(4)]))\n"
    "    }\n"
    "\n"
    "    /* Termination handlers: replaced, removed, called for finish and for cancel. */\n"
    "    for round in 0..<3 {\n"
    "        (s, c) = made(0, 0, T.self)\n"
    "        let calls = Box((0, 0)), token = Token(3)\n"
    "        withUnsafePointer(to: c) { handler($0) { _ in expect(token.id == 0) } }\n"
    "        withUnsafePointer(to: c) { noHandler($0) }\n"
    "        expect(c.onTermination == nil)\n"
    "        if round < 2 { withUnsafePointer(to: c) { handler($0) { why in\n"
    "            expect(token.id == 3)\n"
    "            lock.withLock { if case .cancelled = why { calls.v.0 += 1 } else { calls.v.1 += 1 } }\n"
    "        } } }\n"
    "        if round == 0 {\n"
    "            withUnsafePointer(to: c) { finish($0) }\n"
    "            expect(lock.withLock { calls.v == (0, 1) })\n"
    "        } else {\n"
    "            let stream = s\n"
    "            let task = Task.detached { try await collect(stream).count }\n"
    "            await Task.yield()\n"
    "            task.cancel()\n"
    "            let n = try await task.value\n"
    "            expect(n == 0 && lock.withLock { calls.v == (round == 1 ? 1 : 0, 0) })\n"
    "        }\n"
    "    }\n"
    "\n"
    "    /* The closure form, resumed from another thread. */\n"
    "    let p = UnsafeMutablePointer<$S>.allocate(capacity: 1)\n"
    "    defer { p.deallocate() }\n"
    "    let token = Token(4)\n"
    "    create(p, 3) { c in\n"
    "        expect(token.id == 4)\n"
    "        for i in 0..<6 { c.yield(mk(i)) }\n"
    "        DispatchQueue.global().async { c.finish() }\n"
    "    }\n"
    "    let built = try await collect(p.move())\n"
    "    expect(built == [mk(3), mk(4), mk(5)])\n"
    "\n"
    "    /* Unfolding from an async producer. */\n"
    "    let count = Box(0)\n"
    "?    unfold(p, { await Task.yield(); count.v += 1; return count.v > 9 || token.id != 4 ? nil : mk(count.v) }, { expect(false) })\n"
    "!    unfold(p, { await Task.yield(); count.v += 1; return count.v > 9 || token.id != 4 ? nil : mk(count.v) })\n"
    "    let unfolded = try await collect(p.move())\n"
    "    expect(unfolded == (1...9).map(mk))\n"
    "?    /* Cancelled while the producer waits: the same calls as for a stream made by swiftc. */\n"
    "?    var calls = [Int]()\n"
    "?    for native in [false, true] {\n"
    "?        let cancelled = Box(0)\n"
    "?        let wait: () async -> T? = { try? await Task.sleep(nanoseconds: 1_000_000_000_000); return mk(0) }\n"
    "?        let stop: @Sendable () -> Void = { lock.withLock { cancelled.v += token.id } }\n"
    "?        if native { p.initialize(to: AsyncStream(unfolding: wait, onCancel: stop)) } else { unfold(p, wait, stop) }\n"
    "?        let waiting = p.move()\n"
    "?        let task = Task.detached { try await collect(waiting).count }\n"
    "?        try await Task.sleep(nanoseconds: 1_000_000)\n"
    "?        task.cancel()\n"
    "?        let n = try await task.value\n"
    "?        calls.append(lock.withLock { cancelled.v } * 100 + n)\n"
    "?    }\n"
    "?    expect(calls[0] == calls[1] && calls[0] >= 400, calls[0] * 10000 + calls[1])\n"
    "!    unfold(p, { await Task.yield(); count.v -= 1; if count.v < 5 { throw Oops(count.v) }; return mk(count.v) })\n"
    "!    var n = 0\n"
    "!    do { for try await x in p.move() { expect(x == mk(9 - n)); n += 1 }; expect(false) }\n"
    "!    catch let e as Oops { expect(e.id == 4 && n == 5, n) }\n"
    "!    for how in 0..<2 {\n"
    "!        (s, c) = made(0, 0, T.self)\n"
    "!        for i in 0..<3 { _ = put(c, mk(i)) }\n"
    "!        if how == 0 { withUnsafePointer(to: c) { fail($0, Oops(8)) } }\n"
    "!        else { withUnsafePointer(to: .failure(Oops(8))) { v in withUnsafePointer(to: c) { yieldWith($0, v) } } }\n"
    "!        n = 0\n"
    "!        do { for try await x in s { expect(x == mk(n)); n += 1 }; expect(false) }\n"
    "!        catch let e as Oops { expect(e.id == 8 && e.token.id == 8 && n == 3, n) }\n"
    "!    }\n"
    "}\n"
    "func test() async throws {\n"
    "    for _ in 0..<20 {\n"
    "        try await run { $0 }\n"
    "        try await run { text($0) }\n"
    "        try await run { Big($0) }\n"
    "        try await run { UInt8($0) }\n"
    "        try await run { $0 % 2 == 0 ? nil : text($0) }\n"
    "        try await run { [Double($0), 1] }\n"
    "    }\n"
    "    let (s, c) = made(0, 0, Void.self)\n"
    "    for _ in 0..<4 { withUnsafePointer(to: c) { yieldVoid($0) } }\n"
    "    c.finish()\n"
    "    let n = try await collect(s).count\n"
    "    expect(n == 4)\n"
    "}\n";

static const char client_conform[] =
    "/* These types have no conformance here. It is found at run time. */\n"
    "public struct Count { let n: Int, fails: Bool, t = Token(1) }\n"
    "public struct CountIterator {\n"
    "    let s: Count, t = Token(2)\n"
    "    var i = 0\n"
    "    @_silgen_name(\"count_step\") public mutating func step() async throws -> String? {\n"
    "        expect(t.id == 2 && s.t.id == 1)\n"
    "        i += 1\n"
    "        if i % 2 == 0 { await Task.yield() }\n"
    "        if i <= s.n { return text(i) }\n"
    "        if s.fails { throw Oops(i) }\n"
    "        return nil\n"
    "    }\n"
    "}\n"
    "@_silgen_name(\"count_make\") public func countMake(_ s: UnsafeMutablePointer<Count>, _ out: UnsafeMutablePointer<CountIterator>) {\n"
    "    out.initialize(to: CountIterator(s: s.move()))\n"
    "}\n"
    "public struct Typed { let n: Int, fails: Bool, t = Token(3) }\n"
    "public struct TypedIterator { let s: Typed; var i = 0; let t = Token(4) }\n"
    "@_silgen_name(\"typed_make\") public func typedMake(_ s: UnsafeMutablePointer<Typed>, _ out: UnsafeMutablePointer<TypedIterator>) {\n"
    "    out.initialize(to: TypedIterator(s: s.move()))\n"
    "}\n"
    "@_silgen_name(\"typed_step\") public func typedStep(_ it: UnsafeMutablePointer<TypedIterator>, _ fail: UnsafeMutablePointer<Oops>) async -> Int {\n"
    "    it.pointee.i += 1\n"
    "    let i = it.pointee.i\n"
    "    if i % 2 == 0 { await Task.yield() }\n"
    "    if i <= it.pointee.s.n { return i }\n"
    "    if it.pointee.s.fails { fail.initialize(to: Oops(i)); return -1 }\n"
    "    return 0\n"
    "}\n"
    "@_silgen_name(\"client_isolation\") public func clientIsolation(_ a: (any Actor)?) {\n"
    "    a?.preconditionIsolated()\n"
    "    if a === MainActor.shared { expect(onMainThread()); lock.withLock { onMain += 1 } }\n"
    "}\n"
    "nonisolated(unsafe) var onMain = 0\n"
    "public struct Items<T> { let items: [T], t = Token(5) }\n"
    "public struct ItemsIterator<T> { let s: Items<T>; var i = 0 }\n"
    "@_silgen_name(\"items_make\") public func itemsMake<T>(_ s: UnsafeMutablePointer<Items<T>>, _ out: UnsafeMutablePointer<ItemsIterator<T>>) {\n"
    "    out.initialize(to: ItemsIterator(s: s.move()))\n"
    "}\n"
    "@_silgen_name(\"items_step\") public func itemsStep<T>(_ it: UnsafeMutablePointer<ItemsIterator<T>>, _ out: UnsafeMutablePointer<T>) async -> Bool {\n"
    "    let i = it.pointee.i\n"
    "    if i % 2 == 1 { await Task.yield() }\n"
    "    if i == it.pointee.s.items.count { return false }\n"
    "    out.initialize(to: it.pointee.s.items[i])\n"
    "    it.pointee.i += 1\n"
    "    return true\n"
    "}\n"
    "@_silgen_name(\"typed_loop\") func typedLoop(_ s: UnsafeMutablePointer<Typed>, _ e: UnsafeMutablePointer<Oops>) async -> Int\n"
    "@_silgen_name(\"count_loop\") func countLoop(_ s: UnsafeMutablePointer<Count>, _ body: (UnsafeMutablePointer<String>) -> Int32) async throws -> Int32\n"
    "\n"
    "func open(_ v: Any) -> any AsyncSequence { v as! any AsyncSequence }\n"
    "func collect<S: AsyncSequence>(_ s: S) async throws -> [Any] { var r = [Any](); for try await x in s { r.append(x) }; return r }\n"
    "struct Un<V>: @unchecked Sendable { let v: V }\n"
    "@MainActor func collectOnMain(_ s: Un<any AsyncSequence>) async throws -> Un<[Any]> { Un(v: try await collectOnMain(s.v)) }\n"
    "@MainActor func collectOnMain<S: AsyncSequence>(_ s: S) async throws -> [Any] {\n"
    "    var r = [Any](); for try await x in s { expect(onMainThread()); r.append(x) }; return r\n"
    "}\n"
    "func old<S: AsyncSequence>(_ s: S) async throws -> [Any] {\n"
    "    var r = [Any](), i = s.makeAsyncIterator(); while let x = try await i.next() { r.append(x) }; return r\n"
    "}\n"
    "func ours<S: AsyncSequence>(_ s: S, _ untyped: Bool) async throws -> [Any] {\n"
    "    var r = [Any]()\n"
    "    let p = UnsafeMutablePointer<S>.allocate(capacity: 1), f = UnsafeMutablePointer<S.Failure>.allocate(capacity: 1)\n"
    "    defer { p.deallocate(); f.deallocate() }\n"
    "    p.initialize(to: s)\n"
    "    let e = MainActor.sharedUnownedExecutor\n"
    "    if untyped { _ = try await eachUntyped(p, { r.append($0.move()); return 0 }, f, nil, e) }\n"
    "    else { _ = try await eachBoxed(p, { r.append($0.move()); return 0 }, f, nil, e) }\n"
    "    return r\n"
    "}\n"
    "func every(_ how: Int, _ s: any AsyncSequence) async throws -> [Any] {\n"
    "    switch how {\n"
    "    case 0: try await collect(s)\n"
    "    case 1: try await collectOnMain(Un(v: s)).v\n"
    "    case 2: try await old(s)\n"
    "    case 3: try await ours(s, false)\n"
    "    default: try await ours(s, true)\n"
    "    }\n"
    "}\n"
    "func types<S: AsyncSequence>(_ s: S) -> (Any.Type, Any.Type, Any.Type) { (S.Element.self, S.Failure.self, S.AsyncIterator.self) }\n"
    "func typed<S: AsyncSequence>(_ s: S) async -> Int where S.Failure == Oops, S.Element == Int {\n"
    "    var n = 0\n"
    "    do { for try await x in s { n += x }; return n } catch { return -error.id }\n"
    "}\n"
    "func test() async throws {\n"
    "    var t = types(open(Count(n: 1, fails: false)))\n"
    "    expect(t.0 == String.self && t.1 == (any Error).self && t.2 == CountIterator.self)\n"
    "    t = types(open(Typed(n: 1, fails: false)))\n"
    "    expect(t.0 == Int.self && t.1 == Oops.self && t.2 == TypedIterator.self)\n"
    "    t = types(open(Items(items: [1.5])))\n"
    "    expect(t.0 == Double.self && t.1 == Never.self && t.2 == ItemsIterator<Double>.self)\n"
    "    for i in 0..<60 { for how in 0..<5 {\n"
    "        let n = i % 6\n"
    "        let a = try await every(how, open(Count(n: n, fails: false)))\n"
    "        expect(a as! [String] == (0..<n).map { text($0 + 1) }, how)\n"
    "        do { _ = try await every(how, open(Count(n: n, fails: true))); expect(false) }\n"
    "        catch let e as Oops { expect(e.id == n + 1 && e.token.id == n + 1, how) }\n"
    "        let b = try await every(how, open(Typed(n: n, fails: false)))\n"
    "        expect(b as! [Int] == (0..<n).map { $0 + 1 }, how)\n"
    "        do { _ = try await every(how, open(Typed(n: n, fails: true))); expect(false) }\n"
    "        catch let e as Oops { expect(e.id == n + 1 && e.token.id == n + 1, how) }\n"
    "        let c = try await every(how, open(Items(items: (0..<n).map { Big($0) })))\n"
    "        expect(c as! [Big] == (0..<n).map { Big($0) }, how)\n"
    "        let d = try await every(how, open(Items(items: (0..<n).map { $0 % 2 == 0 ? nil : text($0) })))\n"
    "        expect(d as! [String?] == (0..<n).map { $0 % 2 == 0 ? nil : text($0) }, how)\n"
    "    } }\n"
    "    expect(lock.withLock { onMain } > 0)\n"
    "    let s = Typed(n: 4, fails: false) as Any as! any AsyncSequence<Int, Oops>\n"
    "    let sum = await typed(s)\n"
    "    for n in 0..<20 {\n"
    "        let p = UnsafeMutablePointer<Typed>.allocate(capacity: 1), o = UnsafeMutablePointer<Oops>.allocate(capacity: 1)\n"
    "        p.initialize(to: Typed(n: n, fails: n % 2 == 1))\n"
    "        let r = await typedLoop(p, o)\n"
    "        if n % 2 == 1 { let e = o.move(); expect(r == -1 && e.id == n + 1 && e.token.id == n + 1) }\n"
    "        else { expect(r == n * (n + 1) / 2) }\n"
    "        p.deallocate(); o.deallocate()\n"
    "    }\n"
    "    let f = Typed(n: 4, fails: true) as Any as! any AsyncSequence<Int, Oops>\n"
    "    let id = await typed(f)\n"
    "    expect(sum == 10 && id == -5)\n"
    "    for mode in Int32(0)..<5 {\n"
    "        var n = 0\n"
    "        let p = UnsafeMutablePointer<Count>.allocate(capacity: 1)\n"
    "        p.initialize(to: Count(n: 5, fails: mode == 0))\n"
    "        do {\n"
    "            let r = try await countLoop(p) { e in\n"
    "                n += 1\n"
    "                if mode == 4 && n % 2 == 0 { return 4 }\n"
    "                expect(e.move() == text(n)); return n == 3 && mode < 4 ? mode : 0 }\n"
    "            expect(mode == 4 ? n == 5 && r == 0 : n == 3 && r == (mode == 2 ? 2 : 0) && mode != 3)\n"
    "        } catch let e as Oops { expect(mode == 0 ? e.id == 6 : mode == 3 && e.id == 1000) }\n"
    "        p.deallocate()\n"
    "    }\n"
    "}\n";

static void expand(FILE *out, bool throwing) {
    const char *stream = throwing ? "AsyncThrowingStream<T, any Error>" : "AsyncStream<T>";
    const char *key = throwing ? "t" : "n";
    fprintf(out, "@_silgen_name(\"yield_void_%s\") func yieldVoid(_ c: UnsafePointer<%s.Continuation>)\n", key,
            throwing ? "AsyncThrowingStream<Void, any Error>" : "AsyncStream<Void>");
    for (const char *line = client_stream; *line;) {
        const char *end = strchr(line, '\n') + 1;
        bool use = *line == '!' ? throwing : *line == '?' ? !throwing : true;
        if (*line == '!' || *line == '?') ++line;
        for (; line < end; ++line) {
            if (!use) continue;
            if (*line == '$' && line[1] == 'S') { fputs(stream, out); ++line; }
            else if (*line == '$' && line[1] == 'K') { fputs(key, out); ++line; }
            else if (*line == '$' && line[1] == 'A') { fputs(throwing ? "try await" : "await", out); ++line; }
            else fputc(*line, out);
        }
    }
}

static void write_loops(FILE *out) { fputs(client_each, out); fputs(client_loops, out); }
static void write_streams(FILE *out) { expand(out, false); }
static void write_throwing_streams(FILE *out) { expand(out, true); }
static void write_conform(FILE *out) { fputs(client_each, out); fputs(client_conform, out); }

typedef struct {
    const char *name;
    void (*emit)(AfModule *);
    void (*client)(FILE *);
} Part;

static const Part parts[] = {
    { "loops", emit_loops, write_loops },
    { "streams", emit_streams, write_streams },
    { "throwing-streams", emit_throwing_streams, write_throwing_streams },
    { "conform", emit_conform, write_conform },
};
enum { NPARTS = sizeof(parts) / sizeof(parts[0]), JOBS = 4 };

/* ---- Refusals ---- */

static void refused(const char *reason, void (*emit)(AfModule *)) {
    CgModule *mod = malloc(sizeof(*mod));
    CHECK(mod);
    cg_mod_init(mod, "Native");
    AfModule m;
    af_module_init(&m, mod);
    emit(&m);
    CHECK(me_error(&mod->me) && strstr(me_error(&mod->me), reason));
    af_module_free(&m);
    cg_mod_free(mod);
    free(mod);
}
static void bad_loop(AfModule *m, AfForAwait loop) {
    AfFunc *f = fn(m, "_f", false, 0);
    loop.type = loop.witness = SYM("_t");
    if (!loop.sequence.base) loop.sequence = af_slot(f, 8, 8);
    if (loop.failure) loop.thrown = af_block(f);
    if (loop.failure == AF_FAIL_TYPED) loop.typed_error = af_slot(f, 8, 8);
    af_for_await_begin(f, &loop);
    af_for_await_end(f, &loop);
    af_end(f);
}
static void bad_typed(AfModule *m) { bad_loop(m, (AfForAwait){ .failure = AF_FAIL_TYPED, .untyped_next = true }); }
static void bad_operand(AfModule *m) { bad_loop(m, (AfForAwait){ .sequence = at(31, 0) }); }
static void bad_element(AfModule *m) {
    CgAbiType resilient = cg_abi_type_resilient();
    bad_loop(m, (AfForAwait){ .element = { &resilient, SYM("_t") } });
}
static void bad_end(AfModule *m) {
    AfFunc *f = fn(m, "_f", false, 0);
    AfForAwait loop = { .failure = AF_FAIL_NEVER };
    af_for_await_end(f, &loop);
    af_end(f);
}
static void bad_finish(AfModule *m) {
    AfMem error = at(31, 0);
    af_stream_finish(&m->mod->me, m->text, (AfStreamType){ .element = SYM("_t") }, at(31, 8), &error);
}
static void bad_base(AfModule *m) {
    af_stream_yield(&m->mod->me, m->text, (AfStreamType){ .element = SYM("_t") }, at(9, 0), NULL, NULL);
}
static void bad_conformance(AfModule *m) {
    af_iterator_conformance(m, &(AfIteratorConformance){ .symbol = "_c", .type = "_t", .element = "_e", .failure = "_f",
        .failure_witness = SYM("_w"), .next = "_n" });
}

/* ---- Running ---- */

static void write_object(const Part *part, bool poison, const char *path) {
    CgModule *mod = malloc(sizeof(*mod));
    CHECK(mod);
    cg_mod_init(mod, "Native");
    AfModule m;
    af_module_init(&m, mod);
    m.poison = poison;
    part->emit(&m);
    af_module_finish(&m);
    if (!me_ok(&mod->me)) fprintf(stderr, "%s: %s\n", part->name, me_error(&mod->me));
    CHECK(me_ok(&mod->me) && cg_mod_write_obj(mod, path, CG_PLAT_MACOS));
    af_module_free(&m);
    cg_mod_free(mod);
    free(mod);
}

static void shell(const char *command) {
    if (system(command) == 0) return;
    fprintf(stderr, "failed: %s\n", command);
    if (system("grep -A3 -E 'error:|^failed|Fatal|leak' log | cut -c1-240 | head -60 1>&2")) {}
    exit(1);
}

static void run_part(const Part *part, bool emit_only) {
    char dir[64], command[512];
    snprintf(dir, sizeof(dir), "async_seq.%s.XXXXXX", part->name);
    CHECK(mkdtemp(dir) && !chdir(dir));
    write_object(part, false, "plain.o");
    write_object(part, true, "poison.o");
    FILE *out = fopen("Client.swift", "w");
    CHECK(out && fputs(prelude, out) >= 0);
    part->client(out);
    CHECK(!fclose(out));
    if (emit_only) { printf("%s: %s\n", part->name, dir); return; }
    static const char *const levels[] = { "-Onone", "-O" }, *const objects[] = { "plain", "poison" };
    for (int i = 0; i < 2; ++i) {
        snprintf(command, sizeof(command), "swiftc -swift-version 6 -parse-as-library -module-name Client %s "
                 "-c Client.swift -o client%d.o > log 2>&1", levels[i], i);
        shell(command);
        for (int j = 0; j < 2; ++j) {
            snprintf(command, sizeof(command), "swiftc client%d.o %s.o -o run > log 2>&1", i, objects[j]);
            shell(command);
            shell("perl -e 'alarm 20; exec @ARGV' ./run > log 2>&1");
            shell("perl -e 'alarm 60; exec @ARGV' leaks -quiet -atExit -- ./run > log 2>&1 && "
                  "grep -q 'client passed' log && grep -q ' 0 leaks for 0 total leaked bytes' log");
        }
        printf("%s %s: passed, plain and poisoned, 0 leaks\n", part->name, levels[i]);
    }
    CHECK(!chdir(".."));
    snprintf(command, sizeof(command), "rm -rf %s", dir);
    shell(command);
}

int main(int argc, char **argv) {
    init_types();
    bool emit_only = false, wanted[NPARTS] = { false }, any = false;
    for (int i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "--emit-only")) { emit_only = true; continue; }
        int k = 0;
        while (k < NPARTS && strcmp(parts[k].name, argv[i])) ++k;
        if (k == NPARTS) { fprintf(stderr, "unknown part %s\n", argv[i]); return 2; }
        wanted[k] = any = true;
    }
    refused("cannot throw a typed error", bad_typed);
    refused("not a context slot", bad_operand);
    refused("no layout that fits", bad_element);
    refused("loop is not open", bad_end);
    refused("cannot finish with an error", bad_finish);
    refused("volatile base", bad_base);
    refused("missing symbol", bad_conformance);
    puts("refusals: 7 passed");
    int running = 0, failed = 0;
    for (int i = 0; i <= NPARTS; ++i) {
        int status;
        while (running && (running == JOBS || i == NPARTS)) {
            CHECK(wait(&status) > 0);
            running--;
            failed += status != 0;
        }
        if (i == NPARTS || (any && !wanted[i])) continue;
        fflush(NULL);
        pid_t pid = fork();
        CHECK(pid >= 0);
        if (!pid) { run_part(&parts[i], emit_only); fflush(NULL); _exit(0); }
        running++;
    }
    puts(failed ? "async sequence tests FAILED" : "async sequence tests passed");
    return failed != 0;
}
