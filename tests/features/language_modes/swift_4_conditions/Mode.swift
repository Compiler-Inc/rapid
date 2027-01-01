func modeName() -> String {
    #if swift(>=5)
    return "5+"
    #elseif swift(>=4.2)
    return "4.2"
    #elseif swift(>=4.1.50)
    return "4.1.50"
    #elseif swift(>=4)
    return "4"
    #else
    return "older"
    #endif
}

func featureFlags() -> [String] {
    var on: [String] = []
    #if hasFeature(ConciseMagicFile)
    on.append("concise")
    #endif
    #if hasFeature(StrictConcurrency)
    on.append("strict")
    #endif
    #if hasFeature(BareSlashRegexLiterals)
    on.append("slash")
    #endif
    #if compiler(>=6.4)
    on.append("compiler")
    #endif
    return on
}

@available(swift 4.2)
func onlyFrom42() -> Int { 42 }

@available(swift 4.1)
func from41() -> Int { 41 }
