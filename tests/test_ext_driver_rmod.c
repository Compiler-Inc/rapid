/* Standalone C11 test. Pass the native driver as argv[1] or run from the repo root. The modules are .rapidmod files,
 * which the older path alone reads, so every call names it. The new path has images: tests/link_modules.c. */
#define _DARWIN_C_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <mach-o/loader.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;
static char driver[PATH_MAX], target[256];

static void fail(int line, const char *what) {
    fprintf(stderr, "driver module test, line %d: %s\n", line, what);
    FILE *f = fopen("error.txt", "r");
    if (f) {
        char buf[512];
        while (fgets(buf, sizeof(buf), f)) fputs(buf, stderr);
        fclose(f);
    }
    exit(1);
}
#define CHECK(c) do { if (!(c)) fail(__LINE__, #c); } while (0)

static void run(char *const args[], int expected) {
    posix_spawn_file_actions_t actions;
    CHECK(!posix_spawn_file_actions_init(&actions));
    int flags = O_WRONLY | O_CREAT | O_TRUNC;
    CHECK(!posix_spawn_file_actions_addopen(&actions, STDOUT_FILENO, "output.txt", flags, 0600));
    CHECK(!posix_spawn_file_actions_addopen(&actions, STDERR_FILENO, "error.txt", flags, 0600));
    pid_t pid, child;
    CHECK(!posix_spawnp(&pid, args[0], &actions, NULL, args, environ));
    CHECK(!posix_spawn_file_actions_destroy(&actions));
    int status = 0;
    do child = waitpid(pid, &status, 0); while (child < 0 && errno == EINTR);
    if (child != pid || !WIFEXITED(status) || WEXITSTATUS(status) != expected) {
        for (size_t i = 0; args[i]; ++i) fprintf(stderr, "%s ", args[i]);
        fprintf(stderr, "(status %d, expected exit %d)\n", status, expected);
        fail(__LINE__, "unexpected command result");
    }
}
#define RUN(status, ...) run((char *const[]){"timeout", "5", __VA_ARGS__, NULL}, status)
/* Objects of a library that may evolve are refused, so its interface is written by itself. */
#define LIBRARY(name, ...) do { \
    RUN(0, driver, "--one=off", "-target", target, "-swift-version", "6", "-parse-as-library", "-module-name", name, \
        "-emit-module", "-emit-module-path", "Modules/" name ".rapidmod", \
        "-emit-symbol-graph", "-emit-symbol-graph-dir", "Graphs", "-emit-object", __VA_ARGS__); \
    RUN(0, driver, "--one=off", "-target", target, "-swift-version", "6", "-parse-as-library", "-module-name", name, \
        "-enable-library-evolution", "-emit-module-interface-path", "Surface/" name ".swiftinterface", __VA_ARGS__); \
} while (0)

static void host_target(void) {
    RUN(0, "xcrun", "swiftc", "-print-target-info");
    FILE *f = fopen("output.txt", "r");
    CHECK(f);
    char buf[1024];
    while (fgets(buf, sizeof(buf), f)) {
        const char *key = strstr(buf, "\"triple\"");
        if (key) CHECK(sscanf(key, "\"triple\" : \"%255[^\"]\"", target) == 1);
    }
    CHECK(!fclose(f) && !strncmp(target, "arm64-", 6));
}

static void put(const char *path, const char *text) {
    FILE *f = fopen(path, "wb");
    CHECK(f && fputs(text, f) >= 0 && !fclose(f));
}

static void arm_object(const char *path) {
    FILE *f = fopen(path, "rb");
    struct mach_header_64 h;
    CHECK(f && fread(&h, sizeof(h), 1, f) == 1 && !fclose(f));
    CHECK(h.magic == MH_MAGIC_64 && h.filetype == MH_OBJECT && h.cputype == CPU_TYPE_ARM64);
    CHECK(h.ncmds && h.sizeofcmds);
}

