/* Link with compiler/diagnostics.c. */
#define _DARWIN_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#include "../compiler/diagnostics.h"

#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define CHECK(c) do { if (!(c)) { \
    fprintf(stderr, "diagnostics test line %d: %s\n", __LINE__, #c); \
    exit(1); \
} } while (0)

/* To check suppressed paths, compile only diagnostics.c with the three
 * allocator names remapped to these hooks, and this test with DIAG_TEST_ALLOC. */
#if defined(DIAG_TEST_ALLOC)
static size_t alloc_calls;
static size_t fail_at;

void *diag_test_malloc(size_t size) {
    return ++alloc_calls == fail_at ? NULL : malloc(size);
}

void *diag_test_calloc(size_t n, size_t size) {
    return ++alloc_calls == fail_at ? NULL : calloc(n, size);
}

void *diag_test_realloc(void *ptr, size_t size) {
    return ++alloc_calls == fail_at ? NULL : realloc(ptr, size);
}
#endif

static void check_policy(void) {
    DiagOptions options = {.warnings_as_errors = true, .suppress_warnings = true};
    CHECK(!diag_create(&options));
    options.warnings_as_errors = false;
    DiagEngine *e = diag_create(&options);
    CHECK(e && !diag_apply_flag(e, "-unknown") && !diag_apply_flag(e, NULL));
    const char source[] = "let value = 0\n";
    DiagFile file = diag_add_source(e, "Warnings.swift", source, sizeof(source) - 1);
    CHECK(file && !diag_apply_flag(e, "-warnings-as-errors"));
    DiagRange r = {file, 4, 9};
    DiagFixIt fix = {r, "_"};
    Diagnostic d = {DIAG_UNUSED_VARIABLE, DIAG_WARNING, r, NULL, &fix, 1};
    DiagSpan span = {{file, 0, 3}, "binding"};
    size_t index = 0;
    CHECK(!diag_would_emit(e, DIAG_UNUSED_VARIABLE, DIAG_WARNING));
    CHECK(diag_would_emit(e, DIAG_CUSTOM, DIAG_ERROR));
    CHECK(!diag_would_emit(e, DIAG_CODE_COUNT, DIAG_WARNING));
    CHECK(!diag_would_emit(e, DIAG_CUSTOM, DIAG_SEVERITY_COUNT));
#if defined(DIAG_TEST_ALLOC)
    size_t baseline = alloc_calls;
#endif
    for (unsigned i = 0; i < 10000; i++) {
        CHECK(diag_push(e, &d, &span, 1, SIZE_MAX, &index) == DIAG_SUPPRESSED && index == SIZE_MAX);
        CHECK(diag_reportf(e, DIAG_UNUSED_VARIABLE, r, "%4096u", i) == DIAG_SUPPRESSED);
    }
    CHECK(!diag_count(e) && !diag_limited_count(e));
    CHECK(diag_suppress(e, DIAG_EXPECTED_TOKEN, true));
    CHECK(diag_reportf(e, DIAG_EXPECTED_TOKEN, r, "%4096d", 1) == DIAG_SUPPRESSED);
#if defined(DIAG_TEST_ALLOC)
    CHECK(alloc_calls == baseline);
#endif
    CHECK(diag_set_warning_flags(e, false, false));
    CHECK(diag_apply_flag(e, "-warnings-as-errors"));
    CHECK(!diag_apply_flag(e, "-suppress-warnings"));
    CHECK(!diag_set_warning_flags(e, true, true));
    CHECK(diag_push(e, &d, &span, 1, SIZE_MAX, &index) == DIAG_RECORDED && !index);
    CHECK(diag_get(e, 0)->severity == DIAG_ERROR && d.severity == DIAG_WARNING);
    CHECK(diag_apply_flag(e, "-no-warnings-as-errors"));
    CHECK(diag_emit_spans(e, &d, &span, 1) == DIAG_RECORDED);
    CHECK(diag_get(e, 1)->severity == DIAG_WARNING);
    CHECK(diag_apply_flag(e, "-suppress-warnings"));
    CHECK(diag_emit(e, &d) == DIAG_SUPPRESSED);
    CHECK(diag_report(e, DIAG_SPECIALIZATION, r, NULL) == DIAG_RECORDED);
    CHECK(diag_reportf(e, DIAG_INVALID_LAYOUT, r, "%s %d", "field", 17) == DIAG_RECORDED);
    CHECK(!strcmp(diag_get(e, 3)->message, "field 17"));
    CHECK(diag_reportf(e, DIAG_CUSTOM, r, "%04096u", 77u) == DIAG_RECORDED);
    CHECK(strlen(diag_get(e, 4)->message) == 4096);
    CHECK(diag_reportf(e, DIAG_CUSTOM, r, "%04096u", 77u) == DIAG_DUPLICATE);
    CHECK(diag_reportf(e, DIAG_CUSTOM, r, NULL) == DIAG_INVALID);
    diag_clear(e);
    CHECK(!diag_count(e) && !diag_would_emit(e, DIAG_UNUSED_VARIABLE, DIAG_WARNING));
    CHECK(diag_report(e, DIAG_EXPECTED_TOKEN, r, NULL) == DIAG_SUPPRESSED);
    diag_destroy(e);
}

