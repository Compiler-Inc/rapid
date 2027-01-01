/*
 * stand_in_dcl.h: a simple reading of the lists of dcl.h for modules from source, as long as dcl_*.c does not have them.
 * All of it is weak: what dcl_*.c defines is taken instead. To be deleted then.
 */
#ifndef RAPIDC_P14_STAND_IN_DCL_H
#define RAPIDC_P14_STAND_IN_DCL_H

#include "dcl_in.h"

#define STAND_IN __attribute__((weak))
#define MOST_CONFORMANCES 64

static bool si_pick(OneCx *cx, const Dcl *type, DclList *out, DclKind kind) {
    DclList members;
    DclVec found = {0};
    if (!dcl_members(cx, type, &members)) return false;
    for (uint32_t i = 0; i < members.count; i++) {
        const Dcl *d = members.items[i];
        DclStorage st;
        if (d->kind != kind || (d->flags & DCL_F_STATIC)) continue;
        if (kind == DCL_VAR && (!dcl_storage(cx, d, &st) || !st.stored)) continue;
        *ONE_PUSH(cx->module->arena, &found) = d;
    }
    out->items = found.items;
    out->count = found.count;
    return true;
}

STAND_IN bool dcl_fields(OneCx *cx, const Dcl *type, DclList *out) { return si_pick(cx, type, out, DCL_VAR); }
STAND_IN bool dcl_cases(OneCx *cx, const Dcl *type, DclList *out) { return si_pick(cx, type, out, DCL_CASE); }

/* ---- Conformances ---- */

typedef struct SiConfs {
    const Dcl *type;
    const DclConf *items[MOST_CONFORMANCES];
    uint32_t count;
    bool complete;
    struct SiConfs *next;
} SiConfs;
static struct { const OneModule *module; SiConfs *first; } si_known;

static bool si_add_stated(OneCx *cx, SiConfs *c, const Dcl *where) {
    const DclVec *direct;
    const Ty *superclass;
    DclVec protos = {0};
    if (!dcl_heritage(cx, where, &direct, &superclass) || !dcl_protocol_closure(cx, direct, &protos)) return false;
    for (uint32_t i = 0; i < protos.count; i++) {
        bool have = false;
        for (uint32_t k = 0; k < c->count; k++) have |= c->items[k]->proto == protos.items[i];
        if (have) continue;
        if (c->count == MOST_CONFORMANCES) return false;
        DclConf *made = ONE_NEW(cx->module->arena, DclConf);
        const GenSig *own;
        *made = (DclConf){.type = c->type, .proto = protos.items[i], .where = where};
        if (!dcl_sig(cx, where, &made->sig) || !dcl_sig(cx, c->type, &own)) return false;
        made->conditional = own != made->sig;
        c->items[c->count++] = made;
    }
    return true;
}

static SiConfs *si_confs(OneCx *cx, const Dcl *type) {
    if (si_known.module != cx->module) {
        si_known.module = cx->module;
        si_known.first = NULL;
    }
    for (SiConfs *c = si_known.first; c; c = c->next) if (c->type == type) return c;
    SiConfs *c = ONE_NEW(cx->module->arena, SiConfs);
    c->type = type;
    c->next = si_known.first;
    si_known.first = c;
    dcl_settle(cx);
    c->complete = si_add_stated(cx, c, type);
    const DclBody *body = dcl_body_of(cx, type);
    for (uint32_t i = 0; body && i < body->extensions.count; i++) c->complete &= si_add_stated(cx, c, body->extensions.items[i]);
    return c;
}

STAND_IN bool dcl_conformances(OneCx *cx, const Dcl *type, const DclConf *const **out, uint32_t *count) {
    SiConfs *c = si_confs(cx, type);
    *out = c->items;
    *count = c->count;
    return c->complete;
}

STAND_IN bool dcl_find_conformance(OneCx *cx, const Dcl *type, const Dcl *proto, const DclConf **out) {
    SiConfs *c = si_confs(cx, type);
    *out = NULL;
    for (uint32_t i = 0; i < c->count && !*out; i++) if (c->items[i]->proto == proto) *out = c->items[i];
    return *out || c->complete;
}

/* ---- Requirements, slots and what overrides what ---- */

STAND_IN bool dcl_overridden(OneCx *cx, const Dcl *d, const Dcl **out) {
    const Dcl *entity = d->kind == DCL_ACCESSOR ? d->parent : d, *type = entity->parent;
    bool known = true;
    *out = NULL;
    if (!entity->ast || !type || (type->kind != DCL_CLASS && type->kind != DCL_ACTOR)) return true;
    *out = dcl_override_base(cx, entity, &known);
    if (*out && d->kind == DCL_ACCESSOR) *out = dcl_accessor(cx, *out, d->acc);
    return known;
}

