func combine<A, B, C>(_ first: @escaping (A) throws -> B?,
                       _ next: @escaping (B) throws -> C?) -> (A) throws -> C? {
    print("combine", C.self)
    return { x in try first(x).flatMap(next) }
}

func adapt<A, B>(_ f: @escaping (A) -> B) -> (A) throws -> B {
    print("adapt", B.self)
    return { x in f(x) }
}

func reader<T>(_ read: @escaping () -> T?) -> () -> T? {
    print("reader", T.self)
    return read
}
