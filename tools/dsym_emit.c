#define _DARWIN_C_SOURCE 1
#define _POSIX_C_SOURCE 200809L
#include "dsym_emit.h"

#include <ar.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <mach-o/stab.h>
#include <stddef.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#if defined(__APPLE__)
#include <sys/sysctl.h>
#endif
#include <unistd.h>

/* COMPANION WRITER */

/* The executable segments describe linked addresses and section ordinals.
 * The only file-backed ranges are the symbol table and the debug sections. */
static uint64_t dsw_page(uint64_t n) {
    return (n + 4095) & ~UINT64_C(4095);
}

/* First measure, then copy just the definitions and their names. Debug map
 * records, undefined imports and unused strings stay in the source image. */
static DsStatus dsw_symbols(DsBytes image, const struct symtab_command *in,
                            uint32_t sections, struct symtab_command *table,
                            uint8_t *bytes) {
    if (in->symoff > image.size || in->stroff > image.size ||
        in->strsize > image.size - in->stroff ||
        in->nsyms > (image.size - in->symoff) / sizeof(struct nlist_64)) return DS_BAD_IMAGE;
    const uint8_t *names = image.data + in->stroff;
    uint32_t n = 0, used = 1;
    for (uint32_t i = 0; i < in->nsyms; ++i) {
        struct nlist_64 sym;
        memcpy(&sym, image.data + in->symoff + i * sizeof(sym), sizeof(sym));
        unsigned kind = sym.n_type & N_TYPE;
        if ((sym.n_type & N_STAB) || (kind != N_SECT && kind != N_ABS)) continue;
        if (kind == N_SECT && (!sym.n_sect || sym.n_sect > sections)) return DS_BAD_IMAGE;
        uint32_t idx = sym.n_un.n_strx;
        if (!idx) continue;
        if (idx >= in->strsize) return DS_BAD_IMAGE;
        const uint8_t *name = names + idx;
        const uint8_t *end = memchr(name, 0, in->strsize - idx);
        if (!end) return DS_BAD_IMAGE;
        if (name == end) continue;
        size_t len = (size_t)(end - name) + 1;
        if (len > UINT32_MAX - used) return DS_OVERFLOW;
        if (bytes) {
            sym.n_un.n_strx = used;
            memcpy(bytes + table->symoff + n * sizeof(sym), &sym, sizeof(sym));
            memcpy(bytes + table->stroff + used, name, len);
        }
        used += (uint32_t)len;
        ++n;
    }
    table->nsyms = n;
    table->strsize = used;
    return DS_OK;
}

static bool dsw_segment(const struct load_command *cmd, const uint8_t *src,
                        struct segment_command_64 *seg) {
    if (cmd->cmdsize < sizeof(*seg)) return false;
    memcpy(seg, src, sizeof(*seg));
    return sizeof(*seg) + (uint64_t)seg->nsects * sizeof(struct section_64) == cmd->cmdsize &&
           seg->vmsize <= UINT64_MAX - seg->vmaddr;
}

static DsStatus ds_companion(DsBytes image, const DebugSections *debug,
                             uint8_t **out, size_t *size) {
    if (!out || !size) return DS_INVALID_ARGUMENT;
    *out = NULL;
    *size = 0;
    if (!debug || !debug->count || debug->count > sizeof(debug->sections) / sizeof(debug->sections[0]))
        return DS_BAD_DWARF;
    uint64_t debug_size = 0;
    for (size_t i = 0; i < debug->count; ++i) {
        const DebugSection *s = &debug->sections[i];
        if (!s->name || !*s->name || strlen(s->name) > 16 || (s->size && !s->data))
            return DS_BAD_DWARF;
        for (size_t j = 0; j < i; ++j)
            if (!strcmp(s->name, debug->sections[j].name)) return DS_BAD_DWARF;
        if (s->size > UINT32_MAX - debug_size) return DS_OVERFLOW;
        debug_size += s->size;
    }
    if (!debug_size) return DS_BAD_DWARF;

    struct mach_header_64 h;
    if (!image.data || image.size < sizeof(h)) return DS_BAD_IMAGE;
    memcpy(&h, image.data, sizeof(h));
    if (h.sizeofcmds > image.size - sizeof(h)) return DS_BAD_IMAGE;
    struct uuid_command uuid = {0};
    struct symtab_command source = {0};
    struct symtab_command symbols = {.cmd = LC_SYMTAB, .cmdsize = sizeof(symbols)};
    const uint8_t *version = NULL;
    uint32_t version_size = 0, nsegs = 0, nsects = 0;
    uint64_t vm_end = 0, segment_bytes = 0;
    size_t pos = sizeof(h), stop = pos + h.sizeofcmds;
    for (uint32_t i = 0; i < h.ncmds; ++i) {
        struct load_command lc;
        if (stop - pos < sizeof(lc)) return DS_BAD_IMAGE;
        const uint8_t *src = image.data + pos;
        memcpy(&lc, src, sizeof(lc));
        if (lc.cmdsize < sizeof(lc) || lc.cmdsize > stop - pos) return DS_BAD_IMAGE;
        pos += lc.cmdsize;
        if (lc.cmd == LC_UUID) {
            if (uuid.cmd || lc.cmdsize != sizeof(uuid)) return DS_BAD_IMAGE;
            memcpy(&uuid, src, sizeof(uuid));
        } else if (lc.cmd == LC_SYMTAB) {
            if (source.cmd || lc.cmdsize != sizeof(source)) return DS_BAD_IMAGE;
            memcpy(&source, src, sizeof(source));
        } else if (lc.cmd == LC_BUILD_VERSION || (!version &&
                   (lc.cmd == LC_VERSION_MIN_MACOSX || lc.cmd == LC_VERSION_MIN_IPHONEOS ||
                    lc.cmd == LC_VERSION_MIN_TVOS || lc.cmd == LC_VERSION_MIN_WATCHOS))) {
            version = src;
            version_size = lc.cmdsize;
        } else if (lc.cmd == LC_SEGMENT_64) {
            struct segment_command_64 seg;
            if (!dsw_segment(&lc, src, &seg)) return DS_BAD_IMAGE;
            if (!strncmp(seg.segname, "__LINKEDIT", 16)) {
                if (seg.nsects) return DS_BAD_IMAGE;
                continue;
            }
            if (!strncmp(seg.segname, "__DWARF", 16)) return DS_UNSUPPORTED;
            if (vm_end < seg.vmaddr + seg.vmsize) vm_end = seg.vmaddr + seg.vmsize;
            segment_bytes += seg.cmdsize;
            nsects += seg.nsects;
            ++nsegs;
        }
    }
    if (pos != stop) return DS_BAD_IMAGE;
    if (!uuid.cmd) return DS_NO_UUID;
    DsStatus status = dsw_symbols(image, &source, nsects, &symbols, NULL);
    if (status != DS_OK) return status;

    struct segment_command_64 link = {
        .cmd = LC_SEGMENT_64, .cmdsize = sizeof(link), .segname = "__LINKEDIT",
        .maxprot = VM_PROT_READ, .initprot = VM_PROT_READ
    };
    struct segment_command_64 dwarf = {
        .cmd = LC_SEGMENT_64, .segname = "__DWARF", .nsects = (uint32_t)debug->count,
        .maxprot = VM_PROT_READ, .initprot = VM_PROT_READ, .filesize = debug_size,
        .vmsize = dsw_page(debug_size)
    };
    dwarf.cmdsize = (uint32_t)(sizeof(dwarf) + debug->count * sizeof(struct section_64));
    uint64_t commands = sizeof(uuid) + version_size + sizeof(symbols) + segment_bytes +
                        sizeof(link) + dwarf.cmdsize;
    link.fileoff = dsw_page(sizeof(h) + commands);
    link.filesize = symbols.nsyms * sizeof(struct nlist_64) + symbols.strsize;
    link.vmsize = dsw_page(link.filesize);
    dwarf.fileoff = link.fileoff + link.vmsize;
    uint64_t length = dwarf.fileoff + dwarf.filesize;
    if (length > UINT32_MAX || vm_end > UINT64_MAX - 4095) return DS_OVERFLOW;
    link.vmaddr = dsw_page(vm_end);
    if (link.vmaddr > UINT64_MAX - link.vmsize - dwarf.vmsize) return DS_OVERFLOW;
    dwarf.vmaddr = link.vmaddr + link.vmsize;
    symbols.symoff = (uint32_t)link.fileoff;
    symbols.stroff = (uint32_t)(link.fileoff + symbols.nsyms * sizeof(struct nlist_64));
    uint8_t *bytes = calloc(1, (size_t)length);
    if (!bytes) return DS_NO_MEMORY;
    status = dsw_symbols(image, &source, nsects, &symbols, bytes);
    if (status != DS_OK) { free(bytes); return status; }

    h.filetype = MH_DSYM;
    h.flags = h.reserved = 0;
    h.ncmds = nsegs + 4 + (version != NULL);
    h.sizeofcmds = (uint32_t)commands;
    memcpy(bytes, &h, sizeof(h));
    uint8_t *dst = bytes + sizeof(h);
    memcpy(dst, &uuid, sizeof(uuid));
    dst += sizeof(uuid);
    if (version) { memcpy(dst, version, version_size); dst += version_size; }
    memcpy(dst, &symbols, sizeof(symbols));
    dst += sizeof(symbols);
    for (pos = sizeof(h); pos < stop;) {
        struct load_command lc;
        const uint8_t *src = image.data + pos;
        memcpy(&lc, src, sizeof(lc));
        pos += lc.cmdsize;
        if (lc.cmd != LC_SEGMENT_64) continue;
        struct segment_command_64 seg;
        memcpy(&seg, src, sizeof(seg));
        if (!strncmp(seg.segname, "__LINKEDIT", 16)) continue;
        seg.fileoff = seg.filesize = 0;
        memcpy(dst, &seg, sizeof(seg));
        dst += sizeof(seg);
        src += sizeof(seg);
        for (uint32_t j = 0; j < seg.nsects; ++j) {
            struct section_64 sec;
            memcpy(&sec, src, sizeof(sec));
            sec.offset = sec.reloff = sec.nreloc = 0;
            sec.reserved1 = 0;
            memcpy(dst, &sec, sizeof(sec));
            dst += sizeof(sec);
            src += sizeof(sec);
        }
    }
    memcpy(dst, &link, sizeof(link));
    dst += sizeof(link);
    memcpy(dst, &dwarf, sizeof(dwarf));
    dst += sizeof(dwarf);
    size_t offset = 0;
    for (size_t i = 0; i < debug->count; ++i) {
        const DebugSection *s = &debug->sections[i];
        struct section_64 sec = {
            .segname = "__DWARF", .addr = dwarf.vmaddr + offset,
            .offset = (uint32_t)(dwarf.fileoff + offset), .size = s->size
        };
        memcpy(sec.sectname, s->name, strlen(s->name));
        memcpy(dst, &sec, sizeof(sec));
        dst += sizeof(sec);
        if (s->size) memcpy(bytes + sec.offset, s->data, s->size);
        offset += s->size;
    }
    *out = bytes;
    *size = (size_t)length;
    return DS_OK;
}

