/* Host corpus runs with every Swift input, including the driver, compiled by
 * rapidc. Build and run from the repository root:
 *
 *   clang -std=c11 -O2 -Wall -Wextra -Werror tests/full_programs.c -o /tmp/full_programs
 *   /tmp/full_programs --rapidc compiler/rapidc_v6 --sdk-image PATH [--sdk-table PATH]
 *       [--corpus tests/features] [--swift-version 6|5] [--jobs N] [--cache DIR]
 *       [--files] [--keep] [FEATURE | FEATURE/CASE]...
 *
 * --cache is an optional read-only link_diff reference object cache. The
 * reference is always linked and run anew at -Onone. Never substitute a
 * reference object for a missing candidate object. stdout is compared as bytes,
 * stderr is diagnostic, and exit code or signal is compared separately.
 * Exit 1 for any incomplete or differing candidate, 2 for a broken reference
 * or no runnable cases, 3 for usage or invalidated measurements.
 *
 * Share the case vocabulary, stock flags, process guards and linker invocation
 * with the mixed-object test. Leave its main and mixed test path uncalled. */
#define main mixed_link_main
int mixed_link_main(int argc, char **argv);
#include "link_diff.c"
static int driver_index(const Case *c) { return c->main; }
#undef main

#include <limits.h>
#include "full_programs/batch.h"

typedef enum { UNVERIFIED, POSITIVE, EXPECTED_EXIT, REJECTION, LIBRARY, KINDS } Kind;
static const char *const kind_name[] = { "unverified", "positive", "nonzero", "negative", "library" };
typedef enum {
    BROKEN, MATCH, REFUSAL, INCOMPLETE, COMPILER_ERROR, FOREIGN_ERROR, LINK_ERROR, RUN_ERROR, DIFFERENCE, ACCEPTED,
    DIAGNOSTIC, VERDICTS
} Verdict;
static const char *const verdict_name[] = {
    "broken", "match", "refused", "incomplete", "compiler-error", "foreign-error", "link-error", "run-error",
    "difference", "accepted", "diagnostic"
};

typedef struct {
    Kind kind;
    Verdict verdict;
    bool cached, ran, rejected;
    int status, unknown_rows, extra_files, missing_images;
    FileState files[MAX_FILES];
    Digest objects[MAX_FILES], images[MAX_MODULES];
    const char *detail;
} Result;

static Result *results;
static bool show_files;
static bool write_cache;

/* Every visible Swift source must appear exactly once in the manifest. A
 * missing modules declaration would otherwise hide an entire nested folder. */
static bool inventory(Case *c, const char *dir, bool *seen) {
    Arena *a = &c->arena;
    DIR *d = opendir(dir);
    if (!d) return c->broken = text(a, "cannot list %s", dir), false;
    while (!c->broken) {
        errno = 0;
        struct dirent *entry = readdir(d);
        if (!entry) {
            if (errno) c->broken = text(a, "cannot read %s", dir);
            break;
        }
        if (entry->d_name[0] == '.') continue;
        const char *path = text(a, "%s/%s", dir, entry->d_name);
        struct stat st;
        if (lstat(path, &st)) c->broken = text(a, "cannot inspect %s", path);
        else if (S_ISDIR(st.st_mode)) inventory(c, path, seen);
        else if (S_ISLNK(st.st_mode) && is_dir(path)) c->broken = text(a, "linked directory %s", path);
        else if (ends_in(path, ".swift")) {
            int i = 0;
            while (i < c->files && strcmp(path, c->source[i])) i++;
            if (!S_ISREG(st.st_mode) || i == c->files || seen[i]) c->broken = text(a, "unclaimed source %s", path);
            else seen[i] = true;
        }
    }
    closedir(d);
    return !c->broken;
}

/* The mixed harness accepts any nonzero status with a source diagnostic.
 * An invalid control here must terminate with the ordinary rejection status,
 * even if the compiler printed real errors before it stopped abnormally. */
