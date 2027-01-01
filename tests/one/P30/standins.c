/*
 * standins.c: what emission of closures leans on and other packages have not delivered yet: the runtime descriptions that
 * sizes come from, and metadata and witness tables that are arguments. Each part goes away with the real one.
 */
#include "em_internal.h"
#include "rt_source.h"
#include "sym_rt.h"
#include "tl_priv.h"

#include <string.h>

/* The list of the stand-in has no protocol that only classes conform to, and not the types of ObjectiveC. */
static const RtDecl *test_decl(RtEmit *rt, const char *name) {
    static const RtDecl module = {.kind = RT_DECL_MODULE, .name = "_Concurrency"};
    static const RtDecl actor = {.parent = &module, .kind = RT_DECL_PROTOCOL, .name = "Actor", .class_bound = true};
    if (!strcmp(name, "Actor")) return &actor;
    return rt_std_decl(rt, !strcmp(name, "Selector") ? "OpaquePointer" : !strcmp(name, "ObjCBool") ? "Bool" : name);
}

const RtGenericSig *no_generics(OneCx *cx, const GenSig *sig, const Ty *const *open, uint32_t open_count);
#define sym_rt_sig no_generics
#define rt_std_decl test_decl
#include "../P14/stand_in_rt.h"
#undef sym_rt_sig
#undef rt_std_decl

/* The parameters of one depth, and which of them are objects: a layout asks for nothing else. */
const RtGenericSig *sym_rt_sig(OneCx *cx, const GenSig *sig, const Ty *const *open, uint32_t open_count) {
    if (!sig || open_count) return no_generics(cx, sig, open, open_count);
    unsigned *count = ONE_NEW(cx->module->arena, unsigned);
    RtGenericSig *out = ONE_NEW(cx->module->arena, RtGenericSig);
    *count = sig->param_count;
    RtRequirement *reqs = ONE_NEW_N(cx->module->arena, RtRequirement, sig->req_count + 1u);
    size_t kept = 0;
    for (uint32_t i = 0; i < sig->req_count; ++i)
        if (sig->reqs[i].kind == GEN_ANY_OBJECT && ty_is(sig->reqs[i].subject, TY_PARAM))
            reqs[kept++] = (RtRequirement){.kind = RT_REQ_ANY_OBJECT, .subject = sym_rt_type(cx, sig->reqs[i].subject, sig, NULL, 0)};
    *out = (RtGenericSig){.params_per_depth = count, .ndepths = 1, .reqs = reqs, .nreqs = kept};
    return out;
}

bool standins_open(OneCx *cx);
bool standins_open(OneCx *cx) { return stand_in_open(cx); }

bool em_metadata(EmFn *e, int reg, const Ty *type) {
    bool found;
    if (!em_lookup_generic(e, reg, ABI_ARG_METADATA, type, NULL, &found)) return false;
    if (found) return true;
    if (ty_is(type, TY_EXIST) && !type->as.exist.proto_count && type->as.exist.any_object) {
        em_symbol(e, reg, "$syXlN", false);
        em_word(e, me_add_imm(reg, reg, 8));          /* behind the pointer to the value witnesses */
        return em_ok(e);
    }
    return one_todo(e->cx, ONE_EMIT, ONE_CAP_BASE, e->f->loc, "the test has metadata of its parameters and AnyObject only");
}

bool em_witness_table(EmFn *e, int reg, const Conf *conf) {
    bool found;
    if (!em_lookup_generic(e, reg, ABI_ARG_WITNESS, conf->type, conf->proto, &found)) return false;
    if (found) return true;
    return one_todo(e->cx, ONE_EMIT, ONE_CAP_BASE, e->f->loc, "the test has witness tables of its parameters only");
}

/* The table of value witnesses is in front of the metadata: 1 destroy, 2 copy, 3 assign a copy, 4 move, 8 size, 10 flags. */
bool em_size_align(EmFn *e, int size, int align, const Ty *type) {
    if (!em_metadata(e, 11, type)) return false;
    em_load(e, 11, (EmMem){11, -8}, 8);
    em_load(e, size, (EmMem){11, 64}, 8);
    em_load(e, align, (EmMem){11, 80}, 1);
    em_word(e, 0x91000400u | (uint32_t)align << 5 | (uint32_t)align);
    return em_ok(e);
}

/* These tests have no SDK image, so no conformance comes from one. */
bool dcl_image_conformance(OneCx *cx, const Dcl *type, const Dcl *proto, const Dcl **where, bool *implied,
                           bool *unavailable) {
    (void)cx;
    (void)type;
    (void)proto;
    *where = NULL;
    *implied = *unavailable = false;
    return true;
}
