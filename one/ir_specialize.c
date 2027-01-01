/* Module-local specialization identities. Hashes select buckets only. */
#include "ir_specialize.h"
#include "ir_opt_inlinable.h"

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
    uint32_t count, cost, serial;
    uint32_t scanned;
    ONE_VEC(const Conf *) hints;
};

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
    for (uint32_t i = 0; i < k->capture_count; i++)
        h = h * 16777619u + (uint32_t)k->captures[i].number;
    return (h ^ (h >> 16)) % SPEC_BUCKETS;
}

static bool equal(const IrSpecKey *a, const IrSpecKey *b) {
    if (a->origin != b->origin || a->kind != b->kind || a->subs != b->subs ||
        a->nothrow != b->nothrow || a->concrete != b->concrete || a->conf != b->conf ||
        a->parameter != b->parameter || a->closure != b->closure || a->on_stack != b->on_stack ||
        a->capture_count != b->capture_count || a->modes != b->modes) return false;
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

    static const char *const names[] = {"g", "e", "cl", "fso", "ca"};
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
    cache->count++;
    cache->cost += cost;
    return clone;
}

IrFunc *ir_spec_finish(IrModule *m, IrFunc *clone, uint32_t mark, bool built) {
    if (built && clone && !clone->refused && one_clean_since(m->cx, mark)) {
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
