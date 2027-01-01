/*
 * one_report: adds up the reports of the one general path (--one-report, format in one/pipe_report.c).
 *
 *   one_report [--top <n>] [--not-closed] [--tested <report>]... <report>...
 *
 * Says how many files pass, what the stages cost, and which obstacle stands in how many files. `alone` counts the files
 * in which nothing else does: work on the obstacle with the highest number there. --not-closed leaves out refusals that
 * only say that a capability has not been opened yet. Then the pairs of capabilities that files use together, but no
 * file of a --tested report that was written does. A report must come from one compiler run at a time.
 */
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { FIELDS = 8 };

static void *must(void *p) {
    if (p) return p;
    fprintf(stderr, "one_report: out of memory\n");
    exit(2);
}

/* Room for one more item in a list of `count` items. */
static void *grow(void *items, size_t count, size_t *cap, size_t size) {
    if (count < *cap) return items;
    size_t more = *cap ? *cap * 2 : 64;
    items = must(realloc(items, more * size));
    memset((char *)items + *cap * size, 0, (more - *cap) * size);
    *cap = more;
    return items;
}

/* ---- Texts, each with a number from 1 on ---- */

typedef struct Names {
    char **items;
    size_t count, cap;
    uint32_t *slots;
    size_t slot_count;
} Names;

static size_t slot_of(const Names *n, const char *text) {
    uint64_t hash = 1469598103934665603u;
    for (const char *c = text; *c; c++) hash = (hash ^ (unsigned char)*c) * 1099511628211u;
    size_t at = (size_t)(hash & (n->slot_count - 1));
    while (n->slots[at] && strcmp(n->items[n->slots[at]], text)) at = (at + 1) & (n->slot_count - 1);
    return at;
}

static uint32_t number_of(Names *n, const char *text) {
    if (n->count * 2 >= n->slot_count) {
        free(n->slots);
        n->slot_count = n->slot_count ? n->slot_count * 2 : 256;
        n->slots = must(calloc(n->slot_count, sizeof(*n->slots)));
        for (uint32_t i = 1; i <= n->count; i++) n->slots[slot_of(n, n->items[i])] = i;
    }
    size_t at = slot_of(n, text);
    if (n->slots[at]) return n->slots[at];
    n->count++;
    n->items = grow(n->items, n->count, &n->cap, sizeof(*n->items));
    size_t size = strlen(text) + 1;
    n->items[n->count] = memcpy(must(malloc(size)), text, size);
    return n->slots[at] = (uint32_t)n->count;
}

static void free_names(Names *n) {
    for (size_t i = 1; i <= n->count; i++) free(n->items[i]);
    free(n->items);
    free(n->slots);
}

/* ---- What was read ---- */

/* PIPE_OTHER_FILE of one/pipe_run.h: the obstacle is in the other file, and is counted there. */
#define OTHER_FILE "another file of the module is not complete"

typedef struct Obstacle {
    size_t files, alone, places;
    size_t last_file;                  /* the last one it was counted for */
} Obstacle;

typedef struct Obstacles {
    Names names;
    Obstacle *items;                   /* by number */
    size_t cap;
} Obstacles;

typedef struct List { uint32_t *items; size_t count, cap; } List;

typedef struct File {
    List caps;
    bool tested;
} File;

typedef struct Report {
    Names caps, stages, results;
    uint64_t *micros;                  /* by stage */
    size_t micros_cap;
    size_t *by_result, by_result_cap;
    File *files;
    size_t file_count, file_cap;
    size_t shown_files, modules, waiting;
    uint64_t lines;
    Obstacles by_cap, by_reason, mistakes;
    bool not_closed;
} Report;

/* How many different obstacles the file has whose lines are being read, and the last one of each kind. */
typedef struct Current { size_t caps, reasons; uint32_t cap, reason; } Current;

static void add_once(List *list, uint32_t number) {
    for (size_t i = 0; i < list->count; i++)
        if (list->items[i] == number) return;
    list->items = grow(list->items, list->count, &list->cap, sizeof(*list->items));
    list->items[list->count++] = number;
}

/* `different` counts it if the file did not have it yet. */
static uint32_t count_obstacle(Obstacles *o, const char *name, size_t file, size_t *different) {
    uint32_t number = number_of(&o->names, name);
    while (number >= o->cap) o->items = grow(o->items, o->cap, &o->cap, sizeof(*o->items));
    Obstacle *item = &o->items[number];
    item->places++;
    if (item->last_file != file) {
        item->files++;
        ++*different;
    }
    item->last_file = file;
    return number;
}

static void end_file(Report *r, Current *c) {
    if (c->caps == 1) r->by_cap.items[c->cap].alone++;
    if (c->reasons == 1) r->by_reason.items[c->reason].alone++;
    c->caps = c->reasons = 0;
}

