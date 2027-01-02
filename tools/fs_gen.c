/* Local APFS generation stamps, copy-on-write cloning, and atomic swaps.
 * Stamps are strictly reuse hints backed by inode/generation/metadata hashes
 * on local APFS volumes; any error or unsupported filesystem returns false. */
#include "fs_gen.h"

#include <CommonCrypto/CommonDigest.h>
#include <dirent.h>
#include <dispatch/dispatch.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdatomic.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/attr.h>
#include <sys/clonefile.h>
#include <sys/mount.h>
#include <sys/param.h>
#include <sys/stat.h>
#include <sys/vnode.h>
#include <unistd.h>

typedef struct __attribute__((packed, aligned(4))) {
    uint32_t length;
    attribute_set_t attributes;
    attrreference_t name;
    dev_t device;
    fsobj_type_t type;
    struct timespec created, modified, changed;
    uint32_t permissions, generation;
    uint64_t fileID;
    off_t lengthOfData;
} FsGenEntry;

typedef struct __attribute__((packed, aligned(4))) {
    uint32_t length;
    attribute_set_t attributes;
    dev_t device;
    fsobj_type_t type;
    struct timespec created, modified, changed;
    uint32_t permissions, generation;
    uint64_t fileID;
    off_t lengthOfData;
} FsGenFileEntry;

static const attrgroup_t kFsGenCommon =
    ATTR_CMN_RETURNED_ATTRS | ATTR_CMN_NAME | ATTR_CMN_DEVID | ATTR_CMN_OBJTYPE |
    ATTR_CMN_CRTIME | ATTR_CMN_MODTIME | ATTR_CMN_CHGTIME | ATTR_CMN_ACCESSMASK |
    ATTR_CMN_GEN_COUNT | ATTR_CMN_FILEID;

static const attrgroup_t kFsGenFileCommon =
    ATTR_CMN_RETURNED_ATTRS | ATTR_CMN_DEVID | ATTR_CMN_OBJTYPE |
    ATTR_CMN_CRTIME | ATTR_CMN_MODTIME | ATTR_CMN_CHGTIME | ATTR_CMN_ACCESSMASK |
    ATTR_CMN_GEN_COUNT | ATTR_CMN_FILEID;

enum {
    kFsPendingLimit = 14,
    kFsDirectoryLimit = 262144,
    kFsDepthLimit = 128,
    kFsBulkCap = 32 * 1024
};

typedef struct FsGenPool {
    dispatch_group_t group;
    dev_t volume;
    bool ignore_vcs;
    atomic_int slots;
    atomic_uint directories;
} FsGenPool;

typedef struct FsGenNode {
    FsGenPool *pool;
    int fd;
    bool valid;
    unsigned depth, count;
    uint8_t digest[CC_SHA256_DIGEST_LENGTH];
    struct FsGenNode *child, *next;
} FsGenNode;

static bool fs_source_ignored(const char *name) {
    return !strcmp(name, ".git") || !strcmp(name, ".build") ||
           !strcmp(name, ".swiftpm") || !strcmp(name, "xcuserdata") ||
           !strcmp(name, ".DS_Store");
}

static bool fs_visit(FsGenNode *parent);

static void fs_scan(FsGenNode *node) {
    node->valid = fs_visit(node);
    if (close(node->fd) != 0) node->valid = false;
}

static void fs_worker(void *context) {
    FsGenNode *node = (FsGenNode *)context;
    fs_scan(node);
    atomic_fetch_add_explicit(&node->pool->slots, 1, memory_order_relaxed);
}

