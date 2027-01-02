/*
 * Inlined state machines often store a known case and jump to a shared
 * switch, carrying more values than just the discriminator. Branch
 * directly to the selected arm with the payload and the values that arm
 * needs. All computations, including side effects and traps, stay put.
 */
#include "ir_join.h"
#include "ir_opt.h"
#include "ir_opt_cfg.h"
#include "tl.h"

enum { MAX_ARMS = 8, MAX_EDGES = 16, MAX_ARGS = 8 };

typedef struct Input {
    IrInst *term, *store, *init, *inject;
    uint32_t edge, arm;
} Input;

typedef struct Arm {
    IrBlock *block;
    IrValue *args[MAX_ARGS];
    uint32_t used;
    bool payload, reached;
} Arm;

typedef struct Dispatch {
    IrBlock *join;
    IrValue *slot;
    IrInst *cleanup;
    bool keep_slot;
    uint32_t count;
    Arm arms[MAX_ARMS];
    Input inputs[MAX_EDGES];
} Dispatch;

static IrValue *enum_slot(const IrBlock *bb) {
    const IrInst *load = bb->first, *sw = bb->last;
    if (sw->op != IR_SWITCH_ENUM_OP || sw->operand_count != 1 ||
        load->op != IR_LOAD_OP || !(load->at.flags & IR_F_TRIVIAL) ||
        load->results[0]->uses != 1 || load->results[0] != sw->operands[0]) return NULL;
    IrValue *slot = load->operands[0];
    if (!slot->def || slot->def->op != IR_ALLOC_STACK_OP || slot->def->operand_count) return NULL;
    if (load->next != sw && (load->next->op != IR_DEALLOC_STACK_OP ||
        load->next->operands[0] != slot || load->next->next != sw)) return NULL;
    return slot;
}

/* Inlined comparisons can leave a temporary of an empty type immediately
 * before the branch. Ignore it only if its whole lifetime is here, the
 * load is unused and neither value has to remain visible. */
static bool forwarding_block(const IrBlock *bb, const bool *pinned) {
    if (bb->first == bb->last) return true;
    const IrInst *slot = bb->first, *load = slot->next, *end = bb->last->prev;
    if (slot->op != IR_ALLOC_STACK_OP || slot->operand_count || slot->results[0]->uses != 2 ||
        load->op != IR_LOAD_OP || !(load->at.flags & IR_F_TRIVIAL) || load->results[0]->uses ||
        load->operands[0] != slot->results[0] || load->next != end || end->op != IR_DEALLOC_STACK_OP ||
        end->operands[0] != slot->results[0]) return false;
    if (pinned && (pinned[slot->results[0]->id] || pinned[load->results[0]->id])) return false;
    const IrFunc *f = bb->func;
    if (f->generics) return false;
    const TlInfo *t = tl_info(f->module->cx, slot->at.ty, NULL);
    return t && t->is.known && t->is.trivial && t->fixed && !t->size && !t->addressable && !t->raw_layout;
}

/* A backedge may change one value but leave a test of the other
 * parameters unchanged. Only consider jumps with explicit arguments. */
static IrValue *changed_input(const IrInst *br, uint32_t edge) {
    if (br->op != IR_BR_OP && br->op != IR_COND_BR_OP) return NULL;
    const IrSucc *s = &br->at.succs[edge];
    IrBlock *h = s->block;
    if (s->count < 2 || s->count > MAX_ARGS || s->count != h->params.count ||
        h == br->block || h->last->op != IR_COND_BR_OP || h->last->operand_count != 1) return NULL;
    IrValue *changed = NULL;
    for (uint32_t p = 0; p < s->count; ++p) {
        IrValue *v = h->params.items[p];
        if (v->own != IR_NONE || v->is_addr) return NULL;
        if (br->operands[s->first + p] == v) continue;
        if (changed) return NULL;
        changed = v;
    }
    return changed;
}

