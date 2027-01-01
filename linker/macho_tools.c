#include "macho_tools.h"
#include "codesign.h"

#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct MtImage {
    MtBytes file;
    size_t commands_end, header_limit, symtab, dysymtab, uuid;
    size_t linkedit, signature; /* command offsets, zero when absent */
} MtImage;

static uint32_t mt_u32(const uint8_t *p) {
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 |
           (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static uint64_t mt_u64(const uint8_t *p) {
    return mt_u32(p) | (uint64_t)mt_u32(p + 4) << 32;
}

static void mt_put32(uint8_t *p, uint32_t value) {
    for (unsigned i = 0; i < 4; ++i) p[i] = (uint8_t)(value >> (i * 8));
}

static void mt_put64(uint8_t *p, uint64_t value) {
    mt_put32(p, (uint32_t)value);
    mt_put32(p + 4, (uint32_t)(value >> 32));
}

/* On success load commands, sections and symbol names are bounded. */
static MtStatus mt_read(MtBytes file, MtImage *image);

/* COMMANDS */

enum { mc_header = 32, mc_id = 0x0d, mc_uuid = 0x1b, mc_build = 0x32 };
static const uint32_t mc_rpath = UINT32_C(0x8000001c);

/* Keep source offsets and versions intact, including the extra flags in
 * newer dylib commands. A zero size marks a deleted command. */
typedef struct mc_command {
    const uint8_t *raw;
    const char *path;
    uint32_t tag, size, path_offset;
    bool changed, patch_build;
} mc_command;

static bool mc_dependency(uint32_t tag) {
    return tag == 0x0c || tag == UINT32_C(0x80000018) || tag == UINT32_C(0x8000001f) ||
           tag == 0x20 || tag == UINT32_C(0x80000023);
}

static bool mc_legacy(uint32_t tag) {
    return tag == 0x24 || tag == 0x25 || tag == 0x2f || tag == 0x30;
}

static MtStatus mc_collect(const MtImage *src, mc_command *commands, size_t count,
                           mc_command **build, bool *uuid, const MtOptions *opt) {
    size_t versions = 0;
    mc_command *matching = NULL;
    size_t pos = mc_header;
    bool id = false;
    for (size_t i = 0; i < count; ++i) {
        const uint8_t *p = src->file.data + pos;
        mc_command *c = commands + i;
        c->raw = p;
        c->tag = mt_u32(p);
        c->size = mt_u32(p + 4);
        if (c->tag == mc_id || mc_dependency(c->tag) || c->tag == mc_rpath) {
            uint32_t prefix = c->tag == mc_rpath ? 12 : 24;
            if (c->size < prefix) return MT_BAD_MACHO;
            c->path_offset = mt_u32(p + 8);
            if (c->path_offset < prefix || c->path_offset >= c->size) return MT_BAD_MACHO;
            c->path = (const char *)p + c->path_offset;
            if (!*c->path || !memchr(c->path, 0, c->size - c->path_offset)) return MT_BAD_MACHO;
            if (c->tag == mc_id) {
                if (id) return MT_BAD_MACHO;
                id = true;
            }
        } else if (c->tag == mc_uuid) {
            if (*uuid || c->size != 24) return MT_BAD_MACHO;
            *uuid = true;
        } else if (c->tag == mc_build || mc_legacy(c->tag)) {
            if (*build && ((*build)->tag != mc_build || c->tag != mc_build)) return MT_BAD_MACHO;
            ++versions;
            if (c->tag == mc_build) {
                if (opt->update_build && mt_u32(p + 8) == opt->platform) {
                    if (matching) return MT_DUPLICATE;
                    matching = c;
                }
            } else if (c->size != 16) return MT_BAD_MACHO;
            *build = c;
        }
        pos += c->size;
    }
    if (opt->update_build && versions > 1) {
        if (!matching) return MT_NOT_FOUND;
        *build = matching;
    }
    return MT_OK;
}

static MtStatus mc_edit(mc_command *commands, size_t *count, const MtEdit *edit) {
    MtEditKind kind = edit->kind;
    if ((unsigned)kind > MT_RPATH ||
        (kind != MT_ID && kind != MT_ADD_RPATH && (!edit->from || !*edit->from)) ||
        (kind != MT_DELETE_RPATH && (!edit->to || !*edit->to)))
        return MT_INVALID_ARGUMENT;
    bool found = false, duplicate = false;
    for (size_t i = 0; i < *count; ++i) {
        mc_command *c = commands + i;
        if (!c->size || !c->path) continue;
        if (kind == MT_ID) {
            if (c->tag != mc_id) continue;
        } else if (kind == MT_CHANGE) {
            if (!mc_dependency(c->tag) || strcmp(c->path, edit->from)) continue;
        } else {
            if (c->tag != mc_rpath) continue;
            if (kind == MT_ADD_RPATH || strcmp(c->path, edit->from)) {
                if (kind != MT_DELETE_RPATH && !strcmp(c->path, edit->to)) duplicate = true;
                continue;
            }
            if (found && kind == MT_RPATH) duplicate = true;
        }
        found = true;
        if (kind == MT_DELETE_RPATH) c->size = 0;
        else c->path = edit->to;
    }
    if (!found && kind != MT_ADD_RPATH) return MT_NOT_FOUND;
    if (duplicate) return MT_DUPLICATE;
    if (kind == MT_ADD_RPATH) {
        commands[(*count)++] = (mc_command){
            .tag = mc_rpath, .path = edit->to, .path_offset = 12, .size = 12
        };
    }
    return MT_OK;
}

/* Size the final command list once. A later deletion can make room for
 * an earlier insertion, and intermediate edits never touch the image. */
static MtStatus mc_write(const MtImage *src, const MtOptions *opt, mc_command *commands,
                         size_t count, uint8_t *dst) {
    size_t end = mc_header;
    uint32_t ncmds = 0;
    for (size_t i = 0; i < count; ++i) {
        mc_command *c = commands + i;
        if (!c->size) continue;
        if (c->path && (!c->raw || strcmp(c->path, (const char *)c->raw + c->path_offset))) {
            size_t len = strlen(c->path);
            if (len > UINT32_MAX - 8 || c->path_offset > UINT32_MAX - 8 - len)
                return MT_OVERFLOW;
            c->size = (uint32_t)((c->path_offset + len + 8) & ~(size_t)7);
            c->changed = true;
        }
        if (c->size > SIZE_MAX - end || c->size > UINT32_MAX - (end - mc_header))
            return MT_OVERFLOW;
        end += c->size;
        ++ncmds;
    }
    if (end > src->commands_end) {
        if (end > src->header_limit || end > src->file.size) return MT_NO_HEADER_SPACE;
        for (size_t i = src->commands_end; i < end; ++i)
            if (src->file.data[i]) return MT_NO_HEADER_SPACE;
    }
    size_t clear_end = end > src->commands_end ? end : src->commands_end;
    memset(dst + mc_header, 0, clear_end - mc_header);
    mt_put32(dst + 16, ncmds);
    mt_put32(dst + 20, (uint32_t)(end - mc_header));
    uint8_t *p = dst + mc_header;
    for (size_t i = 0; i < count; ++i) {
        const mc_command *c = commands + i;
        if (!c->size) continue;
        if (c->raw) memcpy(p, c->raw, c->changed ? c->path_offset : c->size);
        mt_put32(p, c->tag);
        mt_put32(p + 4, c->size);
        if (c->changed) {
            mt_put32(p + 8, c->path_offset);
            memcpy(p + c->path_offset, c->path, strlen(c->path) + 1);
        } else if (c->patch_build) {
            mt_put32(p + 8, opt->platform);
            mt_put32(p + 12, opt->minimum_os);
            mt_put32(p + 16, opt->sdk);
        }
        p += c->size;
    }
    return MT_OK;
}

static MtStatus mt_commands(const MtImage *src, const MtOptions *opt, uint8_t *dst) {
    if (opt->edit_count && !opt->edits) return MT_INVALID_ARGUMENT;
    if (opt->update_build && (!opt->platform || !opt->minimum_os ||
                             (opt->sdk && opt->sdk < opt->minimum_os)))
        return MT_INVALID_ARGUMENT;
    if (opt->edit_count > SIZE_MAX / sizeof(MtEdit)) return MT_OVERFLOW;
    size_t count = mt_u32(src->file.data + 16);
    size_t capacity = count + 2;
    for (size_t i = 0; i < opt->edit_count; ++i)
        if (opt->edits[i].kind == MT_ADD_RPATH) ++capacity;
    if (capacity > SIZE_MAX / sizeof(mc_command)) return MT_OVERFLOW;
    mc_command *commands = calloc(capacity, sizeof(*commands));
    if (!commands) return MT_NO_MEMORY;
    mc_command *build = NULL;
    bool uuid = false;
    MtStatus status = mc_collect(src, commands, count, &build, &uuid, opt);
    for (size_t i = 0; status == MT_OK && i < opt->edit_count; ++i)
        status = mc_edit(commands, &count, opt->edits + i);
    if (status == MT_OK) {
        if (opt->update_build && (!build || build->tag != mc_build)) {
            if (!build) build = commands + count++;
            *build = (mc_command){.tag = mc_build, .size = 24};
        }
        if (opt->update_build) build->patch_build = true;
        if (opt->update_uuid && !uuid)
            commands[count++] = (mc_command){.tag = mc_uuid, .size = 24};
        status = mc_write(src, opt, commands, count, dst);
    }
    free(commands);
    return status;
}

/* MAPS */

typedef struct mm_text {
    char *data;
    size_t len, cap;
    MtStatus status;
} mm_text;

static void mm_printf(mm_text *t, const char *format, ...) {
    while (t->status == MT_OK) {
        size_t left = t->cap - t->len;
        va_list args;
        va_start(args, format);
        int n = vsnprintf(left ? t->data + t->len : NULL, left, format, args);
        va_end(args);
        if (n < 0 || (size_t)n >= SIZE_MAX - t->len) { t->status = MT_OVERFLOW; break; }
        if ((size_t)n < left) { t->len += (size_t)n; break; }
        size_t need = t->len + (size_t)n + 1;
        size_t cap = t->cap ? t->cap : 1024;
        while (cap < need) cap = cap > SIZE_MAX / 2 ? need : 2 * cap;
        char *p = realloc(t->data, cap);
        if (!p) { t->status = MT_NO_MEMORY; break; }
        t->data = p;
        t->cap = cap;
    }
}

static bool mm_name(const char *s) {
    if (!s || !*s) return false;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        if (*p < 32 || *p == 127 || (*p == 0xc2 && p[1] == 0x85) ||
            (*p == 0xe2 && p[1] == 0x80 && (p[2] == 0xa8 || p[2] == 0xa9))) return false;
    }
    return true;
}

/* An original ordinal resolves equal addresses without relying on qsort
 * stability. Group by section only while inferring linked symbol extents. */
typedef struct mm_order {
    uint64_t address;
    size_t ordinal;
    unsigned section;
} mm_order;

static int mm_compare(const void *a, const void *b) {
    const mm_order *x = a, *y = b;
    if (x->section != y->section) return x->section < y->section ? -1 : 1;
    if (x->address != y->address) return x->address < y->address ? -1 : 1;
    return (x->ordinal > y->ordinal) - (x->ordinal < y->ordinal);
}

static MtStatus mm_validate(const MtLinkMap *m) {
    if (!m || !mm_name(m->path) || !mm_name(m->architecture) ||
        (m->object_count && !m->objects) || (m->section_count && !m->sections) ||
        (m->symbol_count && !m->symbols)) return MT_INVALID_ARGUMENT;
    if (m->object_count > SIZE_MAX / sizeof(*m->objects) ||
        m->section_count > SIZE_MAX / sizeof(*m->sections) ||
        m->symbol_count > SIZE_MAX / sizeof(*m->symbols)) return MT_OVERFLOW;
    for (size_t i = 0; i < m->object_count; i++)
        if (!mm_name(m->objects[i])) return MT_INVALID_ARGUMENT;
    for (size_t i = 0; i < m->section_count; i++) {
        const MtSection *s = &m->sections[i];
        if (!mm_name(s->segment) || !mm_name(s->section)) return MT_INVALID_ARGUMENT;
        if (s->size > UINT64_MAX - s->address) return MT_OVERFLOW;
    }
    for (size_t i = 0; i < m->symbol_count; i++) {
        const MtSymbol *s = &m->symbols[i];
        if (!mm_name(s->name) || s->object >= m->object_count) return MT_INVALID_ARGUMENT;
        if (!s->dead && s->size > UINT64_MAX - s->address) return MT_OVERFLOW;
    }
    return MT_OK;
}

MtStatus mt_link_map(const MtLinkMap *m, char **out, size_t *size) {
    if (out) *out = NULL;
    if (size) *size = 0;
    if (!out || !size) return MT_INVALID_ARGUMENT;
    MtStatus status = mm_validate(m);
    if (status != MT_OK) return status;
    size_t n = m->section_count > m->symbol_count ? m->section_count : m->symbol_count;
    mm_order *order = n ? malloc(n * sizeof(*order)) : NULL;
    if (n && !order) return MT_NO_MEMORY;
    mm_text t = {0};
    mm_printf(&t, "# Path: %s\n# Arch: %s\n# Object files:\n", m->path, m->architecture);
    for (size_t i = 0; i < m->object_count; i++)
        mm_printf(&t, "[%3zu] %s\n", i, m->objects[i]);
    mm_printf(&t, "# Sections:\n# Address\tSize    \tSegment\tSection\n");
    for (size_t i = 0; i < m->section_count; i++)
        order[i] = (mm_order){m->sections[i].address, i, 0};
    if (m->section_count > 1) qsort(order, m->section_count, sizeof(*order), mm_compare);
    for (size_t i = 0; i < m->section_count; i++) {
        const MtSection *s = &m->sections[order[i].ordinal];
        mm_printf(&t, "0x%08" PRIX64 "\t0x%08" PRIX64 "\t%s\t%s\n",
                  s->address, s->size, s->segment, s->section);
    }
    mm_printf(&t, "# Symbols:\n# Address\tSize    \tFile  Name\n");
    for (size_t i = 0; i < m->symbol_count; i++)
        order[i] = (mm_order){m->symbols[i].address, i, 0};
    if (m->symbol_count > 1) qsort(order, m->symbol_count, sizeof(*order), mm_compare);
    bool dead = false;
    for (size_t i = 0; i < m->symbol_count; i++) {
        const MtSymbol *s = &m->symbols[order[i].ordinal];
        if (s->dead) { dead = true; continue; }
        mm_printf(&t, "0x%08" PRIX64 "\t0x%08" PRIX64 "\t[%3zu] %s\n",
                  s->address, s->size, s->object, s->name);
    }
    if (dead) {
        mm_printf(&t, "\n# Dead Stripped Symbols:\n#        \tSize    \tFile  Name\n");
        for (size_t i = 0; i < m->symbol_count; i++) {
            const MtSymbol *s = &m->symbols[order[i].ordinal];
            if (s->dead)
                mm_printf(&t, "<<dead>>\t0x%08" PRIX64 "\t[%3zu] %s\n", s->size,
                          s->object, s->name);
        }
    }
    free(order);
    if (t.status != MT_OK) { free(t.data); return t.status; }
    *out = t.data;
    *size = t.len;
    return MT_OK;
}

/* A final image has neither dead atoms nor their input sizes. Give aliases
 * the same range, ending at the next distinct address in their section.
 * Linker-defined labels outside that section have no inferable extent. */
static void mm_sizes(MtSymbol *symbols, mm_order *order, size_t count,
                     const MtSection *sections) {
    if (count > 1) qsort(order, count, sizeof(*order), mm_compare);
    for (size_t i = 0; i < count;) {
        unsigned section = order[i].section;
        uint64_t addr = order[i].address;
        const MtSection *s = &sections[section - 1];
        uint64_t end = s->address + s->size;
        size_t j = i + 1;
        while (j < count && order[j].section == section && order[j].address == addr) j++;
        if (j < count && order[j].section == section && order[j].address < end)
            end = order[j].address;
        uint64_t size = addr >= s->address && addr < end ? end - addr : 0;
        while (i < j) symbols[order[i++].ordinal].size = size;
    }
}

typedef struct mm_origin {
    const char *name;
    uint64_t address;
    size_t object;
} mm_origin;

static int mm_origin_cmp(const void *a, const void *b) {
    const mm_origin *x = a, *y = b;
    int cmp = strcmp(x->name, y->name);
    if (cmp) return cmp;
    return (x->address > y->address) - (x->address < y->address);
}

enum {
    mm_so = 0x64, mm_oso = 0x66, mm_gsym = 0x20, mm_fun = 0x24,
    mm_stsym = 0x26, mm_lcsym = 0x28, mm_sect = 0x0e
};

static bool mm_debug_name(unsigned type) {
    return type == mm_fun || type == mm_stsym || type == mm_lcsym || type == mm_gsym;
}

typedef struct mm_names {
    char segment[17], section[17];
    const uint8_t *indices, *literals;
    size_t count;
    uint32_t stride;
    const char *suffix;
} mm_names;

/* mt_read bounds the entire indirect table. Each section supplies its own
 * starting index and either a fixed pointer width or a stub instruction size. */
static MtStatus mm_slots(const MtImage *im, const uint8_t *p, mm_names *meta, size_t *extra) {
    uint64_t len = mt_u64(p + 40);
    if (!len) return MT_OK;
    unsigned kind = p[64];
    if (kind == 2 && !mt_u32(p + 52)) {
        /* A byte-aligned C string section has no inter-atom padding. */
        meta->literals = im->file.data + mt_u32(p + 48);
        for (size_t i = 0; i < len; ++i)
            if (!meta->literals[i]) ++meta->count;
    } else if (!kind && !strcmp(meta->section, "__unwind_info")) {
        meta->count = 1;
    } else {
        if (!im->dysymtab || (kind != 6 && kind != 7 && kind != 8 &&
                             kind != 0x10 && kind != 0x14)) return MT_OK;
        const uint8_t *cmd = im->file.data + im->dysymtab;
        size_t total = mt_u32(cmd + 60), first = mt_u32(p + 68);
        if (!total) return MT_OK;
        meta->stride = kind == 8 ? mt_u32(p + 72) : 8;
        if (!meta->stride || len % meta->stride) return MT_BAD_MACHO;
        if (first > total || len / meta->stride > total - first) return MT_BAD_SYMBOLS;
        meta->count = (size_t)(len / meta->stride);
        meta->indices = im->file.data + mt_u32(cmd + 56) + 4 * first;
        meta->suffix = kind == 8 ? ".stub" : ".got";
    }
    if (meta->count > im->file.size - *extra) return MT_BAD_MACHO;
    *extra += meta->count;
    return MT_OK;
}

static char *mm_literal(const uint8_t *bytes, size_t count) {
    static const char prefix[] = "literal string: ", hex[] = "0123456789ABCDEF";
    if (count > (SIZE_MAX - sizeof(prefix)) / 4) return NULL;
    char *label = malloc(sizeof(prefix) + 4 * count);
    if (!label) return NULL;
    memcpy(label, prefix, sizeof(prefix) - 1);
    char *to = label + sizeof(prefix) - 1;
    for (size_t i = 0; i < count; ++i) {
        unsigned c = bytes[i];
        if (c == '\r' || c == '\n' || c == '\t' || c == '"') {
            *to++ = '\\';
            *to++ = c == '\r' ? 'r' : c == '\n' ? 'n' : c == '\t' ? 't' : '"';
        } else if (c < 32 || c == 127 ||
                   (c == 0xc2 && i + 1 < count && bytes[i + 1] == 0x85) ||
                   (c == 0xe2 && i + 2 < count && bytes[i + 1] == 0x80 &&
                    (bytes[i + 2] == 0xa8 || bytes[i + 2] == 0xa9))) {
            *to++ = '\\';
            *to++ = 'x';
            *to++ = hex[c >> 4];
            *to++ = hex[c & 15];
        } else *to++ = (char)c;
    }
    *to = 0;
    return label;
}

static MtStatus mm_labels(const MtLinkMap *map, const mm_names *meta, const uint8_t *entries,
                          size_t n, const char *strings, MtSymbol *symbols, size_t *used) {
    for (size_t i = 0; i < map->section_count; i++) {
        const MtSection *s = &map->sections[i];
        const mm_names *m = &meta[i];
        size_t start = 0;
        for (size_t j = 0; j < m->count; j++) {
            const char *name = "compact unwind info", *suffix = "";
            uint64_t addr = s->address, size = s->size;
            if (m->literals) {
                const uint8_t *p = m->literals + start;
                size_t nbytes = strlen((const char *)p);
                char *label = mm_literal(p, nbytes);
                if (!label) return MT_NO_MEMORY;
                symbols[(*used)++] = (MtSymbol){label, addr + start, nbytes + 1, 0, false};
                start += nbytes + 1;
                continue;
            }
            if (m->indices) {
                uint32_t id = mt_u32(m->indices + 4 * j);
                /* Local and absolute markers do not reference a name. */
                if (id == 0x80000000u || id == 0x40000000u || id == 0xc0000000u) continue;
                if (id >= n) return MT_BAD_SYMBOLS;
                const uint8_t *sym = entries + 16 * (size_t)id;
                uint32_t off = mt_u32(sym);
                if (!off || !strings[off] || (sym[4] & 0xe0)) continue;
                name = strings + off;
                if (!mm_name(name)) return MT_BAD_SYMBOLS;
                suffix = m->suffix;
                size = m->stride;
                addr += j * size;
            }
            size_t a = strlen(name), b = strlen(suffix) + 1;
            if (a > SIZE_MAX - b) return MT_OVERFLOW;
            char *label = malloc(a + b);
            if (!label) return MT_NO_MEMORY;
            memcpy(label, name, a);
            memcpy(label + a, suffix, b);
            symbols[(*used)++] = (MtSymbol){label, addr, size, 0, false};
        }
    }
    return MT_OK;
}

/* Exported nlist entries often follow all the N_OSO scopes. Match them
 * back to debug names when possible, otherwise keep the supplied image path. */
static MtStatus mm_symbols(const MtImage *image, MtLinkMap *map, const mm_names *meta,
                           size_t extra, char **out, size_t *size) {
    const uint8_t *base = image->file.data;
    const uint8_t *cmd = base + image->symtab;
    size_t n = image->symtab ? mt_u32(cmd + 12) : 0;
    const uint8_t *entries = n ? base + mt_u32(cmd + 8) : NULL;
    const char *strings = n ? (const char *)(base + mt_u32(cmd + 16)) : NULL;
    size_t ns = 0, no = 0, nd = 0;
    for (size_t i = 0; i < n; i++) {
        unsigned type = entries[16 * i + 4];
        if (type == mm_oso) no++;
        else if (mm_debug_name(type)) nd++;
        else if ((type & 0xee) == mm_sect) ns++; /* reject STAB, ignore PEXT and EXT */
    }
    if (extra > SIZE_MAX - ns || ns + extra > SIZE_MAX / sizeof(MtSymbol) ||
        ns > SIZE_MAX / sizeof(mm_order) ||
        nd > SIZE_MAX / sizeof(mm_origin) || no > SIZE_MAX / sizeof(char *) - 2)
        return MT_OVERFLOW;
    size_t capacity = ns + extra, labels = 0;
    MtSymbol *symbols = capacity ? malloc(capacity * sizeof(*symbols)) : NULL;
    mm_order *order = ns ? malloc(ns * sizeof(*order)) : NULL;
    mm_origin *debug = nd ? malloc(nd * sizeof(*debug)) : NULL;
    const char **objects = malloc((no + 2) * sizeof(*objects));
    MtStatus status = MT_NO_MEMORY;
    if (!objects || (nd && !debug) || (capacity && !symbols) || (ns && !order)) goto done;
    objects[0] = "linker synthesized";
    no = 1;
    ns = nd = 0;
    size_t current = 0;
    status = MT_BAD_SYMBOLS;
    for (size_t i = 0; i < n; i++) {
        const uint8_t *p = entries + 16 * i;
        unsigned type = p[4], section = p[5];
        uint32_t strx = mt_u32(p);
        const char *name = strx ? strings + strx : "";
        uint64_t addr = mt_u64(p + 8);
        if (type == mm_so || type == mm_oso) {
            current = 0;
            if (type == mm_oso && *name) {
                if (!mm_name(name)) goto done;
                current = no;
                objects[no++] = name;
            }
        } else if (current && *name && mm_debug_name(type)) {
            debug[nd++] = (mm_origin){name, addr, current};
        } else if ((type & 0xee) == mm_sect && *name) {
            if (!section || section > map->section_count || !mm_name(name)) goto done;
            order[ns] = (mm_order){addr, ns, section};
            symbols[ns++] = (MtSymbol){name, addr, 0, current, false};
        }
    }
    if (nd > 1) qsort(debug, nd, sizeof(*debug), mm_origin_cmp);
    size_t fallback = 0;
    for (size_t i = 0; i < ns; i++) {
        MtSymbol *s = &symbols[i];
        if (!strcmp(s->name, "__mh_execute_header")) { s->object = 0; continue; }
        if (s->object) continue;
        if (nd) {
            mm_origin key = {s->name, s->address, 0};
            const mm_origin *found = bsearch(&key, debug, nd, sizeof(*debug), mm_origin_cmp);
            if (!found && key.address) {
                key.address = 0;
                found = bsearch(&key, debug, nd, sizeof(*debug), mm_origin_cmp);
            }
            if (found) { s->object = found->object; continue; }
        }
        if (!fallback) { fallback = no; objects[no++] = map->path; }
        s->object = fallback;
    }
    if (no == 1) objects[no++] = map->path;
    mm_sizes(symbols, order, ns, map->sections);
    free(order);
    order = NULL;
    free(debug);
    debug = NULL;
    if (extra) {
        status = mm_labels(map, meta, entries, n, strings, symbols + ns, &labels);
        if (status != MT_OK) goto done;
    }
    map->objects = objects;
    map->object_count = no;
    map->symbols = symbols;
    map->symbol_count = ns + labels;
    status = mt_link_map(map, out, size);
done:
    for (size_t i = 0; i < labels; i++) free((void *)symbols[ns + i].name);
    free(objects);
    free(debug);
    free(order);
    free(symbols);
    return status;
}

MtStatus mt_image_map(MtBytes file, const char *path, char **out, size_t *size) {
    if (out) *out = NULL;
    if (size) *size = 0;
    if (!out || !size || !mm_name(path)) return MT_INVALID_ARGUMENT;
    MtImage image;
    MtStatus status = mt_read(file, &image);
    if (status != MT_OK) return status;
    const uint8_t *base = file.data;
    size_t n = 0;
    for (size_t pos = 32; pos < image.commands_end; pos += mt_u32(base + pos + 4))
        if (mt_u32(base + pos) == 0x19) n += mt_u32(base + pos + 64);
    /* Each section occupies 80 validated input bytes. Names can fill all
     * 16 bytes, so keep separate NUL-terminated copies for presentation. */
    MtSection *sections = n ? malloc(n * sizeof(*sections)) : NULL;
    mm_names *names = n ? calloc(n, sizeof(*names)) : NULL;
    if (n && (!sections || !names)) { status = MT_NO_MEMORY; goto done; }
    size_t idx = 0, extra = 0;
    for (size_t pos = 32; pos < image.commands_end; pos += mt_u32(base + pos + 4)) {
        if (mt_u32(base + pos) != 0x19) continue;
        uint32_t count = mt_u32(base + pos + 64);
        const uint8_t *p = base + pos + 72;
        for (uint32_t j = 0; j < count; j++, p += 80, idx++) {
            memcpy(names[idx].section, p, 16);
            memcpy(names[idx].segment, p + 16, 16);
            uint64_t addr = mt_u64(p + 32), len = mt_u64(p + 40);
            if (!mm_name(names[idx].section) || !mm_name(names[idx].segment) ||
                len > UINT64_MAX - addr) { status = MT_BAD_MACHO; goto done; }
            status = mm_slots(&image, p, &names[idx], &extra);
            if (status != MT_OK) goto done;
            sections[idx] = (MtSection){names[idx].segment, names[idx].section, addr, len};
        }
    }
    MtLinkMap map = {
        .path = path,
        .architecture = (mt_u32(base + 8) & 0xffffff) == 2 ? "arm64e" : "arm64",
        .sections = sections,
        .section_count = n
    };
    status = mm_symbols(&image, &map, names, extra, out, size);
done:
    free(names);
    free(sections);
    return status;
}

/* LIVENESS */

MtStatus mt_dead_strip(const bool *roots, size_t count, const MtEdge *edges,
                       size_t edge_count, bool *live) {
    if ((count && (!roots || !live)) || (edge_count && (!edges || !count)))
        return MT_INVALID_ARGUMENT;
    if (!count) return MT_OK;
    if (count > PTRDIFF_MAX / sizeof(*live) || edge_count > PTRDIFF_MAX / sizeof(*edges))
        return MT_OVERFLOW;
    if (!edge_count) {
        memmove(live, roots, count * sizeof(*live));
        return MT_OK;
    }

    /* Store each atom's outgoing references in one contiguous range. The
     * insertion cursors become the traversal queue once the ranges are full. */
    size_t limit = PTRDIFF_MAX / sizeof(size_t);
    if (count > (limit - edge_count - 1) / 2) return MT_OVERFLOW;
    for (size_t i = 0; i < edge_count; ++i)
        if (edges[i].from >= count || edges[i].to >= count) return MT_INVALID_ARGUMENT;
    size_t *begin = calloc(2 * count + 1 + edge_count, sizeof(*begin));
    if (!begin) return MT_NO_MEMORY;
    size_t *targets = begin + count + 1, *queue = targets + edge_count;
    for (size_t i = 0; i < edge_count; ++i) ++begin[edges[i].from + 1];
    for (size_t i = 0; i < count; ++i) begin[i + 1] += begin[i];
    memcpy(queue, begin, count * sizeof(*queue));
    for (size_t i = 0; i < edge_count; ++i)
        targets[queue[edges[i].from]++] = edges[i].to;

    memmove(live, roots, count * sizeof(*live));
    size_t tail = 0;
    for (size_t i = 0; i < count; ++i)
        if (live[i]) queue[tail++] = i;
    for (size_t head = 0; head < tail; ++head) {
        size_t atom = queue[head];
        for (size_t j = begin[atom]; j < begin[atom + 1]; ++j) {
            size_t target = targets[j];
            if (live[target]) continue;
            live[target] = true;
            queue[tail++] = target;
        }
    }
    free(begin);
    return MT_OK;
}

MtStatus mt_compact_atoms(const MtAtom *atoms, size_t count, const MtEdge *edges,
                          size_t edge_count, size_t *offsets, uint8_t **out, size_t *size) {
    if (out) *out = NULL;
    if (size) *size = 0;
    if (!out || !size || (count && (!atoms || !offsets)) || (edge_count && (!edges || !count)))
        return MT_INVALID_ARGUMENT;
    if (!count) return MT_OK;
    if (count > PTRDIFF_MAX / sizeof(*atoms) || edge_count > PTRDIFF_MAX / sizeof(*edges))
        return MT_OVERFLOW;
    bool *live = malloc(count * sizeof(*live));
    if (!live) return MT_NO_MEMORY;
    for (size_t i = 0; i < count; ++i) {
        if ((atoms[i].bytes.size && !atoms[i].bytes.data) ||
            atoms[i].align_log2 >= sizeof(size_t) * 8) {
            free(live);
            return MT_INVALID_ARGUMENT;
        }
        live[i] = atoms[i].root;
    }
    MtStatus status = mt_dead_strip(live, count, edges, edge_count, live);
    if (status != MT_OK) {
        free(live);
        return status;
    }

    /* Delay publishing offsets until every input byte has been copied. */
    size_t *layout = malloc(count * sizeof(*layout));
    if (!layout) {
        free(live);
        return MT_NO_MEMORY;
    }
    size_t total = 0;
    for (size_t i = 0; i < count; ++i) {
        if (!live[i]) {
            layout[i] = SIZE_MAX;
            continue;
        }
        size_t mask = ((size_t)1 << atoms[i].align_log2) - 1;
        if (total > SIZE_MAX - mask) {
            status = MT_OVERFLOW;
            break;
        }
        size_t start = (total + mask) & ~mask;
        if (start > PTRDIFF_MAX || atoms[i].bytes.size > PTRDIFF_MAX - start) {
            status = MT_OVERFLOW;
            break;
        }
        layout[i] = start;
        total = start + atoms[i].bytes.size;
    }
    free(live);
    if (status == MT_OK) {
        uint8_t *image = total ? calloc(1, total) : NULL;
        if (total && !image) status = MT_NO_MEMORY;
        else {
            for (size_t i = 0; i < count; ++i) {
                if (layout[i] == SIZE_MAX || !atoms[i].bytes.size) continue;
                memcpy(image + layout[i], atoms[i].bytes.data, atoms[i].bytes.size);
            }
            memcpy(offsets, layout, count * sizeof(*layout));
            *out = image;
            *size = total;
        }
    }
    free(layout);
    return status;
}

/* STRUCTURE */

const char *mt_status_string(MtStatus status) {
    switch (status) {
    case MT_OK: return "success";
    case MT_INVALID_ARGUMENT: return "invalid argument";
    case MT_NO_MEMORY: return "allocation failed";
    case MT_OVERFLOW: return "size or offset overflow";
    case MT_BAD_MACHO: return "malformed Mach-O image";
    case MT_UNSUPPORTED: return "unsupported image or load command";
    case MT_NO_HEADER_SPACE: return "insufficient load command padding";
    case MT_NOT_FOUND: return "load command not found";
    case MT_DUPLICATE: return "duplicate load command";
    case MT_BAD_SYMBOLS: return "malformed symbol or string table";
    case MT_BAD_SIGNATURE: return "cannot verify or refresh ad hoc signature";
    }
    return "unknown rewrite error";
}

static bool mt_zerofill(const uint8_t *section) {
    unsigned kind = section[64];
    return kind == 1 || kind == 0x0c || kind == 0x12;
}

static bool mt_range(size_t end, size_t off, size_t count, size_t stride) {
    return off <= end && count <= (end - off) / stride;
}

static void mt_limit(MtImage *image, size_t off) {
    if (off < image->header_limit) image->header_limit = off;
}

static bool mt_save(size_t *field, size_t off, size_t actual, size_t expected) {
    if (*field || actual != expected) return false;
    *field = off;
    return true;
}

static bool mt_segment(MtImage *im, size_t pos, size_t length, size_t *end, bool *text) {
    const uint8_t *seg = im->file.data + pos;
    if (length < 72 || (length - 72) % 80 || mt_u32(seg + 64) != (length - 72) / 80 ||
        im->linkedit) return false;
    uint64_t addr = mt_u64(seg + 24), vm = mt_u64(seg + 32);
    uint64_t off = mt_u64(seg + 40), size = mt_u64(seg + 48);
    if (off > im->file.size || size > im->file.size - off ||
        size > vm || vm > UINT64_MAX - addr) return false;
    bool is_text = !strncmp((const char *)seg + 8, "__TEXT", 16);
    bool is_link = !strncmp((const char *)seg + 8, "__LINKEDIT", 16);
    if (size || is_link) {
        if (off < *end || ((!is_text || off) && off < im->commands_end)) return false;
        *end = (size_t)(off + size);
        if (off) mt_limit(im, (size_t)off);
    }
    if (is_link) {
        if (length != 72 || *end != im->file.size) return false;
        im->linkedit = pos;
    }
    if (is_text) {
        if (*text || off || size < im->commands_end) return false;
        *text = true;
        mt_limit(im, (size_t)size);
    }
    for (size_t i = 72; i < length; i += 80) {
        const uint8_t *s = seg + i;
        uint64_t a = mt_u64(s + 32), n = mt_u64(s + 40);
        size_t begin = mt_u32(s + 48);
        if (n && (n > vm || a < addr || a - addr > vm - n)) return false;
        if (!n || mt_zerofill(s)) continue;
        if (begin < im->commands_end || begin < off ||
            begin - off > size || n > size - (begin - off)) return false;
        mt_limit(im, begin);
    }
    return true;
}

static size_t mt_symbol_count(const MtImage *im) {
    return im->symtab ? mt_u32(im->file.data + im->symtab + 12) : 0;
}

static size_t mt_code_limit(const MtImage *im) {
    return im->signature ? mt_u32(im->file.data + im->signature + 8) : im->file.size;
}

static bool mt_overlap(size_t a, size_t n, size_t b, size_t m) {
    return n && m && (a < b ? b - a < n : a - b < m);
}

/* Symbol records, string data, and the indirect table are the only variable
 * length areas moved by stripping. Other link-edit payloads stay in place. */
typedef struct MtTables {
    size_t start, limit, symbols, count, strings, length, indirect, indices, other_end;
} MtTables;

static bool mt_payload(MtTables *t, size_t off, size_t count, size_t stride) {
    if (!count) return true;
    if (off < t->start || !mt_range(t->limit, off, count, stride)) return false;
    size_t n = count * stride;
    if (mt_overlap(off, n, t->symbols, 16 * t->count) ||
        mt_overlap(off, n, t->strings, t->length) ||
        mt_overlap(off, n, t->indirect, 4 * t->indices)) return false;
    if (off + n > t->other_end) t->other_end = off + n;
    return true;
}

static bool mt_pair(MtTables *t, const uint8_t *p, size_t stride) {
    return mt_payload(t, mt_u32(p), mt_u32(p + 4), stride);
}

static MtStatus mt_tables(const MtImage *im, MtTables *t) {
    const uint8_t *data = im->file.data;
    *t = (MtTables){.start = (size_t)mt_u64(data + im->linkedit + 40),
                    .limit = mt_code_limit(im)};
    if (t->start > t->limit) return MT_BAD_MACHO;
    if (im->symtab) {
        const uint8_t *s = data + im->symtab;
        t->symbols = mt_u32(s + 8);
        t->count = mt_u32(s + 12);
        t->strings = mt_u32(s + 16);
        t->length = mt_u32(s + 20);
        if ((t->count && t->symbols < t->start) || (t->length && t->strings < t->start) ||
            !mt_range(t->limit, t->symbols, t->count, 16) ||
            !mt_range(t->limit, t->strings, t->length, 1) ||
            mt_overlap(t->symbols, 16 * t->count, t->strings, t->length)) return MT_BAD_SYMBOLS;
        /* All nonzero indices before the last NUL have a terminator,
         * even when many nlist records point into the same long name. */
        size_t end = t->length;
        while (end && data[t->strings + end - 1]) --end;
        if (!end) end = 1; /* zero represents an unnamed symbol */
        for (size_t i = 0; i < t->count; ++i) {
            const uint8_t *sym = data + t->symbols + 16 * i;
            if (mt_u32(sym) >= end ||
                ((sym[4] & 0xee) == 0x0a && mt_u64(sym + 8) >= end))
                return MT_BAD_SYMBOLS;
        }
    }
    if (im->dysymtab) {
        const uint8_t *d = data + im->dysymtab;
        size_t next = 0;
        for (size_t i = 8; i < 32; i += 8) {
            size_t first = mt_u32(d + i), n = mt_u32(d + i + 4);
            if ((n && first != next) || n > t->count - next) return MT_BAD_SYMBOLS;
            next += n;
        }
        if (next != t->count) return MT_BAD_SYMBOLS;
        t->indirect = mt_u32(d + 56);
        t->indices = mt_u32(d + 60);
        if ((t->indices && t->indirect < t->start) ||
            !mt_range(t->limit, t->indirect, t->indices, 4) ||
            mt_overlap(t->indirect, t->indices * 4, t->symbols, 16 * t->count) ||
            mt_overlap(t->indirect, t->indices * 4, t->strings, t->length)) return MT_BAD_SYMBOLS;
        for (size_t i = 0; i < t->indices; ++i) {
            uint32_t symbol = mt_u32(data + t->indirect + 4 * i);
            if (!(symbol & UINT32_C(0xc0000000)) && symbol >= t->count) return MT_BAD_SYMBOLS;
        }
        if (!mt_pair(t, d + 32, 8) || !mt_pair(t, d + 40, 56) ||
            !mt_pair(t, d + 48, 4) || !mt_pair(t, d + 64, 8) || !mt_pair(t, d + 72, 8))
            return MT_BAD_SYMBOLS;
    }
    for (size_t pos = 32; pos < im->commands_end; pos += mt_u32(data + pos + 4)) {
        const uint8_t *cmd = data + pos;
        size_t n = mt_u32(cmd + 4);
        switch (mt_u32(cmd)) {
        case 0x19:
            for (size_t j = 72; j < n; j += 80)
                if (!mt_pair(t, cmd + j + 56, 8)) return MT_BAD_MACHO;
            break;
        case 0x22: case UINT32_C(0x80000022):
            if (n != 48) return MT_BAD_MACHO;
            for (size_t j = 8; j < n; j += 8)
                if (!mt_pair(t, cmd + j, 1)) return MT_BAD_MACHO;
            break;
        case 0x16:
            if (n != 16 || !mt_pair(t, cmd + 8, 4)) return MT_BAD_MACHO;
            break;
        case 0x03: case 0x1e: case 0x26: case 0x29: case 0x2b: case 0x2e:
        case UINT32_C(0x80000033): case UINT32_C(0x80000034):
        case 0x36: case 0x37: case 0x38:
            if (n != 16 || !mt_pair(t, cmd + 8, 1)) return MT_BAD_MACHO;
            break;
        }
    }
    return MT_OK;
}


static MtStatus mt_read(MtBytes file, MtImage *im) {
    if (!file.data) return MT_INVALID_ARGUMENT;
    if (file.size > UINT32_MAX) return MT_OVERFLOW;
    const uint8_t *data = file.data;
    if (file.size < 32 || mt_u32(data) != UINT32_C(0xfeedfacf)) return MT_BAD_MACHO;
    uint32_t kind = mt_u32(data + 12);
    if (mt_u32(data + 4) != 0x0100000c || (kind != 2 && kind != 6 && kind != 8))
        return MT_UNSUPPORTED;
    size_t count = mt_u32(data + 16), bytes = mt_u32(data + 20);
    if (bytes > file.size - 32 || count > bytes / 8) return MT_BAD_MACHO;
    *im = (MtImage){.file = file, .commands_end = 32 + bytes, .header_limit = file.size};
    size_t pos = 32, end = 0;
    bool text = false;
    for (size_t i = 0; i < count; ++i) {
        const uint8_t *p = data + pos;
        if (im->commands_end - pos < 8) return MT_BAD_MACHO;
        size_t n = mt_u32(p + 4);
        if (n < 8 || (n & 7) || n > im->commands_end - pos) return MT_BAD_MACHO;
        switch (mt_u32(p)) {
        case 0x19:
            if (!mt_segment(im, pos, n, &end, &text)) return MT_BAD_MACHO;
            break;
        case 2:
            if (!mt_save(&im->symtab, pos, n, 24)) return MT_BAD_MACHO;
            break;
        case 0x0b:
            if (!mt_save(&im->dysymtab, pos, n, 80)) return MT_BAD_MACHO;
            break;
        case mc_uuid:
            if (!mt_save(&im->uuid, pos, n, 24)) return MT_BAD_MACHO;
            break;
        case mc_build:
            if (n < 24 || mt_u32(p + 20) != (n - 24) / 8) return MT_BAD_MACHO;
            break;
        case 0x1d:
            if (!mt_save(&im->signature, pos, n, 16) || !mt_u32(p + 12) ||
                (uint64_t)mt_u32(p + 8) + mt_u32(p + 12) != file.size)
                return MT_BAD_MACHO;
            break;
        case UINT32_C(0x80000028):
            if (n != 24 || mt_u64(p + 8) < im->commands_end || mt_u64(p + 8) >= file.size)
                return MT_BAD_MACHO;
            mt_limit(im, (size_t)mt_u64(p + 8));
            break;
        case 0x21: case 0x2c:
            if (n != 24) return MT_BAD_MACHO;
            if (mt_u32(p + 16)) return MT_UNSUPPORTED;
            break;
        case 0x31: /* LC_NOTE may point to arbitrary file contents. */
        case UINT32_C(0x80000035):
            return MT_UNSUPPORTED;
        }
        pos += n;
    }
    if (!im->linkedit || !text || pos != im->commands_end ||
        im->header_limit < im->commands_end) return MT_BAD_MACHO;
    MtTables tables;
    return mt_tables(im, &tables);
}

static MtStatus mt_section_bytes(const MtImage *im, uint8_t *dst, size_t *total) {
    const uint8_t *data = im->file.data;
    size_t used = 0;
    for (size_t pos = 32; pos < im->commands_end; pos += mt_u32(data + pos + 4)) {
        const uint8_t *cmd = data + pos;
        if (mt_u32(cmd) != 0x19 || !strncmp((const char *)cmd + 8, "__DWARF", 16))
            continue;
        for (size_t j = 72; j < mt_u32(cmd + 4); j += 80) {
            const uint8_t *s = cmd + j;
            if (mt_zerofill(s) || (mt_u32(s + 64) & 0x02000000)) continue;
            uint64_t n = mt_u64(s + 40);
            if (!n) continue;
            if (n > im->file.size - used) return MT_BAD_MACHO;
            if (dst) memcpy(dst + used, data + mt_u32(s + 48), (size_t)n);
            used += (size_t)n;
        }
    }
    *total = used;
    return MT_OK;
}

static MtStatus mt_digest(const MtImage *im, uint8_t uuid[16]) {
    size_t n;
    MtStatus status = mt_section_bytes(im, NULL, &n);
    if (status != MT_OK) return status;
    uint8_t *bytes = malloc(n ? n : 1);
    if (!bytes) return MT_NO_MEMORY;
    status = mt_section_bytes(im, bytes, &n);
    if (status == MT_OK) {
        uint8_t digest[32];
        cs_sha256((CsBytes){bytes, n}, digest);
        memcpy(uuid, digest, 16);
        uuid[6] = (digest[6] & 0x0f) | 0x80;
        uuid[8] = (digest[8] & 0x3f) | 0x80;
    }
    free(bytes);
    return status;
}

MtStatus mt_uuid(MtBytes file, uint8_t uuid[16]) {
    if (!uuid) return MT_INVALID_ARGUMENT;
    MtImage im;
    MtStatus status = mt_read(file, &im);
    return status == MT_OK ? mt_digest(&im, uuid) : status;
}

/* Mark all referenced offsets, then copy each used string once in input
 * order. String indices can name arbitrary suffixes, including an alias
 * target stored in n_value. The copy cursor never passes the read cursor. */
static MtStatus mt_strings(uint8_t *data, const MtTables *t, size_t kept, size_t *length) {
    *length = t->length;
    if (!t->length) return MT_OK;
    if (t->length > SIZE_MAX / sizeof(uint32_t)) return MT_OVERFLOW;
    uint32_t *offset = calloc(t->length, sizeof(*offset));
    if (!offset) return MT_NO_MEMORY;
    for (size_t i = 0; i < kept; ++i) {
        uint8_t *s = data + t->symbols + i * 16;
        offset[mt_u32(s)] = 1;
        if ((s[4] & 0xee) == 0x0a) offset[mt_u64(s + 8)] = 1;
    }
    offset[0] = 0;
    uint8_t *pool = data + t->strings;
    size_t dst = 1;
    bool copy = false;
    for (size_t i = 1; i < t->length; ++i) {
        if (offset[i]) {
            offset[i] = (uint32_t)dst;
            copy = true;
        }
        if (copy) {
            uint8_t c = pool[i];
            pool[dst++] = c;
            if (!c) copy = false;
        }
    }
    memset(pool + dst, 0, t->length - dst);
    for (size_t i = 0; i < kept; ++i) {
        uint8_t *s = data + t->symbols + i * 16;
        mt_put32(s, offset[mt_u32(s)]);
        if ((s[4] & 0xee) == 0x0a) mt_put64(s + 8, offset[mt_u64(s + 8)]);
    }
    free(offset);
    size_t aligned = (dst + 7) & ~(size_t)7;
    if (aligned < t->length) *length = aligned;
    return MT_OK;
}

static bool mt_padding(const uint8_t *data, size_t start, size_t end) {
    if (start > end || end - start > 15) return false;
    for (size_t i = start; i < end; ++i) if (data[i]) return false;
    return true;
}

/* Move only a recognized, contiguous link-edit suffix. Unknown orderings
 * keep all original offsets and have unused nlist/string bytes zeroed. */
static void mt_pack(MtImage *im, uint8_t *data, const MtTables *t, size_t kept, size_t length) {
    uint8_t *sym = data + im->symtab;
    mt_put32(sym + 12, (uint32_t)kept);
    mt_put32(sym + 20, (uint32_t)length);
    size_t old_end = t->symbols + 16 * t->count;
    if (!t->length || t->other_end > t->symbols ||
        !mt_padding(data, t->strings + t->length, t->limit)) return;
    if (t->indices) {
        if (!mt_padding(data, old_end, t->indirect)) return;
        old_end = t->indirect + 4 * t->indices;
    }
    if (!mt_padding(data, old_end, t->strings)) return;
    size_t indirect = t->symbols + 16 * kept;
    size_t end = indirect + 4 * t->indices;
    size_t strings = (end + 7) & ~(size_t)7;
    size_t mask = im->signature ? 15 : 7;
    size_t limit = (strings + length + mask) & ~mask;
    if (strings > t->strings || limit > t->limit) return;
    if (t->indices) {
        memmove(data + indirect, data + t->indirect, 4 * t->indices);
        mt_put32(data + im->dysymtab + 56, (uint32_t)indirect);
    }
    memset(data + end, 0, strings - end);
    memmove(data + strings, data + t->strings, length);
    mt_put32(sym + 16, (uint32_t)strings);
    memset(data + strings + length, 0, limit - strings - length);
    if (im->signature) {
        memmove(data + limit, data + t->limit, im->file.size - t->limit);
        mt_put32(data + im->signature + 8, (uint32_t)limit);
    }
    im->file.size -= t->limit - limit;
    mt_put64(data + im->linkedit + 48, im->file.size - t->start);
}

static bool mt_keep_symbol(unsigned mode, uint8_t type) {
    if (type & 0xe0) return false; /* N_STAB */
    if (mode & MT_STRIP_EXPORTED_ONLY) {
        unsigned kind = type & 0x0e;
        return (type & 0x11) == 1 && kind != 0 && kind != 0x0c;
    }
    return !(mode & MT_STRIP_LOCAL) || (type & 1);
}

static MtStatus mt_strip(MtImage *im, uint8_t *data, unsigned mode) {
    MtTables t;
    MtStatus status = mt_tables(im, &t);
    if (status != MT_OK || !t.count) return status;
    uint8_t *dyn = im->dysymtab ? data + im->dysymtab : NULL;
    /* These older references also contain symbol indices. Decline them
     * rather than emit a new numbering without updating every consumer. */
    if (dyn && (mt_u32(dyn + 36) || mt_u32(dyn + 44) || mt_u32(dyn + 52) ||
                mt_u32(dyn + 68) || mt_u32(dyn + 76))) return MT_UNSUPPORTED;
    for (size_t pos = 32; pos < im->commands_end; pos += mt_u32(data + pos + 4)) {
        const uint8_t *cmd = data + pos;
        if (mt_u32(cmd) == 0x16 && mt_u32(cmd + 12) &&
            (mode & MT_STRIP_EXPORTED_ONLY)) return MT_UNSUPPORTED;
        if (mt_u32(cmd) != 0x19) continue;
        for (size_t j = 72; j < mt_u32(cmd + 4); j += 80)
            if (mt_u32(cmd + j + 60)) return MT_UNSUPPORTED;
    }
    uint32_t *index = calloc(t.count, sizeof(*index));
    if (!index) return MT_NO_MEMORY;
    const uint32_t flags = UINT32_C(0xc0000000); /* LOCAL or ABS */
    for (size_t i = 0; i < t.indices; ++i) {
        uint32_t n = mt_u32(data + t.indirect + 4 * i);
        if (!(n & flags)) index[n] = 1;
    }
    size_t locals = dyn ? mt_u32(dyn + 12) : 0;
    size_t defined = locals + (dyn ? mt_u32(dyn + 20) : 0);
    uint32_t counts[3] = {0};
    size_t kept = 0;
    for (size_t i = 0; i < t.count; ++i) {
        uint8_t *sym = data + t.symbols + 16 * i;
        if (!index[i] && !mt_keep_symbol(mode, sym[4])) continue;
        ++counts[i < locals ? 0 : i < defined ? 1 : 2];
        index[i] = (uint32_t)kept;
        if (kept != i) memcpy(data + t.symbols + 16 * kept, sym, 16);
        ++kept;
    }
    if (kept == t.count) {
        free(index);
        return MT_OK;
    }
    for (size_t i = 0; i < t.indices; ++i) {
        uint8_t *p = data + t.indirect + 4 * i;
        uint32_t n = mt_u32(p);
        if (!(n & flags)) mt_put32(p, index[n]);
    }
    free(index);
    if (dyn) {
        uint32_t first = 0;
        for (size_t i = 0; i < 3; ++i) {
            mt_put32(dyn + 8 + 8 * i, first);
            mt_put32(dyn + 12 + 8 * i, counts[i]);
            first += counts[i];
        }
    }
    memset(data + t.symbols + 16 * kept, 0, 16 * (t.count - kept));
    size_t length;
    status = mt_strings(data, &t, kept, &length);
    if (status == MT_OK) mt_pack(im, data, &t, kept, length);
    return status;
}

static MtStatus mt_cs_status(CsStatus status) {
    switch (status) {
    case CS_OK: return MT_OK;
    case CS_NO_MEMORY: return MT_NO_MEMORY;
    case CS_OVERFLOW: return MT_OVERFLOW;
    case CS_NO_HEADER_SPACE: return MT_NO_HEADER_SPACE;
    default: return MT_BAD_SIGNATURE;
    }
}

static MtStatus mt_refresh(const CsInfo *original, const MtOptions *opt,
                           uint8_t **data, size_t *length) {
    CsOptions cs = {
        .identifier = opt->sign_identifier ? opt->sign_identifier : original->identifier,
        .version = original->version, .page_size = original->page_size,
        .requirements = original->requirements,
        .entitlements_xml = original->entitlements_xml,
        .entitlements_der = original->entitlements_der
    };
    uint8_t *result = NULL;
    size_t n = 0;
    CsStatus status = cs_sign_macho((CsBytes){*data, *length}, &cs, &result, &n);
    if (status != CS_OK) return mt_cs_status(status);
    status = cs_verify_macho((CsBytes){result, n}, (CsBytes){0}, NULL);
    if (status != CS_OK) {
        free(result);
        return mt_cs_status(status);
    }
    free(*data);
    *data = result;
    *length = n;
    return MT_OK;
}

MtStatus mt_rewrite(MtBytes file, const MtOptions *opt,
                    uint8_t **out, size_t *size, MtReport *report) {
    if (out) *out = NULL;
    if (size) *size = 0;
    if (report) *report = (MtReport){0};
    if (!out || !size || !opt || (opt->sign_identifier && !*opt->sign_identifier) ||
        (opt->strip & ~(MT_STRIP_DEBUG | MT_STRIP_LOCAL | MT_STRIP_EXPORTED_ONLY)))
        return MT_INVALID_ARGUMENT;
    MtImage src, im;
    MtStatus status = mt_read(file, &src);
    if (status != MT_OK) return status;
    CsInfo info = {0};
    if (src.signature) {
        CsStatus cs = cs_verify_macho((CsBytes){file.data, file.size}, (CsBytes){0}, &info);
        if (cs != CS_OK) return mt_cs_status(cs);
        if (info.flags & ~UINT32_C(0x20002)) return MT_UNSUPPORTED;
    }
    uint8_t *data = malloc(file.size);
    if (!data) return MT_NO_MEMORY;
    memcpy(data, file.data, file.size);
    status = mt_commands(&src, opt, data);
    if (status == MT_OK) status = mt_read((MtBytes){data, file.size}, &im);
    if (status == MT_OK && opt->strip) status = mt_strip(&im, data, opt->strip);
    if (status == MT_OK && opt->update_uuid) {
        if (!im.uuid) status = MT_BAD_MACHO;
        else status = mt_digest(&im, data + im.uuid + 8);
    }
    if (status == MT_OK) {
        size_t n = im.file.size;
        if (opt->sign_identifier || (src.signature &&
            (n != file.size || memcmp(file.data, data, n) != 0)))
            status = mt_refresh(&info, opt, &data, &n);
        if (status == MT_OK) status = mt_read((MtBytes){data, n}, &im);
    }
    if (status != MT_OK) {
        free(data);
        return status;
    }
    if (report) {
        report->symbols_before = mt_symbol_count(&src);
        report->symbols_after = mt_symbol_count(&im);
        report->commands_before = mt_u32(file.data + 16);
        report->commands_after = mt_u32(data + 16);
        if (im.uuid) memcpy(report->uuid, data + im.uuid + 8, 16);
        report->signed_output = im.signature != 0;
    }
    *out = data;
    *size = im.file.size;
    return MT_OK;
}
