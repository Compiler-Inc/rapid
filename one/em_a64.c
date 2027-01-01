#include "em_internal.h"
#include "em_regcache.h"

bool em_object_error(OneCx *cx, const MeBuilder *me, SrcLoc loc) {
    const char *why = me_error(me);
    return one_refuse(cx, ONE_EMIT, ONE_WHY_BUG, ONE_CAP_BASE, loc,
                      "object emission failed: %s", why ? why : "invalid section or symbol");
}

bool em_define_symbol(EmModule *em, SrcLoc loc, const char *name, IrLinkage linkage,
                      int section, uint32_t align_p2, uint32_t *start) {
    MeBuilder *me = em->me;
    MeSec *s = me_section(me, section);
    if (!s || !me_ok(me)) return em_object_error(em->cx, me, loc);
    int old = me_find_sym(me, name);
    if (old >= 0 && me->syms[old].sec_idx >= 0)
        return one_refuse(em->cx, ONE_EMIT, ONE_WHY_BUG, ONE_CAP_BASE, loc,
                          "duplicate definition of %s", name);
    uint32_t before = (uint32_t)s->len;
    me_align(me, section, align_p2);
    if (!me_ok(me)) return em_object_error(em->cx, me, loc);
    *start = (uint32_t)s->len;
    if (*start != before && !em_range(em, (EmRange){
            .kind = EM_RANGE_PAD, .section = section, .start = before, .end = *start
        })) return false;
    bool weak = linkage == IR_PUBLIC_NON_ABI || linkage == IR_SHARED;
    bool hidden = weak || linkage == IR_HIDDEN;
    if (me_def_here(me, name, section, linkage != IR_PRIVATE, weak, hidden) < 0)
        return em_object_error(em->cx, me, loc);
    return true;
}

uint32_t em_pc(EmFn *e) {
    MeSec *section = me_section(e->em->me, e->em->cg->secs.text);
    if (!section || section->len > UINT32_MAX) {
        me_fail(e->em->me, "text section too large");
        return 0;
    }
    return (uint32_t)section->len;
}

void em_word(EmFn *e, uint32_t word) {
    if (em_ok(e)) {
        me_emit_u32(e->em->me, e->em->cg->secs.text, word);
        em_regcache_on_word(e, word);
    }
}

void em_adjust_sp(EmFn *e, uint32_t size, bool allocate) {
    /* Probe every page on the way down, even for a frame whose first
     * instruction touches only its far end. Restore from fp on return. */
    uint32_t op = allocate ? 0xd10003ffu : 0x910003ffu;
    if (e->state->memo) e->state->memo->depth += allocate ? size : 0u - size;
    e->state->sp_delta += allocate ? (int64_t)size : -(int64_t)size;
    while (size >= 4096) {
        em_word(e, op | 0x00400400u);
        if (allocate) em_word(e, 0xf90003ffu);
        size -= 4096;
    }
    if (size) em_word(e, op | (size << 10));
}

void em_symbol(EmFn *e, int reg, const char *symbol, bool here) {
    if (!symbol || !*symbol || reg < 0 || reg > 30 || reg == 18) {
        one_refuse(e->cx, ONE_EMIT, ONE_WHY_BUG, ONE_CAP_BASE, e->f->loc, "invalid symbol address");
        return;
    }
    const char *name = one_printf(e->cx->scratch, "_%s", symbol);
    int text = e->em->cg->secs.text;
    em_regcache_clobber_reg(e, reg);
    if (here) me_emit_adr_sym(e->em->me, text, reg, name);
    else cg_emit_got_load_x(e->em->me, text, reg, name);
    em_regcache_on_symbol(e, reg);
}

void em_runtime(EmFn *e, const char *function) {
    if (!function || !*function) {
        one_refuse(e->cx, ONE_EMIT, ONE_WHY_BUG, ONE_CAP_BASE, e->f->loc, "missing function symbol");
        return;
    }
    me_emit_bl(e->em->me, e->em->cg->secs.text, one_printf(e->cx->scratch, "_%s", function));
    em_regcache_clear(e);
}

/* The offset of a resilient class's own segment is a pointer-sized
 * integer in the image. Keep the original metadata in its argument
 * register, even when the word is used for a tail call. */
bool em_class_word(EmFn *e, int reg, int base, const RtDecl *owner,
                   const RtClassMembers *layout, uint32_t offset) {
    if (!owner || !layout || (offset & 7) || offset >= layout->end || layout->end - offset < 8)
        return false;
    if (!layout->fixed) {
        if (!layout->base || layout->base[0] != '_' || !layout->base[1]) return false;
        int tmp = base == 16 ? 17 : 16;
        em_symbol(e, tmp, layout->base + 1, owner->origin == RT_ORIGIN_FILE);
        em_load(e, tmp, (EmMem){(uint8_t)tmp, 0}, 8);
        em_word(e, 0x8b000000u | (uint32_t)tmp << 16 | (uint32_t)base << 5 | (uint32_t)tmp);
        base = tmp;
    }
    em_load(e, reg, (EmMem){(uint8_t)base, offset}, 8);
    return em_ok(e);
}
