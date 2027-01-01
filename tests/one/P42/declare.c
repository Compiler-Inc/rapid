/*
 * The declarations of a test module, entered as pipe_open does it, with library modules that are written as source: the
 * shared stand-in for Swift, _Concurrency and Foundation (tests/one/prelude.swift), modules.swift and, for the programs
 * that ask for it, library.swift as `Lib`.
 */
#include "support.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void add_library(P42Module *m, const char *text) {
    const char *why = NULL;
    char *copy = one_printf(&m->arena, "%s", text);      /* the trees point into it */
    if (dcl_add_prelude(&m->cx, copy, strlen(copy), &why)) return;
    printf("a library module cannot be entered: %s\n", why ? why : "no reason");
    abort();
}

static void add_library_file(P42Module *m, const char *path) {
    char *text = p42_read(path);
    if (!text) abort();
    add_library(m, text);
    free(text);
}

void p42_declare(P42Module *m, const char *library, bool members) {
    m->module.types = ty_table_new(&m->arena);
    m->module.dcls = dcl_table_new(&m->arena);
    add_library_file(m, "../prelude.swift");
    add_library_file(m, "modules.swift");
    if (library) add_library(m, one_printf(&m->arena, "// module: Lib\n%s", library));
    for (uint32_t i = 0; i < m->module.file_count; i++) dcl_add_names(&m->cx, m->module.files[i].source, i);
    if (members) p42_add_members(m);
}

void p42_add_members(P42Module *m) {
    for (uint32_t i = 0; i < m->module.file_count; i++) {
        m->cx.file = i;
        p42_check(dcl_add_members(&m->cx, m->module.files[i].source, i), "members", "file %u: %s", i,
                  m->cx.refusals.count ? m->cx.refusals.items[0].text : "no reason");
    }
    m->cx.file = 0;
}

/* Foundation has the version 5, a module `Missing` is known not to be there. Weak: where the real one is linked, that one
 * counts, and the tests of its answers are left out. */
bool p42_own_imports;
__attribute__((weak)) bool dcl_can_import(OneCx *cx, StrView path, const char *version, bool underlying, bool *out) {
    (void)cx;
    p42_own_imports = true;
    bool old = version && strtol(version, NULL, 10) > (underlying ? 4 : 5);
    *out = !old && !sv_eq_cstr(path, "Missing");
    return sv_eq_cstr(path, "Swift") || sv_eq_cstr(path, "Foundation") || sv_eq_cstr(path, "Darwin.C") || !*out;
}
