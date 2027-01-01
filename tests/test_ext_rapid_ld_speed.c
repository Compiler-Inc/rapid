#define _DARWIN_C_SOURCE 1
#define _POSIX_C_SOURCE 200809L
#include "../linker/codesign.h"
#include "../linker/macho_archive.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

/* All offsets are in a little-endian, thin MH_OBJECT. */
enum {
    SEG = 32, SEC = SEG + 72, BUILD = SEC + 80, SYM = BUILD + 24,
    DYN = SYM + 24, CODE = DYN + 80, STR_BYTES = 32, CASE_COUNT = 97
};
#define IDENTIFIER "org.example.link"
#define ARCHIVE "libParts.a"
#define LIST "inputs.list"
#define IMAGE "result"

static void put32(uint8_t *p, uint32_t value) {
    for (unsigned i = 0; i < 4; ++i) p[i] = (uint8_t)(value >> (8 * i));
}

static uint32_t get32(const uint8_t *p) {
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static uint64_t get64(const uint8_t *p) {
    return get32(p) | (uint64_t)get32(p + 4) << 32;
}

static uint32_t marker(unsigned index) {
    return UINT32_C(0x52800010) | ((index & 65535u) << 5); /* mov w16, #index */
}

static void symbol(uint8_t *entry, uint8_t *strings, unsigned index, bool defined) {
    uint32_t offset = defined ? 2 : 17;
    put32(entry, offset);
    entry[4] = defined ? 0x0f : 1;
    entry[5] = defined ? 1 : 0;
    if (!index) memcpy(strings + offset, "_main", 6);
    else snprintf((char *)strings + offset, STR_BYTES - offset, "_p%u", index);
}

/* Each object marks its own ordinal then tail-calls the next definition.
 * Padding stays in the same atom to exercise parallel section copying. */
static MaBytes object(uint8_t *p, unsigned index, unsigned count, uint32_t text) {
    bool branch = index + 1 < count;
    uint32_t reloc = CODE + text, symbols = reloc + (branch ? 8 : 0);
    uint32_t strings = symbols + (branch ? 32 : 16);
    put32(p, 0xfeedfacfu);
    put32(p + 4, MA_CPU_ARM64);
    put32(p + 12, 1);
    put32(p + 16, 4);
    put32(p + 20, CODE - 32);
    put32(p + 24, 0x2000); /* MH_SUBSECTIONS_VIA_SYMBOLS */

    put32(p + SEG, 0x19);
    put32(p + SEG + 4, 152);
    put32(p + SEG + 32, text);
    put32(p + SEG + 40, CODE);
    put32(p + SEG + 48, text);
    put32(p + SEG + 56, 7);
    put32(p + SEG + 60, 7);
    put32(p + SEG + 64, 1);
    memcpy(p + SEC, "__text", 6);
    memcpy(p + SEC + 16, "__TEXT", 6);
    put32(p + SEC + 40, text);
    put32(p + SEC + 48, CODE);
    put32(p + SEC + 52, 2);
    put32(p + SEC + 64, 0x80000400u);

    put32(p + BUILD, 0x32);
    put32(p + BUILD + 4, 24);
    put32(p + BUILD + 8, 1);
    put32(p + BUILD + 12, 14u << 16);
    put32(p + BUILD + 16, 15u << 16);
    put32(p + SYM, 2);
    put32(p + SYM + 4, 24);
    put32(p + SYM + 8, symbols);
    put32(p + SYM + 12, branch ? 2 : 1);
    put32(p + SYM + 16, strings);
    put32(p + SYM + 20, STR_BYTES);
    put32(p + DYN, 0x0b);
    put32(p + DYN + 4, 80);
    put32(p + DYN + 20, 1);
    put32(p + DYN + 24, 1);
    put32(p + DYN + 28, branch);
    p[strings] = ' ';
    symbol(p + symbols, p + strings, index, true);

    for (uint32_t offset = 0; offset < text; offset += 4)
        put32(p + CODE + offset, 0xd503201fu); /* nop */
    put32(p + CODE, marker(index));
    if (branch) {
        put32(p + CODE + 4, 0x14000000);
        put32(p + SEC + 56, reloc);
        put32(p + SEC + 60, 1);
        put32(p + reloc, 4);
        put32(p + reloc + 4, 0x2d000001); /* external BRANCH26 to symbol 1 */
        symbol(p + symbols + 16, p + strings, index + 1, false);
    } else {
        put32(p + CODE + 4, 0x52800540); /* mov w0, #42 */
        put32(p + CODE + 8, 0xd65f03c0u);
    }
    return (MaBytes){p, strings + STR_BYTES};
}

static void filename(char name[24], unsigned index) {
    if (index) snprintf(name, 24, "p%u.o", index);
    else memcpy(name, "main.o", 7);
}

static bool write_file(const char *name, const void *data, size_t size) {
    FILE *file = fopen(name, "wbx");
    if (!file) return false;
    bool ok = fwrite(data, 1, size, file) == size;
    return !fclose(file) && ok;
}

static bool write_archive(const char *path, const MaMember *members, size_t count, size_t *length) {
    uint8_t *data = NULL;
    size_t size = 0;
    MaStatus status = ma_archive_build(members, count, MA_INDEX_SORTED, &data, &size);
    if (status != MA_OK) fprintf(stderr, "%s: %s\n", path, ma_status_string(status));
    bool ok = status == MA_OK && write_file(path, data, size);
    free(data);
    if (length) *length = size;
    return ok;
}

/* Keep the duplicate inputs above the parallel symbol merge threshold. */
enum { SPLIT = 9, CHOICE_TEXT = 4096, CHOICE_SIZE = CODE + CHOICE_TEXT + 16 + STR_BYTES };
static const char *const variants[] = {"first.o", "early.o", "late.o", "other.o", "last.o"};

/* Losing definitions return 13 immediately. Even an otherwise valid
 * signed executable will fail the branch walk if any loser was selected. */
static MaMember candidate(uint8_t *data, unsigned slot, unsigned index, bool weak) {
    MaBytes bytes = object(data, index, index + 1, CHOICE_TEXT);
    if (weak) {
        put32(data + 24, 0xa000); /* MH_WEAK_DEFINES | MH_SUBSECTIONS_VIA_SYMBOLS */
        data[get32(data + SYM + 8) + 6] = 0x80; /* N_WEAK_DEF */
    }
    if (slot) put32(data + CODE + 4, 0x52800000u | (13u << 5));
    return (MaMember){variants[slot], bytes, 0};
}

static bool choices(const MaMember *parts) {
    /* The original members are p96 through p1. Replace p96 with two
     * weak definitions. Put an early weak before strong p95 and a late weak
     * after strong p94. The strong duplicate of p92 is only for the split
     * libraries, where nothing may load it. */
    uint8_t storage[5][CHOICE_SIZE] = {{0}};
    MaMember input[CASE_COUNT + 3];
    input[0] = candidate(storage[0], 0, 96, true);
    input[1] = candidate(storage[1], 1, 95, true);
    memcpy(input + 2, parts + 1, (CASE_COUNT - 2) * sizeof(*parts));
    input[CASE_COUNT] = candidate(storage[2], 2, 96, true);
    input[CASE_COUNT + 1] = candidate(storage[3], 3, 94, true);
    input[CASE_COUNT + 2] = candidate(storage[4], 4, 92, false);
    FILE *list = fopen("choices.list", "wx");
    if (!list) return false;
    bool ok = fputs("main.o\n", list) >= 0;
    for (size_t i = 0; i < CASE_COUNT + 2 && ok; ++i) {
        const MaMember *m = input + i;
        if (i < 2 || i >= CASE_COUNT) ok = write_file(m->name, m->bytes.data, m->bytes.size);
        if (ok) ok = fprintf(list, "%s\n", m->name) > 0;
    }
    if (fclose(list) || !ok || !write_archive("choices.a", input, CASE_COUNT + 2, NULL)) return false;

    /* Each tail call crosses into another archive. A competing definition
     * in the last library must not shadow the earlier p92. */
    list = fopen("split.list", "wx");
    if (!list) return false;
    ok = fputs("main.o\n", list) >= 0;
    for (unsigned i = 0; i < SPLIT && ok; ++i) {
        MaMember group[CASE_COUNT / SPLIT + 2];
        size_t n = 0;
        for (unsigned j = i; j < CASE_COUNT - 1; j += SPLIT) group[n++] = parts[j];
        if (i == SPLIT - 1) group[n++] = input[CASE_COUNT + 2];
        char name[16];
        snprintf(name, sizeof(name), "a%u.a", i);
        ok = write_archive(name, group, n, NULL) && fprintf(list, "%s\n", name) > 0;
    }
    return !fclose(list) && ok;
}

static bool generate(unsigned count, bool suite) {
    char root[PATH_MAX];
    if (!getcwd(root, sizeof(root)) || strpbrk(root, "\r\n")) return false;
    /* Cross the 1 MiB parallel threshold without making the large set
     * unnecessarily expensive to create. */
    uint32_t text = 128;
    if (count > 16 && count <= 8192) text = ((1048576u / count) + 16u) & ~15u;
    size_t stride = CODE + text + 8 + 32 + STR_BYTES;
    uint8_t *data = calloc(count, stride);
    MaMember *members = calloc(count, sizeof(*members));
    char (*names)[24] = calloc(count, sizeof(*names));
    FILE *list = fopen(LIST, "wx");
    bool ok = data && members && names && list;
    for (unsigned i = 0; i < count && ok; ++i) {
        /* Reversing the non-entry objects exercises backward branches.
         * The archive's lazy extraction follows dependency order instead. */
        unsigned index = i ? count - i : 0;
        filename(names[i], index);
        MaBytes bytes = object(data + stride * i, index, count, text);
        members[i] = (MaMember){names[i], bytes, 0};
        ok = write_file(names[i], bytes.data, bytes.size) &&
             fprintf(list, "%s/%s\n", root, names[i]) > 0;
    }
    if (list && fclose(list)) ok = false;
    size_t length = 0;
    if (ok) ok = write_archive(ARCHIVE, members + 1, count - 1, &length);
    if (ok && suite) ok = count == CASE_COUNT && choices(members + 1);
    free(data);
    free(members);
    free(names);
    if (ok) printf("objects=%u text_bytes=%zu archive_bytes=%zu\n", count, (size_t)count * text, length);
    return ok;
}

/* Independently decode the relocated branches starting at LC_MAIN. */
static bool check_chain(const uint8_t *data, size_t size, unsigned count, unsigned answer) {
    if (size < 32 || get32(data) != 0xfeedfacfu || get32(data + 4) != MA_CPU_ARM64 ||
        get32(data + 12) != 2 || get32(data + 20) > size - 32) return false;
    size_t pos = 32, end = 32 + (size_t)get32(data + 20), start = 0, limit = 0;
    uint64_t entry = UINT64_MAX;
    bool has_uuid = false;
    for (uint32_t n = get32(data + 16); n; --n) {
        if (end - pos < 8) return false;
        const uint8_t *cmd = data + pos;
        size_t len = get32(cmd + 4);
        if (len < 8 || len > end - pos) return false;
        if (get32(cmd) == 0x80000028u && len == 24) entry = get64(cmd + 8);
        if (get32(cmd) == 0x1b && len == 24) has_uuid = true;
        if (get32(cmd) == 0x19 && len >= 72) {
            uint32_t sections = get32(cmd + 64);
            if (sections > (len - 72) / 80) return false;
            for (size_t i = 0; i < sections; ++i) {
                const uint8_t *s = cmd + 72 + i * 80;
                if (memcmp(s, "__text\0", 7) || memcmp(s + 16, "__TEXT\0", 7)) continue;
                start = get32(s + 48);
                uint64_t bytes = get64(s + 40);
                if (start > size || bytes > size - start) return false;
                limit = start + (size_t)bytes;
            }
        }
        pos += len;
    }
    if (pos != end || !has_uuid || entry >= limit || limit > INT32_MAX) return false;
    int64_t pc = (int64_t)entry;
    for (unsigned i = 0; i < count; ++i) {
        if (pc < (int64_t)start || pc + 12 > (int64_t)limit || pc % 4) return false;
        if (get32(data + pc) != marker(i)) return false;
        uint32_t instruction = get32(data + pc + 4);
        if (i + 1 == count)
            return instruction == (0x52800000u | (answer << 5)) && get32(data + pc + 8) == 0xd65f03c0u;
        if ((instruction & 0xfc000000u) != 0x14000000) return false;
        int64_t offset = instruction & 0x03ffffff;
        if (offset & 0x02000000) offset -= 0x04000000;
        pc += 4 + 4 * offset;
    }
    return false;
}

static uint8_t *read_file(const char *path, size_t *size) {
    FILE *file = fopen(path, "rb");
    if (!file) return NULL;
    long length = fseek(file, 0, SEEK_END) ? -1 : ftell(file);
    uint8_t *data = NULL;
    if (length > 0 && !fseek(file, 0, SEEK_SET)) {
        *size = (size_t)length;
        data = malloc(*size + 1);
        if (data) data[*size] = 0;
        if (data && fread(data, 1, *size, file) != *size) {
            free(data);
            data = NULL;
        }
    }
    fclose(file);
    return data;
}

enum Mode { FILES, LAZY, FORCE, DUPLICATES, FORCE_DUPLICATES, SPLIT_LIBS, MODE_COUNT };

#define STATS "stats.txt"
static int invoke_log(char *const args[], bool capture) {
    pid_t child = fork();
    if (child < 0) return -1;
    if (!child) {
        alarm(5);
        if (capture) {
            int fd = open(STATS, O_WRONLY | O_CREAT | O_TRUNC, 0600);
            if (fd < 0 || dup2(fd, STDERR_FILENO) < 0) _exit(127);
            if (fd != STDERR_FILENO) close(fd);
        }
        execv(args[0], args);
        _exit(127);
    }
    int status = 0;
    pid_t result;
    do { result = waitpid(child, &status, 0); } while (result < 0 && errno == EINTR);
    return result == child && WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

static int invoke(char *const args[]) { return invoke_log(args, false); }

static bool run_link(char *tool, enum Mode mode, unsigned jobs) {
    char threads[16];
    snprintf(threads, sizeof(threads), "-j%u", jobs);
    char *args[] = {tool, threads, "-arch", "arm64", "-platform_version", "macos", "14.0", "15.0",
                    "-dead_strip", "-uuid", "--identifier", IDENTIFIER, "-o", IMAGE,
                    NULL, NULL, NULL, NULL};
    size_t next = sizeof(args) / sizeof(args[0]) - 4;
    if (mode == FILES || mode == DUPLICATES || mode == SPLIT_LIBS) {
        args[next++] = "-filelist";
        args[next] = mode == FILES ? LIST : mode == DUPLICATES ? "choices.list" : "split.list";
    } else {
        args[next++] = "main.o";
        if (mode != LAZY) args[next++] = "-force_load";
        args[next] = mode == FORCE_DUPLICATES ? "choices.a" : ARCHIVE;
    }
    if (unlink(IMAGE) && errno != ENOENT) return false;
    return invoke(args) == 0;
}

static bool compare(char *tool, enum Mode mode, unsigned max_jobs) {
    static const char *const names[] = {"filelist", "lazy", "force", "duplicates", "force-duplicates", "split"};
    uint8_t *baseline = NULL;
    size_t length = 0;
    bool ok = true;
    for (unsigned j = 1; j <= max_jobs + 1; ++j) {
        unsigned jobs = j <= max_jobs ? j : max_jobs;
        size_t size = 0;
        uint8_t *data = run_link(tool, mode, jobs) ? read_file(IMAGE, &size) : NULL;
        CsInfo info = {0};
        ok = data && check_chain(data, size, CASE_COUNT, 42) &&
             cs_verify_macho((CsBytes){data, size}, (CsBytes){0}, &info) == CS_OK &&
             info.identifier && !strcmp(info.identifier, IDENTIFIER);
        if (!ok) fprintf(stderr, "%s -j%u: failed link, branch chain or signature\n", names[mode], jobs);
        else if (baseline) {
            ok = size == length && !memcmp(data, baseline, size);
            if (!ok) fprintf(stderr, "%s -j%u: bytes differ from -j1\n", names[mode], jobs);
        } else {
            baseline = data;
            length = size;
            data = NULL;
        }
        free(data);
        if (!ok) break;
    }
    free(baseline);
    if (ok) printf("%s: %u identical verified links, %zu bytes\n", names[mode], max_jobs + 1, length);
    return ok;
}

static bool remove_file(const char *path) {
    return !unlink(path) || errno == ENOENT;
}

static bool rejected(int status) {
    return status == 2 || status == 3;
}

static bool unchanged(const char *path, MaBytes before) {
    size_t size = 0;
    uint8_t *data = read_file(path, &size);
    bool ok = data && size == before.size && !memcmp(data, before.data, size);
    free(data);
    return ok;
}

static bool archive_once(void) {
    size_t size = 0;
    char *map = (char *)read_file("aliases.map", &size);
    bool ok = map && size;
    for (unsigned i = 1; i < CASE_COUNT && ok; ++i) {
        char label[32];
        snprintf(label, sizeof(label), "(p%u.o)", i);
        const char *first = strstr(map, label);
        ok = first && !strstr(first + 1, label);
        if (!ok) fprintf(stderr, "expected one extraction of %s\n", label);
    }
    free(map);
    return ok;
}

static bool regressions(char *tool, unsigned jobs) {
    char threads[16];
    snprintf(threads, sizeof(threads), "-j%u", jobs);
#define LINK(...) invoke((char *[]){tool, threads, "-arch", "arm64", "-platform_version", \
                                   "macos", "14.0", "15.0", __VA_ARGS__, NULL})
    uint8_t data[CODE + 128 + 16 + STR_BYTES] = {0};
    MaBytes entry = object(data, 0, 1, 128);
    if (!write_file("entry.o", data, entry.size) || link("entry.o", "hard.o") ||
        symlink("entry.o", "soft.o")) return false;
    char *aliases[] = {"entry.o", "./entry.o"};
    for (size_t i = 0; i < sizeof(aliases) / sizeof(aliases[0]); ++i) {
        if (!rejected(LINK("-o", aliases[i], "entry.o")) || !unchanged("entry.o", entry)) {
            fprintf(stderr, "output alias was not rejected safely: %s\n", aliases[i]);
            return false;
        }
    }
    /* Replacing another name of the input leaves the input itself alone. */
    if (LINK("-o", "hard.o", "entry.o") || LINK("-o", "soft.o", "entry.o") ||
        !unchanged("entry.o", entry) || unchanged("hard.o", entry) || unchanged("soft.o", entry) ||
        !remove_file("hard.o") || link("entry.o", "hard.o")) {
        fprintf(stderr, "a second name of an input is not usable as the output\n");
        return false;
    }

    /* The entry references none of these objects. Force-loading must
     * select each member once across all spellings of the same file. */
    if (link(ARCHIVE, "hard.a") || symlink(ARCHIVE, "soft.a") || !remove_file(IMAGE) ||
        LINK("-o", IMAGE, "-map", "aliases.map", "entry.o", "hard.a", "soft.a",
             "-force_load", ARCHIVE) != 0 || !archive_once()) return false;

#undef LINK
    puts("output aliases and archive identity verified");
    return true;
}

