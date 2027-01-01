/*
 * macho_emit.h — Direct in-process multi-section arm64 Mach-O MH_OBJECT emitter.
 * Sections and relocations stay in builder order. Symbol remapping and ordering
 * of paired relocations are properties of the serialized image only.
 */
#ifndef MACHO_EMIT_H
#define MACHO_EMIT_H

#include <mach-o/arm64/reloc.h>
#include <errno.h>
#include <mach-o/loader.h>
#include <mach-o/nlist.h>
#include <mach-o/reloc.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    char segname[17];
    char sectname[17];
    uint32_t align_p2;
    uint32_t flags;
    bool is_zerofill;
    uint8_t *data;
    size_t len, cap;
    struct relocation_info *rels;
    size_t nrels, cap_rels;
    uint64_t vmaddr;
    uint32_t fileoff;
    uint32_t reloff;
    bool reserve_failed;
    bool is_runtime_list; /* the runtime or a tool reads it from end to end, and nothing in the program refers to it */
} MeSec;

typedef struct {
    char *name;
    int sec_idx; /* 0-based, or -1 for undef extern */
    uint32_t name_hash;
    uint64_t sec_off;
    bool is_ext;
    bool is_weak_def;
    bool is_private_ext;
    bool is_alt_entry;
    bool is_kept;     /* defined, and stays in the program though nothing uses it */
    bool is_weak_ref; /* undefined, and a system without it still loads the program */
} MeSym;

#define ME_MAX_SECS 48
#define ME_MAX_SYMS (1u << 24) /* relocation_info.r_symbolnum is 24 bits */

typedef struct {
    int section;
    struct data_in_code_entry entry;
} MeDataRange;

typedef struct {
    MeSec secs[ME_MAX_SECS];
    int nsecs;
    MeSym *syms;
    size_t nsyms, cap_syms;
    /* Simple open-addressing hash map name -> sym_idx */
    int *sym_ht;
    size_t ht_cap;
    bool subsections_via_symbols;
    bool reserve_failed;
    int track_sec_plus1;         /* 0: off; else section index + 1 to record defs for O(1) range queries */
    int *tracked_defs;
    size_t ntracked_defs, cap_tracked_defs;
    const char *error;
    const char *moved;           /* name of the first symbol that was defined at a second place; its first place is lost */
    struct linker_option_command **options;
    size_t noptions, cap_options;
    MeDataRange *ranges;
    size_t nranges, cap_ranges;
} MeBuilder;

/* The driver may supply target settings, autolink hints and debug sections
 * just before serialization. Other users can link this header independently. */
extern bool me_prepare_output(MeBuilder *, const char *, uint32_t *, uint32_t *, uint32_t *);
#ifndef ME_PROVIDES_OUTPUT_HOOK
/* A weak definition permits standalone linking. A weak import by itself
 * still requires a providing library for a fully linked executable. */
__attribute__((weak, noinline))
bool me_prepare_output(MeBuilder *m, const char *path, uint32_t *platform,
                       uint32_t *minos, uint32_t *sdk) {
    (void)m; (void)path; (void)platform; (void)minos; (void)sdk;
    return true;
}
#endif

/* Void emission helpers preserve the first error until me_free. */
static inline bool me_fail(MeBuilder *m, const char *message) {
    if (m && !m->error) m->error = message;
    return false;
}

static inline const char *me_error(const MeBuilder *m) {
    if (!m) return "null builder";
    if (m->error) return m->error;
    if (!m->syms || !m->sym_ht || !m->ht_cap) return "uninitialized builder";
    if (m->nsecs < 0 || m->nsecs > ME_MAX_SECS) return "invalid section count";
    if (m->nsyms > ME_MAX_SYMS || m->nsyms > m->cap_syms) return "invalid symbol count";
    if (m->noptions > m->cap_options || (m->noptions && !m->options) ||
        m->nranges > m->cap_ranges || (m->nranges && !m->ranges))
        return "invalid load command table";
    if (m->reserve_failed) return "section allocation failed";
    return NULL;
}

static inline bool me_ok(const MeBuilder *m) { return me_error(m) == NULL; }

static inline uint64_t me_fnv1a(const char *s) {
    uint64_t h = 14695981039346656037ULL;
    if (s) while (*s) { h ^= (uint8_t)*s++; h *= 1099511628211ULL; }
    return h;
}

static inline size_t me_align_up(size_t x, size_t a) {
    if (!a) return x;
    if ((a & (a - 1)) || x > SIZE_MAX - (a - 1)) return SIZE_MAX;
    return (x + (a - 1)) & ~(a - 1);
}

/* Grow without losing the original pointer or capacity on failure. */
static inline void *me_grow(void *ptr, size_t *capacity, size_t count, size_t stride, size_t initial) {
    if (!stride || !initial || count > SIZE_MAX / stride) return NULL;
    if (count <= *capacity) return ptr;
    size_t cap = *capacity ? *capacity : initial;
    while (cap < count) {
        if (cap > SIZE_MAX / stride / 2) { cap = count; break; }
        cap *= 2;
    }
    if (cap > SIZE_MAX / stride) return NULL;
    void *p = realloc(ptr, cap * stride);
    if (p) *capacity = cap;
    return p;
}

static inline void me_init(MeBuilder *m) {
    if (!m) return;
    memset(m, 0, sizeof(*m));
    m->cap_syms = 256;
    m->syms = calloc(m->cap_syms, sizeof(MeSym));
    m->ht_cap = 1024;
    m->sym_ht = malloc(m->ht_cap * sizeof(int));
    if (!m->syms || !m->sym_ht) {
        free(m->syms);
        free(m->sym_ht);
        memset(m, 0, sizeof(*m));
        me_fail(m, "cannot allocate symbol table");
        return;
    }
    memset(m->sym_ht, -1, m->ht_cap * sizeof(int));
}

static inline void me_free(MeBuilder *m) {
    if (!m) return;
    for (int i = 0; i < m->nsecs && i < ME_MAX_SECS; i++) {
        free(m->secs[i].data);
        free(m->secs[i].rels);
    }
    for (size_t i = 0; m->syms && i < m->nsyms && i < m->cap_syms; i++) free(m->syms[i].name);
    for (size_t i = 0; m->options && i < m->noptions && i < m->cap_options; i++) free(m->options[i]);
    free(m->options);
    free(m->ranges);
    free(m->syms);
    free(m->sym_ht);
    free(m->tracked_defs);
    memset(m, 0, sizeof(*m));
}

