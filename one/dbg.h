/*
 * dbg.h: what a debugger is told besides lines: scopes, variables, where they are, and their types.
 *
 * Swift's debugger asks the runtime and the reflection records how a value is built. All it takes from here for a type
 * is the mangled name and the size, so no fields are described. The type of a generic parameter is a variable of its own
 * that holds the metadata.
 *
 * dbg_vars.c knows the functions, dbg_types.c the types and modules. em_debug.c calls both and has the lines. Nothing
 * here writes code: an object has the same instructions with and without all this.
 */
#ifndef RAPIDC_ONE_DBG_H
#define RAPIDC_ONE_DBG_H

#include "debug_info.h"
#include "em_internal.h"

/* ---- Entries ---- */

typedef struct DbgAttrs { DebugAttribute items[16]; uint32_t count; } DbgAttrs;
static inline DebugAttribute *dbg_attr(DbgAttrs *a, uint16_t name, DebugForm form) {
    DebugAttribute *at = &a->items[a->count++];
    *at = (DebugAttribute){.name = name, .form = (uint8_t)form};
    return at;
}
static inline void dbg_string(DbgAttrs *a, uint16_t name, const char *text) { dbg_attr(a, name, DEBUG_FORM_STRING)->as.string = text; }
static inline void dbg_number(DbgAttrs *a, uint16_t name, uint64_t n) { dbg_attr(a, name, DEBUG_FORM_NUMBER)->as.number = n; }
static inline void dbg_flag(DbgAttrs *a, uint16_t name) { dbg_attr(a, name, DEBUG_FORM_FLAG); }
static inline void dbg_ref(DbgAttrs *a, uint16_t name, const DebugEntry *e) { dbg_attr(a, name, DEBUG_FORM_ENTRY)->as.entry = e; }
/* A new entry with a copy of the attributes, the last one of `parent`. NULL: the caller adds it somewhere later. */
DebugEntry *dbg_entry(OneCx *cx, DebugEntry *parent, uint16_t tag, const DbgAttrs *a);

enum {
    DBG_formal_parameter = 0x05, DBG_lexical_block = 0x0b, DBG_member = 0x0d, DBG_pointer_type = 0x0f,
    DBG_compile_unit = 0x11, DBG_structure_type = 0x13, DBG_typedef = 0x16, DBG_module = 0x1e, DBG_base_type = 0x24,
    DBG_const_type = 0x26, DBG_subprogram = 0x2e, DBG_template_type_parameter = 0x2f, DBG_variable = 0x34
};
enum {
    DBG_AT_location = 0x02, DBG_AT_name = 0x03, DBG_AT_byte_size = 0x0b, DBG_AT_low_pc = 0x11, DBG_AT_high_pc = 0x12,
    DBG_AT_const_value = 0x1c,
    DBG_AT_artificial = 0x34, DBG_AT_data_member_location = 0x38, DBG_AT_decl_file = 0x3a, DBG_AT_decl_line = 0x3b,
    DBG_AT_declaration = 0x3c, DBG_AT_encoding = 0x3e, DBG_AT_external = 0x3f, DBG_AT_frame_base = 0x40,
    DBG_AT_type = 0x49, DBG_AT_ranges = 0x55, DBG_AT_linkage_name = 0x6e, DBG_AT_runtime_class = 0x3fe6
};

/* ---- Types and modules (dbg_types.c) ---- */

typedef struct DbgTypes DbgTypes;
DbgTypes *dbg_types_new(OneCx *cx, DebugEntry *unit);
DebugEntry *dbg_module(DbgTypes *t, const char *name);
/* The entry of a formal or lowered type under `sig`, `constant`: of a `let`. NULL: it has no name that means anything
 * outside of its function, as the type inside an opened existential. */
const DebugEntry *dbg_type(DbgTypes *t, const Ty *ty, const GenSig *sig, bool constant);
/* Of the variable that holds the metadata of a generic parameter with this name in the source. */
const DebugEntry *dbg_metadata_type(DbgTypes *t, const char *name);

/* ---- Functions and variables (dbg_vars.c) ---- */

bool dbg_begin(EmModule *em);
/* What is written next belongs to an instruction with this scope. */
void dbg_at(EmFn *e, const IrScope *scope);
/* The body is written and its plan still there: notes where the variables are. */
void dbg_body(EmFn *e);
void dbg_global(EmModule *em, const IrGlobal *g);
/* The entry of a range of code: a function, a piece of an async one, or with `ir` NULL one that the IR does not know. In
 * the order in which they were written. `f`: what the line table says of it. */
void dbg_function(EmModule *em, const EmRange *range, const IrFunc *ir, const DebugFunction *f);
/* The whole unit, once at the end. */
DebugEntry *dbg_unit(EmModule *em);

#endif
