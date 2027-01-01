/* types.c: the questions about types that need declarations. Without an argument it writes them as IR text; built with -DASK
 * it calls what became of that text and compares the answers with those of the stock compiler in types.def. */
#include <stdio.h>

#ifdef ASK
#define TYPE(n, type, can, concrete) unsigned char can_##n(void), concrete_##n(void);
#include "types.def"
#undef TYPE

static int check(const char *type, int can, int concrete, int want_can, int want_concrete) {
    if (can == want_can && concrete == want_concrete) return 0;
    printf("  WRONG %s: canBeClass %d, not %d; isConcrete %d, not %d\n", type, can, want_can, concrete, want_concrete);
    return 1;
}

int main(void) {
    int wrong = 0, count = 0;
#define TYPE(n, type, can, concrete) count++, wrong += check(type, can_##n(), concrete_##n(), can, concrete);
#include "types.def"
    printf("%d of %d types are what the stock compiler says\n", count - wrong, count);
    return wrong != 0;
}
#else
static void question(const char *name, int bits, const char *function, int n, const char *type) {
    printf("\nsil [ossa] @%s_%d : $@convention(thin) () -> Builtin.Int%d {\nbb0:\n", name, n, bits);
    printf("  %%0 = builtin \"%s\"<%s>() : $Builtin.Int%d\n  return %%0\n}\n", function, type, bits);
}

int main(void) {
    printf("sil_stage canonical\ndecls {\n  class K {}\n  class GK<T> {}\n  protocol P {}\n  protocol PC: AnyObject {}\n"
           "  @objc protocol OP {}\n  struct S { var k: K }\n  enum E { case a, b(K) }\n}\n");
#define TYPE(n, type, can, concrete) question("can", 8, "canBeClass", n, type); question("concrete", 1, "isConcrete", n, type);
#include "types.def"
    return 0;
}
#endif