bool ir_join_candidate(const IrFunc *f, bool *has_switch) {
    *has_switch = false;
    if (f->blocks.count < 3 || !f->sig || f->sig->async || f->sig->coro != IR_CORO_NONE) return false;
    bool candidate = false;
    for (uint32_t b = 1; b < f->blocks.count; ++b) {
        const IrBlock *bb = f->blocks.items[b];
        if (enum_slot(bb)) {
            *has_switch = true;
            return true;
        }
        if (bb->last->op == IR_COND_BR_OP && bb->params.count > 1 &&
            !bb->last->operands[0]->def && bb->last->operands[0]->block == bb &&
            forwarding_block(bb, NULL)) candidate = true;
        for (uint32_t e = 0; !candidate && e < bb->last->at.succ_count; ++e)
            if (changed_input(bb->last, e)) candidate = true;
    }
    return candidate;
}

/* Handle both whole-value stores and initialization directly into the
 * payload. The initializer may precede a loop computing the payload, but
 * its address must have exactly one user, the final store. */
static bool stored_case(Dispatch *d, Input *in, const bool *pinned, uint32_t *uses) {
    IrInst *i = in->term->prev;
    if (!i || in->term->op != IR_BR_OP) return false;
    const Dcl *tag;
    IrValue *value;
    if (i->op == IR_INJECT_ENUM_ADDR_OP && i->operands[0] == d->slot) {
        in->inject = i;
        in->store = i->prev;
        if (!in->store || in->store->op != IR_STORE_OP || !(in->store->at.flags & IR_F_TRIVIAL)) return false;
        IrValue *addr = in->store->operands[1];
        IrInst *init = in->init = addr->def;
        if (!init || init->op != IR_INIT_ENUM_DATA_ADDR_OP || init->operands[0] != d->slot ||
            init->at.decl != i->at.decl || addr->uses != 1 || pinned[addr->id]) return false;
        tag = i->at.decl;
        value = in->store->operands[0];
        *uses += 2;
    } else {
        if (i->op != IR_STORE_OP || !(i->at.flags & IR_F_TRIVIAL) || i->operands[1] != d->slot) return false;
        in->store = i;
        const IrInst *ev = i->operands[0]->def;
        if (!ev || ev->op != IR_ENUM_OP || ev->operand_count > 1) return false;
        tag = ev->at.decl;
        value = ev->operand_count ? ev->operands[0] : NULL;
        ++*uses;
    }
    uint32_t k = 0;
    while (k < d->count && d->join->last->at.cases[k].decl != tag) ++k;
    if (k == d->count || d->arms[k].payload != (value != NULL)) return false;
    in->arm = k;
    return !value || (!value->is_addr && value->own == IR_NONE &&
                      value->ty == d->arms[k].block->params.items[0]->ty);
}

/* Predecessors are recorded once per edge, in successor order. Both
 * sides of a conditional can pass distinct arguments to the same join. */
static uint32_t incoming_edge(const IrBlock *bb, uint32_t k) {
    const IrBlock *src = bb->preds.items[k];
    return src->last->at.succs[0].block != bb || (k && bb->preds.items[k - 1] == src);
}

