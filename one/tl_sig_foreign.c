/*
 * tl_sig_foreign.c: signatures of C functions, blocks, Objective-C methods and the thunks that make Swift methods look
 * like them.
 *
 * Types are bridged: String is an NSString there, a closure a block, Any an object. Arguments are not retained for the
 * callee, results come autoreleased unless the name of the method or a word in the header says otherwise.
 */
#include "one_abi.h"
#include "dcl_lists.h"
#include "rec_objc.h"
#include "tl_priv.h"

#include "sdk_image.h"
#include "sym_rt.h"

#include <string.h>

/* An object that the callee neither gets nor may rely on longer than the call. IrConv has no word for it yet; the caller
 * keeps it alive in any case, so `guaranteed` is true as well. */
#define TL_IN_UNOWNED IR_IN_GUARANTEED

/* ---- What a header says ---- */

typedef struct Header {
    bool known;                        /* the declaration is from a header */
    bool retained, consumes_self, factory;
    bool handler_flag_bool, handler_flag_true, handler_flag_narg, handler_err_first, handler_unsupported;
    bool has_error_param;
    uint32_t handler_flag_at;          /* 0-based index of BOOL flag inside completion block */
    const char *selector;              /* NULL for functions */
    const char *encoding;              /* ObjC method encoding; NULL if unknown */
} Header;

/* Under ARC an attribute that hands the result over is a part of the function's type and no longer of its declaration, so
 * the flag of the image does not have it. It stands behind the function's own parameters: those of a block that the
 * function returns come later, as in void (^(long) __attribute__((ns_returns_retained)))(void). */
static bool type_gives_object(const char *type) {
    static const char attribute[] = " __attribute__((", word[] = "ns_returns_retained))";
    const char *p = type ? strchr(type, '(') : NULL;
    while (p && (p[1] == '^' || p[1] == '*')) p = strchr(p + 1, '(');
    if (!p) return false;
    uint32_t depth = 0;
    do depth += *p == '(' ? 1 : *p == ')' ? UINT32_MAX : 0; while (*p++ && depth);
    while (!strncmp(p, attribute, sizeof attribute - 1)) {
        p += sizeof attribute - 1;
        if (!strncmp(p, word, sizeof word - 1)) return true;
        const char *end = strstr(p, "))");
        if (!end) return false;
        p = end + 2;
    }
    return false;
}

static bool read_header(OneCx *cx, const Dcl *d, Header *out) {
    *out = (Header){0};
    const Dcl *entity = d->kind == DCL_ACCESSOR ? d->parent : d;
    const struct SdkForeign *f = dcl_foreign(cx, entity);
    if (!f) return true;
    out->known = true;
    out->retained = (f->flags & SDK_FOREIGN_RETAINED) || (f->kind == SDK_FOREIGN_FUNCTION && type_gives_object(f->c_type));
    out->consumes_self = (f->flags & SDK_FOREIGN_CONSUMES_SELF) != 0;
    out->factory = (f->flags & SDK_FOREIGN_FACTORY) != 0;
    out->handler_flag_bool = (f->flags & SDK_FOREIGN_HANDLER_FLAG_BOOL) != 0;
    out->handler_flag_true = (f->flags & SDK_FOREIGN_HANDLER_FLAG_TRUE) != 0;
    out->handler_flag_narg = (f->flags & SDK_FOREIGN_HANDLER_FLAG_NARG) != 0;
    out->handler_err_first = (f->flags & SDK_FOREIGN_HANDLER_ERR_FIRST) != 0;
    out->handler_unsupported = (f->flags & SDK_FOREIGN_HANDLER_UNSUPPORTED) != 0;
    out->has_error_param = (f->flags & SDK_FOREIGN_ERROR_PARAM) != 0;
    out->handler_flag_at = (out->handler_flag_bool && !out->has_error_param) ? f->error_param : 0u;
    out->selector = f->selector;
    out->encoding = f->encoding;
    return !(f->flags & SDK_FOREIGN_UNPROTOTYPED_CALL);
}

/* ---- C functions that a header names into a type ---- */

/* The parameters of `struct R (int, struct P)` one after the other; `*p` stands in front of one. */
static StrView next_parameter(const char **p) {
    const char *start = *p, *end = start;
    uint32_t depth = 0;
    for (; *end && (depth || (*end != ',' && *end != ')')); end++) {
        if (*end == '(' || *end == '[') depth++;
        if (*end == ')' || *end == ']') depth--;
    }
    *p = *end == ',' ? end + 1 : end;
    while (**p == ' ') ++*p;
    return sv_make(start, (uint32_t)(end - start));
}

static StrView without_const(StrView t) {
    static const char word[] = "const ";
    const uint32_t n = sizeof word - 1;
    return t.len > n && !memcmp(t.ptr, word, n) ? sv_make(t.ptr + n, t.len - n) : t;
}

