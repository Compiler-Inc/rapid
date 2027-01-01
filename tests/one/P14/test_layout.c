/*
 * test_layout.c: tl_info, tl_field_offset and tl_enum against values that a program of the stock compiler printed.
 *
 *     test_layout <folder>            <folder>/probe/layouts.txt: variable, case, size, stride, alignment, bytes
 *
 * The bits that tl_enum gives for a case must be in every value of that case, and in no value of another one.
 */
#include "probe.h"
#include "tl.h"

#include <stdlib.h>
#include <string.h>

typedef struct Run { OneCx *cx; uint32_t checks, failed; } Run;

static bool check(Run *r, bool ok, const char *line, const char *what) {
    r->checks++;
    if (!ok && ++r->failed <= 40) printf("FAILED %s: %s\n", what, line);
    return ok;
}

static bool holds(const TlCase *c, const uint8_t *bytes, uint32_t size) {
    for (uint32_t i = 0; i < c->bit_count; i++) {
        TlBits b = c->bits[i];
        uint64_t value = 0;
        if (b.offset + b.size > size) return false;
        memcpy(&value, bytes + b.offset, b.size);
        if ((value & b.mask) != b.value) return false;
    }
    return true;
}

static void check_case(Run *r, const Ty *t, const char *name, const uint8_t *bytes, uint32_t size, const char *line) {
    const TlEnum *e = tl_enum(r->cx, t, NULL);
    if (!check(r, e != NULL, line, "tl_enum")) return;
    bool found = false;
    for (uint32_t i = 0; i < e->case_count; i++) {
        const TlCase *c = &e->cases[i];
        bool same = sv_eq_cstr(c->decl->name, name);
        found |= same;
        if (same) check(r, holds(c, bytes, size), line, "the bits of its case");
        else if (c->bit_count) check(r, !holds(c, bytes, size), line, "it looks like another case");
        if (!same || c->payload || !c->bit_count) continue;
        /* Made from nothing, a case without payload has all the bytes that stock wrote. */
        uint8_t *made = ONE_NEW_N(r->cx->arena, uint8_t, size + 1u);
        for (uint32_t k = 0; k < c->bit_count; k++) memcpy(made + c->bits[k].offset, &c->bits[k].value, c->bits[k].size);
        check(r, !memcmp(made, bytes, size), line, "the bytes of a case without payload");
    }
    check(r, found, line, "there is such a case");
}

static const Ty *type_of(OneCx *cx, const char *name) {
    const Dcl *d = dcl_find(cx, "M", NULL, name, NULL);
    return d ? tl_lower(cx, dcl_type(cx, d), tl_exact()) : ty_unknown(cx);
}

static void check_offsets(Run *r, const Ty *t, char *numbers, const char *line) {
    uint32_t i = 0;
    DclList fields;
    if (!check(r, dcl_fields(r->cx, ty_decl(t), &fields), line, "dcl_fields")) return;
    for (char *n = strtok(numbers, " "); n; n = strtok(NULL, " "), i++) {
        uint32_t offset = UINT32_MAX;
        bool ok = i < fields.count && tl_field_offset(r->cx, t, fields.items[i], 0, NULL, &offset);
        check(r, ok && offset == (uint32_t)atoi(n), line, "an offset");
    }
}

static void check_line(Run *r, const char *line) {
    OneCx *cx = r->cx;
    char *copy = one_printf(cx->arena, "%s", line);
    char *space = strchr(copy, ' ');
    if (!space) return;
    *space = '\0';
    const Ty *t = type_of(cx, copy);
    char name[64], hex[512];
    unsigned size, stride, align;
    if (!check(r, ty_known(t), line, "the type is known")) return;
    if (!strncmp(space + 1, "offsets ", 8)) {
        check_offsets(r, t, space + 9, line);
        return;
    }
    if (sscanf(space + 1, "%63s %u %u %u %511s", name, &size, &stride, &align, hex) != 5) return;
    const TlInfo *info = tl_info(cx, t, NULL);
    if (!check(r, info->is.known && info->fixed, line, "tl_info")) return;
    check(r, info->size == size && info->stride == stride && info->align == align, line, "size, stride, alignment");
    if (!strcmp(name, "-")) return;
    uint8_t *bytes = ONE_NEW_N(cx->arena, uint8_t, size + 1u);
    for (uint32_t i = 0; i < size; i++) {
        char pair[3] = {hex[i * 2], hex[i * 2 + 1], 0};
        bytes[i] = (uint8_t)strtoul(pair, NULL, 16);
    }
    check_case(r, t, name, bytes, size, line);
}

int main(int argc, char **argv) {
    const char *folder = argc > 1 ? argv[1] : "tests/one/P14";
    Run r = {.cx = one_test_cx("M")};
    size_t length;
    char *text = read_file(r.cx->arena, one_printf(r.cx->arena, "%s/probe/layouts.txt", folder), &length);
    if (!text || !open_probe(r.cx, folder, "layouts")) return 1;
    for (char *line = text, *next; line && *line; line = next) {
        next = strchr(line, '\n');
        if (next) *next++ = '\0';
        check_line(&r, line);
    }
    printf("%s layouts: %u checks, %u failed\n", r.failed || !r.checks ? "FAIL" : "PASS", r.checks, r.failed);
    one_test_cx_free(r.cx);
    return r.failed || !r.checks;
}
