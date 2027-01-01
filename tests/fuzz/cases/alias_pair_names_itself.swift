// fuzz: error
protocol P {}
typealias A = B & P
typealias B = A & P
func f<T>(_ t: T) where T: A {}
