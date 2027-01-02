/* sdk_image_ast.c: syntax trees to bytes and back. See sdk_image_ast.h. */
#include "sdk_image_ast.h"

#include <stdlib.h>
#include <sys/mman.h>

/* ---- Bytes ---- */

static void *grow_or_die(void *p, size_t size) {
    void *q = realloc(p, size);
    if (!q) { fprintf(stderr, "sdk image: out of memory\n"); exit(2); }
    return q;
}

static void bytes_reserve(SdkBytes *b, size_t more) {
    if (b->cap - b->len >= more) return;
    size_t cap = b->cap ? b->cap * 2 : 4096;
    while (cap - b->len < more) cap *= 2;
    b->data = grow_or_die(b->data, cap);
    b->cap = cap;
}

void sdk_bytes_put(SdkBytes *b, const void *data, size_t len) {
    bytes_reserve(b, len);
    if (len) memcpy(b->data + b->len, data, len);
    b->len += len;
}

void sdk_bytes_varint(SdkBytes *b, uint64_t v) {
    bytes_reserve(b, 10);
    while (v >= 0x80) {
        b->data[b->len++] = (uint8_t)(v | 0x80);
        v >>= 7;
    }
    b->data[b->len++] = (uint8_t)v;
}

bool sdk_read_varint(const uint8_t **p, const uint8_t *end, uint64_t *v) {
    uint64_t r = 0;
    for (unsigned shift = 0; shift < 64 && *p < end; shift += 7) {
        uint8_t byte = *(*p)++;
        if (shift == 63 && byte > 1) return false;
        r |= (uint64_t)(byte & 0x7f) << shift;
        if (!(byte & 0x80)) { *v = r; return true; }
    }
    return false;
}

StrView sdk_read_string(const char *strings, size_t size, uint32_t offset) {
    if (offset == 0 || offset >= size) return sv_empty();
    const uint8_t *p = (const uint8_t *)strings + offset, *end = (const uint8_t *)strings + size;
    uint8_t b0 = *p;
    if (b0 < 128u) {
        if ((size_t)b0 + 2u > (size_t)(end - p) || p[1u + b0] != 0) return sv_empty();
        return sv_make((const char *)(p + 1u), b0);
    }
    uint64_t len;
    if (!sdk_read_varint(&p, end, &len) || len >= (uint64_t)(end - p) || p[len] != 0) return sv_empty();
    return sv_make((const char *)p, (uint32_t)len);
}

/* ---- Nodes ---- */

#define NODES_RESERVED ((size_t)1 << 34)

bool sdk_nodes_init(SdkNodes *n) {
    memset(n, 0, sizeof(*n));
    void *p = mmap(NULL, NODES_RESERVED, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE | MAP_NORESERVE, -1, 0);
    if (p == MAP_FAILED) return false;
    n->base = p;
    n->cap = NODES_RESERVED;
    return true;
}

void sdk_nodes_free(SdkNodes *n) {
    if (n->base) munmap(n->base, n->cap);
    memset(n, 0, sizeof(*n));
}

void *sdk_nodes_alloc(SdkNodes *n, size_t size) {
    size = (size + 7) & ~(size_t)7;
    if (size > n->cap - n->used) return NULL;
    void *p = n->base + n->used;
    n->used += size;
    return p;
}

bool sdk_nodes_own(const SdkNodes *n, const void *node) {
    uintptr_t a = (uintptr_t)node, base = (uintptr_t)n->base;
    return base && a >= base + 8 && a < base + n->used && !(a & 7);
}

uint32_t sdk_nodes_id(const SdkNodes *n, const void *node) {
    if (!sdk_nodes_own(n, node)) return SDK_NONE;
    uint32_t id;
    memcpy(&id, (const uint8_t *)node - 8, sizeof(id));
    return id;
}

/* ---- Coder: one walk, two directions ---- */

typedef struct Coder {
    bool write, ok;
    bool detached;              /* bodies are read from or written to the second stream */
    const char *why;
    uint32_t depth, stmt_depth;
    SdkEncoder *e;              /* write */
    SdkBytes *out;
    const SdkDecoder *d;        /* read */
    const uint8_t *p, *end;
    const uint8_t *body_p, *body_end;
    AstExpr **bases;            /* the `chain_base` of each `#if` around the current node */
    uint32_t base_count, base_cap;
} Coder;

static void fail(Coder *c, const char *why) {
    if (c->ok) c->why = why;
    c->ok = false;
    c->p = c->end;
}

static bool enter(Coder *c) {
    if (c->ok && c->depth >= SDK_AST_MAX_DEPTH) fail(c, "the tree is nested too deeply");
    c->depth++;
    return c->ok;
}

static void leave(Coder *c) { c->depth--; }

static void *alloc(Coder *c, size_t size) {
    void *p = sdk_nodes_alloc(c->d->nodes, size);
    if (!p) fail(c, "no address space for nodes");
    return p;
}

/* A node with an id in front of it. */
static void *alloc_node(Coder *c, size_t size, uint32_t id) {
    uint8_t *p = alloc(c, size + 8);
    if (!p) return NULL;
    memcpy(p, &id, sizeof(id));
    return p + 8;
}

static uint8_t x_byte(Coder *c, uint8_t v) {
    if (c->write) { sdk_bytes_put(c->out, &v, 1); return v; }
    if (c->p >= c->end) { fail(c, "data ends early"); return 0; }
    return *c->p++;
}

static uint64_t x_num(Coder *c, uint64_t v) {
    if (c->write) { sdk_bytes_varint(c->out, v); return v; }
    if (!c->ok || !sdk_read_varint(&c->p, c->end, &v)) { fail(c, "bad number"); return 0; }
    return v;
}

static uint32_t x_u32(Coder *c, uint32_t v) {
    uint64_t r = x_num(c, v);
    if (r > UINT32_MAX) { fail(c, "bad number"); return 0; }
    return (uint32_t)r;
}

static uint32_t x_enum(Coder *c, uint32_t v, uint32_t max) {
    if (c->write && v > max) fail(c, "unknown kind");
    v = x_u32(c, v);
    if (v > max) { fail(c, "unknown kind"); return 0; }
    return v;
}

static void x_flags(Coder *c, bool *const *flags, uint32_t n) {
    uint32_t bits = 0;
    if (c->write)
        for (uint32_t i = 0; i < n; i++) bits |= (uint32_t)*flags[i] << i;
    bits = x_u32(c, bits);
    if (!c->write)
        for (uint32_t i = 0; i < n; i++) *flags[i] = (bits >> i) & 1;
}
#define X_FLAGS(c, ...) \
    x_flags(c, (bool *const[]){ __VA_ARGS__ }, (uint32_t)(sizeof((bool *const[]){ __VA_ARGS__ }) / sizeof(bool *)))

static uint32_t string_out(Coder *c, StrView s) {
    return s.len ? c->e->intern(c->e->ctx, s) : s.ptr != NULL;
}

static StrView string_in(const Coder *c, uint32_t v) {
    return v ? sdk_read_string(c->d->strings, c->d->strings_size, v) : (StrView){ NULL, 0 };
}

