/*
 * gate_read.c: a finished object as GateObj. Everything that is read has been checked against the size of the file, so a
 * damaged object gives a reason and never a crash.
 */
#include "gate_internal.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

/* ---- Reasons ---- */

bool gate_fail(GateWhy *why, const char *symbol, const char *fmt, ...) {
    if (why->text) return false;
    char text[256];
    va_list args;
    va_start(args, fmt);
    vsnprintf(text, sizeof(text), fmt, args);
    va_end(args);
    const char *copy = arena_copy_cstr(why->arena, text);
    why->text = copy ? copy : "out of memory";
    why->symbol = symbol;
    return false;
}

/* ---- Small reads ---- */

struct relocation_info gate_reloc(const GateSect *s, uint32_t i) {
    struct relocation_info r;
    memcpy(&r, s->relocs + (size_t)i * sizeof(r), sizeof(r));
    return r;
}
uint32_t gate_u32(const GateSect *s, uint64_t at) {
    uint32_t v;
    memcpy(&v, s->data + at, sizeof(v));
    return v;
}
uint64_t gate_u64(const GateSect *s, uint64_t at) {
    uint64_t v;
    memcpy(&v, s->data + at, sizeof(v));
    return v;
}

/* ---- Symbols by name ---- */

static uint32_t hash_name(const char *s) {
    uint64_t h = 14695981039346656037ull;
    while (*s) h = (h ^ (uint8_t)*s++) * 1099511628211ull;
    return (uint32_t)(h ^ h >> 32);
}

/* The first one wins if a name comes twice: local symbols may repeat. An external one replaces a local one; two of them
 * are a mistake that is noted in o->twice. */
bool gate_index_symbols(Arena *arena, GateObj *o) {
    uint32_t cap = 16;
    while (cap / 2u < o->symbol_count) cap *= 2u;
    o->slots = arena_alloc_zero(arena, cap * sizeof(uint32_t), _Alignof(uint32_t));
    if (!o->slots) return false;
    o->slot_mask = cap - 1u;
    for (uint32_t i = 0; i < o->symbol_count; i++) {
        uint32_t at = hash_name(o->symbols[i].name) & o->slot_mask;
        while (o->slots[at] && strcmp(o->symbols[o->slots[at] - 1u].name, o->symbols[i].name)) at = (at + 1u) & o->slot_mask;
        const GateSym *before = o->slots[at] ? &o->symbols[o->slots[at] - 1u] : NULL;
        if (before && before->external && o->symbols[i].external) o->twice = before->name;
        if (!before || (!before->external && o->symbols[i].external)) o->slots[at] = i + 1u;
    }
    return true;
}

const GateSym *gate_symbol(const GateObj *o, const char *name) {
    uint32_t at = hash_name(name) & o->slot_mask;
    for (; o->slots[at]; at = (at + 1u) & o->slot_mask) {
        const GateSym *s = &o->symbols[o->slots[at] - 1u];
        if (!strcmp(s->name, name)) return s;
    }
    return NULL;
}

/* ---- The file ---- */

typedef struct Reader {
    Arena *arena;
    const uint8_t *bytes;
    size_t size;
    GateObj *o;
    GateWhy *why;
    bool has_segment, has_symtab;
    struct symtab_command symtab;
} Reader;

static bool inside(const Reader *r, uint64_t offset, uint64_t size) { return offset <= r->size && size <= r->size - offset; }

static bool is_zero_filled(uint32_t flags) {
    uint32_t type = flags & SECTION_TYPE;
    return type == S_ZEROFILL || type == S_GB_ZEROFILL || type == S_THREAD_LOCAL_ZEROFILL;
}

