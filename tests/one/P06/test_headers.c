/* What a C header becomes is what the stock compiler shows for it (headers/<name>.txt, written by
 * swift-synthesize-interface), and its layouts are those of clang (checked when this file is compiled).
 * usage: test_headers [folder of the SDK] */
#include "modules.h"

#include "cbody.h"
#include "dcl_headers_int.h"
#include "dcl_image.h"
#include "../sdk/sdk_image.h"
#include "../sdk/sdk_image_ast.h"
#include "../sdk/sdk_image_format.h"

#include <ctype.h>
#include <mach-o/loader.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

#define FOLDER "tests/one/P06/headers"
#define NEWEST "/Applications/Xcode.app/Contents/Developer/Platforms/iPhoneSimulator.platform/Developer/SDKs/iPhoneSimulator.sdk"

static const char *sdk = NEWEST;

static const char *mac_image;                 /* --show: everything is read for macOS, with the types of this image */

static OneCx *open_header(const char *header, const char *const *maps, uint32_t map_count, const char *text) {
    OneCx *cx = one_test_cx("App");
    const char *why = "";
    OneOptions *o = test_options(cx);
    o->language_mode = 6;
    o->sdk_path = sdk;
    o->target = "arm64-apple-ios26.0-simulator";
    o->platform = PLATFORM_IOSSIMULATOR;
    o->min_os = 26 << 16;
    if (mac_image) {
        o->target = "arm64-apple-macosx14.0";
        o->platform = PLATFORM_MACOS;
        o->min_os = 14 << 16;
        o->sdk_image_path = mac_image;
    }
    o->bridging_header = header;
    o->module_maps = maps;
    o->module_map_count = map_count;
    cx->module->opening = cx;
    cx->module->files = ONE_NEW_N(cx->module->arena, OneFile, 1);
    cx->module->file_count = 1;
    cx->module->files[0] = (OneFile){.path = "/x/App.swift", .source = test_parse(cx, "App.swift", text)};
    if (mac_image) CHECK(dcl_open_images(cx));
    else if (!CHECK(dcl_add_prelude(cx, p06_prelude, sizeof p06_prelude - 1, &why))) fprintf(stderr, "    %s\n", why);
    CHECK(dcl_add_headers(cx));
    CHECK(dcl_add_names(cx, cx->module->files[0].source, 0));
    CHECK(dcl_add_members(cx, cx->module->files[0].source, 0));
    show_refusals(cx, header ? header : maps[0]);
    return cx;
}

/* ---- Text against text ---- */

typedef ONE_VEC(const char *) Blocks;

/* One entry for each declaration at top level, with its members, without spaces at the front, comments and imports. */
static void split_blocks(Arena *arena, StrView text, Blocks *out) {
    OneText block = {.arena = arena};
    int depth = 0;
    for (const char *p = text.ptr, *end = p + text.len, *nl; p < end; p = nl + 1) {
        nl = memchr(p, '\n', (size_t)(end - p));
        if (!nl) nl = end;
        while (p < nl && *p == ' ') p++;
        const uint32_t n = (uint32_t)(nl - p);
        const bool skip = !n || (n > 1 && !memcmp(p, "//", 2)) || (n > 6 && !memcmp(p, "import", 6)) ||
                          (n > 9 && !memcmp(p, "@_exported", 10)) || (n > 10 && !memcmp(p, "@available", 10)) ||
                          sv_starts_with_cstr(sv_make(p, n), HD_MIRRORED);
        if (skip) continue;
        one_text(&block, "%.*s\n", (int)n, p);
        if (p[n - 1] == '{') depth++;
        if (p[0] == '}') depth--;
        if (depth) continue;
        *ONE_PUSH(arena, out) = one_printf(arena, "%.*s", (int)block.count, block.items);
        block.count = 0;
    }
}

/* The mark "repeated 8 times" behind an element is short for a tuple of eight. */
static StrView spelled_out(Arena *arena, StrView text) {
    static const char mark[] = " /* ... repeated ", tail[] = " times ... */";
    OneText out = {.arena = arena};
    const char *p = text.ptr, *end = p + text.len;
    for (const char *at; (at = memmem(p, (size_t)(end - p), mark, sizeof mark - 1)) != NULL;) {
        const char *element = at;
        for (int depth = 0; depth || element[-1] != '('; element--) depth += (element[-1] == ')') - (element[-1] == '(');
        char *rest;
        const unsigned long count = strtoul(at + sizeof mark - 1, &rest, 10);
        one_text_sv(&out, sv_make(p, (uint32_t)(at - p)));
        for (unsigned long i = 1; i < count; i++) one_text(&out, ", %.*s", (int)(at - element), element);
        p = rest + sizeof tail - 1;
    }
    one_text_sv(&out, sv_make(p, (uint32_t)(end - p)));
    return sv_make(out.items, out.count);
}

/* Without `cType: "..."`, which the stock compiler shows where the Swift type does not say everything, and without
 * comments, which may stand in front of any declaration. */
static StrView plain_text(Arena *arena, StrView text) {
    static const char mark[] = "@convention(c, cType: \"";
    OneText out = {.arena = arena};
    for (const char *p = text.ptr, *end = p + text.len, *next; p < end; p = next) {
        if (end - p > 2 && !memcmp(p, "/*", 2) && p > text.ptr && (p[-1] == '\n' || p[-1] == ' ') && (p[2] == '*' || p[2] == '!')) {
            next = memmem(p, (size_t)(end - p), "*/", 2);
            next = next ? next + 2 : end;
        } else if ((size_t)(end - p) > sizeof mark && !memcmp(p, mark, sizeof mark - 1)) {
            one_text(&out, "@convention(c)");
            next = strstr(p, "\")") + 2;
        } else {
            next = p + 1;
            one_text_sv(&out, sv_make(p, 1));
        }
    }
    return sv_make(out.items, out.count);
}

static int by_text(const void *a, const void *b) { return strcmp(*(const char *const *)a, *(const char *const *)b); }

static bool take_out(OneText *t, const char *what, const char *instead) {
    char *at = memmem(t->items, t->count, what, strlen(what));
    if (!at) return false;
    OneText out = {.arena = t->arena};
    one_text(&out, "%.*s%s%.*s", (int)(at - t->items), t->items, instead, (int)(t->items + t->count - at - strlen(what)), at + strlen(what));
    *t = out;
    return true;
}

/* Everything we say the stock compiler says too, and `missing` is what it says and we do not. */
static void against_stock(const char *name, uint32_t missing) {
    char header[512];
    snprintf(header, sizeof header, FOLDER "/%s.h", name);
    OneCx *cx = open_header(header, NULL, 0, "let a = 1\n");
    const DclMod *mod = dcl_mod_named(cx, sv_from_cstr("__ObjC"), false);
    StrView text = sv_empty();
    uint32_t left;
    const char *first;
    if (!CHECK(dcl_header_text(mod, &text, &left, &first))) return;
    FILE *f = fopen(one_printf(cx->arena, FOLDER "/%s.txt", name), "rb");
    if (!CHECK(f != NULL)) return;
    OneText stock = {.arena = cx->arena};
    char buffer[4096];
    for (size_t n; (n = fread(buffer, 1, sizeof buffer, f)) > 0;) one_text_sv(&stock, sv_make(buffer, (uint32_t)n));
    fclose(f);
    Blocks ours = {0}, theirs = {0};
    OneText plain = {.arena = cx->arena};                            /* `Swift.String`: ours says which String */
    one_text_sv(&plain, text);
    while (take_out(&plain, "Swift.", "")) { }
    while (take_out(&plain, HD_NATURAL, "")) { }
    split_blocks(cx->arena, sv_make(plain.items, plain.count), &ours);
    split_blocks(cx->arena, spelled_out(cx->arena, plain_text(cx->arena, sv_make(stock.items, stock.count))), &theirs);
    qsort(ours.items, ours.count, sizeof *ours.items, by_text);
    qsort(theirs.items, theirs.count, sizeof *theirs.items, by_text);
    uint32_t absent = 0;
    for (uint32_t i = 0, k = 0; i < ours.count || k < theirs.count;) {
        const int order = i == ours.count ? 1 : k == theirs.count ? -1 : strcmp(ours.items[i], theirs.items[k]);
        if (order < 0 && !CHECK(!"the stock compiler shows it differently")) fprintf(stderr, "ours:   %s", ours.items[i]);
        if (order > 0 && ++absent && getenv("P06_SHOW")) fprintf(stderr, "absent: %s", theirs.items[k]);
        i += order <= 0;
        k += order >= 0;
    }
    printf("%s: %u declarations, %u of the stock compiler's not imported; %u left out, first: %s\n", name, ours.count, absent, left,
           first ? first : "-");
    CHECK(absent == missing || missing == UINT32_MAX);
    one_test_cx_free(cx);
}

/* ---- Facts ---- */

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Weverything"
#include "headers/names.h"
#include "headers/types.h"
#include "headers/edges.h"
#pragma clang diagnostic pop

static const Dcl *top_named(OneCx *cx, const char *name) {
    DclVec found = {0};
    if (!dcl_lookup_top(cx, dcl_rec(dcl_this_module(cx))->mod->files.items[0], sv_from_cstr(name), false, &found) || !found.count) return NULL;
    return found.items[0];
}

static const SdkForeign *facts_of(OneCx *cx, const char *type, const char *name) {
    static const SdkForeign none = {0};
    const Dcl *d = top_named(cx, type);
    DclList members;
    if (d && name) d = dcl_lookup(cx, d, sv_from_cstr(name), &members) && members.count ? members.items[0] : NULL;
    const SdkForeign *f = d ? dcl_foreign(cx, d) : NULL;
    if (!CHECK(f != NULL)) fprintf(stderr, "    no facts: %s.%s\n", type, name ? name : "-");
    return f ? f : &none;
}

