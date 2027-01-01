#include "abi_internal.h"
#include "sdk_image.h"
#include "sym_rt.h"

#include <string.h>

/* Keep logical size separate from the width used for register allocation.
 * Integer fields in one eight-byte word can share a register, including
 * padding between them. Floating-point fields keep their own lanes. */
typedef struct Part {
    const Ty *ty;                      /* NULL: `size` bytes that only their number is known of */
    uint32_t offset, size, c_lanes;    /* C array elements can have fewer lanes than their storage */
} Part;

typedef struct Shape {
    OneCx *cx;
    Arena *arena;
    const GenSig *in;
    ONE_VEC(AbiPiece) pieces;
    ONE_VEC(uint32_t) vec_tags;
    ONE_VEC(Part) work;
} Shape;

static bool leaf_tag(Shape *s, AbiClass cls, uint32_t offset, uint32_t size, uint8_t bits, uint32_t vec_tag) {
    if (!size || size > 16 || size > UINT32_MAX - offset) return false;
    AbiPiece *p = NULL;
    uint32_t start = offset, end = offset + size;
    if (cls == ABI_WORD) {
        if (offset / 8 != (end - 1) / 8) return false;
        if (s->pieces.count) {
            AbiPiece *previous = &s->pieces.items[s->pieces.count - 1];
            if (previous->cls == ABI_WORD && previous->offset / 8 == offset / 8) {
                start = previous->offset;
                p = previous;
                bits = 0;
            }
        }
    }
    uint32_t width = 1;
    while (start / width != (end - 1) / width) {
        if (width == 16) return false;
        width *= 2;
    }
    start &= ~(width - 1);
    /* A rounded integer lane may overlap a preceding half. Optimized
     * callers can leave the integer undefined for this layout. */
    uint32_t before = s->pieces.count - (p != NULL);
    if (before) {
        const AbiPiece *prev = &s->pieces.items[before - 1];
        if (prev->offset + prev->size > start) return false;
    }
    if (!p) {
        p = ONE_PUSH(s->arena, &s->pieces);
        *ONE_PUSH(s->cx->scratch, &s->vec_tags) = vec_tag;
    }
    *p = (AbiPiece){.offset = start, .size = (uint8_t)(end - start),
                    .width = (uint8_t)width, .bits = bits, .cls = cls};
    return true;
}

static bool leaf(Shape *s, AbiClass cls, uint32_t offset, uint32_t size, uint8_t bits) {
    return leaf_tag(s, cls, offset, size, bits, 0);
}

static bool integer_storage(Shape *s, uint32_t offset, uint32_t size) {
    while (size) {
        uint32_t n = 8 - offset % 8;
        if (n > size) n = size;
        if (!leaf(s, ABI_WORD, offset, n, 0)) return false;
        offset += n;
        size -= n;
    }
    return true;
}

static bool decimal(StrView *v, uint32_t *out) {
    uint32_t n = 0;
    while (v->len && v->ptr[0] >= '0' && v->ptr[0] <= '9') {
        unsigned digit = (unsigned)(v->ptr[0] - '0');
        if (n > (UINT32_MAX - digit) / 10) return false;
        n = n * 10 + digit;
        ++v->ptr;
        --v->len;
    }
    *out = n;
    return n != 0;
}

static bool eat(StrView *s, const char *literal) {
    if (!sv_starts_with_cstr(*s, literal)) return false;
    uint32_t len = (uint32_t)strlen(literal);
    s->ptr += len;
    s->len -= len;
    return true;
}

/* An imported vector field retains its C lane count, including through
 * arrays. A pointer to a vector also carries the attribute in its type. */
static bool field_lanes(Shape *s, const Dcl *field, uint32_t size, uint32_t *lanes) {
    const SdkForeign *f = field ? dcl_foreign(s->cx, field) : NULL;
    if (!f || f->kind != SDK_FOREIGN_FIELD || !f->c_type || strpbrk(f->c_type, "*^")) return true;
    static const char attr[] = "__attribute__((ext_vector_type(";
    const char *p = strstr(f->c_type, attr);
    if (!p) return true;
    StrView count = sv_from_cstr(p + sizeof attr - 1);
    return (!f->size || f->size == size) && decimal(&count, lanes) && eat(&count, ")))");
}

