/*
 * conf_record.c - conformance descriptors, witness tables and the code around them.
 *
 * A conformance takes one of three forms:
 *
 *   constant   the table `WP` is complete in the object, apart from associated types and conformances, which are
 *              references that the runtime replaces when they are first used
 *   dependent  the table depends on generic arguments, or on another table without a constant address. The object
 *              holds a pattern, and the runtime makes one table for each conforming type. Tables of conditions are in
 *              the words before the table: condition i is at word -1 - i
 *   resilient  the protocol belongs to a module that evolves, so the table's layout is known at run time only. The
 *              descriptor lists the witnesses by requirement, and the runtime fills the table in
 */
#include "conf.h"
#include "rt_source.h"

#include <stdarg.h>
#include <stdio.h>

/* ---- Conformance descriptor flags ---- */

enum {
    MC_TYPE_DIRECT = 0u << 3,       /* relative reference to the type descriptor */
    MC_TYPE_INDIRECT = 1u << 3,     /* relative reference to a pointer to it */
    MC_TYPE_OBJC_NAME = 2u << 3,    /* relative reference to the name of an Objective-C class */
    MC_RETROACTIVE = 1u << 6,
    MC_IMPORTED = 1u << 7,          /* made with the import of a header: not the only one of its kind */
    MC_CONDITIONS_SHIFT = 8,
    MC_CONDITIONS_MAX = 0xFF,
    MC_RESILIENT_WITNESSES = 1u << 16,
    MC_GENERIC_TABLE = 1u << 17,
    MC_GLOBAL_ACTOR = 1u << 19,
};

enum { INSTANTIATION_CACHE_WORDS = 16 };

/* ---- Text and symbols ---- */

__attribute__((format(printf, 2, 3)))
static const char *text(RtEmit *e, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    char *copy = n < 0 ? NULL : (char *)arena_alloc(e->arena, (size_t)n + 1u, 1);
    if (!copy) {
        rt_refuse(e, "out of memory");
        return NULL;
    }
    va_start(ap, fmt);
    vsnprintf(copy, (size_t)n + 1u, fmt, ap);
    va_end(ap);
    return copy;
}

static bool defined(const RtEmit *e, const char *symbol) {
    int i = me_find_sym(&e->mod->me, symbol);
    return i >= 0 && e->mod->me.syms[i].sec_idx >= 0;
}

static const char *pointer_to(RtEmit *e, const char *symbol) {
    MeBuilder *m = &e->mod->me;
    int s = e->mod->secs.data_const;
    const char *slot = text(e, "l_got.%s", symbol + 1);
    if (!slot || defined(e, slot)) return slot;
    me_align(m, s, 3);
    me_def_here(m, slot, s, false, false, false);
    me_emit_ptr(m, s, symbol);
    return slot;
}

static const RtDecl *module_of(const RtDecl *d) {
    while (d && d->kind != RT_DECL_MODULE) d = d->parent;
    return d;
}

static bool same_module(const RtDecl *a, const RtDecl *b) {
    a = module_of(a);
    b = module_of(b);
    return a == b || (a && b && a->name && b->name && strcmp(a->name, b->name) == 0);
}

/* The access of a declaration is limited by everything around it. */
static RtAccess visible_access(const RtDecl *d) {
    RtAccess a = RT_ACCESS_OPEN;
    while (d && d->kind != RT_DECL_MODULE) {
        if (d->kind == RT_DECL_EXTENSION) {
            d = d->extended;
            continue;
        }
        /* nothing outside the function can name a local type */
        RtAccess own = d->kind == RT_DECL_FUNC || d->kind == RT_DECL_VAR || d->kind == RT_DECL_SUBSCRIPT
            ? RT_ACCESS_PRIVATE
            : (d->usable_from_inline && d->access == RT_ACCESS_INTERNAL ? RT_ACCESS_PUBLIC : d->access);
        if (own < a) a = own;
        d = d->parent;
    }
    return a;
}

static RtAccess access_of(const ConfConformance *c) {
    RtAccess type = visible_access(c->type->decl), proto = visible_access(c->proto->decl);
    return type < proto ? type : proto;
}

/* What importing gives to a type is in every object that uses it, and the linker keeps one of them. */
static void define(RtEmit *e, const ConfConformance *c, const char *symbol, int section, RtAccess access) {
    bool external = access >= RT_ACCESS_INTERNAL;
    bool hidden = access == RT_ACCESS_INTERNAL && !e->exported;
    bool shared = c->imported && external;
    me_def_here(&e->mod->me, symbol, section, external, shared, hidden || shared);
}

/* ---- What a conformance consists of ---- */

static bool needs_table(const RtDecl *proto) {
    return !proto->is_marker && !proto->is_objc && proto->origin != RT_ORIGIN_OBJC;
}

static bool is_table_requirement(const RtRequirement *r) {
    return r->kind == RT_REQ_CONFORMS && needs_table(r->proto);
}

static bool has_parameter(const RtType *t) {
    if (!t) return false;
    if (t->kind == RT_TY_PARAM || t->kind == RT_TY_ASSOC) return true;
    for (size_t i = 0; i < t->nargs; i++)
        if (has_parameter(t->args[i])) return true;
    for (size_t i = 0; i < t->nelems; i++)
        if (has_parameter(t->elems[i].type)) return true;
    for (size_t i = 0; i < t->nconstraints; i++)
        if (has_parameter(t->constraints[i].type)) return true; /* the subject is about Self of the existential */
    return has_parameter(t->result) || has_parameter(t->error) || has_parameter(t->global_actor) ||
           has_parameter(t->superclass);
}

/* A parameter that another type fixes is not an argument. Of two equal parameters the first one is. */
static bool is_key_parameter(const RtGenericSig *sig, unsigned depth, unsigned index) {
    for (size_t i = 0; i < sig->nreqs; i++) {
        const RtRequirement *r = &sig->reqs[i];
        if (r->kind != RT_REQ_SAME_TYPE) continue;
        const RtType *a = r->subject, *b = r->type;
        bool is_a = a->kind == RT_TY_PARAM && a->depth == depth && a->index == index;
        if (b->kind == RT_TY_PARAM) {
            bool is_b = b->depth == depth && b->index == index;
            if (a->kind != RT_TY_PARAM) continue;
            bool a_first = a->depth < b->depth || (a->depth == b->depth && a->index < b->index);
            if (a_first ? is_b : is_a) return false;
        } else if (is_a && b->kind != RT_TY_ASSOC) {
            return false;
        }
    }
    return true;
}

