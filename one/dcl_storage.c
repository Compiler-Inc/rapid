/* dcl_storage.c: variables and subscripts: what has memory, which accessors exist and which of them have a symbol. */
#include "dcl_in.h"
#include "dcl_lists.h"
#include "sdk_image.h"

#include "parser.h"

#include <string.h>

#define BIT(acc) (1u << (acc))

bool dcl_acc_of_word(StrView word, DclAcc *out) {
    static const struct { const char *word; DclAcc acc; } table[] = {
        {"get", DCL_GET}, {"set", DCL_SET}, {"_modify", DCL_MODIFY}, {"modify", DCL_MODIFY}, {"_read", DCL_READ},
        {"read", DCL_READ}, {"willSet", DCL_WILL_SET}, {"didSet", DCL_DID_SET}, {"init", DCL_INIT_ACC},
        {"unsafeAddress", DCL_ADDRESS}, {"unsafeMutableAddress", DCL_MUT_ADDRESS},
        {"borrow", DCL_BORROW}, {"mutate", DCL_MUTATE},
    };
    for (size_t i = 0; i < sizeof table / sizeof table[0]; i++) {
        if (!sv_eq_cstr(word, table[i].word)) continue;
        *out = table[i].acc;
        return true;
    }
    return false;
}

const char *dcl_usual_value(DclAcc acc) {
    if (acc == DCL_DID_SET) return "oldValue";
    return acc == DCL_SET || acc == DCL_WILL_SET || acc == DCL_INIT_ACC ? "newValue" : NULL;
}

/* Unwrap parentheses and value-binding wrappers around a single pattern. */
static const AstPattern *unwrap_single_pattern(const AstPattern *p) {
    while (p) {
        if (p->kind == PAT_VALUE_BINDING) p = p->as.binding.inner;
        else if (p->kind == PAT_TUPLE && p->as.tuple.elem_count == 1 && !p->as.tuple.elems[0].label.len)
            p = p->as.tuple.elems[0].pat;
        else break;
    }
    return p;
}

/* False where the initial value belongs to a whole tuple of names, or there is no source. */
bool dcl_storage_ast(const Dcl *d, const AstAccessor **accs, uint32_t *count, const AstExpr **init, bool *block) {
    if (!d->ast || (d->kind != DCL_VAR && d->kind != DCL_SUBSCRIPT)) return false;
    AstPatternBinding b = {0};
    bool plain = true;
    if (d->kind == DCL_VAR) {
        uint32_t binding = 0;
        const AstPattern *name;
        if (!dcl_name_at(d->ast, d->sub, &binding, &name)) return false;
        b = d->ast->as.var_decl.bindings[binding];
        plain = unwrap_single_pattern(b.pattern) == name;
    } else {
        b.accessors = d->ast->as.func_decl.accessors;
        b.accessor_count = d->ast->as.func_decl.accessor_count;
        b.has_accessor_block = true;
    }
    if (accs) *accs = b.accessors;
    if (count) *count = b.accessor_count;
    if (init) *init = plain && !b.init_is_moved ? b.init : NULL;
    if (block) *block = b.has_accessor_block;
    return plain || !init || !b.init;
}

/* Its first value has gone into the inits. */
static bool is_moved(const Dcl *d) {
    uint32_t binding = 0;
    const AstPattern *name;
    return d->ast && d->kind == DCL_VAR && dcl_name_at(d->ast, d->sub, &binding, &name) &&
           d->ast->as.var_decl.bindings[binding].init_is_moved;
}

bool dcl_is_reference(const Dcl *type) {
    return type->kind == DCL_CLASS || type->kind == DCL_ACTOR ||
           (type->kind == DCL_PROTOCOL && (type->flags & DCL_F_CLASS_BOUND));
}

