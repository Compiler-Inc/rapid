/*
 * rt_witness.c — value witness tables of structs and enums (rt_type.h).
 */
#include "rt_source.h"

#include <stdio.h>
#include <string.h>

/* ---- Tables that the runtime has ---- */

/* The table for one counted reference: a Swift object, any object, or the storage of a collection. */
static const char *reference_table(RtEmit *e, const RtType *t, const RtGenericSig *sig) {
    if (t->kind == RT_TY_FUNC) return t->convention == RT_FN_BLOCK ? "_$sBOWV" : NULL;
    if (t->kind == RT_TY_EXISTENTIAL) return t->any_object && !t->nprotos && !t->superclass ? "_$sBOWV" : NULL;
    if (t->kind == RT_TY_PARAM || t->kind == RT_TY_ASSOC || t->kind == RT_TY_OPAQUE) {
        const RtType *same = rt_sig_reduced(sig, t), *superclass;
        if (same != t) return reference_table(e, same, sig);
        if (!rt_sig_class_bound(sig, t, &superclass)) return NULL;
        return superclass && rt_counted_by_swift(superclass->decl) ? "_$sBoWV" : "_$sBOWV";
    }
    if (t->kind == RT_TY_BUILTIN)
        return !strcmp(t->name, "Bo") ? "_$sBoWV" : !strcmp(t->name, "Bb") ? "_$sBbWV" : !strcmp(t->name, "BO") ? "_$sBOWV" : NULL;
    if (t->kind != RT_TY_NOMINAL) return NULL;
    const RtDecl *d = t->decl;
    if (d->kind == RT_DECL_CLASS) return rt_counted_by_swift(d) ? "_$sBoWV" : "_$sBOWV";
    if (d->mangled && (!strcmp(d->mangled, "Sa") || !strcmp(d->mangled, "SD") || !strcmp(d->mangled, "Sh"))) return "_$sBbWV";
    if (d->layout.known) {
        const RtLayout *l = rt_layout(e, t, sig);
        return l && l->fixed && !l->pod && l->size == 8 && l->spare[0] == 0x07 && l->spare[7] == 0xF0 ? "_$sBoWV" : NULL;
    }
    /* around another type: a struct with one field, or an enum with one case */
    const RtType *in = NULL;
    if (d->kind == RT_DECL_STRUCT && d->nfields == 1 && d->fields[0].ref == RT_REF_STRONG) in = d->fields[0].type;
    if (d->kind == RT_DECL_ENUM && d->ncases == 1) {
        if (d->cases[0].indirect && d->cases[0].payload) return "_$sBoWV";
        in = d->cases[0].payload;
    }
    if (in && t->nargs) return (in = rt_type_substitute(e, in, &d->sig, t->args)) ? reference_table(e, in, sig) : NULL;
    return in ? reference_table(e, in, &d->sig) : NULL;
}

const char *rt_value_witness_symbol(RtEmit *e, const RtDecl *d) {
    if (d->kind == RT_DECL_CLASS) return "_$sBOWV";     /* of the classes only CF types have a table in their metadata */
    const RtLayout *l = rt_decl_layout(e, d);
    if (!l) return NULL;
    const bool noncopy = d->not_copyable && !d->maybe_copyable;
    if (l->fixed && !l->size && (d->kind == RT_DECL_STRUCT || !d->ncases) && !noncopy && !d->not_escapable) return "_$sytWV";
    /* the size of a struct or union from a header is no reason to share the functions of a number */
    if (l->fixed && (d->kind == RT_DECL_STRUCT || d->origin == RT_ORIGIN_C || d->layout.known) && !d->layout.c_record && !noncopy && !d->not_escapable) {
        if (l->pod && !l->xi && l->size == l->align) {
            switch (l->size) {
            case 1: return "_$sBi8_WV";
            case 2: return "_$sBi16_WV";
            case 4: return "_$sBi32_WV";
            case 8: return "_$sBi64_WV";
            case 16: return "_$sBi128_WV";
            default: break;
            }
        }
        const RtField *f = l->size == 8 && !l->pod && d->nfields == 1 ? &d->fields[0] : NULL;
        const char *s = f && f->ref == RT_REF_STRONG ? reference_table(e, f->type, &d->sig) : NULL;
        if (s) return s;
    }
    return rt_symbol(e, d, RT_SYM_VALUE_WITNESSES);
}

/* ---- Code ----
 * A function is written once to learn how much room for temporary values it needs, and again if the guess was wrong.
 * x16 and x17 belong to the helpers below; x19 and x20 hold the addresses that the function was called with. */

typedef struct { size_t at; int label; } Fix;

typedef struct Helper {             /* one operation on one type, called from the functions of the types around it */
    struct Helper *next;
    const char *sym;
    int op;
    const RtType *type;
    const RtGenericSig *sig;
} Helper;

typedef struct {
    RtEmit *e;
    MeBuilder *me;
    int sec;
    bool shared;                    /* every object that uses the type has the code */
    const char *self;               /* whose code this is */
    const RtGenericSig *sig;
    Fix *fixes;
    size_t nfixes, fixes_cap;
    size_t *labels;                 /* where each label is */
    size_t nlabels, labels_cap;
    uint32_t temp, most;            /* room in use now, and at most */
    const char *name;               /* the function being written, and where it starts */
    size_t start;
    Helper *helpers, **last;        /* still to be written */
    const RtDecl *object;           /* not a value: the fields of an object of this class, at `places` */
    const uint32_t *places;
    bool in_module;                 /* the function being written is seen by the other files */
} Code;

typedef struct {
    int base;                       /* a register; 31 is the stack pointer */
    uint32_t off;
    const uint8_t *clear;           /* bits that belong to an enum around this value: read as zero. NULL: none */
} Loc;

enum { SP = 31, ZR = 31, FROM_TEMP = 128 * 1024 };
enum { COND_EQ = 0, COND_NE, COND_HS, COND_LO, COND_HI = 8, COND_LS };

static void op(Code *c, uint32_t word) { me_emit_u32(c->me, c->sec, word); }
static size_t here(const Code *c) { return c->me->secs[c->sec].len; }

static void *more(Code *c, void *old, size_t *cap, size_t count, size_t size) {
    if (count < *cap) return old;
    size_t now = *cap ? *cap * 2u : 32u;
    void *to = arena_alloc(c->e->arena, now * size, 8);
    if (count) memcpy(to, old, count * size);
    *cap = now;
    return to;
}

static int label(Code *c) {
    c->labels = (size_t *)more(c, c->labels, &c->labels_cap, c->nlabels, sizeof(size_t));
    c->labels[c->nlabels] = SIZE_MAX;
    return (int)c->nlabels++;
}
static void place(Code *c, int l) { c->labels[l] = here(c); }
static void jump_word(Code *c, uint32_t word, int l) {
    c->fixes = (Fix *)more(c, c->fixes, &c->fixes_cap, c->nfixes, sizeof(Fix));
    c->fixes[c->nfixes++] = (Fix){ here(c), l };
    op(c, word);
}
static void jump(Code *c, int l) { jump_word(c, 0x54000000u | 14u, l); }        /* always */
static void jump_if(Code *c, uint32_t cond, int l) { jump_word(c, 0x54000000u | cond, l); }
static void jump_zero(Code *c, int reg, int l) { jump_word(c, 0x34000000u | (uint32_t)reg, l); }
static void jump_not_zero(Code *c, int reg, int l) { jump_word(c, 0x35000000u | (uint32_t)reg, l); }

