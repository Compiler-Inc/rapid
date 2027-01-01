/*
 * path_map.h: how paths are written into what the compiler makes. The one owner of prefix maps and of the folder that a
 * compilation is said to have run in. The driver, the records of debug info, coverage and the index all ask here.
 *
 * Measured with the stock compiler 6.4.4:
 *   - A map is `old=new`, split at the first `=`. `old` is compared as text, not as a folder: `/p=/Q` turns /p1 into /Q1,
 *     and an empty `old` fits every path.
 *   - The maps of -file-prefix-map are tried in the order given, then those for the one use. The first that fits is
 *     applied, once. So a file map wins over a debug map wherever the two stand on the command line.
 *   - The folder of the compilation goes through the maps for debug info.
 *   - Literals (#file, #filePath) and messages never do: they hold the path as the driver was given it, cleaned.
 */
#ifndef RAPIDC_PATH_MAP_H
#define RAPIDC_PATH_MAP_H

#include "arena.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum OnePathUse {
    ONE_PATH_DEBUG = 0,    /* -debug-prefix-map: line tables, compile units, the folder of the compilation */
    ONE_PATH_COVERAGE,     /* -coverage-prefix-map: names of files in coverage records */
    ONE_PATH_INDEX         /* the index and its unit files; only the maps for all uses */
} OnePathUse;

/* What the options say. Each list holds `old=new` in the order of the command line; one_path_map_ok held for each. */
typedef struct OnePaths {
    const char *const *file_maps, *const *debug_maps, *const *coverage_maps;
    uint32_t file_map_count, debug_map_count, coverage_map_count;
    const char *compilation_dir;       /* -file-compilation-dir; NULL: the folder that the compiler runs in */
} OnePaths;

/* Whether a text is a map at all. */
bool one_path_map_ok(const char *map);

/* The path as it stands in a record for `use`. It is `path` itself if no map fits. `paths` may be NULL: no maps. */
const char *one_path_written(Arena *arena, const OnePaths *paths, OnePathUse use, const char *path);

/* The folder of the compilation, mapped as for debug info, never empty. NULL if the folder that the compiler runs in
 * cannot be found out. */
const char *one_compilation_dir(Arena *arena, const OnePaths *paths);

/* The path without `.`, empty parts, and `..` behind a name, as the stock driver hands it on; links are not looked at.
 * `folder` is put in front of a relative path; NULL: it stays relative. */
char *one_path_clean(Arena *arena, const char *folder, const char *path);

#ifdef __cplusplus
}
#endif

#endif /* RAPIDC_PATH_MAP_H */
