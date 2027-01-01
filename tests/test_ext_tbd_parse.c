#include "../linker/tbd_parse.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static unsigned checks, failures;

#define CHECK(test) do { \
    ++checks; \
    if (!(test)) { \
        fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #test); \
        ++failures; \
    } \
} while (0)

static bool equal(const char *a, const char *b) {
    return a == b || (a && b && !strcmp(a, b));
}

static const char multiple[] =
    "--- !tapi-tbd\n"
    "tbd-version:     4\n"
    "targets:         [ arm64e-macos, arm64-macos, arm64-ios-simulator,\n"
    "                   x86_64-macos ]\n"
    "uuids:\n"
    "  - target:          arm64-macos\n"
    "    value:           '01234567-89AB-CDEF-0123-456789ABCDEF'\n"
    "flags:           [ flat_namespace, not_app_extension_safe, installapi ]\n"
    "install-name:    '/usr/lib/libShapes.dylib'\n"
    "current-version: 42.16.3\n"
    "compatibility-version: 2.7\n"
    "swift-abi-version: 5\n"
    "parent-umbrella:\n"
    "  - targets:         [ arm64-macos ]\n"
    "    umbrella:        Drawing\n"
    "reexported-libraries:\n"
    "  - targets:         [ arm64-macos ]\n"
    "    libraries:       [ '/usr/lib/libPoints.dylib', '/usr/lib/libLines.dylib' ]\n"
    "  - targets:         [ arm64e-macos ]\n"
    "    libraries:       [ '/usr/lib/libExtra.dylib' ]\n"
    "exports:\n"
    "  - targets:         [ arm64-macos, arm64-ios-simulator ]\n"
    "    symbols:         [ _draw, '_stroke',\n"
    "                       \"_fill\", '_a,b#c', '_it''s' ] # continuation\n"
    "    objc-classes:    [ Shape ]\n"
    "    objc-eh-types:   [ ShapeError ]\n"
    "    objc-ivars:      [ Shape.origin ]\n"
    "    weak-symbols:    [ _hint ]\n"
    "    thread-local-symbols: [ _context ]\n"
    "  - targets:         [ arm64-macos ]\n"
    "    symbols:         [ _exact ]\n"
    "  - targets:         [ arm64e-macos ]\n"
    "    symbols:         [ _other ]\n"
    "  - targets:         [ arm64-ios-simulator ]\n"
    "    symbols:         [ _sim ]\n"
    "reexports:\n"
    "  - targets:         [ arm64-macos ]\n"
    "    symbols:         [ _alias ]\n"
    "    objc-classes:    [ Path ]\n"
    "undefineds:\n"
    "  - targets:         [ arm64-macos ]\n"
    "    symbols:         [ _requires ]\n"
    "    weak-symbols:    [ _maybe ]\n"
    "--- !tapi-tbd\n"
    "tbd-version:     4\n"
    "targets:         [ arm64-ios ]\n"
    "install-name:    '/usr/lib/libMobile.dylib'\n"
    "exports:\n"
    "  - targets:         [ arm64-ios ]\n"
    "    symbols:         [ _mobile ]\n"
    "--- !tapi-tbd\n"
    "tbd-version:     4\n"
    "targets:         [ arm64e-macos, x86_64-macos ]\n"
    "install-name:    '/usr/lib/libPoints.dylib'\n"
    "exports:\n"
    "  - targets:         [ arm64e-macos ]\n"
    "    symbols:         [ _point ]\n"
    "  - targets:         [ x86_64-macos ]\n"
    "    symbols:         [ _foreign ]\n"
    "...\n";

static const char legacy[] =
    "--- !tapi-tbd-v3\n"
    "archs:           [ armv7, arm64 ]\n"
    "platform:        ios\n"
    "install-name:    '/usr/lib/libSample.dylib'\n"
    "current-version: 10.1\n"
    "compatibility-version: 3\n"
    "swift-abi-version: 5\n"
    "objc-constraint: retain_release\n"
    "exports:\n"
    "  - archs:           [ arm64 ]\n"
    "    re-exports:      [ '/usr/lib/libShared.dylib' ]\n"
    "    symbols:         [ _sample ]\n"
    "    weak-def-symbols: [ _hook ]\n"
    "    objc-classes:    [ Sample ]\n"
    "    objc-ivars:      [ Sample.value ]\n"
    "    thread-local-symbols: [ _counter ]\n"
    "  - archs:           [ armv7 ]\n"
    "    symbols:         [ _old ]\n"
    "undefineds:\n"
    "  - archs:           [ arm64 ]\n"
    "    weak-ref-symbols: [ _optional ]\n"
    "...\n";

