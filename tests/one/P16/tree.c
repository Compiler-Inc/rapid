/*
 * tree.c: see tree.h.
 */
#include "tree.h"

#include <stdlib.h>

/* ---- Reading ---- */

static SymMap g_kinds, g_packs;      /* names of node kinds; pack parameters of the symbol at hand */

void tree_reset(void) {
    g_kinds = g_packs = (SymMap){0};
    mk_reset();
}

static const char *kind_name(Arena *arena, const char *s, uint32_t len) {
    SymKey key = {s, NULL, len, 0, true};
    const char *known = sym_map_get(&g_kinds, key);
    if (known) return known;
    known = arena_copy_bytes(arena, s, len + 1u);
    ((char *)(uintptr_t)known)[len] = '\0';
    key.a = known;
    sym_map_put(arena, &g_kinds, key, known);
    return known;
}

/* `two words`: the name that the declaration has. In symbols it has backticks, and spaces that do not break. */
static char *raw_name(char *text) {
    char *to = text;
    for (const char *s = text + 1; *s && !(s[0] == '`' && !s[1]); s++) {
        if (strncmp(s, "\u00A0", 2) == 0) *to++ = ' ', s++;
        else *to++ = *s;
    }
    *to = '\0';
    return text;
}

static Node *read_line(Arena *arena, char *line, uint32_t *depth) {
    uint32_t spaces = 0;
    while (line[spaces] == ' ') spaces++;
    if (strncmp(line + spaces, "kind=", 5) != 0) return NULL;
    *depth = spaces / 2u;
    Node *n = ONE_NEW(arena, Node);
    char *kind = line + spaces + 5, *end = strchr(kind, ',');
    uint32_t len = (uint32_t)(end ? (size_t)(end - kind) : strlen(kind));
    n->kind = kind_name(arena, kind, len);
    if (end && strncmp(end, ", text=\"", 8) == 0) {
        char *text = end + 8, *quote = strrchr(text, '"');
        if (quote) *quote = '\0';
        n->text = text[0] == '`' ? raw_name(text) : text;
    } else if (end && strncmp(end, ", index=", 8) == 0) {
        n->index = (int64_t)strtoull(end + 8, NULL, 10);        /* negative ones are printed without a sign */
    }
    return n;
}

void tree_read(Arena *arena, char *text, Syms *out) {
    ONE_VEC(Node *) last = {0};         /* the last node at each depth */
    for (char *line = text, *next; line && *line; line = next) {
        next = strchr(line, '\n');
        if (next) *next++ = '\0';
        if (strncmp(line, "Demangling for ", 15) == 0) {
            *ONE_PUSH(arena, &out->v) = (Sym){line + 15, NULL};
            last.count = 0;
            continue;
        }
        uint32_t depth;
        Node *n = read_line(arena, line, &depth);
        if (!n || !out->v.count) continue;
        if (!depth) out->v.items[out->v.count - 1u].root = n;
        else if (depth <= last.count) {
            Node *parent = last.items[depth - 1u];
            Node *before = depth < last.count ? last.items[depth] : NULL;
            if (before) before->next = n;
            else parent->child = n;
        }
        while (last.count <= depth) *ONE_PUSH(arena, &last) = NULL;
        last.items[depth] = n;
        last.count = depth + 1u;
    }
}

const Node *kid(const Node *n, const char *kind) {
    for (const Node *k = n ? n->child : NULL; k; k = k->next)
        if (is(k, kind)) return k;
    return NULL;
}

const Node *nth(const Node *n, uint32_t i) {
    const Node *k = n ? n->child : NULL;
    while (k && i--) k = k->next;
    return k;
}

const Node *bare_node(const Node *n) {
    while (is(n, "Type")) n = n->child;
    return n;
}

void conv_show(OneText *out, const Node *n) {
    one_text(out, "(%s", n->kind);
    if (n->text) one_text(out, ":%s", n->text);
    else if (!n->child) one_text(out, "#%lld", (long long)n->index);
    for (const Node *k = n->child; k; k = k->next) conv_show(out, k);
    one_text(out, ")");
}

/* ---- Declarations of types ---- */

static bool is_nominal(const Node *n) {
    return is(n, "Structure") || is(n, "Enum") || is(n, "Class") || is(n, "Protocol") || is(n, "TypeAlias");
}
static bool is_bound(const Node *n) {
    return is(n, "BoundGenericStructure") || is(n, "BoundGenericEnum") || is(n, "BoundGenericClass");
}

static uint32_t nesting(const Node *type) {
    uint32_t n = 0;
    for (type = bare_node(type); is_nominal(type) || is(type, "Extension"); )
        if (is(type, "Extension")) type = bare_node(nth(type, 1));
        else n++, type = bare_node(type->child);
    return n;
}

static bool only_inverses(const Node *sig) {
    for (const Node *k = sig->child; k; k = k->next)
        if (!is(k, "DependentGenericInverseConformanceRequirement") && !is(k, "DependentGenericParamCount")) return false;
    return true;
}

/* The same text for a type however its context is written: generic arguments do not count. */
static void put_key(OneText *out, const Node *n) {
    n = bare_node(n);
    if (!n) return;
    if (is_bound(n)) {
        put_key(out, n->child);
    } else if (is_nominal(n)) {
        one_text(out, "%s(", n->kind);
        put_key(out, n->child);
        conv_show(out, nth(n, 1));
        one_text(out, ")");
    } else if (is(n, "Extension")) {
        const Node *sig = nth(n, 2), *type = bare_node(nth(n, 1));
        const Node *home = type;
        while (home && home->child && !is(home, "Module")) home = bare_node(home->child);
        bool own = home && n->child->text && home->text && strcmp(home->text, n->child->text) == 0;
        /* a member of a type whose parameters need not be copyable */
        if (own && sig && !is(type, "Protocol") && only_inverses(sig)) {
            put_key(out, type);
            return;
        }
        one_text(out, "extension(%s ", n->child->text);
        put_key(out, type);
        if (sig) conv_show(out, sig);
        one_text(out, ")");
    } else {
        conv_show(out, n);
    }
}

typedef struct Hint {               /* what the symbols say about one type */
    uint32_t own_params;
    ONE_VEC(GenParam) params;       /* its own ones only; inverses count all depths */
    ONE_VEC(GenParam) all;
    uint32_t retro;                 /* number of conformance requirements that are at least there */
    bool inverse_home;              /* it is written as a member of a type whose parameters need not be copyable */
    bool type_home;                 /* it is also written without that: it is in the type */
    bool direct_member;             /* so is a member of it, which only one in an extension can be */
    bool demanding;                 /* a signature for it is not written in full: it has requirements of its own */
    uint32_t around_used;           /* the same for a nested type, in terms of the outermost parameters */
    bool around_demanding;
    const Node *whole;              /* the complete signature, which the symbol of a case has */
} Hint;

static Hint *hint_of(OneCx *cx, const Node *n) {
    OneText key = {.arena = cx->scratch};
    one_text(&key, "hint ");
    put_key(&key, n);
    Hint *h = (Hint *)(uintptr_t)mk_find(cx, key.items);
    if (!h) {
        h = ONE_NEW(cx->module->arena, Hint);
        mk_store(cx, key.items, h);
    }
    return h;
}

static void note_name(Conv *c, MkDcl *d, const Node *name) {
    Arena *a = c->cx->module->arena;
    if (is(name, "Identifier")) {
        d->d.name = sv_from_cstr(name->text);
    } else if (is(name, "PrivateDeclName")) {
        d->discriminator = name->child->text;
        if (nth(name, 1)) note_name(c, d, nth(name, 1));
    } else if (is(name, "LocalDeclName")) {
        d->local = true;
        d->local_index = (uint32_t)name->child->index;
        d->d.name = sv_from_cstr(nth(name, 1)->text);
    } else if (is(name, "InfixOperator") || is(name, "PrefixOperator") || is(name, "PostfixOperator")) {
        d->d.name = sv_from_cstr(name->text);
        AstDecl *ast = ONE_NEW(a, AstDecl);
        ast->kind = DECL_FUNC;
        ast->mods = is(name, "PrefixOperator") ? MOD_PREFIX : is(name, "PostfixOperator") ? MOD_POSTFIX : 0;
        d->d.ast = ast;
    } else {
        c->skip = name ? name->kind : "no name";
    }
}

static bool note_foreign(Conv *c, MkDcl *d, const Node *n) {
    const char *module = n->child->text;
    if (!is(n->child, "Module") || strncmp(module, "__C", 3) != 0) return false;
    const Node *name = nth(n, 1);
    d->foreign = true;
    d->c.kind = is(n, "Class") ? SDK_FOREIGN_OBJC_CLASS : is(n, "Protocol") ? SDK_FOREIGN_OBJC_PROTOCOL
              : is(n, "TypeAlias") ? SDK_FOREIGN_TYPEDEF : is(n, "Enum") ? SDK_FOREIGN_ENUM : SDK_FOREIGN_STRUCT;
    if (is(name, "RelatedEntityDeclName")) {
        d->c.kind = SDK_FOREIGN_ERROR_ENUM;
        name = nth(name, 1);
    }
    note_name(c, d, name);
    d->c.c_name = d->d.name.ptr;
    d->c.c_type = one_printf(c->cx->module->arena, "struct %s", d->c.c_name);
    d->c.size = d->c.align = 8;        /* some size, so that there is a record */
    return true;
}

