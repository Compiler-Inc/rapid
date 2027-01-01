/*
 * em_unwind.c: how the frame of every function is left when an exception passes it or somebody walks up the stack.
 *
 * What the tables say is read from the instructions that open the frame, so it cannot differ from what they do. The short
 * form fits a frame whose saved registers lie in pairs right below x29. Any other gets the long form of __eh_frame, as in
 * the stock compiler. Code whose frame is not understood is a bug here, never an entry that says "nothing to do".
 */
#include "em_internal.h"

#include <mach-o/arm64/reloc.h>
#include <string.h>

enum {
    FP = 29, LR = 30, SP = 31, FIRST_FLOAT = 32, REGISTERS = 64,
    FORM_FRAMELESS = 0x02000000, FORM_LONG = 0x03000000, FORM_FRAME = 0x04000000,
    MOST_FRAMELESS = 4095 * 16,
};

typedef struct Frame {
    bool open;                       /* x29 has its address, and has had it since `ready` */
    uint32_t ready;
    int64_t depth;                   /* of sp below where it was at the entry; -1: known only while the program runs */
    int64_t entry;                   /* from x29 up to where sp was at the entry */
    uint64_t saved;                  /* a bit for each register; those of d0.. begin at FIRST_FLOAT */
    int64_t at[REGISTERS];           /* how far below sp at the entry */
} Frame;

static bool bit(uint64_t set, uint32_t r) { return set >> r & 1u; }

/* The registers that a function gives back as they were. */
static bool is_kept(uint32_t r) { return (r >= 19 && r <= LR) || (r >= FIRST_FLOAT + 8 && r < FIRST_FLOAT + 16); }

static int64_t extended(uint32_t value, uint32_t bits) {
    return (int64_t)value - (value >> (bits - 1u) ? INT64_C(1) << bits : 0);
}

typedef struct Store { uint32_t first, second, base; int64_t offset; bool pair, moves; } Store;

/* A store of whole registers that may move its base before it writes. */
static bool store_of(uint32_t w, Store *s) {
    *s = (Store){.first = w & 31u, .base = w >> 5 & 31u};
    const uint32_t kind = w & 0xFFC00000u, mode = w >> 10 & 3u;
    const bool is_float = w >> 26 & 1u;
    if (kind == 0xA9000000u || kind == 0xA9800000u || kind == 0x6D000000u || kind == 0x6D800000u) {
        s->pair = true;
        s->second = w >> 10 & 31u;
        s->offset = extended(w >> 15 & 127u, 7) * 8;
        s->moves = w >> 23 & 1u;
    } else if (kind == 0xF9000000u || kind == 0xFD000000u) {
        s->offset = (int64_t)(w >> 10 & 4095u) * 8;
    } else if ((w & 0xFBE00000u) == 0xF8000000u && (mode == 0 || mode == 3)) {
        s->offset = extended(w >> 12 & 511u, 9);
        s->moves = mode == 3;
    } else return false;
    if (is_float) s->first += FIRST_FLOAT, s->second += FIRST_FLOAT;
    return true;
}

/* The value at the entry is what the first store writes: nobody changes such a register before he has saved it. */
static void keep(Frame *f, uint32_t r, int64_t at, uint64_t wanted) {
    if (!is_kept(r) || !bit(wanted, r) || bit(f->saved, r)) return;
    f->saved |= UINT64_C(1) << r;
    f->at[r] = at;
}

/* Whether the instruction belongs to those that open a frame, and what it does to it. */
static bool opens(Frame *f, uint32_t w, uint32_t behind, uint64_t wanted) {
    Store s;
    const uint32_t number = (w >> 10 & 4095u) << (w >> 22 & 1u ? 12 : 0);
    if ((w & 0xFF8003FFu) == 0xD10003FFu) {                         /* sub sp, sp, #n */
        if (f->depth >= 0) f->depth += number;
        return true;
    }
    if ((w & 0xFFE003FFu) == 0xCB2003FFu) {                         /* sub sp, sp, xn */
        f->depth = -1;
        return true;
    }
    if ((w & 0xFF8003FFu) == 0x910003FDu && !f->open) {             /* add x29, sp, #n */
        if (f->depth < 0 || !bit(f->saved, FP) || !bit(f->saved, LR)) return false;
        f->open = true;
        f->ready = behind;
        f->entry = f->depth - number;
        return true;
    }
    if (!store_of(w, &s) || (s.base != SP && (s.base != FP || !f->open)) || (s.base == SP && f->depth < 0)) return false;
    if (s.moves) {
        if (s.base != SP) return false;
        f->depth -= s.offset;
        s.offset = 0;
    }
    if (!is_kept(s.first) || (s.pair && !is_kept(s.second))) return false;
    const int64_t at = (s.base == SP ? f->depth : f->entry) - s.offset;
    keep(f, s.first, at, wanted);
    if (s.pair) keep(f, s.second, at - 8, wanted);
    return true;
}

