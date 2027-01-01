/*
 * rq.c: the request queue (rq.h). A hash table from keys to items, and two lists that are worked off front to back: what
 * makes IR and what writes records. Each item is run once.
 */
#include "em.h"

typedef ONE_VEC(RqItem *) RqItems;

typedef struct RqAlias {
    RqKind kind;
    const char *mangled;
    const Ty *type;
    const Dcl *proto;
    const char *symbol;
} RqAlias;

struct Rq {
    RqItems all;                       /* in the order of asking */
    RqItems ir, write;                 /* the same, by the stage that runs them */
    uint32_t ir_next, write_next;      /* the first that has not run */
    RqItem **slots;                    /* open addressing; the size is a power of two */
    uint32_t slot_count;
    RqAlias **aliases;                 /* dedup table for metadata/opaque witness accessors */
    uint32_t alias_count, alias_cap;
    uint32_t meta_serial, ow_serial;
};

Rq *rq_new(OneCx *cx) { return ONE_NEW(cx->arena, Rq); }
uint32_t rq_count(const Rq *q) { return q->all.count; }
const RqItem *rq_item(const Rq *q, uint32_t i) { return i < q->all.count ? q->all.items[i] : NULL; }

/* ---- Keys ---- */

static uint64_t mix(uint64_t h, uint64_t v) {
    h = (h ^ v) * 0x9e3779b97f4a7c15u;
    return h ^ (h >> 32);
}
static uint64_t mix_ptr(uint64_t h, const void *p) { return mix(h, (uint64_t)(uintptr_t)p); }

static uint64_t key_hash(const RqKey *k) {
    uint64_t h = mix(1, (uint64_t)k->kind);
    h = mix_ptr(mix_ptr(mix_ptr(h, k->decl), k->decl2), k->type);
    h = mix_ptr(mix_ptr(mix_ptr(h, k->from), k->to), k->sig);
    h = mix_ptr(mix_ptr(mix_ptr(h, k->subs), k->conf), k->stated);
    h = mix_ptr(mix(mix(mix(h, k->number), k->part), k->allocating), k->constant);
    if (k->keypath) h = mix(h, ir_keypath_hash(k->keypath));
    if (k->text) h = mix(h, sv_hash(sv_from_cstr(k->text)));
    if (k->context) {
        const AbiContext *c = &k->context->plan;
        h = mix_ptr(mix_ptr(mix_ptr(mix_ptr(h, c->callee), c->closure), c->subs), c->in);
        h = mix(h, c->capture_count);
    }
    return h;
}

static bool same_text(const char *a, const char *b) { return a == b || (a && b && !strcmp(a, b)); }

static bool same_context(const AbiBox *a, const AbiBox *b) {
    if (a == b) return true;
    if (!a || !b) return false;
    const AbiContext *x = &a->plan, *y = &b->plan;
    return x->callee == y->callee && x->closure == y->closure && x->subs == y->subs && x->in == y->in &&
           x->capture_count == y->capture_count && x->dynamic_callee == y->dynamic_callee &&
           x->on_stack == y->on_stack && x->isolated_any == y->isolated_any;
}

static bool same_path(const IrKeyPath *a, const IrKeyPath *b) {
    return a == b || (a && b && ir_keypath_same(a, b));
}

static bool key_same(const RqKey *a, const RqKey *b) {
    return a->kind == b->kind && a->decl == b->decl && a->decl2 == b->decl2 && a->type == b->type &&
           a->from == b->from && a->to == b->to && a->sig == b->sig && a->subs == b->subs && a->conf == b->conf &&
           a->stated == b->stated && a->number == b->number && a->part == b->part && a->allocating == b->allocating &&
           a->constant == b->constant &&
           same_text(a->text, b->text) && same_context(a->context, b->context) && same_path(a->keypath, b->keypath);
}

