#define _POSIX_C_SOURCE 200809L

#include "sdk_swift_v2.h"

#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

static uint64_t fnv1a_bytes(uint64_t h, const void *data, size_t len) {
    const uint8_t *p = (const uint8_t *)data;
    for (size_t i = 0; i < len; i++) {
        h ^= (uint64_t)p[i];
        h *= 1099511628211ULL;
    }
    return h;
}

static uint64_t fnv1a_init(void) {
    return 14695981039346656037ULL;
}

static uint64_t hash_str(const char *s) {
    return fnv1a_bytes(fnv1a_init(), s, strlen(s));
}

static uint64_t hash_idx_name(uint32_t idx, const char *name) {
    uint64_t h = fnv1a_init();
    h = fnv1a_bytes(h, &idx, sizeof(idx));
    uint8_t sep = 0;
    h = fnv1a_bytes(h, &sep, 1);
    h = fnv1a_bytes(h, name, strlen(name));
    return h;
}

static uint64_t hash_u32(uint32_t idx) {
    return fnv1a_bytes(fnv1a_init(), &idx, sizeof(idx));
}

static bool is_pow2(uint32_t x) {
    return x != 0 && (x & (x - 1u)) == 0;
}

static bool span_ok(size_t total, uint32_t off, uint64_t count, size_t elem_size) {
    if ((uint64_t)off > (uint64_t)total) return false;
    if (count > 0 && elem_size > 0 && count > ((uint64_t)total - (uint64_t)off) / elem_size)
        return false;
    return true;
}

/* Fixed 256-module visited bitset (avoids heap alloc on hot lookup path). */
typedef struct VisitedSet {
    uint64_t bits[4];
} VisitedSet;

static bool visited_test_and_set(VisitedSet *v, uint32_t idx) {
    if (idx >= 256u) return false;
    uint64_t mask = 1ULL << (idx & 63u);
    uint64_t *word = &v->bits[idx >> 6];
    if (*word & mask) return true;
    *word |= mask;
    return false;
}

const char *sdk_v2_str(const SdkSwiftV2 *sdk, uint32_t off) {
    if (!sdk || !sdk->strtab || off >= sdk->strtab_size) return "";
    return sdk->strtab + off;
}

SdkSwiftV2 *sdk_v2_open(const char *path) {
    if (!path) return NULL;
    int fd = open(path, O_RDONLY);
    if (fd < 0) return NULL;

    struct stat st;
    if (fstat(fd, &st) != 0 || st.st_size < (off_t)sizeof(SdkV2Header)) {
        close(fd);
        return NULL;
    }

    size_t size = (size_t)st.st_size;
    void *map = mmap(NULL, size, PROT_READ, MAP_PRIVATE, fd, 0);
    if (map == MAP_FAILED) {
        close(fd);
        return NULL;
    }

    const uint8_t *base = (const uint8_t *)map;
    const SdkV2Header *hdr = (const SdkV2Header *)base;
    if (memcmp(hdr->magic, SDK_V2_MAGIC, 5) != 0 || hdr->version != SDK_V2_VERSION) {
        munmap(map, size);
        close(fd);
        return NULL;
    }

    bool ok = true;
    ok = ok && is_pow2(hdr->mod_ht_cap);
    ok = ok && is_pow2(hdr->type_ht_cap);
    ok = ok && is_pow2(hdr->member_ht_cap);
    ok = ok && is_pow2(hdr->func_ht_cap);
    ok = ok && is_pow2(hdr->objc_class_ht_cap);
    ok = ok && is_pow2(hdr->objc_prop_ht_cap);
    ok = ok && is_pow2(hdr->objc_sel_ht_cap);
    ok = ok && is_pow2(hdr->objc_csel_ht_cap);
    ok = ok && is_pow2(hdr->abi_ht_cap);

    ok = ok && span_ok(size, hdr->modules_off, hdr->nmodules, sizeof(SdkV2Module));
    ok = ok && span_ok(size, hdr->reexports_off, hdr->nreexports, sizeof(uint32_t));
    ok = ok && span_ok(size, hdr->types_off, hdr->ntypes, sizeof(SdkV2Type));
    ok = ok && span_ok(size, hdr->members_off, hdr->nmembers, sizeof(SdkV2Member));
    ok = ok && span_ok(size, hdr->funcs_off, hdr->nfuncs, sizeof(SdkV2Func));
    ok = ok && span_ok(size, hdr->objc_classes_off, hdr->nobjc_classes, sizeof(SdkV2ObjcClass));
    ok = ok && span_ok(size, hdr->objc_props_off, hdr->nobjc_props, sizeof(SdkV2ObjcProp));
    ok = ok && span_ok(size, hdr->objc_sels_off, hdr->nobjc_sels, sizeof(SdkV2ObjcSel));
    ok = ok && span_ok(size, hdr->objc_sel_by_name_off, hdr->nobjc_sels, sizeof(uint32_t));
    ok = ok && span_ok(size, hdr->abi_off, hdr->nabi, sizeof(SdkV2AbiEntry));

    ok = ok && span_ok(size, hdr->mod_ht_off, hdr->mod_ht_cap, sizeof(SdkV2HtSlot1));
    ok = ok && span_ok(size, hdr->type_ht_off, hdr->type_ht_cap, sizeof(SdkV2HtSlot1));
    ok = ok && span_ok(size, hdr->member_ht_off, hdr->member_ht_cap, sizeof(SdkV2HtSlotN));
    ok = ok && span_ok(size, hdr->func_ht_off, hdr->func_ht_cap, sizeof(SdkV2HtSlotN));
    ok = ok && span_ok(size, hdr->objc_class_ht_off, hdr->objc_class_ht_cap, sizeof(SdkV2HtSlot1));
    ok = ok && span_ok(size, hdr->objc_prop_ht_off, hdr->objc_prop_ht_cap, sizeof(SdkV2HtSlot1));
    ok = ok && span_ok(size, hdr->objc_sel_ht_off, hdr->objc_sel_ht_cap, sizeof(SdkV2HtSlotN));
    ok = ok && span_ok(size, hdr->objc_csel_ht_off, hdr->objc_csel_ht_cap, sizeof(SdkV2HtSlot1));
    ok = ok && span_ok(size, hdr->abi_ht_off, hdr->abi_ht_cap, sizeof(SdkV2HtSlot1));

    ok = ok && span_ok(size, hdr->strtab_off, hdr->strtab_size, 1u);
    ok = ok && hdr->strtab_size > 0;
    if (ok && base[hdr->strtab_off + hdr->strtab_size - 1u] != '\0') ok = false;

    const SdkV2LayoutSectionHeader *layout_hdr = NULL;
    if (ok && hdr->reserved1 != 0) {
        ok = span_ok(size, hdr->reserved1, 1u, sizeof(SdkV2LayoutSectionHeader));
        if (ok) {
            layout_hdr = (const SdkV2LayoutSectionHeader *)(base + hdr->reserved1);
            ok = memcmp(layout_hdr->magic, SDK_V2_LAYOUT_MAGIC, 4) == 0 &&
                 layout_hdr->version == SDK_V2_LAYOUT_VERSION &&
                 is_pow2(layout_hdr->layout_ht_cap) &&
                 is_pow2(layout_hdr->type_ht_cap) &&
                 span_ok(size, layout_hdr->layouts_off, layout_hdr->nlayouts, sizeof(SdkV2Layout)) &&
                 span_ok(size, layout_hdr->layout_ht_off, layout_hdr->layout_ht_cap, sizeof(SdkV2HtSlot1)) &&
                 span_ok(size, layout_hdr->type_ht_off, layout_hdr->type_ht_cap, sizeof(SdkV2HtSlot1));
        }
    }

    if (!ok) {
        munmap(map, size);
        close(fd);
        return NULL;
    }

    SdkSwiftV2 *sdk = (SdkSwiftV2 *)calloc(1, sizeof(*sdk));
    if (!sdk) {
        munmap(map, size);
        close(fd);
        return NULL;
    }

    sdk->base             = base;
    sdk->size             = size;
    sdk->fd               = fd;
    sdk->hdr              = hdr;
    sdk->modules          = (const SdkV2Module *)(base + hdr->modules_off);
    sdk->reexports        = (const uint32_t *)(base + hdr->reexports_off);
    sdk->types            = (const SdkV2Type *)(base + hdr->types_off);
    sdk->members          = (const SdkV2Member *)(base + hdr->members_off);
    sdk->funcs            = (const SdkV2Func *)(base + hdr->funcs_off);
    sdk->objc_classes     = (const SdkV2ObjcClass *)(base + hdr->objc_classes_off);
    sdk->objc_props       = (const SdkV2ObjcProp *)(base + hdr->objc_props_off);
    sdk->objc_sels        = (const SdkV2ObjcSel *)(base + hdr->objc_sels_off);
    sdk->objc_sel_by_name = (const uint32_t *)(base + hdr->objc_sel_by_name_off);
    sdk->abi              = (const SdkV2AbiEntry *)(base + hdr->abi_off);
    sdk->mod_ht           = (const SdkV2HtSlot1 *)(base + hdr->mod_ht_off);
    sdk->type_ht          = (const SdkV2HtSlot1 *)(base + hdr->type_ht_off);
    sdk->member_ht        = (const SdkV2HtSlotN *)(base + hdr->member_ht_off);
    sdk->func_ht          = (const SdkV2HtSlotN *)(base + hdr->func_ht_off);
    sdk->objc_class_ht    = (const SdkV2HtSlot1 *)(base + hdr->objc_class_ht_off);
    sdk->objc_prop_ht     = (const SdkV2HtSlot1 *)(base + hdr->objc_prop_ht_off);
    sdk->objc_sel_ht      = (const SdkV2HtSlotN *)(base + hdr->objc_sel_ht_off);
    sdk->objc_csel_ht     = (const SdkV2HtSlot1 *)(base + hdr->objc_csel_ht_off);
    sdk->abi_ht           = (const SdkV2HtSlot1 *)(base + hdr->abi_ht_off);
    sdk->strtab           = (const char *)(base + hdr->strtab_off);
    sdk->strtab_size      = hdr->strtab_size;
    if (layout_hdr) {
        sdk->layout_hdr     = layout_hdr;
        sdk->layouts        = (const SdkV2Layout *)(base + layout_hdr->layouts_off);
        sdk->layout_ht      = (const SdkV2HtSlot1 *)(base + layout_hdr->layout_ht_off);
        sdk->layout_type_ht = (const SdkV2HtSlot1 *)(base + layout_hdr->type_ht_off);
    }
    return sdk;
}

void sdk_v2_close(SdkSwiftV2 *sdk) {
    if (!sdk) return;
    if (sdk->base && sdk->size) munmap((void *)sdk->base, sdk->size);
    if (sdk->fd >= 0) close(sdk->fd);
    free(sdk);
}

