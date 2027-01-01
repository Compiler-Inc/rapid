/* test_sdk_symbols: the module list, the stub reader and the symbols of the SDK image.
 * usage: test_sdk_symbols                small inputs, nothing else needed
 *        test_sdk_symbols --work <dir> [<out>]   checks extracted files of a real SDK; with <out>
 *            also loads all declarations and writes what does not fit to files there */
#include "../compiler/parser.h"
#include "../sdk/build_bodies.h"
#include "../sdk/build_exports.h"
#include "../sdk/build_symbols.h"
#include "../sdk/json_cursor.h"
#include "../sdk/modulemap.h"
#include "../sdk/sdk_build.h"
#include "../sdk/sdk_image_format.h"
#include "../sdk/target.h"
#include "../sdk/tbd.h"

#include <stdlib.h>
#include <time.h>
#include <unistd.h>

static int passed, failed;

static void check(bool ok, const char *what) {
    if (ok) { passed++; return; }
    failed++;
    printf("FAIL %s\n", what);
}

/* ---- Module maps ---- */

static const char MAP[] =
    "// a comment\n"
    "framework module Kit [system] [extern_c] {\n"
    "  umbrella header \"Kit.h\" { size 10 }\n"
    "  export *\n  module * { export * }\n"
    "  explicit module Sub { requires !swift, objc\n header \"Sub.h\"\n export Kit.Other\n }\n"
    "  link framework \"Kit\"\n}\n"
    "/* two\n lines */\n"
    "module zed { textual header \"z.h\"\n private textual header \"y.h\"\n exclude header \"x.h\"\n"
    "  link \"z\"\n config_macros [exhaustive] A, B\n conflict Kit, \"no\"\n use Kit\n umbrella \"dir\" }\n"
    "module zed.in.ner { header \"i.h\" }\n"
    "module zed.in { config_macros\n export_as Kit }\n";

static void test_maps(void) {
    Arena a;
    arena_init(&a, 4096);
    MmMap m;
    mm_init(&m, &a);
    check(mm_parse(&m, "test", sv_from_cstr(MAP)) && mm_finish(&m), "module map is read");
    MmModule *kit = m.modules, *zed = kit ? kit->next : NULL;
    check(kit && kit->framework && kit->is_system && sv_eq_cstr(kit->name, "Kit"), "framework module");
    check(kit && kit->exports.count == 1 && kit->links.count == 1 &&
          sv_eq_cstr(kit->links.items[0], "framework Kit"), "exports and links");
    MmModule *sub = kit ? mm_child(kit, sv_from_cstr("Sub")) : NULL;
    check(sub && sub->is_explicit && sub->requires.count == 2 && sv_eq_cstr(sub->requires.items[0], "!swift") &&
          sv_eq_cstr(sub->exports.items[0], "Kit.Other"), "explicit submodule");
    check(kit && mm_child(kit, sv_from_cstr("*")) != NULL, "inferred submodule");
    check(zed && !zed->next && zed->headers.count == 4 && sv_eq_cstr(zed->headers.items[1], "private textual header y.h"),
          "header kinds");
    MmModule *in = zed ? mm_child(zed, sv_from_cstr("in")) : NULL;
    check(in && mm_child(in, sv_from_cstr("ner")) && sv_eq_cstr(in->export_as, "Kit"), "module written under a path");
    static const char *const broken[] = { "module A {", "module A { header }", "modul A {}", "module A { /* ", "module A.B {}" };
    for (size_t i = 0; i < sizeof(broken) / sizeof(broken[0]); i++) {
        mm_init(&m, &a);
        check(!(mm_parse(&m, "test", sv_from_cstr(broken[i])) && mm_finish(&m)) && m.error[0], broken[i]);
    }
    arena_free(&a);
}

/* ---- Stubs ---- */

static const char V4[] =
    "--- !tapi-tbd\ntbd-version:     4\ntargets:         [ x86_64-ios-simulator, arm64-ios-simulator ]\n"
    "install-name:    '/usr/lib/libA.dylib'\ncurrent-version: 1.2\nswift-abi-version: 7\n"
    "reexported-libraries:\n  - targets:         [ arm64-ios-simulator ]\n    libraries:       [ '/usr/lib/libB.dylib',\n"
    "                       '/usr/lib/system/libC.dylib' ]\n"
    "exports:\n  - targets:         [ x86_64-ios-simulator ]\n    symbols:         [ _other ]\n"
    "  - targets:         [ x86_64-ios-simulator, arm64-ios-simulator ]\n"
    "    symbols:         [ '$ld$hide$os9.0$_a', '_$s1A1fyyF', _a,\n                       _b ]\n"
    "    weak-symbols:    [ _w ]\n    thread-local-symbols: [ _t ]\n"
    "    objc-classes:    [ K ]\n    objc-eh-types:   [ K ]\n    objc-ivars:      [ K._x ]\n"
    "reexports:\n  - targets:         [ arm64-ios-simulator ]\n    symbols:         [ _r ]\n"
    "--- !tapi-tbd\ntbd-version:     4\ntargets:         [ arm64-ios-simulator ]\n"
    "install-name:    '/usr/lib/system/libC.dylib'\nparent-umbrella:\n  - targets:         [ arm64-ios-simulator ]\n"
    "    umbrella:        A\nexports:\n  - targets:         [ arm64-ios-simulator ]\n    symbols:         [ _c ]\n...\n";

static const char V5[] =
    "{\"tapi_tbd_version\": 5, \"main_library\": {\n"
    " \"target_info\": [{\"target\": \"x86_64-ios-simulator\", \"min_deployment\": \"27.3\"}, {\"target\": \"arm64-ios-simulator\"}],\n"
    " \"install_names\": [{\"name\": \"/usr/lib/libA.dylib\"}], \"current_versions\": [{\"version\": \"1.2\"}],\n"
    " \"reexported_libraries\": [{\"names\": [\"/usr/lib/libB.dylib\", \"/usr/lib/system/libC.dylib\"]}],\n"
    " \"exported_symbols\": [\n"
    "  {\"data\": {\"global\": [\"_other\"]}, \"targets\": [\"x86_64-ios-simulator\"]},\n"
    "  {\"targets\": [\"arm64-ios-simulator\"], \"text\": {\"global\": [\"$ld$hide$os9.0$_a\", \"_$s1A1fyyF\", \"_a\", \"\\u005fb\"],\n"
    "   \"weak\": [\"_w\"], \"thread_local\": [\"_t\"]}, \"data\": {\"objc_class\": [\"K\"], \"objc_eh_type\": [\"K\"], \"objc_ivar\": [\"K._x\"]}}],\n"
    " \"reexported_symbols\": [{\"text\": {\"global\": [\"_r\"]}}]},\n"
    " \"libraries\": [{\"target_info\": [{\"target\": \"arm64-ios-simulator\"}], \"install_names\": [{\"name\": \"/usr/lib/system/libC.dylib\"}],\n"
    "  \"parent_umbrellas\": [{\"umbrella\": \"A\"}], \"exported_symbols\": [{\"text\": {\"global\": [\"_c\"]}}]}]}\n";

static bool has(const TbdLibrary *l, const char *name, uint32_t flags) {
    for (uint32_t i = 0; i < l->symbol_count; i++)
        if (sv_eq_cstr(l->symbols[i].name, name)) return l->symbols[i].flags == flags;
    return false;
}

