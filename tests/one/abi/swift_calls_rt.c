/* Both halves of a native call. A capture stub receives calls of compiled
 * Swift, and perform() calls compiled Swift. The locations come from the
 * plan alone. Whatever the plan leaves open is filled with noise. */
#include "swift_calls.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    uint64_t x[9], self, error, context;
    uint8_t v[8][16];
    uint64_t frame, link, pop, pad;
} Registers;
_Static_assert(offsetof(Registers, v) == 96 && offsetof(Registers, frame) == 224 &&
               offsetof(Registers, pop) == 240 && sizeof(Registers) == 256, "register block");

typedef uint8_t Buffer[VALUE_BYTES] __attribute__((aligned(16)));
static Buffer given[MAX_VALUES], got[MAX_VALUES], result, got_result, failure, got_failure;
static uint64_t metadata[4], got_metadata[4], got_context;
static bool throwing;
static unsigned current, checks, failures;
static uint64_t state = 1;

__asm__(".text\n.p2align 2\n.globl _capture_common\n_capture_common:\n"
        "sub sp, sp, #256\n"
        "stp x0, x1, [sp]\nstp x2, x3, [sp, #16]\nstp x4, x5, [sp, #32]\nstp x6, x7, [sp, #48]\n"
        "stp x8, x20, [sp, #64]\nstp x21, x22, [sp, #80]\n"
        "stp q0, q1, [sp, #96]\nstp q2, q3, [sp, #128]\nstp q4, q5, [sp, #160]\nstp q6, q7, [sp, #192]\n"
        "stp x29, x30, [sp, #224]\nadd x29, sp, #224\n"
        "mov x0, sp\nadd x1, sp, #256\nmov w2, w9\nbl _captured\nmov x9, x0\n"
        "ldp x0, x1, [sp]\nldp x2, x3, [sp, #16]\nldp x4, x5, [sp, #32]\nldp x6, x7, [sp, #48]\n"
        "ldp q0, q1, [sp, #96]\nldp q2, q3, [sp, #128]\nldp q4, q5, [sp, #160]\nldp q6, q7, [sp, #192]\n"
        "ldp x29, x30, [sp, #224]\n"
        "cbnz x9, 1f\n"
        "ldr x21, [sp, #80]\nadd sp, sp, #256\nret\n"
        "1: ldr x20, [sp, #72]\nldr x10, [sp, #240]\nadd sp, sp, #256\nadd sp, sp, x10\n"
        "ldr x16, [x22, #8]\nbr x16\n");

/* x0 = registers in and out, x1 = function, x2 = stack bytes, x3 = their size. */
void invoke(Registers *r, void (*fn)(void), const void *stack, uint64_t size);
void resumed(void);
uint64_t saved_sp, saved_block, resumed_sp;
__asm__(".globl _invoke\n_invoke:\n"
        "stp x29, x30, [sp, #-176]!\nmov x29, sp\n"
        "stp x19, x20, [sp, #16]\nstp x21, x22, [sp, #32]\nstp x23, x24, [sp, #48]\n"
        "stp x25, x26, [sp, #64]\nstp x27, x28, [sp, #80]\n"
        "stp d8, d9, [sp, #96]\nstp d10, d11, [sp, #112]\nstp d12, d13, [sp, #128]\nstp d14, d15, [sp, #144]\n"
        "adrp x9, _saved_sp@PAGE\nadd x9, x9, _saved_sp@PAGEOFF\nmov x10, sp\nstr x10, [x9]\n"
        "adrp x9, _saved_block@PAGE\nstr x0, [x9, _saved_block@PAGEOFF]\n"
        "mov x9, x0\nmov x16, x1\nsub sp, sp, x3\nmov x10, sp\n"
        "1: cbz x3, 2f\nldr x11, [x2], #8\nstr x11, [x10], #8\nsub x3, x3, #8\nb 1b\n"
        "2: ldp x0, x1, [x9]\nldp x2, x3, [x9, #16]\nldp x4, x5, [x9, #32]\nldp x6, x7, [x9, #48]\n"
        "ldp x8, x20, [x9, #64]\nldp x21, x22, [x9, #80]\n"
        "ldp q0, q1, [x9, #96]\nldp q2, q3, [x9, #128]\nldp q4, q5, [x9, #160]\nldp q6, q7, [x9, #192]\n"
        "blr x16\n"
        "adrp x9, _saved_block@PAGE\nldr x9, [x9, _saved_block@PAGEOFF]\n"
        "stp x0, x1, [x9]\nstp x2, x3, [x9, #16]\nstp x4, x5, [x9, #32]\nstp x6, x7, [x9, #48]\n"
        "stp x8, x20, [x9, #64]\nstp x21, x22, [x9, #80]\n"
        "stp q0, q1, [x9, #96]\nstp q2, q3, [x9, #128]\nstp q4, q5, [x9, #160]\nstp q6, q7, [x9, #192]\n"
        "mov x10, sp\nadrp x9, _resumed_sp@PAGE\nstr x10, [x9, _resumed_sp@PAGEOFF]\n"
        "adrp x9, _saved_sp@PAGE\nldr x9, [x9, _saved_sp@PAGEOFF]\nmov sp, x9\n"
        "ldp x19, x20, [sp, #16]\nldp x21, x22, [sp, #32]\nldp x23, x24, [sp, #48]\n"
        "ldp x25, x26, [sp, #64]\nldp x27, x28, [sp, #80]\n"
        "ldp d8, d9, [sp, #96]\nldp d10, d11, [sp, #112]\nldp d12, d13, [sp, #128]\nldp d14, d15, [sp, #144]\n"
        "ldp x29, x30, [sp], #176\nret\n"
        ".globl _resumed\n_resumed:\nret\n");

