#ifndef RAPIDC_SDK_CATALOG_H
#define RAPIDC_SDK_CATALOG_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Measured arm64 layouts of public iOS 27.3 SDK types (Swift 6.4.4).
 * The table is immutable static data: no setup, no allocation, thread-safe.
 * tests/test_ext_sdk_catalog.c re-measures every entry with the Swift compiler.
 *
 * Check is_fixed_layout before baking a number into emitted code. Resilient
 * types take their layout from the OS: their numbers were measured on the
 * iOS 27.3 simulator runtime and can differ on any other release, so code that
 * uses them should read the value witness table instead.
 *
 * Deprecated types that are still available are included. Generic types that
 * need an app-defined conformer are not, e.g. Activity, ActivityViewContext,
 * ActivityConfiguration and Timeline. */
#define SDK_CATALOG_IOS_VERSION   "27.3"
#define SDK_CATALOG_SWIFT_VERSION "6.4.4"

typedef struct SdkCatalogEntry {
    const char *module;             /* module to import, e.g. "UIKit". The mangling may name another
                                     * one: MapKit's SwiftUI types mangle as _MapKit_SwiftUI. */
    const char *name;               /* Swift spelling without module, e.g. "UIView.ContentMode".
                                     * Generic types are concrete: "Published<Int>". */
    const char *mangled;            /* type mangling without "$s", e.g. "So12UIEdgeInsetsV" */
    const char *imports;            /* further imports the spelling needs, comma-separated, or "" */
    uint32_t    size;               /* MemoryLayout<T>.size (0 for empty types) */
    uint32_t    stride;             /* MemoryLayout<T>.stride */
    uint32_t    alignment;          /* MemoryLayout<T>.alignment */
    uint32_t    extra_inhabitants;  /* count in the value witness table */
    bool        is_pod;             /* trivially copyable and destroyable */
    bool        is_reference;       /* class, actor or imported CF object */
    bool        is_fixed_layout;    /* size, stride and alignment are compile-time constants */
} SdkCatalogEntry;

/* Entries are ordered by module, then name (byte order). */
size_t                 sdk_catalog_count(void);
/* NULL when index is out of range. */
const SdkCatalogEntry *sdk_catalog_at(size_t index);

/* O(log n) lookup of an exact name. Also searches the catalog modules that
 * importing `module` makes fully visible, so ("UIKit", "CGRect") finds the
 * CoreFoundation entry. NULL when not cataloged or when an argument is NULL. */
const SdkCatalogEntry *sdk_catalog_find(const char *module, const char *name);
/* O(log n). Accepts the mangling with or without a leading "$s". */
const SdkCatalogEntry *sdk_catalog_find_mangled(const char *mangled);

/* Contiguous entries listed under one module, without re-exports.
 * NULL and *count = 0 when absent. `count` may be NULL. */
const SdkCatalogEntry *sdk_catalog_module(const char *module, size_t *count);

#ifdef __cplusplus
}
#endif

#endif /* RAPIDC_SDK_CATALOG_H */
