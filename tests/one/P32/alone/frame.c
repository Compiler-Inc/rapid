#include "frame.h"

#include "cases.h"

#include <string.h>

enum { BASE = 19, MAX_LABELS = 64 };

static struct { int64_t at; } labels[MAX_LABELS];
static struct { size_t at; int label; uint32_t cond; } jumps[MAX_LABELS];
static int label_count, jump_count;

static int text(EmFn *e) { return me_sec(e->em->me, "__TEXT", "__text", 2, S_ATTR_PURE_INSTRUCTIONS | S_ATTR_SOME_INSTRUCTIONS); }
static size_t here(EmFn *e) { return e->em->me->secs[text(e)].len; }
static void put(EmFn *e, uint32_t word) { me_emit_u32(e->em->me, text(e), word); }

void frame_open(EmFn *e, const char *symbol) {
    me_def_here(e->em->me, symbol, text(e), true, false, false);
    put(e, 0xA9BE7BFDu);                 /* stp x29, x30, [sp, #-32]! */
    put(e, 0xF9000BF3u);                 /* str x19, [sp, #16] */
    put(e, me_mov_x(BASE, 0));
    label_count = jump_count = 0;
    for (int reg = 0; reg < 18; reg++)   /* nothing may count on what a register holds */
        em_const(e, reg, 0xBAD0BAD0BAD00000u + (uint64_t)reg);
}

void frame_close(EmFn *e) {
    for (int k = 0; k < jump_count; k++)
        me_patch_bcond(e->em->me, text(e), jumps[k].at, (size_t)labels[jumps[k].label].at);
    put(e, 0xF9400BF3u);                 /* ldr x19, [sp, #16] */
    put(e, 0xA8C27BFDu);                 /* ldp x29, x30, [sp], #32 */
    put(e, 0xD65F03C0u);
}

EmMem em_home(EmFn *e, const IrValue *v) { (void)e; return (EmMem){.base = BASE, .offset = (int64_t)v->id * SLOT}; }
EmMem em_scratch(EmFn *e, uint32_t size, uint32_t align) {
    (void)e; (void)size; (void)align;
    return (EmMem){.base = BASE, .offset = 7 * SLOT};
}
bool em_ok(const EmFn *e) { return !e->cx->refusals.count; }
int em_label(EmFn *e) { (void)e; return label_count++; }
void em_place(EmFn *e, int label) { labels[label].at = (int64_t)here(e); }
void em_jump_cond(EmFn *e, uint32_t cond, int label) {
    jumps[jump_count].label = label;
    jumps[jump_count++].at = me_emit_bcond_ph(e->em->me, text(e), cond);
}

void em_lea(EmFn *e, int reg, EmMem mem) {
    me_emit_mov_imm64(e->em->me, text(e), 17, (uint64_t)mem.offset);
    put(e, 0x8B000000u | 17u << 16 | (uint32_t)mem.base << 5 | (uint32_t)reg);
}

/* The four sizes are in the top two bits; opc and the register file in the others. */
static void access(EmFn *e, uint32_t op, int reg, EmMem m, uint32_t size) {
    uint32_t log = size == 1 ? 0 : size == 2 ? 1 : size == 4 ? 2 : 3;
    if (m.offset < 0 || m.offset % size || m.offset / size > 4095) {
        em_lea(e, 16, m);
        m = (EmMem){.base = 16, .offset = 0};
    }
    put(e, op | log << 30 | (uint32_t)(m.offset / size) << 10 | (uint32_t)m.base << 5 | (uint32_t)reg);
}
void em_load(EmFn *e, int reg, EmMem from, uint32_t size) { access(e, 0x39400000u, reg, from, size); }
void em_store(EmFn *e, int reg, EmMem to, uint32_t size) { access(e, 0x39000000u, reg, to, size); }
void em_load_fp(EmFn *e, int reg, EmMem from, uint32_t size) { access(e, 0x3D400000u, reg, from, size); }
void em_store_fp(EmFn *e, int reg, EmMem to, uint32_t size) { access(e, 0x3D000000u, reg, to, size); }
void em_copy_bytes(EmFn *e, EmMem to, EmMem from, uint32_t size) {
    for (uint32_t at = 0; at < size; at++) {
        em_load(e, 15, (EmMem){from.base, from.offset + at}, 1);
        em_store(e, 15, (EmMem){to.base, to.offset + at}, 1);
    }
}
void em_const(EmFn *e, int reg, uint64_t value) { me_emit_mov_imm64(e->em->me, text(e), reg, value); }
void em_runtime(EmFn *e, const char *function) {
    me_emit_bl(e->em->me, text(e), one_printf(e->cx->arena, "_%s", function));
}

/* An exact name, else the longest stem. */
IrBuiltin ir_find_builtin(StrView name) {
    IrBuiltin best = IR_BI_NONE;
    size_t best_len = 0;
    for (int k = 1; k < IR_BI_COUNT; k++) {
        const char *row = ir_builtins[k].name;
        size_t len = strlen(row);
        if (sv_eq_cstr(name, row)) return (IrBuiltin)k;
        if (row[len - 1] != '*' || len - 1 > name.len || len <= best_len || strncmp(name.ptr, row, len - 1)) continue;
        best = (IrBuiltin)k;
        best_len = len;
    }
    return best;
}

/* ---- Types with a runtime record ---- */

const Ty *frame_type(OneCx *cx, const char *symbol, bool layout_known) {
    Dcl *d = ONE_NEW(cx->arena, Dcl);
    d->name = sv_from_cstr(symbol);
    d->id = layout_known;
    Ty *t = ONE_NEW(cx->arena, Ty);
    t->kind = TY_NOMINAL;
    t->as.nominal.decl = d;
    return t;
}
const Ty *tl_lower(OneCx *cx, const Ty *type, TlPattern pattern) { (void)cx; (void)pattern; return type; }
const TlInfo *tl_info(OneCx *cx, const Ty *lowered, const GenSig *sig) {
    static const TlInfo word = {.is = {.known = true, .trivial = true, .copyable = true}, .fixed = true, .takable = true,
                                .size = 8, .stride = 8, .align = 8};
    (void)cx; (void)sig;
    return lowered->as.nominal.decl->id ? &word : NULL;
}
bool em_metadata(EmFn *e, int reg, const Ty *type) {
    MeBuilder *me = e->em->me;
    int symbol = me_undef(me, one_printf(e->cx->arena, "_%.*s", (int)type->as.nominal.decl->name.len,
                                         type->as.nominal.decl->name.ptr));
    size_t at = me_emit_u32(me, text(e), 0x90000000u | (uint32_t)reg);
    me_add_reloc(me, text(e), (uint32_t)at, symbol, 1, 2, 1, ARM64_RELOC_GOT_LOAD_PAGE21);
    at = me_emit_u32(me, text(e), 0xF9400000u | (uint32_t)reg << 5 | (uint32_t)reg);
    me_add_reloc(me, text(e), (uint32_t)at, symbol, 0, 2, 1, ARM64_RELOC_GOT_LOAD_PAGEOFF12);
    if (sv_starts_with_cstr(type->as.nominal.decl->name, "$sy"))      /* these symbols stand before the address point */
        put(e, 0x91002000u | (uint32_t)reg << 5 | (uint32_t)reg);
    return true;
}