static bool reference_errors(Case *c, int k, const char *out) {
    Arena *a = &c->arena;
    Args args = {0};
    const char *head[] = {opt.swiftc, "-c", "-j1", "-module-name", c->module[k].name,
                          "-swift-version", opt.swift_version, "-target", c->target, "-sdk", opt.sdk, "-Onone"};
    for (size_t i = 0; i < sizeof head / sizeof *head; i++) add_arg(a, &args, head[i]);
    if (!c->module[k].untested) add_arg(a, &args, "-enable-testing");
    add_arg(a, &args, "-continue-building-after-errors");
    add_args(a, &args, &c->module[k].args);
    if (c->foreign_count)
        add_arg(a, &args, "-emit-objc-header-path"), add_arg(a, &args, text(a, "%s/../" MODULE "-Swift.h", out));
    if (k) add_arg(a, &args, "-I"), add_arg(a, &args, out);
    for (int i = c->module[k].first; i < c->files; i++) add_arg(a, &args, c->source[i]);
    if (!c->script) add_arg(a, &args, "-parse-as-library");
    add_arg(a, &args, NULL);
    Run r = run(a, args.items, out, 300, true);
    if (r.status != 1) return c->broken = text(a, "expected rejection, stock status %d", r.status), false;
    c->expected.out = rejected_lines(a, r.out);
    c->expected.out_len = strlen(c->expected.out);
    if (!c->expected.out_len) return c->broken = "no stock error in a case source", false;
    return true;
}

/* Only reference inputs may be read from the cache. A cold build stays under
 * the case directory, including the header produced for foreign sources. */
static bool reference_inputs(Case *c, Result *result, const char **cache_dir, const char **cache_entry) {
    Arena *a = &c->arena;
    *cache_dir = NULL;
    *cache_entry = NULL;
    if (opt.cache && !c->options.rejected) {
        const char *entry = cache_key(c);
        *cache_entry = entry;
        use_reference(c, entry);
        bool found = regular(text(a, "%s/status", entry));
        for (int i = 0; found && i < c->files; i++) found = object_file(c->theirs[ONONE][i]);
        for (size_t i = 0; found && i < c->foreign_count; i++) found = object_file(c->foreign_object[i]);
        if (found) return result->cached = true;
    }
    const char *dir = write_cache && *cache_entry
        ? text(a, "%s.%d.%p", *cache_entry, (int)getpid(), (void *)c)
        : text(a, "%s/reference", c->work);
    const char *out = text(a, "%s/Onone", dir);
    if (mkdir(dir, 0700) || mkdir(out, 0700)) die("cannot prepare %s", out);
    if (write_cache && *cache_entry) *cache_dir = dir;
    use_reference(c, dir);
    for (int k = 0; k < c->modules; k++) {
        if (c->options.rejected && k + 1 == c->modules) return reference_errors(c, k, out);
        if (!stock_module(c, k, ONONE, out)) return false;
    }
    return build_foreign(c, dir);
}

static bool launched(const Run *r) {
    /* run() reserves -1 for spawn failure and -999 for a stopped process.
     * A hangup is ambiguous with spawn failure, so cannot certify a match. */
    return r->status != -1 && r->status != -999;
}

static bool reference(Case *c, Result *result) {
    bool seen[MAX_FILES] = {false};
    if (!load_case(c) || !inventory(c, c->path, seen)) return false;
    for (int i = 0; i < c->files; i++)
        if (!seen[i]) return c->broken = text(&c->arena, "duplicate or missing source %s", c->source[i]), false;
    const char *cache_dir = NULL, *cache_entry = NULL;
    if (!reference_inputs(c, result, &cache_dir, &cache_entry)) {
        if (cache_dir) remove_tree(cache_dir);
        return false;
    }
    Kind kind = REJECTION;
    if (!c->options.rejected) {
        bool program = driver_index(c) >= 0 || c->script;
        for (int i = 0; i < c->files && !program; i++) {
            Symbols s = read_symbols(&c->arena, c->theirs[ONONE][i]);
            if (!s.ok) {
                if (cache_dir) remove_tree(cache_dir);
                return c->broken = "invalid reference object", false;
            }
            program = s.has_main;
        }
        Outcome o = link_and_run(c, "program", c->theirs[ONONE], program, false, ONONE);
        if (o.log) {
            if (cache_dir) remove_tree(cache_dir);
            return c->broken = o.log, false;
        }
        if (program && !launched(&o.run)) {
            if (cache_dir) remove_tree(cache_dir);
            return c->broken = o.run.out, false;
        }
        if (opt.keep && unlink(text(&c->arena, "%s/program", c->work))) die("cannot remove reference executable");
        c->expected = o.run;
        kind = !program ? LIBRARY : o.run.status ? EXPECTED_EXIT : POSITIVE;
    }
    check_recorded(c);
    if (cache_dir) {
        if (!c->broken) {
            char *status = text(&c->arena, "%d\n", c->expected.status);
            if (write_file(text(&c->arena, "%s/output", cache_dir), c->expected.out, c->expected.out_len) &&
                write_file(text(&c->arena, "%s/status", cache_dir), status, strlen(status))) {
                if (rename(cache_dir, cache_entry) == 0 || is_dir(cache_entry)) {
                    use_reference(c, cache_entry);
                }
            }
        }
        if (is_dir(cache_dir)) remove_tree(cache_dir);
    }
    if (c->broken) return false;
    result->kind = kind;
    return true;
}

