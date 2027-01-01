struct Route {
    var length = 12
}

func unit(_ path: PartialKeyPath<Feet>) -> String { "feet \(path.steps)" }
func unit(_ path: Any) -> String { "something else" }

/// The literal still is one of the library.
func lengths(_ routes: [Route]) -> [Int] {
    let path: Swift.KeyPath<Route, Int> = \.length
    return routes.map(\.length) + routes.map { $0[keyPath: path] }
}