/* Each side output must describe just the current module's public declarations. */
static void validate_outputs(void) {
    static char script[] =
        "import json, sys\n"
        "from pathlib import Path\n"
        "if not __debug__: raise RuntimeError('Assertions required')\n"
        "assert not list(Path('Surface').glob('*.swiftmodule'))\n"
        "legacy = Path('Legacy/MathKit.rapidmod').read_bytes()\n"
        "assert legacy.startswith(b'RMOD1') and b'doubled' in legacy and b'shifted' in legacy\n"
        "apis = {'MathKit': {'doubled','shifted'}, 'Explicit': {'viaExplicit'}, 'Located': {'viaSearch'}, 'AsyncKit': {'increment'}}\n"
        "for name, api in apis.items():\n"
        "    binary = Path('Modules', name + '.rapidmod').read_bytes()\n"
        "    interface = Path('Surface', name + '.swiftinterface').read_text()\n"
        "    text = Path('Graphs', name + '.symbols.json').read_text()\n"
        "    graph = json.loads(text)\n"
        "    assert binary.startswith(b'RMOD2') and b'RMX2' in binary and name.encode() in binary, name\n"
        "    assert interface.startswith('// swift-interface-format-version: 1.0\\n')\n"
        "    assert '-target ' + sys.argv[1] in interface and '-module-name ' + name in interface\n"
        "    assert '-enable-library-evolution' in interface\n"
        "    assert graph['module']['name'] == name and graph['metadata']['formatVersion']\n"
        "    symbols = graph['symbols']\n"
        "    assert len(symbols) == len(api) and {s['names']['title'] for s in symbols} == {k+'(_:)' for k in api}\n"
        "    for s in symbols:\n"
        "        assert s['accessLevel'] == 'public' and s['kind']['identifier'] == 'swift.func'\n"
        "        assert s['identifier']['precise'].startswith('s:' + str(len(name)) + name)\n"
        "    for key in api:\n"
        "        assert key.encode() in binary and 'func ' + key in interface, key\n"
        "    for key in {'internalStep','privateStep'}:\n"
        "        assert key.encode() not in binary and key not in interface and key not in text, key\n"
        "    if name == 'MathKit':\n"
        "        assert {s['location']['uri'].split('/')[-1] for s in symbols} == {'MathKit.swift','More.swift'}\n"
        "        first = next(s for s in symbols if s['names']['title'] == 'doubled(_:)')\n"
        "        assert first['docComment']['lines'][0]['text'] == 'Doubles a whole number.'\n";
    RUN(0, "python3", "-c", script, target);
}

static void compile_modules(void) {
    CHECK(!mkdir("Modules", 0700) && !mkdir("Surface", 0700));
    CHECK(!mkdir("Legacy", 0700));
    put("MathKit.swift",
        "/// Doubles a whole number.\n"
        "public func doubled(_ n: Int) -> Int { n * 2 }\n"
        "private func privateStep(_ n: Int) -> Int { n + 99 }\n");
    put("More.swift",
        "public func shifted(_ n: Int) -> Int { doubled(n) + 7 }\n"
        "internal func internalStep(_ n: Int) -> Int { n - 11 }\n");
    LIBRARY("MathKit", "-j2", "MathKit.swift", "More.swift");
    arm_object("MathKit.o");
    arm_object("More.o");
    RUN(0, driver, "--one=off", "-target", target, "-parse-as-library", "-module-name", "MathKit",
        "--emit-rapidmod", "Legacy/MathKit.rapidmod", "MathKit.swift", "More.swift");
    CHECK(!unlink("MathKit.swift") && !unlink("More.swift"));

    /* Only binary modules are visible to the native consumers. */
    put("Explicit.swift", "import MathKit\n"
        "public func viaExplicit(_ n: Int) -> Int { doubled(n) + 1 }\n");
    put("Located.swift", "import MathKit\n"
        "public func viaSearch(_ n: Int) -> Int { shifted(n) - 1 }\n");
    LIBRARY("Explicit", "--import-rapidmod", "Modules/MathKit.rapidmod", "Explicit.swift");
    LIBRARY("Located", "-I", "Modules", "Located.swift");
    arm_object("Explicit.o");
    arm_object("Located.o");
    put("AsyncKit.swift", "public func increment(_ x: Int) async -> Int { x + 1 }\n");
    LIBRARY("AsyncKit", "AsyncKit.swift");
    arm_object("AsyncKit.o");
    CHECK(!unlink("AsyncKit.swift"));
    validate_outputs();
    RUN(0, driver, "--one=off", "-target", target, "-parse-as-library", "-module-name", "Explicit",
        "--import-rapidmod", "Legacy/MathKit.rapidmod", "-emit-object", "Explicit.swift", "-o", "OldExplicit.o");
    RUN(0, driver, "--one=off", "-target", target, "-parse-as-library", "-module-name", "Located",
        "-ILegacy", "-emit-object", "Located.swift", "-o", "OldLocated.o");
}

