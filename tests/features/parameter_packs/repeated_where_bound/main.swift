struct Label {
    let text: String

    init(value: some Codable & Sendable) { text = String(describing: value) }
    init(type: (some Codable & Sendable).Type) { text = String(describing: type) }
}

extension Array where Element == Label {
    init<each T>(_ values: repeat each T) where repeat each T: Codable & Sendable {
        self.init()
        repeat append(Label(value: each values))
    }

    init<each T>(_ types: repeat (each T).Type) where repeat each T: Codable & Sendable {
        self.init()
        repeat append(Label(type: (each types).self))
    }
}

func show<each T>(_ values: (repeat each T)) where repeat each T: Codable & Sendable {
    let items: [Label] = Array(repeat each values)
    let types: [Label] = Array(repeat (each T).self)
    print(items.map { $0.text }, types.map { $0.text })
}

show((7, "hi"))
show(())
