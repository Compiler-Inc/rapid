/*
 * interp.c: runs a function. Every object has a number and a count, every piece of memory knows whether it is set. What
 * a program may observe goes into the trace: calls in order, and between two calls the objects that went away.
 *
 * In RAW IR `assign` replaces what is there, if anything is, and a destroy takes what is there: the meaning that the
 * initialization pass has to bring about. In CANONICAL IR the same instructions must be exactly right.
 */
#include "world.h"

#include <stdarg.h>

typedef struct Mem Mem;
typedef struct Obj Obj;
typedef enum ValKind { V_NOTHING = 0, V_INT, V_OBJ, V_ADDR, V_PARTS, V_FUNC } ValKind;
typedef struct Val Val;
struct Val { ValKind kind; uint64_t number; Obj *obj; Mem *mem; Val *parts; uint32_t count; const IrFunc *func; };

struct Mem {
    const Ty *ty;
    const Dcl *field;
    Mem *parts;
    uint32_t count;
    bool has_parts, let, set, gone;
    bool fixed;                  /* in a `let` of a self that another init makes: only that one gives it a value */
    bool whole_only;             /* self of a delegating init: no part may be touched before all is there */
    Val value;
};

struct Obj {
    uint32_t id, count;
    const Ty *ty;
    bool half;                   /* self of the init that runs: complete only when all is set */
    bool super_done, is_box;
    Mem *content;
    Obj *next;
};

typedef struct Vm {
    World *w;
    const IrFunc *f;
    Arena arena;
    Run *run;
    Val *values;
    Obj *objects;
    uint32_t object_count, choices;
    uint64_t random;
    bool raw, stop, delegating;
    ONE_VEC(uint32_t) freed;
    OneText trace;
} Vm;

