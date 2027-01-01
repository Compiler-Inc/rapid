func code(_ s: String) -> Int {
    switch s {
    case "a":
        #if os(macOS)
        return 1
        #else
        return 2
        #endif
    #if os(iOS)
    case "b": return 3
    #elseif os(macOS)
    case "b": fallthrough
    case "c": return 4
    #endif
    case "d":
        #if DEBUG
        print("d")
        #endif
    default:
        #if DEBUG
        break
        #else
        return 9
        #endif
    }
    return 0
}
func tupleSwitch(_ a: Int, _ b: Bool) -> String {
    switch (a, b) {
    #if os(macOS)
    case (1, true), (2, true): return "mac"
    #endif
    case let (x, false) where x > 5: return "big \(x)"
    default: return "-"
    }
}