static const char directives[] =
    "--- !tapi-tbd\n"
    "tbd-version: 4\n"
    "targets: [ arm64-macos ]\n"
    "install-name: '/usr/lib/libNew.dylib'\n"
    "exports:\n"
    "  - targets: [ arm64-macos ]\n"
    "    symbols: [ _moved, _removed, _stable, _weak,\n"
    "               '$ld$previous$/usr/lib/libOld.dylib$1.2.3$1$10.0$12.0$_moved$',\n"
    "               '$ld$hide$os11.0$_removed', '$ld$add$os11.0$_added',\n"
    "               '$ld$weak$os11.0$_weak' ]\n"
    "...\n";

static const char modern[] =
    "{\n"
    "  \"main_library\": {\n"
    "    \"current_versions\": [{\"version\":\"384.7\"}],\n"
    "    \"compatibility_versions\": [{\"version\":\"2.1.4\"}],\n"
    "    \"exported_symbols\": [\n"
    "      {\"data\":{\"global\":[\"_buffer\",\"_escaped\\u005fvalue\"],\n"
    "               \"objc_class\":[\"Buffer\"],\"objc_ivar\":[\"Buffer.size\"]}},\n"
    "      {\"targets\":[\"arm64-ios-simulator\"],\"text\":{\"global\":[\"_write\"]}},\n"
    "      {\"targets\":[\"arm64-ios\"],\"text\":{\"global\":[\"_device\"]}}\n"
    "    ],\n"
    "    \"install_names\": [{\"name\":\"/usr/lib/libBuffer.dylib\"}],\n"
    "    \"target_info\": [{\"target\":\"arm64-ios-simulator\"},{\"target\":\"arm64-ios\"}]\n"
    "  },\n"
    "  \"tapi_tbd_version\": 5\n"
    "}\n";

static TbdIndex *fixture(const char *source, const char *target, uint32_t deployment) {
    TbdIndex *index = tbd_create(target, deployment);
    CHECK(index != NULL);
    if (!index) return NULL;
    size_t offset = 0, size = strlen(source);
    char *copy = malloc(size);
    CHECK(copy != NULL);
    if (!copy) {
        tbd_free(index);
        return NULL;
    }
    memcpy(copy, source, size);
    TbdStatus status = tbd_parse(index, copy, size, &offset);
    free(copy);
    CHECK(status == TBD_OK);
    if (status != TBD_OK) {
        fprintf(stderr, "%s at byte %zu for %s\n", tbd_status_string(status), offset, target);
        tbd_free(index);
        return NULL;
    }
    return index;
}

static void expect_symbol(TbdIndex *index, const char *name, uint32_t flags, size_t doc) {
    TbdSymbol s = {0};
    bool undefined = (flags & TBD_UNDEFINED) != 0;
    bool found = undefined ? tbd_lookup_undefined(index, name, &s) : tbd_lookup_sym(index, name, &s);
    CHECK(found && equal(s.name, name) && s.document == doc && (s.flags & flags) == flags);
    if (!found || s.document != doc || (s.flags & flags) != flags)
        fprintf(stderr, "symbol %s expected flags %#x in %zu, got %#x in %u\n",
                name, (unsigned)flags, doc, (unsigned)s.flags, (unsigned)s.document);
    if (undefined) CHECK(!tbd_lookup_sym(index, name, NULL));
}

/* Duplicates may resolve to a different document. Every visible spelling
 * still needs a public lookup entry, including those outside the sample. */
