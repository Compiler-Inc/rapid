/*
 * wrong_programs.c: programs that the stock compiler rejects, and right programs beside them.
 *
 *   wrong_programs --rapidc PATH --sdk-table FILE --sdk-image FILE [--mode 5|6] [--jobs N] [--record] [-v] FILE.txt ...
 *
 * A file holds many small programs:
 *
 *   === name                 a program of one file, a.swift
 *   === name/b.swift         the next file of the same program
 *   --- b.swift:3 some_id    an error of the stock compiler: where, and its id. None: the program is right
 *   ---5 b.swift:3 some_id   the same, only in language mode 5; or 6
 *
 * --record asks the stock compiler of this machine and writes the --- lines. Without it our compiler has to refuse each
 * wrong program because of an error in the source on exactly those lines, and no right one because of an error in the
 * source. A right program that we refuse for another reason counts apart: that is a gap, and no lie about the program.
 * known.txt beside the first file names the programs that are not right yet, with the verdict: one that gets worse, and one
 * that is not named, ends the run with 1.
 */
#define _DARWIN_C_SOURCE
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

typedef struct Text { char *at; size_t size, room; } Text;
enum { IN_5 = 1, IN_6 = 2 };                          /* language modes */
typedef struct Line { char *file; unsigned line; char *id; unsigned modes; } Line;
typedef struct Case {
    char *name, *group;
    struct { char *name; Text text; } *files;
    size_t file_count;
    Line *errors;
    size_t error_count;
    const char *verdict;
    Text what;
} Case;
typedef struct Options {
    const char *rapidc, *table, *image, *mode, *sdk;
    unsigned jobs;
    bool record, verbose;
} Options;

static void *grow(void *old, size_t count, size_t size) {
    if (count & (count - 1)) return old;
    void *more = realloc(old, (count ? count * 2 : 1) * size);
    if (!more) abort();
    return more;
}

static void add(Text *t, const char *fmt, ...) {
    va_list ap, again;
    va_start(ap, fmt);
    va_copy(again, ap);
    int n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (n < 0) abort();
    if (t->size + (size_t)n + 1 > t->room) {
        t->room = (t->size + (size_t)n + 1) * 2;
        if (!(t->at = realloc(t->at, t->room))) abort();
    }
    vsnprintf(t->at + t->size, (size_t)n + 1, fmt, again);
    va_end(again);
    t->size += (size_t)n;
}

static char *read_all(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    Text t = {0};
    add(&t, "%s", "");
    char block[1 << 16];
    size_t n;
    while ((n = fread(block, 1, sizeof block, f))) {
        if (t.size + n + 1 > t.room) {
            t.room = (t.size + n + 1) * 2;
            if (!(t.at = realloc(t.at, t.room))) abort();
        }
        memcpy(t.at + t.size, block, n);
        t.at[t.size += n] = 0;
    }
    fclose(f);
    return t.at;
}

/* ---- The case files ---- */

typedef struct Cases { Case *items; size_t count; } Cases;

/* One error for each line and mode. */
static void add_error(Case *c, const char *file, unsigned line, const char *id, unsigned modes) {
    for (size_t i = 0; i < c->error_count; i++)
        if (c->errors[i].line == line && !strcmp(c->errors[i].file, file)) modes &= ~c->errors[i].modes;
    if (!modes) return;
    for (size_t i = 0; i < c->error_count; i++) {
        if (c->errors[i].line != line || strcmp(c->errors[i].file, file) || strcmp(c->errors[i].id, id)) continue;
        c->errors[i].modes |= modes;
        return;
    }
    c->errors = grow(c->errors, c->error_count, sizeof *c->errors);
    c->errors[c->error_count++] = (Line){strdup(file), line, strdup(id), modes};
}

static unsigned bit_of(const char *mode) { return strcmp(mode, "5") ? IN_6 : IN_5; }

