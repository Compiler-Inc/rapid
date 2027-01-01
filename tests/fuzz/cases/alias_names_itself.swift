// fuzz: error
protocol P {}
typealias A = A & P
func f<T: A>(_ t: T) {}
