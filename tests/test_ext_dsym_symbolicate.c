/* End-to-end dSYM & crash symbolication verification suite.
 *
 * Compiles a multi-file Swift program (structs, generics, throwing functions,
 * closures, nested calls, module globals, live backtrace(), and intentional
 * fatalError() trap) with rapidc_v6 -g at both -Onone and -O.
 *
 * Verifies:
 *   1. Object DWARF (`dwarfdump --verify` = 0 errors, no linker-private l_*
 *      subprograms emitted into DWARF).
 *   2. rapid-ld link with compact unwind enabled (no -no_compact_unwind),
 *      validating __TEXT,__unwind_info, codesign, dyld_info, dsym_write()
 *      via -map link.map, live backtrace() + backtrace_symbols(), fatalError()
 *      SIGTRAP backtrace unwinding, UUID match, and atos symbolication.
 *   3. Apple ld link (N_OSO debug map) generating .dSYM via BOTH Apple
 *      dsymutil AND tools/dsym_emit.c (dsym_emit()), checking
 *      dwarfdump --verify (0 errors), exact UUID match, and matching atos
 *      symbol name + filename + line resolution across both files.
 *
 * Build:
 *   clang -std=c23 -O2 -Wall -Wextra -Werror -Icompiler -Itools -pthread \
 *       tests/test_ext_dsym_symbolicate.c tools/dsym_emit.c compiler/debug_info.c \
 *       -o test_ext_dsym_symbolicate
 *
 * Usage:
 *   ./test_ext_dsym_symbolicate <rapidc_v6> <rapid-ld> <sdk-image>
 */
#define _DARWIN_C_SOURCE 1
#define _POSIX_C_SOURCE 200809L
#include "../tools/dsym_emit.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <mach-o/loader.h>
#include <mach-o/nlist.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static unsigned checks, failures;
static char g_rapidc[PATH_MAX];
static char g_rapid_ld[PATH_MAX];
static char g_sdk_image[PATH_MAX];
static char g_sdk_path[PATH_MAX];
static char g_apple_ld[PATH_MAX];

static bool check(bool ok, const char *ctx, const char *msg) {
    ++checks;
    if (!ok) {
        ++failures;
        fprintf(stderr, "FAIL [%s]: %s\n", ctx, msg);
    }
    return ok;
}

static int run_cmd(const char *cmd) {
    pid_t pid = fork();
    if (pid < 0) return -1;
    if (!pid) {
        alarm(120);
        execl("/bin/sh", "sh", "-c", cmd, (char *)NULL);
        _exit(127);
    }
    int status = 0;
    pid_t r;
    do r = waitpid(pid, &status, 0); while (r < 0 && errno == EINTR);
    if (r != pid) return -1;
    if (WIFEXITED(status)) return WEXITSTATUS(status);
    if (WIFSIGNALED(status)) return 128 + WTERMSIG(status);
    return -1;
}

static uint8_t *read_file(const char *path, size_t *out_size) {
    *out_size = 0;
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END)) { fclose(f); return NULL; }
    long len = ftell(f);
    if (len < 0 || fseek(f, 0, SEEK_SET)) { fclose(f); return NULL; }
    uint8_t *buf = malloc((size_t)len + 1);
    if (!buf) { fclose(f); return NULL; }
    size_t n = len ? fread(buf, 1, (size_t)len, f) : 0;
    fclose(f);
    if (n != (size_t)len) { free(buf); return NULL; }
    buf[n] = 0;
    *out_size = n;
    return buf;
}

static bool write_file(const char *path, const char *text) {
    FILE *f = fopen(path, "wb");
    if (!f) return false;
    bool ok = fputs(text, f) >= 0;
    return !fclose(f) && ok;
}

static void trim_nl(char *s) {
    size_t n = strlen(s);
    while (n && (s[n - 1] == '\n' || s[n - 1] == '\r')) s[--n] = 0;
}

static bool read_line_from_cmd(const char *cmd, char *out, size_t cap) {
    FILE *p = popen(cmd, "r");
    if (!p) return false;
    bool ok = fgets(out, (int)cap, p) != NULL;
    int rc = pclose(p);
    if (!ok || rc != 0) return false;
    trim_nl(out);
    return out[0] != 0;
}

static bool has_section(const char *path, const char *seg, const char *sect) {
    size_t size = 0;
    uint8_t *data = read_file(path, &size);
    if (!data || size < sizeof(struct mach_header_64)) { free(data); return false; }
    struct mach_header_64 h;
    memcpy(&h, data, sizeof(h));
    if (h.magic != MH_MAGIC_64 || h.sizeofcmds > size - sizeof(h)) { free(data); return false; }
    size_t pos = sizeof(h), end = pos + h.sizeofcmds;
    bool found = false;
    for (uint32_t i = 0; i < h.ncmds && !found; ++i) {
        struct load_command lc;
        if (end - pos < sizeof(lc)) break;
        memcpy(&lc, data + pos, sizeof(lc));
        if (lc.cmdsize < sizeof(lc) || lc.cmdsize > end - pos) break;
        if (lc.cmd == LC_SEGMENT_64 && lc.cmdsize >= sizeof(struct segment_command_64)) {
            struct segment_command_64 sc;
            memcpy(&sc, data + pos, sizeof(sc));
            if (sizeof(sc) + (size_t)sc.nsects * sizeof(struct section_64) <= lc.cmdsize) {
                for (uint32_t j = 0; j < sc.nsects; ++j) {
                    struct section_64 sec;
                    memcpy(&sec, data + pos + sizeof(sc) + (size_t)j * sizeof(sec), sizeof(sec));
                    if (!strncmp(sec.segname, seg, 16) && !strncmp(sec.sectname, sect, 16)) {
                        found = true;
                        break;
                    }
                }
            }
        }
        pos += lc.cmdsize;
    }
    free(data);
    return found;
}

