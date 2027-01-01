#ifndef HOLDER_H
#define HOLDER_H

struct Holder {
    int kind;
    union {
        int i;
        float f;
    };
};

#endif
