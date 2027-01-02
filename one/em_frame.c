#include <string.h>

#include "abi_internal.h"
#include "em_closure.h"
#include "em_regalloc.h"
#include "em_value.h"
#include "ir_pass.h"

#undef em_ok
bool em_ok(const EmFn *e) { return em_ok_inline(e); }

static bool frame_error(EmFn *e, OneWhy why, const char *message) {
    return one_refuse(e->cx, ONE_EMIT, why, ONE_CAP_BASE,
                      e->state->inst ? e->state->inst->loc : e->f->loc, "%s", message);
}

EmMem em_slot(EmFn *e, uint32_t offset) {
    const EmPlan *plan = e->plan;
    if (e->frame == EM_CORO)
        return offset & EM_BUFFER ? (EmMem){plan->base, offset & ~EM_BUFFER} : (EmMem){29, -(int64_t)plan->save_bytes - offset};
    if (plan->base == 31)
        return (EmMem){31, (int64_t)plan->frame_bytes - (int64_t)offset};
    if (e->frame == EM_SYNC && !plan->frameless && !plan->dynamic_sp && plan->frame_bytes > 0) {
        int64_t from_fp = -(int64_t)plan->save_bytes - (int64_t)offset;
        int64_t sp_off = from_fp + e->state->sp_delta;
        if (sp_off >= 0) return (EmMem){31, sp_off};
    }
    return (EmMem){plan->base, (int64_t)plan->origin +
                   (e->frame == EM_SYNC ? -(int64_t)plan->save_bytes - offset : (int64_t)offset)};
}

EmMem em_home(EmFn *e, const IrValue *v) {
    if (!v || v->id >= e->f->value_count) {
        frame_error(e, ONE_WHY_BUG, "invalid value home");
        return (EmMem){0};
    }
    if (e->plan && e->plan->reg_homes && e->plan->reg_homes[v->id]) {
        frame_error(e, ONE_WHY_BUG, "register-homed value accessed as memory home");
        return (EmMem){0};
    }
    if (e->plan && e->plan->fp_reg_homes && e->plan->fp_reg_homes[v->id]) {
        frame_error(e, ONE_WHY_BUG, "fp register-homed value accessed as memory home");
        return (EmMem){0};
    }
    if (e->plan && e->plan->slot_regs && e->plan->slot_regs[v->id]) {
        frame_error(e, ONE_WHY_BUG, "register-promoted slot accessed as memory home");
        return (EmMem){0};
    }
    if (e->plan && e->plan->fp_slot_regs && e->plan->fp_slot_regs[v->id]) {
        frame_error(e, ONE_WHY_BUG, "fp register-promoted slot accessed as memory home");
        return (EmMem){0};
    }
    const EmHome *home_entry = &e->homes[v->id];
    if (home_entry->kind == EM_HOME_NONE) {
        const TlInfo *info = v->ty ? tl_info(e->cx, v->ty, e->f->generics) : NULL;
        if (v->block && !v->is_addr && info && info->is.known && info->fixed && !info->size)
            return em_slot(e, 0);
        frame_error(e, ONE_WHY_BUG, "unhomed value accessed as memory home");
        return (EmMem){0};
    }
    if (e->frame != EM_ASYNC &&
        (home_entry->kind == EM_HOME_SLOT || home_entry->kind == EM_HOME_FRAME_ADDR) &&
        !home_entry->offset) {
        frame_error(e, ONE_WHY_BUG, "zero-offset frame slot accessed as memory home");
        return (EmMem){0};
    }
    return em_slot(e, home_entry->offset);
}

static bool valid_align(uint32_t n) { return n && n <= 16 && !(n & (n - 1)); }

/* The complete indirect result can occupy the tuple that immediately
 * consumes it. Check every field, including offsets and padding, before
 * sharing any homes. */
static const AbiResults *joined_result(EmFn *e, const IrInst *i) {
    if (!i || i->op != IR_APPLY_OP || i->result_count < 2 || e->frame != EM_SYNC ||
        e->plan->fast_tail || e->plan->dynamic_sp || e->plan->base != 29 ||
        !e->em || e->em->debug || e->em->dbg || !e->cx->options ||
        e->cx->options->optimize != ONE_LEVEL_SPEED) return NULL;
    const IrInst *tuple = i->next;
    if (!tuple || tuple->op != IR_TUPLE_OP || tuple->result_count != 1 ||
        tuple->operand_count != i->result_count) return NULL;
    const IrValue *v = tuple->results[0];
    const EmHome *h = &e->homes[v->id];
    if (v->is_addr || v == e->f->self_from || h->kind != EM_HOME_SLOT ||
        !h->offset || (h->offset & EM_BUFFER) || em_reg_of(e, v) || em_fp_reg_of(e, v)) return NULL;
    const AbiCall *c = em_call_plan(e, i);
    if (!c || c->is_async || c->is_c || c->resume || c->may_throw) return NULL;
    const AbiResults *r = &c->results;
    if (!r->indirect || !r->slots || r->count != i->result_count ||
        r->size != h->size || r->align > h->align)
        return NULL;
    for (uint32_t k = 0; k < r->count; ++k) {
        const IrValue *part = i->results[k];
        const EmHome *d = &e->homes[part->id];
        uint32_t off;
        if (part != tuple->operands[k] || part->uses != 1 || part->is_addr || part == e->f->self_from ||
            em_reg_of(e, part) || em_fp_reg_of(e, part) || d->kind != EM_HOME_SLOT ||
            !d->size || d->size != r->slots[k].size || !d->offset || (d->offset & EM_BUFFER) ||
            !tl_field_offset(e->cx, v->ty, NULL, k, e->f->generics, &off) ||
            off != r->slots[k].offset || off >= h->offset || (uint64_t)off + d->size > h->size)
            return NULL;
    }
    return r;
}

EmMem em_scratch(EmFn *e, uint32_t size, uint32_t align) {
    EmMem start = em_slot(e, e->plan->scratch_offset);
    uint64_t at = ((uint64_t)e->state->scratch_used + align - 1) & -(uint64_t)align;
    if (!valid_align(align) || at + size > e->plan->scratch_bytes) {
        frame_error(e, ONE_WHY_BUG, "instruction exceeded its scratch reservation");
        return start;
    }
    e->state->scratch_used = (uint32_t)at + size;
    /* A multi-result call reserves its return buffer first. Keep the
     * reservation so all later argument temporaries stay disjoint. */
    const IrInst *i = e->state->inst;
    if (!at && i && i->op == IR_APPLY_OP && i->result_count > 1) {
        const AbiResults *r = joined_result(e, i);
        if (r && r->size == size && r->align == align) {
            const IrValue *v = i->next->results[0];
            uint32_t base = e->homes[v->id].offset;
            for (uint32_t k = 0; k < r->count; ++k)
                if (e->homes[i->results[k]->id].offset != base - r->slots[k].offset) return start;
            return em_home(e, v);
        }
    }
    return em_at(start, (uint32_t)at);
}

int em_hold(EmFn *e) {
    for (unsigned r = 19; r <= 28; ++r) {
        if (r == 20 || r == 21 || r == 22 || r == e->plan->base || !e->plan->saved[r]) continue;
        uint32_t bit = 1u << r;
        if ((e->state->held & bit) || (e->plan->reg_homes_mask & bit)) continue;
        e->state->held |= bit;
        return (int)r;
    }
    frame_error(e, ONE_WHY_UNSUPPORTED, "no saved register available");
    return -1;
}

static bool reserve(EmPlan *p, uint32_t size, uint32_t align, uint32_t *offset) {
    if (!valid_align(align)) return false;
    if (p->base == 22) {               /* upwards from the start of the async context */
        uint64_t start = ((uint64_t)p->frame_bytes + align - 1) & -(uint64_t)align;
        if (start + size > INT32_MAX / 2) return false;
        *offset = (uint32_t)start;
        p->frame_bytes = (uint32_t)start + size;
        return true;
    }
    uint64_t end = ((uint64_t)p->frame_bytes + size + align - 1) & -(uint64_t)align;
    if (end >= EM_BUFFER) return false;
    *offset = p->frame_bytes = (uint32_t)end;
    return true;
}

static bool lasting(EmPlan *p, uint32_t size, uint32_t align, uint32_t *offset) {
    if (!valid_align(align)) return false;
    uint64_t start = ((uint64_t)p->buffer_bytes + align - 1) & -(uint64_t)align;
    if (start + size >= EM_BUFFER) return false;
    p->buffer_bytes = (uint32_t)start + size;
    if (align > 8) p->buffer_owned = true;
    *offset = (uint32_t)start | EM_BUFFER;
    return true;
}

/* Room for something that belongs to a value and lives as long as that does. */
static bool room(EmPlan *p, const IrValue *v, uint32_t size, uint32_t align, uint32_t *offset) {
    return (p->lasting && p->lasting[v->id] ? lasting : reserve)(p, size, align, offset);
}

/* A direct call references its target by relocation. Materialize the
 * pointer only if some other use needs the function as a value. Block
 * and thick closure representations have additional conventions. */
static bool plain_reference(const IrValue *v) {
    if (!v->def || v->def->op != IR_FUNCTION_REF_OP || v->is_addr || !ty_is(v->ty, TY_LFUNC))
        return false;
    const IrSig *s = v->ty->as.lfunc;
    return s && (s->rep == IR_REP_THIN || s->rep == IR_REP_C ||
                 s->rep == IR_REP_METHOD || s->rep == IR_REP_WITNESS);
}

static bool references(EmFn *e, EmPlan *plan, const IrInst *i) {
    uint32_t first = i->op == IR_APPLY_OP || i->op == IR_TRY_APPLY_OP || i->op == IR_BEGIN_APPLY_OP;
    for (uint32_t j = first; j < i->operand_count; ++j) {
        const IrValue *v = i->operands[j];
        if (!v || v->id >= e->f->value_count)
            return frame_error(e, ONE_WHY_BUG, "invalid instruction operand");
        if (v->def && v->def->op == IR_OBJC_SUPER_METHOD_OP && i->op != IR_DEBUG_VALUE_OP &&
            i->op != IR_FIX_LIFETIME_OP)
            return em_refuse(e, ONE_WHY_UNSUPPORTED, ONE_CAP_OBJC_CALLS, i, "a super method escaped its lookup");
        if (!plain_reference(v)) continue;
        EmHome *h = &e->homes[v->id];
        if (h->kind == EM_HOME_SLOT) continue;
        *h = (EmHome){.kind = EM_HOME_SLOT, .size = 8, .align = 8};
        if (!room(plan, v, 8, 8, &h->offset))
            return frame_error(e, ONE_WHY_UNSUPPORTED, "no room for function address");
    }
    return true;
}

typedef struct EmMetaSpan {
    uint32_t *slot;
    uint32_t size;
    uint32_t align;
} EmMetaSpan;

typedef struct EmMetaList {
    EmMetaSpan *items;
    uint32_t count;
    uint32_t cap;
} EmMetaList;

typedef struct RaWork RaWork;
extern RaWork *em_regalloc_prepare(EmFn *e);
extern bool em_readonly_copy(EmFn *e, const Ty *t);
extern void em_place_aggregates(EmFn *e, const uint32_t *groups);
extern void em_regalloc_allocate(EmFn *e, EmPlan *p, uint32_t holds,
                                 uint32_t *gp, uint32_t *fp, RaWork *work);
extern bool em_regalloc_compact_frame(EmFn *e, EmPlan *plan,
                                      uint32_t *const *meta_slots,
                                      const uint32_t *meta_sizes,
                                      const uint32_t *meta_aligns,
                                      uint32_t meta_count, const RaWork *work, const uint32_t *groups);

static void meta_record(Arena *a, EmMetaList *m, uint32_t *slot, uint32_t size, uint32_t align) {
    if (!slot || !*slot || !size) return;
    if (m->count == m->cap) {
        uint32_t cap = m->cap ? m->cap * 2u : 16u;
        EmMetaSpan *more = ONE_NEW_N(a, EmMetaSpan, cap);
        if (m->count) memcpy(more, m->items, (size_t)m->count * sizeof(*more));
        m->items = more;
        m->cap = cap;
    }
    m->items[m->count++] = (EmMetaSpan){.slot = slot, .size = size, .align = align};
}

static bool reserve_meta(Arena *a, EmMetaList *m, EmPlan *p,
                         uint32_t size, uint32_t align, uint32_t *offset) {
    if (!reserve(p, size, align, offset)) return false;
    meta_record(a, m, offset, size, align);
    return true;
}

static bool room_meta(Arena *a, EmMetaList *m, EmPlan *p, const IrValue *v,
                      uint32_t size, uint32_t align, uint32_t *offset) {
    if (p->lasting && p->lasting[v->id]) return lasting(p, size, align, offset);
    return reserve_meta(a, m, p, size, align, offset);
}

/* Memory that belongs to the frame besides the value: how to free an allocation, or the context of a closure. */
static bool owner_record(EmFn *e, EmPlan *plan, EmMetaList *meta, const IrValue *v, uint32_t size, uint32_t align) {
    if (!plan->owners) plan->owners = ONE_NEW_N(e->cx->scratch, uint32_t, e->f->value_count);
    return room_meta(e->cx->scratch, meta, plan, v, size, align, &plan->owners[v->id]) ||
           frame_error(e, ONE_WHY_UNSUPPORTED, "no room for what belongs to a value on the stack");
}

static bool is_stack_builtin(const IrValue *v) {
    if (!v->def || v->def->op != IR_BUILTIN_OP) return false;
    IrBuiltin id = ir_find_builtin(v->def->at.text);
    return id == IR_BI_STACK_ALLOC || id == IR_BI_STACK_ALLOC_U;
}

/* The addresses of a pack lie in the frame if their number is known. */
static bool pack_home(EmFn *e, EmPlan *plan, const IrValue *v) {
    EmHome *h = &e->homes[v->id];
    const uint32_t count = v->ty->as.pack.count;
    *h = (EmHome){.kind = EM_HOME_FRAME_ADDR, .size = 8, .align = 8};
    for (uint32_t i = 0; i < count; ++i)
        if (ty_is(v->ty->as.pack.elems[i], TY_PACK_EXPANSION)) h->kind = EM_HOME_SLOT;
    if (h->kind == EM_HOME_FRAME_ADDR && count && count <= UINT32_MAX / 8) h->size = count * 8;
    return (count <= UINT32_MAX / 8 && reserve(plan, h->size, 8, &h->offset)) ||
           frame_error(e, ONE_WHY_UNSUPPORTED, "no room for a pack");
}

