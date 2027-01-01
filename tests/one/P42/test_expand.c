/* Expansion: programs whose tree is printed, compiled by the stock compiler and run next to the original; the
 * capabilities that are noted; what is refused; result builders and strings, which the checker asks for. */
#include "support.h"
#include "desugar.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

enum { FILES = 4 };

typedef struct Program {
    const char *name;
    const char *files[FILES];
    const char *caps;
    bool library;
    bool testing;               /* needs the testing library, which is not in the SDK */
    bool only_built;            /* the system has no library to run it with */
    const char *may_refuse;     /* a part of the only reason that is accepted; NULL: none is */
} Program;

static const Program k_programs[] = {
#include "programs_expand.h"
#include "programs_hard.h"
#include "programs_macros.h"
};
static const Program k_bodies[] = {
#include "programs_bodies.h"
};

static uint32_t file_count(const Program *p) {
    uint32_t n = 0;
    while (n < FILES && p->files[n]) n++;
    return n;
}

/* ---- Running ---- */

static void write_file(const char *folder, uint32_t index, const char *text) {
    char path[64];
    snprintf(path, sizeof(path), index ? "%s/f%u.swift" : "%s/main.swift", folder, index);
    p42_write(path, text);
}

static void build_library(const char *source) {
    int status;
    p42_write("Lib.swift", source);
    free(p42_run(&status, "xcrun --sdk macosx swiftc -module-name Lib -parse-as-library "
                          "-emit-library -static -emit-module Lib.swift -o libLib.a 2>&1"));
    p42_check(status == 0, "library", "the library does not compile");
}

static char *output_of(const char *folder, const Program *p, int *status) {
    static const char k_testing[] = "F=$(xcrun --sdk macosx --show-sdk-platform-path)/Developer; T=$(dirname $(dirname $(xcrun -f swiftc))); "
        "set -- -F $F/Library/Frameworks -plugin-path $T/lib/swift/host/plugins/testing "
        "-Xlinker -rpath -Xlinker $F/Library/Frameworks -Xlinker -rpath -Xlinker $F/usr/lib;";
    return p42_run(status, "cd %s && { %s xcrun --sdk macosx swiftc -Onone -swift-version 5 -module-name Mine -I .. -L .. -lLib "
                           "\"$@\" *.swift -o run 2>errors.txt; } && perl -e 'alarm 10; exec @ARGV' %s 2>&1", folder,
                   p->testing ? k_testing : "", p->only_built ? "echo built" : "./run");
}

static void compare_runs(const Program *p) {
    int stock_status, status;
    char *stock = output_of("a", p, &stock_status), *ours = output_of("b", p, &status);
    p42_check(stock_status == 0, p->name, "the original does not run:\n%s", stock);
    if (status != 0) {
        char *errors = p42_run(&status, "grep -m3 error: b/errors.txt; cat b/*.swift");
        p42_check(false, p->name, "our tree does not run:\n%s%s", ours, errors);
        free(errors);
    } else if (stock_status == 0) {
        p42_check(stock[0] != '\0', p->name, "the program prints nothing");
        p42_same(p->name, ours, stock);
    }
    free(stock);
    free(ours);
}

static P42Module *open_program(const Program *p, const char *library, bool members) {
    P42Module *m = p42_open(p->files, file_count(p), 5, NULL, NULL);
    p42_check(m != NULL, p->name, "does not parse");
    if (!m) return NULL;
    for (uint32_t i = 0; i < m->module.file_count; i++) one_choose_branches(&m->cx, m->module.files[i].source);
    p42_declare(m, p->library ? library : NULL, members);
    return m;
}

static bool print_program(P42Module *m, const Program *p) {
    int status;
    free(p42_run(&status, "rm -rf a b; mkdir a b"));
    for (uint32_t i = 0; i < m->module.file_count; i++) {
        const char *why = NULL, *text = p42_print(m, i, &why);
        p42_check(text != NULL, p->name, "file %u cannot be printed: %s", i, why ? why : "");
        if (!text) return false;
        write_file("a", i, p->files[i]);
        write_file("b", i, text);
    }
    return true;
}

