protocol Source {
    associatedtype Item
    func take() throws -> Item
}

protocol Reader {
    associatedtype Item
    func read() throws -> Item
}

extension Reader where Self: Source {
    func read() throws -> Self.Item { try take() }
}

struct Word: Source, Reader {
    func take() -> String { "green" }
}

func fetch<R: Reader>(_ value: R) throws -> R.Item {
    try value.read()
}

print(try fetch(Word()))
