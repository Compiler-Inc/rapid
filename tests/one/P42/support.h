/* What the tests of this package share: a context, files, and the stock compiler. */
#ifndef RAPIDC_ONE_P42_SUPPORT_H
#define RAPIDC_ONE_P42_SUPPORT_H

#include "expand_internal.h"
#include "parser.h"

typedef struct P42Module {
    Arena arena, scratch;
    OneOptions options;
    OneModule module;
    OneCx cx;
} P42Module;

/* `sources` must live as long as the module. NULL-terminated flags in `defines` and `features`. */
P42Module *p42_open(const char *const *sources, uint32_t count, uint32_t language_mode, const char *const *defines,
                    const char *const *features);
void p42_close(P42Module *m);
/* declare.c: enters the declarations of library modules, `library` (NULL: none) as `Lib`, and the names of the files, with
 * `members` their members too. */
void p42_declare(P42Module *m, const char *library, bool members);
void p42_add_members(P42Module *m);
/* Set once a condition has asked the dcl_can_import of the tests, and not the real one. */
extern bool p42_own_imports;

/* What the tests write goes into a new folder, which becomes the current one. It stays if something has failed. */
void p42_enter_work_folder(void);
void p42_leave_work_folder(void);
/* A file of the work folder or of this one; malloc, NULL if there is none. */
char *p42_read(const char *path);
void p42_write(const char *path, const char *text);
/* Runs a shell command; its output and errors, malloc. *status gets the exit code. */
char *p42_run(int *status, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
/* Swift that means the same as the tree; NULL with *why set. */
const char *p42_print(P42Module *m, uint32_t file, const char **why);
/* The first difference of two texts, by line. Returns true if they are equal. */
bool p42_same(const char *name, char *ours, char *stock);

extern int p42_failures, p42_checks;
extern bool p42_quiet;               /* for text that is broken on purpose */
void p42_check(bool ok, const char *name, const char *fmt, ...) __attribute__((format(printf, 3, 4)));

int p42_ifconfig_tests(const char *what);
int p42_expand_tests(const char *what);
int p42_size_tests(const char *what);

#endif /* RAPIDC_ONE_P42_SUPPORT_H */
