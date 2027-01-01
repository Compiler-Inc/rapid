struct Table {
    unsigned rows;
    struct { unsigned short offset, count; } entries[3];
};
