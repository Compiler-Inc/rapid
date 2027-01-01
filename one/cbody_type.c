/*
 * cbody_type.c: C types and declarations for the reader of inline functions: what a name means, how a struct is laid
 * out, what small numbers become in an expression.
 */
#include "cbody_int.h"

#include <string.h>

/* ---- Basic types ---- */

#define INT(sz, sgn, rk) {.kind = CB_T_INT, .is_signed = (sgn), .rank = (rk), .align = (sz), .size = (sz)}
static const CbType basic[CB_BASIC_COUNT] = {
    [CB_VOID] = {.kind = CB_T_VOID, .align = 1, .size = 1},       /* the size counts in arithmetic on `void *` only */
    [CB_BOOL] = {.kind = CB_T_BOOL, .align = 1, .size = 1},
    [CB_CHAR] = INT(1, true, 1), [CB_UCHAR] = INT(1, false, 1),
    [CB_SHORT] = INT(2, true, 2), [CB_USHORT] = INT(2, false, 2),
    [CB_INT32] = INT(4, true, 3), [CB_UINT32] = INT(4, false, 3),
    [CB_LONG] = INT(8, true, 4), [CB_ULONG] = INT(8, false, 4),
    [CB_LLONG] = INT(8, true, 5), [CB_ULLONG] = INT(8, false, 5),
    [CB_INT128] = INT(16, true, 6), [CB_UINT128] = INT(16, false, 6),
    [CB_FLOAT32] = {.kind = CB_T_FLOAT, .align = 4, .size = 4, .rank = 1},
    [CB_FLOAT64] = {.kind = CB_T_FLOAT, .align = 8, .size = 8, .rank = 2},
    [CB_LDOUBLE] = {.kind = CB_T_FLOAT, .align = 8, .size = 8, .rank = 3},
    [CB_ID] = {.kind = CB_T_OBJECT, .align = 8, .size = 8, .of = &basic[CB_CLASS]},
    [CB_CLASS] = {.kind = CB_T_RECORD, .incomplete = true},
    [CB_VOID_PTR] = {.kind = CB_T_POINTER, .align = 8, .size = 8, .of = &basic[CB_VOID]},
};
static const CbType float16_type = {.kind = CB_T_FLOAT, .align = 2, .size = 2, .rank = 0};
#undef INT
const CbType *cb_basic(CbBasic b) { return &basic[b]; }

const CbType *cb_pointer(CbParser *p, const CbType *to) {
    CbType *t = ONE_NEW(p->arena, CbType);
    t->kind = to == cb_basic(CB_CLASS) ? CB_T_OBJECT : CB_T_POINTER;
    t->align = 8;
    t->size = 8;
    t->of = to;
    return t;
}

const CbType *cb_array(CbParser *p, const CbType *of, uint64_t count, bool incomplete) {
    if (!cb_complete(p, of)) return NULL;
    if (of->kind == CB_T_VOID || of->kind == CB_T_FUNC) return CB_UNSUPPORTED(p, "an array of something without a size");
    if (of->size && count > (UINT64_C(1) << 40) / of->size) return CB_UNSUPPORTED(p, "an array of enormous size");
    CbType *t = ONE_NEW(p->arena, CbType);
    t->kind = CB_T_ARRAY;
    t->align = of->align;
    t->size = of->size * count;
    t->of = of;
    t->count = count;
    t->incomplete = incomplete;
    return t;
}

const CbType *cb_vector(CbParser *p, const CbType *of, uint32_t count, bool of_machine) {
    if (!cb_is_number(of) || of->kind == CB_T_BOOL) return CB_UNSUPPORTED(p, "a vector of something that is no number");
    if (!count || count > 64) return CB_UNSUPPORTED(p, "a vector of unusual size");
    uint64_t room = of->size;
    while (room < of->size * count) room *= 2;
    CbType *t = ONE_NEW(p->arena, CbType);
    *t = (CbType){.kind = CB_T_VECTOR, .of = of, .count = count, .size = room, .align = room < 16 ? (uint32_t)room : 16,
                  .of_machine = of_machine};
    return t;
}

bool cb_same_lanes(const CbType *a, const CbType *b) {
    return a == b || (a->kind == CB_T_VECTOR && b->kind == CB_T_VECTOR && a->count == b->count && a->of->kind == b->of->kind &&
                      a->of->size == b->of->size && a->of->is_signed == b->of->is_signed);
}

const CbType *cb_promote(const CbType *t) {
    return cb_is_int(t) && t->size < 4 ? cb_basic(CB_INT32) : t;
}

const CbType *cb_common(const CbType *a, const CbType *b) {
    if (a->kind == CB_T_FLOAT || b->kind == CB_T_FLOAT) {
        const uint8_t ra = a->kind == CB_T_FLOAT ? a->rank : 0;
        const uint8_t rb = b->kind == CB_T_FLOAT ? b->rank : 0;
        const uint8_t r = ra >= rb ? ra : rb;
        if (r == 3) return cb_basic(CB_LDOUBLE);
        if (r == 2) return cb_basic(CB_FLOAT64);
        if (r == 1) return cb_basic(CB_FLOAT32);
        return a->kind == CB_T_FLOAT ? a : b;
    }
    a = cb_promote(a);
    b = cb_promote(b);
    if (a->is_signed == b->is_signed) return a->rank >= b->rank ? a : b;
    const CbType *s = a->is_signed ? a : b, *u = a->is_signed ? b : a;
    if (u->rank >= s->rank) return u;
    if (s->size > u->size) return s;
    return cb_basic(s->rank == 6 ? CB_UINT128 : s->rank == 5 ? CB_ULLONG : CB_ULONG);
}

/* ---- Structs and unions ---- */

typedef struct CbRecord {
    CbType type;                         /* first, so that a RECORD can be cast to this */
    StrView tag;
    bool asked, has_object;
    uint32_t cursor;                     /* where the last field was found: the next one is mostly right behind it */
} CbRecord;

static CbRecord *record_of(const CbType *t) { return (CbRecord *)(uintptr_t)t; }

bool cb_holds_object(const CbType *t) {
    while (t->kind == CB_T_ARRAY) t = t->of;
    return t->kind == CB_T_OBJECT || (t->kind == CB_T_RECORD && !t->incomplete && record_of(t)->has_object);
}

static CbType *copy_type(CbParser *p, const CbType *t) {
    CbType *copy = &ONE_NEW(p->arena, CbRecord)->type;
    if (t->kind == CB_T_RECORD) *record_of(copy) = *record_of(t);
    else *copy = *t;
    return copy;
}

const CbType *cb_make_atomic(CbParser *p, const CbType *t) {
    if (!t || t->is_atomic) return t;
    if (!cb_complete(p, t)) return NULL;
    if (t->kind == CB_T_VOID || t->kind == CB_T_FUNC || t->kind == CB_T_ARRAY)
        return CB_UNSUPPORTED(p, "an atomic type of this kind");
    if (t->size != 1 && t->size != 2 && t->size != 4 && t->size != 8 && t->size != 16)
        return CB_UNSUPPORTED(p, "an atomic type of unusual size");
    CbType *copy = copy_type(p, t);
    copy->is_atomic = true;
    if (copy->align < (uint32_t)copy->size) copy->align = (uint32_t)copy->size;
    return copy;
}

