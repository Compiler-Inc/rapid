/*
 * rec_objc.c: what all Objective-C records share: texts, lists, references, and what a type shows to Objective-C.
 */
#include "rec_objc.h"

#include "em_internal.h"

/* ---- Sections and symbols ---- */

ObjcOut objc_out(EmModule *em) {
    MeBuilder *me = em->me;
    return (ObjcOut){
        .em = em, .cx = em->cx, .me = me,
        .names = me_sec(me, "__TEXT", "__objc_methname", 0, S_CSTRING_LITERALS),
        .types = me_sec(me, "__TEXT", "__objc_methtype", 0, S_CSTRING_LITERALS),
        .class_names = me_sec(me, "__TEXT", "__objc_classname", 0, S_CSTRING_LITERALS),
        .data = me_sec(me, "__DATA", "__objc_data", 3, S_REGULAR),
        .metaclasses = me_sec(me, "__DATA", "__data", 3, S_REGULAR),
        .constants = me_sec(me, "__DATA", "__objc_const", 3, S_REGULAR),
    };
}

/* A name that starts with \1 stands in the object as it is, without the underscore of C. */
static const char *object_symbol(ObjcOut *o, const char *symbol) {
    return symbol[0] == '\1' ? symbol + 1 : one_printf(o->cx->arena, "_%s", symbol);
}

static bool is_defined(ObjcOut *o, const char *object_name) {
    const int at = me_find_sym(o->me, object_name);
    return at >= 0 && o->me->syms[at].sec_idx >= 0;
}

/* Names of classes, protocols and categories are free, so two parts can come to the same symbol: a category that states the
 * name of the module, a class PROPERTIES_A beside the class A. Nobody else asks for a private part by its name. */
const char *objc_free_symbol(ObjcOut *o, const char *symbol) {
    const char *free_one = symbol;
    for (uint32_t n = 1; is_defined(o, object_symbol(o, free_one)); n++) free_one = one_printf(o->cx->arena, "%s.%u", symbol, n);
    return free_one;
}

uint32_t objc_start(ObjcOut *o, int section, const char *symbol, ObjcSeen seen) {
    MeSec *s = me_section(o->me, section);
    if (!s) return 0;
    /* What others can see, the linker joins by name over all objects: a number would make it join the wrong parts. */
    if (is_defined(o, object_symbol(o, symbol))) {
        rec_objc_refuse(o->cx, ONE_WHY_UNSUPPORTED, one_no_loc(),
                        "two Objective-C names of a file lead to the same symbol: %s", symbol);
    }
    const uint32_t before = (uint32_t)s->len;
    while (s->len % 8) me_emit_u8(o->me, section, 0);
    if (s->len != before) {
        em_range(o->em, (EmRange){.kind = EM_RANGE_PAD, .section = section, .start = before, .end = (uint32_t)s->len});
    }
    me_def_here(o->me, object_symbol(o, symbol), section, seen != OBJC_PRIVATE, seen == OBJC_WEAK,
                seen == OBJC_WEAK || seen == OBJC_HIDDEN);
    return (uint32_t)s->len;
}

bool objc_finish(ObjcOut *o) {
    if (me_ok(o->me)) return true;
    return rec_objc_refuse(o->cx, ONE_WHY_BUG, one_no_loc(), "an Objective-C record cannot be written: %s",
                           o->me->error ? o->me->error : "no reason");
}

bool objc_end(ObjcOut *o, int section, uint32_t start, const char *symbol) {
    MeSec *s = me_section(o->me, section);
    if (!s) return objc_finish(o);
    return em_range(o->em, (EmRange){.kind = EM_RANGE_DATA, .section = section, .start = start, .end = (uint32_t)s->len,
                                     .symbol = object_symbol(o, symbol)});
}

void objc_pointer(ObjcOut *o, int section, const char *symbol) {
    if (symbol) me_emit_ptr(o->me, section, object_symbol(o, symbol));
    else me_emit_u64(o->me, section, 0);
}

/* The text is part of the name, so equal texts share one symbol without a table of our own. */
const char *objc_text(ObjcOut *o, int section, const char *text) {
    const char kind = section == o->names ? 'n' : section == o->types ? 't' : 'c';
    const char *symbol = one_printf(o->cx->arena, "objc_text.%c.%s", kind, text);
    const char *in_object = object_symbol(o, symbol);
    if (is_defined(o, in_object)) return symbol;
    MeSec *s = me_section(o->me, section);
    const uint32_t start = s ? (uint32_t)s->len : 0;
    me_def_here(o->me, in_object, section, false, false, false);
    me_emit_cstr(o->me, section, text);
    objc_end(o, section, start, symbol);
    return symbol;
}

