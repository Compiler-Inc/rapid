/*
 * em_meta.c: what a type is while the program runs.
 *
 * A type that depends on nothing around has one of three sources: a symbol, the accessor of a declaration, or a function
 * of this object that looks its name up once and keeps the answer. All others are put together from the metadata that the
 * function got, with the functions of the runtime.
 *
 * Every function here may call the runtime, so x0 to x17 do not survive it. Parts of a type wait below the stack pointer;
 * homes are not addressed through that.
 */
#include <string.h>

#include "em_memo.h"
#include "em_meta.h"
#include "em_regcache.h"
#include "sdk_image.h"
#include "sym_rt.h"

bool em_pack_tuple_metadata(EmFn *e, const Ty *tuple, uint32_t request);                             /* em_pack.c */
bool em_pack_length(EmFn *e, int reg, const Ty *pack);

enum { DIRECT_ARGS = 3 };

/* What the runtime is asked for (MetadataRequest). A function that completes metadata must not wait for others, which may
 * wait for it in turn: it asks for a state, gets the state that there is in x1, and the parts need no more than to exist. */
enum { COMPLETE = 0, PART_NOW = 0xFF };


SrcLoc em_type_place(const EmFn *e) { return e->state->inst ? e->state->inst->loc : e->f->loc; }

bool em_type_refuse(EmFn *e, OneWhy why, OneCap cap, const char *what, const Ty *type) {
    return one_refuse(e->cx, ONE_EMIT, why, cap, em_type_place(e), "%s: %s", what, ty_str(e->cx, type));
}

/* ---- Opened types ---- */

bool em_opened_place(EmFn *e, const Ty *opened, EmMem *metadata, EmMem *tables, uint32_t *count) {
    for (uint32_t i = 0; i < e->plan->opened_count; i++) {
        const EmOpened *o = &e->plan->opened[i];
        if (o->type != opened) continue;
        *metadata = em_slot(e, o->offset);
        *tables = em_at(*metadata, 8);
        *count = o->tables;
        return true;
    }
    return EM_NO(e, BUG, BASE, "no place for an opened type", opened);
}

bool em_bind_opened(EmFn *e, const Ty *opened, EmMem metadata, EmMem tables, uint32_t table_count) {
    EmMem to, table;
    uint32_t count;
    if (!em_opened_place(e, opened, &to, &table, &count)) return false;
    if (count != table_count) return EM_NO(e, BUG, BASE, "an opened type with other tables", opened);
    em_load(e, 9, metadata, 8);
    em_store(e, 9, to, 8);
    for (uint32_t i = 0; i < count; i++) {
        em_load(e, 9, em_at(tables, 8 * i), 8);
        em_store(e, 9, em_at(table, 8 * i), 8);
    }
    return em_ok(e);
}

/* ---- What a name refers to ----
 * The name of a type points to the records of the types and protocols in it, so these must exist. */

static bool in_header(EmFn *e, const Dcl *d) { return dcl_foreign(e->cx, d) != NULL; }

/* A class that the Objective-C runtime knows by itself. */
static bool is_objc_class(EmFn *e, const Dcl *d) {
    return d->kind == DCL_CLASS && in_header(e, d) && dcl_foreign(e->cx, d)->kind == SDK_FOREIGN_OBJC_CLASS;
}

bool em_type_record(EmFn *e, const Dcl *d, const Ty *t, SymLink *link) {
    if (in_header(e, d) && d->kind != DCL_PROTOCOL && !is_objc_class(e, d))
        return *link = (SymLink){.defined_here = true}, rq_metadata(e->cx, d, em_type_place(e)) != NULL;
    if (in_header(e, d) && d->kind == DCL_PROTOCOL) return *link = (SymLink){0}, true;
    if (!sym_link_data(e->cx, d, NULL, link))
        return EM_NO(e, UNKNOWN, BASE, "it is not known who defines a part of a type", t);
    if (!link->defined_here) return true;
    if (d->kind == DCL_PROTOCOL) return (d->flags & (DCL_F_OBJC | DCL_F_MARKER)) || rq_protocol(e->cx, d, em_type_place(e));
    const GenSig *sig;
    if (!dcl_sig(e->cx, d, &sig)) return EM_NO(e, UNKNOWN, BASE, "the parameters of a type are not known", t);
    return sig || rq_metadata(e->cx, d, em_type_place(e));       /* the file writes the pattern of a generic one by itself */
}

/* The name of an opaque type is that of its record, with the arguments of the declaration. */
static bool opaque_records(EmFn *e, const Ty *t) {
    const Substs *subs = t->as.opaque.subs;
    SymLink link;
    for (uint32_t i = 0; subs && subs->sig && i < subs->sig->param_count; i++)
        if (!em_type_records(e, subs->types[i])) return false;
    if (!sym_link_data(e->cx, t->as.opaque.owner, NULL, &link))
        return EM_NO(e, UNKNOWN, OPAQUE, "the record of an opaque type is not known", t);
    return !link.defined_here || rq_opaque_descriptor(e->cx, t->as.opaque.owner, t->as.opaque.index, em_type_place(e));
}

static bool can_record_decl(EmFn *e, const Dcl *d) {
    SymLink link;
    if (in_header(e, d) && d->kind != DCL_PROTOCOL && !is_objc_class(e, d)) return sym_metadata(e->cx, d) != NULL;
    if (in_header(e, d) && d->kind == DCL_PROTOCOL) return true;
    if (!sym_link_data(e->cx, d, NULL, &link)) return false;
    if (!link.defined_here) return true;
    if (d->kind == DCL_PROTOCOL) return (d->flags & (DCL_F_OBJC | DCL_F_MARKER)) || sym_protocol(e->cx, d) != NULL;
    const GenSig *sig;
    if (!dcl_sig(e->cx, d, &sig)) return false;
    return sig || sym_metadata(e->cx, d) != NULL;
}

static bool can_record_type(EmFn *e, const Ty *t) {
    SymLink link;
    if (!t) return true;
    switch (t->kind) {
    case TY_NOMINAL:
        for (uint32_t i = 0; i < t->as.nominal.arg_count; i++) if (!can_record_type(e, t->as.nominal.args[i])) return false;
        return can_record_decl(e, t->as.nominal.decl);
    case TY_TUPLE:
        for (uint32_t i = 0; i < t->as.tuple.count; i++) if (!can_record_type(e, t->as.tuple.elems[i].type)) return false;
        return true;
    case TY_PACK:
        for (uint32_t i = 0; i < t->as.pack.count; i++) if (!can_record_type(e, t->as.pack.elems[i])) return false;
        return true;
    case TY_FUNC:
        for (uint32_t i = 0; i < t->as.func.param_count; i++) if (!can_record_type(e, t->as.func.params[i].type)) return false;
        return can_record_type(e, t->as.func.result) && can_record_type(e, t->as.func.thrown) &&
               can_record_type(e, t->as.func.global_actor);
    case TY_EXIST:
        for (uint32_t i = 0; i < t->as.exist.proto_count; i++) {
            const Dcl *p = t->as.exist.protos[i];
            if (!(p->flags & DCL_F_MARKER) && !can_record_decl(e, p)) return false;
        }
        for (uint32_t i = 0; i < t->as.exist.req_count; i++) if (!can_record_type(e, t->as.exist.reqs[i].type)) return false;
        return can_record_type(e, t->as.exist.superclass);
    case TY_METATYPE: case TY_EXIST_META: case TY_PACK_EXPANSION: return can_record_type(e, t->as.inner);
    case TY_OPAQUE: {
        const Substs *subs = t->as.opaque.subs;
        for (uint32_t i = 0; subs && subs->sig && i < subs->sig->param_count; i++)
            if (!can_record_type(e, subs->types[i])) return false;
        if (!sym_link_data(e->cx, t->as.opaque.owner, NULL, &link)) return false;
        return !link.defined_here || sym_opaque_descriptor(e->cx, t->as.opaque.owner, t->as.opaque.index) != NULL;
    }
    case TY_PARAM:
    case TY_BUILTIN: case TY_INTEGER: return true;
    default: return false;
    }
}

