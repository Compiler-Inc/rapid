#define _POSIX_C_SOURCE 200809L
#define _DARWIN_C_SOURCE
#include "build_cache.h"
#include "../compiler/lexer.h"
#include "../compiler/parser.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

/* Streaming digests */

/* Both paths hash the same byte stream, including inputs larger than a
 * single 32-bit update. The portable implementation is also regression tested. */
#if defined(__MACH__) && defined(__has_include) && !defined(RAPIDC_BC_PORTABLE)
#if __has_include(<CommonCrypto/CommonDigest.h>)
#include <CommonCrypto/CommonDigest.h>
#define BC_SYSTEM_HASH 1
#endif
#endif

#ifdef BC_SYSTEM_HASH
typedef CC_SHA256_CTX BCSha;

static void bc_sha_init(BCSha *s) {
    CC_SHA256_Init(s);
}

static void bc_sha_update(BCSha *s, const void *data, size_t size) {
    const uint8_t *p = data;
    while (size) {
        CC_LONG n = size > UINT32_MAX ? UINT32_MAX : (CC_LONG)size;
        CC_SHA256_Update(s, p, n);
        p += n;
        size -= n;
    }
}

static BCDigest bc_sha_finish(BCSha *s) {
    BCDigest result;
    CC_SHA256_Final(result.bytes, s);
    return result;
}
#else
typedef struct {
    uint32_t words[8];
    uint64_t count;
    uint8_t block[64];
} BCSha;

static uint32_t bc_get_be32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | p[3];
}

static void bc_put_be32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static void bc_put_be64(uint8_t *p, uint64_t v) {
    bc_put_be32(p, (uint32_t)(v >> 32));
    bc_put_be32(p + 4, (uint32_t)v);
}

static uint32_t bc_rotr(uint32_t v, unsigned n) {
    return (v >> n) | (v << (32 - n));
}

