#define _DARWIN_C_SOURCE 1
#define _POSIX_C_SOURCE 200809L
#include "macro_build.h"

#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static bool mb_is_rapid_bin(const char *path) {
    if (!path || !*path) return false;
    const char *slash = strrchr(path, '/');
    return strcmp(slash ? slash + 1 : path, "rapid") == 0;
}

static bool mb_has_suffix(const char *s, const char *suffix) {
    size_t n = strlen(s), m = strlen(suffix);
    return n >= m && !memcmp(s + n - m, suffix, m);
}

static void mb_mix(BCDigest *state, const char *text) {
    BCDigest pair[] = {*state, bc_sha256(text, strlen(text))};
    *state = bc_sha256(pair, sizeof(pair));
}

static bool mb_stat_stamp(const char *path, char out[192]) {
    struct stat st;
    if (!path || stat(path, &st) != 0 || !S_ISREG(st.st_mode)) return false;
    snprintf(out, 192, "%ju/%ju/%jd/%jd/%ld", (uintmax_t)st.st_dev,
             (uintmax_t)st.st_ino, (intmax_t)st.st_size, (intmax_t)st.st_mtimespec.tv_sec,
             st.st_mtimespec.tv_nsec);
    return true;
}

static bool mb_option(void *ctx, PgStrings *args, const char *key, const char *value,
                      bool (*add)(void *, PgStrings *, const char *)) {
    return add(ctx, args, key) && add(ctx, args, value);
}

static bool mb_read_tool_line(const char *cmd, char *out, size_t cap) {
    FILE *fp = popen(cmd, "r");
    if (!fp) return false;
    bool ok = fgets(out, (int)cap, fp) != NULL;
    int rc = pclose(fp);
    if (!ok || rc != 0) return false;
    size_t n = strlen(out);
    while (n > 0 && (out[n - 1] == '\n' || out[n - 1] == '\r')) out[--n] = '\0';
    return n > 0;
}

bool mb_append_plugin_flags(void *ctx, const RbOptions *opts,
                            const size_t *macro_deps, size_t macro_dep_count,
                            const MbTarget *targets, PgStrings *args,
                            bool (*add)(void *, PgStrings *, const char *),
                            char *(*fmt)(void *, const char *, ...)) {
    for (size_t i = 0; i < macro_dep_count; i++) {
        const MbTarget *m = &targets[macro_deps[i]];
        if (!m->macro_bin) continue;
        const char *spec = fmt(ctx, "%s#%s", m->macro_bin, m->name);
        if (!spec || !mb_option(ctx, args, "-load-plugin-executable", spec, add)) return false;
    }
    for (size_t i = 0; i < opts->plugin_path_count; i++) {
        const char *pp = opts->plugin_paths[i];
        if (!pp || !*pp) continue;
        const char *flag = mb_has_suffix(pp, ".dylib") ? "-load-plugin-library" : "-plugin-path";
        if (!mb_option(ctx, args, flag, pp, add)) return false;
    }
    return true;
}

static bool mb_cache_error(MbEnv *e, const MbTarget *u, const char *op, BCResult result) {
    return e->cb.error(e->cb.ctx, result == BC_NOMEM ? RB_MEMORY : RB_CACHE,
                       "%s: cache %s failed (%d)", u->name, op, (int)result);
}

