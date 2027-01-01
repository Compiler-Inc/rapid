/// A PartialKeyPath knows whose value it reads, but not of which type that is.
func describe(_ crate: Crate) -> [String] {
    crateFields.map { name, path in "\(name)=\(crate[keyPath: path])" }
}

func sum<Root>(_ root: Root, _ paths: [PartialKeyPath<Root>]) -> Int {
    paths.reduce(0) { $0 + (root[keyPath: $1] as? Int ?? 0) }
}

/// An AnyKeyPath does not know whose it is either: nil says that it is of another type.
func find<Root>(_ root: Root, _ paths: [AnyKeyPath]) -> [String] {
    paths.map { path in
        guard let value = root[keyPath: path] else { return "none" }
        return "\(value)"
    }
}