#define SIZE_OF(TYPE, NAME) \
    CHECK(facts_of(cx, NAME, NULL)->size == sizeof(TYPE) && facts_of(cx, NAME, NULL)->align == _Alignof(TYPE))
#define OFFSET_OF(TYPE, NAME, FIELD) CHECK(facts_of(cx, NAME, #FIELD)->offset == offsetof(TYPE, FIELD))

static void layouts(void) {
    OneCx *cx = open_header(FOLDER "/names.h", NULL, 0, "let a = 1\n");
    SIZE_OF(struct Point, "Point"); SIZE_OF(Size, "Size"); SIZE_OF(Node, "Node"); SIZE_OF(struct Bits, "Bits");
    SIZE_OF(struct Tail, "Tail"); SIZE_OF(union Value, "Value"); SIZE_OF(struct Packed, "Packed");
    SIZE_OF(struct Aligned, "Aligned"); SIZE_OF(struct Tight, "Tight"); SIZE_OF(enum Mode, "Mode"); SIZE_OF(enum Color, "Color");
    SIZE_OF(enum Wide, "Wide"); SIZE_OF(struct Nothing, "Nothing");
    OFFSET_OF(struct Point, "Point", y); OFFSET_OF(struct Node, "Node", raw); OFFSET_OF(struct Node, "Node", at);
    OFFSET_OF(struct Node, "Node", color); OFFSET_OF(struct Packed, "Packed", i); OFFSET_OF(struct Tight, "Tight", d);
    struct Bits bits;
    memset(&bits, 0, sizeof bits);
    bits.d = 1;
    const SdkForeign *d = facts_of(cx, "Bits", "d");
    CHECK((d->flags & SDK_FOREIGN_BITFIELD) && d->bits == 40 && (((unsigned char *)&bits)[d->offset / 8] >> d->offset % 8 & 1));
    one_test_cx_free(cx);
    cx = open_header(FOLDER "/types.h", NULL, 0, "let a = 1\n");
    SIZE_OF(struct Bf, "Bf"); SIZE_OF(Outer, "Outer"); SIZE_OF(Un, "Un"); SIZE_OF(struct Pk, "Pk");
    SIZE_OF(struct Pp, "Pp"); SIZE_OF(Arr, "Arr"); SIZE_OF(struct Rec, "Rec");
    OFFSET_OF(struct Bf, "Bf", w); OFFSET_OF(struct Pp, "Pp", d);
    /* The alignment is that of the alias; Swift sees the record behind it (MemoryLayout<Al>.alignment is 1). */
    CHECK(facts_of(cx, "Al", NULL)->size == 1 && facts_of(cx, "Al", NULL)->align == 1);
    one_test_cx_free(cx);
}

#define INTEGER(NAME) CHECK(facts_of(cx, #NAME, NULL)->value_kind == 1 && facts_of(cx, #NAME, NULL)->int_value == (int64_t)(NAME))
#define REAL(NAME) CHECK(facts_of(cx, #NAME, NULL)->value_kind == 2 && facts_of(cx, #NAME, NULL)->float_value == (double)(NAME))
#define TEXT(NAME) CHECK_STR(facts_of(cx, #NAME, NULL)->str_value, NAME)

/* What could be laid out wrong without anybody noticing. */
static void edge_layouts(void) {
    OneCx *cx = open_header(FOLDER "/edges.h", NULL, 0, "let a = 1\n");
    SIZE_OF(struct UsesUna, "UsesUna"); SIZE_OF(struct UsesBig, "UsesBig"); SIZE_OF(enum Tiny, "Tiny"); SIZE_OF(struct HasTiny, "HasTiny");
    SIZE_OF(struct ZeroBits, "ZeroBits"); SIZE_OF(struct ZeroBits2, "ZeroBits2"); SIZE_OF(struct ShortBits, "ShortBits");
    SIZE_OF(struct LongBits, "LongBits"); SIZE_OF(struct Anon, "Anon"); SIZE_OF(union UB, "UB"); SIZE_OF(struct ArrA, "ArrA");
    SIZE_OF(struct BoolBits, "BoolBits"); SIZE_OF(struct BB2, "BB2"); SIZE_OF(enum Big64, "Big64"); SIZE_OF(enum BigNeg, "BigNeg");
    SIZE_OF(enum U64, "U64"); SIZE_OF(struct HM, "HM");
    OFFSET_OF(struct UsesUna, "UsesUna", v); OFFSET_OF(struct UsesBig, "UsesBig", v); OFFSET_OF(struct HasTiny, "HasTiny", c);
    OFFSET_OF(struct Anon, "Anon", b); OFFSET_OF(struct Anon, "Anon", e); OFFSET_OF(struct Anon, "Anon", f);
    OFFSET_OF(struct ArrA, "ArrA", c); OFFSET_OF(struct ZeroBits, "ZeroBits", b); OFFSET_OF(struct ShortBits, "ShortBits", c);
    OFFSET_OF(struct BB2, "BB2", c);
#define BIT_OF(TYPE, NAME, FIELD) do { \
        union { TYPE s; unsigned char bytes[sizeof(TYPE)]; } u; \
        memset(&u, 0, sizeof u); \
        u.s.FIELD = 1; \
        const uint32_t at = facts_of(cx, NAME, #FIELD)->offset; \
        CHECK(at / 8 < sizeof(TYPE) && (u.bytes[at / 8] >> at % 8 & 1)); \
    } while (0)
    BIT_OF(struct ZeroBits2, "ZeroBits2", b); BIT_OF(struct ShortBits, "ShortBits", a); BIT_OF(struct ShortBits, "ShortBits", b);
    BIT_OF(struct LongBits, "LongBits", a); BIT_OF(struct LongBits, "LongBits", b); BIT_OF(struct LongBits, "LongBits", c);
    BIT_OF(struct BoolBits, "BoolBits", b); BIT_OF(struct BoolBits, "BoolBits", c); BIT_OF(struct BB2, "BB2", b);
    INTEGER(NegChar); INTEGER(NotHex); INTEGER(InvOct); INTEGER(SizeofExpr); INTEGER(NegSize); INTEGER(Cond); INTEGER(HexSh);
    INTEGER(Oct); INTEGER(Bin); INTEGER(U1); INTEGER(Big64A); INTEGER(BigNegA); INTEGER(BigNegB); INTEGER(Char1B); INTEGER(U64Max);
    INTEGER(MixUL);
    one_test_cx_free(cx);
}

/* headers/<name>.values: what a program of the stock compiler prints for each constant, or ERROR if it cannot use it.
 * What we have is the same; the constants that we do not have are counted by against_stock. */
static void against_values(const char *name) {
    char header[512];
    snprintf(header, sizeof header, FOLDER "/%s.h", name);
    OneCx *cx = open_header(header, NULL, 0, "let a = 1\n");
    FILE *f = fopen(one_printf(cx->arena, FOLDER "/%s.values", name), "rb");
    if (!CHECK(f != NULL)) return;
    char line[512], constant[128], type[64];
    uint32_t compared = 0;
    int at;
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\n")] = '\0';
        if (sscanf(line, "%127s %63s %n", constant, type, &at) < 2) continue;
        const Dcl *d = top_named(cx, constant);
        const SdkForeign *c = d ? dcl_foreign(cx, d) : NULL;
        if (!strcmp(type, "ERROR") && !CHECK(!d)) fprintf(stderr, "    %s cannot be used\n", constant);
        if (!c || !c->value_kind) continue;
        const char *shown = ty_str(cx, dcl_type(cx, d)), *text = line + at;
        const char *raw = strstr(text, "(rawValue: ");
        bool same = !strcmp(shown, one_printf(cx->arena, "%s.%s", raw ? "__ObjC" : "Swift", type));
        if (raw) same &= (uint64_t)c->int_value == strtoull(raw + 11, NULL, 10) || c->int_value == strtoll(raw + 11, NULL, 10);
        else if (!strcmp(type, "Bool")) same &= c->int_value == !strcmp(text, "true");
        else if (c->value_kind == 1 && type[0] == 'U') same &= (uint64_t)c->int_value == strtoull(text, NULL, 10);
        else if (c->value_kind == 1) same &= c->int_value == strtoll(text, NULL, 10);
        else if (c->value_kind == 2) same &= !strcmp(type, "Float") ? (float)c->float_value == strtof(text, NULL) : c->float_value == strtod(text, NULL);
        else if (!strchr(text, '\\')) same &= !strcmp(text, one_printf(cx->arena, "\"%s\"", c->str_value));
        if (!CHECK(same)) fprintf(stderr, "    stock %s, ours %s %lld %g %s\n", line, shown, (long long)c->int_value, c->float_value, c->str_value);
        compared++;
    }
    fclose(f);
    printf("%s: %u values compared\n", name, compared);
    one_test_cx_free(cx);
}

