/* The types that our object names, in the order of the source. `open` is the metadata of Open<T>, or NULL. */
#include <stddef.h>
#include <stdint.h>

typedef struct Name { const char *text; uint64_t length; } Name;
extern const Name names_Cases[], names_Open[];
extern const void *swift_getTypeByMangledNameInContext(const char *name, size_t length, const void *context, const void *const *arguments);

const void *ours_type(long i, const void *const *open);
const void *ours_type(long i, const void *const *open) {
    const Name *n = open ? &names_Open[i] : &names_Cases[i];
    return swift_getTypeByMangledNameInContext(n->text, n->length, open ? open[1] : NULL, open ? open + 2 : NULL);
}