/* A single UTF-8 filename also has to be representable in the plist. */
static bool dsw_name(const char *name) {
    if (!name || !*name || !strcmp(name, ".") || !strcmp(name, "..") ||
        strlen(name) > NAME_MAX) return false;
    const unsigned char *p = (const unsigned char *)name;
    while (*p) {
        uint32_t c = *p++;
        if (c < 128) {
            if (c < 32 || c == 127 || c == '/' || c == '\\' || c == ':') return false;
            continue;
        }
        if (c < 0xc2 || c > 0xf4) return false;
        unsigned n = c < 0xe0 ? 1 : c < 0xf0 ? 2 : 3;
        c &= 0x7fu >> (n + 1);
        for (unsigned i = 0; i < n; ++i) {
            if ((*p & 0xc0) != 0x80) return false;
            c = (c << 6) | (*p++ & 63);
        }
        if ((n == 2 && c < 0x800) || (n == 3 && c < 0x10000) ||
            (c >= 0xd800 && c <= 0xdfff) || c == 0xfffe || c == 0xffff || c > 0x10ffff)
            return false;
    }
    return true;
}

static bool dsw_file(int dir, const char *name, DsBytes bytes) {
    int fd = openat(dir, name, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0644);
    if (fd < 0) return false;
    size_t pos = 0;
    while (pos < bytes.size) {
        size_t count = bytes.size - pos;
        if (count > (1u << 26)) count = 1u << 26;
        ssize_t n = write(fd, bytes.data + pos, count);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        pos += (size_t)n;
    }
    return close(fd) == 0 && pos == bytes.size;
}

static bool dsw_plist(int dir, const char *name) {
    char id[NAME_MAX + 1], escaped[6 * NAME_MAX + 1];
    size_t j = 0, n = strlen(name);
    for (size_t i = 0; i < n; ++i) {
        char c = name[i];
        id[i] = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                (c >= '0' && c <= '9') || c == '-' || c == '.' ? c : '-';
        const char *entity = c == '&' ? "&amp;" : c == '<' ? "&lt;" : c == '>' ? "&gt;" :
                             c == '"' ? "&quot;" : c == '\'' ? "&apos;" : NULL;
        if (entity) {
            size_t len = strlen(entity);
            memcpy(escaped + j, entity, len);
            j += len;
        } else escaped[j++] = c;
    }
    id[n] = escaped[j] = 0;
    char xml[1024 + sizeof(id) + sizeof(escaped)];
    int len = snprintf(xml, sizeof(xml),
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<plist version=\"1.0\">\n<dict>\n"
        "<key>CFBundleDevelopmentRegion</key><string>English</string>\n"
        "<key>CFBundleIdentifier</key><string>org.rapidc.dsym.%s</string>\n"
        "<key>CFBundleInfoDictionaryVersion</key><string>6.0</string>\n"
        "<key>CFBundleName</key><string>%s</string>\n"
        "<key>CFBundlePackageType</key><string>dSYM</string>\n"
        "<key>CFBundleSignature</key><string>????" "</string>\n"
        "<key>CFBundleShortVersionString</key><string>1.0</string>\n"
        "<key>CFBundleVersion</key><string>1</string>\n</dict>\n</plist>\n", id, escaped);
    return len > 0 && (size_t)len < sizeof(xml) &&
           dsw_file(dir, "Info.plist", (DsBytes){(const uint8_t *)xml, (size_t)len});
}

static DsStatus ds_bundle(const char *bundle_path, const char *name, DsBytes companion) {
    if (!bundle_path || !*bundle_path || !dsw_name(name) || !companion.data || !companion.size)
        return DS_INVALID_ARGUMENT;
    const char *slash = strrchr(bundle_path, '/');
    const char *leaf = slash ? slash + 1 : bundle_path;
    if (!*leaf || !strcmp(leaf, ".") || !strcmp(leaf, "..")) return DS_INVALID_ARGUMENT;
    struct stat st;
    if (!lstat(bundle_path, &st) || errno != ENOENT) return DS_IO;

    /* Publish the entire private sibling with one exclusive rename. */
    char stage[PATH_MAX];
    static const char suffix[] = ".dsym.XXXXXX";
    size_t prefix = (size_t)(leaf - bundle_path);
    if (prefix > sizeof(stage) - sizeof(suffix)) return DS_IO;
    memcpy(stage, bundle_path, prefix);
    memcpy(stage + prefix, suffix, sizeof(suffix));
    if (!mkdtemp(stage)) return DS_IO;

    static const char *const subdirs[] = {"Contents", "Resources", "DWARF"};
    const int flags = O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW;
    int dirs[4] = {open(stage, flags), -1, -1, -1};
    DsStatus status = DS_IO;
    if (dirs[0] < 0) goto cleanup;
    for (int i = 0; i < 3; ++i) {
        if (mkdirat(dirs[i], subdirs[i], 0755)) goto cleanup;
        dirs[i + 1] = openat(dirs[i], subdirs[i], flags);
        if (dirs[i + 1] < 0) {
            unlinkat(dirs[i], subdirs[i], AT_REMOVEDIR);
            goto cleanup;
        }
    }
    if (!dsw_plist(dirs[1], name) || !dsw_file(dirs[3], name, companion) ||
        fchmod(dirs[0], 0755) || renamex_np(stage, bundle_path, RENAME_EXCL)) goto cleanup;
    status = DS_OK;
cleanup:
    if (status != DS_OK) {
        if (dirs[3] >= 0) unlinkat(dirs[3], name, 0);
        if (dirs[1] >= 0) unlinkat(dirs[1], "Info.plist", 0);
    }
    for (int i = 3; i >= 0; --i) {
        if (dirs[i] < 0) continue;
        close(dirs[i]);
        if (status != DS_OK && i) unlinkat(dirs[i - 1], subdirs[i - 1], AT_REMOVEDIR);
    }
    if (status != DS_OK) rmdir(stage);
    return status;
}

/* LINKED DEBUG MAPS */

typedef struct DsmIndex {
    struct DsmSymbol *items;
    uint32_t *buckets;
    size_t count, mask;
} DsmIndex;

typedef struct DsView {
    DsBytes bytes;
    struct symtab_command sym;
    struct section_64 *sections;
    size_t count, definitions;
    DsmIndex index;
} DsView;

static bool dsm_span(DsBytes b, size_t floor, uint64_t off, uint64_t count, size_t stride) {
    return off <= b.size && (!count || (off >= floor && count <= (b.size - off) / stride));
}

static const char *ds_symbol(const DsView *v, uint32_t index, struct nlist_64 *s) {
    const struct symtab_command *tab = &v->sym;
    if (index >= tab->nsyms || !dsm_span(v->bytes, 0, tab->symoff, tab->nsyms, sizeof(*s)) ||
        !dsm_span(v->bytes, 0, tab->stroff, tab->strsize, 1)) return NULL;
    memcpy(s, v->bytes.data + tab->symoff + index * sizeof(*s), sizeof(*s));
    if ((s->n_type & (N_STAB | N_TYPE)) == N_SECT &&
        (!s->n_sect || s->n_sect > v->count)) return NULL;
    uint32_t i = s->n_un.n_strx;
    if (!i) return "";
    if (i >= tab->strsize) return NULL;
    const char *name = (const char *)v->bytes.data + tab->stroff + i;
    return memchr(name, 0, tab->strsize - i) ? name : NULL;
}