bool em_type_records(EmFn *e, const Ty *t) {
    SymLink link;
    if (!t) return true;
    switch (t->kind) {
    case TY_NOMINAL:
        for (uint32_t i = 0; i < t->as.nominal.arg_count; i++) if (!em_type_records(e, t->as.nominal.args[i])) return false;
        return em_type_record(e, t->as.nominal.decl, t, &link);
    case TY_TUPLE:
        for (uint32_t i = 0; i < t->as.tuple.count; i++) if (!em_type_records(e, t->as.tuple.elems[i].type)) return false;
        return true;
    case TY_PACK:
        for (uint32_t i = 0; i < t->as.pack.count; i++) if (!em_type_records(e, t->as.pack.elems[i])) return false;
        return true;
    case TY_FUNC:
        for (uint32_t i = 0; i < t->as.func.param_count; i++) if (!em_type_records(e, t->as.func.params[i].type)) return false;
        return em_type_records(e, t->as.func.result) && em_type_records(e, t->as.func.thrown) && em_type_records(e, t->as.func.global_actor);
    case TY_EXIST:
        for (uint32_t i = 0; i < t->as.exist.proto_count; i++) {
            const Dcl *p = t->as.exist.protos[i];
            if (!(p->flags & DCL_F_MARKER) && !em_type_record(e, p, t, &link)) return false;
        }
        for (uint32_t i = 0; i < t->as.exist.req_count; i++) if (!em_type_records(e, t->as.exist.reqs[i].type)) return false;
        return em_type_records(e, t->as.exist.superclass);
    case TY_METATYPE: case TY_EXIST_META: case TY_PACK_EXPANSION: return em_type_records(e, t->as.inner);
    case TY_OPAQUE: return opaque_records(e, t);
    case TY_PARAM:                                          /* Self in the requirements of an existential */
    case TY_BUILTIN: case TY_INTEGER: return true;
    default: return EM_NO(e, TODO, BASE, "a kind of type without a name for the runtime", t);
    }
}

/* ---- By name ---- */

/* The bytes of a type's name: behind 1 to 23 follow four that point to a record, behind 24 to 31 eight. */
static uint32_t name_length(const MeBuilder *me, const char *symbol) {
    int s = me_find_sym((MeBuilder *)(uintptr_t)me, symbol);
    if (s < 0 || me->syms[s].sec_idx < 0) return 0;
    const MeSec *sec = &me->secs[me->syms[s].sec_idx];
    size_t start = (size_t)me->syms[s].sec_off, at = start;
    while (at < sec->len && sec->data[at]) at += sec->data[at] < 0x18 ? 5 : sec->data[at] < 0x20 ? 9 : 1;
    return at < sec->len ? (uint32_t)(at - start) : 0;
}

static bool is_any_error(OneCx *cx, const Ty *t) {
    return ty_is(t, TY_EXIST) && t->as.exist.proto_count == 1 && !t->as.exist.superclass && !t->as.exist.any_object &&
           t->as.exist.protos[0] == dcl_known(cx, DCL_K_ERROR);
}

/* Whether the runtime of the oldest system may fail to read the name of `t`: it has a type outside of the standard library
 * whose parameters need not be copyable, or a function type with a mark that such a system does not know. */
static bool has_newer_name(OneCx *cx, const Ty *t) {
    enum { MACOS = 1 };
    const OneOptions *o = cx->options;
    const uint32_t known = (o->platform == MACOS ? 15u : 18u) << 16, caller = 26u << 16;
    if (!t || o->min_os >= caller) return false;
    switch (t->kind) {
    case TY_NOMINAL: {
        const GenSig *sig;
        const Dcl *d = t->as.nominal.decl;
        for (uint32_t i = 0; i < t->as.nominal.arg_count; i++) if (has_newer_name(cx, t->as.nominal.args[i])) return true;
        if (o->min_os >= known || dcl_module_of(d) == dcl_module_of(dcl_known(cx, DCL_K_INT))) return false;
        if (!dcl_sig(cx, d, &sig)) return true;
        for (uint32_t i = 0; sig && i < sig->param_count; i++)
            if (sig->params[i].not_copyable || sig->params[i].not_escapable) return true;
        for (uint32_t i = 0; sig && i < sig->req_count; i++) if (sig->reqs[i].kind == GEN_INVERSE) return true;
        return false;
    }
    case TY_TUPLE:
        for (uint32_t i = 0; i < t->as.tuple.count; i++) if (has_newer_name(cx, t->as.tuple.elems[i].type)) return true;
        return false;
    case TY_PACK:
        for (uint32_t i = 0; i < t->as.pack.count; i++) if (has_newer_name(cx, t->as.pack.elems[i])) return true;
        return false;
    case TY_FUNC: {
        const TyFunc *f = &t->as.func;
        if (f->iso == TY_ISO_CALLER) return true;
        bool sending = f->sending_result;
        for (uint32_t i = 0; i < f->param_count; i++) {
            if (has_newer_name(cx, f->params[i].type)) return true;
            sending |= f->params[i].sending;
        }
        if (o->min_os < known && (sending || f->iso == TY_ISO_ERASED ||
                                  (f->thrown && !is_any_error(cx, f->thrown)))) return true;
        return has_newer_name(cx, f->result) || has_newer_name(cx, f->thrown);
    }
    case TY_OPAQUE: {
        const Substs *subs = t->as.opaque.subs;
        for (uint32_t i = 0; subs && subs->sig && i < subs->sig->param_count; i++)
            if (has_newer_name(cx, subs->types[i])) return true;
        return false;
    }
    case TY_METATYPE: case TY_EXIST_META: return has_newer_name(cx, t->as.inner);
    default: return false;
    }
}

static bool can_probe_typeref(EmModule *em, const Ty *t) {
    if (!em->rt || em->rt->error || !sym_metadata_access(em->cx, t)) return false;
    const RtType *rt = sym_rt_type(em->cx, t, NULL, NULL, 0);
    const char *type = rt ? rt_typeref(em->rt, rt, NULL) : NULL;
    const uint32_t length = type ? name_length(em->me, type) : 0;
    if (!length || length > 0xFFFF) {
        if (em->rt->error && me_ok(em->me)) em->rt->error = NULL;
        return false;
    }
    return true;
}

static bool can_use_named_access(EmFn *e, const Ty *t, uint32_t request) {
    const bool declared = t->kind == TY_NOMINAL && (!t->as.nominal.arg_count || is_objc_class(e, t->as.nominal.decl));
    if (ty_is_dependent(t) || declared || (request && t->kind != TY_EXIST) || has_newer_name(e->cx, t))
        return false;
    if (!(t->flags & TY_HAS_OPAQUE)) return true;
    return can_record_type(e, t) && can_probe_typeref(e->em, t);
}

static const char kInstantiateConcreteType[] = "___rapidc_instantiate_concrete_type";

