/*
 * out_file.c: files that appear complete or not at all (out_file.h).
 */
#include "out_file.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* A signal handler reads this list while other threads change it. So nothing in it is ever freed or changed, but for
 * the mark that the file is settled. After a fork the notes of the parent belong to the parent. */
typedef struct OutNote {
    struct OutNote *next;
    pid_t owner;
    atomic_bool settled;
    char temporary[];
} OutNote;

static _Atomic(OutNote *) notes;

void out_remove_unfinished(void) {
    const pid_t me = getpid();
    for (OutNote *n = atomic_load(&notes); n; n = n->next)
        if (n->owner == me && !atomic_load(&n->settled)) unlink(n->temporary);
}

void out_remove_left(const char *path, pid_t ended) {
    char folder[PATH_MAX], prefix[PATH_MAX], left[PATH_MAX];
    const char *slash = strrchr(path, '/'), *name = slash ? slash + 1 : path;
    const int folder_size = slash ? (int)(name - path) : 0;
    const int size = snprintf(prefix, sizeof(prefix), "%s.%ld-", name, (long)ended);
    if (size < 0 || (size_t)size >= sizeof(prefix) || (size_t)folder_size >= sizeof(folder)) return;
    snprintf(folder, sizeof(folder), "%.*s", folder_size, path);
    DIR *d = opendir(folder_size ? folder : ".");
    if (!d) return;
    for (struct dirent *e; (e = readdir(d));) {
        const size_t length = strlen(e->d_name);
        if (length < (size_t)size + 4u || memcmp(e->d_name, prefix, (size_t)size) ||
            strcmp(e->d_name + length - 4u, ".tmp")) continue;
        const int whole = snprintf(left, sizeof(left), "%s%s", folder, e->d_name);
        if (whole > 0 && (size_t)whole < sizeof(left)) unlink(left);
    }
    closedir(d);
}

static bool fail(char *why, size_t why_size, const char *what, const char *path) {
    const int error = errno;
    if (why && why_size) snprintf(why, why_size, "%s '%s': %s", what, path, strerror(error ? error : EIO));
    errno = error;
    return false;
}

/* All folders above `path`, as the stock compiler makes them. */
static bool make_folders(const char *path) {
    char part[PATH_MAX];
    const size_t size = strlen(path);
    if (size >= sizeof(part)) {
        errno = ENAMETOOLONG;
        return false;
    }
    memcpy(part, path, size + 1);
    for (char *at = part + 1; *at; at++) {
        if (*at != '/') continue;
        *at = '\0';
        if (mkdir(part, 0777) && errno != EEXIST) return false;
        *at = '/';
    }
    return true;
}

/* The note is there before the file, so that no moment is left at which a signal would find a file nobody knows. */
static int create_noted(OutFile *f, const char *stem) {
    static atomic_uint serial;
    const size_t size = strlen(stem) + 48u;
    OutNote *n = malloc(sizeof(*n) + size);
    if (!n) return -1;
    n->owner = getpid();
    atomic_init(&n->settled, false);
    snprintf(n->temporary, size, "%s.%ld-%u.tmp", stem, (long)n->owner, atomic_fetch_add(&serial, 1u));
    n->next = atomic_load(&notes);
    while (!atomic_compare_exchange_weak(&notes, &n->next, n)) {}
    f->temporary = n->temporary;
    f->note = n;
    int fd = open(n->temporary, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0666);
    if (fd < 0 && errno == ENOENT && make_folders(n->temporary))
        fd = open(n->temporary, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0666);
    if (fd < 0) atomic_store(&n->settled, true);
    return fd;
}

static bool close_new(int fd) {
    return !close(fd);
}

bool out_open_scratch(OutFile *f, char *why, size_t why_size) {
    const char *folder = getenv("TMPDIR");
    char stem[PATH_MAX];
    if (!folder || !*folder) folder = "/tmp";
    const int size = snprintf(stem, sizeof(stem), "%s/rapidc", folder);
    *f = (OutFile){0};
    if (size < 0 || (size_t)size >= sizeof(stem)) errno = ENAMETOOLONG;
    else {
        const int fd = create_noted(f, stem);
        if (fd >= 0 && close_new(fd)) return true;
    }
    return fail(why, why_size, "cannot create a temporary file in", folder);
}

bool out_open(OutFile *f, const char *path, char *why, size_t why_size) {
    struct stat st;
    if (!stat(path, &st) && !S_ISREG(st.st_mode)) {
        if (S_ISDIR(st.st_mode)) {
            *f = (OutFile){0};
            errno = EISDIR;
            return fail(why, why_size, "cannot write", path);
        }
        if (!out_open_scratch(f, why, why_size)) return false;
        f->path = path;
        f->device = true;
        return true;
    }
    *f = (OutFile){.path = path};
    const int fd = create_noted(f, path);
    return (fd >= 0 && close_new(fd)) || fail(why, why_size, "cannot write", path);
}

static bool write_all(int fd, const void *bytes, size_t size) {
    const char *at = bytes;
    while (size) {
        const ssize_t n = write(fd, at, size < (1u << 30) ? size : 1u << 30);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) {
            if (!n) errno = EIO;
            return false;
        }
        at += n;
        size -= (size_t)n;
    }
    return true;
}

bool out_write(const OutFile *f, const void *bytes, size_t size, char *why, size_t why_size) {
    const int fd = open(f->temporary, O_WRONLY | O_APPEND | O_CLOEXEC);
    bool ok = fd >= 0 && write_all(fd, bytes, size);
    const int error = ok ? 0 : errno;
    if (fd >= 0 && close(fd) && ok) return fail(why, why_size, "cannot write", f->path ? f->path : f->temporary);
    errno = error;
    return ok || fail(why, why_size, "cannot write", f->path ? f->path : f->temporary);
}

static bool copy_to_device(const OutFile *f) {
    char part[1u << 15];
    const int from = open(f->temporary, O_RDONLY | O_CLOEXEC), to = open(f->path, O_WRONLY | O_CLOEXEC);
    ssize_t n = from < 0 || to < 0 ? -1 : 0;
    if (!n)
        while ((n = read(from, part, sizeof(part))) > 0)
            if (!write_all(to, part, (size_t)n)) {
                n = -1;
                break;
            }
    const int error = errno;
    if (from >= 0) close(from);
    if (to >= 0) close(to);
    errno = error;
    return !n;
}

void out_drop(OutFile *f) {
    if (!f->note || atomic_load(&f->note->settled)) return;
    const int error = errno;
    unlink(f->temporary);
    atomic_store(&f->note->settled, true);
    errno = error;
}

bool out_commit(OutFile *f, char *why, size_t why_size) {
    const bool ok = f->device ? copy_to_device(f) : !rename(f->temporary, f->path);
    if (ok && !f->device) atomic_store(&f->note->settled, true);
    out_drop(f);
    return ok || fail(why, why_size, "cannot write", f->path);
}