/* Only an `@attached(accessor)` macro can turn a stored property into a computed one. */
static bool macro_affects_storage(const Dcl *macro) {
    if (!macro || macro->kind != DCL_MACRO || !macro->ast) return true;
    const AstAttrList attrs = dcl_attrs(macro);
    for (uint32_t i = 0; i < attrs.count; i++) {
        if (!sv_eq_cstr(attrs.items[i].name, "@attached")) continue;
        const StrView s = attrs.items[i].raw_args;
        uint32_t from = 0;
        while (from < s.len && !((s.ptr[from] >= 'a' && s.ptr[from] <= 'z') || (s.ptr[from] >= 'A' && s.ptr[from] <= 'Z'))) from++;
        uint32_t to = from;
        while (to < s.len && ((s.ptr[to] >= 'a' && s.ptr[to] <= 'z') || (s.ptr[to] >= 'A' && s.ptr[to] <= 'Z'))) to++;
        if (sv_eq_cstr(sv_make(s.ptr + from, to - from), "accessor")) return true;
    }
    return false;
}

/* No wrapper and no accessor macro may decide how it is stored. A result builder only changes the memberwise init. */
bool dcl_storage_plain(OneCx *cx, const Dcl *d) {
    const AstAttrList attrs = dcl_attrs(d);
    for (uint32_t i = 0; i < attrs.count; i++) {
        const Dcl *found = NULL;
        const DclAttr role = dcl_attr(cx, &attrs.items[i], dcl_from_image(d) ? d : d->parent, d->file, &found);
        if (role == DCL_ATTR_BUILT_IN || role == DCL_ATTR_GLOBAL_ACTOR || role == DCL_ATTR_BUILDER) continue;
        if (role == DCL_ATTR_MACRO && found && !macro_affects_storage(found)) continue;
        return false;
    }
    return true;
}

/* ---- Which accessors have a symbol ---- */

static DclAccess set_access(const Dcl *d) {
    static const struct { uint64_t mod; DclAccess access; } table[] = {
        {MOD_PRIVATE_SET, DCL_PRIVATE}, {MOD_FILEPRIV_SET, DCL_FILEPRIVATE}, {MOD_INTERNAL_SET, DCL_INTERNAL},
        {MOD_PACKAGE_SET, DCL_PACKAGE}, {MOD_PUBLIC_SET, DCL_PUBLIC}, {MOD_OPEN_SET, DCL_OPEN},
    };
    for (size_t i = 0; i < sizeof table / sizeof table[0]; i++) {
        if ((dcl_mods(d) & table[i].mod) && table[i].access < d->access) return table[i].access;
    }
    return d->access;
}

/* A slot in the table of a class makes an accessor necessary that nobody could call otherwise. */
static bool has_slot(const Dcl *d) {
    return (d->parent->kind == DCL_CLASS || d->parent->kind == DCL_ACTOR) && !(d->flags & DCL_F_FINAL);
}

/* Whether a reader lends the value in place of a getter that hands out a copy: there is none, or the source says so. */
static bool is_lent(OneCx *cx, const Dcl *d) {
    if (dcl_has_attr(dcl_attrs(d), "@_borrowed")) return true;
    const Ty *type = dcl_type(cx, d);
    const Dcl *copyable = dcl_known(cx, DCL_K_COPYABLE);
    const GenSig *sig;
    if (d->kind == DCL_SUBSCRIPT && ty_is(type, TY_FUNC)) type = type->as.func.result;
    if (!ty_known(type)) return false;                                       /* who asks for the type refuses */
    const Dcl *decl = ty_decl(type);
    if (decl && (!(decl->flags & DCL_F_NONCOPYABLE) || !type->as.nominal.arg_count)) return (decl->flags & DCL_F_NONCOPYABLE) != 0;
    if (!decl && !ty_is_dependent(type)) return false;
    return copyable && dcl_sig(cx, d, &sig) && ty_conforms(cx, type, copyable, sig, NULL) == TY_NO;
}

static uint32_t module_level_entries(const Dcl *d, const DclStorage *s) {
    const uint32_t extra = s->written & (BIT(DCL_WILL_SET) | BIT(DCL_DID_SET));
    if (!s->stored || s->observed) return extra | BIT(DCL_GET) | (s->settable ? BIT(DCL_SET) : 0);
    if (!dcl_rec(d)->mod->evolution || dcl_rec(d)->local || !dcl_is_exported(d)) return 0;       /* the addressor only */
    if (!s->settable) return BIT(DCL_GET);
    return BIT(DCL_GET) | BIT(DCL_SET) | (set_access(d) > DCL_FILEPRIVATE ? BIT(DCL_MODIFY) : 0);
}

