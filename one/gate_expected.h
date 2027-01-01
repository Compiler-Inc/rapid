/*
 * gate_expected.h: between gate_expected.c and gate.c. Nobody else includes this.
 */
#ifndef RAPIDC_ONE_GATE_EXPECTED_H
#define RAPIDC_ONE_GATE_EXPECTED_H

#include "gate.h"
#include "sym.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The promises of one file; they stand together in the index. */
const GateSymbol *gate_of_file(const GateIndex *g, uint32_t file, uint32_t *count);

/* False: something about the symbols of that file could not be told, and `cx` is refused for it. */
bool gate_knows_file(OneCx *cx, const GateIndex *g, uint32_t file);
bool gate_knows_all(const GateIndex *g);

static inline bool gate_required(OneCx *cx, const GateIndex *g, const GateSymbol **out, uint32_t *count) {
    *out = NULL;
    *count = 0;
    if (!g || cx->file >= cx->module->file_count) return false;
    if (cx->whole_object) {
        if (!gate_knows_all(g)) {
            for (uint32_t i = 0; i < cx->module->file_count; ++i)
                (void)gate_knows_file(cx, g, i);
            return false;
        }
        bool all;
        *out = gate_symbols(g, count, &all);
        return all;
    }
    if (!gate_knows_file(cx, g, cx->file)) return false;
    *out = gate_of_file(g, cx->file, count);
    return true;
}

/* A function without a body whose symbol the source writes out: somebody else defines it, in whatever file is linked. */
bool gate_declared_only(const Dcl *d);

/* Asked for in sym.h: the descriptor of a requirement of `proto` that is no function. NULL: not known. */
const char *sym_requirement(OneCx *cx, const Dcl *proto, const DclReq *req);

/* Asked for in dcl.h: whether a library that this file can link has that symbol (without its underscore), and since when.
 * One lookup by name in the images. */
typedef enum GateExport { GATE_EXPORT_UNKNOWN = 0, GATE_EXPORT_NO, GATE_EXPORT_YES } GateExport;
GateExport gate_library_symbol(OneCx *cx, const char *symbol, uint32_t *introduced);
/* Whether any library of the SDK has it, linked or not. */
bool gate_library_lists(OneCx *cx, const char *symbol);

/* For tests: whether an object from elsewhere defines what file cx->file promises, and nothing else for others. */
/* The `what` of a private function that stands in the table of a visible class. An optimized stock object marks
 * some of them as one of many definitions: both are right. */
extern const char gate_private_in_table[];

bool gate_check_promises(OneCx *cx, const uint8_t *bytes, size_t size);

#ifdef __cplusplus
}
#endif

#endif /* RAPIDC_ONE_GATE_EXPECTED_H */