static bool is_marker_name(const char *s) {
    static const char *const kNames[] = {"Sendable", "Copyable", "Escapable", "BitwiseCopyable", "SendableMetatype"};
    for (size_t i = 0; i < sizeof(kNames) / sizeof(*kNames); i++)
        if (strcmp(s, kNames[i]) == 0) return true;
    return false;
}

/* The signature of a type: that of the type around it and its own parameters. Requirements are not visible. */
static const GenSig *type_sig(Conv *c, const Node *n, const MkDcl *d) {
    Hint *h = hint_of(c->cx, n);
    if (h->whole) {
        const Node *whole = h->whole;
        h->whole = NULL;
        return conv_sig(c, whole, NULL, NULL);
    }
    const GenSig *outer = d->d.parent && d->d.parent->kind != DCL_MODULE ? mk(d->d.parent)->sig : NULL;
    if (!outer) {
        if (h->around_used > h->own_params) h->own_params = h->around_used;
        h->demanding |= h->around_demanding;
    }
    Arena *s = c->cx->scratch;
    uint32_t depths = outer ? outer->depth_count : 0u, have = outer ? outer->param_count : 0u;
    uint32_t *counts = ONE_NEW_N(s, uint32_t, depths + 1u), total = have + h->own_params;
    GenParam *params = ONE_NEW_N(s, GenParam, total + 1u);
    for (uint32_t i = 0; i < depths; i++) counts[i] = outer->depth_counts[i];
    for (uint32_t i = 0; i < have; i++) params[i] = outer->params[i];
    if (h->own_params) counts[depths++] = h->own_params;
    for (uint32_t i = 0; i < h->own_params && i < h->params.count; i++) params[have + i] = h->params.items[i];
    for (uint32_t i = 0; i < total && i < h->all.count; i++) {
        params[i].not_copyable = h->all.items[i].not_copyable;
        params[i].not_escapable = h->all.items[i].not_escapable;
    }
    ONE_VEC(GenReq) reqs = {0};
    for (uint32_t i = 0; outer && i < outer->req_count; i++) *ONE_PUSH(s, &reqs) = outer->reqs[i];
    if (h->demanding && total) *ONE_PUSH(s, &reqs) = (GenReq){GEN_ANY_OBJECT, ty_param(c->cx, 0, 0, false), NULL, NULL};
    const Dcl *any = &mk_dcl(c->cx, DCL_PROTOCOL, "?", dcl_this_module(c->cx))->d;
    for (uint32_t i = 0; i < h->retro && total; i++)
        *ONE_PUSH(s, &reqs) = (GenReq){GEN_CONFORMS, ty_param(c->cx, 0, 0, false), any, NULL};
    return mk_sig(c->cx, counts, depths, params, reqs.items, reqs.count);
}

static bool in_extension(const Hint *h) { return h->inverse_home && h->direct_member && !h->type_home; }

const Dcl *conv_nominal(Conv *c, const Node *n) {
    n = bare_node(n);
    if (is_bound(n)) return conv_nominal(c, n->child);
    if (!is_nominal(n)) {
        c->skip = n ? n->kind : "no type";
        return &mk_module(c->cx, "?")->d;
    }
    OneText key = {.arena = c->cx->scratch};
    one_text(&key, "decl ");
    put_key(&key, n);
    const MkDcl *known = mk_find(c->cx, key.items);
    if (known) return &known->d;
    DclKind kind = is(n, "Enum") ? DCL_ENUM : is(n, "Class") ? DCL_CLASS : is(n, "Protocol") ? DCL_PROTOCOL : DCL_STRUCT;
    MkDcl *d = mk_dcl(c->cx, kind, NULL, NULL);
    const Hint *h = hint_of(c->cx, n);
    bool around = is_nominal(bare_node(n->child)) && in_extension(hint_of(c->cx, n->child));
    c->in_extension = in_extension(h);
    d->d.parent = conv_context(c, n->child, !h->inverse_home && !around);
    if (!note_foreign(c, d, n)) {
        if (is(n, "TypeAlias")) c->skip = "TypeAlias";
        note_name(c, d, nth(n, 1));
    }
    if (kind == DCL_PROTOCOL) {
        GenParam self = {0};
        uint32_t one = 1;
        GenReq req = {GEN_CONFORMS, ty_param(c->cx, 0, 0, false), &d->d, NULL};
        d->sig = mk_sig(c->cx, &one, 1, &self, &req, 1);
        if (d->d.parent->kind == DCL_MODULE && strcmp(mk(d->d.parent)->abi_name, "Swift") == 0 &&
            is_marker_name(d->d.name.ptr))
            d->d.flags |= DCL_F_MARKER;
    } else {
        d->sig = type_sig(c, n, d);
    }
    if (c->skip) return &d->d;
    mk_store(c->cx, key.items, d);
    if (d->d.parent->kind == DCL_MODULE)
        mk_store(c->cx, one_printf(c->cx->scratch, "known %s.%s", mk(d->d.parent)->abi_name, d->d.name.ptr), d);
    return &d->d;
}

/* A type as the context of a member, where a type with parameters that need not be copyable is written like an extension:
 * without that, the member is in an extension that says nothing about them. */
static const Dcl *plain_context(Conv *c, const Dcl *type, bool innermost) {
    const GenSig *sig = mk(type)->sig;
    bool inverse = false;
    for (uint32_t i = 0; sig && i < sig->param_count; i++) inverse |= sig->params[i].not_copyable || sig->params[i].not_escapable;
    if (!inverse || !innermost) return type;
    const char *key = one_printf(c->cx->scratch, "plain extension %p", (const void *)type);
    MkDcl *e = mk(mk_find(c->cx, key));
    if (e) return &e->d;
    e = mk_dcl(c->cx, DCL_EXTENSION, NULL, dcl_module_of(type));
    e->nominal = type;
    GenParam *params = ONE_NEW_N(c->cx->scratch, GenParam, sig->param_count);
    for (uint32_t i = 0; i < sig->param_count; i++)
        params[i] = (GenParam){.is_pack = sig->params[i].is_pack, .is_value = sig->params[i].is_value};
    e->sig = mk_sig(c->cx, sig->depth_counts, sig->depth_count, params, sig->reqs, sig->req_count);
    mk_store(c->cx, key, e);
    return &e->d;
}

static const GenSig *without_inverses(OneCx *cx, const GenSig *sig) {
    if (!sig) return NULL;
    GenParam *params = ONE_NEW_N(cx->scratch, GenParam, sig->param_count);
    for (uint32_t i = 0; i < sig->param_count; i++)
        params[i] = (GenParam){.is_pack = sig->params[i].is_pack, .is_value = sig->params[i].is_value};
    return mk_sig(cx, sig->depth_counts, sig->depth_count, params, sig->reqs, sig->req_count);
}

static const Dcl *extension(Conv *c, const Node *n) {
    bool real = c->in_extension;
    c->in_extension = false;
    OneText key = {.arena = c->cx->scratch};
    one_text(&key, "decl ");
    put_key(&key, n);
    const MkDcl *known = mk_find(c->cx, key.items);
    if (known && known->d.kind == DCL_EXTENSION) return &known->d;
    const Dcl *type = conv_nominal(c, nth(n, 1));
    const Node *sig = nth(n, 2);
    const GenSig *type_params = without_inverses(c->cx, mk(type)->sig);
    const Node *home = bare_node(bare_node(nth(n, 1))->child);
    if (strncmp(strchr(key.items, ' ') + 1, "extension(", 10) != 0 && is(home, "Extension")) {
        /* said twice: this one is a real extension */
        one_text(&key, " extension");
        conv_show(&key, sig);
        known = mk_find(c->cx, key.items);
        if (known) return &known->d;
    } else if (strncmp(strchr(key.items, ' ') + 1, "extension(", 10) != 0) {
        /* a member of the type itself, or an extension that keeps only some of the inverses */
        if (!real && conv_sig(c, sig, type_params, NULL) == mk(type)->sig) return type;
        one_text(&key, " extension");
        conv_show(&key, sig);
        known = mk_find(c->cx, key.items);
        if (known) return &known->d;
    }
    if (!sig && type->kind != DCL_PROTOCOL && strcmp(mk(dcl_module_of(type))->abi_name, n->child->text) == 0)
        mk_moved(c->cx, mk(type));          /* else it would not be mentioned */
    MkDcl *e = mk_dcl(c->cx, DCL_EXTENSION, NULL, &mk_module(c->cx, n->child->text)->d);
    e->nominal = type;
    e->sig = sig ? conv_sig(c, sig, type_params, NULL) : type_params;
    if (!c->skip) mk_store(c->cx, key.items, e);
    return &e->d;
}

const Dcl *conv_context(Conv *c, const Node *n, bool innermost) {
    n = bare_node(n);
    if (is(n, "Module")) return &mk_module(c->cx, n->text)->d;
    if (is(n, "Extension")) return extension(c, n);
    if (is_nominal(n) || is_bound(n)) return plain_context(c, conv_nominal(c, n), innermost);
    if (is(n, "ExplicitClosure") || is(n, "ImplicitClosure")) {
        c->skip = "declaration inside a closure";
        return &mk_module(c->cx, "?")->d;
    }
    TlEntry entry;
    return conv_entity(c, n, &entry);
}

/* ---- Signatures ---- */

static int64_t deepest(const Node *n) {
    int64_t max = is(n, "DependentGenericParamType") ? n->child->index : -1;
    for (const Node *k = n ? n->child : NULL; k; k = k->next) {
        int64_t d = deepest(k);
        if (d > max) max = d;
    }
    return max;
}

static const Dcl *conv_protocol(Conv *c, const Node *n) { return conv_nominal(c, n); }

