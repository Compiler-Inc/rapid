/* dcl_import.c: `#if canImport(X)`. Looks for a module where the stock compiler does: the modules of the build, the folders
 * given with -I and -F, and the SDK. A Swift module is a file or folder `X.swiftmodule`, a C module a framework or an entry
 * in a module map. Compared for the modules and submodules of the SDKs and their versions: tests/one/P03/imports.sh. */
#include "dcl_image.h"
#include "dcl_in.h"
#include "../sdk/target.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

typedef enum Found { FOUND_NOT = 0, FOUND, FOUND_REFUSED /* there, but not for Swift */, FOUND_CANNOT_TELL } Found;

static bool is_folder(const char *path) {
    struct stat s;
    return stat(path, &s) == 0 && S_ISDIR(s.st_mode);
}

static bool is_file(const char *path) {
    struct stat s;
    return stat(path, &s) == 0 && S_ISREG(s.st_mode);
}

/* The file system may take `dispatch` for `Dispatch`; the compiler does not. */
static bool is_spelled(const char *folder, const char *name) {
    DIR *all = opendir(folder);
    bool found = false;
    if (!all) return false;
    for (const struct dirent *e; !found && (e = readdir(all));) found = !strcmp(e->d_name, name);
    closedir(all);
    return found;
}

/* ---- Module maps ---- */

typedef struct Map {
    OneCx *cx;
    const char *folder, *at, *end;
    StrView word;                   /* a name, a text without its quotes, or one other character; empty at the end */
} Map;

static bool is_name_char(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '.' || (c & 0x80);
}

static const char *after(const char *from, const char *end, const char *what) {
    const size_t n = strlen(what);
    for (; from + n <= end; from++) {
        if (memcmp(from, what, n) == 0) return from + n;
    }
    return end;
}

static bool next_word(Map *m) {
    for (;;) {
        while (m->at < m->end && (*m->at == ' ' || *m->at == '\t' || *m->at == '\n' || *m->at == '\r')) m->at++;
        if (m->end - m->at < 2 || *m->at != '/') break;
        if (m->at[1] == '/') m->at = after(m->at, m->end, "\n");
        else if (m->at[1] == '*') m->at = after(m->at + 2, m->end, "*/");
        else break;
    }
    const char *start = m->at;
    if (m->at == m->end) {
        m->word = sv_empty();
        return false;
    }
    if (*start == '"') {
        m->at = after(start + 1, m->end, "\"");
        const bool closed = m->at - start >= 2 && m->at[-1] == '"';
        m->word = sv_make(start + 1, (uint32_t)(m->at - start - (closed ? 2 : 1)));
        return true;
    }
    while (m->at < m->end && is_name_char(*m->at)) m->at++;
    if (m->at == start) m->at++;
    m->word = sv_make(start, (uint32_t)(m->at - start));
    return true;
}

static bool open_map(Map *m, OneCx *cx, const char *folder, const char *path) {
    FILE *f = fopen(path, "rb");
    *m = (Map){.cx = cx, .folder = folder};
    if (!f) return false;
    OneText text = {.arena = cx->scratch};
    char part[4096];
    for (size_t n; (n = fread(part, 1, sizeof part, f)) > 0;) one_text_sv(&text, sv_make(part, (uint32_t)n));
    fclose(f);
    m->at = text.items;
    m->end = text.items ? text.items + text.count : NULL;
    if (m->end - m->at >= 3 && (unsigned char)m->at[0] == 0xEF && (unsigned char)m->at[1] == 0xBB && (unsigned char)m->at[2] == 0xBF) {
        m->at += 3;
    }
    return text.items != NULL;
}

/* Features of Clang module maps on Apple arm64 (iOS, iOS simulator, macOS).
 * Returns 1 if the feature holds, 0 if it does not, -1 if unknown (e.g. cplusplus). */
static int map_feature(StrView name) {
    static const char *const k_yes[] = {"arm", "arm64", "blocks", "gnuinlineasm", "neon", "objc", "swift"};
    static const char *const k_no[] = {"altivec", "exclavekit", "freestanding", "htm", "macabi", "maccatalyst",
                                       "opencl", "sve", "systemz", "vx", "windows", "x86", "x86_64", "zvector"};
    for (size_t i = 0; i < sizeof k_yes / sizeof k_yes[0]; i++) if (sv_eq_cstr(name, k_yes[i])) return 1;
    for (size_t i = 0; i < sizeof k_no / sizeof k_no[0]; i++) if (sv_eq_cstr(name, k_no[i])) return 0;
    return -1;
}

