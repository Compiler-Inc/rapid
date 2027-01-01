struct Bag: ExpressibleByArrayLiteral { init(arrayLiteral e: Int...) {} }
struct Map: ExpressibleByDictionaryLiteral { init(dictionaryLiteral e: (String, Int)...) {} }
func f(_ x: [Any]) -> Int { 1 }
func f(_ x: Bag) -> String { "" }
func g(_ x: [Int]) -> Int { 1 }
func g(_ x: Set<Int>) -> String { "" }
func h(_ x: [Int]?) -> Int { 1 }
func h(_ x: Set<Int>) -> String { "" }
func i(_ x: [String: Any]) -> Int { 1 }
func i(_ x: Map) -> String { "" }
func j(_ x: Any) -> Int { 1 }
func j(_ x: Bag) -> String { "" }
func k<T>(_ x: [T]) -> Int { 1 }
func k(_ x: Bag) -> String { "" }
func l<T: Collection>(_ x: T) -> Int { 1 }
func l(_ x: Bag) -> String { "" }
func m(_ x: [Double]) -> Int { 1 }
func m(_ x: Bag) -> String { "" }
let a1 = f([1, 2])
let b1 = g([1, 2])
let c1 = h([1])
let d1 = i(["a": 1])
let e1 = j([1])
let q1 = k([1])
let r1 = l([1])
let a2 = f([])
let b2 = g([])
let c2 = h([])
let d2 = i([:])
let m1 = m([1])
