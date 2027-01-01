/*
 * links.c: who may see a symbol, compared with the objects that swiftc makes from links.swift.
 *     links plain.nm testing.nm          output of `nm -m`, the second one compiled with -enable-testing
 */
#include "mock.h"
#include "tests.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { DATA = 100 };                /* instead of a TlEntry: sym_link_data */

typedef struct Row {
    const char *symbol;             /* # is the text that tells files apart */
    const char *decl;               /* from the outside in, separated by `/`; a last `:` names the protocol of a conformance */
    int entry;
} Row;

static const Row kRows[] = {
    {"$s1M4OpenC10openMethodyyF", "open class Open/open func f", TL_ENTRY_SELF},
    {"$s1M4OpenC10openMethodyyFTq", "open class Open/open func f", DATA},
    {"$s1M4OpenC9pubMethodyySiF", "open class Open/public func f", TL_ENTRY_SELF},
    {"$s1M4OpenC9pubMethodyySiFfA_", "open class Open/public func f", TL_ENTRY_DEFAULT_ARG},
    {"$s1M4OpenC9intMethodyySiF", "open class Open/func f", TL_ENTRY_SELF},
    {"$s1M4OpenC9intMethodyySiFTq", "open class Open/func f", DATA},
    {"$s1M4OpenC9intMethodyySiFfA_", "open class Open/func f", TL_ENTRY_DEFAULT_ARG},
    {"$s1M4OpenC9priMethod#LLyyF", "open class Open/private func f", TL_ENTRY_SELF},
    {"$s1M4OpenC9priMethod#LLyyFTq", "open class Open/private func f", DATA},
    {"$s1M4OpenC8priAsync#LLyyYaF", "open class Open/private func f", TL_ENTRY_SELF},
    {"$s1M4OpenC8priClass#LLyyFZ", "open class Open/private static func f", TL_ENTRY_SELF},
    {"$s1M4OpenC9priStatic#LLyyFZ", "open class Open/private static final func f", TL_ENTRY_SELF},
    {"$s1M4OpenC8priFinal#LLyyF", "open class Open/private final func f", TL_ENTRY_SELF},
    {"$s1M4OpenC9intStoredSivg", "open class Open/var x/get", TL_ENTRY_SELF},
    {"$s1M4OpenC9intStoredSivpWvd", "open class Open/var x", DATA},
    {"$s1M4OpenC9intStoredSivpfi", "open class Open/var x", TL_ENTRY_STORED_INIT},
    {"$s1M4OpenC9priStored#LLSivM", "open class Open/private var x/modify", TL_ENTRY_SELF},
    {"$s1M4OpenC9priStored#LLSivpWvd", "open class Open/private var x", DATA},
    {"$s1M4OpenC9priStored#LLSivpfi", "open class Open/private var x", TL_ENTRY_STORED_INIT},
    {"$s1M4OpenC9priShared#LLSivau", "open class Open/private static final var x", TL_ENTRY_ADDRESSOR},
    {"$s1M4OpenC9priShared#LLSivpZ", "open class Open/private static final var x", DATA},
    {"$s1M4OpenC9priShared#LL_WZ", "open class Open/private static final var x", TL_ENTRY_GLOBAL_INIT},
    {"$s1M4OpenC8openObjcyyFTo", "open class Open/open func f", TL_ENTRY_OBJC},
    {"$s1M4OpenC10priDynamic#LLyyF", "open class Open/private dynamic func f", TL_ENTRY_SELF},
    {"$s1M4OpenC10priDynamic#LLyyFTo", "open class Open/private dynamic func f", TL_ENTRY_OBJC},
    {"$s1M4OpenCACycfC", "open class Open/public init", TL_ENTRY_ALLOC},
    {"$s1M4OpenCACycfc", "open class Open/public init", TL_ENTRY_INIT},
    {"$s1M4OpenC6hiddenACSi_tc#LlfC", "open class Open/private init", TL_ENTRY_ALLOC},
    {"$s1M4OpenC6hiddenACSi_tc#Llfc", "open class Open/private init", TL_ENTRY_INIT},
    {"$s1M4OpenC5otherACSi_tc#LlfC", "open class Open/private convenience init", TL_ENTRY_ALLOC},
    {"$s1M4OpenCfD", "open class Open/public deinit", TL_ENTRY_DEALLOC},
    {"$s1M4OpenCfd", "open class Open/public deinit", TL_ENTRY_DESTROY},
    {"$s1M4OpenCMn", "open class Open", DATA},
    {"$s1M4OpenC8intAddedyyF", "open class Open/extension/func f", TL_ENTRY_SELF},
    {"$s1M4OpenC8priAdded#LLyyF", "open class Open/extension/private func f", TL_ENTRY_SELF},
    {"$s1M4OpenC8pubAddedyyF", "open class Open/extension/public func f", TL_ENTRY_SELF},
    {"$s1M4OpenC10intMessageyyF", "open class Open/extension/dynamic func f", TL_ENTRY_SELF},
    {"$s1M4OpenC10intMessageyyFTo", "open class Open/extension/dynamic func f", TL_ENTRY_OBJC},
    {"$s1M4OpenC10priMessage#LLyyF", "open class Open/extension/private dynamic func f", TL_ENTRY_SELF},
    {"$s1M4OpenC10priMessage#LLyyFTo", "open class Open/extension/private dynamic func f", TL_ENTRY_OBJC},
    {"$s1M4OpenC12viaExtensionyyF", "open class Open/extension/public func f", TL_ENTRY_SELF},
    {"$s1M4OpenC7viaLessyyF", "open class Open/extension/func f", TL_ENTRY_SELF},
    {"$s1M5UnderC9intMethodyySiF", "open class Under/func f", TL_ENTRY_SELF},
    {"$s1M3PubC6hiddenACSi_tc#LlfC", "public class Pub/private init", TL_ENTRY_ALLOC},
    {"$s1M3PubC6hiddenACSi_tc#Llfc", "public class Pub/private init", TL_ENTRY_INIT},
    {"$s1M3PubC6neededACSi_tcfC", "public class Pub/required init", TL_ENTRY_ALLOC},
    {"$s1M3PubC9priMethod#LLyyF", "public class Pub/private func f", TL_ENTRY_SELF},
    {"$s1M3PubC6narrowSivg", "public class Pub/public var x/get", TL_ENTRY_SELF},
    {"$s1M3PubC6narrowSivs", "public class Pub/public var x/private set", TL_ENTRY_SELF},
    {"$s1M3PubC6narrowSivM", "public class Pub/public var x/private modify", TL_ENTRY_SELF},
    {"$s1M3PubC6narrowSivsTq", "public class Pub/public var x/private set", DATA},
    {"$s1M3PubC6narrowSivpWvd", "public class Pub/public var x", DATA},
    {"$s1M3PubC9priStored#LLSivpfi", "public class Pub/private var x", TL_ENTRY_STORED_INIT},
    {"$s1M3PubC2In#LLV1fyyF", "public class Pub/fileprivate struct In/func f", TL_ENTRY_SELF},
    {"$s1M3PubC2In#LLVMn", "public class Pub/fileprivate struct In", DATA},
    {"$s1M8PubFinalC6hiddenACSi_tc#LlfC", "public final class PubFinal/private init", TL_ENTRY_ALLOC},
    {"$s1M8PubFinalC9priMethod#LLyyF", "public final class PubFinal/private func f", TL_ENTRY_SELF},
    {"$s1M8PubFinalC9priStored#LLSivg", "public final class PubFinal/private var x/get", TL_ENTRY_SELF},
    {"$s1M8PubFinalC9priStored#LLSivpfi", "public final class PubFinal/private var x", TL_ENTRY_STORED_INIT},
    {"$s1M8PubFinalC9intStoredSivpWvd", "public final class PubFinal/var x", DATA},
    {"$s1M4Int0C9priMethod#LLyyF", "class Int0/private func f", TL_ENTRY_SELF},
    {"$s1M4Int0C9intMethodyySiFfA_", "class Int0/func f", TL_ENTRY_DEFAULT_ARG},
    {"$s1M4Int0C9priStored#LLSivpfi", "class Int0/private var x", TL_ENTRY_STORED_INIT},
    {"$s1M4Int0CfD", "class Int0/deinit", TL_ENTRY_DEALLOC},
    {"$s1M4Int0CMa", "class Int0", DATA},
    {"$s1M3Fil#LLC6methodyyF", "fileprivate class Fil/func f", TL_ENTRY_SELF},
    {"$s1M3Fil#LLCMn", "fileprivate class Fil", DATA},
    {"$s1M3ActC9priMethod#LLyyF", "public actor Act/private func f", TL_ENTRY_SELF},
    {"$s1M3ActC9intMethodyyF", "public actor Act/func f", TL_ENTRY_SELF},
    {"$s1M5ValueV9pubStoredSivg", "public struct Value/public var x/get", TL_ENTRY_SELF},
    {"$s1M5ValueV9intStoredSivs", "public struct Value/var x/set", TL_ENTRY_SELF},
    {"$s1M5ValueV9priStored#LLSivpfi", "public struct Value/private var x", TL_ENTRY_STORED_INIT},
    {"$s1M5ValueV9pubSharedSaySiGvau", "public struct Value/public static var x", TL_ENTRY_ADDRESSOR},
    {"$s1M5ValueV9pubSharedSaySiGvpZ", "public struct Value/public static var x", DATA},
    {"$s1M5ValueV9intSharedSaySiGvau", "public struct Value/static var x", TL_ENTRY_ADDRESSOR},
    {"$s1M5ValueV9intSharedSaySiGvpZ", "public struct Value/static var x", DATA},
    {"$s1M5ValueVACycfC", "public struct Value/public init", TL_ENTRY_ALLOC},
    {"$s1M5ValueVAA6WantedAAMc", "public struct Value:public protocol Wanted", DATA},
    {"$s1M5ValueVAA6WantedA2aDP4wantyyFTW", "public struct Value:public protocol Wanted", TL_ENTRY_WITNESS},
    {"$s1M5ValueVAA8IntProtoAAMc", "public struct Value:protocol IntProto", DATA},
    {"$s1M5ValueVAA8IntProtoA2aDP4needyyFTW", "public struct Value:protocol IntProto", TL_ENTRY_WITNESS},
    {"$s1M5ValueVAA8FilProto#LLAAMc", "public struct Value:fileprivate protocol FilProto", DATA},
    {"$s1M5ValueVAA8FilProto#LLAAWP", "public struct Value:fileprivate protocol FilProto", DATA},
    {"$s1M8IntValueVAA6WantedAAWP", "struct IntValue:public protocol Wanted", DATA},
    {"$s1M8IntValueVAA6WantedA2aDP4wantyyFTW", "struct IntValue:public protocol Wanted", TL_ENTRY_WITNESS},
    {"$sSayxG1M8IntProtoA2bCP4needyyFTW", "public struct Value:protocol IntProto", TL_ENTRY_WITNESS},
    {"$s1M6FrozenV9priStored#LLSivpfi", "public frozen struct Frozen/private var x", TL_ENTRY_STORED_INIT},
    {"$s1M6FrozenV9pubStoredSivpfi", "public frozen struct Frozen/public var x", TL_ENTRY_STORED_INIT},
    {"$s1M5CasesO5InnerV1xSivg", "public enum Cases/public struct Inner/public var x/get", TL_ENTRY_SELF},
    {"$s1M6WantedMp", "public protocol Wanted", DATA},
    {"$s1M8IntProtoMp", "protocol IntProto", DATA},
    {"$s1M8FilProto#LLMp", "fileprivate protocol FilProto", DATA},
    {"$s1M6WantedPAAE10pubDefaultyyF", "public protocol Wanted/extension/public func f", TL_ENTRY_SELF},
    {"$s1M6WantedPAAE10intDefaultyyF", "public protocol Wanted/extension/func f", TL_ENTRY_SELF},
    {"$sSi1ME8pubAddedyyF", "public struct Int/extension/public func f", TL_ENTRY_SELF},
    {"$sSi1ME9intSharedSivau", "public struct Int/extension/static var x", TL_ENTRY_ADDRESSOR},
    {"$s1M6UsableV9pubStoredSivpfi", "ufi struct Usable/public var x", TL_ENTRY_STORED_INIT},
    {"$s1M6UsableV9pubStoredSivg", "ufi struct Usable/public var x/get", TL_ENTRY_SELF},
    {"$s1M6UsableV9pubMethodyySiF", "ufi struct Usable/public func f", TL_ENTRY_SELF},
    {"$s1M6UsableV9pubMethodyySiFfA_", "ufi struct Usable/public func f", TL_ENTRY_DEFAULT_ARG},
    {"$s1M6UsableV9intMethodyySiF", "ufi struct Usable/func f", TL_ENTRY_SELF},
    {"$s1M6UsableV9intMethodyySiFfA_", "ufi struct Usable/func f", TL_ENTRY_DEFAULT_ARG},
    {"$s1M6UsableV9ufiMethodyySiF", "ufi struct Usable/ufi func f", TL_ENTRY_SELF},
    {"$s1M6UsableV9ufiMethodyySiFfA_", "ufi struct Usable/ufi func f", TL_ENTRY_DEFAULT_ARG},
    {"$s1M6UsableVMn", "ufi struct Usable", DATA},
    {"$s1M11UsableClassC9priMethod#LLyyF", "ufi class UsableClass/private func f", TL_ENTRY_SELF},
    {"$s1M11UsableClassC9pubMethodyyF", "ufi class UsableClass/public func f", TL_ENTRY_SELF},
    {"$s1M11UsableClassC9intMethodyyF", "ufi class UsableClass/func f", TL_ENTRY_SELF},
    {"$s1M9ufiGlobalSivau", "ufi var x", TL_ENTRY_ADDRESSOR},
    {"$s1M9ufiGlobalSivp", "ufi var x", DATA},
    {"$s1M11UsableProtoMp", "ufi protocol UsableProto", DATA},
    {"$s1M7pubFuncyS2iF", "public func f", TL_ENTRY_SELF},
    {"$s1M7pubFuncyS2iFfA_", "public func f", TL_ENTRY_DEFAULT_ARG},
    {"$s1M7pubFuncyS2iF5localL_SiyF", "public func f/local func g", TL_ENTRY_SELF},
    {"$s1M7pubFuncyS2iF5LocalL_VMn", "public func f/local struct Local", DATA},
    {"$s1M7pubFuncyS2iF5LocalL_V1fSiyF", "public func f/local struct Local/local func g", TL_ENTRY_SELF},
    {"$s1M7intFuncyS2iF", "func f", TL_ENTRY_SELF},
    {"$s1M7intFuncyS2iFfA_", "func f", TL_ENTRY_DEFAULT_ARG},
    {"$s1M7priFunc#LLyS2iF", "private func f", TL_ENTRY_SELF},
    {"$s1M7priFunc#LLyS2iFfA_", "private func f", TL_ENTRY_DEFAULT_ARG},
    {"$s1M9pubGlobalSivp", "public var x", DATA},
    {"$s1M9intGlobalSivp", "var x", DATA},
    {"$s1M9priGlobal#LLSivp", "private var x", DATA},
    {"$s1M9priGlobal#LLSivau", "private var x", TL_ENTRY_ADDRESSOR},
    {"$s1M7pubLazySSvau", "public var x", TL_ENTRY_ADDRESSOR},
    {"$s1M7pubLazy_WZ", "public var x", TL_ENTRY_GLOBAL_INIT},
    {"$s1M11pubComputedSivs", "public var x/set", TL_ENTRY_SELF},
    {"$s1M7pubSomeQryFQOMQ", "public func f", DATA},
    {"$s1M7inlFuncyS2i_SitF", "public inlinable func f", TL_ENTRY_SELF},
    {"$s1M7inlFuncyS2i_SitFfA0_", "public inlinable func f", TL_ENTRY_DEFAULT_ARG},
    {"$s1M7inlFuncyS2i_SitF5localL_SiyF", "public inlinable func f/local func g", TL_ENTRY_SELF},
    {"$s1M7aeiFuncyS2iF", "public aei func f", TL_ENTRY_SELF},
    {"$s1M6aeiIntyyF", "aei func f", TL_ENTRY_SELF},
    {"$s1M6HasAeiV3aeiyyF", "struct HasAei/aei func f", TL_ENTRY_SELF},
    {"$s1M7traFuncyyF", "public transparent func f", TL_ENTRY_SELF},
    {"$s1M6traIntyyF", "transparent func f", TL_ENTRY_SELF},
    {"$s1M7bacFuncyyF", "public func f", TL_ENTRY_SELF},
    {"$s1M6cdePubys5Int32VADF", "public func f", TL_ENTRY_SELF},
    {"cdecl_pub", "public func f", TL_ENTRY_SELF},
    {"silgen_int", "func f", TL_ENTRY_SELF},
    {"silgen_pub", "public func f", TL_ENTRY_SELF},
    {"$s1M7pacFuncyS2iF", "package func f", TL_ENTRY_SELF},
    {"$s1M7pacFuncyS2iFfA_", "package func f", TL_ENTRY_DEFAULT_ARG},
    {"$s1M8PacClassC9priMethod#LLyyF", "package class PacClass/private func f", TL_ENTRY_SELF},
    {"$s1M8PacClassC9pacMethodyyF", "package class PacClass/package func f", TL_ENTRY_SELF},
};