/* One requirement as it is written. False: it is about a parameter alone, see param_facts. */
static bool conv_req(Conv *c, const Node *n, GenReq *out) {
    *out = (GenReq){0};
    bool conforms = is(n, "DependentGenericConformanceRequirement"), same = is(n, "DependentGenericSameTypeRequirement");
    if (conforms || same) {
        const Node *object = bare_node(nth(n, 1));
        out->subject = conv_type(c, n->child);
        if (conforms && is(object, "Protocol")) {
            out->proto = conv_protocol(c, object);
        } else {
            out->kind = conforms ? GEN_SUPERCLASS : GEN_SAME_TYPE;
            out->type = conv_type(c, object);
        }
        return true;
    }
    if (is(n, "DependentGenericSameShapeRequirement")) {
        *out = (GenReq){GEN_SAME_SHAPE, conv_type(c, n->child), NULL, conv_type(c, nth(n, 1))};
        return true;
    }
    if (is(n, "DependentGenericLayoutRequirement")) {
        *out = (GenReq){GEN_ANY_OBJECT, conv_type(c, n->child), NULL, NULL};
        if (!nth(n, 1)->text || strcmp(nth(n, 1)->text, "C") != 0) c->skip = "layout requirement";
        return true;
    }
    if (is(n, "DependentGenericInverseConformanceRequirement") && !is(bare_node(n->child), "DependentGenericParamType")) {
        const char *name = nth(n, 1)->index ? "Escapable" : "Copyable";
        const char *key = one_printf(c->cx->scratch, "inverse %s", name);
        const MkDcl *p = mk_find(c->cx, key);
        if (!p) mk_store(c->cx, key, p = mk_dcl(c->cx, DCL_PROTOCOL, name, &mk_module(c->cx, "Swift")->d));
        *out = (GenReq){GEN_INVERSE, conv_type(c, n->child), &p->d, NULL};
        return true;
    }
    return false;
}

static void param_facts(Conv *c, const Node *n, const uint32_t *counts, uint32_t depths, GenParam *params, uint32_t total) {
    bool pack = is(n, "DependentGenericParamPackMarker"), value = is(n, "DependentGenericParamValueMarker");
    bool inverse = is(n, "DependentGenericInverseConformanceRequirement");
    const Node *p = bare_node(n->child);
    if ((!pack && !value && !inverse) || !is(p, "DependentGenericParamType")) {
        if (!is(n, "DependentGenericParamCount")) c->skip = n->kind;
        return;
    }
    uint32_t at = (uint32_t)nth(p, 1)->index;
    for (int64_t d = 0; d < p->child->index && d < depths; d++) at += counts[d];
    if (at >= total) {
        c->skip = "parameter out of range";
        return;
    }
    params[at].is_pack |= pack;
    params[at].is_value |= value;
    if (inverse && nth(n, 1)->index) params[at].not_escapable = true;
    else if (inverse) params[at].not_copyable = true;
}

/* `outer` and what `sig` adds. `uses` is the rest of the name, to see whether the counted parameters are new ones. */
const GenSig *conv_sig(Conv *c, const Node *sig, const GenSig *outer, const Node *uses) {
    Arena *s = c->cx->scratch;
    uint32_t outer_depths = outer ? outer->depth_count : 0u, added = 0;
    for (const Node *k = sig->child; k; k = k->next) added += is(k, "DependentGenericParamCount");
    int64_t max = deepest(sig), more = deepest(uses);
    if (more > max) max = more;
    /* the complete signature instead of the difference */
    if (outer && added == 1u && outer->param_count == 1u && max < (int64_t)outer_depths) added = 0;
    uint32_t depths = outer_depths + added, total = outer ? outer->param_count : 0u, at = outer_depths;
    uint32_t *counts = ONE_NEW_N(s, uint32_t, depths + 1u);
    for (uint32_t i = 0; i < outer_depths; i++) counts[i] = outer->depth_counts[i];
    for (const Node *k = sig->child; k && added; k = k->next)
        if (is(k, "DependentGenericParamCount")) total += counts[at++] = (uint32_t)k->index;
    GenParam *params = ONE_NEW_N(s, GenParam, total + 1u);
    for (uint32_t i = 0; outer && i < outer->param_count; i++) params[i] = outer->params[i];
    for (const Node *k = sig->child; k; k = k->next) {
        const char *skip = c->skip;
        param_facts(c, k, counts, depths, params, total);
        if (c->skip != skip && c->skip == k->kind) c->skip = skip;     /* a requirement, see below */
    }
    /* Names of associated types depend on the requirements, so these are read until nothing is new. */
    ONE_VEC(GenReq) reqs = {0};
    c->known.count = 0;
    c->outer = outer;
    uint32_t before;
    do {
        before = c->known.count;
        for (const Node *k = sig->child; k; k = k->next) {
            GenReq r;
            if (!is(k, "DependentGenericConformanceRequirement") || !conv_req(c, k, &r)) continue;
            bool known = false;
            for (uint32_t i = 0; i < c->known.count; i++)
                known |= c->known.items[i].subject == r.subject && c->known.items[i].proto == r.proto;
            if (!known && c->known.count < 256u) *ONE_PUSH(c->cx->module->arena, &c->known) = r;
        }
    } while (c->known.count > before && c->known.count < 256u);
    for (uint32_t i = 0; outer && i < outer->req_count; i++) *ONE_PUSH(s, &reqs) = outer->reqs[i];
    for (const Node *k = sig->child; k; k = k->next) {
        GenReq r;
        if (conv_req(c, k, &r)) *ONE_PUSH(s, &reqs) = r;
    }
    return mk_sig(c->cx, counts, depths, params, reqs.items, reqs.count);
}

/* ---- Associated types ---- */

typedef struct Protos { ONE_VEC(const Dcl *) v; } Protos;

static void add_proto(Conv *c, Protos *out, const Dcl *p) {
    for (uint32_t i = 0; i < out->v.count; i++)
        if (out->v.items[i] == p) return;
    *ONE_PUSH(c->cx->scratch, &out->v) = p;
}

static bool path_matches(const Ty *t, const Ty *base, const Ty *path) {
    for (; path->kind == TY_ASSOC; path = path->as.assoc.base, t = t->as.assoc.base)
        if (t->kind != TY_ASSOC || !sv_eq(t->as.assoc.assoc->name, path->as.assoc.assoc->name)) return false;
    return t == base;
}

/* Protocols that `t` must conform to, inherited ones included. */
static void demands(Conv *c, const Ty *t, Protos *out) {
    for (uint32_t i = 0; i < c->known.count; i++)
        if (c->known.items[i].kind == GEN_CONFORMS && c->known.items[i].subject == t) add_proto(c, out, c->known.items[i].proto);
    for (uint32_t i = 0; c->outer && i < c->outer->req_count; i++)
        if (c->outer->reqs[i].kind == GEN_CONFORMS && c->outer->reqs[i].subject == t) add_proto(c, out, c->outer->reqs[i].proto);
    for (const Ty *base = t; base->kind == TY_ASSOC;) {
        base = base->as.assoc.base;
        Protos around = {0};
        demands(c, base, &around);
        for (uint32_t i = 0; i < around.v.count; i++) {
            const MkDcl *p = mk(around.v.items[i]);
            for (uint32_t k = 0; k < p->reqs.count; k++)
                if (p->reqs.items[k].kind == DCL_REQ_ASSOC_CONF && path_matches(t, base, p->reqs.items[k].subject))
                    add_proto(c, out, p->reqs.items[k].proto);
        }
    }
    for (uint32_t i = 0; i < out->v.count; i++) {
        const MkDcl *p = mk(out->v.items[i]);
        for (uint32_t k = 0; k < p->reqs.count; k++)
            if (p->reqs.items[k].kind == DCL_REQ_BASE) add_proto(c, out, p->reqs.items[k].proto);
    }
}

static bool declares(const Dcl *proto, StrView name) {
    const MkDcl *p = mk(proto);
    for (uint32_t i = 0; i < p->assoc.count; i++)
        if (sv_eq(p->assoc.items[i], name)) return true;
    return false;
}

/* The declaration that a name without its protocol means: of the protocols on `base` the one that has it first. */
static const Dcl *find_assoc(Conv *c, const Ty *base, StrView name) {
    Protos all = {0};
    demands(c, base, &all);
    const Dcl *best = NULL;
    for (uint32_t i = 0; i < all.v.count; i++) {
        if (!declares(all.v.items[i], name)) continue;
        /* one that is inherited by the best so far comes before it */
        bool under = false;
        if (best)
            for (uint32_t k = 0; k < mk(best)->reqs.count; k++)
                under |= mk(best)->reqs.items[k].kind == DCL_REQ_BASE && mk(best)->reqs.items[k].proto == all.v.items[i];
        if (!best || under) best = all.v.items[i];
    }
    if (best) return mk_assoc(c->cx, best, name);
    c->guess = true;
    OneText key = {.arena = c->cx->scratch};
    one_text(&key, "assoc named %.*s", (int)name.len, name.ptr);
    const Dcl *some = mk_find(c->cx, key.items);
    if (!some) {
        some = &mk_dcl(c->cx, DCL_PROTOCOL, "?", dcl_this_module(c->cx))->d;
        mk_store(c->cx, key.items, some);
    }
    return mk_assoc(c->cx, some, name);
}

