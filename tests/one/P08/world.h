/*
 * world.h: a few declarations and types made by hand, for the tests of the IR verifier and the initialization pass.
 * world.c answers dcl.h and tl.h for them. When the real answers can be linked, only world.c has to go.
 */
#ifndef P08_WORLD_H
#define P08_WORLD_H

#include "ir_pass.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct World {
    OneCx *cx;
    IrModule *m;
    /* class Obj {}   class Root { var a: Obj; let b: Obj; var n: Int64; var t: (Obj, Obj) }
     * class Derived: Root { var c: Obj; var d: Obj }   actor Act { var e: Obj }
     * struct Pair { var x: Obj; var y: Obj }   struct Trio { var a: Obj; let b: Obj; var n: Int64; var t: (Obj, Obj) }
     * struct Acc { var p: Obj; var q: Obj; var r: Obj; var w: Obj { init(initializes: p, q, accesses: r) set } }
     * struct Weak { weak var w: Obj? }
     * struct Lone: ~Copyable { var o: Obj }
     * enum Choice { case none, one(Obj), num(Int64) }   enum Optional<Wrapped> */
    const Dcl *module, *swift;
    const Dcl *obj, *root, *derived, *act, *pair, *trio, *acc, *holder, *choice, *optional, *proto;
    const Dcl *root_fields[4], *derived_fields[2], *act_e, *pair_x, *pair_y, *trio_fields[4], *acc_fields[3], *acc_w, *holder_w;
    const Dcl *case_none, *case_one, *case_num, *some, *nothing;
    const Dcl *root_init, *derived_init, *act_init, *trio_init, *a_let, *a_var;
    const Ty *Obj, *Root, *Derived, *Act, *Pair, *Trio, *Acc, *Holder, *Lone, *Choice, *OptObj, *Exist;
    const Ty *Int64, *Int1, *Word, *Box, *Pointer, *Tuple, *Nested, *Error, *Void;
} World;

World *world_new(void);
void world_free(World *w);
/* A struct with that many properties of type Obj. */
const Ty *world_struct(World *w, const char *name, uint32_t fields);

/* ---- Building ---- */

IrSlotTy slot(const Ty *ty, IrConv conv);
/* Lists end with a slot whose `ty` is NULL. */
typedef struct SigText { IrRep rep; bool async, noescape; IrCoro coro; IrSlotTy params[6], results[4], yields[3], error; } SigText;
const IrSig *make_sig(World *w, const SigText *s);
IrFunc *declare(World *w, const char *symbol, const IrSig *sig, const Dcl *decl);
/* A function of the program under test, with its entry block. */
IrB begin(World *w, const char *symbol, const IrSig *sig, const Dcl *decl);
IrValue *param(const IrB *b, uint32_t n);

IrValue *op(IrB *b, IrOp o, IrAttrs at, uint32_t count, IrValue *const *operands);
#define OP(b, o, at, ...) op((b), (o), (IrAttrs)at, (uint32_t)(sizeof((IrValue *[]){__VA_ARGS__}) / sizeof(IrValue *)), \
                             (IrValue *[]){__VA_ARGS__})
#define OP0(b, o, at) op((b), (o), (IrAttrs)at, 0, NULL)
#define AT(...) {__VA_ARGS__}
/* A call; NULL arguments end the list. */
IrValue *call(IrB *b, IrFunc *f, uint32_t flags, uint32_t count, IrValue *const *args);
#define CALL(b, f, ...) call((b), (f), 0, (uint32_t)(sizeof((IrValue *[]){__VA_ARGS__}) / sizeof(IrValue *)), (IrValue *[]){__VA_ARGS__})
#define CALL0(b, f) call((b), (f), 0, 0, NULL)
/* A call that can throw; goes on in the normal block. */
typedef struct Tried { IrBlock *normal, *error; IrValue *result, *thrown; } Tried;
Tried try_call(IrB *b, IrFunc *f, uint32_t count, IrValue *const *args);

void print_refusals(const World *w, uint32_t from);
bool refused_with(const World *w, uint32_t from, OneWhy why);

/* ---- edit.c: changes that keep links and use counts right, and nothing else ---- */
void edit_operand(IrInst *i, uint32_t n, IrValue *x);
void edit_drop(IrInst *i);
void edit_move(IrInst *i, IrInst *place);              /* in front of `place`, wherever it was */
void edit_again(const IrInst *i, IrInst *place);       /* once more, in front of `place`; only without results */

/* The functions of test_verify.c that are right. */
extern const uint32_t right_count;
IrFunc *right_function(World *w, uint32_t n);
/* A program of test_random.c, before the pass. */
IrFunc *random_function(World *w, uint64_t seed, uint32_t number);

/* ---- The tests; each gives the number of failures ---- */
int test_flow(void);
int test_verify(void);
int test_init(void);
int test_edge(void);
int test_owner(uint32_t programs, uint64_t seed);
int test_corrupt(uint32_t programs, uint64_t seed);
int test_random(uint32_t programs, uint64_t seed);
int test_region(uint32_t programs, uint64_t seed);

/* ---- interp.c: runs a function step by step. In RAW IR it knows at each point what memory holds, which is what the
 * initialization pass has to find out; afterwards the program must do the same without knowing. ---- */
typedef struct Run {
    char *trace;                 /* calls and releases, in order */
    size_t length;
    char error[160];             /* "": none */
    bool given_up;               /* too long */
    uint32_t steps;
} Run;
Run run_function(World *w, const IrFunc *f, uint64_t path);
void run_free(Run *r);

#endif
