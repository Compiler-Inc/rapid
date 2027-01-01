#include "abi_internal.h"

#include <limits.h>

#define LABEL(table, k) ((unsigned)(k) < sizeof(table) / sizeof((table)[0]) ? (table)[k] : "?")

/* Number compound types by first appearance, never by their interning IDs.
 * Printing their definitions from a queue bounds both output and stack use
 * even for a type containing many references to the same nested tuple. */
typedef struct {
    OneText *out;
    ONE_VEC(const Ty *) types;
    uint32_t *slots; /* one-based indices into types */
    size_t capacity;
} Printer;

static uint32_t *type_slot(Printer *p, const Ty *t) {
    uintptr_t h = ((uintptr_t)t >> 3) * UINT64_C(0x9e3779b97f4a7c15);
    for (size_t i = h ^ (h >> 32);; ++i) {
        uint32_t *slot = &p->slots[i & (p->capacity - 1)];
        if (!*slot || p->types.items[*slot - 1] == t) return slot;
    }
}

static void name(OneText *out, StrView s) {
    if (!s.ptr || !s.len) { one_text(out, "_"); return; }
    while (s.len) {
        int n = s.len > INT_MAX ? INT_MAX : (int)s.len;
        one_text(out, "%.*s", n, s.ptr);
        s.ptr += n;
        s.len -= (uint32_t)n;
    }
}

static void decl(OneText *out, const Dcl *d) {
    if (d) name(out, d->name);
    else one_text(out, "?");
}

static void type(Printer *p, const Ty *t) {
    OneText *out = p->out;
    if (!t) { one_text(out, "?"); return; }
    switch (t->kind) {
    case TY_BUILTIN: one_text(out, "Builtin."); name(out, t->as.builtin); return;
    case TY_PARAM:
        one_text(out, "%s$%u_%u", t->as.param.is_pack ? "each " : "",
                 t->as.param.depth, t->as.param.index);
        return;
    case TY_INTEGER: one_text(out, "%lld", (long long)t->as.integer); return;
    case TY_NOMINAL:
        if (!t->as.nominal.arg_count) { decl(out, t->as.nominal.decl); return; }
        break;
    case TY_TUPLE: if (!t->as.tuple.count) { one_text(out, "()"); return; } break;
    default: break;
    }
    if (p->types.count >= p->capacity / 2) {
        p->capacity = p->capacity ? 2 * p->capacity : 16;
        p->slots = ONE_NEW_N(out->arena, uint32_t, p->capacity);
        for (uint32_t i = 0; i < p->types.count; ++i)
            *type_slot(p, p->types.items[i]) = i + 1;
    }
    uint32_t *slot = type_slot(p, t);
    if (!*slot) {
        *ONE_PUSH(out->arena, &p->types) = t;
        *slot = p->types.count;
    }
    one_text(out, "t%u", *slot - 1);
}

static void constraints(Printer *p, const GenReq *reqs, uint32_t count) {
    static const char *const op[] = {": ", " == ", ": ", ": AnyObject", " ~ ", ": ~"};
    for (uint32_t i = 0; i < count; ++i) {
        const GenReq *r = &reqs[i];
        one_text(p->out, "%s", i ? ", " : " where ");
        type(p, r->subject);
        one_text(p->out, "%s", LABEL(op, r->kind));
        if (r->proto) decl(p->out, r->proto);
        else if (r->type) type(p, r->type);
    }
}

static const char *convention(IrConv c) {
    static const char *const conventions[] = {
        "owned", "guaranteed", "trivial", "in", "in_guaranteed", "inout", "inout_aliasable",
        "pack_guaranteed", "pack_owned", "pack_inout", "owned", "trivial", "unowned",
        "autoreleased", "unowned_inner_pointer", "guaranteed", "guaranteed_address", "inout", "out", "pack_out"
    };
    return LABEL(conventions, c);
}

static void slots(Printer *p, const IrSlotTy *list, uint32_t n) {
    one_text(p->out, "(");
    for (uint32_t i = 0; i < n; ++i) {
        const IrSlotTy *s = &list[i];
        one_text(p->out, "%s@%s %s%s", i ? ", " : "", convention(s->conv),
                 s->isolated ? "isolated " : "", s->sending ? "sending " : "");
        type(p, s->ty);
    }
    one_text(p->out, ")");
}

static const char *representation(IrRep rep) {
    static const char *const reps[] = {
        "thick", "thin", "method", "witness", "closure", "objc_method", "c", "block",
        "keypath_getter", "keypath_setter", "keypath_equals", "keypath_hash"
    };
    return LABEL(reps, rep);
}

