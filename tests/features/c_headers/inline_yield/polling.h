static inline int poll_steps(int remaining) {
    int steps = 0;
    while (remaining > 0) {
        __asm__("yield");
        ++steps;
        remaining -= 2;
    }
    __asm__ volatile ("yield");
    return steps;
}
