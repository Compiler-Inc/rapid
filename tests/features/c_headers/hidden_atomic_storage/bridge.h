typedef struct {
    unsigned char head;
    _Atomic(unsigned int) ticks;
    _Atomic(unsigned short) lock;
    unsigned short middle;
    _Atomic(unsigned char) flag;
    unsigned char tail;
} Sample;