static void check_permutations(void) {
    enum { N = 4096 };
    DiagEngine *e = diag_create(NULL);
    char *text = malloc(N);
    DiagFixIt *edits = malloc(N * sizeof(*edits));
    DiagSpan *spans = malloc(N * sizeof(*spans));
    CHECK(e && text && edits && spans);
    memset(text, 'x', N);
    DiagFile f = diag_add_source(e, "Many.swift", text, N);
    CHECK(f);
    for (size_t i = 0; i < N; i++) {
        DiagRange r = {f, i, i + 1};
        edits[i] = (DiagFixIt){r, "!"};
        /* Duplicate labels with equal ranges retain their multiplicity. */
        spans[i] = (DiagSpan){{f, i / 2, i / 2 + 1}, "match"};
    }
    Diagnostic d = {DIAG_CUSTOM, DIAG_ERROR, {f, 0, N}, "many", edits, N};
    CHECK(diag_emit_spans(e, &d, spans, N) == DIAG_RECORDED);
    size_t n, m;
    unsigned char *canonical = diag_serialize(e, &n);
    CHECK(canonical && n > N);
    for (size_t i = 0; i < N; i++) {
        size_t j = (i * 113 + 59) % N;
        DiagFixIt edit = edits[j];
        edits[j] = edits[i];
        edits[i] = edit;
        DiagSpan span = spans[j];
        spans[j] = spans[i];
        spans[i] = span;
    }
#if defined(DIAG_TEST_ALLOC)
    size_t baseline = alloc_calls;
#endif
    CHECK(diag_emit_spans(e, &d, spans, N) == DIAG_DUPLICATE);
#if defined(DIAG_TEST_ALLOC)
    CHECK(baseline == alloc_calls);
#endif
    diag_clear(e);
    CHECK(diag_emit_spans(e, &d, spans, N) == DIAG_RECORDED);
    unsigned char *permuted = diag_serialize(e, &m);
    CHECK(permuted && n == m && !memcmp(canonical, permuted, n));
    free(permuted);
    free(canonical);
    free(spans);
    free(edits);
    free(text);
    diag_destroy(e);
}

