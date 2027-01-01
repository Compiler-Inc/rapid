/*
 * tests.h: the parts of the test program, see main.c.
 */
#ifndef P16_TESTS_H
#define P16_TESTS_H

#include "arena.h"

int names_main(int argc, char **argv);
int links_main(int argc, char **argv);
int bridge_main(int argc, char **argv);
int text_main(void);
char *read_file(Arena *arena, const char *path);       /* ends the program if there is no such file */

#endif