static void values(void) {
    OneCx *cx = open_header(FOLDER "/names.h", NULL, 0, "let a = 1\n");
    INTEGER(COUNT); INTEGER(BIG); INTEGER(HUGE_ONE); INTEGER(ALL_BITS); INTEGER(NEGATIVE); INTEGER(INVERTED); INTEGER(CAST);
    INTEGER(SHIFTED); INTEGER(SUM); INTEGER(BOTH); INTEGER(COMPARED); INTEGER(answer); INTEGER(small); INTEGER(Blue);
    INTEGER(kLooser); INTEGER(kWide);
    REAL(RATIO); REAL(RATIO_F); REAL(pi_ish); REAL(half);
    TEXT(TITLE); TEXT(TITLE_NL);
    CHECK(facts_of(cx, "Mode", "auto")->int_value == ModeAuto && facts_of(cx, "Mode", "auto")->kind == SDK_FOREIGN_ENUM_CASE);
    CHECK_STR(facts_of(cx, "Mode", "auto")->c_name, "ModeAuto");
    CHECK(facts_of(cx, "Side", NULL)->flags & SDK_FOREIGN_FROZEN_ENUM);
    CHECK(!(facts_of(cx, "Mode", NULL)->flags & SDK_FOREIGN_FROZEN_ENUM));
    CHECK(!(top_named(cx, "Point")->flags & DCL_F_RESILIENT) && !(top_named(cx, "Mode")->flags & DCL_F_RESILIENT));
    const Dcl *add = top_named(cx, "add"), *twice_ = top_named(cx, "twice");
    CHECK(dcl_reach(cx, add) == DCL_C && dcl_reach(cx, twice_) == DCL_INLINE_C);
    CHECK(dcl_isolation(cx, add).kind == DCL_ISO_NONE);
    CHECK_STR(dcl_foreign(cx, add)->c_name, "add");
    CHECK_STR(dcl_foreign(cx, add)->c_type, "int (int, int)");
    CHECK_STR(facts_of(cx, "thing", NULL)->c_name, "renamed_thing");
    CHECK_STR(facts_of(cx, "labelled", NULL)->c_name, "labelled_v2");
    CHECK_STR(facts_of(cx, "message", NULL)->c_type, "const char *");
    CHECK_STR(facts_of(cx, "fixed_message", NULL)->c_type, "const char *const");
    CHECK_STR(facts_of(cx, "Node", "raw")->c_type, "unsigned char[4]");
    CHECK_STR(ty_str(cx, dcl_type(cx, add)), "(Swift.Int32, Swift.Int32) -> Swift.Int32");
    CHECK_STR(dcl_foreign(cx, twice_)->c_body, "{ return v * 2; }");
    CHECK_STR(dcl_foreign(cx, twice_)->c_params, "v");
    /* A name that is nowhere may be one that was left out. */
    CHECK(!top_named(cx, "no_such_name"));
    one_test_cx_free(cx);
}

/* ---- C text ---- */

static const char *text_near(OneCx *cx, const char *near, const char *name, CbSpace space) {
    CbText text;
    const bool found = dcl_c_text(cx, top_named(cx, near), sv_from_cstr(name), space, &text);
    return found ? one_printf(cx->arena, "%u:%.*s", text.pack, (int)text.text.len, text.text.ptr) : "none";
}

static void c_text(void) {
    OneCx *cx = open_header(FOLDER "/names.h", NULL, 0, "let a = 1\n");
    CHECK_STR(text_near(cx, "twice", "", CB_ORDINARY), "0:static inline int twice(int v) { return v * 2; }");
    CHECK_STR(text_near(cx, "low", "add", CB_ORDINARY), "0:int add(int a, int b);");
    CHECK_STR(text_near(cx, "low", "uint8_t", CB_ORDINARY), "0:typedef unsigned char uint8_t;");
    CHECK_STR(text_near(cx, "low", "Point", CB_TAG), "0:struct Point { int x; double y; };");
    CHECK_STR(text_near(cx, "low", "Point", CB_ORDINARY), "none");
    CHECK_STR(text_near(cx, "low", "Tight", CB_TAG), "2:struct Tight { char c; int i; double d; };");
    CHECK_STR(text_near(cx, "low", "kLooser", CB_ORDINARY), "0:enum { kLoose = 7, kLooser = -1 };");
    const Dcl *near = top_named(cx, "twice");
    CHECK(dcl_c_decl(cx, near, sv_from_cstr("renamed_thing")) == top_named(cx, "thing"));
    CHECK(!dcl_c_decl(cx, near, sv_from_cstr("prints")));
    /* The parser of inline functions reads them. */
    static const char *const inlined[] = {"twice", "low", "nothing", "later"};
    for (size_t i = 0; i < sizeof inlined / sizeof inlined[0]; i++) {
        const CbBody *body = cb_parse(cx, top_named(cx, inlined[i]));
        if (!CHECK(body && body->root)) show_refusals(cx, inlined[i]);
    }
    /* What the pragmas in front of them say. */
    const CbBody *apart = cb_parse(cx, top_named(cx, "apart")), *fused = cb_parse(cx, top_named(cx, "fused"));
    const CbBody *loose = cb_parse(cx, top_named(cx, "loose"));
    CHECK(apart && apart->apart);
    CHECK(fused && !fused->apart);
    CHECK(loose && loose->root && !loose->apart);
    one_test_cx_free(cx);
}

static void contraction_scope(void) {
    OneCx *cx = one_test_cx("M");
    const ClangText text = {.text = sv_from_cstr(
        "\n#pragma STDC FP_CONTRACT OFF\n"
        "double local(double x) {\n#pragma STDC FP_CONTRACT ON\nreturn x*x+x; }\n"
        "double next(double x) { return x*x+x; }\n"
        "double mixed(double x) { double y = x*x+x; {\n#pragma STDC FP_CONTRACT ON\ny += x*x+x; } return y; }\n"
        "double strict(double x) {\n#pragma STDC FENV_ACCESS ON\nreturn x*x+x; }\n"
        "double after(double x) { return x*x+x; }\n"
        "#pragma clang fp reassociate(on)\n"
        "double reordered(double x) { return x*x+x; }\n"
        "#pragma STDC FP_CONTRACT ON\n"
        "double reset(double x) { return x*x+x; }\n")};
    CrReader *reader = cr_open(cx->arena, &text, "macos");
    static const struct { const char *name; CrFloat mode; } cases[] = {
        {"local", CR_FP_APART}, {"next", CR_FP_APART}, {"reordered", CR_FP_APART},
        {"mixed", CR_FP_APART}, {"strict", CR_FP_APART}, {"after", CR_FP_APART}, {"reset", CR_FP_FUSED},
    };
    for (size_t i = 0; i < sizeof cases / sizeof *cases; i++) {
        const CrDecl *d = cr_find(reader, sv_from_cstr(cases[i].name), false);
        if (!CHECK(d && d->has_body && d->fp == cases[i].mode)) fprintf(stderr, "    %s\n", cases[i].name);
    }
    one_test_cx_free(cx);
}

/* ---- A module that imports another one and has a bridging header ---- */

static char folder[] = "/tmp/p06.XXXXXX";

static void with_sibling(void) {
    static const char *const maps[] = {FOLDER "/module.modulemap"};
    static const TestFile lib[] = {{"/x/Lib.swift",
        "import names\npublic struct Track { public var at: Point; public var size: Size?; public init(at: Point) { self.at = at } }\n"
        "public func middle(_ t: Track, mode: Mode = .auto) -> Point { t.at }\n@inlinable public func doubled(_ n: Int32) -> Int32 { twice(n) }\n"}};
    static const TestFile app[] = {{"/x/App.swift", "import Lib\nlet p: Point\nlet s: S1\nlet t: Track\nlet m: Mode\n"}};
    const OneOptions plain = {.language_mode = 6, .platform = PLATFORM_IOSSIMULATOR, .sdk_path = sdk, .module_maps = maps, .module_map_count = 1};
    OneCx *made = test_open("Lib", &plain, lib, 1);
    const char *why = "", *path = one_printf(made->module->arena, "%s/Lib.module", folder);
    show_refusals(made, "Lib");
    if (!CHECK(module_image_write(made, path, &why))) fprintf(stderr, "    %s\n", why);
    OneOptions with = plain;
    with.module_images = &path;
    with.module_image_count = 1;
    with.bridging_header = FOLDER "/types.h";
    OneCx *used = test_open("App", &with, app, 1);
    show_refusals(used, "App");
    same_dump("Lib", dump_module(made, "Lib"), dump_module(used, "Lib"));
    same_dump("names", dump_module(made, "names"), dump_module(used, "names"));
    DclList top;
    CHECK(dcl_top_level(used, 0, &top) && top.count == 4);
    CHECK(!ty_known(dcl_type(used, top.items[0])));                       /* Lib does not hand its imports on */
    CHECK_STR(ty_str(used, dcl_type(used, top.items[1])), "__ObjC.S1");
    CHECK_STR(ty_str(used, dcl_type(used, top.items[2])), "Lib.Track");
    DclList at;
    const Dcl *track = dcl_find_type(used, "Lib", "Track");
    if (CHECK(track && dcl_lookup(used, track, sv_from_cstr("at"), &at) && at.count == 1)) {
        CHECK_STR(ty_str(used, dcl_type(used, at.items[0])), "names.Point");
    }
    one_test_cx_free(used);
    one_test_cx_free(made);
}

/* A header that a module map owns belongs to its module, also behind the include of a bridging header. */
static void owned_header(void) {
    static const char *const maps[] = {FOLDER "/module.modulemap"};
    OneCx *cx = open_header(FOLDER "/bridge.h", maps, 1, "import names\nlet p: Point\nlet q: Own\n");
    DclList top;
    CHECK(dcl_top_level(cx, 0, &top) && top.count == 2);
    CHECK_STR(ty_str(cx, dcl_type(cx, top.items[0])), "names.Point");
    CHECK_STR(ty_str(cx, dcl_type(cx, top.items[1])), "__ObjC.Own");
    one_test_cx_free(cx);
}