static void check_records(void) {
    DiagOptions opts = {.error_limit = 2};
    DiagEngine *e = diag_create(&opts);
    CHECK(e);
    DiagFile a = diag_add_source(e, "A.swift", "a + b\n", 6);
    DiagFile b = diag_add_source(e, "B.swift", "\xcf\x80\n", 3);
    CHECK(a && b);
    char label[] = "left", replacement[] = "value";
    DiagRange r = {a, 2, 3};
    DiagFixIt edits[] = {{{a, 4, 5}, "rhs"}, {{a, 0, 1}, replacement}};
    DiagSpan spans[] = {{{b, 0, 2}, NULL}, {{a, 4, 5}, "right"}, {{a, 0, 1}, label}};
    Diagnostic d = {DIAG_TYPE_MISMATCH, DIAG_ERROR, r, "mismatch", edits, 2};
    size_t idx = SIZE_MAX, count = 0;
    CHECK(diag_push(e, &d, spans, 3, SIZE_MAX, &idx) == DIAG_RECORDED && idx == 0);
    CHECK(spans[0].range.file == b && edits[0].range.start == 4);
    const DiagSpan *stored = diag_spans(e, 0, &count);
    CHECK(count == 3 && stored && stored[0].range.start == 0 && stored[2].range.file == b);
    CHECK(!stored[2].label && diag_parent(e, 0) == SIZE_MAX);
    size_t bytes;
    char *fixed = diag_apply_fixits(e, 0, a, &bytes);
    CHECK(fixed && bytes == 12 && !strcmp(fixed, "value + rhs\n"));
    free(fixed);
    DiagFixIt reversed[] = {edits[1], edits[0]};
    DiagSpan permuted[] = {spans[1], spans[0], spans[2]};
    d.fixits = reversed;
#if defined(DIAG_TEST_ALLOC)
    size_t baseline = alloc_calls;
#endif
    CHECK(diag_push(e, &d, permuted, 3, SIZE_MAX, &idx) == DIAG_DUPLICATE && idx == 0);
#if defined(DIAG_TEST_ALLOC)
    CHECK(baseline == alloc_calls);
#endif
    label[0] = 'L';
    CHECK(!strcmp(stored[0].label, "left"));
    CHECK(diag_push(e, &d, permuted, 3, SIZE_MAX, &idx) == DIAG_RECORDED && idx == 1);
    replacement[0] = 'V';
    CHECK(!strcmp(diag_get(e, 0)->fixits[0].replacement, "value"));
    CHECK(!diag_would_emit(e, DIAG_TYPE_MISMATCH, DIAG_ERROR));
    CHECK(diag_push(e, &d, permuted, 3, SIZE_MAX, &idx) == DIAG_LIMIT_REACHED && idx == SIZE_MAX);
    CHECK(diag_limited_count(e) == 1 && diag_count(e) == 2);
    CHECK(diag_emit_spans(e, diag_get(e, 0), diag_spans(e, 0, NULL), 3) == DIAG_DUPLICATE);
    CHECK(diag_limited_count(e) == 1);
#if defined(DIAG_TEST_ALLOC)
    baseline = alloc_calls;
#endif
    CHECK(diag_reportf(e, DIAG_CUSTOM, r, "%04096u", 7u) == DIAG_LIMIT_REACHED);
    CHECK(diag_limited_count(e) == 2);
#if defined(DIAG_TEST_ALLOC)
    CHECK(alloc_calls == baseline);
#endif

    Diagnostic note = {DIAG_PREVIOUS_DECL, DIAG_NOTE, {b, 0, 2}, NULL, NULL, 0};
    CHECK(diag_emit_note(e, 0, &note) == DIAG_RECORDED);
    CHECK(diag_emit_note(e, 0, &note) == DIAG_DUPLICATE);
    CHECK(diag_emit_note(e, 1, &note) == DIAG_RECORDED);
    CHECK(diag_emit_note(e, 0, &d) == DIAG_INVALID);
    CHECK(diag_emit_note(e, 2, &note) == DIAG_INVALID);
    CHECK(diag_emit_note(e, SIZE_MAX, &note) == DIAG_INVALID);
    CHECK(diag_emit_note(e, 99, &note) == DIAG_INVALID);
    CHECK(diag_parent(e, 2) == 0 && diag_parent(e, 3) == 1);
    CHECK(diag_first_note(e, 0) == 2 && diag_first_note(e, 1) == 3);
    CHECK(diag_next_note(e, 2) == SIZE_MAX && diag_next_note(e, 3) == SIZE_MAX);
    CHECK(diag_next_note(e, SIZE_MAX) == SIZE_MAX && !diag_spans(e, SIZE_MAX, &count) && !count);
    CHECK(diag_emit_spans(e, &note, NULL, 1) == DIAG_INVALID);
    CHECK(diag_emit_spans(e, &note, spans, SIZE_MAX) == DIAG_INVALID);
    spans[0].range.start = 1;
    CHECK(diag_emit_spans(e, &note, spans, 1) == DIAG_INVALID);
    char text[48];
    for (size_t i = 0; i < 4096; ++i) {
        snprintf(text, sizeof(text), "note%zu", i);
        note.message = text;
        CHECK(diag_emit_note(e, i % 2, &note) == DIAG_RECORDED);
    }
    for (size_t parent = 0; parent < 2; ++parent) {
        size_t n = 0;
        for (size_t id = diag_first_note(e, parent); id != SIZE_MAX; id = diag_next_note(e, id)) {
            CHECK(id == 2 + parent + 2 * n++ && diag_parent(e, id) == parent);
        }
        CHECK(n == 2049);
    }
    CHECK(diag_emit_note(e, 1, &note) == DIAG_DUPLICATE);
    CHECK(diag_count(e) == 4100 && diag_severity_count(e, DIAG_NOTE) == 4098);
    CHECK(diag_emit_spans(e, diag_get(e, 0), diag_spans(e, 0, NULL), 3) == DIAG_DUPLICATE);
    diag_clear(e);
    CHECK(!diag_count(e) && diag_first_note(e, 0) == SIZE_MAX);
    CHECK(diag_push(e, &d, permuted, 3, SIZE_MAX, &idx) == DIAG_RECORDED && idx == 0);
    CHECK(diag_first_note(e, 0) == SIZE_MAX && !diag_limited_count(e));
    diag_destroy(e);
}

