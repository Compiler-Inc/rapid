/*
 * Close a wrapping sum after its first-iteration guard has become known.
 * The first path can do arbitrary work. Only the side-effect-free path
 * taken on every subsequent iteration is replaced.
 */
#include "ir_join.h"
#include "ir_loop.h"
#include "ir_opt.h"

static IrValue *incoming(const IrInst *br, uint32_t edge, const IrValue *param) {
    const IrSucc *s = &br->at.succs[edge];
    if (param->def || param->block != s->block || param->index >= s->count) return NULL;
    return br->operands[s->first + param->index];
}

static bool all_incoming(const IrBlock *bb, const IrValue *param, const IrValue *value) {
    for (uint32_t k = 0; k < bb->preds.count; ++k) {
        const IrInst *br = bb->preds.items[k]->last;
        for (uint32_t n = 0; n < br->at.succ_count; ++n) {
            if (br->at.succs[n].block == bb && incoming(br, n, param) != value) return false;
        }
    }
    return true;
}

static bool arithmetic_only(const IrBlock *bb) {
    for (uint32_t k = 0; k < bb->params.count; ++k) {
        if (bb->params.items[k]->is_addr || bb->params.items[k]->own != IR_NONE) return false;
    }
    for (const IrInst *i = bb->first; i != bb->last; i = i->next) {
        if (i->result_count != 1 || i->results[0]->own != IR_NONE || i->results[0]->is_addr)
            return false;
        if (i->op == IR_STRUCT_OP || i->op == IR_STRUCT_EXTRACT_OP || i->op == IR_INTEGER_LITERAL_OP)
            continue;
        if (i->op != IR_BUILTIN_OP) return false;
        IrBuiltin id = ir_find_builtin(i->at.text);
        if (id != IR_BI_CMP && id != IR_BI_ADD && id != IR_BI_ZEXT) return false;
    }
    return true;
}

/* Trace a latch parameter back through the selected header edge and
 * then through the backedge. No computation may intervene. */
static IrValue *carried(const IrInst *head, uint32_t side, const IrInst *test, const IrValue *param) {
    IrValue *through = incoming(head, side, param);
    return through ? incoming(test, 1, through) : NULL;
}

static bool operation(const IrValue *v, const IrBlock *bb, const char *name) {
    return v && v->def && v->def->block == bb && v->def->op == IR_BUILTIN_OP &&
           v->def->operand_count == 2 && sv_eq_cstr(v->def->at.text, name);
}

static bool stable_step(const IrLoop *loop, const IrInst *head, uint32_t side,
                        const IrInst *test, IrValue *v) {
    while (v->def && v->def->block == test->block) {
        const IrInst *i = v->def;
        if (i->op == IR_INTEGER_LITERAL_OP) return true;
        if (i->op != IR_STRUCT_EXTRACT_OP &&
            (i->op != IR_BUILTIN_OP || ir_find_builtin(i->at.text) != IR_BI_ZEXT)) return false;
        v = i->operands[0];
    }
    return ir_loop_is_invariant_val(loop, v) || carried(head, side, test, v) == v;
}

bool ir_join_fold_sum(IrFunc *f, Arena *arena) {
    if (!f->sig || f->sig->async || f->sig->coro != IR_CORO_NONE || f->generics ||
        f->blocks.count > 2048) return false;
    IrLoopInfo *info = NULL;
    for (uint32_t b = 1; b < f->blocks.count; ++b) {
        IrBlock *body = f->blocks.items[b];
        IrInst *test = body->last;
        if (test->op != IR_COND_BR_OP || test->at.succs[0].count != 1 ||
            test->at.succs[1].count < 2 || test->operands[0]->def || test->operands[0]->block != body)
            continue;
        IrBlock *header = test->at.succs[1].block;
        IrInst *head = header->last;
        if (header == body || head->op != IR_COND_BR_OP || head->operands[0]->def ||
            head->operands[0]->block != header) continue;
        uint64_t bit;
        if (!ir_opt_integer_literal(incoming(test, 1, head->operands[0]), &bit, NULL)) continue;
        uint32_t side = bit ? 0 : 1;
        if (head->at.succs[side].block != body || !arithmetic_only(body) || !arithmetic_only(header))
            continue;

        /* Every path, including the initial one, must carry the same
         * equality test and the same wrapping unit increment. */
        IrValue *done = incoming(head, side, test->operands[0]);
        if (!operation(done, header, "cmp_eq_Int64")) continue;
        IrValue *iv = done->def->operands[0], *limit = done->def->operands[1];
        if (iv->def || iv->block != header) {
            iv = done->def->operands[1];
            limit = done->def->operands[0];
        }
        IrValue *counter = incoming(test, 1, iv);
        IrValue *inc = counter ? incoming(head, side, counter) : NULL;
        uint64_t unit;
        if (!operation(inc, header, "add_Int64") || inc->def->operands[0] != iv ||
            !ir_opt_integer_literal(inc->def->operands[1], &unit, NULL) || unit != 1) continue;

        IrValue *wrap = test->operands[test->at.succs[0].first];
        if (!wrap->def || wrap->def->block != body || wrap->def->op != IR_STRUCT_OP ||
            wrap->def->operand_count != 1) continue;
        IrValue *sum = wrap->def->operands[0];
        if (!operation(sum, body, "add_Int64")) continue;
        IrValue *step = NULL;
        for (uint32_t k = 0; k < 2; ++k) {
            const IrInst *read = sum->def->operands[k]->def;
            if (read && read->block == body && read->op == IR_STRUCT_EXTRACT_OP &&
                carried(head, side, test, read->operands[0]) == wrap)
                step = sum->def->operands[1 - k];
        }
        if (!step) continue;
        if (!info) {
            ir_preds(f);
            info = ir_loop_build(f, NULL, arena);
        }
        if (info->has_irreducible_cycles) return false;
        const IrLoop *loop = ir_loop_of(info, header);
        if (!loop || loop->header != header || !loop->is_single_entry ||
            ir_loop_single_latch(loop) != body || ir_loop_contains(loop, test->at.succs[0].block) ||
            !ir_loop_is_invariant_val(loop, limit) || !stable_step(loop, head, side, test, step) ||
            !all_incoming(body, test->operands[0], done) || !all_incoming(body, counter, inc) ||
            !ir_loop_verify_lcssa(f, info->dom, loop)) continue;

        /* The current iteration already contributed once. Advancing by
         * one until equality takes exactly limit - iv more iterations,
         * even if the counter wraps. Both operations on the sum wrap too. */
        IrBlock *exit = test->at.succs[0].block;
        IrB builder = {.m = f->module, .f = f, .block = body, .loc = test->loc, .scope = test->scope};
        ir_remove(test);
        IrValue *left = irb_builtin(&builder, "sub_Int64", NULL, iv->ty, (IrValue *[]){limit, iv}, 2);
        IrValue *extra = irb_builtin(&builder, "mul_Int64", NULL, iv->ty, (IrValue *[]){left, step}, 2);
        IrValue *last = irb_builtin(&builder, "add_Int64", NULL, iv->ty, (IrValue *[]){sum, extra}, 2);
        IrValue *result = irb_struct(&builder, wrap->ty, &last, 1);
        irb_br(&builder, exit, &result, 1);
        ir_preds(f);
        return true;
    }
    return false;
}
