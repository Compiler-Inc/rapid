/*
 * smod_bits.h: the bit stream that .swiftmodule, .swiftdoc and .swiftsourceinfo files are made of, in and out.
 *
 * The container is LLVM's: nested blocks of records, each record a code and numbers, optionally with a blob of bytes.
 * Records may be shortened by abbreviations that the file itself defines, so a reader needs to know nothing else, and a
 * writer may leave them away: every reader of the format takes both. Only a blob cannot be written without one.
 *
 * Reading never trusts the file. Whatever is cut off or contradicts itself ends in BITS_BAD with a reason.
 */
#ifndef RAPIDC_ONE_SMOD_BITS_H
#define RAPIDC_ONE_SMOD_BITS_H

#include "one.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- Reading ---- */

typedef struct BitsRecord {
    uint32_t code;
    uint32_t count;                    /* of `ops`, without the code */
    const uint64_t *ops;               /* until the next record is read */
    StrView blob;                      /* into the file */
    bool has_blob;
} BitsRecord;

typedef enum BitsEvent {
    BITS_RECORD = 1, BITS_BLOCK /* bits_enter or bits_skip next */, BITS_END_BLOCK, BITS_END /* of the file */, BITS_BAD
} BitsEvent;

typedef struct BitsOp { uint8_t kind; uint64_t value; } BitsOp;      /* kind: smod_bits.c */
typedef struct BitsAbbrev { BitsOp *ops; uint32_t count; } BitsAbbrev;
typedef ONE_VEC(BitsAbbrev) BitsAbbrevs;
typedef struct BitsName { uint32_t code; StrView name; } BitsName;
typedef struct BitsInfo { uint32_t block; StrView name; BitsAbbrevs abbrevs; ONE_VEC(BitsName) codes; } BitsInfo;
typedef struct BitsLevel { uint32_t block, width; uint64_t end; BitsAbbrevs abbrevs; } BitsLevel;

typedef struct BitsReader {
    Arena *arena;
    const uint8_t *data;
    uint64_t size, at;                 /* in bits; `at` is where the next record begins */
    ONE_VEC(BitsLevel) levels;
    ONE_VEC(BitsInfo) infos;           /* names and abbreviations of block 0 */
    ONE_VEC(uint64_t) ops;
    uint32_t block, block_width;       /* of the last BITS_BLOCK */
    uint64_t block_end;
    const char *why;
} BitsReader;

/* `data` stays with the caller. False: these are not the four bytes `magic`, or the size is not a multiple of four. */
bool bits_open(BitsReader *r, Arena *arena, const void *data, size_t size, const uint8_t magic[4]);
BitsEvent bits_next(BitsReader *r, BitsRecord *record);
bool bits_enter(BitsReader *r);
void bits_skip(BitsReader *r);
/* To a record of the block that is open, as an index of the file names it. */
bool bits_seek(BitsReader *r, uint64_t at);
/* The rest of the block that is open is passed over. */
void bits_leave(BitsReader *r);
/* What the file calls them; empty if it does not say. */
StrView bits_block_name(const BitsReader *r, uint32_t block);
StrView bits_code_name(const BitsReader *r, uint32_t block, uint32_t code);

/* ---- Writing ---- */

typedef struct BitsOpen { uint32_t size_at, width, shapes; } BitsOpen;
typedef struct BitsWriter {
    Arena *arena;
    ONE_VEC(uint8_t) bytes;
    uint64_t word;                     /* bits that fill no byte yet */
    uint32_t held;
    uint32_t width;                    /* of the numbers of abbreviations in the block that is open */
    ONE_VEC(BitsOpen) levels;
    ONE_VEC(uint32_t) shapes;          /* the abbreviations of the blocks that are open: how many numbers before the blob */
} BitsWriter;

void bits_start(BitsWriter *w, Arena *arena, const uint8_t magic[4]);
uint64_t bits_at(const BitsWriter *w);           /* where the next record will begin */
void bits_begin(BitsWriter *w, uint32_t block);
void bits_end(BitsWriter *w);
void bits_record(BitsWriter *w, uint32_t code, const uint64_t *ops, uint32_t count);
/* Allows blobs behind that many numbers. Needed only in a block that readers jump into, before its first record. */
uint32_t bits_define(BitsWriter *w, uint32_t numbers);
/* A record that ends in bytes. */
void bits_blob(BitsWriter *w, uint32_t code, const uint64_t *ops, uint32_t count, const void *blob, size_t size);

#ifdef __cplusplus
}
#endif

#endif /* RAPIDC_ONE_SMOD_BITS_H */
