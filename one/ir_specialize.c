/* Module-local specialization identities. Hashes select buckets only. */
#include "ir_specialize.h"
#include "ir_opt_inlinable.h"
#include "sym.h"
#include "tl.h"

#include <string.h>

typedef struct SpecEntry {
    IrSpecKey key;
    IrFunc *clone;
    struct SpecEntry *next;
} SpecEntry;

enum { SPEC_BUCKETS = 256 };

/* Some library conformances use a protocol extension with no member
 * declaration on the type. Restrict that lookup to an unambiguous body in
 * the same image, on a frozen value type with a fixed conformance. */
bool ir_spec_witness(IrModule *m, const Conf *self, const Dcl *requirement, DclWitness *out) {
    if (!self || self->kind != CONF_CONCRETE || !self->stated || !requirement) return false;
    const DclConf *conf = self->stated;
    if (conf->iso.kind != DCL_ISO_NONE || conf->preconcurrency || conf->unavailable) return false;
    if (dcl_witness(m->cx, conf, requirement, out)) {
        const Dcl *d = out->decl;
        if (d && d->kind == DCL_ACCESSOR && d->acc == DCL_READ &&
            (d->flags & DCL_F_IMPLICIT) && d->parent)
            out->decl = dcl_accessor(m->cx, d->parent, DCL_GET);
        return out->decl != NULL;
    }
    const Dcl *type = conf->type;
    if (!ir_opt_module_mode(m->cx) || !type || !type->image || !conf->where ||
        type->image != conf->where->image || type->image != requirement->image ||
        (type->kind != DCL_STRUCT && type->kind != DCL_ENUM) || conf->retroactive ||
        !(type->flags & DCL_F_FROZEN) || (type->flags & DCL_F_RESILIENT)) return false;
    return dcl_inline_default(m->cx, conf, requirement, out) && out->decl && out->is_default &&
           out->decl->image == type->image &&
           (out->decl->flags & (DCL_F_INLINABLE | DCL_F_TRANSPARENT)) &&
           !(out->decl->flags & (DCL_F_DYNAMIC | DCL_F_UNAVAILABLE));
}

struct IrSpecCache {
    SpecEntry *buckets[SPEC_BUCKETS];
    ONE_VEC(const SpecEntry *) fields;
    uint32_t count, cost, serial;
    uint32_t scanned;
    ONE_VEC(const Conf *) hints;
};

const IrGlobal *ir_spec_field_source(const IrFunc *f, uint32_t *parameter) {
    const struct IrSpecCache *cache = f->module->specializations;
    if (!f->spec_origin || !cache) return NULL;
    for (uint32_t i = 0; i < cache->fields.count; ++i) {
        const SpecEntry *e = cache->fields.items[i];
        if (e->clone != f) continue;
        *parameter = e->key.parameter;
        return e->key.global;
    }
    return NULL;
}

/* Predict at most one local generic receiver per protocol. This is a code
 * size heuristic, never proof of the dynamic type of a particular value. */
const Conf *ir_spec_witness_hint(IrModule *m, const Dcl *proto) {
    if (!proto || proto->image) return NULL;
    if (!m->specializations) m->specializations = ONE_NEW(m->cx->arena, struct IrSpecCache);
    struct IrSpecCache *cache = m->specializations;
    while (cache->scanned < m->funcs.count && cache->hints.count < 64) {
        const IrFunc *f = m->funcs.items[cache->scanned++];
        if (f->refused || f->is_declaration || f->inlinable_ext || f->template_helper) continue;
        for (uint32_t b = 0; b < f->blocks.count; b++) {
            for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
                if (i->op != IR_INIT_EXISTENTIAL_ADDR_OP || i->at.conf_count != 1 || !i->at.confs ||
                    i->at.ty != i->at.ty2 || !ty_is(i->at.ty, TY_NOMINAL) ||
                    !i->at.ty->as.nominal.arg_count || ty_is_dependent(i->at.ty)) continue;
                const Conf *c = i->at.confs[0];
                if (!c || c->kind != CONF_CONCRETE || c->type != i->at.ty || !c->proto || c->proto->image ||
                    !c->stated || c->stated->type != ty_decl(c->type) || c->stated->type->image ||
                    c->stated->type->kind != DCL_STRUCT || c->stated->conditional ||
                    c->stated->retroactive || c->stated->implied) continue;
                uint32_t h = 0;
                while (h < cache->hints.count && cache->hints.items[h] != c) h++;
                if (h == cache->hints.count && h < 64)
                    *ONE_PUSH(m->cx->arena, &cache->hints) = c;
            }
        }
    }
    const Conf *candidate = NULL;
    for (uint32_t h = 0; h < cache->hints.count; h++) {
        const Conf *c = cache->hints.items[h];
        if (c->proto != proto) continue;
        if (candidate) return NULL;
        candidate = c;
    }
    return candidate;
}

