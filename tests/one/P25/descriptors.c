/*
 * Reads the property descriptors (`...MV`) of an object file: their words, with the symbol where a word refers to one.
 */
#include "descriptors.h"

#include <mach-o/loader.h>
#include <mach-o/nlist.h>
#include <mach-o/arm64/reloc.h>
#include <mach-o/reloc.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    const char *bytes;
    const struct section_64 *sections;
    uint32_t section_count;
    const struct nlist_64 *symbols;
    uint32_t symbol_count;
    const char *names;
} Object;

static bool open_object(const char *bytes, Object *o) {
    const struct mach_header_64 *head = (const void *)bytes;
    *o = (Object){.bytes = bytes};
    if (head->magic != MH_MAGIC_64) return false;
    const char *at = bytes + sizeof *head;
    for (uint32_t i = 0; i < head->ncmds; i++) {
        const struct load_command *c = (const void *)at;
        if (c->cmd == LC_SEGMENT_64) {
            o->section_count = ((const struct segment_command_64 *)(const void *)at)->nsects;
            o->sections = (const void *)(at + sizeof(struct segment_command_64));
        } else if (c->cmd == LC_SYMTAB) {
            const struct symtab_command *s = (const void *)at;
            o->symbols = (const void *)(bytes + s->symoff);
            o->symbol_count = s->nsyms;
            o->names = bytes + s->stroff;
        }
        at += c->cmdsize;
    }
    return o->sections && o->symbols;
}

/* What the word at an offset refers to, or NULL. Of a difference the first symbol counts. */
static const char *referred(const Object *o, const struct section_64 *s, uint32_t offset) {
    const struct relocation_info *r = (const void *)(o->bytes + s->reloff);
    for (uint32_t i = 0; i < s->nreloc; i++) {
        if ((uint32_t)r[i].r_address == offset && r[i].r_type == ARM64_RELOC_UNSIGNED && r[i].r_extern) {
            return o->names + o->symbols[r[i].r_symbolnum].n_un.n_strx;
        }
    }
    return NULL;
}

/* Four words tell the kind, the identity and the two functions; what follows has names of its own in each compiler. */
static void print_one(Arena *arena, const Object *o, const struct nlist_64 *symbol, OneText *out) {
    const struct section_64 *s = &o->sections[symbol->n_sect - 1];
    const uint32_t start = (uint32_t)(symbol->n_value - s->addr);
    uint32_t first;
    memcpy(&first, o->bytes + s->offset + start, 4);
    for (uint32_t i = 0; i < (first ? 4u : 1u); i++) {
        uint32_t word;
        const char *name = referred(o, s, start + 4 * i);
        memcpy(&word, o->bytes + s->offset + start + 4 * i, 4);
        const char *text = name ? one_printf(arena, " %s", name) : one_printf(arena, " %08x", word);
        while (*text) *ONE_PUSH(arena, out) = *text++;
    }
}

const char *descriptor_text(Arena *arena, const char *object, const char *symbol) {
    Object o;
    OneText out = {.arena = arena};
    if (!open_object(object, &o)) return NULL;
    for (uint32_t i = 0; i < o.symbol_count; i++) {
        const struct nlist_64 *s = &o.symbols[i];
        if ((s->n_type & N_TYPE) != N_SECT || strcmp(o.names + s->n_un.n_strx, symbol)) continue;
        print_one(arena, &o, s, &out);
        *ONE_PUSH(arena, &out) = '\0';
        return out.items;
    }
    return NULL;
}
