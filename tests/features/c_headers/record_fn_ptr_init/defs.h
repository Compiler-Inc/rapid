#ifndef RECORD_FNPTR_INIT_H
#define RECORD_FNPTR_INIT_H

typedef int (*cb_fn_t)(int);

typedef struct {
    int tag;
    cb_fn_t required_cb;
    void (* _Nullable optional_cb)(int);
} cb_struct_t;

typedef union {
    int tag;
    void (* _Nullable handler)(int);
} cb_union_t;

#endif