static bool gather(Dispatch *d, const bool *pinned) {
    IrBlock *j = d->join;
    const IrInst *term = j->last;
    if (j->params.count > MAX_ARGS || j->preds.count < 2 || j->preds.count > MAX_EDGES) return false;
    if (term->op == IR_COND_BR_OP) {
        if (j->params.count < 2 || term->operands[0]->def || term->operands[0]->block != j ||
            term->at.succ_count != 2 || term->at.succs[0].block == term->at.succs[1].block ||
            !forwarding_block(j, pinned)) return false;
        for (uint32_t p = 1; p < term->operand_count; ++p) {
            const IrValue *v = term->operands[p];
            if (v->own != IR_NONE || v->is_addr) return false;
        }
    } else {
        d->slot = enum_slot(j);
        if (!d->slot || pinned[term->operands[0]->id] ||
            term->at.case_count != term->at.succ_count) return false;
        /* A source scope can name a local even without variable debug
         * information. Keep its allocation and lifetime in the IR, but
         * pass the payload directly when every real use is accounted for. */
        if (pinned[d->slot->id]) {
            OneCx *cx = j->func->module->cx;
            if (cx->options->debug_variables || cx->options->optimize != ONE_LEVEL_SPEED ||
                j->func->generics || d->slot->def->block == j) return false;
            const TlInfo *t = tl_info(cx, d->slot->ty, NULL);
            if (!t->is.known || !t->is.trivial || !t->is.copyable || !t->fixed ||
                t->addressable || t->raw_layout) return false;
            d->keep_slot = true;
        }
    }
    d->count = term->at.succ_count;
    if (!d->count || d->count > MAX_ARMS || d->count > j->preds.count) return false;
    for (uint32_t p = 0; p < j->params.count; ++p) {
        const IrValue *v = j->params.items[p];
        if (v->own != IR_NONE || v->is_addr || pinned[v->id]) return false;
    }
    for (uint32_t k = 0; k < d->count; ++k) {
        IrBlock *dst = term->at.succs[k].block;
        if (dst == j || dst == j->func->blocks.items[0]) return false;
        if (d->slot) {
            if (term->at.cases[k].is_default || dst->preds.count != 1 || term->at.succs[k].count)
                return false;
            if (dst->params.count && (dst->params.count != 1 ||
                dst->params.items[0]->own != IR_NONE || dst->params.items[0]->is_addr)) return false;
            d->arms[k].payload = dst->params.count != 0;
        } else if (dst->params.count > MAX_ARGS || dst->params.count != term->at.succs[k].count) {
            return false;
        }
        d->arms[k].block = dst;
    }

    uint32_t uses = 2; /* load and deallocation */
    for (uint32_t e = 0; e < j->preds.count; ++e) {
        Input *in = &d->inputs[e];
        IrInst *br = in->term = j->preds.items[e]->last;
        if ((br->op != IR_BR_OP && br->op != IR_COND_BR_OP) || br->block == j) return false;
        if (term->operand_count > 1 && br->op != IR_BR_OP) return false;
        in->edge = incoming_edge(j, e);
        const IrSucc *s = &br->at.succs[in->edge];
        if (s->count != j->params.count) return false;
        if (d->slot) {
            if (!stored_case(d, in, pinned, &uses)) return false;
        } else {
            const IrValue *arg = br->operands[s->first + term->operands[0]->index];
            uint64_t bit;
            if (!ir_opt_integer_literal(arg, &bit, NULL)) return false;
            in->arm = bit ? 0 : 1;
        }
        d->arms[in->arm].reached = true;
    }
    for (uint32_t k = 0; k < d->count; ++k)
        if (!d->arms[k].reached) return false;
    return !d->slot || d->slot->uses == uses;
}

/* A value used below a merge of different arms would require a new
 * dominance-frontier calculation. Keep that dispatch unchanged. */
static bool plan(Dispatch *d, IrFunc *f, Arena *arena, Arm **region) {
    IrDom *dom = ir_dom(f, arena);
    for (uint32_t b = 0; b < f->blocks.count; ++b) {
        IrBlock *bb = f->blocks.items[b];
        for (IrInst *i = bb->first; i; i = i->next) {
            if (d->slot && i->op == IR_DEALLOC_STACK_OP && i->operands[0] == d->slot) d->cleanup = i;
            if (bb == d->join) continue;
            for (uint32_t p = 0; p < i->operand_count; ++p) {
                const IrValue *v = i->operands[p];
                if (v->def || v->block != d->join) continue;
                if (!region[b]) {
                    for (uint32_t k = 0; k < d->count; ++k) {
                        IrBlock *dst = d->arms[k].block;
                        if (dst->preds.count == 1 && ir_dominates(dom, dst, bb)) {
                            region[b] = &d->arms[k];
                            break;
                        }
                    }
                    if (!region[b]) return false;
                }
                region[b]->used |= 1u << v->index;
            }
        }
    }
    return !d->slot || (d->cleanup && (!d->keep_slot || d->cleanup->block != d->join));
}

/* Explicit branch arguments occupy consecutive operand ranges. Keep
 * the other edge of a conditional branch intact when this one shrinks. */
static void narrow_edge(IrInst *br, uint32_t index, IrBlock *target, uint32_t used) {
    IrSucc *edge = &br->at.succs[index];
    uint32_t w = edge->first, after = w + edge->count;
    for (uint32_t p = 0; p < edge->count; ++p) {
        IrValue *v = br->operands[edge->first + p];
        if (used & (1u << p)) br->operands[w++] = v;
        else --v->uses;
    }
    edge->block = target;
    edge->count = w - edge->first;
    if (index + 1 < br->at.succ_count) br->at.succs[index + 1].first = w;
    while (after < br->operand_count) br->operands[w++] = br->operands[after++];
    br->operand_count = w;
}