/* A native three-lane value has four lanes in its builtin. A C field
 * with the same storage contributes just three to the Swift call. Take
 * complete 16- or 8-byte vectors first, then the remaining scalars. */
static bool vector_pieces(Shape *s, uint32_t pos, uint32_t lanes, uint32_t bytes, bool fp) {
    for (uint32_t left = lanes * bytes; left;) {
        uint32_t n = left >= 16 ? 16 : left >= 8 ? 8 : bytes;
        AbiClass cls = n > bytes ? ABI_VECTOR : fp ? ABI_FLOAT : ABI_WORD;
        uint32_t tag = cls == ABI_VECTOR ? ((uint32_t)fp | (bytes << 1) | ((n / bytes) << 8)) : 0;
        if (!leaf_tag(s, cls, pos, n, 0, tag)) return false;
        pos += n;
        left -= n;
    }
    return true;
}

static bool builtin(Shape *s, StrView name, uint32_t pos, uint32_t size, uint32_t c_lanes) {
    if (c_lanes && !sv_starts_with_cstr(name, "Vec")) return false;
    if (sv_eq_cstr(name, "Word") || sv_eq_cstr(name, "RawPointer") ||
        sv_eq_cstr(name, "NativeObject") || sv_eq_cstr(name, "UnknownObject") ||
        sv_eq_cstr(name, "BridgeObject") || sv_eq_cstr(name, "Job") ||
        sv_eq_cstr(name, "RawUnsafeContinuation"))
        return size == 8 && leaf(s, ABI_WORD, pos, 8, 0);
    if (sv_eq_cstr(name, "Executor") || sv_eq_cstr(name, "ImplicitActor") || sv_eq_cstr(name, "IntLiteral"))
        return size == 16 && integer_storage(s, pos, size);

    uint32_t lanes = 1, bits;
    bool vector = eat(&name, "Vec");
    if (vector && (!decimal(&name, &lanes) || !eat(&name, "x") || lanes < 2 ||
                   (lanes & (lanes - 1)))) return false;
    bool fp = eat(&name, "FPIEEE");
    if ((!fp && !eat(&name, "Int")) || !decimal(&name, &bits) || name.len) return false;
    if (!vector && !fp && bits == 1) return size == 1 && leaf(s, ABI_WORD, pos, 1, 1);
    if (!vector && !fp && bits == 128) return size == 16 && leaf(s, ABI_PAIR, pos, 16, 0);
    if ((fp && bits < 16) || (bits != 8 && bits != 16 && bits != 32 && bits != 64) ||
        (uint64_t)lanes * (bits / 8) != size) return false;
    if (!vector) return leaf(s, fp ? ABI_FLOAT : ABI_WORD, pos, size, 0);
    if (c_lanes && c_lanes != lanes && !(c_lanes == 3 && lanes == 4)) return false;
    return vector_pieces(s, pos, c_lanes ? c_lanes : lanes, bits / 8, fp);
}

static const TlInfo *loadable(Shape *s, const Ty *ty) {
    if (!ty || ty->kind == TY_UNKNOWN || ty->kind == TY_FUNC ||
        (ty->flags & TY_HAS_UNKNOWN)) return NULL;
    const TlInfo *info = tl_info(s->cx, ty, s->in);
    if (!info || !info->is.known || info->is.address_only || !info->fixed ||
        !info->align || (info->align & (info->align - 1))) return NULL;
    return info;
}

static bool flatten_part(Shape *s, Part part);

typedef struct UnionSpan {
    uint32_t start, end;
    AbiPiece piece;
    uint32_t vec_tag;
    bool opaque;
} UnionSpan;

