/*
 * pipe_report.c: what happened to each file, as lines that tools/one_report.c adds up. Eight fields, tab separated:
 *
 *   -     module  <files>                  -              <lines>  0       -        <stage>=<microseconds> ...
 *   file  file    written|checked|refused|failed   <cap>,<cap>    <lines>  0       -        <stage>=<microseconds> ...
 *   file  stage   why                      <cap>          line     column  place    text
 *
 * The first line stands once in front of the files of a module. `written` in a shadow run: it would have been.
 * `checked` in a survey: the object passed every check, and its bytes were discarded. A file
 * has one line of the second kind and one of the third per refusal. No names and no source text.
 */
#include "pipe_run.h"
#include "module_image.h"

#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <unistd.h>

static uint32_t line_count(const OneInput *in) {
    uint32_t lines = 0;
    const char *at = in->text, *end = at ? at + in->length : NULL;
    while (at < end) {
        const char *newline = memchr(at, '\n', (size_t)(end - at));
        lines++;
        if (!newline) break;
        at = newline + 1;
    }
    return lines;
}

static void add_micros(OneText *t, const uint64_t micros[ONE_STAGE_COUNT]) {
    const char *gap = "";
    for (uint32_t s = 0; s < ONE_STAGE_COUNT; s++) {
        if (!micros[s]) continue;
        one_text(t, "%s%s=%llu", gap, one_stage_name((OneStage)s), (unsigned long long)micros[s]);
        gap = " ";
    }
    one_text(t, "\n");
}

/* A field ends at a tab and a record at a newline, so neither may come from a text. */
static void add_field(OneText *t, const char *text) {
    uint32_t start = t->count;
    one_text(t, "%s", text ? text : "");
    for (uint32_t i = start; i < t->count; i++)
        if ((unsigned char)t->items[i] < ' ') t->items[i] = ' ';
}

static void add_refusal(OneText *t, uint32_t file, const OneRefusal *f) {
    const char *slash = f->place ? strrchr(f->place, '/') : NULL;
    one_text(t, "%u\t%s\t%s\t%s\t%u\t%u\t", file, one_stage_name(f->stage), one_why_name(f->why), one_cap_name(f->cap),
             f->loc.line, f->loc.col);
    add_field(t, slash ? slash + 1 : f->place);
    one_text(t, "\t");
    add_field(t, f->text);
    one_text(t, "\n");
}

static void add_record(OneText *t, const PipeModule *p, const PipeRecord *r) {
    static const char *const results[] = {
        [PIPE_WRITTEN] = "written", [PIPE_REFUSED] = "refused", [PIPE_IO_ERROR] = "failed", [PIPE_WRONG] = "refused"
    };
    bool checked = r->result == PIPE_WRITTEN && module_image_survey(p->m.options);
    one_text(t, "%u\tfile\t%s\t", r->file, checked ? "checked" : results[r->result]);
    const char *gap = "";
    for (uint32_t c = 0; c < ONE_CAP_COUNT; c++) {
        if (!r->cap_used[c]) continue;
        one_text(t, "%s%s", gap, one_cap_name((OneCap)c));
        gap = ",";
    }
    one_text(t, "%s\t%u\t0\t-\t", *gap ? "" : "-", line_count(&p->inputs[r->file]));
    add_micros(t, r->micros);
    for (uint32_t i = 0; i < r->refusals.count; i++) add_refusal(t, r->file, &r->refusals.items[i]);
}

static void add_module(OneText *t, const PipeModule *p) {
    uint32_t lines = 0;
    for (uint32_t i = 0; i < p->m.file_count; i++) lines += line_count(&p->inputs[i]);
    one_text(t, "-\tmodule\t%u\t-\t%u\t0\t-\t", p->m.file_count, lines);
    add_micros(t, p->opening.micros);
}

/* One write, so that the lines of several workers do not mix. */
static bool append(int fd, OneText *t) {
    ssize_t n;
    do n = write(fd, t->items, t->count);
    while (n < 0 && errno == EINTR);
    bool ok = n == (ssize_t)t->count;
    t->count = 0;
    return ok;
}

bool pipe_report_to(OneModule *m, const char *to) {
    PipeModule *p = pipe_module(m);
    int fd = open(to, O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC, 0644);
    if (fd < 0) return false;
    Arena arena;
    arena_init(&arena, 16u * 1024u);
    OneText text = {.arena = &arena};
    bool ok = true;
    if (!p->opening_reported) {
        add_module(&text, p);
        ok = append(fd, &text);
        p->opening_reported = ok;
    }
    for (uint32_t i = 0; ok && i < p->records.count; i++) {
        add_record(&text, p, &p->records.items[i]);
        ok = append(fd, &text);
    }
    if (close(fd)) ok = false;
    arena_free(&arena);
    memset(&p->records, 0, sizeof(p->records));
    arena_reset(&p->record_arena);
    return ok;
}