static bool verify_lookups(const TbdIndex *index) {
    size_t count = tbd_symbol_count(index);
    for (size_t i = 0; i < count; ++i) {
        TbdSymbol s, resolved;
        if (!tbd_symbol_at(index, i, &s) || !s.name || !*s.name) return false;
        if (s.flags & TBD_HIDDEN) continue;
        bool undef = (s.flags & TBD_UNDEFINED) != 0;
        bool found = undef ? tbd_lookup_undefined(index, s.name, &resolved)
                           : tbd_lookup_sym(index, s.name, &resolved);
        if (!found || !equal(resolved.name, s.name) ||
            (resolved.flags & (TBD_HIDDEN | TBD_UNDEFINED)) != (s.flags & TBD_UNDEFINED)) {
            fprintf(stderr, "missing or incorrect lookup for %s at %zu\n", s.name, i);
            return false;
        }
    }
    return true;
}

static bool same_index(const TbdIndex *a, const TbdIndex *b) {
    if (tbd_document_count(a) != tbd_document_count(b) ||
        tbd_symbol_count(a) != tbd_symbol_count(b) ||
        tbd_directive_count(a) != tbd_directive_count(b)) return false;
    for (size_t i = 0; i < tbd_document_count(a); ++i) {
        TbdDocument x, y;
        if (!tbd_document_at(a, i, &x) || !tbd_document_at(b, i, &y) ||
            !equal(x.install_name, y.install_name) || !equal(x.target, y.target) ||
            !equal(x.parent_umbrella, y.parent_umbrella) || x.flags != y.flags ||
            x.format_version != y.format_version || x.current_version != y.current_version ||
            x.compatibility_version != y.compatibility_version ||
            x.swift_abi_version != y.swift_abi_version || x.first_symbol != y.first_symbol ||
            x.symbol_count != y.symbol_count || x.reexport_count != y.reexport_count) return false;
        for (size_t j = 0; j < x.reexport_count; ++j) {
            const char *name = tbd_reexport_at(a, i, j);
            if (!name || !equal(name, tbd_reexport_at(b, i, j))) return false;
        }
    }
    for (size_t i = 0; i < tbd_symbol_count(a); ++i) {
        TbdSymbol x, y;
        if (!tbd_symbol_at(a, i, &x) || !tbd_symbol_at(b, i, &y) ||
            x.document != y.document || x.flags != y.flags ||
            !equal(x.name, y.name) || !equal(x.install_name, y.install_name)) return false;
    }
    for (size_t i = 0; i < tbd_directive_count(a); ++i) {
        TbdDirective x, y;
        if (!tbd_directive_at(a, i, &x) || !tbd_directive_at(b, i, &y) ||
            x.document != y.document || x.kind != y.kind || x.platform != y.platform ||
            x.start_version != y.start_version || x.end_version != y.end_version ||
            x.compatibility_version != y.compatibility_version ||
            !equal(x.name, y.name) || !equal(x.raw, y.raw) ||
            !equal(x.install_name, y.install_name)) return false;
    }
    return true;
}

static double milliseconds(clock_t start) {
    return 1000.0 * (double)(clock() - start) / CLOCKS_PER_SEC;
}

static TbdIndex *roundtrip(const TbdIndex *index, bool timed) {
    CHECK(verify_lookups(index));
    uint8_t *data = NULL;
    size_t size = 0;
    clock_t start = clock();
    TbdStatus status = tbd_index_encode(index, &data, &size);
    double encode_ms = milliseconds(start);
    CHECK(status == TBD_OK && data && size > 1);
    if (status != TBD_OK || !data || size <= 1) {
        free(data);
        return NULL;
    }
    TbdIndex *copy = NULL;
    start = clock();
    status = tbd_index_decode(data, size, &copy);
    double decode_ms = milliseconds(start);
    CHECK(status == TBD_OK && copy);
    if (timed) {
        printf("cache %zu bytes, encode %.3f ms, decode %.3f ms\n", size, encode_ms, decode_ms);
    } else {
        TbdIndex *bad = NULL;
        CHECK(tbd_index_decode(data, size - 1, &bad) != TBD_OK);
        if (bad) tbd_free(bad);
        bad = NULL;
        data[0] ^= 0xff;
        CHECK(tbd_index_decode(data, size, &bad) != TBD_OK);
        if (bad) tbd_free(bad);
    }
    free(data);
    if (copy) {
        CHECK(same_index(index, copy));
        CHECK(verify_lookups(copy));
    }
    return copy;
}

