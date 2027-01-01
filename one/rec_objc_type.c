/*
 * rec_objc_type.c: how Swift types are written in the type texts of Objective-C methods, ivars and properties.
 */
#include "rec_objc.h"

typedef struct Encoder {
    OneCx *cx;
    SrcLoc loc;
    OneText *out;
    ObjcForm form;
    bool part;                   /* a pointee or a part of the signature of a block: `const` is not written there */
    bool has_self;               /* in a protocol, where Self is an object */
    uint32_t pointers;           /* around this type; behind the second one a struct is only named */
} Encoder;

static bool encode(const Encoder *e, const Ty *t, ObjcValue *value);

static bool unknown(const Encoder *e, const char *what) {
    return rec_objc_refuse(e->cx, ONE_WHY_UNKNOWN, e->loc, "the Objective-C encoding of %s is not known", what);
}

static bool put(const Encoder *e, const char *text, ObjcValue *value, uint32_t size, bool object, bool same) {
    one_text(e->out, "%s", text);
    *value = (ObjcValue){.size = size, .object = object, .same = same};
    return true;
}

/* ---- Objects ---- */

static bool put_class(const Encoder *e, const Dcl *cls) {
    one_text(e->out, "@");
    if (e->form == OBJC_SHORT) return true;
    const char *name = objc_class_name(e->cx, cls);
    if (!name) return unknown(e, "a class without a known name");
    one_text(e->out, "\"%s\"", name);
    return true;
}

static bool encode_existential(const Encoder *e, const Ty *t, ObjcValue *value) {
    const bool named = e->form != OBJC_SHORT;
    const Ty *superclass = t->as.exist.superclass;
    OneText names = {.arena = e->cx->arena};
    uint32_t errors = 0, others = 0;
    for (uint32_t i = 0; i < t->as.exist.proto_count; i++) {
        const Dcl *p = t->as.exist.protos[i];
        if (p->flags & DCL_F_MARKER) continue;
        if (dcl_is_known(e->cx, p, DCL_K_ERROR)) { errors++; continue; }
        const char *name = objc_is_objc_protocol(e->cx, p) ? objc_protocol_name(e->cx, p) : NULL;
        if (!name) return unknown(e, "a protocol that Objective-C does not see");
        one_text(&names, "<%s>", name);
        others++;
    }
    if (errors) {
        if (others || superclass) return unknown(e, "an error with more protocols");
        return put(e, named ? "@\"NSError\"" : "@", value, 8, false, false);
    }
    const bool object = superclass || others || t->as.exist.any_object;
    put(e, "@", value, 8, object, object);
    if (!named || (!superclass && !others)) return true;
    const Dcl *cls = superclass ? ty_decl(superclass) : NULL;
    const char *name = cls ? objc_class_name(e->cx, cls) : "";
    if (!name) return unknown(e, "a class without a known name");
    one_text(e->out, "\"%s%s\"", name, others ? names.items : "");
    return true;
}

/* ---- Functions ---- */

static bool encode_function(const Encoder *e, const Ty *t, ObjcValue *value) {
    const TyFunc *f = &t->as.func;
    Encoder part = *e;
    ObjcValue ignored;
    if (f->rep == TY_REP_C) return put(e, "^?", value, 8, false, true);
    const bool block = f->rep == TY_REP_BLOCK;
    put(e, "@?", value, 8, block, block);
    if (e->form != OBJC_FULL) return true;
    if (f->async || f->thrown) return unknown(e, "a block that throws or suspends");
    part.part = true;
    one_text(e->out, "<");
    if (!encode(&part, f->result, &ignored)) return false;
    one_text(e->out, "@?");
    for (uint32_t i = 0; i < f->param_count; i++) {
        if (f->params[i].variadic || f->params[i].own == TY_OWN_INOUT) return unknown(e, "such a block parameter");
        if (!encode(&part, f->params[i].type, &ignored)) return false;
    }
    one_text(e->out, ">");
    return true;
}

/* ---- Pointers ---- */

static bool is_typed_pointer(OneCx *cx, const Dcl *d) {
    return dcl_is_known(cx, d, DCL_K_UNSAFE_POINTER) || dcl_is_known(cx, d, DCL_K_UNSAFE_MUTABLE_POINTER) ||
           dcl_is_known(cx, d, DCL_K_AUTORELEASING_POINTER);
}

static bool is_raw_pointer(OneCx *cx, const Dcl *d) {
    return dcl_is_known(cx, d, DCL_K_OPAQUE_POINTER) || dcl_is_known(cx, d, DCL_K_UNSAFE_RAW_POINTER) ||
           dcl_is_known(cx, d, DCL_K_UNSAFE_MUTABLE_RAW_POINTER);
}

