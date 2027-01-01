/*
 * dwarf_read.h: reads the debug information of a Mach-O file, ours or of the stock compiler: entries with the few
 * attributes that say what a variable is, its type, its scope and its place. For tests only. It shares nothing with the
 * writer in compiler/debug_info.c, so that a mistake there is not made twice.
 *
 * What it does not understand is an error with a text, never skipped: a form without a size would shift all that follows.
 */
#ifndef DWARF_READ_H
#define DWARF_READ_H

#include <mach-o/loader.h>
#include <mach-o/nlist.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct DwSpan { const uint8_t *at; size_t len; } DwSpan;
typedef struct DwRange { uint64_t start, end; } DwRange;

typedef struct DwEntry {
    uint32_t offset, tag;
    int32_t parent;                  /* index, -1: a unit */
    uint32_t unit;                   /* index of its unit's entry */
    const char *name, *linkage;
    uint32_t type, origin;           /* offsets of entries, 0: none; origin: the declaration that it completes */
    DwSpan location;                 /* bytes == NULL: none */
    DwRange *ranges; uint32_t range_count;
    DwRange *places; uint32_t place_count;       /* where `location` holds; 0: in all of its scope */
    uint64_t size;
    uint64_t line;
    bool declaration, artificial, constant, has_size, external;
} DwEntry;

enum { DW_INFO, DW_ABBREV, DW_STR, DW_STR_OFFS, DW_ADDR, DW_RNGLISTS, DW_LOCLISTS, DW_LINE_STR, DW_RANGES, DW_SECTIONS };

typedef struct DwFile {
    uint8_t *file; size_t size;
    DwSpan sections[DW_SECTIONS];
    DwEntry *entries; uint32_t count, cap;
    char why[200];
    uint8_t uuid[16];
} DwFile;

/* ---- Bytes ---- */

typedef struct DwCursor { const uint8_t *at, *end; bool bad; } DwCursor;

static inline uint64_t dw_fixed(DwCursor *c, unsigned n) {
    uint64_t v = 0;
    if ((size_t)(c->end - c->at) < n) { c->bad = true; c->at = c->end; return 0; }
    for (unsigned i = 0; i < n; i++) v |= (uint64_t)c->at[i] << (8 * i);
    c->at += n;
    return v;
}
static inline uint64_t dw_uleb(DwCursor *c) {
    uint64_t v = 0;
    for (unsigned shift = 0;; shift += 7) {
        if (c->at >= c->end) { c->bad = true; return v; }
        const uint8_t b = *c->at++;
        if (shift < 64) v |= (uint64_t)(b & 127) << shift;
        if (!(b & 128)) return v;
    }
}
static inline int64_t dw_sleb(DwCursor *c) {
    int64_t v = 0;
    unsigned shift = 0;
    uint8_t b;
    do {
        if (c->at >= c->end) { c->bad = true; return v; }
        b = *c->at++;
        if (shift < 64) v |= (int64_t)((uint64_t)(b & 127) << shift);
        shift += 7;
    } while (b & 128);
    if (shift < 64 && (b & 64)) v |= -((int64_t)1 << shift);
    return v;
}
static inline DwCursor dw_at(DwSpan s, uint64_t offset) {
    DwCursor c = {s.at + (offset < s.len ? offset : s.len), s.at + s.len, offset > s.len};
    return c;
}
static inline const char *dw_text(DwSpan s, uint64_t offset) {
    return offset < s.len && memchr(s.at + offset, 0, s.len - offset) ? (const char *)s.at + offset : NULL;
}

/* ---- Entries ---- */

typedef struct DwUnit { uint64_t start, str_base, addr_base, rng_base, loc_base, low; uint32_t index; unsigned version; } DwUnit;

static inline uint64_t dw_address(const DwFile *f, const DwUnit *u, uint64_t index) {
    DwCursor c = dw_at(f->sections[DW_ADDR], u->addr_base + 8 * index);
    return dw_fixed(&c, 8);
}

static inline void dw_push_range(DwRange **list, uint32_t *count, uint64_t start, uint64_t end) {
    if (start >= end) return;
    *list = realloc(*list, (*count + 1) * sizeof **list);
    (*list)[(*count)++] = (DwRange){start, end};
}

