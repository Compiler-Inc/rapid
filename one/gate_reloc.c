/*
 * gate_reloc.c: every relocation lies inside its section, at a place that can hold it, and leads somewhere possible.
 */
#include "gate_internal.h"

typedef struct Relocs {
    const GateObj *o;
    const GateSect *s;
    uint8_t *taken;                /* a bit for every byte of the section that a relocation fills */
    GateWhy *why;
} Relocs;

static const char *symbol_of(const GateObj *o, struct relocation_info r) {
    return r.r_extern && r.r_symbolnum < o->symbol_count ? o->symbols[r.r_symbolnum].name : NULL;
}

static bool good_form(struct relocation_info r) {
    switch (r.r_type) {
    case ARM64_RELOC_UNSIGNED:
    case ARM64_RELOC_SUBTRACTOR: return !r.r_pcrel && (r.r_length == 2 || r.r_length == 3);
    case ARM64_RELOC_BRANCH26:
    case ARM64_RELOC_PAGE21:
    case ARM64_RELOC_GOT_LOAD_PAGE21:
    case ARM64_RELOC_TLVP_LOAD_PAGE21: return r.r_pcrel && r.r_length == 2 && r.r_extern;
    case ARM64_RELOC_PAGEOFF12:
    case ARM64_RELOC_GOT_LOAD_PAGEOFF12:
    case ARM64_RELOC_TLVP_LOAD_PAGEOFF12: return !r.r_pcrel && r.r_length == 2 && r.r_extern;
    case ARM64_RELOC_POINTER_TO_GOT: return r.r_length == (r.r_pcrel ? 2u : 3u) && r.r_extern;
    case ARM64_RELOC_ADDEND: return !r.r_extern && !r.r_pcrel && r.r_length == 2;
    default: return false;         /* signed pointers belong to another architecture */
    }
}

static bool in_instruction(unsigned type) {
    switch (type) {
    case ARM64_RELOC_UNSIGNED:
    case ARM64_RELOC_SUBTRACTOR:
    case ARM64_RELOC_POINTER_TO_GOT: return false;
    default: return true;
    }
}

/* The instruction has the field that the linker will fill, and the field is still empty. */
static bool fits_instruction(unsigned type, uint32_t w) {
    bool load_store = (w & 0x3B000000u) == 0x39000000u;            /* unsigned offset */
    switch (type) {
    case ARM64_RELOC_BRANCH26: return (w & 0x7FFFFFFFu) == 0x14000000u;
    case ARM64_RELOC_PAGE21:
    case ARM64_RELOC_GOT_LOAD_PAGE21:
    case ARM64_RELOC_TLVP_LOAD_PAGE21: return (w & 0xFFFFFFE0u) == 0x90000000u;
    case ARM64_RELOC_PAGEOFF12: return (w & 0xFFFFFC00u) == 0x91000000u || (load_store && !(w & 0x003FFC00u));
    case ARM64_RELOC_GOT_LOAD_PAGEOFF12: return (w & 0xFFFFFC00u) == 0xF9400000u;
    case ARM64_RELOC_TLVP_LOAD_PAGEOFF12: return (w & 0xFFFFFC00u) == 0xF9400000u || (w & 0xFFFFFC00u) == 0x91000000u;
    default: return false;
    }
}

/* A load or store writes its offset in units of its size: the linker cannot fill in one that lies between two units. */
static bool lands_on_unit(Relocs *c, struct relocation_info r, int64_t add) {
    const GateSym *t = &c->o->symbols[r.r_symbolnum];
    uint32_t w = gate_u32(c->s, (uint32_t)r.r_address);
    if (r.r_type != ARM64_RELOC_PAGEOFF12 || t->section < 0 || (w & 0x3B000000u) != 0x39000000u) return true;
    uint32_t unit = w >> 30;
    if ((w & 0x04800000u) == 0x04800000u && !unit) unit = 4;         /* a whole vector register */
    uint64_t at = t->offset + (uint64_t)add;
    bool fits = c->o->sections[t->section].align >= unit && !(at & ((UINT64_C(1) << unit) - 1u));
    return fits || gate_fail(c->why, t->name, "a load or store of a place that is not aligned for it");
}

