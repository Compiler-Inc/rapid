/*
 * ir_opt_inlinable.h: lazy @inlinable / @_transparent SDK body materializer.
 *
 * Opt-in under -O / -Osize only. Speculatively lowers reachable SDK external
 * bodies into temporary IR_SHARED definitions before optimization so existing
 * inlining, specialization, loop, ARC, and scalar passes can optimize real
 * standard library code. Any body that fails checking, lowering,
 * canonicalization, or verification is silently rolled back and memoized.
 * After optimization finishes, materialized external bodies are stripped back
 * to declarations with their original external linkage before emission.
 */
#ifndef RAPIDC_ONE_IR_OPT_INLINABLE_H
#define RAPIDC_ONE_IR_OPT_INLINABLE_H

#include "ir.h"

#ifdef __cplusplus
extern "C" {
#endif

/* True when the compiler sees the entire module under -O (either explicitly
 * via -whole-module-optimization or for a single-file module at -O). */
static inline bool ir_opt_module_mode(const OneCx *cx) {
    return cx && cx->options &&
           (cx->options->whole_module ||
            (cx->options->optimize == ONE_LEVEL_SPEED && cx->module && cx->module->file_count == 1));
}

bool ir_opt_available_import(IrModule *m, const IrFunc *f);
bool ir_opt_text_index_query(OneCx *cx, const Dcl *owner, const Dcl *member);
void ir_opt_inlinable_load(IrModule *m);
bool ir_opt_inlinable_expand(IrModule *m, IrFunc *const *batch, uint32_t count);
void ir_opt_inlinable_prune(IrModule *m);
void ir_opt_inlinable_strip(IrModule *m);

#ifdef __cplusplus
}
#endif

#endif /* RAPIDC_ONE_IR_OPT_INLINABLE_H */