static void ret(Code *c) { op(c, 0xD65F03C0u); }
static void number(Code *c, int reg, uint64_t v) { me_emit_mov_imm64(c->me, c->sec, reg, v); }
static void call(Code *c, const char *symbol) { me_emit_bl(c->me, c->sec, symbol); }
static void call_reg(Code *c, int reg) { op(c, 0xD63F0000u | (uint32_t)reg << 5); }
static void move(Code *c, int to, int from) { if (to != from) op(c, me_mov_x(to, from)); }
/* 64-bit operations on registers */
static void math(Code *c, uint32_t word, int to, int a, int b) { op(c, word | (uint32_t)b << 16 | (uint32_t)a << 5 | (uint32_t)to); }
enum { AND = 0x8A000000u, ORR = 0xAA000000u, EOR = 0xCA000000u, BIC = 0x8A200000u, ADD = 0x8B000000u, SUB = 0xCB000000u, SUBS = 0xEB000000u };
static void bits_of(Code *c, int to, int from, uint32_t start, uint32_t len) {      /* ubfx */
    op(c, 0xD3400000u | start << 16 | (start + len - 1u) << 10 | (uint32_t)from << 5 | (uint32_t)to);
}
static void shift_left(Code *c, int to, int from, uint32_t by) {
    if (by) op(c, 0xD3400000u | (64u - by) << 16 | (63u - by) << 10 | (uint32_t)from << 5 | (uint32_t)to);
    else move(c, to, from);
}
static void or_shifted(Code *c, int to, int a, int b, uint32_t by) { math(c, ORR | by << 10, to, a, b); }
static void compare(Code *c, int reg, uint64_t with) {
    if (with < 4096) { op(c, 0xF1000000u | (uint32_t)with << 10 | (uint32_t)reg << 5 | ZR); return; }
    number(c, 17, with);
    math(c, SUBS, ZR, reg, 17);
}
static void add_number(Code *c, int to, int from, uint64_t n) {
    if (n < 4096) { op(c, me_add_imm(to, from, (uint32_t)n)); return; }
    number(c, 17, n);
    op(c, 0x8B206000u | 17u << 16 | (uint32_t)from << 5 | (uint32_t)to);        /* works on sp */
}
static void subtract(Code *c, int to, int from, uint64_t n) {
    if (n < 4096) { if (n || to != from) op(c, me_sub_imm(to, from, (uint32_t)n)); return; }
    number(c, 17, n);
    math(c, SUB, to, from, 17);
}
static void address(Code *c, int reg, Loc l) {
    if (l.base == SP || l.off) add_number(c, reg, l.base, l.off);
    else move(c, reg, l.base);
}

static uint32_t log2_of(uint32_t size) { return size == 8 ? 3u : size == 4 ? 2u : size == 2 ? 1u : 0u; }
static uint32_t piece(uint32_t left) { return left >= 8 ? 8u : left >= 4 ? 4u : left >= 2 ? 2u : 1u; }

static void access(Code *c, bool load, int reg, int base, uint32_t off, uint32_t size) {
    uint32_t p2 = log2_of(size), word = 0x38000000u | p2 << 30 | (load ? 0x400000u : 0u) | (uint32_t)reg;
    if (off % size == 0 && off / size < 4096) {
        op(c, word | 0x01000000u | (off / size) << 10 | (uint32_t)base << 5);
    } else if (off < 256) {
        op(c, word | off << 12 | (uint32_t)base << 5);
    } else {
        add_number(c, 17, base, off);
        op(c, word | 0x01000000u | 17u << 5);
    }
}
static void store(Code *c, int reg, Loc l, uint32_t size) { access(c, false, reg, l.base, l.off, size); }
static uint64_t mask_at(const uint8_t *mask, uint32_t at, uint32_t size) {
    uint64_t v = 0;
    for (uint32_t i = 0; mask && i < size; i++) v |= (uint64_t)mask[at + i] << (i * 8u);
    return v;
}
static void load(Code *c, int reg, Loc l, uint32_t size) {      /* without the bits to be cleared */
    access(c, true, reg, l.base, l.off, size);
    uint64_t clear = mask_at(l.clear, 0, size);
    if (!clear) return;
    number(c, 16, clear);
    math(c, BIC, reg, reg, 16);
}
static Loc at(Loc l, uint32_t off) { return (Loc){ l.base, l.off + off, l.clear ? l.clear + off : NULL }; }
static Loc raw(Loc l) { return (Loc){ l.base, l.off, NULL }; }

/* All bytes as they are. */
static void copy_bytes(Code *c, Loc to, Loc from, uint32_t size) {
    if (size > 64) {
        address(c, 0, to);
        address(c, 1, from);
        number(c, 2, size);
        call(c, "_memcpy");
        return;
    }
    for (uint32_t i = 0; i < size;) {
        uint32_t n = piece(size - i);
        load(c, 8, raw(at(from, i)), n);
        store(c, 8, raw(at(to, i)), n);
        i += n;
    }
}

static Loc temporary(Code *c, uint32_t size) {
    Loc l = { SP, c->temp, NULL };
    if (size > FROM_TEMP || c->temp > FROM_TEMP) {
        rt_refuse(c->e, "%s: a value of %u bytes is too large to be held on the stack", c->self, size);
        return l;
    }
    c->temp += (size + 15u) & ~15u;
    if (c->temp > c->most) c->most = c->temp;
    return l;
}

/* A value with the bits of the enum around it cleared, at a place of its own. */
static Loc cleared(Code *c, Loc from, uint32_t size) {
    Loc to = temporary(c, size);
    for (uint32_t i = 0; i < size;) {
        uint32_t n = piece(size - i);
        load(c, 8, at(from, i), n);
        store(c, 8, at(to, i), n);
        i += n;
    }
    return to;
}

/* ---- Bits of enums ---- */

typedef struct { uint32_t off, size, start, len, pos; } Run;        /* bits of one piece of memory, and their place in a number */
typedef struct { Run *v; size_t n, cap; uint32_t bits; } Runs;

/* The bits that are set in `mask` (or not set) are the next ones of the number, the lowest first, up to `most` bits. */
static void add_runs(Code *c, Runs *r, const uint8_t *mask, bool inverted, uint32_t size, uint32_t most) {
    for (uint32_t off = 0; off < size;) {
        uint32_t n = piece(size - off);
        uint64_t m = mask_at(mask, off, n);
        if (inverted) m = ~m & (n == 8 ? ~UINT64_C(0) : (UINT64_C(1) << (n * 8u)) - 1u);
        while (m && r->bits < most) {
            uint32_t start = (uint32_t)__builtin_ctzll(m);
            uint64_t from = m >> start;
            uint32_t len = ~from ? (uint32_t)__builtin_ctzll(~from) : 64u;
            if (len > most - r->bits) len = most - r->bits;
            r->v = (Run *)more(c, r->v, &r->cap, r->n, sizeof(Run));
            r->v[r->n++] = (Run){ off, n, start, len, r->bits };
            r->bits += len;
            m &= len + start >= 64 ? 0 : ~UINT64_C(0) << (start + len);
        }
        off += n;
    }
}

/* The number into `reg`. Uses x9 and x10. */
static void gather(Code *c, const Runs *r, Loc l, int reg) {
    if (!r->n) { number(c, reg, 0); return; }
    for (size_t i = 0; i < r->n; i++) {
        const Run *u = &r->v[i];
        if (!i || u->off != u[-1].off) load(c, 9, at(l, u->off), u->size);
        bits_of(c, i ? 10 : reg, 9, u->start, u->len);
        if (i) or_shifted(c, reg, reg, 10, u->pos);
    }
}

/* Writes the whole payload: the numbers in the registers to their places, all other bits 0; or, with `keep`, those bits
 * that `clear` does not have stay as they are. Uses x9 and x10. A number
 * has at most 32 bits. */
static void scatter(Code *c, const Runs *const *rs, const int *regs, size_t count, const uint8_t *clear, bool keep, uint32_t size,
                    Loc l) {
    for (uint32_t off = 0; off < size;) {
        uint32_t n = piece(size - off);
        bool empty = true;
        if (keep) {
            if (!mask_at(clear, off, n)) { off += n; continue; }
            load(c, 9, (Loc){ l.base, l.off + off, clear + off }, n);
            empty = false;
        }
        for (size_t k = 0; k < count; k++) {
            for (size_t i = 0; i < rs[k]->n; i++) {
                const Run *u = &rs[k]->v[i];
                if (u->off != off) continue;
                bits_of(c, 10, regs[k], u->pos, u->len);
                if (empty) shift_left(c, 9, 10, u->start);
                else or_shifted(c, 9, 9, 10, u->start);
                empty = false;
            }
        }
        store(c, empty ? ZR : 9, at(raw(l), off), n);
        off += n;
    }
}

/* ---- Extra values ---- */

/* How the values are written that no value of a type has, for the first that nobody uses yet and those after it. */
typedef struct {
    uint32_t count;                 /* how many there are */
    uint32_t off;
    const RtEnumLayout *cases;      /* NULL: a number of `size` bytes, `first` + the index */
    uint32_t size;
    uint32_t first;                 /* also with `cases`: the enums around use that many */
    uint32_t tables;                /* RtLayout.xi_tables */
} Extra;

