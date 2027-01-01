/* The options for counters and sanitizers: what is taken, what is refused, and with which words. The rows for the stock
 * compiler's own refusals were measured with 6.4.4. */
#include "instrument_options.h"

#include <stdio.h>
#include <string.h>

typedef struct Row {
    const char *options[3];
    const char *triple;
    const char *want;       /* NULL: taken */
} Row;

#define MAC "arm64-apple-macosx15.0"
#define IOS "arm64-apple-ios18.0"
#define SIM "arm64-apple-ios18.0-simulator"

static const Row k_rows[] = {
    {{"-sanitize=undefined"}, MAC, NULL},
    {{"-sanitize=undefined"}, IOS, NULL},
    {{"-profile-coverage-mapping"}, MAC, NULL},
    {{"-sanitize=thread"}, IOS, "unsupported option '-sanitize=thread' for target '" IOS "'"},
    {{"-sanitize=address,thread"}, IOS, "unsupported option '-sanitize=thread' for target '" IOS "'"},
    {{"-sanitize=address,thread"}, MAC, "argument '-sanitize=thread' is not allowed with '-sanitize=address'"},
    {{"-sanitize=thread", "-sanitize=address"}, SIM, "argument '-sanitize=thread' is not allowed with '-sanitize=address'"},
    {{"-sanitize=fuzzer"}, MAC, "unsupported option '-sanitize=fuzzer' for target '" MAC "'"},
    {{"-sanitize=scudo"}, SIM, "unsupported option '-sanitize=scudo' for target '" SIM "'"},
    {{"-sanitize=bogus"}, MAC, "invalid value 'bogus' in '-sanitize='"},
    {{"-sanitize=undefined,memory"}, MAC, "invalid value 'memory' in '-sanitize='"},
    {{"-sanitize-coverage=edge"}, MAC,
     "option '-sanitize-coverage=' requires a sanitizer to be enabled. Use -sanitize= to enable a sanitizer"},
    {{"-profile-generate", "-profile-use=x.profdata"}, MAC, "conflicting options '-profile-generate' and '-profile-use='"},
    /* not built yet */
    {{"-sanitize=undefined", "-sanitize-coverage=edge,trace-cmp"}, MAC, "option '-sanitize-coverage=' is not supported yet"},
    {{"-sanitize=undefined", "-sanitize-recover=address"}, MAC, "option '-sanitize-recover=address' is not supported yet"},
    {{"-profile-use=x.profdata"}, MAC, "option '-profile-use=x.profdata' is not supported yet"},
    {{"-ir-profile-generate"}, MAC, "option '-ir-profile-generate' is not supported yet"},
    {{"-cs-profile-generate=d"}, MAC, "option '-cs-profile-generate=d' is not supported yet"},
    {{"-coverage-prefix-map"}, MAC, "option '-coverage-prefix-map' is not supported yet"},
    {{"-sanitize-stable-abi"}, MAC, "option '-sanitize-stable-abi' is not supported yet"},
    {{"-sanitize=address"}, MAC, "option '-sanitize=address' is not supported yet"},
    {{"-sanitize=thread"}, MAC, "option '-sanitize=thread' is not supported yet"},
    {{"-profile-generate"}, MAC, "option '-profile-generate' is not supported yet"},
};

static bool run(const Row *r, char *why, size_t cap) {
    InstrumentOptions o = {0};
    for (size_t i = 0; i < 3 && r->options[i]; i++)
        if (instrument_take(&o, r->options[i], why, cap) != INSTRUMENT_TAKEN) return false;
    return instrument_settle(&o, r->triple, !strcmp(r->triple, IOS), why, cap);
}

int main(void) {
    int failed = 0;
    for (size_t i = 0; i < sizeof(k_rows) / sizeof(*k_rows); i++) {
        char why[256] = "";
        const Row *r = &k_rows[i];
        const bool taken = run(r, why, sizeof(why));
        if (taken == !r->want && (taken || !strcmp(why, r->want))) continue;
        printf("%s %s for %s: '%s', not '%s'\n", r->options[0], r->options[1] ? r->options[1] : "", r->triple,
               taken ? "taken" : why, r->want ? r->want : "taken");
        failed++;
    }
    InstrumentOptions o = {0};
    char why[256];
    static const char *const others[] = {"-O", "-profile", "-sanitize", "-profile-generated", "-coverage-prefix-maps"};
    for (size_t i = 0; i < sizeof(others) / sizeof(*others); i++) {
        if (instrument_take(&o, others[i], why, sizeof(why)) == INSTRUMENT_OTHER) continue;
        printf("%s is taken for one of these options\n", others[i]);
        failed++;
    }
    return failed != 0;
}