/* A protocol of the type may ask for a `modify` of a property that nobody else can see. */
static bool may_be_asked(OneCx *cx, const Dcl *d) {
    const Dcl *type = dcl_nominal(cx, d);
    DclList protocols, found;
    if (!type || type->kind == DCL_PROTOCOL) return false;
    if (!dl_all_protocols(cx, type, &protocols)) return true;           /* one that nobody calls does no harm */
    for (uint32_t i = 0; i < protocols.count; i++) {
        if (!dcl_lookup(cx, protocols.items[i], d->name, &found)) return true;
        for (uint32_t k = 0; k < found.count; k++) {
            const Dcl *r = found.items[k];
            if (r->kind == d->kind && r->parent == protocols.items[i] && !(r->flags & DCL_F_OBJC)) return true;
        }
    }
    return false;
}

static uint32_t entries(OneCx *cx, const Dcl *d, const DclStorage *s) {
    if (dcl_has_attr(dcl_attrs(d), "@NSManaged")) return 0;
    if (d->parent->kind == DCL_MODULE || dcl_rec(d)->local) return module_level_entries(d, s);
    const bool has_bm = (s->written & (BIT(DCL_BORROW) | BIT(DCL_MUTATE))) != 0;
    uint32_t bits = s->written | (has_bm ? 0u : BIT(DCL_GET));
    const bool requirement = d->parent->kind == DCL_PROTOCOL && !(d->flags & DCL_F_OBJC);
    if (!has_bm && is_lent(cx, d)) {
        if (requirement || s->stored || (s->written & (BIT(DCL_READ) | BIT(DCL_ADDRESS)))) bits &= ~BIT(DCL_GET);
        if (requirement || has_slot(d) || d->access > DCL_FILEPRIVATE) bits |= BIT(DCL_READ);
    }
    if (!s->settable || has_bm) return bits;
    bits |= BIT(DCL_SET);
    const bool through_objc = (d->flags & DCL_F_OBJC) && ((d->flags & DCL_F_DYNAMIC) || d->parent->kind != DCL_CLASS);
    if (!through_objc && (set_access(d) > DCL_FILEPRIVATE || has_slot(d) || may_be_asked(cx, d))) bits |= BIT(DCL_MODIFY);
    return bits;
}

/* ---- @storageRestrictions(initializes: a, b, accesses: c) ---- */

static const Dcl *stored_named(OneCx *cx, const Dcl *type, StrView name) {
    DclList found;
    const Dcl *direct = NULL, *any = NULL;
    bool direct_ambig = false, any_ambig = false;
    (void)dcl_lookup(cx, type, name, &found);
    for (uint32_t i = 0; i < found.count; i++) {
        const Dcl *m = found.items[i];
        if (m->kind != DCL_VAR || (m->flags & DCL_F_STATIC)) continue;
        if (m->parent == type) {
            if (direct) direct_ambig = true;
            direct = m;
        }
        if (any) any_ambig = true;
        any = m;
    }
    if (direct) return direct_ambig ? NULL : direct;
    return any_ambig ? NULL : any;
}

typedef enum Listed { LISTED_END = 0, LISTED_INITIALIZES, LISTED_ACCESSES, LISTED_OTHER } Listed;

typedef struct Restricted {
    StrView args;
    uint32_t at;
    Listed in;                      /* the list that the last word stands in */
} Restricted;

/* The next property that the attribute names, and which list it is in. */
static Listed next_restricted(Restricted *r, StrView *name) {
    const StrView s = r->args;
    while (r->at < s.len) {
        if (!dcl_is_word_char(s.ptr[r->at])) {
            r->at++;
            continue;
        }
        const uint32_t start = r->at;
        while (r->at < s.len && dcl_is_word_char(s.ptr[r->at])) r->at++;
        *name = sv_make(s.ptr + start, r->at - start);
        uint32_t next = r->at;
        while (next < s.len && (s.ptr[next] == ' ' || s.ptr[next] == '\t' || s.ptr[next] == '\n' || s.ptr[next] == '\r')) next++;
        if (next == s.len || s.ptr[next] != ':') return r->in ? r->in : LISTED_OTHER;
        r->in = sv_eq_cstr(*name, "initializes") ? LISTED_INITIALIZES : sv_eq_cstr(*name, "accesses") ? LISTED_ACCESSES : LISTED_OTHER;
    }
    return LISTED_END;
}

