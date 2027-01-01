/* Links programs with data in __DATA_DIRTY twice, with the platform linker and
 * with ours, and compares what they print and the sections of that segment.
 * Needs the platform compilers. usage: test path/to/rapid-ld */
#define _DARWIN_C_SOURCE 1
#include <errno.h>
#include <limits.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static unsigned checks, failures;
static char tool[PATH_MAX];

static bool check(bool ok, const char *title, const char *what) {
    ++checks;
    if (!ok) {
        ++failures;
        fprintf(stderr, "%s: %s\n", title, what);
    }
    return ok;
}

/* Runs a shell command and returns its exit status, or -1 for a signal. */
static int shell(const char *command) {
    pid_t child = fork();
    if (child < 0) return -1;
    if (!child) {
        alarm(60);
        execl("/bin/sh", "sh", "-c", command, (char *)NULL);
        _exit(127);
    }
    int status = 0;
    pid_t result;
    do result = waitpid(child, &status, 0); while (result < 0 && errno == EINTR);
    return result == child && WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

static char *read_all(const char *path, size_t *size) {
    FILE *file = fopen(path, "rb");
    if (!file) return NULL;
    char *data = NULL;
    long length = fseek(file, 0, SEEK_END) ? -1 : ftell(file);
    if (length >= 0 && !fseek(file, 0, SEEK_SET) && (data = malloc((size_t)length + 1))) {
        *size = fread(data, 1, (size_t)length, file);
        data[*size] = 0;
    }
    fclose(file);
    return data;
}

static bool write_all(const char *path, const char *text) {
    FILE *file = fopen(path, "wb");
    if (!file) return false;
    bool ok = fputs(text, file) >= 0;
    return !fclose(file) && ok;
}

static bool same_files(const char *a, const char *b) {
    size_t n = 0, m = 0;
    char *x = read_all(a, &n), *y = read_all(b, &m);
    bool ok = x && y && n && n == m && !memcmp(x, y, n);
    free(x);
    free(y);
    return ok;
}

/* The segment command, all but its addresses, then the name, segment, size,
 * type and attributes of each section. Two layouts agree if these do. */
static bool describe(const char *path, char out[4096]) {
    size_t size = 0, used = 0;
    char *image = read_all(path, &size);
    uint32_t words[4] = {0};
    bool found = false;
    if (!image || size < 32) { free(image); return false; }
    memcpy(words, image + 16, 8);
    const char *cmd = image + 32;
    for (uint32_t i = 0; i < words[0] && !found; ++i) {
        uint32_t head[2], tail[4];
        uint64_t extent[4];
        memcpy(head, cmd, 8);
        if (head[0] == 0x19 && !strncmp(cmd + 8, "__DATA_DIRTY", 16)) {
            memcpy(extent, cmd + 24, 32);
            memcpy(tail, cmd + 56, 16);
            found = true;
            used = (size_t)snprintf(out, 4096, "vm %llu file %llu prot %u %u flags %u\n",
                                    (unsigned long long)extent[1], (unsigned long long)extent[3],
                                    tail[0], tail[1], tail[3]);
            for (uint32_t j = 0; j < tail[2] && used < 4000; ++j) {
                const char *s = cmd + 72 + 80 * j;
                uint64_t bytes;
                uint32_t flags;
                memcpy(&bytes, s + 40, 8);
                memcpy(&flags, s + 64, 4);
                used += (size_t)snprintf(out + used, 4096 - used, "%.16s %llu %x\n", s,
                                         (unsigned long long)bytes, flags);
            }
        }
        cmd += head[1];
    }
    free(image);
    return found;
}

static const char c_source[] =
    "#include <stdio.h>\n"
    "#define DIRTY(s) __attribute__((used, section(\"__DATA_DIRTY,\" s)))\n"
    "int clean = 5, zero;\n"
    "DIRTY(\"__data\") int d1 = 7;\n"
    "DIRTY(\"__data\") int *d2 = &clean;\n"
    "DIRTY(\"__data\") int (*d3)(const char *) = puts;\n"
    "DIRTY(\"__zz\") int *z1 = &d1;\n"
    "DIRTY(\"__aa\") int **a1 = &z1;\n"
    "DIRTY(\"__const\") int *const c1 = &clean;\n"
    "DIRTY(\"__objc_data\") long od[4] = {1, 2, 3, 4};\n"
    "__attribute__((section(\"__DATA_DIRTY,__data\"))) int unused = 9;\n"
    "__attribute__((section(\"__DATA_DIRTY,__gone\"))) int unused2 = 9;\n"
    "extern char ss __asm(\"section$start$__DATA_DIRTY$__zz\"), se __asm(\"section$end$__DATA_DIRTY$__zz\");\n"
    "extern char gs __asm(\"segment$start$__DATA_DIRTY\"), ge __asm(\"segment$end$__DATA_DIRTY\");\n"
    "extern char ns __asm(\"section$start$__DATA_DIRTY$__no\"), ne __asm(\"section$end$__DATA_DIRTY$__no\");\n"
    "extern int zb[], zc[];\n"
    "int main(void) {\n"
    "    d3(\"through a pointer\");\n"
    "    int sum = 0;\n"
    "    for (int i = 0; i < 10000; ++i) sum += zb[i] + zc[i % 8];\n"
    "    zb[9999] = 3; zc[7] = 4; d1 += zb[9999] + zc[7]; clean += zero;\n"
    "    printf(\"%d %d %d %d %d %ld\\n\", sum, *d2, **a1, *z1, *c1, od[3]);\n"
    "    printf(\"%d %d %d %d\\n\", &ss == (char *)&z1, (int)(&se - &ss), (int)(&ne - &ns), (int)(&ge - &gs));\n"
    "    return 0;\n"
    "}\n";

static const char zero_source[] =
    ".zerofill __DATA_DIRTY,__bss,_zb,40000,4\n.globl _zb\n"
    ".zerofill __DATA_DIRTY,__common,_zc,32,3\n.globl _zc\n"
    ".section __DATA_DIRTY,__page\n.p2align 14\n_far: .quad _far+3\n.quad _puts\n"
    ".no_dead_strip _far\n.subsections_via_symbols\n";

/* Only zero-fill, which takes no space in the file. */
static const char only_source[] =
    "#include <stdio.h>\nextern int zb[], zc[];\n"
    "int main(void) { zb[5000] = 2; zc[1] = 3; printf(\"%d %d\\n\", zb[5000] + zc[1], zb[1]); return 0; }\n";

static const char only_zero[] =
    ".zerofill __DATA_DIRTY,__bss,_zb,40000,4\n.globl _zb\n"
    ".zerofill __DATA_DIRTY,__common,_zc,32,3\n.globl _zc\n.subsections_via_symbols\n";

static const char start_source[] =
    "#include <stdio.h>\n"
    "extern _Thread_local int first, second;\n"
    "void early(void) { puts(\"early\"); }\n"
    "void late(void) { puts(\"late\"); }\n"
    "int main(void) { second += 2; printf(\"%d %d\\n\", first, second); return 0; }\n";

static const char start_data[] =
    ".section __DATA_DIRTY,__mod_init_func,mod_init_funcs\n.p2align 3\n.quad _early\n"
    ".section __DATA_DIRTY,__mod_term_func,mod_term_funcs\n.p2align 3\n.quad _late\n"
    ".section __DATA,__thread_data,thread_local_regular\n.p2align 2\n_first$tlv$init: .long 41\n"
    ".section __DATA_DIRTY,__thread_vars,thread_local_variables\n.p2align 3\n"
    ".globl _first\n_first: .quad __tlv_bootstrap\n.quad 0\n.quad _first$tlv$init\n"
    ".globl _second\n_second: .quad __tlv_bootstrap\n.quad 0\n.quad _second$tlv$init\n"
    ".tbss _second$tlv$init,4,2\n.subsections_via_symbols\n";

static const char objc_source[] =
    "#import <Foundation/Foundation.h>\n#import <objc/runtime.h>\n"
    "@protocol Speaker <NSObject> - (int)v; @end\n"
    "@interface Foo : NSObject <Speaker> { int k; } @property(copy) NSString *n; @end\n"
    "@implementation Foo - (int)v { return 41 + k; } + (void)load { puts(\"load\"); } @end\n"
    "@interface Foo (More) - (int)w; @end\n"
    "@implementation Foo (More) - (int)w { return 1; } @end\n"
    "int main(void) { @autoreleasepool {\n"
    "    Foo *f = [Foo new]; f.n = @\"name\";\n"
    "    printf(\"%d %s %d %s\\n\", [f v] + [f w], f.n.UTF8String,\n"
    "           [f conformsToProtocol:@protocol(Speaker)], class_getName([f class]));\n"
    "} return 0; }\n";

static const char swift_source[] =
    "@section(\"__DATA_DIRTY,__data\") @used var counter: Int = 40\n"
    "@section(\"__DATA_DIRTY,__data\") @used var other: Int32 = 2\n"
    "class Animal { var n = \"cat\"; func speak() -> String { \"I am \\(n)\" } }\n"
    "final class Dog: Animal { override func speak() -> String { \"dog \" + super.speak() } }\n"
    "protocol P { func f() -> Int }\n"
    "struct S: P { func f() -> Int { counter + Int(other) } }\n"
    "let xs: [any P] = [S()]\n"
    "counter += 1\n"
    "print(xs.map { $0.f() }, Dog().speak(), Animal().speak(), counter)\n";

static const char library_source[] =
    "extern int puts(const char *);\n"
    "#define DIRTY __attribute__((section(\"__DATA_DIRTY,__data\")))\n"
    "static const char text[] = \"from a library\";\n"
    "DIRTY const char *message = text;\n"
    "DIRTY int (*print)(const char *) = puts;\n"
    "extern int zb[], zc[];\n"
    "DIRTY int *inside = &zb[100];\n"
    "int count(void) { print(message); return ++zb[100] + *inside + zc[0]; }\n";

static const char user_source[] =
    "#include <stdio.h>\nextern const char *message; int count(void);\n"
    "int main(void) { int a = count(); message = \"changed\"; printf(\"%d\\n\", a + count()); return 0; }\n";

typedef struct Program {
    const char *title, *inputs, *extra;
    bool sections; /* the segment must be the same, not only the output */
} Program;

#define SWIFT "-lobjc -lswiftCore -lswift_Concurrency -lswift_StringProcessing"
#define APPKIT "-framework Foundation -lobjc"
static const Program programs[] = {
    {"C data and zero-fill", "c.o zero.o", "", true},
    {"C, stripped", "c.o zero.o", "-dead_strip", true},
    {"only zero-fill", "only.o onlyzero.o", "", true},
    /* The platform turns initializers into offsets in __TEXT, so only the
     * output can be the same. */
    {"initializers and thread-locals", "start.o startdata.o", "", false},
    {"Objective-C class data", "class.o", APPKIT, true},
    {"Objective-C class data, stripped", "class.o", APPKIT " -dead_strip", true},
    {"Objective-C, everything", "all.o", APPKIT, true},
    {"Objective-C, everything, stripped", "all.o", APPKIT " -dead_strip", true},
    {"Swift globals", "swift.o", SWIFT, true},
    {"Swift globals, stripped", "swift.o", SWIFT " -dead_strip", true},
    {"Swift data and zero-fill", "swiftall.o", SWIFT, true},
    {"Swift data and zero-fill, stripped", "swiftall.o", SWIFT " -dead_strip", true},
};

#define LINK(linker, platform, sdk) linker " -arch arm64 -platform_version " platform " -syslibroot \"$" sdk "\" "
#define MAC(linker) LINK(linker, "macos 14.0 26.0", "SDK") "-L\"$SDK/usr/lib/swift\" -lSystem "
#define PHONE(linker) LINK(linker, "ios-simulator 17.0 26.0", "SIM") "-lSystem "
#define THEIRS "\"$LD\""
#define OURS "\"$RLD\""

static bool prepare(void) {
    static const char *const files[][2] = {
        {"c.c", c_source}, {"zero.s", zero_source}, {"only.c", only_source}, {"onlyzero.s", only_zero},
        {"start.c", start_source}, {"startdata.s", start_data}, {"objc.m", objc_source},
        {"swift.swift", swift_source}, {"library.c", library_source}, {"user.c", user_source},
    };
    for (size_t i = 0; i < sizeof(files) / sizeof(files[0]); ++i)
        if (!write_all(files[i][0], files[i][1])) return false;
    /* The attribute cannot name classes and hidden globals, so change the
     * sections in the assembly. */
    return !shell(
        "set -e; cc() { xcrun clang -arch arm64 -mmacosx-version-min=14.0 -O1 \"$@\"; }\n"
        "sw() { xcrun swiftc -target arm64-apple-macos14.0 -O -module-name dirty swift.swift \"$@\"; }\n"
        "for f in c.c zero.s only.c onlyzero.s start.c startdata.s library.c user.c; do cc -c $f; done\n"
        "cc -fobjc-arc -S objc.m\n"
        "sed 's/__DATA,__objc_data/__DATA_DIRTY,__objc_data/;s/__DATA,__data/__DATA_DIRTY,__data/;"
        "s/__DATA,__objc_ivar/__DATA_DIRTY,__objc_ivar/' objc.s > class.s; cc -c class.s\n"
        "sed 's/__DATA,__/__DATA_DIRTY,__/' objc.s > all.s; cc -c all.s\n"
        "sed 's/__DATA,__thread/__DATA_DIRTY,__thread/' startdata.s > startall.s; cc -c startall.s\n"
        "sw -emit-object -o swift.o; sw -S -o swift.s\n"
        "sed 's/__DATA,__data/__DATA_DIRTY,__data/;s/__DATA,__objc_data/__DATA_DIRTY,__objc_data/;"
        "s/^\\.zerofill __DATA,/.zerofill __DATA_DIRTY,/' swift.s > swiftall.s; cc -c swiftall.s\n"
        "for f in c.c zero.s; do xcrun -sdk iphonesimulator clang -target arm64-apple-ios17.0-simulator "
        "-O1 -c $f -o sim_$f.o; done\n");
}

static void compare_sections(const char *title, const char *theirs, const char *ours) {
    char a[4096] = "", b[4096] = "";
    if (!check(describe(theirs, a) && describe(ours, b), title, "no __DATA_DIRTY segment")) return;
    if (!check(!strcmp(a, b), title, "the segments differ")) fprintf(stderr, "platform:\n%sours:\n%s", a, b);
}

static void run_program(const Program *p) {
    char command[1024];
    snprintf(command, sizeof(command), MAC(THEIRS) "%s %s -o theirs", p->inputs, p->extra);
    if (!check(!shell(command), p->title, "the platform linker failed")) return;
    snprintf(command, sizeof(command), MAC(OURS) "%s %s -o ours -map ours.map", p->inputs, p->extra);
    if (!check(!shell(command), p->title, "our linker failed")) return;
    int status = shell("./theirs > theirs.txt 2>&1");
    check(!status && shell("./ours > ours.txt 2>&1") == status, p->title, "bad exit status");
    check(same_files("theirs.txt", "ours.txt"), p->title, "the programs print different text");
    check(!shell("codesign --verify --strict ours && dyld_info -validate_only ours > /dev/null"), p->title, "not a valid image");
    if (!p->sections) return;
    compare_sections(p->title, "theirs", "ours");
    check(!shell("grep -q '__DATA_DIRTY' ours.map"), p->title, "the map lacks the segment");
}

/* Either library must work for a program linked against the other. */
static void run_library(void) {
    static const char title[] = "library";
    if (!check(!shell("set -e; mkdir theirs.d ours.d; I='-dylib -install_name @rpath/libdirty.dylib'\n"
                      MAC(THEIRS) "$I library.o onlyzero.o -o theirs.d/libdirty.dylib\n"
                      MAC(OURS) "$I library.o onlyzero.o -o ours.d/libdirty.dylib\n"
                      MAC(THEIRS) "user.o theirs.d/libdirty.dylib -rpath @executable_path/theirs.d -o theirs\n"
                      MAC(OURS) "user.o ours.d/libdirty.dylib -rpath @executable_path/ours.d -o ours\n"),
               title, "a link failed")) return;
    check(!shell("./theirs > theirs.txt 2>&1 && ./ours > ours.txt 2>&1"), title, "bad exit status");
    check(same_files("theirs.txt", "ours.txt"), title, "the programs print different text");
    compare_sections(title, "theirs.d/libdirty.dylib", "ours.d/libdirty.dylib");
}

/* The platform refuses a thread-local template apart from the rest of them.
 * Ours moves it, and the program must print what the other form prints. */
static void run_template(void) {
    static const char title[] = "thread-local template";
    if (!check(!shell("set -e\n" MAC(THEIRS) "start.o startdata.o -o theirs\n"
                      MAC(OURS) "start.o startall.o -o ours 2> ours.log\n"
                      "grep -q 'warning: thread-local section __DATA_DIRTY,__thread_data' ours.log"),
               title, "a link failed or gave no warning")) return;
    check(!shell("./theirs > theirs.txt 2>&1 && ./ours > ours.txt 2>&1"), title, "bad exit status");
    check(same_files("theirs.txt", "ours.txt"), title, "the programs print different text");
}

/* Nothing starts a simulator here, so this compares only the images. */
static void link_phone(void) {
    static const char title[] = "simulator";
    if (!check(!shell("set -e\n" PHONE(THEIRS) "sim_c.c.o sim_zero.s.o -o theirs\n"
                      PHONE(OURS) "sim_c.c.o sim_zero.s.o -o ours\n"
                      "codesign --verify --strict ours; dyld_info -validate_only ours > /dev/null"), title, "a link failed")) return;
    compare_sections(title, "theirs", "ours");
}

int main(int argc, char **argv) {
    char cwd[PATH_MAX], temp[] = "dirty.XXXXXX", command[64];
    if (argc != 2) {
        fprintf(stderr, "usage: %s path/to/rapid-ld\n", argv[0]);
        return 2;
    }
    if (!realpath(argv[1], tool) || !getcwd(cwd, sizeof(cwd)) || !mkdtemp(temp) || chdir(temp)) {
        perror(argv[1]);
        return 1;
    }
    setenv("RLD", tool, 1);
    /* Ask for the paths once. Every later command inherits them. */
    if (!shell("xcrun -f ld > ld.path && xcrun --show-sdk-path > sdk.path && "
               "xcrun -sdk iphonesimulator --show-sdk-path > sim.path")) {
        static const char *const names[][2] = {{"LD", "ld.path"}, {"SDK", "sdk.path"}, {"SIM", "sim.path"}};
        for (size_t i = 0; i < 3; ++i) {
            size_t size = 0;
            char *path = read_all(names[i][1], &size);
            if (path) {
                path[strcspn(path, "\n")] = 0;
                setenv(names[i][0], path, 1);
            }
            free(path);
        }
    }
    if (check(getenv("LD") && getenv("SDK") && getenv("SIM") && prepare(), "inputs", "could not compile them")) {
        for (size_t i = 0; i < sizeof(programs) / sizeof(programs[0]); ++i) run_program(programs + i);
        run_library();
        run_template();
        link_phone();
    }
    if (chdir(cwd)) return 1;
    snprintf(command, sizeof(command), "rm -rf %s", temp);
    if (shell(command)) return 1;
    printf("%u checks, %u failures\n", checks, failures);
    return failures != 0;
}
