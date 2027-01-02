/* Carry a known function through copies of a value with an immutable
 * callback field. Keep the original initialization, argument evaluation
 * and cleanups. Only the specialized callee uses a direct function. */
#include "ir_sequence.h"
#include "ir_opt.h"
#include "ir_opt_inlinable.h"
#include "ir_specialize.h"
#include "tl.h"

typedef struct {
    const Dcl *field;
    const Ty *type;
    IrFunc *fn;
    DclList fields;
    const IrValue *values[8];
} Callback;

static const IrValue *access_base(const IrValue *v) {
    while (v->def && v->def->op == IR_BEGIN_ACCESS_OP) v = v->def->operands[0];
    return v;
}

static bool returns_storage(const IrGlobal *g) {
    const IrFunc *f = g->addressor;
    if (!f || f->is_declaration || f->is_dynamic_replaceable || f->refused ||
        f->stage != IR_CANONICAL || f->blocks.count != 1) return false;
    const IrInst *ret = f->blocks.items[0]->last;
    if (ret->op != IR_RETURN_OP || ret->operand_count != 1) return false;
    const IrInst *ptr = ret->operands[0]->def;
    if (!ptr || ptr->op != IR_ADDRESS_TO_POINTER_OP) return false;
    const IrInst *addr = ptr->operands[0]->def;
    if (!addr || addr->op != IR_GLOBAL_ADDR_OP || addr->at.global != g) return false;
    const IrInst *once = addr->prev;
    if (!once || once->op != IR_BUILTIN_OP || ir_find_builtin(once->at.text) != IR_BI_ONCE ||
        once->operand_count != 2) return false;
    const IrInst *ref = once->operands[1]->def;
    return ref && ref->op == IR_FUNCTION_REF_OP && ref->at.func == g->init_once;
}

/* Follow a single path through the initializer. Requiring one publication
 * from a fresh aggregate, with no other copies, rules out values selected
 * by control flow and opaque initialization helpers. */
