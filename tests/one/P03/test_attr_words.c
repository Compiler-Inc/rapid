/* test_attr_words.c: the table of attributes is searched by halves, so its order has to be right. */
#include "prelude.h"

#include "attr_words.h"

int main(void) {
    uint32_t count = 0;
    for (const char *last = "", *name; (name = attr_word_at(count)) != NULL; last = name, count++)
        if (!CHECK(strcmp(last, name) < 0)) printf("%s stands behind %s\n", name, last);
    for (uint32_t i = 0; i < count; i++) {
        char name[64];
        snprintf(name, sizeof name, "@%s", attr_word_at(i));
        CHECK(attr_word(sv_from_cstr(name)) != ATTR_NO_WORD);
    }
    CHECK(count > 100);
    CHECK(attr_word(sv_from_cstr("@objc(name:)")) == ATTR_READ);
    CHECK(attr_word(sv_from_cstr("@objcx")) == ATTR_NO_WORD);
    CHECK(attr_word(sv_from_cstr("@foo")) == ATTR_NO_WORD);
    CHECK(attr_word(sv_from_cstr("@")) == ATTR_NO_WORD);
    return check_done("words of attributes");
}
