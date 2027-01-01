/*
 * test_private.c: which type a written name means where a private type of that name stands near. The answers are those of
 * the stock compiler; "not known" stands for its "'B' is inaccessible due to 'private' protection level".
 *
 *     test_private                       from the top folder of the repository
 */
#include "parser.h"
#include "dcl.h"

#include "check.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PRELUDE "tests/one/prelude.swift"

static const char kSource[] =
    "struct T {}\n"
    "class Base { private struct T {}; private typealias N = Int; fileprivate struct F {}\n"
    "  private func inBase() -> T { T() }\n"
    "  struct Inner { fileprivate func inNested() -> T { fatalError() } }\n"
    "  class Below: Base { fileprivate func inBelow() -> T { fatalError() } } }\n"
    "extension Base { private func inExtension() -> T { T() }; struct Later { fileprivate func inLater() -> T { fatalError() } } }\n"
    "class Derived: Base { func inDerived() -> T { T() } }\n"
    "private func besideFile(_: Base.F) -> Base.F { fatalError() }\n"
    "private func besidePrivate() -> Base.T { fatalError() }\n"
    "private func besideAlias() -> Base.N { 1 }\n"
    "struct Host { private struct K { struct Deep {} }\n"
    "  private func inHost() -> K.Deep { fatalError() } }\n";

static const struct { const char *owner, *name, *result; } kAnswers[] = {
    {"Base", "inBase()", "M.Base.T"}, {"Base.Inner", "inNested()", "M.Base.T"}, {"Base.Below", "inBelow()", "M.Base.T"},
    {"Base", "inExtension()", "M.Base.T"}, {"Base.Later", "inLater()", "M.Base.T"}, {"Derived", "inDerived()", "M.T"},
    {"", "besideFile(_:)", "M.Base.F"}, {"", "besidePrivate()", NULL}, {"", "besideAlias()", NULL},
    {"Host", "inHost()", "M.Host.K.Deep"},
};

static char *read_text(const char *path, size_t *size) {
    FILE *f = fopen(path, "rb");
    if (!f || fseek(f, 0, SEEK_END)) return NULL;
    const long length = ftell(f);
    char *text = length < 0 ? NULL : malloc((size_t)length + 1u);
    rewind(f);
    *size = text ? fread(text, 1, (size_t)length, f) : 0;
    if (text) text[*size] = '\0';
    fclose(f);
    return text;
}

static bool add_source(OneCx *cx) {
    ParseResult result = {0};
    Arena *arena = cx->module->arena;
    cx->module->files[0].path = "a.swift";
    SourceFile *file = parse_source_file(arena, arena_copy_bytes(arena, kSource, strlen(kSource)), (uint32_t)strlen(kSource), &result);
    if (!file || !result.ok) return false;
    *cx->source = *file;
    return dcl_add_source(cx, cx->source, 0);
}

int main(void) {
    OneCx *cx = one_test_cx("M");
    size_t size;
    const char *why = "it cannot be read";
    char *prelude = read_text(PRELUDE, &size);
    if (CHECK(prelude && dcl_add_prelude(cx, prelude, size, &why)) && CHECK(add_source(cx))) {
        for (size_t i = 0; i < sizeof kAnswers / sizeof *kAnswers; i++) {
            const Dcl *d = dcl_find(cx, "M", kAnswers[i].owner, kAnswers[i].name, NULL);
            if (!CHECK(d != NULL)) continue;
            const Ty *type = dcl_type(cx, d), *result = ty_is(type, TY_FUNC) ? type->as.func.result : NULL;
            const char *got = result && ty_known(result) ? ty_str(cx, result) : NULL;
            if (!CHECK(got ? kAnswers[i].result && !strcmp(got, kAnswers[i].result) : !kAnswers[i].result))
                printf("    %s: %s, not %s\n", kAnswers[i].name, got ? got : "not known",
                       kAnswers[i].result ? kAnswers[i].result : "refused");
        }
    }
    free(prelude);
    one_test_cx_free(cx);
    return check_done("private types");
}