static bool initializer(IrModule *m, const IrGlobal *g, Callback *cb) {
    if (!g || !g->is_let || g->is_declaration || g->is_tls || !g->token || g->is_static ||
        (g->linkage != IR_PRIVATE && g->linkage != IR_HIDDEN) || !returns_storage(g)) return false;
    const IrFunc *init = g->init_once;
    if (!init || init->is_declaration || init->refused || init->is_dynamic_replaceable ||
        init->stage != IR_CANONICAL || !init->blocks.count || init->blocks.count > 24 ||
        init->value_count > 256 || init->generics) return false;
    const Dcl *decl = ty_decl(g->ty);
    DclList members;
    if (!decl || decl->kind != DCL_STRUCT || !dcl_fields(m->cx, decl, &cb->fields) ||
        cb->fields.count > 8 || !dcl_members(m->cx, decl, &members)) return false;
    for (uint32_t n = 0; n < members.count; ++n)
        if (members.items[n]->kind == DCL_DEINIT) return false;
    const TlInfo *t = tl_info(m->cx, g->ty, NULL);
    if (!t || !t->is.known || !t->is.copyable || t->is.address_only || !t->fixed ||
        !t->takable || t->addressable || t->raw_layout) return false;
    const IrBlock *bb = init->blocks.items[0];
    const IrValue *owner = NULL;
    uint32_t projections = 0;
    bool published = false;
    for (uint32_t k = 0; k < init->blocks.count; ++k) {
        for (const IrInst *i = bb->first; i; i = i->next) {
            switch (i->op) {
            case IR_GLOBAL_ADDR_OP:
                if (i->at.global != g || i->results[0]->uses != 1) return false;
                break;
            case IR_ALLOC_GLOBAL_OP:
                if (i->at.global != g) return false;
                break;
            case IR_ALLOC_STACK_OP:
                if (i->results[0]->ty != g->ty) break;
                if (owner || i->operand_count) return false;
                owner = i->results[0];
                break;
            case IR_INTEGER_LITERAL_OP: case IR_STRUCT_OP: case IR_TUPLE_OP: case IR_ENUM_OP:
            case IR_DEALLOC_STACK_OP: case IR_LOAD_OP: case IR_TUPLE_ELEMENT_ADDR_OP:
            case IR_INIT_ENUM_DATA_ADDR_OP: case IR_INJECT_ENUM_ADDR_OP:
            case IR_COPY_VALUE_OP: case IR_DESTROY_VALUE_OP: case IR_DESTROY_ADDR_OP:
            case IR_BEGIN_BORROW_OP: case IR_END_BORROW_OP: case IR_END_ACCESS_OP:
            case IR_FUNCTION_REF_OP: case IR_THIN_TO_THICK_OP: case IR_BR_OP:
                break;
            case IR_BEGIN_ACCESS_OP:
                if (i->at.flags & IR_F_DYNAMIC) return false;
                break;
            case IR_STRUCT_ELEMENT_ADDR_OP:
                if (access_base(i->operands[0]) != owner || i->results[0]->uses != 1 ||
                    ++projections > cb->fields.count) return false;
                break;
            case IR_STORE_OP: {
                const IrInst *field = i->operands[1]->def;
                if (!field || field->op != IR_STRUCT_ELEMENT_ADDR_OP) {
                    if (i->at.flags != IR_F_TRIVIAL) return false;
                    break;
                }
                uint32_t n = 0;
                while (n < cb->fields.count && cb->fields.items[n] != field->at.decl) ++n;
                if (published || n == cb->fields.count || cb->values[n]) return false;
                cb->values[n] = i->operands[0];
                if (i->at.flags == IR_F_TRIVIAL) {
                    const TlInfo *part = tl_info(m->cx, cb->values[n]->ty, NULL);
                    if (!part || !part->is.known || !part->is.trivial || !part->is.copyable ||
                        !part->fixed || part->addressable || part->raw_layout) return false;
                    break;
                }
                if (cb->fn || i->at.flags != IR_F_INIT || !(field->at.decl->flags & DCL_F_LET))
                    return false;
                const IrValue *v = i->operands[0];
                while (v->def && (v->def->op == IR_COPY_VALUE_OP || v->def->op == IR_BEGIN_BORROW_OP))
                    v = v->def->operands[0];
                cb->field = field->at.decl;
                cb->type = v->ty;
                cb->fn = ir_plain_callback(m, v->def);
                if (!cb->fn) return false;
                break;
            }
            case IR_COPY_ADDR_OP: {
                const IrInst *dst = i->operands[1]->def;
                if (published || i->at.flags != IR_F_INIT || i->operands[0] != owner ||
                    !dst || dst->op != IR_GLOBAL_ADDR_OP || dst->at.global != g) return false;
                for (uint32_t n = 0; n < cb->fields.count; ++n) if (!cb->values[n]) return false;
                published = true;
                break;
            }
            case IR_RETURN_OP: return published && cb->fn && k + 1 == init->blocks.count;
            default: return false;
            }
        }
        if (bb->last->op != IR_BR_OP || bb->last->operand_count) return false;
        bb = bb->last->at.succs[0].block;
    }
    return false;
}

/* Only the callee operand and its destroy may depend on the loaded
 * function. Retain calls with a different abstraction or isolation. */
static const IrValue *invoked(const IrInst *call, const Callback *cb) {
    if (call->op != IR_APPLY_OP || call->at.flags || call->at.sig || call->at.subs) return NULL;
    const IrValue *v = call->operands[0];
    if (v->ty != cb->type || v->uses != 2 || !v->def || v->def->op != IR_LOAD_OP ||
        v->def->at.flags != IR_F_COPY || v->def->block != call->block) return NULL;
    const IrInst *field = v->def->operands[0]->def;
    if (!field || field->op != IR_STRUCT_ELEMENT_ADDR_OP || field->at.decl != cb->field)
        return NULL;
    const IrInst *end = call->next;
    while (end && end->op == IR_END_ACCESS_OP) end = end->next;
    if (!end || end->op != IR_DESTROY_VALUE_OP || end->operands[0] != v) return NULL;
    return access_base(field->operands[0]);
}

/* Each aggregate is a private copy of the indicated parameter. Mutations
 * of sibling fields are fine, but no write or escape of the entire value
 * or of the function field may be hidden behind an alias. */
