/*
 * driver_args.h: the words of a command line, with response files and file lists put in their place.
 */
#ifndef RAPIDC_DRIVER_ARGS_H
#define RAPIDC_DRIVER_ARGS_H

#include <stdbool.h>
#include <stddef.h>

/* Strings of its own, with a NULL behind the last. */
typedef struct StrList {
    char **items;
    size_t count;
    size_t cap;
} StrList;

bool sl_push(StrList *sl, const char *s);
void sl_free(StrList *sl);

/* `args` gets the words with every readable `@file` replaced by what it holds, `files` the paths of those files. An `@file`
 * that cannot be read stays as it is and is then no input file, as in the stock compiler. `warn` hears of a file that
 * names itself; it is left out there. False: `err` has the message, and `args` what was read before. */
bool driver_expand_args(int argc, char *const *argv, StrList *args, StrList *files,
                        void (*warn)(void *to, const char *text), void *to, char *err, size_t cap);

/* One path in each line, taken as it stands. */
bool driver_read_list(const char *path, StrList *to, char *err, size_t cap);

#endif /* RAPIDC_DRIVER_ARGS_H */
