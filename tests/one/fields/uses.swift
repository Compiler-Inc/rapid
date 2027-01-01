// Reads and writes of those properties. Compiled by both.
import Foundation

func plain(_ p: Plain) -> (Int8, Int) { p.c += 1; p.a += 1; return (p.a, p.c) }
func derived(_ d: Third) -> (Int8, Int16, Int8, Int8, Int32) { d.y += 1; d.v.1 += 1; return (d.x, d.y, d.z, d.u, d.v.1) }
func double(_ d: Derived) -> Double { d.w += 0.5; return d.w }
func over(_ o: OverOver) -> (Int8, Int16) { o.o += 1; o.n += 1; return (o.n, o.o) }
func overText(_ o: OverOver) -> String { o.m }
func overList(_ o: OverOver) -> [Int] { o.p }
func library(_ o: OverLibrary) -> (Int8, Int) { o.r += 1; return (o.q, o.r) }
func withLibrary(_ o: UnderLibrary) -> (Int8, Int, Int) { o.t += 1; o.after += 1; return (o.s, o.t, o.after) }
func box<T>(_ b: Box<T>) -> (Int8, Int16) { b.c += 1; return (b.a, b.c) }
func boxed<T>(_ b: Box<T>) -> T { b.t }
func put<T>(_ b: Box<T>, _ t: T) { b.t = t }
func boxOfInt(_ b: Box<Int>) -> (Int, Int16) { b.t += 1; b.c += 1; return (b.t, b.c) }
func two<K, V>(_ b: Two<K, V>) -> (Int8, Int16, Int8) { b.d += 1; b.c += 1; return (b.a, b.c, b.d) }
func key<K, V>(_ b: Two<K, V>) -> K { b.k }
func value<K, V>(_ b: Two<K, V>) -> V { b.t }
func bound(_ b: Bound) -> (Int64, Int32, Int16) { b.e += 1; b.t += 1; return (b.e, b.t, b.c) }
func ref<T>(_ r: Ref<T>) -> Int { r.f += 1; return r.f }
func refs<T>(_ r: Ref<T>) -> T { r.t }
func overBox<T>(_ b: OverBox<T>) -> (Int8, Int) { b.g += 1; return (b.a, b.g) }
func overBoxed<T>(_ b: OverBox<T>) -> T { b.t }
func boundOver(_ b: BoundOver) -> (Int8, Int, Int) { b.i += 1; return (b.h, b.i, b.g) }
func weakOne(_ w: WeakOne) -> Int8 { w.j += 1; return w.j }
func unownedOne(_ w: WeakOne) -> Plain { w.u }
func weakest(_ w: WeakOne) -> Plain? { w.w }
func inner<T>(_ i: Outer<T>.In) -> Int8 { i.i += 1; return i.i }
func innerBoxed<T>(_ i: Outer<T>.In) -> T { i.t }
func pair<A, B>(_ p: Pair<A, B>) -> (Int8, Int16) { (p.one, p.last) }
func pairB<A, B>(_ p: Pair<A, B>) -> B { p.b }
func change<A, B>(_ p: inout Pair<A, B>, _ b: B) { p.b = b; p.last += 1 }
func library(_ l: Library) -> (Int8, Int16) { (l.a, l.b) }
func change(_ l: inout Library) { l.b += 1; l.a += 1 }
func mixed<T>(_ m: Mixed<T>) -> (Int32, Int16, Int8, Int8) { (m.a, m.pair.last, m.pair.b, m.b) }
func mixedPart<T>(_ m: Mixed<T>) -> T { m.pair.a }
func unique<T>(_ u: borrowing Unique<T>) -> (Int8, Int) { (u.a, u.b) }
func constrained<T: Box<Int>>(_ t: T) -> (Int, Int16) { t.t += 1; return (t.t, t.c) }
func counter(_ c: isolated Counter) -> (Int8, Int) { c.a += 1; c.b += 1; return (c.a, c.b) }
func watched(_ w: Watched) -> (Int8, Int16) { w.n += 1; w.o += 1; return (w.n, w.o) }
func releases<T>(_ r: consuming Releases<T>, _ x: __owned T) -> T { let t = r.t; return t }
func packs<T, each U>(_ p: Three<T, (repeat each U)>) -> Int8 { _ = many(1, 2, 3, 4, 5, 6, 7, 8, 9, 10); return p.n }