static void test_stub(const char *text, const char *version) {
    Arena a;
    arena_init(&a, 4096);
    TbdFile f;
    char err[256] = "";
    StrView target = tbd_target(&a, "arm64-apple-ios27.3-simulator");
    check(sv_eq_cstr(target, "arm64-ios-simulator"), "stub target");
    bool ok = tbd_parse(&a, sv_from_cstr(text), target, &f, err, sizeof(err));
    if (!ok) printf("version %s: %s\n", version, err);
    check(ok && f.count == 2, version);
    if (ok && f.count == 2) {
        const TbdLibrary *l = &f.libraries[0];
        check(l->has_target && l->symbol_count == 11 && l->reexport_count == 2, "stub counts");
        check(sv_eq_cstr(l->install_name, "/usr/lib/libA.dylib") && !has(l, "_other", 0), "stub of one target");
        check(has(l, "_a", 0) && has(l, "_b", 0) && has(l, "_$s1A1fyyF", 0), "stub symbols");
        check(has(l, "$ld$hide$os9.0$_a", TBD_DIRECTIVE) && has(l, "_w", TBD_WEAK) &&
              has(l, "_t", TBD_THREAD_LOCAL) && has(l, "_r", TBD_REEXPORT), "stub flags");
        check(has(l, "_OBJC_CLASS_$_K", 0) && has(l, "_OBJC_METACLASS_$_K", 0) &&
              has(l, "_OBJC_EHTYPE_$_K", 0) && has(l, "_OBJC_IVAR_$_K._x", 0), "stub classes");
        check(f.libraries[1].symbol_count == 1 && has(&f.libraries[1], "_c", 0), "inlined library");
    }
    size_t n = strlen(text);
    for (size_t cut = 0; cut < n; cut += 7)      /* any answer, but no crash */
        (void)tbd_parse(&a, sv_make(text, (uint32_t)cut), target, &f, err, sizeof(err));
    check(!tbd_parse(&a, sv_make(text, (uint32_t)n / 3), target, &f, err, sizeof(err)) || f.count == 1, "cut stub");
    arena_free(&a);
}

static const char MAC[] =
    "--- !tapi-tbd\ntbd-version:     4\ntargets:         [ x86_64-macos, arm64e-macos ]\ninstall-name:    '/S/A'\n"
    "allowable-clients:\n  - targets:         [ arm64e-macos ]\n    clients:         [ One, Two macOS,\n                       Three ]\n"
    "exports:\n  - targets:         [ x86_64-macos ]\n    symbols:         [ _old ]\n"
    "  - targets:         [ arm64e-macos ]\n    symbols:         [ _a ]\n"
    "--- !tapi-tbd\ntbd-version:     4\ntargets:         [ arm64-macos, arm64e-macos ]\ninstall-name:    '/S/B'\n"
    "exports:\n  - targets:         [ arm64e-macos ]\n    symbols:         [ _signed ]\n"
    "  - targets:         [ arm64-macos, arm64e-macos ]\n    symbols:         [ _b ]\n...\n";

static const char MAC5[] =
    "{\"tapi_tbd_version\": 5, \"main_library\": {\"exported_symbols\": [{\"targets\": [\"arm64e-macos\"], \"text\": {\"global\": [\"_a\"]}},\n"
    " {\"targets\": [\"x86_64-macos\"], \"text\": {\"global\": [\"_old\"]}}], \"install_names\": [{\"name\": \"/S/A\"}],\n"
    " \"target_info\": [{\"target\": \"arm64e-macos\"}, {\"target\": \"x86_64-macos\"}]},\n"
    " \"libraries\": [{\"target_info\": [{\"target\": \"arm64-macos\"}, {\"target\": \"arm64e-macos\"}], \"install_names\": [{\"name\": \"/S/B\"}],\n"
    "  \"exported_symbols\": [{\"targets\": [\"arm64e-macos\"], \"text\": {\"global\": [\"_signed\"]}}, {\"text\": {\"global\": [\"_b\"]}}]}]}\n";

/* A library that has arm64 gives only that, one that has not gives arm64e. */
static void test_mac_stub(const char *text) {
    Arena a;
    arena_init(&a, 4096);
    TbdFile f;
    char err[256] = "";
    const bool ok = tbd_parse(&a, sv_from_cstr(text), tbd_target(&a, "arm64-apple-macos27.3"), &f, err, sizeof(err));
    if (!ok) printf("%s\n", err);
    check(ok && f.count == 2 && f.libraries[0].has_target && f.libraries[1].has_target, "stub for macOS");
    if (ok && f.count == 2) {
        check(f.libraries[0].symbol_count == 1 && has(&f.libraries[0], "_a", 0), "arm64e serves arm64");
        check(f.libraries[1].symbol_count == 1 && has(&f.libraries[1], "_b", 0), "arm64 before arm64e");
    }
    check(tbd_parse(&a, sv_from_cstr(text), sv_from_cstr("arm64-ios"), &f, err, sizeof(err)) && !f.libraries[0].has_target &&
          !f.libraries[0].symbol_count, "stub without the platform");
    arena_free(&a);
}

static void test_target(void) {
    const char *mac = "arm64-apple-macos27.3", *sim = "arm64-apple-ios18.1.2-simulator";
    check(sdk_target_is_mac(mac) && !sdk_target_is_mac(sim) && !sdk_target_is_mac("arm64-apple-ios18.0-macabi"), "platform");
    check(!strcmp(sdk_target_platform(mac), "macOS") && !strcmp(sdk_target_platform(sim), "iOS"), "name of the platform");
    check(sdk_target_version(mac) == (27u << 16 | 3u << 8) && sdk_target_version(sim) == (18u << 16 | 1u << 8 | 2u), "version");
    check(!sdk_target_version("arm64-apple-macos") && !sdk_target_version("arm64") && !sdk_target_version(NULL), "no version");
    check(sdk_target_takes_arm64e(mac) && !sdk_target_takes_arm64e(sim) && !sdk_target_takes_arm64e("arm64e-apple-macos27.3"),
          "arm64e for arm64");
}

static void test_tv_target(void) {
    const char *device = "arm64-vendor-tvos18.1.2", *sim = "arm64-vendor-tvos18.1.2-simulator";
    const SdkPlatform *d = sdk_platform_from_system(sdk_target_system(device));
    const SdkPlatform *s = sdk_platform_from_system(sdk_target_system(sim));
    check(d && !d->simulator && d->id == 3 && d == sdk_platform_named("tvos"), "tvOS device");
    check(s && s->simulator && s->id == 8 && s == sdk_platform_named("tvos-simulator"), "tvOS simulator");
    check(d && s && strcmp(d->tag, s->tag) && !strcmp(d->name, s->name), "distinct caches, same availability");
    check(!sdk_platform_from_system("tvos15.0-other") && !sdk_platform_from_system("tvosx15.0"), "unknown environment");
    check(sdk_target_version(sim) == (18u << 16 | 1u << 8 | 2u), "tvOS version");
    check(sdk_target_takes_arm64e(device) && !sdk_target_takes_arm64e(sim), "device slices only");
    const char *text = "--- !tapi-tbd\ntbd-version: 4\ntargets: [ arm64e-tvos ]\ninstall-name: '/S/A'\n"
                       "exports:\n  - targets: [ arm64e-tvos ]\n    symbols: [ _value ]\n...\n";
    Arena a;
    arena_init(&a, 4096);
    TbdFile f;
    char err[256] = "";
    check(tbd_parse(&a, sv_from_cstr(text), tbd_target(&a, device), &f, err, sizeof err) && f.count == 1 &&
          f.libraries[0].has_target && has(&f.libraries[0], "_value", 0), "device stub");
    check(tbd_parse(&a, sv_from_cstr(text), tbd_target(&a, sim), &f, err, sizeof err) && f.count == 1 &&
          !f.libraries[0].has_target, "device stub excluded on simulator");
    arena_free(&a);
}

/* ---- modules.tsv ---- */

static bool put(const char *dir, const char *name, const char *text) {
    char path[1024];
    snprintf(path, sizeof(path), "%s/%s", dir, name);
    FILE *f = fopen(path, "w");
    return f && fputs(text, f) >= 0 && fclose(f) == 0;
}

static void drop(const char *dir, const char *name) {
    char path[1024];
    snprintf(path, sizeof(path), "%s/%s", dir, name);
    unlink(path);
}

