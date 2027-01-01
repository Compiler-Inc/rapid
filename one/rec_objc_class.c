/*
 * rec_objc_class.c: what the Objective-C runtime reads about a Swift class. Every class has it, with an Objective-C
 * parent or without one. The metadata of the class itself is written by its own writer and points here.
 */
#include "rec_objc.h"
#include "sym_rt.h"

enum {
    CLASS_IS_META = 1, CLASS_DESTRUCT = 4, CLASS_HAS_UPDATE = 64, CLASS_ARC = 128, CLASS_DESTRUCT_ONLY = 256, CLASS_DEFAULT_ACTOR = 1024,
    DEFAULT_ACTOR_SIZE = 96, DEFAULT_ACTOR_ALIGN = 16, METACLASS_SIZE = 40
};

typedef struct Ivar {
    const char *offset, *name, *type;      /* offset: symbol of the variable that holds it, NULL for none */
    uint32_t align, size;
} Ivar;

typedef struct Instance {
    ONE_VEC(Ivar) ivars;
    uint32_t start, size;
    bool destroys;                         /* a field needs more than its memory back */
    bool moves;                            /* the runtime finds the places, and writes them down */
    const char *update;                    /* function that gives the class with all sizes known, or NULL: they are known here */
} Instance;

typedef struct Class {
    OneCx *cx;
    const Dcl *decl;
    const char *name, *metadata;           /* "_TtC1M1A", "$s1M1ACN" */
    const GenSig *signature;               /* a generic class has separate metadata for each specialization */
    bool linked;                           /* not generic but a superclass is, or one may change: the runtime links the class to it */
    const Dcl *parent;                     /* NULL: a root class */
    bool objc;                             /* its root is a class of Objective-C */
    ObjcSeen seen;
} Class;

/* ---- Facts ---- */

static bool unknown(OneCx *cx, const Dcl *d, const char *what) {
    return rec_objc_refuse(cx, ONE_WHY_UNKNOWN, d->loc, "%s", what);
}

static bool parent_of(OneCx *cx, const Dcl *cls, const Dcl **out) {
    const Ty *up;
    *out = NULL;
    if (!dcl_superclass(cx, cls, &up)) return unknown(cx, cls, "the superclass is not known");
    if (!up) return true;
    const Dcl *d = *out = ty_decl(up);
    const GenSig *sig = NULL;
    if (!d || !dcl_sig(cx, d, &sig)) return unknown(cx, cls, "the superclass is not known");
    const bool header = dcl_foreign(cx, d) || dcl_is_known(cx, d, DCL_K_NSOBJECT);
    if (!header && dcl_module_of(d) != dcl_module_of(cls) && !dcl_has_resilient_metadata(cx, d) && !dcl_built_here(d)) {
        return rec_objc_refuse(cx, ONE_WHY_UNSUPPORTED, cls->loc, "a superclass of another Swift module: %s", dcl_full_name(cx, d));
    }
    return true;
}

static bool seen_as(OneCx *cx, const Dcl *cls, ObjcSeen *out) {
    SymLink link;
    if (!sym_link_data(cx, cls, NULL, &link)) return unknown(cx, cls, "who may see the class is not known");
    *out = link.linkage == IR_PUBLIC ? OBJC_PUBLIC : link.linkage == IR_PRIVATE ? OBJC_PRIVATE : OBJC_HIDDEN;
    return true;
}

static bool is_linked(OneCx *cx, Class *c) {
    return c->signature || sym_is_linked_late(cx, c->decl, &c->linked) || unknown(cx, c->decl, "the superclass is not known");
}

static bool describe(OneCx *cx, const Dcl *cls, Class *out) {
    const GenSig *sig;
    *out = (Class){.cx = cx, .decl = cls};
    if (!dcl_sig(cx, cls, &sig)) return unknown(cx, cls, "the signature of the class is not known");
    out->signature = sig;
    out->name = sig ? objc_generic_label(cx, cls) : objc_class_name(cx, cls);
    out->metadata = sig ? NULL : sym_metadata(cx, cls);
    if (!out->name || (!sig && !out->metadata)) return unknown(cx, cls, "the name of the class is not known");
    if (!objc_has_objc_root(cx, cls, &out->objc)) return unknown(cx, cls, "the superclass is not known");
    return parent_of(cx, cls, &out->parent) && is_linked(cx, out) && seen_as(cx, cls, &out->seen);
}

