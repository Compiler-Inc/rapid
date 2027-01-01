/* ld_options.c: reads the command line of the linker. See ld_options.h and ld_options.def. */
#include "ld_options.h"

#include <errno.h>
#include <mach-o/loader.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef enum { DO, NONE, REFUSE } Effect;

typedef enum {
    OPT_NOTHING, OPT_OUTPUT, OPT_EXECUTE, OPT_DYLIB, OPT_ARCH, OPT_PLATFORM_VERSION, OPT_MACOS_MIN,
    OPT_IOS_MIN, OPT_IOS_SIMULATOR_MIN, OPT_SDK_VERSION, OPT_ENTRY, OPT_STACK_SIZE, OPT_INSTALL_NAME, OPT_FINAL_OUTPUT,
    OPT_CURRENT_VERSION, OPT_COMPATIBILITY_VERSION, OPT_RPATH, OPT_ALLOWABLE_CLIENT, OPT_HEADERPAD, OPT_HEADERPAD_MAX,
    OPT_APPLICATION_EXTENSION, OPT_NO_APPLICATION_EXTENSION, OPT_NO_UNWIND,
    OPT_CONTENT_UUID, OPT_NO_UUID, OPT_ENTITLEMENTS, OPT_IDENTIFIER,
    OPT_SIGN_PAGE, OPT_LIBRARY, OPT_WEAK_LIBRARY_NAME, OPT_NEEDED_LIBRARY_NAME, OPT_REEXPORT_LIBRARY_NAME,
    OPT_UPWARD_LIBRARY_NAME, OPT_HIDDEN_LIBRARY_NAME, OPT_FORCE_LIBRARY_NAME, OPT_WEAK_LIBRARY,
    OPT_NEEDED_LIBRARY, OPT_REEXPORT_LIBRARY, OPT_UPWARD_LIBRARY, OPT_LOAD_HIDDEN, OPT_FORCE_LOAD,
    OPT_LIBRARY_FILE, OPT_FRAMEWORK, OPT_WEAK_FRAMEWORK, OPT_NEEDED_FRAMEWORK, OPT_REEXPORT_FRAMEWORK,
    OPT_UPWARD_FRAMEWORK, OPT_HIDDEN_FRAMEWORK, OPT_FILELIST, OPT_OBJC_LOAD, OPT_ALL_LOAD, OPT_LIBRARY_DIR,
    OPT_FRAMEWORK_DIR, OPT_NO_STANDARD_DIRS, OPT_SYSLIBROOT, OPT_SEARCH_PATHS_FIRST, OPT_SEARCH_DYLIBS_FIRST,
    OPT_DEAD_STRIP_DYLIBS, OPT_NO_IMPLICIT_DYLIBS, OPT_REQUIRED, OPT_DEAD_STRIP, OPT_EXPORT_DYNAMIC,
    OPT_EXPORTED_SYMBOL, OPT_EXPORTED_LIST, OPT_UNEXPORTED_SYMBOL, OPT_UNEXPORTED_LIST, OPT_NO_EXPORTS,
    OPT_UNDEFINED, OPT_NO_LOCALS, OPT_NO_DEBUG, OPT_NO_SYMBOLS, OPT_OSO_PREFIX, OPT_REPRODUCIBLE,
    OPT_OBJC_ABI, OPT_NO_WARNINGS,
    OPT_FATAL_WARNINGS, OPT_NO_ALIGN_WARNING, OPT_MAP, OPT_VERSION, OPT_PLATFORM,
    OPT_MINIMUM_OS, OPT_SYMMAP, OPT_OBJECT_CACHE, OPT_THREADS, OPT_STATS
} OptionId;

typedef struct {
    const char *text;
    unsigned char words;
    bool prefix;
    Effect effect;
    OptionId id;
    const char *reason;
} Option;

static const Option options_table[] = {
#define LD_OPTION(text, words, effect, id, reason) {text, words, false, effect, OPT_##id, reason},
#define LD_PREFIX(text, effect, id, reason) {text, 1, true, effect, OPT_##id, reason},
#include "ld_options.def"
#undef LD_OPTION
#undef LD_PREFIX
};
enum { OPTION_COUNT = sizeof(options_table) / sizeof(options_table[0]) };

