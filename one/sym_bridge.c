/*
 * sym_bridge.c: Ty, Dcl and GenSig as the records of rt_type.h (sym_rt.h). The only place where the two models meet.
 *
 * Every record is a node. A node that cannot be filled is dead, and so is all that uses it: a caller gets a record only
 * if everything that can be reached from it is known. Declarations refer to each other in circles, so they are filled one
 * after the other from a list, not by recursion.
 *
 * A declaration has two nodes. NAME is what a mention of it needs: names, contexts, signature, superclass. WHOLE is the
 * rest: fields, cases, methods, requirements. A mention of a class needs its name only, since its value is a reference.
 */
#include "rq.h"
#include "sdk_image.h"
#include "sym_priv.h"
#include "sym_rt.h"

#include <stdlib.h>
#include <string.h>

typedef struct RtNode RtNode;
typedef ONE_VEC(RtNode *) NodeVec;

/* What a C struct is made of, in order: a field, a struct or union without a name, or the bytes of a bit field. Swift
 * has storage for the first only. */
typedef enum PartKind { PART_FIELD, PART_UNNAMED, PART_BITS, PART_GAP } PartKind;
typedef struct Part { PartKind kind; uint32_t at, size; const RtType *type; const Dcl *field; } Part;

struct RtNode {
    SymKey key;
    void *record;
    const Dcl *dcl;                /* a declaration to be filled, else NULL */
    NodeVec users;                 /* who dies with it */
    Part *parts;                   /* of a C struct */
    uint32_t part_count;
    bool opaque_tail;              /* C struct has trailing unimported array/bitfield parts */
    bool whole, dead, done;
};

/* A record of a declaration that came from a Dcl. */
typedef struct DeclRecord {
    RtDecl is;                     /* first */
    RtNode *whole;                 /* the last one; NULL: only its name was asked for */
} DeclRecord;

/* In the module, with one set of declarations for each file: what one file defines, another one only refers to. */
typedef struct RtBridge {
    SymMap nodes;
    const char *why;               /* of the last question that had no answer: the first thing that was missing */
    RtEmit layouts;                /* for the sizes of C types */
    struct Bridge *asking;         /* the question that finds the size of the C type `settling`, else NULL */
    RtNode *settling;
    const GenSig *members_in;      /* says what the parameters in a type can do whose member is asked for, or NULL */
} RtBridge;

enum { TAG_TYPE = 1, TAG_SIG, TAG_SIG_OPEN, TAG_NAME, TAG_WHOLE, TAG_MODULE, TAG_NOWHERE, TAG_ORIGIN, TAG_PLACE };

/* One question from outside. */
typedef struct Bridge {
    OneCx *cx;
    Arena *arena;                  /* of the module */
    RtBridge *table;
    NodeVec made;                  /* by this question, in order: also the list of declarations to be filled */
    uint32_t filled;               /* so many of them are */
    const Ty *const *open;         /* opened and pack element types that are parameters at `open_depth` */
    uint32_t open_count, open_depth;
    const RtType *self;            /* stands for $0_0 in the requirement being copied, or NULL */
    const Ty *element;             /* packs of its shape stand for their elements in the requirement being copied */
} Bridge;

/* The source of a record for code that declares types, see sym_put_place. */
typedef struct Place { const TtBody *closure; const Dcl *decl; } Place;

/* ---- Nodes ---- */

static RtBridge *bridge_table(OneCx *cx) {
    SymTable *t = sym_table(cx);
    if (!t->bridge) {
        t->bridge = ONE_NEW(cx->module->arena, RtBridge);
        t->bridge->layouts = (RtEmit){.arena = cx->module->arena, .minos = cx->options->min_os};
    }
    return t->bridge;
}

static Bridge begin(OneCx *cx, const GenSig *sig, const Ty *const *open, uint32_t open_count) {
    bridge_table(cx)->why = NULL;
    return (Bridge){.cx = cx, .arena = cx->module->arena, .table = bridge_table(cx), .open = open,
                    .open_count = open_count, .open_depth = sig ? sig->depth_count : 0u};
}

static RtNode *node_of(Bridge *b, const void *of, uint32_t file, uint32_t tag, bool *fresh) {
    SymKey key = sym_key(of, NULL, file, tag);
    RtNode *n = (RtNode *)(uintptr_t)sym_map_get(&b->table->nodes, key);
    *fresh = !n;
    if (n) return n;
    n = ONE_NEW(b->arena, RtNode);
    n->key = key;
    sym_map_put(b->arena, &b->table->nodes, key, n);
    *ONE_PUSH(b->cx->arena, &b->made) = n;
    return n;
}

/* The first reason stands; what follows from it says less. */
#define because(b, ...) \
    ((void)((b)->table->why || ((b)->table->why = one_printf((b)->arena, __VA_ARGS__), 0)))

/* What the declarations say about `d`. */
static void because_of(Bridge *b, const Dcl *d) {
    const char *why = dcl_why(b->cx, d);
    because(b, "something about '%s' is not known%s%s", dcl_full_name(b->cx, d), *why ? ": " : "", why);
}

static void kill(Bridge *b, RtNode *first) {
    NodeVec left = {0};
    if (first->dcl) because_of(b, first->dcl);
    if (first->dead) return;
    first->dead = true;
    *ONE_PUSH(b->cx->arena, &left) = first;
    while (left.count) {
        RtNode *n = left.items[--left.count];
        for (uint32_t i = 0; i < n->users.count; i++) {
            RtNode *user = n->users.items[i];
            if (user->dead) continue;
            user->dead = true;
            *ONE_PUSH(b->cx->arena, &left) = user;
        }
    }
}

static void use(Bridge *b, RtNode *user, RtNode *n) {
    if (n->dead) kill(b, user);
    else if (!n->done && n != user) *ONE_PUSH(b->cx->arena, &n->users) = user;
}

static const char *text(Bridge *b, StrView s) { return s.len ? arena_copy_bytes(b->arena, s.ptr, s.len) : NULL; }
static const char *label_of(Bridge *b, StrView s) { return s.len ? sym_source_name(b->cx, s) : NULL; }

static const char *with_underscore(Bridge *b, const char *symbol) {
    return symbol ? one_printf(b->arena, "_%s", symbol) : NULL;
}

/* From a record back to the Ty or Dcl it was made of. */
static void remember_source(Bridge *b, const void *record, const void *of) {
    sym_map_put(b->arena, &b->table->nodes, sym_key(record, NULL, 0, TAG_ORIGIN), (void *)(uintptr_t)of);
}

static const void *source_of(OneCx *cx, const void *record) {
    return sym_map_get(&bridge_table(cx)->nodes, sym_key(record, NULL, 0, TAG_ORIGIN));
}

/* ---- Declarations by name ---- */

/* Every word of them is known here, so a mention needs no node. */
static const RtDecl *module_named(Bridge *b, const char *name) {
    SymKey key = {name, NULL, (uint32_t)strlen(name), TAG_MODULE, true};
    const RtDecl *known = sym_map_get(&b->table->nodes, key);
    if (known) return known;
    RtDecl *d = ONE_NEW(b->arena, RtDecl);
    d->kind = RT_DECL_MODULE;
    d->name = name;
    sym_map_put(b->arena, &b->table->nodes, key, d);
    return d;
}

/* A context that the mangler refuses. A type whose name the records cannot express stands in it: its size and values
 * are known, and whoever asks for its name gets a refusal instead of a wrong name. */
static const RtDecl *nowhere(Bridge *b) {
    SymKey key = sym_key(NULL, NULL, 0, TAG_NOWHERE);
    const RtDecl *known = sym_map_get(&b->table->nodes, key);
    if (known) return known;
    RtDecl *d = ONE_NEW(b->arena, RtDecl);
    d->kind = RT_DECL_FUNC;
    d->name = "";
    d->origin = RT_ORIGIN_EXTERNAL;
    d->parent = module_named(b, "__C");
    sym_map_put(b->arena, &b->table->nodes, key, d);
    return d;
}

static bool is_class(const Dcl *d) { return d->kind == DCL_CLASS || d->kind == DCL_ACTOR; }

static RtDecl *decl_of(Bridge *b, RtNode *user, const Dcl *d, bool whole) {
    bool fresh;
    if (!d) {
        kill(b, user);
        return NULL;
    }
    RtNode *name = node_of(b, d, b->cx->file, TAG_NAME, &fresh);
    if (fresh) {
        name->dcl = d;
        name->record = ONE_NEW(b->arena, DeclRecord);
        remember_source(b, name->record, d);
    }
    use(b, user, name);
    if (whole) {
        RtNode *all = node_of(b, d, b->cx->file, TAG_WHOLE, &fresh);
        if (fresh) {
            all->dcl = d;
            all->whole = true;
            all->record = name->record;
            ((DeclRecord *)name->record)->whole = all;
            use(b, all, name);
        }
        use(b, user, all);
    }
    return name->record;
}

/* ---- Types ---- */

static const RtType *type_of(Bridge *b, RtNode *user, const Ty *t);
static void say_class(Bridge *b, RtNode *user, const Ty *t, RtType *r);

static RtType *new_type(Bridge *b, RtTypeKind kind) {
    RtType *r = ONE_NEW(b->arena, RtType);
    r->kind = kind;
    return r;
}

static const RtType *param_type(Bridge *b, uint32_t depth, uint32_t index) {
    RtType *r = new_type(b, RT_TY_PARAM);
    r->depth = depth;
    r->index = index;
    return r;
}

static const RtType *const *types_of(Bridge *b, RtNode *user, const Ty *const *types, uint32_t count) {
    const RtType **out = ONE_NEW_N(b->arena, const RtType *, count + 1u);
    for (uint32_t i = 0; i < count; i++) out[i] = type_of(b, user, types[i]);
    return out;
}

/* "Bi64_": the letters of a name, without its "$s". */
static const char *builtin_letters(Bridge *b, const Ty *t) {
    SymM *m = sym_begin(b->cx);
    sym_put_type(m, t, NULL);
    const char *name = sym_end(m);
    return name ? name + 2 : NULL;
}

static bool is_any_error(OneCx *cx, const Ty *t) {
    return ty_is(t, TY_EXIST) && t->as.exist.proto_count == 1 && !t->as.exist.superclass && !t->as.exist.req_count &&
           dcl_is_known(cx, t->as.exist.protos[0], DCL_K_ERROR);
}

static void fill_func(Bridge *b, RtNode *user, const TyFunc *f, RtType *out) {
    static const RtFuncConvention kReps[] = {
        [TY_REP_THICK] = RT_FN_THICK, [TY_REP_THIN] = RT_FN_THIN, [TY_REP_C] = RT_FN_C, [TY_REP_BLOCK] = RT_FN_BLOCK};
    static const RtIsolation kIsolations[] = {
        [TY_ISO_NONE] = RT_ISO_NONE, [TY_ISO_CALLER] = RT_ISO_NONISOLATED_NONSENDING,
        [TY_ISO_GLOBAL_ACTOR] = RT_ISO_GLOBAL_ACTOR, [TY_ISO_ERASED] = RT_ISO_ANY, [TY_ISO_PARAM] = RT_ISO_NONE};
    /* `borrowing` leaves no trace in names; only `__shared` does */
    static const RtOwnership kOwnerships[] = {
        [TY_OWN_DEFAULT] = RT_OWN_DEFAULT, [TY_OWN_BORROWING] = RT_OWN_DEFAULT, [TY_OWN_CONSUMING] = RT_OWN_OWNED,
        [TY_OWN_INOUT] = RT_OWN_INOUT, [TY_OWN_SHARED] = RT_OWN_SHARED};
    RtElem *params = ONE_NEW_N(b->arena, RtElem, f->param_count + 1u);
    for (uint32_t i = 0; i < f->param_count; i++) {
        const TyParam *p = &f->params[i];
        /* `sending` gives the value away unless the type says something else, which rt_mangle.c has to be told */
        const RtOwnership own = p->sending && p->own == TY_OWN_BORROWING ? RT_OWN_SHARED : kOwnerships[p->own];
        params[i] = (RtElem){.type = type_of(b, user, p->type), .ownership = own,
                             .variadic = p->variadic, .autoclosure = p->autoclosure, .isolated = p->isolated,
                             .sending = p->sending};
    }
    out->elems = params;
    out->nelems = f->param_count;
    out->result = type_of(b, user, f->result);
    out->throws = f->thrown != NULL;
    if (f->thrown && !is_any_error(b->cx, f->thrown)) out->error = type_of(b, user, f->thrown);
    out->isolation = kIsolations[f->iso];
    if (f->iso == TY_ISO_GLOBAL_ACTOR) out->global_actor = type_of(b, user, f->global_actor);
    out->convention = kReps[f->rep];
    out->escaping = f->escaping;
    out->async = f->async;
    out->sendable = f->sendable;
    out->sending_result = f->sending_result;
}