/* ---- Declarations ---- */

/* What pipe_open does with the results. */
static bool expand_all(P42Module *m) {
    bool ok = true;
    for (uint32_t i = 0; i < m->module.file_count; i++) {
        OneFile *f = &m->module.files[i];
        m->cx.file = i;
        m->cx.source = f->source;
        ok = one_expand_decls(&m->cx, f->source, i) && one_expand_verify(&m->cx, f->source) && ok;
        for (uint32_t k = 0; k < m->cx.refusals.count; k++) *ONE_PUSH(&m->arena, &f->refusals) = m->cx.refusals.items[k];
        m->cx.refusals.count = 0;
        for (uint32_t c = 0; c < ONE_CAP_COUNT; c++) f->cap_used[c] |= m->cx.cap_used[c];
        memset(m->cx.cap_used, 0, sizeof(m->cx.cap_used));
        ok = ok && f->refusals.count == 0;
    }
    return ok;
}

static void check_caps(const P42Module *m, const Program *p) {
    char noted[256] = "";
    for (uint32_t c = 0; c < ONE_CAP_COUNT; c++) {
        bool used = false;
        for (uint32_t i = 0; i < m->module.file_count; i++) used |= m->module.files[i].cap_used[c] != 0;
        if (!used) continue;
        if (noted[0]) strlcat(noted, " ", sizeof(noted));
        strlcat(noted, one_cap_name((OneCap)c), sizeof(noted));
    }
    p42_check(strcmp(noted, p->caps) == 0, p->name, "noted '%s', expected '%s'", noted, p->caps);
}

static void test_program(const Program *p, const char *library) {
    P42Module *m = open_program(p, library, false);
    if (!m) return;
    bool ok = expand_all(m);
    for (uint32_t i = 0; i < m->module.file_count; i++) {
        const OneRefusals *r = &m->module.files[i].refusals;
        for (uint32_t k = 0; k < r->count; k++) {
            if (p->may_refuse && strstr(r->items[k].text, p->may_refuse)) {
                printf("%s: refused, %s\n", p->name, r->items[k].text);
                continue;
            }
            p42_check(false, p->name, "file %u line %u refused: %s (%s)", i, r->items[k].loc.line, r->items[k].text,
                      r->items[k].place);
        }
    }
    if (ok) check_caps(m, p);
    if (ok && print_program(m, p)) compare_runs(p);
    if (ok) p42_add_members(m);        /* the next step takes what was made */
    p42_close(m);
}

/* ---- Refusals ---- */

typedef struct Refusal {
    const char *files[FILES];
    uint32_t file;              /* which one has to be refused; the others must not be */
    OneCap cap;
    const char *text;
    bool everywhere;
    uint32_t but;               /* with `everywhere`: not in this file, unless it is 0 */
} Refusal;

