#define _DARWIN_C_SOURCE 1
#define _POSIX_C_SOURCE 200809L
#include "../compiler/clang_import.h"
#include "../compiler/cxx_interop.h"

#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static unsigned checks, failed;
#define CHECK(expr) do { \
    ++checks; \
    if (!(expr)) { \
        fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); \
        ++failed; \
    } \
} while (0)
#define EQ(s, name) sv_eq_cstr((s), (name))

static void test_annotations(void) {
    static const char source[] =
        "#define NS_REFINED_FOR_SWIFT __attribute__((swift_private))\n"
        "#define CF_BRIDGED_TYPE(T) __attribute__((objc_bridge(T)))\n"
        "typedef struct objc_object *id;\n"
        "typedef signed long CFIndex;\n"
        "typedef const struct CF_BRIDGED_TYPE(id) Tag *Token;\n"
        "typedef const struct CF_BRIDGED_TYPE(Item) Store *StoreRef;\n"
        "typedef struct CF_BRIDGED_MUTABLE_TYPE(MutableItem) Store *MutableStoreRef;\n"
        "typedef const struct Store *Alias;\n"
        "typedef CF_ENUM(CFIndex, Status) { Waiting CF_SWIFT_NAME(pending) = -2, Done = Waiting + 5 }"
        " CF_SWIFT_NAME(State);\n"
        "typedef CF_OPTIONS(unsigned long, Bits) { Top = 1ULL << 63 } NS_REFINED_FOR_SWIFT;\n"
        "typedef NS_ENUM(int, Mode) { Read NS_REFINED_FOR_SWIFT = 2 } NS_SWIFT_NAME(Access);\n"
        "typedef struct { double x; } Position NS_REFINED_FOR_SWIFT;\n"
        "NS_HEADER_AUDIT_BEGIN(nullability, sendability)\n"
        "extern StoreRef load(Token _Nullable key) NS_REFINED_FOR_SWIFT;\n"
        "extern Token const missing __attribute__((__swift_private__));\n"
        "CF_ASSUME_NONNULL_BEGIN\n"
        "extern int countOf(StoreRef ref) CF_SWIFT_NAME(count(_:));\n"
        "CF_ASSUME_NONNULL_END\n"
        "@interface Reader\n"
        "@property (readonly) StoreRef value NS_REFINED_FOR_SWIFT;\n"
        "- (id _Nullable)fetch:(Token)key at:(CFIndex)index NS_REFINED_FOR_SWIFT;\n"
        "- (void)show:(StoreRef)ref NS_SWIFT_NAME(display(_:));\n"
        "@end\n"
        "NS_HEADER_AUDIT_END(nullability, sendability)\n"
        "extern Token outside(void);\n";
    Arena arena;
    arena_init(&arena, 4096);
    const ClangModule *m = clang_import_buffer(&arena, "annotations.h", source, sizeof(source) - 1, NULL);
    CHECK(m && !m->error_msg[0] && !m->stats.skipped_errors);
    const ClangTypedef *token = clang_mod_find_typedef(m, "Token");
    const ClangTypedef *store = clang_mod_find_typedef(m, "StoreRef");
    const ClangTypedef *mut = clang_mod_find_typedef(m, "MutableStoreRef");
    const ClangTypedef *alias = clang_mod_find_typedef(m, "Alias");
    CHECK(token && EQ(token->objc_bridge, "id") && EQ(token->swift_target, "AnyObject"));
    CHECK(store && EQ(store->objc_bridge, "Item") && EQ(store->swift_target, "Item"));
    CHECK(mut && EQ(mut->objc_bridge, "MutableItem"));
    CHECK(alias && EQ(alias->objc_bridge, "Item"));
    const ClangEnum *state = clang_mod_find_enum(m, "State");
    const ClangEnum *bits = clang_mod_find_enum(m, "__Bits");
    const ClangEnumCase *waiting = clang_mod_find_enum_case(m, "pending");
    CHECK(state && state->case_count == 2 && state->cases[1].value == 3 &&
          state->size == 8 && EQ(state->swift_underlying_type, "Int"));
    CHECK(waiting && waiting->value == -2);
    CHECK(bits && bits->is_options && bits->is_refined_for_swift && bits->case_count == 1 &&
          bits->cases[0].uvalue == (UINT64_C(1) << 63));
    CHECK(clang_mod_find_enum(m, "Access") && clang_mod_find_enum_case(m, "__Read"));
    const ClangStruct *pos = clang_mod_find_struct(m, "__Position");
    CHECK(pos && pos->is_refined_for_swift && pos->size == 8);
    const ClangFunc *load = clang_mod_find_func(m, "__load");
    const ClangConst *missing = clang_mod_find_const(m, "__missing");
    CHECK(load && load->is_refined_for_swift && load->param_count == 1 &&
          load->params[0].nullability == CLANG_NULLABLE && load->return_nullability == CLANG_NONNULL);
    CHECK(missing && missing->is_refined_for_swift && missing->nullability == CLANG_NONNULL);
    CHECK(clang_mod_find_func(m, "count(_:)") != NULL);
    const ClangObjCInterface *reader = clang_mod_find_class(m, "Reader");
    const ClangObjCProperty *value = clang_mod_find_property(m, reader, "__value");
    const ClangObjCMethod *fetch = clang_mod_find_method(m, reader, "__fetch(_:at:)", false);
    CHECK(value && value->is_refined_for_swift && value->nullability == CLANG_NONNULL);
    CHECK(fetch && fetch->is_refined_for_swift && fetch->return_nullability == CLANG_NULLABLE &&
          fetch->param_count == 2 && fetch->params[0].nullability == CLANG_NONNULL);
    CHECK(clang_mod_find_method(m, reader, "display(_:)", false) != NULL);
    const ClangFunc *outside = clang_mod_find_func(m, "outside");
    CHECK(outside && outside->return_nullability == CLANG_NULLABILITY_UNSPECIFIED);
    arena_free(&arena);
}