static bool has_fixed_parameter(const RtGenericSig *sig, const RtType *t) {
    if (!t) return false;
    if (t->kind == RT_TY_PARAM) return !is_key_parameter(sig, t->depth, t->index);
    for (size_t i = 0; i < t->nargs; i++)
        if (has_fixed_parameter(sig, t->args[i])) return true;
    for (size_t i = 0; i < t->nelems; i++)
        if (has_fixed_parameter(sig, t->elems[i].type)) return true;
    for (size_t i = 0; i < t->nconstraints; i++)
        if (has_fixed_parameter(sig, t->constraints[i].type)) return true;
    return has_fixed_parameter(sig, t->result) || has_fixed_parameter(sig, t->error) ||
           has_fixed_parameter(sig, t->global_actor) || has_fixed_parameter(sig, t->superclass);
}

/* `t` with the parameters that `sig` fixes replaced by what they are: under T == Int, [T] is [Int]. */
static const RtType *reduce(RtEmit *e, const RtGenericSig *sig, const RtType *t) {
    if (!sig || !t || !has_fixed_parameter(sig, t)) return t;
    size_t n = rt_sig_param_count(sig), k = 0;
    const RtType **fixed = ARENA_ALLOC_N(e->arena, const RtType *, n);
    for (unsigned d = 0; d < sig->ndepths; d++)
        for (unsigned i = 0; i < sig->params_per_depth[d]; i++) fixed[k++] = rt_type_param(e, d, i);
    for (size_t i = 0; i < sig->nreqs; i++) {
        const RtType *a = sig->reqs[i].subject, *b = sig->reqs[i].type;
        if (sig->reqs[i].kind != RT_REQ_SAME_TYPE || a->kind != RT_TY_PARAM || b->kind == RT_TY_ASSOC) continue;
        if (b->kind == RT_TY_PARAM && is_key_parameter(sig, a->depth, a->index)) {
            const RtType *first = a;
            a = b;
            b = first;
        }
        fixed[rt_sig_param_ordinal(sig, a->depth, a->index)] = b;
    }
    /* what replaces a parameter may name another one */
    for (size_t i = 0; i < n && has_fixed_parameter(sig, t); i++) t = rt_type_substitute(e, t, sig, fixed);
    if (has_fixed_parameter(sig, t)) {
        rt_refuse(e, "same-type requirements that go around in a circle");
        return NULL;
    }
    return t;
}

static bool is_self(const RtType *t) { return t->kind == RT_TY_PARAM && t->depth == 0 && t->index == 0; }

/* Members of Self are the same type under every protocol that declares the name. */
static bool same_subject(const RtType *a, const RtType *b) {
    if (a->kind != b->kind) return false;
    if (a->kind == RT_TY_PARAM) return a->depth == b->depth && a->index == b->index;
    return a->kind == RT_TY_ASSOC && strcmp(a->name, b->name) == 0 && same_subject(a->result, b->result);
}

static const ConfConformance *described(const ConfConformance *c, size_t requirement) {
    return c->refs ? c->refs[requirement].own : NULL;
}

/* What is known about the table of a conformance that is not described here, or NULL. */
static const ConfRef *told(const ConfConformance *c, size_t requirement) {
    const ConfRef *r = c->refs ? &c->refs[requirement] : NULL;
    return r && !r->own && r->table != CONF_TABLE_UNKNOWN ? r : NULL;
}

/* The conformance of the same type to `proto` or to a protocol that `proto` inherits. */
static const ConfConformance *find_base(const ConfConformance *c, const RtDecl *proto) {
    if (c->proto->decl == proto) return c;
    for (size_t i = 0; i < c->proto->nreqs; i++) {
        const RtRequirement *r = &c->proto->reqs[i];
        const ConfConformance *own = described(c, i);
        if (!own || r->kind != RT_REQ_CONFORMS || !is_self(r->subject)) continue;
        const ConfConformance *found = find_base(own, proto);
        if (found) return found;
    }
    return NULL;
}

/* The type that meets the associated type `name`, in this conformance or in one it is based on. */
static const RtType *find_member_type(RtEmit *e, const ConfConformance *c, const char *name) {
    for (size_t i = 0; i < c->proto->nassocs; i++)
        if (strcmp(c->proto->assocs[i].name, name) == 0) return reduce(e, c->sig, c->assoc_types[i]);
    for (size_t i = 0; i < c->proto->nreqs; i++) {
        const RtRequirement *r = &c->proto->reqs[i];
        const ConfConformance *own = described(c, i);
        if (!own || r->kind != RT_REQ_CONFORMS || !is_self(r->subject)) continue;
        const RtType *found = find_member_type(e, own, name);
        if (found) return found;
    }
    return NULL;
}

/* A described conformance of the associated type `subject` that has a member `name`. */
static const ConfConformance *find_member_conformance(RtEmit *e, const ConfConformance *c, const RtType *subject,
                                                      const char *name) {
    for (size_t i = 0; i < c->proto->nreqs; i++) {
        const RtRequirement *r = &c->proto->reqs[i];
        const ConfConformance *own = described(c, i), *found = NULL;
        if (!own || r->kind != RT_REQ_CONFORMS) continue;
        if (is_self(r->subject)) found = find_member_conformance(e, own, subject, name);
        else if (same_subject(r->subject, subject) && find_member_type(e, own, name)) found = own;
        if (found) return found;
    }
    return NULL;
}

/* The type through which `type` conforms: itself, or the superclass that declares the conformance. */
static const RtType *conforming_type(RtEmit *e, const ConfConformance *c, const RtType *type) {
    for (const RtType *t = type; t && t->kind == RT_TY_NOMINAL;) {
        if (t->decl == c->type->decl) return t;
        if (t->decl->kind != RT_DECL_CLASS || !t->decl->superclass) break;
        t = rt_type_substitute(e, t->decl->superclass, &t->decl->sig, t->args);
    }
    rt_refuse(e, "a type does not have the conformance of %s to %s", c->type->decl->name, c->proto->decl->name);
    return NULL;
}

