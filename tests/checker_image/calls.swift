class Thing {}
class Other: Thing {}
protocol Only: AnyObject {}
final class One: Only {}
func box(_ x: AnyObject) -> Int { return 1 }
func box(_ x: Any) -> String { return "" }
func pairs<C: Collection, R>(_ c: C, _ f: (C.Element) -> R) -> R? { return nil }
func hashed<T: Hashable>(_ x: T) -> Int { return x.hashValue }
extension LazyMapSequence { func map(_ n: Int) -> String { return "" } }
extension Set {
    func ask(_ e: Element) -> Int { return hashed(e) }
    func has<S: Sequence>(_ s: S, _ e: Element) -> Bool where Element == S.Element { return s.contains(e) }
}
extension Dictionary { func ask(_ e: Key) -> Int { return hashed(e) } }
func object<T: Only>(_ x: T) -> AnyObject { return x }
func object(_ x: Thing!) -> AnyObject { return x }
func made(_ f: () -> some Equatable) -> Bool { return f() == f() }
let thing = Thing()
func boxed(_ x: any Only) -> Int { return box(x) }
let c01 = ObjectIdentifier(Thing.self)
let c02 = ObjectIdentifier(Int.self)
let c03 = ObjectIdentifier(thing)
let c04 = ObjectIdentifier(type(of: thing))
let c05 = type(of: thing)
let c06 = type(of: 5)
let c07 = box(thing)
let c08 = box(5)
let c09 = boxed(One())
let c10 = pairs([1: "a"]) { key, value in value }
let c11 = pairs([1, 2]) { value in value }
let c12 = [1, 2].lazy.map { $0 }.map(3)
let c13 = thing === nil
let c14 = Other() !== thing
let c15 = "abc".contains("b")
let c16 = 5 as AnyObject
let c17: [AnyObject] = [thing, One()]
let c18 = Set([1]).has([1, 2], 1)
let c19 = [1, 2].contains([1])
let c20 = made { 5 }