static inline bool me_zerofill(uint32_t flags) {
    uint32_t type = flags & SECTION_TYPE;
    return type == S_ZEROFILL || type == S_GB_ZEROFILL || type == S_THREAD_LOCAL_ZEROFILL;
}

static inline MeSec *me_section(MeBuilder *m, int si) {
    if (!m || m->error) return NULL;
    if (si < 0 || si >= m->nsecs || si >= ME_MAX_SECS) {
        me_fail(m, "invalid section index");
        return NULL;
    }
    return &m->secs[si];
}

/* Sections with records that only the runtime, the debugger and the memory tools look for. */
static inline bool me_is_runtime_list(const char *seg, const char *sect) {
    static const char *const names[] = {"types", "types2", "proto", "protos", "fieldmd", "assocty", "builtin", "capture",
                                        "mpenum", "entry", "replace", "replac2", "acfuncs", "tests"};
    if (strcmp(seg, "__TEXT") || strncmp(sect, "__swift5_", 9)) return false;
    for (size_t i = 0; i < sizeof names / sizeof *names; i++)
        if (!strcmp(sect + 9, names[i])) return true;
    return false;
}

static inline int me_sec(MeBuilder *m, const char *seg, const char *sect, uint32_t align_p2, uint32_t flags) {
    if (!me_ok(m)) return -1;
    if (!seg || !*seg || !sect || !*sect || strlen(seg) > 16 || strlen(sect) > 16 || align_p2 > 31) {
        me_fail(m, "invalid section name or alignment");
        return -1;
    }
    for (int i = 0; i < m->nsecs; i++) {
        MeSec *s = &m->secs[i];
        if (!strcmp(s->segname, seg) && !strcmp(s->sectname, sect)) {
            if (s->is_zerofill != me_zerofill(flags)) {
                me_fail(m, "inconsistent section storage");
                return -1;
            }
            if (align_p2 > s->align_p2) s->align_p2 = align_p2;
            return i;
        }
    }
    if (m->nsecs == ME_MAX_SECS) {
        me_fail(m, "too many sections");
        return -1;
    }
    int idx = m->nsecs++;
    MeSec *s = &m->secs[idx];
    memset(s, 0, sizeof(*s));
    memcpy(s->segname, seg, strlen(seg) + 1);
    memcpy(s->sectname, sect, strlen(sect) + 1);
    s->align_p2 = align_p2;
    s->flags = flags;
    s->is_zerofill = me_zerofill(flags);
    s->is_runtime_list = me_is_runtime_list(seg, sect);
    return idx;
}

static inline void me_sec_reserve(MeSec *s, size_t add) {
    if (!s || s->reserve_failed) return;
    size_t limit = s->is_zerofill ? UINT32_MAX : UINT32_MAX - sizeof(struct mach_header_64);
    if (s->len > limit || add > limit - s->len) {
        s->reserve_failed = true;
        return;
    }
    if (s->is_zerofill || !add) return;
    size_t old = s->cap;
    uint8_t *p = me_grow(s->data, &s->cap, s->len + add, 1, 4096);
    if (!p) { s->reserve_failed = true; return; }
    s->data = p;
    if (s->cap > old) memset(p + old, 0, s->cap - old);
}

static inline size_t me_emit(MeBuilder *m, int si, const void *bytes, size_t n) {
    MeSec *s = me_section(m, si);
    if (!s) return SIZE_MAX;
    size_t off = s->len;
    /* A source slice may point into this section. Preserve its offset if
     * growing the destination relocates the backing storage. */
    size_t source = (uintptr_t)bytes - (uintptr_t)s->data;
    bool own_slice = n && bytes && s->data && source < s->cap;
    if (own_slice && (source > off || n > off - source)) {
        me_fail(m, "invalid section source range");
        return SIZE_MAX;
    }
    me_sec_reserve(s, n);
    if (own_slice) bytes = s->data + source;
    if (s->reserve_failed) {
        m->reserve_failed = true;
        me_fail(m, "section too large or allocation failed");
        return SIZE_MAX;
    }
    if (!s->is_zerofill && n > 0) {
        if (bytes) memcpy(s->data + off, bytes, n);
        else memset(s->data + off, 0, n);
    } else if (bytes) {
        for (size_t i = 0; i < n; i++) {
            if (((const uint8_t *)bytes)[i]) {
                me_fail(m, "nonzero data in zero-fill section");
                return SIZE_MAX;
            }
        }
    }
    s->len += n;
    return off;
}

static inline void me_align(MeBuilder *m, int si, uint32_t align_p2) {
    MeSec *s = me_section(m, si);
    if (!s) return;
    if (align_p2 > 31) { me_fail(m, "invalid section alignment"); return; }
    if (align_p2 > s->align_p2) s->align_p2 = align_p2;
    size_t nl = me_align_up(s->len, (size_t)1 << align_p2);
    if (nl > s->len) me_emit(m, si, NULL, nl - s->len);
}
/* The fixed-width wrappers pass a local value. Keep unaligned writes valid,
 * and let the general emitter handle allocation, zero-fill and errors. */
static inline __attribute__((always_inline)) size_t
me_emit_scalar(MeBuilder *m, int si, const void *bytes, size_t n) {
    MeSec *s = me_section(m, si);
    if (!s) return SIZE_MAX;
    if (bytes && n <= sizeof(uint64_t) && !s->reserve_failed && !s->is_zerofill && s->data &&
        s->len <= UINT32_MAX - sizeof(struct mach_header_64) - n && s->len + n <= s->cap) {
        size_t off = s->len;
        memcpy(s->data + off, bytes, n);
        s->len += n;
        return off;
    }
    return me_emit(m, si, bytes, n);
}
static inline size_t me_emit_u8(MeBuilder *m, int si, uint8_t v) { return me_emit_scalar(m, si, &v, 1); }
static inline size_t me_emit_u16(MeBuilder *m, int si, uint16_t v) { return me_emit_scalar(m, si, &v, 2); }
static inline size_t me_emit_u32(MeBuilder *m, int si, uint32_t v) { return me_emit_scalar(m, si, &v, 4); }
static inline size_t me_emit_u64(MeBuilder *m, int si, uint64_t v) { return me_emit_scalar(m, si, &v, 8); }
static inline size_t me_emit_cstr(MeBuilder *m, int si, const char *str) {
    if (!str) { me_fail(m, "null string"); return SIZE_MAX; }
    return me_emit(m, si, str, strlen(str) + 1);
}

