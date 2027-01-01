/* target.h: what depends on the platform that a target triple names. */
#ifndef SDK_TARGET_H
#define SDK_TARGET_H

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

/* The number in LC_BUILD_VERSION, the spelling in Swift, the module
 * triple suffix, the toolchain directory and the local image tag. */
enum { SDK_MACOS = 1, SDK_IOS = 2, SDK_TVOS = 3, SDK_IOS_SIM = 7, SDK_TVOS_SIM = 8 };
typedef struct SdkPlatform {
    uint32_t id;
    const char *name, *module, *folder, *tag;
    bool simulator;
} SdkPlatform;

static inline const SdkPlatform *sdk_platform(uint32_t id) {
    static const SdkPlatform platforms[] = {
        [SDK_MACOS]    = { SDK_MACOS,    "macOS", "macos",          "macosx",           "macos",     false },
        [SDK_IOS]      = { SDK_IOS,      "iOS",   "ios",            "iphoneos",         "iphoneos",  false },
        [SDK_TVOS]     = { SDK_TVOS,     "tvOS",  "tvos",           "appletvos",        "appletvos", false },
        [SDK_IOS_SIM]  = { SDK_IOS_SIM,  "iOS",   "ios-simulator",  "iphonesimulator",  "ios",       true  },
        [SDK_TVOS_SIM] = { SDK_TVOS_SIM, "tvOS",  "tvos-simulator", "appletvsimulator", "tvos",      true  },
    };
    return id < sizeof platforms / sizeof *platforms && platforms[id].id ? &platforms[id] : NULL;
}

static inline const SdkPlatform *sdk_platform_named(const char *module) {
    for (uint32_t i = 1; i <= SDK_TVOS_SIM; i++) {
        const SdkPlatform *p = sdk_platform(i);
        if (p && !strcmp(module, p->module)) return p;
    }
    return NULL;
}

static inline uint32_t sdk_device_platform(uint32_t id) {
    return id == SDK_IOS_SIM ? SDK_IOS : id == SDK_TVOS_SIM ? SDK_TVOS : id;
}

static inline const char *sdk_system_name(uint32_t id) {
    return id == SDK_MACOS ? "macosx" : sdk_device_platform(id) == SDK_TVOS ? "tvos" : "ios";
}

/* "arm64-apple-macos27.3" to "macos27.3" */
static inline const char *sdk_target_system(const char *target) {
    for (int dash = 0; target && dash < 2; dash++) {
        target = strchr(target, '-');
        if (target) target++;
    }
    return target ? target : "";
}

static inline bool sdk_target_is_mac(const char *target) {
    return strncmp(sdk_target_system(target), "macos", 5) == 0;
}

/* The OS portion can include a deployment version and a simulator suffix. */
static inline const SdkPlatform *sdk_platform_from_system(const char *os) {
    size_t n = strcspn(os, "0123456789-");
    const char *suffix = os + n;
    suffix += strspn(suffix, "0123456789.");
    if ((n == 5 && !strncmp(os, "macos", n)) || (n == 6 && !strncmp(os, "macosx", n)))
        return *suffix ? NULL : sdk_platform(SDK_MACOS);
    const bool sim = !strcmp(suffix, "-simulator");
    if (*suffix && !sim) return NULL;
    if (n == 3 && !strncmp(os, "ios", n)) return sdk_platform(sim ? SDK_IOS_SIM : SDK_IOS);
    if (n == 4 && !strncmp(os, "tvos", n)) return sdk_platform(sim ? SDK_TVOS_SIM : SDK_TVOS);
    return NULL;
}

/* The platform as @available and os() name it. */
static inline const char *sdk_target_platform(const char *target) {
    const SdkPlatform *p = sdk_platform_from_system(sdk_target_system(target));
    return p ? p->name : "iOS";
}

/* 27.3.1 as 27 << 16 | 3 << 8 | 1; 0 when the triple has no version. */
static inline uint32_t sdk_target_version(const char *target) {
    const char *p = sdk_target_system(target);
    uint32_t part[3] = {0}, k = 0;
    for (p += strcspn(p, "0123456789-"); (*p >= '0' && *p <= '9') || *p == '.'; p++) {
        if (*p != '.') part[k] = part[k] * 10 + (uint32_t)(*p - '0');
        else if (++k == 3) break;
    }
    return part[0] << 16 | part[1] << 8 | part[2];
}

/* A device SDK may provide only the arm64e slice for a library. */
static inline bool sdk_target_takes_arm64e(const char *target) {
    const SdkPlatform *p = sdk_platform_from_system(sdk_target_system(target));
    return p && !p->simulator && strncmp(target, "arm64-", 6) == 0;
}

#endif