/* A tuple containing a pack expansion has runtime-computed size and alignment via em_pack_tuple_metadata. */
static bool is_pack_tuple(const Ty *t) {
    if (!t || !ty_is(t, TY_TUPLE)) return false;
    for (uint32_t i = 0; i < t->as.tuple.count; ++i)
        if (ty_is(t->as.tuple.elems[i].type, TY_PACK_EXPANSION)) return true;
    return false;
}

/* Disjoint homes survive arbitrary backedges and escaped addresses. */
static bool home(EmFn *e, EmPlan *plan, EmMetaList *meta, const IrValue *v) {
    if (!v || !v->ty || v->id >= e->f->value_count)
        return frame_error(e, ONE_WHY_BUG, "invalid frame value");
    if (v->def && v->def->op == IR_ALLOC_PACK_OP) return pack_home(e, plan, v);
    if (plain_reference(v)) return true;
    if (is_stack_builtin(v) && !owner_record(e, plan, meta, v, 8, 8)) return false;
    EmHome *h = &e->homes[v->id];
    bool stack = v->def && v->def->op == IR_ALLOC_STACK_OP;
    *h = (EmHome){.kind = stack ? EM_HOME_FRAME_ADDR : EM_HOME_SLOT, .size = 8, .align = 8};
    if (v->def && v->def->op == IR_BEGIN_APPLY_OP && v->index + 1 == v->def->result_count) {
        h->size = EM_CALLER_BYTES + 8;     /* the coroutine's memory and its address */
    } else if (v->def && v->def->op == IR_START_ASYNC_LET_OP) {
        h->size = 8;                       /* the address of the record of the child */
    } else if (!v->is_addr || stack) {
        const TlInfo *info = tl_info(e->cx, v->ty, e->f->generics);
        const bool dyn_pack_tuple = stack && (!info || !info->is.known) && is_pack_tuple(v->ty);
        if (!dyn_pack_tuple && (!info || !info->is.known || (!stack && (info->is.address_only || !info->fixed)))) {
            const char *reason = !info || !info->is.known ? tl_info_gap(e->cx, v->ty, e->f->generics) :
                                 info->is.address_only ? "address-only" : "dynamic size";
            const char *where = stack ? "allocation" : v->def ? "result" : "parameter";
            return one_refuse(e->cx, ONE_EMIT, ONE_WHY_UNKNOWN, ONE_CAP_BASE,
                              v->def ? v->def->loc : e->f->loc,
                              "missing fixed home layout for %s %u (%s %s, %s)",
                              where, v->id, abi_type_category(v->ty), ty_str(e->cx, v->ty), reason);
        }
        if (stack && (dyn_pack_tuple || !info->fixed || info->align > 16)) {
            if (!plan->owners)
                plan->owners = ONE_NEW_N(e->cx->scratch, uint32_t, e->f->value_count);
            h->kind = EM_HOME_SLOT;
            if (!room_meta(e->cx->scratch, meta, plan, v, 8, 8, &plan->owners[v->id]) ||
                !room(plan, v, 8, 8, &h->offset))
                return frame_error(e, ONE_WHY_UNSUPPORTED, "no room for allocation owner");
            return true;
        }
        h->size = info->size;
        h->align = info->align;
        /* Match runtime raw-pointer alignment expectations for stack temporaries (e.g. byte-array structs passed to withUnsafeBytes(of:)). */
        if (stack && h->size >= 2 && h->align < 8)
            h->align = h->size >= 8 ? 8 : h->size >= 4 ? 4 : 2;
        if (!h->size && !stack) {
            h->kind = EM_HOME_NONE;
            return true;
        }
    }
    return room(plan, v, h->size ? h->size : 1, h->align, &h->offset) ||
           frame_error(e, ONE_WHY_UNSUPPORTED, "unsupported home alignment or size");
}

/* The function value has a home of its own. Its context must live until dealloc_stack,
 * even when the only remaining use of the function is through an alias. */
static bool stack_closure(EmFn *e, EmPlan *p, EmMetaList *meta, const IrInst *i) {
    uint32_t prefix = (i->at.flags & IR_F_ISOLATED_ANY) ? 2 : 1;
    if (i->result_count != 1 || i->operand_count < prefix || !i->at.sig)
        return frame_error(e, ONE_WHY_BUG, "invalid stack closure");
    const IrValue *v = i->results[0];
    const AbiBox *box = em_closure_context(e, i);
    if (!box) return false;
    if (!box->plan.on_stack || !box->fixed || !box->header || box->size < box->header)
        return frame_error(e, ONE_WHY_BUG, "invalid stack closure layout");
    if (!p->owners) p->owners = ONE_NEW_N(e->cx->scratch, uint32_t, e->f->value_count);
    return room_meta(e->cx->scratch, meta, p, v, box->size, box->align, &p->owners[v->id]) ||
           frame_error(e, ONE_WHY_UNSUPPORTED, "no room for a stack closure context");
}

static uint64_t rounded(uint32_t size) { return ((uint64_t)size + 15) & ~UINT64_C(15); }

static void need_holds(uint32_t *max_holds, uint32_t n) {
    if (n > *max_holds) *max_holds = n;
}

static bool is_trivial_fixed(EmFn *e, const Ty *t) {
    const TlInfo *info = tl_info(e->cx, t, e->f->generics);
    return info && info->is.known && info->fixed && info->is.trivial;
}

static bool is_takable_fixed(EmFn *e, const Ty *t) {
    const TlInfo *info = tl_info(e->cx, t, e->f->generics);
    return info && info->is.known && info->fixed && (info->is.trivial || info->takable);
}

static bool closure_needs_context(EmFn *e, const AbiBox *box) {
    if (box->plan.on_stack || !box->fixed || box->size > box->header) return true;
    for (uint32_t k = 0; k < box->count; ++k)
        if (!tl_class(e->cx, box->captures[k].type, box->plan.in).trivial) return true;
    return false;
}

/* Handlers that pin a reference across a runtime call may use the saved
 * bank. Their work areas are released before the next instruction. */
static uint64_t instruction_space(EmFn *e, const IrInst *i, uint32_t *max_holds) {
    const Ty *saved = NULL;
    switch (i->op) {
    case IR_DYNAMIC_METHOD_BR_OP: return 16;
    case IR_STORE_OP:
        if (!(i->at.flags & IR_F_ASSIGN)) {
            if (!is_takable_fixed(e, i->operands[0]->ty)) need_holds(max_holds, 1);
            return 0;
        }
        saved = i->operands[0]->ty;
        if (!is_trivial_fixed(e, saved)) need_holds(max_holds, 1);
        break;
    case IR_COPY_ADDR_OP:
        if (!(i->at.flags & IR_F_INIT)) saved = i->operands[0]->ty;
        if (!is_trivial_fixed(e, i->operands[0]->ty)) need_holds(max_holds, 2);
        break;
    case IR_DESTROY_ADDR_OP:
        if (!is_trivial_fixed(e, i->operands[0]->ty)) need_holds(max_holds, 1);
        break;
    case IR_CHECKED_CAST_BR_OP: {
        const IrSucc *yes = i->at.succs;
        if (!yes || !yes->block || yes->block->params.count <= yes->count) return UINT64_MAX;
        saved = yes->block->params.items[0]->ty;
        need_holds(max_holds, 1);
        break;
    }
    case IR_UNCONDITIONAL_CAST_OP:
    case IR_CHECKED_CAST_ADDR_BR_OP:
        need_holds(max_holds, 3);
        break;
    case IR_UNCONDITIONAL_CAST_REF_OP:
    case IR_LOAD_REF_OP: case IR_STORE_REF_OP:
    case IR_INIT_EXISTENTIAL_ADDR_OP: case IR_OPEN_EXISTENTIAL_ADDR_OP:
    case IR_VALUE_METATYPE_OP: case IR_EXISTENTIAL_METATYPE_OP:
    case IR_ALLOC_ERROR_BOX_OP:
    case IR_ALLOC_REF_OP: case IR_ALLOC_REF_DYNAMIC_OP:
    case IR_DEALLOC_PARTIAL_REF_OP:
        need_holds(max_holds, 1);
        break;
    case IR_REF_TAIL_ADDR_OP: {
        uint32_t offset;
        if (!em_object_tail_offset(e->cx, i->operands[0]->ty, i->at.ty, e->f->generics, &offset))
            need_holds(max_holds, 1);
        return 0;
    }
    case IR_PARTIAL_APPLY_OP: {
        const AbiBox *box = em_closure_context(e, i);
        if (!box) {
            need_holds(max_holds, 3);
        } else if (closure_needs_context(e, box)) {
            need_holds(max_holds, box->fixed ? 2 : 3);
        }
        break;
    }
    case IR_LOAD_OP:
        if (i->at.flags & IR_F_TRIVIAL) return 0;
        if ((i->at.flags & IR_F_COPY) ? !is_trivial_fixed(e, i->results[0]->ty)
                                      : !is_takable_fixed(e, i->results[0]->ty))
            need_holds(max_holds, 1);
        break;
    case IR_INJECT_ENUM_ADDR_OP: case IR_SWITCH_ENUM_ADDR_OP: case IR_SELECT_ENUM_ADDR_OP:
        if (!em_value_needs(e, i).holds) return 0;                         /* else the runtime tells or sets the case */
        need_holds(max_holds, 1);
        break;
    case IR_HOP_TO_EXECUTOR_OP: case IR_EXTRACT_EXECUTOR_OP: return 32;    /* a table and an executor */
    case IR_ALLOC_BOX_OP: case IR_DESTROY_NOT_ESCAPED_OP:
    case IR_COPY_VALUE_OP: case IR_DESTROY_VALUE_OP:
    case IR_DEALLOC_REF_OP:
    case IR_DEINIT_EXISTENTIAL_ADDR_OP:
    case IR_INIT_EXISTENTIAL_REF_OP: case IR_OPEN_EXISTENTIAL_REF_OP:
    case IR_INIT_EXISTENTIAL_META_OP: case IR_OPEN_EXISTENTIAL_META_OP:
    case IR_PROJECT_ERROR_BOX_OP: case IR_OPEN_ERROR_BOX_OP: case IR_DEALLOC_ERROR_BOX_OP:
        break;
    default: return 0;
    }
    /* The largest fixed request is an address, its metadata and a table.
     * Assignments also preserve the old value until the new one is live. */
    uint64_t bytes = 32;
    if (saved) {
        const TlInfo *t = tl_info(e->cx, saved, e->f->generics);
        if (t && t->is.known && t->fixed) bytes += rounded(t->size);
    }
    return bytes;
}

static uint64_t call_space(EmFn *e, const IrInst *i, const AbiCall *c) {
    uint64_t size = rounded(c->results.size) + rounded(c->error.size) + (c->resume ? rounded(c->resume->yields.size) : 0);
    if (c->is_async) size += rounded(c->stack_size);
    for (uint32_t j = 0; j < c->arg_count; ++j) {
        const AbiArg *a = c->args + j;
        if (a->temporary && a->kind == ABI_ARG_ADDRESS && a->ir_index < i->operand_count - 1) {
            const IrValue *v = i->operands[a->ir_index + 1];
            const TlInfo *layout = tl_info(e->cx, v->ty, e->f->generics);
            if (!layout || !layout->is.known || !layout->fixed) return UINT64_MAX;
            size += rounded(layout->size);
        }
        if (a->ir_index == UINT32_MAX && a->kind != ABI_ARG_ERROR_ADDRESS &&
            a->kind != ABI_ARG_RESULT_ADDRESS && a->kind != ABI_ARG_ASYNC_CONTEXT) size += 16;
    }
    return size;
}

/* A coroutine may read its arguments until the call ends, so copies of them live as long as the token. */
static bool lent_arguments(EmFn *e, EmPlan *p, EmMetaList *meta, const IrInst *i, const AbiCall *c) {
    uint64_t size = 0;
    uint32_t align = 8;
    for (uint32_t j = 0; j < c->arg_count; ++j) {
        const AbiArg *a = c->args + j;
        if (!a->temporary || a->ir_index >= i->operand_count - 1) continue;
        const TlInfo *t = tl_info(e->cx, i->operands[a->ir_index + 1]->ty, e->f->generics);
        if (!t || !t->is.known || !t->fixed) return false;
        size += rounded(t->size);
        if (t->align > align) align = t->align;
    }
    if (!size) return true;
    if (!p->lent_arguments) p->lent_arguments = ONE_NEW_N(e->cx->scratch, uint32_t, e->f->value_count);
    const IrValue *token = i->results[i->result_count - 1];
    return size < EM_BUFFER && room_meta(e->cx->scratch, meta, p, token, (uint32_t)size, align, &p->lent_arguments[token->id]);
}

static uint32_t opened_size(const EmOpened *o) {
    return 8u + 8u * o->tables;
}

static bool opened(EmFn *e, EmPlan *p, const Ty *type, uint32_t tables) {
    if (p->opened_count == p->opened_cap) {
        const uint32_t cap = p->opened_cap ? 2 * p->opened_cap : 8;
        EmOpened *more = ONE_NEW_N(e->cx->scratch, EmOpened, cap);
        if (p->opened_count) memcpy(more, p->opened, p->opened_count * sizeof(*more));
        p->opened = more;
        p->opened_cap = cap;
    }
    EmOpened *o = &p->opened[p->opened_count++];
    *o = (EmOpened){.type = type, .tables = tables};
    /* a use of the type names no value, so behind a yield nothing would tell that the place is needed */
    return e->frame == EM_CORO ? lasting(p, opened_size(o), 8, &o->offset)
                               : reserve(p, opened_size(o), 8, &o->offset);
}