/* Only platforms whose images this linker lays out as the platform linker does. */
static const LdPlatform platforms[] = {
    {"macos", PLATFORM_MACOS, "arm64-macos", "macos", NULL, "15.0"},
    {"ios-simulator", PLATFORM_IOSSIMULATOR, "arm64-ios-simulator", "ios", "simulator", "26.0"},
    {"ios", PLATFORM_IOS, "arm64-ios", "ios", NULL, "26.0"},
    {"tvos-simulator", PLATFORM_TVOSSIMULATOR, "arm64-tvos-simulator", "tvos", "simulator", "26.0"},
    {"tvos", PLATFORM_TVOS, "arm64-tvos", "tvos", NULL, "26.0"},
};

const LdPlatform *ld_platform(const char *name) {
    char *end;
    unsigned long number = strtoul(name, &end, 10);
    for (size_t i = 0; i < sizeof(platforms) / sizeof(platforms[0]); ++i)
        if (!strcmp(platforms[i].name, name) || (*name && !*end && platforms[i].number == number)) return &platforms[i];
    if (!strcmp(name, "iossimulator")) return &platforms[1];
    if (!strcmp(name, "iphoneos")) return &platforms[2];
    return NULL;
}

static void *need(void *memory) {
    if (memory) return memory;
    fputs("rapid-ld: out of memory\n", stderr);
    exit(LD_EXIT_USAGE);
}

#define PUSH(list, ...) do { \
        if ((list)->count == (list)->capacity) { \
            (list)->capacity = (list)->capacity ? (list)->capacity * 2 : 16; \
            (list)->data = need(realloc((void *)(list)->data, (list)->capacity * sizeof(*(list)->data))); \
        } \
        (list)->data[(list)->count++] = __VA_ARGS__; \
    } while (0)

void ld_add_string(LdStrings *list, const char *text) { PUSH(list, text); }

static size_t warning_count;

void ld_warn(const LdOptions *options, const char *format, ...) {
    if (options->no_warnings) return;
    ++warning_count;
    va_list args;
    va_start(args, format);
    fputs("rapid-ld: warning: ", stderr);
    vfprintf(stderr, format, args);
    fputc('\n', stderr);
    va_end(args);
}

size_t ld_warnings(void) { return warning_count; }

bool ld_version(const char *text, uint32_t *version) {
    static const unsigned long limit[] = {0xffff, 0xff, 0xff};
    uint32_t packed = 0;
    for (int part = 0; part < 3; ++part) {
        if (*text < '0' || *text > '9') return false;
        char *end;
        unsigned long value = strtoul(text, &end, 10);
        if (value > limit[part]) return false;
        packed |= (uint32_t)value << (16 - 8 * part);
        text = end;
        if (!*text) {
            *version = packed;
            return true;
        }
        if (*text++ != '.') return false;
    }
    return false;
}

/* ---- files that hold arguments, paths or names ---- */

/* The text stays: what is read from it points into it. */
static char *read_text(const char *path) {
    FILE *file = fopen(path, "rb");
    if (!file) return NULL;
    size_t size = 0, capacity = 4096;
    char *text = need(malloc(capacity));
    for (size_t got; (got = fread(text + size, 1, capacity - size - 1, file)) > 0;) {
        size += got;
        if (capacity - size < 2) text = need(realloc(text, capacity *= 2));
    }
    bool failed = ferror(file) != 0;
    fclose(file);
    if (failed) {
        free(text);
        return NULL;
    }
    text[size] = 0;
    return text;
}

static char *next_line(char **text) {
    char *line = *text;
    if (!*line) return NULL;
    size_t length = strcspn(line, "\n");
    *text = line + length + (line[length] == '\n');
    line[length] = 0;
    if (length && line[length - 1] == '\r') line[length - 1] = 0;
    return line;
}

