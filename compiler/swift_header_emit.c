#define _POSIX_C_SOURCE 200809L

#include "swift_header_emit.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- Growable output buffer (zero syscall overhead during emit) ---- */

typedef struct StrBuf {
    char  *data;
    size_t len;
    size_t cap;
    bool   oom;
} StrBuf;

static bool sb_init(StrBuf *b, size_t initial_cap) {
    b->data = (char *)malloc(initial_cap);
    if (!b->data) {
        b->len = 0;
        b->cap = 0;
        b->oom = true;
        return false;
    }
    b->data[0] = '\0';
    b->len = 0;
    b->cap = initial_cap;
    b->oom = false;
    return true;
}

static void sb_free(StrBuf *b) {
    free(b->data);
    b->data = NULL;
    b->len = 0;
    b->cap = 0;
}

static void sb_reserve(StrBuf *b, size_t extra) {
    if (b->oom) return;
    if (extra >= SIZE_MAX - b->len) { b->oom = true; return; }
    size_t need = b->len + extra + 1u;
    if (need <= b->cap) return;
    size_t ncap = b->cap ? b->cap : 4096u;
    while (ncap < need) {
        if (ncap > ((size_t)-1) / 2u) {
            b->oom = true;
            return;
        }
        ncap *= 2u;
    }
    char *nd = (char *)realloc(b->data, ncap);
    if (!nd) {
        b->oom = true;
        return;
    }
    b->data = nd;
    b->cap = ncap;
}

static void sb_append_n(StrBuf *b, const char *s, size_t n) {
    if (b->oom || !s || n == 0) return;
    sb_reserve(b, n);
    if (b->oom) return;
    memcpy(b->data + b->len, s, n);
    b->len += n;
    b->data[b->len] = '\0';
}

static void sb_append(StrBuf *b, const char *s) {
    if (!s) return;
    sb_append_n(b, s, strlen(s));
}

static void sb_append_sv(StrBuf *b, StrView sv) {
    if (!sv.ptr || sv.len == 0) return;
    sb_append_n(b, sv.ptr, sv.len);
}

static void sb_append_ch(StrBuf *b, char c) {
    sb_reserve(b, 1u);
    if (b->oom) return;
    b->data[b->len++] = c;
    b->data[b->len] = '\0';
}

static void sb_append_cap_sv(StrBuf *b, StrView sv) {
    if (!sv.ptr || sv.len == 0) return;
    sb_append_ch(b, (char)toupper((unsigned char)sv.ptr[0]));
    if (sv.len > 1u) sb_append_n(b, sv.ptr + 1u, sv.len - 1u);
}

static void sb_append_u64(StrBuf *b, uint64_t v) {
    char tmp[32];
    int n = snprintf(tmp, sizeof(tmp), "%llu", (unsigned long long)v);
    if (n > 0) sb_append_n(b, tmp, (size_t)n);
}

static void sb_append_i64(StrBuf *b, int64_t v) {
    char tmp[32];
    int n = snprintf(tmp, sizeof(tmp), "%lld", (long long)v);
    if (n > 0) sb_append_n(b, tmp, (size_t)n);
}

static void sb_append_upper_ident(StrBuf *b, const char *s) {
    for (const char *p = s; *p; p++) {
        unsigned char c = (unsigned char)*p;
        if (isalnum(c)) sb_append_ch(b, (char)toupper(c));
        else sb_append_ch(b, '_');
    }
}

/* ---- Attribute helpers ---- */

static bool attr_name_is(StrView name, const char *expected_no_at) {
    if (name.len > 0 && name.ptr[0] == '@') {
        name.ptr++;
        name.len--;
    }
    return sv_eq_cstr(name, expected_no_at);
}

static const AstAttr *find_attr(const AstAttrList *list, const char *name_no_at) {
    if (!list || !list->items) return NULL;
    for (uint32_t i = 0; i < list->count; i++) {
        if (attr_name_is(list->items[i].name, name_no_at)) {
            return &list->items[i];
        }
    }
    return NULL;
}

static StrView attr_trimmed_arg(const AstAttr *a) {
    if (!a || !a->has_args || a->raw_args.len == 0) return sv_empty();
    StrView s = a->raw_args;
    if (s.len >= 2u && s.ptr[0] == '(' && s.ptr[s.len - 1u] == ')') {
        s.ptr++;
        s.len -= 2u;
    }
    while (s.len > 0 && isspace((unsigned char)s.ptr[0])) {
        s.ptr++;
        s.len--;
    }
    while (s.len > 0 && isspace((unsigned char)s.ptr[s.len - 1u])) {
        s.len--;
    }
    return s;
}

static bool has_objc_attr(const AstAttrList *attrs) {
    return find_attr(attrs, "objc") != NULL;
}

static bool has_objc_members_attr(const AstAttrList *attrs) {
    return find_attr(attrs, "objcMembers") != NULL;
}

static bool has_nonobjc_attr(const AstAttrList *attrs) {
    return find_attr(attrs, "nonobjc") != NULL;
}

static bool is_private_or_fileprivate(uint64_t mods) {
    return (mods & (MOD_PRIVATE | MOD_FILEPRIVATE)) != 0;
}

/* ---- Known ObjC base classes / frameworks ---- */

typedef enum DeclRole {
    ROLE_NONE, ROLE_CLASS, ROLE_ENUM, ROLE_PROTOCOL, ROLE_EXTENSION, ROLE_ALIAS
} DeclRole;

typedef struct EmitDeclInfo {
    const AstDecl *decl;
    DeclRole       kind;
    bool           emit;
    bool           objc_members;
    bool           has_designated;
    bool           enum_referenced;
    StrView        swift_name;
    StrView        objc_name;
    StrView        super_name;
    struct EmitDeclInfo *parent;
    const struct EmitDeclInfo *init_origin;
    uint32_t pending, first_child;
} EmitDeclInfo;

typedef struct EmitCtx {
    const SourceFile             *sf;
    const SwiftHeaderEmitOptions *opts;
    const char                   *mod_name;
    EmitDeclInfo                 *decls;
    uint32_t                      ndecls;
    EmitDeclInfo                **by_name;
    size_t                        name_mask;
    const EmitDeclInfo           *owner;
    unsigned                      type_depth;
    bool                          unavailable_initializer;
    bool                          need_appkit;
    bool                          need_uikit;
    bool                          need_coregraphics;
    bool                          need_corelocation;
    bool                          need_quartzcore;
    bool                          need_mapkit;
} EmitCtx;

static bool is_known_objc_base_sv(StrView name) {
    static const char *const kBases[] = {
        "NSObject", "NSProxy", "NSOperation", "NSError", "NSCoder", "NSException",
        "NSFormatter", "NSNumberFormatter", "NSDateFormatter",
        "NSView", "NSViewController", "NSWindow", "NSWindowController", "NSControl",
        "NSTextField", "NSButton", "NSImage", "NSEvent", "NSApplication", "NSTableView",
        "UIEvent", "UITouch", "UIStoryboardSegue", "UIStoryboard", "UIBarItem",
        "UIResponder", "UIView", "UIViewController", "UITableViewController",
        "UICollectionViewController", "UINavigationController", "UITabBarController",
        "UISplitViewController", "UIPageViewController", "UIAlertController",
        "UIControl", "UIButton", "UILabel", "UIImageView", "UIScrollView",
        "UITableView", "UITableViewCell", "UITableViewHeaderFooterView",
        "UICollectionView", "UICollectionViewCell", "UICollectionReusableView",
        "UITextField", "UITextView", "UISwitch", "UISlider", "UISegmentedControl",
        "UIActivityIndicatorView", "UIProgressView", "UIStackView", "UIWindow",
        "UIVisualEffectView", "UIGestureRecognizer", "UITapGestureRecognizer",
        "UIPanGestureRecognizer", "UIPinchGestureRecognizer", "UIApplication",
        "UIScene", "UIWindowScene", "UIBarButtonItem", "UINavigationItem",
        "UINavigationBar", "UITabBar", "UITabBarItem", "UIToolbar",
        "UIColor", "UIImage", "UIFont", "UIBezierPath",
        "CALayer", "CAShapeLayer", "CAGradientLayer", "CATransformLayer",
        "CLLocationManager", "CLLocation",
        "MKMapView", "MKAnnotationView", "MKPinAnnotationView",
    };
    for (size_t i = 0; i < sizeof(kBases) / sizeof(kBases[0]); i++) {
        if (sv_eq_cstr(name, kBases[i])) return true;
    }
    return false;
}

static bool sv_to_cstr(StrView sv, char *buf, size_t cap) {
    if (!sv.ptr || sv.len == 0 || sv.len + 1u > cap) {
        if (cap > 0) buf[0] = '\0';
        return false;
    }
    memcpy(buf, sv.ptr, sv.len);
    buf[sv.len] = '\0';
    return true;
}

static bool is_sdk_objc_class(const EmitCtx *ctx, StrView name, bool *out_is_proto) {
    if (out_is_proto) *out_is_proto = false;
    if (!ctx->opts || !ctx->opts->sdk) return false;
    char tmp[128];
    if (!sv_to_cstr(name, tmp, sizeof(tmp))) return false;
    const SdkV2ObjcClass *cls = sdk_v2_find_objc_class(ctx->opts->sdk, tmp);
    if (!cls) return false;
    if (out_is_proto) *out_is_proto = (cls->flags & SDK_V2_OBJC_FLAG_PROTOCOL) != 0;
    return true;
}

/* Only nominal declarations and aliases own names. An extension can precede
 * its target in a combined multi-file AST. */
static EmitDeclInfo **decl_slot(const EmitCtx *ctx, StrView name) {
    size_t i = sv_hash(name) & ctx->name_mask;
    while (ctx->by_name[i] && !sv_eq(ctx->by_name[i]->swift_name, name))
        i = (i + 1) & ctx->name_mask;
    return &ctx->by_name[i];
}

static EmitDeclInfo *lookup_decl(const EmitCtx *ctx, StrView name) {
    return name.len && ctx->by_name ? *decl_slot(ctx, name) : NULL;
}

static void note_framework_for_name(EmitCtx *ctx, StrView name) {
    if (name.len < 2 || sv_starts_with_cstr(name, "UInt") || lookup_decl(ctx, name)) return;
    static const char *const desktop_names[] = {
        "NSView", "NSViewController", "NSWindow", "NSWindowController", "NSControl", "NSTextField",
        "NSButton", "NSImage", "NSEvent", "NSApplication", "NSTableView", "NSApplicationDelegate",
        "NSWindowDelegate", "NSControlTextEditingDelegate", "NSTableViewDelegate", "NSTableViewDataSource",
        "NSTextFieldDelegate", "NSMenuDelegate", "NSColor", "NSFont", "NSMenu", "NSMenuItem"
    };
    if (sv_starts_with_cstr(name, "NS") && !ctx->need_appkit)
        for (size_t i = 0; i < sizeof(desktop_names) / sizeof(*desktop_names); ++i)
            if (sv_eq_cstr(name, desktop_names[i])) ctx->need_appkit = true;
    if (name.len >= 2u && name.ptr[0] == 'U' && name.ptr[1] == 'I') {
        ctx->need_uikit = true;
    } else if (!ctx->need_appkit && sv_eq_cstr(name, "NSDirectionalEdgeInsets")) {
        ctx->need_uikit = true;
    } else if (name.len >= 2u && name.ptr[0] == 'C' && name.ptr[1] == 'G') {
        ctx->need_coregraphics = true;
    } else if (name.len >= 2u && name.ptr[0] == 'C' && name.ptr[1] == 'L') {
        ctx->need_corelocation = true;
    } else if (sv_eq_cstr(name, "CATransform3D") ||
               (name.len >= 2u && name.ptr[0] == 'C' && name.ptr[1] == 'A')) {
        ctx->need_quartzcore = true;
    } else if (name.len >= 2u && name.ptr[0] == 'M' && name.ptr[1] == 'K') {
        ctx->need_mapkit = true;
        ctx->need_corelocation = true;
    }
}

static const EmitDeclInfo *find_local_decl(const EmitCtx *ctx, StrView name) {
    const EmitDeclInfo *info = lookup_decl(ctx, name);
    return info && info->emit ? info : NULL;
}

static const char *imported_protocol(StrView name) {
    static const char *const names[] = {
        "NSURLSessionDelegate", "NSURLSessionTaskDelegate", "NSURLSessionDataDelegate",
        "NSURLSessionDownloadDelegate", "NSURLSessionStreamDelegate", "NSURLSessionWebSocketDelegate"
    };
    if (!sv_starts_with_cstr(name, "URLSession")) return NULL;
    for (size_t i = 0; i < sizeof(names) / sizeof(*names); ++i)
        if (sv_eq_cstr(name, names[i] + 2)) return names[i];
    return NULL;
}

static StrView objc_spelling(const EmitCtx *ctx, StrView name) {
    const EmitDeclInfo *info = find_local_decl(ctx, name);
    if (info) return info->objc_name;
    const char *imported = imported_protocol(name);
    if (imported) return sv_from_cstr(imported);
    return sv_eq_cstr(name, "NSObjectProtocol") ? sv_from_cstr("NSObject") : name;
}

static bool is_local_objc_class(const EmitCtx *ctx, StrView name) {
    const EmitDeclInfo *d = find_local_decl(ctx, name);
    return d != NULL && d->kind == ROLE_CLASS;
}

static bool is_local_objc_enum(const EmitCtx *ctx, StrView name) {
    const EmitDeclInfo *d = find_local_decl(ctx, name);
    return d != NULL && d->kind == ROLE_ENUM;
}

static bool is_local_objc_protocol(const EmitCtx *ctx, StrView name) {
    const EmitDeclInfo *d = find_local_decl(ctx, name);
    return d != NULL && d->kind == ROLE_PROTOCOL;
}

static bool is_any_objc_protocol(const EmitCtx *ctx, StrView name) {
    if (lookup_decl(ctx, name)) return is_local_objc_protocol(ctx, name);
    if (imported_protocol(name)) return true;
    static const char *const kProtos[] = {
        "NSObjectProtocol", "NSCoding", "NSSecureCoding", "NSCopying",
        "NSMutableCopying", "NSApplicationDelegate", "NSWindowDelegate", "NSControlTextEditingDelegate",
        "NSTableViewDelegate", "NSTableViewDataSource", "NSTextFieldDelegate", "NSMenuDelegate",
        "NSDiscardableContent", "NSFastEnumeration", "NSLocking", "NSFilePresenter",
        "UIApplicationDelegate", "UISceneDelegate",
        "UIWindowSceneDelegate", "UITableViewDataSource", "UITableViewDelegate",
        "UICollectionViewDataSource", "UICollectionViewDelegate",
        "UITextFieldDelegate", "UITextViewDelegate", "UIScrollViewDelegate",
        "UIAdaptivePresentationControllerDelegate", "UINavigationControllerDelegate",
        "UITabBarControllerDelegate", "UIImagePickerControllerDelegate", "UISearchBarDelegate",
        "UISearchResultsUpdating", "UIContentContainer", "UIViewControllerTransitioningDelegate",
        "UIGestureRecognizerDelegate", "CLLocationManagerDelegate",
        "MKMapViewDelegate", "CAAnimationDelegate",
    };
    for (size_t i = 0; i < sizeof(kProtos) / sizeof(kProtos[0]); i++) {
        if (sv_eq_cstr(name, kProtos[i])) return true;
    }
    bool is_proto = false;
    if (is_sdk_objc_class(ctx, name, &is_proto) && is_proto) return true;
    return false;
}

