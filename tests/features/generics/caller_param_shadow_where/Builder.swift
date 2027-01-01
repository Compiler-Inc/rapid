struct Outer {
    struct Item {
        let label: String
    }

    struct Group {
        let items: [Item]

        init<Elements>(_ elements: Elements) where Elements: Sequence, Elements.Element == Item {
            self.items = Array(elements)
        }
    }
}

protocol ItemConvertible {
    func makeItem() -> Outer.Item
}

struct Tag: ItemConvertible {
    let text: String
    func makeItem() -> Outer.Item { Outer.Item(label: text) }
}

struct Builder {
    static func wrap<Item: ItemConvertible>(_ value: Item) -> Outer.Group {
        Outer.Group([value.makeItem()])
    }
}