static uint32_t bucket(const IrSpecKey *k) {
    uint32_t h = k->origin->id * 16777619u + k->kind;
    if (k->subs) h = h * 16777619u + k->subs->id;
    if (k->conf) h = h * 16777619u + k->conf->id;
    if (k->closure) h = h * 16777619u + k->closure->id;
    if (k->global) h = h * 16777619u + k->global->id;
    for (uint32_t i = 0; i < k->capture_count; i++)
        h = h * 16777619u + (uint32_t)k->captures[i].number;
    return (h ^ (h >> 16)) % SPEC_BUCKETS;
}

static bool equal(const IrSpecKey *a, const IrSpecKey *b) {
    if (a->origin != b->origin || a->kind != b->kind || a->subs != b->subs ||
        a->nothrow != b->nothrow || a->concrete != b->concrete || a->conf != b->conf ||
        a->parameter != b->parameter || a->closure != b->closure || a->on_stack != b->on_stack ||
        a->global != b->global || a->capture_count != b->capture_count || a->modes != b->modes)
        return false;
    for (uint32_t i = 0; i < a->capture_count; i++) {
        const IrSpecCapture *x = &a->captures[i], *y = &b->captures[i];
        if (x->ty != y->ty || x->conv != y->conv || x->literal != y->literal) return false;
        if (x->literal && (x->op != y->op || x->number != y->number ||
            x->index != y->index || x->flags != y->flags || x->text.len != y->text.len ||
            (x->text.len && memcmp(x->text.ptr, y->text.ptr, x->text.len)))) return false;
    }
    return true;
}

IrFunc *ir_spec_lookup(const IrModule *m, const IrSpecKey *key) {
    const struct IrSpecCache *cache = m->specializations;
    if (!cache || key->capture_count > IR_SPEC_MAX_CAPTURES) return NULL;
    for (const SpecEntry *e = cache->buckets[bucket(key)]; e; e = e->next)
        if (equal(key, &e->key)) return e->clone;
    return NULL;
}

IrFunc *ir_spec_create(IrModule *m, const IrSpecKey *key, const IrSig *sig, uint32_t cost) {
    OneCx *cx = m->cx;
    const IrFunc *orig = key->origin;
    if (m->specs_closed || !orig || orig->module != m || !sig || sig->generics ||
        key->capture_count > IR_SPEC_MAX_CAPTURES || ir_spec_lookup(m, key)) return NULL;
    uint32_t depth = 0;
    for (const IrFunc *p = orig; p; p = p->spec_origin)
        if (++depth > 8) return NULL;
    if (!m->specializations) m->specializations = ONE_NEW(cx->arena, struct IrSpecCache);
    struct IrSpecCache *cache = m->specializations;
    const bool small = cx->options->optimize == ONE_LEVEL_SIZE;
    const uint32_t limit = small ? 32u : ir_opt_module_mode(cx) ? 768u : 128u;
    if (cache->count >= limit || cost > limit * 128u - cache->cost) return NULL;

    static const char *const names[] = {"g", "e", "cl", "fso", "ca", "bound", "field"};
    const char *symbol;
    do {
        symbol = one_printf(cx->arena, "%s__ipo_%s_%u", orig->symbol, names[key->kind], ++cache->serial);
    } while (ir_find_func(m, symbol) || ir_find_global(m, symbol));
    IrFunc *clone = ir_func(m, symbol, IR_PRIVATE, sig, orig->decl);
    if (!clone) return NULL;
    clone->spec_origin = orig;
    clone->entry = orig->entry;
    clone->file = orig->file;
    clone->loc = orig->loc;
    clone->end = orig->end;
    clone->is_transparent = orig->is_transparent;
    clone->is_declaration = false;
    clone->stage = IR_CANONICAL;
    const uint32_t at = bucket(key);
    SpecEntry *entry = ONE_NEW(cx->arena, SpecEntry);
    *entry = (SpecEntry){.key = *key, .clone = clone, .next = cache->buckets[at]};
    cache->buckets[at] = entry;
    if (key->kind == IR_SPEC_FIELD) *ONE_PUSH(cx->arena, &cache->fields) = entry;
    cache->count++;
    cache->cost += cost;
    return clone;
}