/* The slot of the item with that key, or the free one where it belongs. Needs a free slot. */
static uint32_t find_slot(const Rq *q, const RqKey *key) {
    uint32_t mask = q->slot_count - 1u;
    uint32_t i = (uint32_t)key_hash(key) & mask;
    while (q->slots[i] && !key_same(&q->slots[i]->key, key)) i = (i + 1u) & mask;
    return i;
}

/* Keeps at least half of the slots free. */
static void make_room(OneCx *cx, Rq *q) {
    if (q->slots && q->all.count < q->slot_count / 2u) return;
    q->slot_count = q->slot_count ? q->slot_count * 2u : 64u;
    q->slots = ONE_NEW_N(cx->arena, RqItem *, q->slot_count);
    for (uint32_t i = 0; i < q->all.count; i++) q->slots[find_slot(q, &q->all.items[i]->key)] = q->all.items[i];
}

static uint64_t alias_hash(RqKind kind, const char *mangled, const Ty *type, const Dcl *proto) {
    uint64_t h = mix(17, (uint64_t)kind);
    if (mangled) h = mix(h, sv_hash(sv_from_cstr(mangled)));
    h = mix_ptr(mix_ptr(h, type), proto);
    return h;
}

static bool alias_same(const RqAlias *a, RqKind kind, const char *mangled, const Ty *type, const Dcl *proto) {
    if (a->kind != kind) return false;
    if (mangled) return a->mangled && !strcmp(a->mangled, mangled);
    return !a->mangled && a->type == type && a->proto == proto;
}

static const char *alias_find(const Rq *q, RqKind kind, const char *mangled, const Ty *type, const Dcl *proto) {
    if (!q->alias_cap) return NULL;
    uint32_t mask = q->alias_cap - 1u;
    uint32_t i = (uint32_t)alias_hash(kind, mangled, type, proto) & mask;
    while (q->aliases[i]) {
        if (alias_same(q->aliases[i], kind, mangled, type, proto)) return q->aliases[i]->symbol;
        i = (i + 1u) & mask;
    }
    return NULL;
}

static void alias_put(OneCx *cx, Rq *q, RqKind kind, const char *mangled, const Ty *type, const Dcl *proto, const char *symbol) {
    if (!q->alias_cap || q->alias_count >= q->alias_cap / 2u) {
        uint32_t old_cap = q->alias_cap;
        RqAlias **old = q->aliases;
        q->alias_cap = old_cap ? old_cap * 2u : 64u;
        q->aliases = ONE_NEW_N(cx->arena, RqAlias *, q->alias_cap);
        uint32_t mask = q->alias_cap - 1u;
        for (uint32_t k = 0; k < old_cap; k++) {
            RqAlias *a = old[k];
            if (!a) continue;
            uint32_t i = (uint32_t)alias_hash(a->kind, a->mangled, a->type, a->proto) & mask;
            while (q->aliases[i]) i = (i + 1u) & mask;
            q->aliases[i] = a;
        }
    }
    RqAlias *a = ONE_NEW(cx->arena, RqAlias);
    *a = (RqAlias){.kind = kind, .mangled = mangled, .type = type, .proto = proto, .symbol = symbol};
    uint32_t mask = q->alias_cap - 1u;
    uint32_t i = (uint32_t)alias_hash(kind, mangled, type, proto) & mask;
    while (q->aliases[i]) i = (i + 1u) & mask;
    q->aliases[i] = a;
    q->alias_count++;
}

/* ---- Names: what others refer to, and whether this object has to contain it ---- */

/* The function that a key is about; entry TL_ENTRY_SELF with decl NULL: the kind is no function with an entry. */
static TlFuncRef func_of(const RqKey *k) {
    TlFuncRef f = {.decl = k->decl};
    switch (k->kind) {
        case RQ_LIBRARY_BODY: f.entry = (TlEntry)k->number; f.index = k->part; f.constant = k->constant; break;
        case RQ_VTABLE_THUNK: f.entry = TL_ENTRY_VTABLE_THUNK; f.base = k->decl2; break;
        case RQ_WITNESS_THUNK: f.entry = TL_ENTRY_WITNESS; f.conf = k->stated; break;
        case RQ_CURRY_THUNK: f.entry = TL_ENTRY_CURRY; break;
        case RQ_OBJC_THUNK: f.entry = TL_ENTRY_OBJC; f.index = k->number; f.foreign = true; break;
        case RQ_DEFAULT_ARG: f.entry = TL_ENTRY_DEFAULT_ARG; f.index = k->number; break;
        case RQ_ASYNC_DISPATCH: case RQ_DISPATCH_THUNK: f.entry = TL_ENTRY_DISPATCH; break;
        default: f.decl = NULL; break;
    }
    return f;
}

