#define _DARWIN_C_SOURCE 1
#define _POSIX_C_SOURCE 200809L
#include "../compiler/clang_import.h"

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

/* Build with compiler/arena.c, compiler/clang_import.c and sdk/rapidmod.c. */
static unsigned checks, failures;

#define CHECK(expr) do { \
    checks++; \
    if (!(expr)) { \
        fprintf(stderr, "%s:%d: %s failed\n", __FILE__, __LINE__, #expr); \
        failures++; \
    } \
} while (0)
#define EQ(view, text) sv_eq_cstr((view), (text))

static ClangModule *from_source(Arena *arena, const char *source) {
    ClangModule *m = clang_import_buffer(arena, "fixture.h", source, (uint32_t)strlen(source), NULL);
    CHECK(m && !m->error_msg[0]);
    return m;
}

static void test_enums(Arena *arena) {
    const char *src =
        "#define NS_ENUM(t,n) ignored\n"
        "#define NS_TYPED_ENUM\n"
        "#define NS_SWIFT_NAME(x)\n"
        "typedef NS_ENUM(NSInteger, Stage) { Start = -2, Middle, End NS_SWIFT_NAME(done) = Middle + 4 }"
        " NS_SWIFT_NAME(Phase);\n"
        "typedef NS_OPTIONS(NSUInteger, Mask) { Read = 1u << 2, Write = 1u << 3,"
        " All = Read | Write, High = 1ULL << 63 };\n"
        "typedef NS_ERROR_ENUM(FailureDomain, Failure) { Failed = -1 };\n"
        "typedef enum : uint16_t { Tiny = 65535 } Small;\n"
        "typedef unsigned long Token NS_TYPED_ENUM NS_SWIFT_NAME(Handle);\n"
        "const Token TokenOne NS_SWIFT_NAME(Handle.one) = 1;\n"
        "typedef NSString * Label NS_TYPED_EXTENSIBLE_ENUM;\n"
        "extern Label const LabelUnknown;\n"
        "Label const LabelKnown = @\"known\";\n"
        "typedef int32_t Count __attribute__((swift_name(\"Total\")));\n";
    const ClangModule *m = from_source(arena, src);
    const ClangEnum *stage = clang_mod_find_enum(m, "Stage");
    CHECK(stage && stage->case_count == 3 && stage->size == 8 && EQ(stage->swift_underlying_type, "Int"));
    CHECK(stage && clang_mod_find_enum(m, "Phase") == stage && clang_mod_find_typedef(m, "Stage"));
    const ClangEnumCase *end = clang_mod_find_enum_case(m, "done");
    CHECK(end && end->value == 3 && EQ(end->name, "End"));
    const ClangEnum *mask = clang_mod_find_enum(m, "Mask");
    CHECK(mask && mask->is_options && mask->case_count == 4 && mask->align == 8);
    if (mask && mask->case_count == 4) {
        CHECK(mask->cases[2].uvalue == 12);
        CHECK(mask->cases[3].uvalue == (UINT64_C(1) << 63));
        CHECK(EQ(mask->cases[3].raw_value_str, "9223372036854775808"));
    }
    const ClangEnum *failure = clang_mod_find_enum(m, "Failure");
    CHECK(failure && failure->size == 8 && EQ(failure->c_underlying_type, "NSInteger"));
    const ClangEnum *small = clang_mod_find_enum(m, "Small");
    CHECK(small && small->size == 2 && small->case_count == 1 && small->cases[0].is_unsigned);
    const ClangEnum *token = clang_mod_find_enum(m, "Handle");
    CHECK(token && token->is_typed_enum && !token->is_extensible && token->case_count == 1);
    const ClangTypedef *td = clang_mod_find_typedef(m, "Token");
    CHECK(td && td->is_typed_enum && EQ(td->swift_name, "Handle"));
    const ClangConst *one = clang_mod_find_const(m, "Handle.one");
    CHECK(one && EQ(one->value, "1") && EQ(one->swift_type, "Handle"));
    const ClangEnum *label = clang_mod_find_enum(m, "Label");
    CHECK(label && label->is_extensible && label->case_count == 2 && label->size == 8);
    const ClangEnumCase *known = clang_mod_find_enum_case(m, "LabelKnown");
    CHECK(known && EQ(known->raw_value_str, "\"known\""));
    const ClangType *total = clang_mod_find_type(m, "Total");
    CHECK(total && total->kind == CLANG_TYPE_TYPEDEF && total->size == 4);
}

typedef struct { uint8_t kind; double value; } Part;
typedef struct {
    char lead;
    Part parts[2][3];
    unsigned short lanes[3];
    struct { int32_t x, y; } origin;
    union { double d; uint8_t bytes[8]; };
    uint32_t *next;
    char tail;
} Packet;

