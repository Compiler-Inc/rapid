#ifndef RAPIDC_BUILD_H
#define RAPIDC_BUILD_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum RbStatus {
    RB_OK, RB_INVALID, RB_MANIFEST, RB_UNSUPPORTED, RB_IO, RB_MEMORY,
    RB_CACHE, RB_COMPILE, RB_LINK, RB_DEBUG, RB_PACKAGE, RB_TIMEOUT
} RbStatus;

/* Build one arm64 iOS simulator executable and its transitive local Swift
 * dependencies. Supply a manifest file, package directory or project bundle,
 * an output directory, SDK directory and SDK version. The identifier can
 * also come from PRODUCT_BUNDLE_IDENTIFIER. An unambiguous entry target is
 * selected automatically. All option strings are borrowed for this call.
 *
 * The default compiler and linker are rapid compile and rapid link.
 * Select swiftc for the whole-module Swift frontend interface and pass the
 * full target triple. No package downloads or project scripts are executed.
 * Pass trusted tools and additional arguments only. Each tool invocation
 * has a five-second deadline. Up to four jobs can be requested.
 *
 * The native compiler reports files it cannot compile yet. Interfaces of the two
 * compilers cannot be mixed, so the whole build then starts again with swiftc from the
 * search path, for the same deployment target. The result names the first such file and
 * the reason in fallback. Set native_only to get an error with that reason instead.
 *
 * The cache defaults to a 1 GiB store under output_dir/.cache. A restored
 * module includes its interface and every object. Resources are collected
 * afresh. Local Swift framework targets link into the app statically.
 *
 * Processed resources match an application build. String catalogs expand to
 * <language>.lproj/<table>.strings and .stringsdict. In projects, .strings,
 * .stringsdict and .plist files become binary, while folder references and
 * resource bundles are copied. Packages copy those files unchanged. A copy
 * rule always keeps every byte. A catalog that shares its table name with
 * another input of its target is an error, as are two inputs with the same
 * output path. Info.plist is always binary. A caller-supplied one must be
 * ready for use without substitutions. */
typedef struct RbOptions {
    const char *manifest, *target, *configuration;
    const char *output_dir, *cache_dir, *identifier;
    const char *compiler, *linker, *sdk, *triple, *sdk_image;
    const char *host_sdk, *host_sdk_version, *host_sdk_image;
    const char *minimum_os, *sdk_version, *symbol_map;
    const char *info_plist, *entitlements;
    const char *const *compiler_args;
    size_t compiler_arg_count;
    const char *const *linker_args;
    size_t linker_arg_count;
    const char *const *plugin_paths;
    size_t plugin_path_count;
    uint64_t cache_limit;
    unsigned jobs;
    bool swiftc, native_only, verbose;
    bool dynamic_deps, no_fast_hit;
} RbOptions;

/* The result owns all its strings. The resources count covers bundle files,
 * so one catalog can add several. On success the product paths are absolute.
 * Rebuilding replaces products from the same project only. On failure the
 * message names the first error and product paths are empty.
 * Signatures are ad hoc, with no distribution or installation step. */
typedef struct RbResult {
    size_t targets, compiled, restored, resources;
    size_t macros_compiled, macros_restored;
    double plan_ms, compile_ms, link_ms, debug_ms, package_ms, total_ms;
    bool product_hit, skeleton_hit, dylib_hit;
    char app[4096], dsym[4096], ipa[4096];
    RbStatus status;
    char message[1024];
    char fallback[512]; /* why the native compiler was not used, or empty */
} RbResult;

const char *rb_status_string(RbStatus code);
RbStatus rb_build(const RbOptions *options, RbResult *result);
/* Define RAPIDC_BUILD_MAIN when compiling rapidc_build.c for a standalone
 * command. Link pkg_graph, build_cache, dsym_emit, app_bundle, asset_compile,
 * codesign, debug_info, arena, lexer, ast and parser with pthreads and zlib. */
int rb_cli(int argc, const char *const argv[]);

#ifdef __cplusplus
}
#endif
#endif
