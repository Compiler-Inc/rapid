#ifndef RAPIDC_DIAGNOSTICS_H
#define RAPIDC_DIAGNOSTICS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct DiagEngine DiagEngine;
typedef uint32_t DiagFile; /* one-based handle, zero denotes failure */

typedef enum DiagSeverity {
    DIAG_ERROR, DIAG_WARNING, DIAG_NOTE, DIAG_REMARK, DIAG_SEVERITY_COUNT
} DiagSeverity;

typedef enum DiagFormat {
    DIAG_PLAIN, DIAG_COLOR, DIAG_JSON, DIAG_EDITOR, DIAG_AUTO
} DiagFormat;

typedef enum DiagCode {
    DIAG_CUSTOM, DIAG_EXPECTED_TOKEN, DIAG_EXPECTED_EXPRESSION, DIAG_UNTERMINATED_STRING,
    DIAG_TYPE_MISMATCH, DIAG_MISSING_ARGUMENT, DIAG_AMBIGUOUS_USE, DIAG_OPTIONAL_UNWRAP,
    DIAG_UNRESOLVED_NAME, DIAG_INVALID_REDECLARATION, DIAG_UNUSED_VARIABLE, DIAG_PREVIOUS_DECL,
    DIAG_UNSUPPORTED_LOWERING, DIAG_INVALID_LAYOUT, DIAG_SPECIALIZATION,
    DIAG_MISSING_AWAIT, DIAG_NON_SENDABLE, DIAG_ACTOR_ISOLATION, DIAG_MAIN_ACTOR,
    DIAG_CODE_COUNT
} DiagCode;

typedef struct DiagDescriptor {
    const char *id, *category, *message;
    DiagSeverity severity;
} DiagDescriptor;

typedef struct DiagLocation {
    size_t line, column;        /* one-based line and Unicode scalar column */
    size_t byte_column;         /* one-based UTF-8 column for editor tools */
    size_t display_column;      /* one-based position after expanding tabs */
} DiagLocation;

typedef struct DiagRange {
    DiagFile file;
    size_t start, end;          /* half-open byte offsets, equal for insertion */
} DiagRange;

typedef struct DiagFixIt {
    DiagRange range;
    const char *replacement;    /* empty string deletes the range */
} DiagFixIt;

/* The engine copies the range and optional label when recording a diagnostic. */
typedef struct DiagSpan {
    DiagRange range;
    const char *label;
} DiagSpan;

typedef struct Diagnostic {
    DiagCode code;
    DiagSeverity severity;
    DiagRange range;
    const char *message;        /* NULL selects the code's default message */
    const DiagFixIt *fixits;
    size_t fixit_count;
} Diagnostic;

typedef struct DiagOptions {
    size_t error_limit;         /* zero means unlimited */
    unsigned tab_width;         /* zero selects four */
    bool warnings_as_errors;
    bool suppress_warnings;     /* incompatible with warnings_as_errors */
} DiagOptions;

typedef enum DiagResult {
    DIAG_RECORDED, DIAG_DUPLICATE, DIAG_SUPPRESSED, DIAG_LIMIT_REACHED,
    DIAG_INVALID, DIAG_NO_MEMORY
} DiagResult;

const DiagDescriptor *diag_descriptor(DiagCode code);
const DiagDescriptor *diag_find_code(const char *id);
const char *diag_severity_name(DiagSeverity severity);

DiagEngine *diag_create(const DiagOptions *options);
void diag_destroy(DiagEngine *engine);
void diag_clear(DiagEngine *engine); /* retain files, options and suppression */

/* The engine copies paths, source bytes, messages and fix-its. A lookup
 * inside a multibyte scalar maps to its start. EOF is a valid position.
 * The returned line slice excludes the line terminator and is borrowed. */
