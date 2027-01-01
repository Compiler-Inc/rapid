/*
 * gate.h: the last look at an object before it is written. It knows nothing of how the object was made: it compares
 * what the declarations promise with what is there. A failure is our bug; the file goes to the stock compiler.
 */
#ifndef RAPIDC_ONE_GATE_H
#define RAPIDC_ONE_GATE_H

#include "em.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum GateKind { GATE_FUNCTION = 0, GATE_RECORD, GATE_STORAGE, GATE_ABSOLUTE } GateKind;
typedef struct GateSymbol {
    const char *symbol;
    IrLinkage linkage;           /* PUBLIC, PUBLIC_NON_ABI, HIDDEN or SHARED */
    GateKind kind;
    uint32_t file;               /* the file of the module that defines it; ONE_NO_FILE: every one that uses it (SHARED) */
    const char *what;            /* "function", "metadata accessor", "method descriptor", ... */
    uint32_t since;              /* sym_since: other modules may meet a library that does not have it yet */
} GateSymbol;

/* All symbols that the files of this module may expect from each other and other modules from this one, computed from the
 * declarations alone, by name. Made once for the module, before the workers start; the checks of a file then only look
 * names up. What is not known about the symbols of one file refuses that file; NULL: every file is refused. */
typedef struct GateIndex GateIndex;
const GateIndex *gate_index(OneCx *cx);
const GateSymbol *gate_find(const GateIndex *g, const char *symbol);           /* NULL: nobody promises it */
/* All of them. `*all`: nothing about the symbols of any file is unknown. */
const GateSymbol *gate_symbols(const GateIndex *g, uint32_t *count, bool *all);
/* Those that file cx->file has to define. */
bool gate_expected(OneCx *cx, const GateSymbol **out, uint32_t *count);

/* Before the object is written:
 * 1. every expected symbol is defined with its linkage and kind; no other one is exported; shared helpers are hidden and
 *    may be defined by several files;
 * 2. every undefined symbol is a runtime function, an expected symbol of another file, or in the SDK's or a module's
 *    symbol list. One that is newer than the deployment target must be a weak import (IR_EXTERNAL_WEAK), and if the object
 *    writer cannot mark it so, the file is refused;
 * 3. relocations are inside their sections and hit places that can hold them; record sizes fit their counts;
 * 4. by EmModule.ranges: they cover the sections without overlap; a local branch stays inside its range, a jump that
 *    leaves it has a relocation and is a tail call, calls have relocations; each range of code ends in a return, a jump or
 *    a trap. */
bool gate_check(EmModule *em);
/* The same for the bytes of the finished object, read back: symbol table, weak references, relocations in pairs. Only
 * after both checks, with an empty queue and no refusal, is the file renamed to its final name. `em` NULL, for objects
 * from elsewhere (one_test obj): only what can be told from the bytes alone. */
bool gate_check_object(OneCx *cx, const EmModule *em, const uint8_t *bytes, size_t size);

#ifdef __cplusplus
}
#endif

#endif /* RAPIDC_ONE_GATE_H */
