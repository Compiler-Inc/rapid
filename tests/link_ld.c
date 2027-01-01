/* Our linker against the platform linker, for the same objects and the same command line.
 *
 * build: clang -std=c11 -O2 -Wall -Wextra -Werror tests/link_ld.c -o link_ld
 * usage: link_ld PATH/rapid-ld WORKDIR
 *
 * SAME cases must link with both, and the two images must have the same exports, imports, libraries, load commands of
 * libraries and header flags, and print the same when run. FAILS cases must fail with both. REFUSED cases must end
 * with exit 3 and a message that names the option. An UNDEFINED case links only with the platform linker, and ours
 * has to report the missing symbols. Then every option of ld_options.def is tried: what the table
 * refuses has to be refused by name, and what it accepts as being without effect has to leave a link that works.
 * Not here: a weak definition that the image exports. The platform linker binds uses of it at run time, so that all
 * images share one; ours does not yet.
 *
 * A case where the platform linker fails and ours exits 0 is always an error.
 *
 * WORKDIR must not exist; it is made and left behind.
 */
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

enum { REFUSE, NONE, DO };
typedef struct { const char *text; int words, effect; bool prefix; } Option;
#define LD_OPTION(text, words, effect, id, reason) {text, words, effect, false},
#define LD_PREFIX(text, effect, id, reason) {text, 0, effect, true},
static const Option options[] = {
#include "../linker/ld_options.def"
};

static unsigned checks, failures;
static char linker[1024], sdk[1024];

static int sh(const char *command) {
    int status = system(command);
    return WIFEXITED(status) ? WEXITSTATUS(status) : 128;
}

static void check(bool ok, const char *name, const char *what) {
    ++checks;
    if (ok) return;
    ++failures;
    printf("FAIL %s: %s\n", name, what);
}

static void put(const char *path, const char *text) {
    FILE *f = fopen(path, "w");
    if (!f || fputs(text, f) == EOF || fclose(f)) { perror(path); exit(2); }
}

static const char PLATFORM[] = "-arch arm64 -platform_version macos 15.0 27.0 -syslibroot";

static int link_both(const char *args, int *theirs) {
    char command[8192];
    snprintf(command, sizeof(command), "xcrun ld %s '%s' -o ld.out %s > ld.log 2>&1", PLATFORM, sdk, args);
    unlink("ld.out");
    *theirs = sh(command);
    snprintf(command, sizeof(command), "'%s' %s '%s' --identifier t -o our.out %s > our.log 2>&1", linker, PLATFORM, sdk, args);
    unlink("our.out");
    return sh(command);
}

typedef enum { SAME, FAILS, REFUSED, UNDEFINED } Expect;
typedef struct { const char *name; Expect expect; const char *args, *says; } Case;

static const char *const views[][2] = {
    {"exports", "xcrun dyld_info -exports %s | sed 1,2d | awk '{$1=\"\"; print}' | sort"},
    {"imports", "xcrun dyld_info -imports %s | sed 1,2d | awk '{$1=\"\"; print}' | sort"},
    {"libraries", "xcrun otool -L %s | sed 1d"},
    {"kinds of library commands", "xcrun otool -l %s | grep -E 'cmd LC_.*DYLIB|cmd LC_RPATH|stacksize'"},
    {"header flags", "xcrun otool -hv %s | tail -1 | awk '{$6=\"\"; $7=\"\"; print}'"},
    {"signature", "codesign --verify --strict %s && echo valid"},
};

static void compare(const char *name) {
    for (size_t i = 0; i < sizeof(views) / sizeof(views[0]); ++i) {
        char one[512], command[1200];
        snprintf(one, sizeof(one), views[i][1], "ld.out");
        snprintf(command, sizeof(command), "(%s) > ld.view 2>&1", one);
        sh(command);
        snprintf(one, sizeof(one), views[i][1], "our.out");
        snprintf(command, sizeof(command), "(%s) > our.view 2>&1", one);
        sh(command);
        bool same = sh("cmp -s ld.view our.view") == 0;
        check(same, name, views[i][0]);
        if (!same) sh("diff ld.view our.view | head -12");
    }
}

static void run_case(const Case *c) {
    int theirs, ours = link_both(c->args, &theirs);
    char what[256];
    if (c->expect == SAME) {
        snprintf(what, sizeof(what), "exit %d with ld and %d with ours", theirs, ours);
        check(!theirs && !ours, c->name, what);
        if (theirs || ours) { sh("head -3 ld.log our.log"); return; }
        compare(c->name);
        if (!strstr(c->args, "-dylib")) {
            sh("perl -e 'alarm 20; exec @ARGV' ./ld.out > ld.run 2>&1; echo $? >> ld.run");
            sh("perl -e 'alarm 20; exec @ARGV' ./our.out > our.run 2>&1; echo $? >> our.run");
            check(sh("cmp -s ld.run our.run") == 0, c->name, "the programs behave differently");
        }
        return;
    }
    snprintf(what, sizeof(what), "exit %d with ld and %d with ours", theirs, ours);
    check(c->expect == FAILS ? theirs && ours && ours < 128 : ours == (c->expect == REFUSED ? 3 : 1), c->name, what);
    if (c->says) {
        snprintf(what, sizeof(what), "grep -qF -- \"%s\" our.log", c->says);
        bool said = sh(what) == 0;
        check(said, c->name, "the message does not name the cause");
        if (!said) sh("head -3 our.log");
    }
    check(access("our.out", F_OK) != 0, c->name, "a failed link left an image");
}