/* `requires objc, !swift` */
static Found conditions(Map *m) {
    Found found = FOUND;
    for (bool more = true; more;) {
        if (!next_word(m)) return FOUND_CANNOT_TELL;
        const bool without = sv_eq_cstr(m->word, "!");
        if (without && !next_word(m)) return FOUND_CANNOT_TELL;
        const int has = map_feature(m->word);
        if (has < 0) {
            if (found == FOUND) found = FOUND_CANNOT_TELL;
        } else if ((has != 0) == without) {
            found = FOUND_REFUSED;
        }
        const char *next = m->at;
        more = next_word(m) && sv_eq_cstr(m->word, ",");
        if (!more) m->at = next;
    }
    return found;
}

/* How the module `full` stands to the one that is looked for, both dotted. */
typedef enum Kin { KIN_NONE = 0, KIN_ABOVE /* what is looked for may be in it */, KIN_SAME } Kin;

static Kin kin_of(StrView full, StrView path) {
    if (full.len > path.len || memcmp(full.ptr, path.ptr, full.len) != 0) return KIN_NONE;
    return full.len == path.len ? KIN_SAME : path.ptr[full.len] == '.' ? KIN_ABOVE : KIN_NONE;
}

static StrView join(OneCx *cx, StrView outer, StrView name) {
    return sv_from_cstr(one_printf(cx->scratch, "%.*s.%.*s", (int)outer.len, outer.ptr, (int)name.len, name.ptr));
}

static Found in_map(OneCx *cx, const char *folder, const char *path, StrView name, uint32_t nested);

/* The map that an `extern module` names, by the word that was read last. */
static Found in_other_map(Map *m, StrView name, uint32_t nested) {
    if (nested > 3) return FOUND_CANNOT_TELL;
    const char *other = one_printf(m->cx->scratch, "%s/%.*s", m->folder, (int)m->word.len, m->word.ptr);
    return in_map(m->cx, one_printf(m->cx->scratch, "%.*s", (int)(strrchr(other, '/') - other), other), other, name, nested + 1);
}

/* The rest of the module `full` behind its name. If it stands above `path`, the answer is about `path`: only what a map
 * writes out counts, not what `module *` makes of the headers, and all modules on the way have to be there for Swift. */
static Found rest_of_module(Map *m, StrView full, StrView path, uint32_t nested) {
    const bool above = kin_of(full, path) == KIN_ABOVE;
    uint32_t depth = 0;
    Found found = FOUND, inner = FOUND_NOT;
    bool is_extern = false;
    while (next_word(m)) {
        if (sv_eq_cstr(m->word, "{")) depth++;
        else if (sv_eq_cstr(m->word, "}") && depth && --depth == 0) {
            if (!above) return found;
            if (inner == FOUND_NOT || inner == FOUND_REFUSED) return inner;
            if (found == FOUND_REFUSED) return FOUND_REFUSED;
            return inner > found ? inner : found;
        } else if (depth == 1 && sv_eq_cstr(m->word, "requires")) {
            const Found under = conditions(m);
            if (under == FOUND_REFUSED || (under == FOUND_CANNOT_TELL && found == FOUND)) found = under;
        } else if (above && depth == 1 && sv_eq_cstr(m->word, "extern")) {
            is_extern = true;
        } else if (above && depth == 1 && sv_eq_cstr(m->word, "module")) {
            if (!next_word(m)) break;
            const StrView name = join(m->cx, full, m->word);
            const bool wanted = kin_of(name, path) != KIN_NONE;
            Found here = FOUND_NOT;
            if (!is_extern) here = rest_of_module(m, name, wanted ? path : name, nested);
            else if (!next_word(m)) break;
            else if (wanted) here = in_other_map(m, path, nested);
            is_extern = false;
            if (wanted && inner == FOUND_NOT) inner = here;
        }
    }
    return FOUND_CANNOT_TELL;
}