static bool is_local_sym(const char *s) { return s && s[0] == 'l' && s[1] == '_'; }

/* Shared weak-hidden helper: x0 = &cache_slot, x1 = typeref, x2 = len -> x0 = metadata, x1 = 0. */
static bool ensure_instantiate_helper(EmModule *em, SrcLoc loc) {
    MeBuilder *me = em->me;
    const int idx = me_find_sym(me, kInstantiateConcreteType);
    if (idx >= 0 && me->syms[idx].sec_idx >= 0) return true;
    const int text = em->cg->secs.text;
    uint32_t start;
    if (!em_define_symbol(em, loc, kInstantiateConcreteType, IR_SHARED, text, 2, &start)) return false;
    me_emit_u32(me, text, 0xF9400008u);                     /* ldr  x8, [x0] */
    me_emit_u32(me, text, 0xB4000088u);                     /* cbz  x8, +16 */
    me_emit_u32(me, text, 0xAA0803E0u);                     /* mov  x0, x8 */
    me_emit_u32(me, text, me_movz_x(1, 0));                 /* mov  x1, #0 */
    me_emit_u32(me, text, 0xD65F03C0u);                     /* ret */
    me_emit_u32(me, text, 0xA9BF7BFDu);                     /* stp  x29, x30, [sp, #-16]! */
    me_emit_u32(me, text, 0x910003FDu);                     /* mov  x29, sp */
    me_emit_u32(me, text, 0xD10043FFu);                     /* sub  sp, sp, #16 */
    me_emit_u32(me, text, 0xF90003E0u);                     /* str  x0, [sp] */
    me_emit_u32(me, text, 0xAA0103E0u);                     /* mov  x0, x1 */
    me_emit_u32(me, text, 0xAA0203E1u);                     /* mov  x1, x2 */
    me_emit_u32(me, text, me_movz_x(2, 0));                 /* mov  x2, #0 */
    me_emit_u32(me, text, me_movz_x(3, 0));                 /* mov  x3, #0 */
    me_emit_bl(me, text, "_swift_getTypeByMangledNameInContext");
    me_emit_u32(me, text, 0xF94003E8u);                     /* ldr  x8, [sp] */
    me_emit_u32(me, text, me_stlr_x(0, 8));                 /* stlr x0, [x8] */
    me_emit_u32(me, text, me_movz_x(1, 0));                 /* mov  x1, #0 */
    me_emit_u32(me, text, 0x910003BFu);                     /* mov  sp, x29 */
    me_emit_u32(me, text, 0xA8C17BFDu);                     /* ldp  x29, x30, [sp], #16 */
    me_emit_u32(me, text, 0xD65F03C0u);                     /* ret */
    if (!me_ok(me)) return em_object_error(em->cx, me, loc);
    return em_range(em, (EmRange){.kind = EM_RANGE_CODE, .section = text, .start = start,
                                  .end = (uint32_t)me->secs[text].len, .symbol = kInstantiateConcreteType});
}

static const char *unique_local_mc(OneCx *cx, MeBuilder *me, const char *base, int data) {
    if (base && !strncmp(base, "l_ma_", 5)) {
        const char *cand = one_printf(cx->arena, "l_mc_%s", base + 5);
        const int at = me_find_sym(me, cand);
        if (at < 0 || me->syms[at].sec_idx < 0) return cand;
    }
    uint32_t hint = (uint32_t)(me->secs[data].len / 8u);
    const char *cand = one_printf(cx->arena, "l_mc_%u", hint);
    for (uint32_t k = 0; me_find_sym(me, cand) >= 0; k++)
        cand = one_printf(cx->arena, "l_mc_%u_%u", hint, k);
    return cand;
}

static const char *known_symbol(const Ty *t);

/* Concrete nominal metadata accessor via direct generic accessor call (avoids _swift_getTypeByMangledNameInContext
 * when the deployment target predates runtime support for the type's mangled name, e.g. ~Copyable params on macOS < 15). */
