/*
 * objc_list.c: prints every Objective-C record of a Mach-O object in one plain form, so that two objects can be compared
 * with diff. It reads bytes and relocations only and knows nothing of who wrote them.
 *
 *     objc_list file.o [class|category|protocol|refs ...]        without a kind: all
 *
 * Pointers are printed as what they lead to: a text, or the symbol. Lists keep the order of the object.
 */
#include <mach-o/loader.h>
#include <mach-o/nlist.h>
#include <mach-o/reloc.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct Reloc {
    uint64_t address;            /* of the pointer */
    const char *symbol;          /* NULL: it leads into this object by address */
    int64_t addend;
} Reloc;

typedef struct Object {
    uint8_t *bytes;
    size_t size;
    const struct section_64 **sections;
    uint32_t section_count;
    const struct nlist_64 *symbols;
    uint32_t symbol_count;
    const char *strings;
    Reloc *relocs;
    uint32_t reloc_count;
} Object;

static void die(const char *text) {
    fprintf(stderr, "objc_list: %s\n", text);
    exit(2);
}

static void *must(void *p) {
    if (!p) die("out of memory");
    return p;
}

static uint8_t *read_file(const char *path, size_t *size) {
    FILE *f = fopen(path, "rb");
    if (!f) die("cannot open the object");
    size_t cap = 1 << 16, used = 0, got;
    uint8_t *bytes = must(malloc(cap));
    while ((got = fread(bytes + used, 1, cap - used, f)) > 0) {
        used += got;
        if (used == cap) bytes = must(realloc(bytes, cap *= 2));
    }
    fclose(f);
    *size = used;
    return bytes;
}

static int by_address(const void *a, const void *b) {
    const Reloc *x = a, *y = b;
    return x->address < y->address ? -1 : x->address > y->address;
}

static const struct section_64 *section_at(const Object *o, uint64_t address) {
    for (uint32_t i = 0; i < o->section_count; i++) {
        const struct section_64 *s = o->sections[i];
        if (address >= s->addr && address < s->addr + s->size) return s;
    }
    return NULL;
}

static const uint8_t *at(const Object *o, uint64_t address, uint64_t size) {
    const struct section_64 *s = section_at(o, address);
    if (!s || address + size > s->addr + s->size || s->offset + s->size > o->size) die("a record leaves its section");
    return o->bytes + s->offset + (address - s->addr);
}

static uint64_t word(const Object *o, uint64_t address) {
    const struct section_64 *s = section_at(o, address);
    if (s && (s->flags & SECTION_TYPE) == S_ZEROFILL) return 0;
    uint64_t v;
    memcpy(&v, at(o, address, 8), 8);
    return v;
}

static uint32_t half(const Object *o, uint64_t address) {
    uint32_t v;
    memcpy(&v, at(o, address, 4), 4);
    return v;
}

/* Pointers of eight bytes only; the pairs of relative references are no pointers. */
static void read_relocs(Object *o) {
    uint32_t total = 0;
    for (uint32_t i = 0; i < o->section_count; i++) total += o->sections[i]->nreloc;
    o->relocs = must(calloc(total + 1, sizeof(Reloc)));
    for (uint32_t i = 0; i < o->section_count; i++) {
        const struct section_64 *s = o->sections[i];
        const struct relocation_info *r = (const struct relocation_info *)(const void *)(o->bytes + s->reloff);
        for (uint32_t k = 0; k < s->nreloc; k++) {
            if (k && r[k - 1].r_type == 1) continue;                      /* second half of a subtractor pair */
            if (r[k].r_type != 0 || r[k].r_length != 3) continue;         /* ARM64_RELOC_UNSIGNED */
            Reloc *out = &o->relocs[o->reloc_count++];
            out->address = s->addr + (uint64_t)(uint32_t)r[k].r_address;
            uint64_t stored = word(o, out->address);
            if (r[k].r_extern) out->symbol = o->strings + o->symbols[r[k].r_symbolnum].n_un.n_strx;
            out->addend = (int64_t)stored;
        }
    }
    qsort(o->relocs, o->reloc_count, sizeof(Reloc), by_address);
}