#if defined(DIAG_TEST_ALLOC)
static void check_allocation_failures(void) {
    /* A failed growth must not publish a partially copied record, occupy
     * its deduplication slot, or link a child to a nonexistent record. */
    for (size_t fail = 1; fail <= 3; fail++) {
        DiagEngine *e = diag_create(NULL);
        CHECK(e);
        DiagFile f = diag_add_source(e, "Grow.swift", "text", 4);
        CHECK(f);
        DiagRange r = {f, 0, 4};
        for (unsigned i = 0; i < 8; i++)
            CHECK(diag_reportf(e, DIAG_CUSTOM, r, "item %u", i) == DIAG_RECORDED);
        DiagSpan span = {r, "text"};
        DiagFixIt fix = {r, "new"};
        Diagnostic note = {DIAG_PREVIOUS_DECL, DIAG_NOTE, r, NULL, &fix, 1};
        size_t idx = 0;
        fail_at = alloc_calls + fail;
        CHECK(diag_push(e, &note, &span, 1, 0, &idx) == DIAG_NO_MEMORY);
        fail_at = 0;
        CHECK(idx == SIZE_MAX && diag_count(e) == 8 && diag_first_note(e, 0) == SIZE_MAX);
        CHECK(diag_push(e, &note, &span, 1, 0, &idx) == DIAG_RECORDED);
        CHECK(idx == 8 && diag_first_note(e, 0) == 8 && diag_parent(e, idx) == 0);
        CHECK(diag_reportf(e, DIAG_CUSTOM, r, "item %u", 7u) == DIAG_DUPLICATE);

        /* Fail each writer allocation in turn, including file table growth. */
        size_t before = alloc_calls, n;
        unsigned char *reference = diag_serialize(e, &n);
        size_t allocations = alloc_calls - before;
        CHECK(reference && n && allocations);
        for (size_t j = 1; j <= allocations; ++j) {
            size_t length = SIZE_MAX;
            fail_at = alloc_calls + j;
            CHECK(!diag_serialize(e, &length) && length == 0);
            fail_at = 0;
        }
        size_t length = 0;
        unsigned char *retry = diag_serialize(e, &length);
        CHECK(retry && n == length && !memcmp(reference, retry, n));
        free(retry);
        free(reference);
        diag_destroy(e);
    }
}
#endif

static void check_serialized(void);
static void check_rendering(void);

int main(void) {
    check_policy();
    check_records();
    check_permutations();
#if defined(DIAG_TEST_ALLOC)
    check_allocation_failures();
#endif
    check_rendering();
    check_serialized();
    return 0;
}

/* Serialized diagnostic reader checks. */
#include <dlfcn.h>
#include <fcntl.h>
#include <sys/wait.h>

/* Only the opt-in interoperability check needs a toolchain reader. The
 * three small value types below are passed by value across its C ABI. */
typedef struct { const void *data; unsigned flags; } DiaString;
typedef struct { const void *data[2]; unsigned offset; } DiaPoint;
typedef struct { const void *data[2]; unsigned start, end; } DiaSpan;

