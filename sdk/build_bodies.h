/* build_bodies.h: checks that what the kept bodies use exists in the image. */
#ifndef BUILD_BODIES_H
#define BUILD_BODIES_H

#include "sdk_build.h"

typedef struct SdkBodyCounts {
    uint32_t bodies;             /* declarations with a body */
    uint32_t names;              /* names used in them that are not local */
    uint32_t builtins;           /* uses of Builtin members, counted apart */
    uint32_t missing;            /* no declaration has this name */
    uint32_t mismatched;         /* some have it, none takes these argument labels */
    uint32_t bodies_with_problem;
} SdkBodyCounts;

/* Reports each name that is missing. Compares names and argument labels, not types.
 * builtins: gets the name of each Builtin member once; may be NULL. */
void sdk_check_bodies(SdkBuild *b, SdkBodyCounts *counts, FILE *builtins);

#endif
