class Entry<Item> {}
final class Number: Entry<Int> {}
final class Text: Entry<Int> {}

class Link<Item> {
    weak var entry: Entry<Item>!
}

final class Index: Link<Int> {
    func kind() -> String {
        switch entry {
        case is Number: return "number"
        case is Text: return "text"
        default: return "empty"
        }
    }

    func inspect() {
        switch entry {
        case .none: print(kind(), type(of: entry))
        case .some(let value): print(kind(), type(of: value))
        }
    }
}

let index = Index()
index.inspect()
let number = Number()
index.entry = number
index.inspect()
let text = Text()
index.entry = text
index.inspect()
index.entry = nil
index.inspect()
