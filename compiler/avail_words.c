#include "avail_words.h"
#include "../sdk/sdk_image.h"
#include "../sdk/target.h"

typedef enum Domain { OTHER, OURS, FAMILY, EVERYWHERE, LANGUAGE, NO_DOMAIN } Domain;

/* ---- Words ---- */

static bool is_word_char(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '.';
}

/* Behind the comment that starts at `i`, or `i` itself if none does. */
static uint32_t skip_comment(StrView s, uint32_t i) {
    if (i + 1 >= s.len || s.ptr[i] != '/') return i;
    if (s.ptr[i + 1] == '/') {
        while (i < s.len && s.ptr[i] != '\n') i++;
        return i;
    }
    if (s.ptr[i + 1] != '*') return i;
    uint32_t depth = 0;
    while (i + 1 < s.len) {
        const bool opens = s.ptr[i] == '/' && s.ptr[i + 1] == '*', closes = s.ptr[i] == '*' && s.ptr[i + 1] == '/';
        depth += opens;
        depth -= closes;
        i += opens || closes ? 2 : 1;
        if (closes && !depth) return i;
    }
    return s.len;
}

/* A word, a version, a text in quotes, or one other character. Empty at the end. */
static StrView next_piece(StrView s, uint32_t *at) {
    uint32_t i = *at;
    for (;;) {
        while (i < s.len && (s.ptr[i] == ' ' || s.ptr[i] == '\t' || s.ptr[i] == '\n' || s.ptr[i] == '\r')) i++;
        const uint32_t behind = skip_comment(s, i);
        if (behind == i) break;
        i = behind;
    }
    const uint32_t start = i;
    if (i < s.len && s.ptr[i] == '"') {
        const uint32_t quotes = s.len - i >= 3 && s.ptr[i + 1] == '"' && s.ptr[i + 2] == '"' ? 3 : 1;
        uint32_t closing = 0;
        for (i += quotes; i < s.len && closing < quotes; i++) {
            closing = s.ptr[i] == '"' ? closing + 1 : 0;
            if (s.ptr[i] == '\\') i++;
        }
    } else if (i < s.len && is_word_char(s.ptr[i])) {
        while (i < s.len && is_word_char(s.ptr[i])) i++;
    } else if (i < s.len) {
        i++;
    }
    *at = i < s.len ? i : s.len;
    return sv_make(s.ptr + start, *at - start);
}

/* "17", "17.4", "17.4.1". A part that has no room makes the version larger than any system. */
static bool read_version(StrView text, uint32_t *out) {
    uint32_t part = 0, value = 0, digits = 0, version = 0;
    bool huge = false;
    for (uint32_t i = 0; i <= text.len; i++) {
        const char c = i < text.len ? text.ptr[i] : '.';
        if (c >= '0' && c <= '9') {
            value = value * 10 + (uint32_t)(c - '0');
            digits++;
            if (value > (part ? 255u : 65535u)) huge = true, value = 0;
        } else if (c == '.' && digits && part < 3) {
            version |= value << (16 - 8 * part);
            part++;
            value = digits = 0;
        } else {
            return false;
        }
    }
    *out = huge ? UINT32_MAX : version;
    return true;
}