static const char MODULES[] =
    "#sdk\t24X1\n#name\tabi_name\tflags\tlink_name\tinstall_name\tis_framework\texports\toverlay_of\tinterface_flags\tlinks\n"
    "A\tAbi\tswift,clang,resilient\tA\t/S/A\t1\tB\t\t-x -y\tframework:A,library:swiftA\n"
    "B\tB\tclang\t\t\t0\t\t\t\t\n"
    "_A_B\t_A_B\tswift,overlay\t_A_B\t/S/_A_B\t1\tA,B\tA+B\t\tframework:_A_B\n"
    "C\tC\tswift\tC\t/S/C\t1\t\t\t-x -module-link-name swiftC  -autolink-force-load\tframework:C,framework:swiftC,library:swiftC\n"
    "D\tD\tswift\tD\t/S/D\t1\t\t\t-autolink-force-load -module-link-name swiftX\tframework:D\n";

static bool load(const char *dir, const char *text, SdkBuild *b) {
    sdk_build_init(b, dir, "arm64-apple-ios27.3-simulator", NULL);
    return put(dir, "modules.tsv", text) && sdk_load_modules(b);
}

static void test_modules(const char *dir) {
    SdkBuild b;
    check(load(dir, MODULES, &b) && b.module_count == 6, "modules.tsv is read");
    SdkModuleId a = sdk_build_find_module(&b, sv_from_cstr("A")), o = sdk_build_find_module(&b, sv_from_cstr("_A_B"));
    if (a && o) {
        const SdkBuildModule *m = &b.modules[a];
        check(strcmp(b.sdk_build, "24X1") == 0 && strcmp(m->info.abi_name, "Abi") == 0 && m->info.is_framework &&
              m->info.flags == (SDK_MOD_SWIFT | SDK_MOD_CLANG | SDK_MOD_RESILIENT), "module fields");
        check(m->export_count == 1 && strcmp(b.modules[m->exports[0]].info.name, "B") == 0, "module exports");
        check(strcmp(m->interface_flags, "-x -y") == 0 && strcmp(m->links, "framework:A,library:swiftA") == 0, "module links");
        check(strcmp(b.modules[o].overlay_a, "A") == 0 && strcmp(b.modules[o].overlay_b, "B") == 0 &&
              b.modules[o].export_count == 2, "overlay pair");
    }
    const SdkModuleId c = sdk_build_find_module(&b, sv_from_cstr("C")), d = sdk_build_find_module(&b, sv_from_cstr("D"));
    check(c && b.modules[c].forced_link && strcmp(b.modules[c].forced_link, "swiftC") == 0, "a library that is always loaded");
    check(a && d && !b.modules[a].forced_link && !b.modules[d].forced_link, "none is");
    sdk_build_free(&b);
    static const char *const broken[] = {
        "", "#sdk\t24X1\n", "A\tA\tclang\t\t\t0\t\t\t\t\n", "#sdk\t1\nA\tA\tclang\t\t\t0\tNone\t\t\t\n",
        "#sdk\t1\nA\tA\todd\t\t\t0\t\t\t\t\n", "#sdk\t1\nA\tA\tclang\n",
        "#sdk\t1\nA\tA\tclang\t\t\t0\t\t\t\t\nA\tA\tclang\t\t\t0\t\t\t\t\n" };
    for (size_t i = 0; i < sizeof(broken) / sizeof(broken[0]); i++) {
        check(!load(dir, broken[i], &b) && b.error[0], "damaged modules.tsv is refused");
        sdk_build_free(&b);
    }
    drop(dir, "modules.tsv");
}

/* ---- Symbols of declarations ---- */

static const char SYMBOLS[] =
    "#symbol\tlibrary\tflags\tabout\n"
    "_$s1A1SVN\t/S/A\t\t\n_$s1A1SVMa\t/S/A\t\t\n_$s1A1SV1vSivg\t/S/A\t\t\n_$s1A1SV1vSivs\t/S/A\t\t\n"
    "_$s1A1SV1vSivpMV\t/S/A\t\t\n_$s1A1SV1wSivgZ\t/S/A\t\t\n_$s1A1SV1wSivpZMV\t/S/A\t\t\n"
    "_$s1A1SVyS2icig\t/S/A\t\t\n_$s1A1SVACycfC\t/S/A\t\t\n_$s1A1SV1fyyYaF\t/S/A\t\t\n_$s1A1SV1fyyYaFTu\t/S/A\t\t\n"
    "_$s1A1PMp\t/S/A\t\tA.P\n_$s1A1PTL\t/S/A\t\t\n_$s1A1QMp\t/S/A\t\tA.Q\n_$s1A1QPAA1PTb\t/S/A\t\tA.Q: A.P\n"
    "_$s1T1A1PPTl\t/S/A\t\tA.P.T\n_$s1A1PP1gyyFTj\t/S/A\t\t\n_$s1A1PP1gyyFTq\t/S/A\t\t\n"
    "_$s1A1SV6HiddenVAA1PAAMc\t/S/A\t\tA.S.Hidden: A.P\n_$s1A1SV6HiddenVAA1PAAWP\t/S/A\t\tA.S.Hidden: A.P\n"
    "_$s1A1SVAA1PAAMc\t/S/A\t\tA.S: A.P\n_$s1A1SVAA1PAAWP\t/S/A\t\tA.S: A.P\n_$s1A1EO1cyA2CmFWC\t/S/A\t\t\n"
    "_$s1A1SVACycfcfA_\t/S/A\t\t\n_$s1A1SVACycfcfA1_\t/S/A\t\t\n"
    "_$s1A5otheryyF\t/S/A\t\t\n_plain\t/S/A\t\t\n$ld$hide$os9.0$_$s1A1SVN\t/S/A\tld\t\n/S/B\t/S/A\treexport\t\n";

typedef struct Made { AstDeclKind kind; const char *name, *mangled; SdkDeclId parent; } Made;

static SdkDeclId make(SdkBuild *b, Made m) {
    SdkDeclId id = sdk_build_add_decl(b);
    SdkBuildDecl *d = &b->decls[id];
    d->kind = m.kind;
    d->name = d->full_name = m.name;
    d->mangled = m.mangled;
    d->module = 1;
    d->parent = d->nominal = m.parent;
    if (m.parent) sdk_build_add_member(b, m.parent, id);
    return id;
}

static bool sym(const SdkBuild *b, SdkDeclId id, SdkSymbolKind kind, const char *want) {
    const char *got = b->decls[id].symbols ? b->decls[id].symbols[kind] : NULL;
    return want ? got && strcmp(got, want) == 0 : !got;
}

static const char NAMES[] = "#usr\tmangled\tstored\ns:moved\t$s1A1SV1vSivp\t\n";