/* file[,directory]: one path in each line, taken as it stands; with a directory they are relative to it. */
static int read_filelist(LdOptions *o, char *argument) {
    char *directory = strrchr(argument, ',');
    char *text = read_text(argument);
    if (text) directory = NULL; /* the comma belongs to the name of the file */
    else if (directory) {
        *directory++ = 0;
        text = read_text(argument);
    }
    if (!text) {
        fprintf(stderr, "rapid-ld: cannot read file list %s: %s\n", argument, strerror(errno));
        return LD_EXIT_USAGE;
    }
    ld_add_string(&o->filelists, argument);
    for (char *line; (line = next_line(&text));) {
        if (!*line) continue;
        if (directory && *directory) {
            size_t size = strlen(directory) + strlen(line) + 2;
            char *path = need(malloc(size));
            snprintf(path, size, "%s/%s", directory, line);
            line = path;
        }
        PUSH(&o->inputs, (LdInput){LD_IN_FILE, 0, line});
    }
    return 0;
}

struct LdPatterns {
    LdStrings exact, wild; /* exact ones sorted before the first question */
    bool sorted;
};

static void add_pattern(LdPatterns **patterns, const char *text) {
    if (!*patterns) *patterns = need(calloc(1, sizeof(**patterns)));
    ld_add_string(strpbrk(text, "*?[") ? &(*patterns)->wild : &(*patterns)->exact, text);
    (*patterns)->sorted = false;
}

/* One name in each line; # starts a comment and blanks around a name do not count. */
static int read_patterns(LdPatterns **patterns, const char *path) {
    char *text = read_text(path);
    if (!text) {
        fprintf(stderr, "rapid-ld: cannot read symbol list %s: %s\n", path, strerror(errno));
        return LD_EXIT_USAGE;
    }
    if (!*patterns) *patterns = need(calloc(1, sizeof(**patterns)));
    for (char *line; (line = next_line(&text));) {
        line[strcspn(line, "#")] = 0;
        line += strspn(line, " \t");
        size_t length = strlen(line);
        while (length && strchr(" \t", line[length - 1])) line[--length] = 0;
        if (length) add_pattern(patterns, line);
    }
    return 0;
}

static int by_text(const void *a, const void *b) {
    return strcmp(*(const char *const *)a, *(const char *const *)b);
}

static bool one_of(const char **pattern, char c) {
    const char *p = *pattern + 1; /* behind [ */
    bool found = false;
    for (; *p && *p != ']'; ++p) {
        if (p[1] == '-' && p[2] && p[2] != ']') {
            found |= *p <= c && c <= p[2];
            p += 2;
        } else found |= *p == c;
    }
    *pattern = *p ? p + 1 : p;
    return found;
}

/* Goes back to the last * only, which is enough and keeps the time to pattern times name. */
static bool wild_match(const char *pattern, const char *name) {
    const char *star = NULL, *mark = NULL;
    while (*name) {
        const char *next = pattern;
        if (*pattern == '*') {
            star = ++pattern;
            mark = name;
            continue;
        }
        bool fits = *pattern == '?' ? (++next, true) : *pattern == '[' ? one_of(&next, *name)
                                                                       : *pattern && *next++ == *name;
        if (fits) {
            pattern = next;
            ++name;
        } else if (star) {
            pattern = star;
            name = ++mark;
        } else return false;
    }
    while (*pattern == '*') ++pattern;
    return !*pattern;
}

bool ld_patterns_match(const LdPatterns *patterns, const char *name) {
    if (patterns->exact.count && !patterns->sorted) {
        qsort(patterns->exact.data, patterns->exact.count, sizeof(char *), by_text);
        ((LdPatterns *)patterns)->sorted = true;
    }
    if (patterns->exact.count &&
        bsearch(&name, patterns->exact.data, patterns->exact.count, sizeof(char *), by_text)) return true;
    for (size_t i = 0; i < patterns->wild.count; ++i)
        if (wild_match(patterns->wild.data[i], name)) return true;
    return false;
}

void ld_patterns_names(const LdPatterns *patterns, LdStrings *names) {
    for (size_t i = 0; i < patterns->exact.count; ++i) ld_add_string(names, patterns->exact.data[i]);
}

