/* mixed_swiftc.c: stands in the place of `swiftc` and of `swift-frontend` in a toolchain folder, for a build in which both
 * compilers take part, and writes down each start. tools/whole_app.sh makes the folder.
 *
 * As swiftc, for a call that makes objects: our compiler gets the whole module first and writes the objects that it can.
 * Then the driver of the stock compiler plans the build as always, with this program as its frontend, one file for each job.
 * As swift-frontend: the job of a file that we have an object for gets that object and what else the build tool expects
 * beside it; every other job goes to the stock frontend. So whatever the stock compiler does passes through here.
 *
 * The ledger is a text file with one line for each fact, its fields divided by tabs, written with one call and so never mixed:
 *   start <program> <module> <what it was asked>         each start of this program, before it does anything else
 *   plan  - <module> <source> <staging path> <map>       one object requested of the driver
 *   file  ours|stock|nobody <module> <source> <reason> <destination> <staging path or ->
 *   step  ours|stock|nobody <module> <kind> <why>               work that belongs to no single file
 *   drop  -     <module> <option>                        an option of the build that our compiler was not given
 * An object is credited only after the job succeeds. The report checks every destination against its own map and staged bytes.
 *
 * Settings come from `mixed.conf` in the folder of this program, a word and a value in each line, since a build tool does
 * not hand on its environment:  stock <folder of the stock programs>  ours <our compiler>  ledger <file>  images <folder>
 * table <file>  sdk <image of the SDK>  only stock|ours: `stock` leaves our compiler out, `ours` lets a refusal end the build. */
#define _DARWIN_C_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <mach-o/dyld.h>
#include <spawn.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;
typedef struct { char **items; size_t count, cap; } List;
static struct { const char *stock, *ours, *ledger, *images, *table, *sdk, *only; } conf;
static char self_dir[PATH_MAX];

static bool only(const char *name) { return conf.only && !strcmp(conf.only, name); }

static void die(const char *what, const char *which) {
    fprintf(stderr, "error: mixed_swiftc: %s: %s\n", what, which);
    exit(1);
}

static void *need(void *p) {
    if (!p) die("out of memory", "");
    return p;
}

static void add(List *l, const char *s) {
    if (l->count + 1 >= l->cap) l->items = need(realloc(l->items, (l->cap = l->cap ? l->cap * 2 : 64) * sizeof(char *)));
    l->items[l->count++] = need(strdup(s));
    l->items[l->count] = NULL;
}

static char *text(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static char *text(const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    char *s = NULL;
    if (vasprintf(&s, fmt, args) < 0) s = NULL;
    va_end(args);
    return need(s);
}

static char *read_bytes(const char *path, size_t *size) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    struct stat st;
    if (fd < 0) return NULL;
    char *s = fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_size < 0 ? NULL : need(malloc((size_t)st.st_size + 1));
    size_t have = 0;
    for (ssize_t n; s && have < (size_t)st.st_size && (n = read(fd, s + have, (size_t)st.st_size - have)) > 0;) have += (size_t)n;
    if (s && have != (size_t)st.st_size) { free(s); s = NULL; }
    if (s) s[have] = 0;
    if (size) *size = have;
    close(fd);
    return s;
}

static char *read_file(const char *path) { return read_bytes(path, NULL); }