/* The current elements of all packs, under one number. */
static bool opened_elements(EmFn *e, EmPlan *p, uint32_t id) {
    const GenSig *sig = e->f->generics;
    for (uint32_t d = 0, n = 0; sig && d < sig->depth_count; ++d) {
        for (uint32_t i = 0; i < sig->depth_counts[d]; ++i, ++n) {
            if (!sig->params[n].is_pack) continue;
            const Ty *pack = ty_param(e->cx, d, i, true);
            uint32_t tables = 0;
            for (uint32_t r = 0; r < sig->req_count; ++r)
                tables += sig->reqs[r].kind == GEN_CONFORMS && sig->reqs[r].subject == pack &&
                          !(sig->reqs[r].proto->flags & (DCL_F_MARKER | DCL_F_OBJC));
            if (!opened(e, p, ty_pack_element(e->cx, id, pack), tables)) return false;
        }
    }
    return true;
}

static bool opens(EmFn *e, EmPlan *p, const IrInst *i) {
    const Ty *t = i->at.ty;
    switch (i->op) {
    case IR_OPEN_EXISTENTIAL_ADDR_OP: case IR_OPEN_EXISTENTIAL_REF_OP: case IR_OPEN_EXISTENTIAL_META_OP:
    case IR_OPEN_ERROR_BOX_OP:
        while (ty_is(t, TY_METATYPE)) t = t->as.inner;
        return !ty_is(t, TY_OPENED) ||              /* the handler says why it does not do that */
               opened(e, p, t, ev_table_count(t->as.opened.exist));
    case IR_OPEN_PACK_ELEMENT_OP: return opened_elements(e, p, i->at.index);
    default: return true;
    }
}

static bool is_autoreleased_result(const AbiCall *abi, const IrSig *sig) {
    return abi->is_c && sig && sig->result_count && sig->results[0].conv == IR_OUT_AUTORELEASED;
}

bool em_tail_noop_op(IrOp op) {
    return op == IR_DEBUG_VALUE_OP || op == IR_FIX_LIFETIME_OP ||
           op == IR_END_BORROW_OP || op == IR_END_LIFETIME_OP ||
           op == IR_BIND_MEMORY_OP;
}

static bool is_frameless_safe_op(EmFn *e, const IrInst *i, bool is_tail_no_call) {
    const IrOp op = i->op;
    if (em_tail_noop_op(op)) return true;
    switch (op) {
    case IR_FUNCTION_REF_OP:
    case IR_RETURN_OP: case IR_UNREACHABLE_OP:
    case IR_BR_OP: case IR_COND_BR_OP: case IR_SWITCH_VALUE_OP:
    case IR_UNDEF_OP:
    case IR_MOVE_VALUE_OP: case IR_BEGIN_BORROW_OP:
    case IR_UNCHECKED_OWNERSHIP_OP: case IR_MARK_DEPENDENCE_OP:
    case IR_STORE_BORROW_OP: case IR_LOAD_BORROW_OP:
    case IR_INIT_FLAG_SET_OP: case IR_INIT_FLAG_GET_OP:
    case IR_INTEGER_LITERAL_OP: case IR_FLOAT_LITERAL_OP:
    case IR_INDEX_RAW_POINTER_OP:
    case IR_UPCAST_OP: case IR_UNCHECKED_REF_CAST_OP:
    case IR_REF_TO_RAW_POINTER_OP: case IR_RAW_POINTER_TO_REF_OP:
    case IR_UNMANAGED_TO_REF_OP: case IR_REF_TO_UNMANAGED_OP:
    case IR_UNCHECKED_ADDR_CAST_OP: case IR_ADDRESS_TO_POINTER_OP:
    case IR_POINTER_TO_ADDRESS_OP: case IR_VALUE_CAST_OP:
        return true;
    case IR_BUILTIN_OP: {
        IrBuiltin id = ir_find_builtin(i->at.text);
        return id >= IR_BI_ADD && id <= IR_BI_FP_COPYSIGN &&
               ir_builtins[id].who == IR_BI_EMIT && !(ir_builtins[id].flags & IR_BIF_CALL);
    }
    case IR_BEGIN_ACCESS_OP: case IR_END_ACCESS_OP:
        return !(i->at.flags & IR_F_DYNAMIC);
    case IR_INDEX_ADDR_OP: {
        const TlInfo *t = tl_info(e->cx, i->operands[0]->ty, e->f->generics);
        return t && t->is.known && t->fixed && t->stride;
    }
    case IR_LOAD_OP:
        return (i->at.flags & IR_F_COPY) ? is_trivial_fixed(e, i->results[0]->ty)
                                         : is_takable_fixed(e, i->results[0]->ty);
    case IR_PROJECT_BOX_OP:
        return em_fixed_box_offset(e, i->at.ty, NULL);
    case IR_STORE_OP:
        return (i->at.flags & IR_F_ASSIGN) ? is_trivial_fixed(e, i->operands[0]->ty)
                                           : is_takable_fixed(e, i->operands[0]->ty);
    case IR_STRUCT_OP: case IR_TUPLE_OP:
    case IR_DESTRUCTURE_STRUCT_OP: case IR_DESTRUCTURE_TUPLE_OP:
    case IR_STRUCT_EXTRACT_OP: case IR_TUPLE_EXTRACT_OP:
        return true;
    case IR_REF_TAIL_ADDR_OP: {
        uint32_t off;
        return em_object_tail_offset(e->cx, i->operands[0]->ty, i->at.ty, e->f->generics, &off);
    }
    case IR_REF_ELEMENT_ADDR_OP: {
        uint32_t off;
        return em_object_offset(e->cx, i->operands[0]->ty, i->at.decl, e->f->generics, &off);
    }
    case IR_STRUCT_ELEMENT_ADDR_OP: {
        uint32_t off;
        return tl_field_offset(e->cx, i->operands[0]->ty, i->at.decl, 0, e->f->generics, &off);
    }
    case IR_TUPLE_ELEMENT_ADDR_OP: {
        uint32_t off;
        return tl_field_offset(e->cx, i->operands[0]->ty, NULL, i->at.index, e->f->generics, &off);
    }
    case IR_ALLOC_STACK_OP: {
        const TlInfo *t = tl_info(e->cx, i->results[0]->ty, e->f->generics);
        return t && t->is.known && t->fixed && t->align <= 16;
    }
    case IR_DEALLOC_STACK_OP: {
        const IrValue *v = i->operands[0];
        return v && v->def && v->def->op == IR_ALLOC_STACK_OP &&
               e->homes[v->id].kind == EM_HOME_FRAME_ADDR;
    }
    case IR_APPLY_OP:
        return is_tail_no_call || em_can_fold_literal_apply(e, i);
    default:
        return false;
    }
}

/* Safe direct or indirect tail call: followed (past no-op pseudo-ops) by return of its exact result(s),
 * no stack args, no temps/packs/frame-local addresses, no error/throw mismatch, no closure context change,
 * and x20 either unused or forwarded unchanged. Indirect tail calls require thin/method/witness rep. */
bool em_call_can_tail(const EmFn *e, const IrInst *i, const AbiCall *abi) {
    if (!e || !e->abi || !i || !abi || i->op != IR_APPLY_OP || e->frame != EM_SYNC) return false;
    if (e->abi->may_throw || abi->may_throw || abi->is_async || abi->is_c || abi->resume) return false;
    if (e->abi->error.size || e->abi->error.indirect || abi->error.size || abi->error.indirect) return false;
    if (is_autoreleased_result(e->abi, e->f->sig) || is_autoreleased_result(abi, abi->sig)) return false;
    if (!ir_own_operands(i) || abi->stack_size) return false;
    const IrValue *target = i->operands[0];
    const IrFunc *direct = target->def && target->def->op == IR_FUNCTION_REF_OP ? target->def->at.func : NULL;
    if (!abi->sig || abi->sig->rep == IR_REP_OBJC_METHOD || abi->sig->rep == IR_REP_BLOCK) return false;
    if (direct) {
        if (!direct->symbol || !*direct->symbol) return false;
    } else {
        if (target->is_addr) return false;
        if (abi->sig->rep != IR_REP_THIN && abi->sig->rep != IR_REP_METHOD &&
            abi->sig->rep != IR_REP_WITNESS) return false;
    }
    const IrInst *ret = i->next;
    while (ret && em_tail_noop_op(ret->op)) ret = ret->next;
    if (!ret || ret->op != IR_RETURN_OP || ret->next) return false;

    const AbiResults *cr = &abi->results, *fr = &e->abi->results;
    if (cr->count != i->result_count || fr->count != ret->operand_count || cr->count != fr->count)
        return false;
    for (uint32_t k = 0; k < cr->count; ++k)
        if (ret->operands[k] != i->results[k]) return false;
    if (cr->indirect != fr->indirect || cr->size != fr->size) return false;
    if (cr->indirect) {
        if (!e->plan->result_address && !e->plan->fast_tail) return false;
        for (uint32_t k = 0; k < cr->count; ++k)
            if (cr->slots[k].offset != fr->slots[k].offset || cr->slots[k].size != fr->slots[k].size)
                return false;
    } else {
        if (cr->piece_count != fr->piece_count) return false;
        for (uint32_t k = 0; k < cr->piece_count; ++k) {
            AbiSpot cs = cr->spots[k], fs = fr->spots[k];
            AbiPiece cp = cr->pieces[k], fp = fr->pieces[k];
            if ((cs.where != ABI_X && cs.where != ABI_D) || cs.where != fs.where ||
                cs.reg != fs.reg || cs.offset != fs.offset ||
                cp.offset != fp.offset || cp.size != fp.size || cp.cls != fp.cls ||
                cp.bits != fp.bits || cp.sign_extend != fp.sign_extend)
                return false;
        }
    }

    const IrBlock *entry = e->f->blocks.items[0];
    bool uses_x20 = false;
    for (uint32_t j = 0; j < abi->arg_count; ++j) {
        const AbiArg *a = &abi->args[j];
        if (a->temporary) return false;
        if (a->kind == ABI_ARG_PACK_LENGTH || a->kind == ABI_ARG_METADATA_PACK || a->kind == ABI_ARG_WITNESS_PACK ||
            a->kind == ABI_ARG_CONTEXT || a->kind == ABI_ARG_ERROR_ADDRESS || a->kind == ABI_ARG_CORO_BUFFER ||
            a->kind == ABI_ARG_ASYNC_CONTEXT || a->kind == ABI_ARG_BLOCK)
            return false;
        if (a->kind == ABI_ARG_RESULT_ADDRESS && (a->count != 1 || a->spots[0].where != ABI_X))
            return false;
        bool arg_x20 = false;
        for (uint32_t k = 0; k < a->count; ++k)
            if (a->spots[k].where == ABI_X &&
                (a->spots[k].reg == 20 || (a->pieces[k].cls == ABI_PAIR && a->spots[k].reg == 19)))
                arg_x20 = true;
        if (a->ir_index != UINT32_MAX) {
            const IrValue *v = i->operands[1 + a->ir_index];
            if (v->is_addr) {
                if (v->def) {
                    if (!(e->plan->fast_tail && v->def->op == IR_PROJECT_BOX_OP)) return false;
                } else {
                    bool safe_addr = false;
                    for (uint32_t ej = 0; ej < e->abi->arg_count; ++ej) {
                        const AbiArg *ea = &e->abi->args[ej];
                        if (ea->ir_index < entry->params.count && entry->params.items[ea->ir_index] == v &&
                            !ea->temporary && ea->count == 1 && ea->spots[0].where == ABI_X) {
                            safe_addr = true;
                            break;
                        }
                    }
                    if (!safe_addr) return false;
                }
            }
            if (arg_x20) {
                if (uses_x20 || v->def || a->count != 1 || a->spots[0].where != ABI_X || a->spots[0].reg != 20)
                    return false;
                bool matched = false;
                for (uint32_t ej = 0; ej < e->abi->arg_count; ++ej) {
                    const AbiArg *ea = &e->abi->args[ej];
                    if (ea->ir_index < entry->params.count && entry->params.items[ea->ir_index] == v &&
                        !ea->temporary && ea->count == 1 && ea->spots[0].where == ABI_X && ea->spots[0].reg == 20 &&
                        ea->pieces[0].size == a->pieces[0].size && ea->pieces[0].cls == a->pieces[0].cls) {
                        matched = true;
                        break;
                    }
                }
                if (!matched) return false;
                uses_x20 = true;
            }
        } else if (arg_x20) {
            return false;
        }
    }
    return true;
}

uint32_t em_saves(const EmPlan *plan) {
    uint32_t saves = 0;
    for (uint32_t r = 19; r <= 28; ++r) saves |= (uint32_t)(plan->saved[r] != 0) << r;
    return saves;
}

/* The table for unwinding has a bit for each pair, and knows its place from the pairs before it. */
static void save_pairs(EmPlan *p, uint32_t wanted) {
    for (uint32_t r = 19; r < 28; r += 2) {
        if (!(wanted >> r & 3u)) continue;
        p->saved[r] = p->save_bytes + 8;
        p->saved[r + 1] = p->save_bytes += 16;
    }
}

static bool same_spot_piece(const AbiArg *ea, const AbiArg *ca, uint32_t k) {
    AbiSpot es = ea->spots[k], cs = ca->spots[k];
    AbiPiece ep = ea->pieces[k], cp = ca->pieces[k];
    return (cs.where == ABI_X || cs.where == ABI_D) && es.where == cs.where &&
           ep.offset == cp.offset && ep.size == cp.size && ep.cls == cp.cls &&
           ep.bits == cp.bits && ep.sign_extend == cp.sign_extend;
}

static const AbiArg *entry_arg_for(const EmFn *e, const IrBlock *entry, const IrValue *v) {
    if (!v || v->def) return NULL;
    for (uint32_t ej = 0; ej < e->abi->arg_count; ++ej) {
        const AbiArg *ea = &e->abi->args[ej];
        if (ea->ir_index < entry->params.count && entry->params.items[ea->ir_index] == v)
            return ea;
    }
    return NULL;
}

static const AbiArg *entry_result_arg(const EmFn *e) {
    for (uint32_t ej = 0; ej < e->abi->arg_count; ++ej)
        if (e->abi->args[ej].kind == ABI_ARG_RESULT_ADDRESS) return &e->abi->args[ej];
    return NULL;
}