static bool read_uuid(const char *path, char *out, size_t cap) {
    char cmd[PATH_MAX + 64];
    int n = snprintf(cmd, sizeof(cmd), "dwarfdump --uuid '%s'", path);
    if (n < 0 || (size_t)n >= sizeof(cmd)) return false;
    char line[PATH_MAX + 128];
    if (!read_line_from_cmd(cmd, line, sizeof(line))) return false;
    const char *p = strstr(line, "UUID: ");
    if (!p) return false;
    p += 6;
    const char *sp = strchr(p, ' ');
    size_t len = sp ? (size_t)(sp - p) : strlen(p);
    if (!len || len >= cap) return false;
    memcpy(out, p, len);
    out[len] = 0;
    return true;
}

static bool verify_dwarf(const char *ctx, const char *path) {
    char cmd[PATH_MAX + 128];
    int n = snprintf(cmd, sizeof(cmd), "dwarfdump --verify '%s' > verify.log 2>&1", path);
    if (n < 0 || (size_t)n >= sizeof(cmd)) return check(false, ctx, "verify command too long");
    int rc = run_cmd(cmd);
    size_t sz = 0;
    uint8_t *log = read_file("verify.log", &sz);
    bool ok = rc == 0 && log && strstr((const char *)log, "No errors.") != NULL;
    if (!ok) {
        fprintf(stderr, "dwarfdump --verify failed for %s (rc=%d):\n%s\n",
                path, rc, log ? (const char *)log : "(no log)");
    }
    free(log);
    return check(ok, ctx, "dwarfdump --verify must report No errors");
}

static bool verify_no_linker_private_subprograms(const char *ctx, const char *obj_path) {
    char cmd[PATH_MAX + 160];
    int n = snprintf(cmd, sizeof(cmd),
                     "dwarfdump --debug-info '%s' > di.log 2>&1", obj_path);
    if (n < 0 || (size_t)n >= sizeof(cmd)) return check(false, ctx, "di command too long");
    if (run_cmd(cmd) != 0) return check(false, ctx, "dwarfdump --debug-info failed");
    size_t sz = 0;
    uint8_t *log = read_file("di.log", &sz);
    bool ok = log &&
              strstr((const char *)log, "DW_AT_linkage_name\t(\"l_ma_") == NULL &&
              strstr((const char *)log, "DW_AT_linkage_name\t(\"l_ow_") == NULL;
    if (!ok) fprintf(stderr, "found linker-private DW_AT_linkage_name in %s\n", obj_path);
    free(log);
    return check(ok, ctx, "no linker-private l_* DW_TAG_subprogram in object DWARF");
}

/* ---------- Multi-file Swift + C backtrace helper fixtures ---------- */

static const char types_swift[] =
    "@_silgen_name(\"dsym_probe_capture_bt\")\n"
    "func dsym_probe_capture_bt()\n"
    "\n"
    "struct Box<T> {\n"
    "    let value: T\n"
    "    init(_ value: T) {\n"
    "        self.value = value\n"
    "    }\n"
    "    @inline(never)\n"
    "    func map<U>(_ transform: (T) -> U) -> Box<U> {\n"
    "        return Box<U>(transform(value))\n"
    "    }\n"
    "}\n"
    "\n"
    "enum ProbeError: Error {\n"
    "    case negativeInput(Int)\n"
    "}\n"
    "\n"
    "@inline(never)\n"
    "func mightThrow(_ x: Int, trapNow: Bool) throws -> Int {\n"
    "    if trapNow {\n"
    "        fatalError(\"intentional dsym trap\")\n"
    "    }\n"
    "    if x < 0 {\n"
    "        throw ProbeError.negativeInput(x)\n"
    "    }\n"
    "    return x * 2\n"
    "}\n"
    "\n"
    "@inline(never)\n"
    "func captureInsideTypes(_ x: Int) -> Int {\n"
    "    let box = Box<Int>(x)\n"
    "    let mapped = box.map { value in\n"
    "        dsym_probe_capture_bt()\n"
    "        return value + 5\n"
    "    }\n"
    "    return mapped.value\n"
    "}\n";