static void add_times(Report *r, char *text) {
    for (char *rest = text, *item; (item = strsep(&rest, " ")) != NULL;) {
        char *equals = strchr(item, '=');
        if (!equals) continue;
        *equals = '\0';
        uint32_t stage = number_of(&r->stages, item);
        while (stage >= r->micros_cap)
            r->micros = grow(r->micros, r->micros_cap, &r->micros_cap, sizeof(*r->micros));
        r->micros[stage] += strtoull(equals + 1, NULL, 10);
    }
}

static void read_file_line(Report *r, char *field[FIELDS], bool tested) {
    r->files = grow(r->files, r->file_count, &r->file_cap, sizeof(*r->files));
    File *f = &r->files[r->file_count++];
    f->tested = tested && !strcmp(field[2], "written");
    if (strcmp(field[3], "-"))
        for (char *rest = field[3], *cap; (cap = strsep(&rest, ",")) != NULL;) add_once(&f->caps, number_of(&r->caps, cap));
    if (tested) return;
    r->shown_files++;
    r->lines += strtoull(field[4], NULL, 10);
    uint32_t result = number_of(&r->results, field[2]);
    while (result >= r->by_result_cap)
        r->by_result = grow(r->by_result, r->by_result_cap, &r->by_result_cap, sizeof(*r->by_result));
    r->by_result[result]++;
    add_times(r, field[7]);
}

static void read_refusal(Report *r, char *field[FIELDS], Current *c) {
    if (r->not_closed && !strcmp(field[2], "closed")) return;
    if (!strcmp(field[7], OTHER_FILE)) {
        r->waiting++;
        return;
    }
    c->cap = count_obstacle(&r->by_cap, field[3], r->file_count, &c->caps);
    size_t size = strlen(field[1]) + strlen(field[2]) + strlen(field[3]) + strlen(field[6]) + strlen(field[7]) + 16;
    char *name = must(malloc(size));
    snprintf(name, size, "%s, %s, %s: %s", field[1], field[2], field[3], field[7]);
    c->reason = count_obstacle(&r->by_reason, name, r->file_count, &c->reasons);
    if (!strcmp(field[2], "bug")) {
        snprintf(name, size, "%s, %s, %s: %s", field[1], field[6], field[3], field[7]);
        size_t unused = 0;
        (void)count_obstacle(&r->mistakes, name, r->file_count, &unused);
    }
    free(name);
}

static bool split(char *line, char *field[FIELDS]) {
    for (int i = 0; i < FIELDS; i++) {
        field[i] = line;
        if (i == FIELDS - 1) return !strchr(line, '\t');
        line = strchr(line, '\t');
        if (!line) return false;
        *line++ = '\0';
    }
    return false;
}

static bool read_report(Report *r, const char *path, bool tested) {
    FILE *f = fopen(path, "r");
    if (!f) {
        fprintf(stderr, "one_report: %s: %s\n", path, strerror(errno));
        return false;
    }
    Current current = {0};
    char *line = NULL;
    size_t cap = 0, number = 0;
    bool ok = true, in_file = false;
    for (ssize_t length; ok && (length = getline(&line, &cap, f)) > 0;) {
        number++;
        if (line[length - 1] == '\n') line[length - 1] = '\0';
        char *field[FIELDS];
        ok = split(line, field);
        if (!ok) break;
        if (!strcmp(field[1], "module")) {
            in_file = false;
            if (tested) continue;
            r->modules++;
            add_times(r, field[7]);
        } else if (!strcmp(field[1], "file")) {
            end_file(r, &current);
            read_file_line(r, field, tested);
            in_file = true;
        } else if (!tested) {
            ok = in_file;              /* a refusal belongs to the file line above it */
            if (ok) read_refusal(r, field, &current);
        }
    }
    if (!ok) fprintf(stderr, "one_report: %s:%zu: not a line of a report\n", path, number);
    end_file(r, &current);
    free(line);
    fclose(f);
    return ok;
}

/* ---- What is shown ---- */

typedef struct Row { size_t first, second; const char *name, *other; } Row;

static int by_numbers(const void *a, const void *b) {
    const Row *x = a, *y = b;
    if (x->first != y->first) return x->first < y->first ? 1 : -1;
    if (x->second != y->second) return x->second < y->second ? 1 : -1;
    int order = strcmp(x->name, y->name);
    return order || !x->other ? order : strcmp(x->other, y->other);
}

static void show_obstacles(const char *title, const Obstacles *o, size_t top) {
    size_t count = o->names.count;
    if (!count) return;
    Row *rows = must(calloc(count, sizeof(*rows)));
    for (size_t i = 0; i < count; i++)
        rows[i] = (Row){o->items[i + 1].alone, o->items[i + 1].files, o->names.items[i + 1], NULL};
    qsort(rows, count, sizeof(*rows), by_numbers);
    printf("\n%s\n  alone  files\n", title);
    for (size_t i = 0; i < count && i < top; i++) printf("%7zu%7zu  %s\n", rows[i].first, rows[i].second, rows[i].name);
    if (count > top) printf("  and %zu more\n", count - top);
    free(rows);
}

