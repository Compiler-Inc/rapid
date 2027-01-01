/* A concrete layout must not depend on which caller asks for it first.
 * Compile this test and tl_info.c with -Dsym_rt_type=probe_type -Dsym_rt_sig=probe_sig.
 * Link with the other one_test objects in place of its main and tl_info.o. */
#include "check.h"
#include "sym_rt.h"

/* Only the two translations are stand-ins. The caches and the layouts are real. */
typedef struct {
    const Ty *formal, *opened;
    const GenSig *scope;
    const RtType *element;
    const RtGenericSig *signature;
    unsigned types, signatures;
} Probe;

static Probe probe;

static bool scope_matches(const GenSig *sig, const Ty *const *open, uint32_t count) {
    return CHECK(sig == probe.scope) && CHECK(count == (probe.opened ? 1u : 0u)) &&
           (!count || CHECK(open && open[0] == probe.opened));
}

const RtType *sym_rt_type(OneCx *cx, const Ty *t, const GenSig *sig, const Ty *const *open, uint32_t count) {
    probe.types++;
    if (!CHECK(t == probe.formal) || !scope_matches(sig, open, count)) return NULL;
    RtElem *fields = ONE_NEW_N(cx->module->arena, RtElem, 2);
    fields[0].type = fields[1].type = probe.element;
    RtType *tuple = ONE_NEW(cx->module->arena, RtType);
    *tuple = (RtType){.kind = RT_TY_TUPLE, .elems = fields, .nelems = 2};
    return tuple;
}

const RtGenericSig *sym_rt_sig(OneCx *cx, const GenSig *sig, const Ty *const *open, uint32_t count) {
    (void)cx;
    probe.signatures++;
    return scope_matches(sig, open, count) ? probe.signature : NULL;
}

static const Ty *pair(OneCx *cx, const Ty *t) {
    return ty_tuple(cx, (TyElem[]){{.type = t}, {.type = t}}, 2);
}

static const TlInfo *fixed(OneCx *cx, const Ty *t, const GenSig *sig, uint32_t size) {
    const TlInfo *l = tl_info(cx, t, sig);
    if (CHECK(l && l->is.known && l->fixed)) CHECK(l->size == size && l->stride == size && l->align == 8);
    return l;
}

static void second(OneCx *cx, const Ty *t, const GenSig *sig, uint32_t at) {
    uint32_t offset = UINT32_MAX;
    CHECK(tl_field_offset(cx, t, NULL, 1, sig, &offset) && offset == at);
}

static void concrete(OneCx *cx, const GenSig *ambient, bool generic_first) {
    static const RtType word = {.kind = RT_TY_BUILTIN, .name = "Bi64_"};
    const Ty *t = pair(cx, ty_builtin(cx, "Int64"));
    probe = (Probe){.formal = t, .element = &word};
    const TlInfo *first = fixed(cx, t, generic_first ? ambient : NULL, 16);
    CHECK(fixed(cx, t, generic_first ? NULL : ambient, 16) == first);
    CHECK(probe.types == 1 && probe.signatures == 0);
    second(cx, t, ambient, 8);  /* Field offsets reach layout without going through the info cache. */
    CHECK(probe.types == 2 && probe.signatures == 0);
}

static void erased(OneCx *cx, const GenSig *ambient, const Ty *param) {
    static const RtType empty = {.kind = RT_TY_TUPLE};
    static const RtType function = {.kind = RT_TY_FUNC, .convention = RT_FN_THICK, .escaping = true, .result = &empty};
    IrSlotTy input = {.ty = param, .conv = IR_INDIRECT_IN_GUARANTEED};
    const IrSig *sig = ir_sig(cx, &(IrSig){.rep = IR_REP_THICK, .params = &input, .param_count = 1});
    const Ty *lowered = pair(cx, ty_lfunc(cx, sig));
    const Ty *plain = ty_func(cx, &(TyFunc){.result = ty_void(cx), .rep = TY_REP_THICK, .escaping = true});
    probe = (Probe){.formal = pair(cx, plain), .element = &function};
    CHECK(ty_is_dependent(lowered) && !ty_is_dependent(probe.formal));
    fixed(cx, lowered, ambient, 32);
    second(cx, lowered, ambient, 16);
    CHECK(probe.types == 2 && probe.signatures == 0);
}

static void dependent(OneCx *cx, const GenSig *ambient, const Ty *param) {
    static const RtType slot = {.kind = RT_TY_PARAM};
    static const unsigned counts[] = {1, 1};
    static const RtRequirement req = {.kind = RT_REQ_ANY_OBJECT, .subject = &slot};
    static const RtGenericSig bound = {.params_per_depth = counts, .ndepths = 1, .reqs = &req, .nreqs = 1};
    GenReq object = {.kind = GEN_ANY_OBJECT, .subject = param};
    const GenSig *sig = ty_sig(cx, counts, 1, &(GenParam){0}, &object, 1);
    if (!CHECK(sig && sig != ambient)) return;
    const Ty *t = pair(cx, param);
    probe = (Probe){.formal = t, .scope = sig, .element = &slot, .signature = &bound};
    const TlInfo *first = fixed(cx, t, sig, 16);
    second(cx, t, sig, 8);
    CHECK(probe.types == 2 && probe.signatures == 2);

    /* A failed translation must propagate for a type that actually uses the signature. */
    const GenSig *other = ty_sig(cx, counts, 2, (GenParam[2]){0}, &object, 1);
    if (!CHECK(other && other != sig)) return;
    probe = (Probe){.formal = t, .scope = other, .element = &slot};
    CHECK(!tl_info(cx, t, other)->is.known);
    CHECK(probe.types == 1 && probe.signatures == 1);
    CHECK(fixed(cx, t, sig, 16) == first);

    /* Both occurrences of the same opening must bind just one additional parameter. */
    const Ty *opened = ty_opened(cx, 1, ty_exist(cx, NULL, 0, NULL, true, NULL, 0));
    t = pair(cx, opened);
    probe = (Probe){.formal = t, .opened = opened, .element = &slot, .signature = &bound};
    fixed(cx, t, NULL, 16);
    fixed(cx, t, NULL, 16);
    CHECK(probe.types == 2 && probe.signatures == 2);

    static const RtType inner = {.kind = RT_TY_PARAM, .depth = 1};
    static const RtRequirement inner_req = {.kind = RT_REQ_ANY_OBJECT, .subject = &inner};
    static const RtGenericSig nested = {.params_per_depth = counts, .ndepths = 2, .reqs = &inner_req, .nreqs = 1};
    probe = (Probe){.formal = t, .opened = opened, .scope = ambient, .element = &inner, .signature = &nested};
    fixed(cx, t, ambient, 16);
    CHECK(probe.types == 1 && probe.signatures == 1);
}

int main(void) {
    for (unsigned order = 0; order < 2; ++order) {
        OneCx *cx = one_test_cx("LayoutScope");
        const GenSig *ambient = ty_sig(cx, &(uint32_t){1}, 1, &(GenParam){0}, NULL, 0);
        if (CHECK(ambient)) {
            concrete(cx, ambient, order == 0);
            if (order == 0) {
                const Ty *param = ty_param(cx, 0, 0, false);
                erased(cx, ambient, param);
                dependent(cx, ambient, param);
            }
        }
        CHECK(one_clean_since(cx, 0));
        one_test_cx_free(cx);
    }
    return check_done("layout signature scope");
}