/* A requirement of a signature, or of an existential type. There the subject is written with $0_0 for the type inside,
 * while the other side means the parameters around it. */
static RtRequirement req_of(Bridge *b, RtNode *user, const GenReq *r, const RtType *self) {
    static const RtReqKind kKinds[] = {
        [GEN_CONFORMS] = RT_REQ_CONFORMS, [GEN_SAME_TYPE] = RT_REQ_SAME_TYPE, [GEN_SUPERCLASS] = RT_REQ_SUPERCLASS,
        [GEN_ANY_OBJECT] = RT_REQ_ANY_OBJECT, [GEN_SAME_SHAPE] = RT_REQ_SAME_SHAPE, [GEN_INVERSE] = RT_REQ_INVERSE};
    RtRequirement out = {.kind = kKinds[r->kind]};
    const RtType *before = b->self;
    b->self = self;
    out.subject = type_of(b, user, r->subject);
    b->self = before;
    if (r->proto) out.proto = decl_of(b, user, r->proto, true);
    if (r->type) out.type = type_of(b, user, r->type);
    return out;
}

static bool is_class_bound(const Ty *exist) {
    for (uint32_t i = 0; i < exist->as.exist.proto_count; i++)
        if (exist->as.exist.protos[i]->flags & DCL_F_CLASS_BOUND) return true;
    return false;
}

/* Module name used by Swift's TypeDecl::compare for canonical protocol ordering:
 * @_originallyDefinedIn if present, otherwise the real source module name (e.g. "_Concurrency", "Foundation"). */
static const char *order_module_of(Bridge *b, const Dcl *d) {
    const Dcl *mod = dcl_module_of(d);
    if (!mod) return NULL;
    const char *abi = dcl_module_abi_name(b->cx, mod);
    const char *sym = sym_module_name(b->cx, d);
    if (sym && (!abi || strcmp(sym, abi) != 0)) return sym;
    return text(b, mod->name);
}

static const Dcl *decl_outside_dcl(OneCx *cx, const Dcl *d) {
    const Dcl *p = d ? d->parent : NULL;
    return p && p->kind == DCL_EXTENSION ? dcl_nominal(cx, p) : p;
}

static uint32_t decl_depth_dcl(OneCx *cx, const Dcl *d) {
    uint32_t n = 0;
    for (const Dcl *p = decl_outside_dcl(cx, d); p && p->kind != DCL_MODULE; p = decl_outside_dcl(cx, p)) n++;
    return n;
}

static int text_order(StrView a, StrView b) {
    int c = memcmp(a.ptr, b.ptr, a.len < b.len ? a.len : b.len);
    return c ? c : (a.len > b.len) - (a.len < b.len);
}

static int compare_dcl_order(Bridge *b, const Dcl *x, const Dcl *y) {
    if (x == y) return 0;
    const uint32_t dx = decl_depth_dcl(b->cx, x), dy = decl_depth_dcl(b->cx, y);
    if (dx != dy) return dx < dy ? -1 : 1;
    if (!dx) {
        const char *mx = order_module_of(b, x), *my = order_module_of(b, y);
        if (mx && my) {
            int c = strcmp(mx, my);
            if (c) return c;
        }
    } else {
        const Dcl *px = decl_outside_dcl(b->cx, x), *py = decl_outside_dcl(b->cx, y);
        if (px && py && px != py) {
            int c = compare_dcl_order(b, px, py);
            if (c) return c;
        }
    }
    return text_order(x->name, y->name);
}

static void assign_primary_places(Bridge *b, const Ty *t, const Dcl *proto, unsigned *places, uint32_t *next) {
    DclList named;
    if (!dcl_primary(b->cx, proto, &named)) return;
    const uint32_t count = t->as.exist.req_count;
    for (uint32_t k = 0; k < named.count; k++)
        for (uint32_t r = 0; r < count; r++)
            if (t->as.exist.reqs[r].subject->kind == TY_ASSOC &&
                t->as.exist.reqs[r].subject->as.assoc.base->kind == TY_PARAM &&
                t->as.exist.reqs[r].subject->as.assoc.assoc == named.items[k] && !places[r])
                places[r] = ++(*next);
}

/* The arguments are numbered in Swift's canonical existential-generalization order; the constraints are sorted by name. */
static const unsigned *places_of(Bridge *b, const Ty *t) {
    const uint32_t count = t->as.exist.req_count;
    if (!count) return NULL;
    unsigned *places = ONE_NEW_N(b->arena, unsigned, count), next = 0;
    /* Pass 1: primary associated types of the direct (minimal) protocols in canonical order. */
    for (uint32_t i = 0; i < t->as.exist.proto_count && next < count; i++)
        assign_primary_places(b, t, t->as.exist.protos[i], places, &next);
    /* Pass 2: if minimal_protocols dropped an inherited parameterized protocol (e.g. `any Base<Int> & Sub` or
     * `any Sequence<Int> & MySeq`), walk inherited protocols in canonical order (`TypeDecl::compare`). */
    if (next < count) {
        ONE_VEC(const Dcl *) inherited = {0};
        for (uint32_t i = 0; i < t->as.exist.proto_count; i++) {
            DclList family;
            bool class_bound;
            if (!dcl_proto_family(b->cx, t->as.exist.protos[i], &family, &class_bound)) continue;
            for (uint32_t k = 1; k < family.count; k++) {
                const Dcl *p = family.items[k];
                bool seen = false;
                for (uint32_t m = 0; m < inherited.count && !seen; m++) seen = inherited.items[m] == p;
                if (seen) continue;
                *ONE_PUSH(b->cx->scratch, &inherited) = p;
                for (uint32_t m = inherited.count - 1u; m > 0 && compare_dcl_order(b, p, inherited.items[m - 1u]) < 0; m--) {
                    inherited.items[m] = inherited.items[m - 1u];
                    inherited.items[m - 1u] = p;
                }
            }
        }
        for (uint32_t i = 0; i < inherited.count && next < count; i++)
            assign_primary_places(b, t, inherited.items[i], places, &next);
    }
    /* Pass 3: deterministic canonical fallback for any remaining constraints (already sorted in `reqs`). */
    for (uint32_t r = 0; r < count && next < count; r++)
        if (!places[r]) places[r] = ++next;
    for (uint32_t r = 0; r < count; r++) places[r]--;
    return places;
}

/* `any C & P<Int>` where C conforms to a protocol of the type, or this is not known. */
static bool conforms_by_itself(Bridge *b, const Ty *t) {
    const Ty *up = t->as.exist.superclass;
    while (up) {
        const Dcl *cls = ty_decl(up);
        for (uint32_t i = 0; i < t->as.exist.proto_count; i++) {
            const DclConf *conf;
            if (t->as.exist.protos[i]->flags & DCL_F_MARKER) continue;
            if (!dcl_find_conformance(b->cx, cls, t->as.exist.protos[i], &conf) || conf) return true;
        }
        if (!dcl_superclass(b->cx, cls, &up)) return true;
    }
    return false;
}

static void fill_exist(Bridge *b, RtNode *user, const Ty *t, RtType *out) {
    uint32_t count = t->as.exist.proto_count, reqs = t->as.exist.req_count;
    const RtDecl **protos = ONE_NEW_N(b->arena, const RtDecl *, count + 1u);
    for (uint32_t i = 0; i < count; i++) protos[i] = decl_of(b, user, t->as.exist.protos[i], true);
    out->protos = protos;
    out->nprotos = count;
    if (t->as.exist.superclass) out->superclass = type_of(b, user, t->as.exist.superclass);
    /* the records hold what is written, not what a protocol or the superclass implies */
    out->any_object = t->as.exist.any_object && !t->as.exist.superclass && !is_class_bound(t);
    if (!reqs && !t->as.exist.inverses) return;
    RtRequirement *constraints = ONE_NEW_N(b->arena, RtRequirement, reqs + 2u);
    const RtType *self = param_type(b, 0, 0);
    for (uint32_t i = 0; i < reqs; i++) {
        GenReq r = t->as.exist.reqs[i];
        r.subject = ty_exist_subject(b->cx, t, &r);
        if (!r.subject) {
            because(b, "how the associated type '%s' is named is not known", ty_str(b->cx, t->as.exist.reqs[i].subject));
            kill(b, user);
            return;
        }
        constraints[i] = req_of(b, user, &r, self);
    }
    static const struct { DclKnown proto; uint32_t bit; } loose[] = {{DCL_K_COPYABLE, TY_NOT_COPYABLE},
                                                                      {DCL_K_ESCAPABLE, TY_NOT_ESCAPABLE}};
    for (uint32_t i = 0; i < 2; i++) {
        const Dcl *proto = dcl_known(b->cx, loose[i].proto);
        const GenReq q = {.kind = GEN_INVERSE, .subject = ty_param(b->cx, 0, 0, false), .proto = proto};
        if (t->as.exist.inverses & loose[i].bit) constraints[reqs++] = req_of(b, user, &q, self);
    }
    out->constraints = constraints;
    out->nconstraints = reqs;
    out->places = places_of(b, t);
    if (!conforms_by_itself(b, t)) return;
    because(b, "%s: whether the superclass conforms already is not known", ty_str(b->cx, t));
    kill(b, user);
}

/* A pack in a requirement that is copied for the elements of one shape. */
static const RtType *element_of(Bridge *b, RtNode *user, const Ty *pack) {
    for (uint32_t i = 0; i < b->open_count; i++) {
        const Ty *o = b->open[i];
        if (ty_is(o, TY_PACK_ELEMENT) && o->as.pack_element.id == b->element->as.pack_element.id &&
            o->as.pack_element.pack == pack) return param_type(b, b->open_depth, i);
    }
    kill(b, user);
    return NULL;
}

static const RtType *open_type(Bridge *b, RtNode *user, const Ty *t) {
    for (uint32_t i = 0; i < b->open_count; i++)
        if (b->open[i] == t) return param_type(b, b->open_depth, i);
    because(b, "%s is not bound here", ty_str(b->cx, t));
    kill(b, user);
    return NULL;
}

/* The owner of a `some` result is the variable, not its getter. */
static const Dcl *opaque_owner(const Dcl *d) { return d->kind == DCL_ACCESSOR ? d->parent : d; }

static const RtType *make_type(Bridge *b, RtNode *user, const Ty *t) {
    switch (t->kind) {
    case TY_NOMINAL: {
        RtType *r = new_type(b, RT_TY_NOMINAL);
        r->decl = decl_of(b, user, t->as.nominal.decl, !is_class(t->as.nominal.decl));
        r->args = types_of(b, user, t->as.nominal.args, t->as.nominal.arg_count);
        r->nargs = t->as.nominal.arg_count;
        return r;
    }
    case TY_BUILTIN: {
        RtType *r = new_type(b, RT_TY_BUILTIN);
        r->name = builtin_letters(b, t);
        if (!r->name) kill(b, user);
        return r;
    }
    case TY_TUPLE: {
        RtType *r = new_type(b, RT_TY_TUPLE);
        RtElem *elems = ONE_NEW_N(b->arena, RtElem, t->as.tuple.count + 1u);
        for (uint32_t i = 0; i < t->as.tuple.count; i++) {
            const TyElem *e = &t->as.tuple.elems[i];
            elems[i] = (RtElem){.label = label_of(b, e->label), .type = type_of(b, user, e->type)};
        }
        r->elems = elems;
        r->nelems = t->as.tuple.count;
        return r;
    }
    case TY_FUNC: {
        RtType *r = new_type(b, RT_TY_FUNC);
        fill_func(b, user, &t->as.func, r);
        return r;
    }
    case TY_EXIST: {
        RtType *r = new_type(b, RT_TY_EXISTENTIAL);
        fill_exist(b, user, t, r);
        return r;
    }
    case TY_METATYPE:
    case TY_EXIST_META: {
        RtType *r = new_type(b, t->kind == TY_METATYPE ? RT_TY_METATYPE : RT_TY_EXIST_METATYPE);
        r->result = type_of(b, user, t->as.inner);
        return r;
    }
    case TY_PARAM:
        if (b->self && !t->as.param.depth && !t->as.param.index) return b->self;
        if (b->element && t->as.param.is_pack) return element_of(b, user, t);
        return param_type(b, t->as.param.depth, t->as.param.index);
    case TY_ASSOC: {
        RtType *r = new_type(b, RT_TY_ASSOC);
        r->result = type_of(b, user, t->as.assoc.base);
        r->proto = decl_of(b, user, t->as.assoc.assoc->parent, true);
        r->name = text(b, t->as.assoc.assoc->name);
        const Ty *root = t->as.assoc.base;
        while (root->kind == TY_ASSOC) root = root->as.assoc.base;
        if (root->kind == TY_OPAQUE) say_class(b, user, t, r);
        return r;
    }
    case TY_OPAQUE: {
        RtType *r = new_type(b, RT_TY_OPAQUE);
        const Substs *subs = t->as.opaque.subs;
        r->decl = decl_of(b, user, opaque_owner(t->as.opaque.owner), true);
        r->args = types_of(b, user, subs ? subs->types : NULL, subs ? subs->sig->param_count : 0u);
        r->nargs = subs ? subs->sig->param_count : 0u;
        r->ordinal = t->as.opaque.index;
        const char *record = sym_opaque_descriptor(b->cx, opaque_owner(t->as.opaque.owner), t->as.opaque.index);
        r->name = record ? one_printf(b->arena, "_%s", record) : NULL;
        say_class(b, user, t, r);
        return r;
    }
    case TY_OPENED:
    case TY_PACK_ELEMENT: return open_type(b, user, t);
    case TY_PACK: {
        RtType *r = new_type(b, RT_TY_PACK);
        r->args = types_of(b, user, t->as.pack.elems, t->as.pack.count);
        r->nargs = t->as.pack.count;
        return r;
    }
    case TY_PACK_EXPANSION: {
        RtType *r = new_type(b, RT_TY_PACK_EXPANSION);
        r->result = type_of(b, user, t->as.inner);
        return r;
    }
    case TY_INTEGER: {
        RtType *r = new_type(b, RT_TY_INTEGER);
        r->integer = t->as.integer;
        return r;
    }
    case TY_UNKNOWN: case TY_LFUNC: case TY_SELF: case TY_REF: case TY_ERROR_BOX: case TY_BLOCK_STORAGE:
    case TY_KIND_COUNT: break;     /* the records have nothing for it */
    }
    because(b, "%s has no record", ty_str(b->cx, t));
    kill(b, user);
    return NULL;
}