/* A name of the header that was left out does not turn into that of another module. */
static void left_out(void) {
    static const TestFile app[] = {{"/x/App.swift", "let a: Holder\nlet b: Known\nlet c: Double\n"}};
    const OneOptions with = {.language_mode = 6, .platform = PLATFORM_IOSSIMULATOR, .sdk_path = sdk, .bridging_header = FOLDER "/hiding.h"};
    OneCx *cx = test_open("App", &with, app, 1);
    show_refusals(cx, "left out");
    DclVec found = {0};
    const DclFile *file = dcl_rec(dcl_this_module(cx))->mod->files.items[0];
    CHECK(!dcl_lookup_top(cx, file, sv_from_cstr("Double"), true, &found));       /* a class of the header */
    CHECK_STR(dcl_why(cx, dcl_this_module(cx)), "`Double` of a C header: Objective-C without an image of the SDK");
    CHECK(!dcl_lookup_top(cx, file, sv_from_cstr("print"), false, &found));
    CHECK(!dcl_lookup_top(cx, file, sv_from_cstr("Holder"), true, &found));
    CHECK(dcl_lookup_top(cx, file, sv_from_cstr("Int"), true, &found) && found.count == 1);
    found.count = 0;
    CHECK(dcl_lookup_top(cx, file, sv_from_cstr("Known"), true, &found) && found.count == 1);
    one_test_cx_free(cx);
}

/* Maps that nobody names: in a folder for includes, and in a framework. */
static void found_maps(void) {
    static const char *const includes[] = {FOLDER}, *const frameworks[] = {FOLDER "/frameworks"};
    static const TestFile app[] = {{"/x/App.swift", "import names\nimport Shape\nlet p: Point\nlet q: Circle\nlet r: Drawing\n"}};
    const OneOptions with = {.language_mode = 6, .platform = PLATFORM_IOSSIMULATOR, .sdk_path = sdk, .bridging_header = FOLDER "/drawing.h",
                             .include_dirs = includes, .include_dir_count = 1,
                             .framework_dirs = frameworks, .framework_dir_count = 1};
    OneCx *cx = test_open("App", &with, app, 1);
    show_refusals(cx, "found maps");
    DclList top;
    CHECK(dcl_top_level(cx, 0, &top) && top.count == 3);
    CHECK_STR(ty_str(cx, dcl_type(cx, top.items[0])), "names.Point");
    CHECK_STR(ty_str(cx, dcl_type(cx, top.items[1])), "Shape.Circle");
    CHECK_STR(ty_str(cx, dcl_type(cx, top.items[2])), "__ObjC.Drawing");
    one_test_cx_free(cx);
}

/* A framework whose map does not have its module is said so, not passed over. */
static void broken_map(void) {
    static const char *const frameworks[] = {FOLDER "/frameworks"};
    OneCx *cx = one_test_cx("App");
    OneOptions *o = test_options(cx);
    if (sdk) o->sdk_path = sdk;
    o->platform = PLATFORM_IOSSIMULATOR;
    o->framework_dirs = frameworks;
    o->framework_dir_count = 1;
    CHECK(!dcl_add_map_module(cx, sv_from_cstr("Broken")));
    CHECK(cx->refusals.count == 1 && strstr(cx->refusals.items[0].text, "does not have the module"));
    one_test_cx_free(cx);
}

static void modulemap_variants(void) {
    char dir[] = "/tmp/one_p06_mm.XXXXXX";
    if (!CHECK(mkdtemp(dir) != NULL)) return;
    char hdr[256];
    snprintf(hdr, sizeof hdr, "%s/kit.h", dir);
    FILE *hf = fopen(hdr, "w");
    if (!CHECK(hf != NULL)) return;
    fputs("int mm_add(int a, int b);\n", hf);
    fclose(hf);
    static const struct { const char *name, *text, *want_err; } k_cases[] = {
        {"fw_explicit.modulemap", "// comment\nframework explicit module Kit {\n  umbrella header \"kit.h\"\n  export *\n}\n", NULL},
        {"priv_umbrella.modulemap", "module Kit {\n  private umbrella header \"kit.h\"\n  header \"kit.h\"\n  export *\n}\n", NULL},
        {"textual_priv.modulemap", "module Kit {\n  textual private header \"kit.h\"\n  header \"kit.h\"\n  export *\n}\n", NULL},
        {"bom.modulemap", "\xEF\xBB\xBFmodule Kit {\n  header \"kit.h\"\n  export *\n}\n", NULL},
        {"unclosed.modulemap", "module Kit {\n  header \"kit.h\"\n", "expected '}' to close module"},
        {"bad_mod.modulemap", "module Kit {\n  private foo\n}\n", "expected 'header' after header modifier"},
    };
    for (size_t i = 0; i < sizeof k_cases / sizeof k_cases[0]; i++) {
        OneCx *cx = one_test_cx("App");
        OneOptions *o = test_options(cx);
        if (sdk) o->sdk_path = sdk;
        o->platform = PLATFORM_MACOS;
        const char *mp = one_printf(cx->arena, "%s/%s", dir, k_cases[i].name);
        FILE *mf = fopen(mp, "wb");
        if (!CHECK(mf != NULL)) { one_test_cx_free(cx); continue; }
        fwrite(k_cases[i].text, 1, strlen(k_cases[i].text), mf);
        fclose(mf);
        const char *const maps[] = {mp};
        o->module_maps = maps;
        o->module_map_count = 1;
        const bool ok = dcl_add_map_module(cx, sv_from_cstr("Kit"));
        if (k_cases[i].want_err) {
            CHECK(!ok && cx->refusals.count == 1 && strstr(cx->refusals.items[0].text, k_cases[i].want_err) != NULL);
        } else {
            CHECK(ok && cx->refusals.count == 0 && dcl_mod_named(cx, sv_from_cstr("Kit"), false) != NULL);
        }
        (void)unlink(mp);
        one_test_cx_free(cx);
    }
    /* Comment-only modulemap parses cleanly with zero modules. */
    OneCx *cx = one_test_cx("App");
    OneOptions *o = test_options(cx);
    if (sdk) o->sdk_path = sdk;
    o->platform = PLATFORM_MACOS;
    const char *empty_mp = one_printf(cx->arena, "%s/empty.modulemap", dir);
    FILE *ef = fopen(empty_mp, "wb");
    if (CHECK(ef != NULL)) {
        fputs("// empty modulemap\n", ef);
        fclose(ef);
        const char *const maps[] = {empty_mp};
        o->module_maps = maps;
        o->module_map_count = 1;
        CHECK(dcl_add_map_module(cx, sv_from_cstr("Kit")) && cx->refusals.count == 0);
        (void)unlink(empty_mp);
    }
    one_test_cx_free(cx);
    (void)unlink(hdr);
    (void)rmdir(dir);
}

/* The image has the modules of the SDK: their headers are not read, whatever name the folder has. */
static void modules_of_the_image(void) {
    if (!sdk) return;
    const StrView name = sv_from_cstr("IOSurface");
    for (int with_image = 0; with_image < 2; with_image++) {
        OneCx *cx = one_test_cx("App");
        OneOptions *o = test_options(cx);
        const char *const frameworks[] = {one_printf(cx->arena, "%s/System/Library/Frameworks", sdk)};
        o->sdk_path = sdk;
        o->framework_dirs = frameworks;
        o->framework_dir_count = 1;
        if (with_image) o->sdk_image_path = "never opened";
        CHECK(dcl_add_map_module(cx, name));
        CHECK((dcl_mod_named(cx, name, false) == NULL) == with_image);
        one_test_cx_free(cx);
    }
}

/* Records in records: the time must not grow by a factor for each level (2^31 steps here without a memory), and a block
 * is found through a record that so far has only its tag. */
static void nested_records(void) {
    char path[600];
    snprintf(path, sizeof path, "%s/nested.h", folder);
    FILE *f = fopen(path, "wb");
    if (!CHECK(f != NULL)) return;
    fputs("typedef struct { char a; } Level0;\n", f);
    for (int i = 1; i <= 31; i++) fprintf(f, "typedef struct { Level%d a, b; } Level%d;\n", i - 1, i);
    fputs("struct Inner { int n; void (^block)(void); };\nstruct Middle { struct Inner inner; };\n"
          "typedef struct { struct Middle middle; } Held;\n", f);
    fclose(f);
    const clock_t from = clock();
    OneCx *cx = open_header(path, NULL, 0, "let a = 1\n");
    CHECK(facts_of(cx, "Level31", NULL)->size == 1u << 31);
    CHECK(!top_named(cx, "Held"));
    CHECK(clock() - from < 5 * CLOCKS_PER_SEC);
    one_test_cx_free(cx);
}

/* ---- Library inline C text, accessors, and function signatures (dcl_c_library.c) ---- */

typedef struct SynthImg {
    Arena *arena;
    SdkBytes strings, trees;
    ONE_VEC(SdkImgModule) modules;
    ONE_VEC(SdkImgDecl) decls;
    ONE_VEC(SdkImgType) types;
    ONE_VEC(SdkImgForeign) foreign;
    ONE_VEC(uint32_t) ids;
    SdkImgSlot h_module[8];
    SdkImgSlot h_c_name[64];
} SynthImg;

static uint32_t synth_intern(void *ctx, StrView s) {
    SynthImg *b = ctx;
    if (!s.len) return 1;
    const uint32_t off = (uint32_t)b->strings.len;
    sdk_bytes_varint(&b->strings, s.len);
    sdk_bytes_put(&b->strings, s.ptr, s.len);
    const uint8_t zero = 0;
    sdk_bytes_put(&b->strings, &zero, 1);
    return off;
}

static uint32_t synth_str(SynthImg *b, const char *s) { return s && *s ? synth_intern(b, sv_from_cstr(s)) : 0; }

