#include "check.h"
#include "abi_internal.h"

static IrSlotTy input(const Ty *ty) {
    return (IrSlotTy){.ty = ty, .conv = IR_IN_TRIVIAL};
}

static void location(AbiSpot spot, AbiWhere where, uint32_t position) {
    CHECK(spot.where == where);
    CHECK((where == ABI_STACK || where == ABI_CONTEXT ? spot.offset : spot.reg) == position);
}

static void argument(const AbiCall *call, uint32_t index, AbiArgKind kind, uint32_t ir_index,
                     AbiWhere where, uint32_t position) {
    if (!CHECK(call && index < call->arg_count)) return;
    const AbiArg *a = &call->args[index];
    CHECK(a->kind == kind && a->ir_index == ir_index);
    if (CHECK(a->count == 1 && a->spots)) location(a->spots[0], where, position);
}

/* Both banks fill independently. Five IR results fit in three pieces as
 * the first three integers occupy a single four-byte return lane. */
static void mixed(IrModule *m) {
    OneCx *cx = m->cx;
    IrSlotTy p[22];
    for (unsigned i = 0; i < 8; ++i) {
        p[i] = input(ty_builtin(cx, "Int64"));
        p[i + 8] = input(ty_builtin(cx, "FPIEEE64"));
    }
    p[16] = p[17] = input(ty_builtin(cx, "Int8"));
    p[18] = input(ty_builtin(cx, "Int16"));
    p[19] = input(ty_builtin(cx, "FPIEEE32"));
    p[20] = input(ty_builtin(cx, "Int128"));
    p[21] = input(ty_builtin(cx, "Int1"));
    const unsigned sources[] = {16, 17, 18, 19, 0};
    IrSlotTy r[5];
    for (unsigned i = 0; i < 5; ++i) r[i] = (IrSlotTy){.ty = p[sources[i]].ty, .conv = IR_OUT_TRIVIAL};
    const IrSig *sig = ir_sig(cx, &(IrSig){.rep = IR_REP_THIN, .params = p, .param_count = 22,
                                          .results = r, .result_count = 5});
    IrFunc *f = ir_func(m, "mixed", IR_PUBLIC, sig, NULL);
    if (!CHECK(f)) return;
    IrB b = ir_builder(f);
    f->stage = IR_CANONICAL;
    if (!CHECK(b.block && b.block->params.count == 22)) return;
    IrValue *returned[5];
    for (unsigned i = 0; i < 5; ++i) returned[i] = b.block->params.items[sources[i]];
    irb_return_all(&b, returned, 5);

    const AbiCall *call = abi_call(cx, f->sig);
    if (!CHECK(call && call->arg_count == 22 && call->stack_size == 48)) return;
    CHECK(!call->is_c && !call->may_throw && !call->resume);
    for (unsigned i = 0; i < 8; ++i) {
        argument(call, i, ABI_ARG_VALUE, i, ABI_X, i);
        argument(call, 8 + i, ABI_ARG_VALUE, 8 + i, ABI_D, i);
    }
    const unsigned offsets[] = {0, 1, 2, 4, 16, 32};
    for (unsigned i = 0; i < 6; ++i)
        argument(call, 16 + i, ABI_ARG_VALUE, 16 + i, ABI_STACK, offsets[i]);
    CHECK(call->args[20].pieces[0].cls == ABI_PAIR && call->args[21].pieces[0].bits == 1);
    const AbiResults *out = &call->results;
    if (!CHECK(out->count == 5 && out->piece_count == 3 && !out->indirect && out->spots)) return;
    CHECK(out->size == 16 && out->align == 8);
    CHECK(out->pieces[0].size == 4 && out->pieces[0].width == 4);
    const unsigned result_offsets[] = {0, 1, 2, 4, 8};
    for (unsigned i = 0; i < 5; ++i) CHECK(out->slots[i].offset == result_offsets[i]);
    for (unsigned i = 0; i < 3; ++i) CHECK(out->slots[i].first == 0 && out->slots[i].count == 1);
    location(out->spots[0], ABI_X, 0);
    location(out->spots[1], ABI_D, 0);
    location(out->spots[2], ABI_X, 1);
}

