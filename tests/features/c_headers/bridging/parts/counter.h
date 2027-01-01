#pragma once
typedef struct Counter Counter;
Counter *_Nonnull counter_new(int start);
int counter_next(Counter *_Nonnull counter);
void counter_free(Counter *_Nullable counter);