/* Beside its place first, so that nobody reads half of it. */
static bool write_file(const char *path, const char *s, size_t size) {
    char *part = text("%s.%d", path, (int)getpid());
    int fd = open(part, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    bool ok = fd >= 0;
    while (ok && size) {
        ssize_t n = write(fd, s, size);
        ok = n > 0;
        if (ok) { s += n; size -= (size_t)n; }
    }
    if (fd >= 0) ok = !close(fd) && ok;
    ok = ok && !rename(part, path);
    free(part);
    return ok;
}

/* A build whose ledger has a hole proves nothing, so it ends there. */
static void note(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void note(const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    char *s = NULL;
    int n = vasprintf(&s, fmt, args);
    va_end(args);
    if (n < 0) die("out of memory", "");
    for (int i = 0; i < n; i++) if (s[i] == '\n') s[i] = ' ';
    s[n] = '\n';                        /* in the place of the final zero */
    int fd = open(conf.ledger, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
    if (fd < 0 || write(fd, s, (size_t)n + 1) != n + 1) die("cannot write the ledger", conf.ledger);
    close(fd);
    free(s);
}

static void read_conf(void) {
    char exe[PATH_MAX];
    uint32_t size = sizeof exe;
    if (_NSGetExecutablePath(exe, &size) || !realpath(exe, self_dir)) die("cannot find itself", "");
    *strrchr(self_dir, '/') = 0;
    char *path = text("%s/mixed.conf", self_dir), *s = read_file(path);
    if (!s) die("no settings", path);
    const struct { const char *name; const char **to; } k_words[] = {
        {"stock", &conf.stock}, {"ours", &conf.ours}, {"ledger", &conf.ledger}, {"images", &conf.images},
        {"table", &conf.table}, {"sdk", &conf.sdk}, {"only", &conf.only},
    };
    for (char *line; (line = strsep(&s, "\n"));) {
        char *value = strchr(line, ' ');
        if (!*line) continue;
        if (!value || !value[1]) die("invalid setting", line);
        *value++ = 0;
        size_t i = 0, n = sizeof k_words / sizeof *k_words;
        while (i < n && strcmp(k_words[i].name, line)) i++;
        if (i == n) die("unknown setting", line);
        *k_words[i].to = value;
    }
    if (!conf.stock || !conf.ledger) die("settings without `stock` or `ledger`", path);
    if (conf.only && !only("ours") && !only("stock")) die("invalid only setting", conf.only);
}

/* ---- Words ---- */

/* Response files as the stock driver reads them: one word after the other, quotes join, a backslash takes the next letter. */
static void expand(List *out, const char *word, unsigned depth) {
    char *s = *word == '@' && depth < 16 ? read_file(word + 1) : NULL;
    if (!s) { add(out, word); return; }
    char *one = need(malloc(strlen(s) + 1));
    for (const char *p = s; *p;) {
        while (*p && strchr(" \t\r\n", *p)) p++;
        if (!*p) break;
        size_t n = 0;
        for (char quote = 0; *p && (quote || !strchr(" \t\r\n", *p)); p++) {
            if (*p == '\\' && p[1] && quote != '\'') one[n++] = *++p;
            else if (quote ? *p == quote : *p == '"' || *p == '\'') quote = quote ? 0 : *p;
            else one[n++] = *p;
        }
        one[n] = 0;
        expand(out, one, depth + 1);
    }
    free(one);
    free(s);
}

static bool forwarded(const char *word) {
    return !strcmp(word, "-Xcc") || !strcmp(word, "-Xllvm") || !strcmp(word, "-Xlinker");
}

static const char *value_of(const List *l, const char *option) {
    const char *value = NULL;
    for (size_t i = 1; i + 1 < l->count; i++) {
        if (forwarded(l->items[i])) i++;
        else if (!strcmp(l->items[i], option)) value = l->items[++i];
    }
    return value;
}

static bool has(const List *l, const char *word) {
    for (size_t i = 1; i < l->count; i++) {
        if (forwarded(l->items[i])) i++;
        else if (!strcmp(l->items[i], word)) return true;
    }
    return false;
}

static bool contains(const List *l, const char *word) {
    for (size_t i = 0; i < l->count; i++) if (!strcmp(l->items[i], word)) return true;
    return false;
}

static bool object_job(const List *words) { return has(words, "-c") || has(words, "-emit-object"); }

static bool nonempty(const char *path) {
    struct stat st;
    return path && !stat(path, &st) && S_ISREG(st.st_mode) && st.st_size > 0;
}

static const char *kind_of(const List *words);

static bool ends(const char *s, const char *end) {
    size_t a = strlen(s), b = strlen(end);
    return a >= b && !strcmp(s + a - b, end);
}

static bool word_letter(char c) { return c == '_' || (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c < 0; }

/* ---- Running ---- */

static int wait_for(pid_t pid) {
    int status = 0;
    while (waitpid(pid, &status, 0) < 0) if (errno != EINTR) return 255;
    return WIFSIGNALED(status) ? 128 + WTERMSIG(status) : WEXITSTATUS(status);
}

/* `log`: where both of its outputs go; NULL: where ours go. */
static int run(List *args, const char *log) {
    posix_spawn_file_actions_t files;
    posix_spawn_file_actions_init(&files);
    if (log) {
        posix_spawn_file_actions_addopen(&files, 1, log, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        posix_spawn_file_actions_adddup2(&files, 1, 2);
    }
    pid_t pid;
    int r = posix_spawn(&pid, args->items[0], &files, NULL, args->items, environ);
    posix_spawn_file_actions_destroy(&files);
    if (r) die(strerror(r), args->items[0]);
    return wait_for(pid);
}

static void become(List *args) {
    execv(args->items[0], args->items);
    die(strerror(errno), args->items[0]);
}

/* ---- swiftc ---- */

/* What our compiler is not given, since this program or the stock compiler sees to it. Its value goes too. */
static const struct { const char *name; bool value; } k_kept_back[] = {
    {"-c", false}, {"-emit-object", false}, {"-emit-module", false}, {"-emit-module-path", true}, {"-emit-objc-header", false}, {"-emit-objc-header-path", true},
    {"-emit-const-values", false}, {"-const-gather-protocols-file", true}, {"-emit-dependencies", false}, {"-incremental", false},
    {"-index-store-path", true}, {"-parseable-output", false}, {"-serialize-diagnostics", false}, {"-output-file-map", true},
    {"-enable-batch-mode", false}, {"-index-ignore-clang-modules", false}, {"-index-system-modules", false},
    {"-emit-localized-strings", false}, {"-emit-localized-strings-path", true},
};

/* The modules that a source imports, one name in each line of the result. Only the start of a line is looked at: attributes and
 * words in front of `import`, a kind behind it. Too many names do no harm, only those with an image count. */
static void imports_of(const char *path, List *out) {
    static const char *const k_front[] = {"public", "package", "internal", "fileprivate", "private", "import"};
    static const char *const k_kinds[] = {"typealias", "struct", "class", "enum", "protocol", "let", "var", "func"};
    char *s = read_file(path);
    for (char *rest = s, *line; rest && (line = strsep(&rest, "\n"));) {
        bool found = false;
        for (char *p = line; *p;) {
            while (*p == ' ' || *p == '\t') p++;
            if (*p == '@' && !found) {
                for (p++; word_letter(*p); p++) {}
                if (*p == '(') { while (*p && *p != ')') p++; if (*p) p++; }
                continue;
            }
            char *w = p;
            while (word_letter(*p) || *p == '`') p++;
            if (p == w) break;
            const char end = *p;
            *p = 0;
            bool more = false;
            if (!found) for (size_t i = 0; i < sizeof k_front / sizeof *k_front; i++) more |= !strcmp(w, k_front[i]);
            else for (size_t i = 0; i < sizeof k_kinds / sizeof *k_kinds; i++) more |= !strcmp(w, k_kinds[i]) && (end == ' ' || end == '\t');
            if (found && !more && !contains(out, w)) add(out, w);
            found |= !strcmp(w, "import");
            *p = end;
            if (!more) break;
        }
    }
    free(s);
}

/* The images of all modules that `names` reach. A list grows while it is walked. */
static void add_images(List *args, List *names) {
    for (size_t i = 0; i < names->count; i++) {
        char *list = text("%s/%s.imports", conf.images, names->items[i]), *s = read_file(list);
        for (char *rest = s, *line; rest && (line = strsep(&rest, "\n"));) if (*line && !contains(names, line)) add(names, line);
        char *image = text("%s/%s.rmi", conf.images, names->items[i]);
        if (!access(image, R_OK)) { add(args, "--module-image"); add(args, image); }
        free(list);
        free(image);
        free(s);
    }
}

static void write_json(FILE *out, const char *s) {
    for (; *s; s++) {
        if (*s == '"' || *s == '\\') putc('\\', out);
        if ((unsigned char)*s < 0x20) fprintf(out, "\\u%04x", (unsigned)*s); else putc(*s, out);
    }
}

/* Only a complete module may publish an image for its dependents. The report is append-only,
 * and a failed or incomplete write must not look like a successful compile. */
static bool complete_report(const char *path, size_t count) {
    char *data = read_file(path);
    if (!data || !count) return false;
    bool *seen = need(calloc(count, sizeof *seen));
    size_t written = 0, modules = 0;
    bool ok = true;
    for (char *rest = data, *line; ok && (line = strsep(&rest, "\n"));) {
        if (!*line) continue;
        char *index = strsep(&line, "\t"), *stage = strsep(&line, "\t"), *result = strsep(&line, "\t");
        if (!result || !line) { ok = false; break; }
        char *end;
        if (!strcmp(index, "-")) {
            modules++;
            ok = !strcmp(stage, "module") && strtoul(result, &end, 10) == count && !*end;
        } else {
            size_t i = strtoul(index, &end, 10);
            ok = *index && !*end && i < count && !seen[i] && !strcmp(stage, "file") && !strcmp(result, "written");
            if (ok) { seen[i] = true; written++; }
        }
    }
    free(data);
    free(seen);
    return ok && modules == 1 && written == count;
}

/* Our compiler over the whole module. Leaves one object for each source that it can write, <work>/<number>.o, the list of sources
 * in <work>/sources and all reasons in <work>/reasons. */
static int ours(const List *words, const List *sources, const char *module, const char *work) {
    List args = {0}, names = {0}, joined = {0};
    size_t size = 0;
    char *map = NULL, *list = NULL, *report = text("%s/reasons", work), *table = text("%s/map", work);
    char *all = text("%s/sources", work), *out = text("%s/said", work), *image = text("%s/image", work);
    FILE *b = need(open_memstream(&map, &size));
    for (size_t i = 0; i < sources->count; i++) {
        fputs(i ? ",\n\"" : "{\"", b);
        write_json(b, sources->items[i]);
        fputs("\": {\"object\": \"", b);
        write_json(b, text("%s/%zu.o", work, i));
        fputs("\"}", b);
        imports_of(sources->items[i], &names);
    }
    fputs("}\n", b);
    fclose(b);
    if (!write_file(table, map, size)) die("cannot write", table);
    b = need(open_memstream(&list, &size));
    for (size_t i = 0; i < sources->count; i++) fprintf(b, "%s\n", sources->items[i]);
    fclose(b);
    if (!write_file(all, list, size)) die("cannot write", all);
    b = need(open_memstream(&list, &size));
    for (size_t i = 0; i < names.count; i++) if (strcmp(names.items[i], module)) fprintf(b, "%s\n", names.items[i]);
    fclose(b);
    const char *const own[] = {conf.ours, "-c", "-output-file-map", table, "-filelist", all, "--one=only", "--one-open=all", text("--one-report=%s", report), "--emit-module-image", image};
    for (size_t i = 0; i < sizeof own / sizeof *own; i++) add(&args, own[i]);
    if (conf.table) { add(&args, "--sdk-table"); add(&args, conf.table); }
    if (conf.sdk) { add(&args, "--sdk-image"); add(&args, conf.sdk); }
    for (size_t i = 1; i < words->count; i++) {
        const char *w = words->items[i];
        const bool front = !strcmp(w, "-Xfrontend") && i + 1 < words->count;
        const char *option = front ? words->items[i + 1] : w;
        size_t k = 0, n = sizeof k_kept_back / sizeof *k_kept_back;
        while (k < n && strcmp(option, k_kept_back[k].name)) k++;
        if (k < n) {
            note("drop\t-\t%s\t%s", module, option);
            i += front;
            if (k_kept_back[k].value) i += front ? 2 : 1;      /* -Xfrontend stands before the value again */
        } else if (*w != '-' && ends(w, ".swift")) continue;
        else {
            add(&args, w);
            if ((!strcmp(w, "-Xcc") || front) && i + 1 < words->count) add(&args, words->items[++i]);
        }
    }
    add_images(&args, &names);
    int r = run(&args, out);
    char *said = read_file(out);
    note("step\tours\t%s\tcompile\texit %d\t%s", module, r, work);
    bool complete = !r && complete_report(report, sources->count);
    for (size_t i = 0; i < sources->count && complete; i++) complete = nonempty(text("%s/%zu.o", work, i));
    if (complete && nonempty(image)) {
        char *to = text("%s/%s.imports", conf.images, module);
        if (!write_file(to, list, size)) die("cannot write", to);
        free(to);
        to = text("%s/%s.rmi", conf.images, module);
        if (rename(image, to)) die("cannot move", image);
        free(to);
    } else {
        note("step\tours\t%s\tmodule image unavailable\t%s", module, work);
        if (only("ours")) {
            fprintf(stderr, "error: mixed_swiftc: %s: missing object or module image\n", module);
            if (!r) r = 1;
        }
    }
    for (size_t i = 0; i < args.count; i++) add(&joined, args.items[i]);
    b = need(open_memstream(&list, &size));
    for (size_t i = 0; i < joined.count; i++) fprintf(b, "%s\n", joined.items[i]);
    fclose(b);
    write_file(text("%s/words", work), list, size);
    if (r && only("ours") && said) fputs(said, stderr);
    return r;
}

static int refuse_step(const char *module, const char *kind, const char *why) {
    note("step\tnobody\t%s\t%s\t%s", module, kind, why);
    fprintf(stderr, "error: mixed_swiftc: %s: %s: %s\n", module, kind, why);
    return 1;
}

/* A compiler report is append-only. Allocate a new directory even for a retry of the same map. */
static char *stage(const char *map, const char *module, const List *sources) {
    char *base = text("%s.mixed", map);
    if (mkdir(base, 0755) && errno != EEXIST) die("cannot make", base);
    char *work = text("%s/job.XXXXXX", base);
    if (!mkdtemp(work)) die("cannot make", work);
    if (!write_file(text("%s/module", work), module, strlen(module))) die("cannot record module", module);
    for (size_t i = 0; i < sources->count; i++)
        note("plan\t-\t%s\t%s\t%s/%zu.o\t%s", module, sources->items[i], work, i, map);
    return work;
}

static int as_driver(int argc, char **argv) {
    List words = {0}, sources = {0}, args = {0};
    for (int i = 0; i < argc; i++) expand(&words, argv[i], i ? 0 : 16);
    const char *module = value_of(&words, "-module-name"), *map = value_of(&words, "-output-file-map");
    const bool compile = object_job(&words) && module && *module && map && *map;
    if (!module) module = "-";
    char *driver = text("%s/swiftc", conf.stock);
    note("start\tswiftc\t%s\t%s", module, compile ? "compile" : words.count > 1 ? words.items[1] : "");
    add(&args, driver);
    if (unsetenv("MIXED_SWIFTC_WORK") || setenv("SWIFT_DRIVER_SWIFT_FRONTEND_EXEC", text("%s/swift-frontend", self_dir), 1))
        die("cannot set the driver environment", module);
    if (!compile) {
        const char *kind = object_job(&words) ? "object" : kind_of(&words);
        bool inputs = has(&words, "-filelist") || has(&words, "-primary-file");
        for (size_t i = 1; i < words.count; i++) inputs |= ends(words.items[i], ".swift");
        if (only("ours") && (inputs || strcmp(kind, "question")))
            return refuse_step(module, kind, "expected an object job with a module and an output file map");
        note("step\tstock\t%s\t%s\t", module, kind);
        for (int i = 1; i < argc; i++) add(&args, argv[i]);
        become(&args);
    }
    for (size_t i = 1; i < words.count; i++) {
        if (forwarded(words.items[i]) || !strcmp(words.items[i], "-Xfrontend")) i++;
        else if (words.items[i][0] != '-' && ends(words.items[i], ".swift")) add(&sources, words.items[i]);
    }
    if (!sources.count && only("ours")) return refuse_step(module, "compile", "no source files");
    char *work = stage(map, module, &sources);
    if (!only("stock") && sources.count) {
        if (!conf.ours || !conf.images) die("settings without `ours` or `images`", module);
        const char *target = value_of(&words, "-target");
        if (target && *target) {
            if (strchr(target, '/') || !strcmp(target, ".") || !strcmp(target, "..")) die("invalid target", target);
            conf.images = text("%s/%s", conf.images, target);
            if (mkdir(conf.images, 0755) && errno != EEXIST) die("cannot make", conf.images);
        }
        int r = ours(&words, &sources, module, work);
        if (r && only("ours")) return refuse_step(module, "compile", "our compiler failed");
    }
    note("step\tstock\t%s\tplan of the jobs\t%s", module, work);
    if (setenv("MIXED_SWIFTC_WORK", work, 1)) die("cannot set the work folder", work);
    for (int i = 1; i < argc; i++)
        if (strcmp(argv[i], "-enable-batch-mode") && strcmp(argv[i], "-incremental")) add(&args, argv[i]);
    add(&args, "-disable-batch-mode");
    int r = run(&args, NULL);
    note("finish\t%d\t%s\t%s\t%s\t%zu", r, module, work, map, sources.count);
    if (!only("ours")) return r;
    if (r) return r;
    for (size_t i = 0; i < sources.count; i++)
        if (!nonempty(text("%s/%zu.o.delivered", work, i)))
            return refuse_step(module, "missing object", sources.items[i]);
    return 0;
}

/* ---- swift-frontend ---- */

/* Source membership and a successful, unique record are both required. A stale slot can have
 * perfectly usable bytes, but they may belong to an entirely different source. */
static const char *find_object(const char *work, const char *module, const char *source, const char **object) {
    const char *owner = read_file(text("%s/module", work));
    if (!owner || strcmp(owner, module)) return "missing or mismatched module in the work folder";
    char *list = read_file(text("%s/sources", work));
    if (!list) return "missing source list";
    size_t number = 0, i = 0;
    bool found = false;
    for (char *line; (line = strsep(&list, "\n")); i++) {
        if (strcmp(line, source)) continue;
        if (found) return "duplicate source in the work folder";
        found = true;
        number = i;
    }
    if (!found) return "not given to our compiler";
    char *report = read_file(text("%s/reasons", work));
    if (!report) return "our compiler wrote no report";
    const char *mine = text("%zu", number), *own = NULL, *shared = NULL, *status = NULL;
    for (char *line; (line = strsep(&report, "\n"));) {
        char *index = strsep(&line, "\t");
        bool file = !strcmp(index, mine);
        if (!file && strcmp(index, "-")) continue;
        char *stage = strsep(&line, "\t"), *result = strsep(&line, "\t");
        if (!result || !line) return "invalid compiler report";
        if (file && !strcmp(stage, "file")) {
            if (status) return "duplicate file result";
            status = result;
            continue;
        }
        if (!strcmp(stage, "module") || (file ? own : shared)) continue;
        for (size_t field = 3; field < 6; field++) strsep(&line, "\t");
        const char *place = strsep(&line, "\t");
        if (line) *(file ? &own : &shared) = text("%s: %s: %s", stage, place, line);
    }
    if (own) return own;
    if (shared) return shared;
    if (!status || strcmp(status, "written")) return "our compiler did not report writing the object";
    char *path = text("%s/%zu.o", work, number);
    if (!nonempty(path)) return "missing or empty object";
    *object = path;
    return NULL;
}

/* A type-check job emits real constant values (including inherited conformances), diagnostics
 * and dependencies. It does not generate an object. Localization requires a full compile. */
static bool option_is(const char *word, const char *name) {
    size_t n = strlen(name);
    return !strncmp(word, name, n) && (!word[n] || word[n] == '=');
}

static const char *supplementary(const List *words, List *outputs) {
    static const char *const checked[] = {
        "-emit-const-values-path", "-emit-dependencies-path", "-serialize-diagnostics-path", "-emit-reference-dependencies-path",
    };
    for (size_t i = 1; i < words->count; i++) {
        const char *word = words->items[i];
        if (forwarded(word)) { i++; continue; }
        if (option_is(word, "-primary-filelist") || option_is(word, "-output-filelist") ||
            !strncmp(word, "-primary-file=", 14) || !strncmp(word, "-o=", 3))
            return "cannot identify one primary file and one output";
        bool known = false;
        for (size_t j = 0; j < sizeof checked / sizeof *checked; j++) {
            if (!option_is(word, checked[j])) continue;
            const char *eq = strchr(word, '=');
            if (!eq && ++i == words->count) return "missing auxiliary output path";
            add(outputs, eq ? eq + 1 : words->items[i]);
            known = true;
            break;
        }
        if (known || !strcmp(word, "-emit-object")) continue;
        if (!strncmp(word, "-emit-", 6) ||
            option_is(word, "-supplementary-output-file-map") || option_is(word, "-index-store-path") ||
            option_is(word, "-output-file-map") || option_is(word, "-index-unit-output-path-filelist"))
            return text("unsupported supplementary output: %s", word);
    }
    return NULL;
}

static const char *take_ours(const List *words, const char *module, const char *source, const char *work,
                             const char *to, const char **object) {
    if (!to || !*to || !strcmp(to, "-")) return "the job names no object";
    const char *reason = find_object(work, module, source, object);
    if (reason) return reason;
    List outputs = {0};
    reason = supplementary(words, &outputs);
    if (reason) return reason;
    /* This path only names the unit inside index data. Keep it on the auxiliary pass.
     * A request to actually write an index store requires a full compile above. */
    if (outputs.count || has(words, "-index-unit-output-path")) {
        if (only("ours")) return "requested auxiliary outputs require the stock compiler";
        List args = {0};
        add(&args, text("%s/swift-frontend", conf.stock));
        for (size_t i = 1; i < words->count; i++) {
            const char *word = words->items[i];
            add(&args, !strcmp(word, "-c") || !strcmp(word, "-emit-object") ? "-typecheck" : word);
            if (forwarded(word) && i + 1 < words->count) add(&args, words->items[++i]);
        }
        note("step\tstock\t%s\tauxiliary outputs\t%s", module, source);
        if (run(&args, NULL)) return "stock auxiliary output job failed";
        for (size_t i = 0; i < outputs.count; i++)
            if (!nonempty(outputs.items[i])) return "stock auxiliary output was not written";
    }
    size_t size = 0;
    char *bytes = read_bytes(*object, &size);
    if (!bytes || !size || !write_file(to, bytes, size)) die("cannot copy", *object);
    free(bytes);
    char *receipt = text("%s.delivered", *object);
    if (!write_file(receipt, to, strlen(to))) die("cannot record object delivery", *object);
    return NULL;
}

/* What the job makes, in a few words. */
static const char *kind_of(const List *words) {
    static const struct { const char *option, *kind; } k_kinds[] = {
        {"-emit-module", "module file"}, {"-emit-pch", "bridging header"}, {"-emit-pcm", "C module"}, {"-scan-dependencies", "dependencies"},
        {"-print-target-info", "question"}, {"-compile-module-from-interface", "module from an interface"}, {"-typecheck", "check only"},
        {"-merge-modules", "module file"}, {"-emit-supported-features", "question"}, {"--version", "question"}, {"-version", "question"},
    };
    for (size_t i = 0; i < sizeof k_kinds / sizeof *k_kinds; i++) if (has(words, k_kinds[i].option)) return k_kinds[i].kind;
    return "other";
}

static void record_job(const char *who, const char *module, const List *primary, const List *outputs,
                       const char *why, const char *origin) {
    if (!primary->count) note("step\t%s\t%s\tobject of a whole module\t%s", who, module, why);
    for (size_t i = 0; i < primary->count; i++) {
        const char *to = outputs->count == primary->count ? outputs->items[i] : "-";
        note("file\t%s\t%s\t%s\t%s\t%s\t%s", who, module, primary->items[i], why, to, origin);
    }
}

static int as_frontend(int argc, char **argv) {
    List words = {0}, args = {0}, primary = {0}, outputs = {0};
    for (int i = 0; i < argc; i++) expand(&words, argv[i], i ? 0 : 16);
    const char *module = value_of(&words, "-module-name"), *work = getenv("MIXED_SWIFTC_WORK");
    if (!module) module = "-";
    for (size_t i = 1; i < words.count; i++) {
        const char *w = words.items[i];
        if (forwarded(w)) { i++; continue; }
        if (!strcmp(w, "-primary-file") || !strcmp(w, "-o")) {
            if (++i == words.count) return refuse_step(module, "object", "missing option value");
            add(!strcmp(w, "-o") ? &outputs : &primary, words.items[i]);
        }
    }
    const bool object = object_job(&words);
    const char *kind = object ? "object" : kind_of(&words);
    note("start\tswift-frontend\t%s\t%s", module, kind);
    add(&args, text("%s/swift-frontend", conf.stock));
    for (int i = 1; i < argc; i++) add(&args, argv[i]);
    if (!object) {
        if (only("ours") && strcmp(kind, "question")) return refuse_step(module, kind, "requires the stock frontend");
        note("step\tstock\t%s\t%s\t", module, kind);
        become(&args);
    }
    const char *origin = NULL, *why;
    if (only("stock")) why = "a build by the stock compiler was asked for";
    else if (!work || !*work) why = "called without the driver";
    else if (primary.count != 1 || has(&words, "-primary-filelist")) why = "expected exactly one primary file";
    else if (outputs.count != 1 || has(&words, "-output-filelist")) why = "expected exactly one object destination";
    else why = take_ours(&words, module, primary.items[0], work, outputs.items[0], &origin);
    if (!why) {
        record_job("ours", module, &primary, &outputs, "", origin);
        return 0;
    }
    if (only("ours")) {
        fprintf(stderr, "%s:1:1: error: not supported yet: %s\n", primary.count ? primary.items[0] : module, why);
        record_job("nobody", module, &primary, &outputs, why, "-");
        return 1;
    }
    int r = run(&args, NULL);
    if (!r) for (size_t i = 0; i < outputs.count; i++) {
        if (strcmp(outputs.items[i], "-") && !nonempty(outputs.items[i]))
            return refuse_step(module, "missing stock object", outputs.items[i]);
    }
    record_job(r ? "nobody" : "stock", module, &primary, &outputs, r ? "stock compiler failed" : why, "-");
    return r;
}

int main(int argc, char **argv) {
    if (argc < 1) return 1;
    read_conf();
    const char *name = strrchr(argv[0], '/');
    name = name ? name + 1 : argv[0];
    /* The driver starts its frontend with the word -frontend; some tools start `swiftc -frontend`, which is the same. */
    const bool frontend = !strcmp(name, "swift-frontend") || (argc > 1 && !strcmp(argv[1], "-frontend"));
    return frontend ? as_frontend(argc, argv) : as_driver(argc, argv);
}
