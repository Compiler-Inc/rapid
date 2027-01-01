/* instrument_options.c: see the header. */
#include "instrument_options.h"

#include <stdio.h>
#include <string.h>

/* Options of the stock compiler that are refused until they are built. A name that ends in `=` has its value behind it. */
static const char *const k_missing[] = {
    "-coverage-prefix-map", "-cs-profile-generate", "-cs-profile-generate=", "-debug-info-for-profiling",
    "-ir-profile-generate", "-ir-profile-generate=", "-ir-profile-use=", "-profile-sample-use=", "-profile-use=",
    "-sanitize-address-use-odr-indicator", "-sanitize-recover=", "-sanitize-stable-abi",
};

static bool is_option(const char *text, const char *name) {
    const size_t n = strlen(name);
    return name[n - 1] == '=' ? !strncmp(text, name, n) : !strcmp(text, name);
}

static const char *after(const char *text, const char *prefix) {
    const size_t n = strlen(prefix);
    return strncmp(text, prefix, n) ? NULL : text + n;
}

static bool is_word(const char *text, size_t n, const char *word) { return n == strlen(word) && !memcmp(text, word, n); }

static InstrumentAnswer take_sanitizers(InstrumentOptions *o, const char *list, char *why, size_t cap) {
    for (;; list++) {
        const size_t n = strcspn(list, ",");
        if (is_word(list, n, "address")) o->sanitize |= SANITIZE_ADDRESS;
        else if (is_word(list, n, "thread")) o->sanitize |= SANITIZE_THREAD;
        else if (is_word(list, n, "undefined")) o->sanitize |= SANITIZE_UNDEFINED;
        else if (is_word(list, n, "fuzzer")) o->unavailable |= 1;
        else if (is_word(list, n, "scudo")) o->unavailable |= 2;
        else {
            snprintf(why, cap, "invalid value '%.*s' in '-sanitize='", (int)n, list);
            return INSTRUMENT_WRONG;
        }
        list += n;
        if (!*list) return INSTRUMENT_TAKEN;
    }
}

InstrumentAnswer instrument_take(InstrumentOptions *o, const char *option, char *why, size_t cap) {
    if (!strcmp(option, "-profile-generate")) return o->counters = true, INSTRUMENT_TAKEN;
    if (!strcmp(option, "-profile-coverage-mapping")) return o->map = true, INSTRUMENT_TAKEN;
    const char *list = after(option, "-sanitize=");
    if (list) return take_sanitizers(o, list, why, cap);
    if (after(option, "-sanitize-coverage=")) return o->sanitize_coverage = true, INSTRUMENT_TAKEN;
    for (size_t i = 0; i < sizeof(k_missing) / sizeof(*k_missing); i++) {
        if (!is_option(option, k_missing[i])) continue;
        if (!o->missing) o->missing = option;
        /* The value of this one is an argument of its own, which nobody reads, so the refusal cannot wait. */
        if (strcmp(option, "-coverage-prefix-map")) return INSTRUMENT_TAKEN;
        snprintf(why, cap, "option '%s' is not supported yet", option);
        return INSTRUMENT_WRONG;
    }
    return INSTRUMENT_OTHER;
}

static bool refuse_for_target(const char *name, const char *triple, char *why, size_t cap) {
    snprintf(why, cap, "unsupported option '-sanitize=%s' for target '%s'", name, triple);
    return false;
}

static bool not_yet(const char *option, char *why, size_t cap) {
    snprintf(why, cap, "option '%s' is not supported yet", option);
    return false;
}

bool instrument_settle(const InstrumentOptions *o, const char *triple, bool is_device, char *why, size_t cap) {
    if (o->unavailable) return refuse_for_target(o->unavailable & 1 ? "fuzzer" : "scudo", triple, why, cap);
    if ((o->sanitize & SANITIZE_THREAD) && is_device) return refuse_for_target("thread", triple, why, cap);
    if ((o->sanitize & SANITIZE_THREAD) && (o->sanitize & SANITIZE_ADDRESS)) {
        snprintf(why, cap, "argument '-sanitize=thread' is not allowed with '-sanitize=address'");
        return false;
    }
    if (o->sanitize_coverage && !o->sanitize) {
        snprintf(why, cap, "option '-sanitize-coverage=' requires a sanitizer to be enabled. Use -sanitize= to enable a "
                           "sanitizer");
        return false;
    }
    if (o->counters && o->missing && is_option(o->missing, "-profile-use=")) {
        snprintf(why, cap, "conflicting options '-profile-generate' and '-profile-use='");
        return false;
    }
    if (o->sanitize_coverage) return not_yet("-sanitize-coverage=", why, cap);
    if (o->missing) return not_yet(o->missing, why, cap);
    if (o->counters) return not_yet("-profile-generate", why, cap);
    if (o->sanitize & SANITIZE_ADDRESS) return not_yet("-sanitize=address", why, cap);
    if (o->sanitize & SANITIZE_THREAD) return not_yet("-sanitize=thread", why, cap);
    return true;
}
