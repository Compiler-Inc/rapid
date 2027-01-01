func transform<A, B>(_ x: A, _ f: @escaping (A) -> B) -> B { f(x) }

func second<T>(_ x: T) -> T {
    transform(((), x)) { $1 }
}

func lift(_ f: @escaping () -> (Int, ())) -> (Int, ())? {
    let g: () -> (Int, ())? = f
    return g()
}

print(second("value"), lift { (7, ()) }!.0)
