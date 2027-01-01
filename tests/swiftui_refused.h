/* Is a Swift file refused before any SwiftUI lowering sees it? The lowerings accept some files that they do not
 * translate completely, so for those the check in front of them is what counts. */
#ifndef TESTS_SWIFTUI_REFUSED_H
#define TESTS_SWIFTUI_REFUSED_H

#include "../swiftui/swiftui_proven.h"
#include "parser.h"
#include <string.h>

static bool swiftui_source_is_refused(const char *src, char *why, size_t why_cap) {
    Arena a;
    arena_init(&a, 1 << 16);
    ParseResult r;
    const SourceFile *file = parse_source_file(&a, src, (uint32_t)strlen(src), &r);
    why[0] = '\0';
    bool refused = file && r.ok && !swiftui_file_is_proven(file, &file, 1, why, why_cap);
    arena_free(&a);
    return refused;
}

#endif