/* `extern module X "file"` names another map, whose modules can then all be found. */
static Found in_map(OneCx *cx, const char *folder, const char *path, StrView name, uint32_t nested) {
    Map m;
    if (!open_map(&m, cx, folder, path)) return FOUND_NOT;
    bool is_extern = false;
    while (next_word(&m)) {
        if (sv_eq_cstr(m.word, "extern")) is_extern = true;
        if (!sv_eq_cstr(m.word, "module")) continue;
        if (!next_word(&m)) return FOUND_CANNOT_TELL;
        const StrView full = m.word;
        const Kin kin = kin_of(full, name);
        if (!is_extern) {
            const Found found = rest_of_module(&m, full, kin ? name : full, nested);
            if (kin && found) return found;
            continue;
        }
        is_extern = false;
        if (!next_word(&m)) return FOUND_CANNOT_TELL;
        const Found found = in_other_map(&m, name, nested);
        if (found) return found;
        if (kin == KIN_SAME) return FOUND_CANNOT_TELL;
    }
    return FOUND_NOT;
}

static Found in_dir_maps(OneCx *cx, const char *folder, StrView name) {
    static const char *const files[] = {"module.modulemap", "module.private.modulemap", "module.map"};
    for (size_t i = 0; i < sizeof files / sizeof files[0]; i++) {
        const Found found = in_map(cx, folder, one_printf(cx->scratch, "%s/%s", folder, files[i]), name, 0);
        if (found != FOUND_NOT) return found;
    }
    return FOUND_NOT;
}

/* The map of a folder with headers, and those of the folders in it. */
static Found in_headers(OneCx *cx, const char *folder, StrView name) {
    Found found = in_dir_maps(cx, folder, name);
    if (found != FOUND_NOT) return found;
    DIR *all = opendir(folder);
    if (!all) return FOUND_NOT;
    for (const struct dirent *e; found == FOUND_NOT && (e = readdir(all));) {
        if (e->d_name[0] == '.' || e->d_type == DT_REG) continue;
        const char *inner = one_printf(cx->scratch, "%s/%s", folder, e->d_name);
        found = in_dir_maps(cx, inner, name);
    }
    closedir(all);
    return found;
}

/* ---- Swift modules and frameworks ---- */

/* A module that Swift itself reads: `interface` is its text, NULL if there is only a binary one or an image. */
typedef struct SwiftModule {
    bool found;
    const char *interface;
} SwiftModule;

/* The target without its version, "arm64-apple-ios-simulator": what the files in a `.swiftmodule` folder are named after.
 * The name of macOS in the target is `macosx`, that of the files `macos`. */
static const char *plain_target(OneCx *cx) {
    OneText text = {.arena = cx->scratch};
    uint32_t dashes = 0;
    for (const char *p = cx->options->target ? cx->options->target : ""; *p; p++) {
        dashes += *p == '-';
        if (dashes == 2 && !strncmp(p, "-macosx", 7)) {
            one_text(&text, "-macos");
            p += 6;
        } else if (dashes != 2 || !((*p >= '0' && *p <= '9') || *p == '.')) {
            one_text(&text, "%c", *p);
        }
    }
    return text.items ? text.items : "";
}

/* A module for arm64e serves arm64 as well; the SDK of macOS has no other. */
static Found swift_module(OneCx *cx, const char *folder, StrView name, SwiftModule *out) {
    const char *file = one_printf(cx->scratch, "%.*s.swiftmodule", (int)name.len, name.ptr);
    const char *path = one_printf(cx->scratch, "%s/%s", folder, file);
    if ((!is_file(path) && !is_folder(path)) || !is_spelled(folder, file)) {
        const char *iface = one_printf(cx->scratch, "%.*s.swiftinterface", (int)name.len, name.ptr);
        const char *ipath = one_printf(cx->scratch, "%s/%s", folder, iface);
        if (!is_file(ipath) || !is_spelled(folder, iface)) return FOUND_NOT;
        *out = (SwiftModule){.found = true, .interface = ipath};
        return FOUND;
    }
    *out = (SwiftModule){.found = true};
    if (is_file(path)) return FOUND;
    const char *target = plain_target(cx);
    const char *names[] = {target, !strncmp(target, "arm64-", 6) ? one_printf(cx->scratch, "arm64e-%s", target + 6) : NULL};
    for (size_t i = 0; i < sizeof names / sizeof names[0]; i++) {
        if (!names[i]) continue;
        const char *interface = one_printf(cx->scratch, "%s/%s.swiftinterface", path, names[i]);
        const bool binary = is_file(one_printf(cx->scratch, "%s/%s.swiftmodule", path, names[i]));
        if (!binary && !is_file(interface)) continue;
        if (!binary) out->interface = interface;
        return FOUND;
    }
    *out = (SwiftModule){0};
    return FOUND_CANNOT_TELL;                                                /* for other targets, or named in another way */
}