/* Resolve a value produced by a fixed-offset project_box or a trivial/takable
 * fixed load from an entry X register (or fixed project_box) inside a fast tail thunk. */
static bool fast_tail_addr_src(EmFn *e, const IrBlock *bb, const IrValue *v,
                               uint8_t *out_reg, uint32_t *out_off) {
    if (!v) return false;
    if (!v->def) {
        const AbiArg *ea = entry_arg_for(e, bb, v);
        if (!ea || ea->temporary || ea->count != 1 || ea->spots[0].where != ABI_X ||
            ea->pieces[0].size != 8 || ea->pieces[0].cls == ABI_PAIR || ea->spots[0].reg >= 31)
            return false;
        *out_reg = ea->spots[0].reg;
        *out_off = 0;
        return true;
    }
    if (v->def->op == IR_PROJECT_BOX_OP && v->def->operand_count == 1) {
        uint32_t box_off = 0;
        if (!em_fixed_box_offset(e, v->def->at.ty, &box_off) || box_off > 4095) return false;
        const AbiArg *ea = entry_arg_for(e, bb, v->def->operands[0]);
        if (!ea || ea->temporary || ea->count != 1 || ea->spots[0].where != ABI_X ||
            ea->pieces[0].size != 8 || ea->pieces[0].cls == ABI_PAIR || ea->spots[0].reg >= 31)
            return false;
        *out_reg = ea->spots[0].reg;
        *out_off = box_off;
        return true;
    }
    return false;
}

/* Recognize a single-block frameless tail-forwarding thunk whose only work is
 * forwarding entry register arguments (optionally projecting a fixed-layout box
 * and/or loading a trivial/takable fixed scalar/pair value) directly to a single
 * tail apply (direct or indirect), with no stack traffic and no save/restore. */
static bool try_fast_tail(EmFn *e, EmPlan *p) {
    IrFunc *f = e->f;
    if (e->frame != EM_SYNC || f->blocks.count != 1) return false;
    const IrBlock *bb = f->blocks.items[0];
    if (!bb || bb->id >= f->block_count || !bb->first) return false;
    const IrInst *apply = NULL, *ret = NULL;
    for (const IrInst *i = bb->first; i; i = i->next) {
        if (em_tail_noop_op(i->op)) continue;
        if (i->op == IR_FUNCTION_REF_OP) {
            if (!i->results[0]->uses) continue;
            if (!plain_reference(i->results[0])) return false;
            continue;
        }
        if (i->op == IR_PROJECT_BOX_OP && !apply) {
            if (i->result_count != 1 || i->operand_count != 1) return false;
            uint8_t br = 0; uint32_t bo = 0;
            if (!fast_tail_addr_src(e, bb, i->results[0], &br, &bo)) return false;
            continue;
        }
        if (i->op == IR_LOAD_OP && !apply) {
            if (i->result_count != 1 || i->operand_count != 1) return false;
            const IrValue *rv = i->results[0];
            bool ok_own = (i->at.flags & IR_F_TRIVIAL) ||
                          ((i->at.flags & IR_F_COPY) ? is_trivial_fixed(e, rv->ty)
                                                     : is_takable_fixed(e, rv->ty));
            if (!ok_own) return false;
            const TlInfo *info = tl_info(e->cx, rv->ty, f->generics);
            if (!info || !info->is.known || !info->fixed || info->is.address_only) return false;
            if (info->size != 1 && info->size != 2 && info->size != 4 &&
                info->size != 8 && info->size != 16) return false;
            uint8_t br = 0; uint32_t bo = 0;
            if (!fast_tail_addr_src(e, bb, i->operands[0], &br, &bo)) return false;
            continue;
        }
        if (i->op == IR_APPLY_OP && !apply) {
            apply = i;
            continue;
        }
        if (i->op == IR_RETURN_OP && apply && !ret) {
            ret = i;
            continue;
        }
        return false;
    }
    if (!apply || !ret || ret->next) return false;
    const AbiCall *c = em_call_plan(e, apply);
    if (!c) return false;
    bool prev_fast = p->fast_tail;
    p->fast_tail = true;
    if (!em_call_can_tail(e, apply, c)) {
        p->fast_tail = prev_fast;
        return false;
    }
    const IrValue *target = apply->operands[0];
    const IrFunc *direct = target->def && target->def->op == IR_FUNCTION_REF_OP ? target->def->at.func : NULL;
    uint32_t target_read = 0, target_written = 0;
    if (!direct) {
        const AbiArg *ta = entry_arg_for(e, bb, target);
        if (!ta || ta->temporary || ta->count != 1 || ta->spots[0].where != ABI_X ||
            ta->pieces[0].size != 8 || ta->pieces[0].cls == ABI_PAIR) {
            p->fast_tail = false;
            return false;
        }
        if (ta->spots[0].reg != 9) {
            target_read |= 1u << ta->spots[0].reg;
            target_written |= 1u << 9;
        }
    }
    /* Track Phase 1 register moves and Phase 2 loads/adds independently. */
    uint32_t move_written = target_written, move_read = target_read, move_count = 0;
    uint32_t load_written = 0, load_read = 0, keep_reg = 0;
    uint32_t seen_uses_ok = 0;
    for (uint32_t j = 0; j < c->arg_count; ++j) {
        const AbiArg *ca = &c->args[j];
        if (ca->kind == ABI_ARG_RESULT_ADDRESS) {
            const AbiArg *ea = entry_result_arg(e);
            if (!ea || ea->count != 1 || ca->count != 1 ||
                ea->spots[0].where != ABI_X || ca->spots[0].where != ABI_X ||
                ea->spots[0].reg != ca->spots[0].reg) {
                p->fast_tail = false;
                return false;
            }
            keep_reg |= 1u << ca->spots[0].reg;
            continue;
        }
        if (ca->ir_index == UINT32_MAX) {
            p->fast_tail = false;
            return false;
        }
        const IrValue *v = apply->operands[1 + ca->ir_index];
        if (v->def && v->def->op == IR_PROJECT_BOX_OP) {
            uint8_t br = 0; uint32_t bo = 0;
            if (!fast_tail_addr_src(e, bb, v, &br, &bo) || ca->count != 1 ||
                ca->spots[0].where != ABI_X || ca->pieces[0].size != 8 ||
                ca->pieces[0].cls == ABI_PAIR || ca->spots[0].reg >= 31 || ca->spots[0].reg == 20) {
                p->fast_tail = false;
                return false;
            }
            load_read |= 1u << br;
            load_written |= 1u << ca->spots[0].reg;
            seen_uses_ok++;
            continue;
        }
        if (v->def && v->def->op == IR_LOAD_OP) {
            uint8_t br = 0; uint32_t bo = 0;
            if (!fast_tail_addr_src(e, bb, v->def->operands[0], &br, &bo) || ca->temporary ||
                !ca->count || ca->count > 2) {
                p->fast_tail = false;
                return false;
            }
            for (uint32_t k = 0; k < ca->count; ++k) {
                AbiSpot cs = ca->spots[k];
                AbiPiece cp = ca->pieces[k];
                uint32_t off = bo + cp.offset;
                if (cs.where == ABI_X) {
                    if (cs.reg == 20 || cs.reg >= 31) { p->fast_tail = false; return false; }
                    if (cp.cls == ABI_PAIR && cp.size == 16) {
                        if (cs.reg + 1 == 20 || cs.reg + 1 >= 31 || off > 504 || (off & 7)) {
                            p->fast_tail = false;
                            return false;
                        }
                        load_written |= (1u << cs.reg) | (1u << (cs.reg + 1));
                    } else if (cp.size == 1 || cp.size == 2 || cp.size == 4 || cp.size == 8) {
                        if (off >= 4096u * cp.size || (off & (cp.size - 1u))) {
                            p->fast_tail = false;
                            return false;
                        }
                        load_written |= 1u << cs.reg;
                    } else {
                        p->fast_tail = false;
                        return false;
                    }
                } else if (cs.where == ABI_D) {
                    if (cp.size != 1 && cp.size != 2 && cp.size != 4 && cp.size != 8 && cp.size != 16) {
                        p->fast_tail = false;
                        return false;
                    }
                    if (off >= 4096u * cp.size || (off & (cp.size - 1u))) {
                        p->fast_tail = false;
                        return false;
                    }
                } else {
                    p->fast_tail = false;
                    return false;
                }
            }
            load_read |= 1u << br;
            seen_uses_ok++;
            continue;
        }
        const AbiArg *ea = entry_arg_for(e, bb, v);
        if (!ea || ea->temporary != ca->temporary || ea->count != ca->count) {
            p->fast_tail = false;
            return false;
        }
        for (uint32_t k = 0; k < ca->count; ++k) {
            if (!same_spot_piece(ea, ca, k)) {
                p->fast_tail = false;
                return false;
            }
            if (ea->spots[k].reg == ca->spots[k].reg) {
                if (ca->spots[k].where == ABI_X && ca->spots[k].reg < 31) {
                    keep_reg |= 1u << ca->spots[k].reg;
                    if (ca->pieces[k].cls == ABI_PAIR && ca->spots[k].reg + 1 < 31)
                        keep_reg |= 1u << (ca->spots[k].reg + 1);
                }
                continue;
            }
            if (ca->spots[k].where != ABI_X || ca->spots[k].reg == 20 ||
                ca->pieces[k].cls == ABI_PAIR || ea->spots[k].reg >= 32 ||
                ca->spots[k].reg >= 32 || move_count >= 32) {
                p->fast_tail = false;
                return false;
            }
            move_read |= 1u << ea->spots[k].reg;
            move_written |= 1u << ca->spots[k].reg;
            ++move_count;
        }
    }
    /* Reject any register clobber across Phase 1 moves and Phase 2 loads/adds. */
    if ((move_written & (move_read | keep_reg | load_read)) ||
        (load_written & (load_read | keep_reg | target_read)) ||
        (!direct && (load_written & (1u << 9)))) {
        p->fast_tail = false;
        return false;
    }
    /* Reject duplicate load/project_box ops not actually consumed once by apply (or load). */
    for (const IrInst *i = bb->first; i != apply; i = i->next) {
        if (i->op == IR_PROJECT_BOX_OP) {
            const IrValue *rv = i->results[0];
            uint32_t real = 0;
            for (uint32_t j = 0; j < c->arg_count; ++j) {
                if (c->args[j].ir_index == UINT32_MAX) continue;
                const IrValue *av = apply->operands[1 + c->args[j].ir_index];
                if (av == rv) real++;
                else if (av->def && av->def->op == IR_LOAD_OP && av->def->operands[0] == rv) real++;
            }
            if (real != rv->uses) { p->fast_tail = false; return false; }
        } else if (i->op == IR_LOAD_OP) {
            const IrValue *rv = i->results[0];
            uint32_t real = 0;
            for (uint32_t j = 0; j < c->arg_count; ++j) {
                if (c->args[j].ir_index == UINT32_MAX) continue;
                if (apply->operands[1 + c->args[j].ir_index] == rv) real++;
            }
            if (real != rv->uses) { p->fast_tail = false; return false; }
        }
    }
    (void)seen_uses_ok;
    e->labels[bb->id] = em_label(e);
    p->frameless = true;
    p->fast_tail = true;
    p->frame_bytes = 0;
    p->save_bytes = 0;
    return true;
}

static bool is_pack_abi_arg(AbiArgKind kind) {
    return kind == ABI_ARG_METADATA_PACK || kind == ABI_ARG_WITNESS_PACK || kind == ABI_ARG_PACK_LENGTH;
}

static bool ty_mentions_pack(const Ty *t) {
    return t && (t->flags & (TY_HAS_PACK | TY_HAS_PACK_ELEMENT));
}

static bool subs_mention_pack(const Substs *subs) {
    if (!subs || !subs->sig) return false;
    for (uint32_t i = 0; i < subs->sig->param_count; ++i)
        if (ty_mentions_pack(subs->types[i])) return true;
    return false;
}

static bool inst_may_shift_sp_dynamically(const IrInst *i) {
    switch (i->op) {
    case IR_PACK_LENGTH_OP: case IR_OPEN_PACK_ELEMENT_OP:
    case IR_ALLOC_PACK_OP: case IR_DEALLOC_PACK_OP:
    case IR_PACK_ELEMENT_GET_OP: case IR_PACK_ELEMENT_SET_OP:
    case IR_TUPLE_PACK_ELEMENT_ADDR_OP:
        return true;
    default:
        break;
    }
    if (ty_mentions_pack(i->at.ty) || subs_mention_pack(i->at.subs)) return true;
    for (uint32_t j = 0; j < i->result_count; ++j)
        if (i->results[j] && ty_mentions_pack(i->results[j]->ty)) return true;
    for (uint32_t j = 0; j < i->operand_count; ++j)
        if (i->operands[j] && ty_mentions_pack(i->operands[j]->ty)) return true;
    return false;
}

/* Follow only projections which keep the allocation's lifetime. Raw
 * pointers, captures and addresses passed along block edges stay pinned. */
static int local_projection(IrOp op) {
    switch (op) {
    case IR_BEGIN_ACCESS_OP: case IR_INDEX_ADDR_OP: case IR_UNCHECKED_ADDR_CAST_OP:
    case IR_ADDRESS_TO_POINTER_OP: case IR_POINTER_TO_ADDRESS_OP:
    case IR_STRUCT_ELEMENT_ADDR_OP: case IR_TUPLE_ELEMENT_ADDR_OP:
    case IR_INIT_ENUM_DATA_ADDR_OP: case IR_ENUM_DATA_ADDR_OP:
    case IR_TAKE_ENUM_DATA_ADDR_OP:
        return 0;
    case IR_STORE_BORROW_OP:
        return 1;
    default:
        return -1;
    }
}

static bool scoped_use(const IrInst *i, uint32_t k) {
    switch (i->op) {
    case IR_ADDRESS_TO_POINTER_OP:
        return false;
    case IR_STORE_OP:
        return k == 1;
    case IR_COPY_ADDR_OP:
        return k <= 1;
    case IR_LOAD_OP: case IR_LOAD_BORROW_OP: case IR_DESTROY_ADDR_OP:
    case IR_DEALLOC_STACK_OP: case IR_END_ACCESS_OP: case IR_END_BORROW_OP:
    case IR_DEBUG_VALUE_OP: case IR_FIX_LIFETIME_OP: case IR_IS_UNIQUE_OP:
    case IR_INJECT_ENUM_ADDR_OP: case IR_SWITCH_ENUM_ADDR_OP: case IR_SELECT_ENUM_ADDR_OP:
        return k == 0;
    default:
        return local_projection(i->op) == (int)k;
    }
}