const char *abi_problem(const AbiBuild *b) {
    const char *rep = representation(b->call->sig->rep);
    if (!b->problem || b->slot_index == UINT32_MAX)
        return one_printf(b->cx->arena, "@%s %s", rep, b->problem ? b->problem : "signature");
    const char *head = one_printf(b->cx->arena, "@%s %s %u (@%s %s", rep, b->problem, b->slot_index,
                                  convention(b->slot.conv), abi_type_category(b->slot.ty));
    const TlInfo *info = b->slot.ty ? tl_info(b->cx, b->slot.ty, abi_scope(b)) : NULL;
    if (!info || info->is.known) return one_printf(b->cx->arena, "%s)", head);
    return one_printf(b->cx->arena, "%s %s, %s)", head, ty_str(b->cx, b->slot.ty), tl_info_gap(b->cx, b->slot.ty, abi_scope(b)));
}

static void signature(Printer *p, const IrSig *s) {
    OneText *out = p->out;
    if (!s) { one_text(out, "?"); return; }
    one_text(out, "@%s", representation(s->rep));
    if (s->witness_proto) { one_text(out, " "); decl(out, s->witness_proto); }
    if (s->coro) one_text(out, " %s", s->coro == IR_CORO_YIELD_ONCE ? "yield_once" : "yield_once_2");
    if (s->sendable) one_text(out, " sendable");
    if (s->noescape) one_text(out, " noescape");
    if (s->pseudogeneric) one_text(out, " pseudogeneric");
    if (s->caller_iso) one_text(out, " caller_iso");
    if (s->erased_iso) one_text(out, " erased_iso");
    if (s->foreign && s->foreign->variadic) one_text(out, " variadic(fixed=%u)", s->foreign->fixed_args);
    const GenSig *g = s->generics;
    if (g) {
        one_text(out, " <");
        uint32_t k = 0;
        for (uint32_t d = 0; d < g->depth_count; ++d) {
            for (uint32_t i = 0; i < g->depth_counts[d]; ++i, ++k) {
                const GenParam *a = &g->params[k];
                one_text(out, "%s%s$%u_%u%s%s", k ? ", " : "",
                         a->is_pack ? "each " : a->is_value ? "let " : "", d, i,
                         a->not_copyable ? " ~Copyable" : "", a->not_escapable ? " ~Escapable" : "");
            }
        }
        constraints(p, g->reqs, g->req_count);
        one_text(out, ">");
    }
    one_text(out, " ");
    slots(p, s->params, s->param_count);
    if (s->async) one_text(out, " async");
    if (s->error) { one_text(out, " throws"); slots(p, s->error, 1); }
    if (s->yield_count) { one_text(out, " yields "); slots(p, s->yields, s->yield_count); }
    one_text(out, " -> ");
    slots(p, s->results, s->result_count);
}