/* Path to `<fw_dir>/<name>.framework/Modules/<name>.swiftmodule/<target>.swiftinterface`, or NULL. */
const char *dcl_framework_swiftinterface(OneCx *cx, const char *fw_dir, StrView name);
const char *dcl_framework_swiftinterface(OneCx *cx, const char *fw_dir, StrView name) {
    if (!fw_dir || !name.len) return NULL;
    if (cx->options->import_underlying_module && sv_eq_cstr(name, cx->options->module_name)) return NULL;
    const char *file = one_printf(cx->scratch, "%.*s.framework", (int)name.len, name.ptr);
    const char *modules = one_printf(cx->scratch, "%s/%s/Modules", fw_dir, file);
    if (!is_folder(modules) || !is_spelled(fw_dir, file)) return NULL;
    const char *sm_dir = one_printf(cx->scratch, "%s/%.*s.swiftmodule", modules, (int)name.len, name.ptr);
    if (!is_folder(sm_dir)) return NULL;
    const char *target = plain_target(cx);
    const char *names[] = {target, !strncmp(target, "arm64-", 6) ? one_printf(cx->scratch, "arm64e-%s", target + 6) : NULL};
    for (size_t i = 0; i < sizeof names / sizeof names[0]; i++) {
        if (!names[i]) continue;
        const char *iface = one_printf(cx->scratch, "%s/%s.swiftinterface", sm_dir, names[i]);
        if (is_file(iface)) return iface;
    }
    return NULL;
}

static StrView without_end(StrView s, const char *end) {
    const uint32_t n = (uint32_t)strlen(end);
    return s.len > n && !memcmp(s.ptr + s.len - n, end, n) ? sv_make(s.ptr, s.len - n) : s;
}

/* `XPrivate` and `X_Private` may stand beside X in the map of X.framework. */
static Found framework(OneCx *cx, const char *folder, StrView name, SwiftModule *out) {
    const StrView parts[] = {name, without_end(name, "_Private"), without_end(name, "Private")};
    for (size_t i = 0; i < sizeof parts / sizeof parts[0]; i++) {
        if (i && parts[i].len == name.len) continue;
        const char *file = one_printf(cx->scratch, "%.*s.framework", (int)parts[i].len, parts[i].ptr);
        const char *modules = one_printf(cx->scratch, "%s/%s/Modules", folder, file);
        if (!is_folder(modules) || !is_spelled(folder, file)) continue;
        const Found swift = swift_module(cx, modules, name, out);
        if (swift == FOUND) return FOUND;
        const Found c = in_dir_maps(cx, modules, name);
        if (c == FOUND || (c == FOUND_REFUSED && !swift)) return c;
        if (!i) return FOUND_CANNOT_TELL;                                    /* the framework is there, a module is not */
    }
    return FOUND_NOT;
}

/* The same for a C module only. `tbd` gets the file that says the version of the library of a framework. */
static Found c_framework(OneCx *cx, const char *folder, StrView top, StrView path, const char **tbd) {
    const StrView parts[] = {top, without_end(top, "_Private"), without_end(top, "Private")};
    for (size_t i = 0; i < sizeof parts / sizeof parts[0]; i++) {
        if (i && parts[i].len == top.len) continue;
        const char *file = one_printf(cx->scratch, "%.*s.framework", (int)parts[i].len, parts[i].ptr);
        const char *modules = one_printf(cx->scratch, "%s/%s/Modules", folder, file);
        if (!is_folder(modules) || !is_spelled(folder, file)) continue;
        *tbd = one_printf(cx->scratch, "%s/%s/%.*s.tbd", folder, file, (int)parts[i].len, parts[i].ptr);
        const Found found = in_dir_maps(cx, modules, path);
        if (found != FOUND_NOT) return found;
    }
    return FOUND_NOT;
}

/* ---- Versions ---- */

typedef struct Version {
    uint32_t parts[8], count;
} Version;