static bool emit_direct_metadata_access(EmModule *em, RqItem *item) {
    OneCx *cx = em->cx;
    MeBuilder *me = em->me;
    const Ty *ty = item->key.type;
    if (!ty || ty->kind != TY_NOMINAL || !ty->as.nominal.arg_count || dcl_foreign(cx, ty->as.nominal.decl))
        return one_refuse(cx, ONE_DATA, ONE_WHY_TODO, ONE_CAP_BASE, item->loc,
                          "the oldest system cannot look for a type by its name: %s", ty_str(cx, ty));
    const Dcl *d = ty->as.nominal.decl;
    const GenSig *sig = NULL;
    SymLink dlink;
    if (!dcl_sig(cx, d, &sig) || !sig || !sym_link_data(cx, d, NULL, &dlink))
        return one_refuse(cx, ONE_DATA, ONE_WHY_UNKNOWN, ONE_CAP_BASE, item->loc,
                          "the parameters of a type are not known: %s", ty_str(cx, ty));
    const char *access = sym_metadata_accessor(cx, d);
    if (!access)
        return one_refuse(cx, ONE_DATA, ONE_WHY_UNKNOWN, ONE_CAP_BASE, item->loc,
                          "the symbol of a metadata accessor is not known: %s", ty_str(cx, ty));
    if (dlink.defined_here && !rq_metadata(cx, d, item->loc)) return false;
    const Substs *subs = ty_nominal_substs(cx, ty, NULL);
    const AbiCall *words = subs ? keypath_words(cx, sig, subs, NULL) : NULL;
    if (!words || words->arg_count >= 500)
        return one_refuse(cx, ONE_DATA, ONE_WHY_TODO, ONE_CAP_GENERIC_TYPES, item->loc,
                          "the generic arguments of a type are not known: %s", ty_str(cx, ty));
    const bool priv = item->link.linkage == IR_PRIVATE && is_local_sym(item->symbol);
    const char *name = priv ? item->symbol : one_printf(cx->arena, "_%s", item->symbol);
    const int there = me_find_sym(me, name);
    if (there >= 0 && me->syms[there].sec_idx >= 0) return true;
    typedef struct ArgSrc { const char *sym; uint8_t kind; bool here, call, weak; uint64_t val; } ArgSrc;
    ArgSrc *srcs = words->arg_count ? ONE_NEW_N(cx->arena, ArgSrc, words->arg_count) : NULL;
    for (uint32_t i = 0; i < words->arg_count; i++) {
        const AbiArg *a = &words->args[i];
        if (a->kind == ABI_ARG_METADATA && a->type) {
            const char *ks = known_symbol(a->type);
            if (ks) {
                srcs[i] = (ArgSrc){.sym = ks, .kind = 1};
            } else {
                const char *acc = em_type_accessor(em, a->type, item->loc);
                if (!acc) return false;
                srcs[i] = (ArgSrc){.sym = acc, .kind = 2, .here = is_local_sym(acc)};
            }
        } else if (a->kind == ABI_ARG_WITNESS && a->conf) {
            if (!em_conf_source(em, a->conf, item->loc, &srcs[i].sym, &srcs[i].here, &srcs[i].call, &srcs[i].weak))
                return false;
            srcs[i].kind = 3;
        } else if (a->kind == ABI_ARG_GENERIC_VALUE && ty_is(a->type, TY_INTEGER)) {
            srcs[i] = (ArgSrc){.kind = 4, .val = (uint64_t)a->type->as.integer};
        } else {
            return one_refuse(cx, ONE_DATA, ONE_WHY_TODO, ONE_CAP_GENERIC_TYPES, item->loc,
                              "the oldest system cannot look for a type by its name: %s", ty_str(cx, ty));
        }
    }
    const int text = em->cg->secs.text, data = em->cg->secs.data;
    const char *cache = unique_local_mc(cx, me, priv ? item->symbol : NULL, data);
    uint32_t start;
    if (!em_define_symbol(em, item->loc, cache, IR_PRIVATE, data, 3, &start)) return false;
    me_emit_u64(me, data, 0);
    if (!em_range(em, (EmRange){.kind = EM_RANGE_DATA, .section = data, .start = start, .end = start + 8, .symbol = cache}))
        return false;
    if (!em_define_symbol(em, item->loc, name, item->link.linkage, text, 2, &start)) return false;
    const uint32_t req_words = priv ? 0u : 1u;
    const uint32_t frame = (8 * (words->arg_count + req_words) + 15) & ~15u;
    me_emit_adrp(me, text, 8, cache);
    me_emit_ldr_pageoff64(me, text, 0, 8, cache);
    me_emit_u32(me, text, 0xB4000060u);                     /* cbz x0, +12 (slow path) */
    me_emit_u32(me, text, me_movz_x(1, 0));                 /* mov x1, #0 */
    me_emit_u32(me, text, 0xD65F03C0u);                     /* ret */
    me_emit_u32(me, text, 0xA9BF7BFDu);                     /* stp x29, x30, [sp, #-16]! */
    me_emit_u32(me, text, 0x910003FDu);                     /* mov x29, sp */
    if (frame) me_emit_u32(me, text, me_sub_imm(31, 31, frame));
    if (!priv) me_emit_u32(me, text, me_str_x_imm(0, 31, 8 * (size_t)words->arg_count));
    for (uint32_t i = 0; i < words->arg_count; i++) {
        const ArgSrc *s = &srcs[i];
        if (s->kind == 1) {
            cg_emit_got_load_x(me, text, 0, one_printf(cx->scratch, "_%s", s->sym));
            me_emit_u32(me, text, me_add_imm(0, 0, 8));
        } else if (s->kind == 2) {
            if (s->here) {
                me_emit_bl(me, text, s->sym);
            } else {
                me_emit_u32(me, text, me_movz_x(0, 255));
                me_emit_bl(me, text, one_printf(cx->scratch, "_%s", s->sym));
            }
        } else if (s->kind == 3) {
            const char *sym = is_local_sym(s->sym) ? s->sym : one_printf(cx->scratch, "_%s", s->sym);
            if (s->call) me_emit_bl(me, text, sym);
            else if (s->here) me_emit_adr_sym(me, text, 0, sym);
            else cg_emit_got_load_x(me, text, 0, sym);
            if (s->weak) em_conf_may_be_missing(em, s->sym);
        } else {
            me_emit_u32(me, text, me_movz_x(0, (uint16_t)s->val));
            if (s->val >> 16) me_emit_u32(me, text, 0xF2A00000u | (uint32_t)((s->val >> 16) & 0xFFFFu) << 5);
            if (s->val >> 32) me_emit_u32(me, text, 0xF2C00000u | (uint32_t)((s->val >> 32) & 0xFFFFu) << 5);
            if (s->val >> 48) me_emit_u32(me, text, 0xF2E00000u | (uint32_t)((s->val >> 48) & 0xFFFFu) << 5);
        }
        me_emit_u32(me, text, me_str_x_imm(0, 31, 8 * (size_t)i));
    }
    if (priv) me_emit_u32(me, text, me_movz_x(0, 0));
    else me_emit_u32(me, text, me_ldr_x_imm(0, 31, 8 * (size_t)words->arg_count));
    if (words->arg_count > DIRECT_ARGS) me_emit_u32(me, text, me_add_imm(1, 31, 0));
    else for (uint32_t i = 0; i < words->arg_count; i++)
        me_emit_u32(me, text, me_ldr_x_imm(1 + (int)i, 31, 8 * (size_t)i));
    me_emit_bl(me, text, one_printf(cx->scratch, "_%s", access));
    me_emit_u32(me, text, 0xB5000081u);                     /* cbnz x1, +16 (skip cache store if incomplete) */
    me_emit_adr_sym(me, text, 8, cache);
    me_emit_u32(me, text, me_stlr_x(0, 8));                 /* stlr x0, [x8] */
    me_emit_u32(me, text, 0x910003BFu);                     /* mov sp, x29 */
    me_emit_u32(me, text, 0xA8C17BFDu);                     /* ldp x29, x30, [sp], #16 */
    me_emit_u32(me, text, 0xD65F03C0u);                     /* ret */
    if (!me_ok(me)) return em_object_error(cx, me, item->loc);
    return em_range(em, (EmRange){.kind = EM_RANGE_CODE, .section = text, .start = start,
                                  .end = (uint32_t)me->secs[text].len, .symbol = name});
}

/* Metadata access stub: x0 = the metadata, x1 = 0, it is complete. Delegates to one shared helper. */
bool em_write_metadata_access(EmModule *em, RqItem *item) {
    OneCx *cx = em->cx;
    MeBuilder *me = em->me;
    if (has_newer_name(cx, item->key.type)) return emit_direct_metadata_access(em, item);
    const RtType *t = em->rt ? sym_rt_type(cx, item->key.type, NULL, NULL, 0) : NULL;
    const char *type = t ? rt_typeref(em->rt, t, NULL) : NULL;
    const uint32_t length = type ? name_length(me, type) : 0;
    if (!length)
        return one_refuse(cx, ONE_DATA, ONE_WHY_UNKNOWN, ONE_CAP_BASE, item->loc, "the name of a type for the runtime: %s: %s",
                          ty_str(cx, item->key.type), !t ? sym_rt_why(cx) : em->rt->error ? em->rt->error : "empty");
    if (length > 0xFFFF)
        return one_refuse(cx, ONE_DATA, ONE_WHY_UNSUPPORTED, ONE_CAP_BASE, item->loc, "the name of a type is too long");
    const bool priv = item->link.linkage == IR_PRIVATE && is_local_sym(item->symbol);
    const char *name = priv ? item->symbol : one_printf(cx->arena, "_%s", item->symbol);
    const int there = me_find_sym(me, name);
    if (there >= 0 && me->syms[there].sec_idx >= 0) return true;        /* for another type that the runtime does not tell apart */
    const int text = em->cg->secs.text, data = em->cg->secs.data;
    const char *cache = unique_local_mc(cx, me, priv ? item->symbol : NULL, data);
    uint32_t start;
    if (!em_define_symbol(em, item->loc, cache, IR_PRIVATE, data, 3, &start)) return false;
    me_emit_u64(me, data, 0);
    if (!em_range(em, (EmRange){.kind = EM_RANGE_DATA, .section = data, .start = start, .end = start + 8, .symbol = cache}))
        return false;
    if (!ensure_instantiate_helper(em, item->loc)) return false;
    if (!em_define_symbol(em, item->loc, name, item->link.linkage, text, 2, &start)) return false;
    me_emit_adr_sym(me, text, 0, cache);
    me_emit_adr_sym(me, text, 1, type);
    me_emit_u32(me, text, me_movz_x(2, (uint16_t)length));
    me_emit_b(me, text, kInstantiateConcreteType);
    if (!me_ok(me)) return em_object_error(cx, me, item->loc);
    return em_range(em, (EmRange){.kind = EM_RANGE_CODE, .section = text, .start = start,
                                  .end = (uint32_t)me->secs[text].len, .symbol = name});
}