/* A string and one flag, in one number. */
static void x_str_flag(Coder *c, StrView *s, bool *flag) {
    uint64_t v = 0;
    if (c->write) v = (uint64_t)string_out(c, *s) << 1 | *flag;
    v = x_num(c, v);
    if (c->write) return;
    *flag = v & 1;
    v >>= 1;
    *s = string_in(c, v > UINT32_MAX ? 0 : (uint32_t)v);
}

static void x_str(Coder *c, StrView *s) {
    uint32_t v = x_u32(c, c->write ? string_out(c, *s) : 0);
    if (!c->write) *s = string_in(c, v);
}

/* The flag of the name says that a byte with rarer facts follows, and after it perhaps the module. */
static void x_ident(Coder *c, AstIdent *id) {
    bool has_module = id->module.len > 0, more = id->backticked || id->is_module || has_module;
    x_str_flag(c, &id->name, &more);
    if (!more) return;
    X_FLAGS(c, &id->backticked, &id->is_module, &has_module);
    if (has_module) x_str(c, &id->module);
}

/* The name of a type, with two more facts in the same byte that only expansion makes: images without them read the same. */
static void x_type_name(Coder *c, AstType *t) {
    AstIdent *id = &t->as.named.name;
    bool has_module = id->module.len > 0;
    bool more = id->backticked || id->is_module || has_module || t->as.named.of_property || t->as.named.is_module;
    x_str_flag(c, &id->name, &more);
    if (!more) return;
    X_FLAGS(c, &id->backticked, &id->is_module, &has_module, &t->as.named.of_property, &t->as.named.is_module);
    if (has_module) x_str(c, &id->module);
}

/* 0 for a NULL array, otherwise the count + 1. Every element takes a byte or more, so a count is
 * never larger than what is left. */
static uint32_t x_count(Coder *c, uint32_t n, bool *there) {
    if (c->write && n == UINT32_MAX) { fail(c, "too many elements"); return 0; }
    if (c->write && n && !*there) { fail(c, "elements without an array"); return 0; }
    uint32_t v = x_u32(c, *there ? n + 1 : 0);
    *there = v > 0;
    n = v ? v - 1 : 0;
    if (!c->write && n > (size_t)(c->end - c->p)) { fail(c, "bad count"); return 0; }
    return n;
}

#define X_LIST(c, items, count, each) do { \
        bool there_ = (c)->write && (items) != NULL; \
        (count) = x_count(c, count, &there_); \
        if (!(c)->write && there_ && (c)->ok) (items) = alloc(c, (size_t)(count) * sizeof(*(items))); \
        for (uint32_t i_ = 0; (c)->ok && i_ < (count); i_++) each(c, &(items)[i_]); \
    } while (0)

static void x_type(Coder *c, AstType **slot);
static void x_expr(Coder *c, AstExpr **slot);
static void x_pat(Coder *c, AstPattern **slot);
static void x_stmt(Coder *c, AstStmt **slot);
static void x_decl(Coder *c, AstDecl **slot);

/* The first byte of a node: kind + 1, or 0 for no node; then two flags. */
#define NODE_KIND  0x3fu
#define NODE_EXTRA 0x40u      /* type: a declaration id follows; expression: a fold_error */
#define NODE_MORE  0x80u      /* another node follows that has this one on its left */
#define NODE_BASE  0x3fu      /* as kind: the `chain_base` of a `#if` around this */
#define TYPE_VARIADIC 0x20u   /* in the first byte of a type, whose kind takes five bits */
_Static_assert(TYPE_ANY + 1 < TYPE_VARIADIC, "the kinds of types need the bit of TYPE_VARIADIC");

static void spine_push(SdkEncoder *e, const void *node) {
    if (e->spine_len == e->spine_cap) {
        e->spine_cap = e->spine_cap ? e->spine_cap * 2 : 256;
        e->spine = grow_or_die(e->spine, e->spine_cap * sizeof(*e->spine));
    }
    e->spine[e->spine_len++] = node;
}

/* ---- Shared parts ---- */

static void x_attr(Coder *c, AstAttr *a) {
    x_str_flag(c, &a->name, &a->has_args);
    x_str(c, &a->raw_args);
}

static void x_attrs(Coder *c, AstAttrList *l) { X_LIST(c, l->items, l->count, x_attr); }

static void x_generic_param(Coder *c, AstGenericParam *g) {
    x_ident(c, &g->name);
    X_FLAGS(c, &g->is_pack, &g->is_suppressed, &g->is_value);
    x_attrs(c, &g->attrs);
    x_type(c, &g->constraint);
}

static void x_req(Coder *c, AstGenericReq *r) {
    r->kind = (AstGenericReqKind)x_enum(c, r->kind, REQ_SAME_TYPE);
    x_type(c, &r->lhs);
    x_type(c, &r->rhs);
}

static void x_where(Coder *c, AstWhereClause *w) { X_LIST(c, w->reqs, w->req_count, x_req); }

static void x_generics(Coder *c, AstGenericClause *g) {
    X_LIST(c, g->params, g->param_count, x_generic_param);
    if (g->param_count) x_where(c, &g->where);
    else if (g->where.req_count) fail(c, "requirements without parameters");
}

static void x_param(Coder *c, AstParam *p) {
    x_attrs(c, &p->attrs);
    x_str_flag(c, &p->label, &p->is_variadic);
    x_ident(c, &p->name);
    x_type(c, &p->type);
    x_expr(c, &p->default_val);
    if (!c->write && p->default_val && p->default_val->kind == EXPR_POUND_EXPR) p->default_val->as.pound.is_default = true;
}

static void x_arg(Coder *c, AstCallArg *a) {
    x_str(c, &a->label);
    x_expr(c, &a->value);
}

static void x_trailer(Coder *c, AstTrailingClosure *t) {
    x_str(c, &t->label);
    x_expr(c, &t->closure);
}

/* A body that belongs to the declaration itself goes to the second stream. One inside of
 * statements or closures is part of them. */
static void x_body(Coder *c, AstStmt ***body, uint32_t *count, bool *has) {
    uint8_t bits = x_byte(c, c->write ? (uint8_t)(*has | (*body != NULL) << 1) : 0);
    if (bits > 3) fail(c, "bad body");
    if (!c->ok || bits == 0) return;
    if (c->stmt_depth > 0) {
        *has = bits & 1;
        X_LIST(c, *body, *count, x_stmt);
        return;
    }
    if (c->write) {
        SdkBytes *tree = c->out;
        c->out = &c->e->body;
        c->detached = true;
        X_LIST(c, *body, *count, x_stmt);
        c->out = tree;
    } else if (c->detached) {
        const uint8_t *p = c->p, *end = c->end;
        c->p = c->body_p;
        c->end = c->body_end;
        *has = bits & 1;
        X_LIST(c, *body, *count, x_stmt);
        c->body_p = c->p;
        c->p = c->ok ? p : end;
        c->end = end;
    }
}

static void x_accessor(Coder *c, AstAccessor *a) {
    x_str(c, &a->kind);
    x_ident(c, &a->param_name);
    x_attrs(c, &a->attrs);
    a->mods = x_num(c, a->mods);
    X_FLAGS(c, &a->is_async, &a->is_throws);
    x_type(c, &a->throws_type);
    x_body(c, &a->body, &a->body_count, &a->has_body);
}

