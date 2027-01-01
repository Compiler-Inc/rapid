/*
 * em_stubs.c: weak stubs for everything in em.h, gate.h and sym_rt.h (see stub.h).
 */
#include "stub.h"

#include "abi_internal.h"
#include "dbg.h"
#include "em_closure.h"
#include "em_internal.h"
#include "em_meta.h"
#include "em_regalloc.h"
#include "gate.h"
#include "rec_objc.h"

/* ---- One handler for each op and Builtin function ---- */

#define IR_OP(ID, name, operands, results, attributes, flags) \
    STUB(bool, em_op_##name, (EmFn *e, const IrInst *i)) { \
        return one_todo(e->cx, ONE_EMIT, ONE_CAP_BASE, i->loc, __func__); \
    }
#include "ir_ops.def"

#define ONE_BUILTIN(ID, name, operands, results, who, flags) \
    STUB(bool, em_builtin_##ID, (EmFn *e, const IrInst *i)) { \
        return one_todo(e->cx, ONE_EMIT, ONE_CAP_CLIENT_BODIES, i->loc, __func__); \
    }
#include "builtins.def"
#undef ONE_BUILTIN

#define TODO(cx) (void)one_todo((cx), ONE_EMIT, ONE_CAP_BASE, one_no_loc(), __func__)

/* ---- em.h ---- */