/* A range list, or a location list, of which every item has an expression. */
static inline bool dw_list(DwFile *f, const DwUnit *u, DwEntry *e, uint64_t at, bool places) {
    DwCursor c = dw_at(f->sections[places ? DW_LOCLISTS : DW_RNGLISTS], at);
    uint64_t base = u->low;
    while (!c.bad) {
        const unsigned kind = (unsigned)dw_fixed(&c, 1);
        uint64_t start = 0, end = 0;
        switch (kind) {
        case 0: return !c.bad;
        case 1: base = dw_address(f, u, dw_uleb(&c)); continue;
        case 2: start = dw_address(f, u, dw_uleb(&c)); end = dw_address(f, u, dw_uleb(&c)); break;
        case 3: start = dw_address(f, u, dw_uleb(&c)); end = start + dw_uleb(&c); break;
        case 4: start = base + dw_uleb(&c); end = base + dw_uleb(&c); break;
        default:
            if (places && kind == 5) { start = 0; end = UINT64_MAX; break; }
            switch (places ? kind - 1 : kind) {
            case 5: base = dw_fixed(&c, 8); continue;
            case 6: start = dw_fixed(&c, 8); end = dw_fixed(&c, 8); break;
            case 7: start = dw_fixed(&c, 8); end = start + dw_uleb(&c); break;
            default: return false;
            }
        }
        if (places) {
            const uint64_t n = dw_uleb(&c);
            if (n > (uint64_t)(c.end - c.at)) return false;
            if (!e->location.at) e->location = (DwSpan){c.at, n};
            c.at += n;
            dw_push_range(&e->places, &e->place_count, start, end);
        } else dw_push_range(&e->ranges, &e->range_count, start, end);
    }
    return false;
}

/* The ranges of DWARF 4, which the stock compiler still writes for older systems: pairs of addresses up to a pair of zeros. */
static inline bool dw_pairs(DwFile *f, const DwUnit *u, DwEntry *e, uint64_t at) {
    DwCursor c = dw_at(f->sections[DW_RANGES], at);
    uint64_t base = u->low;
    while (!c.bad) {
        const uint64_t start = dw_fixed(&c, 8), end = dw_fixed(&c, 8);
        if (c.bad) break;
        if (!start && !end) return true;
        if (start == UINT64_MAX) base = end;
        else dw_push_range(&e->ranges, &e->range_count, base + start, base + end);
    }
    return false;
}

typedef struct DwValue { uint64_t n; const char *text; DwSpan bytes; unsigned form; } DwValue;

static inline bool dw_value(DwFile *f, const DwUnit *u, DwCursor *c, unsigned form, int64_t implied, DwValue *v) {
    *v = (DwValue){.form = form};
    switch (form) {
    case 0x01: v->n = dw_fixed(c, 8); break;
    case 0x0b: case 0x0c: v->n = dw_fixed(c, 1); break;
    case 0x05: v->n = dw_fixed(c, 2); break;
    case 0x06: case 0x17: v->n = dw_fixed(c, 4); break;
    case 0x07: v->n = dw_fixed(c, 8); break;
    case 0x0d: v->n = (uint64_t)dw_sleb(c); break;
    case 0x0f: case 0x22: v->n = dw_uleb(c); break;
    case 0x19: v->n = 1; break;
    case 0x21: v->n = (uint64_t)implied; break;
    case 0x0e: v->text = dw_text(f->sections[DW_STR], dw_fixed(c, 4)); break;
    case 0x1f: v->text = dw_text(f->sections[DW_LINE_STR], dw_fixed(c, 4)); break;
    case 0x08: v->text = memchr(c->at, 0, (size_t)(c->end - c->at)) ? (const char *)c->at : NULL;
        if (!v->text) return false;
        c->at += strlen(v->text) + 1;
        break;
    case 0x1a: case 0x25: case 0x26: case 0x27: case 0x28: {
        const uint64_t i = form == 0x1a ? dw_uleb(c) : dw_fixed(c, form - 0x24);
        DwCursor o = dw_at(f->sections[DW_STR_OFFS], u->str_base + 4 * i);
        v->text = dw_text(f->sections[DW_STR], dw_fixed(&o, 4));
        break;
    }
    case 0x1b: v->n = dw_address(f, u, dw_uleb(c)); break;
    case 0x29: case 0x2a: case 0x2b: case 0x2c: v->n = dw_address(f, u, dw_fixed(c, form - 0x28)); break;
    case 0x11: case 0x12: case 0x13: v->n = u->start + dw_fixed(c, 1u << (form - 0x11)); break;
    case 0x15: v->n = u->start + dw_uleb(c); break;
    case 0x10: v->n = dw_fixed(c, 4); break;
    case 0x20: v->n = dw_fixed(c, 8); break;
    case 0x23: v->n = dw_uleb(c); break;
    case 0x0a: case 0x09: case 0x18: {
        const uint64_t n = form == 0x0a ? dw_fixed(c, 1) : dw_uleb(c);
        if (n > (uint64_t)(c->end - c->at)) return false;
        v->bytes = (DwSpan){c->at, n};
        c->at += n;
        break;
    }
    default: snprintf(f->why, sizeof f->why, "form 0x%x", form); return false;
    }
    return !c->bad;
}

