/*
 * rt_generic.c: the functions through which the runtime and other code get the metadata of a generic type.
 *
 * The accessor (Ma) gives the runtime the descriptor and the arguments. For arguments that it has not met, the runtime
 * calls the instantiation function (Mi) of the pattern (MP), which makes room for metadata, and then, if the arguments
 * decide the layout, the completion function (Mr).
 */
#include "rt_record.h"

enum { DIRECT_ARGS = 3 };

static void word(RtEmit *e, uint32_t w) { me_emit_u32(&e->mod->me, e->mod->secs.text, w); }

/* (request, up to three arguments, -, descriptor): puts the arguments into memory. */
static void with_arguments(RtEmit *e, const char *sym) {
    if (defined(e, sym)) return;
    const Rec code = begin(e, e->mod->secs.text, 2, sym, LINK_SHARED);
    word(e, 0xD100C3FFu);                       /* sub sp, sp, #48 */
    word(e, 0xA9027BFDu);                       /* stp x29, x30, [sp, #32] */
    word(e, 0x910083FDu);                       /* add x29, sp, #32 */
    word(e, 0xA9008BE1u);                       /* stp x1, x2, [sp, #8] */
    word(e, 0xF9000FE3u);                       /* str x3, [sp, #24] */
    word(e, 0x910023E1u);                       /* add x1, sp, #8 */
    word(e, me_mov_x(2, 4));
    me_emit_bl(&e->mod->me, code.sec, "_swift_getGenericMetadata");
    word(e, 0xA9427BFDu);                       /* ldp x29, x30, [sp, #32] */
    word(e, 0x9100C3FFu);                       /* add sp, sp, #48 */
    word(e, 0xD65F03C0u);                       /* ret */
    rt_wrote(e, sym, code.start);
}

/* (request, arguments): one register for each of up to three, else x1 points to all. */
bool rt_emit_generic_accessor(RtEmit *e, const RtDecl *d) {
    static const char helper[] = "___swift_instantiateGenericMetadata";
    const char *sym = rt_symbol(e, d, RT_SYM_ACCESSOR), *descriptor = rt_symbol(e, d, RT_SYM_DESCRIPTOR);
    if (!sym || !descriptor) return false;
    if (defined(e, sym)) return true;
    const bool direct = rt_key_arguments(&d->sig) <= DIRECT_ARGS;
    if (direct) with_arguments(e, helper);
    const Rec code = begin(e, e->mod->secs.text, 2, sym, rt_link_of(e, d));
    me_emit_adr_sym(code.me, code.sec, direct ? 4 : 2, descriptor);
    me_emit_b(code.me, code.sec, direct ? helper : "_swift_getGenericMetadata");
    rt_wrote(e, sym, code.start);
    return done(e);
}

void rt_reserve(RtEmit *e, const char *sym, size_t bytes, uint32_t align_p2) {
    MeBuilder *me = &e->mod->me;
    if (defined(e, sym)) return;
    me_align(me, e->mod->secs.bss, align_p2);
    me_def_here(me, sym, e->mod->secs.bss, false, false, false);
    me_emit(me, e->mod->secs.bss, NULL, bytes);
}

/* (descriptor, arguments, pattern): `bytes` stand behind the first two words of the metadata. */
bool rt_emit_value_instantiation(RtEmit *e, const char *sym, size_t bytes) {
    if (defined(e, sym)) return true;
    const Rec code = begin(e, e->mod->secs.text, 2, sym, LINK_LOCAL);
    me_emit_mov_imm64(code.me, code.sec, 3, bytes);
    me_emit_b(code.me, code.sec, "_swift_allocateGenericValueMetadata");
    rt_wrote(e, sym, code.start);
    return done(e);
}

/* ---- Types that exist once and whose size only the runtime knows ---- */

/* The first call has the runtime complete the metadata; from then on it is in the cache. */
bool rt_emit_singleton_accessor(RtEmit *e, const RtDecl *d) {
    const char *sym = rt_symbol(e, d, RT_SYM_ACCESSOR), *cache = rt_symbol(e, d, RT_SYM_SINGLETON_CACHE);
    const char *descriptor = rt_symbol(e, d, RT_SYM_DESCRIPTOR);
    if (!sym || !cache || !descriptor) return false;
    if (defined(e, sym)) return true;
    const Rec code = begin(e, e->mod->secs.text, 2, sym, rt_link_of(e, d));
    me_emit_adr_sym(code.me, code.sec, 8, cache);
    word(e, 0xF9400108u);                       /* ldr x8, [x8] */
    word(e, 0xB4000088u);                       /* cbz x8, ask */
    word(e, me_mov_x(0, 8));
    word(e, me_movz_x(1, 0));                   /* complete */
    word(e, 0xD65F03C0u);                       /* ret */
    me_emit_adr_sym(code.me, code.sec, 1, descriptor);      /* ask: */
    me_emit_b(code.me, code.sec, "_swift_getSingletonMetadata");
    rt_wrote(e, sym, code.start);
    rt_reserve(e, cache, 16, 3);
    return done(e);
}