static FsGenNode *fs_start_child(FsGenNode *parent, const char *name) {
    FsGenPool *pool = parent->pool;
    if (atomic_fetch_add_explicit(&pool->directories, 1, memory_order_relaxed) >= kFsDirectoryLimit)
        return NULL;
    FsGenNode *node = calloc(1, sizeof(*node));
    if (!node) return NULL;
    node->pool = pool;
    node->depth = parent->depth + 1u;
    node->fd = openat(parent->fd, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (node->fd < 0) {
        free(node);
        return NULL;
    }
    if (atomic_fetch_sub_explicit(&pool->slots, 1, memory_order_relaxed) > 0) {
        dispatch_queue_t q = dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0);
        dispatch_group_async_f(pool->group, q, node, fs_worker);
    } else {
        atomic_fetch_add_explicit(&pool->slots, 1, memory_order_relaxed);
        fs_scan(node);
    }
    return node;
}

static bool fs_visit(FsGenNode *parent) {
    int fd = parent->fd;
    unsigned depth = parent->depth;
    dev_t volume = parent->pool->volume;
    bool ignore_vcs = parent->pool->ignore_vcs;
    if (depth > kFsDepthLimit) return false;
    FsGenNode **tail = &parent->child;
    CC_SHA256_CTX hash;
    CC_SHA256_Init(&hash);
    struct attrlist list = {
        .bitmapcount = ATTR_BIT_MAP_COUNT,
        .commonattr = kFsGenCommon,
        .fileattr = ATTR_FILE_DATALENGTH,
    };
    char *bytes = malloc(kFsBulkCap);
    if (!bytes) return false;
    bool ok = true;
    for (;;) {
        int count = getattrlistbulk(fd, &list, bytes, kFsBulkCap,
                                    FSOPT_PACK_INVAL_ATTRS | FSOPT_ATTR_CMN_EXTENDED);
        if (count < 0) { ok = false; break; }
        if (count == 0) break;
        size_t pos = 0;
        for (int i = 0; i < count; ++i) {
            size_t fixed = offsetof(FsGenEntry, lengthOfData);
            if ((pos & 3u) || pos > kFsBulkCap - fixed) { ok = false; break; }
            const FsGenEntry *row = (const FsGenEntry *)(bytes + pos);
            if (row->length < fixed || row->length > kFsBulkCap - pos ||
                (row->attributes.commonattr & kFsGenCommon) != kFsGenCommon ||
                row->device != volume || !row->fileID || row->name.attr_dataoffset < 0) {
                ok = false;
                break;
            }
            if (row->type == VREG) {
                fixed = sizeof(FsGenEntry);
                if (row->length < fixed || !row->generation ||
                    !(row->attributes.fileattr & ATTR_FILE_DATALENGTH) ||
                    row->lengthOfData < 0) {
                    ok = false;
                    break;
                }
            }
            size_t start = offsetof(FsGenEntry, name) + (size_t)row->name.attr_dataoffset;
            size_t len = row->name.attr_length;
            if (start < fixed || start > row->length || len < 2 || len > row->length - start) {
                ok = false;
                break;
            }
            const char *name = bytes + pos + start;
            if (name[len - 1] != '\0' || memchr(name, 0, len - 1) || memchr(name, '/', len) ||
                !strcmp(name, ".") || !strcmp(name, "..")) {
                ok = false;
                break;
            }
            pos += row->length;
            if (ignore_vcs && fs_source_ignored(name)) continue;
            CC_SHA256_Update(&hash, &depth, sizeof(depth));
            CC_SHA256_Update(&hash, name, (CC_LONG)len);
            CC_SHA256_Update(&hash, &row->device, (CC_LONG)(fixed - offsetof(FsGenEntry, device)));
            if (row->type == VDIR) {
                FsGenNode *node = fs_start_child(parent, name);
                if (!node) { ok = false; break; }
                *tail = node;
                tail = &node->next;
                parent->count++;
            } else if (row->type == VLNK) {
                char *target = malloc(PATH_MAX);
                if (!target) { ok = false; break; }
                ssize_t n = readlinkat(fd, name, target, PATH_MAX);
                if (n <= 0 || (size_t)n >= PATH_MAX) {
                    free(target);
                    ok = false;
                    break;
                }
                target[n] = '\0';
                CC_SHA256_Update(&hash, target, (CC_LONG)n + 1);
                free(target);
            } else if (row->type != VREG) {
                ok = false;
                break;
            }
        }
        if (!ok) break;
    }
    free(bytes);
    if (!ok) return false;
    return CC_SHA256_Final(parent->digest, &hash) == 1;
}

