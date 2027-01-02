/* Reuse the P08 test world declarations without duplicating them. */
#include "tv.h"
static TlClass p08_tl_class(OneCx *cx, const Ty *t, const GenSig *sig);
static const Dcl *p08_dcl_known(OneCx *, DclKnown);
static bool p08_dcl_params(OneCx *, const Dcl *, const DclParam **, uint32_t *);
static bool p08_dcl_sig(OneCx *, const Dcl *, const GenSig **);
#define dcl_params p08_dcl_params
#define dcl_sig p08_dcl_sig
#define tl_class p08_tl_class
#define dcl_known p08_dcl_known
#include "../P08/world.c"
#undef tl_class
#undef dcl_sig
#undef dcl_params
#undef dcl_known

TlClass tl_class(OneCx *cx, const Ty *t, const GenSig *sig) {
    if (t && t->kind == TY_NOMINAL && t->as.nominal.decl &&
        t->as.nominal.decl->kind == DCL_ENUM &&
        t->as.nominal.decl->parent == the_world->swift &&
        sv_eq_cstr(t->as.nominal.decl->name, "Optional") &&
        t->as.nominal.arg_count == 1) {
        const Ty *w = t->as.nominal.args[0];
        if (w && w->kind == TY_NOMINAL && ty_decl(w) &&
            ty_decl(w)->parent == the_world->swift && sv_eq_cstr(ty_decl(w)->name, "Int")) {
            return (TlClass){.known = true, .trivial = true, .copyable = true};
        }
    }
    return p08_tl_class(cx, t, sig);
}

void tv_set_opt_level(World *w, OneLevel level) {
    OneOptions *opts = ONE_NEW(w->cx->arena, OneOptions);
    *opts = *w->cx->options;
    opts->optimize = level;
    opts->verify_each = true;
    w->cx->options = opts;
}

static const Dcl *find_fake(const Dcl *parent, DclKind kind, const char *name) {
    for (uint32_t n = 0; n < fake_count; n++) {
        const Dcl *d = &fakes[n]->d;
        if (d->parent == parent && d->kind == kind && sv_eq_cstr(d->name, name)) return d;
    }
    return NULL;
}

const Dcl *dcl_known(OneCx *cx, DclKnown which) {
    if (the_world && which == DCL_K_ARRAY) return find_fake(the_world->swift, DCL_STRUCT, "Array");
    if (the_world && which == DCL_K_INT)
        return find_fake(the_world->optional->parent, DCL_STRUCT, "Int");
    if (the_world && which == DCL_K_DICTIONARY)
        return find_fake(the_world->optional->parent, DCL_STRUCT, "Dictionary");
    return p08_dcl_known(cx, which);
}

const Ty *tv_swift_value_struct(World *w, const char *name, const Ty *field_ty, const Dcl **field_out) {
    const Dcl *d = find_fake(w->swift, DCL_STRUCT, name);
    const Dcl *f = NULL;
    if (d) {
        f = fake(d)->member_count ? fake(d)->members[0] : NULL;
    } else {
        d = add(DCL_STRUCT, name, w->swift, 0, NULL);
        f = field(d, "_value", field_ty, false);
    }
    if (field_out) *field_out = f;
    return ty_nominal(w->cx, d, NULL, 0);
}

const Dcl *tv_option_method(World *w, const char *name) {
    return add(DCL_FUNC, name, w->optional, 0, NULL);
}

void tv_set_storage(const Dcl *field, DclStorage storage) {
    fake(field)->storage = storage;
}

const Ty *tl_field_type(OneCx *cx, const Ty *type, const Dcl *field, const GenSig *in) {
    DclStorage storage;
    if (!field || field->parent != ty_decl(type) || !dcl_storage(cx, field, &storage) ||
        !storage.stored || storage.is_ref) return ty_unknown(cx);
    return tl_lower(cx, ty_of_member(cx, type, field, in), tl_exact());
}

