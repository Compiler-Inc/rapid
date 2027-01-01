/* sdk_demangle.h: mangled types of the stock compiler as type trees. */
#ifndef SDK_DEMANGLE_H
#define SDK_DEMANGLE_H

#include "../compiler/ast.h"
#include <stdio.h>

/* The names of type parameters. `name` may be asked for a depth and index that do not exist and
 * then returns NULL, which makes demangling fail. */
typedef struct SdkParamNames {
    const char *(*name)(const void *context, uint32_t depth, uint32_t index);
    const void *context;
    bool variadic_as_array;     /* `T...` gives `[T]`; else demangling fails there */
} SdkParamNames;

/* "$sSay7Combine9PublisherP_pGD" gives `[any Combine.Publisher]`. The final D may be missing.
 * Nominal types are written with the ABI name of their module and all outer types; types of
 * headers have the module __C. Optional, Array and Dictionary come back as `?`, `[]` and `[:]`.
 * NULL when a construct is not known, with the reason in `why` (never NULL then). */
AstType *sdk_demangle_type(Arena *arena, StrView mangled, const SdkParamNames *names, const char **why);

/* The nominal type or single protocol that a type is made of, mangled: "$s4Test1AV" for "$s4Test1AVyxGD".
 * Its USR is the same with "s:" in front. Empty: it is another kind of type. */
StrView sdk_demangle_nominal(Arena *arena, StrView mangled);

/* The nominal type T of a metatype "$s…mD", mangled; empty when it is none. For a typealias. */
StrView sdk_demangle_metatype(Arena *arena, StrView mangled);

/* Writes a tree as source, for generated declarations and for tests. */
void sdk_print_type(FILE *f, const AstType *type);

#endif /* SDK_DEMANGLE_H */