STUB(EmMem, em_home, (EmFn *e, const IrValue *v)) { TODO(e->cx); return (EmMem){0}; }
STUB(EmMem, em_scratch, (EmFn *e, uint32_t size, uint32_t align)) { TODO(e->cx); return (EmMem){0}; }
STUB(int, em_hold, (EmFn *e)) { TODO(e->cx); return -1; }
#undef em_ok
STUB(bool, em_ok, (const EmFn *e)) { return false; }
STUB(int, em_label, (EmFn *e)) { TODO(e->cx); return 0; }
STUB(void, em_place, (EmFn *e, int label)) { TODO(e->cx); }
STUB(void, em_jump, (EmFn *e, int label)) { TODO(e->cx); }
STUB(void, em_jump_zero, (EmFn *e, int reg, bool is64, bool if_zero, int label)) { TODO(e->cx); }
STUB(void, em_jump_cond, (EmFn *e, uint32_t cond, int label)) { TODO(e->cx); }
STUB(void, em_jump_bit, (EmFn *e, int reg, uint32_t bit, bool if_zero, int label)) { TODO(e->cx); }
STUB(bool, em_edge, (EmFn *e, const IrInst *term, uint32_t index)) { TODO(e->cx); return false; }
STUB(bool, em_dynamic_alloc, (EmFn *e, const IrValue *owner)) { TODO(e->cx); return false; }
STUB(bool, em_dynamic_free, (EmFn *e, const IrValue *owner)) { TODO(e->cx); return false; }
STUB(void, em_load, (EmFn *e, int reg, EmMem from, uint32_t size)) { TODO(e->cx); }
STUB(void, em_store, (EmFn *e, int reg, EmMem to, uint32_t size)) { TODO(e->cx); }
STUB(void, em_load_fp, (EmFn *e, int reg, EmMem from, uint32_t size)) { TODO(e->cx); }
STUB(void, em_store_fp, (EmFn *e, int reg, EmMem to, uint32_t size)) { TODO(e->cx); }
STUB(void, em_lea, (EmFn *e, int reg, EmMem mem)) { TODO(e->cx); }
STUB(void, em_copy_bytes, (EmFn *e, EmMem to, EmMem from, uint32_t size)) { TODO(e->cx); }
STUB(void, em_get, (EmFn *e, int reg, const IrValue *v)) { TODO(e->cx); }
STUB(void, em_put, (EmFn *e, int reg, const IrValue *v)) { TODO(e->cx); }
STUB(void, em_get_addr, (EmFn *e, int reg, const IrValue *addr)) { TODO(e->cx); }
STUB(bool, em_value_op, (EmFn *e, EmValueOp op, const Ty *lowered, EmMem to, EmMem from)) { TODO(e->cx); return false; }
STUB(void, em_retain, (EmFn *e, int reg, const Ty *type)) { TODO(e->cx); }
STUB(void, em_release, (EmFn *e, int reg, const Ty *type)) { TODO(e->cx); }
STUB(bool, em_enum_tag, (EmFn *e, const Ty *type, EmMem value, int reg)) { TODO(e->cx); return false; }
STUB(bool, em_enum_inject, (EmFn *e, const Ty *type, const Dcl *the_case, EmMem value)) { TODO(e->cx); return false; }
STUB(bool, em_metadata, (EmFn *e, int reg, const Ty *type)) {
    (void)reg;
    return one_refuse(e->cx, ONE_EMIT, ONE_WHY_TODO, ONE_CAP_BASE, one_no_loc(), "em_metadata of %s", ty_str(e->cx, type));
}
STUB(bool, em_witness_table, (EmFn *e, int reg, const Conf *conf)) { TODO(e->cx); return false; }
STUB(bool, em_conf_source,
     (EmModule *em, const Conf *c, SrcLoc loc, const char **sym, bool *here, bool *call, bool *weak)) {
    return one_todo(em->cx, ONE_EMIT, ONE_CAP_PROTOCOLS, loc, __func__);
}
STUB(void, em_conf_may_be_missing, (EmModule *em, const char *symbol)) { TODO(em->cx); }
STUB(void, em_object_class, (EmFn *e, int reg, int object, const RtDecl *cls)) { TODO(e->cx); }
STUB(bool, em_metadata_state, (EmFn *e, const Ty *type, uint32_t request)) { TODO(e->cx); return false; }
STUB(bool, em_metatype, (EmFn *e, int reg, const Ty *metatype)) { TODO(e->cx); return false; }
STUB(bool, em_size_align, (EmFn *e, int size_reg, int align_reg, const Ty *type)) { TODO(e->cx); return false; }
STUB(bool, em_field_addr,
     (EmFn *e, int reg, const Ty *base, const Dcl *field, int base_reg)) {
    TODO(e->cx); return false;
}
STUB(bool, em_bind_opened,
     (EmFn *e, const Ty *opened, EmMem metadata, EmMem tables, uint32_t table_count)) {
    TODO(e->cx); return false;
}
STUB(void, em_symbol, (EmFn *e, int reg, const char *symbol, bool here)) { TODO(e->cx); }
STUB(void, em_runtime, (EmFn *e, const char *function)) { TODO(e->cx); }
STUB(void, em_const, (EmFn *e, int reg, uint64_t value)) { TODO(e->cx); }
STUB(bool, em_call, (EmFn *e, const IrInst *inst, const AbiCall *abi)) { TODO(e->cx); return false; }
STUB(bool, em_foreign_call, (EmFn *e, const IrInst *inst, const AbiCall *abi)) { TODO(e->cx); return false; }
STUB(bool, em_prologue, (EmFn *e)) { TODO(e->cx); return false; }
STUB(bool, em_epilogue, (EmFn *e, const IrInst *inst)) { TODO(e->cx); return false; }
STUB(bool, em_pass, (EmFn *e, EmMem value, const AbiPiece *pieces, const AbiSpot *spots, uint32_t count, bool outgoing)) { TODO(e->cx); return false; }
STUB(bool, em_stack_function, (EmModule *em, IrFunc *f, EmFrame frame)) { TODO(em->cx); return false; }
STUB(bool, em_blocks, (EmFn *e)) { TODO(e->cx); return false; }
STUB(const AbiCall *, abi_plan_checked, (OneCx *cx, const IrSig *sig, const Substs *subs, const GenSig *in, const char **why)) { TODO(cx); return NULL; }
STUB(const AbiCall *, abi_entry_checked, (OneCx *cx, const IrFunc *f, const char **why)) { TODO(cx); return NULL; }
STUB(void, em_frame_open, (EmFn *e)) { TODO(e->cx); }
STUB(void, em_frame_close, (EmFn *e)) { TODO(e->cx); }
STUB(const AbiBox *, em_closure_context, (EmFn *e, const IrInst *i)) { TODO(e->cx); return NULL; }
STUB(bool, em_coro_function, (EmModule *em, IrFunc *f)) { TODO(em->cx); return false; }
STUB(EmModule *, em_module_new, (OneCx *cx, IrModule *ir, CgModule *cg)) { TODO(cx); return NULL; }
STUB(bool, em_function, (EmModule *em, IrFunc *f)) { TODO(em->cx); return false; }
STUB(bool, em_global, (EmModule *em, IrGlobal *g)) { TODO(em->cx); return false; }
STUB(bool, em_finish, (EmModule *em)) { TODO(em->cx); return false; }
STUB(void, em_debug_loc, (EmFn *e, SrcLoc loc)) { TODO(e->cx); }
STUB(bool, em_write_dispatch_thunk, (EmModule *em, RqItem *item)) { TODO(em->cx); return false; }
STUB(bool, em_write_partial_apply, (EmModule *em, RqItem *item)) { TODO(em->cx); return false; }
STUB(bool, em_write_box, (EmModule *em, RqItem *item)) { TODO(em->cx); return false; }
STUB(bool, em_write_block_descriptor, (EmModule *em, RqItem *item)) { TODO(em->cx); return false; }
STUB(bool, em_write_metadata, (EmModule *em, RqItem *item)) { TODO(em->cx); return false; }
STUB(bool, em_write_metadata_access, (EmModule *em, RqItem *item)) { TODO(em->cx); return false; }
STUB(bool, em_write_opaque_descriptor, (EmModule *em, RqItem *item)) { TODO(em->cx); return false; }
STUB(bool, em_write_keypath_pattern, (EmModule *em, RqItem *item)) { TODO(em->cx); return false; }
STUB(bool, em_write_witness_table, (EmModule *em, RqItem *item)) { TODO(em->cx); return false; }
STUB(bool, em_write_witness_table_access, (EmModule *em, RqItem *item)) { TODO(em->cx); return false; }
STUB(bool, em_write_protocol, (EmModule *em, RqItem *item)) { TODO(em->cx); return false; }
STUB(bool, em_write_objc_ref, (EmModule *em, RqItem *item)) { TODO(em->cx); return false; }