#define DIA_API(X) \
    X(void *, loadDiagnostics, (const char *, unsigned *, DiaString *)) \
    X(void, disposeDiagnosticSet, (void *)) \
    X(unsigned, getNumDiagnosticsInSet, (void *)) \
    X(void *, getDiagnosticInSet, (void *, unsigned)) \
    X(void, disposeDiagnostic, (void *)) \
    X(void *, getChildDiagnostics, (void *)) \
    X(unsigned, getDiagnosticSeverity, (void *)) \
    X(DiaString, getDiagnosticSpelling, (void *)) \
    X(DiaPoint, getDiagnosticLocation, (void *)) \
    X(void, getSpellingLocation, (DiaPoint, void **, unsigned *, unsigned *, unsigned *)) \
    X(DiaString, getFileName, (void *)) \
    X(unsigned, getDiagnosticNumRanges, (void *)) \
    X(DiaSpan, getDiagnosticRange, (void *, unsigned)) \
    X(DiaPoint, getRangeStart, (DiaSpan)) \
    X(DiaPoint, getRangeEnd, (DiaSpan)) \
    X(unsigned, getDiagnosticNumFixIts, (void *)) \
    X(DiaString, getDiagnosticFixIt, (void *, unsigned, DiaSpan *)) \
    X(const char *, getCString, (DiaString)) \
    X(void, disposeString, (DiaString))

#define DIA_FIELD(result, name, args) result (*name) args;
static struct { DIA_API(DIA_FIELD) } dia;
#undef DIA_FIELD

static const char dia_source[] =
    "func update() {\n"
    "    let count = 0\n"
    "    count = 1\n"
    "    let value: Int = /*\xc3\xa9*/ \"bad\"\n"
    "}\n";

typedef struct {
    unsigned line, column, offset, width;
    const char *message;
} DiaExpected;
static const DiaExpected dia_cases[] = {
    {3, 5, 38, 5, "cannot assign to value: 'count' is a 'let' constant"},
    {4, 29, 76, 5, "cannot convert value of type 'String' to specified type 'Int'"},
    {2, 5, 20, 0, "change 'let' to 'var' to make it mutable"}
};

static void dia_text(DiaString s, const char *expected) {
    const char *text = dia.getCString(s);
    CHECK(text && !strcmp(text, expected));
    dia.disposeString(s);
}

static void dia_location(DiaPoint point, const char *path, unsigned row, unsigned column,
                         unsigned byte) {
    unsigned line, col, offset;
    void *file = NULL;
    dia.getSpellingLocation(point, &file, &line, &col, &offset);
    CHECK(file && line == row && col == column && offset == byte);
    dia_text(dia.getFileName(file), path);
}

static void dia_point(DiaPoint point, const DiaExpected *p, unsigned delta) {
    dia_location(point, "Input.swift", p->line, p->column + delta, p->offset + delta);
}

static void *dia_open(const char *path, unsigned count) {
    unsigned error = 0;
    DiaString why = {0};
    void *set = dia.loadDiagnostics(path, &error, &why);
    if (!set) {
        const char *reason = dia.getCString(why);
        fprintf(stderr, "failed to read %s (%u) %s\n", path, error, reason ? reason : "");
    }
    dia.disposeString(why);
    CHECK(set && !error && dia.getNumDiagnosticsInSet(set) == count);
    return set;
}

/* Decode the same expected tree independently from each producer. */
static void dia_read(const char *path) {
    void *set = dia_open(path, 2);
    void *items[] = {dia.getDiagnosticInSet(set, 0), dia.getDiagnosticInSet(set, 1), NULL};
    for (size_t i = 0; i < 3; ++i) {
        void *item = items[i];
        const DiaExpected *p = &dia_cases[i];
        bool note = i == 2;
        CHECK(item && dia.getDiagnosticSeverity(item) == (note ? 1u : 3u));
        dia_text(dia.getDiagnosticSpelling(item), p->message);
        dia_point(dia.getDiagnosticLocation(item), p, 0);
        void *children = dia.getChildDiagnostics(item);
        CHECK((children ? dia.getNumDiagnosticsInSet(children) : 0) == (i == 0));
        if (!i) items[2] = dia.getDiagnosticInSet(children, 0);
        CHECK(dia.getDiagnosticNumRanges(item) == !note);
        CHECK(dia.getDiagnosticNumFixIts(item) == note);
        DiaSpan range;
        if (note) dia_text(dia.getDiagnosticFixIt(item, 0, &range), "var");
        else range = dia.getDiagnosticRange(item, 0);
        dia_point(dia.getRangeStart(range), p, 0);
        dia_point(dia.getRangeEnd(range), p, note ? 3 : p->width);
    }
    for (size_t i = 3; i; --i) dia.disposeDiagnostic(items[i - 1]);
    dia.disposeDiagnosticSet(set);
}