static void replace_inputs(IrBlock *j, IrFunc *f, Arm *const *region) {
    for (uint32_t b = 0; b < f->blocks.count; ++b) {
        if (!region[b]) continue;
        for (IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            for (uint32_t p = 0; p < i->operand_count; ++p) {
                IrValue *v = i->operands[p];
                if (v->def || v->block != j || !region[b]->args[v->index]) continue;
                --v->uses;
                i->operands[p] = region[b]->args[v->index];
                ++i->operands[p]->uses;
            }
        }
    }
}

static void forward(Dispatch *d, IrFunc *f, Arm *const *region) {
    IrB builder = {.m = f->module, .f = f};
    IrBlock *j = d->join;
    for (uint32_t k = 0; k < d->count; ++k) {
        Arm *arm = &d->arms[k];
        for (uint32_t p = 0; p < j->params.count; ++p) {
            if (arm->used & (1u << p))
                arm->args[p] = irb_param(&builder, arm->block, j->params.items[p]->ty, false, IR_NONE);
        }
    }
    replace_inputs(j, f, region);
    for (uint32_t e = 0; e < j->preds.count; ++e) {
        Input *in = &d->inputs[e];
        IrInst *br = in->term;
        Arm *arm = &d->arms[in->arm];
        if (d->slot || j->last->operand_count > 1) {
            IrValue *args[2 * MAX_ARGS];
            uint32_t count = 0;
            if (arm->payload) {
                IrValue *v = in->store->operands[0];
                args[count++] = in->init ? v : v->def->operands[0];
            }
            /* Recreate the chosen edge's existing arguments first. An
             * operand can come from the incoming branch or dominate the
             * entire join. Append any newly forwarded live values last. */
            const IrSucc *out = &j->last->at.succs[in->arm];
            for (uint32_t p = 0; p < out->count; ++p) {
                IrValue *v = j->last->operands[out->first + p];
                args[count++] = !v->def && v->block == j ? br->operands[v->index] : v;
            }
            for (uint32_t p = 0; p < j->params.count; ++p)
                if (arm->args[p]) args[count++] = br->operands[p];
            builder.loc = br->loc;
            builder.scope = br->scope;
            irb_at(&builder, br->block);
            ir_remove(br);
            irb_br(&builder, arm->block, args, count);
            if (in->store) ir_remove(in->store);
            if (in->init) {
                ir_remove(in->inject);
                ir_remove(in->init);
            }
        } else {
            narrow_edge(br, in->edge, arm->block, arm->used);
        }
    }
    if (d->cleanup && !d->keep_slot) ir_remove(d->cleanup);
}

/* The test must be pure and completely independent of the changing
 * input. This also covers any values computed here and used downstream. */
static bool stable_test(const IrBlock *header, const IrValue *changed) {
    for (const IrInst *i = header->first; i; i = i->next) {
        if (i != header->last && i->op != IR_STRUCT_EXTRACT_OP && i->op != IR_INTEGER_LITERAL_OP &&
            !(i->op == IR_BUILTIN_OP && ir_find_builtin(i->at.text) == IR_BI_CMP)) return false;
        for (uint32_t k = 0; k < i->operand_count; ++k) {
            const IrValue *v = i->operands[k];
            if (v == changed || v->is_addr || v->own != IR_NONE) return false;
        }
    }
    return true;
}

/* A single-entry arm dominating the backedge already knows the test
 * outcome. Jump back into that arm with its new input. Other edges still
 * visit the original test and keep their original arguments. */