/* Small objects for the symbol, section and archive rules. A zero record
 * ends each list, and symbols are ordered local, defined, undefined. */
typedef struct Part {
    const char *segment, *section;
    uint32_t flags, align;
    uint64_t size;
    const uint32_t *words; /* NULL means zeros */
} Part;

typedef struct Name {
    const char *name;
    uint8_t type, part;
    uint16_t desc;
    uint64_t value; /* offset in the part, or the absolute value or size */
} Name;

typedef struct Fix {
    uint32_t record, at, part; /* the part that holds it, from one */
} Fix;

typedef struct Unit {
    const char *path;
    const Part *parts;
    const Name *names;
    const Fix *fixes;
} Unit;

enum {
    LOCAL = 0x0e, GLOBAL = 0x0f, HIDDEN = 0x1f, UNDEFINED = 0x01, ABSOLUTE = 0x03, HIDDEN_ABS = 0x13,
    WEAK_REF = 0x40, WEAK_DEF = 0x80, CODE_FLAGS = (int)0x80000400u, UNIT_BYTES = 1 << 17
};
#define FIX(symbol, pcrel, length, external, type) \
    ((uint32_t)(symbol) | (uint32_t)(pcrel) << 24 | (uint32_t)(length) << 25 | \
     (uint32_t)(external) << 27 | (uint32_t)(type) << 28)
#define POINTER(symbol) FIX(symbol, 0, 3, 1, 0)
#define BRANCH(symbol) FIX(symbol, 1, 2, 1, 2)
#define PAGE(symbol) FIX(symbol, 1, 2, 1, 3)
#define PAGEOFF(symbol) FIX(symbol, 0, 2, 1, 4)
#define GOT_PAGE(symbol) FIX(symbol, 1, 2, 1, 5)
#define GOT_PAGEOFF(symbol) FIX(symbol, 0, 2, 1, 6)
#define ADDEND(value) FIX(value, 0, 2, 0, 10)
#define PARTS(...) (const Part[]){__VA_ARGS__, {0}}
#define NAMES(...) (const Name[]){__VA_ARGS__, {0}}
#define FIXES(...) (const Fix[]){__VA_ARGS__, {0}}
#define WORDS(...) sizeof((const uint32_t[]){__VA_ARGS__}), (const uint32_t[]){__VA_ARGS__}
#define TEXT_PART(...) {"__TEXT", "__text", (uint32_t)CODE_FLAGS, 2, WORDS(__VA_ARGS__)}
#define DATA_PART(...) {"__DATA", "__data", 0, 3, WORDS(__VA_ARGS__)}
#define RETURN(value) (0x52800000u | (uint32_t)(value) << 5), 0xd65f03c0u