/* What an opaque type, or a member of one, promises about its class. */
static void say_class(Bridge *b, RtNode *user, const Ty *t, RtType *r) {
    r->any_object = ty_is_class(b->cx, t, NULL);
    const Ty *super = r->any_object ? ty_superclass(b->cx, t, NULL) : NULL;
    if (super) r->superclass = type_of(b, user, super);
}

/* The record of `t`; once dead, `user` is dead too and the pointer is worth nothing. */
static const RtType *type_of(Bridge *b, RtNode *user, const Ty *t) {
    if (!ty_known(t) || (t->flags & TY_HAS_LOWERED)) {
        because(b, "%s%s", ty_known(t) ? ty_str(b->cx, t) : "a type is not known", ty_known(t) ? " is lowered" : "");
        kill(b, user);
        return NULL;
    }
    /* what depends on the question is not kept */
    if ((t->flags & (TY_HAS_OPENED | TY_HAS_PACK_ELEMENT)) ||
        ((b->self || b->element) && (t->flags & (TY_HAS_PARAM | TY_HAS_ASSOC)))) return make_type(b, user, t);
    bool fresh;
    RtNode *n = node_of(b, t, b->cx->file, TAG_TYPE, &fresh);
    if (fresh) {
        n->record = (void *)(uintptr_t)make_type(b, n, t);
        if (n->record) remember_source(b, n->record, t);
    }
    use(b, user, n);
    return n->record;
}

/* ---- Members of types that conform ---- */

static const Ty *resolve_assoc_record(OneCx *cx, const Ty *base, const RtDecl *proto, const char *name) {
    const Dcl *p = proto ? source_of(cx, proto) : NULL;
    DclList members;
    if (!p || !base || !name || !dcl_members(cx, p, &members)) return NULL;
    for (uint32_t i = 0; i < members.count; i++) {
        const Dcl *m = members.items[i];
        if (m->kind != DCL_ASSOC || !sv_eq_cstr(m->name, name)) continue;
        const Ty *real = ty_assoc(cx, base, m, bridge_table(cx)->members_in);
        return ty_known(real) ? real : NULL;
    }
    return NULL;
}

/* The Ty of a record that sym_rt_type made, or that rt_type_substitute put together from such. NULL: not known. */
static const Ty *ty_of_record(OneCx *cx, const RtType *r) {
    const Ty *made_of = r ? source_of(cx, r) : NULL;
    if (made_of || !r) return made_of;
    switch (r->kind) {
    case RT_TY_PARAM: return ty_param(cx, r->depth, r->index, false);
    case RT_TY_ASSOC: return resolve_assoc_record(cx, ty_of_record(cx, r->result), r->proto, r->name);
    case RT_TY_METATYPE: {
        const Ty *of = ty_of_record(cx, r->result);
        return of ? ty_metatype_exact(cx, of) : NULL;
    }
    case RT_TY_NOMINAL: {
        const Dcl *d = source_of(cx, r->decl);
        const Ty **args = ONE_NEW_N(cx->arena, const Ty *, r->nargs + 1u);
        for (size_t i = 0; i < r->nargs; i++)
            if (!(args[i] = ty_of_record(cx, r->args[i]))) return NULL;
        return d ? ty_nominal(cx, d, args, (uint32_t)r->nargs) : NULL;
    }
    case RT_TY_EXISTENTIAL: {       /* `any P`, as the records of P name it */
        const Dcl *d = r->nprotos == 1 && !r->superclass && !r->nconstraints ? source_of(cx, r->protos[0]) : NULL;
        return d ? ty_exist(cx, &d, 1, NULL, (d->flags & DCL_F_CLASS_BOUND) != 0, NULL, 0) : NULL;
    }
    default: return NULL;
    }
}

static void fill_made(Bridge *b);

/* While the size of a C type is found the question around it is still open: what is asked then is a part of it. */
static const RtType *in_open_question(RtBridge *t, const Ty *real) {
    const RtType *r = type_of(t->asking, t->settling, real);
    fill_made(t->asking);
    return t->settling->dead ? NULL : r;
}

static const RtType *member_record(void *of, const RtType *base, const RtDecl *proto, const char *name) {
    OneCx *cx = of;
    const Ty *real = resolve_assoc_record(cx, ty_of_record(cx, base), proto, name);
    const Ty *head = real;
    while (ty_is(head, TY_ASSOC)) head = head->as.assoc.base;
    if (!real || (head != real && !ty_is(head, TY_PARAM))) return NULL;
    RtBridge *t = bridge_table(cx);
    return t->asking ? in_open_question(t, real) : sym_rt_type(cx, real, NULL, NULL, 0);
}

/* The names that the records leave to the mangler of code, see RtEmit.spell. */
static const char *piece(SymM *m, uint32_t from) {
    return one_printf(m->cx->scratch, "%.*s", (int)(m->len - from), m->text + from);
}

/* Several names in one: what one of them has said, a later one refers to. */
static const char *spell_refs(OneCx *cx, const RtSpell *what) {
    SymM *m = sym_begin(cx);
    OneText all = {.arena = cx->scratch};
    for (size_t i = 0; i < what->nrefs; i++) {
        const Dcl *d = source_of(cx, what->refs[i]);
        const uint32_t from = m->len;
        m->merge_count = 0;
        if (what->ref_names[i]) {
            one_text(&all, " %s", what->ref_names[i]);
        } else if (d) {
            sym_put_type_context(m, d);
            one_text(&all, " %s", piece(m, from));
        } else {
            m->bad = true;
        }
    }
    return sym_end(m) ? all.items : NULL;
}

static void put_conformance_part(SymM *m, const RtSpell *what) {
    OneCx *cx = m->cx;
    const Dcl *type = source_of(cx, what->decl), *proto = source_of(cx, what->proto);
    const Dcl *needed = what->needed ? source_of(cx, what->needed) : NULL;
    const Ty *lazy = what->lazy ? ty_of_record(cx, what->lazy) : NULL;
    const Ty *subject = what->subject ? ty_of_record(cx, what->subject) : NULL;
    const DclConf *conf = NULL;
    if (!type || !proto || !dcl_find_conformance(cx, type, proto, &conf) || !conf || (what->needed && !needed) ||
        (what->lazy && !lazy) || (what->subject && !subject)) {
        m->bad = true;
        return;
    }
    if (lazy) sym_put_type(m, lazy, NULL);
    sym_put_conformance(m, conf, false);
    if (what->assoc) sym_put_source_ident(m, sv_from_cstr(what->assoc));
    if (subject) sym_put_requirement_path(m, subject);
    if (needed && what->short_needed) sym_put_protocol(m, needed);
    else if (needed) sym_put_nominal(m, needed);
}

/* As in sym_requirement. */
static void put_table_entry(SymM *m, const RtSpell *what) {
    const Dcl *proto = source_of(m->cx, what->decl), *needed = what->needed ? source_of(m->cx, what->needed) : NULL;
    const Ty *subject = what->subject ? ty_of_record(m->cx, what->subject) : NULL;
    if (!proto || (what->needed && !needed) || (what->subject && !subject)) {
        m->bad = true;
        return;
    }
    if (what->assoc) sym_put_source_ident(m, sv_from_cstr(what->assoc));
    sym_put_nominal(m, proto);
    if (subject) sym_put_requirement_path(m, subject);
    if (needed) sym_put_protocol(m, needed);
}

static const char *field_offset(OneCx *cx, const RtSpell *what) {
    const Dcl *type = source_of(cx, what->decl);
    DclList fields;
    if (!type || !dcl_fields(cx, type, &fields)) return NULL;
    for (uint32_t i = 0; i < fields.count; i++) {
        if (strcmp(sym_source_name(cx, fields.items[i]->name), what->field) != 0) continue;
        const char *symbol = sym_field_offset(cx, fields.items[i]);
        return symbol ? one_printf(cx->module->arena, "_%s", symbol) : NULL;
    }
    return NULL;
}

static const char *spell(void *of, const char *prefix, const RtSpell *what, const char *suffix) {
    OneCx *cx = of;
    const char *text = NULL;
    if (what->nrefs) {
        text = spell_refs(cx, what);
    } else if (what->field) {
        return field_offset(cx, what);
    } else {
        SymM *m = sym_begin(cx);
        const uint32_t from = m->len;
        const Ty *type = what->type ? ty_of_record(cx, what->type) : NULL;
        const void *source = what->decl ? source_of(cx, what->decl) : NULL;
        if (what->proto) put_conformance_part(m, what);
        else if (what->is_entry) put_table_entry(m, what);
        else if (what->type ? !type : !source) m->bad = true;
        else if (type) sym_put_type(m, type, NULL);
        else if (what->decl->kind == RT_DECL_BODY) sym_put_place(m, ((const Place *)source)->closure, ((const Place *)source)->decl);
        else if (what->decl->kind == RT_DECL_PROTOCOL) sym_put_protocol(m, source);
        else sym_put_nominal(m, source);
        text = piece(m, from);
        if (!sym_end(m)) text = NULL;
    }
    return text ? one_printf(cx->module->arena, "%s%s%s", prefix, text, suffix) : NULL;
}

void sym_rt_names(OneCx *cx, struct RtEmit *e) {
    e->spell = spell;
    e->spell_cx = cx;
}

void sym_rt_members(OneCx *cx, struct RtEmit *e) {
    e->member = member_record;
    e->member_cx = cx;
}

const GenSig *sym_rt_members_in(OneCx *cx, const GenSig *sig) {
    RtBridge *table = bridge_table(cx);
    const GenSig *previous = table->members_in;
    table->members_in = sig;
    return previous;
}

/* ---- Signatures ---- */

static bool is_special(const GenParam *p) { return p->is_pack || p->is_value || p->not_copyable || p->not_escapable; }

static const RtGenericParam *params_of(Bridge *b, const GenSig *sig, uint32_t added) {
    bool special = false;
    for (uint32_t i = 0; i < sig->param_count; i++) special |= is_special(&sig->params[i]);
    if (!special) return NULL;
    RtGenericParam *out = ONE_NEW_N(b->arena, RtGenericParam, sig->param_count + added);
    for (uint32_t i = 0; i < sig->param_count; i++) {
        const GenParam *p = &sig->params[i];
        out[i] = (RtGenericParam){p->is_pack, p->is_value, p->not_copyable, p->not_escapable};
    }
    return out;
}

static void fill_sig(Bridge *b, RtNode *user, const GenSig *sig, RtGenericSig *out) {
    unsigned *counts = ONE_NEW_N(b->arena, unsigned, sig->depth_count + 1u);
    for (uint32_t i = 0; i < sig->depth_count; i++) counts[i] = sig->depth_counts[i];
    RtRequirement *reqs = ONE_NEW_N(b->arena, RtRequirement, sig->req_count + 1u);
    for (uint32_t i = 0; i < sig->req_count; i++) reqs[i] = req_of(b, user, &sig->reqs[i], NULL);
    *out = (RtGenericSig){counts, sig->depth_count, reqs, sig->req_count, params_of(b, sig, 0)};
}

