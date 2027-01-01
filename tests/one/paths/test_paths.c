/* Prefix maps, the folder of the compilation and clean paths, one line for each command that the stock compiler was
 * asked: what its DW_AT_name and DW_AT_comp_dir said. */
#include "path_map.h"

#include <stdio.h>
#include <string.h>
#include <unistd.h>

static int failures;

static void same(int line, const char *got, const char *want) {
    if (got && !strcmp(got, want)) return;
    printf("line %d: got '%s', stock '%s'\n", line, got ? got : "(null)", want);
    failures++;
}

int main(void) {
    Arena arena;
    arena_init(&arena, 4096);
#define LIST(...) .file_maps = (const char *const[]){__VA_ARGS__}, .file_map_count = sizeof((const char *const[]){__VA_ARGS__}) / sizeof(char *)
#define DEBUG(...) .debug_maps = (const char *const[]){__VA_ARGS__}, .debug_map_count = sizeof((const char *const[]){__VA_ARGS__}) / sizeof(char *)
#define COVER(...) .coverage_maps = (const char *const[]){__VA_ARGS__}, .coverage_map_count = sizeof((const char *const[]){__VA_ARGS__}) / sizeof(char *)
#define NAME(use, path, want, ...) same(__LINE__, one_path_written(&arena, &(OnePaths){__VA_ARGS__}, ONE_PATH_##use, path), want)
    NAME(DEBUG, "/w/p1/A.swift", "/w/p1/A.swift", .compilation_dir = "/x");
    NAME(DEBUG, "/w/p1/A.swift", "/D/A.swift", LIST("/zz=/F"), DEBUG("/w/p1=/D"));       /* the file map does not fit */
    NAME(DEBUG, "/w/p1/A.swift", "/one/A.swift", LIST("/w/p1=/one"), DEBUG("/one=/two")); /* one map, once */
    NAME(DEBUG, "/w/p1/A.swift", "/F/A.swift", LIST("/w/p1=/F"), DEBUG("/w/p1/A=/D"));   /* not the longest: the file map */
    NAME(DEBUG, "/w/p1/A.swift", "/A.swift", DEBUG("/w/p1=", "/w=/B"));
    NAME(DEBUG, "/w/p1/A.swift", "/B/p1/A.swift", DEBUG("/w=/B", "/w/p1=/A"));           /* the first */
    NAME(DEBUG, "/w/p1/A.swift", "/a=b/A.swift", LIST("/w/p1=/a=b"));                    /* the first `=` */
    NAME(DEBUG, "/w/p1/A.swift", "/T1/A.swift", LIST("/w/p=/T"));                        /* text, not folders */
    NAME(DEBUG, "/w/p1/A.swift", "/X/w/p1/A.swift", DEBUG("=/X"));                       /* nothing fits everything */
    NAME(DEBUG, "a/X.swift", "Q/X.swift", DEBUG("a=Q"));
    NAME(DEBUG, "a/X.swift", "a/X.swift", DEBUG("./a=Q"));
    NAME(DEBUG, "/w/A.swift", "/w/A.swift", COVER("/w=/C"));
    NAME(COVERAGE, "/w/A.swift", "/C/A.swift", COVER("/w=/C"), DEBUG("/w=/D"));
    NAME(COVERAGE, "/w/A.swift", "/F/A.swift", COVER("/w=/C"), LIST("/w=/F"));
    NAME(INDEX, "/w/A.swift", "/w/A.swift", COVER("/w=/C"), DEBUG("/w=/D"));
    NAME(INDEX, "/w/A.swift", "/F/A.swift", LIST("/w=/F"));
    same(__LINE__, one_path_written(&arena, NULL, ONE_PATH_DEBUG, "a.swift"), "a.swift");

#define FOLDER(want, ...) same(__LINE__, one_compilation_dir(&arena, &(OnePaths){__VA_ARGS__}), want)
    char here[4096];
    if (!getcwd(here, sizeof here)) return 1;
    same(__LINE__, one_compilation_dir(&arena, NULL), here);
    FOLDER(here, .coverage_map_count = 0);
    FOLDER("/cd", .compilation_dir = "/cd");
    FOLDER(".", .compilation_dir = ".");
    FOLDER(".", .compilation_dir = "");
    FOLDER("/ce", .compilation_dir = "/cd", DEBUG("/cd=/ce"));
    FOLDER("rel/dir", .compilation_dir = "rel/dir", COVER("rel=x"));

#define CLEAN(folder, path, want) same(__LINE__, one_path_clean(&arena, folder, path), want)
    CLEAN(NULL, "a/X.swift", "a/X.swift");
    CLEAN(NULL, "./a/X.swift", "a/X.swift");
    CLEAN(NULL, "a/../a/X.swift", "a/X.swift");
    CLEAN(NULL, "a//X.swift", "a/X.swift");
    CLEAN(NULL, "/w//a/./b/../X.swift", "/w/a/X.swift");
    CLEAN(NULL, "../../X.swift", "../../X.swift");
    CLEAN(NULL, "../a/../../X.swift", "../../X.swift");
    CLEAN(NULL, "/../X.swift", "/X.swift");
    CLEAN(NULL, "a/..", ".");
    CLEAN(NULL, "/", "/");
    CLEAN("/w/p", "X.swift", "/w/p/X.swift");
    CLEAN("/w/p/", "../X.swift", "/w/X.swift");
    CLEAN("/w/p", "/q/X.swift", "/q/X.swift");

    if (one_path_map_ok("x") || one_path_map_ok("") || !one_path_map_ok("a=") || !one_path_map_ok("=")) {
        puts("what is a map and what is none");
        failures++;
    }
    arena_free(&arena);
    return failures != 0;
}