static void test_v4(void) {
    TbdIndex *index = fixture(multiple, "arm64-macos", 0);
    if (!index) return;
    TbdDocument a = {0}, b = {0};
    TbdSymbol s = {0};
    CHECK(tbd_document_count(index) == 2);
    CHECK(tbd_document_at(index, 0, &a));
    CHECK(tbd_document_at(index, 1, &b));
    CHECK(a.format_version == 4 && a.swift_abi_version == 5);
    CHECK(a.current_version == TBD_VERSION(42, 16, 3));
    CHECK(a.compatibility_version == TBD_VERSION(2, 7, 0));
    CHECK(a.flags == (TBD_FLAT_NAMESPACE | TBD_NOT_APP_EXTENSION_SAFE | TBD_INSTALLAPI));
    CHECK(equal(a.install_name, "/usr/lib/libShapes.dylib"));
    CHECK(equal(a.parent_umbrella, "Drawing"));
    CHECK(equal(a.target, "arm64-macos"));
    CHECK(equal(b.target, "arm64e-macos"));
    CHECK(a.first_symbol == 0 && b.first_symbol == a.symbol_count);
    CHECK(b.symbol_count == 1 && tbd_symbol_count(index) == a.symbol_count + 1);
    CHECK(a.reexport_count == 2 && b.reexport_count == 0);
    CHECK(equal(tbd_reexport_at(index, 0, 0), "/usr/lib/libPoints.dylib"));
    CHECK(equal(tbd_reexport_at(index, 0, 1), "/usr/lib/libLines.dylib"));
    CHECK(!tbd_reexport_at(index, 0, 2));
    CHECK(!tbd_reexport_at(index, 2, 0));
    CHECK(!tbd_document_at(index, 2, &a));
    CHECK(!tbd_symbol_at(index, tbd_symbol_count(index), &s));
    CHECK(!tbd_lookup_undefined(index, "_draw", NULL));
    const char *visible[] = {"_draw", "_stroke", "_fill", "_a,b#c", "_it's", "_exact"};
    for (size_t i = 0; i < sizeof(visible) / sizeof(*visible); ++i)
        expect_symbol(index, visible[i], 0, 0);
    expect_symbol(index, "_point", 0, 1);
    CHECK(tbd_lookup_sym(index, "_point", &s) && equal(s.install_name, b.install_name));
    expect_symbol(index, "_OBJC_CLASS_$_Shape", TBD_OBJC_CLASS, 0);
    expect_symbol(index, "_OBJC_METACLASS_$_Shape", TBD_OBJC_METACLASS, 0);
    expect_symbol(index, "_OBJC_EHTYPE_$_ShapeError", TBD_OBJC_EH_TYPE, 0);
    expect_symbol(index, "_OBJC_CLASS_$_ShapeError", TBD_OBJC_CLASS, 0);
    expect_symbol(index, "_OBJC_METACLASS_$_ShapeError", TBD_OBJC_METACLASS, 0);
    expect_symbol(index, "_OBJC_IVAR_$_Shape.origin", TBD_OBJC_IVAR, 0);
    expect_symbol(index, "_hint", TBD_WEAK_DEF, 0);
    expect_symbol(index, "_context", TBD_THREAD_LOCAL, 0);
    expect_symbol(index, "_alias", TBD_REEXPORTED, 0);
    expect_symbol(index, "_OBJC_CLASS_$_Path", TBD_REEXPORTED | TBD_OBJC_CLASS, 0);
    expect_symbol(index, "_requires", TBD_UNDEFINED, 0);
    expect_symbol(index, "_maybe", TBD_UNDEFINED | TBD_WEAK_REF, 0);
    CHECK(!tbd_lookup_sym(index, "_sim", NULL));
    CHECK(!tbd_lookup_sym(index, "_mobile", NULL));
    CHECK(!tbd_lookup_sym(index, "_foreign", NULL));
    CHECK(!tbd_lookup_sym(index, "_other", NULL));
    TbdIndex *copy = roundtrip(index, false);
    if (copy) tbd_free(copy);
    tbd_free(index);

    index = fixture(multiple, "arm64-ios-simulator", 0);
    if (!index) return;
    CHECK(tbd_document_count(index) == 1);
    CHECK(tbd_document_at(index, 0, &a) && a.reexport_count == 0);
    CHECK(tbd_lookup_sym(index, "_sim", NULL));
    CHECK(!tbd_lookup_sym(index, "_exact", NULL));
    CHECK(!tbd_lookup_sym(index, "_point", NULL));
    CHECK(!tbd_lookup_sym(index, "_mobile", NULL));
    CHECK(!tbd_lookup_undefined(index, "_requires", NULL));
    tbd_free(index);
}

