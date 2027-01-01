/* cast_levels.c: see cast_levels.h. */
#include "cast_levels.h"

#include "dcl.h"

static uint32_t depth(OneCx *cx, const Ty *t, const Ty **core) {
    uint32_t n = 0;
    for (const Ty *in; (in = ty_wrapped(cx, t)) != NULL; t = in) n++;
    *core = t;
    return n;
}

static const Ty *without(OneCx *cx, const Ty *t, uint32_t levels) {
    while (levels--) t = ty_wrapped(cx, t);
    return t;
}

/* Only known where the program runs, and perhaps an Optional there. */
static bool is_open(OneCx *cx, const Ty *t, const GenSig *sig) {
    switch (t->kind) {
    case TY_PARAM: case TY_ASSOC: case TY_OPAQUE: case TY_OPENED: case TY_PACK_ELEMENT: return !ty_is_class(cx, t, sig);
    default: return false;
    }
}

/* One reference or metatype, or nil: the stock compiler casts it as an object that may be null, and null is no AnyObject. */
static bool is_word(OneCx *cx, const Ty *t, const GenSig *sig) {
    return t->kind == TY_METATYPE || t->kind == TY_EXIST_META || ty_is_class(cx, t, sig) ||
           (ty_is(t, TY_EXIST) && (t->as.exist.any_object || t->as.exist.superclass));
}

static bool is_any_object(const Ty *t) {
    return ty_is(t, TY_EXIST) && t->as.exist.any_object && !t->as.exist.proto_count && !t->as.exist.superclass;
}

/* Does `from` fit into `core` as it is, with its Optionals? `inside` is what they hold. */
static TyAnswer fits_whole(OneCx *cx, const Ty *from, const Ty *inside, const Ty *core, const GenSig *sig) {
    const Conf *conf;
    if (dcl_is_known(cx, ty_decl(core), DCL_K_ANY_HASHABLE)) {
        const Dcl *hashable = dcl_known(cx, DCL_K_HASHABLE);
        if (inside == core) return TY_NO;
        return hashable ? ty_conforms(cx, from, hashable, sig, &conf) : TY_CANNOT_TELL;
    }
    if (!ty_is(core, TY_EXIST) || core->as.exist.superclass) return TY_NO;
    const uint32_t count = core->as.exist.proto_count;
    if (core->as.exist.any_object && count) return TY_NO;
    TyAnswer all = TY_YES;
    for (uint32_t i = 0; i < count; i++) {
        const TyAnswer one = ty_conforms(cx, from, core->as.exist.protos[i], sig, &conf);
        if (one == TY_NO) return TY_NO;
        if (one == TY_CANNOT_TELL) all = one;
    }
    return all == TY_YES && core->as.exist.req_count ? TY_CANNOT_TELL : all;
}

bool cast_levels(OneCx *cx, const Ty *from, const Ty *to, bool test, const GenSig *sig, CastLevels *out) {
    const Ty *inside, *core;
    const uint32_t have = depth(cx, from, &inside), want = depth(cx, to, &core);
    *out = (CastLevels){.from = from, .to = to};
    if (!have || want > have || (test && want == have) || from == to) return true;
    if (is_open(cx, core, sig)) {
        *out = (CastLevels){.kept = want, .from = without(cx, from, want), .to = core};
        return true;
    }
    const bool as_object = have == 1 && !want && is_any_object(core) && is_word(cx, inside, sig);
    switch (as_object ? TY_NO : fits_whole(cx, from, inside, core, sig)) {
    case TY_YES: return true;
    case TY_CANNOT_TELL: return false;
    case TY_NO: break;
    }
    *out = (CastLevels){.extra = have - want, .kept = want, .from = inside, .to = core};
    return true;
}

uint32_t cast_pattern_levels(OneCx *cx, const Ty *from, const Ty *to) {
    const Ty *core;
    const uint32_t have = depth(cx, from, &core), want = depth(cx, to, &core);
    return have > want ? have - want : 0;
}