static const Ty *member_type(Conv *c, const Node *n) {
    const Ty *base = conv_type(c, n->child);
    const Node *ref = nth(n, 1);
    const Node *name = is(ref, "DependentAssociatedTypeRef") ? ref->child : NULL;
    if (!name || !is(name, "Identifier")) {
        c->skip = "associated type";
        return base;
    }
    const Node *proto = name->next;
    const Ty *root = base;
    while (root->kind == TY_ASSOC) root = root->as.assoc.base;
    if (proto && root->kind == TY_PARAM && root->as.param.depth < c->type_depth) c->guess = true;
    const Dcl *assoc = proto ? mk_assoc(c->cx, conv_protocol(c, proto), sv_from_cstr(name->text))
                             : find_assoc(c, base, sv_from_cstr(name->text));
    return ty_assoc(c->cx, base, assoc, NULL);
}

/* ---- Types ---- */

static void conv_param(Conv *c, const Node *n, TyParam *p) {
    for (;;) {
        n = bare_node(n);
        if (is(n, "InOut")) p->own = TY_OWN_INOUT;
        else if (is(n, "Shared")) p->own = TY_OWN_SHARED;
        else if (is(n, "Owned")) p->own = TY_OWN_CONSUMING;
        else if (is(n, "Isolated")) p->isolated = true;
        else if (is(n, "Sending")) p->sending = true;
        else break;
        n = n->child;
    }
    p->autoclosure = is(n, "AutoClosureType") || is(n, "EscapingAutoClosureType");
    p->type = conv_type(c, n);
}

static void conv_params(Conv *c, const Node *args, TyFunc *f) {
    const Node *t = bare_node(args->child);
    uint32_t n = 0;
    if (is(t, "Tuple")) {
        for (const Node *e = t->child; e; e = e->next) n++;
        TyParam *params = ONE_NEW_N(c->cx->scratch, TyParam, n + 1u);
        n = 0;
        for (const Node *e = t->child; e; e = e->next, n++) {
            const Node *type = e->child;
            if (is(type, "VariadicMarker")) {
                params[n].variadic = true;
                type = type->next;
            }
            if (is(type, "TupleElementName")) c->skip = "label inside a function type";
            conv_param(c, type, &params[n]);
        }
        f->params = params;
        f->param_count = n;
        return;
    }
    TyParam *one = ONE_NEW(c->cx->scratch, TyParam);
    conv_param(c, args->child, one);
    f->params = one;
    f->param_count = 1;
}

static const Ty *any_error(Conv *c) {
    const Dcl *error = dcl_known(c->cx, DCL_K_ERROR);
    if (!error) {
        Node *module = ONE_NEW(c->cx->module->arena, Node), *name = ONE_NEW(c->cx->module->arena, Node);
        Node *proto = ONE_NEW(c->cx->module->arena, Node);
        *module = (Node){"Module", "Swift", 0, NULL, name};
        *name = (Node){"Identifier", "Error", 0, NULL, NULL};
        *proto = (Node){"Protocol", NULL, 0, module, NULL};
        error = conv_nominal(c, proto);
    }
    return ty_exist(c->cx, &error, 1, NULL, false, NULL, 0);
}

static const Ty *func_type(Conv *c, const Node *n) {
    TyFunc f = {.escaping = true};
    if (is(n, "NoEscapeFunctionType") || is(n, "AutoClosureType")) f.escaping = false;
    if (is(n, "CFunctionPointer")) f.rep = TY_REP_C;
    if (is(n, "ObjCBlock")) f.rep = TY_REP_BLOCK;
    if (is(n, "ThinFunctionType")) f.rep = TY_REP_THIN;
    for (const Node *k = n->child; k; k = k->next) {
        if (is(k, "ArgumentTuple")) conv_params(c, k, &f);
        else if (is(k, "ReturnType")) f.result = conv_type(c, k->child);
        else if (is(k, "ThrowsAnnotation")) f.thrown = any_error(c);
        else if (is(k, "TypedThrowsAnnotation")) f.thrown = conv_type(c, k->child);
        else if (is(k, "AsyncAnnotation")) f.async = true;
        else if (is(k, "ConcurrentFunctionType")) f.sendable = true;
        else if (is(k, "SendingResultFunctionType")) f.sending_result = true;
        else if (is(k, "IsolatedAnyFunctionType")) f.iso = TY_ISO_ERASED;
        else if (is(k, "NonIsolatedCallerFunctionType")) f.iso = TY_ISO_CALLER;
        else if (is(k, "GlobalActorFunctionType")) {
            f.iso = TY_ISO_GLOBAL_ACTOR;
            f.global_actor = conv_type(c, k->child);
        } else c->skip = k->kind;
    }
    for (uint32_t i = 0; i < f.param_count; i++)
        if (f.params[i].isolated) f.iso = TY_ISO_PARAM;
    if (!f.result) {
        c->skip = "no result";
        f.result = ty_void(c->cx);
    }
    return ty_func(c->cx, &f);
}

/* Arguments of a type and the types around it, outermost first. */
typedef struct Args { ONE_VEC(const Ty *) v; } Args;

static void collect_args(Conv *c, const Node *n, Args *out) {
    n = bare_node(n);
    if (is_bound(n)) {
        collect_args(c, n->child, out);
        for (const Node *a = nth(n, 1)->child; a; a = a->next) *ONE_PUSH(c->cx->scratch, &out->v) = conv_type(c, a);
    } else if (is_nominal(n)) {
        collect_args(c, n->child, out);
    } else if (is(n, "Extension")) {
        collect_args(c, nth(n, 1), out);
    }
}

static const Conf *conf_use(Conv *c, const Node *n);

static const Substs *with_confs(Conv *c, const Ty *t, const GenSig *sig, const Node *list) {
    Arena *a = c->cx->module->arena;
    Substs *s = ONE_NEW(a, Substs);
    s->sig = sig;
    s->types = t->kind == TY_NOMINAL ? t->as.nominal.args : NULL;
    static const Conf kPlain = {.kind = CONF_ABSTRACT};       /* names mention the retroactive ones only */
    const Conf **confs = ONE_NEW_N(a, const Conf *, sig->conf_count + 1u);
    for (uint32_t i = 0; i < sig->conf_count; i++) confs[i] = &kPlain;
    for (const Node *k = list->child; k; k = k->next) {
        const Conf *conf = conf_use(c, nth(k, 1));
        if (k->child->index < sig->conf_count) confs[k->child->index] = conf;
        else c->skip = "retroactive conformance";
    }
    s->confs = confs;
    return s;
}

static const Ty *nominal_type(Conv *c, const Node *n) {
    const Dcl *d = conv_nominal(c, n);
    if (d->kind == DCL_PROTOCOL) return ty_exist(c->cx, &d, 1, NULL, false, NULL, 0);
    if (d->kind == DCL_MODULE) return ty_unknown(c->cx);
    Args args = {0};
    collect_args(c, n, &args);
    const Ty *t = ty_nominal(c->cx, d, args.v.items, args.v.count);
    if (is_bound(n) && nth(n, 2) && mk(d)->sig) {
        const char *key = one_printf(c->cx->scratch, "substs %p", (const void *)t);
        if (!mk_find(c->cx, key)) {
            const Substs *subs = with_confs(c, t, mk(d)->sig, nth(n, 2));
            if (!c->skip) mk_store(c->cx, key, subs);
        }
    }
    return t;
}

static void collect_protocols(Conv *c, const Node *list, Protos *out) {
    for (const Node *k = nth(list, 0)->child; k; k = k->next) *ONE_PUSH(c->cx->scratch, &out->v) = conv_protocol(c, k);
}

static const Ty *existential(Conv *c, const Node *n) {
    Protos protos = {0};
    const Ty *super = NULL;
    bool any_object = is(n, "ProtocolListWithAnyObject");
    if (is(n, "ProtocolList")) {
        collect_protocols(c, n, &protos);
    } else {
        collect_protocols(c, n->child, &protos);
        if (is(n, "ProtocolListWithClass")) super = conv_type(c, nth(n, 1));
    }
    return ty_exist(c->cx, protos.v.items, protos.v.count, super, any_object || super, NULL, 0);
}

static bool is_assoc(const Ty *t) { return t && t->kind == TY_ASSOC; }

static const Ty *constrained(Conv *c, const Node *n) {
    const Ty *plain = conv_type(c, n->child);
    ONE_VEC(GenReq) reqs = {0};
    for (const Node *k = nth(n, 1)->child; k; k = k->next) {
        GenReq r;
        if (is(k, "DependentGenericInverseConformanceRequirement") || !conv_req(c, k, &r)) {
            c->skip = "inverse in an existential";
            return plain;
        }
        /* the member may come from a protocol that the one in the type inherits from */
        const Dcl *origin = is_assoc(r.subject) ? r.subject->as.assoc.assoc->parent : NULL;
        bool there = !origin || !plain->as.exist.proto_count;
        for (uint32_t i = 0; i < plain->as.exist.proto_count; i++) there |= plain->as.exist.protos[i] == origin;
        if (!there) {
            const DclReq base = {.kind = DCL_REQ_BASE, .subject = ty_param(c->cx, 0, 0, false), .proto = origin};
            *ONE_PUSH(c->cx->module->arena, &mk(plain->as.exist.protos[0])->reqs) = base;
        }
        *ONE_PUSH(c->cx->scratch, &reqs) = r;
    }
    return ty_exist(c->cx, plain->as.exist.protos, plain->as.exist.proto_count, plain->as.exist.superclass,
                    plain->as.exist.any_object, reqs.items, reqs.count);
}