bool tl_c_self(OneCx *cx, const Dcl *d, uint32_t *at) {
    const Dcl *entity = d->kind == DCL_ACCESSOR ? d->parent : d, *type = dcl_nominal(cx, entity);
    const struct SdkForeign *f = dcl_foreign(cx, entity), *self = type ? dcl_foreign(cx, type) : NULL;
    *at = UINT32_MAX;
    if (!f || f->kind != SDK_FOREIGN_FUNCTION || !type) return true;
    const bool sets = d->kind == DCL_ACCESSOR && d->acc != DCL_GET;
    if (sets && (d->acc != DCL_SET || !f->setter || !*f->setter)) {
        return dcl_unknown(cx, d, "the C function that sets a property is not in the image");
    }
    if (f->flags & SDK_FOREIGN_SELF_PARAM) {
        *at = sets ? f->bits : f->offset;
        return true;
    }
    if (sets) return dcl_unknown(cx, d, "which parameter of a C function is self is not in the image");
    if (entity->kind == DCL_INIT || (entity->flags & DCL_F_STATIC)) return true;
    /* An image without that fact: self is the one parameter that has the type. An object is a pointer to its class. */
    const char *p = f->c_type ? strchr(f->c_type, '(') : NULL, *whole = self ? self->c_type : NULL;
    if (self && self->kind == SDK_FOREIGN_OBJC_CLASS && self->c_name && *self->c_name) whole = one_printf(cx->scratch, "%s *", self->c_name);
    if (!p || p[1] == '*' || p[1] == '^' || !whole || !*whole) {
        return dcl_unknown(cx, d, "the parameters of a C function that is a member of a type are not known");
    }
    const StrView own = without_const(sv_from_cstr(whole));
    uint32_t found = 0, i = 0;
    for (p++; *p && *p != ')'; i++) {
        if (!sv_eq(without_const(next_parameter(&p)), own)) continue;
        *at = i;
        found++;
    }
    return found == 1 || dcl_unknown(cx, d, "which parameter of a C function is self is not in the image");
}

/* ---- Bridging a type ---- */

typedef struct Bridge {
    OneCx *cx;
    const GenSig *sig;
    bool cocoa_bool;                   /* Bool is BOOL; else it is C's bool */
    bool imported;                     /* a header promises, but nobody checks, that a result is not nil */
} Bridge;

static const Ty *bridged(const Bridge *b, const Ty *t);

static const Ty *known_type(OneCx *cx, DclKnown which) {
    const Dcl *d = dcl_known(cx, which);
    return d ? ty_nominal(cx, d, NULL, 0) : ty_unknown(cx);
}

static const Ty *any_object(OneCx *cx) { return ty_exist(cx, NULL, 0, NULL, true, NULL, 0); }

/* Types that C has itself, although some of them also bridge to an object. */
static bool is_c_scalar(OneCx *cx, const Dcl *d) {
    static const DclKnown scalars[] = {
        DCL_K_INT, DCL_K_UINT, DCL_K_INT8, DCL_K_UINT8, DCL_K_INT16, DCL_K_UINT16, DCL_K_INT32, DCL_K_UINT32,
        DCL_K_INT64, DCL_K_UINT64, DCL_K_BOOL, DCL_K_FLOAT, DCL_K_DOUBLE, DCL_K_CGFLOAT, DCL_K_SELECTOR,
        DCL_K_OBJC_BOOL, DCL_K_NEVER, DCL_K_OPAQUE_POINTER, DCL_K_UNSAFE_POINTER, DCL_K_UNSAFE_MUTABLE_POINTER,
        DCL_K_UNSAFE_RAW_POINTER, DCL_K_UNSAFE_MUTABLE_RAW_POINTER, DCL_K_AUTORELEASING_POINTER,
    };
    for (size_t i = 0; i < sizeof scalars / sizeof *scalars; i++) if (dcl_is_known(cx, d, scalars[i])) return true;
    return false;
}

/* The object type of `T: _ObjectiveCBridgeable`. TY_NO: it has none. */
static TyAnswer object_type(const Bridge *b, const Ty *t, const Ty **out) {
    OneCx *cx = b->cx;
    const Dcl *proto = dcl_known(cx, DCL_K_OBJC_BRIDGEABLE), *to_object = dcl_known(cx, DCL_K_BRIDGE_TO_OBJC);
    if (!proto || !to_object) return TY_CANNOT_TELL;
    const Conf *conf = NULL;
    TyAnswer answer = ty_conforms(cx, t, proto, b->sig, &conf);
    if (answer != TY_YES) return answer;
    const Ty *f = dcl_type(cx, to_object);
    const Ty *result = ty_is(f, TY_FUNC) ? f->as.func.result : NULL;
    if (!ty_is(result, TY_ASSOC)) return TY_CANNOT_TELL;
    *out = ty_witness_type(cx, conf, result->as.assoc.assoc, b->sig);
    return ty_known(*out) ? TY_YES : TY_CANNOT_TELL;
}

static const Ty *bridged_value_type(const Bridge *b, const Ty *t) {
    OneCx *cx = b->cx;
    const Dcl *d = t->as.nominal.decl;
    if (d->kind == DCL_CLASS || d->kind == DCL_ACTOR) return t;
    if (b->cocoa_bool && dcl_is_known(cx, d, DCL_K_BOOL)) return known_type(cx, DCL_K_OBJC_BOOL);
    if (is_c_scalar(cx, d) || dcl_foreign(cx, d) || (d->kind == DCL_ENUM && (d->flags & DCL_F_OBJC))) return t;
    const Ty *object = NULL;
    TyAnswer answer = object_type(b, t, &object);
    if (answer == TY_YES) return object;
    TlClass k = tl_class(cx, t, b->sig);
    return answer == TY_NO && k.known && k.trivial ? t : ty_unknown(cx);
}