static bool *bindings(IrFunc *from, const IrValue *arg, const Callback *cb, Arena *a) {
    const IrValue **source = ONE_NEW_N(a, const IrValue *, from->value_count);
    for (uint32_t k = 0; k < from->blocks.count; ++k) {
        for (const IrInst *i = from->blocks.items[k]->first; i; i = i->next) {
            for (uint32_t n = 0; n < i->operand_count; ++n) {
                const IrValue *v = i->operands[n];
                if (!v->is_addr || v->ty != arg->ty) continue;
                const IrValue *base = access_base(v);
                if (base != arg && (!base->def || base->def->op != IR_ALLOC_STACK_OP)) return NULL;
                switch (i->op) {
                case IR_BEGIN_ACCESS_OP: case IR_END_ACCESS_OP:
                case IR_DESTROY_ADDR_OP: case IR_DEALLOC_STACK_OP:
                    break;
                case IR_STRUCT_ELEMENT_ADDR_OP:
                    if (i->at.decl == cb->field && (i->results[0]->uses != 1 || !i->next ||
                        i->next->op != IR_LOAD_OP || i->next->at.flags != IR_F_COPY ||
                        i->next->operands[0] != i->results[0])) return NULL;
                    break;
                case IR_COPY_ADDR_OP:
                    if (i->at.flags != IR_F_INIT) return NULL;
                    if (n == 1) {
                        if (base == arg || source[base->id]) return NULL;
                        source[base->id] = access_base(i->operands[0]);
                    }
                    break;
                default: return NULL;
                }
            }
        }
    }
    bool *bound = NULL;
    for (uint32_t k = 0; k < from->blocks.count; ++k) {
        for (const IrInst *i = from->blocks.items[k]->first; i; i = i->next) {
            const IrValue *v = invoked(i, cb);
            if (!v || v->ty != arg->ty) continue;
            for (unsigned d = 0; v && v != arg && d < 8; ++d) v = source[v->id];
            if (v != arg) continue;
            if (!bound) bound = ONE_NEW_N(a, bool, from->value_count);
            bound[i->operands[0]->id] = true;
        }
    }
    return bound;
}

static const IrGlobal *argument(const IrInst *call, IrValue *slot) {
    const IrInst *end = call->next;
    if (end && end->op == IR_STORE_OP && end->at.flags == IR_F_TRIVIAL) end = end->next;
    if (!slot->def || slot->def->op != IR_ALLOC_STACK_OP || slot->uses != 4 ||
        !end || end->op != IR_DESTROY_ADDR_OP || end->operands[0] != slot ||
        !end->next || end->next->op != IR_DEALLOC_STACK_OP || end->next->operands[0] != slot)
        return NULL;
    const IrInst *store = slot->def->next;
    if (slot->def->block != call->block || !store || store->op != IR_STORE_OP ||
        store->at.flags != IR_F_INIT || store->operands[1] != slot) return NULL;
    const IrInst *load = store->operands[0]->def;
    if (!load || load->op != IR_LOAD_OP || load->at.flags != IR_F_COPY) return NULL;
    const IrInst *addr = load->operands[0]->def;
    return addr && addr->op == IR_GLOBAL_INIT_ADDR_OP ? addr->at.global : NULL;
}

static IrFunc *specialize(IrModule *m, IrInst *call, Arena *a) {
    if (call->op != IR_APPLY_OP || call->operand_count < 2 || call->at.subs || call->at.sig ||
        call->at.flags) return NULL;
    IrInst *ref = call->operands[0]->def;
    IrFunc *orig = ref && ref->op == IR_FUNCTION_REF_OP ? ref->at.func : NULL;
    if (!orig || orig == call->block->func || !orig->spec_origin || orig->linkage != IR_PRIVATE ||
        orig->stage != IR_CANONICAL || orig->is_declaration || orig->refused || !orig->blocks.count ||
        orig->blocks.count > 128 || orig->value_count > 1024 || orig->generics || orig->opt_cycle ||
        orig->context || orig->file_bound || orig->is_dynamic_replaceable || orig->defers.count ||
        orig->opened_count || orig->inlinable_ext || orig->template_helper) return NULL;
    const IrSig *s = orig->sig;
    if (!s || s->rep != IR_REP_THIN || s->generics || s->error || s->async || s->coro != IR_CORO_NONE ||
        s->caller_iso || s->erased_iso || s->pseudogeneric || !s->param_count) return NULL;
    uint32_t first = ir_sig_first_param(s);
    if (first + s->param_count != call->operand_count - 1 ||
        orig->blocks.items[0]->params.count != call->operand_count - 1) return NULL;
    for (uint32_t p = 0; p < s->param_count; ++p) {
        if (s->params[p].conv != IR_INDIRECT_IN_GUARANTEED ||
            s->params[p].isolated || s->params[p].sending) continue;
        const IrGlobal *g = argument(call, call->operands[1 + first + p]);
        Callback cb = {0};
        if (!g || g->ty != s->params[p].ty || !initializer(m, g, &cb)) continue;
        IrSpecKey key = {.kind = IR_SPEC_FIELD, .origin = orig, .parameter = p,
                         .closure = cb.fn, .global = g};
        IrFunc *fn = ir_spec_lookup(m, &key);
        if (fn) return fn->refused || fn->is_declaration ? NULL : fn;
        const bool *bound = bindings(orig, orig->blocks.items[0]->params.items[first + p], &cb, a);
        if (!bound) continue;
        uint32_t mark = one_mark(m->cx);
        fn = ir_spec_create(m, &key, s, orig->value_count + orig->blocks.count);
        if (!fn) return NULL;
        fn->is_const_spec = orig->is_const_spec;
        return ir_spec_finish(m, fn, mark, ir_clone_callback_body(fn, orig, bound, cb.fn, a));
    }
    return NULL;
}

