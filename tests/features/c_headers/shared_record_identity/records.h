struct Row {
    struct Row *next;
    struct Hidden *handle;
    struct timeval *stamp;
    const struct timeval *limit;
};
struct linger { int l_onoff; int l_linger; };
