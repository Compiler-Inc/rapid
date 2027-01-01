/*
 * cpu.c: real ARM64 CPU hardware cross-check (on __aarch64__ hosts).
 *
 * 1. pm_cpu_verify_words: executes every distinct non-branch ARM64 instruction word emitted by
 *    one/em_*.c directly on the real ARM64 processor alongside arm.c's independent software model
 *    from identical random + corner-case states, comparing x0..x30, d0..d29, NZCV flags, sp,
 *    conditional branch outcome, and stack memory byte-for-byte.
 * 2. pm_cpu_twin_check: executes an original emitted function and a single-bit mutated function
 *    side by side on the real ARM64 CPU, comparing results, callee-saved registers (x19..x29,
 *    d8..d15), sp, and traps.
 */
#include "pm.h"

#include <stdlib.h>
#include <string.h>

#ifndef __aarch64__

int pm_cpu_call(const uint32_t *code, size_t words, const uint64_t args[8]) {
    (void)code; (void)words; (void)args;
    return -1;
}

bool pm_cpu_verify_words(const uint32_t *words, int count, int rounds_per_word, PmCpuStats *stats) {
    (void)words; (void)rounds_per_word;
    memset(stats, 0, sizeof *stats);
    stats->total_words = count;
    stats->hardware_available = false;
    return true;
}

bool pm_cpu_twin_check(const PmFunc *f, int word_idx, uint32_t new_word, int rounds, bool small_inputs,
                       char *why, size_t why_cap) {
    (void)f; (void)word_idx; (void)new_word; (void)rounds; (void)small_inputs; (void)why; (void)why_cap;
    return true;
}

#else

#include <pthread.h>
#include <setjmp.h>
#include <signal.h>
#include <sys/mman.h>
#include <unistd.h>

#ifdef __APPLE__
#include <libkern/OSCacheControl.h>
#define PM_ASM_GLOBAL(n) ".globl _" #n "\n_" #n ":\n"
#else
#define MAP_JIT 0
#define pthread_jit_write_protect_np(on) ((void)(on))
#define sys_icache_invalidate(p, n) __builtin___clear_cache((char *)(p), (char *)(p) + (n))
#define PM_ASM_GLOBAL(n) ".globl " #n "\n" #n ":\n"
#endif

typedef struct {
    uint64_t x[31], sp, flags, d[32], marker, own_sp;
} CpuRegs;

extern const uint32_t pm_ride_start[], pm_ride_slot[], pm_ride_end[];