static const char main_swift[] =
    "import Darwin\n"
    "\n"
    "@_silgen_name(\"dsym_probe_install_trap\")\n"
    "func dsym_probe_install_trap()\n"
    "\n"
    "@_silgen_name(\"dsym_probe_is_trap_mode\")\n"
    "func dsym_probe_is_trap_mode() -> Int32\n"
    "\n"
    "@inline(never)\n"
    "func innerLeaf(_ x: Int, trapNow: Bool) -> Int {\n"
    "    if trapNow {\n"
    "        do {\n"
    "            return try mightThrow(x, trapNow: true)\n"
    "        } catch {\n"
    "            return -99\n"
    "        }\n"
    "    }\n"
    "    return captureInsideTypes(x)\n"
    "}\n"
    "\n"
    "@inline(never)\n"
    "func middleCall(_ x: Int, trapNow: Bool) -> Int {\n"
    "    do {\n"
    "        let v = try mightThrow(x, trapNow: false)\n"
    "        return innerLeaf(v, trapNow: trapNow)\n"
    "    } catch {\n"
    "        return -1\n"
    "    }\n"
    "}\n"
    "\n"
    "dsym_probe_install_trap()\n"
    "let globalOk = middleCall(10, trapNow: false)\n"
    "var globalCaught = middleCall(-3, trapNow: false)\n"
    "if dsym_probe_is_trap_mode() != 0 {\n"
    "    let _ = middleCall(7, trapNow: true)\n"
    "}\n"
    "exit(Int32(globalOk == 25 && globalCaught == -1 ? 0 : 1))\n";

static const char bt_helper_c[] =
    "#define _DARWIN_C_SOURCE 1\n"
    "#include <crt_externs.h>\n"
    "#include <execinfo.h>\n"
    "#include <mach-o/dyld.h>\n"
    "#include <signal.h>\n"
    "#include <stdint.h>\n"
    "#include <stdio.h>\n"
    "#include <stdlib.h>\n"
    "#include <string.h>\n"
    "#include <unistd.h>\n"
    "\n"
    "static void write_str(const char *s) {\n"
    "    size_t n = strlen(s);\n"
    "    while (n) {\n"
    "        ssize_t w = write(STDOUT_FILENO, s, n);\n"
    "        if (w <= 0) break;\n"
    "        s += w; n -= (size_t)w;\n"
    "    }\n"
    "}\n"
    "\n"
    "static void write_hex(uint64_t v) {\n"
    "    char buf[20];\n"
    "    static const char d[] = \"0123456789abcdef\";\n"
    "    buf[0] = '0'; buf[1] = 'x';\n"
    "    int i = 15;\n"
    "    while (i > 0 && ((v >> (i * 4)) & 0xf) == 0) --i;\n"
    "    int p = 2;\n"
    "    for (; i >= 0; --i) buf[p++] = d[(v >> (i * 4)) & 0xf];\n"
    "    buf[p] = 0;\n"
    "    write_str(buf);\n"
    "}\n"
    "\n"
    "static void dump_frames(const char *tag, uint64_t fault_pc) {\n"
    "    const struct mach_header *hdr = _dyld_get_image_header(0);\n"
    "    uint64_t load = (uint64_t)(uintptr_t)hdr;\n"
    "    write_str(\"LOAD \"); write_hex(load); write_str(\"\\n\");\n"
    "    if (fault_pc) {\n"
    "        write_str(\"FAULT \"); write_hex(fault_pc); write_str(\"\\n\");\n"
    "    }\n"
    "    void *frames[64];\n"
    "    int count = backtrace(frames, 64);\n"
    "    for (int i = 0; i < count; ++i) {\n"
    "        write_str(tag); write_str(\" \");\n"
    "        write_hex((uint64_t)(uintptr_t)frames[i]);\n"
    "        write_str(\"\\n\");\n"
    "    }\n"
    "    char **syms = backtrace_symbols(frames, count);\n"
    "    if (syms) {\n"
    "        write_str(\"SYMS_OK\\n\");\n"
    "        free(syms);\n"
    "    }\n"
    "}\n"
    "\n"
    "static void trap_handler(int sig, siginfo_t *info, void *uap) {\n"
    "    (void)sig; (void)info;\n"
    "    uint64_t pc = 0;\n"
    "#if defined(__aarch64__) && defined(__APPLE__)\n"
    "    ucontext_t *uc = (ucontext_t *)uap;\n"
    "    if (uc && uc->uc_mcontext) pc = (uint64_t)uc->uc_mcontext->__ss.__pc;\n"
    "#else\n"
    "    (void)uap;\n"
    "#endif\n"
    "    dump_frames(\"TRAP_FRAME\", pc);\n"
    "    _exit(42);\n"
    "}\n"
    "\n"
    "void dsym_probe_install_trap(void) {\n"
    "    struct sigaction sa;\n"
    "    memset(&sa, 0, sizeof(sa));\n"
    "    sa.sa_sigaction = trap_handler;\n"
    "    sa.sa_flags = SA_SIGINFO;\n"
    "    sigemptyset(&sa.sa_mask);\n"
    "    sigaction(SIGTRAP, &sa, NULL);\n"
    "    sigaction(SIGILL, &sa, NULL);\n"
    "    sigaction(SIGABRT, &sa, NULL);\n"
    "}\n"
    "\n"
    "void dsym_probe_capture_bt(void) {\n"
    "    dump_frames(\"BT_FRAME\", 0);\n"
    "}\n"
    "\n"
    "int32_t dsym_probe_is_trap_mode(void) {\n"
    "    int argc = *_NSGetArgc();\n"
    "    char **argv = *_NSGetArgv();\n"
    "    for (int i = 1; i < argc; ++i)\n"
    "        if (!strcmp(argv[i], \"trap\")) return 1;\n"
    "    return 0;\n"
    "}\n";

