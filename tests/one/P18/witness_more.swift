// The source of witness_more.tt: witnesses that are inherited, outside of the type, conditional or of another convention.
protocol H { func h(_ x: Int) -> Int; mutating func m() }
class Up { func h(_ x: Int) -> Int { x }; func m() {} }
class Sub: Up, H {}
final class Fin: H { func h(_ x: Int) -> Int { x }; func m() {} }
extension Up { func e() -> Int { 1 } }
protocol E { func e() -> Int }
extension Up: E {}
protocol Two { static func two(_ a: Self, _ b: Self) -> Bool }
struct Op: Two { var i: Int; static func two(_ a: Op, _ b: Op) -> Bool { true } }
struct Wrap<T> { var t: T }
extension Wrap: E where T: E { func e() -> Int { t.e() } }
protocol Root { func r() -> Up? }
protocol Leaf: Root { func l() }
struct Both: Leaf { func r() -> Up? { nil }; func l() {} }
protocol Fails { associatedtype X; func f(_ x: X) throws -> X; var pair: (X, Up) { get } }
struct Fun: Fails { func f(_ x: @escaping (Int) -> Up) -> (Int) -> Up { x }; var pair: ((Int) -> Up, Up) { fatalError() } }
protocol Kept { associatedtype V; var v: V { get set }; subscript(_ i: Int) -> V { get set } }
struct Keeps<K>: Kept { var v: K; subscript(_ i: Int) -> K { get { v } set {} } }
