/* output_map.h: what -output-file-map names: for each source, and for the module as a whole under "", where a file of each
 * kind goes. A kind that nobody asks for by an option of its own is not written, so the map alone asks for nothing. */
#ifndef RAPIDC_OUTPUT_MAP_H
#define RAPIDC_OUTPUT_MAP_H

#include "arena.h"

#include <stdbool.h>
#include <stdint.h>

typedef struct OutputEntry { const char *input, *kind, *path; } OutputEntry;

typedef struct OutputMap {
    OutputEntry *entries;       /* by input, then by kind; of two words about a pair the first counts */
    size_t count;
} OutputMap;

/* `folder` is put in front of the relative names of inputs; NULL: they stay relative. False: `*why` is the message, in the words of the stock driver. */
bool output_map_read(Arena *arena, const char *path, const char *folder, OutputMap *out, const char **why);

/* NULL if the map does not say. `input` as one_path_clean gives it, "" for the module; `kind` as in the map: object,
 * diagnostics, dependencies and so on. */
const char *output_map_path(const OutputMap *map, const char *input, const char *kind);

#endif /* RAPIDC_OUTPUT_MAP_H */
