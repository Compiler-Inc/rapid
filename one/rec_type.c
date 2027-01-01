/*
 * rec_type.c: everything about a nominal type of this file that the runtime and other files look for: its descriptor,
 * fields, value functions, metadata and accessor. The rt_* files write the bytes; this file gives them the declaration.
 */
#include "em_internal.h"

#include "rt_source.h"
#include "rec_objc.h"
#include "rec_value.h"
#include "sym_rt.h"

/* The rt_* files write into the same builder and say which functions they wrote. */
static void note_code(void *cx, const char *symbol, size_t start) {
    EmModule *em = cx;
    const int text = em->cg->secs.text;
    em_range(em, (EmRange){.kind = EM_RANGE_CODE, .section = text, .start = (uint32_t)start,
                           .end = (uint32_t)me_section(em->me, text)->len, .symbol = symbol});
}

/* A record mentions a C type: the object gets the records of that, too. */
bool em_need_foreign(void *of, const RtDecl *type) {
    EmModule *em = of;
    const Dcl *d = sym_rt_source(em->cx, type);
    return d && rq_metadata(em->cx, d, one_no_loc());
}

/* A record requires a protocol of Objective-C: the object gets a reference to it, as for code that names it. */
const char *em_objc_protocol(void *of, const RtDecl *proto) {
    EmModule *em = of;
    const Dcl *d = sym_rt_source(em->cx, proto);
    const char *slot = d ? rq_objc_protocol(em->cx, d, one_no_loc()) : NULL;
    return slot ? one_printf(em->cx->arena, "_%s", slot) : NULL;
}

static bool refuse(EmModule *em, const RqItem *item, OneCap cap, const char *why) {
    return one_refuse(em->cx, ONE_DATA, cap == ONE_CAP_BASE ? ONE_WHY_UNKNOWN : ONE_WHY_TODO, cap, item->loc, "%s",
                      why ? why : "no reason");
}

/* Objective-C has a name of its own for the metadata. A class that the runtime has to link, or make, has none. */
static bool name_for_objc(EmModule *em, const RqItem *item) {
    const char *metadata = sym_metadata(em->cx, item->key.decl), *name = sym_objc_class(em->cx, item->key.decl);
    if (!metadata || !name) return refuse(em, item, ONE_CAP_BASE, "the name of a class for Objective-C is not known");
    char buf[256];
    const size_t mlen = strlen(metadata);
    const char *mkey;
    if (mlen + 1u < sizeof(buf)) {
        buf[0] = '_';
        memcpy(buf + 1, metadata, mlen + 1u);
        mkey = buf;
    } else {
        mkey = one_printf(em->cx->scratch, "_%s", metadata);
    }
    const int at = me_find_sym(em->me, mkey);
    if (at < 0 || em->me->syms[at].sec_idx < 0) return refuse(em, item, ONE_CAP_BASE, "the metadata of a class is not there");
    const MeSym of = em->me->syms[at];
    const int alias = me_def(em->me, one_printf(em->cx->arena, "_%s", name), of.sec_idx, of.sec_off, of.is_ext, of.is_weak_def,
                             of.is_private_ext);
    if (alias >= 0) em->me->syms[alias].is_alt_entry = true;
    return alias >= 0;
}

/* A client of an evolving class cannot bake the size of its superclass or a method index
 * into its own metadata. Publish the bounds and look up methods against this descriptor. */