static DsStatus ds_view(DsBytes bytes, bool object, DsView *view) {
    *view = (DsView){.bytes = bytes};
    DsStatus bad = object ? DS_BAD_OBJECT : DS_BAD_IMAGE;
    struct mach_header_64 h;
    if (!bytes.data || bytes.size < sizeof(h)) return bad;
    memcpy(&h, bytes.data, sizeof(h));
    if (h.magic != MH_MAGIC_64 || h.cputype != CPU_TYPE_ARM64 ||
        (object ? h.filetype != MH_OBJECT : h.filetype != MH_EXECUTE && h.filetype != MH_DYLIB) ||
        h.sizeofcmds > bytes.size - sizeof(h) ||
        h.ncmds > h.sizeofcmds / sizeof(struct load_command)) return bad;

    size_t p = sizeof(h), end = p + h.sizeofcmds, count = 0;
    bool uuid = false;
    for (uint32_t i = 0; i < h.ncmds; ++i) {
        struct load_command lc;
        if (end - p < sizeof(lc)) return bad;
        const uint8_t *src = bytes.data + p;
        memcpy(&lc, src, sizeof(lc));
        if (lc.cmdsize < sizeof(lc) || (lc.cmdsize & 7) || lc.cmdsize > end - p) return bad;
        p += lc.cmdsize;
        if (lc.cmd == LC_UUID) {
            if (uuid || lc.cmdsize != sizeof(struct uuid_command)) return bad;
            uuid = true;
        } else if (lc.cmd == LC_SEGMENT_64) {
            struct segment_command_64 seg;
            if (!dsw_segment(&lc, src, &seg) ||
                !dsm_span(bytes, 0, seg.fileoff, seg.filesize, 1)) return bad;
            count += seg.nsects;
        } else if (lc.cmd == LC_SYMTAB) {
            struct symtab_command *t = &view->sym;
            if (t->cmd || lc.cmdsize != sizeof(*t)) return bad;
            memcpy(t, src, sizeof(*t));
            size_t stride = sizeof(struct nlist_64);
            if (!dsm_span(bytes, end, t->symoff, t->nsyms, stride) ||
                !dsm_span(bytes, end, t->stroff, t->strsize, 1) ||
                (t->nsyms && t->strsize && t->stroff < t->symoff + t->nsyms * stride &&
                 t->symoff < (size_t)t->stroff + t->strsize)) return bad;
        } else if (lc.cmd == LC_BUILD_VERSION) {
            struct build_version_command v;
            if (lc.cmdsize < sizeof(v)) return bad;
            memcpy(&v, src, sizeof(v));
            if (sizeof(v) + v.ntools * sizeof(struct build_tool_version) != lc.cmdsize) return bad;
        } else if ((lc.cmd == LC_VERSION_MIN_MACOSX || lc.cmd == LC_VERSION_MIN_IPHONEOS ||
                    lc.cmd == LC_VERSION_MIN_TVOS || lc.cmd == LC_VERSION_MIN_WATCHOS) &&
                   lc.cmdsize != sizeof(struct version_min_command)) return bad;
    }
    if (p != end) return bad;
    if (!object && !uuid) return DS_NO_UUID;
    if (count) {
        view->sections = calloc(count, sizeof(*view->sections));
        if (!view->sections) return DS_NO_MEMORY;
    }

    /* Keep section ordinals intact even for empty and zero-fill sections. */
    for (p = sizeof(h); p < end;) {
        const uint8_t *src = bytes.data + p;
        struct load_command lc;
        memcpy(&lc, src, sizeof(lc));
        p += lc.cmdsize;
        if (lc.cmd != LC_SEGMENT_64) continue;
        struct segment_command_64 seg;
        memcpy(&seg, src, sizeof(seg));
        src += sizeof(seg);
        for (uint32_t i = 0; i < seg.nsects; ++i) {
            struct section_64 *s = &view->sections[view->count++];
            memcpy(s, src + i * sizeof(*s), sizeof(*s));
            unsigned type = s->flags & SECTION_TYPE;
            bool zero = type == S_ZEROFILL || type == S_GB_ZEROFILL || type == S_THREAD_LOCAL_ZEROFILL;
            if (s->align > 31 || s->size > UINT64_MAX - s->addr ||
                (s->size && (s->addr < seg.vmaddr || s->size > seg.vmsize ||
                             s->addr - seg.vmaddr > seg.vmsize - s->size))) return bad;
            if (!zero && (!dsm_span(bytes, end, s->offset, s->size, 1) ||
                (s->size && (s->offset < seg.fileoff || s->size > seg.filesize ||
                             s->offset - seg.fileoff > seg.filesize - s->size)))) return bad;
            if (s->nreloc && (zero ||
                !dsm_span(bytes, end, s->reloff, s->nreloc, sizeof(struct relocation_info)))) return bad;
        }
    }
    for (uint32_t i = 0; i < view->sym.nsyms; ++i) {
        struct nlist_64 s;
        if (!ds_symbol(view, i, &s)) return bad;
        if ((s.n_type & (N_STAB | N_TYPE)) != N_SECT) continue;
        ++view->definitions;
        if (object) {
            const struct section_64 *sec = &view->sections[s.n_sect - 1];
            if (s.n_value < sec->addr || s.n_value - sec->addr > sec->size) return bad;
        }
    }
    return DS_OK;
}

typedef struct DsmSymbol {
    const char *name;
    uint64_t address, size;
    uint32_t section, group;
    uint32_t external;
    uint32_t private_external;
    bool ambiguous;
} DsmSymbol;

static bool dsm_temporary(const char *name) {
    if (*name == 'L') return true;
    if (strncmp(name, "ltmp", 4) || !name[4]) return false;
    for (name += 4; *name; ++name)
        if (*name < '0' || *name > '9') return false;
    return true;
}

static bool dsm_location(const DsView *v, const struct nlist_64 *s, DsmSymbol *item) {
    size_t first = 0, end = v->count;
    /* Debug-map records can retain an object ordinal after sections merge.
     * The linked address is authoritative in those records. */
    if (!(s->n_type & N_STAB)) {
        if (!s->n_sect || s->n_sect > v->count) return false;
        first = s->n_sect - 1;
        end = first + 1;
    }
    for (size_t i = first; i < end; ++i) {
        const struct section_64 *sec = &v->sections[i];
        if (s->n_value < sec->addr || s->n_value - sec->addr >= sec->size ||
            !strncmp(sec->segname, "__DWARF", 16)) continue;
        item->section = (uint32_t)i;
        item->address = s->n_value;
        item->size = sec->addr + sec->size - s->n_value;
        return true;
    }
    return false;
}

static size_t dsm_collect(const DsView *v, uint32_t first, uint32_t stop, bool stabs,
                          DsmSymbol *items) {
    size_t count = 0;
    DsmSymbol *function = NULL;
    for (uint32_t i = first; i < stop; ++i) {
        struct nlist_64 s;
        const char *name = ds_symbol(v, i, &s);
        if (!name) return SIZE_MAX;
        if (stabs) {
            if (s.n_type == N_FUN) {
                if (!*name && function && s.n_value && s.n_value < function->size)
                    function->size = s.n_value;
                function = NULL;
            } else if (s.n_type != N_STSYM && s.n_type != N_GSYM && s.n_type != N_LCSYM) continue;
        } else if ((s.n_type & (N_STAB | N_TYPE)) != N_SECT ||
                   (!(s.n_type & N_EXT) && dsm_temporary(name))) continue;
        if (!*name) continue;
        DsmSymbol *item = &items[count];
        *item = (DsmSymbol){
            .name = name,
            .external = (s.n_type & N_EXT) ? i + 1 : 0,
            .private_external = (!(s.n_type & N_EXT) && (s.n_type & N_PEXT)) ? i + 1 : 0
        };
        /* A zero-valued N_GSYM may refer to the external definition by name. */
        if (!(s.n_type == N_GSYM && !s.n_value) && !dsm_location(v, &s, item)) continue;
        if (s.n_type == N_FUN) function = item;
        ++count;
    }
    return count;
}

static int dsm_order(const void *a, const void *b) {
    const DsmSymbol *x = a, *y = b;
    if (x->section != y->section) return x->section < y->section ? -1 : 1;
    return (x->address > y->address) - (x->address < y->address);
}

/* Adjacent definitions bound each contribution. Names sharing an address
 * get the same extent and one slot in the resulting address map. */
static void dsm_bounds(DsmSymbol *items, size_t count) {
    for (size_t i = 1; i < count; ++i) {
        if (dsm_order(&items[i - 1], &items[i]) <= 0) continue;
        qsort(items, count, sizeof(*items), dsm_order);
        break;
    }
    for (size_t i = 0; i < count;) {
        size_t j = i + 1;
        while (j < count && !dsm_order(&items[i], &items[j])) ++j;
        uint64_t length = j < count && items[i].section == items[j].section
                            ? items[j].address - items[i].address : UINT64_MAX;
        for (size_t k = i; k < j; ++k)
            if (items[k].size && items[k].size < length) length = items[k].size;
        for (size_t k = i; k < j; ++k) {
            items[k].group = (uint32_t)i;
            if (items[k].size) items[k].size = length;
        }
        i = j;
    }
}

/* Each bucket holds a one-based record number. Only construction mutates
 * the index. Workers borrow names and addresses until the image is released. */
static size_t dsm_slot(const DsmIndex *index, const char *name) {
    uint64_t hash = UINT64_C(14695981039346656037);
    for (const unsigned char *p = (const unsigned char *)name; *p; ++p)
        hash = (hash ^ *p) * UINT64_C(1099511628211);
    size_t i = (size_t)hash & index->mask;
    while (index->buckets[i] && strcmp(index->items[index->buckets[i] - 1].name, name))
        i = (i + 1) & index->mask;
    return i;
}

static const DsmSymbol *dsm_find(const DsmIndex *index, const char *name) {
    if (!index->count) return NULL;
    uint32_t id = index->buckets[dsm_slot(index, name)];
    return id ? &index->items[id - 1] : NULL;
}

static void dsm_release(DsmIndex *index) {
    free(index->items);
    free(index->buckets);
    *index = (DsmIndex){0};
}

static DsStatus dsm_build(const DsView *v, DsmIndex *index, bool image) {
    if (!v->definitions || index->items) return DS_OK;
    DsmSymbol *items = calloc(v->definitions, sizeof(*items));
    if (!items) return DS_NO_MEMORY;
    size_t n = dsm_collect(v, 0, v->sym.nsyms, false, items);
    if (n == SIZE_MAX) {
        free(items);
        return image ? DS_BAD_IMAGE : DS_BAD_OBJECT;
    }
    dsm_bounds(items, n);
    size_t capacity = 2;
    while (capacity < 2 * n) capacity *= 2;
    uint32_t *slots = calloc(capacity, sizeof(*slots));
    if (!slots) { free(items); return DS_NO_MEMORY; }
    *index = (DsmIndex){items, slots, n, capacity - 1};
    for (size_t i = 0; i < n; ++i) {
        DsmSymbol *cur = &items[i];
        size_t slot = dsm_slot(index, cur->name);
        if (!slots[slot]) {
            slots[slot] = (uint32_t)i + 1;
            continue;
        }
        DsmSymbol *prev = &items[slots[slot] - 1];
        if (image ? prev->address != cur->address : prev->group != cur->group)
            prev->ambiguous = true;
        if (cur->size > prev->size) prev->size = cur->size;
        /* N_GSYM follows the first external definition in original nlist
         * order even when a local of the same name precedes it. */
        if (cur->external && (!prev->external || cur->external < prev->external))
            prev->external = cur->external;
        if (cur->private_external && (!prev->private_external || cur->private_external < prev->private_external))
            prev->private_external = cur->private_external;
    }
    return DS_OK;
}