static bool same_union_span(const UnionSpan *a, const UnionSpan *b) {
    return !a->opaque && !b->opaque &&
           a->start == b->start && a->end == b->end &&
           a->piece.cls == b->piece.cls && a->piece.width == b->piece.width &&
           a->piece.bits == b->piece.bits && a->vec_tag == b->vec_tag;
}

static void merge_union_spans(Arena *scratch, const UnionSpan *a, uint32_t na,
                              const UnionSpan *b, uint32_t nb,
                              UnionSpan **out, uint32_t *out_count) {
    ONE_VEC(UnionSpan) res = {0};
    uint32_t ia = 0, ib = 0;
    while (ia < na || ib < nb) {
        if (ia < na && (ib == nb || a[ia].end <= b[ib].start)) {
            *ONE_PUSH(scratch, &res) = a[ia++];
            continue;
        }
        if (ib < nb && (ia == na || b[ib].end <= a[ia].start)) {
            *ONE_PUSH(scratch, &res) = b[ib++];
            continue;
        }
        if (same_union_span(&a[ia], &b[ib])) {
            *ONE_PUSH(scratch, &res) = a[ia++];
            ++ib;
            continue;
        }
        uint32_t lo = a[ia].start < b[ib].start ? a[ia].start : b[ib].start;
        uint32_t hi = a[ia].end > b[ib].end ? a[ia].end : b[ib].end;
        ++ia;
        ++ib;
        for (;;) {
            bool grew = false;
            while (ia < na && a[ia].start < hi) {
                if (a[ia].end > hi) { hi = a[ia].end; grew = true; }
                ++ia;
            }
            while (ib < nb && b[ib].start < hi) {
                if (b[ib].end > hi) { hi = b[ib].end; grew = true; }
                ++ib;
            }
            if (!grew) break;
        }
        *ONE_PUSH(scratch, &res) = (UnionSpan){.start = lo, .end = hi, .opaque = true};
    }
    *out = res.items;
    *out_count = res.count;
}

/* A C union overlays its fields at offset 0. Ranges where every covering
 * field agrees on the same non-word piece stay typed (e.g. float/double/
 * vector/i128); conflicting or unrepresented ranges lower to integer words. */
static bool visit_union(Shape *s, const Ty *ty, const Dcl *decl,
                        uint32_t offset, uint32_t size, uint32_t align) {
    if (size > 64) return integer_storage(s, offset, size);
    DclList members;
    if (!dcl_members(s->cx, decl, &members)) return integer_storage(s, offset, size);
    UnionSpan *cur = NULL;
    uint32_t cur_count = 0, fields = 0, max_end = 0;
    for (uint32_t i = 0; i < members.count; ++i) {
        const Dcl *m = members.items[i];
        if (m->kind != DCL_VAR || (m->flags & DCL_F_STATIC)) continue;
        const SdkForeign *f = dcl_foreign(s->cx, m);
        if (!f || f->kind != SDK_FOREIGN_FIELD) continue;
        if (f->flags & SDK_FOREIGN_BITFIELD) return integer_storage(s, offset, size);
        const Ty *ft = tl_field_type(s->cx, ty, m, s->in);
        const TlInfo *fi = loadable(s, ft);
        if (!fi || ft == ty || fi->size > size) return integer_storage(s, offset, size);
        if (fi->size > max_end) max_end = fi->size;
        uint32_t lanes = 0;
        if (!field_lanes(s, m, fi->size, &lanes)) return integer_storage(s, offset, size);
        Shape ms = {.cx = s->cx, .arena = s->cx->scratch, .in = s->in};
        if (fi->size && !flatten_part(&ms, (Part){ft, 0, fi->size, lanes}))
            return integer_storage(s, offset, size);
        UnionSpan *spans = ms.pieces.count ? ONE_NEW_N(s->cx->scratch, UnionSpan, ms.pieces.count) : NULL;
        for (uint32_t j = 0; j < ms.pieces.count; ++j) {
            AbiPiece p = ms.pieces.items[j];
            spans[j] = (UnionSpan){.start = p.offset, .end = p.offset + p.size,
                                   .piece = p, .vec_tag = ms.vec_tags.items[j],
                                   .opaque = p.cls == ABI_WORD};
        }
        if (!fields++) {
            cur = spans;
            cur_count = ms.pieces.count;
        } else {
            merge_union_spans(s->cx->scratch, cur, cur_count, spans, ms.pieces.count, &cur, &cur_count);
        }
    }
    uint32_t rounded_end = 0;
    if (!fields || !cur_count || !abi_align_u32(max_end, align, &rounded_end) || rounded_end < size)
        return integer_storage(s, offset, size);
    for (uint32_t i = 0; i < cur_count; ++i) {
        const UnionSpan *sp = &cur[i];
        if (sp->opaque || (sp->piece.width && (offset + sp->piece.offset) % sp->piece.width != 0)) {
            if (!integer_storage(s, offset + sp->start, sp->end - sp->start)) return false;
        } else {
            if (!leaf_tag(s, sp->piece.cls, offset + sp->piece.offset,
                          sp->piece.size, sp->piece.bits, sp->vec_tag)) return false;
        }
    }
    return true;
}