/* The metadata word spills after eight visible parameters. Substituting
 * Int64 keeps the abstract calling convention of the generic definition. */
static void generic(OneCx *cx) {
    const Ty *word = ty_builtin(cx, "Int64"), *t = ty_param(cx, 0, 0, false);
    const Substs *subs = ty_substs_plain(cx, &word, 1);
    if (!CHECK(subs && subs->sig)) return;
    IrSlotTy p[8];
    for (unsigned i = 0; i < 7; ++i) p[i] = input(word);
    p[7] = (IrSlotTy){.ty = t, .conv = IR_INDIRECT_IN_GUARANTEED};
    IrSlotTy out = {.ty = t, .conv = IR_INDIRECT_OUT};
    const IrSig *sig = ir_sig(cx, &(IrSig){.rep = IR_REP_THIN, .generics = subs->sig, .params = p,
                                          .param_count = 8, .results = &out, .result_count = 1});
    const AbiCall *call = abi_call_with(cx, sig, subs, NULL);
    if (!CHECK(call && call->arg_count == 10 && call->generic_count == 1)) return;
    CHECK(call == abi_call_with(cx, sig, subs, NULL));
    CHECK(call->sig == sig && call->applied == ir_sig_subst(cx, sig, subs, NULL));
    CHECK(call->applied->params[7].ty == word && call->applied->results[0].ty == word);
    CHECK(call->results.count == 0 && call->stack_size == 16);
    argument(call, 0, ABI_ARG_ADDRESS, 0, ABI_X, 8);
    argument(call, 1, ABI_ARG_VALUE, 1, ABI_X, 0);
    argument(call, 8, ABI_ARG_ADDRESS, 8, ABI_X, 7);
    argument(call, 9, ABI_ARG_METADATA, UINT32_MAX, ABI_STACK, 0);
    CHECK(call->generics[0].arg == 9 && call->generics[0].type == t && call->args[9].type == word);
}

/* A requirement with Self.Input == Box<V> specialized to Container<T> where
 * Input is T. The caller still passes V and its table before both Self words. */
static void witness_method(OneCx *cx) {
    const char *why = NULL;
    const char *source = "protocol P {}\nstruct Box<V: P> {}\nstruct Container<T>: P {}\n";
    SourceFile *file = one_parse_decls(cx, sv_from_cstr(source), &why);
    DclList top;
    if (!CHECK(file && dcl_add_source(cx, file, 0) && dcl_top_level(cx, 0, &top) && top.count == 3)) return;
    const Dcl *proto = top.items[0];
    const Ty *t = ty_param(cx, 0, 0, false), *v = ty_param(cx, 1, 0, false);
    const Ty *box = ty_nominal(cx, top.items[1], &v, 1);
    const Ty *self = ty_nominal(cx, top.items[2], &box, 1);
    GenReq reqs[] = {{.kind = GEN_SAME_TYPE, .subject = t, .type = box}, {.kind = GEN_CONFORMS, .subject = v, .proto = proto}};
    const GenSig *g = ty_sig(cx, (uint32_t[]){1, 1}, 2, (GenParam[2]){{0}}, reqs, 2);
    if (!CHECK(g)) return;
    IrSlotTy slot = {.ty = self, .conv = IR_INDIRECT_IN_GUARANTEED};
    const IrSig *sig = ir_sig(cx, &(IrSig){.rep = IR_REP_WITNESS, .witness_proto = proto, .generics = g,
                                          .params = &slot, .param_count = 1});
    const AbiCall *call = abi_call(cx, sig);
    if (!CHECK(call && call->arg_count == 5 && call->generic_count == 2)) return;
    argument(call, 1, ABI_ARG_METADATA, UINT32_MAX, ABI_X, 0);
    argument(call, 2, ABI_ARG_WITNESS, UINT32_MAX, ABI_X, 1);
    argument(call, 3, ABI_ARG_SELF_METADATA, UINT32_MAX, ABI_X, 2);
    argument(call, 4, ABI_ARG_SELF_WITNESS, UINT32_MAX, ABI_X, 3);
    CHECK(call->generics[0].type == v && call->generics[0].arg == 1 && !call->generics[0].step_count);
    CHECK(call->generics[1].proto == proto && call->generics[1].arg == 2 && !call->generics[1].step_count);
}