static const Ty *opaque(Conv *c, const Node *n) {
    Conv inner = {.cx = c->cx};
    TlEntry entry;
    const Dcl *owner = conv_entity(&inner, n->child->child, &entry);
    if (inner.skip) c->skip = inner.skip;
    c->guess |= inner.guess;
    Args args = {0};
    const Node *retro = NULL;
    for (const Node *list = nth(n, 2)->child; list; list = list->next)
        for (const Node *a = list->child; a; a = a->next) {
            if (is(a, "RetroactiveConformance")) retro = a;
            else *ONE_PUSH(c->cx->scratch, &args.v) = conv_type(c, a);
        }
    const GenSig *sig = mk(owner)->sig;
    if (nth(n, 3) || retro) c->skip = "retroactive conformance of an opaque type";
    if ((sig ? sig->param_count : 0u) != args.v.count) {
        c->skip = "arguments of an opaque type";
        return ty_unknown(c->cx);
    }
    Substs *subs = NULL;
    if (sig) {
        subs = ONE_NEW(c->cx->module->arena, Substs);
        const Ty **types = ONE_NEW_N(c->cx->module->arena, const Ty *, args.v.count + 1u);
        for (uint32_t i = 0; i < args.v.count; i++) types[i] = args.v.items[i];
        subs->sig = sig;
        subs->types = types;
        subs->confs = ONE_NEW_N(c->cx->module->arena, const Conf *, sig->conf_count + 1u);
    }
    return ty_opaque(c->cx, owner, (uint32_t)nth(n, 1)->index, subs);
}

static const Ty *own_opaque(Conv *c, const Node *n) {
    const Node *index = kid(n, "OpaqueReturnTypeIndex");
    if (!c->owner) {
        c->skip = "opaque type without owner";
        return ty_unknown(c->cx);
    }
    if (index) mk(c->owner)->opaque_count = 2;            /* QR_ is the second one */
    return ty_opaque(c->cx, c->owner, index ? (uint32_t)index->index + 1u : 0u, NULL);
}

static const Ty *pack(Conv *c, const Node *n) {
    Args args = {0};
    for (const Node *a = n->child; a; a = a->next) *ONE_PUSH(c->cx->scratch, &args.v) = conv_type(c, a);
    return ty_pack(c->cx, args.v.items, args.v.count);
}

static bool is_pack_param(const Conv *c, const Node *param);

static const Ty *tuple(Conv *c, const Node *n) {
    uint32_t count = 0;
    for (const Node *e = n->child; e; e = e->next) count++;
    TyElem *elems = ONE_NEW_N(c->cx->scratch, TyElem, count + 1u);
    count = 0;
    for (const Node *e = n->child; e; e = e->next, count++) {
        const Node *type = e->child;
        elems[count].label = sv_empty();
        if (is(type, "VariadicMarker")) c->skip = "variadic tuple";
        if (is(type, "TupleElementName")) {
            elems[count].label = sv_from_cstr(type->text);
            type = type->next;
        }
        elems[count].type = conv_type(c, type);
    }
    return ty_tuple(c->cx, elems, count);
}

static const Ty *metatype(Conv *c, const Node *n) {
    static const char *const kReps[] = {"", "@thin", "@thick", "@objc_metatype"};
    const Node *rep = kid(n, "MetatypeRepresentation");
    const Ty *inner = conv_type(c, rep ? rep->next : n->child);
    const Ty *t = is(n, "ExistentialMetatype") ? ty_metatype(c->cx, inner) : ty_metatype_exact(c->cx, inner);
    for (uint32_t i = 1; rep && i < 4u; i++)
        if (strcmp(rep->text, kReps[i]) == 0) return ty_metatype_as(c->cx, t, (TyMetaRep)i);
    return t;
}

const Ty *conv_type(Conv *c, const Node *n) {
    n = bare_node(n);
    if (!n) {
        c->skip = "no type";
        return ty_unknown(c->cx);
    }
    if (is_nominal(n) || is_bound(n)) return nominal_type(c, n);
    if (is(n, "Tuple")) return tuple(c, n);
    if (strstr(n->kind, "FunctionType") && kid(n, "ReturnType")) return func_type(c, n);
    if (is(n, "AutoClosureType") || is(n, "EscapingAutoClosureType") || is(n, "CFunctionPointer") || is(n, "ObjCBlock"))
        return func_type(c, n);
    if (is(n, "ImplFunctionType")) return ty_lfunc(c->cx, conv_lowered(c, n));
    if (is(n, "Metatype") || is(n, "ExistentialMetatype")) return metatype(c, n);
    if (strncmp(n->kind, "ProtocolList", 12) == 0) return existential(c, n);
    if (is(n, "ConstrainedExistential")) return constrained(c, n);
    if (is(n, "ConstrainedExistentialSelf")) return ty_param(c->cx, 0, 0, false);
    if (is(n, "DependentGenericParamType"))
        return ty_param(c->cx, (uint32_t)n->child->index, (uint32_t)nth(n, 1)->index, is_pack_param(c, n));
    if (is(n, "DependentMemberType")) return member_type(c, n);
    if (is(n, "OpaqueReturnType")) return own_opaque(c, n);
    if (is(n, "OpaqueType")) return opaque(c, n);
    if (is(n, "DynamicSelf")) return ty_dynamic_self(c->cx, conv_type(c, n->child));
    if (is(n, "Weak")) return ty_ref(c->cx, TY_REF_WEAK, conv_type(c, n->child));
    if (is(n, "Unowned")) return ty_ref(c->cx, TY_REF_UNOWNED, conv_type(c, n->child));
    if (is(n, "Unmanaged")) return ty_ref(c->cx, TY_REF_UNMANAGED, conv_type(c, n->child));
    if (is(n, "BuiltinTypeName") && strncmp(n->text, "Builtin.", 8) == 0) return ty_builtin(c->cx, n->text + 8);
    if (is(n, "Integer")) return ty_integer(c->cx, n->index);
    if (is(n, "NegativeInteger")) return ty_integer(c->cx, n->index);
    if (is(n, "Pack")) return pack(c, n);
    if (is(n, "PackExpansion")) return ty_pack_expansion(c->cx, conv_type(c, n->child));
    c->skip = n->kind;
    return ty_unknown(c->cx);
}

/* Packs are marked in the signature only. Inside one symbol a parameter is the same everywhere, so any marker will do. */
static bool is_pack_param(const Conv *c, const Node *param) {
    (void)c;
    return sym_map_get(&g_packs, sym_key(NULL, NULL, (uint32_t)param->child->index, (uint32_t)nth(param, 1)->index + 1u));
}

static void mark_packs(Arena *arena, const Node *n) {
    const Node *p = is(n, "DependentGenericParamPackMarker") ? bare_node(n->child) : is(n, "PackExpansion") ? bare_node(nth(n, 1)) : NULL;
    if (is(p, "DependentGenericParamType"))
        sym_map_put(arena, &g_packs, sym_key(NULL, NULL, (uint32_t)p->child->index, (uint32_t)nth(p, 1)->index + 1u), "pack");
    for (const Node *k = n->child; k; k = k->next) mark_packs(arena, k);
}

void conv_start(OneCx *cx, const Node *root) {
    sym_map_clear(&g_packs);
    mark_packs(cx->module->arena, root);
}

/* ---- Entities ---- */

static void read_labels(Conv *c, MkDcl *d, const Node *list) {
    const TyFunc *f = d->type && d->type->kind == TY_FUNC ? &d->type->as.func : NULL;
    uint32_t i = 0;
    d->param_count = f ? f->param_count : 0u;
    d->params = ONE_NEW_N(c->cx->module->arena, DclParam, d->param_count + 1u);
    for (uint32_t k = 0; k < d->param_count; k++) d->params[k].type = f->params[k].type;
    for (const Node *k = list ? list->child : NULL; k; k = k->next, i++) {
        if (i >= d->param_count) c->skip = "more labels than parameters";
        else if (is(k, "Identifier")) d->params[i].label = sv_from_cstr(k->text);
        else if (!is(k, "FirstElementMarker")) c->skip = k->kind;
    }
}

/* It says itself that a parameter of its type need not be copyable: then it is written in the type, no extension. */
static bool says_inverse_of_type(const Node *n) {
    const Node *t = bare_node(kid(n, "Type"));
    if (!is(t, "DependentGenericType") || !is_nominal(bare_node(n->child))) return false;
    int64_t depths = nesting(n->child);
    for (const Node *k = t->child->child; k; k = k->next) {
        const Node *p = bare_node(k->child);
        if (is(k, "DependentGenericInverseConformanceRequirement") && is(p, "DependentGenericParamType") &&
            p->child->index < depths)
            return true;
    }
    return false;
}