static void dia_cross_file(DiagEngine *engine, DiagFile file) {
    diag_clear(engine);
    const char decl[] = "let count = 0\n";
    DiagFile other = diag_add_source(engine, "Other.swift", decl, sizeof(decl) - 1);
    CHECK(other);
    DiagSpan span = {{other, 4, 9}, "declared here"};
    DiagFixIt edit = {{other, 0, 3}, "var"};
    Diagnostic d = {DIAG_CUSTOM, DIAG_WARNING, {file, 38, 43}, "immutable binding", &edit, 1};
    CHECK(diag_emit_spans(engine, &d, &span, 1) == DIAG_RECORDED);
    CHECK(diag_write_dia(engine, "Cross.dia"));

    void *set = dia_open("Cross.dia", 1);
    void *item = dia.getDiagnosticInSet(set, 0);
    CHECK(item && dia.getDiagnosticSeverity(item) == 2 && dia.getDiagnosticNumRanges(item) == 2);
    dia_point(dia.getDiagnosticLocation(item), &dia_cases[0], 0);
    DiaSpan range = dia.getDiagnosticRange(item, 1);
    dia_location(dia.getRangeStart(range), "Other.swift", 1, 5, 4);
    dia_location(dia.getRangeEnd(range), "Other.swift", 1, 10, 9);
    CHECK(dia.getDiagnosticNumFixIts(item) == 1);
    dia_text(dia.getDiagnosticFixIt(item, 0, &range), "var");
    dia_location(dia.getRangeStart(range), "Other.swift", 1, 1, 0);
    dia_location(dia.getRangeEnd(range), "Other.swift", 1, 4, 3);
    dia.disposeDiagnostic(item);
    dia.disposeDiagnosticSet(set);
    diag_clear(engine);
    CHECK(diag_write_dia(engine, "Cross.dia"));
    dia.disposeDiagnosticSet(dia_open("Cross.dia", 0));
    CHECK(!unlink("Cross.dia"));
}

static void dia_compare(const char *library, DiagEngine *engine, DiagFile file) {
    void *handle = dlopen(library, RTLD_NOW | RTLD_LOCAL);
    if (!handle) fprintf(stderr, "reader unavailable (%s)\n", dlerror());
    CHECK(handle);
#define DIA_LOAD(result, name, args) do { \
    void *sym = dlsym(handle, "clang_" #name); \
    CHECK(sym); \
    memcpy(&dia.name, &sym, sizeof(sym)); \
} while (0);
    DIA_API(DIA_LOAD)
#undef DIA_LOAD
#undef DIA_API
    FILE *src = fopen("Input.swift", "wb");
    CHECK(src && fputs(dia_source, src) >= 0 && !fclose(src));
    int status = system("timeout 5 xcrun swiftc -typecheck -Xfrontend -serialize-diagnostics-path "
                        "-Xfrontend Swift.dia Input.swift >/dev/null 2>&1");
    CHECK(status != -1 && WIFEXITED(status) && WEXITSTATUS(status) == 1);
    dia_read("Swift.dia");
    dia_read("Native.dia");
    FILE *expected = fopen("Swift.dia", "rb");
    FILE *actual = fopen("Native.dia", "rb");
    CHECK(expected && actual);
    int byte;
    do {
        byte = fgetc(expected);
        CHECK(byte == fgetc(actual));
    } while (byte != EOF);
    CHECK(!ferror(expected) && !ferror(actual) && !fclose(expected) && !fclose(actual));
    dia_cross_file(engine, file);
    CHECK(!dlclose(handle));
    CHECK(!unlink("Input.swift") && !unlink("Swift.dia"));
}

