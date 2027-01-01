/* Declarations of an SDK image as declarations of the checker, against what the image itself
 * says about them. Usage: test_ext_typecheck_image IMAGE [MODULE | all | first | names] [crossed]
 * `first` tells what the first use of a type, an operator and a function reads and costs.
 * The signature of a declaration is worked out by the tools that make the image, its types by
 * the checker from the tree, so each is a check of the other. */
#include "../compiler/typecheck_image.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static unsigned long failures, shown, not_known, compared, positions, cases;
/* What a position was held against. The last three say little or nothing. */
enum { TYPE, FUNCTION, TUPLE, METATYPE, PARAMETER, PARAMETER_AS_TYPE, UNNAMED, SKIPPED, HOWS };
static const char *const how_names[] = {"type", "function", "tuple", "metatype", "generic parameter", "generic but a type",
                                        "no type in the signature", "variadic, pack or autoclosure"};
static unsigned long hows[HOWS];
static bool crossed;

static void fail(TcContext *ctx, SdkDeclId id, const char *what, uint32_t position, TcType *got) {
    ++failures;
    if (crossed || shown++ >= 40) return;
    SdkImage *sdk = tc_image(ctx);
    SdkDecl d, owner;
    SdkModule m;
    if (!sdk_decl(sdk, id, &d) || !sdk_module(sdk, d.module, &m)) return;
    printf("FAIL %s.%s%s%s #%u: %s", m.name, sdk_decl(sdk, d.nominal, &owner) ? owner.name : "",
           d.nominal ? "." : "", d.name, id, what);
    if (position != UINT32_MAX) printf(", parameter %u", position);
    if (got) printf(", got %s", tc_ty_str(ctx, got));
    printf("\n");
}

/* The type of a position with its optionals taken off. */
static TcType *bare(TcContext *ctx, TcType *t, uint8_t *optionals) {
    *optionals = 0;
    for (;;) {
        t = tc_unwrap_alias(ctx, tc_resolve(ctx, t));
        if (t->kind != TC_TY_OPTIONAL) return t;
        ++*optionals;
        t = t->as.inner;
    }
}

static void compare(TcContext *ctx, SdkDeclId id, uint32_t position, const SdkParam *want, TcType *type) {
    uint8_t optionals;
    TcType *t = bare(ctx, type, &optionals);
    /* The signature does not tell `T?.Type` from `T.Type?`. */
    if (want->flags & SDK_PARAM_METATYPE) {
        if (t->kind != TC_TY_METATYPE) {
            fail(ctx, id, "no metatype", position, type);
            return;
        }
        uint8_t inner;
        t = bare(ctx, t->as.inner, &inner);
        optionals = (uint8_t)(optionals + inner);
    }
    ++positions;
    if (want->flags & (SDK_PARAM_VARIADIC | SDK_PARAM_PACK | SDK_PARAM_AUTOCLOSURE)) {
        ++hows[SKIPPED];
        return;
    }
    if (want->flags & SDK_PARAM_METATYPE) ++hows[METATYPE];
    ++hows[want->flags & SDK_PARAM_FUNCTION ? FUNCTION : want->flags & SDK_PARAM_TUPLE ? TUPLE
           : want->flags & (SDK_PARAM_GENERIC | SDK_PARAM_SELF) ? (t->kind == TC_TY_GEN_PARAM ? PARAMETER : PARAMETER_AS_TYPE)
           : want->nominal != SDK_NONE ? TYPE : UNNAMED];
    if (optionals != want->optionals) fail(ctx, id, "optionals", position, type);
    else if (want->flags & SDK_PARAM_FUNCTION) {
        if (t->kind != TC_TY_FUNC) fail(ctx, id, "no function", position, type);
        else if (t->as.func.param_count != want->function_params) fail(ctx, id, "function parameters", position, type);
    } else if (want->flags & SDK_PARAM_TUPLE) {
        if (t->kind != TC_TY_TUPLE && !(t->kind == TC_TY_PRIM && t->as.prim == TC_PRIM_VOID)) fail(ctx, id, "no tuple", position, type);
    } else if (want->flags & (SDK_PARAM_GENERIC | SDK_PARAM_SELF)) {
        /* `where Self.Index == Int` makes it a type, so all that counts here is that it is known. */
        if (tc_type_has_unknown(ctx, t, 0)) fail(ctx, id, "no parameter", position, type);
    } else if (want->nominal != SDK_NONE && tc_image_decl_of_type(ctx, t) != want->nominal) {
        SdkDecl other;
        char what[256];
        snprintf(what, sizeof(what), "#%u, not %s #%u", tc_image_decl_of_type(ctx, t), sdk_decl(tc_image(ctx), want->nominal, &other) ? other.name : "", want->nominal);
        fail(ctx, id, what, position, type);
    }
}