static bool is_any(const Ty *t) {
    if (t->as.exist.superclass || t->as.exist.any_object || t->as.exist.inverses) return false;
    for (uint32_t i = 0; i < t->as.exist.proto_count; i++) {
        if (!(t->as.exist.protos[i]->flags & DCL_F_MARKER)) return false;
    }
    return true;
}

static const Ty *bridged_exist(const Bridge *b, const Ty *t) {
    if (is_any(t)) return any_object(b->cx);
    if (tl_is_error_box(b->cx, t)) return known_type(b->cx, DCL_K_NSERROR);
    return t->as.exist.any_object || t->as.exist.superclass ? t : ty_unknown(b->cx);
}

static const IrSig *foreign_value(const Bridge *b, const Ty *func, IrRep rep);

static const Ty *bridged_function(const Bridge *b, const Ty *t) {
    TyRep rep = t->as.func.rep;
    Bridge inner = *b;
    if (rep != TY_REP_THICK) inner.cocoa_bool = false;      /* written as a block or C function: with C's own types */
    const IrSig *sig = foreign_value(&inner, t, rep == TY_REP_C ? IR_REP_C : IR_REP_BLOCK);
    return sig ? ty_lfunc(b->cx, sig) : ty_unknown(b->cx);
}

static bool is_object_metatype(const Bridge *b, const Ty *instance) {
    if (ty_is(instance, TY_EXIST)) return instance->as.exist.any_object || instance->as.exist.superclass;
    return ty_is_class(b->cx, instance, b->sig);
}

static const Ty *bridged(const Bridge *b, const Ty *t) {
    OneCx *cx = b->cx;
    if (!ty_known(t)) return ty_unknown(cx);
    const Ty *wrapped = ty_wrapped(cx, t);
    if (wrapped) {
        const Ty *inner = bridged(b, wrapped);
        return ty_known(inner) ? ty_optional(cx, inner) : inner;
    }
    switch (t->kind) {
    case TY_NOMINAL: return bridged_value_type(b, t);
    case TY_EXIST: return bridged_exist(b, t);
    case TY_FUNC: return bridged_function(b, t);
    case TY_METATYPE:
    case TY_EXIST_META:
        return is_object_metatype(b, t->as.inner) ? ty_metatype_as(cx, t, TY_META_OBJC) : ty_unknown(cx);
    case TY_PARAM:
    case TY_ASSOC: return ty_is_class(cx, t, b->sig) ? t : ty_unknown(cx);
    default: return ty_unknown(cx);
    }
}

/* A header may call a string or an array nonnull and still give nil, which then is the empty one: for what turns into a
 * Swift value the result is Optional. Objects, errors and blocks are taken by their word. */
static const Ty *bridged_result(const Bridge *b, const Ty *t) {
    const Ty *r = bridged(b, t);
    bool changed = r != t && ty_is(t, TY_NOMINAL) && !ty_wrapped(b->cx, t) && ty_is(r, TY_NOMINAL) &&
                   r->as.nominal.decl->kind == DCL_CLASS;
    return b->imported && changed ? ty_optional(b->cx, r) : r;
}

/* ---- Slots ---- */

static bool add_object(TlBuild *build, const Bridge *b, const Ty *type, bool owned) {
    TlClass k = tl_class(b->cx, type, b->sig);
    if (!ty_known(type) || !k.known || k.address_only) return false;
    IrConv conv = k.trivial ? IR_IN_TRIVIAL : owned ? IR_IN_OWNED : TL_IN_UNOWNED;
    *ONE_PUSH(b->cx->arena, &build->params) = (IrSlotTy){.ty = type, .conv = conv};
    return true;
}

/* `trivial`: how a result comes that nobody counts. */
static bool add_result_as(TlBuild *build, const Bridge *b, const Ty *type, bool retained, IrConv trivial) {
    TlClass k = tl_class(b->cx, type, b->sig);
    if (!ty_known(type) || !k.known || k.address_only) return false;
    IrConv conv = k.trivial ? trivial : retained ? IR_OUT_OWNED : IR_OUT_AUTORELEASED;
    *ONE_PUSH(b->cx->arena, &build->results) = (IrSlotTy){.ty = type, .conv = conv};
    return true;
}

static bool add_foreign_result(TlBuild *build, const Bridge *b, const Ty *type, bool retained) {
    return add_result_as(build, b, type, retained, IR_OUT_TRIVIAL);
}

/* ---- C values in registers ---- */

/* The numbers that a record consists of: one to four floating-point numbers or vectors of the same size travel in registers
 * of their own. */
typedef struct Floats {
    AbiClass cls;
    uint32_t size, count;              /* a union has as many as its largest member */
    TyAnswer only;                     /* there is nothing else in it */
} Floats;

static void add_float(Floats *f, AbiClass cls, uint32_t size) {
    if (f->count && (f->size != size || f->cls != cls)) f->only = TY_NO;
    f->cls = cls;
    f->size = size;
    f->count++;
}

/* Another member can still settle it: one that is no such number makes it a no. */
static void not_sure(Floats *f) {
    if (f->only == TY_YES) f->only = TY_CANNOT_TELL;
}

static void count_builtin(OneCx *cx, const Ty *t, Floats *f) {
    StrView name = t->as.builtin;
    bool vector = sv_starts_with_cstr(name, "Vec");
    if (!vector && !sv_starts_with_cstr(name, "FPIEEE")) {
        f->only = TY_NO;
        return;
    }
    const TlInfo *info = tl_info(cx, t, NULL);
    uint32_t size = info->is.known && info->fixed ? info->size : 0;
    bool fits = vector ? size == 8 || size == 16 : size == 2 || size == 4 || size == 8;
    if (fits) add_float(f, vector ? ABI_VECTOR : ABI_FLOAT, size);
    else not_sure(f);
}