#define P2(op, a, b, o) #op " " #a ", " #b ", [x28, #" #o "]\n"
__asm__(
    ".text\n.p2align 2\n"
    PM_ASM_GLOBAL(pm_ride_start)
    "stp x29, x30, [sp, #-16]!\nstp x27, x28, [sp, #-16]!\nstp x25, x26, [sp, #-16]!\nstp x23, x24, [sp, #-16]!\n"
    "stp x21, x22, [sp, #-16]!\nstp x19, x20, [sp, #-16]!\nstp d8, d9, [sp, #-16]!\nstp d10, d11, [sp, #-16]!\n"
    "stp d12, d13, [sp, #-16]!\nstp d14, d15, [sp, #-16]!\n"
    "mov x28, x0\nmov x9, sp\nstr x9, [x28, #528]\n"
    "ldr x9, [x28, #256]\nmsr nzcv, x9\nldr x9, [x28, #248]\nmov sp, x9\n"
    P2(ldp, d0, d1, 264) P2(ldp, d2, d3, 280) P2(ldp, d4, d5, 296) P2(ldp, d6, d7, 312) P2(ldp, d8, d9, 328) P2(ldp, d10, d11, 344)
    P2(ldp, d12, d13, 360) P2(ldp, d14, d15, 376) P2(ldp, d16, d17, 392) P2(ldp, d18, d19, 408) P2(ldp, d20, d21, 424) P2(ldp, d22, d23, 440)
    P2(ldp, d24, d25, 456) P2(ldp, d26, d27, 472) P2(ldp, d28, d29, 488)
    P2(ldp, x0, x1, 0) P2(ldp, x2, x3, 16) P2(ldp, x4, x5, 32) P2(ldp, x6, x7, 48) P2(ldp, x8, x9, 64) P2(ldp, x10, x11, 80)
    P2(ldp, x12, x13, 96) P2(ldp, x14, x15, 112) P2(ldp, x16, x17, 128) "ldr x19, [x28, #152]\n" P2(ldp, x20, x21, 160)
    P2(ldp, x22, x23, 176) P2(ldp, x24, x25, 192) P2(ldp, x26, x27, 208) P2(ldp, x29, x30, 232)
    PM_ASM_GLOBAL(pm_ride_slot)
    "nop\nstr xzr, [x28, #520]\n"
    P2(stp, x0, x1, 0) P2(stp, x2, x3, 16) P2(stp, x4, x5, 32) P2(stp, x6, x7, 48) P2(stp, x8, x9, 64) P2(stp, x10, x11, 80)
    P2(stp, x12, x13, 96) P2(stp, x14, x15, 112) P2(stp, x16, x17, 128) "str x19, [x28, #152]\n" P2(stp, x20, x21, 160)
    P2(stp, x22, x23, 176) P2(stp, x24, x25, 192) P2(stp, x26, x27, 208) P2(stp, x29, x30, 232)
    P2(stp, d0, d1, 264) P2(stp, d2, d3, 280) P2(stp, d4, d5, 296) P2(stp, d6, d7, 312) P2(stp, d8, d9, 328) P2(stp, d10, d11, 344)
    P2(stp, d12, d13, 360) P2(stp, d14, d15, 376) P2(stp, d16, d17, 392) P2(stp, d18, d19, 408) P2(stp, d20, d21, 424) P2(stp, d22, d23, 440)
    P2(stp, d24, d25, 456) P2(stp, d26, d27, 472) P2(stp, d28, d29, 488)
    "mrs x9, nzcv\nstr x9, [x28, #256]\nmov x9, sp\nstr x9, [x28, #248]\nldr x9, [x28, #528]\nmov sp, x9\n"
    "ldp d14, d15, [sp], #16\nldp d12, d13, [sp], #16\nldp d10, d11, [sp], #16\nldp d8, d9, [sp], #16\n"
    "ldp x19, x20, [sp], #16\nldp x21, x22, [sp], #16\nldp x23, x24, [sp], #16\nldp x25, x26, [sp], #16\n"
    "ldp x27, x28, [sp], #16\nldp x29, x30, [sp], #16\nret\n"
    PM_ASM_GLOBAL(pm_ride_end));

typedef struct {
    uint64_t in[8], saved[10], d[8], out[2], after[10], dafter[8], sp_before, sp_after, fp_before, fp_after;
} TwinRide;

void pm_twin_ride(TwinRide *r, void *code);
__asm__(
    ".text\n.p2align 2\n"
    PM_ASM_GLOBAL(pm_twin_ride)
    "stp x29, x30, [sp, #-192]!\n mov x29, sp\n"
    "stp x19, x20, [sp, #16]\n stp x21, x22, [sp, #32]\n stp x23, x24, [sp, #48]\n stp x25, x26, [sp, #64]\n stp x27, x28, [sp, #80]\n"
    "stp d8, d9, [sp, #96]\n stp d10, d11, [sp, #112]\n stp d12, d13, [sp, #128]\n stp d14, d15, [sp, #144]\n"
    "str x0, [sp, #160]\n mov x16, x0\n mov x17, x1\n"
    "mov x9, sp\n str x9, [x16, #368]\n str x29, [x16, #384]\n"
    "ldp x19, x20, [x16, #64]\n ldp x21, x22, [x16, #80]\n ldp x23, x24, [x16, #96]\n ldp x25, x26, [x16, #112]\n ldp x27, x28, [x16, #128]\n"
    "ldp d8, d9, [x16, #144]\n ldp d10, d11, [x16, #160]\n ldp d12, d13, [x16, #176]\n ldp d14, d15, [x16, #192]\n"
    "ldp x0, x1, [x16]\n ldp x2, x3, [x16, #16]\n ldp x4, x5, [x16, #32]\n ldp x6, x7, [x16, #48]\n"
    "blr x17\n"
    "ldr x16, [sp, #160]\n"
    "stp x0, x1, [x16, #208]\n stp x19, x20, [x16, #224]\n stp x21, x22, [x16, #240]\n stp x23, x24, [x16, #256]\n stp x25, x26, [x16, #272]\n stp x27, x28, [x16, #288]\n"
    "stp d8, d9, [x16, #304]\n stp d10, d11, [x16, #320]\n stp d12, d13, [x16, #336]\n stp d14, d15, [x16, #352]\n"
    "mov x9, sp\n str x9, [x16, #376]\n str x29, [x16, #392]\n"
    "ldp x19, x20, [sp, #16]\n ldp x21, x22, [sp, #32]\n ldp x23, x24, [sp, #48]\n ldp x25, x26, [sp, #64]\n ldp x27, x28, [sp, #80]\n"
    "ldp d8, d9, [sp, #96]\n ldp d10, d11, [sp, #112]\n ldp d12, d13, [sp, #128]\n ldp d14, d15, [sp, #144]\n"
    "ldp x29, x30, [sp], #192\n ret\n");