/* ---------- Minimal rapid-ld -map parser for dsym_write() ---------- */

typedef struct MapEntry {
    uint32_t file;
    uint64_t addr, size;
    char *name;
} MapEntry;

typedef struct MapFile {
    uint32_t id;
    char *path;
} MapFile;

typedef struct LinkMap {
    MapFile *files;
    size_t file_count;
    MapEntry *entries;
    size_t entry_count;
} LinkMap;

static void free_link_map(LinkMap *m) {
    for (size_t i = 0; i < m->file_count; ++i) free(m->files[i].path);
    for (size_t i = 0; i < m->entry_count; ++i) free(m->entries[i].name);
    free(m->files);
    free(m->entries);
    *m = (LinkMap){0};
}

static bool parse_link_map(const char *path, LinkMap *out) {
    *out = (LinkMap){0};
    size_t sz = 0;
    char *text = (char *)read_file(path, &sz);
    if (!text) return false;
    enum { SEC_NONE, SEC_FILES, SEC_SYMS } sec = SEC_NONE;
    size_t fcap = 0, ecap = 0;
    char *line = text;
    while (*line) {
        char *nl = strchr(line, '\n');
        if (nl) *nl = 0;
        if (!strcmp(line, "# Object files:")) sec = SEC_FILES;
        else if (!strcmp(line, "# Symbols:")) sec = SEC_SYMS;
        else if (line[0] == '#') {
            if (!strncmp(line, "# Sections:", 11)) sec = SEC_NONE;
        } else if (sec == SEC_FILES && line[0] == '[') {
            char *rb = strchr(line, ']');
            if (rb) {
                uint32_t id = (uint32_t)strtoul(line + 1, NULL, 10);
                const char *p = rb + 1;
                while (*p == ' ' || *p == '\t') ++p;
                if (out->file_count == fcap) {
                    fcap = fcap ? fcap * 2 : 16;
                    out->files = realloc(out->files, fcap * sizeof(*out->files));
                }
                out->files[out->file_count++] = (MapFile){id, strdup(p)};
            }
        } else if (sec == SEC_SYMS && line[0] == '0') {
            char *end = NULL;
            uint64_t addr = strtoull(line, &end, 16);
            uint64_t size = end ? strtoull(end, &end, 16) : 0;
            while (end && (*end == ' ' || *end == '\t')) ++end;
            if (end && *end == '[') {
                uint32_t id = (uint32_t)strtoul(end + 1, &end, 10);
                if (end && *end == ']') ++end;
                while (end && (*end == ' ' || *end == '\t')) ++end;
                if (end && *end && size) {
                    if (out->entry_count == ecap) {
                        ecap = ecap ? ecap * 2 : 64;
                        out->entries = realloc(out->entries, ecap * sizeof(*out->entries));
                    }
                    out->entries[out->entry_count++] = (MapEntry){id, addr, size, strdup(end)};
                }
            }
        }
        if (!nl) break;
        line = nl + 1;
    }
    free(text);
    return out->file_count > 0 && out->entry_count > 0;
}

static int cmp_ds_map(const void *a, const void *b) {
    uint64_t x = ((const DsMapping *)a)->object_address;
    uint64_t y = ((const DsMapping *)b)->object_address;
    return (x > y) - (x < y);
}

