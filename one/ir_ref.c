/*
 * ir_ref.c: declarations in the text form: how they are written and found again. See "References" in ir_priv.h.
 */
#include "ir_priv.h"

static StrView sv_range(const char *from, const char *to) { return sv_make(from, (uint32_t)(to - from)); }

static const char *const accessor_names[DCL_ACC_COUNT] = {
    [DCL_GET] = "getter", [DCL_SET] = "setter", [DCL_MODIFY] = "modify", [DCL_READ] = "read",
    [DCL_WILL_SET] = "willSet", [DCL_DID_SET] = "didSet", [DCL_INIT_ACC] = "init", [DCL_ADDRESS] = "addressor",
    [DCL_MUT_ADDRESS] = "mutableAddressor", [DCL_BORROW] = "borrow", [DCL_MUTATE] = "mutate",
};

/* ---- The formal type of a method ---- */

static bool is_accessor(const Dcl *d) { return d->kind == DCL_ACCESSOR && d->parent; }
static bool gets_metatype(const Dcl *member) {
    return member->kind == DCL_INIT || member->kind == DCL_CASE || (member->flags & DCL_F_STATIC);
}

/* (Index) -> T for a getter, (T, Index) -> () for a setter, (Index) -> () for the coroutines. */
static const Ty *accessor_type(OneCx *cx, const Dcl *accessor) {
    const Ty *storage = dcl_type(cx, accessor->parent);
    if (!ty_known(storage)) return NULL;
    bool is_subscript = accessor->parent->kind == DCL_SUBSCRIPT;
    if (is_subscript && !ty_is(storage, TY_FUNC)) return NULL;
    const Ty *value = is_subscript ? storage->as.func.result : storage;
    uint32_t index_count = is_subscript ? storage->as.func.param_count : 0;
    bool takes_value = accessor->acc == DCL_SET || accessor->acc == DCL_WILL_SET || accessor->acc == DCL_DID_SET ||
                       accessor->acc == DCL_INIT_ACC;

    TyParam *params = ONE_NEW_N(cx->scratch, TyParam, (size_t)index_count + 1);
    uint32_t count = 0;
    if (takes_value) params[count++].type = value;
    for (uint32_t i = 0; i < index_count; i++) params[count++] = storage->as.func.params[i];
    return ty_func(cx, &(TyFunc){.params = params, .param_count = count, .escaping = true,
                                 .result = accessor->acc == DCL_GET || accessor->acc == DCL_BORROW ||
                                           accessor->acc == DCL_MUTATE ? value : ty_void(cx),
                                 .async = (accessor->flags & DCL_F_ASYNC) != 0});
}

/* Without the parameter for self. */
static const Ty *member_type(OneCx *cx, const Dcl *d) {
    return is_accessor(d) ? accessor_type(cx, d) : dcl_type(cx, d);
}

static bool changes_self(OneCx *cx, const Dcl *d) {
    if (!is_accessor(d)) return (d->flags & DCL_F_MUTATING) != 0;
    DclStorage st;
    if (!dcl_storage(cx, d->parent, &st)) return false;
    return d->acc == DCL_GET || d->acc == DCL_READ || d->acc == DCL_BORROW ? st.get_mutating : !st.set_nonmutating;
}

/* (Self) -> member type. NULL: not known. */
static const Ty *method_type(OneCx *cx, const Dcl *d) {
    const Dcl *member = is_accessor(d) ? d->parent : d;
    const Dcl *type = dcl_nominal(cx, member);
    const Ty *rest = member_type(cx, d), *self = type ? dcl_self_type(cx, type) : NULL;
    if (!ty_known(rest) || !ty_known(self)) return NULL;
    bool in_place = !gets_metatype(member) && type->kind != DCL_CLASS && type->kind != DCL_ACTOR && changes_self(cx, d);
    TyParam param = {.type = gets_metatype(member) ? ty_metatype(cx, self) : self,
                     .own = in_place ? TY_OWN_INOUT : TY_OWN_DEFAULT};
    return ty_func(cx, &(TyFunc){.params = &param, .param_count = 1, .result = rest, .escaping = true});
}

/* What stands behind `(Self) -> ` in the text of a method type, and whether Self is a metatype. */
static StrView behind_self(StrView text, bool *is_static) {
    uint32_t i = 0, depth = 0;
    while (i < text.len && text.ptr[i] != '(') i++;
    for (; i < text.len; i++) {
        if (text.ptr[i] == '(') depth++;
        else if (text.ptr[i] == ')' && --depth == 0) break;
    }
    *is_static = i >= 5 && i < text.len && memcmp(text.ptr + i - 5, ".Type", 5) == 0;
    if (i + 5 > text.len || memcmp(text.ptr + i, ") -> ", 5) != 0) return sv_empty();
    return sv_make(text.ptr + i + 5, text.len - i - 5);
}

