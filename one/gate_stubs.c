/*
 * gate_stubs.c: two questions that sym.h and dcl.h cannot answer yet (REVIEW_BUILDERS.md, P36). The strong definitions
 * take their place; until then the answer is that it is not known, and the file is refused.
 */
#include "gate_expected.h"

__attribute__((weak)) const char *sym_requirement(OneCx *cx, const Dcl *proto, const DclReq *req) {
    (void)cx, (void)proto, (void)req;
    return NULL;
}

__attribute__((weak)) GateExport gate_library_symbol(OneCx *cx, const char *symbol, uint32_t *introduced) {
    (void)cx, (void)symbol, (void)introduced;
    return GATE_EXPORT_UNKNOWN;
}

__attribute__((weak)) bool gate_library_lists(OneCx *cx, const char *symbol) {
    (void)cx, (void)symbol;
    return true;
}
