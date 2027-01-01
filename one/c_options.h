/* c_options.h: the options for the C importer (-Xcc): the one place that says what each of them means.
 *
 * An option is obeyed, or it cannot change what Swift sees of a header (the list in c_options.c, each with its reason),
 * or it is refused by name. The defines are for C only, as the Swift ones are for Swift only. */
#ifndef RAPIDC_ONE_C_OPTIONS_H
#define RAPIDC_ONE_C_OPTIONS_H

#include "one.h"

/* In the order in which clang looks: for #include "x" only, then those of the user, then those of the system. */
typedef enum CoGroup { CO_QUOTE = 0, CO_USER, CO_SYSTEM } CoGroup;

typedef struct CoDir {
    const char *path;
    CoGroup group;
    bool framework;
    bool header_map;                     /* a file that maps names to paths; `path` ends in .hmap */
} CoDir;

typedef struct CoMacro { const char *text; bool undefine; } CoMacro;      /* "NAME=VALUE", or "NAME" to undefine */

typedef struct CoOptions {
    ONE_VEC(CoDir) dirs;                 /* each group in the order of the options */
    ONE_VEC(CoMacro) macros;             /* as they come: the last one counts */
    ONE_VEC(const char *) module_maps, overlays, includes;
    const char *not_yet;                 /* the first option that is understood and not obeyed so far: a header that is
                                          * read would be read wrongly; NULL: none */
} CoOptions;

/* `args`: what follows each -Xcc. False: `*why` names the option. */
bool co_read(Arena *arena, const char *const *args, uint32_t count, CoOptions *out, const char **why);

#endif /* RAPIDC_ONE_C_OPTIONS_H */