/* What a function, variable, init or subscript has in common. `n`: context, name, labels, type, in that order. */
static const Dcl *declared(Conv *c, const Node *n, DclKind kind, bool is_static) {
    OneText key = {.arena = c->cx->scratch};
    one_text(&key, "entity %d %d ", (int)kind, is_static);
    conv_show(&key, n);
    const MkDcl *known = mk_find(c->cx, key.items);
    if (known) {
        if (known->facts) c->guess = true;
        return &known->d;
    }
    Conv in = {.cx = c->cx};
    MkDcl *d = mk_dcl(c->cx, kind, NULL, conv_context(&in, n->child, !says_inverse_of_type(n)));
    if (is_static) d->d.flags |= DCL_F_STATIC;
    const Node *type = NULL, *labels = kid(n, "LabelList");
    for (const Node *k = n->child->next; k; k = k->next) {
        if (is(k, "Type")) type = k;
        else if (is(k, "PrivateDeclName") || !is(k, "LabelList")) note_name(&in, d, k);
    }
    if (!type) in.skip = "no type";
    /* a parameter: its context has them */
    const Dcl *around = d->d.parent;
    const GenSig *outer = around->kind == DCL_MODULE ? NULL : mk(around)->sig;
    const Dcl *nominal = dcl_nominal(c->cx, around);
    in.type_depth = nominal && nominal->kind != DCL_PROTOCOL && mk(nominal)->sig ? mk(nominal)->sig->depth_count : 0u;
    in.owner = &d->d;
    in.outer = outer;
    d->sig = outer;
    const Node *t = bare_node(type);
    if (!in.skip && is(t, "DependentGenericType")) {
        /* a local function has the complete signature */
        d->sig = conv_sig(&in, t->child, d->local ? NULL : outer, nth(t, 1));
        t = nth(t, 1);
        in.outer = d->sig;
        in.known.count = 0;
    }
    if (!in.skip) d->type = conv_type(&in, t);
    if (!in.skip) read_labels(&in, d, labels);
    d->facts = in.guess;
    c->guess |= in.guess;
    if (in.skip) c->skip = in.skip;
    else mk_store(c->cx, key.items, d);
    return &d->d;
}

/* The function type of a case has the metatype of its enum in front. */
static const Dcl *enum_case(Conv *c, const Node *n) {
    const Dcl *made = declared(c, n, DCL_CASE, false);
    MkDcl *d = mk(made);
    if (c->skip || d->type->kind != TY_FUNC || d->type->as.func.param_count != 1u ||
        d->type->as.func.params[0].type->kind != TY_METATYPE)
        return made;
    d->type = d->type->as.func.result;
    d->sig = d->d.parent->kind == DCL_MODULE ? NULL : mk(d->d.parent)->sig;
    const TyFunc *f = d->type->kind == TY_FUNC ? &d->type->as.func : NULL;
    d->param_count = f ? f->param_count : 0u;
    d->params = ONE_NEW_N(c->cx->module->arena, DclParam, d->param_count + 1u);
    /* the only value has a label that is not part of the name, but it makes the list a tuple */
    const Node *t = bare_node(kid(n, "Type"));
    if (is(t, "DependentGenericType")) t = bare_node(nth(t, 1));
    const Node *payload = kid(bare_node(kid(t, "ReturnType")->child), "ArgumentTuple");
    if (d->param_count == 1u && is(bare_node(payload->child), "Tuple")) d->params[0].label = sv_from_cstr("value");
    return made;
}

static bool is_case(const Node *n) {
    const Node *t = bare_node(kid(n, "Type"));
    if (is(t, "DependentGenericType")) t = bare_node(nth(t, 1));
    const Node *args = kid(t, "ArgumentTuple");
    const Node *meta = args ? bare_node(args->child) : NULL;
    if (!is(bare_node(n->child), "Enum") || !is(meta, "Metatype")) return false;
    const Node *type = bare_node(meta->child), *around = bare_node(n->child);
    while (is_bound(type)) type = bare_node(type->child);
    return is(type, "Enum") && strcmp(nth(type, 1)->kind, nth(around, 1)->kind) == 0 &&
           (!nth(type, 1)->text || strcmp(nth(type, 1)->text, nth(around, 1)->text) == 0);
}

static const Dcl *accessor(Conv *c, const Node *n, DclAcc which, bool is_static) {
    const Node *s = n->child;
    if (is(s, "Static")) is_static = true, s = s->child;
    const Dcl *storage = NULL;
    if (is(s, "Variable")) storage = declared(c, s, DCL_VAR, is_static);
    else if (is(s, "Subscript")) storage = declared(c, s, DCL_SUBSCRIPT, is_static);
    if (!storage) {
        c->skip = s->kind;
        return &mk_module(c->cx, "?")->d;
    }
    const char *key = one_printf(c->cx->scratch, "accessor %p %d", (const void *)storage, (int)which);
    MkDcl *a = mk(mk_find(c->cx, key));
    if (a) return &a->d;
    a = mk_dcl(c->cx, DCL_ACCESSOR, NULL, storage);
    a->d.acc = which;
    a->sig = mk(storage)->sig;
    mk_store(c->cx, key, a);
    return &a->d;
}

static const Dcl *default_arg(Conv *c, const Node *n) {
    TlEntry entry;
    MkDcl *p = mk_dcl(c->cx, DCL_PARAM, NULL, conv_entity(c, n->child, &entry));
    p->d.sub = (uint32_t)nth(n, 1)->index;
    p->sig = mk(p->d.parent)->sig;
    return &p->d;
}

const Dcl *conv_entity(Conv *c, const Node *n, TlEntry *entry) {
    static const struct { const char *kind; DclAcc acc; } kAcc[] = {
        {"Getter", DCL_GET}, {"Setter", DCL_SET}, {"ModifyAccessor", DCL_MODIFY}, {"ReadAccessor", DCL_READ},
        {"WillSet", DCL_WILL_SET}, {"DidSet", DCL_DID_SET}, {"InitAccessor", DCL_INIT_ACC},
        {"UnsafeAddressor", DCL_ADDRESS}, {"UnsafeMutableAddressor", DCL_MUT_ADDRESS},
    };
    bool is_static = is(n, "Static");
    if (is_static) n = n->child;
    *entry = TL_ENTRY_SELF;
    if (is(n, "Function")) return !is_static && is_case(n) ? enum_case(c, n) : declared(c, n, DCL_FUNC, is_static);
    if (is(n, "Variable")) return declared(c, n, DCL_VAR, is_static);
    if (is(n, "Subscript")) return declared(c, n, DCL_SUBSCRIPT, is_static);
    if (is(n, "Allocator") || is(n, "Constructor")) {
        *entry = is(n, "Allocator") ? TL_ENTRY_ALLOC : TL_ENTRY_INIT;
        return declared(c, n, DCL_INIT, false);
    }
    if (is(n, "Destructor") || is(n, "Deallocator") || is(n, "IsolatedDeallocator")) {
        *entry = is(n, "Destructor") ? TL_ENTRY_DESTROY : is(n, "Deallocator") ? TL_ENTRY_DEALLOC : TL_ENTRY_ISOLATED_DEALLOC;
        MkDcl *d = mk_dcl(c->cx, DCL_DEINIT, "deinit", conv_context(c, n->child, true));
        d->sig = d->d.parent->kind == DCL_MODULE ? NULL : mk(d->d.parent)->sig;
        return &d->d;
    }
    for (size_t i = 0; i < sizeof(kAcc) / sizeof(*kAcc); i++)
        if (is(n, kAcc[i].kind)) return accessor(c, n, kAcc[i].acc, is_static);
    if (is(n, "Initializer")) {
        *entry = TL_ENTRY_STORED_INIT;
        TlEntry of;
        return conv_entity(c, n->child, &of);
    }
    if (is(n, "DefaultArgumentInitializer")) {
        *entry = TL_ENTRY_DEFAULT_ARG;
        return default_arg(c, n);
    }
    c->skip = n ? n->kind : "nothing";
    return &mk_module(c->cx, "?")->d;
}

/* ---- Conformances ---- */

static const Dcl *where_stated(Conv *c, const Dcl *type, const char *module, const GenSig *sig) {
    if (strcmp(module, "__C_Synthesized") == 0 || strcmp(module, "__C") == 0) return type;
    const Dcl *home = &mk_module(c->cx, module)->d;
    if (home == dcl_module_of(type) && sig == mk(type)->sig) return type;
    MkDcl *e = mk_dcl(c->cx, DCL_EXTENSION, NULL, home);
    e->nominal = type;
    e->sig = sig;
    return &e->d;
}

/* The type and the protocol are those of the statement; `sig` NULL: read from the arguments of the type. */
const DclConf *conv_conf(Conv *c, const Node *n) {
    const Node *t = bare_node(n->child), *proto = nth(n, 1), *module = nth(n, 2);
    if (!is(n, "ProtocolConformance") || !is(module, "Module") || nth(n, 3)) {
        c->skip = "form of the conformance";
        return NULL;
    }
    const Node *sig_node = NULL;
    if (is(t, "DependentGenericType")) {
        sig_node = t->child;
        t = bare_node(nth(t, 1));
    }
    const Dcl *type = conv_nominal(c, t);
    if (c->skip) return NULL;
    const GenSig *outer = without_inverses(c->cx, mk(type)->sig), *sig = outer;
    c->type_depth = outer ? outer->depth_count : 0u;
    c->outer = outer;
    c->known.count = 0;
    if (sig_node) sig = conv_sig(c, sig_node, outer, NULL);
    /* an argument that is no parameter: the extension says that they are the same */
    Args args = {0};
    c->outer = sig;
    collect_args(c, t, &args);
    const Ty *self = dcl_self_type(c->cx, type);
    ONE_VEC(GenReq) reqs = {0};
    for (uint32_t i = 0; sig && i < sig->req_count; i++) *ONE_PUSH(c->cx->scratch, &reqs) = sig->reqs[i];
    uint32_t written = reqs.count;
    for (uint32_t i = 0; sig && i < args.v.count && i < self->as.nominal.arg_count; i++)
        if (args.v.items[i] != self->as.nominal.args[i]) {
            bool known = false;
            for (uint32_t k = 0; k < written; k++)
                known |= reqs.items[k].kind == GEN_SAME_TYPE && reqs.items[k].subject == self->as.nominal.args[i];
            if (!known)
                *ONE_PUSH(c->cx->scratch, &reqs) = (GenReq){GEN_SAME_TYPE, self->as.nominal.args[i], NULL, args.v.items[i]};
        }
    if (reqs.count > written)
        sig = mk_sig(c->cx, sig->depth_counts, sig->depth_count, sig->params, reqs.items, reqs.count);
    const Dcl *p = conv_protocol(c, proto);
    const char *key = one_printf(c->cx->scratch, "conf %p %p %p %s", (const void *)type, (const void *)p,
                                 (const void *)sig, module->text);
    const DclConf *known = mk_find(c->cx, key);
    if (known) return known;
    DclConf *conf = ONE_NEW(c->cx->module->arena, DclConf);
    conf->type = type;
    conf->proto = p;
    conf->where = where_stated(c, type, module->text, sig);
    conf->sig = sig;
    conf->conditional = sig != mk(type)->sig;
    mk_store(c->cx, key, conf);
    return conf;
}

