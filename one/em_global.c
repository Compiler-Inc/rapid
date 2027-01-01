/*
 * em_global.c: global variables whose size only the running program knows, as those of a type that a library may change.
 * The storage is three words. The value is in them if it fits, as the flags of its type say; else the first word points to
 * the memory that the initializer has allocated. Each file that reaches the variable decides that in the same way.
 */
#include "em_value.h"

/* w10: the flags of the value functions of `meta`, whose table is left in x8. Goes to `label` if the value is inline. */
static void jump_if_inline(EmFn *e, int meta, int label) {
    em_load(e, 8, (EmMem){(uint8_t)meta, EV_VWT}, 8);
    em_load(e, 10, (EmMem){8, EV_VW_FLAGS}, 4);
    em_jump_bit(e, 10, EV_NOT_INLINE_BIT, true, label);
}

bool em_global_allocate(EmFn *e, const IrGlobal *g) {
    int done = em_label(e);
    if (!ev_metadata(e, 0, g->ty)) return false;
    jump_if_inline(e, 0, done);
    em_load(e, 0, (EmMem){8, EV_VW_SIZE}, 8);
    em_word(e, 0x92401D41u);                       /* and x1, x10, #0xff: the alignment mask */
    em_runtime(e, "swift_slowAlloc");
    if (!g->is_declaration && g->symbol && *g->symbol) {
        const char *name = one_printf(e->cx->scratch, "_%s", g->symbol);
        int text = e->em->cg->secs.text;
        me_emit_adrp(e->em->me, text, 9, name);
        me_emit_str_pageoff64(e->em->me, text, 0, 9, name);
    } else {
        em_symbol(e, 9, g->symbol, !g->is_declaration);
        em_store(e, 0, (EmMem){9, 0}, 8);
    }
    em_place(e, done);
    return em_ok(e);
}

bool em_global_project(EmFn *e, const IrGlobal *g) {
    int done = em_label(e);
    if (!ev_metadata(e, 0, g->ty)) return false;
    em_symbol(e, 9, g->symbol, !g->is_declaration);
    jump_if_inline(e, 0, done);
    em_load(e, 9, (EmMem){9, 0}, 8);
    em_place(e, done);
    return em_ok(e);
}
