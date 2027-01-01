/* What two_images.swift asks for: the metadata that the accessors of our object give. */
#include <stddef.h>

typedef struct Response { const void *metadata; size_t state; } Response;

#define ACCESSOR(name, symbol) extern Response name(size_t request) __asm("_$sSo" symbol "Ma") __attribute__((visibility("hidden")))
ACCESSOR(rect, "6CGRectV");
ACCESSOR(comparison, "18NSComparisonResultV");
ACCESSOR(options, "22NSStringCompareOptionsV");
ACCESSOR(name, "18NSNotificationNamea");
ACCESSOR(space, "15CGColorSpaceRefa");
ACCESSOR(string, "18CFMutableStringRefa");
ACCESSOR(range, "8_NSRangeV");
ACCESSOR(decimal, "9NSDecimala");

const void *our_metadata(int i);
const void *our_metadata(int i) {
    Response (*const all[])(size_t) = {rect, comparison, options, name, space, string, range, decimal};
    const Response first = all[i](0), again = all[i](0);
    return first.state || again.state || first.metadata != again.metadata ? NULL : first.metadata;
}