static bool restrictions(OneCx *cx, const Dcl *d, const AstAttr *attr, DclStorage *out) {
    Arena *arena = dcl_table(cx)->arena;
    const Dcl *type = dcl_nominal(cx, d);
    DclVec lists[2] = {{0}, {0}};
    Restricted r = {.args = attr->raw_args};
    StrView name;
    for (Listed in; type && (in = next_restricted(&r, &name)) != LISTED_END;) {
        const Dcl *field = in == LISTED_OTHER ? NULL : stored_named(cx, type, name);
        if (!field) return dcl_unknown(cx, d, "a property that its init accessor names is not found");
        *ONE_PUSH(arena, &lists[in == LISTED_ACCESSES]) = field;
    }
    out->initializes = (DclList){lists[0].items, lists[0].count};
    out->accesses = (DclList){lists[1].items, lists[1].count};
    return type != NULL;
}

/* NULL: it has none. */
static const AstAccessor *init_accessor(const Dcl *d) {
    const AstAccessor *accs;
    uint32_t count;
    if (d->kind != DCL_VAR || (d->flags & DCL_F_STATIC) || !dcl_storage_ast(d, &accs, &count, NULL, NULL)) return NULL;
    for (uint32_t i = 0; i < count; i++) {
        DclAcc acc;
        if (dcl_acc_of_word(accs[i].kind, &acc) && acc == DCL_INIT_ACC) return &accs[i];
    }
    return NULL;
}

bool dcl_has_init_accessor(const Dcl *d) { return init_accessor(d) != NULL; }

bool dcl_calls_init_accessor(const Dcl *d) {
    const AstAccessor *a = init_accessor(d);
    return a && !a->of_wrapper;
}

/* The storage nearly always stands right before or behind the property that sets it. */
static const Dcl *member_near(const DclVec *members, uint32_t at, StrView name) {
    for (uint32_t by = 1; by <= at || at + by < members->count; by++) {
        const Dcl *before = by <= at ? members->items[at - by] : NULL, *behind = at + by < members->count ? members->items[at + by] : NULL;
        if (before && before->kind == DCL_VAR && !(before->flags & DCL_F_STATIC) && sv_eq(before->name, name)) return before;
        if (behind && behind->kind == DCL_VAR && !(behind->flags & DCL_F_STATIC) && sv_eq(behind->name, name)) return behind;
    }
    return NULL;
}

void dcl_link_init_accessors(OneCx *cx, const Dcl *type) {
    DclBody *body = dcl_body_of(cx, type);
    for (uint32_t i = 0; i < body->members.count; i++) {
        const AstAccessor *a = init_accessor(body->members.items[i]);
        bool by_nil;
        if (!a) continue;
        const AstAttr *limits = dcl_get_attr(a->attrs, "@storageRestrictions");
        body->init_accessors = true;
        Restricted r = {.args = limits ? limits->raw_args : sv_empty()};
        StrView name;
        for (Listed in; (in = next_restricted(&r, &name)) != LISTED_END;) {
            const Dcl *field = in == LISTED_INITIALIZES ? member_near(&body->members, i, name) : NULL;
            if (!field) continue;
            DclFacts *f = dcl_facts_of(cx, field);
            f->set_twice |= f->set_through != NULL;
            if (!f->set_through) f->set_through = body->members.items[i];
            f->set_by_value |= dcl_starts_out_set(body->members.items[i], &by_nil) || is_moved(body->members.items[i]);
        }
    }
}

const Dcl *dcl_set_through(const Dcl *field) {
    const DclFacts *f = dcl_rec(field)->facts;
    return f ? f->set_through : NULL;
}

bool dcl_set_twice(const Dcl *field) {
    const DclFacts *f = dcl_rec(field)->facts;
    return f && f->set_twice;
}

bool dcl_value_replaced(const Dcl *field) {
    const DclFacts *f = dcl_rec(field)->facts;
    return f && f->set_by_value;
}

/* ---- dcl_storage ---- */