static bool is_any_objc_class_name(const EmitCtx *ctx, StrView name) {
    if (lookup_decl(ctx, name)) return is_local_objc_class(ctx, name);
    if (is_known_objc_base_sv(name)) return true;
    bool is_proto = false;
    if (is_sdk_objc_class(ctx, name, &is_proto) && !is_proto) return true;
    /* Common object prefixes, excluding known value types. */
    if (name.len >= 3u) {
        if (memcmp(name.ptr, "NS", 2) == 0 && !sv_eq_cstr(name, "NSRange") &&
            !sv_eq_cstr(name, "NSInteger") && !sv_eq_cstr(name, "NSUInteger") &&
            !sv_eq_cstr(name, "NSDirectionalEdgeInsets") &&
            !sv_eq_cstr(name, "NSComparisonResult") &&
            !sv_eq_cstr(name, "NSTimeInterval")) {
            return true;
        }
        if (memcmp(name.ptr, "UI", 2) == 0 && !sv_eq_cstr(name, "UIEdgeInsets") &&
            !sv_eq_cstr(name, "UIOffset") && !sv_eq_cstr(name, "UIRectEdge") &&
            !sv_eq_cstr(name, "UInt") && !sv_eq_cstr(name, "UInt8") &&
            !sv_eq_cstr(name, "UInt16") && !sv_eq_cstr(name, "UInt32") &&
            !sv_eq_cstr(name, "UInt64")) {
            return true;
        }
    }
    return false;
}

static StrView get_named_type_leaf(const AstType *t) {
    if (!t) return sv_empty();
    if (t->kind == TYPE_ATTRIBUTED) return get_named_type_leaf(t->as.attributed.inner);
    if (t->kind == TYPE_NAMED) return t->as.named.name.name;
    return sv_empty();
}

/* Keep commas inside quoted availability messages together. Extracted
 * arguments are borrowed from the original attribute spelling. */
static StrView header_trim(StrView s) {
    while (s.len && isspace((unsigned char)s.ptr[0])) { ++s.ptr; --s.len; }
    while (s.len && isspace((unsigned char)s.ptr[s.len - 1])) --s.len;
    return s;
}

static StrView header_arg(StrView *args) {
    bool quoted = false;
    uint32_t i = 0;
    while (i < args->len) {
        char c = args->ptr[i];
        if (c == ',' && !quoted) break;
        if (c == '"') quoted = !quoted;
        else if (c == '\\' && quoted && i + 1 < args->len) ++i;
        ++i;
    }
    StrView value = header_trim(sv_make(args->ptr, i));
    if (i < args->len) ++i;
    args->ptr += i;
    args->len -= i;
    return value;
}

static const char *header_platform(StrView platform) {
    if (sv_eq_cstr(platform, "macOS") || sv_eq_cstr(platform, "OSX")) return "macos";
    if (sv_eq_cstr(platform, "iOS")) return "ios";
    if (sv_eq_cstr(platform, "watchOS")) return "watchos";
    if (sv_eq_cstr(platform, "tvOS")) return "tvos";
    if (sv_eq_cstr(platform, "visionOS")) return "visionos";
    if (sv_eq_cstr(platform, "macCatalyst")) return "maccatalyst";
    return NULL;
}

static bool header_version(StrView s) {
    if (!s.len || s.ptr[0] == '.' || s.ptr[s.len - 1] == '.') return false;
    for (uint32_t i = 0; i < s.len; ++i) {
        if (isdigit((unsigned char)s.ptr[i])) continue;
        if (s.ptr[i] != '.' || (i && s.ptr[i - 1] == '.')) return false;
    }
    return true;
}

static bool header_literal(StrView s) {
    if (s.len < 2 || s.ptr[0] != '"' || s.ptr[s.len - 1] != '"') return false;
    for (uint32_t i = 1; i + 1 < s.len; ++i) {
        if (s.ptr[i] == '"' || s.ptr[i] == '\n' || s.ptr[i] == '\r') return false;
        if (s.ptr[i] == '\\' && ++i == s.len - 1) return false;
    }
    return true;
}

static bool preposition(StrView s, bool first);
static StrView identifier(StrView s);

static void header_renamed(StrBuf *out, StrView spelling) {
    StrView name = sv_make(spelling.ptr + 1, spelling.len - 2);
    const char *args = memchr(name.ptr, '(', name.len);
    if (!args || name.ptr[name.len - 1] != ')') {
        sb_append_sv(out, name);
        return;
    }
    StrView base = sv_make(name.ptr, (uint32_t)(args - name.ptr));
    sb_append_sv(out, base);
    const char *end = name.ptr + name.len - 1;
    bool first = true;
    for (const char *p = args + 1; p < end;) {
        const char *sep = memchr(p, ':', (size_t)(end - p));
        if (!sep) break;
        StrView label = sv_make(p, (uint32_t)(sep - p));
        if (label.len && !sv_eq_cstr(label, "_")) {
            if (first) {
                if (!preposition(base, false) && !preposition(label, true)) sb_append(out, "With");
                sb_append_cap_sv(out, label);
            } else sb_append_sv(out, label);
        }
        sb_append_ch(out, ':');
        first = false;
        p = sep + 1;
    }
}

static StrView availability_name(const AstDecl *d) {
    switch (d->kind) {
        case DECL_INIT: return sv_from_cstr("init");
        case DECL_FUNC: return identifier(d->as.func_decl.name.name);
        case DECL_VAR:
        case DECL_LET:
            if (d->as.var_decl.binding_count) {
                const AstPattern *p = d->as.var_decl.bindings[0].pattern;
                if (p && p->kind == PAT_IDENT) return identifier(p->as.ident.name);
            }
            return sv_empty();
        default: return identifier(d->as.type_decl.name.name);
    }
}

static void availability_message(StrBuf *out, const AstDecl *d, StrView message, StrView renamed) {
    sb_append_ch(out, '"');
    if (renamed.len) {
        sb_append_ch(out, '\'');
        sb_append_sv(out, availability_name(d));
        sb_append(out, "' has been renamed to '");
        header_renamed(out, renamed);
        sb_append(out, message.len ? "': " : "'");
    }
    if (message.len) sb_append_n(out, message.ptr + 1, message.len - 2);
    sb_append_ch(out, '"');
}

static void emit_header_availability(StrBuf *out, const AstDecl *d) {
    /* The generated declaration lists availability in reverse source order. */
    for (uint32_t i = d->attrs.count; i; --i) {
        const AstAttr *a = &d->attrs.items[i - 1];
        if (!attr_name_is(a->name, "available")) continue;
        StrView args = attr_trimmed_arg(a);
        if (!args.len) continue;
        StrView first = header_arg(&args);
        bool all = sv_eq_cstr(first, "*");
        const char *platform = header_platform(first);
        if (!platform && !all) {
            /* Short form with one or more platform/version pairs. */
            struct { const char *os; StrView version; } pairs[6];
            size_t count = 0;
            for (StrView item = first; item.len; item = args.len ? header_arg(&args) : sv_empty()) {
                uint32_t j = 0;
                while (j < item.len && !isspace((unsigned char)item.ptr[j])) ++j;
                const char *os = header_platform(sv_make(item.ptr, j));
                StrView version = header_trim(sv_make(item.ptr + j, item.len - j));
                if (!os || !header_version(version) || count == sizeof(pairs) / sizeof(*pairs)) continue;
                pairs[count].os = os;
                pairs[count++].version = version;
            }
            while (count) {
                --count;
                sb_append(out, " SWIFT_AVAILABILITY(");
                sb_append(out, pairs[count].os);
                sb_append(out, ",introduced=");
                sb_append_sv(out, pairs[count].version);
                sb_append_ch(out, ')');
            }
            continue;
        }
        bool unavailable = false, deprecated = false;
        StrView message = sv_empty(), renamed = sv_empty();
        const char *const fields[] = {"introduced", "deprecated", "obsoleted"};
        StrView versions[3] = {0};
        while (args.len) {
            StrView item = header_arg(&args);
            if (sv_eq_cstr(item, "unavailable")) unavailable = true;
            if (sv_eq_cstr(item, "deprecated")) deprecated = true;
            const char *colon = memchr(item.ptr, ':', item.len);
            if (!colon) continue;
            StrView key = header_trim(sv_make(item.ptr, (uint32_t)(colon - item.ptr)));
            StrView value = header_trim(sv_make(colon + 1, (uint32_t)(item.ptr + item.len - colon - 1)));
            if (sv_eq_cstr(key, "message") && header_literal(value)) message = value;
            if (sv_eq_cstr(key, "renamed") && header_literal(value)) renamed = value;
            for (unsigned j = 0; j < 3; ++j)
                if (sv_eq_cstr(key, fields[j]) && header_version(value)) versions[j] = value;
        }
        if (all) {
            if (!unavailable && !deprecated) continue;
            sb_append(out, unavailable ? " SWIFT_UNAVAILABLE" : " SWIFT_DEPRECATED");
            if (message.len || renamed.len) {
                sb_append(out, "_MSG(");
                availability_message(out, d, message, unavailable ? renamed : sv_empty());
                if (!unavailable && renamed.len) {
                    sb_append(out, ", \"");
                    header_renamed(out, renamed);
                    sb_append_ch(out, '"');
                }
                sb_append_ch(out, ')');
            }
            continue;
        }
        if (!unavailable && !deprecated && !versions[0].len && !versions[1].len && !versions[2].len)
            continue;
        sb_append(out, " SWIFT_AVAILABILITY(");
        sb_append(out, platform);
        if (unavailable) sb_append(out, ",unavailable");
        else {
            for (unsigned j = 0; j < 3; ++j) {
                if (!versions[j].len) continue;
                sb_append_ch(out, ',');
                sb_append(out, fields[j]);
                sb_append_ch(out, '=');
                sb_append_sv(out, versions[j]);
            }
            if (deprecated && !versions[1].len) sb_append(out, ",deprecated=0.0.1");
        }
        if (message.len || renamed.len) {
            sb_append(out, ",message=");
            availability_message(out, d, message, renamed);
        }
        sb_append_ch(out, ')');
    }
}

/* ---- Swift -> ObjC type mapping ---- */

typedef enum ObjcMemAttr {
    MEM_SCALAR = 0,
    MEM_STRONG,
    MEM_COPY,
} ObjcMemAttr;

static StrView inherited_name(const EmitCtx *ctx, const AstType *type);

static bool is_void_type(const AstType *t) {
    if (!t) return true;
    if (t->kind == TYPE_ATTRIBUTED) return is_void_type(t->as.attributed.inner);
    if (t->kind == TYPE_TUPLE && t->as.tuple.elem_count == 0) return true;
    if (t->kind == TYPE_NAMED && sv_eq_cstr(t->as.named.name.name, "Void")) return true;
    return false;
}

static const char *map_integer_type(StrView name) {
    if (sv_eq_cstr(name, "Int"))    return "NSInteger";
    if (sv_eq_cstr(name, "UInt"))   return "NSUInteger";
    if (sv_eq_cstr(name, "Int8"))   return "int8_t";
    if (sv_eq_cstr(name, "Int16"))  return "int16_t";
    if (sv_eq_cstr(name, "Int32"))  return "int32_t";
    if (sv_eq_cstr(name, "Int64"))  return "int64_t";
    if (sv_eq_cstr(name, "UInt8"))  return "uint8_t";
    if (sv_eq_cstr(name, "UInt16")) return "uint16_t";
    if (sv_eq_cstr(name, "UInt32")) return "uint32_t";
    if (sv_eq_cstr(name, "UInt64")) return "uint64_t";
    return NULL;
}

typedef struct TypeSpelling {
    const char *swift, *objc;
} TypeSpelling;

static const char *mapped_spelling(StrView name, const TypeSpelling *map) {
    for (; map->swift; map++) if (sv_eq_cstr(name, map->swift)) return map->objc;
    return NULL;
}

/* Value bridges have copy semantics. An explicitly imported reference to
 * the same underlying class instead has ordinary object ownership. */
static const char *map_bridged_value_class(StrView name) {
    static const TypeSpelling map[] = {
        {"String", "NSString"}, {"Substring", "NSString"}, {"Data", "NSData"},
        {"Date", "NSDate"}, {"URL", "NSURL"}, {"UUID", "NSUUID"},
        {"IndexPath", "NSIndexPath"}, {"IndexSet", "NSIndexSet"}, {"Locale", "NSLocale"},
        {"Calendar", "NSCalendar"}, {"TimeZone", "NSTimeZone"}, {"Error", "NSError"},
        {"URLRequest", "NSURLRequest"}, {"URLComponents", "NSURLComponents"},
        {"URLQueryItem", "NSURLQueryItem"}, {"DateComponents", "NSDateComponents"},
        {"DateInterval", "NSDateInterval"}, {"PersonNameComponents", "NSPersonNameComponents"},
        {"CharacterSet", "NSCharacterSet"}, {"Notification", "NSNotification"},
        {"AnyHashable", "NSObject"}, {"Measurement", "NSMeasurement"},
        {NULL, NULL}
    };
    return mapped_spelling(name, map);
}

static bool imported_class_name(StrView name) {
    static const char *const names[] = {
        "Bundle", "FileHandle", "FileManager", "Formatter", "DateFormatter", "NumberFormatter",
        "ByteCountFormatter", "DateComponentsFormatter", "DateIntervalFormatter", "ISO8601DateFormatter",
        "URLSession", "URLSessionTask", "URLSessionDataTask", "URLSessionDownloadTask",
        "URLSessionConfiguration", "URLResponse", "HTTPURLResponse", "URLCache", "URLCredential",
        "URLProtectionSpace", "NotificationCenter", "Operation", "OperationQueue", "BlockOperation",
        "Progress", "RunLoop", "Timer", "Thread", "ProcessInfo", "UserDefaults", "Unit",
        "Dimension", "Stream", "InputStream", "OutputStream", "Scanner", "Port", "UndoManager",
        "ValueTransformer", "MeasurementFormatter", "UnitConverter", "UnitConverterLinear"
    };
    for (size_t i = 0; i < sizeof(names) / sizeof(*names); i++)
        if (sv_eq_cstr(name, names[i])) return true;
    return sv_starts_with_cstr(name, "Unit") && name.len > 4 && isupper((unsigned char)name.ptr[4]);
}

static const char *map_scalar_type(StrView name) {
    const char *integer = map_integer_type(name);
    if (integer) return integer;
    static const TypeSpelling map[] = {
        {"Bool", "BOOL"}, {"ObjCBool", "BOOL"}, {"Double", "double"}, {"Float", "float"},
        {"Float32", "float"}, {"Float64", "double"}, {"CGFloat", "CGFloat"},
        {"TimeInterval", "NSTimeInterval"}, {"Decimal", "NSDecimal"},
        {"ComparisonResult", "enum NSComparisonResult"},
        {"CChar", "char"}, {"CSignedChar", "signed char"}, {"CUnsignedChar", "unsigned char"},
        {"CShort", "short"}, {"CUnsignedShort", "unsigned short"}, {"CInt", "int"},
        {"CUnsignedInt", "unsigned int"}, {"CLong", "long"}, {"CUnsignedLong", "unsigned long"},
        {"CLongLong", "long long"}, {"CUnsignedLongLong", "unsigned long long"},
        {"CBool", "bool"}, {"CFloat", "float"}, {"CDouble", "double"},
        {NULL, NULL}
    };
    return mapped_spelling(name, map);
}