/* A type with a declaration has one accessor, which its module exports. The others get one here that looks for the name. */
const char *em_type_accessor(EmModule *em, const Ty *t, SrcLoc loc) {
    OneCx *cx = em->cx;
    if (t->kind == TY_NOMINAL && !t->as.nominal.arg_count && !dcl_foreign(cx, t->as.nominal.decl)) {
        const char *access = sym_metadata_accessor(cx, t->as.nominal.decl);
        SymLink link;
        if (!access || !sym_link_data(cx, t->as.nominal.decl, NULL, &link)) return NULL;
        if (link.defined_here && !rq_metadata(cx, t->as.nominal.decl, loc)) return NULL;
        return access;
    }
    return rq_metadata_access(cx, t, loc);
}

/* ---- Parts ---- */

uint32_t em_parts_open(EmFn *e, uint32_t words) {
    const uint32_t bytes = (8 * words + 15) & ~15u;
    if (bytes) em_adjust_sp(e, bytes, true);
    return bytes;
}
void em_parts_close(EmFn *e, uint32_t bytes) { if (bytes) em_adjust_sp(e, bytes, false); }

bool em_part_type(EmFn *e, uint32_t word, const Ty *t, uint32_t request) {
    if (!em_metadata_state(e, t, request ? PART_NOW : COMPLETE)) return false;
    em_store(e, 0, em_part(word), 8);
    return true;
}

/* x1: it is complete. */
static bool finished(EmFn *e, uint32_t request) {
    if (request) em_const(e, 1, 0);
    return em_ok(e);
}

void em_part_address(EmFn *e, int reg, uint32_t word) { em_word(e, 0x910003E0u | (8 * word) << 10 | (uint32_t)reg); }

bool em_parts_fit(EmFn *e, uint32_t words, const Ty *t) {
    return words < 500 || EM_NO(e, UNSUPPORTED, BASE, "a type of so many parts", t);
}

/* ---- Types with a declaration ---- */

static void objc_class(EmFn *e, const char *slot) {
    em_symbol(e, 0, slot, true);
    em_load(e, 0, (EmMem){0, 0}, 8);
    em_runtime(e, "objc_opt_self");
    em_runtime(e, "swift_getObjCClassMetadata");
}

static EmMem part_above(EmFn *e, uint32_t word, uint32_t opened) { return em_at(em_pack_above(e, opened), 8 * (int64_t)word); }

bool em_part_pack(EmFn *e, uint32_t word, const AbiArg *a, uint32_t *opened) {
    if (!em_pack_argument(e, 9, a, opened)) return false;
    em_store(e, 9, part_above(e, word, *opened), 8);
    return em_ok(e);
}

static bool is_of_pack(const AbiArg *a) {
    return a->kind == ABI_ARG_PACK_LENGTH || a->kind == ABI_ARG_METADATA_PACK || a->kind == ABI_ARG_WITNESS_PACK;
}

bool em_generic_words(EmFn *e, const AbiCall *words, uint32_t request, uint32_t *opened) {
    for (uint32_t i = 0; i < words->arg_count; i++) {
        const AbiArg *a = &words->args[i];
        const bool now = request && a->kind == ABI_ARG_METADATA && a->type;
        if (is_of_pack(a)) {
            if (!em_part_pack(e, i, a, opened)) return false;
            continue;
        }
        if (now ? !em_metadata_state(e, a->type, PART_NOW) : !em_generic_argument(e, 9, a)) return false;
        if (now) ev_move(e, 9, 0);
        em_store(e, 9, part_above(e, i, *opened), 8);
    }
    return em_ok(e);
}

/* The layout does not change and is known here, so the metadata is data. */
static bool is_constant(EmFn *e, const Dcl *d, const Ty *t) {
    if ((d->kind != DCL_STRUCT && d->kind != DCL_ENUM) || (d->flags & DCL_F_RESILIENT) || in_header(e, d)) return false;
    const TlInfo *info = tl_info(e->cx, tl_lower(e->cx, t, tl_opaque()), e->f->generics);
    return info && info->is.known && info->fixed;
}

static bool nominal(EmFn *e, const Ty *t, uint32_t request) {
    const Dcl *d = t->as.nominal.decl;
    const GenSig *sig;
    SymLink link;
    if (!em_type_record(e, d, t, &link)) return false;
    if (is_objc_class(e, d)) {
        const char *slot = rq_objc_class_ref(e->cx, d, em_type_place(e));
        if (slot) objc_class(e, slot);
        return slot && finished(e, request);
    }
    if (!dcl_sig(e->cx, d, &sig)) return EM_NO(e, UNKNOWN, BASE, "the parameters of a type are not known", t);
    if (!sig && is_constant(e, d, t)) {
        const char *symbol = sym_metadata(e->cx, d);
        if (!symbol) return EM_NO(e, UNKNOWN, BASE, "the symbol of metadata is not known", t);
        em_symbol(e, 0, symbol, link.defined_here);
        return finished(e, request);
    }
    const char *access = sym_metadata_accessor(e->cx, d);
    if (!access) return EM_NO(e, UNKNOWN, BASE, "the symbol of a metadata accessor is not known", t);
    uint32_t room = 0, opened = 0;
    if (sig) {
        const Substs *subs = ty_nominal_substs(e->cx, t, e->f->generics);
        const AbiCall *words = subs ? keypath_words(e->cx, sig, subs, e->f->generics) : NULL;
        if (!words) return EM_NO(e, UNKNOWN, GENERIC_TYPES, "the generic arguments of a type are not known", t);
        if (!em_parts_fit(e, words->arg_count, t)) return false;
        room = em_parts_open(e, words->arg_count);
        if (!em_generic_words(e, words, request, &opened)) return false;
        const EmMem parts = em_pack_above(e, opened);
        if (words->arg_count > DIRECT_ARGS) em_lea(e, 1, parts);
        else for (uint32_t i = 0; i < words->arg_count; i++) em_load(e, 1 + (int)i, em_at(parts, 8 * (int64_t)i), 8);
    }
    em_const(e, 0, request);
    em_runtime(e, access);
    em_pack_close(e, opened);
    em_parts_close(e, room);
    return em_ok(e);
}

/* ---- Types without a declaration ---- */

/* "a  c ": a space ends each label. NULL: there is none. */
static const char *labels_of(EmFn *e, const Ty *t) {
    OneCx *cx = e->cx;
    OneText text = {.arena = cx->arena};
    bool any = false;
    for (uint32_t i = 0; i < t->as.tuple.count; i++) {
        any |= t->as.tuple.elems[i].label.len != 0;
        one_text(&text, "%s", sym_source_name(cx, t->as.tuple.elems[i].label));
        one_text(&text, " ");
    }
    if (!any) return NULL;
    MeBuilder *me = e->em->me;
    const char *name = one_printf(cx->arena, "l_labels.%s", text.items);
    const int found = me_find_sym(me, name), section = e->em->cg->secs.cstring;
    if (found >= 0 && me->syms[found].sec_idx >= 0) return name;
    const uint32_t start = (uint32_t)me->secs[section].len;
    me_def_here(me, name, section, false, false, false);
    me_emit_cstr(me, section, text.items);
    em_range(e->em, (EmRange){.kind = EM_RANGE_DATA, .section = section, .start = start,
                              .end = (uint32_t)me->secs[section].len, .symbol = name});
    return name;
}

