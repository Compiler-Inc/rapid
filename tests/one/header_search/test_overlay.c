/* The map, umbrella and its quoted include are virtual. Two overlays supply
 * different contents for the same module map, with the later one winning. */
#include "../../../one/c_search.h"
#include "../../../compiler/clang_import.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "failed at line %d\n", __LINE__); return 1; } } while (0)

static bool put(const char *path, const char *text) {
    FILE *f = fopen(path, "w");
    if (!f) return false;
    int n = fputs(text, f);
    return !fclose(f) && n >= 0;
}

int main(void) {
    Arena a;
    arena_init(&a, 4096);
    char root[] = "/tmp/header_overlay.XXXXXX";
    CHECK(mkdtemp(root));
    const char *first = one_printf(&a, "%s/first", root), *last = one_printf(&a, "%s/last", root);
    const char *map = one_printf(&a, "%s/current", root), *body = one_printf(&a, "%s/body", root);
    const char *other = one_printf(&a, "%s/detail", root);
    const char *virtual_map = one_printf(&a, "%s/Unit.framework/Modules/module.modulemap", root);
    CHECK(put(map, "framework module Unit { umbrella header \"Unit.h\" export * }\n"));
    CHECK(put(body, "#include \"Nested.h\"\nint outer(void);\n"));
    CHECK(put(other, "int inner(void);\n"));
    CHECK(put(first, one_printf(&a, "{\"version\":0,\"roots\":["
        "{\"type\":\"file\",\"name\":\"%s\",\"external-contents\":\"%s/absent\"},"
        "{\"contents\":[{\"external-contents\":\"%s\",\"type\":\"file\",\"name\":\"Unit.h\"},"
        "{\"type\":\"file\",\"name\":\"nested.h\",\"external-contents\":\"%s\"}],"
        "\"name\":\"%s/Unit.framework/Headers\",\"type\":\"directory\"}],"
        "\"case-sensitive\":\"false\",\"use-external-names\":false}", virtual_map, root, body, other, root)));
    CHECK(put(last, one_printf(&a, "{\"version\":0,\"overlay-relative\":true,\"roots\":["
        "{\"name\":\"%s\",\"type\":\"file\",\"external-contents\":\"current\",},]}", virtual_map)));
    const char *const words[] = {"-ivfsoverlay", first, "-ivfsoverlay", last};
    const OneOptions options = {.framework_dirs = (const char *[]){root}, .framework_dir_count = 1};
    CoOptions given;
    const char *why = NULL;
    CHECK(co_read(&a, words, 4, &given, &why));
    const CSearch *s = cs_open(&a, &given, &options, NULL, 0, &why);
    CHECK(s && !why);
    bool external = false;
    CHECK(!strcmp(cs_external(s, virtual_map, &external), map) && external);
    char *name = cs_find(s, "Unit/Unit.h", true);
    CHECK(name && !strcmp(cs_external(s, name, &external), body) && !external);
    free(name);
    ClangImportConfig cfg;
    clang_import_config_init(&cfg);
    cfg.find_ctx = s;
    cfg.external = cs_external;
    cfg.find = cs_find;
    cfg.find_next = cs_find_next;
    for (int i = 0; i < 2; i++) {
        ClangText t;
        if (i) cfg.file_cache = clang_file_cache_new(&a);
        CHECK(clang_import_text(&a, virtual_map, "Unit", &cfg, &t) && !t.trouble);
        CHECK(strstr(t.text.ptr, "outer") && strstr(t.text.ptr, "inner"));
    }
    CHECK(put(last, "{\"version\":0,\"roots\":[{\"type\":\"file\",\"name\":\"/x\"}]}"));
    CHECK(!cs_open(&a, &given, &options, NULL, 0, &why) && why);
    CHECK(!unlink(first) && !unlink(last) && !unlink(map) && !unlink(body) && !unlink(other) && !rmdir(root));
    arena_free(&a);
    return 0;
}