static DsStatus ds_index(DsView *image) {
    return dsm_build(image, &image->index, true);
}

static void ds_unindex(DsView *image) {
    dsm_release(&image->index);
}

static DsStatus ds_map(const DsView *image, const DsView *obj, uint32_t first,
                       uint32_t stop, DsMapping **out, size_t *count) {
    *out = NULL;
    *count = 0;
    if (first > stop || stop > image->sym.nsyms) return DS_BAD_MAP;
    if ((first && first == stop) || !obj->definitions || !image->sym.nsyms) return DS_OK;
    bool stabs = first < stop;
    DsmIndex source = {0}, local = {0};
    const DsmIndex *defs = &image->index;
    DsmSymbol *linked = NULL;
    DsMapping *map = NULL;
    DsStatus status = dsm_build(obj, &source, false);
    if (status != DS_OK || !source.count) goto done;
    size_t m = source.count;
    bool need_index = !stabs;
    if (stabs) {
        linked = calloc(stop - first, sizeof(*linked));
        if (!linked) { status = DS_NO_MEMORY; goto done; }
        m = dsm_collect(image, first, stop, true, linked);
        if (m == SIZE_MAX) { status = DS_BAD_IMAGE; goto done; }
        if (!m) goto done;
        for (size_t i = 0; i < m; ++i)
            if (!linked[i].size) { need_index = true; break; }
    }
    /* A caller without a precomputed image index may still resolve a
     * single object. Never install a lazy index in a shared view. */
    if (need_index && !defs->items) {
        status = dsm_build(image, &local, true);
        if (status != DS_OK) goto done;
        defs = &local;
    }
    if (stabs) {
        for (size_t i = 0; need_index && i < m; ++i) {
            if (linked[i].size || !dsm_find(&source, linked[i].name)) continue;
            const DsmSymbol *def = dsm_find(defs, linked[i].name);
            uint32_t sym_idx = def ? (def->external ? def->external : def->private_external) : 0;
            if (!sym_idx) continue;
            struct nlist_64 s;
            if (!ds_symbol(image, sym_idx - 1, &s)) { status = DS_BAD_IMAGE; goto done; }
            dsm_location(image, &s, &linked[i]);
        }
        dsm_bounds(linked, m);
    }
    map = calloc(source.count, sizeof(*map));
    if (!map) { status = DS_NO_MEMORY; goto done; }
    for (size_t i = 0; i < m; ++i) {
        const DsmSymbol *from = stabs ? dsm_find(&source, linked[i].name) : &source.items[i];
        if (!from) continue;
        const DsmSymbol *to = stabs ? &linked[i] : dsm_find(defs, from->name);
        if (!to || !to->size) continue;
        DsMapping *entry = &map[from->group];
        if (from->ambiguous || to->ambiguous ||
            (entry->size && entry->linked_address != to->address)) {
            status = DS_BAD_MAP;
            goto done;
        }
        uint64_t size = from->size < to->size ? from->size : to->size;
        if (size > entry->size) *entry = (DsMapping){from->address, to->address, size};
    }
    for (size_t i = 0; i < source.count; ++i)
        if (map[i].size) map[(*count)++] = map[i];
    if (*count) { *out = map; map = NULL; }
done:
    free(map);
    free(linked);
    dsm_release(&local);
    dsm_release(&source);
    return status;
}

/* DWARF SECTIONS */

enum DsSectionId {
    DS_ABBREV, DS_INFO, DS_STR, DS_LINE, DS_LINE_STR, DS_RANGES, DS_RNGLISTS,
    DS_ADDR, DS_STR_OFFS, DS_LOCLISTS, DS_LOC, DS_SECTION_COUNT
};

static const char *const ds_names[DS_SECTION_COUNT] = {
    "__debug_abbrev", "__debug_info", "__debug_str", "__debug_line",
    "__debug_line_str", "__debug_ranges", "__debug_rnglists",
    "__debug_addr", "__debug_str_offs", "__debug_loclists", "__debug_loc"
};

typedef struct DsPart {
    uint8_t *data;
    size_t size;
    uint32_t base;
} DsPart;

/* DWARF OFFSETS */

/* All offsets on disk are little-endian DWARF32. Cursors stop at the
 * current contribution or subtable, even when more units follow it. */
typedef struct { uint8_t *at, *end; } DsoCursor;
typedef struct { uint32_t attr, form; } DsoField;
typedef struct {
    uint32_t code;
    size_t first, limit;
    bool children;
} DsoAbbrev;
typedef struct {
    DsoAbbrev *entries;
    DsoField *fields;
    size_t count, cap, used, field_cap;
    uint32_t offset;
    unsigned width;
    DsoAbbrev local_entries[32];
    DsoField local_fields[128];
} DsoTable;

static bool dso_read(DsoCursor *c, uint64_t n, uint64_t *value) {
    if (n > (uint64_t)(c->end - c->at)) return false;
    if (value) {
        if (n > sizeof(*value)) return false;
        *value = 0;
        memcpy(value, c->at, (size_t)n);
    }
    c->at += n;
    return true;
}

static bool dso_long_leb(DsoCursor *c, bool sign, uint64_t *value) {
    uint64_t v = 0;
    for (unsigned shift = 0; shift <= 63 && c->at < c->end; shift += 7) {
        unsigned byte = *c->at++;
        if (shift == 63 && byte && byte != (sign ? 127u : 1u)) return false;
        v |= (uint64_t)(byte & 127) << shift;
        if (byte < 128) {
            if (value) *value = v;
            return true;
        }
    }
    return false;
}

static inline bool dso_leb(DsoCursor *c, bool sign, uint64_t *value) {
    if (c->at == c->end) return false;
    if (*c->at >= 128) return dso_long_leb(c, sign, value);
    if (value) *value = *c->at;
    ++c->at;
    return true;
}

static DsStatus dso_unit(DsoCursor *src, DsoCursor *unit) {
    uint64_t len, version;
    if (!dso_read(src, 4, &len)) return DS_BAD_DWARF;
    if (len == UINT32_MAX) return DS_UNSUPPORTED;
    if (len >= 0xfffffff0u || len < 2 || len > (uint64_t)(src->end - src->at)) return DS_BAD_DWARF;
    *unit = (DsoCursor){src->at, src->at + len};
    src->at += len;
    if (!dso_read(unit, 2, &version)) return DS_BAD_DWARF;
    return version == 5 ? DS_OK : DS_UNSUPPORTED;
}

static DsStatus dso_patch(DsoCursor *c, const DsPart *target, bool base, uint32_t *old) {
    uint8_t *slot = c->at;
    uint64_t off;
    if (!dso_read(c, 4, &off) || !target->size || off > target->size ||
        (!base && off == target->size)) return DS_BAD_DWARF;
    if (old) *old = (uint32_t)off;
    uint32_t merged = target->base + (uint32_t)off;
    memcpy(slot, &merged, sizeof(merged));
    return DS_OK;
}

/* DW_FORM_sec_offset selects its target by attribute. Table bases can
 * point just past a header when a contribution contains no entries. */
static DsStatus dso_section(DsoCursor *c, DsPart *p, uint32_t attr) {
    switch (attr) {
    case 0x10: return dso_patch(c, &p[DS_LINE], false, NULL); /* stmt_list */
    case 0x72: return dso_patch(c, &p[DS_STR_OFFS], true, NULL);
    case 0x73: case 0x2133: return dso_patch(c, &p[DS_ADDR], true, NULL);
    case 0x74: return dso_patch(c, &p[DS_RNGLISTS], true, NULL);
    case 0x8c: return dso_patch(c, &p[DS_LOCLISTS], true, NULL);
    case 0x2c: case 0x55: case 0x2132: /* start_scope, ranges */
        return dso_patch(c, &p[p[DS_RNGLISTS].size ? DS_RNGLISTS : DS_RANGES], false, NULL);
    case 0x02: case 0x19: case 0x2a: case 0x38: case 0x40: case 0x46:
    case 0x48: case 0x4a: case 0x4d: case 0x4e: case 0x4f: case 0x50:
    case 0x51: case 0x71: case 0x7e: case 0x83: case 0x84: case 0x85: case 0x86:
        return dso_patch(c, &p[p[DS_LOCLISTS].size ? DS_LOCLISTS : DS_LOC], false, NULL);
    default: return DS_UNSUPPORTED;
    }
}

/* Consecutive fixed-width fields carry no offsets to patch. Collapse
 * them into a single bounds-checked skip when decoding an abbreviation. */
static unsigned dso_fixed(uint32_t form, unsigned width) {
    static const uint8_t bytes[] = {
        [0x05] = 2, [0x06] = 4, [0x07] = 8, [0x0b] = 1, [0x0c] = 1,
        [0x1e] = 16, [0x20] = 8, [0x25] = 1, [0x26] = 2, [0x27] = 3,
        [0x28] = 4, [0x29] = 1, [0x2a] = 2, [0x2b] = 3, [0x2c] = 4
    };
    if (form == 1) return width;
    return form < sizeof(bytes) ? bytes[form] : 0;
}