static void test_bind(const char *dir) {
    SdkBuild b;
    sdk_build_init(&b, dir, "arm64-apple-ios27.3-simulator", NULL);
    b.modules[sdk_build_add_module(&b, "A")].info.flags = SDK_MOD_SWIFT | SDK_MOD_RESILIENT;
    SdkDeclId s = make(&b, (Made){ DECL_STRUCT, "S", "$s1A1SV", 0 }), p = make(&b, (Made){ DECL_PROTOCOL, "P", "$s1A1PP", 0 });
    SdkDeclId q = make(&b, (Made){ DECL_PROTOCOL, "Q", "$s1A1QP", 0 }), e = make(&b, (Made){ DECL_ENUM, "E", "$s1A1EO", 0 });
    SdkDeclId v = make(&b, (Made){ DECL_VAR, "v", "$s1A1SV1vSivp", s }), w = make(&b, (Made){ DECL_VAR, "w", "$s1A1SV1wSivpZ", s });
    SdkDeclId i = make(&b, (Made){ DECL_SUBSCRIPT, "subscript", "$s1A1SVyS2icip", s });
    SdkDeclId n = make(&b, (Made){ DECL_INIT, "init", "$s1A1SVACycfc", s }), f = make(&b, (Made){ DECL_FUNC, "f", "$s1A1SV1fyyYaF", s });
    SdkDeclId g = make(&b, (Made){ DECL_FUNC, "g", "$s1A1PP1gyyF", p }), t = make(&b, (Made){ DECL_ASSOCIATEDTYPE, "T", NULL, p });
    SdkDeclId c = make(&b, (Made){ DECL_ENUM_CASE, "c", "$s1A1EO1cyA2CmF", e }), h = make(&b, (Made){ DECL_FUNC, "h", "$s1A1hyyF", 0 });
    SdkParam ps[3] = { { .flags = SDK_PARAM_HAS_DEFAULT }, { .flags = SDK_PARAM_HAS_DEFAULT }, { .flags = SDK_PARAM_HAS_DEFAULT } };
    SdkBuildSignature sig = { ps, 3, { 0 } };
    b.decls[n].signature = &sig;
    sdk_build_add_conformance(&b, &(SdkConformance){ .nominal = s, .protocol = p });
    sdk_build_add_conformance(&b, &(SdkConformance){ .nominal = q, .protocol = p });
    b.decls[v].usr = "s:moved";
    b.decls[v].mangled = "$smoved";
    SdkSymbolCounts k;
    FILE *left = tmpfile();
    check(put(dir, "A.symbols.tsv", SYMBOLS) && put(dir, "A.mangled.tsv", NAMES) && left && sdk_bind_symbols_counted(&b, &k, left), "symbols are bound");
    check(sym(&b, s, SDK_SYM_METADATA, "_$s1A1SVN") && sym(&b, s, SDK_SYM_METADATA_ACCESSOR, "_$s1A1SVMa") &&
          sym(&b, s, SDK_SYM_NOMINAL_DESCRIPTOR, NULL), "type symbols");
    check(sym(&b, v, SDK_SYM_GETTER, "_$s1A1SV1vSivg") && sym(&b, v, SDK_SYM_SETTER, "_$s1A1SV1vSivs") &&
          sym(&b, v, SDK_SYM_MODIFY, NULL) && sym(&b, v, SDK_SYM_PROPERTY_DESCRIPTOR, "_$s1A1SV1vSivpMV"), "property symbols");
    check(sym(&b, w, SDK_SYM_GETTER, "_$s1A1SV1wSivgZ") && sym(&b, w, SDK_SYM_PROPERTY_DESCRIPTOR, "_$s1A1SV1wSivpZMV"),
          "static property symbols");
    check(sym(&b, i, SDK_SYM_GETTER, "_$s1A1SVyS2icig") && sym(&b, n, SDK_SYM_ALLOC_INIT, "_$s1A1SVACycfC") &&
          sym(&b, n, SDK_SYM_INIT, NULL), "subscript and init symbols");
    check(ps[0].default_symbol && strcmp(ps[0].default_symbol, "_$s1A1SVACycfcfA_") == 0 && !ps[1].default_symbol &&
          ps[2].default_symbol && strcmp(ps[2].default_symbol, "_$s1A1SVACycfcfA1_") == 0, "default argument symbols");
    check(sym(&b, f, SDK_SYM_ENTITY, "_$s1A1SV1fyyYaF") && sym(&b, f, SDK_SYM_ASYNC_POINTER, "_$s1A1SV1fyyYaFTu"), "async function");
    check(sym(&b, g, SDK_SYM_DISPATCH_THUNK, "_$s1A1PP1gyyFTj") && sym(&b, g, SDK_SYM_METHOD_DESCRIPTOR, "_$s1A1PP1gyyFTq") &&
          sym(&b, g, SDK_SYM_ENTITY, NULL), "requirement symbols");
    check(sym(&b, t, SDK_SYM_ASSOCIATED_TYPE_DESCRIPTOR, "_$s1T1A1PPTl") && sym(&b, p, SDK_SYM_PROTOCOL_DESCRIPTOR, "_$s1A1PMp") &&
          sym(&b, p, SDK_SYM_PROTOCOL_BASE, "_$s1A1PTL"), "protocol symbols");
    check(sym(&b, c, SDK_SYM_CASE_TAG, "_$s1A1EO1cyA2CmFWC") && !b.decls[h].symbols, "case tag, and no symbol");
    check(b.conformances[0].descriptor && strcmp(b.conformances[0].descriptor, "_$s1A1SVAA1PAAMc") == 0 &&
          strcmp(b.conformances[0].witness_table, "_$s1A1SVAA1PAAWP") == 0, "conformance symbols");
    check(b.conformances[1].descriptor && strcmp(b.conformances[1].descriptor, "_$s1A1QPAA1PTb") == 0, "base conformance");
    check(k.exported == 26 && k.claimed == 23 && k.unexplained == 2, "symbol counts");
    char lines[256] = "";
    rewind(left);
    lines[fread(lines, 1, sizeof(lines) - 1, left)] = 0;
    check(strcmp(lines, "_$s1A1SV6HiddenVAA1PAAMc\tA\n_$s1A1SV6HiddenVAA1PAAWP\tA\n_$s1A5otheryyF\tA\n") == 0,
          "symbols without a declaration, those of a hidden type among them");
    fclose(left);
    check(k.named == 1 && k.renamed == 1 && strcmp(b.decls[v].mangled, "$s1A1SV1vSivp") == 0, "name from the digester");
    b.modules[sdk_build_add_module(&b, "Lost")].links = "library:lost";
    sdk_build_add_module(&b, "Headers");
    check(sdk_load_exports(&b) && b.export_count == 27, "all exported symbols are read");
    check((b.modules[1].info.flags & SDK_MOD_EXPORTS) && !(b.modules[2].info.flags & SDK_MOD_EXPORTS) &&
          (b.modules[3].info.flags & SDK_MOD_EXPORTS), "a module whose symbols are missing says so");
    check(put(dir, "A.symbols.tsv", "_a\tl\t\n") && !sdk_load_exports(&b) && b.error[0], "a row without a column is refused");
    drop(dir, "A.symbols.tsv");
    drop(dir, "A.mangled.tsv");
    sdk_build_free(&b);
}