static void check_decl(TcContext *ctx, SdkDeclId id) {
    SdkImage *sdk = tc_image(ctx);
    SdkDecl d;
    if (!sdk_decl(sdk, id, &d)) return;
    const TcFuncParamInfo *params;
    uint32_t count;
    TcType *result;
    bool unknown;
    const TcMemberDef *m = tc_image_member(ctx, id);
    if (m) {
        params = m->params;
        count = m->param_count;
        result = m->ret_type ? m->ret_type : m->type;
        unknown = m->not_known;
        if (m->image_id != id || m->origin != TC_ORIGIN_IMAGE || m != tc_image_member(ctx, id))
            fail(ctx, id, "the entry", UINT32_MAX, NULL);
    } else {
        TcSymbol *sym = tc_image_symbol(ctx, id);
        if (!sym) return;
        params = sym->params;
        count = sym->param_count;
        result = sym->ret_type;
        unknown = sym->not_known;
        if (sym->image_id != id || sym->origin != TC_ORIGIN_IMAGE || sym != tc_image_symbol(ctx, id))
            fail(ctx, id, "the entry", UINT32_MAX, NULL);
    }
    ++compared;
    SdkSignature sig;
    if (unknown) {
        ++not_known;
        if (getenv("SHOW_NOT_KNOWN")) {
            SdkDecl owner;
            printf("NOT KNOWN %s #%u%s of %s:", d.name, id, d.flags & SDK_DECL_GENERICS_UNKNOWN ? " (generics)" : "",
                   sdk_decl(sdk, d.nominal, &owner) ? owner.name : "-");
            for (uint32_t i = 0; i < count; ++i) printf(" %s,", tc_ty_str(ctx, params[i].type));
            printf(" -> %s\n", result ? tc_ty_str(ctx, result) : "none");
        }
        return;
    }
    if (d.flags & SDK_DECL_FROM_CLANG && d.kind == DECL_ENUM_CASE) {
        ++cases;
        return;
    }
    /* Crossed: the signature of the next one with as many parameters. Nearly all have to fail. */
    SdkDeclId other = id;
    if (crossed) {
        do ++other;
        while (other <= sdk_decl_count(sdk) && !(sdk_signature(sdk, other, &sig) && sig.param_count == count));
        if (other > sdk_decl_count(sdk)) return;
    }
    if (!sdk_signature(sdk, other, &sig)) {
        fail(ctx, id, "no signature", UINT32_MAX, NULL);
        return;
    }
    if (sig.param_count != count) {
        fail(ctx, id, "parameter count", UINT32_MAX, NULL);
        return;
    }
    for (uint32_t i = 0; i < count; ++i) compare(ctx, id, i, &sig.params[i], params[i].type);
    if (d.kind != DECL_INIT && d.kind != DECL_ENUM_CASE && result) compare(ctx, id, count, &sig.result, result);
}

/* Reads every overload of an operator that a file with these imports sees. */
static uint32_t read_operator(TcContext *ctx, const char *name) {
    SdkIds ids = sdk_operator_functions(tc_image(ctx), sv_from_cstr(name));
    uint32_t n = 0;
    for (uint32_t i = 0; i < ids.count; ++i)
        if (tc_image_sees(ctx, ids.ids[i]) && (tc_image_member(ctx, ids.ids[i]) || tc_image_symbol(ctx, ids.ids[i]))) ++n;
    return n;
}

static uint32_t read_first(TcContext *ctx, const char *what) {
    TcSymbol *out[64];
    if (!strcmp(what, "Int")) return tc_image_typedef(ctx, sdk_find_nominal(tc_image(ctx), sv_from_cstr("Swift"), sv_from_cstr("Int"))) != TC_NO_INDEX;
    if (!strcmp(what, "print")) return tc_image_functions(ctx, sv_from_cstr("print"), out, 64);
    return read_operator(ctx, what);
}

