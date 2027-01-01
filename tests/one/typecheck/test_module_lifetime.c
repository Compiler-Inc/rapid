#include "check.h"
#include "dcl_image.h"
#include "tq.h"

static void check_lifetime(bool fail) {
    OneCx *cx = one_test_cx("M");
    OneModule *module = cx->module;
    if (fail) ((OneOptions *)(uintptr_t)cx->options)->sdk_table_path = "";

    CHECK((tq_check_file(cx) != NULL) == !fail);
    CHECK(module->checker != NULL);
    tq_close(cx);
    CHECK(module->checker != NULL);

    dcl_close_images(module);
    CHECK(!module->checker);
    dcl_close_images(module);
    one_test_cx_free(cx);
}

int main(void) {
    check_lifetime(false);
    check_lifetime(true);
    return check_done("module checker lifetime");
}
