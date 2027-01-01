/*
 * rec_objc_protocol.c: records of Objective-C protocols, those of this module and those of headers. Every object that
 * names a protocol has a record of its own; the linker keeps one.
 */
#include "rec_objc.h"

/* ---- Protocols of headers: the header has the texts ---- */

#ifdef REC_HAS_SDK_IMAGE
/* The end of the one type that starts at `s`. */
static const char *type_end(const char *s) {
    while (*s && strchr("rnNoORVAj^", *s)) s++;
    if (*s == '@' || *s == '"') {
        if (*s == '@') s++;
        if (*s == '?') s++;
        if (*s == '"') { const char *end = strchr(s + 1, '"'); return end ? end + 1 : s + strlen(s); }
        if (*s != '<') return s;
    }
    int depth = 0;
    do {
        if (!*s) return s;
        depth += (*s == '{') + (*s == '(') + (*s == '[') + (*s == '<');
        depth -= (*s == '}') + (*s == ')') + (*s == ']') + (*s == '>');
        s++;
    } while (depth > 0);
    return s;
}

static const char *skip_digits(const char *s) {
    while (*s >= '0' && *s <= '9') s++;
    return s;
}

/* The header's text with our names of classes and signatures of blocks in the places where it says only "object". */
static const char *with_names(OneCx *cx, const char *header, const char *ours) {
    OneText t = {.arena = cx->arena};
    while (*header) {
        const char *end = type_end(header), *our_end = type_end(ours);
        if (!*ours || end == header) return NULL;
        if (*header == '@') {
            if (*ours != '@') return NULL;
            one_text(&t, "%.*s", (int)(our_end - ours), ours);
        } else {
            one_text(&t, "%.*s", (int)(end - header), header);
        }
        ours = skip_digits(our_end);
        header = skip_digits(end);
        one_text(&t, "%.*s", (int)(header - end), end);
    }
    return *ours ? NULL : t.items;
}

/* The attributes of a property begin with its type and name the class in it. The accessors have that type: the getter in
 * front of the parameters, the setter behind them. NULL: the property is no object, or a block, whose signature is not there. */
static const char *with_property_type(OneCx *cx, const char *header, const char *attributes, bool sets) {
    if (*attributes != 'T' || attributes[1] != '@' || attributes[2] == '?') return NULL;
    const char *type = attributes + 1, *at = header;
    for (const char *next = skip_digits(type_end(at)); sets && *next; next = skip_digits(type_end(at))) {
        if (next == at) return NULL;
        at = next;
    }
    if (*at != '@') return NULL;
    return one_printf(cx->arena, "%.*s%.*s%s", (int)(at - header), header, (int)(type_end(type) - type), type, type_end(at));
}

static bool all_unknown_since(const OneCx *cx, uint32_t mark) {
    if (cx->refusals.count <= mark) return false;
    for (uint32_t i = mark; i < cx->refusals.count; i++) {
        if (cx->refusals.items[i].why != ONE_WHY_UNKNOWN) return false;
    }
    return true;
}

/* `extended`: with the names of classes, if known already. */
static bool add_header_method(OneCx *cx, const Dcl *f, uint32_t flags, const char *encoding, const char *extended, ObjcMembers *out) {
    ObjcMethod m = {.selector = objc_selector(cx, f), .types = encoding};
    const char *plain, *ours;
    if (!m.selector || !encoding || !*encoding) {
        return rec_objc_refuse(cx, ONE_WHY_UNKNOWN, one_no_loc(), "a method of an imported protocol is not known in full");
    }
    const char *self = strstr(encoding, "@0:8");
    if (extended) {
        m.extended = extended;
    } else if (!self || strchr(encoding, '@') != self || strchr(self + 1, '@')) {
        const uint32_t mark = one_mark(cx);
        if (!objc_method_types(cx, f, true, &plain, &ours)) {
            if (!all_unknown_since(cx, mark)) return false;
            cx->refusals.count = mark;
            m.extended = encoding;
        } else if (!(m.extended = with_names(cx, encoding, ours))) {
            return rec_objc_refuse(cx, ONE_WHY_UNKNOWN, one_no_loc(), "a method of an imported protocol has other parameters");
        }
    } else {
        m.extended = encoding;
    }
    const uint32_t side = f->kind != DCL_INIT && (flags & DCL_F_STATIC);
    *ONE_PUSH(cx->arena, (flags & DCL_F_OPTIONAL) ? &out->optional[side] : &out->methods[side]) = m;
    return true;
}