static bool read_accessors(OneCx *cx, const Dcl *d, const AstAccessor *accs, uint32_t count, DclStorage *out) {
    for (uint32_t i = 0; i < count; i++) {
        DclAcc acc;
        if (!dcl_acc_of_word(accs[i].kind, &acc)) return dcl_unknown(cx, d, "an accessor that is not known");
        out->written |= BIT(acc);
        if (acc == DCL_GET || acc == DCL_READ || acc == DCL_BORROW || acc == DCL_ADDRESS)
            out->get_mutating |= (accs[i].mods & MOD_MUTATING) != 0;
        if (acc == DCL_SET || acc == DCL_MODIFY || acc == DCL_MUTATE || acc == DCL_MUT_ADDRESS) {
            out->set_nonmutating |= (accs[i].mods & MOD_NONMUTATING) != 0;
        }
        const AstAttr *limits = acc == DCL_INIT_ACC ? dcl_get_attr(accs[i].attrs, "@storageRestrictions") : NULL;
        if (limits && !restrictions(cx, d, limits, out)) return false;
    }
    return true;
}

/* `subscript(i: Int) -> T { body }`: the parser leaves the body with the subscript, where a variable gets a `get`. */
static const AstAccessor *short_getter(OneCx *cx, const Dcl *d, uint32_t *count) {
    if (!d->ast || !d->ast->as.func_decl.has_body) return NULL;
    DclFacts *f = dcl_facts_of(cx, d);
    if (!f->short_getter) {
        f->short_getter = ONE_NEW(dcl_table(cx)->arena, AstAccessor);
        *f->short_getter = (AstAccessor){.kind = sv_from_cstr("get"), .has_body = true, .body = d->ast->as.func_decl.body,
                                         .body_count = d->ast->as.func_decl.body_count,
                                         .body_end = d->ast->as.func_decl.body_end};
    }
    *count = 1;
    return f->short_getter;
}

static bool in_value_type(OneCx *cx, const Dcl *d) {
    const Dcl *type = dcl_nominal(cx, d);
    return type && !(d->flags & DCL_F_STATIC) && !dcl_is_reference(type);
}