/* ---- Declarations from their description ---- */

typedef struct Word { const char *text; int set; uint32_t value; } Word;
enum { W_ACCESS, W_KIND, W_FLAG, W_ATTR, W_ACC, W_LOCAL };
static const Word kWords[] = {
    {"open", W_ACCESS, DCL_OPEN}, {"public", W_ACCESS, DCL_PUBLIC}, {"package", W_ACCESS, DCL_PACKAGE},
    {"fileprivate", W_ACCESS, DCL_FILEPRIVATE}, {"private", W_ACCESS, DCL_PRIVATE},
    {"class", W_KIND, DCL_CLASS}, {"actor", W_KIND, DCL_ACTOR}, {"struct", W_KIND, DCL_STRUCT}, {"enum", W_KIND, DCL_ENUM},
    {"protocol", W_KIND, DCL_PROTOCOL}, {"extension", W_KIND, DCL_EXTENSION}, {"func", W_KIND, DCL_FUNC},
    {"var", W_KIND, DCL_VAR}, {"init", W_KIND, DCL_INIT}, {"deinit", W_KIND, DCL_DEINIT},
    {"static", W_FLAG, DCL_F_STATIC}, {"final", W_FLAG, DCL_F_FINAL}, {"required", W_FLAG, DCL_F_REQUIRED},
    {"dynamic", W_FLAG, DCL_F_DYNAMIC}, {"convenience", W_FLAG, DCL_F_CONVENIENCE}, {"frozen", W_FLAG, DCL_F_FROZEN},
    {"ufi", W_ATTR, 0}, {"aei", W_ATTR, 1}, {"inlinable", W_ATTR, 2}, {"transparent", W_ATTR, 3},
    {"get", W_ACC, DCL_GET}, {"set", W_ACC, DCL_SET}, {"modify", W_ACC, DCL_MODIFY}, {"local", W_LOCAL, 0},
};
static const char *const kAttrs[] = {"@usableFromInline", "@_alwaysEmitIntoClient", "@inlinable", "@_transparent"};