static bool has_type(OneCx *cx, const Dcl *d, StrView text) {
    bool is_static;
    StrView rest = behind_self(text, &is_static);
    if (is_static != gets_metatype(is_accessor(d) ? d->parent : d)) return false;
    const Ty *ty = member_type(cx, d);
    if (!ty_known(ty)) return false;
    OneText own = {.arena = cx->scratch};
    ty_print(&own, ty);
    return sv_eq(rest, sv_make(own.items, own.count));
}

/* ---- Finding ---- */

static const char *cstr(OneCx *cx, StrView s) { return one_printf(cx->scratch, "%.*s", (int)s.len, s.ptr); }

/* "M.Box.set(_:)" is member "set(_:)" of type "Box" in module "M", "M.(Swift.Int).f()" what M adds to a type of another
 * module. The member begins where no name with a dot behind it follows, so operators may contain dots. */
static const Dcl *find_full(OneCx *cx, StrView name, StrView type_text) {
    const char *p = name.ptr, *end = name.ptr + name.len;
    while (p < end && ir_is_name_char(*p)) p++;
    const char *module = cstr(cx, sv_range(name.ptr, p));
    if (p == end) return dcl_module(cx, sv_range(name.ptr, p));
    if (*p != '.' || p + 1 == end) return NULL;
    const char *text = type_text.len ? cstr(cx, type_text) : NULL;
    const char *type = ++p, *member = p;
    if (*p == '(') {                                        /* an operator does not begin with `(` */
        const char *close = memchr(p, ')', (size_t)(end - p));
        if (!close || end - close < 3 || close[1] != '.') return NULL;
        return dcl_find(cx, module, cstr(cx, sv_range(p + 1, close)), cstr(cx, sv_range(close + 2, end)), text);
    }
    for (;;) {
        const char *q = member;
        while (q < end && ir_is_name_char(*q)) q++;
        if (q == member || q + 1 >= end || *q != '.') break;
        member = q + 1;
    }
    const char *owner = member > type ? cstr(cx, sv_range(type, member - 1)) : "";
    const Dcl *d = dcl_find(cx, module, owner, cstr(cx, sv_range(member, end)), text);
    return d || text ? d : dcl_find_type(cx, module, cstr(cx, sv_range(type, end)));
}

/* "getter.foreign" and "foreign" say how it is called, not what it is. */
static StrView without_foreign(StrView suffix) {
    if (sv_eq_cstr(suffix, "foreign")) return sv_empty();
    if (suffix.len > 8 && memcmp(suffix.ptr + suffix.len - 8, ".foreign", 8) == 0) suffix.len -= 8;
    return suffix;
}
static uint32_t accessor_named(StrView suffix) {            /* DCL_ACC_COUNT: none */
    uint32_t a = 0;
    while (a < DCL_ACC_COUNT && !sv_eq_cstr(suffix, accessor_names[a])) a++;
    return a;
}

/* The declaration that the suffix picks out of `d`, or NULL if `d` has no such thing. */
static const Dcl *with_suffix(OneCx *cx, const Dcl *d, StrView suffix) {
    if (!d || !suffix.len) return d;
    if (sv_eq_cstr(suffix, "enumelt")) return d->kind == DCL_CASE ? d : NULL;
    if (sv_eq_cstr(suffix, "allocator") || sv_eq_cstr(suffix, "initializer")) return d->kind == DCL_INIT ? d : NULL;
    uint32_t acc = accessor_named(suffix);
    if (acc == DCL_ACC_COUNT || (d->kind != DCL_VAR && d->kind != DCL_SUBSCRIPT)) return NULL;
    return dcl_accessor(cx, d, (DclAcc)acc);
}

/* How many of them `ref` can mean, and the last of these. */
static uint32_t count_meant(OneCx *cx, const DclList *list, const IrRef *ref, StrView suffix, bool by_type,
                            const Dcl **last) {
    uint32_t count = 0;
    for (uint32_t i = 0; i < list->count; i++) {
        const Dcl *d = list->items[i];
        if (ref->requirement && (!d->parent || d->parent->kind != DCL_PROTOCOL)) continue;
        d = with_suffix(cx, d, suffix);
        if (!d || (by_type && !has_type(cx, d, ref->type))) continue;
        *last = d;
        count++;
    }
    return count;
}

static const Dcl *find_member(OneCx *cx, const IrRef *ref, StrView suffix) {
    const char *dot = memchr(ref->name.ptr, '.', ref->name.len);
    const char *end = ref->name.ptr + ref->name.len;
    const char *module = cstr(cx, sv_range(ref->name.ptr, dot ? dot : end)), *base = cstr(cx, ref->base);
    if (!dot) {
        const Dcl *type = dcl_find_type(cx, module, base);
        return with_suffix(cx, type ? type : dcl_find(cx, module, "", base, NULL), suffix);
    }
    const Dcl *owner = dcl_find_type(cx, module, cstr(cx, sv_range(dot + 1, end)));
    DclList list = {0};
    if (!owner || !dcl_lookup(cx, owner, ref->base, &list)) return NULL;
    const Dcl *only = NULL;
    uint32_t count = count_meant(cx, &list, ref, suffix, false, &only);
    if (count > 1 && ref->type.len) count = count_meant(cx, &list, ref, suffix, true, &only);
    if (count) return count == 1 ? only : NULL;
    if (suffix.len) return NULL;
    return dcl_find_type(cx, module, cstr(cx, sv_make(dot + 1, (uint32_t)(ref->base.ptr + ref->base.len - dot - 1))));
}

