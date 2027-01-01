#ifndef RAPIDC_ASSET_COMPILE_H
#define RAPIDC_ASSET_COMPILE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * Bundle resource compiler: property lists, string tables, string catalogs and
 * .lproj staging. Every function returns true on success. On failure it returns
 * false, fills `err` when that is non-NULL, and leaves outputs zeroed.
 * No global mutable state: calls on distinct outputs may run concurrently.
 */

typedef enum {
    AC_OK = 0,
    AC_ERR_ARGUMENT,
    AC_ERR_IO,
    AC_ERR_SYNTAX,
    AC_ERR_TYPE,        /* well-formed input that has no property-list meaning */
    AC_ERR_LIMIT,       /* nesting or size limit exceeded */
    AC_ERR_MEMORY
} AcStatus;

typedef struct {
    AcStatus status;
    uint32_t line;      /* 1-based; 0 when no source location applies */
    uint32_t column;    /* 1-based, in bytes */
    char message[256];  /* always NUL-terminated */
} AcError;

typedef struct {
    uint8_t *data;
    size_t size;
} AcBuffer;

typedef enum {
    AC_INPUT_AUTO = 0,  /* sniff: binary, XML, JSON, then old-style text */
    AC_INPUT_XML,
    AC_INPUT_JSON,
    AC_INPUT_TEXT,      /* old-style plist and .strings syntax */
    AC_INPUT_BINARY     /* validated and re-emitted */
} AcInputFormat;

/* One generated file, with a path relative to the bundle root. */
typedef struct {
    char *path;         /* e.g. "en.lproj/Localizable.strings" */
    AcBuffer contents;
} AcOutput;

typedef struct {
    AcOutput *items;    /* sorted by path */
    size_t count;
} AcOutputs;

typedef struct {
    uint32_t plists;    /* property lists compiled */
    uint32_t strings;   /* .strings tables compiled */
    uint32_t catalogs;  /* .xcstrings catalogs compiled */
    uint32_t copied;    /* files copied unchanged */
    uint32_t outputs;   /* files written in total */
} AcStageStats;

/* Any property list to bplist00. */
bool ac_plist_compile(const void *data, size_t size, AcInputFormat format,
                      AcBuffer *out, AcError *err);

/* A .strings table to bplist00. The root must be a dictionary. */
bool ac_strings_compile(const void *data, size_t size, AcBuffer *out, AcError *err);

/*
 * A string catalog to per-language binary .strings and .stringsdict tables.
 * `table` is the catalog's file name without its extension. Keys that differ only
 * in how their accents are encoded are one key, and the first of them counts.
 */
bool ac_xcstrings_compile(const void *data, size_t size, const char *table,
                          AcOutputs *out, AcError *err);

/*
 * Compile and copy every localized resource under `source_dir` into `bundle_dir`:
 * .lproj directories keep their structure, .strings and .stringsdict files become
 * binary, and catalogs expand into the .lproj directories they populate. Other
 * files are copied and stay executable if they were; property lists among them
 * become binary too. Tables are written with sorted keys, as application builds
 * write them. Nothing is written until every input has been read and compiled;
 * then each file is replaced atomically. `stats` may be NULL.
 */
bool ac_stage_lproj(const char *source_dir, const char *bundle_dir,
                    AcStageStats *stats, AcError *err);

/* Path-to-path conveniences; the output file is replaced atomically. */
bool ac_plist_compile_file(const char *input, const char *output,
                           AcInputFormat format, AcError *err);
bool ac_strings_compile_file(const char *input, const char *output, AcError *err);

void ac_buffer_free(AcBuffer *buffer);
void ac_outputs_free(AcOutputs *outputs);

#endif