static const Word *word(const char *text, size_t n) {
    for (size_t i = 0; i < sizeof(kWords) / sizeof(*kWords); i++)
        if (strlen(kWords[i].text) == n && memcmp(kWords[i].text, text, n) == 0) return &kWords[i];
    return NULL;
}

static uint64_t written_access(DclAccess a) {
    static const uint64_t kMods[] = {MOD_PRIVATE, MOD_FILEPRIVATE, 0, MOD_PACKAGE, MOD_PUBLIC, MOD_OPEN};
    return kMods[a];
}

static const Dcl *decl_part(OneCx *cx, const char *text, size_t length, const Dcl *parent) {
    Arena *a = cx->module->arena;
    AstDecl *ast = ARENA_ALLOC(a, AstDecl);
    MkDcl *d = mk_dcl(cx, DCL_FUNC, "x", parent);
    bool written = false;
    d->d.access = DCL_INTERNAL;
    d->d.ast = ast;
    for (const char *p = text, *end = text + length; p < end;) {
        size_t n = 0;
        while (p + n < end && p[n] != ' ') n++;
        const Word *w = word(p, n);
        if (w && w->set == W_ACCESS) d->d.access = (DclAccess)w->value, written = true;
        if (w && w->set == W_KIND) d->d.kind = (DclKind)w->value;
        if (w && w->set == W_FLAG) d->d.flags |= w->value;
        if (w && w->set == W_ACC) d->d.kind = DCL_ACCESSOR, d->d.acc = (DclAcc)w->value;
        if (w && w->set == W_LOCAL) d->local = true;
        if (w && w->set == W_ATTR) {
            ast->attrs.items = ARENA_ALLOC(a, AstAttr);
            ast->attrs.items[0].name = sv_from_cstr(kAttrs[w->value]);
            ast->attrs.count = 1;
        }
        p += n + (p + n < end);
    }
    ast->mods = written_access(d->d.access);
    if (d->d.kind == DCL_EXTENSION) {
        d->nominal = parent;
        d->d.parent = dcl_this_module(cx);
        d->d.access = parent->access;
        ast->mods = 0;
    } else if (d->d.kind == DCL_ACCESSOR) {
        d->d.ast = NULL;
        if (!written) d->d.access = parent->access;
    }
    /* what contains it counts, but an extension only as its type does */
    if (parent && parent->kind != DCL_MODULE && !d->local && parent->access < d->d.access) d->d.access = parent->access;
    if (d->local) d->d.access = DCL_FILEPRIVATE;
    return &d->d;
}

