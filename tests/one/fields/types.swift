// Types whose stored properties lie at places that are found in every way there is. Compiled by the stock compiler.
import Foundation

final class Plain { var a: Int8 = 1; var b = "b"; var c: Int = 3 }
class Base { final var x: Int8 = 1; final var y: Int16 = 2 }
class Derived: Base { final var z: Int8 = 3; final var w = 4.5 }
class Third: Derived { final var u: Int8 = 5; final var v: (Int8, Int32) = (6, 7) }
class Over: NSObject { final var n: Int8 = 8; final var m = "m" }
class OverOver: Over { final var o: Int16 = 9; final var p: [Int] = [10] }
class OverLibrary: Formatter { final var q: Int8 = 11; final var r = 12 }
class WithLibrary { final var s: Int8 = 13; final var url = URL(fileURLWithPath: "/tmp"); final var t = 14 }
class UnderLibrary: WithLibrary { final var after = 15 }
class Box<T> { final var a: Int8 = 16; final var t: T; final var c: Int16 = 17; init(_ t: T) { self.t = t } }
class Two<K: Hashable, V>: Box<V> { final var k: K; final var d: Int8 = 18; init(_ k: K, _ v: V) { self.k = k; super.init(v) } }
class Bound: Box<Int32> { final var e: Int64 = 19 }
class Ref<T: AnyObject> { final var t: T; final var f = 20; init(_ t: T) { self.t = t } }
class OverBox<T>: NSObject { final var a: Int8 = 21; final var t: T; final var g = 22; init(_ t: T) { self.t = t } }
class BoundOver: OverBox<String> { final var h: Int8 = 23; final var i = 24 }
class WeakOne { final weak var w: Plain?; final unowned var u: Plain; final var j: Int8 = 25; init(_ p: Plain) { w = p; u = p } }
struct Outer<T> { final class In { var t: T; var i: Int8 = 26; init(_ t: T) { self.t = t } } }
struct Pair<A, B> { var one: Int8; var a: A; var b: B; var last: Int16 }
struct Library { var a: Int8; var url: URL; var b: Int16 }
struct Mixed<T: Comparable> { var a: Int32; var pair: Pair<T, Int8>; var url: URL; var b: Int8 }
struct Unique<T>: ~Copyable { var a: Int8; var t: T; var b: Int }
final actor Counter { var a: Int8 = 27; var b = 28; func read() -> (Int8, Int) { counter(self) } }
protocol Watcher: AnyObject {}
final class Watched { final weak var delegate: (any Watcher)?; final var n: Int8 = 30; final var v = SIMD3<Float>(1, 2, 3); final var o: Int16 = 31 }
final class Releases<T> { let t: T; init(_ t: T) { self.t = t } }
class ReleasesOver<T>: NSObject { final let t: T; init(_ t: T) { self.t = t } }
struct Three<A, B> { var a: A; var b: B; var n: Int8 = 32 }
@inline(never) func many(_ a: Int, _ b: Int, _ c: Int, _ d: Int, _ e: Int, _ f: Int, _ g: Int, _ h: Int, _ i: Int, _ j: Int) -> Int { a + j }