static bool si_functions(OneCx *cx, const Dcl *type, DclVec *out) {
    DclList members;
    if (!dcl_members(cx, type, &members)) return false;
    for (uint32_t i = 0; i < members.count; i++) {
        const Dcl *d = members.items[i];
        DclStorage st;
        if (d->kind == DCL_FUNC || d->kind == DCL_INIT) *ONE_PUSH(cx->module->arena, out) = d;
        if ((d->kind != DCL_VAR && d->kind != DCL_SUBSCRIPT) || !dcl_storage(cx, d, &st)) continue;
        for (uint32_t acc = 0; acc < DCL_ACC_COUNT; acc++) {
            const Dcl *a = (st.entry_points >> acc) & 1u ? dcl_accessor(cx, d, (DclAcc)acc) : NULL;
            if (a) *ONE_PUSH(cx->module->arena, out) = a;
        }
    }
    return true;
}

STAND_IN bool dcl_requirements(OneCx *cx, const Dcl *proto, const DclReq **out, uint32_t *count) {
    DclVec funcs = {0};
    if (!si_functions(cx, proto, &funcs)) return false;
    DclReq *reqs = ONE_NEW_N(cx->module->arena, DclReq, funcs.count + 1u);
    for (uint32_t i = 0; i < funcs.count; i++) reqs[i] = (DclReq){.kind = DCL_REQ_FUNC, .decl = funcs.items[i]};
    *out = reqs;
    *count = funcs.count;
    return true;
}

STAND_IN bool dcl_vtable(OneCx *cx, const Dcl *cls, const DclSlot **out, uint32_t *count) {
    DclVec funcs = {0};
    if (!si_functions(cx, cls, &funcs)) return false;
    DclSlot *slots = ONE_NEW_N(cx->module->arena, DclSlot, funcs.count + 1u);
    *count = 0;
    for (uint32_t i = 0; i < funcs.count; i++) {
        const Dcl *d = funcs.items[i], *base = d, *up;
        while (dcl_overridden(cx, base, &up) && up) base = up;
        if (base == d && ((d->kind == DCL_ACCESSOR ? d->parent : d)->flags & DCL_F_FINAL)) continue;
        slots[(*count)++] = (DclSlot){.func = d, .base = base, .owner = cls, .allocating = d->kind == DCL_INIT, .new_slot = base == d};
    }
    *out = slots;
    return true;
}

/* ---- Witnesses ---- */

static const Dcl *si_member_like(OneCx *cx, const Dcl *in, const Dcl *req) {
    DclList members;
    if (!dcl_members(cx, in, &members)) return NULL;
    for (uint32_t i = 0; i < members.count; i++) {
        const Dcl *d = members.items[i];
        bool type = req->kind == DCL_ASSOC && (d->kind == DCL_TYPEALIAS || dcl_is_type(d)) && sv_eq(d->name, req->name);
        if (type || (d != req && dcl_same_shape(cx, d, req))) return d;
    }
    return NULL;
}

static const Dcl *si_in_extensions(OneCx *cx, const Dcl *type, const Dcl *req) {
    const DclBody *body = dcl_body_of(cx, type);
    const Dcl *found = NULL;
    for (uint32_t i = 0; body && !found && i < body->extensions.count; i++) found = si_member_like(cx, body->extensions.items[i], req);
    return found;
}

STAND_IN bool dcl_witness(OneCx *cx, const DclConf *conf, const Dcl *requirement, DclWitness *out) {
    const Dcl *req = requirement->kind == DCL_ACCESSOR ? requirement->parent : requirement;
    *out = (DclWitness){.sig = conf->sig};
    for (const Dcl *type = conf->type; type && !out->decl;) {
        const Ty *superclass = NULL;
        out->decl = si_member_like(cx, type, req);
        if (!out->decl) out->decl = si_in_extensions(cx, type, req);
        type = type->kind == DCL_CLASS && dcl_superclass(cx, type, &superclass) && superclass ? ty_decl(superclass) : NULL;
    }
    const SiConfs *all = si_confs(cx, conf->type);
    for (uint32_t i = 0; !out->decl && i < all->count; i++) {
        out->decl = si_in_extensions(cx, all->items[i]->proto, req);
        out->is_default = out->decl != NULL;
    }
    return out->decl != NULL;
}

#endif /* RAPIDC_P14_STAND_IN_DCL_H */
