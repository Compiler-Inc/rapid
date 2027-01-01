// fuzz: error
protocol P { associatedtype A }
struct S: P { typealias A = S.B; typealias B = S.A }
func f(_ x: S.A) {}