static const char *mapped_typedef(const AstType *t, StrView name) {
    if (!t || t->kind != TYPE_NAMED) return NULL;
    StrView base = get_named_type_leaf(t->as.named.base);
    if (sv_eq_cstr(base, "Notification") && sv_eq_cstr(name, "Name")) return "NSNotificationName";
    if (sv_eq_cstr(base, "NSAttributedString") && sv_eq_cstr(name, "Key")) return "NSAttributedStringKey";
    if (sv_eq_cstr(base, "RunLoop") && sv_eq_cstr(name, "Mode")) return "NSRunLoopMode";
    if (sv_eq_cstr(base, "NSException") && sv_eq_cstr(name, "Name")) return "NSExceptionName";
    static const TypeSpelling map[] = {
        {"NSNotificationName", "NSNotificationName"}, {"NSAttributedStringKey", "NSAttributedStringKey"},
        {"NSRunLoopMode", "NSRunLoopMode"}, {"NSExceptionName", "NSExceptionName"},
        {"NSErrorDomain", "NSErrorDomain"}, {"DispatchQueue", "dispatch_queue_t"},
        {"DispatchGroup", "dispatch_group_t"}, {"DispatchSemaphore", "dispatch_semaphore_t"},
        {NULL, NULL}
    };
    return mapped_spelling(name, map);
}

static bool is_known_c_struct_value(StrView name) {
    static const char *const kStructs[] = {
        "NSRange", "NSComparisonResult", "NSInteger", "NSUInteger", "NSTimeInterval",
        "CGPoint", "CGSize", "CGRect", "CGVector", "CGAffineTransform",
        "CATransform3D", "UIEdgeInsets", "NSDirectionalEdgeInsets", "UIOffset",
        "UIRectEdge", "CLLocationCoordinate2D", "MKCoordinateSpan",
        "MKCoordinateRegion", "MKMapPoint", "MKMapSize", "MKMapRect",
    };
    for (size_t i = 0; i < sizeof(kStructs) / sizeof(kStructs[0]); i++) {
        if (sv_eq_cstr(name, kStructs[i])) return true;
    }
    return false;
}

typedef enum Nullability {
    NONNULL, NULLABLE, UNSPECIFIED, NULLABLE_OBJECT
} Nullability;

/* Actual arguments are resolved in the caller's context. This lets an
 * alias use another alias with the same formal name without hiding the
 * outer substitution or mutating the source tree. */
typedef struct HeaderBinding {
    const AstGenericClause *formals;
    AstType *const *actuals;
    const struct HeaderBinding *outer;
} HeaderBinding;

typedef struct HeaderType {
    const AstType *type;
    Nullability nulls;
    bool escaping, c_function, invalid;
} HeaderType;

static void type_attributes(HeaderType *h, const AstAttrList *attrs) {
    h->escaping |= find_attr(attrs, "escaping") != NULL;
    const AstAttr *convention = find_attr(attrs, "convention");
    if (convention) {
        StrView value = attr_trimmed_arg(convention);
        if (sv_eq_cstr(value, "c")) h->c_function = true;
        else if (!sv_eq_cstr(value, "block")) h->invalid = true;
    }
}

/* A qualified import must not accidentally resolve to a same-named
 * declaration or alias in the current module. */
static EmitDeclInfo *header_local_decl(const EmitCtx *ctx, const AstType *t) {
    if (!t || t->kind != TYPE_NAMED) return NULL;
    if (t->as.named.base && !sv_eq_cstr(get_named_type_leaf(t->as.named.base), ctx->mod_name))
        return NULL;
    return lookup_decl(ctx, t->as.named.name.name);
}

/* An attributed function's argument tuple can carry its convention and
 * escaping attributes. Preserve those even through imported aliases. */
static HeaderType resolve_header_type(const EmitCtx *ctx, const AstType *t, Nullability nulls,
                                      const HeaderBinding **scope) {
    HeaderType h = {.nulls = nulls};
    if (!t) return h;
    for (unsigned depth = 0; t && depth < 64; depth++) {
        if (t->kind == TYPE_ATTRIBUTED) {
            if (sv_eq_cstr(t->as.attributed.specifier, "inout")) h.invalid = true;
            type_attributes(&h, &t->as.attributed.attrs);
            t = t->as.attributed.inner;
        } else if (t->kind == TYPE_EXISTENTIAL) {
            t = t->as.unary.inner;
        } else if (t->kind == TYPE_OPTIONAL || t->kind == TYPE_IUO ||
                   (t->kind == TYPE_NAMED && sv_eq_cstr(t->as.named.name.name, "Optional") &&
                    !header_local_decl(ctx, t))) {
            if (h.nulls == UNSPECIFIED || h.nulls == NULLABLE) h.invalid = true;
            h.nulls = t->kind == TYPE_IUO ? UNSPECIFIED : NULLABLE;
            if (t->kind != TYPE_NAMED) t = t->as.unary.inner;
            else if (t->as.named.generic_arg_count == 1 && t->as.named.generic_args)
                t = t->as.named.generic_args[0];
            else break;
        } else {
            if (t->kind == TYPE_NAMED && !t->as.named.generic_arg_count) {
                if (scope && *scope && !t->as.named.base) {
                    const HeaderBinding *b = *scope;
                    uint32_t i = 0;
                    while (i < b->formals->param_count &&
                           !sv_eq(b->formals->params[i].name.name, t->as.named.name.name)) i++;
                    if (i < b->formals->param_count) {
                        t = b->actuals[i];
                        *scope = b->outer;
                        continue;
                    }
                }
                const EmitDeclInfo *alias = header_local_decl(ctx, t);
                if (alias && alias->kind == ROLE_ALIAS) {
                    t = alias->decl->as.alias_decl.aliased_type;
                    continue;
                }
            }
            if (t->kind == TYPE_FUNC && ast_func_type_is_variadic(t)) break; /* C has no such block */
            h.type = t;
            return h;
        }
    }
    h.invalid = true;
    return h;
}

static const AstType *unwrapped_type(const EmitCtx *ctx, const AstType *t, Nullability *nulls) {
    HeaderType h = resolve_header_type(ctx, t, *nulls, NULL);
    *nulls = h.nulls;
    return h.invalid ? NULL : h.type;
}

static StrView inherited_name(const EmitCtx *ctx, const AstType *type) {
    Nullability nulls = NONNULL;
    const AstType *base = unwrapped_type(ctx, type, &nulls);
    return nulls == NONNULL ? get_named_type_leaf(base) : sv_empty();
}

/* A NULL output performs the same walk for visibility checks without
 * building a discarded declaration. */
static void type_text(StrBuf *out, const char *s) {
    if (out) sb_append(out, s);
}

static void type_name(StrBuf *out, StrView name) {
    if (out) sb_append_sv(out, name);
}

typedef enum HeaderUse {
    H_VALUE, H_RESULT, H_PARAMETER, H_GENERIC, H_POINTEE
} HeaderUse;

typedef struct HeaderWalk {
    EmitCtx *ctx;
    size_t budget;
    const HeaderBinding *scope;
} HeaderWalk;

/* Collection erasure and selector construction need the outer shape of an
 * alias. Keep bindings in the caller so it can also visit tuple elements. */
typedef struct MemberBindings {
    const HeaderBinding *scope;
    HeaderBinding entries[64];
} MemberBindings;

static const AstType *member_type(const EmitCtx *ctx, const AstType *t,
                                  Nullability *nulls, MemberBindings *bindings) {
    for (size_t i = 0; i < sizeof(bindings->entries) / sizeof(*bindings->entries); ++i) {
        HeaderType h = resolve_header_type(ctx, t, *nulls, &bindings->scope);
        if (h.invalid) return NULL;
        *nulls = h.nulls;
        t = h.type;
        if (!t || t->kind != TYPE_NAMED || !t->as.named.generic_arg_count) return t;
        const EmitDeclInfo *alias = header_local_decl(ctx, t);
        if (!alias || alias->kind != ROLE_ALIAS) return t;
        const AstGenericClause *formals = &alias->decl->as.alias_decl.generics;
        if (!t->as.named.generic_args || formals->param_count != t->as.named.generic_arg_count)
            return NULL;
        bindings->entries[i] = (HeaderBinding){formals, t->as.named.generic_args, bindings->scope};
        bindings->scope = &bindings->entries[i];
        t = alias->decl->as.alias_decl.aliased_type;
    }
    return NULL;
}

static HeaderType peek_header_type(HeaderWalk *walk, const AstType *t) {
    MemberBindings bindings = {.scope = walk->scope};
    HeaderType h = {.nulls = NONNULL};
    h.type = member_type(walk->ctx, t, &h.nulls, &bindings);
    h.invalid = !h.type;
    return h;
}

static bool bridge_type(HeaderWalk *walk, StrBuf *out, const AstType *t, Nullability nulls,
                        HeaderUse use, StrView declarator, ObjcMemAttr *mem);

static bool nested_type(HeaderWalk *walk, StrBuf *out, const AstType *t, HeaderUse use) {
    ObjcMemAttr mem;
    return t && bridge_type(walk, out, t, NONNULL, use, sv_empty(), &mem);
}

static bool bridge_block(HeaderWalk *walk, StrBuf *out, const HeaderType *h, HeaderUse use,
                         const char *suffix, StrView name) {
    const AstType *fn = h->type;
    if (fn->as.func.is_async || fn->as.func.is_throws || use == H_GENERIC ||
        (fn->as.func.param_count && !fn->as.func.params)) return false;
    if (use == H_PARAMETER && h->nulls == NONNULL && !h->escaping && !h->c_function)
        type_text(out, "SWIFT_NOESCAPE ");

    /* Build the declarator inside out so a block may itself return a block.
     * Only the return type can determine where the final name belongs. */
    StrBuf buf = {0};
    StrBuf *decl = out ? &buf : NULL;
    if (decl && !sb_init(decl, 64)) {
        out->oom = true;
        return false;
    }
    type_text(decl, h->c_function ? "(*" : "(^");
    type_text(decl, suffix);
    if (name.len) {
        type_text(decl, " ");
        type_name(decl, name);
    }
    type_text(decl, ")(");
    uint32_t count = fn->as.func.param_count;
    if (!count) type_text(decl, "void");
    bool ok = true;
    for (uint32_t i = 0; i < count && ok; i++) {
        if (i) type_text(decl, ", ");
        ok = nested_type(walk, decl, fn->as.func.params[i], H_PARAMETER);
    }
    type_text(decl, ")");
    if (out && (buf.oom || buf.len > UINT32_MAX)) {
        out->oom = true;
        ok = false;
    }
    if (ok) {
        ObjcMemAttr ignored;
        ok = bridge_type(walk, out, fn->as.func.ret_type, NONNULL, H_VALUE,
                         sv_make(buf.data, (uint32_t)buf.len), &ignored);
    }
    sb_free(&buf);
    return ok;
}

typedef struct HeaderCollection {
    const char *name;
    const AstType *args[2];
    uint32_t count;
} HeaderCollection;

static HeaderCollection header_collection(const AstType *t, StrView name) {
    if (t->kind == TYPE_ARRAY)
        return (HeaderCollection){"NSArray", {t->as.unary.inner, NULL}, 1};
    if (t->kind == TYPE_DICT)
        return (HeaderCollection){"NSDictionary", {t->as.dict.key, t->as.dict.value}, 2};
    HeaderCollection c = {0};
    if (sv_eq_cstr(name, "Set")) c.name = "NSSet";
    else if (sv_eq_cstr(name, "Array")) c.name = "NSArray";
    else if (sv_eq_cstr(name, "Dictionary")) c.name = "NSDictionary";
    if (c.name) {
        c.count = sv_eq_cstr(name, "Dictionary") ? 2 : 1;
        if (t->as.named.generic_arg_count == c.count && t->as.named.generic_args)
            for (uint32_t i = 0; i < c.count; i++) c.args[i] = t->as.named.generic_args[i];
    }
    return c;
}

static bool is_any_value(const AstType *t, StrView name) {
    return (t && t->kind == TYPE_ANY) || sv_eq_cstr(name, "Any") || sv_eq_cstr(name, "AnyObject");
}

static bool bridge_collection(HeaderWalk *walk, StrBuf *out, const HeaderCollection *c) {
    type_text(out, c->name);
    /* Inferred collection literals need not have an explicit element type. */
    if (c->args[0]) {
        HeaderType first = peek_header_type(walk, c->args[0]);
        if (first.invalid || first.nulls != NONNULL) return false;
        StrView name = get_named_type_leaf(first.type);
        bool dictionary = c->count == 2;
        bool broad = sv_eq_cstr(name, "AnyHashable") || sv_eq_cstr(name, "NSObject");
        bool erase = false;
        if (dictionary) {
            HeaderType value = peek_header_type(walk, c->args[1]);
            if (!value.type || value.invalid || value.nulls != NONNULL) return false;
            erase = broad && is_any_value(value.type, get_named_type_leaf(value.type));
        } else if (!strcmp(c->name, "NSSet")) erase = broad;
        else erase = is_any_value(first.type, name);
        if (!erase) {
            type_text(out, "<");
            if (dictionary && broad) type_text(out, "id<NSCopying>");
            else if (!nested_type(walk, out, c->args[0], H_GENERIC)) return false;
            if (dictionary) {
                type_text(out, ", ");
                if (!nested_type(walk, out, c->args[1], H_GENERIC)) return false;
            }
            type_text(out, ">");
        }
    }
    type_text(out, " *");
    return true;
}

static bool protocol_refines(HeaderWalk *walk, StrView name, StrView parent, unsigned depth) {
    if (sv_eq(name, parent)) return true;
    if (sv_eq_cstr(name, "NSSecureCoding") && sv_eq_cstr(parent, "NSCoding")) return true;
    const EmitDeclInfo *info = find_local_decl(walk->ctx, name);
    if (!info || info->kind != ROLE_PROTOCOL || !depth || !walk->budget) return false;
    walk->budget--;
    const AstDecl *d = info->decl;
    for (uint32_t i = 0; i < d->as.type_decl.inherit_count; i++) {
        StrView p = inherited_name(walk->ctx, d->as.type_decl.inherits[i]);
        if (protocol_refines(walk, p, parent, depth - 1)) return true;
    }
    return false;
}

static bool protocol_precedes(EmitCtx *ctx, StrView a, StrView b) {
    bool local_a = is_local_objc_protocol(ctx, a), local_b = is_local_objc_protocol(ctx, b);
    if (local_a != local_b) return local_b;
    int r = memcmp(a.ptr, b.ptr, a.len < b.len ? a.len : b.len);
    return r < 0 || (r == 0 && a.len < b.len);
}

typedef struct HeaderComposition {
    StrView base, protocols[64];
    size_t count;
} HeaderComposition;

/* A typealias can contribute multiple protocols. Flatten its components
 * into the same list so sorting and refinement work across aliases. */
