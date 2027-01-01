protocol A { var a: Int { get } }; protocol B: A { associatedtype T; var t: T { get } }; protocol C: B where T == Int {}; struct S: C { var a = 1; var t = 2 }; class Ba: A { var a = 5 }; class De: Ba {}; class Ge<X>: Ba { var x: X? = nil }
func f(_ x: Any) -> [Bool] { [x is any A, x is any B, x is any C] }
func g(_ x: Any) -> Int { (x as? any A)?.a ?? 0 }
