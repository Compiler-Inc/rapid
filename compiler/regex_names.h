#ifndef RAPIDC_REGEX_NAMES_H
#define RAPIDC_REGEX_NAMES_H

/* regex_names.h: the properties of characters that patterns can name, and what counts as a letter in them. */

#include "arena.h"

enum { REGEX_IS_LETTER = 1, REGEX_IS_NUMBER = 2, REGEX_IS_SPACE = 4, REGEX_COMPOSES = 8 };

/* What Character says about a scalar; REGEX_COMPOSES: it becomes another one, or several, in composition (NFC). */
uint32_t regex_letter_kind(uint32_t scalar);

typedef enum RegexPropertyKind {
    REGEX_PROPERTY_FINE,
    REGEX_PROPERTY_NONE,            /* there is no property of this name */
    REGEX_PROPERTY_UNSUPPORTED,     /* `name` is one that the library cannot match */
    REGEX_PROPERTY_DEPRECATED,      /* `name`, the same */
    REGEX_PROPERTY_BAD_VALUE,       /* `name` is what is wrong with the value */
    REGEX_PROPERTY_BAD_AGE
} RegexPropertyKind;

typedef struct RegexProperty { RegexPropertyKind kind; const char *name; } RegexProperty;

/* \p{key} or \p{key=value}; `value` is NULL where none is written. */
RegexProperty regex_find_property(StrView key, const StrView *value);

#endif