static bool collect_composition(HeaderWalk *walk, const AstType *t, HeaderComposition *parts,
                                unsigned depth) {
    if (!depth) return false;
    EmitCtx *ctx = walk->ctx;
    uint32_t n = t->kind == TYPE_COMPOSITION ? t->as.comp.type_count : 1;
    for (uint32_t i = 0; i < n; i++) {
        if (!walk->budget) return false;
        walk->budget--;
        const AstType *part = t->kind == TYPE_COMPOSITION ? t->as.comp.types[i] : t;
        HeaderType h = peek_header_type(walk, part);
        if (h.invalid || !h.type || h.nulls != NONNULL) return false;
        if (h.type->kind == TYPE_COMPOSITION) {
            if (!collect_composition(walk, h.type, parts, depth - 1)) return false;
            continue;
        }
        StrView name = inherited_name(ctx, h.type);
        if (sv_eq_cstr(name, "AnyObject") || sv_eq_cstr(name, "Sendable")) continue;
        if (!is_any_objc_protocol(ctx, name)) {
            if (parts->base.len || !is_any_objc_class_name(ctx, name)) return false;
            parts->base = objc_spelling(ctx, name);
            continue;
        }
        bool implied = false;
        for (size_t j = 0; j < parts->count;) {
            if (protocol_refines(walk, parts->protocols[j], name, 64)) {
                implied = true;
                break;
            }
            if (protocol_refines(walk, name, parts->protocols[j], 64)) {
                parts->count--;
                memmove(&parts->protocols[j], &parts->protocols[j + 1],
                        (parts->count - j) * sizeof(*parts->protocols));
            } else j++;
        }
        if (implied) continue;
        if (parts->count == sizeof(parts->protocols) / sizeof(*parts->protocols)) return false;
        size_t j = parts->count++;
        while (j && protocol_precedes(ctx, name, parts->protocols[j - 1])) {
            parts->protocols[j] = parts->protocols[j - 1];
            j--;
        }
        parts->protocols[j] = name;
    }
    return true;
}

static bool bridge_composition(HeaderWalk *walk, StrBuf *out, const AstType *t, bool meta) {
    HeaderComposition parts = {0};
    if (!collect_composition(walk, t, &parts, 64)) return false;
    EmitCtx *ctx = walk->ctx;
    if (parts.base.len && out) note_framework_for_name(ctx, parts.base);
    if (parts.base.len) type_name(out, parts.base);
    else type_text(out, meta ? "Class" : "id");
    for (size_t i = 0; i < parts.count; i++) {
        type_text(out, i ? ", " : "<");
        if (out) note_framework_for_name(ctx, parts.protocols[i]);
        type_name(out, objc_spelling(ctx, parts.protocols[i]));
    }
    if (parts.count) type_text(out, ">");
    if (parts.base.len) type_text(out, " *");
    return true;
}

static bool bridge_metatype(HeaderWalk *walk, StrBuf *out, const AstType *t) {
    HeaderType base = peek_header_type(walk, t->as.metatype.base);
    if (!base.type || base.invalid || base.nulls != NONNULL || t->as.metatype.is_protocol) return false;
    StrView name = get_named_type_leaf(base.type);
    if (out) note_framework_for_name(walk->ctx, name);
    if (is_any_objc_protocol(walk->ctx, name)) return bridge_composition(walk, out, base.type, true);
    if (sv_eq_cstr(name, "AnyObject")) {
        type_text(out, "Class");
        return true;
    }
    bool imported = imported_class_name(name) && !header_local_decl(walk->ctx, base.type);
    if (!imported && !is_any_objc_class_name(walk->ctx, name)) return false;
    type_text(out, "SWIFT_METATYPE(");
    if (imported) type_text(out, "NS");
    type_name(out, imported ? name : objc_spelling(walk->ctx, name));
    type_text(out, ")");
    return true;
}

static bool bridge_object(HeaderWalk *walk, StrBuf *out, const AstType *t, StrView name,
                          const char *object, ObjcMemAttr *mem) {
    EmitCtx *ctx = walk->ctx;
    *mem = MEM_STRONG;
    if (t->kind == TYPE_COMPOSITION || (!object && is_any_objc_protocol(ctx, name)))
        return bridge_composition(walk, out, t, false);
    if (is_any_value(t, name)) {
        type_text(out, "id");
        return true;
    }
    if (t->kind != TYPE_NAMED) return false;
    if (object) {
        *mem = sv_eq_cstr(name, "Error") ? MEM_SCALAR : MEM_COPY;
        type_text(out, object);
    } else if (!header_local_decl(ctx, t) && imported_class_name(name)) {
        type_text(out, "NS");
        type_name(out, name);
    } else if (is_any_objc_class_name(ctx, name)) {
        type_name(out, header_local_decl(ctx, t) ? objc_spelling(ctx, name) : name);
    } else return false;

    uint32_t count = t->as.named.generic_arg_count;
    if (count && (!t->as.named.generic_args || header_local_decl(ctx, t))) return false;
    for (uint32_t i = 0; i < count; i++) {
        type_text(out, i ? ", " : "<");
        if (!nested_type(walk, out, t->as.named.generic_args[i], H_GENERIC)) return false;
    }
    type_text(out, count ? "> *" : " *");
    return true;
}

static bool bridge_resolved(HeaderWalk *walk, StrBuf *out, HeaderType h, HeaderUse use,
                            StrView declarator, ObjcMemAttr *mem) {
    if (h.invalid) return false;
    EmitCtx *ctx = walk->ctx;
    const AstType *t = h.type;
    bool generic = use == H_GENERIC;
    bool optional = h.nulls == NULLABLE || h.nulls == UNSPECIFIED;
    if (generic && optional) return false;
    const char *suffix = generic ? "" : h.nulls == NONNULL ? " _Nonnull" :
                         h.nulls == UNSPECIFIED ? " _Null_unspecified" : " _Nullable";
    StrView name = get_named_type_leaf(t);
    if (out) note_framework_for_name(ctx, name);
    const char *scalar = map_scalar_type(name);
    const char *object = map_bridged_value_class(name);
    if (sv_eq_cstr(name, "SubSequence")) {
        StrView base = get_named_type_leaf(t->as.named.base);
        if (sv_eq_cstr(base, "Data") || sv_eq_cstr(base, "String")) object = map_bridged_value_class(base);
    }
    const char *alias = mapped_typedef(t, name);
    HeaderCollection c = t ? header_collection(t, name) : (HeaderCollection){0};
    *mem = MEM_SCALAR;
    EmitDeclInfo *local = header_local_decl(ctx, t);
    if (local) {
        if (!local->emit || t->as.named.generic_arg_count) return false;
        if (local->kind == ROLE_ENUM) {
            if (optional || generic) return false;
            if (out && ctx->owner && ctx->owner->kind != ROLE_EXTENSION) local->enum_referenced = true;
            type_text(out, "enum ");
            type_name(out, local->objc_name);
            suffix = "";
        } else if (local->kind == ROLE_CLASS) {
            *mem = MEM_STRONG;
            type_name(out, local->objc_name);
            type_text(out, " *");
        } else if (local->kind == ROLE_PROTOCOL) {
            *mem = MEM_STRONG;
            if (!bridge_composition(walk, out, t, false)) return false;
        } else return false;
    } else if (is_void_type(t)) {
        if (generic || optional || use == H_PARAMETER) return false;
        type_text(out, "void");
        suffix = "";
    } else if (t->kind == TYPE_FUNC) {
        *mem = h.c_function ? MEM_SCALAR : MEM_COPY;
        return bridge_block(walk, out, &h, use, suffix, declarator);
    } else if (t->kind == TYPE_METATYPE) {
        if (!bridge_metatype(walk, out, t)) return false;
    } else if (sv_eq_cstr(name, "AnyClass") || sv_eq_cstr(name, "Selector")) {
        if (generic && sv_eq_cstr(name, "Selector")) return false;
        type_text(out, sv_eq_cstr(name, "Selector") ? "SEL" : "Class");
    } else if (alias) {
        if (sv_starts_with_cstr(name, "Dispatch")) *mem = MEM_STRONG;
        type_text(out, alias);
    } else if (scalar || is_known_c_struct_value(name)) {
        if (optional) return false;
        suffix = "";
        if (generic) {
            if (sv_eq_cstr(name, "ComparisonResult") || sv_eq_cstr(name, "NSComparisonResult") ||
                sv_eq_cstr(name, "ObjCBool") || sv_eq_cstr(name, "UIRectEdge")) return false;
            if (sv_eq_cstr(name, "Decimal")) type_text(out, "NSDecimalNumber *");
            else if (scalar || sv_eq_cstr(name, "NSInteger") || sv_eq_cstr(name, "NSUInteger") ||
                     sv_eq_cstr(name, "NSTimeInterval")) type_text(out, "NSNumber *");
            else type_text(out, "NSValue *");
        } else if (scalar) type_text(out, scalar);
        else type_name(out, name);
    } else if (sv_eq_cstr(name, "UnsafePointer") || sv_eq_cstr(name, "UnsafeMutablePointer") ||
               sv_eq_cstr(name, "AutoreleasingUnsafeMutablePointer") ||
               sv_eq_cstr(name, "UnsafeRawPointer") || sv_eq_cstr(name, "UnsafeMutableRawPointer") ||
               sv_eq_cstr(name, "OpaquePointer")) {
        if (generic) return false;
        if (t->as.named.generic_arg_count) {
            if (t->as.named.generic_arg_count != 1 || !t->as.named.generic_args ||
                !nested_type(walk, out, t->as.named.generic_args[0], H_POINTEE)) return false;
        } else type_text(out, "void");
        bool constant = sv_eq_cstr(name, "UnsafePointer") || sv_eq_cstr(name, "UnsafeRawPointer");
        type_text(out, constant ? " const *" : " *");
    } else if (c.name) {
        if (use == H_POINTEE || !bridge_collection(walk, out, &c)) return false;
        *mem = MEM_COPY;
    } else if (t->kind == TYPE_SELF) {
        *mem = MEM_STRONG;
        if (use == H_RESULT) type_text(out, "instancetype");
        else if (ctx->owner && ctx->owner->kind != ROLE_PROTOCOL) {
            type_name(out, ctx->owner->objc_name);
            type_text(out, " *");
        } else type_text(out, "id");
    } else {
        if (use == H_POINTEE && object) return false;
        if (!bridge_object(walk, out, t, name, object, mem)) return false;
    }
    type_text(out, suffix);
    if (declarator.len) {
        type_text(out, " ");
        type_name(out, declarator);
    }
    return true;
}

static bool bridge_type(HeaderWalk *walk, StrBuf *out, const AstType *t, Nullability nulls,
                        HeaderUse use, StrView declarator, ObjcMemAttr *mem) {
    if (!walk->budget || walk->ctx->type_depth >= 64) return false;
    walk->budget--;
    walk->ctx->type_depth++;
    const HeaderBinding *save = walk->scope;
    HeaderType h = resolve_header_type(walk->ctx, t, nulls, &walk->scope);
    const EmitDeclInfo *alias = h.type && h.type->kind == TYPE_NAMED && h.type->as.named.generic_arg_count
        ? header_local_decl(walk->ctx, h.type) : NULL;
    bool ok;
    if (alias && alias->kind == ROLE_ALIAS) {
        HeaderBinding binding = {&alias->decl->as.alias_decl.generics,
                                 h.type->as.named.generic_args, walk->scope};
        walk->scope = &binding;
        if (h.escaping && use == H_PARAMETER) use = H_VALUE;
        ok = !h.invalid && binding.actuals && binding.formals->param_count == h.type->as.named.generic_arg_count &&
             bridge_type(walk, out, alias->decl->as.alias_decl.aliased_type, h.nulls, use, declarator, mem);
    } else ok = bridge_resolved(walk, out, h, use, declarator, mem);
    walk->scope = save;
    walk->ctx->type_depth--;
    return ok;
}

static bool header_type_supported(EmitCtx *ctx, const AstType *type) {
    HeaderWalk walk = {.ctx = ctx, .budget = 65536};
    ObjcMemAttr mem;
    return bridge_type(&walk, NULL, type, NONNULL, H_VALUE, sv_empty(), &mem);
}

static ObjcMemAttr emit_header_type(EmitCtx *ctx, StrBuf *out, const AstType *t,
                                    Nullability nulls, HeaderUse use, StrView name) {
    HeaderWalk walk = {.ctx = ctx, .budget = 65536};
    ObjcMemAttr mem = MEM_STRONG;
    size_t start = out->len;
    if (!bridge_type(&walk, out, t, nulls, use, name, &mem) && !out->oom) {
        out->len = start;
        sb_append(out, "id _Nullable");
        if (name.len) {
            sb_append_ch(out, ' ');
            sb_append_sv(out, name);
        }
        return MEM_STRONG;
    }
    return mem;
}

static ObjcMemAttr emit_type(EmitCtx *ctx, StrBuf *out, const AstType *t,
                             Nullability nulls, bool result, StrView declarator) {
    return emit_header_type(ctx, out, t, nulls, result ? H_RESULT : H_VALUE, declarator);
}

static void emit_parameter_type(EmitCtx *ctx, StrBuf *out, const AstType *t) {
    emit_header_type(ctx, out, t, NONNULL, H_PARAMETER, sv_empty());
}

/* ---- Method family / selector helpers ---- */

static bool needs_method_family_none(StrView name) {
    return name.len >= 4 && !memcmp(name.ptr, "init", 4) &&
           (name.len == 4 || !islower((unsigned char)name.ptr[4]));
}

static StrView identifier(StrView s) {
    if (s.len >= 2 && s.ptr[0] == '`' && s.ptr[s.len - 1] == '`')
        return sv_make(s.ptr + 1, s.len - 2);
    return s;
}

static StrView param_label(const AstParam *p) {
    return identifier(p->label.len ? p->label : p->name.name);
}

static bool is_property(const AstDecl *m) {
    return m->kind == DECL_VAR || m->kind == DECL_LET;
}

/* A witness can be inherited through another protocol. Compare argument
 * types as well as labels to distinguish overloads with renamed selectors. */
static bool matching_parameter(const EmitCtx *ctx, const AstType *a, const AstType *b,
                                const HeaderBinding *left, const HeaderBinding *right,
                                unsigned depth) {
    if (a == b && left == right) return true;
    if (!a || !b || depth == 64) return false;
    Nullability na = NONNULL, nb = NONNULL;
    MemberBindings lhs = {.scope = left}, rhs = {.scope = right};
    a = member_type(ctx, a, &na, &lhs);
    b = member_type(ctx, b, &nb, &rhs);
    if (!a || !b || a->kind != b->kind || (na == NONNULL) != (nb == NONNULL)) return false;
    switch (a->kind) {
        case TYPE_NAMED:
            if (!sv_eq(get_named_type_leaf(a), get_named_type_leaf(b)) ||
                a->as.named.generic_arg_count != b->as.named.generic_arg_count) return false;
            for (uint32_t i = 0; i < a->as.named.generic_arg_count; ++i)
                if (!matching_parameter(ctx, a->as.named.generic_args[i], b->as.named.generic_args[i],
                                        lhs.scope, rhs.scope, depth + 1)) return false;
            return true;
        case TYPE_ARRAY:
            return matching_parameter(ctx, a->as.unary.inner, b->as.unary.inner, lhs.scope, rhs.scope, depth + 1);
        case TYPE_DICT:
            return matching_parameter(ctx, a->as.dict.key, b->as.dict.key, lhs.scope, rhs.scope, depth + 1) &&
                   matching_parameter(ctx, a->as.dict.value, b->as.dict.value, lhs.scope, rhs.scope, depth + 1);
        case TYPE_FUNC: {
            if (a->as.func.param_count != b->as.func.param_count) return false;
            for (uint32_t i = 0; i < a->as.func.param_count; ++i)
                if (!matching_parameter(ctx, a->as.func.params[i], b->as.func.params[i],
                                        lhs.scope, rhs.scope, depth + 1)) return false;
            return matching_parameter(ctx, a->as.func.ret_type, b->as.func.ret_type,
                                      lhs.scope, rhs.scope, depth + 1);
        }
        default:
            return true;
    }
}

