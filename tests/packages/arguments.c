/* Give the adapter a single, fully expanded job. Only a query or a known
 * object-only link may go back to the stock driver. In particular, do not
 * give it the original response files to expand a second time. */
#include "driver_args.h"
#include "driver_options.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void refuse(const char *why) {
    fprintf(stderr, "refused: %s\n", why);
    exit(1);
}

static void recursive(void *context, const char *text) {
    (void)context;
    refuse(text);
}

static bool is(const char *arg, const char *name) { return !strcmp(arg, name); }

static bool ends(const char *arg, const char *suffix) {
    size_t n = strlen(arg), s = strlen(suffix);
    return n > s && is(arg + n - s, suffix);
}

static void pair(const char *key, const char *value) {
    if (printf("%s%c%s%c", key, 0, value, 0) < 0) refuse("cannot record argument");
}

static void input(const char *key, const char *path) {
    if (!*path || *path == '@' || *path == '-' || *path == '#' || strpbrk(path, "\t\r\n"))
        refuse("unsupported input path");
    pair(key, path);
}

static void sources(const char *path) {
    StrList files = {0};
    char error[1024] = {0};
    if (!driver_read_list(path, &files, error, sizeof(error))) refuse(error);
    if (!files.count) refuse("empty source list");
    for (size_t i = 0; i < files.count; ++i) {
        if (!ends(files.items[i], ".swift")) refuse("non-Swift input in source list");
        input("source", files.items[i]);
    }
    sl_free(&files);
}

static bool safe_linker_symbol(const char *value) {
    return *value && *value != '-' && *value != '@' && !strchr(value, '/') &&
           !strpbrk(value, "\t\r\n") && !ends(value, ".swift") && !ends(value, ".o");
}

static bool link_option(const OptionWord *word) {
    const char *name = word->row->name;
    if (is(name, "-l") || is(name, "-framework")) return word->value && safe_linker_symbol(word->value);
    static const char *const allowed[] = {
        "-o", "-target", "-module-name", "-plugin-path", "-sdk", "-I", "-L", "-F",
        "-g", "-emit-library", "-emit-executable", "-Xlinker",
        "-runtime-compatibility-version", "-enable-experimental-feature", "-enable-testing", "-strict-memory-safety"
    };
    for (size_t i = 0; i < sizeof(allowed) / sizeof(*allowed); ++i)
        if (is(name, allowed[i])) return true;
    return false;
}

static bool runtime_path(const char *value) {
    return !strncmp(value, "@loader_path/", 13) || is(value, "@loader_path") ||
           !strncmp(value, "@executable_path/", 17) || is(value, "@executable_path") ||
           !strncmp(value, "@rpath/", 7);
}

