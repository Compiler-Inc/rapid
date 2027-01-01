/*
 * lw_pattern.c: conditions, enum cases, and patterns that stand alone: `if case`, `guard let`, `while let`, `for case`.
 *
 * One pattern needs no decision tree. The value is taken apart from left to right; each part is owned until a variable
 * takes it, a `_` ends it, or the match fails, and then the cleanups that are still open end the rest. That is the order in
 * which the stock compiler ends them. Patterns that compete for a value are in lw_switch.c.
 */
#include "lw_cast.h"
#include "lw_flow.h"

/* ---- Bool ---- */

IrValue *lw_truth(LwFn *f, LwVal v) {
    DclList fields = {0};
    v.v = lw_borrowed(f, v);
    if (v.v && ty_is(v.v->ty, TY_BUILTIN)) return v.v;
    const Dcl *decl = v.v ? ty_decl(v.v->ty) : NULL;
    if (decl && decl->kind == DCL_STRUCT && dcl_fields(f->cx, decl, &fields) && fields.count == 1) {
        return irb_field(&f->b, v.v, fields.items[0]);
    }
    lw_refuse(f, ONE_WHY_UNKNOWN, ONE_CAP_CONTROL, f->b.loc, "a condition whose value is not understood");
    return NULL;
}

/* A test that always goes the same way is not made: behind `while true` nothing can be reached. */
static bool is_literal(const TtExpr *e, bool *value) {
    if (e->kind != TT_E_BOOL) return false;
    *value = sv_eq_cstr(e->as.lit.text, "true");
    return true;
}

static void branch_on(LwFn *f, const TtExpr *e, IrValue *bit, IrBlock *yes, IrBlock *no) {
    const IrBlock *from = f->b.block;
    irb_cond_br(&f->b, bit, yes, no);
    from->last->at.number = e->known;
}

bool lw_test(LwFn *f, const TtExpr *e, LwJump *otherwise) {
    bool known;
    if (is_literal(e, &known)) {
        if (!known) lw_go(f, otherwise, NULL, 0);
        return true;
    }
    LwScope temporaries = lw_scope(f);
    LwVal v;
    if (!lw_expr(f, e, lw_want(LW_ANY), &v)) return false;
    IrValue *bit = lw_truth(f, v);
    if (!bit) return false;
    lw_end_scope(f, temporaries);
    if (!irb_reachable(&f->b)) return true;
    const SrcLoc outer = f->b.loc;
    f->b.loc = e->loc;                                       /* the branch belongs to the test */
    IrBlock *yes = irb_block(&f->b);
    if (otherwise->scope == temporaries) {
        branch_on(f, e, bit, yes, otherwise->block);
        otherwise->used = true;
    } else {
        IrBlock *no = irb_block(&f->b);
        branch_on(f, e, bit, yes, no);
        irb_at(&f->b, no);
        lw_go(f, otherwise, NULL, 0);
    }
    irb_at(&f->b, yes);
    f->b.loc = outer;
    return true;
}

/* ---- Values ---- */

bool lw_make(LwFn *f, const TtExpr *e, LwVal *out) {
    const Ty *ty = lw_type(f, e->ty);
    IrValue *memory = lw_class(f, ty).address_only ? lw_temp(f, ty) : NULL;
    LwScope temporaries = lw_scope(f);
    const LwLent lent = lw_lent(f);
    if (!lw_expr(f, e, memory ? lw_into(memory) : lw_want(LW_OWNED), out)) return false;
    IrValue *v = memory ? memory : lw_forward(f, *out);
    lw_end_making(f, temporaries, lent, e->ty);
    *out = lw_own(f, v);
    return true;
}

void lw_drop(LwFn *f, LwVal v) {
    if (!v.v || !v.cleanup.index) return;
    lw_cleanup_off(f, v.cleanup);
    if (!irb_reachable(&f->b)) return;
    if (v.v->is_addr) irb_destroy_addr(&f->b, v.v);
    else irb_destroy(&f->b, v.v);
}