/* `6.4.4`, at most `limit` parts of it. */
static bool read_version(const char *text, uint32_t limit, Version *v) {
    *v = (Version){0};
    while (*text >= '0' && *text <= '9') {
        char *end = NULL;
        const unsigned long part = strtoul(text, &end, 10);
        if (part > UINT32_MAX) return false;
        if (v->count < limit) v->parts[v->count++] = (uint32_t)part;
        if (*end != '.') return true;
        text = end + 1;
    }
    return false;
}

/* The version behind `mark` in the head of a file, which ends where a line begins with one of `ends`. False: the file cannot
 * be read, or the version is none. `*found` is false if the mark is not there. */
static bool version_after(OneCx *cx, const char *path, const char *mark, const char *const ends[4], bool *found, Version *v) {
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    OneText line = {.arena = cx->scratch};
    char part[4096];
    bool sure = true, more = true;
    *found = false;
    for (uint32_t lines = 0; more && fgets(part, sizeof part, f);) {
        one_text(&line, "%s", part);
        if (line.items[line.count - 1] != '\n') continue;
        const char *at = strstr(line.items, mark);
        if (at) {
            at += strlen(mark);
            *found = true;
            sure = read_version(at + strspn(at, " "), 8, v);
            break;
        }
        for (uint32_t i = 0; lines && i < 4 && ends[i]; i++) more &= strncmp(line.items, ends[i], strlen(ends[i])) != 0;
        lines++;
        line = (OneText){.arena = cx->scratch};
    }
    fclose(f);
    return sure;
}

static bool is_new_enough(const Version *have, const char *wanted, bool *out) {
    Version want;                                                            /* the fifth part of it on is ignored */
    if (!read_version(wanted, 4, &want)) return false;
    *out = true;
    for (uint32_t i = 0; i < 8; i++) {
        if (have->parts[i] == want.parts[i]) continue;
        *out = have->parts[i] > want.parts[i];
        break;
    }
    return true;
}

/* ---- dcl_can_import ---- */

static const char *toolchain_platform(const OneOptions *o) {
    const SdkPlatform *p = sdk_platform_from_system(sdk_target_system(o->target));
    return p ? p->folder : NULL;
}

/* The Xcode toolchain sitting beside the SDK's `/Platforms/` folder, or NULL if the SDK stands alone. */
static const char *toolchain_root(OneCx *cx) {
    const char *sdk = cx->options->sdk_path;
    const char *at = sdk ? strstr(sdk, "/Platforms/") : NULL;
    if (!at || !toolchain_platform(cx->options)) return NULL;
    const char *tc = one_printf(cx->scratch, "%.*s/Toolchains/XcodeDefault.xctoolchain", (int)(at - sdk), sdk);
    return is_folder(one_printf(cx->scratch, "%s/usr/lib/swift", tc)) ? tc : NULL;
}

static Found in_toolchain_c(OneCx *cx, const char *tc, StrView path) {
    Found found = in_headers(cx, one_printf(cx->scratch, "%s/usr/lib/swift/clang/include", tc), path);
    if (!found) found = in_headers(cx, one_printf(cx->scratch, "%s/usr/include", tc), path);
    if (!found) found = in_headers(cx, one_printf(cx->scratch, "%s/usr/lib/swift", tc), path);
    return found;
}

/* The place of a C module: the folders of the options, then the SDK and toolchain. */
static Found c_module(OneCx *cx, StrView top, StrView path, const char **tbd) {
    static const char *const frameworks[] = {"System/Library/Frameworks", "System/Library/SubFrameworks", "Library/Frameworks"};
    const OneOptions *o = cx->options;
    Found found = FOUND_NOT;
    for (uint32_t i = 0; !found && i < o->framework_dir_count; i++) found = c_framework(cx, o->framework_dirs[i], top, path, tbd);
    for (size_t i = 0; !found && o->sdk_path && i < sizeof frameworks / sizeof frameworks[0]; i++) {
        found = c_framework(cx, one_printf(cx->scratch, "%s/%s", o->sdk_path, frameworks[i]), top, path, tbd);
    }
    if (found) return found;
    *tbd = NULL;
    for (uint32_t i = 0; !found && i < o->module_map_count; i++) {
        const char *slash = strrchr(o->module_maps[i], '/');
        const char *folder = slash ? one_printf(cx->scratch, "%.*s", (int)(slash - o->module_maps[i]), o->module_maps[i]) : ".";
        found = in_map(cx, folder, o->module_maps[i], path, 0);
    }
    for (uint32_t i = 0; !found && i < o->include_dir_count; i++) found = in_headers(cx, o->include_dirs[i], path);
    if (!found && o->sdk_path) found = in_headers(cx, one_printf(cx->scratch, "%s/usr/include", o->sdk_path), path);
    if (!found && o->sdk_path) found = in_headers(cx, one_printf(cx->scratch, "%s/usr/lib/swift", o->sdk_path), path);
    if (!found) {
        const char *tc = toolchain_root(cx);
        if (tc) found = in_toolchain_c(cx, tc, path);
    }
    return found;
}

