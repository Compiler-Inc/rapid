#include <stdint.h>

typedef struct _OpaqueItem *ItemHandle;

typedef __attribute__((swiftcall)) void (*dispatch_orig_fn)(ItemHandle _Nonnull item);

__attribute__((__visibility__("default")))
__attribute__((swiftcall)) void (* _Nullable dispatch_hook)(
    ItemHandle _Nonnull item,
    dispatch_orig_fn _Nonnull original
);

ItemHandle _Nonnull make_item(int32_t value);
int32_t read_item(ItemHandle _Nonnull item);
void write_item(ItemHandle _Nonnull item, int32_t value);
void trigger_item(ItemHandle _Nonnull item);
void free_item(ItemHandle _Nonnull item);
