struct Worker {
    func tag() -> String { return "member" }

    func hidden() -> String {
        func tag() -> String { return "local" }
        return tag()
    }

    func shown() -> [String] {
        func run() -> String { return "local" }
        let value: () -> String = run
        return [run(), value(), tag()]
    }
}

func localThing() -> String {
    func Thing() -> String { return "local" }
    return Thing()
}

func localPick() -> [String] {
    func pick(_ value: Any) -> String { return "local \(value)" }
    return [pick(3)] + [4].map(pick)
}
