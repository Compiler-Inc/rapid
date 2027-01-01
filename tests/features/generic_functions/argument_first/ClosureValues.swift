protocol P {}; struct S: P {}; class Base {}; class Sub: Base {}
nonisolated(unsafe) var log: [String] = []
extension Array { func mp<T>(_ n: String, _ f: (Element) -> T) -> [T] { log.append("\(n) \(T.self)"); return map(f) } ; func cm<T>(_ n: String, _ f: (Element) -> T?) -> [T] { log.append("\(n) \(T.self)"); return compactMap(f) } }
func any(_ x: Int) -> Any { x }; func p(_ x: Int) -> any P { S() }; func sub(_ x: Int) -> Sub { Sub() }
func all() {
let i = [1]; let e = i.isEmpty
let a: Any = i.mp("any fn") { any($0) }; let b: Any = i.mp("p fn") { p($0) }; let c: Any = i.cm("cm -> Any?") { x -> Any? in e ? nil : any(x) }
let d: Any = i.mp("two st") { x -> Any in let y = x; return y }; let f: Any = i.mp("cast") { $0 as Any }; let g: Any? = i.mp("any? fn") { any($0) }
let h: any Sequence = i.mp("seq") { p($0) }; let j: [Any] = i.mp("p in Any") { p($0) }; let k: Any = i.mp("int") { $0 }; let l: Any = i.mp("sub") { sub($0) }
let m: Any = i.cm("cm single") { any($0) }; let n: Any = i.cm("cm opt") { p($0) as (any P)? }
print(type(of: a), type(of: b), type(of: c), type(of: d), type(of: m), type(of: n))
let o = i.mp("nothing") { any($0) }; let q = i.cm("nothing cm") { x -> (any P)? in e ? nil : p(x) }.count; _ = (f, g, h, j, k, l, o, q); print(log) }