/* A local constructed in a nested scope can initialize its still
 * unused parent. Their allocation scopes overlap, but the first use
 * of the parent takes place after the child has been taken and popped. */
static const IrValue *initialized_parent(EmFn *e, const IrInst *alloc) {
    const IrValue *v = alloc->results[0];
    const IrInst *p = alloc->prev;
    while (p && (p->op == IR_STRUCT_EXTRACT_OP || p->op == IR_TUPLE_EXTRACT_OP)) p = p->prev;
    if (!p || p->op != IR_ALLOC_STACK_OP || p->result_count != 1) return NULL;
    const IrValue *parent = p->results[0];
    const EmHome *h = e->homes + parent->id;
    if (parent->ty != v->ty || h->kind != EM_HOME_FRAME_ADDR || !h->offset ||
        (h->offset & EM_BUFFER) || h->size != e->homes[v->id].size ||
        h->align != e->homes[v->id].align) return NULL;
    const TlInfo *t = tl_info(e->cx, v->ty, e->f->generics);
    if (!t || !t->is.known || !t->fixed || !t->takable || t->is.address_only || t->addressable) return NULL;
    unsigned limit = 64;
    for (p = alloc->next; p && limit--; p = p->next) {
        for (uint32_t k = 0; k < p->operand_count; ++k) {
            if (p->operands[k] != parent) continue;
            if (p->op != IR_STORE_OP || p->operand_count != 2 || k != 1 || !(p->at.flags & IR_F_INIT) ||
                (p->at.flags & IR_F_ASSIGN)) return NULL;
            const IrInst *take = p->operands[0]->def;
            if (!take || take->block != p->block || take->op != IR_LOAD_OP ||
                !(take->at.flags & IR_F_TAKE) || (take->at.flags & IR_F_COPY) ||
                take->operand_count != 1 || take->operands[0] != v ||
                !take->next || take->next->op != IR_DEALLOC_STACK_OP ||
                take->next->operand_count != 1 || take->next->operands[0] != v) return NULL;
            return parent;
        }
    }
    return NULL;
}

/* A nested copy with independent ownership can use the source bytes
 * until it is popped. Check every path, including uses of field addresses
 * formed before the copy. The copy and destroy still adjust references. */
static bool readonly_scope(const IrInst *init, const IrValue *src, const IrValue *dst,
                           uint32_t *budget) {
    const IrBlock *queue[32] = {init->block};
    unsigned end = 1;
    for (unsigned j = 0; j < end; ++j) {
        const IrBlock *bb = queue[j];
        const IrInst *i = j ? bb->first : init->next;
        for (; i; i = i->next) {
            if (!*budget) return false;
            --*budget;
            if (i->op == (dst->is_addr ? IR_DEALLOC_STACK_OP : IR_DESTROY_VALUE_OP) &&
                i->operand_count == 1 && i->operands[0] == dst) break;
            for (uint32_t k = 0; k < i->operand_count; ++k) {
                const IrValue *v = i->operands[k];
                if (v == dst && !dst->is_addr) return false;
                if (!v->is_addr) continue;
                for (unsigned n = 0; v->def; ++n) {
                    int idx = local_projection(v->def->op);
                    if (idx < 0) break;
                    if (n >= 32 || (uint32_t)idx >= v->def->operand_count) return false;
                    v = v->def->operands[idx];
                }
                if (v != src && v != dst) continue;
                if (k) return false;
                switch (i->op) {
                case IR_STRUCT_ELEMENT_ADDR_OP: case IR_TUPLE_ELEMENT_ADDR_OP:
                case IR_LOAD_BORROW_OP: case IR_DEBUG_VALUE_OP: case IR_FIX_LIFETIME_OP:
                    break;
                case IR_LOAD_OP: case IR_COPY_ADDR_OP:
                    if (i->at.flags & IR_F_TAKE) return false;
                    break;
                case IR_DESTROY_ADDR_OP:
                    if (i->operands[0] != dst) return false;
                    break;
                default: return false;
                }
            }
        }
        if (i) continue;
        if (!bb->last || (bb->last->at.succ_count ? !bb->last->at.succs :
                          bb->last->op != IR_UNREACHABLE_OP)) return false;
        for (uint32_t k = 0; k < bb->last->at.succ_count; ++k) {
            const IrBlock *to = bb->last->at.succs[k].block;
            if (!to || to == init->block) return false;
            unsigned l = 0;
            while (l < end && queue[l] != to) ++l;
            if (l < end) continue;
            if (end == sizeof queue / sizeof queue[0]) return false;
            queue[end++] = to;
        }
    }
    return true;
}

static const IrValue *snapshot_source(EmFn *e, const IrInst *alloc, const uint32_t *groups,
                                       const bool *passed, uint32_t *budget) {
    const IrValue *dst = alloc->results[0];
    const IrInst *init = alloc->next;
    if (!init || init->operand_count != 2 || init->operands[1] != dst ||
        !(init->at.flags & IR_F_INIT) || (init->at.flags & (IR_F_ASSIGN | IR_F_TAKE))) return NULL;
    const IrValue *src = init->operands[0];
    if (init->op == IR_STORE_OP) {
        const IrInst *p = alloc->prev;
        while (p && p->op == IR_ALLOC_STACK_OP) p = p->prev;
        if (!p || p != src->def || src->uses != 1 || p->op != IR_LOAD_OP ||
            !(p->at.flags & IR_F_COPY) || p->operand_count != 1) return NULL;
        src = p->operands[0];
    } else if (init->op != IR_COPY_ADDR_OP) return NULL;
    if (src == dst || src->ty != dst->ty || !src->def || src->def->op != IR_ALLOC_STACK_OP ||
        !groups[src->id] || passed[src->id] || e->homes[src->id].size != e->homes[dst->id].size ||
        e->homes[src->id].align < e->homes[dst->id].align || !em_readonly_copy(e, src->ty) ||
        !readonly_scope(init, src, dst, budget)) return NULL;
    return src;
}

/* A loaded copy with a single borrow followed by destruction needs
 * independent ownership but no separate bytes while the source is fixed. */
static void share_load(EmFn *e, const IrInst *i, uint32_t *group, const bool *passed, uint32_t *budget) {
    const IrValue *v = i->results[0], *base = i->operands[0];
    const EmHome *h = e->homes + base->id, *d = e->homes + v->id;
    if (!group[base->id] || passed[base->id] || v->uses != 2 || v->own != IR_OWNED ||
        v->ty != base->ty || h->size <= 8 || h->size > 64 || h->size != d->size ||
        h->align < d->align || d->kind != EM_HOME_SLOT || (d->offset & EM_BUFFER) ||
        !d->offset || em_reg_of(e, v) || em_fp_reg_of(e, v)) return;
    const IrInst *use = i->next;
    if (use && use->op == IR_FUNCTION_REF_OP) use = use->next;
    if (!use) return;
    if (use->op == IR_APPLY_OP && use->operand_count == 2 && use->operands[1] == v) {
        if (!use->operands[0]->def || use->operands[0]->def->op != IR_FUNCTION_REF_OP) return;
        const AbiCall *c = em_call_plan(e, use);
        const IrSlotTy *p = c && c->applied ? ir_arg_slot(c->applied, 0) : NULL;
        if (!p || p->conv != IR_IN_GUARANTEED) return;
    } else if (use->op != IR_BEGIN_BORROW_OP || use->operand_count != 1 || use->operands[0] != v) return;
    if (em_readonly_copy(e, base->ty) && readonly_scope(use, base, v, budget))
        group[v->id] = group[base->id];
}

/* A single incoming edge needs no snapshot of a fixed aggregate
 * taken just before it. Give the load the parameter as its result so
 * its home stays live through all uses, including in nested loops. */
static void transfer_take(EmFn *e, IrBlock *bb, uint32_t **transfer) {
    if (bb->params.count != 1 || bb->preds.count != 1) return;
    IrBlock *from = bb->preds.items[0];
    IrInst *br = from->last;
    if (bb == from || !br || br->op != IR_BR_OP || br->operand_count != 1 ||
        br->at.succ_count != 1 || br->at.succs[0].block != bb ||
        br->at.succs[0].first || br->at.succs[0].count != 1) return;
    IrValue *v = br->operands[0], *arg = bb->params.items[0];
    IrInst *load = v->def, *pop = br->prev;
    if (v->uses != 1 || v->ty != arg->ty || v->own != IR_OWNED || arg->own != IR_OWNED ||
        v->is_addr || arg->is_addr || arg == e->f->self_from || v == e->f->self_from ||
        !load || load->op != IR_LOAD_OP || !(load->at.flags & IR_F_TAKE) ||
        (load->at.flags & IR_F_COPY) || load->operand_count != 1 || load->result_count != 1 ||
        !pop || pop->op != IR_DEALLOC_STACK_OP || pop->prev != load ||
        pop->operand_count != 1 || pop->operands[0] != load->operands[0]) return;
    const IrValue *src = load->operands[0];
    if (!src->def || src->def->op != IR_ALLOC_STACK_OP || src->ty != arg->ty) return;
    const TlInfo *t = tl_info(e->cx, v->ty, e->f->generics);
    if (!t || !t->is.known || !t->fixed || !t->takable || t->is.address_only ||
        t->addressable || t->size <= 8 || t->size > 64) return;
    if (!*transfer) *transfer = ONE_NEW_N(e->cx->scratch, uint32_t, e->f->value_count);
    uint32_t *dest = *transfer + src->id;
    *dest = *dest ? UINT32_MAX : arg->id + 1;
    arg->def = load;
    arg->block = from;
    load->results = bb->params.items;
    v->uses = 0;
    bb->params.count = br->operand_count = br->at.succs[0].count = 0;
}

/* Track the actual allocation stack at every edge. A use interval ending
 * at the last direct reference would miss live fields and borrowed data.
 * The top must agree at joins, including backedges. Each immutable parent
 * link names the stack as it was before that allocation. IDs use a bias
 * of one, leaving zero for the empty stack and unshared homes. */
