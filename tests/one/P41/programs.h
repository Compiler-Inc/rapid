#ifndef RAPIDC_TESTS_P41_PROGRAMS_H
#define RAPIDC_TESTS_P41_PROGRAMS_H

#include <stdint.h>

/* Each as `main`: reader_main with the headers in argv[1], lower_main with the command there. */
int reader_main(int argc, char **argv);
int lower_main(int argc, char **argv);
/* Its status; `rounds` broken texts, made from the functions in the file. Below 1000 the large texts are smaller too. */
int stress_main(const char *path, uint32_t rounds);

#endif /* RAPIDC_TESTS_P41_PROGRAMS_H */
