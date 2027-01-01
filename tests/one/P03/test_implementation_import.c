#include "prelude.h"
#include "ck.h"

typedef enum Exposure { PERMITTED, EXPORTED, LAYOUT, MARKED } Exposure;

static void verify(const char *source, Exposure exposure) {
    static const char library[] = "public struct Value {}\npublic protocol Token {}\n";
    static const char *const features[] = {"CheckImplementationOnly"};
    for (unsigned mode = 0; mode < 4; ++mode) {
        OneCx *cx = one_test_cx("Client");
        OneOptions *options = (OneOptions *)(uintptr_t)cx->options;
        options->features = features;
        options->feature_count = mode & 1u;
        options->evolution = (mode & 2u) != 0;
        CHECK(add_prelude(cx));
        SourceFile *file = parse_text(cx, library, sizeof(library) - 1u);
        CHECK(file && dcl_add_library(cx, "Parts", file));
        CHECK(add_text(cx, source));
        ck_marks(cx, cx->source);
        (void)ck_file(cx);
        const bool hidden = exposure == EXPORTED || (!options->evolution &&
                            (exposure == MARKED || (exposure == LAYOUT && options->feature_count)));
        bool diagnosed = false;
        for (uint32_t i = 0; i < cx->refusals.count; ++i)
            diagnosed |= strstr(cx->refusals.items[i].text, "[implementation_only_") != NULL;
        if (!CHECK(hidden ? diagnosed : !cx->refusals.count)) {
            fprintf(stderr, "mode=%u %s\n", mode, source);
            for (uint32_t i = 0; i < cx->refusals.count; ++i) fprintf(stderr, "%s\n", cx->refusals.items[i].text);
        }
        one_test_cx_free(cx);
    }
}

static void check_calls(void) {
    static const char library[] = "public func load() {}";
    OneCx *cx = one_test_cx("Client");
    CHECK(add_prelude(cx));
    SourceFile *file = parse_text(cx, library, sizeof(library) - 1u);
    CHECK(file && dcl_add_library(cx, "Parts", file));
    CHECK(add_text(cx, "@_implementationOnly import Parts\n"
                       "struct Local { @inlinable func use() { load() } }\n"
                       "public struct Exposed { @inlinable func use() { load() } }\n"));
    ck_marks(cx, cx->source);
    CHECK(ck_file(cx) && !cx->refusals.count);
    const Dcl *load = dcl_find(cx, "Parts", NULL, "load()", NULL);
    const Dcl *local = dcl_find(cx, "Client", "Local", "use()", NULL);
    const Dcl *exposed = dcl_find(cx, "Client", "Exposed", "use()", NULL);
    if (CHECK(load && local && exposed)) {
        CHECK(ck_use(cx, load, local, cx->file, one_no_loc()));
        CHECK(!ck_use(cx, load, exposed, cx->file, one_no_loc()));
    }
    one_test_cx_free(cx);
}

int main(void) {
    check_calls();
    verify("import Parts\npublic func use(_ x: Value) {}", PERMITTED);
    verify("@_implementationOnly import Parts\nfunc use(_ x: Value) {}", PERMITTED);
    verify("@_implementationOnly import Parts\npublic func use(_ x: Value) {}", EXPORTED);
    verify("@_implementationOnly import Parts\n@inlinable func use(_ x: Value) {}", EXPORTED);
    verify("@_implementationOnly import Parts\nstruct Box { @inlinable func use(_ x: Value) {} }", PERMITTED);
    verify("@_implementationOnly import Parts\npublic struct Box { @inlinable func use(_ x: Value) {} }", EXPORTED);
    verify("@_implementationOnly import Parts\npublic struct Box { @_transparent func use(_ x: Value) {} }", PERMITTED);
    verify("@_implementationOnly import Parts\n@usableFromInline struct Box { @_alwaysEmitIntoClient func use(_ x: Value) {} }", EXPORTED);
    verify("@_implementationOnly import Parts\nfileprivate final class Entry { init() {} }\n"
           "extension Entry { @inlinable convenience init(_ n: Int) { self.init()\nlet _: Value? = nil } }", PERMITTED);
    verify("@_implementationOnly import Parts\npublic struct Box {}\n"
           "extension Box { @inlinable func use() { let _: Value? = nil } }", EXPORTED);
    verify("@_implementationOnly import Parts\npublic typealias Open = Value", EXPORTED);
    verify("@_implementationOnly import Parts\npublic struct Sample<T: Token> {}", EXPORTED);
    verify("@_implementationOnly import Parts\nstruct Entry { var field: Value }", LAYOUT);
    verify("@_implementationOnly import Parts\nenum Entry { case field(Value) }", LAYOUT);
    verify("@_implementationOnly import Parts\nstruct Entry: Token {}", LAYOUT);
    verify("@_implementationOnly import Parts\n@_implementationOnly struct Entry { var field: Value }", PERMITTED);
    verify("@_implementationOnly import Parts\nclass Entry { var field: Value }", PERMITTED);
    verify("@_implementationOnly import Parts\nstruct Entry { var field: Value { fatalError() } }", PERMITTED);
    verify("@_implementationOnly import Parts\n@frozen public struct Entry { private let field: Value }", EXPORTED);
    verify("@_implementationOnly import Parts\nimport Parts\npublic func use(_ x: Value) {}", PERMITTED);
    verify("@_implementationOnly struct Box {}\nstruct Wrap { let field: Box }", MARKED);
    verify("@_implementationOnly struct Box {}\nclass Wrap { let field: Box }", PERMITTED);
    verify("@_implementationOnly public struct Box {}", EXPORTED);
    verify("struct Box { @_implementationOnly func method() {} }", EXPORTED);
    return check_done("implementation-only imports");
}