static inline void me_rehash(MeBuilder *m, size_t nc) {
    if (!me_ok(m)) return;
    if (nc <= m->nsyms || (nc & (nc - 1)) || nc > 2u * ME_MAX_SYMS) {
        me_fail(m, "invalid symbol hash table size");
        return;
    }
    int *ht = malloc(nc * sizeof(int));
    if (!ht) { me_fail(m, "cannot grow symbol hash table"); return; }
    memset(ht, -1, nc * sizeof(int));
    size_t mask = nc - 1;
    for (size_t i = 0; i < m->nsyms; i++) {
        size_t sl = (size_t)m->syms[i].name_hash & mask;
        while (ht[sl] != -1) sl = (sl + 1) & mask;
        ht[sl] = (int)i;
    }
    free(m->sym_ht);
    m->sym_ht = ht;
    m->ht_cap = nc;
}

static inline int me_find_sym_h(const MeBuilder *m, const char *name, uint32_t h) {
    if (!m || !name || !m->ht_cap || !m->sym_ht || !m->syms) return -1;
    size_t mask = m->ht_cap - 1;
    size_t sl = (size_t)h & mask;
    for (size_t probed = 0; probed < m->ht_cap; probed++) {
        int index = m->sym_ht[sl];
        if (index < 0 || (size_t)index >= m->nsyms || (size_t)index >= m->cap_syms) break;
        if (m->syms[index].name_hash == h && strcmp(m->syms[index].name, name) == 0) return index;
        sl = (sl + 1) & mask;
    }
    return -1;
}

static inline int me_find_sym(const MeBuilder *m, const char *name) {
    if (!m || !name || !m->ht_cap || !m->sym_ht || !m->syms) return -1;
    return me_find_sym_h(m, name, (uint32_t)me_fnv1a(name));
}

static inline int me_sym(MeBuilder *m, const char *name) {
    if (!m || m->error) return -1;
    if (!name || !*name || !m->sym_ht || !m->syms || !m->ht_cap || m->nsyms > m->cap_syms) {
        me_fail(m, "invalid symbol or builder");
        return -1;
    }
    uint32_t h = (uint32_t)me_fnv1a(name);
    int idx = me_find_sym_h(m, name, h);
    if (idx >= 0) return idx;
    if (m->nsyms >= ME_MAX_SYMS) { me_fail(m, "too many symbols"); return -1; }
    if (m->nsyms == m->cap_syms) {
        MeSym *p = me_grow(m->syms, &m->cap_syms, m->nsyms + 1, sizeof(*p), 256);
        if (!p) { me_fail(m, "cannot grow symbol table"); return -1; }
        m->syms = p;
        memset(p + m->nsyms, 0, (m->cap_syms - m->nsyms) * sizeof(*p));
    }
    if ((m->nsyms + 1) * 2 > m->ht_cap) {
        me_rehash(m, m->ht_cap * 2);
        if (m->error) return -1;
    }
    size_t length = strlen(name) + 1;
    char *copy = malloc(length);
    if (!copy) { me_fail(m, "cannot copy symbol name"); return -1; }
    memcpy(copy, name, length);
    idx = (int)m->nsyms++;
    MeSym *sy = &m->syms[idx];
    memset(sy, 0, sizeof(*sy));
    sy->name = copy;
    sy->sec_idx = -1;
    sy->name_hash = h;
    size_t mask = m->ht_cap - 1;
    size_t sl = (size_t)h & mask;
    while (m->sym_ht[sl] != -1) sl = (sl + 1) & mask;
    m->sym_ht[sl] = idx;
    return idx;
}

static inline int me_def(MeBuilder *m, const char *name, int si, size_t off, bool is_ext, bool is_weak, bool is_priv_ext) {
    if (!me_section(m, si)) return -1;
    if (off > UINT32_MAX) { me_fail(m, "invalid symbol offset"); return -1; }
    int idx = me_sym(m, name);
    if (idx < 0) return -1;
    MeSym *sy = &m->syms[idx];
    if (sy->sec_idx >= 0 && !m->moved && (sy->sec_idx != si || sy->sec_off != off)) m->moved = sy->name;
    sy->sec_idx = si;
    sy->sec_off = off;
    sy->is_ext = is_ext;
    sy->is_weak_def = is_weak;
    sy->is_private_ext = is_priv_ext;
    if (m->track_sec_plus1 == si + 1) {
        int *p = me_grow(m->tracked_defs, &m->cap_tracked_defs, m->ntracked_defs + 1, sizeof(*p), 64);
        if (p) {
            m->tracked_defs = p;
            m->tracked_defs[m->ntracked_defs++] = idx;
        }
    }
    return idx;
}
static inline int me_def_here(MeBuilder *m, const char *name, int si, bool is_ext, bool is_weak, bool is_priv_ext) {
    MeSec *s = me_section(m, si);
    return s ? me_def(m, name, si, s->len, is_ext, is_weak, is_priv_ext) : -1;
}
static inline int me_def_here_alt(MeBuilder *m, const char *name, int si, bool is_ext, bool is_weak, bool is_priv_ext) {
    int idx = me_def_here(m, name, si, is_ext, is_weak, is_priv_ext);
    if (idx >= 0) m->syms[idx].is_alt_entry = true;
    return idx;
}
/* The linker may not take this symbol out with -dead_strip. As the stock compiler marks them: every definition that
 * other modules may name, and every record that only the runtime looks for. */
static inline bool me_is_kept(const MeBuilder *m, const MeSym *sy) {
    if (sy->sec_idx < 0) return false;
    return sy->is_kept || (sy->is_ext && !sy->is_private_ext && !sy->is_weak_def) || m->secs[sy->sec_idx].is_runtime_list;
}
static inline int me_undef(MeBuilder *m, const char *name) {
    int idx = me_sym(m, name);
    if (idx >= 0 && m->syms[idx].sec_idx < 0) m->syms[idx].is_ext = true;
    return idx;
}

static inline bool me_reloc_format(uint32_t type, uint32_t pcrel, uint32_t length, uint32_t ext) {
    if (pcrel > 1 || ext > 1) return false;
    switch (type) {
    case ARM64_RELOC_UNSIGNED:
    case ARM64_RELOC_SUBTRACTOR:
        return !pcrel && (length == 2 || length == 3);
    case ARM64_RELOC_BRANCH26:
    case ARM64_RELOC_PAGE21:
    case ARM64_RELOC_GOT_LOAD_PAGE21:
    case ARM64_RELOC_TLVP_LOAD_PAGE21:
        return pcrel && length == 2;
    case ARM64_RELOC_PAGEOFF12:
    case ARM64_RELOC_GOT_LOAD_PAGEOFF12:
    case ARM64_RELOC_TLVP_LOAD_PAGEOFF12:
        return !pcrel && length == 2;
    case ARM64_RELOC_POINTER_TO_GOT:
        return length == (pcrel ? 2u : 3u);
    case ARM64_RELOC_ADDEND:
        return !ext && !pcrel && length == 2;
    case ARM64_RELOC_AUTHENTICATED_POINTER:
        return !pcrel && length == 3;
    default:
        return false;
    }
}

