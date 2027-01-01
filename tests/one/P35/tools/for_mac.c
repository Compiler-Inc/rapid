/*
 * for_mac.c <in.o> <out.o>: the same object marked as built for macOS, so that a Mac can link and run its records
 * without a simulator device. Nothing but the platform and the versions in LC_BUILD_VERSION changes.
 */
#include <mach-o/loader.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(int argc, char **argv) {
    if (argc != 3) { fprintf(stderr, "for_mac <in.o> <out.o>\n"); return 2; }
    FILE *f = fopen(argv[1], "rb");
    if (!f || fseek(f, 0, SEEK_END)) { perror(argv[1]); return 1; }
    const long size = ftell(f);
    char *bytes = size > (long)sizeof(struct mach_header_64) ? malloc((size_t)size) : NULL;
    rewind(f);
    if (!bytes || fread(bytes, 1, (size_t)size, f) != (size_t)size) { fprintf(stderr, "%s cannot be read\n", argv[1]); return 1; }
    fclose(f);
    struct mach_header_64 h;
    memcpy(&h, bytes, sizeof(h));
    size_t at = sizeof(h), found = 0;
    for (uint32_t i = 0; i < h.ncmds && at + sizeof(struct build_version_command) <= (size_t)size; i++) {
        struct build_version_command c;
        memcpy(&c, bytes + at, sizeof(c));
        if (c.cmd == LC_BUILD_VERSION) {
            c.platform = PLATFORM_MACOS;
            c.minos = c.sdk = 26u << 16;
            memcpy(bytes + at, &c, sizeof(c));
            found++;
        }
        at += c.cmdsize;
    }
    f = found ? fopen(argv[2], "wb") : NULL;
    if (!f || fwrite(bytes, 1, (size_t)size, f) != (size_t)size || fclose(f)) { fprintf(stderr, "%s: not written\n", argv[2]); return 1; }
    free(bytes);
    return 0;
}