static void test_v3(void) {
    TbdIndex *index = fixture(legacy, "arm64-ios", 0);
    if (!index) return;
    TbdDocument d = {0};
    CHECK(tbd_document_at(index, 0, &d));
    CHECK(d.format_version == 3 && d.swift_abi_version == 5);
    CHECK(d.current_version == TBD_VERSION(10, 1, 0));
    CHECK(d.compatibility_version == TBD_VERSION(3, 0, 0));
    CHECK(d.reexport_count == 1);
    CHECK(equal(tbd_reexport_at(index, 0, 0), "/usr/lib/libShared.dylib"));
    expect_symbol(index, "_sample", 0, 0);
    expect_symbol(index, "_hook", TBD_WEAK_DEF, 0);
    expect_symbol(index, "_counter", TBD_THREAD_LOCAL, 0);
    expect_symbol(index, "_OBJC_CLASS_$_Sample", TBD_OBJC_CLASS, 0);
    expect_symbol(index, "_OBJC_IVAR_$_Sample.value", TBD_OBJC_IVAR, 0);
    expect_symbol(index, "_optional", TBD_UNDEFINED | TBD_WEAK_REF, 0);
    CHECK(!tbd_lookup_sym(index, "_old", NULL));
    tbd_free(index);
}

static void test_v5(void) {
    TbdIndex *index = fixture(modern, "arm64-ios-simulator", 0);
    if (!index) return;
    TbdDocument d = {0};
    CHECK(tbd_document_count(index) == 1 && tbd_document_at(index, 0, &d));
    CHECK(d.format_version == 5 && equal(d.install_name, "/usr/lib/libBuffer.dylib"));
    CHECK(d.current_version == TBD_VERSION(384, 7, 0));
    CHECK(d.compatibility_version == TBD_VERSION(2, 1, 4));
    expect_symbol(index, "_buffer", TBD_DATA, 0);
    expect_symbol(index, "_escaped_value", TBD_DATA, 0);
    expect_symbol(index, "_OBJC_CLASS_$_Buffer", TBD_DATA | TBD_OBJC_CLASS, 0);
    expect_symbol(index, "_OBJC_IVAR_$_Buffer.size", TBD_DATA | TBD_OBJC_IVAR, 0);
    expect_symbol(index, "_write", TBD_TEXT, 0);
    CHECK(!tbd_lookup_sym(index, "_device", NULL));
    TbdIndex *copy = roundtrip(index, false);
    if (copy) tbd_free(copy);
    tbd_free(index);
}