static inline void me_add_reloc(MeBuilder *m, int si, uint32_t addr, int sym_idx, uint32_t pcrel, uint32_t len, uint32_t ext, uint32_t type) {
    MeSec *s = me_section(m, si);
    if (!s) return;
    bool addend = type == ARM64_RELOC_ADDEND;
    if (s->is_zerofill || addr > INT32_MAX || !me_reloc_format(type, pcrel, len, ext) ||
        sym_idx >= (int)ME_MAX_SYMS ||
        (addend ? sym_idx < -0x800000 : (sym_idx < 0 || (ext && (size_t)sym_idx >= m->nsyms))) ||
        s->nrels > s->cap_rels || s->nrels >= UINT32_MAX / sizeof(*s->rels)) {
        me_fail(m, "invalid relocation");
        return;
    }
    if (s->nrels == s->cap_rels) {
        struct relocation_info *p = me_grow(s->rels, &s->cap_rels, s->nrels + 1, sizeof(*p), 128);
        if (!p) { me_fail(m, "cannot grow relocation table"); return; }
        s->rels = p;
    }
    struct relocation_info *r = &s->rels[s->nrels++];
    r->r_address = (int32_t)addr;
    r->r_symbolnum = (uint32_t)sym_idx;
    r->r_pcrel = pcrel;
    r->r_length = len;
    r->r_extern = ext;
    r->r_type = type;
}

/* Emit a 64-bit pointer to symbol `sym_name` (ext/local) + addend */
static inline size_t me_emit_ptr(MeBuilder *m, int si, const char *sym_name) {
    int sym = me_undef(m, sym_name);
    size_t off = me_emit_u64(m, si, 0);
    me_add_reloc(m, si, (uint32_t)off, sym, 0, 3, 1, ARM64_RELOC_UNSIGNED);
    return off;
}

/* Emit a 32-bit relative pointer: (target_sym - base_sym + addend) */
static inline size_t me_emit_rel32(MeBuilder *m, int si, const char *target_name, const char *base_name, int32_t addend) {
    int ts = me_undef(m, target_name);
    int bs = me_sym(m, base_name);
    size_t off = me_emit_u32(m, si, (uint32_t)addend);
    /* Mach-O arm64: SUBTRACTOR(base) followed by UNSIGNED(target) */
    me_add_reloc(m, si, (uint32_t)off, bs, 0, 2, 1, ARM64_RELOC_SUBTRACTOR);
    me_add_reloc(m, si, (uint32_t)off, ts, 0, 2, 1, ARM64_RELOC_UNSIGNED);
    return off;
}

/* Emit arm64 instructions with relocations directly into `si` */
static inline size_t me_emit_bl(MeBuilder *m, int si, const char *sym_name) {
    int sym = me_undef(m, sym_name);
    size_t off = me_emit_u32(m, si, 0x94000000u);
    me_add_reloc(m, si, (uint32_t)off, sym, 1, 2, 1, ARM64_RELOC_BRANCH26);
    return off;
}
static inline size_t me_emit_b(MeBuilder *m, int si, const char *sym_name) {
    int sym = me_undef(m, sym_name);
    size_t off = me_emit_u32(m, si, 0x14000000u);
    me_add_reloc(m, si, (uint32_t)off, sym, 1, 2, 1, ARM64_RELOC_BRANCH26);
    return off;
}
static inline size_t me_emit_adrp(MeBuilder *m, int si, int rd, const char *sym_name) {
    int sym = me_undef(m, sym_name);
    size_t off = me_emit_u32(m, si, 0x90000000u | (uint32_t)rd);
    me_add_reloc(m, si, (uint32_t)off, sym, 1, 2, 1, ARM64_RELOC_PAGE21);
    return off;
}
static inline size_t me_emit_add_pageoff(MeBuilder *m, int si, int rd, int rn, const char *sym_name) {
    int sym = me_undef(m, sym_name);
    size_t off = me_emit_u32(m, si, 0x91000000u | ((uint32_t)rn << 5) | (uint32_t)rd);
    me_add_reloc(m, si, (uint32_t)off, sym, 0, 2, 1, ARM64_RELOC_PAGEOFF12);
    return off;
}
static inline size_t me_emit_ldr_pageoff64(MeBuilder *m, int si, int rt, int rn, const char *sym_name) {
    int sym = me_undef(m, sym_name);
    size_t off = me_emit_u32(m, si, 0xF9400000u | ((uint32_t)rn << 5) | (uint32_t)rt);
    me_add_reloc(m, si, (uint32_t)off, sym, 0, 2, 1, ARM64_RELOC_PAGEOFF12);
    return off;
}
static inline size_t me_emit_str_pageoff64(MeBuilder *m, int si, int rt, int rn, const char *sym_name) {
    int sym = me_undef(m, sym_name);
    size_t off = me_emit_u32(m, si, 0xF9000000u | ((uint32_t)rn << 5) | (uint32_t)rt);
    me_add_reloc(m, si, (uint32_t)off, sym, 0, 2, 1, ARM64_RELOC_PAGEOFF12);
    return off;
}

static inline void me_emit_adr_sym(MeBuilder *m, int si, int rd, const char *sym_name) {
    me_emit_adrp(m, si, rd, sym_name);
    me_emit_add_pageoff(m, si, rd, rd, sym_name);
}

