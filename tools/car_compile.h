#ifndef RAPIDC_CAR_COMPILE_H
#define RAPIDC_CAR_COMPILE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * Native Asset Catalog (.xcassets / .icon -> Assets.car) compiler.
 * Emits Apple BOMStore / CoreUI CAR v17 archives directly without invoking actool.
 */

typedef struct {
    const char *platform;    /* "iphonesimulator", "iphoneos", "macosx", etc. */
    const char *minimum_os;  /* e.g. "17.0" */
    bool compress_bitmaps;   /* LZFSE-compress decoded BGRA bitmaps when available */
    uint32_t jobs;           /* Worker threads for decode/encode (0 = auto, 1 = serial) */
} CarCompileOptions;

typedef struct {
    uint32_t catalogs;
    uint32_t colorsets;
    uint32_t imagesets;
    uint32_t vectors;
    uint32_t datasets;
    uint32_t skipped_empty;
    uint32_t renditions;
    uint32_t fallback_count;
    char fallback_reason[256];
} CarCompileStats;

/* Check whether every catalog in `catalog_dirs` can be compiled natively. */
bool car_can_compile(const char *const *catalog_dirs, size_t catalog_count,
                     char *reason, size_t reason_size);

/* Compile one or more .xcassets directories into a single Assets.car at `out_car_path`.
 * Returns true on success. If an unsupported asset is encountered, leaves `out_car_path`
 * untouched, sets `stats->fallback_count >= 1` and `stats->fallback_reason`, and returns
 * false. Hard I/O or syntax errors leave `stats->fallback_count == 0` and fill `err_buf`. */
bool car_compile_catalogs(const char *const *catalog_dirs, size_t catalog_count,
                          const char *out_car_path, const CarCompileOptions *opts,
                          CarCompileStats *stats, char *err_buf, size_t err_size);

#endif