/* The protocol lists a property and its accessors. */
static bool add_header_property(OneCx *cx, const Dcl *var, const struct SdkForeign *f, ObjcMembers *out) {
    if (!f->str_value || !*f->str_value) {
        return rec_objc_refuse(cx, ONE_WHY_UNKNOWN, one_no_loc(), "the attributes of an imported property are not known: %s", f->c_name);
    }
    const bool writes = f->setter && *f->setter;
    const Dcl *get = dcl_accessor(cx, var, DCL_GET), *set = writes ? dcl_accessor(cx, var, DCL_SET) : NULL;
    if (!get || (writes && !set)) {
        return rec_objc_refuse(cx, ONE_WHY_UNKNOWN, one_no_loc(), "an accessor of an imported property is not known");
    }
    *ONE_PUSH(cx->arena, &out->properties[(var->flags & DCL_F_STATIC) != 0]) = (ObjcProperty){f->c_name, f->str_value};
    const char *got = with_property_type(cx, f->encoding, f->str_value, false);
    if (!add_header_method(cx, get, var->flags, f->encoding, got, out)) return false;
    return !set || add_header_method(cx, set, var->flags, f->setter_encoding,
                                     with_property_type(cx, f->setter_encoding, f->str_value, true), out);
}

static bool collect_from_header(OneCx *cx, const Dcl *proto, ObjcMembers *out) {
    DclList members;
    if (!dcl_members(cx, proto, &members)) {
        return rec_objc_refuse(cx, ONE_WHY_UNKNOWN, one_no_loc(), "the members of an imported protocol are not known");
    }
    for (uint32_t i = 0; i < members.count; i++) {
        const Dcl *d = members.items[i];
        const struct SdkForeign *f = dcl_foreign(cx, d);
        if (!f || (d->flags & DCL_F_ASYNC)) continue;        /* the async form repeats one with a completion handler */
        if (f->kind == SDK_FOREIGN_OBJC_METHOD) {
            if (!add_header_method(cx, d, d->flags, f->encoding, NULL, out)) return false;
        } else if (f->kind == SDK_FOREIGN_OBJC_PROPERTY) {
            if (!add_header_property(cx, d, f, out)) return false;
        }
    }
    return true;
}
#endif

static bool collect(OneCx *cx, const Dcl *proto, ObjcMembers *out) {
    if (!dcl_foreign(cx, proto)) return objc_collect(cx, proto, NULL, out);
#ifdef REC_HAS_SDK_IMAGE
    return collect_from_header(cx, proto, out);
#else
    return rec_objc_refuse(cx, ONE_WHY_UNKNOWN, one_no_loc(), "the members of an imported protocol are not known");
#endif
}

/* ---- The record ---- */

typedef struct Names {               /* what stands in front of the protocol's name in the symbols of its parts */
    const char *record, *protocols, *methods[2], *optional[2], *properties[2], *types;
    ObjcSeen lists;
} Names;

static const Names swift_names = {
    "_PROTOCOL_", "_PROTOCOL_PROTOCOLS_", {"_PROTOCOL_INSTANCE_METHODS_", "_PROTOCOL_CLASS_METHODS_"},
    {"_PROTOCOL_INSTANCE_METHODS_OPT_", "_PROTOCOL_CLASS_METHODS_OPT_"},
    {"_PROTOCOL_PROPERTIES_", "_PROTOCOL_CLASS_PROPERTIES_"}, "_PROTOCOL_METHOD_TYPES_", OBJC_WEAK,
};
static const Names header_names = {
    "_OBJC_PROTOCOL_$_", "_OBJC_$_PROTOCOL_REFS_", {"_OBJC_$_PROTOCOL_INSTANCE_METHODS_", "_OBJC_$_PROTOCOL_CLASS_METHODS_"},
    {"_OBJC_$_PROTOCOL_INSTANCE_METHODS_OPT_", "_OBJC_$_PROTOCOL_CLASS_METHODS_OPT_"},
    {"_OBJC_$_PROP_LIST_", "_OBJC_$_CLASS_PROP_LIST_"}, "_OBJC_$_PROTOCOL_METHOD_TYPES_", OBJC_PRIVATE,
};

static const char *part(ObjcOut *o, const char *prefix, const char *name) {
    return one_printf(o->cx->arena, "%s%s", prefix, name);
}

/* The long forms of all types, in the order of the four method lists. */
static const char *write_extended(ObjcOut *o, const char *symbol, const ObjcMembers *m, ObjcSeen seen) {
    const ObjcMethods *const lists[] = {&m->methods[0], &m->methods[1], &m->optional[0], &m->optional[1]};
    uint32_t count = 0;
    for (int k = 0; k < 4; k++) count += lists[k]->count;
    if (!count) return NULL;
    if (seen == OBJC_PRIVATE) symbol = objc_free_symbol(o, symbol);
    const uint32_t start = objc_start(o, o->constants, symbol, seen);
    for (int k = 0; k < 4; k++) {
        for (uint32_t i = 0; i < lists[k]->count; i++) {
            objc_pointer(o, o->constants, objc_text(o, o->types, lists[k]->items[i].extended));
        }
    }
    objc_end(o, o->constants, start, symbol);
    return symbol;
}

