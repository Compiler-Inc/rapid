class Step {
    let value: Int
    required init(_ value: Int) { self.value = value }

    class func make(from value: Int) -> Self { self.init(value) }
    class func positive(_ value: Int) -> Self? { value > 0 ? self.init(value) : nil }
    func adding(_ amount: Int) -> Self { type(of: self).init(value + amount) }
}

final class Repeated: Step {
    var doubled: Int { value * 2 }
}

final class Source {
    var reads = 0
    func read() -> Repeated {
        reads += 1
        return Repeated(reads)
    }
}

func build<T: Step>(_ type: T.Type, _ values: [Int]) -> [T] {
    values.map(T.make)
}

func select<T: Step>(_ type: T.Type, _ values: [Int]) -> [T] {
    values.compactMap(T.positive)
}

func builder<T: Step>(_ type: T.Type) -> (Int) -> T {
    T.make
}