static void test_layout(Arena *arena) {
    const ClangModule *m = from_source(arena,
        "#define ROWS (1 + 1)\n"
        "enum { Columns = 3 };\n"
        "typedef struct { uint8_t kind; double value; } Part;\n"
        "typedef unsigned short int Lanes[Columns];\n"
        "typedef struct Frame { char lead; Part parts[ROWS][Columns]; Lanes lanes;"
        " struct { int32_t x, y; } origin; union { double d; uint8_t bytes[8]; };"
        " uint32_t *next; char tail; } Packet;\n"
        "struct __attribute__((packed)) SmallRecord { char lead; uint32_t word; };\n"
        "struct Aligned { char a; _Alignas(16) int b; };\n"
        "typedef struct Link Link; struct Link { uint8_t tiny; Link *next; };\n"
        "struct Pair { Link first, second; };\n"
        "typedef struct UnitTag Unit; struct UnitTag { int x; }; struct Container { Unit pair[2]; };\n"
        "#pragma pack(push, 2)\nstruct Packed { char a; int b; };\n#pragma pack(pop)\n"
        "struct AfterPack { char a; int b; };\n"
        "struct Sized { uint16_t data[32 / sizeof(uint16_t)]; long unsigned int value; };\n"
        "struct Dispatch { void (*(*get)(int))(void); int next; };\n"
        "struct Bits { unsigned a:3, b:4; char last; };\n"
        "struct List { uint32_t len; double values[]; };\n");
    const ClangStruct *p = clang_mod_find_struct(m, "Packet");
    CHECK(p && p->is_defined && p->field_count == 8 && p == clang_mod_find_struct(m, "Frame"));
    if (p && p->field_count == 8) {
        CHECK(p->size == sizeof(Packet) && p->align == _Alignof(Packet) && p->stride == p->size);
#define FIELD(i, member) do { \
    const ClangField *f = &p->fields[i]; \
    CHECK(EQ(f->name, #member)); \
    CHECK(f->byte_offset == offsetof(Packet, member)); \
    CHECK(f->size == sizeof(((Packet *)0)->member)); \
} while (0)
        FIELD(0, lead);
        FIELD(1, parts);
        FIELD(2, lanes);
        FIELD(3, origin);
        FIELD(4, d);
        FIELD(5, bytes);
        FIELD(6, next);
        FIELD(7, tail);
#undef FIELD
        CHECK(p->fields[1].is_array && p->fields[1].array_count == 6 && p->fields[1].align == _Alignof(Part));
        CHECK(EQ(p->fields[1].swift_type, "((Part, Part, Part), (Part, Part, Part))"));
    }
    const ClangTypedef *lanes = clang_mod_find_typedef(m, "Lanes");
    CHECK(lanes && lanes->size == 6 && lanes->align == 2 && lanes->array_count == 3);
    const ClangStruct *small = clang_mod_find_struct(m, "SmallRecord");
    CHECK(small && small->size == 5 && small->align == 1 && small->fields[1].byte_offset == 1);
    const ClangStruct *aligned = clang_mod_find_struct(m, "Aligned");
    CHECK(aligned && aligned->size == 32 && aligned->fields[1].byte_offset == 16);
    const ClangStruct *pair = clang_mod_find_struct(m, "Pair");
    CHECK(pair && pair->size == 32 && pair->fields[1].byte_offset == 16);
    const ClangStruct *packed = clang_mod_find_struct(m, "Packed");
    const ClangStruct *after = clang_mod_find_struct(m, "AfterPack");
    CHECK(packed && packed->size == 6 && packed->align == 2 && packed->fields[1].byte_offset == 2);
    CHECK(after && after->size == 8 && after->align == 4 && after->fields[1].byte_offset == 4);
    const ClangStruct *sized = clang_mod_find_struct(m, "Sized");
    CHECK(sized && sized->size == 40 && sized->align == 8 && sized->fields[0].array_count == 16);
    const ClangStruct *dispatch = clang_mod_find_struct(m, "Dispatch");
    CHECK(dispatch && dispatch->field_count == 2 && EQ(dispatch->fields[0].name, "get") &&
          dispatch->fields[1].byte_offset == 8 && dispatch->size == 16);
    const ClangStruct *container = clang_mod_find_struct(m, "Container");
    CHECK(container && container->size == 8 && container->align == 4);
    const ClangStruct *bits = clang_mod_find_struct(m, "Bits");
    CHECK(bits && bits->size == 4 && bits->fields[1].bit_offset == 3 && bits->fields[2].byte_offset == 1);
    const ClangStruct *list = clang_mod_find_struct(m, "List");
    CHECK(list && list->size == 8 && list->fields[1].is_array && !list->fields[1].size);
}

static void test_constants_and_functions(Arena *arena) {
    const ClangModule *m = from_source(arena,
        "#define BASE 0x20u\n#define STEP (BASE + 3)\n"
        "#define VERSION \"2.1\"\n#define COPY_VERSION VERSION\n"
        "#define FRACTION (-1.5e-2f)\n#define REMOVED 3\n#undef REMOVED\n"
        "#define WRONG (UNDECLARED + 1)\n"
        "static const int width = STEP * 2, height = 9;\n"
        "extern const double scale;\nconst double scale = 1.125;\n"
        "const char banner[] = \"semi;colon\";\n"
        "typedef int (*Callback)(void *);\n"
        "extern \"C\" { extern const char * _Nullable lookup(const char * _Nonnull key, Callback cb)"
        " NS_SWIFT_NAME(find(_:using:)); }\n"
        "extern void logLine(const char *fmt, ...);\n"
        "static inline int secret(void) { return 4; }\n"
        "extern void stop(void);\n");
    const ClangConst *width = clang_mod_find_const(m, "width");
    const ClangConst *scale = clang_mod_find_const(m, "scale");
    const ClangConst *banner = clang_mod_find_const(m, "banner");
    const ClangConst *version = clang_mod_find_const(m, "COPY_VERSION");
    const ClangConst *fraction = clang_mod_find_const(m, "FRACTION");
    CHECK(width && EQ(width->value, "70") && clang_mod_find_const(m, "height"));
    CHECK(scale && scale->is_float && EQ(scale->value, "1.125"));
    CHECK(banner && banner->is_string && EQ(banner->value, "\"semi;colon\""));
    CHECK(version && version->is_string && EQ(version->value, "\"2.1\""));
    CHECK(fraction && fraction->is_float && EQ(fraction->swift_type, "Float"));
    CHECK(!clang_mod_find_const(m, "REMOVED") && !clang_mod_find_const(m, "WRONG"));
    const ClangFunc *f = clang_mod_find_func(m, "find(_:using:)");
    CHECK(f && f == clang_mod_find_func(m, "lookup") && f == clang_mod_find_func(m, "find"));
    if (f && f->param_count == 2) {
        CHECK(f->is_extern && EQ(f->mangled_sym, "_lookup") && f->return_nullability == CLANG_NULLABLE);
        CHECK(EQ(f->swift_return_type, "UnsafePointer<CChar>"));
        CHECK(f->params[0].nullability == CLANG_NONNULL && EQ(f->params[0].name, "key"));
        CHECK(EQ(f->params[1].swift_type, "OpaquePointer"));
    } else CHECK(false);
    const ClangFunc *log = clang_mod_find_func(m, "logLine");
    CHECK(log && log->is_variadic && log->param_count == 1);
    const ClangFunc *stop = clang_mod_find_func(m, "stop");
    CHECK(stop && !stop->param_count && !clang_mod_find_func(m, "secret"));
    CHECK(!clang_mod_find_const(NULL, "unknown") && !clang_mod_find_type(m, NULL));
}

static void test_objc(Arena *arena) {
    const ClangModule *m = from_source(arena,
        "#define NS_ASSUME_NONNULL_BEGIN\n#define NS_ASSUME_NONNULL_END\n"
        "@class Item;\ntypedef Item *Key NS_TYPED_EXTENSIBLE_ENUM;\n"
        "typedef Key KeyAlias;\ntypedef Item * _Nullable Maybe;\n"
        "typedef Item * _Null_unspecified Unspecified;\ntypedef int Scalar;\n"
        "NS_ASSUME_NONNULL_BEGIN\n"
        "@protocol Shared, Source;\n"
        "@protocol Shared <Source>\n@optional\n"
        "@property (weak, nullable) id<Source> source;\n"
        "- (nullable Item *)fetch:(NSString * _Nonnull)key error:(id _Nullable)error;\n"
        "@required\n- (void)finish;\n@end\n"
        "@interface Shared : Root @end\n"
        "@interface Root\n@property (nonatomic, readonly, getter=isReady) BOOL ready;\n"
        "+ (instancetype)create;\n@end\n"
        "@interface Mid : Root\n- (void)refresh;\n@end\n"
        "@interface Leaf (Before)\n- (void)early;\n@end\n"
        "@interface Leaf : Mid <Shared>\n"
        "@property (nonatomic, copy, setter=rename:) NSString * _Nullable title;\n"
        "@property (class, readonly) Item * _Nonnull current;\n"
        "@property (nonatomic) Item *implicit;\n"
        "@property KeyAlias key;\n@property Maybe maybe;\n"
        "@property Unspecified unspecified;\n@property Scalar number;\n"
        "- (Item * _Nullable)load:(Item * _Nonnull)item at:(NSInteger)index NS_SWIFT_NAME(load(_:at:));\n"
        "- (void)run:(void (^ _Nullable)(int))block;\n@end\n"
        "@interface Leaf (Extra) <Source> - (void)extra; @end\n"
        "@interface Leaf () @property (readonly) int count; @end\n"
        "NS_ASSUME_NONNULL_END\n"
        "@interface Last @property Item *value; @end\n"
        "#define NS_HEADER_AUDIT_BEGIN(...)\n"
        "NS_HEADER_AUDIT_BEGIN(nullability, sendability)\n"
        "extern __attribute__((visibility(\"default\"))) @interface Visible\n"
        "@property Item *value;\n@end\nNS_HEADER_AUDIT_END(nullability, sendability)\n");
    const ClangObjCInterface *proto = clang_mod_find_protocol(m, "Shared");
    const ClangObjCInterface *cls = clang_mod_find_class(m, "Shared");
    CHECK(proto && proto->is_protocol && cls && cls != proto && !cls->is_protocol);
    CHECK(proto && proto->protocol_count == 1 && EQ(proto->protocols[0], "Source"));
    CHECK(proto && proto->property_count == 1 && proto->properties[0].is_optional &&
          proto->properties[0].is_weak && proto->properties[0].is_nullable);
    const ClangObjCMethod *fetch = clang_mod_find_method(m, proto, "fetch:error:", false);
    CHECK(fetch && fetch->is_optional && fetch->return_nullability == CLANG_NULLABLE &&
          fetch->param_count == 2 && fetch->params[1].nullability == CLANG_NULLABLE);
    const ClangObjCMethod *finish = clang_mod_find_method(m, proto, "finish", false);
    CHECK(finish && !finish->is_optional);
    const ClangObjCInterface *leaf = clang_mod_find_class(m, "Leaf");
    CHECK(leaf && leaf->category_count == 3 && leaf->protocol_count == 2 && EQ(leaf->superclass, "Mid"));
    CHECK(leaf && clang_mod_superclass(m, clang_mod_superclass(m, leaf)) == clang_mod_find_class(m, "Root"));
    CHECK(clang_mod_find_method(m, leaf, "create", true) && !clang_mod_find_method(m, leaf, "create", false));
    CHECK(clang_mod_find_method(m, leaf, "early", false) && clang_mod_find_method(m, leaf, "extra", false));
    const ClangObjCProperty *ready = clang_mod_find_property(m, leaf, "ready");
    CHECK(ready && ready->is_readonly && EQ(ready->getter_name, "isReady"));
    const ClangObjCProperty *title = clang_mod_find_property(m, leaf, "title");
    CHECK(title && title->is_copy && title->is_nullable && EQ(title->setter_name, "rename:"));
    const ClangObjCProperty *current = clang_mod_find_property(m, leaf, "current");
    CHECK(current && current->is_class_prop && current->nullability == CLANG_NONNULL && EQ(current->swift_type, "Item"));
    const ClangObjCProperty *implicit = clang_mod_find_property(m, leaf, "implicit");
    CHECK(implicit && implicit->nullability == CLANG_NONNULL);
    const ClangObjCProperty *key = clang_mod_find_property(m, leaf, "key");
    const ClangObjCProperty *maybe = clang_mod_find_property(m, leaf, "maybe");
    const ClangObjCProperty *unspecified = clang_mod_find_property(m, leaf, "unspecified");
    const ClangObjCProperty *number = clang_mod_find_property(m, leaf, "number");
    CHECK(key && key->nullability == CLANG_NONNULL);
    CHECK(maybe && maybe->nullability == CLANG_NULLABLE);
    CHECK(unspecified && unspecified->nullability == CLANG_NULLABILITY_UNSPECIFIED);
    CHECK(number && number->nullability == CLANG_NULLABILITY_UNSPECIFIED);
    const ClangObjCMethod *load = clang_mod_find_method(m, leaf, "load:at:", false);
    CHECK(load && EQ(load->swift_name, "load(_:at:)") && load->return_nullability == CLANG_NULLABLE &&
          load->param_count == 2 && load->params[0].nullability == CLANG_NONNULL && EQ(load->params[1].swift_type, "Int"));
    const ClangObjCMethod *run = clang_mod_find_method(m, leaf, "run:", false);
    CHECK(run && run->param_count == 1 && run->params[0].nullability == CLANG_NULLABLE);
    const ClangObjCProperty *last = clang_mod_find_property(m, clang_mod_find_interface(m, "Last"), "value");
    CHECK(last && last->nullability == CLANG_NULLABILITY_UNSPECIFIED);
    const ClangObjCInterface *visible = clang_mod_find_class(m, "Visible");
    const ClangObjCProperty *prop = clang_mod_find_property(m, visible, "value");
    CHECK(prop && prop->nullability == CLANG_NONNULL);
}

static void write_header(const char *path, const char *src) {
    FILE *fp = fopen(path, "w");
    CHECK(fp != NULL);
    if (!fp) return;
    CHECK(fputs(src, fp) >= 0);
    CHECK(fclose(fp) == 0);
}

static void test_modulemap(Arena *arena) {
    char dir[] = "import-test.XXXXXX";
    if (!mkdtemp(dir) || chdir(dir)) { CHECK(false); return; }
    const char *dirs[] = {"Sample.framework", "Sample.framework/Modules", "Sample.framework/Headers",
                          "inc", "inc/inner"};
    for (size_t i = 0; i < sizeof(dirs) / sizeof(*dirs); i++) CHECK(!mkdir(dirs[i], 0700));
    const char *map = "Sample.framework/Modules/module.modulemap";
    write_header(map,
        "framework module Sample [system] [extern_c] {\n"
        " umbrella header \"Sample.h\" export * module * { export * }\n"
        " link \"c\" link framework \"Support\" link framework \"Support\"\n"
        " explicit module Tools { header \"Tools.h\" link \"extra\" export *\n"
        "   explicit module More { header \"More.h\" } }\n"
        " explicit module Public { header \"Public.h\" } export Public\n"
        "} module Other { header \"Missing.h\" }\n");
    write_header("Sample.framework/Headers/Sample.h",
        "#if __has_include(<Sample/Types.h>)\n#import <Sample/Types.h>\n#endif\n"
        "#import \"Types.h\"\nextern Value sample(void);\n"
        "extern char * _Nullable fetchValue(int pos) NS_SWIFT_NAME(fetch(at:));\n");
    write_header("Sample.framework/Headers/Types.h",
        "#define REVISION 17\ntypedef struct { double x, y; } Value;\n");
    write_header("Sample.framework/Headers/Tools.h", "extern int tool(void);\n");
    write_header("Sample.framework/Headers/More.h", "extern int more(void);\n");
    write_header("Sample.framework/Headers/Public.h", "@interface View\n- (void)draw;\n@end\n");
    const ClangModule *m = clang_import_modulemap(arena, map, NULL, NULL);
    CHECK(m && !m->error_msg[0] && m->is_framework && m->export_all && EQ(m->name, "Sample"));
    CHECK(m && m->stats.headers_parsed == 3 && m->stats.skipped_errors == 0);
    CHECK(m && m->link_framework_count == 1 && EQ(m->link_frameworks[0], "Support") &&
          m->link_lib_count == 1 && EQ(m->link_libs[0], "c"));
    CHECK(clang_mod_find_class(m, "View") && clang_mod_find_const(m, "REVISION"));
    CHECK(clang_mod_find_func(m, "sample") && !clang_mod_find_func(m, "tool") && !clang_mod_find_func(m, "more"));
    const ClangModule *sub = clang_import_modulemap(arena, map, "Sample.Tools", NULL);
    CHECK(sub && clang_mod_find_func(sub, "tool") && !clang_mod_find_func(sub, "more") &&
          !clang_mod_find_func(sub, "sample") && sub->link_lib_count == 2 && sub->link_framework_count == 1);
    sub = clang_import_modulemap(arena, map, "Sample.Tools.More", NULL);
    CHECK(sub && clang_mod_find_func(sub, "more") && !clang_mod_find_func(sub, "tool"));
    const ClangModule *inferred = clang_import_modulemap(arena, map, "Sample.Types", NULL);
    CHECK(inferred && !inferred->error_msg[0] && inferred->export_all &&
          clang_mod_find_struct(inferred, "Value") && !clang_mod_find_func(inferred, "sample"));
    const ClangModule *direct = clang_import_header(arena, "Sample.framework/Headers/Sample.h", NULL);
    CHECK(direct && direct->stats.headers_parsed == 2 && clang_mod_find_struct(direct, "Value"));
    const ClangModule *missing = clang_import_modulemap(arena, map, "Unknown", NULL);
    CHECK(missing && missing->error_msg[0] && !missing->func_count);
    CHECK(clang_import_write_rapidmod(m, "sample.rapidmod", NULL, NULL) == 0);
    RMod *rmod = rmod_open("sample.rapidmod");
    CHECK(rmod && rmod_find_decl(rmod, "sample") && rmod_find_decl(rmod, "Value") &&
          rmod_find_decl(rmod, "-View.draw:") == NULL && rmod_find_decl(rmod, "-View.draw"));
    const RModDeclRef *ref = rmod ? rmod_find_decl(rmod, "fetch") : NULL;
    CHECK(ref && ref->kind == RMOD_DECL_FUNC);
    if (ref && ref->kind == RMOD_DECL_FUNC) {
        const RModFunc *fn = &rmod->funcs[ref->index];
        CHECK(!strcmp(rmod_str(rmod, fn->mangled_sym_off), "_fetchValue"));
        CHECK(!strcmp(rmod_str(rmod, fn->return_type_off), "UnsafeMutablePointer<CChar>?"));
        CHECK(fn->param_count == 1 && !strcmp(rmod_str(rmod, rmod->params[fn->param_start].label_off), "at"));
    }
    if (rmod) rmod_close(rmod);

    write_header("module.modulemap",
        "module Ignore { header \"missing.h\" exclude header \"inc/first.h\" }\n"
        "module Pack { umbrella \"inc\" exclude header \"inc/skip.h\" private header \"inc/private.h\""
        " textual header \"inc/macro.h\" export * use Helper link \"sys\" }\n");
    write_header("inc/first.h", "#include \"macro.h\"\nextern int first(void);\n");
    write_header("inc/inner/second.h", "extern int second(void);\n");
    write_header("inc/skip.h", "extern int skipped(void);\n");
    write_header("inc/private.h", "extern int hidden(void);\n");
    write_header("inc/macro.h", "#define EXPORTED 42\n");
    const ClangModule *pack = clang_import_modulemap(arena, "module.modulemap", "Pack", NULL);
    CHECK(pack && !pack->error_msg[0] && pack->stats.headers_parsed == 3 && !pack->stats.skipped_errors);
    CHECK(pack && pack->import_count == 1 && EQ(pack->imports[0], "Helper"));
    CHECK(pack && pack->func_count == 2 && clang_mod_find_func(pack, "first") && clang_mod_find_func(pack, "second"));
    CHECK(clang_mod_find_const(pack, "EXPORTED") && !clang_mod_find_func(pack, "hidden") &&
          !clang_mod_find_func(pack, "skipped"));
    write_header("forward.modulemap", "extern module Pack \"module.modulemap\"\n");
    const ClangModule *forward = clang_import_modulemap(arena, "forward.modulemap", "Pack", NULL);
    CHECK(forward && !forward->error_msg[0] && clang_mod_find_func(forward, "second"));
    CHECK(!unlink("forward.modulemap"));
    write_header("module.modulemap", "module Broken { header \"oops.h\"");
    CHECK(clang_import_modulemap(arena, "module.modulemap", NULL, NULL)->error_msg[0]);

    const char *files[] = {map, "Sample.framework/Headers/Sample.h", "Sample.framework/Headers/Types.h",
        "Sample.framework/Headers/Tools.h", "Sample.framework/Headers/More.h", "Sample.framework/Headers/Public.h",
        "sample.rapidmod", "module.modulemap", "inc/first.h", "inc/inner/second.h", "inc/skip.h",
        "inc/private.h", "inc/macro.h"};
    for (size_t i = 0; i < sizeof(files) / sizeof(*files); i++) CHECK(!unlink(files[i]));
    for (size_t i = sizeof(dirs) / sizeof(*dirs); i > 0; i--) CHECK(!rmdir(dirs[i - 1]));
    CHECK(!chdir(".."));
    CHECK(!rmdir(dir));
}

static void test_config(Arena *arena) {
    ClangImportConfig config;
    clang_import_config_init(&config);
    config.export_defines = false;
    config.export_static_inline = true;
    config.enable_objc = false;
    const char *defines[] = {"ACTIVE=1"};
    config.defines = defines;
    config.define_count = 1;
    const char src[] = "#if ACTIVE && !defined(__OBJC__)\n#define K 5\n"
                       "static inline int helper(void) { return K; }\n#endif\n";
    const ClangModule *m = clang_import_buffer(arena, "opts.h", src, sizeof(src) - 1, &config);
    const ClangFunc *fn = clang_mod_find_func(m, "helper");
    CHECK(fn && fn->is_static && fn->is_inline && m->const_count == 0);
    const ClangModule *bad = from_source(arena,
        "#define BAD_DIV (1 / 0)\n#define BAD_END (4 + )\n"
        "#define WRAP (9223372036854775807LL + 1)\n"
        "typedef NS_ENUM(NSInteger, Edges) { Top = 9223372036854775807LL, Wrap };\n");
    CHECK(!clang_mod_find_const(bad, "BAD_DIV") && !clang_mod_find_const(bad, "BAD_END"));
    const ClangConst *wrap = clang_mod_find_const(bad, "WRAP");
    CHECK(wrap && EQ(wrap->value, "-9223372036854775808"));
}

static void test_growth(Arena *arena) {
    size_t cap = 256 * 1024, used = 0;
    char *source = malloc(cap);
    if (!source) { CHECK(false); return; }
    for (unsigned i = 0; i < 1024; i++) {
        int n = snprintf(source + used, cap - used,
                         "typedef struct { int n; } Rec%u; extern Rec%u get%u(void);\n#define NUMBER%u %u\n",
                         i, i, i, i, i);
        if (n < 0 || (size_t)n >= cap - used) { CHECK(false); free(source); return; }
        used += (size_t)n;
    }
    const ClangModule *m = from_source(arena, source);
    free(source);
    CHECK(m && m->struct_count == 1024 && m->func_count == 1024 && m->const_count == 1024);
    for (unsigned i = 0; i < 1024; i++) {
        char name[32];
        snprintf(name, sizeof(name), "Rec%u", i);
        const ClangType *t = clang_mod_find_type(m, name);
        CHECK(t && t->size == 4 && clang_mod_find_struct(m, name) && clang_mod_find_typedef(m, name));
        snprintf(name, sizeof(name), "get%u", i);
        CHECK(clang_mod_find_func(m, name));
        snprintf(name, sizeof(name), "NUMBER%u", i);
        CHECK(clang_mod_find_const(m, name));
    }
}

/* Optional integration run with a locally installed SDK. Supply a map path,
 * module name, then a list of declaration names to resolve. */
static void test_sdk(Arena *arena, int argc, char **argv) {
    ClangImportConfig cfg;
    clang_import_config_init(&cfg);
    const char *inc[] = {getenv("SDK_INCLUDE"), getenv("RESOURCE_INCLUDE")};
    const char *fw[] = {getenv("SDK_FRAMEWORKS")};
    cfg.include_dirs = inc;
    cfg.include_dir_count = 2;
    cfg.framework_dirs = fw;
    cfg.framework_dir_count = 1;
    const ClangModule *m = !strcmp(argv[2], "-") ? clang_import_header(arena, argv[1], &cfg)
                            : clang_import_modulemap(arena, argv[1], argv[2], &cfg);
    CHECK(m && !m->error_msg[0] && m->stats.headers_parsed);
    if (!m) return;
    printf("%.*s %u headers, %u structs, %u enums, %u functions, %u interfaces, %u skipped, %.2f ms\n",
        (int)m->name.len, m->name.ptr, m->stats.headers_parsed, m->struct_count, m->enum_count,
        m->func_count, m->interface_count, m->stats.skipped_errors, m->stats.elapsed_ms);
    for (int i = 3; i < argc; i++) {
        const char *name = argv[i];
        bool found = clang_mod_find_struct(m, name) || clang_mod_find_enum(m, name) ||
            clang_mod_find_func(m, name) || clang_mod_find_interface(m, name) ||
            clang_mod_find_const(m, name) || clang_mod_find_typedef(m, name);
        if (!found) fprintf(stderr, "missing %s\n", name);
        CHECK(found);
    }
}

static void test_relative_parent_imports(Arena *arena) {
    char saved_cwd[4096];
    if (!getcwd(saved_cwd, sizeof(saved_cwd))) { CHECK(false); return; }
    char dir[] = "rel-import.XXXXXX";
    if (!mkdtemp(dir) || chdir(dir)) { CHECK(false); return; }
    const char *dirs[] = {"pkg", "pkg/include", "pkg/include/sub", "alt", "fw", "fw/Headers", "fw/Modules", "other"};
    for (size_t i = 0; i < sizeof(dirs) / sizeof(*dirs); i++) CHECK(!mkdir(dirs[i], 0700));

    write_header("pkg/Base.h", "typedef int BaseValue;\nextern BaseValue base_get(void);\n");
    write_header("pkg/Helper.h", "#import \"Base.h\"\nextern BaseValue helper_get(void);\n");
    write_header("pkg/include/Umbrella.h",
        "#if __has_include(\"../Base.h\")\n"
        "#import \"../Base.h\"\n"
        "#endif\n"
        "#import \"../Helper.h\"\n"
        "#import \"sub/Deep.h\"\n");
    write_header("pkg/include/sub/Deep.h",
        "#include \"../../Base.h\"\n"
        "extern BaseValue deep_get(void);\n");
    write_header("pkg/include/module.modulemap",
        "module RelPkg {\n"
        "    umbrella header \"Umbrella.h\"\n"
        "    export *\n"
        "}\n");
    write_header("alt/module.modulemap",
        "module AltPkg {\n"
        "    umbrella header \"../pkg/include/Umbrella.h\"\n"
        "    export *\n"
        "}\n");
    write_header("other/Sibling.h", "extern int sibling_get(void);\n");
    write_header("fw/Modules/module.modulemap",
        "framework module SymPkg {\n"
        "    umbrella header \"SymUmbrella.h\"\n"
        "    export *\n"
        "}\n");
    write_header("pkg/include/SymUmbrella.h",
        "#if __has_include(\"../Base.h\")\n"
        "#import \"../Base.h\"\n"
        "#endif\n"
        "#import \"Sibling.h\"\n");
    CHECK(!symlink("../../pkg/include/SymUmbrella.h", "fw/Headers/SymUmbrella.h"));
    CHECK(!symlink("../../other/Sibling.h", "fw/Headers/Sibling.h"));

    for (int use_cache = 0; use_cache <= 1; use_cache++) {
        ClangImportConfig cfg;
        clang_import_config_init(&cfg);
        if (use_cache) cfg.file_cache = clang_file_cache_new(arena);

        const ClangModule *m = clang_import_modulemap(arena, "pkg/include/module.modulemap", "RelPkg", &cfg);
        CHECK(m && !m->error_msg[0] && m->stats.skipped_errors == 0);
        CHECK(m && clang_mod_find_func(m, "base_get") && clang_mod_find_func(m, "helper_get") &&
              clang_mod_find_func(m, "deep_get"));
        CHECK(m && m->stats.headers_parsed == 4);

        ClangText txt;
        CHECK(clang_import_text(arena, "pkg/include/module.modulemap", "RelPkg", &cfg, &txt));
        CHECK(!txt.trouble && txt.include_count == 4);
        CHECK(strstr(txt.text.ptr, "/../") == NULL && strstr(txt.text.ptr, "/./") == NULL);
        for (uint32_t i = 0; i < txt.include_count; i++) {
            CHECK(txt.includes[i].file && strstr(txt.includes[i].file, "/../") == NULL &&
                  strstr(txt.includes[i].file, "/./") == NULL);
        }

        const ClangModule *alt = clang_import_modulemap(arena, "alt/module.modulemap", "AltPkg", &cfg);
        CHECK(alt && !alt->error_msg[0] && alt->stats.skipped_errors == 0);
        CHECK(alt && clang_mod_find_func(alt, "base_get") && clang_mod_find_func(alt, "helper_get") &&
              clang_mod_find_func(alt, "deep_get"));

        const ClangModule *sym = clang_import_modulemap(arena, "fw/Modules/module.modulemap", "SymPkg", &cfg);
        CHECK(sym && !sym->error_msg[0] && sym->stats.skipped_errors == 0);
        CHECK(sym && clang_mod_find_func(sym, "base_get") && clang_mod_find_func(sym, "sibling_get"));
    }

    const char *rm_files[] = {
        "fw/Headers/Sibling.h", "fw/Headers/SymUmbrella.h", "fw/Modules/module.modulemap",
        "other/Sibling.h", "alt/module.modulemap", "pkg/include/SymUmbrella.h",
        "pkg/include/module.modulemap", "pkg/include/sub/Deep.h", "pkg/include/Umbrella.h",
        "pkg/Helper.h", "pkg/Base.h"
    };
    for (size_t i = 0; i < sizeof(rm_files) / sizeof(*rm_files); i++) CHECK(!unlink(rm_files[i]));
    for (size_t i = sizeof(dirs) / sizeof(*dirs); i > 0; i--) CHECK(!rmdir(dirs[i - 1]));
    CHECK(!chdir(saved_cwd));
    CHECK(!rmdir(dir));
}

static void test_int128_structs(Arena *arena) {
    const ClangModule *m = from_source(arena,
        "typedef __uint128_t WideAlias;\n"
        "typedef struct { __uint128_t value; } _wd __attribute__((swift_name(\"WideWord\")));\n"
        "typedef struct { __int128_t value; } _swd __attribute__((swift_name(\"SignedWideWord\")));\n"
        "typedef struct { unsigned __int128 value; } _uwd __attribute__((swift_name(\"UWideWord\")));\n"
        "typedef struct { __int128 value; } _iwd __attribute__((swift_name(\"IWideWord\")));\n"
        "typedef struct { uint64_t a; __uint128_t b; } _mixed __attribute__((swift_name(\"WideMixed\")));\n"
        "typedef struct { WideAlias value; } _awd __attribute__((swift_name(\"AliasWideWord\")));\n");
    const ClangStruct *wd = clang_mod_find_struct(m, "WideWord");
    CHECK(wd && wd->is_defined && wd->size == 16 && wd->align == 16 && wd->field_count == 1);
    const ClangStruct *swd = clang_mod_find_struct(m, "SignedWideWord");
    CHECK(swd && swd->is_defined && swd->size == 16 && swd->align == 16 && swd->field_count == 1);
    const ClangStruct *uwd = clang_mod_find_struct(m, "UWideWord");
    CHECK(uwd && uwd->is_defined && uwd->size == 16 && uwd->align == 16 && uwd->field_count == 1);
    const ClangStruct *iwd = clang_mod_find_struct(m, "IWideWord");
    CHECK(iwd && iwd->is_defined && iwd->size == 16 && iwd->align == 16 && iwd->field_count == 1);
    const ClangStruct *mx = clang_mod_find_struct(m, "WideMixed");
    CHECK(mx && mx->is_defined && mx->size == 32 && mx->align == 16 && mx->field_count == 2);
    if (mx && mx->field_count == 2) {
        CHECK(mx->fields[0].byte_offset == 0 && mx->fields[0].size == 8);
        CHECK(mx->fields[1].byte_offset == 16 && mx->fields[1].size == 16);
    }
    const ClangStruct *awd = clang_mod_find_struct(m, "AliasWideWord");
    CHECK(awd && awd->is_defined && awd->size == 16 && awd->align == 16 && awd->field_count == 1);
}

int main(int argc, char **argv) {
    Arena arena;
    arena_init(&arena, 4096);
    test_enums(&arena);
    test_layout(&arena);
    test_int128_structs(&arena);
    test_constants_and_functions(&arena);
    test_objc(&arena);
    test_modulemap(&arena);
    test_relative_parent_imports(&arena);
    test_config(&arena);
    test_growth(&arena);
    if (argc >= 3) test_sdk(&arena, argc, argv);
    arena_free(&arena);
    printf("%u checks, %u failures\n", checks, failures);
    return failures != 0;
}