static bool write_label(ObjcOut *o, const char *name, const char *record) {
    const int section = me_sec(o->me, "__DATA", "__objc_protolist", 3, S_COALESCED | S_ATTR_NO_DEAD_STRIP);
    const char *symbol = objc_free_symbol(o, part(o, "\1l_OBJC_LABEL_PROTOCOL_$_", name));
    const uint32_t start = objc_start(o, section, symbol, OBJC_WEAK);
    objc_pointer(o, section, record);
    return objc_end(o, section, start, symbol);
}

const char *objc_write_protocol(ObjcOut *o, const Dcl *proto, SrcLoc loc) {
    const bool header = dcl_foreign(o->cx, proto) != NULL;
    const Names *n = header ? &header_names : &swift_names;
    const char *name = objc_protocol_name(o->cx, proto);
    if (!name) {
        rec_objc_refuse(o->cx, ONE_WHY_UNKNOWN, loc, "the Objective-C name of a protocol is not known");
        return NULL;
    }
    const char *record = part(o, n->record, name);
    if (!o->em->protocols) o->em->protocols = ONE_NEW(o->cx->arena, ObjcMap);
    if (*objc_map_at(o->cx, o->em->protocols, proto)) return record;
    /* A header may be read twice and still means one protocol. For one of Swift the symbol does not tell: it may be the list of
     * another protocol, or another protocol of this name. */
    const int known = me_find_sym(o->me, one_printf(o->cx->arena, "_%s", record));
    if (header && known >= 0 && o->me->syms[known].sec_idx >= 0) return record;

    ObjcMembers m = {0};
    const char *protocols, *methods[2], *optional[2], *properties[2];
    if (!collect(o->cx, proto, &m) || !objc_stated_protocols(o->cx, proto, &m.protocols) ||
        !objc_write_protocol_list(o, part(o, n->protocols, name), &m.protocols, n->lists, &protocols)) return NULL;
    for (int k = 0; k < 2; k++) {
        methods[k] = objc_write_methods(o, part(o, n->methods[k], name), &m.methods[k], n->lists);
        optional[k] = objc_write_methods(o, part(o, n->optional[k], name), &m.optional[k], n->lists);
        properties[k] = objc_write_properties(o, part(o, n->properties[k], name), &m.properties[k], n->lists);
    }
    const char *types = write_extended(o, part(o, n->types, name), &m, n->lists);
    const char *text = objc_text(o, o->class_names, name);

    const int section = o->constants;
    const uint32_t start = objc_start(o, section, record, OBJC_WEAK);
    objc_pointer(o, section, NULL);                /* isa: the runtime's */
    objc_pointer(o, section, text);
    objc_pointer(o, section, protocols);
    objc_pointer(o, section, methods[0]);
    objc_pointer(o, section, methods[1]);
    objc_pointer(o, section, optional[0]);
    objc_pointer(o, section, optional[1]);
    objc_pointer(o, section, properties[0]);
    me_emit_u32(o->me, section, 96);               /* size of this record */
    me_emit_u32(o->me, section, header ? 0 : 1);   /* 1: a Swift protocol */
    objc_pointer(o, section, types);
    objc_pointer(o, section, NULL);                /* demangled name, filled in by the runtime */
    objc_pointer(o, section, properties[1]);
    if (!objc_end(o, section, start, record) || !write_label(o, name, record) || !objc_finish(o)) return NULL;
    *objc_map_at(o->cx, o->em->protocols, proto) = 1;
    return record;
}

/* ---- All of a file, nested ones too ---- */

static bool protocols_in(ObjcOut *o, const DclList *list) {
    const uint32_t mark = one_mark(o->cx);
    for (uint32_t i = 0; i < list->count; i++) {
        const Dcl *d = list->items[i];
        DclList members;
        if (d->kind == DCL_PROTOCOL && (d->flags & DCL_F_OBJC)) {
            if (one_use(o->cx, ONE_DATA, ONE_CAP_OBJC_CLASSES, d->loc)) objc_write_protocol(o, d, d->loc);
        } else if (dcl_is_type(d) || d->kind == DCL_EXTENSION) {
            if (dcl_members(o->cx, d, &members)) protocols_in(o, &members);
            else rec_objc_refuse(o->cx, ONE_WHY_UNKNOWN, d->loc, "the members of a type are not known");
        }
    }
    return one_clean_since(o->cx, mark);
}

bool rec_objc_protocols(EmModule *em) {
    ObjcOut o = objc_out(em);
    DclList top;
    if (!dcl_top_level(em->cx, em->cx->file, &top)) {
        return rec_objc_refuse(em->cx, ONE_WHY_UNKNOWN, one_no_loc(), "the declarations of the file are not known");
    }
    return protocols_in(&o, &top) && objc_finish(&o);
}
