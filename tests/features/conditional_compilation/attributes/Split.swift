#if swift(>=5.9)
@discardableResult
#endif
func bump(_ x: inout Int) -> Int { x += 1; return x }

#if compiler(>=6.0)
@MainActor
#else
@available(*, deprecated)
#endif
final class Model {
    #if DEBUG
    @usableFromInline
    #endif
    var value = 3
    @discardableResult
    #if os(macOS)
    @inline(never)
    #endif
    func add(_ n: Int) -> Int { value += n; return value }
}

struct Box {
    #if os(macOS)
    @available(macOS 11, *)
    #else
    @available(iOS 14, *)
    #endif
    func size() -> Int { 7 }

    #if os(Linux)
    @available(*, unavailable)
    #endif
    static func make() -> Box { Box() }
}
