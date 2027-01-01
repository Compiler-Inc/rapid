/*
 * ir_effects.c: shared escape analysis, alias/provenance queries, instruction
 * side-effect classification, and module-level interprocedural summaries.
 */
#include "ir_effects.h"

#include <string.h>

static bool is_entry_param(const IrFunc *f, const IrValue *v) {
    return f && v && !v->def && f->blocks.count && v->block == f->blocks.items[0];
}

static bool value_is_escaped(const IrEffects *ef, const IrValue *v) {
    if (!ef || !v || v->id >= ef->value_count) return true;
    return ef->escaped[v->id];
}

static const IrFunc *direct_callee_of(const IrInst *call) {
    if (!call || !call->operand_count) return NULL;
    const IrValue *c = call->operands[0];
    while (c && c->def) {
        switch (c->def->op) {
        case IR_CONVERT_FUNCTION_OP:
        case IR_CONVERT_ESCAPE_OP:
        case IR_THIN_TO_THICK_OP:
        case IR_COPY_VALUE_OP:
        case IR_BEGIN_BORROW_OP:
        case IR_MOVE_VALUE_OP:
            c = c->def->operand_count ? c->def->operands[0] : NULL;
            break;
        case IR_FUNCTION_REF_OP:
            return c->def->at.func;
        default:
            return NULL;
        }
    }
    return NULL;
}

static bool is_projection_op(IrOp op) {
    switch (op) {
    case IR_BEGIN_ACCESS_OP:
    case IR_MARK_UNINIT_OP:
    case IR_CHECK_NONCOPYABLE_OP:
    case IR_UNCHECKED_ADDR_CAST_OP:
    case IR_STRUCT_ELEMENT_ADDR_OP:
    case IR_TUPLE_ELEMENT_ADDR_OP:
    case IR_REF_ELEMENT_ADDR_OP:
    case IR_REF_TAIL_ADDR_OP:
    case IR_INDEX_ADDR_OP:
    case IR_PROJECT_BOX_OP:
    case IR_PROJECT_ERROR_BOX_OP:
    case IR_PROJECT_ENUM_BOX_OP:
    case IR_INIT_ENUM_DATA_ADDR_OP:
    case IR_TAKE_ENUM_DATA_ADDR_OP:
    case IR_ENUM_DATA_ADDR_OP:
    case IR_OPEN_EXISTENTIAL_ADDR_OP:
    case IR_OPEN_EXISTENTIAL_REF_OP:
    case IR_OPEN_ERROR_BOX_OP:
    case IR_PROJECT_BLOCK_STORAGE_OP:
    case IR_MARK_DEPENDENCE_OP:
    case IR_COPY_VALUE_OP:
    case IR_BEGIN_BORROW_OP:
    case IR_MOVE_VALUE_OP:
    case IR_UPCAST_OP:
    case IR_UNCHECKED_REF_CAST_OP:
    case IR_VALUE_CAST_OP:
    case IR_UNCHECKED_OWNERSHIP_OP:
        return true;
    default:
        return false;
    }
}

IrAccessPath ir_effects_path(const IrValue *v) {
    IrAccessPath path = {0};
    if (!v) return path;

    IrPathStep rev[IR_EFFECTS_MAX_PATH];
    uint32_t total_steps = 0;
    bool overflow = false;
    const IrValue *cur = v;
    uint32_t depth = 0;

    for (; depth < 64 && cur && cur->def; depth++) {
        const IrInst *d = cur->def;
        switch (d->op) {
        case IR_STRUCT_ELEMENT_ADDR_OP:
        case IR_REF_ELEMENT_ADDR_OP:
            if (total_steps >= IR_EFFECTS_MAX_PATH) overflow = true;
            rev[total_steps++ % IR_EFFECTS_MAX_PATH] =
                (IrPathStep){.kind = IR_PSTEP_FIELD, .decl = d->at.decl};
            cur = d->operand_count ? d->operands[0] : NULL;
            break;
        case IR_TUPLE_ELEMENT_ADDR_OP:
            if (total_steps >= IR_EFFECTS_MAX_PATH) overflow = true;
            rev[total_steps++ % IR_EFFECTS_MAX_PATH] =
                (IrPathStep){.kind = IR_PSTEP_TUPLE, .index = d->at.index};
            cur = d->operand_count ? d->operands[0] : NULL;
            break;
        case IR_BEGIN_ACCESS_OP:
        case IR_MARK_UNINIT_OP:
        case IR_CHECK_NONCOPYABLE_OP:
        case IR_COPY_VALUE_OP:
        case IR_BEGIN_BORROW_OP:
        case IR_MOVE_VALUE_OP:
        case IR_UPCAST_OP:
        case IR_UNCHECKED_REF_CAST_OP:
        case IR_VALUE_CAST_OP:
        case IR_UNCHECKED_OWNERSHIP_OP:
        case IR_MARK_DEPENDENCE_OP:
        case IR_PROJECT_BOX_OP:
        case IR_OPEN_EXISTENTIAL_REF_OP:
            cur = d->operand_count ? d->operands[0] : NULL;
            break;
        case IR_UNCHECKED_ADDR_CAST_OP:
        case IR_REF_TAIL_ADDR_OP:
        case IR_INDEX_ADDR_OP:
        case IR_PROJECT_ERROR_BOX_OP:
        case IR_PROJECT_ENUM_BOX_OP:
        case IR_INIT_ENUM_DATA_ADDR_OP:
        case IR_TAKE_ENUM_DATA_ADDR_OP:
        case IR_ENUM_DATA_ADDR_OP:
        case IR_OPEN_EXISTENTIAL_ADDR_OP:
        case IR_OPEN_ERROR_BOX_OP:
        case IR_PROJECT_BLOCK_STORAGE_OP:
            path.has_dynamic = true;
            cur = d->operand_count ? d->operands[0] : NULL;
            break;
        default:
            goto done;
        }
    }

done:
    if (depth == 64 && cur && cur->def) {
        /* Exceeded walk cap before reaching the root; prefix is not root-aligned. */
        overflow = true;
        cur = NULL;
    }
    path.root = cur;
    path.truncated = overflow;
    if (cur) {
        uint32_t rev_n = total_steps < IR_EFFECTS_MAX_PATH ? total_steps : IR_EFFECTS_MAX_PATH;
        for (uint32_t i = 0; i < rev_n; i++) {
            path.steps[i] = rev[(total_steps - 1u - i) % IR_EFFECTS_MAX_PATH];
        }
        path.step_count = rev_n;
    }

    if (!cur) {
        path.kind = IR_ROOT_UNKNOWN;
    } else if (!cur->def) {
        path.kind = (cur->block && cur->block->func && cur->block->func->blocks.count &&
                     cur->block == cur->block->func->blocks.items[0])
                        ? IR_ROOT_PARAM
                        : IR_ROOT_UNKNOWN;
    } else {
        switch (cur->def->op) {
        case IR_ALLOC_STACK_OP:
            path.kind = IR_ROOT_STACK;
            break;
        case IR_ALLOC_BOX_OP:
            path.kind = IR_ROOT_BOX;
            break;
        case IR_ALLOC_REF_OP:
        case IR_ALLOC_REF_DYNAMIC_OP:
        case IR_ALLOC_ERROR_BOX_OP:
            path.kind = IR_ROOT_OBJECT;
            break;
        case IR_GLOBAL_ADDR_OP:
        case IR_GLOBAL_INIT_ADDR_OP:
            path.kind = IR_ROOT_GLOBAL;
            break;
        case IR_STRING_LITERAL_OP:
            path.kind = IR_ROOT_STRING;
            break;
        default:
            path.kind = IR_ROOT_UNKNOWN;
            break;
        }
    }
    return path;
}

const IrValue *ir_effects_root(const IrValue *v) {
    return ir_effects_path(v).root;
}

/* ---- Builtin effect classification ---- */

