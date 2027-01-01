#ifndef PROPS_H
#define PROPS_H

struct Box {
    int value;
};

__attribute__((swift_name("getter:Box.doubled(self:)")))
int box_get_doubled(struct Box b);

__attribute__((swift_name("setter:Box.doubled(self:newValue:)")))
void box_set_doubled(struct Box *b, int v);

__attribute__((swift_name("getter:globalCount()")))
int get_global_count(void);

__attribute__((swift_name("setter:globalCount(newValue:)")))
void set_global_count(int v);

#endif
