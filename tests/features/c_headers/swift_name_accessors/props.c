#include "props.h"

static int g_count = 10;

int box_get_doubled(struct Box b) {
    return b.value * 2;
}

void box_set_doubled(struct Box *b, int v) {
    b->value = v / 2;
}

int get_global_count(void) {
    return g_count;
}

void set_global_count(int v) {
    g_count = v;
}