uint32_t ir_effects_builtin(const IrInst *i) {
    if (!i || i->op != IR_BUILTIN_OP) return IR_EFF_UNKNOWN;
    IrBuiltin id = ir_find_builtin(i->at.text);
    switch (id) {
    case IR_BI_NONE:
        return IR_EFF_UNKNOWN;

    /* Pure integer / bitwise / compare / cast / FP arithmetic (no traps, no mem). */
    case IR_BI_ADD: case IR_BI_SUB: case IR_BI_MUL:
    case IR_BI_AND: case IR_BI_OR: case IR_BI_XOR:
    case IR_BI_SHL: case IR_BI_ASHR: case IR_BI_LSHR:
    case IR_BI_SADD_O: case IR_BI_UADD_O:
    case IR_BI_SSUB_O: case IR_BI_USUB_O:
    case IR_BI_SMUL_O: case IR_BI_UMUL_O:
    case IR_BI_CMP: case IR_BI_FCMP:
    case IR_BI_FADD: case IR_BI_FSUB: case IR_BI_FMUL: case IR_BI_FDIV: case IR_BI_FNEG:
    case IR_BI_TRUNC: case IR_BI_SEXT: case IR_BI_ZEXT:
    case IR_BI_TRUNC_OR: case IR_BI_SEXT_OR: case IR_BI_ZEXT_OR:
    case IR_BI_BITCAST: case IR_BI_PTR_TO_INT: case IR_BI_INT_TO_PTR:
    case IR_BI_FPEXT: case IR_BI_FPTRUNC:
    case IR_BI_FP_TO_SI: case IR_BI_FP_TO_UI:
    case IR_BI_SI_TO_FP: case IR_BI_UI_TO_FP:
    case IR_BI_S_TO_S: case IR_BI_S_TO_U:
    case IR_BI_WORD_AT: case IR_BI_IS_NEGATIVE: case IR_BI_BIT_WIDTH:
    case IR_BI_CTLZ: case IR_BI_CTTZ: case IR_BI_CTPOP: case IR_BI_BSWAP:
    case IR_BI_ZERO: case IR_BI_IS_CONSTANT:
    case IR_BI_EXPECT: case IR_BI_IS_SAME: case IR_BI_IS_CONCRETE:
    case IR_BI_ASSERT_CONFIG:
    case IR_BI_VEC_GET: case IR_BI_VEC_SET: case IR_BI_VEC_SHUFFLE:
    case IR_BI_FP_ROUND: case IR_BI_FP_RINT: case IR_BI_FP_NEARBYINT:
    case IR_BI_FP_TRUNC: case IR_BI_FP_FLOOR: case IR_BI_FP_CEIL:
    case IR_BI_FP_ABS: case IR_BI_FP_SQRT: case IR_BI_FP_MAXNUM: case IR_BI_FP_MINNUM:
    case IR_BI_FP_COPYSIGN: case IR_BI_FP_FMA:
    case IR_BI_FP_RECPE: case IR_BI_FP_RECPS: case IR_BI_FP_RSQRTE: case IR_BI_FP_RSQRTS:
    case IR_BI_BRIDGE_BITS: case IR_BI_BRIDGE_CLASS:
        return IR_EFF_NONE;

    /* Optimizer hints/assumptions: no mem effect, do not speculate past guards. */
    case IR_BI_ASSUME:
    case IR_BI_ASSUME_NONNEG:
    case IR_BI_ASSUME_ALIGN:
    case IR_BI_FAST_PATH:
    case IR_BI_PREPARE_INIT:
        return IR_EFF_NON_SPECULATABLE;

    /* Pure metadata/type queries (may call runtime cache, read-only, no trap). */
    case IR_BI_SIZEOF: case IR_BI_STRIDEOF: case IR_BI_ALIGNOF:
    case IR_BI_IS_POD: case IR_BI_IS_BT: case IR_BI_IS_OPTIONAL:
    case IR_BI_CAN_BE_CLASS: case IR_BI_OBJC_ENCODING:
    case IR_BI_OS_AT_LEAST:
        return IR_EFF_READ_MEM;

    /* Trapping integer arithmetic (div/rem by zero, INT_MIN / -1). */
    case IR_BI_SDIV: case IR_BI_UDIV: case IR_BI_SREM: case IR_BI_UREM:
        return IR_EFF_TRAP | IR_EFF_NON_SPECULATABLE;

    /* Unconditional trap. */
    case IR_BI_TRAP:
        return IR_EFF_TRAP | IR_EFF_NON_SPECULATABLE;

    /* Libm FP calls (pure w.r.t. Swift heap, no trap, mark CALL for regalloc/cost). */
    case IR_BI_FREM:
    case IR_BI_FP_SIN: case IR_BI_FP_COS:
    case IR_BI_FP_EXP: case IR_BI_FP_EXP2:
    case IR_BI_FP_LOG: case IR_BI_FP_LOG2: case IR_BI_FP_LOG10:
        return IR_EFF_MAY_CALL;

    /* Memory read-only array/dot builtins. */
    case IR_BI_FP_DOT:
        return IR_EFF_READ_MEM;
    case IR_BI_FP_MATVEC:
    case IR_BI_FP_AFFINE_MAP:
        return IR_EFF_READ_MEM | IR_EFF_WRITE_MEM;

    /* Bulk memory operations. */
    case IR_BI_MEMCPY:
    case IR_BI_MEMMOVE:
    case IR_BI_COPY_ARRAY:
    case IR_BI_TAKE_ARRAY:
    case IR_BI_ASSIGN_COPY:
    case IR_BI_ASSIGN_TAKE:
        return IR_EFF_READ_MEM | IR_EFF_WRITE_MEM | IR_EFF_NON_SPECULATABLE;
    case IR_BI_DESTROY_ARRAY:
        return IR_EFF_READ_MEM | IR_EFF_WRITE_MEM | IR_EFF_RELEASE | IR_EFF_NON_SPECULATABLE;

    /* Allocation / deallocation. */
    case IR_BI_ALLOC_RAW:
        return IR_EFF_ALLOC | IR_EFF_NON_SPECULATABLE;
    case IR_BI_DEALLOC_RAW:
        return IR_EFF_WRITE_MEM | IR_EFF_RELEASE | IR_EFF_NON_SPECULATABLE;
    case IR_BI_STACK_ALLOC:
    case IR_BI_STACK_ALLOC_U:
        return IR_EFF_ALLOC | IR_EFF_NON_SPECULATABLE;
    case IR_BI_STACK_DEALLOC:
        return IR_EFF_NON_SPECULATABLE;

    /* Atomics & fences. */
    case IR_BI_ATOMIC_LOAD:
        return IR_EFF_READ_MEM | IR_EFF_BARRIER | IR_EFF_NON_SPECULATABLE;
    case IR_BI_ATOMIC_STORE:
        return IR_EFF_WRITE_MEM | IR_EFF_BARRIER | IR_EFF_NON_SPECULATABLE;
    case IR_BI_CMPXCHG:
    case IR_BI_ATOMIC_RMW:
        return IR_EFF_READ_MEM | IR_EFF_WRITE_MEM | IR_EFF_BARRIER | IR_EFF_NON_SPECULATABLE;
    case IR_BI_FENCE:
        return IR_EFF_BARRIER | IR_EFF_NON_SPECULATABLE;

    /* Refcount / COW markers. */
    case IR_BI_COW_READ:
        return IR_EFF_READ_MEM;

    /* Everything else conservatively unknown. */
    default:
        return IR_EFF_UNKNOWN;
    }
}

/* ---- Flow-insensitive Escape Analysis ---- */

typedef struct EscEdge {
    uint32_t from; /* if from escapes -> to escapes */
    uint32_t to;
} EscEdge;

static bool is_non_escaping_use(const IrInst *i, uint32_t op_idx) {
    switch (i->op) {
    case IR_DEBUG_VALUE_OP:
    case IR_FIX_LIFETIME_OP:
    case IR_DEALLOC_STACK_OP:
    case IR_END_ACCESS_OP:
    case IR_END_BORROW_OP:
    case IR_DESTROY_VALUE_OP:
    case IR_DESTROY_ADDR_OP:
    case IR_END_LIFETIME_OP:
    case IR_IS_UNIQUE_OP:
    case IR_INIT_FLAG_GET_OP:
    case IR_INIT_FLAG_SET_OP:
    case IR_LOAD_OP:
    case IR_LOAD_BORROW_OP:
    case IR_LOAD_REF_OP:
    case IR_COND_FAIL_OP:
    case IR_SWITCH_ENUM_OP:
    case IR_SWITCH_ENUM_ADDR_OP:
    case IR_SWITCH_VALUE_OP:
    case IR_SELECT_ENUM_OP:
    case IR_SELECT_ENUM_ADDR_OP:
    case IR_COND_BR_OP:
    case IR_DESTROY_NOT_ESCAPED_OP:
    case IR_VALUE_METATYPE_OP:
    case IR_EXISTENTIAL_METATYPE_OP:
    case IR_EXTRACT_EXECUTOR_OP:
    case IR_FUNC_ISOLATION_OP:
        return true;
    case IR_STORE_OP:
    case IR_STORE_REF_OP:
    case IR_STORE_BORROW_OP:
    case IR_ASSIGN_OP:
        return op_idx == 1; /* destination address itself does not escape on store */
    case IR_COPY_ADDR_OP:
        return true; /* handled via propagation edge from src -> dst */
    case IR_STRUCT_EXTRACT_OP:
    case IR_TUPLE_EXTRACT_OP:
    case IR_UNCHECKED_ENUM_DATA_OP:
    case IR_DESTRUCTURE_STRUCT_OP:
    case IR_DESTRUCTURE_TUPLE_OP:
        return true;
    case IR_BUILTIN_OP: {
        IrBuiltin bid = ir_find_builtin(i->at.text);
        if (bid == IR_BI_PTR_TO_INT || bid == IR_BI_INT_TO_PTR) return false;
        if (bid == IR_BI_FP_DOT || bid == IR_BI_FP_MATVEC || bid == IR_BI_FP_AFFINE_MAP) return true;
        uint32_t eff = ir_effects_builtin(i);
        return (eff & (IR_EFF_WRITE_MEM | IR_EFF_MAY_CALL | IR_EFF_UNKNOWN)) == 0;
    }
    case IR_PARTIAL_APPLY_OP:
        return (i->at.flags & IR_F_ON_STACK) != 0;
    default:
        return false;
    }
}

