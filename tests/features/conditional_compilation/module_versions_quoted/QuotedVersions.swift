func quotedVersions() -> [String] {
    var out: [String] = []
    #if canImport(Foundation, _version: "1")
    out.append("one")
    #endif
    #if canImport(Foundation, _version: "99999.1")
    out.append("far")
    #elseif canImport(Foundation, _version: "1.2.3.4.5")
    out.append("parts")
    #endif
    #if canImport(Dispatch, _version: "1") && !canImport(Dispatch, _version: "99999")
    out.append("between")
    #endif
    return out
}