static DsStatus dso_other(DsoCursor *c, DsPart *p, DsoField f, unsigned width, size_t cu_size) {
    uint64_t n;
    switch (f.form) {
    case 0x03: case 0x04: case 0x0a: /* block2, block4, block1 */
        if (!dso_read(c, f.form == 3 ? 2 : f.form == 4 ? 4 : 1, &n)) return DS_BAD_DWARF;
        break;
    case 0x08: {
        uint8_t *end = memchr(c->at, 0, (size_t)(c->end - c->at));
        if (!end) return DS_BAD_DWARF;
        c->at = end + 1;
        return DS_OK;
    }
    case 0x0d: case 0x21: return dso_leb(c, true, NULL) ? DS_OK : DS_BAD_DWARF;
    case 0x10: return dso_patch(c, &p[DS_INFO], false, NULL);
    case 0x11: case 0x12: case 0x14: case 0x15: {
        bool ok = f.form == 0x15 ? dso_leb(c, false, &n) : dso_read(c, 1u << (f.form - 0x11), &n);
        return ok && n >= 12 && n < cu_size ? DS_OK : DS_BAD_DWARF;
    }
    case 0x17: return dso_section(c, p, f.attr);
    case 0x19: return DS_OK;
    case 0x1f: return dso_patch(c, &p[DS_LINE_STR], false, NULL);
    case 0x1f01: case 0x1f02: return dso_leb(c, false, NULL) ? DS_OK : DS_BAD_DWARF;
    default:
        n = dso_fixed(f.form, width);
        if (!n) return DS_UNSUPPORTED;
    }
    return dso_read(c, n, NULL) ? DS_OK : DS_BAD_DWARF;
}

/* Keep common DIE operands inline, including the constant-size ref4 read. */
static inline DsStatus dso_form(DsoCursor *c, DsPart *p, DsoField f, unsigned width, size_t cu_size) {
    uint64_t n;
    if (!f.form) return dso_read(c, f.attr, NULL) ? DS_OK : DS_BAD_DWARF;
    while (f.form == 0x16) {
        if (!dso_leb(c, false, &n) || n > UINT32_MAX) return DS_BAD_DWARF;
        f.form = (uint32_t)n;
    }
    switch (f.form) {
    case 0x09: case 0x18: /* block, exprloc */
        return dso_leb(c, false, &n) && dso_read(c, n, NULL) ? DS_OK : DS_BAD_DWARF;
    case 0x0e: return dso_patch(c, &p[DS_STR], false, NULL);
    case 0x0f: case 0x1a: case 0x1b: case 0x22: case 0x23:
        return dso_leb(c, false, NULL) ? DS_OK : DS_BAD_DWARF;
    case 0x13:
        return dso_read(c, 4, &n) && n >= 12 && n < cu_size ? DS_OK : DS_BAD_DWARF;
    default: return dso_other(c, p, f, width, cu_size);
    }
}

static void *dso_grow(void *ptr, size_t *cap, size_t width) {
    if (*cap > SIZE_MAX / width / 2) return NULL;
    size_t next = *cap ? *cap * 2 : 32;
    void *mem = realloc(ptr, next * width);
    if (mem) *cap = next;
    return mem;
}

static void *dso_expand(void *ptr, void *local, size_t *cap, size_t width) {
    if (ptr != local) return dso_grow(ptr, cap, width);
    size_t count = *cap;
    void *mem = dso_grow(NULL, cap, width);
    if (mem) memcpy(mem, local, count * width);
    return mem;
}

static int dso_compare(const void *a, const void *b) {
    uint32_t x = ((const DsoAbbrev *)a)->code, y = ((const DsoAbbrev *)b)->code;
    return (x > y) - (x < y);
}

/* Decode each shared table once. Omit attributes with no payload in a DIE. */
static DsStatus dso_abbrevs(DsoTable *t, const DsPart *s, uint32_t offset, unsigned width) {
    if (t->count && t->offset == offset && t->width == width) return DS_OK;
    t->width = width;
    t->count = t->used = 0;
    t->offset = offset;
    DsoCursor c = {s->data + offset, s->data + s->size};
    bool sorted = true;
    for (;;) {
        uint64_t code, tag, children;
        if (!dso_leb(&c, false, &code) || code > UINT32_MAX) return DS_BAD_DWARF;
        if (!code) break;
        if (!dso_leb(&c, false, &tag) || !tag || !dso_read(&c, 1, &children) || children > 1)
            return DS_BAD_DWARF;
        size_t first = t->used;
        for (;;) {
            uint64_t attr, form;
            if (!dso_leb(&c, false, &attr) || !dso_leb(&c, false, &form) ||
                attr > UINT32_MAX || form > UINT32_MAX) return DS_BAD_DWARF;
            if (!attr && !form) break;
            if (!attr || !form) return DS_BAD_DWARF;
            if (form == 0x19) continue;
            if (form == 0x21) {
                if (!dso_leb(&c, true, NULL)) return DS_BAD_DWARF;
                continue;
            }
            unsigned fixed = dso_fixed((uint32_t)form, width);
            if (fixed) {
                if (t->used > first) {
                    DsoField *last = &t->fields[t->used - 1];
                    if (!last->form && last->attr <= UINT32_MAX - fixed) {
                        last->attr += fixed;
                        continue;
                    }
                }
                attr = fixed;
                form = 0; /* internal skip, never a valid input form */
            }
            if (t->used == t->field_cap) {
                DsoField *fields = dso_expand(t->fields, t->local_fields, &t->field_cap, sizeof(*fields));
                if (!fields) return DS_NO_MEMORY;
                t->fields = fields;
            }
            t->fields[t->used++] = (DsoField){(uint32_t)attr, (uint32_t)form};
        }
        if (t->count == t->cap) {
            DsoAbbrev *entries = dso_expand(t->entries, t->local_entries, &t->cap, sizeof(*entries));
            if (!entries) return DS_NO_MEMORY;
            t->entries = entries;
        }
        if (t->count && code < t->entries[t->count - 1].code) sorted = false;
        t->entries[t->count++] = (DsoAbbrev){(uint32_t)code, first, t->used, children != 0};
    }
    if (!sorted) qsort(t->entries, t->count, sizeof(*t->entries), dso_compare);
    for (size_t i = 1; i < t->count; ++i)
        if (t->entries[i - 1].code == t->entries[i].code) return DS_BAD_DWARF;
    return t->count ? DS_OK : DS_BAD_DWARF;
}

static DsStatus dso_info(DsoCursor c, DsPart *p, DsoTable *t) {
    size_t size = (size_t)(c.end - c.at) + 6;
    uint64_t kind, width;
    uint32_t offset;
    if (!dso_read(&c, 1, &kind) || !dso_read(&c, 1, &width) ||
        (width != 4 && width != 8) || dso_patch(&c, &p[DS_ABBREV], false, &offset) != DS_OK)
        return DS_BAD_DWARF;
    if (kind == 2 || kind == 6) {
        uint64_t type;
        if (!dso_read(&c, 8, NULL) || !dso_read(&c, 4, &type) || type < 24 || type >= size)
            return DS_BAD_DWARF;
    } else if (kind == 4 || kind == 5) {
        if (!dso_read(&c, 8, NULL)) return DS_BAD_DWARF;
    } else if (kind != 1 && kind != 3) return DS_UNSUPPORTED;
    DsStatus st = dso_abbrevs(t, &p[DS_ABBREV], offset, (unsigned)width);
    if (st != DS_OK) return st;
    size_t depth = 0;
    do {
        uint64_t code;
        if (!dso_leb(&c, false, &code) || code > UINT32_MAX) return DS_BAD_DWARF;
        if (!code) {
            if (!depth) return DS_BAD_DWARF;
            --depth;
            continue;
        }
        DsoAbbrev key = {.code = (uint32_t)code};
        const DsoAbbrev *a = code <= t->count && t->entries[code - 1].code == code ?
            &t->entries[code - 1] : bsearch(&key, t->entries, t->count, sizeof(*a), dso_compare);
        if (!a) return DS_BAD_DWARF;
        for (size_t i = a->first; i < a->limit; ++i) {
            st = dso_form(&c, p, t->fields[i], (unsigned)width, size);
            if (st != DS_OK) return st;
        }
        if (a->children) ++depth;
    } while (depth);
    return c.at == c.end ? DS_OK : DS_BAD_DWARF;
}

static DsStatus dso_rows(DsoCursor *c, DsPart *p, unsigned width,
                         const DsoField *fields, unsigned count, uint64_t rows) {
    if (rows > (uint64_t)(c->end - c->at)) return DS_BAD_DWARF;
    for (uint64_t i = 0; i < rows; ++i) {
        uint8_t *start = c->at;
        for (unsigned j = 0; j < count; ++j) {
            DsStatus st = dso_form(c, p, fields[j], width, 0);
            if (st != DS_OK) return st;
        }
        if (c->at == start) return DS_BAD_DWARF;
    }
    return DS_OK;
}

static DsStatus dso_line(DsoCursor c, DsPart *p) {
    uint64_t width, segment, length;
    if (!dso_read(&c, 1, &width) || !dso_read(&c, 1, &segment) || !dso_read(&c, 4, &length) ||
        (width != 4 && width != 8) || length < 6 || length > (uint64_t)(c.end - c.at))
        return DS_BAD_DWARF;
    DsoCursor h = {c.at, c.at + length};
    c.at = h.end;
    unsigned base = h.at[5];
    if (!h.at[0] || !h.at[1] || !h.at[4] || !base) return DS_BAD_DWARF;
    const uint8_t *operands = h.at + 6;
    if (!dso_read(&h, 6 + base - 1, NULL)) return DS_BAD_DWARF;
    DsoField fields[UINT8_MAX];
    uint64_t count = 0;
    for (unsigned table = 0; table < 2; ++table) {
        uint64_t rows;
        if (!dso_read(&h, 1, &count)) return DS_BAD_DWARF;
        for (size_t i = 0; i < count; ++i) {
            uint64_t content, form;
            if (!dso_leb(&h, false, &content) || !content || !dso_leb(&h, false, &form) ||
                !form || form > UINT32_MAX) return DS_BAD_DWARF;
            fields[i] = (DsoField){0, (uint32_t)form};
        }
        if (!dso_leb(&h, false, &rows)) return DS_BAD_DWARF;
        DsStatus st = dso_rows(&h, p, (unsigned)width, fields, (unsigned)count, rows);
        if (st != DS_OK) return st;
    }
    if (h.at != h.end) return DS_BAD_DWARF;
    while (c.at < c.end) {
        unsigned op = *c.at++;
        if (op >= base) continue;
        if (!op) {
            uint64_t n;
            if (!dso_leb(&c, false, &n) || !n || n > (uint64_t)(c.end - c.at)) return DS_BAD_DWARF;
            DsoCursor ext = {c.at + 1, c.at + n};
            if ((*c.at == 1 && n != 1) || (*c.at == 2 && n != 1 + width + segment))
                return DS_BAD_DWARF;
            if (*c.at == 3) { /* DW_LNE_define_file uses the file entry format. */
                DsStatus st = dso_rows(&ext, p, (unsigned)width, fields, (unsigned)count, 1);
                if (st != DS_OK) return st;
                if (ext.at != ext.end) return DS_BAD_DWARF;
            }
            c.at += n;
        } else if (op == 9) {
            if (!dso_read(&c, 2, NULL)) return DS_BAD_DWARF;
        } else {
            for (unsigned i = 0; i < operands[op - 1]; ++i)
                if (!dso_leb(&c, op == 3, NULL)) return DS_BAD_DWARF;
        }
    }
    return DS_OK;
}

