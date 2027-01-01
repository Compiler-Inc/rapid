#include "../P27/ir_fixture.h"

/* Root's allocating initializer precedes the three virtual methods. The
 * implementation and metadata are supplied by the linked Swift file. */
enum { INIT, CHANGE, ADJUST, GATHER, SLOT_COUNT };
static const RtMethod methods[SLOT_COUNT] = {
    [INIT] = {.kind = RT_M_INIT, .symbol = "_$s10ClassEntry4RootCACycfC",
              .descriptor = "_$s10ClassEntry4RootCACycfCTq"},
    [CHANGE] = {.kind = RT_M_METHOD, .instance = true, .symbol = "_$s10ClassEntry4RootC6changeys6UInt64VAFF",
                .descriptor = "_$s10ClassEntry4RootC6changeys6UInt64VAFFTq"},
    [ADJUST] = {.kind = RT_M_METHOD, .symbol = "_$s10ClassEntry4RootC6adjustys6UInt64VAFFZ",
                .descriptor = "_$s10ClassEntry4RootC6adjustys6UInt64VAFFZTq"},
    [GATHER] = {.kind = RT_M_METHOD, .instance = true,
                .symbol = "_$s10ClassEntry4RootC6gatheryAA7PayloadVs6UInt64V_A9HtF",
                .descriptor = "_$s10ClassEntry4RootC6gatheryAA7PayloadVs6UInt64V_A9HtFTq"}
};
static const RtDecl module = {.kind = RT_DECL_MODULE, .name = "ClassEntry", .access = RT_ACCESS_PUBLIC};
static const RtDecl root = {.kind = RT_DECL_CLASS, .origin = RT_ORIGIN_MODULE, .access = RT_ACCESS_OPEN,
                            .name = "Root", .parent = &module, .methods = methods, .nmethods = SLOT_COUNT};
static const Dcl *cls;
static DclSlot slots[SLOT_COUNT];
static const IrSig *signatures[SLOT_COUNT];

const Dcl *dcl_nominal(OneCx *cx, const Dcl *d) {
    (void)cx;
    return d && d->parent == cls ? cls : NULL;
}

bool dcl_vtable(OneCx *cx, const Dcl *d, const DclSlot **out, uint32_t *count) {
    (void)cx;
    if (d != cls) return false;
    *out = slots;
    *count = SLOT_COUNT;
    return true;
}

DclReach dcl_reach(OneCx *cx, const Dcl *d) {
    return d == cls || dcl_nominal(cx, d) ? DCL_SIBLING : DCL_REACH_UNKNOWN;
}

const Dcl *ty_decl(const Ty *t) {
    return ty_is(t, TY_NOMINAL) ? t->as.nominal.decl : NULL;
}

const RtDecl *sym_rt_decl(OneCx *cx, const Dcl *d) {
    (void)cx;
    return d == cls ? &root : d == cls->parent ? &module : NULL;
}

const char *sym_method_descriptor(OneCx *cx, const Dcl *d, bool allocating) {
    (void)cx;
    for (unsigned j = 0; j < SLOT_COUNT; ++j)
        if (d == slots[j].func && allocating == slots[j].allocating) return methods[j].descriptor + 1;
    return NULL;
}

const IrSig *tl_sig_of(OneCx *cx, TlFuncRef ref) {
    (void)cx;
    if (ref.entry != TL_ENTRY_SELF && ref.entry != TL_ENTRY_DISPATCH) return NULL;
    for (unsigned j = CHANGE; j < SLOT_COUNT; ++j)
        if (ref.decl == slots[j].func) return signatures[j];
    return NULL;
}

/* The table lookup must preserve the caller's result buffer, both
 * stacked words, all eight argument registers and the receiver. */
static const IrSig *gather_signature(OneCx *cx, const Ty *word, const Ty *object) {
    const Ty *fields[] = {word, word, word, word, word};
    const uint32_t offsets[] = {0, 8, 16, 24, 32};
    Dcl *payload = fx_decl(cx, DCL_STRUCT, "Payload", 0, NULL);
    payload->parent = cls->parent;
    payload->access = DCL_PUBLIC;
    const Ty *result = fx_record(cx, payload, NULL, 0, fields, offsets, 5, 40, 8);
    IrSlotTy params[11];
    for (unsigned i = 0; i < 10; ++i) params[i] = (IrSlotTy){.ty = word, .conv = IR_IN_TRIVIAL};
    params[10] = (IrSlotTy){.ty = object, .conv = IR_IN_GUARANTEED};
    const IrSig *sig = fx_sig(cx, &(IrSig){.rep = IR_REP_METHOD, .params = params, .param_count = 11,
        .results = &(IrSlotTy){.ty = result, .conv = IR_OUT_TRIVIAL}, .result_count = 1});
    const AbiCall *abi = abi_call(cx, sig);
    CHECK(abi && abi->results.indirect && abi->results.size == 40);
    CHECK(abi->arg_count == 12 && abi->stack_size == 16);
    const AbiArg *a = abi->args;
    CHECK(a[0].kind == ABI_ARG_RESULT_ADDRESS && a[0].spots->where == ABI_X && a[0].spots->reg == 8);
    for (unsigned i = 0; i < 8; ++i)
        CHECK(a[i + 1].spots->where == ABI_X && a[i + 1].spots->reg == i);
    CHECK(a[9].spots->where == ABI_STACK && a[9].spots->offset == 0);
    CHECK(a[10].spots->where == ABI_STACK && a[10].spots->offset == 8);
    CHECK(a[11].spots->where == ABI_X && a[11].spots->reg == 20);
    return sig;
}