static inline DwCursor dw_abbreviation(const DwFile *f, uint64_t table, uint64_t code, uint32_t *tag, bool *children) {
    DwCursor a = dw_at(f->sections[DW_ABBREV], table);
    for (uint64_t c; !a.bad && (c = dw_uleb(&a)) != 0;) {
        *tag = (uint32_t)dw_uleb(&a);
        *children = dw_fixed(&a, 1) != 0;
        if (c == code) return a;
        for (uint64_t name, form; name = dw_uleb(&a), form = dw_uleb(&a), (name || form) && !a.bad;)
            if (form == 0x21) dw_sleb(&a);
    }
    a.bad = true;
    return a;
}

/* An abbreviation table is read once and kept by code, since units have many entries. */
typedef struct DwShape { DwCursor attributes; uint32_t tag; bool children, known; } DwShape;

static inline bool dw_entry(DwFile *f, DwUnit *u, DwCursor *c, const DwShape *shape, DwEntry *e) {
    DwCursor a = shape->attributes;
    uint64_t low = 0, high = 0, ranges = 0, places = 0;
    bool has_low = false, high_is_size = false;
    unsigned ranges_form = 0, places_form = 0;
    for (;;) {
        const uint64_t name = dw_uleb(&a), form = dw_uleb(&a);
        const int64_t implied = form == 0x21 ? dw_sleb(&a) : 0;
        if (a.bad) return false;
        if (!name && !form) break;
        DwValue v;
        if (!dw_value(f, u, c, (unsigned)form, implied, &v)) return false;
        switch (name) {
        case 0x03: e->name = v.text; break;
        case 0x6e: e->linkage = v.text; break;
        case 0x49: e->type = (uint32_t)v.n; break;
        case 0x47: case 0x31: e->origin = (uint32_t)v.n; break;
        case 0x0b: e->size = v.n; e->has_size = true; break;
        case 0x1c: e->constant = true; break;
        case 0x3b: e->line = v.n; break;
        case 0x3c: e->declaration = v.n != 0; break;
        case 0x34: e->artificial = v.n != 0; break;
        case 0x3f: e->external = v.n != 0; break;
        case 0x11: low = v.n; has_low = true; break;
        case 0x12: high = v.n; high_is_size = form != 0x01 && form != 0x1b && !(form >= 0x29 && form <= 0x2c); break;
        case 0x55: ranges = v.n; ranges_form = (unsigned)form; break;
        case 0x02: if (v.bytes.at) e->location = v.bytes; else { places = v.n; places_form = (unsigned)form; } break;
        case 0x72: u->str_base = v.n; break;
        case 0x73: u->addr_base = v.n; break;
        case 0x74: u->rng_base = v.n; break;
        case 0x8c: u->loc_base = v.n; break;
        }
    }
    if (e->parent < 0) u->low = low;
    if (has_low) dw_push_range(&e->ranges, &e->range_count, low, high_is_size ? low + high : high);
    if (ranges_form) {
        if (ranges_form == 0x23) {
            DwCursor o = dw_at(f->sections[DW_RNGLISTS], u->rng_base + 4 * ranges);
            ranges = u->rng_base + dw_fixed(&o, 4);
        }
        if (!(u->version < 5 ? dw_pairs(f, u, e, ranges) : dw_list(f, u, e, ranges, false))) { snprintf(f->why, sizeof f->why, "ranges of entry 0x%x", e->offset); return false; }
    }
    if (places_form) {
        if (places_form == 0x22) {
            DwCursor o = dw_at(f->sections[DW_LOCLISTS], u->loc_base + 4 * places);
            places = u->loc_base + dw_fixed(&o, 4);
        }
        if (!dw_list(f, u, e, places, true)) { snprintf(f->why, sizeof f->why, "places of entry 0x%x", e->offset); return false; }
    }
    return true;
}