/* A type of the conformance `c`, as it is for the instance `type` of its generic type. */
static const RtType *in_instance(RtEmit *e, const ConfConformance *c, const RtType *t, const RtType *type) {
    if (!has_parameter(t)) return t;
    if (type == c->type) return t;
    size_t n = c->sig ? rt_sig_param_count(c->sig) : 0;
    if (!n || n != type->nargs) {
        rt_refuse(e, "generic arguments of %s do not match its conformance to %s", type->decl->name,
                  c->proto->decl->name);
        return NULL;
    }
    return rt_type_substitute(e, t, c->sig, type->args);
}

/* What a type in terms of the protocol's Self is for this conformance. */
static const RtType *witness_type(RtEmit *e, const ConfConformance *c, const RtType *t) {
    if (is_self(t)) return reduce(e, c->sig, c->type);
    if (t->kind != RT_TY_ASSOC) {
        rt_refuse(e, "unexpected subject in the requirements of %s", c->proto->decl->name);
        return NULL;
    }
    const RtType *found = NULL;
    if (is_self(t->result)) {
        found = find_member_type(e, c, t->name);
    } else {
        const RtType *base = witness_type(e, c, t->result);
        if (!base) return NULL;
        if (base->kind == RT_TY_PARAM || base->kind == RT_TY_ASSOC) {
            RtType *member = ARENA_ALLOC(e->arena, RtType);
            *member = *t;
            member->result = base;
            return member;
        }
        const ConfConformance *own = find_member_conformance(e, c, t->result, t->name);
        const RtType *type = own ? conforming_type(e, own, base) : NULL;
        if (type) found = in_instance(e, own, find_member_type(e, own, t->name), type);
    }
    if (!found) rt_refuse(e, "unknown associated type %s in the conformance of %s to %s", t->name,
                          c->type->decl->name, c->proto->decl->name);
    return found;
}

/* What the description has to contain for anything else to work. */
static bool check(RtEmit *e, const ConfConformance *c) {
    if (!c->type || c->type->kind != RT_TY_NOMINAL || !c->type->decl)
        return rt_refuse(e, "conformance of something other than a struct, enum or class");
    const char *type = c->type->decl->name, *proto = c->proto && c->proto->decl ? c->proto->decl->name : NULL;
    if (!proto || !module_of(c->context)) return rt_refuse(e, "incomplete conformance of %s", type);
    if ((c->proto->nassocs && !c->assoc_types) || (c->nconditions && !c->sig) || (has_parameter(c->type) && !c->sig))
        return rt_refuse(e, "incomplete conformance of %s to %s", type, proto);
    return true;
}

/* ---- The form of a conformance ---- */

typedef enum { FORM_CONSTANT = 0, FORM_DEPENDENT, FORM_UNKNOWN } Form;

typedef struct {
    const ConfConformance **seen;
    size_t n, cap;
} Visited;

static bool visit(RtEmit *e, Visited *v, const ConfConformance *c) {
    for (size_t i = 0; i < v->n; i++)
        if (v->seen[i] == c) return false;
    if (v->n == v->cap) {
        size_t cap = v->cap ? 2 * v->cap : 16;
        const ConfConformance **seen = ARENA_ALLOC_N(e->arena, const ConfConformance *, cap);
        if (v->n) memcpy(seen, v->seen, v->n * sizeof(*seen));
        v->seen = seen;
        v->cap = cap;
    }
    v->seen[v->n++] = c;
    return true;
}

static bool is_resilient(const ConfConformance *c) {
    return (c->proto->decl->resilient || c->proto->evolves) && !same_module(c->context, c->proto->decl);
}

/* The form of a conformance that has no description here. Only the cases that follow from the declarations. */
static Form external_form(RtEmit *e, const RtType *type, const RtDecl *proto) {
    if (type->kind != RT_TY_NOMINAL) return FORM_DEPENDENT;
    bool own_type = same_module(type->decl, e->module);
    if (proto->resilient) return own_type ? FORM_DEPENDENT : FORM_UNKNOWN;
    if (!own_type || type->nargs || type->decl->kind == RT_DECL_CLASS || proto->nassoc) return FORM_UNKNOWN;
    Form form = FORM_CONSTANT;
    for (size_t i = 0; i < proto->ninherited; i++) {
        if (!needs_table(proto->inherited[i])) continue;
        Form f = external_form(e, type, proto->inherited[i]);
        if (f == FORM_DEPENDENT) return f;
        if (f == FORM_UNKNOWN) form = f;
    }
    return form;
}

static Form find_form(RtEmit *e, const ConfConformance *c, Visited *v) {
    /* A conformance that depends on itself is as constant as the rest of it. */
    if (!visit(e, v, c)) return FORM_CONSTANT;
    if (is_resilient(c)) return FORM_DEPENDENT;
    for (size_t i = 0; i < c->nconditions; i++)
        if (is_table_requirement(&c->conditions[i])) return FORM_DEPENDENT;
    for (size_t i = 0; i < c->proto->nassocs; i++)
        if (has_parameter(reduce(e, c->sig, c->assoc_types[i]))) return FORM_DEPENDENT;
    Form form = FORM_CONSTANT;
    for (size_t i = 0; i < c->proto->nreqs; i++) {
        const RtRequirement *r = &c->proto->reqs[i];
        if (!is_table_requirement(r)) continue;
        const ConfConformance *own = described(c, i);
        const ConfRef *ref = told(c, i);
        Form f;
        if (ref) {
            f = ref->table == CONF_TABLE_CONSTANT ? FORM_CONSTANT : FORM_DEPENDENT;
        } else if (own) {
            f = find_form(e, own, v);
        } else {
            const RtType *type = witness_type(e, c, r->subject);
            if (!type) return FORM_UNKNOWN;
            f = type->kind != RT_TY_NOMINAL ? FORM_DEPENDENT : external_form(e, type, r->proto);
        }
        if (f == FORM_DEPENDENT) return f;
        if (f == FORM_UNKNOWN) form = f;
    }
    return form;
}

static Form form_of(RtEmit *e, const ConfConformance *c) {
    Visited v = { 0 };
    return find_form(e, c, &v);
}

const char *conf_static_table(RtEmit *e, const ConfConformance *c) {
    return form_of(e, c) == FORM_CONSTANT && !e->error ? conf_symbol(e, c, "WP") : NULL;
}

/* ---- Code ---- */

static void put(RtEmit *e, uint32_t insn) { me_emit_u32(&e->mod->me, e->mod->secs.text, insn); }
static void call(RtEmit *e, const char *symbol) { me_emit_bl(&e->mod->me, e->mod->secs.text, symbol); }