static Domain domain_of(StrView name, uint32_t platform) {
    if (!name.len || !name.ptr) return NO_DOMAIN;
    const uint32_t device = sdk_device_platform(platform);
    switch (name.len) {
    case 1: return name.ptr[0] == '*' ? EVERYWHERE : NO_DOMAIN;
    case 3:
        if (memcmp(name.ptr, "iOS", 3) == 0) return device == SDK_IOS ? OURS : OTHER;
        if (memcmp(name.ptr, "OSX", 3) == 0) return device == SDK_MACOS ? OURS : OTHER;
        return NO_DOMAIN;
    case 4: return memcmp(name.ptr, "tvOS", 4) == 0 ? (device == SDK_TVOS ? OURS : OTHER) : NO_DOMAIN;
    case 5:
        if (memcmp(name.ptr, "swift", 5) == 0) return LANGUAGE;
        if (memcmp(name.ptr, "macOS", 5) == 0) return device == SDK_MACOS ? OURS : OTHER;
        return NO_DOMAIN;
    case 7:
        if (memcmp(name.ptr, "watchOS", 7) == 0 || memcmp(name.ptr, "Android", 7) == 0 ||
            memcmp(name.ptr, "Windows", 7) == 0 || memcmp(name.ptr, "OpenBSD", 7) == 0 ||
            memcmp(name.ptr, "FreeBSD", 7) == 0) return OTHER;
        return NO_DOMAIN;
    case 8: return memcmp(name.ptr, "visionOS", 8) == 0 ? OTHER : NO_DOMAIN;
    case 9: return memcmp(name.ptr, "DriverKit", 9) == 0 ? OTHER : NO_DOMAIN;
    case 10: return memcmp(name.ptr, "anyAppleOS", 10) == 0 ? FAMILY : NO_DOMAIN;
    case 11: return memcmp(name.ptr, "macCatalyst", 11) == 0 ? OTHER : NO_DOMAIN;
    case 23:
        return (memcmp(name.ptr, "iOSApplicationExtension", 23) == 0 ||
                memcmp(name.ptr, "OSXApplicationExtension", 23) == 0) ? OTHER : NO_DOMAIN;
    case 24: return memcmp(name.ptr, "tvOSApplicationExtension", 24) == 0 ? OTHER : NO_DOMAIN;
    case 25: return memcmp(name.ptr, "macOSApplicationExtension", 25) == 0 ? OTHER : NO_DOMAIN;
    case 27: return memcmp(name.ptr, "watchOSApplicationExtension", 27) == 0 ? OTHER : NO_DOMAIN;
    case 28: return memcmp(name.ptr, "visionOSApplicationExtension", 28) == 0 ? OTHER : NO_DOMAIN;
    case 31: return memcmp(name.ptr, "macCatalystApplicationExtension", 31) == 0 ? OTHER : NO_DOMAIN;
    default: return NO_DOMAIN;
    }
}

bool avail_is_family(StrView name) { return domain_of(name, 0) == FAMILY; }

static bool is_known(uint32_t platform) { return sdk_platform(platform) != NULL; }

/* ---- Attributes ---- */

/* The words for our platform count, and those for the whole family only where it has none. */
typedef struct Found { uint32_t introduced[2], obsoleted[2]; bool any, obsolete_in_image; Avail avail; } Found;

static void note_version(Found *f, Domain of, bool obsoleted, uint32_t version, const AvailTarget *target) {
    if (of == LANGUAGE) {
        f->obsolete_in_image |= obsoleted && version <= (5u << 16);
        /* Mode 4 is 4.1.50, mode 4.2 is 4.2.0; mode 5 is the newest 5, and mode 6 the newest 6. */
        if (target->language_mode == 4u) {
            const uint32_t current = target->language_mode_minor == 2u ? (4u << 16 | 2u << 8) : (4u << 16 | 1u << 8 | 50u);
            f->avail.nowhere |= obsoleted ? version <= current : version > current;
        } else {
            const uint32_t major = version >> 16;
            f->avail.nowhere |= obsoleted ? major <= target->language_mode : major > target->language_mode;
        }
    } else if (of == OURS || of == FAMILY) {
        uint32_t *at = &(obsoleted ? f->obsoleted : f->introduced)[of == FAMILY];
        if (obsoleted ? !*at || version < *at : version > *at) *at = version;
    } else {
        return;
    }
    f->any = true;
}

static void note_unavailable(Found *f, Domain of) {
    if (of == OTHER || of == NO_DOMAIN) return;
    f->any = true;
    if (of == EVERYWHERE || of == LANGUAGE) f->avail.nowhere = true;
    else f->avail.not_here = true;
}

/* `(iOS 13, macOS 10.15, *)`, or `(iOS, introduced: 13, message: "...")`: one platform, and words about it. */
static void read_attribute(StrView args, const AvailTarget *target, Found *f) {
    uint32_t at = 0, version;
    StrView piece = next_piece(args, &at);
    if (sv_eq_cstr(piece, "(")) piece = next_piece(args, &at);
    const Domain first = domain_of(piece, target->platform);
    StrView second = next_piece(args, &at);
    if (read_version(second, &version)) {
        for (Domain of = first;;) {
            note_version(f, of, false, version, target);
            if (!sv_eq_cstr(next_piece(args, &at), ",")) return;
            of = domain_of(next_piece(args, &at), target->platform);
            if (!read_version(next_piece(args, &at), &version)) return;
        }
    }
    while (sv_eq_cstr(second, ",")) {
        const StrView word = next_piece(args, &at);
        second = next_piece(args, &at);
        if (!sv_eq_cstr(second, ":")) {
            if (sv_eq_cstr(word, "unavailable")) note_unavailable(f, first);
            continue;
        }
        const StrView value = next_piece(args, &at);
        const bool obsoleted = sv_eq_cstr(word, "obsoleted");
        if ((obsoleted || sv_eq_cstr(word, "introduced")) && read_version(value, &version))
            note_version(f, first, obsoleted, version, target);
        do second = next_piece(args, &at);                    /* a text like #"..."# has more than one piece */
        while (second.len && !sv_eq_cstr(second, ","));
    }
}

