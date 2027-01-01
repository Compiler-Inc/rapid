/* modulemap.h: reads Clang module maps. */
#ifndef MODULEMAP_H
#define MODULEMAP_H

#include "../compiler/arena.h"

typedef struct MmList { StrView *items; uint32_t count, cap; } MmList;

typedef struct MmModule {
    StrView name;                /* last component; "*" for an inferred one */
    StrView path;                /* "Darwin.POSIX.sys" */
    const char *file;            /* the module map */
    bool framework, is_explicit, is_system;
    MmList requires;             /* "swift", "!cplusplus" */
    MmList exports;              /* "*", "Foundation", "A.*", "A.B" */
    MmList links;                /* "z", or "framework X" */
    MmList headers;              /* "umbrella header X.h", "textual header Y.h", "umbrella dir" */
    StrView export_as;
    struct MmModule *children, *next, *last_child;
} MmModule;

typedef struct MmMap {
    Arena *arena;
    MmModule *modules, *last;    /* top level, in the order they were read */
    MmModule *pending;           /* "A.B" written at top level of a file */
    struct MmFile { const char *path; struct MmFile *next; } *files;
    char error[512];
} MmMap;

void mm_init(MmMap *m, Arena *arena);
/* Reads a file and every file that its `extern module` lines name. Files already read are not
 * read twice. False: m->error. */
bool mm_read(MmMap *m, const char *path);
bool mm_parse(MmMap *m, const char *path, StrView text);
/* Puts modules written as "A.B" under A. Call it after the last file. */
bool mm_finish(MmMap *m);
MmModule *mm_child(const MmModule *parent, StrView name);

#endif