static void check_serialized(void) {
    size_t empty_length = SIZE_MAX;
    CHECK(!diag_serialize(NULL, &empty_length) && !empty_length);
    DiagEngine *engine = diag_create(NULL);
    CHECK(!diag_write_dia(engine, NULL) && !diag_write_dia(engine, "  "));
    CHECK(engine);
    DiagFile file = diag_add_source(engine, "Input.swift", dia_source, sizeof(dia_source) - 1);
    CHECK(file);
    DiagFixIt fix = {{file, 20, 23}, "var"};
    for (size_t i = 0; i < 3; ++i) {
        const DiaExpected *p = &dia_cases[i];
        bool note = i == 2;
        Diagnostic d = {DIAG_CUSTOM, note ? DIAG_NOTE : DIAG_ERROR,
                        {file, p->offset, p->offset + p->width}, p->message,
                        note ? &fix : NULL, note ? 1u : 0u};
        CHECK((note ? diag_emit_note(engine, 0, &d) : diag_emit(engine, &d)) == DIAG_RECORDED);
    }
    size_t n, m = 1;
    CHECK(!diag_serialize(NULL, &m) && !m);
    unsigned char *a = diag_serialize(engine, &n);
    unsigned char *b = diag_serialize(engine, &m);
    CHECK(a && b && n > 4 && !(n % 4) && !memcmp(a, "DIAG", 4));
    CHECK(n == m && !memcmp(a, b, n));

    char dir[] = "/tmp/diag-reader.XXXXXXXX";
    int cwd = open(".", O_RDONLY);
    CHECK(cwd >= 0 && mkdtemp(dir) && !chdir(dir));
    CHECK(!diag_write_dia(engine, "") && !diag_write_dia(engine, "."));
    CHECK(diag_write_dia(engine, "Native.dia"));
    FILE *disk = fopen("Native.dia", "rb");
    CHECK(disk && fread(b, 1, n, disk) == n && !memcmp(a, b, n));
    CHECK(fgetc(disk) == EOF && !ferror(disk) && !fclose(disk));
    free(a);
    free(b);

    const char *library = getenv("DIAG_LIBCLANG");
    if (library && *library) dia_compare(library, engine, file);
    diag_destroy(engine);
    CHECK(!unlink("Native.dia") && !fchdir(cwd) && !close(cwd) && !rmdir(dir));
}

