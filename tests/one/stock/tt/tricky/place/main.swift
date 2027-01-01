protocol P { associatedtype A; func g(_ a: A) -> A }
struct S1<T: P> { var a: T.A, n = 1; func f(_ t: T, _ k: [Int]) -> T.A { var s = 0; return s > 0 ? t.g(a) : a } }
struct S2<T: P> { var a: T.A, n = 1; func f(_ t: T, _ k: [Int]) -> T.A { var s = 0; for i in k where i > n { s += i }; return a } }
struct S3<T: P> { var a: T.A, n = 1; func f(_ t: T, _ k: [Int]) -> T.A { var s = 0; _ = k.map { $0 + s }; return a } }
print(1)