static void open_object(Object *o, const char *path) {
    memset(o, 0, sizeof(*o));
    o->bytes = read_file(path, &o->size);
    const struct mach_header_64 *h = (const void *)o->bytes;
    if (o->size < sizeof(*h) || h->magic != MH_MAGIC_64) die("no Mach-O object");
    const uint8_t *p = o->bytes + sizeof(*h);
    for (uint32_t i = 0; i < h->ncmds; i++) {
        const struct load_command *c = (const void *)p;
        if (c->cmd == LC_SEGMENT_64) {
            const struct segment_command_64 *g = (const void *)p;
            const struct section_64 *s = (const void *)(g + 1);
            o->sections = must(realloc(o->sections, (o->section_count + g->nsects + 1) * sizeof(*o->sections)));
            for (uint32_t k = 0; k < g->nsects; k++) o->sections[o->section_count++] = &s[k];
        } else if (c->cmd == LC_SYMTAB) {
            const struct symtab_command *t = (const void *)p;
            o->symbols = (const void *)(o->bytes + t->symoff);
            o->symbol_count = t->nsyms;
            o->strings = (const char *)o->bytes + t->stroff;
        }
        p += c->cmdsize;
    }
    read_relocs(o);
}

/* ---- Pointers ---- */

typedef struct Ref {
    const char *symbol;          /* undefined in this object, or its name */
    uint64_t address;            /* 0: not in this object */
    int64_t addend;
} Ref;

static const struct nlist_64 *defined(const Object *o, const char *name) {
    for (uint32_t i = 0; i < o->symbol_count; i++) {
        const struct nlist_64 *s = &o->symbols[i];
        if ((s->n_type & N_STAB) || (s->n_type & N_TYPE) != N_SECT) continue;
        if (!strcmp(o->strings + s->n_un.n_strx, name)) return s;
    }
    return NULL;
}

/* The best name for an address: an Objective-C or Swift symbol before a compiler's own label. */
static const char *name_at(const Object *o, uint64_t address) {
    const char *best = NULL;
    for (uint32_t i = 0; i < o->symbol_count; i++) {
        const struct nlist_64 *s = &o->symbols[i];
        if ((s->n_type & N_STAB) || (s->n_type & N_TYPE) != N_SECT || s->n_value != address) continue;
        const char *n = o->strings + s->n_un.n_strx;
        if (!strncmp(n, "ltmp", 4)) continue;
        if (!best || strcmp(n, best) < 0) best = n;
    }
    return best;
}

static Ref ref(const Object *o, uint64_t address) {
    Ref r = {0};
    Reloc key = {address, NULL, 0};
    const Reloc *found = bsearch(&key, o->relocs, o->reloc_count, sizeof(Reloc), by_address);
    if (!found) {
        if (word(o, address)) die("a pointer without a relocation");
        return r;
    }
    if (found->symbol) {
        const struct nlist_64 *s = defined(o, found->symbol);
        r.symbol = found->symbol;
        r.addend = found->addend;
        if (s) r.address = s->n_value + (uint64_t)found->addend;
    } else {
        r.address = (uint64_t)found->addend;
        r.symbol = name_at(o, r.address);
    }
    return r;
}

static void print_text(const Object *o, uint64_t address) {
    Ref r = ref(o, address);
    if (!r.address) { printf("%s", r.symbol ? r.symbol : "-"); return; }
    const struct section_64 *s = section_at(o, r.address);
    if (!s) die("a text outside of all sections");
    printf("\"%.*s\"", (int)(s->addr + s->size - r.address), (const char *)at(o, r.address, 1));
}

static void print_symbol(const Object *o, uint64_t address) {
    Ref r = ref(o, address);
    if (!r.symbol) { printf(r.address ? "<no name>" : "0"); return; }
    printf("%s", r.symbol);
    if (r.addend) printf("+%lld", (long long)r.addend);
}