#define P "main.o "
static const Case cases[] = {
    {"program", SAME, P "a.o -lSystem", NULL},
    {"dead_strip", SAME, P "a.o -lSystem -dead_strip", NULL},
    {"export_dynamic", SAME, P "a.o -lSystem -dead_strip -export_dynamic", NULL},
    {"no exports", SAME, P "a.o -lSystem -no_exported_symbols", NULL},
    {"exported list", SAME, P "a.o -lSystem -exported_symbols_list list", NULL},
    {"exported symbol", SAME, P "a.o -lSystem -exported_symbol '_a*'", NULL},
    {"unexported symbol", SAME, P "a.o -lSystem -unexported_symbol _a_two", NULL},
    {"unused libraries", SAME, P "a.o -lSystem -lz -framework Foundation", NULL},
    {"dead_strip_dylibs", SAME, P "a.o -lSystem -lz -framework Foundation -dead_strip_dylibs", NULL},
    {"needed library", SAME, P "a.o -lSystem -needed-lz -dead_strip_dylibs", NULL},
    {"implicit libraries", SAME, "objc.o -lSystem -framework Foundation", NULL},
    {"weak framework", SAME, "objc.o -lSystem -weak_framework Foundation -lobjc", NULL},
    {"weak library", SAME, "use.o a.o -L. -weak-lone -rpath . -lSystem", NULL},
    {"upward library of a program", SAME, "use.o a.o -L. -upward-lone -lSystem", NULL},
    {"upward library", SAME, "-dylib use.o a.o -L. -upward-lone -lSystem -install_name /x/a", NULL},
    {"weak definition inside", SAME, "main.o a.o weak.o -lSystem -no_exported_symbols", NULL},
    {"library before archive", SAME, "use.o a.o -L. libone.dylib libtwo.a -lSystem", NULL},
    {"archive before library", SAME, "use.o a.o -L. libtwo.a libone.dylib -lSystem", NULL},
    {"hidden archive", SAME, "use.o a.o -L. -hidden-ltwo -lSystem", NULL},
    {"visible archive", SAME, "use.o a.o -L. -ltwo -lSystem", NULL},
    {"force_load", SAME, P "a.o -force_load libtwo.a -lSystem", NULL},
    {"weak reference", SAME, "main.o a.o maybe.o one.o -lSystem", NULL},
    {"library that a stub names for one symbol", SAME, P "a.o -L/usr/lib/swift -lswiftCore -lSystem", NULL},
    {"library", SAME, "-dylib a.o -lSystem -install_name /x/liba.dylib", NULL},
    {"library versions", SAME, "-dylib a.o -lSystem -install_name /x/a -current_version 3.2.1 -compatibility_version 2", NULL},
    {"library spellings", SAME, "-dylib a.o -lSystem -dylib_install_name /x/a -dylib_current_version 3 -dylib_compatibility_version 2", NULL},
    {"library without a name", SAME, "-dylib a.o -lSystem -final_output /x/final", NULL},
    {"re-exported library", SAME, "-dylib a.o -L. -reexport-lone -lSystem -install_name /x/a", NULL},
    {"extension", SAME, "-dylib a.o -lSystem -install_name /x/a -application_extension", NULL},
    {"stack size", SAME, P "a.o -lSystem -stack_size 0x800000", NULL},
    {"header pad", SAME, P "a.o -lSystem -headerpad 0x1000 -headerpad_max_install_names", NULL},
    {"missing library", FAILS, P "a.o -lSystem -lnowhere", "library 'nowhere' not found"},
    {"missing framework", FAILS, P "a.o -lSystem -framework Nowhere", "framework 'Nowhere' not found"},
    {"missing weak library", FAILS, P "a.o -lSystem -weak-lnowhere", "library 'nowhere' not found"},
    {"missing object", FAILS, P "a.o nowhere.o -lSystem", "nowhere.o"},
    {"undefined symbols", FAILS, "use.o a.o -lSystem", "\\\"_which\\\", referenced from:"},
    {"undefined symbol by name", FAILS, "use.o a.o -lSystem", "_main in use.o"},
    {"weak reference that nothing defines", FAILS, "absent.o -lSystem", "_nowhere"},
    {"duplicate symbols", FAILS, P "main2.o a.o -lSystem", "duplicate symbol '_main'"},
    {"exported name missing", FAILS, P "a.o -lSystem -exported_symbol _nowhere", "_nowhere"},
    {"unknown option", FAILS, P "a.o -lSystem -nonsense", "-nonsense"},
    {"handlers", REFUSED, "catch.o -lSystem -lc++", "handles exceptions"},
    {"library that only an object asks for", UNDEFINED, "asks.o -lSystem", "name them with -l"},
    {"merging", REFUSED, "-dylib a.o -lSystem -make_mergeable", "-make_mergeable"},
};