static void synth_put_slot(SdkImgSlot *table, uint32_t cap, uint32_t key_off, const char *key, uint32_t id) {
    const uint32_t h = sdk_img_hash(0, sv_from_cstr(key));
    uint32_t i = h & (cap - 1);
    while (table[i].key) i = (i + 1) & (cap - 1);
    table[i] = (SdkImgSlot){.hash = h, .owner = 0, .key = key_off, .first = id, .count = 1};
}

static uint32_t synth_add_decl(SynthImg *b, const char *swift_src, uint32_t mod, uint32_t parent, const SdkForeign *f,
                               const uint32_t *member_ids, uint32_t member_count) {
    ParseResult pr;
    SourceFile *sf = parse_source_file(b->arena, swift_src, (uint32_t)strlen(swift_src), &pr);
    if (!CHECK(pr.ok && sf && sf->decl_count == 1)) return 0;
    const AstDecl *ast = sf->decls[0];
    SdkEncoder enc = {.intern = synth_intern, .ctx = b};
    bool has_body = false;
    const char *why = NULL;
    const uint32_t tree_off = (uint32_t)b->trees.len;
    CHECK(sdk_ast_encode(&enc, ast, 0, &has_body, &why));
    sdk_bytes_varint(&b->trees, enc.tree.len);
    sdk_bytes_put(&b->trees, enc.tree.data, enc.tree.len);
    sdk_encoder_free(&enc);
    uint32_t f_idx = 0;
    if (f) {
        SdkImgForeign *row = ONE_PUSH(b->arena, &b->foreign);
        *row = (SdkImgForeign){
            .int_value = f->int_value, .float_value = f->float_value, .kind = (uint32_t)f->kind, .flags = f->flags,
            .c_name = synth_str(b, f->c_name), .selector = synth_str(b, f->selector), .setter = synth_str(b, f->setter),
            .encoding = synth_str(b, f->encoding), .setter_encoding = synth_str(b, f->setter_encoding),
            .c_type = synth_str(b, f->c_type), .str_value = synth_str(b, f->str_value),
            .c_body = synth_str(b, f->c_body), .c_params = synth_str(b, f->c_params),
            .size = f->size, .align = f->align, .offset = f->offset, .bits = f->bits, .value_kind = f->value_kind,
            .error_param = f->error_param, .handler_param = f->handler_param,
        };
        f_idx = b->foreign.count;
    }
    uint32_t t_idx = 0;
    if (member_count) {
        const uint32_t first = b->ids.count;
        for (uint32_t i = 0; i < member_count; i++) *ONE_PUSH(b->arena, &b->ids) = member_ids[i];
        SdkImgType *tr = ONE_PUSH(b->arena, &b->types);
        *tr = (SdkImgType){.members = {first, member_count}};
        t_idx = b->types.count;
    }
    const uint32_t id = b->decls.count;
    SdkImgDecl *d = ONE_PUSH(b->arena, &b->decls);
    const uint32_t name_off = synth_str(b, f && f->c_name ? f->c_name : "");
    *d = (SdkImgDecl){
        .kind = (uint32_t)ast->kind, .name = name_off, .full_name = name_off, .module = mod, .parent = parent,
        .nominal = parent, .flags = SDK_DECL_FROM_CLANG, .tree = tree_off + 1, .foreign = f_idx, .type = t_idx,
    };
    if (f && f->c_name && *f->c_name && f->kind != SDK_FOREIGN_FIELD) {
        const uint32_t at = b->ids.count;
        *ONE_PUSH(b->arena, &b->ids) = id;
        synth_put_slot(b->h_c_name, 64, b->foreign.items[f_idx - 1].c_name, f->c_name, at);
    }
    return id;
}

static bool synth_write(SynthImg *b, const char *path) {
    static const SdkImgSlot empty_slot[1] = {{0}};
    const void *sec_data[SDK_SEC_COUNT] = {0};
    size_t sec_size[SDK_SEC_COUNT] = {0};
    sec_data[SDK_SEC_STRINGS] = b->strings.data;   sec_size[SDK_SEC_STRINGS] = b->strings.len;
    sec_data[SDK_SEC_MODULES] = b->modules.items;  sec_size[SDK_SEC_MODULES] = b->modules.count * sizeof(SdkImgModule);
    sec_data[SDK_SEC_DECLS] = b->decls.items;      sec_size[SDK_SEC_DECLS] = b->decls.count * sizeof(SdkImgDecl);
    sec_data[SDK_SEC_TYPES] = b->types.items;      sec_size[SDK_SEC_TYPES] = b->types.count * sizeof(SdkImgType);
    sec_data[SDK_SEC_IDS] = b->ids.items;          sec_size[SDK_SEC_IDS] = b->ids.count * sizeof(uint32_t);
    sec_data[SDK_SEC_TREES] = b->trees.data;       sec_size[SDK_SEC_TREES] = b->trees.len;
    sec_data[SDK_SEC_FOREIGN] = b->foreign.items;  sec_size[SDK_SEC_FOREIGN] = b->foreign.count * sizeof(SdkImgForeign);
    for (uint32_t k = SDK_SEC_H_TOP; k < SDK_SEC_COUNT; k++) {
        sec_data[k] = empty_slot;
        sec_size[k] = sizeof empty_slot;
    }
    sec_data[SDK_SEC_H_MODULE] = b->h_module;      sec_size[SDK_SEC_H_MODULE] = sizeof b->h_module;
    sec_data[SDK_SEC_H_C_NAME] = b->h_c_name;      sec_size[SDK_SEC_H_C_NAME] = sizeof b->h_c_name;
    SdkImgHeader hdr = {.magic = SDK_IMG_MAGIC, .version = SDK_IMG_VERSION, .section_count = SDK_SEC_COUNT,
                        .target = synth_str(b, "arm64-apple-macosx14.0"), .sdk_build = synth_str(b, "TEST")};
    sec_data[SDK_SEC_STRINGS] = b->strings.data;   sec_size[SDK_SEC_STRINGS] = b->strings.len;
    uint64_t off = (sizeof hdr + 7u) & ~7ull;
    for (uint32_t k = 0; k < SDK_SEC_COUNT; k++) {
        hdr.sections[k] = (SdkImgSection){.offset = off, .size = sec_size[k], .elem_size = sdk_img_elem_size[k], .kind = k};
        off = (off + sec_size[k] + 7u) & ~7ull;
    }
    hdr.file_size = off;
    hdr.checksum = sdk_img_checksum(&hdr);
    FILE *out = fopen(path, "wb");
    if (!out) return false;
    uint8_t pad[8] = {0};
    bool ok = fwrite(&hdr, 1, sizeof hdr, out) == sizeof hdr;
    uint64_t pos = sizeof hdr;
    for (uint32_t k = 0; ok && k < SDK_SEC_COUNT; k++) {
        const size_t gap = (size_t)(hdr.sections[k].offset - pos);
        if (gap) ok = fwrite(pad, 1, gap, out) == gap;
        if (ok && sec_size[k]) ok = fwrite(sec_data[k], 1, sec_size[k], out) == sec_size[k];
        pos = hdr.sections[k].offset + sec_size[k];
    }
    const size_t tail = (size_t)(off - pos);
    if (ok && tail) ok = fwrite(pad, 1, tail, out) == tail;
    fclose(out);
    free(b->strings.data);
    free(b->trees.data);
    return ok;
}