/* SYNTHETIC MODULES */

static void test_modules(void) {
#define SHAPES_DIR "System/Library/Frameworks/FixtureShapes.framework"
#define POINTS_DIR "System/Library/SubFrameworks/FixturePoints.framework"
    static const struct { const char *path, *body; } files[] = {
        {"extra", NULL}, {"extra/Overlay.h", "extern int from_overlay(void);\n"},
        {"usr", NULL}, {"usr/include", NULL}, {"usr/include/parts", NULL},
        {"usr/include/parts/nested", NULL},
        {"usr/include/module.modulemap",
         "extern module FixtureTree \"parts/root.modulemap\"\n"
         "extern module FixtureCycle \"cycle.modulemap\"\n"},
        {"usr/include/cycle.modulemap", "extern module FixtureCycle \"cycle.modulemap\"\n"},
        {"usr/include/base.h", "extern int from_sdk(void);\n"},
        {"usr/include/parts/root.modulemap",
         "module FixtureTree [system] { link \"trunk\" header \"root.h\" "
         "extern module Branch \"nested/branch.modulemap\" }\n"},
        {"usr/include/parts/root.h", "extern int tree_root(void);\n"},
        {"usr/include/parts/nested/branch.modulemap",
         "module FixtureTree.Branch { link framework \"FixturePoints\" "
         "module Leaf { header \"leaf.h\" export * } "
         "explicit module Bud { header \"bud.h\" } "
         "module CxxOnly { requires cplusplus header \"absent.h\" } }\n"},
        {"usr/include/parts/nested/leaf.h",
         "#define REQ(name) <name.h>\n#include REQ(base)\n#include <Overlay.h>\n"
         "#if FIXTURE_LEVEL == 7\nextern int tree_leaf(void);\n#endif\n"},
        {"usr/include/parts/nested/bud.h", "extern int tree_bud(void);\n"},

        {"System", NULL}, {"System/Library", NULL}, {"System/Library/Frameworks", NULL},
        {SHAPES_DIR, NULL}, {SHAPES_DIR "/Modules", NULL}, {SHAPES_DIR "/Headers", NULL},
        {SHAPES_DIR "/Modules/module.modulemap",
         "framework module FixtureShapes [system] { umbrella header \"Shapes.h\" "
         "exclude header \"Hidden.h\" explicit module Tools { header \"Tools.h\" } "
         "link framework \"FixtureShapes\" link \"shapes\" module * { export * } }\n"},
        {SHAPES_DIR "/Headers/Shapes.h",
         "#include <FixturePoints/Public/Point.h>\n#include <FixtureShapes/Line.h>\n"
         "#include \"Hidden.h\"\nextern int shape(void);\n"},
        {SHAPES_DIR "/Headers/Line.h", "extern int draw_line(void);\n"},
        {SHAPES_DIR "/Headers/Tools.h", "extern int draw_tool(void);\n"},
        {SHAPES_DIR "/Headers/Hidden.h", "extern int hidden_shape(void);\n"},

        {"System/Library/SubFrameworks", NULL}, {POINTS_DIR, NULL},
        {POINTS_DIR "/Modules", NULL}, {POINTS_DIR "/Headers", NULL},
        {POINTS_DIR "/Headers/Public", NULL},
        {POINTS_DIR "/Modules/module.modulemap",
         "framework module FixturePoints { umbrella \"Public\" "
         "exclude header \"Public/Secret.h\" module * { export * } }\n"},
        {POINTS_DIR "/Headers/Public/Point.h", "extern int point(void);\n"},
        {POINTS_DIR "/Headers/Public/Secret.h", "extern int secret_point(void);\n"}
    };
#undef SHAPES_DIR
#undef POINTS_DIR
    char sdk[] = "./.clang-sdk-XXXXXX", path[192];
    if (!mkdtemp(sdk)) { CHECK(false); return; }
    size_t created = 0, count = sizeof(files) / sizeof(files[0]);
    while (created < count) {
        int n = snprintf(path, sizeof(path), "%s/%s", sdk, files[created].path);
        if (n < 0 || (size_t)n >= sizeof(path)) break;
        const char *body = files[created].body;
        if (!body) {
            if (mkdir(path, 0700)) break;
            created++;
        } else {
            FILE *fp = fopen(path, "wx");
            if (!fp) break;
            created++;
            bool written = fputs(body, fp) >= 0;
            if (fclose(fp) || !written) { CHECK(false); goto cleanup; }
        }
    }
    CHECK(created == count);
    if (created != count) goto cleanup;

    Arena arena;
    arena_init(&arena, 8192);
    ClangImportConfig cfg;
    clang_import_config_init(&cfg);
    char extra[64];
    snprintf(extra, sizeof(extra), "%s/extra", sdk);
    const char *dirs[] = {extra}, *defines[] = {"FIXTURE_LEVEL=7"};
    cfg.include_dirs = dirs;
    cfg.include_dir_count = 1;
    cfg.defines = defines;
    cfg.define_count = 1;

    ClangModule *m = clang_import_sdk(&arena, sdk, "FixtureTree", &cfg);
    CHECK(m && !m->error_msg[0] && !m->stats.skipped_errors);
    CHECK(m && clang_mod_find_func(m, "tree_root") && clang_mod_find_func(m, "tree_leaf"));
    CHECK(m && !clang_mod_find_func(m, "tree_bud"));
    CHECK(cfg.include_dirs == dirs && cfg.include_dir_count == 1 && !cfg.framework_dir_count);
    m = clang_import_sdk(&arena, sdk, "FixtureTree.Branch.Leaf", &cfg);
    CHECK(m && !m->error_msg[0] && EQ(m->name, "FixtureTree.Branch.Leaf") && m->export_all);
    CHECK(m && clang_mod_find_func(m, "from_sdk") && clang_mod_find_func(m, "from_overlay"));
    CHECK(m && clang_mod_find_func(m, "tree_leaf") && !clang_mod_find_func(m, "tree_root"));
    CHECK(m && m->link_lib_count == 1 && EQ(m->link_libs[0], "trunk"));
    CHECK(m && m->link_framework_count == 1 && EQ(m->link_frameworks[0], "FixturePoints"));
    m = clang_import_sdk(&arena, sdk, "FixtureTree.Branch.Bud", NULL);
    CHECK(m && !m->error_msg[0] && clang_mod_find_func(m, "tree_bud"));
    CHECK(m && !clang_mod_find_func(m, "tree_leaf"));
    m = clang_import_sdk(&arena, sdk, "FixtureCycle", NULL);
    CHECK(m && m->error_msg[0]);

    m = clang_import_sdk(&arena, sdk, "FixtureShapes", NULL);
    CHECK(m && !m->error_msg[0] && !m->stats.skipped_errors && m->is_framework);
    CHECK(m && clang_mod_find_func(m, "shape") && clang_mod_find_func(m, "draw_line"));
    CHECK(m && clang_mod_find_func(m, "point") && !clang_mod_find_func(m, "hidden_shape"));
    CHECK(m && !clang_mod_find_func(m, "draw_tool"));
    m = clang_import_sdk(&arena, sdk, "FixtureShapes.Tools", NULL);
    CHECK(m && clang_mod_find_func(m, "draw_tool") && !clang_mod_find_func(m, "shape"));
    CHECK(m && m->link_lib_count == 1 && EQ(m->link_libs[0], "shapes"));
    CHECK(m && m->link_framework_count == 1 && EQ(m->link_frameworks[0], "FixtureShapes"));
    m = clang_import_sdk(&arena, sdk, "FixtureShapes.Line", NULL);
    CHECK(m && clang_mod_find_func(m, "draw_line") && !clang_mod_find_func(m, "shape"));
    m = clang_import_sdk(&arena, sdk, "FixtureShapes.Hidden", NULL);
    CHECK(m && m->error_msg[0]);
    m = clang_import_sdk(&arena, sdk, "FixturePoints", NULL);
    CHECK(m && !m->error_msg[0] && clang_mod_find_func(m, "point"));
    CHECK(m && !clang_mod_find_func(m, "secret_point"));
    CHECK(m && m->link_framework_count == 1 && EQ(m->link_frameworks[0], "FixturePoints"));
    arena_free(&arena);

cleanup:
    while (created) {
        created--;
        snprintf(path, sizeof(path), "%s/%s", sdk, files[created].path);
        CHECK((files[created].body ? unlink(path) : rmdir(path)) == 0);
    }
    CHECK(rmdir(sdk) == 0);
}