static bool class_entries(EmModule *em, const RqItem *item, const RtDecl *d) {
    OneCx *cx = em->cx;
    const Dcl *cls = item->key.decl;
    if (!cx->options->evolution || !dcl_has_resilient_metadata(cx, cls)) return true;
    const RtClassMembers *layout = rt_class_members(em->rt, d);
    const char *descriptor = rt_symbol(em->rt, d, RT_SYM_DESCRIPTOR);
    const char *lookup = rt_symbol(em->rt, d, RT_SYM_METHOD_LOOKUP);
    if (!layout || !descriptor || !lookup) return refuse(em, item, ONE_CAP_BASE, "the bounds of a class are not known");
    uint32_t start;
    /* With a resilient superclass the runtime fills in the bounds reserved by the class emitter. */
    if (layout->fixed) {
        const char *bounds = rt_symbol(em->rt, d, RT_SYM_CLASS_BASE_OFFSET);
        const int data = em->cg->secs.text_const;
        if (!bounds || !em_define_symbol(em, item->loc, bounds, item->link.linkage, data, 3, &start)) return false;
        me_emit_u64(em->me, data, layout->generic_args);
        me_emit_u32(em->me, data, 3);       /* words before the address point, as in the descriptor */
        me_emit_u32(em->me, data, layout->end / 8u);
        if (!em_range(em, (EmRange){.kind = EM_RANGE_DATA, .section = data, .start = start,
                                    .end = start + 16, .symbol = bounds})) return false;
    }
    const int text = em->cg->secs.text;
    if (!em_define_symbol(em, item->loc, lookup, item->link.linkage, text, 2, &start)) return false;
    me_emit_adr_sym(em->me, text, 2, descriptor);
    me_emit_b(em->me, text, "_swift_lookUpClassMethod");
    note_code(em, lookup, start);
    const DclSlot *slots;
    uint32_t count;
    if (!dcl_vtable(cx, cls, &slots, &count) || count != d->nmethods)
        return refuse(em, item, ONE_CAP_BASE, "the entries of a class are not known");
    for (uint32_t i = 0; i < count; i++) {
        const DclSlot *slot = &slots[i];
        if (!slot->new_slot || slot->removed || d->methods[i].dynamic || d->methods[i].access < RT_ACCESS_PACKAGE) continue;
        if (!rq_dispatch_thunk(cx, slot->func, slot->allocating, slot->func->loc)) return false;
    }
    return true;
}

/* The class data comes first: it asks for functions, and the metadata points to it. */
static bool write_class(EmModule *em, const RqItem *item, const RtDecl *d) {
    ObjcClass objc;
    if (!sym_rt_thunks(em->cx, em->rt, item->key.decl, item->loc))
        return refuse(em, item, ONE_CAP_BASE, em->rt->error ? em->rt->error : "how an override is called through the table of its class");
    if (!rec_objc_class(em, item->key.decl, &objc)) return false;
#define AS_SYMBOL(name) one_printf(em->cx->arena, "_%s", name)
    RtObjcParts parts = {.data = AS_SYMBOL(objc.data), .metaclass = objc.metaclass ? AS_SYMBOL(objc.metaclass) : NULL,
                               .superclass = objc.superclass ? AS_SYMBOL(objc.superclass) : NULL};
    const char *destroyer = objc.destroyer ? AS_SYMBOL(objc.destroyer) : NULL;
#undef AS_SYMBOL
    if (!rec_class_functions(em, item, d, destroyer, &parts.has_destroyer)) return false;
    if (!rt_emit_class(em->rt, d, &parts)) return refuse(em, item, ONE_CAP_BASE, em->rt->error);
    if (!class_entries(em, item, d)) return false;
    bool is_objc;
    if (!objc_has_objc_root(em->cx, item->key.decl, &is_objc))
        return refuse(em, item, ONE_CAP_BASE, "the superclass is not known");
    /* Where the runtime makes the class or links it, Objective-C has no symbol for it. */
    return !is_objc || !parts.superclass || name_for_objc(em, item);
}

/* A cast that only the runtime sees asks an imported type whether it stands for an object or an error of Objective-C. What
 * the header says nothing about is in no library, so the file that writes the metadata writes the tables as well. */
static bool ask_bridges(EmModule *em, const RqItem *item) {
    static const DclKnown bridges[] = {DCL_K_OBJC_BRIDGEABLE, DCL_K_BRIDGED_NSERROR};
    OneCx *cx = em->cx;
    for (size_t i = 0; i < sizeof bridges / sizeof bridges[0]; i++) {
        const Dcl *proto = dcl_known(cx, bridges[i]);
        const DclConf *conf = NULL;
        if (!proto) continue;                       /* its library is not imported, nobody can ask for it */
        if (!dcl_find_conformance(cx, item->key.decl, proto, &conf))
            return refuse(em, item, ONE_CAP_BASE, "whether an imported type stands for one of Objective-C is not known");
        if (!conf || conf->where != conf->type || conf->unavailable) continue;
        if (!rq_witness_table(cx, conf, item->loc)) return false;
    }
    return true;
}

