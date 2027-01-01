/*
 * types.h: the small world of the tests of P08, with a few types that cannot be copied.
 */
#ifndef P45_TYPES_H
#define P45_TYPES_H

#include "../P08/world.h"

typedef struct Types {
    /* struct Solo: ~Copyable { let o: Obj; deinit }
     * struct Quad: ~Copyable { var a, b, c, d: Solo }
     * struct Outer: ~Copyable { var q: Quad; var z: Solo }
     * struct Mixed: ~Copyable { var a: Solo; var i: Int64; var r: Obj; var b: Solo }
     * struct Trio: ~Copyable { var a, b, c: Solo; deinit } */
    const Ty *Solo, *Quad, *Outer, *Mixed, *Trio;
} Types;

Types types_new(World *w);

#endif