static const char *private_name(OneCx *cx, const char *what) {
    return one_printf(cx->arena, "%s.%u", what, cx->requests->all.count);
}

static const char *name_of(OneCx *cx, const RqKey *k) {
    switch (k->kind) {
        case RQ_LIBRARY_BODY: case RQ_CURRY_THUNK: case RQ_OBJC_THUNK: case RQ_DEFAULT_ARG:
            return sym_func(cx, func_of(k));
        case RQ_REABSTRACTION: case RQ_BLOCK_INVOKE: case RQ_BLOCK_TO_FUNC:
            return sym_reabstraction(cx, k->from, k->to, k->sig, k->type);
        case RQ_VTABLE_THUNK: return sym_vtable_thunk(cx, k->decl, k->decl2);
        case RQ_WITNESS_THUNK:
            return k->stated ? sym_witness(cx, k->stated, k->decl) : sym_func(cx, (TlFuncRef){.decl = k->decl});
        case RQ_KEYPATH_ACCESSOR: return sym_keypath_accessor(cx, k->keypath, k->part, k->number);
        case RQ_BACK_DEPLOY: return sym_back_deploy(cx, k->decl);
        case RQ_INLINE_C: return sym_foreign(cx, k->decl);
        case RQ_ASYNC_DISPATCH: case RQ_DISPATCH_THUNK: return sym_dispatch_thunk(cx, k->decl, k->allocating);
        case RQ_PARTIAL_APPLY: return sym_partial_apply(cx, k->text, cx->requests->all.count);
        case RQ_METADATA: {
            return sym_has_pattern(cx, k->decl) ? sym_metadata_pattern(cx, k->decl) : sym_metadata(cx, k->decl);
        }
        case RQ_METADATA_ACCESS: return sym_metadata_access(cx, k->type);
        case RQ_WITNESS_TABLE: {
            /* The runtime lays out a table for a protocol of a library that may grow. Then there is only the record. */
            const char *table = sym_witness_table(cx, k->stated);
            return table ? table : sym_conformance(cx, k->stated);
        }
        case RQ_WITNESS_TABLE_ACCESS:
            if (k->conf && k->conf->kind == CONF_ABSTRACT) return one_printf(cx->arena, "l_ow_%u", cx->requests->ow_serial++);
            return sym_witness_table_access(cx, k->conf);
        case RQ_PROTOCOL: return sym_protocol(cx, k->decl);
        case RQ_OPAQUE_DESCRIPTOR: return sym_opaque_descriptor(cx, k->decl, k->number);
        case RQ_BOX: return private_name(cx, k->context ? "context" : "box");
        case RQ_BLOCK_DESCRIPTOR: return private_name(cx, "block_descriptor");
        case RQ_KEYPATH_PATTERN: return private_name(cx, "keypath");
        case RQ_OBJC_CLASS_REF: return private_name(cx, "objc_class_ref");
        case RQ_OBJC_SELECTOR: return private_name(cx, "objc_selector");
        case RQ_OBJC_PROTOCOL: return private_name(cx, "objc_protocol");
        case RQ_KIND_COUNT: break;
    }
    return NULL;
}