static bool mb_host_env(MbEnv *e) {
    if (e->host_sdk && e->host_sdk_version && e->host_minos) return true;
    char buf[PATH_MAX];
    if (e->opts->host_sdk) {
        e->host_sdk = e->cb.absolute(e->cb.ctx, e->opts->host_sdk);
    } else if (e->target_is_macos) {
        e->host_sdk = e->opts->sdk;
    } else if (mb_read_tool_line("xcrun --sdk macosx --show-sdk-path 2>/dev/null", buf, sizeof(buf))) {
        e->host_sdk = e->cb.absolute(e->cb.ctx, buf);
    } else {
        return e->cb.error(e->cb.ctx, RB_IO, "cannot locate macOS host SDK for macro plugins");
    }
    if (!e->host_sdk) return false;
    if (e->opts->host_sdk_version) {
        e->host_sdk_version = e->opts->host_sdk_version;
    } else if (e->target_is_macos) {
        e->host_sdk_version = e->opts->sdk_version;
    } else if (mb_read_tool_line("xcrun --sdk macosx --show-sdk-version 2>/dev/null", buf, sizeof(buf))) {
        e->host_sdk_version = e->cb.fmt(e->cb.ctx, "%s", buf);
    } else {
        return e->cb.error(e->cb.ctx, RB_IO, "cannot determine macOS host SDK version for macro plugins");
    }
    if (!e->host_sdk_version) return false;
    e->host_minos = (e->target_is_macos && e->opts->minimum_os) ? e->opts->minimum_os : "15.0";
    if (e->opts->host_sdk_image) {
        e->host_sdk_image = e->cb.absolute(e->cb.ctx, e->opts->host_sdk_image);
        if (!e->host_sdk_image) return false;
    } else if (!e->opts->swiftc) {
        const char *xdg = getenv("XDG_CACHE_HOME");
        const char *home = getenv("HOME");
        const char *cand = NULL;
        if (xdg && *xdg) cand = e->cb.fmt(e->cb.ctx, "%s/rapid/sdk-macos-format6.img", xdg);
        else if (home && *home) cand = e->cb.fmt(e->cb.ctx, "%s/.cache/rapid/sdk-macos-format6.img", home);
        if (cand && access(cand, R_OK) == 0) e->host_sdk_image = cand;
    }
    return true;
}

static bool mb_host_module_key(MbEnv *e, MbTarget *u, BCDigest *deps, bool *library) {
    size_t n = u->host_sources.count, count = u->target->prerequisite_count;
    size_t capacity = n > count ? n : count;
    if (!n) return e->cb.error(e->cb.ctx, RB_COMPILE, "%s: no Swift sources", u->name);
    if (capacity > SIZE_MAX / sizeof(BCKeyInput))
        return e->cb.error(e->cb.ctx, RB_MEMORY, "%s: too many build inputs", u->name);
    BCKeyInput *inputs = e->cb.alloc(e->cb.ctx, capacity * sizeof(*inputs));
    if (!inputs) return false;
    for (size_t i = 0; i < count; i++) {
        MbTarget *dep = &e->targets[u->target->prerequisites[i]];
        inputs[i] = (BCKeyInput){dep->name, dep->host_key};
    }
    *library = !u->is_macro;
    const char *kind = e->opts->swiftc ? "rapidc.host.swiftc.v1" : "rapidc.host.native.v1";
    BCDigest role = bc_sha256(*library ? "L" : "M", 1), zero = {{0}};
    BCResult result = bc_make_key(kind, role, zero, inputs, count, deps);
    if (result != BC_OK) return mb_cache_error(e, u, "host dependency key", result);
    for (size_t i = 0; i < n; i++) {
        const char *path = u->host_sources.items[i];
        BCBytes source;
        if (!e->cb.read(e->cb.ctx, path, &source)) return false;
        if (!*library && e->cb.main_attribute(source)) *library = true;
        inputs[i] = (BCKeyInput){path, bc_sha256(source.data, source.size)};
    }
    result = bc_make_key(u->name, *deps, e->host_config, inputs, n, &u->host_key);
    return result == BC_OK || mb_cache_error(e, u, "host module key", result);
}

static bool mb_add_transitive_module_images(MbEnv *e, const MbTarget *u, PgStrings *args) {
    size_t n = e->graph->target_count;
    unsigned char *vis = e->cb.alloc(e->cb.ctx, n ? n : 1);
    size_t *stack = e->cb.alloc(e->cb.ctx, (n ? n : 1) * sizeof(*stack));
    if (!vis || !stack) return false;
    size_t sp = 0;
    for (size_t i = 0; i < u->target->prerequisite_count; i++) {
        size_t id = u->target->prerequisites[i];
        if (!vis[id]) { vis[id] = 1; stack[sp++] = id; }
    }
    while (sp > 0) {
        size_t id = stack[--sp];
        const MbTarget *dep = &e->targets[id];
        if (dep->is_macro) continue;
        if (dep->host_module && !mb_option(e->cb.ctx, args, "--module-image", dep->host_module, e->cb.add))
            return false;
        for (size_t i = 0; i < dep->target->prerequisite_count; i++) {
            size_t nid = dep->target->prerequisites[i];
            if (!vis[nid]) { vis[nid] = 1; stack[sp++] = nid; }
        }
    }
    return true;
}

