#include "../compiler/diagnostics.h"

#include <stdlib.h>
#include <string.h>

static unsigned checks, failures;
#define CHECK(expr) do { \
    ++checks; \
    if (!(expr)) { \
        fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); \
        ++failures; \
    } \
} while (0)

static void check_registry(void) {
    for (int i = 0; i < DIAG_CODE_COUNT; ++i) {
        const DiagDescriptor *d = diag_descriptor((DiagCode)i);
        CHECK(d && d->id && *d->id && d->category && *d->category && d->message);
        CHECK(d && d->severity < DIAG_SEVERITY_COUNT && diag_find_code(d->id) == d);
    }
    CHECK(!diag_descriptor(DIAG_CODE_COUNT) && !diag_find_code("unknown.id"));
    CHECK(!strcmp(diag_severity_name(DIAG_ERROR), "error"));
    CHECK(!strcmp(diag_severity_name(DIAG_WARNING), "warning"));
    CHECK(!strcmp(diag_severity_name(DIAG_NOTE), "note"));
    CHECK(!strcmp(diag_severity_name(DIAG_REMARK), "remark"));
}

static bool at(const DiagEngine *e, DiagFile f, size_t offset, size_t line,
               size_t column, size_t byte, size_t display) {
    DiagLocation loc;
    return diag_locate(e, f, offset, &loc) && loc.line == line && loc.column == column &&
           loc.byte_column == byte && loc.display_column == display;
}

static void check_sources(void) {
    DiagOptions options = {.tab_width = 8};
    DiagEngine *e = diag_create(&options);
    CHECK(e);
    if (!e) return;
    /* Tab, decomposed accent, wide ideograph, supplementary scalar. */
    static const char first[] = "\te\xcc\x81\xe7\x95\x8c\xf0\x9f\x8d\x82Z";
    char path[] = "Mixed.swift";
    char source[] = "\te\xcc\x81\xe7\x95\x8c\xf0\x9f\x8d\x82Z\r\nB\rC\n";
    DiagFile f = diag_add_source(e, path, source, sizeof(source) - 1);
    path[0] = source[0] = '?';
    CHECK(f && diag_path(e, f) && !strcmp(diag_path(e, f), "Mixed.swift"));
    size_t n = 0;
    const char *s = diag_line(e, f, 1, &n);
    CHECK(s && n == sizeof(first) - 1 && !memcmp(s, first, n));
    s = diag_line(e, f, 2, &n);
    CHECK(s && n == 1 && *s == 'B');
    s = diag_line(e, f, 3, &n);
    CHECK(s && n == 1 && *s == 'C');
    CHECK(diag_line(e, f, 4, &n) && n == 0);
    CHECK(!diag_line(e, f, 0, &n) && !diag_line(e, f, 5, &n));
    CHECK(at(e, f, 0, 1, 1, 1, 1));
    CHECK(at(e, f, 1, 1, 2, 2, 9));
    CHECK(at(e, f, 3, 1, 3, 3, 10));
    CHECK(at(e, f, 6, 1, 4, 5, 10));
    CHECK(at(e, f, 10, 1, 5, 8, 12));
    CHECK(at(e, f, 11, 1, 6, 12, 14));
    CHECK(at(e, f, 12, 1, 7, 13, 15) && at(e, f, 13, 1, 7, 13, 15));
    CHECK(at(e, f, 14, 2, 1, 1, 1));
    CHECK(at(e, f, 16, 3, 1, 1, 1));
    CHECK(at(e, f, sizeof(source) - 1, 4, 1, 1, 1));
    DiagLocation loc;
    CHECK(!diag_locate(e, f, sizeof(source), &loc) && !diag_locate(e, 0, 0, &loc));
    f = diag_add_source(e, "Broken.swift", "a\xffz", 3);
    CHECK(f && at(e, f, 2, 1, 3, 3, 3));
    f = diag_add_source(e, "Empty.swift", "", 0);
    CHECK(f && at(e, f, 0, 1, 1, 1, 1));

    enum { LINES = 4096 };
    char many[LINES * 2];
    for (int i = 0; i < LINES; ++i) memcpy(many + i * 2, "x\n", 2);
    f = diag_add_source(e, "Many.swift", many, sizeof(many));
    CHECK(f && at(e, f, sizeof(many), LINES + 1, 1, 1, 1));
    for (size_t i = 0; i < LINES; ++i) {
        size_t row = (i * 109 + 37) % LINES;
        CHECK(at(e, f, row * 2, row + 1, 1, 1, 1));
    }
    for (int i = 0; i < LINES; ++i) memcpy(many + i * 2, "\xc3\xa9", 2);
    f = diag_add_source(e, "Long.swift", many, sizeof(many));
    CHECK(at(e, f, sizeof(many) - 1, 1, LINES, sizeof(many) - 1, LINES));
    CHECK(at(e, f, 129, 1, 65, 129, 65));
    diag_destroy(e);
}