static void test_directives(void) {
    TbdIndex *index = fixture(directives, "arm64-macos", 0);
    if (!index) return;
    CHECK(tbd_directive_count(index) == 4);
    CHECK(tbd_lookup_sym(index, "_removed", NULL));
    CHECK(!tbd_lookup_sym(index, "_added", NULL));
    TbdSymbol symbol = {0};
    CHECK(tbd_lookup_sym(index, "_moved", &symbol) &&
          equal(symbol.install_name, "/usr/lib/libNew.dylib"));
    bool previous = false, hide = false, add = false, weak = false;
    for (size_t i = 0; i < tbd_directive_count(index); ++i) {
        TbdDirective d = {0};
        CHECK(tbd_directive_at(index, i, &d));
        CHECK(d.document == 0 && d.raw && !tbd_lookup_sym(index, d.raw, NULL));
        switch (d.kind) {
        case TBD_LD_PREVIOUS:
            previous = equal(d.name, "_moved") && equal(d.install_name, "/usr/lib/libOld.dylib");
            CHECK(d.platform == 1 && d.compatibility_version == TBD_VERSION(1, 2, 3));
            CHECK(d.start_version == TBD_VERSION(10, 0, 0));
            CHECK(d.end_version == TBD_VERSION(12, 0, 0));
            break;
        case TBD_LD_HIDE: hide = equal(d.name, "_removed"); break;
        case TBD_LD_ADD: add = equal(d.name, "_added"); break;
        case TBD_LD_WEAK: weak = equal(d.name, "_weak"); break;
        default: break;
        }
    }
    CHECK(previous && hide && add && weak);
    tbd_free(index);

    index = fixture(directives, "arm64-macos", TBD_VERSION(11, 0, 0));
    if (!index) return;
    CHECK(tbd_lookup_sym(index, "_moved", &symbol) && (symbol.flags & TBD_PREVIOUS) &&
          equal(symbol.install_name, "/usr/lib/libOld.dylib"));
    CHECK(!tbd_lookup_sym(index, "_removed", NULL));
    CHECK(tbd_lookup_sym(index, "_added", NULL));
    CHECK(tbd_lookup_sym(index, "_stable", NULL));
    bool hidden = false;
    for (size_t i = 0; i < tbd_symbol_count(index); ++i) {
        if (tbd_symbol_at(index, i, &symbol) && equal(symbol.name, "_removed"))
            hidden = (symbol.flags & TBD_HIDDEN) != 0;
    }
    CHECK(hidden);
    TbdIndex *copy = roundtrip(index, false);
    tbd_free(index);
    if (copy) {
        CHECK(!tbd_lookup_sym(copy, "_removed", NULL));
        CHECK(tbd_lookup_sym(copy, "_moved", &symbol) &&
              equal(symbol.install_name, "/usr/lib/libOld.dylib"));
        tbd_free(copy);
    }

    index = fixture(directives, "arm64-macos", TBD_VERSION(12, 0, 0));
    if (!index) return;
    CHECK(tbd_lookup_sym(index, "_moved", &symbol) && !(symbol.flags & TBD_PREVIOUS) &&
          equal(symbol.install_name, "/usr/lib/libNew.dylib"));
    tbd_free(index);
}

static void test_install_names(void) {
    static const char source[] =
        "--- !tapi-tbd\ntbd-version: 4\n"
        "targets: [ arm64-ios-simulator, arm64-ios, arm64-macos ]\n"
        "install-name: /current\ncurrent-version: 21.3\ncompatibility-version: 4\n"
        "exports:\n  - targets: [ arm64-ios-simulator, arm64-ios, arm64-macos ]\n"
        "    symbols: [ _one, _special, '$ld$previous$/specific$1.0$7$2.0$19.0$_special$',\n"
        "               '$ld$previous$/zero$$7$18.0$18.0$_one$', '$ld$previous$/initial$$2$$5.0$$',\n"
        "               '$ld$previous$/prev$$7$2.0$19.0$$', '$ld$install_name$os10.1$/old' ]\n"
        "    weak-symbols: [ _two ]\n...\n";
    static const struct {
        const char *target;
        uint32_t version;
        const char *library, *special;
    } cases[] = {
        {"arm64-ios-simulator", TBD_VERSION(18, 0, 0), "/prev", "/specific"},
        {"arm64-ios", TBD_VERSION(18, 0, 0), "/current", "/current"},
        {"arm64-ios", TBD_VERSION(4, 0, 0), "/initial", "/initial"},
        {"arm64-ios-simulator", TBD_VERSION(19, 0, 0), "/current", "/current"},
        {"arm64-macos", TBD_VERSION(10, 1, 0), "/old", "/old"},
        {"arm64-macos", TBD_VERSION(10, 1, 1), "/current", "/current"}
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(*cases); ++i) {
        TbdIndex *index = fixture(source, cases[i].target, cases[i].version);
        if (!index) continue;
        TbdIndex *views[] = {index, roundtrip(index, false)};
        for (size_t j = 0; j < 2 && views[j]; ++j) {
            TbdDocument d;
            TbdSymbol s;
            CHECK(tbd_document_at(views[j], 0, &d) && equal(d.install_name, "/current") &&
                  d.current_version == TBD_VERSION(21, 3, 0) &&
                  d.compatibility_version == TBD_VERSION(4, 0, 0) && d.symbol_count == 3);
            TbdDirective zero;
            CHECK(tbd_directive_at(views[j], 1, &zero) && zero.kind == TBD_LD_PREVIOUS &&
                  zero.start_version == zero.end_version);
            CHECK(tbd_lookup_sym(views[j], "_one", &s) && equal(s.install_name, cases[i].library));
            CHECK(tbd_lookup_sym(views[j], "_two", &s) && equal(s.install_name, cases[i].library) &&
                  (s.flags & TBD_WEAK_DEF));
            CHECK(tbd_lookup_sym(views[j], "_special", &s) && equal(s.install_name, cases[i].special));
            tbd_free(views[j]);
        }
    }
}