static bool build_obj_map(const LinkMap *map, const char *obj_name, DsBytes obj,
                          DsMapping **out_maps, size_t *out_count) {
    *out_maps = NULL;
    *out_count = 0;
    uint32_t fid = UINT32_MAX;
    for (size_t i = 0; i < map->file_count; ++i) {
        if (!strcmp(map->files[i].path, obj_name)) { fid = map->files[i].id; break; }
    }
    if (fid == UINT32_MAX || obj.size < sizeof(struct mach_header_64)) return false;
    struct mach_header_64 h;
    memcpy(&h, obj.data, sizeof(h));
    struct symtab_command sym = {0};
    struct section_64 secs[128];
    uint32_t nsec = 0;
    size_t pos = sizeof(h);
    for (uint32_t i = 0; i < h.ncmds; ++i) {
        struct load_command lc;
        memcpy(&lc, obj.data + pos, sizeof(lc));
        if (lc.cmd == LC_SEGMENT_64) {
            struct segment_command_64 sc;
            memcpy(&sc, obj.data + pos, sizeof(sc));
            for (uint32_t j = 0; j < sc.nsects && nsec < 128; ++j)
                memcpy(&secs[nsec++], obj.data + pos + sizeof(sc) + (size_t)j * sizeof(secs[0]),
                       sizeof(secs[0]));
        } else if (lc.cmd == LC_SYMTAB) {
            memcpy(&sym, obj.data + pos, sizeof(sym));
        }
        pos += lc.cmdsize;
    }
    if (!sym.cmd || !sym.nsyms) return false;
    DsMapping *raw = calloc(sym.nsyms, sizeof(*raw));
    size_t count = 0;
    for (uint32_t i = 0; i < sym.nsyms; ++i) {
        struct nlist_64 nl;
        memcpy(&nl, obj.data + sym.symoff + (size_t)i * sizeof(nl), sizeof(nl));
        if ((nl.n_type & (N_STAB | N_TYPE)) != N_SECT || !nl.n_un.n_strx) continue;
        if (!nl.n_sect || nl.n_sect > nsec) continue;
        const struct section_64 *sec = &secs[nl.n_sect - 1];
        if (!strncmp(sec->segname, "__DWARF", 16)) continue;
        const char *name = (const char *)obj.data + sym.stroff + nl.n_un.n_strx;
        size_t matches = 0;
        const MapEntry *hit = NULL;
        for (size_t k = 0; k < map->entry_count; ++k) {
            if (map->entries[k].file == fid && !strcmp(map->entries[k].name, name)) {
                hit = &map->entries[k];
                ++matches;
            }
        }
        if (matches != 1 || !hit || nl.n_value < sec->addr) continue;
        uint64_t off = nl.n_value - sec->addr;
        if (hit->size > sec->size - off) continue;
        raw[count++] = (DsMapping){nl.n_value, hit->addr, hit->size};
    }
    qsort(raw, count, sizeof(*raw), cmp_ds_map);
    size_t out_n = 0;
    for (size_t i = 0; i < count; ++i) {
        if (out_n && raw[out_n - 1].object_address == raw[i].object_address &&
            raw[out_n - 1].linked_address == raw[i].linked_address &&
            raw[out_n - 1].size == raw[i].size)
            continue;
        if (out_n && raw[out_n - 1].object_address + raw[out_n - 1].size > raw[i].object_address)
            continue;
        raw[out_n++] = raw[i];
    }
    *out_maps = raw;
    *out_count = out_n;
    return out_n > 0;
}

static bool write_dsym_from_map(const char *ctx, const char *image_path, const char *map_path,
                                const char *bundle_path, const char *bundle_name,
                                const char *const *obj_paths, size_t obj_count) {
    LinkMap lm = {0};
    if (!check(parse_link_map(map_path, &lm), ctx, "parse link.map")) return false;
    size_t img_sz = 0;
    uint8_t *img = read_file(image_path, &img_sz);
    DsObject *objs = calloc(obj_count, sizeof(*objs));
    DsMapping **maps = calloc(obj_count, sizeof(*maps));
    uint8_t **raws = calloc(obj_count, sizeof(*raws));
    bool ok = img && objs && maps && raws;
    for (size_t i = 0; ok && i < obj_count; ++i) {
        size_t sz = 0;
        raws[i] = read_file(obj_paths[i], &sz);
        size_t mc = 0;
        ok = raws[i] && build_obj_map(&lm, obj_paths[i], (DsBytes){raws[i], sz}, &maps[i], &mc);
        objs[i] = (DsObject){.name = obj_paths[i], .object = {raws[i], sz}, .map = maps[i], .map_count = mc};
    }
    if (ok) {
        DsOptions opt = {.image = {img, img_sz}, .objects = objs, .object_count = obj_count};
        DsStatus st = dsym_write(&opt, bundle_path, bundle_name);
        if (st != DS_OK) {
            fprintf(stderr, "dsym_write(%s) failed: %s\n", bundle_path, dsym_status_string(st));
            ok = false;
        }
    }
    for (size_t i = 0; i < obj_count; ++i) { free(maps[i]); free(raws[i]); }
    free(maps); free(raws); free(objs); free(img);
    free_link_map(&lm);
    return check(ok, ctx, "dsym_write from rapid-ld link.map");
}

/* ---------- Backtrace & atos verification ---------- */

typedef struct BtCapture {
    char load[32];
    char fault[32];
    char frames[64][32];
    int frame_count;
    bool syms_ok;
} BtCapture;

static bool parse_bt_output(const char *path, const char *frame_tag, BtCapture *out) {
    *out = (BtCapture){0};
    size_t sz = 0;
    char *text = (char *)read_file(path, &sz);
    if (!text) return false;
    char *line = text;
    size_t tag_len = strlen(frame_tag);
    while (*line) {
        char *nl = strchr(line, '\n');
        if (nl) *nl = 0;
        if (!strncmp(line, "LOAD ", 5)) {
            snprintf(out->load, sizeof(out->load), "%s", line + 5);
        } else if (!strncmp(line, "FAULT ", 6)) {
            snprintf(out->fault, sizeof(out->fault), "%s", line + 6);
        } else if (!strncmp(line, frame_tag, tag_len) && line[tag_len] == ' ') {
            if (out->frame_count < 64)
                snprintf(out->frames[out->frame_count++], 32, "%s", line + tag_len + 1);
        } else if (!strcmp(line, "SYMS_OK")) {
            out->syms_ok = true;
        }
        if (!nl) break;
        line = nl + 1;
    }
    free(text);
    return out->load[0] != 0 && out->frame_count >= 3 && out->syms_ok;
}

static bool atos_symbolicate(const char *dsym, const char *load, const char *addr,
                             char *out, size_t cap) {
    char cmd[PATH_MAX + 128];
    int n = snprintf(cmd, sizeof(cmd), "atos -o '%s' -l %s %s", dsym, load, addr);
    if (n < 0 || (size_t)n >= sizeof(cmd)) return false;
    return read_line_from_cmd(cmd, out, cap);
}

