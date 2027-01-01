struct Size: Equatable { var width = 2.5, height = 4 }

struct Crate {
    var label = "crate"
    var size = Size()
    var note: String?
    var count: Int { print("counts"); return 3 }
}

final class Shelf {
    var crates = [Crate(), Crate(label: "box", note: "heavy")]
}

let crateFields: [(String, PartialKeyPath<Crate> & Sendable)] = [
    ("label", \.label), ("height", \.size.height), ("note", \.note), ("count", \.count), ("whole", \.self),
]