static void count_floats(OneCx *cx, const Ty *t, Floats *f);

static void count_members(OneCx *cx, const Ty *t, const DclList *fields, bool overlap, Floats *f) {
    uint32_t before = f->count, most = before;
    for (uint32_t i = 0; f->only != TY_NO && i < fields->count; i++) {
        if (overlap) f->count = before;
        count_floats(cx, ty_of_member(cx, t, fields->items[i], NULL), f);
        if (f->count > most) most = f->count;
    }
    f->count = most;
}

static void count_struct(OneCx *cx, const Ty *t, const Dcl *d, Floats *f) {
    if (dcl_is_known(cx, d, DCL_K_FLOAT)) {
        add_float(f, ABI_FLOAT, 4);
        return;
    }
    if (dcl_is_known(cx, d, DCL_K_DOUBLE) || dcl_is_known(cx, d, DCL_K_CGFLOAT)) {
        add_float(f, ABI_FLOAT, 8);
        return;
    }
    const struct SdkForeign *c = dcl_foreign(cx, d);
    const SymBytes *bytes;
    uint32_t count;
    DclList fields;
    if (c && c->kind == SDK_FOREIGN_UNION) {
        DclList members;
        if (!dcl_members(cx, d, &members)) { not_sure(f); return; }
        const Dcl **u = ONE_NEW_N(cx->scratch, const Dcl *, members.count + 1u);
        uint32_t n = 0;
        for (uint32_t i = 0; i < members.count; i++) {
            const Dcl *m = members.items[i];
            if (m->kind != DCL_VAR || (m->flags & DCL_F_STATIC)) continue;
            const struct SdkForeign *mf = dcl_foreign(cx, m);
            if (!mf || mf->kind != SDK_FOREIGN_FIELD) continue;
            if (mf->flags & SDK_FOREIGN_BITFIELD) { f->only = TY_NO; return; }
            u[n++] = m;
        }
        if (n) count_members(cx, t, &(DclList){u, n}, true, f);
        else if (dcl_fields(cx, d, &fields) && fields.count) count_members(cx, t, &fields, true, f);
        else not_sure(f);
    } else if (c && sym_c_bytes(cx, d, &bytes, &count)) {
        for (uint32_t i = 0; f->only != TY_NO && i < count; i++) {
            if (!bytes[i].field && !bytes[i].type) { f->only = TY_NO; return; }
            const Ty *pt = bytes[i].field ? ty_of_member(cx, t, bytes[i].field, NULL) : dcl_self_type(cx, bytes[i].type);
            count_floats(cx, pt, f);
        }
    } else if (dcl_fields(cx, d, &fields) && fields.count) {
        count_members(cx, t, &fields, false, f);
    } else if (c && c->kind == SDK_FOREIGN_STRUCT && c->size && c->align) {
        /* A C struct with fields promoted from an anonymous union has overlapping storage; check whether any member
         * is a bit field (never an HFA) and otherwise stay conservative when exact byte layout is unavailable. */
        DclList members;
        if (!dcl_members(cx, d, &members)) { not_sure(f); return; }
        bool has_bits = false, has_shared = false;
        for (uint32_t i = 0; i < members.count; i++) {
            const Dcl *m = members.items[i];
            if (m->kind != DCL_VAR || (m->flags & DCL_F_STATIC)) continue;
            const struct SdkForeign *mf = dcl_foreign(cx, m);
            if (!mf || mf->kind != SDK_FOREIGN_FIELD) continue;
            if (mf->flags & SDK_FOREIGN_BITFIELD) { has_bits = true; break; }
            DclStorage st;
            if (!dcl_storage(cx, m, &st)) { not_sure(f); return; }
            if (st.maybe_stored) has_shared = true;
        }
        if (has_bits || has_shared) { f->only = TY_NO; return; }
        not_sure(f);
    } else {
        not_sure(f);
    }
}

static void count_floats(OneCx *cx, const Ty *t, Floats *f) {
    const Dcl *d = ty_known(t) ? ty_decl(t) : NULL;
    if (!ty_known(t)) not_sure(f);
    else if (ty_is(t, TY_BUILTIN)) count_builtin(cx, t, f);
    else if (d && d->kind == DCL_STRUCT) count_struct(cx, t, d, f);
    else if (!ty_is(t, TY_TUPLE)) f->only = TY_NO;
    else for (uint32_t i = 0; f->only != TY_NO && i < t->as.tuple.count; i++) count_floats(cx, t->as.tuple.elems[i].type, f);
}

static bool is_c_record(OneCx *cx, const Ty *t) {
    const Dcl *d = ty_decl(t);
    const struct SdkForeign *f = d ? dcl_foreign(cx, d) : NULL;
    return f && (f->kind == SDK_FOREIGN_STRUCT || f->kind == SDK_FOREIGN_UNION);
}

/* 0: not known. */
static uint32_t record_size(OneCx *cx, const Ty *t) {
    const uint32_t said = dcl_foreign(cx, ty_decl(t))->size;
    const TlInfo *info = tl_info(cx, t, NULL);
    return said ? said : info->is.known && info->fixed ? info->size : 0;
}