/* ---- the words ---- */

/* Words of a response file: blanks separate them, quotes and backslashes keep blanks. */
static void split_words(char *text, LdStrings *words) {
    for (;;) {
        text += strspn(text, " \t\r\n");
        if (!*text) return;
        char *word = text, *out = text, quote = 0;
        for (; *text && (quote || !strchr(" \t\r\n", *text)); ++text) {
            if (*text == '\\' && text[1] && quote != '\'') *out++ = *++text;
            else if (quote ? *text == quote : *text == '"' || *text == '\'') quote = quote ? 0 : *text;
            else *out++ = *text;
        }
        bool more = *text != 0;
        *out = 0;
        ld_add_string(words, word);
        if (!more) return;
        ++text;
    }
}

static int expand_words(LdStrings *words, const char *word, int depth) {
    if (word[0] != '@') {
        ld_add_string(words, word);
        return 0;
    }
    /* @rpath/... as an argument is a name and not a file. */
    char *text = read_text(word + 1);
    if (!text) {
        ld_add_string(words, word);
        return 0;
    }
    if (depth > 16) {
        fprintf(stderr, "rapid-ld: response files name each other: %s\n", word + 1);
        return LD_EXIT_USAGE;
    }
    LdStrings inner = {0};
    split_words(text, &inner);
    int status = 0;
    for (size_t i = 0; i < inner.count && !status; ++i) status = expand_words(words, inner.data[i], depth + 1);
    free((void *)inner.data);
    return status;
}

/* A whole word comes first, then the longest prefix. */
static const Option *find_option(const char *word) {
    const Option *found = NULL;
    size_t longest = 0;
    for (int i = 0; i < OPTION_COUNT; ++i) {
        const Option *option = &options_table[i];
        if (!option->prefix) {
            if (!strcmp(option->text, word)) return option;
            continue;
        }
        size_t length = strlen(option->text);
        if (length > longest && !strncmp(option->text, word, length) && word[length]) {
            found = option;
            longest = length;
        }
    }
    return found;
}

static int bad_value(const char *option, const char *value, const char *wanted) {
    fprintf(stderr, "rapid-ld: %s %s: %s\n", option, value, wanted);
    return LD_EXIT_USAGE;
}

static int unsupported(const char *option, const char *value, const char *reason) {
    fprintf(stderr, "UNSUPPORTED: %s%s%s: %s\n", option, value ? " " : "", value ? value : "", reason);
    return LD_EXIT_UNSUPPORTED;
}

static int read_version(const char *option, const char *text, uint32_t *version) {
    return ld_version(text, version) ? 0 : bad_value(option, text, "not a version of the form 1.2.3");
}

static int read_number(const char *option, const char *text, int base, uint64_t limit, uint64_t *number) {
    char *end;
    errno = 0;
    unsigned long long value = strtoull(text, &end, base);
    if (!*text || *text == '-' || *end || errno || value > limit)
        return bad_value(option, text, "not a number that fits here");
    *number = value;
    return 0;
}

static int set_platform(LdOptions *o, const char *option, const char *name) {
    o->platform = ld_platform(name);
    return o->platform ? 0 : unsupported(option, name, "images for this platform are not written yet");
}

static int add_input(LdOptions *o, LdInputForm form, unsigned use, const char *name) {
    PUSH(&o->inputs, (LdInput){form, use, name});
    return 0;
}

