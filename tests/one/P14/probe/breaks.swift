// For test_breaks.c: types that are hard to look through.
class Cls {}
struct Box<T> { var v: T }
struct Pair<A, B> { var a: A; var b: B }
// Not allowed in a program, each in its own way without an end.
struct Grow<T> { var x: Grow<Grow<T>>? }
struct Twice<T> { var x: Twice<(T, T)>? }
struct Turn<A, B> { var x: Turn<B, Box<A>>? }
struct Round { var x: Back? }
struct Back { var x: Round }
enum Growing<T> { case none; case more(Growing<Box<T>>) }
// These do end.
struct Shrink<T> { var v: T; var c: Cls }
enum List<T> { case end; indirect case item(T, List<List<T>>) }
protocol Step { associatedtype Next }
struct One: Step { typealias Next = Int }
struct More<S: Step>: Step { typealias Next = Row<S> }
struct Row<S: Step> { var n: S.Next; var c: Int8 }
@objc enum Raw: Int { case a, b = 5 }
func raw(_ a: Raw) {}
func types(_ a: Grow<Int>, _ b: Twice<Int>, _ c: Turn<Int, Int>, _ d: Round, _ e: Growing<Int>,
           _ f: Shrink<Shrink<Shrink<Shrink<Int>>>>, _ g: List<Int>, _ h: Row<More<More<One>>>,
           _ i: Pair<Box<Pair<Int, Box<Int>>>, Pair<Box<Box<Int>>, Int>>) {}
// Patterns with packs, then closures that are passed for them: packs.txt has the answer of the stock compiler.
func call<each T>(_ f: (repeat each T) -> Void) {}
func mix<each T>(_ f: (inout Int, repeat each T) -> Void) {}
func end<each T>(_ f: (repeat each T, consuming Cls) -> Void) {}
func ret<each T>(_ f: () -> (repeat each T)) {}
func pair<each T>(_ f: () -> (Int, repeat each T)) {}
func tup<each T>(_ f: ((repeat each T)) -> Void) {}
func ptup<each T>(_ f: ((Int, repeat each T)) -> Void) {}
func own<each T>(_ f: (consuming String, repeat each T, Int) -> Void) {}
func two<each T, each U>(_ f: (repeat each T, repeat each U) -> Void) {}
func a0(_ f: () -> Void) {}
func a1(_ f: (Int) -> Void) {}
func a2(_ f: (Int, Cls) -> Void) {}
func m0(_ f: (inout Int) -> Void) {}
func m1(_ f: (inout Int, String) -> Void) {}
func e0(_ f: (consuming Cls) -> Void) {}
func e1(_ f: (Int, consuming Cls) -> Void) {}
func r0(_ f: () -> Void) {}
func r1(_ f: () -> Int) {}
func r2(_ f: () -> (Int, Cls)) {}
func p0(_ f: () -> Int) {}
func p1(_ f: () -> (Int, Cls)) {}
func t0(_ f: (()) -> Void) {}
func t1(_ f: (Int) -> Void) {}
func t2(_ f: ((Int, Cls)) -> Void) {}
func u0(_ f: (Int) -> Void) {}
func u1(_ f: ((Int, Cls)) -> Void) {}
func o0(_ f: (consuming String, Int) -> Void) {}
func o1(_ f: (consuming String, Cls, Int) -> Void) {}

struct Access<Value> {
    var number: Int
    var value: Value
    var direct: Int { borrow { number } }
    var indirect: Value {
        borrow { value }
        mutate { &value }
    }
}