static bool find_extra(RtEmit *e, const RtLayout *l, const RtGenericSig *sig, Extra *x) {
    *x = (Extra){ .count = l->xi, .size = 8 };
    if (!l->xi) return true;
    for (;;) {
        const RtType *t = l->xi_type;
        x->off += l->xi_offset;
        x->first += l->xi_first;
        if (!t) return rt_refuse(e, "extra values of an unknown part");
        x->tables = l->xi_tables;
        if (x->tables) return true;
        if (t->kind == RT_TY_BUILTIN && !strcmp(t->name, "Bi1_")) {
            x->size = 1;
            x->first += 2;
            return true;
        }
        if (t->kind == RT_TY_EXISTENTIAL) {
            const RtLayout *in = rt_layout(e, t, sig);
            if (in && in->has_buffer) x->off += 24;     /* the type of the value */
            return in != NULL;
        }
        if (t->kind != RT_TY_NOMINAL || t->decl->kind == RT_DECL_CLASS) return true;       /* a pointer */
        const RtDecl *d = t->decl;
        if (d->layout.known) {
            if (d->layout.xi_kind == RT_XI_BOOL) {
                x->size = 1;
                x->first += 2;
            } else if (d->layout.xi_kind != RT_XI_POINTER && d->layout.xi_kind != RT_XI_STRING && d->layout.xi_kind != RT_XI_NULL_ONLY) {
                return rt_refuse(e, "how the extra values of '%s' are written is not known", d->name);
            }
            return true;
        }
        const RtLayout *own = d->kind == RT_DECL_ENUM ? rt_layout(e, t, sig) : NULL;
        const RtEnumLayout *c = own ? rt_enum_type_layout(e, t, sig) : NULL;
        if (!c) return rt_refuse(e, "extra values of '%s'", d->name);
        if (c->strategy == RT_ENUM_TAG_ONLY) {
            x->size = own->size;
            x->first += (uint32_t)d->ncases;
            return true;
        }
        if (c->strategy == RT_ENUM_MULTI_PAYLOAD) {
            x->cases = c;
            return true;
        }
        x->first += c->xi_used;
        size_t i = 0;
        while (i < d->ncases && c->order[i] != 0) i++;
        if (i == d->ncases) return rt_refuse(e, "extra values of '%s'", d->name);
        if (d->cases[i].indirect) return true;          /* the box */
        const RtType *p = rt_part_type(e, d, t->nargs ? t->args : NULL, d->cases[i].payload);
        if (!p || !(l = rt_layout(e, p, sig))) return false;
    }
}

static void extra_runs(Code *c, const RtEnumLayout *k, Runs *r) {
    add_runs(c, r, k->xi_first, false, k->payload_size, 32);
    add_runs(c, r, k->xi_rest, false, k->payload_size, 32);
}

/* The index of an extra value into x8. A value that is none gives a number of at least `count`. */
static void read_extra(Code *c, const Extra *x, Loc l) {
    l = at(l, x->off);
    if (x->tables) {
        load(c, 8, l, 8);
        load(c, 9, at(l, 8), 8);
        bits_of(c, 8, 8, 0, 31);
        number(c, 10, UINT64_C(0xF000000000000007));    /* bits that no address of a table has */
        math(c, 0xEA000000u, ZR, 9, 10);                /* tst x9, x10 */
        op(c, 0xDA9F0000u | COND_NE << 12 | 8u << 5 | 8u);          /* csinv x8, x8, xzr, ne */
        subtract(c, 8, 8, x->first);
        return;
    }
    if (!x->cases) {
        load(c, 8, l, x->size);
        subtract(c, 8, 8, x->first);
        return;
    }
    Runs r = { 0 };
    const RtEnumLayout *k = x->cases;
    extra_runs(c, k, &r);
    gather(c, &r, l, 8);
    uint32_t bits = r.bits;
    if (k->extra_tag_bytes && bits < 32) {
        load(c, 9, at(l, k->payload_size), k->extra_tag_bytes);
        or_shifted(c, 8, 8, 9, bits);
        bits += k->extra_tag_bytes * 8u;
    }
    number(c, 9, bits >= 64 ? ~UINT64_C(0) : (UINT64_C(1) << bits) - 1u);
    math(c, EOR, 8, 8, 9);
    subtract(c, 8, 8, x->first);
}

/* Write the extra value whose index is in x8. Changes x8. */
static void write_extra(Code *c, const Extra *x, Loc l) {
    l = at(l, x->off);
    if (x->first) add_number(c, 8, 8, x->first);
    if (x->tables) {
        store(c, 8, l, 8);
        number(c, 8, 1);
        store(c, 8, at(l, 8), 8);
        for (uint32_t i = 1; i < x->tables; i++) store(c, ZR, at(l, 8u + i * 8u), 8);
        return;
    }
    if (!x->cases) { store(c, 8, l, x->size); return; }
    const RtEnumLayout *k = x->cases;
    Runs r = { 0 };
    extra_runs(c, k, &r);
    op(c, 0x2A2003E0u | 8u << 16 | 8u);     /* mvn w8, w8 */
    if (r.n) scatter(c, (const Runs *const[]){ &r }, (const int[]){ 8 }, 1, NULL, false, k->payload_size, l);
    if (!k->extra_tag_bytes) return;
    if (r.bits < 32) bits_of(c, 8, 8, r.bits, 32u - r.bits);
    store(c, r.bits < 32 ? 8 : ZR, at(l, k->payload_size), k->extra_tag_bytes);
}

/* ---- Cases ----
 * Cases are numbered as the runtime does, those with a payload first. */

static bool payload_extra(RtEmit *e, const RtDecl *d, const RtType *t, const RtEnumLayout *k, const RtGenericSig *sig, Extra *x) {
    *x = (Extra){ .count = 0 };
    if (!k->xi_used) return true;
    /* the enum has the unused values of its payload after its own cases; before them come those that the cases use */
    RtLayout around = { .xi = k->xi_used, .xi_type = t };
    if (!find_extra(e, &around, sig, x)) return false;
    if (x->first < k->xi_used) return rt_refuse(e, "extra values of '%s'", d->name);
    x->first -= k->xi_used;
    return true;
}

/* The number of the case into w0. Uses x8 to x12. */
static bool read_case(Code *c, const RtDecl *d, const RtType *t, const RtLayout *l, const RtEnumLayout *k, Loc v) {
    if (v.base == 0) {
        move(c, 12, 0);
        v.base = 12;
    }
    switch (k->strategy) {
    case RT_ENUM_EMPTY: number(c, 0, 0); return true;
    case RT_ENUM_TAG_ONLY:
        if (l->size) load(c, 0, v, l->size);
        else number(c, 0, 0);
        return true;
    case RT_ENUM_SINGLE_PAYLOAD: {
        Extra x;
        if (!payload_extra(c->e, d, t, k, c->sig, &x)) return false;
        int none = label(c), end = label(c);
        if (k->extra_tag_bytes) {
            load(c, 11, at(v, k->payload_size), k->extra_tag_bytes);
            jump_zero(c, 11, none);
            uint32_t n = k->payload_size >= 4 ? 4u : k->payload_size;
            if (n == 3) {
                load(c, 0, v, 2);
                load(c, 9, at(v, 2), 1);
                or_shifted(c, 0, 0, 9, 16);
            } else if (n) {
                load(c, 0, v, n);
            } else {
                number(c, 0, 0);
            }
            if (n < 4) {
                subtract(c, 11, 11, 1);
                or_shifted(c, 0, 0, 11, n * 8u);
            }
            add_number(c, 0, 0, (uint64_t)k->xi_used + 1u);
            jump(c, end);
        }
        place(c, none);
        if (k->xi_used) {
            read_extra(c, &x, v);
            compare(c, 8, k->xi_used);
            op(c, 0x1A800400u | 8u << 16 | COND_HS << 12 | ZR << 5);        /* csinc w0, wzr, w8, hs */
        } else {
            number(c, 0, 0);
        }
        place(c, end);
        return true;
    }
    case RT_ENUM_MULTI_PAYLOAD: {
        Runs tag = { 0 };
        if (k->tag_mask) add_runs(c, &tag, k->tag_mask, false, k->payload_size, 32);
        if (tag.bits < k->tag_mask_bits) return rt_refuse(c->e, "too many cases in '%s'", d->name);
        gather(c, &tag, v, 0);
        if (k->extra_tag_bytes) {
            load(c, 9, at(v, k->payload_size), k->extra_tag_bytes);
            or_shifted(c, 0, 0, 9, tag.bits);
        }
        if (!k->nempty) return true;
        int end = label(c);
        compare(c, 0, k->npayload);
        jump_if(c, COND_LO, end);
        Runs rest = { 0 };
        add_runs(c, &rest, k->common_spare, true, k->payload_size, 32);
        gather(c, &rest, v, 8);
        if (rest.bits < 32) {
            subtract(c, 0, 0, k->npayload);
            or_shifted(c, 8, 8, 0, rest.bits);
        }
        add_number(c, 0, 8, k->npayload);
        place(c, end);
        return true;
    }
    }
    return rt_refuse(c->e, "cases of '%s'", d->name);
}

