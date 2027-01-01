#ifndef RAPIDC_BUILD_CACHE_H
#define RAPIDC_BUILD_CACHE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct { uint8_t bytes[32]; } BCDigest;
typedef struct { const void *data; size_t size; } BCBytes;
typedef enum {
    BC_OK, BC_MISS, BC_CORRUPT, BC_TOO_LARGE, BC_INVALID, BC_NOMEM, BC_IO
} BCResult;

BCDigest bc_sha256(const void *data, size_t size);
void bc_hex(BCDigest digest, char hex[65]);

/* The build configuration covers compiler version, target triple, flags,
 * SDK and any other inputs that affect code generation. Use exact source
 * bytes for outputs carrying line numbers, comments or debug information.
 * Input names must be nonempty and unique. Their order does not matter. */
typedef struct {
    const char *name;
    BCDigest digest;
} BCKeyInput;

BCResult bc_make_key(const char *identity, BCDigest source, BCDigest configuration,
                     const BCKeyInput *inputs, size_t count, BCDigest *out);

typedef struct BuildCache BuildCache;
typedef struct {
    BCBytes object, rapidmod, swiftinterface;
    BCDigest dependency_hash;
    void *storage; /* owned only for bundles returned by bc_get or bc_peek */
} BCArtifacts;

typedef struct {
    uint64_t entries, bytes;
    uint64_t hits, misses, writes, evictions, corruptions;
} BCStats;

/* Use a dedicated directory. Files matching the digest naming convention
 * and .bc.lock / .bc.pending are reserved for the store. The byte limit
 * includes the record header. Entries and bytes describe the
 * directory. Operation counters belong to this handle. Use the same limit
 * across workers. Close only after outstanding operations have returned. */
BCResult bc_open(const char *directory, uint64_t limit, BuildCache **out);
void bc_close(BuildCache *cache);
/* A hit returns caller-owned bytes, released once with bc_artifacts_free.
 * Missing keys return BC_MISS. A failed integrity check removes the entry
 * and returns BC_CORRUPT. Writes borrow the input only for the call. */
BCResult bc_get(BuildCache *cache, BCDigest key, BCArtifacts *out);
/* Group reads under a single lock and publish one recency update. Supply
 * the keys and release each successful value as for bc_get. */
typedef struct {
    BCDigest key;
    BCResult status;
    BCArtifacts value;
} BCLookup;
void bc_get_many(BuildCache *cache, BCLookup *requests, size_t count);
/* Read a published entry without creating a directory or lock, updating
 * the LRU, or deleting damaged files. A missing directory is a miss.
 * A successful lookup has the same ownership as bc_get. */
BCResult bc_peek(const char *directory, uint64_t limit, BCDigest key, BCArtifacts *out);
BCResult bc_put(BuildCache *cache, BCDigest key, const BCArtifacts *artifacts);
BCResult bc_remove(BuildCache *cache, BCDigest key);
BCResult bc_stats(BuildCache *cache, BCStats *out);
void bc_artifacts_free(BCArtifacts *artifacts);

/* Names are sorted bytewise and qualified by their enclosing type. Overloads
 * sharing a name form one lookup set. Private declarations can affect the
 * layout or inferred type of a visible declaration, so their signatures
 * contribute to each lookup without exposing their names. A failed or
 * incomplete parse falls back to hashing the entire file. */
typedef struct {
    char *name;
    BCDigest digest;
} BCDeclaration;

typedef struct {
    BCDigest source, implementation, surface;
    BCDeclaration *declarations;
    size_t count;
    bool conservative;
} BCFingerprint;

BCResult bc_swift_fingerprint(const char *source, size_t size, BCFingerprint *out);
void bc_fingerprint_free(BCFingerprint *fingerprint);

/* Supply all referenced lookup sets, including types used by a signature,
 * or select the entire provider if per-declaration dependencies are unknown. */
typedef struct {
    const char *unit;
    const char *symbol; /* NULL for the whole interface */
} BCDependency;

typedef struct {
    const char *name;
    const BCFingerprint *fingerprint;
    BCDigest configuration;
    const BCDependency *dependencies;
    size_t dependency_count;
} BCUnit;

enum {
    BC_UNCHANGED = 0,
    BC_ADDED = 1u << 0,
    BC_IMPLEMENTATION = 1u << 1,
    BC_INTERFACE = 1u << 2,
    BC_CONFIGURATION = 1u << 3,
    BC_DEPENDENCY = 1u << 4
};

typedef struct {
    BCDigest key, dependency_hash;
} BCBuildKey;

/* Produce one artifact key and its transitive dependency digest per unit.
 * Names are unique within a snapshot. External inputs without a provider
 * in the snapshot should have their versions included in configuration. */
BCResult bc_compute_keys(const BCUnit *units, size_t count, bool exact_source, BCBuildKey *out);

/* Infer lookup sets and transitive dependencies from a Swift source
 * snapshot. Names must be unique and nonempty. The input arrays and output
 * keys have count elements in matching order. Use exact_source for artifacts
 * sensitive to comments or positions. Include external inputs in configuration. */
BCResult bc_swift_units(const char *const *names, const BCBytes *sources, size_t count,
                        BCDigest configuration, bool exact_source, BCBuildKey *keys);

/* Match snapshots by unit name. reasons has new_count entries in new_units
 * order. Set exact_source for position-sensitive artifacts. Removed units,
 * changed edges and transitive changes are included, even through cycles. */
BCResult bc_plan(const BCUnit *old_units, size_t old_count,
                 const BCUnit *new_units, size_t new_count,
                 bool exact_source, unsigned *reasons);

#ifdef __cplusplus
}
#endif
#endif
