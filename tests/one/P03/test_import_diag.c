/* test_import_diag.c: missing-import diagnostics and scoped submodule member parsing. */
#include "prelude.h"

static void missing_names_module(void) {
    OneCx *cx = one_test_cx("M");
    CHECK(!add_text(cx, "import NoSuchMod\n"));
    CHECK(cx->refusals.count == 1);
    if (cx->refusals.count == 1) {
        CHECK_STR(cx->refusals.items[0].text, "an imported module is not available: 'NoSuchMod'");
    }
    one_test_cx_free(cx);
}

static void scoped_submodule_member(void) {
    OneCx *cx = one_test_cx("M");
    SourceFile *lib = parse_text(cx, "public func helper() {}\npublic struct Item {}\n", 46);
    CHECK(lib != NULL && dcl_add_library(cx, "Lib", lib));
    CHECK(add_text(cx, "import func Lib.Sub.helper\nimport struct Lib.Item\nimport Lib.Sub\n"));
    const DclMod *own = dcl_rec(dcl_this_module(cx))->mod;
    CHECK(own->files.count == 1);
    if (own->files.count == 1) {
        const DclFile *f = own->files.items[0];
        CHECK(f->imports.count == 3);
        if (f->imports.count == 3) {
            CHECK(sv_eq_cstr(f->imports.items[0].module, "Lib"));
            CHECK(sv_eq_cstr(f->imports.items[0].member, "helper"));
            CHECK(f->imports.items[0].submodule);
            CHECK(sv_eq_cstr(f->imports.items[1].module, "Lib"));
            CHECK(sv_eq_cstr(f->imports.items[1].member, "Item"));
            CHECK(!f->imports.items[1].submodule);
            CHECK(sv_eq_cstr(f->imports.items[2].module, "Lib"));
            CHECK(f->imports.items[2].member.len == 0);
            CHECK(f->imports.items[2].submodule);
        }
    }
    one_test_cx_free(cx);
}

int main(void) {
    missing_names_module();
    scoped_submodule_member();
    return check_done("import diagnostics and scoped submodule members");
}