/* To run: only the errors of this mode. To record: those of the other one stay. */
static void take_mode(Cases *all, const Options *o) {
    for (size_t i = 0; i < all->count; i++) {
        Case *c = &all->items[i];
        size_t kept = 0;
        for (size_t k = 0; k < c->error_count; k++) {
            if (o->record) c->errors[k].modes &= ~bit_of(o->mode);
            if (o->record ? c->errors[k].modes != 0 : (c->errors[k].modes & bit_of(o->mode)) != 0) c->errors[kept++] = c->errors[k];
        }
        c->error_count = kept;
    }
}

static bool read_cases(const char *path, Cases *all) {
    char *text = read_all(path);
    if (!text) return false;
    const char *slash = strrchr(path, '/');
    char *group = strdup(slash ? slash + 1 : path);
    char *dot = strrchr(group, '.');
    if (dot) *dot = 0;
    Case *c = NULL;
    Text *to = NULL;
    for (char *at = text, *next; *at; at = next) {
        next = strchr(at, '\n');
        if (next) *next++ = 0;
        else next = at + strlen(at);
        if (!strncmp(at, "=== ", 4)) {
            char *file = strchr(at + 4, '/');
            if (file) *file++ = 0;
            if (!c || strcmp(c->name, at + 4) || c->group != group) {
                all->items = grow(all->items, all->count, sizeof *all->items);
                c = &all->items[all->count++];
                *c = (Case){.name = strdup(at + 4), .group = group};
            }
            c->files = grow(c->files, c->file_count, sizeof *c->files);
            c->files[c->file_count].name = strdup(file ? file : "a.swift");
            to = &c->files[c->file_count++].text;
            *to = (Text){0};
        } else if (c && (!strncmp(at, "--- ", 4) || !strncmp(at, "---5 ", 5) || !strncmp(at, "---6 ", 5))) {
            char file[256], id[256] = "";
            unsigned line = 0;
            if (sscanf(strchr(at, ' ') + 1, "%255[^:]:%u %255s", file, &line, id) < 2) return false;
            add_error(c, file, line, id, at[3] == '5' ? IN_5 : at[3] == '6' ? IN_6 : IN_5 | IN_6);
        } else if (to) {
            add(to, "%s\n", at);
        }
    }
    free(text);
    return true;
}

static bool write_cases(const char *path, const Cases *all, const char *group) {
    FILE *f = fopen(path, "wb");
    if (!f) return false;
    for (size_t i = 0; i < all->count; i++) {
        const Case *c = &all->items[i];
        if (strcmp(c->group, group)) continue;
        for (size_t k = 0; k < c->file_count; k++) {
            bool plain = c->file_count == 1 && !strcmp(c->files[k].name, "a.swift");
            fprintf(f, plain ? "=== %s\n" : "=== %s/%s\n", c->name, c->files[k].name);
            if (c->files[k].text.at) fputs(c->files[k].text.at, f);
        }
        for (size_t k = 0; k < c->error_count; k++)
            fprintf(f, "---%s %s:%u %s\n", c->errors[k].modes == IN_5 ? "5" : c->errors[k].modes == IN_6 ? "6" : "", c->errors[k].file, c->errors[k].line,
                    c->errors[k].id);
    }
    return !fclose(f);
}

/* ---- Running ---- */

static char work[1024];

static char *path_of(const Case *c, const char *file) {
    char *path = NULL;
    if (asprintf(&path, "%s/%s~%s/%s", work, c->group, c->name, file) < 0) abort();
    return path;
}

/* In the child: everything it says goes to `log`; a run that hangs ends by itself. */
static void run_here(char *const argv[], const char *log) {
    int fd = open(log, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) _exit(98);
    dup2(fd, 1);
    dup2(fd, 2);
    alarm(60);
    execvp(argv[0], argv);
    _exit(99);
}