/* Bit fields count as bytes without a type. Unnamed nested aggregates carry
 * their declaration in `b->type`. In reverse, since the last one is visited first. */
static bool visit_bytes(Shape *s, const Ty *ty, uint32_t offset, uint32_t size, const SymBytes *bytes, uint32_t count) {
    for (uint32_t i = count; i-- > 0;) {
        const SymBytes *b = &bytes[i];
        const Ty *type = b->field ? tl_field_type(s->cx, ty, b->field, s->in)
                                  : b->type ? dcl_self_type(s->cx, b->type) : NULL;
        const TlInfo *part = type ? loadable(s, type) : NULL;
        const uint32_t n = part ? part->size : b->size;
        if (((b->field || b->type) && !part) || b->at > size || n > size - b->at) return false;
        uint32_t lanes = 0;
        if (!field_lanes(s, b->field, n, &lanes)) return false;
        if (n) {
            const bool unaligned = part && part->align && ((offset + b->at) % part->align != 0);
            *ONE_PUSH(s->cx->scratch, &s->work) = (Part){unaligned ? NULL : type, offset + b->at, n, lanes};
        }
    }
    return count > 0;
}

static bool has_shared_c_field(OneCx *cx, const Dcl *decl) {
    DclList members;
    if (!dcl_members(cx, decl, &members)) return false;
    for (uint32_t i = 0; i < members.count; ++i) {
        const Dcl *m = members.items[i];
        if (m->kind != DCL_VAR || (m->flags & DCL_F_STATIC)) continue;
        const SdkForeign *f = dcl_foreign(cx, m);
        DclStorage st;
        if (!f || f->kind != SDK_FOREIGN_FIELD || !dcl_storage(cx, m, &st)) continue;
        if (st.maybe_stored && !(f->flags & SDK_FOREIGN_BITFIELD)) return true;
    }
    return false;
}

