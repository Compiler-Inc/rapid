#include <stdatomic.h>

typedef enum __attribute__((enum_extensibility(open))) AccessOrder : int {
    AccessOrderRelaxed = memory_order_relaxed,
    AccessOrderConsume = memory_order_consume,
    AccessOrderAcquire = memory_order_acquire,
    AccessOrderRelease = memory_order_release,
    AccessOrderAcqRel = memory_order_acq_rel,
    AccessOrderSeqCst = memory_order_seq_cst
} AccessOrder;

typedef AccessOrder access_order_t;

static inline int order_pair(access_order_t first, access_order_t second) {
    return 10 * (int)first + (int)second;
}
