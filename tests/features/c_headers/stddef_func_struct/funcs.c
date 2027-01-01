#include "funcs.h"
#include <string.h>

static int sample_measure(const char *name, size_t len) {
    return (int)(name ? strlen(name) + len : len);
}

static bool sample_accepts(size_t n) {
    return n > 0;
}

static void sample_visit(const void *data, size_t len, void *ctx) {
    (void)data;
    if (ctx) *(size_t *)ctx += len;
}

callback_table_t make_callback_table(void) {
    return (callback_table_t){sample_measure, sample_visit, sample_accepts};
}

span_pair_t make_span_pair(size_t count, ptrdiff_t delta) {
    return (span_pair_t){count, delta};
}
