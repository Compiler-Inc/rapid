#ifndef RAPIDC_MODULE_RANK_H
#define RAPIDC_MODULE_RANK_H

#include "ast.h"

/* Which module's type a name means when two imported modules have one: the one with the higher rank, and it is ambiguous
 * between equals. Only the modules that belong to the language stand behind the others; `Mutex` of Synchronization, say, is
 * as good as anybody's. Measured with a module that has a Clock, Task, Regex, Observable and Mutex of its own. */
static inline unsigned module_rank(StrView module) {
    static const char *const behind[] = {"Swift", "_Concurrency", "_StringProcessing", "Observation"};
    enum { COUNT = sizeof behind / sizeof behind[0] };
    unsigned rank = 0;
    while (rank < COUNT && !sv_eq_cstr(module, behind[rank])) rank++;
    return rank;
}

#endif