const CbType *cb_non_atomic(CbParser *p, const CbType *t) {
    if (!t || !t->is_atomic) return t;
    CbType *copy = copy_type(p, t);
    copy->is_atomic = false;
    return copy;
}

bool cb_same_type(const CbType *a, const CbType *b) {
    if (a == b) return true;
    if (a->kind != b->kind || a->size != b->size || a->is_atomic != b->is_atomic) return false;
    switch (a->kind) {
    case CB_T_INT: case CB_T_FLOAT: return a->is_signed == b->is_signed && a->rank == b->rank;
    case CB_T_VECTOR: return a->count == b->count && a->of_machine == b->of_machine && cb_same_type(a->of, b->of);
    case CB_T_POINTER: return cb_same_type(a->of, b->of);
    case CB_T_ARRAY: return a->incomplete == b->incomplete && a->count == b->count && cb_same_type(a->of, b->of);
    case CB_T_RECORD: return !a->incomplete && !b->incomplete && a->fields == b->fields && a->field_count;
    default: return a->kind == CB_T_VOID || a->kind == CB_T_BOOL || a->kind == CB_T_OBJECT;
    }
}

static bool read_text(CbParser *p, const CbText *text);

bool cb_complete(CbParser *p, const CbType *t) {
    if (t->kind != CB_T_RECORD || !t->incomplete) return true;
    if (t == cb_basic(CB_CLASS)) return cb_no(p, ONE_WHY_UNSUPPORTED, "an Objective-C object as a value");
    CbRecord *r = record_of(t);
    CbText text;
    if (!r->asked && r->tag.len) {
        r->asked = true;
        const uint32_t mark = one_mark(p->cx);
        if (dcl_c_text(p->cx, p->func, r->tag, CB_TAG, &text)) {
            if (!read_text(p, &text)) return false;
        } else if (!one_clean_since(p->cx, mark)) {
            p->failed = true;
            return false;
        }
    }
    return !t->incomplete || cb_no(p, ONE_WHY_UNKNOWN, "a struct without a definition");
}

typedef struct Layout {
    uint64_t bits;                       /* used so far; a union starts every field at 0 */
    uint64_t size;                       /* of a union: the largest field */
    uint32_t align;
    bool packed, is_union;
} Layout;

static uint64_t round_up(uint64_t n, uint64_t to) { return (n + to - 1) / to * to; }

static void place_field(Layout *l, CbField *f, uint32_t align) {
    uint64_t at = l->is_union ? 0 : round_up(l->bits, (uint64_t)align * 8);
    f->offset = at / 8;
    l->bits = at + f->type->size * 8;
    if (f->type->size > l->size) l->size = f->type->size;
    if (align > l->align) l->align = align;
}

/* A bit-field lies in a unit of its declared type, unless it would cross the border of one. */
static bool place_bits(CbParser *p, Layout *l, CbField *f, uint64_t width, bool named) {
    uint64_t unit = f->type->size * 8, at = l->is_union ? 0 : l->bits;
    if (l->packed || p->pack) return cb_no(p, ONE_WHY_UNSUPPORTED, "a bit-field in a packed struct");
    /* Its unit is loaded as a whole, so it has to lie inside the struct. */
    if (f->type->align != f->type->size) return cb_no(p, ONE_WHY_UNSUPPORTED, "a bit-field with an alignment");
    if (width > (f->type->kind == CB_T_BOOL ? 1 : unit)) return cb_no(p, ONE_WHY_UNSUPPORTED, "a bit-field wider than its type");
    if (width == 0) { l->bits = round_up(at, unit); return true; }
    if (at % unit + width > unit) at = round_up(at, unit);
    f->offset = at / unit * f->type->size;
    f->bits = (uint32_t)width;
    f->shift = (uint32_t)(at % unit);
    l->bits = at + width;
    if ((width + 7) / 8 > l->size) l->size = (width + 7) / 8;
    if (named && f->type->align > l->align) l->align = f->type->align;
    return true;
}

typedef ONE_VEC(CbField) CbFields;

static bool member(CbParser *p, Layout *l, const CbSpec *spec, CbFields *fields, bool *has_object) {
    CbDeclarator d = {.type = spec->type, .align = spec->align, .packed = spec->packed};
    if (!cb_is(p, ':') && !cb_is(p, ';') && !cb_declarator(p, spec, &d)) return false;
    const CbType *t = d.type;
    if (!cb_complete(p, t)) return false;
    if (t->kind == CB_T_VOID || t->kind == CB_T_FUNC) return cb_no(p, ONE_WHY_UNSUPPORTED, "a field without a size");
    if (cb_holds_object(t)) *has_object = true;
    CbField f = {.name = d.name, .type = t};
    if (cb_accept(p, ':')) {
        const CbNode *width = cb_constant(p);
        if (!width || !cb_attributes(p, &d.align, &d.packed, &d.overloaded)) return false;
        if (width->kind != CB_INT || !cb_is_int(t)) return cb_no(p, ONE_WHY_UNSUPPORTED, "a bit-field of this kind");
        if (d.align || d.packed) return cb_no(p, ONE_WHY_UNSUPPORTED, "a bit-field with an alignment");
        if (!place_bits(p, l, &f, width->number, d.name.len != 0)) return false;
        if (d.name.len) *ONE_PUSH(p->arena, fields) = f;
        return true;
    }
    uint32_t align = d.packed || l->packed ? 1 : t->align;
    if (d.align > align) align = d.align;
    if (p->pack && align > p->pack) align = p->pack;
    place_field(l, &f, align);
    *ONE_PUSH(p->arena, fields) = f;
    return true;
}

/* Behind `{`, up to the attributes behind `}`. */
static bool members(CbParser *p, CbRecord *r, Layout *l, CbFields *fields) {
    while (!cb_accept(p, '}')) {
        CbSpec spec;
        if (cb_accept(p, ';')) continue;
        if (!cb_specifiers(p, &spec)) return false;
        do {
            if (!member(p, l, &spec, fields, &r->has_object)) return false;
        } while (cb_accept(p, ','));
        if (!cb_expect(p, ';')) return false;
    }
    return true;
}

static bool skip_braces(CbParser *p) {
    uint32_t depth = 0;
    do {
        if (cb_tok(p)->kind == CB_TOK_END) return cb_expect(p, '}');
        if (cb_is(p, '{')) depth++;
        if (cb_is(p, '}')) depth--;
        cb_next(p);
    } while (depth);
    return true;
}

/* At `{`. */
static bool define_record(CbParser *p, CbRecord *r, uint32_t align, bool packed) {
    uint32_t start = p->at;
    bool ignored;                                      /* it may say only behind the fields that they are packed */
    if (!skip_braces(p) || !cb_attributes(p, &align, &packed, &ignored)) return false;
    uint32_t end = p->at;
    p->at = start + 1;
    Layout l = {.align = 1, .packed = packed, .is_union = r->type.is_union};
    CbFields fields = {0};
    if (!members(p, r, &l, &fields)) return false;
    p->at = end;
    if (align > l.align) l.align = align;
    r->type.fields = fields.items;
    r->type.field_count = fields.count;
    r->type.align = l.align;
    r->type.size = round_up(l.is_union ? l.size : (l.bits + 7) / 8, l.align);
    r->type.incomplete = false;
    return true;
}

static CbBind *find_bound(CbParser *p, StrView name, bool tag);
static CbBind *bind_in(CbParser *p, bool in_file, StrView name, bool tag, CbBindKind kind, const CbType *type);

