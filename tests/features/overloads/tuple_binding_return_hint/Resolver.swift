struct Resolver {
    enum ResultKind {
        case plain([String])
    }

    func fetch(flag: Bool) -> [String] {
        let (items, _) = fetch(flag: flag)
        return items
    }

    func fetch(flag: Bool) -> ([String], matched: Bool) {
        flag ? (["a", "b"], true) : (["c"], false)
    }

    func fetch(flag: Bool) -> ResultKind {
        .plain(["z"])
    }
}