static MaBytes unit_object(uint8_t *p, const Unit *unit) {
    size_t parts = 0, names = 0, fixes = 0, count[3] = {0};
    while (unit->parts[parts].segment) ++parts;
    while (unit->names && unit->names[names].name) {
        uint8_t type = unit->names[names++].type;
        ++count[type == LOCAL ? 0 : type == UNDEFINED ? 2 : 1];
    }
    while (unit->fixes && unit->fixes[fixes].part) ++fixes;
    size_t commands = 72 + 80 * parts + 24 + 24 + 80, pos = 32 + commands;
    memset(p, 0, UNIT_BYTES);
    put32(p, 0xfeedfacfu);
    put32(p + 4, MA_CPU_ARM64);
    put32(p + 12, 1);
    put32(p + 16, 4);
    put32(p + 20, (uint32_t)commands);
    put32(p + 24, 0x2000);
    uint8_t *cmd = p + 32, *sec = cmd + 72;
    put32(cmd, 0x19);
    put32(cmd + 4, (uint32_t)(72 + 80 * parts));
    put32(cmd + 56, 7);
    put32(cmd + 60, 7);
    put32(cmd + 64, (uint32_t)parts);
    pos = (pos + 7) & ~(size_t)7;
    put32(cmd + 40, (uint32_t)pos);
    uint64_t address = 0, *starts = calloc(parts + 1, sizeof(*starts));
    if (!starts) return (MaBytes){0};
    size_t begin = pos;
    for (size_t i = 0; i < parts; ++i, sec += 80) {
        const Part *part = unit->parts + i;
        uint64_t mask = (UINT64_C(1) << part->align) - 1;
        address = (address + mask) & ~mask;
        starts[i] = address;
        memcpy(sec, part->section, strlen(part->section));
        memcpy(sec + 16, part->segment, strlen(part->segment));
        put32(sec + 32, (uint32_t)address);
        put32(sec + 36, (uint32_t)(address >> 32));
        put32(sec + 40, (uint32_t)part->size);
        put32(sec + 44, (uint32_t)(part->size >> 32));
        put32(sec + 52, part->align);
        put32(sec + 64, part->flags);
        address += part->size;
        if ((part->flags & 255) == 1) continue;
        pos = (pos + 7) & ~(size_t)7;
        put32(sec + 48, (uint32_t)pos);
        for (size_t j = 0; part->words && j < part->size / 4; ++j) put32(p + pos + 4 * j, part->words[j]);
        pos += (size_t)part->size;
    }
    put32(cmd + 32, (uint32_t)address);
    put32(cmd + 36, (uint32_t)(address >> 32));
    put32(cmd + 48, (uint32_t)(pos - begin));
    pos = (pos + 7) & ~(size_t)7;
    for (size_t i = 0; i < parts; ++i) {
        uint8_t *header = cmd + 72 + 80 * i;
        uint32_t n = 0;
        for (size_t j = 0; j < fixes; ++j) {
            const Fix *fix = unit->fixes + j;
            if (fix->part != i + 1) continue;
            put32(p + pos + 8 * n, fix->at);
            put32(p + pos + 8 * n++ + 4, fix->record);
        }
        if (n) put32(header + 56, (uint32_t)pos);
        put32(header + 60, n);
        pos += 8 * (size_t)n;
    }
    cmd += 72 + 80 * parts;
    put32(cmd, 0x32);
    put32(cmd + 4, 24);
    put32(cmd + 8, 1);
    put32(cmd + 12, 14u << 16);
    put32(cmd + 16, 15u << 16);
    cmd += 24;
    size_t strings = pos + 16 * names, length = 1;
    put32(cmd, 2);
    put32(cmd + 4, 24);
    put32(cmd + 8, (uint32_t)pos);
    put32(cmd + 12, (uint32_t)names);
    put32(cmd + 16, (uint32_t)strings);
    for (size_t i = 0; i < names; ++i) {
        const Name *name = unit->names + i;
        uint8_t *entry = p + pos + 16 * i;
        uint64_t value = name->value + (name->part ? starts[name->part - 1] : 0);
        put32(entry, (uint32_t)length);
        entry[4] = name->type;
        entry[5] = name->part;
        entry[6] = (uint8_t)name->desc;
        entry[7] = (uint8_t)(name->desc >> 8);
        put32(entry + 8, (uint32_t)value);
        put32(entry + 12, (uint32_t)(value >> 32));
        memcpy(p + strings + length, name->name, strlen(name->name));
        length += strlen(name->name) + 1;
    }
    free(starts);
    length = (length + 8) & ~(size_t)7;
    put32(cmd + 20, (uint32_t)length);
    cmd += 24;
    put32(cmd, 0x0b);
    put32(cmd + 4, 80);
    put32(cmd + 12, (uint32_t)count[0]);
    put32(cmd + 16, (uint32_t)count[0]);
    put32(cmd + 20, (uint32_t)count[1]);
    put32(cmd + 24, (uint32_t)(count[0] + count[1]));
    put32(cmd + 28, (uint32_t)count[2]);
    return (MaBytes){p, strings + length};
}

/* One byte read through the GOT, and a direct tail call. */
#define LOAD_WORDS 0x90000008u, 0xf9400108u, 0x39400100u, 0xd65f03c0u
#define LOAD_FIXES {GOT_PAGE(1), 0, 1}, {GOT_PAGEOFF(1), 4, 1}
#define DATA_UNIT(file, type, desc, value) \
    {file, PARTS(DATA_PART(value, 0)), NAMES({"_s", type, 1, desc, 0}), NULL}
#define MARK 0x07777777u

static const Unit units[] = {
    {"load.o", PARTS(TEXT_PART(LOAD_WORDS)),
     NAMES({"_main", GLOBAL, 1, 0, 0}, {"_s", UNDEFINED, 0, 0, 0}), FIXES(LOAD_FIXES)},
    {"loadz.o", PARTS(TEXT_PART(LOAD_WORDS)),
     NAMES({"_main", GLOBAL, 1, 0, 0}, {"_z", UNDEFINED, 0, 0, 0}), FIXES(LOAD_FIXES)},
    {"tail.o", PARTS(TEXT_PART(0x14000000)),
     NAMES({"_main", GLOBAL, 1, 0, 0}, {"_s", UNDEFINED, 0, 0, 0}), FIXES({BRANCH(1), 0, 1})},
    /* Would return 77 if the weak reference were null. No library has it, so the link must fail. */
    {"maybe.o", PARTS(TEXT_PART(0x90000008u, 0xf9400108u, 0xb4000068u, 0x39400100u, 0xd65f03c0u, RETURN(77))),
     NAMES({"_main", GLOBAL, 1, 0, 0}, {"_s", UNDEFINED, 0, WEAK_REF, 0}), FIXES(LOAD_FIXES)},
    {"both.o", PARTS(TEXT_PART(LOAD_WORDS)),
     NAMES({"_main", GLOBAL, 1, 0, 0}, {"_r", UNDEFINED, 0, 0, 0}, {"_s", UNDEFINED, 0, 0, 0}),
     FIXES({GOT_PAGE(2), 0, 1}, {GOT_PAGEOFF(2), 4, 1})},
    {"plain.o", PARTS(TEXT_PART(RETURN(9))), NAMES({"_main", GLOBAL, 1, 0, 0}), NULL},

    DATA_UNIT("one.o", GLOBAL, 0, 1), DATA_UNIT("two.o", GLOBAL, 0, 2),
    DATA_UNIT("weak.o", GLOBAL, WEAK_DEF, 3), DATA_UNIT("hidden.o", HIDDEN, 0, 5),
    DATA_UNIT("weakhid.o", HIDDEN, WEAK_DEF, 6), DATA_UNIT("auto.o", GLOBAL, WEAK_DEF | WEAK_REF, 7),
    {"func.o", PARTS(TEXT_PART(RETURN(8))), NAMES({"_s", GLOBAL, 1, 0, 0}), NULL},
    {"abs.o", PARTS(DATA_PART(MARK, 0)), NAMES({"_s", ABSOLUTE, 0, 0, 4096}), NULL},
    {"abshid.o", PARTS(DATA_PART(MARK, 0)), NAMES({"_s", HIDDEN_ABS, 0, 0, 4096}), NULL},
    {"small.o", PARTS(DATA_PART(MARK, 0)), NAMES({"_s", UNDEFINED, 0, 3u << 8, 8}), NULL},
    {"large.o", PARTS(DATA_PART(MARK, 0)), NAMES({"_s", UNDEFINED, 0, 12u << 8, 64}), NULL},
    {"page.o", PARTS({"__DATA", "__data", 0, 12, WORDS(4, 0)}), NAMES({"_big", GLOBAL, 1, 0, 0}), NULL},
    {"tlv.o", PARTS({"__DATA", "__thread_vars", 0x13, 3, 24, NULL}), NAMES({"_s", GLOBAL, 1, 0, 0}), NULL},

    {"zero.o", PARTS({"__DATA", "__mixed", 1, 3, 16, NULL}), NAMES({"_z", GLOBAL, 1, 0, 0}), NULL},
    {"mixed.o", PARTS({"__DATA", "__mixed", 0, 3, WORDS(17, 0)}), NAMES({"_s", GLOBAL, 1, 0, 0}), NULL},
    {"stubs.o", PARTS({"__TEXT", "__stubs", (uint32_t)CODE_FLAGS, 2, WORDS(RETURN(12))}),
     NAMES({"_s", GLOBAL, 1, 0, 0}), NULL},
    {"got.o", PARTS({"__DATA_CONST", "__got", 0, 3, WORDS(MARK, 0)}), NAMES({"_o", GLOBAL, 1, 0, 0}), NULL},
    {"segment.o", PARTS({"__OTHER", "__data", 0, 3, WORDS(4, 0)}), NAMES({"_s", GLOBAL, 1, 0, 0}), NULL},
    {"huge.o", PARTS({"__DATA", "__bss", 1, 3, UINT64_C(1) << 62, NULL}), NAMES({"_h", GLOBAL, 1, 0, 0}), NULL},
    {"overlap.o", PARTS(DATA_PART(0, 0, 0, 0)), NAMES({"_o", GLOBAL, 1, 0, 0}),
     FIXES({POINTER(0), 0, 1}, {POINTER(0), 4, 1})},

    /* The original displacement of a section relocation leads to the
     * second instruction of the other section. */
    {"section.o", PARTS(TEXT_PART(0x14000002), {"__TEXT", "__other", (uint32_t)CODE_FLAGS, 2,
                                               WORDS(0xd4200000u, RETURN(11))}),
     NAMES({"_main", GLOBAL, 1, 0, 0}), FIXES({FIX(2, 1, 2, 0, 2), 0, 1})},
    /* Reads that reach over a whole atom. Two of them overlap, and there are
     * dead atoms around both groups. */
    {"ranges.o", PARTS(TEXT_PART(0x90000008u, 0x91000108u, 0x39400100u, 0x90000009u, 0x91000129u,
                                0x39400121u, 0x9000000au, 0x9100014au, 0x39400142u, 0x0b010000u,
                                0x0b020000u, 0xd65f03c0u),
                       DATA_PART(MARK, 0, 1, 0, 2, 0, 30, 0, 7, 0, MARK, 0, 4, 0, 5, 0, 60, 0, MARK, 0)),
     NAMES({"_main", GLOBAL, 1, 0, 0}, {"_d0", GLOBAL, 2, 0, 0}, {"_a0", GLOBAL, 2, 0, 8},
           {"_a1", GLOBAL, 2, 0, 16}, {"_a2", GLOBAL, 2, 0, 24}, {"_a3", GLOBAL, 2, 0, 32},
           {"_d1", GLOBAL, 2, 0, 40}, {"_b0", GLOBAL, 2, 0, 48}, {"_b1", GLOBAL, 2, 0, 56},
           {"_b2", GLOBAL, 2, 0, 64}, {"_d2", GLOBAL, 2, 0, 72}),
     FIXES({ADDEND(16), 0, 1}, {PAGE(3), 0, 1}, {ADDEND(16), 4, 1}, {PAGEOFF(3), 4, 1},
           {ADDEND(16), 12, 1}, {PAGE(2), 12, 1}, {ADDEND(16), 16, 1}, {PAGEOFF(2), 16, 1},
           {ADDEND(16), 24, 1}, {PAGE(7), 24, 1}, {ADDEND(16), 28, 1}, {PAGEOFF(7), 28, 1})},
    /* A live-support section is kept for the live code it refers to. */
    {"support.o", PARTS(TEXT_PART(RETURN(9), RETURN(1)),
                        {"__DATA", "__support", 0x08000000, 3, WORDS(0, 0, 0, 0)}),
     NAMES({"_main", GLOBAL, 1, 0, 0}, {"_dead", GLOBAL, 1, 0, 8}, {"_e0", GLOBAL, 2, 0, 0},
           {"_e1", GLOBAL, 2, 0, 8}),
     FIXES({POINTER(0), 0, 2}, {POINTER(1), 8, 2})},
    {"info1.o", PARTS({"__DATA", "__objc_imageinfo", 0, 2, WORDS(0, 0x0540)}), NULL, NULL},
    {"info2.o", PARTS({"__DATA", "__objc_imageinfo", 0, 2, WORDS(0, 0x0720)}), NULL, NULL},
    {"category.o", PARTS({"__DATA", "__objc_catlist", 0, 3, WORDS(0, 0)}),
     NAMES({"l_list", LOCAL, 1, 0, 0}), NULL},

    /* abs(-5), then toupper(5 + 92), then digittoint('A'). */
    {"imports.o", PARTS(TEXT_PART(0xa9bf7bfdu, 0x12800080u, 0x94000000u, 0x11017000u, 0x94000000u,
                                 0x94000000u, 0xa8c17bfdu, 0xd65f03c0u)),
     NAMES({"_main", GLOBAL, 1, 0, 0}, {"_abs", UNDEFINED, 0, 0, 0}, {"_toupper", UNDEFINED, 0, 0, 0},
           {"_digittoint", UNDEFINED, 0, 0, 0}),
     FIXES({BRANCH(1), 8, 1}, {BRANCH(2), 16, 1}, {BRANCH(3), 20, 1})},
    /* An addend of 12 selects the stub after the one that is named. */
    {"nextstub.o", PARTS(TEXT_PART(0xa9bf7bfdu, 0x12800080u, 0x94000000u, 0x11017000u, 0x94000000u,
                                  0xa8c17bfdu, 0xd65f03c0u, 0x14000000u)),
     NAMES({"_main", GLOBAL, 1, 0, 0}, {"_abs", UNDEFINED, 0, 0, 0}, {"_toupper", UNDEFINED, 0, 0, 0}),
     FIXES({BRANCH(1), 8, 1}, {ADDEND(12), 16, 1}, {BRANCH(1), 16, 1}, {BRANCH(2), 28, 1})},
};
enum { UNIT_COUNT = sizeof(units) / sizeof(units[0]), PROTOCOLS = 64, MANY = 1100, MANY_BYTES = 1024 };