/* The elements take over what the tuple owns. */
LwVal *lw_split(LwFn *f, LwVal v, uint32_t count) {
    LwVal *parts = ONE_NEW_N(f->cx->arena, LwVal, count + 1);
    bool ours = v.cleanup.index != 0;
    if (ours) lw_cleanup_off(f, v.cleanup);
    if (ours && !v.v->is_addr) {
        IrValue *const *values = irb_destructure(&f->b, v.v, &count);
        for (uint32_t i = 0; i < count; i++) parts[i] = lw_own(f, values[i]);
        return parts;
    }
    for (uint32_t i = 0; i < count; i++) {
        IrValue *part = irb_elem(&f->b, v.v, i);
        parts[i] = ours ? lw_own(f, part) : lw_plain(part);
    }
    return parts;
}

/* ---- What is left over of a tuple ----
 * A call hands some results over itself and writes others into memory, those of a type parameter for instance. When the tuple
 * is taken apart, what it handed over ends first, the last of it first. What was loaded from memory follows as it stood. */

/* What an element was before it became part of a tuple; the whole if that did not come from its parts. */
static const IrValue *before_tuple(const IrValue *v) {
    if (!v->def || v->def->op != IR_DESTRUCTURE_TUPLE_OP) return v;
    const IrValue *whole = before_tuple(v->def->operands[0]);
    const IrInst *made = whole->def;
    return made && made->op == IR_TUPLE_OP && v->index < made->operand_count ? before_tuple(made->operands[v->index]) : whole;
}

static bool was_loaded(const IrValue *v) {
    const IrInst *def = before_tuple(v)->def;
    return def && def->op == IR_LOAD_OP;
}

static bool in_pieces(LwVal v) {
    return v.v && !v.v->is_addr && v.cleanup.index && ty_is(v.v->ty, TY_TUPLE);
}

void lw_leave(LwFn *f, LwVal v, LwRests *rests) {
    if (in_pieces(v) && !rests->whole) {
        const uint32_t count = v.v->ty->as.tuple.count;
        const LwVal *parts = lw_split(f, v, count);
        for (uint32_t i = 0; i < count; i++) lw_leave(f, parts[i], rests);
    } else if (v.v && v.cleanup.index) {
        *ONE_PUSH(f->cx->arena, &rests->items) = v;
    }
}

void lw_end_rests(LwFn *f, LwRests *rests) {
    for (uint32_t i = rests->items.count; i-- > 0;) if (!was_loaded(rests->items.items[i].v)) lw_drop(f, rests->items.items[i]);
    for (uint32_t i = 0; i < rests->items.count; i++) if (was_loaded(rests->items.items[i].v)) lw_drop(f, rests->items.items[i]);
    rests->items.count = 0;
}

void lw_loosen(LwFn *f, LwVal v) {
    if (!v.v || !v.cleanup.index || !ty_is(v.v->ty, TY_TUPLE) || !irb_reachable(&f->b)) return;
    const Ty *t = v.v->ty;
    for (uint32_t i = 0; i < t->as.tuple.count; i++) if (ty_is(t->as.tuple.elems[i].type, TY_PACK_EXPANSION)) return;
    if (v.v->is_addr) {                                      /* what cannot be an object ends last */
        const LwVal *parts = lw_split(f, v, t->as.tuple.count);
        for (uint32_t i = 0; i < t->as.tuple.count; i++) if (!lw_class(f, parts[i].v->ty).address_only) lw_newest(f, parts[i]);
        return;
    }
    LwRests rests = {0};
    lw_leave(f, v, &rests);
    for (uint32_t i = rests.items.count; i-- > 0;) if (was_loaded(rests.items.items[i].v)) lw_newest(f, rests.items.items[i]);
    for (uint32_t i = 0; i < rests.items.count; i++) if (!was_loaded(rests.items.items[i].v)) lw_newest(f, rests.items.items[i]);
}

/* ---- Enums ---- */

static bool unknown_enum(LwFn *f, const char *what) {
    return lw_refuse(f, ONE_WHY_UNKNOWN, ONE_CAP_ENUMS, f->b.loc, "%s", what);
}