static void load_address(RtEmit *e, int reg, const char *symbol, bool external) {
    MeBuilder *m = &e->mod->me;
    if (external) cg_emit_got_load_x(m, e->mod->secs.text, reg, symbol);
    else me_emit_adr_sym(m, e->mod->secs.text, reg, symbol);
}

/* sp += bytes or sp -= bytes; `bytes` is a multiple of 16. */
static void move_sp(RtEmit *e, size_t bytes, bool down) {
    while (bytes) {
        uint32_t part = bytes > 4080 ? 4080u : (uint32_t)bytes;
        put(e, down ? me_sub_imm(31, 31, part) : me_add_imm(31, 31, part));
        bytes -= part;
    }
}

enum { MAX_SLOT_OFFSET = 32760 };

/* Local values of a function are at [x28 + slot], so that sp can move while arguments are collected. */
static void enter(RtEmit *e, const char *symbol, size_t locals) {
    MeBuilder *m = &e->mod->me;
    int t = e->mod->secs.text;
    me_align(m, t, 2);
    me_def_here(m, symbol, t, false, false, false);
    put(e, 0xA9BE4FFCu);            /* stp x28, x19, [sp, #-32]! */
    put(e, 0xA9017BFDu);            /* stp x29, x30, [sp, #16] */
    put(e, me_add_imm(29, 31, 16));
    move_sp(e, locals, true);
    put(e, me_add_imm(28, 31, 0));
}

static void leave(RtEmit *e) {
    put(e, me_sub_imm(31, 29, 16));
    put(e, 0xA9417BFDu);            /* ldp x29, x30, [sp, #16] */
    put(e, 0xA8C24FFCu);            /* ldp x28, x19, [sp], #32 */
    put(e, 0xD65F03C0u);            /* ret */
}

static void load_slot(RtEmit *e, int reg, size_t slot) { put(e, me_ldr_x_imm(reg, 28, slot)); }
static void store_slot(RtEmit *e, int reg, size_t slot) { put(e, me_str_x_imm(reg, 28, slot)); }

/* The start of the locals of an accessor or an instantiation function; the arguments of c->sig follow. */
enum { SLOT_SELF = 0, SLOT_TABLE = 8, SLOT_MEMBER = 16, SLOT_ARGS = 24 };

/* What the current function got as arguments. Asking the runtime for these again could wait for the very thing that
 * is being made: a collection's table needs that of Slice<Self>, which needs the collection's. */
typedef struct {
    const ConfConformance *c;   /* metadata of c->type in SLOT_SELF, its table for c->proto in SLOT_TABLE */
    const RtType *self;         /* c->type with the parameters replaced that c->sig fixes */
    const RtType *member;       /* SLOT_MEMBER has its metadata, or NULL */
} Known;

/* Metadata for a request of a witness table: it may be incomplete. */
enum { ABSTRACT_METADATA = 0xFF };

static bool emit_type(RtEmit *e, const Known *known, const RtType *t, const RtEnv *env) {
    if (known && known->member && rt_type_equal(t, known->member)) load_slot(e, 0, SLOT_MEMBER);
    else if (known && rt_type_equal(t, known->self)) load_slot(e, 0, SLOT_SELF);
    else return rt_emit_metadata(e, t, env, ABSTRACT_METADATA);
    return true;
}

static bool emit_table(RtEmit *e, const Known *known, const ConfConformance *c, const RtType *type, const RtEnv *env);

static bool emit_table_for(RtEmit *e, const Known *known, const RtType *t, const RtDecl *proto,
                           const ConfConformance *own, const RtEnv *env) {
    if (known && known->c->proto->decl == proto && rt_type_equal(t, known->self)) {
        load_slot(e, 0, SLOT_TABLE);
        return true;
    }
    if (!own && known && rt_type_equal(t, known->self)) own = find_base(known->c, proto);
    if (own && t->kind == RT_TY_NOMINAL) return emit_table(e, known, own, t, env);
    return rt_emit_witness_table(e, t, proto, env);
}

static size_t count_table_requirements(const RtRequirement *reqs, size_t n) {
    size_t count = 0;
    for (size_t i = 0; i < n; i++) count += is_table_requirement(&reqs[i]);
    return count;
}

/* x0 = the runtime's table for a dependent conformance, with the tables of its conditions as arguments. A subclass has
 * a table of its own for a conformance that it inherits: the request names the subclass, and the conditions are about
 * the arguments of the superclass. */
static bool emit_table_request(RtEmit *e, const Known *known, const ConfConformance *c, const RtType *type,
                               const RtEnv *env) {
    bool external;
    const char *mc = conf_descriptor_symbol(e, c, &external);
    const RtType *base = mc ? conforming_type(e, c, type) : NULL;
    if (!base) return false;
    size_t n = count_table_requirements(c->conditions, c->nconditions), at = 0;
    size_t bytes = me_align_up(8 * n, 16);
    if (bytes > MAX_SLOT_OFFSET) return rt_refuse(e, "too many conditions: %s", mc);
    move_sp(e, bytes, true);
    for (size_t i = 0; i < c->nconditions; i++) {
        const RtRequirement *r = &c->conditions[i];
        if (!is_table_requirement(r)) continue;
        const RtType *subject = in_instance(e, c, r->subject, base);
        if (!subject || !emit_table_for(e, known, subject, r->proto, NULL, env)) return false;
        put(e, me_str_x_imm(0, 31, at));
        at += 8;
    }
    if (!emit_type(e, known, type, env)) return false;
    put(e, me_mov_x(1, 0));
    load_address(e, 0, mc, external);
    put(e, n ? me_add_imm(2, 31, 0) : me_movz_x(2, 0));
    call(e, "_swift_getWitnessTable");
    move_sp(e, bytes, false);
    return true;
}