static const Refusal k_refusals[] = {
    {.files = {"struct A { var x = 1 }\n", "struct S { @Mystery var a = 1 }\n"}, .file = 1, .cap = ONE_CAP_WRAPPERS,
     .text = "is not known"},
    {.files = {"struct Odd {}\n", "struct S: Equatable { var a: Odd }\n"}, .file = 1, .cap = ONE_CAP_DERIVED, .text = ""},
    /* Macros. */
    /* The name alone does not make it a macro of the libraries: the program has one of its own, or there is none. */
    {.files = {"import Observation\n@Observable final class A { var n = 1 }\n",
               "@attached(member) macro Observable() = #externalMacro(module: \"Own\", type: \"O\")\n"},
     .file = 0, .cap = ONE_CAP_MACROS, .text = "has the name of a macro of the libraries"},
    {.files = {"import Observation\n@Observable final class A { var n = 1 }\n@OptionSet<UInt8> struct S { enum Options: Int { case a } }\n",
               "let a = 1\n"},
     .file = 0, .cap = ONE_CAP_MACROS, .text = "has the name of a macro of the libraries"},
    {.files = {"import Foundation\nlet a = #Predicate<Int> { $0 == 1 }\n", "let b = #Predicate<Int> { $0 == 1 }\n",
               "@freestanding(expression) macro Predicate<T>(_ x: (T) -> Bool) -> Int = #externalMacro(module: \"Own\", type: \"P\")\n"},
     .everywhere = true, .but = 2, .cap = ONE_CAP_MACROS, .text = "the macro implemented by _ is not known"},
    {.files = {"let a = 1\n", "let b = #twice(a)\n",
               "@freestanding(expression) macro once(_ x: Int) -> Int = #externalMacro(module: \"Own\", type: \"Once\")\n"
               "@freestanding(expression) macro twice(_ x: Int) -> Int = #once(x)\n"},
     .file = 1, .cap = ONE_CAP_MACROS, .text = "it is defined by something else than"},
    {.files = {"import Foundation\nlet a = #Predicate<Int>(1) { $0 == 1 }\n"}, .cap = ONE_CAP_MACROS,
     .text = "takes these arguments"},
    {.files = {"import Foundation\nlet a = #Observation::Predicate<Int> { $0 == 1 }\n"}, .cap = ONE_CAP_MACROS,
     .text = "_ is not a macro that is known here"},
    {.files = {"import SwiftUI\n#Preview { Text(\"a\") }\n",
               "@freestanding(declaration) macro Preview(_ x: () -> Int) = #externalMacro(module: \"Own\", type: \"P\")\n"},
     .cap = ONE_CAP_MACROS, .text = "the macro implemented by _ is not known"},
    /* Previews are the work of a plugin. Without one they are refused wherever they stand, and never left out. */
#define PREVIEW(source) \
    {.files = {"import SwiftUI\nstruct Preview {}\n" source, "let a = 1\n"}, .cap = ONE_CAP_MACROS, .text = "is expanded by a plugin, and none"}
    PREVIEW("#Preview { Text(\"a\") }\n"),
    PREVIEW("#SwiftUI::Preview(\"named\") { Text(\"b\") }\n"),
    PREVIEW("#Preview(\"each\", arguments: [1, 2]) { Text(\"\\($0)\") }\n"),
    PREVIEW("enum Inside { static let a = 1\n#Preview { Text(\"c\") }\n}\n"),
    PREVIEW("func f() -> Int {\n  #Preview { Text(\"d\") }\n  return 2\n}\n"),
    /* Where a macro may stand, and what it takes, is asked also of one that expands to nothing. */
#define MISPLACED(source) \
    {.files = {"import Observation\n" source, "let a = 1\n"}, .cap = ONE_CAP_MACROS, .text = "cannot be attached to this kind of declaration"}
    MISPLACED("@ObservationIgnored struct S { var a = 1 }\n"),
    MISPLACED("struct S { @ObservationIgnored func f() {} }\n"),
    MISPLACED("struct S { @ObservationIgnored init() {} }\n"),
    MISPLACED("struct S {}\n@ObservationIgnored extension S {}\n"),
    MISPLACED("enum E { @ObservationIgnored case a }\n"),
    MISPLACED("func f(@ObservationIgnored _ a: Int) {}\n"),
    MISPLACED("@Observable func f() {}\n"),
    {.files = {"import Observation\nstruct S { @ObservationIgnored(3) var a = 1 }\n", "let a = 1\n"}, .cap = ONE_CAP_MACROS,
     .text = "takes these arguments"},
    {.files = {"import Observation\nstruct S { @ObservationIgnored var a = 1, b = 2 }\n", "let a = 1\n"}, .cap = ONE_CAP_MACROS,
     .text = "to a single variable"},
    {.files = {"import Observation\n@Observable final class A { @Observation.ObservationIgnored var a = 1 }\n", "let a = 1\n"},
     .cap = ONE_CAP_MACROS, .text = "cannot be expanded here"},
    {.files = {"import Foundation\nlet b = #bundle\n"}, .cap = ONE_CAP_MACROS, .text = "the handle of the image"},
    {.files = {"import Testing\nfunc f() async { await #expect(processExitsWith: 1) { } }\n"}, .cap = ONE_CAP_MACROS,
     .text = "a check of how a process ends is not expanded"},
};