/* INTEROP */

static void test_interop(void) {
    static const char header[] =
        "typedef struct { float values[2]; } Pair;\n"
        "typedef struct Parcel { uint8_t tag; Pair points[2]; uint64_t serial; } Packet;\n"
        "struct __attribute__((packed)) Compact { char tag; uint32_t word; };\n"
        "typedef unsigned short Code NS_SWIFT_NAME(StatusCode);\n"
        "typedef NS_ENUM(int16_t, Phase) { Early = -1, Late = 4 } NS_SWIFT_NAME(Stage);\n"
        "typedef NS_OPTIONS(NSUInteger, Modes) { Read = 1, High = 1ULL << 63 };\n"
        "typedef unsigned long Key NS_TYPED_EXTENSIBLE_ENUM NS_SWIFT_NAME(Token);\n"
        "const Key First NS_SWIFT_NAME(Token.first) = 7;\n"
        "extern const int limit NS_REFINED_FOR_SWIFT;\n"
        "extern Pair combine(Pair a, Pair b) NS_SWIFT_NAME(blend(_:_:));\n"
        "extern Packet snapshot(void);\n"
        "extern const char * _Nullable label(const char * _Nonnull key) NS_REFINED_FOR_SWIFT;\n"
        "static inline int localOnly(void) { return 5; }\n"
        "@protocol Source\n@optional\n"
        "- (id _Nullable)resolve:(id _Nonnull)key NS_SWIFT_NAME(resolve(_:));\n@end\n"
        "@protocol Provider <Source>\n@end\n"
        "@interface Root\n"
        "+ (instancetype _Nonnull)shared;\n- (id _Nullable)shared;\n"
        "@property (readonly, getter=isReady) BOOL ready;\n@end\n"
        "@interface Receiver : Root <Provider> NS_SWIFT_NAME(Endpoint)\n"
        "@property (nullable, setter=assignPeer:) id peer NS_REFINED_FOR_SWIFT;\n"
        "@property (class, readonly, nonnull) id current;\n"
        "- (instancetype)initWithCode:(Code)code NS_REFINED_FOR_SWIFT;\n@end\n"
        "@interface Receiver (Extra)\n- (void)refresh;\n@end\n"
        "typedef const struct CF_BRIDGED_TYPE(Receiver) Handle *ReceiverRef;\n";
    Arena arena;
    arena_init(&arena, 8192);
    ClangImportConfig cfg;
    clang_import_config_init(&cfg);
    cfg.export_static_inline = true;
    ClangModule *src = clang_import_buffer(&arena, "Interop.h", header, sizeof(header) - 1, &cfg);
    CHECK(src && !src->error_msg[0] && clang_mod_find_func(src, "localOnly"));
    CxxModule *m = cxx_import_clang(src);
    arena_free(&arena); /* The bridge must own every published declaration and string. */
    CHECK(m && !cxx_import_clang(NULL));
    if (!m) return;

    CxxTypeABI abi;
    CxxCallABI call;
    char symbol[64];
    const CxxRecord *packet = cxx_find_record(m, "Packet");
    CHECK(packet && cxx_find_record(m, "Parcel") == packet && packet->layout_known &&
          packet->size == 32 && packet->align == 8 && packet->field_count == 3);
    CHECK(packet && packet->field_count == 3 && packet->fields[1].offset == 4 &&
          packet->fields[1].size == 16 && packet->fields[1].array_count == 2 &&
          packet->fields[2].offset == 24);
    const CxxRecord *compact = cxx_find_record(m, "Compact");
    CHECK(compact && compact->size == 5 && compact->align == 1 &&
          compact->field_count == 2 && compact->fields[1].offset == 1);
    const CxxClangType *code = cxx_find_clang_type(m, "StatusCode");
    CHECK(code && code == cxx_find_clang_type(m, "Code") && code->size == 2 && code->align == 2);
    CHECK(cxx_type_abi(m, "Code", &abi) && abi.size == 2 && abi.pass == CXX_PASS_INTEGER);
    const CxxEnum *phase = cxx_find_enum(m, "Stage");
    CHECK(phase && phase == cxx_find_enum(m, "Phase") && !phase->is_options &&
          phase->case_count == 2 && phase->cases[0].value == -1 &&
          !strcmp(phase->swift_underlying_type, "Int16"));
    const CxxEnum *modes = cxx_find_enum(m, "Modes");
    CHECK(modes && modes->is_options && !strcmp(modes->underlying_type, "NSUInteger") &&
          modes->case_count == 2 && modes->cases[1].uvalue == (UINT64_C(1) << 63));
    CHECK(cxx_type_abi(m, "Modes", &abi) && abi.size == 8 && abi.align == 8);
    const CxxEnum *key = cxx_find_enum(m, "Token");
    CHECK(key && key->is_typed_enum && key->is_extensible && key->case_count == 1);
    const CxxClangConstant *first = cxx_find_clang_const(m, "Token.first");
    CHECK(first && !strcmp(first->name, "First") && !strcmp(first->value, "7"));
    const CxxClangConstant *limit = cxx_find_clang_const(m, "__limit");
    CHECK(limit && limit->is_refined_for_swift && limit->is_extern && !strcmp(limit->symbol, "_limit"));

    const CxxFunction *f = cxx_find_function(m, "blend(_:_:)", 0);
    CHECK(f && f == cxx_find_function(m, "combine", 0) && f->is_extern_c &&
          f->param_count == 2 && !strcmp(f->symbol, "_combine"));
    CHECK(cxx_mangle(f, CXX_COMPLETE, symbol, sizeof(symbol)) && !strcmp(symbol, "combine"));
    CHECK(cxx_call_abi(m, f, &call) && !call.has_this && call.selector_register == -1 &&
          call.result.pass == CXX_PASS_HFA && call.result.register_count == 2);
    CHECK(cxx_call_abi(m, cxx_find_function(m, "snapshot", 0), &call) &&
          call.indirect_result && call.result_register == 8);
    CHECK(!cxx_find_function(m, "localOnly", 0));
    f = cxx_find_function(m, "__label", 0);
    CHECK(f && f->is_refined_for_swift && !strcmp(f->swift_return_type, "UnsafePointer<CChar>") &&
          f->return_nullability == CXX_NULLABLE && f->param_count == 1 &&
          f->params[0].nullability == CXX_NONNULL);

    const CxxClangType *receiver = cxx_find_clang_type(m, "Endpoint");
    CHECK(receiver && receiver->is_class && !strcmp(receiver->superclass, "Root"));
    const CxxClangType *alias = cxx_find_clang_type(m, "ReceiverRef");
    CHECK(alias && !strcmp(alias->objc_bridge, "Receiver") && alias->size == 8);
    f = cxx_find_objc_method(m, "Endpoint", "shared", true);
    CHECK(f && f->is_objc && f->is_static && !strcmp(f->symbol, "_objc_msgSend") &&
          !strcmp(f->owner, "Root") && f->return_nullability == CXX_NONNULL);
    CHECK(cxx_call_abi(m, f, &call) && call.has_this && call.this_register == 0 &&
          call.selector_register == 1 && call.result.size == 8);
    f = cxx_find_objc_method(m, "Receiver", "shared", false);
    CHECK(f && !f->is_static && f->return_nullability == CXX_NULLABLE);
    CHECK(cxx_find_objc_method(m, "ReceiverRef", "refresh", false));
    f = cxx_find_objc_method(m, "Receiver", "resolve:", false);
    CHECK(f && f == cxx_find_objc_method(m, "Source", "resolve(_:)", false) &&
          f->is_optional && f->param_count == 1 && f->params[0].nullability == CXX_NONNULL &&
          f->return_nullability == CXX_NULLABLE);
    f = cxx_find_objc_method(m, "Receiver", "initWithCode:", false);
    CHECK(f && f->is_refined_for_swift && !strcmp(f->swift_name, "init(__code:)"));
    f = cxx_find_objc_method(m, "Receiver", "isReady", false);
    CHECK(f && f->is_property_getter && !cxx_find_objc_method(m, "Receiver", "setReady:", false));
    f = cxx_find_objc_method(m, "Receiver", "__peer", false);
    CHECK(f && f->is_property_getter && f->is_refined_for_swift && f->return_nullability == CXX_NULLABLE);
    f = cxx_find_objc_method(m, "Receiver", "assignPeer:", false);
    CHECK(f && f->is_property_setter && f->param_count == 1 && f->params[0].nullability == CXX_NULLABLE);
    CHECK(cxx_call_abi(m, f, &call) && call.selector_register == 1 && call.result.pass == CXX_PASS_VOID);
    CHECK(!cxx_find_objc_method(m, "Receiver", "setPeer:", false));
    f = cxx_find_objc_method(m, "Receiver", "current", true);
    CHECK(f && f->is_property_getter && f->return_nullability == CXX_NONNULL &&
          !cxx_find_objc_method(m, "Receiver", "current", false));
    cxx_free(m);
}

