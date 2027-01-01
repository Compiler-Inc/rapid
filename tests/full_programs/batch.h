/* Evidence for one invocation. A batch can succeed while refusing individual files.
 * Its stdout names the files. The pipeline report indexes the same files in manifest
 * order, but its workers need not finish in that order. Require agreement with disk. */
typedef enum { BLOCKED, WRITTEN, DECLINED, MISSING, UNACCOUNTED, FILE_STATES } FileState;
static const char *const file_state[] = { "blocked", "written", "refused", "missing", "unknown" };

typedef struct {
    FileState batch, report;
    const char *why;
    Args source_lines;
} Evidence;

typedef struct { unsigned char bytes[CC_SHA256_DIGEST_LENGTH]; } Digest;

/* A worker for a later module can rewrite an earlier output. Remember the
 * actual bytes as soon as the producing invocation has finished. */
static bool digest(const char *path, Digest *d) {
    int fd = open(path, O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return false;
    struct stat st;
    if (fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_nlink != 1 || st.st_size <= 0) return close(fd), false;
    CC_SHA256_CTX ctx;
    CC_SHA256_Init(&ctx);
    off_t total = 0;
    unsigned char bytes[16384];
    for (;;) {
        ssize_t n = read(fd, bytes, sizeof bytes);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) {
            close(fd);
            CC_SHA256_Final(d->bytes, &ctx);
            return n == 0 && total == st.st_size;
        }
        CC_SHA256_Update(&ctx, bytes, (CC_LONG)n);
        total += n;
    }
}

static bool unchanged(const char *path, const Digest *before) {
    Digest after;
    return digest(path, &after) && !memcmp(before->bytes, after.bytes, sizeof after.bytes);
}

static bool regular(const char *path) {
    struct stat st;
    return !lstat(path, &st) && S_ISREG(st.st_mode) && st.st_size > 0;
}

static bool object_file(const char *path) {
    if (!regular(path)) return false;
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    struct mach_header_64 h;
    ssize_t got = read(fd, &h, sizeof h);
    close(fd);
    return got == sizeof h && h.magic == MH_MAGIC_64 && h.filetype == MH_OBJECT && h.cputype == CPU_TYPE_ARM64;
}

/* A number with a trailing letter must not select a real input. */
static int ordinal(const char *s, int limit) {
    if (!s || !*s || s[strspn(s, "0123456789")]) return -1;
    long n = strtol(s, NULL, 10);
    return n < limit ? (int)n : -1;
}

static int batch_status(Case *c, int k, Run r, Evidence *ev) {
    int first = c->module[k].first, end = first + c->module[k].count;
    if (strlen(r.out) != r.out_len) return 1;
    int unknown = 0;
    for (char *rest = r.out; rest && *rest;) {
        char *row = strsep(&rest, "\n"), *kind = strsep(&row, "\t"), *name = strsep(&row, "\t");
        int i = first;
        while (name && i < end && strcmp(c->source[i], name)) i++;
        if (!name || i == end || ev[i].batch) {
            unknown++;
            if (name && i != end) ev[i].batch = UNACCOUNTED;
        } else if (!strcmp(kind, "OK") && !row) {
            ev[i].batch = WRITTEN;
        } else if (!strcmp(kind, "FALLBACK") && row && *row) {
            ev[i].batch = DECLINED;
            ev[i].why = row;
        } else {
            ev[i].batch = UNACCOUNTED;
            unknown++;
        }
    }
    return unknown;
}

/* See one/pipe_report.c. Validate the report even for a module whose compiler
 * returned success, so a missing or stale report can never certify the path. */
static int pipeline_status(Case *c, int k, const char *path, Evidence *ev) {
    int first = c->module[k].first, count = c->module[k].count;
    size_t size = 0;
    char *rest = regular(path) ? read_file(&c->arena, path, &size) : NULL;
    if (!rest || strlen(rest) != size) return 1;
    int unknown = 0, modules = 0;
    while (rest && *rest) {
        char *row = strsep(&rest, "\n"), *columns[8];
        for (int i = 0; i < 8; i++) columns[i] = strsep(&row, "\t");
        if (!columns[7] || row) {
            unknown++;
            continue;
        }
        if (!strcmp(columns[1], "module")) {
            if (strcmp(columns[0], "-") || ordinal(columns[2], count + 1) != count) unknown++;
            modules++;
            continue;
        }
        int n = ordinal(columns[0], count);
        if (n < 0) {
            unknown++;
            continue;
        }
        Evidence *e = &ev[first + n];
        if (strcmp(columns[1], "file")) {
            /* A refusal detail is never a substitute for a file verdict. */
            if (e->report != DECLINED && e->report != UNACCOUNTED) unknown++;
            if (!strcmp(columns[2], "source")) add_arg(&c->arena, &e->source_lines, columns[4]);
            continue;
        }
        if (e->report) e->report = UNACCOUNTED;
        else if (!strcmp(columns[2], "written")) e->report = WRITTEN;
        else if (!strcmp(columns[2], "refused")) e->report = DECLINED;
        else e->report = UNACCOUNTED;
        if (e->report == UNACCOUNTED) unknown++;
    }
    return unknown + (modules != 1);
}