static bool mb_compile_host_unit(MbEnv *e, MbTarget *u, BCDigest deps, bool library) {
    void *ctx = e->cb.ctx;
    size_t n = e->opts->swiftc ? 1 : u->host_sources.count;
    u->host_objects = (PgStrings){0};
    for (size_t i = 0; i < n; i++) {
        const char *path = i ? e->cb.fmt(ctx, "%s.%zu.o", u->host_object, i) : u->host_object;
        if (!e->cb.add(ctx, &u->host_objects, path)) return false;
    }
    BCBytes *parts = e->cb.alloc(ctx, n * sizeof(*parts));
    if (!parts) return false;
    if (e->cache) {
        BCArtifacts a = {0};
        BCResult gr = bc_get(e->cache, u->host_key, &a);
        if (gr == BC_OK) {
            bool ok = true;
            if (a.rapidmod.size && !memcmp(deps.bytes, a.dependency_hash.bytes, sizeof(deps.bytes)) &&
                e->cb.unpack_objects(u->host_objects.count, a.object, parts)) {
                for (size_t i = 0; ok && i < u->host_objects.count; i++)
                    ok = e->cb.write(ctx, u->host_objects.items[i], parts[i]);
                if (ok) ok = e->cb.write(ctx, u->host_module, a.rapidmod);
                bc_artifacts_free(&a);
                if (ok) return true;
            } else {
                bc_artifacts_free(&a);
            }
            if (!ok) return false;
        } else if (gr != BC_MISS && gr != BC_CORRUPT) {
            return mb_cache_error(e, u, "host read", gr);
        }
    }

    PgStrings args = {0};
    unsigned jobs = e->opts->jobs ? e->opts->jobs : 2;
    const char *triple = e->cb.fmt(ctx, "arm64-apple-macosx%s", e->host_minos);
    if (!triple || !e->cb.add(ctx, &args, e->opts->compiler)) return false;
    if (mb_is_rapid_bin(e->opts->compiler) && !e->cb.add(ctx, &args, "compile")) return false;
    if (!e->cb.add(ctx, &args, e->opts->swiftc ? "-emit-object" : "-c") ||
        !mb_option(ctx, &args, "-module-name", u->name, e->cb.add) ||
        !mb_option(ctx, &args, "-target", e->opts->swiftc ? triple : "macos", e->cb.add) ||
        !mb_option(ctx, &args, "-sdk", e->host_sdk, e->cb.add) ||
        !mb_option(ctx, &args, "-I", e->host_modules, e->cb.add)) return false;
    if (library && !e->cb.add(ctx, &args, "-parse-as-library")) return false;
    if (e->opts->swiftc) {
        if (!mb_option(ctx, &args, "-emit-module-path", u->host_module, e->cb.add)) return false;
    } else {
        if (!e->cb.add(ctx, &args, "--one=only") ||
            !e->cb.add(ctx, &args, "--one-open=all") ||
            !mb_option(ctx, &args, "--emit-module-image", u->host_module, e->cb.add) ||
            !mb_option(ctx, &args, "--minos", e->host_minos, e->cb.add) ||
            !mb_option(ctx, &args, "--sdk", e->host_sdk_version, e->cb.add)) return false;
        if (e->host_sdk_image && !mb_option(ctx, &args, "--sdk-image", e->host_sdk_image, e->cb.add))
            return false;
        if (!mb_add_transitive_module_images(e, u, &args)) return false;
    }
    if (!mb_append_plugin_flags(ctx, e->opts, NULL, 0, e->targets, &args, e->cb.add, e->cb.fmt) ||
        !e->cb.compile_settings(ctx, u->target, &args) ||
        !mb_option(ctx, &args, "-j", e->cb.fmt(ctx, "%u", jobs > 4 ? 4u : jobs), e->cb.add)) return false;
    if (n > 1) {
        if (!e->cb.compile_batch(ctx, u->name, &u->host_sources, &u->host_objects, u->host_object, &args))
            return false;
    } else {
        if (!mb_option(ctx, &args, "-o", u->host_object, e->cb.add)) return false;
        for (size_t i = 0; i < u->host_sources.count; i++)
            if (!e->cb.add(ctx, &args, u->host_sources.items[i])) return false;
    }
    bool ran = e->cb.run(ctx, &args, RB_COMPILE);
    if (!e->opts->swiftc && (ran || e->result->status == RB_COMPILE)) {
        const char *refusal = e->cb.refusal(ctx, u->name, u->host_sources.count);
        if (refusal) {
            e->result->status = RB_OK;
            e->result->message[0] = 0;
            if (e->opts->native_only) return e->cb.error(ctx, RB_COMPILE, "%s", refusal);
            snprintf(e->result->fallback, sizeof(e->result->fallback), "%s", refusal);
            return false;
        }
    }
    if (!ran) return false;
    BCArtifacts a = {.dependency_hash = deps};
    for (size_t i = 0; i <= u->host_objects.count; i++) {
        bool module = i == u->host_objects.count;
        const char *path = module ? u->host_module : u->host_objects.items[i];
        struct stat st;
        if (lstat(path, &st) || !S_ISREG(st.st_mode) || st.st_size <= 0)
            return e->cb.error(ctx, RB_COMPILE, "%s: compiler did not emit %s", u->name, path);
        if (e->cache && !e->cb.read(ctx, path, module ? &a.rapidmod : &parts[i])) return false;
    }
    if (!e->cache) return true;
    if (!e->cb.pack_objects(ctx, u->name, u->host_objects.count, parts, &a.object)) return false;
    BCResult wr = bc_put(e->cache, u->host_key, &a);
    return wr == BC_OK || wr == BC_TOO_LARGE || mb_cache_error(e, u, "host write", wr);
}

