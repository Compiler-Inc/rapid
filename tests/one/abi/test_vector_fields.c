/* Exercise the Swift calling convention using the two views of a C
 * field: the imported type and the canonical spelling from its header. */
#include "check.h"
#include "dcl_in.h"
#include "one_abi.h"
#include "sdk_image.h"

typedef struct Header { SdkForeign record, field; } Header;

static const SdkForeign *fact(OneCx *cx, void *ctx, const Dcl *d) {
    (void)cx;
    const Header *h = ctx;
    return d->kind == DCL_STRUCT ? &h->record : d->kind == DCL_VAR ? &h->field : NULL;
}

static DclReach reach(OneCx *cx, void *ctx, const Dcl *d) {
    (void)cx; (void)ctx; (void)d;
    return DCL_C;
}

static const Ty *imported(OneCx *cx, const char *storage, Header *header) {
    static const DclImageOps ops = {.foreign = fact, .reach = reach};
    const char *why = NULL;
    const char *text = one_printf(cx->arena, "public struct Packet { public var data: Builtin.%s }", storage);
    SourceFile *file = one_parse_decls(cx, sv_from_cstr(text), &why);
    DclMod *m = dcl_mod_named(cx, sv_from_cstr("Fields"), true);
    m->evolution = false;
    m->over = &ops;
    m->over_ctx = header;
    if (!CHECK(file && dcl_add_library(cx, "Fields", file) && m->files.count && m->files.items[0]->top.count == 1))
        return NULL;
    return ty_nominal(cx, m->files.items[0]->top.items[0], NULL, 0);
}

static void test(const char *storage, const char *spelling, uint32_t size, uint32_t count,
                 AbiClass first, uint32_t width, AbiClass tail) {
    OneCx *cx = one_test_cx("Calls");
    Header header = {
        .record = {.kind = SDK_FOREIGN_STRUCT, .c_name = "Packet", .size = size, .align = size > 16 ? 16 : size},
        .field = {.kind = SDK_FOREIGN_FIELD, .c_name = "data", .c_type = spelling, .size = size}
    };
    const Ty *type = imported(cx, storage, &header);
    const AbiPiece *p = NULL;
    uint32_t n = 0;
    const TlInfo *info = type ? tl_info(cx, type, NULL) : NULL;
    if (CHECK(info && info->fixed && info->size == size)) {
        bool known = abi_explode(cx, type, NULL, &p, &n);
        if (CHECK(known == (count != 0) && n == count) && known) {
            CHECK(p[0].cls == first && !p[0].offset && p[0].width == width);
            for (uint32_t i = 1; i < n; ++i)
                CHECK(p[i].cls == tail && p[i].offset == width * i && p[i].width == size / 4);
        }
    }
    one_test_cx_free(cx);
}

#define THREE " __attribute__((ext_vector_type(3)))"
int main(void) {
    test("Vec4xInt8", "char" THREE, 4, 1, ABI_WORD, 4, 0);
    test("Vec4xInt16", "short" THREE, 8, 1, ABI_WORD, 8, 0);
    test("Vec4xInt32", "int" THREE, 16, 2, ABI_VECTOR, 8, ABI_WORD);
    test("Vec4xInt64", "long long" THREE, 32, 2, ABI_VECTOR, 16, ABI_WORD);
    test("Vec4xFPIEEE16", "_Float16" THREE, 8, 3, ABI_FLOAT, 2, ABI_FLOAT);
    test("Vec4xFPIEEE32", "float" THREE, 16, 2, ABI_VECTOR, 8, ABI_FLOAT);
    test("Vec4xFPIEEE64", "double" THREE, 32, 2, ABI_VECTOR, 16, ABI_FLOAT);
    test("RawPointer", "float *" THREE, 8, 1, ABI_WORD, 8, 0);
    test("Vec4xFPIEEE32", "float __attribute__((ext_vector_type(4)))", 16, 1, ABI_VECTOR, 16, 0);
    test("Vec2xFPIEEE32", "float" THREE, 8, 0, 0, 0, 0);
    test("Vec4xInt32", "int __attribute__((ext_vector_type(0)))", 16, 0, 0, 0, 0);
    return check_done("imported vector fields");
}
