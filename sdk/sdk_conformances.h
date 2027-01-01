#ifndef RAPIDC_SDK_CONFORMANCES_H
#define RAPIDC_SDK_CONFORMANCES_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Protocol conformances of public iOS 27.3 SDK types, as seen by Swift 6.4.4 in
 * Swift 6 mode, with the symbols that generated code must use to reach them.
 * The table is immutable static data: no setup, no allocation, thread-safe.
 * tests/test_ext_sdk_conformances.c re-derives every bit and symbol with swiftc.
 *
 * Conformances are those visible to a file that imports the entry's modules,
 * Foundation and CoreGraphics. A conformance can live in another module than
 * its type: CGRect is Equatable only once CoreGraphics is loaded. See `provider`.
 * Unavailable conformances count as absent.
 *
 * A type that is not listed is unknown, not nonconforming. Generic types are
 * listed as concrete examples, e.g. "Array<Int>", and their bits hold for those
 * arguments only: Array<Any> is not Equatable. */
#define SDK_CONFORMANCES_IOS_VERSION   "27.3"
#define SDK_CONFORMANCES_SWIFT_VERSION "6.4.4"

typedef enum SdkProtocol {
    SDK_EQUATABLE,
    SDK_HASHABLE,
    SDK_COMPARABLE,
    SDK_ENCODABLE,
    SDK_DECODABLE,
    SDK_SENDABLE,                   /* compile-time marker: no witness table, no symbols. swiftc accepts
                                     * some @preconcurrency types without this bit silently, e.g.
                                     * DragGesture and UIHostingController<Text>. */
    SDK_IDENTIFIABLE,
    SDK_ERROR,
    SDK_CUSTOM_STRING_CONVERTIBLE,
    SDK_RAW_REPRESENTABLE,
    SDK_CASE_ITERABLE,
    SDK_PROTOCOL_COUNT
} SdkProtocol;

/* Bits for SdkConformanceEntry.conforms. */
#define SDK_CONFORMS(protocol) (1u << (protocol))
#define SDK_CONFORMS_CODABLE   (SDK_CONFORMS(SDK_ENCODABLE) | SDK_CONFORMS(SDK_DECODABLE))

typedef struct SdkConformanceEntry {
    const char *module;             /* module to import, e.g. "UIKit" */
    const char *name;               /* Swift spelling without module, e.g. "UIView.ContentMode" */
    const char *mangled;            /* type mangling without "$s", e.g. "So6CGRectV" */
    const char *imports;            /* further imports the spelling needs, comma-separated, or "" */
    uint16_t    conforms;           /* SDK_CONFORMS bits */
    uint16_t    first_ref;          /* private to sdk_conformances_get */
} SdkConformanceEntry;

/* How code outside the SDK obtains the witness table. */
typedef enum SdkWitnessAccess {
    SDK_WITNESS_DIRECT,             /* reference the exported `witness_table` */
    SDK_WITNESS_RUNTIME,            /* call swift_getWitnessTable(descriptor, metadata, arguments) and
                                     * cache the result. `metadata` is the entry's own type, also when
                                     * the conformance is inherited. `arguments` points to one witness table
                                     * per protocol requirement in the signature that ends the descriptor
                                     * symbol, in that order: "...SeRzSERzlMc" takes T: Decodable, then
                                     * T: Encodable. It is ignored if the symbol ends without one. */
    SDK_WITNESS_LOCAL               /* not exported: every client synthesizes this conformance of an
                                     * imported C or Objective-C type. Emit a hidden linkonce_odr
                                     * `descriptor` and a record that points to it in
                                     * __TEXT,__swift5_proto, without which dynamic casts can fail.
                                     * Then proceed as for RUNTIME. */
} SdkWitnessAccess;

/* Symbols are spelled without the leading Mach-O underscore. */
typedef struct SdkConformance {
    SdkWitnessAccess access;
    uint16_t    introduced;         /* first iOS version that has the symbols, e.g. 1704 for 17.4. Reference
                                     * them weakly when deploying to an older one. 1300 means 13.0 or
                                     * earlier. 0 when access is LOCAL. */
    const char *provider;           /* module to import for it, "" when access is LOCAL. Can differ from the
                                     * module in the symbol: CoreFoundation provides CGFloat's. Internal
                                     * modules go by their public name, so symbols of "Swift" are in
                                     * libswiftCore, libswift_Concurrency or libswift_StringProcessing. */
    const char *descriptor;         /* protocol conformance descriptor, "$s...Mc". A class that inherits
                                     * the conformance uses its superclass's: UIView has NSObject's. */
    const char *witness_table;      /* "$s...WP", or NULL unless access is DIRECT */
} SdkConformance;

/* Entries are ordered by module, then name (byte order). */
size_t                     sdk_conformances_count(void);
/* NULL when index is out of range. */
const SdkConformanceEntry *sdk_conformances_at(size_t index);

/* O(log n) lookup of an exact name under the module that lists it. Re-exports
 * are not followed; look up by mangling when the importing module may differ.
 * NULL when not cataloged or when an argument is NULL. */
const SdkConformanceEntry *sdk_conformances_find(const char *module, const char *name);
/* O(log n). Accepts the mangling with or without a leading "$s", as in SdkCatalogEntry. */
const SdkConformanceEntry *sdk_conformances_find_mangled(const char *mangled);

/* Contiguous entries listed under one module. NULL and *count = 0 when absent.
 * `count` may be NULL. */
const SdkConformanceEntry *sdk_conformances_module(const char *module, size_t *count);

/* How `entry` conforms to `protocol`. NULL when it does not conform, when the
 * protocol is Sendable, or when an argument is invalid. `entry` must come from
 * this catalog. */
const SdkConformance      *sdk_conformances_get(const SdkConformanceEntry *entry, SdkProtocol protocol);

/* "Equatable", or NULL when out of range. */
const char                *sdk_protocol_name(SdkProtocol protocol);
/* Exported protocol descriptor, e.g. "$sSQMp". NULL for Sendable or when out of range. */
const char                *sdk_protocol_descriptor(SdkProtocol protocol);
/* SDK_CONFORMS bits for a protocol name, with or without "Swift.". "Codable"
 * gives two bits. 0 when the protocol is not cataloged or `name` is NULL. */
uint16_t                   sdk_protocol_bits(const char *name);

#ifdef __cplusplus
}
#endif

#endif /* RAPIDC_SDK_CONFORMANCES_H */
