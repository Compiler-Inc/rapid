#define _POSIX_C_SOURCE 200809L

#include "typecheck_image.h"

/* Facts about types that messages and lookups do not need, but later stages do: compositions, the
 * identity of `some` types, how parameters are passed, and where a generic parameter is declared. */

/* ---- Compositions ---- */

enum { MAX_PARTS = 16 };

typedef struct Parts {
    TcType *items[MAX_PARTS];
    uint32_t count;
    uint8_t marks;  /* TC_EXIST_* */
    bool unknown;
} Parts;

static uint8_t marker(const AstType *part) {
    if (part->kind != TYPE_NAMED || part->as.named.base) return 0;
    StrView name = part->as.named.name.name;
    if (sv_eq_cstr(name, "Sendable")) return TC_EXIST_SENDABLE;
    if (sv_eq_cstr(name, "AnyObject")) return TC_EXIST_ANY_OBJECT;
    if (sv_eq_cstr(name, "Copyable") || sv_eq_cstr(name, "SendableMetatype") ||
        sv_eq_cstr(name, "Escapable") || sv_eq_cstr(name, "BitwiseCopyable")) return TC_EXIST_OTHER_MARKER;
    return 0;
}

/* `~Copyable` and `~Escapable`; of any other `~P` only that there is one. */
static uint8_t suppressed(StrView name) {
    if (sv_starts_with_cstr(name, "Swift.")) name = sv_make(name.ptr + 6, name.len - 6);
    return (uint8_t)(TC_EXIST_SUPPRESSED | (sv_eq_cstr(name, "Copyable") ? TC_EXIST_NOT_COPYABLE
                                         : sv_eq_cstr(name, "Escapable") ? TC_EXIST_NOT_ESCAPABLE : 0));
}

static void add_part(TcContext *ctx, Parts *parts, TcType *ty) {
    parts->marks |= ty->exist;
    ty = tc_unwrap_alias(ctx, tc_resolve(ctx, ty));
    parts->marks |= ty->exist;
    if (ty->kind == TC_TY_ANY) return;
    const TcTypeDef *td = ty->kind == TC_TY_NOMINAL && ty->as.nominal.type_def_idx < ctx->typedef_count
                        ? &ctx->typedefs[ty->as.nominal.type_def_idx] : NULL;
    if (!td || (td->kind != TC_NOM_PROTOCOL && td->kind != TC_NOM_CLASS)) {
        parts->unknown = true;
        return;
    }
    if (td->part_count) {
        TcType *const *nested = td->parts;
        for (uint32_t i = 0, n = td->part_count; i < n; ++i) add_part(ctx, parts, nested[i]);
        return;
    }
    for (uint32_t i = 0; i < parts->count; ++i)
        if (sv_eq(parts->items[i]->as.nominal.name, ty->as.nominal.name) &&
            sv_eq(parts->items[i]->as.nominal.module, ty->as.nominal.module)) return;
    if (parts->count == MAX_PARTS) parts->unknown = true;
    else parts->items[parts->count++] = ty;
}

static void add_written(TcContext *ctx, Parts *parts, const AstType *at) {
    if (!at || at->kind == TYPE_ERROR) {
        parts->unknown = true;
        return;
    }
    if (at->kind == TYPE_SUPPRESSED) {
        const AstType *inner = at->as.unary.inner;
        parts->marks |= suppressed(inner && inner->kind == TYPE_NAMED ? inner->as.named.name.name : sv_empty());
        return;
    }
    if (at->kind == TYPE_COMPOSITION) {
        for (uint32_t i = 0; i < at->as.comp.type_count; ++i) add_written(ctx, parts, at->as.comp.types[i]);
        return;
    }
    uint8_t mark = marker(at);
    if (mark) parts->marks |= mark;
    else add_part(ctx, parts, tc_resolve_ast_type(ctx, at));
}

