typedef struct Part { int value; } Part;
typedef struct {
    unsigned char gap[32 - sizeof(_Atomic Part *)];
    Part *current;
    int count;
} Buffer;
typedef struct {
    unsigned char gap[16 - sizeof(_Atomic(unsigned int))];
    unsigned int state;
} Slot;
