/*
 * input_limits.h: how much room the compiler has for one program.
 */
#ifndef RAPIDC_INPUT_LIMITS_H
#define RAPIDC_INPUT_LIMITS_H

#include <stddef.h>

/* The stack of the thread that compiles. It is address space; only the pages that a program really needs become memory.
 * But a recursion without an end needs all of them, in each worker that meets it, so this is also the most memory that
 * such a fault can take: 512 MB, and 1 GB with the sanitizers, whose frames are several times as large. Nothing limits
 * the height of a tree yet, so a deep enough one still needs more than this: crash.c then says that no stack was left. */
#if defined(__has_feature)
#if __has_feature(address_sanitizer)
#define LIMIT_STACK_BYTES ((size_t)1 << 30)
#endif
#endif
#ifndef LIMIT_STACK_BYTES
#define LIMIT_STACK_BYTES ((size_t)512 << 20)
#endif

#endif
