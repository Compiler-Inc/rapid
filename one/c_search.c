/* c_search.c: see c_search.h. The order was asked of the stock compiler with `-Xcc -v`. */
#include "c_search.h"

#include "../sdk/json_cursor.h"

#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

/* A header map, all in the byte order of the machine that wrote it: magic, version and a reserved half, where the texts start,
 * entries, buckets (a power of two), the longest value; then for each bucket the places of its key, and of the two parts of the
 * path. Place 0 is no text. */
enum { MAP_HEAD = 24, MAP_BUCKET = 12, MAP_MAGIC = 0x686d6170, MAP_VERSION = 1 };

typedef struct HeaderMap {
    const uint8_t *bytes;
    size_t size;
    uint32_t texts, buckets;
    bool swapped;
} HeaderMap;

typedef struct Place {
    const char *path;
    const char *canon;                   /* realpath(path), cached once when added */
    HeaderMap map;                       /* bytes: NULL: it is a folder */
    bool framework, quoted;
} Place;

typedef struct CsStatSlot {
    const char *key;
    uint32_t hash;
    bool exists;
} CsStatSlot;

typedef struct CsStatCache {
    Arena *arena;
    CsStatSlot *slots;
    uint32_t cap, count;
} CsStatCache;

typedef struct OverlayFile {
    const char *name, *path;
} OverlayFile;

typedef struct Overlay {
    ONE_VEC(OverlayFile) files;
    bool sensitive, external_names;
} Overlay;

struct CSearch {
    ONE_VEC(Place) places;
    ONE_VEC(Overlay) overlays;
    CsStatCache *stat_cache;
};

static bool read_overlay(Arena *arena, const char *path, Overlay *overlay);

static uint32_t cs_hash(const char *s, size_t len) {
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < len; i++) {
        h ^= (unsigned char)s[i];
        h *= 16777619u;
    }
    return h;
}

static char *join(const char *a, const char *b, const char *c) {
    const size_t n = strlen(a) + strlen(b) + strlen(c) + 1;
    char *s = malloc(n);
    if (s) snprintf(s, n, "%s%s%s", a, b, c);
    return s;
}

static bool is_file(const char *path) {
    struct stat st;
    return !stat(path, &st) && S_ISREG(st.st_mode);
}

static bool is_file_cached(CsStatCache *c, const char *path) {
    if (!c) return is_file(path);
    const size_t len = strlen(path);
    const uint32_t h = cs_hash(path, len);
    if (c->cap) {
        uint32_t idx = h & (c->cap - 1u);
        while (c->slots[idx].key) {
            if (c->slots[idx].hash == h && !strcmp(c->slots[idx].key, path)) return c->slots[idx].exists;
            idx = (idx + 1u) & (c->cap - 1u);
        }
    }
    const bool ex = is_file(path);
    if (c->count * 2u >= c->cap) {
        const uint32_t ncap = c->cap ? c->cap * 2u : 512u;
        CsStatSlot *nt = ONE_NEW_N(c->arena, CsStatSlot, ncap);
        for (uint32_t i = 0; i < c->cap; i++) {
            if (!c->slots[i].key) continue;
            uint32_t idx = c->slots[i].hash & (ncap - 1u);
            while (nt[idx].key) idx = (idx + 1u) & (ncap - 1u);
            nt[idx] = c->slots[i];
        }
        c->slots = nt;
        c->cap = ncap;
    }
    char *copy = arena_alloc(c->arena, len + 1, 1);
    memcpy(copy, path, len + 1);
    uint32_t idx = h & (c->cap - 1u);
    while (c->slots[idx].key) idx = (idx + 1u) & (c->cap - 1u);
    c->slots[idx] = (CsStatSlot){copy, h, ex};
    c->count++;
    return ex;
}

