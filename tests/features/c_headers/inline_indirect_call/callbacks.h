typedef int (*Transform)(signed char, unsigned short, double);
static inline int invoke(Transform transform, int x) {
    return transform(x, 65000, 4.5) + (*transform)(-2, 8, 1.5);
}

typedef void (*Update)(int *);
static inline int applyUpdate(Update update, int value) {
    if (update) update(&value);
    return value;
}
