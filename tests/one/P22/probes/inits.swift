class Tracer { init() {} }

class Root {
    var r: Int
    init() { r = 1 }
}

class Early: Root {
    var a: Tracer = Tracer()
    init(n: Int) { if n > 2 { return } }
    init(last: Int) { r2 = last; return }
    init<U>(other: U) { let kept = other; _ = kept }
    var r2: Int = 0
}

class Trying {
    init() throws {}
}
class Tried: Trying {
    let e: Tracer = Tracer()
    init(x: Int) throws { if x > 3 { return } }
}

class Failing {
    init?() {}
}
class Failed: Failing {
    init?(x: Int) { if x > 1 { return nil } }
}

struct Box<T> {
    let v: T
    var t: Tracer = Tracer()
    init(v: T) { self.v = v }
    init<U>(v: T, u: U) { self.v = v; _ = u }
}
extension Box where T == Int {
    init(number: Int) { v = number }
}

final class Cell<T> {
    let v: T
    var t: Tracer = Tracer()
    init<U>(v: T, u: U) where U: Sequence { self.v = v }
}