/* A conformance as an argument: ConcreteProtocolConformance(type, where, conditions). */
static const Conf *conf_use(Conv *c, const Node *n) {
    if (!is(n, "ConcreteProtocolConformance")) {
        c->skip = n ? n->kind : "conformance";
        return NULL;
    }
    const Node *ref = nth(n, 1), *list = nth(n, 2);
    Arena *a = c->cx->module->arena;
    Conf *conf = ONE_NEW(a, Conf);
    DclConf *stated = ONE_NEW(a, DclConf);
    conf->type = conv_type(c, n->child);
    if (conf->type->kind != TY_NOMINAL) {
        c->skip = "conformance of a type without declaration";
        return NULL;
    }
    conf->proto = stated->proto = conv_protocol(c, ref->child);
    stated->type = conf->type->as.nominal.decl;
    const Dcl *home = is(ref, "ProtocolConformanceRefInTypeModule") ? dcl_module_of(stated->type)
                    : is(ref, "ProtocolConformanceRefInProtocolModule") ? dcl_module_of(stated->proto)
                    : &mk_module(c->cx, nth(ref, 1)->text)->d;
    stated->where = &mk_dcl(c->cx, DCL_EXTENSION, NULL, home)->d;
    mk(stated->where)->nominal = stated->type;
    conf->stated = stated;
    uint32_t count = 0;
    for (const Node *k = list ? list->child : NULL; k; k = k->next) count++;
    if (!count) return conf;
    const GenSig *type_sig = mk(stated->type)->sig;
    GenReq *reqs = ONE_NEW_N(c->cx->scratch, GenReq, count);
    const Conf **confs = ONE_NEW_N(a, const Conf *, count);
    count = 0;
    for (const Node *k = list->child; k; k = k->next, count++) {
        confs[count] = conf_use(c, k);
        /* that the type need not have copyable arguments is not visible here; tests/one/P16_source has these */
        const char *name = confs[count] ? confs[count]->proto->name.ptr : "";
        if (strcmp(name, "Copyable") == 0 || strcmp(name, "Escapable") == 0) c->skip = "condition that is in no signature";
        reqs[count] = (GenReq){GEN_CONFORMS, ty_param(c->cx, 0, 0, false), confs[count] ? confs[count]->proto : NULL, NULL};
    }
    Substs *subs = ONE_NEW(a, Substs);
    subs->sig = mk_sig(c->cx, type_sig->depth_counts, type_sig->depth_count, type_sig->params, reqs, count);
    subs->types = conf->type->as.nominal.args;
    subs->confs = confs;
    conf->subs = subs;
    stated->sig = subs->sig;
    stated->conditional = true;
    return conf;
}

/* ---- Closures ---- */

static const TtBody *body_around(Conv *c, const Node *n) {
    if (is(n, "Module")) return NULL;
    if (is(n, "ExplicitClosure") || is(n, "ImplicitClosure")) return conv_closure(c, n);
    TtBody *b = ONE_NEW(c->cx->arena, TtBody);
    TlEntry entry;
    b->decl = conv_entity(c, n, &entry);
    if (entry == TL_ENTRY_ALLOC) c->skip = "closure in an allocating init";
    b->sig = mk(b->decl)->sig;
    return b;
}

const TtBody *conv_closure(Conv *c, const Node *n) {
    TtBody *b = ONE_NEW(c->cx->arena, TtBody);
    b->outer = body_around(c, n->child);
    b->number = (uint32_t)nth(n, 1)->index;
    b->autoclosure = is(n, "ImplicitClosure");
    b->sig = b->outer ? b->outer->sig : NULL;
    Conv in = {.cx = c->cx, .outer = b->sig};
    /* the hidden result of the function around it has its short name there only */
    const Dcl *nominal = b->outer && b->outer->decl ? dcl_nominal(c->cx, b->outer->decl) : NULL;
    in.type_depth = nominal && nominal->kind != DCL_PROTOCOL && mk(nominal)->sig ? mk(nominal)->sig->depth_count : 0u;
    b->type = nth(n, 2) ? conv_type(&in, nth(n, 2)) : NULL;
    if (!b->type) in.skip = "closure without type";
    if (in.skip) c->skip = in.skip;
    c->guess |= in.guess;
    return b;
}

/* ---- Lowered signatures ---- */

static bool find_conv(const char *text, bool param, IrConv *out) {
    static const struct { const char *text; bool param; IrConv conv; } kConvs[] = {
        {"@owned", true, IR_IN_OWNED}, {"@guaranteed", true, IR_IN_GUARANTEED}, {"@unowned", true, IR_IN_TRIVIAL},
        {"@in", true, IR_INDIRECT_IN}, {"@in_guaranteed", true, IR_INDIRECT_IN_GUARANTEED}, {"@inout", true, IR_INDIRECT_INOUT},
        {"@inout_aliasable", true, IR_INDIRECT_ALIASABLE}, {"@pack_guaranteed", true, IR_PACK_GUARANTEED},
        {"@pack_owned", true, IR_PACK_OWNED}, {"@pack_inout", true, IR_PACK_INOUT},
        {"@owned", false, IR_OUT_OWNED}, {"@unowned", false, IR_OUT_TRIVIAL}, {"@autoreleased", false, IR_OUT_AUTORELEASED},
        {"@unowned_inner_pointer", false, IR_OUT_INNER_POINTER}, {"@out", false, IR_INDIRECT_OUT},
        {"@pack_out", false, IR_PACK_OUT},
    };
    for (size_t i = 0; i < sizeof(kConvs) / sizeof(*kConvs); i++)
        if (kConvs[i].param == param && strcmp(kConvs[i].text, text) == 0) {
            *out = kConvs[i].conv;
            return true;
        }
    return false;
}

static IrSlotTy conv_slot(Conv *c, const Node *n, bool param) {
    IrSlotTy s = {0};
    for (const Node *k = n->child; k; k = k->next) {
        if (is(k, "ImplConvention")) {
            if (!find_conv(k->text, param, &s.conv)) c->skip = k->text;
        } else if (is(k, "Type")) s.ty = conv_type(c, k);
        else if (is(k, "ImplParameterSending")) s.sending = true;
        else if (is(k, "ImplParameterIsolated")) s.isolated = true;
        else if (!is(k, "ImplParameterResultDifferentiability")) c->skip = k->kind;
    }
    return s;
}

const IrSig *conv_lowered(Conv *c, const Node *n) {
    Arena *a = c->cx->module->arena;
    IrSig *sig = ONE_NEW(a, IrSig);
    ONE_VEC(IrSlotTy) params = {0}, results = {0}, yields = {0};
    bool sends = false;
    sig->noescape = true;
    for (const Node *k = n->child; k; k = k->next) {
        const Node *name = kid(k, "ImplFunctionConventionName");
        if (is(k, "ImplEscaping")) sig->noescape = false;
        else if (is(k, "ImplErasedIsolation")) sig->erased_iso = true;
        else if (is(k, "ImplSendingResult")) sends = true;
        else if (is(k, "ImplConvention")) {
            if (strcmp(k->text, "@convention(thin)") == 0) sig->rep = IR_REP_THIN;
            else if (strcmp(k->text, "@callee_guaranteed") != 0 && strcmp(k->text, "@callee_unowned") != 0) c->skip = k->text;
        } else if (is(k, "ImplFunctionConvention")) {
            if (name && strcmp(name->text, "block") == 0) sig->rep = IR_REP_BLOCK;
            else if (name && strcmp(name->text, "c") == 0) sig->rep = IR_REP_C;
            else if (name && strcmp(name->text, "method") == 0) sig->rep = IR_REP_METHOD;
            else if (name && strcmp(name->text, "objc_method") == 0) sig->rep = IR_REP_OBJC_METHOD;
            else if (name && strcmp(name->text, "witness_method") == 0) sig->rep = IR_REP_WITNESS;
            else c->skip = "convention";
        } else if (is(k, "ImplFunctionAttribute")) {
            if (strcmp(k->text, "@Sendable") == 0) sig->sendable = true;
            else if (strcmp(k->text, "@async") == 0) sig->async = true;
            else c->skip = k->text;
        } else if (is(k, "ImplParameter")) *ONE_PUSH(a, &params) = conv_slot(c, k, true);
        else if (is(k, "ImplResult")) *ONE_PUSH(a, &results) = conv_slot(c, k, false);
        else if (is(k, "ImplYield")) *ONE_PUSH(a, &yields) = conv_slot(c, k, true);
        else if (is(k, "ImplErrorResult")) {
            IrSlotTy *e = ONE_NEW(a, IrSlotTy);
            *e = conv_slot(c, k, false);
            sig->error = e;
        } else c->skip = k->kind;
    }
    for (uint32_t i = 0; sends && i < results.count; i++) results.items[i].sending = true;
    sig->params = params.items, sig->param_count = params.count;
    sig->results = results.items, sig->result_count = results.count;
    sig->yields = yields.items, sig->yield_count = yields.count;
    return sig;
}