static uint64_t noise(void) {
    uint64_t z = state += UINT64_C(0x9e3779b97f4a7c15);
    z = (z ^ (z >> 30)) * UINT64_C(0xbf58476d1ce4e5b9);
    z = (z ^ (z >> 27)) * UINT64_C(0x94d049bb133111eb);
    return z ^ (z >> 31);
}

static void fill(void *p, size_t n) {
    for (size_t i = 0; i < n; ++i) ((uint8_t *)p)[i] = (uint8_t)noise();
}

static void fail(const char *what, unsigned value) {
    ++failures;
    printf("FAIL call %u %s %u\n", current, what, value);
}

static uint8_t *place(Registers *r, uint8_t *stack, const Piece *p) {
    if (p->where == AT_X) return (uint8_t *)(p->reg == 20 ? &r->self : &r->x[p->reg]);
    return p->where == AT_D ? r->v[p->reg] : stack + p->stack;
}

static void take(Registers *r, uint8_t *stack, const Piece *p, uint32_t n, uint8_t *to) {
    for (; n--; ++p) {
        memcpy(to + p->offset, place(r, stack, p), p->size);
        if (p->bits) to[p->offset] &= (uint8_t)((1u << p->bits) - 1);
    }
}

/* The receiver of an i1 argument may use the whole byte. The stock caller
 * clears it, and so does ours. Of a returned i1 one bit is valid, except in
 * async code, where results are the arguments of the continuation. */
static void put(Registers *r, uint8_t *stack, const Piece *p, uint32_t n, const uint8_t *from) {
    for (; n--; ++p) {
        uint8_t *at = place(r, stack, p);
        memcpy(at, from + p->offset, p->size);
        if (p->bits && !stack && !calls[current].async) at[0] ^= (uint8_t)(noise() << p->bits);
    }
}

static uint64_t word(Registers *r, uint8_t *stack, const Piece *p) {
    uint64_t value;
    memcpy(&value, place(r, stack, p), 8);
    return value;
}

uint64_t captured(Registers *r, uint8_t *stack, uint32_t id);
uint64_t captured(Registers *r, uint8_t *stack, uint32_t id) {
    const Call *c = &calls[id];
    if (id != current) fail("reached instead", id);
    Registers out = *r;
    uint8_t *all = NULL, *error = NULL;
    uint8_t *outs[256] = {0};
    fill(out.x, 64);
    fill(out.v, sizeof(out.v));
    if (!c->async && c->throws && r->error) fail("error register at entry", 0);
    for (uint32_t i = 0; i < c->input_count; ++i) {
        const Input *a = &c->inputs[i];
        uint8_t *p = a->kind == IN_BYTES ? NULL : (uint8_t *)(uintptr_t)word(r, stack, a->pieces);
        switch (a->kind) {
        case IN_BYTES: take(r, stack, a->pieces, a->count, got[a->value] + a->offset); break;
        case IN_ADDRESS: memcpy(got[a->value] + a->offset, p, a->size); break;
        case IN_RESULT: outs[i] = p; break;
        case IN_RESULTS: all = p; break;
        case IN_ERROR: error = p; break;
        case IN_CONTEXT: got_context = (uintptr_t)p; break;
        default: got_metadata[a->kind == IN_WITNESS ? 3 : a->value] = (uintptr_t)p;
        }
    }
    uint64_t status = 0;
    if (throwing) {
        status = noise() | 1;
        if (c->throws == 1) memcpy(&status, failure, 8);
        else if (error) memcpy(error, failure, c->error_size);
        else put(&out, NULL, c->error, c->error_count, failure);
    } else {
        Buffer combined;
        fill(combined, c->result_size);
        for (uint32_t i = 0; i < c->slice_count; ++i)
            memcpy((all ? all : combined) + c->slices[i].to, result + c->slices[i].from, c->slices[i].size);
        if (!all) put(&out, NULL, c->results, c->result_count, combined);
        for (uint32_t i = 0; i < c->input_count; ++i)
            if (outs[i]) memcpy(outs[i], result + c->inputs[i].offset, c->inputs[i].size);
    }
    memcpy(r->x, out.x, 64);
    memcpy(r->v, out.v, sizeof(r->v));
    if (c->async) r->self = status;
    else if (c->throws) r->error = status;
    r->pop = c->stack;
    return c->async;
}