static void test_duplicate_symbols(void) {
    static const char source[] =
        "--- !tapi-tbd\ntbd-version: 4\ntargets: [ arm64-macos ]\ninstall-name: /weak\n"
        "exports:\n  - targets: [ arm64-macos ]\n    weak-symbols: [ _shared ]\n"
        "--- !tapi-tbd\ntbd-version: 4\ntargets: [ arm64-macos ]\ninstall-name: /strong\n"
        "exports:\n  - targets: [ arm64-macos ]\n    symbols: [ _shared ]\n"
        "--- !tapi-tbd\ntbd-version: 4\ntargets: [ arm64-macos ]\ninstall-name: /consumer\n"
        "undefineds:\n  - targets: [ arm64-macos ]\n    symbols: [ _shared ]\n...\n";
    TbdIndex *index = fixture(source, "arm64-macos", 0);
    if (!index) return;
    TbdIndex *views[] = {index, roundtrip(index, false)};
    for (size_t i = 0; i < 2 && views[i]; ++i) {
        TbdSymbol s;
        CHECK(tbd_lookup_sym(views[i], "_shared", &s) && equal(s.install_name, "/strong") &&
              !(s.flags & (TBD_WEAK_DEF | TBD_UNDEFINED)));
        CHECK(tbd_lookup_undefined(views[i], "_shared", &s) && s.document == 2 &&
              (s.flags & TBD_UNDEFINED));
        tbd_free(views[i]);
    }
}

static void test_errors(void) {
    static const char *const malformed[] = {
        "--- !tapi-tbd\ntbd-version: 4\ntargets: [ arm64-macos\ninstall-name: /lib\n",
        "--- !tapi-tbd\ntbd-version: 4\ntargets: [ arm64-macos ]\ninstall-name: 'unterminated\n",
        "--- !tapi-tbd\ntbd-version: 4\ntargets: [ arm64-macos ]\n",
        "{\"tapi_tbd_version\":5,\"main_library\":{\"install_names\":[{\"name\":null}],"
        "\"target_info\":[{\"target\":\"arm64-macos\"}]}}",
        "{\"tapi_tbd_version\":5,\"main_library\":{",
        "{\"tapi_tbd_version\":5,\"main_library\":{\"k\":\"\\u00xx\"}}",
        "{\"tapi_tbd_version\":5,\"main_library\":{}} garbage",
        "--- !tapi-tbd\ntbd-version: 4\ntargets: [ arm64-macos ]\ninstall-name: /first\n"
        "exports:\n  - targets: [ arm64-macos ]\n    symbols: [ _first ]\n"
        "--- !tapi-tbd\ntbd-version: 4\ntargets: [ arm64-macos ]\n"
    };
    TbdIndex *index = fixture(directives, "arm64-macos", 0);
    if (!index) return;
    size_t count = tbd_symbol_count(index);
    for (size_t i = 0; i < sizeof(malformed) / sizeof(*malformed); ++i) {
        size_t offset = SIZE_MAX, len = strlen(malformed[i]);
        TbdStatus status = tbd_parse(index, malformed[i], len, &offset);
        CHECK(status == TBD_INVALID_FORMAT);
        CHECK(offset <= len);
        CHECK(tbd_document_count(index) == 1 && tbd_symbol_count(index) == count);
        CHECK(tbd_directive_count(index) == 4);
        CHECK(tbd_lookup_sym(index, "_stable", NULL));
        CHECK(!tbd_lookup_sym(index, "_first", NULL));
    }
    const char future[] =
        "--- !tapi-tbd\ntbd-version: 88\ntargets: [ arm64-macos ]\ninstall-name: /future\n";
    CHECK(tbd_parse(index, future, sizeof(future) - 1, NULL) == TBD_UNSUPPORTED_VERSION);
    CHECK(tbd_parse(index, legacy, sizeof(legacy) - 1, NULL) == TBD_NO_TARGET);
    const char nul[] = "--- !tapi-tbd\ntbd-version: 4\0\ntargets: [ arm64-macos ]\n";
    CHECK(tbd_parse(index, nul, sizeof(nul) - 1, NULL) != TBD_OK);
    CHECK(tbd_document_count(index) == 1 && tbd_symbol_count(index) == count);
    CHECK(tbd_parse(index, multiple, sizeof(multiple) - 1, NULL) == TBD_OK);
    CHECK(tbd_document_count(index) == 3);
    expect_symbol(index, "_stable", 0, 0);
    expect_symbol(index, "_point", 0, 2);
    TbdIndex *copy = roundtrip(index, false);
    if (copy) tbd_free(copy);
    tbd_free(index);
}