static void check_policy(void) {
    DiagOptions options = {.error_limit = 2, .warnings_as_errors = true};
    DiagEngine *e = diag_create(&options);
    CHECK(e);
    if (!e) return;
    DiagFile f = diag_add_source(e, "Policy.swift", "x", 1);
    DiagRange r = {f, 0, 1};
    CHECK(diag_suppress(e, DIAG_UNUSED_VARIABLE, true));
    CHECK(diag_report(e, DIAG_UNUSED_VARIABLE, r, NULL) == DIAG_SUPPRESSED);
    CHECK(!diag_count(e) && diag_suppress(e, DIAG_UNUSED_VARIABLE, false));
    CHECK(diag_report(e, DIAG_UNUSED_VARIABLE, r, NULL) == DIAG_RECORDED);
    const Diagnostic *d = diag_get(e, 0);
    CHECK(d && d->severity == DIAG_ERROR &&
          !strcmp(d->message, diag_descriptor(DIAG_UNUSED_VARIABLE)->message));
    CHECK(diag_report(e, DIAG_UNUSED_VARIABLE, r, NULL) == DIAG_DUPLICATE);
    CHECK(diag_report(e, DIAG_UNUSED_VARIABLE, r, "second") == DIAG_RECORDED);
    CHECK(diag_report(e, DIAG_UNUSED_VARIABLE, r, "second") == DIAG_DUPLICATE);
    CHECK(diag_report(e, DIAG_TYPE_MISMATCH, r, NULL) == DIAG_LIMIT_REACHED);
    CHECK(diag_limited_count(e) == 1 && diag_severity_count(e, DIAG_ERROR) == 2);
    CHECK(diag_severity_count(e, DIAG_WARNING) == 0 && !diag_get(e, 2));
    CHECK(diag_report(e, DIAG_PREVIOUS_DECL, r, NULL) == DIAG_RECORDED);
    Diagnostic note = {.code = DIAG_CUSTOM, .severity = DIAG_REMARK, .range = r, .message = "detail"};
    CHECK(diag_emit(e, &note) == DIAG_RECORDED);
    CHECK(diag_count(e) == 4 && diag_severity_count(e, DIAG_NOTE) == 1 &&
          diag_severity_count(e, DIAG_REMARK) == 1);
    CHECK(diag_suppress(e, DIAG_TYPE_MISMATCH, true));
    diag_clear(e);
    CHECK(!diag_count(e) && !diag_limited_count(e) && !diag_severity_count(e, DIAG_ERROR));
    CHECK(diag_report(e, DIAG_TYPE_MISMATCH, r, NULL) == DIAG_SUPPRESSED);
    CHECK(diag_report(e, DIAG_UNUSED_VARIABLE, r, NULL) == DIAG_RECORDED);
    CHECK(diag_severity_count(e, DIAG_ERROR) == 1);
    for (int i = 0; i < 300; ++i) {
        char message[32];
        snprintf(message, sizeof(message), "site %d", i);
        CHECK(diag_report(e, DIAG_PREVIOUS_DECL, r, message) == DIAG_RECORDED);
    }
    CHECK(diag_report(e, DIAG_PREVIOUS_DECL, r, "site 0") == DIAG_DUPLICATE);
    CHECK(diag_count(e) == 301);
    diag_destroy(e);

    options = (DiagOptions){.error_limit = 1};
    e = diag_create(&options);
    CHECK(e);
    if (!e) return;
    r.file = diag_add_source(e, "Limit.swift", "x", 1);
    CHECK(diag_report(e, DIAG_TYPE_MISMATCH, r, NULL) == DIAG_RECORDED);
    CHECK(diag_report(e, DIAG_UNUSED_VARIABLE, r, NULL) == DIAG_RECORDED);
    CHECK(diag_severity_count(e, DIAG_WARNING) == 1 && !diag_limited_count(e));
    diag_destroy(e);
}

