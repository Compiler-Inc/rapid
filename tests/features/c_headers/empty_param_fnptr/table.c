#include "table.h"

static int next_id_impl() {
    static int cur = 10;
    return ++cur;
}

static int fixed_id_impl(void) {
    return 42;
}

static int apply_cb_impl(int (*cb)()) {
    return cb ? cb() * 2 : -1;
}

ops_table_t make_ops_table(void) {
    return (ops_table_t){next_id_impl, fixed_id_impl, apply_cb_impl};
}

zero_arg_fn get_counter_fn(void) {
    return next_id_impl;
}