static const RtGenericSig *sig_of(Bridge *b, RtNode *user, const GenSig *sig) {
    static const RtGenericSig not_generic;
    if (!sig) return &not_generic;
    bool fresh;
    RtNode *n = node_of(b, sig, b->cx->file, TAG_SIG, &fresh);
    if (fresh) {
        n->record = ONE_NEW(b->arena, RtGenericSig);
        fill_sig(b, n, sig, n->record);
    }
    use(b, user, n);
    return n->record;
}

typedef ONE_VEC(RtRequirement) ReqVec;

static RtRequirement *push_req(Bridge *b, ReqVec *v) { return ONE_PUSH(b->arena, v); }

/* What an opened type is known to be: what its existential type says. */
static void add_opened_reqs(Bridge *b, RtNode *user, const Ty *exist, const RtType *self, ReqVec *out) {
    if (exist->as.exist.superclass)
        *push_req(b, out) = (RtRequirement){.kind = RT_REQ_SUPERCLASS, .subject = self,
                                            .type = type_of(b, user, exist->as.exist.superclass)};
    else if (exist->as.exist.any_object && !is_class_bound(exist))
        *push_req(b, out) = (RtRequirement){.kind = RT_REQ_ANY_OBJECT, .subject = self};
    for (uint32_t i = 0; i < exist->as.exist.proto_count; i++)
        *push_req(b, out) = (RtRequirement){.kind = RT_REQ_CONFORMS, .subject = self,
                                            .proto = decl_of(b, user, exist->as.exist.protos[i], true)};
    for (uint32_t i = 0; i < exist->as.exist.req_count; i++)
        *push_req(b, out) = req_of(b, user, &exist->as.exist.reqs[i], self);
}

static const Ty *root_of(const Ty *t) {
    while (ty_is(t, TY_ASSOC)) t = t->as.assoc.base;
    return t;
}

/* What an element of a pack is known to be: what the signature says about all of them. */
static void add_element_reqs(Bridge *b, RtNode *user, const GenSig *sig, const Ty *element, ReqVec *out) {
    b->element = element;
    for (uint32_t i = 0; sig && i < sig->req_count; i++) {
        const GenReq *r = &sig->reqs[i];
        if (r->kind != GEN_SAME_SHAPE && root_of(r->subject) == element->as.pack_element.pack)
            *push_req(b, out) = req_of(b, user, r, NULL);
    }
    b->element = NULL;
}

static void fill_open_sig(Bridge *b, RtNode *user, const GenSig *sig, RtGenericSig *out) {
    static const GenSig nothing;
    if (!sig) sig = &nothing;
    RtGenericSig base;
    fill_sig(b, user, sig, &base);
    unsigned *counts = ONE_NEW_N(b->arena, unsigned, sig->depth_count + 1u);
    for (uint32_t i = 0; i < sig->depth_count; i++) counts[i] = base.params_per_depth[i];
    counts[sig->depth_count] = b->open_count;
    ReqVec reqs = {0};
    for (size_t i = 0; i < base.nreqs; i++) *push_req(b, &reqs) = base.reqs[i];
    for (uint32_t i = 0; i < b->open_count; i++) {
        const Ty *o = b->open[i];
        if (ty_is(o, TY_OPENED)) add_opened_reqs(b, user, o->as.opened.exist, param_type(b, b->open_depth, i), &reqs);
        else if (ty_is(o, TY_PACK_ELEMENT)) add_element_reqs(b, user, sig, o, &reqs);
        else kill(b, user);
    }
    *out = (RtGenericSig){counts, sig->depth_count + 1u, reqs.items, reqs.count, params_of(b, sig, b->open_count)};
}

/* ---- What a mention of a declaration needs ---- */

static const RtAccess kAccess[] = {
    [DCL_PRIVATE] = RT_ACCESS_PRIVATE, [DCL_FILEPRIVATE] = RT_ACCESS_FILEPRIVATE, [DCL_INTERNAL] = RT_ACCESS_INTERNAL,
    [DCL_PACKAGE] = RT_ACCESS_PACKAGE, [DCL_PUBLIC] = RT_ACCESS_PUBLIC, [DCL_OPEN] = RT_ACCESS_OPEN};

/* The kind plus one; 0: there is no record for it. */
static const uint8_t kKinds[DCL_KIND_COUNT] = {
    [DCL_STRUCT] = RT_DECL_STRUCT + 1, [DCL_ENUM] = RT_DECL_ENUM + 1, [DCL_CLASS] = RT_DECL_CLASS + 1,
    [DCL_ACTOR] = RT_DECL_CLASS + 1, [DCL_PROTOCOL] = RT_DECL_PROTOCOL + 1, [DCL_EXTENSION] = RT_DECL_EXTENSION + 1,
    [DCL_FUNC] = RT_DECL_FUNC + 1, [DCL_INIT] = RT_DECL_FUNC + 1, [DCL_DEINIT] = RT_DECL_FUNC + 1,
    [DCL_ACCESSOR] = RT_DECL_FUNC + 1, [DCL_VAR] = RT_DECL_VAR + 1, [DCL_SUBSCRIPT] = RT_DECL_SUBSCRIPT + 1};

static bool is_type(const Dcl *d) { return dcl_is_type(d) || d->kind == DCL_PROTOCOL; }

static RtOrigin origin_of(OneCx *cx, const Dcl *d) {
    const SdkForeign *c = dcl_foreign(cx, d);
    if (c) return c->kind == SDK_FOREIGN_OBJC_CLASS || c->kind == SDK_FOREIGN_OBJC_PROTOCOL ? RT_ORIGIN_OBJC : RT_ORIGIN_C;
    if (dcl_module_of(d) != dcl_this_module(cx)) {
        /* a root class with @objc: only Objective-C has these */
        const Ty *up = NULL;
        bool root = d->kind == DCL_CLASS && (d->flags & DCL_F_OBJC) && dcl_superclass(cx, d, &up) && !up;
        return root ? RT_ORIGIN_OBJC : RT_ORIGIN_EXTERNAL;
    }
    return d->file == cx->file || d->file == UINT32_MAX ? RT_ORIGIN_FILE : RT_ORIGIN_MODULE;
}

/* The mangler takes the letter from the kind. Imported types may have others: a C enum that is a struct for Swift stays an
 * `O`, and what only a typedef names is an `a`. */
static void fill_foreign_name(Bridge *b, RtNode *user, const Dcl *d, RtDecl *r) {
    static const char *const kLetters[] = {
        [RT_DECL_STRUCT] = "V", [RT_DECL_ENUM] = "O", [RT_DECL_CLASS] = "C", [RT_DECL_PROTOCOL] = "P"};
    SymForeign f;
    if (!sym_foreign_type(b->cx, d, &f)) {
        r->parent = sym_foreign_inside(b->cx, d) ? decl_of(b, user, d->parent, false) : nowhere(b);
        return;
    }
    r->name = arena_copy_cstr(b->arena, f.name);
    r->parent = module_named(b, strcmp(f.module, "SC") ? "__C" : "__C_Synthesized");
    if (!sv_eq_cstr(d->name, f.name)) r->swift_name = arena_copy_bytes(b->arena, d->name.ptr, d->name.len);
    if (strcmp(f.kind, kLetters[r->kind])) r->letters = f.kind;
}

/* The mangler of the records leaves out an extension whose module has the name of the type's. If one of them moved from
 * another module, the name has to say so all the same. */
static bool names_extension(OneCx *cx, const Dcl *ext) {
    const Dcl *type = dcl_nominal(cx, ext);
    if (!type || type->kind == DCL_PROTOCOL || dcl_foreign(cx, type) || sym_is_at_home(cx, ext, type)) return true;
    const char *a = sym_module_name(cx, ext), *of = sym_module_name(cx, type);
    return a && of && strcmp(a, of) != 0;
}

static void fill_context(Bridge *b, RtNode *user, const Dcl *d, RtDecl *r);

static const RtDecl *place_of(Bridge *b, RtNode *user, const TtBody *closure, const Dcl *d) {
    bool fresh;
    RtNode *n = node_of(b, closure ? (const void *)closure : d, b->cx->file, TAG_PLACE, &fresh);
    if (fresh) {
        RtDecl *r = ONE_NEW(b->arena, RtDecl);
        Place *place = ONE_NEW(b->arena, Place);
        *place = (Place){closure, d};
        *r = (RtDecl){.kind = RT_DECL_BODY, .name = ""};
        n->record = r;
        remember_source(b, r, place);
        const GenSig *sig = NULL;
        if (closure) {
            const TtBody *around;
            const Dcl *of;
            sig = closure->sig;
            sym_place_of(b->cx, closure->outer, &around, &of);
            r->parent = place_of(b, n, around, of);
        } else if (d->kind == DCL_MODULE) {
            r->parent = module_named(b, dcl_module_abi_name(b->cx, d));
        } else {
            const Dcl *storage = d->kind == DCL_ACCESSOR ? d->parent : d;
            if (!dcl_sig(b->cx, d->kind == DCL_PARAM ? d->parent : d, &sig)) kill(b, n);
            if (d->kind == DCL_PARAM) r->parent = place_of(b, n, NULL, d->parent);
            else fill_context(b, n, storage, r);
        }
        if (sig) r->sig = *sig_of(b, n, sig);
    }
    use(b, user, n);
    return n->record;
}

static void fill_context(Bridge *b, RtNode *user, const Dcl *d, RtDecl *r) {
    const Dcl *p = d->parent;
    const TtBody *body = NULL;
    if (!p || (dcl_is_in_code(d) && !dcl_body_around(b->cx, d, &body))) {
        r->parent = nowhere(b);
    } else if (dcl_is_in_code(d)) {
        const TtBody *closure = NULL;
        if (body) sym_place_of(b->cx, body, &closure, &p);
        r->parent = place_of(b, user, closure, p);
        /* A local function may return an opaque type depending on its
         * enclosing generic context. It has its own complete signature. */
        if (r->parent->sig.ndepths && is_type(d)) {
            because(b, "a type is declared in generic code");
            kill(b, user);
        }
    } else if (p->kind == DCL_MODULE) {
        const char *module = sym_module_name(b->cx, d);
        if (module) r->parent = module_named(b, module);
        else kill(b, user);
    } else if (p->kind == DCL_EXTENSION && !names_extension(b->cx, p)) {
        /* one parameter list more or less would be a wrong layout, a missing name is only a refusal */
        const GenSig *sig = NULL;
        if (dcl_sig(b->cx, p, &sig) && !sig) r->parent = nowhere(b);
        else kill(b, user);
    } else {
        r->parent = decl_of(b, user, p, false);
    }
}

/* `~Copyable` or `~Escapable`, taken back by an extension under conditions. The records of a type of this module need to
 * know it; for another type "no" is enough, then its values are not copied. */
static bool given_back(Bridge *b, RtNode *user, const Dcl *d, DclKnown which, bool ours) {
    const Dcl *proto = dcl_known(b->cx, which);
    const DclConf *conf = NULL;
    if (!proto || !dcl_find_conformance(b->cx, d, proto, &conf)) {
        if (!ours) return false;
        because(b, "whether '%s' is copyable is not known", dcl_full_name(b->cx, d));
        kill(b, user);
    }
    return conf != NULL;
}

static void fill_type_name(Bridge *b, RtNode *user, const Dcl *d, RtDecl *r) {
    OneCx *cx = b->cx;
    r->resilient = r->origin == RT_ORIGIN_EXTERNAL && ((d->flags & DCL_F_RESILIENT) || dcl_has_resilient_metadata(cx, d));
    const SdkForeign *c = dcl_foreign(cx, d);
    r->addressable = sym_has_attr(d, "@_addressableForDependencies") ||
                     (c && (c->kind == SDK_FOREIGN_STRUCT || c->kind == SDK_FOREIGN_UNION));
    r->mangled = sym_standard(cx, d);
    r->usable_from_inline = sym_has_attr(d, "@usableFromInline");
    r->is_objc = (d->flags & DCL_F_OBJC) || r->origin == RT_ORIGIN_OBJC;
    if (r->is_objc && !sym_given_name(cx, d, &r->objc_name)) kill(b, user);
    if (r->objc_name) r->objc_name = arena_copy_cstr(b->arena, r->objc_name);
    r->not_copyable = (d->flags & DCL_F_NONCOPYABLE) != 0;
    r->not_escapable = (d->flags & DCL_F_NONESCAPABLE) != 0;
    bool ours = r->origin == RT_ORIGIN_FILE || r->origin == RT_ORIGIN_MODULE;
    if (d->kind == DCL_STRUCT || d->kind == DCL_ENUM) {
        r->maybe_copyable = r->not_copyable && given_back(b, user, d, DCL_K_COPYABLE, ours);
        r->maybe_escapable = r->not_escapable && given_back(b, user, d, DCL_K_ESCAPABLE, ours);
    }
    if (!is_class(d)) return;
    r->is_actor = d->kind == DCL_ACTOR;
    r->is_final = r->is_actor || (d->flags & DCL_F_FINAL);
    r->is_default_actor = (d->flags & DCL_F_DEFAULT_ACTOR) != 0;
    const Ty *up;
    if (!dcl_superclass(cx, d, &up)) kill(b, user);
    else if (up) r->superclass = type_of(b, user, up);
}

