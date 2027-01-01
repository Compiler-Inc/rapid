/*
 * em_async_ops.c: executors. A reference to one is two words: the object, and either its witness table with flags or zero
 * for an actor that has its executor from the runtime. Two zeros are the generic executor.
 */
#include "em_value.h"

/* The witness table of the actor that a caller passes on (IrSig.caller_iso) carries flags in bits 60 and 61, and so may
 * every value that was made from it. */
static void clear_flags(EmFn *e, int reg) { em_word(e, 0x9242f400u | (uint32_t)reg << 5 | (uint32_t)reg); }

static bool is_executor(const Ty *t) { return ty_is(t, TY_BUILTIN) && sv_eq_cstr(t->as.builtin, "Executor"); }

static bool reaches(OneCx *cx, const Dcl *proto, const Dcl *actor, uint32_t depth) {
    if (proto == actor) return true;
    const DclReq *items;
    uint32_t count;
    if (depth > 64 || (proto->flags & DCL_F_RESILIENT) || !dcl_requirements(cx, proto, &items, &count)) return false;
    for (uint32_t k = 0; k < count; ++k)
        if (items[k].kind == DCL_REQ_BASE && items[k].proto && reaches(cx, items[k].proto, actor, depth + 1)) return true;
    return false;
}

/* The table for `proto` is in x1: follow the tables of base protocols to the executor requirement. */
static bool base_table(EmFn *e, const Dcl *proto, const Dcl *actor, uint32_t depth) {
    if (proto == actor) return true;
    const DclReq *items;
    uint32_t count;
    if (depth > 64 || (proto->flags & DCL_F_RESILIENT) || !dcl_requirements(e->cx, proto, &items, &count)) return false;
    for (uint32_t k = 0; k < count; ++k) {
        if (items[k].kind != DCL_REQ_BASE || !items[k].proto || !reaches(e->cx, items[k].proto, actor, depth + 1)) continue;
        em_load(e, 1, (EmMem){1, ((int64_t)k + 1) * 8}, 8);
        return base_table(e, items[k].proto, actor, depth + 1);
    }
    return false;
}

/* Actor and DistributedActor have distinct executor requirements. Use the getter of the protocol
 * whose witness table we pass, including when a local actor is opened behind a refined protocol. */
static const Dcl *executor_property(OneCx *cx, const Dcl *proto) {
    const Dcl *property = dcl_known(cx, DCL_K_ACTOR_EXECUTOR);
    if (!property || property->parent == proto) return property;
    DclList members;
    if (!dcl_lookup(cx, proto, property->name, &members)) return NULL;
    for (uint32_t i = 0; i < members.count; i++) {
        const Dcl *d = members.items[i];
        if (d->parent == proto && d->kind == DCL_VAR && !(d->flags & DCL_F_STATIC)) return d;
    }
    return NULL;
}

/* Put the witness table in x1 and select its matching dispatch entry. */
static const char *actor_executor(EmFn *e, const IrInst *i, const Ty *t, EmMem home) {
    static const DclKnown kinds[] = {DCL_K_ACTOR, DCL_K_DISTRIBUTED_ACTOR};
    const bool exist = ty_is(t, TY_EXIST);
    if (exist) {
        em_load(e, 1, em_at(home, 8), 8);
        clear_flags(e, 1);
    }
    for (size_t k = 0; k < sizeof kinds / sizeof *kinds; k++) {
        const Dcl *proto = dcl_known(e->cx, kinds[k]);
        if (!proto) continue;
        if (exist) {
            if (!t->as.exist.proto_count || !base_table(e, t->as.exist.protos[0], proto, 0)) continue;
        } else {
            const Conf *conf = NULL;
            if (ty_conforms(e->cx, t, proto, e->f->generics, &conf) != TY_YES || !conf) continue;
            AbiArg table = {.kind = ABI_ARG_WITNESS, .type = t, .conf = conf};
            if (!em_generic_argument(e, 1, &table)) return NULL;
        }
        const Dcl *property = executor_property(e->cx, proto);
        if (!property || dcl_introduced(e->cx, property) > e->cx->options->min_os) break;
        const Dcl *getter = dcl_accessor(e->cx, property, DCL_GET);
        if (getter) return rq_dispatch_thunk(e->cx, getter, false, i->loc);
        break;
    }
    em_refuse(e, ONE_WHY_UNKNOWN, ONE_CAP_ACTORS, i, "the executor requirement of the actor is not known");
    return NULL;
}