static const CbType *record_spec(CbParser *p, bool is_union) {
    uint32_t align = 0;
    bool packed = false, ignored;
    if (!cb_attributes(p, &align, &packed, &ignored)) return NULL;
    StrView tag = sv_empty();
    if (cb_tok(p)->kind == CB_TOK_NAME) { tag = cb_tok(p)->text; cb_next(p); }
    if (!cb_attributes(p, &align, &packed, &ignored)) return NULL;
    bool defines = cb_is(p, '{');
    /* A definition inside the body is a type of its own, whatever the headers call by that name. */
    const CbBind *known = tag.len && (!defines || p->file_text) ? find_bound(p, tag, true) : NULL;
    CbRecord *r;
    if (known && known->kind != CB_BIND_PENDING) {
        if (known->type->kind != CB_T_RECORD || known->type->is_union != is_union)
            return CB_UNSUPPORTED(p, "one tag for two kinds of types");
        r = record_of(known->type);
    } else {
        r = ONE_NEW(p->arena, CbRecord);
        r->type.kind = CB_T_RECORD;
        r->type.is_union = is_union;
        r->type.incomplete = true;
        r->tag = tag;
        if (tag.len) bind_in(p, p->file_text || !defines, tag, true, CB_BIND_TAG, &r->type);
    }
    if (!defines) return &r->type;
    if (!r->type.incomplete) return skip_braces(p) ? &r->type : NULL;
    if (!cb_enter(p)) return NULL;
    bool ok = define_record(p, r, align, packed);
    cb_leave(p);
    return ok ? &r->type : NULL;
}

uint32_t cb_field_path(CbParser *p, const CbType *t, StrView name, uint32_t **steps) {
    CbRecord *r = record_of(t);
    for (uint32_t n = 0; n < t->field_count; n++) {
        uint32_t i = (r->cursor + n) % t->field_count;
        const CbField *f = &t->fields[i];
        if (f->name.len ? !sv_eq(f->name, name) : f->type->kind != CB_T_RECORD) continue;
        uint32_t *inner = NULL, count = 1;
        if (!f->name.len) {
            count = cb_field_path(p, f->type, name, &inner);
            if (!count) continue;
            count++;
        }
        *steps = ONE_NEW_N(p->arena, uint32_t, count);
        (*steps)[0] = i;
        if (count > 1) memcpy(*steps + 1, inner, (count - 1) * sizeof **steps);
        r->cursor = f->name.len ? i + 1 : i;
        return count;
    }
    return 0;
}

/* ---- Enums ---- */

static bool is_negative(const CbNode *n) { return n->type->is_signed && (int64_t)n->number < 0; }

/* The type an enum without a written one has. */
static const CbType *enum_type(CbNode *const *values, uint32_t count) {
    bool negative = false, wide = false;
    for (uint32_t i = 0; i < count; i++) if (is_negative(values[i])) negative = true;
    for (uint32_t i = 0; i < count; i++) {
        uint64_t v = values[i]->number;
        if (is_negative(values[i])) wide |= (int64_t)v < INT32_MIN;
        else wide |= v > (negative ? (uint64_t)INT32_MAX : UINT32_MAX);
    }
    return cb_basic(negative ? (wide ? CB_LONG : CB_INT32) : (wide ? CB_ULONG : CB_UINT32));
}

static bool fits_int(const CbNode *n) {
    return is_negative(n) ? (int64_t)n->number >= INT32_MIN : n->number <= INT32_MAX;
}

/* The constant behind `last`: one more, in the type of `last`, or in the next larger one with that sign if it has no room. */
static CbNode *one_more(CbParser *p, const CbNode *last, bool fixed) {
    const CbType *t = last->type;
    CbNode *v = cb_int_node(p, t, last->number + 1);
    if (t->is_signed ? (int64_t)v->number > (int64_t)last->number : v->number > last->number) return v;
    if (fixed || t->size == 8) return CB_UNSUPPORTED(p, "an enum value beyond the largest number of its type");
    return cb_int_node(p, cb_basic(t->is_signed ? CB_LONG : CB_ULONG), last->number + 1);
}

/* Behind `{`. *type: the written type, or NULL. Without one, a constant is an int inside the braces if its written value
 * fits; behind them all are ints, or none is and all have the type of the enum. */
static bool enumerators(CbParser *p, const CbType **type) {
    ONE_VEC(CbNode *) values = {0};
    CbNode *last = NULL;
    bool all_int = true;
    while (!cb_accept(p, '}')) {
        StrView name = cb_tok(p)->text;
        uint32_t align = 0;
        bool packed = false, ignored;
        if (cb_tok(p)->kind != CB_TOK_NAME) return cb_no(p, ONE_WHY_UNSUPPORTED, "an enum in a form that is not read");
        cb_next(p);
        if (!cb_attributes(p, &align, &packed, &ignored)) return false;
        CbNode *v;
        if (cb_accept(p, '=')) {
            const CbNode *c = cb_constant(p);
            if (!c) return false;
            if (c->kind != CB_INT) return cb_no(p, ONE_WHY_UNSUPPORTED, "an enum value that is no integer");
            v = cb_int_node(p, *type ? *type : c->type, c->number);
            if (!*type && fits_int(v)) v->type = cb_basic(CB_INT32);
        } else {
            v = last ? one_more(p, last, *type != NULL) : cb_int_node(p, *type ? *type : cb_basic(CB_INT32), 0);
            if (!v) return false;
        }
        all_int &= fits_int(v);
        cb_bind(p, name, false, CB_BIND_VALUE, v->type)->value = v;
        *ONE_PUSH(p->arena, &values) = v;
        last = v;
        if (!cb_accept(p, ',') && !cb_is(p, '}')) return cb_expect(p, '}');
    }
    if (*type) return true;
    *type = enum_type(values.items, values.count);
    for (uint32_t i = 0; i < values.count && !all_int; i++) values.items[i]->type = *type;
    return true;
}

static const CbType *enum_spec(CbParser *p) {
    uint32_t align = 0;
    bool packed = false, ignored;
    if (!cb_attributes(p, &align, &packed, &ignored)) return NULL;
    StrView tag = sv_empty();
    if (cb_tok(p)->kind == CB_TOK_NAME) { tag = cb_tok(p)->text; cb_next(p); }
    if (!cb_attributes(p, &align, &packed, &ignored)) return NULL;
    const CbType *type = NULL;
    if (cb_accept(p, ':')) {
        CbSpec spec;
        if (!cb_specifiers(p, &spec)) return NULL;
        if (!cb_is_int(spec.type)) return CB_UNSUPPORTED(p, "an enum over something that is no integer");
        type = spec.type;
    }
    bool defines = cb_accept(p, '{');
    if (defines && !enumerators(p, &type)) return NULL;
    if (defines && !cb_attributes(p, &align, &packed, &ignored)) return NULL;
    if (align || packed) return CB_UNSUPPORTED(p, "an enum of unusual size");
    if (type) {
        if (tag.len) cb_bind(p, tag, true, CB_BIND_TAG, type);
        return type;
    }
    const CbBind *b = cb_find(p, tag, true);
    if (b && !cb_is_int(b->type)) return CB_UNSUPPORTED(p, "one tag for two kinds of types");
    if (!b && !p->failed) return CB_UNKNOWN(p, "an enum without a definition");
    return b ? b->type : NULL;
}

