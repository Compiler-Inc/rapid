import Contracts

struct Reading: Measurement {
    var count: Int
}

func check<T: Measurement>(_ value: T, _ a: T.Unit, _ b: T.Unit) {
    print(T.scale, value.equal(a, b), scaled(value))
}
let item = Reading(count: 8)
check(item, 5, 5)
check(item, 2, 3)