static bool visit(Shape *s, const Ty *ty, uint32_t offset, const TlInfo *layout, uint32_t c_lanes) {
    uint32_t size = layout->size;
    DclList fields = {0};
    bool c_struct = false;
    if (size > UINT32_MAX - offset || layout->raw_layout) return false;
    if (ty->kind == TY_METATYPE || ty->kind == TY_EXIST_META) {
        if (ty->meta == TY_META_NONE) return false;
        if (ty->meta == TY_META_THIN) return ty->kind == TY_METATYPE && !size;
        return size >= 8 && size % 8 == 0 && integer_storage(s, offset, size);
    }
    if (!size) return true;
    if (layout->is.single_ref)
        return size == 8 && leaf(s, ABI_WORD, offset, size, 0);
    switch (ty->kind) {
    case TY_BUILTIN:
        return builtin(s, ty->as.builtin, offset, size, c_lanes);
    case TY_EXIST:
        /* The class bound can come from the protocol itself. Layout has
         * already excluded opaque containers that travel by address. */
        return !(size % 8) && integer_storage(s, offset, size);
    case TY_REF: /* loadable, so not weak: the pointer and any witness tables */
        return ty->as.ref.kind != TY_REF_WEAK && !(size % 8) && integer_storage(s, offset, size);
    case TY_LFUNC:
        if (!ty->as.lfunc || (size != 8 && size != 16)) return false;
        return integer_storage(s, offset, size);
    case TY_NOMINAL: {
        const Dcl *decl = ty->as.nominal.decl;
        if (!decl) return false;
        if (decl->kind == DCL_ENUM) {
            const TlEnum *en = tl_enum(s->cx, ty, s->in);
            if (!en || !en->case_count || !en->cases || en->payload_size > size) return false;
            if (en->case_count == 1 && en->cases[0].payload) {
                const Ty *payload = en->cases[0].payload;
                const TlInfo *part = loadable(s, payload);
                if (!part || part->size != size || payload == ty) return false;
                *ONE_PUSH(s->cx->scratch, &s->work) = (Part){payload, offset, size, c_lanes};
                return true;
            }
            return integer_storage(s, offset, size);
        }
        if (decl->kind != DCL_STRUCT) return false;
        const SdkForeign *c = dcl_foreign(s->cx, decl);
        const SymBytes *bytes;
        uint32_t n;
        if (c) {
            c_struct = true;
            if (c->kind == SDK_FOREIGN_UNION)
                return visit_union(s, ty, decl, offset, size, layout->align);
            if (sym_c_bytes(s->cx, decl, &bytes, &n))
                return visit_bytes(s, ty, offset, size, bytes, n);
            if (c->kind == SDK_FOREIGN_STRUCT && c->size && c->align && has_shared_c_field(s->cx, decl))
                return integer_storage(s, offset, size);
            if (!dcl_fields(s->cx, decl, &fields)) return false;
        }
        break;
    }
    case TY_TUPLE: break;
    default: return false;
    }
    const Ty *const *parts;
    uint32_t count;
    if (!tl_parts(s->cx, ty, s->in, &parts, &count) || !count || !parts) return false;
    if ((fields.items && fields.count != count) || (c_lanes && ty->kind != TY_TUPLE && count != 1)) return false;
    /* LIFO visits memory order without growing the C stack. Zero-sized
     * elements do not create pieces or separate neighbouring bytes. */
    uint32_t limit = size, before = s->work.count;
    for (uint32_t i = count; i-- > 0;) {
        uint32_t pos;
        const TlInfo *part = loadable(s, parts[i]);
        if (!part || parts[i] == ty) return false;
        if (!part->size) continue;
        if (!tl_field_offset(s->cx, ty, NULL, i, s->in, &pos) ||
            pos > limit || part->size > limit - pos) return false;
        if ((offset + pos) % part->align) {
            if (!c_struct) return false;
            limit = pos;
            *ONE_PUSH(s->cx->scratch, &s->work) = (Part){NULL, offset + pos, part->size, 0};
            continue;
        }
        limit = pos;
        uint32_t lanes = c_lanes;
        if (fields.items && !field_lanes(s, fields.items[i], part->size, &lanes)) return false;
        *ONE_PUSH(s->cx->scratch, &s->work) = (Part){parts[i], offset + pos, part->size, lanes};
    }
    return s->work.count > before;
}

static bool drain_work(Shape *s) {
    while (s->work.count) {
        Part part = s->work.items[--s->work.count];
        if (!part.ty) {
            if (!integer_storage(s, part.offset, part.size)) return false;
            continue;
        }
        const TlInfo *item = loadable(s, part.ty);
        if (!item || !visit(s, part.ty, part.offset, item, part.c_lanes)) return false;
    }
    return true;
}

static bool flatten_part(Shape *s, Part part) {
    *ONE_PUSH(s->cx->scratch, &s->work) = part;
    return drain_work(s);
}

static bool flatten(Shape *s, const Ty *ty, uint32_t offset, const TlInfo *info) {
    if (!visit(s, ty, offset, info, 0)) return false;
    return drain_work(s);
}