static void library_inline_c(void) {
    OneCx *cx = one_test_cx("App");
    SynthImg b = {.arena = cx->arena};
    const uint8_t zeros[2] = {0, 0};
    sdk_bytes_put(&b.strings, zeros, 2);
    (void)ONE_PUSH(b.arena, &b.modules);
    (void)ONE_PUSH(b.arena, &b.decls);
    const uint32_t lib_name = synth_str(&b, "Lib");
    *ONE_PUSH(b.arena, &b.modules) = (SdkImgModule){.name = lib_name, .abi_name = lib_name, .link_name = lib_name, .flags = SDK_MOD_CLANG};
    synth_put_slot(b.h_module, 8, lib_name, "Lib", 1);

    /* Box { int w; int h; } with inline getter properties box_area and box_is_empty (calling box_area). */
    const SdkForeign f_w = {.kind = SDK_FOREIGN_FIELD, .c_name = "w", .c_type = "int", .size = 4, .align = 4, .offset = 0};
    const SdkForeign f_h = {.kind = SDK_FOREIGN_FIELD, .c_name = "h", .c_type = "int", .size = 4, .align = 4, .offset = 4};
    const uint32_t id_w = synth_add_decl(&b, "public var w: Int32\n", 1, 0, &f_w, NULL, 0);
    const uint32_t id_h = synth_add_decl(&b, "public var h: Int32\n", 1, 0, &f_h, NULL, 0);
    const uint32_t box_fields[2] = {id_w, id_h};
    const SdkForeign f_box = {.kind = SDK_FOREIGN_STRUCT, .c_name = "Box", .c_type = "struct Box", .size = 8, .align = 4, .encoding = "{Box=ii}"};
    const uint32_t id_box = synth_add_decl(&b, "public struct Box {}\n", 1, 0, &f_box, box_fields, 2);
    const SdkForeign f_area = {.kind = SDK_FOREIGN_FUNCTION, .flags = SDK_FOREIGN_INLINE_ONLY | SDK_FOREIGN_SELF_PARAM,
                               .c_name = "box_area", .c_type = "int (struct Box)", .c_params = "b", .c_body = "{ return b.w * b.h; }"};
    const uint32_t id_area = synth_add_decl(&b, "public var area: Int32 { get {} set {} }\n", 1, id_box, &f_area, NULL, 0);
    const SdkForeign f_empty = {.kind = SDK_FOREIGN_FUNCTION, .flags = SDK_FOREIGN_INLINE_ONLY | SDK_FOREIGN_SELF_PARAM,
                                .c_name = "box_is_empty", .c_type = "_Bool (struct Box)", .c_params = "b", .c_body = "{ return box_area(b) == 0; }"};
    const uint32_t id_empty = synth_add_decl(&b, "public var isEmpty: Bool { get {} }\n", 1, id_box, &f_empty, NULL, 0);

    /* Trailing function attributes: nonblocking, ns_returns_retained, noreturn prototype, ext_vector_type return. */
    const SdkForeign f_nb = {.kind = SDK_FOREIGN_FUNCTION, .flags = SDK_FOREIGN_INLINE_ONLY, .c_name = "nb_inc",
                             .c_type = "int (int) __attribute__((nonblocking))", .c_params = "x", .c_body = "{ return x + 1; }"};
    const uint32_t id_nb = synth_add_decl(&b, "public func nb_inc(_ x: Int32) -> Int32\n", 1, 0, &f_nb, NULL, 0);
    const SdkForeign f_ret = {.kind = SDK_FOREIGN_FUNCTION, .flags = SDK_FOREIGN_INLINE_ONLY, .c_name = "make_obj",
                              .c_type = "id (id) __attribute__((ns_returns_retained))", .c_params = "x", .c_body = "{ return x; }"};
    const uint32_t id_ret = synth_add_decl(&b, "public func make_obj(_ x: AnyObject) -> AnyObject\n", 1, 0, &f_ret, NULL, 0);
    const SdkForeign f_die = {.kind = SDK_FOREIGN_FUNCTION, .c_name = "die_now", .c_type = "void (int) __attribute__((noreturn))"};
    (void)synth_add_decl(&b, "public func die_now(_ c: Int32) -> Never\n", 1, 0, &f_die, NULL, 0);
    const SdkForeign f_guard = {.kind = SDK_FOREIGN_FUNCTION, .flags = SDK_FOREIGN_INLINE_ONLY, .c_name = "guard_pos",
                                .c_type = "int (int)", .c_params = "x", .c_body = "{ if (x < 0) die_now(x); return x; }"};
    const uint32_t id_guard = synth_add_decl(&b, "public func guard_pos(_ x: Int32) -> Int32\n", 1, 0, &f_guard, NULL, 0);
    const SdkForeign f_vec = {.kind = SDK_FOREIGN_FUNCTION, .flags = SDK_FOREIGN_INLINE_ONLY, .c_name = "dup2",
                              .c_type = "float (float) __attribute__((ext_vector_type(2)))", .c_params = "x", .c_body = "{ return (float __attribute__((ext_vector_type(2)))){x, x}; }"};
    const uint32_t id_vec = synth_add_decl(&b, "public func dup2(_ x: Float) -> Float\n", 1, 0, &f_vec, NULL, 0);

    /* Trailing vector attribute on array field (Mat4x3) and unnamed pointer parameter prototype. */
    const SdkForeign f_cols = {.kind = SDK_FOREIGN_FIELD, .c_name = "columns", .c_type = "double[4] __attribute__((ext_vector_type(3)))",
                               .size = 128, .align = 16, .offset = 0};
    const uint32_t id_cols = synth_add_decl(&b, "public var columns: Double\n", 1, 0, &f_cols, NULL, 0);
    const SdkForeign f_mat = {.kind = SDK_FOREIGN_STRUCT, .c_name = "Mat4x3", .c_type = "Mat4x3", .size = 128, .align = 16, .encoding = "{?=[4]}"};
    (void)synth_add_decl(&b, "public struct Mat4x3 {}\n", 1, 0, &f_mat, &id_cols, 1);
    const SdkForeign f_mat_fn = {.kind = SDK_FOREIGN_FUNCTION, .flags = SDK_FOREIGN_INLINE_ONLY, .c_name = "mat_x0",
                                 .c_type = "double (Mat4x3)", .c_params = "m", .c_body = "{ return m.columns[0].x; }"};
    const uint32_t id_mat_fn = synth_add_decl(&b, "public func mat_x0(_ m: Mat4x3) -> Double\n", 1, 0, &f_mat_fn, NULL, 0);
    const SdkForeign f_vptr = {.kind = SDK_FOREIGN_FUNCTION, .c_name = "write_v4",
                               .c_type = "void (float __attribute__((ext_vector_type(4))), float * __attribute__((ext_vector_type(4))))"};
    (void)synth_add_decl(&b, "public func write_v4(_ x: Float, _ p: UnsafeMutableRawPointer)\n", 1, 0, &f_vptr, NULL, 0);
    const SdkForeign f_vptr_call = {.kind = SDK_FOREIGN_FUNCTION, .flags = SDK_FOREIGN_INLINE_ONLY, .c_name = "call_v4",
                                    .c_type = "void (float __attribute__((ext_vector_type(4))), float * __attribute__((ext_vector_type(4))))",
                                    .c_params = "x,p", .c_body = "{ write_v4(x, p); }"};
    const uint32_t id_vptr_call = synth_add_decl(&b, "public func call_v4(_ x: Float, _ p: UnsafeMutableRawPointer)\n", 1, 0, &f_vptr_call, NULL, 0);

    /* Overloaded double vs long double (disambiguated by CB_LDOUBLE), renamed _Z overload, and conversion/splat overloads. */
    const SdkForeign f_tgd = {.kind = SDK_FOREIGN_FUNCTION, .c_name = "_ZL5tg_sqd", .c_type = "double (double)"};
    const SdkForeign f_tge = {.kind = SDK_FOREIGN_FUNCTION, .c_name = "_ZL5tg_sqe", .c_type = "long double (long double)"};
    (void)synth_add_decl(&b, "public func tg_sq(_ x: Double) -> Double\n", 1, 0, &f_tgd, NULL, 0);
    (void)synth_add_decl(&b, "public func tg_sq(_ x: Double) -> Double\n", 1, 0, &f_tge, NULL, 0);
    const SdkForeign f_call_tgd = {.kind = SDK_FOREIGN_FUNCTION, .flags = SDK_FOREIGN_INLINE_ONLY, .c_name = "call_tg_d",
                                   .c_type = "double (double)", .c_params = "x", .c_body = "{ return tg_sq(x); }"};
    const uint32_t id_call_tgd = synth_add_decl(&b, "public func call_tg_d(_ x: Double) -> Double\n", 1, 0, &f_call_tgd, NULL, 0);
    const SdkForeign f_call_tge = {.kind = SDK_FOREIGN_FUNCTION, .flags = SDK_FOREIGN_INLINE_ONLY, .c_name = "call_tg_e",
                                   .c_type = "long double (long double)", .c_params = "x", .c_body = "{ return tg_sq(x); }"};
    const uint32_t id_call_tge = synth_add_decl(&b, "public func call_tg_e(_ x: Double) -> Double\n", 1, 0, &f_call_tge, NULL, 0);

    /* Renamed _Z C overload (Swift name differs from C name) + conversion to _Bool. */
    const SdkForeign f_sp5 = {.kind = SDK_FOREIGN_FUNCTION, .c_name = "_ZL11sp_make_boxib", .c_type = "int (int, _Bool)"};
    const SdkForeign f_sp4 = {.kind = SDK_FOREIGN_FUNCTION, .flags = SDK_FOREIGN_INLINE_ONLY, .c_name = "_ZL11sp_make_boxi",
                              .c_type = "int (int)", .c_params = "x", .c_body = "{ return sp_make_box(x, 0); }"};
    (void)synth_add_decl(&b, "public func makeRenamed(_ x: Int32, _ f: Bool) -> Int32\n", 1, 0, &f_sp5, NULL, 0);
    const uint32_t id_sp4 = synth_add_decl(&b, "public func makeRenamed(_ x: Int32) -> Int32\n", 1, 0, &f_sp4, NULL, 0);

    /* Ambiguous overload pair (int -> long vs int -> double). */
    const SdkForeign f_ambl = {.kind = SDK_FOREIGN_FUNCTION, .c_name = "_ZL8amb_pickl", .c_type = "int (long)"};
    const SdkForeign f_ambd = {.kind = SDK_FOREIGN_FUNCTION, .c_name = "_ZL8amb_pickd", .c_type = "int (double)"};
    (void)synth_add_decl(&b, "public func amb_pick(_ x: Int) -> Int32\n", 1, 0, &f_ambl, NULL, 0);
    (void)synth_add_decl(&b, "public func amb_pick(_ x: Double) -> Int32\n", 1, 0, &f_ambd, NULL, 0);
    const SdkForeign f_call_amb = {.kind = SDK_FOREIGN_FUNCTION, .flags = SDK_FOREIGN_INLINE_ONLY, .c_name = "call_amb",
                                   .c_type = "int (int)", .c_params = "x", .c_body = "{ return amb_pick(x); }"};
    const uint32_t id_call_amb = synth_add_decl(&b, "public func call_amb(_ x: Int32) -> Int32\n", 1, 0, &f_call_amb, NULL, 0);

    /* Asm-suffixed ($V2) C function called by its un-suffixed C name. */
    const SdkForeign f_qv2 = {.kind = SDK_FOREIGN_FUNCTION, .c_name = "q_create$V2", .c_type = "int (int)"};
    const uint32_t id_qv2 = synth_add_decl(&b, "public func initQueue(_ x: Int32) -> Int32\n", 1, 0, &f_qv2, NULL, 0);
    const SdkForeign f_qwrap = {.kind = SDK_FOREIGN_FUNCTION, .flags = SDK_FOREIGN_INLINE_ONLY, .c_name = "q_create_wrap",
                                .c_type = "int (int)", .c_params = "x", .c_body = "{ return q_create(x); }"};
    const uint32_t id_qwrap = synth_add_decl(&b, "public func q_create_wrap(_ x: Int32) -> Int32\n", 1, 0, &f_qwrap, NULL, 0);

    /* Darwin OS_OBJECT_DECL class (OS_my_log -> my_log_t) + incomplete global address-of. */
    const SdkForeign f_oscls = {.kind = SDK_FOREIGN_OBJC_CLASS, .c_name = "OS_my_log", .c_type = "NSObject"};
    (void)synth_add_decl(&b, "public class MyLog {}\n", 1, 0, &f_oscls, NULL, 0);
    const SdkForeign f_osglob = {.kind = SDK_FOREIGN_GLOBAL, .c_name = "_my_log_def", .c_type = "struct my_log_s"};
    (void)synth_add_decl(&b, "public var _my_log_def: Int32\n", 1, 0, &f_osglob, NULL, 0);
    const SdkForeign f_osfn = {.kind = SDK_FOREIGN_FUNCTION, .flags = SDK_FOREIGN_INLINE_ONLY, .c_name = "get_my_log",
                               .c_type = "OS_my_log *(void)", .c_body = "{ return ((__bridge my_log_t)&(_my_log_def)); }"};
    const uint32_t id_osfn = synth_add_decl(&b, "public func get_my_log() -> AnyObject\n", 1, 0, &f_osfn, NULL, 0);

    /* Block-scope extern function declaration + scalar math builtins (__builtin_sqrt, __builtin_remainder). */
    const SdkForeign f_extinc = {.kind = SDK_FOREIGN_FUNCTION, .c_name = "ext_inc", .c_type = "int (int)"};
    (void)synth_add_decl(&b, "public func ext_inc(_ x: Int32) -> Int32\n", 1, 0, &f_extinc, NULL, 0);
    const SdkForeign f_locext = {.kind = SDK_FOREIGN_FUNCTION, .flags = SDK_FOREIGN_INLINE_ONLY, .c_name = "call_local_ext",
                                 .c_type = "int (int)", .c_params = "x", .c_body = "{ extern int ext_inc(int); return ext_inc(x); }"};
    const uint32_t id_locext = synth_add_decl(&b, "public func call_local_ext(_ x: Int32) -> Int32\n", 1, 0, &f_locext, NULL, 0);
    const SdkForeign f_rem = {.kind = SDK_FOREIGN_FUNCTION, .c_name = "remainder", .c_type = "double (double, double)"};
    (void)synth_add_decl(&b, "public func remainder(_ a: Double, _ b: Double) -> Double\n", 1, 0, &f_rem, NULL, 0);
    const SdkForeign f_math = {.kind = SDK_FOREIGN_FUNCTION, .flags = SDK_FOREIGN_INLINE_ONLY, .c_name = "math_builtins",
                               .c_type = "double (double, double)", .c_params = "a,b",
                               .c_body = "{ return __builtin_sqrt(a) + __builtin_remainder(a, b); }"};
    const uint32_t id_math = synth_add_decl(&b, "public func math_builtins(_ a: Double, _ b: Double) -> Double\n", 1, 0, &f_math, NULL, 0);

    /* Negative cases: returns function pointer, swiftcall attribute, malformed trailing signature, bad callee. */
    const SdkForeign f_fnret = {.kind = SDK_FOREIGN_FUNCTION, .flags = SDK_FOREIGN_INLINE_ONLY, .c_name = "gives_fn",
                                .c_type = "void (*(int))(int)", .c_params = "x", .c_body = "{ return 0; }"};
    const uint32_t id_fnret = synth_add_decl(&b, "public func gives_fn(_ x: Int32) -> Int32\n", 1, 0, &f_fnret, NULL, 0);
    const SdkForeign f_swiftcall = {.kind = SDK_FOREIGN_FUNCTION, .flags = SDK_FOREIGN_INLINE_ONLY, .c_name = "bad_sc",
                                    .c_type = "int (int) __attribute__((swiftcall))", .c_params = "x", .c_body = "{ return x; }"};
    const uint32_t id_swiftcall = synth_add_decl(&b, "public func bad_sc(_ x: Int32) -> Int32\n", 1, 0, &f_swiftcall, NULL, 0);
    const SdkForeign f_badtail = {.kind = SDK_FOREIGN_FUNCTION, .flags = SDK_FOREIGN_INLINE_ONLY, .c_name = "bad_tail",
                                  .c_type = "int (int) trailing", .c_params = "x", .c_body = "{ return x; }"};
    const uint32_t id_badtail = synth_add_decl(&b, "public func bad_tail(_ x: Int32) -> Int32\n", 1, 0, &f_badtail, NULL, 0);
    const SdkForeign f_ext_fnret = {.kind = SDK_FOREIGN_FUNCTION, .c_name = "ext_gives_fn", .c_type = "void (*(int))(int)"};
    (void)synth_add_decl(&b, "public func ext_gives_fn(_ x: Int32) -> Int32\n", 1, 0, &f_ext_fnret, NULL, 0);
    const SdkForeign f_calls_bad = {.kind = SDK_FOREIGN_FUNCTION, .flags = SDK_FOREIGN_INLINE_ONLY, .c_name = "calls_bad",
                                    .c_type = "int (int)", .c_params = "x", .c_body = "{ (void)ext_gives_fn(x); return x; }"};
    const uint32_t id_calls_bad = synth_add_decl(&b, "public func calls_bad(_ x: Int32) -> Int32\n", 1, 0, &f_calls_bad, NULL, 0);

    char path[600];
    snprintf(path, sizeof path, "%s/lib.img", folder);
    CHECK(synth_write(&b, path));
    OneOptions *o = test_options(cx);
    o->language_mode = 6;
    o->sdk_image_path = path;
    o->platform = PLATFORM_MACOS;
    o->target = "arm64-apple-macosx14.0";
    o->min_os = 14u << 16;
    cx->module->opening = cx;
    if (!CHECK(dcl_open_images(cx))) { one_test_cx_free(cx); return; }

    /* Positive: inline C property getter accessor unwraps to its parent var's image record. */
    const Dcl *area_var = dcl_image_decl(cx, id_area), *empty_var = dcl_image_decl(cx, id_empty);
    if (!CHECK(area_var && empty_var)) { one_test_cx_free(cx); return; }
    const Dcl *area_get = dcl_accessor(cx, area_var, DCL_GET), *area_set = dcl_accessor(cx, area_var, DCL_SET);
    const Dcl *empty_get = dcl_accessor(cx, empty_var, DCL_GET);
    if (!CHECK(area_get && area_set && empty_get)) { one_test_cx_free(cx); return; }
    CbText text;
    CHECK(dcl_c_text(cx, area_get, sv_empty(), CB_ORDINARY, &text));
    CHECK(dcl_c_decl(cx, empty_get, sv_from_cstr("box_area")) == area_get);
    CHECK(cb_parse(cx, area_get) != NULL);
    CHECK(cb_parse(cx, empty_get) != NULL);

    /* Positive: trailing function & vector attributes parse cleanly. */
    CHECK(cb_parse(cx, dcl_image_decl(cx, id_nb)) != NULL);
    CHECK(cb_parse(cx, dcl_image_decl(cx, id_ret)) != NULL);
    CHECK(cb_parse(cx, dcl_image_decl(cx, id_guard)) != NULL);
    CHECK(cb_parse(cx, dcl_image_decl(cx, id_vec)) != NULL);
    CHECK(cb_parse(cx, dcl_image_decl(cx, id_mat_fn)) != NULL);
    CHECK(cb_parse(cx, dcl_image_decl(cx, id_vptr_call)) != NULL);
    CHECK(cb_parse(cx, dcl_image_decl(cx, id_call_tgd)) != NULL);
    CHECK(cb_parse(cx, dcl_image_decl(cx, id_call_tge)) != NULL);
    CHECK(cb_parse(cx, dcl_image_decl(cx, id_sp4)) != NULL);
    CHECK(dcl_c_decl(cx, dcl_image_decl(cx, id_qwrap), sv_from_cstr("q_create")) == dcl_image_decl(cx, id_qv2));
    CHECK(cb_parse(cx, dcl_image_decl(cx, id_qwrap)) != NULL);
    CHECK(cb_parse(cx, dcl_image_decl(cx, id_osfn)) != NULL);
    CHECK(cb_parse(cx, dcl_image_decl(cx, id_locext)) != NULL);
    CHECK(cb_parse(cx, dcl_image_decl(cx, id_math)) != NULL);
    CHECK(cx->refusals.count == 0);

    /* Negative: genuinely ambiguous overload (int -> long vs int -> double) is refused cleanly. */
    uint32_t mark_amb = one_mark(cx);
    CHECK(cb_parse(cx, dcl_image_decl(cx, id_call_amb)) == NULL);
    CHECK(cx->refusals.count == mark_amb + 1 && strstr(cx->refusals.items[mark_amb].text, "fits two C functions"));

    /* Negative: setter accessor must not reuse the getter's C body. */
    uint32_t mark = one_mark(cx);
    CHECK(!dcl_c_text(cx, area_set, sv_empty(), CB_ORDINARY, &text));
    CHECK(cb_parse(cx, area_set) == NULL);
    CHECK(cx->refusals.count == mark + 1 && strstr(cx->refusals.items[mark].text, "its text is not known"));

    /* Negative: function returning function pointer gives a single refusal (not duplicated by cb_parse). */
    mark = one_mark(cx);
    CHECK(cb_parse(cx, dcl_image_decl(cx, id_fnret)) == NULL);
    CHECK(cx->refusals.count == mark + 1 && strstr(cx->refusals.items[mark].text, "gives a function"));

    /* Negative: swiftcall is parsed by split_function and refused as a special calling convention. */
    mark = one_mark(cx);
    CHECK(cb_parse(cx, dcl_image_decl(cx, id_swiftcall)) == NULL);
    CHECK(cx->refusals.count == mark + 1 && strstr(cx->refusals.items[mark].text, "special calling convention"));

    /* Negative: malformed trailing signature text is refused cleanly once. */
    mark = one_mark(cx);
    CHECK(cb_parse(cx, dcl_image_decl(cx, id_badtail)) == NULL);
    CHECK(cx->refusals.count == mark + 1 && strstr(cx->refusals.items[mark].text, "gives a function"));

    /* Negative: bad callee signature in cb_find records only the library refusal, not a second unknown-name refusal. */
    mark = one_mark(cx);
    CHECK(cb_parse(cx, dcl_image_decl(cx, id_calls_bad)) == NULL);
    CHECK(cx->refusals.count == mark + 1 && strstr(cx->refusals.items[mark].text, "gives a function"));

    one_test_cx_free(cx);
}