#define SYSTEM "system.tbd"
static const char system_tbd[] =
    "--- !tapi-tbd\ntbd-version: 4\ntargets: [ arm64-macos ]\n"
    "install-name: '/usr/lib/libSystem.B.dylib'\nexports:\n  - targets: [ arm64-macos ]\n"
    "    symbols: [ _abs, _digittoint, _toupper ]\n...\n";

static const char *const made[] = {"one.a", "common.a", "func.a", "moved.a", "category.a", "many.a",
                                   "protocols.o", "sections.o", "large.text", "bad.map", SYSTEM, "hollow.map"};

static bool clean_dirty(void);
static bool clean_units(void) {
    bool ok = clean_dirty();
    for (size_t i = 0; i < UNIT_COUNT; ++i)
        if (!remove_file(units[i].path)) ok = false;
    for (size_t i = 0; i < sizeof(made) / sizeof(made[0]); ++i)
        if (!remove_file(made[i])) ok = false;
    return ok;
}

static const Unit *find_unit(const char *path) {
    for (size_t i = 0; i < UNIT_COUNT; ++i)
        if (!strcmp(units[i].path, path)) return units + i;
    return NULL;
}

static bool unit_archive(uint8_t *p, const char *archive, const char *path) {
    MaMember member = {path, unit_object(p, find_unit(path)), 0};
    return write_archive(archive, &member, 1, NULL);
}

static bool write_units(uint8_t *p) {
    for (size_t i = 0; i < UNIT_COUNT; ++i) {
        MaBytes bytes = unit_object(p, units + i);
        if (!bytes.data || !write_file(units[i].path, bytes.data, bytes.size)) return false;
    }
    if (!unit_archive(p, "one.a", "one.o") || !unit_archive(p, "common.a", "large.o") ||
        !unit_archive(p, "func.a", "func.o") || !unit_archive(p, "category.a", "category.o") ||
        !write_file(SYSTEM, system_tbd, sizeof(system_tbd) - 1)) return false;

    /* The index of this archive promises a name that its member lacks. */
    size_t size = 0;
    uint8_t *archive = read_file("one.a", &size);
    bool ok = archive;
    size_t last = 0;
    for (size_t i = 0; ok && i + 3 <= size; ++i)
        if (!memcmp(archive + i, "_s", 3)) last = i;
    if (ok && last) archive[last + 1] = 'r';
    ok = ok && last && write_file("moved.a", archive, size);
    free(archive);
    if (!ok) return false;

    /* Members beyond the first window of a parallel forced load, which only
     * starts for members of a certain size. */
    const Unit tiny = {"tiny.o", PARTS({"__DATA", "__many", 0, 2, MANY_BYTES, NULL}), NULL, NULL};
    MaBytes bytes = unit_object(p, &tiny);
    MaMember *members = calloc(MANY, sizeof(*members));
    if (!members) return false;
    for (size_t i = 0; i < MANY; ++i) members[i] = (MaMember){tiny.path, bytes, 0};
    ok = write_archive("many.a", members, MANY, NULL);
    free(members);
    if (!ok) return false;

    /* Every protocol twice, far apart. The index must probe to keep them. */
    static Fix fixes[2 * PROTOCOLS + 1];
    static Name names[PROTOCOLS + 1];
    static char text[PROTOCOLS][8];
    for (uint32_t i = 0; i < PROTOCOLS; ++i) {
        snprintf(text[i], sizeof(text[i]), "_q%02u", (unsigned)i);
        names[i] = (Name){text[i], GLOBAL, 1, 0, 8 * i};
        fixes[i] = (Fix){POINTER(i), 8 * i, 2};
        fixes[i + PROTOCOLS] = (Fix){POINTER(i), 8 * (i + PROTOCOLS), 2};
    }
    const Unit protocols = {"protocols.o", PARTS({"__DATA", "__data", 0, 3, 8 * PROTOCOLS, NULL},
        {"__DATA", "__objc_protolist", 0x10000000, 3, 16 * PROTOCOLS, NULL}), names, fixes};
    bytes = unit_object(p, &protocols);
    if (!write_file(protocols.path, bytes.data, bytes.size)) return false;

    /* Symbol maps: a full table, which has no empty slot to end a search,
     * and a table of libraries that runs past the end of the file. */
    uint8_t map[64] = {'R', 'S', 'M', '2', 2};
    put32(map + 16, 2);
    put32(map + 20, 32);
    put32(map + 24, 32);
    put32(map + 28, 48);
    if (!write_file("bad.map", map, sizeof(map))) return false;
    put32(map + 8, 100);
    return write_file("hollow.map", map, sizeof(map));
}

typedef struct Image {
    uint8_t *data;
    size_t size;
    const uint8_t *trie, *trie_end;
} Image;

/* The section header, or the first command of one type when only that is given. */
static const uint8_t *find_header(const Image *image, const char *section, uint32_t type) {
    const uint8_t *cmd = image->data + 32;
    for (uint32_t n = get32(image->data + 16); n; --n, cmd += get32(cmd + 4)) {
        if (!section && get32(cmd) == type) return cmd;
        if (!section || get32(cmd) != 0x19) continue;
        for (uint32_t i = 0; i < get32(cmd + 64); ++i)
            if (!strncmp((const char *)cmd + 72 + 80 * i, section, 16)) return cmd + 72 + 80 * i;
    }
    return NULL;
}

static uint64_t uleb(const uint8_t **p) {
    uint64_t value = 0;
    unsigned shift = 0;
    do value |= (uint64_t)(**p & 127) << shift, shift += 7; while (*(*p)++ & 128);
    return value;
}

enum { NOT_EXPORTED = -1, ANY = -2 };

static int export_flags(const Image *image, const char *name, uint64_t *address) {
    const uint8_t *cmd = find_header(image, NULL, 0x80000033u);
    if (!cmd || !get32(cmd + 12)) return NOT_EXPORTED;
    const uint8_t *trie = image->data + get32(cmd + 8), *node = trie;
    while (*name) {
        uint64_t terminal = uleb(&node);
        node += terminal;
        unsigned edges = *node++;
        const uint8_t *next = NULL;
        for (; edges && !next; --edges) {
            size_t length = strlen((const char *)node);
            bool match = !strncmp((const char *)node, name, length);
            node += length + 1;
            uint64_t child = uleb(&node);
            if (!match) continue;
            name += length;
            next = trie + child;
        }
        if (!next) return NOT_EXPORTED;
        node = next;
    }
    if (!uleb(&node)) return NOT_EXPORTED;
    int flags = (int)uleb(&node);
    *address = uleb(&node);
    return flags;
}

/* Status is what the program returns, or what the linker returned less 1000.
 * A library is not run. The remaining fields are optional checks. */
enum { UNDEFINED_SYMBOL = 1 - 1000, DUPLICATE = 1 - 1000, INVALID = 2 - 1000, UNSUPPORTED = 3 - 1000 };
typedef struct Case {
    const char *title;
    const char *args[7];
    int status;
    const char *symbol;
    int flags;
    const char *section;
    uint64_t size;
    uint32_t word;
} Case;