const SdkV2Module *sdk_v2_find_module(const SdkSwiftV2 *sdk, const char *mod, uint32_t *out_idx) {
    if (!sdk || !mod) return NULL;
    uint64_t h = hash_str(mod);
    uint32_t mask = sdk->hdr->mod_ht_cap - 1u;
    uint32_t hi = (uint32_t)(h >> 32);
    uint32_t idx = (uint32_t)h & mask;

    for (;;) {
        const SdkV2HtSlot1 *s = &sdk->mod_ht[idx];
        if (s->index == SDK_V2_EMPTY_SLOT) return NULL;
        if (s->hash_hi == hi && s->index < sdk->hdr->nmodules) {
            const SdkV2Module *m = &sdk->modules[s->index];
            if (strcmp(sdk_v2_str(sdk, m->name_off), mod) == 0) {
                if (out_idx) *out_idx = s->index;
                return m;
            }
        }
        idx = (idx + 1u) & mask;
    }
}

const char *sdk_v2_type_module(const SdkSwiftV2 *sdk, const SdkV2Type *t) {
    if (!sdk || !t || t->mod_idx >= sdk->hdr->nmodules) return "";
    return sdk_v2_str(sdk, sdk->modules[t->mod_idx].name_off);
}

const char *sdk_v2_type_orig_module(const SdkSwiftV2 *sdk, const SdkV2Type *t) {
    if (!sdk || !t) return "";
    if (t->orig_mod_off != 0) return sdk_v2_str(sdk, t->orig_mod_off);
    return sdk_v2_type_module(sdk, t);
}

const SdkV2Type *sdk_v2_type_parent(const SdkSwiftV2 *sdk, const SdkV2Type *t) {
    if (!sdk || !t || t->parent_type_idx == SDK_V2_EMPTY_SLOT) return NULL;
    if (t->parent_type_idx >= sdk->hdr->ntypes) return NULL;
    return &sdk->types[t->parent_type_idx];
}

static const SdkV2Type *find_type_direct(const SdkSwiftV2 *sdk, uint32_t mod_idx, const char *name) {
    uint64_t h = hash_idx_name(mod_idx, name);
    uint32_t mask = sdk->hdr->type_ht_cap - 1u;
    uint32_t hi = (uint32_t)(h >> 32);
    uint32_t idx = (uint32_t)h & mask;

    for (;;) {
        const SdkV2HtSlot1 *s = &sdk->type_ht[idx];
        if (s->index == SDK_V2_EMPTY_SLOT) return NULL;
        if (s->hash_hi == hi && s->index < sdk->hdr->ntypes) {
            const SdkV2Type *t = &sdk->types[s->index];
            if (t->mod_idx == mod_idx &&
                strcmp(sdk_v2_str(sdk, t->full_name_off), name) == 0) {
                return t;
            }
        }
        idx = (idx + 1u) & mask;
    }
}

static const SdkV2Type *find_type_rec(const SdkSwiftV2 *sdk, uint32_t mod_idx,
                                      const char *name, VisitedSet *visited, uint32_t depth) {
    if (depth > 8u || mod_idx >= sdk->hdr->nmodules) return NULL;
    if (visited_test_and_set(visited, mod_idx)) return NULL;
    const SdkV2Type *t = find_type_direct(sdk, mod_idx, name);
    if (t) return t;
    const SdkV2Module *m = &sdk->modules[mod_idx];
    for (uint32_t i = 0; i < m->reexport_count; i++) {
        uint32_t ri = m->reexport_start + i;
        if (ri >= sdk->hdr->nreexports) break;
        t = find_type_rec(sdk, sdk->reexports[ri], name, visited, depth + 1u);
        if (t) return t;
    }
    return NULL;
}

const SdkV2Type *sdk_v2_find_type(const SdkSwiftV2 *sdk, const char *mod, const char *name) {
    if (!sdk || !mod || !name) return NULL;
    uint32_t mod_idx = 0;
    if (!sdk_v2_find_module(sdk, mod, &mod_idx)) return NULL;
    const SdkV2Type *t = find_type_direct(sdk, mod_idx, name);
    if (t) return t;
    VisitedSet visited = {{0, 0, 0, 0}};
    visited_test_and_set(&visited, mod_idx);
    const SdkV2Module *m = &sdk->modules[mod_idx];
    for (uint32_t i = 0; i < m->reexport_count; i++) {
        uint32_t ri = m->reexport_start + i;
        if (ri >= sdk->hdr->nreexports) break;
        t = find_type_rec(sdk, sdk->reexports[ri], name, &visited, 1u);
        if (t) return t;
    }
    return NULL;
}

const SdkV2Member *sdk_v2_find_member_in_type(const SdkSwiftV2 *sdk, uint32_t type_idx,
                                              const char *member_name, size_t *out_count) {
    if (out_count) *out_count = 0;
    if (!sdk || !member_name || type_idx >= sdk->hdr->ntypes) return NULL;

    uint64_t h = hash_idx_name(type_idx, member_name);
    uint32_t mask = sdk->hdr->member_ht_cap - 1u;
    uint32_t hi = (uint32_t)(h >> 32);
    uint32_t idx = (uint32_t)h & mask;

    for (;;) {
        const SdkV2HtSlotN *s = &sdk->member_ht[idx];
        if (s->start == SDK_V2_EMPTY_SLOT) return NULL;
        if (s->hash_hi == hi && s->start < sdk->hdr->nmembers) {
            const SdkV2Member *m = &sdk->members[s->start];
            if (m->type_idx == type_idx &&
                strcmp(sdk_v2_str(sdk, m->name_off), member_name) == 0 &&
                s->count <= sdk->hdr->nmembers - s->start) {
                if (out_count) *out_count = s->count;
                return m;
            }
        }
        idx = (idx + 1u) & mask;
    }
}

const SdkV2Member *sdk_v2_find_members(const SdkSwiftV2 *sdk, const char *mod,
                                       const char *type_name, const char *member_name,
                                       size_t *out_count) {
    if (out_count) *out_count = 0;
    const SdkV2Type *t = sdk_v2_find_type(sdk, mod, type_name);
    if (!t) return NULL;
    return sdk_v2_find_member_in_type(sdk, (uint32_t)(t - sdk->types), member_name, out_count);
}

const SdkV2Member *sdk_v2_find_member(const SdkSwiftV2 *sdk, const char *mod,
                                      const char *type_name, const char *member_name) {
    return sdk_v2_find_members(sdk, mod, type_name, member_name, NULL);
}

const SdkV2Member *sdk_v2_type_members(const SdkSwiftV2 *sdk, const SdkV2Type *t, size_t *out_count) {
    if (out_count) *out_count = 0;
    if (!sdk || !t) return NULL;
    if (t->member_count == 0 || t->member_start >= sdk->hdr->nmembers) return NULL;
    if (t->member_count > sdk->hdr->nmembers - t->member_start) return NULL;
    if (out_count) *out_count = t->member_count;
    return &sdk->members[t->member_start];
}

static const SdkV2Func *find_funcs_direct(const SdkSwiftV2 *sdk, uint32_t mod_idx,
                                          const char *name, size_t *out_count) {
    uint64_t h = hash_idx_name(mod_idx, name);
    uint32_t mask = sdk->hdr->func_ht_cap - 1u;
    uint32_t hi = (uint32_t)(h >> 32);
    uint32_t idx = (uint32_t)h & mask;

    for (;;) {
        const SdkV2HtSlotN *s = &sdk->func_ht[idx];
        if (s->start == SDK_V2_EMPTY_SLOT) return NULL;
        if (s->hash_hi == hi && s->start < sdk->hdr->nfuncs) {
            const SdkV2Func *f = &sdk->funcs[s->start];
            if (f->mod_idx == mod_idx &&
                strcmp(sdk_v2_str(sdk, f->name_off), name) == 0 &&
                s->count <= sdk->hdr->nfuncs - s->start) {
                if (out_count) *out_count = s->count;
                return f;
            }
        }
        idx = (idx + 1u) & mask;
    }
}

static const SdkV2Func *find_funcs_rec(const SdkSwiftV2 *sdk, uint32_t mod_idx,
                                       const char *name, size_t *out_count,
                                       VisitedSet *visited, uint32_t depth) {
    if (depth > 8u || mod_idx >= sdk->hdr->nmodules) return NULL;
    if (visited_test_and_set(visited, mod_idx)) return NULL;
    const SdkV2Func *f = find_funcs_direct(sdk, mod_idx, name, out_count);
    if (f) return f;
    const SdkV2Module *m = &sdk->modules[mod_idx];
    for (uint32_t i = 0; i < m->reexport_count; i++) {
        uint32_t ri = m->reexport_start + i;
        if (ri >= sdk->hdr->nreexports) break;
        f = find_funcs_rec(sdk, sdk->reexports[ri], name, out_count, visited, depth + 1u);
        if (f) return f;
    }
    return NULL;
}

const SdkV2Func *sdk_v2_find_funcs(const SdkSwiftV2 *sdk, const char *mod,
                                   const char *name, size_t *out_count) {
    if (out_count) *out_count = 0;
    if (!sdk || !mod || !name) return NULL;
    uint32_t mod_idx = 0;
    if (!sdk_v2_find_module(sdk, mod, &mod_idx)) return NULL;
    const SdkV2Func *f = find_funcs_direct(sdk, mod_idx, name, out_count);
    if (f) return f;
    VisitedSet visited = {{0, 0, 0, 0}};
    visited_test_and_set(&visited, mod_idx);
    const SdkV2Module *m = &sdk->modules[mod_idx];
    for (uint32_t i = 0; i < m->reexport_count; i++) {
        uint32_t ri = m->reexport_start + i;
        if (ri >= sdk->hdr->nreexports) break;
        f = find_funcs_rec(sdk, sdk->reexports[ri], name, out_count, &visited, 1u);
        if (f) return f;
    }
    return NULL;
}

const SdkV2Func *sdk_v2_find_func(const SdkSwiftV2 *sdk, const char *mod, const char *name) {
    return sdk_v2_find_funcs(sdk, mod, name, NULL);
}

const SdkV2ObjcClass *sdk_v2_find_objc_class(const SdkSwiftV2 *sdk, const char *name) {
    if (!sdk || !name) return NULL;
    uint64_t h = hash_str(name);
    uint32_t mask = sdk->hdr->objc_class_ht_cap - 1u;
    uint32_t hi = (uint32_t)(h >> 32);
    uint32_t idx = (uint32_t)h & mask;

    for (;;) {
        const SdkV2HtSlot1 *s = &sdk->objc_class_ht[idx];
        if (s->index == SDK_V2_EMPTY_SLOT) return NULL;
        if (s->hash_hi == hi && s->index < sdk->hdr->nobjc_classes) {
            const SdkV2ObjcClass *c = &sdk->objc_classes[s->index];
            if (strcmp(sdk_v2_str(sdk, c->name_off), name) == 0) return c;
        }
        idx = (idx + 1u) & mask;
    }
}