static bool tuple(EmFn *e, const Ty *t, uint32_t request) {
    const uint32_t n = t->as.tuple.count;
    for (uint32_t i = 0; i < n; i++)
        if (ty_is(t->as.tuple.elems[i].type, TY_PACK_EXPANSION)) return em_pack_tuple_metadata(e, t, request);
    if (n < 2) return EM_NO(e, BUG, TUPLES, "a tuple with less than two elements depends on something", t);
    if (!em_parts_fit(e, n, t)) return false;
    const uint32_t room = em_parts_open(e, n);
    for (uint32_t i = 0; i < n; i++) if (!em_part_type(e, i, t->as.tuple.elems[i].type, request)) return false;
    const char *labels = labels_of(e, t);
    int next = 1;
    if (n <= 3) {
        for (uint32_t i = 0; i < n; i++) em_load(e, next++, em_part(i), 8);
    } else {
        em_const(e, next++, n);
        em_part_address(e, next++, 0);
    }
    if (labels) me_emit_adr_sym(e->em->me, e->em->cg->secs.text, next, labels);
    else em_const(e, next, 0);
    em_const(e, next + 1, 0);                               /* no proposal for the witnesses */
    em_const(e, 0, request);
    em_runtime(e, n == 2 ? "swift_getTupleTypeMetadata2" : n == 3 ? "swift_getTupleTypeMetadata3" : "swift_getTupleTypeMetadata");
    em_parts_close(e, room);
    return em_ok(e);
}

/* Of the runtime: FunctionTypeFlags, ExtendedFunctionTypeFlags and ParameterFlags. */
enum {
    FN_CONVENTION = 16, FN_THROWS = 1 << 24, FN_PARAM_FLAGS = 1 << 25, FN_ESCAPING = 1 << 26, FN_GLOBAL_ACTOR = 1 << 28,
    FN_ASYNC = 1 << 29, FN_SENDABLE = 1 << 30
};
static const uint32_t FN_EXTENDED = 1u << 31;
enum { EXT_TYPED_THROWS = 1, EXT_ISOLATED_ANY = 2, EXT_CALLER = 4, EXT_SENDING_RESULT = 16 };
enum { PARAM_VARIADIC = 0x80, PARAM_AUTOCLOSURE = 0x100, PARAM_ISOLATED = 0x400, PARAM_SENDING = 0x800 };

/* `borrowing` is not in the names of types, so only the metadata of a type without one tells it. */
static uint32_t param_flags(const TyParam *p, bool named) {
    static const uint32_t own[] = {[TY_OWN_DEFAULT] = 0, [TY_OWN_INOUT] = 1, [TY_OWN_BORROWING] = 2, [TY_OWN_CONSUMING] = 3,
                                   [TY_OWN_SHARED] = 2};
    const TyOwn is = p->sending && p->own == TY_OWN_DEFAULT ? TY_OWN_CONSUMING      /* `sending` gives it away */
                     : named && p->own == TY_OWN_BORROWING ? TY_OWN_DEFAULT : p->own;
    return own[is] | (p->variadic ? PARAM_VARIADIC : 0) | (p->autoclosure ? PARAM_AUTOCLOSURE : 0) |
           (p->isolated ? PARAM_ISOLATED : 0) | (p->sending ? PARAM_SENDING : 0);
}

static bool function(EmFn *e, const Ty *t, uint32_t request) {
    static const uint32_t convention[] = {[TY_REP_THICK] = 0, [TY_REP_BLOCK] = 1, [TY_REP_THIN] = 2, [TY_REP_C] = 3};
    const TyFunc *f = &t->as.func;
    const uint32_t n = f->param_count;
    const bool named = !ty_is_dependent(t) && !(t->flags & TY_HAS_OPAQUE);
    if (!em_parts_fit(e, 2 * n, t)) return false;
    uint32_t flags = n | convention[f->rep] << FN_CONVENTION | (f->thrown ? FN_THROWS : 0) | 
                     (f->escaping && f->rep == TY_REP_THICK ? FN_ESCAPING : 0) |     /* as stock code has it */
                     (f->async ? FN_ASYNC : 0) | (f->sendable ? FN_SENDABLE : 0);
    uint32_t more = (f->iso == TY_ISO_ERASED ? EXT_ISOLATED_ANY : 0) | (f->iso == TY_ISO_CALLER ? EXT_CALLER : 0) |
                    (f->sending_result ? EXT_SENDING_RESULT : 0);
    const bool typed = f->thrown && !is_any_error(e->cx, f->thrown), actor = f->iso == TY_ISO_GLOBAL_ACTOR;
    if (typed) more |= EXT_TYPED_THROWS;
    for (uint32_t i = 0; i < n; i++) {
        if (param_flags(&f->params[i], named)) flags |= FN_PARAM_FLAGS;
    }
    if (actor) flags |= FN_GLOBAL_ACTOR;
    if (more) flags |= FN_EXTENDED;
    /* the parameters, the result, the actor, the error, the flags of the parameters */
    const uint32_t result = n, on = n + 1, error = n + 2, marks = n + 3;
    const uint32_t room = em_parts_open(e, marks + (n + 1) / 2);
    for (uint32_t i = 0; i < n; i++) if (!em_part_type(e, i, f->params[i].type, request)) return false;
    if (!em_part_type(e, result, f->result, request) || (actor && !em_part_type(e, on, f->global_actor, request)) ||
        (typed && !em_part_type(e, error, f->thrown, request))) return false;
    const bool plain = !actor && !more;
    if (plain && n <= 3 && !(flags & FN_PARAM_FLAGS)) {
        for (uint32_t i = 0; i <= n; i++) em_load(e, 1 + (int)i, em_part(i), 8);
        em_const(e, 0, flags);
        em_runtime(e, one_printf(e->cx->scratch, "swift_getFunctionTypeMetadata%u", n));
        em_parts_close(e, room);
        return finished(e, request);
    }
    int next = 0;
    if (flags & FN_PARAM_FLAGS) {
        for (uint32_t i = 0; i < n; i++) {
            em_const(e, 9, param_flags(&f->params[i], named));
            em_store(e, 9, em_at(em_part(marks), 4 * (int64_t)i), 4);
        }
    }
    em_const(e, next++, flags);
    if (!plain) em_const(e, next++, 0);                     /* not differentiable */
    em_part_address(e, next++, 0);
    if (flags & FN_PARAM_FLAGS) em_part_address(e, next++, marks);
    else em_const(e, next++, 0);
    em_load(e, next++, em_part(result), 8);
    if (actor) em_load(e, next++, em_part(on), 8);
    else if (more) em_const(e, next++, 0);
    if (more) {
        em_const(e, next++, more);
        if (typed) em_load(e, next, em_part(error), 8);
        else em_const(e, next, 0);
    }
    em_runtime(e, more ? "swift_getExtendedFunctionTypeMetadata"
                  : actor ? "swift_getFunctionTypeMetadataGlobalActor" : "swift_getFunctionTypeMetadata");
    em_parts_close(e, room);
    return finished(e, request);
}

bool em_requirement(EmFn *e, const Dcl *proto, const DclReq *req, const Ty *t) {
    const RtDecl *record = e->em->rt ? sym_rt_decl(e->cx, proto) : NULL;
    const char *first = record ? rt_symbol(e->em->rt, record, RT_SYM_PROTOCOL_REQS_BASE) : NULL;
    const char *requirement = sym_requirement(e->cx, proto, req);
    SymLink link;
    if (!first || first[0] != '_' || !requirement)
        return EM_NO(e, UNKNOWN, PROTOCOLS, "the symbol of a requirement is not known", t);
    if (!em_type_record(e, proto, t, &link)) return false;
    em_symbol(e, 3, first + 1, link.defined_here);
    em_symbol(e, 4, requirement, link.defined_here);
    return em_ok(e);
}