static void declarations(OneCx *cx) {
    Dcl *type = fx_decl(cx, DCL_CLASS, root.name, 0, NULL);
    type->parent = fx_decl(cx, DCL_MODULE, module.name, 0, NULL);
    type->access = DCL_OPEN;
    cls = type;
    const Ty *word = ty_builtin(cx, "Int64");
    const Ty *object = ty_nominal(cx, cls, NULL, 0);
    const char *names[] = {"init", "change", "adjust", "gather"};
    for (unsigned j = 0; j < SLOT_COUNT; ++j) {
        Dcl *d = fx_decl(cx, j == INIT ? DCL_INIT : DCL_FUNC, names[j], j == ADJUST ? DCL_F_STATIC : 0, NULL);
        d->parent = cls;
        d->access = j == INIT ? DCL_PUBLIC : DCL_OPEN;
        slots[j] = (DclSlot){.func = d, .base = d, .owner = cls, .new_slot = true, .allocating = j == INIT};
        if (j == INIT) continue;
        if (j == GATHER) {
            signatures[j] = gather_signature(cx, word, object);
            continue;
        }
        IrSlotTy self = j == CHANGE ? (IrSlotTy){.ty = object, .conv = IR_IN_GUARANTEED}
                                    : (IrSlotTy){.ty = fx_meta(cx, object, TY_META_THICK), .conv = IR_IN_TRIVIAL};
        IrSlotTy params[] = {{.ty = word, .conv = IR_IN_TRIVIAL}, self};
        signatures[j] = fx_sig(cx, &(IrSig){.rep = IR_REP_METHOD, .params = params, .param_count = 2,
            .results = &(IrSlotTy){.ty = word, .conv = IR_OUT_TRIVIAL}, .result_count = 1});
        const AbiCall *abi = abi_call(cx, signatures[j]);
        CHECK(abi && abi->arg_count == 2);
        CHECK(abi->args[0].spots->where == ABI_X && abi->args[0].spots->reg == 0);
        CHECK(abi->args[1].spots->where == ABI_X && abi->args[1].spots->reg == 20);
    }
}

static bool emit_entry(EmModule *em, unsigned j, const char *name) {
    const RtDecl *owner = NULL;
    uint32_t offset = 0;
    CHECK(rt_vtable_entry(em->rt, &root, j, &owner, &offset) && owner == &root);
    const RtClassMembers *layout = rt_class_members(em->rt, owner);
    CHECK(layout && layout->fixed && offset == layout->vtable + 8u * j);
    RqItem item = {.key = {.kind = RQ_DISPATCH_THUNK, .decl = slots[j].func},
                   .symbol = name, .link = {.defined_here = true, .linkage = IR_PUBLIC},
                   .state = RQ_RUNNING, .loc = one_no_loc()};
    uint32_t before = em->ranges.count;
    if (!em_write_dispatch_thunk(em, &item)) return false;
    arena_reset(em->cx->scratch);
    CHECK(em->ranges.count == before + 1);
    const EmRange *code = &em->ranges.items[before];
    CHECK(code->kind == EM_RANGE_CODE && code->end >= code->start + 4u);
    CHECK(code->symbol[0] == '_' && !strcmp(code->symbol + 1, name));
    uint32_t last;
    memcpy(&last, em->me->secs[code->section].data + code->end - 4, 4);
    CHECK((last & 0xfffffc1fu) == 0xd61f0000u); /* br Xn */
    return true;
}

int main(int argc, char **argv) {
    if (argc != 3 || strcmp(argv[1], "--native-only")) return 2;
    OneCx *cx = one_test_cx(module.name);
    CgModule *cg = calloc(1, sizeof(*cg));
    CHECK(cx && cg);
    cg_mod_init(cg, module.name);
    declarations(cx);
    IrModule m = {.cx = cx};
    EmModule *em = em_module_new(cx, &m, cg);
    bool ok = em && em->rt && emit_entry(em, CHANGE, "entry_change") &&
              emit_entry(em, ADJUST, "entry_adjust") && emit_entry(em, GATHER, "entry_gather") &&
              em_finish(em) &&
              cg_mod_write_obj(cg, argv[2], CG_PLAT_MACOS);
    for (uint32_t j = 0; j < cx->refusals.count; ++j)
        fprintf(stderr, "%s %s\n", cx->refusals.items[j].place, cx->refusals.items[j].text);
    cg_mod_free(cg);
    free(cg);
    one_test_cx_free(cx);
    return ok ? 0 : 1;
}
