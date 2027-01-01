// A value that cannot be copied, given to what says `~Copyable`, and one that can be, only lent to a closure.
struct Ticket: ~Copyable {
    let number: Int
    consuming func tear() -> Int { number }
    deinit { print("gone", number) }
}

struct Box<Value: ~Copyable>: ~Copyable {
    var value: Value
    consuming func open() -> Value { value }
}

final class Name { let text: String; init(_ text: String) { self.text = text }; deinit { print("free", text) } }

func look<Value: ~Copyable, Result>(_ value: borrowing Value, _ how: (borrowing Value) -> Result) -> Result { how(value) }
func size<Value: ~Copyable>(_ type: Value.Type) -> Int { MemoryLayout<Value>.size }

func run() {
    print(look(Ticket(number: 1)) { $0.number }, look(7) { $0 })
    let box = Box(value: Ticket(number: 2))
    print(box.open().tear())
    print(look(Name("a")) { $0 }.text)
    print(look(Name("b")) { name in let kept = name; return kept.text })
    print(size(Ticket.self), size(String.self))
}