static uint32_t *local_slot_groups(EmFn *e, const uint32_t *transfer) {
    const IrFunc *f = e->f;
    if (e->plan->fast_tail || e->em->debug || !f->blocks.count || !f->value_count ||
        !f->block_count || f->blocks.items[0]->id >= f->block_count ||
        f->block_count > 2048 || f->value_count > 32768) return NULL;
    Arena *a = e->cx->scratch;
    uint32_t count = 0, *group = NULL;
    for (uint32_t b = 0; b < f->blocks.count; ++b) {
        for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            if (i->op != IR_ALLOC_STACK_OP || i->result_count != 1) continue;
            const IrValue *v = i->results[0];
            const EmHome *h = e->homes + v->id;
            if (h->kind != EM_HOME_FRAME_ADDR || !h->size || !h->offset || (h->offset & EM_BUFFER) ||
                em_slot_reg_of(e, v) || em_fp_slot_reg_of(e, v)) continue;
            if (!group) group = ONE_NEW_N(a, uint32_t, f->value_count);
            group[v->id] = v->id + 1;
            if (++count > 1024) return NULL;
        }
    }
    if (!count) return NULL;
    bool *passed = ONE_NEW_N(a, bool, f->value_count);
    bool *whole = ONE_NEW_N(a, bool, f->value_count);
    for (uint32_t b = 0; b < f->blocks.count; ++b) {
        for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            for (uint32_t k = 0; k < i->operand_count; ++k) {
                const IrValue *v = i->operands[k];
                if (i->op == IR_LOAD_OP && !k && group[v->id] && (i->at.flags & IR_F_TRIVIAL))
                    whole[v->id] = true;
                if (!v->is_addr || scoped_use(i, k)) continue;
                for (unsigned depth = 0; v->def; ++depth) {
                    int p = local_projection(v->def->op);
                    if (p < 0) break;
                    if (depth >= 32 || (uint32_t)p >= v->def->operand_count) return NULL;
                    v = v->def->operands[p];
                }
                /* An immediate cast back to an address keeps the root
                 * visible to every remaining use. Allow this only for
                 * a dedicated slot taken at the end of its lifetime. */
                if (transfer && transfer[v->id] && transfer[v->id] != UINT32_MAX && !k &&
                    i->op == IR_ADDRESS_TO_POINTER_OP && i->result_count == 1 &&
                    i->results[0]->uses == 1 && i->next && i->next->op == IR_POINTER_TO_ADDRESS_OP &&
                    i->next->operand_count == 1 && i->next->operands[0] == i->results[0]) continue;
                /* Keep call arguments separate so one indirect use never
                 * hides a purely local slot from later store elimination. */
                if ((i->op == IR_APPLY_OP || i->op == IR_TRY_APPLY_OP || i->op == IR_BEGIN_APPLY_OP) &&
                    k && k < ir_own_operands(i)) passed[v->id] = true;
                else group[v->id] = 0;
            }
        }
    }

    uint32_t *parent = ONE_NEW_N(a, uint32_t, f->value_count);
    uint32_t *busy = ONE_NEW_N(a, uint32_t, f->value_count);
    uint32_t *slots = ONE_NEW_N(a, uint32_t, count);
    uint32_t *in = ONE_NEW_N(a, uint32_t, f->block_count);
    for (uint32_t b = 0; b < f->block_count; ++b) in[b] = UINT32_MAX;
    const IrBlock **queue = ONE_NEW_N(a, const IrBlock *, f->block_count);
    queue[0] = f->blocks.items[0];
    in[queue[0]->id] = 0;
    /* Bound all copy-scope walks together, even in deeply nested code. */
    uint32_t tail = 1, nslots = 0, budget = 8192;
    for (uint32_t b = 0; b < tail; ++b) {
        const IrBlock *bb = queue[b];
        uint32_t top = in[bb->id];
        for (const IrInst *i = bb->first; i; i = i->next) {
            if (budget && i->op == IR_LOAD_OP && i->result_count == 1 && i->operand_count == 1 &&
                (i->at.flags & IR_F_COPY) && e->cx->options->optimize == ONE_LEVEL_SPEED)
                share_load(e, i, group, passed, &budget);
            if (i->op == IR_DEALLOC_STACK_OP && i->operand_count) {
                uint32_t v = i->operands[0]->id;
                if (!group[v]) continue;
                if (top != v + 1) return NULL;
                top = parent[v];
            } else if (i->op == IR_ALLOC_STACK_OP && i->result_count == 1) {
                uint32_t v = i->results[0]->id;
                if (!group[v]) continue;
                const EmHome *h = e->homes + v;
                /* A single final take can keep this dedicated local
                 * past the pop. Never assign it to another allocation. */
                if (transfer && transfer[v] && transfer[v] != UINT32_MAX) {
                    const EmHome *d = &e->homes[transfer[v] - 1];
                    if (d->kind == EM_HOME_SLOT && d->offset && !(d->offset & EM_BUFFER) &&
                        h->size == d->size && h->align >= d->align) {
                        group[transfer[v] - 1] = group[v];
                        parent[v] = top;
                        top = v + 1;
                        continue;
                    }
                }
                const IrValue *dst = NULL;
                if (!passed[v] && h->size > 8 && h->size <= 64 &&
                    e->cx->options->optimize == ONE_LEVEL_SPEED) {
                    dst = initialized_parent(e, i);
                    if (!dst && budget) dst = snapshot_source(e, i, group, passed, &budget);
                }
                if (dst) {
                    group[v] = group[dst->id] ? group[dst->id] : dst->id + 1;
                    parent[v] = top;
                    top = v + 1;
                    continue;
                }
                for (uint32_t t = top; t; t = parent[t - 1]) busy[group[t - 1] - 1] = v + 1;
                uint32_t j = 0;
                for (; j < nslots; ++j) {
                    uint32_t id = slots[j];
                    const EmHome *other = e->homes + id;
                    /* A call filling a projected aggregate need not keep
                     * unrelated fields from a full-width reader live. */
                    if (busy[id] == v + 1 || passed[id] != passed[v] ||
                        (passed[v] && h->size >= 32 && whole[id] != whole[v]) ||
                        h->size != other->size || h->align != other->align) continue;
                    group[v] = id + 1;
                    break;
                }
                if (j == nslots) slots[nslots++] = v;
                parent[v] = top;
                top = v + 1;
            }
        }
        const IrInst *term = bb->last;
        if (!term || (term->at.succ_count && !term->at.succs)) return NULL;
        if (top && !term->at.succ_count && term->op != IR_UNREACHABLE_OP) return NULL;
        for (uint32_t k = 0; k < term->at.succ_count; ++k) {
            const IrBlock *to = term->at.succs[k].block;
            if (!to || to->id >= f->block_count) return NULL;
            if (in[to->id] == UINT32_MAX) {
                in[to->id] = top;
                queue[tail++] = to;
            } else if (in[to->id] != top) return NULL;
        }
    }
    /* A dedicated allocation has no later local occupying its bytes.
     * When a bitwise take immediately retires it, keep those bytes for
     * the resulting value and its borrows. Shared slots must still be
     * available at the end of the allocation's original lifetime. */
    if (e->cx->options->optimize == ONE_LEVEL_SPEED) {
        for (uint32_t b = 0; b < f->blocks.count; ++b) {
            for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
                if (i->op != IR_LOAD_OP || i->operand_count != 1 || i->result_count != 1 ||
                    !(i->at.flags & IR_F_TAKE) || (i->at.flags & IR_F_COPY) ||
                    !i->next || i->next->op != IR_DEALLOC_STACK_OP || i->next->operand_count != 1) continue;
                const IrValue *addr = i->operands[0], *v = i->results[0];
                if (i->next->operands[0] != addr || group[addr->id] || v->own != IR_OWNED ||
                    v->is_addr || v->ty != addr->ty || !addr->def || addr->def->op != IR_ALLOC_STACK_OP ||
                    em_reg_of(e, v) || em_fp_reg_of(e, v)) continue;
                const EmHome *h = &e->homes[addr->id], *d = &e->homes[v->id];
                if (h->kind != EM_HOME_FRAME_ADDR || d->kind != EM_HOME_SLOT ||
                    !h->offset || !d->offset || ((h->offset | d->offset) & EM_BUFFER) ||
                    h->size <= 8 || h->size != d->size || h->align < d->align) continue;
                const TlInfo *t = tl_info(e->cx, v->ty, f->generics);
                if (t && t->fixed && t->is.known && t->takable && !t->addressable && !t->is.address_only)
                    group[v->id] = addr->id + 1;
            }
        }
    }
    return group;
}

/* A borrow is an immutable view of storage that outlives it. Pin that
 * storage through the last use of the view. Do not give shared storage
 * to a consumer that can alter a tag or pass it on a block edge. */
static uint32_t *borrow_groups(EmFn *e, uint32_t *group) {
    const IrFunc *f = e->f;
    if (e->plan->fast_tail || e->em->debug || !f->value_count || f->value_count > 32768) return group;
    Arena *a = e->cx->scratch;
    uint32_t *src = NULL;
    bool *other = ONE_NEW_N(a, bool, f->value_count);
    for (uint32_t b = 0; b < f->blocks.count; ++b) {
        for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            if (i->op == IR_APPLY_OP && joined_result(e, i)) {
                /* Pin the entire tuple before compaction so it cannot
                 * overlap any input still in use during the call. */
                if (!group) group = ONE_NEW_N(a, uint32_t, f->value_count);
                uint32_t id = i->next->results[0]->id;
                group[id] = id + 1;
                for (uint32_t k = 0; k < i->result_count; ++k)
                    group[i->results[k]->id] = id + 1;
            }
            bool field = i->op == IR_STRUCT_EXTRACT_OP || i->op == IR_TUPLE_EXTRACT_OP;
            if ((i->op == IR_BEGIN_BORROW_OP || i->op == IR_LOAD_BORROW_OP || field) &&
                i->operand_count == 1 && i->result_count == 1) {
                const IrValue *from = i->operands[0], *to = i->results[0];
                const EmHome *h = &e->homes[from->id], *d = &e->homes[to->id];
                if (to->is_addr || to->own != IR_GUARANTEED ||
                    d->kind != EM_HOME_SLOT || !d->offset || !h->offset ||
                    ((h->offset | d->offset) & EM_BUFFER) || !d->size || h->size < d->size ||
                    h->align < d->align || em_reg_of(e, to) || em_fp_reg_of(e, to)) continue;
                if (field) {
                    /* A borrowed initial field shares the base address.
                     * The group leader retains the full allocation. */
                    uint32_t off;
                    if (!tl_field_offset(e->cx, from->ty, i->at.decl, i->at.index, f->generics, &off) || off)
                        continue;
                } else if (from->ty != to->ty || h->size != d->size) continue;
                if (i->op == IR_LOAD_BORROW_OP) {
                    if (!group || !group[from->id] || h->kind != EM_HOME_FRAME_ADDR) continue;
                } else if (from->is_addr || h->kind != EM_HOME_SLOT ||
                           em_reg_of(e, from) || em_fp_reg_of(e, from)) continue;
                if (!src) src = ONE_NEW_N(a, uint32_t, f->value_count);
                src[to->id] = from->id + 1;
            }
            switch (i->op) {
            case IR_DEBUG_VALUE_OP: case IR_FIX_LIFETIME_OP:
            case IR_BEGIN_BORROW_OP: case IR_END_BORROW_OP:
            case IR_STRUCT_EXTRACT_OP: case IR_TUPLE_EXTRACT_OP: case IR_COPY_VALUE_OP:
                continue;
            default:
                for (uint32_t k = 0; k < i->operand_count; ++k)
                    other[i->operands[k]->id] = true;
            }
        }
    }
    if (!src) return group;
    if (!group) group = ONE_NEW_N(a, uint32_t, f->value_count);
    for (uint32_t v = 0; v < f->value_count; ++v) {
        if (!src[v] || other[v]) continue;
        uint32_t root = src[v] - 1;
        for (unsigned n = 0; src[root] && !other[root] && n < 32; ++n)
            root = src[root] - 1;
        if (src[root] && !other[root]) continue;
        group[v] = group[root] ? group[root] : root + 1;
    }
    return group;
}

/* After compaction a field of a fixed local can use the frame offset on
 * every path. No address needs to be saved and reloaded across branches. */
static void locate_local_fields(EmFn *e) {
    const IrFunc *f = e->f;
    for (uint32_t b = 0; b < f->blocks.count; ++b) {
        for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            if (i->op == IR_APPLY_OP && i->result_count > 1) {
                const AbiResults *r = joined_result(e, i);
                if (!r) continue;
                uint32_t base = e->homes[i->next->results[0]->id].offset;
                /* The group shares the base only if compaction succeeded. */
                if (e->homes[i->results[0]->id].offset != base) continue;
                for (uint32_t k = 0; k < r->count; ++k)
                    e->homes[i->results[k]->id].offset = base - r->slots[k].offset;
                continue;
            }
            if (i->op != IR_STRUCT_ELEMENT_ADDR_OP && i->op != IR_TUPLE_ELEMENT_ADDR_OP) continue;
            const IrValue *base = i->operands[0], *v = i->results[0];
            const EmHome *h = &e->homes[base->id];
            if (h->kind != EM_HOME_FRAME_ADDR || em_reg_of(e, v) ||
                em_slot_reg_of(e, base) || em_fp_slot_reg_of(e, base)) continue;
            uint32_t field;
            if (!tl_field_offset(e->cx, base->ty, i->at.decl, i->at.index, f->generics, &field)) continue;
            const TlInfo *t = tl_info(e->cx, v->ty, f->generics);
            if (!t || !t->fixed || !t->size || t->size > h->size ||
                field > h->size - t->size || field >= h->offset) continue;
            e->homes[v->id] = (EmHome){EM_HOME_FRAME_ADDR, h->offset - field, t->size, t->align};
        }
    }
}

/* After placement, a sole aggregate edge argument may be in the exact
 * home of its destination. Mark this as an identity move on the private
 * emission copy only. The producer still has its original logical use.
 * Never skip a snapshot of an address or a parallel transfer. */