static void test_preprocessing(void) {
    const char src[] =
        "#include <stdbool.h>\n#include <stdarg.h>\n"
        "#if __has_include(<stdbool.h>) && __has_feature(blocks) && defined(__BLOCKS__) && "
        "__has_attribute(swift_name) && __has_feature(nullability) && __is_target_arch(arm64) "
        "&& __is_target_environment(simulator) && __is_target_os(ios) && "
        "__ENVIRONMENT_OS_VERSION_MIN_REQUIRED__ == 180203\n"
        "#define CAT0(a,b) a ## b\n#define CAT(a,b) CAT0(a,b)\n"
        "#define KIND sample\n"
        "#define DECLARE(name, ...) extern bool CAT(name, _query)(const char *key, ## __VA_ARGS__)\n"
        "DECLARE(KIND, int offset, unsigned long size);\n"
        "DECLARE(simple);\n"
        "#define RECORD(name) static const char *const label = #name\n"
        "RECORD(some   text);\n"
        "#define LITERAL(name) static const char *const code = \"name\"\n"
        "LITERAL(other);\n"
        "extern void test_va(va_list args);\n"
        "#else\nextern int wrong_target(void);\n#endif\n";
    Arena a;
    arena_init(&a, 4096);
    ClangImportConfig cfg;
    clang_import_config_init(&cfg);
    cfg.platform = "ios-simulator";
    cfg.minos = "18.2.3";
    ClangModule *m = clang_import_buffer(&a, "features.h", src, sizeof(src) - 1, &cfg);
    CHECK(m && !m->error_msg[0] && !m->stats.skipped_errors);
    const ClangFunc *fn = clang_mod_find_func(m, "sample_query");
    CHECK(fn && fn->param_count == 3 && EQ(fn->swift_return_type, "Bool"));
    fn = clang_mod_find_func(m, "simple_query");
    CHECK(fn && fn->param_count == 1);
    CHECK(!clang_mod_find_func(m, "wrong_target"));
    CHECK(clang_mod_find_func(m, "test_va"));
    const ClangConst *c = clang_mod_find_const(m, "label");
    CHECK(c && c->is_string && EQ(c->value, "\"some text\""));
    c = clang_mod_find_const(m, "code");
    CHECK(c && c->is_string && EQ(c->value, "\"name\""));
    arena_free(&a);
}