static bool read_section(Reader *r, const struct section_64 *in, GateSect *s) {
    memcpy(s->segment, in->segname, 16);
    memcpy(s->name, in->sectname, 16);
    s->address = in->addr;
    s->size = in->size;
    s->flags = in->flags;
    s->align = in->align;
    s->code = (in->flags & (S_ATTR_PURE_INSTRUCTIONS | S_ATTR_SOME_INSTRUCTIONS)) != 0;
    s->debug = (in->flags & S_ATTR_DEBUG) != 0 || !strcmp(s->segment, "__LD") || !strcmp(s->name, "__eh_frame");
    s->reloc_count = in->nreloc;
    if (in->align > 31 || in->size > UINT32_MAX || in->addr > UINT32_MAX)
        return gate_fail(r->why, NULL, "a section has an impossible size or alignment");
    if (in->addr & ((UINT64_C(1) << in->align) - 1u)) return gate_fail(r->why, NULL, "a section is not aligned");
    if (!is_zero_filled(in->flags)) {
        if (!inside(r, in->offset, in->size)) return gate_fail(r->why, NULL, "a section reaches past the end of the file");
        s->data = r->bytes + in->offset;
    }
    if (in->nreloc) {
        if (!inside(r, in->reloff, (uint64_t)in->nreloc * sizeof(struct relocation_info)))
            return gate_fail(r->why, NULL, "a relocation table reaches past the end of the file");
        s->relocs = r->bytes + in->reloff;
    }
    return true;
}

static int by_address(const void *a, const void *b) {
    const GateSect *x = *(const GateSect *const *)a, *y = *(const GateSect *const *)b;
    return x->address < y->address ? -1 : x->address > y->address;
}

/* Zero-filled ones come last in memory, wherever they stand in the table. */
static bool sections_apart(Reader *r) {
    uint32_t n = r->o->section_count;
    const GateSect **order = ARENA_ALLOC_N(r->arena, const GateSect *, n + 1u);
    if (!order) return gate_fail(r->why, NULL, "out of memory");
    uint32_t used = 0;
    for (uint32_t i = 0; i < n; i++)
        if (r->o->sections[i].size) order[used++] = &r->o->sections[i];
    qsort(order, used, sizeof(*order), by_address);
    for (uint32_t i = 1; i < used; i++)
        if (order[i]->address < order[i - 1u]->address + order[i - 1u]->size)
            return gate_fail(r->why, NULL, "two sections overlap");
    return true;
}

static bool read_segment(Reader *r, const uint8_t *at, uint32_t size) {
    struct segment_command_64 seg;
    if (r->has_segment || size < sizeof(seg)) return gate_fail(r->why, NULL, "the segment of the object is damaged");
    memcpy(&seg, at, sizeof(seg));
    if ((uint64_t)seg.nsects * sizeof(struct section_64) != size - sizeof(seg))
        return gate_fail(r->why, NULL, "the number of sections does not fit the size of the segment command");
    r->has_segment = true;
    r->o->section_count = seg.nsects;
    r->o->sections = ARENA_ALLOC_N(r->arena, GateSect, seg.nsects + 1u);
    if (!r->o->sections) return gate_fail(r->why, NULL, "out of memory");
    for (uint32_t i = 0; i < seg.nsects; i++) {
        struct section_64 in;
        memcpy(&in, at + sizeof(seg) + (size_t)i * sizeof(in), sizeof(in));
        if (!read_section(r, &in, &r->o->sections[i])) return false;
    }
    return sections_apart(r);
}

static bool read_in_code(Reader *r, const uint8_t *at, uint32_t size) {
    struct linkedit_data_command c;
    if (size < sizeof(c)) return gate_fail(r->why, NULL, "a load command is too short");
    memcpy(&c, at, sizeof(c));
    if (!inside(r, c.dataoff, c.datasize) || c.datasize % sizeof(struct data_in_code_entry))
        return gate_fail(r->why, NULL, "the table of data in code is damaged");
    struct data_in_code_entry *copy = arena_alloc(r->arena, c.datasize + 1u, _Alignof(struct data_in_code_entry));
    if (!copy) return gate_fail(r->why, NULL, "out of memory");
    memcpy(copy, r->bytes + c.dataoff, c.datasize);
    r->o->in_code = copy;
    r->o->in_code_count = c.datasize / (uint32_t)sizeof(struct data_in_code_entry);
    return true;
}