/* A class comes first, protocols follow by name: the order in the source has no meaning. */
static bool part_before(const TcContext *ctx, const TcType *a, const TcType *b) {
    bool ac = ctx->typedefs[a->as.nominal.type_def_idx].kind == TC_NOM_CLASS;
    bool bc = ctx->typedefs[b->as.nominal.type_def_idx].kind == TC_NOM_CLASS;
    if (ac != bc) return ac;
    StrView x = a->as.nominal.name, y = b->as.nominal.name;
    int order = memcmp(x.ptr, y.ptr, x.len < y.len ? x.len : y.len);
    return order ? order < 0 : x.len < y.len;
}

TcType *tc_with_exist(TcContext *ctx, TcType *ty, uint8_t marks) {
    if (!marks || ty->kind == TC_TY_ERROR || (ty->exist & marks) == marks) return ty;
    TcType marked = *ty;
    marked.exist |= marks;
    return ty->kind == TC_TY_FUNC || ty->kind == TC_TY_TUPLE ? tc_own(ctx, &marked) : tc_intern(ctx, &marked);
}

/* P & Q is a type definition of its own that refines each part, so lookups and conformances work
 * as for a protocol that inherits them. Every spelling of the same parts shares one definition. */
static TcType *compose(TcContext *ctx, Parts parts) {
    if (parts.unknown) return tc_mk_unknown(ctx);
    if (!parts.count) return tc_with_exist(ctx, tc_mk_any(ctx), parts.marks);
    if (parts.count == 1) return tc_with_exist(ctx, parts.items[0], parts.marks);
    bool plain = true;
    for (uint32_t i = 0; i < parts.count; ++i) {
        TcType *part = parts.items[i];
        uint32_t j = i;
        for (; j && part_before(ctx, part, parts.items[j - 1]); --j) parts.items[j] = parts.items[j - 1];
        parts.items[j] = part;
        if (part->as.nominal.type_arg_count) plain = false;
    }
    const char *text = tc_ty_str(ctx, parts.items[0]);
    for (uint32_t i = 1; i < parts.count; ++i)
        text = tc_arena_printf(&ctx->arena, "%s & %s", text, tc_ty_str(ctx, parts.items[i]));
    StrView name = sv_from_cstr(text);
    uint32_t idx = TC_NO_INDEX;
    for (uint32_t i = plain ? tc_first_type_named(ctx, name) : TC_NO_INDEX; i != TC_NO_INDEX;
         i = tc_next_type_named(ctx, name, i)) {
        /* Two modules can use the same name for different protocols. */
        bool same = ctx->typedefs[i].part_count == parts.count;
        for (uint32_t j = 0; same && j < parts.count; ++j)
            same = ctx->typedefs[i].parts[j]->as.nominal.type_def_idx == parts.items[j]->as.nominal.type_def_idx;
        if (same) { idx = i; break; }
    }
    if (idx == TC_NO_INDEX) {
        idx = tc_add_typedef(ctx, sv_empty(), name, TC_NOM_PROTOCOL);
        TcTypeDef *td = &ctx->typedefs[idx];
        td->parts = ARENA_ALLOC_N(&ctx->arena, TcType *, parts.count);
        td->inherits = ARENA_ALLOC_N(&ctx->arena, StrView, parts.count);
        for (uint32_t i = 0; i < parts.count; ++i) {
            td->parts[i] = parts.items[i];
            td->inherits[i] = parts.items[i]->as.nominal.name;
        }
        td->part_count = td->inherit_count = parts.count;
        ctx->type_epoch++;
    }
    return tc_with_exist(ctx, tc_mk_nominal(ctx, sv_empty(), ctx->typedefs[idx].name, NULL, 0, idx), parts.marks);
}

TcType *tc_compose_types(TcContext *ctx, TcType *const *items, uint32_t count, uint8_t marks) {
    Parts parts = {.marks = marks};
    for (uint32_t i = 0; i < count; ++i) {
        if (!items[i] || items[i]->kind == TC_TY_ERROR) parts.unknown = true;
        else add_part(ctx, &parts, items[i]);
    }
    return compose(ctx, parts);
}

typedef struct TcOpenComposition { const AstType *type; const struct TcOpenComposition *up; } TcOpenComposition;