bool dcl_sig(OneCx *cx, const Dcl *d, const GenSig **out) {
    if (the_world && d && d == the_world->some && ty_is(fake(d)->type->as.func.params[0].type, TY_PARAM)) {
        *out = ty_sig(cx, (uint32_t[]){1}, 1, (GenParam[1]){0}, NULL, 0);
        return true;
    }
    return p08_dcl_sig(cx, d, out);
}

bool dcl_params(OneCx *cx, const Dcl *d, const DclParam **out, uint32_t *count) {
    if (!p08_dcl_params(cx, d, out, count)) return false;
    if (*count == 1 && d->kind == DCL_FUNC && sv_eq_cstr(d->name, "index") &&
        dcl_is_known(cx, d->parent, DCL_K_DICTIONARY)) {
        DclParam *p = ONE_NEW(cx->arena, DclParam);
        *p = **out;
        p->label = sv_from_cstr("forKey");
        *out = p;
    }
    return true;
}

bool dcl_lookup(OneCx *cx, const Dcl *nominal, StrView name, DclList *out) {
    if (!dcl_is_known(cx, nominal, DCL_K_DICTIONARY) || !sv_eq_cstr(name, "subscript")) return false;
    return list(cx, nominal, DCL_SUBSCRIPT, out);
}

const Dcl *dcl_accessor(OneCx *cx, const Dcl *d, DclAcc which) {
    (void)cx;
    return which == DCL_GET ? find_fake(d, DCL_ACCESSOR, "get") : NULL;
}

const char *dcl_image_symbol(OneCx *cx, const Dcl *d, SdkSymbolKind kind) {
    return kind == SDK_SYM_ENTITY && d->kind == DCL_ACCESSOR &&
           dcl_is_known(cx, dcl_nominal(cx, d), DCL_K_DICTIONARY) ? "value_for_key" : NULL;
}

const Dcl *tv_dictionary(World *w, const Dcl **lookup, const Dcl **read) {
    const Dcl *dict = add(DCL_STRUCT, "Dictionary", w->optional->parent, 0, NULL);
    field(dict, "storage", w->Obj, false);
    TyParam key = {.type = ty_param(w->cx, 0, 0, false)}, idx = {.type = w->Obj};
    const Ty *by_key = ty_func(w->cx, &(TyFunc){.params = &key, .param_count = 1, .result = w->OptObj});
    /* This fixture switches over both an optional index and an optional integer. */
    fake(w->some)->type = by_key;
    const Ty *by_index = ty_func(w->cx, &(TyFunc){.params = &idx, .param_count = 1, .result = w->Tuple});
    *lookup = add(DCL_FUNC, "index", dict, 0, by_key);
    const Dcl *pos = add(DCL_SUBSCRIPT, "subscript", dict, 0, by_index);
    *read = add(DCL_ACCESSOR, "get", pos, 0, by_index);
    const Dcl *keyed = add(DCL_SUBSCRIPT, "subscript", dict, 0, by_key);
    add(DCL_ACCESSOR, "get", keyed, 0, by_key);
    return dict;
}

const Ty *tv_ref_record(World *w, const char *name, const Ty *type, const Dcl **member) {
    const Dcl *d = add(DCL_STRUCT, name, w->module, 0, NULL);
    *member = field(d, "ref", type, false);
    return ty_nominal(w->cx, d, NULL, 0);
}

const Ty *tv_trivial_pair_struct(World *w, const char *name, const Ty *field_ty,
                                 const Dcl **f0_out, const Dcl **f1_out) {
    const Dcl *d = find_fake(w->module, DCL_STRUCT, name);
    const Dcl *f0 = NULL, *f1 = NULL;
    if (d && fake(d)->member_count >= 2) {
        f0 = fake(d)->members[0];
        f1 = fake(d)->members[1];
    } else {
        d = add(DCL_STRUCT, name, w->module, 0, NULL);
        f0 = field(d, "a", field_ty, false);
        f1 = field(d, "b", field_ty, false);
    }
    if (f0_out) *f0_out = f0;
    if (f1_out) *f1_out = f1;
    return ty_nominal(w->cx, d, NULL, 0);
}