const Dcl *ir_find_ref(OneCx *cx, const IrRef *ref) {
    StrView suffix = without_foreign(ref->suffix);
    return ref->full ? with_suffix(cx, find_full(cx, ref->name, ref->type), suffix) : find_member(cx, ref, suffix);
}

/* ---- Writing ---- */

static bool is_plain(const char *s, uint32_t len, bool dots) {
    for (uint32_t i = 0; i < len; i++) if (!ir_is_name_char(s[i]) && !(dots && s[i] == '.')) return false;
    return len != 0;
}

static bool is_type_like(const Dcl *d) {
    return dcl_is_type(d) || d->kind == DCL_PROTOCOL || d->kind == DCL_TYPEALIAS || d->kind == DCL_ASSOC;
}

/* Owner and base name in one text, as the reader finds them there. False: only the full name will do. */
static bool short_name(OneCx *cx, const Dcl *member, OneText *text, IrRef *ref) {
    const Dcl *type = is_type_like(member) ? NULL : dcl_nominal(cx, member);
    const char *owner = dcl_full_name(cx, type ? type : member);
    if (!owner) return false;
    uint32_t owner_len = (uint32_t)strlen(owner);
    if (!is_plain(owner, owner_len, true)) return false;
    irt_bytes(text, owner, owner_len);
    if (!type) {
        const char *dot = strrchr(owner, '.');
        if (!dot) return false;
        ref->name = sv_make(text->items, (uint32_t)(dot - owner));
        ref->base = sv_make(text->items + (dot - owner) + 1, owner_len - (uint32_t)(dot - owner) - 1);
        return true;
    }
    bool plain = is_plain(member->name.ptr, member->name.len, false);
    if (!plain && (!member->name.len || memchr(member->name.ptr, '"', member->name.len))) return false;
    irt_str(text, plain ? "." : ".\"");
    irt_bytes(text, member->name.ptr, member->name.len);
    if (!plain) irt_char(text, '"');
    ref->name = sv_make(text->items, owner_len);
    ref->base = sv_make(text->items + owner_len + (plain ? 1 : 2), member->name.len);
    return true;
}

static StrView suffix_of(OneCx *cx, const Dcl *d, IrOp op, uint32_t flags) {
    const char *suffix = "";
    if (is_accessor(d)) suffix = accessor_names[d->acc];
    else if (d->kind == DCL_CASE) suffix = "enumelt";
    else if (d->kind == DCL_INIT && ir_names_method(op)) {
        suffix = op == IR_WITNESS_METHOD_OP || (flags & IR_F_ALLOCATING) ? "allocator" : "initializer";
    }
    bool foreign = op == IR_OBJC_METHOD_OP || op == IR_OBJC_SUPER_METHOD_OP || op == IR_DYNAMIC_METHOD_BR_OP;
    if (foreign) suffix = *suffix ? one_printf(cx->scratch, "%s.foreign", suffix) : "foreign";
    return sv_from_cstr(suffix);
}

void ir_write_ref(OneText *t, OneCx *cx, const Dcl *d, IrOp op, uint32_t flags) {
    const Dcl *member = is_accessor(d) ? d->parent : d;
    const Ty *method = ir_names_method(op) ? method_type(cx, d) : NULL;
    OneText formal = {.arena = cx->scratch}, name = {.arena = cx->scratch};
    if (method) ty_print(&formal, method);
    IrRef ref = {.suffix = suffix_of(cx, d, op, flags), .type = sv_make(formal.items ? formal.items : "", formal.count),
                 .requirement = op == IR_WITNESS_METHOD_OP};
    irt_char(t, '#');
    if (short_name(cx, member, &name, &ref) && ir_find_ref(cx, &ref) == d) {
        irt_bytes(t, name.items, name.count);
    } else {
        const char *full = dcl_full_name(cx, member);
        if (!full) full = "?";                              /* the reader refuses it */
        irt_quoted(t, full, (uint32_t)strlen(full));
        const IrRef by_name = {.name = sv_from_cstr(full), .full = true, .suffix = ref.suffix};
        const Ty *ty = ir_find_ref(cx, &by_name) == d ? NULL : dcl_type(cx, member);
        if (ty_known(ty)) {
            OneText text = {.arena = cx->scratch};
            ty_print(&text, ty);
            irt_char(t, '#');
            irt_quoted(t, text.items ? text.items : "", text.count);
        }
    }
    if (ref.suffix.len) { irt_char(t, '!'); irt_bytes(t, ref.suffix.ptr, ref.suffix.len); }
    if (formal.count) { irt_str(t, " : "); irt_bytes(t, formal.items, formal.count); }
}
