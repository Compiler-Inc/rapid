#include "aliases.h"

int counter_storage = 2;
const int factor_storage = 3;

int scale_value(int x) { return x * factor_storage; }
int add_pair(int a, int b) { return a + b; }
int variadic_fn(int n, ...) { return n; }