const SdkV2ObjcClass *sdk_v2_objc_superclass(const SdkSwiftV2 *sdk, const SdkV2ObjcClass *cls) {
    if (!sdk || !cls || cls->super_idx == SDK_V2_EMPTY_SLOT) return NULL;
    if (cls->super_idx >= sdk->hdr->nobjc_classes) return NULL;
    return &sdk->objc_classes[cls->super_idx];
}

bool sdk_v2_is_objc_subclass(const SdkSwiftV2 *sdk, const char *sub_name, const char *super_name) {
    if (!sdk || !sub_name || !super_name || !sub_name[0] || !super_name[0]) return false;
    const SdkV2ObjcClass *cls = sdk_v2_find_objc_class(sdk, sub_name);
    if (!cls) return false;
    if (strcmp(sub_name, super_name) == 0) return true;
    if (strcmp(super_name, "AnyObject") == 0) {
        return (cls->flags & SDK_V2_OBJC_FLAG_PROTOCOL) == 0 ||
               strcmp(sub_name, "NSObject") == 0;
    }

    uint32_t seen[32];
    uint32_t nseen = 0;
    const SdkV2ObjcClass *cur = cls;
    for (uint32_t depth = 0; cur && depth < 32u; depth++) {
        uint32_t cidx = (uint32_t)(cur - sdk->objc_classes);
        for (uint32_t i = 0; i < nseen; i++) {
            if (seen[i] == cidx) return false;
        }
        seen[nseen++] = cidx;

        const char *cname = sdk_v2_str(sdk, cur->name_off);
        if (strcmp(cname, super_name) == 0) return true;

        const char *sname = sdk_v2_str(sdk, cur->super_name_off);
        if (sname[0] && strcmp(sname, super_name) == 0) return true;

        if (cur->super_idx != SDK_V2_EMPTY_SLOT && cur->super_idx < sdk->hdr->nobjc_classes) {
            cur = &sdk->objc_classes[cur->super_idx];
        } else if (sname[0]) {
            cur = sdk_v2_find_objc_class(sdk, sname);
        } else {
            /* Non-protocol ObjC classes with no recorded superclass root at NSObject
             * (NSProxy is the distinct root class; NSObject itself carries FLAG_PROTOCOL
             * due to protocol/class name collision in RSWK2). */
            if (strcmp(super_name, "NSObject") == 0 &&
                (cur->flags & SDK_V2_OBJC_FLAG_PROTOCOL) == 0 &&
                strcmp(cname, "NSProxy") != 0) {
                return true;
            }
            break;
        }
    }
    return false;
}

static const SdkV2ObjcProp *find_objc_prop_direct(const SdkSwiftV2 *sdk, uint32_t class_idx,
                                                  const char *prop_name) {
    uint64_t h = hash_idx_name(class_idx, prop_name);
    uint32_t mask = sdk->hdr->objc_prop_ht_cap - 1u;
    uint32_t hi = (uint32_t)(h >> 32);
    uint32_t idx = (uint32_t)h & mask;

    for (;;) {
        const SdkV2HtSlot1 *s = &sdk->objc_prop_ht[idx];
        if (s->index == SDK_V2_EMPTY_SLOT) return NULL;
        if (s->hash_hi == hi && s->index < sdk->hdr->nobjc_props) {
            const SdkV2ObjcProp *p = &sdk->objc_props[s->index];
            if (p->class_idx == class_idx &&
                strcmp(sdk_v2_str(sdk, p->name_off), prop_name) == 0) {
                return p;
            }
        }
        idx = (idx + 1u) & mask;
    }
}

const SdkV2ObjcProp *sdk_v2_find_objc_prop(const SdkSwiftV2 *sdk, const char *class_name,
                                           const char *prop_name, bool walk_super) {
    if (!sdk || !class_name || !prop_name) return NULL;
    const SdkV2ObjcClass *cls = sdk_v2_find_objc_class(sdk, class_name);
    for (uint32_t hops = 0; cls && hops < 32u; hops++) {
        uint32_t cidx = (uint32_t)(cls - sdk->objc_classes);
        const SdkV2ObjcProp *p = find_objc_prop_direct(sdk, cidx, prop_name);
        if (p) return p;
        if (!walk_super) break;
        cls = sdk_v2_objc_superclass(sdk, cls);
    }
    return NULL;
}

static const SdkV2ObjcSel *find_objc_csel_direct(const SdkSwiftV2 *sdk, uint32_t class_idx,
                                                 const char *selector) {
    uint64_t h = hash_idx_name(class_idx, selector);
    uint32_t mask = sdk->hdr->objc_csel_ht_cap - 1u;
    uint32_t hi = (uint32_t)(h >> 32);
    uint32_t idx = (uint32_t)h & mask;

    for (;;) {
        const SdkV2HtSlot1 *s = &sdk->objc_csel_ht[idx];
        if (s->index == SDK_V2_EMPTY_SLOT) return NULL;
        if (s->hash_hi == hi && s->index < sdk->hdr->nobjc_sels) {
            const SdkV2ObjcSel *sel = &sdk->objc_sels[s->index];
            if (sel->class_idx == class_idx &&
                strcmp(sdk_v2_str(sdk, sel->name_off), selector) == 0) {
                return sel;
            }
        }
        idx = (idx + 1u) & mask;
    }
}

const SdkV2ObjcSel *sdk_v2_find_objc_class_selector(const SdkSwiftV2 *sdk, const char *class_name,
                                                     const char *selector, bool walk_super) {
    if (!sdk || !class_name || !selector) return NULL;
    const SdkV2ObjcClass *cls = sdk_v2_find_objc_class(sdk, class_name);
    for (uint32_t hops = 0; cls && hops < 32u; hops++) {
        uint32_t cidx = (uint32_t)(cls - sdk->objc_classes);
        const SdkV2ObjcSel *sel = find_objc_csel_direct(sdk, cidx, selector);
        if (sel) return sel;
        if (!walk_super) break;
        cls = sdk_v2_objc_superclass(sdk, cls);
    }
    return NULL;
}

const uint32_t *sdk_v2_find_objc_selectors(const SdkSwiftV2 *sdk, const char *selector,
                                           size_t *out_count) {
    if (out_count) *out_count = 0;
    if (!sdk || !selector) return NULL;
    uint64_t h = hash_str(selector);
    uint32_t mask = sdk->hdr->objc_sel_ht_cap - 1u;
    uint32_t hi = (uint32_t)(h >> 32);
    uint32_t idx = (uint32_t)h & mask;

    for (;;) {
        const SdkV2HtSlotN *s = &sdk->objc_sel_ht[idx];
        if (s->start == SDK_V2_EMPTY_SLOT) return NULL;
        if (s->hash_hi == hi && s->start < sdk->hdr->nobjc_sels &&
            s->count <= sdk->hdr->nobjc_sels - s->start) {
            uint32_t sel_idx = sdk->objc_sel_by_name[s->start];
            if (sel_idx < sdk->hdr->nobjc_sels &&
                strcmp(sdk_v2_str(sdk, sdk->objc_sels[sel_idx].name_off), selector) == 0) {
                if (out_count) *out_count = s->count;
                return &sdk->objc_sel_by_name[s->start];
            }
        }
        idx = (idx + 1u) & mask;
    }
}

const SdkV2ObjcProp *sdk_v2_objc_class_props(const SdkSwiftV2 *sdk, const SdkV2ObjcClass *cls,
                                             size_t *out_count) {
    if (out_count) *out_count = 0;
    if (!sdk || !cls || cls->prop_count == 0 || cls->prop_start >= sdk->hdr->nobjc_props) return NULL;
    if (cls->prop_count > sdk->hdr->nobjc_props - cls->prop_start) return NULL;
    if (out_count) *out_count = cls->prop_count;
    return &sdk->objc_props[cls->prop_start];
}

const SdkV2ObjcSel *sdk_v2_objc_class_sels(const SdkSwiftV2 *sdk, const SdkV2ObjcClass *cls,
                                            size_t *out_count) {
    if (out_count) *out_count = 0;
    if (!sdk || !cls || cls->sel_count == 0 || cls->sel_start >= sdk->hdr->nobjc_sels) return NULL;
    if (cls->sel_count > sdk->hdr->nobjc_sels - cls->sel_start) return NULL;
    if (out_count) *out_count = cls->sel_count;
    return &sdk->objc_sels[cls->sel_start];
}

const SdkV2AbiEntry *sdk_v2_find_abi(const SdkSwiftV2 *sdk, const char *key) {
    if (!sdk || !key) return NULL;
    uint64_t h = hash_str(key);
    uint32_t mask = sdk->hdr->abi_ht_cap - 1u;
    uint32_t hi = (uint32_t)(h >> 32);
    uint32_t idx = (uint32_t)h & mask;

    for (;;) {
        const SdkV2HtSlot1 *s = &sdk->abi_ht[idx];
        if (s->index == SDK_V2_EMPTY_SLOT) return NULL;
        if (s->hash_hi == hi && s->index < sdk->hdr->nabi) {
            const SdkV2AbiEntry *e = &sdk->abi[s->index];
            if (strcmp(sdk_v2_str(sdk, e->key_off), key) == 0) return e;
        }
        idx = (idx + 1u) & mask;
    }
}

uint32_t sdk_v2_layout_count(const SdkSwiftV2 *s) {
    if (!s || !s->layout_hdr) return 0;
    return s->layout_hdr->nlayouts;
}

const SdkV2Layout *sdk_v2_layout_at(const SdkSwiftV2 *s, uint32_t idx) {
    if (!s || !s->layout_hdr || idx >= s->layout_hdr->nlayouts) return NULL;
    return &s->layouts[idx];
}

static void fill_objc_class_layout(const SdkV2ObjcClass *cls, SdkV2Layout *out) {
    if (!out) return;
    out->mod_idx      = cls->mod_idx;
    out->type_idx     = SDK_V2_EMPTY_SLOT;
    out->name_off     = cls->name_off;
    out->size         = 8u;
    out->align        = 8u;
    out->stride       = 8u;
    out->is_pod       = 0u; /* non-trivial (ARC reference-counted) */
    out->is_resilient = 0u;
    out->flags        = SDK_V2_LAYOUT_FLAG_REFERENCE | SDK_V2_LAYOUT_FLAG_EXTRA_INHAB;
    out->reserved     = 0u;
}

bool sdk_v2_lookup_objc_layout(const SdkSwiftV2 *sdk, const char *name, SdkV2Layout *out) {
    if (!sdk || !name || !name[0]) return false;
    const SdkV2ObjcClass *cls = sdk_v2_find_objc_class(sdk, name);
    if (!cls) return false;
    fill_objc_class_layout(cls, out);
    return true;
}