static int carry_out(LdOptions *o, OptionId id, const char *text, const char *const *arg) {
    uint64_t number = 0;
    int status = 0;
    switch (id) {
    case OPT_NOTHING: break;
    case OPT_OUTPUT: o->output = arg[0]; break;
    case OPT_EXECUTE: o->dylib = false; break;
    case OPT_DYLIB: o->dylib = true; break;
    case OPT_ARCH:
        return strcmp(arg[0], "arm64") ? unsupported(text, arg[0], "only arm64 is written") : 0;
    case OPT_PLATFORM_VERSION:
        if ((status = set_platform(o, text, arg[0])) || (status = read_version(text, arg[1], &o->minimum_os)))
            return status;
        return read_version(text, arg[2], &o->sdk_version);
    case OPT_PLATFORM: return set_platform(o, text, arg[0]);
    case OPT_MACOS_MIN: o->platform = ld_platform("macos"); return read_version(text, arg[0], &o->minimum_os);
    case OPT_IOS_MIN: o->platform = ld_platform("ios"); return read_version(text, arg[0], &o->minimum_os);
    case OPT_IOS_SIMULATOR_MIN:
        o->platform = ld_platform("ios-simulator");
        return read_version(text, arg[0], &o->minimum_os);
    case OPT_MINIMUM_OS: return read_version(text, arg[0], &o->minimum_os);
    case OPT_SDK_VERSION: return read_version(text, arg[0], &o->sdk_version);
    case OPT_ENTRY: o->entry = arg[0]; break;
    case OPT_STACK_SIZE:
        if ((status = read_number(text, arg[0], 16, UINT64_C(1) << 39, &number))) return status;
        if (number & 0x3fff) return bad_value(text, arg[0], "not a multiple of a page (0x4000)");
        o->stack_size = number;
        break;
    case OPT_INSTALL_NAME: o->install_name = arg[0]; break;
    case OPT_FINAL_OUTPUT: o->final_output = arg[0]; break;
    case OPT_CURRENT_VERSION: return read_version(text, arg[0], &o->current_version);
    case OPT_COMPATIBILITY_VERSION: return read_version(text, arg[0], &o->compatibility_version);
    case OPT_RPATH: ld_add_string(&o->rpaths, arg[0]); break;
    case OPT_ALLOWABLE_CLIENT: ld_add_string(&o->allowable_clients, arg[0]); break;
    case OPT_HEADERPAD:
        if ((status = read_number(text, arg[0], 16, 1u << 24, &number))) return status;
        o->header_pad = (uint32_t)number;
        break;
    case OPT_HEADERPAD_MAX: o->pad_install_names = true; break;
    case OPT_APPLICATION_EXTENSION: o->application_extension = true; break;
    case OPT_NO_APPLICATION_EXTENSION: o->application_extension = false; break;
    case OPT_NO_UNWIND: o->no_unwind = true; break;
    case OPT_CONTENT_UUID: o->content_uuid = true; o->no_uuid = false; break;
    case OPT_NO_UUID: o->no_uuid = true; o->content_uuid = false; break;
    case OPT_ENTITLEMENTS: o->entitlements = arg[0]; break;
    case OPT_IDENTIFIER: o->identifier = arg[0]; break;
    case OPT_SIGN_PAGE:
        if (strcmp(arg[0], "4096") && strcmp(arg[0], "16384")) return bad_value(text, arg[0], "must be 4096 or 16384");
        o->sign_page = arg[0][0] == '4' ? 4096 : 16384;
        break;
    case OPT_LIBRARY: return add_input(o, LD_IN_LIBRARY, 0, arg[0]);
    case OPT_WEAK_LIBRARY_NAME: return add_input(o, LD_IN_LIBRARY, LD_USE_WEAK, arg[0]);
    case OPT_NEEDED_LIBRARY_NAME: return add_input(o, LD_IN_LIBRARY, LD_USE_NEEDED, arg[0]);
    case OPT_REEXPORT_LIBRARY_NAME: return add_input(o, LD_IN_LIBRARY, LD_USE_REEXPORT, arg[0]);
    case OPT_UPWARD_LIBRARY_NAME: return add_input(o, LD_IN_LIBRARY, LD_USE_UPWARD, arg[0]);
    case OPT_HIDDEN_LIBRARY_NAME: return add_input(o, LD_IN_LIBRARY, LD_USE_HIDDEN, arg[0]);
    case OPT_FORCE_LIBRARY_NAME: return add_input(o, LD_IN_LIBRARY, LD_USE_FORCE, arg[0]);
    case OPT_LIBRARY_FILE: return add_input(o, LD_IN_FILE, 0, arg[0]);
    case OPT_WEAK_LIBRARY: return add_input(o, LD_IN_FILE, LD_USE_WEAK, arg[0]);
    case OPT_NEEDED_LIBRARY: return add_input(o, LD_IN_FILE, LD_USE_NEEDED, arg[0]);
    case OPT_REEXPORT_LIBRARY: return add_input(o, LD_IN_FILE, LD_USE_REEXPORT, arg[0]);
    case OPT_UPWARD_LIBRARY: return add_input(o, LD_IN_FILE, LD_USE_UPWARD, arg[0]);
    case OPT_LOAD_HIDDEN: return add_input(o, LD_IN_FILE, LD_USE_HIDDEN, arg[0]);
    case OPT_FORCE_LOAD: return add_input(o, LD_IN_FILE, LD_USE_FORCE, arg[0]);
    case OPT_FRAMEWORK: return add_input(o, LD_IN_FRAMEWORK, 0, arg[0]);
    case OPT_WEAK_FRAMEWORK: return add_input(o, LD_IN_FRAMEWORK, LD_USE_WEAK, arg[0]);
    case OPT_NEEDED_FRAMEWORK: return add_input(o, LD_IN_FRAMEWORK, LD_USE_NEEDED, arg[0]);
    case OPT_REEXPORT_FRAMEWORK: return add_input(o, LD_IN_FRAMEWORK, LD_USE_REEXPORT, arg[0]);
    case OPT_UPWARD_FRAMEWORK: return add_input(o, LD_IN_FRAMEWORK, LD_USE_UPWARD, arg[0]);
    case OPT_HIDDEN_FRAMEWORK: return add_input(o, LD_IN_FRAMEWORK, LD_USE_HIDDEN, arg[0]);
    case OPT_FILELIST: return read_filelist(o, need(strdup(arg[0])));
    case OPT_OBJC_LOAD: o->objc_load = true; break;
    case OPT_ALL_LOAD: o->all_load = true; break;
    case OPT_LIBRARY_DIR: ld_add_string(&o->library_dirs, arg[0]); break;
    case OPT_FRAMEWORK_DIR: ld_add_string(&o->framework_dirs, arg[0]); break;
    case OPT_NO_STANDARD_DIRS: o->no_standard_dirs = true; break;
    case OPT_SYSLIBROOT:
        if (o->syslibroot && strcmp(o->syslibroot, arg[0])) return unsupported(text, arg[0], "only one root is searched");
        o->syslibroot = arg[0];
        break;
    case OPT_SEARCH_PATHS_FIRST: o->dylibs_first = false; break;
    case OPT_SEARCH_DYLIBS_FIRST: o->dylibs_first = true; break;
    case OPT_DEAD_STRIP_DYLIBS: o->dead_strip_dylibs = true; break;
    case OPT_NO_IMPLICIT_DYLIBS: o->no_implicit_dylibs = true; break;
    case OPT_REQUIRED: ld_add_string(&o->required, arg[0]); break;
    case OPT_DEAD_STRIP: o->dead_strip = true; break;
    case OPT_EXPORT_DYNAMIC: o->export_dynamic = true; break;
    case OPT_EXPORTED_SYMBOL: add_pattern(&o->exported, arg[0]); break;
    case OPT_EXPORTED_LIST: return read_patterns(&o->exported, arg[0]);
    case OPT_UNEXPORTED_SYMBOL: add_pattern(&o->unexported, arg[0]); break;
    case OPT_UNEXPORTED_LIST: return read_patterns(&o->unexported, arg[0]);
    case OPT_NO_EXPORTS: o->no_exports = true; break;
    case OPT_UNDEFINED:
        return strcmp(arg[0], "error") ? unsupported(text, arg[0], "an undefined symbol is always an error") : 0;
    case OPT_NO_LOCALS: o->no_locals = true; break;
    case OPT_NO_DEBUG: o->no_debug = true; break;
    case OPT_NO_SYMBOLS: o->no_locals = o->no_debug = true; break;
    case OPT_OSO_PREFIX: o->oso_prefix = arg[0]; break;
    case OPT_REPRODUCIBLE: o->reproducible = true; break;
    case OPT_OBJC_ABI: return strcmp(arg[0], "2") ? unsupported(text, arg[0], "arm64 only has version 2") : 0;
    case OPT_NO_WARNINGS: o->no_warnings = true; break;
    case OPT_FATAL_WARNINGS: o->fatal_warnings = true; break;
    case OPT_NO_ALIGN_WARNING: o->no_align_warning = true; break;
    case OPT_MAP: o->map = arg[0]; break;
    case OPT_VERSION: fputs("rapid-ld, arm64\n", stderr); break;
    case OPT_SYMMAP: o->symmap = arg[0]; break;
    case OPT_OBJECT_CACHE:
        if (!*arg[0]) return bad_value(text, "''", "the path of a cache file is missing");
        o->object_cache = arg[0];
        break;
    case OPT_THREADS:
        if ((status = read_number(text, arg[0], 10, 4096, &number))) return status;
        o->threads = (int)number;
        break;
    case OPT_STATS: o->stats = true; break;
    }
    return 0;
}