static void fixtures(void) {
    put("main.c", "#include <stdio.h>\nint a_one(void), a_two(void);\nint main(void) { printf(\"%d\\n\", a_one() + a_two()); return 0; }\n");
    put("a.c", "int a_data = 7;\nint a_weak(void) { return 1; }\n__attribute__((visibility(\"hidden\"))) int a_hidden(void) { return 2; }\n"
               "int a_unused(void) { return 9; }\nint a_one(void) { return a_weak() + a_hidden(); }\nint a_two(void) { return a_data; }\n");
    put("use.c", "#include <stdio.h>\nint which(void), a_one(void);\nint main(void) { printf(\"%d\\n\", which() * 10 + a_one()); return 0; }\n");
    put("weak.c", "__attribute__((weak)) int weak_one(void) { return 1; }\n");
    put("maybe.c", "extern int which(void) __attribute__((weak_import)), puts(const char *) __attribute__((weak_import));\nint maybe(void) { return which && puts ? which() : 0; }\n");
    put("absent.c", "extern int nowhere(void) __attribute__((weak_import));\nint main(void) { return nowhere ? nowhere() : 0; }\n");
    put("one.c", "int which(void) { return 1; }\nint one_more(void) { return 11; }\n");
    put("two.c", "int which(void) { return 2; }\nint two_more(void) { return 22; }\n");
    put("objc.m", "#import <Foundation/Foundation.h>\nint main(void) { @autoreleasepool { if (!NSClassFromString(@\"NSObject\")) NSLog(@\"x\"); NSObject *o = [NSObject new]; CFStringRef s = CFStringCreateWithCString(0, \"y\", kCFStringEncodingUTF8);\n"
                  "puts([o isKindOfClass:[NSObject class]] && s ? \"yes\" : \"no\"); CFRelease(s); } return 0; }\n");
    put("catch.cc", "#include <cstdio>\nstruct D { ~D() { puts(\"d\"); } };\nint main() { try { D d; throw 1; } catch (int i) { printf(\"%d\\n\", i); } return 0; }\n");
    put("asks.c", "__asm__(\".linker_option \\\"-lz\\\"\");\nconst char *zlibVersion(void);\nint main(void) { return !zlibVersion(); }\n");
    put("list", "# comment\n_main\n_a_o*\n");
    if (sh("for f in main.c a.c weak.c maybe.c absent.c use.c one.c two.c objc.m asks.c catch.cc; do xcrun clang -target arm64-apple-macos15.0 -O1 -c $f || exit 1; done;"
           "cp main.o main2.o && xcrun libtool -static -o libtwo.a two.o 2>/dev/null &&"
           "xcrun clang -target arm64-apple-macos15.0 -dynamiclib -install_name \"$PWD/libone.dylib\" one.o -o libone.dylib")) {
        puts("the fixtures do not build");
        exit(2);
    }
}

static void every_option(void) {
    for (size_t i = 0; i < sizeof(options) / sizeof(options[0]); ++i) {
        const Option *o = &options[i];
        char args[512], says[128];
        int n = snprintf(args, sizeof(args), "main.o a.o -lSystem %s%s", o->text, o->prefix ? "x" : "");
        for (int k = 0; k < o->words; ++k) n += snprintf(args + n, sizeof(args) - (size_t)n, " 1");
        if (o->effect == DO) continue; /* the cases above */
        int theirs, ours = link_both(args, &theirs);
        if (o->effect == NONE) check(ours == 0 && sh("./our.out > our.run && grep -qx 10 our.run") == 0, o->text, "should have no effect");
        else {
            check(ours == 3 && access("our.out", F_OK), o->text, "should be refused");
            snprintf(says, sizeof(says), "grep -qF -- '%s' our.log", o->text);
            check(sh(says) == 0, o->text, "the message does not name it");
        }
    }
}

int main(int argc, char **argv) {
    if (argc != 3 || !realpath(argv[1], linker)) { fputs("usage: link_ld PATH/rapid-ld WORKDIR\n", stderr); return 2; }
    FILE *f = popen("xcrun --show-sdk-path", "r");
    if (!f || !fgets(sdk, sizeof(sdk), f) || pclose(f)) return 2;
    sdk[strcspn(sdk, "\n")] = 0;
    if (mkdir(argv[2], 0755) || chdir(argv[2])) { perror(argv[2]); return 2; }
    fixtures();
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) run_case(&cases[i]);
    every_option();
    printf("link_ld: %u checks, %u failures\n", checks, failures);
    return failures != 0;
}