static void coalesced_edges(EmFn *e) {
    for (uint32_t b = 0; b < e->f->blocks.count; ++b) {
        IrInst *br = e->f->blocks.items[b]->last;
        if (!br || br->op != IR_BR_OP || br->operand_count != 1 || br->at.succ_count != 1) continue;
        const IrSucc *edge = br->at.succs;
        if (edge->first || edge->count != 1 || edge->block->params.count != 1) continue;
        IrValue *v = br->operands[0], *arg = edge->block->params.items[0];
        const EmHome *h = e->homes + v->id, *d = e->homes + arg->id;
        if (v->is_addr || arg->is_addr || v->ty != arg->ty || v->own != IR_NONE || arg->own != IR_NONE ||
            h->kind != EM_HOME_SLOT || d->kind != EM_HOME_SLOT || !h->offset || (h->offset & EM_BUFFER) ||
            h->size <= 8 || h->size != d->size || h->offset != d->offset) continue;
        br->operands[0] = arg;
    }
}
bool em_plan(EmFn *e, EmPlan *p) {
    RaWork *work = em_regalloc_prepare(e);
    IrFunc *f = e->f;
    Arena *a = e->cx->scratch;
    uint32_t *transfer = NULL;
    if (work) {
        for (uint32_t b = 1; b < f->blocks.count; ++b)
            transfer_take(e, f->blocks.items[b], &transfer);
    }
    e->homes = ONE_NEW_N(a, EmHome, f->value_count);
    e->labels = ONE_NEW_N(a, int, f->block_count);
    bool coro = e->frame == EM_CORO, async = e->frame == EM_ASYNC;
    if (!e->abi || (e->abi->resume != NULL) != (coro || async) || e->abi->is_async != async)
        return frame_error(e, ONE_WHY_UNKNOWN, "no call plan for this kind of frame");
    p->base = coro ? 28 : async ? 22 : 29;
    if (e->frame == EM_SYNC) {
        for (uint32_t n = 0; f->generics && n < f->generics->param_count; ++n)
            if (f->generics->params[n].is_pack) p->dynamic_sp = true;
        for (uint32_t j = 0; j < e->abi->arg_count; ++j)
            if (is_pack_abi_arg(e->abi->args[j].kind)) p->dynamic_sp = true;
    }
    if (async) p->frame_bytes = EM_CONTEXT_BYTES;
    if (coro && !em_coro_lasting(e, p)) return frame_error(e, ONE_WHY_BUG, "unfinished block");
    if (!coro && !async && try_fast_tail(e, p)) return em_ok(e);
    bool calls = false, throws = false, frameless_ok = (e->frame == EM_SYNC);
    uint32_t max_holds = 0;
    uint64_t scratch = rounded(e->abi->results.size);
    if (rounded(e->abi->error.size) > scratch) scratch = rounded(e->abi->error.size);
    if (coro && scratch < 208) scratch = 208;    /* argument registers while the buffer is made */
    uint64_t max_edge = 0;
    EmMetaList meta = {0};
    if (e->abi->results.indirect && !reserve_meta(a, &meta, p, 8, 8, &p->result_address)) goto too_large;
    if (e->abi->error.indirect && !ir_sig_error_addr(f->sig) &&
        !reserve_meta(a, &meta, p, 8, 8, &p->error_address)) goto too_large;
    p->arguments = ONE_NEW_N(a, uint32_t, e->abi->arg_count);
    for (uint32_t j = 0; j < e->abi->arg_count; ++j) {
        const AbiArg *arg = &e->abi->args[j];
        if (arg->ir_index == UINT32_MAX && arg->kind != ABI_ARG_RESULT_ADDRESS &&
            arg->kind != ABI_ARG_ERROR_ADDRESS && arg->kind != ABI_ARG_CORO_BUFFER && arg->kind != ABI_ARG_ASYNC_CONTEXT &&
            !(coro ? lasting(p, 8, 8, p->arguments + j) : reserve_meta(a, &meta, p, 8, 8, p->arguments + j)))
            goto too_large;
    }
    /* The class of an object that the function owns, and may release before it needs a generic argument from there. */
    for (uint32_t j = 0; j < e->abi->generic_count; ++j) {
        const AbiGeneric *key = &e->abi->generics[j];
        if (!key->of_instance || key->arg >= e->abi->arg_count || p->arguments[key->arg]) continue;
        const uint32_t at = e->abi->args[key->arg].ir_index, first = ir_sig_first_param(f->sig);
        if (at == UINT32_MAX || at < first || at - first >= f->sig->param_count ||
            f->sig->params[at - first].conv == IR_IN_GUARANTEED) continue;
        if (!(coro ? lasting(p, 8, 8, p->arguments + key->arg) : reserve_meta(a, &meta, p, 8, 8, p->arguments + key->arg)))
            goto too_large;
    }
    if (!opened_elements(e, p, f->opened_count)) goto too_large;      /* those of em_pack.c's own loops */
    for (uint32_t b = 0; b < f->blocks.count; ++b) {
        IrBlock *bb = f->blocks.items[b];
        if (!bb || bb->id >= f->block_count) return frame_error(e, ONE_WHY_BUG, "invalid block id");
        e->labels[bb->id] = em_label(e);
        uint64_t edge = 0;
        for (uint32_t j = 0; j < bb->params.count; ++j) {
            IrValue *v = bb->params.items[j];
            if (!home(e, p, &meta, v)) return false;
            if (b) edge += rounded(e->homes[v->id].size);
        }
        if (edge > max_edge) max_edge = edge;
        for (IrInst *i = bb->first; i; i = i->next) {
            e->state->inst = i;
            if (e->frame == EM_SYNC && !p->dynamic_sp && inst_may_shift_sp_dynamically(i))
                p->dynamic_sp = true;
            if (!references(e, p, i)) return false;
            for (uint32_t j = 0; j < i->result_count; ++j)
                if (!home(e, p, &meta, i->results[j])) return false;
            if (i->op == IR_PARTIAL_APPLY_OP && (i->at.flags & IR_F_ON_STACK) && !stack_closure(e, p, &meta, i))
                return false;
            if (i->op == IR_BEGIN_ACCESS_OP && (i->at.flags & IR_F_DYNAMIC)) {
                if (!p->accesses) p->accesses = ONE_NEW_N(a, uint32_t, f->value_count);
                if (!room_meta(a, &meta, p, i->results[0], 24, 8, &p->accesses[i->results[0]->id])) goto too_large;
            }
            if (i->op == IR_APPLY_OP || i->op == IR_TRY_APPLY_OP || i->op == IR_BEGIN_APPLY_OP) {
                if (i->op == IR_APPLY_OP && em_can_fold_literal_apply(e, i)) {
                    if (!em_ok(e)) return false;
                    continue;
                }
                const AbiCall *c = em_call_plan(e, i);
                if (!c) return em_ok(e) && frame_error(e, ONE_WHY_UNKNOWN, "missing callee layout");
                if (e->frame == EM_SYNC && !p->dynamic_sp) {
                    for (uint32_t j = 0; j < c->arg_count; ++j)
                        if (is_pack_abi_arg(c->args[j].kind)) p->dynamic_sp = true;
                }
                if (!c->is_async && c->stack_size > p->outgoing_bytes) p->outgoing_bytes = c->stack_size;
                if (i->op == IR_BEGIN_APPLY_OP && (!i->result_count || !lent_arguments(e, p, &meta, i, c)))
                    return frame_error(e, ONE_WHY_UNSUPPORTED, "no room for the arguments of a coroutine");
                uint64_t needed = call_space(e, i, c);
                if (needed > scratch) scratch = needed;
                throws |= c->may_throw;
                bool tail = i->op == IR_APPLY_OP && em_call_can_tail(e, i, c);
                bool tail_hidden = false;
                for (uint32_t j = 0; tail && j < c->arg_count; ++j)
                    if (c->args[j].ir_index == UINT32_MAX && c->args[j].kind != ABI_ARG_RESULT_ADDRESS)
                        tail_hidden = true;
                bool tail_no_call = tail && !tail_hidden;
                if (!tail_no_call) calls = true;
                if (!is_frameless_safe_op(e, i, tail_no_call)) frameless_ok = false;
            } else {
                if (i->op == IR_EXTRACT_EXECUTOR_OP) calls = true;         /* passes self */
                if (!is_frameless_safe_op(e, i, false)) frameless_ok = false;
            }
            if (!opens(e, p, i)) goto too_large;
            uint64_t space = instruction_space(e, i, &max_holds);
            if (!em_ok(e)) return false;
            if (space > scratch) scratch = space;
        }
    }
    e->state->inst = NULL;
    uint32_t saves = 0;
    if (async) {
        for (unsigned r = 19; r <= 28; ++r)                                /* every piece saves them itself, all or none */
            p->saved[r] = max_holds && (r < 20 || r > 22);
    } else {
        bool need_20 = calls;
        bool need_21 = throws && !e->abi->may_throw;
        bool need_base = p->base != 29;                                    /* coro keeps buffer in x28 */
        if (need_20) saves |= 1u << 20;
        if (need_21) saves |= 1u << 21;
        if (need_base) saves |= 1u << p->base;
        uint32_t avail = (need_20 ? 1u : 0u) + (need_base ? 1u : 0u);      /* x19 pairs with x20; x27 pairs with x28 */
        if (max_holds > avail) {
            uint32_t rem = max_holds - avail;
            static const uint32_t pairs[] = {23, 25, 27, 19};              /* prefer 2-reg pairs so 2 holds cost 1 pair */
            for (size_t k = 0; k < sizeof(pairs) / sizeof(pairs[0]) && rem > 0; ++k) {
                uint32_t r = pairs[k];
                if (saves >> r & 3u) continue;
                saves |= 1u << r;
                uint32_t gain = (r == 19 || r + 1 == p->base) ? 1u : 2u;
                rem = gain >= rem ? 0 : rem - gain;
            }
        }
        uint32_t fp_saves = 0;
        em_regalloc_allocate(e, p, max_holds, &saves, &fp_saves, work);
        save_pairs(p, saves);
        for (uint32_t r = 8; r < 16; r += 2) {
            if (!((fp_saves >> r) & 3u)) continue;
            p->fp_saved[r] = p->save_bytes + 8;
            p->fp_saved[r + 1] = p->save_bytes += 16;
        }
    }
    if (scratch > UINT32_MAX || max_edge > UINT32_MAX - scratch) goto too_large;
    scratch += max_edge;
    if (coro) {
        const AbiResults *y = &e->abi->resume->yields;
        for (uint32_t n = 0; n < y->piece_count && !y->indirect; ++n) {
            if (y->spots[n].where != ABI_MEMORY) continue;
            /* At most four words, one after the other. */
            if (!p->yielded && !lasting(p, 32, 8, &p->yielded)) goto too_large;
            if (y->pieces[n].size <= 8) continue;
            if (!lasting(p, 32, 16, &p->yielded)) goto too_large;
            break;
        }
        if (p->buffer_bytes > EM_CALLER_BYTES) p->buffer_owned = true;
    }
    p->scratch_bytes = (uint32_t)scratch;
    if (e->frame == EM_SYNC && p->base == 29 && !p->dynamic_sp && !e->em->dbg &&
        e->cx->options && e->cx->options->optimize != ONE_LEVEL_NONE) {
        /* The opened array can move as we scan instructions. Only record
         * pointers to its offsets after the last entry has been added. */
        for (uint32_t k = 0; k < p->opened_count; ++k) {
            EmOpened *o = &p->opened[k];
            meta_record(a, &meta, &o->offset, opened_size(o), 8);
        }
        uint32_t **m_slots = meta.count ? ONE_NEW_N(a, uint32_t *, meta.count) : NULL;
        uint32_t *m_sizes = meta.count ? ONE_NEW_N(a, uint32_t, meta.count) : NULL;
        uint32_t *m_aligns = meta.count ? ONE_NEW_N(a, uint32_t, meta.count) : NULL;
        for (uint32_t k = 0; k < meta.count; ++k) {
            m_slots[k] = meta.items[k].slot;
            m_sizes[k] = meta.items[k].size;
            m_aligns[k] = meta.items[k].align;
        }
        const uint32_t *groups = borrow_groups(e, local_slot_groups(e, transfer));
        if (!em_regalloc_compact_frame(e, p, m_slots, m_sizes, m_aligns, meta.count, work, groups)) {
            if (!reserve(p, p->scratch_bytes, 16, &p->scratch_offset)) goto too_large;
        }
        if (!p->fast_tail && e->cx->options->optimize == ONE_LEVEL_SPEED) {
            locate_local_fields(e);
            if (!e->em->debug) {
                em_place_aggregates(e, groups);
                if (work) coalesced_edges(e);
            }
        }
    } else {
        if (!reserve(p, p->scratch_bytes, 16, &p->scratch_offset)) goto too_large;
    }
    if (p->outgoing_bytes > UINT32_MAX - p->frame_bytes) goto too_large;
    if (!async) p->frame_bytes += p->outgoing_bytes;
    if (p->save_bytes > UINT32_MAX - p->frame_bytes) goto too_large;
    p->frame_bytes += p->save_bytes;
    if (!async) {
        if (p->frame_bytes > UINT32_MAX - 15u) goto too_large;
        p->frame_bytes = (p->frame_bytes + 15u) & ~15u;
    }
    if (frameless_ok && e->frame == EM_SYNC && p->save_bytes == 0 && !calls && p->frame_bytes < 4096) {
        p->frameless = true;
        p->base = 31;
    }
    return em_ok(e);
too_large:
    return frame_error(e, ONE_WHY_UNSUPPORTED, "native frame exceeds the offset range");
}

static uint32_t owner_slot(EmFn *e, const IrValue *v) {
    if (!v || v->id >= e->f->value_count || !e->plan->owners || !e->plan->owners[v->id]) {
        frame_error(e, ONE_WHY_BUG, "missing dynamic storage owner");
        return 0;
    }
    return e->plan->owners[v->id];
}

static bool emit_one_dyn_alloc_helper(EmModule *em, const char *sym, const char *alloc_fn) {
    MeBuilder *me = em->me;
    const int idx = me_find_sym(me, sym);
    if (idx < 0 || me->syms[idx].sec_idx >= 0) return true;
    const int text = em->cg->secs.text;
    uint32_t start = 0;
    if (!em_define_symbol(em, one_no_loc(), sym, IR_SHARED, text, 2, &start)) return false;
    /* In:  x0 = size, x1 = align_mask
     * Out: x0 = aligned_ptr, x1 = raw_ptr (for free / swift_task_dealloc) */
    me_emit_u32(me, text, 0xA9BF7BFDu); /* stp  x29, x30, [sp, #-16]! */
    me_emit_u32(me, text, 0x910003FDu); /* mov  x29, sp */
    me_emit_u32(me, text, 0xD10043FFu); /* sub  sp, sp, #16 */
    me_emit_u32(me, text, 0xF90003E1u); /* str  x1, [sp] */
    me_emit_u32(me, text, 0xAB010000u); /* adds x0, x0, x1 */
    me_emit_u32(me, text, 0x54000043u); /* b.lo +8 */
    me_emit_u32(me, text, 0xD4200020u); /* brk  #1 */
    me_emit_u32(me, text, 0xB5000040u); /* cbnz x0, +8 */
    me_emit_u32(me, text, 0xD2800020u); /* mov  x0, #1 */
    me_emit_bl(me, text, alloc_fn);
    me_emit_u32(me, text, 0xB5000040u); /* cbnz x0, +8 */
    me_emit_u32(me, text, 0xD4200020u); /* brk  #1 */
    me_emit_u32(me, text, 0xF94003E2u); /* ldr  x2, [sp] */
    me_emit_u32(me, text, 0xAA0003E1u); /* mov  x1, x0 */
    me_emit_u32(me, text, 0x8B020000u); /* add  x0, x0, x2 */
    me_emit_u32(me, text, 0x8A220000u); /* bic  x0, x0, x2 */
    me_emit_u32(me, text, 0x910003BFu); /* mov  sp, x29 */
    me_emit_u32(me, text, 0xA8C17BFDu); /* ldp  x29, x30, [sp], #16 */
    me_emit_u32(me, text, 0xD65F03C0u); /* ret */
    if (!me_ok(me)) return em_object_error(em->cx, me, one_no_loc());
    return em_range(em, (EmRange){.kind = EM_RANGE_CODE, .section = text,
                                  .start = start, .end = (uint32_t)me->secs[text].len,
                                  .symbol = sym, .says_saves = true, .saves = 0});
}

/* Outlined map leaves share the ordinary thin calling convention. The
 * optimizer supplies a postfix expression over element loads (0..3) and
 * broadcasts (x,y). Validate both the expression and its signature before
 * defining the local code. No registers need saving in these leaves. */
typedef struct MapCode {
    const char *expr;
    bool fp, wide;
    uint32_t streams, scalars, ops, inputs;
    uint32_t words[256], count;
} MapCode;

