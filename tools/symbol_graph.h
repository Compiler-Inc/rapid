#ifndef RAPIDC_SYMBOL_GRAPH_H
#define RAPIDC_SYMBOL_GRAPH_H

#include "ast.h"
#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Borrowed UTF-8. A NULL module_name identifies a unit of the main module.
 * The symbol emitter can reuse the AST parsed from these exact source bytes.
 * The dependency scanner only lexes source and never requires an AST. */
typedef struct SwiftGraphUnit {
    const char *module_name;
    const char *path;
    const char *source;
    size_t length;
    const SourceFile *file;
} SwiftGraphUnit;

typedef struct SwiftGraphOptions {
    const char *module_name;
    const char *architecture;
    const char *vendor;
    const char *operating_system;
    const char *minimum_version;
    const char *const *defines;
    size_t define_count;
    const char *const *available_modules;
    size_t available_module_count;
    /* Internal and package decls remain hidden unless requested. */
    bool include_internal;
    /* False keeps every branch. True selects active branches using the
     * supplied environment and the modules present in this package. */
    bool evaluate_conditionals;
    const char *target_environment;
} SwiftGraphOptions;

typedef struct SwiftGraphDiagnostic {
    size_t unit_index;
    SrcLoc loc;
    char message[256];
} SwiftGraphDiagnostic;

/* Emit one Swift Symbol Graph for the main module, or a dependency graph
 * across every supplied module. The caller frees the NUL-terminated JSON.
 * out_len excludes the NUL. Both outputs are cleared on error.
 * out_len and diagnostic are optional. */
bool swift_symbol_graph_emit(const SwiftGraphUnit *units, size_t count,
                             const SwiftGraphOptions *options, char **out_json,
                             size_t *out_len, SwiftGraphDiagnostic *diagnostic);

/* imports lists explicit imports of the main module in first-use order.
 * modules contains alternating identifiers and details. dependencies keeps
 * each source occurrence, including its guard and active selection. */
bool swift_scan_dependencies(const SwiftGraphUnit *units, size_t count,
                             const SwiftGraphOptions *options, char **out_json,
                             size_t *out_len, SwiftGraphDiagnostic *diagnostic);

#ifdef __cplusplus
}
#endif
#endif
