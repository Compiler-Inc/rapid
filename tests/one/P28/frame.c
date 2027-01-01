/*
 * frame.c: stands in for the plan of em_frame.c and for em_meta.c. Homes, scratch, held registers, labels and edges are the
 * real ones, and an instruction gets no more room than em_value_needs says. What may call leaves junk in the registers.
 */
#include "model.h"

enum { LOCAL = 48 * 1024, OPENED = 64, FIRST_HOME = 512, SCRATCH = 47 * 1024, MAX_VALUES = 256 };

static EmHome homes[MAX_VALUES];
static IrValue values[MAX_VALUES];
static uint32_t value_count, home_top, opened_count;
static const Ty *opened[8];
static IrFunc func;
static EmPlan plan;
static EmFnState state;

static void junk(EmFn *e, int from, int but) {
    for (int r = from; r < 18; r++) if (r != but) em_word(e, 0xD2800000u | 0xBAD0u << 5 | (uint32_t)r);
}

EmFn *frame_new(EmModule *em) {
    EmFn *e = ONE_NEW(em->cx->arena, EmFn);
    *e = (EmFn){.em = em, .cx = em->cx, .f = &func, .homes = homes, .plan = &plan, .state = &state, .frame = EM_SYNC};
    func.value_count = MAX_VALUES;
    func.block_count = 16;
    plan.base = 29;
    return e;
}

EmMem frame_result(void) { return (EmMem){29, -8}; }

/* Some homes are far apart, so that their offsets fit into no load. */
IrValue *frame_value(EmFn *e, const Ty *t, bool is_addr) {
    (void)e;
    const Model *m = (const Model *)(const void *)t;
    uint32_t size = is_addr ? 8 : m->info.size, align = is_addr ? 8 : m->info.align, id = value_count++;
    home_top = (home_top + size + (id % 3 == 0 ? 6000 : 24) + align - 1) & ~(align - 1);
    homes[id] = (EmHome){size ? EM_HOME_SLOT : EM_HOME_NONE, home_top, size, align};
    values[id] = (IrValue){.ty = t, .is_addr = is_addr, .id = id};
    return &values[id];
}

IrValue *frame_stack(EmFn *e, const Ty *t) {
    IrValue *v = frame_value(e, t, false);
    homes[v->id].kind = EM_HOME_FRAME_ADDR;
    v->is_addr = true;
    return v;
}

void frame_room(EmFn *e, EmNeeds n) {
    (void)e;
    state.scratch_used = state.held = 0;
    plan.scratch_offset = SCRATCH;
    plan.scratch_bytes = (n.scratch + 15) & ~15u;
    for (uint32_t r = 19; r < 29; r++) {
        plan.saved[r] = 0;
        if (r > 19 && r < 23) continue;
        if (n.holds) {
            plan.saved[r] = 8;
            n.holds--;
        }
    }
}

void frame_begin(EmFn *e, const char *symbol) {
    value_count = opened_count = 0;
    home_top = FIRST_HOME;
    state = (EmFnState){0};
    me_def_here(e->em->me, symbol, e->em->cg->secs.text, true, false, false);
    em_word(e, 0xA9BF7BFDu);                                     /* stp x29, x30, [sp, #-16]! */
    for (uint32_t r = 19; r < 29; r += 2) em_word(e, 0xA9BF0000u | (r + 1) << 10 | 31u << 5 | r);
    em_word(e, 0x910003FDu);                                     /* mov x29, sp */
    em_adjust_sp(e, LOCAL, true);
    for (uint32_t r = 19; r < 29; r++) em_word(e, 0xD2800000u | 0xBAD0u << 5 | r);
    IrValue *to = frame_value(e, model("Int"), true), *from = frame_value(e, model("Int"), true);
    em_store(e, 0, em_home(e, to), 8);
    em_store(e, 1, em_home(e, from), 8);
    em_store(e, 31, frame_result(), 8);
}

void frame_end(EmFn *e) {
    em_load(e, 0, frame_result(), 8);
    em_word(e, 0x910003BFu);                                     /* mov sp, x29 */
    for (uint32_t r = 27; r >= 19; r -= 2) em_word(e, 0xA8C10000u | (r + 1) << 10 | 31u << 5 | r);
    em_word(e, 0xA8C17BFDu);
    em_word(e, 0xD65F03C0u);
    em_patch_branches(e);
}

/* run.sh gives the real one another name, to have junk behind every call. */
#ifdef P28_JUNK
void real_em_runtime(EmFn *e, const char *function);
void em_runtime(EmFn *e, const char *function) {
    real_em_runtime(e, function);
    junk(e, 2, -1);
}
#endif

/* ---- em_meta.c ---- */

static void from_table(EmFn *e, int reg, uint32_t slot) {
    junk(e, 0, reg);
    em_symbol(e, reg, "p28_table", true);
    em_load(e, reg, (EmMem){(uint8_t)reg, 8 * (int64_t)slot}, 8);
}
static EmMem opened_place(EmFn *e, const Ty *t) {
    uint32_t i = 0;
    while (i < opened_count && opened[i] != t) i++;
    if (i == opened_count) one_todo(e->cx, ONE_EMIT, ONE_CAP_BASE, one_no_loc(), "opened type without metadata");
    return em_slot(e, OPENED + 32 * i);
}
bool em_metadata(EmFn *e, int reg, const Ty *type) {
    if (!ty_is(type, TY_OPENED)) {
        from_table(e, reg, ((const Model *)(const void *)type)->slot);
        return true;
    }
    junk(e, 0, reg);
    em_load(e, reg, opened_place(e, type), 8);
    return true;
}
bool em_witness_table(EmFn *e, int reg, const Conf *conf) {
    from_table(e, reg, conf == &conf_p ? SLOT_P : conf == &conf_q ? SLOT_Q : SLOT_ERROR);
    return true;
}
bool em_bind_opened(EmFn *e, const Ty *t, EmMem metadata, EmMem tables, uint32_t count) {
    opened[opened_count++] = t;
    EmMem to = opened_place(e, t);
    em_copy_bytes(e, to, metadata, 8);
    em_copy_bytes(e, em_at(to, 8), tables, 8 * count);
    junk(e, 0, -1);
    return true;
}
bool em_metatype(EmFn *e, int reg, const Ty *t) {
    if (t->meta == TY_META_THIN) return true;
    if (!em_metadata(e, t->meta == TY_META_OBJC ? 0 : reg, t->as.inner)) return false;
    if (t->meta != TY_META_OBJC) return true;
    em_runtime(e, "swift_getObjCClassFromMetadata");
    em_word(e, me_mov_x(reg, 0));
    return true;
}

/* The real plan asks for it; nothing is called by a signature here. */
const AbiCall *em_call_plan(EmFn *e, const IrInst *i) { (void)e; (void)i; return NULL; }
bool em_range(EmModule *em, EmRange range) { (void)em; (void)range; return true; }