/* Each in a fresh context, then again in the same one. */
static void first_uses(SdkImage *sdk, const char *import) {
    static const char *const uses[] = {"Int", "print", "+", "=="};
    for (size_t i = 0; i < sizeof(uses) / sizeof(*uses); ++i) {
        TcOptions opts = {.image = sdk};
        TcContext *ctx = tc_create(&opts);
        if (import) tc_add_import(ctx, sv_from_cstr(import));
        uint32_t types = ctx->typedef_count;
        clock_t start = clock();
        uint32_t n = read_first(ctx, uses[i]);
        clock_t middle = clock();
        (void)read_first(ctx, uses[i]);
        clock_t end = clock();
        printf("%-8s %-6s %5u declarations, %5u types, %8.3f ms, again %.3f ms\n", import ? import : "Swift", uses[i], n,
               ctx->typedef_count - types, 1000.0 * (double)(middle - start) / CLOCKS_PER_SEC,
               1000.0 * (double)(end - middle) / CLOCKS_PER_SEC);
        tc_destroy(ctx);
    }
}

/* Every name of a type or variable at top level, as a file with one more import sees it. */
static void ask_names(SdkImage *sdk, const char *import) {
    TcOptions opts = {.image = sdk};
    TcContext *ctx = tc_create(&opts);
    tc_add_import(ctx, sv_from_cstr(import));
    unsigned long types = 0, several = 0, variables = 0, several_variables = 0;
    for (SdkDeclId id = 1; id <= sdk_decl_count(sdk); ++id) {
        SdkDecl d;
        if (!sdk_decl(sdk, id, &d) || d.nominal || d.parent || !tc_image_sees(ctx, id)) continue;
        TcNameRef ref;
        bool known = tc_image_library_type(ctx, sv_from_cstr(d.name), &ref);
        if (tc_image_typedef(ctx, id) != TC_NO_INDEX) {
            ++types;
            if (!known) fail(ctx, id, "the type is not found", UINT32_MAX, NULL);
            if (known && ref.tid == TC_NO_INDEX && ++several && several <= 12) printf("  several types %s\n", d.name);
        } else if (d.kind == DECL_VAR || d.kind == DECL_LET) {
            const TcSymbol *sym = tc_image_variable(ctx, sv_from_cstr(d.name));
            ++variables;
            SdkDecl got;
            /* That of a header is hidden by the Swift one of the module. */
            bool hidden = sym && sym->image_id != id && d.flags & SDK_DECL_FROM_CLANG && sdk_decl(sdk, sym->image_id, &got) &&
                          got.module == d.module && !(got.flags & SDK_DECL_FROM_CLANG);
            if (!sym || (sym->image_id != id && sym->image_id && !hidden)) fail(ctx, id, "the variable is not found", UINT32_MAX, NULL);
            else if (!sym->image_id && ++several_variables && several_variables <= 12) printf("  several variables %s\n", d.name);
        }
    }
    printf("%s: %lu types, %lu with several of the name; %lu variables, %lu with several; %lu failures\n", import, types,
           several, variables, several_variables, failures);
    tc_destroy(ctx);
}

int main(int argc, char **argv) {
    if (argc < 2) return 2;
    char err[256];
    SdkImage *sdk = sdk_image_open(argv[1], err, sizeof(err));
    if (!sdk) {
        fprintf(stderr, "%s\n", err);
        return 2;
    }
    const char *module = argc > 2 ? argv[2] : "Swift";
    crossed = argc > 3 && !strcmp(argv[3], "crossed");
    if (!strcmp(module, "first")) {
        first_uses(sdk, NULL);
        first_uses(sdk, "SwiftUI");
        sdk_image_close(sdk);
        return 0;
    }
    SdkModuleId only = strcmp(module, "all") ? sdk_find_module(sdk, sv_from_cstr(module)) : SDK_NONE;
    if (!strcmp(module, "names")) {
        static const char *const imports[] = {"Swift", "Foundation", "SwiftUI", "UIKit"};
        for (size_t i = 0; i < sizeof(imports) / sizeof(*imports); ++i) ask_names(sdk, imports[i]);
        sdk_image_close(sdk);
        return failures != 0;
    }
    TcOptions opts = {.image = sdk};
    TcContext *ctx = tc_create(&opts);
    clock_t start = clock();
    for (SdkDeclId id = 1; id <= sdk_decl_count(sdk); ++id) {
        SdkDecl d;
        if (sdk_decl(sdk, id, &d) && (only == SDK_NONE || d.module == only)) check_decl(ctx, id);
    }
    printf("%s: %lu declarations, %lu positions, %lu not known, %lu failures, %.0f ms\n", module, compared, positions,
           not_known, failures, 1000.0 * (double)(clock() - start) / CLOCKS_PER_SEC);
    for (int i = 0; i < HOWS; ++i) printf("  %-30s %lu\n", how_names[i], hows[i]);
    if (cases) printf("  %-30s %lu\n", "imported cases, not compared", cases);
    tc_destroy(ctx);
    sdk_image_close(sdk);
    return failures != 0;
}