TcType *tc_resolve_composition(TcContext *ctx, const AstType *at) {
    Parts parts = {0};
    for (const TcOpenComposition *o = ctx->open_compositions; o; o = o->up)
        if (o->type == at) return tc_mk_unknown(ctx);
    const TcOpenComposition open = {at, ctx->open_compositions};
    ctx->open_compositions = &open;
    add_written(ctx, &parts, at);
    ctx->open_compositions = open.up;
    return compose(ctx, parts);
}

/* The same from the text of a library signature. */
TcType *tc_parse_composition(TcContext *ctx, StrView text, const TcGenParamInfo *gens, uint32_t gen_count) {
    Parts parts = {0};
    while (text.len) {
        int and = tc_find_top_level_char(text, '&');
        uint32_t len = and < 0 ? text.len : (uint32_t)and;
        StrView part = tc_sv_trim(sv_make(text.ptr, len));
        if (sv_starts_with_cstr(part, "~")) parts.marks |= suppressed(tc_sv_trim(sv_make(part.ptr + 1, part.len - 1u)));
        else if (sv_eq_cstr(part, "Swift.Sendable")) parts.marks |= TC_EXIST_SENDABLE;
        else if (sv_eq_cstr(part, "Swift.Copyable") || sv_eq_cstr(part, "Swift.Escapable") ||
                 sv_eq_cstr(part, "Swift.SendableMetatype")) parts.marks |= TC_EXIST_OTHER_MARKER;
        else add_part(ctx, &parts, tc_parse_sdk_type_sv(ctx, part, gens, gen_count));
        if (and < 0) break;
        text = sv_make(text.ptr + len + 1u, text.len - len - 1u);
    }
    return compose(ctx, parts);
}

/* The definition whose members a value of a generic type with this bound has. */
uint32_t tc_bound_typedef(TcContext *ctx, const AstType *bound) {
    if (!bound) return TC_NO_INDEX;
    if (bound->kind == TYPE_NAMED) {
        uint32_t idx = tc_find_typedef_idx(ctx, bound->as.named.name.name);
        /* A library type gets its place in the table with its first use, which this can be. */
        if (idx == TC_NO_INDEX && ctx->opts.image) return tc_image_named_def(ctx, bound->as.named.name.name);
        TcType *target = idx != TC_NO_INDEX ? tc_alias_target(ctx, idx) : NULL;
        target = target ? tc_unwrap_alias(ctx, tc_resolve(ctx, target)) : NULL;
        return target && target->kind == TC_TY_NOMINAL ? target->as.nominal.type_def_idx : idx;
    }
    if (bound->kind != TYPE_COMPOSITION) return TC_NO_INDEX;
    /* The bound was reported where it is written. */
    bool silent = ctx->silent, failed = ctx->spec_had_error;
    ctx->silent = true;
    TcType *ty = tc_resolve_composition(ctx, bound);
    ctx->silent = silent;
    ctx->spec_had_error = failed;
    if (ty->kind == TC_TY_NOMINAL) return ty->as.nominal.type_def_idx;
    for (uint32_t i = 0; i < bound->as.comp.type_count; ++i) {
        uint32_t idx = tc_bound_typedef(ctx, bound->as.comp.types[i]);
        if (idx != TC_NO_INDEX) return idx;
    }
    return TC_NO_INDEX;
}

uint32_t tc_composed_typedef(TcContext *ctx, const uint32_t *list, uint32_t count) {
    Parts parts = {0};
    for (uint32_t i = 0; i < count; ++i)
        add_part(ctx, &parts, tc_mk_nominal(ctx, ctx->typedefs[list[i]].module, ctx->typedefs[list[i]].name, NULL, 0, list[i]));
    TcType *ty = count ? compose(ctx, parts) : NULL;
    return ty && ty->kind == TC_TY_NOMINAL ? ty->as.nominal.type_def_idx : TC_NO_INDEX;
}

