/*
 * debug_probe.c: reads the variables of a running program the way a debugger does, without one.
 *
 * The program calls `probe()` (Swift: @_silgen_name("probe") func probe()). For every frame above it whose function is
 * described in the debug information, each variable that is visible at the call is read through its DWARF location. Its
 * type comes from the Swift runtime by the mangled name that the entry has, and the runtime prints the value. Nothing
 * depends on where a compiler keeps a variable, so that the same program built by two compilers gives equal texts.
 *
 * DEBUG_PROBE_INFO names the file with the debug information: a .dSYM's DWARF file, or an object linked at address 0
 * is not enough. Lines go to stderr. Whatever cannot be read is said with its reason, never left out.
 */
#include "dwarf_read.h"

#include <mach-o/dyld.h>
#include <mach/mach.h>

enum { FRAMES = 64, STACK = 32, BUFFER = 1 << 14 };

typedef struct Metadata Metadata;
typedef struct Witnesses {
    void *functions[8];
    size_t size, stride;
    uint32_t flags, extra;
} Witnesses;

extern const Metadata *swift_getTypeByMangledNameInEnvironment(const char *name, size_t length, const void *environment, const void *const *arguments);

/* Swift.dump<T>(T) would write through a TextOutputStream; String(describing:) needs one call and gives a String. */
extern void describe_value(const void *value, const Metadata *type, char *out, size_t size) __asm__("_debug_probe_describe");

static struct { DwFile info; bool open, tried; intptr_t slide; } g;

static bool readable(uint64_t at, void *to, size_t n) {
    mach_vm_size_t got = 0;
    extern kern_return_t mach_vm_read_overwrite(vm_map_t, mach_vm_address_t, mach_vm_size_t, mach_vm_address_t, mach_vm_size_t *);
    return mach_vm_read_overwrite(mach_task_self(), at, n, (mach_vm_address_t)(uintptr_t)to, &got) == KERN_SUCCESS && got == n;
}

/* ---- Places ---- */

/* A frame of an async function has its context right below the record. A piece that a callee resumed (its symbol ends in
 * TQ<n>_) was entered with the callee's context, whose first word is ours; the slot, which has ours, stands in for it. */
typedef struct Frame { uint64_t pc, fp, sp; bool has_context, from_callee; } Frame;

static const char *place(const Frame *f, DwSpan x, uint64_t *address) {
    uint64_t stack[STACK];
    unsigned n = 0;
    DwCursor c = {x.at, x.at + x.len, false};
    while (c.at < c.end && !c.bad) {
        const uint8_t op = *c.at++;
        if (n + 1 >= STACK) return "expression too deep";
        if (op == 0x91) stack[n++] = f->fp + (uint64_t)dw_sleb(&c);
        else if (op == 0x70 + 31) stack[n++] = f->sp + (uint64_t)dw_sleb(&c);
        else if (op == 0x03) stack[n++] = dw_fixed(&c, 8) + (uint64_t)g.slide;
        else if (op == 0x06) { if (!n || !readable(stack[n - 1], &stack[n - 1], 8)) return "unreadable address"; }
        else if (op == 0x23) { if (!n) return "empty stack"; stack[n - 1] += dw_uleb(&c); }
        else if (op == 0x70 + 29) stack[n++] = f->fp + (uint64_t)dw_sleb(&c);
        else if (op == 0x10) stack[n++] = dw_uleb(&c);
        else if (op == 0x11) stack[n++] = (uint64_t)dw_sleb(&c);
        else if (op == 0x1a) { if (n < 2) return "empty stack"; n--; stack[n - 1] &= stack[n]; }
        else if (op == 0x22) { if (n < 2) return "empty stack"; n--; stack[n - 1] += stack[n]; }
        else if (op == 0xa3) {                       /* entry value of x22, the async context */
            const uint64_t size = dw_uleb(&c);
            if (size != 1 || c.at >= c.end || *c.at++ != 0x50 + 22) return "entry value of another register";
            if (!f->has_context) return "no async context in this frame";
            if (f->from_callee) stack[n++] = f->fp - 8;
            else if (!readable(f->fp - 8, &stack[n++], 8)) return "unreadable async context";
        } else if (op == 0x96) continue;             /* nop */
        else return "operation unknown to this reader";
    }
    if (c.bad || n != 1) return "malformed expression";
    *address = stack[0];
    return NULL;
}

