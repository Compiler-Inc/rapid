/* Runs the tests of package P42: `P42 [ifconfig [conditions|trees|interfaces|speed] | expand [decls|other] |
 * size [long|module|body]]`, in
 * this folder or from the top of the tree. */
#include "support.h"

#include <stdio.h>
#include <string.h>

int main(int argc, char **argv) {
    p42_enter_work_folder();
    const char *part = argc > 1 ? argv[1] : "", *what = argc > 2 ? argv[2] : "";
    if (!*part || strcmp(part, "ifconfig") == 0) p42_ifconfig_tests(what);
    if (!*part || strcmp(part, "expand") == 0) p42_expand_tests(what);
    if (!*part || strcmp(part, "size") == 0) p42_size_tests(what);
    printf("P42: %d checks, %d failed\n", p42_checks, p42_failures);
    p42_leave_work_folder();
    return p42_failures ? 1 : 0;
}
