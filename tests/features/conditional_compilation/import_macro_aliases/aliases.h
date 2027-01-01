#pragma once

int scale_value(int x);
#define SCALE scale_value
#define STEP SCALE

int add_pair(int a, int b);
#define ADD_PAIR (add_pair)

static inline int double_it(int x) { return x * 2; }
#define TWICE double_it

extern int counter_storage;
#define COUNTER counter_storage

extern const int factor_storage;
#define FACTOR factor_storage

enum {
    MODE_BASE = 10,
    SELF_ENUM = 4
};
#define DEFAULT_MODE MODE_BASE
#define SELF_ENUM SELF_ENUM

enum Small : short {
    SMALL_ONE = 5
};
#define ONE_SMALL SMALL_ONE

int variadic_fn(int n, ...);
#define VARIADIC_ALIAS variadic_fn
