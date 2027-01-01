#pragma STDC FP_CONTRACT OFF

static inline double combined(double a, double b, double c) {
#pragma STDC FP_CONTRACT ON
    return a * b + c;
}

static inline double separate(double a, double b, double c) {
    return a * b + c;
}

static inline double localEnvironment(double a, double b, double c) {
#pragma STDC FENV_ACCESS ON
    return a * b + c;
}

#pragma clang fp reassociate(on)
static inline double reordered(double a, double b, double c) {
    return a * b + c;
}

#pragma STDC FP_CONTRACT ON
static inline double localSeparate(double a, double b, double c) {
#pragma clang fp reassociate(on) contract(off)
    return a * b + c;
}

static inline double restored(double a, double b, double c) {
    return a * b + c;
}