static bool link_of(OneCx *cx, const RqKey *k, SymLink *out) {
    switch (k->kind) {
        case RQ_WITNESS_THUNK:
            if (k->stated) return sym_link(cx, func_of(k), out);
            *out = (SymLink){.linkage = IR_PRIVATE, .defined_here = true};
            return true;
        case RQ_LIBRARY_BODY: case RQ_VTABLE_THUNK: case RQ_CURRY_THUNK: case RQ_OBJC_THUNK:
        case RQ_DEFAULT_ARG: case RQ_ASYNC_DISPATCH: case RQ_DISPATCH_THUNK:
            return sym_link(cx, func_of(k), out);
        case RQ_METADATA: case RQ_PROTOCOL: case RQ_OPAQUE_DESCRIPTOR:
            return sym_link_data(cx, k->decl, NULL, out);
        case RQ_WITNESS_TABLE:
            return sym_link_data(cx, k->stated->type, k->stated, out);
        case RQ_REABSTRACTION: case RQ_BLOCK_INVOKE: case RQ_BLOCK_TO_FUNC: case RQ_KEYPATH_ACCESSOR:
        case RQ_BACK_DEPLOY: case RQ_INLINE_C:
            *out = (SymLink){.linkage = IR_SHARED, .defined_here = true};
            return true;
        case RQ_METADATA_ACCESS:
            *out = (SymLink){.linkage = IR_PRIVATE, .defined_here = true};
            return true;
        case RQ_WITNESS_TABLE_ACCESS:
            *out = (SymLink){.linkage = (k->conf && k->conf->kind == CONF_ABSTRACT) ? IR_PRIVATE : IR_SHARED,
                             .defined_here = true};
            return true;
        default:
            *out = (SymLink){.linkage = IR_PRIVATE, .defined_here = true};
            return true;
    }
}

/* ---- Asking ---- */

/* For a refusal. */
static const char *describe(OneCx *cx, const RqKey *k) {
    static const char *const kWhat[RQ_KIND_COUNT] = {
        [RQ_LIBRARY_BODY] = "a library function", [RQ_REABSTRACTION] = "a function between two signatures",
        [RQ_VTABLE_THUNK] = "an override in the table of its class", [RQ_WITNESS_THUNK] = "a function in a witness table",
        [RQ_CURRY_THUNK] = "a method as a value", [RQ_OBJC_THUNK] = "a function for Objective-C",
        [RQ_BLOCK_INVOKE] = "the function of a block", [RQ_BLOCK_TO_FUNC] = "a function that calls a block",
        [RQ_KEYPATH_ACCESSOR] = "a function of a key path", [RQ_BACK_DEPLOY] = "a function that picks a body",
        [RQ_DEFAULT_ARG] = "a default argument", [RQ_INLINE_C] = "a function of a header",
        [RQ_ASYNC_DISPATCH] = "an async dispatch entry",
        [RQ_DISPATCH_THUNK] = "a jump through a method descriptor", [RQ_PARTIAL_APPLY] = "the forwarder of a closure",
        [RQ_BOX] = "a box", [RQ_BLOCK_DESCRIPTOR] = "a block descriptor", [RQ_METADATA] = "the metadata of a type",
        [RQ_METADATA_ACCESS] = "the metadata accessor of a type", [RQ_WITNESS_TABLE] = "a witness table",
        [RQ_WITNESS_TABLE_ACCESS] = "the accessor of a witness table", [RQ_PROTOCOL] = "the descriptor of a protocol",
        [RQ_OPAQUE_DESCRIPTOR] = "the descriptor of an opaque type", [RQ_KEYPATH_PATTERN] = "a key path",
        [RQ_OBJC_CLASS_REF] = "a class of Objective-C", [RQ_OBJC_SELECTOR] = "a selector",
        [RQ_OBJC_PROTOCOL] = "a protocol of Objective-C",
    };
    const Dcl *about = k->decl ? k->decl : k->stated ? k->stated->type : NULL;
    const Ty *type = k->type ? k->type : k->conf ? k->conf->type : NULL;
    const Dcl *proto = k->stated ? k->stated->proto : k->conf ? k->conf->proto : NULL;
    return one_printf(cx->arena, "%s%s%s%s%s", kWhat[k->kind], about || type ? ": " : "",
                      about ? dcl_full_name(cx, about) : type ? ty_str(cx, type) : "", proto ? ", for " : "",
                      proto ? dcl_full_name(cx, proto) : "");
}

