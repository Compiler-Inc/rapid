#include "abi_internal.h"
#include "sdk_image.h"
#include "sym_rt.h"

/* The source descriptor distinguishes a C record from a scalar with the
 * same lowered shape. A record's last piece may cover less than one word. */
typedef struct ForeignValue {
    const AbiPiece *pieces;
    uint32_t count, size, align;
    bool indirect;
    bool object;
    bool composite;
} ForeignValue;

static bool record(AbiBuild *b, ForeignValue *v, bool result) {
    v->composite = true;
    if (!v->size) return true;
    if (v->size > 16) {
        v->indirect = true;
        return true;
    }
    if (v->align > 16) return false;
    bool pair = v->align == 16 && v->size == 16;
    v->count = pair ? 1 : (v->size + 7) / 8;
    AbiPiece *p = ONE_NEW_N(b->arena, AbiPiece, v->count);
    v->pieces = p;
    for (uint32_t i = 0; i < v->count; ++i) {
        uint32_t bytes = v->size - 8 * i;
        if (bytes > 8 && !pair) bytes = 8;
        uint8_t width = pair ? 16 : 8;
        if (result && v->size <= 8 && !pair) {
            width = 1;
            while (width < bytes) width *= 2;
        }
        p[i] = (AbiPiece){.offset = 8 * i, .size = (uint8_t)bytes, .width = width,
                         .cls = pair ? ABI_PAIR : ABI_WORD};
    }
    return true;
}

/* Homogeneous aggregates of up to four members use the floating-point
 * register bank, including when the whole aggregate exceeds 16 bytes. */
static bool homogeneous(AbiBuild *b, ForeignValue *v, AbiForeignSlot source, bool result) {
    const AbiPiece *p = source.members;
    uint32_t n = source.member_count;
    if (!p || !n) return false;
    uint32_t width = p->width;
    if (p->cls == ABI_FLOAT) {
        if (width != 2 && width != 4 && width != 8) return false;
    } else if (p->cls != ABI_VECTOR || (width != 8 && width != 16)) return false;
    if ((uint64_t)n * width != v->size) return false;
    for (uint32_t i = 0; i < n; ++i) {
        if (p[i].cls != p->cls || p[i].offset != i * width ||
            p[i].size != width || p[i].width != width ||
            p[i].bits || p[i].sign_extend || p[i].zero_extend) return false;
    }
    if (n > 4) return record(b, v, result);
    v->pieces = p;
    v->count = n;
    v->composite = true;
    return true;
}

/* The types of this very call. A method of a header class with type parameters, or of a protocol, gets no metadata for
 * them: all of them are objects, and only the caller knows their types. */
static const IrSig *types_of(const AbiBuild *b) {
    const AbiCall *call = b->call;
    return call->sig->generics ? call->applied : call->sig;
}

/* One counted reference, or nil: `C?` is the same word, and the runtime takes a null pointer. A struct around one is the
 * same: a typedef of an object that has a type of its own in Swift. */
static bool is_object(OneCx *cx, const Ty *type, const GenSig *in) {
    const Ty *wrapped = ty_wrapped(cx, type), *const *parts;
    uint32_t count;
    if (wrapped) type = wrapped;
    while (ty_decl(type) && ty_decl(type)->kind == DCL_STRUCT && tl_parts(cx, type, in, &parts, &count) && count == 1)
        type = parts[0];
    const TlInfo *info = tl_info(cx, type, in);
    return info && info->is.known && info->is.single_ref && !info->is.trivial;
}

static AbiForeignKind known_narrow_scalar(OneCx *cx, const Dcl *d) {
    if (dcl_is_known(cx, d, DCL_K_INT8) || dcl_is_known(cx, d, DCL_K_INT16)) return ABI_F_SIGNED;
    if (dcl_is_known(cx, d, DCL_K_UINT8) || dcl_is_known(cx, d, DCL_K_UINT16)) return ABI_F_UNSIGNED;
    return ABI_F_AUTO;
}