/* A property, method, or nested type that inlined code may use is seen like a public one. */
static RtAccess seen_as(const Dcl *d) {
    RtAccess access = kAccess[d->access];
    return access == RT_ACCESS_INTERNAL && sym_exposes_member(d) ? RT_ACCESS_PUBLIC : access;
}

static void fill_name(Bridge *b, RtNode *n) {
    OneCx *cx = b->cx;
    const Dcl *d = n->dcl;
    RtDecl *r = n->record;
    if (!kKinds[d->kind]) {
        kill(b, n);
        return;
    }
    r->kind = (RtDeclKind)(kKinds[d->kind] - 1);
    r->origin = origin_of(cx, d);
    r->access = seen_as(d);
    r->name = sym_source_name(cx, d->name);
    r->order_module = order_module_of(b, d);
    r->discriminator = dcl_discriminator(cx, d);
    r->local_index = dcl_local_index(cx, d);
    if (r->origin == RT_ORIGIN_OBJC || r->origin == RT_ORIGIN_C) {
        if (!dcl_foreign(cx, d)) fill_context(b, n, d, r);
        else if (is_type(d)) fill_foreign_name(b, n, d, r);
        else r->parent = nowhere(b);
    } else {
        fill_context(b, n, d, r);
    }
    if (is_type(d)) fill_type_name(b, n, d, r);
    if (d->kind == DCL_EXTENSION) {
        const Dcl *type = dcl_nominal(cx, d);
        r->extended = decl_of(b, n, type, type && type->kind == DCL_PROTOCOL);
    }
    /* a protocol has no parameters here; its requirements belong to the rest of it */
    const GenSig *sig = NULL;
    if (d->kind == DCL_PROTOCOL) return;
    if (dcl_sig(cx, d, &sig)) r->sig = *sig_of(b, n, sig);
    else kill(b, n);
}

/* ---- Stored properties and cases ---- */

/* `(repeat each T)` arrives without its parentheses. */
static const RtType *as_field(Bridge *b, const RtType *t) {
    if (!t || t->kind != RT_TY_PACK_EXPANSION) return t;
    RtElem *only = ONE_NEW(b->arena, RtElem);
    only->type = t;
    RtType *tuple = new_type(b, RT_TY_TUPLE);
    tuple->elems = only;
    tuple->nelems = 1;
    return tuple;
}

static void fill_these(Bridge *b, RtNode *n, RtDecl *r, DclList fields) {
    OneCx *cx = b->cx;
    RtField *out = ONE_NEW_N(b->arena, RtField, fields.count + 1u);
    for (uint32_t i = 0; i < fields.count; i++) {
        const Dcl *f = fields.items[i];
        DclStorage storage;
        if (!dcl_storage(cx, f, &storage)) {
            kill(b, n);
            return;
        }
        const Ty *type = dcl_type(cx, f);
        if (ty_is(type, TY_REF)) type = type->as.ref.type;
        if (!ty_known(type)) because_of(b, f);
        out[i] = (RtField){.name = sym_source_name(cx, f->name),
                           .type = as_field(b, type_of(b, n, type)), .is_var = !(f->flags & DCL_F_LET),
                           .discriminator = dcl_discriminator(cx, f), .access = seen_as(f),
                           .hides_concurrency = sym_type_of(cx, f) != dcl_type(cx, f)};
        if (storage.is_ref)
            out[i].ref = storage.ref == TY_REF_WEAK ? RT_REF_WEAK
                                                    : storage.ref == TY_REF_UNOWNED ? RT_REF_UNOWNED : RT_REF_UNMANAGED;
    }
    r->fields = out;
    r->nfields = fields.count;
}

static void fill_fields(Bridge *b, RtNode *n, RtDecl *r) {
    DclList fields;
    if (dcl_fields(b->cx, n->dcl, &fields)) fill_these(b, n, r, fields);
    else kill(b, n);
}

/* `@_rawLayout`. Only libraries have it: what this module declares would need records of its own for such a type. */
static void fill_raw_memory(Bridge *b, RtNode *n, RtDecl *r) {
    DclRawLayout raw;
    const bool told = dcl_raw_layout(b->cx, n->dcl, &raw), number = raw.count && ty_is(raw.count, TY_INTEGER);
    if (!told || r->origin == RT_ORIGIN_FILE || r->origin == RT_ORIGIN_MODULE ||
        (raw.count && (!number || raw.count->as.integer <= 0 || raw.count->as.integer > INT32_MAX))) {
        because(b, "'%s' has raw memory, %s", dcl_full_name(b->cx, n->dcl),
                !told ? "and nothing says how much" : raw.count && !number ? "whose size depends on a parameter" :
                                                      "which has no record yet");
        kill(b, n);
        return;
    }
    r->raw_layout = true;
    r->raw_like = raw.like ? type_of(b, n, raw.like) : NULL;
    r->raw_count = raw.count ? (uint32_t)raw.count->as.integer : 1u;
    r->raw_size = raw.size;
    r->raw_align = raw.align;
    r->raw_moves = raw.moves_as_like;
}

/* `@_alignment(N)`: raises a fixed-layout struct's alignment (and stride) to at least N. */
static void fill_alignment(Bridge *b, RtNode *n, RtDecl *r) {
    StrView args = sv_empty();
    for (uint32_t i = 0; n->dcl->ast && i < n->dcl->ast->attrs.count; i++) {
        const AstAttr *a = &n->dcl->ast->attrs.items[i];
        if (sv_eq_cstr(a->name, "@_alignment")) args = a->raw_args;
    }
    if (!args.len) return;
    uint32_t align = 0;
    for (uint32_t i = 0; i < args.len; i++)
        if (args.ptr[i] >= '0' && args.ptr[i] <= '9' && align < 4096u) align = align * 10u + (uint32_t)(args.ptr[i] - '0');
    if (!align || align > 256u || (align & (align - 1u))) {
        because(b, "'%s' has an alignment that has no record yet", dcl_full_name(b->cx, n->dcl));
        kill(b, n);
        return;
    }
    r->min_align = align;
}

/* A stored function escapes, although nobody writes so in a case. */
static const Ty *stored_type(OneCx *cx, const Ty *t) {
    if (!ty_is(t, TY_FUNC) || t->as.func.escaping) return t;
    TyFunc f = t->as.func;
    f.escaping = true;
    return ty_func(cx, &f);
}

static bool payload_of(Bridge *b, RtNode *n, const Dcl *c, RtCase *out) {
    const DclParam *params;
    uint32_t count;
    if (!dcl_params(b->cx, c, &params, &count)) return false;
    if (!count) return true;
    for (uint32_t i = 0; i < count; i++)
        if (params[i].variadic) return false;
    if (count == 1 && !params[0].label.len) {
        out->payload = type_of(b, n, stored_type(b->cx, params[0].type));
        out->tuple_value = ty_is(params[0].type, TY_TUPLE);
        return true;
    }
    RtElem *elems = ONE_NEW_N(b->arena, RtElem, count);
    for (uint32_t i = 0; i < count; i++)
        elems[i] = (RtElem){.label = label_of(b, params[i].label), .type = type_of(b, n, stored_type(b->cx, params[i].type))};
    RtType *all = new_type(b, RT_TY_TUPLE);
    all->elems = elems;
    all->nelems = count;
    out->payload = all;
    return true;
}

/* The bytes of a number: of the builtin type that it is made of. 0: it is something else. */
static uint32_t number_size(OneCx *cx, const Ty *t) {
    DclList fields;
    while (ty_decl(t) && ty_decl(t)->kind == DCL_STRUCT && dcl_fields(cx, ty_decl(t), &fields) && fields.count == 1)
        t = dcl_type(cx, fields.items[0]);
    if (!ty_is(t, TY_BUILTIN)) return 0;
    static const struct { const char *name; uint32_t size; } kSizes[] = {{"Int8", 1}, {"Int16", 2}, {"Int32", 4}, {"Int64", 8}};
    for (size_t i = 0; i < sizeof(kSizes) / sizeof(*kSizes); i++)
        if (sv_eq_cstr(t->as.builtin, kSizes[i].name)) return kSizes[i].size;
    return 0;
}

/* An enum of Swift that Objective-C sees is held as its raw value. Any bits can be in it, so none are left for other uses. */
static void hold_raw_value(Bridge *b, RtNode *n, RtDecl *r) {
    const Ty *raw;
    const uint32_t size = dcl_raw_type(b->cx, n->dcl, &raw) && raw ? number_size(b->cx, raw) : 0;
    if (!size) {
        because(b, "the raw type of the @objc enum '%s' is not known", dcl_full_name(b->cx, n->dcl));
        kill(b, n);
    }
    r->layout = (RtKnownLayout){.known = true, .size = size, .align = size, .pod = true, .bitwise_takable = true};
}

static void fill_cases(Bridge *b, RtNode *n, RtDecl *r) {
    DclList cases;
    if (!dcl_cases(b->cx, n->dcl, &cases)) {
        kill(b, n);
        return;
    }
    RtCase *out = ONE_NEW_N(b->arena, RtCase, cases.count + 1u);
    for (uint32_t i = 0; i < cases.count; i++) {
        const Dcl *c = cases.items[i];
        out[i].name = sym_source_name(b->cx, c->name);
        if (!payload_of(b, n, c, &out[i])) kill(b, n);
        out[i].indirect = out[i].payload && ((c->flags | n->dcl->flags) & DCL_F_INDIRECT);
    }
    r->cases = out;
    r->ncases = cases.count;
    if (n->dcl->flags & DCL_F_OBJC) hold_raw_value(b, n, r);
}

/* ---- C types ---- */

/* C has none of these: behind them is the Objective-C object that they are bridged from. NULL: it is no such type. */
static const char *bridged_from(OneCx *cx, const Ty *t) {
    static const struct { DclKnown known; const char *from; } kBridged[] = {
        {DCL_K_STRING, "NSString"}, {DCL_K_ARRAY, "NSArray"}, {DCL_K_DICTIONARY, "NSDictionary"}, {DCL_K_SET, "NSSet"}};
    const Dcl *d = ty_decl(t);
    for (size_t i = 0; i < sizeof(kBridged) / sizeof(*kBridged); i++)
        if (dcl_is_known(cx, d, kBridged[i].known)) return kBridged[i].from;
    return NULL;
}

static bool is_object(OneCx *cx, const Ty *t) {
    const Dcl *d = ty_decl(t);
    return bridged_from(cx, t) || (d && is_class(d));
}

static void one_reference(RtDecl *r) {
    r->layout = (RtKnownLayout){.known = true, .size = 8, .align = 8, .xi = 0x7FFFFFFFu, .bitwise_takable = true,
                                .xi_kind = RT_XI_POINTER};
}

/* A class of Objective-C that no declaration here stands for. */
static const RtType *objc_class(Bridge *b, const char *name) {
    RtDecl *d = ONE_NEW(b->arena, RtDecl);
    *d = (RtDecl){.kind = RT_DECL_CLASS, .origin = RT_ORIGIN_OBJC, .access = RT_ACCESS_OPEN, .name = name,
                  .objc_name = name, .parent = module_named(b, "__C"), .is_objc = true};
    RtType *t = new_type(b, RT_TY_NOMINAL);
    t->decl = d;
    return t;
}

static void one_field(Bridge *b, RtDecl *r, const char *name, const RtType *type, bool is_var) {
    RtField *f = ONE_NEW(b->arena, RtField);
    *f = (RtField){.name = name, .type = type, .is_var = is_var};
    r->fields = f;
    r->nfields = 1;
}

static const Ty *raw_value(Bridge *b, RtNode *n) {
    DclList found;
    if (!dcl_lookup(b->cx, n->dcl, sv_from_cstr("rawValue"), &found)) return NULL;
    for (uint32_t i = 0; i < found.count; i++)
        if (found.items[i]->kind == DCL_VAR && !(found.items[i]->flags & DCL_F_STATIC)) return dcl_type(b->cx, found.items[i]);
    return NULL;
}

/* A typedef that Swift sees as a struct of its own around the value. A value that Swift bridges is stored as what it is
 * in C, and `rawValue` is computed from it. */