static bool callee_arg_escapes(const IrModuleEffects *me, const IrInst *call, uint32_t op_idx) {
    if (op_idx == 0) return false; /* callee operand itself */
    const IrFunc *callee = direct_callee_of(call);
    if (!callee || !me) return true;
    const IrFuncEffects *sum = ir_effects_func_summary(me, callee);
    if (!sum || !sum->has_body) return true;
    uint32_t arg_idx = op_idx - 1u;
    if (arg_idx >= 64u) return true;
    return ((sum->arg_escapes >> arg_idx) & 1u) != 0;
}

typedef ONE_VEC(EscEdge) EscEdgeVec;

static void add_esc_edge(Arena *arena, EscEdgeVec *edges, uint32_t from, uint32_t to, uint32_t vc) {
    if (from >= vc || to >= vc || from == to) return;
    *ONE_PUSH(arena, edges) = (EscEdge){.from = from, .to = to};
}

static void run_escape_analysis(IrEffects *ef) {
    const IrFunc *f = ef->func;
    Arena *arena = ef->arena;
    uint32_t vc = ef->value_count;
    if (!f || !vc) return;

    EscEdgeVec edges = {0};

    for (uint32_t bi = 0; bi < f->blocks.count; bi++) {
        const IrBlock *bb = f->blocks.items[bi];
        if (!bb) continue;
        for (const IrInst *i = bb->first; i; i = i->next) {
            uint32_t own_end = ir_own_operands(i);

            /* Forwarding / projection ops: if result escapes, source escapes. */
            if (is_projection_op(i->op) && i->operand_count >= 1 && i->result_count >= 1) {
                const IrValue *src = i->operands[0];
                for (uint32_t r = 0; r < i->result_count; r++) {
                    add_esc_edge(arena, &edges, i->results[r]->id, src->id, vc);
                }
                continue;
            }

            /* Aggregates (struct/tuple/enum): if aggregate escapes, elements escape. */
            if (i->op == IR_STRUCT_OP || i->op == IR_TUPLE_OP || i->op == IR_ENUM_OP ||
                i->op == IR_INIT_EXISTENTIAL_REF_OP || i->op == IR_INIT_EXISTENTIAL_ADDR_OP) {
                if (i->result_count == 1) {
                    uint32_t rid = i->results[0]->id;
                    for (uint32_t n = 0; n < own_end; n++) {
                        add_esc_edge(arena, &edges, rid, i->operands[n]->id, vc);
                    }
                    continue;
                }
            }

            /* Destructure / extract: if extracted value escapes, base escapes. */
            if (i->op == IR_STRUCT_EXTRACT_OP || i->op == IR_TUPLE_EXTRACT_OP ||
                i->op == IR_UNCHECKED_ENUM_DATA_OP || i->op == IR_DESTRUCTURE_STRUCT_OP ||
                i->op == IR_DESTRUCTURE_TUPLE_OP) {
                if (i->operand_count >= 1) {
                    uint32_t bid = i->operands[0]->id;
                    for (uint32_t r = 0; r < i->result_count; r++) {
                        add_esc_edge(arena, &edges, i->results[r]->id, bid, vc);
                    }
                    continue;
                }
            }

            /* Stores: if destination escapes, stored value escapes.
             * Also link loads from same root so stored value tracks load escapes. */
            if (i->op == IR_STORE_OP || i->op == IR_STORE_REF_OP ||
                i->op == IR_ASSIGN_OP) {
                if (i->operand_count >= 2) {
                    const IrValue *val = i->operands[0];
                    const IrValue *dst = i->operands[1];
                    const IrValue *droot = ir_effects_root(dst);
                    if (val->id < vc && dst->id < vc) {
                        add_esc_edge(arena, &edges, dst->id, val->id, vc);
                        if (droot && droot->id < vc) {
                            add_esc_edge(arena, &edges, droot->id, val->id, vc);
                        }
                        /* Conservatively propagate escape from a store into a param/global/unknown root. */
                        IrMemRootKind rk = ir_effects_path(dst).kind;
                        if (rk == IR_ROOT_GLOBAL || rk == IR_ROOT_PARAM || rk == IR_ROOT_UNKNOWN) {
                            ef->escaped[val->id] = true;
                        }
                    }
                }
                continue;
            }

            if (i->op == IR_STORE_BORROW_OP && i->operand_count >= 2 && i->result_count == 1) {
                add_esc_edge(arena, &edges, i->results[0]->id, i->operands[0]->id, vc);
                add_esc_edge(arena, &edges, i->results[0]->id, i->operands[1]->id, vc);
                continue;
            }

            if (i->op == IR_COPY_ADDR_OP && i->operand_count >= 2) {
                const IrValue *src = i->operands[0];
                const IrValue *dst = i->operands[1];
                add_esc_edge(arena, &edges, dst->id, src->id, vc);
                IrMemRootKind rk = ir_effects_path(dst).kind;
                if (rk == IR_ROOT_GLOBAL || rk == IR_ROOT_PARAM || rk == IR_ROOT_UNKNOWN) {
                    if (src->id < vc) ef->escaped[src->id] = true;
                }
                continue;
            }

            /* Loads: if loaded value escapes, source storage escapes only if
             * we don't track per-field contents; link conservatively for objects. */
            if ((i->op == IR_LOAD_OP || i->op == IR_LOAD_BORROW_OP || i->op == IR_LOAD_REF_OP) &&
                i->operand_count >= 1 && i->result_count >= 1) {
                if (!i->results[0]->is_addr && i->results[0]->own != IR_NONE) {
                    add_esc_edge(arena, &edges, i->results[0]->id, i->operands[0]->id, vc);
                }
                continue;
            }

            /* Block-parameter edge propagation on terminators. */
            for (uint32_t s = 0; s < i->at.succ_count; s++) {
                const IrSucc *succ = &i->at.succs[s];
                const IrBlock *dst = succ->block;
                if (!dst || dst->params.count < succ->count) {
                    for (uint32_t j = 0; j < succ->count && succ->first + j < i->operand_count; j++) {
                        uint32_t oid = i->operands[succ->first + j]->id;
                        if (oid < vc) ef->escaped[oid] = true;
                    }
                    continue;
                }
                uint32_t off = dst->params.count - succ->count;
                for (uint32_t j = 0; j < succ->count && succ->first + j < i->operand_count; j++) {
                    add_esc_edge(arena, &edges, dst->params.items[off + j]->id,
                                 i->operands[succ->first + j]->id, vc);
                }
            }

            /* Own operands of remaining instructions. */
            if (i->op == IR_APPLY_OP || i->op == IR_TRY_APPLY_OP || i->op == IR_BEGIN_APPLY_OP) {
                if (i->operand_count >= 1) {
                    const IrValue *c = i->operands[0];
                    for (uint32_t k = 0; k < 16u && c && c->def; k++) {
                        switch (c->def->op) {
                        case IR_CONVERT_FUNCTION_OP:
                        case IR_CONVERT_ESCAPE_OP:
                        case IR_THIN_TO_THICK_OP:
                        case IR_COPY_VALUE_OP:
                        case IR_BEGIN_BORROW_OP:
                        case IR_MOVE_VALUE_OP:
                        case IR_UNCHECKED_OWNERSHIP_OP:
                        case IR_MARK_DEPENDENCE_OP:
                            c = c->def->operand_count ? c->def->operands[0] : NULL;
                            continue;
                        default:
                            break;
                        }
                        break;
                    }
                    if (c && c->def && c->def->op == IR_PARTIAL_APPLY_OP) {
                        const IrInst *pa = c->def;
                        const IrFunc *callee = direct_callee_of(pa);
                        const IrFuncEffects *sum =
                            (callee && ef->mod_effects)
                                ? ir_effects_func_summary(ef->mod_effects, callee)
                                : NULL;
                        uint32_t pa_own = ir_own_operands(pa);
                        uint32_t first_cap = (pa->at.flags & IR_F_ISOLATED_ANY) ? 2u : 1u;
                        uint32_t cap_cnt = pa_own > first_cap ? pa_own - first_cap : 0u;
                        for (uint32_t ci = first_cap; ci < pa_own; ci++) {
                            const IrValue *cap = pa->operands[ci];
                            if (!cap || cap->id >= vc) continue;
                            bool esc = true;
                            if (sum && sum->has_body && callee->sig &&
                                cap_cnt <= callee->sig->param_count) {
                                uint32_t arg_idx =
                                    callee->sig->param_count - cap_cnt + (ci - first_cap);
                                esc = (arg_idx >= 64u) ||
                                      (((sum->arg_escapes >> arg_idx) & 1u) != 0);
                            }
                            if (esc) ef->escaped[cap->id] = true;
                        }
                    } else if (c && c->id < vc &&
                               !(c->def &&
                                 (c->def->op == IR_FUNCTION_REF_OP ||
                                  c->def->op == IR_CLASS_METHOD_OP ||
                                  c->def->op == IR_SUPER_METHOD_OP ||
                                  c->def->op == IR_OBJC_METHOD_OP ||
                                  c->def->op == IR_OBJC_SUPER_METHOD_OP ||
                                  c->def->op == IR_WITNESS_METHOD_OP))) {
                        /* Invoking an opaque closure may escape its captured context. */
                        ef->escaped[c->id] = true;
                    }
                }
                for (uint32_t n = 1; n < own_end; n++) {
                    const IrValue *op = i->operands[n];
                    if (op->id < vc && callee_arg_escapes(ef->mod_effects, i, n)) {
                        ef->escaped[op->id] = true;
                    }
                }
                continue;
            }

            if (i->op == IR_PARTIAL_APPLY_OP && (i->at.flags & IR_F_ON_STACK)) {
                /* Stack closure does not escape captures by itself, unless the closure escapes. */
                if (i->result_count == 1) {
                    uint32_t cid = i->results[0]->id;
                    for (uint32_t n = 0; n < own_end; n++) {
                        add_esc_edge(arena, &edges, cid, i->operands[n]->id, vc);
                    }
                }
                continue;
            }

            /* Address-to-pointer / ref-to-raw / unmanaged escape conservatively. */
            for (uint32_t n = 0; n < own_end; n++) {
                if (is_non_escaping_use(i, n)) continue;
                const IrValue *op = i->operands[n];
                if (op->id < vc) ef->escaped[op->id] = true;
            }
        }
    }

    /* Globals and unknown roots are always considered escaped. */
    for (uint32_t bi = 0; bi < f->blocks.count; bi++) {
        const IrBlock *bb = f->blocks.items[bi];
        if (!bb) continue;
        for (const IrInst *i = bb->first; i; i = i->next) {
            if ((i->op == IR_GLOBAL_ADDR_OP || i->op == IR_GLOBAL_INIT_ADDR_OP) &&
                i->result_count >= 1 && i->results[0]->id < vc) {
                ef->escaped[i->results[0]->id] = true;
            }
        }
    }

    /* Reverse-BFS / worklist propagation over escape edges. */
    if (edges.count) {
        uint32_t *cnt = ONE_NEW_N(arena, uint32_t, vc);
        uint32_t *off = ONE_NEW_N(arena, uint32_t, vc);
        for (uint32_t e = 0; e < edges.count; e++) cnt[edges.items[e].from]++;
        uint32_t total = 0;
        for (uint32_t id = 0; id < vc; id++) { off[id] = total; total += cnt[id]; }
        uint32_t *adj = ONE_NEW_N(arena, uint32_t, total ? total : 1u);
        uint32_t *cur = ONE_NEW_N(arena, uint32_t, vc);
        for (uint32_t e = 0; e < edges.count; e++) {
            uint32_t u = edges.items[e].from;
            adj[off[u] + cur[u]++] = edges.items[e].to;
        }
        uint32_t *work = ONE_NEW_N(arena, uint32_t, vc);
        uint32_t head = 0, tail = 0;
        for (uint32_t id = 0; id < vc; id++) {
            if (ef->escaped[id]) work[tail++] = id;
        }
        while (head < tail) {
            uint32_t u = work[head++];
            uint32_t eoff = off[u], ecnt = cnt[u];
            for (uint32_t k = 0; k < ecnt; k++) {
                uint32_t v = adj[eoff + k];
                if (!ef->escaped[v]) {
                    ef->escaped[v] = true;
                    work[tail++] = v;
                }
            }
        }
    }
}

