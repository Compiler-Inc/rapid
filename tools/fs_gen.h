#ifndef RAPIDC_FS_GEN_H
#define RAPIDC_FS_GEN_H

#include <stdbool.h>
#include <stdint.h>

/* Local APFS generation stamps and copy-on-write helpers.
 * Any unsupported filesystem, symlink escape, or limit returns false so the
 * caller falls back to full content verification. */
bool fs_gen_source(const char *root, uint8_t digest[32]);
bool fs_gen_output(const char *root, uint8_t digest[32]);
bool fs_gen_path(const char *path, uint8_t digest[32]);

/* Clone a file or directory tree via APFS clonefile(2), falling back to a
 * recursive copy on EXDEV/ENOTSUP. */
bool fs_clone_tree(const char *src, const char *dst);

/* Atomically replace dest with stage via renamex_np(RENAME_SWAP) when
 * dest_exists is true, or rename(2) otherwise. */
bool fs_swap_or_rename(const char *stage, const char *dest, bool dest_exists);

#endif