/* ---- Names ---- */

static uint32_t slot_of(const CbMap *m, StrView name, uint32_t space) {
    uint32_t i = (sv_hash(name) + space) & (m->cap - 1);
    while (m->slots[i].name.ptr && !(m->slots[i].space == space && sv_eq(m->slots[i].name, name)))
        i = (i + 1) & (m->cap - 1);
    return i;
}

static CbSlot *map_put(CbParser *p, CbMap *m, StrView name, uint32_t space) {
    if ((m->used + 1) * 2 > m->cap) {
        CbMap old = *m;
        m->cap = old.cap ? old.cap * 2 : 64;
        m->slots = ONE_NEW_N(p->arena, CbSlot, m->cap);
        for (uint32_t i = 0; i < old.cap; i++)
            if (old.slots[i].name.ptr) m->slots[slot_of(m, old.slots[i].name, old.slots[i].space)] = old.slots[i];
    }
    CbSlot *s = &m->slots[slot_of(m, name, space)];
    if (!s->name.ptr) { s->name = name; s->space = space; m->used++; }
    return s;
}

static CbBind *map_get(CbParser *p, const CbMap *m, StrView name, uint32_t space) {
    if (!m->cap) return NULL;
    uint32_t b = m->slots[slot_of(m, name, space)].bind;
    return b ? &p->binds.items[b - 1] : NULL;
}

static CbBind *bind_in(CbParser *p, bool in_file, StrView name, bool tag, CbBindKind kind, const CbType *type) {
    CbSlot *s = map_put(p, in_file ? &p->file : &p->local, name, tag);
    if (!in_file) *ONE_PUSH(p->arena, &p->undo) = (CbUndo){name, tag, s->bind};
    CbBind *b = ONE_PUSH(p->arena, &p->binds);
    b->kind = kind;
    b->type = type;
    s->bind = p->binds.count;
    return b;
}

CbBind *cb_bind(CbParser *p, StrView name, bool tag, CbBindKind kind, const CbType *type) {
    return bind_in(p, p->file_text, name, tag, kind, type);
}

void cb_end_scope(CbParser *p, uint32_t scope) {
    while (p->undo.count > scope) {
        const CbUndo *u = &p->undo.items[--p->undo.count];
        p->local.slots[slot_of(&p->local, u->name, u->space)].bind = u->bind;
    }
}

/* Without asking the importer. */
static CbBind *find_bound(CbParser *p, StrView name, bool tag) {
    CbBind *b = p->file_text ? NULL : map_get(p, &p->local, name, tag);
    return b ? b : map_get(p, &p->file, name, tag);
}

/* One function of several with a name: its type, or NULL without a refusal if that has something in it that is not read.
 * No value of the body can have such a type, so the function is not the one that a call means exactly. */
static const CbType *try_function(CbParser *p, StrView name) {
    const uint32_t mark = one_mark(p->cx), depth = p->depth, lanes = p->lanes;
    const bool of_machine = p->of_machine;
    const CbBind *b = cb_find(p, name, false);
    if (b && b->kind == CB_BIND_GLOBAL && b->type->kind == CB_T_FUNC && !b->overloaded) return b->type;
    p->cx->refusals.count = mark;
    p->depth = depth;
    p->lanes = lanes;
    p->of_machine = of_machine;
    p->failed = false;
    return NULL;
}

const CbBind *cb_overloads(CbParser *p, StrView name) {
    const StrView *names;
    const CbBind *known = map_get(p, &p->file, name, false);
    if (known) return known->kind == CB_BIND_OVERLOADS ? known : NULL;
    const uint32_t count = dcl_c_overloads(p->cx, p->func, name, &names);
    if (!count) return NULL;
    ONE_VEC(CbOverload) list = {0};
    for (uint32_t i = 0; i < count; i++) {
        const CbType *t = try_function(p, names[i]);
        if (t) *ONE_PUSH(p->arena, &list) = (CbOverload){names[i], t};
    }
    CbBind *b = bind_in(p, true, name, false, CB_BIND_OVERLOADS, NULL);
    b->overloads = list.items;
    b->index = list.count;
    return b;
}

const CbBind *cb_find(CbParser *p, StrView name, bool tag) {
    const CbBind *b = find_bound(p, name, tag);
    if (b && b->kind == CB_BIND_PENDING) return CB_UNKNOWN(p, "a name whose declaration needs the name itself");
    if (b) return b;
    CbText text;
    const uint32_t mark = one_mark(p->cx);
    if (!dcl_c_text(p->cx, p->func, name, tag ? CB_TAG : CB_ORDINARY, &text)) {
        if (!one_clean_since(p->cx, mark)) p->failed = true;
        return NULL;
    }
    bind_in(p, true, name, tag, CB_BIND_PENDING, NULL);
    if (!read_text(p, &text)) return NULL;
    b = find_bound(p, name, tag);
    if (b->kind == CB_BIND_PENDING) return CB_UNKNOWN(p, "a declaration that is not understood");
    return b;
}

/* ---- Specifiers ---- */

