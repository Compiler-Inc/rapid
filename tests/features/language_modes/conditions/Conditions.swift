func languageMode() -> String {
    #if swift(>=6)
    return "six"
    #elseif swift(>=5.10)
    return "five"
    #else
    return "older"
    #endif
}

func features() -> [String] {
    var on: [String] = []
    #if hasFeature(ConciseMagicFile)
    on.append("file")
    #endif
    #if hasFeature(StrictConcurrency)
    on.append("strict")
    #endif
    #if hasFeature(BareSlashRegexLiterals)
    on.append("slash")
    #endif
    #if hasFeature(ExistentialAny)
    on.append("any")
    #endif
    #if hasFeature(NonfrozenEnumExhaustivity)
    on.append("enums")
    #endif
    #if compiler(>=6.4)
    on.append("compiler")
    #endif
    return on
}

#if swift(<6)
struct Mode {
    static let number = 5
}
#else
struct Mode {
    static let number = 6
}
#endif
