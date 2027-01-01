final class N { var next: N?; var v = 1; func with(_ n: Int) -> N { v = n; return self } }
func c(_ n: N?) -> Int? {
    n?.next?
        #if os(macOS)
        .with(5)
        #endif
        .v
}
func d(_ n: N) -> N {
    let r = n
        #if os(macOS)
        .with(3)
        #if arch(arm64)
        .with(4)
        #endif
        #elseif os(iOS)
        .with(8)
        #endif
        .with(n.v + 1)
    return r
}
func thr(_ f: () throws -> N) -> Int {
    (try? f()
        #if os(macOS)
        .with(6)
        #endif
        .v) ?? 0
}
