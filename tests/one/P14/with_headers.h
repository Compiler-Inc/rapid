/*
 * with_headers.h: tl_class.c and tl_sig_foreign.c once more, with an own answer to "what does the header say": the test
 * library is written in Swift, so it has no header. The records are what the SDK image states for probe/e_objc.h.
 */
#ifndef RAPIDC_P14_WITH_HEADERS_H
#define RAPIDC_P14_WITH_HEADERS_H

#include "sdk_image.h"
#include "tl_priv.h"

static const struct SdkForeign *test_foreign(OneCx *cx, const Dcl *d);
#define dcl_foreign test_foreign
#include "../../../one/tl_class.c"
#include "../../../one/tl_sig_foreign.c"
#undef dcl_foreign

typedef struct FromHeader { const char *type, *name; SdkForeign says; } FromHeader;

#define FAILS SDK_FOREIGN_ERROR_PARAM
#define ASYNC SDK_FOREIGN_ASYNC_OF_HANDLER
static const FromHeader from_header[] = {
    {"", "c_cf_ret", {.flags = SDK_FOREIGN_RETAINED}},
    {"", "CMyCopyThing", {.flags = SDK_FOREIGN_RETAINED}},
    {"", "c_ret", {.flags = SDK_FOREIGN_RETAINED}},
    {"", "KName", {.kind = SDK_FOREIGN_NEWTYPE}},
    {"", "W16", {.kind = SDK_FOREIGN_NEWTYPE, .size = 2, .align = 2}},
    {"", "F4", {.kind = SDK_FOREIGN_STRUCT, .size = 16, .align = 4}},
    {"", "F5", {.kind = SDK_FOREIGN_STRUCT, .size = 20, .align = 4}},
    {"", "DF", {.kind = SDK_FOREIGN_STRUCT, .size = 16, .align = 8}},
    {"", "V2", {.kind = SDK_FOREIGN_STRUCT, .size = 32, .align = 16}},
    {"", "VD", {.kind = SDK_FOREIGN_STRUCT, .size = 16, .align = 8}},
    {"", "V3", {.kind = SDK_FOREIGN_STRUCT, .size = 16, .align = 16}},
    {"", "UF", {.kind = SDK_FOREIGN_UNION, .size = 12, .align = 4}},
    {"", "UI", {.kind = SDK_FOREIGN_UNION, .size = 4, .align = 4}},
    {"", "BF", {.kind = SDK_FOREIGN_STRUCT, .size = 8, .align = 4}},
    {"", "AL", {.kind = SDK_FOREIGN_STRUCT, .size = 32, .align = 16}},
    {"", "NF", {.kind = SDK_FOREIGN_STRUCT, .size = 16, .align = 4}},
    {"", "NFP", {.kind = SDK_FOREIGN_STRUCT, .size = 8, .align = 4}},
    {"", "H2", {.kind = SDK_FOREIGN_STRUCT, .size = 4, .align = 2}},
    {"", "VI", {.kind = SDK_FOREIGN_STRUCT, .size = 32, .align = 16}},
    {"", "VM", {.kind = SDK_FOREIGN_STRUCT, .size = 16, .align = 8}},
    {"", "C3", {.kind = SDK_FOREIGN_STRUCT, .size = 3, .align = 1}},
    {"", "M4", {.kind = SDK_FOREIGN_STRUCT, .size = 64, .align = 16}},
    {"", "KEnum", {.kind = SDK_FOREIGN_ENUM, .size = 8, .align = 8}},
    {"", "E8", {.kind = SDK_FOREIGN_ENUM, .size = 1, .align = 1}},
    {"", "NO", {.kind = SDK_FOREIGN_UNION, .size = 8, .align = 4}},
    {"OBase", "init(path:)", {.selector = "initWithPath:error:", .flags = FAILS, .error_param = 1}},
    {"OBase", "init(number:)", {.selector = "baseWithNumber:", .flags = SDK_FOREIGN_FACTORY}},
    {"OBase", "save", {.selector = "save:error:", .flags = FAILS, .error_param = 1}},
    {"OBase", "load", {.selector = "loadAndReturnError:", .flags = FAILS}},
    {"OBase", "fetch", {.selector = "fetchWithCompletionHandler:", .flags = ASYNC}},
    {"OBase", "wait", {.selector = "waitWithCompletionHandler:", .flags = ASYNC}},
    /* Implicit ownership attributes from the header, except for initThing: whose family is none. */
    {"OBase", "copyThing", {.selector = "copyThing", .flags = SDK_FOREIGN_RETAINED}},
    {"OBase", "newThing", {.selector = "newThing", .flags = SDK_FOREIGN_RETAINED}},
    {"OBase", "mutableCopyThing", {.selector = "mutableCopyThing", .flags = SDK_FOREIGN_RETAINED}},
    {"OBase", "initThing", {.selector = "initThing:"}},
    {"OBase", "inner", {.selector = "inner", .flags = SDK_FOREIGN_POINTER_SEEN | SDK_FOREIGN_INNER_POINTER}},
    {"OBase", "utf", {.selector = "utf", .flags = SDK_FOREIGN_POINTER_SEEN}},
    {"OBase", "retd", {.selector = "retd", .flags = SDK_FOREIGN_RETAINED}},
    {"OBase", "selfeat", {.selector = "selfeat", .flags = SDK_FOREIGN_CONSUMES_SELF}},
    {"Blk", "load", {.selector = "load:completionHandler:", .flags = ASYNC, .handler_param = 1}},
    {"Blk", "save", {.selector = "save:completionHandler:", .flags = ASYNC, .handler_param = 1}},
};

static bool same_label(OneCx *cx, const Dcl *d, const char *name) {
    const DclParam *params;
    uint32_t count;
    if (d->kind != DCL_INIT) return sv_eq_cstr(d->name, name);
    return dcl_params(cx, d, &params, &count) && count &&
           !strcmp(one_printf(cx->arena, "init(%.*s:)", (int)params[0].label.len, params[0].label.ptr), name);
}

static const struct SdkForeign *test_foreign(OneCx *cx, const Dcl *d) {
    StrView module = dcl_module_of(d)->name, type = d->parent && d->parent->kind != DCL_MODULE ? d->parent->name : sv_empty();
    bool object = d->kind == DCL_CLASS || d->kind == DCL_PROTOCOL;
    if (!sv_eq_cstr(module, "Imported")) {
        static const SdkForeign other_class = {.kind = SDK_FOREIGN_OBJC_CLASS};
        return object && (sv_eq_cstr(module, "ObjectiveC") || sv_eq_cstr(module, "Foundation") ||
                          sv_eq_cstr(module, "CoreFoundation"))
                   ? &other_class : NULL;
    }
    for (size_t i = 0; i < sizeof from_header / sizeof *from_header; i++) {
        if (sv_eq_cstr(type, from_header[i].type) && same_label(cx, d, from_header[i].name)) return &from_header[i].says;
    }
    SdkForeign *f = ONE_NEW(cx->arena, SdkForeign);
    f->kind = object ? SDK_FOREIGN_OBJC_CLASS : d->kind == DCL_STRUCT ? SDK_FOREIGN_STRUCT : SDK_FOREIGN_OBJC_METHOD;
    f->selector = one_printf(cx->arena, "%.*s", (int)d->name.len, d->name.ptr);
    return f;
}

#endif /* RAPIDC_P14_WITH_HEADERS_H */