typedef struct WordRow { const char *text; CbWord word; const char *why; } WordRow;
static const WordRow words[] = {
    {"void", CB_W_VOID, NULL}, {"char", CB_W_CHAR, NULL}, {"short", CB_W_SHORT, NULL}, {"int", CB_W_INT, NULL},
    {"long", CB_W_LONG, NULL}, {"float", CB_W_FLOAT, NULL}, {"double", CB_W_DOUBLE, NULL},
    {"signed", CB_W_SIGNED, NULL}, {"__signed", CB_W_SIGNED, NULL}, {"__signed__", CB_W_SIGNED, NULL},
    {"unsigned", CB_W_UNSIGNED, NULL}, {"_Bool", CB_W_BOOL, NULL},
    {"struct", CB_W_STRUCT, NULL}, {"union", CB_W_UNION, NULL}, {"enum", CB_W_ENUM, NULL},
    {"typeof", CB_W_TYPEOF, NULL}, {"__typeof", CB_W_TYPEOF, NULL}, {"__typeof__", CB_W_TYPEOF, NULL},
    {"__auto_type", CB_W_AUTO_TYPE, NULL},
    {"const", CB_W_CONST, NULL}, {"__const", CB_W_CONST, NULL}, {"__const__", CB_W_CONST, NULL},
    {"_Atomic", CB_W_ATOMIC, NULL},
    {"volatile", CB_W_IGNORED, NULL}, {"__volatile__", CB_W_IGNORED, NULL}, {"__volatile", CB_W_IGNORED, NULL},
    {"restrict", CB_W_IGNORED, NULL}, {"__restrict", CB_W_IGNORED, NULL}, {"__restrict__", CB_W_IGNORED, NULL},
    {"register", CB_W_IGNORED, NULL}, {"auto", CB_W_IGNORED, NULL}, {"_Noreturn", CB_W_IGNORED, NULL},
    {"inline", CB_W_IGNORED, NULL}, {"__inline", CB_W_IGNORED, NULL}, {"__inline__", CB_W_IGNORED, NULL},
    {"_Nullable", CB_W_IGNORED, NULL}, {"_Nonnull", CB_W_IGNORED, NULL}, {"_Null_unspecified", CB_W_IGNORED, NULL},
    {"_Nullable_result", CB_W_IGNORED, NULL}, {"__nullable", CB_W_IGNORED, NULL}, {"__nonnull", CB_W_IGNORED, NULL},
    {"__null_unspecified", CB_W_IGNORED, NULL}, {"__kindof", CB_W_IGNORED, NULL},
    {"__unsafe_unretained", CB_W_IGNORED, NULL}, {"__strong", CB_W_IGNORED, NULL},
    {"__autoreleasing", CB_W_IGNORED, NULL},
    {"typedef", CB_W_TYPEDEF, NULL}, {"static", CB_W_STATIC, NULL}, {"extern", CB_W_EXTERN, NULL},
    {"__attribute__", CB_W_ATTRIBUTE, NULL}, {"__attribute", CB_W_ATTRIBUTE, NULL}, {"_Alignas", CB_W_ALIGNAS, NULL},
    {"__bridge", CB_W_BRIDGE, NULL}, {"__bridge_retained", CB_W_BRIDGE_RETAINED, NULL},
    {"__bridge_transfer", CB_W_BRIDGE_TRANSFER, NULL},
    {"__weak", CB_W_BAD_TYPE, "a weak variable"}, {"__block", CB_W_BAD_TYPE, "a block"},
    {"__ptrauth", CB_W_BAD_TYPE, "a signed pointer"},
    {"_Complex", CB_W_BAD_TYPE, "a complex number"}, {"__complex__", CB_W_BAD_TYPE, "a complex number"},
    {"__int128", CB_W_INT128, NULL}, {"__int128_t", CB_W_INT128, NULL},
    {"__uint128_t", CB_W_UINT128, NULL}, {"_BitInt", CB_W_BAD_TYPE, "an integer of unusual size"},
    {"__fp16", CB_W_BAD_TYPE, "a half-precision number"},
    {"__bf16", CB_W_BAD_TYPE, "a half-precision number"}, {"__thread", CB_W_BAD_TYPE, "a thread-local variable"},
    {"_Thread_local", CB_W_BAD_TYPE, "a thread-local variable"},
    {"__builtin_va_list", CB_W_BAD_TYPE, "a variable argument list"},
    {"sizeof", CB_W_SIZEOF, NULL}, {"_Alignof", CB_W_ALIGNOF, NULL}, {"__alignof__", CB_W_ALIGNOF, NULL},
    {"__alignof", CB_W_ALIGNOF, NULL}, {"__builtin_offsetof", CB_W_OFFSETOF, NULL},
    {"__builtin_constant_p", CB_W_CONSTANT_P, NULL}, {"__builtin_object_size", CB_W_OBJECT_SIZE, NULL},
    {"__builtin_dynamic_object_size", CB_W_OBJECT_SIZE, NULL}, {"__extension__", CB_W_EXTENSION, NULL},
    {"__objc_yes", CB_W_YES, NULL}, {"__objc_no", CB_W_NO, NULL},
    {"if", CB_W_IF, NULL}, {"else", CB_W_ELSE, NULL}, {"while", CB_W_WHILE, NULL}, {"for", CB_W_FOR, NULL},
    {"do", CB_W_DO, NULL}, {"switch", CB_W_SWITCH, NULL}, {"case", CB_W_CASE, NULL}, {"default", CB_W_DEFAULT, NULL},
    {"break", CB_W_BREAK, NULL}, {"continue", CB_W_CONTINUE, NULL}, {"return", CB_W_RETURN, NULL},
    {"_Static_assert", CB_W_STATIC_ASSERT, NULL},
    {"goto", CB_W_BAD, "a goto"}, {"asm", CB_W_ASM, NULL}, {"__asm", CB_W_ASM, NULL},
    {"__asm__", CB_W_ASM, NULL}, {"_Generic", CB_W_BAD, "a _Generic selection"},
    {"__builtin_choose_expr", CB_W_CHOOSE_EXPR, NULL},
    {"__builtin_types_compatible_p", CB_W_TYPES_COMPAT, NULL},
    {"__builtin_va_arg", CB_W_BAD, "a variable argument list"}, {"__func__", CB_W_BAD, "the name of the function"},
    {"__FUNCTION__", CB_W_BAD, "the name of the function"},
    {"__PRETTY_FUNCTION__", CB_W_BAD, "the name of the function"},
    {"__builtin_bit_cast", CB_W_BIT_CAST, NULL}, {"__builtin_astype", CB_W_ASTYPE, NULL},
    {"__builtin_shufflevector", CB_W_SHUFFLE, NULL}, {"__builtin_convertvector", CB_W_CONVERT_VECTOR, NULL},
    {"__builtin_assume", CB_W_ASSUME, NULL},
};

static bool is_type_word(CbWord w) { return w >= CB_W_VOID && w <= CB_W_BAD_TYPE; }

bool cb_starts_type(CbParser *p) {
    if (cb_tok(p)->kind != CB_TOK_NAME) return false;
    const CbBind *b = cb_find(p, cb_tok(p)->text, false);
    return b && (b->kind == CB_BIND_TYPE || (b->kind == CB_BIND_WORD && is_type_word(b->word)));
}

/* `<P, Q>` behind an object type. */
static bool skip_protocols(CbParser *p, const CbType *t) {
    if (!cb_is(p, '<') || (t->kind != CB_T_OBJECT && t != cb_basic(CB_CLASS))) return true;
    uint32_t depth = 0;
    do {
        if (cb_is(p, '<')) depth++;
        if (cb_is(p, '>')) depth--;
        if (cb_is(p, CB_P2('>', '>'))) depth = depth > 2 ? depth - 2 : 0;
        if (cb_tok(p)->kind == CB_TOK_END) return cb_expect(p, '>');
        cb_next(p);
    } while (depth);
    return true;
}

static const CbType *typeof_spec(CbParser *p) {
    if (!cb_expect(p, '(')) return NULL;
    if (cb_starts_type(p)) {
        CbSpec spec;
        const CbType *t = cb_type_name(p, &spec);
        return t && cb_expect(p, ')') ? t : NULL;
    }
    const CbNode *e = p->failed ? NULL : cb_expr_until(p, ')');
    return e ? e->type : NULL;
}

typedef struct Numeric { uint32_t longs, shorts, chars, ints, floats, doubles; bool is_signed, is_unsigned, is_int128; } Numeric;

static const CbType *numeric_type(CbParser *p, const Numeric *n) {
    bool u = n->is_unsigned;
    if (n->is_int128) return cb_basic(u ? CB_UINT128 : CB_INT128);
    if (n->floats) return cb_basic(CB_FLOAT32);
    if (n->doubles) return cb_basic(n->longs ? CB_LDOUBLE : CB_FLOAT64);
    if (n->chars) return cb_basic(u ? CB_UCHAR : CB_CHAR);
    if (n->shorts) return cb_basic(u ? CB_USHORT : CB_SHORT);
    if (n->longs > 1) return cb_basic(u ? CB_ULLONG : CB_LLONG);
    if (n->longs) return cb_basic(u ? CB_ULONG : CB_LONG);
    if (n->ints || u || n->is_signed) return cb_basic(u ? CB_UINT32 : CB_INT32);
    return CB_UNSUPPORTED(p, "a declaration without a type");
}