/* Arm64 encoding helpers for struct/enum accessors */
static inline uint32_t me_ldr_x_imm(int rt, int rn, size_t byte_off) { return 0xF9400000u | ((uint32_t)(byte_off / 8) << 10) | ((uint32_t)rn << 5) | (uint32_t)rt; }
static inline uint32_t me_str_x_imm(int rt, int rn, size_t byte_off) { return 0xF9000000u | ((uint32_t)(byte_off / 8) << 10) | ((uint32_t)rn << 5) | (uint32_t)rt; }
static inline uint32_t me_ldr_d_imm(int dt, int rn, size_t byte_off) { return 0xFD400000u | ((uint32_t)(byte_off / 8) << 10) | ((uint32_t)rn << 5) | (uint32_t)dt; }
static inline uint32_t me_str_d_imm(int dt, int rn, size_t byte_off) { return 0xFD000000u | ((uint32_t)(byte_off / 8) << 10) | ((uint32_t)rn << 5) | (uint32_t)dt; }
static inline uint32_t me_ldrb_imm(int wt, int rn, size_t byte_off) { return 0x39400000u | ((uint32_t)byte_off << 10) | ((uint32_t)rn << 5) | (uint32_t)wt; }
static inline uint32_t me_strb_imm(int wt, int rn, size_t byte_off) { return 0x39000000u | ((uint32_t)byte_off << 10) | ((uint32_t)rn << 5) | (uint32_t)wt; }
static inline uint32_t me_ldrh_imm(int wt, int rn, size_t byte_off) { return 0x79400000u | ((uint32_t)(byte_off / 2) << 10) | ((uint32_t)rn << 5) | (uint32_t)wt; }
static inline uint32_t me_strh_imm(int wt, int rn, size_t byte_off) { return 0x79000000u | ((uint32_t)(byte_off / 2) << 10) | ((uint32_t)rn << 5) | (uint32_t)wt; }
static inline uint32_t me_ldrw_imm(int wt, int rn, size_t byte_off) { return 0xB9400000u | ((uint32_t)(byte_off / 4) << 10) | ((uint32_t)rn << 5) | (uint32_t)wt; }
static inline uint32_t me_strw_imm(int wt, int rn, size_t byte_off) { return 0xB9000000u | ((uint32_t)(byte_off / 4) << 10) | ((uint32_t)rn << 5) | (uint32_t)wt; }
static inline uint32_t me_stlr_x(int rt, int rn) { return 0xC89FFC00u | ((uint32_t)rn << 5) | (uint32_t)rt; }
static inline uint32_t me_add_imm(int rd, int rn, uint32_t imm) { return 0x91000000u | (imm << 10) | ((uint32_t)rn << 5) | (uint32_t)rd; }
static inline uint32_t me_sub_imm(int rd, int rn, uint32_t imm) { return 0xD1000000u | (imm << 10) | ((uint32_t)rn << 5) | (uint32_t)rd; }
static inline uint32_t me_add_w_imm(int rd, int rn, uint32_t imm) { return 0x11000000u | (imm << 10) | ((uint32_t)rn << 5) | (uint32_t)rd; }
static inline uint32_t me_sub_w_imm(int rd, int rn, uint32_t imm) { return 0x51000000u | (imm << 10) | ((uint32_t)rn << 5) | (uint32_t)rd; }
static inline uint32_t me_mov_x(int rd, int rn) { return 0xAA0003E0u | ((uint32_t)rn << 16) | (uint32_t)rd; }
static inline uint32_t me_movz_x(int rd, uint16_t imm) { return 0xD2800000u | ((uint32_t)imm << 5) | (uint32_t)rd; }
static inline uint32_t me_movz_w(int rd, uint16_t imm) { return 0x52800000u | ((uint32_t)imm << 5) | (uint32_t)rd; }

static inline bool me_branch_fits(MeBuilder *m, int si, size_t at, size_t to, unsigned bits) {
    MeSec *s = me_section(m, si);
    if (!s) return false;
    if (s->is_zerofill || !s->data || at > s->len || s->len - at < 4 ||
        s->len > s->cap || to > s->len || ((at | to) & 3))
        return me_fail(m, "invalid branch offset");
    int64_t words = ((int64_t)to - (int64_t)at) / 4, limit = INT64_C(1) << (bits - 1);
    return (words >= -limit && words < limit) || me_fail(m, "branch out of range");
}

static inline size_t me_emit_b_ph(MeBuilder *m, int si) { return me_emit_u32(m, si, 0x14000000u); }
static inline void me_patch_b(MeBuilder *m, int si, size_t at, size_t to) {
    if (!me_branch_fits(m, si, at, to, 26)) return;
    int64_t disp = ((int64_t)to - (int64_t)at) / 4;
    uint32_t insn = 0x14000000u | ((uint32_t)disp & 0x03FFFFFFu);
    memcpy(m->secs[si].data + at, &insn, 4);
}
static inline size_t me_emit_bcond_ph(MeBuilder *m, int si, uint32_t cond) { return me_emit_u32(m, si, 0x54000000u | (cond & 0xFu)); }
static inline void me_patch_bcond(MeBuilder *m, int si, size_t at, size_t to) {
    if (!me_branch_fits(m, si, at, to, 19)) return;
    uint32_t insn; memcpy(&insn, m->secs[si].data + at, 4);
    int64_t disp = ((int64_t)to - (int64_t)at) / 4;
    insn = (insn & 0xFF00001Fu) | (((uint32_t)disp & 0x7FFFFu) << 5);
    memcpy(m->secs[si].data + at, &insn, 4);
}
static inline size_t me_emit_cbz_w_ph(MeBuilder *m, int si, int rt) { return me_emit_u32(m, si, 0x34000000u | (uint32_t)rt); }
static inline size_t me_emit_cbnz_w_ph(MeBuilder *m, int si, int rt) { return me_emit_u32(m, si, 0x35000000u | (uint32_t)rt); }
static inline size_t me_emit_cbz_x_ph(MeBuilder *m, int si, int rt) { return me_emit_u32(m, si, 0xB4000000u | (uint32_t)rt); }
static inline size_t me_emit_cbnz_x_ph(MeBuilder *m, int si, int rt) { return me_emit_u32(m, si, 0xB5000000u | (uint32_t)rt); }
static inline void me_patch_cb(MeBuilder *m, int si, size_t at, size_t to) {
    if (!me_branch_fits(m, si, at, to, 19)) return;
    uint32_t insn; memcpy(&insn, m->secs[si].data + at, 4);
    int64_t disp = ((int64_t)to - (int64_t)at) / 4;
    insn = (insn & 0xFF00001Fu) | (((uint32_t)disp & 0x7FFFFu) << 5);
    memcpy(m->secs[si].data + at, &insn, 4);
}

static inline void me_emit_mov_imm64(MeBuilder *m, int si, int rd, uint64_t val) {
    if (val == 0) { me_emit_u32(m, si, 0xD2800000u | (uint32_t)rd); return; }
    if ((val >> 16) == 0xFFFFFFFFFFFFULL) {
        me_emit_u32(m, si, 0x92800000u | ((uint32_t)((uint16_t)~val) << 5) | (uint32_t)rd);
        return;
    }
    bool first = true;
    for (int sh = 0; sh < 64; sh += 16) {
        uint16_t part = (uint16_t)((val >> sh) & 0xFFFFu);
        if (part == 0 && !first) continue;
        me_emit_u32(m, si, (first ? 0xD2800000u : 0xF2800000u) | ((uint32_t)(sh / 16) << 21) | ((uint32_t)part << 5) | (uint32_t)rd);
        first = false;
    }
}