/* ---- Fields ---- */

static bool has_default_actor(const Dcl *cls) { return cls->kind == DCL_ACTOR && (cls->flags & DCL_F_DEFAULT_ACTOR); }

static uint32_t log2_of(uint32_t align) {
    uint32_t n = 0;
    while (align > 1) { align >>= 1; n++; }
    return n;
}

static bool add_field(OneCx *cx, const Dcl *field, const RtPlace *place, Instance *in) {
    DclStorage storage;
    if (!dcl_storage(cx, field, &storage)) return unknown(cx, field, "how a field is stored is not known");
    /* Observers of an inherited property. To give it memory would move every field behind it. */
    if (field->flags & DCL_F_OVERRIDE) return unknown(cx, field, "where the overridden property is stored is not known");
    const RtLayout *layout = place->layout;
    Ivar v = {.name = one_printf(cx->arena, "%.*s", (int)field->name.len, field->name.ptr), .type = "",
              .align = layout->fixed ? layout->align : 1, .size = layout->fixed ? layout->size : 0};
    if (place->has_variable && !(v.offset = sym_field_offset(cx, field))) return unknown(cx, field, "the symbol of a field is not known");
    if (field->flags & DCL_F_OBJC) {
        OneText text = {.arena = cx->arena};
        ObjcValue value;
        if (!objc_encode(cx, field, dcl_type(cx, field), OBJC_NAMED, &text, &value)) return false;
        v.type = value.same && !storage.is_ref ? text.items : "?";
    }
    in->destroys |= !layout->pod;
    *ONE_PUSH(cx->arena, &in->ivars) = v;
    return true;
}

/* Fields of the class itself behind those it inherits, as its metadata will have them. */
static bool lay_out(ObjcOut *o, const Class *c, Instance *out) {
    OneCx *cx = o->cx;
    const Dcl *cls = c->decl;
    DclList fields;
    RtEmit *rt = o->em->rt;
    *out = (Instance){0};
    const RtDecl *record = sym_rt_decl(cx, cls);
    /* A superclass field such as C.Item may depend on a conformance
     * guaranteed by the subclass's constraints on C's arguments. */
    const GenSig *previous = sym_rt_members_in(cx, c->signature);
    const RtInstance *in = record && rt ? rt_class_instance(rt, record) : NULL;
    sym_rt_members_in(cx, previous);
    if (!in) return unknown(cx, cls, !record ? sym_rt_why(cx) : rt && rt->error ? rt->error : "the layout of a class is not known");
    if (!dcl_fields(cx, cls, &fields) || fields.count != record->nfields) return unknown(cx, cls, "the fields of the class are not known");
    out->start = in->start;
    out->size = in->size;
    out->moves = !in->fixed;
    RtClassForm form;
    if (!rt_class_form(rt, record, &form)) return unknown(cx, cls, rt->error);
    if (form == RT_CLASS_UPDATED) {
        const char *update = rt_symbol(rt, record, RT_SYM_UPDATE);
        if (!update) return unknown(cx, cls, rt->error);
        out->update = update + 1;
    }
    if (has_default_actor(cls)) {
        *ONE_PUSH(cx->arena, &out->ivars) =
            (Ivar){.name = "$defaultActor", .type = "", .align = DEFAULT_ACTOR_ALIGN, .size = DEFAULT_ACTOR_SIZE};
    }
    for (uint32_t i = 0; i < fields.count; i++) if (!add_field(cx, fields.items[i], &in->places[i], out)) return false;
    return true;
}

