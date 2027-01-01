/* path_map.c: see path_map.h. */
#include "path_map.h"

#include "one.h"

#include <stdlib.h>
#include <string.h>
#include <unistd.h>

bool one_path_map_ok(const char *map) { return map && strchr(map, '='); }

/* The path under the first of these maps that fits, or NULL. */
static const char *mapped(Arena *arena, const char *const *maps, uint32_t count, const char *path) {
    for (uint32_t i = 0; i < count; i++) {
        const char *split = strchr(maps[i], '=');
        size_t old = split ? (size_t)(split - maps[i]) : 0;
        if (split && !strncmp(path, maps[i], old)) return one_printf(arena, "%s%s", split + 1, path + old);
    }
    return NULL;
}

const char *one_path_written(Arena *arena, const OnePaths *paths, OnePathUse use, const char *path) {
    if (!paths || !path) return path;
    const char *to = mapped(arena, paths->file_maps, paths->file_map_count, path);
    if (!to && use == ONE_PATH_DEBUG) to = mapped(arena, paths->debug_maps, paths->debug_map_count, path);
    if (!to && use == ONE_PATH_COVERAGE) to = mapped(arena, paths->coverage_maps, paths->coverage_map_count, path);
    return to ? to : path;
}

/* The real path of the folder: the stock compiler does not believe PWD either. */
static const char *current_dir(Arena *arena) {
    char *found = getcwd(NULL, 0); /* as long as it has to be */
    const char *kept = found ? one_printf(arena, "%s", found) : NULL;
    free(found);
    return kept;
}

const char *one_compilation_dir(Arena *arena, const OnePaths *paths) {
    const char *dir = paths ? paths->compilation_dir : NULL;
    if (!dir) dir = current_dir(arena);
    else if (!*dir) dir = ".";
    return dir ? one_path_written(arena, paths, ONE_PATH_DEBUG, dir) : NULL;
}

char *one_path_clean(Arena *arena, const char *folder, const char *path) {
    const bool joined = folder && *folder && path[0] != '/';
    const size_t before = joined ? strlen(folder) + 1 : 0, length = before + strlen(path);
    char *in = one_alloc(arena, length + 1), *out = one_alloc(arena, length + 2);
    if (joined) {
        memcpy(in, folder, before - 1);
        in[before - 1] = '/';
    }
    memcpy(in + before, path, length - before + 1);
    const bool rooted = in[0] == '/';
    size_t n = 0, fixed = 0; /* `fixed`: the root and leading `..`, which nothing takes away */
    if (rooted) out[n++] = '/', fixed = 1;
    for (const char *part = in; *part;) {
        size_t size = strcspn(part, "/");
        const bool up = size == 2 && part[0] == '.' && part[1] == '.';
        if (up && n > fixed) {
            while (n > fixed && out[n - 1] != '/') n--;
            if (n > fixed) n--; /* the `/` before it */
        } else if (size && !(size == 1 && part[0] == '.') && !(up && rooted)) {
            if (n && out[n - 1] != '/') out[n++] = '/';
            memcpy(out + n, part, size);
            n += size;
            if (up) fixed = n;
        }
        part += size;
        if (*part) part++;
    }
    if (!n) out[n++] = '.';
    out[n] = 0;
    return out;
}