static void swift_client(void) {
    put("Client.swift",
        "import MathKit\nimport Explicit\nimport Located\nimport Branch\n"
        "import AsyncKit\n"
        "let total = await withTaskGroup(of: Int.self) { group in\n"
        "  for i in 0..<64 { group.addTask { await increment(i) } }\n"
        "  var result = 0\n"
        "  for await value in group { result += value }\n"
        "  return result\n"
        "}\n"
        "precondition(total == 2080)\n"
        "precondition(selected() == 42)\n"
        "precondition(doubled(21) == 42)\n"
        "precondition(shifted(20) == 47)\n"
        "precondition(viaExplicit(21) == 43)\n"
        "precondition(viaSearch(20) == 46)\n"
        "precondition(viaSearch(-6) == -6)\n");
    RUN(0, "xcrun", "swiftc", "-target", target, "-swift-version", "6", "-warnings-as-errors",
        "-I", "Surface", "-emit-object", "Client.swift", "-o", "Client.o");
    RUN(0, "xcrun", "swiftc", "Client.o", "AsyncKit.o", "MathKit.o", "More.o", "Branch.o", "Explicit.o", "Located.o", "-o", "client");
    RUN(0, "./client");
    RUN(0, "xcrun", "swiftc", "Client.o", "AsyncKit.o", "MathKit.o", "More.o", "Branch.o", "OldExplicit.o", "OldLocated.o", "-o", "older");
    RUN(0, "./older");
}

static void check_discovery(void) {
    put("Broken.rapidmod", "RMOD2");
    CHECK(!link("Broken.rapidmod", "Modules/Broken.rapidmod"));
    put("Branch.swift",
        "#if DISABLED\nimport Broken\n#elseif ENABLED && canImport(MathKit)\n"
        "import MathKit\n#if os(macOS)\npublic func selected() -> Int { doubled(21) }\n"
        "#else\nimport Broken\n#endif\n"
        "#else\nimport Broken\npublic func inactive() -> Int { 0 }\n#endif\n");
    RUN(0, driver, "--one=off", "-target", target, "-parse-as-library", "-I", "Modules", "-D", "ENABLED",
        "-module-name", "Branch", "-enable-library-evolution",
        "-emit-module-interface-path", "Surface/Branch.swiftinterface", "Branch.swift");
    RUN(0, driver, "--one=off", "-target", target, "-parse-as-library", "-I", "Modules", "-D", "ENABLED", "-module-name", "Branch",
        "-emit-object", "-o", "Branch.o", "-emit-symbol-graph-path", "branch.json", "Branch.swift");
    arm_object("Branch.o");
    RUN(0, "python3", "-c", "import json\n"
        "surface = open('Surface/Branch.swiftinterface').read()\n"
        "assert 'func selected' in surface and 'inactive' not in surface and 'Broken' not in surface\n"
        "symbols = json.load(open('branch.json'))['symbols']\n"
        "assert [s['names']['title'] for s in symbols] == ['selected()']\n");

    /* Dropping either prerequisite activates the corrupt import. */
    RUN(1, driver, "--one=off", "-target", target, "-parse-as-library", "-IModules",
        "-emit-symbol-graph-path", "rejected.json", "Branch.swift");
    RUN(1, driver, "--one=off", "-target", target, "-parse-as-library", "-I.", "-DENABLED",
        "-emit-symbol-graph-path", "rejected.json", "Branch.swift");
    CHECK(access("rejected.json", F_OK) != 0);

    CHECK(!link("Modules/MathKit.rapidmod", "Modules/Other.rapidmod"));
    put("Mismatch.swift", "import Other\npublic func value() -> Int { 1 }\n");
    RUN(1, driver, "--one=off", "-target", target, "-parse-as-library", "-IModules",
        "-emit-object", "Mismatch.swift", "-o", "Mismatch.o");
    CHECK(access("Mismatch.o", F_OK) != 0);

    RUN(0, "cp", "Modules/MathKit.rapidmod", "original");
    RUN(1, driver, "--one=off", "-target", target, "-parse-as-library", "-IModules", "-module-name", "Consumer",
        "-emit-module-path", "./Modules/MathKit.rapidmod", "Located.swift");
    RUN(0, "cmp", "original", "Modules/MathKit.rapidmod");

    /* The indirectly loaded module must be protected from overwrites too. */
    put("Chain.swift", "import Located\npublic func chain(_ x: Int) -> Int { viaSearch(x) }\n");
    RUN(0, driver, "--one=off", "-target", target, "-parse-as-library", "-IModules",
        "-emit-object", "Chain.swift", "-o", "Chain.o");
    arm_object("Chain.o");
    RUN(1, driver, "--one=off", "-target", target, "-parse-as-library", "-IModules",
        "-emit-module-path", "Modules/MathKit.rapidmod", "Chain.swift");
    RUN(0, "cmp", "original", "Modules/MathKit.rapidmod");

    CHECK(!link("Broken.rapidmod", "MathKit.rapidmod"));
    RUN(0, driver, "--one=off", "-target", target, "-parse-as-library", "-I.", "--import-rapidmod",
        "Modules/MathKit.rapidmod", "-emit-object", "Explicit.swift", "-o", "Preferred.o");
    arm_object("Preferred.o");
    CHECK(!unlink("MathKit.rapidmod"));
}