static inline bool dw_units(DwFile *f) {
    const DwSpan info = f->sections[DW_INFO];
    for (uint64_t start = 0; start < info.len;) {
        DwCursor c = dw_at(info, start);
        const uint64_t length = dw_fixed(&c, 4), end = start + 4 + length;
        if (length >= 0xfffffff0u || end > info.len) return snprintf(f->why, sizeof f->why, "length of a unit"), false;
        c.end = info.at + end;
        const unsigned version = (unsigned)dw_fixed(&c, 2);
        uint64_t table;
        if (version == 5) { dw_fixed(&c, 2); table = dw_fixed(&c, 4); }
        else { table = dw_fixed(&c, 4); dw_fixed(&c, 1); }
        DwUnit u = {.start = start, .str_base = 8, .addr_base = 8, .rng_base = 12, .loc_base = 12, .index = f->count, .version = version};
        /* The base of the strings stands behind the first of them. */
        DwShape *shapes = NULL;
        uint64_t shape_count = 0;
        int32_t parent = -1;
        bool ok = version >= 2 && version <= 5;
        while (ok && c.at < c.end) {
            const uint32_t offset = (uint32_t)(c.at - info.at);
            const uint64_t code = dw_uleb(&c);
            if (!code) {
                if (parent >= 0) parent = f->entries[parent].parent;
                if (parent < 0) break;
                continue;
            }
            if (code >= 1u << 24) { ok = false; break; }
            if (code >= shape_count) {
                shapes = realloc(shapes, (code + 64) * sizeof *shapes);
                memset(shapes + shape_count, 0, (code + 64 - shape_count) * sizeof *shapes);
                shape_count = code + 64;
            }
            DwShape *s = &shapes[code];
            if (!s->known) { s->attributes = dw_abbreviation(f, table, code, &s->tag, &s->children); s->known = true; }
            if (s->attributes.bad) { snprintf(f->why, sizeof f->why, "abbreviation %llu", (unsigned long long)code); ok = false; break; }
            if (f->count == f->cap) f->entries = realloc(f->entries, (f->cap = f->cap ? 2 * f->cap : 256) * sizeof *f->entries);
            DwEntry e = {.offset = offset, .tag = s->tag, .parent = parent, .unit = u.index};
            const DwCursor again = c;
            ok = dw_entry(f, &u, &c, s, &e);
            if (ok && parent < 0) {              /* now with the bases that it states */
                free(e.ranges); free(e.places);
                e = (DwEntry){.offset = offset, .tag = s->tag, .parent = parent, .unit = u.index};
                c = again;
                ok = dw_entry(f, &u, &c, s, &e);
            }
            f->entries[f->count++] = e;
            if (s->children) parent = (int32_t)f->count - 1;
            else if (parent < 0) break;
        }
        free(shapes);
        if (!ok || c.bad) { if (!*f->why) snprintf(f->why, sizeof f->why, "unit at 0x%llx", (unsigned long long)start); return false; }
        start = end;
    }
    return true;
}

/* ---- Files ---- */