/* ---- Instruction effect classification ---- */

uint32_t ir_effects_inst(const IrEffects *ef, const IrInst *i) {
    if (!i) return IR_EFF_UNKNOWN;
    switch (i->op) {
    /* Pure constants, symbols, addresses, projections, casts, aggregates. */
    case IR_INTEGER_LITERAL_OP:
    case IR_FLOAT_LITERAL_OP:
    case IR_STRING_LITERAL_OP:
    case IR_FUNCTION_REF_OP:
    case IR_GLOBAL_ADDR_OP:
    case IR_METATYPE_OP:
    case IR_OBJC_PROTOCOL_OP:
    case IR_OBJC_CLASS_OP:
    case IR_OBJC_SELECTOR_OP:
    case IR_UNDEF_OP:
    case IR_STRUCT_OP:
    case IR_STRUCT_EXTRACT_OP:
    case IR_STRUCT_ELEMENT_ADDR_OP:
    case IR_DESTRUCTURE_STRUCT_OP:
    case IR_TUPLE_OP:
    case IR_TUPLE_EXTRACT_OP:
    case IR_TUPLE_ELEMENT_ADDR_OP:
    case IR_DESTRUCTURE_TUPLE_OP:
    case IR_ENUM_OP:
    case IR_UNCHECKED_ENUM_DATA_OP:
    case IR_SELECT_ENUM_OP:
    case IR_REF_ELEMENT_ADDR_OP:
    case IR_REF_TAIL_ADDR_OP:
    case IR_PROJECT_BOX_OP:
    case IR_PROJECT_ERROR_BOX_OP:
    case IR_PROJECT_ENUM_BOX_OP:
    case IR_PROJECT_BLOCK_STORAGE_OP:
    case IR_INDEX_ADDR_OP:
    case IR_INDEX_RAW_POINTER_OP:
    case IR_INIT_ENUM_DATA_ADDR_OP:
    case IR_TAKE_ENUM_DATA_ADDR_OP:
    case IR_ENUM_DATA_ADDR_OP:
    case IR_UPCAST_OP:
    case IR_UNCHECKED_REF_CAST_OP:
    case IR_UNCHECKED_ADDR_CAST_OP:
    case IR_UNCHECKED_BITCAST_OP:
    case IR_VALUE_CAST_OP:
    case IR_ADDRESS_TO_POINTER_OP:
    case IR_POINTER_TO_ADDRESS_OP:
    case IR_REF_TO_RAW_POINTER_OP:
    case IR_RAW_POINTER_TO_REF_OP:
    case IR_UNMANAGED_TO_REF_OP:
    case IR_REF_TO_UNMANAGED_OP:
    case IR_UNCHECKED_OWNERSHIP_OP:
    case IR_REF_TO_UNOWNED_OP:
    case IR_THIN_TO_THICK_OP:
    case IR_CONVERT_FUNCTION_OP:
    case IR_CONVERT_ESCAPE_OP:
    case IR_VALUE_METATYPE_OP:
    case IR_EXISTENTIAL_METATYPE_OP:
    case IR_INIT_EXISTENTIAL_REF_OP:
    case IR_OPEN_EXISTENTIAL_REF_OP:
    case IR_INIT_EXISTENTIAL_META_OP:
    case IR_OPEN_EXISTENTIAL_META_OP:
    case IR_OPEN_EXISTENTIAL_ADDR_OP:
    case IR_OPEN_ERROR_BOX_OP:
    case IR_PACK_LENGTH_OP:
    case IR_TYPE_VALUE_OP:
    case IR_TUPLE_PACK_ELEMENT_ADDR_OP:
    case IR_FUNC_ISOLATION_OP:
    case IR_EXTRACT_EXECUTOR_OP:
        return IR_EFF_NONE;

    case IR_DEBUG_VALUE_OP:
    case IR_FIX_LIFETIME_OP:
    case IR_BIND_MEMORY_OP:
        return IR_EFF_DEBUG;

    case IR_ALLOC_STACK_OP:
    case IR_DEALLOC_STACK_OP:
    case IR_ALLOC_PACK_OP:
    case IR_DEALLOC_PACK_OP:
        return IR_EFF_NON_SPECULATABLE;

    case IR_ALLOC_BOX_OP:
    case IR_ALLOC_REF_OP:
    case IR_ALLOC_REF_DYNAMIC_OP:
    case IR_ALLOC_ERROR_BOX_OP:
        return IR_EFF_ALLOC | IR_EFF_NON_SPECULATABLE;

    case IR_DEALLOC_BOX_OP:
    case IR_DEALLOC_REF_OP:
    case IR_DEALLOC_PARTIAL_REF_OP:
    case IR_DEALLOC_ERROR_BOX_OP:
        return IR_EFF_WRITE_MEM | IR_EFF_RELEASE | IR_EFF_NON_SPECULATABLE;

    case IR_PARTIAL_APPLY_OP:
        if (i->at.flags & IR_F_ON_STACK) return IR_EFF_NON_SPECULATABLE;
        return IR_EFF_ALLOC | IR_EFF_NON_SPECULATABLE;

    case IR_COPY_VALUE_OP:
    case IR_BEGIN_BORROW_OP:
    case IR_END_BORROW_OP:
    case IR_MOVE_VALUE_OP:
        if (i->operand_count && i->operands[0]->own == IR_NONE) return IR_EFF_NONE;
        if (i->op == IR_MOVE_VALUE_OP) return IR_EFF_NONE;
        return IR_EFF_NON_SPECULATABLE;

    case IR_DESTROY_VALUE_OP:
        if (i->operand_count && i->operands[0]->own == IR_NONE) return IR_EFF_NONE;
        return IR_EFF_READ_MEM | IR_EFF_WRITE_MEM | IR_EFF_RELEASE | IR_EFF_NON_SPECULATABLE;

    case IR_END_LIFETIME_OP:
        return IR_EFF_NON_SPECULATABLE;

    case IR_RETAIN_VALUE_OP:
        return IR_EFF_WRITE_MEM | IR_EFF_NON_SPECULATABLE;
    case IR_RELEASE_VALUE_OP:
    case IR_AUTORELEASE_OP:
    case IR_DESTROY_NOT_ESCAPED_OP:
        return IR_EFF_READ_MEM | IR_EFF_WRITE_MEM | IR_EFF_RELEASE | IR_EFF_NON_SPECULATABLE;

    case IR_COPY_UNOWNED_OP:
        return IR_EFF_READ_MEM | IR_EFF_TRAP | IR_EFF_NON_SPECULATABLE;

    case IR_LOAD_OP:
    case IR_LOAD_BORROW_OP:
    case IR_LOAD_REF_OP: {
        IrAccessPath ap = ir_effects_path(i->operand_count ? i->operands[0] : NULL);
        if (ap.kind == IR_ROOT_STACK && ef && !value_is_escaped(ef, ap.root)) {
            return IR_EFF_READ_LOCAL;
        }
        return IR_EFF_READ_MEM;
    }

    case IR_SELECT_ENUM_ADDR_OP:
        return IR_EFF_READ_MEM;

    case IR_IS_UNIQUE_OP:
        return IR_EFF_READ_MEM | IR_EFF_NON_SPECULATABLE;

    case IR_STORE_OP:
    case IR_STORE_REF_OP:
    case IR_ASSIGN_OP: {
        uint32_t eff = 0;
        IrAccessPath ap = ir_effects_path(i->operand_count >= 2 ? i->operands[1] : NULL);
        if (ap.kind == IR_ROOT_STACK && ef && !value_is_escaped(ef, ap.root)) {
            eff |= IR_EFF_WRITE_LOCAL;
        } else {
            eff |= IR_EFF_WRITE_MEM;
        }
        bool is_assign = (i->op == IR_ASSIGN_OP) || ((i->at.flags & IR_F_INIT) == 0);
        if (is_assign && i->operand_count && i->operands[0]->own != IR_NONE) {
            eff |= IR_EFF_READ_MEM | IR_EFF_WRITE_MEM | IR_EFF_RELEASE;
        }
        return eff | IR_EFF_NON_SPECULATABLE;
    }

    case IR_STORE_BORROW_OP:
        return IR_EFF_WRITE_LOCAL | IR_EFF_NON_SPECULATABLE;

    case IR_COPY_ADDR_OP: {
        uint32_t eff = 0;
        IrAccessPath sp = ir_effects_path(i->operand_count >= 1 ? i->operands[0] : NULL);
        IrAccessPath dp = ir_effects_path(i->operand_count >= 2 ? i->operands[1] : NULL);
        if (sp.kind == IR_ROOT_STACK && ef && !value_is_escaped(ef, sp.root)) eff |= IR_EFF_READ_LOCAL;
        else eff |= IR_EFF_READ_MEM;
        if (dp.kind == IR_ROOT_STACK && ef && !value_is_escaped(ef, dp.root)) eff |= IR_EFF_WRITE_LOCAL;
        else eff |= IR_EFF_WRITE_MEM;
        if (!(i->at.flags & IR_F_INIT) && !(i->at.flags & IR_F_TRIVIAL)) {
            eff |= IR_EFF_RELEASE;
        }
        return eff | IR_EFF_NON_SPECULATABLE;
    }

    case IR_DESTROY_ADDR_OP:
    case IR_DEINIT_EXISTENTIAL_ADDR_OP:
        return IR_EFF_READ_MEM | IR_EFF_WRITE_MEM | IR_EFF_RELEASE | IR_EFF_NON_SPECULATABLE;

    case IR_INJECT_ENUM_ADDR_OP:
        return IR_EFF_WRITE_MEM | IR_EFF_NON_SPECULATABLE;

    case IR_INIT_EXISTENTIAL_ADDR_OP:
        return IR_EFF_WRITE_MEM | IR_EFF_NON_SPECULATABLE;

    case IR_BEGIN_ACCESS_OP:
        if (i->at.flags & IR_F_DYNAMIC) {
            return IR_EFF_READ_MEM | IR_EFF_WRITE_MEM | IR_EFF_TRAP | IR_EFF_NON_SPECULATABLE;
        }
        return IR_EFF_NONE;
    case IR_END_ACCESS_OP:
        return IR_EFF_NONE;

    case IR_COND_FAIL_OP:
        return IR_EFF_TRAP | IR_EFF_NON_SPECULATABLE;

    case IR_GLOBAL_INIT_ADDR_OP:
        return IR_EFF_READ_MEM | IR_EFF_WRITE_MEM | IR_EFF_MAY_CALL | IR_EFF_NON_SPECULATABLE;

    case IR_CLASS_METHOD_OP:
    case IR_SUPER_METHOD_OP:
    case IR_OBJC_METHOD_OP:
    case IR_OBJC_SUPER_METHOD_OP:
    case IR_WITNESS_METHOD_OP:
        return IR_EFF_READ_MEM;

    case IR_BUILTIN_OP:
        return ir_effects_builtin(i);

    case IR_APPLY_OP:
    case IR_TRY_APPLY_OP:
    case IR_BEGIN_APPLY_OP: {
        uint32_t extra = 0;
        if (i->at.flags & IR_F_AWAIT) extra |= IR_EFF_SUSPEND | IR_EFF_NON_SPECULATABLE;
        if (i->op == IR_TRY_APPLY_OP && !(i->at.flags & IR_F_NOTHROW)) {
            extra |= IR_EFF_THROW | IR_EFF_NON_SPECULATABLE;
        }
        if (ef && ef->mod_effects) {
            const IrFunc *callee = direct_callee_of(i);
            if (callee) {
                const IrFuncEffects *sum = ir_effects_func_summary(ef->mod_effects, callee);
                if (sum && sum->has_body) {
                    return sum->flags | extra;
                }
            }
        }
        return IR_EFF_UNKNOWN | extra;
    }

    case IR_END_APPLY_OP:
    case IR_ABORT_APPLY_OP:
        return IR_EFF_UNKNOWN;

    case IR_HOP_TO_EXECUTOR_OP:
    case IR_GET_ASYNC_LET_OP:
    case IR_END_ASYNC_LET_OP:
    case IR_AWAIT_CONTINUATION_OP:
    case IR_TRY_GET_ASYNC_LET_OP:
        return IR_EFF_ALL_MEM | IR_EFF_SUSPEND | IR_EFF_MAY_CALL | IR_EFF_NON_SPECULATABLE;

    case IR_YIELD_OP:
        return IR_EFF_ALL_MEM | IR_EFF_YIELD | IR_EFF_NON_SPECULATABLE;

    case IR_THROW_OP:
        return IR_EFF_THROW | IR_EFF_NON_SPECULATABLE;

    case IR_UNREACHABLE_OP:
        return IR_EFF_TRAP | IR_EFF_NON_SPECULATABLE;

    case IR_BR_OP:
    case IR_COND_BR_OP:
    case IR_SWITCH_ENUM_OP:
    case IR_SWITCH_VALUE_OP:
    case IR_RETURN_OP:
    case IR_UNWIND_OP:
        return IR_EFF_NON_SPECULATABLE;

    case IR_SWITCH_ENUM_ADDR_OP:
        return IR_EFF_READ_MEM | IR_EFF_NON_SPECULATABLE;

    default:
        return IR_EFF_UNKNOWN;
    }
}

