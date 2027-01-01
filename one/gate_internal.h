/*
 * gate_internal.h: what the files gate*.c share, and tools/obj_compare.c with them. Nobody else includes this.
 *
 * An object is looked at in one form, GateObj, whether it is still in the builder or already in bytes, so that both looks
 * run the same checks. Nothing here needs a OneCx: gate.c turns a reason into a refusal.
 */
#ifndef RAPIDC_ONE_GATE_INTERNAL_H
#define RAPIDC_ONE_GATE_INTERNAL_H

#include "arena.h"

#include <mach-o/arm64/reloc.h>
#include <mach-o/loader.h>
#include <mach-o/nlist.h>
#include <mach-o/reloc.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct GateSect {
    char segment[17], name[17];
    const uint8_t *data;           /* NULL: zero-filled */
    uint64_t address, size;
    uint32_t flags, align;         /* align: power of two */
    const uint8_t *relocs;         /* relocation_info, perhaps not aligned: gate_reloc */
    uint32_t reloc_count;
    bool code, debug;              /* debug: also the unwind tables, which the linker rewrites */
} GateSect;

typedef struct GateSym {
    const char *name;              /* as in the object, with its leading underscore */
    int32_t section;               /* -1: undefined, -2: absolute */
    uint64_t offset;               /* in the section */
    bool external, hidden;         /* hidden: seen by the other files of the module only; `external` is set too */
    bool weak_def, weak_ref, alt_entry;
    bool kept;                     /* the linker may not take it out with -dead_strip */
} GateSym;

typedef struct GateObj {
    GateSect *sections; uint32_t section_count;
    GateSym *symbols; uint32_t symbol_count;
    uint32_t *slots, slot_mask;    /* symbol by name */
    const char *twice;             /* an external name that two symbols have, or NULL */
    uint32_t platform, min_os;     /* 0, 0 from a builder */
    const struct data_in_code_entry *in_code; uint32_t in_code_count;
    bool built;                    /* from a builder: section addresses are made up */
} GateObj;

/* The first reason is kept. */
typedef struct GateWhy {
    Arena *arena;
    const char *text;              /* NULL: nothing wrong. No names from the program */
    const char *symbol;            /* what it is about, or NULL */
} GateWhy;
bool gate_fail(GateWhy *why, const char *symbol, const char *fmt, ...) __attribute__((format(printf, 3, 4)));

/* gate_read.c. `bytes` has to stay as long as `out` is used. */
bool gate_read_object(Arena *arena, const uint8_t *bytes, size_t size, GateObj *out, GateWhy *why);
bool gate_index_symbols(Arena *arena, GateObj *o);             /* fills `slots`; false: no memory */
const GateSym *gate_symbol(const GateObj *o, const char *name);        /* with its underscore; NULL: none */
struct relocation_info gate_reloc(const GateSect *s, uint32_t i);
uint32_t gate_u32(const GateSect *s, uint64_t at);             /* `at` has been checked */
uint64_t gate_u64(const GateSect *s, uint64_t at);

/* Added to the address of a text in the object word of a constant String: the text lies 32 bytes behind it, and the
 * highest bit is set. */
#define GATE_TEXT_OBJECT (INT64_MAX - 31)

/* A run of a section that belongs to one symbol. */
typedef struct GateSpan {
    int32_t section;
    uint32_t start, end;
    const char *symbol;            /* NULL: padding */
    bool code;
    bool strict;                   /* our own function: a call of something that never returns is no end */
    bool resume;                   /* entered through a pointer */
} GateSpan;
/* From the symbols that are not alternative entries, in the order of sections and offsets. */
bool gate_spans(Arena *arena, const GateObj *o, GateSpan **out, uint32_t *count, GateWhy *why);

/* gate_reloc.c */
bool gate_check_relocations(Arena *arena, const GateObj *o, GateWhy *why);
/* gate_record.c: sizes against counts, by section and by the kind of symbol. */
bool gate_check_records(const GateObj *o, const GateSpan *spans, uint32_t count, GateWhy *why);
/* gate_code.c: branches and ends of functions. */
bool gate_check_code(Arena *arena, const GateObj *o, const GateSpan *spans, uint32_t count, GateWhy *why);

/* gate_runtime.c: whether `name` (without underscore) is a function or variable of the language runtimes, and since which
 * version of iOS. */
#define GATE_AS_NEW_AS_SDK UINT32_MAX
bool gate_is_runtime(const char *name, uint32_t *introduced);

#ifdef __cplusplus
}
#endif

#endif /* RAPIDC_ONE_GATE_INTERNAL_H */
