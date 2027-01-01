protocol Printable {
    func printed() -> String
}

struct Wrapper<Item> {
    var mark: Int8
    var item: Item
}

extension Wrapper: Printable where Item: Printable {
    func printed() -> String {
        return "<\(mark) " + item.printed() + ">"
    }
}

extension Wrapper: Equatable where Item: Equatable {}

extension Array: Printable where Element: Printable {
    func printed() -> String {
        return map { $0.printed() }.joined(separator: "+")
    }
}

extension Int: Printable {
    func printed() -> String {
        return "int \(self)"
    }
}