static bool take(Relocs *c, uint32_t at, uint32_t size, const char *symbol) {
    for (uint32_t i = at; i < at + size; i++) {
        if (c->taken[i / 8u] & (1u << i % 8u)) return gate_fail(c->why, symbol, "two relocations fill the same bytes");
        c->taken[i / 8u] |= (uint8_t)(1u << i % 8u);
    }
    return true;
}

static bool check_place(Relocs *c, struct relocation_info r) {
    const GateSect *s = c->s;
    const char *symbol = symbol_of(c->o, r);
    uint32_t size = 1u << r.r_length;
    if (!good_form(r)) return gate_fail(c->why, symbol, "a relocation of kind %u has a form that does not exist", r.r_type);
    if (r.r_address < 0 || size > s->size || (uint64_t)r.r_address > s->size - size)
        return gate_fail(c->why, symbol, "a relocation lies outside its section");
    if (!in_instruction(r.r_type)) {
        if (s->code) return gate_fail(c->why, symbol, "a pointer relocation lies in code");
        if (!s->debug && size == 8 && (s->address + (uint32_t)r.r_address) % size)
            return gate_fail(c->why, symbol, "a pointer is not aligned");
        return true;
    }
    if (!s->code || r.r_address % 4) return gate_fail(c->why, symbol, "a relocation for an instruction lies outside code");
    if (r.r_type != ARM64_RELOC_ADDEND && !fits_instruction(r.r_type, gate_u32(s, (uint32_t)r.r_address)))
        return gate_fail(c->why, symbol, "a relocation of kind %u hits an instruction that cannot hold it", r.r_type);
    return true;
}

static bool check_target(Relocs *c, struct relocation_info r) {
    const GateObj *o = c->o;
    if (r.r_type == ARM64_RELOC_ADDEND) return true;
    if (!r.r_extern)
        return r.r_symbolnum && r.r_symbolnum <= o->section_count ? true
                                                                  : gate_fail(c->why, NULL, "a relocation names no section");
    if (r.r_symbolnum >= o->symbol_count) return gate_fail(c->why, NULL, "a relocation names no symbol");
    const GateSym *t = &o->symbols[r.r_symbolnum];
    if (r.r_type != ARM64_RELOC_BRANCH26 || t->section < 0) return true;
    return o->sections[t->section].code && t->offset % 4 == 0 ? true : gate_fail(c->why, t->name, "a call leads to data");
}

/* What the place already holds, as a signed number. */
static int64_t stored(const GateSect *s, struct relocation_info r) {
    uint64_t at = (uint32_t)r.r_address;
    return r.r_length == 3 ? (int64_t)gate_u64(s, at) : (int64_t)(int32_t)gate_u32(s, at);
}

/* Offsets into something that another object defines are not known; a few low bits serve as marks. */
enum { MARK_BITS = 8 };

static bool lands(Relocs *c, const GateSym *t, int64_t add, const char *what) {
    if (t->section < 0) return true;
    int64_t size = (int64_t)c->o->sections[t->section].size;
    return add >= -size && add <= size && (int64_t)t->offset + add >= 0 && (int64_t)t->offset + add <= size
               ? true : gate_fail(c->why, t->name, "%s leads outside the section of its target", what);
}

static bool check_pointer(Relocs *c, struct relocation_info r) {
    const GateSect *s = c->s;
    if (s->debug) return true;
    if (r.r_length != 3) return gate_fail(c->why, symbol_of(c->o, r), "an address is cut to four bytes");
    if (!strcmp(s->segment, "__TEXT")) return gate_fail(c->why, symbol_of(c->o, r), "a pointer lies in memory that cannot change");
    if (r.r_extern) {
        int64_t add = stored(s, r);
        return lands(c, &c->o->symbols[r.r_symbolnum], add == GATE_TEXT_OBJECT ? 0 : add, "a pointer");
    }
    if (c->o->built) return true;
    const GateSect *to = &c->o->sections[r.r_symbolnum - 1u];
    uint64_t v = (uint64_t)stored(s, r);
    return v >= to->address && v - to->address <= to->size ? true : gate_fail(c->why, NULL, "a pointer leads outside its section");
}