static void x_binding(Coder *c, AstPatternBinding *b) {
    x_pat(c, &b->pattern);
    x_type(c, &b->type);
    x_expr(c, &b->init);
    X_FLAGS(c, &b->has_accessor_block);
    X_LIST(c, b->accessors, b->accessor_count, x_accessor);
}

static void x_enum_elem(Coder *c, AstEnumCaseElem *e) {
    x_ident(c, &e->name);
    X_FLAGS(c, &e->has_assoc_params);
    X_LIST(c, e->assoc_params, e->assoc_count, x_param);
    x_expr(c, &e->raw_value);
}

static void x_patterns(Coder *c, AstPattern ***patterns, AstExpr ***wheres, uint32_t *count) {
    bool conditions = c->write && *wheres;
    X_LIST(c, *patterns, *count, x_pat);
    X_FLAGS(c, &conditions);
    if (!conditions) return;
    if (!c->write && !(*wheres = alloc(c, *count * sizeof(**wheres)))) return;
    for (uint32_t i = 0; c->ok && i < *count; i++) x_expr(c, &(*wheres)[i]);
}

static void x_case(Coder *c, AstSwitchCase *s);

static void push_base(Coder *c, AstExpr *base) {
    if (c->base_count == c->base_cap) {
        c->base_cap = c->base_cap ? c->base_cap * 2 : 8;
        c->bases = grow_or_die(c->bases, c->base_cap * sizeof(AstExpr *));
    }
    c->bases[c->base_count++] = base;
}

static void x_clause(Coder *c, AstIfConfigClause *cl) {
    x_str(c, &cl->directive);
    x_expr(c, &cl->condition);
    X_LIST(c, cl->decls, cl->decl_count, x_decl);
    X_LIST(c, cl->stmts, cl->stmt_count, x_stmt);
    X_LIST(c, cl->cases, cl->case_count, x_case);
    x_expr(c, &cl->chain_base);
    push_base(c, cl->chain_base);
    x_expr(c, &cl->chain);
    c->base_count--;
}

static void x_clauses(Coder *c, AstIfConfigClause **clauses, uint32_t *count) { X_LIST(c, *clauses, *count, x_clause); }

static void x_case(Coder *c, AstSwitchCase *s) {
    if (!enter(c)) { leave(c); return; }
    X_FLAGS(c, &s->is_default, &s->is_unknown);
    x_patterns(c, &s->patterns, &s->where_clauses, &s->pattern_count);
    X_LIST(c, s->stmts, s->stmt_count, x_stmt);
    x_clauses(c, &s->if_config, &s->if_config_count);
    x_expr(c, &s->directive);
    leave(c);
}

static void x_cond(Coder *c, AstCondition *d) {
    d->kind = x_enum(c, d->kind, COND_AVAILABILITY);
    x_str_flag(c, &d->avail_text, &d->is_var);
    x_pat(c, &d->pattern);
    x_type(c, &d->type);
    x_expr(c, &d->expr);
}

static void x_catch(Coder *c, AstCatchClause *cc) {
    x_patterns(c, &cc->patterns, &cc->where_clauses, &cc->pattern_count);
    X_LIST(c, cc->body, cc->body_count, x_stmt);
}

static void x_capture(Coder *c, AstCaptureItem *i) {
    i->mods = x_num(c, i->mods);
    x_ident(c, &i->name);
    x_expr(c, &i->init);
}

/* ---- Types ---- */

static void x_tuple_type_elem(Coder *c, AstTupleTypeElem *e) {
    x_str(c, &e->label);
    x_type(c, &e->type);
}

/* One for each parameter. */
static void x_labels(Coder *c, StrView **labels, uint32_t count) {
    if (!c->write && c->ok) *labels = alloc(c, (size_t)count * sizeof(**labels));
    for (uint32_t i = 0; c->ok && i < count; i++) x_str(c, &(*labels)[i]);
}

static AstType **type_left(AstType *t) {
    switch (t->kind) {
        case TYPE_NAMED: return &t->as.named.base;
        case TYPE_OPTIONAL: case TYPE_IUO: case TYPE_ARRAY: case TYPE_OPAQUE: case TYPE_EXISTENTIAL:
        case TYPE_SUPPRESSED: case TYPE_PACK_EXPANSION: case TYPE_PACK_ELEMENT:
            return &t->as.unary.inner;
        case TYPE_ATTRIBUTED: return &t->as.attributed.inner;
        case TYPE_METATYPE: return &t->as.metatype.base;
        case TYPE_ERROR: case TYPE_DICT: case TYPE_INLINE_ARRAY: case TYPE_TUPLE: case TYPE_FUNC:
        case TYPE_COMPOSITION: case TYPE_SELF: case TYPE_ANY:
            return NULL;
    }
    return NULL;
}

static void x_type_fields(Coder *c, AstType *t) {
    switch (t->kind) {
        case TYPE_NAMED:
            x_type_name(c, t);
            X_LIST(c, t->as.named.generic_args, t->as.named.generic_arg_count, x_type);
            return;
        case TYPE_OPTIONAL: case TYPE_IUO: case TYPE_ARRAY: case TYPE_OPAQUE: case TYPE_EXISTENTIAL:
        case TYPE_SUPPRESSED: case TYPE_PACK_EXPANSION: case TYPE_PACK_ELEMENT:
        case TYPE_ERROR: case TYPE_SELF: case TYPE_ANY:
            return;
        case TYPE_DICT:
            x_type(c, &t->as.dict.key);
            x_type(c, &t->as.dict.value);
            return;
        case TYPE_INLINE_ARRAY:
            x_expr(c, &t->as.inline_array.count_expr);
            x_type(c, &t->as.inline_array.elem_type);
            return;
        case TYPE_TUPLE:
            X_LIST(c, t->as.tuple.elems, t->as.tuple.elem_count, x_tuple_type_elem);
            return;
        case TYPE_FUNC: {
            bool has_labels = t->as.func.labels != NULL;
            X_FLAGS(c, &t->as.func.is_async, &t->as.func.is_throws, &has_labels);
            X_LIST(c, t->as.func.params, t->as.func.param_count, x_type);
            if (has_labels) x_labels(c, &t->as.func.labels, t->as.func.param_count);
            x_type(c, &t->as.func.throws_type);
            x_type(c, &t->as.func.ret_type);
            return;
        }
        case TYPE_COMPOSITION:
            X_LIST(c, t->as.comp.types, t->as.comp.type_count, x_type);
            return;
        case TYPE_ATTRIBUTED:
            x_attrs(c, &t->as.attributed.attrs);
            if (c->write && t->as.attributed.specifier.len && !t->as.attributed.specifier_count) {
                fail(c, "a type whose list of specifiers is not set");
                return;
            }
            X_LIST(c, t->as.attributed.specifiers, t->as.attributed.specifier_count, x_str);
            if (!c->write && t->as.attributed.specifier_count && c->ok) t->as.attributed.specifier = t->as.attributed.specifiers[0];
            return;
        case TYPE_METATYPE:
            X_FLAGS(c, &t->as.metatype.is_protocol);
            return;
    }
    fail(c, "unknown kind of type");
}

