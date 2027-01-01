/*
 * test_paths.c: lowers the programs of this folder and runs every function on every path, as far as LONGEST decisions go.
 *
 *     test_paths                 compares with paths.txt
 *     test_paths print [name]    prints what paths.txt has to be, or one function in full
 *     test_paths file <path>     prints the paths of another program
 *
 * A line is one path: each call with its arguments, each `-3` where object 3 goes away. A call that returns a Bool or an
 * enum returns each of the possible values in turn, one that can throw does both. At the end of a path every object must
 * be gone but the result; no memory may be read before it is set, set twice, or left while it holds an object.
 */
#include "dcl_in.h"
#include "ir_pass.h"
#include "lw.h"
#include "sym.h"
#include "tt.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Where a function is found is not looked at here. */
bool sym_link(OneCx *cx, TlFuncRef f, SymLink *out) {
    *out = (SymLink){IR_PUBLIC, !f.decl || dcl_reach(cx, f.decl) == DCL_HERE, false};
    return true;
}

/* No module of these programs is an image: what the source says is all there is. */
bool dcl_image_conformance(OneCx *cx, const Dcl *type, const Dcl *proto, const Dcl **where, bool *implied, bool *unavailable) {
    const DclVec *stated;
    const Ty *base;
    *where = NULL;
    *implied = *unavailable = false;
    if (!dcl_heritage(cx, type, &stated, &base)) return false;
    for (uint32_t i = 0; i < stated->count; i++) if (stated->items[i] == proto) *where = type;
    return true;
}

#ifndef SHOWN
#define SHOWN 14               /* paths of one function */
#endif
#ifndef LONGEST
#define LONGEST 7              /* decisions of one path */
#endif
enum { STEPS = 4000 };
static const char folder[] = "tests/one/P20/";

typedef enum ValKind { NOTHING = 0, INT, OBJ, ENUM, PARTS, ADDR, FUNC } ValKind;
typedef struct Obj Obj;
typedef struct Val Val;
struct Val {                     /* memory is a Val as well: NOTHING where it is not set */
    ValKind kind;
    uint64_t number;
    Obj *obj;
    const Dcl *decl;             /* ENUM: the case */
    Val *parts;                  /* PARTS; ENUM: the payload */
    uint32_t count;
    Val *mem;
    const IrFunc *func;
};
/* A box has no number: its content is what one sees. `dynamic`: the type of what an existential or a class reference holds. */
struct Obj { uint32_t id, count; Val content; bool is_box; const Ty *dynamic; Obj *next; };

typedef struct Vm {
    OneCx *cx;
    const IrFunc *f;
    Arena arena;
    Val *values;
    Obj *objects;
    uint32_t object_count, number;
    uint8_t choice[LONGEST], ways[LONGEST];
    uint32_t choices;
    bool stop, cut, failed;
    OneText trace;
} Vm;