bool lw_enum_cases(LwFn *f, const Ty *enum_type, DclList *out) {
    const Dcl *decl = ty_decl(enum_type);
    if (decl && decl->kind == DCL_ENUM && dcl_cases(f->cx, decl, out)) return true;
    return unknown_enum(f, "the cases of a matched value are not known");
}

/* The values as the enum declares them: they are held as this says. */
static bool declared_payload(LwFn *f, LwCase *c) {
    if (!dcl_sig(f->cx, c->decl, &c->pattern.sig)) return unknown_enum(f, "the generic parameters of an enum are not known");
    TyElem *elems = ONE_NEW_N(f->cx->arena, TyElem, c->value_count + 1);
    for (uint32_t i = 0; i < c->value_count; i++) elems[i] = (TyElem){.label = c->values[i].label, .type = c->values[i].type};
    c->pattern.orig = c->value_count == 1 ? elems[0].type : ty_tuple(f->cx, elems, c->value_count);
    return true;
}

bool lw_case(LwFn *f, const Ty *enum_type, const Dcl *decl, LwCase *out) {
    *out = (LwCase){.decl = decl};
    if (!dcl_params(f->cx, decl, &out->values, &out->value_count)) {
        return unknown_enum(f, "the values of an enum case are not known");
    }
    if (!out->value_count) return true;
    out->boxed = ((decl->flags | ty_decl(enum_type)->flags) & DCL_F_INDIRECT) != 0;
    /* What an Optional holds is part of its lowered type, which says already how it is held. */
    out->payload = ty_wrapped(f->cx, enum_type);
    if (out->payload) {
        out->values_type = out->payload;
        return true;
    }
    const Ty *formal = ty_of_member(f->cx, enum_type, decl, f->sig);
    if (!declared_payload(f, out)) return false;
    if (ty_known(formal)) out->payload = tl_lower(f->cx, formal, out->pattern);
    if (!ty_known(out->payload)) return unknown_enum(f, "the type of the values of an enum case is not known");
    out->values_type = out->payload;
    if (out->boxed) out->payload = ty_builtin(f->cx, "NativeObject");
    return true;
}

const Dcl *lw_optional_case(LwFn *f, bool some) {
    const Dcl *optional = dcl_known(f->cx, DCL_K_OPTIONAL);
    DclList all = {0};
    if (optional && dcl_cases(f->cx, optional, &all)) {
        for (uint32_t i = 0; i < all.count; i++) {
            const DclParam *values;
            uint32_t count;
            if (dcl_params(f->cx, all.items[i], &values, &count) && (count != 0) == some) return all.items[i];
        }
    }
    unknown_enum(f, "the cases of Optional are not known");
    return NULL;
}

/* An enum of C is a number, and one of a library that may grow can get a case that this program was compiled without. */
bool lw_enum_is_open(LwFn *f, const Dcl *decl) {
    if ((decl->flags & DCL_F_OBJC) || dcl_foreign(f->cx, decl)) return true;
    if (!(decl->flags & DCL_F_RESILIENT) || (decl->flags & DCL_F_FROZEN)) return false;
    DclReach reach = dcl_reach(f->cx, decl);
    return reach != DCL_HERE && reach != DCL_SIBLING;
}

bool lw_payload_in_place(LwFn *f, const Ty *ty) {
    const Dcl *decl = ty ? ty_decl(ty) : NULL;
    DclList all = {0};
    if (!decl || (decl->flags & DCL_F_RESILIENT) || !dcl_cases(f->cx, decl, &all)) return false;
    uint32_t with_values = 0;
    for (uint32_t i = 0; i < all.count && with_values < 2; i++) {
        const DclParam *values;
        uint32_t count;
        if (!dcl_params(f->cx, all.items[i], &values, &count)) return false;
        with_values += count != 0;
    }
    if (with_values < 2) return true;
    /* Dynamic non-library multi-payload enums place the discriminator byte behind the payload (matching em_enum.c). */
    return !decl->image && ty_is_dependent(ty);
}

static IrValue *member(LwFn *f, IrOp op, IrValue *v, const Dcl *decl) {
    return irb_inst(&f->b, op, &v, 1, &(IrAttrs){.decl = decl}, NULL, 0)->results[0];
}