/* Make w1 the case of the value at v, whose payload is already there. Uses x8 to x11. */
static bool write_case(Code *c, const RtDecl *d, const RtType *t, const RtLayout *l, const RtEnumLayout *k, Loc v) {
    uint32_t size = k->payload_size;
    Loc behind = at(v, size);
    int end = label(c), empty = label(c);
    op(c, 0x2A0103E0u | 1u);        /* mov w1, w1: the upper half may hold anything */
    switch (k->strategy) {
    case RT_ENUM_EMPTY: break;
    case RT_ENUM_TAG_ONLY:
        if (l->size) store(c, 1, v, l->size);
        break;
    case RT_ENUM_SINGLE_PAYLOAD: {
        Extra x;
        if (!payload_extra(c->e, d, t, k, c->sig, &x)) return false;
        if (!k->nempty) break;
        if (k->extra_tag_bytes) {
            compare(c, 1, k->xi_used);
            jump_if(c, COND_HI, empty);
            store(c, ZR, behind, k->extra_tag_bytes);
        }
        jump_zero(c, 1, end);
        if (k->xi_used) {
            subtract(c, 8, 1, 1);
            write_extra(c, &x, v);
        }
        if (!k->extra_tag_bytes) break;
        jump(c, end);
        place(c, empty);
        subtract(c, 8, 1, (uint64_t)k->xi_used + 1u);
        for (uint32_t i = 0; i < size;) {
            uint32_t n = piece(size - i);
            if (i >= 4) {
                store(c, ZR, at(v, i), n);
            } else {
                if (i) bits_of(c, 9, 8, i * 8u, 32u - i * 8u);
                store(c, i ? 9 : 8, at(v, i), n);
            }
            i += n;
        }
        if (size >= 4) {
            number(c, 9, 1);
        } else {
            if (size) bits_of(c, 9, 8, size * 8u, 32u - size * 8u);
            else move(c, 9, 8);
            add_number(c, 9, 9, 1);
        }
        store(c, 9, behind, k->extra_tag_bytes);
        break;
    }
    case RT_ENUM_MULTI_PAYLOAD: {
        Runs tag = { 0 };
        if (k->tag_mask) add_runs(c, &tag, k->tag_mask, false, size, 32);
        if (k->nempty) {
            compare(c, 1, k->npayload);
            jump_if(c, COND_HS, empty);
        }
        if (tag.bits) scatter(c, (const Runs *const[]){ &tag }, (const int[]){ 1 }, 1, k->common_spare, true, size, v);
        if (k->extra_tag_bytes) {
            bits_of(c, 8, 1, tag.bits, 32u - tag.bits);
            store(c, 8, behind, k->extra_tag_bytes);
        }
        if (!k->nempty) break;
        jump(c, end);
        place(c, empty);
        Runs rest = { 0 };
        add_runs(c, &rest, k->common_spare, true, size, 32);
        subtract(c, 8, 1, k->npayload);
        if (rest.bits < 32) {
            if (rest.bits) bits_of(c, 11, 8, rest.bits, 32u - rest.bits);
            else move(c, 11, 8);
            add_number(c, 11, 11, k->npayload);
        } else {
            number(c, 11, k->npayload);
        }
        scatter(c, (const Runs *const[]){ &rest, &tag }, (const int[]){ 8, 11 }, 2, NULL, false, size, v);
        if (k->extra_tag_bytes) {
            bits_of(c, 8, 11, tag.bits, 32u - tag.bits);
            store(c, 8, behind, k->extra_tag_bytes);
        }
        break;
    }
    }
    place(c, end);
    return true;
}

/* ---- Copy, move and destroy ---- */

typedef enum {
    DO_COPY = 0,        /* `to` has the bytes of `from`: make it a value of its own */
    DO_TAKE,            /* the same, but `from` ends: only what knows its own address has to do something */
    DO_DESTROY,         /* `to` */
    DO_ASSIGN_COPY,     /* replace the value in `to` */
    DO_ASSIGN_TAKE,
} Do;

typedef struct { const char *retain, *release; } Counted;
static const Counted kNative = { "_swift_retain", "_swift_release" }, kUnknown = { "_swift_unknownObjectRetain", "_swift_unknownObjectRelease" },
                     kBridge = { "_swift_bridgeObjectRetain", "_swift_bridgeObjectRelease" },
                     kError = { "_swift_errorRetain", "_swift_errorRelease" }, kBlock = { "__Block_copy", "__Block_release" },
                     kUnowned = { "_swift_unownedRetain", "_swift_unownedRelease" };

enum { MOST_INLINE = 24, MOST_DEPTH = 200 };

static const RtType *member(Code *c, const RtType *around, const RtType *t) {
    return rt_part_type(c->e, around->decl, around->nargs ? around->args : NULL, t);
}

/* The counted reference that a value of the type is, with the null that an Optional around it may add; else NULL.
 * All functions that count accept null. */
static const Counted *counted(Code *c, const RtType *t, unsigned depth) {
    if (depth > MOST_DEPTH) return NULL;
    switch (t->kind) {
    case RT_TY_FUNC: return t->convention == RT_FN_BLOCK ? &kBlock : NULL;
    case RT_TY_PARAM:
    case RT_TY_OPAQUE:
    case RT_TY_ASSOC: {
        const RtType *same = rt_sig_reduced(c->sig, t), *superclass;
        if (same != t) return counted(c, same, depth + 1u);
        if (!rt_sig_class_bound(c->sig, t, &superclass)) return NULL;
        return superclass && rt_counted_by_swift(superclass->decl) ? &kNative : &kUnknown;
    }
    case RT_TY_EXISTENTIAL: {
        const RtLayout *l = rt_layout(c->e, t, c->sig);
        if (!l || l->has_buffer || l->size != 8) return NULL;
        for (size_t i = 0; i < t->nprotos; i++)
            if (t->protos[i]->is_error) return &kError;
        return t->superclass && rt_counted_by_swift(t->superclass->decl) ? &kNative : &kUnknown;
    }
    case RT_TY_BUILTIN:
        return !strcmp(t->name, "Bo") ? &kNative : !strcmp(t->name, "Bb") ? &kBridge : !strcmp(t->name, "BO") ? &kUnknown : NULL;
    case RT_TY_NOMINAL: break;
    default: return NULL;
    }
    const RtDecl *d = t->decl;
    if (d->kind == RT_DECL_CLASS) return rt_counted_by_swift(d) ? &kNative : &kUnknown;
    if (d->kind == RT_DECL_STRUCT && d->layout.known && !d->layout.c_record && d->nfields == 1 && d->fields[0].ref == RT_REF_STRONG) {
        /* made by the importer around an object, as for a typedef that is a type of its own: there is nothing else in it */
        const RtType *in = member(c, t, d->fields[0].type);
        const RtLayout *l = in ? rt_layout(c->e, in, c->sig) : NULL;
        return l && l->fixed && l->size == d->layout.size ? counted(c, in, depth + 1u) : NULL;
    }
    if (d->kind != RT_DECL_ENUM || d->layout.known || d->resilient) return NULL;
    const RtEnumLayout *k = rt_enum_type_layout(c->e, t, c->sig);
    if (!k || k->strategy != RT_ENUM_SINGLE_PAYLOAD || k->xi_used > 1 || k->extra_tag_bytes) return NULL;
    for (size_t i = 0; i < d->ncases; i++) {
        if (k->order[i] != 0) continue;
        if (d->cases[i].indirect) return &kNative;
        const RtType *p = member(c, t, d->cases[i].payload);
        /* the one case without payload has to be null: the first extra value of the reference itself */
        if (!p || (k->xi_used && p->kind == RT_TY_NOMINAL && p->decl->kind == RT_DECL_ENUM)) return NULL;
        return counted(c, p, depth + 1u);
    }
    return NULL;
}