static int check_together(LdOptions *o) {
    if (!o->output) o->output = "a.out";
    if (!o->platform) {
        fputs("rapid-ld: the platform is missing, use -platform_version\n", stderr);
        return LD_EXIT_USAGE;
    }
    if (!o->minimum_os) ld_version(o->platform->minimum, &o->minimum_os);
    if (!o->sdk_version) o->sdk_version = o->minimum_os;
    if (o->exported && o->unexported) {
        fputs("rapid-ld: a list of exported symbols and one of unexported symbols cannot be used together\n", stderr);
        return LD_EXIT_USAGE;
    }
    if (o->dylib) {
        if (o->stack_size) return unsupported("-stack_size", NULL, "only a program has a main stack");
    } else {
        if (o->install_name) return unsupported("-install_name", NULL, "only for libraries (-dylib)");
        for (size_t i = 0; i < o->inputs.count; ++i)
            if (o->inputs.data[i].use & LD_USE_REEXPORT)
                return unsupported("re-export of", o->inputs.data[i].name, "only a library can pass symbols on");
    }
    return 0;
}

int ld_options_read(LdOptions *o, int argc, char **argv) {
    memset(o, 0, sizeof(*o));
    o->entry = "_main";
    o->sign_page = 16384;
    LdStrings words = {0};
    int status = 0;
    for (int i = 1; i < argc && !status; ++i) status = expand_words(&words, argv[i], 0);
    for (size_t i = 0; i < words.count && !status; ++i) {
        const char *word = words.data[i];
        if (word[0] != '-') {
            status = add_input(o, LD_IN_FILE, 0, word);
            continue;
        }
        const Option *option = find_option(word);
        if (!option) {
            status = unsupported("option", word, "unknown to this linker");
            break;
        }
        const char *joined = option->prefix ? word + strlen(option->text) : NULL;
        size_t rest = option->prefix ? 0 : option->words;
        if (rest > words.count - i - 1) {
            fprintf(stderr, "rapid-ld: %s needs %zu argument%s\n", word, rest, rest == 1 ? "" : "s");
            status = LD_EXIT_USAGE;
            break;
        }
        if (option->effect == REFUSE) status = unsupported(option->text, joined, option->reason);
        else if (option->effect == DO)
            status = carry_out(o, option->id, option->text, joined ? &joined : words.data + i + 1);
        i += rest;
    }
    free((void *)words.data);
    return status ? status : check_together(o);
}

void ld_options_free(LdOptions *o) {
    free(o->inputs.data);
    free((void *)o->library_dirs.data);
    free((void *)o->framework_dirs.data);
    free((void *)o->rpaths.data);
    free((void *)o->allowable_clients.data);
    free((void *)o->required.data);
    free((void *)o->filelists.data);
    LdPatterns *lists[] = {o->exported, o->unexported};
    for (int i = 0; i < 2; ++i) {
        if (!lists[i]) continue;
        free((void *)lists[i]->exact.data);
        free((void *)lists[i]->wild.data);
        free(lists[i]);
    }
    memset(o, 0, sizeof(*o));
}
