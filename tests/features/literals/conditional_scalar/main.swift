struct Reading<Value> {
    let value: Value
}
extension Reading: ExpressibleByIntegerLiteral where Value == Int {
    init(integerLiteral value: Int) { self.value = value + 1 }
}
extension Reading: ExpressibleByFloatLiteral where Value == Double {
    init(floatLiteral value: Double) { self.value = value * 2 }
}
extension Reading: ExpressibleByBooleanLiteral where Value: ExpressibleByBooleanLiteral {
    init(booleanLiteral value: Value.BooleanLiteralType) {
        self.value = Value(booleanLiteral: value)
    }
}

func first<T>(_ x: @autoclosure () -> T, _ y: @autoclosure () -> T) -> T { x() }

let count: Reading<Int> = 7
let rate: Reading<Double>? = 1.25
let flag = first(true, Reading<Bool>(value: false))
let numbers: [Reading<Int>] = [4, count]
print(count.value, rate!.value, flag.value)
print(numbers.map { $0.value })

func reading<T>(_ make: () -> T) -> Reading<T> {
    Reading(value: make())
}

let combined = first(9, reading { 1 })
print(combined.value)
