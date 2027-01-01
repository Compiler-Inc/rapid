/*
 * out_file.h: a file the compiler writes. It gets its name only when it is complete; until then its bytes are in a file
 * beside it, and that one is gone however the process ends. A failure always has a reason that names the cause.
 */
#ifndef RAPIDC_OUT_FILE_H
#define RAPIDC_OUT_FILE_H

#include <stdbool.h>
#include <stddef.h>
#include <sys/types.h>

typedef struct OutFile {
    const char *path;                  /* the name it gets */
    const char *temporary;             /* where the bytes go until then; stays readable after commit and drop */
    struct OutNote *note;
    bool device;                       /* the name is no regular file, as /dev/null: it gets the bytes, and keeps its kind */
} OutFile;

/* Makes the empty file beside `path`, and the folders of `path` that are missing. */
bool out_open(OutFile *f, const char *path, char *why, size_t why_size);
/* The same without a name to get: a file in the folder for temporary files, which only out_drop ends. */
bool out_open_scratch(OutFile *f, char *why, size_t why_size);
/* Writes all bytes; a call that follows another one goes on behind it. */
bool out_write(const OutFile *f, const void *bytes, size_t size, char *why, size_t why_size);
/* Gives the file its name. When that fails, nothing is left. */
bool out_commit(OutFile *f, char *why, size_t why_size);
void out_drop(OutFile *f);
/* Removes what a process that has ended left unfinished beside `path`. For one that was killed and could not do it. */
void out_remove_left(const char *path, pid_t ended);

/* Removes what this process has not finished. May be called from a signal handler, from any thread. */
void out_remove_unfinished(void);

#endif