static bool is_call(uint32_t w) { return w >> 26 == 0x25u || (w & 0xFFFFFC1Fu) == 0xD63F0000u; }

static bool not_understood(EmModule *em, const EmRange *r, const char *what) {
    return one_refuse(em->cx, ONE_EMIT, ONE_WHY_BUG, ONE_CAP_BASE, one_no_loc(), "%s: %s", r->symbol, what);
}

/* Code may look something up before it opens its frame, but calls nobody until then. A range that does not say which
 * registers it saves has the stores right behind each other. */
static bool read_frame(EmModule *em, const EmRange *r, Frame *f) {
    const uint8_t *code = em->me->secs[r->section].data;
    const uint64_t links = UINT64_C(1) << FP | UINT64_C(1) << LR;
    const uint64_t wanted = r->says_saves ? r->saves | links : ~UINT64_C(0);
    *f = (Frame){0};
    for (uint32_t pc = r->start; pc < r->end; pc += 4) {
        if (f->open && r->says_saves && f->saved == wanted) return true;
        uint32_t w;
        memcpy(&w, code + pc, 4);
        if (opens(f, w, pc + 4, wanted)) continue;
        if (f->open && !r->says_saves) return true;
        if (is_call(w)) return not_understood(em, r, f->open ? "a register is saved too late" : "a call without a frame");
    }
    if (f->open) return !r->says_saves || f->saved == wanted || not_understood(em, r, "a register is not saved");
    if (f->saved || f->depth < 0 || f->depth % 16) return not_understood(em, r, "a frame that nobody can leave");
    return true;
}

/* 0: the long form is needed. */
static uint32_t short_form(const Frame *f) {
    static const struct { uint8_t first; uint16_t form; } pairs[] = {
        {19, 0x001}, {21, 0x002}, {23, 0x004}, {25, 0x008}, {27, 0x010},
        {FIRST_FLOAT + 8, 0x100}, {FIRST_FLOAT + 10, 0x200}, {FIRST_FLOAT + 12, 0x400}, {FIRST_FLOAT + 14, 0x800},
    };
    if (!f->open) return f->depth <= MOST_FRAMELESS ? FORM_FRAMELESS | (uint32_t)(f->depth / 16) << 12 : 0;
    if (f->entry != 16 || f->at[LR] != 8 || f->at[FP] != 16) return 0;
    uint32_t form = FORM_FRAME;
    int64_t next = 24;
    for (uint32_t i = 0; i < sizeof(pairs) / sizeof(pairs[0]); i++) {
        const uint32_t r = pairs[i].first;
        if (!bit(f->saved, r) && !bit(f->saved, r + 1)) continue;
        if (!bit(f->saved, r) || !bit(f->saved, r + 1) || f->at[r] != next || f->at[r + 1] != next + 8) return 0;
        form |= pairs[i].form;
        next += 16;
    }
    return form;
}

/* ---- The long form ---- */

static void leb(MeBuilder *me, int section, uint64_t value) {
    do {
        const uint8_t low = value & 127u;
        value >>= 7;
        me_emit_u8(me, section, low | (value ? 128u : 0));
    } while (value);
}

/* An entry starts with its length and is filled up to eight bytes with instructions that do nothing. */
static void close_entry(MeBuilder *me, int section, uint32_t start) {
    MeSec *s = me_section(me, section);
    if (!s) return;
    while (s->len % 8 && me_ok(me)) me_emit_u8(me, section, 0);
    const uint32_t length = (uint32_t)s->len - start - 4;
    if (me_ok(me)) memcpy(s->data + start, &length, 4);
}

static int long_section(MeBuilder *me, const char *base) {
    const int section = me_sec(me, "__TEXT", "__eh_frame", 3,
                               S_COALESCED | S_ATTR_NO_TOC | S_ATTR_STRIP_STATIC_SYMS | S_ATTR_LIVE_SUPPORT);
    const MeSec *s = me_section(me, section);
    if (!s || s->len) return section;
    /* length, 0, version 1, "zR", steps of 1 and -8, the return address in x30, one byte: addresses count from their place;
     * at first the frame ends at sp */
    static const uint8_t common[] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 'z', 'R', 0, 1, 0x78, LR, 1, 0x10, 0x0c, SP, 0};
    me_def_here(me, base, section, false, false, false);
    me_emit(me, section, common, sizeof(common));
    close_entry(me, section, 0);
    return section;
}

