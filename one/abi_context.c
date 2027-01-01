#include "abi_internal.h"

/* Both stack and heap contexts reserve the two-word object header. The
 * isolation, generic environment and captured callee precede the captures
 * so even a destructor can find the metadata for its first dynamic field. */
static bool context_words(AbiBox *box, uint32_t count, uint32_t *offset) {
    if (count > (UINT32_MAX - box->size) / 8) return false;
    *offset = count ? box->size : UINT32_MAX;
    box->size += count * 8;
    return true;
}

static bool context_prefix(AbiBox *box, const AbiCall *call) {
    const AbiContext *p = &box->plan;
    bool thick = p->callee->rep == IR_REP_THICK;
    box->header = box->size = 16;
    box->align = p->on_stack ? 16 : 8;
    box->fixed = true;
    box->generic_count = call->generic_count;
    box->generics = call->generics;
    if (box->generic_count && !box->generics) return false;
    return context_words(box, p->isolated_any ? 2 : 0, &box->isolation_offset) &&
           context_words(box, box->generic_count, &box->generics_offset) &&
           context_words(box, p->dynamic_callee, &box->code_offset) &&
           context_words(box, p->dynamic_callee && thick, &box->context_offset);
}

/* Offset and size use the substituted value. The declared convention tells
 * the thunk whether the original parameter takes an address. */
static bool capture_layout(OneCx *cx, AbiBox *box, AbiCapture *field,
                           const Ty *type, IrConv conv, const GenSig *in) {
    if (!ty_known(type) || type->kind == TY_UNKNOWN) return false;
    bool indirect = conv == IR_INDIRECT_IN || conv == IR_INDIRECT_IN_GUARANTEED;
    field->type = type;
    field->offset = UINT32_MAX;
    if (conv == IR_INDIRECT_ALIASABLE || (indirect && box->plan.on_stack)) {
        field->kind = ABI_CAPTURE_ALIAS;
        field->size = field->align = 8;
    } else {
        if (!indirect && conv != IR_IN_TRIVIAL && conv != IR_IN_GUARANTEED && conv != IR_IN_OWNED)
            return false;
        const TlInfo *layout = tl_info(cx, type, in);
        if (!layout || !layout->is.known || (!indirect && layout->is.address_only)) return false;
        if (!layout->fixed) {
            if (!indirect || (ty_is_dependent(type) && !box->generic_count)) return false;
            field->kind = ABI_CAPTURE_DYNAMIC;
            box->fixed = false;
            return true;
        }
        field->kind = ABI_CAPTURE_VALUE;
        field->size = layout->size;
        field->align = layout->align;
        if (!field->align || (field->align & (field->align - 1))) return false;
    }
    if (field->align > box->align) box->align = field->align;
    /* After a dynamic field, size is the unrounded prefix length. Resume
     * layout there, applying each remaining align/size pair in order, with
     * the dynamic pairs supplied by metadata. align is the static minimum. */
    if (!box->fixed) return true;
    return abi_align_u32(box->size, field->align, &field->offset) &&
           field->offset != UINT32_MAX && abi_add_u32(field->offset, field->size, &box->size);
}