/* How long whole headers take, for comparisons by hand. */
static void timed(const char *header) {
    const clock_t from = clock();
    OneCx *cx = open_header(header, NULL, 0, "let a = 1\n");
    StrView text = sv_empty();
    uint32_t left = 0;
    const char *first = NULL;
    CHECK(dcl_header_text(dcl_mod_named(cx, sv_from_cstr("__ObjC"), false), &text, &left, &first));
    printf("%s: %.0f ms, %u bytes of interface, %u left out, first: %s\n", header, (double)(clock() - from) * 1000 / CLOCKS_PER_SEC,
           text.len, left, first ? first : "-");
    one_test_cx_free(cx);
}

/* What a header becomes, to be read by a person: --show <image of macOS> <header>.. */
static void show(const char *header) {
    OneCx *cx = open_header(header, NULL, 0, "let a = 1\n");
    StrView text = sv_empty();
    uint32_t left = 0;
    const char *first = NULL;
    CHECK(dcl_header_text(dcl_mod_named(cx, sv_from_cstr("__ObjC"), false), &text, &left, &first));
    printf("=== %s: %u left out, first: %s\n%.*s", header, left, first ? first : "-", (int)text.len, text.ptr);
    StrView name;
    const char *why;
    for (uint32_t i = 0; dcl_header_left_out(dcl_mod_named(cx, sv_from_cstr("__ObjC"), false), i, &name, &why); i++) {
        printf("left out: %.*s: %s\n", (int)name.len, name.ptr, why);
    }
    one_test_cx_free(cx);
}