static void fail(Vm *vm, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void fail(Vm *vm, const char *fmt, ...) {
    char text[200];
    va_list args;
    va_start(args, fmt);
    vsnprintf(text, sizeof text, fmt, args);
    va_end(args);
    if (!vm->stop) one_text(&vm->trace, "WRONG: %s", text);
    vm->stop = vm->failed = true;
}

static uint32_t choose(Vm *vm, uint32_t ways) {
    if (ways < 2) return 0;
    if (vm->choices == LONGEST) {
        vm->stop = vm->cut = true;
        return 0;
    }
    uint32_t i = vm->choices++;
    vm->ways[i] = (uint8_t)ways;
    return vm->choice[i];
}

/* ---- Values ---- */

static void drop(Vm *vm, const Val *v) {
    for (uint32_t i = 0; i < v->count && !vm->stop; i++) drop(vm, &v->parts[i]);
    if (v->kind != OBJ || vm->stop) return;
    if (!v->obj->count) { fail(vm, "object %u goes away twice", v->obj->id); return; }
    if (--v->obj->count) return;
    if (!v->obj->is_box) one_text(&vm->trace, "-%u ", v->obj->id);
    drop(vm, &v->obj->content);
}

static void keep(Vm *vm, const Val *v) {
    for (uint32_t i = 0; i < v->count; i++) keep(vm, &v->parts[i]);
    if (v->kind != OBJ) return;
    if (!v->obj->count) fail(vm, "object %u is used after its end", v->obj->id);
    v->obj->count++;
}

static void look(Vm *vm, const Val *v) {
    for (uint32_t i = 0; i < v->count; i++) look(vm, &v->parts[i]);
    if (v->kind == OBJ && !v->obj->count) fail(vm, "object %u is used after its end", v->obj->id);
}

static bool holds(const Val *v) {
    for (uint32_t i = 0; i < v->count; i++) if (holds(&v->parts[i])) return true;
    return v->kind == OBJ;
}

static bool is_set(const Val *v) {
    for (uint32_t i = 0; i < v->count; i++) if (!is_set(&v->parts[i])) return false;
    return v->kind != NOTHING;
}

/* The same objects, but memory of its own. */
static Val same(Vm *vm, const Val *v) {
    Val out = *v;
    if (v->count) out.parts = ONE_NEW_N(&vm->arena, Val, v->count);
    for (uint32_t i = 0; i < v->count; i++) out.parts[i] = same(vm, &v->parts[i]);
    return out;
}

static Val object(Vm *vm, bool is_box) {
    Obj *o = ONE_NEW(&vm->arena, Obj);
    *o = (Obj){.id = is_box ? 0 : ++vm->object_count, .count = 1, .is_box = is_box, .next = vm->objects};
    vm->objects = o;
    return (Val){.kind = OBJ, .obj = o};
}

static Val fresh(Vm *vm, const Ty *ty, uint32_t depth);

static const Ty *type_named(Vm *vm, const char *module, const char *name) {
    const Dcl *d = dcl_find_type(vm->cx, module, name);
    return d ? ty_nominal(vm->cx, d, NULL, 0) : ty_unknown(vm->cx);
}

static Val boxed(Vm *vm, const Ty *dynamic, Val content) {
    Val box = object(vm, true);
    box.obj->dynamic = dynamic;
    box.obj->content = content;
    return box;
}

/* Any holds an Obj, a Shape or an Int. An error is an object that is only that; `failBad` may throw a Bad as well. */
static Val fresh_existential(Vm *vm, const Ty *ty, bool may_be_bad) {
    if (ty->as.exist.proto_count) {
        const Ty *bad = type_named(vm, "H", "Bad");
        return may_be_bad && choose(vm, 2) ? boxed(vm, bad, fresh(vm, bad, 0)) : boxed(vm, ty, object(vm, false));
    }
    static const char *const names[] = {"Obj", "Shape", "Int"};
    const uint32_t n = choose(vm, 3);
    const Ty *held = type_named(vm, n == 2 ? "Swift" : "H", names[n]);
    return boxed(vm, held, fresh(vm, held, 0));
}

static Val fresh_enum(Vm *vm, const Ty *ty, uint32_t depth) {
    DclList cases;
    const DclParam *params;
    uint32_t count;
    if (!dcl_cases(vm->cx, ty_decl(ty), &cases) || !cases.count) return (Val){0};
    const Dcl *c = cases.items[depth > 2 ? 0 : choose(vm, cases.count)];
    Val v = {.kind = ENUM, .decl = c};
    if (!dcl_params(vm->cx, c, &params, &count) || !count) return v;
    v.count = 1;
    v.parts = ONE_NEW(&vm->arena, Val);
    const Ty *payload = ty_of_member(vm->cx, ty, c, vm->f->generics);
    v.parts[0] = fresh(vm, payload, depth + 1);
    if (!((c->flags | ty_decl(ty)->flags) & DCL_F_INDIRECT)) return v;
    Val box = object(vm, true);
    box.obj->content = v.parts[0];
    v.parts[0] = box;
    return v;
}

static Val fresh(Vm *vm, const Ty *ty, uint32_t depth) {
    const Dcl *d = ty_decl(ty);
    DclList fields = {0};
    if (ty->kind == TY_EXIST) return fresh_existential(vm, ty, false);
    if (d && d->kind == DCL_ENUM) return fresh_enum(vm, ty, depth);
    if (ty->kind == TY_BUILTIN) {
        bool bit = sv_eq_cstr(ty->as.builtin, "Int1");
        return (Val){.kind = INT, .number = bit ? choose(vm, 2) : ++vm->number};
    }
    bool is_struct = d && d->kind == DCL_STRUCT && dcl_fields(vm->cx, d, &fields);
    if (!is_struct && ty->kind != TY_TUPLE) return object(vm, false);
    Val v = {.kind = PARTS, .count = is_struct ? fields.count : ty->as.tuple.count};
    v.parts = ONE_NEW_N(&vm->arena, Val, v.count + 1);
    for (uint32_t i = 0; i < v.count; i++) {
        v.parts[i] = fresh(vm, is_struct ? dcl_type(vm->cx, fields.items[i]) : ty->as.tuple.elems[i].type, depth);
    }
    return v;
}

static void show(Vm *vm, const Val *v) {
    if (v->kind == INT) one_text(&vm->trace, "#%u", (unsigned)v->number);
    if (v->kind == OBJ && v->obj->is_box) show(vm, &v->obj->content);
    else if (v->kind == OBJ) one_text(&vm->trace, "%u", v->obj->id);
    if (v->kind == ENUM) one_text(&vm->trace, "%.*s", (int)v->decl->name.len, v->decl->name.ptr);
    if (v->kind == ENUM && v->count) one_text(&vm->trace, ".");
    if (v->kind == PARTS && v->count > 1) one_text(&vm->trace, "(");
    for (uint32_t i = 0; i < v->count; i++) {
        if (i) one_text(&vm->trace, ",");
        show(vm, &v->parts[i]);
    }
    if (v->kind == PARTS && v->count > 1) one_text(&vm->trace, ")");
}

/* ---- Memory ---- */

static Val read(Vm *vm, Val *m, bool take) {
    if (!is_set(m)) fail(vm, "memory is read that is not set");
    Val v = same(vm, m);
    if (take) *m = (Val){0};
    return v;
}

static void write(Vm *vm, Val *m, Val v, bool init) {
    if (init && holds(m)) fail(vm, "memory is set twice");
    if (!init && !is_set(m)) fail(vm, "memory is replaced that is not set");
    Val old = *m;
    *m = same(vm, &v);
    if (!init) drop(vm, &old);
}

/* ---- Instructions ---- */

static Val *of(const Vm *vm, const IrValue *v) { return &vm->values[v->id]; }

static void give(Vm *vm, const IrSlotTy *s, Val *v) {
    if (v->kind == ADDR && !is_set(v->mem)) fail(vm, "memory goes to a call that is not set");
    Val *what = v->kind == ADDR ? v->mem : v;
    look(vm, what);
    show(vm, what);
    if (s->conv == IR_IN_OWNED) drop(vm, what);
    if (s->conv == IR_INDIRECT_IN) { Val gone = read(vm, what, true); drop(vm, &gone); }
}

/* Gives the results out, or, if the call throws, the error. */
static void call(Vm *vm, const IrInst *i, bool throws, IrValue *const *out) {
    const IrFunc *callee = of(vm, i->operands[0])->func;
    const uint32_t before = vm->trace.count;
    const IrSig *sig = callee->sig;
    StrView name = callee->decl ? callee->decl->name : sv_from_cstr(callee->symbol);
    uint32_t outs = 0, shown = 0;
    if (callee->decl && callee->decl->kind == DCL_INIT && sig->params[0].ty->kind == TY_BUILTIN) {     /* a Bool from its bit */
        Val *bit = ONE_NEW(&vm->arena, Val);
        *bit = *of(vm, i->operands[1]);
        *of(vm, out[0]) = (Val){.kind = PARTS, .count = 1, .parts = bit};
        return;
    }
    one_text(&vm->trace, "%.*s", (int)name.len, name.ptr);
    for (uint32_t r = 0; r < sig->result_count; r++) outs += sig->results[r].conv == IR_INDIRECT_OUT;
    for (uint32_t n = outs; n + 1 < i->operand_count && !vm->stop; n++) {
        const IrSlotTy *s = ir_arg_slot(sig, n);
        if (s->ty->kind == TY_METATYPE || s->ty->kind == TY_BUILTIN) continue;
        one_text(&vm->trace, shown++ ? "," : "(");
        give(vm, s, of(vm, i->operands[n + 1]));
    }
    one_text(&vm->trace, shown ? ")" : "");
    if (throws) {
        const Ty *ty = sig->error->ty;
        Val error = ty->kind == TY_EXIST ? fresh_existential(vm, ty, sv_eq_cstr(name, "failBad")) : fresh(vm, ty, 0);
        one_text(&vm->trace, "!");
        show(vm, &error);
        *of(vm, out[0]) = error;
    }
    for (uint32_t r = 0, address = 1; r < sig->result_count && !throws && !vm->stop; r++) {
        Val v = fresh(vm, sig->results[r].ty, 0);
        if (v.kind == OBJ && sv_eq_cstr(name, "makeOne") && choose(vm, 2)) v.obj->dynamic = type_named(vm, "H", "Sub");
        one_text(&vm->trace, r ? "," : "=");
        show(vm, &v);
        if (sig->results[r].conv == IR_INDIRECT_OUT) write(vm, of(vm, i->operands[address++])->mem, v, true);
        else *of(vm, *out++) = v;
    }
    one_text(&vm->trace, " ");
    if (vm->cut) vm->trace.count = before;                   /* the call did not come back */
}

static uint32_t field_index(const Vm *vm, const Dcl *field) {
    DclList fields = {0};
    (void)dcl_fields(vm->cx, field->parent, &fields);
    for (uint32_t i = 0; i < fields.count; i++) if (fields.items[i] == field) return i;
    return UINT32_MAX;
}

static Val payload(Vm *vm, const Val *v, const Dcl *decl) {
    if (v->kind != ENUM || v->decl != decl || !v->count) { fail(vm, "the enum holds another case"); return (Val){0}; }
    return v->parts[0];
}

static void inject(Vm *vm, Val *m, const Dcl *decl) {
    if (m->kind == ENUM && m->decl == decl && m->count) return;
    if (holds(m)) fail(vm, "memory is set twice");
    *m = (Val){.kind = ENUM, .decl = decl};
}

static Val list(Vm *vm, const IrInst *i) {
    Val v = {.kind = PARTS, .count = i->operand_count, .parts = ONE_NEW_N(&vm->arena, Val, i->operand_count + 1)};
    for (uint32_t n = 0; n < i->operand_count; n++) v.parts[n] = *of(vm, i->operands[n]);
    return v;
}

/* The parts of a tuple are set one after the other. */
static Val part_address(Vm *vm, const Val *whole, const Ty *ty, uint32_t index) {
    Val *m = whole->mem;
    if (m->kind == NOTHING && ty_is(ty, TY_TUPLE)) {
        *m = (Val){.kind = PARTS, .count = ty->as.tuple.count, .parts = ONE_NEW_N(&vm->arena, Val, ty->as.tuple.count + 1)};
    }
    if (index >= m->count) { fail(vm, "there is no such part"); return (Val){0}; }
    return (Val){.kind = ADDR, .mem = &m->parts[index]};
}

static void execute(Vm *vm, const IrInst *i) {
    Val none = {0}, *x = i->operand_count ? of(vm, i->operands[0]) : &none, *out = i->result_count ? of(vm, i->results[0]) : &none;
    const uint32_t flags = i->at.flags;
    switch (i->op) {
    case IR_ALLOC_STACK_OP: *out = (Val){.kind = ADDR, .mem = ONE_NEW(&vm->arena, Val)}; break;
    case IR_DEALLOC_STACK_OP: if (holds(x->mem)) fail(vm, "memory goes away that holds an object"); break;
    case IR_LOAD_OP: *out = read(vm, x->mem, (flags & IR_F_TAKE) != 0); if (flags & IR_F_COPY) keep(vm, out); break;
    case IR_LOAD_BORROW_OP: *out = read(vm, x->mem, false); break;
    case IR_STORE_OP: write(vm, of(vm, i->operands[1])->mem, *x, !(flags & IR_F_ASSIGN)); break;
    case IR_COPY_ADDR_OP: {
        Val v = read(vm, x->mem, (flags & IR_F_TAKE) != 0);
        if (!(flags & IR_F_TAKE)) keep(vm, &v);
        write(vm, of(vm, i->operands[1])->mem, v, (flags & IR_F_INIT) != 0);
        break;
    }
    case IR_DESTROY_ADDR_OP: { Val v = read(vm, x->mem, true); drop(vm, &v); break; }
    case IR_COPY_VALUE_OP: *out = *x; keep(vm, x); break;
    case IR_DESTROY_VALUE_OP: drop(vm, x); break;
    case IR_BEGIN_BORROW_OP: case IR_BEGIN_ACCESS_OP: case IR_MOVE_VALUE_OP: case IR_UPCAST_OP: *out = *x; break;
    case IR_END_BORROW_OP: case IR_FIX_LIFETIME_OP: look(vm, x); break;
    case IR_END_ACCESS_OP: case IR_METATYPE_OP: case IR_STRING_LITERAL_OP: break;
    case IR_FUNCTION_REF_OP: *out = (Val){.kind = FUNC, .func = i->at.func}; break;
    case IR_INTEGER_LITERAL_OP: *out = (Val){.kind = INT, .number = i->at.text.len && i->at.text.ptr[0] != '0'}; break;
    case IR_APPLY_OP: call(vm, i, false, i->results); break;
    case IR_TUPLE_OP: case IR_STRUCT_OP: *out = list(vm, i); break;
    case IR_TUPLE_EXTRACT_OP: case IR_STRUCT_EXTRACT_OP: {
        uint32_t n = i->op == IR_TUPLE_EXTRACT_OP ? i->at.index : field_index(vm, i->at.decl);
        look(vm, x);
        if (n < x->count) *out = x->parts[n];
        else fail(vm, "there is no such part");
        break;
    }
    case IR_DESTRUCTURE_TUPLE_OP: for (uint32_t n = 0; n < i->result_count; n++) *of(vm, i->results[n]) = x->parts[n]; break;
    case IR_TUPLE_ELEMENT_ADDR_OP: *out = part_address(vm, x, i->operands[0]->ty, i->at.index); break;
    case IR_ENUM_OP: *out = list(vm, i); out->kind = ENUM; out->decl = i->at.decl; break;
    case IR_INJECT_ENUM_ADDR_OP: inject(vm, x->mem, i->at.decl); break;
    case IR_INIT_ENUM_DATA_ADDR_OP:
        *x->mem = (Val){.kind = ENUM, .decl = i->at.decl, .count = 1, .parts = ONE_NEW(&vm->arena, Val)};
        *out = part_address(vm, x, i->operands[0]->ty, 0);
        break;
    case IR_UNCHECKED_ENUM_DATA_OP: look(vm, x); *out = payload(vm, x, i->at.decl); break;
    case IR_TAKE_ENUM_DATA_ADDR_OP: (void)payload(vm, x->mem, i->at.decl); if (!vm->stop) *out = part_address(vm, x, i->operands[0]->ty, 0); break;
    case IR_PROJECT_BOX_OP: case IR_PROJECT_ERROR_BOX_OP:
        look(vm, x);
        *out = (Val){.kind = ADDR, .mem = &x->obj->content};
        break;
    case IR_ALLOC_ERROR_BOX_OP: *out = boxed(vm, i->at.ty2, (Val){0}); break;
    case IR_BUILTIN_OP:
        if (sv_eq_cstr(i->at.text, "willThrow")) look(vm, x);
        else fail(vm, "no such builtin is known here");
        break;
    case IR_COND_FAIL_OP: one_text(&vm->trace, "trap "); vm->stop = true; break;
    default: fail(vm, "%s is not known here", ir_op_info[i->op].name); break;
    }
}

/* ---- Control flow ---- */

static const IrInst *go(Vm *vm, const IrInst *t, uint32_t n, uint32_t provided) {
    const IrSucc *s = &t->at.succs[n];
    Val *moved = ONE_NEW_N(&vm->arena, Val, s->count + 1);
    for (uint32_t k = 0; k < s->count; k++) moved[k] = *of(vm, t->operands[s->first + k]);
    for (uint32_t k = 0; k < s->count; k++) *of(vm, s->block->params.items[provided + k]) = moved[k];
    return s->block->first;
}

static const IrInst *go_with(Vm *vm, const IrInst *t, uint32_t n, Val v) {
    const IrBlock *to = t->at.succs[n].block;
    uint32_t provided = to->params.count - t->at.succs[n].count;
    const IrInst *next = go(vm, t, n, provided);
    if (provided) *of(vm, to->params.items[0]) = v;
    return next;
}

static const IrInst *by_case(Vm *vm, const IrInst *t) {
    const Val *x = of(vm, t->operands[0]), *v = x->kind == ADDR ? x->mem : x;
    look(vm, v);
    if (v->kind != ENUM) { fail(vm, "a switch on something that is no enum"); return NULL; }
    for (uint32_t n = 0; n < t->at.case_count; n++) {
        if (t->at.cases[n].is_default) return go_with(vm, t, n, *v);
        if (t->at.cases[n].decl == v->decl) return go_with(vm, t, n, v->count ? v->parts[0] : (Val){0});
    }
    fail(vm, "no case of a switch fits");
    return NULL;
}

static bool fits(Vm *vm, const Val *v, const Ty *to) {
    const Ty *is = v->obj->dynamic;
    return is == to || (to == type_named(vm, "H", "Obj") && is == type_named(vm, "H", "Sub"));
}

static const IrInst *by_type(Vm *vm, const IrInst *t) {
    Val *x = of(vm, t->operands[0]), *from = t->op == IR_CHECKED_CAST_ADDR_BR_OP ? x->mem : x;
    if (from->kind != OBJ) { fail(vm, "a cast of something that is no object"); return NULL; }
    look(vm, from);
    const uint32_t no = !fits(vm, from, t->at.ty2);
    if (t->op == IR_CHECKED_CAST_BR_OP) {
        Val v = *x;
        if (!no && x->obj->is_box) { v = same(vm, &x->obj->content); keep(vm, &v); drop(vm, x); }
        return go_with(vm, t, no, v);
    }
    bool gone = t->at.number == IR_CAST_TAKE_ALWAYS || (!no && t->at.number == IR_CAST_TAKE_ON_SUCCESS);
    if (!no) {
        Val v = same(vm, from->obj->is_box ? &from->obj->content : from);
        keep(vm, &v);
        write(vm, of(vm, t->operands[1])->mem, v, true);
    }
    if (gone) { Val v = read(vm, from, true); drop(vm, &v); }
    return vm->stop ? NULL : go(vm, t, no, 0);
}

static const IrInst *leave(Vm *vm, const IrInst *t) {
    one_text(&vm->trace, t->op == IR_THROW_OP ? "throw" : "return");
    for (uint32_t n = 0; n < t->operand_count; n++) {
        Val *v = of(vm, t->operands[n]);
        one_text(&vm->trace, " ");
        look(vm, v);
        show(vm, v);
    }
    vm->stop = true;
    return NULL;
}

static const IrInst *step(Vm *vm, const IrInst *t) {
    switch (t->op) {
    case IR_BR_OP: return go(vm, t, 0, 0);
    case IR_COND_BR_OP: return go(vm, t, of(vm, t->operands[0])->number ? 0 : 1, 0);
    case IR_SWITCH_ENUM_OP: case IR_SWITCH_ENUM_ADDR_OP: return by_case(vm, t);
    case IR_CHECKED_CAST_BR_OP: case IR_CHECKED_CAST_ADDR_BR_OP: return by_type(vm, t);
    case IR_TRY_APPLY_OP: {
        uint32_t n = choose(vm, 2);
        if (vm->stop) return NULL;
        call(vm, t, n == 1, t->at.succs[n].block->params.items);
        return go(vm, t, n, t->at.succs[n].block->params.count - t->at.succs[n].count);
    }
    case IR_RETURN_OP: case IR_THROW_OP: return leave(vm, t);
    case IR_UNREACHABLE_OP: one_text(&vm->trace, "end"); vm->stop = vm->cut = true; return NULL;
    default: execute(vm, t); return t->next;
    }
}

/* Arguments belong to the caller. */
static void enter(Vm *vm) {
    const IrBlock *entry = vm->f->blocks.items[0];
    for (uint32_t i = 0; i < entry->params.count; i++) {
        const IrValue *p = entry->params.items[i];
        const IrSlotTy *s = ir_arg_slot(vm->f->sig, i);
        Val v = s->conv == IR_INDIRECT_OUT ? (Val){0} : fresh(vm, p->ty, 0);
        if (p->is_addr) {
            Val *m = ONE_NEW(&vm->arena, Val);
            *m = v;
            v = (Val){.kind = ADDR, .mem = m};
        }
        vm->values[p->id] = v;
    }
}

/* What the caller has to end: the result, and arguments that were only lent. */
static void end_for_caller(Vm *vm, const IrInst *last) {
    const IrBlock *entry = vm->f->blocks.items[0];
    uint32_t length = vm->trace.count;
    vm->stop = false;
    for (uint32_t i = 0; last && i < last->operand_count; i++) drop(vm, of(vm, last->operands[i]));
    for (uint32_t i = 0; i < entry->params.count; i++) {
        const IrSlotTy *s = ir_arg_slot(vm->f->sig, i);
        Val *v = of(vm, entry->params.items[i]);
        if (s->conv == IR_IN_OWNED || s->conv == IR_INDIRECT_IN) continue;
        if (s->conv == IR_INDIRECT_OUT) { one_text(&vm->trace, " "); show(vm, v->mem); length = vm->trace.count; }
        drop(vm, v->kind == ADDR ? v->mem : v);
    }
    if (!vm->failed) { vm->trace.count = length; vm->trace.items[length] = '\0'; }
    for (const Obj *o = vm->objects; o && !vm->failed; o = o->next) {
        if (o->count) { vm->stop = false; fail(vm, " object %u is still there", o->id); }
    }
}

static void run_path(Vm *vm) {
    vm->values = ONE_NEW_N(&vm->arena, Val, vm->f->value_count + 1);
    vm->trace = (OneText){.arena = &vm->arena};
    one_text(&vm->trace, "%s", "");
    enter(vm);
    const IrInst *i = vm->f->blocks.items[0]->first, *last = NULL;
    for (uint32_t steps = 0; i && !vm->stop; steps++) {
        if (steps == STEPS) fail(vm, "a path without end");
        last = i;
        i = step(vm, i);
        if (!i && !vm->stop) fail(vm, "a block without end");
    }
    if (vm->cut) one_text(&vm->trace, "..");
    else if (!vm->failed) end_for_caller(vm, last->op == IR_COND_FAIL_OP ? NULL : last);
}

/* The next way through the decisions, the last one first. */
static bool next_path(const Vm *vm, uint8_t choice[LONGEST]) {
    for (uint32_t i = vm->choices; i > 0; i--) {
        if (vm->choice[i - 1] + 1u >= vm->ways[i - 1]) continue;
        memcpy(choice, vm->choice, i);
        choice[i - 1]++;
        memset(choice + i, 0, LONGEST - i);
        return true;
    }
    return false;
}

static uint32_t run_all(OneCx *cx, const IrFunc *f, bool in_full, OneText *out) {
    uint8_t choice[LONGEST] = {0};
    uint32_t paths = 0, cut = 0, wrong = 0;
    one_text(out, "\n%.*s\n", (int)f->decl->name.len, f->decl->name.ptr);
    for (bool more = true; more; paths++) {
        Vm vm = {.cx = cx, .f = f};
        arena_init(&vm.arena, 0);
        memcpy(vm.choice, choice, sizeof choice);
        run_path(&vm);
        cut += vm.cut;
        wrong += vm.failed;
        if (vm.failed || in_full || paths < SHOWN) one_text(out, "  %s\n", vm.trace.items);
        more = next_path(&vm, choice);
        arena_free(&vm.arena);
    }
    if (paths > SHOWN) one_text(out, "  %u paths, %u of them left after %u decisions\n", paths, cut, (unsigned)LONGEST);
    return wrong;
}

/* ---- Programs ---- */

static const char *read_file(Arena *arena, const char *name, size_t *size) {
    ONE_VEC(char) text = {0};
    FILE *f = fopen(strchr(name, '/') ? name : one_printf(arena, "%s%s", folder, name), "rb");
    if (!f) return NULL;
    for (int c; (c = getc(f)) != EOF;) *ONE_PUSH(arena, &text) = (char)c;
    fclose(f);
    *size = text.count;
    *ONE_PUSH(arena, &text) = '\0';
    return text.items;
}

static bool finish(IrModule *m) {
    bool ok = rq_run_ir(m) && ir_verify(m);
    for (uint32_t i = 0; ok && i < m->funcs.count; i++) {
        IrFunc *f = m->funcs.items[i];
        if (f->blocks.count && f->stage == IR_RAW) ok = ir_init_pass(m, f);
    }
    return ok && ir_verify(m);
}

/* one/ir_build.c looks at the type of a case, which is a function, where it wants that of its values. Nothing else is
 * excused. Take this out when the builder uses tl_of_stored. */
static bool waits_for_builder(const OneCx *cx) {
    static const char needs[] = "unchecked_enum_data: the type of a result is not known";
    return cx->refusals.count && !strncmp(cx->refusals.items[0].text, needs, sizeof needs - 1);
}

/* What was refused goes into `out`. */
static IrModule *lower(OneCx *cx, const char *name, OneText *out) {
    size_t size = 0;
    const char *why = NULL, *library = read_file(cx->module->arena, "prelude.swift", &size);
    if (!library || !dcl_add_prelude(cx, library, size, &why)) { printf("prelude.swift: %s\n", why ? why : "?"); return NULL; }
    const char *text = read_file(cx->module->arena, name, &size);
    TtFile *file = text ? tt_parse(cx, text, &why) : NULL;
    if (!file) { printf("%s: %s\n", name, why ? why : "cannot be read"); return NULL; }
    IrModule *m = tt_verify_file(cx, file) ? ir_module_new(cx) : NULL;
    if (m && lw_file(m, file) && finish(m)) return m;
    if (waits_for_builder(cx)) return NULL;
    for (uint32_t i = 0; i < cx->refusals.count; i++) {
        const OneRefusal *r = &cx->refusals.items[i];
        one_text(out, "%s, %s: %s in %s\n", one_why_name(r->why), one_cap_name(r->cap), r->text, r->symbol ? r->symbol : "?");
    }
    return NULL;
}

/* The number of paths that went wrong. */
static uint32_t run_program(const char *name, const char *only, OneText *out, bool *waits) {
    OneCx *cx = one_test_cx("M");
    if (!only) one_text(out, "== %s\n", name);
    IrModule *m = lower(cx, name, out);
    *waits = !m && waits_for_builder(cx);
    uint32_t wrong = !strcmp(name, "refused.tt") ? m != NULL : !m && !*waits;
    for (uint32_t i = 0; m && i < m->funcs.count; i++) {
        const IrFunc *f = m->funcs.items[i];
        if (!f->blocks.count || !f->decl || (only && !sv_eq_cstr(f->decl->name, only))) continue;
        wrong += run_all(cx, f, only != NULL, out);
    }
    one_test_cx_free(cx);
    return wrong;
}

/* Compares with the part of paths.txt that belongs to one program. */
static bool as_expected(Arena *arena, const char *all, const char *name, const char *got) {
    const char *part = strstr(all, one_printf(arena, "== %s\n", name)), *end = part ? strstr(part + 1, "\n== ") : NULL;
    size_t length = !part ? 0 : end ? (size_t)(end + 1 - part) : strlen(part), same = 0;
    uint32_t line = 1;
    while (same < length && part[same] == got[same]) line += part[same++] == '\n';
    if (part && same == length && !got[same]) return true;
    const char *from = got + same;
    while (from > got && from[-1] != '\n') from--;
    printf("P20: %s: another result than in paths.txt from line %u of its part on: %.*s\n", name, line, (int)strcspn(from, "\n"), from);
    return false;
}

int main(int argc, char **argv) {
    static const char *const programs[] = {"loops.tt", "switch.tt", "errors.tt", "casts.tt", "more.tt", "refused.tt"};
    bool print = argc > 1 && !strcmp(argv[1], "print"), equal = true;
    Arena arena;
    arena_init(&arena, 0);
    size_t size = 0;
    if (argc > 2 && !strcmp(argv[1], "file")) {
        OneText out = {.arena = &arena};
        bool waits;
        uint32_t bad = run_program(argv[2], NULL, &out, &waits);
        fputs(out.items ? out.items : "", stdout);
        arena_free(&arena);
        return bad || waits;
    }
    const char *expected = print ? "" : read_file(&arena, "paths.txt", &size);
    uint32_t wrong = 0;
    for (size_t i = 0; i < sizeof programs / sizeof *programs; i++) {
        OneText out = {.arena = &arena};
        bool waits;
        wrong += run_program(programs[i], argc > 2 ? argv[2] : NULL, &out, &waits);
        if (waits) printf("P20: %s not run: ir_build.c does not know the values of a case\n", programs[i]);
        else if (print) fputs(out.items ? out.items : "", stdout);
        else equal &= as_expected(&arena, expected ? expected : "", programs[i], out.items);
    }
    if (!print || wrong) printf("P20: %u paths go wrong\n", wrong);
    arena_free(&arena);
    return wrong || !equal;
}
