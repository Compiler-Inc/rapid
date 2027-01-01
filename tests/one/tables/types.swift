import Foundation

protocol Inner { func inner() -> String }
protocol Extra { func extra() -> String }
protocol Outer { associatedtype A: Inner; var a: A { get } }
protocol Sub: Outer where A: Extra { var more: String { get } }
protocol Chain { associatedtype Next: Chain; var next: Next { get }; var name: String { get } }
protocol Holder { associatedtype Items: Collection where Items.Element: Inner; var items: Items { get } }
struct One: Inner, Extra, Hashable { var n = 1; func inner() -> String { "inner\(n)" }; func extra() -> String { "extra\(n)" } }
struct Two<T>: Inner { var t: T; func inner() -> String { "two of \(T.self)" } }
extension Two: Extra where T: Extra { func extra() -> String { "two " + t.extra() } }
struct Out: Sub { var a = One(n: 5); var more: String { "more" } }
struct Link: Chain { var depth = 0; var next: Link { Link(depth: depth + 1) }; var name: String { "link\(depth)" } }
struct Box: Holder { var items = [One(n: 7), One(n: 8)] }
struct Pair<T, U> { var t: T; var u: U }
extension Pair: Equatable where T: Equatable, U: Hashable {
    static func == (a: Self, b: Self) -> Bool { a.t == b.t && a.u.hashValue == b.u.hashValue }
}
class Base: Inner { func inner() -> String { "base" } }
class Derived: Base { override func inner() -> String { "derived" } }
class GBase<T>: Inner { func inner() -> String { "gbase of \(T.self)" } }
final class GDerived: GBase<Int> {}
struct Shelf<Z: Comparable> { var z: Z; var list: some BidirectionalCollection<Int> { [1, 2, 3] } }
func hide<T: Inner>(_ t: T) -> some Extra & Hashable & Inner { One(n: t.inner().count) }
func hideTwo<T: Hashable>(_ t: T) -> (some Inner, some Extra & Equatable) { (Two(t: t), One(n: 9)) }
func hideOuter<T, U: Hashable>(_ t: T, _ u: U) -> some Sub { Out() }

protocol Far { associatedtype A: Outer }
struct Arr<T> { var t: T }
extension Arr: Inner where T: Extra { func inner() -> String { "arr " + t.extra() } }
struct Near: Outer { var a = Arr(t: One(n: 11)) }
struct Farther: Far { typealias A = Near }
@inline(never) func make<T: SignedInteger & FixedWidthInteger, U: BinaryInteger>(_ u: U) -> T { T(u) &+ T.max }
@inline(never) func words<T: BinaryInteger>(_ t: T) -> Int { t.words.count + t.words.indices.count }
@inline(never) func scale<T: BinaryFloatingPoint>(_ t: T) -> T { t * 2 + T(3) }
@inline(never) func upper<T: StringProtocol>(_ t: T) -> String { t.uppercased() + "\(t.indices.count)" }
@inline(never) func far<T: Far>(_ t: T.Type, _ a: T.A) -> String { a.a.inner() }

enum Fault: Error { case bad }

@inline(never) func eq<T: Equatable>(_ a: T, _ b: T) -> Bool { a == b }
@inline(never) func hash<T: Hashable>(_ a: T) -> Bool { a.hashValue == a.hashValue }
@inline(never) func showInner<T: Inner>(_ t: T) -> String { t.inner() }
@inline(never) func showExtra<T: Extra>(_ t: T) -> String { t.extra() }
@inline(never) func showOuter<T: Outer>(_ t: T) -> String { t.a.inner() }
@inline(never) func showChain<T: Chain>(_ t: T) -> String { t.next.name }
@inline(never) func count<T: Sequence>(_ t: T) -> Int { t.reduce(0) { n, _ in n + 1 } }
@inline(never) func size<T: Collection>(_ t: T) -> Int { t.count }
@inline(never) func pull<T: IteratorProtocol>(_ t: T) -> Bool { var t = t; return t.next() != nil }
@inline(never) func fault<T: Error>(_ t: T) -> String { "\(t)" }
@inline(never) func text<T: CustomStringConvertible>(_ t: T) -> String { t.description }
@inline(never) func encode<T: Encodable>(_ t: T) -> String { String(decoding: try! JSONEncoder().encode(t), as: UTF8.self) }
extension Arr { consuming func own(_ x: __owned T) -> Int { 1 } }
final class Owner<T> { let t: T; init(_ t: T) { self.t = t } }
class OwnerOver<T>: NSObject { let t: T; init(_ t: T) { self.t = t } }