/* ---- Whole modules of other people against the stock compiler, by hand: --compare ---- */

typedef struct Line { const char *text; uint32_t at; } Line;
typedef ONE_VEC(Line) Lines;

/* Both sides without what they only write in another way: modules in front of types, places of words, bounds. */
static const char *normal_line(OneCx *cx, StrView line) {
    static const char *const words[][2] = {{"/*not inherited*/ ", "convenience "}, {"@objc ", ""}, {"override ", ""}, {" { get set }", ""},
                                           {"weak open ", "open weak "}, {"unowned(unsafe) open ", "open unowned(unsafe) "}};
    OneText t = {.arena = cx->arena};
    for (uint32_t i = 0; i < line.len;) {
        uint32_t end = i;
        while (end < line.len && (isalnum((unsigned char)line.ptr[end]) || line.ptr[end] == '_')) end++;
        const bool member = i && line.ptr[i - 1] == '.';
        const StrView word = sv_make(line.ptr + i, end - i);
        if (end > i && end < line.len && line.ptr[end] == '.' && !member && dcl_mod_named(cx, word, false)) { i = end + 1; continue; }
        if (end == i) end++;
        one_text_sv(&t, sv_make(line.ptr + i, end - i));
        i = end;
    }
    for (size_t i = 0; i < sizeof words / sizeof words[0]; i++) while (take_out(&t, words[i][0], words[i][1])) { }
    char *class = memmem(t.items, t.count, "class ", 6), *angle = class ? memchr(class, '<', t.count - (size_t)(class - t.items)) : NULL;
    if (t.count > 2 && t.items[t.count - 1] == '{' && angle && !memchr(class, ':', (size_t)(angle - class))) {
        char *close = angle;
        for (int depth = 0; ; close++) { depth += (*close == '<') - (*close == '>'); if (!depth) break; }
        const char *where = memmem(close, t.count - (size_t)(close - t.items), " where ", 7);
        if (!where) where = t.items + t.count - 2;
        return one_printf(cx->arena, "%.*s%.*s {", (int)(angle - t.items), t.items, (int)(where - close - 1), close + 1);
    }
    (void)take_out(&t, HD_NATURAL, "");
    return one_printf(cx->arena, "%.*s", (int)t.count, t.items);
}

static void split_lines(OneCx *cx, StrView text, Lines *out) {
    const char *around[16] = {""};
    int depth = 0;
    uint32_t at = 0;
    for (const char *p = text.ptr, *end = p + text.len, *nl; p < end; p = nl + 1) {
        nl = memchr(p, '\n', (size_t)(end - p));
        if (!nl) nl = end;
        while (p < nl && *p == ' ') p++;
        const StrView line = sv_make(p, (uint32_t)(nl - p));
        if (!line.len || sv_starts_with_cstr(line, "//") || sv_starts_with_cstr(line, "import ") || sv_starts_with_cstr(line, "@_exported") ||
            sv_starts_with_cstr(line, "@available(") || sv_starts_with_cstr(line, HD_MIRRORED)) continue;
        if (*p == '}') { if (depth) depth--; continue; }
        const char *normal = normal_line(cx, line);
        *ONE_PUSH(cx->arena, out) = (Line){one_printf(cx->arena, "%s | %s", around[depth], normal), at++};
        if (p[line.len - 1] == '{' && depth < 15) around[++depth] = normal;
    }
}

static int by_line(const void *a, const void *b) { return strcmp(((const Line *)a)->text, ((const Line *)b)->text); }

/* `map`: a module map, or a header if `module` is NULL. */
static void compare(const char *stock_path, const char *map, const char *module) {
    const char *const maps[] = {map};
    OneCx *cx = module ? open_header(NULL, maps, 1, one_printf(one_test_cx("T")->arena, "import %s\n", module)) : open_header(map, NULL, 0, "let a = 1\n");
    StrView text = sv_empty(), name;
    uint32_t left = 0, same = 0, differ = 0, absent = 0, inits = 0;
    const char *first = NULL, *why;
    const DclMod *mod = dcl_mod_named(cx, sv_from_cstr(module ? module : "__ObjC"), false);
    if (!CHECK(dcl_header_text(mod, &text, &left, &first))) return;
    OneText stock = {.arena = cx->arena};
    FILE *f = fopen(stock_path, "rb");
    if (!CHECK(f != NULL)) return;
    char buffer[4096];
    for (size_t n; (n = fread(buffer, 1, sizeof buffer, f)) > 0;) one_text_sv(&stock, sv_make(buffer, (uint32_t)n));
    fclose(f);
    Lines ours = {0}, theirs = {0};
    split_lines(cx, text, &ours);
    split_lines(cx, plain_text(cx->arena, sv_make(stock.items, stock.count)), &theirs);
    qsort(ours.items, ours.count, sizeof *ours.items, by_line);
    qsort(theirs.items, theirs.count, sizeof *theirs.items, by_line);
    for (uint32_t i = 0, k = 0; i < ours.count || k < theirs.count;) {
        const int order = i == ours.count ? 1 : k == theirs.count ? -1 : strcmp(ours.items[i].text, theirs.items[k].text);
        same += !order;
        if (order < 0 && strstr(ours.items[i].text, " init")) inits++;     /* taken over from above: stock does not print them */
        else if (order < 0) { differ++; printf("OURS   %s\n", ours.items[i].text); }
        if (order > 0) { absent++; printf("STOCK  %s\n", theirs.items[k].text); }
        i += order <= 0;
        k += order >= 0;
    }
    for (uint32_t i = 0; dcl_header_left_out(mod, i, &name, &why); i++) printf("left out: %.*s: %s\n", (int)name.len, name.ptr, why);
    printf("COMPARE %s same=%u only_stock=%u only_ours=%u more_inits=%u left_out=%u\n", module ? module : map, same, absent, differ, inits, left);
    one_test_cx_free(cx);
}

int main(int argc, char **argv) {
    if (argc > 1) sdk = argv[1];
    if (argc > 5 && !strcmp(argv[2], "--compare")) {
        mac_image = argv[3];
        compare(argv[4], argv[5], argc > 6 ? argv[6] : NULL);
        return check_done("compared headers");
    }
    if (argc > 4 && !strcmp(argv[2], "--show")) {
        mac_image = argv[3];
        for (int i = 4; i < argc; i++) show(argv[i]);
        return check_done("shown headers");
    }
    if (argc > 3 && !strcmp(argv[2], "--time")) {
        for (int i = 3; i < argc; i++) timed(argv[i]);
        return check_done("timed headers");
    }
    for (int i = 2; i < argc; i++) against_stock(argv[i], UINT32_MAX);
    if (argc > 2) return check_done("other headers");
    if (!mkdtemp(folder)) return 1;
    against_stock("names", 0);
    against_stock("types", 2);
    against_stock("graphics", 1);
    against_stock("edges", 4);
    against_stock("macros", 23);
    against_stock("enums", 1);
    against_stock("counting", 0);
    layouts();
    edge_layouts();
    values();
    against_values("macros");
    against_values("edges");
    against_values("counting");
    c_text();
    contraction_scope();
    with_sibling();
    owned_header();
    left_out();
    found_maps();
    broken_map();
    modulemap_variants();
    modules_of_the_image();
    nested_records();
    library_inline_c();
    return check_done("headers");
}