static inline void me_emit_fmov_d_imm64(MeBuilder *m, int si, int dd, uint64_t bits) {
    me_emit_mov_imm64(m, si, 12, bits);
    me_emit_u32(m, si, 0x9E670180u | (uint32_t)dd); /* fmov d<dd>, x12 */
}

/* Pack pure ASCII string (<= 15 bytes) into Swift 6 small-string (x0, x1) ABI words. */
static inline bool me_pack_small_ascii_string(const char *s, size_t len, uint64_t *out_lo, uint64_t *out_hi) {
    if ((!s && len) || !out_lo || !out_hi || len > 15) return false;
    for (size_t i = 0; i < len; i++) {
        if ((unsigned char)s[i] >= 0x80) return false;
    }
    uint8_t bytes[16];
    memset(bytes, 0, sizeof(bytes));
    if (len > 0) memcpy(bytes, s, len);
    bytes[15] = (uint8_t)(0xE0u | (uint8_t)len);
    uint64_t lo = 0, hi = 0;
    memcpy(&lo, bytes, 8);
    memcpy(&hi, bytes + 8, 8);
    *out_lo = lo;
    *out_hi = hi;
    return true;
}

/* Each group becomes one LC_LINKER_OPTION. The command owns its strings,
 * so a caller can reuse the argument vector immediately. */
static inline bool me_add_linker_option(MeBuilder *m, const char *const *args, size_t count) {
    if (!me_ok(m)) return false;
    if (!args || !count || count > (UINT32_MAX - sizeof(struct linker_option_command)) / 2)
        return me_fail(m, "invalid linker option group");
    size_t bytes = sizeof(struct linker_option_command);
    for (size_t i = 0; i < count; i++) {
        if (!args[i] || !*args[i]) return me_fail(m, "empty linker option");
        size_t n = strlen(args[i]) + 1;
        if (n > UINT32_MAX - bytes) return me_fail(m, "linker option too large");
        bytes += n;
    }
    bytes = me_align_up(bytes, 8);
    if (bytes > UINT32_MAX) return me_fail(m, "linker option too large");
    struct linker_option_command *command = calloc(1, bytes);
    if (!command) return me_fail(m, "cannot allocate linker option");
    command->cmd = LC_LINKER_OPTION;
    command->cmdsize = (uint32_t)bytes;
    command->count = (uint32_t)count;
    char *p = (char *)(command + 1);
    for (size_t i = 0; i < count; i++) {
        size_t len = strlen(args[i]) + 1;
        memcpy(p, args[i], len);
        p += len;
    }
    for (size_t i = 0; i < m->noptions; i++) {
        if (m->options[i]->cmdsize == bytes && !memcmp(m->options[i], command, bytes)) {
            free(command);
            return true;
        }
    }
    struct linker_option_command **options = me_grow(m->options, &m->cap_options,
                                                      m->noptions + 1, sizeof(*options), 4);
    if (!options) {
        free(command);
        return me_fail(m, "cannot grow linker option table");
    }
    m->options = options;
    m->options[m->noptions++] = command;
    return true;
}

static inline bool me_add_framework(MeBuilder *m, const char *name) {
    const char *args[] = {"-framework", name};
    return me_add_linker_option(m, args, 2);
}

static inline bool me_add_library(MeBuilder *m, const char *name) {
    if (!me_ok(m)) return false;
    if (!name || !*name || strlen(name) > UINT32_MAX - 3) return me_fail(m, "invalid library name");
    size_t n = strlen(name);
    char *arg = malloc(n + 3);
    if (!arg) return me_fail(m, "cannot allocate library name");
    memcpy(arg, "-l", 2);
    memcpy(arg + 2, name, n + 1);
    const char *args[] = {arg};
    bool ok = me_add_linker_option(m, args, 1);
    free(arg);
    return ok;
}

/* Mark existing inline data. The offset is relative to its section until
 * section addresses are assigned during serialization. */
static inline bool me_add_data_in_code(MeBuilder *m, int section, size_t offset, size_t length, uint16_t kind) {
    if (!me_ok(m)) return false;
    MeSec *s = me_section(m, section);
    if (!s) return false;
    if (s->is_zerofill || strcmp(s->segname, "__TEXT") || !length || length > UINT16_MAX ||
        offset > UINT32_MAX || offset > s->len || length > s->len - offset ||
        kind < DICE_KIND_DATA || kind > DICE_KIND_ABS_JUMP_TABLE32 ||
        (kind == DICE_KIND_JUMP_TABLE16 && (length & 1)) ||
        (kind >= DICE_KIND_JUMP_TABLE32 && (length & 3)) ||
        m->nranges >= UINT32_MAX / sizeof(struct data_in_code_entry))
        return me_fail(m, "invalid data in code range");
    for (size_t i = 0; i < m->nranges; i++) {
        if (m->ranges[i].section != section) continue;
        const struct data_in_code_entry *e = &m->ranges[i].entry;
        if (offset == e->offset && length == e->length && kind == e->kind) return true;
        if (offset < (size_t)e->offset + e->length && offset + length > e->offset)
            return me_fail(m, "overlapping data in code ranges");
    }
    MeDataRange *p = me_grow(m->ranges, &m->cap_ranges, m->nranges + 1, sizeof(*p), 8);
    if (!p) return me_fail(m, "cannot grow data in code table");
    m->ranges = p;
    MeDataRange *range = &m->ranges[m->nranges++];
    range->section = section;
    range->entry.offset = (uint32_t)offset;
    range->entry.length = (uint16_t)length;
    range->entry.kind = kind;
    return true;
}

static inline int me_range_order(const void *lhs, const void *rhs) {
    const struct data_in_code_entry *a = lhs, *b = rhs;
    return (a->offset > b->offset) - (a->offset < b->offset);
}

/* A paired relocation occupies one address. The prefix always precedes
 * its target, even when converting from ascending insertion order. */
static inline int me_relocation_order(const void *lhs, const void *rhs) {
    const struct relocation_info *a = lhs, *b = rhs;
    if (a->r_address != b->r_address) return a->r_address < b->r_address ? 1 : -1;
    bool first_a = a->r_type == ARM64_RELOC_SUBTRACTOR || a->r_type == ARM64_RELOC_ADDEND;
    bool first_b = b->r_type == ARM64_RELOC_SUBTRACTOR || b->r_type == ARM64_RELOC_ADDEND;
    return (int)first_b - (int)first_a;
}

