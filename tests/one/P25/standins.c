/*
 * standins.c: metadata, witness tables and places of fields in code, which key paths lean on and other packages have not
 * delivered yet. Slow and simple: every type with parameters is asked for at each use. Goes away with the real ones.
 */
#include "em_internal.h"
#include "em_value.h"
#include "sym_rt.h"

#include <string.h>

enum { SAVED = 16, IN_REGISTERS = 3, ROOM = 1024, WORDS = 8 * (SAVED + 8) };

static bool missing(EmFn *e, const char *what) { return one_todo(e->cx, ONE_EMIT, ONE_CAP_BASE, e->f->loc, what); }

/* A call in the middle of others: the registers of arguments keep their values, but `reg` gets the result. */
static void begin_call(EmFn *e) {
    em_adjust_sp(e, ROOM, true);
    for (int i = 0; i < SAVED; i++) em_store(e, i, (EmMem){31, 8 * i}, 8);
    for (int i = 0; i < 8; i++) em_store_fp(e, i, (EmMem){31, 8 * (SAVED + i)}, 8);
}

static bool end_call(EmFn *e, const char *function, int reg) {
    em_runtime(e, function);
    em_store(e, 0, (EmMem){31, 8 * reg}, 8);
    for (int i = 0; i < 8; i++) em_load_fp(e, i, (EmMem){31, 8 * (SAVED + i)}, 8);
    for (int i = 0; i < SAVED; i++) em_load(e, i, (EmMem){31, 8 * i}, 8);
    em_adjust_sp(e, ROOM, false);
    return em_ok(e);
}

/* What a type is made of, in the order that its accessor expects, at sp + WORDS. */
static bool put_words(EmFn *e, const Substs *subs, bool types, uint32_t *count) {
    *count = (types ? subs->sig->param_count : 0) + subs->sig->conf_count;
    if (WORDS + 8 * *count > ROOM) return missing(e, "a type with many parameters");
    uint32_t n = 0;
    for (uint32_t i = 0; types && i < subs->sig->param_count; i++, n++) {
        if (!em_metadata(e, 9, subs->types[i])) return false;
        em_store(e, 9, (EmMem){31, WORDS + 8 * (int)n}, 8);
    }
    for (uint32_t i = 0; i < subs->sig->conf_count; i++, n++) {
        if (!em_witness_table(e, 9, subs->confs[i])) return false;
        em_store(e, 9, (EmMem){31, WORDS + 8 * (int)n}, 8);
    }
    return em_ok(e);
}

/* ---- What only a witness table knows ---- */

static bool find_requirement(EmFn *e, const Dcl *proto, DclReqKind kind, const Dcl *decl, const Ty *subject, const Dcl *of, uint32_t *at) {
    const DclReq *all;
    uint32_t count;
    if (!dcl_requirements(e->cx, proto, &all, &count)) return false;
    for (*at = 0; *at < count; ++*at) {
        const DclReq *q = &all[*at];
        if (q->kind == kind && (!decl || q->decl == decl) && (!subject || q->subject == subject) && (!of || q->proto == of)) return true;
    }
    return false;
}

static const char *requirement_base(EmFn *e, const Dcl *proto) {
    const char *name = sym_protocol(e->cx, proto);
    return name ? one_printf(e->cx->arena, "%.*sTL", (int)strlen(name) - 2, name) : NULL;
}

/* The table of `type: proto` to `reg`, from a table for a protocol that inherits `proto`. */
static bool inherited_table(EmFn *e, int reg, const Ty *type, const Dcl *proto, bool *found) {
    const GenSig *sig = e->f->generics;
    uint32_t at;
    if (!em_lookup_generic(e, reg, ABI_ARG_WITNESS, type, proto, found) || *found) return em_ok(e);
    for (uint32_t i = 0; sig && i < sig->req_count; i++) {
        const GenReq *q = &sig->reqs[i];
        if (q->kind != GEN_CONFORMS || q->subject != type || !find_requirement(e, q->proto, DCL_REQ_BASE, NULL, NULL, proto, &at)) continue;
        if (!em_lookup_generic(e, reg, ABI_ARG_WITNESS, type, q->proto, found)) return false;
        if (*found) em_load(e, reg, (EmMem){(uint8_t)reg, 8 * (1 + (int)at)}, 8);
        return em_ok(e);
    }
    return em_ok(e);
}

/* (request, table, type, requirements, associated type) -> metadata */
static bool associated_metadata(EmFn *e, int reg, const Ty *type) {
    const Dcl *assoc = type->as.assoc.assoc, *proto = assoc->parent;
    const DclReq *all;
    uint32_t at, count;
    bool found;
    if (!find_requirement(e, proto, DCL_REQ_ASSOC_TYPE, assoc, NULL, NULL, &at) || !dcl_requirements(e->cx, proto, &all, &count))
        return missing(e, "an associated type");
    begin_call(e);
    if (!inherited_table(e, 12, type->as.assoc.base, proto, &found) || !found || !em_metadata(e, 2, type->as.assoc.base))
        return missing(e, "a table for an associated type");
    em_word(e, 0xAA0C03E1u);                           /* mov x1, x12 */
    em_symbol(e, 3, requirement_base(e, proto), false);
    em_symbol(e, 4, sym_requirement(e->cx, proto, &all[at]), false);
    em_const(e, 0, 0);
    return end_call(e, "swift_getAssociatedTypeWitness", reg);
}