/* What a caller passes on is an `any Actor` or nil, with flags in its table. */
static const Ty *held_actor(EmFn *e, const Ty *t) {
    const Dcl *actor = ty_is(t, TY_BUILTIN) && sv_eq_cstr(t->as.builtin, "ImplicitActor") ? dcl_known(e->cx, DCL_K_ACTOR) : NULL;
    return actor ? ty_optional(e->cx, ty_exist(e->cx, &actor, 1, NULL, false, NULL, 0)) : t;
}

/* The executor of the actor into x0 and x1. */
static bool executor_of(EmFn *e, const IrInst *i) {
    const IrValue *v = i->operands[0];
    const Ty *held = held_actor(e, v->ty), *wrapped = ty_wrapped(e->cx, held), *t = wrapped ? wrapped : held;
    EmMem home = em_home(e, v);
    bool exist = ty_is(t, TY_EXIST), two = is_executor(t) || (exist && t->as.exist.proto_count);
    if (v->is_addr || ev_size(e, v) != (two ? 16u : 8u) || (exist && t->as.exist.proto_count > 1))
        return em_refuse(e, ONE_WHY_UNSUPPORTED, ONE_CAP_ACTORS, i, "executor of a value of this form");
    /* A class is the actor itself. The table beside it is that of the other protocol. */
    if (exist && t->as.exist.superclass) t = t->as.exist.superclass;
    em_load(e, 0, home, 8);
    if (is_executor(t)) {
        em_load(e, 1, em_at(home, 8), 8);
        return em_ok(e);
    }
    em_const(e, 1, 0);
    const Dcl *d = ty_decl(t);
    if (d && (d->flags & DCL_F_DEFAULT_ACTOR)) return em_ok(e);        /* nil is the generic one, too */
    int done = em_label(e);
    if (two || wrapped) em_jump_zero(e, 0, true, true, done);
    const char *entry = actor_executor(e, i, t, home);
    if (!entry) return false;
    EmMem table = em_scratch(e, 8, 8);
    em_store(e, 1, table, 8);
    em_load(e, 0, home, 8);
    em_runtime(e, "swift_getObjectType");
    em_load(e, 1, table, 8);
    em_load(e, 20, home, 8);
    em_runtime(e, entry);
    em_place(e, done);
    return em_ok(e);
}

bool em_op_hop_to_executor(EmFn *e, const IrInst *i) {
    AfFunc *f = em_async_frame(e);
    if (!f || !executor_of(e, i)) return false;
    EmMem pair = em_scratch(e, 16, 8);
    em_store(e, 0, pair, 8);
    em_store(e, 1, em_at(pair, 8), 8);
    return em_ok(e) && em_hop(e, pair);
}

bool em_op_extract_executor(EmFn *e, const IrInst *i) {
    if (ev_size(e, i->results[0]) != 16) return em_refuse(e, ONE_WHY_BUG, ONE_CAP_ACTORS, i, "an executor has two words");
    if (!executor_of(e, i)) return false;
    EmMem to = em_home(e, i->results[0]);
    em_store(e, 0, to, 8);
    em_store(e, 1, em_at(to, 8), 8);
    return em_ok(e);
}

/* It stands behind the header of the closure's context, where swiftc puts it first of all captures. */
bool em_op_function_extract_isolation(EmFn *e, const IrInst *i) {
    const IrValue *v = i->operands[0];
    if (!ty_is(v->ty, TY_LFUNC) || !v->ty->as.lfunc->erased_iso || ev_size(e, v) != 16 || ev_size(e, i->results[0]) != 16)
        return em_refuse(e, ONE_WHY_BUG, ONE_CAP_ISOLATION, i, "isolation of a function that carries none");
    em_load(e, 9, em_at(em_home(e, v), 8), 8);
    em_copy_bytes(e, em_home(e, i->results[0]), (EmMem){9, EV_OBJECT_HEADER}, 16);
    return em_ok(e);
}
