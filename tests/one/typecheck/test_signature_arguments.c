#include "check.h"
#include "typecheck_internal.h"

#define EIGHT "Int, Int, Int, Int, Int, Int, Int, Int"

static TcType *signature(TcContext *ctx, const char *text) {
    TcScratchMark mark = tc_scratch_mark(ctx);
    TcType *type = tc_parse_sdk_type_sv(ctx, sv_from_cstr(text), NULL, 0);
    tc_scratch_release(ctx, mark);
    return type;
}

int main(void) {
    TcContext *ctx = tc_create(&(TcOptions){.module_name = "M", .language_mode = 6});
    if (!CHECK(ctx != NULL)) return check_done("signature arguments");

    TcType *eight = signature(ctx, "Record<" EIGHT ">");
    TcType *nine = signature(ctx, "Record<" EIGHT ", Bool>");
    TcType *other = signature(ctx, "Record<" EIGHT ", String>");
    TcTypeArgs args;
    tc_extract_type_args(ctx, eight, &args);
    CHECK(args.count == 8);
    tc_extract_type_args(ctx, nine, &args);
    if (CHECK(args.count == 9)) CHECK(args.items[8] == tc_mk_bool(ctx));
    CHECK(!tc_type_same(ctx, eight, nine));
    CHECK(!tc_type_same(ctx, nine, other));
    CHECK(!tc_unify(ctx, nine, other, NULL));

    TcType *nested = signature(ctx, "Record<" EIGHT ", Pair<(Int, Bool) -> String, Bool>, [String: Int], (Int, Bool)>");
    tc_extract_type_args(ctx, nested, &args);
    if (CHECK(args.count == 11)) {
        CHECK(tc_type_same(ctx, args.items[8], signature(ctx, "Pair<(Int, Bool) -> String, Bool>")));
        CHECK(tc_type_same(ctx, args.items[9], signature(ctx, "[String: Int]")));
        CHECK(tc_type_same(ctx, args.items[10], signature(ctx, "(Int, Bool)")));
    }

    TcType *wide = signature(ctx, "Record<" EIGHT ", " EIGHT ", String>");
    tc_extract_type_args(ctx, wide, &args);
    if (CHECK(args.count == 17)) CHECK(args.items[16] == tc_mk_string(ctx));

    tc_destroy(ctx);
    return check_done("signature arguments");
}