/* Live SDK checks are opt-in. The fixtures above need no SDK or compiler
 * process. Layout expectations are the arm64 simulator C and Swift ABI. */
static double seconds(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + 1e-9 * (double)t.tv_nsec;
}

static void check_layout(const ClangModule *m, const CxxModule *bridge, const char *name,
                         uint32_t size, uint32_t align) {
    const ClangType *type = clang_mod_find_type(m, name);
    const CxxClangType *copy = cxx_find_clang_type(bridge, name);
    if (!type || type->size != size || type->align != align)
        fprintf(stderr, "%s expected %u/%u, got %u/%u\n", name, size, align,
                type ? type->size : 0, type ? type->align : 0);
    CHECK(type && type->size == size && type->align == align);
    CHECK(copy && copy->size == size && copy->align == align);
}

static void check_field(const ClangModule *m, const char *record, const char *field, uint32_t off) {
    const ClangStruct *r = clang_mod_find_struct(m, record);
    if (r) {
        for (uint32_t i = 0; i < r->field_count; ++i) {
            if (EQ(r->fields[i].name, field)) {
                CHECK(r->fields[i].byte_offset == off);
                return;
            }
        }
    }
    fprintf(stderr, "missing field %s.%s\n", record, field);
    CHECK(false);
}

static void check_cache(const ClangModule *m, const char *key) {
    char path[] = "import-index.XXXXXX";
    int fd = mkstemp(path);
    CHECK(fd >= 0);
    if (fd < 0) return;
    close(fd);
    int rc = clang_import_write_rapidmod(m, path, "ios-simulator", "17.0");
    CHECK(rc == 0);
    if (!rc) {
        enum { OPENS = 12, LOOKUPS = 100000 };
        double open_us = 0;
        RMod *r = NULL;
        for (unsigned i = 0; i < OPENS; ++i) {
            if (r) rmod_close(r);
            double start = seconds();
            r = rmod_open(path);
            open_us += (seconds() - start) * 1e6 / OPENS;
            if (!r) break;
        }
        CHECK(r);
        if (r) {
            CHECK(rmod_find_decl(r, key));
            CHECK(!rmod_find_decl(r, "__MissingDeclaration__"));
            /* Round-trip every occupied slot, then measure a 50/50 mixture
             * of absent names and hits distributed across the entire module. */
            const char **keys = calloc(r->hdr->decl_ht_cap, sizeof(*keys));
            CHECK(keys);
            unsigned count = 0;
            for (unsigned i = 0; keys && i < r->hdr->decl_ht_cap; ++i) {
                const RModDeclRef *entry = r->decl_ht + i;
                if (entry->name_off == RMOD_EMPTY_SLOT) continue;
                const char *s = rmod_str(r, entry->name_off);
                const RModDeclRef *found = rmod_find_decl(r, s);
                CHECK(found && !strcmp(rmod_str(r, found->name_off), s));
                keys[count++] = s;
            }
            CHECK(count);
            if (count) {
                unsigned hits = 0;
                uint32_t random = 12345;
                double start = seconds();
                for (unsigned i = 0; i < LOOKUPS; ++i) {
                    random = random * 1664525u + 1013904223u;
                    const char *query = i & 1 ? keys[(random >> 1) % count] : "__MissingDeclaration__";
                    hits += rmod_find_decl(r, query) != NULL;
                }
                double lookup_ns = (seconds() - start) * 1e9 / LOOKUPS;
                CHECK(hits == LOOKUPS / 2);
                printf("  index %zu bytes, %u entries, open %.1f us, mixed lookups %.1f ns\n",
                       r->size, count, open_us, lookup_ns);
            }
            free(keys);
            rmod_close(r);
        }
    }
    CHECK(unlink(path) == 0);
}

