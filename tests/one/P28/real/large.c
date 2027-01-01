/* Writes a types.swift with one enum of N cases, one of N/8 payloads, a struct of N/8 fields and N/8 small structs:  large N */
#include <stdio.h>
#include <stdlib.h>

int main(int argc, char **argv) {
    int n = argc > 1 ? atoi(argv[1]) : 1000;
    printf("final class Cls { var a: Int = 0 }\nenum Flat {\n");
    for (int i = 0; i < n; i++) printf("    case c%d\n", i);
    printf("}\nenum Loaded {\n");
    for (int i = 0; i < n / 8; i++) printf("    case p%d(%s)\n    case q%d\n", i, i % 3 ? "Cls" : "Int", i);
    printf("}\nstruct Fields {\n");
    for (int i = 0; i < n / 8; i++) printf("    var f%d: %s\n", i, i % 2 ? "Cls" : "Int");
    printf("}\n");
    for (int i = 0; i < n / 8; i++) printf("struct S%d { var a: Cls; var b: Int; var c: Cls }\n", i);
    printf("var s0: Flat\nvar s1: Loaded\nvar s2: Fields\n");
    for (int i = 0; i < n / 8; i++) printf("var t%d: S%d\n", i, i);
    return 0;
}