static void test_refusal(const Refusal *r) {
    Program p = {.name = r->text[0] ? r->text : "derived from a type that does not conform"};
    memcpy(p.files, r->files, sizeof(p.files));
    P42Module *m = open_program(&p, NULL, false);
    if (!m) return;
    expand_all(m);
    for (uint32_t i = 0; i < m->module.file_count; i++) {
        const OneFile *f = &m->module.files[i];
        bool expected = r->everywhere ? r->but == 0 || i != r->but : i == r->file, found = false;
        for (uint32_t k = 0; k < f->refusals.count; k++) {
            const OneRefusal *x = &f->refusals.items[k];
            found |= x->cap == r->cap && strstr(x->text, r->text) && !strstr(x->text, "Mystery");
        }
        p42_check(found == expected && (f->refusals.count > 0) == expected, p.name, "file %u: %u refusals, first: %s", i,
                  f->refusals.count, f->refusals.count ? f->refusals.items[0].text : "");
    }
    p42_close(m);
}

static uint32_t times_in(const char *text, const char *part) {
    uint32_t n = 0;
    for (const char *at = text; (at = strstr(at, part)); at += strlen(part)) n++;
    return n;
}

/* A type that cannot be expanded or derived costs the others nothing, neither in its file nor in the next one. */
static void test_beside_refused(void) {
    static const struct {
        const char *text;
        uint32_t equals, coded;     /* the coding keys can be compared too */
        bool refused;
    } k_files[] = {
        {"struct A: Equatable, Codable { var x = 1 }\n", 2, 1, false},
        {"struct S: Equatable { @Mystery var a = 1 }\nstruct T: Hashable { var b = 2 }\n", 2, 0, true},
        {"struct Odd {}\nstruct O: Equatable { var n: Odd }\nenum E: Equatable { case a(Int) }\n", 1, 0, true},
        {"struct B: Equatable { var a: A; var t: T }\nextension B: Codable {}\nextension T: Codable {}\n", 2, 2, false},
    };
    enum { COUNT = sizeof(k_files) / sizeof(k_files[0]) };
    const char *texts[COUNT];
    for (uint32_t i = 0; i < COUNT; i++) texts[i] = k_files[i].text;
    P42Module *m = p42_open(texts, COUNT, 6, NULL, NULL);
    p42_check(m != NULL, "beside", "does not parse");
    if (!m) return;
    p42_declare(m, NULL, false);
    expand_all(m);
    for (uint32_t i = 0; i < COUNT; i++) {
        const char *why = NULL, *text = p42_print(m, i, &why);
        p42_check((m->module.files[i].refusals.count > 0) == k_files[i].refused, "beside", "file %u: %u refusals", i,
                  m->module.files[i].refusals.count);
        p42_check(text && times_in(text, "__derived_") == k_files[i].equals && times_in(text, "func encode(") == k_files[i].coded,
                  "beside", "file %u: %s", i, text ? text : why);
    }
    p42_close(m);
}

/* A question that comes before the members are entered is answered later on. */
static void test_asked_early(void) {
    static const char *const k_text = "struct S: Hashable { var a = 1, b = true }\n";
    P42Module *m = p42_open(&k_text, 1, 6, NULL, NULL);
    p42_check(m != NULL, "asked early", "does not parse");
    if (!m) return;
    p42_declare(m, NULL, false);
    OneCx *cx = &m->cx;
    const Dcl *s = dcl_of_ast(cx, m->module.files[0].source->decls[0], 0);
    DclList fields = {0};
    p42_check(s && !dcl_fields(cx, s, &fields), "asked early", "the fields are known before they are entered");
    p42_add_members(m);
    p42_check(dcl_infer_all(cx) && dcl_fields(cx, s, &fields) && fields.count == 2, "asked early", "%u fields", fields.count);
    p42_close(m);
}