/* The witness table of the base knows the type. */
static bool associated(EmFn *e, const Ty *t, uint32_t request) {
    const Ty *base = t->as.assoc.base;
    const Dcl *proto = t->as.assoc.assoc->parent;
    const Conf *conf;
    if (!proto || proto->kind != DCL_PROTOCOL || ty_conforms(e->cx, base, proto, e->f->generics, &conf) != TY_YES)
        return EM_NO(e, UNKNOWN, PROTOCOLS, "the conformance that gives an associated type is not known", t);
    const uint32_t room = em_parts_open(e, 2);
    if (!em_part_type(e, 0, base, request) || !em_witness_table(e, 9, conf)) return false;
    em_store(e, 9, em_part(1), 8);
    if (!em_requirement(e, proto, &(DclReq){.kind = DCL_REQ_ASSOC_TYPE, .decl = t->as.assoc.assoc}, t)) return false;
    em_load(e, 1, em_part(1), 8);
    em_load(e, 2, em_part(0), 8);
    em_const(e, 0, request);
    em_runtime(e, "swift_getAssociatedTypeWitness");
    em_parts_close(e, room);
    return em_ok(e);
}

/* What is behind `some P` only the runtime may ask for. */
bool em_opaque(EmFn *e, const Ty *t, uint32_t request, int64_t number) {
    const Dcl *owner = t->as.opaque.owner;
    const Substs *subs = t->as.opaque.subs;
    const AbiCall *words = subs && subs->sig ? keypath_words(e->cx, subs->sig, subs, e->f->generics) : NULL;
    const char *symbol = sym_opaque_descriptor(e->cx, owner, t->as.opaque.index);
    SymLink link;
    if (!symbol || (subs && subs->sig && !words) || !sym_link_data(e->cx, owner, NULL, &link))
        return EM_NO(e, UNKNOWN, OPAQUE, "the record of an opaque type is not known", t);
    if (link.defined_here && !rq_opaque_descriptor(e->cx, owner, t->as.opaque.index, em_type_place(e))) return false;
    if (words && !em_parts_fit(e, words->arg_count, t)) return false;
    const uint32_t room = em_parts_open(e, words ? words->arg_count : 0);
    uint32_t opened = 0;
    if (words && !em_generic_words(e, words, request, &opened)) return false;
    /* These the runtime keeps, and takes them for types unless they come from its own store. */
    for (uint32_t i = 0; words && i < words->arg_count; i++) {
        const AbiArg *a = &words->args[i];
        if (a->kind != ABI_ARG_METADATA_PACK && a->kind != ABI_ARG_WITNESS_PACK) continue;
        if (!em_pack_length(e, 1, a->type)) return false;
        em_load(e, 0, part_above(e, i, opened), 8);
        em_runtime(e, a->kind == ABI_ARG_METADATA_PACK ? "swift_allocateMetadataPack" : "swift_allocateWitnessTablePack");
        em_store(e, 0, part_above(e, i, opened), 8);
    }
    em_pack_close(e, opened);
    const bool table = number != EM_OPAQUE_TYPE;
    if (!table) em_const(e, 0, request);
    em_part_address(e, table ? 0 : 1, 0);
    em_symbol(e, table ? 1 : 2, symbol, link.defined_here);
    em_const(e, table ? 2 : 3, table ? (uint64_t)number : t->as.opaque.index);
    em_runtime(e, table ? "swift_getOpaqueTypeConformance2" : "swift_getOpaqueTypeMetadata2");
    em_parts_close(e, room);
    return em_ok(e);
}

/* `Self` of a class: the type of the object that the method belongs to. */
static bool dynamic_self(EmFn *e, const Ty *t) {
    const uint32_t first = ir_sig_first_param(e->f->sig);
    const IrBlock *entry = e->f->blocks.items[0];
    uint32_t self = ir_sig_self(e->f->sig);
    for (uint32_t i = first; self == UINT32_MAX && e->f->self_from && i < entry->params.count; ++i)
        if (entry->params.items[i] == e->f->self_from) self = i - first;
    if (self >= e->f->sig->param_count || first + self >= entry->params.count)
        return EM_NO(e, TODO, CLASSES, "Self where no parameter is self", t);
    const IrValue *v = entry->params.items[first + self];
    if (ty_is(v->ty, TY_METATYPE)) {
        if (v->ty->meta != TY_META_THICK && v->ty->meta != TY_META_OBJC)
            return EM_NO(e, BUG, CLASSES, "Self of a metatype without bits", t);
        em_get(e, 0, v);
        if (v->ty->meta == TY_META_OBJC) em_runtime(e, "swift_getObjCClassMetadata");
        return em_ok(e);
    }
    /* an object that the function owns may be gone already */
    if (v->is_addr || e->f->sig->params[self].conv != IR_IN_GUARANTEED || !ty_is_class(e->cx, v->ty, e->f->generics))
        return EM_NO(e, TODO, CLASSES, "Self of an object that may be gone", t);
    em_get(e, 0, v);
    em_runtime(e, "swift_getObjectType");
    return em_ok(e);
}

/* ---- All types ---- */

/* Types of the runtime that have no accessor: the symbol, and the metadata one word behind it. */
static const char *known_symbol(const Ty *t) {
    if (ty_is_void(t)) return "$sytN";
    if (!ty_is(t, TY_EXIST) || t->as.exist.proto_count || t->as.exist.superclass || t->as.exist.req_count ||
        t->as.exist.inverses) return NULL;
    return t->as.exist.any_object ? "$syXlN" : "$sypN";
}

/* The state of metadata that is at hand in x0. Who asks for no more than that it exists has that, whatever it is. */
static bool state_of(EmFn *e, uint32_t request) {
    if (request == PART_NOW) em_const(e, 1, PART_NOW);
    if (!request || request == PART_NOW) return em_ok(e);
    ev_move(e, 1, 0);
    em_const(e, 0, request);
    em_runtime(e, "swift_checkMetadataState");
    return em_ok(e);
}

/* `any P<T>`: the runtime gets the shape of the type and what stands in it. */
static bool shaped(EmFn *e, const Ty *t, uint32_t request) {
    const Ty *of = t;
    SymLink link;
    SymShape shape;
    while (of->kind == TY_EXIST_META) of = of->as.inner;
    for (uint32_t i = 0; i < of->as.exist.proto_count; i++) {
        const Dcl *p = of->as.exist.protos[i];
        if (!(p->flags & DCL_F_MARKER) && !em_type_record(e, p, t, &link)) return false;
    }
    const Ty *up = of->as.exist.superclass;
    if (up && !em_type_record(e, up->as.nominal.decl, t, &link)) return false;
    if (!e->em->rt || !sym_rt_shape(e->cx, e->em->rt, t, &shape))
        return EM_NO(e, UNKNOWN, PROTOCOLS, e->em->rt && e->em->rt->error ? e->em->rt->error : sym_rt_why(e->cx), t);
    if (!em_parts_fit(e, shape.count, t)) return false;
    const uint32_t room = em_parts_open(e, shape.count);
    for (uint32_t i = 0; i < shape.count; i++)
        if (!em_part_type(e, i, shape.args[i], request ? PART_NOW : COMPLETE)) return false;
    em_symbol(e, 0, shape.symbol + 1, true);
    em_part_address(e, 1, 0);
    em_runtime(e, shape.shared ? "swift_getExtendedExistentialTypeMetadata" : "swift_getExtendedExistentialTypeMetadata_unique");
    em_parts_close(e, room);
    return finished(e, request);
}