/* Clients of a non-frozen enum load a case number before calling the value witnesses. The runtime numbers
 * payloads before empty cases, even if generic arguments determine how much space they need. */
static bool enum_numbers(EmModule *em, const RqItem *item, const RtDecl *d) {
    if (!em->cx->options->evolution || dcl_promises_layout(item->key.decl) || !d->ncases) return true;
    const RtEnumLayout *layout = rt_enum_layout(em->rt, d);
    if (!layout || !layout->order) return refuse(em, item, ONE_CAP_ENUMS, "the order of enum cases is not known");
    const int data = em->cg->secs.text_const;
    for (size_t i = 0; i < d->ncases; i++) {
        const char *name = rt_case_symbol(em->rt, d, &d->cases[i]);
        if (!name) return refuse(em, item, ONE_CAP_ENUMS, "the symbol of an enum case is not known");
        uint32_t start;
        if (!em_define_symbol(em, item->loc, name, item->link.linkage, data, 2, &start)) return false;
        me_emit_u32(em->me, data, layout->order[i]);
        if (!em_range(em, (EmRange){.kind = EM_RANGE_DATA, .section = data, .start = start,
                                    .end = start + 4, .symbol = name})) return false;
    }
    return true;
}

bool em_write_metadata(EmModule *em, RqItem *item) {
    RtEmit *rt = em->rt;
    if (!rt) return refuse(em, item, ONE_CAP_BASE, "records without the name of the module");
    if (rt->error) return refuse(em, item, ONE_CAP_BASE, rt->error);
    const RtDecl *d = sym_rt_decl(em->cx, item->key.decl);
    if (!d) {
        const char *why = dcl_why(em->cx, item->key.decl);
        return refuse(em, item, ONE_CAP_BASE, why && *why ? why : sym_rt_why(em->cx));
    }
    if (d->kind != RT_DECL_STRUCT && d->kind != RT_DECL_ENUM && d->kind != RT_DECL_CLASS)
        return refuse(em, item, ONE_CAP_BASE, "the records of something that is no type");
    rt->wrote = note_code;
    rt->wrote_cx = em;
    if (d->origin == RT_ORIGIN_C && !ask_bridges(em, item)) return false;
    if (d->origin == RT_ORIGIN_C)
        return rt_emit_foreign(rt, d) ? me_ok(em->me) || em_object_error(em->cx, em->me, item->loc)
                                      : refuse(em, item, ONE_CAP_BASE, rt->error);
    if (d->kind == RT_DECL_CLASS) return write_class(em, item, d) && (me_ok(em->me) || em_object_error(em->cx, em->me, item->loc));
    const GenSig *sig = NULL;
    const GenSig *previous = sym_rt_members_in(em->cx, dcl_sig(em->cx, item->key.decl, &sig) ? sig : NULL);
    const RtLayout *layout = rt_decl_layout(rt, d);
    bool done = false, ok = false;
    if (layout && !layout->fixed) {
        RecExtra extra;
        ok = rec_value_functions(em, item, d, &extra) &&
             (rt_emit_dependent(rt, d, extra.get, extra.store) || refuse(em, item, ONE_CAP_BASE, rt->error));
        done = true;
    } else if (layout && !rec_unique_functions(em, item, d, layout)) {
        ok = false;
        done = true;
    }
    if (!done) {
        ok = d->kind == RT_DECL_STRUCT ? rt_emit_struct(rt, d) : rt_emit_enum(rt, d);
        ok = ok ? me_ok(em->me) || em_object_error(em->cx, em->me, item->loc) : refuse(em, item, ONE_CAP_BASE, rt->error);
    }
    if (ok && d->kind == RT_DECL_ENUM) ok = enum_numbers(em, item, d);
    sym_rt_members_in(em->cx, previous);
    return ok;
}
