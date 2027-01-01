// fuzz: error
protocol A: B {}
protocol B: C {}
protocol C: A {}
func f<T: A>(_ t: T) {}
struct S: A {}