static const Dcl *decl(OneCx *cx, const char *text, size_t length) {
    const Dcl *at = dcl_this_module(cx);
    mk(at)->d.access = DCL_OPEN;
    for (const char *p = text, *end = text + length; p < end;) {
        size_t n = 0;
        while (p + n < end && p[n] != '/') n++;
        at = decl_part(cx, p, n, at);
        p += n + 1u;
    }
    return at;
}

static bool link_of(OneCx *cx, const Row *row, SymLink *out) {
    const char *colon = strchr(row->decl, ':');
    if (colon) {
        DclConf *conf = ARENA_ALLOC(cx->module->arena, DclConf);
        conf->type = conf->where = decl(cx, row->decl, (size_t)(colon - row->decl));
        conf->proto = decl(cx, colon + 1, strlen(colon + 1));
        TlFuncRef thunk = {.decl = conf->proto, .entry = TL_ENTRY_WITNESS, .conf = conf};
        return row->entry == DATA ? sym_link_data(cx, conf->type, conf, out) : sym_link(cx, thunk, out);
    }
    const Dcl *d = decl(cx, row->decl, strlen(row->decl));
    TlFuncRef f = {.decl = d, .entry = (TlEntry)row->entry};
    return row->entry == DATA ? sym_link_data(cx, d, NULL, out) : sym_link(cx, f, out);
}