static void write_type(Coder *c, AstType *t) {
    SdkEncoder *e = c->e;
    uint32_t start = e->spine_len;
    while (t) {
        spine_push(e, t);
        AstType **left = type_left(t);
        t = left ? *left : NULL;
    }
    if (e->spine_len == start) x_byte(c, 0);
    while (c->ok && e->spine_len > start) {
        memcpy(&t, &e->spine[--e->spine_len], sizeof(t));
        if ((unsigned)t->kind > TYPE_ANY) { fail(c, "unknown kind of type"); break; }
        uint32_t id = e->type_decl ? e->type_decl(e->build, t) : SDK_NONE;
        x_byte(c, (uint8_t)((t->kind + 1) | (t->is_variadic ? TYPE_VARIADIC : 0) | (id ? NODE_EXTRA : 0) |
                            (e->spine_len > start ? NODE_MORE : 0)));
        if (id) x_u32(c, id);
        x_type_fields(c, t);
    }
    e->spine_len = start;
}

static AstType *read_type(Coder *c) {
    AstType *left = NULL;
    for (;;) {
        uint8_t b = x_byte(c, 0);
        uint32_t kind = b & NODE_KIND & ~TYPE_VARIADIC;
        if (!c->ok || (b == 0 && !left)) return NULL;
        if (kind == 0 || kind > TYPE_ANY + 1) { fail(c, "unknown kind of type"); return NULL; }
        AstType *t = alloc_node(c, sizeof(*t), b & NODE_EXTRA ? x_u32(c, 0) : SDK_NONE);
        if (!t) return NULL;
        t->kind = (AstTypeKind)(kind - 1);
        t->is_variadic = b & TYPE_VARIADIC;
        AstType **slot = type_left(t);
        if (left && !slot) { fail(c, "misplaced type"); return NULL; }
        if (slot) *slot = left;
        x_type_fields(c, t);
        left = t;
        if (!(b & NODE_MORE)) return t;
    }
}

static void x_type(Coder *c, AstType **slot) {
    if (enter(c)) {
        if (c->write) write_type(c, *slot);
        else *slot = read_type(c);
    }
    leave(c);
}

/* ---- Patterns ---- */

static void x_tuple_pat_elem(Coder *c, AstTuplePatElem *e) {
    x_str(c, &e->label);
    x_pat(c, &e->pat);
}

static void x_pat_fields(Coder *c, AstPattern *p) {
    switch (p->kind) {
        case PAT_ERROR: case PAT_WILDCARD: return;
        case PAT_IDENT: x_ident(c, &p->as.ident); return;
        case PAT_VALUE_BINDING:
            X_FLAGS(c, &p->as.binding.is_var, &p->as.binding.is_inout);
            x_pat(c, &p->as.binding.inner);
            return;
        case PAT_TUPLE: X_LIST(c, p->as.tuple.elems, p->as.tuple.elem_count, x_tuple_pat_elem); return;
        case PAT_ENUM_CASE:
            x_type(c, &p->as.enum_case.type);
            x_ident(c, &p->as.enum_case.case_name);
            x_pat(c, &p->as.enum_case.sub_pat);
            return;
        case PAT_OPTIONAL: x_pat(c, &p->as.optional.inner); return;
        case PAT_IS:
            x_pat(c, &p->as.is_pat.sub);
            x_type(c, &p->as.is_pat.type);
            return;
        case PAT_EXPR: x_expr(c, &p->as.expr_pat.expr); return;
    }
    fail(c, "unknown kind of pattern");
}

static void x_pat(Coder *c, AstPattern **slot) {
    if (enter(c)) {
        uint8_t b = x_byte(c, c->write && *slot ? (uint8_t)(((unsigned)(*slot)->kind & 0x7f) + 1) : 0);
        if (b > PAT_EXPR + 1) fail(c, "unknown kind of pattern");
        if (!c->write && c->ok && b) {
            *slot = alloc(c, sizeof(**slot));
            if (*slot) (*slot)->kind = (AstPatternKind)(b - 1);
        }
        if (c->ok && b) x_pat_fields(c, *slot);
    }
    leave(c);
}

/* ---- Statements ---- */

static void x_if_fields(Coder *c, AstStmt *s) {
    X_LIST(c, s->as.if_stmt.conds, s->as.if_stmt.cond_count, x_cond);
    X_LIST(c, s->as.if_stmt.then_body, s->as.if_stmt.then_count, x_stmt);
    X_LIST(c, s->as.if_stmt.else_body, s->as.if_stmt.else_count, x_stmt);
}

/* `else if` can go on for thousands of links. */
static void x_if(Coder *c, AstStmt *s) {
    for (;;) {
        x_if_fields(c, s);
        AstStmt **next = &s->as.if_stmt.else_if;
        bool link = c->write && *next && (*next)->kind == STMT_IF;
        X_FLAGS(c, &link);
        if (!c->ok) return;
        if (!link) { x_stmt(c, next); return; }
        if (!c->write) {
            *next = alloc(c, sizeof(**next));
            if (!*next) return;
            (*next)->kind = STMT_IF;
        }
        s = *next;
    }
}

static void x_for(Coder *c, AstStmt *s) {
    X_FLAGS(c, &s->as.for_in.is_case, &s->as.for_in.is_try, &s->as.for_in.is_await, &s->as.for_in.is_unsafe);
    x_pat(c, &s->as.for_in.pattern);
    x_type(c, &s->as.for_in.type);
    x_expr(c, &s->as.for_in.sequence);
    x_expr(c, &s->as.for_in.where_expr);
    X_LIST(c, s->as.for_in.body, s->as.for_in.body_count, x_stmt);
}

static void x_stmt_fields(Coder *c, AstStmt *s) {
    switch (s->kind) {
        case STMT_ERROR: case STMT_FALLTHROUGH: return;
        case STMT_DECL: x_decl(c, &s->as.decl); return;
        case STMT_EXPR: case STMT_RETURN: case STMT_THROW: x_expr(c, &s->as.expr); return;
        case STMT_BREAK: case STMT_CONTINUE: x_ident(c, &s->as.label); return;
        case STMT_DEFER: X_LIST(c, s->as.block.body, s->as.block.body_count, x_stmt); return;
        case STMT_IF: case STMT_GUARD: x_if(c, s); return;
        case STMT_SWITCH:
            x_expr(c, &s->as.switch_stmt.subject);
            X_LIST(c, s->as.switch_stmt.cases, s->as.switch_stmt.case_count, x_case);
            return;
        case STMT_FOR_IN: x_for(c, s); return;
        case STMT_WHILE:
            X_LIST(c, s->as.while_stmt.conds, s->as.while_stmt.cond_count, x_cond);
            X_LIST(c, s->as.while_stmt.body, s->as.while_stmt.body_count, x_stmt);
            return;
        case STMT_REPEAT_WHILE:
            X_LIST(c, s->as.repeat_while.body, s->as.repeat_while.body_count, x_stmt);
            x_expr(c, &s->as.repeat_while.cond);
            return;
        case STMT_DO:
            x_type(c, &s->as.do_stmt.throws_type);
            X_LIST(c, s->as.do_stmt.body, s->as.do_stmt.body_count, x_stmt);
            X_LIST(c, s->as.do_stmt.catches, s->as.do_stmt.catch_count, x_catch);
            return;
        case STMT_LABELED:
            x_ident(c, &s->as.labeled.label);
            x_stmt(c, &s->as.labeled.stmt);
            return;
        case STMT_IF_CONFIG: x_clauses(c, &s->as.if_config.clauses, &s->as.if_config.clause_count); return;
    }
    fail(c, "unknown kind of statement");
}

