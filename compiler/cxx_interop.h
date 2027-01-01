#ifndef RAPIDC_CXX_INTEROP_H
#define RAPIDC_CXX_INTEROP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct ClangModule;
typedef struct CxxModule CxxModule;
typedef enum CxxNullability {
    CXX_NULLABILITY_UNSPECIFIED, CXX_NULLABLE, CXX_NONNULL
} CxxNullability;
typedef enum CxxAccess { CXX_PUBLIC, CXX_PROTECTED, CXX_PRIVATE } CxxAccess;
typedef enum CxxFunctionKind {
    CXX_FREE, CXX_METHOD, CXX_CONSTRUCTOR, CXX_DESTRUCTOR
} CxxFunctionKind;
typedef enum CxxRef { CXX_UNQUALIFIED, CXX_LVALUE, CXX_RVALUE } CxxRef;
typedef enum CxxVariant { CXX_COMPLETE, CXX_BASE, CXX_DELETING } CxxVariant;

typedef struct CxxParam {
    const char *name, *type;
    bool has_default;
    const char *swift_type;
    CxxNullability nullability;
} CxxParam;

typedef struct CxxFunction {
    const char *name, *qualified_name, *owner, *return_type;
    CxxParam *params;
    size_t param_count;
    CxxFunctionKind kind;
    CxxAccess access;
    CxxRef ref_qualifier;
    bool is_const, is_volatile, is_static, is_virtual, is_pure, is_override;
    bool is_noexcept, is_variadic, is_deleted, is_defaulted, is_extern_c;
    const char *const *template_params;
    size_t template_count;
    const struct CxxFunction *template_pattern; /* dependent signature used for linkage */
    bool is_dependent;
    size_t vtable_slot; /* SIZE_MAX for a nonvirtual function */
    /* Imported call targets. For Objective-C, is_static selects class
     * dispatch and the explicit parameter list omits self and _cmd. */
    const char *symbol, *swift_name, *swift_return_type, *selector;
    CxxNullability return_nullability;
    bool is_objc, is_optional, is_refined_for_swift;
    bool is_property_getter, is_property_setter;
} CxxFunction;

typedef struct CxxField {
    const char *name, *type;
    CxxAccess access;
    size_t offset, size, align;
    size_t array_count; /* zero for a scalar */
    size_t requested_align;
    bool is_static, has_initializer;
    const char *swift_type;
    CxxNullability nullability;
    uint32_t bit_offset, bit_width;
    bool is_bitfield, is_array;
} CxxField;

typedef struct CxxBase {
    const char *name;
    CxxAccess access;
    size_t offset;
    bool is_virtual;
} CxxBase;

typedef struct CxxRecord {
    const char *name, *qualified_name;
    bool is_class, is_union, is_defined;
    const char *const *template_params;
    size_t template_count;
    CxxField *fields;
    size_t field_count;
    CxxBase *bases;
    size_t base_count;
    size_t *methods; /* indices accepted by cxx_function_at */
    size_t method_count;
    size_t requested_align, size, align, data_size;
    bool layout_known, is_trivial, trivial_for_calls, has_vptr, is_abstract;
    size_t vtable_count;
    size_t *vtable; /* function indices, SIZE_MAX for an implicit slot */
    const char *swift_name;
    bool is_refined_for_swift;
} CxxRecord;

typedef struct CxxEnumCase {
    const char *name;
    int64_t value;
    uint64_t uvalue;
    const char *swift_name, *raw_value_str;
    bool is_unsigned;
} CxxEnumCase;

typedef struct CxxEnum {
    const char *name, *qualified_name, *underlying_type;
    bool is_scoped;
    CxxEnumCase *cases;
    size_t case_count;
    const char *swift_name, *swift_underlying_type;
    bool is_options, is_typed_enum, is_extensible, is_refined_for_swift;
} CxxEnum;

typedef struct CxxClangType {
    const char *name, *c_target, *swift_name, *swift_target, *objc_bridge;
    size_t size, align, array_count;
    CxxNullability nullability;
    bool is_func_ptr, is_refined_for_swift, is_class, is_protocol;
    const char *superclass;
    const char *const *protocols;
    size_t protocol_count;
} CxxClangType;