static bool fs_finish(FsGenNode *node, CC_SHA256_CTX *hash) {
    bool ok = node->valid;
    CC_SHA256_Update(hash, node->digest, sizeof(node->digest));
    CC_SHA256_Update(hash, &node->count, sizeof(node->count));
    FsGenNode *child = node->child;
    while (child) {
        FsGenNode *next = child->next;
        if (!fs_finish(child, hash)) ok = false;
        free(child);
        child = next;
    }
    return ok;
}

static bool fs_gen_tree(const char *root, bool ignore_vcs, uint8_t digest[32]) {
    if (!root || !*root || !digest) return false;
    int fd = open(root, O_RDONLY | O_CLOEXEC | O_DIRECTORY | O_NOFOLLOW);
    if (fd < 0) return false;
    struct statfs fs;
    struct stat st;
    bool ok = fstatfs(fd, &fs) == 0 && (fs.f_flags & MNT_LOCAL) &&
              !strcmp(fs.f_fstypename, "apfs") && fstat(fd, &st) == 0;
    if (ok) {
        CC_SHA256_CTX hash;
        CC_SHA256_Init(&hash);
        uint8_t tag = ignore_vcs ? 1u : 2u;
        CC_SHA256_Update(&hash, &tag, 1);
        CC_SHA256_Update(&hash, &fs.f_fsid, sizeof(fs.f_fsid));
        CC_SHA256_Update(&hash, &st.st_ino, sizeof(st.st_ino));
        dispatch_group_t grp = dispatch_group_create();
        FsGenPool pool = {
            .group = grp,
            .volume = st.st_dev,
            .ignore_vcs = ignore_vcs,
            .slots = kFsPendingLimit,
            .directories = 0,
        };
        FsGenNode node = {.pool = &pool, .fd = fd};
        node.valid = fs_visit(&node);
        dispatch_group_wait(grp, DISPATCH_TIME_FOREVER);
        dispatch_release(grp);
        ok = fs_finish(&node, &hash) && CC_SHA256_Final(digest, &hash) == 1;
    }
    return close(fd) == 0 && ok;
}

bool fs_gen_source(const char *root, uint8_t digest[32]) {
    return fs_gen_tree(root, true, digest);
}

bool fs_gen_output(const char *root, uint8_t digest[32]) {
    return fs_gen_tree(root, false, digest);
}