static Found in_build(OneCx *cx, StrView name, SwiftModule *out) {
    const OneOptions *o = cx->options;
    Found found = FOUND_NOT;
    for (uint32_t i = 0; i < o->module_image_count; i++) {
        const char *slash = strrchr(o->module_images[i], '/'), *file = slash ? slash + 1 : o->module_images[i];
        const char *dot = strrchr(file, '.');
        if (sv_eq(name, sv_make(file, (uint32_t)(dot ? (size_t)(dot - file) : strlen(file))))) {
            out->found = true;
            return FOUND;
        }
    }
    for (uint32_t i = 0; !found && i < o->include_dir_count; i++) found = swift_module(cx, o->include_dirs[i], name, out);
    for (uint32_t i = 0; !found && i < o->framework_dir_count; i++) {
        found = swift_module(cx, o->framework_dirs[i], name, out);
        if (!found) found = framework(cx, o->framework_dirs[i], name, out);
    }
    for (uint32_t i = 0; !found && i < o->module_map_count; i++) {
        const char *slash = strrchr(o->module_maps[i], '/');
        const char *folder = slash ? one_printf(cx->scratch, "%.*s", (int)(slash - o->module_maps[i]), o->module_maps[i]) : ".";
        found = in_map(cx, folder, o->module_maps[i], name, 0);
    }
    for (uint32_t i = 0; !found && i < o->include_dir_count; i++) found = in_headers(cx, o->include_dirs[i], name);
    return found;
}

static Found in_sdk(OneCx *cx, StrView name, SwiftModule *out) {
    static const char *const frameworks[] = {"System/Library/Frameworks", "System/Library/SubFrameworks", "Library/Frameworks"};
    const char *sdk = cx->options->sdk_path;
    const char *swift_dir = sdk ? one_printf(cx->scratch, "%s/usr/lib/swift", sdk) : NULL;
    if (!swift_dir || !is_folder(swift_dir)) return FOUND_CANNOT_TELL;
    Found found = swift_module(cx, swift_dir, name, out);
    for (size_t i = 0; !found && i < sizeof frameworks / sizeof frameworks[0]; i++) {
        found = framework(cx, one_printf(cx->scratch, "%s/%s", sdk, frameworks[i]), name, out);
    }
    if (!found) found = in_headers(cx, one_printf(cx->scratch, "%s/usr/include", sdk), name);
    return found ? found : in_headers(cx, swift_dir, name);
}

static Found in_toolchain(OneCx *cx, const char *tc, StrView name, SwiftModule *out) {
    const char *plat = toolchain_platform(cx->options);
    Found found = plat ? swift_module(cx, one_printf(cx->scratch, "%s/usr/lib/swift/%s", tc, plat), name, out) : FOUND_NOT;
    return found ? found : in_toolchain_c(cx, tc, name);
}

static Found in_sdk_image(OneCx *cx, StrView name, SwiftModule *out, bool *from_image) {
    const SdkImage *sdk = dcl_peek_sdk_image(cx);
    if (!sdk) return FOUND_CANNOT_TELL;
    if (from_image) *from_image = true;
    const SdkModuleId id = sdk_find_module(sdk, name);
    if (!id) return FOUND_NOT;
    SdkModule m;
    if (!sdk_module(sdk, id, &m)) return FOUND_CANNOT_TELL;
    if ((m.flags & SDK_MOD_BESIDE) && !dcl_mod_named(cx, name, false)) return FOUND_NOT;
    if (m.flags & SDK_MOD_SWIFT) out->found = true;
    return FOUND;
}

