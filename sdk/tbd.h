/* tbd.h: reads text based stubs, versions 4 (YAML) and 5 (JSON), for one target. */
#ifndef TBD_H
#define TBD_H

#include "../compiler/arena.h"

typedef enum TbdFlag {
    TBD_WEAK = 1u << 0,
    TBD_THREAD_LOCAL = 1u << 1,
    TBD_DIRECTIVE = 1u << 2,     /* "$ld$...": for the linker, not a symbol */
    TBD_REEXPORT = 1u << 3,      /* the symbol itself is re-exported from another library */
} TbdFlag;

typedef struct TbdSymbol { StrView name; uint32_t flags; } TbdSymbol;   /* with its underscore */

typedef struct TbdLibrary {
    StrView install_name;
    bool has_target;             /* false: the file has nothing for the target */
    TbdSymbol *symbols;
    uint32_t symbol_count, symbol_cap;
    StrView *reexports;          /* install names */
    uint32_t reexport_count, reexport_cap;
} TbdLibrary;

typedef struct TbdFile {
    TbdLibrary *libraries;       /* [0] is the file's own; the others are inlined into it */
    uint32_t count, cap;
} TbdFile;

/* target: "arm64-ios-simulator"; a library without "arm64-macos" gives what it has for "arm64e-macos".
 * Everything is in the arena; `text` must stay. */
bool tbd_parse(Arena *arena, StrView text, StrView target, TbdFile *out, char *err, size_t err_cap);
bool tbd_read(Arena *arena, const char *path, StrView target, TbdFile *out, char *err, size_t err_cap);
/* "arm64-apple-ios27.3-simulator" to "arm64-ios-simulator" */
StrView tbd_target(Arena *arena, const char *triple);

#endif