bool sdk_v2_type_layout(const SdkSwiftV2 *s, uint32_t type_idx, SdkV2Layout *out) {
    if (!s || type_idx >= s->hdr->ntypes) return false;
    if (s->layout_hdr && s->layout_type_ht) {
        uint64_t h = hash_u32(type_idx);
        uint32_t mask = s->layout_hdr->type_ht_cap - 1u;
        uint32_t hi = (uint32_t)(h >> 32);
        uint32_t idx = (uint32_t)h & mask;

        for (;;) {
            const SdkV2HtSlot1 *slot = &s->layout_type_ht[idx];
            if (slot->index == SDK_V2_EMPTY_SLOT) break;
            if (slot->hash_hi == hi && slot->index < s->layout_hdr->nlayouts) {
                const SdkV2Layout *ly = &s->layouts[slot->index];
                if (ly->type_idx == type_idx) {
                    if (out) *out = *ly;
                    return true;
                }
            }
            idx = (idx + 1u) & mask;
        }
    }

    const SdkV2Type *t = &s->types[type_idx];
    if (t->objc_class_idx != SDK_V2_EMPTY_SLOT && t->objc_class_idx < s->hdr->nobjc_classes &&
        (t->kind == SDK_V2_TYPE_CLASS || strcmp(sdk_v2_str(s, t->name_off), "NSObject") == 0)) {
        fill_objc_class_layout(&s->objc_classes[t->objc_class_idx], out);
        if (out) out->type_idx = type_idx;
        return true;
    }
    return false;
}

static const SdkV2Layout *find_layout_direct(const SdkSwiftV2 *sdk, uint32_t mod_idx,
                                             const char *name) {
    uint64_t h = hash_idx_name(mod_idx, name);
    uint32_t mask = sdk->layout_hdr->layout_ht_cap - 1u;
    uint32_t hi = (uint32_t)(h >> 32);
    uint32_t idx = (uint32_t)h & mask;

    for (;;) {
        const SdkV2HtSlot1 *slot = &sdk->layout_ht[idx];
        if (slot->index == SDK_V2_EMPTY_SLOT) return NULL;
        if (slot->hash_hi == hi && slot->index < sdk->layout_hdr->nlayouts) {
            const SdkV2Layout *ly = &sdk->layouts[slot->index];
            if (ly->mod_idx == mod_idx &&
                strcmp(sdk_v2_str(sdk, ly->name_off), name) == 0) {
                return ly;
            }
        }
        idx = (idx + 1u) & mask;
    }
}

static const SdkV2Layout *find_layout_rec(const SdkSwiftV2 *sdk, uint32_t mod_idx,
                                          const char *name, VisitedSet *visited, uint32_t depth) {
    if (depth > 8u || mod_idx >= sdk->hdr->nmodules) return NULL;
    if (visited_test_and_set(visited, mod_idx)) return NULL;
    const SdkV2Layout *ly = find_layout_direct(sdk, mod_idx, name);
    if (ly) return ly;
    const SdkV2Module *m = &sdk->modules[mod_idx];
    for (uint32_t i = 0; i < m->reexport_count; i++) {
        uint32_t ri = m->reexport_start + i;
        if (ri >= sdk->hdr->nreexports) break;
        ly = find_layout_rec(sdk, sdk->reexports[ri], name, visited, depth + 1u);
        if (ly) return ly;
    }
    return NULL;
}

static bool sdk_v2_is_known_builtin_module(const char *mod);

bool sdk_v2_find_layout(const SdkSwiftV2 *s, const char *mod, const char *name, SdkV2Layout *out) {
    if (!s || !mod || !name) return false;
    uint32_t mod_idx = 0;
    if (!sdk_v2_find_module(s, mod, &mod_idx)) {
        if (sdk_v2_is_known_builtin_module(mod) && sdk_v2_builtin_layout(mod, name, out))
            return true;
        return false;
    }

    if (s->layout_hdr && s->layout_ht) {
        const SdkV2Layout *ly = find_layout_direct(s, mod_idx, name);
        if (ly) {
            if (out) *out = *ly;
            return true;
        }

        VisitedSet visited = {{0, 0, 0, 0}};
        visited_test_and_set(&visited, mod_idx);
        const SdkV2Module *m = &s->modules[mod_idx];
        for (uint32_t i = 0; i < m->reexport_count; i++) {
            uint32_t ri = m->reexport_start + i;
            if (ri >= s->hdr->nreexports) break;
            ly = find_layout_rec(s, s->reexports[ri], name, &visited, 1u);
            if (ly) {
                if (out) *out = *ly;
                return true;
            }
        }
    }

    /* Fallback: resolve type (following re-exports & orig_mod) and look up by type_idx. */
    const SdkV2Type *t = sdk_v2_find_type(s, mod, name);
    if (t) {
        uint32_t type_idx = (uint32_t)(t - s->types);
        if (sdk_v2_type_layout(s, type_idx, out)) return true;
    }

    /* Fallback: 8-byte ARC reference layout for non-protocol ObjC classes in RSWK2. */
    const SdkV2ObjcClass *cls = sdk_v2_find_objc_class(s, name);
    if (cls && ((cls->flags & SDK_V2_OBJC_FLAG_PROTOCOL) == 0 || strcmp(name, "NSObject") == 0)) {
        fill_objc_class_layout(cls, out);
        return true;
    }

    /* Fallback: verified built-in Swift 6.4.4 arm64 SDK type layout table. */
    if (sdk_v2_builtin_layout(mod, name, out)) {
        return true;
    }
    return false;
}
/* ---------- Verified built-in arm64 Swift 6.4.4 (iOS 27.3 / macOS 27.3) SDK table ---------- */

