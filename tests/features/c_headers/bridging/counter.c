#include "parts/counter.h"
#include <stdlib.h>
struct Counter { int value; };
Counter *counter_new(int start) { Counter *c = malloc(sizeof *c); c->value = start; return c; }
int counter_next(Counter *c) { return c->value++; }
void counter_free(Counter *c) { free(c); }