/* The runtime writes all of them once more; readers of the file see those that are known. */
static bool put_offsets(RtEmit *e, const RtDecl *d, const Rec *r) {
    uint32_t at = 0;
    bool known = true;
    for (size_t i = 0; i < d->nfields; i++) {
        const RtLayout *l = rt_field_layout(e, d, i);
        if (!l) return false;
        known &= l->fixed;
        if (known) at = (at + l->align - 1u) & ~(l->align - 1u);
        me_emit_u32(r->me, r->sec, known && l->size ? at : 0);
        if (known) at += l->size;
    }
    me_align(r->me, r->sec, 3);
    return true;
}

/* An enum with several payloads has a word for their size, which the runtime fills in. */
static bool emit_singleton(RtEmit *e, const RtDecl *d) {
    const bool is_struct = d->kind == RT_DECL_STRUCT;
    const RtEnumLayout *cases = is_struct ? NULL : rt_enum_layout(e, d);
    if (!cases && !is_struct) return false;
    const bool has_size = cases && cases->npayload > 1, changes = is_struct ? d->nfields > 0 : has_size;
    const char *full = rt_symbol(e, d, RT_SYM_FULL_METADATA), *meta = rt_symbol(e, d, RT_SYM_METADATA);
    const char *witnesses = rt_symbol(e, d, RT_SYM_VALUE_WITNESSES), *descriptor = rt_symbol(e, d, RT_SYM_DESCRIPTOR);
    if (!full || !meta || !witnesses || !descriptor) return false;
    if (defined(e, meta)) return true;
    const Link link = rt_link_of(e, d);
    const Rec r = begin(e, changes ? e->mod->secs.data : e->mod->secs.data_const, 3, full, LINK_LOCAL);
    me_emit_u64(r.me, r.sec, 0);
    me_emit_ptr(r.me, r.sec, witnesses);
    me_def_here_alt(r.me, meta, r.sec, link != LINK_LOCAL, false, link == LINK_HIDDEN);
    me_emit_u64(r.me, r.sec, is_struct ? 0x200u : 0x201u);
    me_emit_ptr(r.me, r.sec, descriptor);
    if (has_size) me_emit_u64(r.me, r.sec, 0);
    if (is_struct && !put_offsets(e, d, &r)) return false;
    return rt_emit_singleton_accessor(e, d) && done(e);
}

/* ---- Types whose size depends on the arguments, or on a library ----
 * The runtime copies the table of value functions for each instance and fills in size and flags; if there is one
 * instance only, it writes into the table itself. */

/* (buffer, other buffer, metadata): the value itself, or the box that it is in; x0 = the address of the value. */
static void copy_of_buffer(RtEmit *e, const char *sym, const char *copy) {
    const Rec code = begin(e, e->mod->secs.text, 2, sym, LINK_LOCAL);
    word(e, 0xF85F8048u);                       /* ldur x8, [x2, #-8] */
    word(e, 0xB9405108u);                       /* ldr w8, [x8, #80]: flags */
    word(e, 0x37880048u);                       /* tbnz w8, #17, box */
    me_emit_b(code.me, code.sec, copy);
    word(e, 0xA9BE7BFDu);                       /* box: stp x29, x30, [sp, #-32]! */
    word(e, 0x910003FDu);                       /* mov x29, sp */
    word(e, 0xA90123E0u);                       /* stp x0, x8, [sp, #16] */
    word(e, 0xF9400020u);                       /* ldr x0, [x1] */
    me_emit_bl(code.me, code.sec, "_swift_retain");
    word(e, 0xA94123E9u);                       /* ldp x9, x8, [sp, #16] */
    word(e, 0xF9000120u);                       /* str x0, [x9] */
    word(e, 0x92401D0Au);                       /* and x10, x8, #0xff: alignment - 1 */
    word(e, 0x9100414Bu);                       /* add x11, x10, #16 */
    word(e, 0x8A2A016Bu);                       /* bic x11, x11, x10 */
    word(e, 0x8B0B0000u);                       /* add x0, x0, x11 */
    word(e, 0xA8C27BFDu);                       /* ldp x29, x30, [sp], #32 */
    word(e, 0xD65F03C0u);                       /* ret */
    rt_wrote(e, sym, code.start);
}