static void definition(Printer *p, const Ty *t) {
    static const char *const meta[] = {"formal", "thin", "thick", "objc"};
    static const char *const refs[] = {"weak", "unowned", "unmanaged"};
    OneText *out = p->out;
    switch (t->kind) {
    case TY_NOMINAL:
    case TY_PACK: {
        bool pack = t->kind == TY_PACK;
        if (pack) one_text(out, "Pack");
        else decl(out, t->as.nominal.decl);
        uint32_t n = pack ? t->as.pack.count : t->as.nominal.arg_count;
        const Ty *const *args = pack ? t->as.pack.elems : t->as.nominal.args;
        one_text(out, "<");
        for (uint32_t i = 0; i < n; ++i) {
            if (i) one_text(out, ", ");
            type(p, args[i]);
        }
        one_text(out, ">");
        break;
    }
    case TY_TUPLE:
        one_text(out, "(");
        for (uint32_t i = 0; i < t->as.tuple.count; ++i) {
            const TyElem *e = &t->as.tuple.elems[i];
            if (i) one_text(out, ", ");
            if (e->label.len) { name(out, e->label); one_text(out, ": "); }
            type(p, e->type);
        }
        one_text(out, ")");
        break;
    case TY_LFUNC: signature(p, t->as.lfunc); break;
    case TY_FUNC:
        one_text(out, "function(");
        for (uint32_t i = 0; i < t->as.func.param_count; ++i) {
            if (i) one_text(out, ", ");
            type(p, t->as.func.params[i].type);
        }
        one_text(out, ")%s", t->as.func.async ? " async" : "");
        if (t->as.func.thrown) { one_text(out, " throws "); type(p, t->as.func.thrown); }
        one_text(out, " -> ");
        type(p, t->as.func.result);
        break;
    case TY_METATYPE: case TY_EXIST_META:
        one_text(out, "@%s ", LABEL(meta, t->meta)); type(p, t->as.inner); one_text(out, ".Type"); break;
    case TY_EXIST:
        one_text(out, "any ");
        for (uint32_t i = 0; i < t->as.exist.proto_count; ++i) {
            if (i) one_text(out, " & ");
            decl(out, t->as.exist.protos[i]);
        }
        if (t->as.exist.superclass || t->as.exist.any_object) {
            if (t->as.exist.proto_count) one_text(out, " & ");
            if (t->as.exist.superclass) type(p, t->as.exist.superclass);
            else one_text(out, "AnyObject");
        } else if (!t->as.exist.proto_count) one_text(out, "Any");
        constraints(p, t->as.exist.reqs, t->as.exist.req_count);
        break;
    case TY_ASSOC: type(p, t->as.assoc.base); one_text(out, "."); decl(out, t->as.assoc.assoc); break;
    case TY_OPAQUE: one_text(out, "opaque[%u] ", t->as.opaque.index); decl(out, t->as.opaque.owner); break;
    case TY_OPENED: one_text(out, "opened[%u] ", t->as.opened.id); type(p, t->as.opened.exist); break;
    case TY_PACK_ELEMENT:
        one_text(out, "element[%u] ", t->as.pack_element.id); type(p, t->as.pack_element.pack); break;
    case TY_REF: one_text(out, "%s ", LABEL(refs, t->as.ref.kind)); type(p, t->as.ref.type); break;
    case TY_PACK_EXPANSION: one_text(out, "repeat "); type(p, t->as.inner); break;
    case TY_SELF: one_text(out, "Self "); type(p, t->as.inner); break;
    case TY_ERROR_BOX: one_text(out, "error_box "); type(p, t->as.inner); break;
    case TY_BLOCK_STORAGE: one_text(out, "block_storage "); type(p, t->as.inner); break;
    default: one_text(out, "?"); break;
    }
}

static const char *kind(AbiArgKind k) {
    static const char *const names[] = {
        "value", "address", "result-address", "error-address", "context", "metadata",
        "witness", "pack-length", "self-metadata", "self-witness", "selector", "block",
        "isolation", "async-context", "generic-value", "metadata-pack", "witness-pack",
        "coroutine-buffer", "continuation"
    };
    return LABEL(names, k);
}

static void spot(OneText *out, const AbiSpot *s, const AbiPiece *piece) {
    if (!s) { one_text(out, "memory"); return; }
    unsigned reg = s->reg;
    switch (s->where) {
    case ABI_X:
        one_text(out, "x%u", reg);
        if (piece && piece->cls == ABI_PAIR) one_text(out, ":x%u", reg + 1);
        break;
    case ABI_D: {
        uint8_t width = piece ? piece->width : 8;
        one_text(out, "%c%u", width == 16 ? 'q' : width == 4 ? 's' : width == 2 ? 'h' : 'd', reg);
        break;
    }
    case ABI_STACK: one_text(out, "[sp+%u]", s->offset); break;
    case ABI_CONTEXT: one_text(out, "[x22+%u]", s->offset); break;
    case ABI_MEMORY: one_text(out, "[x%u+%u]", reg, s->offset); break;
    case ABI_NONE: one_text(out, "none"); break;
    }
}

static void pieces(OneText *out, const AbiPiece *items, const AbiSpot *spots, uint32_t n) {
    static const char *const classes[] = {"word", "pair", "float", "vector"};
    for (uint32_t i = 0; i < n; ++i) {
        const AbiPiece *part = &items[i];
        one_text(out, "  piece[%u] %s offset=%u size=%u width=%u", i, LABEL(classes, part->cls),
                 part->offset, (unsigned)part->size, (unsigned)part->width);
        if (part->bits) one_text(out, " bits=%u", (unsigned)part->bits);
        if (part->sign_extend) one_text(out, " sext");
        if (part->zero_extend) one_text(out, " zext");
        one_text(out, " at ");
        spot(out, spots ? &spots[i] : NULL, part);
        one_text(out, "\n");
    }
}

static void results(OneText *out, const char *label, const AbiResults *r) {
    one_text(out, "%s %s size=%u align=%u slots=%u pieces=%u\n", label,
             r->indirect ? "indirect" : "direct", r->size, r->align, r->count, r->piece_count);
    for (uint32_t i = 0; i < r->count; ++i) {
        const AbiResult *s = &r->slots[i];
        one_text(out, "  slot[%u] offset=%u size=%u align=%u first=%u count=%u\n",
                 s->index, s->offset, s->size, s->align, s->first, s->count);
    }
    pieces(out, r->pieces, r->spots, r->piece_count);
}