static bool has_frame_match(const char *ctx, const char *dsym, const BtCapture *bt,
                            const char *sym_substr, const char *file_substr) {
    char line[1024];
    if (bt->fault[0] && atos_symbolicate(dsym, bt->load, bt->fault, line, sizeof(line))) {
        if (strstr(line, sym_substr) && strstr(line, file_substr) && !strstr(line, ":0)"))
            return true;
    }
    for (int i = 0; i < bt->frame_count; ++i) {
        if (!atos_symbolicate(dsym, bt->load, bt->frames[i], line, sizeof(line))) continue;
        if (strstr(line, sym_substr) && strstr(line, file_substr) && !strstr(line, ":0)"))
            return true;
    }
    fprintf(stderr, "Missing frame matching '%s' in '%s' via %s (load=%s, %d frames):\n",
            sym_substr, file_substr, dsym, bt->load, bt->frame_count);
    for (int i = 0; i < bt->frame_count; ++i) {
        if (atos_symbolicate(dsym, bt->load, bt->frames[i], line, sizeof(line)))
            fprintf(stderr, "  [%d] %s => %s\n", i, bt->frames[i], line);
    }
    return check(false, ctx, sym_substr);
}

static void check_atos_parity(const char *ctx, const char *dsym_a, const char *dsym_b,
                              const BtCapture *bt) {
    int matched = 0;
    for (int i = 0; i < bt->frame_count; ++i) {
        char a[1024], b[1024];
        if (!atos_symbolicate(dsym_a, bt->load, bt->frames[i], a, sizeof(a)) ||
            !atos_symbolicate(dsym_b, bt->load, bt->frames[i], b, sizeof(b))) {
            check(false, ctx, "atos invocation failed");
            return;
        }
        bool is_swift = strstr(a, "Types.swift:") || strstr(a, "main.swift:") ||
                        strstr(b, "Types.swift:") || strstr(b, "main.swift:");
        if (!is_swift) continue;
        ++matched;
        if (strcmp(a, b) != 0) {
            fprintf(stderr, "atos mismatch for %s:\n  dsymutil:  %s\n  dsym_emit: %s\n",
                    bt->frames[i], a, b);
            check(false, ctx, "dsymutil and dsym_emit atos output differ");
            return;
        }
    }
    check(matched >= 3, ctx, "expected >= 3 Swift frames matching between dsymutil and dsym_emit");
}