/* ---- Types ---- */

/* The generic parameters of a frame: `values` in the order of depth and index, counts[d]: how many up to depth d. */
enum { DEPTHS = 8, PARAMETERS = 64, KEY_PARAMETER = 0x80 };
typedef struct Parameters {
    const void *values[PARAMETERS];
    unsigned counts[DEPTHS], depths, count;
} Parameters;

extern void *swift_weakLoadStrong(void *reference);

/* The storage of a weak variable is no value: it is asked for one. */
static bool is_weak(const char *mangled) {
    const size_t n = mangled ? strlen(mangled) : 0;
    return n > 5 && !strcmp(mangled + n - 3, "XwD");
}

static const Metadata *type_of(const char *mangled, const Parameters *p) {
    if (!mangled || strncmp(mangled, "$s", 2)) return NULL;
    size_t n = strlen(mangled);
    if (n < 4 || mangled[n - 1] != 'D') return NULL;
    if (!p->count) return swift_getTypeByMangledNameInEnvironment(mangled + 2, n - 3, NULL, NULL);
    /* TargetGenericEnvironment: flags, the running number of parameters for each level, one byte for each parameter. */
    static union { uint32_t flags; uint8_t bytes[4 + 2 * DEPTHS + PARAMETERS]; } environment;
    environment.flags = p->depths;
    for (unsigned d = 0; d < p->depths; d++) memcpy(environment.bytes + 4 + 2 * d, &(uint16_t){(uint16_t)p->counts[d]}, 2);
    memset(environment.bytes + 4 + 2 * p->depths, KEY_PARAMETER, p->count);
    return swift_getTypeByMangledNameInEnvironment(mangled + 2, n - 3, &environment, p->values);
}

static const Witnesses *witnesses(const Metadata *type) { return ((const Witnesses *const *)(const void *)type)[-1]; }

static void show(const Frame *f, const DwEntry *e, const Parameters *p) {
    const char *name = dw_name(&g.info, e), *type = dw_type_name(&g.info, e->type);
    if (name && !strncmp(name, "$", 1)) return;              /* metadata, read before */
    fprintf(stderr, "  %s: ", name ? name : "?");
    const bool weak = is_weak(type);
    char plain[512];
    if (weak && strlen(type) < sizeof plain) {
        strcpy(plain, type);
        strcpy(plain + strlen(plain) - 3, "D");
        type = plain;
    }
    const Metadata *metadata = type_of(type, p);
    if (!metadata) { fprintf(stderr, "no type for %s\n", type ? type : "?"); return; }
    uint64_t at = 0;
    const size_t size = witnesses(metadata)->size;
    if (e->location.at) {
        const char *why = place(f, e->location, &at);
        if (why) { fprintf(stderr, "%s\n", why); return; }
    } else if (!e->constant || size) { fprintf(stderr, e->constant ? "constant\n" : "no place\n"); return; }
    static char bytes[BUFFER];
    if (at && size && (size > sizeof bytes || !readable(at, bytes, size))) { fprintf(stderr, "unreadable value\n"); return; }
    if (weak && at) {
        *(void **)(void *)bytes = swift_weakLoadStrong((void *)(uintptr_t)at);
        at = 0;
    }
    char text[1024];
    describe_value(at ? (const void *)(uintptr_t)at : bytes, metadata, text, sizeof text);
    fprintf(stderr, "%s\n", text);
}

/* ---- Frames ---- */