static inline bool dw_open_bytes(DwFile *f) {
    static const char *const names[DW_SECTIONS] = {"__debug_info", "__debug_abbrev", "__debug_str", "__debug_str_offs",
                                                  "__debug_addr", "__debug_rnglists", "__debug_loclists", "__debug_line_str", "__debug_ranges"};
    const struct mach_header_64 *h = (const void *)f->file;
    if (f->size < sizeof *h || h->magic != MH_MAGIC_64) return snprintf(f->why, sizeof f->why, "no Mach-O file"), false;
    const uint8_t *at = f->file + sizeof *h;
    for (uint32_t n = 0; n < h->ncmds; n++) {
        const struct load_command *lc = (const void *)at;
        if ((size_t)(at - f->file) + sizeof *lc > f->size || lc->cmdsize < sizeof *lc) return false;
        if (lc->cmd == LC_UUID) memcpy(f->uuid, ((const struct uuid_command *)(const void *)at)->uuid, 16);
        if (lc->cmd == LC_SEGMENT_64) {
            const struct segment_command_64 *g = (const void *)at;
            const struct section_64 *s = (const void *)(g + 1);
            for (uint32_t i = 0; i < g->nsects; i++)
                for (int k = 0; k < DW_SECTIONS; k++)
                    if (!strncmp(s[i].segname, "__DWARF", 16) && !strncmp(s[i].sectname, names[k], 16) && s[i].offset + s[i].size <= f->size)
                        f->sections[k] = (DwSpan){f->file + s[i].offset, s[i].size};
        }
        at += lc->cmdsize;
    }
    return dw_units(f);
}

static inline bool dw_open(DwFile *f, const char *path) {
    memset(f, 0, sizeof *f);
    FILE *in = fopen(path, "rb");
    if (!in) return snprintf(f->why, sizeof f->why, "cannot open %s", path), false;
    fseek(in, 0, SEEK_END);
    f->size = (size_t)ftell(in);
    rewind(in);
    f->file = malloc(f->size + 1);
    const bool ok = fread(f->file, 1, f->size, in) == f->size;
    fclose(in);
    return ok && dw_open_bytes(f);
}

static inline void dw_close(DwFile *f) {
    for (uint32_t i = 0; i < f->count; i++) { free(f->entries[i].ranges); free(f->entries[i].places); }
    free(f->entries);
    free(f->file);
    memset(f, 0, sizeof *f);
}

/* By offset: the entries are in that order. */
static inline const DwEntry *dw_find(const DwFile *f, uint32_t offset) {
    uint32_t lo = 0, hi = f->count;
    while (offset && lo < hi) {
        const uint32_t mid = lo + (hi - lo) / 2;
        if (f->entries[mid].offset == offset) return &f->entries[mid];
        if (f->entries[mid].offset < offset) lo = mid + 1; else hi = mid;
    }
    return NULL;
}

static inline const char *dw_linkage(const DwFile *f, const DwEntry *e) {
    for (int i = 0; e && i < 4; i++, e = dw_find(f, e->origin)) if (e->linkage) return e->linkage;
    return NULL;
}
static inline const char *dw_name(const DwFile *f, const DwEntry *e) {
    for (int i = 0; e && i < 4; i++, e = dw_find(f, e->origin)) if (e->name) return e->name;
    return NULL;
}

/* The mangled name of a type: that of the entry, or for a type with arguments that of its only member. */
static inline const char *dw_type_name(const DwFile *f, uint32_t type) {
    for (int i = 0; i < 8; i++) {
        const DwEntry *e = dw_find(f, type);
        if (!e) return NULL;
        if (e->tag == 0x26) { type = e->type; continue; }                    /* const */
        if (e->linkage) return e->linkage;
        if (e->name) return e->name;
        const DwEntry *member = e + 1;
        if (e->tag != 0x13 || member >= f->entries + f->count || member->tag != 0x0d) return NULL;
        type = member->type;
    }
    return NULL;
}

static inline bool dw_covers(const DwRange *r, uint32_t count, uint64_t pc) {
    for (uint32_t i = 0; i < count; i++) if (pc >= r[i].start && pc < r[i].end) return true;
    return false;
}

#endif