static void check_edits(void) {
    DiagEngine *e = diag_create(NULL);
    CHECK(e);
    if (!e) return;
    DiagFile f = diag_add_source(e, "Edit.swift", "A\xc3\xa9 B=4!", 8);
    DiagFile g = diag_add_source(e, "Other.swift", "y", 1);
    char msg[] = "rename", name[] = "x";
    DiagFixIt fixes[] = {
        {{f, 8, 8}, "\n"}, {{f, 4, 5}, name}, {{f, 7, 8}, ""},
        {{g, 0, 1}, "z"}, {{f, 0, 0}, "let "}
    };
    Diagnostic d = {DIAG_CUSTOM, DIAG_WARNING, {f, 4, 5}, msg, fixes, 5};
    CHECK(diag_emit(e, &d) == DIAG_RECORDED);
    CHECK(diag_emit(e, &d) == DIAG_DUPLICATE);
    name[0] = 'q';
    CHECK(diag_emit(e, &d) == DIAG_RECORDED);
    msg[0] = '?';
    fixes[0].replacement = "?";
    const Diagnostic *first = diag_get(e, 0);
    CHECK(first && !strcmp(first->message, "rename") && first->fixit_count == 5);
    size_t len = 0;
    char *s = diag_apply_fixits(e, 0, f, &len);
    CHECK(s && !strcmp(s, "let A\xc3\xa9 x=4\n") && len == strlen(s));
    free(s);
    s = diag_apply_fixits(e, 0, g, NULL);
    CHECK(s && !strcmp(s, "z"));
    free(s);
    s = diag_apply_fixits(e, 1, f, NULL);
    CHECK(s && !strcmp(s, "let A\xc3\xa9 q=4\n"));
    free(s);
    CHECK(at(e, f, 4, 1, 4, 5, 4));

    d.fixit_count = 2;
    fixes[0].range = (DiagRange){f, 4, 7};
    fixes[1].range = (DiagRange){f, 3, 5};
    CHECK(diag_emit(e, &d) == DIAG_INVALID);
    fixes[1].range = (DiagRange){f, 6, 6};
    CHECK(diag_emit(e, &d) == DIAG_INVALID);
    fixes[1].range = (DiagRange){f, 4, 4};
    CHECK(diag_emit(e, &d) == DIAG_INVALID);
    fixes[1].range = (DiagRange){f, 1, 2};
    CHECK(diag_emit(e, &d) == DIAG_INVALID);
    d.fixit_count = 0;
    const DiagRange bad[] = {{f, 2, 3}, {f, 0, 2}, {f, 5, 4}, {f, 0, 9}, {0, 0, 0}};
    for (size_t i = 0; i < sizeof(bad) / sizeof(*bad); ++i)
        CHECK(diag_report(e, DIAG_CUSTOM, bad[i], "bad") == DIAG_INVALID);
    d.severity = DIAG_SEVERITY_COUNT;
    CHECK(diag_emit(e, &d) == DIAG_INVALID);
    CHECK(diag_count(e) == 2);
    diag_destroy(e);
}

