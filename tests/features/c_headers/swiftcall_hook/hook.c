#include "bridge.h"
#include <stdlib.h>

struct _OpaqueItem {
    int32_t value;
};

__attribute__((swiftcall)) void (*dispatch_hook)(
    ItemHandle item,
    dispatch_orig_fn original
) = 0;

static __attribute__((swiftcall)) void default_dispatch(ItemHandle item) {
    item->value += 1;
}

ItemHandle make_item(int32_t value) {
    ItemHandle item = (ItemHandle)malloc(sizeof(*item));
    item->value = value;
    return item;
}

int32_t read_item(ItemHandle item) {
    return item->value;
}

void write_item(ItemHandle item, int32_t value) {
    item->value = value;
}

void trigger_item(ItemHandle item) {
    if (dispatch_hook) {
        dispatch_hook(item, default_dispatch);
    } else {
        default_dispatch(item);
    }
}

void free_item(ItemHandle item) {
    free(item);
}