/* `const` is written once, in front of all pointers, and speaks of what the last of them points to. */
static bool points_to_const(OneCx *cx, const Ty *t) {
    bool constant = false;
    for (;;) {
        const Ty *wrapped = ty_wrapped(cx, t);
        if (wrapped) t = wrapped;
        if (ty_is(t, TY_FUNC) && t->as.func.rep == TY_REP_C) return false;      /* one more pointer, to code */
        const Dcl *d = ty_is(t, TY_NOMINAL) ? t->as.nominal.decl : NULL;
        if (!d) return constant;
        if (!is_typed_pointer(cx, d) || t->as.nominal.arg_count != 1) return constant && !is_raw_pointer(cx, d);
        constant = dcl_is_known(cx, d, DCL_K_UNSAFE_POINTER);
        t = t->as.nominal.args[0];
    }
}

static bool encode_pointer(const Encoder *e, const Ty *t, ObjcValue *value) {
    OneText inner = {.arena = e->cx->arena};
    Encoder pointee = *e;
    ObjcValue ignored;
    if (t->as.nominal.arg_count != 1) return unknown(e, "a pointer to a type that is not known");
    pointee.out = &inner;
    pointee.form = OBJC_SHORT;
    pointee.part = true;
    pointee.pointers++;
    if (!encode(&pointee, t->as.nominal.args[0], &ignored)) return false;
    if (!e->part && points_to_const(e->cx, t)) one_text(e->out, "r");
    /* A char has a letter of its own for pointers to it. */
    if (!strcmp(inner.items, "c") || !strcmp(inner.items, "C")) one_text(e->out, "*");
    else one_text(e->out, "^%s", inner.items);
    *value = (ObjcValue){.size = 8, .same = true};
    return true;
}

/* ---- Structs and enums ---- */

static const Ty *associated(OneCx *cx, const Ty *t, DclKnown protocol, const char *name) {
    const Dcl *proto = dcl_known(cx, protocol);
    const Conf *conf;
    DclList found;
    if (!proto || ty_conforms(cx, t, proto, NULL, &conf) != TY_YES || !dcl_lookup(cx, proto, sv_from_cstr(name), &found)) {
        return NULL;
    }
    for (uint32_t i = 0; i < found.count; i++) {
        if (found.items[i]->kind != DCL_ASSOC) continue;
        const Ty *is = ty_witness_type(cx, conf, found.items[i], NULL);
        return ty_known(is) ? is : NULL;
    }
    return NULL;
}

const Ty *objc_bridged(OneCx *cx, const Ty *t) { return associated(cx, t, DCL_K_OBJC_BRIDGEABLE, "_ObjectiveCType"); }
const Ty *objc_raw_value(OneCx *cx, const Ty *t) { return associated(cx, t, DCL_K_RAW_REPRESENTABLE, "RawValue"); }

static const char *scalar(OneCx *cx, const Dcl *d, uint32_t *size) {
    static const struct { DclKnown which; char text[3]; uint8_t size; } known[] = {
        {DCL_K_INT, "q", 8}, {DCL_K_UINT, "Q", 8}, {DCL_K_BOOL, "B", 1}, {DCL_K_DOUBLE, "d", 8}, {DCL_K_CGFLOAT, "d", 8},
        {DCL_K_FLOAT, "f", 4}, {DCL_K_INT8, "c", 1}, {DCL_K_UINT8, "C", 1}, {DCL_K_INT16, "s", 2}, {DCL_K_UINT16, "S", 2},
        {DCL_K_INT32, "i", 4}, {DCL_K_UINT32, "I", 4}, {DCL_K_INT64, "q", 8}, {DCL_K_UINT64, "Q", 8},
        {DCL_K_OBJC_BOOL, "B", 1}, {DCL_K_SELECTOR, ":", 8}, {DCL_K_OPAQUE_POINTER, "^v", 8}, {DCL_K_NSZONE, "^v", 8},
        {DCL_K_UNSAFE_RAW_POINTER, "^v", 8}, {DCL_K_UNSAFE_MUTABLE_RAW_POINTER, "^v", 8},
    };
    for (size_t i = 0; i < sizeof(known) / sizeof(*known); i++) {
        if (dcl_is_known(cx, d, known[i].which)) { *size = known[i].size; return known[i].text; }
    }
    return NULL;
}