/* ---- Lists ---- */

static void methods(const Object *o, const char *title, uint64_t field) {
    Ref r = ref(o, field);
    if (!r.address) return;
    uint32_t size = half(o, r.address), count = half(o, r.address + 4);
    printf("  %s entry %u\n", title, size);
    for (uint32_t i = 0; i < count; i++) {
        uint64_t m = r.address + 8 + (uint64_t)i * 24;
        printf("    ");
        print_text(o, m); printf(" "); print_text(o, m + 8); printf(" "); print_symbol(o, m + 16);
        printf("\n");
    }
}

static void properties(const Object *o, const char *title, uint64_t field) {
    Ref r = ref(o, field);
    if (!r.address) return;
    printf("  %s entry %u\n", title, half(o, r.address));
    for (uint32_t i = 0, n = half(o, r.address + 4); i < n; i++) {
        printf("    ");
        print_text(o, r.address + 8 + i * 16ull); printf(" "); print_text(o, r.address + 16 + i * 16ull);
        printf("\n");
    }
}

static void protocols(const Object *o, const char *title, uint64_t field) {
    Ref r = ref(o, field);
    if (!r.address) return;
    printf("  %s\n", title);
    uint64_t n = word(o, r.address);
    for (uint64_t i = 0; i < n; i++) { printf("    "); print_symbol(o, r.address + 8 + i * 8); printf("\n"); }
}

static void ivars(const Object *o, uint64_t field) {
    Ref r = ref(o, field);
    if (!r.address) return;
    printf("  ivars entry %u\n", half(o, r.address));
    for (uint32_t i = 0, n = half(o, r.address + 4); i < n; i++) {
        uint64_t v = r.address + 8 + i * 32ull;
        Ref offset = ref(o, v);
        printf("    ");
        print_text(o, v + 8); printf(" "); print_text(o, v + 16);
        printf(" align %d size %u ", (int)half(o, v + 24), half(o, v + 28));
        print_symbol(o, v);
        if (offset.address && !offset.addend) printf(" = %llu", (unsigned long long)word(o, offset.address));
        printf("\n");
    }
}

static void class_ro(const Object *o, const char *title, uint64_t field) {
    Ref r = ref(o, field);
    if (!r.address) { printf("  %s: elsewhere\n", title); return; }
    uint64_t swift = (uint64_t)r.addend & 3 & (r.symbol ? ~0ull : 0ull);
    uint64_t a = r.address & ~7ull;
    printf("  %s flags %u start %u size %u reserved %u name ", title, half(o, a), half(o, a + 4), half(o, a + 8),
           half(o, a + 12));
    print_text(o, a + 24);
    printf(" layout "); print_symbol(o, a + 16);
    printf(" weak "); print_symbol(o, a + 56);
    printf("%s\n", swift == 2 || (r.address & 7) == 2 ? " swift" : "");
    bool meta = half(o, a) & 1;
    methods(o, meta ? "class methods" : "methods", a + 32);
    protocols(o, meta ? "class protocols" : "protocols", a + 40);
    ivars(o, a + 48);
    properties(o, meta ? "class properties" : "properties", a + 64);
}

static void class_record(const Object *o, uint64_t a) {
    const char *name = name_at(o, a);
    printf("class %s\n", name ? name : "?");
    printf("  super "); print_symbol(o, a + 8);
    printf(" cache "); print_symbol(o, a + 16);
    printf("\n");
    class_ro(o, "data", a + 32);
    Ref meta = ref(o, a);
    if (!meta.address) { printf("  metaclass elsewhere\n"); return; }
    printf("  metaclass %s isa ", meta.symbol);
    print_symbol(o, meta.address);
    printf(" super "); print_symbol(o, meta.address + 8);
    printf("\n");
    class_ro(o, "metadata", meta.address + 32);
}

