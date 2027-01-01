/// The class of the key path itself is generic.
func describe<Path: KeyPath<Sleep, Value>, Value>(_ path: Path) {
    print(Path.self, Value.self)
}

func assign<Root, Value, Path: WritableKeyPath<Root, Value>>(_ root: inout Root, _ path: Path, _ value: Value) {
    root[keyPath: path] = value
}

func useBounds() {
    describe(\.depth)
    describe(\Sleep.start)
    var sleep = Sleep()
    assign(&sleep, \.depth, 4)
    print(sleep.depth)
}

/// Without a written root it is the class of the bound, with one that of the path.
func erase<Root, Path: PartialKeyPath<Root>>(_ root: Root, _ path: Path) {
    print(Path.self, root[keyPath: path])
}

func useClasses() {
    describe(\.start)
    erase(Sleep(), \.depth)
    erase(Sleep(), \Sleep.depth)
}