/* The compiler brings modules of its own along, in a folder that the options do not name. */
static bool may_be_of_the_compiler(StrView name, bool from_image) {
    static const char *const names[] = {"Cxx", "CxxStdlib", "SwiftBridging", "Playgrounds", "LiveExecutionResultsLogger", "SwiftShims",
                                        "SwiftOverlayShims", "ptrauth", "ptrcheck", "opencl_c", "feature_availability",
                                        "availability_domain", "lifetimebound"};
    if (!name.len || (!from_image && name.ptr[0] == '_')) return true;
    for (size_t i = 0; i < sizeof names / sizeof names[0]; i++) {
        if (sv_eq_cstr(name, names[i])) return true;
    }
    return false;
}

/* A version is that of the Swift module, and only without one that of the library behind a C module. `underlying` asks for the
 * latter alone, and so does the path of a submodule. What states no version is new enough. */
static bool can_import(OneCx *cx, StrView path, const char *version, bool underlying, bool *out) {
    const char *dot = path.len ? memchr(path.ptr, '.', path.len) : NULL;
    const StrView top = dot ? sv_make(path.ptr, (uint32_t)(dot - path.ptr)) : path;
    static const char *const interface_ends[4] = {"import ", "@"}, *const tbd_ends[4] = {"---", "exports:", "reexports:", "undefineds:"};
    SwiftModule swift = {0};
    bool from_image = false;
    *out = false;
    if (sv_eq_cstr(top, cx->options->module_name)) {
        *out = !dot;
        return true;
    }
    const char *tc = NULL;
    Found found = in_build(cx, top, &swift);
    if (!found || (found == FOUND && version && !underlying && !dot && !swift.found)) {
        SwiftModule more = {0};
        Found sf = in_sdk(cx, top, &more);
        if (sf == FOUND_CANNOT_TELL) sf = in_sdk_image(cx, top, &more, &from_image);
        if (!found || (sf == FOUND && more.found)) { found = sf; swift = more; }
    }
    if ((!found || (found == FOUND && version && !underlying && !dot && !swift.found)) && (tc = toolchain_root(cx))) {
        SwiftModule more = {0};
        Found tf = in_toolchain(cx, tc, top, &more);
        if (!found || (tf == FOUND && more.found)) { found = tf; swift = more; }
    }
    if (found == FOUND_REFUSED) return true;
    if (found == FOUND_NOT) return tc != NULL || !may_be_of_the_compiler(top, from_image);
    if (found == FOUND_CANNOT_TELL) return false;
    if (!dot && !version) return *out = true;
    Version have = {0};
    bool stated = false;
    if (swift.found && !dot && !underlying) {
        if (!swift.interface || !version_after(cx, swift.interface, " -user-module-version ", interface_ends, &stated, &have) ||
            !stated || !is_new_enough(&have, version, out)) return false;
        /* What every file imports is loaded, and then new enough for all versions, or not: that depends on earlier checks. */
        return *out || (top.ptr[0] != '_' && !sv_eq_cstr(top, "Swift"));
    }
    const char *tbd = NULL;
    found = c_module(cx, top, path, &tbd);
    /* Without a C module the answer depends on what the stock compiler was asked before. */
    if (found != FOUND) return !from_image && found != FOUND_CANNOT_TELL && !underlying;
    if (!version || !tbd || !is_file(tbd)) return *out = true;
    if (!version_after(cx, tbd, "current-version:", tbd_ends, &stated, &have)) return false;
    if (!stated) have = (Version){.parts = {1}, .count = 1};                 /* what the linker takes */
    return is_new_enough(&have, version, out);
}

/* Many files of a module ask for the same few modules, and one that is missing takes a look at every map of the SDK. */
bool dcl_can_import(OneCx *cx, StrView path, const char *version, bool underlying, bool *out) {
    DclTable *t = dcl_table(cx);
    for (uint32_t i = 0; t && i < t->imports.count; i++) {
        const DclCanImport *a = &t->imports.items[i];
        if (!sv_eq(a->path, path) || a->underlying != underlying || !version != !a->version || (version && strcmp(version, a->version))) continue;
        *out = a->yes;
        return a->known;
    }
    const bool known = can_import(cx, path, version, underlying, out);
    if (t) {
        *ONE_PUSH(t->arena, &t->imports) = (DclCanImport){
            .path = sv_from_cstr(one_printf(t->arena, "%.*s", (int)path.len, path.ptr)),
            .version = version ? one_printf(t->arena, "%s", version) : NULL, .underlying = underlying, .known = known, .yes = *out};
    }
    return known;
}
