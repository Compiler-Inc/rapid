/* build_symbols.h: more than sdk_bind_symbols says about itself. */
#ifndef BUILD_SYMBOLS_H
#define BUILD_SYMBOLS_H

#include "sdk_build.h"

typedef struct SdkSymbolCounts {
    uint32_t exported;           /* Swift symbols in the libraries of the SDK */
    uint32_t claimed;            /* of these: belong to a declaration or conformance */
    uint32_t decls;              /* Swift declarations */
    uint32_t named;              /* the digester gave the name */
    uint32_t renamed;            /* ... and it is not the compiler identifier */
    uint32_t unnamed;            /* without a mangled name */
    uint32_t moved;              /* names made from the identifier, with the new module of a type */
    uint32_t unsure;             /* of these: a type in the name may have moved; in the report */
    uint32_t with_symbol;
    uint32_t emitted;            /* client-emitted: a body and no symbol */
    uint32_t required;           /* protocol requirements: reached through a witness */
    uint32_t no_code;            /* typealiases, operators, macros and so on */
    uint32_t stored;             /* fields of a type with fixed layout */
    uint32_t objc;               /* reached through a message */
    uint32_t overrides;          /* reached through the method that they override */
    uint32_t unavailable;        /* here, or what it is in */
    uint32_t unexplained;        /* no symbol and none of the reasons above; in the report */
    uint32_t left_over;          /* symbols that belong to no declaration although named after one; in the report */
    uint32_t conformances, conformances_with_symbol;
    uint32_t associated, associated_bound;       /* `T: Q` of a protocol's T, as symbols; joined */
    uint32_t fields, fields_confirmed;           /* by the text; of these also by the digester */
    uint32_t opaque, opaque_known, opaque_differs;   /* inlinable `some` results */
} SdkSymbolCounts;

/* unclaimed: gets "symbol library" for each exported Swift symbol that belongs to nothing;
 * may be NULL, as may counts. */
bool sdk_bind_symbols_counted(SdkBuild *b, SdkSymbolCounts *counts, FILE *unclaimed);

#endif