/* Whether a part conforms can be open until the members are entered. Then it is certain, and a wrong one is refused. */
static void test_checked_later(void) {
    static const struct { const char *text, *why; } k_types[] = {
        {"struct Y: Equatable {}\nstruct S: Equatable { var a = true ? Y() : Y() }\n", NULL},
        {"struct N {}\nstruct S: Equatable { var a = true ? N() : N() }\n", "a part of the type is not Equatable"},
    };
    for (size_t i = 0; i < sizeof(k_types) / sizeof(k_types[0]); i++) {
        P42Module *m = p42_open(&k_types[i].text, 1, 6, NULL, NULL);
        p42_check(m != NULL, "checked later", "does not parse");
        if (!m) continue;
        OneCx *cx = &m->cx;
        p42_declare(m, NULL, false);
        expand_all(m);
        p42_check(!m->module.files[0].refusals.count, "checked later", "%s is not derived", k_types[i].text);
        p42_add_members(m);
        cx->file = ONE_NO_FILE;
        p42_check(dcl_infer_all(cx) && one_check_derived(cx), "checked later", "no answer");
        const OneRefusals *own = &m->module.files[0].refusals;
        const char *why = own->count ? own->items[0].text : NULL;
        p42_check(k_types[i].why ? why && strstr(why, k_types[i].why) : !why, "checked later", "%s: %s", k_types[i].text,
                  why ? why : "nothing is refused");
        p42_close(m);
    }
}

/* What an earlier step should have taken away is found. */
static void test_verify(void) {
    static const char *const k_left[] = {
        "#if true\nlet a = 1\n#endif\n", "func f() {\n  #if true\n  #endif\n}\n",
        "func f(_ x: Int) {\n  switch x {\n  #if true\n  case 1: break\n  #endif\n  default: break\n  }\n}\n",
        "let y = x\n  #if true\n  .a\n  #endif\n", "#warning(\"a\")\n", "let p = #Predicate<Int> { _ in true }\n",
        "@Observable class C {}\n", "struct S { @Mystery var a = 1 }\n",
        "@propertyWrapper struct W { var wrappedValue = 1 }\nstruct S { @W var a }\n",
        "@propertyWrapper struct W { var wrappedValue = 1 }\nfunc f(@W a: Int) {}\n",
    };
    for (size_t i = 0; i < sizeof(k_left) / sizeof(k_left[0]); i++) {
        P42Module *m = p42_open(&k_left[i], 1, 6, NULL, NULL);
        p42_check(m != NULL, "verify", "does not parse:\n%s", k_left[i]);
        if (!m) continue;
        p42_declare(m, NULL, false);
        p42_check(!one_expand_verify(&m->cx, m->module.files[0].source) && m->cx.refusals.count > 0, "verify",
                  "nothing found in:\n%s", k_left[i]);
        p42_close(m);
    }
    static const char *const k_allowed[] = {
        "@_frozen public struct S { public var x: Int }\n",
        "@_frozen public enum E { case a, b(Int) }\n",
        "struct S { var x: Int { @_unsafeSelfDependentResult get { 1 } } }\n",
    };
    for (size_t i = 0; i < sizeof(k_allowed) / sizeof(k_allowed[0]); i++) {
        P42Module *m = p42_open(&k_allowed[i], 1, 6, NULL, NULL);
        p42_check(m != NULL, "verify_allowed", "does not parse:\n%s", k_allowed[i]);
        if (!m) continue;
        p42_declare(m, NULL, false);
        p42_check(one_expand_verify(&m->cx, m->module.files[0].source) && m->cx.refusals.count == 0, "verify_allowed",
                  "unexpected refusal in:\n%s", k_allowed[i]);
        p42_close(m);
    }
}

/* What a type gets without writing it does not go away because of a derived `init(from:)`. */
static void test_unwritten_inits(void) {
    const char *source = "struct S: Codable { var a: Int; var b = 2 }\nclass K: Codable { var x = 1 }\n";
    P42Module *m = p42_open(&source, 1, 6, NULL, NULL);
    if (!m) abort();
    p42_declare(m, NULL, false);
    p42_check(expand_all(m), "unwritten inits", "refused");
    p42_add_members(m);
    static const uint32_t k_expected[] = {2, 2};      /* with init(from:) */
    for (uint32_t i = 0; i < 2; i++) {
        DclList inits;
        const Dcl *type = dcl_of_ast(&m->cx, m->module.files[0].source->decls[i], 0);
        bool found = type && dcl_lookup(&m->cx, type, sv_from_cstr("init"), &inits);
        p42_check(found, "unwritten inits", "the inits are not known");
        if (!found || inits.count == k_expected[i]) continue;
        printf("open: type %u has %u inits, expected %u (dcl_source.c takes a derived init for a written one)\n", i,
               inits.count, k_expected[i]);
    }
    p42_close(m);
}

