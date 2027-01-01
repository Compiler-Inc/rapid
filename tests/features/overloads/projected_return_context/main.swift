protocol Counter {
    var number: Int { get }
    init(_ number: Int)
}

extension Counter {
    func stage(_ value: Int) -> Self { Self(number + value) }

    @_disfavoredOverload
    func stage(_ value: Int) -> (first: Self, last: Self) {
        (self, Self(number - value))
    }

    func last(_ value: Int) -> Self {
        self.stage(value).last
    }
}

struct Count: Counter {
    let number: Int
    init(_ number: Int) { self.number = number }
}

let count = Count(11)
let method: (Int) -> Count = count.stage(8).last
print(count.last(4).number, method(2).number)
print(count.stage(3).number)