#undef TODO
#define TODO(cx) (void)one_todo((cx), ONE_DATA, ONE_CAP_BASE, one_no_loc(), __func__)

/* ---- sym_rt.h ---- */

STUB(const RtType *, sym_rt_type,
     (OneCx *cx, const Ty *t, const GenSig *sig, const Ty *const *open, uint32_t open_count)) {
    TODO(cx); return NULL;
}
STUB(const RtDecl *, sym_rt_decl, (OneCx *cx, const Dcl *d)) { TODO(cx); return NULL; }
STUB(bool, sym_has_shape, (const Ty *t)) { (void)t; return false; }
STUB(bool, sym_rt_shape, (OneCx *cx, struct RtEmit *e, const Ty *t, SymShape *out)) { TODO(cx); return false; }
STUB(const Dcl *, sym_rt_source, (OneCx *cx, const RtDecl *d)) { TODO(cx); return NULL; }
STUB(bool, sym_rt_thunks, (OneCx *cx, struct RtEmit *e, const Dcl *cls, SrcLoc loc)) { TODO(cx); return false; }
STUB(bool, sym_c_bytes, (OneCx *cx, const Dcl *type, const SymBytes **out, uint32_t *count)) { (void)cx; (void)type; (void)out; (void)count; return false; }
STUB(void, sym_rt_members, (OneCx *cx, struct RtEmit *e)) { (void)cx; (void)e; }
STUB(const GenSig *, sym_rt_members_in, (OneCx *cx, const GenSig *sig)) { (void)cx; (void)sig; return NULL; }
STUB(void, sym_rt_names, (OneCx *cx, struct RtEmit *e)) { (void)cx; (void)e; }
STUB(const RtGenericSig *, sym_rt_sig,
     (OneCx *cx, const GenSig *sig, const Ty *const *open, uint32_t open_count)) {
    TODO(cx); return NULL;
}

