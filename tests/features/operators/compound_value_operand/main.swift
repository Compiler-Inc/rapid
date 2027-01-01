protocol Counted {
    var count: Int { get }
}

struct Batch: Counted {
    let count: Int
}

func read(_ body: () -> Int) -> Counted {
    Batch(count: body())
}

class Counter {
    var total = 0

    static func += (lhs: Counter, rhs: Counted) {
        lhs.total += rhs.count
    }

    static func += (lhs: inout Counter, rhs: Int) {
        lhs = Counter()
        lhs.total = rhs
    }
}

final class DetailedCounter: Counter {}

func add(_ counter: Counter, _ n: Int) {
    counter += read { n }
}

let fixed = DetailedCounter()
fixed += read { 3 }
add(fixed, 4)
let counters = [fixed]
counters[0] += read { 5 }
var other: Counter = fixed
other += 19
print(fixed.total, other.total)