/* (table, type, associated type, requirements, conformance) -> table */
static bool associated_table(EmFn *e, int reg, const Conf *conf) {
    const Ty *type = conf->type;
    const Dcl *proto = type->as.assoc.assoc->parent;
    const DclReq *all;
    uint32_t at = 0, count;
    bool found;
    if (!dcl_requirements(e->cx, proto, &all, &count)) return missing(e, "a protocol");
    while (at < count && !(all[at].kind == DCL_REQ_ASSOC_CONF && all[at].proto == conf->proto &&
                           ty_is(all[at].subject, TY_ASSOC) && all[at].subject->as.assoc.assoc == type->as.assoc.assoc)) at++;
    if (at == count) return missing(e, "a conformance of an associated type");
    begin_call(e);
    if (!inherited_table(e, 12, type->as.assoc.base, proto, &found) || !found || !em_metadata(e, 2, type) || !em_metadata(e, 1, type->as.assoc.base))
        return missing(e, "a table for an associated type");
    em_word(e, 0xAA0C03E0u);                           /* mov x0, x12 */
    em_symbol(e, 3, requirement_base(e, proto), false);
    em_symbol(e, 4, sym_requirement(e->cx, proto, &all[at]), false);
    return end_call(e, "swift_getAssociatedConformanceWitness", reg);
}

bool em_metadata(EmFn *e, int reg, const Ty *type) {
    bool found;
    const bool ok = em_lookup_generic(e, reg, ABI_ARG_METADATA, type, NULL, &found);
    if (found) return ok;
    if (ty_is(type, TY_ASSOC)) return associated_metadata(e, reg, type);
    const RtDecl *d = ty_is(type, TY_NOMINAL) ? sym_rt_decl(e->cx, type->as.nominal.decl) : NULL;
    const Substs *subs = d ? ty_nominal_substs(e->cx, type, e->f->generics) : NULL;
    const char *symbol = d ? rt_symbol(e->em->rt, d, subs ? RT_SYM_ACCESSOR : RT_SYM_METADATA) : NULL;
    if (!symbol) return missing(e, "metadata of a type that has no name");
    symbol++;                                          /* the records spell names as the object file does */
    uint32_t count;
    if (!subs) {
        em_symbol(e, reg, symbol, false);
        return em_ok(e);
    }
    begin_call(e);
    if (!put_words(e, subs, true, &count)) return false;
    if (count > IN_REGISTERS) em_lea(e, 1, (EmMem){31, WORDS});
    else for (uint32_t i = 0; i < count; i++) em_load(e, 1 + (int)i, (EmMem){31, WORDS + 8 * (int)i}, 8);
    em_const(e, 0, 0);
    return end_call(e, symbol, reg);
}

bool em_witness_table(EmFn *e, int reg, const Conf *conf) {
    bool found;
    const bool ok = em_lookup_generic(e, reg, ABI_ARG_WITNESS, conf->type, conf->proto, &found);
    if (found) return ok;
    if (conf->kind == CONF_ABSTRACT && ty_is(conf->type, TY_ASSOC)) return associated_table(e, reg, conf);
    if (conf->kind == CONF_ABSTRACT && (!inherited_table(e, reg, conf->type, conf->proto, &found) || found)) return em_ok(e);
    if (conf->kind == CONF_INHERITED) return em_witness_table(e, reg, conf->base);
    if (conf->kind != CONF_CONCRETE) return missing(e, "a witness table that nothing states");
    uint32_t count;
    const char *table = conf->subs ? NULL : sym_witness_table(e->cx, conf->stated);
    if (table) {
        em_symbol(e, reg, table, false);
        return em_ok(e);
    }
    begin_call(e);
    if ((conf->subs && !put_words(e, conf->subs, false, &count)) || !em_metadata(e, 1, conf->type)) return false;
    em_symbol(e, 0, sym_conformance(e->cx, conf->stated), false);
    em_lea(e, 2, (EmMem){31, WORDS});
    return end_call(e, "swift_getWitnessTable", reg);
}

bool em_metatype(EmFn *e, int reg, const Ty *metatype) {
    return metatype->meta == TY_META_THIN || em_metadata(e, reg, metatype->as.inner);
}

/* The value witnesses are in front of the metadata: size at 64, flags with the alignment at 80. */
bool em_size_align(EmFn *e, int size, int align, const Ty *type) {
    if (!em_metadata(e, 11, type)) return false;
    em_load(e, 11, (EmMem){11, -8}, 8);
    em_load(e, size, (EmMem){11, 64}, 8);
    em_load(e, align, (EmMem){11, 80}, 1);
    em_word(e, 0x91000400u | (uint32_t)align << 5 | (uint32_t)align);
    return em_ok(e);
}