static const char *write_ivars(ObjcOut *o, const char *symbol, const Instance *in) {
    if (!in->ivars.count) return NULL;
    const int section = o->constants;
    symbol = objc_free_symbol(o, symbol);
    const uint32_t start = objc_start(o, section, symbol, OBJC_PRIVATE);
    me_emit_u32(o->me, section, 32);
    me_emit_u32(o->me, section, in->ivars.count);
    for (uint32_t i = 0; i < in->ivars.count; i++) {
        const Ivar *v = &in->ivars.items[i];
        objc_pointer(o, section, v->offset);
        objc_pointer(o, section, objc_text(o, o->names, v->name));
        objc_pointer(o, section, objc_text(o, o->types, v->type));
        me_emit_u32(o->me, section, log2_of(v->align));
        me_emit_u32(o->me, section, v->size);
    }
    objc_end(o, section, start, symbol);
    return symbol;
}

/* ---- Class data ---- */

typedef struct Lists { const char *methods, *protocols, *ivars, *properties, *update; } Lists;

/* `text`: the symbol of the name */
static void put_data(ObjcOut *o, int section, uint32_t flags, uint32_t begin, uint32_t size, const char *text, Lists lists) {
    me_emit_u32(o->me, section, flags);
    me_emit_u32(o->me, section, begin);
    me_emit_u32(o->me, section, size);
    me_emit_u32(o->me, section, 0);
    objc_pointer(o, section, NULL);                 /* layout of strong fields: Swift needs none */
    objc_pointer(o, section, text);
    objc_pointer(o, section, lists.methods);
    objc_pointer(o, section, lists.protocols);
    objc_pointer(o, section, lists.ivars);
    objc_pointer(o, section, NULL);
    objc_pointer(o, section, lists.properties);
    if (lists.update) objc_pointer(o, section, lists.update);
}

static const char *write_data(ObjcOut *o, const char *symbol, int section, uint32_t flags, uint32_t begin, uint32_t size,
                              const char *name, Lists lists) {
    const char *text = objc_text(o, o->class_names, name);
    symbol = objc_free_symbol(o, symbol);
    const uint32_t start = objc_start(o, section, symbol, OBJC_PRIVATE);
    put_data(o, section, flags, begin, size, text, lists);
    objc_end(o, section, start, symbol);
    return symbol;
}

/* ---- Metaclass ---- */

static const char swift_root_metaclass[] = "OBJC_METACLASS_$__TtCs12_SwiftObject";

static const char *metaclass_of(OneCx *cx, const Dcl *cls) {
    bool objc;
    const char *name = objc_class_name(cx, cls), *metadata;
    if (!objc_has_objc_root(cx, cls, &objc)) return NULL;
    if (objc) return name ? one_printf(cx->arena, "OBJC_METACLASS_$_%s", name) : NULL;
    metadata = sym_metadata(cx, cls);
    return metadata ? one_printf(cx->arena, "%.*sMm", (int)strlen(metadata) - 1, metadata) : NULL;
}

static const char *root_metaclass(OneCx *cx, const Class *c) {
    if (!c->objc) return swift_root_metaclass;
    const Dcl *d = c->decl;
    for (const Dcl *up = c->parent; up;) {
        const Ty *next;
        d = up;
        if (!dcl_superclass(cx, up, &next)) return NULL;
        up = next ? ty_decl(next) : NULL;
        if (next && !up) return NULL;
    }
    return metaclass_of(cx, d);
}

/* An actor that says NSObject has a parent of the Swift runtime in its place. */
static bool native_parent(const Class *c) { return c->parent && c->decl->kind == DCL_ACTOR; }

static bool write_metaclass(ObjcOut *o, const Class *c, const char *data, ObjcClass *out) {
    const char *isa = root_metaclass(o->cx, c);
    const char *super = native_parent(c) ? "OBJC_METACLASS_$_SwiftNativeNSObject"
                      : c->parent ? metaclass_of(o->cx, c->parent) : swift_root_metaclass;
    out->metaclass = metaclass_of(o->cx, c->decl);
    const GenSig *sig = NULL;
    if (c->linked && !dcl_sig(o->cx, c->parent, &sig)) return unknown(o->cx, c->decl, "the superclass is not known");
    if (sig) super = NULL;                                 /* it is made when the program runs */
    if (!isa || (!super && !sig) || !out->metaclass) return unknown(o->cx, c->decl, "the metaclass of a superclass is not known");
    const uint32_t start = objc_start(o, o->metaclasses, out->metaclass, c->seen);
    objc_pointer(o, o->metaclasses, isa);
    objc_pointer(o, o->metaclasses, super);
    objc_pointer(o, o->metaclasses, "_objc_empty_cache");
    objc_pointer(o, o->metaclasses, NULL);
    objc_pointer(o, o->metaclasses, data);
    return objc_end(o, o->metaclasses, start, out->metaclass);
}

