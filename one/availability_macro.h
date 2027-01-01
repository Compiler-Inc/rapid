#ifndef ONE_AVAILABILITY_MACRO_H
#define ONE_AVAILABILITY_MACRO_H

#include "arena.h"
#include "parser.h"

/*
 * `-enable-experimental-feature "AvailabilityMacro=Name 1.0: macOS 13.0, iOS 16"`: `Name 1.0` stands for that list of
 * versions in `@available(Name 1.0, *)`, in `#available` and in the other attributes that take such a list. The parser
 * puts the list in its place, so nothing behind it has to know such names.
 */
typedef struct AvailabilityMacro {
    StrView name;
    StrView version;             /* empty: the name stands alone */
    StrView list;
} AvailabilityMacro;

/* `feature` is one word behind -enable-experimental-feature. False: not such a definition, or not a right one. */
bool availability_macro_read(const char *feature, AvailabilityMacro *out);
/* The definitions among `features`, for the parser. NULL: there is none. */
const ParseAvailability *availability_macros(Arena *arena, const char *const *features, size_t feature_count);

#endif /* ONE_AVAILABILITY_MACRO_H */