/* Standard library structs that lower to C scalars rather than composite records. */
static bool is_known_scalar_struct(OneCx *cx, const Dcl *d) {
    static const DclKnown scalars[] = {
        DCL_K_INT, DCL_K_UINT, DCL_K_INT8, DCL_K_UINT8, DCL_K_INT16, DCL_K_UINT16,
        DCL_K_INT32, DCL_K_UINT32, DCL_K_INT64, DCL_K_UINT64, DCL_K_INT128, DCL_K_UINT128,
        DCL_K_BOOL, DCL_K_FLOAT, DCL_K_DOUBLE, DCL_K_CGFLOAT, DCL_K_SELECTOR,
        DCL_K_OBJC_BOOL, DCL_K_OPAQUE_POINTER, DCL_K_UNSAFE_POINTER, DCL_K_UNSAFE_MUTABLE_POINTER,
        DCL_K_UNSAFE_RAW_POINTER, DCL_K_UNSAFE_MUTABLE_RAW_POINTER, DCL_K_AUTORELEASING_POINTER,
        DCL_K_UNMANAGED, DCL_K_NSZONE,
    };
    for (size_t i = 0; i < sizeof(scalars) / sizeof(*scalars); ++i)
        if (dcl_is_known(cx, d, scalars[i])) return true;
    return false;
}

typedef struct HfaScan {
    OneCx *cx;
    const GenSig *in;
    AbiClass cls;
    uint32_t width;
    uint32_t count;
    bool ok;
} HfaScan;

static void scan_hfa(HfaScan *s, const Ty *ty, uint32_t offset, uint32_t depth);

/* A C union is an HFA/HVA iff every member is an HFA/HVA of the same base
 * element type and the largest member covers the entire union size. */
static void scan_hfa_union(HfaScan *s, const Ty *ty, const Dcl *decl,
                           uint32_t offset, uint32_t size, uint32_t depth) {
    DclList members;
    if (!dcl_members(s->cx, decl, &members)) {
        s->ok = false;
        return;
    }
    uint32_t fields = 0, max_count = 0, width = 0;
    AbiClass cls = ABI_WORD;
    for (uint32_t i = 0; i < members.count; ++i) {
        const Dcl *m = members.items[i];
        if (m->kind != DCL_VAR || (m->flags & DCL_F_STATIC)) continue;
        const SdkForeign *f = dcl_foreign(s->cx, m);
        if (!f || f->kind != SDK_FOREIGN_FIELD) continue;
        if (f->flags & SDK_FOREIGN_BITFIELD) {
            s->ok = false;
            return;
        }
        const Ty *ft = tl_field_type(s->cx, ty, m, s->in);
        if (!ty_known(ft) || ft == ty) {
            s->ok = false;
            return;
        }
        HfaScan sub = {.cx = s->cx, .in = s->in, .ok = true};
        scan_hfa(&sub, ft, 0, depth + 1);
        const TlInfo *fi = tl_info(s->cx, ft, s->in);
        if (!sub.ok || !sub.count || !fi || !fi->is.known || !fi->fixed ||
            (uint64_t)sub.count * sub.width != fi->size) {
            s->ok = false;
            return;
        }
        if (!fields++) {
            cls = sub.cls;
            width = sub.width;
        } else if (sub.cls != cls || sub.width != width) {
            s->ok = false;
            return;
        }
        if (sub.count > max_count) max_count = sub.count;
    }
    if (!fields || !max_count || (uint64_t)max_count * width != size) {
        s->ok = false;
        return;
    }
    if (!s->count) {
        s->cls = cls;
        s->width = width;
    } else if (s->cls != cls || s->width != width) {
        s->ok = false;
        return;
    }
    if (s->count + max_count > 4 || offset != s->count * s->width) {
        s->ok = false;
        return;
    }
    s->count += max_count;
}

/* AAPCS64 HFA/HVA detection: recursively flatten trivial structs and tuples,
 * skipping zero-sized members, and accept 1..4 contiguous homogeneous floats
 * (2/4/8B) or short vectors (8/16B) with no padding. */
