func checkModules() -> [String] {
    var out: [String] = []
    #if canImport(Foundation)
    out.append("Foundation")
    #endif
    #if canImport(LocalAuthentication)
    out.append("LocalAuthentication")
    #endif
    #if canImport(_Translation_SwiftUI)
    out.append("_Translation_SwiftUI")
    #endif
    #if !canImport(NoSuchModule123)
    out.append("no-missing")
    #endif
    #if os(macOS) && !canImport(UIKit)
    out.append("no-UIKit")
    #elseif !os(macOS) && canImport(UIKit)
    out.append("UIKit")
    #endif
    #if canImport(_Concurrency)
    out.append("_Concurrency")
    #endif
    #if canImport(_StringProcessing)
    out.append("_StringProcessing")
    #endif
    return out
}
