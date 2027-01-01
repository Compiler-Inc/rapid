/*
 * test_names_kept.c: what the checker remembers about a name of a library must not hang on the text it was asked with.
 * The text may lie on the stack of a caller, and another name may lie there at the next question.
 */
#include "sdk_swift_v2.h"
#include "typecheck_internal.h"

#include <stdio.h>
#include <string.h>

static uint64_t fnv(const char *text) {
    uint64_t h = 14695981039346656037ull;
    for (; *text; text++) h = (h ^ (unsigned char)*text) * 1099511628211ull;
    return h;
}

/* The slot of signature_names_type. */
static uint32_t slot(const char *name) {
    uint32_t h = (uint32_t)strlen(name);
    for (; *name; name++) h = h * 31u + (unsigned char)*name;
    return h % 64u;
}

int main(void) {
    /* A library Kit in which one signature uses the type Colours of a header. */
    static const char strings[] = "\0Kit\0(Kit.Colours) -> ()";
    static const char known[] = "Colours";
    const SdkV2Module module = {.name_off = 1};
    const SdkV2HtSlot1 modules[2] = {{0, (uint32_t)(fnv("Kit") >> 32)}, {SDK_V2_EMPTY_SLOT, 0}};
    const SdkV2HtSlot1 swapped[2] = {modules[1], modules[0]}, none[1] = {{SDK_V2_EMPTY_SLOT, 0}};
    const SdkV2Header header = {.nmodules = 1, .mod_ht_cap = 2, .objc_class_ht_cap = 1};
    const SdkSwiftV2 table = {.fd = -1, .hdr = &header, .modules = &module, .mod_ht = fnv("Kit") & 1u ? swapped : modules,
                              .objc_class_ht = none, .strtab = strings, .strtab_size = sizeof(strings)};
    static TcContext ctx;
    StrView imports[] = {sv_make("Kit", 3)};
    arena_init(&ctx.arena, 0);
    ctx.opts.sdk_v2 = &table;
    ctx.imports = imports;
    ctx.import_count = 1;
    ctx.import_set = 1;

    char text[sizeof(known)] = "Unknown";
    for (char c = 'a'; slot(text) != slot(known); c++) {          /* another name with the same place in the memory */
        if (c > 'z') {
            c = 'a';
            text[5]++;
        }
        text[6] = c;
    }
    const uint32_t length = (uint32_t)strlen(text);
    int failures = 0;
    if (tc_name_may_be_imported(&ctx, sv_make(text, length))) failures += printf("FAIL: %s is in no signature\n", text);
    memcpy(text, known, sizeof(known));
    if (!tc_name_may_be_imported(&ctx, sv_make(known, length)))
        failures += printf("FAIL: %s got the answer that another name had been given\n", known);
    arena_free(&ctx.arena);
    if (!failures) puts("names kept: ok");
    return failures != 0;
}