static bool mb_link_host_macro(MbEnv *e, MbTarget *u, BCDigest exe_key) {
    void *ctx = e->cb.ctx;
    PgStrings args = {0};
    if (e->opts->swiftc) {
        const char *triple = e->cb.fmt(ctx, "arm64-apple-macosx%s", e->host_minos);
        if (!triple || !e->cb.add(ctx, &args, e->opts->compiler) ||
            !mb_option(ctx, &args, "-target", triple, e->cb.add) ||
            !mb_option(ctx, &args, "-sdk", e->host_sdk, e->cb.add) ||
            !mb_option(ctx, &args, "-o", u->macro_bin, e->cb.add)) return false;
    } else {
        const char *flags[] = {
            "--platform", "macos", "--minos", e->host_minos,
            "--sdk", e->host_sdk_version, "-syslibroot", e->host_sdk,
            "-j", e->cb.fmt(ctx, "%u", e->opts->jobs ? e->opts->jobs : 2),
            "-L/usr/lib/swift", "-lSystem", "-lswiftCore",
            "-rpath", "/usr/lib/swift", "-o", u->macro_bin
        };
        if (!e->cb.add(ctx, &args, e->opts->linker)) return false;
        if (mb_is_rapid_bin(e->opts->linker) && !e->cb.add(ctx, &args, "link")) return false;
        for (size_t i = 0; i < sizeof(flags) / sizeof(*flags); i++)
            if (!e->cb.add(ctx, &args, flags[i])) return false;
    }
    size_t n = e->graph->target_count;
    unsigned char *vis = e->cb.alloc(ctx, n ? n : 1);
    size_t *stack = e->cb.alloc(ctx, (n ? n : 1) * sizeof(*stack));
    if (!vis || !stack) return false;
    size_t sp = 0, self_id = (size_t)(u - e->targets);
    vis[self_id] = 1;
    stack[sp++] = self_id;
    while (sp > 0) {
        size_t id = stack[--sp];
        const MbTarget *dep = &e->targets[id];
        for (size_t j = 0; j < dep->host_objects.count; j++)
            if (!e->cb.add(ctx, &args, dep->host_objects.items[j])) return false;
        if (!e->cb.link_settings(ctx, dep->target, &args)) return false;
        for (size_t j = 0; j < dep->target->prerequisite_count; j++) {
            size_t nid = dep->target->prerequisites[j];
            if (!vis[nid] && !e->targets[nid].is_macro) { vis[nid] = 1; stack[sp++] = nid; }
        }
    }
    if (!e->cb.run(ctx, &args, RB_LINK)) return false;
    if (chmod(u->macro_bin, 0755) != 0)
        return e->cb.error(ctx, RB_IO, "cannot mark macro plugin executable %s: %s",
                           u->macro_bin, strerror(errno));
    e->result->macros_compiled++;
    if (!e->cache) return true;
    BCBytes exe_bytes;
    if (!e->cb.read(ctx, u->macro_bin, &exe_bytes)) return false;
    BCArtifacts a = {.object = exe_bytes, .dependency_hash = u->host_key};
    BCResult wr = bc_put(e->cache, exe_key, &a);
    return wr == BC_OK || wr == BC_TOO_LARGE || mb_cache_error(e, u, "macro plugin write", wr);
}

