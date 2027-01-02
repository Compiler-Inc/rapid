/* c_search.h: where the C importer looks for the file that `#include` names, folder by folder in the order of clang, with the
 * header maps that Xcode writes. A header map is a table from names to paths, in the place of a folder. */
#ifndef RAPIDC_ONE_C_SEARCH_H
#define RAPIDC_ONE_C_SEARCH_H

#include "c_options.h"

typedef struct CSearch CSearch;

/* `system`: the folders of the compiler and of the SDK, behind all others. NULL and `*why`: a header map that cannot be read. */
CSearch *cs_open(Arena *arena, const CoOptions *given, const OneOptions *options, const CoDir *system, uint32_t system_count,
                 const char **why);
/* A read-only view of `src` with its own stat cache, safe to use on a worker thread. */
CSearch *cs_clone_thread(Arena *arena, const CSearch *src);
/* The path in memory of its own, or NULL. The folder of the file with the #include comes before all this. `search`: a CSearch;
 * the signature is that of ClangImportConfig.find. */
char *cs_find(const void *search, const char *name, bool angled);
/* Same as cs_find, starting after the place that owns `after_dir` (for #include_next / __has_include_next). */
char *cs_find_next(const void *search, const char *name, const char *after_dir, bool angled);

/* Resolve a virtual file through the overlays, last added first. The returned
 * path is borrowed. If requested, report which name to use for diagnostics. */
const char *cs_external(const void *search, const char *path, bool *use_external);

/* Whether a file for -ivfsoverlay puts no file anywhere, as in a project without frameworks of its own. */
bool cs_overlay_is_empty(Arena *arena, const char *path);

#endif /* RAPIDC_ONE_C_SEARCH_H */