/* Old.C moved from New: symbols say New. Rows of the digester exist for the type and for C.m only. */
static void test_moved(const char *dir) {
    static const struct { AstDeclKind kind; const char *usr, *name; uint32_t type; } list[] = {       /* `type`: its place here, from 1 */
        { DECL_CLASS, "s:3Old1CC", "$s3New1CC", 0 },
        { DECL_DEINIT, "s:3Old1CCfd", "$s3New1CCfd", 1 },            /* made from the type */
        { DECL_FUNC, "s:3Old1CC1myyF", "$s3New1CC1myyF", 1 },         /* listed */
        { DECL_FUNC, "s:3Old1CC1hyyF", "$s3New1CC1hyyF", 1 },         /* not listed */
        { DECL_FUNC, "s:3Old1xyyF", "$s3Old1xyyF", 0 },              /* a library has it */
        { DECL_DEINIT, "s:3Old1CCAARi_zrlEfd", "$s3New1CCAARi_zrlEfd", 1 },   /* depends on a condition */
        { DECL_FUNC, "s:4Else1fyy3Old1CCF", "$s4Else1fyy3New1CCF", 0 },
        { DECL_FUNC, "s:4Else1f1x1yS2i_3Old1CCAItF", "$s4Else1f1x1yS2i_3New1CCAItF", 0 },
        { DECL_FUNC, "s:4Else2abyy3Old1CC_So0C2OkVtF", NULL, 0 },    /* C is the word Old */
        { DECL_FUNC, "s:4Else2abyy3Old1CC_So0B4RestVtF", "$s4Else2abyy3New1CC_So0B4RestVtF", 0 },
        { DECL_FUNC, "s:4Else6NewOneyy3Old1CCF", NULL, 0 },        /* New would be a letter */
        { DECL_FUNC, "s:4Else1cyy3Old1CC_So6NewOneVtF", NULL, 0 },
        { DECL_FUNC, "s:4Else1cyy3Old1CC_AC1DVtF", NULL, 0 },        /* C may be the module */
        { DECL_FUNC, "s:4Else1cyy3Old1EVF", NULL, 0 },               /* not known to have moved */
        { DECL_FUNC, "s:4Else1cyyxm_3Old1CCt5ErrorRzlF", NULL, 0 },  /* an operator that is not read */
        { DECL_FUNC, "s:4Else1gyyF", "$s4Else1gyyF", 0 },
        { DECL_FUNC, "s:4Else2ab0A3OldyyF", NULL, 0 },               /* words and "Old" */
        { DECL_FUNC, "s:4Else2ab0A3SixyyF", "$s4Else2ab0A3SixyyF", 0 },
        { DECL_STRUCT, "s:3Old1BV", "$s3Old1BV", 0 },                   /* listed, has not moved */
        { DECL_FUNC, "s:3Old1BV1hyyF", "$s3Old1BV1hyyF", 19 },        /* not listed, but its type is */
        { DECL_FUNC, "s:3Old1BV1hyyAA1CCF", NULL, 19 },               /* "AA" is Old, and Old.C has moved */
        { DECL_STRUCT, "s:3Old1DV", "$ss1DV", 0 },                      /* has moved to Swift */
        { DECL_DEINIT, "s:3Old1DVAARi_zrlEfd", "$ss1DVsRi_zrlEfD", 22 },    /* of a value type */
        { DECL_FUNC, "s:4Else1qyyypRi_s_Ri0_sXPXpF", "$s4Else1qyyypXpF", 0 },        /* @_preInverseGenerics */
        { DECL_FUNC, "s:3Old1CC1iyyF", NULL, 1 },                     /* in an extension of Old: symbols name Old */
        { DECL_FUNC, "s:3Old1CC1jyyF", "$s3New1CC1jyyF", 1 },         /* in one that has moved too */
    };
    enum { COUNT = sizeof(list) / sizeof(*list) };
    SdkBuild b;
    sdk_build_init(&b, dir, "arm64-apple-ios27.3-simulator", NULL);
    b.modules[sdk_build_add_module(&b, "Old")].info.flags = SDK_MOD_SWIFT | SDK_MOD_RESILIENT;
    SdkDeclId ids[sizeof(list) / sizeof(*list)];
    for (size_t i = 0; i < sizeof(list) / sizeof(*list); i++) {
        char *guess = arena_copy_cstr(&b.arena, list[i].usr);
        memcpy(guess, "$s", 2);
        ids[i] = make(&b, (Made){ list[i].kind, "d", guess, list[i].type ? ids[list[i].type - 1] : 0 });
        b.decls[ids[i]].usr = list[i].usr;
    }
    for (int i = 0; i < 2; i++) {
        const SdkDeclId extension = make(&b, (Made){ DECL_EXTENSION, "C", NULL, 0 });
        AstAttr attr = { .name = sv_from_cstr("_originallyDefinedIn"), .raw_args = sv_from_cstr("module: \"New\", iOS 2.0") };
        AstDecl *ast = arena_alloc(&b.arena, sizeof(*ast), _Alignof(AstDecl));
        *ast = (AstDecl){ .kind = DECL_EXTENSION };
        if (i) { ast->attrs.items = arena_alloc(&b.arena, sizeof(attr), _Alignof(AstAttr)); ast->attrs.items[0] = attr; }
        ast->attrs.count = (uint32_t)i;
        b.decls[extension].ast = ast;
        b.decls[extension].nominal = ids[0];
        b.decls[ids[COUNT - 2 + i]].parent = extension;
    }
    AstDecl *before = arena_alloc(&b.arena, sizeof(*before), _Alignof(AstDecl));
    AstAttr inverses = { .name = sv_from_cstr("_preInverseGenerics") };
    *before = (AstDecl){ .kind = DECL_FUNC, .attrs = { .items = &inverses, .count = 1 } };
    b.decls[ids[COUNT - 3]].ast = before;
    SdkSymbolCounts k;
    check(put(dir, "Old.symbols.tsv", "#symbol\tlibrary\tflags\tabout\n_$s4Else1qyyypXpF\tL\t\t\n_$s3Old1xyyF\tL\t\t\n_$s3New1CCfD\tL\t\t\n"
              "_$ss1DVsRi_zrlEfD\tL\t\t\n") &&
          put(dir, "Old.mangled.tsv", "#usr\tmangled\tstored\ns:3Old1CC\t$s3New1CC\t\ns:3Old1CC1myyF\t$s3New1CC1myyF\t\ns:3Old1BV\t$s3Old1BV\t\n"
              "s:3Old1DV\t$ss1DV\t\n") &&
          sdk_bind_symbols_counted(&b, &k, NULL), "moved types are bound");
    for (size_t i = 0; i < sizeof(list) / sizeof(*list); i++) {
        const char *got = b.decls[ids[i]].mangled;
        check(got && list[i].name ? strcmp(got, list[i].name) == 0 : got == list[i].name, list[i].usr);
    }
    check(k.unsure == 9 && k.moved == 5, "names that are not known");
    check(sym(&b, ids[1], SDK_SYM_DEALLOCATOR, "_$s3New1CCfD"), "a deinit");
    check(sym(&b, ids[22], SDK_SYM_DEALLOCATOR, "_$ss1DVsRi_zrlEfD"), "a deinit of a value type");
    drop(dir, "Old.symbols.tsv");
    drop(dir, "Old.mangled.tsv");
    sdk_build_free(&b);
}

/* `extension Optional: Q where Wrapped: Q`: the symbol starts with `xSg`, not with the name of the type. */
static void test_optional(const char *dir) {
    SdkBuild b;
    sdk_build_init(&b, dir, "arm64-apple-ios27.3-simulator", NULL);
    b.modules[sdk_build_add_module(&b, "A")].info.flags = SDK_MOD_SWIFT | SDK_MOD_RESILIENT;
    const SdkDeclId o = make(&b, (Made){ DECL_ENUM, "Optional", "$sSq", 0 }), q = make(&b, (Made){ DECL_PROTOCOL, "Q", "$s1A1QP", 0 });
    sdk_build_add_conformance(&b, &(SdkConformance){ .nominal = o, .protocol = q, .is_conditional = true });
    SdkSymbolCounts k;
    check(put(dir, "A.symbols.tsv", "_$s1A1QMp\tL\t\tA.Q\n_$sxSg1A1QA2bCRzlMc\tL\t\tSwift.Optional: A.Q\n") &&
          sdk_bind_symbols_counted(&b, &k, NULL), "a conformance of Optional is read");
    check(b.conformances[0].descriptor && !strcmp(b.conformances[0].descriptor, "_$sxSg1A1QA2bCRzlMc"), "a conformance of Optional");
    drop(dir, "A.symbols.tsv");
    sdk_build_free(&b);
}

/* @_preInverseGenerics: the digester's names have ~Copyable and ~Escapable, those in the libraries have not. */
static void test_inverses(const char *dir) {
    static const struct { AstDeclKind kind; const char *name, *symbol; bool marked; } list[] = {
        { DECL_FUNC, "$s1A1fyyxSHRzRi_zRi0_zlF", "_$s1A1fyyxSHRzlF", true },
        { DECL_FUNC, "$s1A1PPsRi_zRi0_zrlE1gyyF", "_$s1A1PPsE1gyyF", true },
        { DECL_FUNC, "$s1A1Q2TTRi0__SHRz_rlE1hyyF", "_$s1A1Q2TTSHRz_rlE1hyyF", true },
        { DECL_VAR, "$s1A1PPsRi_zrlE1vSivp", "_$s1A1PPsE1vSivg", true },
        { DECL_FUNC, "$s1A1kyyxRi_zlF", NULL, true },                   /* no library has it */
        { DECL_FUNC, "$s1A1myyxRi_zlF", NULL, false },                  /* not marked */
        { DECL_FUNC, "$s1A3RibyyxRi_zlF", "_$s1A3RibyyxlF", true },     /* a name with Ri */
    };
    SdkBuild b;
    sdk_build_init(&b, dir, "arm64-apple-ios27.3-simulator", NULL);
    b.modules[sdk_build_add_module(&b, "A")].info.flags = SDK_MOD_SWIFT | SDK_MOD_RESILIENT;
    AstAttr inverses = { .name = sv_from_cstr("_preInverseGenerics") };
    AstDecl marked = { .kind = DECL_FUNC, .attrs = { .items = &inverses, .count = 1 } };
    SdkDeclId ids[sizeof(list) / sizeof(*list)];
    for (size_t i = 0; i < sizeof(list) / sizeof(*list); i++) {
        ids[i] = make(&b, (Made){ list[i].kind, "d", list[i].name, 0 });
        if (list[i].marked) b.decls[ids[i]].ast = &marked;
    }
    SdkSymbolCounts k;
    check(put(dir, "A.symbols.tsv", "_$s1A1fyyxSHRzlF\tL\t\t\n_$s1A1PPsE1gyyF\tL\t\t\n_$s1A1Q2TTSHRz_rlE1hyyF\tL\t\t\n"
              "_$s1A1PPsE1vSivg\tL\t\t\n_$s1A1myyxlF\tL\t\t\n_$s1A3RibyyxlF\tL\t\t\n") &&
          sdk_bind_symbols_counted(&b, &k, NULL), "names without inverses are bound");
    for (size_t i = 0; i < sizeof(list) / sizeof(*list); i++) {
        const SdkSymbolKind kind = list[i].kind == DECL_VAR ? SDK_SYM_GETTER : SDK_SYM_ENTITY;
        check(list[i].symbol ? sym(&b, ids[i], kind, list[i].symbol) : !b.decls[ids[i]].symbols, list[i].name);
        if (!list[i].symbol) check(!strcmp(b.decls[ids[i]].mangled, list[i].name), "the name stays");
    }
    drop(dir, "A.symbols.tsv");
    sdk_build_free(&b);
}

