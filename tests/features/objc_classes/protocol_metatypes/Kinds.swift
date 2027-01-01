import Foundation

@objc protocol Maker {
    static func make() -> Int
    init(size: Int)
    var size: Int { get }
}
@objc protocol Named { @objc optional static func title() -> String }
protocol Plain: AnyObject { static var plain: String { get } }

final class Small: NSObject, Maker, Named, Plain {
    let size: Int
    static func make() -> Int { 3 }
    static func title() -> String { "small" }
    static var plain: String { "plain small" }
    init(size: Int) { self.size = size }
}
class Large: NSObject, Maker, Named {
    let size: Int
    class func make() -> Int { 30 }
    required init(size: Int) { self.size = size * 10 }
}
final class Larger: Large {
    override class func make() -> Int { 300 }
}

typealias Both = Maker & Plain

struct Loader {
    static let maker: (any Maker.Type)? = Small.self
    static let missing: (any Named.Type)? = nil
    var kind: any Maker.Type
    var other: (any Named.Type)?
    var both: (any Both.Type)?
}

enum Choice {
    case maker(any Maker.Type)
    case named(any Named.Type)
    case nothing
    case both(any Both.Type)
}

func bytes<T>(_ value: T) -> [UInt8] { withUnsafeBytes(of: value) { Array($0) } }

func layouts() {
    print(MemoryLayout<any Maker.Type>.size, MemoryLayout<(any Maker.Type)?>.size, MemoryLayout<(any Maker.Type)??>.size)
    print(MemoryLayout<any Both.Type>.size, MemoryLayout<Loader>.size, MemoryLayout<Loader?>.size, MemoryLayout<Choice>.size)
    let none: (any Maker.Type)? = nil, deep: (any Maker.Type)?? = .none, still: (any Maker.Type)?? = .some(nil)
    print(bytes(none), bytes(deep), bytes(still))
    print(bytes(Choice.nothing))
    let a = bytes(Choice.maker(Small.self)), b = bytes(Choice.named(Small.self))
    print(zip(a, b).map { $0 ^ $1 })
}

func describe(_ choice: Choice) -> String {
    switch choice {
    case .maker(let t): return "maker \(t.make())"
    case .named(let t): return "named \(t)"
    case .nothing: return "nothing"
    case .both(let t): return "both \(t.make()) \(t.plain)"
    }
}

func uses() {
    for c in [Choice.maker(Small.self), .maker(Larger.self), .named(Large.self), .nothing, .both(Small.self)] { print(describe(c)) }
    var loader = Loader(kind: Large.self, other: nil, both: nil)
    print(loader.kind.make(), loader.other == nil, loader.both == nil, Loader.maker?.make() ?? -1, Loader.missing == nil)
    loader.kind = Larger.self
    loader.other = Small.self
    loader.both = Small.self
    print(loader.kind.make(), loader.both?.plain ?? "none", loader.other == Small.self)
    let any: AnyClass = Larger.self
    print((any as? any Maker.Type)?.make() ?? -1, (any as? any Both.Type) == nil, (loader.kind as? Large.Type) == Larger.self)
    print(NSStringFromClass(loader.kind).hasSuffix("Larger"), loader.kind == Larger.self, loader.kind is any Named.Type)
    let all: [any Maker.Type] = [Small.self, Large.self, Larger.self]
    print(all.map { $0.make() }, all.contains { $0 == Large.self })
}