/* Refusal alone is weaker than a diagnosis. Compare the complete sets of
 * source locations, independent of duplicate messages and worker order. */
static Verdict reject_control(Case *c, int first, Result *result, const Evidence *ev) {
    Arena *a = &c->arena;
    Args wanted = {0}, actual = {0};
    for (char *rest = text(a, "%s", c->expected.out); rest && *rest;) {
        const char *line = strsep(&rest, "\n"), *file, *message;
        int at = error_place(a, line, &file, &message);
        if (at <= 0) return result->detail = "invalid reference diagnostic", DIAGNOSTIC;
        int i = first;
        while (i < c->files && strcmp(strrchr(c->source[i], '/') + 1, file)) i++;
        if (i == c->files) return result->detail = "unknown reference source", DIAGNOSTIC;
        if (result->files[i] == WRITTEN) return result->detail = file, ACCEPTED;
        add_arg(a, &wanted, text(a, "%s:%d", file, at));
    }
    if (!wanted.count) return result->detail = "no reference diagnostics", DIAGNOSTIC;
    result->rejected = true;
    for (int i = first; i < c->files; i++) {
        const char *file = strrchr(c->source[i], '/') + 1;
        for (size_t j = 0; j < ev[i].source_lines.count; j++)
            add_arg(a, &actual, text(a, "%s:%s", file, ev[i].source_lines.items[j]));
    }
    qsort(wanted.items, wanted.count, sizeof *wanted.items, by_name);
    if (actual.count) qsort(actual.items, actual.count, sizeof *actual.items, by_name);
    size_t index = 0;
    for (size_t j = 0; j < wanted.count; j++) {
        const char *place = wanted.items[j];
        if (index == actual.count || strcmp(place, actual.items[index]))
            return result->detail = text(a, "expected %s, got %s", place,
                                         index < actual.count ? actual.items[index] : "no source error"), DIAGNOSTIC;
        while (index < actual.count && !strcmp(place, actual.items[index])) index++;
    }
    if (index != actual.count) return result->detail = text(a, "extra error at %s", actual.items[index]), DIAGNOSTIC;
    return MATCH;
}

/* Do not proceed past a failed dependency. Remaining sources count as blocked,
 * not as compiler refusals. Count a lost promised image separately. */
static Verdict build_module(Case *c, int k, Result *result) {
    Arena *a = &c->arena;
    const char *folder = text(a, "%s/module-%d", c->work, k);
    if (mkdir(folder, 0700)) die("cannot prepare %s", folder);
    const char *report_path = text(a, "%s/one.tsv", folder);
    const char *image = k + 1 < c->modules ? dependency_image(c, k) : NULL;
    Run r = compile_batch(c, k, folder, image, report_path);
    Evidence evidence[MAX_FILES] = {0};
    result->unknown_rows += batch_status(c, k, r, evidence);
    result->unknown_rows += pipeline_status(c, k, report_path, evidence);
    result->extra_files += unexpected_files(c, k, folder, image);
    int first = c->module[k].first, end = first + c->module[k].count;
    bool missing = false, refused = false;
    for (int i = first; i < end; i++) {
        FileState s = file_evidence(c, i, &evidence[i], &result->objects[i]);
        result->files[i] = s;
        missing |= s == MISSING || s == UNACCOUNTED;
        refused |= s == DECLINED;
    }
    if (image && !refused && !digest(image, &result->images[k])) result->missing_images++;
    if (r.status) result->detail = text(a, "%s returned %d: %s", c->module[k].name, r.status, r.err);
    if (r.status && !(r.status == 1 && image && refused)) return COMPILER_ERROR;
    if (missing || result->unknown_rows || result->extra_files || result->missing_images) {
        result->detail = text(a, "%s unknown_rows=%d extra_files=%d missing_images=%d", c->module[k].name,
                              result->unknown_rows, result->extra_files, result->missing_images);
        return INCOMPLETE;
    }
    if (!image && result->kind == REJECTION) return reject_control(c, first, result, evidence);
    return refused ? REFUSAL : MATCH;
}