static void x_stmt(Coder *c, AstStmt **slot) {
    c->stmt_depth++;
    if (enter(c)) {
        uint8_t b = x_byte(c, c->write && *slot ? (uint8_t)(((unsigned)(*slot)->kind & 0x7f) + 1) : 0);
        if (b > STMT_IF_CONFIG + 1) fail(c, "unknown kind of statement");
        if (!c->write && c->ok && b) {
            *slot = alloc(c, sizeof(**slot));
            if (*slot) (*slot)->kind = (AstStmtKind)(b - 1);
        }
        if (c->ok && b) x_stmt_fields(c, *slot);
    }
    leave(c);
    c->stmt_depth--;
}

/* ---- Expressions ---- */

static AstExpr **expr_left(AstExpr *e) {
    switch (e->kind) {
        case EXPR_MEMBER: return &e->as.member.base;
        case EXPR_OPTIONAL_CHAIN: case EXPR_FORCE_UNWRAP: case EXPR_AWAIT: case EXPR_UNSAFE:
        case EXPR_CONSUME: case EXPR_COPY: case EXPR_EACH: case EXPR_REPEAT: case EXPR_INOUT:
            return &e->as.unary.inner;
        case EXPR_CALL: case EXPR_SUBSCRIPT: return &e->as.call.callee;
        case EXPR_SPECIALIZE: return &e->as.specialize.base;
        case EXPR_PREFIX: case EXPR_POSTFIX: case EXPR_BINARY: case EXPR_ASSIGN: return &e->as.op_expr.lhs;
        case EXPR_TERNARY: return &e->as.ternary.cond;
        case EXPR_CAST: return &e->as.cast.expr;
        case EXPR_TRY: return &e->as.try_expr.expr;
        case EXPR_IF_CONFIG: return &e->as.if_config.base;
        case EXPR_ERROR: case EXPR_INT: case EXPR_FLOAT: case EXPR_STRING: case EXPR_STRING_INTERP:
        case EXPR_REGEX: case EXPR_BOOL: case EXPR_NIL: case EXPR_IDENT: case EXPR_IMPLICIT_MEMBER:
        case EXPR_SELF: case EXPR_SUPER: case EXPR_WILDCARD: case EXPR_CLOSURE: case EXPR_TUPLE:
        case EXPR_ARRAY: case EXPR_DICT: case EXPR_KEYPATH: case EXPR_POUND_EXPR: case EXPR_IF:
        case EXPR_SWITCH: case EXPR_DO: case EXPR_TYPE:
            return NULL;
    }
    return NULL;
}

static void x_closure_param(Coder *c, AstClosureParam *p) {
    x_attrs(c, &p->attrs);
    x_ident(c, &p->first_name);
    x_ident(c, &p->second_name);
    X_FLAGS(c, &p->is_variadic);
    x_type(c, &p->type);
}

static void x_closure(Coder *c, AstExpr *e) {
    X_FLAGS(c, &e->as.closure.is_async, &e->as.closure.is_throws);
    x_attrs(c, &e->as.closure.attrs);
    X_LIST(c, e->as.closure.captures, e->as.closure.capture_count, x_capture);
    X_LIST(c, e->as.closure.params, e->as.closure.param_count, x_closure_param);
    x_type(c, &e->as.closure.throws_type);
    x_type(c, &e->as.closure.ret_type);
    X_LIST(c, e->as.closure.body, e->as.closure.body_count, x_stmt);
}

static void x_dict_elem(Coder *c, AstDictElem *d) {
    x_expr(c, &d->key);
    x_expr(c, &d->value);
}

static void x_keypath_comp(Coder *c, AstKeyPathComp *k) {
    enum { KINDS = KEYPATH_FORCE_UNWRAP + 1 };          /* a mark behind a dot counts as a kind of its own */
    const uint32_t kind = x_enum(c, (uint32_t)k->kind + (k->after_dot ? KINDS : 0u), 2u * KINDS - 1u);
    k->kind = (AstKeyPathCompKind)(kind % KINDS);
    k->after_dot = kind >= KINDS;
    x_ident(c, &k->name);
    X_LIST(c, k->args, k->arg_count, x_arg);
    X_LIST(c, k->type_args, k->type_arg_count, x_type);
}

static void x_expr_fields(Coder *c, AstExpr *e) {
    switch (e->kind) {
        case EXPR_ERROR: case EXPR_NIL: case EXPR_SELF: case EXPR_SUPER: case EXPR_WILDCARD:
        case EXPR_OPTIONAL_CHAIN: case EXPR_FORCE_UNWRAP: case EXPR_AWAIT: case EXPR_UNSAFE:
        case EXPR_CONSUME: case EXPR_COPY: case EXPR_EACH: case EXPR_REPEAT: case EXPR_INOUT:
            return;
        case EXPR_INT: case EXPR_FLOAT: case EXPR_STRING: case EXPR_REGEX: x_str(c, &e->as.lit); return;
        case EXPR_STRING_INTERP: X_LIST(c, e->as.interp.parts, e->as.interp.part_count, x_expr); return;
        case EXPR_BOOL: X_FLAGS(c, &e->as.bool_val); return;
        case EXPR_IDENT: case EXPR_IMPLICIT_MEMBER: x_ident(c, &e->as.ident); return;
        case EXPR_MEMBER: x_ident(c, &e->as.member.member); return;
        case EXPR_CALL: case EXPR_SUBSCRIPT:
            X_LIST(c, e->as.call.args, e->as.call.arg_count, x_arg);
            X_LIST(c, e->as.call.trailers, e->as.call.trailer_count, x_trailer);
            return;
        case EXPR_SPECIALIZE: X_LIST(c, e->as.specialize.type_args, e->as.specialize.type_arg_count, x_type); return;
        case EXPR_PREFIX: case EXPR_POSTFIX: case EXPR_BINARY: case EXPR_ASSIGN:
            x_str(c, &e->as.op_expr.op);
            x_expr(c, &e->as.op_expr.rhs);
            return;
        case EXPR_TERNARY:
            x_expr(c, &e->as.ternary.then_expr);
            x_expr(c, &e->as.ternary.else_expr);
            return;
        case EXPR_CAST:
            x_str(c, &e->as.cast.op);
            x_type(c, &e->as.cast.type);
            return;
        case EXPR_TRY: x_str(c, &e->as.try_expr.qualifier); return;
        case EXPR_CLOSURE: x_closure(c, e); return;
        case EXPR_TUPLE: X_LIST(c, e->as.tuple.elems, e->as.tuple.elem_count, x_arg); return;
        case EXPR_ARRAY: X_LIST(c, e->as.array.elems, e->as.array.elem_count, x_expr); return;
        case EXPR_DICT: X_LIST(c, e->as.dict.elems, e->as.dict.elem_count, x_dict_elem); return;
        case EXPR_KEYPATH:
            x_type(c, &e->as.keypath.root_type);
            x_str(c, &e->as.keypath.path_raw);
            X_LIST(c, e->as.keypath.comps, e->as.keypath.comp_count, x_keypath_comp);
            return;
        case EXPR_POUND_EXPR:
            x_str(c, &e->as.pound.name);
            if (c->write && e->as.pound.generic_arg_count) fail(c, "a macro with generic arguments");
            X_LIST(c, e->as.pound.args, e->as.pound.arg_count, x_arg);
            X_LIST(c, e->as.pound.trailers, e->as.pound.trailer_count, x_trailer);
            return;
        case EXPR_IF: case EXPR_SWITCH: case EXPR_DO: x_stmt(c, &e->as.stmt_expr.stmt); return;
        case EXPR_IF_CONFIG: x_clauses(c, &e->as.if_config.clauses, &e->as.if_config.clause_count); return;
        case EXPR_TYPE: x_type(c, &e->as.type_expr.type); return;
    }
    fail(c, "unknown kind of expression");
}

