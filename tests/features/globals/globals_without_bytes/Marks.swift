public struct Mark: Equatable, Sendable, CustomStringConvertible {
    public init() {}
    public var description: String { "mark" }
}

struct Pair {
    var first = Mark()
    var second: Void = ()
}

protocol Named: Sendable { static var name: Self { get } }

struct Tag<T> {
    func kind() -> String { "\(T.self)" }
}

extension Mark: Named { static let name = Mark() }

public let mark = Mark()
nonisolated(unsafe) public var changing = Mark()
let pair = Pair()
let nothing: Void = ()
let made: Mark = { print("made once"); return Mark() }()
let tag = Tag<Int>()

enum Holder {
    static let shared = Mark()
    nonisolated(unsafe) static var pair = Pair()
    static let tag = Tag<String>()
}

private let hidden = Mark()
func seen() -> Mark { hidden }

@inlinable public func same(_ m: Mark) -> Bool { m == mark }