static void bc_sha256_block(uint32_t h[8], const uint8_t block[64]) {
    static const uint32_t k[64] = {
        0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5,
        0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
        0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3,
        0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
        0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc,
        0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
        0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7,
        0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
        0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13,
        0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
        0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3,
        0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
        0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5,
        0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
        0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208,
        0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2
    };
    uint32_t w[64];
    for (unsigned i = 0; i < 16; ++i) w[i] = bc_get_be32(block + 4 * i);
    for (unsigned i = 16; i < 64; ++i) {
        uint32_t x = w[i - 15], y = w[i - 2];
        uint32_t s0 = bc_rotr(x, 7) ^ bc_rotr(x, 18) ^ (x >> 3);
        uint32_t s1 = bc_rotr(y, 17) ^ bc_rotr(y, 19) ^ (y >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = h[0], b = h[1], c = h[2], d = h[3];
    uint32_t e = h[4], f = h[5], g = h[6], z = h[7];
    for (unsigned i = 0; i < 64; ++i) {
        uint32_t s1 = bc_rotr(e, 6) ^ bc_rotr(e, 11) ^ bc_rotr(e, 25);
        uint32_t s0 = bc_rotr(a, 2) ^ bc_rotr(a, 13) ^ bc_rotr(a, 22);
        uint32_t t1 = z + s1 + ((e & f) ^ (~e & g)) + k[i] + w[i];
        uint32_t t2 = s0 + ((a & b) ^ (a & c) ^ (b & c));
        z = g; g = f; f = e; e = d + t1;
        d = c; c = b; b = a; a = t1 + t2;
    }
    h[0] += a; h[1] += b; h[2] += c; h[3] += d;
    h[4] += e; h[5] += f; h[6] += g; h[7] += z;
}

static void bc_sha_init(BCSha *s) {
    *s = (BCSha){.words = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                           0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19}};
}

static void bc_sha_update(BCSha *s, const void *data, size_t size) {
    if (!size) return;
    const uint8_t *p = data;
    size_t used = s->count % 64u;
    s->count += size;
    if (used) {
        size_t n = size < 64 - used ? size : 64 - used;
        memcpy(s->block + used, p, n);
        if (used + n < 64) return;
        bc_sha256_block(s->words, s->block);
        p += n;
        size -= n;
    }
    while (size >= 64) {
        bc_sha256_block(s->words, p);
        p += 64;
        size -= 64;
    }
    if (size) memcpy(s->block, p, size);
}

static BCDigest bc_sha_finish(BCSha *s) {
    size_t n = s->count % 64u;
    s->block[n++] = 0x80;
    if (n > 56) {
        memset(s->block + n, 0, 64 - n);
        bc_sha256_block(s->words, s->block);
        n = 0;
    }
    memset(s->block + n, 0, 56 - n);
    bc_put_be64(s->block + 56, 8 * s->count);
    bc_sha256_block(s->words, s->block);
    BCDigest result;
    for (size_t i = 0; i < 8; ++i) bc_put_be32(result.bytes + 4*i, s->words[i]);
    return result;
}
#endif

static void bc_sha_u64(BCSha *s, uint64_t value) {
    uint8_t bytes[8];
    for (size_t i = 0; i < sizeof(bytes); ++i) bytes[i] = (uint8_t)(value >> (8 * i));
    bc_sha_update(s, bytes, sizeof(bytes));
}

static bool bc_equal(BCDigest a, BCDigest b) {
    return memcmp(a.bytes, b.bytes, sizeof(a.bytes)) == 0;
}

BCDigest bc_sha256(const void *data, size_t size) {
    if (!data && size) return (BCDigest){{0}};
    BCSha sha;
    bc_sha_init(&sha);
    bc_sha_update(&sha, data, size);
    return bc_sha_finish(&sha);
}

void bc_hex(BCDigest digest, char hex[65]) {
    static const char digits[] = "0123456789abcdef";
    for (size_t i = 0; i < sizeof(digest.bytes); ++i) {
        hex[2*i] = digits[digest.bytes[i] >> 4];
        hex[2*i + 1] = digits[digest.bytes[i] & 15];
    }
    hex[64] = '\0';
}

/* Build keys and invalidation */

static int bc_key_order(const void *a, const void *b) {
    const BCKeyInput *const *left = a;
    const BCKeyInput *const *right = b;
    return strcmp((*left)->name, (*right)->name);
}

static void bc_hash_string(BCSha *s, const char *text) {
    size_t n = strlen(text);
    bc_sha_u64(s, n);
    bc_sha_update(s, text, n);
}

BCResult bc_make_key(const char *identity, BCDigest source, BCDigest configuration,
                     const BCKeyInput *inputs, size_t count, BCDigest *out) {
    if (!out) return BC_INVALID;
    *out = (BCDigest){{0}};
    if (!identity || !*identity || (count && !inputs) || count > SIZE_MAX / sizeof(*inputs))
        return BC_INVALID;
    const BCKeyInput *small[8];
    const BCKeyInput **order = count <= 8 ? small : malloc(count * sizeof(*order));
    if (!order) return BC_NOMEM;
    for (size_t i = 0; i < count; ++i) {
        if (!inputs[i].name || !*inputs[i].name) {
            if (order != small) free(order);
            return BC_INVALID;
        }
        order[i] = inputs + i;
    }
    if (count > 1) qsort(order, count, sizeof(*order), bc_key_order);
    BCSha sha;
    bc_sha_init(&sha);
    bc_hash_string(&sha, "rapidc.build.v1");
    bc_hash_string(&sha, identity);
    bc_sha_update(&sha, source.bytes, sizeof(source.bytes));
    bc_sha_update(&sha, configuration.bytes, sizeof(configuration.bytes));
    bc_sha_u64(&sha, count);
    for (size_t i = 0; i < count; ++i) {
        if (i && !strcmp(order[i-1]->name, order[i]->name)) {
            if (order != small) free(order);
            return BC_INVALID;
        }
        bc_hash_string(&sha, order[i]->name);
        bc_sha_update(&sha, order[i]->digest.bytes, sizeof(order[i]->digest.bytes));
    }
    *out = bc_sha_finish(&sha);
    if (order != small) free(order);
    return BC_OK;
}

/* A snapshot is indexed by stable file name. Dependency order and duplicate
 * references in a source unit must not change its cache key. */
typedef struct {
    const BCUnit *unit;
    size_t index, first, count, reverse, component, next;
    bool visited;
    BCDigest dependencies;
} BCNode;

typedef struct {
    const BCDependency *dep;
    size_t from, to, next;
} BCEdge;

static int bc_node_order(const void *a, const void *b) {
    const BCNode *x = a, *y = b;
    return strcmp(x->unit->name, y->unit->name);
}

static int bc_edge_order(const void *a, const void *b) {
    const BCDependency *x = ((const BCEdge *)a)->dep, *y = ((const BCEdge *)b)->dep;
    int cmp = strcmp(x->unit, y->unit);
    if (cmp) return cmp;
    return strcmp(x->symbol ? x->symbol : "", y->symbol ? y->symbol : "");
}

static size_t bc_find_unit(const BCNode *nodes, size_t count, const char *name) {
    size_t low = 0, high = count;
    while (low < high) {
        size_t mid = low + (high - low) / 2;
        int cmp = strcmp(nodes[mid].unit->name, name);
        if (!cmp) return mid;
        if (cmp < 0) low = mid + 1;
        else high = mid;
    }
    return SIZE_MAX;
}

static BCDigest bc_lookup_surface(const BCFingerprint *fp, const char *symbol) {
    if (!symbol || fp->conservative) return fp->surface;
    size_t low = 0, high = fp->count;
    while (low < high) {
        size_t mid = low + (high - low) / 2;
        int cmp = strcmp(fp->declarations[mid].name, symbol);
        if (!cmp) return fp->declarations[mid].digest;
        if (cmp < 0) low = mid + 1;
        else high = mid;
    }
    /* An unresolved name may become visible after a declaration is added. */
    return fp->surface;
}

static bool bc_valid_unit(const BCUnit *unit) {
    const BCFingerprint *fp = unit->fingerprint;
    if (!unit->name || !*unit->name || !fp || (fp->count && !fp->declarations) ||
        fp->count > SIZE_MAX / sizeof(*fp->declarations) ||
        (unit->dependency_count && !unit->dependencies)) return false;
    for (size_t i = 0; i < fp->count; ++i) {
        const char *name = fp->declarations[i].name;
        if (!name || !*name || (i && strcmp(fp->declarations[i-1].name, name) >= 0)) return false;
    }
    return true;
}

static bool bc_connect(BCNode *nodes, size_t count, BCEdge *edges) {
    size_t used = 0;
    for (size_t i = 0; i < count; ++i) {
        BCNode *n = nodes + i;
        const BCUnit *unit = n->unit;
        if (i && bc_node_order(n-1, n) == 0) return false;
        n->first = used;
        for (size_t k = 0; k < unit->dependency_count; ++k) {
            const BCDependency *dep = unit->dependencies + k;
            if (!dep->unit || !*dep->unit || (dep->symbol && !*dep->symbol)) return false;
            edges[used + k] = (BCEdge){.dep = dep, .from = i};
        }
        if (unit->dependency_count > 1)
            qsort(edges + used, unit->dependency_count, sizeof(*edges), bc_edge_order);
        for (size_t k = 0; k < unit->dependency_count; ++k) {
            BCEdge edge = edges[n->first + k];
            if (k && bc_edge_order(&edge, &edges[used-1]) == 0) continue;
            edge.to = bc_find_unit(nodes, count, edge.dep->unit);
            if (edge.to != SIZE_MAX) {
                edge.next = nodes[edge.to].reverse;
                nodes[edge.to].reverse = used;
            }
            edges[used++] = edge;
        }
        n->count = used - n->first;
    }
    return true;
}

/* Collapse cycles using two iterative DFS passes. A dependency chain can
 * contain thousands of units, far more than should fit on the C stack. */
static size_t bc_components(BCNode *nodes, size_t count, const BCEdge *edges,
                            size_t *stack, size_t *order) {
    size_t used = 0;
    for (size_t i = 0; i < count; ++i) {
        if (nodes[i].visited) continue;
        nodes[i].visited = true;
        stack[0] = i;
        size_t depth = 1;
        while (depth) {
            size_t index = stack[depth-1];
            BCNode *n = nodes + index;
            if (n->next == n->count) {
                order[used++] = index;
                --depth;
                continue;
            }
            size_t to = edges[n->first + n->next++].to;
            if (to == SIZE_MAX || nodes[to].visited) continue;
            nodes[to].visited = true;
            stack[depth++] = to;
        }
    }
    size_t components = 0;
    while (used) {
        size_t root = order[--used];
        if (nodes[root].component != SIZE_MAX) continue;
        nodes[root].component = components;
        stack[0] = root;
        size_t depth = 1;
        while (depth) {
            size_t i = stack[--depth];
            for (size_t j = nodes[i].reverse; j != SIZE_MAX; j = edges[j].next) {
                size_t from = edges[j].from;
                if (nodes[from].component != SIZE_MAX) continue;
                nodes[from].component = components;
                stack[depth++] = from;
            }
        }
        ++components;
    }
    /* Reuse the finish order for sorted member lists, independent of the
     * order in which this snapshot was supplied. */
    for (size_t i = 0; i < components; ++i) order[i] = SIZE_MAX;
    for (size_t i = count; i > 0; --i) {
        BCNode *n = nodes + i-1;
        n->next = order[n->component];
        order[n->component] = i-1;
    }
    return components;
}

static void bc_hash_digest(BCSha *s, BCDigest digest) {
    bc_sha_update(s, digest.bytes, sizeof(digest.bytes));
}

/* Hash each component after its dependencies. An edge includes only the
 * selected lookup set, the provider's configuration and its dependencies.
 * Implementation-only edits never enter a consumer's dependency digest. */
static void bc_hash_dependencies(BCNode *nodes, const BCEdge *edges,
                                 const size_t *heads, size_t components) {
    while (components) {
        size_t first = heads[--components];
        BCSha sha;
        bc_sha_init(&sha);
        bc_hash_string(&sha, "rapidc.dependencies.v1");
        for (size_t i = first; i != SIZE_MAX; i = nodes[i].next) {
            const BCNode *n = nodes + i;
            bc_hash_string(&sha, n->unit->name);
            bc_sha_u64(&sha, n->count);
            for (size_t k = 0; k < n->count; ++k) {
                const BCEdge *e = edges + n->first + k;
                const char *symbol = e->dep->symbol;
                bc_hash_string(&sha, e->dep->unit);
                bc_hash_string(&sha, symbol ? symbol : "");
                if (e->to == SIZE_MAX) {
                    bc_sha_u64(&sha, 0);
                    continue;
                }
                const BCNode *target = nodes + e->to;
                bool internal = target->component == n->component;
                bc_sha_u64(&sha, internal ? 1 : 2);
                bc_hash_digest(&sha, target->unit->configuration);
                bc_hash_digest(&sha, bc_lookup_surface(target->unit->fingerprint, symbol));
                if (!internal) bc_hash_digest(&sha, target->dependencies);
            }
        }
        BCDigest digest = bc_sha_finish(&sha);
        for (size_t i = first; i != SIZE_MAX; i = nodes[i].next)
            nodes[i].dependencies = digest;
    }
}

static BCResult bc_snapshot(const BCUnit *units, size_t count, BCNode **out) {
    *out = NULL;
    if (!count) return BC_OK;
    if (!units || count > SIZE_MAX / sizeof(BCNode)) return BC_INVALID;
    size_t total = 0;
    for (size_t i = 0; i < count; ++i) {
        if (!bc_valid_unit(units + i) || units[i].dependency_count > SIZE_MAX / sizeof(BCEdge) - total)
            return BC_INVALID;
        total += units[i].dependency_count;
    }
    BCNode *nodes = calloc(count, sizeof(*nodes));
    BCEdge *edges = total ? malloc(total * sizeof(*edges)) : NULL;
    size_t *scratch = malloc(2 * count * sizeof(*scratch));
    BCResult result = BC_NOMEM;
    if (!nodes || (total && !edges) || !scratch) goto done;
    for (size_t i = 0; i < count; ++i)
        nodes[i] = (BCNode){.unit = units + i, .index = i, .reverse = SIZE_MAX, .component = SIZE_MAX};
    qsort(nodes, count, sizeof(*nodes), bc_node_order);
    if (!bc_connect(nodes, count, edges)) {
        result = BC_INVALID;
        goto done;
    }
    size_t components = bc_components(nodes, count, edges, scratch, scratch + count);
    bc_hash_dependencies(nodes, edges, scratch + count, components);
    *out = nodes;
    result = BC_OK;
done:
    if (result != BC_OK) free(nodes);
    free(scratch);
    free(edges);
    return result;
}

static BCDigest bc_source_key(const BCFingerprint *fp, bool exact_source) {
    return exact_source ? fp->source : fp->implementation;
}

BCResult bc_compute_keys(const BCUnit *units, size_t count, bool exact_source, BCBuildKey *out) {
    if (count && !out) return BC_INVALID;
    BCNode *nodes;
    BCResult result = bc_snapshot(units, count, &nodes);
    if (result != BC_OK) return result;
    for (size_t i = 0; i < count; ++i) {
        const BCNode *n = nodes + i;
        const BCUnit *u = n->unit;
        BCBuildKey *key = out + n->index;
        key->dependency_hash = n->dependencies;
        BCKeyInput inputs[] = {{"dependencies", n->dependencies}, {"surface", u->fingerprint->surface}};
        result = bc_make_key(u->name, bc_source_key(u->fingerprint, exact_source), u->configuration,
                             inputs, sizeof(inputs) / sizeof(inputs[0]), &key->key);
        if (result != BC_OK) break;
    }
    free(nodes);
    return result;
}

BCResult bc_plan(const BCUnit *old_units, size_t old_count,
                 const BCUnit *new_units, size_t new_count,
                 bool exact_source, unsigned *reasons) {
    if (new_count && !reasons) return BC_INVALID;
    BCNode *old, *current;
    BCResult result = bc_snapshot(old_units, old_count, &old);
    if (result != BC_OK) return result;
    result = bc_snapshot(new_units, new_count, &current);
    if (result != BC_OK) {
        free(old);
        return result;
    }
    size_t i = 0;
    for (size_t j = 0; j < new_count; ++j) {
        const BCNode *n = current + j;
        while (i < old_count && bc_node_order(old + i, n) < 0) ++i;
        if (i == old_count || bc_node_order(old + i, n) != 0) {
            reasons[n->index] = BC_ADDED;
            continue;
        }
        const BCUnit *a = old[i].unit, *b = n->unit;
        unsigned change = BC_UNCHANGED;
        if (!bc_equal(a->configuration, b->configuration)) change |= BC_CONFIGURATION;
        if (!bc_equal(a->fingerprint->surface, b->fingerprint->surface)) change |= BC_INTERFACE;
        else if (!bc_equal(bc_source_key(a->fingerprint, exact_source),
                           bc_source_key(b->fingerprint, exact_source))) change |= BC_IMPLEMENTATION;
        if (!bc_equal(old[i].dependencies, n->dependencies)) change |= BC_DEPENDENCY;
        reasons[n->index] = change;
    }
    free(current);
    free(old);
    return BC_OK;
}

/* Artifact storage */

/* One record is a 96-byte prefix, a 32-byte checksum and the three
 * payloads in order. Sizes are unsigned little-endian byte counts. */
enum { BC_PREFIX = 96, BC_HEADER = 128, BC_FILENAME = 68 };
static const char bc_staging[] = ".bc.pending";

struct BuildCache {
    int dir;
    uint64_t limit;
    BCStats counters;
};

/* A small, disposable summary lives in the permanent lock inode. A missing
 * or torn summary is rebuilt from the files. No handle caches shared state. */
typedef struct {
    uint64_t entries, bytes, latest, dir_time;
    BCDigest checksum;
} BCIndex;

typedef struct {
    int fd;
    BCIndex index;
} BCLock;

typedef struct {
    char name[BC_FILENAME];
    uint64_t size, time;
} BCEntry;

static void bc_filename(BCDigest key, char name[BC_FILENAME]) {
    bc_hex(key, name);
    memcpy(name + 64, ".bc", 4);
}

static bool bc_record_name(const char *name) {
    return strlen(name) == BC_FILENAME - 1 && !strcmp(name + 64, ".bc") &&
           strspn(name, "0123456789abcdef") == 64;
}

static bool bc_regular(const struct stat *st) {
    return S_ISREG(st->st_mode) && st->st_nlink == 1 && st->st_size >= 0;
}

static uint64_t bc_nanoseconds(struct timespec t) {
    if (t.tv_sec < 0) return 0;
    if ((uint64_t)t.tv_sec >= UINT64_MAX / 1000000000u) return UINT64_MAX;
    return (uint64_t)t.tv_sec * 1000000000u + (uint64_t)t.tv_nsec;
}

static uint64_t bc_mtime(const struct stat *st) {
#ifdef __MACH__
    return bc_nanoseconds(st->st_mtimespec);
#else
    return bc_nanoseconds(st->st_mtim);
#endif
}

/* The lock serializes hits, so even accesses inside one clock tick get
 * distinct timestamps. Check the stored time on coarse filesystems. */
static bool bc_touch(int fd, BCIndex *idx) {
    struct timespec now;
    if (clock_gettime(CLOCK_REALTIME, &now) != 0 || idx->latest == UINT64_MAX) return false;
    uint64_t stamp = bc_nanoseconds(now);
    if (stamp <= idx->latest) stamp = idx->latest + 1;
    for (int attempt = 0; attempt < 2; ++attempt) {
        struct timespec times[2] = {{0, UTIME_OMIT},
            {(time_t)(stamp / 1000000000u), (long)(stamp % 1000000000u)}};
        struct stat st;
        if (futimens(fd, times) || fstat(fd, &st)) return false;
        uint64_t saved = bc_mtime(&st);
        if (saved > idx->latest) { idx->latest = saved; return true; }
        if (stamp > UINT64_MAX - 2000000000u) break;
        stamp += 2000000000u;
    }
    return false;
}

static int bc_oldest(const void *a, const void *b) {
    const BCEntry *x = a, *y = b;
    if (x->time != y->time) return x->time < y->time ? -1 : 1;
    return strcmp(x->name, y->name);
}

/* Recovery and eviction are the only operations that enumerate the cache.
 * Exclude the record being replaced from both the total and the victims. */
static BCResult bc_trim(BuildCache *c, BCIndex *idx, const char *skip, uint64_t goal) {
    int fd = openat(c->dir, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) return BC_IO;
    DIR *dir = fdopendir(fd);
    if (!dir) { close(fd); return BC_IO; }
    BCEntry *entries = NULL;
    size_t n = 0, cap = 0;
    uint64_t bytes = 0, latest = 0;
    BCResult result = BC_OK;
    for (;;) {
        errno = 0;
        struct dirent *ent = readdir(dir);
        if (!ent) { if (errno) result = BC_IO; break; }
        const char *name = ent->d_name;
        if (!bc_record_name(name) || (skip && !strcmp(skip, name))) continue;
        struct stat st;
        if (fstatat(c->dir, name, &st, AT_SYMLINK_NOFOLLOW)) { result = BC_IO; break; }
        if (!bc_regular(&st)) continue;
        if (n == cap) {
            if (cap > SIZE_MAX / sizeof(*entries) / 2) { result = BC_NOMEM; break; }
            cap = cap ? 2 * cap : 32;
            BCEntry *p = realloc(entries, cap * sizeof(*p));
            if (!p) { result = BC_NOMEM; break; }
            entries = p;
        }
        BCEntry *e = entries + n++;
        memcpy(e->name, name, sizeof(e->name));
        e->time = bc_mtime(&st);
        e->size = (uint64_t)st.st_size;
        if (e->size > UINT64_MAX - bytes) { result = BC_IO; break; }
        bytes += e->size;
        if (latest < e->time) latest = e->time;
    }
    if (closedir(dir)) result = BC_IO;
    if (result == BC_OK) {
        if (bytes > goal) qsort(entries, n, sizeof(*entries), bc_oldest);
        size_t i = 0;
        while (bytes > goal) {
            if (unlinkat(c->dir, entries[i].name, 0)) { result = BC_IO; break; }
            bytes -= entries[i++].size;
            ++c->counters.evictions;
        }
        idx->entries = n - i;
        idx->bytes = bytes;
        idx->latest = latest;
    }
    free(entries);
    return result;
}

static BCResult bc_read_all(int fd, void *dest, size_t size, off_t offset) {
    uint8_t *p = dest;
    while (size) {
        ssize_t n = pread(fd, p, size > INT_MAX ? INT_MAX : size, offset);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return n ? BC_IO : BC_CORRUPT;
        p += n;
        offset += n;
        size -= (size_t)n;
    }
    return BC_OK;
}

static BCResult bc_write_all(int fd, const void *src, size_t size, off_t offset) {
    const uint8_t *p = src;
    while (size) {
        ssize_t n = pwrite(fd, p, size > INT_MAX ? INT_MAX : size, offset);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return BC_IO;
        p += n;
        offset += n;
        size -= (size_t)n;
    }
    return BC_OK;
}

static BCDigest bc_index_hash(const BCIndex *idx) {
    return bc_sha256(idx, offsetof(BCIndex, checksum));
}

static BCResult bc_save_index(BuildCache *c, BCLock *lock) {
    struct stat st;
    if (fstat(c->dir, &st)) return BC_IO;
    lock->index.dir_time = bc_mtime(&st);
    lock->index.checksum = bc_index_hash(&lock->index);
    return bc_write_all(lock->fd, &lock->index, sizeof(lock->index), 0);
}

static BCResult bc_unlock(BCLock *lock, BCResult result) {
    while (flock(lock->fd, LOCK_UN) && errno == EINTR) {}
    close(lock->fd);
    return result;
}

/* Each call uses a fresh open file description. Duplicated descriptors
 * would share a flock across threads and after a fork. */
static BCResult bc_lock(BuildCache *c, BCLock *lock) {
    int fd = openat(c->dir, ".bc.lock", O_RDWR | O_CREAT | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0) return BC_IO;
    struct stat st;
    if (fstat(fd, &st) || !bc_regular(&st)) { close(fd); return BC_IO; }
    while (flock(fd, LOCK_EX)) {
        if (errno == EINTR) continue;
        close(fd);
        return BC_IO;
    }
    lock->fd = fd;
    BCIndex *idx = &lock->index;
    BCResult result = bc_read_all(fd, idx, sizeof(*idx), 0);
    if (result == BC_IO || fstat(c->dir, &st)) return bc_unlock(lock, BC_IO);
    if (result == BC_OK && bc_equal(idx->checksum, bc_index_hash(idx)) &&
        idx->dir_time == bc_mtime(&st) && idx->bytes <= c->limit) return BC_OK;

    /* Interrupted mutations leave an empty summary. The staging name
     * belongs exclusively to the writer holding this directory lock. */
    if (ftruncate(fd, 0)) return bc_unlock(lock, BC_IO);
    if (!fstatat(c->dir, bc_staging, &st, AT_SYMLINK_NOFOLLOW)) {
        if (!bc_regular(&st) || unlinkat(c->dir, bc_staging, 0)) return bc_unlock(lock, BC_IO);
    } else if (errno != ENOENT) return bc_unlock(lock, BC_IO);
    result = bc_trim(c, idx, NULL, c->limit);
    if (result == BC_OK) result = bc_save_index(c, lock);
    return result == BC_OK ? BC_OK : bc_unlock(lock, result);
}

BCResult bc_open(const char *directory, uint64_t limit, BuildCache **out) {
    if (!out) return BC_INVALID;
    *out = NULL;
    if (!directory || !*directory) return BC_INVALID;
    if (mkdir(directory, 0700) && errno != EEXIST) return BC_IO;
    int fd = open(directory, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return BC_IO;
    BuildCache *c = calloc(1, sizeof(*c));
    if (!c) { close(fd); return BC_NOMEM; }
    c->dir = fd;
    c->limit = limit;
    BCLock lock;
    BCResult result = bc_lock(c, &lock);
    if (result != BC_OK) { bc_close(c); return result; }
    *out = c;
    return bc_unlock(&lock, BC_OK);
}

void bc_close(BuildCache *cache) {
    if (!cache) return;
    close(cache->dir);
    free(cache);
}

void bc_artifacts_free(BCArtifacts *a) {
    if (!a) return;
    free(a->storage);
    *a = (BCArtifacts){0};
}

BCResult bc_stats(BuildCache *c, BCStats *out) {
    if (!out) return BC_INVALID;
    *out = (BCStats){0};
    if (!c) return BC_INVALID;
    BCLock lock;
    BCResult result = bc_lock(c, &lock);
    if (result != BC_OK) return result;
    *out = c->counters;
    out->entries = lock.index.entries;
    out->bytes = lock.index.bytes;
    return bc_unlock(&lock, BC_OK);
}

static BCDigest bc_bundle_hash(const uint8_t *prefix, const BCBytes parts[3]) {
    BCSha sha;
    bc_sha_init(&sha);
    bc_sha_update(&sha, prefix, BC_PREFIX);
    for (size_t i = 0; i < 3; ++i)
        if (parts[i].size) bc_sha_update(&sha, parts[i].data, parts[i].size);
    return bc_sha_finish(&sha);
}

static BCResult bc_prefix(int fd, BCDigest key, uint64_t size, uint8_t header[BC_HEADER],
                          BCBytes parts[3]) {
    if (size < BC_HEADER || size > SIZE_MAX) return BC_CORRUPT;
    BCResult result = bc_read_all(fd, header, BC_HEADER, 0);
    if (result != BC_OK) return result;
    if (memcmp(header, "BCACHE01", 8) || memcmp(header + 8, key.bytes, 32)) return BC_CORRUPT;
    uint64_t remaining = size - BC_HEADER;
    for (size_t i = 0; i < 3; ++i) {
        uint64_t length = 0;
        for (size_t j = 0; j < 8; ++j)
            length |= (uint64_t)header[72 + 8 * i + j] << (8 * j);
        if (length > remaining) return BC_CORRUPT;
        parts[i].size = (size_t)length;
        remaining -= length;
    }
    return remaining ? BC_CORRUPT : BC_OK;
}

/* A file truncated in place leaves the directory timestamp unchanged.
 * Recount instead of subtracting an unverified size from the summary. */
static BCResult bc_existing(BuildCache *c, BCDigest key, const char *name, uint64_t *size) {
    int fd = openat(c->dir, name, O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return errno == ENOENT ? BC_MISS : BC_IO;
    struct stat st;
    if (fstat(fd, &st) || !bc_regular(&st)) { close(fd); return BC_IO; }
    *size = (uint64_t)st.st_size;
    uint8_t header[BC_HEADER];
    BCBytes parts[3] = {0};
    BCResult result = bc_prefix(fd, key, *size, header, parts);
    close(fd);
    return result;
}

static BCResult bc_read_bundle(int fd, BCDigest key, uint64_t size, BCArtifacts *out) {
    uint8_t header[BC_HEADER];
    BCBytes parts[3] = {0};
    BCResult result = bc_prefix(fd, key, size, header, parts);
    if (result != BC_OK) return result;
    size_t count = (size_t)size - BC_HEADER;
    uint8_t *payload = malloc(count ? count : 1);
    if (!payload) return BC_NOMEM;
    result = bc_read_all(fd, payload, count, BC_HEADER);
    if (result != BC_OK) { free(payload); return result; }
    size_t cursor = 0;
    for (size_t i = 0; i < 3; ++i) {
        if (parts[i].size) parts[i].data = payload + cursor;
        cursor += parts[i].size;
    }
    BCDigest expected;
    memcpy(expected.bytes, header + BC_PREFIX, 32);
    if (!bc_equal(expected, bc_bundle_hash(header, parts))) {
        free(payload);
        return BC_CORRUPT;
    }
    out->object = parts[0];
    out->rapidmod = parts[1];
    out->swiftinterface = parts[2];
    out->storage = payload;
    memcpy(out->dependency_hash.bytes, header + 40, 32);
    return BC_OK;
}

/* Publication replaces the whole file atomically. An open descriptor pins
 * a complete version even if a writer replaces or evicts it during the read. */
BCResult bc_peek(const char *directory, uint64_t limit, BCDigest key, BCArtifacts *out) {
    if (!out) return BC_INVALID;
    *out = (BCArtifacts){0};
    if (!directory || !*directory) return BC_INVALID;
    int dir = open(directory, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (dir < 0) return errno == ENOENT ? BC_MISS : BC_IO;
    char name[BC_FILENAME];
    bc_filename(key, name);
    int fd = openat(dir, name, O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC);
    int error = errno;
    close(dir);
    if (fd < 0) return error == ENOENT ? BC_MISS : BC_IO;
    struct stat st;
    BCResult result = BC_IO;
    if (!fstat(fd, &st) && S_ISREG(st.st_mode) && st.st_nlink <= 1 && st.st_size >= 0) {
        uint64_t size = (uint64_t)st.st_size;
        result = size > limit ? BC_CORRUPT : bc_read_bundle(fd, key, size, out);
    }
    close(fd);
    return result;
}

static BCResult bc_erase(BuildCache *c, BCLock *lock, const char *name,
                         uint64_t size, bool corrupt) {
    BCIndex *idx = &lock->index;
    if (ftruncate(lock->fd, 0) || unlinkat(c->dir, name, 0)) return BC_IO;
    if (corrupt || !idx->entries || idx->bytes < size) {
        BCResult result = bc_trim(c, idx, NULL, c->limit);
        if (result != BC_OK) return result;
    } else {
        --idx->entries;
        idx->bytes -= size;
    }
    return bc_save_index(c, lock);
}

BCResult bc_remove(BuildCache *c, BCDigest key) {
    if (!c) return BC_INVALID;
    char name[BC_FILENAME];
    bc_filename(key, name);
    BCLock lock;
    BCResult result = bc_lock(c, &lock);
    if (result != BC_OK) return result;
    uint64_t size;
    result = bc_existing(c, key, name, &size);
    if (result == BC_OK || result == BC_CORRUPT)
        result = bc_erase(c, &lock, name, size, result == BC_CORRUPT);
    return bc_unlock(&lock, result);
}

static BCResult bc_get_locked(BuildCache *c, BCLock *lock, BCDigest key, BCArtifacts *out) {
    char name[BC_FILENAME];
    bc_filename(key, name);
    BCResult result;
    int fd = openat(c->dir, name, O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) {
        result = errno == ENOENT ? BC_MISS : BC_IO;
        if (result == BC_MISS) ++c->counters.misses;
        return result;
    }
    struct stat st;
    if (fstat(fd, &st) || !bc_regular(&st)) { close(fd); return BC_IO; }
    uint64_t size = (uint64_t)st.st_size;
    result = size > c->limit ? BC_CORRUPT : bc_read_bundle(fd, key, size, out);
    if (result == BC_OK && !bc_touch(fd, &lock->index)) result = BC_IO;
    close(fd);
    if (result == BC_CORRUPT) {
        ++c->counters.corruptions;
        BCResult removed = bc_erase(c, lock, name, size, true);
        if (removed != BC_OK) result = removed;
    }
    if (result != BC_OK) bc_artifacts_free(out);
    return result;
}

void bc_get_many(BuildCache *c, BCLookup *requests, size_t count) {
    if (!count || !requests) return;
    BCLock lock;
    BCResult locked = c ? bc_lock(c, &lock) : BC_INVALID;
    size_t hits = 0;
    for (size_t i = 0; i < count; ++i) {
        BCLookup *r = &requests[i];
        r->value = (BCArtifacts){0};
        r->status = locked == BC_OK ? bc_get_locked(c, &lock, r->key, &r->value) : locked;
        if (r->status == BC_OK) ++hits;
    }
    if (locked != BC_OK) return;
    if (hits && bc_save_index(c, &lock) != BC_OK) {
        for (size_t i = 0; i < count; ++i) {
            if (requests[i].status != BC_OK) continue;
            requests[i].status = BC_IO;
            bc_artifacts_free(&requests[i].value);
        }
    } else c->counters.hits += hits;
    (void)bc_unlock(&lock, BC_OK);
}

BCResult bc_get(BuildCache *c, BCDigest key, BCArtifacts *out) {
    if (!out) return BC_INVALID;
    BCLookup request = {.key = key};
    bc_get_many(c, &request, 1);
    *out = request.value;
    return request.status;
}

static BCResult bc_publish(BuildCache *c, BCLock *lock, BCDigest key, const char *name,
                           const uint8_t *header, const BCBytes parts[3], uint64_t size) {
    BCIndex *idx = &lock->index;
    uint64_t prior = 0;
    BCResult existing = bc_existing(c, key, name, &prior);
    if (existing == BC_IO) return BC_IO;
    uint64_t goal = c->limit - size;

    /* Invalidate accounting before changing any names. A failed publish
     * leaves the previous record in place until the single rename. */
    if (ftruncate(lock->fd, 0)) return BC_IO;
    int fd = openat(c->dir, bc_staging, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0) return BC_IO;
    BCResult result = bc_write_all(fd, header, BC_HEADER, 0);
    off_t offset = BC_HEADER;
    for (size_t i = 0; i < 3 && result == BC_OK; ++i) {
        result = bc_write_all(fd, parts[i].data, parts[i].size, offset);
        offset += (off_t)parts[i].size;
    }
    if (result == BC_OK) {
        if (existing == BC_CORRUPT || (existing == BC_OK && !idx->entries) ||
            prior > idx->bytes || idx->bytes - prior > goal) {
            result = bc_trim(c, idx, name, goal);
        } else if (existing == BC_OK) {
            --idx->entries;
            idx->bytes -= prior;
        }
    }
    if (result == BC_OK && !bc_touch(fd, idx)) result = BC_IO;
    if (close(fd)) result = BC_IO;
    if (result == BC_OK && renameat(c->dir, bc_staging, c->dir, name)) result = BC_IO;
    if (result != BC_OK) {
        unlinkat(c->dir, bc_staging, 0);
        return result;
    }
    ++idx->entries;
    idx->bytes += size;
    return bc_save_index(c, lock);
}

BCResult bc_put(BuildCache *c, BCDigest key, const BCArtifacts *a) {
    if (!c || !a) return BC_INVALID;
    const BCBytes parts[] = {a->object, a->rapidmod, a->swiftinterface};
    uint8_t header[BC_HEADER];
    memcpy(header, "BCACHE01", 8);
    memcpy(header + 8, key.bytes, 32);
    memcpy(header + 40, a->dependency_hash.bytes, 32);
    uint64_t total = BC_HEADER;
    for (size_t i = 0; i < 3; ++i) {
        uint64_t length = parts[i].size;
        if (length && !parts[i].data) return BC_INVALID;
        if (length > (uint64_t)INT64_MAX - total) return BC_TOO_LARGE;
        total += length;
        for (size_t j = 0; j < 8; ++j) header[72 + 8 * i + j] = (uint8_t)(length >> (8 * j));
    }
    if (total > c->limit) return BC_TOO_LARGE;
    BCDigest hash = bc_bundle_hash(header, parts);
    memcpy(header + BC_PREFIX, hash.bytes, 32);
    char name[BC_FILENAME];
    bc_filename(key, name);
    BCLock lock;
    BCResult result = bc_lock(c, &lock);
    if (result != BC_OK) return result;
    result = bc_publish(c, &lock, key, name, header, parts, total);
    if (result == BC_OK) ++c->counters.writes;
    return bc_unlock(&lock, result);
}

/* Swift declaration fingerprints */

typedef struct {
    Token token;
    size_t mate;
    bool hidden;
} BCFpToken;

/* References borrow source text only during bc_swift_units. */
typedef struct {
    const char *text;
    uint32_t length;
    bool hidden;
} BCReference;

typedef struct {
    BCFingerprint fingerprint;
    BCReference *refs;
    size_t count;
} BCSwiftFile;

typedef struct {
    const char *source;
    BCFpToken *tokens;
    size_t count, capacity;
    BCFingerprint *out;
    BCSha lookup_context;
    BCResult error;
} BCFp;

/* Frame each spelling independently. Whitespace and comments outside a
 * literal disappear, while adjacent tokens and literal bytes stay distinct. */
static void bc_fp_tokens(BCFp *f, BCSha *s, size_t start, size_t end) {
    for (size_t i = start; i < end; ++i) {
        Token t = f->tokens[i].token;
        StrView v = sv_make(f->source + t.start, t.len);
        uint64_t tag = ((uint64_t)t.kind << 32) | t.len;
        if (i) {
            Token prev = f->tokens[i-1].token;
            /* The parser stops a return or label, a call, a subscript and
             * some postfix expressions at a newline. Ignore blank lines and
             * indentation elsewhere, including opening and closing braces. */
            bool separator = prev.kind == TOK_LPAREN || prev.kind == TOK_LBRACKET ||
                             prev.kind == TOK_LBRACE || prev.kind == TOK_COMMA ||
                             prev.kind == TOK_SEMI || prev.kind == TOK_COLON;
            if ((t.flags & TOK_FLAG_AT_BOL) && !separator && t.kind != TOK_RBRACE &&
                (prev.kw == KW_RETURN || prev.kw == KW_BREAK || prev.kw == KW_CONTINUE ||
                 prev.kw == KW_ACTOR || t.kw == KW_ASYNC || t.kw == KW_THROWS || t.kw == KW_RETHROWS ||
                 t.kind == TOK_LPAREN || t.kind == TOK_LBRACKET ||
                 (t.kind == TOK_OP && !(t.flags & TOK_FLAG_SPACE_RIGHT)) ||
                 (prev.kind == TOK_OP && sv_eq_cstr(sv_make(f->source + prev.start, prev.len), "..."))))
                tag |= UINT64_C(1) << 50;
            if (t.kind == TOK_LPAREN && prev.kind == TOK_ATTR && (t.flags & TOK_FLAG_SPACE_LEFT))
                tag |= UINT64_C(1) << 51;
        }
        if (t.kind == TOK_OP) {
            /* Both spaced and unspaced infix operators have the same fixity. */
            bool left = (t.flags & TOK_FLAG_SPACE_LEFT) ||
                        (t.start && strchr("([{,;:", f->source[t.start - 1]));
            bool right = (t.flags & TOK_FLAG_SPACE_RIGHT) ||
                         (i + 1 < f->count && strchr(")]},;:", f->source[t.start + t.len]));
            if (left != right) tag |= (left ? UINT64_C(1) : UINT64_C(2)) << 48;
            if ((sv_eq_cstr(v, "?") || sv_eq_cstr(v, "!")) && (t.flags & TOK_FLAG_SPACE_LEFT))
                tag |= UINT64_C(1) << 51;
        }
        bc_sha_u64(s, tag);
        bc_sha_update(s, v.ptr, v.len);
        if (t.kind == TOK_HASH_IDENT) {
            if (sv_eq_cstr(v, "#line")) bc_sha_u64(s, t.line);
            if (sv_eq_cstr(v, "#column")) bc_sha_u64(s, t.col);
        }
    }
}

static bool bc_fp_lex(BCFp *f, uint32_t size) {
    Lexer lex;
    lexer_init(&lex, f->source, size);
    size_t cap = 0, head = SIZE_MAX;
    for (;;) {
        Token t = lexer_next(&lex);
        if (t.kind == TOK_EOF) return head == SIZE_MAX && !lex.unterminated_comment;
        if (t.kind == TOK_INVALID || !t.len || t.start > size || t.len > size - t.start)
            return false;
        if (f->count == cap) {
            cap = cap ? cap * 2 : 128;
            if (cap > SIZE_MAX / sizeof(*f->tokens)) { f->error = BC_TOO_LARGE; return false; }
            void *p = realloc(f->tokens, cap * sizeof(*f->tokens));
            if (!p) { f->error = BC_NOMEM; return false; }
            f->tokens = p;
        }
        size_t i = f->count++;
        f->tokens[i] = (BCFpToken){.token = t, .mate = i};
        if (t.kind == TOK_LBRACE || t.kind == TOK_LPAREN || t.kind == TOK_LBRACKET ||
            t.kind == TOK_STRING_HEAD) {
            f->tokens[i].mate = head;
            head = i;
        } else if (t.kind == TOK_RBRACE || t.kind == TOK_RPAREN || t.kind == TOK_RBRACKET ||
                   t.kind == TOK_STRING_TAIL) {
            TokKind open = t.kind == TOK_RBRACE ? TOK_LBRACE : t.kind == TOK_RPAREN ? TOK_LPAREN :
                           t.kind == TOK_RBRACKET ? TOK_LBRACKET : TOK_STRING_HEAD;
            if (head == SIZE_MAX || f->tokens[head].token.kind != open) return false;
            size_t prev = f->tokens[head].mate;
            f->tokens[head].mate = i;
            f->tokens[i].mate = head;
            head = prev;
        }
    }
}

static size_t bc_fp_at(const BCFp *f, uint32_t offset) {
    size_t lo = 0, hi = f->count;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (f->tokens[mid].token.start < offset) lo = mid + 1;
        else hi = mid;
    }
    return lo;
}

static char *bc_fp_name(BCFp *f, const char *owner, StrView name) {
    if (!name.len || !name.ptr) return NULL;
    size_t n = owner ? strlen(owner) : 0;
    if (n > SIZE_MAX - name.len - 2) { f->error = BC_TOO_LARGE; return NULL; }
    char *p = malloc(n + name.len + 2);
    if (!p) { f->error = BC_NOMEM; return NULL; }
    if (n) { memcpy(p, owner, n); p[n++] = '.'; }
    memcpy(p + n, name.ptr, name.len);
    p[n + name.len] = 0;
    return p;
}

static char *bc_fp_extension(BCFp *f, const AstType *type, unsigned depth) {
    if (depth > 128 || !type || type->kind != TYPE_NAMED) return NULL;
    char *base = NULL;
    if (type->as.named.base) {
        base = bc_fp_extension(f, type->as.named.base, depth + 1);
        if (!base) return NULL;
    }
    char *name = bc_fp_name(f, base, type->as.named.name.name);
    free(base);
    return name;
}

/* Take ownership of the qualified name, including on allocation failure. */
static bool bc_fp_record(BCFp *f, char *name, BCDigest digest) {
    if (!name) return false;
    BCFingerprint *out = f->out;
    if (out->count == f->capacity) {
        size_t cap = f->capacity ? f->capacity * 2 : 16;
        if (cap > SIZE_MAX / sizeof(*out->declarations)) {
            free(name);
            f->error = BC_TOO_LARGE;
            return false;
        }
        void *p = realloc(out->declarations, cap * sizeof(*out->declarations));
        if (!p) { free(name); f->error = BC_NOMEM; return false; }
        out->declarations = p;
        f->capacity = cap;
    }
    out->declarations[out->count++] = (BCDeclaration){name, digest};
    return true;
}

static bool bc_fp_serialized(AstAttrList attrs) {
    for (uint32_t i = 0; i < attrs.count; ++i) {
        StrView a = attrs.items[i].name;
        if (sv_eq_cstr(a, "@inlinable") || sv_eq_cstr(a, "@_alwaysEmitIntoClient") ||
            sv_eq_cstr(a, "@_transparent")) return true;
    }
    return false;
}

/* A private helper's signature can determine a visible type. References
 * inside its nonserialized body are needed only by this file's object. */
static void bc_fp_hide_body(BCFp *f, size_t brace) {
    for (size_t i = brace + 1; i < f->tokens[brace].mate; ++i) f->tokens[i].hidden = true;
}

/* Locate the trailing body from its closing brace. A default value can
 * itself be a closure, and its entire expression belongs to the signature. */
static bool bc_fp_callable(BCFp *f, BCSha *h, size_t begin, size_t end,
                           const AstAccessor *accessors, uint32_t count, bool hidden) {
    if (f->tokens[end - 1].token.kind != TOK_RBRACE) return false;
    size_t body = f->tokens[end - 1].mate;
    if (body <= begin) return false;
    bc_fp_tokens(f, h, begin, body + 1);
    if (!count && hidden) bc_fp_hide_body(f, body);
    size_t from = body + 1, at = from;
    for (uint32_t i = 0; i < count; ++i) {
        const AstAccessor *a = &accessors[i];
        while (at < end - 1 && f->source + f->tokens[at].token.start != a->kind.ptr) ++at;
        /* The parser synthesizes an implicit getter without a source token. */
        if (at == end - 1) {
            if (hidden) bc_fp_hide_body(f, body);
            return count == 1 && a->has_body && sv_eq_cstr(a->kind, "get");
        }
        if (!a->has_body) continue;
        while (at < end - 1 && f->tokens[at].token.kind != TOK_LBRACE) ++at;
        if (at == end - 1 || f->tokens[at].mate >= end - 1) return false;
        if (!bc_fp_serialized(a->attrs)) {
            bc_fp_tokens(f, h, from, at + 1);
            if (hidden) bc_fp_hide_body(f, at);
            from = f->tokens[at].mate;
        }
        at = f->tokens[at].mate + 1;
    }
    if (count) bc_fp_tokens(f, h, from, end);
    return true;
}

static bool bc_fp_storage(const AstDecl *d) {
    if ((d->kind != DECL_VAR && d->kind != DECL_LET) || (d->mods & (MOD_STATIC | MOD_CLASS)))
        return false;
    for (uint32_t i = 0; i < d->as.var_decl.binding_count; ++i) {
        const AstPatternBinding *b = &d->as.var_decl.bindings[i];
        if (!b->has_accessor_block) return true;
        for (uint32_t k = 0; k < b->accessor_count; ++k) {
            StrView a = b->accessors[k].kind;
            if (sv_eq_cstr(a, "willSet") || sv_eq_cstr(a, "didSet")) return true;
        }
    }
    return false;
}

typedef struct {
    const char *owner;
    BCDigest context;
    BCSha *surface, *layout;
    bool hidden, generic;
} BCFpScope;

static bool bc_fp_decls(BCFp *f, AstDecl *const *decls, uint32_t count,
                        size_t lower, size_t upper, BCFpScope scope, unsigned depth) {
    if (depth > 128 || lower > upper || upper > f->count || (count && !decls)) return false;
    for (uint32_t i = 0; i < count; ++i) {
        const AstDecl *d = decls[i];
        if (!d || (i + 1 < count && !decls[i + 1])) return false;
        size_t begin = bc_fp_at(f, d->loc.offset);
        size_t end = i + 1 < count ? bc_fp_at(f, decls[i + 1]->loc.offset) : upper;
        if (begin < lower || begin >= end || end > upper ||
            f->tokens[begin].token.start != d->loc.offset) return false;
        while (end > begin && f->tokens[end - 1].token.kind == TOK_SEMI) --end;
        if (begin == end) return false;
        bool hidden = scope.hidden || (d->mods & (MOD_PRIVATE | MOD_FILEPRIVATE));
        bool storage = scope.owner && bc_fp_storage(d);
        bool nested_type = scope.owner && d->kind >= DECL_STRUCT && d->kind <= DECL_ENUM;
        bool affects_layout = storage || nested_type || d->kind == DECL_ENUM_CASE ||
                      d->kind == DECL_ASSOCIATEDTYPE || (scope.owner && d->kind == DECL_TYPEALIAS);
        BCSha h;
        bc_sha_init(&h);
        bc_sha_u64(&h, d->kind);
        bc_hash_digest(&h, scope.context);
        StrView name = sv_empty();
        char *qualified = NULL;
        if (d->kind == DECL_IF_CONFIG) {
            if (f->tokens[end - 1].token.kind != TOK_HASH_ENDIF || !d->as.if_config.clause_count)
                return false;
            BCSha guards = h;
            for (uint32_t k = 0; k < d->as.if_config.clause_count; ++k) {
                const AstIfConfigClause *cl = d->as.if_config.clauses + k;
                size_t next = k + 1 < d->as.if_config.clause_count ?
                              bc_fp_at(f, cl[1].loc.offset) : end - 1;
                if (cl->decl_count && (!cl->decls || !cl->decls[0])) return false;
                size_t body = cl->decl_count ? bc_fp_at(f, cl->decls[0]->loc.offset) : next;
                if (body <= begin || body > next || next >= end) return false;
                /* #elseif and #else depend on all preceding conditions. */
                bc_fp_tokens(f, &guards, begin, body);
                BCSha copy = guards;
                BCFpScope branch = scope;
                branch.context = bc_sha_finish(&copy);
                branch.surface = &h;
                bc_hash_digest(&h, branch.context);
                if (!bc_fp_decls(f, cl->decls, cl->decl_count, body, next, branch, depth + 1))
                    return false;
                begin = next;
            }
        } else if (d->kind >= DECL_STRUCT && d->kind <= DECL_EXTENSION) {
            if (f->tokens[end - 1].token.kind != TOK_RBRACE) return false;
            size_t body = f->tokens[end - 1].mate;
            if (body <= begin) return false;
            qualified = d->kind == DECL_EXTENSION ? bc_fp_extension(f, d->as.type_decl.ext_type, 0) :
                        bc_fp_name(f, scope.owner, d->as.type_decl.name.name);
            if (!qualified) return false;
            bc_fp_tokens(f, &h, begin, body);
            BCSha header = h, layout;
            bc_sha_init(&layout);
            /* An extension's generic owner can live in another source file. */
            bool generic = scope.generic || d->as.type_decl.generics.param_count ||
                           d->kind == DECL_EXTENSION;
            BCFpScope child = {qualified, bc_sha_finish(&header), &h, &layout, hidden, generic};
            size_t first = f->out->count;
            if (!bc_fp_decls(f, d->as.type_decl.members, d->as.type_decl.member_count,
                             body + 1, end - 1, child, depth + 1)) {
                free(qualified);
                return false;
            }
            /* A member client can depend on private stored field offsets. */
            BCDigest shape = bc_sha_finish(&layout);
            for (size_t k = first; k < f->out->count; ++k) {
                BCDeclaration *r = &f->out->declarations[k];
                BCSha member;
                bc_sha_init(&member);
                bc_hash_digest(&member, shape);
                bc_hash_digest(&member, r->digest);
                r->digest = bc_sha_finish(&member);
            }
        } else {
            const AstAccessor *accessors = NULL;
            uint32_t naccessors = 0;
            bool body = false, serialized = scope.generic || bc_fp_serialized(d->attrs);
            const AstType *result = NULL;
            switch (d->kind) {
            case DECL_IMPORT: break;
            case DECL_FUNC: case DECL_INIT: case DECL_DEINIT: case DECL_SUBSCRIPT:
                name = d->kind == DECL_FUNC ? d->as.func_decl.name.name :
                       sv_from_cstr(d->kind == DECL_INIT ? "init" :
                                    d->kind == DECL_DEINIT ? "deinit" : "subscript");
                body = d->as.func_decl.has_body;
                serialized |= d->kind == DECL_INIT || d->as.func_decl.generics.param_count != 0;
                result = d->as.func_decl.ret_type;
                accessors = d->as.func_decl.accessors;
                naccessors = d->as.func_decl.accessor_count;
                break;
            case DECL_VAR: case DECL_LET:
                if (!d->as.var_decl.binding_count) return false;
                if (d->as.var_decl.binding_count == 1) {
                    const AstPatternBinding *b = d->as.var_decl.bindings;
                    body = b->has_accessor_block;
                    result = b->type;
                    accessors = b->accessors;
                    naccessors = b->accessor_count;
                }
                break;
            case DECL_ENUM_CASE: if (!d->as.enum_case.elem_count) return false; break;
            case DECL_TYPEALIAS: case DECL_ASSOCIATEDTYPE: name = d->as.alias_decl.name.name; break;
            case DECL_PRECEDENCEGROUP: name = d->as.precedence_decl.name.name; break;
            case DECL_OPERATOR: name = d->as.operator_decl.op; break;
            case DECL_MACRO: name = d->as.macro_decl.name.name; break;
            default: return false;
            }
            if (body && !serialized && !(result && result->kind == TYPE_OPAQUE)) {
                if (!bc_fp_callable(f, &h, begin, end, accessors, naccessors, hidden)) return false;
            } else bc_fp_tokens(f, &h, begin, end);
        }

        BCDigest digest = bc_sha_finish(&h);
        bc_hash_digest(scope.surface, digest);
        if (scope.layout && affects_layout) bc_hash_digest(scope.layout, digest);
        /* A stored field, signature or inferred binding can depend on a
         * private declaration without naming it in a client's source. Keep
         * those facts in every lookup, without exporting private names.
         * Nested facts are already part of their hidden owner's digest. */
        if (d->kind == DECL_IMPORT || (hidden && !scope.hidden))
            bc_hash_digest(&f->lookup_context, digest);
        if (d->kind == DECL_IMPORT || d->kind == DECL_IF_CONFIG || hidden) free(qualified);
        else if (d->kind == DECL_VAR || d->kind == DECL_LET) {
            for (uint32_t k = 0; k < d->as.var_decl.binding_count; ++k) {
                const AstPattern *p = d->as.var_decl.bindings[k].pattern;
                if (!p || p->kind != PAT_IDENT ||
                    !bc_fp_record(f, bc_fp_name(f, scope.owner, p->as.ident.name), digest))
                    return false;
            }
        } else if (d->kind == DECL_ENUM_CASE) {
            for (uint32_t k = 0; k < d->as.enum_case.elem_count; ++k) {
                StrView item = d->as.enum_case.elems[k].name.name;
                if (!bc_fp_record(f, bc_fp_name(f, scope.owner, item), digest)) return false;
            }
        } else {
            if (!qualified) qualified = bc_fp_name(f, scope.owner, name);
            if (!bc_fp_record(f, qualified, digest)) return false;
        }
    }
    return true;
}

static int bc_fp_order(const void *a, const void *b) {
    const BCDeclaration *x = a, *y = b;
    int cmp = strcmp(x->name, y->name);
    return cmp ? cmp : memcmp(x->digest.bytes, y->digest.bytes, sizeof(x->digest.bytes));
}

static void bc_fp_groups(BCFp *f) {
    BCDigest context = bc_sha_finish(&f->lookup_context);
    BCDeclaration *a = f->out->declarations;
    size_t count = f->out->count, kept = 0;
    if (count > 1) qsort(a, count, sizeof(*a), bc_fp_order);
    for (size_t i = 0; i < count;) {
        char *name = a[i].name;
        BCSha lookup;
        bc_sha_init(&lookup);
        bc_hash_digest(&lookup, context);
        bc_hash_digest(&lookup, a[i++].digest);
        while (i < count && !strcmp(name, a[i].name)) {
            bc_hash_digest(&lookup, a[i].digest);
            free(a[i++].name);
        }
        a[kept++] = (BCDeclaration){name, bc_sha_finish(&lookup)};
    }
    f->out->count = kept;
}

void bc_fingerprint_free(BCFingerprint *fingerprint) {
    if (!fingerprint) return;
    for (size_t i = 0; i < fingerprint->count; ++i)
        free(fingerprint->declarations[i].name);
    free(fingerprint->declarations);
    *fingerprint = (BCFingerprint){0};
}

static int bc_ref_order(const void *a, const void *b) {
    const BCReference *x = a, *y = b;
    uint32_t n = x->length < y->length ? x->length : y->length;
    int cmp = memcmp(x->text, y->text, n);
    if (cmp) return cmp;
    return (x->length > y->length) - (x->length < y->length);
}

/* Gather candidate lookup names while tokens and visibility are available.
 * A call on an inferred receiver can bind a member from any extension. */
static BCResult bc_fp_references(BCSwiftFile *file, const BCFp *f) {
    size_t capacity = 0;
    for (size_t i = 0; i < f->count; ++i) {
        Token t = f->tokens[i].token;
        Token prev = i ? f->tokens[i-1].token : (Token){0};
        StrView v = sv_make(f->source + t.start, t.len);
        StrView names[3];
        size_t n = 0;
        switch (t.kind) {
        case TOK_IDENT: case TOK_BACKTICK_IDENT: case TOK_OP:
            if (prev.kw == KW_FUNC || prev.kw == KW_STRUCT || prev.kw == KW_ACTOR ||
                prev.kw == KW_CLASS || prev.kw == KW_PROTOCOL || prev.kw == KW_ENUM ||
                prev.kw == KW_TYPEALIAS) continue;
            if ((t.kw == KW_INIT || t.kw == KW_DEINIT || t.kw == KW_SUBSCRIPT) &&
                prev.kind != TOK_OP) continue;
            if (t.kind == TOK_BACKTICK_IDENT && v.len >= 2) v = sv_make(v.ptr + 1, v.len - 2);
            if (t.kw == KW_TRUE || t.kw == KW_FALSE) v = sv_from_cstr("Bool");
            if (t.kw == KW_FOR) {
                names[n++] = sv_from_cstr("makeIterator");
                names[n++] = sv_from_cstr("next");
            }
            names[n++] = v;
            break;
        case TOK_HASH_IDENT: case TOK_ATTR: case TOK_DOLLAR_IDENT:
            names[n++] = sv_make(v.ptr + 1, v.len - 1);
            break;
        case TOK_INT: names[n++] = sv_from_cstr("Int"); break;
        case TOK_FLOAT: names[n++] = sv_from_cstr("Double"); break;
        case TOK_STRING: case TOK_STRING_HEAD: names[n++] = sv_from_cstr("String"); break;
        case TOK_LBRACKET:
            names[n++] = sv_from_cstr("subscript");
            names[n++] = sv_from_cstr("Array");
            names[n++] = sv_from_cstr("Dictionary");
            break;
        case TOK_LPAREN:
            if (prev.kind == TOK_IDENT || prev.kind == TOK_BACKTICK_IDENT ||
                prev.kind == TOK_RPAREN || prev.kind == TOK_RBRACKET)
                names[n++] = sv_from_cstr("callAsFunction");
            break;
        default: continue;
        }
        if (file->count + n > capacity) {
            if (capacity > SIZE_MAX / sizeof(BCReference) / 2) return BC_TOO_LARGE;
            capacity = capacity ? 2 * capacity : 32;
            void *p = realloc(file->refs, capacity * sizeof(BCReference));
            if (!p) return BC_NOMEM;
            file->refs = p;
        }
        for (size_t k = 0; k < n; ++k)
            file->refs[file->count++] = (BCReference){names[k].ptr, names[k].len, f->tokens[i].hidden};
    }
    if (file->count > 1) qsort(file->refs, file->count, sizeof(*file->refs), bc_ref_order);
    size_t used = 0;
    for (size_t i = 0; i < file->count; ++i) {
        BCReference r = file->refs[i];
        if (used && !bc_ref_order(&file->refs[used-1], &r)) file->refs[used-1].hidden &= r.hidden;
        else file->refs[used++] = r;
    }
    if (used && used < capacity / 2) {
        void *p = realloc(file->refs, used * sizeof(*file->refs));
        if (p) file->refs = p;
    }
    file->count = used;
    return BC_OK;
}

static BCResult bc_fingerprint(const char *source, size_t size, BCFingerprint *out, BCSwiftFile *file) {
    if (!out) return BC_INVALID;
    *out = (BCFingerprint){0};
    if (!source && size) return BC_INVALID;
    if (size >= UINT32_MAX) return BC_TOO_LARGE;
    if (!source) source = "";
    BCDigest exact = bc_sha256(source, size);
    BCFp f = {.source = source, .out = out};
    Arena arena;
    arena_init(&arena, 16384);
    bool ok = false;
    if (!memchr(source, 0, size) && bc_fp_lex(&f, (uint32_t)size)) {
        ParseResult parsed = {0};
        SourceFile *parsed_file = parse_source_file(&arena, source, (uint32_t)size, &parsed);
        BCSha surface, implementation;
        bc_sha_init(&f.lookup_context);
        bc_sha_init(&surface);
        bc_sha_init(&implementation);
        BCFpScope root = {.surface = &surface};
        ok = parsed_file && parsed.ok &&
             bc_fp_decls(&f, parsed_file->decls, parsed_file->decl_count, 0, f.count, root, 0);
        if (ok) {
            bc_fp_tokens(&f, &implementation, 0, f.count);
            out->implementation = bc_sha_finish(&implementation);
            out->surface = bc_sha_finish(&surface);
            bc_fp_groups(&f);
            if (file) {
                f.error = bc_fp_references(file, &f);
                ok = f.error == BC_OK;
            }
        }
    }
    free(f.tokens);
    arena_free(&arena);
    if (!ok) {
        bc_fingerprint_free(out);
        if (f.error != BC_OK) return f.error;
        out->conservative = true;
        out->implementation = out->surface = exact;
    }
    out->source = exact;
    return BC_OK;
}

BCResult bc_swift_fingerprint(const char *source, size_t size, BCFingerprint *out) {
    return bc_fingerprint(source, size, out, NULL);
}

/* A shared lookup set keeps both storage and traversal proportional to the
 * number of declarations plus distinct references, even for many overloads.
 * The qualified names stay on the edges for per-declaration invalidation. */
typedef struct {
    BCReference leaf;
    BCDependency edge;
} BCProvider;

static int bc_provider_order(const void *a, const void *b) {
    const BCProvider *x = a, *y = b;
    return bc_ref_order(&x->leaf, &y->leaf);
}

static const BCProvider *bc_find_provider(const BCProvider *providers, size_t n,
                                           const BCReference *ref) {
    size_t lo = 0;
    while (lo < n) {
        size_t mid = lo + (n - lo) / 2;
        int cmp = bc_ref_order(&providers[mid].leaf, ref);
        if (!cmp) return providers + mid;
        if (cmp < 0) lo = mid + 1;
        else n = mid;
    }
    return NULL;
}

static char *bc_node_name(char kind, const char *name) {
    size_t n = strlen(name);
    if (n > SIZE_MAX - 2) return NULL;
    char *p = malloc(n + 2);
    if (p) {
        p[0] = kind;
        memcpy(p + 1, name, n + 1);
    }
    return p;
}

/* Share an edge list between each artifact and its provider. Clients see
 * only the public prefix. Changing a private helper's callees therefore
 * rebuilds the artifact without changing its clients' transitive digests. */
static BCResult bc_link_files(const char *const *names, BCSwiftFile *files, size_t count,
                              BCDigest config, bool exact, BCBuildKey *out) {
    size_t declared = 0, refs = 0;
    bool fallback = false;
    for (size_t i = 0; i < count; ++i) {
        if (files[i].fingerprint.count > SIZE_MAX - declared || files[i].count > SIZE_MAX - refs)
            return BC_TOO_LARGE;
        declared += files[i].fingerprint.count;
        refs += files[i].count;
        fallback |= files[i].fingerprint.conservative;
    }
    if (fallback) declared = refs = 0;
    if (declared > SIZE_MAX / sizeof(BCProvider) ||
        declared > SIZE_MAX / sizeof(BCUnit) - 2*count - 1 ||
        declared + 2*count > SIZE_MAX / sizeof(BCDependency) ||
        refs > SIZE_MAX / sizeof(BCDependency) - declared - 2*count) return BC_TOO_LARGE;
    size_t capacity = 2*count + declared + 1;
    BCUnit *units = calloc(capacity, sizeof(*units));
    BCBuildKey *keys = calloc(capacity, sizeof(*keys));
    BCProvider *providers = declared ? malloc(declared * sizeof(*providers)) : NULL;
    BCDependency *edges = malloc((declared + refs + 2*count) * sizeof(*edges));
    BCResult result = BC_NOMEM;
    size_t nodes = 2*count, n = 0, used = 0;
    BCFingerprint empty = {0};
    if (!units || !keys || (declared && !providers) || !edges) goto done;
    for (size_t i = 0; i < count; ++i) {
        const BCFingerprint *fp = &files[i].fingerprint;
        units[i] = (BCUnit){bc_node_name('F', names[i]), fp, config, NULL, 0};
        units[count+i] = (BCUnit){bc_node_name('P', names[i]), fp, config, NULL, 0};
        if (!units[i].name || !units[count+i].name) goto done;
        if (fallback) {
            edges[used++] = (BCDependency){units[count+i].name, NULL};
            continue;
        }
        for (size_t j = 0; j < fp->count; ++j) {
            const char *name = fp->declarations[j].name, *leaf = name, *dot;
            while ((dot = strchr(leaf, '.')) && dot != leaf) leaf = dot + 1;
            providers[n++] = (BCProvider){{leaf, (uint32_t)strlen(leaf), false},
                                          {units[count+i].name, name}};
        }
    }
    if (fallback) {
        /* An unparsed unit may provide or consume any name. */
        units[nodes++] = (BCUnit){bc_node_name('L', ""), &empty, config, edges, used};
        if (!units[nodes-1].name) goto done;
    }
    if (n > 1) qsort(providers, n, sizeof(*providers), bc_provider_order);
    size_t groups = 0;
    for (size_t i = 0; i < n;) {
        BCProvider group = providers[i++];
        if (i < n && !bc_provider_order(&group, &providers[i])) {
            size_t start = used;
            edges[used++] = group.edge;
            while (i < n && !bc_provider_order(&group, &providers[i]))
                edges[used++] = providers[i++].edge;
            char *name = bc_node_name('L', group.leaf.text);
            if (!name) goto done;
            units[nodes++] = (BCUnit){name, &empty, config, edges + start, used - start};
            group.edge = (BCDependency){name, NULL};
        }
        providers[groups++] = group;
    }
    for (size_t i = 0; i < count; ++i) {
        size_t start = used;
        for (int hidden = 0; hidden <= 1; ++hidden) {
            BCUnit *unit = &units[hidden ? i : count+i];
            if (fallback && hidden) edges[used++] = (BCDependency){units[2*count].name, NULL};
            for (size_t j = 0; !fallback && j < files[i].count; ++j) {
                const BCReference *r = &files[i].refs[j];
                if (r->hidden != hidden) continue;
                const BCProvider *p = bc_find_provider(providers, groups, r);
                /* Keep local edges too. A client of an outer type also
                 * depends on the layout of fields defined in this file.
                 * The component walk hashes each such lookup once. */
                if (p) edges[used++] = p->edge;
            }
            unit->dependencies = edges + start;
            unit->dependency_count = used - start;
        }
    }
    result = bc_compute_keys(units, nodes, exact, keys);
    if (result == BC_OK) memcpy(out, keys, count * sizeof(*out));
done:
    if (units) for (size_t i = 0; i < nodes; ++i) free((char *)units[i].name);
    free(units);
    free(keys);
    free(providers);
    free(edges);
    return result;
}

BCResult bc_swift_units(const char *const *names, const BCBytes *sources, size_t count,
                        BCDigest configuration, bool exact_source, BCBuildKey *keys) {
    if (!count) return BC_OK;
    if (!names || !sources || !keys || count > SIZE_MAX / sizeof(BCSwiftFile) ||
        count > SIZE_MAX / sizeof(BCUnit) / 3) return BC_INVALID;
    BCSwiftFile *files = calloc(count, sizeof(*files));
    if (!files) return BC_NOMEM;
    BCResult result = BC_OK;
    for (size_t i = 0; i < count; ++i) {
        if (!names[i] || !names[i][0]) { result = BC_INVALID; break; }
        result = bc_fingerprint(sources[i].data, sources[i].size, &files[i].fingerprint, files+i);
        if (result != BC_OK) break;
    }
    if (result == BC_OK)
        result = bc_link_files(names, files, count, configuration, exact_source, keys);
    for (size_t i = 0; i < count; ++i) {
        bc_fingerprint_free(&files[i].fingerprint);
        free(files[i].refs);
    }
    free(files);
    return result;
}
