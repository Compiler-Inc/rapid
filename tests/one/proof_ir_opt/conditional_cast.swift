struct Reading: Hashable {
    let amount: Int
}

struct Quantity {
    let amount: Int
}

final class Box {
    let id: Int
    init(_ id: Int) { self.id = id }
}

@inline(never)
func convert<T, U>(_ input: T, to: U.Type) -> U? {
    input as? U
}

@inline(never)
func sumReadings<T>(_ input: [T]) -> Int {
    var sum = 0
    for value in input {
        if let reading = value as? Reading { sum += reading.amount }
        else if let n = value as? Int { sum += n }
    }
    return sum
}

let reading = Reading(amount: 45)
let other = Quantity(amount: 21)
let box = Box(7)
precondition(convert(reading, to: Reading.self)?.amount == 45)
precondition(convert(reading, to: Double.self) == nil)
precondition(convert(reading, to: AnyHashable.self) == AnyHashable(reading))
precondition(convert(reading, to: Optional<Reading>.self)!! == reading)
precondition(convert(other, to: Reading.self) == nil)
precondition(convert(box, to: Box.self) === box)
precondition(convert(box, to: Reading.self) == nil)
let boxes: [Box]? = convert([box], to: Array<Box>.self)
precondition(boxes![0] === box)
precondition(sumReadings([reading, reading]) == 90)
precondition(sumReadings([other]) == 0)
precondition(sumReadings([3, 7, 5]) == 15)
let mixed: [Any] = [reading, box, other, -3]
precondition(sumReadings(mixed) == 42)