static bool same_member(const EmitCtx *ctx, const AstDecl *m, const AstDecl *other) {
    if (!other || has_nonobjc_attr(&other->attrs)) return false;
    const uint64_t class_mask = MOD_CLASS | MOD_STATIC;
    if (!!(m->mods & class_mask) != !!(other->mods & class_mask)) return false;
    if (is_property(m)) {
        if (!is_property(other) || !m->as.var_decl.binding_count || !other->as.var_decl.binding_count)
            return false;
        const AstPattern *a = m->as.var_decl.bindings[0].pattern;
        const AstPattern *b = other->as.var_decl.bindings[0].pattern;
        return a && b && a->kind == PAT_IDENT && b->kind == PAT_IDENT &&
               sv_eq(a->as.ident.name, b->as.ident.name);
    }
    if (m->kind != other->kind || ((m->mods ^ other->mods) & MOD_ASYNC) ||
        !sv_eq(m->as.func_decl.name.name, other->as.func_decl.name.name) ||
        m->as.func_decl.param_count != other->as.func_decl.param_count) return false;
    for (uint32_t i = 0; i < m->as.func_decl.param_count; i++) {
        const AstParam *a = &m->as.func_decl.params[i], *b = &other->as.func_decl.params[i];
        if (!sv_eq(param_label(a), param_label(b)) || !matching_parameter(ctx, a->type, b->type, NULL, NULL, 0))
            return false;
    }
    return true;
}

static const AstDecl *member_in(const EmitCtx *ctx, const EmitDeclInfo *owner, const AstDecl *m) {
    const AstDecl *d = owner->decl;
    for (uint32_t i = 0; i < d->as.type_decl.member_count; i++) {
        const AstDecl *other = d->as.type_decl.members[i];
        if (same_member(ctx, m, other)) return other;
    }
    return NULL;
}

static const AstDecl *protocol_requirement(const EmitCtx *ctx, const EmitDeclInfo *owner,
                                           const AstDecl *m) {
    /* Search direct requirements first, visiting shared ancestors once. */
    const EmitDeclInfo *small[16], **queue = small;
    size_t count = 0, next = 0, cap = sizeof(small) / sizeof(*small);
    const AstDecl *found = NULL;
    while (owner) {
        const AstDecl *d = owner->decl;
        for (uint32_t i = 0; i < d->as.type_decl.inherit_count; i++) {
            StrView name = inherited_name(ctx, d->as.type_decl.inherits[i]);
            const EmitDeclInfo *base = find_local_decl(ctx, name);
            if (!base || base->kind != ROLE_PROTOCOL) continue;
            size_t k = 0;
            while (k < count && queue[k] != base) ++k;
            if (k < count) continue;
            found = member_in(ctx, base, m);
            if (found) goto done;
            if (!base->decl->as.type_decl.inherit_count) continue;
            if (count == cap) {
                const EmitDeclInfo **p = malloc(2 * cap * sizeof(*p));
                if (!p) goto done;
                memcpy(p, queue, count * sizeof(*p));
                if (queue != small) free(queue);
                queue = p;
                cap *= 2;
            }
            queue[count++] = base;
        }
        owner = next < count ? queue[next++] : NULL;
    }
done:
    if (queue != small) free(queue);
    return found;
}

typedef struct MemberSelectors {
    StrView name, getter, setter;
} MemberSelectors;

static void collect_selectors(MemberSelectors *s, const AstDecl *m, const AstPatternBinding *binding) {
    if (!m) return;
    if (!s->name.len) s->name = attr_trimmed_arg(find_attr(&m->attrs, "objc"));
    if (!binding && is_property(m) && m->as.var_decl.binding_count)
        binding = &m->as.var_decl.bindings[0];
    if (!binding) return;
    for (uint32_t i = 0; i < binding->accessor_count; ++i) {
        const AstAccessor *a = &binding->accessors[i];
        StrView sel = attr_trimmed_arg(find_attr(&a->attrs, "objc"));
        if (!s->getter.len && sv_eq_cstr(a->kind, "get")) s->getter = sel;
        if (!s->setter.len && sv_eq_cstr(a->kind, "set")) s->setter = sel;
    }
}

/* A property name and its individual accessors can be renamed independently. */
static MemberSelectors member_selectors(const EmitCtx *ctx, const AstDecl *m,
                                        const AstPatternBinding *binding) {
    MemberSelectors s = {0};
    collect_selectors(&s, m, binding);
    for (const EmitDeclInfo *p = ctx->owner; p; p = p->parent) {
        if (p != ctx->owner) collect_selectors(&s, member_in(ctx, p, m), NULL);
        if (!binding && s.name.len) break;
        collect_selectors(&s, protocol_requirement(ctx, p, m), NULL);
        if (!(m->mods & MOD_OVERRIDE)) break;
    }
    return s;
}

static bool preposition(StrView s, bool first) {
    static const char *const words[] = {
        "from", "to", "with", "at", "in", "on", "of", "for", "by", "as", "into",
        "before", "after", "using", "via", "along", "alongside", "since", "matching", "inside",
        "until", "within", "above"
    };
    for (size_t i = 0; i < sizeof(words) / sizeof(words[0]); i++) {
        size_t n = strlen(words[i]);
        if (n > s.len) continue;
        const char *p = s.ptr + (first ? 0 : s.len - n);
        if (s.len > n && !isupper((unsigned char)(first ? p[n] : p[0]))) continue;
        if (tolower((unsigned char)p[0]) == words[i][0] && !memcmp(p + 1, words[i] + 1, n - 1))
            return true;
    }
    return false;
}

static StrView selector_piece(StrView *rest) {
    const char *colon = memchr(rest->ptr, ':', rest->len);
    uint32_t n = colon ? (uint32_t)(colon - rest->ptr) : rest->len;
    StrView part = sv_make(rest->ptr, n);
    uint32_t consumed = n + (colon != NULL);
    rest->ptr += consumed;
    rest->len -= consumed;
    while (part.len && isspace((unsigned char)*part.ptr)) { part.ptr++; part.len--; }
    while (part.len && isspace((unsigned char)part.ptr[part.len - 1])) part.len--;
    return identifier(part);
}

static void emit_param_name(StrBuf *out, StrView name, uint32_t i) {
    static const char *const reserved[] = {
        "class", "new", "default", "switch", "case", "typeof",
        "enum", "struct", "union", "int", "double", "float", "long", "short", "bool",
        "unsigned", "signed", "static", "register", "void", "const", "delete", "operator",
        "template", "typename", "this", "protocol", "in", "out", "inout", "restrict",
        "char", "auto", "return", "if", "else", "while", "for", "do", "break", "continue",
        "extern", "volatile", "inline", "goto", "sizeof", "typedef", "true", "false"
    };
    name = identifier(name);
    if (!name.len) {
        sb_append(out, "arg");
        sb_append_u64(out, i);
        return;
    }
    sb_append_sv(out, name);
    for (size_t j = 0; j < sizeof(reserved) / sizeof(reserved[0]); j++) {
        if (sv_eq_cstr(name, reserved[j])) {
            sb_append_ch(out, '_');
            break;
        }
    }
}

static bool emit_completion(EmitCtx *ctx, StrBuf *out, const AstType *result, bool throwing,
                            const HeaderBinding *scope) {
    type_text(out, ":(void (^ _Nonnull)(");
    bool tuple = result && result->kind == TYPE_TUPLE;
    uint32_t count = tuple ? result->as.tuple.elem_count : (uint32_t)!is_void_type(result);
    HeaderWalk walk = {.ctx = ctx, .budget = 65536, .scope = scope};
    for (uint32_t i = 0; i < count; ++i) {
        if (i) type_text(out, ", ");
        const AstType *value = tuple ? result->as.tuple.elems[i].type : result;
        ObjcMemAttr mem;
        if (!bridge_type(&walk, out, value, throwing ? NULLABLE_OBJECT : NONNULL,
                         H_VALUE, sv_empty(), &mem)) return false;
    }
    if (throwing) {
        if (count) type_text(out, ", ");
        type_text(out, "NSError * _Nullable");
    } else if (!count) type_text(out, "void");
    type_text(out, "))completionHandler");
    return true;
}

/* A renamed selector can put the error before any argument. Otherwise the
 * error precedes the final sequence of block arguments, including aliases. */
static uint32_t error_index(const EmitCtx *ctx, StrView selector,
                            const AstParam *params, uint32_t count) {
    for (uint32_t i = 0; selector.len && i <= count; ++i) {
        StrView piece = selector_piece(&selector);
        if (sv_eq_cstr(piece, "error") ||
            (!i && piece.len >= 5 && !memcmp(piece.ptr + piece.len - 5, "Error", 5))) return i;
    }
    while (count) {
        Nullability nulls = NONNULL;
        MemberBindings bindings = {0};
        const AstType *type = member_type(ctx, params[count - 1].type, &nulls, &bindings);
        if (!type || type->kind != TYPE_FUNC) break;
        --count;
    }
    return count;
}

/* Void aliases are valid results but cannot form a property or parameter. */
static bool header_value_supported(EmitCtx *ctx, const AstType *type) {
    Nullability nulls = NONNULL;
    MemberBindings bindings = {0};
    return !is_void_type(member_type(ctx, type, &nulls, &bindings)) && header_type_supported(ctx, type);
}

static void emit_method_from_decl(EmitCtx *ctx, StrBuf *out, const AstDecl *m,
                                  bool in_protocol) {
    if (!m || has_nonobjc_attr(&m->attrs) || is_private_or_fileprivate(m->mods)) return;
    bool init = m->kind == DECL_INIT;
    bool class_method = !init && (m->mods & (MOD_STATIC | MOD_CLASS));
    bool async = (m->mods & MOD_ASYNC) != 0;
    bool throwing = (m->mods & (MOD_THROWS | MOD_RETHROWS)) != 0;
    const AstType *result = m->as.func_decl.ret_type;
    Nullability nulls = NONNULL;
    MemberBindings bindings = {0};
    const AstType *value = member_type(ctx, result, &nulls, &bindings);
    if (result && !value) return;
    bool returns_void = is_void_type(value);
    bool tuple = !returns_void && value->kind == TYPE_TUPLE;
    bool self = value && value->kind == TYPE_SELF;
    if ((async && (init || self)) || (tuple && (!async || nulls != NONNULL)) ||
        (init && throwing && m->as.func_decl.failable.len)) return;
    const AstType *completion = tuple || returns_void ? value : result;
    const HeaderBinding *scope = tuple ? bindings.scope : NULL;
    if (async) {
        if (!emit_completion(ctx, NULL, completion, throwing, scope)) return;
    } else if (result && !header_type_supported(ctx, result)) return;
    if (!async && throwing && !init && !returns_void) {
        /* A synchronous throw reserves nil for the error path. */
        StrView name = get_named_type_leaf(value);
        if (nulls != NONNULL || map_scalar_type(name) || is_known_c_struct_value(name) ||
            is_local_objc_enum(ctx, name) || sv_eq_cstr(name, "Selector") ||
            sv_eq_cstr(name, "UnsafePointer") || sv_eq_cstr(name, "UnsafeMutablePointer") ||
            sv_eq_cstr(name, "UnsafeRawPointer") || sv_eq_cstr(name, "UnsafeMutableRawPointer") ||
            sv_eq_cstr(name, "AutoreleasingUnsafeMutablePointer") || sv_eq_cstr(name, "OpaquePointer"))
            return;
    }
    const AstParam *params = m->as.func_decl.params;
    uint32_t count = m->as.func_decl.param_count;
    /* A single named Void initializer argument contributes a selector word
     * but no parameter. A throwing initializer still takes its error out. */
    bool void_init = false;
    for (uint32_t i = 0; i < count; ++i) {
        if (params[i].is_variadic || !header_type_supported(ctx, params[i].type)) return;
        MemberBindings args = {0};
        Nullability arg_nulls = NONNULL;
        const AstType *param = member_type(ctx, params[i].type, &arg_nulls, &args);
        if (!param) return;
        if (is_void_type(param)) {
            StrView label = param_label(&params[i]);
            if (!init || count != 1 || arg_nulls != NONNULL || !label.len || sv_eq_cstr(label, "_"))
                return;
            void_init = true;
        }
    }
    StrView base = init ? sv_from_cstr("init") : identifier(m->as.func_decl.name.name);
    StrView sel = member_selectors(ctx, m, NULL).name;
    StrView family = sel.len ? sel : base;
    sb_append(out, class_method ? "+ (" : "- (");
    if (async) sb_append(out, "void");
    else if (init || self) {
        if (init) {
            StrView fail = m->as.func_decl.failable;
            if (fail.len) nulls = sv_eq_cstr(fail, "!") ? UNSPECIFIED : NULLABLE;
        }
        sb_append(out, nulls == UNSPECIFIED ? "null_unspecified instancetype" :
                       (throwing || nulls == NULLABLE) ? "nullable instancetype" : "nonnull instancetype");
    } else if (throwing && returns_void) sb_append(out, "BOOL");
    else if (find_attr(&m->attrs, "IBAction") && returns_void) sb_append(out, "IBAction");
    else emit_type(ctx, out, result, throwing ? NULLABLE_OBJECT : NONNULL, true, sv_empty());
    sb_append_ch(out, ')');

    uint32_t extra = throwing && !async && !void_init ? error_index(ctx, sel, params, count) : count;
    uint32_t slots = count + (async || (throwing && !void_init));
    if (!slots) sb_append_sv(out, sel.len ? sel : base);
    for (uint32_t i = 0, j = 0; i < slots; i++) {
        if (i) sb_append_ch(out, ' ');
        const AstParam *param = i == extra ? NULL : &params[j++];
        if (sel.len) {
            StrView piece = selector_piece(&sel);
            if (!i) family = piece;
            sb_append_sv(out, piece);
        } else if (!param) {
            if (!i) sb_append_sv(out, base);
            if (async) sb_append(out, i ? "completionHandler" : "WithCompletionHandler");
            else sb_append(out, i ? "error" : "AndReturnError");
        } else {
            StrView label = param_label(param);
            if (!i) sb_append_sv(out, base);
            if (label.len && !sv_eq_cstr(label, "_")) {
                if (i) sb_append_sv(out, label);
                else {
                    if (!preposition(base, false) && !preposition(label, true)) sb_append(out, "With");
                    sb_append_cap_sv(out, label);
                }
            }
        }
        if (param && !void_init) {
            sb_append(out, ":(");
            emit_parameter_type(ctx, out, param->type);
            sb_append_ch(out, ')');
            emit_param_name(out, param->name.name, i);
        } else if (async) {
            if (!emit_completion(ctx, out, completion, throwing, scope)) out->oom = true;
        } else if (throwing) sb_append(out, ":(NSError * _Nullable * _Nullable)error");
    }
    if (init && ctx->unavailable_initializer) sb_append(out, " SWIFT_UNAVAILABLE");
    else if (init && !in_protocol && ctx->owner->kind == ROLE_CLASS && !(m->mods & MOD_CONVENIENCE))
        sb_append(out, " OBJC_DESIGNATED_INITIALIZER");
    else if (!init && needs_method_family_none(family)) sb_append(out, " SWIFT_METHOD_FAMILY(none)");
    if (!init && !async && !returns_void && (in_protocol || (m->mods & (MOD_PUBLIC | MOD_OPEN)) ||
        ctx->opts->strict_objc_members || ctx->opts->public_only) && !find_attr(&m->attrs, "discardableResult"))
        sb_append(out, " SWIFT_WARN_UNUSED_RESULT");
    emit_header_availability(out, m);
    sb_append(out, ";\n");
}