/* ---- Lists ---- */

const char *objc_write_methods(ObjcOut *o, const char *symbol, const ObjcMethods *list, ObjcSeen seen) {
    if (!list->count) return NULL;
    for (uint32_t i = 0; i < list->count; i++) {
        objc_text(o, o->names, list->items[i].selector);
        objc_text(o, o->types, list->items[i].types);
    }
    const int section = o->data;
    if (seen == OBJC_PRIVATE) symbol = objc_free_symbol(o, symbol);
    const uint32_t start = objc_start(o, section, symbol, seen);
    me_emit_u32(o->me, section, 24);
    me_emit_u32(o->me, section, list->count);
    for (uint32_t i = 0; i < list->count; i++) {
        objc_pointer(o, section, objc_text(o, o->names, list->items[i].selector));
        objc_pointer(o, section, objc_text(o, o->types, list->items[i].types));
        objc_pointer(o, section, list->items[i].imp);
    }
    objc_end(o, section, start, symbol);
    return symbol;
}

const char *objc_write_properties(ObjcOut *o, const char *symbol, const ObjcProperties *list, ObjcSeen seen) {
    if (!list->count) return NULL;
    const int section = o->constants;
    if (seen == OBJC_PRIVATE) symbol = objc_free_symbol(o, symbol);
    const uint32_t start = objc_start(o, section, symbol, seen);
    me_emit_u32(o->me, section, 16);
    me_emit_u32(o->me, section, list->count);
    for (uint32_t i = 0; i < list->count; i++) {
        objc_pointer(o, section, objc_text(o, o->names, list->items[i].name));
        objc_pointer(o, section, objc_text(o, o->names, list->items[i].attributes));
    }
    objc_end(o, section, start, symbol);
    return symbol;
}

bool objc_write_protocol_list(ObjcOut *o, const char *symbol, const ObjcProtocols *list, ObjcSeen seen, const char **out) {
    *out = NULL;
    if (!list->count) return true;
    ONE_VEC(const char *) records = {0};
    for (uint32_t i = 0; i < list->count; i++) {
        const char *record = objc_write_protocol(o, list->items[i], list->items[i]->loc);
        if (!record) return false;
        *ONE_PUSH(o->cx->arena, &records) = record;
    }
    const int section = o->constants;
    if (seen == OBJC_PRIVATE) symbol = objc_free_symbol(o, symbol);
    const uint32_t start = objc_start(o, section, symbol, seen);
    me_emit_u64(o->me, section, records.count);
    for (uint32_t i = 0; i < records.count; i++) objc_pointer(o, section, records.items[i]);
    *out = symbol;
    return objc_end(o, section, start, symbol);
}

/* ---- What a type shows ---- */

static struct ObjcSlot *slot_of(struct ObjcSlot *slots, uint32_t cap, const Dcl *key) {
    uint32_t at = key->id * 2654435761u >> 7 & (cap - 1);
    while (slots[at].key && slots[at].key != key) at = (at + 1) & (cap - 1);
    return &slots[at];
}

uint32_t *objc_map_at(OneCx *cx, ObjcMap *map, const Dcl *key) {
    if (2 * map->filled >= map->cap) {
        const uint32_t cap = map->cap ? 2 * map->cap : 16;
        struct ObjcSlot *slots = ONE_NEW_N(cx->arena, struct ObjcSlot, cap);
        for (uint32_t i = 0; i < map->cap; i++) if (map->slots[i].key) *slot_of(slots, cap, map->slots[i].key) = map->slots[i];
        map->slots = slots;
        map->cap = cap;
    }
    struct ObjcSlot *s = slot_of(map->slots, map->cap, key);
    if (!s->key) { s->key = key; map->filled++; }
    return &s->value;
}

bool objc_is_objc_protocol(OneCx *cx, const Dcl *proto) {
    return !(proto->flags & DCL_F_MARKER) && ((proto->flags & DCL_F_OBJC) || dcl_foreign(cx, proto));
}