/* target - base: `base` first. With the base in this section the stored number is known up to the marks. */
static bool check_pair(Relocs *c, struct relocation_info base, struct relocation_info target) {
    const GateSect *s = c->s;
    const char *symbol = symbol_of(c->o, target);
    if (target.r_type != ARM64_RELOC_UNSIGNED || target.r_address != base.r_address || target.r_length != base.r_length)
        return gate_fail(c->why, symbol, "the second half of a relative pointer is missing");
    if (!check_place(c, target) || !check_target(c, target)) return false;
    if (s->debug || !base.r_extern) return true;
    const GateSym *b = &c->o->symbols[base.r_symbolnum];
    if (b->section < 0) return gate_fail(c->why, b->name, "a relative pointer starts from something that is not defined");
    if (&c->o->sections[b->section] != s) return true;             /* a difference between two other places */
    if (!target.r_extern) return true;
    const GateSym *t = &c->o->symbols[target.r_symbolnum];
    int64_t add = stored(s, target) - ((int64_t)b->offset - (int64_t)target.r_address);
    if (t->section < 0) {
        if (add < 0 || add >= MARK_BITS) return gate_fail(c->why, t->name, "a relative pointer does not start from its own place");
        return true;
    }
    return lands(c, t, add, "a relative pointer");
}

static bool takes_addend(unsigned type) {
    return type == ARM64_RELOC_PAGE21 || type == ARM64_RELOC_PAGEOFF12 || type == ARM64_RELOC_BRANCH26;
}

static bool check_section(Relocs *c) {
    const GateSect *s = c->s;
    if (s->reloc_count && !s->data) return gate_fail(c->why, NULL, "a section without contents has relocations");
    for (uint32_t i = 0; i < s->reloc_count; i++) {
        struct relocation_info r = gate_reloc(s, i), next = {0};
        const char *symbol = symbol_of(c->o, r);
        if (!check_place(c, r) || !check_target(c, r)) return false;
        if (!take(c, (uint32_t)r.r_address, 1u << r.r_length, symbol)) return false;
        bool pair = r.r_type == ARM64_RELOC_SUBTRACTOR || r.r_type == ARM64_RELOC_ADDEND;
        if (pair && ++i == s->reloc_count) return gate_fail(c->why, symbol, "a relocation lacks its second half");
        if (pair) next = gate_reloc(s, i);
        if (r.r_type == ARM64_RELOC_SUBTRACTOR) {
            if (!check_pair(c, r, next)) return false;
        } else if (r.r_type == ARM64_RELOC_ADDEND) {
            if (next.r_address != r.r_address || !takes_addend(next.r_type))
                return gate_fail(c->why, symbol_of(c->o, next), "an offset has no relocation to go with");
            if (!check_place(c, next) || !check_target(c, next)) return false;
            int64_t add = (int64_t)(r.r_symbolnum ^ 0x800000u) - 0x800000;        /* 24 bits with a sign */
            if (!lands_on_unit(c, next, add) || !lands(c, &c->o->symbols[next.r_symbolnum], add, "an address with an offset"))
                return false;
        } else if (r.r_type == ARM64_RELOC_UNSIGNED) {
            if (!check_pointer(c, r)) return false;
        } else if (r.r_extern && !lands_on_unit(c, r, 0)) {
            return false;
        }
    }
    return true;
}

bool gate_check_relocations(Arena *arena, const GateObj *o, GateWhy *why) {
    for (uint32_t i = 0; i < o->section_count; i++) {
        const GateSect *s = &o->sections[i];
        if (!s->reloc_count) continue;
        Relocs c = {.o = o, .s = s, .why = why};
        c.taken = arena_alloc_zero(arena, (size_t)s->size / 8u + 1u, 1);
        if (!c.taken) return gate_fail(why, NULL, "out of memory");
        if (!check_section(&c)) return false;
    }
    return true;
}
