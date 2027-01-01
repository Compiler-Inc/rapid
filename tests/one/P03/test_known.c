/* The library of the tests: every declaration that the compiler names is in it, and everything in it can be told. */
#include "prelude.h"

static void known_declarations(OneCx *cx) {
#define X(id, module, name)                                              \
    if (!CHECK(dcl_known(cx, DCL_K_##id) != NULL)) fprintf(stderr, "    %s.%s\n", module, name);
    DCL_KNOWN_TYPES(X)
#undef X
#define X(id, module, type, full_name, type_text)                        \
    if (!CHECK(dcl_known(cx, DCL_K_##id) != NULL)) fprintf(stderr, "    %s.%s.%s\n", module, type, full_name);
    DCL_KNOWN_MEMBERS(X)
#undef X
}

static void tell(OneCx *cx, const Dcl *d, const char *what) {
    fprintf(stderr, "    %s: %s: %s\n", what, dcl_full_name(cx, d), dcl_why(cx, d));
}

static bool has_type(const Dcl *d) {
    return d->kind != DCL_MODULE && d->kind != DCL_OPERATOR && d->kind != DCL_PRECEDENCE && d->kind != DCL_MACRO &&
           d->kind != DCL_PARAM && !(d->kind == DCL_ACCESSOR && d->acc != DCL_GET && d->acc != DCL_SET);
}

static void everything_is_told(OneCx *cx) {
    const DclTable *t = dcl_table(cx);
    dcl_settle(cx);
    const uint32_t count = t->all.count;
    CHECK(count > 1000);
    for (uint32_t i = 1; i < count; i++) {
        const Dcl *d = &t->all.items[i]->d;
        const GenSig *sig;
        const DclParam *params;
        uint32_t n;
        const DclVec *protocols;
        const Ty *superclass;
        if (!CHECK(dcl_heritage(cx, d, &protocols, &superclass))) tell(cx, d, "heritage");
        if (!CHECK(dcl_sig(cx, d, &sig))) tell(cx, d, "signature");
        if (has_type(d) && !CHECK(ty_known(dcl_type(cx, d)))) tell(cx, d, "type");
        if (d->kind == DCL_FUNC || d->kind == DCL_INIT || d->kind == DCL_SUBSCRIPT || d->kind == DCL_CASE) {
            if (!CHECK(dcl_params(cx, d, &params, &n))) tell(cx, d, "parameters");
        }
        DclStorage s;
        if ((d->kind == DCL_VAR || d->kind == DCL_SUBSCRIPT) && !CHECK(dcl_storage(cx, d, &s))) tell(cx, d, "storage");
        if (d->kind == DCL_EXTENSION && !CHECK(dcl_rec(d)->body->nominal != NULL)) tell(cx, d, "extended type");
        if (!CHECK(dcl_isolation(cx, d).kind != DCL_ISO_UNKNOWN)) tell(cx, d, "isolation");
    }
}

static void check_type(OneCx *cx, const char *module, const char *type, const char *name, const char *text) {
    const Dcl *d = dcl_find(cx, module, type, name, NULL);
    if (CHECK(d != NULL)) CHECK_STR(ty_str(cx, dcl_type(cx, d)), text);
    else fprintf(stderr, "    %s.%s.%s\n", module, type, name);
}

static void check_sig(OneCx *cx, const char *module, const char *type, const char *name, const char *text) {
    const Dcl *d = name ? dcl_find(cx, module, type, name, NULL) : dcl_find_type(cx, module, type);
    const GenSig *sig = NULL;
    if (CHECK(d && dcl_sig(cx, d, &sig) && sig)) CHECK_STR(sig_str(cx, sig), text);
}

static void types(OneCx *cx) {
    check_type(cx, "Swift", "Int", "+(_:_:)", "(Swift.Int, Swift.Int) -> Swift.Int");
    check_type(cx, "Swift", "Equatable", "==(_:_:)", "(borrowing $0_0, borrowing $0_0) -> Swift.Bool");
    check_type(cx, "Swift", "Sequence", "makeIterator()", "() -> $0_0.[Swift.Sequence]Iterator");
    check_type(cx, "Swift", "IteratorProtocol", "next()", "() -> Swift.Optional<$0_0.[Swift.IteratorProtocol]Element>");
    check_type(cx, "Swift", "Dictionary", "keys", "Swift.Dictionary<$0_0, $0_1>.Keys");
    check_type(cx, "Swift", "Array", "count", "Swift.Int");
    check_type(cx, "Swift", "Array", "startIndex", "Swift.Int");
    check_sig(cx, "Swift", "Dictionary", NULL, "<$0_0, $0_1 where $0_0: Swift.Hashable>");
    check_sig(cx, "Swift", "Dictionary", "mapValues(_:)", "<$0_0, $0_1, $1_0 where $0_0: Swift.Hashable>");
    check_sig(cx, "Swift", "", "_dictionaryUpCast(_:)",
              "<$0_0, $0_1, $0_2, $0_3 where $0_0: Swift.Hashable, $0_2: Swift.Hashable>");
}

int main(void) {
    OneCx *cx = one_test_cx("M");
    if (CHECK(add_prelude(cx)) && CHECK(add_text(cx, "import Foundation\n"))) {
        known_declarations(cx);
        everything_is_told(cx);
        types(cx);
    }
    one_test_cx_free(cx);
    return check_done("known declarations");
}
