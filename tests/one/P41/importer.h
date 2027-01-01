/* importer.h: stands in for the importers. Answers dcl_c_text and dcl_c_decl from preprocessed headers. */
#ifndef RAPIDC_TESTS_P41_IMPORTER_H
#define RAPIDC_TESTS_P41_IMPORTER_H

#include "c_headers.h"
#include "cbody.h"

void imp_use(OneCx *cx, const ChHeaders *h);
const Dcl *imp_func(StrView name);                   /* always the same one for a name */
/* From now on that is the text of the name. An empty name: of none. */
void imp_text(StrView name, StrView text);
char *imp_read_file(const char *path, size_t *length);     /* exits if it cannot */

#endif /* RAPIDC_TESTS_P41_IMPORTER_H */