/* For the pattern of a generic class: the metaclass, the class data and that of the metaclass in one piece. The runtime
 * copies it, and writes the names and the superclass into the copy. */
static bool write_generic(ObjcOut *o, const Class *c, const Instance *in, uint32_t flags, uint32_t own_flags,
                          Lists of_instance, Lists of_class, ObjcClass *out) {
    const char *isa = root_metaclass(o->cx, c);
    if (!isa) return unknown(o->cx, c->decl, "the metaclass of a superclass is not known");
    out->data = one_printf(o->cx->arena, "l_one.class.%s", c->name);
    const int section = o->em->cg->secs.data_const;
    const uint32_t start = objc_start(o, section, out->data, OBJC_PRIVATE);
    objc_pointer(o, section, isa);
    objc_pointer(o, section, NULL);
    objc_pointer(o, section, "_objc_empty_cache");
    objc_pointer(o, section, NULL);
    objc_pointer(o, section, NULL);
    put_data(o, section, flags | own_flags, in->start, in->size, NULL, of_instance);
    put_data(o, section, flags | CLASS_IS_META, METACLASS_SIZE, METACLASS_SIZE, NULL, of_class);
    return objc_end(o, section, start, out->data);
}

static bool superclass_of(ObjcOut *o, const Class *c, ObjcClass *out) {
    if (c->linked) return true;
    if (!c->parent) out->superclass = "OBJC_CLASS_$__TtCs12_SwiftObject";
    else if (native_parent(c)) out->superclass = "OBJC_CLASS_$_SwiftNativeNSObject";
    else if (dcl_foreign(o->cx, c->parent) || dcl_is_known(o->cx, c->parent, DCL_K_NSOBJECT)) {
        out->superclass = sym_objc_class(o->cx, c->parent);
    } else out->superclass = sym_metadata(o->cx, c->parent);
    return out->superclass || unknown(o->cx, c->decl, "the superclass is not known");
}

static bool list_class(ObjcOut *o, const Class *c) {
    if (c->linked) return true;                            /* RT_SYM_STUB is listed in its place, if any */
    const int section = me_sec(o->me, "__DATA", "__objc_classlist", 3, S_REGULAR | S_ATTR_NO_DEAD_STRIP);
    const char *symbol = one_printf(o->cx->arena, "objc_classes_%s", c->metadata);
    const uint32_t start = objc_start(o, section, symbol, OBJC_PRIVATE);
    objc_pointer(o, section, c->metadata);
    return objc_end(o, section, start, symbol);
}

/* ---- All of it ---- */

/* The runtime calls it after `dealloc` to destroy the fields. The name of a class as a function means it. */
static bool add_destroyer(OneCx *cx, const Dcl *cls, ObjcMembers *members, ObjcClass *out) {
    ObjcMethod m = {.selector = ".cxx_destruct", .types = "v16@0:8"};
    m.imp = out->destroyer = sym_func(cx, (TlFuncRef){.decl = cls, .entry = TL_ENTRY_OBJC, .foreign = true});
    if (!m.imp) return unknown(cx, cls, "the name of a function that destroys fields is not known");
    *ONE_PUSH(cx->arena, &members->methods[0]) = m;
    return true;
}

