#ifndef RAPIDC_MACRO_BUILD_H
#define RAPIDC_MACRO_BUILD_H

#include "rapidc_build.h"
#include "pkg_graph.h"
#include "build_cache.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct MbTarget {
    const PgTarget *target;
    const char *name;
    const char *host_object;
    const char *host_module;
    const char *macro_bin;
    PgStrings host_sources;
    PgStrings host_objects;
    BCDigest host_key;
    bool is_macro;
    bool host_needed;
} MbTarget;

typedef struct MbCallbacks {
    void *ctx;
    bool (*error)(void *ctx, RbStatus code, const char *fmt, ...);
    void *(*alloc)(void *ctx, size_t bytes);
    char *(*fmt)(void *ctx, const char *fmt, ...);
    bool (*add)(void *ctx, PgStrings *list, const char *item);
    bool (*read)(void *ctx, const char *path, BCBytes *out);
    bool (*write)(void *ctx, const char *path, BCBytes bytes);
    bool (*run)(void *ctx, const PgStrings *args, RbStatus on_error);
    bool (*directory)(void *ctx, const char *path);
    const char *(*absolute)(void *ctx, const char *path);
    const char *(*find_tool)(void *ctx, const char *tool);
    bool (*compile_settings)(void *ctx, const PgTarget *t, PgStrings *args);
    bool (*link_settings)(void *ctx, const PgTarget *t, PgStrings *args);
    bool (*compile_batch)(void *ctx, const char *name, const PgStrings *sources,
                          const PgStrings *objects, const char *base_object, PgStrings *args);
    const char *(*refusal)(void *ctx, const char *name, size_t source_count);
    bool (*pack_objects)(void *ctx, const char *name, size_t object_count,
                         const BCBytes *parts, BCBytes *bundle);
    bool (*unpack_objects)(size_t object_count, BCBytes bundle, BCBytes *parts);
    bool (*main_attribute)(BCBytes bytes);
} MbCallbacks;

typedef struct MbEnv {
    const RbOptions *opts;
    RbResult *result;
    const PgGraph *graph;
    MbTarget *targets;           /* indexed like graph->targets */
    const size_t *host_plan;
    size_t host_plan_count;
    bool target_is_macos;
    const char *root;
    const char *host_modules;
    const char *macro_dir;
    BuildCache *cache;
    BCDigest manifest_digest;
    const char *host_sdk;
    const char *host_sdk_version;
    const char *host_sdk_image;
    const char *host_minos;
    BCDigest host_config;
    MbCallbacks cb;
} MbEnv;

/* Append -load-plugin-executable, -plugin-path, and -load-plugin-library flags
 * for a target's transitive macro dependencies and caller plugin_paths. */
bool mb_append_plugin_flags(void *ctx, const RbOptions *opts,
                            const size_t *macro_deps, size_t macro_dep_count,
                            const MbTarget *targets, PgStrings *args,
                            bool (*add)(void *, PgStrings *, const char *),
                            char *(*fmt)(void *, const char *, ...));

/* Compile and link all PG_MACRO targets (and their transitive host deps) for
 * host macOS arm64, restoring/storing artifacts in env->cache. */
bool mb_build_host_macros(MbEnv *env);

#ifdef __cplusplus
}
#endif
#endif