static bool write_long(EmModule *em, const EmRange *r, const Frame *f) {
    enum { ADVANCE = 0x40, ADVANCE_4 = 0x04, OFFSET = 0x80, DEFINE_FRAME = 0x0c, FLOATS = 64 };
    static const char base[] = "ltmp_eh_frame";
    MeBuilder *me = em->me;
    const int section = long_section(me, base);
    const MeSec *s = me_section(me, section);
    if (!s) return false;
    const int of = me_find_sym(me, r->symbol);
    if (of < 0 || me->syms[of].sec_idx != r->section || me->syms[of].sec_off != r->start)
        return not_understood(em, r, "no symbol where its code starts");
    const uint32_t start = (uint32_t)s->len;
    me_emit_u32(me, section, 0);
    me_emit_u32(me, section, start + 4);                            /* back to the common part */
    const uint32_t place = (uint32_t)me_emit_u64(me, section, (uint64_t)0 - (start + 8u));
    me_add_reloc(me, section, place, me_sym(me, base), 0, 3, 1, ARM64_RELOC_SUBTRACTOR);
    me_add_reloc(me, section, place, of, 0, 3, 1, ARM64_RELOC_UNSIGNED);
    me_emit_u64(me, section, r->end - r->start);
    me_emit_u8(me, section, 0);
    if (f->open) {
        const uint32_t steps = f->ready - r->start;
        me_emit_u8(me, section, steps < 64 ? ADVANCE | steps : ADVANCE_4);
        if (steps >= 64) me_emit_u32(me, section, steps);
        me_emit_u8(me, section, DEFINE_FRAME);
        leb(me, section, FP);
        leb(me, section, (uint64_t)f->entry);
    } else {
        me_emit_u8(me, section, DEFINE_FRAME);
        leb(me, section, SP);
        leb(me, section, (uint64_t)f->depth);
    }
    for (uint32_t n = REGISTERS; n--;) {
        if (!bit(f->saved, n)) continue;
        const uint32_t name = n < FIRST_FLOAT ? n : n - FIRST_FLOAT + FLOATS;
        if (name < 64) me_emit_u8(me, section, (uint8_t)(OFFSET | name));
        else me_emit_u8(me, section, 0x05), leb(me, section, name);
        leb(me, section, (uint64_t)f->at[n] / 8);
    }
    close_entry(me, section, start);
    return me_ok(me);
}

/* ---- The table ---- */

/* Sections lie in the object as me_write_obj_plat puts them. */
static uint64_t address_of(const MeBuilder *me, int section) {
    uint64_t at = 0;
    for (int i = 0; i <= section; i++) {
        at = me_align_up(at, (size_t)1 << me->secs[i].align_p2);
        if (i < section) at += me->secs[i].len;
    }
    return at;
}

static bool name_section(EmModule *em, int section, const char *name) {
    const MeSec *s = section < 0 ? NULL : me_section(em->me, section);
    return !s || em_range(em, (EmRange){.kind = EM_RANGE_DATA, .section = section, .end = (uint32_t)s->len, .symbol = name});
}

/* Once, when all code is written: in the order of the code, one entry for each range of it. */
bool em_unwind(EmModule *em) {
    MeBuilder *me = em->me;
    const uint32_t mark = one_mark(em->cx);
    int table = -1, last = -1;
    bool has_long = false;
    uint64_t address = 0;
    const uint32_t count = em->ranges.count;
    for (uint32_t i = 0; i < count; i++) {
        const EmRange r = em->ranges.items[i];
        if (r.kind != EM_RANGE_CODE) continue;
        Frame f;
        if (!me_section(me, r.section)) break;
        if (!read_frame(em, &r, &f)) return false;
        uint32_t form = short_form(&f);
        if (!form) {
            if (!write_long(em, &r, &f)) break;
            has_long = true;
            form = FORM_LONG;
        }
        if (table < 0) table = me_sec(me, "__LD", "__compact_unwind", 3, S_ATTR_DEBUG);
        if (last != r.section) address = address_of(me, last = r.section);
        const uint32_t place = (uint32_t)me_emit_u64(me, table, address + r.start);
        me_add_reloc(me, table, place, last + 1, 0, 3, 0, ARM64_RELOC_UNSIGNED);
        me_emit_u32(me, table, r.end - r.start);
        me_emit_u32(me, table, form);
        me_emit_u64(me, table, 0);                                  /* no function decides who catches */
        me_emit_u64(me, table, 0);                                  /* and none is told what to do here */
    }
    if (!me_ok(me)) return em_object_error(em->cx, me, one_no_loc());
    if (!one_clean_since(em->cx, mark)) return false;
    return name_section(em, table, "__compact_unwind") &&
           (!has_long || name_section(em, me_sec(me, "__TEXT", "__eh_frame", 3, S_COALESCED), "__eh_frame"));
}
