/* facts_clang.h: the part of the C interface of libclang.dylib that sdk/extract_facts.c uses.
 * The toolchain has the library but not its headers. Private to the extraction of facts. */
#ifndef SDK_FACTS_CLANG_H
#define SDK_FACTS_CLANG_H

#include <stddef.h>

typedef struct { const void *data; unsigned flags; } CXString;
typedef struct { int kind; int xdata; const void *data[3]; } CXCursor;
typedef struct { int kind; void *data[2]; } CXType;
typedef struct { const void *ptr[2]; unsigned raw; } CXSourceLocation;
typedef struct { const void *ptr[2]; unsigned begin, end; } CXSourceRange;
typedef struct { const char *name, *text; unsigned long size; } CXUnsavedFile;
typedef struct { CXString *strings; unsigned count; } CXStringSet;
typedef struct { unsigned data[4]; void *ptr; } CXToken;
typedef void *CXFile, *CXModule, *CXEvalResult, *CXDiagnostic, *CXPolicy;
typedef struct CXTranslationUnitImpl *CXTranslationUnit;
typedef int (*CXVisitor)(CXCursor c, CXCursor parent, void *data);

enum {
    CX_STRUCT = 2, CX_UNION, CX_CXX_CLASS, CX_ENUM, CX_FIELD, CX_ENUM_CONSTANT, CX_FUNCTION, CX_VAR,
    CX_PARM, CX_INTERFACE, CX_CATEGORY, CX_PROTOCOL, CX_PROPERTY, CX_IVAR, CX_INSTANCE_METHOD,
    CX_CLASS_METHOD, CX_TYPEDEF = 20, CX_LINKAGE_SPEC = 23, CX_SUPERCLASS = 40, CX_ATTR_FIRST = 400, CX_ATTR_LAST = 499,
    CX_MACRO_DEFINITION = 501
};
enum {
    CXT_INVALID = 0, CXT_VOID = 2, CXT_BOOL, CXT_CHAR_U, CXT_UCHAR, CXT_CHAR16, CXT_CHAR32, CXT_USHORT,
    CXT_UINT, CXT_ULONG, CXT_ULONGLONG, CXT_UINT128, CXT_CHAR_S, CXT_SCHAR, CXT_WCHAR, CXT_SHORT,
    CXT_INT, CXT_LONG, CXT_LONGLONG, CXT_INT128, CXT_FLOAT, CXT_DOUBLE, CXT_LONGDOUBLE,
    CXT_OBJC_ID = 27, CXT_OBJC_CLASS, CXT_OBJC_SEL, CXT_HALF = 31, CXT_FLOAT16,
    CXT_POINTER = 101, CXT_BLOCK = 102, CXT_RECORD = 105, CXT_ENUM_T, CXT_TYPEDEF, CXT_INTERFACE,
    CXT_OBJECT_POINTER, CXT_FUNCTION_NO_PROTO, CXT_FUNCTION_PROTO, CXT_CONSTANT_ARRAY,
    CXT_INCOMPLETE_ARRAY = 114, CXT_ELABORATED = 119, CXT_ATTRIBUTED = 163
};
enum { CX_BREAK, CX_CONTINUE, CX_RECURSE };
enum { CX_DETAILED_PREPROCESSING = 1, CX_SKIP_BODIES = 0x40, CX_KEEP_GOING = 0x200, CX_VISIT_IMPLICIT_ATTRIBUTES = 0x2000 };
enum { CX_EVAL_INT = 1, CX_EVAL_FLOAT, CX_EVAL_OBJC_STRING, CX_EVAL_STRING, CX_EVAL_CF_STRING };