/* How many `#if` further out the base is, plus 1; 0: not a base. */
static uint32_t base_index(const Coder *c, const AstExpr *e) {
    for (uint32_t i = c->base_count; i-- > 0;)
        if (c->bases[i] == e) return c->base_count - i;
    return 0;
}

static void write_expr(Coder *c, AstExpr *x) {
    SdkEncoder *e = c->e;
    uint32_t start = e->spine_len, base = 0;
    while (x) {
        spine_push(e, x);
        if ((base = base_index(c, x))) break;
        AstExpr **left = expr_left(x);
        x = left ? *left : NULL;
    }
    if (e->spine_len == start) x_byte(c, 0);
    for (; c->ok && e->spine_len > start; base = 0) {
        memcpy(&x, &e->spine[--e->spine_len], sizeof(x));
        uint8_t more = e->spine_len > start ? NODE_MORE : 0;
        if (base) {
            x_byte(c, NODE_BASE | more);
            x_u32(c, base);
            continue;
        }
        if ((unsigned)x->kind > EXPR_TYPE) { fail(c, "unknown kind of expression"); break; }
        x_byte(c, (uint8_t)((x->kind + 1) | (x->fold_error ? NODE_EXTRA : 0) | more));
        if (x->fold_error) {
            StrView why = sv_from_cstr(x->fold_error);
            x_str(c, &why);
        }
        x_expr_fields(c, x);
    }
    e->spine_len = start;
}

static AstExpr *read_base(Coder *c) {
    uint32_t i = x_u32(c, 0);
    AstExpr *base = i > 0 && i <= c->base_count ? c->bases[c->base_count - i] : NULL;
    if (!base) fail(c, "misplaced base of a condition");
    return base;
}

static AstExpr *read_node(Coder *c, uint8_t b, AstExpr *left) {
    uint32_t kind = b & NODE_KIND;
    if (kind == 0 || kind > EXPR_TYPE + 1) { fail(c, "unknown kind of expression"); return NULL; }
    AstExpr *e = alloc(c, sizeof(*e));
    if (!e) return NULL;
    e->kind = (AstExprKind)(kind - 1);
    if (b & NODE_EXTRA) {
        StrView why = sv_empty();
        x_str(c, &why);
        e->fold_error = why.ptr;
    }
    AstExpr **slot = expr_left(e);
    if (left && !slot) { fail(c, "misplaced expression"); return NULL; }
    if (slot) *slot = left;
    x_expr_fields(c, e);
    return e;
}

static AstExpr *read_expr(Coder *c) {
    AstExpr *left = NULL;
    for (;;) {
        uint8_t b = x_byte(c, 0);
        if (!c->ok || (b == 0 && !left)) return NULL;
        left = (b & NODE_KIND) == NODE_BASE && !left ? read_base(c) : read_node(c, b, left);
        if (!c->ok || !(b & NODE_MORE)) return left;
    }
}

static void x_expr(Coder *c, AstExpr **slot) {
    if (enter(c)) {
        if (c->write) write_expr(c, *slot);
        else *slot = read_expr(c);
    }
    leave(c);
}

/* ---- Declarations ---- */

static void x_type_decl(Coder *c, AstDecl *d) {
    x_ident(c, &d->as.type_decl.name);
    x_type(c, &d->as.type_decl.ext_type);
    x_generics(c, &d->as.type_decl.generics);
    X_LIST(c, d->as.type_decl.inherits, d->as.type_decl.inherit_count, x_type);
    x_where(c, &d->as.type_decl.where_clause);
    if (c->depth > 1) X_LIST(c, d->as.type_decl.members, d->as.type_decl.member_count, x_decl);
}

static void x_func_decl(Coder *c, AstDecl *d) {
    x_ident(c, &d->as.func_decl.name);
    x_str(c, &d->as.func_decl.failable);
    x_generics(c, &d->as.func_decl.generics);
    X_LIST(c, d->as.func_decl.params, d->as.func_decl.param_count, x_param);
    x_generics(c, &d->as.func_decl.ret_generics);
    x_type(c, &d->as.func_decl.ret_type);
    x_type(c, &d->as.func_decl.throws_type);
    x_where(c, &d->as.func_decl.where_clause);
    x_body(c, &d->as.func_decl.body, &d->as.func_decl.body_count, &d->as.func_decl.has_body);
    X_LIST(c, d->as.func_decl.accessors, d->as.func_decl.accessor_count, x_accessor);
}

static void x_alias_decl(Coder *c, AstDecl *d) {
    x_ident(c, &d->as.alias_decl.name);
    x_generics(c, &d->as.alias_decl.generics);
    X_LIST(c, d->as.alias_decl.inherits, d->as.alias_decl.inherit_count, x_type);
    x_where(c, &d->as.alias_decl.where_clause);
    x_type(c, &d->as.alias_decl.aliased_type);
}

static void x_precedence_decl(Coder *c, AstDecl *d) {
    x_ident(c, &d->as.precedence_decl.name);
    x_str(c, &d->as.precedence_decl.body_raw);
    x_str_flag(c, &d->as.precedence_decl.associativity, &d->as.precedence_decl.is_assignment);
    X_LIST(c, d->as.precedence_decl.higher_than, d->as.precedence_decl.higher_count, x_str);
    X_LIST(c, d->as.precedence_decl.lower_than, d->as.precedence_decl.lower_count, x_str);
}

static void x_macro_decl(Coder *c, AstDecl *d) {
    x_ident(c, &d->as.macro_decl.name);
    x_generics(c, &d->as.macro_decl.generics);
    X_LIST(c, d->as.macro_decl.params, d->as.macro_decl.param_count, x_param);
    x_type(c, &d->as.macro_decl.ret_type);
    x_expr(c, &d->as.macro_decl.init);
    x_where(c, &d->as.macro_decl.where_clause);
    if (d->as.macro_decl.more_attrs) fail(c, "attributes that a #if continues"); /* only before the branches are chosen */
}

