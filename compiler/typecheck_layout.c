#define _POSIX_C_SOURCE 200809L

#include "typecheck_internal.h"

/* Type layout and mangling queries. */

static uint32_t tc_align_up(uint32_t v, uint32_t a) {
    if (a <= 1u) return v;
    return (v + (a - 1u)) & ~(a - 1u);
}

static bool tc_type_layout_rec(TcContext *ctx, TcType *ty, int depth, TcTypeLayout *out) {
    memset(out, 0, sizeof(*out));
    if (!ty || depth > 16) return false;
    ty = ctx ? tc_unwrap_alias(ctx, tc_resolve(ctx, ty)) : ty;
    if (!ty) return false;

    switch (ty->kind) {
        case TC_TY_PRIM:
            switch (ty->as.prim) {
                case TC_PRIM_VOID:
                case TC_PRIM_NEVER:
                    out->size = 0; out->align = 1; out->stride = 1; out->xi_count = 0;
                    out->resolved = true; return true;
                case TC_PRIM_BOOL:
                    out->size = 1; out->align = 1; out->stride = 1; out->xi_count = 254;
                    out->resolved = true; return true;
                case TC_PRIM_INT8:
                    out->size = 1; out->align = 1; out->stride = 1; out->is_signed_int = true;
                    out->resolved = true; return true;
                case TC_PRIM_UINT8:
                    out->size = 1; out->align = 1; out->stride = 1; out->is_unsigned_int = true;
                    out->resolved = true; return true;
                case TC_PRIM_INT16:
                    out->size = 2; out->align = 2; out->stride = 2; out->is_signed_int = true;
                    out->resolved = true; return true;
                case TC_PRIM_UINT16:
                    out->size = 2; out->align = 2; out->stride = 2; out->is_unsigned_int = true;
                    out->resolved = true; return true;
                case TC_PRIM_INT32:
                    out->size = 4; out->align = 4; out->stride = 4; out->is_signed_int = true;
                    out->resolved = true; return true;
                case TC_PRIM_UINT32:
                    out->size = 4; out->align = 4; out->stride = 4; out->is_unsigned_int = true;
                    out->resolved = true; return true;
                case TC_PRIM_FLOAT:
                    out->size = 4; out->align = 4; out->stride = 4;
                    out->resolved = true; return true;
                case TC_PRIM_INT:
                case TC_PRIM_INT64:
                    out->size = 8; out->align = 8; out->stride = 8; out->is_signed_int = true;
                    out->resolved = true; return true;
                case TC_PRIM_UINT:
                case TC_PRIM_UINT64:
                    out->size = 8; out->align = 8; out->stride = 8; out->is_unsigned_int = true;
                    out->resolved = true; return true;
                case TC_PRIM_DOUBLE:
                case TC_PRIM_CGFLOAT:
                    out->size = 8; out->align = 8; out->stride = 8;
                    out->resolved = true; return true;
                case TC_PRIM_STRING:
                case TC_PRIM_CHARACTER:
                case TC_PRIM_SUBSTRING:
                    out->size = 16; out->align = 8; out->stride = 16;
                    out->xi_count = 0x7FFFFFFFu; out->is_nontrivial = true;
                    out->resolved = true; return true;
                case TC_PRIM_STATIC_STRING:
                    out->size = 17; out->align = 8; out->stride = 24;
                    out->xi_count = 0; out->is_nontrivial = false;
                    out->resolved = true; return true;
            }
            return false;

        case TC_TY_FUNC:
            out->size = 16;
            out->align = 8;
            out->stride = 16;
            out->xi_count = 0x7FFFFFFFu; /* fn_ptr == 0 extra inhabitant */
            out->is_nontrivial = true;
            out->is_closure = true;
            out->is_escaping = ty->as.func.is_escaping;
            out->is_sendable = ty->as.func.is_sendable;
            out->is_main_actor = ty->as.func.is_main_actor;
            out->is_async = ty->as.func.is_async;
            out->is_throws = ty->as.func.is_throws;
            out->resolved = true;
            return true;

        case TC_TY_OPTIONAL: {
            TcTypeLayout inner;
            if (!tc_type_layout_rec(ctx, ty->as.inner, depth + 1, &inner)) return false;
            *out = inner;
            out->is_signed_int = false;
            out->is_unsigned_int = false;
            if (inner.is_closure) {
                /* Exact Swift 6.4.4 ABI: Optional<Closure> is 16B/8A with fn_ptr == 0 nil. */
                out->size = 16;
                out->align = 8;
                out->stride = 16;
                out->xi_count = 0x7FFFFFFEu;
                out->is_closure = false;
                out->is_optional_closure = true;
                out->is_nontrivial = true;
            } else if (inner.xi_count > 0) {
                out->xi_count = inner.xi_count - 1u;
            } else {
                out->size = inner.size + 1u;
                out->align = inner.align ? inner.align : 1u;
                out->stride = tc_align_up(out->size, out->align);
                out->xi_count = 254u;
            }
            out->resolved = true;
            return true;
        }

        case TC_TY_ARRAY:
        case TC_TY_DICT:
        case TC_TY_SET:
        case TC_TY_METATYPE:
            out->size = 8;
            out->align = 8;
            out->stride = 8;
            out->xi_count = 0x7FFFFFFFu;
            out->is_nontrivial = (ty->kind != TC_TY_METATYPE);
            out->resolved = true;
            return true;

        case TC_TY_ANY:
            out->size = 32;
            out->align = 8;
            out->stride = 32;
            out->xi_count = 0x7FFFFFFFu;
            out->is_nontrivial = true;
            out->resolved = true;
            return true;

        case TC_TY_TUPLE: {
            uint32_t off = 0, max_al = 1;
            bool nt = false;
            for (uint32_t i = 0; i < ty->as.tuple.count; i++) {
                TcTypeLayout el;
                if (!tc_type_layout_rec(ctx, ty->as.tuple.elems[i].type, depth + 1, &el)) return false;
                uint32_t ea = el.align ? el.align : 1u;
                off = tc_align_up(off, ea);
                off += el.size;
                if (ea > max_al) max_al = ea;
                if (el.is_nontrivial) nt = true;
            }
            out->size = off;
            out->align = max_al;
            out->stride = tc_align_up(off, max_al);
            out->is_nontrivial = nt;
            out->resolved = true;
            return true;
        }

        case TC_TY_NOMINAL: {
            StrView nm = ty->as.nominal.name;
            out->is_sendable = ty->as.nominal.sendable_keypath;
            if (sv_eq_cstr(nm, "Unicode.Scalar") || sv_eq_cstr(nm, "UnicodeScalar")) {
                out->size = 4; out->align = 4; out->stride = 4;
                out->xi_count = 0; out->is_unsigned_int = true;
                out->resolved = true; return true;
            }
            if (sv_eq_cstr(nm, "StaticString")) {
                out->size = 17; out->align = 8; out->stride = 24;
                out->xi_count = 0; out->resolved = true; return true;
            }
            /* Check imported RMODs in O(1) first. */
            if (ctx) {
                char nbuf[256];
                if (nm.len > 0 && nm.len < sizeof(nbuf)) {
                    memcpy(nbuf, nm.ptr, nm.len);
                    nbuf[nm.len] = '\0';
                    for (uint32_t ri = 0; ri < ctx->rmod_count; ri++) {
                        uint32_t sz = 0, al = 0, st = 0, xi = 0;
                        bool nt = false;
                        if (rmod_resolve_type_layout(ctx->rmods[ri], nbuf, &sz, &al, &st, &xi, &nt)) {
                            out->size = sz; out->align = al; out->stride = st;
                            out->xi_count = xi; out->is_nontrivial = nt;
                            out->resolved = true; return true;
                        }
                    }
                }
                if (ty->as.nominal.type_def_idx != TC_NO_INDEX &&
                    ty->as.nominal.type_def_idx < ctx->typedef_count) {
                    const TcTypeDef *td = &ctx->typedefs[ty->as.nominal.type_def_idx];
                    if (td->kind == TC_NOM_CLASS || td->kind == TC_NOM_ACTOR) {
                        out->size = 8; out->align = 8; out->stride = 8;
                        out->xi_count = 0x7FFFFFFFu; out->is_nontrivial = true;
                        out->resolved = true; return true;
                    }
                    if (td->kind == TC_NOM_STRUCT) {
                        uint32_t off = 0, max_al = 1, xi = 0;
                        bool nt = false;
                        for (uint32_t i = 0; i < td->member_count; i++) {
                            const TcMemberDef *md = &td->members[i];
                            if ((md->kind != TC_MEM_VAR && md->kind != TC_MEM_LET) ||
                                md->is_static || md->is_computed) {
                                continue;
                            }
                            TcTypeLayout fl;
                            if (!tc_type_layout_rec(ctx, md->type, depth + 1, &fl)) return false;
                            uint32_t fa = fl.align ? fl.align : 1u;
                            off = tc_align_up(off, fa);
                            off += fl.size;
                            if (fa > max_al) max_al = fa;
                            if (fl.is_nontrivial) nt = true;
                            if (fl.xi_count > xi) xi = fl.xi_count;
                        }
                        out->size = off;
                        out->align = max_al;
                        out->stride = tc_align_up(off, max_al);
                        out->xi_count = xi;
                        out->is_nontrivial = nt;
                        out->resolved = true;
                        return true;
                    }
                }
            }
            return false;
        }
        default:
            return false;
    }
}

