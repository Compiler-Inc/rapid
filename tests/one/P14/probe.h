/* probe.h: what the tests of P14 share: reading files, and a module with one probe as its source. */
#ifndef RAPIDC_P14_PROBE_H
#define RAPIDC_P14_PROBE_H

#include "stand_in_dcl.h"
#include "with_headers.h"
#include "parser.h"

#include <stdio.h>

static char *read_file(Arena *arena, const char *path, size_t *length) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    ONE_VEC(char) bytes = {0};
    for (int c; (c = getc(f)) != EOF;) *ONE_PUSH(arena, &bytes) = (char)c;
    fclose(f);
    *length = bytes.count;
    *ONE_PUSH(arena, &bytes) = '\0';
    return bytes.items;
}

static bool open_probe(OneCx *cx, const char *folder, const char *probe) {
    size_t length;
    const char *why;
    char *prelude = read_file(cx->module->arena, one_printf(cx->arena, "%s/prelude.swift", folder), &length);
    if (!prelude || !dcl_add_prelude(cx, prelude, length, &why)) {
        printf("%s\n", prelude ? why : "no prelude");
        return false;
    }
    char *text = read_file(cx->module->arena, one_printf(cx->arena, "%s/probe/%s.swift", folder, probe), &length);
    if (!text) return false;
    ParseResult result;
    SourceFile *source = parse_source_file(cx->module->arena, text, (uint32_t)length, &result);
    if (!result.ok) {
        printf("%s: line %u: %s\n", probe, result.first_error.loc.line, result.first_error.msg);
        return false;
    }
    *cx->source = *source;
    bool ok = dcl_add_source(cx, cx->source, 0);
    ok &= dcl_infer_all(cx);
    if (!ok) printf("%s: some declarations could not be entered\n", probe);
    return true;
}

#endif /* RAPIDC_P14_PROBE_H */
