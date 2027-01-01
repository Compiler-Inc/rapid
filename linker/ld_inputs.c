/*
 * ld_inputs.c: from what the command line and the objects name to the files that are linked.
 *
 * The search is that of the platform linker. Directories of the command line come before the standard ones, and an
 * absolute directory means the one below -syslibroot if that exists. In each directory a stub or dynamic library
 * comes before an archive; with -search_dylibs_first all directories are searched for a dynamic one first.
 * A library that is not found ends the link. Leaving it out would only move the error to the start of the program.
 */
#include "ld_options.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

static void *need(void *memory) {
    if (memory) return memory;
    fputs("rapid-ld: out of memory\n", stderr);
    exit(LD_EXIT_USAGE);
}

static char *join(const char *a, const char *b, const char *c, const char *d) {
    size_t size = strlen(a) + strlen(b) + strlen(c) + strlen(d) + 1;
    char *path = need(malloc(size));
    snprintf(path, size, "%s%s%s%s", a, b, c, d);
    return path;
}

static bool is_directory(const char *path) {
    struct stat st;
    return !stat(path, &st) && S_ISDIR(st.st_mode);
}

/* Takes the path over. */
static char *if_file(char *path) {
    struct stat st;
    if (!stat(path, &st) && S_ISREG(st.st_mode)) return path;
    free(path);
    return NULL;
}

typedef struct {
    const LdOptions *options;
    LdStrings libraries, frameworks;
} Places;

static void add_place(const LdOptions *o, LdStrings *places, const char *directory, bool standard) {
    const char *root = o->syslibroot;
    if (root && directory[0] == '/') {
        char *below = join(root, directory, "", "");
        if (is_directory(below)) {
            ld_add_string(places, below);
            return;
        }
        free(below);
        if (standard) return; /* the libraries of this machine are not those of the SDK */
    }
    if (is_directory(directory)) ld_add_string(places, directory);
}

/* Objects ask after the command line is read, so the places are found once and kept. */
static const Places *places_of(const LdOptions *o) {
    static Places places;
    if (places.options == o) return &places;
    places.options = o;
    for (size_t i = 0; i < o->library_dirs.count; ++i) add_place(o, &places.libraries, o->library_dirs.data[i], false);
    for (size_t i = 0; i < o->framework_dirs.count; ++i) add_place(o, &places.frameworks, o->framework_dirs.data[i], false);
    if (!o->no_standard_dirs) {
        add_place(o, &places.libraries, "/usr/lib", true);
        add_place(o, &places.libraries, "/usr/local/lib", true);
        add_place(o, &places.frameworks, "/Library/Frameworks", true);
        add_place(o, &places.frameworks, "/System/Library/Frameworks", true);
    }
    return &places;
}

static char *find_library(const LdOptions *o, const char *name) {
    static const char *const endings[] = {".tbd", ".dylib", ".a"};
    const LdStrings *dirs = &places_of(o)->libraries;
    size_t length = strlen(name);
    if (length > 2 && !strcmp(name + length - 2, ".o")) {
        for (size_t d = 0; d < dirs->count; ++d) {
            char *path = if_file(join(dirs->data[d], "/", name, ""));
            if (path) return path;
        }
        return NULL;
    }
    /* Without -search_dylibs_first there is one pass over all endings. */
    int passes = o->dylibs_first ? 2 : 1;
    for (int pass = 0; pass < passes; ++pass) {
        int first = pass ? 2 : 0, last = passes == 2 && !pass ? 2 : 3;
        for (size_t d = 0; d < dirs->count; ++d)
            for (int e = first; e < last; ++e) {
                char *path = if_file(join(dirs->data[d], "/lib", name, endings[e]));
                if (path) return path;
            }
    }
    return NULL;
}