static bool align_as(CbParser *p, uint32_t *align) {
    if (!cb_expect(p, '(')) return false;
    uint64_t n;
    if (cb_starts_type(p)) {
        CbSpec spec;
        const CbType *t = cb_type_name(p, &spec);
        if (!t || !cb_complete(p, t)) return false;
        n = t->align;
    } else {
        const CbNode *c = p->failed ? NULL : cb_constant(p);
        if (!c) return false;
        n = c->number;
    }
    if (n > 4096 || (n & (n - 1))) return cb_no(p, ONE_WHY_UNSUPPORTED, "an unusual alignment");
    if (n > *align) *align = (uint32_t)n;
    return cb_expect(p, ')');
}

/* One word among the specifiers. *type is set by those that are a whole type. */
static bool specifier(CbParser *p, const CbBind *b, CbSpec *out, Numeric *n, const CbType **type) {
    CbWord w = b->word;
    if (w == CB_W_ATTRIBUTE) return cb_attributes(p, &out->align, &out->packed, &out->overloaded);
    cb_next(p);
    switch (w) {
    case CB_W_VOID: *type = cb_basic(CB_VOID); break;
    case CB_W_BOOL: *type = cb_basic(CB_BOOL); break;
    case CB_W_CHAR: n->chars++; break;
    case CB_W_SHORT: n->shorts++; break;
    case CB_W_INT: n->ints++; break;
    case CB_W_LONG: n->longs++; break;
    case CB_W_FLOAT: n->floats++; break;
    case CB_W_DOUBLE: n->doubles++; break;
    case CB_W_SIGNED: n->is_signed = true; break;
    case CB_W_UNSIGNED: n->is_unsigned = true; break;
    case CB_W_INT128: n->is_int128 = true; break;
    case CB_W_UINT128: n->is_int128 = true; n->is_unsigned = true; break;
    case CB_W_STRUCT: *type = record_spec(p, false); return *type != NULL;
    case CB_W_UNION: *type = record_spec(p, true); return *type != NULL;
    case CB_W_ENUM: *type = enum_spec(p); return *type != NULL;
    case CB_W_TYPEOF: *type = typeof_spec(p); return *type != NULL;
    case CB_W_AUTO_TYPE: out->is_auto = true; *type = cb_basic(CB_VOID); break;
    case CB_W_CONST: out->is_const = true; break;
    case CB_W_ATOMIC:
        if (cb_is(p, '(')) {
            cb_next(p);
            CbSpec inner;
            const CbType *t = cb_type_name(p, &inner);
            if (!t || !cb_expect(p, ')')) return false;
            *type = cb_make_atomic(p, t);
            return *type != NULL;
        }
        out->is_atomic = true;
        break;
    case CB_W_TYPEDEF: out->is_typedef = true; break;
    case CB_W_STATIC: out->is_static = true; break;
    case CB_W_EXTERN: out->is_extern = true; break;
    case CB_W_ALIGNAS: return align_as(p, &out->align);
    case CB_W_BRIDGE: out->bridged = true; break;
    case CB_W_BRIDGE_RETAINED: out->bridged = true; out->bridge = CB_BRIDGE_RETAINED; break;
    case CB_W_BRIDGE_TRANSFER: out->bridged = true; out->bridge = CB_BRIDGE_TRANSFER; break;
    case CB_W_BAD_TYPE: return cb_no(p, ONE_WHY_UNSUPPORTED, b->why);
    default: break;                                    /* what changes no code */
    }
    return true;
}

/* `t`, or the vector of it that an attribute asked for. */
static const CbType *with_lanes(CbParser *p, const CbType *t) {
    if (t && p->lanes) t = cb_vector(p, t, p->lanes, p->of_machine);
    p->lanes = 0;
    return t;
}

bool cb_specifiers(CbParser *p, CbSpec *out) {
    *out = (CbSpec){0};
    if (!cb_enter(p)) return false;                    /* a type can be written inside of a type */
    const uint32_t outer_lanes = p->lanes;
    p->lanes = 0;
    Numeric n = {0};
    bool numeric = false;
    const CbType *type = NULL;
    while (cb_tok(p)->kind == CB_TOK_NAME) {
        StrView name = cb_tok(p)->text;
        const CbBind *b = find_bound(p, name, false);
        /* Behind a type a new name is the one that is declared, even if it means something in a header. */
        if (!b && !type && !numeric) b = cb_find(p, name, false);
        if (!b) {
            if (type || numeric) break;
            return !p->failed && cb_no(p, ONE_WHY_UNKNOWN, "a type that no header declares");
        }
        if (b->kind == CB_BIND_TYPE && !type && !numeric) {
            type = b->type;
            cb_next(p);
            if (!skip_protocols(p, type)) return false;
            continue;
        }
        if (b->kind != CB_BIND_WORD || !is_type_word(b->word)) break;
        const CbBind word = *b;                        /* the list may move */
        if (!specifier(p, &word, out, &n, &type)) return false;
        numeric |= word.word >= CB_W_CHAR && word.word <= CB_W_UINT128;
    }
    cb_leave(p);
    if (type && numeric) return cb_no(p, ONE_WHY_UNSUPPORTED, "a type in a form that is not read");
    out->type = with_lanes(p, type ? type : numeric_type(p, &n));
    if (out->type && out->is_atomic) out->type = cb_make_atomic(p, out->type);
    p->lanes = outer_lanes;
    return out->type != NULL;
}

/* ---- Attributes ---- */

typedef struct AttrRow { const char *name, *why; } AttrRow;
static const AttrRow bad_attributes[] = {
    {"vector_size", "a vector of so many bytes"},
    {"neon_polyvector_type", "a vector"}, {"matrix_type", "a matrix"}, {"mode", "a type of unusual size"},
    {"cleanup", "a cleanup function"}, {"address_space", "a special address space"},
    {"transparent_union", "a transparent union"}, {"ms_struct", "a struct with a foreign layout"},
    {"swiftcall", "a special calling convention"}, {"swiftasynccall", "a special calling convention"},
    {"preserve_all", "a special calling convention"}, {"preserve_most", "a special calling convention"},
    {"preserve_none", "a special calling convention"}, {"vectorcall", "a special calling convention"},
    {"aarch64_vector_pcs", "a special calling convention"}, {"regcall", "a special calling convention"},
    {"pcs", "a special calling convention"}, {"ms_abi", "a special calling convention"},
    {"sysv_abi", "a special calling convention"}, {"naked", "a function without a frame"},
    {"target", "code for a special processor"}, {"target_clones", "code for a special processor"},
    {"target_version", "code for a special processor"}, {"enable_if", "an overloaded C function"},
    {"pass_object_size", "a hidden parameter"}, {"pass_dynamic_object_size", "a hidden parameter"},
    {"alias", "another name for a function"}, {"weakref", "another name for a function"},
    {"ifunc", "another name for a function"}, {"arm_sve_vector_bits", "a vector"},
};