static bool is_marker_only_superclass_ty(const Ty *t) {
    if (!t || t->kind != TY_EXIST || !t->as.exist.superclass || t->as.exist.req_count || t->as.exist.inverses) return false;
    for (uint32_t i = 0; i < t->as.exist.proto_count; i++) {
        if (!(t->as.exist.protos[i]->flags & DCL_F_MARKER)) return false;
    }
    return true;
}

/* x0 = the metadata; with a request x1 = its state. */
static bool make(EmFn *e, const Ty *t, uint32_t request) {
    if (ty_is(t, TY_OPENED) || ty_is(t, TY_PACK_ELEMENT)) {
        EmMem place, tables;
        uint32_t count;
        if (!em_opened_place(e, t, &place, &tables, &count)) return false;
        em_load(e, 0, place, 8);
        return state_of(e, request);
    }
    if (ty_is_dependent(t)) {
        bool found;
        if (!em_lookup_generic(e, 0, ABI_ARG_METADATA, t, NULL, &found)) return false;
        if (found) return state_of(e, request);
    }
    if (ty_is(t, TY_EXIST) && t->as.exist.inverses)
        return EM_NO(e, TODO, GENERIC_FUNCS, "metadata of an existential that need not be copyable", t);
    const char *symbol = known_symbol(t);
    if (symbol) {
        em_symbol(e, 0, symbol, false);
        em_word(e, me_add_imm(0, 0, 8));
        return finished(e, request);
    }
    /* the name is looked up until the metadata is complete, so it is for those who may wait */
    if (can_use_named_access(e, t, request)) {
        if (!em_type_records(e, t)) return false;
        const char *access = rq_metadata_access(e->cx, t, em_type_place(e));
        if (!access) return EM_NO(e, UNKNOWN, BASE, "the name of a type is not known", t);
        if (is_local_sym(access)) {
            if (e->frame == EM_SYNC && !strncmp(access, "l_ma_", 5) && access[5]) {
                const char *slot = one_printf(e->cx->arena, "l_mc_%s", access + 5);
                const int skip = em_label(e);
                const int text = e->em->cg->secs.text;
                me_emit_adrp(e->em->me, text, 16, slot);
                me_emit_ldr_pageoff64(e->em->me, text, 0, 16, slot);
                em_jump_zero(e, 0, true, false, skip);
                me_emit_bl(e->em->me, text, access);
                em_place(e, skip);
            } else {
                me_emit_bl(e->em->me, e->em->cg->secs.text, access);
            }
            em_regcache_clear(e);
        } else {
            em_const(e, 0, 0);
            em_runtime(e, access);
        }
        return finished(e, request);
    }
    if (sym_has_shape(t)) return shaped(e, t, request);
    switch (t->kind) {
    case TY_NOMINAL: return nominal(e, t, request);
    case TY_TUPLE: return tuple(e, t, request);
    case TY_FUNC: return function(e, t, request);
    case TY_ASSOC: return associated(e, t, request);
    case TY_OPAQUE: return em_opaque(e, t, request, EM_OPAQUE_TYPE);
    case TY_SELF: return dynamic_self(e, t) && finished(e, request);
    case TY_EXIST:
        if (is_marker_only_superclass_ty(t)) return make(e, t->as.exist.superclass, request);
        return EM_NO(e, TODO, GENERIC_FUNCS, "metadata of a kind of type that depends on others", t);
    case TY_METATYPE: case TY_EXIST_META: {
        if (!make(e, t->as.inner, request ? PART_NOW : COMPLETE)) return false;
        const bool is_plain = t->kind == TY_METATYPE || is_marker_only_superclass_ty(t->as.inner);
        em_runtime(e, is_plain ? "swift_getMetatypeMetadata" : "swift_getExistentialMetatypeMetadata");
        return finished(e, request);
    }
    case TY_PARAM: return EM_NO(e, UNKNOWN, GENERIC_FUNCS, "the function did not get the metadata of a parameter", t);
    default: return EM_NO(e, TODO, GENERIC_FUNCS, "metadata of a kind of type that depends on others", t);
    }
}

bool em_metadata_state(EmFn *e, const Ty *type, uint32_t request) {
    if (!type || type->flags & TY_HAS_LOWERED)
        return one_refuse(e->cx, ONE_EMIT, ONE_WHY_BUG, ONE_CAP_BASE, em_type_place(e), "metadata of a lowered type");
    const Ty *t = ty_reduce(e->cx, type, e->f->generics);
    if (!ty_known(t)) return EM_NO(e, UNKNOWN, BASE, "metadata of a type that is not known", type);
    if (em_memo_take(e, t, NULL, request != COMPLETE)) return state_of(e, request);
    EmMemo *memo = em_memo_open(e, t);
    const bool ok = make(e, t, request);
    if (ok) em_memo_keep(e, t, NULL, request != COMPLETE);
    em_memo_close(e, memo);
    return ok && em_ok(e);
}

bool em_metadata(EmFn *e, int reg, const Ty *type) {
    if (!em_metadata_state(e, type, COMPLETE)) return false;
    ev_move(e, reg, 0);
    return em_ok(e);
}

bool em_metatype(EmFn *e, int reg, const Ty *metatype) {
    if (!ty_is(metatype, TY_METATYPE) || metatype->meta == TY_META_NONE)
        return one_refuse(e->cx, ONE_EMIT, ONE_WHY_BUG, ONE_CAP_BASE, em_type_place(e), "the bits of something that is no metatype");
    if (metatype->meta == TY_META_THIN) return true;
    if (!em_metadata(e, 0, metatype->as.inner)) return false;
    if (metatype->meta == TY_META_OBJC) em_runtime(e, "swift_getObjCClassFromMetadata");
    ev_move(e, reg, 0);
    return em_ok(e);
}

/* The size and the alignment, both in bytes. */
bool em_size_align(EmFn *e, int size_reg, int align_reg, const Ty *type) {
    if (!type || type->flags & TY_HAS_LOWERED || size_reg == align_reg)
        return one_refuse(e->cx, ONE_EMIT, ONE_WHY_BUG, ONE_CAP_BASE, em_type_place(e), "the size of a lowered type");
    const TlInfo *info = tl_info(e->cx, tl_lower(e->cx, type, tl_opaque()), e->f->generics);
    if (info && info->is.known && info->fixed) {
        em_const(e, size_reg, info->size);
        em_const(e, align_reg, info->align);
        return em_ok(e);
    }
    if (!em_metadata(e, align_reg, type)) return false;
    em_load(e, align_reg, (EmMem){(uint8_t)align_reg, EV_VWT}, 8);
    em_load(e, size_reg, (EmMem){(uint8_t)align_reg, EV_VW_STRIDE - 8}, 8);
    em_load(e, align_reg, (EmMem){(uint8_t)align_reg, EV_VW_FLAGS}, 4);
    em_word(e, 0x92401C00u | (uint32_t)align_reg << 5 | (uint32_t)align_reg);        /* and #255: the mask */
    em_word(e, me_add_imm(align_reg, align_reg, 1));
    return em_ok(e);
}