static bool read_command(Reader *r, uint32_t kind, const uint8_t *at, uint32_t size) {
    switch (kind) {
    case LC_SEGMENT_64: return read_segment(r, at, size);
    case LC_DATA_IN_CODE: return read_in_code(r, at, size);
    case LC_SYMTAB:
        if (r->has_symtab || size != sizeof(r->symtab)) return gate_fail(r->why, NULL, "the symbol table command is damaged");
        memcpy(&r->symtab, at, sizeof(r->symtab));
        r->has_symtab = true;
        return true;
    case LC_BUILD_VERSION: {
        struct build_version_command c;
        if (size < sizeof(c)) return gate_fail(r->why, NULL, "a load command is too short");
        memcpy(&c, at, sizeof(c));
        r->o->platform = c.platform;
        r->o->min_os = c.minos;
        return true;
    }
    default: return true;
    }
}

static bool read_commands(Reader *r) {
    struct mach_header_64 h;
    if (r->size < sizeof(h)) return gate_fail(r->why, NULL, "the file is too short for an object");
    memcpy(&h, r->bytes, sizeof(h));
    if (h.magic != MH_MAGIC_64 || h.cputype != CPU_TYPE_ARM64 || h.filetype != MH_OBJECT)
        return gate_fail(r->why, NULL, "this is no arm64 object");
    if (!inside(r, sizeof(h), h.sizeofcmds)) return gate_fail(r->why, NULL, "the load commands reach past the end of the file");
    size_t at = sizeof(h), end = sizeof(h) + h.sizeofcmds;
    for (uint32_t i = 0; i < h.ncmds; i++) {
        struct load_command c;
        if (end - at < sizeof(c)) return gate_fail(r->why, NULL, "the load commands are damaged");
        memcpy(&c, r->bytes + at, sizeof(c));
        if (c.cmdsize < sizeof(c) || (c.cmdsize & 7u) || c.cmdsize > end - at)
            return gate_fail(r->why, NULL, "the load commands are damaged");
        if (!read_command(r, c.cmd, r->bytes + at, c.cmdsize)) return false;
        at += c.cmdsize;
    }
    if (at != end) return gate_fail(r->why, NULL, "the load commands are damaged");
    return r->has_segment && r->has_symtab ? true : gate_fail(r->why, NULL, "the object has no sections or no symbol table");
}

static bool read_symbol(Reader *r, const struct nlist_64 *in, const char *names, GateSym *s) {
    if (in->n_type & N_STAB) return gate_fail(r->why, NULL, "the object has a debugging symbol of the old kind");
    if (in->n_un.n_strx >= r->symtab.strsize) return gate_fail(r->why, NULL, "the name of a symbol is outside the table");
    s->name = names + in->n_un.n_strx;
    s->external = (in->n_type & N_EXT) != 0;
    s->hidden = (in->n_type & N_PEXT) != 0;
    unsigned type = in->n_type & N_TYPE;
    if (type == N_UNDF) {
        if (in->n_value) return gate_fail(r->why, s->name, "a tentative definition");
        s->section = -1;
        s->weak_ref = (in->n_desc & N_WEAK_REF) != 0;
        return s->external ? true : gate_fail(r->why, s->name, "an undefined symbol is local");
    }
    s->weak_def = (in->n_desc & N_WEAK_DEF) != 0;
    s->kept = (in->n_desc & N_NO_DEAD_STRIP) != 0;
    s->alt_entry = (in->n_desc & N_ALT_ENTRY) != 0;
    if (type == N_ABS) {
        s->section = -2;
        s->offset = in->n_value;
        return true;
    }
    if (type != N_SECT || !in->n_sect || in->n_sect > r->o->section_count)
        return gate_fail(r->why, s->name, "a symbol lies in no section");
    const GateSect *sect = &r->o->sections[in->n_sect - 1u];
    if (in->n_value < sect->address || in->n_value - sect->address > sect->size)
        return gate_fail(r->why, s->name, "a symbol lies outside its section");
    s->section = in->n_sect - 1;
    s->offset = in->n_value - sect->address;
    return true;
}

