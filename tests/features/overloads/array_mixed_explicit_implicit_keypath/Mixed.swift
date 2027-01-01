enum Tone: Hashable {
    case optimal, borderline, danger
}

func collect<Data, ID: Hashable>(_ items: [Data], id: KeyPath<Data, ID>, _ f: (Data) -> String) -> [String] {
    items.map { item in
        let _ = item[keyPath: id]
        return f(item)
    }
}

func runMixedArrayKeyPath() -> [String] {
    collect([Tone.optimal, .borderline, .danger], id: \.self) { tone in
        switch tone {
        case .optimal: "o"
        case .borderline: "b"
        case .danger: "d"
        }
    }
}