/* A block that takes over what the switch hands to it. */
static IrBlock *case_block(LwFn *f, const Ty *takes, IrOwn own, IrValue **param) {
    IrBlock *b = irb_block(&f->b);
    *param = NULL;
    if (takes) *param = irb_param(&f->b, b, takes, false, lw_class(f, takes).trivial ? IR_NONE : own);
    return b;
}

/* What the other side of an object switch looks like: the only other case by name, or all others as `default`, which
 * hands on the whole value. */
static bool other_case(LwFn *f, const Ty *ty, const DclList *all, const Dcl *decl, IrCase *out, const Ty **takes) {
    if (all->count == 2 && !lw_enum_is_open(f, ty_decl(ty))) {
        LwCase other;
        if (!lw_case(f, ty, all->items[all->items[0] == decl], &other)) return false;
        *out = (IrCase){.decl = other.decl};
        *takes = other.payload;
        return true;
    }
    *out = (IrCase){.is_default = true};
    *takes = ty;
    return true;
}

static bool open_object(LwFn *f, LwVal v, const DclList *all, const LwCase *c, LwJump *otherwise, LwVal *payload) {
    const Ty *ty = v.v->ty, *rest_type;
    IrValue *whole = v.cleanup.index ? lw_forward(f, v) : v.v, *data, *rest;
    IrCase cases[2] = {{.decl = c->decl}};
    if (!other_case(f, ty, all, c->decl, &cases[1], &rest_type)) return false;
    bool only = all->count == 1 && !lw_enum_is_open(f, ty_decl(ty));
    IrBlock *blocks[2] = {case_block(f, c->payload, whole->own, &data), NULL};
    if (!only) blocks[1] = case_block(f, rest_type, whole->own, &rest);
    irb_switch_enum(&f->b, whole, cases, blocks, only ? 1 : 2);
    if (!only) {
        irb_at(&f->b, blocks[1]);
        if (rest && rest->own == IR_OWNED) irb_destroy(&f->b, rest);
        lw_go(f, otherwise, NULL, 0);
    }
    irb_at(&f->b, blocks[0]);
    *payload = v.cleanup.index ? lw_own(f, data) : lw_plain(data);
    return true;
}

/* To take the payload out ends the enum, unless it lies there as it is. */
static LwVal payload_in_memory(LwFn *f, LwVal v, const LwCase *c) {
    if (v.cleanup.index) {
        lw_cleanup_off(f, v.cleanup);
        return lw_own(f, member(f, IR_TAKE_ENUM_DATA_ADDR_OP, v.v, c->decl));
    }
    if (lw_payload_in_place(f, v.v->ty)) return lw_plain(member(f, IR_ENUM_DATA_ADDR_OP, v.v, c->decl));
    IrValue *copy = lw_temp(f, v.v->ty);
    irb_copy_addr(&f->b, v.v, copy, IR_F_INIT);
    return lw_own(f, member(f, IR_TAKE_ENUM_DATA_ADDR_OP, copy, c->decl));
}

static bool open_memory(LwFn *f, LwVal v, const DclList *all, const LwCase *c, LwJump *otherwise, LwVal *payload) {
    if (all->count > 1 || lw_enum_is_open(f, ty_decl(v.v->ty))) {
        const IrCase cases[2] = {{.decl = c->decl}, {.is_default = true}};
        IrBlock *const blocks[2] = {irb_block(&f->b), irb_block(&f->b)};
        irb_switch_enum(&f->b, v.v, cases, blocks, 2);
        irb_at(&f->b, blocks[1]);
        lw_go(f, otherwise, NULL, 0);
        irb_at(&f->b, blocks[0]);
    }
    if (c->payload) *payload = payload_in_memory(f, v, c);
    else lw_drop(f, v);
    return true;
}

bool lw_open_case(LwFn *f, LwVal v, const Dcl *decl, LwJump *otherwise, LwVal *payload) {
    DclList all;
    LwCase c;
    *payload = lw_plain(NULL);
    if (!irb_reachable(&f->b)) return true;
    if (!lw_enum_cases(f, v.v->ty, &all) || !lw_case(f, v.v->ty, decl, &c)) return false;
    return v.v->is_addr ? open_memory(f, v, &all, &c, otherwise, payload)
                        : open_object(f, v, &all, &c, otherwise, payload);
}

