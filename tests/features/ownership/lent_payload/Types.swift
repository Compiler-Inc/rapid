struct Token: ~Copyable {
    var number: Int
    deinit { print("token \(number) gone") }
    func look() { print("token \(number)") }
}

final class Label {
    let text: String
    init(_ text: String) { self.text = text }
    deinit { print("label \(text) gone") }
}

enum Slot: ~Copyable {
    case empty
    case full(Token)
    case counted(Token, Int)
    case named(Label)
    case spare(Int)
}

enum Nest: ~Copyable {
    case slot(Slot)
    case none
}

enum Maybe<Value: ~Copyable>: ~Copyable {
    case value(Value)
    case nothing
}

struct Shelf: ~Copyable {
    var slot: Slot
    var total: Int
}

final class Holder {
    var slot = Slot.full(Token(number: 90))
}

struct Failure: Error {}

func use(_ token: consuming Token) { print("used \(token.number)") }
func inspect(_ slot: borrowing Slot) { print("inspected") }
func check(_ fails: Bool) throws { if fails { throw Failure() } }