static DsStatus dso_offsets(DsoCursor c, DsPart *p) {
    uint64_t padding;
    if (!dso_read(&c, 2, &padding) || padding || (c.end - c.at) % 4) return DS_BAD_DWARF;
    while (c.at < c.end)
        if (dso_patch(&c, &p[DS_STR], false, NULL) != DS_OK) return DS_BAD_DWARF;
    return DS_OK;
}

/* Address entries have already been relocated. Range and location list
 * offsets are relative to their local offset table, so only check bounds. */
static DsStatus dso_index_table(DsoCursor c, enum DsSectionId id) {
    uint64_t width, segment;
    if (!dso_read(&c, 1, &width) || !dso_read(&c, 1, &segment) || (width != 4 && width != 8))
        return DS_BAD_DWARF;
    if (id == DS_ADDR)
        return (uint64_t)(c.end - c.at) % (width + segment) ? DS_BAD_DWARF : DS_OK;
    uint64_t count;
    if (!dso_read(&c, 4, &count)) return DS_BAD_DWARF;
    uint64_t size = (uint64_t)(c.end - c.at);
    if (count > size / 4) return DS_BAD_DWARF;
    for (uint64_t i = 0; i < count; ++i) {
        uint64_t off;
        if (!dso_read(&c, 4, &off) || off < count * 4 || off >= size) return DS_BAD_DWARF;
    }
    return c.at < c.end && c.end[-1] ? DS_BAD_DWARF : DS_OK;
}

static DsStatus ds_rebase(DsPart *p) {
    for (unsigned i = 0; i < DS_SECTION_COUNT; ++i) {
        if (p[i].size > UINT32_MAX - p[i].base) return DS_OVERFLOW;
        if (p[i].size && (!p[i].data || ((i == DS_STR || i == DS_LINE_STR) &&
                                          p[i].data[p[i].size - 1]))) return DS_BAD_DWARF;
    }
    static const enum DsSectionId ids[] = {
        DS_INFO, DS_LINE, DS_STR_OFFS, DS_ADDR, DS_RNGLISTS, DS_LOCLISTS
    };
    DsoTable table;
    table.entries = table.local_entries;
    table.fields = table.local_fields;
    table.cap = sizeof(table.local_entries) / sizeof(*table.entries);
    table.field_cap = sizeof(table.local_fields) / sizeof(*table.fields);
    table.count = 0;
    DsStatus st = DS_OK;
    for (size_t i = 0; i < sizeof(ids) / sizeof(*ids) && st == DS_OK; ++i) {
        DsPart *s = &p[ids[i]];
        if (!s->size) continue;
        DsoCursor src = {s->data, s->data + s->size};
        while (src.at < src.end && st == DS_OK) {
            DsoCursor unit;
            st = dso_unit(&src, &unit);
            if (st != DS_OK) break;
            if (ids[i] == DS_INFO) st = dso_info(unit, p, &table);
            else if (ids[i] == DS_LINE) st = dso_line(unit, p);
            else if (ids[i] == DS_STR_OFFS) st = dso_offsets(unit, p);
            else st = dso_index_table(unit, ids[i]);
        }
    }
    if (table.entries != table.local_entries) free(table.entries);
    if (table.fields != table.local_fields) free(table.fields);
    return st;
}

/* OBJECT LINKER */

typedef struct DsContribution {
    uint32_t sizes[DS_SECTION_COUNT];
} DsContribution;

typedef struct DsMerge {
    DsContribution *contributions;
    size_t count;
    DebugSections debug;
    size_t capacity[DS_SECTION_COUNT];
} DsMerge;

/* Contributions are fixed up in their final buffers. No pointers into
 * previous contributions survive a realloc. */
static DsStatus ds_append(DsMerge *merge, DsPart *p, unsigned id, DsBytes bytes) {
    DebugSection *dest = &merge->debug.sections[id];
    if (bytes.size > UINT32_MAX - dest->size) return DS_OVERFLOW;
    size_t n = bytes.size + dest->size;
    if (n > merge->capacity[id]) {
        size_t cap = merge->capacity[id] ? 2 * merge->capacity[id] : 512;
        if (cap < n) cap = n;
        if (cap > UINT32_MAX) cap = UINT32_MAX;
        uint8_t *next = realloc(dest->data, cap);
        if (!next) return DS_NO_MEMORY;
        dest->data = next;
        merge->capacity[id] = cap;
    }
    dest->name = ds_names[id];
    *p = (DsPart){dest->data + dest->size, bytes.size, (uint32_t)dest->size};
    memcpy(p->data, bytes.data, bytes.size);
    dest->size = n;
    return DS_OK;
}

static bool ds_contains(const struct section_64 *s, uint64_t address, uint64_t length) {
    return address >= s->addr && length <= s->size && address - s->addr <= s->size - length;
}

static bool ds_mapped(const DsView *v, uint64_t addr, uint64_t size, bool code) {
    if (!size || addr > UINT64_MAX - size) return false;
    for (size_t i = 0; i < v->count; ++i) {
        const struct section_64 *s = &v->sections[i];
        if (!ds_contains(s, addr, size) || !strncmp(s->segname, "__DWARF", 16)) continue;
        if (!code || (s->flags & (S_ATTR_PURE_INSTRUCTIONS | S_ATTR_SOME_INSTRUCTIONS)) ||
            !strncmp(s->sectname, "__text", 16)) return true;
    }
    return false;
}

static int ds_compare_map(const void *a, const void *b) {
    uint64_t x = ((const DsMapping *)a)->object_address;
    uint64_t y = ((const DsMapping *)b)->object_address;
    return (x > y) - (x < y);
}

static DsStatus ds_validate_map(const DsView *image, const DsView *obj,
                                DsMapping *map, size_t count) {
    if (!count) return DS_BAD_MAP;
    for (size_t i = 1; i < count; ++i) {
        if (map[i - 1].object_address <= map[i].object_address) continue;
        qsort(map, count, sizeof(*map), ds_compare_map);
        break;
    }
    uint64_t end = 0;
    for (size_t i = 0; i < count; ++i) {
        const DsMapping *m = &map[i];
        if (m->object_address < end ||
            !ds_mapped(obj, m->object_address, m->size, false) ||
            !ds_mapped(image, m->linked_address, m->size, false)) return DS_BAD_MAP;
        end = m->object_address + m->size;
    }
    return DS_OK;
}

/* Resolve the byte before a half-open endpoint. Adjacent atoms in an
 * object need not be adjacent in the linked image. */
static bool ds_translate(const DsMapping *map, size_t count, uint64_t addr,
                         bool high, uint64_t *out) {
    if (high && !addr) return false;
    uint64_t key = addr - high;
    size_t lo = 0, hi = count;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        const DsMapping *m = map + mid;
        if (key < m->object_address) hi = mid;
        else if (key - m->object_address >= m->size) lo = mid + 1;
        else {
            *out = m->linked_address + (addr - m->object_address);
            return true;
        }
    }
    return false;
}

static DsStatus ds_relocate(const DsView *obj, const struct section_64 *sec,
                            unsigned id, DsPart part, const DsMapping *map, size_t count,
                            bool allow_dead) {
    if (!sec->nreloc) return DS_OK;
    if (sec->reloff > obj->bytes.size ||
        sec->nreloc > (obj->bytes.size - sec->reloff) / sizeof(struct relocation_info))
        return DS_BAD_OBJECT;
    const uint8_t *rel = obj->bytes.data + sec->reloff;
    for (size_t i = 0; i < sec->nreloc; ++i) {
        struct relocation_info r;
        memcpy(&r, rel + i * sizeof(r), sizeof(r));
        if (r.r_pcrel || r.r_type != ARM64_RELOC_UNSIGNED || r.r_length != 3)
            return DS_UNSUPPORTED;
        if (r.r_address < 0 || part.size < 8 || (size_t)r.r_address > part.size - 8)
            return DS_BAD_OBJECT;
        uint8_t *place = part.data + r.r_address;
        uint64_t addr, linked;
        memcpy(&addr, place, sizeof(addr));
        unsigned ordinal = r.r_symbolnum;
        if (r.r_extern) {
            struct nlist_64 sym;
            if (!ds_symbol(obj, ordinal, &sym) || (sym.n_type & (N_STAB | N_TYPE)) != N_SECT ||
                sym.n_value > UINT64_MAX - addr) return DS_BAD_OBJECT;
            ordinal = sym.n_sect;
            addr += sym.n_value;
        }
        bool high = id == DS_RANGES && r.r_address % 16 == 8;
        if (!ordinal || ordinal > obj->count || addr < high ||
            !ds_contains(&obj->sections[ordinal - 1], addr - high, 1)) return DS_BAD_OBJECT;
        if (!ds_translate(map, count, addr, high, &linked)) {
            if (!allow_dead) return DS_BAD_MAP;
            /* Dead-stripped atoms are omitted from STABS debug maps; mark their
             * debug address with the DWARF tombstone so live entries remain valid. */
            linked = UINT64_MAX;
        }
        memcpy(place, &linked, sizeof(linked));
    }
    return DS_OK;
}