static FileState file_evidence(Case *c, int i, const Evidence *e, Digest *hash) {
    struct stat st;
    bool present = !lstat(c->ours[i], &st);
    if (e->batch == WRITTEN && e->report == WRITTEN) {
        if (present && object_file(c->ours[i]) && digest(c->ours[i], hash)) return WRITTEN;
        c->refusal[i] = present ? "invalid object" : "promised object absent";
        return MISSING;
    }
    if (e->batch == DECLINED && e->report == DECLINED && !present && errno == ENOENT) {
        c->refusal[i] = e->why;
        return DECLINED;
    }
    c->refusal[i] = text(&c->arena, "batch=%s report=%s object=%s%s%s",
                         e->batch ? file_state[e->batch] : "absent", e->report ? file_state[e->report] : "absent",
                         present ? "present" : "absent", e->why ? " " : "", e->why ? e->why : "");
    return UNACCOUNTED;
}

/* All candidate artifacts live in fresh, disjoint module directories. No
 * directory scan supplies the linker with inputs. Extra outputs are errors. */
static int unexpected_files(Case *c, int k, const char *folder, const char *image) {
    size_t count;
    char **names = list_dir(&c->arena, folder, "", &count);
    int unknown = 0;
    for (size_t n = 0; n < count; n++) {
        if (!ends_in(names[n], ".o") && !ends_in(names[n], ".image")) continue;
        const char *path = text(&c->arena, "%s/%s", folder, names[n]);
        if (image && !strcmp(path, image)) continue;
        int i = c->module[k].first, end = i + c->module[k].count;
        while (i < end && strcmp(path, c->ours[i])) i++;
        if (i == end) unknown++;
    }
    return unknown;
}

static const char *dependency_image(Case *c, int k) {
    return text(&c->arena, "%s/module-%d/module.image", c->work, k);
}

static Run compile_batch(Case *c, int k, const char *folder, const char *image, const char *report_path) {
    Arena *a = &c->arena;
    const char *spec = text(a, "%s/batch.tsv", folder);
    Buffer batch = {0};
    int first = c->module[k].first, end = first + c->module[k].count;
    for (int i = first; i < end; i++) {
        c->ours[i] = text(a, "%s/%d.o", folder, i);
        put(&batch, text(a, "%s\t%s\n", c->source[i], c->ours[i]));
    }
    if (!write_file(spec, batch.data, batch.len)) die("cannot write %s", spec);
    free(batch.data);
    Args args = {0};
    const char *head[] = {opt.rapidc, "--batch", spec, "--target", opt.platform, "--minos", c->minos, "--sdk",
                          opt.sdk_version, "--module-name", c->module[k].name, "-swift-version", opt.swift_version,
                          "-sdk", opt.sdk, "--sdk-image", opt.sdk_image};
    for (size_t i = 0; i < sizeof head / sizeof *head; i++) add_arg(a, &args, head[i]);
    if (!c->module[k].untested) add_arg(a, &args, "-enable-testing");
    if (opt.sdk_table) add_arg(a, &args, "--sdk-table"), add_arg(a, &args, opt.sdk_table);
    add_args(a, &args, &c->module[k].args);
    if (image || (driver_index(c) < 0 && !c->script)) add_arg(a, &args, "-parse-as-library");
    if (image) add_arg(a, &args, "--emit-module-image"), add_arg(a, &args, image);
    for (int j = 0; j < k; j++) add_arg(a, &args, "--module-image"), add_arg(a, &args, dependency_image(c, j));
    add_arg(a, &args, "--one=only");
    add_arg(a, &args, "--one-open=all");
    add_arg(a, &args, text(a, "--one-report=%s", report_path));
    add_arg(a, &args, NULL);
    return run(a, args.items, folder, 300, false);
}