/* The same, asked for once: the table of a type without parameters is kept in `cache`. */
static bool emit_cached_table(RtEmit *e, const char *cache, const ConfConformance *c, const RtType *type) {
    MeBuilder *m = &e->mod->me;
    int t = e->mod->secs.text, bss = e->mod->secs.bss;
    if (!cache) return false;
    if (!defined(e, cache)) {
        me_align(m, bss, 3);
        me_def_here(m, cache, bss, false, false, false);
        me_emit(m, bss, NULL, 8);
    }
    me_emit_adrp(m, t, 8, cache);
    me_emit_ldr_pageoff64(m, t, 0, 8, cache);
    size_t hit = me_emit_cbnz_x_ph(m, t, 0);
    if (!emit_table_request(e, NULL, c, type, NULL)) return false;
    me_emit_adr_sym(m, t, 8, cache);
    put(e, me_stlr_x(0, 8));
    me_patch_cb(m, t, hit, m->secs[t].len);
    return true;
}

static bool emit_table(RtEmit *e, const Known *known, const ConfConformance *c, const RtType *type, const RtEnv *env) {
    if (env) type = reduce(e, env->sig, type);
    if (!type || !conforming_type(e, c, type)) return false;
    bool external;
    const char *mc = conf_descriptor_symbol(e, c, &external);
    const char *table = mc ? conf_static_table(e, c) : NULL;
    if (e->error || !mc) return false;
    if (table) {
        load_address(e, 0, table, external);
        return true;
    }
    /* the runtime keeps what an accessor or an instantiation function returns */
    if (known || has_parameter(type)) return emit_table_request(e, known, c, type, env);
    if (!external && !has_parameter(c->type) && type->decl == c->type->decl)
        return emit_cached_table(e, conf_symbol(e, c, "WL"), c, type);      /* that of the function `Wl`, if there is one */
    const char *name = rt_mangled_type(e, type);
    return name && emit_cached_table(e, text(e, "l_%s.%s.WL", mc + 1, name), c, type);
}

bool conf_emit_table(RtEmit *e, const ConfConformance *c, const RtType *type, const RtEnv *env) {
    if (e->error || !check(e, c)) return false;
    if (!needs_table(c->proto->decl))
        return rt_refuse(e, "%s has no witness tables", c->proto->decl->name);
    return emit_table(e, NULL, c, type, env);
}

bool conf_emit_table_accessor(RtEmit *e, const ConfConformance *c, const RtType *type, const char *symbol) {
    if (e->error || !check(e, c)) return false;
    if (!type || has_parameter(type)) return rt_refuse(e, "%s returns the table of more than one type", symbol);
    if (defined(e, symbol)) return true;
    bool external;
    const char *mc = conf_descriptor_symbol(e, c, &external), *table = mc ? conf_static_table(e, c) : NULL;
    if (e->error) return false;
    const char *cache = table ? NULL : text(e, "%.*sL", (int)(strlen(symbol) - 1u), symbol);
    enter(e, symbol, 0);
    if (table) load_address(e, 0, table, external);
    else if (!emit_cached_table(e, cache, c, type)) return false;
    leave(e);
    return true;
}

/* ---- Generic arguments of a conformance ---- */

static size_t frame_size(const ConfConformance *c) {
    return me_align_up(SLOT_ARGS + 8 * (c->sig ? rt_key_arguments(c->sig) : 0), 16);
}

/* Fill the slots after SLOT_ARGS with the arguments of c->sig: from the metadata of Self, and for conditions from the
 * private words of the table. */
static bool load_arguments(RtEmit *e, const ConfConformance *c, RtEnv *env) {
    *env = (RtEnv){ .sig = c->sig, .kind = RT_ENV_NONE };
    if (!c->sig || !has_parameter(c->type)) return true;
    const RtGenericSig *sig = c->sig;
    size_t slot = SLOT_ARGS, end = SLOT_ARGS + 8 * rt_key_arguments(sig);
    if (end > MAX_SLOT_OFFSET) return rt_refuse(e, "too many generic arguments: %s", c->type->decl->name);
    const RtEnv self = { .sig = &c->type->decl->sig, .kind = RT_ENV_METADATA, .reg = 28, .offset = SLOT_SELF,
                         .decl = c->type->decl };
    for (unsigned d = 0; d < sig->ndepths; d++) {
        for (unsigned i = 0; i < sig->params_per_depth[d]; i++) {
            if (!is_key_parameter(sig, d, i)) continue;
            if (slot == end) return rt_refuse(e, "generic arguments of %s do not add up", c->type->decl->name);
            if (!rt_emit_metadata(e, rt_type_param(e, d, i), &self, ABSTRACT_METADATA)) return false;
            store_slot(e, 0, slot);
            slot += 8;
        }
    }
    for (size_t i = 0; i < sig->nreqs; i++) {
        const RtRequirement *r = &sig->reqs[i];
        if (!is_table_requirement(r)) continue;
        if (slot == end) return rt_refuse(e, "generic arguments of %s do not add up", c->type->decl->name);
        size_t condition = 0;
        bool found = false;
        for (size_t k = 0; k < c->nconditions && !found; k++) {
            const RtRequirement *q = &c->conditions[k];
            if (!is_table_requirement(q)) continue;
            found = q->proto == r->proto && rt_type_equal(q->subject, r->subject);
            condition++;
        }
        if (found) {
            size_t back = 8 * condition;    /* condition 1 is the word before the table */
            load_slot(e, 9, SLOT_TABLE);
            for (; back > 4080; back -= 4080) put(e, me_sub_imm(9, 9, 4080));
            put(e, me_sub_imm(9, 9, (uint32_t)back));
            put(e, me_ldr_x_imm(0, 9, 0));
        } else if (!rt_emit_witness_table(e, r->subject, r->proto, &self)) {
            return false;
        }
        store_slot(e, 0, slot);
        slot += 8;
    }
    if (slot != end) return rt_refuse(e, "generic arguments of %s do not add up", c->type->decl->name);
    env->kind = RT_ENV_FRAME;
    env->reg = 28;
    env->offset = SLOT_ARGS;
    return true;
}

/* ---- Accessors of inherited and associated conformances ---- */

/* A reference to a function that returns a table, in the form that the runtime calls when it first needs the entry.
 * The function gets the metadata of the type in question, that of Self and the table of Self, and nothing else. All
 * metadata may be incomplete. */