static void x_decl_fields(Coder *c, AstDecl *d) {
    x_attrs(c, &d->attrs);
    d->mods = x_num(c, d->mods);
    switch (d->kind) {
        case DECL_ERROR: return;
        case DECL_IMPORT:
            x_str(c, &d->as.import_decl.import_kind);
            x_str(c, &d->as.import_decl.path);
            return;
        case DECL_STRUCT: case DECL_CLASS: case DECL_ACTOR: case DECL_ENUM: case DECL_PROTOCOL: case DECL_EXTENSION:
            x_type_decl(c, d);
            return;
        case DECL_ENUM_CASE:
            X_FLAGS(c, &d->as.enum_case.is_indirect);
            X_LIST(c, d->as.enum_case.elems, d->as.enum_case.elem_count, x_enum_elem);
            return;
        case DECL_FUNC: case DECL_INIT: case DECL_DEINIT: case DECL_SUBSCRIPT: x_func_decl(c, d); return;
        case DECL_VAR: case DECL_LET:
            X_LIST(c, d->as.var_decl.bindings, d->as.var_decl.binding_count, x_binding);
            return;
        case DECL_TYPEALIAS: case DECL_ASSOCIATEDTYPE: x_alias_decl(c, d); return;
        case DECL_PRECEDENCEGROUP: x_precedence_decl(c, d); return;
        case DECL_OPERATOR:
            x_str(c, &d->as.operator_decl.op);
            x_ident(c, &d->as.operator_decl.precedence_group);
            return;
        case DECL_MACRO: x_macro_decl(c, d); return;
        case DECL_POUND_EXPR: x_expr(c, &d->as.pound_decl.expr); return;
        case DECL_IF_CONFIG: x_clauses(c, &d->as.if_config.clauses, &d->as.if_config.clause_count); return;
        case DECL_STMT: x_stmt(c, &d->as.stmt_decl.stmt); return;
    }
    fail(c, "unknown kind of declaration");
}

static void x_decl_id(Coder *c, AstDecl **slot, SdkDeclId id) {
    if (enter(c)) {
        uint8_t b = x_byte(c, c->write && *slot ? (uint8_t)(((unsigned)(*slot)->kind & 0x7f) + 1) : 0);
        if (b > DECL_STMT + 1) fail(c, "unknown kind of declaration");
        if (!c->write && c->ok && b) {
            *slot = alloc_node(c, sizeof(**slot), id);
            if (*slot) (*slot)->kind = (AstDeclKind)(b - 1);
        }
        if (c->ok && b) x_decl_fields(c, *slot);
    }
    leave(c);
}

static void x_decl(Coder *c, AstDecl **slot) { x_decl_id(c, slot, SDK_NONE); }

/* ---- Generic signatures ---- */

static void x_env_param(Coder *c, SdkGenericParam *p) {
    StrView name = c->write ? sv_from_cstr(p->name) : sv_empty();
    x_str_flag(c, &name, &p->is_pack);
    if (!c->write) p->name = name.ptr;
    p->depth = (uint16_t)x_enum(c, p->depth, UINT16_MAX);
    p->index = (uint16_t)x_enum(c, p->index, UINT16_MAX);
}

static void x_env_req(Coder *c, SdkRequirement *r) {
    AstType *subject, *other;
    memcpy(&subject, &r->subject, sizeof(subject));
    memcpy(&other, &r->other, sizeof(other));
    r->kind = (SdkRequirementKind)x_enum(c, r->kind, SDK_REQ_NOT_ESCAPABLE);
    x_type(c, &subject);
    x_type(c, &other);
    r->decl = x_u32(c, r->decl);
    StrView symbol = r->symbol ? sv_from_cstr(r->symbol) : (StrView){ NULL, 0 };
    x_str(c, &symbol);
    if (c->write) return;
    r->symbol = symbol.ptr;
    r->subject = subject;
    r->other = other;
}

static void x_env(Coder *c, SdkBuildGenerics *g) {
    X_LIST(c, g->params, g->param_count, x_env_param);
    X_LIST(c, g->requirements, g->requirement_count, x_env_req);
}

/* ---- Interface ---- */

bool sdk_generics_encode(SdkEncoder *e, const SdkBuildGenerics *g, const char **why) {
    SdkBuildGenerics copy = *g;
    Coder c = { .write = true, .ok = true, .e = e, .out = &e->tree };
    x_env(&c, &copy);
    free(c.bases);
    *why = c.why;
    return c.ok;
}

SdkGenerics *sdk_generics_decode(const SdkDecoder *d, const uint8_t *data, size_t size) {
    SdkBuildGenerics g = {0};
    Coder c = { .ok = true, .d = d, .p = data, .end = data + size };
    x_env(&c, &g);
    free(c.bases);
    SdkGenerics *out = c.ok && c.p == c.end ? sdk_nodes_alloc(d->nodes, sizeof(*out)) : NULL;
    if (out) *out = (SdkGenerics){ g.params, g.param_count, g.requirements, g.requirement_count };
    return out;
}

static bool pick_element(AstDecl *d, uint32_t element) {
    if (d->kind == DECL_VAR || d->kind == DECL_LET) {
        if (element >= d->as.var_decl.binding_count) return false;
        d->as.var_decl.bindings += element;
        d->as.var_decl.binding_count = 1;
    } else if (d->kind == DECL_ENUM_CASE) {
        if (element >= d->as.enum_case.elem_count) return false;
        d->as.enum_case.elems += element;
        d->as.enum_case.elem_count = 1;
    }
    return true;
}

/* ---- Every field is stored ----
 * The build ends here when a struct of compiler/ast.h gets a field that is not in its list. Then add
 * the field to the function that reads and writes the struct (x_... above), to the generator and to
 * the comparer in tests/test_sdk_image.c, raise SDK_IMG_VERSION, and add a value to the list here.
 * The lists go by position, so that a field in the padding is noticed too. A new struct is noticed by
 * the field that leads to it, and then needs a list of its own. */

#pragma clang diagnostic push
#pragma clang diagnostic error "-Wmissing-field-initializers"
#pragma clang diagnostic error "-Wexcess-initializers"
#pragma clang diagnostic error "-Wint-conversion"
#define FIELDS(type, ...) { const type all_ = { __VA_ARGS__ }; (void)all_; }
#define NODE(type, member, ...) { const type all_ = { .as.member = { __VA_ARGS__ } }; (void)all_; }
#define S {0}                                      /* a struct, which has a list of its own */