bool mb_build_host_macros(MbEnv *e) {
    if (!e->host_plan_count) return true;
    void *ctx = e->cb.ctx;
    if (!mb_host_env(e) || !e->cb.directory(ctx, e->host_modules) || !e->cb.directory(ctx, e->macro_dir))
        return false;
    const char *compiler = e->cb.find_tool(ctx, e->opts->compiler);
    const char *linker = e->cb.find_tool(ctx, e->opts->linker);
    char cstamp[192], lstamp[192];
    if (!compiler || !linker || !mb_stat_stamp(compiler, cstamp) || !mb_stat_stamp(linker, lstamp))
        return e->cb.error(ctx, RB_COMPILE, "cannot inspect host macro toolchain");
    e->host_config = e->manifest_digest;
    const char *fields[] = {
        "host-macro-v1", compiler, cstamp, linker, lstamp,
        e->opts->swiftc ? "sw1" : "nat1", e->root,
        e->host_sdk, e->host_sdk_version, e->host_minos,
        e->host_sdk_image ? e->host_sdk_image : "",
        e->opts->configuration
    };
    for (size_t i = 0; i < sizeof(fields) / sizeof(*fields); i++) mb_mix(&e->host_config, fields[i]);
    if (e->host_sdk_image) {
        char istamp[192];
        if (mb_stat_stamp(e->host_sdk_image, istamp)) mb_mix(&e->host_config, istamp);
    }

    size_t n = e->graph->target_count;
    BCDigest *deps = e->cb.alloc(ctx, n * sizeof(*deps));
    bool *libs = e->cb.alloc(ctx, n * sizeof(*libs));
    BCDigest *exe_keys = e->cb.alloc(ctx, n * sizeof(*exe_keys));
    bool *exe_hit = e->cb.alloc(ctx, n * sizeof(*exe_hit));
    if (!deps || !libs || !exe_keys || !exe_hit) return false;

    for (size_t i = 0; i < e->host_plan_count; i++) {
        size_t id = e->host_plan[i];
        MbTarget *u = &e->targets[id];
        if (!mb_host_module_key(e, u, &deps[id], &libs[id])) return false;
        if (!u->is_macro) continue;
        BCResult kr = bc_make_key("rapidc.macro.plugin.v1", u->host_key, e->host_config, NULL, 0, &exe_keys[id]);
        if (kr != BC_OK) return mb_cache_error(e, u, "macro plugin key", kr);
        if (e->cache) {
            BCArtifacts a = {0};
            BCResult gr = bc_get(e->cache, exe_keys[id], &a);
            if (gr == BC_OK && a.object.size &&
                !memcmp(u->host_key.bytes, a.dependency_hash.bytes, sizeof(u->host_key.bytes))) {
                bool ok = e->cb.write(ctx, u->macro_bin, a.object) && chmod(u->macro_bin, 0755) == 0;
                bc_artifacts_free(&a);
                if (!ok) return false;
                exe_hit[id] = true;
                e->result->macros_restored++;
            } else {
                if (gr == BC_OK) bc_artifacts_free(&a);
                else if (gr != BC_MISS && gr != BC_CORRUPT)
                    return mb_cache_error(e, u, "macro plugin read", gr);
            }
        }
    }

    /* Mark host units needed only for cache-missed macro plugins. */
    for (size_t k = e->host_plan_count; k > 0; k--) {
        size_t id = e->host_plan[k - 1];
        MbTarget *u = &e->targets[id];
        if (u->is_macro && !exe_hit[id]) u->host_needed = true;
        if (!u->host_needed) continue;
        for (size_t j = 0; j < u->target->prerequisite_count; j++) {
            size_t dep = u->target->prerequisites[j];
            if (!e->targets[dep].is_macro) e->targets[dep].host_needed = true;
        }
    }

    for (size_t i = 0; i < e->host_plan_count; i++) {
        size_t id = e->host_plan[i];
        MbTarget *u = &e->targets[id];
        if (!u->host_needed) continue;
        if (!mb_compile_host_unit(e, u, deps[id], libs[id])) return false;
        if (u->is_macro && !mb_link_host_macro(e, u, exe_keys[id])) return false;
    }
    return true;
}
