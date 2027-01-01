/*
 * rt_records.h — read the records of an arm64 object: each 4-byte field with what it refers to, as text.
 * Two compilers place strings and pointer slots differently, so strings are shown by content and slots by their target.
 */
#ifndef RT_RECORDS_H
#define RT_RECORDS_H

#include <mach-o/arm64/reloc.h>
#include <mach-o/loader.h>
#include <mach-o/nlist.h>
#include <mach-o/reloc.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct { const char *name; uint64_t addr; uint8_t sect; bool external, private_ext, weak; } RecSym;

typedef struct {
    uint8_t *data;
    size_t len;
    const struct section_64 *sects;
    uint32_t nsects;
    const struct nlist_64 *all;
    const char *strings;
    RecSym *syms;                       /* defined ones, by address */
    const RecSym **by_name;
    size_t nsyms;
} RecObject;

static int rec_by_addr(const void *a, const void *b) {
    const RecSym *x = (const RecSym *)a, *y = (const RecSym *)b;
    if (x->addr != y->addr) return x->addr < y->addr ? -1 : 1;
    return strcmp(x->name, y->name);
}
static int rec_by_name(const void *a, const void *b) {
    return strcmp((*(const RecSym *const *)a)->name, (*(const RecSym *const *)b)->name);
}
static int rec_reloc_order(const void *a, const void *b) {
    const struct relocation_info *x = (const struct relocation_info *)a, *y = (const struct relocation_info *)b;
    if (x->r_address != y->r_address) return x->r_address < y->r_address ? -1 : 1;
    /* the part that is subtracted comes first */
    return (y->r_type == ARM64_RELOC_SUBTRACTOR) - (x->r_type == ARM64_RELOC_SUBTRACTOR);
}

static bool rec_open(RecObject *o, const char *path) {
    memset(o, 0, sizeof(*o));
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    rewind(f);
    o->data = n > 0 ? malloc((size_t)n) : NULL;
    o->len = o->data ? fread(o->data, 1, (size_t)n, f) : 0;
    fclose(f);
    const struct mach_header_64 *h = (const struct mach_header_64 *)(void *)o->data;
    if (o->len < sizeof(*h) || h->magic != MH_MAGIC_64) return false;
    uint32_t nsyms = 0;
    size_t at = sizeof(*h);
    for (uint32_t i = 0; i < h->ncmds; i++) {
        const struct load_command *lc = (const struct load_command *)(void *)(o->data + at);
        if (lc->cmd == LC_SEGMENT_64) {
            const struct segment_command_64 *s = (const struct segment_command_64 *)(const void *)lc;
            o->sects = (const struct section_64 *)(const void *)(s + 1);
            o->nsects = s->nsects;
        } else if (lc->cmd == LC_SYMTAB) {
            const struct symtab_command *s = (const struct symtab_command *)(const void *)lc;
            o->all = (const struct nlist_64 *)(void *)(o->data + s->symoff);
            o->strings = (const char *)o->data + s->stroff;
            nsyms = s->nsyms;
        }
        at += lc->cmdsize;
    }
    for (uint32_t i = 0; i < o->nsects; i++)
        qsort(o->data + o->sects[i].reloff, o->sects[i].nreloc, sizeof(struct relocation_info), rec_reloc_order);
    o->syms = calloc(nsyms + 1u, sizeof(*o->syms));
    o->by_name = calloc(nsyms + 1u, sizeof(*o->by_name));
    if (!o->syms || !o->by_name) return false;
    for (uint32_t i = 0; i < nsyms; i++) {
        const struct nlist_64 *s = &o->all[i];
        if ((s->n_type & N_STAB) || (s->n_type & N_TYPE) != N_SECT) continue;
        o->syms[o->nsyms++] = (RecSym){ o->strings + s->n_un.n_strx, s->n_value, s->n_sect, (s->n_type & N_EXT) != 0,
                                        (s->n_type & N_PEXT) != 0, (s->n_desc & N_WEAK_DEF) != 0 };
    }
    qsort(o->syms, o->nsyms, sizeof(*o->syms), rec_by_addr);
    for (size_t i = 0; i < o->nsyms; i++) o->by_name[i] = &o->syms[i];
    qsort(o->by_name, o->nsyms, sizeof(*o->by_name), rec_by_name);
    return true;
}

static void rec_close(RecObject *o) {
    free(o->data);
    free(o->syms);
    free(o->by_name);
}

static const RecSym *rec_find(const RecObject *o, const char *name) {
    RecSym key = { .name = name };
    const RecSym *k = &key;
    const RecSym *const *r = (const RecSym *const *)bsearch(&k, o->by_name, o->nsyms, sizeof(*o->by_name), rec_by_name);
    return r ? *r : NULL;
}

/* First relocation of a section at or after an offset. */
static uint32_t rec_reloc_at(const RecObject *o, const struct section_64 *s, uint64_t off) {
    const struct relocation_info *r = (const struct relocation_info *)(void *)(o->data + s->reloff);
    uint32_t lo = 0, hi = s->nreloc;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2u;
        if ((uint64_t)r[mid].r_address < off) lo = mid + 1u;
        else hi = mid;
    }
    return lo;
}