static bool binding_is_readonly(const EmitCtx *ctx, const AstDecl *d, const AstPatternBinding *b) {
    if (d->kind == DECL_LET || (d->mods & (MOD_PRIVATE_SET | MOD_FILEPRIV_SET))) return true;
    bool external = ctx->opts->public_only || ctx->owner->kind == ROLE_PROTOCOL ||
                    (d->mods & (MOD_PUBLIC | MOD_OPEN));
    if (external && (d->mods & (MOD_INTERNAL_SET | MOD_PACKAGE_SET))) return true;
    if (!b->has_accessor_block) return false;
    for (uint32_t i = 0; i < b->accessor_count; i++) {
        const AstAccessor *a = &b->accessors[i];
        if (sv_eq_cstr(a->kind, "willSet") || sv_eq_cstr(a->kind, "didSet")) return false;
        if (sv_eq_cstr(a->kind, "set") || sv_eq_cstr(a->kind, "_modify"))
            return is_private_or_fileprivate(a->mods) || has_nonobjc_attr(&a->attrs) ||
                   (external && (a->mods & (MOD_INTERNAL | MOD_PACKAGE)));
    }
    return true;
}

static bool binding_has_hidden_getter(const AstPatternBinding *b) {
    for (uint32_t i = 0; i < b->accessor_count; ++i) {
        const AstAccessor *a = &b->accessors[i];
        if (sv_eq_cstr(a->kind, "get"))
            return has_nonobjc_attr(&a->attrs) || is_private_or_fileprivate(a->mods) ||
                   a->is_async || a->is_throws;
    }
    return false;
}

static void emit_outlet(const EmitCtx *ctx, StrBuf *out, const AstType *t, StrView explicit_class) {
    Nullability nulls = NONNULL;
    MemberBindings bindings = {0};
    t = member_type(ctx, t, &nulls, &bindings);
    const AstType *element = NULL;
    if (t && t->kind == TYPE_ARRAY) element = t->as.unary.inner;
    else if (t && t->kind == TYPE_NAMED && t->as.named.generic_arg_count == 1 &&
             sv_eq_cstr(get_named_type_leaf(t), "Array")) element = t->as.named.generic_args[0];
    StrView name = explicit_class;
    if (element) {
        MemberBindings args = {.scope = bindings.scope};
        nulls = NONNULL;
        name = get_named_type_leaf(member_type(ctx, element, &nulls, &args));
    }
    if (!name.len) {
        sb_append(out, "IBOutlet ");
        return;
    }
    sb_append(out, "IBOutletCollection(");
    sb_append_sv(out, objc_spelling(ctx, name));
    sb_append(out, ") ");
}

static bool default_property_setter(StrView setter, StrView name) {
    if (setter.len && setter.ptr[setter.len - 1] == ':') --setter.len;
    return name.len && setter.len > 3 && setter.len - 3 == name.len &&
           !memcmp(setter.ptr, "set", 3) && setter.ptr[3] == toupper((unsigned char)name.ptr[0]) &&
           !memcmp(setter.ptr + 4, name.ptr + 1, name.len - 1);
}

static void emit_setter_name(StrBuf *out, StrView selector, StrView property) {
    if (selector.len) {
        sb_append_sv(out, selector);
        if (selector.ptr[selector.len - 1] == ':') return;
    } else {
        sb_append(out, "set");
        sb_append_cap_sv(out, property);
    }
    sb_append_ch(out, ':');
}

static void emit_class_accessors(EmitCtx *ctx, StrBuf *out, const AstType *type,
                                 MemberSelectors selectors, StrView name, bool readonly) {
    sb_append(out, "+ (");
    emit_type(ctx, out, type, NONNULL, true, sv_empty());
    sb_append_ch(out, ')');
    sb_append_sv(out, selectors.getter.len ? selectors.getter : name);
    sb_append(out, " SWIFT_WARN_UNUSED_RESULT");
    sb_append(out, ";\n");
    if (!readonly) {
        sb_append(out, "+ (void)");
        emit_setter_name(out, selectors.setter, name);
        sb_append_ch(out, '(');
        emit_type(ctx, out, type, NONNULL, false, sv_empty());
        sb_append(out, ")newValue");
        sb_append(out, ";\n");
    }
}

static void emit_property_from_decl(EmitCtx *ctx, StrBuf *out, const AstDecl *m) {
    if (!m || has_nonobjc_attr(&m->attrs) || is_private_or_fileprivate(m->mods)) return;
    bool is_class = (m->mods & (MOD_STATIC | MOD_CLASS)) != 0;
    bool is_weak = (m->mods & MOD_WEAK) != 0;
    bool is_unowned = (m->mods & (MOD_UNOWNED | MOD_UNOWNED_SAFE | MOD_UNOWNED_UNSAFE)) != 0;
    bool is_iboutlet = find_attr(&m->attrs, "IBOutlet") != NULL;
    bool is_copy = find_attr(&m->attrs, "NSCopying") != NULL;
    const AstAttr *collection = find_attr(&m->attrs, "IBOutletCollection");

    for (uint32_t bi = 0; bi < m->as.var_decl.binding_count; bi++) {
        const AstPatternBinding *b = &m->as.var_decl.bindings[bi];
        if (!b->pattern || b->pattern->kind != PAT_IDENT) continue;
        if (binding_has_hidden_getter(b)) continue;
        MemberSelectors selectors = member_selectors(ctx, m, b);
        StrView pname = selectors.name.len ? selectors.name : identifier(b->pattern->as.ident.name);
        if (!pname.len) continue;

        const AstType *ty = b->type;
        AstType synth = {.kind = TYPE_NAMED};
        if (!ty) {
            if (!b->init) continue;
            const AstExpr *value = b->init;
            if (value->kind == EXPR_PREFIX && sv_eq_cstr(value->as.op_expr.op, "-"))
                value = value->as.op_expr.rhs;
            if (!value) continue;
            bool constructor = value->kind == EXPR_CALL;
            if (constructor) value = value->as.call.callee;
            if (value && value->kind == EXPR_SPECIALIZE) value = value->as.specialize.base;
            if (!value) continue;
            switch (value->kind) {
                case EXPR_ARRAY:  synth.kind = TYPE_ARRAY; break;
                case EXPR_DICT:   synth.kind = TYPE_DICT; break;
                case EXPR_TYPE:   ty = value->as.type_expr.type; break;
                case EXPR_IDENT:
                    if (!constructor || !value->as.ident.name.len ||
                        !isupper((unsigned char)value->as.ident.name.ptr[0])) continue;
                    synth.as.named.name = value->as.ident;
                    break;
                case EXPR_STRING_INTERP: synth.as.named.name.name = sv_from_cstr("String"); break;
                case EXPR_INT:    synth.as.named.name.name = sv_from_cstr("Int"); break;
                case EXPR_FLOAT:  synth.as.named.name.name = sv_from_cstr("Double"); break;
                case EXPR_BOOL:   synth.as.named.name.name = sv_from_cstr("Bool"); break;
                case EXPR_STRING: synth.as.named.name.name = sv_from_cstr("String"); break;
                default: continue;
            }
            if (!ty) ty = &synth;
        }

        if (!header_value_supported(ctx, ty)) continue;
        StrBuf tbuf;
        if (!sb_init(&tbuf, 64)) {
            out->oom = true;
            return;
        }
        ObjcMemAttr mem = emit_type(ctx, &tbuf, ty, is_weak ? NULLABLE_OBJECT : NONNULL, false, pname);
        if (tbuf.oom) {
            sb_free(&tbuf);
            out->oom = true;
            return;
        }
        bool readonly = binding_is_readonly(ctx, m, b);
        if (is_class) sb_append(out, "SWIFT_CLASS_PROPERTY(");
        sb_append(out, "@property (nonatomic");
        if (is_class) sb_append(out, ", class");
        if (readonly) sb_append(out, ", readonly");
        if (mem != MEM_SCALAR) {
            if (is_weak) sb_append(out, ", weak");
            else if (is_unowned) sb_append(out, ", unsafe_unretained");
            else if (is_copy || mem == MEM_COPY) sb_append(out, ", copy");
            else sb_append(out, ", strong");
        }
        if (selectors.getter.len) {
            sb_append(out, ", getter=");
            sb_append_sv(out, selectors.getter);
        }
        if (!readonly && selectors.setter.len &&
            ((!ctx->opts->strict_objc_members && !ctx->opts->public_only) ||
             !default_property_setter(selectors.setter, pname))) {
            sb_append(out, ", setter=");
            emit_setter_name(out, selectors.setter, pname);
        }
        sb_append(out, ") ");
        if (is_iboutlet || collection) emit_outlet(ctx, out, ty, attr_trimmed_arg(collection));
        sb_append_n(out, tbuf.data, tbuf.len);
        emit_header_availability(out, m);
        sb_append(out, is_class ? ";)\n" : ";\n");
        sb_free(&tbuf);
        if (is_class) emit_class_accessors(ctx, out, ty, selectors, pname, readonly);
    }
}

static void emit_mangled_swift_name(StrBuf *out, const char *mod, StrView name, char kind_ch) {
    size_t mlen = strlen(mod);
    sb_append(out, "_Tt");
    sb_append_ch(out, kind_ch);
    sb_append_u64(out, (uint64_t)mlen);
    sb_append_n(out, mod, mlen);
    sb_append_u64(out, (uint64_t)name.len);
    sb_append_sv(out, name);
    if (kind_ch == 'P') sb_append_ch(out, '_');
}

static bool exported_member(const EmitDeclInfo *owner, const AstDecl *m) {
    if (owner->kind == ROLE_PROTOCOL || (m->mods & (MOD_PUBLIC | MOD_OPEN))) return true;
    if (m->mods & (MOD_PRIVATE | MOD_FILEPRIVATE | MOD_PACKAGE | MOD_INTERNAL)) return false;
    return owner->kind == ROLE_EXTENSION && (owner->decl->mods & (MOD_PUBLIC | MOD_OPEN));
}

static bool member_should_emit(EmitCtx *ctx, const EmitDeclInfo *owner, const AstDecl *m) {
    if (!m || has_nonobjc_attr(&m->attrs) || is_private_or_fileprivate(m->mods)) return false;
    if (m->kind != DECL_VAR && m->kind != DECL_LET && m->kind != DECL_FUNC && m->kind != DECL_INIT)
        return false;
    if (ctx->opts->public_only && !exported_member(owner, m)) return false;
    if (!is_property(m) && m->as.func_decl.generics.param_count) return false;
    if (!ctx->opts->strict_objc_members && !ctx->opts->public_only) return true;
    if (owner->kind == ROLE_PROTOCOL || owner->objc_members || has_objc_attr(&m->attrs) ||
        find_attr(&m->attrs, "IBOutlet") || find_attr(&m->attrs, "IBAction") ||
        find_attr(&m->attrs, "NSManaged") || find_attr(&m->attrs, "IBInspectable") ||
        protocol_requirement(ctx, owner, m)) return true;
    if (m->mods & MOD_OVERRIDE) return true;
    return m->kind == DECL_INIT && (m->mods & MOD_REQUIRED);
}

/* Keep sign and magnitude separate. Both the full unsigned range and the
 * magnitude of the most negative signed value must fit before formatting. */
static bool enum_literal(const AstExpr *expr, uint64_t *magnitude, bool *negative) {
    bool minus = expr->kind == EXPR_PREFIX && sv_eq_cstr(expr->as.op_expr.op, "-");
    if (minus) expr = expr->as.op_expr.rhs;
    if (!expr || expr->kind != EXPR_INT) return false;

    StrView s = expr->as.lit;
    unsigned radix = 10;
    if (sv_starts_with_cstr(s, "0x")) radix = 16;
    else if (sv_starts_with_cstr(s, "0o")) radix = 8;
    else if (sv_starts_with_cstr(s, "0b")) radix = 2;

    uint64_t n = 0;
    bool seen = false;
    for (uint32_t i = radix == 10 ? 0 : 2; i < s.len; i++) {
        unsigned char c = (unsigned char)s.ptr[i];
        if (c == '_') continue;
        unsigned digit;
        if (c >= '0' && c <= '9') digit = c - '0';
        else if (c >= 'a' && c <= 'f') digit = c - 'a' + 10;
        else if (c >= 'A' && c <= 'F') digit = c - 'A' + 10;
        else return false;
        if (digit >= radix || n > (UINT64_MAX - digit) / radix) return false;
        n = n * radix + digit;
        seen = true;
    }
    if (!seen || (minus && n > (UINT64_C(1) << 63))) return false;
    *magnitude = n;
    *negative = minus && n != 0;
    return true;
}

static const char *enum_backing(const EmitCtx *ctx, const AstDecl *d) {
    for (uint32_t i = 0; i < d->as.type_decl.inherit_count; i++) {
        StrView name = inherited_name(ctx, d->as.type_decl.inherits[i]);
        const char *raw = map_integer_type(name);
        if (raw) return raw;
    }
    return (ctx->opts->strict_objc_members || ctx->opts->public_only) ? NULL : "NSInteger";
}

