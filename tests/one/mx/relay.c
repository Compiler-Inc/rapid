/* The executable plugin in run.sh handles requests in process. A sandboxed plugin cannot launch a server. */
#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

extern char *plugin_expand(const char *request, size_t size);

static int all(int file, char *at, size_t n, int writes) {
    while (n) {
        const ssize_t k = writes ? write(file, at, n) : read(file, at, n);
        if (k < 0 && errno == EINTR) continue;
        if (k <= 0) return 0;
        at += k;
        n -= (size_t)k;
    }
    return 1;
}

static char *take(int file, uint64_t *n) {
    if (!all(file, (char *)n, 8, 0) || *n > (1u << 24)) return NULL;
    char *text = calloc(*n + 1, 1);
    if (text && all(file, text, *n, 0)) return text;
    free(text);
    return NULL;
}

static int give(int file, const char *text) {
    uint64_t n = strlen(text);
    return all(file, (char *)&n, 8, 1) && all(file, (char *)text, n, 1);
}

int main(void) {
    uint64_t n;
    for (char *question; (question = take(0, &n)) != NULL;) {
        char *answer = plugin_expand(question, n);
        free(question);
        const int sent = answer && give(1, answer);
        free(answer);
        if (!sent) return 1;
    }
    return 0;
}