static void free_sections(SdkExportSections *s) {
    SdkBytes *all[] = { &s->names, &s->blocks, &s->slots, &s->places, &s->ids };
    for (size_t i = 0; i < sizeof(all) / sizeof(*all); i++) free(all[i]->data);
}

/* What is specialized in advance is as new as the attribute says. */
static void test_specialized(const char *dir) {
    static const char args[] = "(exported: true, kind: full, target: f(), availability: macOS 14.0, iOS 17.2, *; where T : _Class)";
    static const char *const targets[] = { "arm64-apple-ios27.3-simulator", "arm64-apple-macos27.3" };
    static const uint32_t versions[] = { 17u << 16 | 2u << 8, 14u << 16 };
    AstAttr attr = { .name = sv_from_cstr("_specialize"), .raw_args = sv_from_cstr(args) };
    AstDecl ast = { .kind = DECL_FUNC, .attrs = { .items = &attr, .count = 1 } };
    for (int i = 0; i < 2; i++) {
        SdkBuild b;
        SdkExportSections out = { 0 };
        sdk_build_init(&b, dir, targets[i], NULL);
        const SdkModuleId m = sdk_build_add_module(&b, "A");
        b.decls[make(&b, (Made){ DECL_FUNC, "f", "$s1A1fyyF", 0 })].ast = &ast;
        sdk_build_add_export(&b, sv_from_cstr("_$s1A1gyyFyXl_Ts5"), m);
        sdk_build_add_export(&b, sv_from_cstr("_$s1A1hyyF"), m);
        check(sdk_make_exports(&b, 0, &out) && out.places.len == 2 * sizeof(SdkImgPlace), "places of symbols");
        const SdkImgPlace *p = (const SdkImgPlace *)(const void *)out.places.data;
        if (out.places.len == 2 * sizeof(*p)) {
            check(p[0].is_known && p[0].introduced == versions[i], "version of what is specialized in advance");
            check(!p[1].is_known, "a symbol without a declaration");
        }
        free_sections(&out);
        sdk_build_free(&b);
    }
}

/* A condition on an associated type is as new as that type, though all associated types have the list of the protocol. */
static void test_condition(const char *dir) {
    static const struct { const char *name, *symbol; uint32_t version; } list[] = {
        { "New", "_$s1A1PP3NewAA1QTn", 18u << 16 },
        { "Old", "_$s1A1PP3OldAA1QTn", 13u << 16 },
    };
    SdkBuild b;
    SdkExportSections out = { 0 };
    sdk_build_init(&b, dir, "arm64-apple-ios27.3-simulator", NULL);
    const SdkModuleId m = sdk_build_add_module(&b, "A");
    const SdkDeclId q = make(&b, (Made){ DECL_PROTOCOL, "Q", "$s1A1QP", 0 });
    const SdkDeclId p = make(&b, (Made){ DECL_PROTOCOL, "P", "$s1A1PP", 0 });
    b.decls[q].introduced = b.decls[p].introduced = 13u << 16;
    AstType self = { .kind = TYPE_NAMED }, subjects[2] = { { .kind = TYPE_NAMED }, { .kind = TYPE_NAMED } };
    SdkRequirement r[2];
    SdkBuildGenerics g = { .requirements = r, .requirement_count = 2 };
    self.as.named.name.name = sv_from_cstr("Self");
    for (int i = 0; i < 2; i++) {
        const SdkDeclId id = make(&b, (Made){ DECL_ASSOCIATEDTYPE, list[i].name, NULL, p });
        b.decls[id].introduced = list[i].version;
        b.decls[id].generics = &g;
        subjects[i].as.named.name.name = sv_from_cstr(list[i].name);
        subjects[i].as.named.base = &self;
        r[i] = (SdkRequirement){ .kind = SDK_REQ_CONFORMS, .subject = &subjects[i], .decl = q, .symbol = list[i].symbol };
        sdk_build_add_export(&b, sv_from_cstr(list[i].symbol), m);
    }
    b.decls[p].generics = &g;
    check(sdk_make_exports(&b, 0, &out) && out.places.len == 2 * sizeof(SdkImgPlace), "places of conditions");
    const SdkImgPlace *place = (const SdkImgPlace *)(const void *)out.places.data;
    for (int i = 0; i < 2 && out.places.len == 2 * sizeof(*place); i++)
        check(place[i].is_known && place[i].introduced == list[i].version, list[i].symbol);
    free_sections(&out);
    sdk_build_free(&b);
}

/* ---- Declarations with trees: flags, fields and bodies ---- */

static const char SOURCE[] =
    "// swift-interface-format-version: 1.0\n"
    "public protocol Q {}\n"
    "public protocol P : Q { associatedtype T : Q\n func req() }\n"
    "@frozen public struct F {\n"
    "  @usableFromInline internal var a: Int\n"
    "  public var sum: Int { get }\n"
    "  @_hasStorage public var b: Int { get }\n"
    "  public static let shared: F\n"
    "  @inlinable public func inl(_ k: Int) -> Int { if k == .shared { return helper(of: k) }; let (one, two) = pair()\n"
    "    switch k { case .helper(let three): return three + pair().first; default: return one + two }\n"
    "    return helper(of: .helper(of: 1)) }\n"
    "  @_alwaysEmitIntoClient public func emitted() -> Int { let q = missing(1); return helper(with: q) }\n"
    "  @backDeployed(before: iOS 17.0) public func back() -> Int { return Builtin.zero() }\n"
    "  @_disfavoredOverload @_transparent public func clear() { }\n"
    "}\n"
    "public struct R { public var c: Int { get } }\n"
    "@_silgen_name(\"\") public func empty() -> Int\n@c(c_one) public func one() -> Int\n"
    "@_extern(c, \"c_two\") public func two() -> Int\n@_cdecl(\"c_three\") public func three() -> Int\n"
    "public func blockXL() -> Int\n"
    "public func helper(of x: Int, other: Int = 0) -> Int\n"
    "public func pair() -> (first: Int, Int)\npublic func + (a: Int, b: Int) -> Int\n"
    "public func == (a: Int, b: Int) -> Bool\n";

static const char SOURCE_SYMBOLS[] =
    "#symbol\tlibrary\tflags\tabout\n"
    "_$sempty\t/S/A\t\t\n_c_one\t/S/A\t\t\n_c_two\t/S/A\t\t\n_c_three\t/S/A\t\t\n_$sblockXB\t/S/A\t\t\n"
    "_$semitted\t/S/A\t\t\n_$spair\t/S/A\t\t\n"
    "_inl\t/S/A\t\t\n_back\t/S/A\t\t\n_$s1A1PMp\t/S/A\t\tA.P\n_$s1A1QMp\t/S/A\t\tA.Q\n"
    "_$s1T1A1PP_AC1QTn\t/S/A\t\tA.P.A.P.T: A.Q\n_$s1A1PPAA1QTb\t/S/A\t\tA.P: A.Q\n";
