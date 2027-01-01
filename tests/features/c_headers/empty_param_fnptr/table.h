#ifndef EMPTY_PARAM_FNPTR_H
#define EMPTY_PARAM_FNPTR_H

typedef int (*zero_arg_fn)();

typedef struct {
    int (*next_id)();
    int (*fixed_id)(void);
    int (*apply_cb)(int (*cb)());
} ops_table_t;

ops_table_t make_ops_table(void);
zero_arg_fn get_counter_fn(void);

#endif
