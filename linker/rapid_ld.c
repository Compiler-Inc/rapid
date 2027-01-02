/*
 * rapid_ld.c — Fast multi-threaded native arm64 Mach-O linker + in-process ad-hoc signer
 *              for iOS, iOS Simulator, and macOS (MH_EXECUTE and MH_DYLIB).
 *
 * Features:
 *   - Supports --platform ios (PLATFORM_IOS=2), ios-simulator (PLATFORM_IOSSIMULATOR=7), and macos (PLATFORM_MACOS=1)
 *   - Supports MH_EXECUTE and MH_DYLIB (-dylib, -install_name, real LC_DYLD_EXPORTS_TRIE)
 *   - Links arm64 objects, dylibs, indexed BSD archives and XCFramework libraries.
 *     Selects FAT32/FAT64 slices and loads members on demand.
 *   - Optional atom reachability, section-content UUIDs and link maps.
 *   - mmap-backed RSM2 prebuilt hash-table SDK symbol map (instant startup)
 *     plus backward compatibility with legacy sdk_symmap.bin format
 *   - Zero-double-copy direct segment allocation + parallel pthread execution:
 *       * Parallel input mmap, header/section parsing & external symbol pre-hashing
 *       * 64-way hash-sharded parallel symbol table merge (deterministic winner rules)
 *       * Parallel relocation scanning & read-only RSM2 symbol resolution
 *       * Parallel fused section copy + arm64 relocation application (L1/L2 cache-local)
 *       * Parallel page-bucketed chained fixup sorting & encoding
 *       * Parallel chunked LC_UUID & 4 KB or 16 KB CodeDirectory SHA-256
 *       * Signed image emission
 *     Zero thread-spawn overhead on small links (<= 16 inputs or <= 1 MB data).
 *   - 100% deterministic output across thread counts (-j1, -j8, -j12, auto).
 *   - Optional --stats flag for per-phase timing breakdown and -j<N> thread control.
 *   - Fails loudly with exit code 3 and "UNSUPPORTED: ..." on unhandled relocs/features
 *     so callers can diagnose unsupported input explicitly.
 */
#include "codesign.h"
#include "ld_options.h"
#include "macho_archive.h"
#include "macho_tools.h"
#include "tbd_parse.h"

#include <CommonCrypto/CommonDigest.h>
#include <ar.h>
#include <errno.h>
#include <fcntl.h>
#include <libkern/OSByteOrder.h>
#include <limits.h>
#include <mach-o/arm64/reloc.h>
#include <mach-o/compact_unwind_encoding.h>
#include <mach-o/fat.h>
#include <mach-o/fixup-chains.h>
#include <mach-o/loader.h>
#include <mach-o/nlist.h>
#include <mach-o/ranlib.h>
#include <mach-o/reloc.h>
#include <mach-o/stab.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/attr.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <sys/uio.h>
#include <sys/vnode.h>
#include <time.h>
#include <unistd.h>

#define PAGE_SZ 0x4000ULL /* 16 KiB arm64 page */
#define EXEC_BASE_VM 0x100000000ULL
#define EXIT_UNSUPPORTED LD_EXIT_UNSUPPORTED
#define MAX_THREADS 16
#define GSYM_SHARDS 64
#define GSYM_SHARD_SHIFT 58 /* top 6 bits of 64-bit hash */
#define UUID_CHUNK_SZ (4ULL * 1024ULL * 1024ULL)
#define SMALL_INPUT_THRESHOLD 16
#define SMALL_BYTES_THRESHOLD (1024ULL * 1024ULL)

#ifndef PLATFORM_IOS
#define PLATFORM_IOS 2
#endif
#ifndef PLATFORM_IOSSIMULATOR
#define PLATFORM_IOSSIMULATOR 7
#endif
#ifndef PLATFORM_MACOS
#define PLATFORM_MACOS 1
#endif
#ifndef MH_WEAK_DEFINES
#define MH_WEAK_DEFINES 0x00008000u
#endif
#ifndef MH_BINDS_TO_WEAK
#define MH_BINDS_TO_WEAK 0x00010000u
#endif
#ifndef MH_NO_REEXPORTED_DYLIBS
#define MH_NO_REEXPORTED_DYLIBS 0x100000u
#endif
#ifndef MH_HAS_TLV_DESCRIPTORS
#define MH_HAS_TLV_DESCRIPTORS 0x00800000u
#endif
#ifndef EXPORT_SYMBOL_FLAGS_KIND_ABSOLUTE
#define EXPORT_SYMBOL_FLAGS_KIND_ABSOLUTE 0x02u
#endif
#ifndef LC_REEXPORT_DYLIB
#define LC_REEXPORT_DYLIB (0x1f | LC_REQ_DYLD)
#endif

static uint64_t g_base_vm = EXEC_BASE_VM;
static LdOptions options;
static MtSymbol *g_dead_symbols;
static size_t g_dead_count;

/* Either thread kind may stop the link here. Nothing has been written yet, and
 * _exit skips the handlers that would wait for the calling worker. */
static _Noreturn void ld_fatal(int code, const char *message) {
    fprintf(stderr, "%s\n", message);
    _exit(code);
}

static void *ld_need(void *p) {
    if (!p) ld_fatal(2, "rapid-ld: out of memory");
    return p;
}

static inline double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec * 1e-6;
}

static inline size_t align_up(size_t x, size_t a) { return a ? (x + a - 1) & ~(a - 1) : x; }
static inline uint64_t align_up64(uint64_t x, uint64_t a) { return a ? (x + a - 1) & ~(a - 1) : x; }

static inline uint64_t hash_str_len(const char *s, size_t *out_len) {
    uint64_t h = 14695981039346656037ULL;
    const unsigned char *p = (const unsigned char *)s;
    while (*p) {
        h ^= *p++;
        h *= 1099511628211ULL;
    }
    *out_len = (size_t)((const char *)p - s);
    return h;
}

static inline uint64_t fnv1a_bytes(const char *s, size_t len) {
    uint64_t h = 14695981039346656037ULL;
    for (size_t i = 0; i < len; i++) {
        h ^= (uint8_t)s[i];
        h *= 1099511628211ULL;
    }
    return h;
}

/* ---------- Persistent Reusable Thread Pool ---------- */
typedef void (*PoolFn)(int tid, int nthreads, void *ctx);

typedef struct {
    int nworkers;
    pthread_t threads[MAX_THREADS];
    uint64_t initial_gen[MAX_THREADS];
    pthread_mutex_t mu;
    pthread_cond_t cv_work;
    pthread_cond_t cv_done;
    uint64_t gen;
    int pending;
    bool shutdown;
    PoolFn fn;
    void *ctx;
    int active_nthreads;
} ThreadPool;

static ThreadPool g_pool;
static bool g_pool_inited = false;

static void *pool_worker_main(void *arg) {
    int tid = (int)(intptr_t)arg;
    uint64_t seen_gen = g_pool.initial_gen[tid];
    for (;;) {
        pthread_mutex_lock(&g_pool.mu);
        while (!g_pool.shutdown && g_pool.gen == seen_gen) {
            pthread_cond_wait(&g_pool.cv_work, &g_pool.mu);
        }
        if (g_pool.shutdown) {
            pthread_mutex_unlock(&g_pool.mu);
            return NULL;
        }
        seen_gen = g_pool.gen;
        PoolFn fn = g_pool.fn;
        void *ctx = g_pool.ctx;
        int nt = g_pool.active_nthreads;
        pthread_mutex_unlock(&g_pool.mu);

        if (tid < nt) fn(tid, nt, ctx);

        pthread_mutex_lock(&g_pool.mu);
        if (--g_pool.pending == 0) {
            pthread_cond_signal(&g_pool.cv_done);
        }
        pthread_mutex_unlock(&g_pool.mu);
    }
}

static int detect_perf_cpus(void) {
    int ncpu = 0;
    size_t sz = sizeof(ncpu);
    if (sysctlbyname("hw.perflevel0.logicalcpu", &ncpu, &sz, NULL, 0) != 0 || ncpu <= 0) {
        sz = sizeof(ncpu);
        if (sysctlbyname("hw.ncpu", &ncpu, &sz, NULL, 0) != 0 || ncpu <= 0) ncpu = 1;
    }
    if (ncpu > MAX_THREADS) ncpu = MAX_THREADS;
    return ncpu;
}

static void pool_ensure_threads(int nthreads) {
    if (nthreads <= 1) return;
    if (nthreads > MAX_THREADS) nthreads = MAX_THREADS;
    int need_workers = nthreads - 1;
    if (!g_pool_inited) {
        memset(&g_pool, 0, sizeof(g_pool));
        pthread_mutex_init(&g_pool.mu, NULL);
        pthread_cond_init(&g_pool.cv_work, NULL);
        pthread_cond_init(&g_pool.cv_done, NULL);
        g_pool_inited = true;
    }
    while (g_pool.nworkers < need_workers) {
        int tid = g_pool.nworkers + 1;
        /* A growing pool must not replay a previous phase's stack context. */
        g_pool.initial_gen[tid] = g_pool.gen;
        if (pthread_create(&g_pool.threads[g_pool.nworkers], NULL, pool_worker_main, (void *)(intptr_t)tid) != 0) {
            break;
        }
        g_pool.nworkers++;
    }
}

static void pool_shutdown(void) {
    if (!g_pool_inited) return;
    pthread_mutex_lock(&g_pool.mu);
    g_pool.shutdown = true;
    pthread_cond_broadcast(&g_pool.cv_work);
    pthread_mutex_unlock(&g_pool.mu);
    for (int i = 0; i < g_pool.nworkers; i++) {
        pthread_join(g_pool.threads[i], NULL);
    }
    pthread_mutex_destroy(&g_pool.mu);
    pthread_cond_destroy(&g_pool.cv_work);
    pthread_cond_destroy(&g_pool.cv_done);
    g_pool_inited = false;
}

static void pool_run(int nthreads, PoolFn fn, void *ctx) {
    if (nthreads <= 1) {
        fn(0, 1, ctx);
        return;
    }
    pool_ensure_threads(nthreads);
    int actual = g_pool.nworkers + 1;
    if (nthreads < actual) actual = nthreads;
    if (actual <= 1) {
        fn(0, 1, ctx);
        return;
    }
    pthread_mutex_lock(&g_pool.mu);
    g_pool.fn = fn;
    g_pool.ctx = ctx;
    g_pool.active_nthreads = actual;
    g_pool.pending = g_pool.nworkers;
    g_pool.gen++;
    pthread_cond_broadcast(&g_pool.cv_work);
    pthread_mutex_unlock(&g_pool.mu);

    fn(0, actual, ctx);

    pthread_mutex_lock(&g_pool.mu);
    while (g_pool.pending > 0) {
        pthread_cond_wait(&g_pool.cv_done, &g_pool.mu);
    }
    pthread_mutex_unlock(&g_pool.mu);
}

/* ---------- Utility & I/O Helpers ---------- */
static bool read_uleb128(const uint8_t **pp, const uint8_t *end, uint64_t *out) {
    uint64_t result = 0;
    for (unsigned shift = 0; shift <= 63 && *pp < end; shift += 7) {
        uint8_t b = *(*pp)++;
        if (shift == 63 && b > 1) return false;
        result |= (uint64_t)(b & 0x7F) << shift;
        if (!(b & 0x80)) {
            *out = result;
            return true;
        }
    }
    return false;
}

static bool read_sleb128(const uint8_t **pp, const uint8_t *end, int64_t *out) {
    int64_t result = 0;
    unsigned shift = 0;
    uint8_t b = 0;
    while (*pp < end && shift < 64) {
        b = *(*pp)++;
        result |= (int64_t)(b & 0x7F) << shift;
        shift += 7;
        if (!(b & 0x80)) {
            if (shift < 64 && (b & 0x40)) result |= -((int64_t)1 << shift);
            *out = result;
            return true;
        }
    }
    return false;
}

static void write_uleb128(uint8_t **pp, uint64_t v) {
    uint8_t *p = *pp;
    do {
        uint8_t b = (uint8_t)(v & 0x7F);
        v >>= 7;
        if (v != 0) b |= 0x80;
        *p++ = b;
    } while (v != 0);
    *pp = p;
}

static size_t uleb128_size(uint64_t v) {
    size_t n = 1;
    while (v >= 0x80) { v >>= 7; n++; }
    return n;
}

/* Names and section contents borrow input storage until all link phases
 * finish. A size of zero denotes a slab allocated together with its header. */
typedef struct LdMapping {
    struct LdMapping *next;
    void *base;
    size_t size;
} LdMapping;
static LdMapping *g_mappings;

static void remember_input(LdMapping *m) {
    /* Writers only push. The sole reader runs after the workers join. */
    m->next = __atomic_exchange_n(&g_mappings, m, __ATOMIC_RELAXED);
}

typedef struct {
    uint8_t *next;
    size_t available;
} InputSlab;

static uint8_t *read_small_object(int fd, size_t size, InputSlab *slab) {
    const size_t capacity = 2 * 1024 * 1024;
    size_t need = (size + 7) & ~(size_t)7;
    if (slab->available < need) {
        LdMapping *m = malloc(sizeof(*m) + capacity);
        if (!m) return NULL;
        m->size = 0;
        m->base = m + 1;
        remember_input(m);
        slab->next = m->base;
        slab->available = capacity;
    }
    uint8_t *buf = slab->next;
    size_t got = 0;
    while (got < size) {
        ssize_t n = read(fd, buf + got, size - got);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return NULL;
        got += (size_t)n;
    }
    slab->next += need;
    slab->available -= need;
    return buf;
}

typedef struct {
    dev_t device;
    ino_t inode;
} InputIdentity;

/* Optional local cache of complete, unmodified .o files. A hit replaces
 * only the input read. The ordinary slice and object validators still run.
 * No pointers or linker state go on disk. */
enum { CACHE_OBJECT_LIMIT = 8 * 1024 * 1024, CACHE_SIZE_LIMIT = 256 * 1024 * 1024 };
typedef struct {
    uint64_t device, inode, size;
    int64_t mtime, ctime;
    uint32_t mtime_ns, ctime_ns;
    uint64_t generation;
} ObjectStamp;

typedef struct {
    ObjectStamp stamp;
    uint64_t offset;
    uint8_t digest[CC_SHA256_DIGEST_LENGTH];
} ObjectRecord;

typedef struct {
    char magic[8];
    uint64_t count;
    uint8_t digest[CC_SHA256_DIGEST_LENGTH];
} ObjectHeader;

typedef struct {
    ObjectRecord record;
    const uint8_t *bytes;
    bool hit;
} ObjectSource;

typedef struct {
    const char *path;
    const uint8_t *mapping;
    const ObjectRecord **slots;
    size_t mask;
    ObjectSource *sources;
    size_t hits, misses;
    InputIdentity identity;
    bool exists, writable;
} ObjectCache;

/* Times alone cannot identify content. Some volumes round them, and a write
 * through a shared mapping leaves them alone. The volume's generation count
 * changes with every write and is zero while a writable mapping exists.
 * Without a count the file is never cached. Read it before the content. */
static bool object_stamp(const char *path, int fd, ObjectStamp *out) {
    struct attrlist want = {
        .bitmapcount = ATTR_BIT_MAP_COUNT,
        .commonattr = ATTR_CMN_RETURNED_ATTRS | ATTR_CMN_DEVID | ATTR_CMN_OBJTYPE | ATTR_CMN_MODTIME |
                      ATTR_CMN_CHGTIME | ATTR_CMN_GEN_COUNT | ATTR_CMN_FILEID,
        .fileattr = ATTR_FILE_DATALENGTH
    };
    struct __attribute__((packed, aligned(4))) {
        uint32_t length;
        attribute_set_t got;
        dev_t device;
        fsobj_type_t type;
        struct timespec mtime, ctime;
        uint32_t generation;
        uint64_t inode;
        off_t size;
    } a = {0};
    if (path ? getattrlist(path, &want, &a, sizeof(a), FSOPT_ATTR_CMN_EXTENDED)
             : fgetattrlist(fd, &want, &a, sizeof(a), FSOPT_ATTR_CMN_EXTENDED)) return false;
    if (a.length != sizeof(a) || a.got.commonattr != want.commonattr || a.got.fileattr != want.fileattr ||
        a.type != VREG || !a.generation || a.size <= 0 || a.size > CACHE_OBJECT_LIMIT) return false;
    *out = (ObjectStamp){(uint64_t)a.device, a.inode, (uint64_t)a.size, a.mtime.tv_sec, a.ctime.tv_sec,
                         (uint32_t)a.mtime.tv_nsec, (uint32_t)a.ctime.tv_nsec, a.generation};
    return true;
}

static uint8_t *load_file_ro(const char *path, size_t *out_len, InputSlab *slab, InputIdentity *id,
                             ObjectSource *source, uint64_t *out_mtime) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) return NULL;
    struct stat st;
    if (fstat(fd, &st) != 0 || st.st_size < 0) { close(fd); return NULL; }
    if (id) *id = (InputIdentity){st.st_dev, st.st_ino};
    if (out_mtime) *out_mtime = st.st_mtime > 0 ? (uint64_t)st.st_mtime : 0;
    if (source) object_stamp(NULL, fd, &source->record.stamp);
    size_t sz = (size_t)st.st_size;
    if (sz == 0) { close(fd); *out_len = 0; return NULL; }
    /* A separate mapping costs at least one VM page per tiny object. One
     * worker-local read into final storage avoids both faults and unmaps.
     * Archives and larger objects stay mapped for zero-copy slicing. */
    if (slab && sz <= 262144 && S_ISREG(st.st_mode)) {
        uint8_t *bytes = read_small_object(fd, sz, slab);
        close(fd);
        if (bytes) *out_len = sz;
        return bytes;
    }
    void *p = mmap(NULL, sz, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);
    if (p == MAP_FAILED) return NULL;
    LdMapping *m = malloc(sizeof(*m));
    if (!m) { munmap(p, sz); return NULL; }
    m->base = p;
    m->size = sz;
    remember_input(m);
    *out_len = sz;
    return (uint8_t *)p;
}

static uint8_t *mmap_file_ro(const char *path, size_t *out_len) {
    return load_file_ro(path, out_len, NULL, NULL, NULL, NULL);
}

static const char object_magic[8] = "RLDOBJ2";

static void object_cache_free(ObjectCache *cache) {
    free(cache->sources);
    free(cache->slots);
}

static size_t object_bucket(ObjectStamp stamp, size_t mask) {
    uint64_t key = stamp.inode ^ (stamp.device << 32);
    return (size_t)(((key ^ (key >> 32)) * UINT64_C(0x9e3779b97f4a7c15)) & mask);
}

static bool object_digest(const void *data, size_t size, const uint8_t *expected) {
    uint8_t digest[CC_SHA256_DIGEST_LENGTH];
    CC_SHA256(data, (CC_LONG)size, digest);
    return !memcmp(digest, expected, sizeof(digest));
}

static void object_cache_index(ObjectCache *cache, size_t len) {
    /* Validate the directory before deriving pointers. Partial caches
     * become cold misses. Check each payload only when it is requested. */
    const ObjectHeader *h = (const ObjectHeader *)cache->mapping;
    if (len < sizeof(*h) || !h->count || h->count > (len - sizeof(*h)) / sizeof(ObjectRecord))
        return;
    const ObjectRecord *dir = (const ObjectRecord *)(h + 1);
    size_t bytes = h->count * sizeof(*dir);
    if (!object_digest(dir, bytes, h->digest)) return;
    size_t offset = sizeof(*h) + bytes;
    for (size_t i = 0; i < h->count; ++i) {
        uint64_t size = dir[i].stamp.size;
        if (!size || size > CACHE_OBJECT_LIMIT || dir[i].offset != offset ||
            offset > len || size > len - offset) return;
        offset += align_up((size_t)size, 8);
    }
    if (offset != len) return;
    size_t capacity = 8;
    while (capacity < 2 * h->count) capacity *= 2;
    cache->slots = calloc(capacity, sizeof(*cache->slots));
    if (!cache->slots) return;
    cache->mask = capacity - 1;
    for (size_t i = 0; i < h->count; ++i) {
        size_t p = object_bucket(dir[i].stamp, cache->mask);
        for (int probe = 0; probe < 64; ++probe, p = (p + 1) & cache->mask) {
            const ObjectRecord *prior = cache->slots[p];
            if (!prior || !memcmp(&prior->stamp, &dir[i].stamp, sizeof(ObjectStamp))) {
                cache->slots[p] = dir + i;
                break;
            }
        }
    }
}

static void object_cache_open(ObjectCache *cache, const char *path, size_t count) {
    cache->path = path;
    struct stat st;
    if (lstat(path, &st)) {
        if (errno != ENOENT) return;
    } else {
        cache->exists = true;
        cache->identity = (InputIdentity){st.st_dev, st.st_ino};
        /* Never replace a symlink or an unrelated file passed by mistake. */
        if (!S_ISREG(st.st_mode) || st.st_nlink != 1 || st.st_uid != geteuid() ||
            (st.st_mode & 022) || (st.st_size && st.st_size < (off_t)sizeof(object_magic)) ||
            st.st_size > CACHE_SIZE_LIMIT) return;
        if (st.st_size) {
            size_t len = 0;
            cache->mapping = load_file_ro(path, &len, NULL, &cache->identity, NULL, NULL);
            /* Deleted since lstat, so there is no cache yet. */
            if (!cache->mapping && errno == ENOENT) cache->exists = false;
            else if (!cache->mapping || len < sizeof(object_magic) || len > CACHE_SIZE_LIMIT ||
                memcmp(cache->mapping, object_magic, sizeof(object_magic))) return;
            else object_cache_index(cache, len);
        }
    }
    cache->sources = calloc(count, sizeof(*cache->sources));
    cache->writable = cache->sources != NULL;
}

static const uint8_t *object_cache_lookup(const ObjectCache *cache, ObjectSource *source,
                                          const char *path, size_t *length, InputIdentity *id) {
    ObjectStamp stamp;
    if (!cache->slots || !object_stamp(path, -1, &stamp)) return NULL;
    size_t p = object_bucket(stamp, cache->mask);
    for (int probe = 0; probe < 64; ++probe, p = (p + 1) & cache->mask) {
        const ObjectRecord *r = cache->slots[p];
        if (!r) break;
        if (memcmp(&stamp, &r->stamp, sizeof(stamp))) continue;
        const uint8_t *data = cache->mapping + r->offset;
        if (!object_digest(data, stamp.size, r->digest)) break;
        source->record = *r;
        source->hit = true;
        *length = stamp.size;
        *id = (InputIdentity){(dev_t)stamp.device, (ino_t)stamp.inode};
        return data;
    }
    return NULL;
}

/* One fixed name per cache, so a killed link leaves at most one file and the
 * next publisher reuses it. The lock is held until the rename or removal. */
static int object_cache_temp(const char *temp, bool *busy) {
    int fd = open(temp, O_RDWR | O_CREAT | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC, 0600);
    if (fd < 0) return -1;
    struct stat st, now;
    char magic[sizeof(object_magic)];
    if (flock(fd, LOCK_EX | LOCK_NB)) {
        *busy = errno == EWOULDBLOCK;
    } else if (!fstat(fd, &st) && S_ISREG(st.st_mode) && st.st_uid == geteuid()) {
        /* The previous holder may have renamed or removed what we opened. */
        *busy = lstat(temp, &now) || now.st_dev != st.st_dev || now.st_ino != st.st_ino;
        if (!*busy && st.st_nlink == 1 &&
            (!st.st_size || (pread(fd, magic, sizeof(magic), 0) == (ssize_t)sizeof(magic) &&
                             !memcmp(magic, object_magic, sizeof(magic)))) &&
            !ftruncate(fd, 0)) return fd;
    }
    close(fd);
    return -1;
}

/* Publish only after the link succeeds. Readers keep their previous mapping.
 * A competing link may publish first. Its cache stays, and that is no error. */
static bool object_cache_publish(ObjectCache *cache, size_t count) {
    size_t entries = 0, bytes = sizeof(ObjectHeader);
    bool changed = false, busy = false;
    for (size_t i = 0; i < count; ++i) {
        ObjectSource *s = &cache->sources[i];
        if (!s->bytes) continue;
        if (s->hit) ++cache->hits;
        else ++cache->misses;
        size_t cost = sizeof(ObjectRecord) + align_up(s->record.stamp.size, 8);
        if (cost > CACHE_SIZE_LIMIT - bytes) {
            s->bytes = NULL;
            continue;
        }
        changed |= !s->hit;
        bytes += cost;
        ++entries;
    }
    if (!changed) return true;
    ObjectRecord *dir = malloc(entries * sizeof(*dir));
    if (!dir) return false;
    size_t offset = sizeof(ObjectHeader) + entries * sizeof(*dir), n = 0;
    for (size_t i = 0; i < count; ++i) {
        ObjectSource *s = &cache->sources[i];
        if (!s->bytes) continue;
        dir[n] = s->record;
        dir[n++].offset = offset;
        offset += align_up(s->record.stamp.size, 8);
    }
    ObjectHeader h = {.count = entries};
    memcpy(h.magic, object_magic, sizeof(h.magic));
    CC_SHA256(dir, (CC_LONG)(n * sizeof(*dir)), h.digest);
    char temp[4096];
    int len = snprintf(temp, sizeof(temp), "%s.tmp", cache->path);
    int fd = len > 0 && (size_t)len < sizeof(temp) ? object_cache_temp(temp, &busy) : -1;
    FILE *out = fd >= 0 ? fdopen(fd, "wb") : NULL;
    bool ok = out && fwrite(&h, sizeof(h), 1, out) && fwrite(dir, n * sizeof(*dir), 1, out);
    free(dir);
    for (size_t i = 0; ok && i < count; ++i) {
        ObjectSource *s = &cache->sources[i];
        if (!s->bytes) continue;
        size_t size = s->record.stamp.size, pad = align_up(size, 8) - size;
        uint64_t zero = 0;
        ok = fwrite(s->bytes, 1, size, out) == size && fwrite(&zero, 1, pad, out) == pad;
    }
    ok = ok && !fflush(out);
    if (ok && cache->exists) {
        struct stat st;
        busy = lstat(cache->path, &st) || st.st_dev != cache->identity.device ||
               st.st_ino != cache->identity.inode || st.st_nlink != 1;
        ok = !busy && !rename(temp, cache->path);
    } else if (ok) {
        ok = !renamex_np(temp, cache->path, RENAME_EXCL);
        busy = !ok && errno == EEXIST;
    }
    if (fd >= 0 && !ok) unlink(temp);
    if (out) fclose(out);
    else if (fd >= 0) close(fd);
    return ok || busy;
}

/* Small fat alignments and short archive headers can leave native object
 * records unaligned. Only copied slices and extracted members need storage. */
typedef struct ArCopy {
    struct ArCopy *next;
    _Alignas(8) uint8_t data[];
} ArCopy;

static ArCopy *g_ar_copies;
static pthread_mutex_t g_ar_copy_lock = PTHREAD_MUTEX_INITIALIZER;

static const uint8_t *ar_aligned(const uint8_t *data, size_t size) {
    if (!((uintptr_t)data & 7)) return data;
    if (size > PTRDIFF_MAX - sizeof(ArCopy)) return NULL;
    ArCopy *copy = malloc(sizeof(*copy) + size);
    if (!copy) return NULL;
    memcpy(copy->data, data, size);
    pthread_mutex_lock(&g_ar_copy_lock);
    copy->next = g_ar_copies;
    g_ar_copies = copy;
    pthread_mutex_unlock(&g_ar_copy_lock);
    return copy->data;
}

static const uint8_t *select_arm64_slice(const uint8_t *buf, size_t len, size_t *out_len) {
    *out_len = 0;
    if (!buf || len < 8) return NULL;
    uint32_t magic;
    memcpy(&magic, buf, sizeof(magic));
    if (magic == FAT_CIGAM || magic == FAT_MAGIC || magic == FAT_CIGAM_64 || magic == FAT_MAGIC_64) {
        MaSlice slice;
        MaArch arch = {MA_CPU_ARM64, MA_ARM64_ALL};
        if (ma_fat_select((MaBytes){buf, len}, arch, false, &slice) != MA_OK) return NULL;
        buf = slice.bytes.data;
        len = slice.bytes.size;
    }
    if (len < 8 || memcmp(buf, "!<arch>\n", 8)) buf = ar_aligned(buf, len);
    if (buf) *out_len = len;
    return buf;
}

/* ---------- Simple Bump Arena for persistent strings ---------- */
typedef struct StrChunk {
    struct StrChunk *next;
    size_t used, cap;
    char data[];
} StrChunk;

static StrChunk *g_str_arena = NULL;

static char *arena_strdup_len(const char *s, size_t len) {
    size_t need = len + 1;
    if (!g_str_arena || g_str_arena->used + need > g_str_arena->cap) {
        size_t cap = need > 65536 ? need : 65536;
        StrChunk *c = ld_need(malloc(sizeof(StrChunk) + cap));
        c->next = g_str_arena;
        c->used = 0;
        c->cap = cap;
        g_str_arena = c;
    }
    char *dst = g_str_arena->data + g_str_arena->used;
    memcpy(dst, s, len);
    dst[len] = '\0';
    g_str_arena->used += need;
    return dst;
}

static char *arena_strdup(const char *s) {
    return arena_strdup_len(s, strlen(s));
}

/* ---------- Unified Dylib Dependency Table ---------- */
typedef struct {
    char *install_name;
    uint32_t current_version;
    uint32_t compat_version;
    int ord;
    int order;          /* place among the inputs */
    bool has_strong;
    bool has_weak;
    unsigned use;       /* LD_USE_ of the command line and of requests, added up */
    bool named;         /* on the command line, so it is loaded even if nothing of it is used */
    bool known;         /* `use` is set */
    bool read;          /* its symbols are entered under this entry */
} DylibEntry;

static DylibEntry *g_dylibs = NULL;
static int g_ndylibs = 0, g_cap_dylibs = 0;
static int g_input_order; /* place of the input that is being read */

static int get_or_add_dylib(const char *iname, uint32_t cur_ver, uint32_t compat_ver) {
    for (int i = 0; i < g_ndylibs; i++) {
        if (strcmp(g_dylibs[i].install_name, iname) == 0) {
            if (g_dylibs[i].current_version == 0 && cur_ver != 0) {
                g_dylibs[i].current_version = cur_ver;
                g_dylibs[i].compat_version = compat_ver;
            }
            return i;
        }
    }
    if (g_ndylibs == g_cap_dylibs) {
        g_cap_dylibs = g_cap_dylibs ? g_cap_dylibs * 2 : 64;
        g_dylibs = ld_need(realloc(g_dylibs, (size_t)g_cap_dylibs * sizeof(DylibEntry)));
    }
    int idx = g_ndylibs++;
    memset(&g_dylibs[idx], 0, sizeof(DylibEntry));
    g_dylibs[idx].install_name = arena_strdup(iname);
    g_dylibs[idx].current_version = cur_ver;
    g_dylibs[idx].compat_version = compat_ver;
    g_dylibs[idx].order = g_input_order;
    return idx;
}

/* What the command line says about a library counts for more than how others reach it. */
static void dylib_used_as(int index, unsigned use) {
    DylibEntry *d = &g_dylibs[index];
    bool named = !(use & LD_USE_REQUESTED);
    if (named && !d->named) {
        d->use = 0;
        d->order = g_input_order;
        d->named = true;
    } else if (!named && (d->named || d->known)) return;
    d->use |= use;
    d->known = true;
}

/* A client binds to such a library directly, even if it only came along with another one that re-exports it. Of the
 * libraries below /usr/lib and the frameworks of the system those are public that stand at the top. */
static bool dylib_public(const char *name) {
    static const char frameworks[] = "/System/Library/Frameworks/";
    if (options.no_implicit_dylibs) return false;
    if (!strncmp(name, "/usr/lib/", 9)) return !strchr(name + 9, '/');
    if (strncmp(name, frameworks, sizeof(frameworks) - 1)) return false;
    name += sizeof(frameworks) - 1;
    size_t length = strcspn(name, "./");
    const char *last = strrchr(name, '/');
    return name[length] == '.' && last && strlen(last + 1) >= length && !strncmp(last + 1, name, length);
}

static bool dylib_weak(const DylibEntry *d) {
    return (d->use & LD_USE_WEAK) || (!d->has_strong && d->has_weak);
}


/* ---------- Sharded Local Input Dylib Export Table (64 shards, L2-hot) ---------- */
#define LDSYM_SHARDS 64
#define LDSYM_SHARD_SHIFT 58

typedef struct {
    const char *name;
    uint64_t hash;
    uint32_t len;
    int dylib_table_idx;
} LocalDylibSym;

typedef struct {
    LocalDylibSym *slots;
    size_t cap, count;
} LdsymShard;

static LdsymShard g_ldsym_shards[LDSYM_SHARDS];

static inline void ldsym_shard_reserve(LdsymShard *sh, size_t extra) {
    size_t need = (sh->count + extra) * 2;
    if (need <= sh->cap) return;
    size_t ncap = sh->cap ? sh->cap : 256;
    while (ncap < need) ncap *= 2;
    LocalDylibSym *nht = ld_need(calloc(ncap, sizeof(LocalDylibSym)));
    size_t nmask = ncap - 1;
    for (size_t i = 0; i < sh->cap; i++) {
        if (!sh->slots[i].name) continue;
        size_t s = (size_t)sh->slots[i].hash & nmask;
        while (nht[s].name) s = (s + 1) & nmask;
        nht[s] = sh->slots[i];
    }
    free(sh->slots);
    sh->slots = nht;
    sh->cap = ncap;
}

static inline bool ldsym_shard_insert(LdsymShard *sh, const char *name, size_t len,
                                      uint64_t h, int didx, bool borrow) {
    if (!sh->cap || (sh->count + 1) * 2 > sh->cap) ldsym_shard_reserve(sh, 1);
    size_t mask = sh->cap - 1;
    size_t s = (size_t)h & mask;
    while (sh->slots[s].name) {
        if (sh->slots[s].hash == h && sh->slots[s].len == len &&
            memcmp(sh->slots[s].name, name, len) == 0) return false;
        s = (s + 1) & mask;
    }
    sh->slots[s].name = borrow ? name : arena_strdup_len(name, len);
    sh->slots[s].hash = h;
    sh->slots[s].len = (uint32_t)len;
    sh->slots[s].dylib_table_idx = didx;
    sh->count++;
    return true;
}

static void ldsym_insert(const char *name, size_t len, uint64_t h, int didx) {
    ldsym_shard_insert(&g_ldsym_shards[h >> LDSYM_SHARD_SHIFT], name, len, h, didx, false);
}

static inline int ldsym_lookup_hl(const char *name, size_t len, uint64_t h) {
    const LdsymShard *sh = &g_ldsym_shards[h >> LDSYM_SHARD_SHIFT];
    if (!sh->cap) return -1;
    size_t mask = sh->cap - 1;
    size_t s = (size_t)h & mask;
    while (sh->slots[s].name) {
        if (sh->slots[s].hash == h && sh->slots[s].len == len &&
            memcmp(sh->slots[s].name, name, len) == 0) {
            return sh->slots[s].dylib_table_idx;
        }
        s = (s + 1) & mask;
    }
    return -1;
}

typedef struct TbdKeepNode {
    struct TbdKeepNode *next;
    TbdIndex *tbd;
} TbdKeepNode;
static TbdKeepNode *g_tbd_keep = NULL;

typedef struct {
    char *path;
    uint64_t hash;
    const uint8_t *buf;
    size_t len;
    TbdIndex *tbd;
    TbdStatus status;
    bool is_tbd;
    bool tried;
    bool taken;
} ReexpEntry;

static ReexpEntry *g_reexp_ht = NULL;
static size_t g_reexp_cap = 0, g_reexp_count = 0;

static void reexp_cache_free(void) {
    if (g_reexp_ht) {
        for (size_t i = 0; i < g_reexp_cap; i++) {
            ReexpEntry *e = &g_reexp_ht[i];
            if (!e->path) continue;
            free(e->path);
            if (e->tbd && !e->taken) tbd_free(e->tbd);
        }
        free(g_reexp_ht);
        g_reexp_ht = NULL;
        g_reexp_cap = g_reexp_count = 0;
    }
}

static ReexpEntry *reexp_cache_find(const char *path, uint64_t h) {
    if (!g_reexp_cap) return NULL;
    size_t pos = (size_t)h & (g_reexp_cap - 1);
    while (g_reexp_ht[pos].path) {
        if (g_reexp_ht[pos].hash == h && strcmp(g_reexp_ht[pos].path, path) == 0)
            return &g_reexp_ht[pos];
        pos = (pos + 1) & (g_reexp_cap - 1);
    }
    return NULL;
}

static size_t reexp_cache_insert(char *owned_path, uint64_t h, bool *is_new) {
    if (g_reexp_count * 2 >= g_reexp_cap) {
        size_t ncap = g_reexp_cap ? g_reexp_cap * 2 : 256;
        ReexpEntry *nt = ld_need(calloc(ncap, sizeof(*nt)));
        for (size_t i = 0; i < g_reexp_cap; i++) {
            if (!g_reexp_ht[i].path) continue;
            size_t pos = (size_t)g_reexp_ht[i].hash & (ncap - 1);
            while (nt[pos].path) pos = (pos + 1) & (ncap - 1);
            nt[pos] = g_reexp_ht[i];
        }
        free(g_reexp_ht);
        g_reexp_ht = nt;
        g_reexp_cap = ncap;
    }
    size_t pos = (size_t)h & (g_reexp_cap - 1);
    while (g_reexp_ht[pos].path) {
        if (g_reexp_ht[pos].hash == h && strcmp(g_reexp_ht[pos].path, owned_path) == 0) {
            free(owned_path);
            *is_new = false;
            return pos;
        }
        pos = (pos + 1) & (g_reexp_cap - 1);
    }
    g_reexp_ht[pos].path = owned_path;
    g_reexp_ht[pos].hash = h;
    g_reexp_count++;
    *is_new = true;
    return pos;
}

typedef struct {
    TbdIndex *tbd;
    const char *doc_iname;
    uint32_t first_sym, count;
    int doc_didx;
    int override_didx;
    int order;
    unsigned use;
} TbdDocWork;

static TbdDocWork *g_tbd_work = NULL;
static size_t g_tbd_work_n = 0, g_tbd_work_cap = 0;

typedef struct {
    LocalDylibSym *data;
    size_t n, cap;
} LdsymVec;

typedef struct {
    const char *install_name;
    unsigned use;
    int order;
    uint32_t shard;
    uint32_t idx;
} LdsymOverride;

typedef struct {
    LdsymVec shards[LDSYM_SHARDS];
    LdsymOverride *overrides;
    size_t nov, cap_ov;
} LdsymWorkerOut;

typedef struct {
    const TbdDocWork *items;
    size_t count;
    LdsymWorkerOut *workers;
    int nworkers;
    int next_shard;
} LdsymFlushCtx;

static void ldsym_hash_worker(int tid, int nthreads, void *ctx) {
    LdsymFlushCtx *fc = (LdsymFlushCtx *)ctx;
    LdsymWorkerOut *wo = &fc->workers[tid];
    /* Partition by contiguous item range so shard insertion order matches serial order. */
    size_t lo = fc->count * (size_t)tid / (size_t)nthreads;
    size_t hi = fc->count * (size_t)(tid + 1) / (size_t)nthreads;
    for (size_t wi = lo; wi < hi; wi++) {
        const TbdDocWork *w = &fc->items[wi];
        for (uint32_t si = 0; si < w->count; si++) {
            TbdSymbol sym;
            if (!tbd_symbol_at(w->tbd, (size_t)w->first_sym + si, &sym)) continue;
            if (sym.flags & (TBD_HIDDEN | TBD_UNDEFINED)) continue;
            if (!sym.name || !sym.name[0]) continue;
            size_t slen = 0;
            uint64_t h = hash_str_len(sym.name, &slen);
            uint32_t sh_i = (uint32_t)(h >> LDSYM_SHARD_SHIFT);
            LdsymVec *v = &wo->shards[sh_i];
            if (v->n == v->cap) {
                v->cap = v->cap ? v->cap * 2 : 64;
                v->data = ld_need(realloc(v->data, v->cap * sizeof(*v->data)));
            }
            int didx = w->doc_didx;
            if (w->override_didx < 0 && sym.install_name && sym.install_name[0] &&
                strcmp(sym.install_name, w->doc_iname) != 0) {
                didx = -1;
                if (wo->nov == wo->cap_ov) {
                    wo->cap_ov = wo->cap_ov ? wo->cap_ov * 2 : 16;
                    wo->overrides = ld_need(realloc(wo->overrides, wo->cap_ov * sizeof(*wo->overrides)));
                }
                wo->overrides[wo->nov++] = (LdsymOverride){ sym.install_name, w->use, w->order, sh_i, (uint32_t)v->n };
            }
            v->data[v->n++] = (LocalDylibSym){ sym.name, h, (uint32_t)slen, didx };
        }
    }
}

static LdsymVec *g_al_cap_shards = NULL;

static void ldsym_merge_worker(int tid, int nthreads, void *ctx) {
    (void)tid; (void)nthreads;
    LdsymFlushCtx *fc = (LdsymFlushCtx *)ctx;
    for (;;) {
        int s = __atomic_fetch_add(&fc->next_shard, 1, __ATOMIC_RELAXED);
        if (s >= LDSYM_SHARDS) break;
        size_t total = 0;
        for (int t = 0; t < fc->nworkers; t++) total += fc->workers[t].shards[s].n;
        if (!total) continue;
        LdsymShard *sh = &g_ldsym_shards[s];
        ldsym_shard_reserve(sh, total);
        LdsymVec *cap = g_al_cap_shards ? &g_al_cap_shards[s] : NULL;
        for (int t = 0; t < fc->nworkers; t++) {
            const LdsymVec *v = &fc->workers[t].shards[s];
            for (size_t i = 0; i < v->n; i++) {
                const LocalDylibSym *r = &v->data[i];
                if (r->dylib_table_idx < 0) continue;
                if (ldsym_shard_insert(sh, r->name, r->len, r->hash, r->dylib_table_idx, true) && cap) {
                    if (cap->n == cap->cap) {
                        cap->cap = cap->cap ? cap->cap * 2 : 64;
                        cap->data = ld_need(realloc(cap->data, cap->cap * sizeof(*cap->data)));
                    }
                    cap->data[cap->n++] = *r;
                }
            }
        }
    }
}

static void ldsym_flush(int threads) {
    if (!g_tbd_work_n) return;
    size_t total_syms = 0;
    for (size_t i = 0; i < g_tbd_work_n; i++) total_syms += g_tbd_work[i].count;
    int nt = (total_syms >= 2048 && threads > 1) ? threads : 1;
    if ((size_t)nt > g_tbd_work_n) nt = (int)g_tbd_work_n;
    if (nt < 1) nt = 1;
    LdsymWorkerOut *workers = ld_need(calloc((size_t)nt, sizeof(*workers)));
    LdsymFlushCtx ctx = { g_tbd_work, g_tbd_work_n, workers, nt, 0 };
    pool_run(nt, ldsym_hash_worker, &ctx);
    /* Resolve rare per-symbol install_name overrides serially before parallel merge. */
    int saved_order = g_input_order;
    for (int t = 0; t < nt; t++) {
        for (size_t i = 0; i < workers[t].nov; i++) {
            const LdsymOverride *ov = &workers[t].overrides[i];
            g_input_order = ov->order;
            int sym_didx = get_or_add_dylib(ov->install_name, 0, 0);
            dylib_used_as(sym_didx, (ov->use & LD_USE_WEAK) | LD_USE_REQUESTED);
            workers[t].shards[ov->shard].data[ov->idx].dylib_table_idx = sym_didx;
        }
        free(workers[t].overrides);
    }
    g_input_order = saved_order;
    pool_run(threads > 1 ? (threads < LDSYM_SHARDS ? threads : LDSYM_SHARDS) : 1,
             ldsym_merge_worker, &ctx);
    for (int t = 0; t < nt; t++) {
        for (int s = 0; s < LDSYM_SHARDS; s++) free(workers[t].shards[s].data);
    }
    free(workers);
    g_tbd_work_n = 0;
}

static size_t ldsym_total_count(void) {
    size_t n = 0;
    for (int s = 0; s < LDSYM_SHARDS; s++) n += g_ldsym_shards[s].count;
    return n;
}

static size_t ldsym_total_cap(void) {
    size_t n = 0;
    for (int s = 0; s < LDSYM_SHARDS; s++) n += g_ldsym_shards[s].cap;
    return n;
}

typedef struct {
    const uint8_t *start, *end;
    char *prefix;
    size_t remaining;
    int didx;
} DylibTrie;

static bool walk_export_trie(DylibTrie *trie, const uint8_t *p, size_t plen, unsigned depth) {
    const uint8_t *end = trie->end;
    size_t size = (size_t)(end - trie->start);
    if (depth > 512 || !trie->remaining) return false;
    --trie->remaining; /* Bound revisits, including cycles and shared subtrees. */
    uint64_t term;
    if (!read_uleb128(&p, end, &term) || term >= (uint64_t)(end - p)) return false;
    if (term) {
        const uint8_t *next = p + term;
        uint64_t flags, value;
        if (!plen || !read_uleb128(&p, next, &flags) || !read_uleb128(&p, next, &value))
            return false;
        if (flags & EXPORT_SYMBOL_FLAGS_REEXPORT) {
            if (!memchr(p, 0, (size_t)(next - p))) return false;
        } else if ((flags & EXPORT_SYMBOL_FLAGS_STUB_AND_RESOLVER) &&
                   !read_uleb128(&p, next, &value)) return false;
        ldsym_insert(trie->prefix, plen, fnv1a_bytes(trie->prefix, plen), trie->didx);
        p = next;
    }
    unsigned children = *p++;
    for (unsigned i = 0; i < children; ++i) {
        const uint8_t *zero = memchr(p, 0, (size_t)(end - p));
        if (!zero || zero == p) return false;
        size_t len = (size_t)(zero - p);
        if (len > size - plen) return false;
        memcpy(trie->prefix + plen, p, len);
        p = zero + 1;
        uint64_t off;
        if (!read_uleb128(&p, end, &off) || off >= size ||
            !walk_export_trie(trie, trie->start + off, plen + len, depth + 1)) return false;
    }
    return true;
}

/* ---------- TBD v3/v4/v5 Stub Resolution via tbd_parse.h ---------- */

static bool tbd_try_file(const char *base, char *out, size_t out_cap) {
    struct stat st;
    size_t cl = strlen(base);
    if (cl > 6 && strcmp(base + cl - 6, ".dylib") == 0) {
        if (cl - 6 + 5 <= out_cap) {
            memcpy(out, base, cl - 6);
            memcpy(out + cl - 6, ".tbd", 5);
            if (stat(out, &st) == 0 && S_ISREG(st.st_mode)) return true;
        }
    } else if (cl + 5 <= out_cap) {
        snprintf(out, out_cap, "%s.tbd", base);
        if (stat(out, &st) == 0 && S_ISREG(st.st_mode)) return true;
    }
    if (cl + 1 <= out_cap) {
        memcpy(out, base, cl + 1);
        if (stat(out, &st) == 0 && S_ISREG(st.st_mode)) return true;
    }
    return false;
}

static char *tbd_resolve_path(const char *iname, const char *base_dir) {
    if (!iname || !iname[0]) return NULL;
    char *cand = ld_need(malloc(4096));
    char *out = ld_need(malloc(4096));
    char *result = NULL;

    if (strncmp(iname, "@rpath/", 7) == 0 || strncmp(iname, "@loader_path/", 13) == 0) {
        const char *tail = strchr(iname, '/');
        if (tail) {
            tail++;
            if (base_dir && base_dir[0]) {
                snprintf(cand, 4096, "%s/%s", base_dir, tail);
                if (tbd_try_file(cand, out, 4096)) { result = ld_need(strdup(out)); goto done; }
            }
            for (size_t d = 0; d < options.library_dirs.count; d++) {
                snprintf(cand, 4096, "%s/%s", options.library_dirs.data[d], tail);
                if (tbd_try_file(cand, out, 4096)) { result = ld_need(strdup(out)); goto done; }
            }
            for (size_t d = 0; d < options.framework_dirs.count; d++) {
                snprintf(cand, 4096, "%s/%s", options.framework_dirs.data[d], tail);
                if (tbd_try_file(cand, out, 4096)) { result = ld_need(strdup(out)); goto done; }
            }
        }
        goto done;
    }

    const char *root = options.syslibroot ? options.syslibroot : "";
    if (root[0]) {
        snprintf(cand, 4096, "%s%s", root, iname);
        if (tbd_try_file(cand, out, 4096)) { result = ld_need(strdup(out)); goto done; }
    }
    if (tbd_try_file(iname, out, 4096)) { result = ld_need(strdup(out)); goto done; }

done:
    free(cand);
    free(out);
    return result;
}

static bool is_tbd_mem(const uint8_t *buf, size_t len) {
    if (!buf || len < 12) return false;
    size_t i = 0;
    if (len >= 3 && buf[0] == 0xEF && buf[1] == 0xBB && buf[2] == 0xBF) i = 3;
    while (i < len && (buf[i] == ' ' || buf[i] == '\t' || buf[i] == '\r' || buf[i] == '\n')) i++;
    if (i + 12 <= len && memcmp(buf + i, "--- !tapi-tb", 12) == 0) return true;
    if (i < len && buf[i] == '{') {
        size_t scan = len - i;
        if (scan > 512) scan = 512;
        const char *needle = "\"tapi_tbd_version\"";
        size_t nlen = strlen(needle);
        for (size_t k = 0; k + nlen <= scan; k++) {
            if (memcmp(buf + i + k, needle, nlen) == 0) return true;
        }
    }
    return false;
}

typedef struct {
    char *iname;
    char *path;
} TbdVisited;

typedef struct {
    TbdVisited *items;
    int count;
    int cap;
} TbdVisList;

static bool tbd_vis_has(const TbdVisList *vl, const char *s) {
    if (!s || !s[0]) return false;
    for (int i = 0; i < vl->count; i++) {
        if ((vl->items[i].iname && strcmp(vl->items[i].iname, s) == 0) ||
            (vl->items[i].path && strcmp(vl->items[i].path, s) == 0)) {
            return true;
        }
    }
    return false;
}

static bool tbd_vis_add(TbdVisList *vl, const char *iname, char *owned_path) {
    if (vl->count == vl->cap) {
        if (vl->cap > INT32_MAX / 2) goto fail;
        int cap = vl->cap ? vl->cap * 2 : 64;
        TbdVisited *items = realloc(vl->items, (size_t)cap * sizeof(*items));
        if (!items) goto fail;
        vl->items = items;
        vl->cap = cap;
    }
    char *name = strdup(iname);
    if (!name) goto fail;
    vl->items[vl->count++] = (TbdVisited){name, owned_path};
    return true;
fail:
    free(owned_path);
    return false;
}

static void tbd_vis_free(TbdVisList *vl) {
    for (int i = 0; i < vl->count; i++) {
        free(vl->items[i].iname);
        free(vl->items[i].path);
    }
    free(vl->items);
    vl->items = NULL;
    vl->count = 0;
    vl->cap = 0;
}

static char *dylib_parent(const char *path) {
    const char *slash = strrchr(path, '/');
    return slash ? strndup(path, slash == path ? 1 : (size_t)(slash - path)) : strdup(".");
}

static bool load_reexport(const char *name, const char *base_dir, int didx, unsigned use,
                          TbdVisList *vis, int depth);

static bool load_tbd_exports_into_parsed(TbdIndex *tbd, const char *path,
                                         int override_didx, unsigned use,
                                         TbdVisList *vis, int depth) {
    size_t ndocs = tbd_document_count(tbd);
    if (ndocs == 0) {
        tbd_free(tbd);
        return false;
    }

    char *base_dir = dylib_parent(path);

    /* Map embedded re-exported sub-documents to their root umbrella doc inside this file. */
    TbdDocument *docs = calloc(ndocs, sizeof(TbdDocument));
    int *parent_doc = malloc(ndocs * sizeof(int));
    int *doc_didx = malloc(ndocs * sizeof(int));
    bool ok = false;
    if (!docs || !parent_doc || !doc_didx || !base_dir) goto done;
    for (size_t di = 0; di < ndocs; di++) {
        tbd_document_at(tbd, di, &docs[di]);
        parent_doc[di] = -1;
        doc_didx[di] = -1;
        const char *name = docs[di].install_name;
        if (name && *name && !tbd_vis_has(vis, name) && !tbd_vis_add(vis, name, NULL)) goto done;
    }
    for (size_t di = 0; di < ndocs; di++) {
        for (uint32_t ri = 0; ri < docs[di].reexport_count; ri++) {
            const char *rn = tbd_reexport_at(tbd, di, ri);
            if (!rn || !rn[0]) continue;
            for (size_t dj = 0; dj < ndocs; dj++) {
                if (dj == di || parent_doc[dj] >= 0) continue;
                if (docs[dj].install_name && strcmp(docs[dj].install_name, rn) == 0) {
                    /* A back edge must not split an embedded umbrella into multiple roots. */
                    size_t root = di;
                    while (parent_doc[root] >= 0) root = (size_t)parent_doc[root];
                    if (root != dj) parent_doc[dj] = (int)di;
                }
            }
        }
    }
    for (size_t di = 0; di < ndocs; di++) {
        size_t root = di;
        for (size_t hop = 0; hop < ndocs && parent_doc[root] >= 0; hop++) {
            root = (size_t)parent_doc[root];
        }
        const char *own = docs[di].install_name;
        if (root != di && own && dylib_public(own)) {
            doc_didx[di] = get_or_add_dylib(own, docs[di].current_version, docs[di].compatibility_version);
            dylib_used_as(doc_didx[di], (use & LD_USE_WEAK) | LD_USE_REQUESTED);
        } else if (override_didx >= 0) {
            doc_didx[di] = override_didx;
        } else {
            if (doc_didx[root] < 0) {
                const char *rname = (docs[root].install_name && docs[root].install_name[0])
                                        ? docs[root].install_name : path;
                doc_didx[root] = get_or_add_dylib(rname, docs[root].current_version,
                                                  docs[root].compatibility_version);
                g_dylibs[doc_didx[root]].read = true;
                dylib_used_as(doc_didx[root], use);
            }
            doc_didx[di] = doc_didx[root];
        }
    }

    for (size_t di = 0; di < ndocs; di++) {
        const TbdDocument *doc = &docs[di];
        if (!doc->symbol_count) continue;
        const char *doc_iname = (doc->install_name && doc->install_name[0]) ? doc->install_name : path;
        if (g_tbd_work_n == g_tbd_work_cap) {
            g_tbd_work_cap = g_tbd_work_cap ? g_tbd_work_cap * 2 : 128;
            g_tbd_work = ld_need(realloc(g_tbd_work, g_tbd_work_cap * sizeof(*g_tbd_work)));
        }
        g_tbd_work[g_tbd_work_n++] = (TbdDocWork){
            tbd, doc_iname, doc->first_symbol, doc->symbol_count,
            doc_didx[di], override_didx, g_input_order, use
        };
    }

    for (size_t di = 0; di < ndocs; di++) {
        for (uint32_t ri = 0; ri < docs[di].reexport_count; ri++) {
            const char *name = tbd_reexport_at(tbd, di, ri);
            if (!load_reexport(name, base_dir, doc_didx[di], use, vis, depth)) goto done;
        }
    }
    ok = true;
done:
    free(doc_didx);
    free(parent_doc);
    free(docs);
    free(base_dir);
    /* Keep parsed TBD alive until ld_cleanup so borrowed symbol names stay valid. */
    TbdKeepNode *kn = ld_need(malloc(sizeof(*kn)));
    kn->tbd = tbd;
    kn->next = g_tbd_keep;
    g_tbd_keep = kn;
    return ok;
}

static bool load_tbd_exports_into(const uint8_t *buf, size_t len, const char *path,
                                  int override_didx, unsigned use,
                                  TbdVisList *vis, int depth) {
    if (!is_tbd_mem(buf, len) || depth > 32) return false;
    TbdIndex *tbd = tbd_create(options.platform->tbd, options.minimum_os);
    if (!tbd) return false;
    tbd_set_skip_index(tbd, true);
    size_t err_off = 0;
    TbdStatus st = tbd_parse(tbd, buf, len, &err_off);
    if (st != TBD_OK) {
        tbd_free(tbd);
        return depth > 0 && st == TBD_NO_TARGET;
    }
    return load_tbd_exports_into_parsed(tbd, path, override_didx, use, vis, depth);
}

static bool load_input_tbd_mem(const uint8_t *buf, size_t len, const char *path, unsigned use,
                               TbdIndex *preparsed) {
    TbdVisList vis = {0};
    bool ok = tbd_vis_add(&vis, path, NULL) &&
              (preparsed ? load_tbd_exports_into_parsed(preparsed, path, -1, use, &vis, 0)
                         : load_tbd_exports_into(buf, len, path, -1, use, &vis, 0));
    if (!ok && preparsed && !vis.count) tbd_free(preparsed);
    tbd_vis_free(&vis);
    return ok;
}

static bool dylib_range(size_t first, size_t len, uint32_t off, uint32_t count, size_t stride) {
    return off <= len && (!count || (off >= first && count <= (len - off) / stride));
}

static bool load_dylib_exports_into(const uint8_t *buf, size_t len, const char *path,
                                    int override_didx, unsigned use,
                                    TbdVisList *vis, int depth) {
    if (!buf || ((uintptr_t)buf & 7) || len < sizeof(struct mach_header_64) || depth > 32)
        return false;
    const struct mach_header_64 *mh = (const struct mach_header_64 *)buf;
    if (mh->magic != MH_MAGIC_64 || mh->cputype != CPU_TYPE_ARM64 ||
        (mh->filetype != MH_DYLIB && mh->filetype != MH_DYLIB_STUB) ||
        mh->sizeofcmds > len - sizeof(*mh) || mh->ncmds > mh->sizeofcmds / sizeof(struct load_command))
        return false;

    const struct dylib_command *id = NULL;
    const struct linkedit_data_command *trie = NULL;
    const struct dyld_info_command *info = NULL;
    const struct symtab_command *st = NULL;
    bool reexports = false;
    size_t end = sizeof(*mh) + mh->sizeofcmds, pos = sizeof(*mh);
    for (uint32_t i = 0; i < mh->ncmds; ++i) {
        if (end - pos < sizeof(struct load_command)) return false;
        const struct load_command *lc = (const struct load_command *)(buf + pos);
        uint32_t size = lc->cmdsize;
        if (size < sizeof(*lc) || (size & 7) || size > end - pos) return false;
        switch (lc->cmd) {
        case LC_ID_DYLIB:
        case LC_LOAD_DYLIB:
        case LC_LOAD_WEAK_DYLIB:
        case LC_LOAD_UPWARD_DYLIB:
        case LC_LAZY_LOAD_DYLIB:
        case LC_REEXPORT_DYLIB: {
            const struct dylib_command *dc = (const struct dylib_command *)lc;
            if (size < sizeof(*dc)) return false;
            uint32_t off = dc->dylib.name.offset;
            if (off < sizeof(*dc) || off >= size || !buf[pos + off] ||
                !memchr(buf + pos + off, 0, size - off)) return false;
            if (lc->cmd == LC_ID_DYLIB) {
                if (id) return false;
                id = dc;
            }
            if (lc->cmd == LC_REEXPORT_DYLIB) reexports = true;
            break;
        }
        case LC_DYLD_EXPORTS_TRIE:
            if (trie || size != sizeof(*trie)) return false;
            trie = (const struct linkedit_data_command *)lc;
            if (!dylib_range(end, len, trie->dataoff, trie->datasize, 1)) return false;
            break;
        case LC_DYLD_INFO:
        case LC_DYLD_INFO_ONLY:
            if (info || size != sizeof(*info)) return false;
            info = (const struct dyld_info_command *)lc;
            if (!dylib_range(end, len, info->rebase_off, info->rebase_size, 1) ||
                !dylib_range(end, len, info->bind_off, info->bind_size, 1) ||
                !dylib_range(end, len, info->weak_bind_off, info->weak_bind_size, 1) ||
                !dylib_range(end, len, info->lazy_bind_off, info->lazy_bind_size, 1) ||
                !dylib_range(end, len, info->export_off, info->export_size, 1)) return false;
            break;
        case LC_SYMTAB:
            if (st || size != sizeof(*st)) return false;
            st = (const struct symtab_command *)lc;
            if ((st->nsyms && (st->symoff & 7)) ||
                !dylib_range(end, len, st->symoff, st->nsyms, sizeof(struct nlist_64)) ||
                !dylib_range(end, len, st->stroff, st->strsize, 1)) return false;
            break;
        }
        pos += size;
    }
    if (pos != end || !id) return false;
    const char *iname = (const char *)id + id->dylib.name.offset;
    if (!tbd_vis_has(vis, iname) && !tbd_vis_add(vis, iname, NULL)) return false;
    int didx = override_didx >= 0 ? override_didx :
               get_or_add_dylib(iname, id->dylib.current_version, id->dylib.compatibility_version);
    if (override_didx < 0) {
        dylib_used_as(didx, use);
        g_dylibs[didx].read = true;
    }

    size_t trie_size = trie ? trie->datasize : 0;
    size_t trie_off = trie ? trie->dataoff : 0;
    if (!trie_size && info) {
        trie_size = info->export_size;
        trie_off = info->export_off;
    }
    if (st && st->nsyms) {
        const struct nlist_64 *syms = (const struct nlist_64 *)(buf + st->symoff);
        const char *strtab = (const char *)buf + st->stroff;
        /* Every index preceding the final NUL names a bounded string. */
        size_t names = st->strsize;
        while (names && strtab[names - 1]) --names;
        for (uint32_t i = 0; i < st->nsyms; ++i) {
            const struct nlist_64 *nl = &syms[i];
            if (nl->n_un.n_strx >= names) return false;
            if (nl->n_type & N_STAB) continue;
            unsigned kind = nl->n_type & N_TYPE;
            if (kind == N_INDR && nl->n_value >= names) return false;
            if (trie_size || (nl->n_type & (N_EXT | N_PEXT)) != N_EXT) continue;
            if (kind != N_SECT && kind != N_ABS && kind != N_INDR) continue;
            const char *name = strtab + nl->n_un.n_strx;
            if (!*name) continue;
            size_t slen;
            uint64_t hash = hash_str_len(name, &slen);
            ldsym_insert(name, slen, hash, didx);
        }
    }
    if (trie_size) {
        const uint8_t *start = buf + trie_off;
        DylibTrie tree = {start, start + trie_size, malloc(trie_size), trie_size, didx};
        if (!tree.prefix) return false;
        bool ok = walk_export_trie(&tree, start, 0, 0);
        free(tree.prefix);
        if (!ok) return false;
    }
    if (reexports) {
        char *dir = dylib_parent(path);
        if (!dir) return false;
        bool ok = true;
        for (pos = sizeof(*mh); ok && pos < end;) {
            const struct load_command *lc = (const struct load_command *)(buf + pos);
            if (lc->cmd == LC_REEXPORT_DYLIB) {
                const struct dylib_command *dc = (const struct dylib_command *)lc;
                const char *name = (const char *)dc + dc->dylib.name.offset;
                ok = load_reexport(name, dir, didx, use, vis, depth);
            }
            pos += lc->cmdsize;
        }
        free(dir);
        if (!ok) return false;
    }
    return true;
}

/* Binary and text reexports share one visited set and bind through the root dependency. */
static bool load_reexport(const char *name, const char *base_dir, int didx, unsigned use,
                          TbdVisList *vis, int depth) {
    if (!name || !*name || depth >= 32 || tbd_vis_has(vis, name)) return true;
    if (dylib_public(name)) {
        for (int i = 0; i < g_ndylibs; ++i)
            if (g_dylibs[i].read && !strcmp(g_dylibs[i].install_name, name)) return true;
        didx = -1;
        use = (use & LD_USE_WEAK) | LD_USE_REQUESTED;
    }
    char *path = tbd_resolve_path(name, base_dir);
    if (!path) return true;
    if (tbd_vis_has(vis, path)) {
        free(path);
        return true;
    }
    if (!tbd_vis_add(vis, name, path)) return false;
    size_t len = 0;
    const uint8_t *buf = NULL;
    uint64_t ph = fnv1a_bytes(path, strlen(path));
    ReexpEntry *ce = reexp_cache_find(path, ph);
    if (ce && ce->tried) {
        if (ce->is_tbd) {
            if (ce->status == TBD_OK && ce->tbd && !ce->taken) {
                ce->taken = true;
                return load_tbd_exports_into_parsed(ce->tbd, path, didx, use, vis, depth + 1);
            }
            if (ce->status != TBD_OK) {
                return depth + 1 > 0 && ce->status == TBD_NO_TARGET;
            }
        }
        buf = ce->buf;
        len = ce->len;
    }
    if (!buf) buf = mmap_file_ro(path, &len);
    if (!buf) return false;
    if (is_tbd_mem(buf, len))
        return load_tbd_exports_into(buf, len, path, didx, use, vis, depth + 1);
    size_t slen = 0;
    const uint8_t *slice = select_arm64_slice(buf, len, &slen);
    return load_dylib_exports_into(slice, slen, path, didx, use, vis, depth + 1);
}

static bool load_input_dylib_mem(const uint8_t *buf, size_t len, const char *path, unsigned use) {
    TbdVisList vis = {0};
    bool ok = tbd_vis_add(&vis, path, NULL) &&
              load_dylib_exports_into(buf, len, path, -1, use, &vis, 0);
    tbd_vis_free(&vis);
    return ok;
}

/* ---------- SDK Symbol Map (RSM2 mmap + legacy fallback) ---------- */
typedef struct {
    bool loaded;
    bool is_rsm2;
    const uint8_t *raw;
    size_t raw_len;
    uint32_t ndylibs;
    uint32_t nsyms;
    uint32_t ht_cap;
    const uint8_t *dylibs_ptr;
    const uint8_t *ht_ptr;
    const char *strtab;
    size_t strtab_len; /* up to and including the final NUL */
    int *dylib_remap;
    char **leg_dylibs;
    char *leg_arena;
    struct { const char *name; uint64_t hash; uint32_t len; uint8_t dylib_idx; } *leg_ht;
    size_t leg_ht_cap;
} SdkSymMap;

static bool load_symmap(const char *path, SdkSymMap *m) {
    memset(m, 0, sizeof(*m));
    size_t len = 0;
    const uint8_t *buf = mmap_file_ro(path, &len);
    if (!buf || len < 8) return false;
    m->raw = buf;
    m->raw_len = len;
    if (len >= 32 && memcmp(buf, "RSM2", 4) == 0) {
        m->is_rsm2 = true;
        uint32_t ver, dylibs_off, ht_off, strtab_off;
        memcpy(&ver, buf + 4, 4);
        memcpy(&m->ndylibs, buf + 8, 4);
        memcpy(&m->nsyms, buf + 12, 4);
        memcpy(&m->ht_cap, buf + 16, 4);
        memcpy(&dylibs_off, buf + 20, 4);
        memcpy(&ht_off, buf + 24, 4);
        memcpy(&strtab_off, buf + 28, 4);
        if (ver != 2 || m->ht_cap == 0 || (m->ht_cap & (m->ht_cap - 1)) != 0) return false;
        if ((uint64_t)strtab_off >= len || (uint64_t)ht_off + (uint64_t)m->ht_cap * 8 > len ||
            (uint64_t)dylibs_off + (uint64_t)m->ndylibs * 12 > len) return false;
        m->dylibs_ptr = buf + dylibs_off;
        m->ht_ptr = buf + ht_off;
        m->strtab = (const char *)(buf + strtab_off);
        m->strtab_len = len - strtab_off;
        while (m->strtab_len && m->strtab[m->strtab_len - 1]) --m->strtab_len;
        m->dylib_remap = ld_need(malloc((size_t)m->ndylibs * sizeof(int)));
        for (uint32_t i = 0; i < m->ndylibs; i++) {
            uint32_t name;
            memcpy(&name, m->dylibs_ptr + (size_t)i * 12, 4);
            if (name >= m->strtab_len || !m->strtab[name]) return false;
            m->dylib_remap[i] = -1;
        }
        m->loaded = true;
        return true;
    }
    const uint8_t *p = buf, *end = buf + len;
    uint32_t ndylibs;
    memcpy(&ndylibs, p, 4); p += 4;
    if (ndylibs > (size_t)(end - p) / 2) return false;
    m->leg_dylibs = ld_need(calloc(ndylibs, sizeof(char *)));
    m->dylib_remap = ld_need(malloc((size_t)ndylibs * sizeof(int)));
    m->ndylibs = ndylibs;
    for (uint32_t i = 0; i < ndylibs; i++) {
        uint16_t sl;
        if (end - p < 2) return false;
        memcpy(&sl, p, 2); p += 2;
        if (!sl || end - p < sl || memchr(p, 0, sl)) return false;
        m->leg_dylibs[i] = ld_need(strndup((const char *)p, sl));
        p += sl;
        m->dylib_remap[i] = -1;
    }
    uint32_t nsyms;
    if (end - p < 4) return false;
    memcpy(&nsyms, p, 4); p += 4;
    if (nsyms > (size_t)(end - p) / 3) return false;
    m->nsyms = nsyms;
    m->leg_ht_cap = 1;
    while (m->leg_ht_cap < (size_t)nsyms * 2) m->leg_ht_cap <<= 1;
    m->leg_ht = ld_need(calloc(m->leg_ht_cap, sizeof(*m->leg_ht)));
    char *arena = m->leg_arena = ld_need(malloc(len + nsyms + 16));
    size_t apos = 0;
    size_t mask = m->leg_ht_cap - 1;
    for (uint32_t i = 0; i < nsyms; i++) {
        uint16_t sl;
        if (end - p < 2) return false;
        memcpy(&sl, p, 2); p += 2;
        if (end - p < (ptrdiff_t)sl + 1) return false;
        char *ns = arena + apos;
        memcpy(ns, p, sl);
        ns[sl] = 0;
        p += sl;
        apos += sl + 1;
        uint8_t didx = *p++;
        if (didx >= ndylibs) return false;
        uint64_t h = fnv1a_bytes(ns, sl);
        size_t slot = (size_t)h & mask;
        while (m->leg_ht[slot].name) slot = (slot + 1) & mask;
        m->leg_ht[slot].name = ns;
        m->leg_ht[slot].hash = h;
        m->leg_ht[slot].len = sl;
        m->leg_ht[slot].dylib_idx = didx;
    }
    m->loaded = true;
    return true;
}

static int resolve_ext_dylib_raw(const SdkSymMap *m, const char *name, size_t slen, uint64_t h) {
    int ldi = ldsym_lookup_hl(name, slen, h);
    if (ldi >= 0) return ldi;
    if (!m->loaded) return -1;

    if (m->is_rsm2) {
        uint32_t mask = m->ht_cap - 1;
        uint32_t slot = (uint32_t)h & mask;
        uint16_t h16 = (uint16_t)((h >> 48) & 0xFFFF);
        /* Checking every entry up front would fault in the whole table. */
        for (uint32_t probe = 0; probe < m->ht_cap; ++probe) {
            uint32_t soff;
            uint16_t didx, sh16;
            const uint8_t *ep = m->ht_ptr + (size_t)slot * 8;
            memcpy(&soff, ep, 4);
            if (soff == 0xFFFFFFFFu) return -1;
            memcpy(&sh16, ep + 6, 2);
            if (sh16 == h16) {
                memcpy(&didx, ep + 4, 2);
                if (soff >= m->strtab_len || didx >= m->ndylibs) break;
                if (slen < m->strtab_len - soff && !memcmp(m->strtab + soff, name, slen + 1))
                    return -((int)didx + 2);
            }
            slot = (slot + 1) & mask;
        }
        ld_fatal(2, "rapid-ld: invalid symbol map");
    } else {
        size_t mask = m->leg_ht_cap - 1;
        size_t slot = (size_t)h & mask;
        while (m->leg_ht[slot].name) {
            if (m->leg_ht[slot].hash == h && m->leg_ht[slot].len == slen &&
                memcmp(m->leg_ht[slot].name, name, slen) == 0) {
                return -((int)m->leg_ht[slot].dylib_idx + 2);
            }
            slot = (slot + 1) & mask;
        }
        return -1;
    }
}

static int materialize_dylib_raw(SdkSymMap *m, int raw) {
    if (raw == -1) return -1;
    if (raw >= 0) return raw;
    uint32_t didx = (uint32_t)(-(raw + 2));
    if (m->dylib_remap[didx] < 0) {
        if (m->is_rsm2) {
            uint32_t noff, cv, cpv;
            const uint8_t *dp = m->dylibs_ptr + (size_t)didx * 12;
            memcpy(&noff, dp, 4);
            memcpy(&cv, dp + 4, 4);
            memcpy(&cpv, dp + 8, 4);
            m->dylib_remap[didx] = get_or_add_dylib(m->strtab + noff, cv, cpv);
        } else {
            m->dylib_remap[didx] = get_or_add_dylib(m->leg_dylibs[didx], 0, 0);
        }
    }
    return m->dylib_remap[didx];
}

static int resolve_ext_dylib(SdkSymMap *m, const char *name) {
    size_t slen = 0;
    uint64_t h = hash_str_len(name, &slen);
    return materialize_dylib_raw(m, resolve_ext_dylib_raw(m, name, slen, h));
}

/* ---------- Output Sections ---------- */
typedef enum {
    OSEG_TEXT = 0,
    OSEG_DATA_CONST = 1,
    OSEG_DATA = 2,
    OSEG_DATA_DIRTY = 3,
    OSEG_COUNT
} OutSegId;

static const char *const g_segnames[OSEG_COUNT] = {"__TEXT", "__DATA_CONST", "__DATA", "__DATA_DIRTY"};

typedef struct {
    char segname[17];
    char sectname[17];
    OutSegId seg;
    uint32_t flags;
    uint32_t align_p2;
    uint8_t *data;
    size_t size;
    uint64_t vmaddr;
    uint64_t fileoff;
    uint32_t reserved1, reserved2;
    uint8_t out_sect_1based;
    bool is_zerofill;
    bool is_imageinfo;
    bool is_bounded; /* a section$end symbol fixes the size before the copy */
} OutSec;

#define MAX_OSECS 255 /* n_sect is one byte and zero means no section */
static OutSec g_osecs[MAX_OSECS];
static int g_nosecs = 0;

/* -1 means ignored input. A limit error must unwind archive extraction. */
enum { OSEC_LIMIT = -2 };

static bool zerofill_type(uint32_t flags) {
    uint32_t type = flags & SECTION_TYPE;
    return type == S_ZEROFILL || type == S_GB_ZEROFILL || type == S_THREAD_LOCAL_ZEROFILL;
}

/* In __DATA_DIRTY only literals, initializers and terminators keep their type.
 * Everything else is plain data there, whatever its name and attributes. */
static uint32_t dirty_flags(uint32_t flags) {
    uint32_t type = flags & SECTION_TYPE;
    if (zerofill_type(flags)) return S_ZEROFILL;
    if (type == S_LITERAL_POINTERS || type == S_COALESCED) type = S_REGULAR;
    return type | (flags & (S_ATTR_PURE_INSTRUCTIONS | S_ATTR_SOME_INSTRUCTIONS));
}

/* Types that lose their meaning in __DATA_DIRTY are refused: symbol pointers,
 * stubs, interposing tuples and thread-local pointers or initializers. */
static bool dirty_type(uint32_t flags) {
    uint32_t type = flags & SECTION_TYPE;
    return type <= S_LITERAL_POINTERS || type == S_16BYTE_LITERALS || type == S_COALESCED ||
           type == S_GB_ZEROFILL || type == S_MOD_INIT_FUNC_POINTERS || type == S_MOD_TERM_FUNC_POINTERS ||
           type == S_THREAD_LOCAL_REGULAR || type == S_THREAD_LOCAL_ZEROFILL ||
           type == S_THREAD_LOCAL_VARIABLES;
}

/* The loader finds one template per image, so thread-local input for
 * __DATA_DIRTY joins the sections in __DATA. */
static const char *dirty_thread_section(uint32_t flags) {
    uint32_t type = flags & SECTION_TYPE;
    return type == S_THREAD_LOCAL_REGULAR ? "__thread_data" :
           type == S_THREAD_LOCAL_ZEROFILL ? "__thread_bss" :
           type == S_THREAD_LOCAL_VARIABLES ? "__thread_vars" : NULL;
}

static uint32_t init_type(uint32_t flags) {
    uint32_t type = flags & SECTION_TYPE;
    return type == S_MOD_INIT_FUNC_POINTERS || type == S_MOD_TERM_FUNC_POINTERS ? type : 0;
}

static bool is_imageinfo(const OutSec *o) {
    return o->seg != OSEG_DATA_DIRTY && !strcmp(o->sectname, "__objc_imageinfo");
}

/* Zero-fill input becomes real zeros in a section that also has content. The
 * parts of a thread-local template must keep their own order instead. */
static bool osec_accepts(OutSec *o, uint32_t flags) {
    bool zero = zerofill_type(flags);
    if (o->seg == OSEG_DATA_DIRTY) {
        if (init_type(o->flags) != init_type(flags)) return false;
        flags = dirty_flags(flags);
    }
    if (o->is_zerofill == zero) return true;
    if ((o->flags & SECTION_TYPE) == S_THREAD_LOCAL_ZEROFILL ||
        (flags & SECTION_TYPE) == S_THREAD_LOCAL_ZEROFILL) return false;
    if (!zero) {
        o->is_zerofill = false;
        o->flags = flags;
    }
    return true;
}

static int try_out_sec(const char *seg, const char *sect, uint32_t flags, uint32_t align_p2) {
    const char *mseg = seg;
    OutSegId sid = OSEG_TEXT;
    if (strcmp(seg, "__TEXT") == 0) {
        sid = OSEG_TEXT;
    } else if (strcmp(seg, "__DATA_CONST") == 0) {
        sid = OSEG_DATA_CONST;
    } else if (strcmp(seg, "__DATA") == 0) {
        if (strcmp(sect, "__const") == 0 ||
            strcmp(sect, "__objc_imageinfo") == 0 ||
            strcmp(sect, "__got") == 0 ||
            strcmp(sect, "__cfstring") == 0 ||
            strcmp(sect, "__objc_classlist") == 0 ||
            strcmp(sect, "__objc_nlclslist") == 0 ||
            strcmp(sect, "__objc_catlist") == 0 ||
            strcmp(sect, "__objc_nlcatlist") == 0 ||
            strcmp(sect, "__objc_protolist") == 0) {
            mseg = "__DATA_CONST";
            sid = OSEG_DATA_CONST;
        } else {
            sid = OSEG_DATA;
        }
    } else if (strcmp(seg, "__DATA_DIRTY") == 0) {
        const char *thread = dirty_thread_section(flags);
        if (thread) {
            mseg = "__DATA";
            sect = thread;
            sid = OSEG_DATA;
        } else {
            flags = dirty_flags(flags);
            sid = OSEG_DATA_DIRTY;
        }
    } else {
        return -1;
    }
    if (sid != OSEG_DATA_DIRTY && strcmp(sect, "__eh_frame") == 0) return -1;

    uint32_t stype = flags & SECTION_TYPE;
    if (stype == S_THREAD_LOCAL_VARIABLES || stype == S_THREAD_LOCAL_VARIABLE_POINTERS) {
        /* Ensure 8-byte alignment so chained fixups in __thread_vars are always 4/8-byte aligned. */
        if (align_p2 < 3) align_p2 = 3;
    }

    for (int i = 0; i < g_nosecs; i++) {
        if (strcmp(g_osecs[i].segname, mseg) == 0 && strcmp(g_osecs[i].sectname, sect) == 0) {
            if (align_p2 > g_osecs[i].align_p2) g_osecs[i].align_p2 = align_p2;
            return i;
        }
    }
    if (g_nosecs >= MAX_OSECS) {
        fprintf(stderr, "UNSUPPORTED: exceeded max output sections (%d)\n", MAX_OSECS);
        return OSEC_LIMIT;
    }
    int idx = g_nosecs++;
    OutSec *o = &g_osecs[idx];
    memset(o, 0, sizeof(*o));
    strncpy(o->segname, mseg, 16);
    strncpy(o->sectname, sect, 16);
    o->seg = sid;
    o->flags = flags;
    o->align_p2 = align_p2;
    o->is_zerofill = zerofill_type(flags);
    o->is_imageinfo = is_imageinfo(o);
    return idx;
}

static int get_out_sec(const char *seg, const char *sect, uint32_t flags, uint32_t align_p2) {
    int idx = try_out_sec(seg, sect, flags, align_p2);
    if (idx == OSEC_LIMIT) exit(EXIT_UNSUPPORTED);
    if (idx >= 0 && !osec_accepts(&g_osecs[idx], flags))
        ld_fatal(EXIT_UNSUPPORTED, "UNSUPPORTED: input conflicts with a linker-made section");
    return idx;
}

/* Slot indices start at zero in a synthesized section, and its type describes
 * them to the loader. Input content can use the name only when neither the
 * type nor a slot claims it. */
static bool reserve_slots(int section, uint32_t type, int count, uint32_t bytes) {
    OutSec *o = &g_osecs[section];
    bool ours = (o->flags & SECTION_TYPE) == type;
    if (ours ? o->size != 0 : count != 0) return false;
    if (!ours) return true;
    o->size = (size_t)count * bytes;
    if (type == S_SYMBOL_STUBS) o->reserved2 = bytes;
    return true;
}

static bool g_has_objc_imageinfo = false;
static uint32_t g_objc_imageinfo_ver = 0;
static uint32_t g_objc_imageinfo_flags = 0;

static void merge_objc_imageinfo(const uint8_t *data, size_t sz) {
    if (!data || sz < 8) return;
    uint32_t ver = 0, fl = 0;
    memcpy(&ver, data, 4);
    memcpy(&fl, data + 4, 4);
    if (!g_has_objc_imageinfo) {
        g_has_objc_imageinfo = true;
        g_objc_imageinfo_ver = ver;
        g_objc_imageinfo_flags = fl;
    } else {
        if (ver > g_objc_imageinfo_ver) g_objc_imageinfo_ver = ver;
        uint32_t swift_cur = (g_objc_imageinfo_flags >> 8) & 0xFFu;
        uint32_t swift_new = (fl >> 8) & 0xFFu;
        uint32_t swift_max = swift_new > swift_cur ? swift_new : swift_cur;
        g_objc_imageinfo_flags = ((g_objc_imageinfo_flags | fl) & ~0xFF00u) | (swift_max << 8);
    }
}

#define OSEC_SIZE_LIMIT ((size_t)1 << 40)
static inline size_t osec_reserve(OutSec *o, size_t len, uint32_t align_p2) {
    if (is_imageinfo(o)) {
        if (o->size < 8) o->size = 8;
        return 0;
    }
    size_t a = 1ULL << align_p2;
    size_t off = align_up(o->size, a);
    /* With this limit no sum over all sections can wrap. */
    if (off > OSEC_SIZE_LIMIT || len > OSEC_SIZE_LIMIT - off)
        ld_fatal(EXIT_UNSUPPORTED, "UNSUPPORTED: output section exceeds 1 TiB");
    o->size = off + len;
    return off;
}

/* ---------- Input Objects & Symbols ---------- */
typedef struct {
    int out_sec_idx;
    size_t out_off;
    const uint8_t *base;  /* borrowed input, or owned compacted payload and relocations */
    uint64_t orig_addr;
    uint64_t size;
    uint32_t fileoff;
    uint32_t reloff, nreloc;
    const struct relocation_info *rels;
    uint32_t align_p2;
    uint32_t flags;
    bool is_zerofill;
} InSec;

typedef struct {
    uint32_t symnum;
    int got_slot;
} ObjLocalGot;

typedef struct {
    const uint8_t *buf;
    size_t len;
    const char *name;
    InSec *secs;
    struct nlist_64 *live_syms;
    int nsecs;
    const struct nlist_64 *syms;
    uint32_t nsyms;
    const char *strtab;
    int *sym_to_gsym;
    int *sym_to_lgot;
    ObjLocalGot *lgots;
    int nlgots, cap_lgots;
    int cu_sec_idx;
    int eh_sec_idx;
    int cu_first, cu_count;
    int eh_first, eh_count;
    bool has_dwarf;
    uint64_t mtime;
    const char *ar_path;
    const char *ar_member;
} InObj;

typedef struct {
    const char *name;
    uint64_t hash;
    uint32_t len;
    bool defined;
    bool is_weak_def;
    bool is_ext;
    bool is_pext;
    bool is_weak_ref;
    bool is_strong_ref;
    bool is_common;
    bool is_abs;
    bool is_linker_hdr;
    bool is_objc_stub;
    bool is_got_local;
    bool referenced;
    uint8_t boundary; /* BOUND_ value of a linker-made section or segment label */
    int objc_stub_idx;
    int obj_idx;
    int in_sec_idx;
    int def_sym_idx;
    int dup_obj; /* first other object with a strong definition, or -1 */
    uint64_t in_sec_off;
    uint64_t common_size;
    uint32_t common_align;
    int common_out_sec;
    uint64_t common_out_off;
    uint64_t vmaddr;
    int dylib_table_idx;
    int import_idx;
    int got_slot;
    int stub_slot;
} GSym;

static InObj *g_objs = NULL;
static int g_nobjs = 0, g_cap_objs = 0;

static GSym *g_gsyms = NULL;
static int g_ngsyms = 0, g_cap_gsyms = 0;

typedef struct {
    uint64_t hash;
    uint32_t len;
    int gsym_idx;
} GSymSlot;

typedef struct {
    GSymSlot *slots;
    size_t cap;
    size_t count;
} GSymShard;

static GSymShard g_gsym_shards[GSYM_SHARDS];

static inline int gsym_shard_of(uint64_t h) {
    /* Spread names differing only in a short suffix across workers.
     * Keep the original hash for all table lookups. */
    h = (h ^ (h >> 32)) * UINT64_C(0x9e3779b97f4a7c15);
    return (int)(h >> GSYM_SHARD_SHIFT);
}

static void gsym_shard_rehash(GSymShard *sh, size_t new_cap) {
    GSymSlot *ns = ld_need(malloc(new_cap * sizeof(GSymSlot)));
    memset(ns, 0xff, new_cap * sizeof(*ns));
    size_t mask = new_cap - 1;
    for (size_t i = 0; i < sh->cap; i++) {
        if (sh->slots[i].gsym_idx < 0) continue;
        size_t p = (size_t)sh->slots[i].hash & mask;
        while (ns[p].gsym_idx >= 0) p = (p + 1) & mask;
        ns[p] = sh->slots[i];
    }
    free(sh->slots);
    sh->slots = ns;
    sh->cap = new_cap;
}

static int find_gsym_hl(const char *name, size_t len, uint64_t h) {
    GSymShard *sh = &g_gsym_shards[gsym_shard_of(h)];
    if (!sh->cap) return -1;
    size_t mask = sh->cap - 1;
    size_t p = (size_t)h & mask;
    while (sh->slots[p].gsym_idx >= 0) {
        if (sh->slots[p].hash == h && sh->slots[p].len == len) {
            int gi = sh->slots[p].gsym_idx;
            if (memcmp(g_gsyms[gi].name, name, len) == 0) return gi;
        }
        p = (p + 1) & mask;
    }
    return -1;
}

static int find_gsym(const char *name) {
    size_t len = 0;
    uint64_t h = hash_str_len(name, &len);
    return find_gsym_hl(name, len, h);
}

static void init_gsym_common(GSym *g, const char *name, uint64_t h, uint32_t len) {
    memset(g, 0, sizeof(*g));
    g->name = name;
    g->hash = h;
    g->len = len;
    g->obj_idx = -1;
    g->in_sec_idx = -1;
    g->def_sym_idx = -1;
    g->dup_obj = -1;
    g->common_out_sec = -1;
    g->dylib_table_idx = -1;
    g->import_idx = -1;
    g->got_slot = -1;
    g->stub_slot = -1;
    g->objc_stub_idx = -1;
}

static int get_or_add_gsym_hl(const char *name, size_t len, uint64_t h, bool owns_str) {
    GSymShard *sh = &g_gsym_shards[gsym_shard_of(h)];
    if (!sh->cap) gsym_shard_rehash(sh, 16);
    size_t mask = sh->cap - 1;
    size_t p = (size_t)h & mask;
    while (sh->slots[p].gsym_idx >= 0) {
        if (sh->slots[p].hash == h && sh->slots[p].len == len) {
            int gi = sh->slots[p].gsym_idx;
            if (memcmp(g_gsyms[gi].name, name, len) == 0) return gi;
        }
        p = (p + 1) & mask;
    }
    if ((sh->count + 1) * 2 > sh->cap) {
        gsym_shard_rehash(sh, sh->cap * 2);
        mask = sh->cap - 1;
        p = (size_t)h & mask;
        while (sh->slots[p].gsym_idx >= 0) p = (p + 1) & mask;
    }
    if (g_ngsyms == g_cap_gsyms) {
        if (g_cap_gsyms > INT32_MAX / 2) ld_fatal(2, "rapid-ld: too many symbols");
        int capacity = g_cap_gsyms ? g_cap_gsyms * 2 : 128;
        GSym *symbols = ld_need(realloc(g_gsyms, (size_t)capacity * sizeof(*symbols)));
        g_gsyms = symbols;
        g_cap_gsyms = capacity;
    }
    int idx = g_ngsyms++;
    init_gsym_common(&g_gsyms[idx], owns_str ? arena_strdup_len(name, len) : name, h, (uint32_t)len);
    sh->slots[p].hash = h;
    sh->slots[p].len = (uint32_t)len;
    sh->slots[p].gsym_idx = idx;
    sh->count++;
    return idx;
}

static int get_or_add_gsym(const char *name) {
    size_t len = 0;
    uint64_t h = hash_str_len(name, &len);
    return get_or_add_gsym_hl(name, len, h, true);
}

/* ---------- Parallel Input Parsing Structures ---------- */
typedef enum {
    IN_KIND_INVALID = 0,
    IN_KIND_OBJECT = 1,
    IN_KIND_ARCHIVE = 2,
    IN_KIND_DYLIB = 3,
    IN_KIND_TBD = 4,
} InputKind;

typedef struct {
    const char *name;
    uint64_t hash;
    uint32_t len;
    uint32_t obj_idx;
    uint32_t sym_idx;
    uint32_t flags;
    uint16_t n_sect;
    uint16_t common_align;
    uint64_t n_value;
} ExtSymRec;

#define ESF_DEF      (1u << 0)
#define ESF_COMMON   (1u << 1)
#define ESF_UNDEF    (1u << 2)
#define ESF_PEXT     (1u << 3)
#define ESF_WEAK_DEF (1u << 4)
#define ESF_WEAK_REF (1u << 5)
#define ESF_ABS      (1u << 6)

typedef struct {
    ExtSymRec *data;
    size_t n, cap;
} ExtSymVec;

typedef struct {
    char segname[17];
    char sectname[17];
    uint64_t orig_addr;
    uint64_t size;
    uint32_t fileoff;
    uint32_t reloff, nreloc;
    const struct relocation_info *rels;
    uint32_t align_p2;
    uint32_t flags;
    bool is_zerofill;
} ParsedSec;

typedef struct {
    InputKind kind;
    const char *path;
    char *selected;
    const uint8_t *buf;
    size_t len;
    int err_code;
    /* A successful tiny object can use the space reserved for its diagnostic.
     * Parsed inputs never move between parsing and the ordered merge. */
    union {
        char err_msg[256];
        struct { ParsedSec section; ExtSymRec symbols[3]; } small;
    };
    ParsedSec *secs;
    int nsecs;
    const struct nlist_64 *syms;
    uint32_t nsyms;
    const char *strtab;
    bool asks_libraries; /* LC_LINKER_OPTION */
    bool has_dwarf;
    uint64_t mtime;
    const char *ar_path;
    const char *ar_member;
    uint64_t total_sec_bytes;
    InputIdentity identity;
    int obj_idx;
    ExtSymRec *esyms;
    uint32_t nesyms;
    TbdIndex *tbd;
} ParsedInput;

typedef struct {
    const LdFile *inputs;
    int ninputs;
    ParsedInput *parsed;
    int next_idx;
    const ObjectCache *cache;
} ParseCtx;

static void release_parsed_symbols(ParsedInput *pi) {
    if (pi->esyms != pi->small.symbols) free(pi->esyms);
    pi->esyms = NULL;
    pi->nesyms = 0;
}

static void release_parsed_object(ParsedInput *pi) {
    release_parsed_symbols(pi);
    if (pi->secs != &pi->small.section) free(pi->secs);
    pi->secs = NULL;
    if (pi->tbd) {
        tbd_free(pi->tbd);
        pi->tbd = NULL;
    }
}

static bool object_span(size_t floor, size_t length, uint64_t off, uint64_t n, size_t width) {
    return off <= length && (!n || (off >= floor && n <= (length - off) / width));
}

static bool object_kept_section(const ParsedSec *sec) {
    if (!strcmp(sec->segname, "__TEXT") || !strcmp(sec->segname, "__DATA") ||
        !strcmp(sec->segname, "__DATA_CONST")) return strcmp(sec->sectname, "__eh_frame") != 0;
    return !strcmp(sec->segname, "__DATA_DIRTY") && dirty_type(sec->flags);
}

/* Unwind, debug and compiler data can go without changing what the program
 * does. Dropping any other section would lose code or data. */
static bool object_ignored_section(const ParsedSec *sec) {
    if (!strcmp(sec->segname, "__DATA_DIRTY")) return false;
    return (sec->flags & S_ATTR_DEBUG) || !strcmp(sec->sectname, "__eh_frame") ||
           !strcmp(sec->segname, "__LD") || !strcmp(sec->segname, "__DWARF") ||
           !strcmp(sec->segname, "__SWIFT") || !strncmp(sec->segname, "__LLVM", 6);
}

static bool object_relocations(const ParsedInput *pi, const ParsedSec *sec) {
    const struct relocation_info *rels = sec->rels;
    for (uint32_t i = 0; i < sec->nreloc; ++i) {
        const struct relocation_info *r = rels + i;
        unsigned type = r->r_type;
        if (r->r_address < 0) return false;
        if (type == ARM64_RELOC_ADDEND) {
            /* The 24-bit field is a signed addend, not a symbol index. */
            if (i + 1 == sec->nreloc || r[1].r_type == ARM64_RELOC_ADDEND ||
                r[1].r_address != r->r_address) return false;
            continue;
        }
        uint64_t width = 1u << r->r_length;
        if (width > sec->size || (uint32_t)r->r_address > sec->size - width) return false;
        if ((type == ARM64_RELOC_UNSIGNED || type == ARM64_RELOC_SUBTRACTOR) && width < 4)
            return false;
        if (type == ARM64_RELOC_POINTER_TO_GOT && width != (r->r_pcrel ? 4u : 8u)) return false;
        if (type == ARM64_RELOC_SUBTRACTOR &&
            (i + 1 == sec->nreloc || r[1].r_type != ARM64_RELOC_UNSIGNED ||
             r[1].r_address != r->r_address || r[1].r_length != r->r_length)) return false;
        if (type >= ARM64_RELOC_BRANCH26 && type <= ARM64_RELOC_TLVP_LOAD_PAGEOFF12 &&
            type != ARM64_RELOC_POINTER_TO_GOT && width != 4) return false;
        if (!r->r_extern) {
            /* Zero is the absolute section ordinal. */
            if (r->r_symbolnum > (uint32_t)pi->nsecs) return false;
            continue;
        }
        if (r->r_symbolnum >= pi->nsyms) return false;
        const struct nlist_64 *nl = pi->syms + r->r_symbolnum;
        if (nl->n_type & N_STAB) return false;
        if (type == ARM64_RELOC_GOT_LOAD_PAGE21 || type == ARM64_RELOC_GOT_LOAD_PAGEOFF12 ||
            type == ARM64_RELOC_POINTER_TO_GOT) {
            unsigned kind = nl->n_type & N_TYPE;
            if (kind == N_ABS || (kind == N_UNDF && (nl->n_type & N_EXT))) continue;
            if (object_kept_section(sec) &&
                (kind != N_SECT || !object_kept_section(&pi->secs[nl->n_sect - 1]))) return false;
        }
    }
    return true;
}

/* Both standalone objects and extracted members borrow their aligned input.
 * Bound the table views once before passing them to the merge workers. */
static bool parse_object(ParsedInput *pi) {
    const uint8_t *buf = pi->buf;
    size_t len = pi->len;
    const char *problem = "invalid object header";
    if (!buf || ((uintptr_t)buf & 7) || len < sizeof(struct mach_header_64)) goto fail;
    const struct mach_header_64 *mh = (const struct mach_header_64 *)buf;
    if (mh->magic != MH_MAGIC_64 || mh->cputype != CPU_TYPE_ARM64 || mh->filetype != MH_OBJECT)
        goto fail;
    problem = "invalid object load commands";
    if (mh->sizeofcmds > len - sizeof(*mh) ||
        mh->ncmds > mh->sizeofcmds / sizeof(struct load_command)) goto fail;
    size_t end = sizeof(*mh) + mh->sizeofcmds, pos = sizeof(*mh);
    const struct symtab_command *st = NULL;
    const struct dysymtab_command *dy = NULL;
    size_t nsecs = 0;
    for (uint32_t i = 0; i < mh->ncmds; ++i) {
        if (end - pos < sizeof(struct load_command)) goto fail;
        const struct load_command *lc = (const struct load_command *)(buf + pos);
        size_t size = lc->cmdsize;
        if (size < sizeof(*lc) || (size & 7) || size > end - pos) goto fail;
        if (lc->cmd == LC_SEGMENT_64) {
            const struct segment_command_64 *seg = (const struct segment_command_64 *)lc;
            if (size < sizeof(*seg) || (size - sizeof(*seg)) % sizeof(struct section_64) ||
                seg->nsects != (size - sizeof(*seg)) / sizeof(struct section_64) ||
                seg->fileoff > len || seg->filesize > len - seg->fileoff ||
                seg->vmsize > UINT64_MAX - seg->vmaddr) goto fail;
            nsecs += seg->nsects;
        } else if (lc->cmd == LC_SYMTAB) {
            if (st || size != sizeof(*st)) goto fail;
            st = (const struct symtab_command *)lc;
        } else if (lc->cmd == LC_DYSYMTAB) {
            if (dy || size != sizeof(*dy)) goto fail;
            dy = (const struct dysymtab_command *)lc;
        } else if (lc->cmd == LC_LINKER_OPTION) {
            pi->asks_libraries = true;
        } else if (lc->cmd == LC_BUILD_VERSION) {
            const struct build_version_command *v = (const struct build_version_command *)lc;
            if (size < sizeof(*v) || v->ntools != (size - sizeof(*v)) / 8) goto fail;
        }
        pos += size;
    }
    if (pos != end || nsecs > INT32_MAX || nsecs > PTRDIFF_MAX / sizeof(ParsedSec)) goto fail;
    if (dy) {
        if (!st || !object_span(0, st->nsyms, dy->ilocalsym, dy->nlocalsym, 1) ||
            !object_span(0, st->nsyms, dy->iextdefsym, dy->nextdefsym, 1) ||
            !object_span(0, st->nsyms, dy->iundefsym, dy->nundefsym, 1) ||
            !object_span(end, len, dy->tocoff, dy->ntoc, 8) ||
            !object_span(end, len, dy->modtaboff, dy->nmodtab, 56) ||
            !object_span(end, len, dy->extrefsymoff, dy->nextrefsyms, 4) ||
            !object_span(end, len, dy->indirectsymoff, dy->nindirectsyms, 4) ||
            !object_span(end, len, dy->extreloff, dy->nextrel, sizeof(struct relocation_info)) ||
            !object_span(end, len, dy->locreloff, dy->nlocrel, sizeof(struct relocation_info))) goto fail;
    }
    pi->nsecs = (int)nsecs;
    pi->secs = nsecs == 1 ? &pi->small.section :
               nsecs ? malloc(nsecs * sizeof(*pi->secs)) : NULL;
    if (nsecs && !pi->secs) goto no_memory;
    problem = "invalid object section";
    size_t k = 0;
    for (pos = sizeof(*mh); pos < end;) {
        const struct load_command *lc = (const struct load_command *)(buf + pos);
        pos += lc->cmdsize;
        if (lc->cmd != LC_SEGMENT_64) continue;
        const struct segment_command_64 *seg = (const struct segment_command_64 *)lc;
        const struct section_64 *secs = (const struct section_64 *)(seg + 1);
        for (uint32_t i = 0; i < seg->nsects; ++i) {
            const struct section_64 *s = secs + i;
            ParsedSec *ps = &pi->secs[k++];
            memcpy(ps->segname, s->segname, 16);
            memcpy(ps->sectname, s->sectname, 16);
            ps->segname[16] = ps->sectname[16] = 0;
            ps->orig_addr = s->addr;
            ps->size = s->size;
            ps->fileoff = s->offset;
            ps->reloff = s->reloff;
            ps->nreloc = s->nreloc;
            ps->align_p2 = s->align;
            ps->flags = s->flags;
            uint32_t type = s->flags & SECTION_TYPE;
            if ((type == S_THREAD_LOCAL_VARIABLES || type == S_THREAD_LOCAL_VARIABLE_POINTERS) &&
                ps->align_p2 < 3) ps->align_p2 = 3;
            ps->is_zerofill = type == S_ZEROFILL || type == S_GB_ZEROFILL ||
                              type == S_THREAD_LOCAL_ZEROFILL;
            if (s->align > 31 || s->size > PTRDIFF_MAX || (!ps->is_zerofill && s->offset > len) ||
                (s->size && (s->addr < seg->vmaddr || s->size > seg->vmsize ||
                             s->addr - seg->vmaddr > seg->vmsize - s->size))) goto fail;
            if (s->nreloc && (ps->is_zerofill ||
                !object_span(end, len, s->reloff, s->nreloc, sizeof(struct relocation_info)))) goto fail;
            if (s->nreloc) {
                const uint8_t *rptr = ar_aligned(buf + s->reloff, (size_t)s->nreloc * sizeof(struct relocation_info));
                if (!rptr) goto no_memory;
                ps->rels = (const struct relocation_info *)rptr;
            }
            if (!strncmp(ps->segname, "__DWARF", 16) && ps->size > 0) pi->has_dwarf = true;
            if (ps->is_zerofill || !s->size) continue;
            if (s->offset < seg->fileoff || s->size > seg->filesize ||
                s->offset - seg->fileoff > seg->filesize - s->size ||
                !object_span(end, len, s->offset, s->size, 1) ||
                s->size > UINT64_MAX - pi->total_sec_bytes) goto fail;
            pi->total_sec_bytes += s->size;
        }
    }

    problem = "invalid object symbol table";
    if (st) {
        size_t stride = sizeof(struct nlist_64);
        if (st->nsyms > INT32_MAX ||
            !object_span(end, len, st->symoff, st->nsyms, stride) ||
            !object_span(end, len, st->stroff, st->strsize, 1)) goto fail;
        if (st->nsyms && st->stroff < st->symoff + st->nsyms * stride &&
            st->symoff < (size_t)st->stroff + st->strsize) goto fail;
        pi->nsyms = st->nsyms;
        if (st->nsyms) {
            const uint8_t *sptr = ar_aligned(buf + st->symoff, (size_t)st->nsyms * stride);
            if (!sptr) goto no_memory;
            pi->syms = (const struct nlist_64 *)sptr;
        } else {
            pi->syms = NULL;
        }
        pi->strtab = (const char *)buf + st->stroff;
        /* Any index preceding the final NUL is bounded. This also permits
         * shared string suffixes without a second scan for every name. */
        size_t names = st->strsize;
        while (names && pi->strtab[names - 1]) --names;
        size_t count = 0;
        for (uint32_t i = 0; i < pi->nsyms; ++i) {
            const struct nlist_64 *nl = pi->syms + i;
            if (nl->n_un.n_strx >= names) goto fail;
            if (nl->n_type & N_STAB) continue;
            unsigned type = nl->n_type & N_TYPE;
            if (type == N_SECT) {
                if (!nl->n_sect || nl->n_sect > nsecs) goto fail;
                const ParsedSec *s = &pi->secs[nl->n_sect - 1];
                if (nl->n_value < s->orig_addr || nl->n_value - s->orig_addr > s->size) goto fail;
            } else if (type == N_INDR) {
                if (nl->n_value >= names || !pi->strtab[nl->n_value]) goto fail;
            } else if (type == N_UNDF && nl->n_value > PTRDIFF_MAX) goto fail;
            if (nl->n_type & N_EXT) ++count;
        }
        pi->esyms = count > 3 ? malloc(count * sizeof(*pi->esyms)) :
                    count ? pi->small.symbols : NULL;
        if (count && !pi->esyms) goto no_memory;
        for (uint32_t i = 0; i < pi->nsyms; ++i) {
            const struct nlist_64 *nl = pi->syms + i;
            if ((nl->n_type & (N_STAB | N_EXT)) != N_EXT) continue;
            unsigned type = nl->n_type & N_TYPE;
            uint32_t flags = nl->n_type & N_PEXT ? ESF_PEXT : 0;
            /* On a weak definition the weak reference bit permits hiding it. */
            if ((type == N_SECT || type == N_ABS) &&
                (nl->n_desc & (N_WEAK_DEF | N_WEAK_REF)) == (N_WEAK_DEF | N_WEAK_REF)) flags |= ESF_PEXT;
            if (nl->n_desc & N_WEAK_DEF) flags |= ESF_WEAK_DEF;
            if (type == N_SECT) flags |= ESF_DEF;
            else if (type == N_ABS) flags |= ESF_ABS;
            else if (type == N_UNDF && nl->n_value) flags |= ESF_COMMON;
            else if (type == N_UNDF) {
                flags |= ESF_UNDEF;
                if (nl->n_desc & N_WEAK_REF) flags |= ESF_WEAK_REF;
            } else continue;
            const char *name = pi->strtab + nl->n_un.n_strx;
            if (!*name) goto fail;
            size_t length;
            uint64_t hash = hash_str_len(name, &length);
            pi->esyms[pi->nesyms++] = (ExtSymRec){
                .name = name, .hash = hash, .len = (uint32_t)length, .sym_idx = i,
                .flags = flags, .n_sect = nl->n_sect, .n_value = nl->n_value,
                .common_align = GET_COMM_ALIGN(nl->n_desc)
            };
        }
    }
    problem = "invalid object relocation";
    for (int i = 0; i < pi->nsecs; ++i)
        if (pi->secs[i].nreloc && !object_relocations(pi, &pi->secs[i])) goto fail;
    pi->kind = IN_KIND_OBJECT;
    return true;

no_memory:
    problem = "cannot allocate object metadata";
fail:
    release_parsed_object(pi);
    pi->err_code = 2;
    snprintf(pi->err_msg, sizeof(pi->err_msg), "rapid-ld: %s in %s", problem, pi->path);
    return false;
}

static void parse_one_input(ParsedInput *pi, const char *path, InputSlab *slab,
                            const ObjectCache *cache, ObjectSource *source) {
    pi->path = path;
    size_t flen = 0;
    const uint8_t *fbuf = source ?
        object_cache_lookup(cache, source, path, &flen, &pi->identity) : NULL;
    if (fbuf) {
        pi->mtime = source->record.stamp.mtime > 0 ? (uint64_t)source->record.stamp.mtime : 0;
    } else {
        fbuf = load_file_ro(path, &flen, slab, &pi->identity, source, &pi->mtime);
    }
    if (!fbuf || flen < 8) {
        pi->err_code = 2;
        snprintf(pi->err_msg, sizeof(pi->err_msg), "rapid-ld: cannot read or empty input %s", path);
        return;
    }
    size_t len = 0;
    const uint8_t *buf = select_arm64_slice(fbuf, flen, &len);
    if (!buf || len < 8) {
        pi->err_code = 2;
        snprintf(pi->err_msg, sizeof(pi->err_msg), "rapid-ld: no arm64 slice in input %s", path);
        return;
    }
    pi->buf = buf;
    pi->len = len;
    if (memcmp(buf, "!<arch>\n", 8) == 0) {
        pi->kind = IN_KIND_ARCHIVE;
        return;
    }
    if (is_tbd_mem(buf, len)) {
        pi->kind = IN_KIND_TBD;
        TbdIndex *tbd = tbd_create(options.platform->tbd, options.minimum_os);
        if (tbd) {
            tbd_set_skip_index(tbd, true);
            size_t err_off = 0;
            if (tbd_parse(tbd, buf, len, &err_off) == TBD_OK) pi->tbd = tbd;
            else tbd_free(tbd);
        }
        return;
    }
    if (len >= sizeof(struct mach_header_64)) {
        uint32_t magic;
        memcpy(&magic, buf, 4);
        if (magic == MH_MAGIC_64) {
            const struct mach_header_64 *mh = (const struct mach_header_64 *)buf;
            if (mh->cputype != CPU_TYPE_ARM64) {
                pi->err_code = 2;
                snprintf(pi->err_msg, sizeof(pi->err_msg), "rapid-ld: non-arm64 Mach-O input %s", path);
                return;
            }
            if (mh->filetype == MH_DYLIB || mh->filetype == MH_DYLIB_STUB) {
                pi->kind = IN_KIND_DYLIB;
                return;
            }
            if (mh->filetype != MH_OBJECT) {
                pi->err_code = EXIT_UNSUPPORTED;
                snprintf(pi->err_msg, sizeof(pi->err_msg), "UNSUPPORTED: Mach-O filetype %u in %s", mh->filetype, path);
                return;
            }
            if (parse_object(pi) && source && source->record.stamp.size == flen) {
                source->bytes = fbuf;
                if (!source->hit) CC_SHA256(fbuf, (CC_LONG)flen, source->record.digest);
            }
            return;
        }
    }
    pi->err_code = 2;
    snprintf(pi->err_msg, sizeof(pi->err_msg), "rapid-ld: unrecognized input format %s", path);
}

static uint8_t *read_file_bytes(const char *path, size_t *out_len);

static bool path_ends_in(const char *path, const char *suffix) {
    size_t n = strlen(path), m = strlen(suffix);
    while (n && path[n - 1] == '/') --n;
    return n >= m && !memcmp(path + n - m, suffix, m);
}

static void parse_xcframework(ParsedInput *pi, const char *root) {
    char path[4096];
    size_t root_len = strlen(root);
    while (root_len && root[root_len - 1] == '/') --root_len;
    int width = root_len < sizeof(path) ? (int)root_len : (int)sizeof(path);
    int n = snprintf(path, sizeof(path), "%.*s/Info.plist", width, root);
    size_t len = 0;
    uint8_t *bytes = n > 0 && (size_t)n < sizeof(path) ? read_file_bytes(path, &len) : NULL;
    MaLibrary lib = {0};
    MaStatus st = ma_xcframework_find((MaBytes){bytes, len}, options.platform->family,
                                     options.platform->variant, "arm64", &lib);
    free(bytes);
    if (st != MA_OK) {
        pi->err_code = 2;
        snprintf(pi->err_msg, sizeof(pi->err_msg), "rapid-ld: cannot select arm64 %s slice in %s: %s",
                 options.platform->name, root, ma_status_string(st));
        return;
    }
    const char *file = lib.binary_path ? lib.binary_path : lib.library_path;
    if (path_ends_in(file, ".framework")) {
        const char *base = strrchr(file, '/');
        base = base ? base + 1 : file;
        int count = (int)(strlen(base) - strlen(".framework"));
        n = snprintf(path, sizeof(path), "%.*s/%s/%s/%.*s", width, root, lib.identifier, file, count, base);
    } else {
        n = snprintf(path, sizeof(path), "%.*s/%s/%s", width, root, lib.identifier, file);
    }
    ma_library_free(&lib);
    if (n < 0 || (size_t)n >= sizeof(path)) {
        pi->err_code = 2;
        snprintf(pi->err_msg, sizeof(pi->err_msg), "rapid-ld: library path too long in %s", root);
        return;
    }
    parse_one_input(pi, path, NULL, NULL, NULL);
    pi->path = root;
    if (!pi->err_code && !(pi->selected = strdup(path))) {
        pi->err_code = 2;
        snprintf(pi->err_msg, sizeof(pi->err_msg), "rapid-ld: cannot store slice path in %s", root);
    }
}

static void parse_inputs_worker(int tid, int nthreads, void *ctx) {
    (void)tid;
    ParseCtx *pc = (ParseCtx *)ctx;
    InputSlab slab = {0};
    int batch = pc->ninputs < nthreads * 32 ? 1 : 8;
    for (;;) {
        int start = __atomic_fetch_add(&pc->next_idx, batch, __ATOMIC_RELAXED);
        if (start >= pc->ninputs) break;
        int end = start + batch;
        if (end > pc->ninputs) end = pc->ninputs;
        for (int i = start; i < end; i++) {
            if (path_ends_in(pc->inputs[i].path, ".xcframework"))
                parse_xcframework(&pc->parsed[i], pc->inputs[i].path);
            else {
                bool object = path_ends_in(pc->inputs[i].path, ".o");
                ObjectSource *source = object && pc->cache ? pc->cache->sources + i : NULL;
                parse_one_input(&pc->parsed[i], pc->inputs[i].path,
                                object && pc->ninputs > SMALL_INPUT_THRESHOLD ? &slab : NULL,
                                pc->cache, source);
            }
        }
    }
}

/* ---------- Parallel 64-way Sharded Symbol Table Build ---------- */
/* Both merge paths consume definitions in input and then symbol order.
 * Equal-strength definitions keep the first winner, including absolutes. */
static inline void merge_external(GSym *g, const ExtSymRec *r, int oi) {
    bool is_pext = (r->flags & ESF_PEXT) != 0;
    g->is_ext = true;
    if (r->flags & (ESF_DEF | ESF_ABS)) {
        bool weak = (r->flags & ESF_WEAK_DEF) != 0;
        if (!g->defined || g->is_common || (g->is_weak_def && !weak)) {
            g->defined = true;
            g->is_common = false;
            g->is_abs = (r->flags & ESF_ABS) != 0;
            g->is_weak_def = weak;
            g->is_pext = is_pext;
            g->obj_idx = oi;
            g->def_sym_idx = (int)r->sym_idx;
            if (g->is_abs) {
                g->in_sec_idx = -1;
                g->vmaddr = r->n_value;
            } else {
                g->in_sec_idx = r->n_sect - 1;
                g->in_sec_off = r->n_value - g_objs[oi].secs[g->in_sec_idx].orig_addr;
            }
        } else if (!weak && !g->is_weak_def) {
            if (g->dup_obj < 0) g->dup_obj = oi;
        } else if (weak && g->is_weak_def && !is_pext) {
            /* Coalesced peers share visibility. A losing weak definition
             * cannot make a private strong definition public. */
            g->is_pext = false;
        }
    } else if (r->flags & ESF_COMMON) {
        if (g->common_align < r->common_align) g->common_align = r->common_align;
        if (!g->defined) {
            g->defined = true;
            g->is_common = true;
            g->is_pext = is_pext;
            g->obj_idx = oi;
            g->def_sym_idx = (int)r->sym_idx;
            g->common_size = r->n_value;
        } else if (g->is_common) {
            if (r->n_value > g->common_size) g->common_size = r->n_value;
            if (!is_pext) g->is_pext = false;
        }
    } else if (r->flags & ESF_WEAK_REF) {
        g->is_weak_ref = true;
    } else {
        g->is_strong_ref = true;
    }
}

/* Prepare per-object metadata independently. The temporary section index
 * is a cache hint for the ordered pass which assigns final output offsets. */
enum { SECTION_CACHE_SIZE = 256 };
typedef struct {
    const ParsedSec *key;
    int index;
} SectionCacheEntry;

static int section_hint(const ParsedSec *ps) {
    if (!object_kept_section(ps)) return -1;
    uint64_t lo, hi;
    memcpy(&lo, ps->sectname, sizeof(lo));
    memcpy(&hi, ps->sectname + 8, sizeof(hi));
    uint64_t key = lo ^ (hi * UINT64_C(0x9e3779b97f4a7c15)) ^ (unsigned char)ps->segname[2] ^
                   (unsigned char)ps->segname[7];
    return (int)((key * UINT64_C(0x9e3779b97f4a7c15)) >> 56);
}

static void prepare_input_object(const ParsedInput *pi, InObj *obj) {
    *obj = (InObj){.buf = pi->buf, .len = pi->len, .name = pi->path,
                   .nsyms = pi->nsyms, .syms = pi->syms, .strtab = pi->strtab,
                   .cu_sec_idx = -1, .eh_sec_idx = -1,
                   .has_dwarf = pi->has_dwarf, .mtime = pi->mtime,
                   .ar_path = pi->ar_path, .ar_member = pi->ar_member};
    /* The two per-symbol maps and section descriptors have one lifetime.
     * Their base stays valid even when an archive grows the object array. */
    if (!pi->nsecs && !pi->nsyms) return;
    size_t sections = (size_t)pi->nsecs * sizeof(InSec);
    size_t indices = (size_t)pi->nsyms * sizeof(int);
    uint8_t *storage = ld_need(malloc(sections + indices * 2));
    obj->secs = (InSec *)storage;
    if (pi->nsyms) {
        obj->sym_to_gsym = (int *)(storage + sections);
        obj->sym_to_lgot = obj->sym_to_gsym + pi->nsyms;
        memset(obj->sym_to_gsym, 0xff, indices * 2);
    }
    obj->nsecs = pi->nsecs;
    for (int k = 0; k < pi->nsecs; ++k) {
        const ParsedSec *ps = &pi->secs[k];
        obj->secs[k] = (InSec){
            .out_sec_idx = section_hint(ps), .base = pi->buf, .orig_addr = ps->orig_addr,
            .size = ps->size, .fileoff = ps->fileoff, .reloff = ps->reloff,
            .nreloc = ps->nreloc, .rels = ps->rels, .align_p2 = ps->align_p2, .flags = ps->flags,
            .is_zerofill = ps->is_zerofill
        };
    }
}

/* Debug map entries are emitted from input objects containing __DWARF unless -S/-s is given. */
static bool tables_left_out(const ParsedSec *ps, const char *path) {
    (void)ps;
    (void)path;
    return true;
}

static bool libraries_asked; /* by some object of the link */

typedef struct {
    LdInputForm form;
    unsigned use;
    const char *name;
} AutoLinkReq;

typedef struct {
    uint64_t hash;
    LdInputForm form;
    const char *name;
    unsigned use;
    bool loaded;
} AutoLinkSlot;

static AutoLinkSlot *g_autolink_ht;
static size_t g_autolink_cap, g_autolink_count;
static AutoLinkReq *g_autolink_queue;
static size_t g_autolink_qlen, g_autolink_qcap;
static InputIdentity *g_seen_ids;
static size_t g_seen_id_cap;

static uint64_t autolink_hash(LdInputForm form, const char *name) {
    size_t len = strlen(name);
    uint64_t h = hash_str_len(name, &len);
    return h ^ ((uint64_t)(unsigned)form * UINT64_C(0x9e3779b97f4a7c15));
}

static void record_seen_id(InputIdentity id) {
    if (!id.inode && !id.device) return;
    if (!g_seen_id_cap) {
        g_seen_id_cap = 256;
        g_seen_ids = ld_need(calloc(g_seen_id_cap, sizeof(*g_seen_ids)));
    }
    size_t used = 0;
    uint64_t h = ((uint64_t)id.inode ^ ((uint64_t)(uint32_t)id.device << 40)) * UINT64_C(0x9e3779b97f4a7c15);
    h ^= h >> 32;
    size_t mask = g_seen_id_cap - 1;
    size_t slot = (size_t)h & mask;
    while (g_seen_ids[slot].inode || g_seen_ids[slot].device) {
        if (g_seen_ids[slot].device == id.device && g_seen_ids[slot].inode == id.inode) return;
        slot = (slot + 1) & mask;
        if (++used > g_seen_id_cap / 2) {
            size_t new_cap = g_seen_id_cap * 2;
            InputIdentity *nt = ld_need(calloc(new_cap, sizeof(*nt)));
            for (size_t i = 0; i < g_seen_id_cap; ++i) {
                if (!g_seen_ids[i].inode && !g_seen_ids[i].device) continue;
                uint64_t nh = ((uint64_t)g_seen_ids[i].inode ^ ((uint64_t)(uint32_t)g_seen_ids[i].device << 40)) * UINT64_C(0x9e3779b97f4a7c15);
                nh ^= nh >> 32;
                size_t ns = (size_t)nh & (new_cap - 1);
                while (nt[ns].inode || nt[ns].device) ns = (ns + 1) & (new_cap - 1);
                nt[ns] = g_seen_ids[i];
            }
            free(g_seen_ids);
            g_seen_ids = nt;
            g_seen_id_cap = new_cap;
            mask = new_cap - 1;
            slot = (size_t)h & mask;
            while (g_seen_ids[slot].inode || g_seen_ids[slot].device) slot = (slot + 1) & mask;
            break;
        }
    }
    g_seen_ids[slot] = id;
}

static bool has_seen_id(InputIdentity id) {
    if (!g_seen_id_cap || (!id.inode && !id.device)) return false;
    uint64_t h = ((uint64_t)id.inode ^ ((uint64_t)(uint32_t)id.device << 40)) * UINT64_C(0x9e3779b97f4a7c15);
    h ^= h >> 32;
    size_t mask = g_seen_id_cap - 1;
    size_t slot = (size_t)h & mask;
    while (g_seen_ids[slot].inode || g_seen_ids[slot].device) {
        if (g_seen_ids[slot].device == id.device && g_seen_ids[slot].inode == id.inode) return true;
        slot = (slot + 1) & mask;
    }
    return false;
}

static void queue_autolink(LdInputForm form, const char *name, unsigned use) {
    if (!name || !*name) return;
    if (g_autolink_count * 2 >= g_autolink_cap) {
        size_t new_cap = g_autolink_cap ? g_autolink_cap * 2 : 128;
        AutoLinkSlot *nt = ld_need(calloc(new_cap, sizeof(*nt)));
        for (size_t i = 0; i < g_autolink_cap; ++i) {
            if (!g_autolink_ht[i].name) continue;
            size_t ns = (size_t)g_autolink_ht[i].hash & (new_cap - 1);
            while (nt[ns].name) ns = (ns + 1) & (new_cap - 1);
            nt[ns] = g_autolink_ht[i];
        }
        free(g_autolink_ht);
        g_autolink_ht = nt;
        g_autolink_cap = new_cap;
    }
    uint64_t h = autolink_hash(form, name);
    size_t mask = g_autolink_cap - 1;
    size_t slot = (size_t)h & mask;
    while (g_autolink_ht[slot].name) {
        if (g_autolink_ht[slot].hash == h && g_autolink_ht[slot].form == form &&
            !strcmp(g_autolink_ht[slot].name, name)) {
            g_autolink_ht[slot].use |= use;
            return;
        }
        slot = (slot + 1) & mask;
    }
    const char *dup = arena_strdup(name);
    g_autolink_ht[slot] = (AutoLinkSlot){.hash = h, .form = form, .name = dup, .use = use, .loaded = false};
    g_autolink_count++;
    if (g_autolink_qlen == g_autolink_qcap) {
        g_autolink_qcap = g_autolink_qcap ? g_autolink_qcap * 2 : 64;
        g_autolink_queue = ld_need(realloc(g_autolink_queue, g_autolink_qcap * sizeof(*g_autolink_queue)));
    }
    g_autolink_queue[g_autolink_qlen++] = (AutoLinkReq){.form = form, .use = use, .name = dup};
}

static void collect_linker_options(const uint8_t *buf, size_t len) {
    if (!buf || len < sizeof(struct mach_header_64)) return;
    const struct mach_header_64 *mh = (const struct mach_header_64 *)buf;
    if (mh->magic != MH_MAGIC_64 || mh->sizeofcmds > len - sizeof(*mh)) return;
    size_t end = sizeof(*mh) + mh->sizeofcmds, pos = sizeof(*mh);
    for (uint32_t i = 0; i < mh->ncmds && pos + sizeof(struct load_command) <= end; ++i) {
        const struct load_command *lc = (const struct load_command *)(buf + pos);
        if (lc->cmdsize < sizeof(*lc) || lc->cmdsize > end - pos) break;
        if (lc->cmd == LC_LINKER_OPTION && lc->cmdsize >= sizeof(struct linker_option_command)) {
            const struct linker_option_command *lo = (const struct linker_option_command *)lc;
            const char *p = (const char *)lc + sizeof(*lo);
            const char *limit = (const char *)lc + lc->cmdsize;
            uint32_t count = lo->count;
            const char *args[4];
            uint32_t nargs = 0;
            for (uint32_t s = 0; s < count && p < limit; ++s) {
                const char *nul = memchr(p, '\0', (size_t)(limit - p));
                if (!nul) break;
                if (nargs < 4) args[nargs++] = p;
                p = nul + 1;
            }
            if (nargs >= 1 && !strncmp(args[0], "-l", 2) && args[0][2]) {
                queue_autolink(LD_IN_LIBRARY, args[0] + 2, LD_USE_REQUESTED);
            } else if (nargs >= 1 && !strncmp(args[0], "-weak-l", 7) && args[0][7]) {
                queue_autolink(LD_IN_LIBRARY, args[0] + 7, LD_USE_REQUESTED | LD_USE_WEAK);
            } else if (nargs >= 2 && !strcmp(args[0], "-framework") && args[1][0]) {
                queue_autolink(LD_IN_FRAMEWORK, args[1], LD_USE_REQUESTED);
            } else if (nargs >= 2 && !strcmp(args[0], "-weak_framework") && args[1][0]) {
                queue_autolink(LD_IN_FRAMEWORK, args[1], LD_USE_REQUESTED | LD_USE_WEAK);
            }
        }
        pos += lc->cmdsize;
    }
}

static bool reserve_input_sections(const ParsedInput *pi, InObj *obj, SectionCacheEntry *cache) {
    if (pi->asks_libraries) {
        libraries_asked = true;
        collect_linker_options(pi->buf, pi->len);
    }
    for (int k = 0; k < obj->nsecs; ++k) {
        InSec *is = &obj->secs[k];
        const ParsedSec *ps = &pi->secs[k];
        if (!tables_left_out(ps, pi->path)) return false;
        if (is->out_sec_idx < 0) {
            if (!options.no_unwind && ps->size) {
                if (!strcmp(ps->segname, "__LD") && !strcmp(ps->sectname, "__compact_unwind") && ps->size >= 32)
                    obj->cu_sec_idx = k;
                else if (!strcmp(ps->segname, "__TEXT") && !strcmp(ps->sectname, "__eh_frame") && ps->size >= 8)
                    obj->eh_sec_idx = k;
            }
            if (!ps->size || object_ignored_section(ps)) continue;
            fprintf(stderr, "UNSUPPORTED: section %s,%s in %s\n", ps->segname, ps->sectname, pi->path);
            return false;
        }
        SectionCacheEntry *entry = cache ? &cache[is->out_sec_idx] : NULL;
        int index;
        if (entry && entry->key && !memcmp(ps->sectname, entry->key->sectname, 16) &&
            !memcmp(ps->segname, entry->key->segname, 16)) {
            index = entry->index;
            if (g_osecs[index].align_p2 < ps->align_p2) g_osecs[index].align_p2 = ps->align_p2;
        } else {
            index = try_out_sec(ps->segname, ps->sectname, ps->flags, ps->align_p2);
            if (index == OSEC_LIMIT) return false;
            if (entry && index >= 0) *entry = (SectionCacheEntry){ps, index};
            if (index >= 0 && !strcmp(ps->segname, "__DATA_DIRTY") && g_osecs[index].seg == OSEG_DATA)
                ld_warn(&options, "thread-local section %s,%s in %s goes to %s,%s",
                        ps->segname, ps->sectname, pi->path, g_osecs[index].segname, g_osecs[index].sectname);
        }
        is->out_sec_idx = index;
        if (index < 0) continue;
        if (!osec_accepts(&g_osecs[index], ps->flags)) {
            fprintf(stderr, "UNSUPPORTED: conflicting section types for %s,%s in %s\n",
                    ps->segname, ps->sectname, pi->path);
            return false;
        }
        is->out_off = osec_reserve(&g_osecs[index], (size_t)ps->size, ps->align_p2);
        if (is_imageinfo(&g_osecs[index]) && !ps->is_zerofill && ps->size >= 8)
            merge_objc_imageinfo(obj->buf + ps->fileoff, (size_t)ps->size);
    }
    return true;
}

static bool merge_input_ordered(const ParsedInput *pi, int oi, SectionCacheEntry *cache) {
    InObj *obj = &g_objs[oi];
    prepare_input_object(pi, obj);
    if (!reserve_input_sections(pi, obj, cache)) return false;
    for (uint32_t e = 0; e < pi->nesyms; ++e) {
        const ExtSymRec *r = &pi->esyms[e];
        if ((r->flags & ESF_DEF) && obj->secs[r->n_sect - 1].out_sec_idx < 0) continue;
        int gi = get_or_add_gsym_hl(r->name, r->len, r->hash, false);
        merge_external(&g_gsyms[gi], r, oi);
        obj->sym_to_gsym[r->sym_idx] = gi;
    }
    return true;
}

static bool merge_obj_into_globals_seq(const ParsedInput *pi) {
    if (g_nobjs == g_cap_objs) {
        if (g_cap_objs > INT32_MAX / 2) ld_fatal(2, "rapid-ld: too many input objects");
        int cap = g_cap_objs ? g_cap_objs * 2 : 32;
        InObj *objects = ld_need(realloc(g_objs, (size_t)cap * sizeof(*objects)));
        g_objs = objects;
        g_cap_objs = cap;
    }
    return merge_input_ordered(pi, g_nobjs++, NULL);
}

typedef struct {
    ExtSymVec vecs[GSYM_SHARDS];
    ExtSymRec *storage;
} ThreadShards;

typedef struct {
    ParsedInput *parsed;
    int ninputs, nthreads, next_shard;
    ThreadShards *workers;
    GSym *symbols[GSYM_SHARDS];
    int base[GSYM_SHARDS];
    bool section_limit;
} ShardBuildCtx;

static void shard_scatter_worker(int tid, int nthreads, void *ctx) {
    ShardBuildCtx *sc = ctx;
    ThreadShards *ts = &sc->workers[tid];
    int start = (int)((int64_t)sc->ninputs * tid / nthreads);
    int end = (int)((int64_t)sc->ninputs * (tid + 1) / nthreads);
    size_t total = 0;
    /* Count while preparing each contiguous input range. All shard vectors
     * for a worker share a single allocation with no unused bucket padding. */
    for (int i = start; i < end; ++i) {
        ParsedInput *pi = &sc->parsed[i];
        if (pi->kind != IN_KIND_OBJECT) continue;
        InObj *obj = &g_objs[pi->obj_idx];
        prepare_input_object(pi, obj);
        for (uint32_t e = 0; e < pi->nesyms; ++e) {
            ExtSymRec *r = &pi->esyms[e];
            if ((r->flags & ESF_DEF) && obj->secs[r->n_sect - 1].out_sec_idx < 0) {
                r->obj_idx = UINT32_MAX;
                continue;
            }
            r->obj_idx = (uint32_t)pi->obj_idx;
            ++ts->vecs[gsym_shard_of(r->hash)].cap;
            ++total;
        }
    }
    if (!total) return;
    ts->storage = ld_need(malloc(total * sizeof(*ts->storage)));
    ExtSymRec *next = ts->storage;
    for (int s = 0; s < GSYM_SHARDS; ++s) {
        ts->vecs[s].data = next;
        next += ts->vecs[s].cap;
    }
    for (int i = start; i < end; ++i) {
        ParsedInput *pi = &sc->parsed[i];
        if (pi->kind != IN_KIND_OBJECT) continue;
        for (uint32_t e = 0; e < pi->nesyms; ++e) {
            const ExtSymRec *r = &pi->esyms[e];
            if (r->obj_idx == UINT32_MAX) continue;
            ExtSymVec *vec = &ts->vecs[gsym_shard_of(r->hash)];
            vec->data[vec->n++] = *r;
        }
        release_parsed_symbols(pi);
    }
}

static void merge_symbol_shard(ShardBuildCtx *sc, int s) {
    size_t total = 0;
    for (int t = 0; t < sc->nthreads; ++t) total += sc->workers[t].vecs[s].n;
    if (!total) return;
    GSymShard *sh = &g_gsym_shards[s];
    size_t capacity = total < 1024 ? total : 1024;
    size_t slots = 8;
    while (slots < capacity * 2) slots *= 2;
    sh->slots = ld_need(malloc(slots * sizeof(*sh->slots)));
    GSym *symbols = sc->symbols[s] = ld_need(malloc(capacity * sizeof(*symbols)));
    memset(sh->slots, 0xff, slots * sizeof(*sh->slots));
    sh->cap = slots;
    /* Ordered ranges give the exact same winner rules as a serial walk. */
    for (int t = 0; t < sc->nthreads; ++t) {
        ExtSymVec *vec = &sc->workers[t].vecs[s];
        for (size_t i = 0; i < vec->n; ++i) {
            ExtSymRec *r = vec->data + i;
            size_t mask = sh->cap - 1, p = (size_t)r->hash & mask;
            GSymSlot *table = sh->slots;
            while (table[p].gsym_idx >= 0) {
                if (table[p].hash == r->hash && table[p].len == r->len &&
                    !memcmp(symbols[table[p].gsym_idx].name, r->name, r->len)) break;
                p = (p + 1) & mask;
            }
            if (table[p].gsym_idx < 0) {
                if (sh->count == capacity) {
                    capacity = capacity * 2 < total ? capacity * 2 : total;
                    symbols = ld_need(realloc(symbols, capacity * sizeof(*symbols)));
                    sc->symbols[s] = symbols;
                    gsym_shard_rehash(sh, sh->cap * 2);
                    table = sh->slots;
                    mask = sh->cap - 1;
                    p = (size_t)r->hash & mask;
                    while (table[p].gsym_idx >= 0) p = (p + 1) & mask;
                }
                int index = (int)sh->count++;
                table[p] = (GSymSlot){r->hash, r->len, index};
                init_gsym_common(symbols + index, r->name, r->hash, r->len);
            }
            int local = table[p].gsym_idx;
            merge_external(symbols + local, r, (int)r->obj_idx);
            /* The copied name length is dead. Reuse it for the local index
             * until the prefix sum is known, avoiding a second link array. */
            r->len = (uint32_t)local;
        }
    }
}

static void shard_merge_worker(int tid, int nthreads, void *ctx) {
    (void)nthreads;
    ShardBuildCtx *sc = ctx;
    if (!tid) {
        /* Only this worker assigns offsets. Concurrent symbol merges read
         * original addresses and leave output section state alone. */
        SectionCacheEntry cache[SECTION_CACHE_SIZE] = {0};
        for (int i = 0; i < sc->ninputs; ++i) {
            ParsedInput *pi = &sc->parsed[i];
            if (pi->kind == IN_KIND_OBJECT &&
                !reserve_input_sections(pi, &g_objs[pi->obj_idx], cache)) {
                sc->section_limit = true;
                return;
            }
        }
    }
    for (;;) {
        int s = __atomic_fetch_add(&sc->next_shard, 1, __ATOMIC_RELAXED);
        if (s >= GSYM_SHARDS) break;
        merge_symbol_shard(sc, s);
    }
}

static void shard_finalize_worker(int tid, int nthreads, void *ctx) {
    ShardBuildCtx *sc = ctx;
    for (;;) {
        int s = __atomic_fetch_add(&sc->next_shard, 1, __ATOMIC_RELAXED);
        if (s >= GSYM_SHARDS) break;
        GSymShard *sh = &g_gsym_shards[s];
        if (!sh->count) continue;
        int base = sc->base[s];
        memcpy(g_gsyms + base, sc->symbols[s], sh->count * sizeof(GSym));
        for (size_t i = 0; i < sh->cap; ++i)
            if (sh->slots[i].gsym_idx >= 0) sh->slots[i].gsym_idx += base;
    }
    /* Each input belongs to just one range, avoiding cache line contention
     * between different shards writing the same object's index table. */
    for (int t = tid; t < sc->nthreads; t += nthreads) {
        for (int s = 0; s < GSYM_SHARDS; ++s) {
            const ExtSymVec *vec = &sc->workers[t].vecs[s];
            int base = sc->base[s];
            for (size_t i = 0; i < vec->n; ++i) {
                const ExtSymRec *r = vec->data + i;
                g_objs[r->obj_idx].sym_to_gsym[r->sym_idx] = base + (int)r->len;
            }
        }
    }
}

static void free_shard_build(ShardBuildCtx *sc) {
    for (int t = 0; t < sc->nthreads; ++t) free(sc->workers[t].storage);
    free(sc->workers);
    for (int s = 0; s < GSYM_SHARDS; ++s) free(sc->symbols[s]);
}

static int load_object_mem_seq(const ParsedInput *pi) {
    if (pi->kind != IN_KIND_OBJECT) {
        fprintf(stderr, "rapid-ld: invalid arm64 archive member %s\n", pi->path);
        return 2;
    }
    return merge_obj_into_globals_seq(pi) ? 0 : EXIT_UNSUPPORTED;
}

static bool input_identity_equal(InputIdentity a, InputIdentity b) {
    return a.device == b.device && a.inode == b.inode;
}

/* ---------- Static library extraction ---------- */
enum { AR_LOADED = 1, AR_OBJC = 2 };

typedef struct ArInput {
    struct ArInput *next;
    bool force_all, hidden;
    int order; /* place among the inputs */
    const char *path;
    const uint8_t *buf;
    InputIdentity identity;
    MaArchive *index;
    const MaMember *members;
    size_t count, remaining, path_len, length;
    uint8_t flags[];
} ArInput;

static ArInput *g_archives, *g_ar_tail;
static int g_ar_status;

static void ar_cleanup(void) {
    while (g_archives) {
        ArInput *next = g_archives->next;
        ma_archive_free(g_archives->index);
        free(g_archives);
        g_archives = next;
    }
    g_ar_tail = NULL;
    g_ar_status = 0;
    while (g_ar_copies) {
        ArCopy *next = g_ar_copies->next;
        free(g_ar_copies);
        g_ar_copies = next;
    }
}

static bool register_archive_mem(const uint8_t *buf, size_t len, const char *path,
                                 InputIdentity identity, bool force_all, bool hidden, int order) {
    /* A repeated library adds nothing, and loading it twice would repeat
     * every forced definition. The first mention keeps its place. */
    for (ArInput *a = g_archives; a; a = a->next) {
        if (!input_identity_equal(a->identity, identity)) continue;
        a->force_all |= force_all;
        a->hidden |= hidden;
        return true;
    }
    MaArchive *index = NULL;
    MaStatus status = ma_archive_open_lazy((MaBytes){buf, len}, &index);
    if (status != MA_OK) {
        fprintf(stderr, "rapid-ld: %s: %s\n", path, ma_status_string(status));
        return false;
    }
    size_t count = ma_archive_count(index);
    ArInput *a = ld_need(calloc(1, sizeof(*a) + count));
    a->force_all = force_all;
    a->hidden = hidden;
    a->order = order;
    a->path = path;
    a->buf = buf;
    a->identity = identity;
    a->index = index;
    a->members = ma_archive_member(index, 0);
    a->count = a->remaining = count;
    a->path_len = strlen(path);
    a->length = len;
    if (g_ar_tail) g_ar_tail->next = a;
    else g_archives = a;
    g_ar_tail = a;
    return true;
}

/* Construct the persistent object label once, in merge order. */
static const char *ar_label(const ArInput *a, const char *name) {
    size_t len = strlen(name);
    if (a->path_len > PTRDIFF_MAX - sizeof(StrChunk) - 3 ||
        len > PTRDIFF_MAX - sizeof(StrChunk) - 3 - a->path_len) return NULL;
    size_t bytes = a->path_len + len + 3;
    StrChunk *chunk = g_str_arena;
    if (!chunk || bytes > chunk->cap - chunk->used) {
        size_t cap = bytes > 65536 ? bytes : 65536;
        chunk = malloc(sizeof(*chunk) + cap);
        if (!chunk) return NULL;
        chunk->next = g_str_arena;
        chunk->cap = cap;
        chunk->used = 0;
        g_str_arena = chunk;
    }
    char *label = chunk->data + chunk->used;
    chunk->used += bytes;
    memcpy(label, a->path, a->path_len);
    label[a->path_len] = '(';
    memcpy(label + a->path_len + 1, name, len);
    memcpy(label + bytes - 2, ")", 2);
    return label;
}

static void ar_parse_member(const MaMember *m, ParsedInput *pi) {
    /* Aligned slices, symbol names and section contents stay in the mapping. */
    *pi = (ParsedInput){.path = m->name, .len = m->bytes.size,
                        .buf = ar_aligned(m->bytes.data, m->bytes.size)};
    if (pi->buf) parse_object(pi);
}

static uint64_t ar_member_mtime(const ArInput *a, const MaMember *m) {
    if (!a->buf || m->header_offset > a->length ||
        a->length - m->header_offset < sizeof(struct ar_hdr))
        return 0;
    struct ar_hdr hdr;
    memcpy(&hdr, a->buf + m->header_offset, sizeof(hdr));
    uint64_t val = 0;
    for (size_t i = 0; i < sizeof(hdr.ar_date); ++i) {
        char c = hdr.ar_date[i];
        if (c == ' ') break;
        if (c < '0' || c > '9') return 0;
        if (val > (UINT64_MAX - (uint64_t)(c - '0')) / 10) return 0;
        val = val * 10 + (uint64_t)(c - '0');
    }
    return val;
}

static void ar_merge_member(ArInput *a, size_t index, ParsedInput *pi) {
    /* Even members parsed after the first failure own temporary metadata. */
    if (!g_ar_status) {
        const char *name = pi->path;
        pi->path = pi->buf ? ar_label(a, name) : NULL;
        pi->mtime = ar_member_mtime(a, &a->members[index]);
        pi->ar_path = a->path;
        pi->ar_member = name;
        if (!pi->path) {
            fprintf(stderr, "rapid-ld: cannot allocate archive member %s(%s)\n", a->path, name);
            g_ar_status = 2;
        } else {
            for (uint32_t i = 0; a->hidden && i < pi->nesyms; ++i)
                if (pi->esyms[i].flags & (ESF_DEF | ESF_ABS | ESF_COMMON)) pi->esyms[i].flags |= ESF_PEXT;
            g_ar_status = load_object_mem_seq(pi);
        }
        if (!g_ar_status) {
            a->flags[index] |= AR_LOADED;
            --a->remaining;
        }
    }
    release_parsed_object(pi);
}

static void ar_extract(ArInput *a, size_t index) {
    if (g_ar_status || (a->flags[index] & AR_LOADED)) return;
    ParsedInput pi;
    ar_parse_member(&a->members[index], &pi);
    ar_merge_member(a, index, &pi);
}

/* Short input lists use the indexes directly. For larger sets, avoid
 * walking the whole list on each unresolved reference. First input wins. */
typedef struct ArDefinition {
    const char *name;
    ArInput *input;
} ArDefinition;

static ArDefinition *ar_slot(ArDefinition *table, size_t cap, const char *name, uint64_t hash) {
    size_t pos = hash % cap;
    while (table[pos].name && strcmp(table[pos].name, name))
        if (++pos == cap) pos = 0;
    return &table[pos];
}

/* One queue link per global, using one-based symbol numbers. Zero means
 * never queued and -1 marks the tail. Links survive both object and global
 * array growth, including a member extracted while processing the tail. */
typedef struct ArQueue {
    int *next;
    int first, last, capacity;
    bool optional; /* also take weak references and tentative definitions */
} ArQueue;

static void ar_enqueue(ArQueue *queue, int gi) {
    if (gi < 0 || queue->next[gi]) return;
    const GSym *g = &g_gsyms[gi];
    if (g->is_common || !g->is_strong_ref) {
        if (!queue->optional) return;
    }
    if (g->defined && !g->is_common) return;
    if (queue->last) queue->next[queue->last - 1] = gi + 1;
    else queue->first = gi + 1;
    queue->last = gi + 1;
    queue->next[gi] = -1;
}

static bool ar_enqueue_objects(ArQueue *queue, int first) {
    if (g_ngsyms > queue->capacity) {
        int *next = realloc(queue->next, (size_t)g_cap_gsyms * sizeof(*next));
        if (!next) return false;
        memset(next + queue->capacity, 0, (size_t)(g_cap_gsyms - queue->capacity) * sizeof(*next));
        queue->next = next;
        queue->capacity = g_cap_gsyms;
    }
    for (int oi = first; oi < g_nobjs; ++oi) {
        const InObj *obj = &g_objs[oi];
        for (uint32_t j = 0; j < obj->nsyms; ++j) {
            const struct nlist_64 *nl = &obj->syms[j];
            if ((nl->n_type & (N_EXT | N_TYPE | N_STAB)) == (N_EXT | N_UNDF))
                ar_enqueue(queue, obj->sym_to_gsym[j]);
        }
    }
    return true;
}

/* A tentative definition gives way to real data from a library. It ignores a
 * member that merely has a function or another tentative definition. */
static bool ar_defines_data(const MaMember *m, const GSym *g) {
    ParsedInput pi;
    ar_parse_member(m, &pi);
    /* Extraction reports what is wrong with a malformed member. */
    bool found = pi.kind != IN_KIND_OBJECT;
    for (uint32_t i = 0; i < pi.nesyms && !found; ++i) {
        const ExtSymRec *e = &pi.esyms[i];
        if (e->hash != g->hash || strcmp(e->name, g->name)) continue;
        found = (e->flags & ESF_ABS) ||
                ((e->flags & ESF_DEF) && !(pi.secs[e->n_sect - 1].flags &
                                           (S_ATTR_PURE_INSTRUCTIONS | S_ATTR_SOME_INSTRUCTIONS)));
    }
    release_parsed_object(&pi);
    return found;
}

static void pull_archives(const char *entry, const LdStrings *roots, const SdkSymMap *map) {
    if (!g_archives || g_ar_status || !g_ngsyms) return;
    size_t cap = 0;
    ArDefinition *table = NULL;
    size_t libraries = 0;
    for (ArInput *a = g_archives; a; a = a->next)
        if (a->remaining) ++libraries;
    if (!libraries) return;
    /* Input order is independent of the parallel merge's shard numbering.
     * Entry and -u roots added after the merge may have no input nlist. */
    ArQueue queue = {0};
    if (!ar_enqueue_objects(&queue, 0)) goto no_memory;
    if (entry) ar_enqueue(&queue, find_gsym(entry));
    for (size_t k = 0; k < roots->count; ++k) ar_enqueue(&queue, find_gsym(roots->data[k]));
    if (libraries > 8) {
        for (ArInput *a = g_archives; a; a = a->next) {
            size_t n = ma_archive_symbol_count(a->index);
            if (n > (PTRDIFF_MAX / sizeof(*table) - cap) / 2) {
                fprintf(stderr, "rapid-ld: archive symbol table too large\n");
                g_ar_status = 2;
                goto done;
            }
            cap += 2 * n;
        }
        if (!cap) goto done;
        table = calloc(cap, sizeof(*table));
        if (!table) {
            fprintf(stderr, "rapid-ld: cannot allocate archive symbol table\n");
            g_ar_status = 2;
            goto done;
        }
        for (ArInput *a = g_archives; a; a = a->next) {
            size_t n = ma_archive_symbol_count(a->index);
            for (size_t i = 0; i < n; ++i) {
                size_t len;
                const char *name = ma_archive_symbol(a->index, i, NULL);
                ArDefinition *d = ar_slot(table, cap, name, hash_str_len(name, &len));
                if (!d->name) *d = (ArDefinition){name, a};
            }
        }
    }
    for (int id = queue.first;; id = queue.next[id - 1]) {
        if (id <= 0) {
            /* Strong references have pulled all they need. A weak reference
             * or a tentative definition can add members, not reorder them. */
            if (queue.optional) break;
            queue.optional = true;
            queue.first = queue.last = 0;
            /* A member may have added the tentative definition meanwhile. */
            for (int i = 0; i < g_ngsyms; ++i)
                if (g_gsyms[i].is_common) queue.next[i] = 0;
            if (!ar_enqueue_objects(&queue, 0)) goto no_memory;
            id = queue.first;
            if (!id) break;
        }
        int gi = id - 1;
        bool common = g_gsyms[gi].is_common;
        if (g_gsyms[gi].defined && !(common && queue.optional)) continue;
        const char *name = g_gsyms[gi].name;
        /* A weak reference that a dylib satisfies stays an import. */
        if (queue.optional && !common && !g_gsyms[gi].is_strong_ref &&
            resolve_ext_dylib_raw(map, name, g_gsyms[gi].len, g_gsyms[gi].hash) != -1) continue;
        ArInput *a = table ? ar_slot(table, cap, name, g_gsyms[gi].hash)->input : g_archives;
        const MaMember *m = NULL;
        for (; a; a = a->next) {
            m = ma_archive_lookup(a->index, name);
            if (m && common && !ar_defines_data(m, &g_gsyms[gi])) m = NULL;
            if (m || (table && !common)) break;
        }
        if (!m) continue;
        /* A dynamic library that stands before the archive gives the symbol first. */
        if (!common) {
            int from = ldsym_lookup_hl(name, g_gsyms[gi].len, g_gsyms[gi].hash);
            if (from >= 0 && g_dylibs[from].order < a->order) continue;
        }
        int first = g_nobjs;
        /* Lookup and enumeration borrow the same contiguous member array. */
        ar_extract(a, (size_t)(m - a->members));
        if (g_ar_status) break;
        if (g_nobjs > first && !ar_enqueue_objects(&queue, first)) goto no_memory;
    }
    goto done;

no_memory:
    fprintf(stderr, "rapid-ld: cannot allocate archive work queue\n");
    g_ar_status = 2;
done:
    free(queue.next);
    free(table);
}

/* Categories need not export symbols. Inspect just the section records,
 * using byte copies so unrelated members never require alignment copies. */
static bool ar_objc_sections(MaBytes bytes, const struct mach_header_64 *mh) {
    size_t pos = sizeof(*mh);
    if (mh->sizeofcmds > bytes.size - pos) return false;
    size_t end = pos + mh->sizeofcmds;
    for (uint32_t i = 0; i < mh->ncmds; ++i) {
        struct load_command cmd;
        if (end - pos < sizeof(cmd)) return false;
        memcpy(&cmd, bytes.data + pos, sizeof(cmd));
        if (cmd.cmdsize < sizeof(cmd) || cmd.cmdsize > end - pos) return false;
        if (cmd.cmd == LC_SEGMENT_64) {
            struct segment_command_64 seg;
            if (cmd.cmdsize < sizeof(seg)) return false;
            memcpy(&seg, bytes.data + pos, sizeof(seg));
            if (seg.nsects > (cmd.cmdsize - sizeof(seg)) / sizeof(struct section_64)) return false;
            const uint8_t *base = bytes.data + pos + sizeof(seg);
            for (uint32_t j = 0; j < seg.nsects; ++j) {
                struct section_64 sec;
                memcpy(&sec, base + j * sizeof(sec), sizeof(sec));
                if (!sec.size) continue;
                if (!strncmp(sec.segname, "__OBJC", 16) ||
                    !strncmp(sec.sectname, "__objc_classlist", 16) ||
                    !strncmp(sec.sectname, "__objc_catlist", 16) ||
                    !strncmp(sec.sectname, "__objc_nlclslist", 16) ||
                    !strncmp(sec.sectname, "__objc_nlcatlist", 16)) return true;
            }
        }
        pos += cmd.cmdsize;
    }
    return false;
}

static bool ar_forced(const ArInput *a, size_t index) {
    if (a->flags[index] & AR_LOADED) return false;
    if (a->force_all || (a->flags[index] & AR_OBJC)) return true;
    MaBytes bytes = a->members[index].bytes;
    struct mach_header_64 mh;
    if (bytes.size < sizeof(mh)) return false;
    memcpy(&mh, bytes.data, sizeof(mh));
    return mh.magic == MH_MAGIC_64 && mh.filetype == MH_OBJECT &&
           mh.cputype == CPU_TYPE_ARM64 && ar_objc_sections(bytes, &mh);
}

typedef struct ArBatch {
    const ArInput *archive;
    ParsedInput *items;
    size_t first;
    int count, next;
} ArBatch;

static void ar_parse_worker(int tid, int nthreads, void *ctx) {
    (void)tid;
    (void)nthreads;
    ArBatch *batch = ctx;
    for (;;) {
        int slot = __atomic_fetch_add(&batch->next, 1, __ATOMIC_RELAXED);
        if (slot >= batch->count) break;
        size_t index = batch->first + (size_t)slot;
        ParsedInput *pi = &batch->items[slot];
        if (ar_forced(batch->archive, index))
            ar_parse_member(&batch->archive->members[index], pi);
        else
            pi->path = NULL;
    }
}

static void force_load_archive(ArInput *a, bool objc_load, int threads) {
    if (g_ar_status || (!a->force_all && !objc_load)) return;
    if (!a->force_all) {
        size_t n = ma_archive_symbol_count(a->index);
        for (size_t i = 0; i < n; ++i) {
            size_t member;
            const char *s = ma_archive_symbol(a->index, i, &member);
            if (!strncmp(s, "_OBJC_CLASS_$_", 14) || !strncmp(s, "_OBJC_METACLASS_$_", 18) ||
                !strncmp(s, "_OBJC_CATEGORY_$_", 17)) a->flags[member] |= AR_OBJC;
        }
    }

    /* Bound temporary section and symbol metadata by both member count and
     * input bytes. Oversized members run individually. Workers only parse.
     * Archive precedence, diagnostics and layout follow file order. */
    enum { WINDOW = 512, BYTE_LIMIT = 32 * 1024 * 1024 };
    size_t cap = a->count < WINDOW ? a->count : WINDOW;
    ParsedInput *items = NULL;
    /* Tiny members cost less to parse inline than a worker rendezvous
     * per window. Larger records benefit from parallel validation. */
    if (threads > 1 && cap >= 8 && a->length >= 256 * 1024 &&
        a->length / a->count >= 1024)
        items = malloc(cap * sizeof(*items));
    if (!items) {
        for (size_t i = 0; i < a->count && !g_ar_status; ++i)
            if (ar_forced(a, i)) ar_extract(a, i);
        return;
    }

    for (size_t first = 0; first < a->count && !g_ar_status;) {
        size_t count = 1, bytes = a->members[first].bytes.size;
        while (count < cap && count < a->count - first && bytes < BYTE_LIMIT) {
            size_t next = a->members[first + count].bytes.size;
            if (next > BYTE_LIMIT - bytes) break;
            bytes += next;
            ++count;
        }
        ArBatch batch = {a, items, first, (int)count, 0};
        int workers = threads > MAX_THREADS ? MAX_THREADS : threads;
        if (workers > (int)count) workers = (int)count;
        pool_run(workers, ar_parse_worker, &batch);
        for (size_t i = 0; i < count; ++i)
            if (items[i].path) ar_merge_member(a, first + i, &items[i]);
        first += count;
    }
    free(items);
}

static int data_sec_order(uint32_t flags) {
    uint32_t stype = flags & SECTION_TYPE;
    if (stype == S_THREAD_LOCAL_VARIABLES) return 1;
    if (stype == S_THREAD_LOCAL_REGULAR) return 2;
    if (stype == S_THREAD_LOCAL_ZEROFILL) return 3;
    if (stype == S_ZEROFILL || stype == S_GB_ZEROFILL) return 4;
    return 0;
}

static inline bool is_tlv_template_type(uint32_t flags) {
    uint32_t stype = flags & SECTION_TYPE;
    return stype == S_THREAD_LOCAL_REGULAR || stype == S_THREAD_LOCAL_ZEROFILL;
}

static bool same_file_path(const char *a, const char *b) {
    if (strcmp(a, b) == 0) return true;
    struct stat sa, sb;
    if (stat(a, &sa) == 0 && stat(b, &sb) == 0) {
        return sa.st_dev == sb.st_dev && sa.st_ino == sb.st_ino;
    }
    return false;
}

/* Same name in the same directory. Neither file needs to exist. */
static bool same_entry(const char *a, const char *b) {
    const char *pa = strrchr(a, '/'), *pb = strrchr(b, '/');
    if (strcasecmp(pa ? pa + 1 : a, pb ? pb + 1 : b)) return false;
    char da[4096] = ".", db[4096] = ".";
    size_t na = pa ? (size_t)(pa - a + 1) : 0;
    size_t nb = pb ? (size_t)(pb - b + 1) : 0;
    if (na >= sizeof(da) || nb >= sizeof(db)) return true;
    if (na) { memcpy(da, a, na); da[na] = 0; }
    if (nb) { memcpy(db, b, nb); db[nb] = 0; }
    /* Names that differ only in case are one file on most volumes. */
    return same_file_path(da, db) &&
           (!strcmp(pa ? pa + 1 : a, pb ? pb + 1 : b) || pathconf(da, _PC_CASE_SENSITIVE) != 1);
}

static bool ld_same_output(const char *a, const char *b) {
    return same_file_path(a, b) || same_entry(a, b);
}

/* The output replaces a directory entry and never writes through it. Another
 * hard link or a symlink to an input is safe, unless the input is read by
 * that name. The caller knows that both paths reach the same file. */
static bool output_destroys(const char *out, const char *input) {
    struct stat st;
    if (lstat(out, &st) || (!S_ISLNK(st.st_mode) && st.st_nlink == 1) || same_entry(out, input)) return true;
    char *real = realpath(input, NULL);
    bool same = !real || same_entry(out, real);
    free(real);
    return same;
}

static bool input_identity(const char *path, InputIdentity *id) {
    struct stat st;
    if (stat(path, &st)) return false;
    *id = (InputIdentity){st.st_dev, st.st_ino};
    return true;
}

/* ---------- Fixup Record & Thread-local Buffers ---------- */
typedef struct {
    uint64_t seg_off;
    uint64_t target;
    int32_t addend;
    uint8_t seg;
    uint8_t is_bind;
    uint16_t pad;
} Fixup;

typedef struct {
    Fixup *data;
    int n, cap;
} FixupVec;

static inline void fv_push(FixupVec *v, OutSegId seg, uint64_t seg_off,
                           bool is_bind, uint64_t target, int64_t addend) {
    if (v->n == v->cap) {
        v->cap = v->cap ? v->cap * 2 : 1024;
        v->data = ld_need(realloc(v->data, (size_t)v->cap * sizeof(Fixup)));
    }
    v->data[v->n++] = (Fixup){ seg_off, target, (int32_t)addend, (uint8_t)seg, (uint8_t)(is_bind ? 1 : 0), 0 };
}

static int cmp_fixup_off(const void *a, const void *b) {
    const Fixup *fa = a, *fb = b;
    return fa->seg_off < fb->seg_off ? -1 : (fa->seg_off > fb->seg_off ? 1 : 0);
}

/* ---------- Export Trie Builder (for MH_DYLIB / MH_EXECUTE) ---------- */
typedef struct TrieChunk {
    struct TrieChunk *next;
    size_t used, cap;
    uint8_t data[];
} TrieChunk;

typedef struct {
    TrieChunk *head;
} TrieArena;

static void *trie_arena_alloc(TrieArena *a, size_t size, size_t align) {
    if (a->head) {
        size_t off = align_up(a->head->used, align);
        if (off + size <= a->head->cap) {
            void *p = a->head->data + off;
            a->head->used = off + size;
            return p;
        }
    }
    size_t cap = 64 * 1024;
    if (size + align > cap) cap = size + align;
    TrieChunk *c = ld_need(malloc(sizeof(*c) + cap));
    c->next = a->head;
    c->used = 0;
    c->cap = cap;
    a->head = c;
    size_t off = align_up(0, align);
    c->used = off + size;
    return c->data + off;
}

static void trie_arena_free(TrieArena *a) {
    TrieChunk *c = a->head;
    while (c) {
        TrieChunk *next = c->next;
        free(c);
        c = next;
    }
    a->head = NULL;
}

typedef struct TrieNode {
    struct TrieEdge *edges;
    int nedges, cap_edges;
    bool is_export;
    uint64_t vm_offset;
    uint32_t flags;
    size_t offset;
    size_t size;
} TrieNode;

typedef struct TrieEdge {
    const char *label;
    uint32_t label_len;
    TrieNode *child;
} TrieEdge;

static TrieNode *trie_new_a(TrieArena *a) {
    TrieNode *n = trie_arena_alloc(a, sizeof(TrieNode), _Alignof(TrieNode));
    memset(n, 0, sizeof(*n));
    return n;
}

static void trie_insert_len(TrieArena *a, TrieNode *root, const char *sym, uint32_t len,
                            uint64_t vm_offset, uint32_t flags) {
    TrieNode *cur = root;
    const char *p = sym;
    uint32_t rem = len;
    while (rem > 0) {
        /* Input is sorted lexicographically: check the last edge first (O(1)). */
        int found = -1;
        if (cur->nedges > 0 && (uint8_t)cur->edges[cur->nedges - 1].label[0] == (uint8_t)*p) {
            found = cur->nedges - 1;
        } else {
            for (int i = 0; i < cur->nedges - 1; i++) {
                if (cur->edges[i].label[0] == *p) { found = i; break; }
            }
        }
        if (found < 0) {
            if (cur->nedges == cur->cap_edges) {
                int ncap = cur->cap_edges ? cur->cap_edges * 2 : 4;
                TrieEdge *ne = trie_arena_alloc(a, (size_t)ncap * sizeof(TrieEdge), _Alignof(TrieEdge));
                if (cur->nedges) memcpy(ne, cur->edges, (size_t)cur->nedges * sizeof(TrieEdge));
                cur->edges = ne;
                cur->cap_edges = ncap;
            }
            TrieNode *ch = trie_new_a(a);
            ch->is_export = true;
            ch->vm_offset = vm_offset;
            ch->flags = flags;
            cur->edges[cur->nedges++] = (TrieEdge){ p, rem, ch };
            return;
        }
        TrieEdge *e = &cur->edges[found];
        uint32_t max_c = e->label_len < rem ? e->label_len : rem;
        uint32_t common = 0;
        while (common < max_c && e->label[common] == p[common]) common++;
        if (common == e->label_len) {
            p += common;
            rem -= common;
            cur = e->child;
        } else {
            TrieNode *mid = trie_new_a(a);
            TrieEdge *me = trie_arena_alloc(a, 2 * sizeof(TrieEdge), _Alignof(TrieEdge));
            me[0] = (TrieEdge){ e->label + common, e->label_len - common, e->child };
            mid->edges = me;
            mid->cap_edges = 2;
            mid->nedges = 1;
            e->label_len = common;
            e->child = mid;
            p += common;
            rem -= common;
            cur = mid;
        }
    }
    cur->is_export = true;
    cur->vm_offset = vm_offset;
    cur->flags = flags;
}

typedef struct {
    const char *name;
    uint32_t len;
    int gi;
} ExportKey;

static int cmp_export_key(const void *a, const void *b) {
    const ExportKey *ka = a, *kb = b;
    return strcmp(ka->name, kb->name);
}

static void msd_sort_range(ExportKey *keys, int n, uint32_t depth, ExportKey *scratch, uint8_t *bcache) {
    while (n > 1) {
        if (n <= 48 || depth >= 128) {
            /* Insertion sort for tiny runs, qsort fallback for huge deep runs. */
            if (n <= 48) {
                for (int i = 1; i < n; i++) {
                    ExportKey v = keys[i];
                    int j = i - 1;
                    while (j >= 0) {
                        const char *a = keys[j].name + depth;
                        const char *b = v.name + depth;
                        uint32_t la = keys[j].len > depth ? keys[j].len - depth : 0;
                        uint32_t lb = v.len > depth ? v.len - depth : 0;
                        if (la == 0) break;
                        int c = lb == 0 ? 1 : strcmp(a, b);
                        if (c <= 0) break;
                        keys[j + 1] = keys[j];
                        j--;
                    }
                    keys[j + 1] = v;
                }
            } else {
                qsort(keys, (size_t)n, sizeof(ExportKey), cmp_export_key);
            }
            return;
        }
        /* Skip uniform prefix bytes without clearing or filling a 256-bin histogram. */
        while (depth < 128) {
            uint8_t b0 = depth < keys[0].len ? (uint8_t)keys[0].name[depth] : 0;
            bool same = true;
            for (int i = 1; i < n; i++) {
                uint8_t b = depth < keys[i].len ? (uint8_t)keys[i].name[depth] : 0;
                if (b != b0) { same = false; break; }
            }
            if (!same) break;
            if (b0 == 0) return;
            depth++;
        }
        if (depth >= 128) {
            qsort(keys, (size_t)n, sizeof(ExportKey), cmp_export_key);
            return;
        }
        uint32_t cnt[256] = {0};
        for (int i = 0; i < n; i++) {
            uint8_t b = depth < keys[i].len ? (uint8_t)keys[i].name[depth] : 0;
            bcache[i] = b;
            cnt[b]++;
        }
        uint32_t pos[256], cur[256];
        uint32_t acc = 0;
        for (int b = 0; b < 256; b++) {
            pos[b] = cur[b] = acc;
            acc += cnt[b];
        }
        for (int i = 0; i < n; i++) {
            scratch[cur[bcache[i]]++] = keys[i];
        }
        memcpy(keys, scratch, (size_t)n * sizeof(ExportKey));
        /* Recurse on buckets 1..255 (bucket 0 strings already ended). */
        int largest = -1;
        uint32_t largest_sz = 0;
        for (int b = 1; b < 256; b++) {
            if (cnt[b] > largest_sz) { largest_sz = cnt[b]; largest = b; }
        }
        for (int b = 1; b < 256; b++) {
            if (b == largest || cnt[b] <= 1) continue;
            msd_sort_range(keys + pos[b], (int)cnt[b], depth + 1, scratch + pos[b], bcache + pos[b]);
        }
        if (largest < 0 || largest_sz <= 1) return;
        keys += pos[largest];
        scratch += pos[largest];
        bcache += pos[largest];
        n = (int)largest_sz;
        depth++;
    }
}

typedef struct {
    int lo, n;
    uint32_t depth;
} RadixTask;

typedef struct {
    ExportKey *keys;
    ExportKey *scratch;
    uint8_t *bcache;
    RadixTask *tasks;
    int ntasks;
    int next_task;
} RadixSortCtx;

static void radix_sort_worker(int tid, int nthreads, void *ctx) {
    (void)tid; (void)nthreads;
    RadixSortCtx *rc = (RadixSortCtx *)ctx;
    for (;;) {
        int i = __atomic_fetch_add(&rc->next_task, 1, __ATOMIC_RELAXED);
        if (i >= rc->ntasks) break;
        RadixTask t = rc->tasks[i];
        msd_sort_range(rc->keys + t.lo, t.n, t.depth, rc->scratch + t.lo, rc->bcache + t.lo);
    }
}

static void sort_export_keys(ExportKey *keys, int count, int threads) {
    if (count <= 1) return;
    ExportKey *scratch = ld_need(malloc((size_t)count * sizeof(ExportKey)));
    uint8_t *bcache = ld_need(malloc((size_t)count));
    if (count < 4096 || threads <= 1) {
        msd_sort_range(keys, count, 0, scratch, bcache);
        free(bcache);
        free(scratch);
        return;
    }
    /* Split into enough MSB buckets to saturate all worker threads with zero merge step. */
    RadixTask *tasks = ld_need(malloc((size_t)1024 * sizeof(RadixTask)));
    int ntasks = 1;
    tasks[0] = (RadixTask){ 0, count, 0 };
    int target_tasks = threads * 8;
    int cap_tasks = 1024;
    while (ntasks < target_tasks) {
        int best = -1;
        int best_n = 1024;
        for (int i = 0; i < ntasks; i++) {
            if (tasks[i].n > best_n && tasks[i].depth < 64) {
                best_n = tasks[i].n;
                best = i;
            }
        }
        if (best < 0) break;
        RadixTask cur_t = tasks[best];
        uint32_t depth = cur_t.depth;
        bool all_end = false;
        while (depth < 64) {
            uint8_t b0 = depth < keys[cur_t.lo].len ? (uint8_t)keys[cur_t.lo].name[depth] : 0;
            bool same = true;
            for (int i = cur_t.lo + 1; i < cur_t.lo + cur_t.n; i++) {
                uint8_t b = depth < keys[i].len ? (uint8_t)keys[i].name[depth] : 0;
                if (b != b0) { same = false; break; }
            }
            if (!same) break;
            if (b0 == 0) { all_end = true; break; }
            depth++;
        }
        if (all_end || depth >= 64) {
            tasks[best] = tasks[--ntasks];
            continue;
        }
        uint32_t cnt[256] = {0};
        for (int i = cur_t.lo; i < cur_t.lo + cur_t.n; i++) {
            uint8_t b = depth < keys[i].len ? (uint8_t)keys[i].name[depth] : 0;
            bcache[i] = b;
            cnt[b]++;
        }
        uint32_t pos[256], cur[256];
        uint32_t acc = (uint32_t)cur_t.lo;
        for (int b = 0; b < 256; b++) { pos[b] = cur[b] = acc; acc += cnt[b]; }
        for (int i = cur_t.lo; i < cur_t.lo + cur_t.n; i++) {
            scratch[cur[bcache[i]]++] = keys[i];
        }
        memcpy(keys + cur_t.lo, scratch + cur_t.lo, (size_t)cur_t.n * sizeof(ExportKey));
        /* Replace tasks[best] with the sub-buckets that still need sorting. */
        int added = 0;
        for (int b = 1; b < 256; b++) {
            if (cnt[b] <= 1) continue;
            if (added == 0) {
                tasks[best] = (RadixTask){ (int)pos[b], (int)cnt[b], depth + 1 };
                added = 1;
            } else {
                if (ntasks == cap_tasks) {
                    cap_tasks *= 2;
                    tasks = ld_need(realloc(tasks, (size_t)cap_tasks * sizeof(RadixTask)));
                }
                tasks[ntasks++] = (RadixTask){ (int)pos[b], (int)cnt[b], depth + 1 };
                added++;
            }
        }
        if (added == 0) tasks[best] = tasks[--ntasks];
    }
    if (ntasks > 0) {
        RadixSortCtx ctx = { keys, scratch, bcache, tasks, ntasks, 0 };
        int nt = ntasks < threads ? ntasks : threads;
        pool_run(nt, radix_sort_worker, &ctx);
    }
    free(tasks);
    free(bcache);
    free(scratch);
}

static inline uint32_t fast_lcp(const char *a, const char *b, uint32_t max_l) {
    uint32_t i = 0;
    while (i + 8 <= max_l) {
        uint64_t wa, wb;
        memcpy(&wa, a + i, 8);
        memcpy(&wb, b + i, 8);
        uint64_t diff = wa ^ wb;
        if (diff) return i + (uint32_t)(__builtin_ctzll(diff) >> 3);
        i += 8;
    }
    while (i < max_l && a[i] == b[i]) i++;
    return i;
}

static size_t trie_fixed_size(const TrieNode *n) {
    size_t sz = 0;
    if (n->is_export) {
        size_t ti = uleb128_size(n->flags) + uleb128_size(n->vm_offset);
        sz += uleb128_size(ti) + ti;
    } else {
        sz += 1;
    }
    sz += 1;
    for (int i = 0; i < n->nedges; i++) sz += (size_t)n->edges[i].label_len + 1;
    return sz;
}

typedef struct { TrieNode **nodes; int n, cap; } NodeList;
static void trie_collect(TrieNode *n, NodeList *nl) {
    if (nl->n == nl->cap) {
        nl->cap = nl->cap ? nl->cap * 2 : 128;
        nl->nodes = ld_need(realloc(nl->nodes, (size_t)nl->cap * sizeof(TrieNode *)));
    }
    n->size = trie_fixed_size(n);
    nl->nodes[nl->n++] = n;
    for (int i = 0; i < n->nedges; i++) trie_collect(n->edges[i].child, nl);
}

static inline size_t fast_uleb_size(size_t v) {
    if (v < (1u << 7)) return 1;
    if (v < (1u << 14)) return 2;
    if (v < (1u << 21)) return 3;
    if (v < (1u << 28)) return 4;
    return uleb128_size(v);
}

typedef struct {
    TrieNode **nodes;
    size_t *sizes;
    int n;
    size_t chunk_sum[MAX_THREADS];
    size_t chunk_base[MAX_THREADS];
    int changed;
    uint8_t *buf;
} TrieBuildCtx;

static void trie_size_phase_a(int tid, int nthreads, void *ctx) {
    TrieBuildCtx *tc = (TrieBuildCtx *)ctx;
    int lo = (int)((int64_t)tc->n * tid / nthreads);
    int hi = (int)((int64_t)tc->n * (tid + 1) / nthreads);
    size_t sum = 0;
    for (int i = lo; i < hi; i++) {
        TrieNode *n = tc->nodes[i];
        size_t sz = n->size;
        for (int e = 0; e < n->nedges; e++) sz += fast_uleb_size(n->edges[e].child->offset);
        tc->sizes[i] = sz;
        sum += sz;
    }
    tc->chunk_sum[tid] = sum;
}

static void trie_size_phase_b(int tid, int nthreads, void *ctx) {
    TrieBuildCtx *tc = (TrieBuildCtx *)ctx;
    int lo = (int)((int64_t)tc->n * tid / nthreads);
    int hi = (int)((int64_t)tc->n * (tid + 1) / nthreads);
    size_t off = tc->chunk_base[tid];
    int chg = 0;
    for (int i = lo; i < hi; i++) {
        TrieNode *n = tc->nodes[i];
        if (n->offset != off) { n->offset = off; chg = 1; }
        off += tc->sizes[i];
    }
    if (chg) __atomic_store_n(&tc->changed, 1, __ATOMIC_RELAXED);
}

static void trie_emit_worker(int tid, int nthreads, void *ctx) {
    TrieBuildCtx *tc = (TrieBuildCtx *)ctx;
    int lo = (int)((int64_t)tc->n * tid / nthreads);
    int hi = (int)((int64_t)tc->n * (tid + 1) / nthreads);
    uint8_t *buf = tc->buf;
    for (int i = lo; i < hi; i++) {
        TrieNode *n = tc->nodes[i];
        uint8_t *p = buf + n->offset;
        if (n->is_export) {
            size_t ti = uleb128_size(n->flags) + uleb128_size(n->vm_offset);
            write_uleb128(&p, ti);
            write_uleb128(&p, n->flags);
            write_uleb128(&p, n->vm_offset);
        } else {
            *p++ = 0;
        }
        *p++ = (uint8_t)n->nedges;
        for (int e = 0; e < n->nedges; e++) {
            uint32_t el = n->edges[e].label_len;
            memcpy(p, n->edges[e].label, el);
            p[el] = 0;
            p += el + 1;
            write_uleb128(&p, n->edges[e].child->offset);
        }
    }
}

static uint8_t *build_export_trie(TrieNode *root, size_t *out_size, int hint_nodes, int threads) {
    NodeList nl = {0};
    if (hint_nodes > 0) {
        nl.cap = hint_nodes;
        nl.nodes = ld_need(malloc((size_t)nl.cap * sizeof(TrieNode *)));
    }
    trie_collect(root, &nl);
    /* Seed offsets assuming 3-byte edge uleb128s so sizing converges in ~2 passes instead of 5. */
    size_t est = 0;
    for (int i = 0; i < nl.n; i++) {
        TrieNode *n = nl.nodes[i];
        n->offset = est;
        est += n->size + (size_t)n->nedges * 3;
    }
    size_t total = 0;
    int nt = (nl.n >= 4096 && threads > 1) ? threads : 1;
    if (nt > MAX_THREADS) nt = MAX_THREADS;
    if (nt > 1) {
        size_t *sizes = ld_need(malloc((size_t)nl.n * sizeof(size_t)));
        TrieBuildCtx ctx = {0};
        ctx.nodes = nl.nodes;
        ctx.sizes = sizes;
        ctx.n = nl.n;
        do {
            ctx.changed = 0;
            pool_run(nt, trie_size_phase_a, &ctx);
            size_t acc = 0;
            for (int t = 0; t < nt; t++) {
                ctx.chunk_base[t] = acc;
                acc += ctx.chunk_sum[t];
            }
            total = acc;
            pool_run(nt, trie_size_phase_b, &ctx);
        } while (ctx.changed);
        free(sizes);
        size_t padded = align_up(total ? total : 8, 8);
        uint8_t *buf = ld_need(malloc(padded));
        if (padded > total) memset(buf + total, 0, padded - total);
        ctx.buf = buf;
        pool_run(nt, trie_emit_worker, &ctx);
        free(nl.nodes);
        *out_size = padded;
        return buf;
    }
    bool changed = true;
    while (changed) {
        changed = false;
        size_t off = 0;
        for (int i = 0; i < nl.n; i++) {
            TrieNode *n = nl.nodes[i];
            if (n->offset != off) { n->offset = off; changed = true; }
            size_t sz = n->size;
            for (int e = 0; e < n->nedges; e++) sz += fast_uleb_size(n->edges[e].child->offset);
            off += sz;
        }
        total = off;
    }
    size_t padded = align_up(total ? total : 8, 8);
    uint8_t *buf = ld_need(calloc(1, padded));
    for (int i = 0; i < nl.n; i++) {
        TrieNode *n = nl.nodes[i];
        uint8_t *p = buf + n->offset;
        if (n->is_export) {
            size_t ti = uleb128_size(n->flags) + uleb128_size(n->vm_offset);
            write_uleb128(&p, ti);
            write_uleb128(&p, n->flags);
            write_uleb128(&p, n->vm_offset);
        } else {
            *p++ = 0;
        }
        *p++ = (uint8_t)n->nedges;
        for (int e = 0; e < n->nedges; e++) {
            uint32_t el = n->edges[e].label_len;
            memcpy(p, n->edges[e].label, el);
            p[el] = 0;
            p += el + 1;
            write_uleb128(&p, n->edges[e].child->offset);
        }
    }
    free(nl.nodes);
    *out_size = padded;
    return buf;
}

typedef struct {
    TrieNode *node;
    int lo, hi;
    uint32_t depth;
} TrieSubTask;

typedef struct {
    const ExportKey *keys;
    const TrieSubTask *tasks;
    int ntasks;
    int next_task;
    TrieArena *arenas;
} TrieInsertCtx;

static void trie_insert_range(TrieArena *a, TrieNode *root, const ExportKey *keys, int lo, int hi, uint32_t base_depth) {
    typedef struct { TrieNode *node; uint32_t depth; } TrieFrame;
    TrieFrame tstk[256];
    int top = 0;
    tstk[0] = (TrieFrame){ root, 0 };
    const char *prev = NULL;
    uint32_t prev_len = 0;
    for (int k = lo; k < hi; k++) {
        const ExportKey *ek = &keys[k];
        const GSym *g = &g_gsyms[ek->gi];
        uint32_t eflags = g->is_abs ? EXPORT_SYMBOL_FLAGS_KIND_ABSOLUTE : EXPORT_SYMBOL_FLAGS_KIND_REGULAR;
        if (g->in_sec_idx >= 0 &&
            (g_objs[g->obj_idx].secs[g->in_sec_idx].flags & SECTION_TYPE) == S_THREAD_LOCAL_VARIABLES)
            eflags = EXPORT_SYMBOL_FLAGS_KIND_THREAD_LOCAL;
        if (g->is_weak_def) eflags |= EXPORT_SYMBOL_FLAGS_WEAK_DEFINITION;
        uint64_t eval = g->is_abs ? g->vmaddr : (g->vmaddr - g_base_vm);
        const char *name = ek->name + base_depth;
        uint32_t len = ek->len - base_depth;

        uint32_t lcp = 0;
        if (prev) {
            uint32_t max_l = prev_len < len ? prev_len : len;
            lcp = fast_lcp(prev, name, max_l);
        }
        while (top > 0 && tstk[top].depth > lcp) top--;
        TrieNode *cur = tstk[top].node;
        uint32_t cdepth = tstk[top].depth;
        if (cdepth < lcp && cur->nedges > 0 && top + 2 < 256) {
            TrieEdge *e = &cur->edges[cur->nedges - 1];
            uint32_t split = lcp - cdepth;
            if (split < e->label_len && e->label[0] == name[cdepth]) {
                TrieNode *mid = trie_new_a(a);
                TrieEdge *me = trie_arena_alloc(a, 2 * sizeof(TrieEdge), _Alignof(TrieEdge));
                me[0] = (TrieEdge){ e->label + split, e->label_len - split, e->child };
                mid->edges = me;
                mid->cap_edges = 2;
                mid->nedges = 1;
                e->label_len = split;
                e->child = mid;
                tstk[++top] = (TrieFrame){ mid, lcp };
                cur = mid;
                cdepth = lcp;
            } else if (split == e->label_len && e->label[0] == name[cdepth]) {
                tstk[++top] = (TrieFrame){ e->child, lcp };
                cur = e->child;
                cdepth = lcp;
            }
        }
        if (cdepth == lcp && len > lcp && top + 1 < 256) {
            if (cur->nedges == cur->cap_edges) {
                int ncap = cur->cap_edges ? cur->cap_edges * 2 : 4;
                TrieEdge *ne = trie_arena_alloc(a, (size_t)ncap * sizeof(TrieEdge), _Alignof(TrieEdge));
                if (cur->nedges) memcpy(ne, cur->edges, (size_t)cur->nedges * sizeof(TrieEdge));
                cur->edges = ne;
                cur->cap_edges = ncap;
            }
            TrieNode *ch = trie_new_a(a);
            ch->is_export = true;
            ch->vm_offset = eval;
            ch->flags = eflags;
            cur->edges[cur->nedges++] = (TrieEdge){ name + lcp, len - lcp, ch };
        } else {
            trie_insert_len(a, root, name, len, eval, eflags);
            top = 0;
        }
        prev = name;
        prev_len = len;
    }
}

static void trie_insert_worker(int tid, int nthreads, void *ctx) {
    (void)nthreads;
    TrieInsertCtx *ic = (TrieInsertCtx *)ctx;
    TrieArena *a = &ic->arenas[tid];
    for (;;) {
        int i = __atomic_fetch_add(&ic->next_task, 1, __ATOMIC_RELAXED);
        if (i >= ic->ntasks) break;
        const TrieSubTask *t = &ic->tasks[i];
        trie_insert_range(a, t->node, ic->keys, t->lo, t->hi, t->depth);
    }
}

/* ---------- Relocation Helpers ---------- */
static inline uint64_t resolve_in_sym_vm(const InObj *obj, uint32_t symnum, bool is_extern,
                                         uint64_t raw_val, int *out_gi, bool *out_undef) {
    *out_gi = -1;
    *out_undef = false;
    if (is_extern) {
        int gi = obj->sym_to_gsym[symnum];
        if (gi >= 0) {
            *out_gi = gi;
            if (g_gsyms[gi].defined) return g_gsyms[gi].vmaddr;
            *out_undef = true;
            return 0;
        }
        const struct nlist_64 *nl = &obj->syms[symnum];
        if ((nl->n_type & N_TYPE) == N_SECT && nl->n_sect >= 1 && nl->n_sect <= obj->nsecs) {
            const InSec *is = &obj->secs[nl->n_sect - 1];
            if (is->out_sec_idx >= 0) {
                return g_osecs[is->out_sec_idx].vmaddr + is->out_off + (nl->n_value - is->orig_addr);
            }
        }
        return 0;
    } else {
        if (symnum >= 1 && symnum <= (uint32_t)obj->nsecs) {
            const InSec *is = &obj->secs[symnum - 1];
            if (is->out_sec_idx >= 0) {
                return g_osecs[is->out_sec_idx].vmaddr + is->out_off + (raw_val - is->orig_addr);
            }
        }
        return 0;
    }
}

typedef struct {
    uint64_t vmaddr;
    int64_t addend;
    int gi, si;
    bool undef;
} BranchTarget;

/* Keep the target relative to its global symbol or input section. Islands
 * can move both the source and destination after this displacement is read. */
static inline bool branch_target(const InObj *obj, const InSec *source,
                                 const struct relocation_info *r, int64_t addend,
                                 uint64_t stubs_vm, BranchTarget *out) {
    /* Symbol records take their addend from a preceding ADDEND. Only a
     * section-ordinal relocation embeds the original PC displacement. */
    uint32_t sym = r->r_symbolnum;
    int gi = r->r_extern ? obj->sym_to_gsym[sym] : -1;
    int si = -1;
    bool undef = false;
    uint64_t base;
    if (gi >= 0) {
        const GSym *g = &g_gsyms[gi];
        undef = !g->defined;
        if (undef && g->stub_slot < 0) return false;
        base = undef ? stubs_vm + (uint64_t)g->stub_slot * 12 : g->vmaddr;
    } else {
        uint64_t offset;
        if (r->r_extern) {
            const struct nlist_64 *nl = &obj->syms[sym];
            if ((nl->n_type & N_TYPE) != N_SECT || !nl->n_sect || nl->n_sect > obj->nsecs)
                return false;
            si = (int)nl->n_sect - 1;
            offset = nl->n_value - obj->secs[si].orig_addr;
        } else {
            if (!sym || sym > (uint32_t)obj->nsecs) return false;
            si = (int)sym - 1;
            uint32_t insn;
            memcpy(&insn, source->base + source->fileoff + (size_t)r->r_address, sizeof(insn));
            uint32_t imm = insn & 0x03ffffffu;
            int64_t disp = ((int64_t)(imm ^ 0x02000000u) - 0x02000000) * 4;
            /* A zero placeholder refers to the start of the target section. */
            offset = imm ? source->orig_addr + (uint32_t)r->r_address +
                           (uint64_t)disp - obj->secs[si].orig_addr : 0;
        }
        const InSec *target = &obj->secs[si];
        offset += (uint64_t)addend;
        if (target->out_sec_idx < 0 || offset > target->size) return false;
        base = g_osecs[target->out_sec_idx].vmaddr + target->out_off;
        addend = (int64_t)offset;
    }
    uint64_t vm = base + (uint64_t)addend;
    if (vm > INT64_MAX || (vm & 3)) return false;
    *out = (BranchTarget){vm, addend, gi, si, undef};
    return true;
}

static void emit_stub(uint32_t *out, uint64_t stub_vm, uint64_t got_vm) {
    int64_t pd = (int64_t)(got_vm >> 12) - (int64_t)(stub_vm >> 12);
    uint32_t immlo = (uint32_t)(pd & 3), immhi = (uint32_t)((pd >> 2) & 0x7FFFF);
    out[0] = 0x90000010u | (immlo << 29) | (immhi << 5);
    out[1] = 0xF9400210u | ((uint32_t)((got_vm & 0xFFF) >> 3) << 10);
    out[2] = 0xD61F0200u;
}

static bool emit_branch_island(uint32_t *out, uint64_t island_vm, uint64_t target_vm) {
    int64_t pd = (int64_t)(target_vm >> 12) - (int64_t)(island_vm >> 12);
    if (pd < -(1LL << 20) || pd >= (1LL << 20)) return false;
    uint32_t immlo = (uint32_t)(pd & 3), immhi = (uint32_t)((pd >> 2) & 0x7FFFF);
    out[0] = 0x90000010u | (immlo << 29) | (immhi << 5);                  /* adrp x16, target@PAGE */
    out[1] = 0x91000210u | ((uint32_t)(target_vm & 0xFFF) << 10);         /* add  x16, x16, target@PAGEOFF */
    out[2] = 0xD61F0200u;                                                 /* br   x16 */
    return true;
}

typedef enum {
    ISL_TGT_GSYM = 0,
    ISL_TGT_LOCAL_SEC = 1,
} IslandTargetKind;

typedef struct {
    int bank_idx;
    size_t bank_slot; /* 0..bank->n_islands-1 */
    uint8_t kind;
    bool is_undef;
    int target_gi;
    int target_oi;
    int target_si;
    int64_t addend;
    uint64_t island_vm;
    int next_same_target; /* intrusive chain for O(1) target reuse */
} BranchIsland;

typedef struct {
    int osidx;
    int anchor_pos;   /* index into sorted InSec array for osidx */
    bool is_before;   /* true = BEFORE anchor, false = AFTER anchor */
    uint64_t out_off;
    uint64_t vmaddr;
    int *island_idxs;
    int n_islands, cap_islands;
} BranchIslandBank;

typedef struct {
    uint32_t oi, si, ri;
    int island_idx;
    uint64_t island_vm;
} IslandRedir;

typedef struct {
    IslandRedir *slots;
    size_t cap;
    size_t count;
} IslandRedirHT;

static inline uint64_t mix_key(uint64_t x) {
    x *= 0x9e3779b97f4a7c15ULL;
    x ^= x >> 30; x *= 0xbf58476d1ce4e5b9ULL;
    x ^= x >> 27; x *= 0x94d049bb133111ebULL;
    return x ^ (x >> 31);
}

static inline uint64_t redir_key_hash(uint32_t oi, uint32_t si, uint32_t ri) {
    return mix_key(((uint64_t)oi << 32) ^ ((uint64_t)si << 16) ^ (uint64_t)ri);
}

static void redir_ht_set(IslandRedirHT *ht, uint32_t oi, uint32_t si, uint32_t ri, int island_idx) {
    if (!ht->cap || (ht->count + 1) * 2 > ht->cap) {
        size_t ncap = ht->cap ? ht->cap * 2 : 128;
        IslandRedir *ns = ld_need(malloc(ncap * sizeof(IslandRedir)));
        for (size_t i = 0; i < ncap; i++) ns[i].island_idx = -1;
        size_t nmask = ncap - 1;
        for (size_t i = 0; i < ht->cap; i++) {
            if (ht->slots[i].island_idx < 0) continue;
            size_t p = (size_t)redir_key_hash(ht->slots[i].oi, ht->slots[i].si, ht->slots[i].ri) & nmask;
            while (ns[p].island_idx >= 0) p = (p + 1) & nmask;
            ns[p] = ht->slots[i];
        }
        free(ht->slots);
        ht->slots = ns;
        ht->cap = ncap;
    }
    size_t mask = ht->cap - 1;
    size_t p = (size_t)redir_key_hash(oi, si, ri) & mask;
    while (ht->slots[p].island_idx >= 0) {
        if (ht->slots[p].oi == oi && ht->slots[p].si == si && ht->slots[p].ri == ri) {
            ht->slots[p].island_idx = island_idx;
            return;
        }
        p = (p + 1) & mask;
    }
    ht->slots[p] = (IslandRedir){ oi, si, ri, island_idx, 0 };
    ht->count++;
}

static const IslandRedir *redir_ht_lookup(const IslandRedirHT *ht, uint32_t oi, uint32_t si, uint32_t ri) {
    if (!ht || !ht->cap || ht->count == 0) return NULL;
    size_t mask = ht->cap - 1;
    size_t p = (size_t)redir_key_hash(oi, si, ri) & mask;
    while (ht->slots[p].island_idx >= 0) {
        if (ht->slots[p].oi == oi && ht->slots[p].si == si && ht->slots[p].ri == ri) {
            return &ht->slots[p];
        }
        p = (p + 1) & mask;
    }
    return NULL;
}

typedef struct {
    int oi, si;
    size_t orig_out_off;
} TextInSecRef;

static int cmp_text_insec_ref(const void *a, const void *b) {
    const TextInSecRef *x = (const TextInSecRef *)a;
    const TextInSecRef *y = (const TextInSecRef *)b;
    if (x->orig_out_off != y->orig_out_off) return x->orig_out_off < y->orig_out_off ? -1 : 1;
    if (x->oi != y->oi) return x->oi < y->oi ? -1 : 1;
    return x->si < y->si ? -1 : (x->si > y->si ? 1 : 0);
}

static inline void patch_adrp(uint32_t *insn, uint64_t patch_vm, uint64_t target_vm) {
    int64_t pd = (int64_t)(target_vm >> 12) - (int64_t)(patch_vm >> 12);
    if (pd < -(1LL << 20) || pd >= 1LL << 20)
        ld_fatal(EXIT_UNSUPPORTED, "UNSUPPORTED: page-relative target beyond +/-4 GiB");
    uint32_t immlo = (uint32_t)(pd & 3), immhi = (uint32_t)((pd >> 2) & 0x7FFFF);
    *insn = (*insn & 0x9F00001Fu) | (immlo << 29) | (immhi << 5);
}

static inline void patch_pageoff12(uint32_t *insn, uint64_t target_vm) {
    uint32_t op = *insn;
    uint32_t off12 = (uint32_t)(target_vm & 0xFFF);
    uint32_t shift = 0;
    if ((op & 0x3B000000u) == 0x39000000u) {
        uint32_t size = (op >> 30) & 3;
        bool is_vec = ((op >> 26) & 1) != 0;
        if (is_vec && size == 0 && ((op >> 23) & 1) != 0) shift = 4;
        else shift = size;
    }
    uint32_t imm12 = (off12 >> shift) & 0xFFF;
    *insn = (op & 0xFFC003FFu) | (imm12 << 10);
}

/* Relax ldr xD, [xN, #off] -> add xD, xN, #off12 for locally defined TLVP loads. */
static inline void patch_tlvp_pageoff12_local(uint32_t *insn, uint64_t target_vm) {
    uint32_t op = *insn;
    if ((op & 0xFFC00000u) == 0xF9400000u) {
        uint32_t off12 = (uint32_t)(target_vm & 0xFFF);
        uint32_t rn_rd = op & 0x000003FFu;
        *insn = 0x91000000u | (off12 << 10) | rn_rd;
    } else {
        patch_pageoff12(insn, target_vm);
    }
}

/* ---------- Parallel Relocation Scan Context ---------- */
#define REF_ANY       (1u << 0)
#define REF_BRANCH26  (1u << 1)
#define REF_GOT       (1u << 2)
#define REF_GOT_LOCAL (1u << 3)
#define REF_OBJC_STUB (1u << 4)
#define REF_WEAK      (1u << 5)
#define REF_STRONG    (1u << 6)

typedef struct {
    uint8_t *gsym_flags;
    int next_oi;
    int err_oi;
    int err_code;
    char err_msg[256];
} SymScanCtx;

static void sym_scan_worker(int tid, int nthreads, void *ctx) {
    (void)tid;
    SymScanCtx *sc = (SymScanCtx *)ctx;
    int batch = g_nobjs < nthreads * 16 ? 1 : 8;
    for (;;) {
        int start = __atomic_fetch_add(&sc->next_oi, batch, __ATOMIC_RELAXED);
        if (start >= g_nobjs) break;
        int end = start + batch;
        if (end > g_nobjs) end = g_nobjs;
        for (int oi = start; oi < end; oi++) {
            InObj *obj = &g_objs[oi];
            for (int si = 0; si < obj->nsecs; si++) {
                const InSec *is = &obj->secs[si];
                if (is->out_sec_idx < 0 || is->nreloc == 0) continue;
                const struct relocation_info *rels = is->rels;
                for (uint32_t ri = 0; ri < is->nreloc; ri++) {
                    const struct relocation_info *r = &rels[ri];
                    uint32_t rt = r->r_type;
                    if (rt == ARM64_RELOC_ADDEND) continue;
                    if (!r->r_extern) continue;
                    int gi = obj->sym_to_gsym[r->r_symbolnum];
                    bool is_got = (rt == ARM64_RELOC_GOT_LOAD_PAGE21 ||
                                   rt == ARM64_RELOC_GOT_LOAD_PAGEOFF12 ||
                                   rt == ARM64_RELOC_POINTER_TO_GOT);
                    bool is_tlvp = (rt == ARM64_RELOC_TLVP_LOAD_PAGE21 ||
                                    rt == ARM64_RELOC_TLVP_LOAD_PAGEOFF12);
                    if (gi >= 0 && !g_gsyms[gi].defined) {
                        uint8_t bits = REF_ANY;
                        if (g_gsyms[gi].is_weak_ref && g_gsyms[gi].is_strong_ref)
                            bits |= (obj->syms[r->r_symbolnum].n_desc & N_WEAK_REF) ? REF_WEAK : REF_STRONG;
                        if (rt == ARM64_RELOC_BRANCH26) bits |= REF_BRANCH26;
                        if (is_got || is_tlvp) bits |= REF_GOT;
                        if (g_gsyms[gi].len > 14 && memcmp(g_gsyms[gi].name, "_objc_msgSend$", 14) == 0) {
                            bits |= REF_OBJC_STUB;
                        }
                        if ((__atomic_load_n(&sc->gsym_flags[gi], __ATOMIC_RELAXED) & bits) != bits) {
                            __atomic_fetch_or(&sc->gsym_flags[gi], bits, __ATOMIC_RELAXED);
                        }
                    } else if (is_got) {
                        if (gi >= 0) {
                            if ((__atomic_load_n(&sc->gsym_flags[gi], __ATOMIC_RELAXED) & REF_GOT_LOCAL) == 0) {
                                __atomic_fetch_or(&sc->gsym_flags[gi], REF_GOT_LOCAL, __ATOMIC_RELAXED);
                            }
                        } else if (obj->sym_to_lgot[r->r_symbolnum] == -1) {
                            obj->sym_to_lgot[r->r_symbolnum] = -2;
                            if (obj->nlgots == obj->cap_lgots) {
                                obj->cap_lgots = obj->cap_lgots ? obj->cap_lgots * 2 : 16;
                                obj->lgots = ld_need(realloc(obj->lgots, (size_t)obj->cap_lgots * sizeof(ObjLocalGot)));
                            }
                            obj->lgots[obj->nlgots++] = (ObjLocalGot){ r->r_symbolnum, -1 };
                        }
                    }
                }
            }
        }
    }
}

/* ---------- Parallel RSM2 Lookup Context ---------- */
typedef struct {
    const SdkSymMap *symmap;
    const uint8_t *gsym_flags;
    int *raw_didx;
    const int *indices;
    int count;
    int next;
} RsmLookupCtx;

static void rsm_lookup_worker(int tid, int nthreads, void *ctx) {
    (void)tid; (void)nthreads;
    RsmLookupCtx *rc = (RsmLookupCtx *)ctx;
    for (;;) {
        int start = __atomic_fetch_add(&rc->next, 128, __ATOMIC_RELAXED);
        if (start >= rc->count) break;
        int end = start + 128;
        if (end > rc->count) end = rc->count;
        for (int fi = start; fi < end; ++fi) {
            int gi = rc->indices[fi];
            uint8_t fl = rc->gsym_flags[gi];
            if (!(fl & REF_ANY) || (fl & REF_OBJC_STUB) || g_gsyms[gi].defined) continue;
            rc->raw_didx[fi] = resolve_ext_dylib_raw(rc->symmap, g_gsyms[gi].name, g_gsyms[gi].len, g_gsyms[gi].hash);
        }
    }
}

/* ---------- Parallel Copy + Reloc Context ---------- */
typedef struct {
    bool is_dylib;
    uint64_t stubs_base_vm;
    uint64_t got_base_vm;
    uint64_t tlv_base_vm;
    uint64_t seg_fileoff[OSEG_COUNT];
    const IslandRedirHT *island_redirs;
    FixupVec *tfix;
    int next_oi;
    int err_oi;
    int err_code;
    char err_msg[256];
} CopyRelocCtx;

static void __attribute__((format(printf, 4, 5)))
set_cr_err(CopyRelocCtx *cc, int oi, int code, const char *fmt, ...) {
    static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
    pthread_mutex_lock(&lock);
    if (cc->err_oi < 0 || oi < cc->err_oi) {
        cc->err_oi = oi;
        cc->err_code = code;
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(cc->err_msg, sizeof(cc->err_msg), fmt, ap);
        va_end(ap);
    }
    pthread_mutex_unlock(&lock);
}

static void copy_reloc_worker(int tid, int nthreads, void *ctx) {
    CopyRelocCtx *cc = (CopyRelocCtx *)ctx;
    int batch = g_nobjs < nthreads * 16 ? 1 : 4;
    FixupVec *fv = &cc->tfix[tid];
    bool is_dylib = cc->is_dylib;
    uint64_t base_sub = is_dylib ? g_base_vm : 0;
    uint64_t stubs_base_vm = cc->stubs_base_vm;
    uint64_t got_base_vm = cc->got_base_vm;

    for (;;) {
        int start = __atomic_fetch_add(&cc->next_oi, batch, __ATOMIC_RELAXED);
        if (start >= g_nobjs) break;
        int end = start + batch;
        if (end > g_nobjs) end = g_nobjs;
        for (int oi = start; oi < end; oi++) {
            InObj *obj = &g_objs[oi];
            for (int si = 0; si < obj->nsecs; si++) {
                const InSec *is = &obj->secs[si];
                if (is->out_sec_idx < 0) continue;
                OutSec *os = &g_osecs[is->out_sec_idx];
                if (os->is_zerofill) continue;
                if (os->is_imageinfo) continue;

                if (is->size > 0 && !is->is_zerofill) {
                    memcpy(os->data + is->out_off, is->base + is->fileoff, (size_t)is->size);
                }

                if (is->nreloc == 0) continue;
                const struct relocation_info *rels = is->rels;
                uint8_t *sec_dst = os->data + is->out_off;
                uint64_t sec_vm = os->vmaddr + is->out_off;
                uint64_t sec_foff = os->fileoff + is->out_off;
                uint64_t seg_foff = cc->seg_fileoff[os->seg];
                int64_t pending_addend = 0;

                for (uint32_t ri = 0; ri < is->nreloc; ri++) {
                    const struct relocation_info *r = &rels[ri];
                    uint32_t rt = r->r_type;
                    if (rt == ARM64_RELOC_ADDEND) {
                        int32_t s = (int32_t)(r->r_symbolnum & 0xFFFFFFu);
                        if (s & 0x800000) s = (int32_t)((uint32_t)s | 0xFF000000u);
                        pending_addend = s;
                        continue;
                    }
                    int64_t addend = pending_addend;
                    pending_addend = 0;

                    size_t rel_off = (size_t)r->r_address;
                    uint8_t *pp = sec_dst + rel_off;
                    uint64_t patch_vm = sec_vm + rel_off;

                    if (rt == ARM64_RELOC_SUBTRACTOR) {
                        if (ri + 1 >= is->nreloc || rels[ri + 1].r_type != ARM64_RELOC_UNSIGNED) {
                            set_cr_err(cc, oi, EXIT_UNSUPPORTED,
                                       "UNSUPPORTED: SUBTRACTOR not followed by UNSIGNED in %s", obj->name);
                            return;
                        }
                        const struct relocation_info *ra = &rels[++ri];
                        int ga = -1, gb = -1;
                        bool ua = false, ub = false;
                        uint64_t va = resolve_in_sym_vm(obj, ra->r_symbolnum, ra->r_extern, 0, &ga, &ua);
                        uint64_t vb = resolve_in_sym_vm(obj, r->r_symbolnum, r->r_extern, 0, &gb, &ub);
                        if (ua || ub) {
                            set_cr_err(cc, oi, EXIT_UNSUPPORTED,
                                       "UNSUPPORTED: SUBTRACTOR against undefined symbol in %s", obj->name);
                            return;
                        }
                        if (r->r_length == 2) {
                            int32_t cur_v; memcpy(&cur_v, pp, 4);
                            uint32_t nv = (uint32_t)(va - vb + (uint64_t)cur_v + (uint64_t)addend);
                            memcpy(pp, &nv, 4);
                        } else if (r->r_length == 3) {
                            int64_t cur_v; memcpy(&cur_v, pp, 8);
                            uint64_t nv = va - vb + (uint64_t)cur_v + (uint64_t)addend;
                            memcpy(pp, &nv, 8);
                        } else {
                            set_cr_err(cc, oi, EXIT_UNSUPPORTED,
                                       "UNSUPPORTED: SUBTRACTOR len=%d in %s", (int)r->r_length, obj->name);
                            return;
                        }
                        continue;
                    }

                    if (rt == ARM64_RELOC_BRANCH26) {
                        uint64_t tvm = 0;
                        if (cc->island_redirs && cc->island_redirs->count > 0) {
                            const IslandRedir *red = redir_ht_lookup(cc->island_redirs, (uint32_t)oi, (uint32_t)si, ri);
                            if (red) tvm = red->island_vm;
                        }
                        if (tvm == 0) {
                            BranchTarget target;
                            if (!branch_target(obj, is, r, addend, stubs_base_vm, &target)) {
                                set_cr_err(cc, oi, EXIT_UNSUPPORTED,
                                           "UNSUPPORTED: invalid BRANCH26 target in %s", obj->name);
                                return;
                            }
                            tvm = target.vmaddr;
                        }
                        int64_t diff = (int64_t)tvm - (int64_t)patch_vm;
                        if (diff < -(1LL << 27) || diff > ((1LL << 27) - 4)) {
                            set_cr_err(cc, oi, EXIT_UNSUPPORTED,
                                       "UNSUPPORTED: BRANCH26 out of range (%lld) in %s",
                                       (long long)diff, obj->name);
                            return;
                        }
                        uint32_t insn; memcpy(&insn, pp, 4);
                        insn = (insn & 0xFC000000u) | ((uint32_t)(diff / 4) & 0x03FFFFFFu);
                        memcpy(pp, &insn, 4);
                    } else if (rt == ARM64_RELOC_TLVP_LOAD_PAGE21 || rt == ARM64_RELOC_TLVP_LOAD_PAGEOFF12) {
                        int gi = -1; bool undef = false;
                        uint64_t tvm = resolve_in_sym_vm(obj, r->r_symbolnum, r->r_extern, 0, &gi, &undef);
                        uint32_t insn; memcpy(&insn, pp, 4);
                        if (undef) {
                            int slot = (gi >= 0) ? g_gsyms[gi].got_slot : -1;
                            if (slot < 0) {
                                set_cr_err(cc, oi, 1, "rapid-ld: missing GOT slot for extern TLV %s in %s",
                                           gi >= 0 ? g_gsyms[gi].name : "?", obj->name);
                                return;
                            }
                            uint64_t gvm = got_base_vm + (uint64_t)slot * 8;
                            if (rt == ARM64_RELOC_TLVP_LOAD_PAGE21) patch_adrp(&insn, patch_vm, gvm);
                            else patch_pageoff12(&insn, gvm);
                        } else {
                            uint64_t dest = tvm + (uint64_t)addend;
                            if (rt == ARM64_RELOC_TLVP_LOAD_PAGE21) patch_adrp(&insn, patch_vm, dest);
                            else patch_tlvp_pageoff12_local(&insn, dest);
                        }
                        memcpy(pp, &insn, 4);
                    } else if (rt == ARM64_RELOC_PAGE21) {
                        int gi = -1; bool undef = false;
                        uint64_t tvm = resolve_in_sym_vm(obj, r->r_symbolnum, r->r_extern, 0, &gi, &undef);
                        if (undef) {
                            set_cr_err(cc, oi, 1, "rapid-ld: PAGE21 to undefined symbol %s in %s",
                                       gi >= 0 ? g_gsyms[gi].name : "?", obj->name);
                            return;
                        }
                        uint32_t insn; memcpy(&insn, pp, 4);
                        patch_adrp(&insn, patch_vm, tvm + (uint64_t)addend);
                        memcpy(pp, &insn, 4);
                    } else if (rt == ARM64_RELOC_PAGEOFF12) {
                        int gi = -1; bool undef = false;
                        uint64_t tvm = resolve_in_sym_vm(obj, r->r_symbolnum, r->r_extern, 0, &gi, &undef);
                        if (undef) {
                            set_cr_err(cc, oi, 1, "rapid-ld: PAGEOFF12 to undefined symbol %s in %s",
                                       gi >= 0 ? g_gsyms[gi].name : "?", obj->name);
                            return;
                        }
                        uint32_t insn; memcpy(&insn, pp, 4);
                        patch_pageoff12(&insn, tvm + (uint64_t)addend);
                        memcpy(pp, &insn, 4);
                    } else if (rt == ARM64_RELOC_GOT_LOAD_PAGE21 ||
                               rt == ARM64_RELOC_GOT_LOAD_PAGEOFF12 ||
                               rt == ARM64_RELOC_POINTER_TO_GOT) {
                        if (!r->r_extern) {
                            set_cr_err(cc, oi, EXIT_UNSUPPORTED,
                                       "UNSUPPORTED: non-extern GOT reloc type=%u in %s", rt, obj->name);
                            return;
                        }
                        int gi = obj->sym_to_gsym[r->r_symbolnum];
                        int slot = (gi >= 0) ? g_gsyms[gi].got_slot : obj->sym_to_lgot[r->r_symbolnum];
                        if (slot < 0) {
                            set_cr_err(cc, oi, 1, "rapid-ld: missing GOT slot in %s", obj->name);
                            return;
                        }
                        uint64_t gvm = got_base_vm + (uint64_t)slot * 8;
                        if (rt == ARM64_RELOC_GOT_LOAD_PAGE21) {
                            uint32_t insn; memcpy(&insn, pp, 4);
                            patch_adrp(&insn, patch_vm, gvm);
                            memcpy(pp, &insn, 4);
                        } else if (rt == ARM64_RELOC_GOT_LOAD_PAGEOFF12) {
                            uint32_t insn; memcpy(&insn, pp, 4);
                            patch_pageoff12(&insn, gvm);
                            memcpy(pp, &insn, 4);
                        } else if (r->r_pcrel && r->r_length == 2) {
                            int32_t nv = (int32_t)((int64_t)gvm - (int64_t)patch_vm + addend);
                            memcpy(pp, &nv, 4);
                        } else if (!r->r_pcrel && r->r_length == 3) {
                            uint64_t abs_foff = sec_foff + rel_off;
                            uint64_t seg_off = abs_foff - seg_foff;
                            if ((seg_off & 3) != 0) {
                                set_cr_err(cc, oi, EXIT_UNSUPPORTED,
                                           "UNSUPPORTED: unaligned chained fixup at seg=%d off=0x%llx",
                                           (int)os->seg, (unsigned long long)seg_off);
                                return;
                            }
                            fv_push(fv, os->seg, seg_off, false,
                                    (gvm + (uint64_t)addend) - base_sub, 0);
                        } else {
                            set_cr_err(cc, oi, EXIT_UNSUPPORTED,
                                       "UNSUPPORTED: POINTER_TO_GOT pcrel=%d len=%d in %s",
                                       (int)r->r_pcrel, (int)r->r_length, obj->name);
                            return;
                        }
                    } else if (rt == ARM64_RELOC_UNSIGNED) {
                        if (r->r_length == 2) {
                            /* 32-bit unsigned value (allowed for absolute symbols). */
                            if (r->r_extern) {
                                int gi = -1; bool undef = false;
                                uint64_t tvm = resolve_in_sym_vm(obj, r->r_symbolnum, true, 0, &gi, &undef);
                                if (!undef && gi >= 0 && g_gsyms[gi].is_abs) {
                                    uint32_t raw32; memcpy(&raw32, pp, 4);
                                    uint32_t nv = (uint32_t)(tvm + (uint64_t)raw32 + (uint64_t)addend);
                                    memcpy(pp, &nv, 4);
                                    continue;
                                }
                            }
                            set_cr_err(cc, oi, EXIT_UNSUPPORTED,
                                       "UNSUPPORTED: UNSIGNED len=%d in %s", (int)r->r_length, obj->name);
                            return;
                        }
                        if (r->r_length != 3) {
                            set_cr_err(cc, oi, EXIT_UNSUPPORTED,
                                       "UNSUPPORTED: UNSIGNED len=%d in %s", (int)r->r_length, obj->name);
                            return;
                        }
                        uint64_t raw_v; memcpy(&raw_v, pp, 8);
                        uint64_t abs_foff = sec_foff + rel_off;
                        uint64_t seg_off = abs_foff - seg_foff;
                        if ((seg_off & 3) != 0) {
                            set_cr_err(cc, oi, EXIT_UNSUPPORTED,
                                       "UNSUPPORTED: unaligned chained fixup at seg=%d off=0x%llx",
                                       (int)os->seg, (unsigned long long)seg_off);
                            return;
                        }
                        if (r->r_extern) {
                            int gi = -1; bool undef = false;
                            uint64_t tvm = resolve_in_sym_vm(obj, r->r_symbolnum, true, 0, &gi, &undef);
                            if (undef) {
                                int64_t full_add = (int64_t)(raw_v + (uint64_t)addend);
                                if (full_add < INT32_MIN || full_add > INT32_MAX) {
                                    set_cr_err(cc, oi, EXIT_UNSUPPORTED,
                                               "UNSUPPORTED: bind addend overflow (%lld) in %s",
                                               (long long)full_add, obj->name);
                                    return;
                                }
                                fv_push(fv, os->seg, seg_off, true,
                                        (uint64_t)g_gsyms[gi].import_idx, full_add);
                            } else if (gi >= 0 && g_gsyms[gi].is_abs) {
                                uint64_t val = tvm + raw_v + (uint64_t)addend;
                                memcpy(pp, &val, 8);
                            } else {
                                bool is_tlv_init_ref = false;
                                if ((os->flags & SECTION_TYPE) == S_THREAD_LOCAL_VARIABLES) {
                                    if (gi >= 0 && g_gsyms[gi].obj_idx >= 0 && g_gsyms[gi].in_sec_idx >= 0) {
                                        is_tlv_init_ref = is_tlv_template_type(
                                            g_objs[g_gsyms[gi].obj_idx].secs[g_gsyms[gi].in_sec_idx].flags);
                                    } else if (r->r_symbolnum < obj->nsyms) {
                                        const struct nlist_64 *nl = &obj->syms[r->r_symbolnum];
                                        if ((nl->n_type & N_TYPE) == N_SECT &&
                                            nl->n_sect >= 1 && nl->n_sect <= obj->nsecs) {
                                            is_tlv_init_ref = is_tlv_template_type(obj->secs[nl->n_sect - 1].flags);
                                        }
                                    }
                                }
                                if (is_tlv_init_ref) {
                                    uint64_t tlv_off = (tvm + raw_v + (uint64_t)addend) - cc->tlv_base_vm;
                                    memcpy(pp, &tlv_off, 8);
                                } else {
                                    fv_push(fv, os->seg, seg_off, false,
                                            (tvm + raw_v + (uint64_t)addend) - base_sub, 0);
                                }
                            }
                        } else {
                            int dummy_gi = -1; bool dummy_u = false;
                            uint64_t tvm = resolve_in_sym_vm(obj, r->r_symbolnum, false, raw_v, &dummy_gi, &dummy_u);
                            if ((os->flags & SECTION_TYPE) == S_THREAD_LOCAL_VARIABLES &&
                                r->r_symbolnum >= 1 && r->r_symbolnum <= (uint32_t)obj->nsecs &&
                                is_tlv_template_type(obj->secs[r->r_symbolnum - 1].flags)) {
                                uint64_t tlv_off = (tvm + (uint64_t)addend) - cc->tlv_base_vm;
                                memcpy(pp, &tlv_off, 8);
                            } else {
                                fv_push(fv, os->seg, seg_off, false,
                                        (tvm + (uint64_t)addend) - base_sub, 0);
                            }
                        }
                    } else {
                        set_cr_err(cc, oi, EXIT_UNSUPPORTED,
                                   "UNSUPPORTED: reloc type=%u in %s", rt, obj->name);
                        return;
                    }
                }
            }
        }
    }
}

/* ---------- Parallel Chained Fixup Page Sort & Encode ---------- */
typedef struct {
    const Fixup *sorted;
    const uint32_t *pg_start;
    const uint32_t *pg_count;
    uint32_t npages;
    uint8_t *seg_data;
    uint64_t seg_fileoff;
    uint16_t *page_starts_out;
    int err_flag;
    char err_msg[128];
} EncodeSegCtx;

static void encode_seg_pages_worker(int tid, int nthreads, void *ctx) {
    EncodeSegCtx *ec = (EncodeSegCtx *)ctx;
    uint32_t np = ec->npages;
    uint32_t lo = (uint32_t)(((uint64_t)np * (uint64_t)tid) / (uint64_t)nthreads);
    uint32_t hi = (uint32_t)(((uint64_t)np * (uint64_t)(tid + 1)) / (uint64_t)nthreads);
    for (uint32_t pg = lo; pg < hi; pg++) {
        uint32_t cnt = ec->pg_count[pg];
        if (cnt == 0) {
            ec->page_starts_out[pg] = DYLD_CHAINED_PTR_START_NONE;
            continue;
        }
        uint32_t st = ec->pg_start[pg];
        ec->page_starts_out[pg] = (uint16_t)(ec->sorted[st].seg_off % PAGE_SZ);
        for (uint32_t k = 0; k < cnt; k++) {
            const Fixup *fk = &ec->sorted[st + k];
            uint64_t next_stride = (k + 1 < cnt) ? ((ec->sorted[st + k + 1].seg_off - fk->seg_off) / 4) : 0;
            if (next_stride > 0xFFF) {
                ec->err_flag = 1;
                snprintf(ec->err_msg, sizeof(ec->err_msg),
                         "UNSUPPORTED: chained fixup stride overflow (%llu)",
                         (unsigned long long)next_stride);
                return;
            }
            if (!fk->is_bind && (fk->target & 0x00FFFFF000000000ULL)) {
                ec->err_flag = 1;
                snprintf(ec->err_msg, sizeof(ec->err_msg),
                         "UNSUPPORTED: pointer target exceeds 36 bits (target=0x%llx seg_off=0x%llx)",
                         (unsigned long long)fk->target, (unsigned long long)fk->seg_off);
                return;
            }
            uint64_t word = fk->is_bind
                ? ((1ULL << 63) | ((next_stride & 0xFFF) << 51) | (fk->target & 0xFFFFFF))
                : (((next_stride & 0xFFF) << 51) | (((fk->target >> 56) & 0xFF) << 36) |
                   (fk->target & 0xFFFFFFFFFULL));
            memcpy(ec->seg_data + fk->seg_off, &word, 8);
        }
    }
}

typedef struct {
    Fixup *bucket;
    const uint32_t *pg_start;
    const uint32_t *pg_count;
    uint32_t npages;
    int next_pg, overlap;
} SortPagesCtx;

static void sort_pages_worker(int tid, int nthreads, void *ctx) {
    (void)tid; (void)nthreads;
    SortPagesCtx *sc = (SortPagesCtx *)ctx;
    for (;;) {
        int start = __atomic_fetch_add(&sc->next_pg, 16, __ATOMIC_RELAXED);
        if ((uint32_t)start >= sc->npages) break;
        int end = start + 16;
        if ((uint32_t)end > sc->npages) end = (int)sc->npages;
        for (int pg = start; pg < end; pg++) {
            uint32_t cnt = sc->pg_count[pg];
            if (cnt > 1) {
                Fixup *arr = sc->bucket + sc->pg_start[pg];
                if (cnt <= 64) {
                    for (uint32_t i = 1; i < cnt; i++) {
                        Fixup tmp = arr[i];
                        uint32_t j = i;
                        while (j > 0 && arr[j - 1].seg_off > tmp.seg_off) {
                            arr[j] = arr[j - 1];
                            j--;
                        }
                        arr[j] = tmp;
                    }
                } else {
                    qsort(arr, cnt, sizeof(Fixup), cmp_fixup_off);
                }
                /* Chained pointers occupy eight bytes even on a four-byte stride. */
                for (uint32_t i = 1; i < cnt; ++i) {
                    if (arr[i].seg_off - arr[i - 1].seg_off < sizeof(uint64_t)) {
                        __atomic_store_n(&sc->overlap, 1, __ATOMIC_RELAXED);
                        return;
                    }
                }
            }
        }
    }
}

/* ---------- Parallel UUID Chunk Hashing (fused with codesign page prehash) ---------- */
typedef struct {
    const uint8_t *text_base;
    size_t hdr_pad;
    size_t text_end;
    uint8_t *digests;
    uint8_t *pre_done;
    uint8_t *pre_digs;
    size_t pre_count;
    size_t sign_page;
    uint32_t nchunks;
    uint32_t next_chunk;
} UuidHashCtx;

static void uuid_hash_worker(int tid, int nthreads, void *ctx) {
    (void)tid; (void)nthreads;
    UuidHashCtx *uc = (UuidHashCtx *)ctx;
    size_t sp = uc->sign_page;
    for (;;) {
        uint32_t c = __atomic_fetch_add(&uc->next_chunk, 1, __ATOMIC_RELAXED);
        if (c >= uc->nchunks) break;
        size_t f0 = uc->hdr_pad + (size_t)c * UUID_CHUNK_SZ;
        size_t f1 = f0 + UUID_CHUNK_SZ;
        if (f1 > uc->text_end) f1 = uc->text_end;
        uint8_t *out = uc->digests + (size_t)c * CC_SHA256_DIGEST_LENGTH;
        if (!uc->pre_digs || !sp) {
            CC_SHA256(uc->text_base + f0, (CC_LONG)(f1 - f0), out);
            continue;
        }
        CC_SHA256_CTX hctx;
        CC_SHA256_Init(&hctx);
        size_t pos = f0;
        size_t aligned = (pos + sp - 1) & ~(sp - 1);
        if (pos < aligned) {
            size_t n = (aligned < f1 ? aligned : f1) - pos;
            CC_SHA256_Update(&hctx, uc->text_base + pos, (CC_LONG)n);
            pos += n;
        }
        while (pos + sp <= f1) {
            size_t pg = pos / sp;
            const uint8_t *pp = uc->text_base + pos;
            if (pg < uc->pre_count) {
                CC_SHA256(pp, (CC_LONG)sp, uc->pre_digs + pg * CC_SHA256_DIGEST_LENGTH);
                uc->pre_done[pg] = 1;
            }
            CC_SHA256_Update(&hctx, pp, (CC_LONG)sp);
            pos += sp;
        }
        if (pos < f1) {
            CC_SHA256_Update(&hctx, uc->text_base + pos, (CC_LONG)(f1 - pos));
        }
        CC_SHA256_Final(out, &hctx);
    }
}

typedef struct {
    int fd;
    const uint8_t *buf;
    size_t base_offset;
    size_t size;
    size_t chunk;
    size_t next_off;
    int err;
} PwriteCtx;

static void pwrite_worker(int tid, int nthreads, void *ctx) {
    (void)tid; (void)nthreads;
    PwriteCtx *write_ctx = (PwriteCtx *)ctx;
    while (!__atomic_load_n(&write_ctx->err, __ATOMIC_RELAXED)) {
        size_t chunk_offset = __atomic_fetch_add(&write_ctx->next_off, write_ctx->chunk, __ATOMIC_RELAXED);
        if (chunk_offset >= write_ctx->size) break;
        size_t bytes_remaining = write_ctx->size - chunk_offset;
        if (bytes_remaining > write_ctx->chunk) bytes_remaining = write_ctx->chunk;
        size_t file_offset = write_ctx->base_offset + chunk_offset;
        size_t bytes_written = 0;
        while (bytes_written < bytes_remaining) {
            ssize_t written = pwrite(write_ctx->fd, write_ctx->buf + file_offset + bytes_written,
                                     bytes_remaining - bytes_written, (off_t)(file_offset + bytes_written));
            if (written < 0 && errno == EINTR) continue;
            if (written <= 0) {
                __atomic_store_n(&write_ctx->err, 1, __ATOMIC_RELAXED);
                return;
            }
            bytes_written += (size_t)written;
        }
    }
}

typedef struct {
    const char *path;
    const uint8_t *buffer;
    size_t start_offset;
    size_t end_offset;
    int fd;
    bool started;
    bool joined;
    bool ok;
    pthread_t thread;
} BackgroundBodyWriter;

static void *background_body_write_main(void *arg) {
    BackgroundBodyWriter *writer = (BackgroundBodyWriter *)arg;
    unlink(writer->path);
    int fd = open(writer->path, O_WRONLY | O_CREAT | O_TRUNC, 0755);
    if (fd < 0) return NULL;
    writer->fd = fd;
#ifdef F_PREALLOCATE
    fstore_t prealloc = {
        .fst_flags = F_ALLOCATECONTIG,
        .fst_posmode = F_PEOFPOSMODE,
        .fst_offset = 0,
        .fst_length = (off_t)writer->end_offset,
    };
    if (fcntl(fd, F_PREALLOCATE, &prealloc) == -1) {
        prealloc.fst_flags = F_ALLOCATEALL;
        (void)fcntl(fd, F_PREALLOCATE, &prealloc);
    }
#endif
    size_t offset = writer->start_offset;
    const size_t chunk_size = 4u << 20;
    while (offset < writer->end_offset) {
        size_t bytes_remaining = writer->end_offset - offset;
        if (bytes_remaining > chunk_size) bytes_remaining = chunk_size;
        size_t bytes_written = 0;
        while (bytes_written < bytes_remaining) {
            ssize_t written = pwrite(fd, writer->buffer + offset + bytes_written,
                                     bytes_remaining - bytes_written, (off_t)(offset + bytes_written));
            if (written < 0 && errno == EINTR) continue;
            if (written <= 0) return NULL;
            bytes_written += (size_t)written;
        }
        offset += bytes_remaining;
    }
    writer->ok = true;
    return NULL;
}

static void background_body_write_join(BackgroundBodyWriter *writer) {
    if (writer->started && !writer->joined) {
        pthread_join(writer->thread, NULL);
        writer->joined = true;
    }
}

static void background_body_write_abort(BackgroundBodyWriter *writer) {
    if (!writer->started) return;
    background_body_write_join(writer);
    if (writer->fd >= 0) { close(writer->fd); writer->fd = -1; }
    unlink(writer->path);
    writer->ok = false;
    writer->started = false;
}

static int cmp_gsym_idx_by_name(const void *a, const void *b) {
    int ia = *(const int *)a, ib = *(const int *)b;
    return strcmp(g_gsyms[ia].name, g_gsyms[ib].name);
}

static uint8_t *read_file_bytes(const char *path, size_t *out_len) {
    *out_len = 0;
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
    long sz = ftell(f);
    if (sz < 0) { fclose(f); return NULL; }
    if (fseek(f, 0, SEEK_SET) != 0) { fclose(f); return NULL; }
    size_t len = (size_t)sz;
    uint8_t *buf = malloc(len ? len : 1);
    if (!buf) { fclose(f); return NULL; }
    if (len > 0 && fread(buf, 1, len, f) != len) {
        free(buf);
        fclose(f);
        return NULL;
    }
    fclose(f);
    *out_len = len;
    return buf;
}

static uint8_t *alloc_seg_buf(size_t sz, bool *out_mmap) {
    if (sz == 0) { *out_mmap = false; return NULL; }
    if (sz >= (1ULL << 20)) {
        void *p = mmap(NULL, sz, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
        if (p != MAP_FAILED) {
            *out_mmap = true;
            return (uint8_t *)p;
        }
    }
    *out_mmap = false;
    return calloc(1, sz);
}

static void free_seg_buf(uint8_t *p, size_t sz, bool is_mmap) {
    if (!p) return;
    if (is_mmap) munmap(p, sz);
    else free(p);
}

/* Strip before import and GOT discovery. Only sections that shrink need
 * new payloads. Input mappings and archive indexes stay immutable.
 * Each phase can reuse the preceding phase's scratch fields. The pending
 * list and adjacency lists use one-based indices with zero as their end. */
typedef struct {
    size_t lo, hi, next;
} LdRange;

typedef struct {
    size_t off;
    union { size_t pending, size; };
    union { size_t head, dst; };
    size_t ranges;
} LdAtom;

typedef struct {
    size_t first, count, cursor;
    bool whole, changed;
} LdSpan;

typedef struct {
    size_t to, next;
} LdEdge;

typedef struct {
    LdSpan **spans;
    LdAtom *atoms;
    uint8_t *live;
    LdEdge *edges;
    size_t nedges, pending;
    LdRange *ranges;
    size_t nranges, range_cap;
    uint64_t *joined[(sizeof(size_t) * 8 + 5) / 6];
} LdGraph;

static void ld_mark(LdGraph *graph, size_t vertex) {
    if (graph->live[vertex]) return;
    graph->live[vertex] = true;
    graph->atoms[vertex].pending = graph->pending;
    graph->pending = vertex + 1;
}

static void ld_edge(LdGraph *graph, size_t from, size_t to) {
    if (graph->live[to]) return;
    LdAtom *atom = &graph->atoms[from];
    graph->edges[graph->nedges] = (LdEdge){to, atom->head};
    atom->head = ++graph->nedges;
}

/* An occupied bit joins two adjacent atoms. Higher levels summarize full
 * words, so overlapping ranges never rescan a previously joined run.
 * The final atom has no following boundary and stays clear as a sentinel. */
static bool ld_joined(const LdGraph *graph, size_t k) {
    return graph->joined[0] && (graph->joined[0][k >> 6] & (UINT64_C(1) << (k & 63)));
}

static size_t ld_open_boundary(const LdGraph *graph, size_t k) {
    unsigned level = 0;
    for (;;) {
        uint64_t open = ~graph->joined[level][k >> 6] & (UINT64_MAX << (k & 63));
        if (open) {
            k = (k & ~(size_t)63) + (unsigned)__builtin_ctzll(open);
            while (level) {
                open = ~graph->joined[--level][k];
                k = (k << 6) + (unsigned)__builtin_ctzll(open);
            }
            return k;
        }
        k = (k >> 6) + 1;
        ++level;
    }
}

static void ld_activate_range(LdGraph *graph, const LdRange *range) {
    ld_mark(graph, range->lo);
    size_t k = range->lo;
    while (k < range->hi) {
        if (ld_joined(graph, k)) {
            k = ld_open_boundary(graph, k);
            if (k >= range->hi) break;
        }
        size_t bit = k;
        for (unsigned level = 0;; ++level) {
            uint64_t *word = &graph->joined[level][bit >> 6];
            *word |= UINT64_C(1) << (bit & 63);
            if (*word != UINT64_MAX) break;
            bit >>= 6;
        }
        ld_mark(graph, ++k);
    }
}

/* A source activates its displacement constraints only when reached. Each
 * adjacency list, range and newly joined boundary is consumed once. */
static bool ld_reach(LdGraph *graph, size_t count) {
    if (graph->nranges) {
        size_t words = 0;
        for (size_t n = count; n > 1;) {
            n = (n + 63) >> 6;
            words += n;
        }
        uint64_t *bits = calloc(words, sizeof(*bits));
        if (!bits) return false;
        for (unsigned level = 0; count > 1; ++level) {
            graph->joined[level] = bits;
            count = (count + 63) >> 6;
            bits += count;
        }
    }
    while (graph->pending) {
        size_t vertex = graph->pending - 1;
        const LdAtom *atom = &graph->atoms[vertex];
        graph->pending = atom->pending;
        for (size_t i = atom->ranges; i; i = graph->ranges[i - 1].next)
            ld_activate_range(graph, &graph->ranges[i - 1]);
        for (size_t i = atom->head; i; i = graph->edges[i - 1].next)
            ld_mark(graph, graph->edges[i - 1].to);
    }
    return true;
}

static int ld_atom_order(const void *a, const void *b) {
    size_t x = ((const LdAtom *)a)->off, y = ((const LdAtom *)b)->off;
    return (x > y) - (x < y);
}

static size_t ld_atom_at(const LdGraph *graph, int oi, int si, uint64_t off) {
    LdSpan *span = &graph->spans[oi][si];
    if (span->count == 1) return span->first;
    const LdAtom *a = graph->atoms + span->first;
    size_t lo = 0, hi = span->count, k = span->cursor;
    /* Relocations usually descend and nlists often ascend. A branch to
     * the next atom followed by the previous relocation moves back two. */
    if (k && off < a[k].off) {
        hi = k;
        if (off >= a[k - 1].off) lo = k - 1;
        else if (k > 1 && off >= a[k - 2].off) lo = k - 2;
    } else {
        if (k + 1 == hi || off < a[k + 1].off) return span->first + k;
        lo = k + 1;
        if (lo + 1 < hi && off < a[lo + 1].off) hi = lo + 1;
    }
    while (hi - lo > 1) {
        size_t mid = lo + (hi - lo) / 2;
        if (off < a[mid].off) hi = mid;
        else lo = mid;
    }
    span->cursor = lo;
    return span->first + lo;
}

static size_t ld_global_atom(const LdGraph *graph, int gi) {
    const GSym *g = &g_gsyms[gi];
    if (!g->defined || g->is_common || g->is_abs) return (size_t)gi;
    return ld_atom_at(graph, g->obj_idx, g->in_sec_idx, g->in_sec_off);
}

static int ld_sym_section(const struct nlist_64 *nl) {
    if ((nl->n_type & (N_STAB | N_TYPE)) != N_SECT) return -1;
    return (int)nl->n_sect - 1;
}

static bool ld_retain_section(const InSec *sec) {
    uint32_t type = sec->flags & SECTION_TYPE;
    const OutSec *out = &g_osecs[sec->out_sec_idx];
    const char *name = out->sectname;
    return (sec->flags & S_ATTR_NO_DEAD_STRIP) ||
           type == S_MOD_INIT_FUNC_POINTERS || type == S_MOD_TERM_FUNC_POINTERS ||
           type == S_THREAD_LOCAL_INIT_FUNCTION_POINTERS ||
           (out->seg != OSEG_DATA_DIRTY && (!strncmp(name, "__objc", 6) || !strncmp(name, "__swift", 7)));
}

/* Each section starts with a boundary at zero. Sort and coalesce aliases
 * within the section, including a temporary label at its first address. */
static void ld_boundaries(LdGraph *graph, int oi, size_t *next) {
    const InObj *obj = &g_objs[oi];
    LdSpan *spans = graph->spans[oi];
    const struct mach_header_64 *mh = (const struct mach_header_64 *)obj->buf;
    for (int si = 0; si < obj->nsecs; ++si) {
        const InSec *sec = &obj->secs[si];
        if (sec->out_sec_idx < 0 || !(mh->flags & MH_SUBSECTIONS_VIA_SYMBOLS)) {
            spans[si].whole = true;
            continue;
        }
        /* Local section-ordinal relocations encode the old target offset
         * in the bytes. Keep those ranges intact, including PC bases. */
        for (uint32_t j = 0; j < sec->nreloc; ++j) {
            const struct relocation_info *r = sec->rels + j;
            if (r->r_extern || r->r_type == ARM64_RELOC_ADDEND) continue;
            if (r->r_symbolnum && r->r_symbolnum <= (uint32_t)obj->nsecs)
                spans[r->r_symbolnum - 1].whole = true;
            if (r->r_pcrel) spans[si].whole = true;
        }
    }
    uint32_t nsyms = (mh->flags & MH_SUBSECTIONS_VIA_SYMBOLS) ? obj->nsyms : 0;
    for (uint32_t j = 0; j < nsyms; ++j) {
        int si = ld_sym_section(&obj->syms[j]);
        if (si >= 0 && !spans[si].whole) ++spans[si].count;
    }
    for (int si = 0; si < obj->nsecs; ++si) {
        spans[si].first = *next;
        *next += 1 + spans[si].count;
        spans[si].count = 1;
    }
    for (uint32_t j = 0; j < nsyms; ++j) {
        const struct nlist_64 *nl = &obj->syms[j];
        int si = ld_sym_section(nl);
        if (si < 0 || spans[si].whole || (nl->n_desc & N_ALT_ENTRY)) continue;
        const InSec *sec = &obj->secs[si];
        uint64_t off = nl->n_value - sec->orig_addr;
        if (!off || off >= sec->size || sec->out_sec_idx < 0) continue;
        const char *name = obj->strtab + nl->n_un.n_strx;
        if (!(nl->n_type & N_EXT) && (*name == 'L' || !strncmp(name, "ltmp", 4))) continue;
        graph->atoms[spans[si].first + spans[si].count++].off = off;
    }
    for (int si = 0; si < obj->nsecs; ++si) {
        const InSec *sec = &obj->secs[si];
        if (sec->out_sec_idx < 0) continue;
        LdSpan *span = &spans[si];
        LdAtom *a = graph->atoms + span->first;
        for (size_t k = 1; k < span->count; ++k) {
            if (a[k - 1].off > a[k].off) {
                qsort(a, span->count, sizeof(*a), ld_atom_order);
                break;
            }
        }
        size_t n = 1;
        for (size_t k = 1; k < span->count; ++k)
            if (a[k].off != a[n - 1].off) a[n++] = a[k];
        span->count = n;
        if (ld_retain_section(sec))
            for (size_t k = 0; k < n; ++k) ld_mark(graph, span->first + k);
    }
}

/* A relocation such as base + 16 may land in another atom. Tie the
 * intervening range together so the encoded displacement remains valid. */
static bool ld_addend_range(LdGraph *graph, size_t source, int oi, int si,
                            size_t base, uint64_t off, uint64_t addend) {
    if (off + addend > g_objs[oi].secs[si].size) return true;
    size_t dest = ld_atom_at(graph, oi, si, off + addend);
    if (base == dest) return true;
    if (graph->nranges == graph->range_cap) {
        if (graph->range_cap > PTRDIFF_MAX / 2 / sizeof(LdRange)) return false;
        size_t cap = graph->range_cap ? 2 * graph->range_cap : 16;
        LdRange *ranges = realloc(graph->ranges, cap * sizeof(*ranges));
        if (!ranges) return false;
        graph->ranges = ranges;
        graph->range_cap = cap;
    }
    LdAtom *atom = &graph->atoms[source];
    graph->ranges[graph->nranges] = (LdRange){
        base < dest ? base : dest, base < dest ? dest : base, atom->ranges
    };
    atom->ranges = ++graph->nranges;
    return true;
}

/* ---------- Compact Unwind (__LD,__compact_unwind -> __TEXT,__unwind_info) & __eh_frame ---------- */
enum {
    UNW_PERS_GSYM = 0,
    UNW_PERS_LGOT = 1,
    UNW_PERS_SEC = 2,
    UNW_MAX_PERSONALITIES = 3,
    UNW_MAX_COMMON_ENCODINGS = 127,
    UNW_SECOND_LEVEL_MAX_BYTES = 4096,
    UNW_REGULAR_MAX_ENTRIES = (UNW_SECOND_LEVEL_MAX_BYTES - 8) / 8, /* 511 */
};

enum {
    DW_EH_PE_absptr = 0x00,
    DW_EH_PE_uleb128 = 0x01,
    DW_EH_PE_udata2 = 0x02,
    DW_EH_PE_udata4 = 0x03,
    DW_EH_PE_udata8 = 0x04,
    DW_EH_PE_sleb128 = 0x09,
    DW_EH_PE_sdata2 = 0x0a,
    DW_EH_PE_sdata4 = 0x0b,
    DW_EH_PE_sdata8 = 0x0c,
    DW_EH_PE_pcrel = 0x10,
    DW_EH_PE_indirect = 0x80,
    DW_EH_PE_omit = 0xff,
};

typedef struct {
    int oi;
    int func_si;
    uint64_t func_off;
    uint32_t func_symnum;
    bool func_is_extern;
    uint32_t func_len;
    uint32_t encoding;
    bool has_pers;
    bool pers_is_extern;
    int pers_si;
    uint64_t pers_off;
    uint32_t pers_symnum;
    bool has_lsda;
    bool lsda_is_extern;
    int lsda_si;
    uint64_t lsda_off;
    uint32_t lsda_symnum;
    bool dead;
} CuEntry;

typedef struct {
    int oi;
    uint32_t cie_off;
    uint32_t cie_len;       /* total bytes including 4-byte length field */
    uint8_t fde_enc;
    uint8_t lsda_enc;
    uint8_t pers_enc;
    uint32_t fde_enc_off;   /* byte offset from start of CIE, 0 if absent */
    uint32_t lsda_enc_off;
    uint32_t pers_enc_off;
    uint32_t pers_field_off;
    bool has_z;
    bool has_pers;
    bool pers_is_extern;
    int pers_si;
    uint64_t pers_off;
    uint32_t pers_symnum;
    uint32_t out_off;       /* offset in output __eh_frame, UINT32_MAX if not emitted */
} EhCie;

typedef struct {
    int oi;
    int cie_idx;
    uint32_t fde_off;
    uint32_t fde_len;       /* total bytes including 4-byte length field */
    uint32_t pc_begin_off;  /* offset from start of FDE */
    uint32_t lsda_field_off;/* offset from start of FDE, 0 if absent */
    int func_si;
    uint64_t func_off;
    uint32_t func_symnum;
    bool func_is_extern;
    uint32_t func_len;
    bool has_lsda;
    bool lsda_is_extern;
    int lsda_si;
    uint64_t lsda_off;
    uint32_t lsda_symnum;
    bool dead;
    bool consumed;
} EhFde;

typedef struct {
    uint8_t kind; /* UNW_PERS_* */
    int oi;
    int gi;
    uint32_t symnum;
    int si;
    uint64_t off;
    int got_slot;
} UnwPersRef;

typedef struct {
    uint32_t out_off;
    uint8_t width;        /* 4 or 8 */
    bool is_pcrel;
    bool is_indirect;
    bool is_pers;
    UnwPersRef pers;
    uint64_t target_vm;   /* for func/lsda */
} EhPatch;

typedef struct {
    uint32_t func_vm_off;
    uint32_t func_len;
    uint32_t encoding;
    uint32_t lsda_vm_off;
    bool has_lsda;
    int sort_oi;
    int sort_idx;
} UnwOutEntry;

static CuEntry *g_cu = NULL;
static size_t g_ncu = 0, g_cap_cu = 0;

static EhCie *g_eh_cies = NULL;
static size_t g_neh_cies = 0, g_cap_eh_cies = 0;

static EhFde *g_eh_fdes = NULL;
static size_t g_neh_fdes = 0, g_cap_eh_fdes = 0;

static UnwPersRef *g_unw_sec_gots = NULL;
static size_t g_nunw_sec_gots = 0, g_cap_unw_sec_gots = 0;

static uint8_t *g_unw_buf = NULL;
static size_t g_unw_size = 0;
static uint32_t g_unw_pers_arr_off = 0;
static uint32_t g_unw_npers = 0;
static UnwPersRef g_unw_pers[UNW_MAX_PERSONALITIES];

static uint8_t *g_eh_buf = NULL;
static size_t g_eh_size = 0;
static EhPatch *g_eh_patches = NULL;
static size_t g_neh_patches = 0, g_cap_eh_patches = 0;

static void unw_cleanup(void) {
    free(g_cu); g_cu = NULL; g_ncu = g_cap_cu = 0;
    free(g_eh_cies); g_eh_cies = NULL; g_neh_cies = g_cap_eh_cies = 0;
    free(g_eh_fdes); g_eh_fdes = NULL; g_neh_fdes = g_cap_eh_fdes = 0;
    free(g_unw_sec_gots); g_unw_sec_gots = NULL; g_nunw_sec_gots = g_cap_unw_sec_gots = 0;
    free(g_unw_buf); g_unw_buf = NULL; g_unw_size = 0;
    free(g_eh_buf); g_eh_buf = NULL; g_eh_size = 0;
    free(g_eh_patches); g_eh_patches = NULL; g_neh_patches = g_cap_eh_patches = 0;
}

static int alloc_synth_text_sec(const char *sect, uint32_t flags, uint32_t align_p2) {
    if (g_nosecs >= MAX_OSECS)
        ld_fatal(EXIT_UNSUPPORTED, "UNSUPPORTED: exceeded max output sections");
    int idx = g_nosecs++;
    OutSec *o = &g_osecs[idx];
    memset(o, 0, sizeof(*o));
    strncpy(o->segname, "__TEXT", 16);
    strncpy(o->sectname, sect, 16);
    o->seg = OSEG_TEXT;
    o->flags = flags;
    o->align_p2 = align_p2;
    o->is_zerofill = false;
    return idx;
}

static uint8_t dw_enc_width(uint8_t enc) {
    if (enc == DW_EH_PE_omit) return 0;
    switch (enc & 0x0f) {
    case DW_EH_PE_absptr:
    case DW_EH_PE_udata8:
    case DW_EH_PE_sdata8:
        return 8;
    case DW_EH_PE_udata4:
    case DW_EH_PE_sdata4:
        return 4;
    case DW_EH_PE_udata2:
    case DW_EH_PE_sdata2:
        return 2;
    default:
        return 0;
    }
}

static int64_t read_signed_dw(const uint8_t *p, uint8_t width) {
    if (width == 8) { int64_t v; memcpy(&v, p, 8); return v; }
    if (width == 4) { int32_t v; memcpy(&v, p, 4); return v; }
    if (width == 2) { int16_t v; memcpy(&v, p, 2); return v; }
    return 0;
}

typedef struct {
    const struct relocation_info *rel;
    const struct relocation_info *sub;
    int64_t addend;
} UnwRelSlot;

static int cmp_rel_addr_asc(const void *a, const void *b) {
    uint32_t aa = (uint32_t)((const UnwRelSlot *)a)->rel->r_address;
    uint32_t bb = (uint32_t)((const UnwRelSlot *)b)->rel->r_address;
    return aa < bb ? -1 : aa > bb ? 1 : 0;
}

static UnwRelSlot *unw_index_relocs(const InSec *sec, size_t *out_n) {
    *out_n = 0;
    if (!sec->nreloc) return NULL;
    UnwRelSlot *slots = ld_need(malloc((size_t)sec->nreloc * sizeof(*slots)));
    size_t n = 0;
    int64_t pending_add = 0;
    for (uint32_t i = 0; i < sec->nreloc; ++i) {
        const struct relocation_info *r = &sec->rels[i];
        if (r->r_type == ARM64_RELOC_ADDEND) {
            int32_t s = (int32_t)(r->r_symbolnum & 0xFFFFFFu);
            if (s & 0x800000) s = (int32_t)((uint32_t)s | 0xFF000000u);
            pending_add = s;
            continue;
        }
        if (r->r_type == ARM64_RELOC_SUBTRACTOR && i + 1 < sec->nreloc &&
            sec->rels[i + 1].r_type == ARM64_RELOC_UNSIGNED) {
            slots[n++] = (UnwRelSlot){ &sec->rels[i + 1], r, pending_add };
            ++i;
            pending_add = 0;
            continue;
        }
        slots[n++] = (UnwRelSlot){ r, NULL, pending_add };
        pending_add = 0;
    }
    if (n > 1) qsort(slots, n, sizeof(*slots), cmp_rel_addr_asc);
    *out_n = n;
    return slots;
}

static const UnwRelSlot *unw_find_rel(const UnwRelSlot *slots, size_t n, uint32_t addr) {
    size_t lo = 0, hi = n;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        uint32_t ma = (uint32_t)slots[mid].rel->r_address;
        if (ma < addr) lo = mid + 1;
        else if (ma > addr) hi = mid;
        else return &slots[mid];
    }
    return NULL;
}

static bool unw_resolve_target(const InObj *obj, int oi, const UnwRelSlot *rs,
                               uint64_t raw_val, bool is_pcrel, uint64_t field_orig_addr,
                               bool *out_is_extern, uint32_t *out_symnum,
                               int *out_si, uint64_t *out_off) {
    *out_is_extern = false;
    *out_symnum = 0;
    *out_si = -1;
    *out_off = 0;
    const struct relocation_info *r = rs->rel;
    int64_t add = rs->addend;
    if (rs->sub && is_pcrel) {
        uint64_t sub_orig = 0;
        if (rs->sub->r_extern) {
            const struct nlist_64 *sn = &obj->syms[rs->sub->r_symbolnum];
            if ((sn->n_type & N_TYPE) == N_SECT && sn->n_sect >= 1 && sn->n_sect <= obj->nsecs)
                sub_orig = sn->n_value;
        } else if (rs->sub->r_symbolnum >= 1 && rs->sub->r_symbolnum <= (uint32_t)obj->nsecs) {
            sub_orig = obj->secs[rs->sub->r_symbolnum - 1].orig_addr;
        }
        add += (int64_t)raw_val + (int64_t)(field_orig_addr - sub_orig);
    } else if (!rs->sub) {
        if (r->r_extern) add += (int64_t)raw_val;
    }

    if (r->r_extern) {
        *out_is_extern = true;
        *out_symnum = r->r_symbolnum;
        int gi = obj->sym_to_gsym[r->r_symbolnum];
        if (gi >= 0) {
            const GSym *g = &g_gsyms[gi];
            if (g->defined && !g->is_abs && !g->is_common && g->obj_idx == oi && g->in_sec_idx >= 0) {
                *out_si = g->in_sec_idx;
                *out_off = g->in_sec_off + (uint64_t)add;
            }
            return true;
        }
        const struct nlist_64 *nl = &obj->syms[r->r_symbolnum];
        if ((nl->n_type & N_TYPE) == N_SECT && nl->n_sect >= 1 && nl->n_sect <= obj->nsecs) {
            int si = (int)nl->n_sect - 1;
            *out_si = si;
            *out_off = (nl->n_value - obj->secs[si].orig_addr) + (uint64_t)add;
        }
        return true;
    }
    if (!r->r_symbolnum || r->r_symbolnum > (uint32_t)obj->nsecs) return false;
    int si = (int)r->r_symbolnum - 1;
    *out_si = si;
    if (rs->sub) *out_off = (uint64_t)add - obj->secs[si].orig_addr;
    else *out_off = (raw_val - obj->secs[si].orig_addr) + (uint64_t)rs->addend;
    return true;
}

static bool unw_pers_key(const InObj *obj, int oi, bool is_extern, uint32_t symnum,
                         int si, uint64_t off, UnwPersRef *out) {
    memset(out, 0, sizeof(*out));
    out->oi = oi;
    out->gi = -1;
    out->si = -1;
    out->got_slot = -1;
    if (is_extern) {
        int gi = obj->sym_to_gsym[symnum];
        if (gi >= 0) {
            out->kind = UNW_PERS_GSYM;
            out->gi = gi;
            return true;
        }
        out->kind = UNW_PERS_LGOT;
        out->symnum = symnum;
        return true;
    }
    if (si >= 0) {
        out->kind = UNW_PERS_SEC;
        out->si = si;
        out->off = off;
        return true;
    }
    return false;
}

static int unw_get_or_add_sec_got(const UnwPersRef *ref) {
    for (size_t i = 0; i < g_nunw_sec_gots; ++i) {
        const UnwPersRef *s = &g_unw_sec_gots[i];
        if (s->oi == ref->oi && s->si == ref->si && s->off == ref->off) return (int)i;
    }
    if (g_nunw_sec_gots == g_cap_unw_sec_gots) {
        g_cap_unw_sec_gots = g_cap_unw_sec_gots ? g_cap_unw_sec_gots * 2 : 8;
        g_unw_sec_gots = ld_need(realloc(g_unw_sec_gots, g_cap_unw_sec_gots * sizeof(*g_unw_sec_gots)));
    }
    int idx = (int)g_nunw_sec_gots++;
    g_unw_sec_gots[idx] = *ref;
    g_unw_sec_gots[idx].got_slot = -1;
    return idx;
}

static bool unw_pers_equal(const UnwPersRef *a, const UnwPersRef *b) {
    if (a->kind != b->kind) return false;
    if (a->kind == UNW_PERS_GSYM) return a->gi == b->gi;
    if (a->kind == UNW_PERS_LGOT) return a->oi == b->oi && a->symnum == b->symnum;
    return a->oi == b->oi && a->si == b->si && a->off == b->off;
}

static int unw_pers_got_slot(const UnwPersRef *ref) {
    if (ref->kind == UNW_PERS_GSYM) return g_gsyms[ref->gi].got_slot;
    if (ref->kind == UNW_PERS_LGOT) return g_objs[ref->oi].sym_to_lgot[ref->symnum];
    for (size_t i = 0; i < g_nunw_sec_gots; ++i) {
        const UnwPersRef *s = &g_unw_sec_gots[i];
        if (s->oi == ref->oi && s->si == ref->si && s->off == ref->off) return s->got_slot;
    }
    return -1;
}

static void unw_find_sec_for_addr(const InObj *obj, uint64_t addr, int *out_si, uint64_t *out_off) {
    *out_si = -1;
    *out_off = 0;
    for (int si = 0; si < obj->nsecs; ++si) {
        const InSec *s = &obj->secs[si];
        if (s->out_sec_idx < 0 || !s->size) continue;
        if (addr >= s->orig_addr && addr < s->orig_addr + s->size) {
            *out_si = si;
            *out_off = addr - s->orig_addr;
            return;
        }
    }
}

typedef struct {
    int si;
    uint64_t off;
} UnwSymLoc;

typedef struct {
    CuEntry *cu;
    size_t ncu, cap_cu;
    EhCie *cies;
    size_t ncies, cap_cies;
    EhFde *fdes;
    size_t nfdes, cap_fdes;
} UnwVecs;

static int cmp_unw_sym_loc(const void *a, const void *b) {
    const UnwSymLoc *x = a, *y = b;
    if (x->si != y->si) return x->si < y->si ? -1 : 1;
    return x->off < y->off ? -1 : (x->off > y->off ? 1 : 0);
}

static bool unw_loc_in(const UnwSymLoc *arr, size_t n, int si, uint64_t off) {
    if (n <= 16) {
        for (size_t i = 0; i < n; ++i)
            if (arr[i].si == si && arr[i].off == off) return true;
        return false;
    }
    size_t lo = 0, hi = n;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (arr[mid].si < si || (arr[mid].si == si && arr[mid].off < off)) lo = mid + 1;
        else if (arr[mid].si > si || arr[mid].off > off) hi = mid;
        else return true;
    }
    return false;
}

static void unw_collect_obj_cu(int oi, UnwVecs *uv) {
    InObj *obj = &g_objs[oi];
    if (obj->cu_sec_idx < 0) return;
    const InSec *sec = &obj->secs[obj->cu_sec_idx];
    size_t n = (size_t)(sec->size / 32);
    if (!n) return;
    /* Collect (si, off) locations of external definitions coalesced away in favor of another
     * object so compact unwind entries using local section relocations match __eh_frame FDEs. */
    UnwSymLoc *lost = NULL, *won = NULL;
    size_t nlost = 0, cap_lost = 0, nwon = 0, cap_won = 0;
    for (uint32_t k = 0; k < obj->nsyms; ++k) {
        const struct nlist_64 *nl = &obj->syms[k];
        if ((nl->n_type & N_STAB) || (nl->n_type & (N_EXT | N_TYPE)) != (N_EXT | N_SECT)) continue;
        if (nl->n_sect < 1 || nl->n_sect > obj->nsecs) continue;
        int gi = obj->sym_to_gsym[k];
        if (gi < 0) continue;
        const GSym *g = &g_gsyms[gi];
        int si = (int)nl->n_sect - 1;
        uint64_t off = nl->n_value - obj->secs[si].orig_addr;
        if (g->defined && g->obj_idx == oi && g->def_sym_idx == (int)k) {
            if (nlost == 0) continue;
            if (nwon == cap_won) {
                cap_won = cap_won ? cap_won * 2 : 8;
                won = ld_need(realloc(won, cap_won * sizeof(*won)));
            }
            won[nwon++] = (UnwSymLoc){ si, off };
        } else {
            if (nlost == cap_lost) {
                cap_lost = cap_lost ? cap_lost * 2 : 8;
                lost = ld_need(realloc(lost, cap_lost * sizeof(*lost)));
            }
            lost[nlost++] = (UnwSymLoc){ si, off };
        }
    }
    if (nlost > 0) {
        if (nlost > 16) qsort(lost, nlost, sizeof(*lost), cmp_unw_sym_loc);
        /* Second pass only when a losing symbol exists, to catch winners seen before it. */
        nwon = 0;
        for (uint32_t k = 0; k < obj->nsyms; ++k) {
            const struct nlist_64 *nl = &obj->syms[k];
            if ((nl->n_type & N_STAB) || (nl->n_type & (N_EXT | N_TYPE)) != (N_EXT | N_SECT)) continue;
            if (nl->n_sect < 1 || nl->n_sect > obj->nsecs) continue;
            int gi = obj->sym_to_gsym[k];
            if (gi < 0) continue;
            const GSym *g = &g_gsyms[gi];
            if (!(g->defined && g->obj_idx == oi && g->def_sym_idx == (int)k)) continue;
            int si = (int)nl->n_sect - 1;
            uint64_t off = nl->n_value - obj->secs[si].orig_addr;
            if (!unw_loc_in(lost, nlost, si, off)) continue;
            if (nwon == cap_won) {
                cap_won = cap_won ? cap_won * 2 : 8;
                won = ld_need(realloc(won, cap_won * sizeof(*won)));
            }
            won[nwon++] = (UnwSymLoc){ si, off };
        }
        if (nwon > 16) qsort(won, nwon, sizeof(*won), cmp_unw_sym_loc);
    }
    size_t nrels = 0;
    UnwRelSlot *rels = unw_index_relocs(sec, &nrels);
    const uint8_t *base = sec->base + sec->fileoff;
    obj->cu_first = (int)uv->ncu;
    int added = 0;
    for (size_t i = 0; i < n; ++i) {
        uint32_t eoff = (uint32_t)(i * 32);
        uint64_t raw_func = 0, raw_pers = 0, raw_lsda = 0;
        uint32_t func_len = 0, enc = 0;
        memcpy(&raw_func, base + eoff + 0, 8);
        memcpy(&func_len, base + eoff + 8, 4);
        memcpy(&enc, base + eoff + 12, 4);
        memcpy(&raw_pers, base + eoff + 16, 8);
        memcpy(&raw_lsda, base + eoff + 24, 8);

        const UnwRelSlot *rf = unw_find_rel(rels, nrels, eoff + 0);
        if (!rf || rf->rel->r_type != ARM64_RELOC_UNSIGNED || rf->rel->r_length != 3) continue;

        CuEntry ce;
        memset(&ce, 0, sizeof(ce));
        ce.oi = oi;
        ce.func_si = -1;
        ce.pers_si = -1;
        ce.lsda_si = -1;
        ce.func_len = func_len;
        ce.encoding = enc & ~UNWIND_PERSONALITY_MASK;

        if (!unw_resolve_target(obj, oi, rf, raw_func, false, sec->orig_addr + eoff,
                                &ce.func_is_extern, &ce.func_symnum, &ce.func_si, &ce.func_off))
            continue;
        if (ce.func_is_extern) {
            int gi = obj->sym_to_gsym[ce.func_symnum];
            if (gi >= 0) {
                const GSym *g = &g_gsyms[gi];
                if (!g->defined || g->obj_idx != oi || g->def_sym_idx != (int)ce.func_symnum)
                    continue;
            }
        } else if (nlost > 0 && unw_loc_in(lost, nlost, ce.func_si, ce.func_off) &&
                   !unw_loc_in(won, nwon, ce.func_si, ce.func_off)) {
            continue;
        }
        if (ce.func_si < 0 || ce.func_si >= obj->nsecs) continue;
        const InSec *fsec = &obj->secs[ce.func_si];
        if (fsec->out_sec_idx < 0 || g_osecs[fsec->out_sec_idx].seg != OSEG_TEXT) continue;
        if (ce.func_off >= fsec->size) continue;

        const UnwRelSlot *rp = unw_find_rel(rels, nrels, eoff + 16);
        if (rp && rp->rel->r_type == ARM64_RELOC_UNSIGNED && rp->rel->r_length == 3) {
            if (unw_resolve_target(obj, oi, rp, raw_pers, false, sec->orig_addr + eoff + 16,
                                   &ce.pers_is_extern, &ce.pers_symnum, &ce.pers_si, &ce.pers_off)) {
                ce.has_pers = ce.pers_is_extern || ce.pers_si >= 0;
            }
        }

        const UnwRelSlot *rl = unw_find_rel(rels, nrels, eoff + 24);
        if (rl && rl->rel->r_type == ARM64_RELOC_UNSIGNED && rl->rel->r_length == 3) {
            if (unw_resolve_target(obj, oi, rl, raw_lsda, false, sec->orig_addr + eoff + 24,
                                   &ce.lsda_is_extern, &ce.lsda_symnum, &ce.lsda_si, &ce.lsda_off)) {
                if (ce.lsda_si >= 0 && ce.lsda_si < obj->nsecs &&
                    obj->secs[ce.lsda_si].out_sec_idx >= 0 &&
                    ce.lsda_off < obj->secs[ce.lsda_si].size) {
                    ce.has_lsda = true;
                }
            }
        }
        if (ce.has_lsda) ce.encoding |= UNWIND_HAS_LSDA;
        else ce.encoding &= ~UNWIND_HAS_LSDA;

        if (uv->ncu == uv->cap_cu) {
            uv->cap_cu = uv->cap_cu ? uv->cap_cu * 2 : 256;
            uv->cu = ld_need(realloc(uv->cu, uv->cap_cu * sizeof(*uv->cu)));
        }
        uv->cu[uv->ncu++] = ce;
        added++;
    }
    obj->cu_count = added;
    free(rels);
    free(lost);
    free(won);
}

static int find_eh_cie(const UnwVecs *uv, int oi, uint32_t cie_off) {
    for (int i = (int)uv->ncies - 1; i >= 0; --i) {
        if (uv->cies[i].oi != oi) break;
        if (uv->cies[i].cie_off == cie_off) return i;
    }
    return -1;
}

static void unw_collect_obj_eh(int oi, UnwVecs *uv) {
    InObj *obj = &g_objs[oi];
    if (obj->eh_sec_idx < 0) return;
    const InSec *sec = &obj->secs[obj->eh_sec_idx];
    if (sec->size < 8) return;
    size_t nrels = 0;
    UnwRelSlot *rels = unw_index_relocs(sec, &nrels);
    const uint8_t *base = sec->base + sec->fileoff;
    size_t sz = (size_t)sec->size;
    obj->eh_first = (int)uv->nfdes;
    int added = 0;

    size_t pos = 0;
    while (pos + 4 <= sz) {
        uint32_t len32 = 0;
        memcpy(&len32, base + pos, 4);
        if (len32 == 0) break;
        if (len32 == 0xffffffffu) break; /* 64-bit extended length not supported */
        if (len32 < 4 || (size_t)len32 > sz - pos - 4) break;
        uint32_t rec_len = 4 + len32;
        uint32_t cie_id = 0;
        memcpy(&cie_id, base + pos + 4, 4);
        const uint8_t *rec = base + pos;
        const uint8_t *rec_end = rec + rec_len;

        uint32_t cie_ptr_pos = (uint32_t)(pos + 4);
        const UnwRelSlot *rcie = unw_find_rel(rels, nrels, cie_ptr_pos);
        if (cie_id == 0 && !rcie) {
            /* CIE */
            EhCie cie;
            memset(&cie, 0, sizeof(cie));
            cie.oi = oi;
            cie.cie_off = (uint32_t)pos;
            cie.cie_len = rec_len;
            cie.fde_enc = DW_EH_PE_absptr;
            cie.lsda_enc = DW_EH_PE_omit;
            cie.pers_enc = DW_EH_PE_omit;
            cie.pers_si = -1;
            cie.out_off = UINT32_MAX;

            const uint8_t *p = rec + 8;
            if (p < rec_end) {
                uint8_t version = *p++;
                const char *aug = (const char *)p;
                while (p < rec_end && *p) p++;
                if (p < rec_end) {
                    p++; /* NUL */
                    uint64_t tmp_u = 0;
                    int64_t tmp_s = 0;
                    bool ok = read_uleb128(&p, rec_end, &tmp_u) &&
                              read_sleb128(&p, rec_end, &tmp_s);
                    if (ok) {
                        if (version == 1) { if (p < rec_end) p++; else ok = false; }
                        else ok = read_uleb128(&p, rec_end, &tmp_u);
                    }
                    if (ok && aug[0] == 'z') {
                        cie.has_z = true;
                        uint64_t aug_len = 0;
                        if (read_uleb128(&p, rec_end, &aug_len) && aug_len <= (uint64_t)(rec_end - p)) {
                            const uint8_t *aend = p + aug_len;
                            for (const char *a = aug + 1; *a && p < aend; ++a) {
                                if (*a == 'L') {
                                    cie.lsda_enc_off = (uint32_t)(p - rec);
                                    cie.lsda_enc = *p++;
                                } else if (*a == 'R') {
                                    cie.fde_enc_off = (uint32_t)(p - rec);
                                    cie.fde_enc = *p++;
                                } else if (*a == 'P') {
                                    cie.pers_enc_off = (uint32_t)(p - rec);
                                    cie.pers_enc = *p++;
                                    uint8_t pw = dw_enc_width(cie.pers_enc);
                                    if (!pw || (size_t)(aend - p) < pw) break;
                                    cie.pers_field_off = (uint32_t)(p - rec);
                                    uint32_t faddr = (uint32_t)(pos + cie.pers_field_off);
                                    const UnwRelSlot *rp = unw_find_rel(rels, nrels, faddr);
                                    if (rp) {
                                        uint64_t rv = (uint64_t)read_signed_dw(p, pw);
                                        if (rp->rel->r_type == ARM64_RELOC_POINTER_TO_GOT) {
                                            cie.has_pers = true;
                                            cie.pers_is_extern = rp->rel->r_extern != 0;
                                            cie.pers_symnum = rp->rel->r_symbolnum;
                                        } else if (unw_resolve_target(obj, oi, rp, rv,
                                                   (cie.pers_enc & DW_EH_PE_pcrel) != 0,
                                                   sec->orig_addr + faddr,
                                                   &cie.pers_is_extern, &cie.pers_symnum,
                                                   &cie.pers_si, &cie.pers_off)) {
                                            cie.has_pers = cie.pers_is_extern || cie.pers_si >= 0;
                                        }
                                    }
                                    p += pw;
                                } else if (*a == 'S') {
                                    /* signal trampoline marker, no data */
                                } else {
                                    break;
                                }
                            }
                        }
                    }
                }
            }
            if (uv->ncies == uv->cap_cies) {
                uv->cap_cies = uv->cap_cies ? uv->cap_cies * 2 : 64;
                uv->cies = ld_need(realloc(uv->cies, uv->cap_cies * sizeof(*uv->cies)));
            }
            uv->cies[uv->ncies++] = cie;
        } else {
            /* FDE */
            uint32_t resolved_cie_id = cie_id;
            if (rcie && rcie->sub) {
                uint64_t add_orig = 0, sub_orig = 0;
                if (rcie->rel->r_extern) {
                    const struct nlist_64 *an = &obj->syms[rcie->rel->r_symbolnum];
                    if ((an->n_type & N_TYPE) == N_SECT && an->n_sect >= 1 && an->n_sect <= obj->nsecs)
                        add_orig = an->n_value;
                } else if (rcie->rel->r_symbolnum >= 1 && rcie->rel->r_symbolnum <= (uint32_t)obj->nsecs) {
                    add_orig = obj->secs[rcie->rel->r_symbolnum - 1].orig_addr;
                }
                if (rcie->sub->r_extern) {
                    const struct nlist_64 *sn = &obj->syms[rcie->sub->r_symbolnum];
                    if ((sn->n_type & N_TYPE) == N_SECT && sn->n_sect >= 1 && sn->n_sect <= obj->nsecs)
                        sub_orig = sn->n_value;
                } else if (rcie->sub->r_symbolnum >= 1 && rcie->sub->r_symbolnum <= (uint32_t)obj->nsecs) {
                    sub_orig = obj->secs[rcie->sub->r_symbolnum - 1].orig_addr;
                }
                int64_t diff = (int64_t)add_orig - (int64_t)sub_orig + (int64_t)(int32_t)cie_id + rcie->addend;
                if (diff <= 0 || diff > (int64_t)cie_ptr_pos) { pos += rec_len; continue; }
                resolved_cie_id = (uint32_t)diff;
            }
            if (resolved_cie_id > cie_ptr_pos) { pos += rec_len; continue; }
            int cie_idx = find_eh_cie(uv, oi, cie_ptr_pos - resolved_cie_id);
            if (cie_idx < 0) { pos += rec_len; continue; }
            const EhCie *cie = &uv->cies[cie_idx];
            uint8_t fw = dw_enc_width(cie->fde_enc);
            if (!fw || rec_len < 8 + (uint32_t)fw * 2) { pos += rec_len; continue; }

            EhFde fde;
            memset(&fde, 0, sizeof(fde));
            fde.oi = oi;
            fde.cie_idx = cie_idx;
            fde.fde_off = (uint32_t)pos;
            fde.fde_len = rec_len;
            fde.pc_begin_off = 8;
            fde.func_si = -1;
            fde.lsda_si = -1;

            uint32_t pc_faddr = (uint32_t)(pos + 8);
            int64_t raw_pc = read_signed_dw(rec + 8, fw);
            const UnwRelSlot *rpc = unw_find_rel(rels, nrels, pc_faddr);
            if (rpc) {
                if (!unw_resolve_target(obj, oi, rpc, (uint64_t)raw_pc,
                                        (cie->fde_enc & DW_EH_PE_pcrel) != 0,
                                        sec->orig_addr + pc_faddr,
                                        &fde.func_is_extern, &fde.func_symnum,
                                        &fde.func_si, &fde.func_off)) {
                    pos += rec_len;
                    continue;
                }
            } else {
                uint64_t target_orig = (cie->fde_enc & DW_EH_PE_pcrel)
                    ? (uint64_t)((int64_t)(sec->orig_addr + pc_faddr) + raw_pc)
                    : (uint64_t)raw_pc;
                unw_find_sec_for_addr(obj, target_orig, &fde.func_si, &fde.func_off);
            }
            if (fde.func_is_extern) {
                int gi = obj->sym_to_gsym[fde.func_symnum];
                if (gi >= 0) {
                    const GSym *g = &g_gsyms[gi];
                    if (!g->defined || g->obj_idx != oi || g->def_sym_idx != (int)fde.func_symnum) {
                        pos += rec_len;
                        continue;
                    }
                }
            }
            if (fde.func_si < 0 || fde.func_si >= obj->nsecs) { pos += rec_len; continue; }
            const InSec *fsec = &obj->secs[fde.func_si];
            if (fsec->out_sec_idx < 0 || g_osecs[fsec->out_sec_idx].seg != OSEG_TEXT ||
                fde.func_off >= fsec->size) {
                pos += rec_len;
                continue;
            }
            fde.func_len = (uint32_t)read_signed_dw(rec + 8 + fw, fw);

            if (cie->has_z) {
                const uint8_t *p = rec + 8 + fw * 2;
                uint64_t aug_len = 0;
                if (read_uleb128(&p, rec_end, &aug_len) && aug_len <= (uint64_t)(rec_end - p)) {
                    uint8_t lw = dw_enc_width(cie->lsda_enc);
                    if (lw && aug_len >= lw) {
                        uint32_t lf_off = (uint32_t)(p - rec);
                        uint32_t lf_addr = (uint32_t)(pos + lf_off);
                        int64_t raw_lsda = read_signed_dw(p, lw);
                        const UnwRelSlot *rl = unw_find_rel(rels, nrels, lf_addr);
                        if (rl) {
                            fde.lsda_field_off = lf_off;
                            if (unw_resolve_target(obj, oi, rl, (uint64_t)raw_lsda,
                                                   (cie->lsda_enc & DW_EH_PE_pcrel) != 0,
                                                   sec->orig_addr + lf_addr,
                                                   &fde.lsda_is_extern, &fde.lsda_symnum,
                                                   &fde.lsda_si, &fde.lsda_off)) {
                                if (fde.lsda_si >= 0 && fde.lsda_si < obj->nsecs &&
                                    obj->secs[fde.lsda_si].out_sec_idx >= 0 &&
                                    fde.lsda_off < obj->secs[fde.lsda_si].size)
                                    fde.has_lsda = true;
                            }
                        } else if (raw_lsda != 0) {
                            fde.lsda_field_off = lf_off;
                            uint64_t target_orig = (cie->lsda_enc & DW_EH_PE_pcrel)
                                ? (uint64_t)((int64_t)(sec->orig_addr + lf_addr) + raw_lsda)
                                : (uint64_t)raw_lsda;
                            unw_find_sec_for_addr(obj, target_orig, &fde.lsda_si, &fde.lsda_off);
                            if (fde.lsda_si >= 0) fde.has_lsda = true;
                        }
                    }
                }
            }
            if (uv->nfdes == uv->cap_fdes) {
                uv->cap_fdes = uv->cap_fdes ? uv->cap_fdes * 2 : 128;
                uv->fdes = ld_need(realloc(uv->fdes, uv->cap_fdes * sizeof(*uv->fdes)));
            }
            uv->fdes[uv->nfdes++] = fde;
            added++;
        }
        pos += rec_len;
    }
    obj->eh_count = added;
    free(rels);
}

typedef struct {
    UnwVecs *workers;
    int next_oi;
    int **worker_objs;
    size_t *worker_nobjs;
    size_t *cie_base;
    int *dst_cu;
    int *dst_eh;
} UnwCollectCtx;

static void unw_collect_worker(int tid, int nthreads, void *ctx) {
    (void)nthreads;
    UnwCollectCtx *uc = (UnwCollectCtx *)ctx;
    UnwVecs *uv = &uc->workers[tid];
    const int batch = 32;
    size_t cap_o = 64, no = 0;
    int *objs = ld_need(malloc(cap_o * sizeof(int)));
    for (;;) {
        int lo = __atomic_fetch_add(&uc->next_oi, batch, __ATOMIC_RELAXED);
        if (lo >= g_nobjs) break;
        int hi = lo + batch;
        if (hi > g_nobjs) hi = g_nobjs;
        for (int oi = lo; oi < hi; ++oi) {
            if (g_objs[oi].cu_sec_idx >= 0) unw_collect_obj_cu(oi, uv);
            if (g_objs[oi].eh_sec_idx >= 0) unw_collect_obj_eh(oi, uv);
            if (g_objs[oi].cu_count > 0 || g_objs[oi].eh_count > 0) {
                if (no == cap_o) { cap_o *= 2; objs = ld_need(realloc(objs, cap_o * sizeof(int))); }
                objs[no++] = oi;
            }
        }
    }
    uc->worker_objs[tid] = objs;
    uc->worker_nobjs[tid] = no;
}

static void unw_merge_worker(int tid, int nthreads, void *ctx) {
    (void)nthreads;
    UnwCollectCtx *uc = (UnwCollectCtx *)ctx;
    UnwVecs *uv = &uc->workers[tid];
    int cie_base = (int)uc->cie_base[tid];
    if (uv->ncies) memcpy(g_eh_cies + uc->cie_base[tid], uv->cies, uv->ncies * sizeof(*g_eh_cies));
    for (size_t k = 0; k < uc->worker_nobjs[tid]; ++k) {
        int oi = uc->worker_objs[tid][k];
        InObj *obj = &g_objs[oi];
        if (obj->cu_count > 0) {
            int dst = uc->dst_cu[oi];
            memcpy(g_cu + dst, uv->cu + obj->cu_first, (size_t)obj->cu_count * sizeof(*g_cu));
            obj->cu_first = dst;
        }
        if (obj->eh_count > 0) {
            int dst = uc->dst_eh[oi];
            EhFde *src = uv->fdes + obj->eh_first;
            for (int e = 0; e < obj->eh_count; ++e) {
                src[e].cie_idx += cie_base;
                g_eh_fdes[dst + e] = src[e];
            }
            obj->eh_first = dst;
        }
    }
}

static void unw_collect_all(int threads) {
    if (options.no_unwind || g_nobjs == 0) return;
    int nt = (g_nobjs >= 64 && threads > 1) ? threads : 1;
    if (nt > g_nobjs) nt = g_nobjs;
    if (nt <= 1) {
        UnwVecs uv = { g_cu, g_ncu, g_cap_cu, g_eh_cies, g_neh_cies, g_cap_eh_cies,
                        g_eh_fdes, g_neh_fdes, g_cap_eh_fdes };
        for (int oi = 0; oi < g_nobjs; ++oi) {
            if (g_objs[oi].cu_sec_idx >= 0) unw_collect_obj_cu(oi, &uv);
            if (g_objs[oi].eh_sec_idx >= 0) unw_collect_obj_eh(oi, &uv);
        }
        g_cu = uv.cu; g_ncu = uv.ncu; g_cap_cu = uv.cap_cu;
        g_eh_cies = uv.cies; g_neh_cies = uv.ncies; g_cap_eh_cies = uv.cap_cies;
        g_eh_fdes = uv.fdes; g_neh_fdes = uv.nfdes; g_cap_eh_fdes = uv.cap_fdes;
        return;
    }
    UnwVecs *workers = ld_need(calloc((size_t)nt, sizeof(*workers)));
    int **wobjs = ld_need(calloc((size_t)nt, sizeof(*wobjs)));
    size_t *wnobjs = ld_need(calloc((size_t)nt, sizeof(*wnobjs)));
    size_t *cie_base = ld_need(calloc((size_t)nt, sizeof(*cie_base)));
    int *dst_cu = ld_need(malloc((size_t)g_nobjs * sizeof(int)));
    int *dst_eh = ld_need(malloc((size_t)g_nobjs * sizeof(int)));
    UnwCollectCtx ctx = { workers, 0, wobjs, wnobjs, cie_base, dst_cu, dst_eh };
    pool_run(nt, unw_collect_worker, &ctx);
    size_t add_cu = 0, add_cie = 0, add_fde = 0;
    for (int t = 0; t < nt; ++t) {
        cie_base[t] = g_neh_cies + add_cie;
        add_cie += workers[t].ncies;
    }
    /* Scatter into canonical object order so __eh_frame/__unwind_info are byte-exact across -j. */
    for (int oi = 0; oi < g_nobjs; ++oi) {
        dst_cu[oi] = (int)(g_ncu + add_cu);
        add_cu += (size_t)g_objs[oi].cu_count;
        dst_eh[oi] = (int)(g_neh_fdes + add_fde);
        add_fde += (size_t)g_objs[oi].eh_count;
    }
    if (add_cu > 0) {
        g_cu = ld_need(realloc(g_cu, (g_ncu + add_cu) * sizeof(*g_cu)));
        g_cap_cu = g_ncu + add_cu;
    }
    if (add_cie > 0) {
        g_eh_cies = ld_need(realloc(g_eh_cies, (g_neh_cies + add_cie) * sizeof(*g_eh_cies)));
        g_cap_eh_cies = g_neh_cies + add_cie;
    }
    if (add_fde > 0) {
        g_eh_fdes = ld_need(realloc(g_eh_fdes, (g_neh_fdes + add_fde) * sizeof(*g_eh_fdes)));
        g_cap_eh_fdes = g_neh_fdes + add_fde;
    }
    pool_run(nt, unw_merge_worker, &ctx);
    g_ncu += add_cu;
    g_neh_cies += add_cie;
    g_neh_fdes += add_fde;
    for (int t = 0; t < nt; ++t) {
        free(wobjs[t]);
        free(workers[t].cu);
        free(workers[t].cies);
        free(workers[t].fdes);
    }
    free(dst_cu); free(dst_eh); free(cie_base);
    free(wobjs); free(wnobjs);
    free(workers);
}

static void unw_mark_personalities(uint8_t *flags) {
    if (options.no_unwind) return;
    for (size_t i = 0; i < g_ncu; ++i) {
        const CuEntry *ce = &g_cu[i];
        if (ce->dead || !ce->has_pers) continue;
        if ((ce->encoding & UNWIND_ARM64_MODE_MASK) == UNWIND_ARM64_MODE_DWARF) continue;
        const InObj *obj = &g_objs[ce->oi];
        if (obj->secs[ce->func_si].out_sec_idx < 0) continue;
        UnwPersRef ref;
        if (!unw_pers_key(obj, ce->oi, ce->pers_is_extern, ce->pers_symnum,
                          ce->pers_si, ce->pers_off, &ref)) continue;
        if (ref.kind == UNW_PERS_GSYM) {
            GSym *g = &g_gsyms[ref.gi];
            if (!g->defined) {
                uint8_t bits = REF_ANY | REF_GOT;
                if (g->is_weak_ref && g->is_strong_ref)
                    bits |= (obj->syms[ce->pers_symnum].n_desc & N_WEAK_REF) ? REF_WEAK : REF_STRONG;
                flags[ref.gi] |= bits;
            } else {
                flags[ref.gi] |= REF_GOT_LOCAL;
            }
        } else if (ref.kind == UNW_PERS_LGOT) {
            InObj *mobj = &g_objs[ref.oi];
            if (mobj->sym_to_lgot[ref.symnum] == -1) {
                mobj->sym_to_lgot[ref.symnum] = -2;
                if (mobj->nlgots == mobj->cap_lgots) {
                    mobj->cap_lgots = mobj->cap_lgots ? mobj->cap_lgots * 2 : 16;
                    mobj->lgots = ld_need(realloc(mobj->lgots, (size_t)mobj->cap_lgots * sizeof(ObjLocalGot)));
                }
                mobj->lgots[mobj->nlgots++] = (ObjLocalGot){ ref.symnum, -1 };
            }
        } else {
            unw_get_or_add_sec_got(&ref);
        }
    }
    for (size_t i = 0; i < g_neh_fdes; ++i) {
        const EhFde *fde = &g_eh_fdes[i];
        if (fde->dead) continue;
        const InObj *obj = &g_objs[fde->oi];
        if (obj->secs[fde->func_si].out_sec_idx < 0) continue;
        const EhCie *cie = &g_eh_cies[fde->cie_idx];
        if (!cie->has_pers) continue;
        UnwPersRef ref;
        if (!unw_pers_key(obj, cie->oi, cie->pers_is_extern, cie->pers_symnum,
                          cie->pers_si, cie->pers_off, &ref)) continue;
        if (ref.kind == UNW_PERS_GSYM) {
            GSym *g = &g_gsyms[ref.gi];
            if (!g->defined) {
                uint8_t bits = REF_ANY | REF_GOT;
                if (g->is_weak_ref && g->is_strong_ref)
                    bits |= (obj->syms[cie->pers_symnum].n_desc & N_WEAK_REF) ? REF_WEAK : REF_STRONG;
                flags[ref.gi] |= bits;
            } else {
                flags[ref.gi] |= REF_GOT_LOCAL;
            }
        } else if (ref.kind == UNW_PERS_LGOT) {
            InObj *mobj = &g_objs[ref.oi];
            if (mobj->sym_to_lgot[ref.symnum] == -1) {
                mobj->sym_to_lgot[ref.symnum] = -2;
                if (mobj->nlgots == mobj->cap_lgots) {
                    mobj->cap_lgots = mobj->cap_lgots ? mobj->cap_lgots * 2 : 16;
                    mobj->lgots = ld_need(realloc(mobj->lgots, (size_t)mobj->cap_lgots * sizeof(ObjLocalGot)));
                }
                mobj->lgots[mobj->nlgots++] = (ObjLocalGot){ ref.symnum, -1 };
            }
        } else {
            unw_get_or_add_sec_got(&ref);
        }
    }
}

typedef struct {
    int oi, si;
    uint64_t off;
    int fde_idx;
} EhFdeMapSlot;

static int unw_lookup_fde(const EhFdeMapSlot *ht, size_t cap, int oi, int si, uint64_t off) {
    if (!cap) return -1;
    uint64_t h = mix_key(((uint64_t)(uint32_t)oi << 32) | (uint32_t)si) ^ mix_key(off);
    size_t pos = (size_t)h & (cap - 1);
    while (ht[pos].fde_idx >= 0) {
        if (ht[pos].oi == oi && ht[pos].si == si && ht[pos].off == off) return ht[pos].fde_idx;
        pos = (pos + 1) & (cap - 1);
    }
    return -1;
}

static bool unw_has_live_entries(bool *out_need_eh) {
    *out_need_eh = false;
    if (options.no_unwind) return false;
    bool any = false;
    for (size_t i = 0; i < g_ncu; ++i) {
        const CuEntry *ce = &g_cu[i];
        if (ce->dead || g_objs[ce->oi].secs[ce->func_si].out_sec_idx < 0) continue;
        any = true;
        if ((ce->encoding & UNWIND_ARM64_MODE_MASK) == UNWIND_ARM64_MODE_DWARF)
            *out_need_eh = true;
    }
    if (g_neh_fdes > 0) {
        /* Conservative check: reserve __eh_frame if any live FDE might not be covered by compact unwind */
        for (size_t i = 0; i < g_neh_fdes; ++i) {
            const EhFde *fde = &g_eh_fdes[i];
            if (fde->dead || g_objs[fde->oi].secs[fde->func_si].out_sec_idx < 0) continue;
            any = true;
            *out_need_eh = true;
            break;
        }
    }
    return any;
}

static void unw_eh_push_bytes(const void *data, size_t len, size_t *cap) {
    if (g_eh_size + len > *cap) {
        size_t ncap = *cap ? *cap : 4096;
        while (ncap < g_eh_size + len) ncap *= 2;
        g_eh_buf = ld_need(realloc(g_eh_buf, ncap));
        *cap = ncap;
    }
    memcpy(g_eh_buf + g_eh_size, data, len);
    g_eh_size += len;
}

static void unw_eh_push_patch(EhPatch p) {
    if (g_neh_patches == g_cap_eh_patches) {
        g_cap_eh_patches = g_cap_eh_patches ? g_cap_eh_patches * 2 : 64;
        g_eh_patches = ld_need(realloc(g_eh_patches, g_cap_eh_patches * sizeof(*g_eh_patches)));
    }
    g_eh_patches[g_neh_patches++] = p;
}

static uint32_t unw_emit_cie_if_needed(int cie_idx, size_t *eh_cap) {
    EhCie *cie = &g_eh_cies[cie_idx];
    if (cie->out_off != UINT32_MAX) return cie->out_off;
    uint32_t out_off = (uint32_t)g_eh_size;
    cie->out_off = out_off;
    const InObj *obj = &g_objs[cie->oi];
    const InSec *esec = &obj->secs[obj->eh_sec_idx];
    unw_eh_push_bytes(esec->base + esec->fileoff + cie->cie_off, cie->cie_len, eh_cap);
    if (cie->has_pers) {
        uint8_t pw = dw_enc_width(cie->pers_enc);
        bool is_pcrel = (cie->pers_enc & DW_EH_PE_pcrel) != 0;
        bool is_ind = (cie->pers_enc & DW_EH_PE_indirect) != 0;
        if (!is_pcrel && pw == 8) {
            g_eh_buf[out_off + cie->pers_enc_off] = DW_EH_PE_indirect | DW_EH_PE_pcrel | DW_EH_PE_sdata8;
            is_pcrel = true;
            is_ind = true;
        }
        UnwPersRef pref;
        if (unw_pers_key(obj, cie->oi, cie->pers_is_extern, cie->pers_symnum,
                         cie->pers_si, cie->pers_off, &pref)) {
            unw_eh_push_patch((EhPatch){
                .out_off = out_off + cie->pers_field_off,
                .width = pw,
                .is_pcrel = is_pcrel,
                .is_indirect = is_ind,
                .is_pers = true,
                .pers = pref,
            });
        }
    }
    return out_off;
}

static uint32_t unw_emit_fde(int fde_idx, uint64_t func_vm, uint64_t lsda_vm, bool has_lsda, size_t *eh_cap) {
    EhFde *fde = &g_eh_fdes[fde_idx];
    fde->consumed = true;
    uint32_t cie_out = unw_emit_cie_if_needed(fde->cie_idx, eh_cap);
    EhCie *cie = &g_eh_cies[fde->cie_idx];
    const InObj *obj = &g_objs[fde->oi];
    const InSec *esec = &obj->secs[obj->eh_sec_idx];

    uint32_t fde_out = (uint32_t)g_eh_size;
    unw_eh_push_bytes(esec->base + esec->fileoff + fde->fde_off, fde->fde_len, eh_cap);

    /* Rewrite CIE pointer relative to its new offset. */
    uint32_t cie_ptr = (fde_out + 4) - cie_out;
    memcpy(g_eh_buf + fde_out + 4, &cie_ptr, 4);

    /* Rewrite PC begin encoding/patch. */
    uint8_t fw = dw_enc_width(cie->fde_enc);
    if (!(cie->fde_enc & DW_EH_PE_pcrel) && cie->fde_enc_off && fw == 8)
        g_eh_buf[cie_out + cie->fde_enc_off] = DW_EH_PE_pcrel | DW_EH_PE_absptr;
    else if (!(cie->fde_enc & DW_EH_PE_pcrel) && cie->fde_enc_off && fw == 4)
        g_eh_buf[cie_out + cie->fde_enc_off] = DW_EH_PE_pcrel | DW_EH_PE_sdata4;
    unw_eh_push_patch((EhPatch){
        .out_off = fde_out + fde->pc_begin_off,
        .width = fw,
        .is_pcrel = true,
        .is_indirect = false,
        .is_pers = false,
        .target_vm = func_vm,
    });

    if (has_lsda && fde->lsda_field_off) {
        uint8_t lw = dw_enc_width(cie->lsda_enc);
        if (!(cie->lsda_enc & DW_EH_PE_pcrel) && cie->lsda_enc_off && lw == 8)
            g_eh_buf[cie_out + cie->lsda_enc_off] = DW_EH_PE_pcrel | DW_EH_PE_absptr;
        else if (!(cie->lsda_enc & DW_EH_PE_pcrel) && cie->lsda_enc_off && lw == 4)
            g_eh_buf[cie_out + cie->lsda_enc_off] = DW_EH_PE_pcrel | DW_EH_PE_sdata4;
        unw_eh_push_patch((EhPatch){
            .out_off = fde_out + fde->lsda_field_off,
            .width = lw,
            .is_pcrel = true,
            .is_indirect = false,
            .is_pers = false,
            .target_vm = lsda_vm,
        });
    }
    return fde_out;
}

typedef struct {
    UnwPersRef ref;
    uint32_t count;
    int got_slot;
} PersCount;

static int cmp_pers_count(const void *a, const void *b) {
    const PersCount *pa = a, *pb = b;
    if (pa->count != pb->count) return pa->count > pb->count ? -1 : 1;
    return pa->got_slot < pb->got_slot ? -1 : pa->got_slot > pb->got_slot ? 1 : 0;
}

typedef struct {
    uint32_t enc;
    uint32_t count;
} EncCount;

static int cmp_enc_count(const void *a, const void *b) {
    const EncCount *ea = a, *eb = b;
    if (ea->count != eb->count) return ea->count > eb->count ? -1 : 1;
    return ea->enc < eb->enc ? -1 : ea->enc > eb->enc ? 1 : 0;
}

static int cmp_unw_out(const void *a, const void *b) {
    const UnwOutEntry *ea = a, *eb = b;
    if (ea->func_vm_off != eb->func_vm_off) return ea->func_vm_off < eb->func_vm_off ? -1 : 1;
    if (ea->has_lsda != eb->has_lsda) return ea->has_lsda ? -1 : 1;
    bool za = ea->encoding == 0, zb = eb->encoding == 0;
    if (za != zb) return za ? 1 : -1;
    if (ea->sort_oi != eb->sort_oi) return ea->sort_oi < eb->sort_oi ? -1 : 1;
    return ea->sort_idx < eb->sort_idx ? -1 : ea->sort_idx > eb->sort_idx ? 1 : 0;
}

typedef struct {
    size_t start;
    uint16_t count;
    bool compressed;
    uint32_t page_off;
    uint32_t page_size;
    uint32_t first_func_off;
    uint32_t lsda_start;
    uint16_t local_enc_count;
} UnwPage;

typedef struct { uint32_t enc; uint8_t idx; bool used; } UnwCommonSlot;
typedef struct { uint32_t enc; uint8_t idx; bool used; } UnwLocalEncSlot;

typedef struct {
    const UnwPage *pages;
    size_t n_pages;
    const UnwOutEntry *outs;
    const UnwCommonSlot *common_ht;
    uint32_t common_count;
} UnwPageEmitCtx;

static void unw_emit_pages_worker(int tid, int nthreads, void *ctx) {
    UnwPageEmitCtx *pc = (UnwPageEmitCtx *)ctx;
    size_t lo = pc->n_pages * (size_t)tid / (size_t)nthreads;
    size_t hi = pc->n_pages * (size_t)(tid + 1) / (size_t)nthreads;
    UnwLocalEncSlot local_ht[512];
    uint32_t local_encs[256];
    for (size_t p = lo; p < hi; ++p) {
        const UnwPage *pg = &pc->pages[p];
        uint8_t *dst = g_unw_buf + pg->page_off;
        if (pg->compressed) {
            uint16_t entry_off = (uint16_t)sizeof(struct unwind_info_compressed_second_level_page_header);
            uint16_t enc_off = (uint16_t)(entry_off + pg->count * 4);
            memset(local_ht, 0, sizeof(local_ht));
            uint16_t local_count = 0;
            for (uint16_t k = 0; k < pg->count; ++k) {
                const UnwOutEntry *e = &pc->outs[pg->start + k];
                uint32_t delta = e->func_vm_off - pg->first_func_off;
                uint32_t enc = e->encoding;
                uint32_t eidx = 0;
                size_t cp = (size_t)mix_key(enc) & 255u;
                bool found = false;
                while (pc->common_ht[cp].used) {
                    if (pc->common_ht[cp].enc == enc) { eidx = pc->common_ht[cp].idx; found = true; break; }
                    cp = (cp + 1) & 255u;
                }
                if (!found) {
                    size_t lp = (size_t)mix_key(enc) & 511u;
                    while (local_ht[lp].used && local_ht[lp].enc != enc) lp = (lp + 1) & 511u;
                    if (!local_ht[lp].used) {
                        local_encs[local_count] = enc;
                        local_ht[lp] = (UnwLocalEncSlot){ enc, (uint8_t)local_count, true };
                        eidx = pc->common_count + local_count;
                        local_count++;
                    } else {
                        eidx = pc->common_count + local_ht[lp].idx;
                    }
                }
                uint32_t word = (delta & 0x00FFFFFFu) | ((eidx & 0xFFu) << 24);
                memcpy(dst + entry_off + (size_t)k * 4, &word, 4);
            }
            struct unwind_info_compressed_second_level_page_header ch = {
                .kind = UNWIND_SECOND_LEVEL_COMPRESSED,
                .entryPageOffset = entry_off,
                .entryCount = pg->count,
                .encodingsPageOffset = enc_off,
                .encodingsCount = local_count,
            };
            memcpy(dst, &ch, sizeof(ch));
            if (local_count) memcpy(dst + enc_off, local_encs, (size_t)local_count * 4);
        } else {
            uint16_t entry_off = (uint16_t)sizeof(struct unwind_info_regular_second_level_page_header);
            struct unwind_info_regular_second_level_page_header rh = {
                .kind = UNWIND_SECOND_LEVEL_REGULAR,
                .entryPageOffset = entry_off,
                .entryCount = pg->count,
            };
            memcpy(dst, &rh, sizeof(rh));
            for (uint16_t k = 0; k < pg->count; ++k) {
                const UnwOutEntry *e = &pc->outs[pg->start + k];
                struct unwind_info_regular_second_level_entry re = {
                    .functionOffset = e->func_vm_off,
                    .encoding = e->encoding,
                };
                memcpy(dst + entry_off + (size_t)k * sizeof(re), &re, sizeof(re));
            }
        }
    }
}

typedef struct {
    UnwOutEntry *outs;
    const size_t *bpos;
    const size_t *bcnt;
    int nb;
    int next_b;
} UnwSortCtx;

static void unw_sort_buckets_worker(int tid, int nthreads, void *ctx) {
    (void)tid; (void)nthreads;
    UnwSortCtx *sc = (UnwSortCtx *)ctx;
    for (;;) {
        int b = __atomic_fetch_add(&sc->next_b, 1, __ATOMIC_RELAXED);
        if (b >= sc->nb) break;
        if (sc->bcnt[b] > 1) qsort(sc->outs + sc->bpos[b], sc->bcnt[b], sizeof(UnwOutEntry), cmp_unw_out);
    }
}

static bool unw_build_outputs(int threads) {
    free(g_unw_buf); g_unw_buf = NULL; g_unw_size = 0; g_unw_npers = 0; g_unw_pers_arr_off = 0;
    free(g_eh_buf); g_eh_buf = NULL; g_eh_size = 0;
    g_neh_patches = 0;

    for (size_t i = 0; i < g_neh_cies; ++i) g_eh_cies[i].out_off = UINT32_MAX;
    for (size_t i = 0; i < g_neh_fdes; ++i) g_eh_fdes[i].consumed = false;

    /* Index live FDEs by (oi, func_si, func_off). */
    size_t fde_cap = 0;
    EhFdeMapSlot *fde_ht = NULL;
    if (g_neh_fdes > 0) {
        fde_cap = 16;
        while (fde_cap < g_neh_fdes * 2) fde_cap *= 2;
        fde_ht = ld_need(malloc(fde_cap * sizeof(*fde_ht)));
        for (size_t i = 0; i < fde_cap; ++i) fde_ht[i].fde_idx = -1;
        for (size_t i = 0; i < g_neh_fdes; ++i) {
            const EhFde *fde = &g_eh_fdes[i];
            if (fde->dead || g_objs[fde->oi].secs[fde->func_si].out_sec_idx < 0) continue;
            uint64_t h = mix_key(((uint64_t)(uint32_t)fde->oi << 32) | (uint32_t)fde->func_si) ^ mix_key(fde->func_off);
            size_t pos = (size_t)h & (fde_cap - 1);
            while (fde_ht[pos].fde_idx >= 0) pos = (pos + 1) & (fde_cap - 1);
            fde_ht[pos] = (EhFdeMapSlot){ fde->oi, fde->func_si, fde->func_off, (int)i };
        }
    }

    /* Count live personality usage across compact (non-DWARF) entries. */
    PersCount *pcounts = NULL;
    size_t npcounts = 0, cap_pcounts = 0;
    for (size_t i = 0; i < g_ncu; ++i) {
        const CuEntry *ce = &g_cu[i];
        if (ce->dead || !ce->has_pers) continue;
        if ((ce->encoding & UNWIND_ARM64_MODE_MASK) == UNWIND_ARM64_MODE_DWARF) continue;
        const InObj *obj = &g_objs[ce->oi];
        if (obj->secs[ce->func_si].out_sec_idx < 0) continue;
        UnwPersRef ref;
        if (!unw_pers_key(obj, ce->oi, ce->pers_is_extern, ce->pers_symnum,
                          ce->pers_si, ce->pers_off, &ref)) continue;
        size_t found = npcounts;
        for (size_t k = 0; k < npcounts; ++k) {
            if (unw_pers_equal(&pcounts[k].ref, &ref)) { found = k; break; }
        }
        if (found == npcounts) {
            if (npcounts == cap_pcounts) {
                cap_pcounts = cap_pcounts ? cap_pcounts * 2 : 8;
                pcounts = ld_need(realloc(pcounts, cap_pcounts * sizeof(*pcounts)));
            }
            pcounts[npcounts++] = (PersCount){ ref, 1, unw_pers_got_slot(&ref) };
        } else {
            pcounts[found].count++;
        }
    }
    if (npcounts > 1) qsort(pcounts, npcounts, sizeof(*pcounts), cmp_pers_count);
    uint32_t npers = (uint32_t)(npcounts < UNW_MAX_PERSONALITIES ? npcounts : UNW_MAX_PERSONALITIES);
    g_unw_npers = npers;
    for (uint32_t k = 0; k < npers; ++k) {
        g_unw_pers[k] = pcounts[k].ref;
        g_unw_pers[k].got_slot = pcounts[k].got_slot;
    }
    free(pcounts);

    /* Collect all output entries (compact + DWARF). */
    size_t out_cap = g_ncu + g_neh_fdes + 1;
    UnwOutEntry *outs = ld_need(malloc(out_cap * sizeof(*outs)));
    size_t nouts = 0;
    size_t eh_cap = 0;

    for (size_t i = 0; i < g_ncu; ++i) {
        const CuEntry *ce = &g_cu[i];
        if (ce->dead) continue;
        const InObj *obj = &g_objs[ce->oi];
        const InSec *fsec = &obj->secs[ce->func_si];
        if (fsec->out_sec_idx < 0) continue;
        uint64_t func_vm = g_osecs[fsec->out_sec_idx].vmaddr + fsec->out_off + ce->func_off;
        uint64_t func_vm_off64 = func_vm - g_base_vm;
        if (func_vm_off64 > UINT32_MAX - 2) {
            free(fde_ht); free(outs);
            fprintf(stderr, "UNSUPPORTED: unwind function offset exceeds 32-bit range\n");
            return false;
        }

        uint32_t enc = ce->encoding & ~UNWIND_PERSONALITY_MASK;
        uint32_t mode = enc & UNWIND_ARM64_MODE_MASK;
        bool has_lsda = ce->has_lsda && ce->lsda_si >= 0 && obj->secs[ce->lsda_si].out_sec_idx >= 0;
        uint64_t lsda_vm = 0;
        if (has_lsda) {
            const InSec *lsec = &obj->secs[ce->lsda_si];
            lsda_vm = g_osecs[lsec->out_sec_idx].vmaddr + lsec->out_off + ce->lsda_off;
            if (lsda_vm - g_base_vm > UINT32_MAX) {
                free(fde_ht); free(outs);
                fprintf(stderr, "UNSUPPORTED: unwind LSDA offset exceeds 32-bit range\n");
                return false;
            }
        }

        int fde_idx = unw_lookup_fde(fde_ht, fde_cap, ce->oi, ce->func_si, ce->func_off);
        bool force_dwarf = (mode == UNWIND_ARM64_MODE_DWARF);
        if (!force_dwarf && ce->has_pers) {
            UnwPersRef ref;
            if (unw_pers_key(obj, ce->oi, ce->pers_is_extern, ce->pers_symnum,
                             ce->pers_si, ce->pers_off, &ref)) {
                uint32_t pidx = 0;
                for (uint32_t k = 0; k < npers; ++k) {
                    if (unw_pers_equal(&g_unw_pers[k], &ref)) { pidx = k + 1; break; }
                }
                if (pidx == 0) {
                    if (fde_idx >= 0) force_dwarf = true;
                    else {
                        free(fde_ht); free(outs);
                        fprintf(stderr, "UNSUPPORTED: more than 3 compact unwind personalities without DWARF fallback in %s\n", obj->name);
                        return false;
                    }
                } else {
                    enc |= (pidx << 28);
                }
            }
        }

        if (force_dwarf) {
            if (fde_idx < 0) {
                if (ce->func_len == 0) continue;
                free(fde_ht); free(outs);
                fprintf(stderr, "UNSUPPORTED: DWARF compact unwind entry without __eh_frame FDE in %s\n", obj->name);
                return false;
            }
            const EhFde *fde = &g_eh_fdes[fde_idx];
            uint64_t fde_lsda_vm = lsda_vm;
            bool fde_has_lsda = has_lsda;
            if (!fde_has_lsda && fde->has_lsda && fde->lsda_si >= 0 &&
                obj->secs[fde->lsda_si].out_sec_idx >= 0) {
                const InSec *lsec = &obj->secs[fde->lsda_si];
                fde_lsda_vm = g_osecs[lsec->out_sec_idx].vmaddr + lsec->out_off + fde->lsda_off;
                fde_has_lsda = true;
            }
            uint32_t fde_out = unw_emit_fde(fde_idx, func_vm, fde_lsda_vm, fde_has_lsda, &eh_cap);
            if (fde_out > UNWIND_ARM64_DWARF_SECTION_OFFSET) {
                free(fde_ht); free(outs);
                fprintf(stderr, "UNSUPPORTED: __eh_frame exceeds 16 MiB compact unwind DWARF offset limit\n");
                return false;
            }
            outs[nouts++] = (UnwOutEntry){
                .func_vm_off = (uint32_t)func_vm_off64,
                .func_len = ce->func_len ? ce->func_len : fde->func_len,
                .encoding = UNWIND_ARM64_MODE_DWARF | fde_out,
                .lsda_vm_off = 0,
                .has_lsda = false,
                .sort_oi = ce->oi,
                .sort_idx = (int)i,
            };
        } else {
            if (fde_idx >= 0) g_eh_fdes[fde_idx].consumed = true;
            if (has_lsda) enc |= UNWIND_HAS_LSDA;
            else enc &= ~UNWIND_HAS_LSDA;
            outs[nouts++] = (UnwOutEntry){
                .func_vm_off = (uint32_t)func_vm_off64,
                .func_len = ce->func_len,
                .encoding = enc,
                .lsda_vm_off = has_lsda ? (uint32_t)(lsda_vm - g_base_vm) : 0,
                .has_lsda = has_lsda,
                .sort_oi = ce->oi,
                .sort_idx = (int)i,
            };
        }
    }

    /* Emit standalone __eh_frame FDEs (e.g. hand-written assembly without __compact_unwind). */
    for (size_t i = 0; i < g_neh_fdes; ++i) {
        EhFde *fde = &g_eh_fdes[i];
        if (fde->dead || fde->consumed) continue;
        const InObj *obj = &g_objs[fde->oi];
        const InSec *fsec = &obj->secs[fde->func_si];
        if (fsec->out_sec_idx < 0) continue;
        uint64_t func_vm = g_osecs[fsec->out_sec_idx].vmaddr + fsec->out_off + fde->func_off;
        uint64_t func_vm_off64 = func_vm - g_base_vm;
        if (func_vm_off64 > UINT32_MAX - 2) {
            free(fde_ht); free(outs);
            fprintf(stderr, "UNSUPPORTED: __eh_frame function offset exceeds 32-bit range\n");
            return false;
        }
        bool has_lsda = fde->has_lsda && fde->lsda_si >= 0 && obj->secs[fde->lsda_si].out_sec_idx >= 0;
        uint64_t lsda_vm = 0;
        if (has_lsda) {
            const InSec *lsec = &obj->secs[fde->lsda_si];
            lsda_vm = g_osecs[lsec->out_sec_idx].vmaddr + lsec->out_off + fde->lsda_off;
        }
        uint32_t fde_out = unw_emit_fde((int)i, func_vm, lsda_vm, has_lsda, &eh_cap);
        if (fde_out > UNWIND_ARM64_DWARF_SECTION_OFFSET) {
            free(fde_ht); free(outs);
            fprintf(stderr, "UNSUPPORTED: __eh_frame exceeds 16 MiB compact unwind DWARF offset limit\n");
            return false;
        }
        outs[nouts++] = (UnwOutEntry){
            .func_vm_off = (uint32_t)func_vm_off64,
            .func_len = fde->func_len,
            .encoding = UNWIND_ARM64_MODE_DWARF | fde_out,
            .lsda_vm_off = 0,
            .has_lsda = false,
            .sort_oi = fde->oi,
            .sort_idx = (int)(g_ncu + i),
        };
    }
    free(fde_ht);

    if (g_eh_size > 0) {
        uint32_t zero_term = 0;
        unw_eh_push_bytes(&zero_term, 4, &eh_cap);
    }

    if (nouts == 0) {
        free(outs);
        return true;
    }

    if (nouts >= 8192 && threads > 1) {
        enum { UNW_BUCKETS = 128 };
        uint32_t min_off = outs[0].func_vm_off, max_off = outs[0].func_vm_off;
        for (size_t i = 1; i < nouts; ++i) {
            uint32_t v = outs[i].func_vm_off;
            if (v < min_off) min_off = v;
            if (v > max_off) max_off = v;
        }
        uint64_t span = (uint64_t)(max_off - min_off) + 1;
        size_t bcnt[UNW_BUCKETS] = {0}, bpos[UNW_BUCKETS], bcur[UNW_BUCKETS];
        uint8_t *bidx = ld_need(malloc(nouts));
        for (size_t i = 0; i < nouts; ++i) {
            uint32_t b = (uint32_t)(((uint64_t)(outs[i].func_vm_off - min_off) * UNW_BUCKETS) / span);
            if (b >= UNW_BUCKETS) b = UNW_BUCKETS - 1;
            bidx[i] = (uint8_t)b;
            bcnt[b]++;
        }
        size_t acc = 0;
        for (int b = 0; b < UNW_BUCKETS; ++b) { bpos[b] = bcur[b] = acc; acc += bcnt[b]; }
        UnwOutEntry *tmp = ld_need(malloc(nouts * sizeof(*tmp)));
        for (size_t i = 0; i < nouts; ++i) tmp[bcur[bidx[i]]++] = outs[i];
        free(bidx);
        free(outs);
        outs = tmp;
        UnwSortCtx sctx = { outs, bpos, bcnt, UNW_BUCKETS, 0 };
        pool_run(threads < UNW_BUCKETS ? threads : UNW_BUCKETS, unw_sort_buckets_worker, &sctx);
    } else {
        qsort(outs, nouts, sizeof(*outs), cmp_unw_out);
    }

    /* Deduplicate identical start addresses and fold adjacent identical non-LSDA non-DWARF entries. */
    size_t w = 0;
    uint64_t max_end = 0;
    for (size_t i = 0; i < nouts; ++i) {
        UnwOutEntry e = outs[i];
        uint64_t end = (uint64_t)e.func_vm_off + (e.func_len ? e.func_len : 1);
        if (end > max_end) max_end = end;
        if (w > 0 && outs[w - 1].func_vm_off == e.func_vm_off) continue;
        if (w > 0 && outs[w - 1].encoding == e.encoding &&
            !outs[w - 1].has_lsda && !e.has_lsda &&
            (e.encoding & UNWIND_ARM64_MODE_MASK) != UNWIND_ARM64_MODE_DWARF &&
            (e.encoding == 0 || (uint64_t)outs[w - 1].func_vm_off + outs[w - 1].func_len == e.func_vm_off)) {
            uint64_t pend = (uint64_t)outs[w - 1].func_vm_off + outs[w - 1].func_len;
            if (end > pend) outs[w - 1].func_len = (uint32_t)(end - outs[w - 1].func_vm_off);
            continue;
        }
        outs[w++] = e;
    }
    nouts = w;
    uint32_t sentinel_off = max_end + 1 <= UINT32_MAX ? (uint32_t)(max_end + 1) : UINT32_MAX;

    /* Count encoding frequencies for common encodings array (max 127, count >= 2). */
    size_t eht_cap = 16;
    while (eht_cap < nouts * 2) eht_cap *= 2;
    typedef struct { uint32_t enc, count; bool used; } EncSlot;
    EncSlot *eht = ld_need(calloc(eht_cap, sizeof(*eht)));
    size_t n_distinct = 0;
    for (size_t i = 0; i < nouts; ++i) {
        uint32_t enc = outs[i].encoding;
        size_t pos = (size_t)mix_key(enc) & (eht_cap - 1);
        while (eht[pos].used && eht[pos].enc != enc) pos = (pos + 1) & (eht_cap - 1);
        if (!eht[pos].used) { eht[pos] = (EncSlot){ enc, 1, true }; n_distinct++; }
        else eht[pos].count++;
    }
    EncCount *ecounts = ld_need(malloc((n_distinct ? n_distinct : 1) * sizeof(*ecounts)));
    size_t ne = 0;
    for (size_t i = 0; i < eht_cap; ++i) {
        if (eht[i].used && eht[i].count >= 2) ecounts[ne++] = (EncCount){ eht[i].enc, eht[i].count };
    }
    free(eht);
    if (ne > 1) qsort(ecounts, ne, sizeof(*ecounts), cmp_enc_count);
    uint32_t common_count = (uint32_t)(ne < UNW_MAX_COMMON_ENCODINGS ? ne : UNW_MAX_COMMON_ENCODINGS);
    uint32_t common_encs[UNW_MAX_COMMON_ENCODINGS];
    UnwCommonSlot common_ht[256];
    memset(common_ht, 0, sizeof(common_ht));
    for (uint32_t k = 0; k < common_count; ++k) {
        common_encs[k] = ecounts[k].enc;
        size_t pos = (size_t)mix_key(ecounts[k].enc) & 255u;
        while (common_ht[pos].used) pos = (pos + 1) & 255u;
        common_ht[pos] = (UnwCommonSlot){ ecounts[k].enc, (uint8_t)k, true };
    }
    free(ecounts);

    /* Collect LSDA table in ascending function order. */
    struct unwind_info_section_header_lsda_index_entry *lsdas = NULL;
    uint32_t n_lsda = 0;
    for (size_t i = 0; i < nouts; ++i) if (outs[i].has_lsda) n_lsda++;
    if (n_lsda) {
        lsdas = ld_need(malloc((size_t)n_lsda * sizeof(*lsdas)));
        uint32_t lp = 0;
        for (size_t i = 0; i < nouts; ++i) {
            if (!outs[i].has_lsda) continue;
            lsdas[lp++] = (struct unwind_info_section_header_lsda_index_entry){
                outs[i].func_vm_off, outs[i].lsda_vm_off
            };
        }
    }

    /* Partition into second-level compressed or regular pages (<= 4096 bytes each). */
    size_t page_cap = (nouts / 64) + 16;
    UnwPage *pages = ld_need(malloc(page_cap * sizeof(*pages)));
    size_t n_pages = 0;
    uint32_t lsda_cursor = 0;

    typedef struct { uint32_t enc; uint8_t idx; bool used; } LocalEncSlot;
    LocalEncSlot local_ht[512];
    for (size_t i = 0; i < nouts;) {
        uint32_t base_off = outs[i].func_vm_off;
        while (lsda_cursor < n_lsda && lsdas[lsda_cursor].functionOffset < base_off) lsda_cursor++;

        memset(local_ht, 0, sizeof(local_ht));
        uint16_t local_count = 0;
        size_t j = i;
        while (j < nouts) {
            uint64_t delta = (uint64_t)outs[j].func_vm_off - base_off;
            if (delta > 0x00FFFFFFULL) break;
            uint32_t enc = outs[j].encoding;
            size_t cp = (size_t)mix_key(enc) & 255u;
            bool in_common = false;
            while (common_ht[cp].used) {
                if (common_ht[cp].enc == enc) { in_common = true; break; }
                cp = (cp + 1) & 255u;
            }
            bool add_local = false;
            size_t lp = 0;
            if (!in_common) {
                lp = (size_t)mix_key(enc) & 511u;
                while (local_ht[lp].used && local_ht[lp].enc != enc) lp = (lp + 1) & 511u;
                if (!local_ht[lp].used) add_local = true;
            }
            if (common_count + local_count + (add_local ? 1u : 0u) > 256u) break;
            uint32_t next_sz = (uint32_t)(sizeof(struct unwind_info_compressed_second_level_page_header) +
                                          (j - i + 1) * 4 + (local_count + (add_local ? 1u : 0u)) * 4);
            if (next_sz > UNW_SECOND_LEVEL_MAX_BYTES) break;
            if (add_local) {
                local_ht[lp] = (LocalEncSlot){ enc, local_count++, true };
            }
            j++;
        }
        uint16_t comp_count = (uint16_t)(j - i);
        uint16_t reg_count = (uint16_t)((nouts - i) < UNW_REGULAR_MAX_ENTRIES ? (nouts - i) : UNW_REGULAR_MAX_ENTRIES);
        bool use_compressed = (comp_count >= 32 || comp_count >= reg_count || i + comp_count == nouts);
        uint16_t count = use_compressed ? comp_count : reg_count;
        uint32_t psz = use_compressed
            ? (uint32_t)(sizeof(struct unwind_info_compressed_second_level_page_header) +
                         (size_t)count * 4 + (size_t)local_count * 4)
            : (uint32_t)(sizeof(struct unwind_info_regular_second_level_page_header) + (size_t)count * 8);

        if (n_pages == page_cap) {
            page_cap *= 2;
            pages = ld_need(realloc(pages, page_cap * sizeof(*pages)));
        }
        pages[n_pages++] = (UnwPage){
            .start = i,
            .count = count,
            .compressed = use_compressed,
            .page_off = 0,
            .page_size = psz,
            .first_func_off = base_off,
            .lsda_start = lsda_cursor,
            .local_enc_count = use_compressed ? local_count : 0,
        };
        i += count;
    }

    uint32_t common_off = (uint32_t)sizeof(struct unwind_info_section_header);
    uint32_t pers_off = common_off + common_count * 4;
    uint32_t index_off = pers_off + npers * 4;
    uint32_t index_count = (uint32_t)(n_pages + 1);
    uint32_t lsda_arr_off = index_off + index_count * (uint32_t)sizeof(struct unwind_info_section_header_index_entry);
    uint32_t cur = lsda_arr_off + n_lsda * (uint32_t)sizeof(struct unwind_info_section_header_lsda_index_entry);
    for (size_t p = 0; p < n_pages; ++p) {
        pages[p].page_off = cur;
        cur += pages[p].page_size;
    }

    g_unw_pers_arr_off = pers_off;
    g_unw_size = cur;
    g_unw_buf = ld_need(calloc(1, g_unw_size));

    struct unwind_info_section_header hdr = {
        .version = UNWIND_SECTION_VERSION,
        .commonEncodingsArraySectionOffset = common_off,
        .commonEncodingsArrayCount = common_count,
        .personalityArraySectionOffset = pers_off,
        .personalityArrayCount = npers,
        .indexSectionOffset = index_off,
        .indexCount = index_count,
    };
    memcpy(g_unw_buf, &hdr, sizeof(hdr));
    if (common_count) memcpy(g_unw_buf + common_off, common_encs, common_count * 4);
    /* Personality GOT offsets are patched in unw_patch_and_copy() once DATA_CONST is finalized. */

    for (size_t p = 0; p < n_pages; ++p) {
        struct unwind_info_section_header_index_entry ie = {
            .functionOffset = pages[p].first_func_off,
            .secondLevelPagesSectionOffset = pages[p].page_off,
            .lsdaIndexArraySectionOffset = lsda_arr_off + pages[p].lsda_start * 8,
        };
        memcpy(g_unw_buf + index_off + p * sizeof(ie), &ie, sizeof(ie));
    }
    struct unwind_info_section_header_index_entry sent = {
        .functionOffset = sentinel_off,
        .secondLevelPagesSectionOffset = 0,
        .lsdaIndexArraySectionOffset = lsda_arr_off + n_lsda * 8,
    };
    memcpy(g_unw_buf + index_off + n_pages * sizeof(sent), &sent, sizeof(sent));
    if (n_lsda) memcpy(g_unw_buf + lsda_arr_off, lsdas, (size_t)n_lsda * sizeof(*lsdas));

    UnwPageEmitCtx pctx = { pages, n_pages, outs, common_ht, common_count };
    int pt = (n_pages >= 8 && threads > 1) ? threads : 1;
    if ((size_t)pt > n_pages) pt = (int)n_pages;
    if (pt > 1) pool_run(pt, unw_emit_pages_worker, &pctx);
    else unw_emit_pages_worker(0, 1, &pctx);

    free(pages);
    free(lsdas);
    free(outs);
    return true;
}

static void unw_patch_and_copy(int sec_unwind_info, int sec_eh_frame, uint64_t got_base_vm) {
    if (sec_unwind_info >= 0 && g_unw_buf && g_unw_size > 0 && g_osecs[sec_unwind_info].data) {
        for (uint32_t k = 0; k < g_unw_npers; ++k) {
            int slot = g_unw_pers[k].got_slot;
            uint32_t off = (uint32_t)((got_base_vm + (uint64_t)slot * 8) - g_base_vm);
            memcpy(g_unw_buf + g_unw_pers_arr_off + k * 4, &off, 4);
        }
        memcpy(g_osecs[sec_unwind_info].data, g_unw_buf, g_unw_size);
    }
    if (sec_eh_frame >= 0 && g_eh_buf && g_eh_size > 0 && g_osecs[sec_eh_frame].data) {
        uint64_t eh_vm = g_osecs[sec_eh_frame].vmaddr;
        for (size_t i = 0; i < g_neh_patches; ++i) {
            const EhPatch *pt = &g_eh_patches[i];
            uint64_t field_vm = eh_vm + pt->out_off;
            uint64_t target_vm = pt->target_vm;
            if (pt->is_pers) {
                int slot = unw_pers_got_slot(&pt->pers);
                target_vm = got_base_vm + (uint64_t)slot * 8;
            }
            int64_t val = pt->is_pcrel ? (int64_t)(target_vm - field_vm) : (int64_t)target_vm;
            if (pt->width == 4) {
                int32_t v32 = (int32_t)val;
                memcpy(g_eh_buf + pt->out_off, &v32, 4);
            } else if (pt->width == 8) {
                memcpy(g_eh_buf + pt->out_off, &val, 8);
            }
        }
        memcpy(g_osecs[sec_eh_frame].data, g_eh_buf, g_eh_size);
    }
}

static void unw_add_edges(LdGraph *graph, int oi) {
    const InObj *obj = &g_objs[oi];
    for (int i = 0; i < obj->cu_count; ++i) {
        const CuEntry *ce = &g_cu[obj->cu_first + i];
        if (ce->dead || obj->secs[ce->func_si].out_sec_idx < 0) continue;
        size_t from = ld_atom_at(graph, oi, ce->func_si, ce->func_off);
        if (ce->has_lsda && ce->lsda_si >= 0 && obj->secs[ce->lsda_si].out_sec_idx >= 0) {
            size_t to = ld_atom_at(graph, oi, ce->lsda_si, ce->lsda_off);
            if (from != to) ld_edge(graph, from, to);
        }
        if (ce->has_pers) {
            if (ce->pers_is_extern) {
                int gi = obj->sym_to_gsym[ce->pers_symnum];
                if (gi >= 0 && g_gsyms[gi].defined && !g_gsyms[gi].is_abs && !g_gsyms[gi].is_common) {
                    size_t to = ld_global_atom(graph, gi);
                    if (from != to) ld_edge(graph, from, to);
                } else if (ce->pers_si >= 0 && obj->secs[ce->pers_si].out_sec_idx >= 0) {
                    size_t to = ld_atom_at(graph, oi, ce->pers_si, ce->pers_off);
                    if (from != to) ld_edge(graph, from, to);
                }
            } else if (ce->pers_si >= 0 && obj->secs[ce->pers_si].out_sec_idx >= 0) {
                size_t to = ld_atom_at(graph, oi, ce->pers_si, ce->pers_off);
                if (from != to) ld_edge(graph, from, to);
            }
        }
    }
    for (int i = 0; i < obj->eh_count; ++i) {
        const EhFde *fde = &g_eh_fdes[obj->eh_first + i];
        if (fde->dead || obj->secs[fde->func_si].out_sec_idx < 0) continue;
        size_t from = ld_atom_at(graph, oi, fde->func_si, fde->func_off);
        if (fde->has_lsda && fde->lsda_si >= 0 && obj->secs[fde->lsda_si].out_sec_idx >= 0) {
            size_t to = ld_atom_at(graph, oi, fde->lsda_si, fde->lsda_off);
            if (from != to) ld_edge(graph, from, to);
        }
        const EhCie *cie = &g_eh_cies[fde->cie_idx];
        if (cie->has_pers) {
            if (cie->pers_is_extern) {
                int gi = obj->sym_to_gsym[cie->pers_symnum];
                if (gi >= 0 && g_gsyms[gi].defined && !g_gsyms[gi].is_abs && !g_gsyms[gi].is_common) {
                    size_t to = ld_global_atom(graph, gi);
                    if (from != to) ld_edge(graph, from, to);
                } else if (cie->pers_si >= 0 && obj->secs[cie->pers_si].out_sec_idx >= 0) {
                    size_t to = ld_atom_at(graph, oi, cie->pers_si, cie->pers_off);
                    if (from != to) ld_edge(graph, from, to);
                }
            } else if (cie->pers_si >= 0 && obj->secs[cie->pers_si].out_sec_idx >= 0) {
                size_t to = ld_atom_at(graph, oi, cie->pers_si, cie->pers_off);
                if (from != to) ld_edge(graph, from, to);
            }
        }
    }
}

static void unw_compact_obj(LdGraph *graph, int oi, const LdSpan *spans) {
    const InObj *obj = &g_objs[oi];
    for (int i = 0; i < obj->cu_count; ++i) {
        CuEntry *ce = &g_cu[obj->cu_first + i];
        if (ce->dead) continue;
        if (obj->secs[ce->func_si].out_sec_idx < 0) { ce->dead = true; continue; }
        if (ce->func_is_extern) {
            int gi = obj->sym_to_gsym[ce->func_symnum];
            if (gi >= 0 && (!g_gsyms[gi].defined || g_gsyms[gi].obj_idx != oi ||
                            g_gsyms[gi].def_sym_idx != (int)ce->func_symnum)) {
                ce->dead = true;
                continue;
            }
        }
        size_t fk = ld_atom_at(graph, oi, ce->func_si, ce->func_off);
        if (!graph->live[fk]) { ce->dead = true; continue; }
        if (spans[ce->func_si].changed) {
            const LdAtom *fa = &graph->atoms[fk];
            ce->func_off = ce->func_off - fa->off + fa->dst;
        }
        if (ce->has_lsda && ce->lsda_si >= 0) {
            if (obj->secs[ce->lsda_si].out_sec_idx < 0) { ce->has_lsda = false; }
            else {
                size_t lk = ld_atom_at(graph, oi, ce->lsda_si, ce->lsda_off);
                if (!graph->live[lk]) ce->has_lsda = false;
                else if (spans[ce->lsda_si].changed) {
                    const LdAtom *la = &graph->atoms[lk];
                    ce->lsda_off = ce->lsda_off - la->off + la->dst;
                }
            }
        }
        if (ce->has_pers && !ce->pers_is_extern && ce->pers_si >= 0 && spans[ce->pers_si].changed) {
            size_t pk = ld_atom_at(graph, oi, ce->pers_si, ce->pers_off);
            if (graph->live[pk]) {
                const LdAtom *pa = &graph->atoms[pk];
                ce->pers_off = ce->pers_off - pa->off + pa->dst;
            }
        }
    }
    for (int i = 0; i < obj->eh_count; ++i) {
        EhFde *fde = &g_eh_fdes[obj->eh_first + i];
        if (fde->dead) continue;
        if (obj->secs[fde->func_si].out_sec_idx < 0) { fde->dead = true; continue; }
        if (fde->func_is_extern) {
            int gi = obj->sym_to_gsym[fde->func_symnum];
            if (gi >= 0 && (!g_gsyms[gi].defined || g_gsyms[gi].obj_idx != oi ||
                            g_gsyms[gi].def_sym_idx != (int)fde->func_symnum)) {
                fde->dead = true;
                continue;
            }
        }
        size_t fk = ld_atom_at(graph, oi, fde->func_si, fde->func_off);
        if (!graph->live[fk]) { fde->dead = true; continue; }
        if (spans[fde->func_si].changed) {
            const LdAtom *fa = &graph->atoms[fk];
            fde->func_off = fde->func_off - fa->off + fa->dst;
        }
        if (fde->has_lsda && fde->lsda_si >= 0) {
            if (obj->secs[fde->lsda_si].out_sec_idx < 0) { fde->has_lsda = false; }
            else {
                size_t lk = ld_atom_at(graph, oi, fde->lsda_si, fde->lsda_off);
                if (!graph->live[lk]) fde->has_lsda = false;
                else if (spans[fde->lsda_si].changed) {
                    const LdAtom *la = &graph->atoms[lk];
                    fde->lsda_off = fde->lsda_off - la->off + la->dst;
                }
            }
        }
    }
}

static bool ld_references(LdGraph *graph, int oi) {
    const InObj *obj = &g_objs[oi];
    for (uint32_t k = 0; k < obj->nsyms; ++k) {
        const struct nlist_64 *nl = &obj->syms[k];
        if (!(nl->n_desc & (N_NO_DEAD_STRIP | REFERENCED_DYNAMICALLY))) continue;
        int si = ld_sym_section(nl), gi = obj->sym_to_gsym[k];
        if (gi >= 0) ld_mark(graph, ld_global_atom(graph, gi));
        else if (si >= 0)
            ld_mark(graph, ld_atom_at(graph, oi, si, nl->n_value - obj->secs[si].orig_addr));
    }
    for (int si = 0; si < obj->nsecs; ++si) {
        const InSec *sec = &obj->secs[si];
        if (sec->out_sec_idx < 0 || !sec->nreloc) continue;
        const struct relocation_info *rels = sec->rels;
        for (uint32_t j = 0; j < sec->nreloc; ++j) {
            const struct relocation_info *r = &rels[j];
            if (r->r_type == ARM64_RELOC_ADDEND) continue;
            uint64_t addend = 0;
            if (j && rels[j - 1].r_type == ARM64_RELOC_ADDEND) {
                uint32_t value = rels[j - 1].r_symbolnum;
                addend = (uint64_t)(int64_t)((int32_t)(value << 8) >> 8);
            }
            if (r->r_extern && r->r_type == ARM64_RELOC_UNSIGNED && r->r_length == 3 &&
                (!j || rels[j - 1].r_type != ARM64_RELOC_SUBTRACTOR)) {
                uint64_t raw;
                memcpy(&raw, obj->buf + sec->fileoff + r->r_address, sizeof(raw));
                addend += raw;
            }
            uint32_t sym = r->r_symbolnum;
            size_t from = ld_atom_at(graph, oi, si, (uint32_t)r->r_address), to;
            if (!r->r_extern) {
                if (!sym || sym > (uint32_t)obj->nsecs) continue;
                to = graph->spans[oi][sym - 1].first;
            } else if (obj->sym_to_gsym[sym] >= 0) {
                int gi = obj->sym_to_gsym[sym];
                const GSym *g = &g_gsyms[gi];
                to = ld_global_atom(graph, gi);
                if (addend && g->defined && !g->is_abs && !g->is_common &&
                    !ld_addend_range(graph, from, g->obj_idx, g->in_sec_idx, to,
                                     g->in_sec_off, addend)) return false;
            } else {
                const struct nlist_64 *nl = &obj->syms[sym];
                int target = ld_sym_section(nl);
                if (target < 0) continue;
                uint64_t off = nl->n_value - obj->secs[target].orig_addr;
                to = ld_atom_at(graph, oi, target, off);
                if (addend && !ld_addend_range(graph, from, oi, target, to, off, addend))
                    return false;
            }
            if (from == to) continue;
            ld_edge(graph, from, to);
            if (sec->flags & S_ATTR_LIVE_SUPPORT) ld_edge(graph, to, from);
        }
    }
    unw_add_edges(graph, oi);
    return true;
}

static bool ld_map_temporary(const char *name) {
    if (*name == 'L') return true;
    if (strncmp(name, "ltmp", 4) || !name[4]) return false;
    for (name += 4; *name; ++name)
        if (*name < '0' || *name > '9') return false;
    return true;
}

static bool ld_compact(LdGraph *graph, int oi) {
    InObj *obj = &g_objs[oi];
    LdSpan *spans = graph->spans[oi];
    bool changed = false;
    for (int si = 0; si < obj->nsecs; ++si) {
        InSec *sec = &obj->secs[si];
        if (sec->out_sec_idx < 0) continue;
        size_t first = spans[si].first, stop = first + spans[si].count, len = 0;
        if (!memchr(graph->live + first, 0, spans[si].count)) {
            sec->out_off = osec_reserve(&g_osecs[sec->out_sec_idx], sec->size, sec->align_p2);
            continue;
        }
        spans[si].changed = changed = true;
        bool keep = false;
        for (size_t k = first; k < stop; ++k) {
            LdAtom *a = &graph->atoms[k];
            a->size = (k + 1 < stop ? a[1].off : sec->size) - a->off;
            if (!graph->live[k]) continue;
            size_t align = (size_t)1 << sec->align_p2;
            if (k > first && ld_joined(graph, k - 1)) {
                a->dst = len;
            } else if (ld_joined(graph, k)) {
                a->dst = len + ((a->off - len) & (align - 1));
            } else {
                while (a->off & (align - 1)) align >>= 1;
                a->dst = align_up(len, align);
            }
            len = a->dst + a->size;
            keep = true;
        }
        if (!keep) {
            sec->out_sec_idx = -1;
            sec->nreloc = 0;
            continue;
        }
        sec->out_off = osec_reserve(&g_osecs[sec->out_sec_idx], len, sec->align_p2);
        sec->size = len;
        if (!obj->live_syms && obj->nsyms) {
            size_t n = (size_t)obj->nsyms * sizeof(*obj->syms);
            obj->live_syms = malloc(n);
            if (!obj->live_syms) return false;
            memcpy(obj->live_syms, obj->syms, n);
        }
        if (sec->is_zerofill) continue;
        size_t reloc_off = align_up(len, _Alignof(struct relocation_info));
        if (reloc_off > UINT32_MAX) return false;
        size_t bytes = reloc_off + sec->nreloc * sizeof(struct relocation_info);
        uint8_t *payload = calloc(1, bytes);
        if (!payload) return false;
        sec->base = payload;
        /* Consecutive live atoms often form a single unchanged run. */
        for (size_t k = first; k < stop;) {
            if (!graph->live[k]) {
                ++k;
                continue;
            }
            const LdAtom *a = &graph->atoms[k++];
            size_t length = a->size;
            while (k < stop && graph->live[k] && graph->atoms[k].dst == a->dst + length)
                length += graph->atoms[k++].size;
            memcpy(payload + a->dst, obj->buf + sec->fileoff + a->off, length);
        }
        sec->fileoff = 0;
        if (!sec->nreloc) continue;
        const struct relocation_info *rels = sec->rels;
        sec->reloff = (uint32_t)reloc_off;
        struct relocation_info *out = (struct relocation_info *)(payload + reloc_off);
        sec->rels = out;
        uint32_t count = 0;
        for (uint32_t j = 0; j < sec->nreloc; ++j) {
            size_t addr = (uint32_t)rels[j].r_address;
            size_t k = ld_atom_at(graph, oi, si, addr);
            if (!graph->live[k]) continue;
            const LdAtom *a = &graph->atoms[k];
            if (addr - a->off + ((size_t)1 << rels[j].r_length) > a->size) return false;
            out[count] = rels[j];
            out[count++].r_address = (int32_t)(addr - a->off + a->dst);
        }
        sec->nreloc = count;
    }
    if (!changed) return true;
    struct nlist_64 *syms = obj->live_syms;
    for (uint32_t j = 0; j < obj->nsyms; ++j) {
        const struct nlist_64 *nl = &obj->syms[j];
        int si = ld_sym_section(nl);
        if (si < 0 || !spans[si].changed) continue;
        const InSec *sec = &obj->secs[si];
        uint64_t off = nl->n_value - sec->orig_addr;
        size_t k = ld_atom_at(graph, oi, si, off);
        const LdAtom *a = &graph->atoms[k];
        int gi = obj->sym_to_gsym[j];
        GSym *g = gi >= 0 ? &g_gsyms[gi] : NULL;
        bool winner = g && g->obj_idx == oi && g->def_sym_idx == (int)j;
        if (graph->live[k]) {
            uint64_t dst = off - a->off + a->dst;
            if (syms) syms[j].n_value = sec->orig_addr + dst;
            if (winner) g->in_sec_off = dst;
        } else {
            if (syms) syms[j].n_sect = NO_SECT;
            if (winner) g->defined = false;
            if (!g_dead_symbols || !a->size) continue;
            const char *name = obj->strtab + nl->n_un.n_strx;
            if (*name && ((nl->n_type & N_EXT) || !ld_map_temporary(name)))
                g_dead_symbols[g_dead_count++] = (MtSymbol){name, 0, a->size, (size_t)oi + 1, true};
        }
    }
    if (syms) obj->syms = syms;
    unw_compact_obj(graph, oi, spans);
    return true;
}

static bool ld_strip(const char *entry, bool exports, const LdStrings *roots, bool collect_dead) {
    /* Only retained input sections can contribute references. Live-support
     * sections also need an edge in the reverse direction. */
    size_t nsecs = 0, nsyms = 0, edge_cap = 0, count = (size_t)g_ngsyms;
    for (int oi = 0; oi < g_nobjs; ++oi) {
        const InObj *obj = &g_objs[oi];
        if ((size_t)obj->nsecs >= PTRDIFF_MAX / sizeof(LdSpan) - nsecs ||
            obj->nsyms >= PTRDIFF_MAX / sizeof(MtSymbol) - nsyms) return false;
        nsecs += (size_t)obj->nsecs;
        nsyms += obj->nsyms;
        count += (size_t)obj->nsecs;
        const struct mach_header_64 *mh = (const struct mach_header_64 *)obj->buf;
        if (mh->flags & MH_SUBSECTIONS_VIA_SYMBOLS) count += obj->nsyms;
        for (int si = 0; si < obj->nsecs; ++si) {
            const InSec *sec = &obj->secs[si];
            if (sec->out_sec_idx < 0) continue;
            size_t factor = (sec->flags & S_ATTR_LIVE_SUPPORT) ? 2 : 1;
            if (sec->nreloc > (PTRDIFF_MAX / sizeof(LdEdge) - edge_cap) / factor)
                return false;
            edge_cap += factor * sec->nreloc;
        }
        edge_cap += (size_t)obj->cu_count * 2 + (size_t)obj->eh_count * 2;
    }
    if (!count) return true;
    if (count > PTRDIFF_MAX / sizeof(LdAtom)) return false;
    bool ok = false;
    LdSpan *spans = calloc(nsecs + 1, sizeof(*spans));
    LdGraph graph = {
        .spans = calloc((size_t)g_nobjs + 1, sizeof(*graph.spans)),
        .atoms = calloc(count, sizeof(*graph.atoms)),
        .live = calloc(count, sizeof(*graph.live)),
        .edges = edge_cap ? malloc(edge_cap * sizeof(*graph.edges)) : NULL
    };
    if (!spans || !graph.spans || !graph.atoms || !graph.live || (edge_cap && !graph.edges))
        goto done;
    if (collect_dead) {
        g_dead_symbols = calloc(nsyms + 1, sizeof(*g_dead_symbols));
        if (!g_dead_symbols) goto done;
    }
    size_t next = (size_t)g_ngsyms, pos = 0;
    for (int oi = 0; oi < g_nobjs; ++oi) {
        graph.spans[oi] = spans + pos;
        pos += (size_t)g_objs[oi].nsecs;
        ld_boundaries(&graph, oi, &next);
    }
    int entry_gi = entry ? find_gsym(entry) : -1;
    if (entry_gi >= 0) ld_mark(&graph, ld_global_atom(&graph, entry_gi));
    for (size_t i = 0; i < roots->count; ++i) {
        int gi = find_gsym(roots->data[i]);
        if (gi < 0) goto done;
        ld_mark(&graph, ld_global_atom(&graph, gi));
    }
    if (exports) {
        for (int i = 0; i < g_ngsyms; ++i) {
            const GSym *g = &g_gsyms[i];
            if (g->defined && g->is_ext && !g->is_pext)
                ld_mark(&graph, ld_global_atom(&graph, i));
        }
    }
    for (int oi = 0; oi < g_nobjs; ++oi)
        if (!ld_references(&graph, oi)) goto done;
    if (!ld_reach(&graph, next)) goto done;
    free(graph.ranges);
    graph.ranges = NULL;
    free(graph.edges);
    graph.edges = NULL;
    for (int i = 0; i < g_ngsyms; ++i) {
        GSym *g = &g_gsyms[i];
        if (!g->defined || (!g->is_common && !g->is_abs) || graph.live[i]) continue;
        if (g_dead_symbols)
            g_dead_symbols[g_dead_count++] = (MtSymbol){g->name, 0, g->common_size,
                                                       (size_t)g->obj_idx + 1, true};
        g->defined = false;
    }
    for (int i = 0; i < g_nosecs; ++i) g_osecs[i].size = 0;
    for (int oi = 0; oi < g_nobjs; ++oi)
        if (!ld_compact(&graph, oi)) goto done;
    ok = true;
done:
    free(spans);
    free(graph.spans);
    free(graph.atoms);
    free(graph.live);
    free(graph.ranges);
    free(graph.joined[0]);
    free(graph.edges);
    return ok;
}

static void usage(void) {
    fprintf(stderr,
        "usage: rapid-ld [options] inputs (.o/.a/.dylib/.xcframework)...\n"
        "  -o <output>              Output Mach-O path\n"
        "  -platform_version <platform> <minimum> <sdk>, or --platform with --minos and --sdk\n"
        "  --minos <X.Y[.Z]>        Minimum OS version\n"
        "  --sdk <X.Y[.Z]>          SDK version\n"
        "  --symmap <path>          Optional fallback RSM2/legacy symmap\n"
        "  --entitlements <plist>   Embed XML + DER entitlements in LC_CODE_SIGNATURE\n"
        "  --codesign-page-size <N> CodeDirectory page size: 4096 or 16384 (default 16384)\n"
        "  --identifier <id>        Override CodeDirectory identifier\n"
        "  -filelist <path>         Newline-separated list of input files\n"
        "  -object_cache <path>     Reuse small .o inputs from a trusted local cache file.\n"
        "                           Use one file per output. It is created if absent or empty.\n"
        "  -dylib                   Emit MH_DYLIB instead of MH_EXECUTE\n"
        "  -install_name <name>     LC_ID_DYLIB install name (for -dylib)\n"
        "  -rpath <path>            Emit LC_RPATH (repeatable)\n"
        "  -allowable_client <name> Emit LC_SUB_CLIENT (for -dylib, repeatable)\n"
        "  -e <symbol>              Entry symbol (default: _main)\n"
        "  -L<dir>                  Library search directory\n"
        "  -F<dir>                  Framework search directory (repeatable)\n"
        "  -l<name>                 Library dependency (resolved in -L or via symmap)\n"
        "  -framework <Name>        Framework dependency (resolved in -F or via symmap)\n"
        "  -dead_strip              Discard unreachable input atoms\n"
        "  -u <symbol>              Require and retain a symbol (repeatable)\n"
        "  -export_dynamic          Export public executable symbols\n"
        "  -map <file>              Write the link map, including discarded symbols\n"
        "  -uuid / -no_uuid         Emit a section-content UUID / omit LC_UUID\n"
        "  -ObjC                    Force-load archive members defining ObjC classes/categories\n"
        "  -all_load                Force-load all members of static archives\n"
        "  -force_load <archive>    Force-load all members of the specified static archive\n"
        "Any other option of the platform linker is carried out, has no effect here for a reason\n"
        "(see linker/ld_options.def), or is refused by name.\n"
        "  -j <N>                   Thread count (0=auto, default auto)\n"
        "  --stats                  Print per-phase timing breakdown to stderr\n");
}

typedef struct {
    MtSymbol *data;
    size_t count, capacity;
} LdMapSymbols;

static bool ld_map_push(LdMapSymbols *v, MtSymbol symbol) {
    if (v->count == v->capacity) {
        if (v->capacity > SIZE_MAX / 2 / sizeof(*v->data)) return false;
        size_t cap = v->capacity ? 2 * v->capacity : 256;
        MtSymbol *p = realloc(v->data, cap * sizeof(*p));
        if (!p) return false;
        v->data = p;
        v->capacity = cap;
    }
    v->data[v->count++] = symbol;
    return true;
}

static const char *ld_map_name(const InObj *obj, uint32_t strx) {
    if (!strx) return "";
    uintptr_t off = (uintptr_t)obj->strtab - (uintptr_t)obj->buf;
    if (off >= obj->len || strx >= obj->len - off) return NULL;
    const char *name = obj->strtab + strx;
    return memchr(name, 0, obj->len - off - strx) ? name : NULL;
}

/* Start with the extent remaining in this input contribution. Its final
 * position includes alignment and branch islands, even without file bytes. */
static bool ld_map_input(LdMapSymbols *v, const char *name, size_t object,
                         const InSec *in, uint64_t delta) {
    if (in->out_sec_idx < 0 || delta > in->size) return true;
    if (in->out_sec_idx >= g_nosecs) return false;
    const OutSec *out = &g_osecs[in->out_sec_idx];
    /* Coalescing may have removed trailing protocol-list entries. */
    if (!out->size || in->out_off > out->size || delta > out->size - in->out_off) return true;
    uint64_t off = in->out_off + delta;
    if (off == out->size && delta != in->size) return true;
    uint64_t size = in->size - delta;
    if (size > out->size - off) size = out->size - off;
    if (out->vmaddr > UINT64_MAX - off) return false;
    return ld_map_push(v, (MtSymbol){name, out->vmaddr + off, size, object, false});
}

static int ld_map_order(const void *a, const void *b) {
    const MtSymbol *x = a, *y = b;
    if (x->address != y->address) return x->address < y->address ? -1 : 1;
    if (x->object != y->object) return x->object < y->object ? -1 : 1;
    return strcmp(x->name, y->name);
}

static bool ld_map_definitions(LdMapSymbols *v) {
    /* The resolved table selects one definition for each external name. */
    for (int i = 0; i < g_ngsyms; i++) {
        const GSym *g = &g_gsyms[i];
        if (!g->defined || !*g->name) continue;
        bool generated = g->is_linker_hdr || g->is_objc_stub;
        if (!generated && (g->obj_idx < 0 || g->obj_idx >= g_nobjs)) return false;
        size_t object = generated ? 0 : (size_t)g->obj_idx + 1;
        if (generated || g->is_abs || g->is_common) {
            uint64_t size = g->is_common ? g->common_size : g->is_objc_stub ? 20 : 0;
            if (!ld_map_push(v, (MtSymbol){g->name, g->vmaddr, size, object, false})) return false;
        } else {
            const InObj *obj = &g_objs[g->obj_idx];
            if (g->in_sec_idx < 0 || g->in_sec_idx >= obj->nsecs ||
                !ld_map_input(v, g->name, object, &obj->secs[g->in_sec_idx], g->in_sec_off))
                return false;
        }
    }
    for (int oi = 0; oi < g_nobjs; oi++) {
        const InObj *obj = &g_objs[oi];
        for (uint32_t j = 0; j < obj->nsyms; j++) {
            const struct nlist_64 *nl = &obj->syms[j];
            if (nl->n_type & (N_EXT | N_STAB)) continue;
            unsigned kind = nl->n_type & N_TYPE;
            if (kind != N_ABS && (kind != N_SECT || !nl->n_sect)) continue;
            const char *name = ld_map_name(obj, nl->n_un.n_strx);
            if (!name) return false;
            if (!*name || ld_map_temporary(name)) continue;
            if (kind == N_ABS) {
                if (!ld_map_push(v, (MtSymbol){name, nl->n_value, 0, (size_t)oi + 1, false}))
                    return false;
            } else {
                if (nl->n_sect > obj->nsecs) return false;
                const InSec *in = &obj->secs[nl->n_sect - 1];
                if (!ld_map_input(v, name, (size_t)oi + 1, in, nl->n_value - in->orig_addr))
                    return false;
            }
        }
    }

    if (v->count < 2) return true;
    qsort(v->data, v->count, sizeof(*v->data), ld_map_order);
    /* Keep distinct aliases and fold repeated records for the same name,
     * address and object. Prefer the record describing actual storage. */
    size_t unique = 1;
    for (size_t i = 1; i < v->count; ++i) {
        MtSymbol *prev = &v->data[unique - 1], *sym = &v->data[i];
        if (ld_map_order(prev, sym) == 0) {
            if (sym->size > prev->size) prev->size = sym->size;
        } else {
            if (i != unique) v->data[unique] = *sym;
            ++unique;
        }
    }
    v->count = unique;

    /* End a group of aliases at the next distinct storage-bearing symbol.
     * Absolute constants and end labels do not split another symbol. */
    uint64_t next = UINT64_MAX;
    for (size_t i = v->count; i;) {
        uint64_t addr = v->data[i - 1].address;
        bool occupied = false;
        do {
            MtSymbol *s = &v->data[--i];
            if (s->size > next - addr) s->size = next - addr;
            if (s->size) occupied = true;
        } while (i && v->data[i - 1].address == addr);
        if (occupied) next = addr;
    }
    return true;
}

static bool ld_map_slot(LdMapSymbols *v, const OutSec *out, int slot,
                        uint64_t width, const char *name, const char *suffix) {
    if (slot < 0) return true;
    if (!out || !name || (uint64_t)slot >= out->size / width) return false;
    if (!*name) return true;
    size_t a = strlen(name), b = strlen(suffix) + 1;
    if (a > SIZE_MAX - b) return false;
    char *label = malloc(a + b);
    if (!label) return false;
    memcpy(label, name, a);
    memcpy(label + a, suffix, b);
    uint64_t addr = out->vmaddr + (uint64_t)slot * width;
    if (ld_map_push(v, (MtSymbol){label, addr, width, 0, false})) return true;
    free(label);
    return false;
}

static bool ld_emit_map(const char *map_path, const char *output_path) {
    if (!map_path) return true;
    if (ld_same_output(map_path, output_path)) {
        fprintf(stderr, "rapid-ld: map and output paths must differ\n");
        return false;
    }
    bool ok = false;
    const OutSec *stubs = NULL, *got = NULL;
    const char **objects = calloc((size_t)g_nobjs + 1, sizeof(*objects));
    MtSection *sections = calloc(g_nosecs ? (size_t)g_nosecs : 1, sizeof(*sections));
    LdMapSymbols symbols = {0};
    size_t owned = SIZE_MAX, length = 0, section_count = 0;
    char *text = NULL;
    if (!objects || !sections) goto done;
    objects[0] = "linker synthesized";
    for (int i = 0; i < g_nobjs; i++) {
        objects[i + 1] = g_objs[i].name;
    }
    for (int i = 0; i < g_nosecs; i++) {
        const OutSec *o = &g_osecs[i];
        if (!o->size) continue;
        if (o->size > UINT64_MAX - o->vmaddr) goto done;
        sections[section_count++] = (MtSection){o->segname, o->sectname, o->vmaddr, o->size};
        if (o->seg == OSEG_TEXT && !strcmp(o->sectname, "__stubs")) stubs = o;
        if (o->seg == OSEG_DATA_CONST && !strcmp(o->sectname, "__got")) got = o;
    }
    if (!ld_map_definitions(&symbols)) goto done;
    for (size_t i = 0; i < g_dead_count; i++) {
        MtSymbol dead = g_dead_symbols[i];
        dead.dead = true;
        if (!ld_map_push(&symbols, dead)) goto done;
    }
    /* The synthesized slot labels below are the only owned names. */
    owned = symbols.count;
    for (int i = 0; i < g_ngsyms; i++) {
        const GSym *g = &g_gsyms[i];
        if (!ld_map_slot(&symbols, stubs, g->stub_slot, 12, g->name, ".stub") ||
            !ld_map_slot(&symbols, got, g->got_slot, 8, g->name, ".got")) goto done;
    }
    for (int i = 0; i < g_nobjs; i++) {
        const InObj *obj = &g_objs[i];
        for (int k = 0; k < obj->nlgots; k++) {
            const ObjLocalGot *slot = &obj->lgots[k];
            if (slot->symnum >= obj->nsyms) goto done;
            const char *name = ld_map_name(obj, obj->syms[slot->symnum].n_un.n_strx);
            if (name && ld_map_temporary(name)) continue;
            if (!ld_map_slot(&symbols, got, slot->got_slot, 8, name, ".got")) goto done;
        }
    }
    MtLinkMap map = {
        .path = output_path, .architecture = "arm64",
        .objects = objects, .object_count = (size_t)g_nobjs + 1,
        .sections = sections, .section_count = section_count,
        .symbols = symbols.data, .symbol_count = symbols.count
    };
    MtStatus status = mt_link_map(&map, &text, &length);
    if (status != MT_OK) {
        fprintf(stderr, "rapid-ld: %s\n", mt_status_string(status));
        goto done;
    }
    char temp[4096];
    int n = snprintf(temp, sizeof(temp), "%s.XXXXXX", map_path);
    if (n < 0 || (size_t)n >= sizeof(temp)) goto done;
    int fd = mkstemp(temp);
    if (fd < 0) goto done;
    FILE *file = fdopen(fd, "wb");
    if (file) {
        ok = fwrite(text, 1, length, file) == length;
        if (fclose(file)) ok = false;
    } else {
        close(fd);
    }
    if (ok) ok = rename(temp, map_path) == 0;
    if (!ok) unlink(temp);
done:
    if (!ok) fprintf(stderr, "rapid-ld: cannot emit link map %s\n", map_path);
    for (size_t i = owned; i < symbols.count; i++) free((void *)symbols.data[i].name);
    free(text);
    free(symbols.data);
    free(sections);
    free(objects);
    return ok;
}

/* ---------- STABS debug map & local symbol emission ---------- */

typedef struct {
    struct nlist_64 *data;
    uint32_t count, cap;
    char *str;
    size_t str_len, str_cap;
} OutSymBuf;

static uint32_t osb_add_str_len(OutSymBuf *osb, const char *s, size_t len) {
    if (!s || !len) return 0;
    size_t need = len + 1;
    if (need > UINT32_MAX - osb->str_len)
        ld_fatal(EXIT_UNSUPPORTED, "UNSUPPORTED: symbol string table exceeds 32-bit offset");
    while (osb->str_len + need > osb->str_cap) {
        size_t cap = osb->str_cap ? osb->str_cap * 2 : 4096;
        osb->str = ld_need(realloc(osb->str, cap));
        osb->str_cap = cap;
    }
    uint32_t off = (uint32_t)osb->str_len;
    memcpy(osb->str + off, s, len);
    osb->str[off + len] = 0;
    osb->str_len += need;
    return off;
}

static uint32_t osb_add_str(OutSymBuf *osb, const char *s) {
    return (s && *s) ? osb_add_str_len(osb, s, strlen(s)) : 0;
}

static void osb_push_sym(OutSymBuf *osb, uint32_t strx, uint8_t type, uint8_t sect,
                         uint16_t desc, uint64_t value) {
    if (osb->count == osb->cap) {
        if (osb->cap > UINT32_MAX / 2)
            ld_fatal(EXIT_UNSUPPORTED, "UNSUPPORTED: symbol table exceeds 32-bit count");
        uint32_t cap = osb->cap ? osb->cap * 2 : 256;
        osb->data = ld_need(realloc(osb->data, (size_t)cap * sizeof(*osb->data)));
        osb->cap = cap;
    }
    struct nlist_64 nl;
    nl.n_un.n_strx = strx;
    nl.n_type = type;
    nl.n_sect = sect;
    nl.n_desc = desc;
    nl.n_value = value;
    osb->data[osb->count++] = nl;
}

static bool stab_is_linker_private(const char *name) {
    return name[0] == 'l' && name[1] == '_';
}

typedef struct {
    const uint8_t *data;
    size_t size;
} DwSecSlice;

static bool dw_read_bytes(const uint8_t **p, const uint8_t *end, size_t n, uint64_t *out) {
    if (n > (size_t)(end - *p)) return false;
    if (out) {
        uint64_t v = 0;
        memcpy(&v, *p, n);
        *out = v;
    }
    *p += n;
    return true;
}

static bool dw_read_uleb(const uint8_t **p, const uint8_t *end, uint64_t *out) {
    uint64_t v = 0;
    unsigned shift = 0;
    while (*p < end) {
        uint8_t b = *(*p)++;
        if (shift >= 64 || (shift == 63 && b > 1)) return false;
        v |= (uint64_t)(b & 0x7fu) << shift;
        if (!(b & 0x80u)) {
            if (out) *out = v;
            return true;
        }
        shift += 7;
    }
    return false;
}

static bool dw_skip_sleb(const uint8_t **p, const uint8_t *end) {
    unsigned shift = 0;
    while (*p < end) {
        uint8_t b = *(*p)++;
        if (shift >= 64) return false;
        if (!(b & 0x80u)) return true;
        shift += 7;
    }
    return false;
}

static const char *dw_str_at(DwSecSlice sec, uint64_t off) {
    if (!sec.data || off >= sec.size) return NULL;
    const char *s = (const char *)sec.data + off;
    return memchr(s, 0, sec.size - (size_t)off) ? s : NULL;
}

static bool dw_skip_form(const uint8_t **dp, const uint8_t *dend, uint64_t form, uint8_t addr_sz) {
    uint64_t v = 0;
    switch (form) {
    case 0x01: /* DW_FORM_addr */
        return dw_read_bytes(dp, dend, addr_sz, NULL);
    case 0x03: /* DW_FORM_block2 */
        return dw_read_bytes(dp, dend, 2, &v) && dw_read_bytes(dp, dend, (size_t)v, NULL);
    case 0x04: /* DW_FORM_block4 */
        return dw_read_bytes(dp, dend, 4, &v) && dw_read_bytes(dp, dend, (size_t)v, NULL);
    case 0x05: /* DW_FORM_data2 */
    case 0x12: /* DW_FORM_ref2 */
    case 0x26: /* DW_FORM_strx2 */
    case 0x2a: /* DW_FORM_addrx2 */
        return dw_read_bytes(dp, dend, 2, NULL);
    case 0x27: /* DW_FORM_strx3 */
    case 0x2b: /* DW_FORM_addrx3 */
        return dw_read_bytes(dp, dend, 3, NULL);
    case 0x06: /* DW_FORM_data4 */
    case 0x0e: /* DW_FORM_strp */
    case 0x10: /* DW_FORM_ref_addr */
    case 0x13: /* DW_FORM_ref4 */
    case 0x17: /* DW_FORM_sec_offset */
    case 0x1d: /* DW_FORM_strp_sup */
    case 0x1f: /* DW_FORM_line_strp */
    case 0x28: /* DW_FORM_strx4 */
    case 0x2c: /* DW_FORM_addrx4 */
        return dw_read_bytes(dp, dend, 4, NULL);
    case 0x07: /* DW_FORM_data8 */
    case 0x14: /* DW_FORM_ref8 */
    case 0x20: /* DW_FORM_ref_sig8 */
    case 0x24: /* DW_FORM_ref_sup8 */
        return dw_read_bytes(dp, dend, 8, NULL);
    case 0x1e: /* DW_FORM_data16 */
        return dw_read_bytes(dp, dend, 16, NULL);
    case 0x08: { /* DW_FORM_string */
        const uint8_t *z = memchr(*dp, 0, (size_t)(dend - *dp));
        if (!z) return false;
        *dp = z + 1;
        return true;
    }
    case 0x09: /* DW_FORM_block */
    case 0x18: /* DW_FORM_exprloc */
        return dw_read_uleb(dp, dend, &v) && dw_read_bytes(dp, dend, (size_t)v, NULL);
    case 0x0a: /* DW_FORM_block1 */
        return dw_read_bytes(dp, dend, 1, &v) && dw_read_bytes(dp, dend, (size_t)v, NULL);
    case 0x0b: /* DW_FORM_data1 */
    case 0x0c: /* DW_FORM_flag */
    case 0x11: /* DW_FORM_ref1 */
    case 0x25: /* DW_FORM_strx1 */
    case 0x29: /* DW_FORM_addrx1 */
        return dw_read_bytes(dp, dend, 1, NULL);
    case 0x0d: /* DW_FORM_sdata */
        return dw_skip_sleb(dp, dend);
    case 0x0f: /* DW_FORM_udata */
    case 0x15: /* DW_FORM_ref_udata */
    case 0x1a: /* DW_FORM_strx */
    case 0x1b: /* DW_FORM_addrx */
    case 0x22: /* DW_FORM_loclistx */
    case 0x23: /* DW_FORM_rnglistx */
        return dw_read_uleb(dp, dend, NULL);
    case 0x19: /* DW_FORM_flag_present */
    case 0x21: /* DW_FORM_implicit_const */
        return true;
    default:
        return false;
    }
}

static const char *dw_strx_at(DwSecSlice str, DwSecSlice str_offs, uint64_t base, uint64_t idx) {
    if (!str_offs.data || base > str_offs.size || idx >= (str_offs.size - base) / 4) return NULL;
    uint32_t soff = 0;
    memcpy(&soff, str_offs.data + base + idx * 4, 4);
    return dw_str_at(str, soff);
}

/* Extract DW_AT_comp_dir and DW_AT_name from the first compile unit in __DWARF. */
static bool stab_dwarf_cu_source(const InObj *obj, const char **out_dir, const char **out_file) {
    *out_dir = NULL;
    *out_file = NULL;
    if (!obj->buf || obj->len < sizeof(struct mach_header_64)) return false;
    struct mach_header_64 mh;
    memcpy(&mh, obj->buf, sizeof(mh));
    if (mh.sizeofcmds > obj->len - sizeof(mh)) return false;
    DwSecSlice info = {0}, abbrev = {0}, str = {0}, line_str = {0}, str_offs = {0};
    size_t pos = sizeof(mh), stop = pos + mh.sizeofcmds;
    for (uint32_t i = 0; i < mh.ncmds; ++i) {
        if (stop - pos < sizeof(struct load_command)) return false;
        struct load_command lc;
        memcpy(&lc, obj->buf + pos, sizeof(lc));
        if (lc.cmdsize < sizeof(lc) || lc.cmdsize > stop - pos) return false;
        if (lc.cmd == LC_SEGMENT_64 && lc.cmdsize >= sizeof(struct segment_command_64)) {
            struct segment_command_64 sc;
            memcpy(&sc, obj->buf + pos, sizeof(sc));
            if (sizeof(sc) + (uint64_t)sc.nsects * sizeof(struct section_64) <= lc.cmdsize) {
                for (uint32_t j = 0; j < sc.nsects; ++j) {
                    struct section_64 sec;
                    memcpy(&sec, obj->buf + pos + sizeof(sc) + (size_t)j * sizeof(sec), sizeof(sec));
                    if (strncmp(sec.segname, "__DWARF", 16) != 0) continue;
                    if (sec.offset > obj->len || sec.size > obj->len - sec.offset) continue;
                    DwSecSlice sl = { obj->buf + sec.offset, (size_t)sec.size };
                    if (!strncmp(sec.sectname, "__debug_info", 16)) info = sl;
                    else if (!strncmp(sec.sectname, "__debug_abbrev", 16)) abbrev = sl;
                    else if (!strncmp(sec.sectname, "__debug_str", 16)) str = sl;
                    else if (!strncmp(sec.sectname, "__debug_line_str", 16)) line_str = sl;
                    else if (!strncmp(sec.sectname, "__debug_str_offs", 16)) str_offs = sl;
                }
            }
        }
        pos += lc.cmdsize;
    }
    if (!info.data || !abbrev.data) return false;
    const uint8_t *ip = info.data, *iend = info.data + info.size;
    uint64_t unit_len = 0, version = 0, abbrev_off = 0, addr_sz = 0;
    if (!dw_read_bytes(&ip, iend, 4, &unit_len) || unit_len >= 0xfffffff0u ||
        unit_len > (uint64_t)(iend - ip)) return false;
    const uint8_t *uend = ip + unit_len;
    if (!dw_read_bytes(&ip, uend, 2, &version)) return false;
    if (version == 5) {
        uint64_t ut = 0;
        if (!dw_read_bytes(&ip, uend, 1, &ut) || ut != 0x01) return false;
        if (!dw_read_bytes(&ip, uend, 1, &addr_sz) || !dw_read_bytes(&ip, uend, 4, &abbrev_off))
            return false;
    } else if (version == 4) {
        if (!dw_read_bytes(&ip, uend, 4, &abbrev_off) || !dw_read_bytes(&ip, uend, 1, &addr_sz))
            return false;
    } else {
        return false;
    }
    if (!addr_sz || addr_sz > 8 || abbrev_off >= abbrev.size) return false;
    uint64_t want_code = 0;
    if (!dw_read_uleb(&ip, uend, &want_code) || !want_code) return false;

    const uint8_t *ap = abbrev.data + abbrev_off, *aend = abbrev.data + abbrev.size;
    bool found = false;
    while (ap < aend) {
        uint64_t code = 0, tag = 0, has_ch = 0;
        if (!dw_read_uleb(&ap, aend, &code) || !code) break;
        if (!dw_read_uleb(&ap, aend, &tag) || !dw_read_bytes(&ap, aend, 1, &has_ch)) return false;
        (void)has_ch;
        if (code == want_code) {
            if (tag != 0x11) return false; /* DW_TAG_compile_unit */
            found = true;
            break;
        }
        for (;;) {
            uint64_t attr = 0, form = 0;
            if (!dw_read_uleb(&ap, aend, &attr) || !dw_read_uleb(&ap, aend, &form)) return false;
            if (!attr && !form) break;
            if (form == 0x21 && !dw_skip_sleb(&ap, aend)) return false;
        }
    }
    if (!found) return false;

    bool has_name_strx = false, has_dir_strx = false;
    uint64_t name_strx = 0, dir_strx = 0, str_offs_base = (version == 5) ? 8 : 0;
    for (;;) {
        uint64_t attr = 0, form = 0;
        if (!dw_read_uleb(&ap, aend, &attr) || !dw_read_uleb(&ap, aend, &form)) return false;
        if (!attr && !form) break;
        if (form == 0x21) { /* DW_FORM_implicit_const */
            if (!dw_skip_sleb(&ap, aend)) return false;
            continue;
        }
        if (attr == 0x72 && (form == 0x17 || form == 0x06)) { /* DW_AT_str_offsets_base */
            if (!dw_read_bytes(&ip, uend, 4, &str_offs_base)) return false;
            continue;
        }
        if (attr == 0x03 || attr == 0x1b) { /* DW_AT_name or DW_AT_comp_dir */
            const char *val = NULL;
            uint64_t idx = 0;
            bool is_strx = false;
            if (form == 0x08) { /* DW_FORM_string */
                const uint8_t *z = memchr(ip, 0, (size_t)(uend - ip));
                if (!z) return false;
                val = (const char *)ip;
                ip = z + 1;
            } else if (form == 0x0e || form == 0x1f) { /* DW_FORM_strp / DW_FORM_line_strp */
                uint64_t soff = 0;
                if (!dw_read_bytes(&ip, uend, 4, &soff)) return false;
                val = dw_str_at(form == 0x0e ? str : line_str, soff);
            } else if (form == 0x1a) { /* DW_FORM_strx */
                if (!dw_read_uleb(&ip, uend, &idx)) return false;
                is_strx = true;
            } else if (form >= 0x25 && form <= 0x28) { /* DW_FORM_strx1..4 */
                if (!dw_read_bytes(&ip, uend, (size_t)(form - 0x24), &idx)) return false;
                is_strx = true;
            } else {
                if (!dw_skip_form(&ip, uend, form, (uint8_t)addr_sz)) return false;
            }
            if (is_strx) {
                if (attr == 0x03) { name_strx = idx; has_name_strx = true; }
                else { dir_strx = idx; has_dir_strx = true; }
            } else if (val) {
                if (attr == 0x03) *out_file = val;
                else *out_dir = val;
            }
        } else {
            if (!dw_skip_form(&ip, uend, form, (uint8_t)addr_sz)) return false;
        }
    }
    if (has_name_strx && !*out_file) *out_file = dw_strx_at(str, str_offs, str_offs_base, name_strx);
    if (has_dir_strx && !*out_dir) *out_dir = dw_strx_at(str, str_offs, str_offs_base, dir_strx);
    return *out_file != NULL && (*out_file)[0] != 0;
}

static void stab_resolve_so(const InObj *obj, char *dir_buf, size_t dir_cap,
                            const char **out_dir, const char **out_file) {
    const char *raw_dir = NULL, *raw_file = NULL;
    if (!stab_dwarf_cu_source(obj, &raw_dir, &raw_file)) {
        const char *fallback = obj->ar_member ? obj->ar_member : (obj->name ? obj->name : "");
        const char *slash = strrchr(fallback, '/');
        if (slash) {
            size_t dlen = (size_t)(slash - fallback) + 1;
            if (dlen < dir_cap) {
                memcpy(dir_buf, fallback, dlen);
                dir_buf[dlen] = 0;
                *out_dir = dir_buf;
            } else {
                *out_dir = "";
            }
            *out_file = slash + 1;
        } else {
            *out_dir = "";
            *out_file = fallback;
        }
        return;
    }
    if (raw_file[0] == '/') {
        const char *slash = strrchr(raw_file, '/');
        size_t dlen = (size_t)(slash - raw_file) + 1;
        if (dlen < dir_cap) {
            memcpy(dir_buf, raw_file, dlen);
            dir_buf[dlen] = 0;
            *out_dir = dir_buf;
        } else {
            *out_dir = "";
        }
        *out_file = slash + 1;
        return;
    }
    if (raw_dir && raw_dir[0]) {
        size_t dlen = strlen(raw_dir);
        bool need_slash = raw_dir[dlen - 1] != '/';
        if (dlen + (size_t)need_slash < dir_cap) {
            memcpy(dir_buf, raw_dir, dlen);
            if (need_slash) dir_buf[dlen++] = '/';
            dir_buf[dlen] = 0;
            *out_dir = dir_buf;
        } else {
            *out_dir = raw_dir;
        }
    } else {
        *out_dir = "";
    }
    *out_file = raw_file;
}

typedef struct {
    const char *oso_prefix;
    size_t oso_prefix_len;
    char oso_prefix_rp[PATH_MAX];
    size_t oso_prefix_rp_len;
    char cwd[PATH_MAX];
    size_t cwd_len;
    const char *last_ar_src;
    char last_ar_rp[PATH_MAX];
    bool has_last_ar;
} StabCache;

static void stab_cache_init(StabCache *sc) {
    memset(sc, 0, sizeof(*sc));
    if (!options.oso_prefix || !options.oso_prefix[0]) return;
    sc->oso_prefix = options.oso_prefix;
    sc->oso_prefix_len = strlen(sc->oso_prefix);
    if (!strcmp(sc->oso_prefix, ".")) {
        if (getcwd(sc->cwd, sizeof(sc->cwd))) {
            sc->cwd_len = strlen(sc->cwd);
            if (sc->cwd_len && sc->cwd[sc->cwd_len - 1] != '/' && sc->cwd_len + 1 < sizeof(sc->cwd)) {
                sc->cwd[sc->cwd_len++] = '/';
                sc->cwd[sc->cwd_len] = 0;
            }
        }
    } else if (realpath(sc->oso_prefix, sc->oso_prefix_rp)) {
        sc->oso_prefix_rp_len = strlen(sc->oso_prefix_rp);
        if (sc->oso_prefix[sc->oso_prefix_len - 1] == '/' && sc->oso_prefix_rp_len &&
            sc->oso_prefix_rp[sc->oso_prefix_rp_len - 1] != '/' &&
            sc->oso_prefix_rp_len + 1 < sizeof(sc->oso_prefix_rp)) {
            sc->oso_prefix_rp[sc->oso_prefix_rp_len++] = '/';
            sc->oso_prefix_rp[sc->oso_prefix_rp_len] = 0;
        }
    }
}

static const char *stab_resolve_oso(const InObj *obj, StabCache *sc, char *buf, size_t cap) {
    char rp[PATH_MAX];
    const char *base_src = obj->ar_path ? obj->ar_path : (obj->name ? obj->name : "");
    const char *base = base_src;
    if (base_src[0]) {
        if (obj->ar_path && sc->has_last_ar && sc->last_ar_src &&
            (sc->last_ar_src == base_src || !strcmp(sc->last_ar_src, base_src))) {
            base = sc->last_ar_rp;
        } else if (realpath(base_src, rp)) {
            base = rp;
            if (obj->ar_path) {
                sc->last_ar_src = base_src;
                memcpy(sc->last_ar_rp, rp, strlen(rp) + 1);
                sc->has_last_ar = true;
            }
        }
    }
    int n;
    if (obj->ar_path && obj->ar_member)
        n = snprintf(buf, cap, "%s(%s)", base, obj->ar_member);
    else
        n = snprintf(buf, cap, "%s", base);
    if (n < 0 || (size_t)n >= cap) return base_src;
    size_t flen = (size_t)n;

    if (!sc->oso_prefix) return buf;
    if (!strcmp(sc->oso_prefix, ".")) {
        if (sc->cwd_len && flen > sc->cwd_len && !strncmp(buf, sc->cwd, sc->cwd_len))
            return buf + sc->cwd_len;
        return buf;
    }
    if (flen > sc->oso_prefix_len && !strncmp(buf, sc->oso_prefix, sc->oso_prefix_len))
        return buf + sc->oso_prefix_len;
    if (sc->oso_prefix_rp_len && flen > sc->oso_prefix_rp_len &&
        !strncmp(buf, sc->oso_prefix_rp, sc->oso_prefix_rp_len))
        return buf + sc->oso_prefix_rp_len;
    return buf;
}

typedef struct {
    const char *name;
    uint64_t off;
    uint64_t vmaddr;
    uint64_t size;
    int in_sec_idx;
    uint8_t out_sect_1based;
    bool is_code;
    bool is_ext;
    bool emit;
} StabSym;

static int cmp_stab_sym(const void *a, const void *b) {
    const StabSym *x = a, *y = b;
    if (x->in_sec_idx != y->in_sec_idx) return x->in_sec_idx < y->in_sec_idx ? -1 : 1;
    if (x->off != y->off) return x->off < y->off ? -1 : 1;
    if (x->emit != y->emit) return x->emit ? -1 : 1;
    return strcmp(x->name, y->name);
}

static void stab_emit_obj(OutSymBuf *osb, StabCache *sc, int oi, bool *emitted_any) {
    const InObj *obj = &g_objs[oi];
    if (!obj->has_dwarf || !obj->nsyms) return;
    StabSym *items = NULL;
    size_t count = 0, cap = 0;
    for (uint32_t j = 0; j < obj->nsyms; ++j) {
        const struct nlist_64 *nl = &obj->syms[j];
        if (nl->n_type & N_STAB) continue;
        unsigned kind = nl->n_type & N_TYPE;
        bool ext = (nl->n_type & N_EXT) != 0;
        StabSym s = {0};
        if (ext) {
            int gi = obj->sym_to_gsym[j];
            if (gi < 0) continue;
            const GSym *g = &g_gsyms[gi];
            if (g->is_common) {
                if (!g->defined || g->obj_idx != oi || g->def_sym_idx != (int)j || !g->name[0])
                    continue;
                s = (StabSym){
                    .name = g->name, .off = 0, .vmaddr = g->vmaddr, .size = g->common_size,
                    .in_sec_idx = -1, .out_sect_1based = g_osecs[g->common_out_sec].out_sect_1based,
                    .is_code = false, .is_ext = true, .emit = true
                };
            } else {
                if (kind != N_SECT || !nl->n_sect || nl->n_sect > obj->nsecs) continue;
                int si = nl->n_sect - 1;
                const InSec *in = &obj->secs[si];
                if (in->out_sec_idx < 0) continue;
                const OutSec *out = &g_osecs[in->out_sec_idx];
                uint64_t delta = nl->n_value - in->orig_addr;
                bool winner = g->defined && g->obj_idx == oi && g->def_sym_idx == (int)j &&
                              !g->is_abs && !g->is_linker_hdr && !g->is_objc_stub;
                bool in_range = delta < in->size && in->out_off <= out->size &&
                                delta < out->size - in->out_off;
                bool is_code = (out->flags & (S_ATTR_PURE_INSTRUCTIONS | S_ATTR_SOME_INSTRUCTIONS)) != 0;
                s = (StabSym){
                    .name = g->name, .off = delta, .vmaddr = winner ? g->vmaddr : 0,
                    .in_sec_idx = si, .out_sect_1based = out->out_sect_1based,
                    .is_code = is_code, .is_ext = true,
                    .emit = winner && in_range && g->name[0] != 0
                };
            }
        } else {
            if (kind != N_SECT || !nl->n_sect || nl->n_sect > obj->nsecs) continue;
            const char *name = ld_map_name(obj, nl->n_un.n_strx);
            if (!name || !*name || ld_map_temporary(name)) continue;
            int si = nl->n_sect - 1;
            const InSec *in = &obj->secs[si];
            if (in->out_sec_idx < 0) continue;
            const OutSec *out = &g_osecs[in->out_sec_idx];
            uint64_t delta = nl->n_value - in->orig_addr;
            bool in_range = delta < in->size && in->out_off <= out->size &&
                            delta < out->size - in->out_off;
            bool is_code = (out->flags & (S_ATTR_PURE_INSTRUCTIONS | S_ATTR_SOME_INSTRUCTIONS)) != 0;
            bool is_priv = stab_is_linker_private(name);
            s = (StabSym){
                .name = name, .off = delta,
                .vmaddr = in_range ? (out->vmaddr + in->out_off + delta) : 0,
                .in_sec_idx = si, .out_sect_1based = out->out_sect_1based,
                .is_code = is_code, .is_ext = false,
                .emit = in_range && !is_priv
            };
        }
        if (count == cap) {
            cap = cap ? cap * 2 : 32;
            items = ld_need(realloc(items, cap * sizeof(*items)));
        }
        items[count++] = s;
    }
    if (!count) { free(items); return; }

    qsort(items, count, sizeof(*items), cmp_stab_sym);

    /* Bound every symbol in each input section by the next distinct offset. */
    bool any_emit = false;
    for (size_t i = 0; i < count;) {
        if (items[i].in_sec_idx < 0) {
            if (items[i].emit) any_emit = true;
            ++i;
            continue;
        }
        int si = items[i].in_sec_idx;
        uint64_t off = items[i].off;
        size_t j = i + 1;
        while (j < count && items[j].in_sec_idx == si && items[j].off == off) ++j;
        const InSec *in = &obj->secs[si];
        const OutSec *out = &g_osecs[in->out_sec_idx];
        uint64_t end_off = (j < count && items[j].in_sec_idx == si) ? items[j].off : in->size;
        uint64_t sz = end_off > off ? end_off - off : 0;
        if (in->out_off <= out->size && off < out->size - in->out_off) {
            uint64_t max_sz = out->size - (in->out_off + off);
            if (sz > max_sz) sz = max_sz;
        } else {
            sz = 0;
        }
        for (size_t k = i; k < j; ++k) {
            items[k].size = sz;
            if (items[k].emit && (!items[k].is_code || sz > 0)) any_emit = true;
        }
        i = j;
    }
    if (!any_emit) { free(items); return; }

    char dir_buf[PATH_MAX], oso_buf[PATH_MAX + 256];
    const char *so_dir = "", *so_file = "";
    stab_resolve_so(obj, dir_buf, sizeof(dir_buf), &so_dir, &so_file);
    const char *oso_path = stab_resolve_oso(obj, sc, oso_buf, sizeof(oso_buf));
    uint64_t oso_mtime = options.reproducible ? 0 : obj->mtime;

    osb_push_sym(osb, 0, N_SO, 1, 0, 0);
    osb_push_sym(osb, osb_add_str(osb, so_dir), N_SO, 0, 0, 0);
    osb_push_sym(osb, osb_add_str(osb, so_file), N_SO, 0, 0, 0);
    osb_push_sym(osb, osb_add_str(osb, oso_path), N_OSO, 0, 1, oso_mtime);

    for (size_t i = 0; i < count; ++i) {
        const StabSym *it = &items[i];
        if (!it->emit || !it->is_code || !it->size) continue;
        if (i > 0 && items[i - 1].emit && items[i - 1].is_code &&
            items[i - 1].vmaddr == it->vmaddr && !strcmp(items[i - 1].name, it->name))
            continue;
        osb_push_sym(osb, 0, N_BNSYM, it->out_sect_1based, 0, it->vmaddr);
        osb_push_sym(osb, osb_add_str(osb, it->name), N_FUN, it->out_sect_1based, 0, it->vmaddr);
        osb_push_sym(osb, 0, N_FUN, 0, 0, it->size);
        osb_push_sym(osb, 0, N_ENSYM, it->out_sect_1based, 0, it->vmaddr);
    }
    for (size_t i = 0; i < count; ++i) {
        const StabSym *it = &items[i];
        if (!it->emit || it->is_code) continue;
        if (i > 0 && items[i - 1].emit && !items[i - 1].is_code &&
            items[i - 1].is_ext == it->is_ext && items[i - 1].vmaddr == it->vmaddr &&
            !strcmp(items[i - 1].name, it->name))
            continue;
        if (it->is_ext) {
            osb_push_sym(osb, osb_add_str(osb, it->name), N_GSYM, 0, 0, 0);
        } else {
            osb_push_sym(osb, osb_add_str(osb, it->name), N_STSYM, it->out_sect_1based, 0, it->vmaddr);
        }
    }
    *emitted_any = true;
    free(items);
}

typedef struct {
    OutSymBuf osb;
    bool emitted_any;
} StabWorkerOut;

typedef struct {
    const StabCache *base_cache;
    StabWorkerOut *workers;
} StabEmitCtx;

typedef struct {
    OutSymBuf *dst;
    OutSymBuf *workers;
    uint32_t *sym_base;
    size_t *str_base;
} OsbMergeCtx;

static void osb_merge_copy_worker(int tid, int nthreads, void *ctx) {
    (void)nthreads;
    OsbMergeCtx *mc = (OsbMergeCtx *)ctx;
    OutSymBuf *wo = &mc->workers[tid];
    uint32_t sbase = mc->sym_base[tid];
    size_t tbase = mc->str_base[tid];
    uint32_t str_delta = (uint32_t)(tbase - 1);
    if (wo->str_len > 1) {
        memcpy(mc->dst->str + tbase, wo->str + 1, wo->str_len - 1);
    }
    struct nlist_64 *out = mc->dst->data + sbase;
    for (uint32_t i = 0; i < wo->count; i++) {
        struct nlist_64 nl = wo->data[i];
        if (nl.n_un.n_strx) nl.n_un.n_strx += str_delta;
        out[i] = nl;
    }
}

static void osb_merge_workers(OutSymBuf *dst, OutSymBuf *workers, int count) {
    size_t add_syms = 0, add_str = 0;
    uint32_t sym_base[MAX_THREADS];
    size_t str_base[MAX_THREADS];
    for (int t = 0; t < count; t++) {
        sym_base[t] = dst->count + (uint32_t)add_syms;
        str_base[t] = dst->str_len + add_str;
        add_syms += workers[t].count;
        if (workers[t].str_len > 1) add_str += workers[t].str_len - 1;
    }
    if (add_syms > UINT32_MAX - dst->count || add_str > UINT32_MAX - dst->str_len)
        ld_fatal(EXIT_UNSUPPORTED, "UNSUPPORTED: symbol table exceeds 32-bit limits");
    if (dst->count + (uint32_t)add_syms > dst->cap) {
        uint32_t ncap = dst->cap ? dst->cap : 256;
        while (ncap < dst->count + (uint32_t)add_syms)
            ncap = (ncap > UINT32_MAX / 2) ? (dst->count + (uint32_t)add_syms) : ncap * 2;
        dst->data = ld_need(realloc(dst->data, (size_t)ncap * sizeof(*dst->data)));
        dst->cap = ncap;
    }
    if (dst->str_len + add_str > dst->str_cap) {
        size_t ncap = dst->str_cap ? dst->str_cap : 4096;
        while (ncap < dst->str_len + add_str) ncap *= 2;
        dst->str = ld_need(realloc(dst->str, ncap));
        dst->str_cap = ncap;
    }
    if (count > 1 && (add_syms >= 4096 || add_str >= (256u << 10))) {
        OsbMergeCtx mc = { dst, workers, sym_base, str_base };
        pool_run(count, osb_merge_copy_worker, &mc);
        dst->count += (uint32_t)add_syms;
        dst->str_len += add_str;
    } else {
        for (int t = 0; t < count; t++) {
            OutSymBuf *wo = &workers[t];
            uint32_t str_delta = (uint32_t)(dst->str_len - 1);
            if (wo->str_len > 1) {
                memcpy(dst->str + dst->str_len, wo->str + 1, wo->str_len - 1);
                dst->str_len += wo->str_len - 1;
            }
            for (uint32_t i = 0; i < wo->count; i++) {
                struct nlist_64 nl = wo->data[i];
                if (nl.n_un.n_strx) nl.n_un.n_strx += str_delta;
                dst->data[dst->count++] = nl;
            }
        }
    }
    for (int t = 0; t < count; t++) {
        free(workers[t].data);
        free(workers[t].str);
    }
    free(workers);
}

typedef struct {
    const ExportKey *keys;
    int count;
    bool is_pext;
    OutSymBuf *workers;
} GsymEmitCtx;

static void gsym_emit_worker(int tid, int nthreads, void *ctx) {
    GsymEmitCtx *gc = (GsymEmitCtx *)ctx;
    OutSymBuf *wo = &gc->workers[tid];
    int lo = (int)((int64_t)gc->count * tid / nthreads);
    int hi = (int)((int64_t)gc->count * (tid + 1) / nthreads);
    uint8_t base_type = gc->is_pext ? N_PEXT : N_EXT;
    for (int k = lo; k < hi; k++) {
        const GSym *g = &g_gsyms[gc->keys[k].gi];
        uint8_t ntype = base_type;
        uint8_t nsect = NO_SECT;
        if (g->is_abs) {
            ntype |= N_ABS;
        } else {
            ntype |= N_SECT;
            if (g->is_linker_hdr) nsect = 1;
            else if (g->is_common) nsect = g_osecs[g->common_out_sec].out_sect_1based;
            else if (g->obj_idx >= 0 && g->in_sec_idx >= 0 &&
                     g_objs[g->obj_idx].secs[g->in_sec_idx].out_sec_idx >= 0)
                nsect = g_osecs[g_objs[g->obj_idx].secs[g->in_sec_idx].out_sec_idx].out_sect_1based;
            else continue;
        }
        uint16_t ndesc = g->is_weak_def ? N_WEAK_DEF : 0;
        osb_push_sym(wo, osb_add_str_len(wo, g->name, g->len), ntype, nsect, ndesc, g->vmaddr);
    }
}

static void emit_gsym_keys(OutSymBuf *osb, const ExportKey *keys, int count,
                           bool is_pext, int threads) {
    if (count <= 0) return;
    int nt = (count >= 4096 && threads > 1) ? threads : 1;
    if (nt <= 1) {
        GsymEmitCtx gc = { keys, count, is_pext, osb };
        gsym_emit_worker(0, 1, &gc);
        return;
    }
    OutSymBuf *workers = ld_need(calloc((size_t)nt, sizeof(*workers)));
    for (int t = 0; t < nt; t++) {
        size_t cap = (size_t)(count / nt) * 32 + 4096;
        workers[t].str_cap = cap;
        workers[t].str = ld_need(malloc(cap));
        workers[t].str[0] = 0;
        workers[t].str_len = 1;
    }
    GsymEmitCtx gc = { keys, count, is_pext, workers };
    pool_run(nt, gsym_emit_worker, &gc);
    osb_merge_workers(osb, workers, nt);
}

static void locals_emit_worker(int tid, int nthreads, void *ctx) {
    OutSymBuf *workers = (OutSymBuf *)ctx;
    OutSymBuf *wo = &workers[tid];
    int lo = (int)((int64_t)g_nobjs * tid / nthreads);
    int hi = (int)((int64_t)g_nobjs * (tid + 1) / nthreads);
    for (int oi = lo; oi < hi; ++oi) {
        const InObj *obj = &g_objs[oi];
        for (uint32_t j = 0; j < obj->nsyms; j++) {
            const struct nlist_64 *nl = &obj->syms[j];
            if (nl->n_type & (N_EXT | N_STAB)) continue;
            if ((nl->n_type & N_TYPE) != N_SECT || !nl->n_sect || nl->n_sect > obj->nsecs) continue;
            const char *name = ld_map_name(obj, nl->n_un.n_strx);
            if (!name || !*name || ld_map_temporary(name) || stab_is_linker_private(name)) continue;
            const InSec *in = &obj->secs[nl->n_sect - 1];
            if (in->out_sec_idx < 0) continue;
            const OutSec *out = &g_osecs[in->out_sec_idx];
            uint64_t delta = nl->n_value - in->orig_addr;
            if (delta >= in->size || in->out_off > out->size || delta >= out->size - in->out_off)
                continue;
            osb_push_sym(wo, osb_add_str(wo, name), N_SECT, out->out_sect_1based, 0,
                         out->vmaddr + in->out_off + delta);
        }
    }
}

static void stab_emit_worker(int tid, int nthreads, void *ctx) {
    StabEmitCtx *sc = (StabEmitCtx *)ctx;
    StabWorkerOut *wo = &sc->workers[tid];
    StabCache cache = *sc->base_cache;
    cache.last_ar_src = NULL;
    cache.has_last_ar = false;
    int lo = (int)((int64_t)g_nobjs * tid / nthreads);
    int hi = (int)((int64_t)g_nobjs * (tid + 1) / nthreads);
    for (int oi = lo; oi < hi; ++oi) {
        stab_emit_obj(&wo->osb, &cache, oi, &wo->emitted_any);
    }
}

/* Inputs may still be live on a fatal diagnostic inside a merge. */
static LdFiles files;
static LdStrings required; /* -u and the single names of export lists */
static ParsedInput *parsed;
static SdkSymMap symmap;
static uint8_t *gsym_flags;
static int *flagged_gis, *raw_didx;

static void ld_free_scan(void) {
    free(flagged_gis);
    free(gsym_flags);
    free(raw_didx);
    flagged_gis = NULL;
    gsym_flags = NULL;
    raw_didx = NULL;
}

static void ld_free_parsed(void) {
    if (!parsed) return;
    for (size_t i = 0; i < files.count; ++i) {
        free(parsed[i].selected);
        release_parsed_object(&parsed[i]);
    }
    free(parsed);
    parsed = NULL;
}

static void ld_cleanup(void) {
    pool_shutdown();
    ld_free_parsed();
    ld_free_scan();
    ar_cleanup();
    free(g_autolink_ht);
    free(g_autolink_queue);
    free(g_seen_ids);
    for (int i = 0; i < g_nobjs; ++i) {
        InObj *obj = &g_objs[i];
        for (int si = 0; si < obj->nsecs; ++si) {
            const uint8_t *base = obj->secs[si].base;
            if (base != obj->buf) free((void *)base);
        }
        free(obj->secs);
        free(obj->live_syms);
        free(obj->lgots);
    }
    free(g_objs);
    free(g_gsyms);
    free(g_dead_symbols);
    unw_cleanup();
    for (int s = 0; s < GSYM_SHARDS; ++s) free(g_gsym_shards[s].slots);
    for (int s = 0; s < LDSYM_SHARDS; ++s) free(g_ldsym_shards[s].slots);
    free(g_tbd_work);
    g_tbd_work = NULL;
    g_tbd_work_n = g_tbd_work_cap = 0;
    free(g_dylibs);
    reexp_cache_free();
    while (g_tbd_keep) {
        TbdKeepNode *next = g_tbd_keep->next;
        tbd_free(g_tbd_keep->tbd);
        free(g_tbd_keep);
        g_tbd_keep = next;
    }
    while (g_str_arena) {
        StrChunk *next = g_str_arena->next;
        free(g_str_arena);
        g_str_arena = next;
    }
    if (symmap.leg_dylibs) {
        for (uint32_t i = 0; i < symmap.ndylibs; ++i) free(symmap.leg_dylibs[i]);
    }
    free(symmap.leg_dylibs);
    free(symmap.leg_arena);
    free(symmap.leg_ht);
    free(symmap.dylib_remap);
    while (g_mappings) {
        LdMapping *next = g_mappings->next;
        if (g_mappings->size) munmap(g_mappings->base, g_mappings->size);
        free(g_mappings);
        g_mappings = next;
    }
    free(files.data);
    free((void *)required.data);
    ld_options_free(&options);
}

/* Release phase-local storage on every return, including diagnostics. */
#define LD_CLEANUP(fn) __attribute__((cleanup(fn)))
static void ld_free_ptr(void *slot) {
    void *ptr;
    memcpy(&ptr, slot, sizeof(ptr));
    free(ptr);
}

typedef struct {
    uint8_t *data;
    size_t capacity;
    bool mapped;
} LdImage;

static void ld_free_image(LdImage *image) {
    free_seg_buf(image->data, image->capacity, image->mapped);
    image->data = NULL;
}

static bool ld_reserve_image(LdImage *image, size_t size, size_t used) {
    if (image->capacity >= size) return true;
    bool mapped;
    uint8_t *data = alloc_seg_buf(size, &mapped);
    if (!data) return false;
    if (used) memcpy(data, image->data, used);
    ld_free_image(image);
    *image = (LdImage){data, size, mapped};
    return true;
}

static void ld_free_island_refs(TextInSecRef **refs, int **positions) {
    for (int i = 0; i < g_nosecs; ++i) free(refs[i]);
    for (int i = 0; i < g_nobjs; ++i) free(positions[i]);
    free(positions);
}

static void ld_free_islands(IslandRedirHT *redir, BranchIslandBank *banks, int count,
                            BranchIsland *islands) {
    free(redir->slots);
    for (int i = 0; i < count; ++i) free(banks[i].island_idxs);
    free(banks);
    free(islands);
}

static void ld_free_fixups(FixupVec *vectors, int count, FixupVec *header) {
    for (int i = 0; i < count; ++i) free(vectors[i].data);
    free(vectors);
    free(header->data);
}

typedef struct {
    uint32_t *count[OSEG_COUNT], *start[OSEG_COUNT];
    Fixup *fixups[OSEG_COUNT];
    uint8_t *info[OSEG_COUNT];
} LdPages;

static void ld_free_pages(LdPages *pages) {
    for (int s = OSEG_DATA_CONST; s < OSEG_COUNT; ++s) {
        free(pages->count[s]);
        free(pages->start[s]);
        free(pages->fixups[s]);
        free(pages->info[s]);
    }
}

typedef struct {
    int gi;
    size_t stub_off;
    size_t methname_off;
    size_t selref_off;
    const char *sel;
    size_t sel_len;
} ObjcStub;

/* Labels at the limits of a section or a segment. The end of a segment is the
 * end of its last section, without the rest of the page. */
enum { BOUND_SECTION = 1, BOUND_SEGMENT = 2, BOUND_END = 4 };

/* Recognizes section$start$SEG$SECT, segment$end$SEG and so on. The section
 * need not exist, and is then made empty. The place is a section or segment. */
static uint8_t boundary_symbol(const char *name, int *place) {
    uint8_t kind = !strncmp(name, "section$", 8) ? BOUND_SECTION :
                   !strncmp(name, "segment$", 8) ? BOUND_SEGMENT : 0;
    if (!kind) return 0;
    name += 8;
    if (!strncmp(name, "start$", 6)) name += 6;
    else if (!strncmp(name, "end$", 4)) { name += 4; kind |= BOUND_END; }
    else return 0;
    const char *sect = kind & BOUND_SECTION ? strchr(name, '$') : NULL;
    size_t length = sect ? (size_t)(sect - name) : strlen(name);
    int seg = 0;
    while (seg < OSEG_COUNT && (strlen(g_segnames[seg]) != length || memcmp(name, g_segnames[seg], length))) ++seg;
    if (seg == OSEG_COUNT) return 0;
    *place = seg;
    if (kind & BOUND_SEGMENT) return kind;
    if (!sect || !sect[1] || strlen(sect + 1) > 16) return 0;
    *place = try_out_sec(g_segnames[seg], sect + 1, S_REGULAR, 0);
    if (*place == OSEC_LIMIT) exit(EXIT_UNSUPPORTED);
    if (*place < 0) return 0;
    g_osecs[*place].is_bounded = true;
    return kind;
}

static uint64_t boundary_address(const GSym *g, const uint64_t *seg_vm) {
    if (g->boundary & BOUND_SECTION) {
        const OutSec *o = &g_osecs[g->common_out_sec];
        return o->vmaddr + (g->boundary & BOUND_END ? o->size : 0);
    }
    uint64_t address = seg_vm[g->common_out_sec];
    if (g->boundary & BOUND_END)
        for (int i = 0; i < g_nosecs; ++i)
            if ((int)g_osecs[i].seg == g->common_out_sec && g_osecs[i].vmaddr + g_osecs[i].size > address)
                address = g_osecs[i].vmaddr + g_osecs[i].size;
    return address;
}

/* Place the sections of a writable segment: content first, then zero-fill.
 * Section numbers are only given by the first layout. */
static void layout_data(OutSegId seg, uint64_t vm, uint64_t fileoff, uint64_t *filesz,
                        uint64_t *vmsz, uint8_t *number, uint64_t *tlv_base) {
    uint64_t pos = 0, content = 0;
    *tlv_base = 0;
    for (int ord = 0; ord <= 4; ord++) {
        for (int i = 0; i < g_nosecs; i++) {
            OutSec *o = &g_osecs[i];
            if (o->seg != seg || data_sec_order(o->flags) != ord) continue;
            pos = align_up64(pos, 1ULL << o->align_p2);
            o->fileoff = ord <= 2 ? fileoff + pos : 0;
            o->vmaddr = vm + pos;
            if (number) o->out_sect_1based = (*number)++;
            pos += o->size;
            if ((ord == 2 || ord == 3) && *tlv_base == 0) *tlv_base = o->vmaddr;
        }
        if (ord == 2) content = pos;
    }
    *filesz = align_up64(content, PAGE_SZ);
    *vmsz = align_up64(pos ? pos : seg == OSEG_DATA ? 8 : 0, PAGE_SZ);
}

/* Dead stripping can empty a section of __DATA_DIRTY, and then it goes. */
static void ld_drop_dirty(void) {
    int map[MAX_OSECS], n = 0;
    bool used[MAX_OSECS] = {0}, dirty = false;
    for (int i = 0; i < g_nosecs; ++i) dirty |= g_osecs[i].seg == OSEG_DATA_DIRTY;
    if (!dirty) return;
    for (int oi = 0; oi < g_nobjs; ++oi)
        for (int si = 0; si < g_objs[oi].nsecs; ++si)
            if (g_objs[oi].secs[si].out_sec_idx >= 0) used[g_objs[oi].secs[si].out_sec_idx] = true;
    for (int i = 0; i < g_nosecs; ++i) {
        if (g_osecs[i].seg == OSEG_DATA_DIRTY && !used[i]) continue;
        map[i] = n;
        g_osecs[n++] = g_osecs[i];
    }
    if (n == g_nosecs) return;
    g_nosecs = n;
    for (int oi = 0; oi < g_nobjs; ++oi)
        for (int si = 0; si < g_objs[oi].nsecs; ++si)
            if (g_objs[oi].secs[si].out_sec_idx >= 0)
                g_objs[oi].secs[si].out_sec_idx = map[g_objs[oi].secs[si].out_sec_idx];
}

static void resolve_vmaddrs(int sec_objc_stubs, const ObjcStub *objc_stubs, const uint64_t *seg_vm) {
    for (int i = 0; i < g_ngsyms; i++) {
        GSym *g = &g_gsyms[i];
        if (!g->defined || g->is_abs) continue;
        if (g->is_linker_hdr) {
            g->vmaddr = g->boundary ? boundary_address(g, seg_vm) : g_base_vm;
        } else if (g->is_objc_stub) {
            g->vmaddr = g_osecs[sec_objc_stubs].vmaddr + objc_stubs[g->objc_stub_idx].stub_off;
        } else if (g->is_common) {
            g->vmaddr = g_osecs[g->common_out_sec].vmaddr + g->common_out_off;
        } else {
            const InSec *is = &g_objs[g->obj_idx].secs[g->in_sec_idx];
            g->vmaddr = g_osecs[is->out_sec_idx].vmaddr + is->out_off + g->in_sec_off;
        }
    }
}

typedef struct {
    double parse;
    uint64_t section_bytes;
    int objects;
} LoadStats;

/* No file that the link writes may be one that it reads. */
static bool outputs_apart(const LdOptions *o) {
    const char *cache = o->object_cache;
    if (!cache) return true;
    const char *others[] = {o->output, o->map, o->symmap, o->entitlements};
    for (size_t i = 0; i < sizeof(others) / sizeof(others[0]); ++i) {
        if (!others[i] || !ld_same_output(cache, others[i])) continue;
        fprintf(stderr, "rapid-ld: object cache path aliases another link file\n");
        return false;
    }
    for (size_t i = 0; i < o->filelists.count; ++i) {
        if (!ld_same_output(cache, o->filelists.data[i])) continue;
        fprintf(stderr, "rapid-ld: object cache path aliases an input file list\n");
        return false;
    }
    return true;
}

typedef struct {
    InputIdentity output, map;
    bool output_exists, map_exists;
} OutputFiles;

static int check_aliases(const LdOptions *o, const OutputFiles *out, const ObjectCache *cache, const ParsedInput *pi,
                         const char *path) {
    InputIdentity id = pi->identity;
    /* Options name the bundle. The map must also stay away from the file that was chosen in it. */
    bool known = !pi->selected || ((out->map_exists || out->output_exists) && input_identity(path, &id));
    if (o->object_cache && (!strcmp(o->object_cache, path) ||
                            (cache->exists && input_identity_equal(cache->identity, pi->identity)))) {
        fprintf(stderr, "rapid-ld: object cache path aliases an input: %s\n", o->object_cache);
        return LD_EXIT_USAGE;
    }
    if (!strcmp(o->output, path) || (pi->selected && !strcmp(o->output, pi->selected)) ||
        (out->output_exists &&
         ((known && input_identity_equal(out->output, id) && output_destroys(o->output, path)) ||
          (pi->selected && input_identity_equal(out->output, pi->identity) &&
           output_destroys(o->output, pi->selected))))) {
        fprintf(stderr, "rapid-ld: output path aliases an input: %s\n", o->output);
        return LD_EXIT_USAGE;
    }
    if (o->map && (!strcmp(o->map, path) || (out->map_exists && known && input_identity_equal(out->map, id)))) {
        fprintf(stderr, "rapid-ld: map path aliases an input: %s\n", o->map);
        return LD_EXIT_USAGE;
    }
    if (pi->err_code) {
        fprintf(stderr, "%s\n", pi->err_msg);
        return pi->err_code;
    }
    if (pi->selected && o->map &&
        (!strcmp(o->map, pi->selected) || (out->map_exists && input_identity_equal(out->map, pi->identity)))) {
        fprintf(stderr, "rapid-ld: map path aliases a library slice: %s\n", o->map);
        return LD_EXIT_USAGE;
    }
    return 0;
}

/* Libraries are entered in the order of the command line: the first one that has a symbol gives it. */
static int enter_library(ParsedInput *pi, unsigned use, int order, int threads) {
    if (pi->kind == IN_KIND_ARCHIVE) {
        if (use & (LD_USE_REEXPORT | LD_USE_UPWARD)) {
            fprintf(stderr, "UNSUPPORTED: %s is an archive, only a dynamic library can be re-exported or upward\n", pi->path);
            return LD_EXIT_UNSUPPORTED;
        }
        return register_archive_mem(pi->buf, pi->len, pi->path, pi->identity,
                                    options.all_load || (use & LD_USE_FORCE), (use & LD_USE_HIDDEN) != 0, order)
                   ? 0 : LD_EXIT_USAGE;
    }
    if (use & LD_USE_FORCE) {
        fprintf(stderr, "UNSUPPORTED: -force_load %s: not an archive\n", pi->path);
        return LD_EXIT_UNSUPPORTED;
    }
    if ((use & LD_USE_UPWARD) && !options.dylib) {
        ld_warn(&options, "%s is not upward: nothing waits for a program", pi->path);
        use &= ~(unsigned)LD_USE_UPWARD;
    }
    if (use & LD_USE_HIDDEN) ld_warn(&options, "symbols of the dynamic library %s cannot be hidden", pi->path);
    bool tbd = pi->kind == IN_KIND_TBD;
    g_input_order = order;
    if (!tbd && g_tbd_work_n) ldsym_flush(threads);
    if (!(tbd ? load_input_tbd_mem(pi->buf, pi->len, pi->path, use, pi->tbd)
              : load_input_dylib_mem(pi->buf, pi->len, pi->path, use))) {
        pi->tbd = NULL;
        fprintf(stderr, "rapid-ld: %s is no library for %s\n", pi->path, options.platform->name);
        return LD_EXIT_USAGE;
    }
    pi->tbd = NULL;
    return 0;
}

typedef struct {
    char **paths;
    size_t n;
    int next_idx;
} ReexpParseCtx;

static void reexp_parse_one_path(const char *path) {
    uint64_t h = fnv1a_bytes(path, strlen(path));
    ReexpEntry *e = reexp_cache_find(path, h);
    if (!e || e->tried) return;
    size_t len = 0;
    const uint8_t *buf = mmap_file_ro(path, &len);
    e->buf = buf;
    e->len = len;
    e->tried = true;
    if (!buf) return;
    if (is_tbd_mem(buf, len)) {
        e->is_tbd = true;
        TbdIndex *tbd = tbd_create(options.platform->tbd, options.minimum_os);
        if (!tbd) { e->status = TBD_NO_MEMORY; return; }
        tbd_set_skip_index(tbd, true);
        size_t err_off = 0;
        e->status = tbd_parse(tbd, buf, len, &err_off);
        if (e->status == TBD_OK) e->tbd = tbd;
        else tbd_free(tbd);
    }
}

static void reexp_parse_worker(int tid, int nthreads, void *ctx) {
    (void)tid; (void)nthreads;
    ReexpParseCtx *rc = (ReexpParseCtx *)ctx;
    for (;;) {
        int i = __atomic_fetch_add(&rc->next_idx, 1, __ATOMIC_RELAXED);
        if ((size_t)i >= rc->n) break;
        reexp_parse_one_path(rc->paths[i]);
    }
}

static void reexp_collect_one(TbdIndex *tbd, const char *dir, char ***batch, size_t *nb, size_t *cap_b) {
    size_t ndocs = tbd_document_count(tbd);
    for (size_t di = 0; di < ndocs; di++) {
        TbdDocument doc;
        tbd_document_at(tbd, di, &doc);
        for (uint32_t ri = 0; ri < doc.reexport_count; ri++) {
            const char *name = tbd_reexport_at(tbd, di, ri);
            if (!name || !*name) continue;
            if (dylib_public(name)) {
                bool already = false;
                for (int gi = 0; gi < g_ndylibs; gi++) {
                    if (g_dylibs[gi].read && !strcmp(g_dylibs[gi].install_name, name)) {
                        already = true;
                        break;
                    }
                }
                if (already) continue;
            }
            char *rp = tbd_resolve_path(name, dir);
            if (!rp) continue;
            uint64_t h = fnv1a_bytes(rp, strlen(rp));
            bool is_new = false;
            size_t pos = reexp_cache_insert(rp, h, &is_new);
            if (is_new) {
                if (*nb == *cap_b) {
                    *cap_b = *cap_b ? *cap_b * 2 : 64;
                    *batch = ld_need(realloc(*batch, *cap_b * sizeof(**batch)));
                }
                (*batch)[(*nb)++] = g_reexp_ht[pos].path;
            }
        }
    }
}

static void reexp_preparse_batch(const ParsedInput *pis, size_t n, int threads) {
    if (threads <= 1) return;
    typedef struct { TbdIndex *tbd; char *dir; } FrontierItem;
    FrontierItem *front = ld_need(malloc((n ? n : 1) * sizeof(*front)));
    size_t nf = 0;
    for (size_t i = 0; i < n; i++) {
        if (pis[i].err_code || pis[i].kind != IN_KIND_TBD || !pis[i].tbd) continue;
        const char *p = pis[i].selected ? pis[i].selected : pis[i].path;
        if (!p) continue;
        front[nf++] = (FrontierItem){ pis[i].tbd, dylib_parent(p) };
    }
    for (int depth = 0; depth < 8 && nf > 0; depth++) {
        char **batch = NULL;
        size_t nb = 0, cap_b = 0;
        for (size_t fi = 0; fi < nf; fi++) {
            reexp_collect_one(front[fi].tbd, front[fi].dir, &batch, &nb, &cap_b);
            free(front[fi].dir);
        }
        free(front);
        front = NULL;
        nf = 0;
        if (!nb) { free(batch); break; }
        ReexpParseCtx rc = { batch, nb, 0 };
        int nt = nb < (size_t)threads ? (int)nb : threads;
        pool_run(nt, reexp_parse_worker, &rc);
        front = ld_need(malloc(nb * sizeof(*front)));
        for (size_t i = 0; i < nb; i++) {
            uint64_t h = fnv1a_bytes(batch[i], strlen(batch[i]));
            ReexpEntry *e = reexp_cache_find(batch[i], h);
            if (e && e->is_tbd && e->status == TBD_OK && e->tbd) {
                front[nf++] = (FrontierItem){ e->tbd, dylib_parent(batch[i]) };
            }
        }
        free(batch);
    }
    for (size_t fi = 0; fi < nf; fi++) free(front[fi].dir);
    free(front);
}

typedef struct {
    const LdFile *inputs;
    const int *idxs;
    int nidxs;
    ParsedInput *parsed;
    int next_idx;
    const ObjectCache *cache;
    char **reexp_paths;
    size_t nreexp;
    int next_reexp;
    bool use_slab;
} FusedParseCtx;

static void fused_parse_worker(int tid, int nthreads, void *ctx) {
    (void)tid; (void)nthreads;
    FusedParseCtx *fc = (FusedParseCtx *)ctx;
    InputSlab slab = {0};
    for (;;) {
        int ri = __atomic_fetch_add(&fc->next_reexp, 1, __ATOMIC_RELAXED);
        if ((size_t)ri >= fc->nreexp) break;
        reexp_parse_one_path(fc->reexp_paths[ri]);
    }
    int batch = fc->use_slab ? 8 : 1;
    for (;;) {
        int s = __atomic_fetch_add(&fc->next_idx, batch, __ATOMIC_RELAXED);
        if (s >= fc->nidxs) break;
        int e = s + batch;
        if (e > fc->nidxs) e = fc->nidxs;
        for (int k = s; k < e; k++) {
            int i = fc->idxs[k];
            const char *path = fc->inputs[i].path;
            if (path_ends_in(path, ".xcframework"))
                parse_xcframework(&fc->parsed[i], path);
            else {
                bool object = path_ends_in(path, ".o");
                ObjectSource *source = object && fc->cache ? fc->cache->sources + i : NULL;
                parse_one_input(&fc->parsed[i], path,
                                object && fc->use_slab ? &slab : NULL,
                                fc->cache, source);
            }
        }
    }
}

typedef struct {
    char magic[4];
    uint32_t version;
    uint64_t total_sz;
    uint32_t n_files;
    uint32_t n_dylibs;
    uint32_t n_seen;
    uint32_t n_syms;
    uint64_t strtab_sz;
    uint64_t shard_cap[LDSYM_SHARDS];
    uint64_t shard_count[LDSYM_SHARDS];
    uint64_t shard_off[LDSYM_SHARDS + 1];
} RtbcHeader;

typedef struct {
    uint64_t path_off;
    uint64_t dev;
    uint64_t ino;
    uint64_t size;
    int64_t mtime_sec;
    int64_t mtime_nsec;
} RtbcFile;

typedef struct {
    uint64_t name_off;
    uint32_t current_version;
    uint32_t compat_version;
    int32_t order;
    uint32_t use;
    uint8_t named;
    uint8_t known;
    uint8_t read;
    uint8_t pad;
} RtbcDylib;

typedef struct {
    uint64_t dev;
    uint64_t ino;
} RtbcSeen;

typedef struct {
    uint64_t name_off;
    uint64_t hash;
    uint32_t len;
    int32_t dylib_table_idx;
} RtbcSym;

typedef struct RtbcStatCtx {
    const RtbcFile *files;
    const char *strtab;
    uint32_t n_files;
    int bad;
    int next_idx;
} RtbcStatCtx;

static void rtbc_stat_worker(int tid, int nthreads, void *ctx) {
    (void)tid; (void)nthreads;
    RtbcStatCtx *sc = (RtbcStatCtx *)ctx;
    for (;;) {
        if (__atomic_load_n(&sc->bad, __ATOMIC_RELAXED)) return;
        int i = __atomic_fetch_add(&sc->next_idx, 1, __ATOMIC_RELAXED);
        if ((uint32_t)i >= sc->n_files) return;
        const RtbcFile *f = &sc->files[i];
        struct stat st;
        if (stat(sc->strtab + f->path_off, &st) != 0 ||
            (uint64_t)st.st_dev != f->dev ||
            (uint64_t)st.st_ino != f->ino ||
            (uint64_t)st.st_size != f->size ||
            (int64_t)st.st_mtimespec.tv_sec != f->mtime_sec ||
            (int64_t)st.st_mtimespec.tv_nsec != f->mtime_nsec) {
            __atomic_store_n(&sc->bad, 1, __ATOMIC_RELAXED);
            return;
        }
    }
}

typedef struct {
    const RtbcHeader *hdr;
    const RtbcSym *syms;
    const char *strtab;
    int next_shard;
} RtbcLoadCtx;

static void rtbc_load_shard_worker(int tid, int nthreads, void *ctx) {
    (void)tid; (void)nthreads;
    RtbcLoadCtx *lc = (RtbcLoadCtx *)ctx;
    for (;;) {
        int s = __atomic_fetch_add(&lc->next_shard, 1, __ATOMIC_RELAXED);
        if (s >= LDSYM_SHARDS) break;
        size_t cap = (size_t)lc->hdr->shard_cap[s];
        size_t cnt = (size_t)lc->hdr->shard_count[s];
        if (!cap || !cnt) continue;
        LdsymShard *sh = &g_ldsym_shards[s];
        free(sh->slots);
        sh->slots = ld_need(calloc(cap, sizeof(LocalDylibSym)));
        sh->cap = cap;
        sh->count = cnt;
        size_t mask = cap - 1;
        size_t a = (size_t)lc->hdr->shard_off[s];
        size_t b = (size_t)lc->hdr->shard_off[s + 1];
        for (size_t i = a; i < b; i++) {
            const RtbcSym *rs = &lc->syms[i];
            size_t pos = (size_t)rs->hash & mask;
            while (sh->slots[pos].name) pos = (pos + 1) & mask;
            sh->slots[pos] = (LocalDylibSym){ lc->strtab + rs->name_off, rs->hash, rs->len, rs->dylib_table_idx };
        }
    }
}

static const char *rtbc_cache_dir(void) {
    const char *d = getenv("RAPID_LD_TBD_CACHE");
    return (d && d[0]) ? d : NULL;
}

static uint64_t rtbc_compute_key(const char *tag, const LdFile *list, const int *idxs, size_t n) {
    uint64_t h = 14695981039346656037ULL;
    const char *parts[4] = { tag, options.platform->tbd, options.syslibroot ? options.syslibroot : "", "RTBC1" };
    for (int k = 0; k < 4; k++) {
        size_t l = strlen(parts[k]) + 1;
        for (size_t i = 0; i < l; i++) { h ^= (uint8_t)parts[k][i]; h *= 1099511628211ULL; }
    }
    uint32_t meta[3] = { options.minimum_os, options.no_implicit_dylibs ? 1u : 0u, (uint32_t)n };
    const uint8_t *mp = (const uint8_t *)meta;
    for (size_t i = 0; i < sizeof(meta); i++) { h ^= mp[i]; h *= 1099511628211ULL; }
    for (size_t k = 0; k < n; k++) {
        int idx = idxs ? idxs[k] : (int)k;
        const char *p = list[idx].path;
        size_t l = strlen(p) + 1;
        for (size_t i = 0; i < l; i++) { h ^= (uint8_t)p[i]; h *= 1099511628211ULL; }
        uint32_t uo[2] = { list[idx].use, (uint32_t)idx };
        const uint8_t *up = (const uint8_t *)uo;
        for (size_t i = 0; i < sizeof(uo); i++) { h ^= up[i]; h *= 1099511628211ULL; }
    }
    return h;
}

typedef struct {
    const RtbcHeader *header;
    const RtbcFile *cached_files;
    const RtbcDylib *cached_dylibs;
    const RtbcSeen *cached_seen;
    const RtbcSym *cached_syms;
    const char *string_table;
    int next_stat_index;
    int stats_completed;
    int metadata_state; /* 0 = pending, 1 = metadata loaded, -1 = failed */
    int validation_failed;
    int next_shard_index;
    const LdFile *inputs;
    const int *object_indices;
    int object_count;
    int next_object_index;
    ParsedInput *parsed;
    const ObjectCache *cache;
    bool use_slab;
} TbdCacheOverlapCtx;

static void rtbc_load_metadata(const RtbcHeader *header, const RtbcDylib *cached_dylibs,
                               const RtbcSeen *cached_seen, const char *string_table) {
    if (header->n_dylibs > 0) {
        g_cap_dylibs = (int)header->n_dylibs + 32;
        g_dylibs = ld_need(realloc(g_dylibs, (size_t)g_cap_dylibs * sizeof(DylibEntry)));
        g_ndylibs = (int)header->n_dylibs;
        for (uint32_t i = 0; i < header->n_dylibs; i++) {
            const RtbcDylib *cached_dylib = &cached_dylibs[i];
            g_dylibs[i] = (DylibEntry){
                .install_name = arena_strdup(string_table + cached_dylib->name_off),
                .current_version = cached_dylib->current_version,
                .compat_version = cached_dylib->compat_version,
                .order = cached_dylib->order,
                .use = cached_dylib->use,
                .named = cached_dylib->named != 0,
                .known = cached_dylib->known != 0,
                .read = cached_dylib->read != 0,
            };
        }
    }
    for (uint32_t i = 0; i < header->n_seen; i++) {
        record_seen_id((InputIdentity){ (dev_t)cached_seen[i].dev, (ino_t)cached_seen[i].ino });
    }
}

static bool rtbc_map_cache(const char *path, const RtbcHeader **out_header,
                           const RtbcFile **out_files, const RtbcDylib **out_dylibs,
                           const RtbcSeen **out_seen, const RtbcSym **out_syms,
                           const char **out_string_table) {
    size_t file_size = 0;
    const uint8_t *mapped_bytes = mmap_file_ro(path, &file_size);
    if (!mapped_bytes || file_size < sizeof(RtbcHeader)) return false;
    const RtbcHeader *header = (const RtbcHeader *)mapped_bytes;
    if (memcmp(header->magic, "RTBC", 4) != 0 || header->version != 1 || header->total_sz != file_size) return false;
    size_t offset = sizeof(RtbcHeader);
    size_t files_bytes = (size_t)header->n_files * sizeof(RtbcFile);
    size_t dylibs_bytes = (size_t)header->n_dylibs * sizeof(RtbcDylib);
    size_t seen_bytes = (size_t)header->n_seen * sizeof(RtbcSeen);
    size_t syms_bytes = (size_t)header->n_syms * sizeof(RtbcSym);
    if (offset + files_bytes + dylibs_bytes + seen_bytes + syms_bytes + header->strtab_sz != file_size) return false;
    *out_header = header;
    *out_files = (const RtbcFile *)(mapped_bytes + offset); offset += files_bytes;
    *out_dylibs = (const RtbcDylib *)(mapped_bytes + offset); offset += dylibs_bytes;
    *out_seen = (const RtbcSeen *)(mapped_bytes + offset); offset += seen_bytes;
    *out_syms = (const RtbcSym *)(mapped_bytes + offset); offset += syms_bytes;
    *out_string_table = (const char *)(mapped_bytes + offset);
    return true;
}

static void rtbc_overlap_worker(int tid, int nthreads, void *ctx) {
    (void)tid; (void)nthreads;
    TbdCacheOverlapCtx *overlap = (TbdCacheOverlapCtx *)ctx;
    const RtbcHeader *header = overlap->header;
    /* Phase 1: parallel stat validation; the thread finishing the last stat loads metadata. */
    if (header && header->n_files > 0) {
        for (;;) {
            if (__atomic_load_n(&overlap->validation_failed, __ATOMIC_RELAXED)) break;
            int file_index = __atomic_fetch_add(&overlap->next_stat_index, 1, __ATOMIC_RELAXED);
            if ((uint32_t)file_index >= header->n_files) break;
            const RtbcFile *cached_file = &overlap->cached_files[file_index];
            struct stat file_stat;
            if (stat(overlap->string_table + cached_file->path_off, &file_stat) != 0 ||
                (uint64_t)file_stat.st_dev != cached_file->dev ||
                (uint64_t)file_stat.st_ino != cached_file->ino ||
                (uint64_t)file_stat.st_size != cached_file->size ||
                (int64_t)file_stat.st_mtimespec.tv_sec != cached_file->mtime_sec ||
                (int64_t)file_stat.st_mtimespec.tv_nsec != cached_file->mtime_nsec) {
                __atomic_store_n(&overlap->validation_failed, 1, __ATOMIC_RELAXED);
                __atomic_store_n(&overlap->metadata_state, -1, __ATOMIC_RELEASE);
                break;
            }
            if (__atomic_fetch_add(&overlap->stats_completed, 1, __ATOMIC_ACQ_REL) == (int)header->n_files - 1 &&
                !__atomic_load_n(&overlap->validation_failed, __ATOMIC_RELAXED)) {
                rtbc_load_metadata(header, overlap->cached_dylibs, overlap->cached_seen, overlap->string_table);
                __atomic_store_n(&overlap->metadata_state, 1, __ATOMIC_RELEASE);
            }
        }
    }
    /* Phase 2: interleave shard loading (once metadata is ready) with .o/.a parsing. */
    InputSlab slab = {0};
    int batch_size = overlap->use_slab ? 8 : 1;
    bool shards_done = !header || header->n_syms == 0;
    for (;;) {
        int metadata_state = __atomic_load_n(&overlap->metadata_state, __ATOMIC_ACQUIRE);
        if (metadata_state == 1 && !shards_done) {
            int shard_index = __atomic_fetch_add(&overlap->next_shard_index, 1, __ATOMIC_RELAXED);
            if (shard_index < LDSYM_SHARDS) {
                size_t shard_capacity = (size_t)header->shard_cap[shard_index];
                size_t shard_count = (size_t)header->shard_count[shard_index];
                if (shard_capacity && shard_count) {
                    LdsymShard *shard = &g_ldsym_shards[shard_index];
                    free(shard->slots);
                    shard->slots = ld_need(calloc(shard_capacity, sizeof(LocalDylibSym)));
                    shard->cap = shard_capacity;
                    shard->count = shard_count;
                    size_t slot_mask = shard_capacity - 1;
                    size_t sym_begin = (size_t)header->shard_off[shard_index];
                    size_t sym_end = (size_t)header->shard_off[shard_index + 1];
                    for (size_t sym_index = sym_begin; sym_index < sym_end; sym_index++) {
                        const RtbcSym *cached_sym = &overlap->cached_syms[sym_index];
                        size_t slot_pos = (size_t)cached_sym->hash & slot_mask;
                        while (shard->slots[slot_pos].name) slot_pos = (slot_pos + 1) & slot_mask;
                        shard->slots[slot_pos] = (LocalDylibSym){
                            overlap->string_table + cached_sym->name_off,
                            cached_sym->hash, cached_sym->len, cached_sym->dylib_table_idx
                        };
                    }
                }
                continue;
            }
            shards_done = true;
        }
        int batch_start = __atomic_fetch_add(&overlap->next_object_index, batch_size, __ATOMIC_RELAXED);
        if (batch_start < overlap->object_count) {
            int batch_end = batch_start + batch_size;
            if (batch_end > overlap->object_count) batch_end = overlap->object_count;
            for (int k = batch_start; k < batch_end; k++) {
                int input_idx = overlap->object_indices[k];
                const char *path = overlap->inputs[input_idx].path;
                if (path_ends_in(path, ".xcframework"))
                    parse_xcframework(&overlap->parsed[input_idx], path);
                else {
                    bool is_object = path_ends_in(path, ".o");
                    ObjectSource *source = is_object && overlap->cache ? overlap->cache->sources + input_idx : NULL;
                    parse_one_input(&overlap->parsed[input_idx], path,
                                    is_object && overlap->use_slab ? &slab : NULL,
                                    source ? overlap->cache : NULL, source);
                }
            }
            continue;
        }
        if (metadata_state == -1 || (metadata_state == 1 && shards_done)) break;
        /* Only happens if all parse items are gone while the last stat loads metadata. */
        sched_yield();
    }
}

static bool rtbc_try_load(const char *path, int threads) {
    const RtbcHeader *header = NULL;
    const RtbcFile *cached_files = NULL;
    const RtbcDylib *cached_dylibs = NULL;
    const RtbcSeen *cached_seen = NULL;
    const RtbcSym *cached_syms = NULL;
    const char *string_table = NULL;
    if (!rtbc_map_cache(path, &header, &cached_files, &cached_dylibs, &cached_seen, &cached_syms, &string_table))
        return false;
    if (header->n_files > 0) {
        RtbcStatCtx stat_ctx = { cached_files, string_table, header->n_files, 0, 0 };
        int stat_threads = (threads > 1 && header->n_files > 4)
            ? (header->n_files < (uint32_t)threads ? (int)header->n_files : threads)
            : 1;
        pool_run(stat_threads, rtbc_stat_worker, &stat_ctx);
        if (stat_ctx.bad) return false;
    }
    rtbc_load_metadata(header, cached_dylibs, cached_seen, string_table);
    if (header->n_syms > 0) {
        RtbcLoadCtx lctx = { header, cached_syms, string_table, 0 };
        int nt = threads > 1 ? (threads < LDSYM_SHARDS ? threads : LDSYM_SHARDS) : 1;
        pool_run(nt, rtbc_load_shard_worker, &lctx);
    }
    return true;
}

static void rtbc_save(const char *path, const char *const *paths, size_t n_paths) {
    /* Collect unique stat'd files (top-level + reexports). */
    RtbcFile *rfiles = ld_need(malloc((n_paths ? n_paths : 1) * sizeof(*rfiles)));
    size_t nf = 0;
    char *strtab = NULL;
    size_t st_len = 0, st_cap = 0;
    #define RTBC_ADD_STR(s_, out_off_) do { \
        size_t sl__ = strlen(s_) + 1; \
        if (st_len + sl__ > st_cap) { \
            st_cap = st_cap ? st_cap * 2 : 65536; \
            while (st_cap < st_len + sl__) st_cap *= 2; \
            strtab = ld_need(realloc(strtab, st_cap)); \
        } \
        (out_off_) = st_len; \
        memcpy(strtab + st_len, (s_), sl__); \
        st_len += sl__; \
    } while (0)
    for (size_t i = 0; i < n_paths; i++) {
        if (!paths[i] || !paths[i][0]) continue;
        struct stat st;
        if (stat(paths[i], &st) != 0) continue;
        uint64_t po = 0;
        RTBC_ADD_STR(paths[i], po);
        rfiles[nf] = (RtbcFile){ po, (uint64_t)st.st_dev, (uint64_t)st.st_ino, (uint64_t)st.st_size,
                                 (int64_t)st.st_mtimespec.tv_sec, (int64_t)st.st_mtimespec.tv_nsec };
        nf++;
    }
    RtbcDylib *rdylibs = ld_need(malloc((g_ndylibs ? (size_t)g_ndylibs : 1) * sizeof(*rdylibs)));
    for (int i = 0; i < g_ndylibs; i++) {
        const DylibEntry *d = &g_dylibs[i];
        uint64_t no = 0;
        RTBC_ADD_STR(d->install_name, no);
        rdylibs[i] = (RtbcDylib){ no, d->current_version, d->compat_version, d->order, d->use,
                                  d->named ? 1 : 0, d->known ? 1 : 0, d->read ? 1 : 0, 0 };
    }
    size_t n_seen = 0;
    for (size_t i = 0; i < g_seen_id_cap; i++)
        if (g_seen_ids[i].inode || g_seen_ids[i].device) n_seen++;
    RtbcSeen *rseen = ld_need(malloc((n_seen ? n_seen : 1) * sizeof(*rseen)));
    size_t sp = 0;
    for (size_t i = 0; i < g_seen_id_cap; i++) {
        if (g_seen_ids[i].inode || g_seen_ids[i].device)
            rseen[sp++] = (RtbcSeen){ (uint64_t)g_seen_ids[i].device, (uint64_t)g_seen_ids[i].inode };
    }
    RtbcHeader hdr = {0};
    memcpy(hdr.magic, "RTBC", 4);
    hdr.version = 1;
    hdr.n_files = (uint32_t)nf;
    hdr.n_dylibs = (uint32_t)g_ndylibs;
    hdr.n_seen = (uint32_t)n_seen;
    size_t total_syms = 0;
    for (int s = 0; s < LDSYM_SHARDS; s++) {
        hdr.shard_cap[s] = (uint64_t)g_ldsym_shards[s].cap;
        hdr.shard_count[s] = (uint64_t)g_ldsym_shards[s].count;
        hdr.shard_off[s] = (uint64_t)total_syms;
        total_syms += g_ldsym_shards[s].count;
    }
    hdr.shard_off[LDSYM_SHARDS] = (uint64_t)total_syms;
    hdr.n_syms = (uint32_t)total_syms;
    RtbcSym *rsyms = ld_need(malloc((total_syms ? total_syms : 1) * sizeof(*rsyms)));
    size_t wp = 0;
    for (int s = 0; s < LDSYM_SHARDS; s++) {
        const LdsymShard *sh = &g_ldsym_shards[s];
        for (size_t i = 0; i < sh->cap; i++) {
            const LocalDylibSym *e = &sh->slots[i];
            if (!e->name) continue;
            uint64_t no = 0;
            size_t sl = (size_t)e->len + 1;
            if (st_len + sl > st_cap) {
                st_cap = st_cap ? st_cap * 2 : 65536;
                while (st_cap < st_len + sl) st_cap *= 2;
                strtab = ld_need(realloc(strtab, st_cap));
            }
            no = st_len;
            memcpy(strtab + st_len, e->name, e->len);
            strtab[st_len + e->len] = 0;
            st_len += sl;
            rsyms[wp++] = (RtbcSym){ no, e->hash, e->len, e->dylib_table_idx };
        }
    }
    #undef RTBC_ADD_STR
    hdr.strtab_sz = (uint64_t)st_len;
    hdr.total_sz = sizeof(hdr) + nf * sizeof(RtbcFile) + (size_t)g_ndylibs * sizeof(RtbcDylib) +
                   n_seen * sizeof(RtbcSeen) + total_syms * sizeof(RtbcSym) + st_len;
    char tmp_path[4096];
    int tn = snprintf(tmp_path, sizeof(tmp_path), "%s.tmp.%d", path, (int)getpid());
    if (tn > 0 && (size_t)tn < sizeof(tmp_path)) {
        int fd = open(tmp_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (fd >= 0) {
            bool ok = true;
            const struct { const void *p; size_t n; } parts[] = {
                { &hdr, sizeof(hdr) },
                { rfiles, nf * sizeof(RtbcFile) },
                { rdylibs, (size_t)g_ndylibs * sizeof(RtbcDylib) },
                { rseen, n_seen * sizeof(RtbcSeen) },
                { rsyms, total_syms * sizeof(RtbcSym) },
                { strtab, st_len },
            };
            for (size_t k = 0; k < sizeof(parts) / sizeof(parts[0]) && ok; k++) {
                const uint8_t *p = parts[k].p;
                size_t rem = parts[k].n;
                while (rem > 0) {
                    ssize_t w = write(fd, p, rem > (1u << 26) ? (1u << 26) : rem);
                    if (w <= 0) { ok = false; break; }
                    p += (size_t)w;
                    rem -= (size_t)w;
                }
            }
            if (close(fd) != 0) ok = false;
            if (ok) rename(tmp_path, path);
            else unlink(tmp_path);
        }
    }
    free(rfiles);
    free(rdylibs);
    free(rseen);
    free(rsyms);
    free(strtab);
}

typedef struct {
    uint64_t name_off;
    uint32_t current_version;
    uint32_t compat_version;
    int32_t order_delta;
    uint32_t use;
    uint8_t named;
    uint8_t known;
    uint8_t read;
    uint8_t order_changed;
} RtbaModDylib;

typedef struct {
    uint64_t name_off;
} RtbaRefDylib;

typedef struct {
    RtbcHeader base;
    uint32_t order_delta;
    uint32_t n_mod_dylibs;
    uint32_t n_ref_dylibs;
    uint32_t pad;
} RtbaHeader;

typedef struct {
    const RtbcHeader *hdr;
    const RtbcSym *syms;
    const char *strtab;
    const int *ref_didx;
    int n_ref;
    int d_start;
    int next_shard;
} RtbaLoadCtx;

static void rtba_load_shard_worker(int tid, int nthreads, void *ctx) {
    (void)tid; (void)nthreads;
    RtbaLoadCtx *lc = (RtbaLoadCtx *)ctx;
    for (;;) {
        int s = __atomic_fetch_add(&lc->next_shard, 1, __ATOMIC_RELAXED);
        if (s >= LDSYM_SHARDS) break;
        size_t a = (size_t)lc->hdr->shard_off[s];
        size_t b = (size_t)lc->hdr->shard_off[s + 1];
        if (a == b) continue;
        LdsymShard *sh = &g_ldsym_shards[s];
        ldsym_shard_reserve(sh, b - a);
        for (size_t i = a; i < b; i++) {
            const RtbcSym *rs = &lc->syms[i];
            int didx = rs->dylib_table_idx >= 0
                           ? lc->d_start + rs->dylib_table_idx
                           : lc->ref_didx[-(rs->dylib_table_idx + 1)];
            ldsym_shard_insert(sh, lc->strtab + rs->name_off, rs->len, rs->hash, didx, true);
        }
    }
}

static bool rtba_try_load(const char *path, int *next_order, int threads) {
    size_t len = 0;
    const uint8_t *buf = mmap_file_ro(path, &len);
    if (!buf || len < sizeof(RtbaHeader)) return false;
    const RtbaHeader *ah = (const RtbaHeader *)buf;
    const RtbcHeader *hdr = &ah->base;
    if (memcmp(hdr->magic, "RTBA", 4) != 0 || hdr->version != 2 || hdr->total_sz != len) return false;
    size_t off = sizeof(RtbaHeader);
    size_t files_sz = (size_t)hdr->n_files * sizeof(RtbcFile);
    size_t dylibs_sz = (size_t)hdr->n_dylibs * sizeof(RtbcDylib);
    size_t mods_sz = (size_t)ah->n_mod_dylibs * sizeof(RtbaModDylib);
    size_t refs_sz = (size_t)ah->n_ref_dylibs * sizeof(RtbaRefDylib);
    size_t seen_sz = (size_t)hdr->n_seen * sizeof(RtbcSeen);
    size_t syms_sz = (size_t)hdr->n_syms * sizeof(RtbcSym);
    if (off + files_sz + dylibs_sz + mods_sz + refs_sz + seen_sz + syms_sz + hdr->strtab_sz != len) return false;
    const RtbcFile *rfiles = (const RtbcFile *)(buf + off); off += files_sz;
    const RtbcDylib *rdylibs = (const RtbcDylib *)(buf + off); off += dylibs_sz;
    const RtbaModDylib *rmods = (const RtbaModDylib *)(buf + off); off += mods_sz;
    const RtbaRefDylib *rrefs = (const RtbaRefDylib *)(buf + off); off += refs_sz;
    const RtbcSeen *rseen = (const RtbcSeen *)(buf + off); off += seen_sz;
    const RtbcSym *rsyms = (const RtbcSym *)(buf + off); off += syms_sz;
    const char *strtab = (const char *)(buf + off);
    if (hdr->n_files > 0) {
        RtbcStatCtx sctx = { rfiles, strtab, hdr->n_files, 0, 0 };
        int nt = (threads > 1 && hdr->n_files > 4) ? (hdr->n_files < (uint32_t)threads ? (int)hdr->n_files : threads) : 1;
        pool_run(nt, rtbc_stat_worker, &sctx);
        if (sctx.bad) return false;
    }
    int d_start = g_ndylibs;
    /* Ensure no new cached dylib collides with an already-loaded install_name. */
    for (uint32_t i = 0; i < hdr->n_dylibs; i++) {
        const char *iname = strtab + rdylibs[i].name_off;
        for (int j = 0; j < d_start; j++) {
            if (strcmp(g_dylibs[j].install_name, iname) == 0) return false;
        }
    }
    /* Resolve modified and referenced existing dylibs before mutating state. */
    int *mod_didx = ah->n_mod_dylibs ? ld_need(malloc((size_t)ah->n_mod_dylibs * sizeof(int))) : NULL;
    for (uint32_t i = 0; i < ah->n_mod_dylibs; i++) {
        const char *iname = strtab + rmods[i].name_off;
        int found = -1;
        for (int j = 0; j < d_start; j++) {
            if (strcmp(g_dylibs[j].install_name, iname) == 0) { found = j; break; }
        }
        if (found < 0) { free(mod_didx); return false; }
        mod_didx[i] = found;
    }
    int *ref_didx = ah->n_ref_dylibs ? ld_need(malloc((size_t)ah->n_ref_dylibs * sizeof(int))) : NULL;
    for (uint32_t i = 0; i < ah->n_ref_dylibs; i++) {
        const char *iname = strtab + rrefs[i].name_off;
        int found = -1;
        for (int j = 0; j < d_start; j++) {
            if (strcmp(g_dylibs[j].install_name, iname) == 0) { found = j; break; }
        }
        if (found < 0) { free(mod_didx); free(ref_didx); return false; }
        ref_didx[i] = found;
    }
    int base_order = *next_order;
    for (uint32_t i = 0; i < ah->n_mod_dylibs; i++) {
        const RtbaModDylib *rm = &rmods[i];
        DylibEntry *d = &g_dylibs[mod_didx[i]];
        d->current_version = rm->current_version;
        d->compat_version = rm->compat_version;
        if (rm->order_changed) d->order = base_order + rm->order_delta;
        d->use = rm->use;
        d->named = rm->named != 0;
        d->known = rm->known != 0;
        d->read = rm->read != 0;
    }
    free(mod_didx);
    if (hdr->n_dylibs > 0) {
        int need = d_start + (int)hdr->n_dylibs;
        if (need > g_cap_dylibs) {
            g_cap_dylibs = need + 32;
            g_dylibs = ld_need(realloc(g_dylibs, (size_t)g_cap_dylibs * sizeof(DylibEntry)));
        }
        g_ndylibs = need;
        for (uint32_t i = 0; i < hdr->n_dylibs; i++) {
            const RtbcDylib *rd = &rdylibs[i];
            g_dylibs[d_start + (int)i] = (DylibEntry){
                .install_name = arena_strdup(strtab + rd->name_off),
                .current_version = rd->current_version,
                .compat_version = rd->compat_version,
                .order = base_order + rd->order,
                .use = rd->use,
                .named = rd->named != 0,
                .known = rd->known != 0,
                .read = rd->read != 0,
            };
        }
    }
    for (uint32_t i = 0; i < hdr->n_seen; i++) {
        record_seen_id((InputIdentity){ (dev_t)rseen[i].dev, (ino_t)rseen[i].ino });
    }
    if (hdr->n_syms > 0) {
        RtbaLoadCtx lctx = { hdr, rsyms, strtab, ref_didx, (int)ah->n_ref_dylibs, d_start, 0 };
        int nt = threads > 1 ? (threads < LDSYM_SHARDS ? threads : LDSYM_SHARDS) : 1;
        pool_run(nt, rtba_load_shard_worker, &lctx);
    }
    free(ref_didx);
    *next_order = base_order + (int)ah->order_delta;
    return true;
}

static void rtba_save(const char *path, const char *const *paths, size_t n_paths,
                      int d_start, const DylibEntry *d_before,
                      int base_order, int order_delta,
                      const InputIdentity *seen_delta, size_t n_seen,
                      const LdsymVec *cap_shards) {
    size_t total_syms = 0;
    int *ref_map = d_start > 0 ? ld_need(malloc((size_t)d_start * sizeof(int))) : NULL;
    for (int i = 0; i < d_start; i++) ref_map[i] = -1;
    int *ref_orig = NULL;
    size_t n_refs = 0, cap_refs = 0;
    for (int s = 0; s < LDSYM_SHARDS; s++) {
        for (size_t i = 0; i < cap_shards[s].n; i++) {
            int didx = cap_shards[s].data[i].dylib_table_idx;
            if (didx < 0) { free(ref_map); free(ref_orig); return; }
            if (didx < d_start && ref_map[didx] < 0) {
                ref_map[didx] = (int)n_refs;
                if (n_refs == cap_refs) {
                    cap_refs = cap_refs ? cap_refs * 2 : 16;
                    ref_orig = ld_need(realloc(ref_orig, cap_refs * sizeof(int)));
                }
                ref_orig[n_refs++] = didx;
            }
        }
        total_syms += cap_shards[s].n;
    }
    RtbcFile *rfiles = ld_need(malloc((n_paths ? n_paths : 1) * sizeof(*rfiles)));
    size_t nf = 0;
    char *strtab = NULL;
    size_t st_len = 0, st_cap = 0;
    #define RTBA_ADD_STR(s_, out_off_) do { \
        size_t sl__ = strlen(s_) + 1; \
        if (st_len + sl__ > st_cap) { \
            st_cap = st_cap ? st_cap * 2 : 65536; \
            while (st_cap < st_len + sl__) st_cap *= 2; \
            strtab = ld_need(realloc(strtab, st_cap)); \
        } \
        (out_off_) = st_len; \
        memcpy(strtab + st_len, (s_), sl__); \
        st_len += sl__; \
    } while (0)
    for (size_t i = 0; i < n_paths; i++) {
        if (!paths[i] || !paths[i][0]) continue;
        struct stat st;
        if (stat(paths[i], &st) != 0) continue;
        uint64_t po = 0;
        RTBA_ADD_STR(paths[i], po);
        rfiles[nf++] = (RtbcFile){ po, (uint64_t)st.st_dev, (uint64_t)st.st_ino, (uint64_t)st.st_size,
                                   (int64_t)st.st_mtimespec.tv_sec, (int64_t)st.st_mtimespec.tv_nsec };
    }
    int n_nd = g_ndylibs - d_start;
    RtbcDylib *rdylibs = ld_need(malloc((n_nd > 0 ? (size_t)n_nd : 1) * sizeof(*rdylibs)));
    for (int i = 0; i < n_nd; i++) {
        const DylibEntry *d = &g_dylibs[d_start + i];
        uint64_t no = 0;
        RTBA_ADD_STR(d->install_name, no);
        rdylibs[i] = (RtbcDylib){ no, d->current_version, d->compat_version, d->order - base_order, d->use,
                                  d->named ? 1 : 0, d->known ? 1 : 0, d->read ? 1 : 0, 0 };
    }
    RtbaModDylib *rmods = NULL;
    size_t n_mods = 0, cap_mods = 0;
    for (int i = 0; i < d_start; i++) {
        const DylibEntry *a = &d_before[i], *b = &g_dylibs[i];
        if (a->current_version == b->current_version &&
            a->compat_version == b->compat_version &&
            a->order == b->order &&
            a->use == b->use &&
            a->named == b->named &&
            a->known == b->known &&
            a->read == b->read) continue;
        if (n_mods == cap_mods) {
            cap_mods = cap_mods ? cap_mods * 2 : 16;
            rmods = ld_need(realloc(rmods, cap_mods * sizeof(*rmods)));
        }
        uint64_t no = 0;
        RTBA_ADD_STR(b->install_name, no);
        rmods[n_mods++] = (RtbaModDylib){
            no, b->current_version, b->compat_version,
            b->order - base_order, b->use,
            b->named ? 1 : 0, b->known ? 1 : 0, b->read ? 1 : 0,
            a->order != b->order ? 1 : 0
        };
    }
    RtbaRefDylib *rrefs = n_refs ? ld_need(malloc(n_refs * sizeof(*rrefs))) : NULL;
    for (size_t i = 0; i < n_refs; i++) {
        uint64_t no = 0;
        RTBA_ADD_STR(g_dylibs[ref_orig[i]].install_name, no);
        rrefs[i] = (RtbaRefDylib){ no };
    }
    free(ref_orig);
    RtbcSeen *rseen = ld_need(malloc((n_seen ? n_seen : 1) * sizeof(*rseen)));
    for (size_t i = 0; i < n_seen; i++)
        rseen[i] = (RtbcSeen){ (uint64_t)seen_delta[i].device, (uint64_t)seen_delta[i].inode };
    RtbaHeader ah = {0};
    memcpy(ah.base.magic, "RTBA", 4);
    ah.base.version = 2;
    ah.base.n_files = (uint32_t)nf;
    ah.base.n_dylibs = (uint32_t)(n_nd > 0 ? n_nd : 0);
    ah.base.n_seen = (uint32_t)n_seen;
    ah.base.n_syms = (uint32_t)total_syms;
    ah.order_delta = (uint32_t)order_delta;
    ah.n_mod_dylibs = (uint32_t)n_mods;
    ah.n_ref_dylibs = (uint32_t)n_refs;
    RtbcSym *rsyms = ld_need(malloc((total_syms ? total_syms : 1) * sizeof(*rsyms)));
    size_t wp = 0;
    for (int s = 0; s < LDSYM_SHARDS; s++) {
        ah.base.shard_off[s] = (uint64_t)wp;
        for (size_t i = 0; i < cap_shards[s].n; i++) {
            const LocalDylibSym *e = &cap_shards[s].data[i];
            size_t sl = (size_t)e->len + 1;
            if (st_len + sl > st_cap) {
                st_cap = st_cap ? st_cap * 2 : 65536;
                while (st_cap < st_len + sl) st_cap *= 2;
                strtab = ld_need(realloc(strtab, st_cap));
            }
            uint64_t no = st_len;
            memcpy(strtab + st_len, e->name, e->len);
            strtab[st_len + e->len] = 0;
            st_len += sl;
            int enc_didx = e->dylib_table_idx >= d_start
                               ? e->dylib_table_idx - d_start
                               : -(ref_map[e->dylib_table_idx] + 1);
            rsyms[wp++] = (RtbcSym){ no, e->hash, e->len, enc_didx };
        }
    }
    ah.base.shard_off[LDSYM_SHARDS] = (uint64_t)wp;
    free(ref_map);
    #undef RTBA_ADD_STR
    ah.base.strtab_sz = (uint64_t)st_len;
    ah.base.total_sz = sizeof(ah) + nf * sizeof(RtbcFile) +
                       (size_t)(n_nd > 0 ? n_nd : 0) * sizeof(RtbcDylib) +
                       n_mods * sizeof(RtbaModDylib) +
                       n_refs * sizeof(RtbaRefDylib) +
                       n_seen * sizeof(RtbcSeen) +
                       total_syms * sizeof(RtbcSym) + st_len;
    char tmp_path[4096];
    int tn = snprintf(tmp_path, sizeof(tmp_path), "%s.tmp.%d", path, (int)getpid());
    if (tn > 0 && (size_t)tn < sizeof(tmp_path)) {
        int fd = open(tmp_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (fd >= 0) {
            bool ok = true;
            const struct { const void *p; size_t n; } parts[] = {
                { &ah, sizeof(ah) },
                { rfiles, nf * sizeof(RtbcFile) },
                { rdylibs, (size_t)(n_nd > 0 ? n_nd : 0) * sizeof(RtbcDylib) },
                { rmods, n_mods * sizeof(RtbaModDylib) },
                { rrefs, n_refs * sizeof(RtbaRefDylib) },
                { rseen, n_seen * sizeof(RtbcSeen) },
                { rsyms, total_syms * sizeof(RtbcSym) },
                { strtab, st_len },
            };
            for (size_t k = 0; k < sizeof(parts) / sizeof(parts[0]) && ok; k++) {
                const uint8_t *p = parts[k].p;
                size_t rem = parts[k].n;
                while (rem > 0) {
                    ssize_t w = write(fd, p, rem > (1u << 26) ? (1u << 26) : rem);
                    if (w <= 0) { ok = false; break; }
                    p += (size_t)w;
                    rem -= (size_t)w;
                }
            }
            if (close(fd) != 0) ok = false;
            if (ok) rename(tmp_path, path);
            else unlink(tmp_path);
        }
    }
    free(rfiles);
    free(rdylibs);
    free(rmods);
    free(rrefs);
    free(rseen);
    free(rsyms);
    free(strtab);
}

/* Reads every file of the command line, in parallel, and enters the libraries. */
static int read_inputs(const LdOptions *o, ObjectCache *cache, int threads, LoadStats *stats) {
    int count = (int)files.count;
    OutputFiles out = {0};
    out.output_exists = input_identity(o->output, &out.output);
    out.map_exists = o->map && input_identity(o->map, &out.map);
    parsed = ld_need(calloc(files.count, sizeof(*parsed)));
    double start = now_ms();
    const char *cdir = rtbc_cache_dir();
    char rtbc_path[4096];
    rtbc_path[0] = 0;
    bool rtbc_hit = false;
    int *non_objs = NULL, *objs = NULL, *lib_idxs = NULL, *ar_idxs = NULL;
    int nnon = 0, nobj = 0, nlib = 0, nar = 0;
    bool fused_ok = (threads > 1 && count > SMALL_INPUT_THRESHOLD) || (cdir != NULL);
    if (fused_ok) {
        non_objs = ld_need(malloc((size_t)count * sizeof(int)));
        objs = ld_need(malloc((size_t)count * sizeof(int)));
        lib_idxs = ld_need(malloc((size_t)count * sizeof(int)));
        ar_idxs = ld_need(malloc((size_t)count * sizeof(int)));
        for (int i = 0; i < count; i++) {
            const char *p = files.data[i].path;
            if (path_ends_in(p, ".o")) objs[nobj++] = i;
            else {
                non_objs[nnon++] = i;
                if (!path_ends_in(p, ".tbd")) ar_idxs[nar++] = i;
                else lib_idxs[nlib++] = i;
            }
        }
    }
    bool objects_parsed = false;
    if (cdir && nlib > 0 && g_ndylibs == 0 && !g_seen_id_cap) {
        uint64_t key = rtbc_compute_key("in", files.data, lib_idxs, (size_t)nlib);
        int path_len = snprintf(rtbc_path, sizeof(rtbc_path), "%s/rtbc-%016llx.bin", cdir, (unsigned long long)key);
        if (path_len > 0 && (size_t)path_len < sizeof(rtbc_path)) {
            if (threads > 1 && nobj >= 16) {
                const RtbcHeader *header = NULL;
                const RtbcFile *cached_files = NULL;
                const RtbcDylib *cached_dylibs = NULL;
                const RtbcSeen *cached_seen = NULL;
                const RtbcSym *cached_syms = NULL;
                const char *string_table = NULL;
                if (rtbc_map_cache(rtbc_path, &header, &cached_files, &cached_dylibs,
                                   &cached_seen, &cached_syms, &string_table)) {
                    int object_input_count = nobj + nar;
                    int *object_input_indices = ld_need(malloc((size_t)(object_input_count ? object_input_count : 1) * sizeof(int)));
                    if (nar) memcpy(object_input_indices, ar_idxs, (size_t)nar * sizeof(int));
                    if (nobj) memcpy(object_input_indices + nar, objs, (size_t)nobj * sizeof(int));
                    TbdCacheOverlapCtx overlap = {
                        .header = header,
                        .cached_files = cached_files,
                        .cached_dylibs = cached_dylibs,
                        .cached_seen = cached_seen,
                        .cached_syms = cached_syms,
                        .string_table = string_table,
                        .next_stat_index = 0,
                        .stats_completed = 0,
                        .metadata_state = header->n_files == 0 ? 1 : 0,
                        .validation_failed = 0,
                        .next_shard_index = 0,
                        .inputs = files.data,
                        .object_indices = object_input_indices,
                        .object_count = object_input_count,
                        .next_object_index = 0,
                        .parsed = parsed,
                        .cache = cache->writable ? cache : NULL,
                        .use_slab = true,
                    };
                    if (header->n_files == 0)
                        rtbc_load_metadata(header, cached_dylibs, cached_seen, string_table);
                    pool_run(threads, rtbc_overlap_worker, &overlap);
                    free(object_input_indices);
                    objects_parsed = true;
                    rtbc_hit = (!overlap.validation_failed && overlap.metadata_state == 1);
                }
            } else {
                rtbc_hit = rtbc_try_load(rtbc_path, threads);
            }
        }
    }
    if (rtbc_hit) {
        /* Skip all cached TBDs/dylibs/reexports; parse .o and .a if not overlapped above. */
        if (!objects_parsed) {
            int object_input_count = nobj + nar;
            int *object_input_indices = ld_need(malloc((size_t)(object_input_count ? object_input_count : 1) * sizeof(int)));
            if (nar) memcpy(object_input_indices, ar_idxs, (size_t)nar * sizeof(int));
            if (nobj) memcpy(object_input_indices + nar, objs, (size_t)nobj * sizeof(int));
            if (object_input_count > 0) {
                FusedParseCtx ctx = { files.data, object_input_indices, object_input_count, parsed, 0, cache->writable ? cache : NULL, NULL, 0, 0, nobj >= 16 };
                pool_run(object_input_count > SMALL_INPUT_THRESHOLD ? threads : 1, fused_parse_worker, &ctx);
            }
            free(object_input_indices);
        }
        free(non_objs); free(objs); free(lib_idxs); free(ar_idxs);
        stats->parse = now_ms() - start;
        for (int i = 0; i < count; ++i) {
            ParsedInput *pi = &parsed[i];
            if (pi->kind == IN_KIND_INVALID && !pi->err_code) continue; /* restored from RTBC */
            int status = check_aliases(o, &out, cache, pi, files.data[i].path);
            if (status) return status;
            if (pi->selected) pi->path = arena_strdup(pi->selected);
            if (pi->kind == IN_KIND_OBJECT) {
                if (files.data[i].use) {
                    fprintf(stderr, "UNSUPPORTED: %s is an object, the option before it is for a library\n", pi->path);
                    return LD_EXIT_UNSUPPORTED;
                }
                stats->section_bytes += pi->total_sec_bytes;
                stats->objects++;
            } else if ((status = enter_library(pi, files.data[i].use, i, threads))) return status;
            record_seen_id(pi->identity);
        }
        return 0;
    }
    if (threads > 1 && count > SMALL_INPUT_THRESHOLD && nnon > 0 && nobj >= 16) {
        /* Wave 1: parse libraries/TBDs first (batch=1) so large TBDs start at t=0. */
        FusedParseCtx lib_wave = { files.data, objects_parsed ? lib_idxs : non_objs, objects_parsed ? nlib : nnon,
                                   parsed, 0, cache->writable ? cache : NULL, NULL, 0, 0, false };
        if (lib_wave.nidxs > 0) pool_run(lib_wave.nidxs < threads ? lib_wave.nidxs : threads, fused_parse_worker, &lib_wave);
        /* Collect depth-1 re-exports and parse them alongside all .o files in Wave 2. */
        char **reexp_batch = NULL;
        size_t nb = 0, cap_b = 0;
        for (int k = 0; k < nnon; k++) {
            ParsedInput *pi = &parsed[non_objs[k]];
            if (pi->err_code || pi->kind != IN_KIND_TBD || !pi->tbd) continue;
            const char *p = pi->selected ? pi->selected : pi->path;
            if (!p) continue;
            char *dir = dylib_parent(p);
            reexp_collect_one(pi->tbd, dir, &reexp_batch, &nb, &cap_b);
            free(dir);
        }
        /* Wave 2: reuse already-parsed .o files on RTBC miss; otherwise parse alongside depth-1 re-exports. */
        FusedParseCtx object_wave = { files.data, objs, objects_parsed ? 0 : nobj, parsed, 0, cache->writable ? cache : NULL, reexp_batch, nb, 0, true };
        if (object_wave.nidxs > 0 || object_wave.nreexp > 0) pool_run(threads, fused_parse_worker, &object_wave);
        /* Handle any depth >= 2 re-exports from newly parsed depth-1 TBDs. */
        if (nb > 0) {
            for (int depth = 1; depth < 8; depth++) {
                char **next_b = NULL;
                size_t nnext = 0, cap_n = 0;
                for (size_t i = 0; i < nb; i++) {
                    uint64_t h = fnv1a_bytes(reexp_batch[i], strlen(reexp_batch[i]));
                    ReexpEntry *e = reexp_cache_find(reexp_batch[i], h);
                    if (e && e->is_tbd && e->status == TBD_OK && e->tbd) {
                        char *dir = dylib_parent(reexp_batch[i]);
                        reexp_collect_one(e->tbd, dir, &next_b, &nnext, &cap_n);
                        free(dir);
                    }
                }
                free(reexp_batch);
                reexp_batch = next_b;
                nb = nnext;
                if (!nb) break;
                ReexpParseCtx rc = { reexp_batch, nb, 0 };
                pool_run(nb < (size_t)threads ? (int)nb : threads, reexp_parse_worker, &rc);
            }
            free(reexp_batch);
        }
        stats->parse = now_ms() - start;
    } else {
        ParseCtx context = {files.data, count, parsed, 0, cache->writable ? cache : NULL};
        pool_run(count > SMALL_INPUT_THRESHOLD ? threads : 1, parse_inputs_worker, &context);
        stats->parse = now_ms() - start;
        reexp_preparse_batch(parsed, (size_t)count, threads);
    }
    if (rtbc_path[0] && nlib > 0) {
        /* Enter only .tbd inputs first so RTBC never captures binary dylibs. */
        bool all_tbd = true;
        for (int k = 0; k < nlib; k++) {
            int i = lib_idxs[k];
            ParsedInput *pi = &parsed[i];
            int status = check_aliases(o, &out, cache, pi, files.data[i].path);
            if (status) { free(non_objs); free(objs); free(lib_idxs); free(ar_idxs); reexp_cache_free(); return status; }
            if (pi->selected) pi->path = arena_strdup(pi->selected);
            if (pi->kind != IN_KIND_TBD) all_tbd = false;
            if ((status = enter_library(pi, files.data[i].use, i, threads))) {
                free(non_objs); free(objs); free(lib_idxs); free(ar_idxs); reexp_cache_free(); return status;
            }
            record_seen_id(pi->identity);
        }
        ldsym_flush(threads);
        if (all_tbd) {
            size_t max_p = (size_t)nlib + g_reexp_count;
            const char **cpaths = ld_need(malloc((max_p ? max_p : 1) * sizeof(*cpaths)));
            size_t np = 0;
            for (int k = 0; k < nlib; k++) {
                const ParsedInput *pi = &parsed[lib_idxs[k]];
                const char *p = pi->selected ? pi->selected : files.data[lib_idxs[k]].path;
                if (p) cpaths[np++] = p;
            }
            for (size_t i = 0; i < g_reexp_cap; i++) {
                if (g_reexp_ht[i].path && g_reexp_ht[i].tried) cpaths[np++] = g_reexp_ht[i].path;
            }
            rtbc_save(rtbc_path, cpaths, np);
            free(cpaths);
        }
        for (int i = 0; i < count; ++i) {
            if (path_ends_in(files.data[i].path, ".tbd")) continue;
            ParsedInput *pi = &parsed[i];
            int status = check_aliases(o, &out, cache, pi, files.data[i].path);
            if (status) { free(non_objs); free(objs); free(lib_idxs); free(ar_idxs); reexp_cache_free(); return status; }
            if (pi->selected) pi->path = arena_strdup(pi->selected);
            if (pi->kind == IN_KIND_OBJECT) {
                if (files.data[i].use) {
                    fprintf(stderr, "UNSUPPORTED: %s is an object, the option before it is for a library\n", pi->path);
                    free(non_objs); free(objs); free(lib_idxs); free(ar_idxs); reexp_cache_free();
                    return LD_EXIT_UNSUPPORTED;
                }
                stats->section_bytes += pi->total_sec_bytes;
                stats->objects++;
            } else if ((status = enter_library(pi, files.data[i].use, i, threads))) {
                free(non_objs); free(objs); free(lib_idxs); free(ar_idxs); reexp_cache_free(); return status;
            }
            record_seen_id(pi->identity);
        }
        ldsym_flush(threads);
    } else {
        for (int i = 0; i < count; ++i) {
            ParsedInput *pi = &parsed[i];
            int status = check_aliases(o, &out, cache, pi, files.data[i].path);
            if (status) { free(non_objs); free(objs); free(lib_idxs); free(ar_idxs); reexp_cache_free(); return status; }
            if (pi->selected) pi->path = arena_strdup(pi->selected);
            if (pi->kind == IN_KIND_OBJECT) {
                if (files.data[i].use) {
                    fprintf(stderr, "UNSUPPORTED: %s is an object, the option before it is for a library\n", pi->path);
                    free(non_objs); free(objs); free(lib_idxs); free(ar_idxs); reexp_cache_free();
                    return LD_EXIT_UNSUPPORTED;
                }
                stats->section_bytes += pi->total_sec_bytes;
                stats->objects++;
            } else if ((status = enter_library(pi, files.data[i].use, i, threads))) {
                free(non_objs); free(objs); free(lib_idxs); free(ar_idxs); reexp_cache_free(); return status;
            }
            record_seen_id(pi->identity);
        }
        ldsym_flush(threads);
    }
    free(non_objs); free(objs); free(lib_idxs); free(ar_idxs);
    reexp_cache_free();
    return 0;
}

static bool load_pending_autolinks(const LdOptions *o, int *next_order, int threads, int *out_status) {
    bool added_archive = false;
    while (g_autolink_qlen > 0) {
        size_t n = g_autolink_qlen;
        AutoLinkReq *batch = ld_need(malloc(n * sizeof(*batch)));
        memcpy(batch, g_autolink_queue, n * sizeof(*batch));
        g_autolink_qlen = 0;

        /* Resolve paths and drop already-loaded (dev, ino) BEFORE opening/parsing TBDs. */
        LdFile *new_files = ld_need(malloc(n * sizeof(*new_files)));
        size_t nnew = 0;
        for (size_t i = 0; i < n; ++i) {
            LdInput in = {.form = batch[i].form, .use = batch[i].use, .name = batch[i].name};
            char *path = ld_find_one(o, &in);
            if (!path) continue;
            struct stat st;
            if (stat(path, &st) == 0 && (st.st_ino || st.st_dev) &&
                has_seen_id((InputIdentity){st.st_dev, st.st_ino})) {
                free(path);
                continue;
            }
            new_files[nnew++] = (LdFile){ path, batch[i].use };
        }
        free(batch);
        if (!nnew) {
            free(new_files);
            continue;
        }

        const char *cdir = rtbc_cache_dir();
        bool cacheable = (cdir != NULL);
        size_t n_tbd = 0, n_ar = 0;
        if (cacheable) {
            for (size_t i = 0; i < nnew; ++i) {
                if (path_ends_in(new_files[i].path, ".tbd")) n_tbd++;
                else if (path_ends_in(new_files[i].path, ".a")) n_ar++;
                else { cacheable = false; break; }
            }
            if (!n_tbd) cacheable = false;
        }
        char rtba_path[4096];
        rtba_path[0] = 0;
        if (cacheable) {
            LdFile *tbd_files = ld_need(malloc(n_tbd * sizeof(*tbd_files)));
            LdFile *ar_files = n_ar ? ld_need(malloc(n_ar * sizeof(*ar_files))) : NULL;
            size_t ti = 0, ai = 0;
            for (size_t i = 0; i < nnew; ++i) {
                if (path_ends_in(new_files[i].path, ".tbd")) tbd_files[ti++] = new_files[i];
                else ar_files[ai++] = new_files[i];
            }
            uint64_t key = rtbc_compute_key("al", tbd_files, NULL, n_tbd);
            int pn = snprintf(rtba_path, sizeof(rtba_path), "%s/rtba-%016llx.bin", cdir, (unsigned long long)key);
            bool hit = (pn > 0 && (size_t)pn < sizeof(rtba_path) && rtba_try_load(rtba_path, next_order, threads));
            if (hit) {
                for (size_t i = 0; i < n_tbd; ++i) free((char *)tbd_files[i].path);
                free(tbd_files);
                if (n_ar > 0) {
                    ParsedInput *apis = ld_need(calloc(n_ar, sizeof(*apis)));
                    InputSlab slab = {0};
                    for (size_t i = 0; i < n_ar; ++i)
                        parse_one_input(&apis[i], ar_files[i].path, &slab, NULL, NULL);
                    for (size_t i = 0; i < n_ar; ++i) {
                        char *path = (char *)ar_files[i].path;
                        ParsedInput *pi = &apis[i];
                        if (pi->err_code) { release_parsed_object(pi); free(path); continue; }
                        if (pi->identity.inode || pi->identity.device) {
                            if (has_seen_id(pi->identity)) { release_parsed_object(pi); free(path); continue; }
                            record_seen_id(pi->identity);
                        }
                        pi->path = pi->selected ? arena_strdup(pi->selected) : arena_strdup(path);
                        free(path);
                        if (pi->kind == IN_KIND_OBJECT) continue;
                        if (pi->kind == IN_KIND_ARCHIVE) added_archive = true;
                        int st = enter_library(pi, ar_files[i].use, (*next_order)++, threads);
                        if (st) {
                            for (size_t k = i + 1; k < n_ar; ++k) {
                                release_parsed_object(&apis[k]);
                                free((char *)ar_files[k].path);
                            }
                            free(apis); free(ar_files); free(new_files);
                            *out_status = st;
                            return false;
                        }
                    }
                    free(apis);
                    free(ar_files);
                }
                free(new_files);
                continue;
            }
            /* Reorder so all .tbd inputs enter and save RTBA before any .a archives. */
            for (size_t i = 0; i < n_tbd; ++i) new_files[i] = tbd_files[i];
            for (size_t i = 0; i < n_ar; ++i) new_files[n_tbd + i] = ar_files[i];
            free(tbd_files);
            free(ar_files);
        }

        int d_start = g_ndylibs;
        int base_order = *next_order;
        DylibEntry *d_before = NULL;
        InputIdentity *seen_delta = NULL;
        size_t n_seen_delta = 0;
        LdsymVec *cap_shards = NULL;
        if (rtba_path[0]) {
            if (d_start > 0) {
                d_before = ld_need(malloc((size_t)d_start * sizeof(*d_before)));
                memcpy(d_before, g_dylibs, (size_t)d_start * sizeof(*d_before));
            }
            seen_delta = ld_need(malloc(n_tbd * sizeof(*seen_delta)));
            cap_shards = ld_need(calloc(LDSYM_SHARDS, sizeof(*cap_shards)));
        }

        ParsedInput *pis = ld_need(calloc(nnew, sizeof(*pis)));
        if (nnew > 1 && threads > 1) {
            ParseCtx pc = { new_files, (int)nnew, pis, 0, NULL };
            int pt = (int)nnew < threads ? (int)nnew : threads;
            pool_run(pt, parse_inputs_worker, &pc);
        } else {
            InputSlab slab = {0};
            for (size_t i = 0; i < nnew; ++i) {
                if (path_ends_in(new_files[i].path, ".xcframework"))
                    parse_xcframework(&pis[i], new_files[i].path);
                else
                    parse_one_input(&pis[i], new_files[i].path, &slab, NULL, NULL);
            }
        }

        reexp_preparse_batch(pis, nnew, threads);
        const char **cpaths = NULL;
        size_t np_cpaths = 0;
        if (rtba_path[0]) {
            size_t max_p = n_tbd + g_reexp_count;
            cpaths = ld_need(malloc((max_p ? max_p : 1) * sizeof(*cpaths)));
        }
        bool save_ok = rtba_path[0] != 0;
        size_t tbd_end = rtba_path[0] ? n_tbd : nnew;
        for (size_t i = 0; i < tbd_end; ++i) {
            char *path = (char *)new_files[i].path;
            ParsedInput *pi = &pis[i];
            if (pi->err_code) {
                release_parsed_object(pi);
                free(path);
                continue;
            }
            if (pi->identity.inode || pi->identity.device) {
                if (has_seen_id(pi->identity)) {
                    release_parsed_object(pi);
                    free(path);
                    continue;
                }
                record_seen_id(pi->identity);
                if (seen_delta) seen_delta[n_seen_delta++] = pi->identity;
            }
            if (pi->selected) pi->path = arena_strdup(pi->selected);
            else pi->path = arena_strdup(path);
            if (cpaths && pi->kind == IN_KIND_TBD && pi->path) cpaths[np_cpaths++] = pi->path;
            if (pi->kind != IN_KIND_TBD) save_ok = false;
            free(path);
            if (pi->kind == IN_KIND_OBJECT) continue;
            if (pi->kind == IN_KIND_ARCHIVE) added_archive = true;
            int st = enter_library(pi, new_files[i].use, (*next_order)++, threads);
            if (st) {
                for (size_t k = i + 1; k < nnew; ++k) {
                    release_parsed_object(&pis[k]);
                    free((char *)new_files[k].path);
                }
                free(d_before); free(seen_delta); free(cpaths);
                if (cap_shards) {
                    for (int s = 0; s < LDSYM_SHARDS; s++) free(cap_shards[s].data);
                    free(cap_shards);
                }
                reexp_cache_free();
                free(pis);
                free(new_files);
                *out_status = st;
                return false;
            }
        }
        if (cap_shards) g_al_cap_shards = cap_shards;
        ldsym_flush(threads);
        g_al_cap_shards = NULL;
        if (save_ok && g_ndylibs >= d_start) {
            for (size_t i = 0; i < g_reexp_cap; i++) {
                if (g_reexp_ht[i].path && g_reexp_ht[i].tried) cpaths[np_cpaths++] = g_reexp_ht[i].path;
            }
            rtba_save(rtba_path, cpaths, np_cpaths, d_start, d_before, base_order, *next_order - base_order,
                      seen_delta, n_seen_delta, cap_shards);
        }
        free(d_before); free(seen_delta); free(cpaths);
        if (cap_shards) {
            for (int s = 0; s < LDSYM_SHARDS; s++) free(cap_shards[s].data);
            free(cap_shards);
        }
        for (size_t i = tbd_end; i < nnew; ++i) {
            char *path = (char *)new_files[i].path;
            ParsedInput *pi = &pis[i];
            if (pi->err_code) {
                release_parsed_object(pi);
                free(path);
                continue;
            }
            if (pi->identity.inode || pi->identity.device) {
                if (has_seen_id(pi->identity)) {
                    release_parsed_object(pi);
                    free(path);
                    continue;
                }
                record_seen_id(pi->identity);
            }
            pi->path = pi->selected ? arena_strdup(pi->selected) : arena_strdup(path);
            free(path);
            if (pi->kind == IN_KIND_OBJECT) continue;
            if (pi->kind == IN_KIND_ARCHIVE) added_archive = true;
            int st = enter_library(pi, new_files[i].use, (*next_order)++, threads);
            if (st) {
                for (size_t k = i + 1; k < nnew; ++k) {
                    release_parsed_object(&pis[k]);
                    free((char *)new_files[k].path);
                }
                reexp_cache_free();
                free(pis);
                free(new_files);
                *out_status = st;
                return false;
            }
        }
        reexp_cache_free();
        free(pis);
        free(new_files);
    }
    return added_archive;
}

/* Symbols that lists of the command line hide. The single names of a list have to exist, as with -u. */
static void limit_exports(const LdOptions *o) {
    if (!o->exported && !o->unexported && !o->no_exports) return;
    for (int i = 0; i < g_ngsyms; ++i) {
        GSym *g = &g_gsyms[i];
        if (!g->defined || g->is_pext) continue;
        g->is_pext = o->no_exports || (o->exported && !ld_patterns_match(o->exported, g->name)) ||
                     (o->unexported && ld_patterns_match(o->unexported, g->name));
    }
}

/* The symbol that the place in a section belongs to, for messages. */
static const char *enclosing_symbol(const InObj *obj, int section, uint64_t offset) {
    const char *name = NULL;
    uint64_t best = 0;
    for (uint32_t i = 0; i < obj->nsyms; ++i) {
        const struct nlist_64 *nl = &obj->syms[i];
        if (ld_sym_section(nl) != section) continue;
        uint64_t at = nl->n_value - obj->secs[section].orig_addr;
        const char *text = obj->strtab + nl->n_un.n_strx;
        if (at > offset || (name && at < best) || ld_map_temporary(text)) continue;
        name = text;
        best = at;
    }
    return name;
}

/* All of them at once and in the words of the platform linker, which build systems read. */
static void report_undefined(const int *symbols, int count) {
    enum { SHOWN = 4 };
    int *rank LD_CLEANUP(ld_free_ptr) = ld_need(calloc((size_t)g_ngsyms, sizeof(int)));
    struct { const InObj *obj; const char *from; } (*uses)[SHOWN] = ld_need(calloc((size_t)count, sizeof(*uses)));
    int *found = ld_need(calloc((size_t)count, sizeof(int)));
    for (int i = 0; i < count; ++i) rank[symbols[i]] = i + 1;
    for (int oi = 0; oi < g_nobjs; ++oi) {
        const InObj *obj = &g_objs[oi];
        for (int si = 0; si < obj->nsecs; ++si) {
            const InSec *sec = &obj->secs[si];
            if (sec->out_sec_idx < 0 || !sec->nreloc) continue;
            const struct relocation_info *r = sec->rels;
            for (uint32_t i = 0; i < sec->nreloc; ++i) {
                if (r[i].r_type == ARM64_RELOC_ADDEND || !r[i].r_extern) continue;
                int gi = obj->sym_to_gsym[r[i].r_symbolnum], at = gi < 0 ? 0 : rank[gi];
                if (!at--) continue;
                int n = found[at] < SHOWN ? found[at] : SHOWN;
                if (found[at] > SHOWN) continue;
                const char *from = enclosing_symbol(obj, si, (uint32_t)r[i].r_address);
                int k = 0;
                while (k < n && (uses[at][k].obj != obj || uses[at][k].from != from)) ++k;
                if (k < n) continue;
                if (n < SHOWN) uses[at][n].obj = obj, uses[at][n].from = from;
                ++found[at];
            }
        }
    }
    fputs("Undefined symbols for architecture arm64:\n", stderr);
    for (int i = 0; i < count; ++i) {
        fprintf(stderr, "  \"%s\", referenced from:\n", g_gsyms[symbols[i]].name);
        for (int k = 0; k < found[i] && k < SHOWN; ++k)
            fprintf(stderr, uses[i][k].from ? "      %s in %s\n" : "      %s%s\n",
                    uses[i][k].from ? uses[i][k].from : "", uses[i][k].obj->name);
        if (found[i] > SHOWN) fputs("      ...\n", stderr);
    }
    if (libraries_asked)
        fputs("rapid-ld: note: libraries that only objects ask for are not looked up yet, name them with -l or -framework\n", stderr);
    fputs("rapid-ld: symbol(s) not found for architecture arm64\n", stderr);
    free(uses);
    free(found);
}

/* A library of the command line is loaded even if no symbol of it is used: its initial code may matter, and so may
 * the types and conformances that it registers. One that an object asks for, or that another library brings along, is
 * only loaded if it is used. */
static bool dylib_loaded(const DylibEntry *d) {
    if (d->has_strong || d->has_weak || (d->use & (LD_USE_NEEDED | LD_USE_REEXPORT | LD_USE_UPWARD))) return true;
    return d->named && !options.dead_strip_dylibs;
}

/* Those of the command line in its order, then the others in the order in which they came. */
static int by_load_order(const void *a, const void *b) {
    int x = *(const int *)a, y = *(const int *)b;
    const DylibEntry *p = &g_dylibs[x], *q = &g_dylibs[y];
    if (p->named != q->named) return p->named ? -1 : 1;
    if (p->order != q->order) return p->order < q->order ? -1 : 1;
    return (x > y) - (x < y);
}

int main(int argc, char **argv) {
    if (atexit(ld_cleanup) != 0) return LD_EXIT_USAGE;
    double t_start = now_ms();
    if (argc < 2) {
        usage();
        return LD_EXIT_USAGE;
    }
    int status = ld_options_read(&options, argc, argv);
    if (status) return status;
    if (!options.inputs.count) {
        usage();
        return LD_EXIT_USAGE;
    }
    const char *const out_path = options.output, *const map_path = options.map;
    const char *const entry_sym = options.entry, *install_name = options.install_name;
    const bool is_dylib = options.dylib, dead_strip = options.dead_strip;
    const bool no_uuid = options.no_uuid, content_uuid = options.content_uuid;
    for (size_t i = 0; i < options.required.count; ++i) ld_add_string(&required, options.required.data[i]);
    if (options.exported) ld_patterns_names(options.exported, &required);
    const int nrequired = (int)required.count;

    g_base_vm = is_dylib ? 0ULL : EXEC_BASE_VM;

    int max_threads = options.threads > 0 ? options.threads : detect_perf_cpus();
    if (max_threads > MAX_THREADS) max_threads = MAX_THREADS;

    double t0 = now_ms();
    if (options.symmap && !load_symmap(options.symmap, &symmap)) {
        fprintf(stderr, "rapid-ld: failed to load symmap %s\n", options.symmap);
        return LD_EXIT_USAGE;
    }
    double t_symmap = now_ms() - t0;

    t0 = now_ms();
    if (!outputs_apart(&options)) return LD_EXIT_USAGE;
    if (!ld_find_inputs(&options, &files)) return LD_EXIT_FAILED;
    if (files.count > INT32_MAX) return LD_EXIT_USAGE;
    const int ninputs = (int)files.count;
    ObjectCache cache LD_CLEANUP(object_cache_free) = {0};
    if (options.object_cache) {
        object_cache_open(&cache, options.object_cache, files.count);
        if (!cache.writable)
            ld_warn(&options, "ignoring %s, which is not a private object cache", options.object_cache);
    }
    LoadStats load = {0};
    if ((status = read_inputs(&options, &cache, max_threads, &load))) {
        pool_shutdown();
        return status;
    }
    uint64_t total_sec_bytes = load.section_bytes;
    const int n_parsed_objs = load.objects;
    double t_in_parse = load.parse, t_in_merge = 0, t_in_scatter = 0, t_in_shard = 0, t_in_fin = 0;
    double t_in_tmp = t0 + t_in_parse;

    int work_threads = 1;
    size_t total_esyms = 0;
    for (int i = 0; i < ninputs; ++i) {
        ParsedInput *pi = &parsed[i];
        if (pi->kind != IN_KIND_OBJECT) continue;
        pi->obj_idx = g_nobjs++;
        total_esyms += pi->nesyms;
    }
    if (total_esyms > INT32_MAX - 1024 || n_parsed_objs > INT32_MAX - 64) {
        g_nobjs = 0;
        fprintf(stderr, "rapid-ld: too many input objects or symbols\n");
        return 2;
    }
    /* Select the merge algorithm by workload, independently of -j. Many
     * tiny objects can contain more symbols than a large data section. */
    bool sharded = total_esyms >= 4096 || n_parsed_objs >= 512 ||
                   (n_parsed_objs > SMALL_INPUT_THRESHOLD && total_sec_bytes > SMALL_BYTES_THRESHOLD);
    if (sharded) work_threads = max_threads;
    if (n_parsed_objs) {
        g_cap_objs = n_parsed_objs + 16;
        g_objs = ld_need(calloc((size_t)g_cap_objs, sizeof(*g_objs)));
    }
    if (!sharded) {
        SectionCacheEntry cache[SECTION_CACHE_SIZE] = {0};
        for (int i = 0; i < ninputs; ++i) {
            ParsedInput *pi = &parsed[i];
            if (pi->kind == IN_KIND_OBJECT && !merge_input_ordered(pi, pi->obj_idx, cache))
                return EXIT_UNSUPPORTED;
        }
        t_in_merge = now_ms() - t_in_tmp;
    } else {
        ShardBuildCtx sctx = {.parsed = parsed, .ninputs = ninputs, .nthreads = work_threads};
        sctx.workers = ld_need(calloc((size_t)work_threads, sizeof(*sctx.workers)));
        t_in_merge = now_ms() - t_in_tmp;
        t_in_tmp = now_ms();
        pool_run(work_threads, shard_scatter_worker, &sctx);
        t_in_scatter = now_ms() - t_in_tmp;
        t_in_tmp = now_ms();
        pool_run(work_threads, shard_merge_worker, &sctx);
        if (sctx.section_limit) {
            free_shard_build(&sctx);
            return EXIT_UNSUPPORTED;
        }
        int total_gs = 0;
        for (int s = 0; s < GSYM_SHARDS; ++s) {
            sctx.base[s] = total_gs;
            total_gs += (int)g_gsym_shards[s].count;
        }
        g_cap_gsyms = total_gs + 128;
        g_gsyms = ld_need(malloc((size_t)g_cap_gsyms * sizeof(*g_gsyms)));
        g_ngsyms = total_gs;
        sctx.next_shard = 0;
        t_in_shard = now_ms() - t_in_tmp;
        t_in_tmp = now_ms();
        pool_run(work_threads, shard_finalize_worker, &sctx);
        free_shard_build(&sctx);
        t_in_fin = now_ms() - t_in_tmp;
    }
    ld_free_parsed();
    double t_input = now_ms() - t0;

    t0 = now_ms();
    int autolink_order = ninputs;
    for (ArInput *a = g_archives; a; a = a->next) force_load_archive(a, options.objc_load, max_threads);
    double t_fl = now_ms() - t0;
    if (g_ar_status) return g_ar_status;
    if (g_archives && !is_dylib) {
        int gi = get_or_add_gsym(entry_sym);
        g_gsyms[gi].is_ext = g_gsyms[gi].is_strong_ref = true;
    }
    for (int k = 0; k < nrequired; ++k) {
        int gi = get_or_add_gsym(required.data[k]);
        g_gsyms[gi].is_ext = g_gsyms[gi].is_strong_ref = true;
    }
    double t_pa0 = now_ms();
    pull_archives(is_dylib ? NULL : entry_sym, &required, &symmap);
    double t_pa = now_ms() - t_pa0;
    if (g_ar_status) return g_ar_status;
    double t_al0 = now_ms();
    for (int iter = 0; iter < 8 && g_autolink_qlen > 0; ++iter) {
        int al_status = 0;
        bool added_ar = load_pending_autolinks(&options, &autolink_order, max_threads, &al_status);
        if (al_status) return al_status;
        if (!added_ar) break;
        pull_archives(is_dylib ? NULL : entry_sym, &required, &symmap);
        if (g_ar_status) return g_ar_status;
    }
    double t_al = now_ms() - t_al0;
    if (options.stats)
        fprintf(stderr, "  extract_detail: force_load=%.2fms pull=%.2fms autolink=%.2fms ldsym=%zu/%zu\n",
                t_fl, t_pa, t_al, ldsym_total_count(), ldsym_total_cap());
    for (int k = 0; k < nrequired; ++k) {
        int gi = find_gsym(required.data[k]);
        if (gi < 0 || !g_gsyms[gi].defined) {
            fprintf(stderr, "Undefined symbols for architecture arm64:\n  \"%s\", referenced from:\n"
                            "      the command line (-u or an export list)\n", required.data[k]);
            return 1;
        }
    }
    double t_pull = now_ms() - t0;
    limit_exports(&options);
    unw_collect_all(work_threads);
    if (dead_strip && !ld_strip(is_dylib ? NULL : entry_sym, is_dylib || options.export_dynamic || options.exported,
                                &required, map_path != NULL)) {
        fprintf(stderr, "rapid-ld: cannot compute live input atoms\n");
        return 2;
    }
    if (dead_strip) ld_drop_dirty();
    /* Stripped duplicates do no harm. Report the first live one by name, since
     * table order depends on how the merge was split. */
    const GSym *dup = NULL;
    for (int i = 0; i < g_ngsyms; ++i) {
        const GSym *g = &g_gsyms[i];
        if (g->defined && g->dup_obj >= 0 && (!dup || strcmp(g->name, dup->name) < 0)) dup = g;
    }
    if (dup) {
        fprintf(stderr, "duplicate symbol '%s' in:\n    %s\n    %s\n",
                dup->name, g_objs[dup->obj_idx].name, g_objs[dup->dup_obj].name);
        return 1;
    }
    {
        /* Canonicalize __common offsets by symbol name so layout is 100% identical across -j counts */
        int ncom = 0;
        for (int i = 0; i < g_ngsyms; i++) if (g_gsyms[i].defined && g_gsyms[i].is_common) ncom++;
        if (ncom > 0) {
            int cs = get_out_sec("__DATA", "__common", S_ZEROFILL, 3);
            int *com_gis = ld_need(malloc((size_t)ncom * sizeof(int)));
            int cp = 0;
            for (int i = 0; i < g_ngsyms; i++) if (g_gsyms[i].defined && g_gsyms[i].is_common) com_gis[cp++] = i;
            qsort(com_gis, (size_t)ncom, sizeof(int), cmp_gsym_idx_by_name);
            for (int k = 0; k < ncom; k++) {
                GSym *cg = &g_gsyms[com_gis[k]];
                cg->common_out_sec = cs;
                uint32_t align = cg->common_align ? cg->common_align : 3;
                if (g_osecs[cs].align_p2 < align) g_osecs[cs].align_p2 = align;
                cg->common_out_off = osec_reserve(&g_osecs[cs], (size_t)cg->common_size, align);
            }
            free(com_gis);
        }
    }
    /* A single input archive can supply most of the final link. Size the
     * remaining work from its selected members, excluding virtual bytes. */
    if (g_archives && max_threads > 1) {
        total_sec_bytes = 0;
        for (int i = 0; i < g_nosecs; ++i)
            if (!g_osecs[i].is_zerofill) total_sec_bytes += g_osecs[i].size;
    }
    if (g_nobjs > 1 && (total_sec_bytes > SMALL_BYTES_THRESHOLD ||
                        g_ngsyms >= 32768 || g_nobjs >= 16384))
        work_threads = max_threads < g_nobjs ? max_threads : g_nobjs;
    double t_ar = now_ms() - t0;

    /* 2. Symbol Resolution */
    t0 = now_ms();
    {
        const char *hdr_syms[2] = {
            "___dso_handle",
            is_dylib ? "__mh_dylib_header" : "__mh_execute_header",
        };
        for (int hi = 0; hi < 2; hi++) {
            /* Every program shows its header, whether something asks for it or not. */
            int gi = hi && !is_dylib && !options.no_exports ? get_or_add_gsym(hdr_syms[hi]) : find_gsym(hdr_syms[hi]);
            if (gi >= 0 && !g_gsyms[gi].defined) {
                g_gsyms[gi].defined = true;
                g_gsyms[gi].is_linker_hdr = true;
                g_gsyms[gi].is_ext = true;
                g_gsyms[gi].is_pext = hi == 0 || is_dylib || options.no_exports ||
                    (options.exported && !ld_patterns_match(options.exported, hdr_syms[hi])) ||
                    (options.unexported && ld_patterns_match(options.unexported, hdr_syms[hi]));
            }
        }
    }

    int ngot = 0, nstubs = 0;
    ObjcStub *objc_stubs LD_CLEANUP(ld_free_ptr) = NULL; int n_objc_stubs = 0, cap_objc_stubs = 0;
    int sec_objc_stubs = -1, sec_methname = -1, sec_selrefs = -1;
    int objc_msgsend_gi = -1;

    int sec_stubs = get_out_sec("__TEXT", "__stubs", S_SYMBOL_STUBS | S_ATTR_PURE_INSTRUCTIONS | S_ATTR_SOME_INSTRUCTIONS, 2);
    int sec_got = get_out_sec("__DATA_CONST", "__got", S_NON_LAZY_SYMBOL_POINTERS, 3);
    int entry_gi = -1;
    bool entry_is_external = false;
    if (!is_dylib) {
        entry_gi = find_gsym(entry_sym);
        if (entry_gi < 0 || !g_gsyms[entry_gi].defined) {
            int didx = resolve_ext_dylib(&symmap, entry_sym);
            if (didx >= 0) {
                entry_gi = get_or_add_gsym(entry_sym);
                GSym *eg = &g_gsyms[entry_gi];
                eg->is_ext = true;
                eg->is_strong_ref = true;
                eg->referenced = true;
                eg->dylib_table_idx = didx;
                g_dylibs[didx].has_strong = true;
                eg->stub_slot = nstubs++;
                eg->got_slot = ngot++;
                entry_is_external = true;
            } else {
                fprintf(stderr, "Undefined symbols for architecture arm64:\n  \"%s\", referenced from:\n"
                                "      the entry point of the program\n", entry_sym);
                pool_shutdown();
                return 1;
            }
        }
    }

    int orig_ngsyms = g_ngsyms;
    gsym_flags = ld_need(calloc((size_t)(orig_ngsyms ? orig_ngsyms : 1), 1));
    SymScanCtx ssctx;
    memset(&ssctx, 0, sizeof(ssctx));
    ssctx.gsym_flags = gsym_flags;
    ssctx.err_oi = -1;
    pool_run(work_threads, sym_scan_worker, &ssctx);
    if (ssctx.err_oi >= 0) {
        fprintf(stderr, "%s\n", ssctx.err_msg);
        pool_shutdown();
        return ssctx.err_code;
    }
    unw_mark_personalities(gsym_flags);

    /* Resolve only the referenced symbols. A link with no imports needs
     * neither a full secondary symbol table nor a lookup barrier. */
    int n_flagged = 0;
    bool seg_named[OSEG_COUNT] = {0};
    for (int gi = 0; gi < orig_ngsyms; ++gi) n_flagged += gsym_flags[gi] != 0;
    if (n_flagged) {
        flagged_gis = ld_need(malloc((size_t)n_flagged * sizeof(int)));
        raw_didx = ld_need(malloc((size_t)n_flagged * sizeof(int)));
        int fp = 0;
        for (int gi = 0; gi < orig_ngsyms; ++gi)
            if (gsym_flags[gi]) flagged_gis[fp++] = gi;
        if (n_flagged > 1)
            qsort(flagged_gis, (size_t)n_flagged, sizeof(int), cmp_gsym_idx_by_name);
        RsmLookupCtx rlctx = { &symmap, gsym_flags, raw_didx, flagged_gis, n_flagged, 0 };
        pool_run(n_flagged < 512 ? 1 : work_threads, rsm_lookup_worker, &rlctx);
    }
    int *undefined LD_CLEANUP(ld_free_ptr) = ld_need(malloc((size_t)(n_flagged + 1) * sizeof(int)));
    int n_undefined = 0;
    for (int fi = 0; fi < n_flagged; fi++) {
        int gi = flagged_gis[fi];
        uint8_t fl = gsym_flags[gi];
        if (fl & REF_OBJC_STUB) {
            if (sec_objc_stubs < 0) {
                sec_objc_stubs = get_out_sec("__TEXT", "__objc_stubs",
                    S_ATTR_PURE_INSTRUCTIONS | S_ATTR_SOME_INSTRUCTIONS, 2);
                sec_methname = get_out_sec("__TEXT", "__objc_methname", S_CSTRING_LITERALS, 0);
                sec_selrefs = get_out_sec("__DATA", "__objc_selrefs",
                    S_LITERAL_POINTERS | S_ATTR_NO_DEAD_STRIP, 3);
                int didx = resolve_ext_dylib(&symmap, "_objc_msgSend");
                if (didx < 0) {
                    fprintf(stderr, "rapid-ld: undefined symbol _objc_msgSend (needed for %s)\n", g_gsyms[gi].name);
                    pool_shutdown();
                    return 1;
                }
                objc_msgsend_gi = get_or_add_gsym("_objc_msgSend");
                GSym *mg = &g_gsyms[objc_msgsend_gi];
                mg->is_ext = true;
                mg->is_strong_ref = true;
                mg->referenced = true;
                mg->dylib_table_idx = didx;
                g_dylibs[didx].has_strong = true;
                if (mg->got_slot < 0) mg->got_slot = ngot++;
            }
            GSym *g = &g_gsyms[gi];
            if (!g->is_objc_stub) {
                const char *sel = g->name + 14;
                size_t slen = strlen(sel) + 1;
                size_t mnoff = osec_reserve(&g_osecs[sec_methname], slen, 0);
                size_t sroff = osec_reserve(&g_osecs[sec_selrefs], 8, 3);
                size_t stoff = osec_reserve(&g_osecs[sec_objc_stubs], 20, 2);
                if (n_objc_stubs == cap_objc_stubs) {
                    cap_objc_stubs = cap_objc_stubs ? cap_objc_stubs * 2 : 128;
                    objc_stubs = ld_need(realloc(objc_stubs, (size_t)cap_objc_stubs * sizeof(ObjcStub)));
                }
                int oidx_s = n_objc_stubs++;
                objc_stubs[oidx_s] = (ObjcStub){ gi, stoff, mnoff, sroff, sel, slen };
                g->defined = true;
                g->is_pext = true;
                g->is_objc_stub = true;
                g->objc_stub_idx = oidx_s;
            }
            if ((fl & REF_GOT) && g->got_slot < 0) {
                g->got_slot = ngot++;
                g->is_got_local = true;
            }
            continue;
        }
        GSym *g = &g_gsyms[gi];
        if (!g->defined && (fl & REF_ANY)) {
            /* A strong use in a discarded atom does not upgrade a live weak import. */
            if (dead_strip && (fl & (REF_STRONG | REF_WEAK))) {
                g->is_strong_ref = (fl & REF_STRONG) != 0;
                g->is_weak_ref = (fl & REF_WEAK) != 0;
            }
            int didx = materialize_dylib_raw(&symmap, raw_didx[fi]);
            if (didx < 0) {
                g->boundary = boundary_symbol(g->name, &g->common_out_sec);
                if (g->boundary) {
                    if (g->boundary & BOUND_SEGMENT) seg_named[g->common_out_sec] = true;
                    g->defined = g->is_linker_hdr = g->is_pext = true;
                    if (fl & REF_GOT) {
                        g->got_slot = ngot++;
                        g->is_got_local = true;
                    }
                    continue;
                }
                /* Also a weak reference: some library of the SDK must have the symbol, only the system may lack it. */
                undefined[n_undefined++] = gi;
                continue;
            }
            g->referenced = true;
            g->dylib_table_idx = didx;
            if (g->is_weak_ref && !g->is_strong_ref) g_dylibs[didx].has_weak = true;
            else g_dylibs[didx].has_strong = true;
            if (fl & REF_BRANCH26) {
                if (g->stub_slot < 0) g->stub_slot = nstubs++;
                if (g->got_slot < 0) g->got_slot = ngot++;
            }
            if ((fl & REF_GOT) && g->got_slot < 0) {
                g->got_slot = ngot++;
            }
        } else if (fl & REF_GOT_LOCAL) {
            if (g->got_slot < 0) {
                g->got_slot = ngot++;
                g->is_got_local = true;
            }
        }
    }
    ld_free_scan();
    if (n_undefined) {
        report_undefined(undefined, n_undefined);
        pool_shutdown();
        return LD_EXIT_FAILED;
    }

    for (int oi = 0; oi < g_nobjs; oi++) {
        InObj *obj = &g_objs[oi];
        for (int k = 0; k < obj->nlgots; k++) {
            int slot = ngot++;
            obj->lgots[k].got_slot = slot;
            obj->sym_to_lgot[obj->lgots[k].symnum] = slot;
        }
    }
    for (size_t i = 0; i < g_nunw_sec_gots; i++) {
        g_unw_sec_gots[i].got_slot = ngot++;
    }

    int n_out_dylibs = 0;
    int *out_dylib_idx LD_CLEANUP(ld_free_ptr) = ld_need(calloc((size_t)(g_ndylibs ? g_ndylibs : 1), sizeof(int)));
    for (int i = 0; i < g_ndylibs; i++)
        if (dylib_loaded(&g_dylibs[i])) out_dylib_idx[n_out_dylibs++] = i;
    qsort(out_dylib_idx, (size_t)n_out_dylibs, sizeof(int), by_load_order);
    for (int i = 0; i < n_out_dylibs; ++i) g_dylibs[out_dylib_idx[i]].ord = i + 1;
    if (n_out_dylibs == 0) {
        int sys_idx = get_or_add_dylib("/usr/lib/libSystem.B.dylib", 0, 0);
        g_dylibs[sys_idx].has_strong = true;
        g_dylibs[sys_idx].ord = ++n_out_dylibs;
        out_dylib_idx[0] = sys_idx;
    }
    if (!reserve_slots(sec_stubs, S_SYMBOL_STUBS, nstubs, 12) ||
        !reserve_slots(sec_got, S_NON_LAZY_SYMBOL_POINTERS, ngot, 8)) {
        fprintf(stderr, "UNSUPPORTED: input conflicts with reserved __stubs or __got section\n");
        return EXIT_UNSUPPORTED;
    }
    double t_res = now_ms() - t0;

    /* 3. Layout + direct zero-double-copy segment allocation */
    t0 = now_ms();
    bool need_eh_frame = false;
    bool need_unwind_info = unw_has_live_entries(&need_eh_frame);
    int sec_eh_frame = need_eh_frame
        ? alloc_synth_text_sec("__eh_frame",
            S_COALESCED | S_ATTR_NO_TOC | S_ATTR_STRIP_STATIC_SYMS | S_ATTR_LIVE_SUPPORT, 3)
        : -1;
    int sec_unwind_info = need_unwind_info
        ? alloc_synth_text_sec("__unwind_info", S_REGULAR, 2)
        : -1;
    uint64_t seg_vm[OSEG_COUNT] = {0}, seg_fileoff[OSEG_COUNT] = {0};
    uint64_t seg_filesz[OSEG_COUNT] = {0}, seg_vmsz[OSEG_COUNT] = {0};
    int seg_nsects[OSEG_COUNT] = {0};
    for (int i = 0; i < g_nosecs; i++) {
        OutSec *o = &g_osecs[i];
        seg_nsects[o->seg]++;
        if (o->seg != OSEG_DATA_DIRTY || (1ULL << o->align_p2) <= PAGE_SZ) continue;
        if (!options.no_align_warning)
            ld_warn(&options, "alignment of section %s,%s reduced from 0x%llx to a page",
                    o->segname, o->sectname, 1ULL << o->align_p2);
        o->align_p2 = 14;
    }
    const bool seg_present[OSEG_COUNT] = {
        true, true, seg_nsects[OSEG_DATA] > 0 || seg_named[OSEG_DATA],
        seg_nsects[OSEG_DATA_DIRTY] > 0 || seg_named[OSEG_DATA_DIRTY]
    };

    if (is_dylib && !install_name) install_name = options.final_output ? options.final_output : out_path;

    size_t dylib_cmds_sz = 0;
    for (int d = 0; d < n_out_dylibs; d++) {
        dylib_cmds_sz += align_up(sizeof(struct dylib_command) + strlen(g_dylibs[out_dylib_idx[d]].install_name) + 1, 8);
    }
    size_t rpath_cmds_sz = 0;
    for (size_t r = 0; r < options.rpaths.count; r++) {
        rpath_cmds_sz += align_up(sizeof(struct rpath_command) + strlen(options.rpaths.data[r]) + 1, 8);
    }
    size_t sub_client_cmds_sz = 0;
    if (is_dylib) {
        for (size_t c = 0; c < options.allowable_clients.count; c++) {
            sub_client_cmds_sz += align_up(sizeof(struct sub_client_command) + strlen(options.allowable_clients.data[c]) + 1, 8);
        }
    }
    size_t id_dylib_sz = is_dylib ? align_up(sizeof(struct dylib_command) + strlen(install_name) + 1, 8) : 0;

    uint32_t total_lc_sz = (uint32_t)(
        sizeof(struct mach_header_64) +
        (seg_present[OSEG_DATA_DIRTY] ? 6 : 5) * sizeof(struct segment_command_64) +
        (size_t)g_nosecs * sizeof(struct section_64) +
        dylib_cmds_sz + rpath_cmds_sz + sub_client_cmds_sz + id_dylib_sz +
        512
    );
    uint64_t spare = options.header_pad > 32 ? options.header_pad : 32;
    if (options.pad_install_names) {
        uint64_t names = 0;
        for (int d = 0; d < n_out_dylibs; d++) names += MAXPATHLEN - strlen(g_dylibs[out_dylib_idx[d]].install_name) % MAXPATHLEN;
        if (is_dylib) names += MAXPATHLEN - strlen(install_name) % MAXPATHLEN;
        if (names > spare) spare = names;
    }
    uint64_t hdr_pad = align_up64(total_lc_sz + spare, 0x100);

    uint8_t sect_1based = 1;
    seg_vm[OSEG_TEXT] = g_base_vm;
    seg_fileoff[OSEG_TEXT] = 0;
    uint64_t cur = hdr_pad;
    for (int i = 0; i < g_nosecs; i++) {
        OutSec *o = &g_osecs[i];
        if (o->seg != OSEG_TEXT || i == sec_eh_frame || i == sec_unwind_info) continue;
        cur = align_up64(cur, 1ULL << o->align_p2);
        o->fileoff = cur;
        o->vmaddr = g_base_vm + cur;
        o->out_sect_1based = sect_1based++;
        cur += o->size;
    }
    if (need_unwind_info) {
        if (!unw_build_outputs(work_threads)) {
            pool_shutdown();
            return EXIT_UNSUPPORTED;
        }
        if (sec_eh_frame >= 0) {
            OutSec *eo = &g_osecs[sec_eh_frame];
            eo->size = g_eh_size;
            if (eo->size > 0) cur = align_up64(cur, 1ULL << eo->align_p2);
            eo->fileoff = cur;
            eo->vmaddr = g_base_vm + cur;
            eo->out_sect_1based = sect_1based++;
            cur += eo->size;
        }
        if (sec_unwind_info >= 0) {
            OutSec *uo = &g_osecs[sec_unwind_info];
            uo->size = g_unw_size;
            if (uo->size > 0) cur = align_up64(cur, 1ULL << uo->align_p2);
            uo->fileoff = cur;
            uo->vmaddr = g_base_vm + cur;
            uo->out_sect_1based = sect_1based++;
            cur += uo->size;
        }
    }
    seg_filesz[OSEG_TEXT] = align_up64(cur, PAGE_SZ);
    seg_vmsz[OSEG_TEXT] = seg_filesz[OSEG_TEXT];

    seg_fileoff[OSEG_DATA_CONST] = seg_filesz[OSEG_TEXT];
    seg_vm[OSEG_DATA_CONST] = g_base_vm + seg_fileoff[OSEG_DATA_CONST];
    cur = 0;
    for (int i = 0; i < g_nosecs; i++) {
        OutSec *o = &g_osecs[i];
        if (o->seg != OSEG_DATA_CONST) continue;
        cur = align_up64(cur, 1ULL << o->align_p2);
        o->fileoff = seg_fileoff[OSEG_DATA_CONST] + cur;
        o->vmaddr = seg_vm[OSEG_DATA_CONST] + cur;
        o->out_sect_1based = sect_1based++;
        cur += o->size;
    }
    seg_filesz[OSEG_DATA_CONST] = align_up64(cur ? cur : 8, PAGE_SZ);
    seg_vmsz[OSEG_DATA_CONST] = seg_filesz[OSEG_DATA_CONST];

    bool has_tlv = false;
    for (int i = 0; i < g_nosecs; i++)
        if (g_osecs[i].seg == OSEG_DATA && data_sec_order(g_osecs[i].flags) == 1 && g_osecs[i].size) has_tlv = true;
    uint64_t tlv_base_vm = 0, no_tlv = 0;
    for (int s = OSEG_DATA; s < OSEG_COUNT; s++) {
        seg_fileoff[s] = seg_fileoff[s - 1] + seg_filesz[s - 1];
        seg_vm[s] = seg_vm[s - 1] + seg_vmsz[s - 1];
        if (seg_present[s])
            layout_data((OutSegId)s, seg_vm[s], seg_fileoff[s], &seg_filesz[s], &seg_vmsz[s],
                        &sect_1based, s == OSEG_DATA ? &tlv_base_vm : &no_tlv);
    }

    /* Resolve initial GSym vmaddrs before optional BRANCH26 island planning. */
    resolve_vmaddrs(sec_objc_stubs, objc_stubs, seg_vm);

    /* BRANCH26 > +/-128 MiB range trampolines (zero overhead when __TEXT fits within 128 MiB). */
    BranchIsland *islands = NULL;
    int n_islands = 0, cap_islands = 0;
    BranchIslandBank *ibanks = NULL;
    int n_ibanks = 0, cap_ibanks = 0;
    IslandRedirHT redir_ht;
    memset(&redir_ht, 0, sizeof(redir_ht));

    if (seg_vmsz[OSEG_TEXT] > 0x07FFFF00ULL) {
        typedef struct {
            uint64_t hash;
            int osidx;
            uint8_t kind;
            bool is_undef;
            int target_gi, target_oi, target_si;
            int64_t addend;
            int head; /* 1-based? no, head >= 0, -1 empty via used flag */
            bool used;
        } IslandTargetSlot;
        typedef struct {
            uint64_t hash;
            int osidx, anchor_pos;
            bool is_before;
            int bank_idx;
            bool used;
        } BankAnchorSlot;

        size_t tgt_cap = 1024, tgt_count = 0;
        IslandTargetSlot *tgt_ht = ld_need(calloc(tgt_cap, sizeof(*tgt_ht)));
        size_t bank_cap = 1024, bank_count = 0;
        BankAnchorSlot *bank_ht = ld_need(calloc(bank_cap, sizeof(*bank_ht)));

        /* Build sorted InSec lists for every OutSec in __TEXT. */
        TextInSecRef *osec_refs[MAX_OSECS] = {0};
        int osec_nrefs[MAX_OSECS] = {0};
        int osec_caprefs[MAX_OSECS] = {0};
        for (int oi = 0; oi < g_nobjs; oi++) {
            const InObj *obj = &g_objs[oi];
            for (int si = 0; si < obj->nsecs; si++) {
                const InSec *is = &obj->secs[si];
                int osidx = is->out_sec_idx;
                if (osidx < 0 || g_osecs[osidx].seg != OSEG_TEXT) continue;
                if (osec_nrefs[osidx] == osec_caprefs[osidx]) {
                    osec_caprefs[osidx] = osec_caprefs[osidx] ? osec_caprefs[osidx] * 2 : 64;
                    osec_refs[osidx] = ld_need(realloc(osec_refs[osidx], (size_t)osec_caprefs[osidx] * sizeof(TextInSecRef)));
                }
                osec_refs[osidx][osec_nrefs[osidx]++] = (TextInSecRef){ oi, si, is->out_off };
            }
        }
        int **obj_sec_pos = ld_need(calloc((size_t)(g_nobjs ? g_nobjs : 1), sizeof(int *)));
        for (int oi = 0; oi < g_nobjs; oi++) {
            obj_sec_pos[oi] = ld_need(malloc((size_t)(g_objs[oi].nsecs ? g_objs[oi].nsecs : 1) * sizeof(int)));
            for (int si = 0; si < g_objs[oi].nsecs; si++) obj_sec_pos[oi][si] = -1;
        }
        for (int osidx = 0; osidx < g_nosecs; osidx++) {
            if (osec_nrefs[osidx] > 1) {
                qsort(osec_refs[osidx], (size_t)osec_nrefs[osidx], sizeof(TextInSecRef), cmp_text_insec_ref);
            }
            for (int p = 0; p < osec_nrefs[osidx]; p++) {
                obj_sec_pos[osec_refs[osidx][p].oi][osec_refs[osidx][p].si] = p;
            }
        }

        const int64_t b26_lo = -(1LL << 27);
        const int64_t b26_hi = (1LL << 27) - 4;
        const int64_t bank_safe = (1LL << 27) - (1LL << 20); /* 127 MiB margin for bank sizing */

        bool changed = true;
        int iter = 0;
        while (changed && iter < 16) {
            changed = false;
            iter++;
            uint64_t cur_stubs_vm = g_osecs[sec_stubs].vmaddr;
            for (int oi = 0; oi < g_nobjs; oi++) {
                const InObj *obj = &g_objs[oi];
                for (int si = 0; si < obj->nsecs; si++) {
                    const InSec *is = &obj->secs[si];
                    int osidx = is->out_sec_idx;
                    if (osidx < 0 || is->nreloc == 0) continue;
                    const OutSec *os = &g_osecs[osidx];
                    if (os->seg != OSEG_TEXT) continue;
                    const struct relocation_info *rels = is->rels;
                    int64_t pending_addend = 0;
                    for (uint32_t ri = 0; ri < is->nreloc; ri++) {
                        const struct relocation_info *r = &rels[ri];
                        uint32_t rt = r->r_type;
                        if (rt == ARM64_RELOC_ADDEND) {
                            pending_addend = ((int32_t)((uint32_t)r->r_symbolnum << 8)) >> 8;
                            continue;
                        }
                        int64_t addend = pending_addend;
                        pending_addend = 0;
                        if (rt != ARM64_RELOC_BRANCH26) continue;

                        uint64_t patch_vm = os->vmaddr + is->out_off + (uint64_t)r->r_address;
                        BranchTarget target;
                        if (!branch_target(obj, is, r, addend, cur_stubs_vm, &target)) {
                            fprintf(stderr, "UNSUPPORTED: invalid BRANCH26 target in %s\n", obj->name);
                            free(tgt_ht);
                            free(bank_ht);
                            ld_free_island_refs(osec_refs, obj_sec_pos);
                            ld_free_islands(&redir_ht, ibanks, n_ibanks, islands);
                            return EXIT_UNSUPPORTED;
                        }
                        uint64_t tvm = target.vmaddr;
                        int gi = target.gi, tsi = target.si, toi = tsi < 0 ? -1 : oi;
                        bool undef = target.undef;
                        uint8_t tkind = gi < 0 ? ISL_TGT_LOCAL_SEC : ISL_TGT_GSYM;
                        int64_t taddend = target.addend;

                        const IslandRedir *existing_red = redir_ht_lookup(&redir_ht, (uint32_t)oi, (uint32_t)si, ri);
                        if (existing_red) {
                            uint64_t ivm = islands[existing_red->island_idx].island_vm;
                            int64_t idiff = (int64_t)ivm - (int64_t)patch_vm;
                            if (idiff >= b26_lo && idiff <= b26_hi) continue;
                        } else {
                            int64_t diff = (int64_t)tvm - (int64_t)patch_vm;
                            if (diff >= b26_lo && diff <= b26_hi) continue;
                        }

                        uint64_t tgt_hash = mix_key(((uint64_t)(uint32_t)osidx << 32) ^
                                                    ((uint64_t)tkind << 16) ^ (uint64_t)(undef ? 1 : 0)) ^
                                            mix_key((uint64_t)taddend) ^
                                            mix_key(tkind == ISL_TGT_GSYM
                                                    ? (uint64_t)(uint32_t)gi
                                                    : (((uint64_t)(uint32_t)toi << 32) | (uint32_t)tsi));
                        /* Reuse an existing reachable island in the same OutSec targeting the exact same symbol. */
                        int reuse_isl = -1;
                        size_t tslot = (size_t)tgt_hash & (tgt_cap - 1);
                        while (tgt_ht[tslot].used) {
                            if (tgt_ht[tslot].hash == tgt_hash &&
                                tgt_ht[tslot].osidx == osidx &&
                                tgt_ht[tslot].kind == tkind &&
                                tgt_ht[tslot].is_undef == undef &&
                                tgt_ht[tslot].addend == taddend &&
                                ((tkind == ISL_TGT_GSYM && tgt_ht[tslot].target_gi == gi) ||
                                 (tkind == ISL_TGT_LOCAL_SEC && tgt_ht[tslot].target_oi == toi &&
                                  tgt_ht[tslot].target_si == tsi))) {
                                break;
                            }
                            tslot = (tslot + 1) & (tgt_cap - 1);
                        }
                        if (tgt_ht[tslot].used) {
                            for (int ii = tgt_ht[tslot].head; ii >= 0; ii = islands[ii].next_same_target) {
                                const BranchIsland *bi = &islands[ii];
                                int64_t idiff = (int64_t)bi->island_vm - (int64_t)patch_vm;
                                if (idiff >= -bank_safe && idiff <= bank_safe) {
                                    reuse_isl = ii;
                                    break;
                                }
                            }
                        }
                        if (reuse_isl >= 0) {
                            redir_ht_set(&redir_ht, (uint32_t)oi, (uint32_t)si, ri, reuse_isl);
                            continue;
                        }

                        /* Choose anchor bank: prefer AFTER this InSec if reachable, else BEFORE this InSec. */
                        uint64_t is_start_vm = os->vmaddr + is->out_off;
                        uint64_t is_end_vm = is_start_vm + is->size;
                        bool is_before = false;
                        if (is_end_vm - patch_vm <= (uint64_t)bank_safe) {
                            is_before = false;
                        } else if (patch_vm - is_start_vm <= (uint64_t)bank_safe) {
                            is_before = true;
                        } else {
                            fprintf(stderr, "UNSUPPORTED: BRANCH26 inside >254 MiB section cannot reach boundary in %s\n", obj->name);
                            free(tgt_ht);
                            free(bank_ht);
                            ld_free_island_refs(osec_refs, obj_sec_pos);
                            ld_free_islands(&redir_ht, ibanks, n_ibanks, islands);
                            pool_shutdown();
                            return EXIT_UNSUPPORTED;
                        }
                        int anchor_pos = obj_sec_pos[oi][si];
                        uint64_t bhash = mix_key(((uint64_t)(uint32_t)osidx << 32) |
                                                 ((uint64_t)(uint32_t)anchor_pos << 1) |
                                                 (uint64_t)(is_before ? 1 : 0));
                        size_t bslot = (size_t)bhash & (bank_cap - 1);
                        int bidx = -1;
                        while (bank_ht[bslot].used) {
                            if (bank_ht[bslot].hash == bhash &&
                                bank_ht[bslot].osidx == osidx &&
                                bank_ht[bslot].anchor_pos == anchor_pos &&
                                bank_ht[bslot].is_before == is_before) {
                                bidx = bank_ht[bslot].bank_idx;
                                break;
                            }
                            bslot = (bslot + 1) & (bank_cap - 1);
                        }
                        if (bidx < 0) {
                            if (n_ibanks == cap_ibanks) {
                                cap_ibanks = cap_ibanks ? cap_ibanks * 2 : 16;
                                ibanks = ld_need(realloc(ibanks, (size_t)cap_ibanks * sizeof(BranchIslandBank)));
                            }
                            bidx = n_ibanks++;
                            memset(&ibanks[bidx], 0, sizeof(BranchIslandBank));
                            ibanks[bidx].osidx = osidx;
                            ibanks[bidx].anchor_pos = anchor_pos;
                            ibanks[bidx].is_before = is_before;
                            if (bank_count * 2 >= bank_cap) {
                                size_t ncap = bank_cap * 2;
                                BankAnchorSlot *nt = ld_need(calloc(ncap, sizeof(*nt)));
                                for (size_t k = 0; k < bank_cap; k++) {
                                    if (!bank_ht[k].used) continue;
                                    size_t ns = (size_t)bank_ht[k].hash & (ncap - 1);
                                    while (nt[ns].used) ns = (ns + 1) & (ncap - 1);
                                    nt[ns] = bank_ht[k];
                                }
                                free(bank_ht);
                                bank_ht = nt;
                                bank_cap = ncap;
                                bslot = (size_t)bhash & (bank_cap - 1);
                                while (bank_ht[bslot].used) bslot = (bslot + 1) & (bank_cap - 1);
                            }
                            bank_ht[bslot] = (BankAnchorSlot){
                                .hash = bhash, .osidx = osidx, .anchor_pos = anchor_pos,
                                .is_before = is_before, .bank_idx = bidx, .used = true
                            };
                            bank_count++;
                        }
                        BranchIslandBank *bk = &ibanks[bidx];
                        int dup_isl = -1;
                        if (tgt_ht[tslot].used) {
                            for (int ii = tgt_ht[tslot].head; ii >= 0; ii = islands[ii].next_same_target) {
                                if (islands[ii].bank_idx == bidx) { dup_isl = ii; break; }
                            }
                        }
                        if (dup_isl >= 0) {
                            redir_ht_set(&redir_ht, (uint32_t)oi, (uint32_t)si, ri, dup_isl);
                            continue;
                        }
                        if (n_islands == cap_islands) {
                            cap_islands = cap_islands ? cap_islands * 2 : 64;
                            islands = ld_need(realloc(islands, (size_t)cap_islands * sizeof(BranchIsland)));
                        }
                        int isl_idx = n_islands++;
                        memset(&islands[isl_idx], 0, sizeof(BranchIsland));
                        islands[isl_idx].bank_idx = bidx;
                        islands[isl_idx].bank_slot = (size_t)bk->n_islands;
                        islands[isl_idx].kind = tkind;
                        islands[isl_idx].is_undef = undef;
                        islands[isl_idx].target_gi = gi;
                        islands[isl_idx].target_oi = toi;
                        islands[isl_idx].target_si = tsi;
                        islands[isl_idx].addend = taddend;
                        if (tgt_ht[tslot].used) {
                            islands[isl_idx].next_same_target = tgt_ht[tslot].head;
                            tgt_ht[tslot].head = isl_idx;
                        } else {
                            islands[isl_idx].next_same_target = -1;
                            if (tgt_count * 2 >= tgt_cap) {
                                size_t ncap = tgt_cap * 2;
                                IslandTargetSlot *nt = ld_need(calloc(ncap, sizeof(*nt)));
                                for (size_t k = 0; k < tgt_cap; k++) {
                                    if (!tgt_ht[k].used) continue;
                                    size_t ns = (size_t)tgt_ht[k].hash & (ncap - 1);
                                    while (nt[ns].used) ns = (ns + 1) & (ncap - 1);
                                    nt[ns] = tgt_ht[k];
                                }
                                free(tgt_ht);
                                tgt_ht = nt;
                                tgt_cap = ncap;
                                tslot = (size_t)tgt_hash & (tgt_cap - 1);
                                while (tgt_ht[tslot].used) tslot = (tslot + 1) & (tgt_cap - 1);
                            }
                            tgt_ht[tslot] = (IslandTargetSlot){
                                .hash = tgt_hash, .osidx = osidx, .kind = tkind, .is_undef = undef,
                                .target_gi = gi, .target_oi = toi, .target_si = tsi, .addend = taddend,
                                .head = isl_idx, .used = true
                            };
                            tgt_count++;
                        }
                        if (bk->n_islands == bk->cap_islands) {
                            bk->cap_islands = bk->cap_islands ? bk->cap_islands * 2 : 8;
                            bk->island_idxs = ld_need(realloc(bk->island_idxs, (size_t)bk->cap_islands * sizeof(int)));
                        }
                        bk->island_idxs[bk->n_islands++] = isl_idx;
                        redir_ht_set(&redir_ht, (uint32_t)oi, (uint32_t)si, ri, isl_idx);
                        changed = true;
                    }
                }
            }

            if (changed) {
                /* Re-layout every OutSec in __TEXT that has island banks. */
                for (int osidx = 0; osidx < g_nosecs; osidx++) {
                    if (g_osecs[osidx].seg != OSEG_TEXT || osec_nrefs[osidx] == 0) continue;
                    bool has_bank = false;
                    for (int bi = 0; bi < n_ibanks; bi++) {
                        if (ibanks[bi].osidx == osidx) { has_bank = true; break; }
                    }
                    if (!has_bank) continue;
                    int nr = osec_nrefs[osidx];
                    int *before_idx = ld_need(malloc((size_t)nr * sizeof(int)));
                    int *after_idx = ld_need(malloc((size_t)nr * sizeof(int)));
                    for (int p = 0; p < nr; p++) before_idx[p] = after_idx[p] = -1;
                    for (int bi = 0; bi < n_ibanks; bi++) {
                        if (ibanks[bi].osidx != osidx) continue;
                        int ap = ibanks[bi].anchor_pos;
                        if (ibanks[bi].is_before) before_idx[ap] = bi;
                        else after_idx[ap] = bi;
                    }
                    size_t ooff = 0;
                    for (int p = 0; p < nr; p++) {
                        int bb = before_idx[p];
                        if (bb >= 0) {
                            ooff = align_up(ooff, 4);
                            ibanks[bb].out_off = ooff;
                            ooff += (size_t)ibanks[bb].n_islands * 12;
                        }
                        const TextInSecRef *ref = &osec_refs[osidx][p];
                        InSec *is = &g_objs[ref->oi].secs[ref->si];
                        ooff = align_up(ooff, 1ULL << is->align_p2);
                        is->out_off = ooff;
                        ooff += (size_t)is->size;
                        int ab = after_idx[p];
                        if (ab >= 0) {
                            ooff = align_up(ooff, 4);
                            ibanks[ab].out_off = ooff;
                            ooff += (size_t)ibanks[ab].n_islands * 12;
                        }
                    }
                    free(before_idx);
                    free(after_idx);
                    g_osecs[osidx].size = ooff;
                }

                /* Cascade segment & section VM/file offsets. */
                uint64_t tcur = hdr_pad;
                for (int i = 0; i < g_nosecs; i++) {
                    OutSec *o = &g_osecs[i];
                    if (o->seg != OSEG_TEXT || i == sec_eh_frame || i == sec_unwind_info) continue;
                    tcur = align_up64(tcur, 1ULL << o->align_p2);
                    o->fileoff = tcur;
                    o->vmaddr = g_base_vm + tcur;
                    tcur += o->size;
                }
                if (need_unwind_info) {
                    if (!unw_build_outputs(work_threads)) {
                        free(tgt_ht);
                        free(bank_ht);
                        ld_free_island_refs(osec_refs, obj_sec_pos);
                        ld_free_islands(&redir_ht, ibanks, n_ibanks, islands);
                        pool_shutdown();
                        return EXIT_UNSUPPORTED;
                    }
                    if (sec_eh_frame >= 0) {
                        OutSec *eo = &g_osecs[sec_eh_frame];
                        eo->size = g_eh_size;
                        if (eo->size > 0) tcur = align_up64(tcur, 1ULL << eo->align_p2);
                        eo->fileoff = tcur;
                        eo->vmaddr = g_base_vm + tcur;
                        tcur += eo->size;
                    }
                    if (sec_unwind_info >= 0) {
                        OutSec *uo = &g_osecs[sec_unwind_info];
                        uo->size = g_unw_size;
                        if (uo->size > 0) tcur = align_up64(tcur, 1ULL << uo->align_p2);
                        uo->fileoff = tcur;
                        uo->vmaddr = g_base_vm + tcur;
                        tcur += uo->size;
                    }
                }
                seg_filesz[OSEG_TEXT] = align_up64(tcur, PAGE_SZ);
                seg_vmsz[OSEG_TEXT] = seg_filesz[OSEG_TEXT];

                seg_fileoff[OSEG_DATA_CONST] = seg_filesz[OSEG_TEXT];
                seg_vm[OSEG_DATA_CONST] = g_base_vm + seg_fileoff[OSEG_DATA_CONST];
                uint64_t dccur = 0;
                for (int i = 0; i < g_nosecs; i++) {
                    OutSec *o = &g_osecs[i];
                    if (o->seg != OSEG_DATA_CONST) continue;
                    dccur = align_up64(dccur, 1ULL << o->align_p2);
                    o->fileoff = seg_fileoff[OSEG_DATA_CONST] + dccur;
                    o->vmaddr = seg_vm[OSEG_DATA_CONST] + dccur;
                    dccur += o->size;
                }
                seg_filesz[OSEG_DATA_CONST] = align_up64(dccur ? dccur : 8, PAGE_SZ);
                seg_vmsz[OSEG_DATA_CONST] = seg_filesz[OSEG_DATA_CONST];

                for (int s = OSEG_DATA; s < OSEG_COUNT; s++) {
                    seg_fileoff[s] = seg_fileoff[s - 1] + seg_filesz[s - 1];
                    seg_vm[s] = seg_vm[s - 1] + seg_vmsz[s - 1];
                    if (seg_present[s])
                        layout_data((OutSegId)s, seg_vm[s], seg_fileoff[s], &seg_filesz[s], &seg_vmsz[s],
                                    NULL, s == OSEG_DATA ? &tlv_base_vm : &no_tlv);
                }

                for (int bi = 0; bi < n_ibanks; bi++) {
                    ibanks[bi].vmaddr = g_osecs[ibanks[bi].osidx].vmaddr + ibanks[bi].out_off;
                }
                for (int ii = 0; ii < n_islands; ii++) {
                    const BranchIslandBank *bk = &ibanks[islands[ii].bank_idx];
                    islands[ii].island_vm = bk->vmaddr + (uint64_t)islands[ii].bank_slot * 12;
                }
                resolve_vmaddrs(sec_objc_stubs, objc_stubs, seg_vm);
            }
        }

        if (changed) {
            fprintf(stderr, "UNSUPPORTED: BRANCH26 island layout did not converge after 16 iterations\n");
            free(tgt_ht);
            free(bank_ht);
            ld_free_island_refs(osec_refs, obj_sec_pos);
            ld_free_islands(&redir_ht, ibanks, n_ibanks, islands);
            pool_shutdown();
            return EXIT_UNSUPPORTED;
        }
        for (size_t i = 0; i < redir_ht.cap; i++) {
            if (redir_ht.slots[i].island_idx >= 0) {
                redir_ht.slots[i].island_vm = islands[redir_ht.slots[i].island_idx].island_vm;
            }
        }
        free(tgt_ht);
        free(bank_ht);
        ld_free_island_refs(osec_refs, obj_sec_pos);
    }

    /* Relocate directly into the unsigned image. A little zero-filled tail
     * space for linkedit usually avoids a second copy of every segment. */
    LdImage image LD_CLEANUP(ld_free_image) = {0};
    uint64_t body_size = seg_fileoff[OSEG_COUNT - 1] + seg_filesz[OSEG_COUNT - 1];
    if (body_size > UINT32_MAX - PAGE_SZ) {
        fprintf(stderr, "UNSUPPORTED: linked image exceeds 32-bit file offsets\n");
        ld_free_islands(&redir_ht, ibanks, n_ibanks, islands);
        return EXIT_UNSUPPORTED;
    }
    /* Reserve a generous lazy MAP_ANON tail so large __LINKEDIT + signature
     * fit in place without realloc/memcpy (untouched pages cost zero RAM). */
    size_t tail = body_size >= (1u << 20) ? ((size_t)body_size + (64u << 20)) : 65536;
    if (tail > UINT32_MAX - PAGE_SZ - (size_t)body_size) {
        tail = (size_t)(UINT32_MAX - PAGE_SZ) - (size_t)body_size;
    }
    if (!ld_reserve_image(&image, (size_t)body_size + tail, 0)) {
        fprintf(stderr, "rapid-ld: cannot allocate output image\n");
        ld_free_islands(&redir_ht, ibanks, n_ibanks, islands);
        return 2;
    }
    uint8_t *seg_buf[OSEG_COUNT];
    for (int s = 0; s < OSEG_COUNT; ++s)
        seg_buf[s] = seg_filesz[s] ? image.data + seg_fileoff[s] : NULL;
    for (int i = 0; i < g_nosecs; i++) {
        OutSec *o = &g_osecs[i];
        if (!o->is_zerofill && seg_buf[o->seg]) {
            o->data = seg_buf[o->seg] + (o->fileoff - seg_fileoff[o->seg]);
        }
    }

    int nimports = 0;
    int *imp_gis LD_CLEANUP(ld_free_ptr) = NULL;
    {
        for (int i = 0; i < g_ngsyms; i++) {
            if (!g_gsyms[i].defined && g_gsyms[i].referenced) nimports++;
        }
        imp_gis = ld_need(malloc((size_t)(nimports ? nimports : 1) * sizeof(int)));
        int ip = 0;
        for (int i = 0; i < g_ngsyms; i++) {
            if (!g_gsyms[i].defined && g_gsyms[i].referenced) imp_gis[ip++] = i;
        }
        if (nimports > 1) qsort(imp_gis, (size_t)nimports, sizeof(int), cmp_gsym_idx_by_name);
        for (int k = 0; k < nimports; k++) g_gsyms[imp_gis[k]].import_idx = k;
    }

    FixupVec hdr_fix = {0};
    uint64_t base_sub = is_dylib ? g_base_vm : 0;
    uint64_t got_base_vm = g_osecs[sec_got].vmaddr;
    uint64_t got_seg_off = g_osecs[sec_got].fileoff - seg_fileoff[OSEG_DATA_CONST];
    uint64_t stubs_base_vm = g_osecs[sec_stubs].vmaddr;
    for (int i = 0; i < g_ngsyms; i++) {
        GSym *g = &g_gsyms[i];
        if (g->got_slot >= 0) {
            uint64_t gvm = got_base_vm + (uint64_t)g->got_slot * 8;
            uint64_t off_in_dc = got_seg_off + (uint64_t)g->got_slot * 8;
            uint64_t foff = g_osecs[sec_got].fileoff + (uint64_t)g->got_slot * 8;
            (void)foff;
            if (g->defined && g->is_got_local) {
                if (g->is_abs) {
                    memcpy(seg_buf[OSEG_DATA_CONST] + off_in_dc, &g->vmaddr, 8);
                } else {
                    fv_push(&hdr_fix, OSEG_DATA_CONST, off_in_dc, false, g->vmaddr - base_sub, 0);
                }
            } else if (!g->defined && g->referenced) {
                fv_push(&hdr_fix, OSEG_DATA_CONST, off_in_dc, true, (uint64_t)g->import_idx, 0);
            }
            if (g->stub_slot >= 0) {
                uint32_t *sp = (uint32_t *)(g_osecs[sec_stubs].data + (size_t)g->stub_slot * 12);
                emit_stub(sp, stubs_base_vm + (uint64_t)g->stub_slot * 12, gvm);
            }
        }
    }
    for (int oi = 0; oi < g_nobjs; oi++) {
        const InObj *obj = &g_objs[oi];
        for (int k = 0; k < obj->nlgots; k++) {
            const struct nlist_64 *nl = &obj->syms[obj->lgots[k].symnum];
            uint64_t off_in_dc = got_seg_off + (uint64_t)obj->lgots[k].got_slot * 8;
            if ((nl->n_type & N_TYPE) == N_ABS) {
                uint64_t abs_v = nl->n_value;
                memcpy(seg_buf[OSEG_DATA_CONST] + off_in_dc, &abs_v, 8);
                continue;
            }
            const InSec *is = &obj->secs[nl->n_sect - 1];
            uint64_t vm = g_osecs[is->out_sec_idx].vmaddr + is->out_off + (nl->n_value - is->orig_addr);
            fv_push(&hdr_fix, OSEG_DATA_CONST, off_in_dc, false, vm - base_sub, 0);
        }
    }
    for (size_t i = 0; i < g_nunw_sec_gots; i++) {
        const UnwPersRef *ref = &g_unw_sec_gots[i];
        const InSec *is = &g_objs[ref->oi].secs[ref->si];
        uint64_t off_in_dc = got_seg_off + (uint64_t)ref->got_slot * 8;
        uint64_t vm = g_osecs[is->out_sec_idx].vmaddr + is->out_off + ref->off;
        fv_push(&hdr_fix, OSEG_DATA_CONST, off_in_dc, false, vm - base_sub, 0);
    }
    if (n_objc_stubs > 0) {
        uint64_t msgsend_got_vm = got_base_vm + (uint64_t)g_gsyms[objc_msgsend_gi].got_slot * 8;
        OutSec *os_st = &g_osecs[sec_objc_stubs];
        OutSec *os_mn = &g_osecs[sec_methname];
        OutSec *os_sr = &g_osecs[sec_selrefs];
        for (int k = 0; k < n_objc_stubs; k++) {
            const ObjcStub *os = &objc_stubs[k];
            memcpy(os_mn->data + os->methname_off, os->sel, os->sel_len);
            uint64_t stub_vm = os_st->vmaddr + os->stub_off;
            uint64_t sr_vm = os_sr->vmaddr + os->selref_off;
            uint64_t mn_vm = os_mn->vmaddr + os->methname_off;
            uint64_t sr_foff = os_sr->fileoff + os->selref_off;
            uint64_t sr_seg_off = sr_foff - seg_fileoff[os_sr->seg];
            fv_push(&hdr_fix, os_sr->seg, sr_seg_off, false, mn_vm - base_sub, 0);
            uint32_t *ins = (uint32_t *)(os_st->data + os->stub_off);
            int64_t pd1 = (int64_t)(sr_vm >> 12) - (int64_t)(stub_vm >> 12);
            ins[0] = 0x90000001u | ((uint32_t)(pd1 & 3) << 29) | ((uint32_t)((pd1 >> 2) & 0x7FFFF) << 5);
            ins[1] = 0xF9400021u | ((uint32_t)((sr_vm & 0xFFF) >> 3) << 10);
            int64_t pd2 = (int64_t)(msgsend_got_vm >> 12) - (int64_t)((stub_vm + 8) >> 12);
            ins[2] = 0x90000010u | ((uint32_t)(pd2 & 3) << 29) | ((uint32_t)((pd2 >> 2) & 0x7FFFF) << 5);
            ins[3] = 0xF9400210u | ((uint32_t)((msgsend_got_vm & 0xFFF) >> 3) << 10);
            ins[4] = 0xD61F0200u;
        }
    }
    double t_layout = now_ms() - t0;

    /* Emit finalized branch islands (if any) directly into __TEXT. */
    if (n_islands > 0) {
        for (int ii = 0; ii < n_islands; ii++) {
            const BranchIsland *bi = &islands[ii];
            const BranchIslandBank *bk = &ibanks[bi->bank_idx];
            OutSec *os = &g_osecs[bk->osidx];
            uint32_t *ip = (uint32_t *)(os->data + bk->out_off + bi->bank_slot * 12);
            uint64_t tvm = 0;
            if (bi->is_undef) {
                tvm = stubs_base_vm + (uint64_t)g_gsyms[bi->target_gi].stub_slot * 12 +
                      (uint64_t)bi->addend;
            } else if (bi->kind == ISL_TGT_GSYM) {
                tvm = g_gsyms[bi->target_gi].vmaddr + (uint64_t)bi->addend;
            } else {
                const InSec *tis = &g_objs[bi->target_oi].secs[bi->target_si];
                tvm = g_osecs[tis->out_sec_idx].vmaddr + tis->out_off + (uint64_t)bi->addend;
            }
            if (!emit_branch_island(ip, bi->island_vm, tvm)) {
                fprintf(stderr, "UNSUPPORTED: BRANCH26 target beyond +/-4 GiB for branch island\n");
                ld_free_islands(&redir_ht, ibanks, n_ibanks, islands);
                free(hdr_fix.data);
                pool_shutdown();
                return EXIT_UNSUPPORTED;
            }
        }
    }

    /* Emit synthesized __TEXT,__unwind_info and __TEXT,__eh_frame with finalized GOT and TEXT addresses. */
    if (need_unwind_info) {
        unw_patch_and_copy(sec_unwind_info, sec_eh_frame, got_base_vm);
    }

    /* Emit merged single 8-byte __objc_imageinfo. */
    if (g_has_objc_imageinfo) {
        for (int i = 0; i < g_nosecs; i++) {
            if (is_imageinfo(&g_osecs[i]) && g_osecs[i].data) {
                memcpy(g_osecs[i].data, &g_objc_imageinfo_ver, 4);
                memcpy(g_osecs[i].data + 4, &g_objc_imageinfo_flags, 4);
                break;
            }
        }
    }

    /* 4. Parallel fused section copy + arm64 relocation application */
    t0 = now_ms();
    int cr_threads = work_threads;
    FixupVec *tfix = ld_need(calloc((size_t)cr_threads, sizeof(FixupVec)));
    CopyRelocCtx crctx;
    memset(&crctx, 0, sizeof(crctx));
    crctx.is_dylib = is_dylib;
    crctx.stubs_base_vm = stubs_base_vm;
    crctx.got_base_vm = got_base_vm;
    crctx.tlv_base_vm = tlv_base_vm;
    memcpy(crctx.seg_fileoff, seg_fileoff, sizeof(seg_fileoff));
    crctx.island_redirs = &redir_ht;
    crctx.tfix = tfix;
    crctx.err_oi = -1;
    pool_run(cr_threads, copy_reloc_worker, &crctx);
    ld_free_islands(&redir_ht, ibanks, n_ibanks, islands);
    if (crctx.err_oi >= 0) {
        fprintf(stderr, "%s\n", crctx.err_msg);
        ld_free_fixups(tfix, cr_threads, &hdr_fix);
        pool_shutdown();
        return crctx.err_code;
    }
    double t_reloc = now_ms() - t0;

    /* 5. Build LINKEDIT */
    t0 = now_ms();
    double t_le_tmp = t0;
    double t_le_fixups = 0, t_le_trie = 0, t_le_locals = 0, t_le_stab = 0, t_le_syms = 0, t_le_uuid = 0;
    uint64_t entry_off = 0;
    if (!is_dylib) {
        if (entry_is_external) {
            entry_off = (stubs_base_vm + (uint64_t)g_gsyms[entry_gi].stub_slot * 12) - g_base_vm;
        } else {
            entry_off = g_gsyms[entry_gi].vmaddr - g_base_vm;
        }
    }

    /* Coalesce duplicate __objc_protolist entries in first-seen order. */
    for (int os_i = 0; os_i < g_nosecs; os_i++) {
        OutSec *po = &g_osecs[os_i];
        if (po->seg == OSEG_DATA_DIRTY || strcmp(po->sectname, "__objc_protolist") ||
            po->size < 16 || (po->size & 7)) continue;
        /* The label at the end is already in use, so keep every entry. */
        if (po->is_bounded) break;
        uint64_t p_start = po->fileoff - seg_fileoff[po->seg];
        uint64_t p_end = p_start + po->size;
        uint32_t nslots = (uint32_t)(po->size / 8);
        size_t capacity = 8;
        while (capacity < (size_t)nslots * 2) capacity *= 2;
        uint64_t *slot_tgt LD_CLEANUP(ld_free_ptr) = ld_need(malloc((size_t)nslots * sizeof(*slot_tgt)));
        uint8_t *slot_has LD_CLEANUP(ld_free_ptr) = ld_need(calloc(nslots, 1));
        uint32_t *seen LD_CLEANUP(ld_free_ptr) = ld_need(calloc(capacity, sizeof(*seen)));
        for (int t = 0; t < cr_threads; t++) {
            for (int fi = 0; fi < tfix[t].n; fi++) {
                const Fixup *f = &tfix[t].data[fi];
                if (f->seg == po->seg && f->seg_off >= p_start && f->seg_off < p_end) {
                    uint64_t delta = f->seg_off - p_start;
                    uint32_t si = (uint32_t)(delta / 8);
                    if ((delta & 7) || slot_has[si]) {
                        fprintf(stderr, "UNSUPPORTED: invalid or overlapping protocol list fixups\n");
                        ld_free_fixups(tfix, cr_threads, &hdr_fix);
                        return EXIT_UNSUPPORTED;
                    }
                    slot_tgt[si] = f->target;
                    slot_has[si] = f->is_bind ? 2 : 1;
                }
            }
        }
        uint32_t out_n = 0;
        bool all_have = true;
        /* Index into the compacted prefix, using 0 for an empty bucket.
         * The order in which workers collected fixups is immaterial. */
        for (uint32_t si = 0; si < nslots; ++si) {
            if (slot_has[si] != 1) { all_have = false; break; }
            uint64_t target = slot_tgt[si];
            size_t pos = mix_key(target) & (capacity - 1);
            while (seen[pos] && slot_tgt[seen[pos] - 1] != target)
                pos = (pos + 1) & (capacity - 1);
            if (seen[pos]) continue;
            slot_tgt[out_n++] = target;
            seen[pos] = out_n;
        }
        if (all_have && out_n < nslots) {
            for (int t = 0; t < cr_threads; t++) {
                int w = 0;
                for (int fi = 0; fi < tfix[t].n; fi++) {
                    const Fixup *f = &tfix[t].data[fi];
                    if (f->seg == po->seg && f->seg_off >= p_start && f->seg_off < p_end) continue;
                    tfix[t].data[w++] = *f;
                }
                tfix[t].n = w;
            }
            for (uint32_t k = 0; k < out_n; k++) {
                fv_push(&hdr_fix, po->seg, p_start + (uint64_t)k * 8, false, slot_tgt[k], 0);
            }
            memset(po->data + (size_t)out_n * 8, 0, po->size - (size_t)out_n * 8);
            po->size = (size_t)out_n * 8;
        }
        break;
    }
    size_t total_fixups = (size_t)hdr_fix.n;
    for (int t = 0; t < cr_threads; ++t) total_fixups += (size_t)tfix[t].n;

    uint32_t npages_seg[OSEG_COUNT] = {0};
    LdPages pages LD_CLEANUP(ld_free_pages) = {0};
    uint32_t **pg_count = pages.count;
    uint32_t **pg_start = pages.start;
    Fixup **seg_fix = pages.fixups;
    uint32_t seg_nfix[OSEG_COUNT] = {0};

    for (int s = OSEG_DATA_CONST; s < OSEG_COUNT; s++) {
        if (!seg_present[s]) continue;
        uint64_t np64 = seg_filesz[s] / PAGE_SZ;
        if (np64 > 65535) {
            fprintf(stderr, "UNSUPPORTED: segment page count (%llu) exceeds uint16_t\n", (unsigned long long)np64);
            ld_free_fixups(tfix, cr_threads, &hdr_fix);
            pool_shutdown();
            return EXIT_UNSUPPORTED;
        }
        npages_seg[s] = (uint32_t)np64;
        if (npages_seg[s] > 0) pg_count[s] = ld_need(calloc(npages_seg[s], sizeof(uint32_t)));
    }

    bool need_addend = false;
    for (int t = -1; t < cr_threads; t++) {
        const FixupVec *fv = t < 0 ? &hdr_fix : &tfix[t];
        for (int i = 0; i < fv->n; i++) {
            const Fixup *f = &fv->data[i];
            if (f->seg < OSEG_DATA_CONST || f->seg >= OSEG_COUNT || (f->seg_off & 3) ||
                f->seg_off / PAGE_SZ >= npages_seg[f->seg] ||
                f->seg_off % PAGE_SZ > PAGE_SZ - sizeof(uint64_t)) {
                fprintf(stderr, "UNSUPPORTED: chained fixup outside a writable data page\n");
                ld_free_fixups(tfix, cr_threads, &hdr_fix);
                return EXIT_UNSUPPORTED;
            }
            if (f->is_bind && f->addend != 0) need_addend = true;
            pg_count[f->seg][f->seg_off / PAGE_SZ]++;
            seg_nfix[f->seg]++;
        }
    }

    for (int s = OSEG_DATA_CONST; s < OSEG_COUNT; s++) {
        if (seg_nfix[s] == 0) continue;
        uint32_t np = npages_seg[s];
        pg_start[s] = ld_need(malloc(np * sizeof(uint32_t)));
        uint32_t acc = 0;
        for (uint32_t p = 0; p < np; p++) {
            pg_start[s][p] = acc;
            acc += pg_count[s][p];
        }
        seg_fix[s] = ld_need(malloc((size_t)seg_nfix[s] * sizeof(Fixup)));
    }

    uint32_t *pg_cur[OSEG_COUNT] = {NULL};
    for (int s = OSEG_DATA_CONST; s < OSEG_COUNT; s++) {
        if (seg_nfix[s] == 0) continue;
        pg_cur[s] = ld_need(malloc(npages_seg[s] * sizeof(uint32_t)));
        memcpy(pg_cur[s], pg_start[s], npages_seg[s] * sizeof(uint32_t));
    }
    for (int t = -1; t < cr_threads; t++) {
        const FixupVec *fv = t < 0 ? &hdr_fix : &tfix[t];
        for (int i = 0; i < fv->n; i++) {
            const Fixup *f = &fv->data[i];
            seg_fix[f->seg][pg_cur[f->seg][f->seg_off / PAGE_SZ]++] = *f;
        }
    }
    ld_free_fixups(tfix, cr_threads, &hdr_fix);
    for (int s = OSEG_DATA_CONST; s < OSEG_COUNT; s++) free(pg_cur[s]);

    for (int s = OSEG_DATA_CONST; s < OSEG_COUNT; s++) {
        if (seg_nfix[s] == 0) continue;
        SortPagesCtx spctx = { seg_fix[s], pg_start[s], pg_count[s], npages_seg[s], 0, 0 };
        int st = (seg_nfix[s] > 4096 && max_threads > 1) ? max_threads : 1;
        pool_run(st, sort_pages_worker, &spctx);
        if (__atomic_load_n(&spctx.overlap, __ATOMIC_RELAXED)) {
            fprintf(stderr, "UNSUPPORTED: overlapping chained fixups\n");
            return EXIT_UNSUPPORTED;
        }
    }

    size_t isym_cap = (size_t)nimports * 32 + 1024;
    char *isym_buf LD_CLEANUP(ld_free_ptr) = ld_need(malloc(isym_cap));
    size_t isym_len = 1;
    isym_buf[0] = 0;
    uint32_t *imp_name_offs LD_CLEANUP(ld_free_ptr) = ld_need(calloc((size_t)(nimports ? nimports : 1), sizeof(uint32_t)));
    int *imp_ord LD_CLEANUP(ld_free_ptr) = ld_need(calloc((size_t)(nimports ? nimports : 1), sizeof(int)));
    uint8_t *imp_weak LD_CLEANUP(ld_free_ptr) = ld_need(calloc((size_t)(nimports ? nimports : 1), 1));

    for (int k = 0; k < nimports; k++) {
        const GSym *g = &g_gsyms[imp_gis[k]];
        int ii = k;
        size_t sl = (size_t)g->len + 1;
        while (isym_len + sl > isym_cap) { isym_cap *= 2; isym_buf = ld_need(realloc(isym_buf, isym_cap)); }
        imp_name_offs[ii] = (uint32_t)isym_len;
        imp_ord[ii] = g_dylibs[g->dylib_table_idx].ord;
        imp_weak[ii] = (g->is_weak_ref && !g->is_strong_ref) || (g_dylibs[g->dylib_table_idx].use & LD_USE_WEAK);
        memcpy(isym_buf + isym_len, g->name, sl);
        isym_len += sl;
    }

    if (n_out_dylibs > 255) {
        fprintf(stderr, "UNSUPPORTED: %d output dylibs exceeds 8-bit chained import lib_ordinal\n", n_out_dylibs);
        pool_shutdown();
        return EXIT_UNSUPPORTED;
    }
    if (isym_len >= (1ULL << 23)) {
        fprintf(stderr, "UNSUPPORTED: import symbol string table (%zu) exceeds 23-bit name_offset\n", isym_len);
        pool_shutdown();
        return EXIT_UNSUPPORTED;
    }

    size_t total_imp_entries = (size_t)nimports;
    uint8_t *imp_tbl LD_CLEANUP(ld_free_ptr) = NULL;
    size_t imp_tbl_sz = 0;
    if (!need_addend) {
        imp_tbl_sz = total_imp_entries * sizeof(struct dyld_chained_import);
        imp_tbl = ld_need(calloc(1, imp_tbl_sz ? imp_tbl_sz : 8));
        struct dyld_chained_import *it = (struct dyld_chained_import *)imp_tbl;
        for (int ii = 0; ii < nimports; ii++) {
            it[ii].lib_ordinal = (uint32_t)imp_ord[ii];
            it[ii].weak_import = imp_weak[ii];
            it[ii].name_offset = imp_name_offs[ii];
        }
    } else {
        size_t n_ia = 0;
        for (int s = OSEG_DATA_CONST; s < OSEG_COUNT; s++) {
            for (uint32_t i = 0; i < seg_nfix[s]; i++) if (seg_fix[s][i].is_bind) n_ia++;
        }
        imp_tbl_sz = n_ia * sizeof(struct dyld_chained_import_addend);
        imp_tbl = ld_need(calloc(1, imp_tbl_sz ? imp_tbl_sz : 8));
        struct dyld_chained_import_addend *it = (struct dyld_chained_import_addend *)imp_tbl;
        size_t cur_ia = 0;
        for (int s = OSEG_DATA_CONST; s < OSEG_COUNT; s++) {
            for (uint32_t i = 0; i < seg_nfix[s]; i++) {
                Fixup *f = &seg_fix[s][i];
                if (!f->is_bind) continue;
                int ii = (int)f->target;
                it[cur_ia].lib_ordinal = (uint32_t)imp_ord[ii];
                it[cur_ia].weak_import = imp_weak[ii];
                it[cur_ia].name_offset = imp_name_offs[ii];
                it[cur_ia].addend = (int32_t)f->addend;
                f->target = (uint64_t)cur_ia;
                f->addend = 0;
                cur_ia++;
            }
        }
        total_imp_entries = n_ia;
    }
    if (total_imp_entries >= (1ULL << 24)) {
        fprintf(stderr, "UNSUPPORTED: import count (%zu) exceeds 24-bit chained ordinal\n", total_imp_entries);
        pool_shutdown();
        return EXIT_UNSUPPORTED;
    }

    /* A page-zero segment precedes the others in an executable, and linkedit
     * follows them. */
    int seg_index[OSEG_COUNT] = {0}, out_seg_count = is_dylib ? 0 : 1;
    for (int s = 0; s < OSEG_COUNT; s++)
        if (seg_present[s]) seg_index[s] = out_seg_count++;
    ++out_seg_count;
    uint16_t ptr_fmt = is_dylib ? DYLD_CHAINED_PTR_64_OFFSET : DYLD_CHAINED_PTR_64;

    uint8_t **seg_info_buf = pages.info;
    uint32_t seg_info_sz[OSEG_COUNT] = {0}, seg_info_off[OSEG_COUNT] = {0};
    for (int s = OSEG_DATA_CONST; s < OSEG_COUNT; s++) {
        if (!seg_present[s]) continue;
        if (seg_nfix[s] == 0 || npages_seg[s] == 0) continue;
        uint16_t npages = (uint16_t)npages_seg[s];
        uint32_t ssz = (uint32_t)align_up(22 + (size_t)npages * 2, 4);
        seg_info_sz[s] = ssz;
        seg_info_buf[s] = ld_need(calloc(1, ssz));
        struct dyld_chained_starts_in_segment *sis = (struct dyld_chained_starts_in_segment *)seg_info_buf[s];
        sis->size = ssz;
        sis->page_size = (uint16_t)PAGE_SZ;
        sis->pointer_format = ptr_fmt;
        sis->segment_offset = seg_fileoff[s];
        sis->max_valid_pointer = 0;
        sis->page_count = npages;

        EncodeSegCtx ectx;
        memset(&ectx, 0, sizeof(ectx));
        ectx.sorted = seg_fix[s];
        ectx.pg_start = pg_start[s];
        ectx.pg_count = pg_count[s];
        ectx.npages = npages_seg[s];
        ectx.seg_data = seg_buf[s];
        ectx.seg_fileoff = seg_fileoff[s];
        ectx.page_starts_out = sis->page_start;
        int et = (seg_nfix[s] > 4096 && max_threads > 1) ? max_threads : 1;
        pool_run(et, encode_seg_pages_worker, &ectx);
        if (ectx.err_flag) {
            fprintf(stderr, "%s\n", ectx.err_msg);
            pool_shutdown();
            return EXIT_UNSUPPORTED;
        }
    }
    for (int s = OSEG_DATA_CONST; s < OSEG_COUNT; s++) {
        free(seg_fix[s]);
        free(pg_start[s]);
        free(pg_count[s]);
        seg_fix[s] = NULL;
        pg_start[s] = pg_count[s] = NULL;
    }

    uint32_t starts_off = 32;
    uint32_t sii_hdr_sz = (uint32_t)align_up(4 + (size_t)out_seg_count * 4, 8);
    uint32_t info_end = sii_hdr_sz;
    for (int s = OSEG_DATA_CONST; s < OSEG_COUNT; s++) {
        if (seg_info_sz[s]) seg_info_off[s] = info_end;
        info_end += seg_info_sz[s];
    }
    uint32_t fix_imports_off = (uint32_t)align_up(starts_off + info_end, 4);
    uint32_t fix_syms_off = fix_imports_off + (uint32_t)imp_tbl_sz;
    uint32_t fix_size = (uint32_t)align_up(fix_syms_off + isym_len, 8);
    t_le_fixups = now_ms() - t_le_tmp;
    t_le_tmp = now_ms();

    /* Overlap immutable body [hdr_pad..body_size) write with trie/locals/syms_copy. */
    BackgroundBodyWriter body_writer = {
        .path = out_path,
        .buffer = image.data,
        .start_offset = (size_t)hdr_pad,
        .end_offset = (size_t)body_size,
        .fd = -1,
        .started = false,
        .joined = false,
        .ok = false,
    };
    if (body_size > hdr_pad + (4u << 20) && max_threads > 1 && !options.fatal_warnings && !options.map) {
        if (pthread_create(&body_writer.thread, NULL, background_body_write_main, &body_writer) == 0)
            body_writer.started = true;
    }

    ExportKey *extdef_keys = ld_need(malloc((size_t)(g_ngsyms + 1) * sizeof(*extdef_keys)));
    int n_extdef = 0;
    for (int i = 0; i < g_ngsyms; i++) {
        const GSym *g = &g_gsyms[i];
        if (g->defined && g->is_ext && !g->is_pext)
            extdef_keys[n_extdef++] = (ExportKey){ g->name, g->len, i };
    }
    double t_ext_s0 = now_ms();
    sort_export_keys(extdef_keys, n_extdef, max_threads);
    double t_ext_sort = now_ms() - t_ext_s0;
    double t_ext_ins0 = now_ms();
    double t_ext_ins = 0, t_ext_bld = 0;

    size_t trie_sz = 8;
    uint8_t *trie_buf = NULL;
    if (n_extdef > 0) {
        TrieArena arena = {0};
        TrieNode *root = trie_new_a(&arena);
        if (n_extdef >= 8192 && max_threads > 1) {
            int max_tasks = 256;
            TrieSubTask *tasks = ld_need(malloc((size_t)max_tasks * sizeof(*tasks)));
            int ntasks = 1;
            tasks[0] = (TrieSubTask){ root, 0, n_extdef, 0 };
            int target_tasks = max_threads * 4;
            int min_chunk = n_extdef / (max_threads * 8);
            if (min_chunk < 512) min_chunk = 512;
            while (ntasks < target_tasks) {
                int best = -1, best_n = min_chunk;
                for (int i = 0; i < ntasks; i++) {
                    int sz = tasks[i].hi - tasks[i].lo;
                    if (sz > best_n && tasks[i].depth < 24) { best_n = sz; best = i; }
                }
                if (best < 0) break;
                TrieSubTask t = tasks[best];
                /* Advance while all keys share the same byte and none end here. */
                uint32_t d = t.depth;
                while (d < 24) {
                    if (extdef_keys[t.lo].len <= d) break;
                    uint8_t b0 = (uint8_t)extdef_keys[t.lo].name[d];
                    bool same = true;
                    for (int k = t.lo + 1; k < t.hi; k++) {
                        if (extdef_keys[k].len <= d || (uint8_t)extdef_keys[k].name[d] != b0) {
                            same = false;
                            break;
                        }
                    }
                    if (!same) break;
                    d++;
                }
                TrieNode *parent = t.node;
                if (d > t.depth) {
                    TrieNode *mid = trie_new_a(&arena);
                    TrieEdge *pe = trie_arena_alloc(&arena, sizeof(TrieEdge), _Alignof(TrieEdge));
                    pe[0] = (TrieEdge){ extdef_keys[t.lo].name + t.depth, d - t.depth, mid };
                    parent->edges = pe;
                    parent->cap_edges = 1;
                    parent->nedges = 1;
                    parent = mid;
                }
                int lo = t.lo;
                while (lo < t.hi && extdef_keys[lo].len == d) {
                    const ExportKey *ek = &extdef_keys[lo];
                    const GSym *g = &g_gsyms[ek->gi];
                    uint32_t eflags = g->is_abs ? EXPORT_SYMBOL_FLAGS_KIND_ABSOLUTE : EXPORT_SYMBOL_FLAGS_KIND_REGULAR;
                    if (g->in_sec_idx >= 0 &&
                        (g_objs[g->obj_idx].secs[g->in_sec_idx].flags & SECTION_TYPE) == S_THREAD_LOCAL_VARIABLES)
                        eflags = EXPORT_SYMBOL_FLAGS_KIND_THREAD_LOCAL;
                    if (g->is_weak_def) eflags |= EXPORT_SYMBOL_FLAGS_WEAK_DEFINITION;
                    parent->is_export = true;
                    parent->vm_offset = g->is_abs ? g->vmaddr : (g->vmaddr - g_base_vm);
                    parent->flags = eflags;
                    lo++;
                }
                /* Count distinct leading bytes at depth d (keys are sorted!). */
                int nsub = 0;
                for (int k = lo; k < t.hi; ) {
                    uint8_t b = (uint8_t)extdef_keys[k].name[d];
                    int j = k + 1;
                    while (j < t.hi && (uint8_t)extdef_keys[j].name[d] == b) j++;
                    nsub++;
                    k = j;
                }
                if (nsub == 0 || ntasks - 1 + nsub > max_tasks) {
                    /* Stop splitting this node; run it as one leaf task. */
                    if (lo >= t.hi) {
                        tasks[best] = tasks[--ntasks];
                        continue;
                    }
                    tasks[best] = (TrieSubTask){ parent, lo, t.hi, d };
                    break;
                }
                TrieEdge *edges = trie_arena_alloc(&arena, (size_t)nsub * sizeof(TrieEdge), _Alignof(TrieEdge));
                parent->edges = edges;
                parent->cap_edges = nsub;
                parent->nedges = nsub;
                int ei = 0, added = 0;
                for (int k = lo; k < t.hi; ) {
                    uint8_t b = (uint8_t)extdef_keys[k].name[d];
                    int j = k + 1;
                    while (j < t.hi && (uint8_t)extdef_keys[j].name[d] == b) j++;
                    /* Compress the maximal common prefix into this edge so the trie matches serial construction. */
                    uint32_t cd = d + 1;
                    while (cd < extdef_keys[k].len) {
                        uint8_t cb = (uint8_t)extdef_keys[k].name[cd];
                        bool same = true;
                        for (int m = k + 1; m < j; m++) {
                            if (extdef_keys[m].len <= cd || (uint8_t)extdef_keys[m].name[cd] != cb) {
                                same = false;
                                break;
                            }
                        }
                        if (!same) break;
                        cd++;
                    }
                    TrieNode *ch = trie_new_a(&arena);
                    edges[ei++] = (TrieEdge){ extdef_keys[k].name + d, cd - d, ch };
                    if (added == 0) {
                        tasks[best] = (TrieSubTask){ ch, k, j, cd };
                        added = 1;
                    } else {
                        tasks[ntasks++] = (TrieSubTask){ ch, k, j, cd };
                        added++;
                    }
                    k = j;
                }
            }
            int nt = ntasks < max_threads ? ntasks : max_threads;
            if (nt > 1) {
                TrieArena *warenas = ld_need(calloc((size_t)nt, sizeof(*warenas)));
                TrieInsertCtx ictx = { extdef_keys, tasks, ntasks, 0, warenas };
                pool_run(nt, trie_insert_worker, &ictx);
                for (int i = 0; i < nt; i++) {
                    TrieChunk *c = warenas[i].head;
                    if (c) {
                        while (c->next) c = c->next;
                        c->next = arena.head;
                        arena.head = warenas[i].head;
                    }
                }
                free(warenas);
            } else if (ntasks > 0) {
                for (int i = 0; i < ntasks; i++)
                    trie_insert_range(&arena, tasks[i].node, extdef_keys, tasks[i].lo, tasks[i].hi, tasks[i].depth);
            }
            free(tasks);
        } else {
            trie_insert_range(&arena, root, extdef_keys, 0, n_extdef, 0);
        }
        t_ext_ins = now_ms() - t_ext_ins0;
        double t_ext_bld0 = now_ms();
        trie_buf = build_export_trie(root, &trie_sz, n_extdef * 2 + 16, max_threads);
        t_ext_bld = now_ms() - t_ext_bld0;
        trie_arena_free(&arena);
    } else {
        trie_buf = ld_need(calloc(1, 8));
    }

    uint64_t linkedit_off = body_size;
    uint64_t linkedit_vm = seg_vm[OSEG_COUNT - 1] + seg_vmsz[OSEG_COUNT - 1];
    uint32_t fix_off = (uint32_t)linkedit_off;
    uint32_t trie_off = fix_off + fix_size;
    uint32_t symtab_off = trie_off + (uint32_t)trie_sz;
    t_le_trie = now_ms() - t_le_tmp;
    t_le_tmp = now_ms();

    bool emit_debug_map = false;
    if (!options.no_debug) {
        for (int oi = 0; oi < g_nobjs; oi++) {
            if (g_objs[oi].has_dwarf) { emit_debug_map = true; break; }
        }
    }

    OutSymBuf osb = {0};
    osb.str_cap = (size_t)((n_extdef + nimports) * 32 + 4096);
    osb.str = ld_need(malloc(osb.str_cap));
    osb.str[0] = 0;
    osb.str_len = 1;

    /* 1. Local non-STAB symbols: N_PEXT (always needed for zero-valued N_GSYM)
     *    and non-temporary, non-linker-private locals when !-x. */
    double t_pext_sort = 0, t_pext_emit = 0, t_loc_emit = 0;
    if (!options.no_locals || emit_debug_map) {
        double tp0 = now_ms();
        ExportKey *pext_keys = ld_need(malloc((size_t)(g_ngsyms + 1) * sizeof(*pext_keys)));
        int n_pext = 0;
        for (int i = 0; i < g_ngsyms; i++) {
            const GSym *g = &g_gsyms[i];
            if (g->defined && g->is_ext && g->is_pext && g->name[0] && !g->is_objc_stub)
                pext_keys[n_pext++] = (ExportKey){ g->name, g->len, i };
        }
        sort_export_keys(pext_keys, n_pext, max_threads);
        t_pext_sort = now_ms() - tp0;
        tp0 = now_ms();
        emit_gsym_keys(&osb, pext_keys, n_pext, true, max_threads);
        t_pext_emit = now_ms() - tp0;
        free(pext_keys);
    }
    if (!options.no_locals) {
        double tl0 = now_ms();
        int loc_threads = (g_nobjs >= 64 && max_threads > 1) ? max_threads : 1;
        if (loc_threads > g_nobjs) loc_threads = g_nobjs;
        if (loc_threads <= 1) {
            for (int oi = 0; oi < g_nobjs; oi++) {
                const InObj *obj = &g_objs[oi];
                for (uint32_t j = 0; j < obj->nsyms; j++) {
                    const struct nlist_64 *nl = &obj->syms[j];
                    if (nl->n_type & (N_EXT | N_STAB)) continue;
                    if ((nl->n_type & N_TYPE) != N_SECT || !nl->n_sect || nl->n_sect > obj->nsecs) continue;
                    const char *name = ld_map_name(obj, nl->n_un.n_strx);
                    if (!name || !*name || ld_map_temporary(name) || stab_is_linker_private(name)) continue;
                    const InSec *in = &obj->secs[nl->n_sect - 1];
                    if (in->out_sec_idx < 0) continue;
                    const OutSec *out = &g_osecs[in->out_sec_idx];
                    uint64_t delta = nl->n_value - in->orig_addr;
                    if (delta >= in->size || in->out_off > out->size || delta >= out->size - in->out_off)
                        continue;
                    osb_push_sym(&osb, osb_add_str(&osb, name), N_SECT, out->out_sect_1based, 0,
                                 out->vmaddr + in->out_off + delta);
                }
            }
        } else {
            OutSymBuf *workers = ld_need(calloc((size_t)loc_threads, sizeof(*workers)));
            for (int t = 0; t < loc_threads; t++) {
                workers[t].str_cap = 4096;
                workers[t].str = ld_need(malloc(4096));
                workers[t].str[0] = 0;
                workers[t].str_len = 1;
            }
            pool_run(loc_threads, locals_emit_worker, workers);
            osb_merge_workers(&osb, workers, loc_threads);
        }
        t_loc_emit = now_ms() - tl0;
    }

    /* 2. STABS debug map entries (N_SO / N_OSO / N_BNSYM / N_FUN / N_ENSYM / N_GSYM / N_STSYM). */
    t_le_locals = now_ms() - t_le_tmp;
    t_le_tmp = now_ms();
    if (emit_debug_map) {
        StabCache base_cache;
        stab_cache_init(&base_cache);
        bool emitted_any = false;
        int stab_threads = (g_nobjs >= 64 && max_threads > 1) ? max_threads : 1;
        if (stab_threads > g_nobjs) stab_threads = g_nobjs;
        if (stab_threads <= 1) {
            for (int oi = 0; oi < g_nobjs; oi++) {
                stab_emit_obj(&osb, &base_cache, oi, &emitted_any);
            }
        } else {
            StabWorkerOut *workers = ld_need(calloc((size_t)stab_threads, sizeof(*workers)));
            for (int t = 0; t < stab_threads; t++) {
                workers[t].osb.str_cap = 4096;
                workers[t].osb.str = ld_need(malloc(4096));
                workers[t].osb.str[0] = 0;
                workers[t].osb.str_len = 1;
            }
            StabEmitCtx sctx = { &base_cache, workers };
            pool_run(stab_threads, stab_emit_worker, &sctx);
            OutSymBuf *wo_arr = ld_need(malloc((size_t)stab_threads * sizeof(*wo_arr)));
            for (int t = 0; t < stab_threads; t++) {
                wo_arr[t] = workers[t].osb;
                if (workers[t].emitted_any) emitted_any = true;
            }
            free(workers);
            osb_merge_workers(&osb, wo_arr, stab_threads);
        }
        if (emitted_any) osb_push_sym(&osb, 0, N_SO, 1, 0, 0);
    }

    uint32_t n_local_syms = osb.count;
    t_le_stab = now_ms() - t_le_tmp;
    t_le_tmp = now_ms();

    /* 3. External defined symbols. */
    emit_gsym_keys(&osb, extdef_keys, n_extdef, false, max_threads);
    free(extdef_keys);
    extdef_keys = NULL;

    /* 4. Undefined import symbols. */
    int *imp_to_outsym = ld_need(calloc((size_t)(nimports ? nimports : 1), sizeof(int)));
    for (int k = 0; k < nimports; k++) {
        const GSym *g = &g_gsyms[imp_gis[k]];
        imp_to_outsym[k] = (int)osb.count;
        uint16_t desc = (uint16_t)(g_dylibs[g->dylib_table_idx].ord << 8);
        if (imp_weak[k]) desc |= N_WEAK_REF;
        osb_push_sym(&osb, osb_add_str_len(&osb, g->name, g->len), N_EXT | N_UNDF, 0, desc, 0);
    }
    free(imp_gis);
    imp_gis = NULL;

    uint32_t n_out_syms = osb.count;
    struct nlist_64 *out_syms = osb.data;
    char *ostr = osb.str;
    size_t ostr_len = osb.str_len;
    size_t ostr_cap = osb.str_cap;
    uint32_t ostr_padded = (uint32_t)align_up(ostr_len, 8);
    while (ostr_len < ostr_padded) {
        if (ostr_len >= ostr_cap) { ostr_cap *= 2; ostr = ld_need(realloc(ostr, ostr_cap)); }
        ostr[ostr_len++] = 0;
    }

    uint32_t n_ind = (uint32_t)(nstubs + ngot);
    uint32_t *ind_syms = ld_need(calloc(n_ind ? n_ind : 1, sizeof(uint32_t)));
    for (int i = 0; i < g_ngsyms; i++) {
        if (g_gsyms[i].stub_slot >= 0) {
            ind_syms[g_gsyms[i].stub_slot] = g_gsyms[i].import_idx >= 0
                ? (uint32_t)imp_to_outsym[g_gsyms[i].import_idx] : INDIRECT_SYMBOL_LOCAL;
        }
        if (g_gsyms[i].got_slot >= 0) {
            ind_syms[nstubs + g_gsyms[i].got_slot] =
                (!g_gsyms[i].defined && g_gsyms[i].import_idx >= 0)
                    ? (uint32_t)imp_to_outsym[g_gsyms[i].import_idx]
                    : INDIRECT_SYMBOL_LOCAL;
        }
    }
    for (int oi = 0; oi < g_nobjs; oi++) {
        const InObj *obj = &g_objs[oi];
        for (int k = 0; k < obj->nlgots; k++) {
            ind_syms[nstubs + obj->lgots[k].got_slot] = INDIRECT_SYMBOL_LOCAL;
        }
    }
    g_osecs[sec_stubs].reserved1 = 0;
    g_osecs[sec_got].reserved1 = (uint32_t)nstubs;

    uint64_t payload = linkedit_off + fix_size + trie_sz +
                       (uint64_t)n_out_syms * sizeof(struct nlist_64) +
                       (uint64_t)n_ind * 4 + ostr_len;
    if (payload > UINT32_MAX - PAGE_SZ) {
        fprintf(stderr, "UNSUPPORTED: linkedit exceeds 32-bit file offsets\n");
        free(extdef_keys);
        free(imp_to_outsym);
        free(trie_buf);
        free(ostr);
        free(out_syms);
        free(ind_syms);
        return EXIT_UNSUPPORTED;
    }
    uint32_t ind_off = symtab_off + n_out_syms * (uint32_t)sizeof(struct nlist_64);
    uint32_t strtab_off = (uint32_t)align_up(ind_off + n_ind * 4, 8);
    uint32_t cs_off = (uint32_t)align_up(strtab_off + ostr_padded, 16);

    const char *sl = strrchr(out_path, '/');
    const char *ident = options.identifier ? options.identifier : (sl ? sl + 1 : out_path);
    uint32_t ident_len = (uint32_t)strlen(ident) + 1;
    uint32_t cs_size = 16; /* placeholder; cs_sign_macho computes final size and patches header */
    uint32_t total_sz = cs_off + cs_size;
    uint32_t linkedit_sz = total_sz - (uint32_t)linkedit_off;
    uint32_t linkedit_vmsz = (uint32_t)align_up(linkedit_sz, PAGE_SZ);

    /* Join background body writer before ld_reserve_image may realloc/move image.data. */
    background_body_write_join(&body_writer);

    /* Ensure headroom for the ad-hoc signature so cs_sign_macho_inplace succeeds. */
    size_t cs_headroom = (size_t)((total_sz >> 7) + 65536);
    if (cs_headroom > (size_t)UINT32_MAX - total_sz) cs_headroom = 0;
    if (!ld_reserve_image(&image, (size_t)total_sz + cs_headroom, body_size)) {
        background_body_write_abort(&body_writer);
        fprintf(stderr, "rapid-ld: cannot allocate linkedit\n");
        free(extdef_keys);
        free(imp_to_outsym);
        free(trie_buf);
        free(ostr);
        free(out_syms);
        free(ind_syms);
        return 2;
    }
    /* Only the header and UUID pass still need segment views. */
    seg_buf[OSEG_TEXT] = image.data;
    uint8_t *linkedit_buf = image.data + linkedit_off;
    uint8_t *fix_buf = linkedit_buf + (fix_off - linkedit_off);
    struct dyld_chained_fixups_header *fh = (struct dyld_chained_fixups_header *)fix_buf;
    fh->fixups_version = 0;
    fh->starts_offset = starts_off;
    fh->imports_offset = fix_imports_off;
    fh->symbols_offset = fix_syms_off;
    fh->imports_count = (uint32_t)total_imp_entries;
    fh->imports_format = need_addend ? DYLD_CHAINED_IMPORT_ADDEND : DYLD_CHAINED_IMPORT;
    fh->symbols_format = 0;
    struct dyld_chained_starts_in_image *sii = (struct dyld_chained_starts_in_image *)(fix_buf + starts_off);
    sii->seg_count = (uint32_t)out_seg_count;
    for (int s = OSEG_DATA_CONST; s < OSEG_COUNT; s++) {
        if (!seg_info_sz[s]) continue;
        sii->seg_info_offset[seg_index[s]] = seg_info_off[s];
        memcpy(fix_buf + starts_off + seg_info_off[s], seg_info_buf[s], seg_info_sz[s]);
    }
    memcpy(fix_buf + fix_imports_off, imp_tbl, imp_tbl_sz);
    memcpy(fix_buf + fix_syms_off, isym_buf, isym_len);
    memcpy(linkedit_buf + (trie_off - linkedit_off), trie_buf, trie_sz);
    memcpy(linkedit_buf + (symtab_off - linkedit_off), out_syms, n_out_syms * sizeof(struct nlist_64));
    memcpy(linkedit_buf + (ind_off - linkedit_off), ind_syms, n_ind * 4);
    memcpy(linkedit_buf + (strtab_off - linkedit_off), ostr, ostr_padded);
    /* extdef_keys already freed after emit_gsym_keys */
    free(imp_to_outsym);
    free(trie_buf);
    free(ostr);
    free(out_syms);
    free(ind_syms);

    uint8_t *lc_p = seg_buf[OSEG_TEXT] + sizeof(struct mach_header_64);
    uint32_t ncmds = 0;

    if (!is_dylib) {
        struct segment_command_64 pz = {0};
        pz.cmd = LC_SEGMENT_64;
        pz.cmdsize = sizeof(pz);
        strncpy(pz.segname, "__PAGEZERO", 16);
        pz.vmsize = EXEC_BASE_VM;
        memcpy(lc_p, &pz, sizeof(pz));
        lc_p += sizeof(pz);
        ncmds++;
    }

    for (int s = 0; s < OSEG_COUNT; s++) {
        if (!seg_present[s]) continue;
        struct segment_command_64 sc = {0};
        sc.cmd = LC_SEGMENT_64;
        sc.cmdsize = sizeof(sc) + (uint32_t)seg_nsects[s] * sizeof(struct section_64);
        strncpy(sc.segname, g_segnames[s], 16);
        sc.vmaddr = seg_vm[s];
        sc.vmsize = seg_vmsz[s];
        /* A dirty segment with only zero-fill takes no place in the file. */
        sc.fileoff = s == OSEG_DATA_DIRTY && !seg_filesz[s] && seg_vmsz[s] ? 0 : seg_fileoff[s];
        sc.filesize = seg_filesz[s];
        sc.maxprot = sc.initprot = VM_PROT_READ | (s == OSEG_TEXT ? VM_PROT_EXECUTE : VM_PROT_WRITE);
        sc.nsects = (uint32_t)seg_nsects[s];
        if (s == OSEG_DATA_CONST) sc.flags = SG_READ_ONLY;
        memcpy(lc_p, &sc, sizeof(sc));
        lc_p += sizeof(sc);
        if (s >= OSEG_DATA) {
            for (int ord = 0; ord <= 4; ord++) {
                for (int i = 0; i < g_nosecs; i++) {
                    const OutSec *o = &g_osecs[i];
                    if ((int)o->seg != s || data_sec_order(o->flags) != ord) continue;
                    struct section_64 sh = {0};
                    strncpy(sh.sectname, o->sectname, 16);
                    strncpy(sh.segname, o->segname, 16);
                    sh.addr = o->vmaddr;
                    sh.size = o->size;
                    sh.offset = o->is_zerofill ? 0 : (uint32_t)o->fileoff;
                    sh.align = o->align_p2;
                    sh.flags = o->flags;
                    sh.reserved1 = o->reserved1;
                    sh.reserved2 = o->reserved2;
                    memcpy(lc_p, &sh, sizeof(sh));
                    lc_p += sizeof(sh);
                }
            }
        } else {
            for (int pass = 0; pass < 2; pass++) {
                for (int i = 0; i < g_nosecs; i++) {
                    const OutSec *o = &g_osecs[i];
                    if ((int)o->seg != s) continue;
                    if ((pass == 0) == o->is_zerofill) continue;
                    struct section_64 sh = {0};
                    strncpy(sh.sectname, o->sectname, 16);
                    strncpy(sh.segname, o->segname, 16);
                    sh.addr = o->vmaddr;
                    sh.size = o->size;
                    sh.offset = o->is_zerofill ? 0 : (uint32_t)o->fileoff;
                    sh.align = o->align_p2;
                    sh.flags = o->flags;
                    sh.reserved1 = o->reserved1;
                    sh.reserved2 = o->reserved2;
                    memcpy(lc_p, &sh, sizeof(sh));
                    lc_p += sizeof(sh);
                }
            }
        }
        ncmds++;
    }

    struct segment_command_64 lsc = {0};
    lsc.cmd = LC_SEGMENT_64;
    lsc.cmdsize = sizeof(lsc);
    strncpy(lsc.segname, "__LINKEDIT", 16);
    lsc.vmaddr = linkedit_vm;
    lsc.vmsize = linkedit_vmsz;
    lsc.fileoff = linkedit_off;
    lsc.filesize = linkedit_sz;
    lsc.maxprot = VM_PROT_READ;
    lsc.initprot = VM_PROT_READ;
    memcpy(lc_p, &lsc, sizeof(lsc));
    lc_p += sizeof(lsc);
    ncmds++;

    if (is_dylib) {
        uint32_t idsz = (uint32_t)id_dylib_sz;
        struct dylib_command dc = {0};
        dc.cmd = LC_ID_DYLIB;
        dc.cmdsize = idsz;
        dc.dylib.name.offset = sizeof(dc);
        dc.dylib.timestamp = 1;
        dc.dylib.current_version = options.current_version;
        dc.dylib.compatibility_version = options.compatibility_version;
        memcpy(lc_p, &dc, sizeof(dc));
        strcpy((char *)(lc_p + sizeof(dc)), install_name);
        lc_p += idsz;
        ncmds++;
    }

    struct linkedit_data_command lcf = { LC_DYLD_CHAINED_FIXUPS, sizeof(lcf), fix_off, fix_size };
    memcpy(lc_p, &lcf, sizeof(lcf)); lc_p += sizeof(lcf); ncmds++;
    struct linkedit_data_command lct = { LC_DYLD_EXPORTS_TRIE, sizeof(lct), trie_off, (uint32_t)trie_sz };
    memcpy(lc_p, &lct, sizeof(lct)); lc_p += sizeof(lct); ncmds++;
    struct symtab_command lcst = { LC_SYMTAB, sizeof(lcst), symtab_off, n_out_syms, strtab_off, ostr_padded };
    memcpy(lc_p, &lcst, sizeof(lcst)); lc_p += sizeof(lcst); ncmds++;
    struct dysymtab_command lcds = {0};
    lcds.cmd = LC_DYSYMTAB;
    lcds.cmdsize = sizeof(lcds);
    lcds.ilocalsym = 0;
    lcds.nlocalsym = n_local_syms;
    lcds.iextdefsym = n_local_syms;
    lcds.nextdefsym = (uint32_t)n_extdef;
    lcds.iundefsym = n_local_syms + (uint32_t)n_extdef;
    lcds.nundefsym = (uint32_t)nimports;
    lcds.indirectsymoff = ind_off;
    lcds.nindirectsyms = n_ind;
    memcpy(lc_p, &lcds, sizeof(lcds));
    lc_p += sizeof(lcds);
    ncmds++;

    if (!is_dylib) {
        const char *dyldp = "/usr/lib/dyld";
        uint32_t dyl_sz = (uint32_t)align_up(sizeof(struct dylinker_command) + strlen(dyldp) + 1, 8);
        struct dylinker_command lcdl = { LC_LOAD_DYLINKER, dyl_sz, { sizeof(struct dylinker_command) } };
        memcpy(lc_p, &lcdl, sizeof(lcdl));
        strcpy((char *)(lc_p + sizeof(lcdl)), dyldp);
        lc_p += dyl_sz;
        ncmds++;
    }

    struct uuid_command lcu = { LC_UUID, sizeof(lcu), {0} };
    uint8_t *uuid_lc_ptr = lc_p;
    size_t uuid_offset = (size_t)(lc_p - seg_buf[OSEG_TEXT]) + offsetof(struct uuid_command, uuid);
    if (!no_uuid) {
        memcpy(lc_p, &lcu, sizeof(lcu));
        lc_p += sizeof(lcu);
        ncmds++;
    }

    struct build_version_command lcbv = {
        LC_BUILD_VERSION, sizeof(lcbv), options.platform->number,
        options.minimum_os, options.sdk_version, 0
    };
    memcpy(lc_p, &lcbv, sizeof(lcbv));
    lc_p += sizeof(lcbv);
    ncmds++;

    if (!is_dylib) {
        struct entry_point_command lcep = { LC_MAIN, sizeof(lcep), entry_off, options.stack_size };
        memcpy(lc_p, &lcep, sizeof(lcep));
        lc_p += sizeof(lcep);
        ncmds++;
    }

    bool reexports = false;
    for (int d = 0; d < n_out_dylibs; d++) {
        const DylibEntry *de = &g_dylibs[out_dylib_idx[d]];
        uint32_t dsz = (uint32_t)align_up(sizeof(struct dylib_command) + strlen(de->install_name) + 1, 8);
        struct dylib_command dc = {0};
        dc.cmd = de->use & LD_USE_REEXPORT ? LC_REEXPORT_DYLIB : dylib_weak(de) ? LC_LOAD_WEAK_DYLIB :
                 de->use & LD_USE_UPWARD ? LC_LOAD_UPWARD_DYLIB : LC_LOAD_DYLIB;
        if (de->use & LD_USE_REEXPORT) reexports = true;
        dc.cmdsize = dsz;
        dc.dylib.name.offset = sizeof(dc);
        dc.dylib.timestamp = 2;
        dc.dylib.current_version = de->current_version;
        dc.dylib.compatibility_version = de->compat_version;
        memcpy(lc_p, &dc, sizeof(dc));
        strcpy((char *)(lc_p + sizeof(dc)), de->install_name);
        lc_p += dsz;
        ncmds++;
    }

    for (size_t r = 0; r < options.rpaths.count; r++) {
        uint32_t rsz = (uint32_t)align_up(sizeof(struct rpath_command) + strlen(options.rpaths.data[r]) + 1, 8);
        struct rpath_command rc = { LC_RPATH, rsz, { sizeof(struct rpath_command) } };
        memcpy(lc_p, &rc, sizeof(rc));
        strcpy((char *)(lc_p + sizeof(rc)), options.rpaths.data[r]);
        lc_p += rsz;
        ncmds++;
    }

    if (is_dylib) {
        for (size_t c = 0; c < options.allowable_clients.count; c++) {
            const char *client = options.allowable_clients.data[c];
            uint32_t csz = (uint32_t)align_up(sizeof(struct sub_client_command) + strlen(client) + 1, 8);
            struct sub_client_command sc = { LC_SUB_CLIENT, csz, { sizeof(struct sub_client_command) } };
            memcpy(lc_p, &sc, sizeof(sc));
            strcpy((char *)(lc_p + sizeof(sc)), client);
            lc_p += csz;
            ncmds++;
        }
    }

    struct linkedit_data_command lccs = { LC_CODE_SIGNATURE, sizeof(lccs), cs_off, cs_size };
    memcpy(lc_p, &lccs, sizeof(lccs));
    lc_p += sizeof(lccs);
    ncmds++;

    uint32_t sizeofcmds = (uint32_t)(lc_p - (seg_buf[OSEG_TEXT] + sizeof(struct mach_header_64)));
    if (sizeof(struct mach_header_64) + sizeofcmds + spare > hdr_pad) {
        background_body_write_abort(&body_writer);
        fprintf(stderr, "rapid-ld: header overflow (%zu > %llu)\n",
                sizeof(struct mach_header_64) + sizeofcmds, (unsigned long long)hdr_pad);
        pool_shutdown();
        return 1;
    }

    bool weak_exports = false;
    for (int i = 0; i < g_ngsyms; i++) {
        const GSym *g = &g_gsyms[i];
        if (g->defined && g->is_weak_def && g->is_ext && !g->is_pext) weak_exports = true;
    }
    uint32_t mh_flags = MH_NOUNDEFS | MH_DYLDLINK | MH_TWOLEVEL;
    if (weak_exports) mh_flags |= MH_WEAK_DEFINES | MH_BINDS_TO_WEAK;
    if (!is_dylib) mh_flags |= MH_PIE;
    else if (!reexports) mh_flags |= MH_NO_REEXPORTED_DYLIBS;
    if (options.application_extension) mh_flags |= MH_APP_EXTENSION_SAFE;
    if (has_tlv) mh_flags |= MH_HAS_TLV_DESCRIPTORS;
    struct mach_header_64 mh = {
        MH_MAGIC_64, CPU_TYPE_ARM64, CPU_SUBTYPE_ARM64_ALL,
        is_dylib ? MH_DYLIB : MH_EXECUTE,
        ncmds, sizeofcmds, mh_flags, 0
    };
    memcpy(seg_buf[OSEG_TEXT], &mh, sizeof(mh));

    uint8_t *cs_pre_done = NULL;
    uint8_t *cs_pre_digs = NULL;
    size_t cs_pre_count = 0;
    if (!content_uuid && !no_uuid) {
        t_le_syms = now_ms() - t_le_tmp;
        t_le_tmp = now_ms();
        size_t text_body_len = (size_t)(seg_filesz[OSEG_TEXT] - hdr_pad);
        uint32_t nchunks = (uint32_t)((text_body_len + UUID_CHUNK_SZ - 1) / UUID_CHUNK_SZ);
        if (nchunks == 0) nchunks = 1;
        size_t sp = options.sign_page ? (size_t)options.sign_page : 16384;
        if ((sp == 4096 || sp == 16384) && seg_filesz[OSEG_TEXT] >= (1u << 20)) {
            cs_pre_count = (size_t)(seg_filesz[OSEG_TEXT] / sp);
            cs_pre_done = ld_need(calloc(cs_pre_count, 1));
            cs_pre_digs = ld_need(malloc(cs_pre_count * CC_SHA256_DIGEST_LENGTH));
        }
        uint8_t *chunk_digs = ld_need(malloc((size_t)nchunks * CC_SHA256_DIGEST_LENGTH));
        UuidHashCtx uctx_p = {
            seg_buf[OSEG_TEXT], (size_t)hdr_pad, (size_t)seg_filesz[OSEG_TEXT],
            chunk_digs, cs_pre_done, cs_pre_digs, cs_pre_count, sp, nchunks, 0
        };
        int ut = nchunks < (uint32_t)max_threads ? (int)nchunks : max_threads;
        pool_run(ut, uuid_hash_worker, &uctx_p);
        uint8_t dig[CC_SHA256_DIGEST_LENGTH];
        CC_SHA256_CTX fctx;
        CC_SHA256_Init(&fctx);
        CC_SHA256_Update(&fctx, chunk_digs, (CC_LONG)((size_t)nchunks * CC_SHA256_DIGEST_LENGTH));
        CC_SHA256_Update(&fctx, ident, ident_len);
        CC_SHA256_Final(dig, &fctx);
        free(chunk_digs);
        memcpy(lcu.uuid, dig, 16);
        memcpy(uuid_lc_ptr, &lcu, sizeof(lcu));
        t_le_uuid = now_ms() - t_le_tmp;
    }
    double t_linkedit = now_ms() - t0;

    /* 6. Ad-hoc SHA-256 Code Signature via codesign.h (4KB/16KB pages + optional XML/DER entitlements) */
    t0 = now_ms();
    uint8_t *ent_buf = NULL;
    size_t ent_len = 0;
    if (options.entitlements) {
        ent_buf = read_file_bytes(options.entitlements, &ent_len);
        if (!ent_buf || ent_len == 0) {
            background_body_write_abort(&body_writer);
            fprintf(stderr, "rapid-ld: cannot read entitlements plist %s\n", options.entitlements);
            free(ent_buf);
            pool_shutdown();
            return 2;
        }
    }

    uint8_t *unsigned_img = image.data;
    if (content_uuid) {
        MtStatus status = mt_uuid((MtBytes){unsigned_img, total_sz}, unsigned_img + uuid_offset);
        if (status != MT_OK) {
            background_body_write_abort(&body_writer);
            fprintf(stderr, "rapid-ld: UUID generation failed: %s\n", mt_status_string(status));
            free(ent_buf);
            return 2;
        }
    }

    CsOptions cs_opts;
    memset(&cs_opts, 0, sizeof(cs_opts));
    cs_opts.identifier = ident;
    cs_opts.page_size = options.sign_page;
    cs_opts.version = 0x20400u;
    if (ent_buf && ent_len > 0) {
        cs_opts.entitlements_xml = (CsBytes){ ent_buf, ent_len };
    }
    uint8_t *signed_img = NULL;
    size_t signed_sz = 0;
    bool signed_inplace = false;
    CsStatus cs_st = cs_sign_macho_inplace_prehashed(unsigned_img, (size_t)total_sz, image.capacity,
                                                     &cs_opts, cs_pre_done, cs_pre_digs, cs_pre_count,
                                                     &signed_sz);
    free(cs_pre_done);
    free(cs_pre_digs);
    if (cs_st == CS_OK) {
        signed_img = unsigned_img;
        signed_inplace = true;
    } else if (cs_st == CS_NO_MEMORY) {
        cs_st = cs_sign_macho((CsBytes){ unsigned_img, (size_t)total_sz }, &cs_opts,
                              &signed_img, &signed_sz);
        ld_free_image(&image);
    } else {
        ld_free_image(&image);
    }
    free(ent_buf);
    if (cs_st != CS_OK) {
        background_body_write_abort(&body_writer);
        if (signed_inplace) ld_free_image(&image);
        else free(signed_img);
        fprintf(stderr, "rapid-ld: codesign failed: %s\n", cs_status_string(cs_st));
        pool_shutdown();
        return 1;
    }
    double t_cs = now_ms() - t0;

    if (map_path && !ld_emit_map(map_path, out_path)) {
        if (signed_inplace) ld_free_image(&image);
        else free(signed_img);
        return 2;
    }

    if (options.fatal_warnings && ld_warnings()) {
        fputs("rapid-ld: warnings are failures here (-fatal_warnings)\n", stderr);
        if (signed_inplace) ld_free_image(&image);
        else free(signed_img);
        pool_shutdown();
        return LD_EXIT_FAILED;
    }

    /* 7. Output file write */
    t0 = now_ms();
    int out_fd = -1;
    bool write_failed = false;
    const size_t chunk_size = 4u << 20;
    if (body_writer.ok && body_writer.fd >= 0 && signed_sz >= (size_t)body_size && (size_t)hdr_pad <= signed_sz) {
        out_fd = body_writer.fd;
        body_writer.fd = -1;
        /* Write header [0..hdr_pad) and tail [body_size..signed_sz). */
        size_t header_written = 0;
        while (header_written < (size_t)hdr_pad) {
            ssize_t written = pwrite(out_fd, signed_img + header_written,
                                     (size_t)hdr_pad - header_written, (off_t)header_written);
            if (written < 0 && errno == EINTR) continue;
            if (written <= 0) { write_failed = true; break; }
            header_written += (size_t)written;
        }
        size_t tail_size = signed_sz - (size_t)body_size;
        if (!write_failed && tail_size > 0) {
            if (tail_size >= (4u << 20) && max_threads > 1) {
                size_t chunk_count = (tail_size + chunk_size - 1) / chunk_size;
                int max_write_threads = max_threads < 8 ? max_threads : 8;
                int write_threads = chunk_count < (size_t)max_write_threads ? (int)chunk_count : max_write_threads;
                PwriteCtx write_ctx = { out_fd, signed_img, (size_t)body_size, tail_size, chunk_size, 0, 0 };
                pool_run(write_threads, pwrite_worker, &write_ctx);
                write_failed = write_ctx.err != 0;
            } else {
                size_t tail_written = 0;
                while (tail_written < tail_size) {
                    ssize_t written = pwrite(out_fd, signed_img + body_size + tail_written,
                                             tail_size - tail_written, (off_t)(body_size + tail_written));
                    if (written < 0 && errno == EINTR) continue;
                    if (written <= 0) { write_failed = true; break; }
                    tail_written += (size_t)written;
                }
            }
        }
    } else {
        background_body_write_abort(&body_writer);
        unlink(out_path);
        out_fd = open(out_path, O_WRONLY | O_CREAT | O_TRUNC, 0755);
        if (out_fd < 0) {
            fprintf(stderr, "rapid-ld: cannot create %s\n", out_path);
            if (signed_inplace) ld_free_image(&image);
            else free(signed_img);
            pool_shutdown();
            return 2;
        }
        if (signed_sz >= (4u << 20) && max_threads > 1) {
#ifdef F_PREALLOCATE
            fstore_t fs = {
                .fst_flags = F_ALLOCATECONTIG,
                .fst_posmode = F_PEOFPOSMODE,
                .fst_offset = 0,
                .fst_length = (off_t)signed_sz,
            };
            if (fcntl(out_fd, F_PREALLOCATE, &fs) == -1) {
                fs.fst_flags = F_ALLOCATEALL;
                (void)fcntl(out_fd, F_PREALLOCATE, &fs);
            }
#endif
        }
        if (signed_sz >= (4u << 20) && max_threads > 1 && ftruncate(out_fd, (off_t)signed_sz) == 0) {
            size_t chunk_count = (signed_sz + chunk_size - 1) / chunk_size;
            int max_write_threads = max_threads < 8 ? max_threads : 8;
            int write_threads = chunk_count < (size_t)max_write_threads ? (int)chunk_count : max_write_threads;
            PwriteCtx write_ctx = { out_fd, signed_img, 0, signed_sz, chunk_size, 0, 0 };
            pool_run(write_threads, pwrite_worker, &write_ctx);
            write_failed = write_ctx.err != 0;
        } else {
            size_t written = 0;
            while (written < signed_sz) {
                size_t chunk = signed_sz - written;
                if (chunk > (1u << 26)) chunk = 1u << 26;
                ssize_t w = write(out_fd, signed_img + written, chunk);
                if (w < 0 && errno == EINTR) continue;
                if (w <= 0) { write_failed = true; break; }
                written += (size_t)w;
            }
        }
    }
    if (write_failed) {
        close(out_fd);
        if (signed_inplace) ld_free_image(&image);
        else free(signed_img);
        fprintf(stderr, "rapid-ld: write failed\n");
        pool_shutdown();
        return 2;
    }
    int close_status = close(out_fd);
    if (signed_inplace) ld_free_image(&image);
    else free(signed_img);
    if (close_status) {
        fprintf(stderr, "rapid-ld: cannot finish writing %s\n", out_path);
        return 2;
    }
    double t_write = now_ms() - t0;
    if (cache.writable) {
        double start = now_ms();
        if (!object_cache_publish(&cache, (size_t)ninputs))
            ld_warn(&options, "could not update object cache %s", options.object_cache);
        if (options.stats)
            fprintf(stderr, "  object_cache_hits=%zu object_cache_misses=%zu cache_write=%.2fms\n",
                    cache.hits, cache.misses, now_ms() - start);
    }

    if (options.stats) {
        fprintf(stderr,
                "stats: threads=%d objs=%d gsyms=%d fixups=%zu out_bytes=%zu "
                "symmap_mmap=%.2fms input_load=%.2fms archive_pull=%.2fms "
                "sym_resolve=%.2fms layout=%.2fms copy_reloc=%.2fms "
                "linkedit=%.2fms codesign=%.2fms write_total=%.2fms total=%.2fms\n",
                work_threads, g_nobjs, g_ngsyms, total_fixups, signed_sz,
                t_symmap, t_input, t_ar, t_res, t_layout, t_reloc,
                t_linkedit, t_cs, t_write, now_ms() - t_start);
        fprintf(stderr, "  input_detail: parse=%.2fms reserve=%.2fms scatter=%.2fms "
                        "shard_merge=%.2fms finalize=%.2fms extract=%.2fms strip_common=%.2fms\n",
                t_in_parse, t_in_merge, t_in_scatter, t_in_shard, t_in_fin, t_pull, t_ar - t_pull);
        fprintf(stderr, "  linkedit_detail: fixups=%.2fms trie=%.2fms(sort=%.2f,ins=%.2f,bld=%.2f) locals=%.2fms(ps=%.2f,pe=%.2f,lo=%.2f) "
                        "stab=%.2fms syms_copy=%.2fms uuid=%.2fms\n",
                t_le_fixups, t_le_trie, t_ext_sort, t_ext_ins, t_ext_bld,
                t_le_locals, t_pext_sort, t_pext_emit, t_loc_emit,
                t_le_stab, t_le_syms, t_le_uuid);
    }

    pool_shutdown();
    return 0;
}