static const char SOURCE_NAMES[] = "#usr\tmangled\tstored\ns:a\t$sa\t0\ns:b\t$sb\t1\ns:sum\t$ssum\t\n";
static const char SOURCE_OPAQUE[] = "#usr\tunderlying\ns:inl\t$sSiD\ns:back\t\n";

static SdkDeclId add_tree(SdkBuild *b, AstDecl *d, SdkDeclId parent) {
    StrView name = sv_empty();
    AstDecl **members = NULL;
    uint32_t n = 0;
    if (d->kind == DECL_FUNC) name = d->as.func_decl.name.name;
    else if (d->kind == DECL_VAR || d->kind == DECL_LET) name = d->as.var_decl.bindings[0].pattern->as.ident.name;
    else if (d->kind == DECL_ASSOCIATEDTYPE) name = sv_from_cstr("T");
    else { name = d->as.type_decl.name.name; members = d->as.type_decl.members; n = d->as.type_decl.member_count; }
    SdkDeclId id = sdk_build_add_decl(b);
    SdkBuildDecl *e = &b->decls[id];
    e->ast = d;
    e->kind = d->kind;
    e->module = 1;
    e->parent = e->nominal = parent;
    e->name = e->full_name = arena_copy_bytes(&b->arena, name.ptr, name.len);
    char *usr = arena_alloc(&b->arena, name.len + 3, 1), *mangled = arena_alloc(&b->arena, name.len + 3, 1);
    snprintf(usr, name.len + 3, "s:%s", e->name);
    snprintf(mangled, name.len + 3, "$s%s", e->name);
    e->usr = usr;
    e->mangled = mangled;
    if (d->kind == DECL_FUNC) e->has_body = d->as.func_decl.has_body;
    if (parent) sdk_build_add_member(b, parent, id);
    for (uint32_t i = 0; i < n; i++) add_tree(b, members[i], id);
    return id;
}

static SdkBuildDecl *named(SdkBuild *b, const char *name) {
    for (uint32_t i = 1; i < b->decl_count; i++) if (strcmp(b->decls[i].name, name) == 0) return &b->decls[i];
    return NULL;
}

static bool flags(SdkBuild *b, const char *name, uint32_t want, uint32_t not) {
    const SdkBuildDecl *d = named(b, name);
    return d && (d->flags & want) == want && !(d->flags & not);
}

static bool line_in(FILE *f, const char *want) {
    char line[256];
    rewind(f);
    while (fgets(line, sizeof(line), f)) if (strstr(line, want)) return true;
    return false;
}

static SdkBuildGenerics *requirements(SdkBuild *b, SdkDeclId q) {
    static AstType self, t;
    static SdkRequirement r[2];
    static SdkBuildGenerics g;
    self.kind = t.kind = TYPE_NAMED;
    self.as.named.name.name = sv_from_cstr("Self");
    t.as.named.name.name = sv_from_cstr("T");
    t.as.named.base = &self;
    r[0] = (SdkRequirement){ .kind = SDK_REQ_CONFORMS, .subject = &self, .decl = q };
    r[1] = (SdkRequirement){ .kind = SDK_REQ_CONFORMS, .subject = &t, .decl = q };
    g = (SdkBuildGenerics){ .requirements = r, .requirement_count = 2 };
    named(b, "P")->generics = &g;
    return &g;
}

static void check_trees(SdkBuild *b, const SdkBuildGenerics *g, const SdkSymbolCounts *k) {
    const uint32_t emitted = SDK_DECL_CLIENT_EMITTED, inlinable = SDK_DECL_INLINABLE, stored = SDK_DECL_STORED;
    check(flags(b, "F", SDK_DECL_FROZEN | SDK_DECL_FIXED_LAYOUT, 0) && flags(b, "R", 0, SDK_DECL_FIXED_LAYOUT), "frozen");
    check(flags(b, "a", stored | SDK_DECL_USABLE_FROM_INLINE, 0) && flags(b, "b", stored, 0) && flags(b, "sum", 0, stored) &&
          flags(b, "shared", 0, stored) && flags(b, "c", 0, stored) && k->fields == 2 && k->fields_confirmed == 2, "fields");
    check(flags(b, "inl", inlinable, emitted) && flags(b, "emitted", emitted, inlinable) &&
          flags(b, "back", inlinable | emitted, 0), "inlinable and client-emitted");
    check(flags(b, "clear", SDK_DECL_TRANSPARENT | SDK_DECL_DISFAVORED | emitted, 0) && flags(b, "helper", 0, emitted), "transparent");
    static const char *const written[][2] = { { "empty", "_$sempty" }, { "one", "_c_one" }, { "two", "_c_two" },
                                              { "three", "_c_three" }, { "blockXL", "_$sblockXB" } };
    for (size_t i = 0; i < 5; i++)
        check(sym(b, (SdkDeclId)(named(b, written[i][0]) - b->decls), SDK_SYM_ENTITY, written[i][1]), "names written in attributes, and blocks");
    check(sym(b, (SdkDeclId)(named(b, "inl") - b->decls), SDK_SYM_OPAQUE_UNDERLYING, "$sSiD") && k->opaque == 2 &&
          k->opaque_known == 1 && k->opaque_differs == 1, "type behind an opaque result");
    check(g->requirements[0].symbol && strcmp(g->requirements[0].symbol, "_$s1A1PPAA1QTb") == 0 &&
          g->requirements[1].symbol && strcmp(g->requirements[1].symbol, "_$s1T1A1PP_AC1QTn") == 0 &&
          k->associated == 1 && k->associated_bound == 1, "requirements of a protocol");
    check(!named(b, "emitted")->symbols && strcmp(named(b, "emitted")->mangled, "$semittedsRi_zrlE") == 0 &&
          sym(b, (SdkDeclId)(named(b, "pair") - b->decls), SDK_SYM_ENTITY, "_$spair"), "the symbol of an older declaration");
}

static void test_trees(const char *dir) {
    SdkBuild b;
    FILE *report = tmpfile(), *builtins = tmpfile();
    if (!report || !builtins) { check(false, "temporary files"); return; }
    sdk_build_init(&b, dir, "arm64-apple-ios27.3-simulator", report);
    b.allow_missing = true;                                  /* two modules cannot be compiled */
    b.modules[sdk_build_add_module(&b, "A")].info.flags = SDK_MOD_SWIFT | SDK_MOD_RESILIENT;
    ParseResult res;
    SourceFile *f = parse_source_file(&b.arena, SOURCE, sizeof(SOURCE) - 1, &res);
    if (!res.ok) printf("line %u: %s\n", res.first_error.loc.line, res.first_error.msg);
    check(f && res.ok, "test source");
    for (uint32_t i = 0; f && i < f->decl_count; i++) add_tree(&b, f->decls[i], SDK_NONE);
    named(&b, "helper")->full_name = "helper(of:other:)";
    named(&b, "inl")->mangled = "inl";
    named(&b, "back")->mangled = "back";
    named(&b, "emitted")->mangled = "$semittedsRi_zrlE";
    named(&b, "pair")->mangled = "$spairsRi_zrlE";
    named(&b, "P")->mangled = "$s1A1PP";
    named(&b, "Q")->mangled = "$s1A1QP";
    SdkBuildGenerics *g = requirements(&b, (SdkDeclId)(named(&b, "Q") - b.decls));
    SdkSymbolCounts k;
    check(put(dir, "A.symbols.tsv", SOURCE_SYMBOLS) && put(dir, "A.mangled.tsv", SOURCE_NAMES) &&
          put(dir, "A.opaque.tsv", SOURCE_OPAQUE) && sdk_bind_symbols_counted(&b, &k, NULL), "trees are bound");
    check_trees(&b, g, &k);
    SdkBodyCounts n;
    sdk_check_bodies(&b, &n, builtins);
    fflush(report);
    check(n.bodies == 4 && n.missing == 1 && n.mismatched == 1 && n.bodies_with_problem == 1 && n.builtins == 1, "body counts");
    check(line_in(report, "F.emitted uses missing") && line_in(report, "F.emitted uses helper") &&
          line_in(builtins, "zero"), "body reports");
    drop(dir, "A.symbols.tsv");
    drop(dir, "A.mangled.tsv");
    drop(dir, "A.opaque.tsv");
    fclose(report);
    fclose(builtins);
    sdk_build_free(&b);
}

