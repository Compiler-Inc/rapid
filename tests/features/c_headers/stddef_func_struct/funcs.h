#include <sys/_types/_size_t.h>
#include <sys/_types/_ptrdiff_t.h>
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

typedef void (*byte_visit_fn)(const void * _Nullable data, size_t len, void * _Nullable ctx);

typedef struct {
    size_t count;
    ptrdiff_t delta;
} span_pair_t;

typedef struct {
    int (* _Nullable measure)(const char * _Nullable name, size_t len);
    byte_visit_fn _Nullable visit;
    bool (* _Nonnull accepts)(size_t n);
} callback_table_t;

callback_table_t make_callback_table(void);
span_pair_t make_span_pair(size_t count, ptrdiff_t delta);
