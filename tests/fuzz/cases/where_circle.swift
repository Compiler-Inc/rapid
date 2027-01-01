// fuzz: error
protocol P { associatedtype A: P }
func f<T: P>(_ t: T) where T.A == T.A.A.A, T.A.A == [T.A] {}