/* Optional and the like can be copied if their arguments can. */
static bool copyable(const Code *c, const RtType *t, unsigned depth) {
    if (depth > MOST_DEPTH) return false;
    if (t->kind == RT_TY_TUPLE) {
        for (size_t i = 0; i < t->nelems; i++)
            if (!copyable(c, t->elems[i].type, depth + 1u)) return false;
        return true;
    }
    if (t->kind == RT_TY_PARAM) {
        size_t i = c->sig && c->sig->params ? rt_sig_param_ordinal(c->sig, t->depth, t->index) : SIZE_MAX;
        return i == SIZE_MAX || i >= rt_sig_param_count(c->sig) || !c->sig->params[i].not_copyable;
    }
    if (t->kind != RT_TY_NOMINAL || (!t->decl->not_copyable && !t->decl->has_deinit)) return true;
    if (!t->decl->maybe_copyable || t->decl->has_deinit) return false;
    for (size_t i = 0; i < t->nargs; i++)
        if (!copyable(c, t->args[i], depth + 1u)) return false;
    return true;
}

static bool perform(Code *c, Do what, const RtType *t, Loc to, Loc from, unsigned depth);

static bool assigns(Do what) { return what == DO_ASSIGN_COPY || what == DO_ASSIGN_TAKE; }

static void one_reference(Code *c, Do what, const Counted *r, Loc to, Loc from) {
    uint64_t others = mask_at(to.clear, 0, 8);
    switch (what) {
    case DO_TAKE: return;
    case DO_DESTROY:
        load(c, 0, to, 8);
        call(c, r->release);
        return;
    case DO_COPY:
        load(c, 0, from, 8);
        call(c, r->retain);
        if (r != &kBlock) return;       /* a block may move */
        if (others) {
            load(c, 8, raw(from), 8);
            number(c, 9, others);
            math(c, AND, 8, 8, 9);
            math(c, ORR, 0, 0, 8);
        }
        store(c, 0, to, 8);
        return;
    case DO_ASSIGN_COPY:
        load(c, 21, from, 8);
        move(c, 0, 21);
        call(c, r->retain);
        if (r == &kBlock) move(c, 21, 0);
        load(c, 0, to, 8);
        store(c, 21, to, 8);
        call(c, r->release);
        return;
    case DO_ASSIGN_TAKE:
        load(c, 8, from, 8);
        load(c, 0, to, 8);
        store(c, 8, to, 8);
        call(c, r->release);
        return;
    }
}

/* Replace a value as a whole. The old one ends last, when `to` is complete. */
static bool replace(Code *c, Do what, const RtType *t, const RtLayout *l, Loc to, Loc from, unsigned depth) {
    uint32_t before = c->temp;
    bool copy = what == DO_ASSIGN_COPY, ok = true;
    if (l->bitwise_takable) {
        if (copy) {
            Loc fresh = temporary(c, l->size);
            copy_bytes(c, fresh, from, l->size);
            ok = perform(c, DO_COPY, t, fresh, from, depth);
            from = fresh;
        }
        Loc old = temporary(c, l->size);
        copy_bytes(c, old, to, l->size);
        copy_bytes(c, to, from, l->size);
        ok = ok && perform(c, DO_DESTROY, t, old, old, depth);
    } else {
        if (copy) {
            Loc fresh = temporary(c, l->size);
            copy_bytes(c, fresh, from, l->size);
            ok = perform(c, DO_COPY, t, fresh, from, depth);
            from = fresh;
        }
        ok = ok && perform(c, DO_DESTROY, t, to, to, depth);
        copy_bytes(c, to, from, l->size);
        ok = ok && perform(c, DO_TAKE, t, to, from, depth);
    }
    c->temp = before;
    return ok && !c->e->error;
}

/* A weak or unowned reference that the runtime wants to have the address of. */
static void by_address(Code *c, Do what, const char *family, Loc to, Loc from) {
    static const char *const kDo[] = { "CopyInit", "TakeInit", "Destroy", "CopyAssign", "TakeAssign" };
    char name[64];
    snprintf(name, sizeof(name), "_swift_%s%s", family, kDo[what]);
    address(c, 0, to);
    if (what != DO_DESTROY) address(c, 1, from);
    call(c, name);
}

static bool field(Code *c, Do what, const RtField *f, const RtType *t, const RtLayout *l, Loc to, Loc from, unsigned depth) {
    if (f->ref == RT_REF_STRONG) return perform(c, what, t, to, from, depth);
    const RtType *obj = t;
    if (obj->kind == RT_TY_NOMINAL && obj->decl->kind == RT_DECL_ENUM && obj->nargs == 1) obj = obj->args[0];
    const Counted *r = NULL;
    if (obj->kind == RT_TY_EXISTENTIAL) r = obj->superclass && rt_counted_by_swift(obj->superclass->decl) ? &kNative : &kUnknown;
    else r = counted(c, obj, depth);
    if (!r) return rt_refuse(c->e, "%s: reference to a type that is not a class", f->name);
    if (f->ref == RT_REF_UNOWNED && r == &kNative) {
        one_reference(c, what, &kUnowned, to, from);
    } else {
        by_address(c, what, f->ref == RT_REF_WEAK ? r == &kNative ? "weak" : "unknownObjectWeak" : "unknownObjectUnowned", to, from);
    }
    if (assigns(what)) copy_bytes(c, at(to, 8), at(from, 8), l->size - 8u);     /* its witness tables */
    return true;
}

/* How many calls a value needs, up to `most`. */
static uint32_t weight(Code *c, const RtType *t, uint32_t most, unsigned depth) {
    const RtLayout *l = t->kind == RT_TY_NOMINAL && t->decl->kind == RT_DECL_CLASS ? NULL : rt_layout(c->e, t, c->sig);
    if (l && l->pod) return 0;
    if (!l || !most || depth > MOST_DEPTH) return 1;
    uint32_t n = 0;
    if (t->kind == RT_TY_TUPLE) {
        for (size_t i = 0; n < most && i < t->nelems; i++) n += weight(c, t->elems[i].type, most - n, depth + 1u);
        return n;
    }
    if (t->kind != RT_TY_NOMINAL || t->decl->layout.known || counted(c, t, depth)) return 1;
    const RtDecl *d = t->decl;
    for (size_t i = 0; n < most && i < d->nfields; i++) {
        const RtType *f = d->fields[i].ref == RT_REF_STRONG ? member(c, t, d->fields[i].type) : NULL;
        n += f ? weight(c, f, most - n, depth + 1u) : 1u;
    }
    for (size_t i = 0; n < most && i < d->ncases; i++) {
        if (!d->cases[i].payload) continue;
        const RtType *p = d->cases[i].indirect ? NULL : member(c, t, d->cases[i].payload);
        n += p ? weight(c, p, most - n, depth + 1u) : 1u;
    }
    return n;
}

/* Call a function that does it for one type, so that types in types do not multiply the code. */
static bool by_helper(Code *c, Do what, const RtType *t, const RtLayout *l, Loc to, Loc from) {
    static const char *const kDo[] = { "copy", "take", "destroy", "assign_copy", "assign_take" };
    const char *name = rt_mangled_type(c->e, t);
    if (!name) return false;
    /* what a generic parameter is depends on the declaration */
    const char *in = c->sig && c->sig->ndepths ? c->self : "";
    size_t n = strlen(name) + strlen(in) + 32u;
    char *sym = (char *)arena_alloc(c->e->arena, n, 1);
    snprintf(sym, n, "l_rt_%s.%s%s%s", kDo[what], in, *in ? "." : "", name);
    if (me_find_sym(c->me, sym) < 0) {
        me_sym(c->me, sym);
        Helper *h = ARENA_ALLOC(c->e->arena, Helper);
        *h = (Helper){ .sym = sym, .op = what, .type = t, .sig = c->sig };
        *c->last = h;
        c->last = &h->next;
    }
    uint32_t before = c->temp;
    bool mixed = to.clear || from.clear;
    Loc real = to, source = from;
    if (mixed) {
        source = cleared(c, what == DO_DESTROY ? to : from, l->size);
        to = source;
        if (what != DO_DESTROY) {
            to = temporary(c, l->size);
            copy_bytes(c, to, source, l->size);
        }
    }
    address(c, 0, to);
    if (what != DO_DESTROY) address(c, 1, mixed ? source : from);
    call(c, sym);
    for (uint32_t i = 0; mixed && what != DO_DESTROY && i < l->size;) {     /* with the bits around it */
        uint32_t k = piece(l->size - i);
        uint64_t others = mask_at(real.clear, i, k);
        load(c, 8, at(to, i), k);
        if (others) {
            load(c, 9, raw(at(from, i)), k);
            number(c, 10, others);
            math(c, AND, 9, 9, 10);
            math(c, ORR, 8, 8, 9);
        }
        store(c, 8, at(real, i), k);
        i += k;
    }
    c->temp = before;
    return true;
}