/* Calls the compiled function, or the closure in `code` and `context`. */
void perform(uint32_t id, uint64_t code, uint64_t context);
void perform(uint32_t id, uint64_t code, uint64_t context) {
    const Call *c = &calls[id];
    Registers r;
    static Buffer slots[MAX_VALUES], all, error;
    static uint64_t frame[4096] __attribute__((aligned(16)));
    _Alignas(16) uint8_t stack[MAX_STACK];
    fill(&r, sizeof(r));
    fill(stack, sizeof(stack));
    memset(got_result, 0, sizeof(got_result));
    memset(got_failure, 0, sizeof(got_failure));
    uint32_t used = 0;
    for (uint32_t i = 0; i < c->input_count; ++i) {
        const Input *a = &c->inputs[i];
        uint64_t value = 0;
        switch (a->kind) {
        case IN_BYTES: put(&r, stack, a->pieces, a->count, given[a->value] + a->offset); continue;
        case IN_ADDRESS: value = (uintptr_t)(given[a->value] + a->offset); break;
        case IN_RESULT: value = (uintptr_t)slots[used++]; break;
        case IN_RESULTS: value = (uintptr_t)all; break;
        case IN_ERROR: value = (uintptr_t)error; break;
        case IN_CONTEXT: value = context; break;
        default: value = metadata[a->kind == IN_WITNESS ? 3 : a->value];
        }
        memcpy(place(&r, stack, a->pieces), &value, 8);
    }
    void (*fn)(void) = c->stock;
    if (c->thick) fn = (void (*)(void))(uintptr_t)code;
    if (c->async) {
        const int32_t *descriptor = (const int32_t *)(uintptr_t)fn;
        if ((uint32_t)descriptor[1] > sizeof(frame)) abort();
        fn = (void (*)(void))((uintptr_t)descriptor + (uintptr_t)(intptr_t)descriptor[0]);
        frame[0] = 0;
        frame[1] = (uintptr_t)resumed;
        r.context = (uintptr_t)frame;
    } else r.error = 0;
    invoke(&r, fn, stack, c->stack);
    if (c->async && r.context != (uintptr_t)frame) fail("context at return", 0);
    if (resumed_sp != saved_sp - (c->async ? 0 : c->stack)) fail("stack at return", 0);
    uint64_t status = c->async ? r.self : r.error;
    if (c->throws && !status != !throwing) fail("status", (unsigned)!!status);
    if (c->throws && throwing) {
        if (c->throws == 1) memcpy(got_failure, &status, 8);
        else if (c->error_indirect) memcpy(got_failure, error, c->error_size);
        else take(&r, NULL, c->error, c->error_count, got_failure);
        return;
    }
    if (!c->result_indirect) take(&r, NULL, c->results, c->result_count, all);
    for (uint32_t i = 0; i < c->slice_count; ++i)
        memcpy(got_result + c->slices[i].from, all + c->slices[i].to, c->slices[i].size);
    used = 0;
    for (uint32_t i = 0; i < c->input_count; ++i)
        if (c->inputs[i].kind == IN_RESULT)
            memcpy(got_result + c->inputs[i].offset, slots[used++], c->inputs[i].size);
}

/* ---- What the generated Swift uses ---- */
uint8_t *value_at(uint32_t kind, uint32_t i);
uint8_t *value_at(uint32_t kind, uint32_t i) {
    uint8_t *const at[] = {given[i], got[i], result, got_result, failure, got_failure, (uint8_t *)metadata};
    return at[kind];
}
void begin_call(uint32_t id, uint32_t fails);
void begin_call(uint32_t id, uint32_t fails) {
    current = id;
    fprintf(stderr, "call %u%s\n", id, fails ? " throwing" : "");
    throwing = fails != 0;
    memset(got, 0, sizeof(got));
    memset(got_metadata, 0, sizeof(got_metadata));
    got_context = 0;
}
uint32_t is_throwing(void);
uint32_t is_throwing(void) { return throwing; }
void expect(uint32_t ok, uint32_t what, uint32_t i);
void expect(uint32_t ok, uint32_t what, uint32_t i) {
    static const char *const names[] = {
        "received argument", "returned result", "thrown error", "normal return", "sent argument",
        "taken result", "caught error"
    };
    ++checks;
    if (!ok) fail(names[what], i);
}
void check_words(uint64_t context);
void check_words(uint64_t context) {
    const Call *c = &calls[current];
    for (uint32_t i = 0; i < c->input_count; ++i) {
        const Input *a = &c->inputs[i];
        uint32_t k = a->kind == IN_WITNESS ? 3 : a->value;
        if (a->kind == IN_CONTEXT) expect(got_context == context, 4, 100);
        if (a->kind == IN_METADATA || a->kind == IN_WITNESS) expect(got_metadata[k] == metadata[k], 4, 101 + k);
    }
}
uint64_t capture_code(uint32_t id);
uint64_t capture_code(uint32_t id) { return (uintptr_t)calls[id].capture; }
int32_t finish(void);
int32_t finish(void) {
    printf("%u calls, %u checks, %u failures\n", call_count, checks, failures);
    return failures != 0;
}