const TcType *const *tc_composition_parts(const TcContext *ctx, const TcType *ty, uint32_t *count) {
    *count = 0;
    if (!ty || ty->kind != TC_TY_NOMINAL || ty->as.nominal.type_def_idx >= ctx->typedef_count) return NULL;
    const TcTypeDef *td = &ctx->typedefs[ty->as.nominal.type_def_idx];
    *count = td->part_count;
    return (const TcType *const *)td->parts;
}

/* ---- some P: see typecheck_opaque.c ---- */

/* The `some P` written in the type of a parameter, also in the result of a function that is passed; one that is inside
 * another, as in `some P<some Q>`, after it. */
static uint32_t find_opaque(const AstType *t, const AstType **found, uint32_t count, unsigned depth) {
    if (!t || depth > 16u || count >= TC_MAX_GEN_PARAMS) return count;
    switch (t->kind) {
        case TYPE_OPAQUE:
            found[count++] = t;
            return find_opaque(t->as.unary.inner, found, count, depth + 1u);
        case TYPE_COMPOSITION:
            for (uint32_t i = 0; i < t->as.comp.type_count; ++i)
                count = find_opaque(t->as.comp.types[i], found, count, depth + 1u);
            return count;
        case TYPE_ATTRIBUTED: return find_opaque(t->as.attributed.inner, found, count, depth + 1u);
        case TYPE_METATYPE: return find_opaque(t->as.metatype.base, found, count, depth + 1u);
        case TYPE_OPTIONAL: case TYPE_IUO: case TYPE_ARRAY:
            return find_opaque(t->as.unary.inner, found, count, depth + 1u);
        case TYPE_DICT:
            count = find_opaque(t->as.dict.key, found, count, depth + 1u);
            return find_opaque(t->as.dict.value, found, count, depth + 1u);
        case TYPE_TUPLE:
            for (uint32_t i = 0; i < t->as.tuple.elem_count; ++i)
                count = find_opaque(t->as.tuple.elems[i].type, found, count, depth + 1u);
            return count;
        case TYPE_NAMED:
            for (uint32_t i = 0; i < t->as.named.generic_arg_count; ++i)
                count = find_opaque(t->as.named.generic_args[i], found, count, depth + 1u);
            return count;
        case TYPE_FUNC: return find_opaque(t->as.func.ret_type, found, count, depth + 1u);
        default: return count;
    }
}

/* A parameter of type `some P` makes the function generic over that type. These
 * parameters follow the ones that are written, in the order of their places. */
void tc_open_opaque_params(TcContext *ctx, const AstDecl *d, TcGenParamInfo **gens, uint32_t *count) {
    const AstType *found[TC_MAX_GEN_PARAMS];
    uint32_t n = 0;
    for (uint32_t i = 0; i < d->as.func_decl.param_count; ++i)
        n = find_opaque(d->as.func_decl.params[i].type, found, n, 0);
    if (!n) return;
    TcGenParamInfo *all = ARENA_ALLOC_N(&ctx->arena, TcGenParamInfo, *count + n);
    if (*count) memcpy(all, *gens, *count * sizeof(*all));
    for (uint32_t i = 0; i < n; ++i) {
        const AstType *bound = found[i]->as.unary.inner;
        StrView name = bound && bound->kind == TYPE_NAMED ? bound->as.named.name.name : sv_from_cstr("P");
        name = sv_from_cstr(tc_arena_printf(&ctx->arena, "some %.*s", (int)name.len, name.ptr));
        all[*count + i] = (TcGenParamInfo){.name = name, .id = ctx->next_gen_id++, .constraint = bound, .written = found[i]};
    }
    *gens = all;
    *count += n;
}

/* ---- Parameters ---- */