static bool in_enum(Code *c, Do what, const RtType *t, const RtLayout *l, Loc to, Loc from, unsigned depth) {
    const RtDecl *d = t->decl;
    const RtEnumLayout *k = rt_enum_type_layout(c->e, t, c->sig);
    if (!k) return false;
    Loc v = what == DO_DESTROY ? to : from;
    int end = label(c);
    if (k->strategy == RT_ENUM_SINGLE_PAYLOAD) {
        Extra x;
        if (!payload_extra(c->e, d, t, k, c->sig, &x)) return false;
        if (k->extra_tag_bytes) {
            load(c, 8, at(v, k->payload_size), k->extra_tag_bytes);
            jump_not_zero(c, 8, end);
        }
        if (k->xi_used) {
            read_extra(c, &x, v);
            compare(c, 8, k->xi_used);
            jump_if(c, COND_LO, end);
        }
    } else if (!read_case(c, d, t, l, k, v)) {
        return false;
    }
    const uint8_t *clear = NULL;
    if (k->strategy == RT_ENUM_MULTI_PAYLOAD && k->tag_mask) {
        uint8_t *both = ARENA_ALLOC_N(c->e->arena, uint8_t, k->payload_size + 1u);
        for (uint32_t i = 0; i < k->payload_size; i++) both[i] = (uint8_t)(k->common_spare[i] | (v.clear ? v.clear[i] : 0u));
        clear = both;
    } else {
        clear = v.clear;
    }
    to.clear = from.clear = clear;
    for (size_t i = 0; i < d->ncases; i++) {
        if (k->order[i] >= k->npayload) continue;
        const RtType *p = d->cases[i].indirect ? NULL : member(c, t, d->cases[i].payload);
        const RtLayout *in = p ? rt_layout(c->e, p, c->sig) : NULL;
        if (!d->cases[i].indirect && !in) return false;
        if (in && (in->pod || (what == DO_TAKE && in->bitwise_takable))) continue;
        if (!in && what == DO_TAKE) continue;
        int next = label(c);
        if (k->npayload > 1) {
            compare(c, 0, k->order[i]);
            jump_if(c, COND_NE, next);
        }
        if (!in) one_reference(c, what, &kNative, to, from);
        else if (!perform(c, what, p, to, from, depth + 1u)) return false;
        if (k->npayload > 1) jump(c, end);
        place(c, next);
    }
    place(c, end);
    return true;
}

/* Fields or elements. Bytes that need nothing but a copy are copied together. */
static bool in_parts(Code *c, Do what, const RtType *t, const RtLayout *l, Loc to, Loc from, unsigned depth) {
    const RtDecl *d = t->kind == RT_TY_NOMINAL ? t->decl : NULL;
    size_t n = d ? d->nfields : t->nelems;
    uint32_t start = 0, end = 0;
    for (size_t i = 0; i <= n; i++) {
        const RtType *p = i == n ? NULL : d ? member(c, t, d->fields[i].type) : t->elems[i].type;
        const RtLayout *in = NULL;
        if (i < n) {
            if (!p) return false;
            RtField f = d ? d->fields[i] : (RtField){ .name = "" };
            f.type = p;
            RtDecl alone = { .name = d ? d->name : "", .fields = &f, .nfields = 1 };
            if (c->sig) alone.sig = *c->sig;
            in = f.ref == RT_REF_STRONG ? rt_layout(c->e, p, c->sig) : rt_field_layout(c->e, &alone, 0);
            if (!in) return false;
            if (in->pod) {
                if (in->size) {
                    if (end == start) start = l->offsets[i];
                    end = l->offsets[i] + in->size;
                }
                continue;
            }
        }
        if (assigns(what) && end > start) copy_bytes(c, at(to, start), at(from, start), end - start);
        start = end = 0;
        if (i == n) break;
        Loc a = at(to, l->offsets[i]), b = at(from, l->offsets[i]);
        const RtField plain = { .name = "" };
        if (!field(c, what, d ? &d->fields[i] : &plain, p, in, a, b, depth + 1u)) return false;
    }
    return true;
}

/* `any P` that may hold its value inside. The witness functions of the value know whether it does. */
static void in_buffer(Code *c, Do what, Loc to, Loc from) {
    if (what == DO_COPY) {
        load(c, 2, at(from, 24), 8);
        address(c, 0, to);
        address(c, 1, from);
        access(c, true, 9, 2, 0, 8);
        op(c, 0xF8400000u | (uint32_t)(-8 & 0x1FF) << 12 | 2u << 5 | 9u);      /* ldur x9, [x2, #-8] */
        access(c, true, 8, 9, 0, 8);
        call_reg(c, 8);
        return;
    }
    if (what != DO_DESTROY) return;
    int box = label(c), end = label(c);
    load(c, 1, at(to, 24), 8);
    op(c, 0xF8400000u | (uint32_t)(-8 & 0x1FF) << 12 | 1u << 5 | 9u);          /* ldur x9, [x1, #-8] */
    access(c, true, 8, 9, 0x50, 4);
    bits_of(c, 8, 8, 17, 1);        /* not stored inside */
    jump_not_zero(c, 8, box);
    address(c, 0, to);
    access(c, true, 8, 9, 8, 8);
    call_reg(c, 8);
    jump(c, end);
    place(c, box);
    load(c, 0, to, 8);
    call(c, "_swift_release");
    place(c, end);
}

static bool perform(Code *c, Do what, const RtType *t, Loc to, Loc from, unsigned depth) {
    if (depth > MOST_DEPTH) return rt_refuse(c->e, "%s: values nested too deeply", c->self);
    if (c->e->error) return false;
    const Counted *r = counted(c, t, 0);
    if (r) {
        one_reference(c, what, r, to, from);
        return true;
    }
    const RtLayout *l = rt_layout(c->e, t, c->sig);
    if (!l) return false;
    if (!l->fixed) return rt_refuse(c->e, "%s: a value whose size only the runtime knows", c->self);
    if (l->pod) {
        if (assigns(what)) copy_bytes(c, to, from, l->size);
        return true;
    }
    if (what == DO_TAKE && l->bitwise_takable) return true;
    switch (t->kind) {
    case RT_TY_FUNC:                        /* code and context */
        if (assigns(what)) copy_bytes(c, to, from, 8);
        one_reference(c, what, &kNative, at(to, 8), at(from, 8));
        return true;
    case RT_TY_EXISTENTIAL:
        if (l->has_buffer) {
            if (assigns(what)) return replace(c, what, t, l, to, from, depth);
            in_buffer(c, what, to, from);
            return true;
        }
        one_reference(c, what, t->superclass && rt_counted_by_swift(t->superclass->decl) ? &kNative : &kUnknown, to, from);
        if (assigns(what)) copy_bytes(c, at(to, 8), at(from, 8), l->size - 8u);
        return true;
    case RT_TY_TUPLE: return in_parts(c, what, t, l, to, from, depth);
    case RT_TY_NOMINAL: break;
    case RT_TY_PARAM:
    case RT_TY_ASSOC: {
        const RtType *same = rt_sig_reduced(c->sig, t);
        if (same != t) return perform(c, what, same, to, from, depth + 1u);
        break;
    }
    default: break;
    }
    if (t->kind != RT_TY_NOMINAL) return rt_refuse(c->e, "%s: copying this kind of value", c->self);
    const RtDecl *d = t->decl;
    if (d->layout.known && !d->layout.c_record) return rt_refuse(c->e, "what '%s' stores is not known", d->name);
    if (!copyable(c, t, 0) && (depth || !d->maybe_copyable || d->has_deinit))
        return rt_refuse(c->e, "values of '%s', which is not known to be copyable", d->name);
    if (depth && weight(c, t, MOST_INLINE + 1u, depth) > MOST_INLINE) return by_helper(c, what, t, l, to, from);
    if (d->kind == RT_DECL_STRUCT) return in_parts(c, what, t, l, to, from, depth);
    if (assigns(what)) return replace(c, what, t, l, to, from, depth);
    return in_enum(c, what, t, l, to, from, depth);
}

/* ---- Functions of the table ---- */

static bool defined(const RtEmit *e, const char *sym) {
    int i = me_find_sym(&e->mod->me, sym);
    return i >= 0 && e->mod->me.syms[i].sec_idx >= 0;
}

/* The function is written, but for its jumps. */
static void finish(Code *c) {
    for (size_t i = 0; i < c->nfixes; i++) me_patch_cb(c->me, c->sec, c->fixes[i].at, c->labels[c->fixes[i].label]);
    c->nfixes = c->nlabels = 0;
    rt_wrote(c->e, c->name, c->start);
}