static bool repeat_arm(IrFunc *f, Arena *arena, const bool *pinned) {
    unsigned budget = 4;
    for (uint32_t b = 1; b < f->blocks.count; ++b) {
        IrInst *br = f->blocks.items[b]->last;
        for (uint32_t e = 0; e < br->at.succ_count; ++e) {
            IrValue *v = changed_input(br, e);
            if (!v || pinned[v->id]) continue;
            IrBlock *h = v->block;
            IrInst *test = h->last;
            IrBlock *yes = test->at.succs[0].block, *no = test->at.succs[1].block;
            if (h->preds.count < 2 || yes == no || yes == h || no == h || yes->preds.count != 1 ||
                no->preds.count != 1 || yes->params.count || no->params.count ||
                yes == f->blocks.items[0] || no == f->blocks.items[0] || !stable_test(h, v)) continue;
            if (!budget--) return false;
            Dispatch d = {.join = h, .count = 2, .arms = {{.block = yes}, {.block = no}}};
            Arm **region = ONE_NEW_N(arena, Arm *, f->blocks.count);
            if (!plan(&d, f, arena, region)) continue;
            Arm *arm = region[b];
            uint32_t mask = 1u << v->index;
            if (!arm || !(arm->used & mask)) continue;
            IrB builder = {.m = f->module, .f = f, .block = h, .loc = test->loc, .scope = test->scope};
            arm->args[v->index] = irb_param(&builder, arm->block, v->ty, false, IR_NONE);
            replace_inputs(h, f, region);
            narrow_edge(br, e, arm->block, mask);
            bool first = arm->block == yes;
            IrSucc edges[] = {{yes, 1, first}, {no, 1 + first, !first}};
            IrValue *args[] = {test->operands[0], v};
            IrAttrs at = test->at;
            at.succs = edges;
            ir_remove(test);
            irb_inst(&builder, IR_COND_BR_OP, args, 2, &at, NULL, 0);
            ir_preds(f);
            return true;
        }
    }
    return false;
}

bool ir_join_thread(IrFunc *f, Arena *arena, const bool *pinned) {
    ir_preds(f);
    for (uint32_t b = 1; b < f->blocks.count; ++b) {
        IrBlock *bb = f->blocks.items[b];
        if (bb->last->op != IR_SWITCH_ENUM_OP && bb->last->op != IR_COND_BR_OP) continue;
        Dispatch d = {.join = bb};
        if (!gather(&d, pinned)) continue;
        Arm **region = ONE_NEW_N(arena, Arm *, f->blocks.count);
        if (!plan(&d, f, arena, region)) continue;
        forward(&d, f, region);
        (void)ir_opt_cfg_remove_unreachable(f, arena);
        if (d.slot && !d.keep_slot) ir_remove(d.slot->def);
        return true;
    }
    return repeat_arm(f, arena, pinned);
}

/* Case payloads are implicit until the switch is gone. Once all incoming
 * arguments are explicit, stop carrying unused trivial values. */
static void prune(IrBlock *bb, const bool *pinned) {
    uint32_t used = 0;
    for (uint32_t p = 0; p < bb->params.count; ++p) {
        const IrValue *v = bb->params.items[p];
        if (v->own != IR_NONE || v->uses || v->is_addr || pinned[v->id]) used |= 1u << p;
    }
    if (used == (1u << bb->params.count) - 1) return;
    for (uint32_t p = 0; p < bb->preds.count; ++p) {
        const IrInst *br = bb->preds.items[p]->last;
        if (br->op != IR_BR_OP && br->op != IR_COND_BR_OP) return;
        for (uint32_t s = 0; s < br->at.succ_count; ++s) {
            const IrSucc *edge = &br->at.succs[s];
            if (edge->block == bb && edge->count != bb->params.count) return;
        }
    }
    for (uint32_t p = 0; p < bb->preds.count; ++p) {
        IrInst *br = bb->preds.items[p]->last;
        for (uint32_t s = 0; s < br->at.succ_count; ++s) {
            const IrSucc *edge = &br->at.succs[s];
            if (edge->block == bb && edge->count == bb->params.count) narrow_edge(br, s, bb, used);
        }
    }
    uint32_t w = 0;
    for (uint32_t p = 0; p < bb->params.count; ++p) {
        IrValue *v = bb->params.items[p];
        if (!(used & (1u << p))) continue;
        v->index = w;
        bb->params.items[w++] = v;
    }
    bb->params.count = w;
}

/* Peel a one-field wrapper when every incoming value constructs it and
 * the only use takes the field back out. This exposes the underlying
 * product to the normal scalar splitting pass, including on backedges. */
