// fuzz: error
func f<T: T>(_ t: T) {}
struct S<U: S<U>> {}
extension S where U == S {}
