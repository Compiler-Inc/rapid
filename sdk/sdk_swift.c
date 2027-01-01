#define _POSIX_C_SOURCE 200809L

#include "sdk_swift.h"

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

static uint64_t hash_mod_name(const char *mod, const char *name) {
    uint64_t h = fnv1a_init();
    h = fnv1a_bytes(h, mod, strlen(mod));
    uint8_t sep = 0;
    h = fnv1a_bytes(h, &sep, 1);
    h = fnv1a_bytes(h, name, strlen(name));
    return h;
}

static uint64_t hash_type_member(uint32_t type_idx, const char *member_name) {
    uint64_t h = fnv1a_init();
    h = fnv1a_bytes(h, &type_idx, sizeof(type_idx));
    uint8_t sep = 0;
    h = fnv1a_bytes(h, &sep, 1);
    h = fnv1a_bytes(h, member_name, strlen(member_name));
    return h;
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

const char *sdk_str(const SdkSwift *sdk, uint32_t off) {
    if (!sdk || !sdk->strtab || off >= sdk->strtab_size) return "";
    return sdk->strtab + off;
}

SdkSwift *sdk_open(const char *path) {
    if (!path) return NULL;
    int fd = open(path, O_RDONLY);
    if (fd < 0) return NULL;

    struct stat st;
    if (fstat(fd, &st) != 0 || st.st_size < (off_t)sizeof(SdkHeader)) {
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
    const SdkHeader *hdr = (const SdkHeader *)base;
    if (memcmp(hdr->magic, SDK_SWIFT_MAGIC, 5) != 0 || hdr->version != SDK_SWIFT_VERSION) {
        munmap(map, size);
        close(fd);
        return NULL;
    }

    bool ok = true;
    ok = ok && is_pow2(hdr->type_ht_cap);
    ok = ok && is_pow2(hdr->member_ht_cap);
    ok = ok && is_pow2(hdr->func_ht_cap);
    ok = ok && is_pow2(hdr->abi_ht_cap);
    ok = ok && span_ok(size, hdr->modules_off, hdr->nmodules, sizeof(SdkTableModule));
    ok = ok && span_ok(size, hdr->reexports_off, hdr->nreexports, sizeof(uint32_t));
    ok = ok && span_ok(size, hdr->types_off, hdr->ntypes, sizeof(SdkType));
    ok = ok && span_ok(size, hdr->members_off, hdr->nmembers, sizeof(SdkMember));
    ok = ok && span_ok(size, hdr->funcs_off, hdr->nfuncs, sizeof(SdkFunc));
    ok = ok && span_ok(size, hdr->abi_off, hdr->nabi, sizeof(SdkAbiEntry));
    ok = ok && span_ok(size, hdr->type_ht_off, hdr->type_ht_cap, sizeof(SdkHtSlot1));
    ok = ok && span_ok(size, hdr->member_ht_off, hdr->member_ht_cap, sizeof(SdkHtSlotN));
    ok = ok && span_ok(size, hdr->func_ht_off, hdr->func_ht_cap, sizeof(SdkHtSlotN));
    ok = ok && span_ok(size, hdr->abi_ht_off, hdr->abi_ht_cap, sizeof(SdkHtSlot1));
    ok = ok && span_ok(size, hdr->strtab_off, hdr->strtab_size, 1u);
    ok = ok && hdr->strtab_size > 0;
    if (ok && base[hdr->strtab_off + hdr->strtab_size - 1u] != '\0') ok = false;

    if (!ok) {
        munmap(map, size);
        close(fd);
        return NULL;
    }

    SdkSwift *sdk = (SdkSwift *)calloc(1, sizeof(*sdk));
    if (!sdk) {
        munmap(map, size);
        close(fd);
        return NULL;
    }

    sdk->base        = base;
    sdk->size        = size;
    sdk->fd          = fd;
    sdk->hdr         = hdr;
    sdk->modules     = (const SdkTableModule *)(base + hdr->modules_off);
    sdk->reexports   = (const uint32_t *)(base + hdr->reexports_off);
    sdk->types       = (const SdkType *)(base + hdr->types_off);
    sdk->members     = (const SdkMember *)(base + hdr->members_off);
    sdk->funcs       = (const SdkFunc *)(base + hdr->funcs_off);
    sdk->abi         = (const SdkAbiEntry *)(base + hdr->abi_off);
    sdk->type_ht     = (const SdkHtSlot1 *)(base + hdr->type_ht_off);
    sdk->member_ht   = (const SdkHtSlotN *)(base + hdr->member_ht_off);
    sdk->func_ht     = (const SdkHtSlotN *)(base + hdr->func_ht_off);
    sdk->abi_ht      = (const SdkHtSlot1 *)(base + hdr->abi_ht_off);
    sdk->strtab      = (const char *)(base + hdr->strtab_off);
    sdk->strtab_size = hdr->strtab_size;
    return sdk;
}

void sdk_close(SdkSwift *sdk) {
    if (!sdk) return;
    if (sdk->base && sdk->size) munmap((void *)sdk->base, sdk->size);
    if (sdk->fd >= 0) close(sdk->fd);
    free(sdk);
}

const SdkTableModule *sdk_swift_find_module(const SdkSwift *sdk, const char *mod, uint32_t *out_idx) {
    if (!sdk || !mod) return NULL;
    for (uint32_t i = 0; i < sdk->hdr->nmodules; i++) {
        if (strcmp(sdk_str(sdk, sdk->modules[i].name_off), mod) == 0) {
            if (out_idx) *out_idx = i;
            return &sdk->modules[i];
        }
    }
    return NULL;
}

const char *sdk_type_orig_module(const SdkSwift *sdk, const SdkType *t) {
    if (!sdk || !t) return "";
    if (t->orig_mod_off != 0) return sdk_str(sdk, t->orig_mod_off);
    if (t->mod_idx < sdk->hdr->nmodules)
        return sdk_str(sdk, sdk->modules[t->mod_idx].name_off);
    return "";
}

static const SdkType *find_type_direct(const SdkSwift *sdk, const char *mod, const char *name) {
    uint64_t h = hash_mod_name(mod, name);
    uint32_t mask = sdk->hdr->type_ht_cap - 1u;
    uint32_t hi = (uint32_t)(h >> 32);
    uint32_t idx = (uint32_t)h & mask;

    for (;;) {
        const SdkHtSlot1 *s = &sdk->type_ht[idx];
        if (s->index == SDK_SWIFT_EMPTY_SLOT) return NULL;
        if (s->hash_hi == hi && s->index < sdk->hdr->ntypes) {
            const SdkType *t = &sdk->types[s->index];
            if (t->mod_idx < sdk->hdr->nmodules &&
                strcmp(sdk_str(sdk, sdk->modules[t->mod_idx].name_off), mod) == 0 &&
                strcmp(sdk_str(sdk, t->full_name_off), name) == 0) {
                return t;
            }
        }
        idx = (idx + 1u) & mask;
    }
}

static const SdkType *find_type_rec(const SdkSwift *sdk, uint32_t mod_idx,
                                    const char *name, uint64_t *visited) {
    if (mod_idx >= sdk->hdr->nmodules) return NULL;
    if (mod_idx < 64) {
        uint64_t bit = 1ULL << mod_idx;
        if (*visited & bit) return NULL;
        *visited |= bit;
    }
    const SdkTableModule *m = &sdk->modules[mod_idx];
    const SdkType *t = find_type_direct(sdk, sdk_str(sdk, m->name_off), name);
    if (t) return t;
    for (uint32_t i = 0; i < m->reexport_count; i++) {
        uint32_t ri = m->reexport_start + i;
        if (ri >= sdk->hdr->nreexports) break;
        t = find_type_rec(sdk, sdk->reexports[ri], name, visited);
        if (t) return t;
    }
    return NULL;
}

const SdkType *sdk_find_type(const SdkSwift *sdk, const char *mod, const char *name) {
    if (!sdk || !mod || !name) return NULL;
    const SdkType *t = find_type_direct(sdk, mod, name);
    if (t) return t;
    uint32_t mod_idx = 0;
    if (!sdk_swift_find_module(sdk, mod, &mod_idx)) return NULL;
    uint64_t visited = (mod_idx < 64) ? (1ULL << mod_idx) : 0;
    const SdkTableModule *m = &sdk->modules[mod_idx];
    for (uint32_t i = 0; i < m->reexport_count; i++) {
        uint32_t ri = m->reexport_start + i;
        if (ri >= sdk->hdr->nreexports) break;
        t = find_type_rec(sdk, sdk->reexports[ri], name, &visited);
        if (t) return t;
    }
    return NULL;
}

const SdkMember *sdk_find_member_in_type(const SdkSwift *sdk, uint32_t type_idx,
                                         const char *member_name, size_t *out_count) {
    if (out_count) *out_count = 0;
    if (!sdk || !member_name || type_idx >= sdk->hdr->ntypes) return NULL;

    uint64_t h = hash_type_member(type_idx, member_name);
    uint32_t mask = sdk->hdr->member_ht_cap - 1u;
    uint32_t hi = (uint32_t)(h >> 32);
    uint32_t idx = (uint32_t)h & mask;

    for (;;) {
        const SdkHtSlotN *s = &sdk->member_ht[idx];
        if (s->start == SDK_SWIFT_EMPTY_SLOT) return NULL;
        if (s->hash_hi == hi && s->start < sdk->hdr->nmembers) {
            const SdkMember *m = &sdk->members[s->start];
            if (m->type_idx == type_idx &&
                strcmp(sdk_str(sdk, m->name_off), member_name) == 0 &&
                s->count <= sdk->hdr->nmembers - s->start) {
                if (out_count) *out_count = s->count;
                return m;
            }
        }
        idx = (idx + 1u) & mask;
    }
}

const SdkMember *sdk_find_members(const SdkSwift *sdk, const char *mod,
                                  const char *type_name, const char *member_name,
                                  size_t *out_count) {
    if (out_count) *out_count = 0;
    const SdkType *t = sdk_find_type(sdk, mod, type_name);
    if (!t) return NULL;
    uint32_t type_idx = (uint32_t)(t - sdk->types);
    return sdk_find_member_in_type(sdk, type_idx, member_name, out_count);
}

const SdkMember *sdk_find_member(const SdkSwift *sdk, const char *mod,
                                 const char *type_name, const char *member_name) {
    return sdk_find_members(sdk, mod, type_name, member_name, NULL);
}

const SdkMember *sdk_type_members(const SdkSwift *sdk, const SdkType *t, size_t *out_count) {
    if (out_count) *out_count = 0;
    if (!sdk || !t) return NULL;
    if (t->member_count == 0 || t->member_start >= sdk->hdr->nmembers) return NULL;
    if (t->member_count > sdk->hdr->nmembers - t->member_start) return NULL;
    if (out_count) *out_count = t->member_count;
    return &sdk->members[t->member_start];
}

static const SdkFunc *find_funcs_direct(const SdkSwift *sdk, const char *mod,
                                        const char *name, size_t *out_count) {
    uint64_t h = hash_mod_name(mod, name);
    uint32_t mask = sdk->hdr->func_ht_cap - 1u;
    uint32_t hi = (uint32_t)(h >> 32);
    uint32_t idx = (uint32_t)h & mask;

    for (;;) {
        const SdkHtSlotN *s = &sdk->func_ht[idx];
        if (s->start == SDK_SWIFT_EMPTY_SLOT) return NULL;
        if (s->hash_hi == hi && s->start < sdk->hdr->nfuncs) {
            const SdkFunc *f = &sdk->funcs[s->start];
            if (f->mod_idx < sdk->hdr->nmodules &&
                strcmp(sdk_str(sdk, sdk->modules[f->mod_idx].name_off), mod) == 0 &&
                strcmp(sdk_str(sdk, f->name_off), name) == 0 &&
                s->count <= sdk->hdr->nfuncs - s->start) {
                if (out_count) *out_count = s->count;
                return f;
            }
        }
        idx = (idx + 1u) & mask;
    }
}

static const SdkFunc *find_funcs_rec(const SdkSwift *sdk, uint32_t mod_idx,
                                     const char *name, size_t *out_count, uint64_t *visited) {
    if (mod_idx >= sdk->hdr->nmodules) return NULL;
    if (mod_idx < 64) {
        uint64_t bit = 1ULL << mod_idx;
        if (*visited & bit) return NULL;
        *visited |= bit;
    }
    const SdkTableModule *m = &sdk->modules[mod_idx];
    const SdkFunc *f = find_funcs_direct(sdk, sdk_str(sdk, m->name_off), name, out_count);
    if (f) return f;
    for (uint32_t i = 0; i < m->reexport_count; i++) {
        uint32_t ri = m->reexport_start + i;
        if (ri >= sdk->hdr->nreexports) break;
        f = find_funcs_rec(sdk, sdk->reexports[ri], name, out_count, visited);
        if (f) return f;
    }
    return NULL;
}

const SdkFunc *sdk_find_funcs(const SdkSwift *sdk, const char *mod,
                              const char *name, size_t *out_count) {
    if (out_count) *out_count = 0;
    if (!sdk || !mod || !name) return NULL;
    const SdkFunc *f = find_funcs_direct(sdk, mod, name, out_count);
    if (f) return f;
    uint32_t mod_idx = 0;
    if (!sdk_swift_find_module(sdk, mod, &mod_idx)) return NULL;
    uint64_t visited = (mod_idx < 64) ? (1ULL << mod_idx) : 0;
    const SdkTableModule *m = &sdk->modules[mod_idx];
    for (uint32_t i = 0; i < m->reexport_count; i++) {
        uint32_t ri = m->reexport_start + i;
        if (ri >= sdk->hdr->nreexports) break;
        f = find_funcs_rec(sdk, sdk->reexports[ri], name, out_count, &visited);
        if (f) return f;
    }
    return NULL;
}

const SdkFunc *sdk_find_func(const SdkSwift *sdk, const char *mod, const char *name) {
    return sdk_find_funcs(sdk, mod, name, NULL);
}

const SdkAbiEntry *sdk_find_abi(const SdkSwift *sdk, const char *key) {
    if (!sdk || !key) return NULL;
    uint64_t h = hash_str(key);
    uint32_t mask = sdk->hdr->abi_ht_cap - 1u;
    uint32_t hi = (uint32_t)(h >> 32);
    uint32_t idx = (uint32_t)h & mask;

    for (;;) {
        const SdkHtSlot1 *s = &sdk->abi_ht[idx];
        if (s->index == SDK_SWIFT_EMPTY_SLOT) return NULL;
        if (s->hash_hi == hi && s->index < sdk->hdr->nabi) {
            const SdkAbiEntry *e = &sdk->abi[s->index];
            if (strcmp(sdk_str(sdk, e->key_off), key) == 0) return e;
        }
        idx = (idx + 1u) & mask;
    }
}