static bool peel(IrFunc *f, IrInst *i, const bool *pinned) {
    IrValue *v = i->operands[0], *part = i->results[0];
    IrBlock *bb = i->block;
    if (v->def || v->block != bb || v->own != IR_NONE || v->uses != 1 || v->is_addr ||
        part->own != IR_NONE || part->is_addr || pinned[v->id] || pinned[part->id]) return false;
    const Dcl *d = ty_decl(v->ty);
    DclList fields;
    if (!d || d->kind != DCL_STRUCT || !dcl_fields(f->module->cx, d, &fields) ||
        fields.count != 1 || fields.items[0] != i->at.decl) return false;
    for (uint32_t p = 0; p < bb->preds.count; ++p) {
        const IrInst *br = bb->preds.items[p]->last;
        if (br->op != IR_BR_OP || br->operand_count != bb->params.count) return false;
        const IrInst *init = br->operands[v->index]->def;
        if (!init || init->op != IR_STRUCT_OP || init->operand_count != 1 ||
            init->operands[0]->ty != part->ty || init->operands[0]->own != IR_NONE) return false;
    }
    for (uint32_t p = 0; p < bb->preds.count; ++p) {
        IrValue **arg = &bb->preds.items[p]->last->operands[v->index];
        --(*arg)->uses;
        *arg = (*arg)->def->operands[0];
        ++(*arg)->uses;
    }
    v->ty = part->ty;
    return true;
}

void ir_join_cleanup(IrFunc *f, Arena *arena, const bool *pinned) {
    IrValue **by = NULL;
    ONE_VEC(IrInst *) extracts = {0};
    for (uint32_t b = 1; b < f->blocks.count; ++b) {
        IrBlock *bb = f->blocks.items[b];
        if (!bb->params.count || bb->params.count > MAX_ARGS || !bb->preds.count ||
            bb->preds.count > MAX_EDGES) continue;
        prune(bb, pinned);
        if (bb->preds.count < 2) continue;
        for (IrInst *i = bb->first; i; i = i->next) {
            if (i->op != IR_STRUCT_EXTRACT_OP || !peel(f, i, pinned)) continue;
            if (!by) by = ONE_NEW_N(arena, IrValue *, f->value_count);
            by[i->results[0]->id] = i->operands[0];
            *ONE_PUSH(arena, &extracts) = i;
        }
    }
    if (by) {
        ir_replace_uses(f, by);
        for (uint32_t k = 0; k < extracts.count; ++k) ir_remove(extracts.items[k]);
    }
}

/* An enum switch already forwards the selected payload to the arm. An
 * immediate read of that same payload through the original stack slot
 * cannot observe a different value. */
bool ir_join_payloads(IrFunc *f, Arena *a, const bool *pinned) {
    IrValue **by = NULL;
    ONE_VEC(IrInst *) dead = {0};
    for (uint32_t k = 0; k < f->blocks.count; ++k) {
        IrInst *sw = f->blocks.items[k]->last;
        if (sw->op != IR_SWITCH_ENUM_OP || sw->operand_count != 1 ||
            sw->at.succ_count != sw->at.case_count) continue;
        IrInst *read = sw->operands[0]->def;
        if (!read || read != sw->prev || read->op != IR_LOAD_OP || read->at.flags != IR_F_TRIVIAL)
            continue;
        IrValue *slot = read->operands[0];
        if (!slot->def || slot->def->op != IR_ALLOC_STACK_OP) continue;
        for (uint32_t n = 0; n < sw->at.case_count; ++n) {
            IrBlock *arm = sw->at.succs[n].block;
            if (sw->at.cases[n].is_default || arm->preds.count != 1 || arm->params.count != 1)
                continue;
            IrValue *payload = arm->params.items[0];
            IrInst *project = arm->first;
            if (payload->is_addr || payload->own != IR_NONE || project->op != IR_ENUM_DATA_ADDR_OP ||
                project->at.decl != sw->at.cases[n].decl || project->operands[0] != slot ||
                project->results[0]->uses != 1 || pinned[project->results[0]->id]) continue;
            IrInst *load = project->next;
            if (!load || load->op != IR_LOAD_OP || load->at.flags != IR_F_TRIVIAL ||
                load->operands[0] != project->results[0] || load->results[0]->ty != payload->ty ||
                pinned[load->results[0]->id]) continue;
            if (!by) by = ONE_NEW_N(a, IrValue *, f->value_count);
            by[load->results[0]->id] = payload;
            *ONE_PUSH(a, &dead) = load;
            *ONE_PUSH(a, &dead) = project;
        }
    }
    if (!by) return false;
    ir_replace_uses(f, by);
    for (uint32_t k = 0; k < dead.count; ++k) ir_remove(dead.items[k]);
    return true;
}

/* A test can establish a flag on an incoming edge even if its source
 * value is itself a loop parameter. Do not walk past that definition. */
