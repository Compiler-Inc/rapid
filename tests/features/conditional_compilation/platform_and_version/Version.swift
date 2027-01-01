func features(of build: Build) -> [String] {
    var names = [family, "\(build.window)"]
    #if compiler(>=5.9)
    names.append("macros")
    #else
    names.append("no macros")
    #endif
    #if swift(>=99.0)
    names.append(future syntax that does not parse)
    #elseif swift(>=6.0)
    names.append("six")
    #endif
    #if arch(arm64) || arch(x86_64)
    names.append("bits \(Int.bitWidth)")
    #endif
    return names
}

func pick(_ n: Int) -> Int {
    switch n {
    #if os(macOS)
    case 1: return 111
    #endif
    #if os(iOS)
    case 2: return 222
    #endif
    default: return -n
    }
}
