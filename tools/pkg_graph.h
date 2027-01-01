#ifndef RAPIDC_PKG_GRAPH_H
#define RAPIDC_PKG_GRAPH_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum PgFormat { PG_AUTO, PG_SWIFT, PG_PBX } PgFormat;
typedef enum PgStatus {
    PG_OK, PG_INVALID, PG_IO, PG_SYNTAX, PG_UNSUPPORTED, PG_DUPLICATE,
    PG_MISSING, PG_CYCLE, PG_LIMIT, PG_NOMEM
} PgStatus;
typedef enum PgKind {
    PG_LIBRARY, PG_EXECUTABLE, PG_TEST, PG_BINARY, PG_SYSTEM, PG_PLUGIN,
    PG_MACRO, PG_APPLICATION, PG_FRAMEWORK, PG_EXTENSION, PG_AGGREGATE, PG_OTHER
} PgKind;
typedef enum PgDependencyKind {
    PG_BY_NAME, PG_TARGET, PG_PRODUCT, PG_EXTERNAL
} PgDependencyKind;

typedef struct PgError {
    PgStatus code;
    size_t offset, line, column;
    char message[512];
} PgError;

typedef struct PgStrings {
    const char **items;
    size_t count;
} PgStrings;

typedef struct PgDependency {
    const char *name, *package, *condition;
    PgDependencyKind kind;
    size_t target; /* SIZE_MAX unless there is exactly one local target */
} PgDependency;

typedef struct PgResource {
    const char *path, *rule, *localization;
} PgResource;

typedef struct PgSetting {
    const char *key, *value, *configuration, *condition;
} PgSetting;

typedef struct PgTarget {
    const char *name, *id, *path, *product_type;
    PgKind kind;
    PgDependency *dependencies;
    size_t dependency_count;
    /* Package paths are relative to path. Project paths include their group
     * prefix. Synchronized project directories are listed in groups. */
    PgStrings sources, exclude, frameworks, headers, groups;
    PgStrings inputs; /* project build phase and configuration file inputs */
    PgResource *resources;
    size_t resource_count;
    PgSetting *settings;
    size_t setting_count;
    bool explicit_sources;
    size_t *prerequisites; /* unique local target indices, including product members */
    size_t prerequisite_count;
} PgTarget;

typedef struct PgProduct {
    const char *name, *type;
    PgKind kind;
    PgStrings targets;
} PgProduct;

typedef struct PgPackage {
    const char *identity, *location, *requirement;
} PgPackage;

typedef struct PgGraph {
    const char *name;
    PgFormat format;
    PgTarget *targets;
    size_t target_count;
    PgProduct *products;
    size_t product_count;
    PgPackage *packages;
    size_t package_count;
    PgSetting *settings;
    size_t setting_count;
    PgStrings default_traits; /* unique trait names enabled by default, transitively */
    size_t unresolved_expressions; /* skipped values requiring evaluation */
} PgGraph;

typedef struct PgChanges {
    const char *const *targets;
    size_t target_count;
    const char *const *files;
    size_t file_count;
} PgChanges;

typedef struct PgPlan {
    size_t *order; /* dependency-first target indices */
    size_t count;
} PgPlan;

/* These functions interpret data only. No code, scripts, package resolution
 * or build tools run. Swift literals, simple bindings and array additions
 * are supported. Check unresolved_expressions before relying on a partial
 * graph. Dependencies with conditions are included conservatively.
 *
 * The graph and all its members are read-only and remain valid until pg_free.
 * Parsing copies the input. Loading accepts a file, package directory or
 * project bundle. Errors are optional. Syntax locations use one-based byte
 * columns and lines, and zero-based offsets. */
const char *pg_status_string(PgStatus code);
PgGraph *pg_parse(const char *source, size_t length, PgFormat format, PgError *error);
PgGraph *pg_load(const char *path, PgError *error);
void pg_free(PgGraph *graph);
const PgTarget *pg_target(const PgGraph *graph, const char *name);
const PgProduct *pg_product(const PgGraph *graph, const char *name);
/* Return the last matching value, preferring a configuration-specific
 * setting on the target, then its default, then the project. A standalone
 * inherited marker falls through. Variable expressions remain unexpanded. */
const char *pg_setting(const PgGraph *graph, const PgTarget *target,
                       const char *key, const char *configuration);
/* Pass NULL changes for a full plan or an empty PgChanges for no work.
 * File names are relative to the package/project root. pg_load also accepts
 * changes prefixed by the directory used to load the project. Explicitly
 * changed targets and file owners invalidate all transitive users. Unknown
 * files are ignored. A missing target or a cycle returns a diagnostic.
 * A fresh plan is initialized on every call. Release it with pg_plan_free
 * before reuse. Multiple threads may plan against the same graph. */
PgStatus pg_plan(const PgGraph *graph, const PgChanges *changes, PgPlan *plan, PgError *error);
void pg_plan_free(PgPlan *plan);

#ifdef __cplusplus
}
#endif
#endif