const Ty *tv_trivial_opt_enum(World *w, const char *name, const Ty *payload_ty,
                              const Dcl **some_out, const Dcl **none_out) {
    const Dcl *d = find_fake(w->module, DCL_ENUM, name);
    const Dcl *cs = NULL, *cn = NULL;
    const Ty *et = NULL;
    if (d && fake(d)->member_count >= 2) {
        et = ty_nominal(w->cx, d, NULL, 0);
        cs = fake(d)->members[0];
        cn = fake(d)->members[1];
    } else {
        d = add(DCL_ENUM, name, w->module, 0, NULL);
        et = ty_nominal(w->cx, d, NULL, 0);
        cs = a_case(w, d, "some", payload_ty, et);
        cn = a_case(w, d, "none", NULL, et);
    }
    if (some_out) *some_out = cs;
    if (none_out) *none_out = cn;
    return et;
}

const Dcl *tv_swift_method(World *w, const char *name) {
    const Dcl *d = find_fake(w->swift, DCL_FUNC, name);
    return d ? d : add(DCL_FUNC, name, w->swift, 0, NULL);
}

const Dcl *tv_swift_proto_method(World *w, const char *proto_name, const char *method_name) {
    const Dcl *p = find_fake(w->swift, DCL_PROTOCOL, proto_name);
    if (!p) p = add(DCL_PROTOCOL, proto_name, w->swift, 0, NULL);
    const Dcl *m = find_fake(p, DCL_FUNC, method_name);
    return m ? m : add(DCL_FUNC, method_name, p, 0, NULL);
}

const Ty *tv_swift_range_type(World *w, const char *name, const Ty *bound_ty,
                              const Dcl **lo_out, const Dcl **hi_out) {
    const Dcl *d = find_fake(w->swift, DCL_STRUCT, name);
    const Dcl *lo = NULL, *hi = NULL;
    if (d && fake(d)->member_count >= 2) {
        lo = fake(d)->members[0];
        hi = fake(d)->members[1];
    } else {
        d = add(DCL_STRUCT, name, w->swift, 0, NULL);
        lo = field(d, "lowerBound", bound_ty, false);
        hi = field(d, "upperBound", bound_ty, false);
    }
    if (lo_out) *lo_out = lo;
    if (hi_out) *hi_out = hi;
    return ty_nominal(w->cx, d, &bound_ty, 1);
}

const Ty *tv_swift_indexing_iter_type(World *w, const Ty *coll_ty) {
    const Dcl *d = find_fake(w->swift, DCL_STRUCT, "IndexingIterator");
    if (!d) {
        d = add(DCL_STRUCT, "IndexingIterator", w->swift, 0, NULL);
        field(d, "_elements", coll_ty, false);
    }
    return ty_nominal(w->cx, d, &coll_ty, 1);
}

const Ty *tv_swift_opt_int_type(World *w, const Ty *elem_ty,
                                const Dcl **some_out, const Dcl **none_out) {
    const Dcl *opt_d = add(DCL_ENUM, "Optional", w->swift, 0, NULL);
    const Ty *ot = ty_nominal(w->cx, opt_d, &elem_ty, 1);
    const Dcl *cs = a_case(w, opt_d, "some", elem_ty, ot);
    const Dcl *cn = a_case(w, opt_d, "none", NULL, ot);
    if (some_out) *some_out = cs;
    if (none_out) *none_out = cn;
    return ot;
}

const Ty *tv_buffer_type(World *w, const Ty *elem, const Ty *count) {
    const Dcl *module = ty_decl(count)->parent;
    const Dcl *p = add(DCL_STRUCT, "UnsafePointer", module, 0, NULL);
    field(p, "_rawValue", w->Pointer, true);
    const Ty *ptr = ty_nominal(w->cx, p, &elem, 1);
    const Dcl *buf = add(DCL_STRUCT, "UnsafeBufferPointer", module, 0, NULL);
    field(buf, "_position", tv_swift_opt_int_type(w, ptr, NULL, NULL), true);
    field(buf, "count", count, true);
    return ty_nominal(w->cx, buf, &elem, 1);
}