enum { MOST_MEMBERS = 4, WIDEST_MEMBER = 16 };     /* of the platform's calling convention */

static bool record_slot(OneCx *cx, const Ty *t, AbiForeignSlot *slot) {
    const uint32_t size = record_size(cx, t);
    Floats f = {.only = TY_YES};
    slot->kind = ABI_F_RECORD;
    if (size > MOST_MEMBERS * WIDEST_MEMBER) return true;
    count_floats(cx, t, &f);
    if (f.only == TY_NO || f.count > MOST_MEMBERS) return true;
    if (f.only == TY_CANNOT_TELL || !size) return false;
    /* Bit fields and members that Swift cannot see are not among the fields, but the size tells that they are there. */
    if (size != f.count * f.size) return true;
    AbiPiece *pieces = ONE_NEW_N(cx->module->arena, AbiPiece, f.count);
    for (uint32_t i = 0; i < f.count; i++) {
        pieces[i] = (AbiPiece){.offset = i * f.size, .size = (uint8_t)f.size, .width = (uint8_t)f.size, .cls = f.cls};
    }
    slot->kind = ABI_F_HOMOGENEOUS;
    slot->members = pieces;
    slot->member_count = f.count;
    return true;
}

/* The caller extends a number of less than 32 bits, with its sign or with zeros. */
static AbiForeignKind extension_of(OneCx *cx, const Ty *t) {
    const Dcl *d = ty_decl(t);
    DclList fields;
    if (dcl_is_known(cx, d, DCL_K_INT8) || dcl_is_known(cx, d, DCL_K_INT16)) return ABI_F_SIGNED;
    if (dcl_is_known(cx, d, DCL_K_UINT8) || dcl_is_known(cx, d, DCL_K_UINT16)) return ABI_F_UNSIGNED;
    /* A typedef or a set of options that is a type of its own in Swift. */
    bool wrapper = d && d->kind == DCL_STRUCT && dcl_foreign(cx, d) && dcl_fields(cx, d, &fields) && fields.count == 1;
    return wrapper ? extension_of(cx, ty_of_member(cx, t, fields.items[0], NULL)) : ABI_F_AUTO;
}

/* An enum is a number of its raw type. NULL: not known. */
static const Ty *raw_type(OneCx *cx, const Dcl *type) {
    const Ty *raw = NULL;
    DclList found;
    if (!dcl_foreign(cx, type)) return dcl_raw_type(cx, type, &raw) ? raw : NULL;
    if (!dcl_lookup(cx, type, sv_from_cstr("rawValue"), &found)) return NULL;
    for (uint32_t i = 0; i < found.count && !raw; i++)
        if (found.items[i]->kind == DCL_VAR && !(found.items[i]->flags & DCL_F_STATIC)) raw = dcl_type(cx, found.items[i]);
    return ty_known(raw) ? raw : NULL;
}

/* False: it is not known how the value travels. */
static bool foreign_slot(OneCx *cx, const Ty *t, AbiForeignSlot *slot) {
    *slot = (AbiForeignSlot){.kind = ABI_F_AUTO};
    if (is_c_record(cx, t)) return record_slot(cx, t, slot);
    const Dcl *d = ty_decl(t);
    const SdkForeign *f = d && d->kind == DCL_ENUM ? dcl_foreign(cx, d) : NULL;
    if (f || (d && d->kind == DCL_ENUM && (d->flags & DCL_F_OBJC))) {      /* not Never */
        if (f && f->size >= 4) return true;
        if (!(t = raw_type(cx, d))) return false;
    }
    slot->kind = extension_of(cx, t);
    return true;
}

/* Nothing is added if the types say it all. */
static void add_foreign_facts(TlBuild *b) {
    OneCx *cx = b->cx;
    Arena *arena = cx->module->arena;
    AbiForeignSlot *params = ONE_NEW_N(arena, AbiForeignSlot, b->params.count ? b->params.count : 1u);
    bool any = false;
    for (uint32_t i = 0; i < b->params.count; i++) {
        if (!foreign_slot(cx, b->params.items[i].ty, &params[i])) b->ok = false;
        any |= params[i].kind != ABI_F_AUTO;
    }
    AbiForeignSlot result = {.kind = ABI_F_AUTO};
    if (b->results.count == 1 && !foreign_slot(cx, b->results.items[0].ty, &result)) b->ok = false;
    if (!any && result.kind == ABI_F_AUTO) return;
    AbiForeign *f = ONE_NEW(arena, AbiForeign);
    *f = (AbiForeign){.params = params, .result = result, .fixed_args = b->params.count};
    b->out.foreign = f;
}

static const IrSig *finish_foreign(TlBuild *b) {
    add_foreign_facts(b);
    return tl_finish(b);
}

/* ---- Blocks and C function pointers ---- */

static const IrSig *foreign_value(const Bridge *b, const Ty *func, IrRep rep) {
    const TyFunc *f = &func->as.func;
    if (f->async || f->thrown) return NULL;
    TlBuild build = {.cx = b->cx, .ok = true};
    build.out.rep = rep;
    build.out.sendable = f->sendable;
    build.out.noescape = rep == IR_REP_BLOCK && !f->escaping;
    for (uint32_t i = 0; i < f->param_count; i++) {
        const TyParam *p = &f->params[i];
        if (p->variadic || p->own == TY_OWN_INOUT) return NULL;
        if (!add_object(&build, b, bridged(b, p->type), p->own == TY_OWN_CONSUMING)) return NULL;
    }
    if (!ty_is_void(f->result) && !add_foreign_result(&build, b, bridged_result(b, f->result), false)) return NULL;
    return finish_foreign(&build);
}

