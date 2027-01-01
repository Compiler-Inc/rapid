protocol Meter {
    var value: Int { get set }
    var step: Int { get set }
    var next: Int { mutating get }
}

struct Counter: Meter {
    var value: Int
    var step: Int
    var next: Int {
        mutating get {
            value += step
            return value
        }
    }
}

struct Pair<T> {
    var first: T
    var second: T
}

func advance<T: Meter>(_ meter: inout T) {
    meter.value += meter.step
}

var pair = Pair<any Meter>(
    first: Counter(value: 3, step: 2),
    second: Counter(value: 10, step: 4)
)
print(pair.first.value, pair.first.step)
pair.first.step = pair.second.step
advance(&pair.first)
print(pair.first.next, pair.first.next, pair.first.value)
