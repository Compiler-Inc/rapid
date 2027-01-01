// fuzz: error
struct S<T> { var x: (S<[T]>, Int)? }
func f(_ s: S<Int>) -> Int { 1 }