static pid_t start(const Options *o, const Case *c) {
    char *folder = path_of(c, "");
    mkdir(folder, 0755);
    size_t n = 0;
    char **argv = calloc(c->file_count + 48, sizeof *argv);
    char *batch = path_of(c, "batch.tsv"), *report = NULL, *log = path_of(c, "log");
    if (asprintf(&report, "--one-report=%s", path_of(c, "one.tsv")) < 0) abort();
    FILE *list = fopen(batch, "wb");
    if (!list) abort();
    for (size_t i = 0; i < c->file_count; i++) {
        char *source = path_of(c, c->files[i].name);
        FILE *f = fopen(source, "wb");
        if (!f) abort();
        if (c->files[i].text.at) fputs(c->files[i].text.at, f);
        fclose(f);
        fprintf(list, "%s\t%s.o\n", source, source);
    }
    fclose(list);
    if (o->record) {
        const char *head[] = {"xcrun", "swiftc", "-frontend", "-c", "-module-name", "M", "-swift-version", o->mode, "-sdk", o->sdk,
                              "-target", "arm64-apple-macosx14.0", "-debug-diagnostic-names", "-diagnostic-style=llvm",
                              "-no-color-diagnostics", "-o", "/dev/null"};
        for (size_t i = 0; i < sizeof head / sizeof *head; i++) argv[n++] = (char *)(uintptr_t)head[i];
        for (size_t i = 0; i < c->file_count; i++) argv[n++] = path_of(c, c->files[i].name);
    } else {
        const char *head[] = {o->rapidc, "--batch", batch, "--target", "macos", "--minos", "14.0", "--sdk", "27.0", "--module-name", "M",
                              "-enable-testing", "--sdk-table", o->table, "--sdk-image", o->image, "-swift-version", o->mode, "-sdk",
                              o->sdk, "--one=only", "--one-open=all", report};
        for (size_t i = 0; i < sizeof head / sizeof *head; i++) argv[n++] = (char *)(uintptr_t)head[i];
    }
    bool script = false;
    for (size_t i = 0; i < c->file_count; i++) script = script || !strcmp(c->files[i].name, "main.swift");
    if (!script) argv[n++] = (char *)(uintptr_t)"-parse-as-library";
    pid_t pid = fork();
    if (!pid) run_here(argv, log);
    return pid;
}

/* Stock says "path/a.swift:2:5: error: text [id]"; an error inside the text of a macro has no line of ours. */
static void read_stock(Case *c, int status, unsigned mode) {
    bool any = false;
    char *log = read_all(path_of(c, "log"));
    if (WIFSIGNALED(status) || !log || strstr(log, "Stack dump")) {
        c->verdict = "stock-died";
        return;
    }
    for (char *at = log, *next; *at; at = next) {
        next = strchr(at, '\n');
        if (next) *next++ = 0;
        else next = at + strlen(at);
        char *error = strstr(at, ": error: ");
        if (!error) continue;
        for (size_t i = 0; i < c->file_count; i++) {
            char *file = path_of(c, c->files[i].name);
            size_t size = strlen(file);
            if (strncmp(at, file, size) || at[size] != ':') continue;
            char id[256] = "?";
            for (char *b = error; (b = strstr(b, " [")); b++) {
                char word[256];
                if (sscanf(b + 2, "%255[A-Za-z0-9_]", word) == 1 && b[2 + strlen(word)] == ']') strcpy(id, word);
            }
            add_error(c, c->files[i].name, (unsigned)strtoul(at + size + 1, NULL, 10), id, mode);
            any = true;
        }
    }
    c->verdict = any || !WEXITSTATUS(status) ? "recorded" : "stock-failed";
}