static void collect(const Frame *f, uint32_t function, uint64_t pc, Parameters *p) {
    const void *found[DEPTHS][PARAMETERS] = {{0}};
    for (uint32_t i = function + 1; i < g.info.count && g.info.entries[i].parent >= (int32_t)function; i++) {
        const DwEntry *e = &g.info.entries[i];
        const char *name = dw_name(&g.info, e);
        unsigned depth, index;
        uint64_t at;
        if (e->parent != (int32_t)function || !name || sscanf(name, "$\317\204_%u_%u", &depth, &index) != 2 || depth >= DEPTHS || index >= PARAMETERS) continue;
        if (!e->location.at || (e->place_count && !dw_covers(e->places, e->place_count, pc))) continue;
        if (place(f, e->location, &at) || !readable(at, &found[depth][index], 8)) continue;
        if (p->depths <= depth) p->depths = depth + 1;
        if (p->counts[depth] <= index) p->counts[depth] = index + 1;
    }
    for (unsigned d = 0; d < p->depths; d++) {
        for (unsigned i = 0; i < p->counts[d] && p->count < PARAMETERS; i++) p->values[p->count++] = found[d][i];
        p->counts[d] = p->count;
    }
}

/* Inner scopes last; only blocks around the call are entered. */
static void visible(const Frame *f, uint32_t function, uint64_t pc, const Parameters *p) {
    for (uint32_t i = function + 1; i < g.info.count && g.info.entries[i].parent >= (int32_t)function; i++) {
        const DwEntry *e = &g.info.entries[i];
        if (e->tag != 0x34 && e->tag != 0x05) continue;
        bool in = true;
        for (int32_t up = e->parent; up > (int32_t)function; up = g.info.entries[up].parent)
            if (!dw_covers(g.info.entries[up].ranges, g.info.entries[up].range_count, pc)) in = false;
        if (in) show(f, e, p);
    }
}

static void begin(void) {
    g.tried = true;
    const char *path = getenv("DEBUG_PROBE_INFO");
    g.slide = _dyld_get_image_vmaddr_slide(0);
    g.open = path && dw_open(&g.info, path);
    if (!g.open) fprintf(stderr, "probe: %s\n", path ? g.info.why : "DEBUG_PROBE_INFO is not set");
}

__attribute__((noinline)) void probe(void) {
    if (!g.tried) begin();
    if (!g.open) return;
    fprintf(stderr, "probe\n");
    const uint64_t *fp = __builtin_frame_address(0);
    for (int n = 0; n < FRAMES && fp; n++) {
        uint64_t record[2], above[2];
        if (!readable((uint64_t)(uintptr_t)fp, record, sizeof record)) break;
        const uint64_t next = record[0] & ~(UINT64_C(0xf) << 60), pc = record[1] - 4 - (uint64_t)g.slide;
        /* A function saves its frame record at the top of its own frame: right above it is the stack of the caller. */
        Frame f = {.pc = pc, .fp = next, .sp = (uint64_t)(uintptr_t)fp + 16};
        if (next && readable(next, above, sizeof above)) f.has_context = above[0] >> 60 & 1;      /* an extended frame */
        for (uint32_t i = 0; i < g.info.count; i++) {
            const DwEntry *e = &g.info.entries[i];
            if (e->tag != 0x2e || !dw_covers(e->ranges, e->range_count, pc)) continue;
            Parameters p = {.count = 0};
            const char *name = dw_linkage(&g.info, e), *end = name ? name + strlen(name) : NULL;
            while (end && end > name && (end[-1] == '_' || (end[-1] >= '0' && end[-1] <= '9'))) end--;
            f.from_callee = end && end - name >= 2 && end[-2] == 'T' && end[-1] == 'Q';
            fprintf(stderr, " %s\n", name ? name : dw_name(&g.info, e));
            collect(&f, i, pc, &p);
            visible(&f, i, pc, &p);
        }
        if (next <= (uint64_t)(uintptr_t)fp) break;
        fp = (const uint64_t *)(uintptr_t)next;
    }
}