static void fill_newtype(Bridge *b, RtNode *n, RtDecl *r) {
    DclList fields;
    if (dcl_fields(b->cx, n->dcl, &fields) && fields.count == 1) {
        const Dcl *field = fields.items[0];
        const Ty *type = dcl_type(b->cx, field);
        const Dcl *decl = ty_known(type) ? ty_decl(type) : NULL;
        if (!ty_known(type)) {
            kill(b, n);
            return;
        }
        if (sv_eq_cstr(field->name, "_rawValue") && decl && is_class(decl)) {
            one_field(b, r, "_rawValue", objc_class(b, arena_copy_bytes(b->arena, decl->name.ptr, decl->name.len)), true);
            one_reference(r);
            return;
        }
        one_field(b, r, "rawValue", type_of(b, n, type), false);
        if (decl && is_class(decl)) one_reference(r);
        return;
    }
    const Ty *raw = raw_value(b, n);
    const char *bridged = ty_known(raw) ? bridged_from(b->cx, raw) : NULL;
    if (!ty_known(raw)) {
        kill(b, n);
        return;
    }
    if (bridged) one_field(b, r, "_rawValue", objc_class(b, bridged), true);
    else one_field(b, r, "rawValue", type_of(b, n, raw), false);
    if (is_object(b->cx, raw)) one_reference(r);
}

/* An enum that Swift does not see as one has no cases, but is a struct with a value. */
static void count_values(Bridge *b, RtNode *n, RtDecl *r) {
    DclList cases;
    if (n->dcl->kind == DCL_ENUM) {
        r->nvalues = dcl_cases(b->cx, n->dcl, &cases) ? cases.count : SIZE_MAX;
        return;
    }
    const Ty *raw = raw_value(b, n);
    if (ty_known(raw)) one_field(b, r, "rawValue", type_of(b, n, raw), true);
    else kill(b, n);
}

/* A field with the place that the header gives it: in bytes, or in bits for a bit field. */
typedef struct Placed { const Dcl *field; const char *code; uint32_t offset, number; bool bits; } Placed;

static uint32_t first_bit(const Placed *p) { return p->bits ? p->offset : p->offset * 8u; }

static int by_offset(const void *a, const void *b) {
    const Placed *x = a, *y = b;
    if (first_bit(x) != first_bit(y)) return first_bit(x) < first_bit(y) ? -1 : 1;
    return (x->number > y->number) - (x->number < y->number);
}

/* Behind one type in an encoding, or NULL. */
static const char *after_code(const char *at) {
    while (*at && strchr("rnNoORVA^j", *at)) at++;
    if (*at == '@' && at[1] == '?') return at + 2;
    if (*at == '@' && at[1] == '"') return (at = strchr(at + 2, '"')) ? at + 1 : NULL;
    if (!*at || !strchr("{([", *at)) return *at && !strchr("})]", *at) ? at + 1 : NULL;
    for (int depth = 0; *at; at++) {
        if (*at == '"' && !(at = strchr(at + 1, '"'))) return NULL;
        if (strchr("{([", *at)) depth++;
        else if (strchr("})]", *at) && !--depth) return at + 1;
    }
    return NULL;
}

/* The type of the part with this number if it has no name in C. Its members are also those of the struct. */
static const Dcl *unnamed_type(Bridge *b, const Dcl *type, uint32_t number) {
    for (int i = 0; i < 2; i++) {
        DclList found;
        const char *name = one_printf(b->cx->arena, "__Unnamed_%s___Anonymous_field%u", i ? "struct" : "union", number);
        if (dcl_lookup(b->cx, type, sv_from_cstr(name), &found) && found.count == 1 && dcl_is_type(found.items[0]))
            return found.items[0];
    }
    return NULL;
}

/* The first letter that says what it is: `const` and the like are not always repeated for the field alone. */
static char letter(const char *code) {
    while (*code && strchr("rnNoORVA", *code)) code++;
    return *code;
}

typedef struct Walk {
    Bridge *b;
    RtNode *n;
    const Placed *fields;
    uint32_t count, next, number;  /* the next field, and the number of the next part */
    Part *parts;
} Walk;

static void add_part(Walk *w, Part p) {
    w->parts[w->n->part_count++] = p;
    w->number++;
}

/* Vectors have no letter in an encoding: only the header says that there is one. */
static void add_vectors(Walk *w) {
    for (; w->next < w->count && !w->fields[w->next].bits && !*w->fields[w->next].code; w->next++)
        add_part(w, (Part){.kind = PART_FIELD, .at = w->fields[w->next].offset, .field = w->fields[w->next].field});
}

static bool add_bits(Walk *w, const char **at) {
    if (w->next == w->count || !w->fields[w->next].bits) return false;
    const Placed *f = &w->fields[w->next++];
    char *end;
    const uint32_t behind = f->offset + (uint32_t)strtoul(*at + 1, &end, 10), first = f->offset / 8u;
    *at = end;
    add_part(w, (Part){.kind = PART_BITS, .at = first, .size = (behind + 7u) / 8u - first});
    return behind > f->offset && (w->next == w->count || first_bit(&w->fields[w->next]) >= behind);
}

/* Fields such as C atomics occupy bytes but have no Swift name. The header encodes their widths as bits.
 * Collect a run before a visible field. Its offset bounds the run, including any alignment padding. */
static bool add_gap(Walk *w, const char **at) {
    const uint32_t limit = w->fields[w->next].offset;
    uint32_t bytes = 0;
    do {
        char *end;
        const unsigned long bits = strtoul(*at + 1, &end, 10);
        if (!bits || bits % 8 || bits / 8 > limit - bytes) return false;
        bytes += (uint32_t)(bits / 8);
        *at = end;
        w->number++;
    } while (**at == 'b');
    w->parts[w->n->part_count++] = (Part){.kind = PART_GAP, .at = limit, .size = bytes};
    return true;
}

static bool add_unnamed(Walk *w, const Dcl *type) {
    const SdkForeign *c = dcl_foreign(w->b->cx, type);
    if (!c || !c->size || w->next == w->count) return false;
    const uint32_t at = first_bit(&w->fields[w->next]) / 8u;
    while (w->next < w->count && first_bit(&w->fields[w->next]) / 8u < at + c->size) w->next++;
    add_part(w, (Part){.kind = PART_UNNAMED, .at = at, .type = type_of(w->b, w->n, dcl_self_type(w->b->cx, type))});
    return true;
}

/* The fields are compared with the encoding of the struct, which leaves nothing out. Trailing fixed-size C arrays
 * (which Swift drops when too large to import) or bitfields leave the rest of the struct opaque. */
static bool walk_parts(Walk *w, const char *at) {
    add_vectors(w);
    while (*at != '}') {
        const Dcl *unnamed = *at == '(' || *at == '{' ? unnamed_type(w->b, w->n->dcl, w->number) : NULL;
        if (*at == 'b') {
            if (w->next == w->count) {
                char *end;
                (void)strtoul(at + 1, &end, 10);
                if (end == at + 1) return false;
                w->n->opaque_tail = true;
                at = end;
                continue;
            }
            if (w->fields[w->next].bits ? !add_bits(w, &at) : !add_gap(w, &at)) return false;
        } else if (unnamed) {
            if (!add_unnamed(w, unnamed)) return false;
            at = after_code(at);
        } else if (w->next == w->count && *at == '[') {
            w->n->opaque_tail = true;
            at = after_code(at);
        } else {
            const Placed *f = &w->fields[w->next];
            if (w->next == w->count || f->bits || letter(f->code) != letter(at)) return false;
            add_part(w, (Part){.kind = PART_FIELD, .at = f->offset, .field = f->field});
            w->next++;
            at = after_code(at);
        }
        if (!at) return false;
        add_vectors(w);
    }
    return w->next == w->count;
}

static bool find_parts(Bridge *b, RtNode *n, const char *code, const Placed *fields, uint32_t count) {
    Walk w = {.b = b, .n = n, .fields = fields, .count = count};
    const char *at = code && *code == '{' ? strchr(code, '=') : NULL;
    /* At most one run of hidden bytes before each visible field, and one after the last. */
    const size_t gaps = at && strchr(at, 'b') ? count : 0;
    w.parts = ONE_NEW_N(b->arena, Part, count + gaps + 2u);
    n->parts = w.parts;
    n->part_count = 0;
    n->opaque_tail = false;
    if (at) return walk_parts(&w, at + 1);
    if (code && *code) return false;
    add_vectors(&w);                                /* a header that was read without the image */
    return w.next == count;
}

static bool placed_fields(OneCx *cx, Placed *out, uint32_t *count, DclList members, bool *has_shared) {
    if (has_shared) *has_shared = false;
    for (uint32_t i = 0; i < members.count; i++) {
        const Dcl *d = members.items[i];
        const SdkForeign *f = d->kind == DCL_VAR && !(d->flags & DCL_F_STATIC) ? dcl_foreign(cx, d) : NULL;
        DclStorage storage;
        if (d->kind != DCL_VAR || (d->flags & DCL_F_STATIC)) continue;
        if (!dcl_storage(cx, d, &storage)) return false;
        const bool bits = f && f->kind == SDK_FOREIGN_FIELD && (f->flags & SDK_FOREIGN_BITFIELD);
        if (!storage.stored && !storage.maybe_stored) continue;
        if (!f) return false;
        if (storage.maybe_stored && !bits) {
            if (f->kind != SDK_FOREIGN_FIELD || !has_shared) return false;
            *has_shared = true;
            continue;
        }
        out[*count] = (Placed){d, f->encoding ? f->encoding : "", f->offset, i, bits};
        ++*count;
    }
    return true;
}

/* The library says of some headers only what the fields are, not their order. */
static void fill_c_fields(Bridge *b, RtNode *n, RtDecl *r, const SdkForeign *c) {
    DclList members;
    uint32_t count = 0, stored = 0;
    Placed *placed = NULL;
    bool has_shared = false;
    bool ok = dcl_members(b->cx, n->dcl, &members);
    if (ok) {
        placed = ONE_NEW_N(b->cx->arena, Placed, members.count + 1u);
        ok = placed_fields(b->cx, placed, &count, members, &has_shared);
        if (!ok) because(b, "where the fields of '%s' are, is not known", dcl_full_name(b->cx, n->dcl));
    }
    if (ok && has_shared) {
        /* A C struct with promoted anonymous-union fields has opaque overlapping bytes, sized by the header. */
        if (!c->size || !c->align) {
            because(b, "where the fields of '%s' are, is not known", dcl_full_name(b->cx, n->dcl));
            kill(b, n);
            return;
        }
        r->layout = (RtKnownLayout){.known = true, .size = c->size, .align = c->align, .pod = true,
                                    .bitwise_takable = true, .c_record = true};
        return;
    }
    if (count) qsort(placed, count, sizeof *placed, by_offset);
    if (ok && !find_parts(b, n, c->encoding, placed, count)) {
        because(b, "'%s' has a part that Swift does not see", dcl_full_name(b->cx, n->dcl));
        ok = false;
    }
    if (!ok) {
        kill(b, n);
        return;
    }
    const Dcl **sorted = ONE_NEW_N(b->arena, const Dcl *, count + 1u);
    uint32_t *offsets = ONE_NEW_N(b->arena, uint32_t, count + 1u);
    for (uint32_t i = 0, k = 0; i < n->part_count; i++) {
        if (n->parts[i].kind != PART_FIELD) continue;
        while (placed[k].bits || placed[k].offset != n->parts[i].at) k++;
        sorted[stored] = placed[k++].field;
        offsets[stored++] = n->parts[i].at;
    }
    fill_these(b, n, r, (DclList){sorted, stored});
    r->layout = (RtKnownLayout){.c_record = true, .offsets = offsets};
}

static void fill_c_type(Bridge *b, RtNode *n, RtDecl *r, const SdkForeign *c) {
    switch (c->kind) {
    case SDK_FOREIGN_NEWTYPE: fill_newtype(b, n, r); return;
    case SDK_FOREIGN_STRUCT:
    case SDK_FOREIGN_TYPEDEF:
        if (n->dcl->kind != DCL_STRUCT) break;
        fill_c_fields(b, n, r, c);     /* settle_c_struct adds the size */
        return;
    case SDK_FOREIGN_ERROR_ENUM:
        /* the struct is made around an NSError; the codes are a C enum */
        if (n->dcl->kind == DCL_STRUCT) {
            one_reference(r);
            one_field(b, r, "_nsError", objc_class(b, "NSError"), false);
            return;
        }
        count_values(b, n, r);
        break;
    case SDK_FOREIGN_ENUM: count_values(b, n, r); break;
    case SDK_FOREIGN_OPTION_SET: {
        const Ty *raw = raw_value(b, n);
        if (ty_known(raw)) one_field(b, r, "rawValue", type_of(b, n, raw), false);
        else kill(b, n);
        break;
    }
    case SDK_FOREIGN_UNION: break;
    default: kill(b, n); return;
    }
    /* any bits can be in it, so none are left for other uses */
    const bool in_union = c->kind == SDK_FOREIGN_UNION;
    r->layout = (RtKnownLayout){.known = true, .size = c->size, .align = c->align, .pod = true, .bitwise_takable = true,
                                .c_record = in_union, .offsets = in_union ? ONE_NEW(b->arena, uint32_t) : NULL};
    if (!c->size || !c->align) kill(b, n);
}

