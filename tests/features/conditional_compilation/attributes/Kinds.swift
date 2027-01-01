#if canImport(Foundation)
@preconcurrency
#endif
import Foundation

#if swift(>=6)
@MainActor
#endif
protocol Screen { 
    #if os(macOS)
    @discardableResult
    #endif
    func show(_ n: Int) -> Int
}
#if swift(>=6)
@MainActor
#endif
final class Page: Screen {
    #if os(macOS)
    @discardableResult
    #endif
    func show(_ n: Int) -> Int { count += n; return count }
    var count = 0
    let id = 3
}
enum Mode: Int {
    #if os(macOS)
    @available(macOS 11, *)
    #endif
    case a = 4
    case b
}
#if !NEVER
@frozen
#endif
public enum Pub { case x }
extension Mode {
    #if os(macOS)
    @inlinable
    #else
    @inline(never)
    #endif
    static func pick(_ x: Bool) -> Mode { x ? .a : .b }
    #if os(macOS)
    @available(macOS 11, *)
    #endif
    subscript(n: Int) -> Int { rawValue + n }
    #if os(macOS)
    @available(macOS 11, *)
    #endif
    init(any: Int) { self = any == 4 ? .a : .b }
}
