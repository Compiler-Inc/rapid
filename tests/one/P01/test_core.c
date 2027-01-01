/* one.c: growing lists, texts, refusals, capabilities, and the context that tests use. */
#include "check.h"

#include "one.h"

static void lists(OneCx *cx) {
    ONE_VEC(uint32_t) v = {0};
    for (uint32_t i = 0; i < 100000; i++) *ONE_PUSH(cx->arena, &v) = i;
    bool same = v.count == 100000 && v.cap >= v.count;
    for (uint32_t i = 0; i < v.count; i++) same = same && v.items[i] == i;
    CHECK(same);

    typedef struct Wide { max_align_t a; char more[40]; } Wide;
    ONE_VEC(Wide) wide = {0};
    (void)arena_alloc(cx->arena, 1, 1);
    ONE_PUSH(cx->arena, &wide)->more[0] = 1;
    CHECK((uintptr_t)wide.items % _Alignof(Wide) == 0);
    CHECK(wide.items[0].more[39] == 0);
}

static void memory(OneCx *cx) {
    bool aligned = true;
    for (uint32_t i = 0; i < 400; i++) {
        size_t align = (size_t)1 << i % 9;
        aligned = aligned && (uintptr_t)arena_alloc(cx->arena, 1 + i % 13, align) % align == 0;
    }
    CHECK(aligned);
    Arena fresh;
    arena_init(&fresh, 0);
    CHECK((uintptr_t)arena_alloc(&fresh, 1u << 20, 256) % 256 == 0);
    CHECK(arena_alloc(&fresh, SIZE_MAX - 8, 16) == NULL);
    CHECK(arena_alloc(&fresh, 16, 16) != NULL);
    arena_free(&fresh);
}

static void texts(OneCx *cx) {
    CHECK_STR(one_printf(cx->arena, "%s.%u", "box", 7u), "box.7");
    CHECK_STR(one_printf(cx->arena, "%s", ""), "");
    OneText t = {.arena = cx->arena};
    for (int i = 0; i < 2000; i++) one_text(&t, "%d,", i % 10);
    CHECK(t.count == 4000 && t.items[4000] == '\0' && t.items[3998] == '9');
    one_text_sv(&t, sv_from_cstr("end"));
    CHECK_STR(t.items + 4000, "end");
    OneText wide = {.arena = cx->arena};
    one_text(&wide, "%1000d", 5);                  /* longer than what a new text has room for */
    CHECK(wide.count == 1000 && wide.items[999] == '5');
    OneText none = {.arena = cx->arena};
    one_text_sv(&none, sv_empty());
    CHECK_STR(none.items, "");
}

static void refusals(OneCx *cx) {
    uint32_t mark = one_mark(cx);
    SrcLoc loc = {.line = 3, .col = 9};
    cx->symbol = "$s1M1fyyF";
    CHECK(!one_refuse(cx, ONE_LOWER, ONE_WHY_UNSUPPORTED, ONE_CAP_BASE, loc, "no %s here", "loop"));
    cx->symbol = NULL;
    CHECK(!one_clean_since(cx, mark) && one_mark(cx) == mark + 1);
    const OneRefusal *r = &cx->refusals.items[mark];
    CHECK_STR(r->text, "no loop here");
    CHECK_STR(r->symbol, "$s1M1fyyF");
    CHECK(r->stage == ONE_LOWER && r->why == ONE_WHY_UNSUPPORTED && r->loc.line == 3 && r->loc.col == 9);
    CHECK(strstr(r->place, "test_core.c:") != NULL);

    CHECK(!one_todo(cx, ONE_EMIT, ONE_CAP_CLOSURES, loc, "em_op_x"));
    r = &cx->refusals.items[mark + 1];
    CHECK(r->why == ONE_WHY_TODO && r->cap == ONE_CAP_CLOSURES);
    CHECK_STR(r->text, "em_op_x is not written yet");
}

static void capabilities(OneCx *cx) {
    uint32_t mark = one_mark(cx);
    CHECK(!cx->cap_used[ONE_CAP_KEYPATHS]);
    CHECK(one_use(cx, ONE_LOWER, ONE_CAP_KEYPATHS, one_no_loc()));
    CHECK(cx->cap_used[ONE_CAP_KEYPATHS] && one_clean_since(cx, mark));
    cx->cap_open[ONE_CAP_KEYPATHS] = 0;
    CHECK(!one_use(cx, ONE_LOWER, ONE_CAP_KEYPATHS, one_no_loc()));
    CHECK(cx->refusals.items[mark].why == ONE_WHY_CLOSED && cx->refusals.items[mark].cap == ONE_CAP_KEYPATHS);
    cx->cap_open[ONE_CAP_KEYPATHS] = 1;
}