static const SdkV2BuiltinType k_sdk_v2_builtins[] = {
    { "Combine", "AnyCancellable", SDK_V2_TYPE_CLASS, 8u, 8u, 8u, 8u, 8u, 8u, 0u, 0u, SDK_V2_LAYOUT_FLAG_REFERENCE | SDK_V2_LAYOUT_FLAG_EXTRA_INHAB, "$s7Combine14AnyCancellableCMa", "Equatable,Hashable,Cancellable" },
    { "CoreGraphics", "CGAffineTransform", SDK_V2_TYPE_STRUCT, 48u, 8u, 48u, 49u, 8u, 56u, 1u, 0u, SDK_V2_LAYOUT_FLAG_POD, "$sSo17CGAffineTransformVMa", "Sendable,Equatable,Hashable,Codable" },
    { "CoreGraphics", "CGColor", SDK_V2_TYPE_CLASS, 8u, 8u, 8u, 8u, 8u, 8u, 0u, 0u, SDK_V2_LAYOUT_FLAG_REFERENCE | SDK_V2_LAYOUT_FLAG_EXTRA_INHAB, "$sSo10CGColorRefaMa", "Sendable,Equatable,Hashable,Codable" },
    { "CoreGraphics", "CGFloat", SDK_V2_TYPE_STRUCT, 8u, 8u, 8u, 9u, 8u, 16u, 1u, 0u, SDK_V2_LAYOUT_FLAG_POD, "$s12CoreGraphics7CGFloatVN", "Sendable,Equatable,Hashable,Comparable,Codable,CustomStringConvertible" },
    { "CoreGraphics", "CGPoint", SDK_V2_TYPE_STRUCT, 16u, 8u, 16u, 17u, 8u, 24u, 1u, 0u, SDK_V2_LAYOUT_FLAG_POD, "$sSo7CGPointVMa", "Sendable,Equatable,Hashable,Codable" },
    { "CoreGraphics", "CGRect", SDK_V2_TYPE_STRUCT, 32u, 8u, 32u, 33u, 8u, 40u, 1u, 0u, SDK_V2_LAYOUT_FLAG_POD, "$sSo6CGRectVMa", "Sendable,Equatable,Hashable,Codable" },
    { "CoreGraphics", "CGSize", SDK_V2_TYPE_STRUCT, 16u, 8u, 16u, 17u, 8u, 24u, 1u, 0u, SDK_V2_LAYOUT_FLAG_POD, "$sSo6CGSizeVMa", "Sendable,Equatable,Hashable,Codable" },
    { "CoreGraphics", "CGVector", SDK_V2_TYPE_STRUCT, 16u, 8u, 16u, 17u, 8u, 24u, 1u, 0u, SDK_V2_LAYOUT_FLAG_POD, "$sSo8CGVectorVMa", "Sendable,Equatable,Hashable,Codable" },
    { "Dispatch", "DispatchQoS", SDK_V2_TYPE_STRUCT, 16u, 8u, 16u, 16u, 8u, 16u, 1u, 1u, SDK_V2_LAYOUT_FLAG_POD | SDK_V2_LAYOUT_FLAG_RESILIENT | SDK_V2_LAYOUT_FLAG_EXTRA_INHAB, "$s8Dispatch0A3QoSVMa", "Sendable,Equatable" },
    { "Dispatch", "DispatchQueue", SDK_V2_TYPE_CLASS, 8u, 8u, 8u, 8u, 8u, 8u, 0u, 0u, SDK_V2_LAYOUT_FLAG_REFERENCE | SDK_V2_LAYOUT_FLAG_EXTRA_INHAB, "$sSo17OS_dispatch_queueCMa", "Sendable,Equatable,Hashable,CustomStringConvertible" },
    { "Dispatch", "DispatchTime", SDK_V2_TYPE_STRUCT, 8u, 8u, 8u, 9u, 8u, 16u, 1u, 1u, SDK_V2_LAYOUT_FLAG_POD | SDK_V2_LAYOUT_FLAG_RESILIENT, "$s8Dispatch0A4TimeVMa", "Sendable,Equatable,Comparable" },
    { "Dispatch", "DispatchTimeInterval", SDK_V2_TYPE_ENUM, 9u, 8u, 16u, 9u, 8u, 16u, 1u, 1u, SDK_V2_LAYOUT_FLAG_POD | SDK_V2_LAYOUT_FLAG_RESILIENT | SDK_V2_LAYOUT_FLAG_EXTRA_INHAB, "$s8Dispatch0A12TimeIntervalOMa", "Sendable,Equatable" },
    { "Foundation", "Bundle", SDK_V2_TYPE_CLASS, 8u, 8u, 8u, 8u, 8u, 8u, 0u, 0u, SDK_V2_LAYOUT_FLAG_REFERENCE | SDK_V2_LAYOUT_FLAG_EXTRA_INHAB, "$sSo8NSBundleCMa", "Sendable,Equatable,Hashable,CustomStringConvertible" },
    { "Foundation", "Calendar", SDK_V2_TYPE_STRUCT, 16u, 8u, 16u, 16u, 8u, 16u, 0u, 1u, SDK_V2_LAYOUT_FLAG_RESILIENT | SDK_V2_LAYOUT_FLAG_EXTRA_INHAB, "$s10Foundation8CalendarVMa", "Sendable,Equatable,Hashable,Codable,CustomStringConvertible" },
    { "Foundation", "CharacterSet", SDK_V2_TYPE_STRUCT, 8u, 8u, 8u, 8u, 8u, 8u, 0u, 1u, SDK_V2_LAYOUT_FLAG_RESILIENT | SDK_V2_LAYOUT_FLAG_EXTRA_INHAB, "$s10Foundation12CharacterSetVMa", "Sendable,Equatable,Hashable,Codable,CustomStringConvertible" },
    { "Foundation", "Data", SDK_V2_TYPE_STRUCT, 16u, 8u, 16u, 16u, 8u, 16u, 0u, 0u, SDK_V2_LAYOUT_FLAG_EXTRA_INHAB, "$s10Foundation4DataVN", "Sendable,Equatable,Hashable,Codable,CustomStringConvertible,Collection" },
    { "Foundation", "Date", SDK_V2_TYPE_STRUCT, 8u, 8u, 8u, 9u, 8u, 16u, 1u, 1u, SDK_V2_LAYOUT_FLAG_POD | SDK_V2_LAYOUT_FLAG_RESILIENT, "$s10Foundation4DateVMa", "Sendable,Equatable,Hashable,Comparable,Codable,CustomStringConvertible" },
    { "Foundation", "DateComponents", SDK_V2_TYPE_STRUCT, 283u, 8u, 288u, 283u, 8u, 288u, 0u, 1u, SDK_V2_LAYOUT_FLAG_RESILIENT | SDK_V2_LAYOUT_FLAG_EXTRA_INHAB, "$s10Foundation14DateComponentsVMa", "Sendable,Equatable,Hashable,Codable,CustomStringConvertible" },
    { "Foundation", "DateInterval", SDK_V2_TYPE_STRUCT, 16u, 8u, 16u, 17u, 8u, 24u, 1u, 1u, SDK_V2_LAYOUT_FLAG_POD | SDK_V2_LAYOUT_FLAG_RESILIENT, "$s10Foundation12DateIntervalVMa", "Sendable,Equatable,Hashable,Comparable,Codable,CustomStringConvertible" },
    { "Foundation", "Decimal", SDK_V2_TYPE_STRUCT, 20u, 4u, 20u, 21u, 4u, 24u, 1u, 1u, SDK_V2_LAYOUT_FLAG_POD | SDK_V2_LAYOUT_FLAG_RESILIENT, "$sSo9NSDecimalaMa", "Sendable,Equatable,Hashable,Comparable,Codable,CustomStringConvertible" },
    { "Foundation", "FileManager", SDK_V2_TYPE_CLASS, 8u, 8u, 8u, 8u, 8u, 8u, 0u, 0u, SDK_V2_LAYOUT_FLAG_REFERENCE | SDK_V2_LAYOUT_FLAG_EXTRA_INHAB, "$sSo13NSFileManagerCMa", "Equatable,Hashable,CustomStringConvertible" },
    { "Foundation", "HTTPURLResponse", SDK_V2_TYPE_CLASS, 8u, 8u, 8u, 8u, 8u, 8u, 0u, 0u, SDK_V2_LAYOUT_FLAG_REFERENCE | SDK_V2_LAYOUT_FLAG_EXTRA_INHAB, "$sSo17NSHTTPURLResponseCMa", "Sendable,Equatable,Hashable,CustomStringConvertible" },
    { "Foundation", "IndexPath", SDK_V2_TYPE_STRUCT, 17u, 8u, 24u, 17u, 8u, 24u, 0u, 1u, SDK_V2_LAYOUT_FLAG_RESILIENT | SDK_V2_LAYOUT_FLAG_EXTRA_INHAB, "$s10Foundation9IndexPathVMa", "Sendable,Equatable,Hashable,Comparable,Codable,CustomStringConvertible,Collection" },
    { "Foundation", "JSONDecoder", SDK_V2_TYPE_CLASS, 8u, 8u, 8u, 8u, 8u, 8u, 0u, 0u, SDK_V2_LAYOUT_FLAG_REFERENCE | SDK_V2_LAYOUT_FLAG_EXTRA_INHAB, "$s10Foundation11JSONDecoderCMa", "Sendable" },
    { "Foundation", "JSONDecoder.DateDecodingStrategy", SDK_V2_TYPE_ENUM, 17u, 8u, 24u, 17u, 8u, 24u, 0u, 1u, SDK_V2_LAYOUT_FLAG_RESILIENT | SDK_V2_LAYOUT_FLAG_EXTRA_INHAB, "$s10Foundation11JSONDecoderC20DateDecodingStrategyOMa", "Sendable" },
    { "Foundation", "JSONEncoder", SDK_V2_TYPE_CLASS, 8u, 8u, 8u, 8u, 8u, 8u, 0u, 0u, SDK_V2_LAYOUT_FLAG_REFERENCE | SDK_V2_LAYOUT_FLAG_EXTRA_INHAB, "$s10Foundation11JSONEncoderCMa", "Sendable" },
    { "Foundation", "JSONEncoder.DateEncodingStrategy", SDK_V2_TYPE_ENUM, 17u, 8u, 24u, 17u, 8u, 24u, 0u, 1u, SDK_V2_LAYOUT_FLAG_RESILIENT | SDK_V2_LAYOUT_FLAG_EXTRA_INHAB, "$s10Foundation11JSONEncoderC20DateEncodingStrategyOMa", "Sendable" },
    { "Foundation", "JSONEncoder.OutputFormatting", SDK_V2_TYPE_STRUCT, 8u, 8u, 8u, 9u, 8u, 16u, 1u, 1u, SDK_V2_LAYOUT_FLAG_POD | SDK_V2_LAYOUT_FLAG_RESILIENT, "$s10Foundation11JSONEncoderC16OutputFormattingVMa", "Sendable,Equatable,OptionSet,RawRepresentable" },
    { "Foundation", "Locale", SDK_V2_TYPE_STRUCT, 16u, 8u, 16u, 16u, 8u, 16u, 0u, 1u, SDK_V2_LAYOUT_FLAG_RESILIENT | SDK_V2_LAYOUT_FLAG_EXTRA_INHAB, "$s10Foundation6LocaleVMa", "Sendable,Equatable,Hashable,Codable,CustomStringConvertible" },
    { "Foundation", "NSRange", SDK_V2_TYPE_STRUCT, 16u, 8u, 16u, 17u, 8u, 24u, 1u, 0u, SDK_V2_LAYOUT_FLAG_POD, "$sSo8_NSRangeVMa", "Sendable,Equatable,Hashable,Codable,CustomStringConvertible" },
    { "Foundation", "Notification", SDK_V2_TYPE_STRUCT, 48u, 8u, 48u, 48u, 8u, 48u, 0u, 1u, SDK_V2_LAYOUT_FLAG_RESILIENT | SDK_V2_LAYOUT_FLAG_EXTRA_INHAB, "$s10Foundation12NotificationVMa", "Equatable,Hashable,CustomStringConvertible" },
    { "Foundation", "NotificationCenter", SDK_V2_TYPE_CLASS, 8u, 8u, 8u, 8u, 8u, 8u, 0u, 0u, SDK_V2_LAYOUT_FLAG_REFERENCE | SDK_V2_LAYOUT_FLAG_EXTRA_INHAB, "$sSo20NSNotificationCenterCMa", "Sendable,Equatable,Hashable,CustomStringConvertible" },
    { "Foundation", "PersonNameComponents", SDK_V2_TYPE_STRUCT, 8u, 8u, 8u, 8u, 8u, 8u, 0u, 1u, SDK_V2_LAYOUT_FLAG_RESILIENT | SDK_V2_LAYOUT_FLAG_EXTRA_INHAB, "$s10Foundation20PersonNameComponentsVMa", "Sendable,Equatable,Hashable,Codable,CustomStringConvertible" },
    { "Foundation", "TimeInterval", SDK_V2_TYPE_STRUCT, 8u, 8u, 8u, 9u, 8u, 16u, 1u, 0u, SDK_V2_LAYOUT_FLAG_POD, "$sSdN", "Sendable,Equatable,Hashable,Comparable,Codable,CustomStringConvertible" },
    { "Foundation", "TimeZone", SDK_V2_TYPE_STRUCT, 16u, 8u, 16u, 16u, 8u, 16u, 0u, 1u, SDK_V2_LAYOUT_FLAG_RESILIENT | SDK_V2_LAYOUT_FLAG_EXTRA_INHAB, "$s10Foundation8TimeZoneVMa", "Sendable,Equatable,Hashable,Codable,CustomStringConvertible" },
    { "Foundation", "Timer", SDK_V2_TYPE_CLASS, 8u, 8u, 8u, 8u, 8u, 8u, 0u, 0u, SDK_V2_LAYOUT_FLAG_REFERENCE | SDK_V2_LAYOUT_FLAG_EXTRA_INHAB, "$sSo7NSTimerCMa", "Equatable,Hashable,CustomStringConvertible" },
    { "Foundation", "URL", SDK_V2_TYPE_STRUCT, 16u, 8u, 16u, 16u, 8u, 16u, 0u, 1u, SDK_V2_LAYOUT_FLAG_RESILIENT | SDK_V2_LAYOUT_FLAG_EXTRA_INHAB, "$s10Foundation3URLVMa", "Sendable,Equatable,Hashable,Codable,CustomStringConvertible" },
    { "Foundation", "URLComponents", SDK_V2_TYPE_STRUCT, 154u, 8u, 160u, 154u, 8u, 160u, 0u, 1u, SDK_V2_LAYOUT_FLAG_RESILIENT | SDK_V2_LAYOUT_FLAG_EXTRA_INHAB, "$s10Foundation13URLComponentsVMa", "Sendable,Equatable,Hashable,Codable,CustomStringConvertible" },
    { "Foundation", "URLQueryItem", SDK_V2_TYPE_STRUCT, 32u, 8u, 32u, 32u, 8u, 32u, 0u, 1u, SDK_V2_LAYOUT_FLAG_RESILIENT | SDK_V2_LAYOUT_FLAG_EXTRA_INHAB, "$s10Foundation12URLQueryItemVMa", "Sendable,Equatable,Hashable,CustomStringConvertible" },
    { "Foundation", "URLRequest", SDK_V2_TYPE_STRUCT, 8u, 8u, 8u, 8u, 8u, 8u, 0u, 1u, SDK_V2_LAYOUT_FLAG_RESILIENT | SDK_V2_LAYOUT_FLAG_EXTRA_INHAB, "$s10Foundation10URLRequestVMa", "Sendable,Equatable,Hashable,CustomStringConvertible" },
    { "Foundation", "URLRequest.CachePolicy", SDK_V2_TYPE_ENUM, 8u, 8u, 8u, 9u, 8u, 16u, 1u, 0u, SDK_V2_LAYOUT_FLAG_POD, "$sSo23NSURLRequestCachePolicyVMa", "Sendable,Equatable,Hashable,RawRepresentable" },
    { "Foundation", "URLResponse", SDK_V2_TYPE_CLASS, 8u, 8u, 8u, 8u, 8u, 8u, 0u, 0u, SDK_V2_LAYOUT_FLAG_REFERENCE | SDK_V2_LAYOUT_FLAG_EXTRA_INHAB, "$sSo13NSURLResponseCMa", "Sendable,Equatable,Hashable,CustomStringConvertible" },
    { "Foundation", "URLSession", SDK_V2_TYPE_CLASS, 8u, 8u, 8u, 8u, 8u, 8u, 0u, 0u, SDK_V2_LAYOUT_FLAG_REFERENCE | SDK_V2_LAYOUT_FLAG_EXTRA_INHAB, "$sSo12NSURLSessionCMa", "Sendable,Equatable,Hashable,CustomStringConvertible" },
    { "Foundation", "UUID", SDK_V2_TYPE_STRUCT, 16u, 1u, 16u, 17u, 1u, 17u, 1u, 1u, SDK_V2_LAYOUT_FLAG_POD | SDK_V2_LAYOUT_FLAG_RESILIENT, "$s10Foundation4UUIDVMa", "Sendable,Equatable,Hashable,Comparable,Codable,CustomStringConvertible" },
    { "Foundation", "UserDefaults", SDK_V2_TYPE_CLASS, 8u, 8u, 8u, 8u, 8u, 8u, 0u, 0u, SDK_V2_LAYOUT_FLAG_REFERENCE | SDK_V2_LAYOUT_FLAG_EXTRA_INHAB, "$sSo14NSUserDefaultsCMa", "Equatable,Hashable,CustomStringConvertible" },
    { "Swift", "Any", SDK_V2_TYPE_STRUCT, 32u, 8u, 32u, 32u, 8u, 32u, 0u, 0u, SDK_V2_LAYOUT_FLAG_EXTRA_INHAB, "", "" },
    { "Swift", "AnyHashable", SDK_V2_TYPE_STRUCT, 40u, 8u, 40u, 40u, 8u, 40u, 0u, 0u, SDK_V2_LAYOUT_FLAG_EXTRA_INHAB, "$ss11AnyHashableVN", "Equatable,Hashable,CustomStringConvertible" },
    { "Swift", "AnyObject", SDK_V2_TYPE_CLASS, 8u, 8u, 8u, 8u, 8u, 8u, 0u, 0u, SDK_V2_LAYOUT_FLAG_REFERENCE | SDK_V2_LAYOUT_FLAG_EXTRA_INHAB, "", "" },
    { "Swift", "Bool", SDK_V2_TYPE_STRUCT, 1u, 1u, 1u, 1u, 1u, 1u, 1u, 0u, SDK_V2_LAYOUT_FLAG_POD | SDK_V2_LAYOUT_FLAG_EXTRA_INHAB, "$sSbN", "Sendable,Equatable,Hashable,Codable,CustomStringConvertible" },
    { "Swift", "Character", SDK_V2_TYPE_STRUCT, 16u, 8u, 16u, 16u, 8u, 16u, 0u, 0u, SDK_V2_LAYOUT_FLAG_EXTRA_INHAB, "$sSJN", "Sendable,Equatable,Hashable,Comparable,CustomStringConvertible" },
    { "Swift", "ClosedRange<Int>", SDK_V2_TYPE_STRUCT, 16u, 8u, 16u, 17u, 8u, 24u, 1u, 0u, SDK_V2_LAYOUT_FLAG_POD, "$sSNySiGN", "Sendable,Equatable,Hashable,Codable,CustomStringConvertible,Collection" },
    { "Swift", "CodingUserInfoKey", SDK_V2_TYPE_STRUCT, 16u, 8u, 16u, 16u, 8u, 16u, 0u, 0u, SDK_V2_LAYOUT_FLAG_EXTRA_INHAB, "$ss17CodingUserInfoKeyVMa", "Sendable,Equatable,Hashable,RawRepresentable" },
    { "Swift", "ContinuousClock", SDK_V2_TYPE_STRUCT, 0u, 1u, 1u, 1u, 1u, 1u, 1u, 0u, SDK_V2_LAYOUT_FLAG_POD, "$ss15ContinuousClockVMa", "Sendable,Clock" },
    { "Swift", "ContinuousClock.Instant", SDK_V2_TYPE_STRUCT, 16u, 8u, 16u, 17u, 8u, 24u, 1u, 1u, SDK_V2_LAYOUT_FLAG_POD | SDK_V2_LAYOUT_FLAG_RESILIENT, "$ss15ContinuousClockV7InstantVMa", "Sendable,Equatable,Hashable,Comparable,Codable" },
    { "Swift", "Double", SDK_V2_TYPE_STRUCT, 8u, 8u, 8u, 9u, 8u, 16u, 1u, 0u, SDK_V2_LAYOUT_FLAG_POD, "$sSdN", "Sendable,Equatable,Hashable,Comparable,Codable,CustomStringConvertible" },
    { "Swift", "Duration", SDK_V2_TYPE_STRUCT, 16u, 8u, 16u, 17u, 8u, 24u, 1u, 0u, SDK_V2_LAYOUT_FLAG_POD, "$ss8DurationVN", "Sendable,Equatable,Hashable,Comparable,Codable,CustomStringConvertible" },
    { "Swift", "Float", SDK_V2_TYPE_STRUCT, 4u, 4u, 4u, 5u, 4u, 8u, 1u, 0u, SDK_V2_LAYOUT_FLAG_POD, "$sSfN", "Sendable,Equatable,Hashable,Comparable,Codable,CustomStringConvertible" },
    { "Swift", "Int", SDK_V2_TYPE_STRUCT, 8u, 8u, 8u, 9u, 8u, 16u, 1u, 0u, SDK_V2_LAYOUT_FLAG_POD, "$sSiN", "Sendable,Equatable,Hashable,Comparable,Codable,CustomStringConvertible" },
    { "Swift", "Int16", SDK_V2_TYPE_STRUCT, 2u, 2u, 2u, 3u, 2u, 4u, 1u, 0u, SDK_V2_LAYOUT_FLAG_POD, "$ss5Int16VN", "Sendable,Equatable,Hashable,Comparable,Codable,CustomStringConvertible" },
    { "Swift", "Int32", SDK_V2_TYPE_STRUCT, 4u, 4u, 4u, 5u, 4u, 8u, 1u, 0u, SDK_V2_LAYOUT_FLAG_POD, "$ss5Int32VN", "Sendable,Equatable,Hashable,Comparable,Codable,CustomStringConvertible" },
    { "Swift", "Int64", SDK_V2_TYPE_STRUCT, 8u, 8u, 8u, 9u, 8u, 16u, 1u, 0u, SDK_V2_LAYOUT_FLAG_POD, "$ss5Int64VN", "Sendable,Equatable,Hashable,Comparable,Codable,CustomStringConvertible" },
    { "Swift", "Int8", SDK_V2_TYPE_STRUCT, 1u, 1u, 1u, 2u, 1u, 2u, 1u, 0u, SDK_V2_LAYOUT_FLAG_POD, "$ss4Int8VN", "Sendable,Equatable,Hashable,Comparable,Codable,CustomStringConvertible" },
    { "Swift", "ObjectIdentifier", SDK_V2_TYPE_STRUCT, 8u, 8u, 8u, 8u, 8u, 8u, 1u, 0u, SDK_V2_LAYOUT_FLAG_POD | SDK_V2_LAYOUT_FLAG_EXTRA_INHAB, "$sSON", "Sendable,Equatable,Hashable,Comparable" },
    { "Swift", "Range<Int>", SDK_V2_TYPE_STRUCT, 16u, 8u, 16u, 17u, 8u, 24u, 1u, 0u, SDK_V2_LAYOUT_FLAG_POD, "$sSnySiGN", "Sendable,Equatable,Hashable,Codable,CustomStringConvertible,Collection" },
    { "Swift", "Range<String.Index>", SDK_V2_TYPE_STRUCT, 16u, 8u, 16u, 17u, 8u, 24u, 1u, 0u, SDK_V2_LAYOUT_FLAG_POD, "$sSnySS5IndexVGN", "Sendable,Equatable,Hashable,CustomStringConvertible" },
    { "Swift", "StaticString", SDK_V2_TYPE_STRUCT, 17u, 8u, 24u, 18u, 8u, 24u, 1u, 0u, SDK_V2_LAYOUT_FLAG_POD, "$ss12StaticStringVN", "Sendable,CustomStringConvertible" },
    { "Swift", "String", SDK_V2_TYPE_STRUCT, 16u, 8u, 16u, 16u, 8u, 16u, 0u, 0u, SDK_V2_LAYOUT_FLAG_EXTRA_INHAB, "$sSSN", "Sendable,Equatable,Hashable,Comparable,Codable,CustomStringConvertible,Collection" },
    { "Swift", "Substring", SDK_V2_TYPE_STRUCT, 32u, 8u, 32u, 32u, 8u, 32u, 0u, 0u, SDK_V2_LAYOUT_FLAG_EXTRA_INHAB, "$sSsN", "Sendable,Equatable,Hashable,Comparable,CustomStringConvertible,Collection" },
    { "Swift", "SuspendingClock", SDK_V2_TYPE_STRUCT, 0u, 1u, 1u, 1u, 1u, 1u, 1u, 0u, SDK_V2_LAYOUT_FLAG_POD, "$ss15SuspendingClockVMa", "Sendable,Clock" },
    { "Swift", "SuspendingClock.Instant", SDK_V2_TYPE_STRUCT, 16u, 8u, 16u, 17u, 8u, 24u, 1u, 1u, SDK_V2_LAYOUT_FLAG_POD | SDK_V2_LAYOUT_FLAG_RESILIENT, "$ss15SuspendingClockV7InstantVMa", "Sendable,Equatable,Hashable,Comparable,Codable" },
    { "Swift", "TaskPriority", SDK_V2_TYPE_STRUCT, 1u, 1u, 1u, 2u, 1u, 2u, 1u, 0u, SDK_V2_LAYOUT_FLAG_POD, "$sScPMa", "Sendable,Equatable,Comparable,Codable,CustomStringConvertible,RawRepresentable" },
    { "Swift", "UInt", SDK_V2_TYPE_STRUCT, 8u, 8u, 8u, 9u, 8u, 16u, 1u, 0u, SDK_V2_LAYOUT_FLAG_POD, "$sSuN", "Sendable,Equatable,Hashable,Comparable,Codable,CustomStringConvertible" },
    { "Swift", "UInt16", SDK_V2_TYPE_STRUCT, 2u, 2u, 2u, 3u, 2u, 4u, 1u, 0u, SDK_V2_LAYOUT_FLAG_POD, "$ss6UInt16VN", "Sendable,Equatable,Hashable,Comparable,Codable,CustomStringConvertible" },
    { "Swift", "UInt32", SDK_V2_TYPE_STRUCT, 4u, 4u, 4u, 5u, 4u, 8u, 1u, 0u, SDK_V2_LAYOUT_FLAG_POD, "$ss6UInt32VN", "Sendable,Equatable,Hashable,Comparable,Codable,CustomStringConvertible" },
    { "Swift", "UInt64", SDK_V2_TYPE_STRUCT, 8u, 8u, 8u, 9u, 8u, 16u, 1u, 0u, SDK_V2_LAYOUT_FLAG_POD, "$ss6UInt64VN", "Sendable,Equatable,Hashable,Comparable,Codable,CustomStringConvertible" },
    { "Swift", "UInt8", SDK_V2_TYPE_STRUCT, 1u, 1u, 1u, 2u, 1u, 2u, 1u, 0u, SDK_V2_LAYOUT_FLAG_POD, "$ss5UInt8VN", "Sendable,Equatable,Hashable,Comparable,Codable,CustomStringConvertible" },
    { "Swift", "Unicode.Scalar", SDK_V2_TYPE_STRUCT, 4u, 4u, 4u, 5u, 4u, 8u, 1u, 0u, SDK_V2_LAYOUT_FLAG_POD, "$ss7UnicodeO6ScalarVN", "Sendable,Equatable,Hashable,Comparable,CustomStringConvertible" },
    { "SwiftUI", "Alignment", SDK_V2_TYPE_STRUCT, 16u, 8u, 16u, 17u, 8u, 24u, 1u, 0u, SDK_V2_LAYOUT_FLAG_POD, "$s7SwiftUI9AlignmentVN", "Sendable,Equatable" },
    { "SwiftUI", "Angle", SDK_V2_TYPE_STRUCT, 8u, 8u, 8u, 9u, 8u, 16u, 1u, 0u, SDK_V2_LAYOUT_FLAG_POD, "$s7SwiftUI5AngleVN", "Sendable,Equatable,Hashable,Comparable,Codable" },
    { "SwiftUI", "Animation", SDK_V2_TYPE_STRUCT, 8u, 8u, 8u, 8u, 8u, 8u, 0u, 0u, SDK_V2_LAYOUT_FLAG_EXTRA_INHAB, "$s7SwiftUI9AnimationVN", "Sendable,Equatable,Hashable,CustomStringConvertible" },
    { "SwiftUI", "AnyShape", SDK_V2_TYPE_STRUCT, 8u, 8u, 8u, 8u, 8u, 8u, 0u, 0u, SDK_V2_LAYOUT_FLAG_EXTRA_INHAB, "$s7SwiftUI8AnyShapeVN", "Sendable,View,Shape" },
    { "SwiftUI", "AnyTransition", SDK_V2_TYPE_STRUCT, 8u, 8u, 8u, 8u, 8u, 8u, 0u, 0u, SDK_V2_LAYOUT_FLAG_EXTRA_INHAB, "$s7SwiftUI13AnyTransitionVN", "" },
    { "SwiftUI", "AnyView", SDK_V2_TYPE_STRUCT, 8u, 8u, 8u, 8u, 8u, 8u, 0u, 0u, SDK_V2_LAYOUT_FLAG_EXTRA_INHAB, "$s7SwiftUI7AnyViewVN", "View" },
    { "SwiftUI", "Axis", SDK_V2_TYPE_ENUM, 1u, 1u, 1u, 1u, 1u, 1u, 1u, 0u, SDK_V2_LAYOUT_FLAG_POD | SDK_V2_LAYOUT_FLAG_EXTRA_INHAB, "$s7SwiftUI4AxisON", "Sendable,Equatable,Hashable,CustomStringConvertible,CaseIterable,RawRepresentable" },
    { "SwiftUI", "Axis.Set", SDK_V2_TYPE_STRUCT, 1u, 1u, 1u, 2u, 1u, 2u, 1u, 0u, SDK_V2_LAYOUT_FLAG_POD, "$s7SwiftUI4AxisO3SetVN", "Sendable,Equatable,OptionSet,RawRepresentable" },
    { "SwiftUI", "BlendMode", SDK_V2_TYPE_ENUM, 1u, 1u, 1u, 1u, 1u, 1u, 1u, 1u, SDK_V2_LAYOUT_FLAG_POD | SDK_V2_LAYOUT_FLAG_RESILIENT | SDK_V2_LAYOUT_FLAG_EXTRA_INHAB, "$s7SwiftUI9BlendModeOMa", "Sendable,Equatable,Hashable" },
    { "SwiftUI", "Capsule", SDK_V2_TYPE_STRUCT, 1u, 1u, 1u, 1u, 1u, 1u, 1u, 1u, SDK_V2_LAYOUT_FLAG_POD | SDK_V2_LAYOUT_FLAG_RESILIENT | SDK_V2_LAYOUT_FLAG_EXTRA_INHAB, "$s7SwiftUI7CapsuleVMa", "Sendable,View,Shape" },
    { "SwiftUI", "Circle", SDK_V2_TYPE_STRUCT, 0u, 1u, 1u, 1u, 1u, 1u, 1u, 0u, SDK_V2_LAYOUT_FLAG_POD, "$s7SwiftUI6CircleVN", "Sendable,View,Shape" },
    { "SwiftUI", "Color", SDK_V2_TYPE_STRUCT, 8u, 8u, 8u, 8u, 8u, 8u, 0u, 0u, SDK_V2_LAYOUT_FLAG_EXTRA_INHAB, "$s7SwiftUI5ColorVN", "Sendable,Equatable,Hashable,CustomStringConvertible,View" },
    { "SwiftUI", "ColorScheme", SDK_V2_TYPE_ENUM, 1u, 1u, 1u, 1u, 1u, 1u, 1u, 1u, SDK_V2_LAYOUT_FLAG_POD | SDK_V2_LAYOUT_FLAG_RESILIENT | SDK_V2_LAYOUT_FLAG_EXTRA_INHAB, "$s7SwiftUI11ColorSchemeOMa", "Sendable,Equatable,Hashable,CaseIterable" },
    { "SwiftUI", "ContentMode", SDK_V2_TYPE_ENUM, 1u, 1u, 1u, 1u, 1u, 1u, 1u, 0u, SDK_V2_LAYOUT_FLAG_POD | SDK_V2_LAYOUT_FLAG_EXTRA_INHAB, "$s7SwiftUI11ContentModeON", "Sendable,Equatable,Hashable,CaseIterable" },
    { "SwiftUI", "ControlSize", SDK_V2_TYPE_ENUM, 1u, 1u, 1u, 1u, 1u, 1u, 1u, 1u, SDK_V2_LAYOUT_FLAG_POD | SDK_V2_LAYOUT_FLAG_RESILIENT | SDK_V2_LAYOUT_FLAG_EXTRA_INHAB, "$s7SwiftUI11ControlSizeOMa", "Sendable,Equatable,Hashable,Comparable,CaseIterable" },
    { "SwiftUI", "Divider", SDK_V2_TYPE_STRUCT, 0u, 1u, 1u, 1u, 1u, 1u, 1u, 1u, SDK_V2_LAYOUT_FLAG_POD | SDK_V2_LAYOUT_FLAG_RESILIENT, "$s7SwiftUI7DividerVMa", "View" },
    { "SwiftUI", "Edge", SDK_V2_TYPE_ENUM, 1u, 1u, 1u, 1u, 1u, 1u, 1u, 0u, SDK_V2_LAYOUT_FLAG_POD | SDK_V2_LAYOUT_FLAG_EXTRA_INHAB, "$s7SwiftUI4EdgeON", "Sendable,Equatable,Hashable,CaseIterable,RawRepresentable" },
    { "SwiftUI", "Edge.Set", SDK_V2_TYPE_STRUCT, 1u, 1u, 1u, 2u, 1u, 2u, 1u, 0u, SDK_V2_LAYOUT_FLAG_POD, "$s7SwiftUI4EdgeO3SetVN", "Sendable,Equatable,OptionSet,RawRepresentable" },
    { "SwiftUI", "EdgeInsets", SDK_V2_TYPE_STRUCT, 32u, 8u, 32u, 33u, 8u, 40u, 1u, 0u, SDK_V2_LAYOUT_FLAG_POD, "$s7SwiftUI10EdgeInsetsVN", "Sendable,Equatable" },
    { "SwiftUI", "EmptyView", SDK_V2_TYPE_STRUCT, 0u, 1u, 1u, 1u, 1u, 1u, 1u, 0u, SDK_V2_LAYOUT_FLAG_POD, "$s7SwiftUI9EmptyViewVN", "Sendable,View" },
    { "SwiftUI", "Font", SDK_V2_TYPE_STRUCT, 8u, 8u, 8u, 8u, 8u, 8u, 0u, 0u, SDK_V2_LAYOUT_FLAG_EXTRA_INHAB, "$s7SwiftUI4FontVN", "Sendable,Equatable,Hashable" },
    { "SwiftUI", "Font.Design", SDK_V2_TYPE_ENUM, 1u, 1u, 1u, 1u, 1u, 1u, 1u, 1u, SDK_V2_LAYOUT_FLAG_POD | SDK_V2_LAYOUT_FLAG_RESILIENT | SDK_V2_LAYOUT_FLAG_EXTRA_INHAB, "$s7SwiftUI4FontV6DesignOMa", "Sendable,Equatable,Hashable" },
    { "SwiftUI", "Font.TextStyle", SDK_V2_TYPE_ENUM, 1u, 1u, 1u, 1u, 1u, 1u, 1u, 1u, SDK_V2_LAYOUT_FLAG_POD | SDK_V2_LAYOUT_FLAG_RESILIENT | SDK_V2_LAYOUT_FLAG_EXTRA_INHAB, "$s7SwiftUI4FontV9TextStyleOMa", "Sendable,Equatable,Hashable,Codable,CaseIterable" },
    { "SwiftUI", "Font.Weight", SDK_V2_TYPE_STRUCT, 8u, 8u, 8u, 9u, 8u, 16u, 1u, 0u, SDK_V2_LAYOUT_FLAG_POD, "$s7SwiftUI4FontV6WeightVN", "Sendable,Equatable,Hashable" },
    { "SwiftUI", "Gradient", SDK_V2_TYPE_STRUCT, 8u, 8u, 8u, 8u, 8u, 8u, 0u, 0u, SDK_V2_LAYOUT_FLAG_EXTRA_INHAB, "$s7SwiftUI8GradientVN", "Sendable,Equatable,Hashable" },
    { "SwiftUI", "Gradient.Stop", SDK_V2_TYPE_STRUCT, 16u, 8u, 16u, 16u, 8u, 16u, 0u, 0u, SDK_V2_LAYOUT_FLAG_EXTRA_INHAB, "$s7SwiftUI8GradientV4StopVN", "Sendable,Equatable,Hashable" },
    { "SwiftUI", "HorizontalAlignment", SDK_V2_TYPE_STRUCT, 8u, 8u, 8u, 9u, 8u, 16u, 1u, 0u, SDK_V2_LAYOUT_FLAG_POD, "$s7SwiftUI19HorizontalAlignmentVN", "Sendable,Equatable" },
    { "SwiftUI", "Image", SDK_V2_TYPE_STRUCT, 8u, 8u, 8u, 8u, 8u, 8u, 0u, 0u, SDK_V2_LAYOUT_FLAG_EXTRA_INHAB, "$s7SwiftUI5ImageVN", "Sendable,Equatable,View" },
    { "SwiftUI", "LayoutDirection", SDK_V2_TYPE_ENUM, 1u, 1u, 1u, 1u, 1u, 1u, 1u, 1u, SDK_V2_LAYOUT_FLAG_POD | SDK_V2_LAYOUT_FLAG_RESILIENT | SDK_V2_LAYOUT_FLAG_EXTRA_INHAB, "$s7SwiftUI15LayoutDirectionOMa", "Sendable,Equatable,Hashable,CaseIterable" },
    { "SwiftUI", "LocalizedStringKey", SDK_V2_TYPE_STRUCT, 32u, 8u, 32u, 32u, 8u, 32u, 0u, 0u, SDK_V2_LAYOUT_FLAG_EXTRA_INHAB, "$s7SwiftUI18LocalizedStringKeyVN", "Equatable" },
    { "SwiftUI", "Rectangle", SDK_V2_TYPE_STRUCT, 0u, 1u, 1u, 1u, 1u, 1u, 1u, 0u, SDK_V2_LAYOUT_FLAG_POD, "$s7SwiftUI9RectangleVN", "Sendable,View,Shape" },
    { "SwiftUI", "RoundedRectangle", SDK_V2_TYPE_STRUCT, 17u, 8u, 24u, 17u, 8u, 24u, 1u, 1u, SDK_V2_LAYOUT_FLAG_POD | SDK_V2_LAYOUT_FLAG_RESILIENT | SDK_V2_LAYOUT_FLAG_EXTRA_INHAB, "$s7SwiftUI16RoundedRectangleVMa", "Sendable,View,Shape" },
    { "SwiftUI", "Spacer", SDK_V2_TYPE_STRUCT, 9u, 8u, 16u, 10u, 8u, 16u, 1u, 0u, SDK_V2_LAYOUT_FLAG_POD, "$s7SwiftUI6SpacerVN", "Sendable,View" },
    { "SwiftUI", "Spring", SDK_V2_TYPE_STRUCT, 32u, 8u, 32u, 33u, 8u, 40u, 1u, 1u, SDK_V2_LAYOUT_FLAG_POD | SDK_V2_LAYOUT_FLAG_RESILIENT, "$s7SwiftUI6SpringVMa", "Sendable,Equatable,Hashable" },
    { "SwiftUI", "StrokeStyle", SDK_V2_TYPE_STRUCT, 40u, 8u, 40u, 40u, 8u, 40u, 0u, 0u, SDK_V2_LAYOUT_FLAG_EXTRA_INHAB, "$s7SwiftUI11StrokeStyleVN", "Sendable,Equatable" },
    { "SwiftUI", "Text", SDK_V2_TYPE_STRUCT, 32u, 8u, 32u, 32u, 8u, 32u, 0u, 0u, SDK_V2_LAYOUT_FLAG_EXTRA_INHAB, "$s7SwiftUI4TextVN", "Sendable,Equatable,View" },
    { "SwiftUI", "TextAlignment", SDK_V2_TYPE_ENUM, 1u, 1u, 1u, 1u, 1u, 1u, 1u, 0u, SDK_V2_LAYOUT_FLAG_POD | SDK_V2_LAYOUT_FLAG_EXTRA_INHAB, "$s7SwiftUI13TextAlignmentON", "Sendable,Equatable,Hashable,CaseIterable" },
    { "SwiftUI", "Transaction", SDK_V2_TYPE_STRUCT, 8u, 8u, 8u, 8u, 8u, 8u, 0u, 0u, SDK_V2_LAYOUT_FLAG_EXTRA_INHAB, "$s7SwiftUI11TransactionVN", "" },
    { "SwiftUI", "UnitPoint", SDK_V2_TYPE_STRUCT, 16u, 8u, 16u, 17u, 8u, 24u, 1u, 0u, SDK_V2_LAYOUT_FLAG_POD, "$s7SwiftUI9UnitPointVN", "Sendable,Equatable,Hashable,Codable" },
    { "SwiftUI", "VerticalAlignment", SDK_V2_TYPE_STRUCT, 8u, 8u, 8u, 9u, 8u, 16u, 1u, 0u, SDK_V2_LAYOUT_FLAG_POD, "$s7SwiftUI17VerticalAlignmentVN", "Sendable,Equatable" },
    { "SwiftUI", "Visibility", SDK_V2_TYPE_ENUM, 1u, 1u, 1u, 1u, 1u, 1u, 1u, 0u, SDK_V2_LAYOUT_FLAG_POD | SDK_V2_LAYOUT_FLAG_EXTRA_INHAB, "$s7SwiftUI10VisibilityON", "Sendable,Equatable,Hashable,CaseIterable" },
};