static void begin(Code *c, const char *sym) {
    me_align(c->me, c->sec, 2);
    c->name = sym;
    c->start = c->me->secs[c->sec].len;
    me_def_here(c->me, sym, c->sec, c->shared || c->in_module, c->shared, c->shared || c->in_module);
}

static bool destroy_fields(Code *c, Loc object) {
    const RtDecl *d = c->object;
    for (size_t i = 0; i < d->nfields; i++) {
        const RtLayout *l = rt_field_layout(c->e, d, i);
        const Loc in = at(object, c->places[i]);
        if (!l || (!l->pod && !field(c, DO_DESTROY, &d->fields[i], d->fields[i].type, l, in, in, 1))) return false;
    }
    return true;
}

/* (to, from) or (value) with calls inside; returns `to`. Without `t`: (object), in the register of `self`. */
static bool calling(Code *c, const char *sym, Do what, const RtType *t, bool nested) {
    const RtLayout *l = t ? rt_layout(c->e, t, c->sig) : NULL;
    if (!sym || (t && !l)) return false;
    begin(c, sym);
    size_t start = here(c), relocs = c->me->secs[c->sec].nrels;
    const char *self = c->self;
    if (nested) c->self = sym;
    for (uint32_t room = 0;; room = c->most) {
        c->temp = c->most = 0;
        op(c, 0xA9BD7BFDu);                     /* stp x29, x30, [sp, #-48]! */
        op(c, 0xA90153F3u);                     /* stp x19, x20, [sp, #16] */
        op(c, 0xF90013F5u);                     /* str x21, [sp, #32] */
        op(c, 0x910003FDu);                     /* mov x29, sp */
        if (room >> 12) op(c, 0xD1400000u | (room >> 12) << 10 | 31u << 5 | 31u);
        if (room & 4095u) op(c, 0xD1000000u | (room & 4095u) << 10 | 31u << 5 | 31u);
        move(c, 19, t ? 0 : 20);
        if (what != DO_DESTROY) move(c, 20, 1);
        Loc to = { 19, 0, NULL }, from = { what == DO_DESTROY ? 19 : 20, 0, NULL };
        if (!nested && (what == DO_COPY || what == DO_TAKE)) copy_bytes(c, to, from, l->size);
        /* a helper begins with the type itself, which must not call the helper again */
        if (!(t ? perform(c, what, t, to, from, 0) : destroy_fields(c, to)) || !me_ok(c->me)) break;
        if (what != DO_DESTROY) move(c, 0, 19);
        if (room) op(c, 0x910003BFu);           /* mov sp, x29 */
        op(c, 0xF94013F5u);
        op(c, 0xA94153F3u);
        op(c, 0xA8C37BFDu);                     /* ldp x29, x30, [sp], #48 */
        ret(c);
        if (c->most == room) break;
        c->nfixes = c->nlabels = 0;             /* once more, with the room it needs */
        c->me->secs[c->sec].len = start;
        c->me->secs[c->sec].nrels = relocs;
    }
    c->self = self;
    finish(c);
    return !c->e->error;
}

/* helpers may ask for more helpers, each once */
static bool all_helpers(Code *c) {
    for (Helper *h = c->helpers; h; h = h->next) {
        c->sig = h->sig;
        if (!defined(c->e, h->sym) && !calling(c, h->sym, (Do)h->op, h->type, true)) return false;
    }
    return true;
}

/* How many bytes follow a value of the type for those numbers of w2 or w1 that it has no extra value for, and access to
 * them. w10: the number of different tags, if the size of the value does not settle it. */
static void tag_after(Code *c, bool is_load, int reg, uint32_t size) {
    if (size >= 4) { access(c, is_load, reg, 0, size, 1); return; }
    int two = label(c), four = label(c), end = label(c);
    compare(c, 10, 256);
    jump_if(c, COND_HS, two);
    access(c, is_load, reg, 0, size, 1);
    jump(c, end);
    place(c, two);
    bits_of(c, 11, 10, 16, 32);
    jump_not_zero(c, 11, four);
    access(c, is_load, reg, 0, size, 2);
    jump(c, end);
    place(c, four);
    access(c, is_load, reg, 0, size, 4);
    place(c, end);
}
static void count_tags(Code *c, int cases, const RtLayout *l) {
    if (l->size >= 4) return;
    subtract(c, 10, cases, l->xi);
    add_number(c, 10, 10, (1u << (l->size * 8u)) - 1u);
    bits_of(c, 10, 10, l->size * 8u, 32);
    add_number(c, 10, 10, 1);
}

/* (value, how many cases without payload) -> 0 or the number of the case, for an enum around the type */
static bool get_single(Code *c, const char *sym, const RtLayout *l, const Extra *x) {
    if (!sym) return false;
    begin(c, sym);
    Loc v = { 0, 0, NULL };
    int inside = label(c), none = label(c);
    op(c, 0x2A0103E0u | 1u);
    compare(c, 1, l->xi);
    jump_if(c, COND_LS, inside);
    count_tags(c, 1, l);
    tag_after(c, true, 8, l->size);
    jump_zero(c, 8, inside);
    if (l->size >= 4) {
        load(c, 8, v, 4);
    } else {
        subtract(c, 8, 8, 1);
        shift_left(c, 8, 8, l->size * 8u);
        if (l->size) {
            load(c, 9, v, l->size == 1 ? 1 : 2);
            or_shifted(c, 8, 8, 9, 0);
        }
        if (l->size == 3) {
            load(c, 9, at(v, 2), 1);
            or_shifted(c, 8, 8, 9, 16);
        }
    }
    add_number(c, 0, 8, (uint64_t)l->xi + 1u);
    ret(c);
    place(c, inside);
    if (l->xi) {
        jump_zero(c, 1, none);
        read_extra(c, x, v);
        compare(c, 8, l->xi);
        op(c, 0x1A800400u | 8u << 16 | COND_HS << 12 | ZR << 5);            /* csinc w0, wzr, w8, hs */
        ret(c);
    }
    place(c, none);
    number(c, 0, 0);
    ret(c);
    finish(c);
    return !c->e->error;
}

/* (value, case, how many cases without payload) */
static bool store_single(Code *c, const char *sym, const RtLayout *l, const Extra *x) {
    if (!sym) return false;
    begin(c, sym);
    Loc v = { 0, 0, NULL };
    int inside = label(c), behind = label(c), end = label(c);
    op(c, 0x2A0103E0u | 1u);
    op(c, 0x2A0203E0u | 2u);
    compare(c, 2, l->xi);
    jump_if(c, COND_LS, inside);
    count_tags(c, 2, l);
    compare(c, 1, l->xi);
    jump_if(c, COND_HI, behind);
    tag_after(c, false, ZR, l->size);
    place(c, inside);
    if (l->xi) {
        jump_zero(c, 1, end);
        subtract(c, 8, 1, 1);
        write_extra(c, x, v);
    }
    place(c, end);
    ret(c);
    place(c, behind);
    subtract(c, 8, 1, (uint64_t)l->xi + 1u);
    for (uint32_t i = 0; i < l->size;) {
        uint32_t n = piece(l->size - i);
        if (i >= 4) {
            store(c, ZR, at(v, i), n);
        } else {
            if (i) bits_of(c, 9, 8, i * 8u, 32u - i * 8u);
            store(c, i ? 9 : 8, at(v, i), n);
        }
        i += n;
    }
    if (l->size >= 4) {
        number(c, 9, 1);
    } else {
        if (l->size) bits_of(c, 9, 8, l->size * 8u, 32u - l->size * 8u);
        else move(c, 9, 8);
        add_number(c, 9, 9, 1);
    }
    tag_after(c, false, 9, l->size);
    ret(c);
    finish(c);
    return !c->e->error;
}

/* The value is stored in the three words of an `any P` itself. */
static bool fits_buffer(const RtLayout *l) { return l->size <= 24 && l->align <= 8 && l->bitwise_takable; }

/* (buffer, buffer to copy) -> address of the value */
static bool copy_buffer(Code *c, const char *sym, const char *copy, const RtLayout *l) {
    if (!sym) return false;
    begin(c, sym);
    if (fits_buffer(l)) {
        me_emit_b(c->me, c->sec, copy);
        finish(c);
        return true;
    }
    op(c, 0xA9BF7BFDu);                 /* stp x29, x30, [sp, #-16]! */
    op(c, 0x910003FDu);
    access(c, true, 8, 1, 0, 8);        /* values that do not fit share their box */
    access(c, false, 8, 0, 0, 8);
    move(c, 0, 8);
    call(c, "_swift_retain");
    add_number(c, 0, 0, (16u + l->align - 1u) & ~(l->align - 1u));
    op(c, 0xA8C17BFDu);
    ret(c);
    finish(c);
    return !c->e->error;
}