static bool benchmark(const TbdIndex *index) {
    const size_t attempts = 1000000;
    size_t total = tbd_symbol_count(index), count = 0;
    if (!total || total > SIZE_MAX / sizeof(const char *)) return false;
    const char **names = malloc(total * sizeof(*names));
    if (!names) return false;
    for (size_t i = 0; i < total; ++i) {
        TbdSymbol s;
        if (!tbd_symbol_at(index, i, &s)) {
            free(names);
            return false;
        }
        if (!(s.flags & (TBD_UNDEFINED | TBD_HIDDEN))) names[count++] = s.name;
    }
    if (!count) {
        fprintf(stderr, "no visible exports to benchmark\n");
        free(names);
        return false;
    }
    /* Deterministic sampling across the combined index, including later files. */
    uint32_t state = 17;
    size_t hits = 0;
    clock_t start = clock();
    for (size_t i = 0; i < attempts; ++i) {
        state = state * 1664525u + 1013904223u;
        hits += tbd_lookup_sym(index, names[state % count], NULL);
    }
    double elapsed = milliseconds(start);
    printf("%zu visible exports, %zu/%zu successful lookups, %.3f ms, %.1f ns/lookup\n",
           count, hits, attempts, elapsed, elapsed * 1000000.0 / attempts);
    free(names);
    return hits == attempts;
}

static int parse_files(const char *target, int count, char **paths) {
    TbdIndex *index = tbd_create(target, 0);
    if (!index) {
        fprintf(stderr, "cannot create index for %s\n", target);
        return 1;
    }
    double total_ms = 0;
    for (int i = 0; i < count; ++i) {
        size_t offset = 0, docs = tbd_document_count(index), symbols = tbd_symbol_count(index);
        clock_t start = clock();
        TbdStatus status = tbd_parse_file(index, paths[i], &offset);
        double elapsed = milliseconds(start);
        total_ms += elapsed;
        printf("%s: %.3f ms, %zu documents, %zu symbols\n", paths[i], elapsed,
               tbd_document_count(index) - docs, tbd_symbol_count(index) - symbols);
        if (status != TBD_OK) {
            fprintf(stderr, "%s at byte %zu: %s\n", paths[i], offset, tbd_status_string(status));
            ++failures;
        }
    }
    printf("%s: %d files, %.3f ms total parse, %zu documents, %zu symbols, %zu directives\n",
           target, count, total_ms, tbd_document_count(index), tbd_symbol_count(index),
           tbd_directive_count(index));
    TbdIndex *copy = roundtrip(index, true);
    tbd_free(index);
    if (copy) {
        if (!failures) printf("verified all %zu symbol records before and after decoding\n",
                              tbd_symbol_count(copy));
        CHECK(benchmark(copy));
        tbd_free(copy);
    }
    return failures ? 1 : 0;
}

int main(int argc, char **argv) {
    if (argc >= 3) return parse_files(argv[1], argc - 2, argv + 2);
    if (argc != 1) {
        fprintf(stderr, "usage: %s [target stub-file ...]\n", argv[0]);
        return 2;
    }
    test_v4();
    test_v3();
    test_v5();
    test_directives();
    test_install_names();
    test_duplicate_symbols();
    test_errors();
    printf("%u checks, %u failures\n", checks, failures);
    return failures ? 1 : 0;
}
