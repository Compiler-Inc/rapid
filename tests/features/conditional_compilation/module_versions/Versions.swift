// A version says at least which one the module of the SDK has to be.
func versions() -> [String] {
    var out: [String] = []
    #if canImport(Foundation, _version: 1)
    out.append("one")
    #endif
    #if canImport(Foundation, _version: 99999.1)
    out.append("far")
    #elseif canImport(Foundation, _version: 1.2.3.4.5)
    out.append("parts")
    #endif
    #if canImport(SwiftUI, _version: 5) && !canImport(SwiftUI, _version: 9999)
    out.append("between")
    #endif
    return out
}