static bool makes_ir(RqKind kind) { return kind < RQ_DISPATCH_THUNK; }

const char *rq_need(OneCx *cx, const RqKey *key, SrcLoc loc) {
    Rq *q = cx->requests;
    if (!q || (uint32_t)key->kind >= RQ_KIND_COUNT) {
        one_refuse(cx, ONE_DATA, ONE_WHY_BUG, ONE_CAP_BASE, loc, "a request outside the work on a file, or of no kind");
        return NULL;
    }
    make_room(cx, q);
    uint32_t slot = find_slot(q, key);
    if (q->slots[slot]) return q->slots[slot]->symbol;

    uint32_t mark = one_mark(cx);
    SymLink link = {0};
    const char *alias_mangled = NULL;
    const Ty *alias_type = NULL;
    const Dcl *alias_proto = NULL;
    bool track_alias = false;
    const char *symbol = NULL;
    if (key->kind == RQ_METADATA_ACCESS) {
        alias_mangled = sym_metadata_access(cx, key->type);
        if (alias_mangled) {
            const char *existing = alias_find(q, RQ_METADATA_ACCESS, alias_mangled, NULL, NULL);
            if (existing) return existing;
            symbol = one_printf(cx->arena, "l_ma_%u", q->meta_serial++);
            track_alias = true;
        }
    } else if (key->kind == RQ_WITNESS_TABLE_ACCESS && key->conf && key->conf->kind == CONF_ABSTRACT) {
        alias_type = key->conf->type;
        alias_proto = key->conf->proto;
        const char *existing = alias_find(q, RQ_WITNESS_TABLE_ACCESS, NULL, alias_type, alias_proto);
        if (existing) return existing;
        symbol = name_of(cx, key);
        track_alias = true;
    } else if (key->kind == RQ_WITNESS_TABLE_ACCESS && key->conf && key->conf->kind == CONF_CONCRETE) {
        alias_mangled = sym_witness_table_access(cx, key->conf);
        if (alias_mangled) {
            const char *existing = alias_find(q, RQ_WITNESS_TABLE_ACCESS, alias_mangled, NULL, NULL);
            if (existing) return existing;
            symbol = alias_mangled;
            track_alias = true;
        }
    } else {
        symbol = name_of(cx, key);
    }
    if (!symbol || !link_of(cx, key, &link)) {
        if (one_clean_since(cx, mark))
            one_refuse(cx, ONE_DATA, ONE_WHY_UNKNOWN, rq_makers[key->kind].cap, loc,
                       "the symbol of something this file needs is not known: %s", describe(cx, key));
        return NULL;
    }
    if (!link.defined_here) return symbol;

    RqItem *item = ONE_NEW(cx->arena, RqItem);
    *item = (RqItem){.key = *key, .symbol = symbol, .link = link, .loc = loc, .file = cx->file};
    if (key->text) item->key.text = arena_copy_cstr(cx->arena, key->text);
    q->slots[slot] = item;
    if (track_alias) alias_put(cx, q, key->kind, alias_mangled, alias_type, alias_proto, symbol);
    *ONE_PUSH(cx->arena, &q->all) = item;
    if (makes_ir(key->kind)) *ONE_PUSH(cx->arena, &q->ir) = item;
    else *ONE_PUSH(cx->arena, &q->write) = item;
    return symbol;
}

#define NEED(...) rq_need(cx, &(RqKey){__VA_ARGS__}, loc)