static void add_word(TcParamFacts *facts, StrView word) {
    if (word.len && word.ptr[0] == '@') { ++word.ptr; --word.len; }
    if (sv_eq_cstr(word, "autoclosure")) facts->autoclosure = true;
    else if (sv_eq_cstr(word, "isolated")) facts->isolated = true;
    else if (sv_eq_cstr(word, "sending")) facts->sending = true;
    else if (sv_eq_cstr(word, "escaping")) facts->escaping = true;
    else if (sv_eq_cstr(word, "borrowing") || sv_eq_cstr(word, "__shared")) {
        facts->own = TC_OWN_BORROWING;
        facts->fixed = word.ptr[0] == '_';
    }
    else if (sv_eq_cstr(word, "consuming") || sv_eq_cstr(word, "__owned")) {
        facts->own = TC_OWN_CONSUMING;
        facts->fixed = word.ptr[0] == '_';
    }
    else if (sv_eq_cstr(word, "inout")) facts->own = TC_OWN_INOUT;
}

/* A function passed as a parameter may not escape unless that is written. */
static void settle_escape(TcContext *ctx, TcParamFacts *facts, TcType *ty, bool variadic) {
    ty = ty ? tc_unwrap_alias(ctx, tc_resolve(ctx, ty)) : NULL;
    facts->noescape = ty && ty->kind == TC_TY_FUNC && !facts->escaping && !variadic;
}

static void add_words(TcParamFacts *facts, const AstType *at) {
    for (; at && at->kind == TYPE_ATTRIBUTED; at = at->as.attributed.inner) {
        for (uint32_t i = 0; i < at->as.attributed.attrs.count; ++i) {
            StrView word = at->as.attributed.attrs.items[i].name;
            /* On a function type, @isolated(any) is about the function. */
            if (!sv_eq_cstr(word, "isolated") && !sv_eq_cstr(word, "@isolated")) add_word(facts, word);
        }
        for (uint32_t i = 0; i < at->as.attributed.specifier_count; ++i) add_word(facts, at->as.attributed.specifiers[i]);
    }
}

bool tc_written_inout(const AstType *type) {
    return type && type->kind == TYPE_ATTRIBUTED && ast_has_specifier(type, "inout");
}

void tc_function_facts(const AstType *at, TcType *fn) {
    const AstType *ret = at->as.func.ret_type;
    if (ret && ret->kind == TYPE_ATTRIBUTED && ast_has_specifier(ret, "sending"))
        fn->as.func.sending_result = true;
}

TcParamFacts tc_param_facts(TcContext *ctx, const AstType *at, TcType *ty, bool variadic) {
    TcParamFacts facts = {0};
    add_words(&facts, at);
    settle_escape(ctx, &facts, ty, variadic);
    return facts;
}

/* The same from the text of a library signature: words before the type. */
TcParamFacts tc_param_facts_text(TcContext *ctx, StrView text, TcType *ty, bool variadic) {
    TcParamFacts facts = {0};
    for (;;) {
        text = tc_sv_trim(text);
        uint32_t len = 0;
        while (len < text.len && (isalnum((unsigned char)text.ptr[len]) || text.ptr[len] == '_' ||
                                  text.ptr[len] == '@')) ++len;
        if (!len || len >= text.len) break;
        StrView word = sv_make(text.ptr, len);
        bool attribute = word.ptr[0] == '@';
        if (text.ptr[len] == '(' && attribute) {
            /* @isolated(any), @convention(block) */
            while (len < text.len && text.ptr[len] != ')') ++len;
            if (len < text.len) ++len;
        } else if (text.ptr[len] != ' ') {
            break;
        } else {
            add_word(&facts, word);
        }
        text = sv_make(text.ptr + len, text.len - len);
        if (!attribute && !(sv_eq_cstr(word, "inout") || sv_eq_cstr(word, "isolated") ||
                            sv_eq_cstr(word, "sending") || sv_eq_cstr(word, "borrowing") ||
                            sv_eq_cstr(word, "consuming") || sv_eq_cstr(word, "__owned") ||
                            sv_eq_cstr(word, "__shared"))) break;
    }
    settle_escape(ctx, &facts, ty, variadic);
    return facts;
}

/* ---- Generic parameters ---- */