static const char *associated_conformance(RtEmit *e, const ConfConformance *c, const ConfEntry *entry) {
    const RtRequirement *r = &c->proto->reqs[entry->index];
    const char *accessor = conf_assoc_symbol(e, c, entry);
    if (!accessor) return NULL;
    const RtType *type = c->code ? NULL : witness_type(e, c, r->subject);
    if (!c->code && !type) return NULL;
    const char *reference = conf_assoc_reference(e, c, entry);
    if (!reference || defined(e, reference)) return reference;

    MeBuilder *m = &e->mod->me;
    if (!defined(e, accessor) && c->code) {
        if (!c->code->accessor(c->code->with, accessor, entry->index)) return NULL;
    } else if (!defined(e, accessor)) {
        const Known known = { .c = c, .self = reduce(e, c->sig, c->type), .member = type };
        RtEnv env;
        enter(e, accessor, frame_size(c));
        store_slot(e, 1, SLOT_SELF);
        store_slot(e, 2, SLOT_TABLE);
        store_slot(e, 0, SLOT_MEMBER);
        const ConfRef *ref = told(c, entry->index);
        if (ref && ref->table == CONF_TABLE_CONSTANT && ref->symbol) {
            load_address(e, 0, ref->symbol, true);
            if (ref->weak_import) {
                const int at = me_find_sym(m, ref->symbol);
                if (at >= 0) m->syms[at].is_weak_ref = true;
            }
        }
        else if (!load_arguments(e, c, &env) ||
                 !emit_table_for(e, &known, type, r->proto, described(c, entry->index), &env)) return NULL;
        leave(e);
    }
    int s = e->mod->secs.typeref;
    me_align(m, s, 1);
    me_def_here(m, reference, s, false, false, false);
    me_emit_u8(m, s, 0xFF);         /* not a type name */
    me_emit_u8(m, s, 0x07);         /* relative reference to an accessor function */
    me_emit_rel32(m, s, accessor, reference, -2);
    me_emit_u8(m, s, 0);
    return reference;
}

/* ---- Tables ---- */

/* An entry that the object supplies. */
typedef struct {
    const char *requirement;    /* symbol of the requirement's descriptor, for resilient tables */
    int32_t indirect;           /* the descriptor is reached through a pointer */
    const char *symbol;         /* NULL: the instantiation function stores it */
    bool reference;             /* a mangled name or an accessor reference; marked by the low bit */
    bool weak_import;           /* target symbol may be absent on older deployment targets */
} Witness;

typedef struct {
    const char *symbol;         /* the constant table or the pattern, NULL for a resilient conformance */
    bool dependent;             /* the runtime makes the table */
    const char *instantiate;    /* function that completes a new table, or NULL */
    size_t nwords, nprivate;
    Witness *resilient;
    size_t nresilient;
} Table;

static bool find_witness(RtEmit *e, const ConfConformance *c, const ConfEntry *entry, bool resilient, Witness *out) {
    const ConfProtocol *p = c->proto;
    *out = (Witness){ .requirement = entry->descriptor };
    switch (entry->kind) {
    case CONF_E_BASE:
        if (resilient) {
            out->reference = true;
            out->symbol = associated_conformance(e, c, entry);
            return out->symbol != NULL;
        } else {
            const RtDecl *base = p->reqs[entry->index].proto;
            const ConfConformance *own = described(c, entry->index);
            const ConfProtocol proto = { .decl = base };
            const ConfConformance elsewhere = { .type = c->type, .proto = &proto,
                                                .context = module_of(c->type->decl) };
            const ConfRef *ref = told(c, entry->index);
            if (own) out->symbol = conf_static_table(e, own);
            else if (ref && ref->table == CONF_TABLE_CONSTANT) {
                out->symbol = ref->symbol;
                out->weak_import = ref->weak_import;
                return out->symbol || rt_refuse(e, "constant table of %s without a symbol", base->name);
            } else if (ref) return !e->error;
            else if (external_form(e, c->type, base) == FORM_CONSTANT) out->symbol = conf_symbol(e, &elsewhere, "WP");
            return !e->error;
        }
    case CONF_E_ASSOC_TYPE: {
        const RtType *type = reduce(e, c->sig, c->assoc_types[entry->index]);
        out->reference = true;
        out->symbol = type ? rt_typeref(e, type, c->sig) : NULL;
        return out->symbol || rt_refuse(e, "no type for %s in the conformance of %s to %s",
                                        p->assocs[entry->index].name, c->type->decl->name, p->decl->name);
    }
    case CONF_E_ASSOC_CONFORMANCE:
        out->reference = true;
        out->symbol = associated_conformance(e, c, entry);
        return out->symbol != NULL;
    case CONF_E_MEMBER:
        out->symbol = c->symbols[entry->index];
        return true;                /* build_table has left out the entries without one */
    }
    return rt_refuse(e, "unknown entry in the witness table of %s", p->decl->name);
}

/* `WI`: stores the tables of inherited protocols that have no constant address. Gets the new table and the metadata of
 * the conforming type. The runtime has already copied the pattern and the conditions. */
static bool emit_instantiation(RtEmit *e, const ConfConformance *c, const ConfEntry *entries, const Witness *w,
                               size_t n, const char **symbol) {
    *symbol = conf_symbol(e, c, "WI");
    if (!*symbol) return false;
    if (c->code) {
        size_t *requirements = ARENA_ALLOC_N(e->arena, size_t, n), *words = ARENA_ALLOC_N(e->arena, size_t, n), count = 0;
        for (size_t i = 0; i < n; i++) {
            if (w[i].symbol) continue;
            requirements[count] = entries[i].index;
            words[count++] = i + 1;
        }
        return c->code->instantiation(c->code->with, *symbol, requirements, words, count);
    }
    const Known known = { .c = c, .self = reduce(e, c->sig, c->type) };
    RtEnv env;
    enter(e, *symbol, frame_size(c));
    store_slot(e, 0, SLOT_TABLE);
    store_slot(e, 1, SLOT_SELF);
    if (!load_arguments(e, c, &env)) return false;
    for (size_t i = 0; i < n; i++) {
        if (w[i].symbol) continue;
        size_t offset = 8 * (i + 1);
        if (offset > MAX_SLOT_OFFSET) return rt_refuse(e, "witness table of %s is too large", c->proto->decl->name);
        if (!emit_table_for(e, &known, known.self, c->proto->reqs[entries[i].index].proto,
                            described(c, entries[i].index), &env)) return false;
        load_slot(e, 9, SLOT_TABLE);
        put(e, me_str_x_imm(0, 9, offset));
    }
    leave(e);
    return true;
}