#define LIBRARY "-dylib", "-install_name", "x"
static const Case cases[] = {
    {"weak after hidden", {LIBRARY, "hidden.o", "weak.o"}, 0, "_s", NOT_EXPORTED, NULL, 0, 0},
    {"weak before hidden", {LIBRARY, "weak.o", "hidden.o"}, 0, "_s", NOT_EXPORTED, NULL, 0, 0},
    {"weak after hidden absolute", {LIBRARY, "abshid.o", "weak.o"}, 0, "_s", NOT_EXPORTED, NULL, 0, 0},
    {"weak peers, hidden first", {LIBRARY, "weakhid.o", "weak.o"}, 0, "_s", 4, NULL, 0, 0},
    {"weak peers, hidden last", {LIBRARY, "weak.o", "weakhid.o"}, 0, "_s", 4, NULL, 0, 0},
    {"automatically hidden", {LIBRARY, "auto.o"}, 0, "_s", NOT_EXPORTED, NULL, 0, 0},
    {"automatic and public weak", {LIBRARY, "auto.o", "weak.o"}, 0, "_s", 4, NULL, 0, 0},
    {"strong export", {LIBRARY, "one.o", "weak.o"}, 0, "_s", 0, NULL, 0, 0},
    {"thread-local export", {LIBRARY, "tlv.o"}, 0, "_s", 1, NULL, 0, 0},
    {"absolute after weak", {LIBRARY, "weak.o", "abs.o"}, 0, "_s", 2, NULL, 0, 0},
    {"absolute before weak", {LIBRARY, "abs.o", "weak.o"}, 0, "_s", 2, NULL, 0, 0},
    {"common, large last", {LIBRARY, "small.o", "large.o"}, 0, "_s", 0, "__common", 64, 0},
    {"common, large first", {LIBRARY, "large.o", "small.o"}, 0, "_s", 0, "__common", 64, 0},
    {"late larger alignment", {LIBRARY, "mixed.o", "small.o", "page.o"}, 0, "_big", 0, NULL, 0, 0},

    {"two strong definitions", {"load.o", "one.o", "two.o"}, DUPLICATE, NULL, ANY, NULL, 0, 0},
    {"hidden duplicate", {"load.o", "one.o", "hidden.o"}, DUPLICATE, NULL, ANY, NULL, 0, 0},
    {"absolute duplicate", {"load.o", "one.o", "abs.o"}, DUPLICATE, NULL, ANY, NULL, 0, 0},
    {"discarded duplicate", {"-dead_strip", "plain.o", "one.o", "two.o"}, 9, NULL, ANY, NULL, 0, 0},
    {"strong and weak", {"load.o", "weak.o", "two.o"}, 2, NULL, ANY, NULL, 0, 0},
    {"library listed twice", {"-all_load", "load.o", "one.a", "./one.a"}, 1, NULL, ANY, NULL, 0, 0},
    {"stale archive index", {"both.o", "moved.a", "one.a"}, UNDEFINED_SYMBOL, NULL, ANY, NULL, 0, 0},
    {"weak reference to a library", {"maybe.o", "one.a"}, 1, NULL, ANY, NULL, 0, 0},
    {"weak reference to nothing", {"maybe.o"}, UNDEFINED_SYMBOL, NULL, ANY, NULL, 0, 0},
    {"common replaced by data", {"load.o", "small.o", "func.a", "common.a", "one.a"}, 1, NULL, ANY, NULL, 0, 0},
    {"common kept over code", {"load.o", "small.o", "func.a", "common.a"}, 0, NULL, ANY, "__common", 8, 0},

    {"zero-fill then data", {"load.o", "zero.o", "mixed.o"}, 17, NULL, ANY, "__mixed", 24, 0},
    {"data then zero-fill", {"load.o", "mixed.o", "zero.o"}, 17, NULL, ANY, "__mixed", 24, 17},
    {"zeros beside data", {"loadz.o", "mixed.o", "zero.o"}, 0, NULL, ANY, NULL, 0, 0},
    {"input stubs, none made", {"tail.o", "stubs.o"}, 12, NULL, ANY, NULL, 0, 0},
    {"input stubs beside made ones", {"imports.o", "stubs.o", SYSTEM}, UNSUPPORTED, NULL, ANY, NULL, 0, 0},
    {"input pointers, none made", {"plain.o", "got.o"}, 9, NULL, ANY, NULL, 0, 0},
    {"input pointers beside made ones", {"load.o", "one.o", "got.o"}, UNSUPPORTED, NULL, ANY, NULL, 0, 0},
    {"unknown segment", {"load.o", "segment.o"}, UNSUPPORTED, NULL, ANY, NULL, 0, 0},
    {"size overflow", {"plain.o", "huge.o"}, UNSUPPORTED, NULL, ANY, NULL, 0, 0},
    {"overlapping pointers", {"plain.o", "overlap.o"}, UNSUPPORTED, NULL, ANY, NULL, 0, 0},

    {"section-relative branch", {"section.o"}, 11, NULL, ANY, NULL, 0, 0},
    {"addend ranges", {"-dead_strip", "ranges.o"}, 97, NULL, ANY, "__data", 56, 2},
    {"live support", {"-dead_strip", "support.o"}, 9, NULL, ANY, "__support", 8, 0},
    {"image info", {"plain.o", "info1.o", "info2.o"}, 9, NULL, ANY, "__objc_imageinfo", 8, 0x760},
    {"category member", {"-ObjC", "plain.o", "category.a"}, 9, NULL, ANY, "__objc_catlist", 8, 0},
    {"protocol list", {"plain.o", "protocols.o"}, 9, NULL, ANY, "__objc_protolist", 8 * PROTOCOLS, 0},
    {"many forced members", {"plain.o", "-force_load", "many.a"}, 9, NULL, ANY, "__many", MANY_BYTES * MANY, 0},
    {"imports", {"imports.o", SYSTEM}, 10, NULL, ANY, NULL, 0, 0},
    {"weak library", {"imports.o", "-weak_library", SYSTEM}, 10, NULL, ANY, "weak", 0, 0},
    {"stub addend", {"nextstub.o", SYSTEM}, 65, NULL, ANY, NULL, 0, 0},
    {"full symbol map", {"load.o", "--symmap", "bad.map"}, INVALID, NULL, ANY, NULL, 0, 0},
    {"truncated symbol map", {"load.o", "--symmap", "hollow.map"}, INVALID, NULL, ANY, NULL, 0, 0},
};

static bool check_case(const Case *c, const Image *image) {
    if (c->symbol) {
        uint64_t address = 1;
        if (export_flags(image, c->symbol, &address) != c->flags) return false;
        bool page = !strcmp(c->symbol, "_big") || (c->section && c->size == 64);
        if (page && address % 4096) return false;
    }
    if (!c->section) return true;
    if (!strcmp(c->section, "weak"))
        return find_header(image, NULL, 0x80000018u) && !find_header(image, NULL, 0x0c);
    const uint8_t *header = find_header(image, c->section, 0);
    if (!header || get64(header + 40) != c->size) return false;
    if (!c->word) return true;
    const uint8_t *words = image->data + get32(header + 48);
    return get32(words) == c->word || get32(words + 4) == c->word || get32(words + 8) == c->word;
}

static int link_case(char *tool, unsigned jobs, const Case *c, bool run) {
    char threads[16];
    snprintf(threads, sizeof(threads), "-j%u", jobs);
    char *args[24] = {tool, threads, "-arch", "arm64", "-platform_version", "macos", "14.0", "15.0",
                      "--identifier", IDENTIFIER, "-o", IMAGE};
    size_t n = 12;
    for (size_t i = 0; i < sizeof(c->args) / sizeof(c->args[0]) && c->args[i]; ++i)
        args[n++] = (char *)(uintptr_t)c->args[i];
    if (!remove_file(IMAGE)) return -1;
    int status = invoke_log(args, true);
    if (status) return status < 0 || access(IMAGE, F_OK) == 0 ? -1 : status - 1000;
    /* Later links of a case are compared with the image that ran. */
    if (!run || !strcmp(c->args[0], "-dylib")) return 0;
    return invoke((char *[]){"./" IMAGE, NULL});
}

static bool run_case(char *tool, unsigned max_jobs, const Case *c) {
    Image first = {0};
    bool ok = true;
    for (unsigned jobs = 1; ok && jobs <= max_jobs; jobs = jobs < max_jobs ? max_jobs : jobs + 1) {
        int status = link_case(tool, jobs, c, !first.data);
        if (first.data && !status) status = c->status;
        ok = status == c->status;
        if (ok && status >= 0) {
            Image image = {0};
            image.data = read_file(IMAGE, &image.size);
            ok = image.data && check_case(c, &image) &&
                 (!first.data || (image.size == first.size && !memcmp(image.data, first.data, image.size)));
            free(first.data);
            first = image;
        }
        if (!ok) fprintf(stderr, "%s -j%u: status %d, expected %d, or wrong contents\n",
                         c->title, jobs, status, c->status);
    }
    free(first.data);
    return ok;
}

/* The section number of a symbol is one byte. Past that the link must stop. */
static bool section_limit(char *tool, uint8_t *p) {
    static Part parts[258];
    static char labels[257][8];
    for (unsigned count = 250; count < 257; ++count) {
        memset(parts, 0, sizeof(parts));
        for (unsigned i = 0; i < count; ++i) {
            snprintf(labels[i], sizeof(labels[i]), "__p%u", i);
            parts[i] = (Part){"__DATA", labels[i], 0, 3, 8, NULL};
        }
        /* One byte cannot name the last part in the input either, so define
         * the symbol in the first and put it last through the link order. */
        const Unit unit = {"sections.o", parts, NULL, NULL};
        MaBytes bytes = unit_object(p, &unit);
        static const Case link = {"section limit", {LIBRARY, "sections.o", "tlv.o"}, 0, NULL, ANY, NULL, 0, 0};
        if (!remove_file(unit.path) || !write_file(unit.path, bytes.data, bytes.size)) return false;
        int status = link_case(tool, 1, &link, false);
        if (status == UNSUPPORTED) continue;
        Image image = {0};
        image.data = status ? NULL : read_file(IMAGE, &image.size);
        const uint8_t *table = image.data ? find_header(&image, NULL, 2) : NULL;
        bool ok = table && get32(table + 12) == 1 && image.data[get32(table + 8) + 5];
        free(image.data);
        if (ok) continue;
        fprintf(stderr, "%u input sections: status %d or bad section number\n", count, status);
        return false;
    }
    return true;
}

/* Text past the reach of a branch. The islands move all later content, so
 * the far function also proves that its data reference follows. */
static bool islands(char *tool, unsigned jobs, uint8_t *p) {
    static const uint32_t far[] = {LOAD_WORDS};
    static const Part pad[] = {{"__TEXT", "__text", (uint32_t)CODE_FLAGS, 2, sizeof(far), far}, {0}};
    const Unit unit = {"large.text", pad, NAMES({"_f", GLOBAL, 1, 0, 0}, {"_s", UNDEFINED, 0, 0, 0}),
                       FIXES(LOAD_FIXES)};
    const uint32_t gap = 130u << 20;
    MaBytes bytes = unit_object(p, &unit);
    /* Move the code to the end of a sparse section. */
    uint8_t *cmd = p + 32, *sec = cmd + 72;
    uint32_t start = get32(sec + 48), tail = (uint32_t)bytes.size - start - (uint32_t)sizeof(far);
    uint32_t relocs = get32(sec + 56), symbols = get32(sec + 80 + 24 + 8), strings = get32(sec + 80 + 24 + 16);
    put32(cmd + 32, gap + (uint32_t)sizeof(far));
    put32(cmd + 48, gap + (uint32_t)sizeof(far));
    put32(sec + 40, gap + (uint32_t)sizeof(far));
    put32(sec + 56, relocs + gap);
    put32(sec + 80 + 24 + 8, symbols + gap);
    put32(sec + 80 + 24 + 16, strings + gap);
    put32(p + relocs, gap);
    put32(p + relocs + 8, gap + 4);
    put32(p + symbols + 8, gap);
    int fd = open(unit.path, O_WRONLY | O_CREAT | O_EXCL, 0600);
    bool ok = fd >= 0 && pwrite(fd, p, start, 0) == (ssize_t)start &&
              pwrite(fd, p + start, sizeof(far) + tail, (off_t)start + gap) == (ssize_t)(sizeof(far) + tail);
    if (fd >= 0 && close(fd)) ok = false;
    const Unit jump = {"sections.o", PARTS(TEXT_PART(0x14000000)),
        NAMES({"_main", GLOBAL, 1, 0, 0}, {"_f", UNDEFINED, 0, 0, 0}), FIXES({BRANCH(1), 0, 1})};
    bytes = unit_object(p, &jump);
    if (!ok || !remove_file(jump.path) || !write_file(jump.path, bytes.data, bytes.size)) return false;
    static const Case links[] = {
        {"islands", {"sections.o", "large.text", "one.o"}, 1, NULL, ANY, NULL, 0, 0},
        {"islands and dirty data", {"sections.o", "large.text", "d-data.o", "page.o", "d-bss.o"}, 21, NULL, ANY, NULL, 0, 0},
    };
    for (size_t i = 0; i < sizeof(links) / sizeof(links[0]); ++i) {
        int status = link_case(tool, jobs, links + i, true);
        if (status == links[i].status) continue;
        fprintf(stderr, "%s: status %d\n", links[i].title, status);
        return false;
    }
    return true;
}