bool fs_gen_path(const char *path, uint8_t digest[32]) {
    if (!path || !*path || !digest) return false;
    struct stat st;
    if (lstat(path, &st) != 0) return false;
    if (S_ISDIR(st.st_mode)) return fs_gen_output(path, digest);
    if (!S_ISREG(st.st_mode)) return false;
    int fd = open(path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return false;
    struct statfs fs;
    bool ok = fstatfs(fd, &fs) == 0 && (fs.f_flags & MNT_LOCAL) &&
              !strcmp(fs.f_fstypename, "apfs");
    if (ok) {
        struct attrlist list = {
            .bitmapcount = ATTR_BIT_MAP_COUNT,
            .commonattr = kFsGenFileCommon,
            .fileattr = ATTR_FILE_DATALENGTH,
        };
        FsGenFileEntry row;
        if (fgetattrlist(fd, &list, &row, sizeof(row), FSOPT_ATTR_CMN_EXTENDED) != 0 ||
            row.length < sizeof(row) ||
            (row.attributes.commonattr & kFsGenFileCommon) != kFsGenFileCommon ||
            !(row.attributes.fileattr & ATTR_FILE_DATALENGTH) ||
            !row.fileID || !row.generation || row.lengthOfData < 0) {
            ok = false;
        } else {
            CC_SHA256_CTX hash;
            CC_SHA256_Init(&hash);
            uint8_t tag = 3u;
            CC_SHA256_Update(&hash, &tag, 1);
            CC_SHA256_Update(&hash, &fs.f_fsid, sizeof(fs.f_fsid));
            CC_SHA256_Update(&hash, &row.device, sizeof(FsGenFileEntry) - offsetof(FsGenFileEntry, device));
            ok = CC_SHA256_Final(digest, &hash) == 1;
        }
    }
    return close(fd) == 0 && ok;
}

static bool fs_copy_file_fallback(const char *src, const char *dst, mode_t mode) {
    int in = open(src, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (in < 0) return false;
    int out = open(dst, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, mode & 0777);
    if (out < 0) { close(in); return false; }
    unsigned char *buf = malloc(64 * 1024);
    if (!buf) { close(in); close(out); unlink(dst); return false; }
    bool ok = true;
    for (;;) {
        ssize_t n = read(in, buf, 64 * 1024);
        if (n == 0) break;
        if (n < 0) {
            if (errno == EINTR) continue;
            ok = false;
            break;
        }
        ssize_t off = 0;
        while (off < n) {
            ssize_t w = write(out, buf + off, (size_t)(n - off));
            if (w < 0) {
                if (errno == EINTR) continue;
                ok = false;
                break;
            }
            off += w;
        }
        if (!ok) break;
    }
    free(buf);
    if (ok && fchmod(out, mode & 0777) != 0) ok = false;
    if (close(out) != 0) ok = false;
    if (close(in) != 0) ok = false;
    if (!ok) unlink(dst);
    return ok;
}

static bool fs_copy_tree_fallback(const char *src, const char *dst, unsigned depth) {
    if (depth > kFsDepthLimit) return false;
    struct stat st;
    if (lstat(src, &st) != 0) return false;
    if (S_ISREG(st.st_mode)) return fs_copy_file_fallback(src, dst, st.st_mode);
    if (S_ISLNK(st.st_mode)) {
        char *target = malloc(PATH_MAX);
        if (!target) return false;
        ssize_t n = readlink(src, target, PATH_MAX - 1);
        if (n < 0) { free(target); return false; }
        target[n] = '\0';
        bool ok = symlink(target, dst) == 0;
        free(target);
        return ok;
    }
    if (!S_ISDIR(st.st_mode)) return false;
    if (mkdir(dst, (st.st_mode & 0777) | 0700) != 0) return false;
    DIR *dp = opendir(src);
    if (!dp) return false;
    bool ok = true;
    struct dirent *de;
    char *sbuf = malloc(PATH_MAX);
    char *dbuf = malloc(PATH_MAX);
    if (!sbuf || !dbuf) { free(sbuf); free(dbuf); closedir(dp); return false; }
    while ((de = readdir(dp)) != NULL) {
        if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
        int sn = snprintf(sbuf, PATH_MAX, "%s/%s", src, de->d_name);
        int dn = snprintf(dbuf, PATH_MAX, "%s/%s", dst, de->d_name);
        if (sn < 0 || sn >= PATH_MAX || dn < 0 || dn >= PATH_MAX ||
            !fs_copy_tree_fallback(sbuf, dbuf, depth + 1u)) {
            ok = false;
            break;
        }
    }
    free(sbuf);
    free(dbuf);
    closedir(dp);
    return ok && chmod(dst, st.st_mode & 0777) == 0;
}

bool fs_clone_tree(const char *src, const char *dst) {
    if (!src || !dst || !*src || !*dst) return false;
    if (clonefile(src, dst, 0) == 0) return true;
    if (errno == EXDEV || errno == ENOTSUP || errno == EINVAL)
        return fs_copy_tree_fallback(src, dst, 0);
    return false;
}

bool fs_swap_or_rename(const char *stage, const char *dest, bool dest_exists) {
    if (!stage || !dest || !*stage || !*dest) return false;
    if (dest_exists)
        return renamex_np(stage, dest, RENAME_SWAP) == 0;
    return rename(stage, dest) == 0;
}