const IrSig *tl_foreign_value(OneCx *cx, const Ty *func, const GenSig *sig, IrRep rep) {
    const Bridge b = {cx, sig, false, false};
    return foreign_value(&b, func, rep);
}

/* ---- Names that say who owns the result ---- */

/* `newItem`, `_copy`, `mutableCopyWithZone:` and `allocX` give an object to keep; `newest` does not. */
static bool name_gives_object(StrView selector) {
    static const char *const families[] = {"alloc", "copy", "mutableCopy", "new"};
    while (selector.len && *selector.ptr == '_') {
        selector.ptr++;
        selector.len--;
    }
    for (size_t i = 0; i < sizeof families / sizeof *families; i++) {
        if (!sv_starts_with_cstr(selector, families[i])) continue;
        uint32_t length = sv_from_cstr(families[i]).len;
        if (selector.len == length || selector.ptr[length] < 'a' || selector.ptr[length] > 'z') return true;
    }
    return false;
}

/* ---- Functions and methods ---- */

typedef struct Method {
    OneCx *cx;
    const Dcl *d;
    TlEntry entry;
    TlShape shape;
    Header header;
    Bridge bridge;
    bool is_member, is_init;
    bool is_c;                         /* a C function, also one that a header names into a type */
    uint32_t c_self;                   /* where that has self; UINT32_MAX: nowhere */
    TlBuild build;
} Method;

static bool add_error_pointer(Method *m) {
    OneCx *cx = m->cx;
    const Dcl *pointer = dcl_known(cx, DCL_K_AUTORELEASING_POINTER);
    if (!pointer) return false;
    const Ty *error = known_type(cx, DCL_K_NSERROR);
    if (!ty_known(error)) return false;
    error = ty_optional(cx, error);
    return add_object(&m->build, &m->bridge, ty_optional(cx, ty_nominal(cx, pointer, &error, 1)), false);
}

/* Objects are Optional in a call that can fail. */
static const Ty *object_or_nil(OneCx *cx, const Ty *t, const GenSig *sig) {
    if (!ty_known(t) || ty_wrapped(cx, t) || tl_class(cx, t, sig).trivial) return t;
    return ty_optional(cx, t);
}

/* `async` is a block that gets the results, and an error if there can be one. */
static bool add_handler(Method *m) {
    OneCx *cx = m->cx;
    if (m->header.handler_unsupported) {
        return dcl_unknown(cx, m->d, "an async completion handler error convention is not supported");
    }
    if (m->header.has_error_param) {
        return dcl_unknown(cx, m->d, "an async method that also takes an NSError** parameter is not supported");
    }
    if (m->header.encoding && *m->header.encoding) {
        const char *e = m->header.encoding;
        if (e[strspn(e, "rnNoORVAj")] != 'v') {
            return dcl_unknown(cx, m->d, "an async method with a non-void Objective-C return type is not supported");
        }
    }
    Bridge b = m->bridge;
    b.cocoa_bool = b.imported = false;
    TlBuild block = {.cx = cx, .ok = true};
    block.out.rep = IR_REP_BLOCK;
    block.out.sendable = m->header.known;
    const Ty *result = m->shape.result;
    TyElem one = {.type = result};
    const bool is_void = !result || ty_is_void(result);
    const TyElem *elems = is_void ? NULL : ty_is(result, TY_TUPLE) ? result->as.tuple.elems : &one;
    uint32_t count = is_void ? 0u : ty_is(result, TY_TUPLE) ? result->as.tuple.count : 1u;
    const bool has_err = m->shape.thrown != NULL;
    /* Older Format-6 images set HANDLER_FLAG_BOOL for swift_async_error(..., 0) on Bool-returning methods;
     * without FLAG_NARG, only honor it for Void results (matching the original 2-arg fix). */
    const bool has_flag = has_err && m->header.handler_flag_bool && (m->header.handler_flag_narg || is_void);
    const uint32_t total = count + (has_err ? 1u : 0u) + (has_flag ? 1u : 0u);
    const uint32_t err_at = has_err ? (m->header.handler_err_first ? 0u : total - 1u) : UINT32_MAX;
    const uint32_t flag_at = has_flag ? m->header.handler_flag_at : UINT32_MAX;
    if (has_flag && (flag_at >= total || flag_at == err_at)) {
        return dcl_unknown(cx, m->d, "the completion handler flag parameter index is out of range");
    }
    uint32_t ri = 0;
    for (uint32_t i = 0; i < total; i++) {
        if (has_err && i == err_at) {
            const Ty *error = known_type(cx, DCL_K_NSERROR);
            if (!ty_known(error) || !add_object(&block, &b, ty_optional(cx, error), false)) return false;
        } else if (has_flag && i == flag_at) {
            Bridge flag_b = m->bridge;
            flag_b.cocoa_bool = true;
            flag_b.imported = false;
            const Ty *bty = known_type(cx, DCL_K_BOOL);
            if (!ty_known(bty) || !add_object(&block, &flag_b, bty, false)) return false;
        } else {
            const Ty *t = bridged(&b, elems[ri++].type);
            if (has_err) t = object_or_nil(cx, t, b.sig);
            if (!add_object(&block, &b, t, false)) return false;
        }
    }
    if (ri != count) return false;
    const IrSig *sig = finish_foreign(&block);
    return sig && add_object(&m->build, &m->bridge, ty_lfunc(cx, sig), false);
}