/* Rendering checks. */
static void check_rendering(void) {
    DiagEngine *e = diag_create(NULL);
    CHECK(e);
    /* Vary the padding so every byte of a joined emoji, presentation selector,
     * combining sequence, wide character and flag crosses a sparse checkpoint. */
    static const char glyphs[] =
        "\U0001f469\U0001f3fe\u200d\U0001f4bb\u2764\ufe0fe\u0301\u754c\U0001f1eb\U0001f1f7";
    char buf[1024];
    for (size_t pad = 128 - sizeof(glyphs); pad < 132; pad++) {
        memset(buf, 'a', pad);
        memcpy(buf + pad, glyphs, sizeof(glyphs) - 1);
        size_t x = pad + sizeof(glyphs) - 1;
        buf[x] = 'x';
        DiagFile file = diag_add_source(e, "Unicode.swift", buf, x + 1);
        DiagLocation loc;
        CHECK(file && diag_locate(e, file, x, &loc));
        CHECK(loc.display_column == pad + 10 && loc.column == pad + 12 && loc.byte_column == x + 1);
        CHECK(diag_report(e, DIAG_CUSTOM, (DiagRange){file, x, x + 1}, "test") == DIAG_RECORDED);
        char *s = diag_render(e, DIAG_PLAIN, NULL);
        CHECK(s && strstr(s, glyphs));
        const char *row = strchr(s, '\n');
        CHECK(row && (row = strchr(row + 1, '\n')) && strchr(row, '^'));
        CHECK(strchr(row, '^') - row == (pad + 9 > 120 ? 64 : (ptrdiff_t)pad + 10));
        free(s);
        diag_clear(e);
    }

    /* The clip boundary falls between the first pictograph and its modifier. */
    int n = snprintf(buf, sizeof(buf), "%070d\U0001f469\U0001f3fe\u200d\U0001f4bb%060dx", 0, 0);
    CHECK(n > 0 && (size_t)n < sizeof(buf));
    DiagFile clipped_file = diag_add_source(e, "Edge.swift", buf, (size_t)n);
    DiagRange edge = {clipped_file, (size_t)n - 1, (size_t)n};
    CHECK(diag_report(e, DIAG_CUSTOM, edge, "edge") == DIAG_RECORDED);
    char *message = diag_render(e, DIAG_PLAIN, NULL);
    CHECK(message && strstr(message, "\n...0000") && !strstr(message, "\U0001f3fe"));
    free(message);
    diag_clear(e);

    n = snprintf(buf, sizeof(buf), "let v = value\r\n\t%s x += y\n", glyphs);
    CHECK(n > 0 && (size_t)n < sizeof(buf));
    size_t x = (size_t)n - 7, y = x + 5;
    DiagFile f = diag_add_source(e, "Original.swift", buf, (size_t)n);
    DiagFile g = diag_add_source(e, "Other.swift", "abc\nd\ne\nf\ng\nlast", 16);
    CHECK(f && g);
    DiagSpan spans[] = {
        {{f, y, y + 1}, "right"}, {{g, 0, 16}, "see \"this\"\t\n\033"},
        {{f, x - 1, y + 1}, "expression"}, {{f, 8, 15}, "value"}
    };
    DiagFixIt fixes[] = {{{f, x, x + 1}, "z"}, {{g, 0, 0}, "a\n"}, {{f, y, y + 1}, ""}};
    Diagnostic d = {DIAG_TYPE_MISMATCH, DIAG_ERROR, {f, x, x + 1}, "first", fixes, 3};
    CHECK(diag_emit_spans(e, &d, spans, 4) == DIAG_RECORDED);
    CHECK(diag_report(e, DIAG_CUSTOM, (DiagRange){f, x, y + 1}, "second") == DIAG_RECORDED);
    Diagnostic note = {DIAG_PREVIOUS_DECL, DIAG_NOTE, {g, 4, 8}, "child", NULL, 0};
    CHECK(diag_emit_note(e, 0, &note) == DIAG_RECORDED);
    char *s = diag_render(e, DIAG_PLAIN, NULL);
    CHECK(s && !strchr(s, '\033') && strstr(s, "~ right") && strstr(s, "~~~~~~~ expression"));
    CHECK(strstr(s, "Original.swift:2:14: error: first") && strstr(s, "  |               ^"));
    CHECK(strstr(s, "child") && strstr(s, "second") && strstr(s, "child") < strstr(s, "second"));
    CHECK(strstr(s, "--> Other.swift:1:1") && strstr(s, "6 | last") && strstr(s, "  | ..."));
    CHECK(strstr(s, "2 | d") && strstr(s, "3 | e") && !strstr(s, "4 | f"));
    CHECK(strstr(s, "replace with \"z\"") && strstr(s, "insert \"a\\n\"") && strstr(s, "remove"));
    CHECK(strstr(s, "see \"this\"\\t\\n\\u001b"));
    free(s);
    s = diag_render(e, DIAG_COLOR, NULL);
    CHECK(s && strstr(s, "\033[1;31merror") && strstr(s, "\033[1;32m^") && strstr(s, "\033[1;36m"));
    free(s);
    s = diag_render(e, DIAG_EDITOR, NULL);
    CHECK(s && !strchr(s, '\033') && strstr(s, "fix-it:\"Original.swift\":{") && strstr(s, "note: right"));
    free(s);
    s = diag_render(e, DIAG_JSON, NULL);
    CHECK(s && strstr(s, "\"display_column\":15,") && strstr(s, "\"spans\":[{"));
    CHECK(strstr(s, "\"label\":\"expression\"") && strstr(s, "\"end_line\":6,"));
    CHECK(strstr(s, "\"notes\":[2]") && strstr(s, "\"parent\":0"));
    free(s);
    diag_clear(e);

    memset(buf, 'a', sizeof(buf));
    f = diag_add_source(e, "Long.swift", buf, sizeof(buf));
    DiagSpan far = {{f, 949, 952}, "distant"};
    Diagnostic clipped = {DIAG_CUSTOM, DIAG_ERROR, {f, 10, 12}, "clipped", NULL, 0};
    CHECK(diag_emit_spans(e, &clipped, &far, 1) == DIAG_RECORDED);
    size_t len;
    s = diag_render(e, DIAG_PLAIN, &len);
    CHECK(s && len < sizeof(buf) && strstr(s, "^~") && strstr(s, "...") && strstr(s, "~~~ distant"));
    free(s);
    diag_destroy(e);
}
