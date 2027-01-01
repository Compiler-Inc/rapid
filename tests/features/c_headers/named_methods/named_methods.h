#ifndef NAMED_METHODS_H
#define NAMED_METHODS_H

#include <stdint.h>

typedef struct CounterHandle {
  void *opaque;
} CounterHandle;

__attribute__((swift_name("CounterHandle.create(start:)")))
CounterHandle counter_create(int32_t start);

__attribute__((swift_name("CounterHandle.add(self:delta:)")))
void counter_add(CounterHandle h, int32_t delta);

__attribute__((swift_name("CounterHandle.value(self:)")))
int32_t counter_value(CounterHandle h);

__attribute__((swift_name("CounterHandle.destroy(self:)")))
void counter_destroy(CounterHandle h);

#endif