static void test_opt_level(const char *opt_flag, const char *tag) {
    char ctx[128], cmd[4096];
    char types_o[64], main_o[64], map_json[64];
    snprintf(types_o, sizeof(types_o), "Types_%s.o", tag);
    snprintf(main_o, sizeof(main_o), "main_%s.o", tag);
    snprintf(map_json, sizeof(map_json), "ofm_%s.json", tag);
    snprintf(ctx, sizeof(ctx), "%s compile", tag);

    char ofm[256];
    snprintf(ofm, sizeof(ofm),
             "{\"Types.swift\":{\"object\":\"%s\"},\"main.swift\":{\"object\":\"%s\"}}\n",
             types_o, main_o);
    if (!check(write_file(map_json, ofm), ctx, "write output file map")) return;

    snprintf(cmd, sizeof(cmd),
             "'%s' --sdk-image '%s' -g %s -module-name DsymProbe -target arm64-apple-macosx15.0 "
             "-sdk '%s' -emit-object -output-file-map '%s' Types.swift main.swift > compile_%s.log 2>&1",
             g_rapidc, g_sdk_image, opt_flag, g_sdk_path, map_json, tag);
    if (!check(run_cmd(cmd) == 0, ctx, "rapidc_v6 -g compilation failed")) {
        char log_path[64];
        snprintf(log_path, sizeof(log_path), "compile_%s.log", tag);
        size_t sz = 0;
        uint8_t *log = read_file(log_path, &sz);
        if (log) { fprintf(stderr, "%s\n", (const char *)log); free(log); }
        return;
    }

    snprintf(ctx, sizeof(ctx), "%s object dwarf", tag);
    verify_dwarf(ctx, types_o);
    verify_dwarf(ctx, main_o);
    verify_no_linker_private_subprograms(ctx, types_o);
    verify_no_linker_private_subprograms(ctx, main_o);

    /* ---- 1. rapid-ld path (compact unwind enabled, NO -no_compact_unwind) ---- */
    char rld_exe[64], rld_map[64], rld_dsym[96], rld_bt_log[64], rld_trap_log[64];
    snprintf(rld_exe, sizeof(rld_exe), "probe_rld_%s", tag);
    snprintf(rld_map, sizeof(rld_map), "link_rld_%s.map", tag);
    snprintf(rld_dsym, sizeof(rld_dsym), "probe_rld_%s.dSYM", tag);
    snprintf(rld_bt_log, sizeof(rld_bt_log), "bt_rld_%s.log", tag);
    snprintf(rld_trap_log, sizeof(rld_trap_log), "trap_rld_%s.log", tag);

    snprintf(ctx, sizeof(ctx), "%s rapid-ld", tag);
    snprintf(cmd, sizeof(cmd),
             "'%s' -arch arm64 -platform_version macos 15.0 15.0 -syslibroot '%s' "
             "-L'%s/usr/lib/swift' -L/usr/lib/swift -lSystem -lswiftCore -lswiftDarwin "
             "-lswift_Concurrency -lobjc -map '%s' '%s' '%s' bt_helper.o -o '%s' > rld_%s.log 2>&1",
             g_rapid_ld, g_sdk_path, g_sdk_path, rld_map, types_o, main_o, rld_exe, tag);
    if (check(run_cmd(cmd) == 0, ctx, "rapid-ld link failed")) {
        check(has_section(rld_exe, "__TEXT", "__unwind_info"), ctx, "missing __TEXT,__unwind_info");
        snprintf(cmd, sizeof(cmd),
                 "codesign --verify --strict '%s' && dyld_info -validate_only '%s' > /dev/null",
                 rld_exe, rld_exe);
        check(run_cmd(cmd) == 0, ctx, "codesign or dyld_info validation failed");

        const char *obj_list[] = {types_o, main_o};
        if (write_dsym_from_map(ctx, rld_exe, rld_map, rld_dsym, rld_exe, obj_list, 2)) {
            verify_dwarf(ctx, rld_dsym);
            char u_exe[64], u_dsym[64];
            check(read_uuid(rld_exe, u_exe, sizeof(u_exe)) &&
                  read_uuid(rld_dsym, u_dsym, sizeof(u_dsym)) &&
                  !strcmp(u_exe, u_dsym),
                  ctx, "UUID mismatch between rapid-ld executable and dSYM");

            /* Live backtrace() run through __TEXT,__unwind_info */
            snprintf(cmd, sizeof(cmd), "./'%s' > '%s' 2>&1", rld_exe, rld_bt_log);
            check(run_cmd(cmd) == 0, ctx, "rapid-ld executable bt run failed");
            BtCapture bt;
            if (check(parse_bt_output(rld_bt_log, "BT_FRAME", &bt), ctx, "parse BT frames")) {
                check(has_frame_match(ctx, rld_dsym, &bt, "captureInsideTypes", "Types.swift"),
                      ctx, "resolve captureInsideTypes in Types.swift");
                check(has_frame_match(ctx, rld_dsym, &bt, "Box.map", "Types.swift"),
                      ctx, "resolve Box.map in Types.swift");
                check(has_frame_match(ctx, rld_dsym, &bt, "innerLeaf", "main.swift"),
                      ctx, "resolve innerLeaf in main.swift");
                check(has_frame_match(ctx, rld_dsym, &bt, "middleCall", "main.swift"),
                      ctx, "resolve middleCall in main.swift");
            }

            /* Intentional fatalError() trap run through __TEXT,__unwind_info */
            snprintf(cmd, sizeof(cmd), "./'%s' trap > '%s' 2>&1", rld_exe, rld_trap_log);
            int trc = run_cmd(cmd);
            check(trc == 42, ctx, "rapid-ld fatalError trap handler did not exit 42");
            BtCapture tbt;
            if (check(parse_bt_output(rld_trap_log, "TRAP_FRAME", &tbt), ctx, "parse TRAP frames")) {
                check(has_frame_match(ctx, rld_dsym, &tbt, "mightThrow", "Types.swift"),
                      ctx, "resolve mightThrow in Types.swift on trap");
                check(has_frame_match(ctx, rld_dsym, &tbt, "innerLeaf", "main.swift"),
                      ctx, "resolve innerLeaf in main.swift on trap");
                check(has_frame_match(ctx, rld_dsym, &tbt, "middleCall", "main.swift"),
                      ctx, "resolve middleCall in main.swift on trap");
            }
        }
    }

    /* ---- 2. Apple ld path (N_OSO debug map: dsymutil vs dsym_emit) ---- */
    char ld_exe[64], ld_dsymutil[96], ld_ours[96], ld_bt_log[64], ld_trap_log[64];
    snprintf(ld_exe, sizeof(ld_exe), "probe_ld_%s", tag);
    snprintf(ld_dsymutil, sizeof(ld_dsymutil), "probe_ld_%s.dsymutil.dSYM", tag);
    snprintf(ld_ours, sizeof(ld_ours), "probe_ld_%s.ours.dSYM", tag);
    snprintf(ld_bt_log, sizeof(ld_bt_log), "bt_ld_%s.log", tag);
    snprintf(ld_trap_log, sizeof(ld_trap_log), "trap_ld_%s.log", tag);

    snprintf(ctx, sizeof(ctx), "%s apple-ld", tag);
    snprintf(cmd, sizeof(cmd),
             "'%s' -arch arm64 -platform_version macos 15.0 15.0 -syslibroot '%s' "
             "-L'%s/usr/lib/swift' -L/usr/lib/swift -lSystem -lswiftCore -lswiftDarwin "
             "-lswift_Concurrency -lobjc '%s' '%s' bt_helper.o -o '%s' 2>&1",
             g_apple_ld, g_sdk_path, g_sdk_path, types_o, main_o, ld_exe);
    if (!check(run_cmd(cmd) == 0, ctx, "apple ld link failed")) return;

    snprintf(cmd, sizeof(cmd), "dsymutil '%s' -o '%s' > dsymutil_%s.log 2>&1", ld_exe, ld_dsymutil, tag);
    if (!check(run_cmd(cmd) == 0, ctx, "dsymutil failed")) return;

    DsStatus ds = dsym_emit(ld_exe, ld_ours);
    if (ds != DS_OK) fprintf(stderr, "dsym_emit(%s) failed: %s\n", ld_exe, dsym_status_string(ds));
    if (!check(ds == DS_OK, ctx, "dsym_emit failed on N_OSO debug map")) return;

    verify_dwarf(ctx, ld_dsymutil);
    verify_dwarf(ctx, ld_ours);

    char u_exe[64], u_du[64], u_ours[64];
    check(read_uuid(ld_exe, u_exe, sizeof(u_exe)) &&
          read_uuid(ld_dsymutil, u_du, sizeof(u_du)) &&
          read_uuid(ld_ours, u_ours, sizeof(u_ours)) &&
          !strcmp(u_exe, u_du) && !strcmp(u_exe, u_ours),
          ctx, "UUID mismatch across exe, dsymutil dSYM, and dsym_emit dSYM");

    snprintf(cmd, sizeof(cmd), "./'%s' > '%s' 2>&1", ld_exe, ld_bt_log);
    check(run_cmd(cmd) == 0, ctx, "apple-ld bt run failed");
    BtCapture bt;
    if (check(parse_bt_output(ld_bt_log, "BT_FRAME", &bt), ctx, "parse apple-ld BT frames")) {
        check(has_frame_match(ctx, ld_dsymutil, &bt, "captureInsideTypes", "Types.swift"),
              ctx, "dsymutil captureInsideTypes");
        check(has_frame_match(ctx, ld_ours, &bt, "captureInsideTypes", "Types.swift"),
              ctx, "dsym_emit captureInsideTypes");
        check(has_frame_match(ctx, ld_dsymutil, &bt, "middleCall", "main.swift"),
              ctx, "dsymutil middleCall");
        check(has_frame_match(ctx, ld_ours, &bt, "middleCall", "main.swift"),
              ctx, "dsym_emit middleCall");
        check_atos_parity(ctx, ld_dsymutil, ld_ours, &bt);
    }

    snprintf(cmd, sizeof(cmd), "./'%s' trap > '%s' 2>&1", ld_exe, ld_trap_log);
    check(run_cmd(cmd) == 42, ctx, "apple-ld fatalError trap handler did not exit 42");
    BtCapture tbt;
    if (check(parse_bt_output(ld_trap_log, "TRAP_FRAME", &tbt), ctx, "parse apple-ld TRAP frames")) {
        check(has_frame_match(ctx, ld_dsymutil, &tbt, "mightThrow", "Types.swift"),
              ctx, "dsymutil mightThrow on trap");
        check(has_frame_match(ctx, ld_ours, &tbt, "mightThrow", "Types.swift"),
              ctx, "dsym_emit mightThrow on trap");
        check_atos_parity(ctx, ld_dsymutil, ld_ours, &tbt);
    }
}