static bool encode_raw(const Encoder *e, const Ty *t, bool object_too, ObjcValue *value) {
    const Dcl *d = t->as.nominal.decl;
    /* An @objc enum has to state its raw type first. */
    const Ty *raw = d->kind == DCL_ENUM && d->ast && d->ast->as.type_decl.inherit_count
                        ? dcl_resolve(e->cx, d->ast->as.type_decl.inherits[0], d)
                        : associated(e->cx, t, DCL_K_RAW_REPRESENTABLE, "RawValue");
    if (!raw || raw == t) return unknown(e, "an enum without a known raw type");
    if (!encode(e, raw, value)) return false;
    if (value->object && !object_too) return unknown(e, "an enum of objects");
    value->same = true;
    return true;
}

#ifdef REC_HAS_SDK_IMAGE
static bool put_struct(const Encoder *e, const struct SdkForeign *f, ObjcValue *value) {
    const char *fields = strchr(f->encoding, '=');
    if (e->pointers < 2 || !fields) return put(e, f->encoding, value, f->size, false, true);
    const char *name = one_printf(e->cx->arena, "%.*s%c", (int)(fields - f->encoding), f->encoding,
                                  f->encoding[0] == '(' ? ')' : '}');
    return put(e, name, value, f->size, false, true);
}

/* A type of a C header. *done false: it is no type that is held in a way of its own. */
static bool encode_header_type(const Encoder *e, const Ty *t, ObjcValue *value, bool *done) {
    const struct SdkForeign *f = dcl_foreign(e->cx, t->as.nominal.decl);
    *done = true;
    if (f) switch (f->kind) {
        case SDK_FOREIGN_CF_CLASS:
            if (!f->encoding || !*f->encoding) return unknown(e, "a type of a C header");
            if (e->pointers) return unknown(e, "a pointer to a reference of a C header");
            return put(e, f->encoding, value, 8, true, true);
        case SDK_FOREIGN_STRUCT: case SDK_FOREIGN_UNION:
            if (!f->encoding || !*f->encoding || !f->size) return unknown(e, "a type of a C header");
            return put_struct(e, f, value);
        case SDK_FOREIGN_ENUM: case SDK_FOREIGN_OPTION_SET: return encode_raw(e, t, false, value);
        case SDK_FOREIGN_NEWTYPE: return encode_raw(e, t, true, value);
        default: break;
    }
    *done = false;
    return true;
}
#endif

static bool encode_nominal(const Encoder *e, const Ty *t, ObjcValue *value) {
    OneCx *cx = e->cx;
    const Dcl *d = t->as.nominal.decl;
#ifdef REC_HAS_SDK_IMAGE
    bool done;
    if (!encode_header_type(e, t, value, &done) || done) return done;
#else
    if (dcl_foreign(cx, d)) return unknown(e, "a type of a C header");
#endif
    if (d->kind == DCL_CLASS || d->kind == DCL_ACTOR) {
        *value = (ObjcValue){.size = 8, .object = true, .same = true};
        return put_class(e, d);
    }
    uint32_t size = 0;
    const char *text = d->kind == DCL_STRUCT ? scalar(cx, d, &size) : NULL;
    if (text) return put(e, text, value, size, false, true);
    if (is_typed_pointer(cx, d)) return encode_pointer(e, t, value);
    if (dcl_is_known(cx, d, DCL_K_UNMANAGED) && t->as.nominal.arg_count == 1) {       /* the text of the object, not counted */
        if (!encode(e, t->as.nominal.args[0], value)) return false;
        *value = (ObjcValue){.size = 8, .same = true};
        return true;
    }
    if (d->kind == DCL_ENUM && (d->flags & DCL_F_OBJC)) return encode_raw(e, t, false, value);
    const Ty *bridged = associated(cx, t, DCL_K_OBJC_BRIDGEABLE, "_ObjectiveCType");
    const Dcl *cls = ty_decl(bridged);
    if (!cls || cls->kind != DCL_CLASS) return unknown(e, "a type without a counterpart in Objective-C");
    *value = (ObjcValue){.size = 8};
    return put_class(e, cls);
}

static bool encode(const Encoder *e, const Ty *t, ObjcValue *value) {
    *value = (ObjcValue){0};
    if (!ty_known(t)) return unknown(e, "a type that is not known");
    if (ty_is_void(t)) return put(e, "v", value, 0, false, true);
    const Ty *wrapped = ty_wrapped(e->cx, t);
    if (wrapped) t = wrapped;
    switch (t->kind) {
        case TY_NOMINAL: return encode_nominal(e, t, value);
        case TY_EXIST: return encode_existential(e, t, value);
        case TY_FUNC: return encode_function(e, t, value);
        case TY_METATYPE: case TY_EXIST_META: return put(e, "#", value, 8, false, false);
        case TY_SELF: return put(e, "@", value, 8, true, true);
        case TY_PARAM:
            if (!e->has_self || t->as.param.depth || t->as.param.index) return unknown(e, "a generic parameter");
            return put(e, "@", value, 8, true, true);
        case TY_REF: return encode(e, t->as.ref.type, value);
        default: return unknown(e, "such a type");
    }
}