const AbiBox *abi_context(OneCx *cx, const AbiContext *plan) {
    if (!cx || !cx->arena || !plan || !plan->callee || !plan->closure) return NULL;
    const IrSig *callee = plan->callee, *closure = plan->closure;
    if (closure->rep != IR_REP_THICK || closure->erased_iso != plan->isolated_any ||
        (plan->on_stack && !closure->noescape) || (callee->noescape && !plan->on_stack) ||
        closure->async != callee->async || closure->caller_iso != callee->caller_iso ||
        callee->coro != IR_CORO_NONE || closure->coro != IR_CORO_NONE ||
        plan->capture_count > callee->param_count ||
        closure->param_count != callee->param_count - plan->capture_count ||
        (callee->param_count && !callee->params) || (closure->param_count && !closure->params))
        return NULL;
    switch (callee->rep) {
        case IR_REP_THICK:
            if (!plan->dynamic_callee) return NULL;
            break;
        case IR_REP_THIN:
        case IR_REP_CLOSURE:
        case IR_REP_METHOD:
        case IR_REP_WITNESS:
            break;
        default: return NULL;
    }
    const AbiCall *call = abi_call_with(cx, callee, plan->subs, plan->in);
    if (!call || !call->applied || call->applied->param_count != callee->param_count ||
        (callee->param_count && !call->applied->params)) return NULL;
    AbiBox box = {.plan = *plan, .count = plan->capture_count};
    if (!context_prefix(&box, call)) return NULL;
    const GenSig *in = !plan->subs && callee->generics ? callee->generics : plan->in;
    AbiCapture *fields = box.count ? ONE_NEW_N(cx->arena, AbiCapture, box.count) : NULL;
    for (uint32_t i = 0; i < box.count; ++i) {
        uint32_t index = closure->param_count + i;
        if (!capture_layout(cx, &box, &fields[i], call->applied->params[index].ty,
                            callee->params[index].conv, in)) return NULL;
    }
    box.captures = fields;
    AbiBox *out = ONE_NEW(cx->arena, AbiBox);
    *out = box;
    return out;
}

/* The forwarder and destructor have ordinary method signatures. Their
 * last argument is the address of the context, including its header.
 * The argument number can differ from the parameter number when there
 * are indirect results or a typed error address. */
const AbiCall *abi_entry_checked(OneCx *cx, const IrFunc *f, const char **why) {
    if (!f) {
        if (why) *why = "missing function";
        return NULL;
    }
    const AbiCall *plain = abi_plan_checked(cx, f->sig, NULL, f->generics, why);
    const AbiBox *box = f->context;
    if (!plain || !box || !box->generic_count) return plain;

    if (why) *why = "invalid generic closure context";
    uint32_t self = ir_sig_self(f->sig);
    if (f->sig->rep != IR_REP_METHOD || self == UINT32_MAX || f->sig->generics ||
        f->sig->params[self].conv != IR_INDIRECT_ALIASABLE || !box->generics ||
        !box->plan.callee || f->generics != box->plan.callee->generics ||
        box->header != 16 || box->generics_offset != box->header + (box->plan.isolated_any ? 16u : 0u) ||
        box->generics_offset > box->size || box->generic_count > (box->size - box->generics_offset) / 8)
        return NULL;
    uint32_t arg = 0;
    for (; arg < plain->arg_count; ++arg) {
        const AbiArg *a = &plain->args[arg];
        if (a->kind == ABI_ARG_ADDRESS && a->index == self && a->ir_index != UINT32_MAX &&
            a->count == 1 && a->spots[0].where == ABI_X && a->spots[0].reg == 20) break;
    }
    if (arg == plain->arg_count) return NULL;

    AbiCall *entry = ONE_NEW(cx->arena, AbiCall);
    *entry = *plain;
    AbiGeneric *keys = ONE_NEW_N(cx->arena, AbiGeneric, box->generic_count);
    AbiStep *steps = ONE_NEW_N(cx->arena, AbiStep, box->generic_count);
    uint32_t first = (box->generics_offset - box->header) / 8;
    for (uint32_t i = 0; i < box->generic_count; ++i) {
        steps[i] = (AbiStep){.kind = ABI_STEP_CONTEXT, .index = first + i, .subject = UINT32_MAX};
        keys[i] = box->generics[i];
        keys[i].arg = arg;
        keys[i].of_instance = false;
        keys[i].steps = &steps[i];
        keys[i].step_count = 1;
    }
    entry->generics = keys;
    entry->generic_count = box->generic_count;
    if (why) *why = NULL;
    return entry;
}

const AbiCall *abi_entry(OneCx *cx, const IrFunc *f) {
    return abi_entry_checked(cx, f, NULL);
}