static inline bool me_copy_relocations(const MeBuilder *m, const MeSec *s,
                                        struct relocation_info *out, const uint32_t *map) {
    bool ordered = true;
    /* A reverse traversal handles the common ascending case in linear time.
     * Restore the order within each pair and sort only if addresses mix. */
    bool ascending = s->nrels > 1 && s->rels[0].r_address < s->rels[s->nrels - 1].r_address;
    for (size_t i = 0; i < s->nrels; i++) {
        struct relocation_info r = s->rels[ascending ? s->nrels - 1 - i : i];
        size_t size = (size_t)1 << r.r_length;
        if (r.r_address < 0 || size > s->len || (size_t)r.r_address > s->len - size ||
            !me_reloc_format(r.r_type, r.r_pcrel, r.r_length, r.r_extern)) return false;
        if (r.r_extern) {
            if (r.r_symbolnum >= m->nsyms || r.r_type == ARM64_RELOC_ADDEND) return false;
            r.r_symbolnum = map[r.r_symbolnum];
        } else if (r.r_type != ARM64_RELOC_ADDEND && r.r_symbolnum > (uint32_t)m->nsecs) {
            return false;
        }
        out[i] = r;
        if (i && me_relocation_order(&out[i - 1], &out[i]) > 0) {
            if (out[i - 1].r_address != r.r_address) ordered = false;
            else { out[i] = out[i - 1]; out[i - 1] = r; }
        }
    }
    if (!ordered) qsort(out, s->nrels, sizeof(*out), me_relocation_order);
    for (size_t i = 0; i < s->nrels; i++) {
        const struct relocation_info *r = &out[i];
        if (i && out[i - 1].r_address == r->r_address) return false;
        if (r->r_type == ARM64_RELOC_SUBTRACTOR || r->r_type == ARM64_RELOC_ADDEND) {
            if (++i == s->nrels || out[i].r_address != r->r_address || out[i].r_length != r->r_length)
                return false;
            unsigned next = out[i].r_type;
            if (r->r_type == ARM64_RELOC_SUBTRACTOR) {
                if (next != ARM64_RELOC_UNSIGNED || r->r_pcrel || out[i].r_pcrel) return false;
            } else if (next != ARM64_RELOC_PAGE21 && next != ARM64_RELOC_PAGEOFF12 &&
                       next != ARM64_RELOC_BRANCH26) return false;
        }
    }
    return true;
}

/* Reserve an aligned slice before narrowing any on-disk offset. */
static inline bool me_reserve_file(size_t *cursor, size_t alignment, size_t bytes, uint32_t *offset) {
    size_t start = me_align_up(*cursor, alignment);
    if (start > UINT32_MAX || bytes > UINT32_MAX - start) return false;
    *offset = (uint32_t)start;
    *cursor = start + bytes;
    return true;
}

