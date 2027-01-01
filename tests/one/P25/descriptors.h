#ifndef P25_DESCRIPTORS_H
#define P25_DESCRIPTORS_H

#include "one.h"

/* The first words of a descriptor in an object file, as text; NULL if it has none of that name. */
const char *descriptor_text(Arena *arena, const char *object, const char *symbol);

#endif