static_assert(offsetof(CpuRegs, sp) == 248 && offsetof(CpuRegs, flags) == 256 &&
              offsetof(CpuRegs, d) == 264 && offsetof(CpuRegs, marker) == 520 &&
              offsetof(CpuRegs, own_sp) == 528, "CpuRegs layout matches assembly");
static_assert(offsetof(TwinRide, out) == 208 && offsetof(TwinRide, after) == 224 &&
              offsetof(TwinRide, dafter) == 304 && offsetof(TwinRide, sp_before) == 368 &&
              offsetof(TwinRide, fp_before) == 384, "TwinRide layout matches assembly");

int pm_cpu_call(const uint32_t *code, size_t words, const uint64_t args[8]) {
    if (!words || words > 4096) return 0;
    uint32_t *page = mmap(NULL, 16384, PROT_READ | PROT_WRITE | PROT_EXEC,
                          MAP_PRIVATE | MAP_ANON | MAP_JIT, -1, 0);
    if (page == MAP_FAILED) return 0;
    pthread_jit_write_protect_np(0);
    memcpy(page, code, words * sizeof *code);
    pthread_jit_write_protect_np(1);
    sys_icache_invalidate(page, words * sizeof *code);
    TwinRide r = {0};
    memcpy(r.in, args, sizeof r.in);
    for (unsigned i = 0; i < 10; ++i) r.saved[i] = UINT64_C(0x1020304050607080) + i;
    for (unsigned i = 0; i < 8; ++i) r.d[i] = UINT64_C(0x8070605040302010) + i;
    pm_twin_ride(&r, page);
    munmap(page, 16384);
    return r.sp_before == r.sp_after && r.fp_before == r.fp_after &&
           !memcmp(r.saved, r.after, sizeof r.saved) && !memcmp(r.d, r.dafter, sizeof r.d);
}

typedef void (*CpuRideFn)(CpuRegs *);

static CpuRideFn ptr_to_ride_fn(void *p) {
    CpuRideFn fn;
    memcpy(&fn, &p, sizeof fn);
    return fn;
}

static int cmp_u32(const void *a, const void *b) {
    uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return (x > y) - (x < y);
}