bool objc_encode(OneCx *cx, const Dcl *of, const Ty *t, ObjcForm form, OneText *out, ObjcValue *value) {
    const Encoder e = {.cx = cx, .loc = of ? of->loc : one_no_loc(), .out = out, .form = form,
                       .has_self = of && of->parent && of->parent->kind == DCL_PROTOCOL};
    return encode(&e, t, value);
}

bool objc_indexed_by_number(OneCx *cx, const Ty *index, bool *by_number) {
    uint32_t size;
    const Dcl *d = ty_decl(index);
    const char *text = d && d->kind == DCL_STRUCT ? scalar(cx, d, &size) : NULL;
    if (text) {
        *by_number = true;
        return strchr("qQiIsScC", text[0]) != NULL;
    }
    *by_number = false;
    if (ty_is(index, TY_EXIST) || (d && (d->kind == DCL_CLASS || d->kind == DCL_ACTOR))) return true;
    return d && d->kind == DCL_STRUCT && associated(cx, index, DCL_K_OBJC_BRIDGEABLE, "_ObjectiveCType");
}

/* ---- Methods: result, size of all arguments, then each argument with its offset ---- */

typedef struct Signature {
    ONE_VEC(const char *) texts;
    ONE_VEC(uint32_t) sizes;
    const char *result;
} Signature;

static void add_argument(OneCx *cx, Signature *s, const char *text, uint32_t size) {
    *ONE_PUSH(cx->arena, &s->texts) = text;
    /* Small numbers take the room of an int; a struct takes its own. */
    *ONE_PUSH(cx->arena, &s->sizes) = size < 4 && text[0] != '{' && text[0] != '(' ? 4 : size;
}

static const char *signature_text(OneCx *cx, const Signature *s) {
    OneText t = {.arena = cx->arena};
    uint32_t offset = 16, total = 16;
    for (uint32_t i = 0; i < s->sizes.count; i++) total += s->sizes.items[i];
    one_text(&t, "%s%u@0:8", s->result, total);
    for (uint32_t i = 0; i < s->sizes.count; i++) {
        one_text(&t, "%s%u", s->texts.items[i], offset);
        offset += s->sizes.items[i];
    }
    return t.items;
}

static const char *encoded(OneCx *cx, const Dcl *of, const Ty *t, bool extended, uint32_t *size) {
    OneText text = {.arena = cx->arena};
    ObjcValue value;
    if (!objc_encode(cx, of, t, extended ? OBJC_FULL : OBJC_SHORT, &text, &value)) return NULL;
    *size = value.size;
    return text.items;
}

/* The block that takes the place of the result of an async method: its values, then the error. */
static const char *handler_text(OneCx *cx, const Dcl *f, const Ty *result, bool throws) {
    OneText t = {.arena = cx->arena};
    ObjcValue value;
    one_text(&t, "@?<v@?");
    if (ty_is(result, TY_TUPLE)) {
        for (uint32_t i = 0; i < result->as.tuple.count; i++) {
            if (!objc_encode(cx, f, result->as.tuple.elems[i].type, OBJC_FULL, &t, &value)) return NULL;
        }
    } else if (!objc_encode(cx, f, result, OBJC_FULL, &t, &value)) return NULL;
    one_text(&t, "%s>", throws ? "@\"NSError\"" : "");
    return t.items;
}