static bool make_storage(OneCx *cx, const Dcl *d, DclStorage *out) {
    const AstAccessor *accs;
    uint32_t count;
    bool block;
    *out = (DclStorage){0};
    if (d->kind == DCL_PARAM) {
        *out = (DclStorage){.stored = true, .settable = !(d->flags & DCL_F_LET), .direct_here = true};
        return true;
    }
    if (d->kind != DCL_VAR && d->kind != DCL_SUBSCRIPT) return dcl_unknown(cx, d, "neither variable nor subscript");
    if (!dcl_storage_ast(d, &accs, &count, &out->init, &block)) {
        uint32_t binding;
        const AstPattern *name;
        const bool in_pattern = d->kind == DCL_VAR && d->ast && dcl_name_at(d->ast, d->sub, &binding, &name);
        const Dcl *nom = dcl_nominal(cx, d);
        if (!in_pattern || (nom && !(d->flags & DCL_F_STATIC) && ((nom->kind == DCL_STRUCT && (d->flags & DCL_F_LET)) || count || block)))
            return dcl_unknown(cx, d, "one of several names for one initial value");
        if (dcl_rec(d)->local) {
            *out = (DclStorage){.stored = true, .settable = !(d->flags & DCL_F_LET), .direct_here = true};  /* the statement sets it */
            return true;
        }
        /* A global, static, or stored tuple property: one initializer expression serves all names. */
        out->init = d->ast->as.var_decl.bindings[binding].init;
    }
    if (d->kind == DCL_SUBSCRIPT && !count) accs = short_getter(cx, d, &count);
    if (!read_accessors(cx, d, accs, count, out)) return false;
    const uint32_t observers = BIT(DCL_WILL_SET) | BIT(DCL_DID_SET),
                   setters = BIT(DCL_SET) | BIT(DCL_MODIFY) | BIT(DCL_MUTATE) | BIT(DCL_MUT_ADDRESS);
    const bool requirement = d->parent->kind == DCL_PROTOCOL, managed = dcl_has_attr(dcl_attrs(d), "@NSManaged");
    const bool has_storage_attr = dcl_has_attr(dcl_attrs(d), "@_hasStorage") &&
                                  (d->parent->kind == DCL_STRUCT || d->parent->kind == DCL_CLASS || d->parent->kind == DCL_ACTOR);
    const bool computed = d->kind == DCL_SUBSCRIPT || (out->written & ~observers) || requirement;
    const bool lazy = (d->flags & DCL_F_LAZY) != 0;
    const bool inherited = !computed && (d->flags & DCL_F_OVERRIDE);                                 /* observers only */
    if (!has_storage_attr && !computed && (block && !count)) return dcl_unknown(cx, d, "an accessor block that did not parse");
    if (!has_storage_attr && !computed && !managed && !lazy && !inherited && !dcl_storage_plain(cx, d))
        return dcl_unknown(cx, d, "a wrapper or macro that is not expanded");
    out->stored = has_storage_attr || (!computed && !managed && !lazy && !inherited);
    out->observed = !computed && (out->written & observers);
    out->settable = computed ? (out->written & setters) != 0 : !(d->flags & DCL_F_LET);
    const DclMod *mod = dcl_rec(d)->mod;
    const DclImageOps *image = dcl_from_image(d) ? DCL_OPS(d) : (mod && mod->over) ? mod->over : NULL;
    void *image_ctx = dcl_from_image(d) ? DCL_OPS_CTX(d) : (mod && mod->over) ? mod->over_ctx : NULL;
    if (image && image->correct) {
        image->correct(cx, image_ctx, d, accs, count, out);
    } else if (mod && mod->over) {
        const SdkForeign *f = dcl_foreign(cx, d);
        const SdkForeign *around = d->parent && d->parent->kind != DCL_MODULE ? dcl_foreign(cx, d->parent) : NULL;
        if (f && f->kind == SDK_FOREIGN_FIELD) {
            const bool shared = (around && around->kind == SDK_FOREIGN_UNION) || (f->flags & SDK_FOREIGN_BITFIELD);
            if (shared) {
                out->stored = false;
                out->maybe_stored = true;
            }
        }
    }
    const uint64_t mods = dcl_mods(d);
    out->is_ref = (mods & (MOD_WEAK | MOD_UNOWNED | MOD_UNOWNED_SAFE | MOD_UNOWNED_UNSAFE)) != 0;
    out->ref = (mods & MOD_WEAK) ? TY_REF_WEAK : (mods & MOD_UNOWNED_UNSAFE) ? TY_REF_UNMANAGED : TY_REF_UNOWNED;
    out->copies = dcl_has_attr(dcl_attrs(d), "@NSCopying");
    const bool value = in_value_type(cx, d);
    out->get_mutating = value && (out->get_mutating || (lazy && !computed));
    out->set_nonmutating = !value || out->set_nonmutating;
    out->entry_points = entries(cx, d, out);
    for (int acc = 0; image && image->has_accessor && acc < DCL_ACC_COUNT; acc++) {
        if ((out->entry_points & ~out->written & BIT(acc)) && !image->has_accessor(cx, image_ctx, d, (DclAcc)acc)) {
            out->entry_points &= ~BIT(acc);
        }
    }
    const Dcl *type = dcl_nominal(cx, d);
    const bool overridable = type && (type->kind == DCL_CLASS || type->kind == DCL_ACTOR) && !(d->flags & DCL_F_FINAL);
    /* Whether the type is frozen counts for what its values contain, not for its static properties. */
    const bool of_value = type && !(d->flags & DCL_F_STATIC);
    const bool resilient = of_value ? (type->flags & DCL_F_RESILIENT) != 0 :
                           dcl_rec(d)->mod->image && dcl_rec(d)->mod->evolution && !dcl_has_attr(dcl_attrs(d), "@_fixed_layout");
    out->direct_here = out->stored && !out->observed && !overridable && !resilient && !(d->flags & DCL_F_DYNAMIC) &&
                       !(out->written & (setters | BIT(DCL_GET)));                       /* an interface hides observers so */
    return true;
}