static void check_paths(void) {
    put("Conflict.swift", "public func result() -> Int { 42 }\n");
    RUN(1, driver, "--one=off", "-target", target, "-parse-as-library", "--import-rapidmod", "Broken.rapidmod",
        "-emit-object", "Conflict.swift", "-o", "Broken.o");
    CHECK(access("Broken.o", F_OK) != 0);
    RUN(1, driver, "--one=off", "-target", target, "-parse-as-library", "-module-name", "Conflict",
        "-emit-module-path", "out.rapidmod", "-emit-symbol-graph-path", "./out.rapidmod", "-emit-object", "-o", "Conflict.o", "Conflict.swift");
    CHECK(access("out.rapidmod", F_OK) != 0 && access("Conflict.o", F_OK) != 0);
    /* No other compiler reads our own format, and none can use an interface without its private storage. */
    const char *const foreign[] = {"Conflict.swiftmodule", "Conflict"};
    for (size_t i = 0; i < 2; ++i) {
        RUN(1, driver, "--one=off", "-target", target, "-parse-as-library", "-emit-module-path", (char *)foreign[i], "Conflict.swift");
        RUN(1, driver, "--one=off", "-target", target, "-parse-as-library", "-emit-module", "-o", (char *)foreign[i], "Conflict.swift");
        CHECK(access(foreign[i], F_OK) != 0);
    }
    RUN(1, driver, "--one=off", "-target", target, "-parse-as-library", "-emit-module-interface-path", "Conflict.swiftinterface",
        "Conflict.swift");
    CHECK(access("Conflict.swiftinterface", F_OK) != 0);
    RUN(1, driver, "--one=off", "-target", target, "-parse-as-library", "-emit-symbol-graph-path", "./Conflict.o",
        "-emit-object", "-o", "Conflict.o", "Conflict.swift");
    CHECK(access("Conflict.o", F_OK) != 0);
    RUN(0, driver, "--one=off", "-target", target, "-parse-as-library", "-module-name", "Defaults",
        "-emit-module", "-emit-symbol-graph", "Conflict.swift");
    RUN(0, driver, "--one=off", "-target", target, "-parse-as-library", "-module-name", "Defaults",
        "-enable-library-evolution", "-emit-module-interface", "Conflict.swift");
    CHECK(!access("Defaults.rapidmod", R_OK) && !access("Defaults.swiftinterface", R_OK));
    CHECK(!access("Defaults.symbols.json", R_OK) && access("Conflict.o", F_OK) != 0);
    /* Neither the code nor our own format says which layouts may change. */
    RUN(1, driver, "--one=off", "-target", target, "-parse-as-library", "-enable-library-evolution", "-emit-object", "Conflict.swift", "-o", "Evolving.o");
    RUN(1, driver, "--one=off", "-target", target, "-parse-as-library", "-enable-library-evolution", "-emit-module-path", "Evolving.rapidmod", "Conflict.swift");
    CHECK(access("Evolving.o", F_OK) && access("Evolving.rapidmod", F_OK));
    /* A later object error must discard staged metadata. */
    put("Another.swift", "public func another() -> Int { 7 }\n");
    RUN(0, "cp", "Defaults.rapidmod", "saved");
    RUN(1, driver, "--one=off", "-target", target, "-parse-as-library", "-module-name", "New",
        "-emit-module-path", "Defaults.rapidmod", "-emit-symbol-graph",
        "-emit-object", "Conflict.swift", "Another.swift", "-o", "impossible.o");
    RUN(0, "cmp", "saved", "Defaults.rapidmod");
    CHECK(access("New.symbols.json", F_OK));
    RUN(0, "python3", "-c", "import glob,sys; sys.exit(bool(glob.glob('*.tmp')))");
}

static void remove_files(const char *path) {
    DIR *dir = opendir(path);
    CHECK(dir);
    struct dirent *e;
    while ((e = readdir(dir))) {
        if (strcmp(e->d_name, ".") && strcmp(e->d_name, ".."))
            CHECK(!unlinkat(dirfd(dir), e->d_name, 0));
    }
    CHECK(!closedir(dir));
}

int main(int argc, char **argv) {
    CHECK(argc <= 2 && realpath(argc == 2 ? argv[1] : "compiler/rapidc_v6", driver));
    char dir[] = "/tmp/driver-rmod.XXXXXXXX";
    CHECK(mkdtemp(dir) && !chdir(dir));
    host_target();
    compile_modules();
    check_discovery();
    check_paths();
    remove_files("Modules");
    remove_files("Legacy");
    CHECK(!rmdir("Modules") && !rmdir("Legacy"));
    swift_client();
    remove_files("Surface");
    remove_files("Graphs");
    CHECK(!rmdir("Surface") && !rmdir("Graphs"));
    remove_files(".");
    CHECK(!chdir("/") && !rmdir(dir));
    puts("Verified both native module formats, explicit and discovered imports, and Swift calls across five modules");
    return 0;
}
