protocol Container {
    associatedtype Element
    var element: Element { get }
}

struct Box<Element>: Container {
    let element: Element
}

protocol Catalog {
    associatedtype Entry
    var entry: Entry { get }
}

protocol Indexed: Catalog where Entry: Container, Entry.Element: Container, Entry.Element.Element: RawRepresentable {}

extension Indexed where Entry.Element.Element.RawValue: Equatable {
    func matches(_ value: Entry.Element.Element.RawValue) -> Bool {
        entry.element.element.rawValue == value
    }
}

enum Code: Int { case active = 7 }

struct Record: Indexed {
    let entry = Box(element: Box(element: Code.active))
}

print(Record().matches(7), Record().matches(3))
