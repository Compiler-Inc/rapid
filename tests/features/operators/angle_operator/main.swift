infix operator <>: AdditionPrecedence

struct Digit {
    let value: Int
    static let zero = Digit(value: 0)

    static func <> (left: Digit, right: Digit) -> Digit {
        Digit(value: left.value * 10 + right.value)
    }
}

let first = Digit(value: 4)
let last = Digit(value: 7)
print((first <> .zero <> last).value)
print((first<>(last)).value)
print((first <> (.zero)).value)

struct List<each Item> {
    var count: Int { 0 }
}
print(List< >().count)