/* The parameters of C one after the other; self, which Swift has at the end, can stand among them. */
static bool add_c_arguments(Method *m) {
    const uint32_t count = m->shape.params.count, own = m->c_self != UINT32_MAX;
    const bool has_self = m->shape.rep == IR_REP_METHOD;           /* a type in front of a static function or an init: C has none */
    const uint32_t written = count - (has_self ? 1u : 0u);
    if (m->shape.async || m->shape.thrown || (own && m->c_self > written)) return false;
    for (uint32_t i = 0, taken = 0; i < written + own; i++) {
        const TlSlot *slot = &m->shape.params.items[own && i == m->c_self ? count - 1u : taken++];
        if (slot->pass == TL_CHANGE) return false;
        const Ty *type = slot == &m->shape.params.items[count - 1u] && own ? tl_without_self(m->cx, slot->type) : slot->type;
        if (!add_object(&m->build, &m->bridge, bridged(&m->bridge, type), false)) return false;
    }
    return true;
}

static bool add_arguments(Method *m) {
    if (m->is_c && (m->is_init || m->shape.rep == IR_REP_METHOD)) return add_c_arguments(m);
    uint32_t count = m->shape.params.count - (m->is_member ? 1u : 0u);
    if (m->is_init && count == 1 && ty_is_void(m->shape.params.items[0].type)) {
        const DclParam *params;
        uint32_t written;
        if (!dcl_params(m->cx, m->d, &params, &written)) return false;
        if (objc_takes_nothing(m->d, params, written)) count = 0;
    }
    bool handler = m->shape.async, error = m->shape.thrown && !handler;
    uint32_t added = 0;
    if ((handler || error) && !objc_added_place(m->cx, m->d, &added)) return false;
    uint32_t taken = 0, total = count + (handler ? 1u : 0u) + (error ? 1u : 0u);
    for (uint32_t i = 0; i < total; i++) {
        if (error && i == added) {
            if (!add_error_pointer(m)) return false;
            error = false;
        } else if (handler && i == added) {
            if (!add_handler(m)) return false;
            handler = false;
        } else {
            if (taken == count) return false;
            const TlSlot *slot = &m->shape.params.items[taken++];
            if (slot->pass == TL_CHANGE) return false;
            /* `__owned` and `consuming` are between Swift functions; an Objective-C caller gives nothing away. */
            bool given = slot->consuming && m->header.known;
            if (!add_object(&m->build, &m->bridge, bridged(&m->bridge, slot->type), given)) return false;
        }
    }
    return true;
}

static bool add_receiver(Method *m) {
    if (!m->is_member) return true;
    const Ty *self = tl_without_self(m->cx, m->shape.params.items[m->shape.params.count - 1u].type);
    if (ty_is(self, TY_METATYPE)) self = ty_metatype_as(m->cx, self, TY_META_OBJC);
    bool given = !ty_is(self, TY_METATYPE) && (m->is_init || m->header.consumes_self);
    return add_object(&m->build, &m->bridge, self, given);
}

/* The declaration of a header that `d` is or overrides, at any distance; its flags hold for both. *known false: not told. */
static const Dcl *header_of(OneCx *cx, const Dcl *d, bool *known) {
    const Dcl *at = d->kind == DCL_ACCESSOR ? d->parent : d;
    *known = true;
    while (!dcl_foreign(cx, at)) {
        const Dcl *up = NULL;
        if (!(at->flags & DCL_F_OVERRIDE)) return NULL;
        *known = dcl_overridden(cx, at, &up) && up;
        if (!*known) return NULL;
        at = up;
    }
    return at;
}

/* The flag of a header method or a C function is the last word, for its overrides too: attributes, the family of the name and
 * the rule for Core Foundation are in it. For a property the image has no such flag, and an attribute may say otherwise than
 * the name. A method that only does what a protocol of a header asks goes by its name, whatever that protocol says. */
static bool owner_of_result(const Method *m, const Ty *result, bool *retained) {
    OneCx *cx = m->cx;
    *retained = m->header.retained || (m->is_init && !m->header.factory && !m->is_c);
    if (*retained || !m->is_member || tl_class(cx, result, m->bridge.sig).trivial) return true;
    bool known;
    const Dcl *header = header_of(cx, m->d, &known);
    if (!known) return dcl_unknown(cx, m->d, "what it overrides, which says who owns the result");
    if (header && m->d->kind != DCL_ACCESSOR) {
        Header h;
        if (!read_header(cx, header, &h)) return false;
        *retained = h.retained;
        return true;
    }
    /* What Objective-C calls: a requirement or an overridden method may have given the name. */
    const char *selector = objc_selector(cx, m->d);
    if (!selector) return dcl_unknown(cx, m->d, "the selector that says who owns the result");
    *retained = name_gives_object(sv_from_cstr(selector));
    return !*retained || !header ||
           dcl_unknown(cx, m->d, "the name of a property says that the caller owns its value, and whether the header agrees is not in the image");
}

