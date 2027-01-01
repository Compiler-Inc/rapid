/*
 * ld_options.h: the command line of the linker, read once into one record.
 *
 * ld_options.def lists every option with what becomes of it. An option is carried out, or it is accepted with a
 * reason why leaving it out changes nothing, or the link ends with a message that names it. Nothing is ignored
 * without a word, so a link that this linker cannot do never looks like one that worked.
 */
#ifndef RAPIDC_LD_OPTIONS_H
#define RAPIDC_LD_OPTIONS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum { LD_EXIT_FAILED = 1, LD_EXIT_USAGE = 2, LD_EXIT_UNSUPPORTED = 3 };

/* How an input is meant to be used. The same file may be named several times; the uses add up. */
enum {
    LD_USE_WEAK = 1,       /* the program runs without the library */
    LD_USE_NEEDED = 2,     /* loaded even if no symbol of it is used */
    LD_USE_REEXPORT = 4,   /* clients of this image see its symbols */
    LD_USE_UPWARD = 8,     /* initialized without waiting for it */
    LD_USE_HIDDEN = 16,    /* symbols of the archive stay inside the image */
    LD_USE_FORCE = 32,     /* every member of the archive is taken */
    LD_USE_REQUESTED = 64  /* asked for by an object and not on the command line: loaded only if used */
};

typedef enum { LD_IN_FILE, LD_IN_LIBRARY, LD_IN_FRAMEWORK } LdInputForm;

typedef struct {
    LdInputForm form;
    unsigned use;
    const char *name; /* path of a file, else the name to look for */
} LdInput;

typedef struct { LdInput *data; size_t count, capacity; } LdInputs;
typedef struct { const char **data; size_t count, capacity; } LdStrings;

typedef struct {
    const char *name;     /* as after -platform_version */
    uint32_t number;      /* PLATFORM_ value in the image */
    const char *tbd;      /* target in text stubs */
    const char *family;   /* SupportedPlatform and variant of a framework bundle for several platforms */
    const char *variant;
    const char *minimum;  /* deployment target if none is given */
} LdPlatform;

const LdPlatform *ld_platform(const char *name); /* by name or number; NULL: not one we write */

/* Patterns with * ? and [ ], as in the lists of the platform linker. */
typedef struct LdPatterns LdPatterns;
bool ld_patterns_match(const LdPatterns *patterns, const char *name);

typedef struct {
    LdInputs inputs;                 /* in the order of the command line */
    LdStrings library_dirs, framework_dirs, rpaths, allowable_clients, required, filelists;
    const LdPlatform *platform;
    uint32_t minimum_os, sdk_version; /* packed 16.8.8 */
    uint32_t current_version, compatibility_version;
    const char *output, *install_name, *final_output, *entry, *syslibroot;
    const char *map, *symmap, *object_cache, *entitlements, *identifier, *oso_prefix;
    LdPatterns *exported, *unexported;
    uint64_t stack_size;
    uint32_t header_pad, sign_page;
    int threads;
    bool dylib, dead_strip, export_dynamic, no_exports, all_load, objc_load;
    bool dead_strip_dylibs, no_implicit_dylibs, no_standard_dirs, dylibs_first, pad_install_names;
    bool application_extension, no_uuid, content_uuid, no_unwind, reproducible;
    bool no_locals, no_debug, no_warnings, no_align_warning, fatal_warnings, stats;
} LdOptions;

/* Reads the command line, file lists and response files included. Returns 0, or the exit code after a message.
 * The strings live as long as the process. */
int ld_options_read(LdOptions *options, int argc, char **argv);
void ld_options_free(LdOptions *options);

/* "a[.b[.c]]" packed 16.8.8; false if it is no version or does not fit. */
bool ld_version(const char *text, uint32_t *version);

/* ---- finding the files (ld_inputs.c) ---- */

typedef struct {
    const char *path;
    unsigned use;
} LdFile;
typedef struct { LdFile *data; size_t count, capacity; } LdFiles;

/* Turns names into paths, in order; a library named twice is one entry with both uses. Every missing library is
 * reported, then false is returned. */
bool ld_find_inputs(const LdOptions *options, LdFiles *files);

/* One library or framework that an object asks for; NULL if there is none. */
char *ld_find_one(const LdOptions *options, const LdInput *input);

void ld_add_string(LdStrings *list, const char *text);

/* The names of a list without wild cards: such a symbol has to be there. */
void ld_patterns_names(const LdPatterns *patterns, LdStrings *names);

/* "rapid-ld: warning: ..."; counted, since -fatal_warnings turns the first one into a failure at the end. */
void ld_warn(const LdOptions *options, const char *format, ...) __attribute__((format(printf, 2, 3)));
size_t ld_warnings(void);

#endif
