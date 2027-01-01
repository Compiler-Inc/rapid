// fuzz: error
protocol P {}
typealias A = A & P
struct S: A {}