static inline bool me_write_obj_plat(MeBuilder *m, const char *path, uint32_t platform,
                                      uint32_t minos_ver, uint32_t sdk_ver) {
    if (!m || !path || !*path) return false;
    if (!me_ok(m) || !me_prepare_output(m, path, &platform, &minos_ver, &sdk_ver)) return false;
    if (!me_ok(m) || (platform != PLATFORM_MACOS && platform != PLATFORM_IOS &&
                      platform != PLATFORM_IOSSIMULATOR && platform != PLATFORM_TVOS && platform != PLATFORM_TVOSSIMULATOR) ||
        m->nranges > UINT32_MAX / sizeof(struct data_in_code_entry)) return false;

    size_t segment_size = sizeof(struct segment_command_64) + (size_t)m->nsecs * sizeof(struct section_64);
    size_t hdr_size = sizeof(struct mach_header_64) + segment_size + sizeof(struct build_version_command) +
                      sizeof(struct symtab_command) + sizeof(struct dysymtab_command);
    if (m->nranges) hdr_size += sizeof(struct linkedit_data_command);
    for (size_t i = 0; i < m->noptions; i++) {
        const struct linker_option_command *opt = m->options[i];
        if (!opt || opt->cmd != LC_LINKER_OPTION || opt->cmdsize < sizeof(*opt) || (opt->cmdsize & 7u) ||
            opt->cmdsize > UINT32_MAX - hdr_size) return false;
        hdr_size += opt->cmdsize;
    }

    /* The segment's file base need only be eight-byte aligned. Relative
     * section addresses must use the same alignment as debug relocations. */
    size_t cursor = me_align_up(hdr_size, 8), data_start = cursor, vm = 0;
    if (cursor > UINT32_MAX) return false;
    for (int i = 0; i < m->nsecs; i++) {
        MeSec *s = &m->secs[i];
        if (s->align_p2 > 31 || s->len > UINT32_MAX || s->nrels > UINT32_MAX / sizeof(*s->rels) ||
            s->nrels > s->cap_rels || (s->nrels && (!s->rels || s->is_zerofill)) ||
            (!s->is_zerofill && (s->len > s->cap || (s->len && !s->data)))) return false;
        size_t align = (size_t)1 << s->align_p2;
        vm = me_align_up(vm, align);
        if (vm == SIZE_MAX || s->len > SIZE_MAX - vm) return false;
        s->vmaddr = vm;
        vm += s->len;
        if (s->is_zerofill) {
            s->fileoff = 0;
        } else {
            size_t start = me_align_up(cursor - data_start, align);
            if (start > UINT32_MAX - data_start) return false;
            cursor = data_start + start;
            if (!me_reserve_file(&cursor, 1, s->len, &s->fileoff)) return false;
        }
    }
    size_t data_size = cursor - data_start;
    for (int i = 0; i < m->nsecs; i++) {
        MeSec *s = &m->secs[i];
        s->reloff = 0;
        if (s->nrels && !me_reserve_file(&cursor, 8, s->nrels * sizeof(*s->rels), &s->reloff))
            return false;
    }
    struct linkedit_data_command dice = { LC_DATA_IN_CODE, sizeof(dice), 0, 0 };
    if (m->nranges) {
        dice.datasize = (uint32_t)(m->nranges * sizeof(struct data_in_code_entry));
        if (!me_reserve_file(&cursor, 8, dice.datasize, &dice.dataoff)) return false;
    }

    /* Preserve insertion order within each of the three dysymtab groups. */
    size_t n = m->nsyms, strings = 1;
    uint32_t locals = 0, definitions = 0;
    for (size_t i = 0; i < n; i++) {
        const MeSym *sy = &m->syms[i];
        if (!sy->name || !*sy->name || sy->sec_idx < -1 || sy->sec_idx >= m->nsecs) return false;
        if (sy->sec_idx >= 0) {
            if (sy->sec_off > m->secs[sy->sec_idx].len) return false;
            if (sy->is_ext) definitions++;
            else locals++;
        }
        size_t length = strlen(sy->name) + 1;
        if (length > UINT32_MAX - strings) return false;
        strings += length;
    }
    strings = me_align_up(strings, 8);
    uint32_t symoff, stroff;
    if (!me_reserve_file(&cursor, 8, n * sizeof(struct nlist_64), &symoff) ||
        !me_reserve_file(&cursor, 8, strings, &stroff)) return false;

    uint32_t *map = malloc((n ? n : 1) * sizeof(*map));
    if (!map) return false;
    uint8_t *out = calloc(1, cursor);
    if (!out) { free(map); return false; }
    bool ok = false;
    struct mach_header_64 mh = {
        MH_MAGIC_64, CPU_TYPE_ARM64, CPU_SUBTYPE_ARM64_ALL, MH_OBJECT,
        4u + (uint32_t)m->noptions + (m->nranges != 0),
        (uint32_t)(hdr_size - sizeof(mh)),
        m->subsections_via_symbols ? MH_SUBSECTIONS_VIA_SYMBOLS : 0, 0
    };
    uint8_t *p = out;
    memcpy(p, &mh, sizeof(mh)); p += sizeof(mh);
    struct segment_command_64 seg = {0};
    seg.cmd = LC_SEGMENT_64;
    seg.cmdsize = (uint32_t)segment_size;
    seg.vmsize = vm;
    seg.fileoff = data_start;
    seg.filesize = data_size;
    seg.maxprot = 7; seg.initprot = 7;
    seg.nsects = (uint32_t)m->nsecs;
    memcpy(p, &seg, sizeof(seg)); p += sizeof(seg);
    for (int si = 0; si < m->nsecs; si++) {
        const MeSec *s = &m->secs[si];
        struct section_64 sh = {0};
        memcpy(sh.sectname, s->sectname, sizeof(sh.sectname));
        memcpy(sh.segname, s->segname, sizeof(sh.segname));
        sh.addr = s->vmaddr; sh.size = s->len;
        sh.offset = s->fileoff; sh.align = s->align_p2;
        sh.reloff = s->reloff; sh.nreloc = (uint32_t)s->nrels;
        sh.flags = s->flags;
        memcpy(p, &sh, sizeof(sh)); p += sizeof(sh);
    }

    struct build_version_command bv = { LC_BUILD_VERSION, sizeof(bv), platform, minos_ver, sdk_ver, 0 };
    memcpy(p, &bv, sizeof(bv)); p += sizeof(bv);
    if (m->nranges) {
        memcpy(p, &dice, sizeof(dice)); p += sizeof(dice);
        struct data_in_code_entry *entries = (struct data_in_code_entry *)(out + dice.dataoff);
        for (size_t i = 0; i < m->nranges; i++) {
            int si = m->ranges[i].section;
            if (si < 0 || si >= m->nsecs) goto done;
            const MeSec *s = &m->secs[si];
            struct data_in_code_entry entry = m->ranges[i].entry;
            if (s->vmaddr > UINT32_MAX - entry.offset || entry.offset > s->len ||
                entry.length > s->len - entry.offset) goto done;
            entry.offset += (uint32_t)s->vmaddr;
            entries[i] = entry;
        }
        qsort(entries, m->nranges, sizeof(*entries), me_range_order);
    }
    struct symtab_command st = { LC_SYMTAB, sizeof(st), symoff, (uint32_t)n, stroff, (uint32_t)strings };
    memcpy(p, &st, sizeof(st)); p += sizeof(st);
    struct dysymtab_command dst = {0};
    dst.cmd = LC_DYSYMTAB;
    dst.cmdsize = sizeof(dst);
    dst.nlocalsym = locals;
    dst.iextdefsym = locals;
    dst.nextdefsym = definitions;
    dst.iundefsym = locals + definitions;
    dst.nundefsym = (uint32_t)n - dst.iundefsym;
    memcpy(p, &dst, sizeof(dst)); p += sizeof(dst);
    for (size_t i = 0; i < m->noptions; i++) {
        memcpy(p, m->options[i], m->options[i]->cmdsize);
        p += m->options[i]->cmdsize;
    }
    if ((size_t)(p - out) != hdr_size) goto done;

    struct nlist_64 *symbols = (struct nlist_64 *)(out + symoff);
    uint32_t il = 0, ie = locals, iu = locals + definitions, strx = 1;
    for (size_t i = 0; i < n; i++) {
        const MeSym *sy = &m->syms[i];
        uint32_t ni = sy->sec_idx < 0 ? iu++ : sy->is_ext ? ie++ : il++;
        map[i] = ni;
        struct nlist_64 *nl = &symbols[ni];
        size_t len = strlen(sy->name) + 1;
        memcpy(out + stroff + strx, sy->name, len);
        nl->n_un.n_strx = strx;
        strx += (uint32_t)len;
        if (sy->sec_idx < 0) {
            nl->n_type = N_EXT | N_UNDF;
            nl->n_sect = NO_SECT;
            nl->n_desc = (uint16_t)(sy->is_weak_ref ? N_WEAK_REF : 0);
        } else {
            nl->n_type = N_SECT | (sy->is_ext ? N_EXT : 0) | (sy->is_private_ext ? N_PEXT : 0);
            nl->n_sect = (uint8_t)(sy->sec_idx + 1);
            nl->n_desc = (uint16_t)((sy->is_weak_def ? N_WEAK_DEF : 0) | (sy->is_alt_entry ? N_ALT_ENTRY : 0) |
                                    (me_is_kept(m, sy) ? N_NO_DEAD_STRIP : 0));
            nl->n_value = m->secs[sy->sec_idx].vmaddr + sy->sec_off;
        }
    }
    for (int si = 0; si < m->nsecs; si++) {
        const MeSec *s = &m->secs[si];
        if (!s->is_zerofill && s->len) memcpy(out + s->fileoff, s->data, s->len);
        if (s->nrels && !me_copy_relocations(m, s, (struct relocation_info *)(out + s->reloff), map))
            goto done;
    }
    FILE *f = fopen(path, "wb");
    if (f) {
        ok = fwrite(out, 1, cursor, f) == cursor;
        int error = errno;             /* of the write, if that failed: closing may succeed */
        if (fclose(f) != 0) ok = false;
        else errno = error;
    }
done:
    free(out);
    free(map);
    return ok;
}

static inline bool me_write_obj(MeBuilder *m, const char *path, uint32_t minos_ver, uint32_t sdk_ver) {
    return me_write_obj_plat(m, path, PLATFORM_MACOS, minos_ver, sdk_ver);
}

#endif