static void scan_hfa(HfaScan *s, const Ty *ty, uint32_t offset, uint32_t depth) {
    if (!s->ok || depth > 64 || !ty_known(ty)) {
        s->ok = false;
        return;
    }
    const TlInfo *info = tl_info(s->cx, ty, s->in);
    if (!info || !info->is.known || !info->fixed || info->is.address_only || info->raw_layout) {
        s->ok = false;
        return;
    }
    if (!info->size) return;
    if (info->is.single_ref) {
        s->ok = false;
        return;
    }
    if (ty->kind == TY_BUILTIN) {
        StrView name = ty->as.builtin;
        AbiClass cls;
        if ((sv_eq_cstr(name, "FPIEEE16") && info->size == 2) ||
            (sv_eq_cstr(name, "FPIEEE32") && info->size == 4) ||
            (sv_eq_cstr(name, "FPIEEE64") && info->size == 8)) {
            cls = ABI_FLOAT;
        } else if (sv_starts_with_cstr(name, "Vec") && (info->size == 8 || info->size == 16)) {
            cls = ABI_VECTOR;
        } else {
            s->ok = false;
            return;
        }
        if (!s->count) {
            s->cls = cls;
            s->width = info->size;
        } else if (s->cls != cls || s->width != info->size) {
            s->ok = false;
            return;
        }
        if (s->count >= 4 || offset != s->count * s->width) {
            s->ok = false;
            return;
        }
        ++s->count;
        return;
    }
    if (ty->kind == TY_NOMINAL) {
        const Dcl *decl = ty->as.nominal.decl;
        if (!decl || decl->kind != DCL_STRUCT) {
            s->ok = false;
            return;
        }
        const SdkForeign *c = dcl_foreign(s->cx, decl);
        const SymBytes *bytes;
        uint32_t n;
        if (c && c->kind == SDK_FOREIGN_UNION) {
            scan_hfa_union(s, ty, decl, offset, info->size, depth);
            return;
        }
        if (c && sym_c_bytes(s->cx, decl, &bytes, &n)) {
            for (uint32_t i = 0; i < n && s->ok; ++i) {
                const SymBytes *b = &bytes[i];
                if (!b->field && !b->type) {
                    s->ok = false;
                    return;
                }
                const Ty *pt = b->field ? tl_field_type(s->cx, ty, b->field, s->in) : dcl_self_type(s->cx, b->type);
                const TlInfo *part = pt ? tl_info(s->cx, pt, s->in) : NULL;
                uint32_t next_off;
                if (!part || !part->is.known || !part->fixed || pt == ty ||
                    b->at > info->size || part->size > info->size - b->at ||
                    !abi_add_u32(offset, b->at, &next_off)) {
                    s->ok = false;
                    return;
                }
                if (part->size) scan_hfa(s, pt, next_off, depth + 1);
            }
            return;
        }
    } else if (ty->kind != TY_TUPLE) {
        s->ok = false;
        return;
    }
    const Ty *const *parts;
    uint32_t count;
    if (!tl_parts(s->cx, ty, s->in, &parts, &count) || !count || !parts) {
        s->ok = false;
        return;
    }
    for (uint32_t i = 0; i < count && s->ok; ++i) {
        const TlInfo *part = tl_info(s->cx, parts[i], s->in);
        if (!part || !part->is.known || !part->fixed || parts[i] == ty) {
            s->ok = false;
            return;
        }
        if (!part->size) continue;
        uint32_t pos, next_off;
        if (!tl_field_offset(s->cx, ty, NULL, i, s->in, &pos) ||
            pos > info->size || part->size > info->size - pos ||
            !abi_add_u32(offset, pos, &next_off)) {
            s->ok = false;
            return;
        }
        scan_hfa(s, parts[i], next_off, depth + 1);
    }
}

static bool classify_struct(AbiBuild *b, const Ty *type, const GenSig *in, bool result, ForeignValue *v) {
    if (!v->size) return record(b, v, result);
    HfaScan scan = {.cx = b->cx, .in = in, .ok = true};
    scan_hfa(&scan, type, 0, 0);
    if (scan.ok && scan.count >= 1 && scan.count <= 4 &&
        (uint64_t)scan.count * scan.width == v->size) {
        AbiPiece *p = ONE_NEW_N(b->arena, AbiPiece, scan.count);
        for (uint32_t i = 0; i < scan.count; ++i)
            p[i] = (AbiPiece){.offset = i * scan.width, .size = (uint8_t)scan.width,
                              .width = (uint8_t)scan.width, .cls = scan.cls};
        v->pieces = p;
        v->count = scan.count;
        v->composite = true;
        return true;
    }
    return record(b, v, result);
}