static void category_record(const Object *o, uint64_t a) {
    printf("category "); print_text(o, a);
    printf(" of "); print_symbol(o, a + 8);
    printf(" size %u\n", half(o, a + 56));
    methods(o, "methods", a + 16);
    methods(o, "class methods", a + 24);
    protocols(o, "protocols", a + 32);
    properties(o, "properties", a + 40);
    properties(o, "class properties", a + 48);
}

static uint32_t count_of(const Object *o, uint64_t field) {
    Ref r = ref(o, field);
    return r.address ? half(o, r.address + 4) : 0;
}

static void protocol_record(const Object *o, uint64_t a) {
    uint32_t size = half(o, a + 64);
    printf("protocol "); print_text(o, a + 8);
    printf(" isa "); print_symbol(o, a);
    printf(" size %u flags %u\n", size, half(o, a + 68));
    protocols(o, "protocols", a + 16);
    methods(o, "methods", a + 24);
    methods(o, "class methods", a + 32);
    methods(o, "optional methods", a + 40);
    methods(o, "optional class methods", a + 48);
    properties(o, "properties", a + 56);
    Ref types = size > 72 ? ref(o, a + 72) : (Ref){0};
    uint32_t n = count_of(o, a + 24) + count_of(o, a + 32) + count_of(o, a + 40) + count_of(o, a + 48);
    if (types.address) {
        printf("  extended types\n");
        for (uint32_t i = 0; i < n; i++) { printf("    "); print_text(o, types.address + i * 8ull); printf("\n"); }
    }
    if (size > 80) { printf("  swift name "); print_text(o, a + 80); printf("\n"); }
    if (size > 88) properties(o, "class properties", a + 88);
}

typedef void (*Visit)(const Object *o, uint64_t address);

static void each_listed(const Object *o, const char *section, Visit visit) {
    for (uint32_t i = 0; i < o->section_count; i++) {
        const struct section_64 *s = o->sections[i];
        if (strncmp(s->sectname, section, 16)) continue;
        for (uint64_t a = s->addr; a + 8 <= s->addr + s->size; a += 8) {
            Ref r = ref(o, a);
            if (r.address) visit(o, r.address);
            else printf("%s elsewhere %s\n", section, r.symbol ? r.symbol : "0");
        }
    }
}

static void print_refs(const Object *o, const char *section, bool text) {
    for (uint32_t i = 0; i < o->section_count; i++) {
        const struct section_64 *s = o->sections[i];
        if (strncmp(s->sectname, section, 16)) continue;
        for (uint64_t a = s->addr; a + 8 <= s->addr + s->size; a += 8) {
            printf("%s ", section);
            if (text) print_text(o, a); else print_symbol(o, a);
            printf("\n");
        }
    }
}

int main(int argc, char **argv) {
    if (argc < 2) die("usage: objc_list file.o [class|category|protocol|refs ...]");
    Object o;
    open_object(&o, argv[1]);
    for (int k = argc == 2 ? 1 : 2; k < (argc == 2 ? 2 : argc); k++) {
        const char *want = argc == 2 ? "all" : argv[k];
        bool all = !strcmp(want, "all");
        if (all || !strcmp(want, "class")) {
            each_listed(&o, "__objc_classlist", class_record);
            each_listed(&o, "__objc_nlclslist", class_record);
            print_refs(&o, "__objc_stublist", false);
        }
        if (all || !strcmp(want, "category")) {
            each_listed(&o, "__objc_catlist", category_record);
            each_listed(&o, "__objc_catlist2", category_record);
        }
        if (all || !strcmp(want, "protocol")) each_listed(&o, "__objc_protolist", protocol_record);
        if (all || !strcmp(want, "refs")) {
            print_refs(&o, "__objc_selrefs", true);
            print_refs(&o, "__objc_classrefs", false);
            print_refs(&o, "__objc_superrefs", false);
            print_refs(&o, "__objc_protorefs", false);
        }
    }
    free(o.bytes); free(o.relocs); free(o.sections);
    return 0;
}