static const size_t k_sdk_v2_builtin_count =
    sizeof(k_sdk_v2_builtins) / sizeof(k_sdk_v2_builtins[0]);

static bool sdk_v2_is_known_builtin_module(const char *mod) {
    if (!mod || !mod[0]) return false;
    static const char *const k_mods[] = {
        "Combine", "CoreFoundation", "CoreGraphics", "Dispatch", "Foundation",
        "ObjectiveC", "Swift", "SwiftUI", "SwiftUICore", "_Concurrency", NULL
    };
    for (size_t i = 0; k_mods[i]; i++) {
        if (strcmp(mod, k_mods[i]) == 0) return true;
    }
    return false;
}

static const SdkV2BuiltinType *builtin_bsearch(const char *mod, const char *name) {
    size_t lo = 0, hi = k_sdk_v2_builtin_count;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2u;
        const SdkV2BuiltinType *e = &k_sdk_v2_builtins[mid];
        int c = strcmp(e->module, mod);
        if (c == 0) c = strcmp(e->name, name);
        if (c < 0) lo = mid + 1u;
        else if (c > 0) hi = mid;
        else return e;
    }
    return NULL;
}

static void fill_builtin_layout(const SdkV2BuiltinType *e, SdkV2Layout *out) {
    if (!out || !e) return;
    out->mod_idx      = 0u;
    out->type_idx     = SDK_V2_EMPTY_SLOT;
    out->name_off     = 0u;
    out->size         = e->size;
    out->align        = e->align;
    out->stride       = e->stride;
    out->is_pod       = e->is_pod;
    out->is_resilient = e->is_resilient;
    out->flags        = e->flags;
    out->reserved     = 0u;
}

