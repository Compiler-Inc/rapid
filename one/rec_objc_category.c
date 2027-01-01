/*
 * rec_objc_category.c: a category for each extension of a class that shows something to Objective-C.
 */
#include "rec_objc.h"

/* What the extensions of one file have in common. */
typedef struct Categories {
    ObjcMap numbers;                 /* class: how many categories without a name of their own it has so far */
    ObjcMap places;                  /* class: place in `wanted`, plus 1 */
    ONE_VEC(ObjcWanted) wanted;
} Categories;

static bool wanted_of(OneCx *cx, Categories *all, const Dcl *cls, const ObjcWanted **out) {
    uint32_t *place = objc_map_at(cx, &all->places, cls);
    if (!*place) {
        ObjcWanted made;
        if (!objc_wanted(cx, cls, &made)) return false;
        *ONE_PUSH(cx->arena, &all->wanted) = made;
        *place = all->wanted.count;
    }
    *out = &all->wanted.items[*place - 1];
    return true;
}

static const char *category_name(OneCx *cx, const Dcl *ext, const Dcl *cls, Categories *all) {
    const char *stated = objc_attribute(cx, ext, "objc");
    if (stated && *stated) return stated;
    const uint32_t number = (*objc_map_at(cx, &all->numbers, cls))++;
    const char *module = cx->options->module_name;
    return number ? one_printf(cx->arena, "%s%u", module, number) : module;
}

static bool is_empty(const ObjcMembers *m) {
    return !m->methods[0].count && !m->methods[1].count && !m->properties[0].count && !m->properties[1].count &&
           !m->protocols.count;
}

static bool write_category(ObjcOut *o, const Dcl *ext, const Dcl *cls, Categories *all) {
    OneCx *cx = o->cx;
    ObjcMembers m = {0};
    const GenSig *sig;
    const ObjcWanted *wanted;
    if (!wanted_of(cx, all, cls, &wanted)) return rec_objc_refuse(cx, ONE_WHY_UNKNOWN, ext->loc, "the protocols of a class are not known");
    if (!objc_collect(cx, ext, wanted, &m) || !objc_stated_protocols(cx, ext, &m.protocols)) return false;
    if (is_empty(&m)) return true;
    if (!one_use(cx, ONE_DATA, ONE_CAP_OBJC_CLASSES, ext->loc)) return false;
    const bool header = dcl_foreign(cx, cls) || dcl_is_known(cx, cls, DCL_K_NSOBJECT);
    if (!header && (!dcl_sig(cx, cls, &sig) || sig)) {
        return rec_objc_refuse(cx, ONE_WHY_UNSUPPORTED, ext->loc, "an extension of a generic class with Objective-C members");
    }
    const bool made = !header && sym_has_pattern(cx, cls);                      /* the runtime makes the class: its stub is meant */
    const char *target = header ? sym_objc_class(cx, cls) : made ? sym_class_stub(cx, cls) : sym_metadata(cx, cls);
    const char *cls_name = objc_class_name(cx, cls);
    if (!target || !cls_name) return rec_objc_refuse(cx, ONE_WHY_UNKNOWN, ext->loc, "the name of an extended class is not known");

    const char *name = category_name(cx, ext, cls, all), *protocols;
#define NAMED(prefix) one_printf(cx->arena, prefix "%s_$_%s", cls_name, name)
    const char *methods = objc_write_methods(o, NAMED("_CATEGORY_INSTANCE_METHODS_"), &m.methods[0], OBJC_PRIVATE);
    const char *class_methods = objc_write_methods(o, NAMED("_CATEGORY_CLASS_METHODS_"), &m.methods[1], OBJC_PRIVATE);
    if (!objc_write_protocol_list(o, NAMED("_CATEGORY_PROTOCOLS_"), &m.protocols, OBJC_PRIVATE, &protocols)) return false;
    const char *properties = objc_write_properties(o, NAMED("_CATEGORY_PROPERTIES_"), &m.properties[0], OBJC_PRIVATE);
    const char *class_properties = objc_write_properties(o, NAMED("_CATEGORY_CLASS_PROPERTIES_"), &m.properties[1], OBJC_PRIVATE);
    const char *symbol = objc_free_symbol(o, NAMED("_CATEGORY_")), *text = objc_text(o, o->class_names, name);
#undef NAMED
    const int section = o->constants;
    uint32_t start = objc_start(o, section, symbol, OBJC_PRIVATE);
    objc_pointer(o, section, text);
    objc_pointer(o, section, target);
    objc_pointer(o, section, methods);
    objc_pointer(o, section, class_methods);
    objc_pointer(o, section, protocols);
    objc_pointer(o, section, properties);
    objc_pointer(o, section, class_properties);
    me_emit_u32(o->me, section, 60);             /* size of this record; the word behind it is padding */
    me_emit_u32(o->me, section, 0);
    if (!objc_end(o, section, start, symbol)) return false;

    const int list = me_sec(o->me, "__DATA", made ? "__objc_catlist2" : "__objc_catlist", 3, S_REGULAR | S_ATTR_NO_DEAD_STRIP);
    const char *entry = one_printf(cx->arena, "objc_categories_%s", symbol);
    start = objc_start(o, list, entry, OBJC_PRIVATE);
    objc_pointer(o, list, symbol);
    return objc_end(o, list, start, entry);
}

bool rec_objc_categories(EmModule *em) {
    OneCx *cx = em->cx;
    ObjcOut o = objc_out(em);
    DclList top;
    Categories all = {0};
    const uint32_t mark = one_mark(cx);
    if (!dcl_top_level(cx, cx->file, &top)) {
        return rec_objc_refuse(cx, ONE_WHY_UNKNOWN, one_no_loc(), "the declarations of the file are not known");
    }
    for (uint32_t i = 0; i < top.count; i++) {
        const Dcl *ext = top.items[i];
        if (ext->kind != DCL_EXTENSION) continue;
        const Dcl *cls = dcl_nominal(cx, ext);
        if (!cls) rec_objc_refuse(cx, ONE_WHY_UNKNOWN, ext->loc, "what an extension extends is not known");
        else if (cls->kind == DCL_CLASS || cls->kind == DCL_ACTOR) write_category(&o, ext, cls, &all);
    }
    return one_clean_since(cx, mark) && objc_finish(&o);
}