static bool fail(Vm *vm, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static bool fail(Vm *vm, const char *fmt, ...) {
    if (!vm->stop) {
        va_list args;
        va_start(args, fmt);
        vsnprintf(vm->run->error, sizeof vm->run->error, fmt, args);
        va_end(args);
    }
    vm->stop = true;
    return false;
}

/* ---- Trace ---- */

static int by_number(const void *a, const void *b) {
    uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return x < y ? -1 : x > y;
}

static void write_freed(Vm *vm) {
    if (vm->freed.count) qsort(vm->freed.items, vm->freed.count, sizeof *vm->freed.items, by_number);
    for (uint32_t n = 0; n < vm->freed.count; n++) {
        uint32_t x = vm->freed.items[n];
        one_text(&vm->trace, "%s%u ", x & 1 ? "~" : "-", x >> 1);
    }
    vm->freed.count = 0;
}

static void note_free(Vm *vm, const Obj *o, bool partial) {
    if (!o->is_box) *ONE_PUSH(&vm->arena, &vm->freed) = o->id * 2 + partial;
}

/* ---- Objects and memory ---- */

static Obj *new_object(Vm *vm, const Ty *ty) {
    Obj *o = ONE_NEW(&vm->arena, Obj);
    *o = (Obj){.id = ++vm->object_count, .count = 1, .ty = ty, .next = vm->objects};
    return vm->objects = o;
}

static Val object_val(Obj *o) { return (Val){.kind = V_OBJ, .obj = o}; }

static void shape(Vm *vm, Mem *m, const Ty *ty, bool let) {
    DclList fields = {0};
    *m = (Mem){.ty = ty, .let = let};
    if (ty->kind == TY_TUPLE) m->count = ty->as.tuple.count;
    else if (ty_decl(ty) && ty_decl(ty)->kind == DCL_STRUCT && dcl_fields(vm->w->cx, ty_decl(ty), &fields)) m->count = fields.count;
    else return;
    m->has_parts = true;
    m->parts = ONE_NEW_N(&vm->arena, Mem, m->count + 1);
    for (uint32_t n = 0; n < m->count; n++) {
        bool is_let = let || (fields.count && (fields.items[n]->flags & DCL_F_LET));
        shape(vm, &m->parts[n], fields.count ? dcl_type(vm->w->cx, fields.items[n]) : ty->as.tuple.elems[n].type, is_let);
        m->parts[n].field = fields.count ? fields.items[n] : NULL;
    }
}

static Mem *new_mem(Vm *vm, const Ty *ty) {
    Mem *m = ONE_NEW(&vm->arena, Mem);
    shape(vm, m, ty, false);
    return m;
}

static bool is_set(const Mem *m, bool all) {
    if (!m->has_parts) return m->set;
    for (uint32_t n = 0; n < m->count; n++) if (is_set(&m->parts[n], all) != all) return !all;
    return all;
}

/* All of it that somebody has to destroy; an unset number does no harm when it is replaced or destroyed. */
static bool objects_set(const Mem *m) {
    if (!m->has_parts) return m->set || m->ty->kind == TY_BUILTIN;
    for (uint32_t n = 0; n < m->count; n++) if (!objects_set(&m->parts[n])) return false;
    return true;
}

static bool holds_object(const Mem *m) {
    if (!m->has_parts) return m->set && m->value.kind == V_OBJ;
    for (uint32_t n = 0; n < m->count; n++) if (holds_object(&m->parts[n])) return true;
    return false;
}

static Mem *member(Mem *m, const Dcl *field) {
    for (uint32_t n = 0; n < m->count; n++) if (m->parts[n].field == field) return &m->parts[n];
    return NULL;
}

static bool complete(const Obj *o) { return !o->half || (o->super_done && is_set(o->content, true)); }

static bool release(Vm *vm, Val v);

/* What is set goes away. */
static bool empty(Vm *vm, Mem *m) {
    for (uint32_t n = 0; n < m->count; n++) if (!empty(vm, &m->parts[n])) return false;
    if (m->has_parts || !m->set) return true;
    m->set = false;
    return release(vm, m->value);
}

static bool drop_partial(Vm *vm, Obj *o) {
    if (o->count != 1) return fail(vm, "an incomplete self has %u owners", o->count);
    o->count = 0;
    note_free(vm, o, true);
    return empty(vm, o->content);
}

static bool release(Vm *vm, Val v) {
    for (uint32_t n = 0; n < v.count; n++) if (!release(vm, v.parts[n])) return false;
    if (v.kind != V_OBJ) return true;
    if (!v.obj->count) return fail(vm, "object %u is released too often", v.obj->id);
    if (--v.obj->count) return true;
    if (!complete(v.obj)) return fail(vm, "deinit runs on an incomplete self");
    note_free(vm, v.obj, false);
    return !v.obj->content || empty(vm, v.obj->content);
}

static bool retain(Vm *vm, Val v) {
    for (uint32_t n = 0; n < v.count; n++) if (!retain(vm, v.parts[n])) return false;
    if (v.kind != V_OBJ) return true;
    if (!v.obj->count) return fail(vm, "object %u is used after its end", v.obj->id);
    v.obj->count++;
    return true;
}

/* A value that leaves the function or goes to a call: nobody may see an incomplete self. */
static bool seen_outside(Vm *vm, Val v) {
    for (uint32_t n = 0; n < v.count; n++) if (!seen_outside(vm, v.parts[n])) return false;
    if (v.kind != V_OBJ || v.obj->is_box) return true;
    if (!v.obj->count) return fail(vm, "object %u is used after its end", v.obj->id);
    return complete(v.obj) || fail(vm, "self is used before it is complete");
}

static Val read_mem(Vm *vm, Mem *m, bool take) {
    if (!m->has_parts) {
        if (!m->set) fail(vm, "memory is read before it is set");
        if (take) m->set = false;
        return m->value;
    }
    Val v = {.kind = V_PARTS, .count = m->count, .parts = ONE_NEW_N(&vm->arena, Val, m->count + 1)};
    for (uint32_t n = 0; n < m->count; n++) v.parts[n] = read_mem(vm, &m->parts[n], take);
    return v;
}

static bool write_mem(Vm *vm, Mem *m, Val v) {
    if (!m->has_parts) {
        if (m->set && m->value.kind == V_OBJ) return fail(vm, "memory is initialized that is set already");
        m->set = true;
        m->value = v;
        return true;
    }
    for (uint32_t n = 0; n < m->count; n++) if (!write_mem(vm, &m->parts[n], v.kind == V_PARTS ? v.parts[n] : v)) return false;
    return true;
}

static bool has_let_set(const Mem *m) {
    if (!m->has_parts) return m->let && m->set;
    for (uint32_t n = 0; n < m->count; n++) if (has_let_set(&m->parts[n])) return true;
    return false;
}

static bool has_let(const Mem *m) {
    for (uint32_t n = 0; n < m->count; n++) if (has_let(&m->parts[n])) return true;
    return m->let;
}

static bool replace(Vm *vm, Mem *m, Val v, bool exact) {
    if (vm->raw && m->fixed) return fail(vm, "a constant of a delegating self is set");
    if (vm->raw && has_let_set(m)) return fail(vm, "a constant is set a second time");
    if (exact && !objects_set(m)) return fail(vm, "memory is replaced that is not set");
    return empty(vm, m) && write_mem(vm, m, v);
}

static Val fresh(Vm *vm, const Ty *ty) {
    if (ty->kind == TY_TUPLE || (ty_decl(ty) && ty_decl(ty)->kind == DCL_STRUCT)) {
        Mem *m = new_mem(vm, ty);
        for (uint32_t n = 0; n < m->count; n++) write_mem(vm, &m->parts[n], fresh(vm, m->parts[n].ty));
        return read_mem(vm, m, true);
    }
    if (ty->kind == TY_BUILTIN) return (Val){.kind = V_INT, .number = 7};
    return object_val(new_object(vm, ty));
}

/* ---- Calls ---- */

static bool choose(Vm *vm) {
    if (++vm->choices > 60) { vm->run->given_up = true; vm->stop = true; return false; }
    vm->random = vm->random * UINT64_C(6364136223846793005) + UINT64_C(1442695040888963407);
    return (vm->random >> 33) & 1;
}

static Val value_of(const Vm *vm, const IrValue *x) { return vm->values[x->id]; }

static bool give_argument(Vm *vm, const IrSlotTy *s, Val v) {
    if (v.kind != V_ADDR) {
        if (!seen_outside(vm, v)) return false;
        return s->conv != IR_IN_OWNED || release(vm, v);
    }
    if (s->conv == IR_INDIRECT_OUT) return true;                          /* comes later */
    if (!is_set(v.mem, true)) return fail(vm, "memory is given to a call before it is set");
    if (vm->raw && s->conv == IR_INDIRECT_INOUT && (v.mem->fixed || has_let(v.mem))) return fail(vm, "a constant is changed");
    return s->conv != IR_INDIRECT_IN || empty(vm, v.mem);
}

static bool fill_results(Vm *vm, const IrSig *sig, const IrInst *i, IrValue *const *out) {
    uint32_t address = 1;
    for (uint32_t r = 0; r < sig->result_count && !vm->stop; r++) {
        const IrSlotTy *s = &sig->results[r];
        if (s->conv == IR_INDIRECT_OUT) { write_mem(vm, value_of(vm, i->operands[address++]).mem, fresh(vm, s->ty)); continue; }
        Val v = s->ty == vm->w->Int1 ? (Val){.kind = V_INT, .number = choose(vm)} : fresh(vm, s->ty);
        vm->values[(*out++)->id] = v;
    }
    return !vm->stop;
}

/* The init that runs again takes its memory for empty, as in the stock compiler: what was there is never released. */
static void forget(Mem *m) {
    if (!m->has_parts && m->set && m->value.kind == V_OBJ) m->value.obj->count--;
    m->set = false;
    for (uint32_t n = 0; n < m->count; n++) forget(&m->parts[n]);
}

/* self.init or super.init: takes self and gives it back, or, when it throws, takes it for good. */
static bool init_call(Vm *vm, const IrInst *i, bool throws, IrValue *out) {
    const IrFunc *f = value_of(vm, i->operands[0]).func;
    Obj *self = value_of(vm, i->operands[i->operand_count - 1]).obj;
    bool delegating = dcl_nominal(vm->w->cx, f->decl) == ty_decl(self->ty);
    if (!self->count) return fail(vm, "self is gone");
    if (self->super_done && !delegating) return fail(vm, "self is initialized twice");      /* measured: self.init may run again */
    if (!delegating && !is_set(self->content, true)) return fail(vm, "super.init is called before all is set");
    if (throws) return drop_partial(vm, self);
    if (delegating) forget(self->content);
    for (uint32_t n = 0; delegating && n < self->content->count; n++) write_mem(vm, &self->content->parts[n], fresh(vm, self->content->parts[n].ty));
    self->super_done = true;
    vm->values[out->id] = object_val(self);
    return !vm->stop;
}

static bool is_self_init(const Vm *vm, const IrInst *i) {
    const IrFunc *f = value_of(vm, i->operands[0]).func;
    Val last = value_of(vm, i->operands[i->operand_count - 1]);
    return f->decl && f->decl->kind == DCL_INIT && last.kind == V_OBJ && last.obj->half;
}

static bool call_function(Vm *vm, const IrInst *i, bool throws, IrValue *const *out) {
    const IrFunc *f = value_of(vm, i->operands[0]).func;
    write_freed(vm);
    one_text(&vm->trace, "%s%s ", f->symbol, throws ? "!" : "");
    if (is_self_init(vm, i)) return init_call(vm, i, throws, throws ? NULL : out[0]);
    for (uint32_t n = 1; n < i->operand_count; n++)
        if (!give_argument(vm, ir_arg_slot(f->sig, n - 1), value_of(vm, i->operands[n]))) return false;
    return throws || fill_results(vm, f->sig, i, out);
}

/* ---- self.x = v with an init accessor, as the source means it ---- */

static bool assign_or_init(Vm *vm, const IrInst *i) {
    DclStorage s;
    Mem *self = value_of(vm, i->operands[1]).mem;
    bool unset = false;
    dcl_storage(vm->w->cx, i->at.decl, &s);
    for (uint32_t n = 0; n < s.initializes.count; n++) unset |= !is_set(member(self, s.initializes.items[n]), true);
    for (uint32_t n = 0; unset && n < s.initializes.count; n++) if (!empty(vm, member(self, s.initializes.items[n]))) return false;
    write_freed(vm);
    one_text(&vm->trace, "%s ", (unset ? i->at.func : i->at.func2)->symbol);
    if (!unset) return (is_set(self, true) || fail(vm, "a setter runs on an incomplete self")) && release(vm, value_of(vm, i->operands[0]));
    for (uint32_t n = 0; n < s.accesses.count; n++)
        if (!is_set(member(self, s.accesses.items[n]), true)) return fail(vm, "an init accessor reads what is not set");
    if (!release(vm, value_of(vm, i->operands[0]))) return false;
    for (uint32_t n = 0; n < s.initializes.count; n++) {
        Mem *m = member(self, s.initializes.items[n]);
        if (!write_mem(vm, m, fresh(vm, m->ty))) return false;
    }
    return true;
}

/* ---- Instructions ---- */

static bool destroy_mem(Vm *vm, Mem *m) {
    if (!vm->raw && !objects_set(m)) return fail(vm, "memory is destroyed that is not set");
    if (!m->has_parts && m->set && m->value.kind == V_OBJ && !complete(m->value.obj) && vm->raw) {
        m->set = false;
        return drop_partial(vm, m->value.obj);
    }
    return empty(vm, m);
}

static bool destroy_val(Vm *vm, Val v) {
    if (v.kind != V_OBJ) return release(vm, v);
    if (v.obj->is_box && v.obj->count == 1) {
        v.obj->count = 0;
        return destroy_mem(vm, v.obj->content);
    }
    return vm->raw && !complete(v.obj) && v.obj->count == 1 ? drop_partial(vm, v.obj) : release(vm, v);
}

static bool store(Vm *vm, const IrInst *i) {
    Val v = value_of(vm, i->operands[0]);
    Mem *m = value_of(vm, i->operands[1]).mem;
    if (i->op == IR_ASSIGN_OP || (vm->raw && !(i->at.flags & IR_F_INIT))) return replace(vm, m, v, !vm->raw);
    return i->at.flags & IR_F_ASSIGN ? replace(vm, m, v, true) : write_mem(vm, m, v);
}

static bool copy_addr(Vm *vm, const IrInst *i) {
    Val v = read_mem(vm, value_of(vm, i->operands[0]).mem, (i->at.flags & IR_F_TAKE) != 0);
    Mem *m = value_of(vm, i->operands[1]).mem;
    if (vm->stop || (!(i->at.flags & IR_F_TAKE) && !retain(vm, v))) return false;
    return i->at.flags & IR_F_INIT ? write_mem(vm, m, v) : replace(vm, m, v, !vm->raw);
}

static Val new_self(Vm *vm, const Ty *ty) {
    DclList fields;
    Obj *o = new_object(vm, ty);
    dcl_fields(vm->w->cx, ty_decl(ty), &fields);
    Mem *m = ONE_NEW(&vm->arena, Mem);
    *m = (Mem){.ty = ty, .has_parts = true, .count = fields.count, .parts = ONE_NEW_N(&vm->arena, Mem, fields.count + 1)};
    for (uint32_t n = 0; n < fields.count; n++) {
        shape(vm, &m->parts[n], dcl_type(vm->w->cx, fields.items[n]), (fields.items[n]->flags & DCL_F_LET) != 0);
        m->parts[n].field = fields.items[n];
    }
    const Ty *super = NULL;
    dcl_superclass(vm->w->cx, ty_decl(ty), &super);
    o->content = m;
    o->half = true;
    o->super_done = !super;
    return object_val(o);
}

static bool project(Vm *vm, const IrInst *i, Val *out) {
    Val x = value_of(vm, i->operands[0]);
    Mem *m = NULL;
    switch (i->op) {
    case IR_PROJECT_BOX_OP: m = x.obj->content; break;
    case IR_TUPLE_ELEMENT_ADDR_OP: m = &x.mem->parts[i->at.index]; break;
    case IR_STRUCT_ELEMENT_ADDR_OP: 
        if (x.mem->whole_only && !is_set(x.mem, true)) return fail(vm, "a property is touched before self.init");
        m = member(x.mem, i->at.decl);
        break;
    case IR_REF_ELEMENT_ADDR_OP:
        if (!x.obj->count) return fail(vm, "a property of an object that is gone");
        if (vm->delegating && !x.obj->super_done) return fail(vm, "a property is touched before self.init");
        m = member(x.obj->content, i->at.decl);
        break;
    default: break;
    }
    *out = (Val){.kind = V_ADDR, .mem = m};
    return m || fail(vm, "%s of nothing", ir_op_info[i->op].name);
}

static bool dealloc(Vm *vm, const IrInst *i) {
    if (i->operands[0]->def->op == IR_PARTIAL_APPLY_OP) return true;
    Val x = value_of(vm, i->operands[0]);
    Mem *m = i->op == IR_DEALLOC_BOX_OP ? x.obj->content : x.mem;
    if (i->op == IR_DEALLOC_BOX_OP) x.obj->count = 0;
    m->gone = true;
    return !holds_object(m) || fail(vm, "memory goes away and still holds an object");
}

static void allow_again(Mem *m);

static void mark_memory(Vm *vm, const IrInst *i, Val x) {
    Mem *m = x.kind == V_ADDR ? x.mem : x.kind == V_OBJ && x.obj->is_box ? x.obj->content : NULL;
    if (!m) return;
    if (i->at.decl && (i->at.decl->flags & DCL_F_LET)) m->let = true;
    if (i->at.number != IR_UNINIT_DELEGATING_SELF) return;
    allow_again(m);                               /* as a whole it may be set again */
    vm->delegating = m->whole_only = true;
}

static bool dealloc_partial(Vm *vm, const IrInst *i) {
    Obj *o = value_of(vm, i->operands[0]).obj;
    if (holds_object(o->content)) return fail(vm, "properties of an incomplete self are leaked");
    if (complete(o) && o->content->count) return fail(vm, "a complete self is freed without deinit");
    return drop_partial(vm, o);
}

static bool load(Vm *vm, const IrInst *i, Val *out) {
    *out = read_mem(vm, value_of(vm, i->operands[0]).mem, (i->at.flags & IR_F_TAKE) != 0);
    return !vm->stop && (!(i->at.flags & IR_F_COPY) || retain(vm, *out));
}

static Val parts(Vm *vm, const IrInst *i) {
    Val v = {.kind = V_PARTS, .count = i->operand_count, .parts = ONE_NEW_N(&vm->arena, Val, i->operand_count + 1)};
    for (uint32_t n = 0; n < i->operand_count; n++) v.parts[n] = value_of(vm, i->operands[n]);
    return v;
}

static void allow_again(Mem *m) {
    m->fixed = m->let;
    m->let = false;
    for (uint32_t n = 0; n < m->count; n++) allow_again(&m->parts[n]);
}

static bool execute(Vm *vm, const IrInst *i) {
    Val none = {0}, *out = i->result_count ? &vm->values[i->results[0]->id] : &none;
    Val x = i->operand_count ? value_of(vm, i->operands[0]) : none;
    switch (i->op) {
    case IR_ALLOC_STACK_OP: *out = (Val){.kind = V_ADDR, .mem = new_mem(vm, i->at.ty)}; return true;
    case IR_ALLOC_BOX_OP:
        *out = object_val(new_object(vm, i->at.ty2));
        out->obj->is_box = true;
        out->obj->content = new_mem(vm, i->at.ty);
        return true;
    case IR_ALLOC_REF_OP: *out = new_self(vm, i->at.ty); return true;
    case IR_DEALLOC_STACK_OP: case IR_DEALLOC_BOX_OP: return dealloc(vm, i);
    case IR_DEALLOC_PARTIAL_REF_OP: return dealloc_partial(vm, i);
    case IR_PROJECT_BOX_OP: case IR_TUPLE_ELEMENT_ADDR_OP: case IR_STRUCT_ELEMENT_ADDR_OP: case IR_REF_ELEMENT_ADDR_OP: return project(vm, i, out);
    case IR_MARK_UNINIT_OP: *out = x; mark_memory(vm, i, x); return true;
    case IR_LOAD_OP: case IR_LOAD_BORROW_OP: return load(vm, i, out);
    case IR_STORE_OP: case IR_ASSIGN_OP: return store(vm, i);
    case IR_COPY_ADDR_OP: return copy_addr(vm, i);
    case IR_DESTROY_ADDR_OP: return destroy_mem(vm, x.mem);
    case IR_DESTROY_VALUE_OP: return destroy_val(vm, x);
    case IR_COPY_VALUE_OP: *out = x; return retain(vm, x);
    case IR_BEGIN_ACCESS_OP: case IR_BEGIN_BORROW_OP: case IR_MOVE_VALUE_OP: case IR_UPCAST_OP: case IR_UNCHECKED_REF_CAST_OP: *out = x; return true;
    case IR_INIT_FLAG_SET_OP: return replace(vm, x.mem, value_of(vm, i->operands[1]), false);
    case IR_INIT_FLAG_GET_OP: *out = read_mem(vm, x.mem, false); return !vm->stop;
    case IR_INTEGER_LITERAL_OP: *out = (Val){.kind = V_INT, .number = i->at.text.len == 1 && i->at.text.ptr[0] == '1'}; return true;
    case IR_PARTIAL_APPLY_OP:                                     /* one on the stack owns nothing, and nobody calls it here */
        return (i->at.flags & IR_F_ON_STACK) || fail(vm, "the interpreter knows only closures on the stack");
    case IR_FUNCTION_REF_OP: *out = (Val){.kind = V_FUNC, .func = i->at.func}; return true;
    case IR_METATYPE_OP: case IR_VALUE_METATYPE_OP: case IR_END_ACCESS_OP: case IR_END_BORROW_OP: return true;
    case IR_HOP_TO_EXECUTOR_OP: write_freed(vm); one_text(&vm->trace, "hop "); return seen_outside(vm, x);
    case IR_TUPLE_OP: case IR_STRUCT_OP: *out = parts(vm, i); return true;
    case IR_ASSIGN_OR_INIT_OP: return assign_or_init(vm, i);
    case IR_APPLY_OP: return call_function(vm, i, false, i->results);
    default: return fail(vm, "the interpreter does not know %s", ir_op_info[i->op].name);
    }
}

/* ---- Control ---- */

static bool leave(Vm *vm, const IrInst *i) {
    write_freed(vm);
    one_text(&vm->trace, "%s", ir_op_info[i->op].name);
    const IrBlock *entry = vm->f->blocks.items[0];
    for (uint32_t n = 0; n < i->operand_count; n++) {
        Val v = value_of(vm, i->operands[n]);
        if (!seen_outside(vm, v) || !release(vm, v)) return false;
    }
    for (uint32_t p = 0; p < ir_sig_indirect_results(vm->f->sig); p++) {
        Mem *m = value_of(vm, entry->params.items[p]).mem;
        if (i->op == IR_RETURN_OP ? !is_set(m, true) : holds_object(m)) return fail(vm, "the memory of the result is not as it should be");
        if (i->op == IR_RETURN_OP && !empty(vm, m)) return false;
    }
    for (const Obj *o = vm->objects; o; o = o->next)
        if (o->count) return fail(vm, "object %u is leaked", o->id);
    vm->stop = true;
    return true;
}

static const IrBlock *go(Vm *vm, const IrInst *t, uint32_t s, uint32_t implicit) {
    const IrSucc *e = &t->at.succs[s];
    Val args[8];
    for (uint32_t n = 0; n < e->count; n++) args[n] = value_of(vm, t->operands[e->first + n]);
    for (uint32_t n = 0; n < e->count; n++) vm->values[e->block->params.items[implicit + n]->id] = args[n];
    return e->block;
}

static const IrBlock *end_block(Vm *vm, const IrInst *t) {
    switch (t->op) {
    case IR_BR_OP: return go(vm, t, 0, 0);
    case IR_COND_BR_OP: return go(vm, t, value_of(vm, t->operands[0]).number ? 0 : 1, 0);
    case IR_TRY_APPLY_OP: {
        bool throws = choose(vm);
        const IrBlock *to = t->at.succs[throws].block;
        if (vm->stop || !call_function(vm, t, throws, to->params.items)) return NULL;
        if (throws) vm->values[to->params.items[0]->id] = fresh(vm, vm->w->Obj);
        return go(vm, t, throws, to->params.count - t->at.succs[throws].count);
    }
    case IR_RETURN_OP: case IR_THROW_OP: leave(vm, t); return NULL;
    case IR_UNREACHABLE_OP: vm->stop = true; return NULL;
    default: fail(vm, "the interpreter does not know %s", ir_op_info[t->op].name); return NULL;
    }
}

static void start(Vm *vm) {
    const IrBlock *entry = vm->f->blocks.items[0];
    for (uint32_t p = 0; p < entry->params.count; p++) {
        const IrValue *x = entry->params.items[p];
        vm->values[x->id] = x->is_addr ? (Val){.kind = V_ADDR, .mem = new_mem(vm, x->ty)} : fresh(vm, x->ty);
        bool self = !x->is_addr && vm->f->decl && vm->f->decl->kind == DCL_INIT && ty_decl(x->ty) == dcl_nominal(vm->w->cx, vm->f->decl);
        if (self) { vm->objects = NULL; vm->object_count = 0; vm->values[x->id] = new_self(vm, x->ty); }
    }
}

/* A run asks at most 60 questions, and between two of them it goes through each block of a program once or a few times. */
enum { MOST_STEPS = 100000 };

Run run_function(World *w, const IrFunc *f, uint64_t path) {
    Run run = {0};
    Vm vm = {.w = w, .f = f, .run = &run, .random = path * UINT64_C(0x9e3779b97f4a7c15) + 1, .raw = f->stage == IR_RAW};
    arena_init(&vm.arena, 16u * 1024u);
    vm.values = ONE_NEW_N(&vm.arena, Val, f->value_count + 1);
    vm.trace.arena = &vm.arena;
    start(&vm);
    for (const IrBlock *b = f->blocks.items[0]; b && !vm.stop;) {
        const IrInst *i = b->first;
        for (; i->next && !vm.stop; i = i->next, run.steps++) execute(&vm, i);
        /* A loop whose condition was fixed before it never asks `choose`, and takes memory in each round. */
        if (!vm.stop && ++run.steps > MOST_STEPS) run.given_up = vm.stop = true;
        b = vm.stop ? NULL : end_block(&vm, i);
    }
    write_freed(&vm);
    run.length = vm.trace.count;
    run.trace = malloc(run.length + 1);
    memcpy(run.trace, vm.trace.items ? vm.trace.items : "", run.length);
    run.trace[run.length] = 0;
    arena_free(&vm.arena);
    return run;
}

void run_free(Run *r) { free(r->trace); }