typedef struct CxxClangConstant {
    const char *name, *symbol, *type, *swift_name, *swift_type, *value;
    CxxNullability nullability;
    bool is_extern, is_string, is_float, is_refined_for_swift;
} CxxClangConstant;

/* Copy an imported module, including all strings, and release with cxx_free.
 * Imported type, record, enum, constant and function lookups accept source
 * and Swift names. Linkage symbols include the arm64 object prefix. */
CxxModule *cxx_import_clang(const struct ClangModule *source);
const CxxClangType *cxx_find_clang_type(const CxxModule *module, const char *name);
const CxxClangConstant *cxx_find_clang_const(const CxxModule *module, const char *name);
/* Accept an interface name or a bridged typedef. Search the interface,
 * its superclasses and adopted protocols. Properties contribute accessors,
 * including any custom selectors. */
const CxxFunction *cxx_find_objc_method(const CxxModule *module, const char *owner,
                                        const char *selector, bool is_class_method);

/* Reads declarations from a header without following preprocessor includes.
 * Unsupported record layouts have layout_known=false. In particular, callers
 * must not use partial offsets for virtual inheritance or secondary vtables.
 * All returned declarations and strings are borrowed from the module.
 * Input is copied. Names use C++ qualification without a leading ::. */
CxxModule *cxx_parse(const char *source, size_t length);
CxxModule *cxx_import_file(const char *path);
void cxx_free(CxxModule *module);
size_t cxx_record_count(const CxxModule *module);
size_t cxx_enum_count(const CxxModule *module);
size_t cxx_function_count(const CxxModule *module);
size_t cxx_namespace_count(const CxxModule *module);
const char *cxx_namespace_at(const CxxModule *module, size_t index);
const CxxRecord *cxx_record_at(const CxxModule *module, size_t index);
const CxxEnum *cxx_enum_at(const CxxModule *module, size_t index);
const CxxFunction *cxx_function_at(const CxxModule *module, size_t index);
const CxxRecord *cxx_find_record(const CxxModule *module, const char *qualified_name);
const CxxEnum *cxx_find_enum(const CxxModule *module, const char *qualified_name);
const CxxFunction *cxx_find_function(const CxxModule *module, const char *qualified_name,
                                     size_t overload);

/* Itanium linkage name without an object-format prefix. Explicit template
 * arguments are part of the qualified name. On failure clear the buffer. */
bool cxx_mangle(const CxxFunction *function, CxxVariant variant, char *out, size_t capacity);

typedef enum CxxPassKind {
    CXX_PASS_VOID, CXX_PASS_INTEGER, CXX_PASS_FLOAT, CXX_PASS_HFA,
    CXX_PASS_INDIRECT, CXX_PASS_REFERENCE
} CxxPassKind;

typedef enum CxxStorage {
    CXX_STORAGE_PLAIN, CXX_STORAGE_STRING, CXX_STORAGE_VECTOR,
    CXX_STORAGE_BIT_VECTOR, CXX_STORAGE_OPTIONAL
} CxxStorage;

typedef struct CxxTypeABI {
    size_t size, align;
    bool is_trivial, trivial_for_calls;
    CxxPassKind pass;
    unsigned register_count;
    CxxStorage storage;
    size_t payload_offset, tag_offset; /* optional payload and discriminator */
    size_t data_offset, size_offset, capacity_offset; /* string or vector words */
    size_t inline_capacity; /* short string capacity in code units */
    uint8_t long_mask;      /* selects heap storage in the string tag byte */
} CxxTypeABI;

typedef struct CxxCallABI {
    CxxTypeABI result;
    bool has_this, indirect_result;
    int this_register, result_register; /* -1 for absent, x8 for an indirect result */
    int selector_register; /* x1 for an Objective-C message, otherwise -1 */
} CxxCallABI;

bool cxx_type_abi(const CxxModule *module, const char *type, CxxTypeABI *out);
bool cxx_call_abi(const CxxModule *module, const CxxFunction *function, CxxCallABI *out);

#ifdef __cplusplus
}
#endif
#endif