/* __DATA_DIRTY. Main reads one byte through a pointer, or returns the
 * distance between two labels, so a wrong place or a lost byte shows. */
#define DIRTY "__DATA_DIRTY"
#define DISTANCE(file, from, to) \
    {file, PARTS(TEXT_PART(0x90000008u, 0xf9400108u, 0x90000009u, 0xf9400129u, 0x4b080120u, 0xd65f03c0u)), \
     NAMES({"_main", GLOBAL, 1, 0, 0}, {from, UNDEFINED, 0, 0, 0}, {to, UNDEFINED, 0, 0, 0}), \
     FIXES({GOT_PAGE(1), 0, 1}, {GOT_PAGEOFF(1), 4, 1}, {GOT_PAGE(2), 8, 1}, {GOT_PAGEOFF(2), 12, 1})}

static const Unit dirty_units[] = {
    {"d-load.o", PARTS(TEXT_PART(LOAD_WORDS)),
     NAMES({"_main", GLOBAL, 1, 0, 0}, {"_s", UNDEFINED, 0, 0, 0}), FIXES(LOAD_FIXES)},
    {"d-zero.o", PARTS(TEXT_PART(LOAD_WORDS)),
     NAMES({"_main", GLOBAL, 1, 0, 0}, {"_z", UNDEFINED, 0, 0, 0}), FIXES(LOAD_FIXES)},
    {"d-chase.o", PARTS(TEXT_PART(0x90000008u, 0xf9400108u, 0xf9400108u, 0x39400100u, 0xd65f03c0u)),
     NAMES({"_main", GLOBAL, 1, 0, 0}, {"_p", UNDEFINED, 0, 0, 0}), FIXES(LOAD_FIXES)},
    {"d-plain.o", PARTS(TEXT_PART(RETURN(9))), NAMES({"_main", GLOBAL, 1, 0, 0}), NULL},
    {"d-data.o", PARTS({DIRTY, "__data", 0, 3, WORDS(21, 0, 0, 0)}),
     NAMES({"_s", GLOBAL, 1, 0, 0}, {"_p", GLOBAL, 1, 0, 8}), FIXES({POINTER(0), 8, 1})},
    /* The pointer is on the second page and leads to clean data. */
    {"d-far.o", PARTS({DIRTY, "__near", 0, 3, WORDS(3, 0)}, {DIRTY, "__far", 0, 14, 8, NULL}, DATA_PART(22, 0)),
     NAMES({"_p", GLOBAL, 2, 0, 0}, {"_c", GLOBAL, 3, 0, 0}), FIXES({POINTER(1), 0, 2})},
    {"d-bss.o", PARTS({DIRTY, "__common", 1, 4, 32, NULL}, {DIRTY, "__bss", 1, 3, 40000, NULL}),
     NAMES({"_y", GLOBAL, 1, 0, 0}, {"_z", GLOBAL, 2, 0, 39999}), NULL},
    {"d-mix0.o", PARTS({DIRTY, "__mixed", 1, 3, 16, NULL}), NAMES({"_z", GLOBAL, 1, 0, 0}), NULL},
    {"d-mix1.o", PARTS({DIRTY, "__mixed", 0, 3, WORDS(17, 0)}), NAMES({"_s", GLOBAL, 1, 0, 0}), NULL},
    {"d-info1.o", PARTS({DIRTY, "__objc_imageinfo", 0x10000000, 2, WORDS(0, 0x0540)}), NULL, NULL},
    {"d-info2.o", PARTS({DIRTY, "__objc_imageinfo", 0x10000000, 2, WORDS(0, 0x0720)}), NULL, NULL},
    {"d-list.o", PARTS({DIRTY, "__objc_protolist", 0x1000000b, 3, 16, NULL}, {DIRTY, "__data", 0, 3, WORDS(4, 0)}),
     NAMES({"_q", GLOBAL, 2, 0, 0}), FIXES({POINTER(0), 0, 1}, {POINTER(0), 8, 1})},
    {"d-frame.o", PARTS({DIRTY, "__eh_frame", 0, 3, WORDS(5, 0)}), NAMES({"_s", GLOBAL, 1, 0, 0}), NULL},
    {"d-debug.o", PARTS({DIRTY, "__notes", 0x02000000, 3, WORDS(6, 0)}), NAMES({"_s", GLOBAL, 1, 0, 0}), NULL},
    {"d-got.o", PARTS({DIRTY, "__got", 0, 3, WORDS(23, 0)}), NAMES({"_s", GLOBAL, 1, 0, 0}), NULL},
    {"d-empty.o", PARTS({DIRTY, "__none", 0, 3, 0, NULL}), NAMES({"_e", GLOBAL, 1, 0, 0}), NULL},
    {"d-align.o", PARTS({DIRTY, "__wide", 0, 16, WORDS(24, 0)}), NAMES({"_s", GLOBAL, 1, 0, 0}), NULL},
    {"d-thread.o", PARTS({DIRTY, "__mine", 0x13, 3, 24, NULL}, {DIRTY, "__first", 0x11, 2, WORDS(7)},
                         {DIRTY, "__last", 0x12, 2, 4, NULL}),
     NAMES({"_t$tlv$init", LOCAL, 2, 0, 0}, {"_t", GLOBAL, 1, 0, 0}), FIXES({POINTER(0), 16, 1})},
    {"d-init.o", PARTS({DIRTY, "__start", 9, 3, 8, NULL}, TEXT_PART(0xd65f03c0u)),
     NAMES({"_i", GLOBAL, 2, 0, 0}), FIXES({POINTER(0), 0, 1})},
    {"d-noinit.o", PARTS({DIRTY, "__start", 0, 3, WORDS(1, 0)}), NULL, NULL},
    {"d-late.o", PARTS({DIRTY, "__start", 1, 3, 8, NULL}), NULL, NULL},
    {"d-dead.o", PARTS({DIRTY, "__unused", 0, 3, WORDS(8, 0)}, {DIRTY, "__data", 0, 3, WORDS(9, 0, 25, 0)},
                       {DIRTY, "__kept", 0x10000000, 3, WORDS(10, 0)}),
     NAMES({"_u", GLOBAL, 1, 0, 0}, {"_v", GLOBAL, 2, 0, 0}, {"_s", GLOBAL, 2, 0, 8}, {"_k", GLOBAL, 3, 0, 0}), NULL},
    DISTANCE("d-sect.o", "section$start$__DATA_DIRTY$__data", "section$end$__DATA_DIRTY$__data"),
    DISTANCE("d-seg.o", "segment$start$__DATA_DIRTY", "segment$end$__DATA_DIRTY"),
    DISTANCE("d-none.o", "section$start$__DATA_DIRTY$__absent", "section$end$__DATA_DIRTY$__absent"),
    DISTANCE("d-clean.o", "section$start$__DATA$__data", "segment$end$__DATA"),
    DISTANCE("d-proto.o", "section$start$__DATA$__objc_protolist", "section$end$__DATA$__objc_protolist"),
    DISTANCE("d-wrong.o", "section$start$__OTHER$__data", "section$end$__OTHER$__data"),
    {"d-tail.o", PARTS({DIRTY, "__data", 0, 3, WORDS(2, 0)}), NULL, NULL},
    {"d-protos.o", PARTS({"__DATA", "__objc_protolist", 0x10000000, 3, 16, NULL}),
     NAMES({"l_l", LOCAL, 1, 0, 0}), FIXES({POINTER(0), 0, 1}, {POINTER(0), 8, 1})},
};
enum { DIRTY_COUNT = sizeof(dirty_units) / sizeof(dirty_units[0]) };

static bool clean_dirty(void) {
    bool ok = true;
    for (size_t i = 0; i < DIRTY_COUNT; ++i)
        if (!remove_file(dirty_units[i].path)) ok = false;
    return ok;
}

/* The expected sections of the segment in order: name, size, flags and the
 * first nonzero word. A minus sign means that the segment must be absent. */
typedef struct DirtySection {
    const char *name;
    uint64_t size;
    uint32_t flags, word;
} DirtySection;

typedef struct DirtyCase {
    Case link;
    unsigned pointers;
    const DirtySection *sections;
} DirtyCase;

#define SECTIONS(...) (const DirtySection[]){__VA_ARGS__, {0}}
#define DIRTY_CASE(title, status, pointers, sections, ...) \
    {{title, {__VA_ARGS__}, status, NULL, ANY, NULL, 0, 0}, pointers, sections}

