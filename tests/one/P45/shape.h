/*
 * shape.h: small programs as text, one letter for each step.
 *
 *   D  a new variable without one yet
 *   V  a new variable with a value      }  the scope ends; without it, at the end      '  the next step is about the 2nd one
 *   T  _ = consume x    E  eat(x)    U  look(x)    =  x = a new value    .a  the next step is about that property of x
 *   L  lends x to a call that comes later    C  a closure for such a call, that has x    G  the call is over, for the last L or C
 *   ( | )  if, else     [ ]  a loop that may run any number of times     !  break    ^  continue    R  return
 *   ?  a call that can throw: then the variables go away, and k is called
 *   any other letter: a call of that name
 */
#ifndef P45_SHAPE_H
#define P45_SHAPE_H

#include "types.h"

#define SHAPE_TEXT 400

typedef enum ShapeOf { OF_NONCOPYABLE, OF_COPYABLE, OF_DROPPED, OF_FIXED } ShapeOf;

IrFunc *shape_func(World *w, const char *text, const Ty *type, ShapeOf of);
/* The trace of one run: what was called, and -1 for the object that went away. The caller frees it. NULL: it failed. */
char *shape_run(World *w, const IrFunc *f, uint64_t seed);

/* random.c: such programs, and whether some way through one of them is wrong. */
typedef enum Kind { KIND_SOLO, KIND_OBJ, KIND_QUAD, KIND_OUTER } Kind;
typedef struct Sample { char text[SHAPE_TEXT]; Kind kind; uint32_t count; } Sample;     /* `count` variables */
typedef struct Dice { uint64_t state; } Dice;
uint32_t roll(Dice *d, uint32_t sides);
Sample random_sample(Dice *d);
bool sample_is_wrong(const Sample *s, uint64_t tries);
bool random_shapes(uint32_t programs, uint64_t seed);

/* swift.c: Ours.swift and main.swift in `folder`, with right programs only. */
bool write_swift(const char *folder, uint32_t programs, uint64_t seed);
bool write_swift_texts(const char *folder, char *const *texts, uint32_t count);

/* one/ir_move.c; here until ir_pass.h has it. */
bool ir_move_pass(IrModule *m, IrFunc *f);

#endif