bool objc_has_objc_root(OneCx *cx, const Dcl *cls, bool *yes) {
    for (;;) {
        const Ty *up;
        if (dcl_foreign(cx, cls) || dcl_is_known(cx, cls, DCL_K_NSOBJECT)) { *yes = true; return true; }
        if (!dcl_superclass(cx, cls, &up)) return false;
        if (!up) { *yes = false; return true; }
        if (!(cls = ty_decl(up))) return false;
    }
}

static bool add_function(OneCx *cx, const Dcl *f, bool in_protocol, const ObjcWanted *wanted, ObjcMembers *out) {
    ObjcMethod m = {.selector = objc_selector_in(cx, f, wanted)};
    if (!m.selector) return rec_objc_refuse(cx, ONE_WHY_UNKNOWN, f->loc, "the Objective-C name of a method is not known");
    if (!objc_method_types(cx, f, in_protocol, &m.types, in_protocol ? &m.extended : NULL)) return false;
    if (!in_protocol) {
        m.imp = rq_objc_thunk(cx, (TlFuncRef){.decl = f, .entry = TL_ENTRY_OBJC, .foreign = true}, f->loc);
        if (!m.imp) return false;
    }
    const uint32_t flags = f->flags | (f->kind == DCL_ACCESSOR ? f->parent->flags : 0);
    const uint32_t side = f->kind != DCL_INIT && (flags & DCL_F_STATIC);
    *ONE_PUSH(cx->arena, (flags & DCL_F_OPTIONAL) ? &out->optional[side] : &out->methods[side]) = m;
    return true;
}

static bool add_storage(OneCx *cx, const Dcl *var, bool in_protocol, const ObjcWanted *wanted, ObjcMembers *out) {
    DclStorage storage;
    if (!dcl_storage(cx, var, &storage)) {
        return rec_objc_refuse(cx, ONE_WHY_UNKNOWN, var->loc, "how a property is stored is not known");
    }
    if (var->kind == DCL_VAR) {
        const ObjcProperty p = {objc_property_name(cx, var, wanted), objc_property_attributes(cx, var)};
        if (!p.attributes) return false;
        if (!p.name) return rec_objc_refuse(cx, ONE_WHY_UNKNOWN, var->loc, "the Objective-C name of a property is not known");
        *ONE_PUSH(cx->arena, &out->properties[(var->flags & DCL_F_STATIC) != 0]) = p;
        if (objc_attribute(cx, var, "NSManaged")) return true;      /* the runtime adds its methods */
    }
    const Dcl *get = dcl_accessor(cx, var, DCL_GET), *set = storage.settable ? dcl_accessor(cx, var, DCL_SET) : NULL;
    if (!get || (storage.settable && !set)) {
        return rec_objc_refuse(cx, ONE_WHY_UNKNOWN, var->loc, "an accessor of a property is not known");
    }
    return add_function(cx, get, in_protocol, wanted, out) && (!set || add_function(cx, set, in_protocol, wanted, out));
}

static bool add_dealloc(OneCx *cx, const Dcl *body, const Dcl *deinit, ObjcMembers *out) {
    bool objc;
    if (!objc_has_objc_root(cx, body, &objc)) {
        return rec_objc_refuse(cx, ONE_WHY_UNKNOWN, body->loc, "the superclass is not known");
    }
    if (!objc || (deinit->flags & DCL_F_IMPLICIT)) return true;
    ObjcMethod m = {.selector = "dealloc", .types = "v16@0:8"};
    m.imp = rq_objc_thunk(cx, (TlFuncRef){.decl = deinit, .entry = TL_ENTRY_OBJC, .foreign = true}, deinit->loc);
    if (m.imp) *ONE_PUSH(cx->arena, &out->methods[0]) = m;
    return m.imp != NULL;
}

bool objc_collect(OneCx *cx, const Dcl *body, const ObjcWanted *wanted, ObjcMembers *out) {
    DclList members;
    const bool in_protocol = body->kind == DCL_PROTOCOL;
    const uint32_t mark = one_mark(cx);
    if (!dcl_members(cx, body, &members)) {
        return rec_objc_refuse(cx, ONE_WHY_UNKNOWN, body->loc, "the members of a type are not known");
    }
    for (uint32_t i = 0; i < members.count; i++) {
        const Dcl *m = members.items[i];
        if (m->kind == DCL_DEINIT) add_dealloc(cx, body, m, out);
        if (!(m->flags & DCL_F_OBJC)) {
            if (!in_protocol) objc_check_unmarked(cx, body, m, wanted);
            continue;
        }
        if (m->kind == DCL_FUNC || m->kind == DCL_INIT) add_function(cx, m, in_protocol, wanted, out);
        else if (m->kind == DCL_VAR || m->kind == DCL_SUBSCRIPT) add_storage(cx, m, in_protocol, wanted, out);
    }
    return one_clean_since(cx, mark);
}

