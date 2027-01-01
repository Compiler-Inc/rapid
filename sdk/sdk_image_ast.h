/* sdk_image_ast.h: syntax trees to bytes and back. Private to the SDK image.
 *
 * One set of functions walks a tree in both directions, so the two cannot differ. Every node is
 * one byte (its kind and what follows), then its fields. A chain of nodes that lean to the left
 * (`a.b.c`, `a + b + c`, `A.B`, `T??`) is stored from the inside out, without recursion.
 * A NULL array or string and an empty one stay different: `if a { }` and `if a { } else { }`. */
#ifndef SDK_IMAGE_AST_H
#define SDK_IMAGE_AST_H

#include "sdk_build.h"

/* Nodes of an image come from one range of addresses, reserved at once and filled in order, so
 * it is one comparison to tell whether a node is one of them. The memory is zeroed. */
typedef struct SdkNodes {
    uint8_t *base;
    size_t used, cap;
} SdkNodes;

bool sdk_nodes_init(SdkNodes *n);
void *sdk_nodes_alloc(SdkNodes *n, size_t size);  /* zeroed; NULL when the range is used up */
void sdk_nodes_free(SdkNodes *n);
bool sdk_nodes_own(const SdkNodes *n, const void *node);
/* The id kept in front of a node; SDK_NONE when it is not one of these nodes. */
uint32_t sdk_nodes_id(const SdkNodes *n, const void *node);

/* Deeper trees are refused when written, and taken for damage when read. */
#define SDK_AST_MAX_DEPTH 512

typedef struct SdkEncoder {
    const SdkBuild *build;                         /* for the declaration of each type name */
    SdkDeclId (*type_decl)(const SdkBuild *build, const AstType *type); /* set by the writer: readers link without it */
    uint32_t (*intern)(void *ctx, StrView s);
    void *ctx;
    SdkBytes tree, body;                           /* appended to */
    const void **spine;                            /* scratch */
    uint32_t spine_len, spine_cap;
} SdkEncoder;

/* One name of a declaration: `element` picks the binding or case. Members of a type are left
 * out. *has_body: something was added to `body`. False: a reason is in *why. */
bool sdk_ast_encode(SdkEncoder *e, const AstDecl *decl, uint32_t element, bool *has_body, const char **why);
/* Appends to `tree`. */
bool sdk_generics_encode(SdkEncoder *e, const SdkBuildGenerics *g, const char **why);
void sdk_encoder_free(SdkEncoder *e);

typedef struct SdkDecoder {
    SdkNodes *nodes;
    const char *strings;                           /* ends with a zero */
    size_t strings_size;
} SdkDecoder;

/* `tree` and `body` start at the declaration's data. body == NULL: decode without bodies.
 * NULL when the data is damaged. */
AstDecl *sdk_ast_decode(const SdkDecoder *d, const uint8_t *tree, size_t tree_size,
                        const uint8_t *body, size_t body_size, SdkDeclId id);
/* The declarations in it are not checked. */
SdkGenerics *sdk_generics_decode(const SdkDecoder *d, const uint8_t *data, size_t size);

void sdk_bytes_put(SdkBytes *b, const void *data, size_t len);
void sdk_bytes_varint(SdkBytes *b, uint64_t v);
/* False at the end of the data or when the number does not fit. */
bool sdk_read_varint(const uint8_t **p, const uint8_t *end, uint64_t *v);
/* An offset in a string table: empty when it is not one. */
StrView sdk_read_string(const char *strings, size_t size, uint32_t offset);

#endif /* SDK_IMAGE_AST_H */