/* ---- Extracted files of a real SDK ---- */

static bool exports_to(const SdkBuild *b, const char *from, const char *to) {
    SdkModuleId f = sdk_build_find_module(b, sv_from_cstr(from)), t = sdk_build_find_module(b, sv_from_cstr(to));
    if (!f || !t) return false;
    for (uint32_t i = 0; i < b->modules[f].export_count; i++) if (b->modules[f].exports[i] == t) return true;
    return false;
}

static void test_work_modules(SdkBuild *b) {
    check(sdk_load_modules(b), "modules.tsv");
    if (b->error[0]) { printf("%s\n", b->error); return; }
    uint32_t swift = 0, clang = 0, overlays = 0, unlinked = 0;
    for (uint32_t i = 1; i < b->module_count; i++) {
        const SdkBuildModule *m = &b->modules[i];
        bool is_swift = m->info.flags & SDK_MOD_SWIFT;
        swift += is_swift;
        clang += (m->info.flags & SDK_MOD_CLANG) != 0;
        overlays += (m->info.flags & SDK_MOD_OVERLAY) != 0;
        if (is_swift && !m->info.install_name[0]) { unlinked++; printf("no library: %s\n", m->info.name); }
        check(!is_swift || m->interface_flags[0], "interface flags");
        check(!!(m->info.flags & SDK_MOD_OVERLAY) == (m->overlay_a != NULL), "overlay pair");
    }
    printf("%u modules: %u swift, %u clang, %u overlays, %u swift without a library\n", b->module_count - 1,
           swift, clang, overlays, unlinked);
    check(exports_to(b, "SwiftUI", "SwiftUICore"), "an exported import");
    check(exports_to(b, "UIKit", "Foundation"), "an exported include");
}

/* Four modules have no table of declarations: the stock compiler does not take them. */
static uint32_t load_kind(SdkBuild *b, uint32_t kind, bool (*one)(SdkBuild *, SdkModuleId)) {
    uint32_t left_out = 0;
    for (uint32_t m = 1; m < b->module_count; m++) {
        if (!(b->modules[m].info.flags & kind) || one(b, m)) continue;
        printf("left out: %s\n", b->error);
        b->modules[m].info.flags &= ~kind;
        b->error[0] = 0;
        left_out++;
    }
    return left_out;
}

static bool load_all(SdkBuild *b) {
    uint32_t swift = load_kind(b, SDK_MOD_SWIFT, sdk_load_swift), clang = load_kind(b, SDK_MOD_CLANG, sdk_load_clang);
    printf("left out: %u swift, %u clang\n", swift, clang);
    return sdk_bind_generics(b) && sdk_resolve(b);
}

static double percent(uint32_t part, uint32_t all) { return all ? 100.0 * part / all : 0; }

static void test_work_symbols(SdkBuild *b, FILE *unclaimed, FILE *builtins) {
    check(load_all(b), "declarations are loaded and resolved");
    if (b->error[0]) { printf("%s\n", b->error); return; }
    SdkSymbolCounts k;
    clock_t t = clock();
    check(sdk_bind_symbols_counted(b, &k, unclaimed), "symbols are bound");
    if (b->error[0]) { printf("%s\n", b->error); return; }
    printf("bound in %.0f ms\n", 1e3 * (double)(clock() - t) / CLOCKS_PER_SEC);
    printf("symbols: %u exported, %u claimed (%.1f%%)\n", k.exported, k.claimed, percent(k.claimed, k.exported));
    printf("declarations: %u, %u named by the digester (%u renamed), %u with a symbol, %u client-emitted, %u requirements,\n"
           "    %u without code, %u fields, %u Objective-C, %u without a name, %u overrides,\n"
           "    %u unavailable, %u unexplained; %u symbols left over\n", k.decls, k.named, k.renamed,
           k.with_symbol, k.emitted, k.required, k.no_code, k.stored, k.objc, k.unnamed, k.overrides, k.unavailable, k.unexplained,
           k.left_over);
    printf("conformances: %u, %u with a symbol; associated: %u, %u bound\n", k.conformances, k.conformances_with_symbol,
           k.associated, k.associated_bound);
    printf("fields: %u, %u confirmed; opaque: %u, %u known, %u differ\n", k.fields, k.fields_confirmed, k.opaque,
           k.opaque_known, k.opaque_differs);
    SdkBodyCounts n;
    sdk_check_bodies(b, &n, builtins);
    printf("bodies: %u, %u names, %u builtin uses, %u missing, %u mismatched, %u bodies with a problem\n", n.bodies,
           n.names, n.builtins, n.missing, n.mismatched, n.bodies_with_problem);
    check(k.with_symbol > k.decls / 3 && k.unexplained * 1000 < k.decls && k.left_over * 1000 < k.claimed,
          "fewer than one in a thousand without an explanation, on both sides");
}

static FILE *create(const char *dir, const char *name) {
    size_t n = strlen(dir) + strlen(name) + 2;
    char *path = malloc(n);
    if (!path) return NULL;
    snprintf(path, n, "%s/%s", dir, name);
    FILE *f = fopen(path, "w");
    free(path);
    return f;
}

static void write_conformances(const SdkBuild *b, FILE *f) {
    for (uint32_t i = 0; i < b->conformance_count; i++) {
        const SdkConformance *c = &b->conformances[i];
        const SdkBuildDecl *t = &b->decls[c->nominal], *p = &b->decls[c->protocol];
        fprintf(f, "%s\t%s\t%s\t%s\t%s\t%s\n", t->mangled ? t->mangled : t->name, p->mangled ? p->mangled : p->name,
                c->is_implied ? "implied" : c->is_conditional ? "conditional" : "stated",
                b->modules[b->decls[c->decl].module].info.name, c->descriptor ? c->descriptor : "",
                c->witness_table ? c->witness_table : "");
    }
}

/* out: where the lists go, or NULL for the module list only */
static void test_work(const char *dir, const char *out) {
    FILE *report = out ? create(out, "report.tsv") : NULL, *unclaimed = out ? create(out, "unclaimed.tsv") : NULL;
    FILE *builtins = out ? create(out, "builtins.txt") : NULL;
    SdkBuild b;
    sdk_build_init(&b, dir, "arm64-apple-ios27.3-simulator", report);
    test_work_modules(&b);
    if (out) {
        if (report && unclaimed && builtins) test_work_symbols(&b, unclaimed, builtins);
        else check(false, "the lists can be written");
    }
    FILE *conformances = out ? create(out, "conformances.tsv") : NULL;
    if (conformances) { write_conformances(&b, conformances); fclose(conformances); }
    sdk_build_free(&b);
    if (report) fclose(report);
    if (unclaimed) fclose(unclaimed);
    if (builtins) fclose(builtins);
}

int main(int argc, char **argv) {
    if ((argc == 3 || argc == 4) && strcmp(argv[1], "--work") == 0) {
        test_work(argv[2], argc == 4 ? argv[3] : NULL);
    } else {
        char dir[] = "/tmp/test_sdk_symbols.XXXXXX";
        if (!mkdtemp(dir)) { perror("mkdtemp"); return 2; }
        test_maps();
        test_stub(V4, "version 4");
        test_stub(V5, "version 5");
        test_mac_stub(MAC);
        test_mac_stub(MAC5);
        test_target();
        test_tv_target();
        test_modules(dir);
        test_bind(dir);
        test_moved(dir);
        test_optional(dir);
        test_inverses(dir);
        test_specialized(dir);
        test_condition(dir);
        test_trees(dir);
        rmdir(dir);
    }
    printf("test_sdk_symbols: %d passed, %d failed\n", passed, failed);
    return failed != 0;
}