static bool map_signature(const IrFunc *f, MapCode *c) {
    static const char prefix[] = "__one_map_v1_";
    if (!f->is_declaration || !f->is_thunk || f->decl || f->linkage != IR_EXTERNAL ||
        !f->symbol || strncmp(f->symbol, prefix, sizeof prefix - 1)) return false;
    const char *kind = f->symbol + sizeof prefix - 1;
    if (!kind[0] || !strchr("dfli", kind[0]) || kind[1] != '_') return false;
    c->fp = *kind == 'd' || *kind == 'f';
    c->wide = *kind == 'd' || *kind == 'l';
    c->expr = kind + 2;
    c->streams = 1;
    uint32_t depth = 0;
    for (const char *p = c->expr; *p; ++p) {
        if (*p >= '0' && *p <= '3') {
            uint32_t k = (uint32_t)(*p - '0');
            c->inputs |= 1u << k;
            if (k >= c->streams) c->streams = k + 1;
            ++depth;
        } else if (*p == 'x' || *p == 'y') {
            if (*p == 'y') c->scalars = 2;
            else if (!c->scalars) c->scalars = 1;
            ++depth;
        } else {
            if (!strchr(c->fp ? "asmdnbrlgLG" : "asmhoelguv", *p) || ++c->ops > 6) return false;
            uint32_t arity = strchr("nbr", *p) ? 1u : 2u;
            if (depth < arity) return false;
            depth -= arity - 1;
        }
        if (depth > 7) return false;
    }
    const IrSig *sig = f->sig;
    if ((!c->inputs && strcmp(c->expr, "x")) || depth != 1 || !sig || sig->rep != IR_REP_THIN ||
        sig->result_count || sig->yield_count || sig->error || sig->async || sig->coro || sig->generics ||
        sig->caller_iso || sig->erased_iso || sig->pseudogeneric || sig->foreign || !sig->params ||
        sig->param_count != 1 + c->streams + c->scalars) return false;
    const char *lane = c->fp ? (c->wide ? "FPIEEE64" : "FPIEEE32") : (c->wide ? "Int64" : "Int32");
    for (uint32_t j = 0; j < sig->param_count; ++j) {
        const IrSlotTy *slot = &sig->params[j];
        const char *type = j == 1 ? "Int64" : j <= c->streams ? "RawPointer" : lane;
        if (slot->conv != IR_IN_TRIVIAL || !ty_is(slot->ty, TY_BUILTIN) ||
            !sv_eq_cstr(slot->ty->as.builtin, type)) return false;
    }
    return true;
}

static void map_word(MapCode *c, uint32_t word) {
    if (c->count < sizeof c->words / sizeof c->words[0]) c->words[c->count] = word;
    ++c->count;
}

static uint32_t map_branch(uint32_t from, uint32_t to, uint32_t condition) {
    return 0x54000000u | (((to - from) & 0x7ffffu) << 5) | condition;
}

/* For the low half of a 64-bit product, only the low-low product and
 * the low 32 bits of the two cross products contribute. */
static void map_mul_long(MapCode *c, uint32_t d, uint32_t a, uint32_t b) {
    map_word(c, 0x4ea00802u | (a << 5));                   /* rev64 v2.4s, a */
    map_word(c, 0x0ea12803u | (a << 5));                   /* xtn v3.2s, a */
    map_word(c, 0x0ea12804u | (b << 5));                   /* xtn v4.2s, b */
    map_word(c, 0x4ea09c42u | (b << 16));                  /* mul v2.4s, v2.4s, b */
    map_word(c, 0x4ea2bc42u);                              /* addp v2.4s, v2.4s, v2.4s */
    map_word(c, 0x2ea13840u | d);                          /* shll d.2d, v2.2s, #32 */
    map_word(c, 0x2ea48060u | d);                          /* umlal d.2d, v3.2s, v4.2s */
}

static uint32_t map_math(const MapCode *c, char op, bool vector) {
    if (c->fp) {
        uint32_t size = c->wide ? 1u << 22 : 0;
        switch (op) {
        case 'a': return size | (vector ? 0x4e20d400u : 0x1e202800u);
        case 's': return size | (vector ? 0x4ea0d400u : 0x1e203800u);
        case 'm': return size | (vector ? 0x6e20dc00u : 0x1e200800u);
        case 'd': return size | (vector ? 0x6e20fc00u : 0x1e201800u);
        case 'n': return size | (vector ? 0x6ea0f800u : 0x1e214000u);
        case 'b': return size | (vector ? 0x4ea0f800u : 0x1e20c000u);
        case 'r': return size | (vector ? 0x6ea1f800u : 0x1e21c000u);
        }
    } else {
        uint32_t size = c->wide ? (vector ? 1u << 22 : 1u << 31) : 0;
        switch (op) {
        case 'a': return size | (vector ? 0x4ea08400u : 0x0b000000u);
        case 's': return size | (vector ? 0x6ea08400u : 0x4b000000u);
        case 'm': return size | (vector ? 0x4ea09c00u : 0x1b007c00u);
        case 'h': return vector ? 0x4e201c00u : size | 0x0a000000u;
        case 'o': return vector ? 0x4ea01c00u : size | 0x2a000000u;
        case 'e': return vector ? 0x6e201c00u : size | 0x4a000000u;
        }
    }
    return 0;
}

/* l,g choose between the original operands with an ordered a < b (L,G use <=)
 * comparison. Selecting their bits preserves NaN payloads and the sign
 * of equal zeros. u,v are the unsigned integer variants. */
static void map_select(MapCode *c, char op, bool vector, uint32_t d, uint32_t a, uint32_t b) {
    bool less = op == 'l' || op == 'L' || op == 'u', uns = op == 'u' || op == 'v';
    bool inclusive = op == 'L' || op == 'G';
    uint32_t yes = less ? a : b, no = less ? b : a;
    uint32_t size = c->wide ? 1u << 22 : 0;
    if (vector && !c->fp && !c->wide) {
        uint32_t minmax = (uns ? 0x6ea06400u : 0x4ea06400u) | (less ? 0x800u : 0);
        map_word(c, minmax | (b << 16) | (a << 5) | d);
    } else if (vector) {
        uint32_t gt = c->fp ? (inclusive ? 0x6e20e400u : 0x6ea0e400u) | size :
                      uns ? 0x6ee03400u : 0x4ee03400u;
        map_word(c, gt | (a << 16) | (b << 5) | d);
        map_word(c, 0x6e601c00u | (no << 16) | (yes << 5) | d);
    } else if (c->fp) {
        map_word(c, 0x1e202000u | size | (b << 16) | (a << 5));
        map_word(c, (inclusive ? 0x1e209c00u : 0x1e204c00u) | size | (no << 16) | (yes << 5) | d);
    } else {
        uint32_t sf = c->wide ? 1u << 31 : 0;
        map_word(c, 0x6b00001fu | sf | (b << 16) | (a << 5));
        map_word(c, (uns ? 0x1a803000u : 0x1a80b000u) | sf | (no << 16) | (yes << 5) | d);
    }
}

/* v16..v23 hold pairs of inputs, v24..v29 are expression temporaries.
 * The two independent evaluations leave results in v6 and v7. The scalar
 * integer tail uses x8..x11 for inputs and x12..x17 for temporaries. */
static uint32_t map_eval(MapCode *c, bool vector, uint32_t part) {
    uint32_t stack[7], depth = 0, op = 0;
    bool simd = c->fp || vector;
    for (const char *p = c->expr; *p; ++p) {
        if (*p >= '0' && *p <= '3') {
            uint32_t k = (uint32_t)(*p - '0');
            stack[depth++] = simd ? 16 + 2 * k + part : 8 + k;
        } else if (*p == 'x' || *p == 'y') {
            stack[depth++] = (simd ? 0 : 1 + c->streams) + (uint32_t)(*p - 'x');
        } else {
            uint32_t b = strchr("nbr", *p) ? 0 : stack[--depth];
            uint32_t a = stack[--depth];
            uint32_t d = simd ? (op + 1 == c->ops ? 6 + part : 24 + op) : 12 + op;
            if (strchr("lgLGuv", *p)) map_select(c, *p, vector, d, a, b);
            else if (vector && !c->fp && c->wide && *p == 'm') map_mul_long(c, d, a, b);
            else map_word(c, map_math(c, *p, vector) | (b << 16) | (a << 5) | d);
            stack[depth++] = d;
            ++op;
        }
    }
    return stack[0];
}

static void map_step(MapCode *c, uint32_t vectors) {
    uint32_t size = c->wide ? 8 : 4;
    uint32_t scalar = (c->wide ? 0xc0000000u : 0x80000000u) | (c->fp ? 0x3c000000u : 0x38000000u);
    for (uint32_t k = 0; k < c->streams; ++k) {
        if (!(c->inputs & (1u << k))) continue;
        uint32_t base = k ? 1 + k : 0;
        uint32_t d = vectors || c->fp ? 16 + 2 * k : 8 + k;
        /* Advance read-only cursors on load. Advance the output only on store. */
        uint32_t load;
        if (vectors == 2) load = (k ? 0xacc10000u : 0xad400000u) | ((d + 1) << 10);
        else if (vectors) load = k ? 0x3cc10400u : 0x3dc00000u;
        else load = scalar | (k ? 0x00400400u | (size << 12) : 0x01400000u);
        map_word(c, load | (base << 5) | d);
    }
    uint32_t r = map_eval(c, vectors != 0, 0);
    if (vectors == 2) {
        uint32_t s = map_eval(c, true, 1);
        map_word(c, 0xac810000u | (s << 10) | r);
    } else if (vectors) map_word(c, 0x3c810400u | r);
    else map_word(c, scalar | (size << 12) | 0x400u | r);
}

/* All ranges contain n elements and n * sizeof(element) fits. Equal
 * starts are safe: a step reads all its inputs before writing either
 * output vector. Otherwise require at least that many bytes between
 * starts, comparing addresses without their high tags. Partial overlap
 * runs the scalar body from element zero, preserving forward dependence. */
static bool map_generate(MapCode *c) {
    uint32_t lanes = c->wide ? 2 : 4;
    uint32_t overlap[3], nbranches = 0;
    if (c->streams > 1) {
        map_word(c, c->wide ? 0xd37df028u : 0xd37ef428u);   /* lsl x8, x1, #shift */
        map_word(c, 0x9240dc0au);                          /* and x10, x0, #mask */
        for (uint32_t k = 1; k < c->streams; ++k) {
            map_word(c, 0x9240dc09u | ((k + 1) << 5));     /* and x9, src, #mask */
            map_word(c, 0xeb0a0129u);                      /* subs x9, x9, x10 */
            map_word(c, map_branch(0, 4, 0));              /* b.eq next */
            map_word(c, 0xda892529u);                      /* cneg x9, x9, lo */
            map_word(c, 0xeb08013fu);                      /* cmp x9, x8 */
            overlap[nbranches++] = c->count;
            map_word(c, 0);                                /* b.lo scalar */
        }
    }
    for (uint32_t k = 0; k < c->scalars; ++k) {
        uint32_t src = c->fp ? k : 1 + c->streams + k;
        map_word(c, (c->fp ? 0x4e000400u : 0x4e000c00u) |
                    (c->wide ? 8u : 4u) << 16 | (src << 5) | k);
    }
    uint32_t sub_pair = 0xf1000021u | (2 * lanes << 10);
    map_word(c, sub_pair);
    uint32_t short_run = c->count;
    map_word(c, 0);
    uint32_t loop = c->count;
    map_step(c, 2);
    map_word(c, sub_pair);
    map_word(c, map_branch(c->count, loop, 2));             /* b.hs loop */
    uint32_t remainder = c->count;
    map_word(c, 0x91000021u | (2 * lanes << 10));
    map_word(c, 0xf100003fu | (lanes << 10));               /* cmp x1, #lanes */
    uint32_t last = c->count;
    map_word(c, 0);
    map_step(c, 1);
    map_word(c, 0xd1000021u | (lanes << 10));
    uint32_t tail = c->count;
    map_word(c, 0);                                        /* cbz x1, done */
    map_step(c, 0);
    map_word(c, 0xf1000421u);                              /* subs x1, x1, #1 */
    map_word(c, map_branch(c->count, tail + 1, 1));         /* b.ne scalar */
    uint32_t done = c->count;
    map_word(c, 0xd65f03c0u);
    if (c->count > sizeof c->words / sizeof c->words[0]) return false;
    for (uint32_t k = 0; k < nbranches; ++k)
        c->words[overlap[k]] = map_branch(overlap[k], tail, 3);
    c->words[short_run] = map_branch(short_run, remainder, 3);
    c->words[last] = map_branch(last, tail, 3);
    c->words[tail] = 0xb4000001u | ((done - tail) << 5);
    return true;
}

static bool emit_map_leaves(EmModule *em) {
    if (!em->ir) return true;
    for (uint32_t j = 0; j < em->ir->funcs.count; ++j) {
        const IrFunc *f = em->ir->funcs.items[j];
        if (!f || !f->is_thunk || !f->is_declaration) continue;
        MapCode c = {0};
        if (!map_signature(f, &c)) continue;
        const char *name = one_printf(em->cx->scratch, "_%s", f->symbol);
        int idx = me_find_sym(em->me, name);
        if (idx < 0 || em->me->syms[idx].sec_idx >= 0) continue;
        uint32_t start;
        int text = em->cg->secs.text;
        if (!map_generate(&c))
            return one_refuse(em->cx, ONE_EMIT, ONE_WHY_BUG, ONE_CAP_BASE, f->loc,
                              "map expression exceeded code capacity");
        if (!em_define_symbol(em, f->loc, name, IR_PRIVATE, text, 2, &start)) return false;
        for (uint32_t k = 0; k < c.count; ++k) me_emit_u32(em->me, text, c.words[k]);
        if (!me_ok(em->me)) return em_object_error(em->cx, em->me, f->loc);
        if (!em_range(em, (EmRange){.kind = EM_RANGE_CODE, .section = text, .start = start,
                      .end = start + 4 * c.count, .symbol = name, .says_saves = true})) return false;
    }
    return true;
}

bool em_emit_dyn_alloc_helpers(EmModule *em) {
    if (!em) return false;
    return emit_map_leaves(em) &&
           emit_one_dyn_alloc_helper(em, "_one_dyn_alloc", "_malloc") &&
           emit_one_dyn_alloc_helper(em, "_one_task_dyn_alloc", "_swift_task_alloc");
}

/* Outlined dynamic stack allocation: keep only the raw pointer for free. */
bool em_dynamic_alloc(EmFn *e, const IrValue *owner) {
    uint32_t off = owner_slot(e, owner);
    if (!off) return false;
    em_runtime(e, e->frame == EM_ASYNC ? "one_task_dyn_alloc" : "one_dyn_alloc");
    em_store(e, 1, em_slot(e, off), 8);
    return em_ok(e);
}

bool em_dynamic_free(EmFn *e, const IrValue *owner) {
    uint32_t off = owner_slot(e, owner);
    if (!off) return false;
    em_load(e, 0, em_slot(e, off), 8);
    em_runtime(e, e->frame == EM_ASYNC ? "swift_task_dealloc" : "free");
    return em_ok(e);
}
