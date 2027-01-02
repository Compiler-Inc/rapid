#ifndef RAPIDC_CODESIGN_H
#define RAPIDC_CODESIGN_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* A thin little-endian arm64 image. No files or caller-owned inputs are
 * modified. This API creates ad-hoc and CMS/PKCS#7 publisher signatures and
 * checks their framing and digest integrity. The verifier has no trust store
 * and does not evaluate platform policy. */
typedef struct CsBytes {
    const uint8_t *data;
    size_t size;
} CsBytes;

/* Publisher signing credentials held strictly in memory. Supply either a
 * PKCS#12 archive (p12 + optional p12_password) or a DER X.509 certificate
 * paired with a DER private key (PKCS#1 RSA, SEC1 EC, or PKCS#8). */
typedef struct CsSigner {
    CsBytes p12;
    const char *p12_password;
    CsBytes cert_der;
    CsBytes key_der;
    const CsBytes *chain_der;
    size_t chain_count;
} CsSigner;

typedef enum CsStatus {
    CS_OK, CS_INVALID_ARGUMENT, CS_NO_MEMORY, CS_OVERFLOW, CS_BAD_MACHO,
    CS_UNSUPPORTED, CS_NO_HEADER_SPACE, CS_UNSIGNED, CS_BAD_SIGNATURE,
    CS_BAD_ENTITLEMENTS, CS_BAD_REQUIREMENTS, CS_PAGE_MISMATCH, CS_SLOT_MISMATCH
} CsStatus;

typedef struct CsOptions {
    const char *identifier;   /* required, nonempty NUL-terminated string */
    uint32_t page_size;       /* 4096 or 16384, default 16384 */
    uint32_t version;         /* 0x20400 (default) or 0x20500 */
    CsBytes info_plist;       /* optional external data for slot 1 */
    CsBytes requirements;     /* complete requirements set, default empty or designated */
    CsBytes resources;        /* optional external CodeResources data for slot 3 */
    CsBytes entitlements_xml; /* optional plist dictionary, also encoded as DER */
    CsBytes entitlements_der; /* raw DER, must match XML when both are supplied */
    const CsSigner *signer;   /* optional publisher identity; NULL selects ad-hoc */
} CsOptions;

typedef struct CsInfo {
    const char *identifier;
    uint32_t page_size, version, flags, page_count, special_count;
    size_t signature_offset, signature_size;
    uint8_t directory_hash[32];
    CsBytes requirements, entitlements_xml, entitlements_der;
    CsBytes cms;              /* borrowed DER CMS SignedData bytes inside wrapper slot */
} CsInfo;

const char *cs_status_string(CsStatus status);
/* Uses the system digest when available. Define RAPIDC_CS_PORTABLE when
 * compiling codesign.c to select the standalone single-threaded path. */
void cs_sha256(CsBytes bytes, uint8_t digest[32]);

/* On success caller owns *out and must free it. On failure outputs are cleared.
 * On supported hosts, images >= 4 MiB use up to four workers including
 * the caller. All workers finish before return. Inputs must remain stable.
 * The standalone SuperBlob builder hashes exactly the supplied code bytes.
 * Use cs_sign_macho to include the finalized load commands in the page hashes. */
CsStatus cs_entitlements_der(CsBytes xml, uint8_t **out, size_t *size);
/* Produce a framed BlobWrapper (magic 0xfade0b01) containing detached
 * DER CMS SignedData over the supplied CodeDirectory blob bytes. */
CsStatus cs_build_cms_wrapper(CsBytes directory, const CsSigner *signer,
                              uint8_t **out, size_t *size);
CsStatus cs_build_superblob(CsBytes code, const CsOptions *options, uint8_t **out, size_t *size);
CsStatus cs_sign_macho(CsBytes image, const CsOptions *options, uint8_t **out, size_t *size);
/* Ad-hoc sign a caller-owned mutable buffer in place when capacity fits the
 * aligned prefix plus the signature blob. Returns CS_NO_MEMORY without
 * modifying buf when capacity is insufficient or options->signer is non-NULL. */
CsStatus cs_sign_macho_inplace(uint8_t *buf, size_t image_size, size_t capacity,
                               const CsOptions *options, size_t *size);
/* Same as cs_sign_macho_inplace, reusing precomputed SHA-256 page digests for
 * pages i < pre_count where pre_done[i] != 0. */
CsStatus cs_sign_macho_inplace_prehashed(uint8_t *buf, size_t image_size, size_t capacity,
                                         const CsOptions *options,
                                         const uint8_t *pre_done, const uint8_t *pre_digests,
                                         size_t pre_count, size_t *size);

/* Info is optional and its pointers borrow the original signature bytes.
 * Pass {NULL, 0} when no external Info.plist is bound. Embedded __info_plist
 * is detected. The directory hash is the full SHA-256 digest. Requirements
 * are checked for framing and integrity only. The verifier has no trust store. */
CsStatus cs_verify_superblob(CsBytes code, CsBytes blob, CsBytes info_plist, CsInfo *info);
CsStatus cs_verify_macho(CsBytes image, CsBytes info_plist, CsInfo *info);

#ifdef __cplusplus
}
#endif
#endif
