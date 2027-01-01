// fuzz: error
protocol P {}
typealias A = A & P
func f(_ t: any A) {}