static bool build_table(RtEmit *e, const ConfConformance *c, Table *out) {
    MeBuilder *m = &e->mod->me;
    const char *mc = conf_descriptor_symbol(e, c, NULL);
    size_t n;
    const ConfEntry *entries = mc ? conf_entries(e, c->proto, &n) : NULL;
    if (!entries) return e->error ? false : rt_refuse(e, "no table layout for %s", c->proto->decl->name);
    Form form = form_of(e, c);
    if (e->error) return false;
    RtAccess access = access_of(c);
    /* Other objects would read a table that is constant for them before the runtime has completed it, or the other way
     * around. */
    if (form == FORM_UNKNOWN && access > RT_ACCESS_FILEPRIVATE)
        return rt_refuse(e, "cannot tell whether the table of %s for %s is constant: a conformance it needs has no "
                         "description", c->type->decl->name, c->proto->decl->name);
    bool resilient = is_resilient(c);
    *out = (Table){ .dependent = form != FORM_CONSTANT };
    out->nprivate = count_table_requirements(c->conditions, c->nconditions);

    Witness *w = ARENA_ALLOC_N(e->arena, Witness, n ? n : 1u);
    bool references = false, incomplete = false;
    size_t count = 0;
    for (size_t i = 0; i < n; i++) {
        bool is_default = entries[i].kind == CONF_E_MEMBER && !c->symbols[entries[i].index];
        if (is_default && !resilient)
            return rt_refuse(e, "the table of %s for %s lacks a member", c->type->decl->name, c->proto->decl->name);
        if (is_default) continue;
        if (!find_witness(e, c, &entries[i], resilient, &w[count])) return false;
        references |= w[count].reference;
        incomplete |= !w[count].symbol;
        count++;
    }
    if (resilient) {
        out->resilient = w;
        out->nresilient = count;
        return me_ok(m) || rt_refuse(e, "%s", me_error(m));
    }
    if (incomplete && !emit_instantiation(e, c, entries, w, n, &out->instantiate)) return false;
    out->nwords = n + 1;
    /* The runtime copies a pattern for every type; only the descriptor refers to it. */
    const bool pattern = out->dependent && has_parameter(c->type);
    out->symbol = conf_symbol(e, c, pattern ? "Wp" : "WP");
    if (!out->symbol) return false;
    if (out->dependent && (out->nwords > UINT16_MAX || out->nprivate > UINT16_MAX >> 1))
        return rt_refuse(e, "witness table of %s is too large", c->proto->decl->name);

    /* The runtime writes to a table with references. */
    int s = references ? e->mod->secs.data : e->mod->secs.data_const;
    me_align(m, s, 3);
    define(e, c, out->symbol, s, pattern ? RT_ACCESS_PRIVATE : access);
    me_emit_ptr(m, s, mc);
    for (size_t i = 0; i < n; i++) {
        if (!w[i].symbol) {
            me_emit_u64(m, s, 0);
            continue;
        }
        size_t at = me_emit_ptr(m, s, w[i].symbol);
        if (w[i].weak_import && me_ok(m)) {
            const int sym = me_find_sym(m, w[i].symbol);
            if (sym >= 0) m->syms[sym].is_weak_ref = true;
        }
        if (w[i].reference && me_ok(m)) m->secs[s].data[at] = 1;
    }
    return me_ok(m) || rt_refuse(e, "%s", me_error(m));
}

/* ---- References ---- */

const char *conf_descriptor_symbol(RtEmit *e, const ConfConformance *c, bool *external) {
    const char *symbol = conf_symbol(e, c, "Mc");
    if (!symbol) return NULL;
    if (external) {
        const RtDecl *owner = c->context;
        if (owner && owner->kind == RT_DECL_MODULE) {
            /* declared with the type, or for a type of another module anywhere in this one */
            bool here = c->type->decl->origin == RT_ORIGIN_FILE ||
                        (c->type->decl->origin != RT_ORIGIN_MODULE && same_module(owner, e->module));
            *external = !here;
        } else {
            *external = owner && owner->origin != RT_ORIGIN_FILE;
        }
        if (defined(e, symbol)) *external = false;
    }
    return symbol;
}

/* A relative reference that may go through a pointer; `bit` receives 1 if it does. */
static const char *maybe_indirect(RtEmit *e, const char *symbol, bool here, int32_t *bit) {
    *bit = here ? 0 : 1;
    return here ? symbol : pointer_to(e, symbol);
}

/* What the descriptor refers to for the conforming type. */
static const char *type_reference(RtEmit *e, const RtDecl *d, uint32_t *flags) {
    if (d->origin == RT_ORIGIN_OBJC) {
        if (d->kind != RT_DECL_CLASS) {
            rt_refuse(e, "conformance of the imported declaration %s, which is not a class", d->name);
            return NULL;
        }
        MeBuilder *m = &e->mod->me;
        int s = e->mod->secs.cstring;
        const char *name = d->objc_name ? d->objc_name : d->name;
        const char *symbol = text(e, "l_.str.%zu.%s", strlen(name), name);
        if (symbol && !defined(e, symbol)) {
            me_def_here(m, symbol, s, false, false, false);
            me_emit_cstr(m, s, name);
        }
        *flags |= MC_TYPE_OBJC_NAME;
        return symbol;
    }
    /* the descriptor of an imported type is part of every object that uses it */
    if (d->origin == RT_ORIGIN_C && !rt_need_foreign(e, d)) return NULL;
    const char *symbol = rt_symbol(e, d, RT_SYM_DESCRIPTOR);
    if (!symbol) return NULL;
    if (d->origin == RT_ORIGIN_FILE || d->origin == RT_ORIGIN_C) {
        *flags |= MC_TYPE_DIRECT;
        return symbol;
    }
    *flags |= MC_TYPE_INDIRECT;
    return pointer_to(e, symbol);
}

static bool is_retroactive(const ConfConformance *c) {
    return c->imported || (!same_module(c->context, c->proto->decl) && !same_module(c->context, c->type->decl));
}

/* ---- Isolation ---- */

typedef struct {
    const char *type;           /* mangled name of the global actor */
    const char *conformance;    /* its conformance to GlobalActor */
    int32_t indirect;
} ActorRef;