const char *rq_library_body(OneCx *cx, TlFuncRef f, SrcLoc loc) {
    return NEED(.kind = RQ_LIBRARY_BODY, .decl = f.decl, .number = (uint32_t)f.entry, .part = f.index, .constant = f.constant);
}
const char *rq_reabstraction(OneCx *cx, const IrSig *from, const IrSig *to, const GenSig *sig, const Ty *actor, SrcLoc loc) {
    return NEED(.kind = RQ_REABSTRACTION, .from = from, .to = to, .sig = sig, .type = actor);
}
const char *rq_vtable_thunk(OneCx *cx, const Dcl *func, const Dcl *base, SrcLoc loc) {
    return NEED(.kind = RQ_VTABLE_THUNK, .decl = func, .decl2 = base);
}
const char *rq_witness_thunk(OneCx *cx, const DclConf *conf, const Dcl *requirement, SrcLoc loc) {
    return NEED(.kind = RQ_WITNESS_THUNK, .decl = requirement, .stated = conf);
}
const char *rq_curry_thunk(OneCx *cx, const Dcl *func, SrcLoc loc) {
    return NEED(.kind = RQ_CURRY_THUNK, .decl = func);
}
const char *rq_objc_thunk(OneCx *cx, TlFuncRef f, SrcLoc loc) {
    return NEED(.kind = RQ_OBJC_THUNK, .decl = f.decl, .number = f.index);
}
const char *rq_block_invoke(OneCx *cx, const IrSig *closure, const IrSig *block, const GenSig *sig, SrcLoc loc) {
    return NEED(.kind = RQ_BLOCK_INVOKE, .from = closure, .to = block, .sig = sig);
}
const char *rq_block_to_func(OneCx *cx, const IrSig *block, const IrSig *func, const GenSig *sig, SrcLoc loc) {
    return NEED(.kind = RQ_BLOCK_TO_FUNC, .from = block, .to = func, .sig = sig);
}
const char *rq_keypath_accessor(OneCx *cx, const IrKeyPath *path, uint32_t part, RqKeyPathFunc which, SrcLoc loc) {
    return NEED(.kind = RQ_KEYPATH_ACCESSOR, .keypath = path, .part = part, .number = (uint32_t)which);
}
const char *rq_back_deploy(OneCx *cx, const Dcl *func, SrcLoc loc) {
    return NEED(.kind = RQ_BACK_DEPLOY, .decl = func);
}
const char *rq_default_arg(OneCx *cx, const Dcl *func, uint32_t param, SrcLoc loc) {
    return NEED(.kind = RQ_DEFAULT_ARG, .decl = func, .number = param);
}
const char *rq_inline_c(OneCx *cx, const Dcl *func, SrcLoc loc) {
    return NEED(.kind = RQ_INLINE_C, .decl = func);
}
const char *rq_dispatch_thunk(OneCx *cx, const Dcl *func, bool allocating, SrcLoc loc) {
    return NEED(.kind = func->flags & DCL_F_ASYNC ? RQ_ASYNC_DISPATCH : RQ_DISPATCH_THUNK,
                .decl = func, .allocating = allocating);
}
const char *rq_partial_apply(OneCx *cx, const char *callee, const AbiBox *context, SrcLoc loc) {
    return NEED(.kind = RQ_PARTIAL_APPLY, .text = callee, .context = context);
}
const char *rq_box(OneCx *cx, const Ty *lowered, const GenSig *sig, SrcLoc loc) {
    return NEED(.kind = RQ_BOX, .type = lowered, .sig = sig);
}
const char *rq_context(OneCx *cx, const AbiBox *context, SrcLoc loc) {
    return NEED(.kind = RQ_BOX, .context = context);
}
const char *rq_block_descriptor(OneCx *cx, const Ty *block_storage, const IrSig *block, const GenSig *sig, SrcLoc loc) {
    return NEED(.kind = RQ_BLOCK_DESCRIPTOR, .type = block_storage, .from = block, .sig = sig);
}
const char *rq_metadata(OneCx *cx, const Dcl *type, SrcLoc loc) {
    return NEED(.kind = RQ_METADATA, .decl = type);
}
const char *rq_metadata_access(OneCx *cx, const Ty *type, SrcLoc loc) {
    return NEED(.kind = RQ_METADATA_ACCESS, .type = type);
}
const char *rq_witness_table(OneCx *cx, const DclConf *conf, SrcLoc loc) {
    return NEED(.kind = RQ_WITNESS_TABLE, .stated = conf);
}
const char *rq_witness_table_access(OneCx *cx, const Conf *conf, SrcLoc loc) {
    return NEED(.kind = RQ_WITNESS_TABLE_ACCESS, .conf = conf);
}
const char *rq_protocol(OneCx *cx, const Dcl *proto, SrcLoc loc) {
    return NEED(.kind = RQ_PROTOCOL, .decl = proto);
}
const char *rq_opaque_descriptor(OneCx *cx, const Dcl *func, uint32_t index, SrcLoc loc) {
    return NEED(.kind = RQ_OPAQUE_DESCRIPTOR, .decl = func, .number = index);
}
const char *rq_keypath_pattern(OneCx *cx, const IrKeyPath *path, SrcLoc loc) {
    return NEED(.kind = RQ_KEYPATH_PATTERN, .keypath = path);
}
const char *rq_objc_class_ref(OneCx *cx, const Dcl *cls, SrcLoc loc) {
    return NEED(.kind = RQ_OBJC_CLASS_REF, .decl = cls);
}
const char *rq_objc_selector(OneCx *cx, StrView selector, SrcLoc loc) {
    return NEED(.kind = RQ_OBJC_SELECTOR, .text = one_printf(cx->arena, "%.*s", (int)selector.len, selector.ptr));
}
const char *rq_objc_protocol(OneCx *cx, const Dcl *proto, SrcLoc loc) {
    return NEED(.kind = RQ_OBJC_PROTOCOL, .decl = proto);
}

