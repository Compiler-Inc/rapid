/* Runs `path` in a process of its own for each way through its decisions, so that a path may end anywhere. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

#ifndef SHOWN
#define SHOWN 14
#endif
#ifndef LONGEST
#define LONGEST 7
#endif
typedef struct Way { uint8_t choice[LONGEST], ways[LONGEST]; uint32_t choices, cut; } Way;
static Way *way;

uint32_t p20_choose(uint32_t ways);
void p20_end(void);
void p20_run(const char *name, void (*path)(void));

uint32_t p20_choose(uint32_t ways) {
    if (way->choices == LONGEST) p20_end();
    way->ways[way->choices] = (uint8_t)ways;
    return way->choice[way->choices++];
}

void p20_end(void) {
    way->cut = 1;
    printf("..\n");
    fflush(stdout);
    _exit(0);
}

static int next(void) {
    for (uint32_t i = way->choices; i > 0; i--) {
        if (way->choice[i - 1] + 1 >= way->ways[i - 1]) continue;
        way->choice[i - 1]++;
        memset(way->choice + i, 0, LONGEST - i);
        return 1;
    }
    return 0;
}

void p20_run(const char *name, void (*path)(void)) {
    if (!way) way = mmap(NULL, sizeof *way, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANON, -1, 0);
    memset(way, 0, sizeof *way);
    uint32_t paths = 0, cut = 0;
    printf("\n%s\n", name);
    for (int more = 1; more; paths++) {
        way->choices = way->cut = 0;
        fflush(stdout);
        pid_t pid = fork();
        if (!pid) {
            if (paths >= SHOWN) (void)!freopen("/dev/null", "w", stdout);
            printf("  ");
            path();
            fflush(stdout);
            _exit(0);
        }
        int status = 0;
        waitpid(pid, &status, 0);
        if (status) printf("  crashed with %d\n", status);
        cut += way->cut;
        more = next();
    }
    if (paths > SHOWN) printf("  %u paths, %u of them left after %d decisions\n", paths, cut, LONGEST);
}