static const char *plain_copy(RtEmit *e, const RtLayout *l) {
    char name[64];
    const size_t start = rt_code_size(e);
    snprintf(name, sizeof(name), "___swift_memcpy%u_%u", l->size, l->align);
    if (l->size > 512 && !defined(e, name)) {
        MeBuilder *me = &e->mod->me;
        const int text = e->mod->secs.text;
        me_def_here(me, name, text, true, true, true);
        me_emit_u32(me, text, 0xD2800002u | (l->size & 0xFFFFu) << 5);                      /* movz x2, #size */
        if (l->size >> 16) me_emit_u32(me, text, 0xF2A00002u | (l->size >> 16) << 5);       /* movk x2, #size, lsl #16 */
        me_emit_b(me, text, "_memcpy");
    } else {
        cg_emit_memcpy_helper(e->mod, l->size, l->align, name, sizeof(name));
    }
    rt_wrote(e, name, start);
    return arena_copy_cstr(e->arena, name);
}

/* Stands where a table has the functions that copy, if a value cannot be copied: it stops the program. All files share it. */
const char *rt_no_copy(RtEmit *e) {
    static const char name[] = "___swift_cannot_copy_noncopyable_type";
    if (defined(e, name)) return name;
    MeBuilder *me = &e->mod->me;
    const int text = e->mod->secs.text;
    me_align(me, text, 2);
    const size_t start = rt_code_size(e);
    me_def_here(me, name, text, true, true, true);
    me_emit_u32(me, text, 0xD4200020u);         /* brk #1 */
    rt_wrote(e, name, start);
    return name;
}

bool rt_emit_value_witnesses(RtEmit *e, const RtDecl *d) {
    const char *table = rt_value_witness_symbol(e, d), *own = rt_symbol(e, d, RT_SYM_VALUE_WITNESSES);
    if (!table || !own) return false;
    if (strcmp(table, own) != 0 || defined(e, own)) return true;        /* the runtime has it */
    const RtLayout *l = rt_decl_layout(e, d);
    const RtEnumLayout *k = d->kind == RT_DECL_ENUM ? rt_enum_layout(e, d) : NULL;
    if (!l || (d->kind == RT_DECL_ENUM && !k)) return false;
    if (!l->fixed) return rt_refuse(e, "value functions of '%s', whose size only the runtime knows", d->name);
    const bool noncopy = d->not_copyable && !d->maybe_copyable;
    if (d->maybe_copyable && d->has_deinit) return rt_refuse(e, "value functions of '%s', which can be copied for some arguments and has a deinit", d->name);
    const RtType *t = rt_type_of_decl(e, d);
    Code c = { .e = e, .me = &e->mod->me, .sec = e->mod->secs.text, .self = own, .sig = &d->sig,
               .shared = d->origin == RT_ORIGIN_C };
    c.last = &c.helpers;
    Extra x;
    if (!t || !find_extra(e, l, &d->sig, &x)) return false;
    const char *f[11] = { NULL };
    enum { BUFFER = 0, DESTROY, COPY, ASSIGN_COPY, TAKE, ASSIGN_TAKE, GET_SINGLE, STORE_SINGLE, GET_CASE, PROJECT, INJECT };
    #define NAME(i) (f[i] = rt_symbol(e, d, (RtSymKind)(RT_SYM_WITNESS_COPY_BUFFER + (i))))
    if (noncopy) {                      /* what is NAME here is in the module already, see rt_type.h */
        f[BUFFER] = f[COPY] = f[ASSIGN_COPY] = rt_no_copy(e);
        if (l->pod) {
            const size_t start = rt_code_size(e);
            cg_emit_noop_void(e->mod);
            rt_wrote(e, "___swift_noop_void_return", start);
            f[DESTROY] = "___swift_noop_void_return";
            f[TAKE] = f[ASSIGN_TAKE] = plain_copy(e, l);
        } else {
            if (!NAME(DESTROY) || !NAME(ASSIGN_TAKE)) return false;
            if (l->bitwise_takable) f[TAKE] = plain_copy(e, l);
            else if (!NAME(TAKE)) return false;
        }
    } else if (l->pod) {
        const size_t start = rt_code_size(e);
        cg_emit_noop_void(e->mod);
        rt_wrote(e, "___swift_noop_void_return", start);
        f[DESTROY] = "___swift_noop_void_return";
        f[COPY] = f[ASSIGN_COPY] = f[TAKE] = f[ASSIGN_TAKE] = plain_copy(e, l);
        if (fits_buffer(l)) f[BUFFER] = f[COPY];
        else if (!copy_buffer(&c, NAME(BUFFER), f[COPY], l)) return false;
    } else {
        if (!NAME(COPY) || !copy_buffer(&c, NAME(BUFFER), f[COPY], l) || !calling(&c, NAME(DESTROY), DO_DESTROY, t, false) ||
            !calling(&c, f[COPY], DO_COPY, t, false) || !calling(&c, NAME(ASSIGN_COPY), DO_ASSIGN_COPY, t, false)) return false;
        if (l->bitwise_takable) f[TAKE] = plain_copy(e, l);
        else if (!calling(&c, NAME(TAKE), DO_TAKE, t, false)) return false;
        if (!calling(&c, NAME(ASSIGN_TAKE), DO_ASSIGN_TAKE, t, false)) return false;
    }
    if (!get_single(&c, NAME(GET_SINGLE), l, &x) || !store_single(&c, NAME(STORE_SINGLE), l, &x)) return false;
    if (k) {
        Loc v = { 0, 0, NULL };
        if (!NAME(GET_CASE) || !NAME(PROJECT) || !NAME(INJECT)) return false;
        begin(&c, f[GET_CASE]);
        if (!read_case(&c, d, t, l, k, v)) return false;
        ret(&c);
        finish(&c);
        begin(&c, f[PROJECT]);
        for (uint32_t i = 0; k->tag_mask && i < k->payload_size;) {
            uint32_t n = piece(k->payload_size - i);
            if (mask_at(k->common_spare, i, n)) {
                load(&c, 8, (Loc){ 0, i, k->common_spare + i }, n);
                store(&c, 8, at(v, i), n);
            }
            i += n;
        }
        ret(&c);
        finish(&c);
        begin(&c, f[INJECT]);
        if (!write_case(&c, d, t, l, k, v)) return false;
        ret(&c);
        finish(&c);
    }
    #undef NAME
    const bool shared = c.shared;
    c.shared = false;
    if (!all_helpers(&c)) return false;
    int sec = e->mod->secs.data_const;
    me_align(c.me, sec, 3);
    me_def_here(c.me, own, sec, shared, shared, shared);
    for (int i = 0; i < 8; i++) me_emit_ptr(c.me, sec, f[i]);
    me_emit_u64(c.me, sec, l->size);
    me_emit_u64(c.me, sec, l->stride);
    me_emit_u32(c.me, sec, (l->align - 1u) | (l->pod ? 0u : 0x10000u) | (fits_buffer(l) ? 0u : 0x20000u) |
                               (l->bitwise_takable ? 0u : 0x100000u) | (k ? 0x200000u : 0u) |
                               (noncopy ? 0x800000u : 0u) | (l->addressable ? 0x2000000u : 0u));
    me_emit_u32(c.me, sec, l->xi);
    for (int i = GET_CASE; k && i <= INJECT; i++) me_emit_ptr(c.me, sec, f[i]);
    const char *error = me_error(c.me);
    return e->error ? false : error ? rt_refuse(e, "%s: %s", own, error) : true;
}

/* The runtime calls it for an object whose init gave up in a superclass: the fields of the class itself go, no others. */
bool rt_emit_field_destroyer(RtEmit *e, const RtDecl *d, const uint32_t *places, const char *sym, bool in_module) {
    Code c = { .e = e, .me = &e->mod->me, .sec = e->mod->secs.text, .self = sym, .sig = &d->sig, .object = d, .places = places,
               .in_module = in_module };
    c.last = &c.helpers;
    if (!calling(&c, sym, DO_DESTROY, NULL, false)) return false;
    c.in_module = false;
    return all_helpers(&c);
}