bool lw_exact_part(LwFn *f, LwVal v, const Ty *formal, const LwCase *c, uint32_t index, LwVal *out) {
    *out = v;
    if (!v.v || v.v->ty == lw_type(f, formal)) return true;
    if (index == LW_ALL_VALUES) {
        return lw_refuse(f, ONE_WHY_TODO, ONE_CAP_PATTERNS, f->b.loc, "functions among values that are bound as one tuple");
    }
    *out = lw_reabstract(f, v, formal, c->value_count == 1 ? c->pattern : tl_elem(f->cx, c->pattern, index), tl_exact());
    return out->v != NULL;
}

/* ---- Patterns ---- */

bool lw_always_matches(const TtPat *pat) {
    if (pat->kind == TT_P_ANY || pat->kind == TT_P_VAR) return true;
    if (pat->kind != TT_P_TUPLE) return false;
    for (uint32_t i = 0; i < pat->sub_count; i++) if (!lw_always_matches(pat->subs[i])) return false;
    return true;
}

static bool match_tuple(LwFn *f, const TtPat *pat, LwVal v, LwJump *otherwise) {
    if (!pat->sub_count) return true;
    if (!v.v || !ty_is(v.v->ty, TY_TUPLE) || v.v->ty->as.tuple.count != pat->sub_count) {
        return lw_refuse(f, ONE_WHY_BUG, ONE_CAP_PATTERNS, pat->loc, "a tuple pattern for a value of another shape");
    }
    if (in_pieces(v) && lw_always_matches(pat)) return lw_pattern(f, pat, v);
    const LwVal *parts = lw_split(f, v, pat->sub_count);
    for (uint32_t i = 0; i < pat->sub_count; i++) if (!lw_match(f, pat->subs[i], parts[i], otherwise)) return false;
    return true;
}

void lw_drop_parts(LwFn *f, LwVal v) {
    LwRests rests = {0};
    if (!in_pieces(v)) { lw_drop(f, v); return; }
    lw_leave(f, v, &rests);
    lw_end_rests(f, &rests);
}

/* A `_` for what a case holds ends that as one value, also if it is a tuple. */
static bool match_always(LwFn *f, TtPat *const *pats, uint32_t count, const LwVal *values) {
    LwRests rests = {.whole = true};
    for (uint32_t i = 0; i < count; i++) if (!lw_bind_parts(f, pats[i], values[i], &rests)) return false;
    lw_end_rests(f, &rests);
    return true;
}

/* The values of a case: each has its pattern, or one pattern stands for all of them. */
static bool match_values(LwFn *f, const TtPat *pat, const LwCase *c, LwVal payload, LwJump *otherwise) {
    LwVal part;
    if (!pat->sub_count) {
        LwRests rests = {.whole = true};
        const bool several = in_pieces(payload) && c->value_count > 1;
        const LwVal *parts = several ? lw_split(f, payload, c->value_count) : &payload;
        for (uint32_t i = 0; i < (several ? c->value_count : 1); i++) lw_leave(f, parts[i], &rests);
        lw_end_rests(f, &rests);
        return true;
    }
    if (pat->sub_count == 1) {
        const TtPat *sub = pat->subs[0];
        if (sub->kind == TT_P_ANY) { lw_drop(f, payload); return true; }
        uint32_t index = c->value_count == 1 ? 0 : LW_ALL_VALUES;
        if (!lw_exact_part(f, payload, sub->ty, c, index, &part)) return false;
        return sub->kind == TT_P_TUPLE && lw_always_matches(sub) ? match_always(f, pat->subs, 1, &part) : lw_match(f, sub, part, otherwise);
    }
    if (!payload.v || pat->sub_count != c->value_count || !ty_is(payload.v->ty, TY_TUPLE)) {
        return lw_refuse(f, ONE_WHY_BUG, ONE_CAP_PATTERNS, pat->loc, "a case pattern with a wrong number of values");
    }
    LwVal *parts = lw_split(f, payload, pat->sub_count);
    bool always = true;
    for (uint32_t i = 0; i < pat->sub_count; i++) always &= lw_always_matches(pat->subs[i]);
    if (always) {
        for (uint32_t i = 0; i < pat->sub_count; i++) {
            if (pat->subs[i]->kind != TT_P_ANY && !lw_exact_part(f, parts[i], pat->subs[i]->ty, c, i, &parts[i])) return false;
        }
        return match_always(f, pat->subs, pat->sub_count, parts);
    }
    for (uint32_t i = 0; i < pat->sub_count; i++) {
        const TtPat *sub = pat->subs[i];
        if (sub->kind == TT_P_ANY) { lw_drop(f, parts[i]); continue; }
        if (!lw_exact_part(f, parts[i], sub->ty, c, i, &part) || !lw_match(f, sub, part, otherwise)) return false;
    }
    return true;
}

