enum Calls {
struct W<T> { var v: T; func get() -> T { v } }
static func mk<T>(_ t: T) -> W<T> { W(v: t) }; static func id<T>(_ t: T) -> T { t }
static func lst<T>(_ t: T) -> [T] { [t] }
static func same<T>(_ n: String, _ t: T) -> T { log.append("\(n) \(T.self)"); return t }
static func pl<T>(_ n: String, _ t: () -> T) -> T { log.append("\(n) \(T.self)"); return t() }
static func bx<T>(_ n: String, _ a: W<T>) -> T { log.append("\(n) \(T.self)"); return a.v }
static func box<T>(_ n: String, _ a: [T]) -> T { log.append("\(n) \(T.self)"); return a[0] }
class Base {}; class Sub: Base {}
static func num() -> Int { 1 }; static func nums() -> [Int] { [1] }; nonisolated(unsafe) static var log: [String] = []
static func all() { let i = 1, s = Sub()
let a1: Int? = bx("W(3)", W(v: 3)); let a2: Int? = bx("W(i)", W(v: i)); let a3: Int? = bx("mk 3", mk(3)); let a4: Int? = bx("mk i", mk(i)); let a5: Int? = bx("W<Int>", W<Int>(v: 3))
 let b3: Int? = same("num", num()); let b4: Int? = pl("cl id 3") { id(3) }; 
let c1: Int? = box("Array nums", Array(nums())); let c2: Int? = box("Array lit", Array([1, 2])); let c3: Int? = box("rep", Array(repeating: 0, count: 1)); let c4: Int? = box("rep i", Array(repeating: i, count: 1)); let c5: Int? = box("lst 3", lst(3)); let c6: Int? = box("lst i", lst(i))
let d1: Base = bx("cls W", W(v: s)); let d2: Base = bx("cls W new", W(v: Sub())); let d3: Base = bx("cls mk", mk(s)); let d4: Base = box("cls lst", lst(s)); 
let e4: Int? = same("Int()", Int(3));  let e6: Int? = box("arr id 3", [id(3)]); let e7: Int? = box("map", [1].map { $0 + 1 })
let f1: W<Int>? = same("W3 T", W(v: 3)); let f2: [Int]? = same("lst T", lst(3)); 
for l in log { print(l) } }

}