bool ir_specialize_callback_fields(IrModule *m, IrFunc *f, Arena *arena) {
    if (!ir_opt_module_mode(m->cx) || m->cx->options->optimize != ONE_LEVEL_SPEED ||
        m->cx->options->debug_variables || m->specs_closed || f->generics || f->inlinable_ext)
        return false;
    bool changed = false;
    for (uint32_t k = 0; k < f->blocks.count; ++k) {
        for (IrInst *i = f->blocks.items[k]->first; i; i = i->next) {
            IrFunc *fn = specialize(m, i, arena);
            if (!fn) continue;
            IrInst *ref = ir_insert_before(i, IR_FUNCTION_REF_OP, NULL, 0, &(IrAttrs){.func = fn}, NULL, 0);
            --i->operands[0]->uses;
            i->operands[0] = ref->results[0];
            ++i->operands[0]->uses;
            changed = true;
        }
    }
    return changed;
}

/* Rebuild constant, trivial fields after inlining has exposed the
 * initializer. Publishing the aggregate and owning the callback remain
 * the responsibility of the original code. */
static bool literal(const IrValue *v, unsigned *budget) {
    const IrInst *i = v->def;
    if (!i || !*budget || v->is_addr || v->own != IR_NONE) return false;
    --*budget;
    if (i->op == IR_INTEGER_LITERAL_OP) return true;
    if (i->op != IR_TUPLE_OP && i->op != IR_STRUCT_OP && i->op != IR_ENUM_OP) return false;
    if (i->operand_count > 4) return false;
    for (uint32_t k = 0; k < i->operand_count; ++k)
        if (!literal(i->operands[k], budget)) return false;
    return true;
}

static IrValue *materialize(IrInst *at, const IrValue *v) {
    const IrInst *i = v->def;
    IrValue *args[4];
    for (uint32_t k = 0; k < i->operand_count; ++k) args[k] = materialize(at, i->operands[k]);
    return ir_insert_before(at, i->op, args, i->operand_count, &i->at, NULL, 0)->results[0];
}

static const IrValue *initial_field(const Callback *cb, const Dcl *field) {
    for (uint32_t n = 0; n < cb->fields.count; ++n) {
        if (cb->fields.items[n] != field) continue;
        unsigned budget = 16;
        return literal(cb->values[n], &budget) ? cb->values[n] : NULL;
    }
    return NULL;
}

typedef struct {
    IrInst *copy;
    bool invalid, projected, exported;
} Origin;

static bool local_origin(Origin *origin, IrValue *slot, IrValue *parameter) {
    if (origin[slot->id].exported) return false;
    for (unsigned depth = 0; depth < 8; ++depth) {
        const Origin *o = &origin[slot->id];
        if (!slot->def || slot->def->op != IR_ALLOC_STACK_OP || slot->def->operand_count ||
            o->invalid || !o->copy || (depth && o->projected)) return false;
        slot = o->copy->operands[0];
        if (slot == parameter) return true;
    }
    return false;
}

static bool local_access(const IrInst *i, const IrValue *addr) {
    if (i->op == IR_TUPLE_ELEMENT_ADDR_OP) {
        addr = i->results[0];
        if (addr->uses != 1 || !i->next) return false;
        i = i->next;
    }
    return i->at.flags == IR_F_TRIVIAL &&
           ((i->op == IR_LOAD_OP && i->operands[0] == addr) ||
            (i->op == IR_STORE_OP && i->operands[1] == addr));
}

