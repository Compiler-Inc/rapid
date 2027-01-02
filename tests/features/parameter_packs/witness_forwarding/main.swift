protocol Meter {
    func measure<each T: CustomStringConvertible, each U>(
        _ values: repeat each T, extra: repeat each U
    ) -> Int
}

extension Meter {
    func measure<each T: CustomStringConvertible, each U>(
        _ values: repeat each T, extra: repeat each U
    ) -> Int {
        var size = 0
        for value in repeat each values { size += value.description.count }
        for _ in repeat each extra { size += 10 }
        return size
    }
}

struct Counter: Meter {}
class Base: Meter {}
final class Derived: Base {}

func check(_ meter: any Meter) {
    print(meter.measure(), meter.measure("abc", extra: true))
    print(meter.measure(false, 12, extra: 1, "two", 3.0))
}

check(Counter())
check(Derived())
