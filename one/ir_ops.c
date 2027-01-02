/*
 * ir_ops.c: what is known about each op and each Builtin function, from ir_ops.def and builtins.def, and how each op
 * is written as text.
 */
#include "ir_priv.h"

#include <pthread.h>
#include <stdatomic.h>

const IrOpInfo ir_op_info[IR_OP_COUNT] = {
    {"none", "", "", "", 0},
#define IR_OP(ID, name, operands, results, attributes, flags) \
    {#name, operands, results, attributes, IR_OPF_##flags},
#include "ir_ops.def"
};

const IrBuiltinInfo ir_builtins[IR_BI_COUNT] = {
    {"", "", "", IR_BI_LOWER, 0},
#define ONE_BUILTIN(ID, name, operands, results, who, flags) \
    {name, operands, results, IR_BI_##who, IR_BIF_##flags},
#include "builtins.def"
#undef ONE_BUILTIN
};

const char *const ir_syntax[IR_OP_COUNT] = {
    /* memory */
    [IR_ALLOC_STACK_OP] = "T{, V}",
    [IR_DEALLOC_STACK_OP] = "1",
    [IR_ALLOC_BOX_OP] = "T{, V}",
    [IR_PROJECT_BOX_OP] = "1, T",
    [IR_DEALLOC_BOX_OP] = "1, T",
    [IR_ALLOC_REF_OP] = "[objc]{[tail_elems U * 1] }T",
    [IR_ALLOC_REF_DYNAMIC_OP] = "[objc]{[tail_elems U * 2] }1, T",
    [IR_DEALLOC_REF_OP] = "1",
    [IR_DEALLOC_PARTIAL_REF_OP] = "1, 2",
    [IR_LOAD_OP] = "[take][copy][trivial]1",
    [IR_LOAD_BORROW_OP] = "1",
    [IR_STORE_BORROW_OP] = "1 to 2",
    [IR_STORE_OP] = "1 to [init][assign][trivial]2",
    [IR_ASSIGN_OP] = "1 to 2",
    [IR_MARK_UNINIT_OP] = "M1{, V}",
    [IR_COPY_ADDR_OP] = "[take]1 to [init]2",
    [IR_DESTROY_ADDR_OP] = "1",
    [IR_BEGIN_ACCESS_OP] = "A[dynamic]1",
    [IR_END_ACCESS_OP] = "1",
    [IR_LOAD_REF_OP] = "[take]1",
    [IR_STORE_REF_OP] = "1 to [init]2",
    [IR_BIND_MEMORY_OP] = "1, 2 to &T",
    [IR_INIT_FLAG_SET_OP] = "1, 2",
    [IR_INIT_FLAG_GET_OP] = "1",
    [IR_ASSIGN_OR_INIT_OP] = "DS, self 2, value 1, init F{, set H}",
    [IR_INDEX_ADDR_OP] = "1, 2",
    [IR_INDEX_RAW_POINTER_OP] = "1, 2",
    /* ownership */
    [IR_COPY_VALUE_OP] = "1",
    [IR_DESTROY_VALUE_OP] = "1",
    [IR_BEGIN_BORROW_OP] = "1",
    [IR_END_BORROW_OP] = "1",
    [IR_END_LIFETIME_OP] = "1",
    [IR_UNCHECKED_OWNERSHIP_OP] = "1, O",
    [IR_MOVE_VALUE_OP] = "1",
    [IR_FIX_LIFETIME_OP] = "1",
    [IR_MARK_DEPENDENCE_OP] = "1 on 2",
    [IR_IS_UNIQUE_OP] = "1",
    [IR_UNMANAGED_TO_REF_OP] = "1 to T",
    [IR_REF_TO_UNMANAGED_OP] = "1 to T",
    [IR_REF_TO_UNOWNED_OP] = "1 to T",
    [IR_COPY_UNOWNED_OP] = "1",
    [IR_CHECK_NONCOPYABLE_OP] = "M1",
    [IR_DROP_DEINIT_OP] = "1",
    [IR_RETAIN_VALUE_OP] = "1",
    [IR_RELEASE_VALUE_OP] = "1",
    [IR_AUTORELEASE_OP] = "1",
    /* constants and symbols */
    [IR_INTEGER_LITERAL_OP] = "T, Z",
    [IR_FLOAT_LITERAL_OP] = "T, Y",
    [IR_STRING_LITERAL_OP] = "E X",
    [IR_FUNCTION_REF_OP] = "F",
    [IR_GLOBAL_ADDR_OP] = "G",
    [IR_GLOBAL_INIT_ADDR_OP] = "G",
    [IR_ALLOC_GLOBAL_OP] = "G",
    [IR_METATYPE_OP] = "W",
    [IR_VALUE_METATYPE_OP] = "T, 1",
    [IR_EXISTENTIAL_METATYPE_OP] = "T, 1",
    [IR_OBJC_PROTOCOL_OP] = "D : R",
    [IR_OBJC_CLASS_OP] = "T",
    [IR_OBJC_SELECTOR_OP] = "X",
    [IR_UNDEF_OP] = "T",
    /* structs, tuples, enums, classes */
    [IR_STRUCT_OP] = "T (*)",
    [IR_STRUCT_EXTRACT_OP] = "1, D",
    [IR_STRUCT_ELEMENT_ADDR_OP] = "1, D",
    [IR_DESTRUCTURE_STRUCT_OP] = "1",
    [IR_TUPLE_OP] = "{T }(*)",
    [IR_TUPLE_EXTRACT_OP] = "1, I",
    [IR_TUPLE_ELEMENT_ADDR_OP] = "1, I",
    [IR_DESTRUCTURE_TUPLE_OP] = "1",
    [IR_ENUM_OP] = "T, D{, 1}",
    [IR_INIT_ENUM_DATA_ADDR_OP] = "1, D",
    [IR_INJECT_ENUM_ADDR_OP] = "1, D",
    [IR_TAKE_ENUM_DATA_ADDR_OP] = "1, D",
    [IR_ENUM_DATA_ADDR_OP] = "1, D",
    [IR_UNCHECKED_ENUM_DATA_OP] = "1, D",
    [IR_SELECT_ENUM_OP] = "1K{ : T}",
    [IR_SELECT_ENUM_ADDR_OP] = "1K{ : T}",
    [IR_REF_ELEMENT_ADDR_OP] = "1, D",
    [IR_REF_TAIL_ADDR_OP] = "1, T",
    [IR_PROJECT_ENUM_BOX_OP] = "1, D",
    /* functions */
    [IR_PARTIAL_APPLY_OP] = "[on_stack][isolated_any]1S(*){ : J}{ as P}",
    [IR_THIN_TO_THICK_OP] = "1 to P",
    [IR_CONVERT_FUNCTION_OP] = "1 to P",
    [IR_CONVERT_ESCAPE_OP] = "1 to P",
    [IR_APPLY_OP] = "[nothrow]1S(*){ : J}",
    [IR_BEGIN_APPLY_OP] = "[nothrow]1S(*){ : J}",
    [IR_END_APPLY_OP] = "1",
    [IR_ABORT_APPLY_OP] = "1",
    [IR_CLASS_METHOD_OP] = "1, D, P",
    [IR_SUPER_METHOD_OP] = "1, D, P",
    [IR_OBJC_METHOD_OP] = "1, D, P{, selector X}",
    [IR_OBJC_SUPER_METHOD_OP] = "1, D, P{, selector X}",
    [IR_WITNESS_METHOD_OP] = "T, D : P{, conforms C}",
    [IR_BUILTIN_OP] = "XS(*) : R",
    [IR_DESTROY_NOT_ESCAPED_OP] = "{M}1",
    /* existentials */
    [IR_INIT_EXISTENTIAL_ADDR_OP] = "1, T{ as U}{, conforms C}",
    [IR_OPEN_EXISTENTIAL_ADDR_OP] = "L 1 to &T",
    [IR_DEINIT_EXISTENTIAL_ADDR_OP] = "1",
    [IR_INIT_EXISTENTIAL_REF_OP] = "1, T{, conforms C}",
    [IR_OPEN_EXISTENTIAL_REF_OP] = "1 to T",
    [IR_INIT_EXISTENTIAL_META_OP] = "1, T{, conforms C}",
    [IR_OPEN_EXISTENTIAL_META_OP] = "1 to T",
    [IR_ALLOC_ERROR_BOX_OP] = "T, U{, conforms C}",
    [IR_PROJECT_ERROR_BOX_OP] = "T in 1",
    [IR_OPEN_ERROR_BOX_OP] = "1 to &T",
    [IR_DEALLOC_ERROR_BOX_OP] = "1, T",
    /* casts */
    [IR_UPCAST_OP] = "1 to T",
    [IR_UNCHECKED_REF_CAST_OP] = "1 to T",
    [IR_UNCHECKED_ADDR_CAST_OP] = "1 to &T",
    [IR_UNCHECKED_BITCAST_OP] = "1 to T",
    [IR_VALUE_CAST_OP] = "1 to T",
    [IR_ADDRESS_TO_POINTER_OP] = "1{ to R}",
    [IR_POINTER_TO_ADDRESS_OP] = "1 to &T",
    [IR_REF_TO_RAW_POINTER_OP] = "1{ to R}",
    [IR_RAW_POINTER_TO_REF_OP] = "1 to T",
    [IR_METATYPE_TO_OBJECT_OP] = "1 to T",
    [IR_THICK_TO_OBJC_META_OP] = "1 to T",
    [IR_OBJC_TO_THICK_META_OP] = "1 to T",
    [IR_UNCONDITIONAL_CAST_OP] = "'T in 1 to 'U in 2",
    [IR_UNCONDITIONAL_CAST_REF_OP] = "'T in 1 to 'U",
    /* blocks, key paths, packs */
    [IR_PROJECT_BLOCK_STORAGE_OP] = "1{, T}",
    [IR_INIT_BLOCK_STORAGE_OP] = "1, invoke 2S, type P",
    [IR_COPY_BLOCK_OP] = "1",
    [IR_KEYPATH_OP] = "T, pattern NS(*)",
    [IR_PACK_LENGTH_OP] = "T",
    [IR_TYPE_VALUE_OP] = "T",
    [IR_OPEN_PACK_ELEMENT_OP] = "1 of T, id I",
    [IR_ALLOC_PACK_OP] = "T",
    [IR_DEALLOC_PACK_OP] = "1",
    [IR_PACK_ELEMENT_GET_OP] = "1 of 2 as &T",
    [IR_PACK_ELEMENT_SET_OP] = "1 into 2 of 3",
    [IR_TUPLE_PACK_ELEMENT_ADDR_OP] = "1 of 2 as &T",
    /* concurrency */
    [IR_HOP_TO_EXECUTOR_OP] = "1",
    [IR_EXTRACT_EXECUTOR_OP] = "1",
    [IR_FUNC_ISOLATION_OP] = "1",
    [IR_GET_CONTINUATION_OP] = "[throws]T, 1",
    [IR_START_ASYNC_LET_OP] = "TS, 1, 2",
    [IR_GET_ASYNC_LET_OP] = "1",
    [IR_END_ASYNC_LET_OP] = "1",
    /* other */
    [IR_COND_FAIL_OP] = "1, X",
    [IR_HAS_SYSTEM_VERSION_OP] = "O",
    [IR_DEBUG_VALUE_OP] = "1{, V}",
    /* ends of blocks */
    [IR_BR_OP] = "B",
    [IR_COND_BR_OP] = "{M }1, B, B",
    [IR_SWITCH_ENUM_OP] = "1K",
    [IR_SWITCH_ENUM_ADDR_OP] = "1K",
    [IR_SWITCH_VALUE_OP] = "1K",
    [IR_TRY_APPLY_OP] = "[nothrow]1S(*){ : J}, normal B, error B",
    [IR_CHECKED_CAST_BR_OP] = "[exact]'T in 1 to 'U, B, B",
    [IR_CHECKED_CAST_ADDR_BR_OP] = "Q 'T in 1 to 'U in 2, B, B",
    [IR_DYNAMIC_METHOD_BR_OP] = "1, D, P{, selector X}, B, B",
    [IR_AWAIT_CONTINUATION_OP] = "[throws]1, resume B{, error B}",
    [IR_TRY_GET_ASYNC_LET_OP] = "1, normal B, error B",
    [IR_YIELD_OP] = "~, resume B, unwind B",
    [IR_RETURN_OP] = "*",
    [IR_THROW_OP] = "{1}",
    [IR_UNWIND_OP] = "",
    [IR_UNREACHABLE_OP] = "",
};

const IrFlagName ir_flag_names[] = {
    {"take", IR_F_TAKE}, {"copy", IR_F_COPY}, {"init", IR_F_INIT}, {"assign", IR_F_ASSIGN},
    {"trivial", IR_F_TRIVIAL}, {"objc", IR_F_OBJC}, {"dynamic", IR_F_DYNAMIC}, {"on_stack", IR_F_ON_STACK},
    {"nothrow", IR_F_NOTHROW}, {"await", IR_F_AWAIT}, {"allocating", IR_F_ALLOCATING}, {"mutable", IR_F_MUTABLE},
    {"exact", IR_F_EXACT}, {"throws", IR_F_THROWS}, {"noescape", IR_F_NOESCAPE}, {"implicit", IR_F_IMPLICIT},
    {"isolated_any", IR_F_ISOLATED_ANY}, {NULL, 0},
};

/* The words in brackets, and what other letters of the pattern say. */
static uint32_t flags_in(const char *s) {
    uint32_t flags = 0;
    if (strchr(s, 'L')) flags |= IR_F_MUTABLE;
    while ((s = strchr(s, '['))) {
        const char *word = ++s;
        while ((*s >= 'a' && *s <= 'z') || *s == '_') s++;
        if (*s == ']') flags |= ir_flag_named(word, (uint32_t)(s - word));
    }
    return flags;
}

/* What an op may have although its text has no word for it. */
static uint32_t flags_without_word(IrOp op) {
    if (ir_is_call(op)) return IR_F_AWAIT;
    if (ir_names_method(op)) return IR_F_ALLOCATING;
    if (op == IR_LOAD_REF_OP) return IR_F_COPY;             /* SIL has no word for these two */
    return op == IR_STORE_REF_OP ? IR_F_ASSIGN : 0;
}

uint32_t ir_flag_named(const char *word, uint32_t len) {
    for (const IrFlagName *n = ir_flag_names; n->name; n++) {
        if (strncmp(n->name, word, len) == 0 && n->name[len] == 0) return n->flag;
    }
    return 0;
}

const char *const ir_access_names[4] = {"init", "read", "modify", "deinit"};
const char *const ir_uninit_names[5] = {"var", "rootself", "derivedself", "delegatingself", "out"};
const char *const ir_move_names[4] = {
    "no_consume_or_assign", "consumable_and_assignable", "assignable_but_not_consumable", "initable_but_not_consumable",
};
const char *const ir_own_names[4] = {"@none", "@owned", "@guaranteed", "@unowned"};
const char *const ir_known_names[3] = {"open", "always", "never"};
const char *const ir_take_names[3] = {"take_always", "take_on_success", "copy_on_success"};
const char *const ir_string_names[5] = {"utf8", "c_string", "objc_selector", "log", "bytes"};

/* ---- Tables made once from the lists above: constants that C cannot compute by itself ---- */

enum { NAME_SLOTS = 1024 };                                 /* checked below against the number of names */
_Static_assert(IR_OP_COUNT * 2 < NAME_SLOTS && IR_BI_COUNT * 2 < NAME_SLOTS, "NAME_SLOTS is too small");

static struct {
    uint16_t ops[NAME_SLOTS], exact[NAME_SLOTS], stems[NAME_SLOTS];
    uint16_t bi_len[IR_BI_COUNT];
    bool is_stem_length[256];
    uint32_t longest_stem;
    IrOpNeed need[IR_OP_COUNT];
} derived;
static pthread_once_t derived_once = PTHREAD_ONCE_INIT;
static _Atomic bool derived_ready = false;

static uint32_t name_hash(uint32_t h, char c) { return (h ^ (unsigned char)c) * 16777619u; }
static uint32_t name_slot(uint32_t h) { return (h ^ (h >> 15)) & (NAME_SLOTS - 1); }
static uint32_t hash_of(const char *p, uint32_t len) {
    uint32_t h = 2166136261u;
    for (uint32_t i = 0; i < len; i++) h = name_hash(h, p[i]);
    return h;
}

static void put_name(uint16_t *table, const char *name, uint32_t len, uint32_t id) {
    uint32_t at = name_slot(hash_of(name, len));
    while (table[at]) at = (at + 1) & (NAME_SLOTS - 1);
    table[at] = (uint16_t)id;
}

/* What an op needs although the text may leave it out, because ir_fill finds it. */
static uint32_t unwritten(IrOp op) {
    switch (op) {
    case IR_ALLOC_BOX_OP: case IR_INIT_EXISTENTIAL_ADDR_OP: return IR_ATTR('U');
    case IR_TUPLE_OP: case IR_SELECT_ENUM_OP: case IR_SELECT_ENUM_ADDR_OP: case IR_PROJECT_BLOCK_STORAGE_OP:
        return IR_ATTR('T');
    case IR_PARTIAL_APPLY_OP: return IR_ATTR('P');
    case IR_OBJC_METHOD_OP: case IR_OBJC_SUPER_METHOD_OP: case IR_DYNAMIC_METHOD_BR_OP: return IR_ATTR('X');
    default: return 0;
    }
}

static IrOpNeed need_of(IrOp op) {
    const IrOpInfo *info = &ir_op_info[op];
    IrOpNeed n = {.written = flags_in(ir_syntax[op] ? ir_syntax[op] : "")};
    n.flags = n.written | flags_without_word(op) | IR_F_IMPLICIT;
    for (const char *a = info->attributes; *a; a++) n.allowed |= IR_ATTR(*a);
    for (const char *o = info->operands; *o; o++) {
        if (o[1] == '*') { n.max_operands = UINT32_MAX; o++; continue; }
        if (n.max_operands != UINT32_MAX) n.max_operands++;
        if (o[1] == '?') { o++; continue; }
        n.min_operands++;
    }
    bool optional = false;
    for (const char *s = ir_syntax[op] ? ir_syntax[op] : ""; *s; s++) {
        if (*s == '{') optional = true;
        else if (*s == '}') optional = false;
        else if (*s == 'B') { n.max_succs++; n.min_succs += optional ? 0 : 1; }
        else if (!optional && strchr("TUDFHGP", *s)) n.required |= IR_ATTR(*s);
        else if (!optional && *s == 'V') n.required |= IR_ATTR('D');
        else if (!optional && *s == 'W') n.required |= IR_ATTR('T');
    }
    n.required |= unwritten(op);
    if (n.allowed & IR_ATTR('K')) n.max_succs = n.allowed & IR_ATTR('B') ? UINT32_MAX : 0;
    return n;
}

static void derive(void) {
    for (uint32_t op = 1; op < IR_OP_COUNT; op++) {
        put_name(derived.ops, ir_op_info[op].name, (uint32_t)strlen(ir_op_info[op].name), op);
        derived.need[op] = need_of((IrOp)op);
    }
    for (uint32_t b = 1; b < IR_BI_COUNT; b++) {
        const char *name = ir_builtins[b].name;
        uint32_t len = (uint32_t)strlen(name);
        if (name[len - 1] != '*') {
            derived.bi_len[b] = (uint16_t)len;
            put_name(derived.exact, name, len, b);
            continue;
        }
        len--;
        derived.bi_len[b] = (uint16_t)len;
        put_name(derived.stems, name, len, b);
        if (len < 256) derived.is_stem_length[len] = true;
        if (len > derived.longest_stem) derived.longest_stem = len;
    }
    atomic_store_explicit(&derived_ready, true, memory_order_release);
}

static inline void ensure_derived(void) {
    if (!atomic_load_explicit(&derived_ready, memory_order_acquire))
        pthread_once(&derived_once, derive);
}

const IrOpNeed *ir_op_need(IrOp op) {
    ensure_derived();
    return &derived.need[op];
}

IrOp ir_find_op(StrView name) {
    ensure_derived();
    for (uint32_t at = name_slot(hash_of(name.ptr, name.len)); derived.ops[at]; at = (at + 1) & (NAME_SLOTS - 1)) {
        if (sv_eq_cstr(name, ir_op_info[derived.ops[at]].name)) return (IrOp)derived.ops[at];
    }
    return IR_OP_NONE;
}

/* The row whose name without a final `*` is exactly `name`. */
static IrBuiltin builtin_row(const uint16_t *table, StrView name, uint32_t hash) {
    for (uint32_t at = name_slot(hash); table[at]; at = (at + 1) & (NAME_SLOTS - 1)) {
        uint16_t id = table[at];
        if (derived.bi_len[id] == name.len && memcmp(ir_builtins[id].name, name.ptr, name.len) == 0)
            return (IrBuiltin)id;
    }
    return IR_BI_NONE;
}

IrBuiltin ir_find_builtin(StrView name) {
    ensure_derived();
    IrBuiltin exact = builtin_row(derived.exact, name, hash_of(name.ptr, name.len));
    if (exact) return exact;
    /* Longer stems win, so the last hit counts. */
    IrBuiltin best = IR_BI_NONE;
    uint32_t h = 2166136261u;
    for (uint32_t len = 1; len <= name.len && len <= derived.longest_stem; len++) {
        h = name_hash(h, name.ptr[len - 1]);
        if (len < 256 && !derived.is_stem_length[len]) continue;
        IrBuiltin b = builtin_row(derived.stems, sv_make(name.ptr, len), h);
        if (b) best = b;
    }
    return best;
}

bool ir_may_suspend(const IrInst *i) {
    if (ir_op_info[i->op].flags & IR_OPF_SUSPEND) return true;
    bool is_call = i->op == IR_APPLY_OP || i->op == IR_TRY_APPLY_OP || i->op == IR_BEGIN_APPLY_OP;
    return is_call && (i->at.flags & IR_F_AWAIT);
}

bool ir_may_yield(const IrInst *i) { return (ir_op_info[i->op].flags & IR_OPF_YIELD) != 0; }

/* ---- Which ops run code that we do not see ---- */

typedef enum Calls {
    CALLS_MAYBE = 0,                   /* or nobody has looked closely: yes */
    CALLS_NEVER,
    CALLS_BY_SIZE,                     /* no, if the type has a size that is known here: nothing asks the runtime */
    CALLS_BY_COPY,                     /* no, if the type is trivial and has such a size */
    CALLS_BY_OWN,                      /* no, if operand 0 has no ownership */
} Calls;

static const uint8_t calls[IR_OP_COUNT] = {
    [IR_ALLOC_STACK_OP] = CALLS_BY_SIZE, [IR_DEALLOC_STACK_OP] = CALLS_NEVER, [IR_PROJECT_BOX_OP] = CALLS_BY_SIZE,
    [IR_LOAD_OP] = CALLS_BY_COPY, [IR_LOAD_BORROW_OP] = CALLS_NEVER, [IR_STORE_OP] = CALLS_BY_COPY,
    [IR_ASSIGN_OP] = CALLS_BY_COPY, [IR_MARK_UNINIT_OP] = CALLS_NEVER, [IR_COPY_ADDR_OP] = CALLS_BY_COPY,
    [IR_DESTROY_ADDR_OP] = CALLS_BY_COPY, [IR_BIND_MEMORY_OP] = CALLS_NEVER, [IR_INIT_FLAG_SET_OP] = CALLS_NEVER,
    [IR_INIT_FLAG_GET_OP] = CALLS_NEVER, [IR_INDEX_ADDR_OP] = CALLS_BY_SIZE, [IR_INDEX_RAW_POINTER_OP] = CALLS_NEVER,
    [IR_COPY_VALUE_OP] = CALLS_BY_OWN, [IR_DESTROY_VALUE_OP] = CALLS_BY_OWN, [IR_BEGIN_BORROW_OP] = CALLS_NEVER,
    [IR_END_BORROW_OP] = CALLS_NEVER, [IR_MOVE_VALUE_OP] = CALLS_NEVER, [IR_FIX_LIFETIME_OP] = CALLS_NEVER,
    [IR_MARK_DEPENDENCE_OP] = CALLS_NEVER, [IR_UNMANAGED_TO_REF_OP] = CALLS_NEVER,
    [IR_REF_TO_UNMANAGED_OP] = CALLS_NEVER, [IR_INTEGER_LITERAL_OP] = CALLS_NEVER, [IR_FLOAT_LITERAL_OP] = CALLS_NEVER,
    [IR_STRING_LITERAL_OP] = CALLS_NEVER, [IR_FUNCTION_REF_OP] = CALLS_NEVER, [IR_GLOBAL_ADDR_OP] = CALLS_NEVER,
    [IR_ALLOC_GLOBAL_OP] = CALLS_NEVER, [IR_UNDEF_OP] = CALLS_NEVER, [IR_STRUCT_OP] = CALLS_NEVER,
    [IR_STRUCT_EXTRACT_OP] = CALLS_NEVER, [IR_STRUCT_ELEMENT_ADDR_OP] = CALLS_BY_SIZE,
    [IR_DESTRUCTURE_STRUCT_OP] = CALLS_NEVER, [IR_TUPLE_OP] = CALLS_NEVER, [IR_TUPLE_EXTRACT_OP] = CALLS_NEVER,
    [IR_TUPLE_ELEMENT_ADDR_OP] = CALLS_BY_SIZE, [IR_DESTRUCTURE_TUPLE_OP] = CALLS_NEVER, [IR_ENUM_OP] = CALLS_NEVER,
    [IR_INIT_ENUM_DATA_ADDR_OP] = CALLS_BY_SIZE, [IR_INJECT_ENUM_ADDR_OP] = CALLS_BY_SIZE,
    [IR_TAKE_ENUM_DATA_ADDR_OP] = CALLS_BY_SIZE, [IR_UNCHECKED_ENUM_DATA_OP] = CALLS_NEVER,
    [IR_SELECT_ENUM_OP] = CALLS_NEVER, [IR_SELECT_ENUM_ADDR_OP] = CALLS_BY_SIZE,
    [IR_THIN_TO_THICK_OP] = CALLS_NEVER, [IR_CONVERT_FUNCTION_OP] = CALLS_NEVER, [IR_CONVERT_ESCAPE_OP] = CALLS_NEVER,
    [IR_OPEN_EXISTENTIAL_REF_OP] = CALLS_NEVER, [IR_OPEN_EXISTENTIAL_META_OP] = CALLS_NEVER,
    [IR_UPCAST_OP] = CALLS_NEVER, [IR_UNCHECKED_REF_CAST_OP] = CALLS_NEVER, [IR_UNCHECKED_ADDR_CAST_OP] = CALLS_NEVER,
    [IR_UNCHECKED_BITCAST_OP] = CALLS_NEVER, [IR_ADDRESS_TO_POINTER_OP] = CALLS_NEVER,
    [IR_POINTER_TO_ADDRESS_OP] = CALLS_NEVER, [IR_REF_TO_RAW_POINTER_OP] = CALLS_NEVER,
    [IR_RAW_POINTER_TO_REF_OP] = CALLS_NEVER, [IR_PROJECT_BLOCK_STORAGE_OP] = CALLS_NEVER,
    [IR_STORE_BORROW_OP] = CALLS_NEVER, [IR_END_LIFETIME_OP] = CALLS_NEVER, [IR_UNCHECKED_OWNERSHIP_OP] = CALLS_NEVER,
    [IR_REF_TO_UNOWNED_OP] = CALLS_NEVER, [IR_CHECK_NONCOPYABLE_OP] = CALLS_NEVER, [IR_DROP_DEINIT_OP] = CALLS_NEVER,
    [IR_ENUM_DATA_ADDR_OP] = CALLS_BY_SIZE, [IR_VALUE_CAST_OP] = CALLS_NEVER,
    [IR_PACK_LENGTH_OP] = CALLS_NEVER, [IR_TYPE_VALUE_OP] = CALLS_NEVER,
    [IR_OPEN_PACK_ELEMENT_OP] = CALLS_NEVER, [IR_ALLOC_PACK_OP] = CALLS_NEVER,
    [IR_DEALLOC_PACK_OP] = CALLS_NEVER, [IR_PACK_ELEMENT_GET_OP] = CALLS_NEVER, [IR_PACK_ELEMENT_SET_OP] = CALLS_NEVER,
    [IR_COND_FAIL_OP] = CALLS_NEVER, [IR_DEBUG_VALUE_OP] = CALLS_NEVER, [IR_BR_OP] = CALLS_NEVER,
    [IR_COND_BR_OP] = CALLS_NEVER, [IR_SWITCH_ENUM_OP] = CALLS_NEVER, [IR_SWITCH_ENUM_ADDR_OP] = CALLS_BY_SIZE,
    [IR_SWITCH_VALUE_OP] = CALLS_NEVER, [IR_RETURN_OP] = CALLS_NEVER, [IR_UNWIND_OP] = CALLS_NEVER,
    [IR_UNREACHABLE_OP] = CALLS_NEVER,
};

/* The type that an op with CALLS_BY_SIZE or CALLS_BY_COPY works on. */
static bool type_settles(const IrInst *i, bool must_be_trivial) {
    if (!i->block) return false;
    const IrFunc *f = i->block->func;
    const Ty *ty = i->operand_count ? i->operands[0]->ty : i->at.ty;
    if (i->op == IR_PROJECT_BOX_OP) ty = i->at.ty;
    TlClass c = tl_class(f->module->cx, ty, f->generics);
    return c.known && !c.address_only && (c.trivial || !must_be_trivial);
}

static bool may_call(const IrInst *i) {
    switch (i->op) {
    case IR_BUILTIN_OP: {
        IrBuiltin b = ir_find_builtin(i->at.text);
        return b == IR_BI_NONE || (ir_builtins[b].flags & IR_BIF_CALL);
    }
    case IR_LOAD_OP:
        if (i->at.flags & (IR_F_TAKE | IR_F_TRIVIAL)) return false;
        break;
    case IR_STORE_OP:
        if (i->at.flags & (IR_F_INIT | IR_F_TRIVIAL)) return false;
        break;
    case IR_BEGIN_ACCESS_OP:
        return (i->at.flags & IR_F_DYNAMIC) != 0;
    case IR_END_ACCESS_OP: {
        const IrInst *begin = i->operands[0]->def;
        return !begin || begin->op != IR_BEGIN_ACCESS_OP || (begin->at.flags & IR_F_DYNAMIC);
    }
    case IR_METATYPE_OP:
        return i->at.number != TY_META_THIN;
    default:
        break;
    }
    switch ((Calls)calls[i->op]) {
    case CALLS_NEVER: return false;
    case CALLS_BY_SIZE: return !type_settles(i, false);
    case CALLS_BY_COPY: return !type_settles(i, true);
    case CALLS_BY_OWN: return i->operands[0]->own != IR_NONE;
    case CALLS_MAYBE: break;
    }
    return true;
}

bool ir_may_call(const IrInst *i) {
    return (ir_op_info[i->op].flags & IR_OPF_CALL) || ir_may_suspend(i) || may_call(i);
}
