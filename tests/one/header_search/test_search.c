/* The folders of C headers and header maps: what the stock compiler finds, and files that are no header map. */
#include "../../../one/c_search.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int failures;
#define CHECK(c) do { if (!(c)) { printf("line %d: %s\n", __LINE__, #c); failures++; } } while (0)

static char root[] = "/tmp/header_search.XXXXXX";

static const char *in(Arena *a, const char *name) { return one_printf(a, "%s/%s", root, name); }

static void put(Arena *a, const char *name, const void *bytes, size_t size) {
    FILE *f = fopen(in(a, name), "wb");
    CHECK(f && fwrite(bytes, 1, size, f) == size);
    if (f) fclose(f);
}

static void word(uint8_t *at, uint32_t w, bool swapped) {
    if (swapped) w = __builtin_bswap32(w);
    memcpy(at, &w, sizeof w);
}

/* A map of 4 buckets with one entry in the bucket of its hash, `skip` places further. */
static size_t make_map(uint8_t *out, const char *key, const char *front, const char *back, bool swapped, uint32_t skip) {
    uint32_t hash = 0, texts = 24 + 4 * 12;
    for (const char *p = key; *p; p++) hash += (uint32_t)(*p >= 'A' && *p <= 'Z' ? *p + 32 : *p) * 13;
    memset(out, 0, texts + 1);
    word(out, 0x686d6170, swapped);
    word(out + 4, swapped ? 1u << 16 : 1, swapped);
    word(out + 8, texts, swapped);
    word(out + 12, 1, swapped);
    word(out + 16, 4, swapped);
    size_t size = texts + 1;
    uint32_t places[3];
    const char *all[] = {key, front, back};
    for (int i = 0; i < 3; i++) {
        places[i] = (uint32_t)(size - texts);
        memcpy(out + size, all[i], strlen(all[i]) + 1);
        size += strlen(all[i]) + 1;
    }
    for (uint32_t s = 0; s <= skip; s++)            /* the places before it hold another key */
        for (int i = 0; i < 3; i++) word(out + 24 + ((hash + s) & 3) * 12 + 4 * i, s < skip ? places[1] : places[i], swapped);
    return size;
}

static bool finds(const CSearch *s, const char *name, bool angled, const char *want) {
    char *path = cs_find(s, name, angled);
    const bool same = want ? path && !strcmp(path, want) : !path;
    if (!same) printf("%s: %s, not %s\n", name, path ? path : "nothing", want ? want : "nothing");
    free(path);
    return same;
}

int main(void) {
    Arena a;
    arena_init(&a, 4096);
    CHECK(mkdtemp(root));
    static const char *const folders[] = {"q", "one", "two", "sys", "fw", "fw/Kit.framework", "fw/Kit.framework/Headers", "two/in"};
    for (size_t i = 0; i < sizeof folders / sizeof *folders; i++) CHECK(!mkdir(in(&a, folders[i]), 0755));
    static const char *const files[] = {"q/a.h", "one/a.h", "two/a.h", "sys/a.h", "one/b.h", "sys/b.h", "sys/c.h", "two/in/d.h",
                                        "fw/Kit.framework/Headers/K.h", "one/e.h"};
    for (size_t i = 0; i < sizeof files / sizeof *files; i++) put(&a, files[i], "\n", 1);
    uint8_t map[1024];
    size_t size = make_map(map, "Moved.h", in(&a, "two/"), "a.h", false, 0);
    put(&a, "whole.hmap", map, size);
    put(&a, "cut.hmap", map, 60);
    size = make_map(map, "far.h", in(&a, "one/"), "e.h", true, 2);
    put(&a, "other_order.hmap", map, size);
    size = make_map(map, "d.h", "in/", "d.h", false, 1);
    put(&a, "relative.hmap", map, size);
    size = make_map(map, "wild.h", "x", "y", false, 0);
    for (uint32_t i = 0; i < 4; i++) word(map + 24 + i * 12, 0xfffffff0u, false);
    put(&a, "wild.hmap", map, size);

    const OneOptions options = {.include_dirs = (const char *[]){in(&a, "two"), in(&a, "sys")}, .include_dir_count = 2,
                                .framework_dirs = (const char *[]){in(&a, "fw")}, .framework_dir_count = 1};
    const char *const words[] = {"-isystem", in(&a, "sys"), "-iquote", in(&a, "q"), one_printf(&a, "-I%s", in(&a, "whole.hmap")),
                                 one_printf(&a, "-I%s", in(&a, "other_order.hmap")), one_printf(&a, "-I%s", in(&a, "relative.hmap")),
                                 one_printf(&a, "-I%s", in(&a, "wild.hmap")), one_printf(&a, "-I%s", in(&a, "one")), "-I/nowhere.hmap"};
    CoOptions given;
    const char *why = NULL;
    CHECK(co_read(&a, words, sizeof words / sizeof *words, &given, &why) && !given.not_yet);
    const CSearch *s = cs_open(&a, &given, &options, NULL, 0, &why);
    CHECK(s && !why);
    if (s) {
        CHECK(finds(s, "a.h", false, in(&a, "q/a.h")));
        CHECK(finds(s, "a.h", true, in(&a, "one/a.h")));
        CHECK(finds(s, "b.h", true, in(&a, "one/b.h")));
        CHECK(finds(s, "c.h", true, in(&a, "sys/c.h")));
        CHECK(finds(s, "mOVED.H", true, in(&a, "two/a.h")));
        CHECK(finds(s, "far.h", true, in(&a, "one/e.h")));
        CHECK(finds(s, "d.h", true, in(&a, "two/in/d.h")));
        CHECK(finds(s, "Kit/K.h", true, in(&a, "fw/Kit.framework/Headers/K.h")));
        CHECK(finds(s, "wild.h", true, NULL));
        CHECK(finds(s, "in", true, NULL));
    }
    const char *const cut[] = {one_printf(&a, "-I%s", in(&a, "cut.hmap"))};
    CHECK(co_read(&a, cut, 1, &given, &why) && !cs_open(&a, &given, &options, NULL, 0, &why) && why);

    static const struct { const char *text; bool empty; } overlays[] = {
        {"{\"case-sensitive\":\"false\",\"roots\":[],\"version\":0}", true}, {"{\"version\":0}", false},
        {"{\"roots\":[{\"type\":\"file\",\"name\":\"/a\",\"external-contents\":\"/b\"}],\"version\":0}", false},
        {"{\"roots\":[],\"version\":", false}, {"roots:\n", false}, {"", false},
    };
    for (size_t i = 0; i < sizeof overlays / sizeof *overlays; i++) {
        put(&a, "overlay", overlays[i].text, strlen(overlays[i].text));
        if (cs_overlay_is_empty(&a, in(&a, "overlay")) != overlays[i].empty) { printf("overlay %zu\n", i); failures++; }
    }
    CHECK(!cs_overlay_is_empty(&a, in(&a, "nothing")));
    const char *const all[] = {"/bin/rm", "-rf", root, NULL};
    if (!failures) execv(all[0], (char *const *)all);
    return failures != 0;
}