static const uint8_t *file_bytes(Arena *arena, const char *path, size_t *size) {
    const int fd = open(path, O_RDONLY | O_CLOEXEC);
    struct stat st;
    uint8_t *bytes = NULL;
    if (fd < 0) return NULL;
    if (!fstat(fd, &st) && S_ISREG(st.st_mode)) {
        bytes = ONE_NEW_N(arena, uint8_t, (size_t)st.st_size + 1);
        *size = 0;
        for (ssize_t n; *size < (size_t)st.st_size && (n = read(fd, bytes + *size, (size_t)st.st_size - *size)) > 0;) *size += (size_t)n;
        if (*size != (size_t)st.st_size) bytes = NULL;
    }
    close(fd);
    return bytes;
}

/* ---- Header maps ---- */

static uint32_t word_at(const HeaderMap *m, size_t at) {
    uint32_t w;
    memcpy(&w, m->bytes + at, sizeof w);
    return m->swapped ? __builtin_bswap32(w) : w;
}

static bool open_map(HeaderMap *m, const uint8_t *bytes, size_t size) {
    *m = (HeaderMap){.bytes = bytes, .size = size};
    if (size < MAP_HEAD) return false;
    m->swapped = word_at(m, 0) == __builtin_bswap32(MAP_MAGIC);
    if (word_at(m, 0) != MAP_MAGIC) return false;
    const uint32_t both = word_at(m, 4);         /* two halves: the first in memory is the version */
    m->texts = word_at(m, 8);
    m->buckets = word_at(m, 16);
    return (m->swapped ? both >> 16 : both & 0xffff) == MAP_VERSION && m->texts < size && m->buckets &&
           !(m->buckets & (m->buckets - 1)) && m->buckets <= (size - MAP_HEAD) / MAP_BUCKET;
}

/* NULL: outside of the file, or without an end. */
static const char *text_at(const HeaderMap *m, uint32_t place) {
    if (place >= m->size - m->texts) return NULL;
    const char *s = (const char *)m->bytes + m->texts + place;
    return memchr(s, 0, m->size - m->texts - place) ? s : NULL;
}

/* In memory of its own; NULL: the map does not have the name. Upper and lower case are one, as everywhere in such a map. */
static char *look_up(const HeaderMap *m, const char *name) {
    uint32_t hash = 0;
    for (const char *p = name; *p; p++) hash += (uint32_t)(*p >= 'A' && *p <= 'Z' ? *p + 32 : (unsigned char)*p) * 13;
    for (uint32_t i = 0; i < m->buckets; i++) {
        const size_t at = MAP_HEAD + (size_t)((hash + i) & (m->buckets - 1)) * MAP_BUCKET;
        const uint32_t key = word_at(m, at);
        if (!key) return NULL;
        const char *text = text_at(m, key);
        if (!text || strcasecmp(text, name)) continue;
        const char *front = text_at(m, word_at(m, at + 4)), *back = text_at(m, word_at(m, at + 8));
        return front && back ? join(front, back, "") : NULL;
    }
    return NULL;
}

/* ---- The order ---- */

static bool has(const CSearch *s, const char *path, bool framework, bool quoted) {
    for (uint32_t i = 0; i < s->places.count; i++) {
        const Place *p = &s->places.items[i];
        if (p->framework == framework && p->quoted == quoted && !strcmp(p->path, path)) return true;
    }
    return false;
}

/* What is neither a folder nor a header map is left out, as by clang. */
static bool add(Arena *arena, CSearch *s, const char *path, bool framework, bool quoted, const char **why) {
    Place p = {.path = path, .framework = framework, .quoted = quoted};
    if (has(s, path, framework, quoted)) return true;
    if (!framework && is_file(path)) {
        size_t size = 0;
        const uint8_t *bytes = file_bytes(arena, path, &size);
        if (!bytes || !open_map(&p.map, bytes, size)) {
            *why = one_printf(arena, "the header map %s cannot be read", path);
            return false;
        }
    } else {
        char real[PATH_MAX];
        const char *resolved = realpath(path, real);
        if (resolved) p.canon = arena_copy_cstr(arena, resolved);
    }
    *ONE_PUSH(arena, &s->places) = p;
    return true;
}