static bool plain_unary(const IrSig *sig) {
    if (!sig || sig->async || sig->error || sig->coro != IR_CORO_NONE || sig->generics ||
        sig->erased_iso || sig->caller_iso || sig->param_count != 1 || sig->result_count != 1) return false;
    return !sig->params[0].isolated && !sig->params[0].sending &&
           !sig->results[0].isolated && !sig->results[0].sending;
}

/* A consuming requirement can be satisfied by a borrowing implementation.
 * The call owns a private input, even though the concrete method does not
 * consume it. Perform the same take, call, initialization and release as
 * the witness thunk before deciding whether a clone still needs dispatch. */
static void consuming_witness(IrModule *m, IrInst *call, IrInst *wm) {
    OneCx *cx = m->cx;
    if (wm->at.conf_count != 1 || !wm->at.confs || !wm->at.decl ||
        !wm->at.sig || wm->at.sig->rep != IR_REP_WITNESS || call->at.sig || call->at.flags ||
        !call->at.subs || !call->at.subs->sig || wm->at.sig->generics != call->at.subs->sig ||
        call->at.subs->sig->param_count != 1 || call->at.subs->types[0] != wm->at.ty ||
        call->result_count || call->operand_count != 3) return;
    const Conf *self = wm->at.confs[0];
    const Ty *ty = wm->at.ty;
    if (!self || self->kind != CONF_CONCRETE || self->type != ty || self->proto != wm->at.sig->witness_proto ||
        !ty_is(ty, TY_NOMINAL) || ty_is_dependent(ty) || ty_decl(ty)->image ||
        (ty_decl(ty)->kind != DCL_STRUCT && ty_decl(ty)->kind != DCL_ENUM)) return;
    for (uint32_t k = 0; k < call->at.subs->sig->conf_count; ++k) {
        const Conf *c = call->at.subs->confs[k];
        if (!c || (c->proto == self->proto && c->type == ty && c != self)) return;
    }
    IrValue *out = call->operands[1], *in = call->operands[2];
    if (!out->is_addr || !in->is_addr || in->ty != ty || ty_is_dependent(out->ty)) return;
    const IrSig *req = ir_sig_subst(cx, wm->at.sig, call->at.subs, NULL);
    if (!plain_unary(req) || req->params[0].ty != ty || req->params[0].conv != IR_INDIRECT_IN ||
        req->results[0].ty != out->ty || req->results[0].conv != IR_INDIRECT_OUT) return;
    DclWitness w = {0};
    const Substs *subs;
    if (!ir_spec_witness(m, self, wm->at.decl, &w) || w.is_default || w.decl->kind != DCL_FUNC ||
        (w.decl->flags & (DCL_F_DYNAMIC | DCL_F_UNAVAILABLE)) ||
        dcl_isolation(cx, wm->at.decl).kind != DCL_ISO_NONE || dcl_isolation(cx, w.decl).kind != DCL_ISO_NONE ||
        !ty_witness_substs(cx, self, &w, call->at.subs, &subs)) return;
    const char *name = sym_func(cx, (TlFuncRef){.decl = w.decl});
    IrFunc *fn = name ? ir_find_func(m, name) : NULL;
    if (!fn || fn->decl != w.decl || fn->entry != TL_ENTRY_SELF || fn->spec_origin || fn->is_declaration ||
        fn->is_dynamic_replaceable || fn->is_thunk || fn->refused || fn->context || fn->file_bound ||
        fn->stage != IR_CANONICAL || !fn->sig || fn->sig->rep != IR_REP_METHOD ||
        fn->sig->generics != (subs ? subs->sig : NULL)) return;
    const IrSig *sig = ir_sig_subst(cx, fn->sig, subs, NULL);
    if (!plain_unary(sig) || sig->params[0].ty != ty || sig->results[0].ty != out->ty || in == out)
        return;
    const bool by_addr = sig->params[0].conv == IR_INDIRECT_IN_GUARANTEED;
    const bool result_addr = sig->results[0].conv == IR_INDIRECT_OUT;
    if (!by_addr && sig->params[0].conv != IR_IN_GUARANTEED) return;
    if (!result_addr && sig->results[0].conv != IR_OUT_OWNED && sig->results[0].conv != IR_OUT_TRIVIAL)
        return;
    TlClass cls = tl_class(cx, ty, NULL);
    if (!cls.known || cls.trivial || (!by_addr && cls.address_only) || !cls.copyable) return;
    IrValue *value = in;
    if (!by_addr)
        value = ir_insert_before(call, IR_LOAD_OP, &in, 1,
                                 &(IrAttrs){.flags = IR_F_TAKE}, NULL, 0)->results[0];
    IrValue *args[3];
    uint32_t count = 0;
    args[count++] = ir_insert_before(call, IR_FUNCTION_REF_OP, NULL, 0,
                                     &(IrAttrs){.func = fn}, NULL, 0)->results[0];
    if (result_addr) args[count++] = out;
    args[count++] = value;
    IrInst *direct = ir_insert_before(call, IR_APPLY_OP, args, count, &(IrAttrs){.subs = subs}, NULL, 0);
    if (!result_addr) {
        uint32_t flags = sig->results[0].conv == IR_OUT_TRIVIAL ? IR_F_TRIVIAL : IR_F_INIT;
        ir_insert_before(call, IR_STORE_OP, (IrValue *[]){direct->results[0], out}, 2,
                         &(IrAttrs){.flags = flags}, NULL, 0);
    }
    ir_insert_before(call, by_addr ? IR_DESTROY_ADDR_OP : IR_DESTROY_VALUE_OP, &value, 1, NULL, NULL, 0);
    ir_remove(call);
    if (!wm->results[0]->uses) ir_remove(wm);
}