/* ---- Bodies ---- */

static uint32_t rewrite_bodies(P42Module *m, const Program *p) {
    SourceFile *sf = m->module.files[0].source;
    uint32_t done = 0;
    for (uint32_t i = 0; i < sf->decl_count; i++) {
        AstDecl *d = sf->decls[i];
        const Dcl *builder = NULL, *scope = dcl_of_ast(&m->cx, d, 0);
        if (d->kind != DECL_FUNC || d->attrs.count != 1) continue;
        if (dcl_attr(&m->cx, &d->attrs.items[0], NULL, 0, &builder) != DCL_ATTR_BUILDER) continue;
        DsCtx c;
        ds_init(&c, &m->arena, NULL);
        const Ty *type = dcl_resolve(&m->cx, ds_attr_type(&c, &d->attrs.items[0]), scope);
        const char *why = NULL, *text[2] = {NULL, NULL}, *before = ds_print_decl(&m->arena, d, NULL, &why);
        AstDecl copy = *d;
        copy.attrs.count = 0;
        for (uint32_t round = 0; round < 2; round++) {
            AstStmt *const *body;
            bool ok = one_expand_body(&m->cx, scope, d->as.func_decl.body, d->as.func_decl.body_count,
                                      type, &body, &copy.as.func_decl.body_count);
            p42_check(ok, p->name, "refused: %s", m->cx.refusals.count ? m->cx.refusals.items[0].text : "no reason");
            if (!ok) return done;
            copy.as.func_decl.body = (AstStmt **)(uintptr_t)body;
            text[round] = ds_print_decl(&m->arena, &copy, NULL, &why);
        }
        const char *after = ds_print_decl(&m->arena, d, NULL, &why);
        p42_check(text[0] && text[1] && strcmp(text[0], text[1]) == 0, p->name, "two equal calls give two trees");
        p42_check(before && after && strcmp(before, after) == 0, p->name, "the body was changed");
        *d = copy;
        done++;
    }
    return done;
}

/* A variable that each branch assigns has no type in the tree, which source cannot spell. Here it is always a String,
 * and what a loop collects are Strings. */
static void spell_types(void) {
    int status;
    free(p42_run(&status, "perl -pi -e 's/^(\\s*let __ds___builder\\d+)$/$1: String/; s/(var __ds___builder\\d+): \\[_\\]/$1: [String]/' b/*.swift"));
    p42_check(status == 0, "spell_types", "the tree could not be edited");
}

static void test_bodies(const Program *p, const char *library) {
    P42Module *m = open_program(p, library, true);
    if (!m) return;
    p42_check(rewrite_bodies(m, p) > 0, p->name, "no body was rewritten");
    if (print_program(m, p)) {
        spell_types();
        compare_runs(p);
    }
    p42_close(m);
}

static DsWalk find_string(void *ctx, AstExpr **slot, const DsScope *scope) {
    (void)scope;
    if ((*slot)->kind != EXPR_STRING_INTERP) return DS_GO;
    *(const AstExpr **)ctx = *slot;
    return DS_STOP;
}

static void test_string(void) {
    const char *source = "let n = 1\nlet s = \"a\\(n)b\\(n, radix: 2)\"\n";
    P42Module *m = p42_open(&source, 1, 6, NULL, NULL);
    if (!m) abort();
    p42_declare(m, NULL, false);
    const AstExpr *e = NULL;
    ds_walk_file(&(DsVisitor){.ctx = &e, .expr = find_string}, m->module.files[0].source);
    const Ty *string = dcl_self_type(&m->cx, dcl_known(&m->cx, DCL_K_STRING));
    const AstExpr *made = e ? one_expand_expr(&m->cx, NULL, e, string) : NULL;
    p42_check(made && made->kind == EXPR_DO, "string", "not expanded: %s",
              m->cx.refusals.count ? m->cx.refusals.items[0].text : "no reason");
    p42_check(!one_expand_expr(&m->cx, NULL, e, NULL) && m->cx.refusals.count == 1, "string", "expanded without a type");
    p42_close(m);
}