static bool add_group(Arena *arena, CSearch *s, const CoOptions *given, CoGroup group, const char **why) {
    for (uint32_t i = 0; i < given->dirs.count; i++) {
        const CoDir *d = &given->dirs.items[i];
        if (d->group == group && !add(arena, s, d->path, d->framework, group == CO_QUOTE, why)) return false;
    }
    return true;
}

static bool is_given(const CoOptions *given, const char *path, bool framework) {
    for (uint32_t i = 0; i < given->dirs.count; i++) {
        const CoDir *d = &given->dirs.items[i];
        if (d->group == CO_SYSTEM && d->framework == framework && !strcmp(d->path, path)) return true;
    }
    return false;
}

/* The lists of the Swift side hold the folders of C as well: those of the system come later. */
static bool add_swift(Arena *arena, CSearch *s, const CoOptions *given, const char *const *dirs, uint32_t count, bool framework,
                      const char **why) {
    for (uint32_t i = 0; i < count; i++)
        if (!is_given(given, dirs[i], framework) && !add(arena, s, dirs[i], framework, false, why)) return false;
    return true;
}

CSearch *cs_open(Arena *arena, const CoOptions *given, const OneOptions *options, const CoDir *system, uint32_t system_count,
                 const char **why) {
    CSearch *s = ONE_NEW(arena, CSearch);
    s->stat_cache = ONE_NEW(arena, CsStatCache);
    s->stat_cache->arena = arena;
    for (uint32_t i = 0; i < given->overlays.count; ++i) {
        const char *path = given->overlays.items[i];
        if (!read_overlay(arena, path, ONE_PUSH(arena, &s->overlays))) {
            *why = one_printf(arena, "unsupported or unreadable -ivfsoverlay %s", path);
            return NULL;
        }
    }
    if (!add_group(arena, s, given, CO_QUOTE, why) || !add_group(arena, s, given, CO_USER, why) ||
        !add_swift(arena, s, given, options->framework_dirs, options->framework_dir_count, true, why) ||
        !add_swift(arena, s, given, options->include_dirs, options->include_dir_count, false, why) ||
        !add_group(arena, s, given, CO_SYSTEM, why)) return NULL;
    for (uint32_t i = 0; i < system_count; i++) if (!add(arena, s, system[i].path, system[i].framework, false, why)) return NULL;
    return s;
}

CSearch *cs_clone_thread(Arena *arena, const CSearch *src) {
    if (!src) return NULL;
    CSearch *c = ONE_NEW(arena, CSearch);
    c->places = src->places;
    c->overlays = src->overlays;
    c->stat_cache = ONE_NEW(arena, CsStatCache);
    c->stat_cache->arena = arena;
    return c;
}

/* `Name/File.h` in a folder of frameworks. */
static char *in_frameworks(const CSearch *s, const char *folder, const char *name) {
    const char *slash = strchr(name, '/');
    if (!slash) return NULL;
    static const char *const parts[] = {".framework/Headers", ".framework/PrivateHeaders"};
    for (size_t i = 0; i < sizeof parts / sizeof *parts; i++) {
        char *first = strndup(name, (size_t)(slash - name)), *to = first ? join(folder, "/", first) : NULL;
        char *path = to ? join(to, parts[i], slash) : NULL;
        free(first);
        free(to);
        if (path && is_file_cached(s->stat_cache, cs_external(s, path, NULL))) return path;
        free(path);
    }
    return NULL;
}

static bool dir_matches_place(const Place *p, const char *after_dir, const char *after_canon) {
    if (!after_dir || p->map.bytes) return false;
    const char *p_canon = p->canon;
    if (!strcmp(p->path, after_dir) || (p_canon && after_canon && !strcmp(p_canon, after_canon))) return true;
    if (!p->framework) return false;
    const char *base = p_canon && after_canon ? p_canon : p->path;
    const char *cur = p_canon && after_canon ? after_canon : after_dir;
    const size_t blen = strlen(base);
    return !strncmp(cur, base, blen) && cur[blen] == '/' &&
           (strstr(cur + blen, ".framework/Headers") || strstr(cur + blen, ".framework/PrivateHeaders"));
}

