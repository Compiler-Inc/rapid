/* Tests that a program can read an SDK image with the reader alone: this one links with
 * sdk/sdk_image.c, sdk/sdk_image_ast.c and nothing else, as the compiler does.
 * usage: test_sdk_image_reader [image] */
#include "../sdk/sdk_image.h"

#include <stdio.h>

static bool read_image(const char *path) {
    char err[256] = "";
    SdkImage *img = sdk_image_open(path, err, sizeof(err));
    if (!img) { fprintf(stderr, "%s\n", err); return false; }
    uint32_t n = sdk_decl_count(img), trees = 0;
    for (uint32_t i = 1; i <= n; i++) trees += sdk_ast(img, i) != NULL;
    printf("%u declarations, %u trees\n", n, trees);
    sdk_image_close(img);
    return trees == n;
}

int main(int argc, char **argv) {
    char err[256] = "";
    bool ok = !sdk_image_open("/nonexistent.img", err, sizeof(err)) && err[0];
    for (int i = 1; i < argc; i++) ok = read_image(argv[i]) && ok;
    printf("test_sdk_image_reader: %s\n", ok ? "ok" : "failed");
    return ok ? 0 : 1;
}