static TcGenSlot *gen_slot(TcContext *ctx, uint32_t id) {
    if (id >= ctx->gen_slot_cap) {
        uint32_t cap = ctx->gen_slot_cap ? ctx->gen_slot_cap : 1024u;
        while (cap <= id) cap *= 2u;
        TcGenSlot *slots = realloc(ctx->gen_slots, cap * sizeof(*slots));
        if (!slots) abort();
        memset(slots + ctx->gen_slot_cap, 0, (cap - ctx->gen_slot_cap) * sizeof(*slots));
        ctx->gen_slots = slots;
        ctx->gen_slot_cap = cap;
    }
    return &ctx->gen_slots[id];
}

/* `outer` are the parameters of what is around, the closest last, and among them the associated types that a `where` says
 * something about, which have no level. A nested type lists the parameters of its owner first; those keep the place they
 * already have. */
void tc_place_gens(TcContext *ctx, const TcGenParamInfo *outer, uint32_t outer_count, const TcGenParamInfo *gps, uint32_t count) {
    uint32_t depth = 0, index = 0;
    while (outer_count && gen_slot(ctx, outer[outer_count - 1u].id)->kind == TC_GEN_MEMBER_PLACE) outer_count--;
    if (outer_count && gen_slot(ctx, outer[outer_count - 1u].id)->kind == TC_GEN_PARAM_PLACE)
        depth = gen_slot(ctx, outer[outer_count - 1u].id)->depth + 1u;
    for (uint32_t i = 0; i < count; ++i) {
        TcGenSlot *slot = gen_slot(ctx, gps[i].id);
        if (slot->kind) {
            if (slot->kind == TC_GEN_PARAM_PLACE) depth = slot->depth + 1u;
            index = 0;
            continue;
        }
        slot->kind = TC_GEN_PARAM_PLACE;
        slot->depth = depth;
        slot->index = index++;
    }
}

void tc_mark_pack(TcContext *ctx, uint32_t id) {
    gen_slot(ctx, id)->is_pack = true;
}

void tc_place_member(TcContext *ctx, uint32_t id, const TcProjection *projection, const TcAssociated *associated) {
    TcGenSlot *slot = gen_slot(ctx, id);
    slot->kind = TC_GEN_MEMBER_PLACE;
    slot->projection = projection;
    slot->associated = associated;
}

/* An associated type of a module file has no place that later stages could use. */
void tc_note_associated(TcContext *ctx, uint32_t id, const TcAssociated *associated) {
    gen_slot(ctx, id)->associated = associated;
}

/* In an extension of a library protocol a primary associated type is written like a parameter. */
void tc_note_primary(TcContext *ctx, uint32_t id, StrView name) {
    gen_slot(ctx, id)->primary = name;
}

bool tc_has_own_params(const TcContext *ctx, const TcType *ty) {
    if (ty->kind != TC_TY_NOMINAL || ty->as.nominal.type_def_idx >= ctx->typedef_count) return false;
    const TcTypeDef *td = &ctx->typedefs[ty->as.nominal.type_def_idx];
    if (!td->gen_param_count || ty->as.nominal.type_arg_count != td->gen_param_count) return false;
    for (uint32_t i = 0; i < td->gen_param_count; ++i) {
        const TcType *arg = tc_resolve(ctx, ty->as.nominal.type_args[i]);
        if (arg->kind != TC_TY_GEN_PARAM || arg->as.gen_param.id != td->gen_params[i].id) return false;
    }
    return true;
}

TcGenPlace tc_gen_place(const TcContext *ctx, const TcType *ty) {
    TcGenPlace place = {0};
    if (!ty || ty->kind != TC_TY_GEN_PARAM || ty->as.gen_param.id >= ctx->gen_slot_cap) return place;
    const TcGenSlot *slot = &ctx->gen_slots[ty->as.gen_param.id];
    place.kind = slot->kind;
    place.is_pack = slot->is_pack;
    if (slot->kind == TC_GEN_PARAM_PLACE) {
        place.depth = slot->depth;
        place.index = slot->index;
    } else if (slot->projection) {
        place.base = slot->projection->base;
        place.member = slot->projection->member;
    } else if (slot->kind && slot->associated) {
        place.decl = slot->associated->decl;
        place.member = place.decl->as.alias_decl.name.name;
    }
    return place;
}