static bool classify(AbiBuild *b, const Ty *type, AbiForeignSlot source,
                     bool result, ForeignValue *v) {
    if (!ty_known(type) || type->kind == TY_UNKNOWN) return false;
    const GenSig *in = b->subs ? b->in : abi_scope(b);
    const TlInfo *info = tl_info(b->cx, type, in);
    if (!info || !info->is.known || !info->fixed || !info->align ||
        (info->align & (info->align - 1))) return false;
    *v = (ForeignValue){.size = info->size, .align = info->align, .object = is_object(b->cx, type, in)};
    if (source.kind == ABI_F_HOMOGENEOUS) return homogeneous(b, v, source, result);
    if (source.member_count || source.members) return false;
    if (source.kind == ABI_F_RECORD) return record(b, v, result);
    if (source.kind != ABI_F_AUTO && source.kind != ABI_F_SIGNED && source.kind != ABI_F_UNSIGNED)
        return false;
    const Dcl *decl = ty_decl(type);
    if (source.kind == ABI_F_AUTO && decl && decl->kind == DCL_STRUCT) {
        AbiForeignKind narrow = known_narrow_scalar(b->cx, decl);
        if (narrow != ABI_F_AUTO) {
            source.kind = narrow;
        } else if (!v->object && !is_known_scalar_struct(b->cx, decl)) {
            if (!info->is.trivial) return false;
            /* Foreign non-record 4-byte wrappers (such as NS_OPTIONS(uint32_t, ...)) stay 4-byte scalars. */
            if (dcl_foreign(b->cx, decl) && v->size == 4 &&
                abi_shape(b->cx, b->arena, type, in, &v->pieces, &v->count) &&
                v->count == 1 && !v->pieces[0].offset && v->pieces[0].size == 4 &&
                v->pieces[0].width == 4 && v->pieces[0].cls == ABI_WORD)
                return true;
            return classify_struct(b, type, in, result, v);
        }
    }
    if (source.kind == ABI_F_AUTO && type->kind == TY_BUILTIN &&
        sv_starts_with_cstr(type->as.builtin, "Vec") && v->size > 16)
        return record(b, v, result);
    /* No value comes back: `()`, or the function does not return, such as `exit`. */
    if (!v->size) return result && ((type->kind == TY_TUPLE && !type->as.tuple.count) || ty_is_never(b->cx, type));
    if (!abi_shape(b->cx, b->arena, type, in, &v->pieces, &v->count) || v->count != 1)
        return false;
    const AbiPiece *p = v->pieces;
    if (p->offset || p->size != v->size || p->width != p->size) return false;
    if (p->cls == ABI_FLOAT || p->cls == ABI_VECTOR) return source.kind == ABI_F_AUTO;
    if (p->width >= 4) return true;
    /* Only a Boolean has unambiguous signedness after lowering. */
    if ((source.kind == ABI_F_AUTO && p->bits != 1) ||
        (source.kind == ABI_F_SIGNED && p->bits == 1)) return false;
    AbiPiece *extended = ONE_NEW(b->arena, AbiPiece);
    *extended = *p;
    extended->sign_extend = source.kind == ABI_F_SIGNED;
    extended->zero_extend = !extended->sign_extend;
    v->pieces = extended;
    return true;
}

/* A single aggregate cannot straddle the register/stack boundary. A
 * failed allocation exhausts that bank even for later small arguments. Among
 * unnamed arguments the members of a packed group are aligned like the group. */
static bool place_value(AbiBuild *b, const ForeignValue *v, bool tail, const AbiSpot **out) {
    if (!v->count) return true;
    AbiClass cls = v->pieces[0].cls;
    uint32_t *next = cls == ABI_FLOAT || cls == ABI_VECTOR ? &b->next_d : &b->next_x;
    if (v->count > 8 - *next) *next = 8;
    AbiSpot *spots = ONE_NEW_N(b->arena, AbiSpot, v->count);
    for (uint32_t i = 0; i < v->count; ++i) {
        uint32_t width = v->pieces[i].width;
        if (tail && width > 8 && v->align <= 8 ? !abi_spill(b, width, 8, spots + i)
                                               : !abi_place(b, v->pieces[i], spots + i)) return false;
    }
    *out = spots;
    return true;
}