/* ---- The stock object ---- */

typedef enum Who { NOBODY = 0, FILE_ONLY, MODULE_ONLY, ON_DEMAND, EVERYBODY } Who;
static const char *const kWho[] = {"absent", "private", "hidden", "shared", "public"};
static const Who kEveryone[] = {NOBODY, FILE_ONLY, MODULE_ONLY, ON_DEMAND, EVERYBODY};

static Who who(const char *line) {
    if (strstr(line, "weak private external")) return ON_DEMAND;
    if (strstr(line, "non-external")) return FILE_ONLY;
    if (strstr(line, "private external")) return MODULE_ONLY;
    return strstr(line, " external") ? EVERYBODY : NOBODY;
}

/* Puts # in the place of the text that tells files apart. */
static void plain_name(char *s) {
    for (char *at = s; (at = strstr(at, "33_")) != NULL; at++)
        if (strspn(at + 3, "0123456789ABCDEF") >= 32u) {
            *at = '#';
            memmove(at + 1, at + 35, strlen(at + 35) + 1u);
        }
}

static void read_nm(OneCx *cx, const char *path, SymMap *out) {
    FILE *f = fopen(path, "r");
    if (!f) {
        perror(path);
        exit(2);
    }
    char *line = NULL;
    size_t cap = 0;
    while (getline(&line, &cap, f) > 0) {
        char *name = strrchr(line, ' ');
        if (!name || name[1] != '_' || strstr(line, "(undefined)")) continue;
        name[strcspn(name, "\n")] = '\0';
        plain_name(name);
        name = arena_copy_cstr(cx->module->arena, name + 2);
        SymKey key = {name, NULL, (uint32_t)strlen(name), 0, true};
        sym_map_put(cx->module->arena, out, key, &kEveryone[who(line)]);
    }
    free(line);
    fclose(f);
}