bool pm_cpu_verify_words(const uint32_t *words_in, int count, int rounds_per_word, PmCpuStats *stats) {
    memset(stats, 0, sizeof *stats);
    stats->total_words = count;
    stats->hardware_available = true;
    if (count <= 0) return true;

    uint32_t *words = malloc(sizeof(uint32_t) * (size_t)count);
    for (int i = 0; i < count; i++) {
        uint32_t w = words_in[i];
        /* Normalize conditional branch offsets to +2 words (+8 bytes) so they skip the marker store */
        if ((w & 0xff000010u) == 0x54000000u || (w & 0x7e000000u) == 0x34000000u)
            w = (w & ~(0x7ffffu << 5)) | (2u << 5);
        if ((w & 0x7e000000u) == 0x36000000u)
            w = (w & ~(0x3fffu << 5)) | (2u << 5);
        words[i] = w;
    }
    qsort(words, (size_t)count, sizeof(uint32_t), cmp_u32);
    int distinct = 0;
    for (int i = 0; i < count; i++) if (!i || words[i] != words[i - 1]) words[distinct++] = words[i];
    stats->distinct_words = distinct;

    size_t len = (size_t)(pm_ride_end - pm_ride_start) * 4;
    size_t slot = (size_t)(pm_ride_slot - pm_ride_start);
    uint32_t *page = mmap(NULL, 16384, PROT_READ | PROT_WRITE | PROT_EXEC,
                          MAP_PRIVATE | MAP_ANON | MAP_JIT, -1, 0);
    if (page == MAP_FAILED) {
        free(words);
        stats->hardware_available = false;
        return true;
    }

    enum { HALF = 1 << 17, WINDOW = PM_BELOW + PM_ABOVE };
    uint8_t *arena = aligned_alloc(16384, 2 * HALF);
    uint8_t *before = malloc(WINDOW);
    uint8_t *E0 = arena + HALF;

    for (int i = 0; i < distinct; i++) {
        uint32_t word = words[i];
        bool jump = (word & 0x7c000000u) == 0x14000000u || word == 0xd65f03c0u ||
                    (word & 0xffe0001fu) == 0xd4200000u;
        bool uses_x28 = (word & 31u) == 28 || ((word >> 5) & 31u) == 28 ||
                        ((word & 0xfe000000u) == 0xa8000000u && ((word >> 10) & 31u) == 28);
        if (jump || uses_x28) { stats->skipped++; continue; }

        static PmArmState s;
        PmStep t = {0};
        bool good = false;
        int chosen = 0;
        static const int sps[] = {-4096, -16, 0, -12288};
        for (int way = 0; way < 4 && !good; way++) {
            pm_term_reset();
            pm_E = pm_var(64, "sp");
            memset(&s, -1, sizeof s);
            for (int r = 0; r < 31; r++) s.x[r] = pm_var(64, "x%d", r);
            for (int r = 0; r < 30; r++) s.d[r] = pm_var(64, "d%d", r);
            s.n = pm_var(1, "n"); s.z = pm_var(1, "z"); s.c = pm_var(1, "c"); s.v = pm_var(1, "v");
            s.low = sps[way];
            s.sp = pm_bin(PM_ADD, pm_E, pm_num((pm_u128)(pm_s128)sps[way], 64));
            s.x[29] = pm_bin(PM_ADD, pm_E, pm_num((pm_u128)(pm_s128)-16, 64));
            if ((word & 0x3f20fc00u) == 0x38206800u) {
                s.x[16] = pm_num((pm_u128)(pm_s128)-3000, 64);
                s.x[17] = pm_num((pm_u128)(pm_s128)-1500, 64);
            }
            s.x[18] = -1;
            t = pm_arm_step(&s, word);
            chosen = way;
            good = t.kind == PM_S_NEXT || (t.kind == PM_S_COND && t.delta == 8);
        }
        if (!good) {
            stats->skipped++;
            fprintf(stderr, "cpu: could not set up word %08x (%s)\n", word, t.why);
            stats->diffs++;
            continue;
        }

        pthread_jit_write_protect_np(0);
        memcpy(page, pm_ride_start, len);
        page[slot] = word;
        pthread_jit_write_protect_np(1);
        sys_icache_invalidate(page, len);

        pm_u128 *vars = calloc((size_t)(pm_nvars + 1), sizeof *vars);
        pm_u128 *out = malloc(sizeof(pm_u128) * (size_t)pm_nT);
        CpuRideFn run_fn = ptr_to_ride_fn(page);
        bool same = true;

        for (int round = 0; round < rounds_per_word && same; round++, stats->runs++) {
            CpuRegs g = {0};
            for (int b = 0; b < WINDOW; b++) before[b] = (uint8_t)pm_rnd();
            memcpy(E0 - PM_BELOW, before, WINDOW);
            for (int v = 0; v < pm_nvars; v++) {
                vars[v] = v && pm_rnd() % 5 == 0 ? vars[pm_rnd() % (uint64_t)v] : pm_pick();
                if (pm_names[v][0] == 'm') vars[v] = before[PM_BELOW + atoi(pm_names[v] + 1)];
            }
            vars[0] = (pm_u128)(uintptr_t)E0;
            pm_evaluate(vars, out);

            for (int r = 0; r < 31; r++) g.x[r] = (uint64_t)vars[1 + r];
            if ((word & 0x3f20fc00u) == 0x38206800u) { g.x[16] = (uint64_t)-3000; g.x[17] = (uint64_t)-1500; }
            g.x[29] = (uint64_t)(uintptr_t)(E0 - 16);
            for (int r = 0; r < 30; r++) g.d[r] = (uint64_t)vars[32 + r];
            g.flags = (uint64_t)(((vars[62] & 1) << 31) | ((vars[63] & 1) << 30) |
                                 ((vars[64] & 1) << 29) | ((vars[65] & 1) << 28));
            g.sp = (uint64_t)((intptr_t)E0 + sps[chosen]);
            g.marker = 1;

            run_fn(&g);

            for (int r = 0; r < 31 && same; r++) {
                if (r != 18 && r != 28 && s.x[r] >= 0 && (uint64_t)out[s.x[r]] != g.x[r]) {
                    same = false;
                    fprintf(stderr, "CPU DIFF %08x: x%d hw=%llx model=%llx\n",
                            word, r, (unsigned long long)g.x[r], (unsigned long long)out[s.x[r]]);
                }
            }
            for (int r = 0; r < 30 && same; r++) {
                if ((uint64_t)out[s.d[r]] != g.d[r]) {
                    same = false;
                    fprintf(stderr, "CPU DIFF %08x: d%d hw=%llx model=%llx\n",
                            word, r, (unsigned long long)g.d[r], (unsigned long long)out[s.d[r]]);
                }
            }
            uint64_t fl = (uint64_t)((out[s.n] << 31) | (out[s.z] << 30) | (out[s.c] << 29) | (out[s.v] << 28));
            if (same && fl != (g.flags & 0xf0000000u)) {
                same = false;
                fprintf(stderr, "CPU DIFF %08x: nzcv hw=%llx model=%llx\n",
                        word, (unsigned long long)(g.flags & 0xf0000000u), (unsigned long long)fl);
            }
            if (same && (uint64_t)out[s.sp] != g.sp) {
                same = false;
                fprintf(stderr, "CPU DIFF %08x: sp\n", word);
            }
            if (same && t.kind == PM_S_COND && (out[t.cond] != 0) != (g.marker == 1)) {
                same = false;
                fprintf(stderr, "CPU DIFF %08x: branch direction\n", word);
            }
            for (int b = 0; b < WINDOW && same; b++) {
                uint8_t is = E0[b - PM_BELOW];
                if (s.mem[b] >= 0 ? is != (uint8_t)out[s.mem[b]] : is != before[b]) {
                    same = false;
                    fprintf(stderr, "CPU DIFF %08x: stack mem at sp%+d\n", word, b - PM_BELOW);
                }
            }
        }
        free(vars);
        free(out);
        stats->ran++;
        if (!same) stats->diffs++;
    }

    free(before);
    free(arena);
    munmap(page, 16384);
    free(words);
    return stats->diffs == 0;
}