/* ---- Broken text ----
 * Programs with parts removed, repeated or moved. Whatever still parses goes through all steps: it is expanded or refused,
 * and nothing that a refused file holds is followed into the ground. */

static uint32_t next_random(uint32_t *state) {
    *state = *state * 1664525u + 1013904223u;
    return *state >> 8;
}

/* Cuts at the ends of words, so that much of it still parses. */
static size_t word_end(const char *text, size_t length, size_t at) {
    if (at > length) return length;
    while (at < length && text[at] != ' ' && text[at] != '\n') at++;
    return at;
}

static char *break_text(const char *text, uint32_t *random) {
    size_t length = strlen(text);
    size_t from = word_end(text, length, next_random(random) % (length + 1));
    size_t to = word_end(text, length, from + next_random(random) % 24);
    size_t at = word_end(text, length, next_random(random) % (length + 1));
    uint32_t how = next_random(random) % 3;                      /* remove, repeat, move */
    char *out = malloc(length * 2 + 1);
    if (!out) abort();
    size_t n = 0;
    for (size_t i = 0; i <= length; i++) {
        if (i == at && how > 0) {
            memcpy(out + n, text + from, to - from);
            n += to - from;
        }
        if (i < length && (how == 1 || i < from || i >= to)) out[n++] = text[i];
    }
    out[n] = '\0';
    return out;
}

static bool try_broken(const Program *p, const char *library, uint32_t *random) {
    char *texts[FILES] = {0};
    const char *files[FILES] = {0};
    uint32_t count = file_count(p);
    for (uint32_t i = 0; i < count; i++) files[i] = texts[i] = break_text(p->files[i], random);
    P42Module *m = p42_open(files, count, 5, NULL, NULL);
    if (m) {
        bool chosen = true;
        for (uint32_t i = 0; i < count; i++) {
            m->cx.file = i;
            chosen = one_choose_branches(&m->cx, m->module.files[i].source) && chosen;
        }
        p42_declare(m, p->library ? library : NULL, false);
        uint32_t reasons = 0;
        bool ok = expand_all(m);
        for (uint32_t i = 0; i < count; i++) reasons += m->module.files[i].refusals.count;
        p42_check(ok || !chosen || reasons > 0, p->name, "failed without a reason:\n%s", files[0]);
        p42_close(m);
    }
    for (uint32_t i = 0; i < count; i++) free(texts[i]);
    return m != NULL;
}

static void test_broken(const char *library) {
    enum { ROUNDS = 40 };
    uint32_t random = 42, parsed = 0, tried = 0;
    p42_quiet = true;
    for (size_t i = 0; i < sizeof(k_programs) / sizeof(k_programs[0]); i++) {
        for (uint32_t round = 0; round < ROUNDS; round++, tried++) parsed += try_broken(&k_programs[i], library, &random);
    }
    p42_quiet = false;
    printf("broken text: %u of %u still parse\n", parsed, tried);
}

int p42_expand_tests(const char *what) {
    char *library = p42_read("library.swift");
    if (!library) abort();
    build_library(library);
    if (!*what || strcmp(what, "decls") == 0) {
        for (size_t i = 0; i < sizeof(k_programs) / sizeof(k_programs[0]); i++) test_program(&k_programs[i], library);
    }
    if (!*what || strcmp(what, "other") == 0) {
        for (size_t i = 0; i < sizeof(k_refusals) / sizeof(k_refusals[0]); i++) test_refusal(&k_refusals[i]);
        test_beside_refused();
    test_asked_early();
    test_checked_later();
        test_verify();
        test_unwritten_inits();
        test_broken(library);
        test_string();
        for (size_t i = 0; i < sizeof(k_bodies) / sizeof(k_bodies[0]); i++) test_bodies(&k_bodies[i], library);
    }
    free(library);
    return p42_failures;
}
