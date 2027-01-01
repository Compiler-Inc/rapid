#include "layouts.h"
int32_t twice(int32_t x) { return 2 * x; }
Flags flags(void) { return (Flags){200, 7}; }
struct Tight tight(void) { return (struct Tight){1, 11}; }
struct Four four(void) { return (struct Four){2, 22}; }
struct Loose loose(void) { return (struct Loose){3, 33}; }
struct Two two(void) { return (struct Two){4, 44}; }
struct StillTwo still_two(void) { return (struct StillTwo){5, 55}; }
struct Outer outer(void) { return (struct Outer){6, {7, 77}, 66}; }
static struct Old one = {8, 88};
struct Old *old(void) { return &one; }
struct Named named(void) { return (struct Named){9, 99, 999}; }