static int edge_bit(const IrInst *br, uint32_t edge, const IrValue *flag) {
    if (!dcl_is_known(br->block->func->module->cx, ty_decl(flag->ty), DCL_K_BOOL)) return -1;
    if (flag->def) {
        const IrInst *i = flag->def;
        uint64_t bit;
        return i->op == IR_STRUCT_OP && i->operand_count == 1 &&
               ir_opt_integer_literal(i->operands[0], &bit, NULL) && bit < 2 ? (int)bit : -1;
    }
    for (unsigned d = 0; d < 8; ++d) {
        if (br->op == IR_COND_BR_OP && br->at.number == IR_OPEN) {
            const IrInst *test = br->operands[0]->def;
            if (test && test->op == IR_STRUCT_EXTRACT_OP && test->operands[0] == flag)
                return edge == 0;
        }
        const IrBlock *bb = br->block;
        if (bb == flag->block || bb->preds.count != 1) break;
        br = bb->preds.items[0]->last;
        if (br->op != IR_COND_BR_OP && br->op != IR_BR_OP) break;
        edge = br->at.succs[0].block == bb ? 0 : 1;
    }
    return -1;
}

/* Threading can turn distinct arguments into identical columns, or
 * leave a loop parameter forwarded unchanged along each backedge. */
bool ir_join_coalesce(IrFunc *f, Arena *a, const bool *pinned) {
    ir_preds(f);
    IrDom *dom = ir_dom(f, a);
    IrValue **by = NULL;
    for (uint32_t b = 1; b < f->blocks.count; ++b) {
        IrBlock *bb = f->blocks.items[b];
        if (!bb->params.count || bb->params.count > MAX_ARGS || !bb->preds.count ||
            bb->preds.count > MAX_EDGES) continue;
        IrValue *column[MAX_EDGES][MAX_ARGS];
        uint32_t edges = 0;
        for (; edges < bb->preds.count; ++edges) {
            const IrInst *br = bb->preds.items[edges]->last;
            if (br->op != IR_BR_OP && br->op != IR_COND_BR_OP) break;
            const IrSucc *e = &br->at.succs[incoming_edge(bb, edges)];
            if (e->count != bb->params.count) break;
            for (uint32_t p = 0; p < e->count; ++p)
                column[edges][p] = br->operands[e->first + p];
        }
        if (edges != bb->preds.count) continue;
        for (uint32_t p = 0; p < bb->params.count; ++p) {
            IrValue *v = bb->params.items[p], *same = NULL;
            if (!v->uses || v->own != IR_NONE || v->is_addr || pinned[v->id]) continue;
            const TlInfo *t = tl_info(f->module->cx, v->ty, NULL);
            if (!t || !t->is.known || !t->is.trivial || !t->is.copyable ||
                !t->fixed || t->raw_layout || t->addressable) continue;
            for (uint32_t k = 0; k < edges; ++k) {
                IrValue *arg = column[k][p];
                if (arg == v) continue;
                if (same && same != arg) { same = NULL; break; }
                same = arg;
            }
            if (!same && dcl_is_known(f->module->cx, ty_decl(v->ty), DCL_K_BOOL)) {
                int bit = -1;
                for (uint32_t k = 0; k < edges; ++k) {
                    IrValue *arg = column[k][p];
                    int next = edge_bit(bb->preds.items[k]->last, incoming_edge(bb, k), arg);
                    if (next < 0 || (bit >= 0 && bit != next)) { same = NULL; break; }
                    bit = next;
                    if (arg->def && ir_dominates(dom, arg->def->block, bb)) same = arg;
                }
            }
            if (same) {
                IrBlock *src = same->def ? same->def->block : same->block;
                if (src == bb || !ir_dominates(dom, src, bb)) same = NULL;
            }
            for (uint32_t q = 0; !same && q < p; ++q) {
                if (v->ty != bb->params.items[q]->ty) continue;
                uint32_t k = 0;
                while (k < edges && column[k][q] == column[k][p]) ++k;
                if (k == edges) same = bb->params.items[q];
            }
            if (!same || same->own != IR_NONE || same->is_addr || same->ty != v->ty) continue;
            if (!by) by = ONE_NEW_N(a, IrValue *, f->value_count);
            by[v->id] = same;
        }
    }
    if (!by) return false;
    ir_replace_uses(f, by);
    ir_join_cleanup(f, a, pinned);
    return true;
}
