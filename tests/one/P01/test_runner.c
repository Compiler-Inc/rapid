/* one_test itself: what it says and how it ends for input that is empty, odd or damaged. It is started like by hand. */
#include "check.h"

#include "one.h"

#include <errno.h>
#include <fcntl.h>
#include <libgen.h>
#include <spawn.h>
#include <stdlib.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;

typedef struct Bench {
    Arena arena;
    const char *runner, *folder;
} Bench;

typedef struct Ran {
    int status;
    const char *out, *err;
} Ran;

static const char *read_back(Bench *b, const char *path) {
    OneText text = {.arena = &b->arena};
    one_text(&text, "%s", "");
    FILE *f = fopen(path, "rb");
    for (int c; f && (c = getc(f)) != EOF;) one_text(&text, "%c", c);
    if (f) fclose(f);
    return text.items;
}

static Ran run(Bench *b, const char *command, const char *argument) {
    const char *out = one_printf(&b->arena, "%s/out", b->folder), *err = one_printf(&b->arena, "%s/err", b->folder);
    char *argv[] = {one_printf(&b->arena, "%s", b->runner), one_printf(&b->arena, "%s", command),
                    argument ? one_printf(&b->arena, "%s", argument) : NULL, NULL};
    posix_spawn_file_actions_t files;
    posix_spawn_file_actions_init(&files);
    posix_spawn_file_actions_addopen(&files, 1, out, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    posix_spawn_file_actions_addopen(&files, 2, err, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    pid_t pid = 0;
    int status = -1;
    if (!posix_spawn(&pid, b->runner, &files, NULL, argv, environ))
        while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    posix_spawn_file_actions_destroy(&files);
    return (Ran){WIFEXITED(status) ? WEXITSTATUS(status) : -1, read_back(b, out), read_back(b, err)};
}

/* The command on a file with this content. */
static Ran on_text(Bench *b, const char *command, const char *text, size_t length) {
    const char *path = one_printf(&b->arena, "%s/input", b->folder);
    FILE *f = fopen(path, "wb");
    CHECK(f && fwrite(text, 1, length, f) == length);
    if (f) fclose(f);
    return run(b, command, path);
}

static void nothing_but_declarations(Bench *b) {
    static const char *const passes[] = {
        "",
        "// only a comment\n",
        "decls {\n  // it is } here\n  struct A {}\n}\n",
        "decls { @available(*, deprecated, message: \"a } \\\" b\") struct A {} /* } */ }\n",
    };
    for (size_t i = 0; i < sizeof(passes) / sizeof(passes[0]); i++) {
        Ran tree = on_text(b, "tt", passes[i], strlen(passes[i]));
        CHECK(tree.status == 0);
        CHECK_STR(tree.err, "");
    }
}

static void damaged(Bench *b) {
    static const char hidden[] = "decls { struct A {} }\n\0 garbage ((((";
    static const char *const commands[] = {"tt", "ir", "abi", "tt-to-ir"};
    for (size_t i = 0; i < sizeof(commands) / sizeof(commands[0]); i++) {
        Ran nul = on_text(b, commands[i], hidden, sizeof(hidden) - 1);
        CHECK(nul.status == 1 && strstr(nul.err, "byte 22 is NUL"));
        Ran open = on_text(b, commands[i], "decls { struct A {", 18);
        CHECK(open.status == 1 && open.err[0]);
        Ran statement = on_text(b, commands[i], "decls {\nstruct A {}\nprint(1)\n}", 30);
        CHECK(statement.status == 1 && strstr(statement.err, "a statement among declarations"));
    }
}

static void wrong_use(Bench *b) {
    CHECK(run(b, "nonsense", NULL).status == 2);
    CHECK(run(b, "tt", NULL).status == 2);
    CHECK(run(b, "tt", "-m").status == 2);
    CHECK(run(b, "ir-to-obj", "x.ir").status == 2);
    CHECK(run(b, "unit", "no-such-package").status == 1);
    Ran missing = run(b, "ir", "/no/such/file");
    CHECK(missing.status == 1 && strstr(missing.err, "No such file"));
    Ran folder = run(b, "tt", b->folder);
    CHECK(folder.status == 1 && strstr(folder.err, "cannot be read"));
}

int main(int argc, char **argv) {
    (void)argc;
    Bench b = {0};
    arena_init(&b.arena, 0);
    /* <build folder>/tests/one/P01/test_runner */
    b.runner = one_printf(&b.arena, "%s/../../../one_test", dirname(one_printf(&b.arena, "%s", argv[0])));
    const char *temporary = getenv("TMPDIR");
    char *folder = one_printf(&b.arena, "%s/one_runner.XXXXXX", temporary && *temporary ? temporary : "/tmp");
    b.folder = folder;
    if (CHECK(access(b.runner, X_OK) == 0) && CHECK(mkdtemp(folder) != NULL)) {
        nothing_but_declarations(&b);
        damaged(&b);
        wrong_use(&b);
        static const char *const left[] = {"out", "err", "input"};
        for (size_t i = 0; i < sizeof(left) / sizeof(left[0]); i++) unlink(one_printf(&b.arena, "%s/%s", folder, left[i]));
        rmdir(folder);
    }
    arena_free(&b.arena);
    return check_done("runner");
}