static bool foreign_result(AbiBuild *b, uint32_t *first) {
    const IrSig *sig = types_of(b);
    AbiResults *r = &b->call->results;
    r->align = 1;
    const AbiForeign *facts = b->variadic_decl ? b->variadic_decl->foreign : sig->foreign;
    AbiForeignSlot source = facts ? facts->result : (AbiForeignSlot){0};
    if (!sig->result_count) return source.kind == ABI_F_AUTO && !source.member_count && !source.members;
    const IrSlotTy *slot = sig->results;
    ForeignValue v;
    if (sig->result_count != 1 || slot->conv < IR_OUT_OWNED || slot->conv > IR_INDIRECT_OUT ||
        !classify(b, slot->ty, source, true, &v)) return false;
    if (slot->conv == IR_OUT_AUTORELEASED &&
        (!v.object || v.indirect || v.count != 1 || v.size != 8 || v.pieces[0].cls != ABI_WORD)) return false;
    if (slot->conv == IR_INDIRECT_OUT) {
        *first = 1;
        return v.indirect && abi_add_word(b, ABI_ARG_ADDRESS, 0, 0, slot->ty, 8);
    }
    AbiResult *item = ONE_NEW(b->arena, AbiResult);
    *item = (AbiResult){.count = v.count, .size = v.size, .align = v.align};
    *r = (AbiResults){.slots = item, .count = 1, .pieces = v.pieces, .piece_count = v.count,
                      .size = v.size, .align = v.align, .indirect = v.indirect};
    if (v.indirect)
        return abi_add_word(b, ABI_ARG_RESULT_ADDRESS, UINT32_MAX, UINT32_MAX, NULL, 8) != NULL;
    AbiBuild returns = {.arena = b->arena};
    return place_value(&returns, &v, false, &r->spots);
}

static bool foreign_param(AbiBuild *b, uint32_t index, uint32_t first, bool tail) {
    const IrSig *sig = types_of(b);
    const IrSlotTy *slot = sig->params + index;
    const Ty *type = slot->ty;
    if (!ty_known(type) || type->kind == TY_UNKNOWN || slot->conv > IR_INDIRECT_ALIASABLE)
        return false;
    if (type->kind == TY_BLOCK_STORAGE &&
        (sig->rep != IR_REP_C || index || slot->conv != IR_INDIRECT_ALIASABLE)) return false;
    AbiForeignSlot source = {0};
    bool receiver = ir_sig_self(sig) == index;
    const IrSig *from = b->variadic_decl && !tail ? b->variadic_decl : sig;
    if (from->foreign && from->foreign->params)
        source = from->foreign->params[receiver ? ir_sig_self(from) : index];
    if (tail) {
        /* The input signature has already undergone default promotions.
         * Each unnamed argument starts at an eight-byte boundary. */
        b->next_x = b->next_d = 8;
        if (!abi_align_u32(b->stack, 8, &b->stack)) return false;
    }
    uint32_t ir_index = first + index;
    if (ir_conv_is_addr(slot->conv)) {
        if (receiver || source.kind != ABI_F_AUTO || source.member_count || source.members) return false;
        return abi_add_word(b, ABI_ARG_ADDRESS, index, ir_index, type, -1) != NULL;
    }
    ForeignValue v;
    if (!classify(b, type, source, false, &v)) return false;
    if (receiver && (source.kind != ABI_F_AUTO || v.indirect || v.count != 1 ||
                     v.pieces[0].cls != ABI_WORD || v.size != 8)) return false;
    if (v.indirect) {
        AbiArg *arg = abi_add_word(b, ABI_ARG_ADDRESS, index, ir_index, type, -1);
        if (!arg) return false;
        arg->temporary = true;
        return true;
    }
    if (tail && !v.composite &&
        (v.size < 4 || (v.count && v.pieces[0].cls == ABI_FLOAT && v.size < 8))) return false;
    AbiArg arg = {.kind = ABI_ARG_VALUE, .index = index, .ir_index = ir_index, .type = type,
                  .pieces = v.pieces, .count = v.count};
    if (!place_value(b, &v, tail, &arg.spots)) return false;
    *ONE_PUSH(b->arena, &b->args) = arg;
    return true;
}

