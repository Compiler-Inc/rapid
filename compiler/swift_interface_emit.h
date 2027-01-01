#ifndef RAPIDC_SWIFT_INTERFACE_EMIT_H
#define RAPIDC_SWIFT_INTERFACE_EMIT_H

#include "ast.h"
#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* A parsed file and the exact UTF-8 bytes used to parse it. When file is
 * NULL the emitter parses source in a temporary arena. Inputs are borrowed. */
typedef struct SwiftInterfaceUnit {
    const SourceFile *file;
    const char *source;
    size_t length;
} SwiftInterfaceUnit;

typedef struct SwiftInterfaceOptions {
    const char *module_name;
    const char *target_triple;    /* optional, defaults to the consumer's target */
    const char *compiler_version; /* optional numeric version, defaults to 6.4.4 */
    bool disable_library_evolution;
    uint32_t language_mode;       /* 4, 5, or anything else for 6 */
    uint32_t language_mode_minor; /* 2 for 4.2, 0 otherwise */
} SwiftInterfaceOptions;

typedef struct SwiftInterfaceDiagnostic {
    size_t unit_index;
    SrcLoc loc;
    char message[256];
} SwiftInterfaceDiagnostic;

/* The caller frees the NUL-terminated buffer. out_len excludes its terminator.
 * On failure both outputs are cleared. out_len and diagnostic are optional. */
bool swift_interface_emit_buf(const SwiftInterfaceUnit *units, size_t count,
                              const SwiftInterfaceOptions *options,
                              char **out_buf, size_t *out_len,
                              SwiftInterfaceDiagnostic *diagnostic);

/* Replace the destination only after successful emission. */
bool swift_interface_emit_file(const SwiftInterfaceUnit *units, size_t count,
                               const SwiftInterfaceOptions *options,
                               const char *out_path, SwiftInterfaceDiagnostic *diagnostic);

/* Parse and emit a single source buffer. */
bool swift_interface_emit_source(const char *source, size_t length,
                                 const SwiftInterfaceOptions *options,
                                 char **out_buf, size_t *out_len,
                                 SwiftInterfaceDiagnostic *diagnostic);

#ifdef __cplusplus
}
#endif
#endif