static const DirtyCase dirty_cases[] = {
    DIRTY_CASE("dirty pointers", 21, 1, SECTIONS({"__data", 16, 0, 21}), "d-chase.o", "d-data.o"),
    DIRTY_CASE("dirty pointers beside data", 21, 1, SECTIONS({"__data", 16, 0, 21}), "d-chase.o", "d-data.o", "page.o"),
    DIRTY_CASE("dirty library", 0, 1, SECTIONS({"__data", 16, 0, 21}), LIBRARY, "d-data.o"),
    DIRTY_CASE("dirty second page", 22, 1, SECTIONS({"__near", 8, 0, 3}, {"__far", 8, 0, 0}), "d-chase.o", "d-far.o"),
    DIRTY_CASE("only dirty zero-fill", 0, 0, SECTIONS({"__common", 32, 1, 0}, {"__bss", 40000, 1, 0}),
               "d-zero.o", "d-bss.o"),
    DIRTY_CASE("dirty zero-fill last", 0, 1, SECTIONS({"__data", 16, 0, 21}, {"__common", 32, 1, 0}, {"__bss", 40000, 1, 0}),
               "d-zero.o", "d-bss.o", "d-data.o"),
    DIRTY_CASE("dirty zero-fill in a library", 0, 1, SECTIONS({"__data", 16, 0, 21}, {"__common", 32, 1, 0}, {"__bss", 40000, 1, 0}),
               LIBRARY, "d-bss.o", "d-data.o"),
    DIRTY_CASE("dirty zero-fill then data", 17, 0, SECTIONS({"__mixed", 24, 0, 17}), "d-load.o", "d-mix0.o", "d-mix1.o"),
    DIRTY_CASE("dirty data then zero-fill", 17, 0, SECTIONS({"__mixed", 24, 0, 17}), "d-load.o", "d-mix1.o", "d-mix0.o"),
    DIRTY_CASE("dirty image info", 9, 0, SECTIONS({"__objc_imageinfo", 16, 0, 0x540}),
               "d-plain.o", "d-info1.o", "info2.o", "d-info2.o"),
    DIRTY_CASE("dirty protocol list", 9, 2, SECTIONS({"__objc_protolist", 16, 0, 0}, {"__data", 8, 0, 4}),
               "d-plain.o", "d-list.o"),
    DIRTY_CASE("dirty frame name", 5, 0, SECTIONS({"__eh_frame", 8, 0, 5}), "d-load.o", "d-frame.o"),
    DIRTY_CASE("dirty debug attribute", 6, 0, SECTIONS({"__notes", 8, 0, 6}), "d-load.o", "d-debug.o"),
    DIRTY_CASE("dirty slot name", 23, 0, SECTIONS({"__got", 8, 0, 23}), "d-load.o", "d-got.o"),
    DIRTY_CASE("empty dirty section", 9, 0, SECTIONS({"__none", 0, 0, 0}), "d-plain.o", "d-empty.o"),
    DIRTY_CASE("dirty alignment", 24, 0, SECTIONS({"__wide", 8, 0, 24}), "d-load.o", "d-align.o"),
    DIRTY_CASE("dirty thread-local", 9, 0, SECTIONS({"-", 0, 0, 0}), "d-plain.o", "d-thread.o"),
    DIRTY_CASE("dirty initializer", 9, 1, SECTIONS({"__start", 8, 9, 0}), "d-plain.o", "d-init.o"),
    DIRTY_CASE("dirty initializer and data", UNSUPPORTED, 0, NULL, "d-plain.o", "d-init.o", "d-noinit.o"),
    DIRTY_CASE("dirty data and initializer", UNSUPPORTED, 0, NULL, "d-plain.o", "d-noinit.o", "d-init.o"),
    DIRTY_CASE("dirty initializer and zeros", UNSUPPORTED, 0, NULL, "d-plain.o", "d-init.o", "d-late.o"),
    DIRTY_CASE("dirty, not stripped", 25, 0, SECTIONS({"__unused", 8, 0, 8}, {"__data", 16, 0, 9}, {"__kept", 8, 0, 10}),
               "d-load.o", "d-dead.o"),
    DIRTY_CASE("dirty, stripped", 25, 0, SECTIONS({"__data", 8, 0, 25}, {"__kept", 8, 0, 10}),
               "-dead_strip", "d-load.o", "d-dead.o"),
    DIRTY_CASE("dirty, all stripped", 9, 0, SECTIONS({"-", 0, 0, 0}), "-dead_strip", "d-plain.o", "d-data.o"),
    DIRTY_CASE("dirty section labels", 16, 1, SECTIONS({"__data", 16, 0, 21}), "d-sect.o", "d-data.o"),
    DIRTY_CASE("labels keep nothing alive", 0, 0, SECTIONS({"__data", 0, 0, 0}), "-dead_strip", "d-sect.o", "d-data.o"),
    DIRTY_CASE("dirty segment labels", 24, 1, SECTIONS({"__data", 24, 0, 21}), "d-seg.o", "d-data.o", "d-tail.o"),
    DIRTY_CASE("labels of no segment", 0, 0, SECTIONS({0}), "d-seg.o"),
    DIRTY_CASE("labels of no section", 0, 1, SECTIONS({"__data", 16, 0, 21}, {"__absent", 0, 0, 0}), "d-none.o", "d-data.o"),
    DIRTY_CASE("labels of clean data", 8, 0, SECTIONS({"-", 0, 0, 0}), "d-clean.o", "one.o"),
    DIRTY_CASE("labels of a merged list", 16, 0, SECTIONS({"-", 0, 0, 0}), "d-proto.o", "d-protos.o"),
    DIRTY_CASE("labels of another segment", UNDEFINED_SYMBOL, 0, NULL, "d-wrong.o"),
};

/* Read the segments without the linker's own code. They follow each other in
 * memory and in the file, and each has its content before its zero-fill. */
static bool check_dirty(const Image *image, const DirtyCase *c) {
    static const char *const order[] = {"__PAGEZERO", "__TEXT", "__DATA_CONST", "__DATA", DIRTY, "__LINKEDIT"};
    const uint8_t *cmd = image->data + 32, *dirty = NULL;
    size_t place = 0;
    uint32_t segments = 0, dirty_index = 0;
    uint64_t vm = 0, file = 0;
    for (uint32_t n = get32(image->data + 16); n; --n, cmd += get32(cmd + 4)) {
        if (get32(cmd) != 0x19) continue;
        while (place < 6 && strncmp((const char *)cmd + 8, order[place], 16)) ++place;
        if (place == 6) return false;
        uint64_t start = get64(cmd + 24), size = get64(cmd + 32), offset = get64(cmd + 40), bytes = get64(cmd + 48);
        if ((segments && start != vm) || size % 16384 || bytes > size + 16384 ||
            ((bytes || !size) && place && offset != file)) return false;
        if (!bytes && size && place == 4 && offset) return false;
        if (place == 4) {
            dirty = cmd;
            dirty_index = segments;
            if (get32(cmd + 56) != 3 || get32(cmd + 60) != 3 || get32(cmd + 68)) return false;
        }
        uint64_t at = start;
        bool zeros = false;
        for (uint32_t i = 0; i < get32(cmd + 64); ++i) {
            const uint8_t *s = cmd + 72 + 80 * i;
            uint32_t type = get32(s + 64) & 255;
            bool zero = type == 1 || type == 0x12;
            if (strncmp((const char *)s + 16, order[place], 16) || get64(s + 32) < at || (zeros && !zero) ||
                get64(s + 32) % (UINT64_C(1) << get32(s + 52)) ||
                (zero ? get32(s + 48) != 0 : get32(s + 48) != offset + get64(s + 32) - start)) return false;
            at = get64(s + 32) + get64(s + 40);
            if (at > start + size || (!zero && at > start + bytes)) return false;
            zeros |= zero;
        }
        vm = start + size;
        file += bytes;
        ++segments;
        ++place;
    }
    if (!c->sections->name || c->sections->name[0] == '-') {
        if (c->sections->name) return !dirty;
        return dirty && !get32(dirty + 64) && !get64(dirty + 32);
    }
    if (!dirty) return false;
    uint32_t count = 0;
    for (; c->sections[count].name; ++count) {
        const DirtySection *want = c->sections + count;
        const uint8_t *s = dirty + 72 + 80 * count;
        if (count >= get32(dirty + 64) || strncmp((const char *)s, want->name, 16) ||
            get64(s + 40) != want->size || get32(s + 64) != want->flags) return false;
        uint32_t word = 0;
        for (uint64_t i = 0; want->word && !word && i < want->size; i += 4)
            word = get32(image->data + get32(s + 48) + i);
        if (word != want->word) return false;
    }
    if (count != get32(dirty + 64)) return false;

    /* Follow the pointer chains of the segment. */
    const uint8_t *fixups = find_header(image, NULL, 0x80000034u);
    if (!fixups) return false;
    const uint8_t *starts = image->data + get32(fixups + 8);
    starts += get32(starts + 4);
    if (get32(starts) != segments) return false;
    uint32_t info = get32(starts + 4 + 4 * dirty_index);
    if (!info) return !c->pointers;
    starts += info;
    uint32_t pages = get32(starts + 20) & 65535;
    if (get64(starts + 8) != get64(dirty + 40) || pages != get64(dirty + 48) / 16384) return false;
    unsigned pointers = 0;
    for (uint32_t i = 0; i < pages; ++i) {
        uint64_t at = (uint64_t)starts[22 + 2 * i] | (uint64_t)starts[23 + 2 * i] << 8, step = 1;
        if (at == 0xffff) continue;
        for (; step; at += 4 * step) {
            if (at > 16376) return false;
            step = get64(image->data + get64(dirty + 40) + 16384 * i + at) >> 51 & 4095;
            ++pointers;
        }
    }
    return pointers == c->pointers;
}

static bool dirty_segment(char *tool, unsigned max_jobs, uint8_t *p) {
    bool passed = true;
    for (size_t i = 0; i < DIRTY_COUNT; ++i) {
        MaBytes bytes = unit_object(p, dirty_units + i);
        if (!bytes.data || !write_file(dirty_units[i].path, bytes.data, bytes.size)) return false;
    }
    for (size_t i = 0; i < sizeof(dirty_cases) / sizeof(dirty_cases[0]); ++i) {
        const DirtyCase *c = dirty_cases + i;
        if (!run_case(tool, max_jobs, &c->link)) { passed = false; continue; }
        if (c->link.status < 0) continue;
        Image image = {0};
        image.data = read_file(IMAGE, &image.size);
        bool ok = image.data && check_dirty(&image, c) &&
                  cs_verify_macho((CsBytes){image.data, image.size}, (CsBytes){0}, NULL) == CS_OK;
        if (!ok) fprintf(stderr, "%s: wrong segments, sections or pointers\n", c->link.title);
        free(image.data);
        if (!ok) passed = false;
    }

    /* Types that mean something to the loader only in other places. */
    static const uint32_t types[] = {6, 7, 8, 0xd, 0xf, 0x10, 0x14, 0x15};
    for (size_t i = 0; i < sizeof(types) / sizeof(types[0]); ++i) {
        const Unit unit = {"sections.o", PARTS({DIRTY, "__typed", types[i], 3, WORDS(1, 0)}), NULL, NULL};
        static const Case link = {"typed", {"d-plain.o", "sections.o"}, 0, NULL, ANY, NULL, 0, 0};
        MaBytes bytes = unit_object(p, &unit);
        if (!remove_file(unit.path) || !write_file(unit.path, bytes.data, bytes.size)) return false;
        int status = link_case(tool, 1, &link, true);
        if (status == UNSUPPORTED) continue;
        fprintf(stderr, "dirty section type %u: status %d\n", (unsigned)types[i], status);
        passed = false;
    }
    return passed;
}

static bool resolution(char *tool, unsigned jobs) {
    uint8_t *p = malloc(UNIT_BYTES);
    bool ok = p && write_units(p);
    if (!ok) fprintf(stderr, "could not write the small objects\n");
    bool passed = ok;
    for (size_t i = 0; ok && i < sizeof(cases) / sizeof(cases[0]); ++i)
        if (!run_case(tool, jobs, cases + i)) passed = false;
    if (ok && !section_limit(tool, p)) passed = false;
    if (ok && !dirty_segment(tool, jobs, p)) passed = false;
    if (ok && !islands(tool, jobs, p)) passed = false;
    free(p);
    if (passed) printf("%zu resolution, section and archive cases and %zu dirty segment cases verified\n",
                       sizeof(cases) / sizeof(cases[0]), sizeof(dirty_cases) / sizeof(dirty_cases[0]));
    return passed;
}

#define CACHE "objects.cache"
#define REORDER "forward.list"
enum { MAPPED = -3, FULL_LINK = -2, REPAIR = -1 };

static bool cache_link(char *tool, unsigned jobs, char *list, int hits) {
    char threads[16];
    snprintf(threads, sizeof(threads), "-j%u", jobs);
    char *args[] = {tool, threads, "-arch", "arm64", "-platform_version", "macos", "14.0", "15.0",
                    "-dead_strip", "-uuid", "--identifier", IDENTIFIER, "-filelist", list, "-o", IMAGE,
                    hits == FULL_LINK ? NULL : "-object_cache", CACHE, "--stats", NULL};
    if (!remove_file(IMAGE)) return false;
    int status = invoke_log(args, hits != FULL_LINK);
    if (hits == FULL_LINK) return status == 0;
    size_t length = 0, actual = 0, misses = 0;
    char *log = (char *)read_file(STATS, &length);
    const char *at = log ? strstr(log, "object_cache_hits=") : NULL;
    bool ok = !status && at &&
              sscanf(at, "object_cache_hits=%zu object_cache_misses=%zu", &actual, &misses) == 2 &&
              actual <= CASE_COUNT && (hits == MAPPED || misses == CASE_COUNT - actual) &&
              (hits == REPAIR ? misses > 0 : actual == (hits == MAPPED ? CASE_COUNT - 1 : (size_t)hits));
    if (!ok) fprintf(stderr, "%s %s: expected hits=%d, got %s\n", list, threads, hits, log ? log : "");
    free(log);
    return ok;
}

