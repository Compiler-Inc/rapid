import Foundation

struct Plain { var a: Int; let b: String?; var x, y: Double; var n = 3; var twice: Int { a * 2 }; static var s = 1 }
public struct Pair<A, B: Hashable> where A: Sequence, A.Element == B {
    public var a: A
    var b: [B: A.Element]
    struct Inner<C> { var c: C; var all: (A, second: B, C); var again: Pair<A, B> }
    enum Side { case left(A), right(B), none }
}
indirect enum Tree<T> { case leaf, node(Tree, T, Tree), one(label: T) }
enum Mixed { case a(Int), b(x: Int, String); indirect case c(Mixed); case d, e }
class Base { var n: Int = 0; weak var up: Base?; unowned let owner: Base; init(o: Base) { owner = o } }
final class Leaf<T>: Base { lazy var big: [T] = []; var f: (inout T, @escaping () -> Void) throws -> Int; init(f: @escaping (inout T, @escaping () -> Void) throws -> Int, o: Base) { self.f = f; super.init(o: o) } }
actor Counter { var n = 0 }
protocol Shape: AnyObject { associatedtype Unit; associatedtype Other: Equatable }
protocol Round: Shape where Unit == Int {}
struct Holder {
    typealias Handler = @Sendable @MainActor (Int) async -> Void
    var any: any Shape & Sendable
    var plain: Any
    var error: Error?
    var ref: AnyObject
    var h: Handler
    var t: Plain.Type
    var e: (any Error).Type
    var b: @convention(block) (Int) -> Void
    var i: Swift.Int
    var p: Pair<[Int], Int>.Inner<String>
}
extension Plain { struct Nested { var a: Plain; var e: Deep }; enum Deep: Int { case one = 1, two } }
struct Uses<S: Shape> { var u: S.Unit; var o: S.Other; var set: Set<Int> }
protocol Hashy {}
struct Oops: Error { var code: Int }
struct Substitute { struct SubstituteOther: Error { var otherSubstitute: Substitute? } }
struct Über { var größe: Int }
struct Many<C: Identifiable, B: Hashable & Equatable, A: Collection> where C.ID: Hashable, A.Element: Comparable, A.Index: Hashable, B: CustomStringConvertible {
    enum Pick { case a(A.Element), b(C.ID, A.Index), c(B) }
    var pick: Pick
}
