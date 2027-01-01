/*
 * main.c: runs the tests of package P08. Arguments: number of random programs, first seed.
 */
#include "world.h"

int main(int argc, char **argv) {
    uint32_t programs = argc > 1 ? (uint32_t)strtoul(argv[1], NULL, 10) : 2000;
    uint64_t seed = argc > 2 ? strtoull(argv[2], NULL, 10) : 1;
    int bad = test_flow() + test_verify() + test_init() + test_edge();
    bad += test_random(programs, seed) + test_owner(programs * 4, seed) + test_corrupt(programs * 4, seed) +
           test_region(programs * 5, seed);
    printf("%s\n", bad ? "FAILED" : "ok");
    return bad != 0;
}