bool ir_effects_readonly(const IrEffects *ef, const IrInst *i) {
    uint32_t f = ir_effects_inst(ef, i);
    const uint32_t bad = IR_EFF_WRITE_MEM | IR_EFF_WRITE_LOCAL | IR_EFF_ALLOC |
                         IR_EFF_RELEASE | IR_EFF_TRAP | IR_EFF_THROW |
                         IR_EFF_SUSPEND | IR_EFF_YIELD | IR_EFF_BARRIER;
    return (f & bad) == 0;
}

bool ir_effects_readnone(const IrEffects *ef, const IrInst *i) {
    uint32_t f = ir_effects_inst(ef, i);
    return (f & (IR_EFF_READ_MEM | IR_EFF_READ_LOCAL | IR_EFF_WRITE_MEM |
                 IR_EFF_WRITE_LOCAL | IR_EFF_ALLOC | IR_EFF_RELEASE |
                 IR_EFF_TRAP | IR_EFF_THROW | IR_EFF_SUSPEND |
                 IR_EFF_YIELD | IR_EFF_BARRIER)) == 0;
}

bool ir_effects_may_trap(const IrEffects *ef, const IrInst *i) {
    return (ir_effects_inst(ef, i) & IR_EFF_TRAP) != 0;
}

bool ir_effects_may_release(const IrEffects *ef, const IrInst *i) {
    return (ir_effects_inst(ef, i) & IR_EFF_RELEASE) != 0;
}

