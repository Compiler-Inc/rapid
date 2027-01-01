/* What a stored type of a module file holds (sdk/rapidmod.c rmod_contents): each declaration is read once, at any
 * nesting. */
#include "../../../sdk/rapidmod.h"

#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

enum { LEVELS = 40, FIELDS = 8 };
static int failed;
static void check(bool ok, const char *what) {
    if (ok) return;
    printf("FAIL %s\n", what);
    failed = 1;
}

/* Asks for the layout of `name`: it has to be known, and nontrivial or not as `want` says. */
static void holds(const RMod *m, const char *name, bool want) {
    uint32_t size = 0, align = 0, stride = 0, xi = 0;
    bool nontrivial = !want;
    check(rmod_resolve_type_layout(m, name, &size, &align, &stride, &xi, &nontrivial), name);
    check(nontrivial == want && rmod_type_is_nontrivial(m, name) == want, name);
    check(size == 4, name);
}

int main(void) {
    /* L0 is eight Int32; each L<n> holds eight of L<n-1>. Without a memory the last one takes 8^40 steps. */
    static char names[LEVELS][8], text[LEVELS * FIELDS][4];
    static RModFieldSpec fields[LEVELS][FIELDS], others[4];
    static RModStructSpec structs[LEVELS + 6];
    size_t n = 0;
    for (int i = 0; i < LEVELS; i++) {
        snprintf(names[i], sizeof(names[i]), "L%d", i);
        for (int j = 0; j < FIELDS; j++) {
            snprintf(text[i * FIELDS + j], 4, "f%d", j);
            fields[i][j] = (RModFieldSpec){ .name = text[i * FIELDS + j], .type = i ? names[i - 1] : "Int32", .size = 4, .align = 4 };
        }
        structs[n++] = (RModStructSpec){ .name = names[i], .size = 4, .align = 4, .stride = 4, .fields = fields[i], .field_count = FIELDS };
    }
    /* Names that sort before and after what they hold; an alias and an optional on the way; the reference is last. */
    others[0] = (RModFieldSpec){ .name = "a", .type = "Middle", .size = 4, .align = 4 };
    others[1] = (RModFieldSpec){ .name = "m", .type = "Alias?", .size = 4, .align = 4 };
    others[2] = (RModFieldSpec){ .name = "z", .type = "String", .size = 4, .align = 4 };
    others[3] = (RModFieldSpec){ .name = "u", .type = "L3", .size = 4, .align = 4 };
    static const char *const holder[] = { "Above", "Middle", "Zlast", "Beside" };
    for (int i = 0; i < 4; i++)
        structs[n++] = (RModStructSpec){ .name = holder[i], .size = 4, .align = 4, .stride = 4, .fields = &others[i], .field_count = 1 };
    /* Enums that hold each other: only the pair with a reference in it is nontrivial. */
    static const RModEnumCaseSpec even[] = { { .name = "end" }, { .name = "next", .payload_type = "Odd", .has_payload = true } };
    static const RModEnumCaseSpec odd[] = { { .name = "next", .payload_type = "Even", .has_payload = true } };
    static const RModEnumCaseSpec left[] = { { .name = "next", .payload_type = "Right", .has_payload = true } };
    static const RModEnumCaseSpec right[] = { { .name = "next", .payload_type = "Left", .has_payload = true },
                                              { .name = "text", .payload_type = "Above", .has_payload = true } };
    const RModEnumSpec enums[] = {
        { .name = "Even", .size = 4, .align = 4, .stride = 4, .cases = even, .case_count = 2 },
        { .name = "Odd", .size = 4, .align = 4, .stride = 4, .cases = odd, .case_count = 1 },
        { .name = "Left", .size = 4, .align = 4, .stride = 4, .cases = left, .case_count = 1 },
        { .name = "Right", .size = 4, .align = 4, .stride = 4, .cases = right, .case_count = 2 },
    };
    const RModConstSpec alias = { .name = "Alias", .type = "Zlast", .value = "Zlast", .flags = RMOD_CONST_FLAG_TYPEALIAS };
    const RModSpec spec = { .module_name = "Nested", .platform = "macos", .minos = "15.0", .structs = structs, .struct_count = n,
                            .enums = enums, .enum_count = 4, .consts = &alias, .const_count = 1 };
    char path[] = "/tmp/contentsXXXXXX";
    int fd = mkstemp(path);
    check(fd >= 0 && !close(fd) && !rmod_write(path, &spec), "write the module file");
    RMod *m = failed ? NULL : rmod_open(path);
    unlink(path);
    check(m != NULL, "open the module file");
    if (!m) return 1;
    clock_t start = clock();
    for (int i = 0; i < LEVELS; i++) holds(m, names[i], false);
    check(clock() - start < CLOCKS_PER_SEC, "the time must not grow with the nesting");
    holds(m, "Zlast", true);
    holds(m, "Middle", true);
    holds(m, "Above", true);
    holds(m, "Nested.Above", true);
    holds(m, "Beside", false);
    holds(m, "Even", false);
    holds(m, "Odd", false);
    holds(m, "Left", true);
    holds(m, "Right", true);
    rmod_close(m);
    if (!failed) printf("contents: ok\n");
    return failed;
}