static bool same_slot(AbiForeignSlot a, AbiForeignSlot b) {
    if (a.kind != b.kind || a.member_count != b.member_count || a.member_count > 4 ||
        (a.member_count && (!a.members || !b.members))) return false;
    for (uint32_t i = 0; i < a.member_count; ++i) {
        const AbiPiece *x = a.members + i, *y = b.members + i;
        if (x->cls != y->cls || x->size != y->size || x->offset != y->offset || x->width != y->width ||
            x->bits != y->bits || x->sign_extend != y->sign_extend || x->zero_extend != y->zero_extend)
            return false;
    }
    return true;
}

/* The instruction adds the promoted tail. Its optional copy of the
 * fixed facts cannot override the declaration or move the boundary. */
static bool matches_declaration(const IrSig *sig, const IrSig *decl) {
    const AbiForeign *a = sig->foreign, *d = decl->foreign;
    if (a && (!a->variadic || a->fixed_args != d->fixed_args || !same_slot(a->result, d->result)))
        return false;
    for (uint32_t i = 0; i < decl->result_count; ++i)
        if (sig->results[i].ty != decl->results[i].ty || sig->results[i].conv != decl->results[i].conv)
            return false;
    for (uint32_t i = 0; i < decl->param_count; ++i) {
        uint32_t j = i == ir_sig_self(decl) ? ir_sig_self(sig) : i;
        if (sig->params[j].ty != decl->params[i].ty || sig->params[j].conv != decl->params[i].conv)
            return false;
        if (a && !same_slot(a->params ? a->params[j] : (AbiForeignSlot){0},
                            d->params ? d->params[i] : (AbiForeignSlot){0})) return false;
    }
    return true;
}

bool abi_build_foreign(AbiBuild *b, bool variadic, uint32_t fixed_args) {
    const IrSig *sig = types_of(b);
    if (sig->async || sig->coro || sig->yield_count || sig->error || sig->witness_proto ||
        sig->caller_iso || sig->erased_iso || fixed_args > sig->param_count ||
        (b->call->sig->generics && sig->rep != IR_REP_OBJC_METHOD))
        return false;
    if (sig->foreign && sig->foreign->variadic &&
        (!variadic || sig->foreign->fixed_args != fixed_args)) return false;
    if (b->variadic_decl && !matches_declaration(sig, b->variadic_decl))
        return abi_fail(b, "variadic declaration", NULL, 0);
    b->call->is_c = true;
    uint32_t first = 0;
    if (!foreign_result(b, &first))
        return abi_fail(b, "result", sig->result_count == 1 ? sig->results : NULL, 0);
    uint32_t n = sig->param_count;
    if (sig->rep == IR_REP_OBJC_METHOD) {
        /* Self is last in IR and first in the integer argument bank.
         * It counts as explicit for the variadic boundary. */
        if (!n || (variadic && !fixed_args)) return false;
        --n;
        if (variadic) --fixed_args;
        if (!foreign_param(b, n, first, false)) return abi_fail(b, "parameter", &sig->params[n], n);
        if (!abi_add_word(b, ABI_ARG_SELECTOR, UINT32_MAX, UINT32_MAX, NULL, -1)) return false;
    } else if (sig->rep == IR_REP_BLOCK) {
        /* An invoke body instead uses IR_REP_C with explicit block storage. */
        if (!abi_add_word(b, ABI_ARG_BLOCK, UINT32_MAX, UINT32_MAX, NULL, -1)) return false;
    } else if (sig->rep != IR_REP_C) return false;
    for (uint32_t i = 0; i < n; ++i)
        if (!foreign_param(b, i, first, variadic && i >= fixed_args))
            return abi_fail(b, "parameter", &sig->params[i], i);
    if (b->call->sig->generics && !b->subs && !abi_add_self_generics(b))
        return abi_fail(b, "generic arguments", NULL, 0);
    return true;
}
