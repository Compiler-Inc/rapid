func moduleChecks() -> [String] {
    var out: [String] = []
    #if !canImport(_Differentiation) && !canImport(_NoSuchInternalModule)
    out.append("no-underscore-missing")
    #endif
    #if !canImport(Glibc) && !canImport(Musl) && !canImport(WinSDK) && !canImport(opencl_c)
    out.append("no-other-platforms")
    #endif
    #if canImport(Cxx) && canImport(CxxStdlib) && canImport(SwiftBridging)
    out.append("toolchain-swift-bridge")
    #endif
    #if canImport(SwiftShims) && canImport(SwiftOverlayShims) && canImport(Playgrounds)
    out.append("shims-and-playgrounds")
    #endif
    #if canImport(_Builtin_stdarg) && canImport(_Builtin_stdarg.va_list) && canImport(ptrauth) && canImport(ptrcheck)
    out.append("clang-builtins")
    #endif
    #if canImport(Darwin.block) && canImport(CoreFoundation.CFPlugInCOM)
    out.append("requires-clauses")
    #endif
    #if canImport(_Builtin_intrinsics.arm.neon) && !canImport(_Builtin_intrinsics.arm64) && !canImport(_Builtin_intrinsics.intel)
    out.append("intrinsics-submodules")
    #endif
    #if os(macOS)
        #if canImport(Hypervisor)
        out.append("macos-requires")
        #endif
    #else
        out.append("macos-requires")
    #endif
    #if !hasFeature(ImportMacroAliases) && !$ImportMacroAliases
    out.append("aliases-off-by-default")
    #endif
    return out
}