static bool function_signature(OneCx *cx, const Dcl *f, bool in_protocol, bool extended, Signature *s) {
    const DclParam *params;
    uint32_t count, size;
    const Ty *type = dcl_type(cx, f);
    if (!ty_is(type, TY_FUNC) || !dcl_params(cx, f, &params, &count)) {
        return rec_objc_refuse(cx, ONE_WHY_UNKNOWN, f->loc, "the type of a method is not known");
    }
    const Ty *result = type->as.func.result;
    const bool async = (f->flags & DCL_F_ASYNC) != 0, throws = (f->flags & DCL_F_THROWS) != 0;
    if (f->kind == DCL_INIT) s->result = "@";
    else if (async) s->result = "v";
    else if (throws && ty_is_void(result)) s->result = "B";
    else if (!(s->result = encoded(cx, f, result, extended, &size))) return false;
    if (objc_takes_nothing(f, params, count)) count = 0;
    uint32_t added = UINT32_MAX;
    if ((async || throws) && !objc_added_place(cx, f, &added)) {
        return rec_objc_refuse(cx, ONE_WHY_UNKNOWN, f->loc, "the place of an added parameter is not known");
    }
    /* In a class the blocks of an async method have their signature even in the short form. */
    const bool full = extended || (async && !in_protocol);
    for (uint32_t i = 0; i <= count; i++) {
        if (i == added) {
            const char *text = !async ? "^@" : full ? handler_text(cx, f, result, throws) : "@?";
            if (!text) return false;
            add_argument(cx, s, text, 8);
        }
        if (i == count) break;
        if (params[i].variadic || params[i].own == TY_OWN_INOUT) {
            return rec_objc_refuse(cx, ONE_WHY_UNSUPPORTED, f->loc, "Objective-C has no such parameter");
        }
        const Ty *wrapped = ty_wrapped(cx, params[i].type);
        const bool block = ty_is(wrapped ? wrapped : params[i].type, TY_FUNC);
        const char *text = encoded(cx, f, params[i].type, extended || (full && block), &size);
        if (!text) return false;
        add_argument(cx, s, text, size);
    }
    return true;
}

static bool accessor_signature(OneCx *cx, const Dcl *f, bool extended, Signature *s) {
    const Ty *type = dcl_type(cx, f->parent);
    if (f->parent->kind == DCL_SUBSCRIPT && ty_is(type, TY_FUNC)) type = type->as.func.result;
    uint32_t size;
    const char *value = encoded(cx, f->parent, type, extended, &size);
    if (!value) return false;
    s->result = f->acc == DCL_GET ? value : "v";
    if (f->acc != DCL_GET) add_argument(cx, s, value, size);
    if (f->parent->kind != DCL_SUBSCRIPT) return true;
    const DclParam *params;
    uint32_t count;
    if (!dcl_params(cx, f->parent, &params, &count)) {
        return rec_objc_refuse(cx, ONE_WHY_UNKNOWN, f->parent->loc, "the index of a subscript is not known");
    }
    for (uint32_t i = 0; i < count; i++) {
        const char *index = encoded(cx, f->parent, params[i].type, extended, &size);
        if (!index) return false;
        add_argument(cx, s, index, size);
    }
    return true;
}

static const char *method_text(OneCx *cx, const Dcl *f, bool in_protocol, bool extended) {
    Signature s = {0};
    const bool known = f->kind == DCL_ACCESSOR ? accessor_signature(cx, f, extended, &s)
                                               : function_signature(cx, f, in_protocol, extended, &s);
    return known ? signature_text(cx, &s) : NULL;
}

bool objc_method_types(OneCx *cx, const Dcl *f, bool in_protocol, const char **types, const char **extended) {
    if (!(*types = method_text(cx, f, in_protocol, false))) return false;
    return !extended || (*extended = method_text(cx, f, in_protocol, true)) != NULL;
}

/* ---- Properties ---- */

const char *objc_property_attributes(OneCx *cx, const Dcl *var) {
    DclStorage storage;
    ObjcValue value;
    OneText t = {.arena = cx->arena};
    const Ty *type = dcl_type(cx, var);
    if (!dcl_storage(cx, var, &storage)) {
        rec_objc_refuse(cx, ONE_WHY_UNKNOWN, var->loc, "how a property is stored is not known");
        return NULL;
    }
    one_text(&t, "T");
    if (!objc_encode(cx, var, type, OBJC_NAMED, &t, &value)) return NULL;
    one_text(&t, ",N");
    if (objc_attribute(cx, var, "NSManaged")) one_text(&t, ",D");
    if (!storage.settable) one_text(&t, ",R");
    else if (storage.is_ref) one_text(&t, ",W");
    else if (objc_attribute(cx, var, "NSCopying") || (t.items[1] == '@' && !value.object)) one_text(&t, ",C");
    else if (value.object) one_text(&t, ",&");
    if (storage.stored && value.same && !(var->flags & (DCL_F_LAZY | DCL_F_STATIC))) {
        one_text(&t, ",V%.*s", (int)var->name.len, var->name.ptr);
    }
    return t.items;
}

bool objc_type_text(OneCx *cx, OneText *out, const Ty *lowered) {
    ObjcValue ignored;
    return objc_encode(cx, NULL, lowered, OBJC_FULL, out, &ignored);
}