bool ir_local_callback_state(IrFunc *f, Arena *a) {
    uint32_t p;
    const IrGlobal *g = ir_spec_field_source(f, &p);
    if (!g || !g->init_once || g->init_once->blocks.count != 1 || f->blocks.count > 256 ||
        f->value_count > 4096 || f->generics ||
        p >= f->sig->param_count || f->sig->params[p].ty != g->ty) return false;
    Callback cb = {0};
    if (!initializer(f->module, g, &cb)) return false;
    IrValue *arg = f->blocks.items[0]->params.items[ir_sig_first_param(f->sig) + p];
    uint32_t vc = f->value_count;
    /* Only the terminal copy may use fields, and the address of a field
     * must never escape. Keep the aggregate's own copy and destruction
     * intact. Initialize the new slots at the copy, which may be in a loop. */
    Origin *origin = ONE_NEW_N(a, Origin, vc);
    ONE_VEC(IrInst *) fields = {0};
    ONE_VEC(IrInst *) ends = {0};
    for (uint32_t k = 0; k < f->scopes.count; ++k) {
        const IrValue *v = f->scopes.items[k]->value;
        if (!v) continue;
        if (v->def && v->def->op == IR_TUPLE_ELEMENT_ADDR_OP) v = v->def->operands[0];
        if (v->def && v->def->op == IR_STRUCT_ELEMENT_ADDR_OP) v = v->def->operands[0];
        origin[v->id].invalid = true;
    }
    for (uint32_t k = 0; k < f->blocks.count; ++k) {
        for (IrInst *i = f->blocks.items[k]->first; i; i = i->next) {
            for (uint32_t n = 0; n < i->operand_count; ++n) {
                IrValue *v = i->operands[n];
                if (!v->is_addr) continue;
                if (v->def && v->def->op == IR_STRUCT_ELEMENT_ADDR_OP &&
                    v->def->operands[0]->ty == g->ty && !local_access(i, v))
                    origin[v->def->operands[0]->id].invalid = true;
                if (v->ty != g->ty) continue;
                Origin *o = &origin[v->id];
                if (i->op == IR_COPY_ADDR_OP && i->at.flags == IR_F_INIT) {
                    if (!n) o->exported = true;
                    else if (o->copy) o->invalid = true;
                    else o->copy = i;
                } else if (i->op == IR_STRUCT_ELEMENT_ADDR_OP) {
                    *ONE_PUSH(a, &fields) = i;
                    o->projected = true;
                } else if (i->op == IR_DEALLOC_STACK_OP) {
                    *ONE_PUSH(a, &ends) = i;
                } else if (i->op != IR_DESTROY_ADDR_OP) o->invalid = true;
            }
        }
    }
    if (fields.count > 64 || ends.count > 64 || origin[arg->id].invalid ||
        origin[arg->id].copy || origin[arg->id].projected) return false;
    IrValue **replacements = ONE_NEW_N(a, IrValue *, vc);
    bool changed = false;
    for (uint32_t k = 0; k < fields.count; ++k) {
        IrInst *i = fields.items[k];
        IrValue *slot = i->operands[0];
        if (replacements[i->results[0]->id] || !local_origin(origin, slot, arg)) continue;
        const IrValue *value = initial_field(&cb, i->at.decl);
        if (!value || value->ty != i->results[0]->ty) continue;
        IrValue *sub = ir_insert_before(slot->def, IR_ALLOC_STACK_OP, NULL, 0,
                                         &(IrAttrs){.ty = value->ty}, NULL, 0)->results[0];
        IrInst *copy = origin[slot->id].copy;
        IrValue *start = materialize(copy, value);
        ir_insert_before(copy, IR_STORE_OP, (IrValue *[]){start, sub}, 2,
                         &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
        for (uint32_t j = 0; j < ends.count; ++j) {
            IrInst *end = ends.items[j];
            if (end->operands[0] == slot)
                ir_insert_before(end->next, IR_DEALLOC_STACK_OP, &sub, 1, NULL, NULL, 0);
        }
        for (uint32_t j = k; j < fields.count; ++j) {
            IrInst *q = fields.items[j];
            if (q->operands[0] == slot && q->at.decl == i->at.decl)
                replacements[q->results[0]->id] = sub;
        }
        changed = true;
    }
    if (!changed) return false;
    IrValue **by = ONE_NEW_N(a, IrValue *, f->value_count);
    for (uint32_t i = 0; i < vc; ++i) by[i] = replacements[i];
    ir_replace_uses(f, by);
    for (uint32_t k = 0; k < fields.count; ++k)
        if (by[fields.items[k]->results[0]->id]) ir_remove(fields.items[k]);
    return true;
}