typedef struct { char *v; size_t n, cap; } RecText;
static void rec_put(RecText *t, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void rec_put(RecText *t, const char *fmt, ...) {
    for (;;) {
        va_list ap;
        va_start(ap, fmt);
        int n = vsnprintf(t->v ? t->v + t->n : NULL, t->v ? t->cap - t->n : 0, fmt, ap);
        va_end(ap);
        if (n < 0) return;
        if (t->n + (size_t)n < t->cap) { t->n += (size_t)n; return; }
        t->cap = (t->n + (size_t)n + 64u) * 2u;
        t->v = realloc(t->v, t->cap);
        if (!t->v) abort();
    }
}

static void rec_target(const RecObject *o, RecText *t, const char *name) {
    const RecSym *s = rec_find(o, name);
    if (!s) { rec_put(t, "%s", name); return; }
    const struct section_64 *sec = &o->sects[s->sect - 1u];
    uint64_t off = s->addr - sec->addr;
    const char *text = (const char *)o->data + sec->offset + off;
    if (strncmp(sec->sectname, "__swift5_reflstr", 16) == 0) { rec_put(t, "\"%s\"", text); return; }
    if (strncmp(name, "___unnamed", 10) == 0 || strncmp(name, "l_rt_offsets", 12) == 0) {
        uint64_t end = sec->size;
        for (const RecSym *n = s + 1; n < o->syms + o->nsyms; n++)
            if (n->addr > s->addr) { if (n->sect == s->sect) end = n->addr - sec->addr; break; }
        rec_put(t, "{");
        for (; off + 4u <= end; off += 4u) {
            uint32_t v;
            memcpy(&v, o->data + sec->offset + off, 4);
            rec_put(t, " %u", v);
        }
        rec_put(t, " }");
        return;
    }
    uint32_t k = rec_reloc_at(o, sec, off);
    const struct relocation_info *r = (const struct relocation_info *)(void *)(o->data + sec->reloff);
    if ((strncmp(name, "_got.", 5) == 0 || strncmp(name, "l_got.", 6) == 0) && k < sec->nreloc && (uint64_t)r[k].r_address == off && r[k].r_extern)
        rec_put(t, "*%s", o->strings + o->all[r[k].r_symbolnum].n_un.n_strx);
    else if (strncmp(sec->segname, "__TEXT", 6) == 0 && strncmp(name, "_$s", 3) != 0 && strncmp(name, "_symbolic", 9) != 0 &&
             strncmp(sec->sectname, "__text", 7) != 0 && *text >= ' ' && *text < 0x7F)
        rec_put(t, "\"%s\"", text);
    else rec_put(t, "%s", name);
}

/* The record that starts at a symbol, up to the next one or `size` bytes. False if it is not defined. */
__attribute__((unused)) static bool rec_render(const RecObject *o, const char *name, uint64_t size, RecText *t) {
    const RecSym *s = rec_find(o, name);
    if (!s) return false;
    const struct section_64 *sec = &o->sects[s->sect - 1u];
    uint64_t start = s->addr - sec->addr, end = sec->size;
    for (const RecSym *n = s + 1; n < o->syms + o->nsyms; n++)
        if (n->addr > s->addr) {
            if (n->sect == s->sect) end = n->addr - sec->addr;
            break;
        }
    if (size && start + size < end) end = start + size;
    if ((sec->flags & SECTION_TYPE) == S_ZEROFILL) { rec_put(t, "zero %llu\n", end - start); return true; }
    const struct relocation_info *r = (const struct relocation_info *)(void *)(o->data + sec->reloff);
    uint32_t k = rec_reloc_at(o, sec, start);
    /* padding before the next record is no part of this one */
    while (end - start >= 4) {
        uint32_t last;
        memcpy(&last, o->data + sec->offset + end - 4u, 4);
        uint32_t q = rec_reloc_at(o, sec, end - 4u), p = rec_reloc_at(o, sec, end >= 8u ? end - 8u : 0);
        bool used = (q < sec->nreloc && (uint64_t)r[q].r_address < end) ||
                    (p < sec->nreloc && (uint64_t)r[p].r_address < end && r[p].r_length == 3);
        if (last || used) break;
        end -= 4u;
    }
    for (uint64_t at = start; at < end;) {
        uint32_t v = 0;
        memcpy(&v, o->data + sec->offset + at, end - at < 4u ? end - at : 4u);
        if (k < sec->nreloc && (uint64_t)r[k].r_address == at) {
            bool relative = r[k].r_type == ARM64_RELOC_SUBTRACTOR;
            const char *base = relative ? o->strings + o->all[r[k].r_symbolnum].n_un.n_strx : NULL;
            if (relative) k++;
            const RecSym *b = base ? rec_find(o, base) : NULL;
            /* what is left after subtracting the place of the field: flags in the low bits, or an offset */
            int64_t extra = (int32_t)v;
            if (relative) extra += (int64_t)(s->addr + (at - start)) - (int64_t)(b ? b->addr : 0);
            rec_put(t, "%4llu %s ", at - start, relative ? "->" : "=>");
            rec_target(o, t, o->strings + o->all[r[k].r_symbolnum].n_un.n_strx);
            if (extra) rec_put(t, " + %lld", extra);
            rec_put(t, "\n");
            at += 1u << r[k].r_length;
            k++;
        } else {
            rec_put(t, "%4llu %#x\n", at - start, v);
            at += 4u;
        }
    }
    return true;
}

#endif