/* Others may hold the box too, so a pattern that ends its values gets a copy of them. What cannot be copied stays there. */
static LwVal out_of_box(LwFn *f, LwVal *box, const LwCase *c) {
    if (box->v->is_addr && box->cleanup.index) *box = lw_own(f, lw_forward(f, *box));
    const LwVal content = lw_plain(irb_project_box(&f->b, lw_borrowed(f, *box), c->values_type));
    return box->cleanup.index && lw_can_copy(f, c->values_type) ? lw_copy(f, content) : content;
}

/* The box of an indirect case ends when the values in it have matched. */
static bool match_case(LwFn *f, const TtPat *pat, const Dcl *decl, LwVal v, LwJump *otherwise) {
    LwCase c;
    LwVal payload;
    if (!decl || !lw_case(f, v.v->ty, decl, &c) || !lw_open_case(f, v, decl, otherwise, &payload)) return false;
    if (!c.boxed || !payload.v) return match_values(f, pat, &c, payload, otherwise);
    const LwVal values = out_of_box(f, &payload, &c);
    if (!match_values(f, pat, &c, values, otherwise)) return false;
    if (values.cleanup.index || lw_class(f, c.values_type).trivial) lw_drop(f, payload);
    return true;
}

static bool match_bool(LwFn *f, const TtPat *pat, LwVal v, LwJump *otherwise) {
    IrValue *bit = lw_truth(f, v);
    if (!bit) return false;
    IrBlock *yes = irb_block(&f->b), *no = irb_block(&f->b);
    irb_cond_br(&f->b, bit, pat->value ? yes : no, pat->value ? no : yes);
    irb_at(&f->b, no);
    lw_go(f, otherwise, NULL, 0);
    irb_at(&f->b, yes);
    return true;
}

/* The value as an operand. The tree has SOME for the Optionals that are opened first, so the cast itself opens none. */
static const TtExpr *cast_operand(LwFn *f, IrValue *value, const TtPat *is, CastLevels *levels) {
    TtExpr *hole = tt_expr(f->cx, TT_E_PLACEHOLDER, is->ty, is->loc);
    hole->as.hole = tt_new_hole(f->cx);
    lw_bind_hole(f, hole->as.hole, lw_plain(value));
    *levels = (CastLevels){.from = is->ty, .to = is->cast};
    return hole;
}

bool lw_try_cast(LwFn *f, IrValue *value, const TtPat *is, LwVal *optional) {
    CastLevels levels;
    const TtExpr *e = cast_operand(f, value, is, &levels);
    return lw_cast_opt(f, e, &levels, false, ty_optional(f->cx, is->cast), is->loc, lw_want(LW_OWNED), optional);
}

bool lw_is_of_type(LwFn *f, IrValue *value, const TtPat *is, IrValue **bit) {
    CastLevels levels;
    const TtExpr *e = cast_operand(f, value, is, &levels);
    *bit = lw_cast_test(f, e, &levels, false, is->loc);
    return *bit != NULL;
}

