#include <stdint.h>

struct FwBox {
    int32_t value;
};

static inline int32_t fw_scale_box(struct FwBox box, int32_t factor) {
    return box.value * factor;
}