bool dcl_storage(OneCx *cx, const Dcl *d, DclStorage *out) {
    dcl_settle(cx);
    if (dcl_from_image(d) && DCL_OPS(d)->storage) {
        const DclImageOps *ops = DCL_OPS(d);
        *out = (DclStorage){0};
        return ops->storage(cx, DCL_OPS_CTX(d), d, out);
    }
    DclFacts *f = dcl_facts_of(cx, d);
    /* The accessors depend on the type. One that comes from the body of the getter needs the getter as a declaration, so it
     * is worked out before this is called busy. */
    if (f->storage.state == DCL_ASK_NEW && d->kind == DCL_VAR && f->type.state == DCL_ASK_NEW) (void)dcl_type(cx, d);
    const DclAsked asked = dcl_ask(dcl_table(cx), &f->storage);
    *out = (DclStorage){0};
    if (asked == DCL_ASK_BUSY) return dcl_unknown(cx, d, "storage that depends on itself");
    if (asked == DCL_ASK_NEW) {
        f->storage_known = make_storage(cx, d, &f->storage_answer);
        dcl_told(dcl_table(cx), &f->storage, f->storage_known);
    }
    if (f->storage_known) *out = f->storage_answer;
    return f->storage_known;
}

/* ---- Accessors as declarations ---- */

const Dcl *dcl_accessor(OneCx *cx, const Dcl *d, DclAcc which) {
    DclStorage s;
    if (dcl_from_image(d) && DCL_OPS(d)->accessor) {
        const DclImageOps *ops = DCL_OPS(d);
        return ops->accessor(cx, DCL_OPS_CTX(d), d, which);
    }
    DclFacts *f = dcl_facts_of(cx, d);
    if (f->accessors[which]) return f->accessors[which];
    if (!dcl_storage(cx, d, &s)) return NULL;
    /* Runtime-provided properties have selectors but no Swift bodies to emit. */
    if (!((s.written | s.entry_points) & BIT(which)) &&
        !((which == DCL_GET || (s.settable && which == DCL_SET)) && dcl_has_attr(dcl_attrs(d), "@NSManaged"))) return NULL;
    DclRec *r = dcl_new(cx, DCL_ACCESSOR, d->name, d);
    const AstAccessor *accs = NULL;
    uint32_t count = 0;
    (void)dcl_storage_ast(d, &accs, &count, NULL, NULL);
    if (d->kind == DCL_SUBSCRIPT && !count) accs = short_getter(cx, d, &count);
    for (uint32_t i = 0; i < count; i++) {
        DclAcc acc;
        if (dcl_acc_of_word(accs[i].kind, &acc) && acc == which) r->d.acc_ast = &accs[i];
    }
    const bool writes = which == DCL_SET || which == DCL_MODIFY || which == DCL_MUTATE || which == DCL_MUT_ADDRESS;
    const bool observer = which == DCL_WILL_SET || which == DCL_DID_SET;
    r->d.acc = which;
    r->d.loc = d->loc;
    r->d.access = r->formal = observer ? DCL_PRIVATE : writes ? set_access(d) : d->access;
    r->d.flags = d->flags & (DCL_F_STATIC | DCL_F_FINAL | DCL_F_OVERRIDE | DCL_F_OBJC | DCL_F_DYNAMIC | DCL_F_OPTIONAL |
                             DCL_F_INLINABLE | DCL_F_TRANSPARENT | DCL_F_UNAVAILABLE);
    if (!r->d.acc_ast) r->d.flags |= DCL_F_IMPLICIT;
    /* An init accessor gives storage its first value, whatever the setter does. */
    if (r->d.acc == DCL_INIT_ACC || (writes || observer ? !s.set_nonmutating : s.get_mutating)) r->d.flags |= DCL_F_MUTATING;
    if (which == DCL_GET || which == DCL_READ || which == DCL_BORROW) r->d.flags |= d->flags & (DCL_F_ASYNC | DCL_F_THROWS);
    if (r->d.acc_ast && (which == DCL_GET || which == DCL_READ || which == DCL_BORROW || which == DCL_ADDRESS)) {
        if (r->d.acc_ast->mods & MOD_CONSUMING) r->d.flags |= DCL_F_CONSUMING;
        if (r->d.acc_ast->mods & MOD_BORROWING) r->d.flags |= DCL_F_BORROWING;
    }
    r->local = dcl_rec(d)->local;
    r->settled = true;
    f->accessors[which] = &r->d;
    return &r->d;
}