static bool match_type(LwFn *f, const TtPat *pat, LwVal v, LwJump *otherwise) {
    const Dcl *some = lw_optional_case(f, true);
    LwVal optional, inner;
    if (!some) return false;
    if (pat->sub_count && pat->subs[0]->kind != TT_P_ANY) {
        if (!lw_try_cast(f, v.v, pat, &optional) || !lw_open_case(f, optional, some, otherwise, &inner)) return false;
        lw_drop(f, v);
        return lw_match(f, pat->subs[0], inner, otherwise);
    }
    IrValue *bit;
    if (!lw_is_of_type(f, v.v, pat, &bit)) return false;
    IrBlock *yes = irb_block(&f->b), *no = irb_block(&f->b);
    irb_cond_br(&f->b, bit, yes, no);
    irb_at(&f->b, no);
    lw_go(f, otherwise, NULL, 0);
    irb_at(&f->b, yes);
    lw_drop(f, v);
    return true;
}

static bool match_expr(LwFn *f, const TtPat *pat, LwVal v, LwJump *otherwise) {
    lw_bind_hole(f, pat->hole, lw_plain(v.v));
    if (!lw_test(f, pat->match, otherwise)) return false;
    lw_drop(f, v);
    return true;
}

/* Variables end in the order in which they were made, the last first, and not in that of the parts they got. */
LwVal lw_newest(LwFn *f, LwVal v) {
    if (!v.v || !v.cleanup.index) return v;
    lw_cleanup_off(f, v.cleanup);
    return lw_own(f, v.v);
}

bool lw_match(LwFn *f, const TtPat *pat, LwVal v, LwJump *otherwise) {
    if (!irb_reachable(&f->b)) return true;
    switch (pat->kind) {
    case TT_P_ANY: lw_drop_parts(f, v); return true;
    case TT_P_VAR: return lw_pattern(f, pat, lw_newest(f, v));
    case TT_P_TUPLE: return match_tuple(f, pat, v, otherwise);
    case TT_P_SOME: return match_case(f, pat, lw_optional_case(f, true), v, otherwise);
    case TT_P_CASE: return match_case(f, pat, pat->decl, v, otherwise);
    case TT_P_BOOL: return match_bool(f, pat, v, otherwise);
    case TT_P_IS: return match_type(f, pat, v, otherwise);
    case TT_P_EXPR: return match_expr(f, pat, v, otherwise);
    }
    return lw_refuse(f, ONE_WHY_BUG, ONE_CAP_PATTERNS, pat->loc, "a pattern without a kind");
}

/* ---- The conditions of if, guard and while ---- */

typedef struct LwLater { ONE_VEC(LwVal) items; } LwLater;

/* An element of a tuple is matched before the next one is made. `later`: what is in memory without a name. */
static bool make_and_match(LwFn *f, const TtExpr *e, const TtPat *pat, LwJump *otherwise, LwLater *later) {
    if (!irb_reachable(&f->b)) return true;
    if (e->kind == TT_E_TUPLE && pat->kind == TT_P_TUPLE && pat->sub_count == e->as.list.count) {
        for (uint32_t i = 0; i < pat->sub_count; i++) if (!make_and_match(f, e->as.list.items[i], pat->subs[i], otherwise, later)) return false;
        return true;
    }
    LwVal v;
    const bool unused = pat->kind == TT_P_ANY;
    if (unused && !lw_class(f, lw_type(f, e->ty)).address_only) return lw_unused(f, e);
    if (!lw_make(f, e, &v)) return false;
    if (unused) *ONE_PUSH(f->cx->arena, &later->items) = v;
    return unused || lw_match(f, pat, v, otherwise);
}

static bool match_cond(LwFn *f, const TtCond *c, LwJump *otherwise) {
    LwLater later = {0};
    if (!make_and_match(f, c->expr, c->pat, otherwise, &later)) return false;
    for (uint32_t i = later.items.count; i-- > 0;) lw_drop(f, later.items.items[i]);
    return true;
}

bool lw_cond(LwFn *f, const TtCond *conds, uint32_t count, LwJump *otherwise) {
    for (uint32_t i = 0; i < count && irb_reachable(&f->b); i++) {
        if (conds[i].kind == TT_COND_BOOL) {
            if (!lw_test(f, conds[i].expr, otherwise)) return false;
        } else if (!match_cond(f, &conds[i], otherwise)) {
            return false;
        }
    }
    return true;
}