/* An error in the source, by the third field; the tree builder passes on what the checker says about a body. */
static void read_ours(Case *c, int status) {
    if (WIFSIGNALED(status) || WEXITSTATUS(status) > 1) {
        c->verdict = "crash";
        return;
    }
    bool *hit = calloc(c->error_count + 1, sizeof *hit), *said_so = calloc(c->error_count + 1, sizeof *said_so);
    size_t written = 0, found = 0, extra = 0, other = 0, other_id = 0;
    char *report = read_all(path_of(c, "one.tsv"));
    for (char *at = report, *next; at && *at; at = next) {
        next = strchr(at, '\n');
        if (next) *next++ = 0;
        else next = at + strlen(at);
        char *field[8] = {at};
        size_t n = 1;
        for (char *p = at; *p && n < 8; p++)
            if (*p == '\t') { *p = 0; field[n++] = p + 1; }
        if (n < 8 || !isdigit((unsigned char)*field[0])) continue;
        size_t file = strtoul(field[0], NULL, 10);
        if (file >= c->file_count) continue;
        if (!strcmp(field[1], "file")) {
            written += !strcmp(field[2], "written");
            continue;
        }
        const char *said = strstr(field[7], "the checker reports an error: ");
        const unsigned line = (unsigned)strtoul(field[4], NULL, 10);
        if (strcmp(field[2], "source") && !said) {
            if (!strstr(field[7], "another file")) add(&c->what, " {%s:%u %s/%s %s}", c->files[file].name, line, field[1], field[2], field[7]);
            other++;
            continue;
        }
        bool expected = false;
        for (size_t i = 0; i < c->error_count; i++) {
            if (c->errors[i].line != line || strcmp(c->errors[i].file, c->files[file].name)) continue;
            found += !hit[i];
            hit[i] = expected = true;
            const char *id = strrchr(field[7], '[');
            const size_t size = strlen(c->errors[i].id);
            said_so[i] |= !id || id[strlen(id) - 1] != ']' || (strlen(id) == size + 2 && !strncmp(id + 1, c->errors[i].id, size));
        }
        extra += !expected;
        add(&c->what, " %s%s:%u %s", expected ? "" : "EXTRA ", c->files[file].name, line, said ? said + 30 : field[7]);
    }
    for (size_t i = 0; i < c->error_count; i++) other_id += hit[i] && !said_so[i];     /* the recording has one error for each line */
    if (!c->error_count) c->verdict = extra ? "false-error" : written == c->file_count ? "right" : "gap";
    else if (written == c->file_count) c->verdict = "accepted";
    else if (found == c->error_count && !extra) c->verdict = other_id ? "other-id" : "right";
    else c->verdict = found ? "partly" : extra ? "other-line" : other ? "other-reason" : "silent";
    free(hit);
    free(said_so);
    free(report);
}

static void run_all(const Options *o, Cases *all) {
    pid_t *pids = calloc(all->count + 1, sizeof *pids);
    size_t next = 0, done = 0;
    while (done < all->count) {
        while (next < all->count && next - done < o->jobs) {
            pids[next] = start(o, &all->items[next]);
            next++;
        }
        int status = 0;
        pid_t pid = wait(&status);
        if (pid < 0) break;
        for (size_t i = 0; i < next; i++) {
            if (pids[i] != pid) continue;
            if (o->record) read_stock(&all->items[i], status, bit_of(o->mode));
            else read_ours(&all->items[i], status);
            done++;
        }
    }
    free(pids);
}

/* ---- What is known ---- */

/* The later, the worse. */
static int rank(const char *verdict) {
    static const char *const order[] = {"right", "other-id", "partly", "gap", "other-line", "other-reason", "silent", "accepted", "false-error", "crash"};
    for (size_t i = 0; i < sizeof order / sizeof *order; i++)
        if (!strcmp(order[i], verdict)) return (int)i;
    return 99;
}

static int compare_known(const char *first, const Cases *all, const Options *o) {
    char path[1100], group[256], name[256], verdict[64];
    const char *slash = strrchr(first, '/');
    snprintf(path, sizeof path, "%.*sknown%s.txt", slash ? (int)(slash - first + 1) : 0, first, strcmp(o->mode, "5") ? "" : "-5");
    FILE *f = fopen(path, "rb");
    int worse = 0;
    char *known = calloc(all->count + 1, 1);
    while (f && fscanf(f, "%63s %255s %255s", verdict, group, name) == 3)
        for (size_t i = 0; i < all->count; i++)
            if (!strcmp(all->items[i].name, name) && !strcmp(all->items[i].group, group)) known[i] = (char)rank(verdict);
    if (f) fclose(f);
    for (size_t i = 0; i < all->count; i++) {
        const Case *c = &all->items[i];
        if (rank(c->verdict) > known[i]) {
            printf("WORSE %s %s %s |%s\n", c->verdict, c->group, c->name, c->what.at ? c->what.at : "");
            worse++;
        }
        if (o->verbose && strcmp(c->verdict, "right")) {
            printf("%s %s %s | stock:", c->verdict, c->group, c->name);
            for (size_t k = 0; k < c->error_count; k++) printf(" %s:%u %s", c->errors[k].file, c->errors[k].line, c->errors[k].id);
            printf(" | ours:%s\n", c->what.at ? c->what.at : "");
        }
    }
    return worse;
}

