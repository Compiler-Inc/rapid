// fuzz: error
struct S<T> { var x: S<S<T>>?; var n = 1 }
func f(_ s: [S<Int>]) -> Int { s.count }
func run() { print(f([])) }