#undef TODO
#define TODO(cx) (void)one_todo((cx), ONE_OBJECT, ONE_CAP_BASE, one_no_loc(), __func__)

/* ---- gate.h ---- */

STUB(const GateIndex *, gate_index, (OneCx *cx)) { TODO(cx); return NULL; }
STUB(const GateSymbol *, gate_symbols, (const GateIndex *g, uint32_t *count, bool *all)) { *count = 0; *all = false; return NULL; }
STUB(const GateSymbol *, gate_find, (const GateIndex *g, const char *symbol)) { return NULL; }
STUB(bool, gate_expected, (OneCx *cx, const GateSymbol **out, uint32_t *count)) { TODO(cx); return false; }
STUB(bool, gate_check, (EmModule *em)) { TODO(em->cx); return false; }
STUB(bool, gate_check_object, (OneCx *cx, const EmModule *em, const uint8_t *bytes, size_t size)) {
    TODO(cx); return false;
}

/* ---- em_box.c, rec_objc_type.c ---- */

STUB(bool, em_fixed_box_offset, (EmFn *e, const Ty *type, uint32_t *out_offset)) {
    (void)e; (void)type; (void)out_offset; return false;
}
STUB(bool, em_can_fold_literal_apply, (const EmFn *e, const IrInst *i)) {
    (void)e; (void)i; return false;
}
STUB(uint32_t, em_single_element_move, (const EmFn *e, const IrInst *i)) {
    (void)e; (void)i; return 0;
}
STUB(bool, em_try_fold_literal_apply, (EmFn *e, const IrInst *i)) {
    (void)e; (void)i; return false;
}
STUB(bool, em_add_func,
     (EmModule *em, const char *symbol, const IrSig *sig, const AbiBox *context, SrcLoc loc, IrB *out)) {
    TODO(em->cx); return false;
}
STUB(IrValue *, em_ir_at, (IrB *b, IrValue *pointer, uint32_t offset)) { return NULL; }
STUB(IrValue *, em_ir_addr, (IrB *b, IrValue *pointer, const Ty *type)) { return NULL; }
STUB(void, em_record_begin, (EmModule *em, const char *symbol, uint32_t *start)) { TODO(em->cx); *start = 0; }
STUB(bool, em_record_end, (EmModule *em, const char *symbol, uint32_t start)) { TODO(em->cx); return false; }
STUB(bool, objc_encode, (OneCx *cx, const Dcl *of, const Ty *t, ObjcForm form, OneText *out, ObjcValue *value)) {
    TODO(cx); return false;
}

/* ---- dbg.h ---- */

STUB(bool, dbg_begin, (EmModule *em)) { TODO(em->cx); return false; }
STUB(void, dbg_at, (EmFn *e, const IrScope *scope)) { TODO(e->cx); }
STUB(void, dbg_body, (EmFn *e)) { TODO(e->cx); }
STUB(void, dbg_global, (EmModule *em, const IrGlobal *g)) { TODO(em->cx); }
STUB(void, dbg_function, (EmModule *em, const EmRange *range, const IrFunc *ir, const DebugFunction *f)) { TODO(em->cx); }
STUB(DebugEntry *, dbg_unit, (EmModule *em)) { TODO(em->cx); return NULL; }

/* ---- em_regalloc.h ---- */

STUB(bool, em_addr_is_dead_after_fold, (EmFn *e, const IrValue *v)) { return false; }

STUB(bool, em_literal_all_inline_imm, (const EmFn *e, const IrInst *lit, const IrValue *v)) {
    (void)e; (void)lit; (void)v;
    return false;
}
