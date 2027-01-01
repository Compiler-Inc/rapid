#ifndef RAPIDC_SWIFT_HEADER_EMIT_H
#define RAPIDC_SWIFT_HEADER_EMIT_H

#include "ast.h"
#include "../sdk/sdk_swift_v2.h"

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct SwiftHeaderEmitOptions {
    const char       *module_name;            /* required, e.g. "AppModule" */
    bool              strict_objc_members;    /* if true, require @objc on non-@objcMembers members */
    bool              emit_timestamp_comment; /* false (default) for deterministic output */
    const SdkSwiftV2 *sdk;                    /* optional RSWK2 handle for SDK ObjC class/protocol checks */
    bool              public_only;            /* restrict the interface to public and open API */
    bool              library_evolution;      /* keep non-frozen exported enums extensible */
} SwiftHeaderEmitOptions;

/* Emit <Module>-Swift.h from one file or a combined, unordered module AST.
 * The caller owns the NUL-terminated buffer and releases it with free().
 * out_len is optional and excludes the terminator. On failure (including
 * cyclic inheritance) the supplied outputs are cleared. */
bool swift_header_emit_buf(const SourceFile *sf,
                           const SwiftHeaderEmitOptions *opts,
                           char **out_buf,
                           size_t *out_len);

/* Emit <Module>-Swift.h directly to out_path. Returns true on success. */
bool swift_header_emit_file(const SourceFile *sf,
                            const SwiftHeaderEmitOptions *opts,
                            const char *out_path);

#ifdef __cplusplus
}
#endif

#endif /* RAPIDC_SWIFT_HEADER_EMIT_H */