static Who stock(const SymMap *nm, const char *name) {
    SymKey key = {name, NULL, (uint32_t)strlen(name), 0, true};
    const Who *known = sym_map_get(nm, key);
    return known ? *known : NOBODY;
}

static Who ours(IrLinkage l) {
    static const Who kSame[] = {EVERYBODY, ON_DEMAND, MODULE_ONLY, ON_DEMAND, FILE_ONLY, NOBODY, NOBODY};
    return kSame[l];
}

static uint32_t compare(const char *path, bool testable, uint32_t *absent) {
    OneCx *cx = one_test_cx("M");
    OneOptions options = *cx->module->options;
    SymMap nm = {0};
    uint32_t wrong = 0;
    mk_reset();
    options.testable = testable;
    cx->module->options = &options;
    read_nm(cx, path, &nm);
    for (size_t i = 0; i < sizeof(kRows) / sizeof(*kRows); i++) {
        SymLink link = {0};
        Who theirs = stock(&nm, kRows[i].symbol);
        bool known = link_of(cx, &kRows[i], &link) && link.defined_here;
        if (theirs == NOBODY) {
            printf("not in the object: %s\n", kRows[i].symbol);
            ++*absent;
        } else if (!known || ours(link.linkage) != theirs) {
            printf("%s%s: stock %s, ours %s\n", testable ? "testing: " : "", kRows[i].symbol, kWho[theirs],
                   known ? kWho[ours(link.linkage)] : "not known");
            wrong++;
        }
    }
    one_test_cx_free(cx);
    return wrong;
}