static void argument(Printer *p, const AbiArg *a, uint32_t i, uint32_t indirect) {
    OneText *out = p->out;
    one_text(out, "arg[%u] ", i);
    if (a->ir_index == UINT32_MAX) one_text(out, "hidden ");
    else one_text(out, "ir[%u] ", a->ir_index);
    one_text(out, "%s", kind(a->kind));
    if (a->index != UINT32_MAX) {
        const char *label = a->ir_index == UINT32_MAX ? "key" :
                            a->ir_index < indirect ? "result" : "param";
        if (a->kind == ABI_ARG_ERROR_ADDRESS) label = "error";
        one_text(out, " %s[%u]", label, a->index);
    }
    if (a->temporary) one_text(out, " temporary");
    if (a->type) { one_text(out, " "); type(p, a->type); }
    if (a->conf) { one_text(out, ": "); decl(out, a->conf->proto); }
    one_text(out, " pieces=%u\n", a->count);
    pieces(out, a->pieces, a->spots, a->count);
}

static void generic(Printer *p, const AbiGeneric *g, uint32_t i) {
    static const char *const steps[] = {
        "type-arg", "conf-arg", "associated-type", "associated-conformance", "base-conformance", "superclass",
        "condition", "context"
    };
    OneText *out = p->out;
    one_text(out, "key[%u] %s %s[%u] ", i, kind(g->kind), g->proto ? "requirement" : "param", g->index);
    type(p, g->type);
    if (g->proto) { one_text(out, ": "); decl(out, g->proto); }
    one_text(out, " <- arg[%u]%s", g->arg, g->of_instance ? ".metadata" : "");
    for (uint32_t j = 0; j < g->step_count; ++j) {
        const AbiStep *s = &g->steps[j];
        if (s->kind == ABI_STEP_CONTEXT) {
            one_text(out, " -> context[%u]", s->index);
            continue;
        }
        one_text(out, " -> %s(", LABEL(steps, s->kind));
        decl(out, s->owner);
        one_text(out, ", %u", s->index);
        if (s->subject != UINT32_MAX) one_text(out, ", key[%u]", s->subject);
        one_text(out, ")");
    }
    one_text(out, "\n");
}

void abi_print(OneText *out, const AbiCall *c) {
    if (!out) return;
    if (!c || !c->sig) { one_text(out, "abi unavailable\n"); return; }
    Printer p = {.out = out};
    one_text(out, "abi ");
    signature(&p, c->sig);
    one_text(out, "\n");
    if (c->applied && c->applied != c->sig) {
        one_text(out, "applied ");
        signature(&p, c->applied);
        one_text(out, "\n");
    }
    one_text(out, "stack=%u convention=%s tail=%s discriminator=%u\n", c->stack_size,
             c->is_c ? "c" : "swift", c->swift_tail ? "swift" : "none", (unsigned)c->discriminator);
    uint32_t indirect = 0;
    for (uint32_t i = 0; i < c->sig->result_count; ++i)
        if (ir_conv_is_addr(c->sig->results[i].conv)) ++indirect;
    for (uint32_t i = 0; i < c->arg_count; ++i) argument(&p, &c->args[i], i, indirect);
    for (uint32_t i = 0; i < c->generic_count; ++i) generic(&p, &c->generics[i], i);
    results(out, "results", &c->results);
    if (c->may_throw) {
        static const char *const status[] = {"none", "error-object", "nonzero"};
        one_text(out, "status=%s at ", LABEL(status, c->status));
        spot(out, &c->status_spot, NULL);
        one_text(out, "\n");
        results(out, "error", &c->error);
    }
    if (c->resume) {
        static const char *const sources[] = {"fixed", "async-descriptor", "coroutine-allocator"};
        const AbiResume *r = c->resume;
        one_text(out, "resume context=");
        spot(out, &r->context, NULL);
        one_text(out, " continuation=");
        spot(out, &r->continuation, NULL);
        one_text(out, " source=%s size=%u align=%u\n", LABEL(sources, r->size_source), r->size, r->align);
        if (!c->is_async || r->yields.count) results(out, "yields", &r->yields);
    }
    for (uint32_t i = 0; i < p.types.count; ++i) {
        one_text(out, "type t%u = ", i);
        definition(&p, p.types.items[i]);
        one_text(out, "\n");
    }
}