static void job(StrList *args) {
    char **v = args->items;
    if (args->count == 2 && (is(v[1], "-h") || is(v[1], "-version") || is(v[1], "--version"))) {
        pair("arg", v[1]);
        pair("job", "question");
        return;
    }
    if (args->count >= 2 && is(v[1], "-print-target-info")) {
        pair("arg", v[1]);
        for (size_t i = 2; i < args->count; i += 2) {
            if (i + 1 == args->count || !(is(v[i], "-target") || is(v[i], "-sdk")) ||
                v[i + 1][0] == '-' || v[i + 1][0] == '@' || ends(v[i + 1], ".swift"))
                refuse("unexpected target query argument");
            pair("arg", v[i]);
            pair("arg", v[i + 1]);
        }
        pair("job", "question");
        return;
    }
    const bool frontend_job = args->count > 1 && is(v[1], "-frontend");
    bool compile = false, source = false, object = false, link = !frontend_job, link_only = false;
    bool module = false, module_path = false;
    for (size_t at = frontend_job ? 2 : 1; at < args->count;) {
        const size_t start = at;
        OptionWord w;
        OptionAnswer answer = option_next(v, args->count, &at, frontend_job ? OPTION_FRONTEND : OPTION_DRIVER, &w);
        if (answer == OPTION_INPUT) {
            if (ends(w.text, ".swift")) {
                input("source", w.text);
                source = true;
            } else if (ends(w.text, ".o")) {
                input("object", w.text);
                object = true;
            } else refuse("unrecognized input or unreadable response file");
            continue;
        }
        if (answer != OPTION_READ) refuse("unknown option or missing value");
        const char *name = w.row->name;
        const char *value = w.value;
        bool frontend = is(name, "-Xfrontend");
        if (w.row->id == OPTION_FILELIST) {
            sources(value);
            source = true;
            continue;
        }
        if (frontend && (!strncmp(value, "--", 2) || !strncmp(value, "-filelist", 9)))
            refuse("unsupported frontend argument");
        if (value && *value == '@') refuse("unresolved response file");
        if (is(name, "-Xlinker") || is(name, "-emit-library") || is(name, "-emit-executable") ||
            is(name, "-runtime-compatibility-version") || is(name, "-l"))
            link_only = true;
        if (is(name, "-runtime-compatibility-version")) {
            if (!*value || *value == '-' || *value == '@') refuse("invalid runtime compatibility version");
            for (const char *c = value; *c; ++c)
                if (!isalnum((unsigned char)*c) && *c != '.') refuse("invalid runtime compatibility version");
        }
        if (!link_option(&w) || (value && (ends(value, ".swift") ||
                                        (*value == '-' && !is(name, "-Xlinker"))))) link = false;
        if (w.row->id == OPTION_OBJECT) compile = true;
        if (w.row->id == OPTION_MODULE) module = true;
        if (w.row->id == OPTION_MODULE_PATH && *value) module_path = true;
        if (is(name, "-Xlinker")) {
            if (is(value, "-rpath") || is(value, "-add_ast_path")) {
                if (at + 1 >= args->count || !is(v[at], "-Xlinker")) refuse("missing linker operand");
                const char *path = v[at + 1];
                if (is(value, "-rpath") ? (*path != '/' && !runtime_path(path)) :
                                          (*path != '/' || !ends(path, ".swiftmodule")))
                    refuse("unsupported linker path");
                at += 2;
            } else if (is(value, "-alias")) {
                if (at + 3 >= args->count || !is(v[at], "-Xlinker") || !is(v[at + 2], "-Xlinker"))
                    refuse("missing linker alias operand");
                if (!safe_linker_symbol(v[at + 1]) || !safe_linker_symbol(v[at + 3]))
                    refuse("unsupported linker alias operand");
                at += 4;
            } else if (is(value, "-install_name")) {
                if (at + 1 >= args->count || !is(v[at], "-Xlinker"))
                    refuse("missing linker install name");
                const char *iname = v[at + 1];
                if (!*iname || *iname == '-' || (*iname == '@' && !runtime_path(iname)) ||
                    strpbrk(iname, "\t\r\n") || ends(iname, ".swift") || ends(iname, ".o"))
                    refuse("unsupported linker install name");
                at += 2;
            } else if (!is(value, "-bundle") && !is(value, "-no_warn_duplicate_libraries") &&
                       !is(value, "-dead_strip")) refuse("untracked linker option");
        }
        /* Translate options only at their boundaries, never their operands. */
        if (is(name, "-Xcc") && is(value, "-isysroot")) {
            if (at + 1 >= args->count || !is(v[at], "-Xcc")) refuse("missing C sysroot path");
            pair("sysroot", v[at + 1]);
            at += 2;
        } else if (w.row->id == OPTION_MODULE_PATH) {
            if (!*value) refuse("empty module path");
            pair("-emit-module-path", value);
        } else if (w.row->id == OPTION_NAME) {
            pair("-module-name", value);
        } else if (is(name, "-output-file-map") || is(name, "-o") || is(name, "-I") || is(name, "-sdk") ||
                   is(name, "-L") || is(name, "-l") || is(name, "-j")) {
            pair(name, value);
        } else if (!is(name, "-incremental") && !is(name, "-enable-batch-mode") &&
                   !is(name, "-serialize-diagnostics") && !is(name, "-parseable-output") &&
                   !is(name, "-emit-dependencies") && !is(name, "-emit-module") &&
                   !is(name, "-index-store-path") && w.row->id != OPTION_OBJECT) {
            for (size_t i = start; i < at; ++i) pair("arg", v[i]);
        }
    }
    if (module && !module_path) refuse("module output path required");
    if (compile && source && !object && !link_only) pair("job", "compile");
    else if (link && object && !source && !compile) pair("job", "link");
    else refuse("expected an object compile or an object-only link");
}

int main(int argc, char **argv) {
    StrList args = {0}, files = {0};
    char error[1024] = {0};
    if (!driver_expand_args(argc, argv, &args, &files, recursive, NULL, error, sizeof(error)))
        refuse(error);
    job(&args);
    sl_free(&args);
    sl_free(&files);
    return fflush(stdout) != 0;
}