static bool find_global_actor(RtEmit *e, const ConfConformance *c, ActorRef *out) {
    const RtType *actor = c->global_actor;
    if (actor->kind != RT_TY_NOMINAL) return rt_refuse(e, "global actor of a conformance is not a type");
    /* the concurrency library uses the names of the standard library */
    static const RtDecl library = { .kind = RT_DECL_MODULE, .origin = RT_ORIGIN_EXTERNAL, .access = RT_ACCESS_PUBLIC,
                                    .name = "Swift" };
    static const RtDecl proto = { .kind = RT_DECL_PROTOCOL, .origin = RT_ORIGIN_EXTERNAL, .access = RT_ACCESS_PUBLIC,
                                  .name = "GlobalActor", .parent = &library, .resilient = true };
    const ConfProtocol p = { .decl = &proto };
    const RtDecl *module = module_of(actor->decl);
    const ConfConformance conformance = { .type = actor, .proto = &p, .context = module };
    const char *symbol = conf_symbol(e, &conformance, "Mc");
    out->type = symbol ? rt_typeref(e, reduce(e, c->sig, actor), c->sig) : NULL;
    if (!out->type) return false;
    out->conformance = maybe_indirect(e, symbol, defined(e, symbol), &out->indirect);
    return out->conformance != NULL;
}

/* ---- The descriptor ---- */

/* Everything the descriptor refers to exists before its first word is written, because writing one thing may add
 * others to the same section. */
bool conf_emit_conformance(RtEmit *e, const ConfConformance *c) {
    if (e->error) return false;
    if (!check(e, c)) return false;
    if (!needs_table(c->proto->decl)) return true;
    if (c->proto->nmembers && !c->symbols)
        return rt_refuse(e, "no witnesses for %s in %s", c->type->decl->name, c->proto->decl->name);
    MeBuilder *m = &e->mod->me;
    CgSections *secs = &e->mod->secs;
    const char *mc = conf_descriptor_symbol(e, c, NULL);
    const char *record = mc ? text(e, "l_%.*sHc", (int)(strlen(mc) - 3), mc + 1) : NULL;
    if (!record) return false;
    if (defined(e, record)) return true;

    me_align(m, secs->proto, 2);
    me_def_here(m, record, secs->proto, false, false, false);
    me_emit_rel32(m, secs->proto, mc, record, 0);

    Table table;
    if (!build_table(e, c, &table)) return false;

    uint32_t flags = 0;
    int32_t proto_bit;
    const RtDecl *proto = c->proto->decl;
    const char *proto_symbol = rt_symbol(e, proto, RT_SYM_DESCRIPTOR);
    if (!proto_symbol) return false;
    proto_symbol = maybe_indirect(e, proto_symbol, proto->origin == RT_ORIGIN_FILE, &proto_bit);
    const char *type = type_reference(e, c->type->decl, &flags);
    if (!proto_symbol || !type) return false;

    const char *context = NULL;
    if (is_retroactive(c)) {
        const RtDecl *module = module_of(c->context);
        context = module ? rt_emit_context(e, module) : NULL;
        if (!context) return rt_refuse(e, "retroactive conformance without a module");
        flags |= MC_RETROACTIVE | (c->imported ? MC_IMPORTED : 0u);
    }
    ActorRef actor = { 0 };
    if (c->global_actor) {
        if (!find_global_actor(e, c, &actor)) return false;
        flags |= MC_GLOBAL_ACTOR;
    }
    const char *cache = NULL;
    if (table.dependent) {
        cache = text(e, "%sMK", mc);
        if (!cache) return false;
        me_align(m, secs->bss, 4);
        me_def_here(m, cache, secs->bss, false, false, false);
        me_emit(m, secs->bss, NULL, INSTANTIATION_CACHE_WORDS * 8u);
        flags |= MC_GENERIC_TABLE;
    }
    if (table.nresilient) flags |= MC_RESILIENT_WITNESSES;
    for (size_t i = 0; i < table.nresilient; i++) {
        Witness *w = &table.resilient[i];
        w->requirement = maybe_indirect(e, w->requirement, defined(e, w->requirement), &w->indirect);
        if (!w->requirement) return false;
    }
    if (!me_ok(m)) return rt_refuse(e, "%s", me_error(m));

    int s = secs->text_const;
    me_align(m, s, 2);
    size_t base = m->secs[s].len;
    define(e, c, mc, s, access_of(c));
#define HERE ((int32_t)(m->secs[s].len - base))
    me_emit_rel32(m, s, proto_symbol, mc, proto_bit - HERE);
    me_emit_rel32(m, s, type, mc, -HERE);
    if (table.symbol) me_emit_rel32(m, s, table.symbol, mc, -HERE);
    else me_emit_u32(m, s, 0);
    size_t flags_at = me_emit_u32(m, s, 0);
    if (context) me_emit_rel32(m, s, context, mc, -HERE);
    if (c->nconditions) {
        size_t before = m->secs[s].len;
        if (!rt_emit_requirements(e, s, mc, base, c->conditions, c->nconditions, c->sig)) return false;
        size_t bytes = m->secs[s].len - before, n = bytes / 12;
        if (bytes % 12 || n > c->nconditions) return rt_refuse(e, "unexpected size of the conditions of %s", mc);
        if (n > MC_CONDITIONS_MAX) return rt_refuse(e, "too many conditions for a conformance descriptor: %s", mc);
        flags |= (uint32_t)n << MC_CONDITIONS_SHIFT;
    }
    if (table.nresilient) {
        me_emit_u32(m, s, (uint32_t)table.nresilient);
        for (size_t i = 0; i < table.nresilient; i++) {
            const Witness *w = &table.resilient[i];
            me_emit_rel32(m, s, w->requirement, mc, w->indirect - HERE);
            me_emit_rel32(m, s, w->symbol, mc, (w->reference ? 1 : 0) - HERE);
        }
    }
    if (table.dependent) {
        me_emit_u16(m, s, (uint16_t)table.nwords);
        me_emit_u16(m, s, (uint16_t)(table.nprivate << 1 | 1u));
        if (table.instantiate) me_emit_rel32(m, s, table.instantiate, mc, -HERE);
        else me_emit_u32(m, s, 0);
        me_emit_rel32(m, s, cache, mc, -HERE);
    }
    if (c->global_actor) {
        me_emit_rel32(m, s, actor.type, mc, -HERE);
        me_emit_rel32(m, s, actor.conformance, mc, actor.indirect - HERE);
    }
#undef HERE
    if (!me_ok(m)) return rt_refuse(e, "%s", me_error(m));
    memcpy(m->secs[s].data + flags_at, &flags, sizeof(flags));
    return true;
}
