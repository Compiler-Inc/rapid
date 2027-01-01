enum Literals {
static func same<T>(_ n: String, _ t: T) -> T { log.append("\(n) \(T.self)"); return t }
static func va<T>(_ n: String, _ t: T...) -> T { log.append("\(n) \(T.self)"); return t[0] }
static func two<T>(_ n: String, _ a: T, _ b: T) -> T { log.append("\(n) \(T.self)"); return a }
static func opt<T>(_ n: String, _ a: T?) -> T { log.append("\(n) \(T.self)"); return a! }
nonisolated(unsafe) static var log: [String] = []
static func all() {
let i = 1, c = i == 1, o: Int? = 2
let a1: Int? = same("lit", 1); let a2: Double? = same("dlit", 1.5); let a3: Double? = same("ilit", 1); let a4: String? = same("str", "a"); let a5: [Int]? = same("arr", [1]); let a6: Int? = same("tern", c ? 1 : 2)
let b1: Int? = two("two lit", 1, 2); let b2: Int? = two("lit var", 1, i); let b3: Int? = two("var lit", i, 1); let b4: Int? = va("va lit", 1, 2); let b5: Int? = va("va mix", 1, i); let b6: Int? = same("neg", -1)
let c1: String? = same("interp", "\(i)"); let c2: Bool? = same("bool", true); let c3: Int? = same("sum", 1 + 2); let c4: Int? = same("opt", o); let c5: Int? = two("opt var", o, i); let c6: Int? = opt("opt lit", 1)
let d1: Int? = same("paren", (1)); let d2: Int? = max(1, 2); let d3: [Int]? = same("arr var", [i]); let d4: [String: Int]? = same("dict", ["a": 1]); let d5: Int? = two("tern var", c ? 1 : 2, i); let d6: Int? = same("ternvar", c ? 1 : i)
let e1: Int? = same("unary", -i); let e2: (Int, Int)? = same("tup", (1, 2)); let e3: Int?? = same("lit??", 1); let e4: Int?? = same("var??", i); let e5: Int?? = same("opt??", o)
_ = (a1,a2,a3,a4,a5,a6); _ = (b1,b2,b3,b4,b5,b6); _ = (c1,c2,c3,c4,c5,c6); _ = (d1,d2,d3,d4,d5,d6); _ = (e1,e2,e3,e4,e5); for l in log { print(l) } }

}