/* Name[,suffix]: the variant with the suffix is preferred. */
static char *find_framework(const LdOptions *o, const char *name) {
    const LdStrings *dirs = &places_of(o)->frameworks;
    const char *comma = strchr(name, ',');
    char *plain = need(strndup(name, comma ? (size_t)(comma - name) : strlen(name))), *path = NULL;
    for (size_t d = 0; d < dirs->count && !path; ++d) {
        char *inside = join(dirs->data[d], "/", plain, ".framework/");
        for (int with = comma ? 1 : 0; with >= 0 && !path; --with) {
            const char *suffix = with ? comma + 1 : "";
            path = if_file(join(inside, plain, suffix, ".tbd"));
            if (!path) path = if_file(join(inside, plain, suffix, ""));
        }
        free(inside);
        if (path) break;
        /* Our own addition: a bundle for several platforms, from which the slice is chosen later. */
        char *bundle = join(dirs->data[d], "/", plain, ".xcframework");
        if (is_directory(bundle)) path = bundle;
        else free(bundle);
    }
    free(plain);
    return path;
}

char *ld_find_one(const LdOptions *o, const LdInput *input) {
    if (input->form == LD_IN_LIBRARY) return find_library(o, input->name);
    if (input->form == LD_IN_FRAMEWORK) return find_framework(o, input->name);
    /* An absolute path of a library means the one below the root, as for directories. */
    if (o->syslibroot && input->name[0] == '/') {
        char *below = join(o->syslibroot, input->name, "", "");
        struct stat st;
        if (!stat(below, &st)) return below;
        free(below);
    }
    return need(strdup(input->name));
}

/* ---- each library once ---- */

typedef struct { dev_t device; ino_t inode; size_t file; /* one-based */ } Known;

static uint64_t spread(dev_t device, ino_t inode) {
    uint64_t x = ((uint64_t)inode ^ ((uint64_t)(uint32_t)device << 40)) * UINT64_C(0x9e3779b97f4a7c15);
    return x ^ (x >> 32);
}

static void add_file(LdFiles *files, const char *path, unsigned use) {
    if (files->count == files->capacity) {
        files->capacity = files->capacity ? files->capacity * 2 : 64;
        files->data = need(realloc(files->data, files->capacity * sizeof(*files->data)));
    }
    files->data[files->count++] = (LdFile){path, use};
}

static bool is_object(const char *path) {
    size_t length = strlen(path);
    return length > 2 && !strcmp(path + length - 2, ".o");
}

bool ld_find_inputs(const LdOptions *o, LdFiles *files) {
    size_t libraries = 0, capacity = 16;
    for (size_t i = 0; i < o->inputs.count; ++i)
        libraries += o->inputs.data[i].form != LD_IN_FILE || !is_object(o->inputs.data[i].name);
    while (capacity < 2 * libraries) capacity *= 2;
    Known *known = need(calloc(capacity, sizeof(*known)));
    bool complete = true;
    for (size_t i = 0; i < o->inputs.count; ++i) {
        const LdInput *input = &o->inputs.data[i];
        /* Objects are most of the inputs. They are never merged: the same one twice defines everything twice. */
        if (input->form == LD_IN_FILE && is_object(input->name)) {
            add_file(files, input->name, input->use);
            continue;
        }
        const char *path = ld_find_one(o, input);
        if (!path) {
            fprintf(stderr, "rapid-ld: %s '%s' not found\n",
                    input->form == LD_IN_LIBRARY ? "library" : "framework", input->name);
            complete = false;
            continue;
        }
        struct stat st;
        if (!stat(path, &st)) {
            size_t slot = (size_t)spread(st.st_dev, st.st_ino) & (capacity - 1);
            while (known[slot].file && (known[slot].device != st.st_dev || known[slot].inode != st.st_ino))
                slot = (slot + 1) & (capacity - 1);
            if (known[slot].file) {
                files->data[known[slot].file - 1].use |= input->use;
                continue;
            }
            known[slot] = (Known){st.st_dev, st.st_ino, files->count + 1};
        }
        add_file(files, path, input->use);
    }
    free(known);
    return complete;
}