/* ---- Facts ---- */

static void note_param(Hint *h, OneCx *cx, uint32_t at, bool copyable) {
    while (h->all.count <= at) (void)ONE_PUSH(cx->module->arena, &h->all);
    if (copyable) h->all.items[at].not_copyable = true;
    else h->all.items[at].not_escapable = true;
}

static uint32_t params_before(OneCx *cx, const Node *type, int64_t depth) {
    ONE_VEC(uint32_t) own = {0};
    for (const Node *n = bare_node(type); n; n = bare_node(n->child)) {
        if (is(n, "Extension")) n = bare_node(nth(n, 1));
        if (is_bound(n)) n = bare_node(n->child);
        if (!is_nominal(n)) break;
        uint32_t count = hint_of(cx, n)->own_params;
        if (count) *ONE_PUSH(cx->scratch, &own) = count;
    }
    uint32_t sum = 0;
    for (int64_t d = 0; d < depth && d < own.count; d++) sum += own.items[own.count - 1u - (uint32_t)d];
    return sum;
}

/* Parameters of the entity itself are deeper than its type. */
static void note_inverses(OneCx *cx, const Node *type, const Node *sig) {
    for (const Node *k = sig ? sig->child : NULL; k; k = k->next) {
        const Node *p = bare_node(k->child);
        if (is(k, "DependentGenericInverseConformanceRequirement") && is(p, "DependentGenericParamType") &&
            p->child->index < (int64_t)nesting(type))
            note_param(hint_of(cx, type), cx, params_before(cx, type, p->child->index) + (uint32_t)nth(p, 1)->index,
                       nth(k, 1)->index == 0);
    }
}

/* A signature about a type that is not inside another one shows how many parameters it has at least. */
static uint32_t params_used(const Node *n, int64_t depth) {
    uint32_t max = is(n, "DependentGenericParamType") && n->child->index == depth ? (uint32_t)nth(n, 1)->index + 1u : 0u;
    for (const Node *k = n->child; k; k = k->next) {
        uint32_t used = params_used(k, depth);
        if (used > max) max = used;
    }
    return max;
}

static void note_sig_of(OneCx *cx, const Node *type, const Node *sig) {
    type = bare_node(type);
    /* its arguments have been counted, or those of the type around it are here */
    bool counted = is_bound(type) || is_bound(bare_node(type->child));
    if (is_bound(type)) type = bare_node(type->child);
    if (!sig || !is_nominal(type) || is(type, "Protocol")) return;
    Hint *h = hint_of(cx, type);
    bool nested = !is(type->child, "Module") && deepest(sig) < 1;
    uint32_t used = params_used(sig, deepest(sig)), *known = nested ? &h->around_used : &h->own_params;
    if (used > *known && !counted) *known = used;
    if (!kid(sig, "DependentGenericParamCount") && !kid(sig, "DependentGenericInverseConformanceRequirement"))
        *(nested ? &h->around_demanding : &h->demanding) = true;
}

static void note_counts(OneCx *cx, const Node *n) {
    const Node *case_type = is(n, "EnumCase") ? bare_node(kid(n->child, "Type")) : NULL;
    if (is(case_type, "DependentGenericType") && is_nominal(bare_node(n->child->child)))
        hint_of(cx, n->child->child)->whole = case_type->child;
    if (is(n, "Extension")) note_sig_of(cx, nth(n, 1), nth(n, 2));
    const Node *own = is(n, "Function") || is(n, "Subscript") || is(n, "Allocator") ? bare_node(kid(n, "Type")) : NULL;
    /* with a count it brings parameters of its own, else it speaks of those of the type */
    if (is(own, "DependentGenericType") && is_nominal(bare_node(n->child)) && !kid(own->child, "DependentGenericParamCount") &&
        !only_inverses(own->child))
        note_sig_of(cx, n->child, own->child);
    if (is(n, "ProtocolConformance") && is(bare_node(n->child), "DependentGenericType"))
        note_sig_of(cx, nth(bare_node(n->child), 1), bare_node(n->child)->child);
    if (is_bound(n)) {
        Hint *h = hint_of(cx, n->child);
        uint32_t i = 0;
        for (const Node *a = nth(n, 1)->child; a; a = a->next, i++) {
            while (h->params.count <= i) (void)ONE_PUSH(cx->module->arena, &h->params);
            if (is(bare_node(a), "Pack")) h->params.items[i].is_pack = true;
            if (is(bare_node(a), "Integer") || is(bare_node(a), "NegativeInteger")) h->params.items[i].is_value = true;
        }
        if (i > h->own_params) h->own_params = i;
        for (const Node *r = nth(n, 2) ? nth(n, 2)->child : NULL; r; r = r->next)
            if (h->retro <= r->child->index) h->retro = (uint32_t)r->child->index + 1u;
    }
    for (const Node *k = n->child; k; k = k->next) note_counts(cx, k);
}

static void note_signatures(OneCx *cx, const Node *n) {
    const Node *home = bare_node(n->child);
    if (is_nominal(n) && is_nominal(home)) hint_of(cx, n)->type_home = true;
    if (n->child && !is(n->child, "Type") && is_nominal(home) && is(bare_node(home->child), "Extension"))
        hint_of(cx, home)->direct_member = true;
    const Node *own = is(n, "Function") || is(n, "Subscript") || is(n, "Allocator") ? bare_node(kid(n, "Type")) : NULL;
    if (is(own, "DependentGenericType") && is_nominal(bare_node(n->child))) note_inverses(cx, n->child, own->child);
    if (is_nominal(n) && is(bare_node(n->child), "Extension")) {
        const Node *sig = nth(bare_node(n->child), 2);
        if (sig && only_inverses(sig)) hint_of(cx, n)->inverse_home = true;
    }
    if (is(n, "Extension") && !is(bare_node(nth(n, 1)), "Protocol")) note_inverses(cx, nth(n, 1), nth(n, 2));
    const Node *t = is(n, "ProtocolConformance") ? bare_node(n->child) : NULL;
    if (is(t, "DependentGenericType")) {
        const Node *type = bare_node(nth(t, 1));
        note_inverses(cx, is_bound(type) ? type->child : type, t->child);
    }
    for (const Node *k = n->child; k; k = k->next) note_signatures(cx, k);
}

static void note_assoc_names(Conv *c, const Node *n) {
    if (is(n, "DependentAssociatedTypeRef") && nth(n, 1) && is(n->child, "Identifier"))
        mk_assoc(c->cx, conv_protocol(c, nth(n, 1)), sv_from_cstr(n->child->text));
    for (const Node *k = n->child; k; k = k->next) note_assoc_names(c, k);
}

static void note_protocol(Conv *c, const Node *n) {
    Arena *a = c->cx->module->arena;
    if (is(n, "AssociatedTypeDescriptor")) {
        const Node *ref = n->child, *proto = nth(ref, 1);
        if (!is(ref, "DependentAssociatedTypeRef") || !proto || !is(ref->child, "Identifier")) return;
        MkDcl *p = mk(conv_protocol(c, proto));
        *ONE_PUSH(a, &p->reqs) = (DclReq){.kind = DCL_REQ_ASSOC_TYPE, .decl = mk_assoc(c->cx, &p->d, sv_from_cstr(ref->child->text))};
    } else if (is(n, "BaseConformanceDescriptor")) {
        MkDcl *p = mk(conv_protocol(c, n->child));
        *ONE_PUSH(a, &p->reqs) = (DclReq){.kind = DCL_REQ_BASE, .proto = conv_protocol(c, nth(n, 1))};
    } else if (is(n, "AssociatedConformanceDescriptor")) {
        MkDcl *p = mk(conv_protocol(c, n->child));
        const Ty *subject = ty_param(c->cx, 0, 0, false);
        for (const Node *k = nth(n, 1)->child; k; k = k->next) {
            const Node *ref = is(k, "DependentAssociatedTypeRef") ? k : kid(k, "DependentAssociatedTypeRef");
            if (!ref || !is(ref->child, "Identifier")) {
                c->skip = "path";
                return;
            }
            const Dcl *of = ref->child->next ? conv_protocol(c, ref->child->next) : &p->d;
            subject = ty_assoc(c->cx, subject, mk_assoc(c->cx, of, sv_from_cstr(ref->child->text)), NULL);
        }
        *ONE_PUSH(a, &p->reqs) = (DclReq){.kind = DCL_REQ_ASSOC_CONF, .subject = subject, .proto = conv_protocol(c, nth(n, 2))};
    }
}

void conv_facts(OneCx *cx, const Syms *syms) {
    for (uint32_t i = 0; i < syms->v.count; i++)
        if (syms->v.items[i].root) note_counts(cx, syms->v.items[i].root);
    for (uint32_t i = 0; i < syms->v.count; i++)
        if (syms->v.items[i].root) note_signatures(cx, syms->v.items[i].root);
    for (uint32_t i = 0; i < syms->v.count; i++) {
        Conv c = {.cx = cx};
        const Node *root = syms->v.items[i].root;
        if (!root) continue;
        if (is(root->child, "AssociatedTypeDescriptor") || is(root->child, "BaseConformanceDescriptor") ||
            is(root->child, "AssociatedConformanceDescriptor"))
            note_protocol(&c, root->child);
        note_assoc_names(&c, root);
    }
}