static bool damage_cache(void) {
    size_t size = 0;
    uint8_t *bytes = read_file(CACHE, &size);
    if (!bytes) return false;
    /* Prefer section content when present, otherwise damage the middle of the record stream. */
    size_t pos = size / 2;
    for (size_t i = pos; i + 8 <= size; ++i) {
        if (get32(bytes + i) == 0xd503201fu && get32(bytes + i + 4) == 0xd503201fu) {
            pos = i;
            break;
        }
    }
    bytes[pos] ^= 1;
    int fd = open(CACHE, O_WRONLY);
    bool ok = fd >= 0 && pwrite(fd, bytes + pos, 1, (off_t)pos) == 1;
    if (fd >= 0 && close(fd)) ok = false;
    free(bytes);
    return ok;
}

/* Always compare against an uncached image of the same ordered inputs. */
static bool cache_round(char *tool, unsigned jobs, char *list, unsigned answer, int hits) {
    if (!cache_link(tool, 1, list, FULL_LINK)) return false;
    size_t size = 0;
    uint8_t *image = read_file(IMAGE, &size);
    MaBytes reference = {image, size};
    bool ok = image && check_chain(image, size, CASE_COUNT, answer) &&
              cs_verify_macho((CsBytes){image, size}, (CsBytes){0}, NULL) == CS_OK &&
              cache_link(tool, 1, list, hits) && unchanged(IMAGE, reference) &&
              cache_link(tool, jobs, list, CASE_COUNT) && unchanged(IMAGE, reference);
    if (ok && hits == 0)
        ok = damage_cache() && cache_link(tool, jobs, list, REPAIR) && unchanged(IMAGE, reference) &&
             cache_link(tool, 1, list, CASE_COUNT) && unchanged(IMAGE, reference);
    if (!ok) fprintf(stderr, "cache comparison failed for %s, return value %u\n", list, answer);
    free(image);
    return ok;
}

static bool cache_aliases(char *tool) {
#define CACHED(path, ...) invoke((char *[]){tool, "-j1", "-arch", "arm64", "-platform_version", \
                                            "macos", "14.0", "15.0", "-object_cache", path, \
                                            "entry.o", "-o", __VA_ARGS__, NULL})
    size_t n = 0, m = 0;
    uint8_t *entry = read_file("entry.o", &n), *cache = read_file(CACHE, &m);
    bool ok = entry && cache && remove_file(IMAGE) &&
              rejected(CACHED("hard.o", IMAGE)) && unchanged("entry.o", (MaBytes){entry, n}) &&
              unchanged("hard.o", (MaBytes){entry, n}) &&
              rejected(CACHED(CACHE, "./" CACHE)) && unchanged(CACHE, (MaBytes){cache, m}) &&
              (pathconf(".", _PC_CASE_SENSITIVE) == 1 ||
               (rejected(CACHED("fresh.out", "FRESH.OUT")) && access("fresh.out", F_OK))) &&
              write_file("old.map", "", 0) &&
              rejected(CACHED("old.map", IMAGE, "-map", "./old.map")) &&
              !link(CACHE, "alias.cache") && rejected(CACHED(CACHE, "alias.cache")) &&
              unchanged("alias.cache", (MaBytes){cache, m}) && unchanged(CACHE, (MaBytes){cache, m});
    free(entry);
    free(cache);
    static const uint8_t foreign[] = "unrelated file\n";
    if (!ok || !write_file("foreign.cache", foreign, sizeof(foreign) - 1)) return false;
    int status = CACHED("foreign.cache", IMAGE);
#undef CACHED
    return status == 0 && unchanged("foreign.cache", (MaBytes){foreign, sizeof(foreign) - 1});
}

/* Links that start together on a new cache path all succeed silently, and
 * leave the cache but no temporary file. */
static bool cache_race(char *tool) {
    enum { ROUNDS = 12, LINKS = 6 };
    for (unsigned round = 0; round < ROUNDS; ++round) {
        pid_t child[LINKS];
        if (!remove_file("race.cache") || !remove_file(STATS)) return false;
        /* An interrupted link may leave this behind. */
        if (!write_file("race.cache.tmp", "", 0)) return false;
        for (unsigned i = 0; i < LINKS; ++i) {
            child[i] = fork();
            if (child[i]) continue;
            alarm(5);
            char out[16];
            snprintf(out, sizeof(out), "race%u", i);
            int fd = open(STATS, O_WRONLY | O_CREAT | O_APPEND, 0600);
            if (fd < 0 || dup2(fd, STDERR_FILENO) < 0) _exit(127);
            execv(tool, (char *[]){tool, "-j1", "-arch", "arm64", "-platform_version", "macos", "14.0",
                                   "15.0", "-object_cache", "race.cache", "-o", out, "entry.o", NULL});
            _exit(127);
        }
        bool ok = true;
        for (unsigned i = 0; i < LINKS; ++i) {
            int status = 0;
            if (child[i] < 0 || waitpid(child[i], &status, 0) != child[i] || status) ok = false;
            char out[16];
            snprintf(out, sizeof(out), "race%u", i);
            if (!remove_file(out)) ok = false;
        }
        struct stat st;
        if (!ok || stat(STATS, &st) || st.st_size || access("race.cache", F_OK) ||
            access("race.cache.tmp", F_OK) == 0) {
            fprintf(stderr, "parallel links that share a new cache interfered\n");
            return false;
        }
    }
    return true;
}

static bool cache_regressions(char *tool, unsigned jobs) {
    if (jobs > 4) jobs = 4;
    char root[PATH_MAX];
    if (!getcwd(root, sizeof(root))) return false;
    FILE *list = fopen(REORDER, "wx");
    if (!list) return false;
    bool ok = true;
    for (unsigned i = 0; i < CASE_COUNT && ok; ++i) {
        char name[24];
        filename(name, i);
        ok = fprintf(list, "%s/%s\n", root, name) > 0;
    }
    if (fclose(list) || !ok) return false;

    /* Same inode, length and modification time, but a different immediate. */
    const struct timespec times[2] = {{1700000000, 0}, {1700000000, 0}};
    if (utimensat(AT_FDCWD, "p96.o", times, 0) ||
        !cache_round(tool, jobs, LIST, 42, 0) ||
        !cache_round(tool, jobs, REORDER, 42, CASE_COUNT)) return false;
    int fd = open("p96.o", O_WRONLY);
    if (fd < 0) return false;
    uint8_t instruction[4];
    put32(instruction, 0x52800000u | (43u << 5));
    ok = pwrite(fd, instruction, 4, CODE + 4) == 4 && !futimens(fd, times);
    if (close(fd) || !ok || !cache_round(tool, jobs, REORDER, 43, CASE_COUNT - 1)) return false;

    /* A store through a shared mapping changes no time stamp while the
     * mapping lives, so that input must never come from the cache. Store
     * twice, as the first one leaves the page dirty. */
    fd = open("p96.o", O_RDWR);
    if (fd < 0) return false;
    uint8_t *map = mmap(NULL, CODE + 8, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    ok = map != MAP_FAILED;
    for (unsigned answer = 44; answer < 46 && ok; ++answer) {
        put32(map + CODE + 4, 0x52800000u | (answer << 5));
        size_t size = 0;
        uint8_t *image = cache_link(tool, 1, REORDER, FULL_LINK) ? read_file(IMAGE, &size) : NULL;
        ok = image && check_chain(image, size, CASE_COUNT, answer);
        for (unsigned i = 0; i < 2 && ok; ++i)
            ok = cache_link(tool, i ? jobs : 1, REORDER, MAPPED) && unchanged(IMAGE, (MaBytes){image, size});
        free(image);
    }
    if (map != MAP_FAILED && munmap(map, CODE + 8)) ok = false;
    if (close(fd) || !ok || !cache_round(tool, jobs, REORDER, 45, CASE_COUNT - 1) || !cache_aliases(tool) || !cache_race(tool)) return false;
    puts("cold, hot, damaged, reordered and stale cache entries, path aliases and races verified");
    return true;
}

static bool clean_inputs(unsigned count) {
    bool ok = remove_file(LIST);
    const char *files[] = {"entry.o", "hard.o", "soft.o", "hard.a", "soft.a", "aliases.map",
                           CACHE, CACHE ".tmp", STATS, REORDER,
                           "alias.cache", "foreign.cache", "old.map", "fresh.out",
                           "race.cache", "race.cache.tmp"};
    for (size_t i = 0; i < sizeof(files) / sizeof(files[0]); ++i)
        if (!remove_file(files[i])) ok = false;
    if (!clean_units()) ok = false;
    if (!remove_file(ARCHIVE)) ok = false;
    if (!remove_file(IMAGE)) ok = false;
    if (!remove_file("choices.list") || !remove_file("choices.a") || !remove_file("split.list"))
        ok = false;
    for (size_t i = 0; i < sizeof(variants) / sizeof(variants[0]); ++i)
        if (!remove_file(variants[i])) ok = false;
    for (unsigned i = 0; i < SPLIT; ++i) {
        char name[16];
        snprintf(name, sizeof(name), "a%u.a", i);
        if (!remove_file(name)) ok = false;
    }
    for (unsigned i = 0; i < count; ++i) {
        char name[24];
        filename(name, i);
        if (!remove_file(name)) ok = false;
    }
    return ok;
}

static unsigned number(const char *text, unsigned limit) {
    char *end;
    unsigned long n = strtoul(text, &end, 10);
    return *text && !*end && n <= limit ? (unsigned)n : 0;
}

int main(int argc, char **argv) {
    bool create = argc == 4 && !strcmp(argv[1], "--generate");
    unsigned count = create ? number(argv[3], 999999) : CASE_COUNT;
    unsigned jobs = argc == 3 ? number(argv[2], 8) : 4;
    if (!count || !jobs || (!create && argc != 2 && argc != 3)) {
        fprintf(stderr, "usage: %s path/to/rapid-ld [maxjobs] | --generate DIR COUNT\n", argv[0]);
        return 2;
    }
    char tool[PATH_MAX], cwd[PATH_MAX], temp[] = "speed.XXXXXX";
    if (!getcwd(cwd, sizeof(cwd))) { perror("getcwd"); return 1; }
    const char *dir = create ? argv[2] : temp;
    if (!create && !realpath(argv[1], tool)) { perror(argv[1]); return 1; }
    if (create ? mkdir(dir, 0700) != 0 : !mkdtemp(temp)) { perror(dir); return 1; }
    if (chdir(dir)) { perror(dir); rmdir(dir); return 1; }
    bool ok = generate(count, !create);
    if (!ok) fprintf(stderr, "could not generate inputs in %s\n", dir);
    if (create && ok) return 0;
    for (int mode = FILES; ok && mode < MODE_COUNT; ++mode)
        ok = compare(tool, (enum Mode)mode, jobs);
    if (ok) ok = regressions(tool, jobs) && resolution(tool, jobs) && cache_regressions(tool, jobs);
    if (!clean_inputs(count) || chdir(cwd)) return 1;
    if (rmdir(dir)) { perror(dir); return 1; }
    return ok ? 0 : 1;
}
