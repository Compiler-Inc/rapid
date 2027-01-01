protocol Cost {
    func price() -> Int
}

struct Scaled<Number: FixedWidthInteger>: Cost {
    let units: Number
    let factor: Int
    func price() -> Int { Int(truncatingIfNeeded: units) * factor }
}

struct Discount: Cost {
    let amount: Int
    let fee: Int
    func price() -> Int { fee - amount }
}

struct Invoice: Cost {
    let items: [Int]
    let index: Int
    let fee: Int
    let tax: Int
    func price() -> Int { items[index] + fee + tax }
}

final class Counter: Cost {
    var calls = 0
    func price() -> Int {
        calls += 1
        return calls
    }
}

@inline(never)
func sum(_ costs: [any Cost]) -> Int {
    var total = 0
    for cost in costs { total &+= cost.price() }
    return total
}

let positive = Scaled(units: Int16(7), factor: 4)
let negative = Scaled(units: Int16(-3), factor: 2)
let discount = Discount(amount: 15, fee: 2)
let invoice = Invoice(items: [6, 12], index: 1, fee: 3, tax: 4)
let counter = Counter()
precondition(sum([]) == 0)
precondition(sum([positive, negative]) == 22)
precondition(sum([discount, positive, counter, negative, invoice, counter]) == 31)
precondition(sum([invoice, counter, discount]) == 9)
precondition(counter.calls == 3)