static Found read_attributes(const AstAttrList *attrs, const AvailTarget *target) {
    Found f = {0};
    for (uint32_t i = 0; is_known(target->platform) && i < attrs->count; i++) {
        if (sv_eq_cstr(attrs->items[i].name, "@available")) read_attribute(attrs->items[i].raw_args, target, &f);
    }
    f.avail.introduced = f.introduced[0] ? f.introduced[0] : f.introduced[1];
    f.avail.obsoleted = f.obsoleted[0] ? f.obsoleted[0] : f.obsoleted[1];
    return f;
}

bool avail_of_attributes(const AstAttrList *attrs, const AvailTarget *target, Avail *out) {
    const Found f = read_attributes(attrs, target);
    *out = f.avail;
    return f.any;
}

bool avail_is_gone(const Avail *a, const AvailTarget *target) {
    return a->nowhere || a->not_here || (a->obsoleted && a->obsoleted <= target->min_os);
}

/* The image folds obsoletion through Swift 5 into one flag, also inherited by members.
 * In mode 4 read the original bounds on the declaration and its enclosing types. Only a
 * language bound that accounts for the flag can restore a declaration. */
bool avail_image_gone(SdkImage *image, SdkDeclId id, const SdkDecl *decl, const AvailTarget *target) {
    if (target->language_mode != 4u || !is_known(target->platform)) return (decl->flags & SDK_DECL_UNAVAILABLE) != 0;
    SdkDecl parent;
    for (uint32_t left = sdk_decl_count(image); left; --left) {
        const bool hidden = (decl->flags & SDK_DECL_UNAVAILABLE) != 0;
        if (decl->flags & (SDK_DECL_FROM_CLANG | SDK_DECL_IMPLICIT)) return hidden;
        const AstDecl *ast = sdk_ast(image, id);
        if (!ast) return true;
        const Found f = read_attributes(&ast->attrs, target);
        if (avail_is_gone(&f.avail, target)) return true;
        if (hidden && f.avail.obsoleted && f.avail.obsoleted <= sdk_target_version(sdk_image_target(image))) return true;
        const bool needs_parent = hidden && !f.obsolete_in_image;
        if (!decl->parent) return needs_parent;
        id = decl->parent;
        if (!sdk_decl(image, id, &parent)) return true;
        if (needs_parent && !(parent.flags & SDK_DECL_UNAVAILABLE)) return true;
        decl = &parent;
    }
    return true;
}

/* ---- Conditions ---- */

bool avail_of_condition(StrView text, const AvailTarget *target, uint32_t *version, bool *has_star) {
    uint32_t at = 0, found[2] = {0, 0};
    StrView piece;
    *version = 0;
    *has_star = false;
    if (!is_known(target->platform)) return false;
    while ((piece = next_piece(text, &at)).len) {
        uint32_t number;
        if (sv_eq_cstr(piece, "(") || sv_eq_cstr(piece, ")") || sv_eq_cstr(piece, ",")) continue;
        const Domain of = domain_of(piece, target->platform);
        if (of == EVERYWHERE) {
            *has_star = true;
            continue;
        }
        if (of == NO_DOMAIN || of == LANGUAGE || !read_version(next_piece(text, &at), &number)) return false;
        if (of == OURS || of == FAMILY) found[of == FAMILY] = number;
    }
    *version = found[0] ? found[0] : found[1];
    return true;
}

/* ---- Lists of platforms ---- */

bool avail_names_platform(StrView text, const AvailTarget *target) {
    uint32_t at = 0;
    for (StrView piece = next_piece(text, &at); piece.len; piece = next_piece(text, &at)) {
        const Domain of = domain_of(piece, target->platform);
        if (of == OURS || of == FAMILY) return true;
    }
    return false;
}
