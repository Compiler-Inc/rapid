/*
 * layout.c: sizes of the types in the programs of this package. The real tl_info needs sym_rt_type, which is not written.
 */
#include "ir.h"
#include "sym.h"

static uint32_t round_up(uint32_t n, uint32_t align) { return (n + align - 1) / align * align; }

typedef struct Size { uint32_t size, align; bool trivial, spare, known; } Size;   /* spare: nil needs no byte more */

static Size plain(uint32_t size, bool trivial, bool spare) {
    return (Size){.size = size, .align = size > 8 ? 8 : size ? size : 1, .trivial = trivial, .spare = spare, .known = true};
}

static Size size_of(OneCx *cx, const Ty *t);

static void append(Size *all, Size part) {
    const uint32_t at = round_up(all->size, part.align);
    all->known &= part.known;
    all->trivial &= part.trivial;
    all->spare |= part.spare;
    all->size = at + part.size;
    if (part.align > all->align) all->align = part.align;
}

static Size optional(Size s) {
    if (!s.spare) s.size++;
    s.spare = false;
    return s;
}

static Size nominal(OneCx *cx, const Ty *t) {
    const Dcl *d = t->as.nominal.decl;
    DclList parts;
    if (d->kind == DCL_CLASS || d->kind == DCL_ACTOR) return plain(8, false, true);
    Size all = {.align = 1, .trivial = true, .known = true};
    if (d->kind == DCL_ENUM && (d->flags & DCL_F_OBJC)) return size_of(cx, dcl_resolve(cx, d->ast->as.type_decl.inherits[0], d));
    if (d->kind == DCL_ENUM) return dcl_cases(cx, d, &parts) ? plain(parts.count > 1, true, true) : (Size){0};
    if (dcl_is_known(cx, d, DCL_K_CHARACTER)) return plain(16, false, true);
    if (dcl_is_known(cx, d, DCL_K_STRING)) return plain(16, false, true);
    if (dcl_is_known(cx, d, DCL_K_ARRAY) || dcl_is_known(cx, d, DCL_K_DICTIONARY)) return plain(8, false, true);
    if (dcl_is_known(cx, d, DCL_K_BOOL)) return plain(1, true, true);
    if (!dcl_fields(cx, d, &parts)) return (Size){0};
    for (uint32_t i = 0; i < parts.count; i++) append(&all, size_of(cx, dcl_type(cx, parts.items[i])));
    return all;
}

static Size builtin(StrView name) {
    static const struct { const char *name; uint32_t size; bool spare; } known[] = {
        {"Int1", 1, true}, {"Int8", 1, false}, {"Int16", 2, false}, {"Int32", 4, false}, {"Int64", 8, false}, {"Word", 8, false},
        {"FPIEEE32", 4, false}, {"FPIEEE64", 8, false}, {"RawPointer", 8, true},
    };
    for (size_t i = 0; i < sizeof(known) / sizeof(*known); i++) {
        if (sv_eq_cstr(name, known[i].name)) return plain(known[i].size, true, known[i].spare);
    }
    return (Size){0};
}

static Size existential(const Ty *t) {
    uint32_t tables = 0;
    bool error = false;
    for (uint32_t i = 0; i < t->as.exist.proto_count; i++) {
        const Dcl *p = t->as.exist.protos[i];
        if (!(p->flags & (DCL_F_MARKER | DCL_F_OBJC))) tables++;
        error |= sv_eq_cstr(p->name, "Error");
    }
    if (error) return plain(8, false, true);
    return plain((t->as.exist.any_object || t->as.exist.superclass ? 8 : 32) + 8 * tables, false, true);
}

static Size size_of(OneCx *cx, const Ty *t) {
    const Ty *wrapped = ty_wrapped(cx, t);
    if (wrapped) return optional(size_of(cx, wrapped));
    switch (t->kind) {
        case TY_BUILTIN: return builtin(t->as.builtin);
        case TY_NOMINAL: return nominal(cx, t);
        case TY_EXIST: return existential(t);
        case TY_METATYPE: case TY_EXIST_META: return plain(8, true, true);
        case TY_REF: return plain(8, t->as.ref.kind == TY_REF_UNMANAGED, false);
        case TY_FUNC:
            if (t->as.func.rep == TY_REP_THICK) return plain(16, false, true);
            return plain(8, t->as.func.rep == TY_REP_C, true);
        case TY_LFUNC: {
            const IrRep rep = t->as.lfunc->rep;
            if (rep == IR_REP_THICK) return plain(16, false, true);
            return plain(8, rep != IR_REP_BLOCK, true);
        }
        case TY_TUPLE: {
            Size all = {.align = 1, .trivial = true, .known = true};
            for (uint32_t i = 0; i < t->as.tuple.count; i++) append(&all, size_of(cx, t->as.tuple.elems[i].type));
            return all;
        }
        default: return (Size){0};
    }
}

const TlInfo *tl_info(OneCx *cx, const Ty *t, const GenSig *sig) {
    (void)sig;
    const Size s = size_of(cx, t);
    TlInfo *info = ONE_NEW(cx->module->arena, TlInfo);
    *info = (TlInfo){.is = {.known = s.known, .trivial = s.trivial}, .fixed = true, .size = s.size, .align = s.align};
    return info;
}