/* ---- Running ---- */

/* `m` for the kinds that make IR, `em` for the others. */
static bool run(OneCx *cx, RqItem *item, IrModule *m, EmModule *em) {
    const RqMaker *maker = &rq_makers[item->key.kind];
    OneStage stage = m ? ONE_LOWER : ONE_DATA;
    const uint32_t saved_file = cx->file;
    one_select_file(cx, item->file);
    const char *symbol = cx->symbol;
    uint32_t mark = one_mark(cx);
    cx->symbol = item->symbol;
    item->state = RQ_RUNNING;
    bool ok = one_use(cx, stage, maker->cap, item->loc) && (m ? maker->make_ir(m, item) : maker->write(em, item));
    if (!ok && one_clean_since(cx, mark))
        one_refuse(cx, stage, ONE_WHY_BUG, maker->cap, item->loc, "the maker of a request failed without a reason");
    ok = ok && one_clean_since(cx, mark);
    item->state = ok ? RQ_DONE : RQ_FAILED;
    cx->symbol = symbol;
    one_select_file(cx, saved_file);
    return ok;
}

bool rq_run_ir(IrModule *m) {
    Rq *q = m->cx->requests;
    bool ok = true;
    IrModule *known_module = m->template_owner;
    if (!known_module && m->cx->options && m->cx->options->split_objects && !m->cx->whole_object)
        known_module = m;
    while (q->ir_next < q->ir.count) {
        /* Speculative lowering must stay bounded and cannot publish data requests. */
        if (m->template_owner && (q->ir.count > 48u || q->write.count)) return false;
        RqItem *item = q->ir.items[q->ir_next++];
        const IrFunc *known = known_module && item->symbol ? ir_find_func(known_module, item->symbol) : NULL;
        if (known && !known->is_declaration && !known->refused) item->state = RQ_DONE;
        else ok &= run(m->cx, item, m, NULL);
        if (m->template_owner && !ok) return false;
    }
    return ok && (!m->template_owner || !q->write.count);
}

bool rq_run_write(EmModule *em, bool *more) {
    Rq *q = em->cx->requests;
    bool ok = true;
    while (q->write_next < q->write.count) ok &= run(em->cx, q->write.items[q->write_next++], NULL, em);
    *more = q->ir_next < q->ir.count;
    return ok;
}