static void resolve_consuming_witnesses(IrModule *m, IrFunc *clone) {
    if (!ir_opt_module_mode(m->cx) || m->cx->options->optimize != ONE_LEVEL_SPEED ||
        m->cx->options->debug_variables || clone->generics) return;
    for (uint32_t k = 0; k < clone->blocks.count; ++k) {
        for (IrInst *i = clone->blocks.items[k]->first, *next; i; i = next) {
            next = i->next;
            if (i->op != IR_APPLY_OP) continue;
            IrInst *wm = i->operands[0]->def;
            if (wm && wm->op == IR_WITNESS_METHOD_OP) consuming_witness(m, i, wm);
        }
    }
}

IrFunc *ir_spec_finish(IrModule *m, IrFunc *clone, uint32_t mark, bool built) {
    if (built && clone && !clone->refused && one_clean_since(m->cx, mark)) {
        resolve_consuming_witnesses(m, clone);
        ir_preds(clone);
        if (ir_verify_func(m, clone) && one_clean_since(m->cx, mark)) return clone;
    }
    /* The original call is still intact. No incomplete body may reach the
     * worklist, object writer or a subsequent specialization request. */
    if (clone) {
        clone->blocks.count = 0;
        clone->refused = true;
        clone->is_declaration = true;
    }
    m->cx->refusals.count = mark;
    return NULL;
}
