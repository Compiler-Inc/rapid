/* effects.swift: -swift-version 6 -parse-as-library -emit-ir, with -Onone or -O. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    const char *symbol;
    const char *signature;
    const char *body;
} Check;

static char *read_ir(const char *name) {
    FILE *f = fopen(name, "rb");
    if (!f) return NULL;
    char *text = NULL;
    if (fseek(f, 0, SEEK_END) == 0) {
        long len = ftell(f);
        if (len >= 0 && fseek(f, 0, SEEK_SET) == 0) {
            text = malloc((size_t)len + 1);
            if (text && fread(text, 1, (size_t)len, f) == (size_t)len) text[len] = '\0';
            else { free(text); text = NULL; }
        }
    }
    fclose(f);
    return text;
}

/* Match only a definition of this function, never a call or a neighboring body. */
static int check(const char *ir, const Check *c) {
    for (const char *p = ir; (p = strstr(p, c->symbol)); p++) {
        const char *line = p;
        while (line > ir && line[-1] != '\n') --line;
        if (strncmp(line, "define ", 7) != 0) continue;
        const char *end = strchr(p, '\n');
        if (!end) break;
        const char *close = strstr(end, "\n}");
        const char *sig = strstr(line, c->signature);
        const char *body = c->body ? strstr(end, c->body) : end;
        if (close && sig && sig < end && body && body < close) return 1;
    }
    fprintf(stderr, "missing IR evidence for %s (%s, %s)\n",
            c->symbol, c->signature, c->body ? c->body : "");
    return 0;
}

static const Check checks[] = {
    /* An untyped failure transfers its box. A typed failure sets status 1. */
    {"@probe_untyped(", "swifterror", "@swift_allocError("},
    {"@probe_tiny(", "i64 @probe_tiny(", "inttoptr (i64 1 to ptr)"},
    {"@probe_tiny(", "dereferenceable(8) %2)", NULL},
    {"@probe_wide(", "dereferenceable(8) %2, ptr", "inttoptr (i64 1 to ptr)"},
    {"@probe_generic(", "ptr %E, ptr %E.Error,", "inttoptr (i64 1 to ptr)"},
    {"@probe_generic(", "dereferenceable(8) %3, ptr %4)", NULL},

    /* Integer errors reuse x0-x3. Even a single Double error travels in memory. */
    {"@probe_pair(", "swiftcc { i64, i64 }", "inttoptr (i64 1 to ptr)"},
    {"@probe_triple(", "swiftcc { i64, i64, i64 }", "inttoptr (i64 1 to ptr)"},
    {"@probe_quad(", "swiftcc { i64, i64, i64, i64 }", "inttoptr (i64 1 to ptr)"},
    {"@probe_real(", "dereferenceable(8) %2, ptr", "inttoptr (i64 1 to ptr)"},
    {"@probe_real_fp(", "dereferenceable(8) %2, ptr", "inttoptr (i64 1 to ptr)"},
    {"@probe_tiny_fp(", "swiftcc { double, i16 }", "inttoptr (i64 1 to ptr)"},
    {"@probe_quad_fp(", "swiftcc { double, i64, i64, i64, i64 }", "inttoptr (i64 1 to ptr)"},

    /* Each throwing resume takes status in swiftself and releases its child frame. */
    {"@probe_async(", "swifttailcc void @probe_async(ptr swiftasync", "@swift_task_switch("},
    {"@probe_async_tiny(", "%0, i64 %1)", "@swift_task_switch("},
    {"@probe_async_wide(", "%0, i64 %1, ptr %2)", "@swift_task_switch("},
    {"@probe_async_generic(", "ptr %E, ptr %E.Error, ptr %3)", "@swift_task_alloc("},
    {"@probe_catchTQ0_(", "i64 %1, ptr swiftself %2)", "@swift_task_dealloc("},
    {"@probe_catchTQ1_(", "swiftself", "@swift_task_dealloc("},
    {"@probe_catchTQ2_(", "swiftself", "@swift_task_dealloc("},
    {"@probe_catchTQ3_(", "swiftself", "@swift_task_dealloc("},
    {"@probe_asyncTY0_(", "swiftasync", "swiftself null"},
    {"@probe_asyncTY0_(", "swiftasync", "swiftself %"},
    {"@probe_async_tinyTY0_(", "swiftasync", "swiftself inttoptr (i64 1 to ptr)"},
    {"@probe_async_wideTY0_(", "swiftasync", "swiftself inttoptr (i64 1 to ptr)"},
    {"@probe_async_genericTY0_(", "swiftasync", "swiftself inttoptr (i64 1 to ptr)"},
    {"@probe_async_genericTY0_(", "swiftasync", "%InitializeWithTake("},

    /* Coroutines return the resume address followed by the yielded value or address. */
    {"UInt64Vvr\"(", "swiftcc { ptr, i64 }", ".resume.0\""},
    {"UInt64VvM\"(", "swiftcc { ptr, ptr }", ".resume.0\""},
    {"UInt64VvM\"(", "dereferenceable(32)", NULL},
    {"UInt64Vvr.resume.0\"(", "%0, i1 %1)", NULL},
    {"UInt64VvM.resume.0\"(", "%0, i1 %1)", NULL},
    {"@probe_modify(", "swifterror", "alloca [32 x i8], align 8"},
    {"@probe_modify(", "swifterror", ", i1 false)\n"},
    {"@probe_modify(", "swifterror", ", i1 true)\n"},

    /* The async descriptor replaces the code pointer in the closure pair. */
    {"@probe_capture(", "swiftcc { ptr, ptr }", "i64 32, i64 7)"},
    {"@probe_capture(", "swiftcc { ptr, ptr }", "@swift_retain("},
    {"@probe_async_capture(", "swiftcc { ptr, ptr }", "i64 32, i64 7)"},
    {"@probe_async_capture(", "swiftcc { ptr, ptr }", "cfU_TATu\""},
    {"@probe_generic_capture(", "ptr %T)", "%flags.alignmentMask"},
    {"@probe_generic_capture(", "ptr %T)", "store ptr %T,"},
    {"@probe_generic_capture(", "ptr %T)", "%InitializeWithTake("},
    {"@probe_caller(", "swiftasync %0, i64 %1, i64 %2, i64 %3)", ", i64 %3)"},
    {"@probe_erased(", "swiftcc { ptr, ptr }", "i64 56, i64 7)"}
};

int main(int argc, char **argv) {
    if (argc != 2) {
        fprintf(stderr, "usage: effects effects.ll\n");
        return 2;
    }
    char *ir = read_ir(argv[1]);
    if (!ir) {
        fprintf(stderr, "cannot read %s\n", argv[1]);
        return 2;
    }
    int ok = 1;
    for (size_t i = 0; i < sizeof checks / sizeof checks[0]; ++i)
        ok &= check(ir, &checks[i]);
    if (!strstr(ir, "@probe_asyncTu = global %swift.async_func_pointer <{ i32 trunc (") ||
        !strstr(ir, "ptr @probe_asyncTu to i64)) to i32), i32 ")) {
        fprintf(stderr, "missing async descriptor\n");
        ok = 0;
    }
    free(ir);
    return !ok;
}