static char *find_from(const CSearch *s, const char *name, const char *after_dir, bool angled) {
    char *now = strdup(name), *found = NULL;             /* a map may give another name, which counts from there on */
    uint32_t start = 0;
    if (after_dir) {
        char after_real[PATH_MAX];
        const char *after_canon = realpath(after_dir, after_real);
        bool matched = false;
        for (uint32_t i = 0; i < s->places.count; i++) {
            if (dir_matches_place(&s->places.items[i], after_dir, after_canon)) {
                start = i + 1;
                matched = true;
                break;
            }
        }
        if (!matched) { free(now); return NULL; }
    }
    for (uint32_t i = start; now && !found && i < s->places.count; i++) {
        const Place *p = &s->places.items[i];
        if (p->quoted && angled) continue;
        if (!p->map.bytes) {
            found = p->framework ? in_frameworks(s, p->path, now) : join(p->path, "/", now);
        } else {
            found = look_up(&p->map, now);
            if (found && *found != '/') {
                free(now);
                now = found;
                found = look_up(&p->map, now);
            }
        }
        if (found && !is_file_cached(s->stat_cache, cs_external(s, found, NULL))) { free(found); found = NULL; }
    }
    free(now);
    return found;
}

char *cs_find(const void *search, const char *name, bool angled) {
    return find_from(search, name, NULL, angled);
}

char *cs_find_next(const void *search, const char *name, const char *after_dir, bool angled) {
    return find_from(search, name, after_dir, angled);
}

/* ---- Overlays ---- */

/* Version zero file overlays in flow syntax. Directory contents may precede
 * their name, and build tools also write a comma after the last member. */
typedef struct OverlayNode {
    struct OverlayNode *next, *children;
    const char *name, *path;
} OverlayNode;

static void overlay_separator(JsonCursor *j, char end) {
    if (json_peek(j) == ',') j->p++;
    else if (json_peek(j) != end) j->bad = true;
}

static bool overlay_nodes(JsonCursor *j, OverlayNode **list, unsigned depth) {
    if (depth > 64 || !json_enter(j, '[')) return false;
    while (json_next_item(j)) {
        if (!json_enter(j, '{')) return false;
        OverlayNode *n = *list = ONE_NEW(j->arena, OverlayNode);
        list = &n->next;
        StrView key, type = sv_empty(), value;
        bool directory = false;
        while (json_next_key(j, &key)) {
            if (sv_eq(key, sv_from_cstr("contents"))) {
                if (directory || !overlay_nodes(j, &n->children, depth + 1)) return false;
                directory = true;
            } else {
                if (!json_string(j, &value) || !value.len || memchr(value.ptr, 0, value.len)) return false;
                if (!type.len && sv_eq(key, sv_from_cstr("type"))) type = value;
                else if (!n->name && sv_eq(key, sv_from_cstr("name"))) n->name = arena_copy_sv(j->arena, value).ptr;
                else if (!n->path && sv_eq(key, sv_from_cstr("external-contents"))) n->path = arena_copy_sv(j->arena, value).ptr;
                else return false;
            }
            overlay_separator(j, '}');
        }
        if (!n->name || directory == (n->path != NULL) ||
            !sv_eq(type, sv_from_cstr(directory ? "directory" : "file"))) return false;
        overlay_separator(j, ']');
    }
    return !j->bad;
}

static void overlay_files(Arena *a, Overlay *overlay, const OverlayNode *nodes, const char *parent, const char *base) {
    for (const OverlayNode *n = nodes; n; n = n->next) {
        const char *name = n->name;
        if (parent && *name != '/') name = one_printf(a, "%s%s%s", parent, parent[strlen(parent) - 1] == '/' ? "" : "/", name);
        if (!n->path) overlay_files(a, overlay, n->children, name, base);
        else {
            const char *file = base && *n->path != '/' ? one_printf(a, "%s/%s", base, n->path) : n->path;
            *ONE_PUSH(a, &overlay->files) = (OverlayFile){name, file};
        }
    }
}