static bool emit_enum_decl(EmitCtx *ctx, StrBuf *out, const EmitDeclInfo *info) {
    const AstDecl *d = info->decl;
    const char *raw_type = enum_backing(ctx, d);
    if (!raw_type) return false;
    bool is_unsigned = raw_type[0] == 'u' || !strcmp(raw_type, "NSUInteger");
    unsigned bits = strstr(raw_type, "8_t") ? 8 : strstr(raw_type, "16_t") ? 16 :
                    strstr(raw_type, "32_t") ? 32 : 64;
    uint64_t limit = UINT64_MAX >> (64 - bits + !is_unsigned);
    bool exported = ctx->opts->public_only || ctx->opts->strict_objc_members ||
                    (d->mods & (MOD_PUBLIC | MOD_OPEN));
    bool is_closed = find_attr(&d->attrs, "frozen") || (exported && !ctx->opts->library_evolution);

    bool named = !sv_eq(info->objc_name, info->swift_name);
    sb_append(out, named ? "typedef SWIFT_ENUM_NAMED(" : "typedef SWIFT_ENUM(");
    sb_append(out, raw_type);
    sb_append(out, ", ");
    sb_append_sv(out, info->objc_name);
    if (named) {
        sb_append(out, ", \"");
        sb_append_sv(out, info->swift_name);
        sb_append_ch(out, '"');
    }
    sb_append(out, is_closed ? ", closed) {\n" : ", open) {\n");

    uint64_t magnitude = 0;
    bool negative = false, exhausted = false;
    for (uint32_t i = 0; i < d->as.type_decl.member_count; i++) {
        const AstDecl *m = d->as.type_decl.members[i];
        if (!m || m->kind != DECL_ENUM_CASE) continue;
        StrView rename = attr_trimmed_arg(find_attr(&m->attrs, "objc"));
        for (uint32_t ei = 0; ei < m->as.enum_case.elem_count; ei++) {
            const AstEnumCaseElem *el = &m->as.enum_case.elems[ei];
            if (el->has_assoc_params) return false;
            if (el->raw_value) {
                if (!enum_literal(el->raw_value, &magnitude, &negative)) return false;
            } else if (exhausted) return false;
            if (negative ? (is_unsigned || magnitude > limit + 1) : magnitude > limit) return false;
            exhausted = !negative && magnitude == limit;
            sb_append(out, "  ");
            if (rename.len && m->as.enum_case.elem_count == 1) {
                sb_append_sv(out, rename);
                if (exported) {
                    sb_append(out, " SWIFT_COMPILE_NAME(\"");
                    sb_append_sv(out, identifier(el->name.name));
                    sb_append(out, "\")");
                }
            } else {
                sb_append_sv(out, info->objc_name);
                sb_append_cap_sv(out, identifier(el->name.name));
            }
            sb_append(out, " = ");
            if (negative) {
                if (magnitude == (UINT64_C(1) << 63))
                    sb_append(out, "(-9223372036854775807LL - 1)");
                else
                    sb_append_i64(out, -(int64_t)magnitude);
                if (--magnitude == 0) negative = false;
            } else {
                sb_append_u64(out, magnitude);
                if (magnitude > INT64_MAX) sb_append(out, "ULL");
                if (magnitude < UINT64_MAX) magnitude++;
            }
            sb_append(out, ",\n");
        }
    }
    sb_append(out, "};\n\n");
    return true;
}

static bool emit_enums(EmitCtx *ctx, StrBuf *out) {
    for (uint32_t i = 0; i < ctx->ndecls; ++i) {
        const EmitDeclInfo *info = &ctx->decls[i];
        if (info->emit && info->kind == ROLE_ENUM && !emit_enum_decl(ctx, out, info)) return false;
    }
    return true;
}

static void emit_nominal_prefix(EmitCtx *ctx, StrBuf *out, const EmitDeclInfo *info) {
    bool protocol = info->kind == ROLE_PROTOCOL;
    const AstAttr *oa = find_attr(&info->decl->attrs, "objc");
    sb_append(out, protocol ? "SWIFT_PROTOCOL" : "SWIFT_CLASS");
    if (oa && oa->has_args) {
        sb_append(out, "_NAMED(\"");
        sb_append_sv(out, info->swift_name);
    } else {
        sb_append(out, "(\"");
        emit_mangled_swift_name(out, ctx->mod_name, info->swift_name, protocol ? 'P' : 'C');
    }
    sb_append(out, "\")");
    emit_header_availability(out, info->decl);
    sb_append_ch(out, '\n');
    sb_append(out, protocol ? "@protocol " : "@interface ");
    sb_append_sv(out, info->objc_name);
}

static void emit_adopted_protocols(EmitCtx *ctx, StrBuf *out, const EmitDeclInfo *info) {
    const AstDecl *d = info->decl;
    bool first = true;
    for (uint32_t i = 0; i < d->as.type_decl.inherit_count; i++) {
        StrView name = inherited_name(ctx, d->as.type_decl.inherits[i]);
        if (!name.len || sv_eq(name, info->super_name) || sv_eq_cstr(name, "AnyObject") ||
            sv_eq_cstr(name, "Sendable") || !is_any_objc_protocol(ctx, name)) continue;
        StrView spelling = objc_spelling(ctx, name);
        if (info->kind == ROLE_PROTOCOL && sv_eq(spelling, info->objc_name)) continue;
        bool duplicate = false;
        for (uint32_t j = 0; j < i; j++) {
            StrView prior = inherited_name(ctx, d->as.type_decl.inherits[j]);
            if (prior.len && sv_eq(objc_spelling(ctx, prior), spelling) && is_any_objc_protocol(ctx, prior)) {
                duplicate = true;
                break;
            }
        }
        if (duplicate) continue;
        note_framework_for_name(ctx, name);
        sb_append(out, first ? " <" : ", ");
        sb_append_sv(out, spelling);
        first = false;
    }
    if (!first) sb_append_ch(out, '>');
    sb_append_ch(out, '\n');
}

/* Swift inherits designated initializers when a subclass only declares
 * convenience initializers. A new designated initializer instead hides
 * inherited entry points for which no override exists. */
static bool has_designated_initializer(const AstDecl *d) {
    for (uint32_t i = 0; i < d->as.type_decl.member_count; ++i) {
        const AstDecl *m = d->as.type_decl.members[i];
        if (m && m->kind == DECL_INIT && !(m->mods & MOD_CONVENIENCE)) return true;
    }
    return false;
}

static bool implements_initializer(EmitCtx *ctx, const EmitDeclInfo *info, const AstDecl *base,
                                   const char *label) {
    const AstDecl *d = info->decl;
    for (uint32_t i = 0; i < d->as.type_decl.member_count; ++i) {
        const AstDecl *m = d->as.type_decl.members[i];
        if (!m || m->kind != DECL_INIT || !member_should_emit(ctx, info, m)) continue;
        if (base) {
            if (same_member(ctx, m, base)) return true;
        } else if (!m->as.func_decl.param_count) {
            if (!label && !(m->mods & (MOD_THROWS | MOD_ASYNC))) return true;
        } else if (label && sv_eq_cstr(param_label(m->as.func_decl.params), label)) return true;
    }
    return false;
}

static void emit_hidden_new(StrBuf *out) {
    sb_append(out, "+ (nonnull instancetype)new SWIFT_UNAVAILABLE_MSG(\"-init is unavailable\");\n");
}

static void emit_implicit_inits(EmitCtx *ctx, StrBuf *out, const EmitDeclInfo *info) {
    const EmitDeclInfo *origin = info->parent ? info->parent->init_origin : NULL;
    bool hide = info->has_designated;
    if (origin && origin->has_designated) {
        const AstDecl *d = origin->decl;
        for (uint32_t i = 0; i < d->as.type_decl.member_count; ++i) {
            const AstDecl *m = d->as.type_decl.members[i];
            if (!m || m->kind != DECL_INIT || (m->mods & MOD_CONVENIENCE) ||
                !member_should_emit(ctx, origin, m) || implements_initializer(ctx, info, m, NULL))
                continue;
            ctx->owner = origin;
            ctx->unavailable_initializer = hide;
            emit_method_from_decl(ctx, out, m, false);
            ctx->unavailable_initializer = false;
            ctx->owner = info;
            if (hide && !m->as.func_decl.param_count && !(m->mods & MOD_THROWS))
                emit_hidden_new(out);
        }
        return;
    }

    StrView base = origin ? origin->super_name : info->super_name;
    const char *label = NULL, *declaration = NULL;
    if (sv_eq_cstr(base, "UIViewController")) {
        label = "nibName";
        declaration = "- (nonnull instancetype)initWithNibName:(NSString * _Nullable)nibNameOrNil "
                      "bundle:(NSBundle * _Nullable)nibBundleOrNil";
    } else if (sv_eq_cstr(base, "NSViewController")) {
        label = "nibName";
        declaration = "- (nonnull instancetype)initWithNibName:(NSNibName _Nullable)nibNameOrNil "
                      "bundle:(NSBundle * _Nullable)nibBundleOrNil";
    } else if (sv_eq_cstr(base, "NSWindowController")) {
        label = "window";
        declaration = "- (nonnull instancetype)initWithWindow:(NSWindow * _Nullable)window";
    } else if (sv_eq_cstr(base, "UITableViewCell")) {
        label = "style";
        declaration = "- (nonnull instancetype)initWithStyle:(UITableViewCellStyle)style "
                      "reuseIdentifier:(NSString * _Nullable)reuseIdentifier";
    } else if (sv_eq_cstr(base, "NSView") || sv_eq_cstr(base, "NSButton") ||
               sv_eq_cstr(base, "NSControl") || sv_eq_cstr(base, "NSTextField")) {
        label = "frame";
        declaration = "- (nonnull instancetype)initWithFrame:(NSRect)frameRect";
    } else if (sv_eq_cstr(base, "UIView") || sv_eq_cstr(base, "UIControl") ||
               sv_eq_cstr(base, "UIButton") || sv_eq_cstr(base, "UILabel") ||
               sv_eq_cstr(base, "UIScrollView") || sv_eq_cstr(base, "UICollectionViewCell") ||
               sv_eq_cstr(base, "UICollectionReusableView") || sv_eq_cstr(base, "UITextField")) {
        label = "frame";
        declaration = "- (nonnull instancetype)initWithFrame:(CGRect)frame";
    } else if (sv_eq_cstr(base, "NSObject") || sv_eq_cstr(base, "UIResponder")) {
        declaration = "- (nonnull instancetype)init";
    } else return;

    const char *attr = hide ? " SWIFT_UNAVAILABLE" : " OBJC_DESIGNATED_INITIALIZER";
    if (!implements_initializer(ctx, info, NULL, label)) {
        sb_append(out, declaration);
        sb_append(out, attr);
        if (!hide && sv_eq_cstr(base, "UITableViewCell"))
            sb_append(out, " SWIFT_AVAILABILITY(ios,introduced=3.0)");
        sb_append(out, ";\n");
        if (hide && !label) emit_hidden_new(out);
    }
    if (label && !implements_initializer(ctx, info, NULL, "coder")) {
        sb_append(out, "- (nullable instancetype)initWithCoder:(NSCoder * _Nonnull)coder");
        sb_append(out, attr);
        sb_append(out, ";\n");
    }
}

static void emit_decl_members(EmitCtx *ctx, StrBuf *out, const EmitDeclInfo *info) {
    const AstDecl *d = info->decl;
    bool protocol = info->kind == ROLE_PROTOCOL;
    /* Protocols group requirements by optionality, classes put properties
     * first, and categories retain source order across all member kinds. */
    unsigned passes = info->kind == ROLE_EXTENSION ? 1 : 2;
    for (unsigned pass = 0; pass < passes; pass++) {
        bool need_optional = protocol && pass == 1;
        for (uint32_t i = 0; i < d->as.type_decl.member_count; i++) {
            const AstDecl *m = d->as.type_decl.members[i];
            if (!m) continue;
            bool property = m->kind == DECL_VAR || m->kind == DECL_LET;
            if (!member_should_emit(ctx, info, m)) continue;
            if (protocol) {
                bool optional = (m->mods & MOD_OPTIONAL) != 0;
                if (optional != (pass == 1) || has_nonobjc_attr(&m->attrs)) continue;
            } else {
                if (info->kind == ROLE_CLASS && property != (pass == 0)) continue;
            }
            if (need_optional) {
                sb_append(out, "@optional\n");
                need_optional = false;
            }
            if (property) emit_property_from_decl(ctx, out, m);
            else emit_method_from_decl(ctx, out, m, protocol);
        }
    }
    if (info->kind == ROLE_CLASS) emit_implicit_inits(ctx, out, info);
    sb_append(out, "@end\n\n");
}

static void emit_protocol_decl(EmitCtx *ctx, StrBuf *out, const EmitDeclInfo *info) {
    emit_nominal_prefix(ctx, out, info);
    emit_adopted_protocols(ctx, out, info);
    emit_decl_members(ctx, out, info);
}

static void emit_class_decl(EmitCtx *ctx, StrBuf *out, const EmitDeclInfo *info) {
    emit_nominal_prefix(ctx, out, info);
    sb_append(out, " : ");
    note_framework_for_name(ctx, info->super_name);
    if (info->super_name.len) sb_append_sv(out, objc_spelling(ctx, info->super_name));
    else sb_append(out, "NSObject");
    emit_adopted_protocols(ctx, out, info);
    emit_decl_members(ctx, out, info);
}

static void emit_extension_decl(EmitCtx *ctx, StrBuf *out, const EmitDeclInfo *info) {
    sb_append(out, "@interface ");
    note_framework_for_name(ctx, info->swift_name);
    sb_append_sv(out, objc_spelling(ctx, info->swift_name));
    sb_append(out, " (SWIFT_EXTENSION(");
    sb_append(out, ctx->mod_name);
    sb_append(out, "))");
    emit_adopted_protocols(ctx, out, info);
    emit_decl_members(ctx, out, info);
}