bool abi_shape(OneCx *cx, Arena *arena, const Ty *ty, const GenSig *in,
               const AbiPiece **pieces, uint32_t *count) {
    if (!pieces || !count) return false;
    *pieces = NULL;
    *count = 0;
    if (!cx || !cx->scratch || !arena) return false;
    Shape s = {.cx = cx, .arena = arena, .in = in};
    const TlInfo *info = loadable(&s, ty);
    if (!info || !flatten(&s, ty, 0, info)) return false;
    *pieces = s.pieces.items;
    *count = s.pieces.count;
    return true;
}

bool abi_explode(OneCx *cx, const Ty *ty, const GenSig *in,
                 const AbiPiece **pieces, uint32_t *count) {
    return abi_shape(cx, cx ? cx->arena : NULL, ty, in, pieces, count);
}

/* Only direct results contribute bytes. The callers of (UInt8, @out T,
 * UInt8) receive a single i16 and supply one separate address for T.
 * A piece can therefore intersect several result slices. */
bool abi_native_results(AbiBuild *b, const IrSlotTy *slots, uint32_t count, AbiResults *out) {
    *out = (AbiResults){.align = 1};
    if (!count) return true;
    if (!slots) return false;
    Shape s = {.cx = b->cx, .arena = b->arena, .in = abi_scope(b)};
    AbiResult *direct = ONE_NEW_N(b->arena, AbiResult, count);
    for (uint32_t i = 0; i < count; ++i) {
        const IrSlotTy *slot = slots + i;
        const char *part = slots == b->call->sig->results ? "result" : slots == b->call->sig->error ? "error" : "yield";
        if (!slot->ty || slot->conv < IR_OUT_OWNED || slot->conv > IR_PACK_OUT)
            return abi_fail(b, part, slot, i);
        if (ir_conv_is_addr(slot->conv)) continue;
        if (ir_conv_is_direct_addr(slot->conv)) {
            if (!abi_align_u32(out->size, 8, &out->size)) return abi_fail(b, part, slot, i);
            AbiResult *r = &direct[out->count++];
            r->index = i;
            r->offset = out->size;
            r->align = 8;
            r->size = 8;
            if (8 > out->align) out->align = 8;
            if (!abi_add_u32(out->size, 8, &out->size)) return abi_fail(b, part, slot, i);
            AbiPiece p = abi_word();
            p.offset = r->offset;
            *ONE_PUSH(b->arena, &s.pieces) = p;
            continue;
        }
        const TlInfo *info = loadable(&s, slot->ty);
        if (!info || !abi_align_u32(out->size, info->align, &out->size)) return abi_fail(b, part, slot, i);
        AbiResult *r = &direct[out->count++];
        r->index = i;
        r->offset = out->size;
        r->align = info->align;
        r->size = info->size;
        if (r->align > out->align) out->align = r->align;
        if (!abi_add_u32(out->size, r->size, &out->size) ||
            !flatten(&s, slot->ty, r->offset, info)) return abi_fail(b, part, slot, i);
    }
    out->slots = direct;
    out->pieces = s.pieces.items;
    out->piece_count = s.pieces.count;
    uint32_t first = 0;
    for (uint32_t i = 0; i < out->count; ++i) {
        AbiResult *r = direct + i;
        while (first < out->piece_count &&
               out->pieces[first].offset + out->pieces[first].size <= r->offset) ++first;
        r->first = first;
        if (!r->size) continue;
        uint32_t past = first;
        while (past < out->piece_count && out->pieces[past].offset < r->offset + r->size)
            ++past;
        r->count = past - first;
        if (!r->count) return false;
    }
    out->indirect = abi_needs_memory(out->pieces, out->piece_count);
    if (out->indirect || !out->piece_count) return true;
    AbiSpot *spots = ONE_NEW_N(b->arena, AbiSpot, out->piece_count);
    out->spots = spots;
    AbiBuild returns = {0};
    for (uint32_t i = 0; i < out->piece_count; ++i)
        if (!abi_place(&returns, out->pieces[i], spots + i) || spots[i].where == ABI_STACK)
            return false;
    return true;
}