/* ---- What other objects define ---- */

typedef struct Far { const char *what, *decl; TlEntry entry; DclReach reach; uint32_t introduced; int linkage; bool here; } Far;
enum { REFUSED = -1 };
static const Far kFar[] = {
    {"library function", "public func f", TL_ENTRY_SELF, DCL_EXTERNAL, 0, IR_EXTERNAL, false},
    {"new library function", "public func f", TL_ENTRY_SELF, DCL_EXTERNAL, 27u << 16, IR_EXTERNAL_WEAK, false},
    {"library body without symbol", "public aei func f", TL_ENTRY_SELF, DCL_CLIENT, 0, IR_SHARED, true},
    {"back deployed", "public func f", TL_ENTRY_SELF, DCL_BACK_DEPLOY, 0, IR_EXTERNAL_WEAK, false},
    {"C function", "public func f", TL_ENTRY_SELF, DCL_C, 0, IR_EXTERNAL, false},
    {"C body in a header", "public func f", TL_ENTRY_SELF, DCL_INLINE_C, 0, IR_SHARED, true},
    {"method of another file", "class C/func f", TL_ENTRY_SELF, DCL_SIBLING, 0, IR_EXTERNAL, false},
    {"private one of another file", "struct S/private func f", TL_ENTRY_SELF, DCL_SIBLING, 0, REFUSED, false},
    {"dynamic method of this file", "public class C/public func f", TL_ENTRY_SELF, DCL_OBJC, 0, IR_PUBLIC, true},
    {"for the checker only", "public func f", TL_ENTRY_SELF, DCL_NOWHERE, 0, REFUSED, false},
    {"not known", "public func f", TL_ENTRY_SELF, DCL_REACH_UNKNOWN, 0, REFUSED, false},
};

static uint32_t check_far(void) {
    OneCx *cx = one_test_cx("M");
    OneOptions options = *cx->module->options;
    uint32_t wrong = 0;
    mk_reset();
    options.min_os = 17u << 16;
    cx->module->options = &options;
    for (size_t i = 0; i < sizeof(kFar) / sizeof(*kFar); i++) {
        const Far *r = &kFar[i];
        const Dcl *d = decl(cx, r->decl, strlen(r->decl));
        SymLink link = {0};
        TlFuncRef f = {.decl = d, .entry = r->entry};
        mk(d)->reach = r->reach;
        mk(d)->introduced = r->introduced;
        bool known = sym_link(cx, f, &link);
        if (known != (r->linkage != REFUSED) || (known && ((int)link.linkage != r->linkage || link.defined_here != r->here ||
                                                           link.weak_import != (link.linkage == IR_EXTERNAL_WEAK)))) {
            printf("%s: linkage %d, here %d\n", r->what, known ? (int)link.linkage : REFUSED, link.defined_here);
            wrong++;
        }
    }
    one_test_cx_free(cx);
    return wrong;
}

int links_main(int argc, char **argv) {
    uint32_t absent = 0, wrong = check_far();
    if (argc != 3) return 2;
    wrong += compare(argv[1], false, &absent);
    wrong += compare(argv[2], true, &absent);
    printf("%zu symbols in two objects: %u different, %u absent\n", sizeof(kRows) / sizeof(*kRows), wrong, absent);
    return wrong || absent;
}