bool ir_effects_may_throw(const IrEffects *ef, const IrInst *i) {
    return (ir_effects_inst(ef, i) & IR_EFF_THROW) != 0;
}

bool ir_effects_is_speculatable(const IrEffects *ef, const IrInst *i) {
    uint32_t f = ir_effects_inst(ef, i);
    const uint32_t bad = IR_EFF_READ_MEM | IR_EFF_READ_LOCAL | IR_EFF_WRITE_MEM |
                         IR_EFF_WRITE_LOCAL | IR_EFF_ALLOC | IR_EFF_RELEASE |
                         IR_EFF_TRAP | IR_EFF_THROW | IR_EFF_SUSPEND |
                         IR_EFF_YIELD | IR_EFF_BARRIER | IR_EFF_MAY_CALL |
                         IR_EFF_NON_SPECULATABLE;
    return (f & bad) == 0;
}

bool ir_effects_noescape(const IrEffects *ef, const IrValue *v) {
    if (!ef || !v || v->id >= ef->value_count) return false;
    return !ef->escaped[v->id];
}

static bool steps_disjoint(const IrAccessPath *a, const IrAccessPath *b) {
    if (a->has_dynamic || b->has_dynamic) return false;
    uint32_t min_n = a->step_count < b->step_count ? a->step_count : b->step_count;
    for (uint32_t k = 0; k < min_n; k++) {
        const IrPathStep *sa = &a->steps[k], *sb = &b->steps[k];
        if (sa->kind != sb->kind) return false;
        if (sa->kind == IR_PSTEP_FIELD) {
            if (!sa->decl || !sb->decl) return false;
            if (sa->decl != sb->decl) return true;
        } else if (sa->kind == IR_PSTEP_TUPLE) {
            if (sa->index != sb->index) return true;
        }
    }
    return false;
}

static bool is_local_alloc_kind(IrMemRootKind k) {
    return k == IR_ROOT_STACK || k == IR_ROOT_BOX || k == IR_ROOT_OBJECT;
}

bool ir_effects_may_alias(const IrEffects *ef, const IrValue *a, const IrValue *b) {
    if (!a || !b) return true;
    if (a == b) return true;

    IrAccessPath pa = ir_effects_path(a);
    IrAccessPath pb = ir_effects_path(b);

    if (pa.root && pa.root == pb.root) {
        return !steps_disjoint(&pa, &pb);
    }

    if (pa.kind == IR_ROOT_UNKNOWN || pb.kind == IR_ROOT_UNKNOWN) return true;

    /* Two distinct local allocations never alias. */
    if (is_local_alloc_kind(pa.kind) && is_local_alloc_kind(pb.kind)) {
        return false;
    }

    /* Two distinct global variables never alias. */
    if (pa.kind == IR_ROOT_GLOBAL && pb.kind == IR_ROOT_GLOBAL) {
        if (pa.root->def && pb.root->def && pa.root->def->at.global && pb.root->def->at.global) {
            return pa.root->def->at.global == pb.root->def->at.global;
        }
        return true;
    }

    /* A non-escaping local allocation never aliases a param, global, or string. */
    if (is_local_alloc_kind(pa.kind) && ef && !value_is_escaped(ef, pa.root)) {
        return false;
    }
    if (is_local_alloc_kind(pb.kind) && ef && !value_is_escaped(ef, pb.root)) {
        return false;
    }

    /* Distinct string literals never alias local allocations or globals. */
    if ((pa.kind == IR_ROOT_STRING && pb.kind != IR_ROOT_STRING && pb.kind != IR_ROOT_PARAM) ||
        (pb.kind == IR_ROOT_STRING && pa.kind != IR_ROOT_STRING && pa.kind != IR_ROOT_PARAM)) {
        return false;
    }

    /* Two params, or a param and a global, or an escaped local and a param/global:
     * conservatively assume they may alias. */
    return true;
}

static bool value_may_touch_addr(const IrEffects *ef, const IrValue *v,
                                 const IrValue *addr, uint32_t depth) {
    if (!v || depth > 8u) return true;
    const IrValue *c = v;
    for (uint32_t k = 0; k < 16u && c && c->def; k++) {
        const IrInst *d = c->def;
        switch (d->op) {
        case IR_CONVERT_FUNCTION_OP:
        case IR_CONVERT_ESCAPE_OP:
        case IR_THIN_TO_THICK_OP:
        case IR_COPY_VALUE_OP:
        case IR_BEGIN_BORROW_OP:
        case IR_MOVE_VALUE_OP:
        case IR_UNCHECKED_OWNERSHIP_OP:
        case IR_MARK_DEPENDENCE_OP:
            c = d->operand_count ? d->operands[0] : NULL;
            break;
        case IR_FUNCTION_REF_OP:
        case IR_CLASS_METHOD_OP:
        case IR_SUPER_METHOD_OP:
        case IR_OBJC_METHOD_OP:
        case IR_OBJC_SUPER_METHOD_OP:
        case IR_WITNESS_METHOD_OP:
            return false;
        case IR_PARTIAL_APPLY_OP: {
            uint32_t own_end = ir_own_operands(d);
            for (uint32_t n = 0; n < own_end; n++) {
                if (value_may_touch_addr(ef, d->operands[n], addr, depth + 1u)) return true;
            }
            return false;
        }
        default:
            goto leaf;
        }
    }
leaf:
    if (is_entry_param(ef->func, c)) return false;
    return ir_effects_may_alias(ef, c, addr);
}

static bool call_may_touch_addr(const IrEffects *ef, const IrInst *i, const IrValue *addr) {
    IrAccessPath ap = ir_effects_path(addr);
    if (!is_local_alloc_kind(ap.kind) || !ef || value_is_escaped(ef, ap.root)) {
        return true;
    }
    uint32_t own_end = ir_own_operands(i);
    for (uint32_t n = 0; n < own_end; n++) {
        if (value_may_touch_addr(ef, i->operands[n], addr, 0)) return true;
    }
    return false;
}

bool ir_effects_inst_may_write_addr(const IrEffects *ef, const IrInst *i, const IrValue *addr) {
    if (!i || !addr) return true;
    uint32_t eff = ir_effects_inst(ef, i);
    if (!(eff & (IR_EFF_WRITE_MEM | IR_EFF_WRITE_LOCAL))) return false;

    if (i->op == IR_STORE_OP || i->op == IR_STORE_REF_OP ||
        i->op == IR_STORE_BORROW_OP || i->op == IR_ASSIGN_OP) {
        bool is_assign = (i->op == IR_ASSIGN_OP) || ((i->at.flags & IR_F_INIT) == 0);
        if (is_assign && (eff & IR_EFF_RELEASE)) return true; /* deinit may write anywhere */
        if (i->operand_count >= 2) return ir_effects_may_alias(ef, i->operands[1], addr);
    }
    if (i->op == IR_COPY_ADDR_OP && i->operand_count >= 2) {
        if (eff & IR_EFF_RELEASE) return true;
        return ir_effects_may_alias(ef, i->operands[1], addr);
    }
    if ((i->op == IR_INJECT_ENUM_ADDR_OP || i->op == IR_INIT_EXISTENTIAL_ADDR_OP) &&
        i->operand_count >= 1) {
        return ir_effects_may_alias(ef, i->operands[0], addr);
    }
    /* For calls, check callee captured context as well as explicit args. */
    if (i->op == IR_APPLY_OP || i->op == IR_TRY_APPLY_OP) {
        return call_may_touch_addr(ef, i, addr);
    }
    return true;
}