const Ty *tv_slice_type(World *w, const Ty *base, const Ty *index) {
    const Dcl *d = add(DCL_STRUCT, "Slice", ty_decl(base)->parent, 0, NULL);
    field(d, "_startIndex", index, false);
    field(d, "_endIndex", index, false);
    field(d, "_base", base, false);
    return ty_nominal(w->cx, d, &base, 1);
}

const Ty *tv_struct_4f64(World *w, const char *name, const Ty *f64_ty, const Dcl *fields_out[4]) {
    const Dcl *d = find_fake(w->module, DCL_STRUCT, name);
    const Dcl *fs[4] = {0};
    if (d && fake(d)->member_count == 4) {
        for (uint32_t k = 0; k < 4; k++) fs[k] = fake(d)->members[k];
    } else {
        static const char *const names[4] = {"x", "y", "z", "r"};
        d = add(DCL_STRUCT, name, w->module, 0, NULL);
        for (uint32_t k = 0; k < 4; k++) fs[k] = field(d, names[k], f64_ty, false);
    }
    if (fields_out) {
        for (uint32_t k = 0; k < 4; k++) fields_out[k] = fs[k];
    }
    return ty_nominal(w->cx, d, NULL, 0);
}

static bool object_pair(const Ty *ty) {
    if (!ty_is(ty, TY_TUPLE) || ty->as.tuple.count != 2) return false;
    const Ty *a = ty->as.tuple.elems[0].type, *b = ty->as.tuple.elems[1].type;
    if (a == the_world->Obj) return b == the_world->Int64 || b == the_world->Obj;
    /* A single box or an empty case occupies one word beside an integer. */
    const Dcl *d = ty_decl(b);
    if (a != the_world->Int64 || !d || d->kind != DCL_ENUM || fake(d)->member_count != 2)
        return false;
    const Dcl *some = fake(d)->members[0], *none = fake(d)->members[1];
    return some->kind == DCL_CASE && none->kind == DCL_CASE &&
           ty_is(fake(some)->type, TY_FUNC) && ty_is(fake(none)->type, TY_FUNC) &&
           fake(some)->type->as.func.param_count == 1 &&
           fake(some)->type->as.func.params[0].type == the_world->Box &&
           !fake(none)->type->as.func.param_count;
}

static bool word_pair(const Ty *ty) {
    return ty_is(ty, TY_TUPLE) && ty->as.tuple.count == 2 &&
           ty->as.tuple.elems[0].type == the_world->Int64 && ty->as.tuple.elems[1].type == the_world->Int64;
}

bool tl_field_offset(OneCx *cx, const Ty *ty, const Dcl *field, uint32_t index,
                     const GenSig *sig, uint32_t *offset) {
    (void)cx; (void)sig;
    const Dcl *d = ty_decl(ty);
    if (d && field && !index && fake(d)->member_count == 1 && fake(d)->members[0] == field &&
        (sv_eq_cstr(d->name, "PackedBlock") || sv_eq_cstr(d->name, "WideGroup") ||
         sv_eq_cstr(d->name, "WideStorage") || sv_eq_cstr(d->name, "WideOuter"))) {
        *offset = 0;
        return true;
    }
    if (d && !index && fake(d)->member_count == 1 && (!field || fake(d)->members[0] == field) &&
        (sv_eq_cstr(d->name, "Float") || sv_eq_cstr(d->name, "Double"))) {
        *offset = 0;
        return true;
    }
    if (d && field && !index && fake(d)->member_count == 1 && fake(d)->members[0] == field &&
        (sv_eq_cstr(d->name, "Int64") || sv_eq_cstr(d->name, "Int32") || sv_eq_cstr(d->name, "SIMD2") ||
         sv_eq_cstr(d->name, "SIMD4") || sv_eq_cstr(d->name, "SIMD32") ||
         sv_eq_cstr(d->name, "SIMD64") || sv_eq_cstr(d->name, "PairStorage"))) {
        *offset = 0;
        return true;
    }
    if (d && sv_eq_cstr(d->name, "Point") && index < 2 &&
        fake(d)->member_count == 2 && fake(d)->members[index] == field) {
        *offset = index * 8;
        return true;
    }
    if (field || (!object_pair(ty) && !word_pair(ty)) || index >= 2) return false;
    *offset = index * 8;
    return true;
}