typedef struct LiveCase {
    const char *module;
    const char *lookup;
} LiveCase;

static const LiveCase main_modules[] = {
    {"Foundation", "NSString"}, {"CoreGraphics", "CGRect"}, {"CoreFoundation", "CFRange"},
    {"UIKit", "UIView"}, {"Dispatch", "__dispatch_async"}, {"Darwin", "strlen"}
};

static void test_sdk(const char *root, unsigned i, const ClangImportConfig *cfg) {
    Arena a;
    arena_init(&a, 32768);
    const LiveCase *test = main_modules + i;
    ClangModule *m = clang_import_sdk(&a, root, test->module, cfg);
    if (m && m->error_msg[0]) fprintf(stderr, "%s\n", m->error_msg);
    CHECK(m && !m->error_msg[0] && EQ(m->name, test->module));
    if (!m || m->error_msg[0]) { arena_free(&a); return; }
    CHECK(m->stats.headers_parsed > 20 && m->stats.skipped_errors == 0);
    if (i < 4) CHECK(m->is_framework && m->link_framework_count);
    double start = seconds();
    CxxModule *b = cxx_import_clang(m);
    double elapsed = (seconds() - start) * 1000;
    printf("%s  %u headers, %u types, %u functions, %u interfaces, %u skipped, "
           "import %.2f ms, bridge %.2f ms\n", test->module, m->stats.headers_parsed,
           m->type_count, m->func_count, m->interface_count, m->stats.skipped_errors,
           m->stats.elapsed_ms, elapsed);
    CHECK(b);
    if (!b) { arena_free(&a); return; }
    switch (i) {
    case 0: {
        check_layout(m, b, "NSRange", 16, 8);
        check_field(m, "NSRange", "length", 8);
        const ClangEnum *result = clang_mod_find_enum(m, "NSComparisonResult");
        CHECK(result && result->size == 8 && result->case_count == 3);
        const ClangEnumCase *lt = clang_mod_find_enum_case(m, "NSOrderedAscending");
        CHECK(lt && lt->value == -1);
        const ClangEnum *flags = clang_mod_find_enum(m, "NSStringCompareOptions");
        CHECK(flags && flags->is_options && flags->size == 8 && flags->case_count >= 8);
        CHECK(clang_mod_find_enum(m, "InlinePresentationIntent"));
        CHECK(clang_mod_find_protocol(m, "NSCopying"));
        CHECK(cxx_find_objc_method(b, "NSString", "substringFromIndex:", false));
        break;
    }
    case 1: {
        check_layout(m, b, "CGPoint", 16, 8);
        check_layout(m, b, "CGSize", 16, 8);
        check_layout(m, b, "CGRect", 32, 8);
        check_layout(m, b, "CGAffineTransform", 48, 8);
        check_layout(m, b, "CGVector", 16, 8);
        check_field(m, "CGPoint", "y", 8);
        check_field(m, "CGRect", "size", 16);
        check_field(m, "CGAffineTransform", "ty", 40);
        const ClangFunc *make = clang_mod_find_func(m, "CGRectMake");
        CHECK(make && make->param_count == 4 && EQ(make->swift_return_type, "CGRect"));
        CxxTypeABI abi;
        CHECK(cxx_type_abi(b, "CGRect", &abi) && abi.pass == CXX_PASS_HFA && abi.register_count == 4);
        break;
    }
    case 2: {
        check_layout(m, b, "CFRange", 16, 8);
        check_layout(m, b, "CFIndex", 8, 8);
        check_field(m, "CFRange", "length", 8);
        const ClangTypedef *alias = clang_mod_find_typedef(m, "CFStringRef");
        CHECK(alias && EQ(alias->objc_bridge, "NSString") && EQ(alias->swift_target, "NSString"));
        const ClangFunc *length = clang_mod_find_func(m, "CFStringGetLength");
        CHECK(length && EQ(length->swift_return_type, "Int"));
        const ClangEnum *enc = clang_mod_find_enum(m, "CFStringBuiltInEncodings");
        CHECK(enc && enc->size == 4 && enc->case_count > 10);
        const ClangEnum *flags = clang_mod_find_enum(m, "CFStringCompareFlags");
        CHECK(flags && flags->is_options && flags->size == 8);
        break;
    }
    case 3: {
        check_layout(m, b, "UIEdgeInsets", 32, 8);
        check_layout(m, b, "NSDirectionalEdgeInsets", 32, 8);
        check_layout(m, b, "UIOffset", 16, 8);
        check_field(m, "UIEdgeInsets", "right", 24);
        const ClangObjCInterface *view = clang_mod_find_class(m, "UIView");
        CHECK(view && view->is_defined && EQ(view->superclass, "UIResponder"));
        CHECK(clang_mod_find_protocol(m, "UITableViewDelegate"));
        const ClangObjCProperty *superview = clang_mod_find_property(m, view, "superview");
        const ClangObjCProperty *children = clang_mod_find_property(m, view, "subviews");
        CHECK(superview && superview->nullability == CLANG_NULLABLE);
        CHECK(children && children->nullability == CLANG_NONNULL);
        const ClangObjCMethod *method = clang_mod_find_method(m, view, "layoutGuideForLayoutRegion:", false);
        CHECK(method && method->is_refined_for_swift && EQ(method->swift_name, "__layoutGuideForLayoutRegion(_:)"));
        const CxxFunction *accessor = cxx_find_objc_method(b, "UITableView", "superview", false);
        CHECK(accessor && accessor->return_nullability == CXX_NULLABLE);
        const CxxEnum *options = cxx_find_enum(b, "UIViewAnimationOptions");
        CHECK(options && options->is_options && options->case_count >= 20);
        break;
    }
    case 4: {
        check_layout(m, b, "dispatch_time_t", 8, 8);
        check_layout(m, b, "dispatch_queue_t", 8, 8);
        const ClangTypedef *queue = clang_mod_find_typedef(m, "dispatch_queue_t");
        CHECK(queue && EQ(queue->swift_target, "DispatchQueue"));
        const ClangFunc *async = clang_mod_find_func(m, "dispatch_async");
        CHECK(async && async->is_refined_for_swift && async->param_count == 2 &&
              EQ(async->swift_name, "__dispatch_async"));
        const ClangFunc *sync = clang_mod_find_func(m, "dispatch_sync");
        CHECK(sync && EQ(sync->swift_name, "DispatchQueue.sync(self:execute:)"));
        const CxxFunction *create = cxx_find_function(b, "dispatch_queue_create", 0);
        CHECK(create && create->return_nullability == CXX_NONNULL &&
              create->param_count == 2 && create->params[0].nullability == CXX_NULLABLE);
        break;
    }
    case 5: {
        check_layout(m, b, "timespec", 16, 8);
        check_layout(m, b, "timeval", 16, 8);
        check_layout(m, b, "stat", 144, 8);
        check_layout(m, b, "sockaddr_in", 16, 4);
        check_layout(m, b, "pthread_t", 8, 8);
        check_field(m, "stat", "st_size", 96);
        check_field(m, "sockaddr_in", "sin_addr", 4);
        CHECK(clang_mod_find_func(m, "memcpy"));
        CHECK(clang_mod_find_func(m, "malloc"));
        const CxxFunction *length = cxx_find_function(b, "strlen", 0);
        CHECK(length && length->is_extern_c && !strcmp(length->symbol, "_strlen") &&
              !strcmp(length->swift_return_type, "Int"));
        break;
    }
    }
    cxx_free(b);
    check_cache(m, test->lookup);
    arena_free(&a);
}

