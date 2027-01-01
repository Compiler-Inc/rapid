import Foundation

protocol Told: AnyObject {
    var size: Int { get set }
    init(size: Int)
    func told(_ n: Int) -> Int
    static func kind() -> String
}

@MainActor protocol Shown: AnyObject { func show() -> String }

@globalActor actor Painter { static let shared = Painter() }

@MainActor final class Checked {
    var size: Int
    init(size: Int) { self.size = size }
    func told(_ n: Int) -> Int { size + n }
    static func kind() -> String { "checked" }
}
extension Checked: @preconcurrency Told {}

/// Language mode 6 does not take this conformance without a check; mode 5 warns and calls the member where it is.
@MainActor final class Plain {
    var size: Int
    init(size: Int) { self.size = size }
    func told(_ n: Int) -> Int { size * n }
    static func kind() -> String { "plain" }
}
#if swift(>=6)
extension Plain: @preconcurrency Told {}
#else
extension Plain: Told {}
@Painter final class Drawing: Shown {
    nonisolated init() {}
    func show() -> String { "drawing" }
}
#endif

func use<T: Told>(_ type: T.Type) -> String {
    let it = T(size: 4)
    it.size += 1
    return "\(T.kind()) \(it.size) \(it.told(10))"
}

/// The check of `@preconcurrency` is one of language mode 6 too.
func useElsewhere<T: Told & SendableMetatype>(_ type: T.Type) -> String {
    nonisolated(unsafe) var answer = ""
    let thread = Thread { answer = use(type) }
    thread.start()
    while !thread.isFinished { usleep(1000) }
    return answer
}