bool ir_effects_inst_may_read_addr(const IrEffects *ef, const IrInst *i, const IrValue *addr) {
    if (!i || !addr) return true;
    uint32_t eff = ir_effects_inst(ef, i);
    if (!(eff & (IR_EFF_READ_MEM | IR_EFF_READ_LOCAL))) return false;

    if ((i->op == IR_LOAD_OP || i->op == IR_LOAD_BORROW_OP || i->op == IR_LOAD_REF_OP ||
         i->op == IR_SELECT_ENUM_ADDR_OP || i->op == IR_SWITCH_ENUM_ADDR_OP) &&
        i->operand_count >= 1) {
        return ir_effects_may_alias(ef, i->operands[0], addr);
    }
    if (i->op == IR_COPY_ADDR_OP && i->operand_count >= 1) {
        if (eff & IR_EFF_RELEASE) return true;
        return ir_effects_may_alias(ef, i->operands[0], addr);
    }
    if (i->op == IR_APPLY_OP || i->op == IR_TRY_APPLY_OP) {
        return call_may_touch_addr(ef, i, addr);
    }
    return true;
}

/* ---- Analysis Entry Points ---- */

IrEffects *ir_effects_analyze(const IrFunc *f, Arena *arena, const IrModuleEffects *me) {
    IrEffects *ef = ONE_NEW(arena, IrEffects);
    ef->func = f;
    ef->mod_effects = me;
    ef->arena = arena;
    if (!f) return ef;

    ef->value_count = f->value_count;
    ef->escaped = ONE_NEW_N(arena, bool, f->value_count ? f->value_count : 1u);
    run_escape_analysis(ef);

    uint32_t agg = 0;
    for (uint32_t bi = 0; bi < f->blocks.count; bi++) {
        const IrBlock *bb = f->blocks.items[bi];
        if (!bb) continue;
        for (const IrInst *i = bb->first; i; i = i->next) {
            agg |= ir_effects_inst(ef, i);
        }
    }
    ef->func_flags = agg;
    return ef;
}

static IrFuncEffects make_unknown_summary(const IrFunc *f) {
    return (IrFuncEffects){
        .func = f,
        .flags = IR_EFF_UNKNOWN,
        .has_body = false,
        .readonly = false,
        .readnone = false,
        .noreturn = false,
        .nounwind = false,
        .arg_reads = UINT64_MAX,
        .arg_writes = UINT64_MAX,
        .arg_escapes = UINT64_MAX,
    };
}

static bool func_has_cycle(const IrFunc *f, Arena *arena) {
    if (!f || f->blocks.count < 1) return false;
    uint32_t bcap = f->block_count;
    if (!bcap) return false;
    /* 0 = unvisited, 1 = visiting (on DFS stack), 2 = finished */
    uint8_t *color = ONE_NEW_N(arena, uint8_t, bcap);
    IrBlock **stack = ONE_NEW_N(arena, IrBlock *, f->blocks.count);
    uint32_t *next = ONE_NEW_N(arena, uint32_t, f->blocks.count);
    uint32_t top = 0;
    IrBlock *entry = f->blocks.items[0];
    color[entry->id] = 1;
    stack[top] = entry;
    next[top] = 0;
    top++;
    while (top) {
        IrBlock *u = stack[top - 1];
        uint32_t sc = (u && u->last) ? u->last->at.succ_count : 0u;
        if (next[top - 1] < sc) {
            IrBlock *v = u->last->at.succs[next[top - 1]++].block;
            if (!v || v->id >= bcap) continue;
            if (color[v->id] == 1) return true;
            if (color[v->id] == 0) {
                color[v->id] = 1;
                stack[top] = v;
                next[top] = 0;
                top++;
            }
        } else {
            color[u->id] = 2;
            top--;
        }
    }
    return false;
}

static bool is_callee_local_only_nonspec(const IrInst *i) {
    switch (i->op) {
    case IR_RETURN_OP:
    case IR_BR_OP:
    case IR_COND_BR_OP:
    case IR_SWITCH_ENUM_OP:
    case IR_SWITCH_ENUM_ADDR_OP:
    case IR_SWITCH_VALUE_OP:
    case IR_ALLOC_STACK_OP:
    case IR_DEALLOC_STACK_OP:
    case IR_ALLOC_PACK_OP:
    case IR_DEALLOC_PACK_OP:
    case IR_STORE_BORROW_OP:
    case IR_END_BORROW_OP:
    case IR_COPY_VALUE_OP:
    case IR_BEGIN_BORROW_OP:
    case IR_END_LIFETIME_OP:
    case IR_PARTIAL_APPLY_OP:
    case IR_STORE_OP:
    case IR_STORE_REF_OP:
    case IR_ASSIGN_OP:
    case IR_COPY_ADDR_OP:
        return true;
    default:
        return false;
    }
}

static void summarize_func_flags(IrFuncEffects *sum, const IrFunc *f, const IrModuleEffects *me,
                                 Arena *arena) {
    if (!f || f->is_declaration || !f->blocks.count) {
        *sum = make_unknown_summary(f);
        return;
    }
    IrEffects *ef = ir_effects_analyze(f, arena, me);
    uint32_t ext_flags = 0;
    bool has_return = false, has_throw = false;
    uint64_t arg_reads = 0, arg_writes = 0, arg_escapes = 0;

    IrBlock *entry = f->blocks.items[0];
    for (uint32_t p = 0; p < entry->params.count && p < 64u; p++) {
        const IrValue *pv = entry->params.items[p];
        if (ef->escaped[pv->id]) arg_escapes |= UINT64_C(1) << p;
    }

    for (uint32_t bi = 0; bi < f->blocks.count; bi++) {
        const IrBlock *bb = f->blocks.items[bi];
        if (!bb) continue;
        for (const IrInst *i = bb->first; i; i = i->next) {
            if (i->op == IR_RETURN_OP) has_return = true;
            if (i->op == IR_THROW_OP) has_throw = true;
            if (i->op == IR_TRY_APPLY_OP && !(i->at.flags & IR_F_NOTHROW)) has_throw = true;
            if ((i->op == IR_APPLY_OP || i->op == IR_TRY_APPLY_OP || i->op == IR_BEGIN_APPLY_OP) &&
                direct_callee_of(i) == f) {
                ext_flags |= IR_EFF_NON_SPECULATABLE;
            }

            uint32_t ifl = ir_effects_inst(ef, i);
            /* Local stack ops, control-flow terminators, and internal borrows
             * do not by themselves make calling the function non-speculatable. */
            if (is_callee_local_only_nonspec(i)) {
                ifl &= ~IR_EFF_NON_SPECULATABLE;
            }
            ext_flags |= ifl;

            for (uint32_t p = 0; p < entry->params.count && p < 64u; p++) {
                const IrValue *pv = entry->params.items[p];
                if (!is_entry_param(f, pv) || !pv->is_addr) continue;
                if (ir_effects_inst_may_read_addr(ef, i, pv)) arg_reads |= UINT64_C(1) << p;
                if (ir_effects_inst_may_write_addr(ef, i, pv)) arg_writes |= UINT64_C(1) << p;
            }
        }
    }

    if (func_has_cycle(f, arena) || (!has_return && !has_throw)) {
        ext_flags |= IR_EFF_NON_SPECULATABLE;
    }

    const uint32_t write_bad = IR_EFF_WRITE_MEM | IR_EFF_ALLOC | IR_EFF_RELEASE |
                               IR_EFF_TRAP | IR_EFF_THROW | IR_EFF_SUSPEND |
                               IR_EFF_YIELD | IR_EFF_BARRIER;
    /* Strip local stack read/write bits from external summary: callers cannot observe them. */
    ext_flags &= ~(IR_EFF_READ_LOCAL | IR_EFF_WRITE_LOCAL | IR_EFF_DEBUG);
    sum->func = f;
    sum->has_body = true;
    sum->flags = ext_flags;
    sum->readonly = (ext_flags & write_bad) == 0;
    sum->readnone = sum->readonly && (ext_flags & IR_EFF_READ_MEM) == 0;
    sum->noreturn = !has_return && !has_throw;
    sum->nounwind = (ext_flags & IR_EFF_THROW) == 0 && !has_throw;
    sum->arg_reads = arg_reads;
    sum->arg_writes = arg_writes;
    sum->arg_escapes = arg_escapes;
}