bool tc_type_layout(TcContext *ctx, TcType *ty, TcTypeLayout *out) {
    if (!out) return false;
    return tc_type_layout_rec(ctx, ty, 0, out);
}

bool tc_type_layout_from_name(TcContext *ctx, const char *type_name, TcTypeLayout *out) {
    if (!out || !type_name || !type_name[0]) return false;
    memset(out, 0, sizeof(*out));

    bool is_esc = false, is_send = false, is_main = false, is_async = false, is_throws = false, is_opt = false;
    if (rmod_parse_func_type_str(type_name, &is_esc, &is_send, &is_main, &is_async, &is_throws, &is_opt)) {
        out->size = 16;
        out->align = 8;
        out->stride = 16;
        out->xi_count = is_opt ? 0x7FFFFFFEu : 0x7FFFFFFFu;
        out->is_nontrivial = true;
        out->is_closure = !is_opt;
        out->is_optional_closure = is_opt;
        out->is_escaping = is_esc;
        out->is_sendable = is_send;
        out->is_main_actor = is_main;
        out->is_async = is_async;
        out->is_throws = is_throws;
        out->resolved = true;
        return true;
    }

    uint32_t sz = 0, al = 0, st = 0, xi = 0;
    bool nt = false;
    if (ctx) {
        for (uint32_t ri = 0; ri < ctx->rmod_count; ri++) {
            if (rmod_resolve_type_layout(ctx->rmods[ri], type_name, &sz, &al, &st, &xi, &nt)) {
                out->size = sz; out->align = al; out->stride = st;
                out->xi_count = xi; out->is_nontrivial = nt;
                out->resolved = true;
                return true;
            }
        }
    }
    if (rmod_resolve_type_layout(NULL, type_name, &sz, &al, &st, &xi, &nt)) {
        out->size = sz; out->align = al; out->stride = st;
        out->xi_count = xi; out->is_nontrivial = nt;
        out->resolved = true;
        return true;
    }
    return false;
}