static bool attribute(CbParser *p, uint32_t *align, bool *packed, bool *overloaded) {
    StrView name = cb_tok(p)->text;
    if (cb_tok(p)->kind != CB_TOK_NAME) return cb_no(p, ONE_WHY_UNSUPPORTED, "an attribute in a form that is not read");
    if (name.len > 4 && memcmp(name.ptr, "__", 2) == 0 && memcmp(name.ptr + name.len - 2, "__", 2) == 0)
        name = sv_make(name.ptr + 2, name.len - 4);
    cb_next(p);
    for (size_t i = 0; i < sizeof bad_attributes / sizeof *bad_attributes; i++)
        if (sv_eq_cstr(name, bad_attributes[i].name)) return cb_no(p, ONE_WHY_UNSUPPORTED, bad_attributes[i].why);
    if (sv_eq_cstr(name, "packed")) *packed = true;
    if (sv_eq_cstr(name, "overloadable")) *overloaded = true;
    if (sv_eq_cstr(name, "aligned")) {
        if (cb_is(p, '(')) return align_as(p, align);
        if (*align < 16) *align = 16;
    }
    const bool of_machine = sv_eq_cstr(name, "neon_vector_type");
    if (of_machine || sv_eq_cstr(name, "ext_vector_type")) {
        if (!cb_expect(p, '(')) return false;
        const CbNode *n = cb_constant(p);
        if (!n || !cb_expect(p, ')')) return false;
        if (n->kind != CB_INT || !n->number || n->number > 64) return cb_no(p, ONE_WHY_UNSUPPORTED, "a vector of unusual size");
        p->lanes = (uint32_t)n->number;
        p->of_machine = of_machine;
        return true;
    }
    if (sv_eq_cstr(name, "objc_ownership") && sv_eq_cstr(cb_peek(p)->text, "weak"))
        return cb_no(p, ONE_WHY_UNSUPPORTED, "a weak variable");
    return !cb_is(p, '(') || cb_skip_parens(p);
}

/* Any number of them, also none, with the assembler name that may stand between them. */
bool cb_attributes(CbParser *p, uint32_t *align, bool *packed, bool *overloaded) {
    while (cb_tok(p)->kind == CB_TOK_NAME) {
        const CbBind *b = find_bound(p, cb_tok(p)->text, false);
        if (!b || b->kind != CB_BIND_WORD) break;
        if (b->word == CB_W_ASM && p->file_text) {       /* the name in the object file */
            cb_next(p);
            if (!cb_skip_parens(p)) return false;
            continue;
        }
        if (b->word != CB_W_ATTRIBUTE) break;
        cb_next(p);
        if (!cb_expect(p, '(') || !cb_expect(p, '(')) return false;
        while (!cb_accept(p, ')')) {
            if (cb_accept(p, ',')) continue;
            if (!attribute(p, align, packed, overloaded)) return false;
        }
        if (!cb_expect(p, ')')) return false;
    }
    return true;
}

/* ---- Declarators ---- */

static const CbType *with_align(CbParser *p, const CbType *t, uint32_t align) {
    if (align == t->align) return t;
    if (!cb_complete(p, t)) return NULL;
    CbType *copy = copy_type(p, t);
    copy->align = align;
    return copy;
}

static bool pointer_stars(CbParser *p, const CbType **base, CbDeclarator *out) {
    for (;;) {
        if (cb_accept(p, '^')) {                       /* a block: an object that nothing here can call */
            *base = cb_basic(CB_ID);
            out->is_const = false;
        } else if (cb_accept(p, '*')) {
            *base = cb_pointer(p, *base);
            out->is_const = false;
        } else {
            const CbBind *b = cb_tok(p)->kind == CB_TOK_NAME ? find_bound(p, cb_tok(p)->text, false) : NULL;
            if (!b || b->kind != CB_BIND_WORD) return true;
            if (b->word == CB_W_ATTRIBUTE) {
                if (!cb_attributes(p, &out->align, &out->packed, &out->overloaded)) return false;
                continue;
            }
            if (b->word == CB_W_ATOMIC) {
                cb_next(p);
                if (!(*base = cb_make_atomic(p, *base))) return false;
                continue;
            }
            if (b->word == CB_W_BAD_TYPE) return cb_no(p, ONE_WHY_UNSUPPORTED, b->why);
            if (b->word != CB_W_IGNORED && b->word != CB_W_CONST) return true;
            if (b->word == CB_W_CONST) out->is_const = true;
            cb_next(p);
        }
    }
}

/* At `(`: whether it encloses a declarator and does not begin a list of parameters. */
static bool encloses_declarator(CbParser *p) {
    const CbTok *t = cb_peek(p);
    if (t->kind == CB_TOK_PUNCT) return t->punct == '*' || t->punct == '^' || t->punct == '(';
    if (t->kind != CB_TOK_NAME) return false;
    const CbBind *b = find_bound(p, t->text, false);
    if (b && b->kind == CB_BIND_WORD) return b->word == CB_W_ATTRIBUTE;
    return !(b && b->kind == CB_BIND_TYPE) && t[1].kind == CB_TOK_PUNCT && t[1].punct == ')';
}

/* Behind `(`. */
static const CbType *function_suffix(CbParser *p, const CbType *result, const StrView **names) {
    if (!cb_enter(p)) return NULL;
    CbType *f = ONE_NEW(p->arena, CbType);
    ONE_VEC(const CbType *) params = {0};
    ONE_VEC(StrView) list = {0};
    f->kind = CB_T_FUNC;
    f->align = 1;
    f->size = 1;
    f->of = result;
    f->no_prototype = cb_is(p, ')');
    if (cb_tok(p)->kind == CB_TOK_NAME && sv_eq_cstr(cb_tok(p)->text, "void") && cb_peek(p)->kind == CB_TOK_PUNCT &&
        cb_peek(p)->punct == ')') cb_next(p);
    while (!cb_is(p, ')')) {
        if (cb_accept(p, CB_P3('.', '.', '.'))) { f->variadic = true; break; }
        CbSpec spec;
        CbDeclarator d;
        if (!cb_specifiers(p, &spec) || !cb_declarator(p, &spec, &d)) return NULL;
        const CbType *t = d.type;
        if (t->kind == CB_T_ARRAY) t = cb_pointer(p, t->of);
        if (t->kind == CB_T_FUNC) t = cb_pointer(p, t);
        *ONE_PUSH(p->arena, &params) = t;
        *ONE_PUSH(p->arena, &list) = d.name;
        if (!cb_accept(p, ',')) break;
    }
    cb_leave(p);
    if (!cb_expect(p, ')')) return NULL;
    f->params = params.items;
    f->param_count = params.count;
    *names = list.items;
    return f;
}

typedef struct Extent { uint64_t count; bool open; } Extent;

static bool extent(CbParser *p, Extent *out) {
    while (cb_tok(p)->kind == CB_TOK_NAME) {           /* `[static const 4]` of a parameter */
        const CbBind *b = find_bound(p, cb_tok(p)->text, false);
        if (!b || b->kind != CB_BIND_WORD || !is_type_word(b->word)) break;
        cb_next(p);
    }
    out->open = cb_accept(p, ']');
    out->count = 0;
    if (out->open) return true;
    const CbNode *n = cb_constant(p);
    if (!n) return false;
    if (n->kind != CB_INT || (n->type->is_signed && (int64_t)n->number < 0))
        return cb_no(p, ONE_WHY_UNSUPPORTED, "an array of unusual size");
    out->count = n->number;
    return cb_expect(p, ']');
}

static const CbType *suffixes(CbParser *p, const CbType *base, const StrView **names) {
    if (cb_accept(p, '(')) return function_suffix(p, base, names);
    ONE_VEC(Extent) dims = {0};
    while (cb_accept(p, '['))
        if (!extent(p, ONE_PUSH(p->arena, &dims))) return NULL;
    for (uint32_t i = dims.count; base && i-- > 0;) base = cb_array(p, base, dims.items[i].count, dims.items[i].open);
    return base;
}