static bool overlay_bool(JsonCursor *j, bool *result) {
    StrView v;
    if (!(json_peek(j) == '"' ? json_string(j, &v) : json_scalar(j, &v))) return false;
    if (sv_eq(v, sv_from_cstr("true"))) *result = true;
    else if (sv_eq(v, sv_from_cstr("false"))) *result = false;
    else return false;
    return true;
}

static int by_name(const void *a, const void *b) {
    return strcmp(((const OverlayFile *)a)->name, ((const OverlayFile *)b)->name);
}

static int by_folded_name(const void *a, const void *b) {
    return strcasecmp(((const OverlayFile *)a)->name, ((const OverlayFile *)b)->name);
}

static bool read_overlay(Arena *arena, const char *path, Overlay *overlay) {
    size_t size = 0;
    const uint8_t *bytes = file_bytes(arena, path, &size);
    if (!bytes) return false;
    JsonCursor j = json_cursor(arena, (const char *)bytes, size);
    *overlay = (Overlay){.sensitive = true, .external_names = true};
    bool roots = false, version = false, relative = false;
    OverlayNode *nodes = NULL;
    StrView key, value;
    if (!json_enter(&j, '{')) return false;
    while (json_next_key(&j, &key)) {
        if (sv_eq(key, sv_from_cstr("roots"))) {
            if (roots || !overlay_nodes(&j, &nodes, 0)) return false;
            roots = true;
        } else if (sv_eq(key, sv_from_cstr("version"))) {
            if (version || !json_scalar(&j, &value) || !sv_eq(value, sv_from_cstr("0"))) return false;
            version = true;
        } else if (sv_eq(key, sv_from_cstr("case-sensitive"))) {
            if (!overlay_bool(&j, &overlay->sensitive)) return false;
        } else if (sv_eq(key, sv_from_cstr("use-external-names"))) {
            if (!overlay_bool(&j, &overlay->external_names)) return false;
        } else if (sv_eq(key, sv_from_cstr("overlay-relative"))) {
            if (!overlay_bool(&j, &relative)) return false;
        } else return false;
        overlay_separator(&j, '}');
    }
    if (!version || !roots || json_peek(&j) || j.bad || j.p != j.end) return false;
    const char *slash = relative ? strrchr(path, '/') : NULL;
    const char *base = slash ? one_printf(arena, "%.*s", (int)(slash - path), path) : NULL;
    overlay_files(arena, overlay, nodes, NULL, base);
    if (overlay->files.count > 1) {
        int (*compare)(const void *, const void *) = overlay->sensitive ? by_name : by_folded_name;
        qsort(overlay->files.items, overlay->files.count, sizeof(OverlayFile), compare);
        for (uint32_t i = 1; i < overlay->files.count; ++i)
            if (!compare(&overlay->files.items[i - 1], &overlay->files.items[i])) return false;
    }
    return true;
}

const char *cs_external(const void *search, const char *path, bool *use_external) {
    const CSearch *s = search;
    if (use_external) *use_external = false;
    for (uint32_t i = s ? s->overlays.count : 0; i; --i) {
        const Overlay *overlay = &s->overlays.items[i - 1];
        if (!overlay->files.count) continue;
        const OverlayFile key = {.name = path};
        const OverlayFile *file = bsearch(&key, overlay->files.items, overlay->files.count, sizeof key,
                                          overlay->sensitive ? by_name : by_folded_name);
        if (!file) continue;
        if (use_external) *use_external = overlay->external_names;
        path = file->path;
    }
    return path;
}

bool cs_overlay_is_empty(Arena *arena, const char *path) {
    Overlay overlay;
    return read_overlay(arena, path, &overlay) && !overlay.files.count;
}