/* The only shared product between the two links is the link command. In
 * particular, compile foreign companions without a reference-generated header. */
static Verdict test_program(Case *c, Result *result) {
    if (!reference(c, result)) return result->detail = c->broken, BROKEN;
    for (int k = 0; k < c->modules; k++) {
        Verdict verdict = build_module(c, k, result);
        if (verdict != MATCH) return verdict;
    }
    if (result->kind != REJECTION && c->foreign_count) {
        for (size_t i = 0; i < c->foreign_count; i++)
            c->foreign_object[i] = text(&c->arena, "%s/clang/%s.o", c->work, c->foreign[i]);
        if (!build_foreign(c, c->work)) return result->detail = c->broken, FOREIGN_ERROR;
    }
    for (int i = 0; i < c->files; i++) {
        if (result->files[i] != WRITTEN || unchanged(c->ours[i], &result->objects[i])) continue;
        result->files[i] = UNACCOUNTED;
        c->refusal[i] = "object changed after compilation";
        result->detail = c->stem[i];
    }
    for (int k = 0; k + 1 < c->modules; k++) {
        if (unchanged(dependency_image(c, k), &result->images[k])) continue;
        result->missing_images++;
        result->detail = "module image changed after compilation";
    }
    if (result->detail) return INCOMPLETE;
    if (result->kind == REJECTION) return MATCH;
    bool program = result->kind != LIBRARY;
    Outcome o = link_and_run(c, "program", c->ours, program, true, ONONE);
    if (o.log) return result->detail = o.log, LINK_ERROR;
    if (!program) return MATCH;
    if (!launched(&o.run)) return result->detail = o.run.out, RUN_ERROR;
    result->ran = true;
    result->status = o.run.status;
    if (same_output(&o.run, &c->expected)) return MATCH;
    size_t at = 0;
    while (at < o.run.out_len && at < c->expected.out_len && o.run.out[at] == c->expected.out[at]) at++;
    result->detail = text(&c->arena, "equal prefix %zu bytes, lengths %zu vs %zu, exit %d vs %d", at,
                          c->expected.out_len, o.run.out_len, c->expected.status, o.run.status);
    return DIFFERENCE;
}

static void *run_cases(void *unused) {
    for (size_t i; !stopping && (i = atomic_fetch_add(&queue.next, 1)) < queue.count;) {
        Case *c = &queue.cases[i];
        c->work = text(&c->arena, "%s/%zu", work_root, i);
        if (mkdir(c->work, 0700)) die("cannot prepare %s", c->work);
        results[i].verdict = test_program(c, &results[i]);
        if (!opt.keep) remove_tree(c->work);
    }
    return unused;
}

/* A directory remains in the denominator even if its main.swift or expected
 * output disappears. The mixed path's discovery also requires a side file. */