static void check_rendering(const char *path) {
    DiagEngine *e = diag_create(NULL);
    CHECK(e);
    if (!e) return;
    const char source[] = "let x\r\n\tcaf\xc3\xa9 = bad()\n";
    DiagFile f = diag_add_source(e, "Case.swift", source, sizeof(source) - 1);
    DiagRange r = {f, 16, 19};
    DiagFixIt fix = {r, "good"};
    Diagnostic d = {DIAG_TYPE_MISMATCH, DIAG_ERROR, r, "replace token", &fix, 1};
    CHECK(diag_emit(e, &d) == DIAG_RECORDED);
    CHECK(at(e, f, r.start, 2, 9, 10, 12));
    size_t len = 0;
    char *s = diag_render(e, DIAG_PLAIN, &len);
    CHECK(s && strlen(s) == len && strstr(s, "Case.swift:2:9") && strstr(s, "error"));
    CHECK(s && strstr(s, "replace token") && strstr(s, "bad()") && strstr(s, "^") &&
          strstr(s, "~") && strstr(s, "good") && !strchr(s, '\033'));
    FILE *stream = tmpfile();
    CHECK(stream);
    if (stream) {
        CHECK(diag_print(e, DIAG_AUTO, stream));
        rewind(stream);
        char *buf = malloc(len + 1);
        CHECK(buf && s && fread(buf, 1, len + 1, stream) == len && !memcmp(buf, s, len));
        free(buf);
        CHECK(fclose(stream) == 0);
    }
    free(s);
    s = diag_render(e, DIAG_COLOR, NULL);
    CHECK(s && strstr(s, "\033[") && strstr(s, "replace token"));
    free(s);
    s = diag_render(e, DIAG_EDITOR, NULL);
    CHECK(s && strstr(s, "Case.swift:2:10") && !strchr(s, '\033'));
    free(s);
    CHECK(diag_report(e, DIAG_UNUSED_VARIABLE, (DiagRange){f, 4, 5},
                      "use \"x\"\\\n\t\001") == DIAG_RECORDED);
    s = diag_render(e, DIAG_JSON, &len);
    CHECK(s && len == strlen(s) && s[strspn(s, " \t\r\n")] == '[' && strchr(s, ']'));
    const char *keys[] = {"\"code\"", "\"category\"", "\"file\"", "\"line\"", "\"column\"",
                          "\"byte_column\"", "\"start\"", "\"end\"", "\"severity\"",
                          "\"message\"", "\"fixits\"", "\"replacement\""};
    for (size_t i = 0; i < sizeof(keys) / sizeof(*keys); ++i)
        CHECK(s && strstr(s, keys[i]));
    CHECK(s && strstr(s, "\\\"x\\\"") && strstr(s, "\\\\") && strstr(s, "\\n") &&
          strstr(s, "\\t") && strstr(s, "\\u0001") && !strchr(s, '\001'));
    free(s);
    if (path) {
        stream = fopen(path, "wb");
        CHECK(stream);
        if (stream) {
            CHECK(diag_print(e, DIAG_JSON, stream));
            CHECK(fclose(stream) == 0);
        }
    }
    diag_destroy(e);
}

static void check_long_snippet(void) {
    DiagEngine *e = diag_create(NULL);
    CHECK(e);
    if (!e) return;
    char line[8192];
    memset(line, 'x', sizeof(line));
    memcpy(line + 3997, "\xe7\x95\x8c" "bad", 6);
    DiagFile f = diag_add_source(e, "Long.swift", line, sizeof(line));
    CHECK(f && diag_report(e, DIAG_CUSTOM, (DiagRange){f, 4000, 4003}, "invalid") == DIAG_RECORDED);
    size_t n;
    char *s = diag_render(e, DIAG_PLAIN, &n);
    CHECK(s && n < 512 && strstr(s, "...") && strstr(s, "\xe7\x95\x8c" "bad"));
    const char *caret = s ? strstr(s, "^~~") : NULL;
    const char *row = s ? strchr(s, '\n') : NULL;
    const char *marker = row ? strchr(row + 1, '\n') : NULL;
    CHECK(caret && marker && caret - marker == 64);
    free(s);
    diag_destroy(e);
}

int main(int argc, char **argv) {
    if (argc > 2) {
        fprintf(stderr, "usage: %s [output.json]\n", argv[0]);
        return 2;
    }
    check_registry();
    check_sources();
    check_policy();
    check_edits();
    check_long_snippet();
    check_rendering(argc == 2 ? argv[1] : NULL);
    printf("%u checks, %u failures\n", checks, failures);
    return failures ? 1 : 0;
}
