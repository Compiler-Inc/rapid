typedef union {
    unsigned char storage[4100];
    unsigned count;
} Workspace;
struct Packet {
    unsigned char tag;
    Workspace body;
    unsigned tail;
};
static inline unsigned read_count(const Workspace *w) { return w->count; }