static void settle_c_struct(Bridge *b, RtNode *n);

static void settle_c_structs_in(Bridge *b, const RtType *t) {
    if (!t) return;
    for (size_t i = 0; t->kind == RT_TY_TUPLE && i < t->nelems; i++) settle_c_structs_in(b, t->elems[i].type);
    if (t->kind != RT_TY_NOMINAL || t->decl->origin != RT_ORIGIN_C || t->decl->layout.known) return;
    RtNode *whole = ((const DeclRecord *)t->decl)->whole;
    if (whole) settle_c_struct(b, whole);
}

/* What follows the bytes up to `end`: a gap is as small as the alignment asks for, which `#pragma pack` lowers for all
 * fields to that of the struct. */
static bool follows(const RtKnownLayout *all, uint32_t at, uint32_t end, const RtLayout *f) {
    const uint32_t align = f->align < all->align ? f->align : all->align;
    return f->fixed && at == (end + align - 1u) / align * align && at <= all->size && f->size <= all->size - at;
}

static bool add_typed(RtKnownLayout *all, uint8_t *spare, uint32_t at, const RtLayout *f) {
    if (f->size) memcpy(spare + at, f->spare, f->size);
    all->pod &= f->pod;
    all->bitwise_takable &= f->bitwise_takable;
    if (f->xi > all->xi) {
        all->xi = f->xi;
        all->xi_offset = at + f->xi_offset;
        all->xi_type = f->xi_type;
    }
    return !f->xi_tables && !f->xi_first;
}

/* The bit patterns that a C struct never has are those of its fields, and the bytes between and behind them. */
static bool add_parts(RtEmit *e, RtNode *n, RtKnownLayout *all, uint8_t *spare) {
    const RtDecl *r = n->record;
    uint32_t end = 0;
    size_t field = 0;
    for (uint32_t i = 0; i < n->part_count; i++) {
        Part *p = &n->parts[i];
        if (p->kind == PART_GAP) {
            if (p->at < end || p->size > p->at - end) return false;
            *p = (Part){.kind = PART_BITS, .at = end, .size = p->at - end};
        }
        if (p->kind == PART_BITS) {
            if (p->at > all->size || p->size > all->size - p->at) return false;
            memset(spare + p->at, 0, p->size);
            end = p->at + p->size;
            continue;
        }
        const RtLayout *l = p->kind == PART_FIELD ? rt_field_layout(e, r, field++) : p->type ? rt_layout(e, p->type, NULL) : NULL;
        if (!l || !follows(all, p->at, end, l) || !add_typed(all, spare, p->at, l)) return false;
        if (p->kind == PART_UNNAMED && !l->pod) return false;
        end = p->at + l->size;
    }
    if (n->opaque_tail) {
        if (end > all->size) return false;
        if (end < all->size) n->parts[n->part_count++] = (Part){.kind = PART_BITS, .at = end, .size = all->size - end};
        memset(spare, 0, all->size);
        all->xi = 0;
        all->xi_offset = 0;
        all->xi_type = NULL;
        return true;
    }
    return all->size == (end + all->align - 1u) / all->align * all->align;
}

/* A C struct is laid out by the header, which includes the bytes at its end. */
static void settle_c_struct(Bridge *b, RtNode *n) {
    RtDecl *r = n->record;
    const SdkForeign *c = dcl_foreign(b->cx, n->dcl);
    if (n->dead || !c || r->layout.known || r->kind != RT_DECL_STRUCT || c->kind == SDK_FOREIGN_NEWTYPE) return;
    for (size_t i = 0; i < r->nfields; i++) settle_c_structs_in(b, r->fields[i].type);
    for (uint32_t i = 0; i < n->part_count; i++) settle_c_structs_in(b, n->parts[i].type);
    if (n->dead) return;
    RtEmit *e = &b->table->layouts;
    uint8_t *spare = ONE_NEW_N(b->arena, uint8_t, c->size + 1u);
    memset(spare, 0xFF, c->size);
    RtKnownLayout all = {.known = true, .size = c->size, .align = c->align, .pod = true, .bitwise_takable = true,
                         .spare = spare, .c_record = true, .offsets = r->layout.offsets};
    sym_rt_members(b->cx, e);
    b->table->asking = b;
    b->table->settling = n;
    const bool known = c->align && add_parts(e, n, &all, spare) && !n->dead;
    b->table->asking = NULL;
    b->table->settling = NULL;
    e->error = NULL;
    if (known) {
        r->layout = all;
    } else {
        because(b, "where the parts of '%s' are is not known", dcl_full_name(b->cx, n->dcl));
        kill(b, n);
    }
}

/* ---- Classes ---- */

static bool method_kind(const Dcl *f, RtMethodKind *out) {
    static const uint8_t kAccessors[DCL_ACC_COUNT] = {
        [DCL_GET] = RT_M_GETTER + 1, [DCL_SET] = RT_M_SETTER + 1, [DCL_MODIFY] = RT_M_MODIFY + 1, [DCL_READ] = RT_M_READ + 1};
    if (f->kind == DCL_FUNC) *out = RT_M_METHOD;
    else if (f->kind == DCL_INIT) *out = RT_M_INIT;
    else if (f->kind == DCL_ACCESSOR && kAccessors[f->acc]) *out = (RtMethodKind)(kAccessors[f->acc] - 1);
    else return false;
    return true;
}

static void fill_methods(Bridge *b, RtNode *n, RtDecl *r) {
    OneCx *cx = b->cx;
    const DclSlot *slots;
    uint32_t count;
    if (!dcl_vtable(cx, n->dcl, &slots, &count)) {
        kill(b, n);
        return;
    }
    RtMethod *out = ONE_NEW_N(b->arena, RtMethod, count + 1u);
    for (uint32_t i = 0; i < count; i++) {
        const DclSlot *s = &slots[i];
        const uint32_t flags = s->func->flags | sym_storage_of(s->func)->flags;
        TlFuncRef f = {.decl = s->func, .entry = s->func->kind != DCL_INIT ? TL_ENTRY_SELF
                                                 : s->allocating ? TL_ENTRY_ALLOC : TL_ENTRY_INIT};
        RtMethod *m = &out[i];
        m->instance = !(flags & DCL_F_STATIC);
        m->async = (flags & DCL_F_ASYNC) != 0;
        m->dynamic = (flags & DCL_F_DYNAMIC) != 0;
        m->deleted = s->removed;
        m->access = seen_as(s->func);
        m->symbol = with_underscore(b, m->async ? sym_async_pointer(cx, sym_func(cx, f)) : sym_func(cx, f));
        m->descriptor = with_underscore(b, sym_method_descriptor(cx, s->base, s->allocating));
        if (!s->new_slot) m->introduced_by = decl_of(b, n, s->owner, false);
        if (!method_kind(s->func, &m->kind) || !m->descriptor || (!m->symbol && !s->removed)) kill(b, n);
    }
    r->methods = out;
    r->nmethods = count;
}

/* Of a class in a library, its superclass and name are all that code here may rely on. One of another module of this build
 * is laid out here as well, for the classes that inherit from it. */
static void fill_class(Bridge *b, RtNode *n, RtDecl *r) {
    const bool ours = r->origin == RT_ORIGIN_FILE || r->origin == RT_ORIGIN_MODULE;
    if (!ours && (r->resilient || !dcl_built_here(n->dcl))) return;
    fill_fields(b, n, r);
    fill_methods(b, n, r);
    const Ty *up;
    if (dcl_superclass(b->cx, n->dcl, &up) && up) (void)decl_of(b, n, ty_decl(up), true);
    if (!ours) return;
    TlFuncRef end = {.decl = n->dcl, .entry = TL_ENTRY_DEALLOC};
    DclList found;
    if (!dcl_members(b->cx, n->dcl, &found)) kill(b, n);
    for (uint32_t i = 0; !n->dead && i < found.count; i++)
        if (found.items[i]->kind == DCL_DEINIT) end.decl = found.items[i];
    /* a class without a deinit has the standard one under its own name */
    if (end.decl == n->dcl) return;
    r->deinit_symbol = with_underscore(b, sym_func(b->cx, end));
    if (!r->deinit_symbol) kill(b, n);
}

/* ---- Protocols ---- */

static bool is_self(const Ty *t) { return ty_is(t, TY_PARAM) && !t->as.param.depth && !t->as.param.index; }

static void fill_assoc_names(Bridge *b, RtNode *n, RtDecl *r) {
    DclList members;
    if (!dcl_members(b->cx, n->dcl, &members)) {
        kill(b, n);
        return;
    }
    const char **names = ONE_NEW_N(b->arena, const char *, members.count + 1u);
    for (uint32_t i = 0; i < members.count; i++) {
        const Dcl *m = members.items[i], *before;
        if (m->kind != DCL_ASSOC) continue;
        if (!dcl_overridden(b->cx, m, &before)) {
            because_of(b, m);
            kill(b, n);
        } else if (!before) {
            names[r->nassoc++] = text(b, m->name);       /* else the inherited one is meant */
        }
    }
    r->assoc_names = names;
}

static void fill_protocol(Bridge *b, RtNode *n, RtDecl *r) {
    OneCx *cx = b->cx;
    const Dcl *d = n->dcl;
    r->class_bound = (d->flags & DCL_F_CLASS_BOUND) != 0;
    r->is_error = dcl_is_known(cx, d, DCL_K_ERROR);
    r->is_marker = (d->flags & DCL_F_MARKER) != 0;
    r->resilient &= !r->is_marker;
    r->nassoc = 0;
    if (r->origin == RT_ORIGIN_OBJC) r->class_bound = true;
    else fill_assoc_names(b, n, r);
    const GenSig *sig = dcl_req_sig(cx, d);
    if (!sig) {
        kill(b, n);
        return;
    }
    const RtDecl **up = ONE_NEW_N(b->arena, const RtDecl *, sig->req_count + 1u);
    RtRequirement *reqs = ONE_NEW_N(b->arena, RtRequirement, sig->req_count + 1u);
    r->ninherited = r->sig.nreqs = 0;
    for (uint32_t i = 0; i < sig->req_count; i++) {
        const GenReq *q = &sig->reqs[i];
        if (!is_self(q->subject) || q->kind == GEN_SUPERCLASS || q->kind == GEN_SAME_TYPE)
            reqs[r->sig.nreqs++] = req_of(b, n, q, NULL);
        else if (q->kind == GEN_CONFORMS) up[r->ninherited++] = decl_of(b, n, q->proto, true);
        else if (q->kind == GEN_ANY_OBJECT) r->class_bound = true;
        else if (q->kind != GEN_INVERSE) kill(b, n);
        /* Self can acquire a class bound through equality with an associated type. */
        if (is_self(q->subject)) r->class_bound |= q->kind == GEN_SUPERCLASS ||
            (q->kind == GEN_SAME_TYPE && ty_is_class(cx, q->subject, sig));
    }
    if (sig->param_count) {
        r->not_copyable = sig->params[0].not_copyable;
        r->not_escapable = sig->params[0].not_escapable;
    }
    r->inherited = up;
    r->sig.reqs = reqs;
}

/* ---- Owners of opaque results ---- */

static void fill_opaque(Bridge *b, RtNode *n, RtDecl *r) {
    OneCx *cx = b->cx;
    const Dcl *d = n->dcl;
    uint32_t count = dcl_opaque_count(cx, d), depth = (uint32_t)r->sig.ndepths;
    const GenSig *sig = count ? dcl_opaque_sig(cx, d) : NULL;
    if (!count) return;
    if (!sig) {
        kill(b, n);
        return;
    }
    const RtType **under = ONE_NEW_N(b->arena, const RtType *, count);
    for (uint32_t i = 0; i < count; i++) {
        const Ty *t = dcl_opaque_underlying(cx, d, i);
        if (t && ty_known(t)) under[i] = type_of(b, n, t);
        else if (t && r->origin == RT_ORIGIN_FILE) kill(b, n);  /* elsewhere it is not known, and nobody needs it */
    }
    ReqVec reqs = {0};
    for (uint32_t i = 0; i < sig->req_count; i++)
        if (ty_is(root_of(sig->reqs[i].subject), TY_PARAM) && root_of(sig->reqs[i].subject)->as.param.depth >= depth)
            *push_req(b, &reqs) = req_of(b, n, &sig->reqs[i], NULL);
    r->opaque_underlying = under;
    r->nopaque = count;
    r->opaque_reqs = reqs.items;
    r->nopaque_reqs = reqs.count;
}