static void discover(const char *corpus, char **names, int count) {
    Arena *a = &forever;
    bool *seen = arena_alloc(a, (size_t)count + 1);
    size_t features;
    char **feature = list_dir(a, corpus, "", &features);
    for (size_t f = 0; f < features; f++) {
        const char *dir = text(a, "%s/%s", corpus, feature[f]);
        if (!is_dir(dir)) continue;
        size_t cases;
        char **list = list_dir(a, dir, "", &cases);
        for (size_t k = 0; k < cases; k++) {
            char *path = text(a, "%s/%s", dir, list[k]), *name = text(a, "%s/%s", feature[f], list[k]);
            if (!is_dir(path)) continue;
            bool wanted = !count;
            for (int i = 0; i < count; i++)
                if (!strcmp(names[i], feature[f]) || !strcmp(names[i], name)) seen[i] = wanted = true;
            if (!wanted) continue;
            CaseOptions o = read_options(a, path);
            bool mode = !strcmp(opt.swift_version, "5") ? o.mode_5 : o.mode_6;
            if (!o.wrong && (!mode || (o.minos && by_version(o.minos, opt.host) > 0))) skipped_cases++;
            else add_case(path, name, feature[f]);
        }
    }
    for (int i = 0; i < count; i++) if (!seen[i]) die("no such feature or case: %s", names[i]);
}

static void print_line(const char *s) {
    for (; s && *s; s++) putchar((unsigned char)*s < ' ' ? ' ' : *s);
    putchar('\n');
}

static int summary(void) {
    int kinds[KINDS] = {0}, matches[KINDS] = {0}, outcomes[VERDICTS] = {0}, files[FILE_STATES] = {0};
    int executed = 0, cached = 0, drivers = 0, count = 0, bad = 0, unknown = 0, extras = 0, images = 0;
    int main_files[FILE_STATES] = {0}, passing_files = 0, rejected = 0;
    for (size_t i = 0; i < queue.count; i++) {
        Case *c = &queue.cases[i];
        Result *r = &results[i];
        kinds[r->kind]++;
        matches[r->kind] += r->verdict == MATCH;
        bad += r->verdict != MATCH;
        cached += r->cached;
        rejected += r->rejected;
        unknown += r->unknown_rows;
        extras += r->extra_files;
        images += r->missing_images;
        printf("CASE\t%s\t%s\t%s\t%d\t%s\t", c->name, kind_name[r->kind], verdict_name[r->verdict],
               c->files, r->ran ? text(&c->arena, "%d", r->status) : "-");
        print_line(r->detail);
        if (r->kind == POSITIVE) {
            outcomes[r->verdict]++;
            executed += r->ran;
            count += c->files;
            if (r->verdict == MATCH) passing_files += c->files;
        }
        for (int j = 0; j < c->files; j++) {
            if (r->kind == POSITIVE) {
                files[r->files[j]]++;
                if (driver_index(c) == j || (c->script && !strcmp(c->stem[j], "main"))) {
                    main_files[r->files[j]]++;
                    drivers++;
                }
            }
            if (!show_files && (r->verdict == MATCH || r->files[j] == WRITTEN)) continue;
            printf("FILE\t%s\t%s\t%s\t", c->name, c->stem[j], file_state[r->files[j]]);
            print_line(c->refusal[j]);
        }
    }
    printf("CORPUS mode=%s cases=%zu skipped=%d cached_references=%d broken=%d unknown_rows=%d extra_files=%d missing_images=%d\n",
           opt.swift_version, queue.count, skipped_cases, cached, kinds[UNVERIFIED], unknown, extras, images);
    printf("CONTROLS rejected=%d/%d error_lines=%d/%d nonzero=%d/%d libraries=%d/%d\n", rejected, kinds[REJECTION],
           matches[REJECTION], kinds[REJECTION], matches[EXPECTED_EXIT], kinds[EXPECTED_EXIT], matches[LIBRARY], kinds[LIBRARY]);
    printf("POSITIVE_FILES swift=%d main=%d written=%d refused=%d missing=%d unknown=%d blocked=%d in_passes=%d\n",
           count, drivers, files[WRITTEN], files[DECLINED], files[MISSING], files[UNACCOUNTED], files[BLOCKED], passing_files);
    printf("POSITIVE_MAIN written=%d refused=%d missing=%d unknown=%d blocked=%d\n",
           main_files[WRITTEN], main_files[DECLINED], main_files[MISSING], main_files[UNACCOUNTED], main_files[BLOCKED]);
    printf("PROGRAMS positive=%d executed=%d passed=%d different=%d refused=%d incomplete=%d compiler_errors=%d "
           "foreign_errors=%d link_errors=%d run_errors=%d\n", kinds[POSITIVE], executed, outcomes[MATCH],
           outcomes[DIFFERENCE], outcomes[REFUSAL], outcomes[INCOMPLETE], outcomes[COMPILER_ERROR], outcomes[FOREIGN_ERROR],
           outcomes[LINK_ERROR], outcomes[RUN_ERROR]);
    return !queue.count || kinds[UNVERIFIED] ? 2 : bad ? 1 : 0;
}