static void declarations(OneCx *cx) {
    const char *why = NULL;
    SourceFile *file = one_parse_decls(cx, sv_from_cstr("struct A { var n: Int { get } }\nfunc f() -> Int"), &why);
    CHECK(file && file->decl_count == 2);
    CHECK(one_parse_decls(cx, sv_from_cstr("struct A {}\n  struct {"), &why) == NULL);
    CHECK(why && !strncmp(why, "2:", 2));
    file = one_parse_decls(cx, sv_empty(), &why);
    CHECK(file && file->decl_count == 0);
}

/* Whatever is cut off or overwritten: the text is read, or the reason names a line that it has. */
static bool read_or_explained(OneCx *cx, const char *text, uint32_t length) {
    const char *why = NULL;
    if (one_parse_decls(cx, sv_make(text, length), &why)) return true;
    unsigned line = 0, col = 0, lines = 1;
    for (uint32_t i = 0; i < length; i++) lines += text[i] == '\n';
    return why && sscanf(why, "%u:%u: ", &line, &col) == 2 && line >= 1 && line <= lines && col >= 1;
}

static void damaged_declarations(OneCx *cx) {
    static const char whole[] =
        "/* a { */ public protocol P: Q where T == Int { associatedtype T: S; func f<U>(_ x: borrowing U) throws(E) -> some P }\n"
        "@available(*, deprecated, message: \"use } \\\"b\\\"\")\nextension A.B: @unchecked Sendable where X: ~Copyable {\n"
        "  subscript(i: Int) -> (a: T, b: () -> Void) { get }\n  static func == (l: Self, r: Self) -> Bool\n}\n"
        "enum E { case a(Int), b\n indirect case c(E) }\nfunc g<each T>(_ x: repeat each T) -> (repeat each T)\n";
    const uint32_t length = (uint32_t)sizeof(whole) - 1u;
    const char *why = NULL;
    CHECK(one_parse_decls(cx, sv_make(whole, length), &why) != NULL);
    bool ok = true;
    for (uint32_t i = 0; i < length; i++) ok = read_or_explained(cx, whole, i) && ok;
    CHECK(ok);
    char copy[sizeof(whole)];
    uint32_t dice = 7;
    for (uint32_t i = 0; i < 3000; i++) {
        memcpy(copy, whole, sizeof(whole));
        for (uint32_t k = 0; k <= i % 4; k++) {
            dice = dice * 1103515245u + 12345u;
            copy[(dice >> 8) % length] = i % 3 ? " {}()<>\"\\/*\n#@,:"[(dice >> 4) % 16] : (char)(dice >> 24);
        }
        ok = read_or_explained(cx, copy, length) && ok;
    }
    CHECK(ok);
}

static void deep_and_odd_declarations(OneCx *cx) {
    OneText deep = {.arena = cx->arena};
    one_text(&deep, "%s", "let x: ");
    for (uint32_t i = 0; i < 100000; i++) one_text_sv(&deep, sv_from_cstr("["));
    CHECK(read_or_explained(cx, deep.items, deep.count));
    const char *why = NULL;
    CHECK(one_parse_decls(cx, sv_from_cstr("struct A {}\n  print(1)"), &why) == NULL);
    CHECK_STR(why, "2:3: a statement among declarations");
    CHECK(one_parse_decls(cx, sv_make("struct A {}\0struct {", 20), &why) == NULL);
}

static void names(void) {
    for (uint32_t i = 0; i < ONE_STAGE_COUNT; i++) CHECK(one_stage_name((OneStage)i) != NULL);
    for (uint32_t i = 0; i < ONE_WHY_COUNT; i++) CHECK(one_why_name((OneWhy)i) != NULL);
    for (uint32_t i = 0; i < ONE_CAP_COUNT; i++) {
        CHECK(one_cap_name((OneCap)i) != NULL);
        for (uint32_t k = 0; k < i; k++) CHECK(strcmp(one_cap_name((OneCap)i), one_cap_name((OneCap)k)) != 0);
    }
}

int main(void) {
    OneCx *cx = one_test_cx("M");
    CHECK_STR(cx->options->module_name, "M");
    CHECK(cx->module->file_count == 1 && cx->module->files[0].source == cx->source && cx->requests);
    lists(cx);
    memory(cx);
    texts(cx);
    refusals(cx);
    capabilities(cx);
    declarations(cx);
    damaged_declarations(cx);
    deep_and_odd_declarations(cx);
    names();
    one_test_cx_free(cx);
    return check_done("core");
}