/* ---- Protocols that a body states ---- */

static bool contains(const ObjcProtocols *list, const Dcl *p) {
    for (uint32_t i = 0; i < list->count; i++) if (list->items[i] == p) return true;
    return false;
}

static bool add_inherited(OneCx *cx, const Dcl *proto, ObjcProtocols *out) {
    const GenReq *reqs;
    uint32_t count;
    if (!dcl_proto_reqs(cx, proto, &reqs, &count)) return false;
    for (uint32_t i = 0; i < count; i++) {
        if (reqs[i].kind != GEN_CONFORMS || !ty_is(reqs[i].subject, TY_PARAM) || contains(out, reqs[i].proto)) continue;
        *ONE_PUSH(cx->arena, out) = reqs[i].proto;
    }
    return true;
}

bool objc_stated_protocols(OneCx *cx, const Dcl *body, ObjcProtocols *out) {
    if (body->kind == DCL_PROTOCOL) {
        ObjcProtocols all = {0};
        if (!add_inherited(cx, body, &all)) goto unknown;
        for (uint32_t i = 0; i < all.count; i++) {
            if (objc_is_objc_protocol(cx, all.items[i])) *ONE_PUSH(cx->arena, out) = all.items[i];
        }
        return true;
    }
    const DclConf *const *confs;
    uint32_t count;
    const Dcl *type = dcl_is_type(body) ? body : dcl_nominal(cx, body);
    ObjcProtocols behind = {0};          /* reached through another Objective-C protocol, which says so itself */
    if (!type || !dcl_conformances(cx, type, &confs, &count)) goto unknown;
    for (uint32_t i = 0; i < count; i++) {
        if (confs[i]->where != body || !objc_is_objc_protocol(cx, confs[i]->proto)) continue;
        if (!add_inherited(cx, confs[i]->proto, &behind)) goto unknown;
    }
    for (uint32_t i = 0; i < behind.count; i++) {
        if (!add_inherited(cx, behind.items[i], &behind)) goto unknown;
    }
    for (uint32_t i = 0; i < count; i++) {
        const DclConf *c = confs[i];
        if (c->where != body || !objc_is_objc_protocol(cx, c->proto)) continue;
        if (!c->implied || !contains(&behind, c->proto)) *ONE_PUSH(cx->arena, out) = c->proto;
    }
    return true;
unknown:
    return rec_objc_refuse(cx, ONE_WHY_UNKNOWN, body->loc, "the protocols of a type are not known");
}

/* ---- References from code ---- */

static bool write_slot(ObjcOut *o, RqItem *item, int section, const char *target) {
    const uint32_t start = objc_start(o, section, item->symbol, OBJC_PRIVATE);
    objc_pointer(o, section, target);
    return objc_end(o, section, start, item->symbol) && objc_finish(o);
}

bool em_write_objc_ref(EmModule *em, RqItem *item) {
    ObjcOut o = objc_out(em);
    if (!one_use(em->cx, ONE_DATA, ONE_CAP_OBJC_CALLS, item->loc)) return false;
    if (item->key.kind == RQ_OBJC_SELECTOR) {
        return write_slot(&o, item, me_sec(o.me, "__DATA", "__objc_selrefs", 3, S_LITERAL_POINTERS | S_ATTR_NO_DEAD_STRIP),
                          objc_text(&o, o.names, item->key.text));
    }
    if (item->key.kind == RQ_OBJC_CLASS_REF) {
        const char *cls = sym_objc_class(em->cx, item->key.decl);
        if (!cls) return rec_objc_refuse(em->cx, ONE_WHY_UNKNOWN, item->loc, "the Objective-C name of a class is not known");
        return write_slot(&o, item, me_sec(o.me, "__DATA", "__objc_classrefs", 3, S_REGULAR | S_ATTR_NO_DEAD_STRIP), cls);
    }
    const char *record = objc_write_protocol(&o, item->key.decl, item->loc);
    return record && write_slot(&o, item, me_sec(o.me, "__DATA", "__objc_protorefs", 3,
                                                 S_COALESCED | S_ATTR_NO_DEAD_STRIP), record);
}