static bool tc_mangle_rec(const TcType *ty, char *buf, size_t cap, size_t *pos) {
    if (!ty || !buf || cap == 0) return false;
    switch (ty->kind) {
        case TC_TY_PRIM:
            switch (ty->as.prim) {
                case TC_PRIM_VOID:          tc_fmt_append(buf, cap, pos, "y"); return true;
                case TC_PRIM_NEVER:         tc_fmt_append(buf, cap, pos, "s5NeverO"); return true;
                case TC_PRIM_BOOL:          tc_fmt_append(buf, cap, pos, "Sb"); return true;
                case TC_PRIM_INT:           tc_fmt_append(buf, cap, pos, "Si"); return true;
                case TC_PRIM_INT8:          tc_fmt_append(buf, cap, pos, "s4Int8V"); return true;
                case TC_PRIM_INT16:         tc_fmt_append(buf, cap, pos, "s5Int16V"); return true;
                case TC_PRIM_INT32:         tc_fmt_append(buf, cap, pos, "s5Int32V"); return true;
                case TC_PRIM_INT64:         tc_fmt_append(buf, cap, pos, "s5Int64V"); return true;
                case TC_PRIM_UINT:          tc_fmt_append(buf, cap, pos, "Su"); return true;
                case TC_PRIM_UINT8:         tc_fmt_append(buf, cap, pos, "s5UInt8V"); return true;
                case TC_PRIM_UINT16:        tc_fmt_append(buf, cap, pos, "s6UInt16V"); return true;
                case TC_PRIM_UINT32:        tc_fmt_append(buf, cap, pos, "s6UInt32V"); return true;
                case TC_PRIM_UINT64:        tc_fmt_append(buf, cap, pos, "s6UInt64V"); return true;
                case TC_PRIM_DOUBLE:        tc_fmt_append(buf, cap, pos, "Sd"); return true;
                case TC_PRIM_FLOAT:         tc_fmt_append(buf, cap, pos, "Sf"); return true;
                case TC_PRIM_CGFLOAT:       tc_fmt_append(buf, cap, pos, "12CoreGraphics7CGFloatV"); return true;
                case TC_PRIM_STRING:        tc_fmt_append(buf, cap, pos, "SS"); return true;
                case TC_PRIM_CHARACTER:     tc_fmt_append(buf, cap, pos, "SJ"); return true;
                case TC_PRIM_SUBSTRING:     tc_fmt_append(buf, cap, pos, "Ss"); return true;
                case TC_PRIM_STATIC_STRING: tc_fmt_append(buf, cap, pos, "s12StaticStringV"); return true;
            }
            return false;
        case TC_TY_OPTIONAL:
            if (!tc_mangle_rec(ty->as.inner, buf, cap, pos)) return false;
            tc_fmt_append(buf, cap, pos, "Sg");
            return true;
        case TC_TY_ARRAY:
            tc_fmt_append(buf, cap, pos, "Say");
            if (!tc_mangle_rec(ty->as.inner, buf, cap, pos)) return false;
            tc_fmt_append(buf, cap, pos, "G");
            return true;
        case TC_TY_SET:
            tc_fmt_append(buf, cap, pos, "Shy");
            if (!tc_mangle_rec(ty->as.inner, buf, cap, pos)) return false;
            tc_fmt_append(buf, cap, pos, "G");
            return true;
        case TC_TY_DICT:
            tc_fmt_append(buf, cap, pos, "SDy");
            if (!tc_mangle_rec(ty->as.dict.key, buf, cap, pos)) return false;
            if (!tc_mangle_rec(ty->as.dict.val, buf, cap, pos)) return false;
            tc_fmt_append(buf, cap, pos, "G");
            return true;
        case TC_TY_NOMINAL:
            if (sv_eq_cstr(ty->as.nominal.name, "Unicode.Scalar") ||
                sv_eq_cstr(ty->as.nominal.name, "UnicodeScalar")) {
                tc_fmt_append(buf, cap, pos, "s7UnicodeO6ScalarV");
                return true;
            }
            if (sv_eq_cstr(ty->as.nominal.name, "StaticString")) {
                tc_fmt_append(buf, cap, pos, "s12StaticStringV");
                return true;
            }
            return false;
        case TC_TY_FUNC:
            if (!tc_mangle_rec(ty->as.func.ret, buf, cap, pos)) return false;
            if (ty->as.func.param_count == 0) {
                tc_fmt_append(buf, cap, pos, "y");
            } else if (ty->as.func.param_count == 1) {
                if (!tc_mangle_rec(ty->as.func.params[0].type, buf, cap, pos)) return false;
            } else {
                for (uint32_t i = 0; i < ty->as.func.param_count; i++) {
                    if (!tc_mangle_rec(ty->as.func.params[i].type, buf, cap, pos)) return false;
                    if (i == 0) tc_fmt_append(buf, cap, pos, "_");
                }
                tc_fmt_append(buf, cap, pos, "t");
            }
            if (ty->as.func.is_async) tc_fmt_append(buf, cap, pos, "Ya");
            if (ty->as.func.is_sendable) tc_fmt_append(buf, cap, pos, "Yb");
            if (ty->as.func.is_throws) tc_fmt_append(buf, cap, pos, "K");
            if (ty->as.func.is_main_actor) tc_fmt_append(buf, cap, pos, "ScMYc");
            tc_fmt_append(buf, cap, pos, ty->as.func.is_escaping ? "c" : "c");
            return true;
        default:
            return false;
    }
}

bool tc_type_mangle_stdlib(const TcType *ty, char *buf, size_t cap) {
    if (!ty || !buf || cap == 0) return false;
    buf[0] = '\0';
    size_t pos = 0;
    return tc_mangle_rec(ty, buf, cap, &pos) && pos < cap;
}