static void emit_preamble(const EmitCtx *ctx, StrBuf *out) {
    sb_append(out, "// Generated by rapidc native -Swift.h emitter\n");
    sb_append(out, "#ifndef ");
    sb_append_upper_ident(out, ctx->mod_name);
    sb_append(out, "_SWIFT_H\n#define ");
    sb_append_upper_ident(out, ctx->mod_name);
    sb_append(out, "_SWIFT_H\n\n#if defined(__OBJC__)\n#import <Foundation/Foundation.h>\n");

    sb_append(out,
        "#ifndef SWIFT_COMPILE_NAME\n"
        "# if __has_attribute(swift_name)\n"
        "#  define SWIFT_COMPILE_NAME(S) __attribute__((swift_name(S)))\n"
        "# else\n"
        "#  define SWIFT_COMPILE_NAME(S)\n"
        "# endif\n"
        "#endif\n"
        "#ifndef SWIFT_CLASS\n"
        "# define SWIFT_CLASS(S) __attribute__((objc_runtime_name(S), objc_subclassing_restricted))\n"
        "#endif\n"
        "#ifndef SWIFT_CLASS_NAMED\n"
        "# define SWIFT_CLASS_NAMED(S) __attribute__((objc_subclassing_restricted)) SWIFT_COMPILE_NAME(S)\n"
        "#endif\n"
        "#ifndef SWIFT_PROTOCOL\n"
        "# define SWIFT_PROTOCOL(S) __attribute__((objc_runtime_name(S)))\n"
        "#endif\n"
        "#ifndef SWIFT_PROTOCOL_NAMED\n"
        "# define SWIFT_PROTOCOL_NAMED(S) SWIFT_COMPILE_NAME(S)\n"
        "#endif\n"
        "#ifndef SWIFT_ENUM_FWD_DECL\n"
        "# define SWIFT_ENUM_FWD_DECL(T, N) enum N : T;\n"
        "#endif\n"
        "#ifndef SWIFT_ENUM\n"
        "# define SWIFT_ENUM_open(T, N) NS_ENUM(T, N)\n"
        "# ifdef NS_CLOSED_ENUM\n"
        "#  define SWIFT_ENUM_closed(T, N) NS_CLOSED_ENUM(T, N)\n"
        "# else\n"
        "#  define SWIFT_ENUM_closed(T, N) NS_ENUM(T, N)\n"
        "# endif\n"
        "# define SWIFT_ENUM(T, N, E) SWIFT_ENUM_##E(T, N)\n"
        "#endif\n"
        "#ifndef SWIFT_ENUM_NAMED\n"
        "# define SWIFT_ENUM_NAMED(T, N, S, E) SWIFT_COMPILE_NAME(S) SWIFT_ENUM(T, N, E)\n"
        "#endif\n"
        "#if !defined(SWIFT_METHOD_FAMILY)\n"
        "# define SWIFT_METHOD_FAMILY(X) __attribute__((objc_method_family(X)))\n"
        "#endif\n"
        "#if !defined(SWIFT_EXTENSION)\n"
        "# define SWIFT_EXTENSION(M) SWIFT_PASTE(M##_Swift_, __LINE__)\n"
        "#endif\n"
        "#if !defined(SWIFT_PASTE)\n"
        "# define SWIFT_PASTE_HELPER(X, Y) X##Y\n"
        "# define SWIFT_PASTE(X, Y) SWIFT_PASTE_HELPER(X, Y)\n"
        "#endif\n"
        "#if !defined(OBJC_DESIGNATED_INITIALIZER)\n"
        "# if __has_attribute(objc_designated_initializer)\n"
        "#  define OBJC_DESIGNATED_INITIALIZER __attribute__((objc_designated_initializer))\n"
        "# else\n"
        "#  define OBJC_DESIGNATED_INITIALIZER\n"
        "# endif\n"
        "#endif\n\n");


    sb_append(out,
        "#ifndef SWIFT_AVAILABILITY\n"
        "# define SWIFT_AVAILABILITY(...) __attribute__((availability(__VA_ARGS__)))\n"
        "#endif\n"
        "#ifndef SWIFT_NOESCAPE\n"
        "# if __has_attribute(noescape)\n"
        "#  define SWIFT_NOESCAPE __attribute__((noescape))\n"
        "# else\n"
        "#  define SWIFT_NOESCAPE\n"
        "# endif\n"
        "#endif\n"
        "#ifndef SWIFT_METATYPE\n"
        "# define SWIFT_METATYPE(C) Class\n"
        "#endif\n"
        "#ifndef SWIFT_WARN_UNUSED_RESULT\n"
        "# define SWIFT_WARN_UNUSED_RESULT __attribute__((warn_unused_result))\n"
        "#endif\n"
        "#ifndef SWIFT_CLASS_PROPERTY\n"
        "# if __has_feature(objc_class_property)\n"
        "#  define SWIFT_CLASS_PROPERTY(...) __VA_ARGS__\n"
        "# else\n"
        "#  define SWIFT_CLASS_PROPERTY(...)\n"
        "# endif\n"
        "#endif\n"
        "#ifndef SWIFT_UNAVAILABLE\n"
        "# define SWIFT_UNAVAILABLE __attribute__((unavailable))\n"
        "#endif\n"
        "#ifndef SWIFT_UNAVAILABLE_MSG\n"
        "# define SWIFT_UNAVAILABLE_MSG(S) __attribute__((unavailable(S)))\n"
        "#endif\n"
        "#ifndef SWIFT_DEPRECATED\n"
        "# define SWIFT_DEPRECATED __attribute__((deprecated))\n"
        "#endif\n"
        "#ifndef SWIFT_DEPRECATED_MSG\n"
        "# define SWIFT_DEPRECATED_MSG(...) __attribute__((deprecated(__VA_ARGS__)))\n"
        "#endif\n"
        "#if !__has_feature(nullability_nullable_result) && !defined(_Nullable_result)\n"
        "# define _Nullable_result _Nullable\n"
        "#endif\n"
        "\n");

    if (ctx->need_appkit)      sb_append(out, "#import <AppKit/AppKit.h>\n");
    if (ctx->need_coregraphics) sb_append(out, "#import <CoreGraphics/CoreGraphics.h>\n");
    if (ctx->need_quartzcore)   sb_append(out, "#import <QuartzCore/QuartzCore.h>\n");
    if (ctx->need_corelocation) sb_append(out, "#import <CoreLocation/CoreLocation.h>\n");
    if (ctx->need_mapkit)       sb_append(out, "#import <MapKit/MapKit.h>\n");
    if (ctx->need_uikit)        sb_append(out, "#import <UIKit/UIKit.h>\n");
    sb_append_ch(out, '\n');
    if (ctx->opts->strict_objc_members || ctx->opts->public_only) {
        for (uint32_t i = 0; i < ctx->ndecls; ++i) {
            const EmitDeclInfo *info = &ctx->decls[i];
            if (!info->enum_referenced) continue;
            sb_append(out, "SWIFT_ENUM_FWD_DECL(");
            sb_append(out, enum_backing(ctx, info->decl));
            sb_append(out, ", ");
            sb_append_sv(out, info->objc_name);
            sb_append(out, ")\n");
        }
    }
}

static bool visible_decl(const EmitCtx *ctx, const AstDecl *d) {
    if (!d || is_private_or_fileprivate(d->mods) || has_nonobjc_attr(&d->attrs)) return false;
    if (d->kind == DECL_EXTENSION)
        return !d->as.type_decl.where_clause.req_count;
    if (d->kind == DECL_TYPEALIAS) return false;
    if (d->as.type_decl.generics.param_count) return false;
    return !ctx->opts->public_only || (d->mods & (MOD_PUBLIC | MOD_OPEN));
}

static void collect_declarations(EmitCtx *ctx) {
    for (uint32_t i = 0; i < ctx->ndecls; i++) {
        const AstDecl *d = ctx->sf->decls[i];
        if (!d) continue;
        EmitDeclInfo *info = &ctx->decls[i];
        info->decl = d;
        switch (d->kind) {
            case DECL_IMPORT:
                if (sv_eq_cstr(d->as.import_decl.path, "AppKit")) ctx->need_appkit = true;
                continue;
            case DECL_CLASS: info->kind = ROLE_CLASS; break;
            case DECL_PROTOCOL: info->kind = ROLE_PROTOCOL; break;
            case DECL_ENUM: info->kind = ROLE_ENUM; break;
            case DECL_EXTENSION:
                info->kind = ROLE_EXTENSION;
                continue;
            case DECL_TYPEALIAS:
                info->kind = ROLE_ALIAS;
                info->swift_name = d->as.alias_decl.name.name;
                break;
            default: continue;
        }
        if (info->kind != ROLE_ALIAS) info->swift_name = d->as.type_decl.name.name;
        if (!info->swift_name.len) continue;
        *decl_slot(ctx, info->swift_name) = info;
        if (!visible_decl(ctx, d) || info->kind == ROLE_ALIAS) continue;
        StrView rename = attr_trimmed_arg(find_attr(&d->attrs, "objc"));
        info->objc_name = rename.len ? rename : info->swift_name;
        info->objc_members = has_objc_members_attr(&d->attrs);
        info->emit = has_objc_attr(&d->attrs) || info->objc_members;
    }
}

typedef struct Dependency {
    uint32_t child, next;
} Dependency;

/* Topologically order inheritance only. References in method signatures can
 * form cycles and are satisfied by the forward declarations. */
static bool order_declarations(EmitCtx *ctx, uint32_t *order, uint32_t *count) {
    size_t capacity = 0;
    for (uint32_t i = 0; i < ctx->ndecls; i++) {
        const EmitDeclInfo *info = &ctx->decls[i];
        if (info->kind == ROLE_CLASS || info->kind == ROLE_PROTOCOL)
            capacity += info->decl->as.type_decl.inherit_count;
    }
    if (capacity > UINT32_MAX) return false;
    Dependency *edges = capacity ? calloc(capacity, sizeof(*edges)) : NULL;
    if (capacity && !edges) return false;
    uint32_t edge_count = 0, tail = 0, total = 0;
    for (uint32_t i = 0; i < ctx->ndecls; i++) {
        EmitDeclInfo *info = &ctx->decls[i];
        const AstDecl *d = info->decl;
        if (info->kind != ROLE_CLASS && info->kind != ROLE_PROTOCOL) continue;
        if (!visible_decl(ctx, d) || !info->swift_name.len) continue;
        total++;
        for (uint32_t j = 0; j < d->as.type_decl.inherit_count; j++) {
            StrView name = inherited_name(ctx, d->as.type_decl.inherits[j]);
            if (!name.len || sv_eq_cstr(name, "AnyObject") || sv_eq_cstr(name, "Sendable")) continue;
            EmitDeclInfo *base = lookup_decl(ctx, name);
            if (info->kind == ROLE_CLASS) {
                if (j || is_any_objc_protocol(ctx, name) || (base && base->kind != ROLE_CLASS)) continue;
                info->super_name = name;
                if (!base) info->emit |= is_any_objc_class_name(ctx, name);
                else info->parent = base;
            }
            if (!base || base->kind != info->kind || !visible_decl(ctx, base->decl)) continue;
            edges[edge_count] = (Dependency){i, base->first_child};
            base->first_child = ++edge_count;
            info->pending++;
        }
        if (!info->pending) order[tail++] = i;
    }
    for (uint32_t head = 0; head < tail; head++) {
        EmitDeclInfo *info = &ctx->decls[order[head]];
        if (info->parent) {
            info->emit = info->parent->emit;
            info->objc_members |= info->parent->objc_members;
        }
        if (info->kind == ROLE_CLASS && info->emit) {
            info->has_designated = has_designated_initializer(info->decl);
            info->init_origin = info->has_designated || !info->parent ? info : info->parent->init_origin;
        }
        for (uint32_t k = info->first_child; k; k = edges[k - 1].next) {
            uint32_t child = edges[k - 1].child;
            if (--ctx->decls[child].pending == 0) order[tail++] = child;
        }
    }
    free(edges);
    if (tail != total) return false;
    *count = tail;
    for (uint32_t i = 0; i < ctx->ndecls; i++) {
        EmitDeclInfo *info = &ctx->decls[i];
        const AstDecl *d = info->decl;
        if (info->kind != ROLE_EXTENSION || !visible_decl(ctx, d)) continue;
        info->swift_name = inherited_name(ctx, d->as.type_decl.ext_type);
        if (!info->swift_name.len) continue;
        EmitDeclInfo *base = lookup_decl(ctx, info->swift_name);
        if (base && (!base->emit || base->kind != ROLE_CLASS)) continue;
        info->parent = base;
        info->objc_name = objc_spelling(ctx, info->swift_name);
        bool explicit_ext = has_objc_attr(&d->attrs);
        info->objc_members = explicit_ext || (base && base->objc_members);
        if (!base && !is_any_objc_class_name(ctx, info->swift_name)) continue;
        for (uint32_t j = 0; j < d->as.type_decl.member_count; j++) {
            const AstDecl *m = d->as.type_decl.members[j];
            if (member_should_emit(ctx, info, m))
                info->emit = true;
        }
        for (uint32_t j = 0; j < d->as.type_decl.inherit_count; j++)
            if (is_any_objc_protocol(ctx, inherited_name(ctx, d->as.type_decl.inherits[j]))) info->emit = true;
    }
    return true;
}

static bool emit_declarations(EmitCtx *ctx, StrBuf *out, const uint32_t *order, uint32_t count) {
    for (uint32_t i = 0; i < ctx->ndecls; i++) {
        const EmitDeclInfo *info = &ctx->decls[i];
        if (!info->emit || (info->kind != ROLE_CLASS && info->kind != ROLE_PROTOCOL)) continue;
        sb_append(out, info->kind == ROLE_CLASS ? "@class " : "@protocol ");
        sb_append_sv(out, info->objc_name);
        sb_append(out, ";\n");
    }
    sb_append_ch(out, '\n');
    /* Legacy clients expect complete enum definitions before any use. */
    bool forward_enums = ctx->opts->strict_objc_members || ctx->opts->public_only;
    if (!forward_enums && !emit_enums(ctx, out)) return false;
    for (uint32_t i = 0; i < count; i++) {
        ctx->owner = &ctx->decls[order[i]];
        if (ctx->owner->emit && ctx->owner->kind == ROLE_PROTOCOL) emit_protocol_decl(ctx, out, ctx->owner);
    }
    for (uint32_t i = 0; i < count; i++) {
        ctx->owner = &ctx->decls[order[i]];
        if (ctx->owner->emit && ctx->owner->kind == ROLE_CLASS) emit_class_decl(ctx, out, ctx->owner);
    }
    if (forward_enums && !emit_enums(ctx, out)) return false;
    for (uint32_t i = 0; i < ctx->ndecls; i++) {
        ctx->owner = &ctx->decls[i];
        if (ctx->owner->emit && ctx->owner->kind == ROLE_EXTENSION) emit_extension_decl(ctx, out, ctx->owner);
    }
    sb_append(out, "#endif /* defined(__OBJC__) */\n\n#endif /* ");
    sb_append_upper_ident(out, ctx->mod_name);
    sb_append(out, "_SWIFT_H */\n");
    return true;
}

bool swift_header_emit_buf(const SourceFile *sf,
                           const SwiftHeaderEmitOptions *opts,
                           char **out_buf,
                           size_t *out_len) {
    if (out_buf) *out_buf = NULL;
    if (out_len) *out_len = 0;
    if (!sf || !opts || !opts->module_name || !opts->module_name[0] || !out_buf ||
        (sf->decl_count && !sf->decls)) return false;
    /* Module names are used in string literals and as macro arguments. */
    if (isdigit((unsigned char)opts->module_name[0])) return false;
    for (const unsigned char *p = (const unsigned char *)opts->module_name; *p; p++)
        if (*p < 128 && !isalnum(*p) && *p != '_') return false;
    EmitCtx ctx = {.sf = sf, .opts = opts, .mod_name = opts->module_name, .ndecls = sf->decl_count};
    size_t capacity = 1;
    while (capacity < (size_t)sf->decl_count * 2) capacity *= 2;
    ctx.name_mask = capacity - 1;
    ctx.by_name = calloc(capacity, sizeof(*ctx.by_name));
    ctx.decls = calloc(ctx.ndecls ? ctx.ndecls : 1, sizeof(*ctx.decls));
    uint32_t *order = calloc(ctx.ndecls ? ctx.ndecls : 1, sizeof(*order));
    uint32_t count = 0;
    StrBuf declarations = {0}, out = {0};
    bool ok = false;
    if (!ctx.by_name || !ctx.decls || !order) goto done;
    collect_declarations(&ctx);
    if (!order_declarations(&ctx, order, &count) || !sb_init(&declarations, 8192)) goto done;
    /* Only types that survive signature checking contribute framework imports.
     * Gathering them while emitting also follows aliases without another AST walk. */
    if (!emit_declarations(&ctx, &declarations, order, count)) goto done;
    if (declarations.oom || declarations.len > SIZE_MAX - 4096 ||
        !sb_init(&out, declarations.len + 4096)) goto done;
    emit_preamble(&ctx, &out);
    sb_append_n(&out, declarations.data, declarations.len);
    if (!out.oom) {
        *out_buf = out.data;
        if (out_len) *out_len = out.len;
        ok = true;
    }
done:
    sb_free(&declarations);
    if (!ok) sb_free(&out);
    free(order);
    free(ctx.by_name);
    free(ctx.decls);
    return ok;
}

bool swift_header_emit_file(const SourceFile *sf,
                            const SwiftHeaderEmitOptions *opts,
                            const char *out_path) {
    if (!out_path) return false;
    char *buf = NULL;
    size_t len = 0;
    if (!swift_header_emit_buf(sf, opts, &buf, &len)) return false;
    FILE *fp = fopen(out_path, "wb");
    if (!fp) {
        free(buf);
        return false;
    }
    size_t written = fwrite(buf, 1u, len, fp);
    int closed = fclose(fp);
    free(buf);
    return written == len && closed == 0;
}