static bool read_symbols(Reader *r) {
    const struct symtab_command *t = &r->symtab;
    if (!inside(r, t->symoff, (uint64_t)t->nsyms * sizeof(struct nlist_64)) || !inside(r, t->stroff, t->strsize) ||
        (t->nsyms && (!t->strsize || r->bytes[t->stroff + t->strsize - 1u])))
        return gate_fail(r->why, NULL, "the symbol table is damaged");
    r->o->symbol_count = t->nsyms;
    r->o->symbols = ARENA_ALLOC_N(r->arena, GateSym, t->nsyms + 1u);
    if (!r->o->symbols) return gate_fail(r->why, NULL, "out of memory");
    const char *names = (const char *)r->bytes + t->stroff;
    for (uint32_t i = 0; i < t->nsyms; i++) {
        struct nlist_64 in;
        memcpy(&in, r->bytes + t->symoff + (size_t)i * sizeof(in), sizeof(in));
        if (!read_symbol(r, &in, names, &r->o->symbols[i])) return false;
    }
    if (!gate_index_symbols(r->arena, r->o)) return gate_fail(r->why, NULL, "out of memory");
    return r->o->twice ? gate_fail(r->why, r->o->twice, "a symbol that other files see is there twice") : true;
}

bool gate_read_object(Arena *arena, const uint8_t *bytes, size_t size, GateObj *out, GateWhy *why) {
    memset(out, 0, sizeof(*out));
    Reader r = {.arena = arena, .bytes = bytes, .size = size, .o = out, .why = why};
    return read_commands(&r) && read_symbols(&r);
}

/* ---- Spans ---- */

typedef struct Start { uint32_t section, offset, symbol; } Start;

static int by_place(const void *a, const void *b) {
    const Start *x = a, *y = b;
    if (x->section != y->section) return x->section < y->section ? -1 : 1;
    if (x->offset != y->offset) return x->offset < y->offset ? -1 : 1;
    return x->symbol < y->symbol ? -1 : x->symbol > y->symbol;
}

/* Marks that an assembler puts at the start of each section. */
static bool is_mark(const char *name) { return !strncmp(name, "ltmp", 4); }

bool gate_spans(Arena *arena, const GateObj *o, GateSpan **out, uint32_t *count, GateWhy *why) {
    Start *starts = ARENA_ALLOC_N(arena, Start, o->symbol_count + 1u);
    GateSpan *spans = ARENA_ALLOC_N(arena, GateSpan, o->symbol_count + 1u);
    if (!starts || !spans) return gate_fail(why, NULL, "out of memory");
    uint32_t n = 0, made = 0;
    for (uint32_t i = 0; i < o->symbol_count; i++) {
        const GateSym *s = &o->symbols[i];
        if (s->section >= 0 && !s->alt_entry && !is_mark(s->name))
            starts[n++] = (Start){(uint32_t)s->section, (uint32_t)s->offset, i};
    }
    qsort(starts, n, sizeof(*starts), by_place);
    for (uint32_t i = 0; i < n; i++) {
        bool same = i && starts[i].section == starts[i - 1u].section && starts[i].offset == starts[i - 1u].offset;
        if (same) continue;
        uint32_t next = i + 1u;
        while (next < n && starts[next].section == starts[i].section && starts[next].offset == starts[i].offset) next++;
        const GateSect *s = &o->sections[starts[i].section];
        uint32_t end = next < n && starts[next].section == starts[i].section ? starts[next].offset : (uint32_t)s->size;
        spans[made++] = (GateSpan){.section = (int32_t)starts[i].section, .start = starts[i].offset, .end = end,
                                   .symbol = o->symbols[starts[i].symbol].name, .code = s->code};
    }
    *out = spans;
    *count = made;
    return true;
}