/* What the header says about the member itself or, for one written in Swift, about the member that it overrides. */
static bool imported_member(OneCx *cx, const Dcl *d, const struct SdkForeign **out) {
    const Dcl *entity = d->kind == DCL_ACCESSOR ? d->parent : d;
    *out = NULL;
    while (entity && !(*out = dcl_foreign(cx, entity))) {
        const Dcl *up = NULL;
        if (!(entity->flags & DCL_F_OVERRIDE)) return true;
        if (!dcl_overridden(cx, entity, &up)) return false;
        entity = up;
    }
    return true;
}

/* The encoding of a method begins with its result, and that of a pointer with ^ or *, behind words like const. */
static bool gives_pointer(const struct SdkForeign *f) {
    const char *e = f->encoding ? f->encoding : "";
    return e[strspn(e, "rnNoORVA")] == '^' || e[strspn(e, "rnNoORVA")] == '*';
}

/* A result without a count that needs its object: an Unmanaged one, and a pointer of which the header says that it points
 * into the object. The caller then keeps the object until the pool ends. */
static bool conv_of_trivial(const Method *m, const Ty *result, IrConv *conv) {
    OneCx *cx = m->cx;
    const struct SdkForeign *f;
    *conv = IR_OUT_TRIVIAL;
    if (!m->is_member || m->is_init || !tl_class(cx, result, m->bridge.sig).trivial) return true;
    if (!imported_member(cx, m->d, &f)) return false;
    if (!f) return true;
    const Ty *inner = ty_wrapped(cx, result) ? ty_wrapped(cx, result) : result;
    if (dcl_is_known(cx, ty_decl(inner), DCL_K_UNMANAGED) || (f->flags & SDK_FOREIGN_INNER_POINTER)) *conv = IR_OUT_INNER_POINTER;
    else if (gives_pointer(f) && !(f->flags & SDK_FOREIGN_POINTER_SEEN)) {
        return dcl_unknown(cx, m->d, "whether a pointer points into its object is not in the SDK image");
    }
    return true;
}

static bool add_outcome(Method *m) {
    OneCx *cx = m->cx;
    const Ty *t = m->shape.result ? tl_without_self(cx, m->shape.result) : ty_void(cx);
    bool fails = m->shape.thrown != NULL;
    if (m->shape.async) return true;
    if (ty_is_void(t)) return !fails || add_foreign_result(&m->build, &m->bridge, known_type(cx, DCL_K_OBJC_BOOL), false);
    const Ty *r = bridged_result(&m->bridge, t);
    if (fails) r = object_or_nil(cx, r, m->bridge.sig);
    if (!ty_known(r)) return false;
    bool retained;
    IrConv trivial;
    return owner_of_result(m, r, &retained) && conv_of_trivial(m, r, &trivial) &&
           add_result_as(&m->build, &m->bridge, r, retained, trivial);
}

/* The deallocator and what destroys the stored properties get the object and nothing else. */
static bool is_teardown(TlEntry e) { return e == TL_ENTRY_DEALLOC || e == TL_ENTRY_DESTROY; }

static bool is_c_function(OneCx *cx, const Dcl *d) {
    const struct SdkForeign *f = dcl_foreign(cx, d->kind == DCL_ACCESSOR ? d->parent : d);
    return f && f->kind == SDK_FOREIGN_FUNCTION;
}

static bool start_method(Method *m, TlFuncRef f) {
    OneCx *cx = m->cx;
    if (!read_header(cx, m->d, &m->header)) return false;
    m->is_init = m->d->kind == DCL_INIT;
    m->is_c = m->header.known && is_c_function(cx, m->d);
    if (m->is_c && !tl_c_self(cx, m->d, &m->c_self)) return false;
    TlEntry entry = m->is_init ? (m->header.factory || m->is_c ? TL_ENTRY_ALLOC : TL_ENTRY_INIT) : f.entry;
    if (m->is_init && f.entry == TL_ENTRY_ALLOC && !m->header.factory && !m->is_c) return false;
    if (m->d->kind == DCL_ACCESSOR && m->d->acc != DCL_GET && m->d->acc != DCL_SET) return false;
    if (!tl_shape(cx, m->d, entry == TL_ENTRY_OBJC ? TL_ENTRY_SELF : entry, f.index, &m->shape)) return false;
    m->is_member = !m->is_c && (m->shape.rep == IR_REP_METHOD || m->shape.rep == IR_REP_WITNESS);
    m->build = (TlBuild){.cx = cx, .ok = true};
    m->build.out.rep = m->is_member ? IR_REP_OBJC_METHOD : IR_REP_C;
    m->build.out.generics = tl_open_sig(cx, m->shape.sig);
    m->bridge = (Bridge){cx, m->build.out.generics, !m->header.known && m->is_member, m->header.known};
    const Dcl *type = m->is_member ? dcl_nominal(cx, m->d) : NULL;
    m->build.out.pseudogeneric = m->bridge.sig && type && type->kind == DCL_CLASS && dcl_foreign(cx, type);
    return true;
}

const IrSig *tl_foreign_func(OneCx *cx, TlFuncRef f) {
    Method m = {.cx = cx, .d = f.decl, .entry = f.entry};
    if (!start_method(&m, f)) return NULL;
    if (is_teardown(f.entry) || f.decl->kind == DCL_DEINIT) {
        const Ty *self = m.shape.params.items[0].type;
        return add_object(&m.build, &m.bridge, self, false) ? finish_foreign(&m.build) : NULL;
    }
    if (!add_arguments(&m) || !add_receiver(&m) || !add_outcome(&m)) return NULL;
    return finish_foreign(&m.build);
}