size_t sdk_v2_builtin_type_count(void) {
    return k_sdk_v2_builtin_count;
}

const SdkV2BuiltinType *sdk_v2_builtin_type_at(size_t idx) {
    if (idx >= k_sdk_v2_builtin_count) return NULL;
    return &k_sdk_v2_builtins[idx];
}

const SdkV2BuiltinType *sdk_v2_find_builtin_type(const char *mod, const char *name) {
    if (!name || !name[0]) return NULL;

    /* Handle qualified "Module.Type" when mod is omitted. */
    if (!mod || !mod[0]) {
        const char *dot = strchr(name, '.');
        if (dot && dot > name && dot[1] != '\0') {
            size_t mlen = (size_t)(dot - name);
            if (mlen < 64u) {
                char mbuf[64];
                memcpy(mbuf, name, mlen);
                mbuf[mlen] = '\0';
                if (sdk_v2_is_known_builtin_module(mbuf)) {
                    const SdkV2BuiltinType *q = sdk_v2_find_builtin_type(mbuf, dot + 1);
                    if (q) return q;
                }
            }
        }
        for (size_t i = 0; i < k_sdk_v2_builtin_count; i++) {
            if (strcmp(k_sdk_v2_builtins[i].name, name) == 0)
                return &k_sdk_v2_builtins[i];
        }
        return NULL;
    }

    const SdkV2BuiltinType *e = builtin_bsearch(mod, name);
    if (e) return e;

    /* Canonical Swift module re-exports / overlays. */
    if (strcmp(mod, "SwiftUICore") == 0) return builtin_bsearch("SwiftUI", name);
    if (strcmp(mod, "_Concurrency") == 0) return builtin_bsearch("Swift", name);
    if (strcmp(mod, "Foundation") == 0) {
        e = builtin_bsearch("CoreGraphics", name);
        if (e) return e;
        return builtin_bsearch("Swift", name);
    }
    if (strcmp(mod, "CoreFoundation") == 0) return builtin_bsearch("CoreGraphics", name);
    if (strcmp(mod, "ObjectiveC") == 0) return builtin_bsearch("Foundation", name);
    if (strcmp(mod, "Swift") == 0 && strcmp(name, "NSRange") == 0)
        return builtin_bsearch("Foundation", "NSRange");
    return NULL;
}