static void captures(OneCx *cx) {
    const Ty *word = ty_builtin(cx, "Int64");
    IrSlotTy p[] = {input(word), input(ty_builtin(cx, "Int8")), {.ty = word, .conv = IR_INDIRECT_ALIASABLE}};
    const IrSig *callee = ir_sig(cx, &(IrSig){.rep = IR_REP_THIN, .params = p, .param_count = 3});
    const IrSig *closure = ir_sig(cx, &(IrSig){.rep = IR_REP_THICK, .params = p, .param_count = 1,
                                              .noescape = true});
    const AbiBox *box = abi_context(cx, &(AbiContext){.callee = callee, .closure = closure,
                                                       .capture_count = 2, .on_stack = true});
    if (!CHECK(box && box->fixed && box->count == 2)) return;
    CHECK(box->header == 16 && box->size == 32 && box->align == 16);
    CHECK(box->captures[0].kind == ABI_CAPTURE_VALUE && box->captures[0].offset == 16);
    CHECK(box->captures[1].kind == ABI_CAPTURE_ALIAS && box->captures[1].offset == 24);
}

static void effects(OneCx *cx) {
    const Ty *word = ty_builtin(cx, "Int64");
    IrSlotTy p[] = {input(word), {.ty = word, .conv = IR_INDIRECT_INOUT}};
    IrSlotTy out[5];
    for (unsigned i = 0; i < 5; ++i) out[i] = (IrSlotTy){.ty = word, .conv = IR_OUT_TRIVIAL};
    IrSig sig = {.rep = IR_REP_THICK, .params = p, .param_count = 1, .results = out, .result_count = 5};
    const AbiCall *sync = abi_call(cx, ir_sig(cx, &sig));
    if (!CHECK(sync && sync->results.indirect && sync->results.size == 40)) return;
    argument(sync, 0, ABI_ARG_RESULT_ADDRESS, UINT32_MAX, ABI_X, 8);
    argument(sync, 1, ABI_ARG_VALUE, 0, ABI_X, 0);
    argument(sync, 2, ABI_ARG_CONTEXT, UINT32_MAX, ABI_X, 20);

    sig.async = true;
    sig.error = &(IrSlotTy){.ty = word, .conv = IR_INDIRECT_OUT};
    const AbiCall *async = abi_call(cx, ir_sig(cx, &sig));
    if (!CHECK(async && async->resume && async->is_async && async->swift_tail)) return;
    CHECK(async->may_throw && async->status == ABI_STATUS_NONZERO && async->error.indirect);
    location(async->status_spot, ABI_X, 20);
    location(async->resume->continuation, ABI_CONTEXT, 8);
    argument(async, 0, ABI_ARG_RESULT_ADDRESS, UINT32_MAX, ABI_X, 0);
    argument(async, 1, ABI_ARG_ASYNC_CONTEXT, UINT32_MAX, ABI_X, 22);
    argument(async, 2, ABI_ARG_VALUE, 1, ABI_X, 1);
    argument(async, 3, ABI_ARG_CONTEXT, UINT32_MAX, ABI_X, 20);
    argument(async, 4, ABI_ARG_ERROR_ADDRESS, 0, ABI_X, 2);

    sig = (IrSig){.rep = IR_REP_METHOD, .coro = IR_CORO_YIELD_ONCE, .params = p, .param_count = 2,
                  .yields = &p[1], .yield_count = 1};
    const AbiCall *coro = abi_call(cx, ir_sig(cx, &sig));
    if (!CHECK(coro && coro->resume && coro->resume->yields.piece_count == 1)) return;
    argument(coro, 0, ABI_ARG_CORO_BUFFER, UINT32_MAX, ABI_X, 0);
    argument(coro, 1, ABI_ARG_VALUE, 0, ABI_X, 1);
    argument(coro, 2, ABI_ARG_ADDRESS, 1, ABI_X, 20);
    location(coro->resume->continuation, ABI_X, 0);
    location(coro->resume->yields.spots[0], ABI_X, 1);
}

