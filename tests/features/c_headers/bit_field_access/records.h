struct Flags {
    unsigned int kind : 5;
    signed int delta : 11;
    unsigned int count : 16;
    unsigned long long stamp;
    unsigned int code : 10;
    unsigned int tail : 22;
};

struct Kinds {
    unsigned char a:4, b:4;
    signed short c:7, d:9;
    unsigned int e:32;
    signed long long f:17, g:47;
};