static DsStatus ds_merge_object(DsMerge *merge, const DsView *obj,
                                const DsMapping *map, size_t count, bool allow_dead) {
    DsPart p[DS_SECTION_COUNT] = {0};
    for (size_t i = 0; i < obj->count; ++i) {
        const struct section_64 *s = &obj->sections[i];
        if (!s->size || strncmp(s->segname, "__DWARF", 16)) continue;
        unsigned id = 0;
        while (id < DS_SECTION_COUNT && strncmp(s->sectname, ds_names[id], 16)) ++id;
        if (id == DS_SECTION_COUNT) continue;
        if (p[id].data || s->offset > obj->bytes.size || s->size > obj->bytes.size - s->offset ||
            (s->flags & SECTION_TYPE) != S_REGULAR) return DS_BAD_OBJECT;
        DsBytes src = {obj->bytes.data + s->offset, (size_t)s->size};
        DsStatus status = ds_append(merge, &p[id], id, src);
        if (status != DS_OK) return status;
        status = ds_relocate(obj, s, id, p[id], map, count, allow_dead);
        if (status != DS_OK) return status;
    }
    if (!p[DS_INFO].size || !p[DS_ABBREV].size) return DS_BAD_DWARF;
    if (!merge->contributions) return ds_rebase(p);
    DsContribution *entry = &merge->contributions[merge->count++];
    for (size_t i = 0; i < DS_SECTION_COUNT; ++i) entry->sizes[i] = (uint32_t)p[i].size;
    return DS_OK;
}

static DsStatus ds_add_object(DsMerge *merge, const DsView *image, const DsObject *input,
                              uint32_t first, uint32_t stop) {
    DsView obj = {0};
    DsMapping *map = NULL;
    size_t count = input->map_count;
    if (!input->object.data || (count && !input->map)) return DS_INVALID_ARGUMENT;
    if (count > SIZE_MAX / sizeof(*map)) return DS_OVERFLOW;
    DsStatus result = ds_view(input->object, true, &obj);
    if (result != DS_OK) goto done;
    if (count) {
        map = malloc(count * sizeof(*map));
        if (!map) { result = DS_NO_MEMORY; goto done; }
        memcpy(map, input->map, count * sizeof(*map));
    } else {
        result = ds_map(image, &obj, first, stop, &map, &count);
        if (result != DS_OK || (!count && first < stop)) goto done;
    }
    bool allow_dead = !input->map_count && first < stop;
    result = ds_validate_map(image, &obj, map, count);
    if (result == DS_OK) result = ds_merge_object(merge, &obj, map, count, allow_dead);
done:
    free(map);
    free(obj.sections);
    return result;
}

/* Compact the sparse section table once, immediately before serialization. */
static DsStatus ds_finish(DsMerge *merge, DsBytes image, uint8_t **out, size_t *size) {
    DebugSections *debug = &merge->debug;
    if (!debug->sections[DS_INFO].size) return DS_BAD_MAP;
    debug->count = 0;
    for (unsigned i = 0; i < DS_SECTION_COUNT; ++i)
        if (debug->sections[i].size) debug->sections[debug->count++] = debug->sections[i];
    return ds_companion(image, debug, out, size);
}

const char *dsym_status_string(DsStatus status) {
    switch (status) {
        case DS_OK: return "success";
        case DS_INVALID_ARGUMENT: return "invalid argument";
        case DS_BAD_IMAGE: return "invalid linked image";
        case DS_NO_UUID: return "missing image UUID";
        case DS_BAD_OBJECT: return "invalid object file";
        case DS_BAD_MAP: return "missing or inconsistent debug map";
        case DS_BAD_DWARF: return "invalid debug information";
        case DS_UNSUPPORTED: return "unsupported object or debug format";
        case DS_OVERFLOW: return "output exceeds the format limit";
        case DS_NO_MEMORY: return "out of memory";
        case DS_IO: return "cannot read input or create a new bundle";
    }
    return "unknown error";
}

typedef struct DsGroup {
    const char *path;
    uint32_t first, stop;
} DsGroup;

static DsStatus ds_objects(const DsView *image, const DsObject *objects, const DsGroup *groups,
                           size_t count, uint8_t **out, size_t *size);

DsStatus dsym_build(const DsOptions *options, uint8_t **out, size_t *size) {
    if (out) *out = NULL;
    if (size) *size = 0;
    if (!out || !size || !options || !options->image.data ||
        (!!options->unit_count == !!options->object_count) ||
        (options->object_count && !options->objects) ||
        (options->unit_count && !options->units)) return DS_INVALID_ARGUMENT;
    if (options->object_count > UINT32_MAX || options->unit_count > UINT32_MAX)
        return DS_OVERFLOW;

    DsView image = {0};
    DsStatus status = ds_view(options->image, false, &image);
    if (status != DS_OK) goto done;
    if (options->unit_count) {
        for (size_t i = 0; i < options->unit_count; ++i) {
            const DebugUnit *u = options->units + i;
            if ((u->function_count && !u->functions) || u->function_count > UINT32_MAX) {
                status = DS_INVALID_ARGUMENT;
                goto done;
            }
            for (size_t j = 0; j < u->function_count; ++j) {
                const DebugFunction *f = u->functions + j;
                if (!ds_mapped(&image, f->offset, f->size, true)) {
                    status = DS_BAD_MAP;
                    goto done;
                }
            }
        }
        DebugSections debug;
        if (!debug_info_link(options->units, options->unit_count, &debug)) status = DS_BAD_DWARF;
        else {
            status = ds_companion(image.bytes, &debug, out, size);
            debug_info_free(&debug);
        }
    } else {
        for (size_t i = 0; i < options->object_count; ++i) {
            if (!options->objects[i].map_count) {
                status = ds_index(&image);
                if (status != DS_OK) goto done;
                break;
            }
        }
        status = ds_objects(&image, options->objects, NULL, options->object_count, out, size);
    }
done:
    ds_unindex(&image);
    free(image.sections);
    return status;
}

DsStatus dsym_write(const DsOptions *options, const char *bundle_path, const char *name) {
    uint8_t *out;
    size_t size;
    DsStatus status = dsym_build(options, &out, &size);
    if (status == DS_OK) status = ds_bundle(bundle_path, name, (DsBytes){out, size});
    free(out);
    return status;
}

typedef struct DsFile {
    DsBytes bytes;
    uint8_t *buffer;
    size_t capacity;
    void *mapping;
} DsFile;

static void ds_close(DsFile *f) {
    if (f->mapping) munmap(f->mapping, f->bytes.size);
    free(f->buffer);
    *f = (DsFile){0};
}

/* Reuse one small read buffer across object files. Map large inputs
 * so that only the pages referenced by their debug maps are read. */
static DsStatus ds_read(DsFile *f, const char *name) {
    if (f->mapping) ds_close(f);
    int fd = open(name, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0) return DS_IO;
    DsStatus status = DS_IO;
    struct stat st;
    if (fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_size <= 0) goto done;
    size_t size = (size_t)st.st_size;
    if (size >= 128 * 1024) {
        void *map = mmap(NULL, size, PROT_READ, MAP_PRIVATE, fd, 0);
        if (map == MAP_FAILED) goto done;
        f->mapping = map;
        f->bytes = (DsBytes){map, size};
    } else {
        if (size > f->capacity) {
            size_t cap = size < 16384 ? 16384 : size;
            uint8_t *next = realloc(f->buffer, cap);
            if (!next) { status = DS_NO_MEMORY; goto done; }
            f->buffer = next;
            f->capacity = cap;
        }
        size_t used = 0;
        while (used < size) {
            ssize_t n = read(fd, f->buffer + used, size - used);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) goto done;
            used += (size_t)n;
        }
        f->bytes = (DsBytes){f->buffer, size};
    }
    status = DS_OK;
done:
    close(fd);
    return status;
}

static bool ds_decimal(const char *s, size_t n, size_t *out) {
    size_t x = 0, i = 0;
    for (; i < n && s[i] >= '0' && s[i] <= '9'; ++i) {
        unsigned digit = (unsigned)(s[i] - '0');
        if (x > (SIZE_MAX - digit) / 10) return false;
        x = 10 * x + digit;
    }
    if (!i) return false;
    while (i < n && s[i] == ' ') ++i;
    *out = x;
    return i == n;
}

typedef struct DsInput {
    DsFile file;
    char library[PATH_MAX];
    size_t cursor;
} DsInput;

/* N_OSO names members as path(member.o). Reuse the library mapping and
 * resume at the following member when presented in link order. */
static DsStatus ds_input(DsInput *in, const char *path, DsBytes *out) {
    size_t len = strlen(path);
    const char *left = len && path[len - 1] == ')' ? strrchr(path, '(') : NULL;
    if (!left) {
        in->library[0] = 0;
        DsStatus status = ds_read(&in->file, path);
        if (status == DS_OK) *out = in->file.bytes;
        return status;
    }
    size_t prefix = (size_t)(left - path);
    if (!prefix || prefix >= sizeof(in->library) || len - prefix <= 2) return DS_BAD_MAP;
    if (strlen(in->library) != prefix || memcmp(in->library, path, prefix)) {
        memcpy(in->library, path, prefix);
        in->library[prefix] = 0;
        DsStatus status = ds_read(&in->file, in->library);
        if (status != DS_OK) return status;
        if (in->file.bytes.size < SARMAG || memcmp(in->file.bytes.data, ARMAG, SARMAG))
            return DS_BAD_OBJECT;
        in->cursor = SARMAG;
    }

    const DsBytes b = in->file.bytes;
    size_t at = in->cursor;
    for (unsigned pass = 0; pass < 2; ++pass) {
        size_t end = pass ? in->cursor : b.size;
        while (at < end) {
            struct ar_hdr h;
            if (end - at < sizeof(h)) return DS_BAD_OBJECT;
            memcpy(&h, b.data + at, sizeof(h));
            at += sizeof(h);
            size_t size;
            if (memcmp(h.ar_fmag, ARFMAG, sizeof(h.ar_fmag)) ||
                !ds_decimal(h.ar_size, sizeof(h.ar_size), &size) || size > end - at)
                return DS_BAD_OBJECT;
            if ((size & 1) && size == end - at) return DS_BAD_OBJECT;
            const uint8_t *data = b.data + at;
            at += size + (size & 1);
            const char *name = h.ar_name;
            size_t n = sizeof(h.ar_name);
            if (!memcmp(name, "#1/", 3)) {
                if (!ds_decimal(name + 3, n - 3, &n) || n > size) return DS_BAD_OBJECT;
                name = (const char *)data;
                data += n;
                size -= n;
                while (n && !name[n - 1]) --n;
            } else {
                while (n && name[n - 1] == ' ') --n;
                if (n && name[n - 1] == '/') --n;
            }
            if (n == len - prefix - 2 && !memcmp(name, left + 1, n)) {
                in->cursor = at;
                *out = (DsBytes){data, size};
                return DS_OK;
            }
        }
        at = SARMAG;
    }
    return DS_BAD_MAP;
}