IrModuleEffects *ir_effects_module(const IrModule *m, Arena *arena) {
    IrModuleEffects *me = ONE_NEW(arena, IrModuleEffects);
    me->module = m;
    me->arena = arena;
    if (!m || !m->funcs.count) return me;

    uint32_t max_id = 0;
    for (uint32_t i = 0; i < m->funcs.count; i++) {
        if (m->funcs.items[i] && m->funcs.items[i]->id >= max_id) {
            max_id = m->funcs.items[i]->id + 1u;
        }
    }
    me->func_count = max_id;
    me->by_id = ONE_NEW_N(arena, IrFuncEffects *, max_id ? max_id : 1u);

    /* Initialize optimistic summaries for defined functions, conservative for decls. */
    for (uint32_t i = 0; i < m->funcs.count; i++) {
        const IrFunc *f = m->funcs.items[i];
        if (!f) continue;
        IrFuncEffects *s = ONE_NEW(arena, IrFuncEffects);
        if (f->is_declaration || !f->blocks.count) {
            *s = make_unknown_summary(f);
        } else {
            s->func = f;
            s->has_body = true;
            s->flags = IR_EFF_NONE;
            s->readonly = true;
            s->readnone = true;
            s->nounwind = true;
        }
        me->by_id[f->id] = s;
    }

    /* Detect recursive call-graph SCCs (self-loops and mutual recursion) via
     * iterative Tarjan's algorithm so uncertain termination blocks speculation. */
    Arena scratch = {0};
    {
        uint32_t *deg = ONE_NEW_N(&scratch, uint32_t, max_id);
        bool *in_cycle = ONE_NEW_N(&scratch, bool, max_id);
        uint32_t edge_total = 0;
        for (uint32_t fi = 0; fi < m->funcs.count; fi++) {
            const IrFunc *f = m->funcs.items[fi];
            if (!f || f->is_declaration || !f->blocks.count || f->id >= max_id) continue;
            for (uint32_t bi = 0; bi < f->blocks.count; bi++) {
                const IrBlock *bb = f->blocks.items[bi];
                if (!bb) continue;
                for (const IrInst *ins = bb->first; ins; ins = ins->next) {
                    if (ins->op != IR_APPLY_OP && ins->op != IR_TRY_APPLY_OP &&
                        ins->op != IR_BEGIN_APPLY_OP) continue;
                    const IrFunc *callee = direct_callee_of(ins);
                    if (!callee || callee->is_declaration || !callee->blocks.count ||
                        callee->id >= max_id) continue;
                    if (callee == f) in_cycle[f->id] = true;
                    deg[f->id]++;
                    edge_total++;
                }
            }
        }
        uint32_t *off = ONE_NEW_N(&scratch, uint32_t, max_id);
        uint32_t *cur_off = ONE_NEW_N(&scratch, uint32_t, max_id);
        uint32_t run = 0;
        for (uint32_t id = 0; id < max_id; id++) { off[id] = run; cur_off[id] = run; run += deg[id]; }
        uint32_t *adj = ONE_NEW_N(&scratch, uint32_t, edge_total ? edge_total : 1u);
        for (uint32_t fi = 0; fi < m->funcs.count; fi++) {
            const IrFunc *f = m->funcs.items[fi];
            if (!f || f->is_declaration || !f->blocks.count || f->id >= max_id) continue;
            for (uint32_t bi = 0; bi < f->blocks.count; bi++) {
                const IrBlock *bb = f->blocks.items[bi];
                if (!bb) continue;
                for (const IrInst *ins = bb->first; ins; ins = ins->next) {
                    if (ins->op != IR_APPLY_OP && ins->op != IR_TRY_APPLY_OP &&
                        ins->op != IR_BEGIN_APPLY_OP) continue;
                    const IrFunc *callee = direct_callee_of(ins);
                    if (!callee || callee->is_declaration || !callee->blocks.count ||
                        callee->id >= max_id) continue;
                    adj[cur_off[f->id]++] = callee->id;
                }
            }
        }
        int32_t *idx = ONE_NEW_N(&scratch, int32_t, max_id);
        int32_t *low = ONE_NEW_N(&scratch, int32_t, max_id);
        bool *on_st = ONE_NEW_N(&scratch, bool, max_id);
        uint32_t *tarj_st = ONE_NEW_N(&scratch, uint32_t, max_id);
        uint32_t *call_u = ONE_NEW_N(&scratch, uint32_t, max_id);
        uint32_t *call_ei = ONE_NEW_N(&scratch, uint32_t, max_id);
        for (uint32_t id = 0; id < max_id; id++) idx[id] = -1;
        int32_t cur_idx = 0;
        uint32_t ts_top = 0;
        for (uint32_t root = 0; root < max_id; root++) {
            if (!me->by_id[root] || !me->by_id[root]->has_body || idx[root] != -1) continue;
            idx[root] = low[root] = cur_idx++;
            tarj_st[ts_top++] = root;
            on_st[root] = true;
            call_u[0] = root;
            call_ei[0] = off[root];
            uint32_t cs_top = 1u;
            while (cs_top) {
                uint32_t u = call_u[cs_top - 1u];
                if (call_ei[cs_top - 1u] < off[u] + deg[u]) {
                    uint32_t v = adj[call_ei[cs_top - 1u]++];
                    if (idx[v] == -1) {
                        idx[v] = low[v] = cur_idx++;
                        tarj_st[ts_top++] = v;
                        on_st[v] = true;
                        call_u[cs_top] = v;
                        call_ei[cs_top] = off[v];
                        cs_top++;
                    } else if (on_st[v] && idx[v] < low[u]) {
                        low[u] = idx[v];
                    }
                } else {
                    cs_top--;
                    if (cs_top && low[u] < low[call_u[cs_top - 1u]]) {
                        low[call_u[cs_top - 1u]] = low[u];
                    }
                    if (low[u] == idx[u]) {
                        uint32_t start = ts_top;
                        uint32_t w;
                        do {
                            w = tarj_st[--ts_top];
                            on_st[w] = false;
                        } while (w != u);
                        if (start - ts_top > 1u) {
                            for (uint32_t k = ts_top; k < start; k++) in_cycle[tarj_st[k]] = true;
                        }
                    }
                }
            }
        }
        for (uint32_t id = 0; id < max_id; id++) {
            if (in_cycle[id] && me->by_id[id] && me->by_id[id]->has_body) {
                me->by_id[id]->flags |= IR_EFF_NON_SPECULATABLE;
            }
        }
        arena_free(&scratch);
        scratch = (Arena){0};
    }

    /* Monotone fixed-point iteration; poison unconverged entries conservatively. */
    bool converged = false;
    for (uint32_t iter = 0; iter < 16; iter++) {
        bool changed = false;
        for (uint32_t i = 0; i < m->funcs.count; i++) {
            const IrFunc *f = m->funcs.items[i];
            if (!f || f->is_declaration || !f->blocks.count) continue;
            IrFuncEffects *cur = me->by_id[f->id];
            IrFuncEffects next = {0};
            summarize_func_flags(&next, f, me, &scratch);
            uint32_t merged_flags = cur->flags | next.flags;
            uint64_t merged_r = cur->arg_reads | next.arg_reads;
            uint64_t merged_w = cur->arg_writes | next.arg_writes;
            uint64_t merged_e = cur->arg_escapes | next.arg_escapes;
            if (merged_flags != cur->flags || merged_r != cur->arg_reads ||
                merged_w != cur->arg_writes || merged_e != cur->arg_escapes ||
                cur->noreturn != next.noreturn || cur->nounwind != next.nounwind) {
                cur->flags = merged_flags;
                cur->arg_reads = merged_r;
                cur->arg_writes = merged_w;
                cur->arg_escapes = merged_e;
                const uint32_t write_bad = IR_EFF_WRITE_MEM | IR_EFF_ALLOC | IR_EFF_RELEASE |
                                           IR_EFF_TRAP | IR_EFF_THROW | IR_EFF_SUSPEND |
                                           IR_EFF_YIELD | IR_EFF_BARRIER;
                cur->readonly = (cur->flags & write_bad) == 0;
                cur->readnone = cur->readonly && (cur->flags & IR_EFF_READ_MEM) == 0;
                cur->noreturn = next.noreturn;
                cur->nounwind = next.nounwind;
                changed = true;
            }
        }
        arena_free(&scratch);
        scratch = (Arena){0};
        if (!changed) { converged = true; break; }
    }
    if (!converged) {
        for (uint32_t i = 0; i < m->funcs.count; i++) {
            const IrFunc *f = m->funcs.items[i];
            if (!f || f->is_declaration || !f->blocks.count) continue;
            *me->by_id[f->id] = make_unknown_summary(f);
        }
    }
    return me;
}

const IrFuncEffects *ir_effects_func_summary(const IrModuleEffects *me, const IrFunc *f) {
    static const IrFuncEffects k_unknown = {
        .flags = IR_EFF_UNKNOWN,
        .has_body = false,
        .arg_reads = UINT64_MAX,
        .arg_writes = UINT64_MAX,
        .arg_escapes = UINT64_MAX,
    };
    if (!me || !f || f->id >= me->func_count || !me->by_id[f->id]) return &k_unknown;
    return me->by_id[f->id];
}
