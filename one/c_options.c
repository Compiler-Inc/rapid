/* c_options.c: see c_options.h. */
#include "c_options.h"

#include <string.h>

typedef enum Meaning {
    M_DIR, M_QUOTE_DIR, M_SYSTEM_DIR, M_FRAMEWORK, M_SYSTEM_FRAMEWORK, M_DEFINE, M_UNDEFINE, M_MODULE_MAP, M_OVERLAY, M_INCLUDE,
    M_NOTHING,                           /* and takes a value */
} Meaning;

/* Options with a value, which is joined to them or the next argument. */
static const struct { const char *name; Meaning meaning; bool joined, apart; } valued[] = {
    {"-isystem", M_SYSTEM_DIR, true, true}, {"-iquote", M_QUOTE_DIR, true, true}, {"-iframework", M_SYSTEM_FRAMEWORK, true, true},
    {"-ivfsoverlay", M_OVERLAY, true, true}, {"-include", M_INCLUDE, true, true}, {"-fmodule-map-file=", M_MODULE_MAP, true, false},
    {"-fmodule-map-file", M_MODULE_MAP, false, true},                      /* no spelling of clang's, but of our older driver */
    {"-I", M_DIR, true, true}, {"-F", M_FRAMEWORK, true, true}, {"-D", M_DEFINE, true, true}, {"-U", M_UNDEFINE, true, true},
    /* Where compiled modules are kept: we read the headers themselves. */
    {"-fmodules-cache-path=", M_NOTHING, true, false}, {"-fbuild-session-file=", M_NOTHING, true, false},
    {"-fbuild-session-timestamp=", M_NOTHING, true, false}, {"-fmodules-prune-interval=", M_NOTHING, true, false},
    {"-fmodules-prune-after=", M_NOTHING, true, false},
    /* What the file system says about the files of the SDK, kept in one file: we ask the file system. */
    {"-ivfsstatcache", M_NOTHING, true, true},
};

/* What cannot change a declaration. A name that ends in `*` stands for all that start with it. */
static const char *const without_effect[] = {
    /* on for the importer in any case */
    "-fmodules", "-fimplicit-modules", "-fimplicit-module-maps", "-fblocks", "-fobjc-arc", "-fobjc-weak", "-fPIC",
    "-fretain-comments-from-system-headers", "-std=gnu11",
    /* what warnings are shown, and how: the stock importer shows none of a header that it can read */
    "-W", "-W*", "-w", "-fcolor-diagnostics", "-fno-color-diagnostics", "-fdiagnostics-*", "-fno-diagnostics-*", "-fansi-escape-codes",
    "-fmessage-length=*", "-fmacro-backtrace-limit=*",
    /* how code is written; the importer writes none */
    "-g", "-g0", "-g1", "-g2", "-g3", "-gdwarf-*", "-gline-tables-only", "-gmodules", "-fno-omit-frame-pointer",
    "-fomit-frame-pointer", "-fvisibility=*", "-fvisibility-inlines-hidden", "-fstack-protector*", "-fno-stack-protector",
    "-fno-common", "-fcommon", "-fstrict-aliasing", "-fno-strict-aliasing", "-fexceptions", "-fobjc-exceptions",
    "-ffunction-sections", "-fdata-sections", "-fno-autolink",
    /* whether compiled modules are still good */
    "-fmodules-validate-*", "-fno-modules-validate-*", "-fvalidate-ast-input-files-content",
    "-fmodules-disable-diagnostic-validation",
};

static bool has_no_effect(const char *arg) {
    for (size_t i = 0; i < sizeof without_effect / sizeof without_effect[0]; i++) {
        const char *name = without_effect[i];
        const size_t n = strlen(name);
        if (name[n - 1] == '*' ? !strncmp(arg, name, n - 1) : !strcmp(arg, name)) return true;
    }
    return false;
}

static bool ends_with(const char *text, const char *end) {
    const size_t n = strlen(text), m = strlen(end);
    return n >= m && !strcmp(text + n - m, end);
}

static void later(Arena *arena, CoOptions *out, const char *what, const char *value) {
    if (!out->not_yet) out->not_yet = one_printf(arena, "%s %s", what, value);
}

static void add_dir(Arena *arena, CoOptions *out, const char *path, CoGroup group, bool framework) {
    *ONE_PUSH(arena, &out->dirs) = (CoDir){path, group, framework, !framework && ends_with(path, ".hmap")};
}

static void take(Arena *arena, CoOptions *out, Meaning meaning, const char *value) {
    switch (meaning) {
        case M_DIR: add_dir(arena, out, value, CO_USER, false); break;
        case M_QUOTE_DIR: add_dir(arena, out, value, CO_QUOTE, false); break;
        case M_SYSTEM_DIR: add_dir(arena, out, value, CO_SYSTEM, false); break;
        case M_FRAMEWORK: add_dir(arena, out, value, CO_USER, true); break;
        case M_SYSTEM_FRAMEWORK: add_dir(arena, out, value, CO_SYSTEM, true); break;
        case M_DEFINE:
            *ONE_PUSH(arena, &out->macros) = (CoMacro){strchr(value, '=') ? value : one_printf(arena, "%s=1", value), false};
            break;
        case M_UNDEFINE:
            *ONE_PUSH(arena, &out->macros) = (CoMacro){value, true};
            later(arena, out, "-U", value);
            break;
        case M_MODULE_MAP: *ONE_PUSH(arena, &out->module_maps) = value; break;
        case M_OVERLAY:
            *ONE_PUSH(arena, &out->overlays) = value;
            break;
        case M_INCLUDE: *ONE_PUSH(arena, &out->includes) = value; break;
        case M_NOTHING: break;
    }
}

bool co_read(Arena *arena, const char *const *args, uint32_t count, CoOptions *out, const char **why) {
    *out = (CoOptions){0};
    for (uint32_t i = 0; i < count; i++) {
        const char *arg = args[i], *value = NULL;
        size_t at = 0;
        for (; at < sizeof valued / sizeof valued[0]; at++) {
            const size_t n = strlen(valued[at].name);
            if (strncmp(arg, valued[at].name, n) != 0) continue;
            if (arg[n] && valued[at].joined) { value = arg + n; break; }
            if (!arg[n] && valued[at].apart) {
                if (i + 1 == count) { *why = one_printf(arena, "missing argument to the C option '%s'", arg); return false; }
                value = args[++i];
                break;
            }
        }
        if (value) {
            if (!*value) { *why = one_printf(arena, "missing argument to the C option '%s'", arg); return false; }
            take(arena, out, valued[at].meaning, value);
        } else if (!has_no_effect(arg)) {
            *why = one_printf(arena, "unsupported C option '%s'", arg);
            return false;
        }
    }
    return true;
}