/* Partition into contiguous ranges so the byte order follows the debug
 * map regardless of scheduling. Workers never share cursors or buffers. */
enum { DS_MAX_WORKERS = 16 };

static size_t ds_worker_count(size_t count) {
    if (count < 32) return 1;
    size_t n = 4;
#if defined(__APPLE__)
    int ncpu = 0;
    size_t sz = sizeof(ncpu);
    if (sysctlbyname("hw.perflevel0.logicalcpu", &ncpu, &sz, NULL, 0) != 0 || ncpu <= 0) {
        sz = sizeof(ncpu);
        if (sysctlbyname("hw.ncpu", &ncpu, &sz, NULL, 0) != 0 || ncpu <= 0) ncpu = 4;
    }
    n = (size_t)ncpu;
#endif
    size_t cap = count / 8;
    if (cap < 1) cap = 1;
    if (n > cap) n = cap;
    if (n > DS_MAX_WORKERS) n = DS_MAX_WORKERS;
    return n;
}
typedef struct DsJob {
    const DsView *image;
    const DsGroup *groups;
    const DsObject *objects;
    size_t count;
    DsMerge merge;
    DebugSections *dest;
    uint32_t prefix[DS_SECTION_COUNT];
    DsStatus status;
} DsJob;

static void *ds_collect(void *arg) {
    DsJob *job = arg;
    DsInput in = {0};
    for (size_t i = 0; i < job->count; ++i) {
        if (job->groups) {
            const DsGroup *g = &job->groups[i];
            DsObject obj = {.name = g->path};
            job->status = ds_input(&in, g->path, &obj.object);
            if (job->status == DS_OK)
                job->status = ds_add_object(&job->merge, job->image, &obj, g->first, g->stop);
        } else {
            job->status = ds_add_object(&job->merge, job->image, job->objects + i, 0, 0);
        }
        if (job->status != DS_OK) break;
    }
    ds_close(&in.file);
    return NULL;
}

/* The sizes of all preceding blocks are known now. Copy once and apply
 * the section fixups in parallel, with each worker owning disjoint bytes. */
static void *ds_fix(void *arg) {
    DsJob *job = arg;
    for (size_t i = 0; i < DS_SECTION_COUNT; ++i) {
        const DebugSection *src = &job->merge.debug.sections[i];
        if (src->size)
            memcpy(job->dest->sections[i].data + job->prefix[i], src->data, src->size);
    }
    for (size_t j = 0; j < job->merge.count; ++j) {
        DsPart p[DS_SECTION_COUNT] = {0};
        for (size_t i = 0; i < DS_SECTION_COUNT; ++i) {
            uint32_t n = job->merge.contributions[j].sizes[i];
            if (!n) continue;
            uint32_t offset = job->prefix[i];
            p[i] = (DsPart){job->dest->sections[i].data + offset, n, offset};
            job->prefix[i] += n;
        }
        job->status = ds_rebase(p);
        if (job->status != DS_OK) break;
    }
    return NULL;
}

static DsStatus ds_parallel(DsJob *jobs, size_t n, void *(*fn)(void *)) {
    pthread_t thread[DS_MAX_WORKERS];
    bool started[DS_MAX_WORKERS] = {0};
    for (size_t i = 1; i < n; ++i)
        started[i] = pthread_create(&thread[i], NULL, fn, jobs + i) == 0;
    for (size_t i = 0; i < n; ++i)
        if (!started[i]) fn(jobs + i);
    for (size_t i = 1; i < n; ++i)
        if (started[i]) pthread_join(thread[i], NULL);
    for (size_t i = 0; i < n; ++i)
        if (jobs[i].status != DS_OK) return jobs[i].status;
    return DS_OK;
}

static DsStatus ds_objects(const DsView *image, const DsObject *objects, const DsGroup *groups,
                           size_t count, uint8_t **out, size_t *size) {
    if (!count) return DS_BAD_MAP;
    size_t n = ds_worker_count(count);
    DsJob jobs[DS_MAX_WORKERS] = {0};
    DsMerge combined = {.debug.count = DS_SECTION_COUNT};
    DsStatus status = DS_OK;
    for (size_t i = 0; i < n; ++i) {
        size_t start = i * count / n;
        DsJob *job = jobs + i;
        job->image = image;
        job->groups = groups ? groups + start : NULL;
        job->objects = objects ? objects + start : NULL;
        job->count = (i + 1) * count / n - start;
        job->merge.debug.count = DS_SECTION_COUNT;
        if (n > 1) {
            job->merge.contributions = calloc(job->count, sizeof(DsContribution));
            if (!job->merge.contributions) { status = DS_NO_MEMORY; goto done; }
        }
    }
    status = ds_parallel(jobs, n, ds_collect);
    if (status != DS_OK) goto done;
    if (n == 1) {
        status = ds_finish(&jobs[0].merge, image->bytes, out, size);
        goto done;
    }
    size_t total = 0;
    for (size_t i = 0; i < DS_SECTION_COUNT; ++i) {
        DebugSection *s = combined.debug.sections + i;
        for (size_t k = 0; k < n; ++k) {
            jobs[k].dest = &combined.debug;
            jobs[k].prefix[i] = (uint32_t)s->size;
            size_t length = jobs[k].merge.debug.sections[i].size;
            if (length > UINT32_MAX - total) { status = DS_OVERFLOW; goto done; }
            s->size += length;
            total += length;
        }
        if (!s->size) continue;
        s->name = ds_names[i];
        s->data = malloc(s->size);
        if (!s->data) { status = DS_NO_MEMORY; goto done; }
    }
    status = ds_parallel(jobs, n, ds_fix);
done:
    for (size_t i = 0; i < n; ++i) {
        debug_info_free(&jobs[i].merge.debug);
        free(jobs[i].merge.contributions);
    }
    if (n > 1 && status == DS_OK) status = ds_finish(&combined, image->bytes, out, size);
    debug_info_free(&combined.debug);
    return status;
}

static DsStatus ds_groups(DsView *image, uint8_t **out, size_t *size) {
    DsGroup *groups = NULL;
    size_t count = 0, cap = 0;
    bool need_index = false;
    DsStatus status = DS_OK;
    uint32_t i = 0;
    while (i < image->sym.nsyms) {
        struct nlist_64 symbol;
        const char *path = ds_symbol(image, i++, &symbol);
        if (!path) { status = DS_BAD_IMAGE; break; }
        if (symbol.n_type != N_OSO) continue;
        if (!*path) { status = DS_BAD_MAP; break; }
        uint32_t first = i;
        for (; i < image->sym.nsyms; ++i) {
            if (!ds_symbol(image, i, &symbol)) { status = DS_BAD_IMAGE; break; }
            if (symbol.n_type == N_SO || symbol.n_type == N_OSO || !(symbol.n_type & N_STAB)) break;
            if (symbol.n_type == N_GSYM && !symbol.n_value) need_index = true;
        }
        if (status != DS_OK) break;
        if (first == i) continue;
        if (count == cap) {
            DsGroup *next = dso_grow(groups, &cap, sizeof(*groups));
            if (!next) { status = DS_NO_MEMORY; break; }
            groups = next;
        }
        groups[count++] = (DsGroup){path, first, i};
    }
    if (status == DS_OK && need_index) status = ds_index(image);
    if (status == DS_OK) status = ds_objects(image, NULL, groups, count, out, size);
    free(groups);
    return status;
}

DsStatus dsym_emit(const char *image_path, const char *bundle_path) {
    if (!image_path || !*image_path) return DS_INVALID_ARGUMENT;
    const char *name = strrchr(image_path, '/');
    name = name ? name + 1 : image_path;
    if (!dsw_name(name)) return DS_INVALID_ARGUMENT;
    char dest[PATH_MAX];
    if (!bundle_path) {
        int n = snprintf(dest, sizeof(dest), "%s.dSYM", image_path);
        if (n < 0 || (size_t)n >= sizeof(dest)) return DS_IO;
        bundle_path = dest;
    }
    DsFile binary = {0};
    DsView image = {0};
    uint8_t *out = NULL;
    size_t size = 0;
    DsStatus status = ds_read(&binary, image_path);
    if (status == DS_OK) status = ds_view(binary.bytes, false, &image);
    if (status == DS_OK) status = ds_groups(&image, &out, &size);
    if (status == DS_OK) status = ds_bundle(bundle_path, name, (DsBytes){out, size});
    free(out);
    ds_unindex(&image);
    free(image.sections);
    ds_close(&binary);
    return status;
}

#ifdef RAPIDC_DSYM_MAIN
int main(int argc, char **argv) {
    if (argc != 2 && (argc != 4 || strcmp(argv[2], "-o"))) {
        fprintf(stderr, "usage: %s image [-o bundle]\n", argv[0]);
        return 2;
    }
    DsStatus status = dsym_emit(argv[1], argc == 4 ? argv[3] : NULL);
    if (status != DS_OK) fprintf(stderr, "%s: %s\n", argv[1], dsym_status_string(status));
    return status == DS_OK ? 0 : 1;
}
#endif
