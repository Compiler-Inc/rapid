#ifndef RAPIDC_DEBUG_INFO_H
#define RAPIDC_DEBUG_INFO_H

#include "macho_emit.h"

#ifdef __cplusplus
extern "C" {
#endif

/* A unit describes one finished code section. File indices start at zero.
 * Type references start at one, with zero reserved for a void result or
 * the target of an untyped pointer. Forward and recursive references work. */
typedef enum DebugTypeKind {
    DEBUG_BASE, DEBUG_STRUCT, DEBUG_POINTER
} DebugTypeKind;

typedef enum DebugEncoding {
    DEBUG_ADDRESS = 1, DEBUG_BOOLEAN = 2, DEBUG_FLOAT = 4,
    DEBUG_SIGNED = 5, DEBUG_SIGNED_CHAR = 6,
    DEBUG_UNSIGNED = 7, DEBUG_UNSIGNED_CHAR = 8, DEBUG_UTF = 16
} DebugEncoding;

typedef struct DebugField {
    const char *name;
    uint32_t type, offset;
} DebugField;

typedef struct DebugType {
    DebugTypeKind kind;
    const char *name;           /* optional for pointers */
    uint32_t byte_size;         /* pointers are always eight bytes */
    DebugEncoding encoding;     /* base types */
    uint32_t target;            /* pointers */
    const DebugField *fields;   /* structures */
    size_t field_count;
} DebugType;

typedef enum DebugLocation {
    DEBUG_NO_LOCATION, DEBUG_REGISTER, DEBUG_FRAME_OFFSET
} DebugLocation;

typedef struct DebugVariable {
    const char *name;
    uint32_t type;
    uint32_t file, line;
    bool parameter;
    DebugLocation location;
    int32_t value;              /* DWARF register number or signed offset from x29 */
} DebugVariable;

typedef struct DebugLine {
    uint64_t offset;            /* byte offset in the code section */
    uint32_t file, line, column;    /* line 0: code that no line of the source stands for */
    uint32_t flags;             /* DEBUG_LINE_* */
} DebugLine;
enum {
    DEBUG_LINE_CONTINUES = 1,   /* no place to stop at: the line has begun before */
    DEBUG_LINE_BODY = 2         /* the first one behind the prologue */
};

typedef struct DebugFunction {
    const char *name;           /* NULL: the source has none; then there is a linkage name */
    const char *linkage_name;   /* optional, defaults to name */
    uint64_t offset, size;      /* section-relative half-open range */
    uint32_t file, line;        /* line 0: it is declared nowhere */
    bool artificial;            /* made by the compiler */
    bool external;              /* seen outside of its unit */
    uint32_t return_type;
    const DebugVariable *variables;
    size_t variable_count;
    const DebugLine *lines;     /* nondecreasing offsets within this function */
    size_t line_count;          /* zero maps the entire function to its declaration */
} DebugFunction;

/* A tree of entries with any tags and attributes, for units that need more than the fixed forms above. The caller owns
 * the memory. An entry belongs to one unit and stands in it once. */
typedef enum DebugForm {
    DEBUG_FORM_STRING, DEBUG_FORM_NUMBER, DEBUG_FORM_FLAG, DEBUG_FORM_ENTRY, DEBUG_FORM_ADDRESS, DEBUG_FORM_RANGES,
    DEBUG_FORM_EXPRESSION,      /* `length` bytes of a location */
    DEBUG_FORM_STORAGE          /* the location of a global: `length` is its symbol in the builder; `number` the address if linked */
} DebugForm;

typedef struct DebugRange {
    uint64_t start, end;        /* offsets in the code section */
} DebugRange;

typedef struct DebugAttribute {
    uint16_t name;              /* DW_AT_* */
    uint8_t form;               /* DebugForm */
    uint32_t length;            /* bytes of an expression, number of ranges, symbol of storage */
    union {
        const char *string;
        uint64_t number;        /* also an offset in the code section */
        const struct DebugEntry *entry;
        const DebugRange *ranges;
        const uint8_t *bytes;
    } as;
} DebugAttribute;

typedef struct DebugEntry {
    uint16_t tag;               /* DW_TAG_* */
    const DebugAttribute *attributes;
    uint32_t attribute_count;
    struct DebugEntry *parent, *first, *last, *next;    /* see debug_entry_add */
    uint32_t offset, abbreviation;                      /* set by the writer; zero before */
} DebugEntry;

/* `child` becomes the last one of `parent`. */
static inline void debug_entry_add(DebugEntry *parent, DebugEntry *child) {
    child->parent = parent;
    if (parent->last) parent->last->next = child; else parent->first = child;
    parent->last = child;
}

typedef struct DebugUnit {
    const char *directory;
    const char *producer;       /* optional */
    const char *const *files;   /* compilation file first, relative or absolute paths */
    size_t file_count;
    const DebugType *types;
    size_t type_count;
    const DebugFunction *functions; /* disjoint ranges in any order */
    size_t function_count;
    /* NULL, or the unit's own entry. Its attributes follow those of every unit, its children are all that is written:
     * the functions above then give only their ranges and lines, and there are no `types`. */
    DebugEntry *root;
} DebugUnit;

/* Append one DWARF 5 unit to an arm64 object before me_write_obj().
 * The builder takes ownership of the resulting sections. All inputs are
 * borrowed for the call. On failure the builder remains unchanged.
 * Finalize section sizes and alignments through text_section before calling. */
bool debug_info_emit(MeBuilder *builder, int text_section, const DebugUnit *unit);

typedef struct DebugSection {
    const char *name;
    uint8_t *data;
    size_t size;
} DebugSection;

typedef struct DebugSections {
    DebugSection sections[16];
    size_t count;
} DebugSections;

/* Emit one or more units in input order with no relocations. Function and
 * line offsets are absolute linked addresses. File and type indices remain
 * local to their unit. Inputs are borrowed for the call. Pass a fresh output
 * or one cleared by debug_info_free(). On failure the output is empty. */
bool debug_info_link(const DebugUnit *units, size_t count, DebugSections *out);

/* Release the owned section bytes and clear the result. Names are static. */
void debug_info_free(DebugSections *sections);

#ifdef __cplusplus
}
#endif
#endif
