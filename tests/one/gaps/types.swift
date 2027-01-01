// Types that the items of uses.swift name. Compiled by the stock compiler.
import Foundation

enum Box<T> {
    case some(T), pair(T, Int), none
    enum Kind { case a(T), z }
    static func make(_ v: T) -> Box<T> { .some(v) }
    static func kind(_ v: T) -> Kind { .a(v) }
    static var empty: Box<T> { .none }
    init(both v: T) { self = .pair(v, 2) }
}
struct Pack<K: Hashable, V> {
    var k: K, v: V
    static func of(_ k: K, _ v: V) -> Pack<K, V> { Pack(k: k, v: v) }
    static func twice(_ k: K) -> Pack<K, K> where V == K { Pack<K, K>(k: k, v: k) }
}
final class Ref<T> {
    var t: T
    init(_ t: T) { self.t = t }
    static func made(_ t: T) -> Ref<T> { Ref(t) }
}
struct Made<C> { var c: C; init(_ c: () -> C) { self.c = c() } }
class Animal { func name() -> String { "animal" } }
class Dog: Animal { override func name() -> String { "dog" } }
final class Pup: Dog { override func name() -> String { "pup" } }
final class Cat: Animal { override func name() -> String { "cat" } }
enum E: Error { case one(Int), two }
struct Other: Error { var s: String }
protocol P { var p: Int { get } }
extension Int: P { var p: Int { self + 100 } }
extension String: P { var p: Int { count } }
func fail(_ n: Int) throws -> Int {
    if n == 1 { throw E.one(7) }
    if n == 2 { throw E.two }
    if n == 3 { throw Other(s: "other") }
    return n
}

/* ---- Literals beside a value, strings, key paths, errors ---- */

struct Sized { var h = 1.5; var n: Int? = 2; var next: Inner? = Inner(); func m() -> Int? { 3 }; subscript(i: Int) -> Int? { i }; func same<T>(_ t: T) -> T? { t }; func area() -> Double { h * 2 } }
struct Inner { var y = 2; var w = 2.5; var z: [Int] = [4] }
enum Held<V> { case a(V), b; var value: V? { if case .a(let v) = self { v } else { nil } }; func mapped<U>(_ f: (V) -> U) -> Held<U> { if case .a(let v) = self { .a(f(v)) } else { .b } } }
func said(_ x: Any) -> String { "\(type(of: x)) \(x)" }
func sized(_ yes: Bool) throws -> Sized? { if yes { Sized() } else { throw Missing.closed } }
func pathed(_ a: String, _ b: Double) -> String { a + "/" + String(b) }
func counted<D, I: Hashable>(_ d: [D], id: KeyPath<D, I>) -> String { "\(type(of: id)) \(Set(d.map { $0[keyPath: id] }).count)" }
func ranked(_ k: KeyPath<Sized, Double>) -> String { "read" }
func ranked(_ k: WritableKeyPath<Sized, Double>) -> String { "write" }
enum Missing: Error { case closed, at(Int), named(name: String, code: Int); struct Deep: Error { var n = 1 } }
enum Generic<T: Sendable>: Error { case one(T), none }
@resultBuilder enum Ints { static func buildBlock(_ x: Int...) -> [Int] { x } }
protocol HasInts { @Ints func f(_ n: Int) -> [Int]; @Ints subscript(i: Int) -> [Int] { get } }
extension Sized { init?(no: Int) { return nil }; func none<T>(_ t: T) -> T? { nil }; func noneMade<T>(_ f: () -> T) -> T? { nil }; func half<T>(_ t: T) -> Double? { nil }; func two() -> Double? { nil }; func two() -> [Int] { [] } }
func twoGlobal() -> Double? { nil }
func twoGlobal() -> String { "" }
protocol Keeps { associatedtype Item }
extension Keeps { func fixed() -> Double? { nil }; func item(_ i: Int) -> Item? { nil }; func whole(_ i: Int) -> Sized? { var s = Sized(); s.n = nil; return s } }
struct Keeper: Keeps { typealias Item = Double }
protocol Finds<Item> { associatedtype Item; func find(_ n: Int) -> Item?; func own(_ n: Int) -> Item? }
extension Finds { func find(_ n: Int) -> Item? { nil }; func spare(_ n: Int) -> Item? { nil } }
final class Lister<Item>: Finds { func own(_ n: Int) -> Item? { nil } }
struct Rated { var rating: Double?; var plain = 2.5 }