static void fill_function(Bridge *b, RtNode *n, RtDecl *r) {
    const Dcl *d = n->dcl;
    r->type = type_of(b, n, dcl_type(b->cx, d));
    r->is_static = (d->flags & DCL_F_STATIC) != 0;
    r->is_mutating = (d->flags & DCL_F_MUTATING) != 0;
    if (d->kind != DCL_VAR) {
        const DclParam *params;
        uint32_t count;
        if (!dcl_params(b->cx, d, &params, &count)) {
            kill(b, n);
            return;
        }
        const char **labels = ONE_NEW_N(b->arena, const char *, count + 1u);
        for (uint32_t i = 0; i < count; i++) labels[i] = label_of(b, params[i].label);
        r->labels = labels;
        r->nlabels = count;
    }
    fill_opaque(b, n, r);
}

/* Its fields may need nothing when a value goes away, but the deinit runs. */
static void fill_deinit(Bridge *b, RtNode *n, RtDecl *r) {
    DclList members;
    if (!dcl_members(b->cx, n->dcl, &members)) {
        because(b, "whether '%s' has a deinit is not known", dcl_full_name(b->cx, n->dcl));
        kill(b, n);
        return;
    }
    for (uint32_t i = 0; i < members.count; i++) r->has_deinit |= members.items[i]->kind == DCL_DEINIT;
}

/* ---- Everything together ---- */

/* An external struct whose storage uses Builtin.FixedArray has its layout computed by the runtime. */
static bool has_fixed_array_field(OneCx *cx, const Dcl *d) {
    DclList fields;
    if (!dcl_fields(cx, d, &fields)) return false;
    for (uint32_t i = 0; i < fields.count; i++) {
        const Ty *t = dcl_type(cx, fields.items[i]);
        if (ty_is(t, TY_BUILTIN) && sv_eq_cstr(t->as.builtin, "FixedArray")) return true;
    }
    return false;
}

static void fill_whole(Bridge *b, RtNode *n) {
    const Dcl *d = n->dcl;
    RtDecl *r = n->record;
    switch (d->kind) {
    case DCL_STRUCT:
    case DCL_ENUM: {
        const SdkForeign *c = dcl_foreign(b->cx, d);
        if (r->not_copyable && !c && !(d->flags & DCL_F_RESILIENT)) fill_deinit(b, n, r);
        if (d->flags & DCL_F_RAW_LAYOUT) {
            fill_raw_memory(b, n, r);
        } else if (c) {
            fill_c_type(b, n, r, c);
        } else if (d->flags & DCL_F_RESILIENT) {
            return;
        } else if (d->kind == DCL_STRUCT && r->origin == RT_ORIGIN_EXTERNAL && has_fixed_array_field(b->cx, d)) {
            r->resilient = true;
            return;
        } else if (d->kind == DCL_ENUM) {
            fill_cases(b, n, r);
        } else {
            fill_fields(b, n, r);
            if (!n->dead) fill_alignment(b, n, r);
        }
        return;
    }
    case DCL_CLASS:
    case DCL_ACTOR: fill_class(b, n, r); return;
    case DCL_PROTOCOL: fill_protocol(b, n, r); return;
    case DCL_FUNC: case DCL_VAR: case DCL_SUBSCRIPT: fill_function(b, n, r); return;
    default: return;               /* a context has nothing else */
    }
}

/* Fills what was mentioned, until nothing new comes up. Then the dead are forgotten: they may be known later. */
static void fill_made(Bridge *b) {
    while (b->filled < b->made.count) {
        RtNode *n = b->made.items[b->filled++];
        if (!n->dcl || n->dead) continue;
        if (n->whole) fill_whole(b, n);
        else fill_name(b, n);
    }
}

static bool finish(Bridge *b, const RtNode *asked) {
    b->open = NULL;
    b->open_count = 0;
    fill_made(b);
    for (uint32_t i = 0; i < b->made.count; i++)
        if (b->made.items[i]->whole) settle_c_struct(b, b->made.items[i]);
    for (uint32_t i = 0; i < b->made.count; i++) {
        RtNode *n = b->made.items[i];
        if (n->dead) sym_map_put(b->arena, &b->table->nodes, n->key, NULL);
        n->done = true;
        n->users = (NodeVec){0};
    }
    return !asked->dead;
}

const char *sym_rt_why(OneCx *cx) {
    const char *why = bridge_table(cx)->why;
    return why ? why : "not known";
}

const Dcl *sym_rt_source(OneCx *cx, const RtDecl *d) { return source_of(cx, d); }

const RtType *sym_rt_type(OneCx *cx, const Ty *t, const GenSig *sig, const Ty *const *open, uint32_t open_count) {
    Bridge b = begin(cx, sig, open, open_count);
    RtNode asked = {0};
    const RtType *r = type_of(&b, &asked, t);
    return finish(&b, &asked) ? r : NULL;
}

bool sym_c_bytes(OneCx *cx, const Dcl *type, const SymBytes **out, uint32_t *count) {
    const SdkForeign *c = dcl_foreign(cx, type);
    const RtDecl *r = c && c->kind == SDK_FOREIGN_STRUCT ? sym_rt_decl(cx, type) : NULL;
    const RtNode *n = r ? ((const DeclRecord *)r)->whole : NULL;
    bool special = false;
    if (!n || n->dead || !r->layout.known) return false;
    SymBytes *all = ONE_NEW_N(cx->arena, SymBytes, n->part_count + 1u);
    for (uint32_t i = 0; i < n->part_count; i++) {
        const Part *p = &n->parts[i];
        const Dcl *unnamed = NULL;
        uint32_t size = p->size;
        if (p->kind == PART_UNNAMED) {
            if (!p->type || p->type->kind != RT_TY_NOMINAL) return false;
            unnamed = source_of(cx, p->type->decl);
            if (!unnamed) return false;
            const SdkForeign *uf = dcl_foreign(cx, unnamed);
            if (uf && uf->size) size = uf->size;
            special = true;
        }
        special |= p->kind == PART_BITS;
        all[i] = (SymBytes){p->at, size, p->field, unnamed};
    }
    *out = all;
    *count = n->part_count;
    return special;
}

bool sym_has_shape(const Ty *t) {
    while (ty_is(t, TY_EXIST_META)) t = t->as.inner;
    return ty_is(t, TY_EXIST) && t->as.exist.req_count;
}

/* The shape does not say what the arguments are, so it is asked for with () in place of each. */
static const Ty *without_arguments(OneCx *cx, const Ty *t) {
    if (t->kind == TY_EXIST_META) return ty_metatype(cx, without_arguments(cx, t->as.inner));
    const uint32_t reqs = t->as.exist.req_count;
    const Ty *up = t->as.exist.superclass, *nothing = ty_void(cx);
    if (up && up->as.nominal.arg_count) {
        const Ty **args = ONE_NEW_N(cx->scratch, const Ty *, up->as.nominal.arg_count);
        for (uint32_t i = 0; i < up->as.nominal.arg_count; i++) args[i] = nothing;
        up = ty_nominal(cx, up->as.nominal.decl, args, up->as.nominal.arg_count);
    }
    GenReq *list = ONE_NEW_N(cx->scratch, GenReq, reqs);
    for (uint32_t i = 0; i < reqs; i++) {
        list[i] = t->as.exist.reqs[i];
        list[i].type = nothing;
    }
    return ty_exist(cx, t->as.exist.protos, t->as.exist.proto_count, up, t->as.exist.any_object, list, reqs);
}

bool sym_rt_shape(OneCx *cx, RtEmit *e, const Ty *t, SymShape *out) {
    const RtType *plain = sym_rt_type(cx, without_arguments(cx, t), NULL, NULL, 0);
    const RtShape *shape = plain ? rt_shape(e, plain) : NULL;
    if (!shape) return false;
    while (t->kind == TY_EXIST_META) t = t->as.inner, plain = plain->result;
    const Ty *up = t->as.exist.superclass;
    const uint32_t first = up ? up->as.nominal.arg_count : 0, count = first + t->as.exist.req_count;
    const Ty **args = ONE_NEW_N(cx->arena, const Ty *, count);
    for (uint32_t i = 0; i < first; i++) args[i] = up->as.nominal.args[i];
    for (uint32_t i = first; i < count; i++)
        args[first + (plain->places ? plain->places[i - first] : i - first)] = t->as.exist.reqs[i - first].type;
    *out = (SymShape){.symbol = shape->symbol, .shared = shape->shared, .args = args, .count = count};
    return true;
}

const RtDecl *sym_rt_decl(OneCx *cx, const Dcl *d) {
    if (!d) return NULL;
    if (d->kind == DCL_MODULE) {
        const char *name = dcl_module_abi_name(cx, d);
        Bridge b = begin(cx, NULL, NULL, 0);
        return name ? module_named(&b, name) : NULL;
    }
    Bridge b = begin(cx, NULL, NULL, 0);
    RtNode asked = {0};
    const RtDecl *r = decl_of(&b, &asked, d, true);
    return finish(&b, &asked) ? r : NULL;
}

/* `filled`: the entries of the table that a class further down has taken; NULL: only one class writes entries. */
static bool fill_thunks(OneCx *cx, RtEmit *e, const Dcl *cls, const RtDecl *r, bool *filled, SrcLoc loc) {
    const DclSlot *slots;
    uint32_t count, offset;
    const RtDecl *owner;
    if (!dcl_vtable(cx, cls, &slots, &count) || count != r->nmethods) return false;
    RtMethod *methods = (RtMethod *)(uintptr_t)r->methods;       /* fill_methods made them */
    for (uint32_t i = 0; i < count; i++) {
        const DclSlot *s = &slots[i];
        if (methods[i].dynamic) continue;
        if (filled) {
            if (!rt_vtable_entry(e, r, i, &owner, &offset)) return false;
            bool *entry = &filled[offset / 8u];
            if (*entry) continue;
            *entry = true;
        }
        if (s->new_slot || s->removed) continue;
        const TlEntry kind = s->allocating ? TL_ENTRY_ALLOC : TL_ENTRY_SELF;
        const IrSig *own = tl_sig_of(cx, (TlFuncRef){.decl = s->func, .entry = kind});
        const IrSig *asked = tl_sig_of(cx, (TlFuncRef){.decl = s->func, .base = s->base, .entry = TL_ENTRY_VTABLE_THUNK});
        if (!own || !asked) return false;
        if (tl_same_abi(cx, own, asked)) continue;
        const char *name = rq_vtable_thunk(cx, s->func, s->base, loc);
        if (name && methods[i].async) name = sym_async_pointer(cx, name);
        if (!name) return false;
        methods[i].thunk = one_printf(cx->arena, "_%s", name);
    }
    return true;
}

bool sym_rt_thunks(OneCx *cx, RtEmit *e, const Dcl *cls, SrcLoc loc) {
    const RtDecl *r = sym_rt_decl(cx, cls);
    const RtClassMembers *members = r ? rt_class_members(e, r) : NULL;
    if (!members) return false;
    const bool alone = r->sig.ndepths > 0 || !members->fixed;   /* the runtime copies the entries of its superclass */
    bool *filled = alone ? NULL : ONE_NEW_N(cx->arena, bool, members->end / 8u + 1u);
    for (const Ty *up = NULL; cls; cls = up && !alone ? ty_decl(up) : NULL) {
        if (!(r = sym_rt_decl(cx, cls))) return false;
        if (r->origin != RT_ORIGIN_FILE && r->origin != RT_ORIGIN_MODULE) return true;
        if (!fill_thunks(cx, e, cls, r, filled, loc) || !dcl_superclass(cx, cls, &up)) return false;
    }
    return true;
}

/* The same signature with the same open types is the same record: rt_layout remembers by its address. */
const RtGenericSig *sym_rt_sig(OneCx *cx, const GenSig *sig, const Ty *const *open, uint32_t open_count) {
    Bridge b = begin(cx, sig, open, open_count);
    RtNode asked = {0};
    if (!open_count) {
        const RtGenericSig *r = sig_of(&b, &asked, sig);
        return finish(&b, &asked) ? r : NULL;
    }
    const void *at = sig;
    RtNode *n = NULL;
    for (uint32_t i = 0; i < open_count; i++) {
        SymKey key = sym_key(at, open[i], cx->file, TAG_SIG_OPEN);
        n = (RtNode *)(uintptr_t)sym_map_get(&b.table->nodes, key);
        if (!n) {
            n = ONE_NEW(b.arena, RtNode);
            n->key = key;
            sym_map_put(b.arena, &b.table->nodes, key, n);
        }
        at = n;
    }
    if (n->record) return n->record;
    RtGenericSig *made = ONE_NEW(b.arena, RtGenericSig);
    fill_open_sig(&b, &asked, sig, made);
    if (!finish(&b, &asked)) return NULL;
    return n->record = made;
}