static void foreign(IrModule *m) {
    OneCx *cx = m->cx;
    IrSlotTy p[] = {input(ty_builtin(cx, "Int16")), input(ty_builtin(cx, "Int8")),
                    input(ty_builtin(cx, "FPIEEE64")), input(ty_builtin(cx, "Int32")),
                    input(ty_builtin(cx, "FPIEEE64")), input(ty_builtin(cx, "Int32")),
                    input(ty_builtin(cx, "Int128"))};
    IrSlotTy result = {.ty = p[1].ty, .conv = IR_OUT_TRIVIAL};
    AbiForeignSlot slots[7] = {{.kind = ABI_F_SIGNED}, {.kind = ABI_F_UNSIGNED}};
    AbiForeign info = {.params = slots, .result = {.kind = ABI_F_SIGNED}};
    IrSig sig = {.rep = IR_REP_C, .params = p, .param_count = 7,
                 .results = &result, .result_count = 1, .foreign = &info};
    const IrSig *fixed = ir_sig(cx, &sig);
    info.variadic = true;
    info.fixed_args = 3;
    const IrSig *expanded = ir_sig(cx, &sig);
    sig.param_count = 3;
    const IrSig *decl = ir_sig(cx, &sig);
    IrFunc *callee = ir_func(m, "variadic", IR_EXTERNAL, decl, NULL);
    IrFunc *relay = ir_func(m, "relay", IR_PUBLIC, fixed, NULL);
    if (!CHECK(callee && relay)) return;
    IrB b = ir_builder(relay);
    relay->stage = IR_CANONICAL;
    if (!CHECK(b.block && b.block->params.count == 7)) return;
    IrValue *args[8] = {irb_func_ref(&b, callee)};
    for (unsigned i = 0; i < 7; ++i) args[i + 1] = b.block->params.items[i];
    IrInst *apply = irb_inst(&b, IR_APPLY_OP, args, 8, &(IrAttrs){.sig = expanded}, NULL, 0);
    if (!CHECK(apply && apply->result_count == 1)) return;
    irb_return(&b, apply->results[0]);

    const AbiCall *ordinary = abi_call(cx, relay->sig);
    const AbiCall *varargs = abi_call(cx, apply->at.sig);
    if (!CHECK(ordinary && ordinary->is_c && !ordinary->stack_size && ordinary->arg_count == 7)) return;
    if (!CHECK(varargs && varargs->is_c && varargs->stack_size == 48 && varargs->arg_count == 7)) return;
    CHECK(varargs == abi_foreign_call(cx, expanded, true, 3));
    CHECK(!abi_foreign_call(cx, expanded, true, 4));
    CHECK(varargs->args[0].pieces[0].sign_extend && varargs->args[1].pieces[0].zero_extend);
    CHECK(varargs->results.piece_count == 1 && varargs->results.pieces[0].sign_extend);
    argument(ordinary, 4, ABI_ARG_VALUE, 4, ABI_D, 1);
    argument(ordinary, 6, ABI_ARG_VALUE, 6, ABI_X, 4);
    argument(varargs, 2, ABI_ARG_VALUE, 2, ABI_D, 0);
    const unsigned offsets[] = {0, 8, 16, 32};
    for (unsigned i = 0; i < 4; ++i) argument(varargs, 3 + i, ABI_ARG_VALUE, 3 + i, ABI_STACK, offsets[i]);
}