static void show_mistakes(const Obstacles *o) {
    if (!o->names.count) return;
    printf("\nmistakes of the new path itself\n places  files\n");
    for (size_t i = 1; i <= o->names.count; i++)
        printf("%7zu%7zu  %s\n", o->items[i].places, o->items[i].files, o->names.items[i]);
}

static void show_summary(const Report *r) {
    printf("%zu files, %llu lines, %zu modules\n", r->shown_files, (unsigned long long)r->lines, r->modules);
    for (size_t i = 1; i <= r->results.count; i++) printf("%7zu %s\n", r->by_result[i], r->results.items[i]);
    if (r->waiting) printf("%7zu of them wait for another file of their module\n", r->waiting);
    if (!r->shown_files) return;
    uint64_t all = 0;
    printf("\ntime, in microseconds\n     per file  per 1,000 lines\n");
    double files = (double)r->shown_files, thousands = r->lines ? (double)r->lines / 1000.0 : 1.0;
    for (size_t i = 1; i <= r->stages.count; i++) {
        all += r->micros[i];
        printf("%13.0f%17.0f  %s\n", (double)r->micros[i] / files, (double)r->micros[i] / thousands, r->stages.items[i]);
    }
    printf("%13.0f%17.0f  all\n", (double)all / files, (double)all / thousands);
}

static void show_pairs(const Report *r, size_t top) {
    size_t n = r->caps.count + 1, untested = 0, all = 0;
    size_t *used = must(calloc(n * n, sizeof(*used)));
    bool *tested = must(calloc(n * n, sizeof(*tested)));
    for (size_t f = 0; f < r->file_count; f++) {
        const File *file = &r->files[f];
        for (size_t i = 0; i < file->caps.count; i++) {
            for (size_t j = 0; j < i; j++) {
                uint32_t a = file->caps.items[i], b = file->caps.items[j];
                size_t at = a < b ? a * n + b : b * n + a;
                if (file->tested) tested[at] = true;
                else used[at]++;
            }
        }
    }
    Row *rows = must(calloc(n * n, sizeof(*rows)));
    for (size_t at = 0; at < n * n; at++) {
        if (!used[at]) continue;
        all++;
        if (!tested[at]) rows[untested++] = (Row){used[at], 0, r->caps.items[at / n], r->caps.items[at % n]};
    }
    qsort(rows, untested, sizeof(*rows), by_numbers);
    if (all) printf("\npairs of capabilities: %zu used together, %zu of them in no tested file\n", all, untested);
    for (size_t i = 0; i < untested && i < top; i++) printf("%7zu  %s, %s\n", rows[i].first, rows[i].name, rows[i].other);
    if (untested > top) printf("  and %zu more\n", untested - top);
    free(rows);
    free(tested);
    free(used);
}

static void free_obstacles(Obstacles *o) {
    free_names(&o->names);
    free(o->items);
}

static void free_report(Report *r) {
    for (size_t i = 0; i < r->file_count; i++) free(r->files[i].caps.items);
    free(r->files);
    free(r->micros);
    free(r->by_result);
    free_names(&r->caps);
    free_names(&r->stages);
    free_names(&r->results);
    free_obstacles(&r->by_cap);
    free_obstacles(&r->by_reason);
    free_obstacles(&r->mistakes);
}

static int usage(void) {
    fprintf(stderr, "usage: one_report [--top <n>] [--not-closed] [--tested <report>]... <report>...\n");
    return 2;
}

int main(int argc, char **argv) {
    Report r = {0};
    size_t top = 20;
    bool ok = true;
    int reports = 0;
    for (int i = 1; i < argc; i++)
        if (!strcmp(argv[i], "--not-closed")) r.not_closed = true;
    for (int i = 1; ok && i < argc; i++) {
        bool has_value = i + 1 < argc;
        if (!strcmp(argv[i], "--not-closed")) continue;
        if (!strcmp(argv[i], "--top") && has_value) top = strtoull(argv[++i], NULL, 10);
        else if (!strcmp(argv[i], "--tested") && has_value) ok = read_report(&r, argv[++i], true);
        else if (argv[i][0] == '-') return free_report(&r), usage();
        else ok = read_report(&r, argv[i], false), reports++;
    }
    if (ok && !reports) return free_report(&r), usage();
    if (ok) {
        show_summary(&r);
        show_mistakes(&r.mistakes);
        show_obstacles("obstacles by capability", &r.by_cap, top);
        show_obstacles("obstacles by reason", &r.by_reason, top);
        show_pairs(&r, top);
    }
    free_report(&r);
    return ok ? 0 : 1;
}
