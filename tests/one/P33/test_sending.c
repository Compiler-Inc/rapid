/*
 * test_sending.c: `sending` in the names of functions. That of a declaration's own parameters and result is not said, that
 * of a function type inside its type is, also under `@preconcurrency`. The names are those that the stock compiler 6.4.4
 * gives (-emit-silgen).
 */
#include "../P03/prelude.h"
#include "sym.h"

static const char text[] =
    "class K {}\n"
    "func own(_ x: sending K) -> sending K { x }\n"
    "func changed(_ x: inout sending K) {}\n"
    "func inside(_ f: (sending K) -> sending K, _ g: @escaping (sending K, Int) -> Void) {}\n"
    "func given() -> (sending K) -> sending K { { $0 } }\n"
    "func generic<T>(_ x: sending T, k: sending T) -> sending T? { nil }\n"
    "@preconcurrency func before(_ x: sending K, _ f: (sending K) -> Void) -> sending K { K() }\n"
    "@preconcurrency func hidden(_ f: @Sendable (sending K) -> sending K) {}\n"
    "@preconcurrency func erased(_ f: @isolated(any) (sending K) -> Void) {}\n"
    "@preconcurrency func list() -> [(sending K) -> sending K] { [] }\n"
    "struct S { init(a: sending K) {} }\n";

static const char *name_of(OneCx *cx, const char *type, const char *name, TlEntry entry) {
    const Dcl *d = dcl_find(cx, "M", type, name, NULL);
    return CHECK(d != NULL) ? sym_func(cx, (TlFuncRef){.decl = d, .entry = entry}) : NULL;
}

int main(void) {
    static const struct { const char *name, *symbol; } functions[] = {
        {"own(_:)", "$s1M3ownyAA1KCADnF"},
        {"changed(_:)", "$s1M7changedyyAA1KCzF"},
        {"inside(_:_:)", "$s1M6insideyyAA1KCADnYuYTXE_yADnYu_SitctF"},
        {"given()", "$s1M5givenAA1KCADnYuYTcyF"},
        {"generic(_:k:)", "$s1M7generic_1kxSgxn_xntlF"},
        {"before(_:_:)", "$s1M6beforeyAA1KCADn_yADnYuXEtF"},
        {"hidden(_:)", "$s1M6hiddenyyAA1KCADnYuYTXEF"},
        {"erased(_:)", "$s1M6erasedyyyAA1KCnYuXEF"},
        {"list()", "$s1M4listSayAA1KCADnYuYTcGyF"},
    };
    OneCx *cx = one_test_cx("M");
    CHECK(add_prelude(cx) && add_text(cx, text) && dcl_infer_all(cx));
    for (size_t i = 0; i < sizeof functions / sizeof *functions; i++)
        CHECK_STR(name_of(cx, "", functions[i].name, TL_ENTRY_SELF), functions[i].symbol);
    CHECK_STR(name_of(cx, "S", "init(a:)", TL_ENTRY_ALLOC), "$s1M1SV1aAcA1KCn_tcfC");
    one_test_cx_free(cx);
    return check_done("sending in names");
}
