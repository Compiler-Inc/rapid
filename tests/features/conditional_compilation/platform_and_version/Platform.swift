#if canImport(Darwin)
let family = "darwin"
#else
let family = "other"
#endif

struct Build {
    var number: Int
    #if os(macOS)
    var window: String = "resizable"
    #elseif os(iOS)
    var window: Int = 1
    #else
    var window: Double = 0
    #endif

    #if CORPUS_FEATURE_THAT_IS_NEVER_SET
    var hidden: Bool = true
    func secret() -> Missing { Missing() }
    #endif

    func platform() -> String {
        #if os(Linux) || os(Windows)
        return "server \(number)"
        #elseif os(macOS) && !targetEnvironment(simulator)
        return "desktop \(number)"
        #else
        return "device \(number)"
        #endif
    }
}
