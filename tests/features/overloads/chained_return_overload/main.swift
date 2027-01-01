struct Box<T> {
    let value: T
    func map<U>(_ transform: (T) -> U) -> Box<U> {
        Box<U>(value: transform(value))
    }
}

final class Producer<Extra> {
    let base: Int
    let extra: Extra
    init(_ base: Int, _ extra: Extra) {
        self.base = base
        self.extra = extra
    }
    func produce() -> Box<(Int, Extra)> {
        Box(value: (base, extra))
    }
    func produce() -> Box<Int> where Extra == Void {
        produce().map { $0.0 }
    }
}

let p = Producer(42, ())
let out: Box<Int> = p.produce()
print(out.value)
