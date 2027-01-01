struct Token: ~Copyable {
    let number: Int
    func inspect() { print(number) }
    deinit { print("destroy", number) }
}

struct Holder<T: ~Copyable>: ~Copyable {
    let stored: T
    var item: T {
        _read {
            print("open")
            defer { print("close") }
            yield stored
        }
    }
}

func inspect(_ value: borrowing Token) { value.inspect() }

func run() {
    let holder = Holder(stored: Token(number: 23))
    holder.item.inspect()
    inspect(holder.item)
    holder.stored.inspect()
}
run()