static void print_sums(const Cases *all) {
    const char *seen[32];
    size_t count[32] = {0}, kinds = 0;
    for (size_t i = 0; i < all->count; i++) {
        size_t k = 0;
        while (k < kinds && strcmp(seen[k], all->items[i].verdict)) k++;
        if (k == kinds) seen[kinds++] = all->items[i].verdict;
        count[k]++;
    }
    printf("WRONG_PROGRAMS cases=%zu", all->count);
    for (size_t k = 0; k < kinds; k++) printf(" %s=%zu", seen[k], count[k]);
    printf("\n");
}

int main(int argc, char **argv) {
    Options o = {.mode = "6", .jobs = 6};
    Cases all = {0};
    const char *files[256];
    size_t file_count = 0;
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i], *value = i + 1 < argc ? argv[i + 1] : NULL;
        if (!strcmp(a, "--record")) o.record = true;
        else if (!strcmp(a, "-v")) o.verbose = true;
        else if (!strcmp(a, "--rapidc") && value) o.rapidc = argv[++i];
        else if (!strcmp(a, "--sdk-table") && value) o.table = argv[++i];
        else if (!strcmp(a, "--sdk-image") && value) o.image = argv[++i];
        else if (!strcmp(a, "--mode") && value) o.mode = argv[++i];
        else if (!strcmp(a, "--jobs") && value) o.jobs = (unsigned)strtoul(argv[++i], NULL, 10);
        else if (*a != '-' && file_count < 256) files[file_count++] = a;
        else { fprintf(stderr, "wrong_programs: what is %s?\n", a); return 2; }
    }
    if (!file_count || !o.jobs || (!o.record && (!o.rapidc || !o.table || !o.image))) {
        fprintf(stderr, "usage: wrong_programs --rapidc PATH --sdk-table FILE --sdk-image FILE [--mode 5|6] [--record] [-v] FILE.txt ...\n");
        return 2;
    }
    for (size_t i = 0; i < file_count; i++)
        if (!read_cases(files[i], &all)) { fprintf(stderr, "wrong_programs: cannot read %s\n", files[i]); return 2; }
    FILE *sdk = popen("xcrun --sdk macosx --show-sdk-path", "r");
    static char sdk_path[1024];
    if (!sdk || !fgets(sdk_path, sizeof sdk_path, sdk)) return 2;
    pclose(sdk);
    sdk_path[strcspn(sdk_path, "\n")] = 0;
    o.sdk = sdk_path;
    const char *temporary = getenv("TMPDIR");
    snprintf(work, sizeof work, "%s/wrong_programs.XXXXXX", temporary ? temporary : "/tmp");
    if (!mkdtemp(work)) return 2;
    take_mode(&all, &o);
    run_all(&o, &all);
    int worse = 0;
    if (o.record) {
        for (size_t i = 0; i < all.count; i++)
            if (strcmp(all.items[i].verdict, "recorded")) {
                printf("%s %s %s: %s\n", all.items[i].verdict, all.items[i].group, all.items[i].name, path_of(&all.items[i], "log"));
                worse++;
            }
        for (size_t i = 0; i < file_count; i++) {
            const char *slash = strrchr(files[i], '/');
            char group[256];
            snprintf(group, sizeof group, "%s", slash ? slash + 1 : files[i]);
            char *dot = strrchr(group, '.');
            if (dot) *dot = 0;
            if (!write_cases(files[i], &all, group)) return 2;
        }
    } else {
        worse = compare_known(files[0], &all, &o);
    }
    print_sums(&all);
    if (!worse) {
        char remove[1100];
        snprintf(remove, sizeof remove, "rm -rf '%s'", work);
        if (system(remove)) return 2;
    }
    return worse ? 1 : 0;
}