DiagFile diag_add_source(DiagEngine *engine, const char *path, const char *text, size_t length);
const char *diag_path(const DiagEngine *engine, DiagFile file);
const char *diag_line(const DiagEngine *engine, DiagFile file, size_t line, size_t *length);
bool diag_locate(const DiagEngine *engine, DiagFile file, size_t offset, DiagLocation *out);

bool diag_suppress(DiagEngine *engine, DiagCode code, bool suppress);
/* Accept -warnings-as-errors, -no-warnings-as-errors and -suppress-warnings.
 * An unknown or conflicting flag leaves the engine unchanged. The policy
 * affects future diagnostics only. The predicate does not allocate. */
bool diag_apply_flag(DiagEngine *engine, const char *flag);
bool diag_set_warning_flags(DiagEngine *engine, bool as_errors, bool suppress);
bool diag_would_emit(const DiagEngine *engine, DiagCode code, DiagSeverity severity);

/* Ranges must be on UTF-8 boundaries. Fix-its may be unordered but cannot
 * overlap or share a start in one file. Suppression precedes promotion. */
DiagResult diag_emit(DiagEngine *engine, const Diagnostic *diagnostic);
DiagResult diag_report(DiagEngine *engine, DiagCode code, DiagRange range, const char *message);
/* Policy and error limits are checked before formatting. */
DiagResult diag_reportf(DiagEngine *engine, DiagCode code, DiagRange range, const char *format, ...);

/* Use SIZE_MAX for a top-level diagnostic. A child must be a note attached
 * to an existing top-level diagnostic. On success or duplicate, index
 * receives the stable record number. All other results set it to SIZE_MAX.
 * Edits and secondary spans are canonicalized without modifying the input. */
DiagResult diag_push(DiagEngine *engine, const Diagnostic *diagnostic, const DiagSpan *spans,
                     size_t span_count, size_t parent, size_t *index);
DiagResult diag_emit_spans(DiagEngine *engine, const Diagnostic *diagnostic,
                           const DiagSpan *spans, size_t count);
DiagResult diag_emit_note(DiagEngine *engine, size_t parent, const Diagnostic *note);
size_t diag_count(const DiagEngine *engine);
size_t diag_severity_count(const DiagEngine *engine, DiagSeverity severity);
size_t diag_limited_count(const DiagEngine *engine);
/* Borrowed until the next successful emission, clear or destroy. */
const Diagnostic *diag_get(const DiagEngine *engine, size_t index);

const DiagSpan *diag_spans(const DiagEngine *engine, size_t index, size_t *count);
/* Links return SIZE_MAX at end or for invalid indices. */
size_t diag_parent(const DiagEngine *engine, size_t index);
size_t diag_first_note(const DiagEngine *engine, size_t parent);
size_t diag_next_note(const DiagEngine *engine, size_t index);

/* Serialized v2 diagnostics preserve file IDs and byte offsets, highlights,
 * fix-its and nested notes. The wire format omits secondary span labels.
 * Free the returned binary buffer after use. Failure returns NULL and sets
 * an optional length to zero. */
unsigned char *diag_serialize(const DiagEngine *engine, size_t *length);
bool diag_write_dia(const DiagEngine *engine, const char *path);

/* Returned buffers are NUL-terminated and caller-owned. Lengths are optional.
 * Apply edits to a copy, leaving all original locations intact. */
char *diag_apply_fixits(const DiagEngine *engine, size_t index, DiagFile file, size_t *length);
/* Plain diagnostics use scalar columns, editor output uses byte columns.
 * DIAG_AUTO selects color only when printing to a terminal without NO_COLOR.
 * JSON is an array in insertion order. It includes half-open byte ranges,
 * fix-its, optional spans, and parent/notes indices for attached notes. */
char *diag_render(const DiagEngine *engine, DiagFormat format, size_t *length);
bool diag_print(const DiagEngine *engine, DiagFormat format, FILE *stream);

#ifdef __cplusplus
}
#endif
#endif