/* With exactly eight pointer parameters, one hidden word forces a spill.
 * A method moves its final IR parameter to the receiver's register. */
static void receivers(OneCx *cx) {
    IrSlotTy p[8];
    for (unsigned i = 0; i < 8; ++i) p[i] = input(ty_builtin(cx, "RawPointer"));
    IrSig sig = {.rep = IR_REP_BLOCK, .params = p, .param_count = 8};
    const AbiCall *block = abi_call(cx, ir_sig(cx, &sig));
    if (!CHECK(block && block->arg_count == 9 && block->stack_size == 16)) return;
    argument(block, 0, ABI_ARG_BLOCK, UINT32_MAX, ABI_X, 0);
    argument(block, 1, ABI_ARG_VALUE, 0, ABI_X, 1);
    argument(block, 8, ABI_ARG_VALUE, 7, ABI_STACK, 0);

    sig.rep = IR_REP_OBJC_METHOD;
    const AbiCall *method = abi_call(cx, ir_sig(cx, &sig));
    if (!CHECK(method && method->arg_count == 9 && method->stack_size == 16)) return;
    argument(method, 0, ABI_ARG_VALUE, 7, ABI_X, 0);
    argument(method, 1, ABI_ARG_SELECTOR, UINT32_MAX, ABI_X, 1);
    argument(method, 2, ABI_ARG_VALUE, 0, ABI_X, 2);
    argument(method, 8, ABI_ARG_VALUE, 6, ABI_STACK, 0);
}

static void missing_layout(OneCx *cx) {
    const Ty *word = ty_builtin(cx, "Int64");
    IrSlotTy p[] = {input(word), {.ty = ty_unknown(cx), .conv = IR_IN_GUARANTEED}};
    IrSlotTy r[] = {{.ty = word, .conv = IR_OUT_TRIVIAL},
                    {.ty = ty_unknown(cx), .conv = IR_OUT_OWNED}};
    IrSig sig = {.rep = IR_REP_METHOD, .params = p, .param_count = 2, .results = r, .result_count = 2};
    const char *why = NULL;
    uint32_t mark = one_mark(cx);
    CHECK(!abi_plan_checked(cx, &sig, NULL, NULL, &why));
    if (CHECK(why)) CHECK_STR(why, "@method result 1 (@owned unknown _, the type is not known)");
    sig.result_count = 1;
    CHECK(!abi_plan_checked(cx, &sig, NULL, NULL, &why));
    if (CHECK(why)) CHECK_STR(why, "@method parameter 1 (@guaranteed unknown _, the type is not known)");
    sig.rep = IR_REP_C;
    CHECK(!abi_plan_checked(cx, &sig, NULL, NULL, &why));
    if (CHECK(why)) CHECK_STR(why, "@c parameter 1 (@guaranteed unknown _, the type is not known)");
    sig.param_count = 1;
    const IrSig *valid = ir_sig(cx, &sig);
    const AbiCall *call = abi_plan_checked(cx, valid, NULL, NULL, &why);
    CHECK(call && !why && abi_call(cx, valid) == call);
    CHECK(one_clean_since(cx, mark));
}

int main(void) {
    OneCx *cx = one_test_cx("Layout");
    IrModule *m = ir_module_new(cx);
    mixed(m);
    generic(cx);
    witness_method(cx);
    captures(cx);
    effects(cx);
    foreign(m);
    receivers(cx);
    missing_layout(cx);
    CHECK(ir_verify(m));
    CHECK(one_clean_since(cx, 0));
    one_test_cx_free(cx);
    return check_done("ABI layout");
}