#define FACTS_CLANG_FUNCTIONS(X) \
    X(void *, createIndex, (int, int)) \
    X(void, disposeIndex, (void *)) \
    X(int, parseTranslationUnit2, (void *, const char *, const char *const *, int, CXUnsavedFile *, unsigned, unsigned, CXTranslationUnit *)) \
    X(void, disposeTranslationUnit, (CXTranslationUnit)) \
    X(unsigned, getNumDiagnostics, (CXTranslationUnit)) \
    X(CXDiagnostic, getDiagnostic, (CXTranslationUnit, unsigned)) \
    X(int, getDiagnosticSeverity, (CXDiagnostic)) \
    X(CXString, formatDiagnostic, (CXDiagnostic, unsigned)) \
    X(CXSourceLocation, getDiagnosticLocation, (CXDiagnostic)) \
    X(void, disposeDiagnostic, (CXDiagnostic)) \
    X(CXString, getClangVersion, (void)) \
    X(const char *, getCString, (CXString)) \
    X(void, disposeString, (CXString)) \
    X(void, disposeStringSet, (CXStringSet *)) \
    X(CXCursor, getTranslationUnitCursor, (CXTranslationUnit)) \
    X(unsigned, visitChildren, (CXCursor, CXVisitor, void *)) \
    X(CXString, getCursorUSR, (CXCursor)) \
    X(CXString, getCursorSpelling, (CXCursor)) \
    X(CXSourceLocation, getCursorLocation, (CXCursor)) \
    X(CXSourceRange, getCursorExtent, (CXCursor)) \
    X(CXCursor, getCursorDefinition, (CXCursor)) \
    X(CXCursor, getCanonicalCursor, (CXCursor)) \
    X(CXCursor, getCursorReferenced, (CXCursor)) \
    X(unsigned, equalCursors, (CXCursor, CXCursor)) \
    X(unsigned, isCursorDefinition, (CXCursor)) \
    X(int, Cursor_isNull, (CXCursor)) \
    X(CXCursor, getCursorSemanticParent, (CXCursor)) \
    X(CXSourceLocation, getRangeStart, (CXSourceRange)) \
    X(CXSourceLocation, getRangeEnd, (CXSourceRange)) \
    X(void, getSpellingLocation, (CXSourceLocation, CXFile *, unsigned *, unsigned *, unsigned *)) \
    X(void, getFileLocation, (CXSourceLocation, CXFile *, unsigned *, unsigned *, unsigned *)) \
    X(CXString, getFileName, (CXFile)) \
    X(const char *, getFileContents, (CXTranslationUnit, CXFile, size_t *)) \
    X(CXModule, getModuleForFile, (CXTranslationUnit, CXFile)) \
    X(CXModule, Module_getParent, (CXModule)) \
    X(CXString, Module_getFullName, (CXModule)) \
    X(CXType, getCursorType, (CXCursor)) \
    X(CXType, getCursorResultType, (CXCursor)) \
    X(CXType, getCanonicalType, (CXType)) \
    X(CXType, getPointeeType, (CXType)) \
    X(CXType, getResultType, (CXType)) \
    X(int, getNumArgTypes, (CXType)) \
    X(CXType, getArgType, (CXType, unsigned)) \
    X(CXType, getTypedefDeclUnderlyingType, (CXCursor)) \
    X(CXType, getEnumDeclIntegerType, (CXCursor)) \
    X(CXCursor, getTypeDeclaration, (CXType)) \
    X(CXString, getTypeSpelling, (CXType)) \
    X(unsigned, isConstQualifiedType, (CXType)) \
    X(int, Type_getNullability, (CXType)) \
    X(CXString, Type_getObjCEncoding, (CXType)) \
    X(CXType, Type_getModifiedType, (CXType)) \
    X(CXType, Type_getNamedType, (CXType)) \
    X(long long, Type_getSizeOf, (CXType)) \
    X(long long, Type_getAlignOf, (CXType)) \
    X(long long, Cursor_getOffsetOfField, (CXCursor)) \
    X(unsigned, Cursor_isBitField, (CXCursor)) \
    X(int, getFieldDeclBitWidth, (CXCursor)) \
    X(unsigned, Cursor_isAnonymous, (CXCursor)) \
    X(unsigned, Cursor_isAnonymousRecordDecl, (CXCursor)) \
    X(long long, Type_getOffsetOf, (CXType, const char *)) \
    X(long long, getEnumConstantDeclValue, (CXCursor)) \
    X(unsigned long long, getEnumConstantDeclUnsignedValue, (CXCursor)) \
    X(int, Cursor_getNumArguments, (CXCursor)) \
    X(CXCursor, Cursor_getArgument, (CXCursor, unsigned)) \
    X(int, Cursor_getStorageClass, (CXCursor)) \
    X(unsigned, Cursor_isFunctionInlined, (CXCursor)) \
    X(unsigned, Cursor_isVariadic, (CXCursor)) \
    X(unsigned, Cursor_isObjCOptional, (CXCursor)) \
    X(unsigned, Cursor_getObjCPropertyAttributes, (CXCursor, unsigned)) \
    X(CXString, Cursor_getObjCPropertyGetterName, (CXCursor)) \
    X(CXString, Cursor_getObjCPropertySetterName, (CXCursor)) \
    X(CXString, getDeclObjCTypeEncoding, (CXCursor)) \
    X(CXString, Cursor_getMangling, (CXCursor)) \
    X(CXStringSet *, Cursor_getObjCManglings, (CXCursor)) \
    X(CXPolicy, getCursorPrintingPolicy, (CXCursor)) \
    X(void, PrintingPolicy_setProperty, (CXPolicy, int, unsigned)) \
    X(void, PrintingPolicy_dispose, (CXPolicy)) \
    X(CXString, getCursorPrettyPrinted, (CXCursor, CXPolicy)) \
    X(CXEvalResult, Cursor_Evaluate, (CXCursor)) \
    X(int, EvalResult_getKind, (CXEvalResult)) \
    X(long long, EvalResult_getAsLongLong, (CXEvalResult)) \
    X(unsigned, EvalResult_isUnsignedInt, (CXEvalResult)) \
    X(unsigned long long, EvalResult_getAsUnsigned, (CXEvalResult)) \
    X(double, EvalResult_getAsDouble, (CXEvalResult)) \
    X(const char *, EvalResult_getAsStr, (CXEvalResult)) \
    X(void, EvalResult_dispose, (CXEvalResult)) \
    X(unsigned, Cursor_isMacroFunctionLike, (CXCursor)) \
    X(unsigned, Cursor_isMacroBuiltin, (CXCursor))

typedef struct FactsClang {
    void *library;
#define X(result, name, args) result (*name) args;
    FACTS_CLANG_FUNCTIONS(X)
#undef X
} FactsClang;

#endif