int main(int argc, char **argv) {
    const char *corpus = "tests/features";
    opt.run = true;
    opt.minos = "15.0";
    opt.jobs = 4;
    struct { const char *name; const char **value; } options[] = {
        {"--rapidc", &opt.rapidc}, {"--sdk-image", &opt.sdk_image}, {"--sdk-table", &opt.sdk_table},
        {"--swift-version", &opt.swift_version}, {"--cache", &opt.cache}, {"--corpus", &corpus},
        {"--swiftc", &opt.swiftc}, {"--sdk-version", &opt.sdk_version}, {"--minos", &opt.minos}
    };
    int names = 0;
    for (int i = 1; i < argc; i++) {
        const char *arg = argv[i];
        if (*arg != '-') argv[names++] = argv[i];
        else if (!strcmp(arg, "--files")) show_files = true;
        else if (!strcmp(arg, "--keep")) opt.keep = true;
        else if (!strcmp(arg, "--write-cache")) write_cache = true;
        else if (++i == argc) die("%s needs a value", arg);
        else if (!strcmp(arg, "--jobs")) opt.jobs = ordinal(argv[i], INT_MAX);
        else {
            size_t j = 0;
            while (j < sizeof options / sizeof *options && strcmp(arg, options[j].name)) j++;
            if (j == sizeof options / sizeof *options) die("unknown option %s", arg);
            *options[j].value = argv[i];
        }
    }
    if (!opt.rapidc || !opt.sdk_image) die("--rapidc and --sdk-image are required");
    if (opt.jobs < 1) die("--jobs must be positive");
    if (strcmp(opt.swift_version, "5") && strcmp(opt.swift_version, "6")) die("--swift-version is 5 or 6");
    opt.rapidc = absolute(opt.rapidc);
    opt.sdk_image = absolute(opt.sdk_image);
    if (opt.sdk_table) opt.sdk_table = absolute(opt.sdk_table);
    if (opt.cache) {
        if (write_cache) {
            for (char *p = strchr(opt.cache + 1, '/'); p; p = strchr(p + 1, '/'))
                mkdir(text_n(&forever, opt.cache, (size_t)(p - opt.cache)), 0755);
            mkdir(opt.cache, 0755);
        }
        opt.cache = absolute(opt.cache);
    }
    if (!mkdtemp(work_root)) die("%s: %s", work_root, strerror(errno));
    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
    find_tools();
    if (!is_dir(opt.sdk) || setenv("SDKROOT", opt.sdk, 1)) die("cannot set SDKROOT");
    opt.host = first_line(run(&forever, (const char *[]){"sw_vers", "-productVersion", NULL}, NULL, 60, false));
    discover(absolute(corpus), argv, names);
    const struct stat compiler = stamp(opt.rapidc), table = stamp(opt.sdk_table), image = stamp(opt.sdk_image);
    results = arena_alloc(&forever, (queue.count + 1) * sizeof *results);
    size_t count = queue.count < (size_t)opt.jobs ? queue.count : (size_t)opt.jobs;
    pthread_t *threads = arena_alloc(&forever, (count + 1) * sizeof *threads);
    for (size_t i = 0; i < count; i++)
        if (pthread_create(&threads[i], NULL, run_cases, NULL)) die("cannot start a thread");
    for (size_t i = 0; i < count; i++) pthread_join(threads[i], NULL);
    int status = 3;
    if (stopping || replaced(opt.rapidc, &compiler) || replaced(opt.sdk_table, &table) || replaced(opt.sdk_image, &image))
        fputs("stopped or compiler inputs changed during the run, no results\n", stderr);
    else status = summary();
    for (size_t i = 0; i < queue.count; i++) arena_free(&queue.cases[i].arena);
    free(queue.cases);
    if (opt.keep) fprintf(stderr, "kept %s\n", work_root);
    else remove_tree(work_root);
    arena_free(&forever);
    return status;
}