static void test_submodules(const char *root, const ClangImportConfig *cfg) {
    static const LiveCase cases[] = {
        {"Foundation.NSString", "NSString"}, {"CoreGraphics.CGGeometry", "CGRect"},
        {"CoreFoundation.CFPlugInCOM", "HRESULT"},
        {"UIKit.UIGestureRecognizerSubclass", "UIGestureRecognizer"},
        {"Darwin.C.stdio", "FILE"}, {"Darwin.POSIX.sys.stat", "stat"},
        {"DispatchIntrospection", "dispatch_introspection_hook_queue_create"}
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        Arena a;
        arena_init(&a, 16384);
        ClangModule *m = clang_import_sdk(&a, root, cases[i].module, cfg);
        CHECK(m && !m->error_msg[0] && !m->stats.skipped_errors && EQ(m->name, cases[i].module));
        CHECK(clang_mod_find_type(m, cases[i].lookup) || clang_mod_find_func(m, cases[i].lookup));
        arena_free(&a);
    }
}

static int result(void) {
    printf("%u checks, %u failures\n", checks, failed);
    return failed != 0;
}

int main(int argc, char **argv) {
    if (argc != 1) {
        if ((argc != 3 && argc != 4) || strcmp(argv[1], "--sdk")) {
            fprintf(stderr, "usage: %s [--sdk root [module]]\n", argv[0]);
            return 2;
        }
        ClangImportConfig cfg;
        clang_import_config_init(&cfg);
        cfg.platform = "ios-simulator";
        cfg.export_static_inline = true;
        for (unsigned i = 0; i < sizeof(main_modules) / sizeof(main_modules[0]); ++i)
            if (argc == 3 || !strcmp(argv[3], main_modules[i].module)) test_sdk(argv[2], i, &cfg);
        if (argc == 3 || !strcmp(argv[3], "submodules")) test_submodules(argv[2], &cfg);
        return checks ? result() : 2;
    }
    test_preprocessing();
    test_annotations();
    test_modules();
    test_interop();
    return result();
}