static bool declarator(CbParser *p, const CbType *base, CbDeclarator *out) {
    if (!pointer_stars(p, &base, out)) return false;
    uint32_t inner = 0;
    if (cb_is(p, '(') && encloses_declarator(p)) {
        inner = p->at + 1;
        if (!cb_skip_parens(p)) return false;
    } else if (cb_tok(p)->kind == CB_TOK_NAME) {
        const CbBind *b = find_bound(p, cb_tok(p)->text, false);
        if (!b || b->kind != CB_BIND_WORD) { out->name = cb_tok(p)->text; cb_next(p); }
    }
    const StrView *names = NULL;
    base = suffixes(p, base, &names);
    if (!base) return false;
    if (!inner) {
        out->type = base;
        if (names) out->param_names = names;
        return true;
    }
    uint32_t end = p->at;                              /* `int (*name)(int)`: first the outside, then the inside */
    p->at = inner;
    if (!cb_enter(p)) return false;
    bool ok = declarator(p, base, out) && cb_expect(p, ')');
    cb_leave(p);
    p->at = end;
    if (names && !out->param_names) out->param_names = names;
    return ok;
}

bool cb_declarator(CbParser *p, const CbSpec *spec, CbDeclarator *out) {
    *out = (CbDeclarator){.align = spec->align, .packed = spec->packed, .is_const = spec->is_const,
                          .overloaded = spec->overloaded};
    if (!declarator(p, spec->type, out) || !cb_attributes(p, &out->align, &out->packed, &out->overloaded)) return false;
    return (out->type = with_lanes(p, out->type)) != NULL;
}

const CbType *cb_type_name(CbParser *p, CbSpec *spec) {
    CbDeclarator d;
    if (!cb_specifiers(p, spec) || !cb_declarator(p, spec, &d)) return NULL;
    return d.name.len ? CB_UNSUPPORTED(p, "a name where a type stands") : d.type;
}

/* ---- Declarations of the headers ---- */

static bool objc_declaration(CbParser *p) {
    cb_next(p);
    bool list = sv_eq_cstr(cb_tok(p)->text, "class");
    if (!list && !sv_eq_cstr(cb_tok(p)->text, "interface"))
        return cb_no(p, ONE_WHY_UNSUPPORTED, "an Objective-C declaration");
    do {
        cb_next(p);
        if (cb_tok(p)->kind != CB_TOK_NAME) return cb_no(p, ONE_WHY_UNSUPPORTED, "an Objective-C declaration");
        cb_bind(p, cb_tok(p)->text, false, CB_BIND_TYPE, cb_basic(CB_CLASS));
        cb_next(p);
        if (cb_is(p, '<') && !skip_protocols(p, cb_basic(CB_CLASS))) return false;
    } while (list && cb_is(p, ','));
    return true;
}

static bool bind_declared(CbParser *p, const CbSpec *spec, const CbDeclarator *d) {
    if (spec->is_typedef) {
        const CbType *t = d->align ? with_align(p, d->type, d->align) : d->type;
        if (t) cb_bind(p, d->name, false, CB_BIND_TYPE, t);
        return t != NULL;
    }
    CbNode *value = NULL;
    if (d->type->kind != CB_T_FUNC && cb_accept(p, '=') && d->is_const && cb_is_number(d->type))
        value = cb_try_constant(p, d->type);
    CbBind *b = cb_bind(p, d->name, false, value ? CB_BIND_VALUE : CB_BIND_GLOBAL, d->type);
    b->is_const = d->is_const;
    b->overloaded = d->overloaded;
    b->value = value;
    if (spec->is_static && !value && d->type->kind != CB_T_FUNC) b->why = "a static variable of a header";
    return true;
}

static bool header_declaration(CbParser *p) {
    if (cb_is(p, '@')) return objc_declaration(p);
    CbSpec spec;
    if (!cb_specifiers(p, &spec)) return false;
    while (!cb_is(p, ';') && cb_tok(p)->kind != CB_TOK_END) {
        CbDeclarator d;
        if (!cb_declarator(p, &spec, &d)) return false;
        if (!d.name.len) return cb_no(p, ONE_WHY_UNSUPPORTED, "a declaration in a form that is not read");
        if (!bind_declared(p, &spec, &d)) return false;
        if (cb_is(p, '{')) return true;                /* the body of an inline function: not now */
        for (uint32_t depth = 0; cb_tok(p)->kind != CB_TOK_END; cb_next(p)) {      /* the rest of an initial value */
            if (!depth && (cb_is(p, ',') || cb_is(p, ';'))) break;
            if (cb_is(p, '(') || cb_is(p, '{') || cb_is(p, '[')) depth++;
            if ((cb_is(p, ')') || cb_is(p, '}') || cb_is(p, ']')) && depth) depth--;
        }
        if (!cb_accept(p, ',')) break;
    }
    return true;
}

/* Reads the declaration of a name in the middle of something else. */
static bool read_text(CbParser *p, const CbText *text) {
    const CbTok *toks = p->toks;
    uint32_t at = p->at, pack = p->pack;
    bool file_text = p->file_text;
    if (!cb_enter(p)) return false;
    bool ok = cb_tokens(p, text->text, &p->toks);
    if (ok) {
        p->at = 0;
        p->pack = text->pack;
        p->file_text = true;
        ok = header_declaration(p);
    }
    cb_leave(p);
    p->toks = toks;
    p->at = at;
    p->pack = pack;
    p->file_text = file_text;
    return ok;
}

void cb_parser_init(CbParser *p, OneCx *cx, const Dcl *func) {
    *p = (CbParser){.cx = cx, .arena = cx->arena, .func = func, .file_text = true};
    static const struct { const char *name; CbBasic type; } types[] = {      /* like typedefs: `id` is a common field */
        {"id", CB_ID}, {"instancetype", CB_ID}, {"Class", CB_ID}, {"SEL", CB_VOID_PTR},
    };
    for (size_t i = 0; i < sizeof types / sizeof *types; i++)
        bind_in(p, true, sv_from_cstr(types[i].name), false, CB_BIND_TYPE, cb_basic(types[i].type));
    bind_in(p, true, sv_from_cstr("_Float16"), false, CB_BIND_TYPE, &float16_type);
    for (size_t i = 0; i < sizeof words / sizeof *words; i++) {
        CbBind *b = bind_in(p, true, sv_from_cstr(words[i].text), false, CB_BIND_WORD, NULL);
        b->word = words[i].word;
        b->why = words[i].why;
    }
    static const struct { const char *name; uint64_t value; } atomic_orders[] = {
        {"__ATOMIC_RELAXED", 0}, {"__ATOMIC_CONSUME", 1}, {"__ATOMIC_ACQUIRE", 2},
        {"__ATOMIC_RELEASE", 3}, {"__ATOMIC_ACQ_REL", 4}, {"__ATOMIC_SEQ_CST", 5},
    };
    for (size_t i = 0; i < sizeof atomic_orders / sizeof *atomic_orders; i++) {
        CbBind *b = bind_in(p, true, sv_from_cstr(atomic_orders[i].name), false, CB_BIND_VALUE, cb_basic(CB_INT32));
        CbNode *v = ONE_NEW(p->arena, CbNode);
        *v = (CbNode){.kind = CB_INT, .type = cb_basic(CB_INT32), .number = atomic_orders[i].value};
        b->value = v;
    }
}