const TlInfo *tl_info(OneCx *cx, const Ty *lowered, const GenSig *sig) {
    (void)cx; (void)sig;
    static const TlInfo pair_info = {
        .is = {.known = true, .copyable = true},
        .fixed = true, .takable = true,
        .size = 16, .stride = 16, .align = 8,
    };
    if (lowered && ty_is(lowered, TY_BUILTIN) && sv_eq_cstr(lowered->as.builtin, "Int1")) {
        static const TlInfo bit = {
            .is = {.known = true, .trivial = true, .copyable = true},
            .fixed = true, .size = 1, .stride = 1, .align = 1,
        };
        return &bit;
    }
    if (lowered && ty_is(lowered, TY_BUILTIN) && sv_eq_cstr(lowered->as.builtin, "Int16")) {
        static const TlInfo half = {
            .is = {.known = true, .trivial = true, .copyable = true},
            .fixed = true, .size = 2, .stride = 2, .align = 2,
        };
        return &half;
    }
    if (lowered && ty_is(lowered, TY_BUILTIN) &&
        (sv_eq_cstr(lowered->as.builtin, "Word") || sv_eq_cstr(lowered->as.builtin, "Int64"))) {
        static const TlInfo word = {
            .is = {.known = true, .trivial = true, .copyable = true},
            .fixed = true, .size = 8, .stride = 8, .align = 8,
        };
        return &word;
    }
    if (word_pair(lowered)) {
        static const TlInfo words = {
            .is = {.known = true, .trivial = true, .copyable = true},
            .fixed = true, .takable = true, .size = 16, .stride = 16, .align = 8,
        };
        return &words;
    }
    if (object_pair(lowered)) return &pair_info;
    static const TlInfo class_info = {
        .is = {.known = true, .copyable = true},
        .fixed = true, .takable = true,
        .size = 8, .stride = 8, .align = 8,
    };
    static const TlInfo vec4_info = {
        .is = {.known = true, .trivial = true, .copyable = true},
        .fixed = true,
        .size = 32,
        .stride = 32,
        .align = 8,
    };
    if (ty_is(lowered, TY_BUILTIN) && sv_eq_cstr(lowered->as.builtin, "Vec8xInt32"))
        return &vec4_info;
    if (lowered && lowered->kind == TY_NOMINAL) {
        const Dcl *d = ty_decl(lowered);
        static const TlInfo small = {
            .is = {.known = true, .trivial = true, .copyable = true},
            .fixed = true, .size = 4, .stride = 4, .align = 4,
        }, scalar = {
            .is = {.known = true, .trivial = true, .copyable = true},
            .fixed = true, .size = 8, .stride = 8, .align = 8,
        }, point = {
            .is = {.known = true, .trivial = true, .copyable = true},
            .fixed = true, .size = 16, .stride = 16, .align = 8,
        };
        if (d && (sv_eq_cstr(d->name, "Double") || sv_eq_cstr(d->name, "Int64"))) return &scalar;
        if (d && (sv_eq_cstr(d->name, "Float") || sv_eq_cstr(d->name, "Int32"))) return &small;
        if (d && (sv_eq_cstr(d->name, "Point") || sv_eq_cstr(d->name, "SIMD2") ||
                  sv_eq_cstr(d->name, "SIMD4"))) return &point;
        if (d && lowered->as.nominal.arg_count == 1 &&
            (sv_eq_cstr(d->name, "SIMD32") || sv_eq_cstr(d->name, "SIMD64"))) {
            const Dcl *elem = ty_decl(lowered->as.nominal.args[0]);
            if (!elem || !sv_eq_cstr(elem->name, "Int32")) return NULL;
            static const TlInfo wide = {
                .is = {.known = true, .trivial = true, .copyable = true},
                .fixed = true, .size = 128, .stride = 128, .align = 16,
            }, widest = {
                .is = {.known = true, .trivial = true, .copyable = true},
                .fixed = true, .size = 256, .stride = 256, .align = 16,
            };
            return sv_eq_cstr(d->name, "SIMD32") ? &wide : &widest;
        }
        if (d && sv_eq_cstr(d->name, "Array")) return &class_info;
        if (d && (d->kind == DCL_CLASS || sv_eq_cstr(d->name, "Ticket"))) return &class_info;
        if (d && (sv_eq_cstr(d->name, "Vec4") || sv_eq_cstr(d->name, "WideStorage") ||
                  sv_eq_cstr(d->name, "WideGroup") || sv_eq_cstr(d->name, "WideOuter") ||
                  sv_eq_cstr(d->name, "WideOffset"))) return &vec4_info;
        if (d && sv_eq_cstr(d->name, "PackedBlock")) {
            static const TlInfo packed = {
                .is = {.known = true, .trivial = true, .copyable = true},
                .fixed = true, .size = 512, .stride = 512, .align = 16,
            };
            return &packed;
        }
    }
    return NULL;
}