/* A class that writes an init of its own has entries that trap for the inits of its superclass which it leaves out. */
static bool has_every_init(OneCx *cx, const Dcl *cls, const Dcl *parent) {
    DclList inits, members;
    ObjcMap repeated = {0};
    if (!dcl_lookup(cx, parent, sv_from_cstr("init"), &inits) || !dcl_members(cx, cls, &members)) {
        return rec_objc_refuse(cx, ONE_WHY_UNKNOWN, cls->loc, "the inits of a superclass are not known");
    }
    for (uint32_t k = 0; k < members.count; k++) {
        const Dcl *base;
        if (members.items[k]->kind != DCL_INIT || !dcl_overridden(cx, members.items[k], &base) || !base) continue;
        *objc_map_at(cx, &repeated, base) = 1;
    }
    for (uint32_t i = 0; i < inits.count; i++) {
        const Dcl *init = inits.items[i];
        if (!(init->flags & DCL_F_OBJC) || (init->flags & (DCL_F_CONVENIENCE | DCL_F_UNAVAILABLE))) continue;
        if (!*objc_map_at(cx, &repeated, init)) {
            return rec_objc_refuse(cx, ONE_WHY_UNKNOWN, cls->loc,
                                   "an init of the superclass that the class leaves out has no declaration: %s",
                                   objc_selector(cx, init) ? objc_selector(cx, init) : "?");
        }
    }
    return true;
}

bool rec_objc_class(EmModule *em, const Dcl *cls, ObjcClass *out) {
    OneCx *cx = em->cx;
    ObjcOut o = objc_out(em);
    Class c;
    Instance in;
    ObjcMembers m = {0};
    ObjcWanted wanted;
    Lists of_instance = {0}, of_class = {0};
    *out = (ObjcClass){0};
    if (!describe(cx, cls, &c)) return false;
    if (c.objc && !one_use(cx, ONE_DATA, ONE_CAP_OBJC_CLASSES, cls->loc)) return false;
    if (c.objc && c.parent && !has_every_init(cx, cls, c.parent)) return false;
    if (!objc_wanted(cx, cls, &wanted)) return unknown(cx, cls, "the protocols of the class are not known");
    if (!lay_out(&o, &c, &in) || !objc_collect(cx, cls, &wanted, &m) || !objc_stated_protocols(cx, cls, &m.protocols)) return false;
    const bool destroys = c.objc && in.destroys;
    if (destroys && !add_destroyer(cx, cls, &m, out)) return false;

#define NAMED(prefix) one_printf(cx->arena, prefix "%s", c.name)
    if (!objc_write_protocol_list(&o, NAMED("_PROTOCOLS_"), &m.protocols, OBJC_PRIVATE, &of_class.protocols)) return false;
    of_instance.protocols = of_class.protocols;
    of_class.methods = objc_write_methods(&o, NAMED("_CLASS_METHODS_"), &m.methods[1], OBJC_PRIVATE);
    of_class.properties = objc_write_properties(&o, NAMED("_CLASS_PROPERTIES_"), &m.properties[1], OBJC_PRIVATE);
    of_class.ivars = NULL;
    of_instance.methods = objc_write_methods(&o, NAMED("_INSTANCE_METHODS_"), &m.methods[0], OBJC_PRIVATE);
    of_instance.properties = objc_write_properties(&o, NAMED("_PROPERTIES_"), &m.properties[0], OBJC_PRIVATE);
    of_instance.ivars = write_ivars(&o, NAMED("_IVARS_"), &in);
    of_instance.update = in.update;

    const uint32_t flags = CLASS_ARC | (!c.parent && has_default_actor(cls) ? CLASS_DEFAULT_ACTOR : 0);
    const uint32_t own_flags = destroys ? CLASS_DESTRUCT | CLASS_DESTRUCT_ONLY : 0;
    if (c.signature) return write_generic(&o, &c, &in, flags, own_flags, of_instance, of_class, out) && objc_finish(&o);
    const char *meta = write_data(&o, NAMED("_METACLASS_DATA_"), o.constants, flags | CLASS_IS_META, METACLASS_SIZE,
                                  METACLASS_SIZE, c.name, of_class);
    /* The runtime writes to the class data where it moves the fields: behind a parent of Objective-C, or one of unknown size. */
    out->data = write_data(&o, NAMED("_DATA_"), c.objc || in.moves ? o.data : o.constants,
                           flags | own_flags | (in.update ? CLASS_HAS_UPDATE : 0), in.start, in.size, c.name, of_instance);
#undef NAMED
    return write_metaclass(&o, &c, meta, out) && superclass_of(&o, &c, out) && list_class(&o, &c) && objc_finish(&o);
}