bool sdk_v2_builtin_layout(const char *mod, const char *name, SdkV2Layout *out) {
    const SdkV2BuiltinType *e = sdk_v2_find_builtin_type(mod, name);
    if (!e) return false;
    fill_builtin_layout(e, out);
    return true;
}

static bool proto_csv_contains(const char *csv, const char *proto) {
    if (!csv || !csv[0] || !proto || !proto[0]) return false;
    if (strncmp(proto, "Swift.", 6) == 0 && proto[6] != '\0') proto += 6;
    size_t plen = strlen(proto);
    const char *p = csv;
    while (*p) {
        while (*p == ' ' || *p == ',') p++;
        if (!*p) break;
        const char *start = p;
        while (*p && *p != ',') p++;
        const char *end = p;
        while (end > start && end[-1] == ' ') end--;
        if ((size_t)(end - start) == plen && memcmp(start, proto, plen) == 0)
            return true;
        if (*p == ',') p++;
    }
    return false;
}

bool sdk_v2_builtin_conforms(const char *mod, const char *name, const char *proto) {
    const SdkV2BuiltinType *e = sdk_v2_find_builtin_type(mod, name);
    if (!e) return false;
    return proto_csv_contains(e->conformances, proto);
}

const char *sdk_v2_builtin_metadata_sym(const char *mod, const char *name) {
    const SdkV2BuiltinType *e = sdk_v2_find_builtin_type(mod, name);
    if (!e) return "";
    return e->metadata_sym ? e->metadata_sym : "";
}