const TlEnum *tl_enum(OneCx *cx, const Ty *ty, const GenSig *sig) {
    (void)sig;
    const Dcl *d = ty_decl(ty);
    if (!d || d->kind != DCL_ENUM || !sv_eq_cstr(d->name, "Ticket")) return NULL;
    TlEnum *layout = ONE_NEW(cx->arena, TlEnum);
    TlCase *cases = ONE_NEW_N(cx->arena, TlCase, 2);
    cases[0] = (TlCase){.decl = fake(d)->members[0], .payload = the_world->Root};
    cases[1] = (TlCase){.decl = fake(d)->members[1], .tag = 1};
    *layout = (TlEnum){.cases = cases, .case_count = 2, .payload_size = 8};
    return layout;
}

const Ty *tv_swift_array_type(World *w, const Ty *elem_ty,
                              const Dcl **f_buf_out, const Dcl **f_stor_out, const Dcl **f_raw_out) {
    const Ty *bridge_ty = ty_builtin(w->cx, "BridgeObject");
    const Dcl *stor_d = find_fake(w->swift, DCL_STRUCT, "_BridgeStorage");
    const Dcl *f_raw = NULL;
    if (stor_d) {
        f_raw = fake(stor_d)->member_count ? fake(stor_d)->members[0] : NULL;
    } else {
        stor_d = add(DCL_STRUCT, "_BridgeStorage", w->swift, 0, NULL);
        f_raw = field(stor_d, "rawValue", bridge_ty, false);
    }
    const Ty *stor_ty = ty_nominal(w->cx, stor_d, NULL, 0);

    const Dcl *buf_d = find_fake(w->swift, DCL_STRUCT, "_ArrayBuffer");
    const Dcl *f_stor = NULL;
    if (buf_d) {
        f_stor = fake(buf_d)->member_count ? fake(buf_d)->members[0] : NULL;
    } else {
        buf_d = add(DCL_STRUCT, "_ArrayBuffer", w->swift, 0, NULL);
        f_stor = field(buf_d, "_storage", stor_ty, false);
    }
    const Ty *buf_ty = ty_nominal(w->cx, buf_d, NULL, 0);

    const Dcl *arr_d = find_fake(w->swift, DCL_STRUCT, "Array");
    const Dcl *f_buf = NULL;
    if (arr_d) {
        f_buf = fake(arr_d)->member_count ? fake(arr_d)->members[0] : NULL;
    } else {
        arr_d = add(DCL_STRUCT, "Array", w->swift, 0, NULL);
        fake(arr_d)->d.image = 1;
        f_buf = field(arr_d, "_buffer", buf_ty, false);
    }
    if (f_buf_out) *f_buf_out = f_buf;
    if (f_stor_out) *f_stor_out = f_stor;
    if (f_raw_out) *f_raw_out = f_raw;
    return ty_nominal(w->cx, arr_d, &elem_ty, 1);
}
