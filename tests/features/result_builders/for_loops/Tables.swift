func table(size: Int) -> Grid {
    return Grid {
        Row(cells: [], label: "head")
        for y in 1...size {
            Row(cells: (1...size).map { $0 * y }, label: "row \(y)")
        }
        Row(cells: [-size], label: "foot")
    }
}

func pairs(_ names: [String]) -> Grid {
    return Grid {
        for (index, name) in names.enumerated() {
            for other in names.dropFirst(index + 1) {
                Row(cells: [name.count, other.count], label: name + other)
            }
        }
    }
}