bool dcl_sees_setter(OneCx *cx, const Dcl *d) {
    const uint64_t own = MOD_PRIVATE_SET | MOD_FILEPRIV_SET | MOD_INTERNAL_SET | MOD_PACKAGE_SET;
    if (!d->ast || !(dcl_mods(d) & own)) return true;
    /* As the setter would be. A stored global has none that others could call. */
    DclRec set = *dcl_rec(d);
    set.d.access = set_access(d);
    return dcl_visible(&set.d, dcl_file_of(cx, cx->file));
}

/* ---- @_rawLayout ---- */

/* The text between `label:` and the next comma outside brackets. */
static StrView argument(StrView args, const char *label) {
    const size_t n = strlen(label);
    uint32_t depth = 0, start = 0;
    for (uint32_t i = 0; i <= args.len; i++) {
        const char c = i < args.len ? args.ptr[i] : ',';
        if (c == '<' || c == '[' || c == '(') depth++;
        if ((c == '>' || c == ']' || c == ')') && depth) depth--;
        if (c != ',' && !(c == ')' && !depth)) continue;
        if (depth > (args.len && args.ptr[0] == '(' ? 1u : 0u)) continue;
        while (start < i && strchr(" (", args.ptr[start])) start++;
        if (i - start > n && memcmp(args.ptr + start, label, n) == 0 && args.ptr[start + n] == ':') {
            uint32_t from = start + (uint32_t)n + 1, end = i;
            while (from < end && args.ptr[from] == ' ') from++;
            while (end > from && strchr(" )", args.ptr[end - 1]) && i == args.len) end--;
            return sv_make(args.ptr + from, end - from);
        }
        start = i + 1;
    }
    return sv_empty();
}

static const Ty *type_from_text(OneCx *cx, StrView text, const Dcl *scope) {
    Arena *arena = dcl_table(cx)->arena;
    const char *line = one_printf(arena, "typealias _T = %.*s\n", (int)text.len, text.ptr);
    ParseResult result;
    const SourceFile *file = parse_source_file(arena, line, (uint32_t)strlen(line), &result);
    if (!result.ok || file->decl_count != 1 || file->decls[0]->kind != DECL_TYPEALIAS) return ty_unknown(cx);
    return dcl_resolve(cx, file->decls[0]->as.alias_decl.aliased_type, scope);
}

static bool number_from_text(StrView text, uint32_t *out) {
    uint64_t value = 0;
    for (uint32_t i = 0; i < text.len; i++) {
        if (text.ptr[i] < '0' || text.ptr[i] > '9') return false;
        value = value * 10 + (uint32_t)(text.ptr[i] - '0');
        if (value > UINT32_MAX) return false;
    }
    *out = (uint32_t)value;
    return text.len > 0;
}

bool dcl_raw_layout(OneCx *cx, const Dcl *type, DclRawLayout *out) {
    *out = (DclRawLayout){0};
    if (dcl_from_image(type) && DCL_OPS(type)->raw_layout) {
        const DclImageOps *ops = DCL_OPS(type);
        return ops->raw_layout(cx, DCL_OPS_CTX(type), type, out);
    }
    const AstAttr *a = dcl_get_attr(dcl_attrs(type), "@_rawLayout");
    if (!a) return false;
    out->moves_as_like = argument(a->raw_args, "movesAsLike").len > 0;
    for (uint32_t i = 0; i + 11 <= a->raw_args.len; i++) out->moves_as_like |= !memcmp(a->raw_args.ptr + i, "movesAsLike", 11);
    const StrView array = argument(a->raw_args, "likeArrayOf"), like = array.len ? array : argument(a->raw_args, "like");
    if (!like.len) {
        return (number_from_text(argument(a->raw_args, "size"), &out->size) &&
                number_from_text(argument(a->raw_args, "alignment"), &out->align)) ||
               dcl_unknown(cx, type, "the arguments of @_rawLayout are not understood");
    }
    out->like = type_from_text(cx, like, type);
    if (array.len) {
        uint32_t count;
        const StrView text = argument(a->raw_args, "count");
        out->count = number_from_text(text, &count) ? ty_integer(cx, count) : type_from_text(cx, text, type);
    }
    return (ty_known(out->like) && (!array.len || ty_known(out->count))) ||
           dcl_unknown(cx, type, "a type in @_rawLayout is not known");
}
