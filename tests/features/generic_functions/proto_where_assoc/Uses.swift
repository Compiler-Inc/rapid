protocol R {
    associatedtype B
}

protocol Q {
    associatedtype A
}

protocol P: Q where A: R {}

func pick<T: P>(_ x: T, _ b: T.A.B) -> T.A.B { b }

struct Inner: R {
    typealias B = Int
}

struct Outer: P {
    typealias A = Inner
}