int main(int argc, char **argv) {
    if (argc != 4) {
        fprintf(stderr, "usage: %s <rapidc_v6> <rapid-ld> <sdk-image>\n", argv[0]);
        return 2;
    }
    if (!realpath(argv[1], g_rapidc) || !realpath(argv[2], g_rapid_ld) ||
        !realpath(argv[3], g_sdk_image)) {
        perror("realpath");
        return 1;
    }
    if (!read_line_from_cmd("xcrun --sdk macosx --show-sdk-path", g_sdk_path, sizeof(g_sdk_path)) ||
        !read_line_from_cmd("xcrun -f ld", g_apple_ld, sizeof(g_apple_ld))) {
        fprintf(stderr, "failed to locate macOS SDK or platform ld\n");
        return 1;
    }

    char cwd[PATH_MAX];
    char work[] = "/tmp/ci5-dsym.XXXXXX";
    if (!getcwd(cwd, sizeof(cwd)) || !mkdtemp(work) || chdir(work)) {
        perror("mkdtemp/chdir");
        return 1;
    }

    if (check(write_file("Types.swift", types_swift) &&
              write_file("main.swift", main_swift) &&
              write_file("bt_helper.c", bt_helper_c),
              "setup", "write fixture sources")) {
        char cmd[PATH_MAX + 256];
        snprintf(cmd, sizeof(cmd),
                 "xcrun clang -std=c11 -O1 -arch arm64 -mmacosx-version-min=15.0 "
                 "-c bt_helper.c -o bt_helper.o");
        if (check(run_cmd(cmd) == 0, "setup", "compile bt_helper.c")) {
            test_opt_level("-Onone", "none");
            test_opt_level("-O", "opt");
        }
    }

    if (chdir(cwd) == 0) {
        char rm[PATH_MAX + 32];
        snprintf(rm, sizeof(rm), "rm -rf '%s'", work);
        (void)run_cmd(rm);
    }
    printf("%u checks, %u failures\n", checks, failures);
    return failures ? 1 : 0;
}
