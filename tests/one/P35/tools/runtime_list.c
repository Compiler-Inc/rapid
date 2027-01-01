/*
 * runtime_list.c: what the Objective-C runtime says about the classes and protocols of module M in this program.
 * One line for a fact, sorted, so that the lines of two programs can be compared.
 */
#include <dlfcn.h>
#include <mach-o/dyld.h>
#include <objc/runtime.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct Lines { char **items; size_t count, capacity; } Lines;
static Lines lines;

__attribute__((format(printf, 1, 2))) static void line(const char *format, ...) {
    va_list args;
    char *text = NULL;
    va_start(args, format);
    if (vasprintf(&text, format, args) < 0) abort();
    va_end(args);
    if (lines.count == lines.capacity) {
        lines.capacity = lines.capacity ? lines.capacity * 2 : 256;
        lines.items = realloc(lines.items, lines.capacity * sizeof(char *));
        if (!lines.items) abort();
    }
    lines.items[lines.count++] = text;
}

static bool in_program(const void *address) {
    Dl_info where;
    return dladdr(address, &where) && !strcmp(where.dli_fname, _dyld_get_image_name(0));
}

static int by_text(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

/* `ours`: only methods with code in this program, for the categories on a class of the system. */
static void methods_of(Class cls, const char *name, const char *sign, bool ours) {
    unsigned count = 0;
    Method *all = class_copyMethodList(cls, &count);
    for (unsigned i = 0; i < count; i++) {
        const char *selector = sel_getName(method_getName(all[i]));
        if (ours && !in_program((const void *)method_getImplementation(all[i]))) continue;
        line("%s %s%s %s", name, sign, selector, method_getTypeEncoding(all[i]));
    }
    free(all);
}

static void properties_of(Class cls, const char *name, const char *sign) {
    unsigned count = 0;
    objc_property_t *all = class_copyPropertyList(cls, &count);
    for (unsigned i = 0; i < count; i++) {
        line("%s %sproperty %u %s %s", name, sign, i, property_getName(all[i]), property_getAttributes(all[i]));
    }
    free(all);
}

static void class_lines(Class cls) {
    const char *name = class_getName(cls);
    unsigned count = 0;
    line("%s: parent %s size %zu", name, class_getName(class_getSuperclass(cls)), class_getInstanceSize(cls));
    methods_of(cls, name, "-", false);
    methods_of(object_getClass((id)cls), name, "+", false);
    properties_of(cls, name, "");
    properties_of(object_getClass((id)cls), name, "class ");
    Ivar *ivars = class_copyIvarList(cls, &count);
    for (unsigned i = 0; i < count; i++) {
        const char *type = ivar_getTypeEncoding(ivars[i]);
        line("%s ivar %u %s %s", name, i, ivar_getName(ivars[i]), type ? type : "-");
    }
    free(ivars);
    Protocol *__unsafe_unretained *protocols = class_copyProtocolList(cls, &count);
    for (unsigned i = 0; i < count; i++) line("%s protocol %u %s", name, i, protocol_getName(protocols[i]));
    free(protocols);
}

static void protocol_lines(Protocol *p) {
    const char *name = protocol_getName(p);
    unsigned count = 0;
    line("%s: a protocol", name);
    for (int kind = 0; kind < 4; kind++) {
        const bool required = kind & 1, instance = kind & 2;
        const char *sign = instance ? "-" : "+", *optional = required ? "" : "optional ";
        struct objc_method_description *methods = protocol_copyMethodDescriptionList(p, required, instance, &count);
        for (unsigned i = 0; i < count; i++) line("%s %s%s%s %s", name, optional, sign, sel_getName(methods[i].name), methods[i].types);
        free(methods);
        objc_property_t *properties = protocol_copyPropertyList2(p, &count, required, instance);
        for (unsigned i = 0; i < count; i++) {
            line("%s %s%sproperty %s %s", name, optional, sign, property_getName(properties[i]), property_getAttributes(properties[i]));
        }
        free(properties);
    }
    Protocol *__unsafe_unretained *parents = protocol_copyProtocolList(p, &count);
    for (unsigned i = 0; i < count; i++) line("%s protocol %u %s", name, i, protocol_getName(parents[i]));
    free(parents);
}

int main(void) {
    static const char *const extended[] = {"NSObject", "NSString", "NSArray", "NSUserDefaults"};
    unsigned count = 0;
    const char **names = objc_copyClassNamesForImage(_dyld_get_image_name(0), &count);
    for (unsigned i = 0; i < count; i++) class_lines(objc_getClass(names[i]));
    free(names);
    for (size_t i = 0; i < sizeof(extended) / sizeof(*extended); i++) {
        Class cls = objc_getClass(extended[i]);
        methods_of(cls, extended[i], "-", true);
        methods_of(object_getClass((id)cls), extended[i], "+", true);
    }
    Protocol *__unsafe_unretained *protocols = objc_copyProtocolList(&count);
    for (unsigned i = 0; i < count; i++) if (in_program((__bridge const void *)protocols[i])) protocol_lines(protocols[i]);
    free(protocols);
    qsort(lines.items, lines.count, sizeof(char *), by_text);
    for (size_t i = 0; i < lines.count; i++) puts(lines.items[i]);
    return 0;
}