static sigjmp_buf twin_jmp;
static void twin_sig(int sig) { siglongjmp(twin_jmp, sig); }

static int twin_run_code(uint32_t *page, const uint32_t *code, int n, const TwinRide *start, TwinRide *out) {
    pthread_jit_write_protect_np(0);
    memcpy(page, code, (size_t)n * 4);
    pthread_jit_write_protect_np(1);
    sys_icache_invalidate(page, (size_t)n * 4);
    *out = *start;
    int s = sigsetjmp(twin_jmp, 1);
    if (!s) pm_twin_ride(out, page);
    return s;
}

bool pm_cpu_twin_check(const PmFunc *f, int word_idx, uint32_t new_word, int rounds, bool small_inputs,
                       char *why, size_t why_cap) {
    if (f->ncode <= 0 || f->ncode > 4096 || word_idx < 0 || word_idx >= f->ncode) return true;
    /* Compute result mask across x0, x1 (skip if results > 16 bytes) */
    uint64_t mask[2] = {0, 0};
    int off = 0;
    for (int r = 0; r < f->nresults; r++) {
        for (int e = 0; e < f->results[r].elems; e++) {
            int bits = f->results[r].bits[e];
            int bytes = bits <= 8 ? 1 : bits <= 16 ? 2 : bits <= 32 ? 4 : bits <= 64 ? 8 : 16;
            if (bytes > 8) return true; /* skip 128-bit in twin; already covered by pm_diff_exec_func */
            off = (off + bytes - 1) / bytes * bytes;
            if (off + bytes > 16) return true;
            mask[off / 8] |= (bits == 64 ? ~UINT64_C(0) : ((UINT64_C(1) << bits) - 1)) << ((off % 8) * 8);
            off += bytes;
        }
    }

    uint32_t *page = mmap(NULL, 16384, PROT_READ | PROT_WRITE | PROT_EXEC,
                          MAP_PRIVATE | MAP_ANON | MAP_JIT, -1, 0);
    if (page == MAP_FAILED) return true;

    struct sigaction act = {.sa_handler = twin_sig}, old_trap, old_ill, old_segv, old_bus;
    sigaction(SIGTRAP, &act, &old_trap);
    sigaction(SIGILL, &act, &old_ill);
    sigaction(SIGSEGV, &act, &old_segv);
    sigaction(SIGBUS, &act, &old_bus);

    uint32_t *other = malloc(sizeof(uint32_t) * (size_t)f->ncode);
    memcpy(other, f->code, sizeof(uint32_t) * (size_t)f->ncode);
    other[word_idx] = new_word;

    bool ok = true;
    for (int k = 0; k < rounds && ok; k++) {
        TwinRide start = {0}, a, b;
        for (int r = 0; r < 8; r++) {
            start.in[r] = small_inputs ? (uint64_t)((int64_t)(pm_rnd() % 64) - 8) : (uint64_t)pm_pick();
            start.d[r] = pm_rnd();
        }
        for (int r = 0; r < 10; r++) start.saved[r] = pm_rnd();
        int sa = twin_run_code(page, f->code, f->ncode, &start, &a);
        int sb = twin_run_code(page, other, f->ncode, &start, &b);
        if (sa != sb) {
            if (why) snprintf(why, why_cap, "hw trap mismatch (%d vs %d)", sa, sb);
            ok = false;
        } else if (!sa) {
            for (int r = 0; r < 2; r++) {
                if (((a.out[r] ^ b.out[r]) & mask[r]) != 0) {
                    if (why) snprintf(why, why_cap, "hw result x%d differs", r);
                    ok = false;
                }
            }
            if (memcmp(b.after, start.saved, sizeof b.after) != 0) {
                if (why) snprintf(why, why_cap, "hw callee-saved x19..x28 clobbered");
                ok = false;
            }
            if (memcmp(b.dafter, start.d, sizeof b.dafter) != 0) {
                if (why) snprintf(why, why_cap, "hw callee-saved d8..d15 clobbered");
                ok = false;
            }
            if (b.sp_before != b.sp_after || b.fp_before != b.fp_after) {
                if (why) snprintf(why, why_cap, "hw sp or x29 not restored");
                ok = false;
            }
        }
    }

    sigaction(SIGTRAP, &old_trap, NULL);
    sigaction(SIGILL, &old_ill, NULL);
    sigaction(SIGSEGV, &old_segv, NULL);
    sigaction(SIGBUS, &old_bus, NULL);
    free(other);
    munmap(page, 16384);
    return ok;
}

#endif