/* `extra` goes behind the `args` arguments that are there. Without it the table of the instance has the function. */
static void single_tag(RtEmit *e, const char *sym, const char *extra, uint32_t args, const char *function) {
    const Rec code = begin(e, e->mod->secs.text, 2, sym, LINK_LOCAL);
    if (extra) {
        me_emit_adr_sym(code.me, code.sec, (int)args, extra);
        me_emit_b(code.me, code.sec, function);
    } else {
        word(e, 0xF85F8008u | (args - 1u) << 5);                        /* ldur x8, [metadata, #-8] */
        word(e, args == 3 ? 0xF9401908u : 0xF9401D08u);                 /* ldr x8, [x8, #48] or [x8, #56] */
        word(e, 0xD61F0100u);                                           /* br x8 */
    }
    rt_wrote(e, sym, code.start);
}

static void case_number(RtEmit *e, const char *get, const char *store) {
    Rec code = begin(e, e->mod->secs.text, 2, get, LINK_LOCAL);
    me_emit_b(code.me, code.sec, "_swift_getEnumCaseMultiPayload");
    rt_wrote(e, get, code.start);
    code = begin(e, e->mod->secs.text, 2, store, LINK_LOCAL);
    word(e, me_mov_x(8, 1));
    word(e, me_mov_x(1, 2));
    word(e, me_mov_x(2, 8));
    me_emit_b(code.me, code.sec, "_swift_storeEnumTagMultiPayload");
    rt_wrote(e, store, code.start);
}

bool rt_emit_dependent(RtEmit *e, const RtDecl *d, const char *get_extra, const char *store_extra) {
    enum { BUFFER = 0, COPY = 2, ASSIGN_COPY, GET_SINGLE = 6, STORE_SINGLE, GET_CASE, PROJECT, INJECT, COUNT };
    const char *f[COUNT], *table = rt_symbol(e, d, RT_SYM_VALUE_WITNESSES);
    const bool is_enum = d->kind == RT_DECL_ENUM;
    const size_t count = is_enum ? COUNT : GET_CASE;
    if (!table) return false;
    if (d->origin != RT_ORIGIN_FILE) return rt_refuse(e, "'%s' is not declared in this file: its records", d->name);
    const bool noncopy = d->not_copyable && !d->maybe_copyable;
    if (d->maybe_copyable && d->has_deinit) return rt_refuse(e, "value functions of '%s', which can be copied for some arguments and has a deinit", d->name);
    if (defined(e, table)) return true;
    for (size_t i = 0; i < count; i++)
        if (!(f[i] = rt_symbol(e, d, (RtSymKind)(RT_SYM_WITNESS_COPY_BUFFER + i)))) return false;
    if (noncopy) f[BUFFER] = f[COPY] = f[ASSIGN_COPY] = rt_no_copy(e);
    else copy_of_buffer(e, f[BUFFER], f[COPY]);
    single_tag(e, f[GET_SINGLE], get_extra, 3, "_swift_getEnumTagSinglePayloadGeneric");
    single_tag(e, f[STORE_SINGLE], store_extra, 4, "_swift_storeEnumTagSinglePayloadGeneric");
    if (is_enum) {
        if (!get_extra) case_number(e, f[GET_CASE], f[INJECT]);
        const Rec code = begin(e, e->mod->secs.text, 2, f[PROJECT], LINK_LOCAL);
        word(e, 0xD65F03C0u);                   /* ret: the payload lies there as it is */
        rt_wrote(e, f[PROJECT], code.start);
    }
    const bool generic = d->sig.ndepths > 0;
    Rec r = begin(e, generic ? e->mod->secs.data_const : e->mod->secs.data, 3, table, LINK_LOCAL);
    for (size_t i = 0; i < GET_CASE; i++) me_emit_ptr(r.me, r.sec, f[i]);
    me_emit_u64(r.me, r.sec, 0);
    me_emit_u64(r.me, r.sec, 0);
    put32(&r, is_enum ? 0x600000u : 0x400000u); /* not complete */
    put32(&r, 0);
    for (size_t i = GET_CASE; i < count; i++) me_emit_ptr(r.me, r.sec, f[i]);
    if (!done(e) || !rt_emit_type_records(e, d)) return false;
    return generic ? rt_emit_generic_pattern(e, d) && rt_emit_generic_accessor(e, d) : emit_singleton(e, d);
}