static void __attribute__((unused)) all_fields(void) {
    FIELDS(AstIdent, S, S, S, false, false)                                   /* x_ident; not loc */
    FIELDS(AstAttr, S, S, false, S)                                     /* x_attr; not loc */
    FIELDS(AstAttrList, NULL, 0)
    FIELDS(AstGenericParam, S, NULL, false, false, false, S)
    FIELDS(AstGenericReq, REQ_CONFORM, NULL, NULL)
    FIELDS(AstGenericClause, NULL, 0, S)
    FIELDS(AstWhereClause, NULL, 0)
    FIELDS(AstParam, S, S, S, NULL, NULL, false)
    FIELDS(AstCallArg, S, NULL, S)
    FIELDS(AstTrailingClosure, S, NULL)
    FIELDS(AstAccessor, S, S, S, S, 0, false, false, NULL, NULL, 0, S, false, false)    /* not loc, body_end, of_wrapper */
    FIELDS(AstPatternBinding, NULL, NULL, NULL, NULL, 0, false, false, false, false, NULL)   /* the last four are never in an image */
    FIELDS(AstEnumCaseElem, S, NULL, 0, false, NULL)
    FIELDS(AstIfConfigClause, S, NULL, NULL, 0, NULL, 0, S, NULL, 0, NULL, NULL)
    FIELDS(AstCondition, COND_EXPR, false, NULL, NULL, NULL, S, S)
    FIELDS(AstSwitchCase, false, false, NULL, NULL, 0, NULL, 0, NULL, 0, S, NULL)
    FIELDS(AstCatchClause, NULL, NULL, 0, NULL, 0, S, S)                 /* not brace */
    FIELDS(AstCaptureItem, 0, S, NULL)
    FIELDS(AstTupleTypeElem, S, NULL)
    FIELDS(AstTuplePatElem, S, NULL)
    FIELDS(AstDictElem, NULL, NULL)
    FIELDS(AstClosureParam, S, S, S, NULL, false)
    FIELDS(AstKeyPathComp, KEYPATH_MEMBER, S, S, NULL, 0, NULL, 0, false)

    FIELDS(AstDecl, DECL_ERROR, S, S, S, 0, S)                               /* not loc, text */
    NODE(AstDecl, import_decl, S, S)
    NODE(AstDecl, type_decl, S, S, NULL, 0, S, NULL, 0, NULL, S, false) /* not open, lowered actor storage */
    NODE(AstDecl, enum_case, false, NULL, 0)
    NODE(AstDecl, func_decl, S, S, S, NULL, 0, S, NULL, NULL, S, NULL, 0, S, false, false, false, NULL, NULL, NULL, 0) /* not body_end, memberwise or synthesized actor members */
    NODE(AstDecl, var_decl, NULL, 0)
    NODE(AstDecl, alias_decl, S, S, NULL, 0, S, NULL)
    NODE(AstDecl, precedence_decl, S, S, S, false, NULL, 0, NULL, 0)
    NODE(AstDecl, operator_decl, S, S)
    NODE(AstDecl, macro_decl, S, S, NULL, 0, NULL, NULL, S, NULL)        /* not more_attrs */
    NODE(AstDecl, pound_decl, NULL)
    NODE(AstDecl, if_config, NULL, 0)
    NODE(AstDecl, stmt_decl, NULL)

    FIELDS(AstType, TYPE_ERROR, S, false, S)
    NODE(AstType, named, NULL, S, NULL, 0, false, false)
    NODE(AstType, unary, NULL)
    NODE(AstType, dict, NULL, NULL)
    NODE(AstType, inline_array, NULL, NULL)
    NODE(AstType, tuple, NULL, 0)
    NODE(AstType, func, NULL, NULL, 0, false, false, NULL, NULL)
    NODE(AstType, comp, NULL, 0)
    NODE(AstType, attributed, S, S, NULL, 0, NULL)
    NODE(AstType, metatype, NULL, false)

    FIELDS(AstPattern, PAT_ERROR, S, S)
    NODE(AstPattern, binding, false, false, NULL)
    NODE(AstPattern, tuple, NULL, 0)
    NODE(AstPattern, enum_case, NULL, S, NULL)
    NODE(AstPattern, optional, NULL)
    NODE(AstPattern, is_pat, NULL, NULL)
    NODE(AstPattern, expr_pat, NULL)

    FIELDS(AstStmt, STMT_ERROR, S, S, S)                                /* not end */
    NODE(AstStmt, block, NULL, 0)
    NODE(AstStmt, if_stmt, NULL, 0, NULL, 0, NULL, NULL, 0, S)              /* not else_end */
    NODE(AstStmt, switch_stmt, NULL, NULL, 0)
    NODE(AstStmt, for_in, false, false, false, false, NULL, NULL, NULL, NULL, 0, NULL)
    NODE(AstStmt, while_stmt, NULL, 0, NULL, 0)
    NODE(AstStmt, repeat_while, NULL, 0, NULL)
    NODE(AstStmt, do_stmt, NULL, NULL, 0, NULL, 0)
    NODE(AstStmt, labeled, S, NULL)
    NODE(AstStmt, if_config, NULL, 0)

    FIELDS(AstExpr, EXPR_ERROR, S, S, NULL)
    NODE(AstExpr, interp, NULL, 0)
    NODE(AstExpr, member, NULL, S)
    NODE(AstExpr, unary, NULL)
    NODE(AstExpr, call, NULL, NULL, 0, NULL, 0)
    NODE(AstExpr, specialize, NULL, NULL, 0)
    NODE(AstExpr, op_expr, S, NULL, NULL, false)                         /* not is_initial, which only made trees have */
    NODE(AstExpr, ternary, NULL, NULL, NULL)
    NODE(AstExpr, cast, S, NULL, NULL)
    NODE(AstExpr, try_expr, S, NULL)
    NODE(AstExpr, closure, NULL, 0, NULL, 0, false, false, NULL, NULL, NULL, 0, S, S, false, S, false)  /* not body_end, trails_subscript, params_at, fills_wrapper */
    NODE(AstExpr, tuple, NULL, 0)
    NODE(AstExpr, array, NULL, 0)
    NODE(AstExpr, dict, NULL, 0)
    NODE(AstExpr, keypath, NULL, S, NULL, 0)
    NODE(AstExpr, pound, S, S, NULL, NULL, NULL, 0, NULL, 0, NULL, 0, NULL, 0, false)     /* not text, macro, expansion, choices, is_default; generic arguments are refused */
    NODE(AstExpr, stmt_expr, NULL)
    NODE(AstExpr, if_config, NULL, 0, NULL)
    NODE(AstExpr, type_expr, NULL)
}
#undef FIELDS
#undef NODE
#undef S
#pragma clang diagnostic pop

bool sdk_ast_encode(SdkEncoder *e, const AstDecl *decl, uint32_t element, bool *has_body, const char **why) {
    AstDecl one = *decl, *root = &one;
    *has_body = false;
    if (!pick_element(&one, element)) { *why = "no such element"; return false; }
    Coder c = { .write = true, .ok = true, .e = e, .out = &e->tree };
    x_decl_id(&c, &root, SDK_NONE);
    free(c.bases);
    *has_body = c.detached;
    *why = c.why;
    return c.ok;
}

void sdk_encoder_free(SdkEncoder *e) {
    free(e->tree.data);
    free(e->body.data);
    free(e->spine);
    memset(e, 0, sizeof(*e));
}

AstDecl *sdk_ast_decode(const SdkDecoder *d, const uint8_t *tree, size_t tree_size,
                        const uint8_t *body, size_t body_size, SdkDeclId id) {
    Coder c = { .ok = true, .d = d, .p = tree, .end = tree + tree_size, .detached = body != NULL,
                .body_p = body, .body_end = body ? body + body_size : NULL };
    AstDecl *decl = NULL;
    x_decl_id(&c, &decl, id);
    free(c.bases);
    return c.ok && c.p == c.end && c.body_p == c.body_end ? decl : NULL;
}
